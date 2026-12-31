/* mips_dz.c: DEC DC7085 / DZ11 4-line serial controller for KN01/KN02/KN230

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
     [DC7085]    DEC DC7085 / DZ11 Asynchronous Multiplexer Technical Manual
                 (CSR, RBUF/LPR, TCR, MSR/TDR 8-byte register stride)
     [KN02SYS]   DECstation 5000/200 (KN02) System Manual (PA 0x1FE00000)
     [KN01SYS]   DECstation 3100/2100 (KN01) Functional Specification (PA 0x1C000000)
     [KN230SYS]  DECsystem 5100 (KN230) System Manual (PA 0x1C000000)
     [NETBSD]    NetBSD 11.x pmax (dz_ibus.c) - factual cross-check only;
                 no code copied
*/

#include "mips_defs.h"

extern void mips_dz_irq_set(void);
extern void mips_dz_irq_clr(void);
extern void mips_lp_putchar(uint8 ch);
#if !defined(MIPS_MACH_MIPSMATE)
extern void mips_lk201_reset(void);
extern void mips_lk201_kbd_tx(uint8 byte);
extern void mips_lk201_mouse_tx(uint8 byte);
extern t_bool mips_lk201_kbd_pop(uint8 *out);
extern t_bool mips_lk201_mouse_pop(uint8 *out);
#endif

#if defined(MIPS_MACH_MIPSMATE)
#define DZ_CONS_LINE    0u
#else
#define DZ_CONS_LINE    3u
#endif
#define DZ_RX_FIFO_SIZE 32u

#define DZ_CSR_TRDY     0x8000u
#define DZ_CSR_TIE      0x4000u
#define DZ_CSR_TLINE    0x0300u
#define DZ_CSR_RDONE    0x0080u
#define DZ_CSR_RIE      0x0040u
#define DZ_CSR_MSE      0x0020u
#define DZ_CSR_CLR      0x0010u

static uint16 dz_csr = 0;
static uint16 dz_tcr = 0;
static uint16 dz_lpr[4];
static t_bool dz_tx_ready[4];
static uint16 dz_rx_fifo[DZ_RX_FIFO_SIZE];
static uint32 dz_rx_head = 0;
static uint32 dz_rx_tail = 0;
static uint32 dz_rx_count = 0;

static t_stat dz_rx_svc(UNIT *uptr);
static t_stat dz_tx_svc(UNIT *uptr);
static t_stat dz_reset(DEVICE *dptr);

static UNIT dz_unit[] = {
    { UDATA(&dz_rx_svc, 0, 0), 40000 },
    { UDATA(&dz_tx_svc, 0, 0), 100 }
};

static const char *dz_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_3MAX)
    return "DEC DC7085 / DZ11 4-line Serial, PA 0x1FE00000, Line 3 VT220-VT510 console";
#elif defined(MIPS_MACH_MIPSMATE)
    return "DEC DC7085 / DZ11 4-line Serial, PA 0x1C000000, Line 0 VT220-VT510 console";
#else
    return "DEC DC7085 / DZ11 4-line Serial, PA 0x1C000000, Line 3 VT220-VT510 console";
#endif
}

static MTAB dz_mod[] = {
#if defined(MIPS_MACH_3MAX)
    { MTAB_XTD|MTAB_VDV, 0, "DEC DC7085 / DZ11 4-line Serial, PA 0x1FE00000, Line 3 VT220-VT510 console", NULL, NULL, NULL, NULL, "Display DZ11 configuration" },
#elif defined(MIPS_MACH_MIPSMATE)
    { MTAB_XTD|MTAB_VDV, 0, "DEC DC7085 / DZ11 4-line Serial, PA 0x1C000000, Line 0 VT220-VT510 console", NULL, NULL, NULL, NULL, "Display DZ11 configuration" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "DEC DC7085 / DZ11 4-line Serial, PA 0x1C000000, Line 3 VT220-VT510 console", NULL, NULL, NULL, NULL, "Display DZ11 configuration" },
#endif
    { 0 }
};

DEVICE dz_dev = {
    "DZ", dz_unit, NULL, dz_mod,
    2, 16, 8, 1, 16, 8,
    NULL, NULL, &dz_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &dz_description
};

static void dz_update_irq(void)
{
    t_bool rx_irq = ((dz_csr & DZ_CSR_RDONE) != 0) && ((dz_csr & DZ_CSR_RIE) != 0);
    t_bool tx_irq = ((dz_csr & DZ_CSR_TRDY) != 0) && ((dz_csr & DZ_CSR_TIE) != 0);
    if (rx_irq || tx_irq)
        mips_dz_irq_set();
    else
        mips_dz_irq_clr();
}

static void dz_update_scanner(void)
{
    dz_csr &= (uint16)~(DZ_CSR_TRDY | DZ_CSR_TLINE);
    if (dz_csr & DZ_CSR_MSE) {
        if ((dz_tcr & (1u << DZ_CONS_LINE)) && dz_tx_ready[DZ_CONS_LINE]) {
            dz_csr |= (uint16)(DZ_CSR_TRDY | (DZ_CONS_LINE << 8));
        } else {
            uint32 i;
            for (i = 0; i < 4u; i++) {
                if ((dz_tcr & (1u << i)) && dz_tx_ready[i]) {
                    dz_csr |= (uint16)(DZ_CSR_TRDY | (i << 8));
                    break;
                }
            }
        }
    }
    dz_update_irq();
}

static void dz_clear_state(void)
{
    uint32 i;
    dz_csr = 0;
    dz_tcr = 0;
    for (i = 0; i < 4u; i++) {
        dz_lpr[i] = 0;
        dz_tx_ready[i] = TRUE;
    }
    dz_rx_head = 0;
    dz_rx_tail = 0;
    dz_rx_count = 0;
    mips_dz_irq_clr();
}

