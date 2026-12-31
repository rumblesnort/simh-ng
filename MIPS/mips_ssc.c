/* mips_ssc.c: DEC CVAX System Support Chip (SSC) & Interval Clock for KN210/KN220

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
     [KN210SYS]  DECsystem 5400 (KN210 / MIPSfair) Q-bus System Manual
     [KN220SYS]  DECsystem 5500 (KN220 / MIPSfair-2) Q-bus System Manual
     [CVAXSSC]   DEC CVAX System Support Chip (DC339) User's Guide
                 (PA 0x10140000: +0x6C TOY, +0x80 RXCS, +0x84 RXDB,
                  +0x88 TXCS, +0x8C TXDB; PA 0x10084010 ICCS 100Hz clock)
*/

#include "mips_defs.h"
#include <time.h>

extern void kn210_ipl16_set(uint32 bit);
extern void kn210_ipl16_clr(uint32 bit);

#define KN210_IRQ_CLK   0x01u   /* SCB vector 0xC0 */
#define KN210_IRQ_RX    0x02u   /* SCB vector 0xF8 */
#define KN210_IRQ_TX    0x04u   /* SCB vector 0xFC */

#define SSC_CSR_DONE    0x0080u
#define SSC_CSR_IE      0x0040u

static uint32 ssc_br = 0x10140000u;
static uint32 ssc_cr = 0;
static uint32 ssc_cbtcr = 0;
static uint32 ssc_led = 0;
static uint32 ssc_rxcs = 0;
static uint32 ssc_rxdb = 0;
#define SSC_RX_FIFO_SIZE 256u
static uint8 ssc_rx_fifo[SSC_RX_FIFO_SIZE];
static uint32 ssc_rx_head = 0;
static uint32 ssc_rx_tail = 0;
static uint32 ssc_rx_count = 0;
static uint32 ssc_txcs = SSC_CSR_DONE;
static uint32 ssc_txdb = 0;
static uint32 ssc_iccs = 0;
static uint32 ssc_toy_base = 0;
static uint32 ssc_toy_ref_ms = 0;
static uint32 ssc_tcr[2] = { 0, 0 };
static uint32 ssc_tir[2] = { 0, 0 };
static uint32 ssc_tnir[2] = { 0, 0 };
static uint32 ssc_tivr[2] = { 0, 0 };
static uint8 ssc_nvram[1024];

static t_stat ssc_rx_svc(UNIT *uptr);
static t_stat ssc_tx_svc(UNIT *uptr);
static t_stat ssc_clk_svc(UNIT *uptr);
static t_stat ssc_reset(DEVICE *dptr);

static UNIT ssc_unit[] = {
    { UDATA(&ssc_rx_svc, UNIT_IDLE, 0), 4000 },
    { UDATA(&ssc_tx_svc, 0, 0), 500 },
    { UDATA(&ssc_clk_svc, UNIT_IDLE, 0), 10000 }
};

static const char *ssc_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC CVAX SSC Console UART (PA 0x10140080), TOY Clock (+0x6C), 100Hz ICCS (PA 0x10084010)";
}

static MTAB ssc_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "DEC CVAX SSC Console UART, TOY Clock & 100Hz Interval Timer", NULL, NULL, NULL, NULL, "Display SSC info" },
    { 0 }
};

DEVICE ssc_dev = {
    "SSC", ssc_unit, NULL, ssc_mod,
    3, 16, 16, 4, 16, 32,
    NULL, NULL, &ssc_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &ssc_description
};

static uint32 ssc_toy_now(void)
{
    uint32 now_ms = sim_os_msec();
    uint32 delta_10ms = (now_ms - ssc_toy_ref_ms) / 10u;
    return ssc_toy_base + delta_10ms;
}

static void ssc_update_rx_irq(void)
{
    if ((ssc_rxcs & (SSC_CSR_DONE | SSC_CSR_IE)) == (SSC_CSR_DONE | SSC_CSR_IE))
        kn210_ipl16_set(KN210_IRQ_RX);
    else
        kn210_ipl16_clr(KN210_IRQ_RX);
}

static void ssc_update_tx_irq(void)
{
    if ((ssc_txcs & (SSC_CSR_DONE | SSC_CSR_IE)) == (SSC_CSR_DONE | SSC_CSR_IE))
        kn210_ipl16_set(KN210_IRQ_TX);
    else
        kn210_ipl16_clr(KN210_IRQ_TX);
}

static void ssc_rx_advance(void)
{
    if (!(ssc_rxcs & SSC_CSR_DONE) && ssc_rx_count > 0u) {
        ssc_rxdb = (uint32)ssc_rx_fifo[ssc_rx_head];
        ssc_rx_head = (ssc_rx_head + 1u) % SSC_RX_FIFO_SIZE;
        ssc_rx_count--;
        ssc_rxcs |= SSC_CSR_DONE;
        ssc_update_rx_irq();
    }
}

static t_stat ssc_rx_svc(UNIT *uptr)
{
    int32 c;
    sim_activate(uptr, uptr->wait);
    /* Always poll keyboard so Ctrl-E (SCPE_STOP) is never blocked by RXDB */
    c = sim_poll_kbd();
    if (c < SCPE_KFLAG) {
        ssc_rx_advance();
        return c;
    }
    if (c & SCPE_BREAK) {
        ssc_rx_advance();
        return SCPE_OK;
    }
    if (ssc_rx_count < SSC_RX_FIFO_SIZE) {
        ssc_rx_fifo[ssc_rx_tail] = (uint8)(c & 0xFFu);
        ssc_rx_tail = (ssc_rx_tail + 1u) % SSC_RX_FIFO_SIZE;
        ssc_rx_count++;
    }
    ssc_rx_advance();
    return SCPE_OK;
}

