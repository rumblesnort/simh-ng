/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * alpha_isa.c - Shared Legacy ISA Fabric for DEC Alpha PCI Boards
 *
 * Consolidates dual Intel 8259A PICs, 8254 PIT, MC146818/DS1287 RTC helpers,
 * and dual NS16550A UARTs (COM1/COM2).
 */

#include "alpha_isa.h"
#include <string.h>

/* ======================================================================
   Dual Intel 8259A PIC
   ====================================================================== */

void alpha_pic_reset (ALPHA_PIC_CTX *ctx)
{
memset (ctx->chip, 0, sizeof (ctx->chip));
ctx->chip[0].imr = 0xFFu;
ctx->chip[1].imr = 0xFFu;
ctx->elcr[0] = 0;
ctx->elcr[1] = 0;
alpha_pic_eval_irq (ctx);
}

void alpha_pic_eval_irq (ALPHA_PIC_CTX *ctx)
{
uint8 m_pend = (uint8) (ctx->chip[0].irr & ~ctx->chip[0].imr);
uint8 s_pend = (uint8) (ctx->chip[1].irr & ~ctx->chip[1].imr);
if (s_pend && !(ctx->chip[0].imr & 0x04u))
    m_pend |= 0x04u;
if (ctx->set_out_irq)
    ctx->set_out_irq (m_pend != 0u);
}

void alpha_pic_set_irq (ALPHA_PIC_CTX *ctx, uint32 irq, t_bool active)
{
uint32 c, b;
if (irq >= 16u) return;
c = (irq >> 3) & 1u;
b = 1u << (irq & 7u);
if (active) ctx->chip[c].irr |= (uint8) b;
else        ctx->chip[c].irr &= (uint8) ~b;
alpha_pic_eval_irq (ctx);
}

uint8 alpha_pic_iack (ALPHA_PIC_CTX *ctx)
{
uint8 m = (uint8) (ctx->chip[0].irr & ~ctx->chip[0].imr);
uint32 i;
if ((ctx->chip[1].irr & ~ctx->chip[1].imr) && !(ctx->chip[0].imr & 0x04u))
    m |= 0x04u;
for (i = 0; i < 8u; i++) {
    if (m & (1u << i)) {
        if (i == 2u) {
            uint8 s = (uint8) (ctx->chip[1].irr & ~ctx->chip[1].imr);
            uint32 j;
            for (j = 0; j < 8u; j++) {
                if (s & (1u << j)) {
                    if (!(ctx->elcr[1] & (1u << j))) ctx->chip[1].irr &= (uint8) ~(1u << j);
                    if (!ctx->chip[1].auto_eoi) ctx->chip[1].isr |= (uint8) (1u << j);
                    alpha_pic_eval_irq (ctx);
                    return (uint8) (0x70u + j);
                    }
                }
            }
        if (!(ctx->elcr[0] & (1u << i))) ctx->chip[0].irr &= (uint8) ~(1u << i);
        if (!ctx->chip[0].auto_eoi) ctx->chip[0].isr |= (uint8) (1u << i);
        alpha_pic_eval_irq (ctx);
        return (uint8) (0x08u + i);
        }
    }
return 0x0Fu;
}

/*
 * Return raw ISA IRQ number (0..15, spurious 7) without applying PC/AT ICW2
 * vector offsets (0x08/0x70) or clearing IRR/setting ISR. Used by Clipper
 * Tsunami PCI0 IACK where EV6 OpenVMS PALcode (vms_intr_isa) masks the
 * returned value with 0x0F to compute SCB vector 0x800 + (irq << 4).
 */
uint8 alpha_pic_iack_irq (ALPHA_PIC_CTX *ctx)
{
uint8 pend0 = (uint8) (ctx->chip[0].irr & ~ctx->chip[0].imr);
uint32 i;
if ((ctx->chip[1].irr & ~ctx->chip[1].imr) && !(ctx->chip[0].imr & 0x04u))
    pend0 |= 0x04u;
for (i = 0; i < 8u; i++) {
    if (pend0 & (1u << i)) {
        if (i == 2u) {
            uint8 pend1 = (uint8) (ctx->chip[1].irr & ~ctx->chip[1].imr);
            uint32 j;
            for (j = 0; j < 8u; j++) {
                if (pend1 & (1u << j)) return (uint8) (8u + j);
                }
            }
        return (uint8) i;
        }
    }
return 7u;
}

