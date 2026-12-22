/*
 * Copyright (c) 2026 Richard Fogle
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_ne2000.c: Clean-room NE2000 (DP8390) ISA Ethernet controller (0x300-0x31F,
 * IRQ 10) wired to the x86 simulator through the thin X86_PERIPH_OPS callbacks.
 *
 * Reference: National Semiconductor DP8390D/NS32490D Datasheet & Novell NE2000
 * programming specification.
 */

#include "x86_defs.h"
#include <string.h>

#define NE_BASE             0x300u
#define NE_IRQ              10u
#define NE_RAM_START        0x4000u
#define NE_RAM_SIZE         0x4000u     /* 16 KB onboard packet RAM */

typedef struct {
    const X86_BUS_CB *cb;
    uint8  cr;              /* Command Register */
    uint8  pstart, pstop;   /* Receive ring start/stop pages */
    uint8  bnry, curr;      /* Boundary / current RX page */
    uint8  isr, imr;        /* Interrupt status / mask */
    uint8  dcr, tcr, rcr;   /* Data/TX/RX config */
    uint8  tpsr, tbcr0, tbcr1;
    uint16 rsar, rbcr;      /* Remote DMA start address / byte count */
    uint8  par[6];          /* Physical (MAC) address */
    uint8  mar[8];          /* Multicast hash */
    uint8  prom[32];        /* NE2000 PROM (doubled MAC + 0x57 0x57 signature) */
    uint8  ram[NE_RAM_SIZE];
} NE2000_STATE;

static NE2000_STATE ne;

static void ne_update_irq (void)
{
    if (ne.cb && ne.cb->irq_set)
        ne.cb->irq_set (ne.cb->ctx, NE_IRQ, (ne.isr & ne.imr) != 0);
}

static void ne_reset (const X86_BUS_CB *cb)
{
    static const uint8 mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    memset (&ne, 0, sizeof (ne));
    ne.cb = cb;
    ne.cr = 0x21u;          /* STOP | NO DMA */
    ne.isr = 0x80u;         /* RST bit set */
    ne.pstart = 0x46u;
    ne.pstop  = 0x80u;
    ne.bnry   = 0x46u;
    ne.curr   = 0x47u;
    for (int i = 0; i < 6; i++) {
        ne.par[i] = mac[i];
        ne.prom[i * 2]     = mac[i];
        ne.prom[i * 2 + 1] = mac[i];
    }
    ne.prom[28] = 0x57u;    /* NE2000 signature bytes */
    ne.prom[29] = 0x57u;
    ne.prom[30] = 0x57u;
    ne.prom[31] = 0x57u;
}

static uint8 ne_mem_rd (uint16 addr)
{
    if (addr < 32u)
        return ne.prom[addr];
    if (addr >= NE_RAM_START && addr < (NE_RAM_START + NE_RAM_SIZE))
        return ne.ram[addr - NE_RAM_START];
    return 0xFFu;
}

static void ne_mem_wr (uint16 addr, uint8 val)
{
    if (addr >= NE_RAM_START && addr < (NE_RAM_START + NE_RAM_SIZE))
        ne.ram[addr - NE_RAM_START] = val;
}

static t_bool ne_io_rd (uint16 port, uint32 size, uint32 *val)
{
    if (port < NE_BASE || port > (NE_BASE + 0x1Fu))
        return FALSE;
    uint16 off = (uint16)(port - NE_BASE);
    uint8 page = (uint8)((ne.cr >> 6) & 3u);

    if (off == 0x1Fu) {     /* Reset port */
        ne.isr |= 0x80u;
        ne_update_irq ();
        *val = 0xFFu;
        return TRUE;
    }
    if (off == 0x10u) {     /* Remote DMA data port */
        uint32 res = 0;
        for (uint32 i = 0; i < size; i++) {
            res |= (uint32)ne_mem_rd (ne.rsar++) << (i * 8u);
            if (ne.rbcr > 0)
                ne.rbcr--;
        }
        if (ne.rbcr == 0) {
            ne.isr |= 0x40u; /* RDC */
            ne_update_irq ();
        }
        *val = res;
        return TRUE;
    }
    if (off == 0x00u) {
        *val = ne.cr;
        return TRUE;
    }

    if (page == 0) {
        switch (off) {
        case 0x01: *val = ne.pstart; break;
        case 0x02: *val = ne.pstop;  break;
        case 0x03: *val = ne.bnry;   break;
        case 0x04: *val = 0x01u;     break; /* TSR: TX ok */
        case 0x07: *val = ne.isr;    break;
        default:   *val = 0x00u;     break;
        }
    } else if (page == 1) {
        if (off >= 0x01 && off <= 0x06)      *val = ne.par[off - 1];
        else if (off == 0x07)                *val = ne.curr;
        else if (off >= 0x08 && off <= 0x0F) *val = ne.mar[off - 8];
        else                                 *val = 0x00u;
    } else {
        *val = 0x00u;
    }
    return TRUE;
}

