/* ip27_ioc3.c: SGI IOC3 PCI SuperIO (10A9:0003) — Dual NS16550A, M48T35 RTC, EF

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   1. Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
   2. Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
   3. Neither the name of the copyright holder nor the names of its
      contributors may be used to endorse or promote products derived from
      this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [IOC3]        SGI IOC3 PCI SuperIO Technical Reference
     [NS16550A]    National Semiconductor PC16550D UART Datasheet
     [M48T35]      ST Microelectronics M48T35 Timekeeper SRAM Datasheet
     [OPENBSD-SGI] OpenBSD arch/sgi/pci/ioc.c (factual offsets only)
*/

#include "ip27_defs.h"
#include "mips_sleep.h"
#include "sim_ether.h"
#include "sim_tmxr.h"
#include <string.h>
#include <time.h>

typedef struct {
    uint8 rbr;
    uint8 thr;
    uint8 ier;
    uint8 iir;
    uint8 fcr;
    uint8 lcr;
    uint8 mcr;
    uint8 lsr;
    uint8 msr;
    uint8 scr;
    uint8 dll;
    uint8 dlm;
    t_bool rx_ready;
    t_bool tx_irq;
} IP27_UART;

typedef struct {
    uint32 pci_cfg[64];
    uint32 sio_ir;
    uint32 sio_ies;
    uint32 gpcr;
    uint32 emcr;
    uint32 eisr;
    uint32 eier;
    IP27_UART uart[2];
    uint8 nvram[IOC3_NVRAM_SIZE];
    t_bool rtc_user_written;
    uint32 active_ticks;
} IP27_IOC3_STATE;

static IP27_IOC3_STATE ioc3;

static uint8 to_bcd(int v)
{
    return (uint8)(((v / 10) << 4) | (v % 10));
}

static void ioc3_sync_rtc(void)
{
    time_t now;
    struct tm *tm;
    if (ioc3.rtc_user_written)
        return; /* P2-5: Preserve guest date updates written to M48T35 */
    now = time(NULL);
    tm = gmtime(&now);
    if (tm == NULL)
        return;
    /* M48T35 registers at end of 4 KB NVRAM (0xFF8..0xFFF) */
    ioc3.nvram[0xFF8] = 0x00u;
    ioc3.nvram[0xFF9] = to_bcd(tm->tm_sec);
    ioc3.nvram[0xFFA] = to_bcd(tm->tm_min);
    ioc3.nvram[0xFFB] = to_bcd(tm->tm_hour);
    ioc3.nvram[0xFFC] = to_bcd(tm->tm_wday + 1);
    ioc3.nvram[0xFFD] = to_bcd(tm->tm_mday);
    ioc3.nvram[0xFFE] = to_bcd(tm->tm_mon + 1);
    ioc3.nvram[0xFFF] = to_bcd(tm->tm_year % 100);
}

static void ioc3_eval_irq(void)
{
    uint32 sio = 0u;
    if ((ioc3.uart[0].rx_ready && (ioc3.uart[0].ier & 0x01u)) ||
        (ioc3.uart[0].tx_irq && (ioc3.uart[0].ier & 0x02u)))
        sio |= 0x0001u;
    if ((ioc3.uart[1].rx_ready && (ioc3.uart[1].ier & 0x01u)) ||
        (ioc3.uart[1].tx_irq && (ioc3.uart[1].ier & 0x02u)))
        sio |= 0x0002u;
    ioc3.sio_ir = sio;
    ip27_bridge_pci_irq(IP27_PCI_DEV_IOC3, ((ioc3.sio_ir & ioc3.sio_ies) != 0u) ||
                                           ((ioc3.eisr & ioc3.eier) != 0u));
}

void ip27_ioc3_reset(void)
{
    memset(&ioc3, 0, sizeof(ioc3));
    /* PCI Config Space: SGI IOC3 (10A9:0003), class 0xFF0000 */
    ioc3.pci_cfg[0x00 / 4] = 0x000310A9u;
    ioc3.pci_cfg[0x04 / 4] = 0x02000006u;
    ioc3.pci_cfg[0x08 / 4] = 0xFF000001u;
    ioc3.pci_cfg[0x10 / 4] = 0x00220000u; /* BAR0 Mem @ Bridge +0x220000 */
    ioc3.pci_cfg[0x3C / 4] = 0x00000102u;
    ioc3.uart[0].lsr = 0x60u; /* THRE | TEMT */
    ioc3.uart[1].lsr = 0x60u;
    ioc3.uart[0].iir = 0x01u;
    ioc3.uart[1].iir = 0x01u;
    ioc3.uart[0].msr = 0xB0u; /* CTS | DSR | DCD */
    ioc3.uart[1].msr = 0xB0u;
    ioc3_sync_rtc();
    ioc3_eval_irq();
}