uint8 alpha_pic_rd (ALPHA_PIC_CTX *ctx, uint32 c, uint32 a)
{
c &= 1u;
if (a == 0u) return ctx->chip[c].read_isr ? ctx->chip[c].isr : ctx->chip[c].irr;
return ctx->chip[c].imr;
}

void alpha_pic_wr (ALPHA_PIC_CTX *ctx, uint32 c, uint32 a, uint8 v)
{
ALPHA_PIC_CHIP *p = &ctx->chip[c & 1u];
if (a == 0u) {
    if (v & 0x10u) {                                    /* ICW1 */
        p->icw[0] = v; p->icw_step = 1u;
        p->imr = 0; p->isr = 0; p->irr = 0;
        p->read_isr = 0; p->auto_eoi = 0;
        }
    else if (v & 0x08u) {                               /* OCW3 */
        if (v & 0x02u) p->read_isr = v & 0x01u;
        }
    else {                                              /* OCW2 */
        uint8 cmd = (v >> 5) & 7u;
        if (cmd == 1u) {                                /* Non-specific EOI */
            uint32 i;
            for (i = 0; i < 8u; i++) {
                if (p->isr & (1u << i)) { p->isr &= (uint8) ~(1u << i); break; }
                }
            }
        else if (cmd == 3u)                             /* Specific EOI */
            p->isr &= (uint8) ~(1u << (v & 7u));
        }
    }
else {
    if (p->icw_step == 1u)      { p->icw[1] = v; p->icw_step = 2u; }
    else if (p->icw_step == 2u) { p->icw[2] = v; p->icw_step = (p->icw[0] & 0x01u) ? 3u : 0u; }
    else if (p->icw_step == 3u) { p->icw[3] = v; p->auto_eoi = (v & 0x02u) ? 1u : 0u; p->icw_step = 0u; }
    else                        { p->imr = v; }
    }
alpha_pic_eval_irq (ctx);
}

/* ======================================================================
   Intel 8254 PIT
   ====================================================================== */

void alpha_pit_reset (ALPHA_PIT_CTX *ctx)
{
memset (ctx->ch, 0, sizeof (ctx->ch));
ctx->port61 = 0;
ctx->lpt_ctrl = 0x0Cu;
}

uint8 alpha_pit_rd (ALPHA_PIT_CTX *ctx, uint32 port)
{
uint32 ch = port & 3u;
ALPHA_PIT_CH *c;
uint16 val;
if (ch >= 3u) return 0xFFu;
c = &ctx->ch[ch];
if (!c->latched) {
    if (c->count > 10u) c->count -= 10u;
    else {
        c->count = c->reload ? c->reload : 0xFFFFu;
        c->out = 1u;
        }
    }
val = c->latched ? c->latch : c->count;
if (c->rw_mode == 1u)      { c->latched = 0u; return (uint8) (val & 0xFFu); }
else if (c->rw_mode == 2u) { c->latched = 0u; return (uint8) (val >> 8); }
if (!c->r_msb) { c->r_msb = 1u; return (uint8) (val & 0xFFu); }
c->r_msb = 0u; c->latched = 0u;
return (uint8) (val >> 8);
}

void alpha_pit_wr (ALPHA_PIT_CTX *ctx, uint32 port, uint8 v)
{
uint32 ch = port & 3u;
ALPHA_PIT_CH *c;
if (ch == 3u) {
    uint32 s = (v >> 6) & 3u;
    if (s == 3u) return;
    c = &ctx->ch[s];
    if (((v >> 4) & 3u) == 0u) {
        c->latch = c->count;
        c->latched = 1u;
        c->r_msb = 0u;
        }
    else {
        c->rw_mode = (v >> 4) & 3u;
        c->mode = (v >> 1) & 7u;
        c->r_msb = 0u; c->w_msb = 0u; c->latched = 0u;
        c->out = (c->mode == 0u) ? 0u : 1u;
        }
    return;
    }
c = &ctx->ch[ch];
if (c->rw_mode == 1u)      { c->reload = (c->reload & 0xFF00u) | v; c->count = c->reload; }
else if (c->rw_mode == 2u) { c->reload = (c->reload & 0x00FFu) | ((uint16) v << 8); c->count = c->reload; }
else if (!c->w_msb)        { c->reload = (c->reload & 0xFF00u) | v; c->w_msb = 1u; }
else                       { c->reload = (c->reload & 0x00FFu) | ((uint16) v << 8); c->w_msb = 0u; c->count = c->reload; }
}