static t_bool ne_io_wr (uint16 port, uint32 val, uint32 size)
{
    if (port < NE_BASE || port > (NE_BASE + 0x1Fu))
        return FALSE;
    uint16 off = (uint16)(port - NE_BASE);
    uint8 page = (uint8)((ne.cr >> 6) & 3u);
    uint8 b = (uint8)(val & 0xFFu);

    if (off == 0x1Fu) {
        ne.isr |= 0x80u;
        ne_update_irq ();
        return TRUE;
    }
    if (off == 0x10u) {     /* Remote DMA write port */
        for (uint32 i = 0; i < size; i++) {
            ne_mem_wr (ne.rsar++, (uint8)((val >> (i * 8u)) & 0xFFu));
            if (ne.rbcr > 0)
                ne.rbcr--;
        }
        if (ne.rbcr == 0) {
            ne.isr |= 0x40u; /* RDC */
            ne_update_irq ();
        }
        return TRUE;
    }
    if (off == 0x00u) {
        ne.cr = b;
        if (b & 0x04u) {    /* TXP: transmit packet (loopback/sink for now) */
            ne.cr &= (uint8)~0x04u;
            ne.isr |= 0x02u; /* PTX */
            ne_update_irq ();
        }
        if (b & 0x01u)
            ne.isr |= 0x80u;
        return TRUE;
    }

    if (page == 0) {
        switch (off) {
        case 0x01: ne.pstart = b; break;
        case 0x02: ne.pstop  = b; break;
        case 0x03: ne.bnry   = b; break;
        case 0x04: ne.tpsr   = b; break;
        case 0x05: ne.tbcr0  = b; break;
        case 0x06: ne.tbcr1  = b; break;
        case 0x07: ne.isr &= (uint8)~b; ne_update_irq (); break;
        case 0x08: ne.rsar = (uint16)((ne.rsar & 0xFF00u) | b); break;
        case 0x09: ne.rsar = (uint16)((ne.rsar & 0x00FFu) | ((uint16)b << 8)); break;
        case 0x0A: ne.rbcr = (uint16)((ne.rbcr & 0xFF00u) | b); break;
        case 0x0B: ne.rbcr = (uint16)((ne.rbcr & 0x00FFu) | ((uint16)b << 8)); break;
        case 0x0C: ne.rcr = b; break;
        case 0x0D: ne.tcr = b; break;
        case 0x0E: ne.dcr = b; break;
        case 0x0F: ne.imr = b; ne_update_irq (); break;
        default: break;
        }
    } else if (page == 1) {
        if (off >= 0x01 && off <= 0x06)      ne.par[off - 1] = b;
        else if (off == 0x07)                ne.curr = b;
        else if (off >= 0x08 && off <= 0x0F) ne.mar[off - 8] = b;
    }
    return TRUE;
}

static const X86_PERIPH_OPS ne2000_ops = {
    "NE2000",
    ne_io_rd,
    ne_io_wr,
    NULL,
    NULL,
    ne_reset
};

void x86_ne2000_register (void)
{
    x86_register_periph (&ne2000_ops);
}

static t_stat ne_dev_reset (DEVICE *dptr)
{
    (void)dptr;
    ne_reset (&x86_bus);
    return SCPE_OK;
}

static UNIT ne_unit = { UDATA (NULL, UNIT_DISABLE, 0) };

DEVICE ne_dev = {
    "NE", &ne_unit, NULL, NULL,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &ne_dev_reset,
    NULL, NULL, NULL,
    NULL, 0
};