static t_stat dz_reset(DEVICE *dptr)
{
    (void)dptr;
    dz_clear_state();
#if !defined(MIPS_MACH_MIPSMATE)
    mips_lk201_reset();
#endif
    sim_activate(&dz_unit[0], dz_unit[0].wait);
    return SCPE_OK;
}

static t_stat dz_rx_svc(UNIT *uptr)
{
    int32 ch = sim_poll_kbd();
    if (ch >= SCPE_KFLAG) {
        if (dz_rx_count < DZ_RX_FIFO_SIZE) {
            dz_rx_fifo[dz_rx_tail] = (uint16)(0x8000u | (DZ_CONS_LINE << 8) | (ch & 0xFFu));
            dz_rx_tail = (dz_rx_tail + 1u) % DZ_RX_FIFO_SIZE;
            dz_rx_count++;
            dz_csr |= DZ_CSR_RDONE;
            dz_update_irq();
        }
    }
#if !defined(MIPS_MACH_MIPSMATE)
    {
        uint8 b;
        while (mips_lk201_kbd_pop(&b) && dz_rx_count < DZ_RX_FIFO_SIZE) {
            dz_rx_fifo[dz_rx_tail] = (uint16)(0x8000u | (0u << 8) | b);
            dz_rx_tail = (dz_rx_tail + 1u) % DZ_RX_FIFO_SIZE;
            dz_rx_count++;
            dz_csr |= DZ_CSR_RDONE;
            dz_update_irq();
        }
        while (mips_lk201_mouse_pop(&b) && dz_rx_count < DZ_RX_FIFO_SIZE) {
            dz_rx_fifo[dz_rx_tail] = (uint16)(0x8000u | (1u << 8) | b);
            dz_rx_tail = (dz_rx_tail + 1u) % DZ_RX_FIFO_SIZE;
            dz_rx_count++;
            dz_csr |= DZ_CSR_RDONE;
            dz_update_irq();
        }
    }
#endif
    sim_activate(uptr, uptr->wait);
    return SCPE_OK;
}

static t_stat dz_tx_svc(UNIT *uptr)
{
    uint32 i;
    (void)uptr;
    for (i = 0; i < 4u; i++)
        dz_tx_ready[i] = TRUE;
    dz_update_scanner();
    return SCPE_OK;
}

uint32 mips_dz_read(uint32 offset)
{
    uint32 reg = (offset >> 3) & 3u;
    switch (reg) {
    case 0:
        return dz_csr;
    case 1: {
        uint16 val = 0;
        if (dz_rx_count > 0) {
            val = dz_rx_fifo[dz_rx_head];
            dz_rx_head = (dz_rx_head + 1u) % DZ_RX_FIFO_SIZE;
            dz_rx_count--;
            if (dz_rx_count == 0)
                dz_csr &= (uint16)~DZ_CSR_RDONE;
            dz_update_irq();
        }
        return val;
    }
    case 2:
        return dz_tcr;
    case 3:
        return 0x0F0Fu; /* MSR */
    default:
        return 0;
    }
}

void mips_dz_write(uint32 offset, uint32 data)
{
    uint32 reg = (offset >> 3) & 3u;
    uint16 val = (uint16)(data & 0xFFFFu);
    switch (reg) {
    case 0:
        if (val & DZ_CSR_CLR) {
            dz_clear_state();
            return;
        }
        dz_csr = (uint16)((dz_csr & ~(DZ_CSR_TIE | DZ_CSR_RIE | DZ_CSR_MSE)) |
                          (val & (DZ_CSR_TIE | DZ_CSR_RIE | DZ_CSR_MSE)));
        dz_update_scanner();
        break;
    case 1:
        dz_lpr[val & 3u] = val;
        break;
    case 2:
        dz_tcr = val & 0x000Fu;
        dz_update_scanner();
        break;
    case 3: {
        uint32 tline = (dz_csr >> 8) & 3u;
        uint8 c = (uint8)(val & 0xFFu);
        if (tline == DZ_CONS_LINE)
            sim_putchar(c);
        else if (tline == 2u)
            mips_lp_putchar(c);
#if !defined(MIPS_MACH_MIPSMATE)
        else if (tline == 0u) {
            uint8 b;
            mips_lk201_kbd_tx(c);
            while (mips_lk201_kbd_pop(&b) && dz_rx_count < DZ_RX_FIFO_SIZE) {
                dz_rx_fifo[dz_rx_tail] = (uint16)(0x8000u | (0u << 8) | b);
                dz_rx_tail = (dz_rx_tail + 1u) % DZ_RX_FIFO_SIZE;
                dz_rx_count++;
                dz_csr |= DZ_CSR_RDONE;
                dz_update_irq();
            }
        } else if (tline == 1u) {
            uint8 b;
            mips_lk201_mouse_tx(c);
            while (mips_lk201_mouse_pop(&b) && dz_rx_count < DZ_RX_FIFO_SIZE) {
                dz_rx_fifo[dz_rx_tail] = (uint16)(0x8000u | (1u << 8) | b);
                dz_rx_tail = (dz_rx_tail + 1u) % DZ_RX_FIFO_SIZE;
                dz_rx_count++;
                dz_csr |= DZ_CSR_RDONE;
                dz_update_irq();
            }
        }
#endif
        dz_tx_ready[tline] = FALSE;
        dz_update_scanner();
        sim_activate(&dz_unit[1], 100);
        break;
    }
    default:
        break;
    }
}
