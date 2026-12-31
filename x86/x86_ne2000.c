/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_ne2000.c: Clean-room NE2000 (DP8390) ISA Ethernet controller (0x300-0x31F,
 * IRQ 10) wired to SIMH sim_ether (NAT/SLiRP, VDE, UDP, PCAP) via the thin
 * X86_PERIPH_OPS callbacks.
 *
 * Reference: National Semiconductor DP8390D/NS32490D Datasheet & Novell NE2000
 * programming specification.
 */

#include "x86_defs.h"
#include "x86_clip.h"
#include "x86_sleep.h"
#include "sim_ether.h"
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
static ETH_DEV ne_eth;
static t_bool  ne_eth_attached = FALSE;
static uint32  ne_poll_us = X86_SLEEP_NIC_ACTIVE_US;
static t_uint64 ne_next_poll_ns = 0ull;

static void ne_update_irq (void)
{
    if (ne.cb && ne.cb->irq_set)
        ne.cb->irq_set (ne.cb->ctx, NE_IRQ, (ne.isr & ne.imr) != 0);
}

static void ne_update_filter (void)
{
    if (!ne_eth_attached)
        return;
    ETH_MAC macs[2];
    memcpy (macs[0], ne.par, 6);
    memset (macs[1], 0xFF, 6); /* broadcast */
    t_bool promisc = (ne.rcr & 0x10u) != 0;
    t_bool all_mc  = (ne.rcr & 0x08u) != 0;
    eth_filter (&ne_eth, 2, macs, all_mc, promisc);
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
    ne_update_filter ();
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

/* Deliver a received Ethernet frame into the DP8390 ring buffer */
static void ne_rx_deliver (const uint8 *data, uint32 len)
{
    if ((ne.cr & 0x01u) || ne.pstart >= ne.pstop || ne.pstart < 0x40u || ne.pstop > 0x80u)
        return;
    if (len < 60u)
        len = 60u;
    if (len > 1514u)
        len = 1514u;
    uint32 total = len + 4u; /* 4-byte DP8390 RX header */
    uint32 pages = (total + 255u) >> 8;
    uint32 ring_pages = (uint32)(ne.pstop - ne.pstart);
    if (pages >= ring_pages)
        return;

    uint8 cur = ne.curr;
    if (cur < ne.pstart || cur >= ne.pstop)
        cur = ne.pstart;
    uint8 next = (uint8)(ne.pstart + ((uint32)(cur - ne.pstart) + pages) % ring_pages);
    if (next == ne.bnry) {
        ne.isr |= 0x10u; /* OVW: ring overflow */
        ne_update_irq ();
        return;
    }

    uint8 hdr[4];
    hdr[0] = 0x01u;                     /* RSR: PRX good packet */
    hdr[1] = next;                      /* Next packet page pointer */
    hdr[2] = (uint8)(total & 0xFFu);    /* Total byte count (low) */
    hdr[3] = (uint8)((total >> 8) & 0xFFu);

    uint32 page = cur;
    uint32 off  = 0;
    for (uint32 i = 0; i < 4u; i++) {
        ne_mem_wr ((uint16)((page << 8) + off), hdr[i]);
        off++;
    }
    for (uint32 i = 0; i < len; i++) {
        ne_mem_wr ((uint16)((page << 8) + off), data[i]);
        if (++off >= 256u) {
            off = 0;
            if (++page >= ne.pstop)
                page = ne.pstart;
        }
    }
    ne.curr = next;
    ne.isr |= 0x01u; /* PRX */
    ne_update_irq ();
}

static void ne_clip_rx_cb (void *ctx, const uint8_t *frame, uint32_t flen)
{
    (void)ctx;
    ne_rx_deliver (frame, flen);
}

static void ne_tx_send (void)
{
    uint32 len = ((uint32)ne.tbcr1 << 8) | ne.tbcr0;
    uint32 start = (uint32)ne.tpsr << 8;
    if (len > 0 && len <= ETH_MAX_PACKET && start >= NE_RAM_START &&
        (start + len) <= (NE_RAM_START + NE_RAM_SIZE)) {
        if (ne.tcr & 0x06u) {
            /* DP8390 internal/external loopback mode */
            ne_rx_deliver (&ne.ram[start - NE_RAM_START], len);
        } else if (ne_eth_attached) {
            if (!x86_clip_handle_tx (&ne.ram[start - NE_RAM_START], len, ne_clip_rx_cb, NULL)) {
                ETH_PACK pkt;
                memset (&pkt, 0, sizeof (pkt));
                pkt.len = (len < ETH_MIN_PACKET) ? ETH_MIN_PACKET : len;
                memcpy (pkt.msg, &ne.ram[start - NE_RAM_START], len);
                eth_write (&ne_eth, &pkt, NULL);
            }
        }
    }
    ne.cr &= (uint8)~0x04u;
    ne.isr |= 0x02u; /* PTX */
    ne_poll_us = X86_SLEEP_NIC_ACTIVE_US;
    ne_next_poll_ns = 0ull;
    ne_update_irq ();
}

void x86_ne2000_poll (void)
{
    if (!ne_eth_attached || (ne.cr & 0x01u)) {
        ne_poll_us = X86_SLEEP_NIC_ACTIVE_US;
        ne_next_poll_ns = 0ull;
        return;
    }
    t_bool sleep_on = x86_periph_sleep_enabled ();
    t_uint64 now_ns = x86_monotonic_ns ();
    if (sleep_on && ne_next_poll_ns != 0ull && now_ns < ne_next_poll_ns)
        return;
    ETH_PACK pkt;
    if (eth_read (&ne_eth, &pkt, NULL) > 0) {
        ne_rx_deliver (pkt.msg, pkt.len);
        ne_poll_us = X86_SLEEP_NIC_ACTIVE_US;
        ne_next_poll_ns = sleep_on ? (now_ns + (t_uint64)ne_poll_us * 1000ull) : 0ull;
    } else if (sleep_on) {
        uint32 prev = ne_poll_us;
        ne_poll_us = x86_sleep_nic_backoff (ne_poll_us);
        if (ne_poll_us != prev)
            X86_SLEEP_TRACE ("NE2000 idle backoff %u -> %u us", prev, ne_poll_us);
        ne_next_poll_ns = now_ns + (t_uint64)ne_poll_us * 1000ull;
    } else {
        ne_poll_us = X86_SLEEP_NIC_ACTIVE_US;
        ne_next_poll_ns = 0ull;
    }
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
    if (off >= 0x10u && off <= 0x17u) { /* Remote DMA data port (8-bit or 16-bit) */
        /* [DP8390] When DCR.WTS (bit 0) is set, the DP8390 remote DMA engine
         * runs 16-bit word cycles and increments RSAR by 2 even on 8-bit port
         * reads (used by Windows 95 NE2000.SYS when reading the doubled PROM). */
        uint32 step = (size == 1u && (ne.dcr & 0x01u)) ? 2u : 1u;
        uint32 res = 0;
        for (uint32 i = 0; i < size; i++) {
            res |= (uint32)ne_mem_rd (ne.rsar) << (i * 8u);
            ne.rsar = (uint16)(ne.rsar + step);
            if (ne.rbcr >= step)
                ne.rbcr = (uint16)(ne.rbcr - step);
            else
                ne.rbcr = 0;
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
        case 0x0C: *val = 0x01u;     break; /* RSR: PRX ok */
        default:   *val = 0x00u;     break;
        }
    } else if (page == 1) {
        if (off >= 0x01 && off <= 0x06)      *val = ne.par[off - 1];
        else if (off == 0x07)                *val = ne.curr;
        else if (off >= 0x08 && off <= 0x0F) *val = ne.mar[off - 8];
        else                                 *val = 0x00u;
    } else if (page == 2) {
        switch (off) {
        case 0x01: *val = ne.pstart; break;
        case 0x02: *val = ne.pstop;  break;
        case 0x0C: *val = ne.rcr;    break;
        case 0x0D: *val = ne.tcr;    break;
        case 0x0E: *val = ne.dcr;    break;
        case 0x0F: *val = ne.imr;    break;
        default:   *val = 0x00u;     break;
        }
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
    if (off >= 0x10u && off <= 0x17u) { /* Remote DMA write port (8-bit or 16-bit) */
        uint32 step = (size == 1u && (ne.dcr & 0x01u)) ? 2u : 1u;
        for (uint32 i = 0; i < size; i++) {
            ne_mem_wr (ne.rsar, (uint8)((val >> (i * 8u)) & 0xFFu));
            ne.rsar = (uint16)(ne.rsar + step);
            if (ne.rbcr >= step)
                ne.rbcr = (uint16)(ne.rbcr - step);
            else
                ne.rbcr = 0;
        }
        if (ne.rbcr == 0) {
            ne.isr |= 0x40u; /* RDC */
            ne_update_irq ();
        }
        return TRUE;
    }
    if (off == 0x00u) {
        ne.cr = b;
        if (b & 0x04u)      /* TXP: transmit packet */
            ne_tx_send ();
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
        case 0x0C: ne.rcr = b; ne_update_filter (); break;
        case 0x0D: ne.tcr = b; break;
        case 0x0E: ne.dcr = b; break;
        case 0x0F: ne.imr = b; ne_update_irq (); break;
        default: break;
        }
    } else if (page == 1) {
        if (off >= 0x01 && off <= 0x06)      { ne.par[off - 1] = b; ne_update_filter (); }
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

static t_stat ne_attach (UNIT *uptr, CONST char *cptr)
{
    t_stat r = eth_open (&ne_eth, cptr, &ne_dev, 0);
    if (r != SCPE_OK)
        return r;
    ne_eth_attached = TRUE;
    ne_poll_us = X86_SLEEP_NIC_ACTIVE_US;
    ne_next_poll_ns = 0ull;
    eth_setcrc (&ne_eth, 0);
    uptr->filename = (char *)calloc (CBUFSIZE, sizeof (char));
    if (uptr->filename)
        strncpy (uptr->filename, cptr, CBUFSIZE - 1);
    uptr->flags |= UNIT_ATT;
    ne_update_filter ();
    return SCPE_OK;
}

static t_stat ne_detach (UNIT *uptr)
{
    if (!(uptr->flags & UNIT_ATT))
        return SCPE_OK;
    eth_close (&ne_eth);
    ne_eth_attached = FALSE;
    free (uptr->filename);
    uptr->filename = NULL;
    uptr->flags &= ~UNIT_ATT;
    return SCPE_OK;
}

static UNIT ne_unit = { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE, 0) };

static MTAB ne_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_NMO, 0, "ETH", NULL, NULL, &eth_show, NULL, "Display attachable Ethernet devices" },
    { 0 }
};

static const char *ne_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Novell NE2000 ISA Ethernet Adapter (DP8390, 0x300, IRQ 10)";
}

DEVICE ne_dev = {
    "NE", &ne_unit, NULL, ne_mod,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &ne_dev_reset,
    NULL, &ne_attach, &ne_detach,
    NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL,
    &ne_desc
};