/* Port 0x61 (PC/AT System Control Port B): refresh toggle bit <4> and PIT Ch 2 OUT2 bit <5>.
   Linux/Alpha calibrate_cycle_frequency() and Windows NT HAL stall timers poll bit <5>
   while gating Channel 2 via bit <0>. */
uint8 alpha_pit_port61_rd (ALPHA_PIT_CTX *ctx)
{
ctx->port61 ^= 0x10u;
if (ctx->port61 & 1u) {
    ALPHA_PIT_CH *c2 = &ctx->ch[2];
    uint16 rld = c2->reload ? c2->reload : 0xFFFFu;
    if (c2->mode == 2u || c2->mode == 3u) {
        if (c2->count > 16u) c2->count -= 16u;
        else c2->count = rld;
        if (c2->mode == 3u)
            c2->out = (c2->count > (rld >> 1)) ? 1u : 0u;
        else
            c2->out = (c2->count <= 16u) ? 0u : 1u;
        }
    else {
        if (c2->count > 16u) {
            c2->count -= 16u;
            c2->out = 0u;
            }
        else {
            c2->count = 0u;
            c2->out = 1u;
            }
        }
    }
if (ctx->ch[2].out) ctx->port61 |= 0x20u;
else                ctx->port61 &= (uint8) ~0x20u;
return ctx->port61;
}

void alpha_pit_port61_wr (ALPHA_PIT_CTX *ctx, uint8 v)
{
uint8 prev_gate = ctx->port61 & 1u;
ctx->port61 = (uint8) ((ctx->port61 & 0x30u) | (v & 0x0Fu));
if (!prev_gate && (v & 1u)) {
    ALPHA_PIT_CH *c2 = &ctx->ch[2];
    c2->count = c2->reload ? c2->reload : 0xFFFFu;
    c2->out = (c2->mode == 0u || c2->mode == 1u) ? 0u : 1u;
    }
}

/* ======================================================================
   NS16550A Dual UART (COM1 0x3F8 IRQ4 / COM2 0x2F8 IRQ3)
   ====================================================================== */

/*
 * OpenVMS Alpha OPDRIVER/TTDRIVER contract:
 * - Do not gate COM1/COM2 ISA IRQ on MCR.OUT2 (0x08); OpenVMS asserts IER
 *   without requiring MCR.OUT2 to route IRQ4/IRQ3.
 * - Defer THRE interrupts via tx_units[] after THR writes rather than raising
 *   IRQ4 synchronously inside alpha_uart_wr(), preventing lost edge-triggered
 *   THRE interrupts before the guest ISR completes EOI.
 */
void alpha_uart_reset (ALPHA_UART_CTX *ctx)
{
if (ctx->tx_units) {
    sim_cancel (&ctx->tx_units[0]);
    sim_cancel (&ctx->tx_units[1]);
    }
memset (ctx->ch, 0, sizeof (ctx->ch));
ctx->ch[0].irq = 4u; ctx->ch[0].lsr = 0x60u; ctx->ch[0].msr = 0xB0u; ctx->ch[0].iir = 0x01u;
ctx->ch[1].irq = 3u; ctx->ch[1].lsr = 0x60u; ctx->ch[1].msr = 0xB0u; ctx->ch[1].iir = 0x01u;
}

void alpha_uart_eval_irq (ALPHA_UART_CTX *ctx, uint32 idx)
{
ALPHA_UART_CH *u = &ctx->ch[idx & 1u];
uint8 iid = 0x01u;
if ((u->ier & 0x01u) && (u->rbr_cnt > 0u)) iid = 0x04u;
else if ((u->ier & 0x02u) && u->thre_int)  iid = 0x02u;
u->iir = (uint8) (((u->fcr & 0x01u) ? 0xC0u : 0x00u) | iid);
if (ctx->set_irq)
    ctx->set_irq (u->irq, (iid != 0x01u));
}

void alpha_uart_rx_push (ALPHA_UART_CTX *ctx, uint32 idx, uint8 ch)
{
uint32 u_i = idx & 1u;
ALPHA_UART_CH *u = &ctx->ch[u_i];
if (u->rbr_cnt < ALPHA_UART_RX_FIFO_SZ) {
    u->rbr[u->rbr_tail] = ch;
    u->rbr_tail = (u->rbr_tail + 1u) % ALPHA_UART_RX_FIFO_SZ;
    u->rbr_cnt++;
    }
u->lsr |= 0x01u;
alpha_smp_note_uart_activity ();
alpha_uart_eval_irq (ctx, u_i);
}