static t_stat ssc_tx_svc(UNIT *uptr)
{
    (void)uptr;
    ssc_txcs |= SSC_CSR_DONE;
    ssc_update_tx_irq();
    return SCPE_OK;
}

static t_stat ssc_clk_svc(UNIT *uptr)
{
    sim_activate_after(uptr, 10000); /* 100 Hz = 10 ms */
    if (ssc_iccs & SSC_CSR_IE)
        kn210_ipl16_set(KN210_IRQ_CLK);
    return SCPE_OK;
}

static t_stat ssc_reset(DEVICE *dptr)
{
    time_t now = time(NULL);
    struct tm *tm = gmtime(&now);
    (void)dptr;

    ssc_rxcs = 0;
    ssc_rxdb = 0;
    ssc_rx_head = 0;
    ssc_rx_tail = 0;
    ssc_rx_count = 0;
    ssc_txcs = SSC_CSR_DONE;
    ssc_txdb = 0;
    ssc_iccs = 0;
    if (tm != NULL) {
        uint32 sec_in_year = (uint32)tm->tm_yday * 86400u +
                             (uint32)tm->tm_hour * 3600u +
                             (uint32)tm->tm_min * 60u +
                             (uint32)tm->tm_sec;
        ssc_toy_base = 0x10000000u + sec_in_year * 100u;
    } else {
        ssc_toy_base = 0x10000000u;
    }
    ssc_toy_ref_ms = sim_os_msec();

    kn210_ipl16_clr(KN210_IRQ_CLK | KN210_IRQ_RX | KN210_IRQ_TX);
    sim_activate(&ssc_unit[0], ssc_unit[0].wait);
    sim_cancel(&ssc_unit[1]);
    sim_activate_after(&ssc_unit[2], 10000);
    return SCPE_OK;
}

uint32 mips_ssc_read(uint32 offset)
{
    if (offset >= 0x400u && offset < 0x800u) {
        uint32 off = offset - 0x400u;
        uint32 avail = 1024u - off;
        uint32 n = (avail < 4u) ? avail : 4u;
        uint32 v = 0;
        memcpy(&v, ssc_nvram + off, n);
        return v;
    }
    switch (offset & 0x3FCu) {
    case 0x00: return ssc_br;
    case 0x04: return ssc_cr;
    case 0x10: return ssc_cbtcr;
    case 0x20: return ssc_led;
    case 0x6C: return ssc_toy_now();
    case 0x80: return ssc_rxcs;
    case 0x84: {
        uint32 v = ssc_rxdb;
        ssc_rxcs &= ~SSC_CSR_DONE;
        ssc_update_rx_irq();
        return v;
    }
    case 0x88: return ssc_txcs;
    case 0x8C: return ssc_txdb;
    case 0x100: return ssc_tcr[0];
    case 0x104: return ssc_tir[0];
    case 0x108: return ssc_tnir[0];
    case 0x10C: return ssc_tivr[0];
    case 0x110: return ssc_tcr[1];
    case 0x114: return ssc_tir[1];
    case 0x118: return ssc_tnir[1];
    case 0x11C: return ssc_tivr[1];
    default:    return 0;
    }
}

void mips_ssc_write(uint32 offset, uint32 data)
{
    if (offset >= 0x400u && offset < 0x800u) {
        uint32 off = offset - 0x400u;
        uint32 avail = 1024u - off;
        uint32 n = (avail < 4u) ? avail : 4u;
        memcpy(ssc_nvram + off, &data, n);
        return;
    }
    switch (offset & 0x3FCu) {
    case 0x00: ssc_br = data; break;
    case 0x04: ssc_cr = data; break;
    case 0x10: ssc_cbtcr = data; break;
    case 0x20: ssc_led = data; break;
    case 0x6C:
        ssc_toy_base = data;
        ssc_toy_ref_ms = sim_os_msec();
        break;
    case 0x80:
        ssc_rxcs = (ssc_rxcs & ~SSC_CSR_IE) | (data & SSC_CSR_IE);
        ssc_update_rx_irq();
        break;
    case 0x88:
        ssc_txcs = (ssc_txcs & ~SSC_CSR_IE) | (data & SSC_CSR_IE);
        ssc_update_tx_irq();
        break;
    case 0x8C:
        ssc_txdb = data & 0xFFu;
        sim_putchar_s((int32)(data & 0x7Fu));
        /* [CVAXSSC]: Writing TXDB always clears TXCS.RDY (DONE) and starts
           asynchronous serialization regardless of TXCS.IE. Leaving DONE=1 when
           IE=0 causes ULTRIX ssc_cnstart() (which writes TXDB before setting
           TXCS.IE) to trigger immediate recursive TX interrupts inside splx()
           and overflow the kernel stack on long console bursts. */
        ssc_txcs &= ~SSC_CSR_DONE;
        ssc_update_tx_irq();
        mips_event_activate(&ssc_unit[1], ssc_unit[1].wait);
        break;
    case 0x100: ssc_tcr[0] = data; break;
    case 0x104: ssc_tir[0] = data; break;
    case 0x108: ssc_tnir[0] = data; break;
    case 0x10C: ssc_tivr[0] = data; break;
    case 0x110: ssc_tcr[1] = data; break;
    case 0x114: ssc_tir[1] = data; break;
    case 0x118: ssc_tnir[1] = data; break;
    case 0x11C: ssc_tivr[1] = data; break;
    default: break;
    }
}

uint32 mips_iccs_read(void)
{
    return ssc_iccs;
}

void mips_iccs_write(uint32 data)
{
    ssc_iccs = data & SSC_CSR_IE;
    if (!(ssc_iccs & SSC_CSR_IE))
        kn210_ipl16_clr(KN210_IRQ_CLK);
}