uint32 ip27_ioc3_mmio_base(void)
{
    return ioc3.pci_cfg[0x10 / 4] & ~0xFFFFu;
}

uint32 ip27_ioc3_pci_cfg_read(uint32 reg)
{
    if (reg < sizeof(ioc3.pci_cfg))
        return ioc3.pci_cfg[reg >> 2];
    return 0u;
}

void ip27_ioc3_pci_cfg_write(uint32 reg, uint32 val)
{
    if (reg == 0x10u) {
        if (val == 0xFFFFFFFFu) {
            ioc3.pci_cfg[0x10 / 4] = 0xFFF20000u; /* ~896 KB / 1 MB BAR0 */
            return;
        }
        ioc3.pci_cfg[0x10 / 4] = val & 0xFFFF0000u;
        return;
    }
    if (reg == 0x04u) {
        ioc3.pci_cfg[0x04 / 4] = (ioc3.pci_cfg[0x04 / 4] & 0xFFFF0000u) | (val & 0x00000147u);
        return;
    }
    if (reg == 0x3Cu) {
        ioc3.pci_cfg[0x3C / 4] = (ioc3.pci_cfg[0x3C / 4] & 0xFFFFFF00u) | (val & 0xFFu);
    }
}

static uint32 uart_read(uint32 idx, uint32 reg)
{
    IP27_UART *u = &ioc3.uart[idx & 1u];
    switch (reg & 7u) {
    case 0u:
        if (u->lcr & 0x80u) return u->dll;
        {
            uint32 v = u->rbr;
            u->rx_ready = FALSE;
            u->lsr &= ~0x01u;
            ioc3_eval_irq();
            return v;
        }
    case 1u:
        return (u->lcr & 0x80u) ? u->dlm : u->ier;
    case 2u:
        if (u->rx_ready && (u->ier & 0x01u)) return 0x04u;
        if (u->tx_irq && (u->ier & 0x02u)) {
            u->tx_irq = FALSE;
            ioc3_eval_irq();
            return 0x02u;
        }
        return 0x01u;
    case 3u: return u->lcr;
    case 4u: return u->mcr;
    case 5u: return (uint32)(u->lsr | 0x60u | (u->rx_ready ? 0x01u : 0x00u));
    case 6u: return u->msr;
    case 7u: return u->scr;
    default: return 0u;
    }
}

static void uart_write(uint32 idx, uint32 reg, uint32 val)
{
    IP27_UART *u = &ioc3.uart[idx & 1u];
    uint8 b = (uint8)(val & 0xFFu);
    switch (reg & 7u) {
    case 0u:
        if (u->lcr & 0x80u) {
            u->dll = b;
        } else {
            u->thr = b;
            if (idx == 0u) {
                sim_putchar(b);
                ioc3.active_ticks = 20u;
            }
            u->tx_irq = TRUE;
            ioc3_eval_irq();
        }
        break;
    case 1u:
        if (u->lcr & 0x80u) u->dlm = b;
        else { u->ier = b; ioc3_eval_irq(); }
        break;
    case 2u: u->fcr = b; break;
    case 3u: u->lcr = b; break;
    case 4u: u->mcr = b; break;
    case 7u: u->scr = b; break;
    default: break;
    }
}

uint32 ip27_ioc3_read(uint32 off, uint32 width)
{
    (void)width;
    if (off >= IOC3_UART_A_OFF && off < IOC3_UART_A_OFF + 8u)
        return uart_read(0u, off - IOC3_UART_A_OFF);
    if (off >= IOC3_UART_B_OFF && off < IOC3_UART_B_OFF + 8u)
        return uart_read(1u, off - IOC3_UART_B_OFF);
    if (off >= IOC3_NVRAM_OFF && off < IOC3_NVRAM_OFF + IOC3_NVRAM_SIZE) {
        if (off >= IOC3_NVRAM_OFF + 0xFF8u)
            ioc3_sync_rtc();
        return (uint32)ioc3.nvram[off - IOC3_NVRAM_OFF];
    }
    switch (off & ~3u) {
    case IOC3_PCI_ID:   return 0x000310A9u;
    case IOC3_PCI_SCR:  return ioc3.pci_cfg[0x04 / 4];
    case IOC3_PCI_LAT:  return ioc3.pci_cfg[0x0C / 4];
    case IOC3_SIO_IR:   return ioc3.sio_ir;
    case IOC3_SIO_IES:  return ioc3.sio_ies;
    case IOC3_GPCR_S:   return ioc3.gpcr;
    case IOC3_EMCR:     return ioc3.emcr;
    case IOC3_EISR:     return ioc3.eisr;
    case IOC3_EIER:     return ioc3.eier;
    default:            return 0u;
    }
}