uint8 alpha_uart_rd (ALPHA_UART_CTX *ctx, uint32 idx, uint32 reg)
{
uint32 u_i = idx & 1u;
ALPHA_UART_CH *u = &ctx->ch[u_i];
uint8 v = 0;
switch (reg & 7u) {
    case 0u:
        if (u->lcr & 0x80u) return u->dll;
        if (u->rbr_cnt > 0u) {
            v = u->rbr[u->rbr_head];
            u->rbr_head = (u->rbr_head + 1u) % ALPHA_UART_RX_FIFO_SZ;
            u->rbr_cnt--;
            if (u->rbr_cnt == 0u) u->lsr &= (uint8) ~0x01u;
            }
        alpha_uart_eval_irq (ctx, u_i);
        return v;
    case 1u: return (u->lcr & 0x80u) ? u->dlm : u->ier;
    case 2u:
        alpha_uart_eval_irq (ctx, u_i);
        v = u->iir;
        if ((v & 0x0Fu) == 0x02u) { u->thre_int = 0u; alpha_uart_eval_irq (ctx, u_i); }
        return v;
    case 3u: return u->lcr;
    case 4u: return u->mcr;
    case 5u:
        v = (uint8) (u->lsr | 0x60u);
        if (u_i == 0u) alpha_smp_note_uart_poll ((v & 0x01u) == 0u);
        return v;
    case 6u: return (u->mcr & 0x10u) ? (uint8) ((u->mcr & 0x0Fu) << 4) : u->msr;
    case 7u: return u->scr;
    }
return 0xFFu;
}

void alpha_uart_wr (ALPHA_UART_CTX *ctx, uint32 idx, uint32 reg, uint8 v)
{
uint32 u_i = idx & 1u;
ALPHA_UART_CH *u = &ctx->ch[u_i];
switch (reg & 7u) {
    case 0u:
        if (u->lcr & 0x80u) { u->dll = v; break; }
        if (u->mcr & 0x10u) alpha_uart_rx_push (ctx, u_i, v);
        else if (ctx->tx_char) ctx->tx_char (u_i, v);
        else if (u_i == 0u) sim_putchar (v);
        if (u_i == 0u) alpha_smp_note_uart_activity ();
        u->lsr |= 0x60u;
        u->thre_int = 0u;
        alpha_uart_eval_irq (ctx, u_i);
        if (ctx->tx_units) {
            sim_cancel (&ctx->tx_units[u_i]);
            sim_activate (&ctx->tx_units[u_i], ctx->tx_units[u_i].wait);
            }
        break;
    case 1u:
        if (u->lcr & 0x80u) u->dlm = v;
        else {
            u->ier = v & 0x0Fu;
            if (u->ier & 0x02u) {
                if (ctx->tx_units) sim_cancel (&ctx->tx_units[u_i]);
                u->thre_int = 1u;
                }
            else {
                u->thre_int = 0u;
                if (ctx->tx_units) sim_cancel (&ctx->tx_units[u_i]);
                }
            alpha_uart_eval_irq (ctx, u_i);
            }
        break;
    case 2u:
        u->fcr = v;
        if (v & 0x02u) { u->rbr_head = u->rbr_tail = u->rbr_cnt = 0; u->lsr &= (uint8) ~0x01u; }
        alpha_uart_eval_irq (ctx, u_i);
        break;
    case 3u: u->lcr = v; break;
    case 4u: u->mcr = v & 0x1Fu; alpha_uart_eval_irq (ctx, u_i); break;
    case 7u: u->scr = v; break;
    }
}

t_stat alpha_uart_tx_svc (ALPHA_UART_CTX *ctx, uint32 idx)
{
uint32 u_i = idx & 1u;
if (ctx->ch[u_i].ier & 0x02u) {
    ctx->ch[u_i].thre_int = 1u;
    alpha_uart_eval_irq (ctx, u_i);
    }
return SCPE_OK;
}

/* ======================================================================
   MC146818 / DS1287 RTC Shared Helpers
   ====================================================================== */

uint8 alpha_rtc_enc (int v, t_bool bin)
{
if (bin) return (uint8) v;
return (uint8) (((v / 10) << 4) | (v % 10));
}

int alpha_rtc_dec (uint8 v, t_bool bin)
{
if (bin) return (int) v;
return (int) (((v >> 4) & 0x0Fu) * 10 + (v & 0x0Fu));
}
