/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * alpha_isa.h - Shared Legacy ISA Fabric for DEC Alpha PCI Boards
 *
 * Consolidates dual Intel 8259A PICs, 8254 PIT, MC146818/DS1287 RTC helpers,
 * and dual NS16550A UARTs (COM1/COM2) across alcor, miata, and clipper.
 * All state lives in explicit context structs so Phase 1 SMP/I/O threading
 * can attach per-subsystem mutexes cleanly.
 */

#ifndef ALPHA_ISA_H
#define ALPHA_ISA_H

#include "alpha_defs.h"

/* ---- Dual Intel 8259A PIC ---- */
typedef struct {
    uint8 irr;
    uint8 imr;
    uint8 isr;
    uint8 icw_step;
    uint8 icw[4];
    uint8 read_isr;
    uint8 auto_eoi;
} ALPHA_PIC_CHIP;

typedef struct {
    ALPHA_PIC_CHIP chip[2];
    uint8          elcr[2];
    void         (*set_out_irq)(t_bool active);
} ALPHA_PIC_CTX;

void  alpha_pic_reset (ALPHA_PIC_CTX *ctx);
void  alpha_pic_eval_irq (ALPHA_PIC_CTX *ctx);
void  alpha_pic_set_irq (ALPHA_PIC_CTX *ctx, uint32 irq, t_bool active);
uint8 alpha_pic_iack (ALPHA_PIC_CTX *ctx);
uint8 alpha_pic_iack_irq (ALPHA_PIC_CTX *ctx);
uint8 alpha_pic_rd (ALPHA_PIC_CTX *ctx, uint32 c, uint32 a);
void  alpha_pic_wr (ALPHA_PIC_CTX *ctx, uint32 c, uint32 a, uint8 v);

/* ---- Intel 8254 PIT ---- */
typedef struct {
    uint16 reload;
    uint16 count;
    uint16 latch;
    uint8  rw_mode;
    uint8  mode;
    uint8  r_msb;
    uint8  w_msb;
    uint8  latched;
    uint8  out;
} ALPHA_PIT_CH;

typedef struct {
    ALPHA_PIT_CH ch[3];
    uint8        port61;
    uint8        lpt_ctrl;
} ALPHA_PIT_CTX;

void  alpha_pit_reset (ALPHA_PIT_CTX *ctx);
uint8 alpha_pit_rd (ALPHA_PIT_CTX *ctx, uint32 port);
void  alpha_pit_wr (ALPHA_PIT_CTX *ctx, uint32 port, uint8 v);
uint8 alpha_pit_port61_rd (ALPHA_PIT_CTX *ctx);
void  alpha_pit_port61_wr (ALPHA_PIT_CTX *ctx, uint8 v);

/* ---- NS16550A Dual UART (COM1 / COM2) ---- */
#define ALPHA_UART_RX_FIFO_SZ   64u

typedef struct {
    uint8  rbr[ALPHA_UART_RX_FIFO_SZ];
    uint32 rbr_head;
    uint32 rbr_tail;
    uint32 rbr_cnt;
    uint8  ier;
    uint8  iir;
    uint8  lcr;
    uint8  mcr;
    uint8  lsr;
    uint8  msr;
    uint8  scr;
    uint8  dll;
    uint8  dlm;
    uint8  fcr;
    uint8  thre_int;
    uint32 irq;
} ALPHA_UART_CH;

typedef struct {
    ALPHA_UART_CH ch[2];
    UNIT         *tx_units;     /* Optional array of 2 TX defer units (COM1, COM2) */
    void        (*set_irq)(uint32 irq, t_bool active);
    void        (*tx_char)(uint32 idx, uint8 ch);  /* Optional override (NULL => COM1 sim_putchar) */
} ALPHA_UART_CTX;

void   alpha_uart_reset (ALPHA_UART_CTX *ctx);
void   alpha_uart_eval_irq (ALPHA_UART_CTX *ctx, uint32 idx);
void   alpha_uart_rx_push (ALPHA_UART_CTX *ctx, uint32 idx, uint8 ch);
uint8  alpha_uart_rd (ALPHA_UART_CTX *ctx, uint32 idx, uint32 reg);
void   alpha_uart_wr (ALPHA_UART_CTX *ctx, uint32 idx, uint32 reg, uint8 v);
t_stat alpha_uart_tx_svc (ALPHA_UART_CTX *ctx, uint32 idx);

/* ---- MC146818 / DS1287 RTC Shared Helpers ---- */
uint8 alpha_rtc_enc (int v, t_bool bin);
int   alpha_rtc_dec (uint8 v, t_bool bin);

#endif /* ALPHA_ISA_H */