void ip27_ioc3_write(uint32 off, uint32 width, uint32 val)
{
    (void)width;
    if (off >= IOC3_UART_A_OFF && off < IOC3_UART_A_OFF + 8u) {
        uart_write(0u, off - IOC3_UART_A_OFF, val);
        return;
    }
    if (off >= IOC3_UART_B_OFF && off < IOC3_UART_B_OFF + 8u) {
        uart_write(1u, off - IOC3_UART_B_OFF, val);
        return;
    }
    if (off >= IOC3_NVRAM_OFF && off < IOC3_NVRAM_OFF + IOC3_NVRAM_SIZE) {
        if (off >= IOC3_NVRAM_OFF + 0xFF9u)
            ioc3.rtc_user_written = TRUE;
        ioc3.nvram[off - IOC3_NVRAM_OFF] = (uint8)(val & 0xFFu);
        return;
    }
    switch (off & ~3u) {
    case IOC3_SIO_IES: ioc3.sio_ies |= val; ioc3_eval_irq(); break;
    case IOC3_SIO_IEC: ioc3.sio_ies &= ~val; ioc3_eval_irq(); break;
    case IOC3_GPCR_S:  ioc3.gpcr |= val; break;
    case IOC3_GPCR_C:  ioc3.gpcr &= ~val; break;
    case IOC3_EMCR:    ioc3.emcr = val; break;
    case IOC3_EISR:    ioc3.eisr &= ~val; ioc3_eval_irq(); break;
    case IOC3_EIER:    ioc3.eier = val; ioc3_eval_irq(); break;
    default: break;
    }
}

/* Console polling service (UNIT_IDLE wall-clock adaptive) */
static t_stat ttya_svc(UNIT *uptr)
{
    int32 ch;
    if (!ioc3.uart[0].rx_ready) {
        ch = sim_poll_kbd();
        if (ch & SCPE_KFLAG) {
            ioc3.uart[0].rbr = (uint8)(ch & 0xFF);
            ioc3.uart[0].rx_ready = TRUE;
            ioc3.uart[0].lsr |= 0x01u;
            ioc3.active_ticks = 20u;
            ioc3_eval_irq();
            mips_idle_wake();
        } else if (ch != SCPE_OK) {
            return ch;
        }
    }
    if (ioc3.active_ticks > 0u) {
        ioc3.active_ticks--;
        sim_activate_after(uptr, mips_periph_sleep_enabled() ? 16667 : 5000);
    } else {
        sim_activate_after(uptr, mips_periph_sleep_enabled() ? 50000 : 10000);
    }
    return SCPE_OK;
}

static t_stat ttya_reset(DEVICE *dptr)
{
    (void)dptr;
    sim_activate_after(ttya_dev.units, 16667);
    return SCPE_OK;
}

static UNIT ttya_unit = { UDATA(&ttya_svc, UNIT_IDLE, 0) };
static const char *ttya_desc(DEVICE *dptr) { (void)dptr; return "SGI IOC3 Dual NS16550A Serial Console (ttya)"; }

DEVICE ttya_dev = {
    "TTYA", &ttya_unit, NULL, NULL,
    1, 8, 32, 1, 8, 8,
    NULL, NULL, &ttya_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &ttya_desc
};

static UNIT ioc3_unit = { UDATA(NULL, 0, 0) };
static const char *ioc3_desc(DEVICE *dptr) { (void)dptr; return "SGI IOC3 PCI SuperIO (10A9:0003)"; }

DEVICE ioc3_dev = {
    "IOC3", &ioc3_unit, NULL, NULL,
    1, 16, 32, 4, 16, 32,
    NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &ioc3_desc
};

/* IOC3 Fast Ethernet (ef0) skeleton wired to sim_ether for Stage 4 */
static UNIT ef_unit = { UDATA(NULL, UNIT_ATTABLE, 0) };
static ETH_DEV ef_eth;

static t_stat ef_attach(UNIT *uptr, CONST char *cptr)
{
    return eth_attach_help(stdout, &ef_dev, uptr, 0, cptr) == SCPE_OK
           ? eth_open(&ef_eth, cptr, &ef_dev, 0)
           : SCPE_ARG;
}

static t_stat ef_detach(UNIT *uptr)
{
    (void)uptr;
    return eth_close(&ef_eth);
}

static const char *ef_desc(DEVICE *dptr) { (void)dptr; return "SGI IOC3 10/100 Fast Ethernet (ef0)"; }

DEVICE ef_dev = {
    "EF", &ef_unit, NULL, NULL,
    1, 16, 32, 1, 16, 8,
    NULL, NULL, NULL,
    NULL, &ef_attach, &ef_detach, NULL, DEV_NET, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &ef_desc
};
