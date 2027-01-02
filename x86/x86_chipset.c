/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_chipset.c: Clean-room PC/AT chipset, memory/ROM/VGA text mapping,
 * COM1 16550 UART, dual 8259A PIC, 8254 PIT, MC146818 CMOS/RTC, i8042/A20,
 * primary IDE (0x1F0-0x1F7/0x3F6), and thin X86_BUS_CB callbacks.
 *
 * This file provides the thin bus callbacks so shared PC peripherals (such as
 * decoupled FD0/IDE/KBD/VGA/SB16 devices from alpha_periph.c) can be registered
 * with x86_register_periph() without coupling to Alpha headers.
 */

#include "x86_defs.h"
#include "x86_acpi.h"
#include "simh_zblk.h"
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
#include "sim_video.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if !defined(_WIN32)
#include <unistd.h>
#else
#include <io.h>
#endif

/* Strict lock ordering: x86_io_lock -> x86_apic_lock (never reverse).
 * x86_io_lock is recursive so internal device->PIC/DMA callbacks never deadlock.
 * HostFS slot lock (hostfs_slot_lock) is a leaf lock below x86_io_lock. */
static pthread_mutex_t x86_apic_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t x86_io_lock;
static pthread_once_t  x86_io_lock_once = PTHREAD_ONCE_INIT;
static pthread_cond_t  x86_io_cond = PTHREAD_COND_INITIALIZER;
static pthread_t       x86_io_thread;
static t_bool          x86_io_running = FALSE;
static _Atomic t_bool  x86_io_stop_flag = FALSE;
static _Atomic int32   x86_io_stop_reason = SCPE_OK;

static void x86_io_lock_init_fn (void)
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init (&attr);
    pthread_mutexattr_settype (&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init (&x86_io_lock, &attr);
    pthread_mutexattr_destroy (&attr);
}

void x86_io_lock_acquire (void)
{
    pthread_once (&x86_io_lock_once, x86_io_lock_init_fn);
    pthread_mutex_lock (&x86_io_lock);
}

void x86_io_lock_release (void)
{
    pthread_mutex_unlock (&x86_io_lock);
}

#define X86_MAX_PERIPHS     16
static const X86_PERIPH_OPS *x86_periphs[X86_MAX_PERIPHS];
static int x86_periph_count = 0;

/* [P8] Lazy 65536-entry port dispatch caches (width + direction):
 *   0 = unknown, 1 = chipset-only (skip periph scan), 2+i = x86_periphs[i]. */
static _Atomic uint8 x86_io_rd8_tab[65536];
static _Atomic uint8 x86_io_wr8_tab[65536];
static _Atomic uint8 x86_io_rd16_tab[65536];
static _Atomic uint8 x86_io_wr16_tab[65536];

void x86_io_port_tabs_clear (void)
{
    memset ((void *)x86_io_rd8_tab,  0, sizeof (x86_io_rd8_tab));
    memset ((void *)x86_io_wr8_tab,  0, sizeof (x86_io_wr8_tab));
    memset ((void *)x86_io_rd16_tab, 0, sizeof (x86_io_rd16_tab));
    memset ((void *)x86_io_wr16_tab, 0, sizeof (x86_io_wr16_tab));
}

static inline t_bool x86_io_periph_rd (uint16 port, uint32 size, uint32 *out, _Atomic uint8 *tab)
{
    uint8 ent = atomic_load_explicit (&tab[port], memory_order_relaxed);
    if (ent == 1u)
        return FALSE;
    if (ent >= 2u && (int)(ent - 2u) < x86_periph_count) {
        const X86_PERIPH_OPS *p = x86_periphs[ent - 2u];
        if (p->io_rd && p->io_rd (port, size, out))
            return TRUE;
    }
    for (int i = 0; i < x86_periph_count; i++) {
        if (x86_periphs[i]->io_rd && x86_periphs[i]->io_rd (port, size, out)) {
            atomic_store_explicit (&tab[port], (uint8)(2u + i), memory_order_relaxed);
            return TRUE;
        }
    }
    atomic_store_explicit (&tab[port], 1u, memory_order_relaxed);
    return FALSE;
}

static inline t_bool x86_io_periph_wr (uint16 port, uint32 val, uint32 size, _Atomic uint8 *tab)
{
    uint8 ent = atomic_load_explicit (&tab[port], memory_order_relaxed);
    if (ent == 1u)
        return FALSE;
    if (ent >= 2u && (int)(ent - 2u) < x86_periph_count) {
        const X86_PERIPH_OPS *p = x86_periphs[ent - 2u];
        if (p->io_wr && p->io_wr (port, val, size))
            return TRUE;
    }
    for (int i = 0; i < x86_periph_count; i++) {
        if (x86_periphs[i]->io_wr && x86_periphs[i]->io_wr (port, val, size)) {
            atomic_store_explicit (&tab[port], (uint8)(2u + i), memory_order_relaxed);
            return TRUE;
        }
    }
    atomic_store_explicit (&tab[port], 1u, memory_order_relaxed);
    return FALSE;
}

void x86_register_periph (const X86_PERIPH_OPS *ops)
{
    if (ops != NULL && x86_periph_count < X86_MAX_PERIPHS) {
        x86_periphs[x86_periph_count++] = ops;
        x86_io_port_tabs_clear ();
    }
}

/* =========================================================================
 * Dual 8259A Programmable Interrupt Controller (master 0x20/21, slave 0xA0/A1)
 * ========================================================================= */
typedef struct {
    uint8 irr;
    uint8 imr;
    uint8 isr;
    uint8 icw_step;
    uint8 icw[4];
    uint8 vec_base;
    t_bool read_isr;
} PIC8259;

static PIC8259 pic[2];

/* [P1] Lock-free per-CPU IRQ pending summary hints so x86_pic_has_irq() avoids
 * locking x86_io_lock / x86_apic_lock on every IF=1 instruction when idle. */
static _Atomic uint32 x86_pic_irq_hint = 0u;
static _Atomic uint32 x86_lapic_irq_hint[X86_MAX_CPUS];

static inline void pic_update_hint_locked (void)
{
    uint8 pend = (uint8)(pic[0].irr & ~pic[0].imr);
    uint32 has = 0u;
    for (int i = 0; i < 8; i++) {
        uint8 bit = (uint8)(1u << i);
        if (pic[0].isr & bit)
            break;
        if (pend & bit) {
            has = 1u;
            break;
        }
    }
    atomic_store_explicit (&x86_pic_irq_hint, has, memory_order_release);
}

static void pic_reset (void)
{
    memset (pic, 0, sizeof (pic));
    pic[0].vec_base = 0x08u;
    pic[1].vec_base = 0x70u;
    pic[0].imr = 0xFFu;
    pic[1].imr = 0xFFu;
    atomic_store_explicit (&x86_pic_irq_hint, 0u, memory_order_release);
}

static void   lapic_try_route_irq (uint32 irq);
static t_bool lapic_has_pending_irq (const X86_CPU_CTX *ctx);
static uint8  lapic_ack_pending_irq (X86_CPU_CTX *ctx);
static void   x86_ioapic_set_level (uint32 irq, t_bool level);
static _Atomic uint8 ioapic_line_level[24];    /* [B10] Current asserted state of each GSI 0..23 */

void x86_pic_set_irq (uint32 irq, t_bool level)
{
    if (irq >= 16u)
        return;
    if (level)
        x86_ioapic_set_level (irq, TRUE);
    else
        atomic_store_explicit (&ioapic_line_level[irq], 0u, memory_order_release);
    x86_io_lock_acquire ();
    PIC8259 *p = &pic[irq >> 3];
    uint8 bit = (uint8)(1u << (irq & 7u));
    if (level)
        p->irr |= bit;
    else
        p->irr &= (uint8)~bit;
    if (irq >= 8u) {
        if ((pic[1].irr & (uint8)~pic[1].imr & (uint8)~pic[1].isr) != 0)
            pic[0].irr |= (1u << 2);
        else
            pic[0].irr &= (uint8)~(1u << 2);
    }
    pic_update_hint_locked ();
    x86_io_lock_release ();
    if (level)
        x86_cpu_wake (0u);
}

t_bool x86_pic_has_irq (X86_CPU_CTX *ctx)
{
    uint32 cpu = ctx ? ctx->apic_id : 0u;
    if (cpu < X86_MAX_CPUS &&
        atomic_load_explicit (&x86_lapic_irq_hint[cpu], memory_order_acquire) != 0u &&
        lapic_has_pending_irq (ctx))
        return TRUE;
    if (cpu != 0u)
        return FALSE;
    if (atomic_load_explicit (&x86_pic_irq_hint, memory_order_acquire) == 0u)
        return FALSE;
    x86_io_lock_acquire ();
    uint8 pend = (uint8)(pic[0].irr & ~pic[0].imr);
    t_bool res = FALSE;
    for (int i = 0; i < 8; i++) {
        uint8 bit = (uint8)(1u << i);
        if (pic[0].isr & bit)
            break;              /* Higher or equal priority IRQ still in service */
        if (pend & bit) {
            res = TRUE;
            break;
        }
    }
    atomic_store_explicit (&x86_pic_irq_hint, res ? 1u : 0u, memory_order_release);
    x86_io_lock_release ();
    return res;
}

uint8 x86_pic_ack_irq (X86_CPU_CTX *ctx)
{
    uint8 apic_vec = lapic_ack_pending_irq (ctx);
    if (apic_vec != 0xFFu)
        return apic_vec;
    if (ctx->apic_id != 0u)
        return 0xFFu;
    x86_io_lock_acquire ();
    uint8 pend = (uint8)(pic[0].irr & ~pic[0].imr);
    uint8 out_vec = 0xFFu;
    for (int i = 0; i < 8; i++) {
        uint8 bit = (uint8)(1u << i);
        if (pic[0].isr & bit)
            break;              /* Higher or equal priority IRQ still in service */
        if (pend & bit) {
            if (i == 2) {
                uint8 spend = (uint8)(pic[1].irr & ~pic[1].imr);
                for (int j = 0; j < 8; j++) {
                    uint8 sbit = (uint8)(1u << j);
                    if (pic[1].isr & sbit)
                        goto done_ack;
                    if (spend & sbit) {
                        pic[1].irr &= (uint8)~sbit;
                        pic[1].isr |= sbit;
                        if ((pic[1].irr & (uint8)~pic[1].imr & (uint8)~pic[1].isr) == 0)
                            pic[0].irr &= (uint8)~(1u << 2);
                        pic[0].isr |= (1u << 2);
                        out_vec = (uint8)(pic[1].vec_base + j);
                        goto done_ack;
                    }
                }
                pic[0].irr &= (uint8)~(1u << 2);
                continue;
            }
            pic[0].irr &= (uint8)~bit;
            pic[0].isr |= bit;
            out_vec = (uint8)(pic[0].vec_base + i);
            break;
        }
    }
done_ack:
    pic_update_hint_locked ();
    x86_io_lock_release ();
    return out_vec;
}

void x86_pic_get_debug (uint8 *imr0, uint8 *irr0, uint8 *isr0,
                        uint8 *imr1, uint8 *irr1, uint8 *isr1)
{
    x86_io_lock_acquire ();
    if (imr0) *imr0 = pic[0].imr;
    if (irr0) *irr0 = pic[0].irr;
    if (isr0) *isr0 = pic[0].isr;
    if (imr1) *imr1 = pic[1].imr;
    if (irr1) *irr1 = pic[1].irr;
    if (isr1) *isr1 = pic[1].isr;
    x86_io_lock_release ();
}

static uint8 pic_rd (int idx, uint16 off)
{
    PIC8259 *p = &pic[idx];
    if (off == 0)
        return p->read_isr ? p->isr : p->irr;
    return p->imr;
}

static void pic_wr (int idx, uint16 off, uint8 val)
{
    PIC8259 *p = &pic[idx];
    if (off == 0) {
        if (val & 0x10u) {              /* ICW1 */
            p->icw[0] = val;
            p->icw_step = 1;
            p->isr = 0;
            p->irr = 0;
        } else if (val & 0x08u) {       /* OCW3 */
            if (val & 0x02u)
                p->read_isr = (val & 0x01u) != 0;
        } else {                        /* OCW2 */
            uint8 eoi = (uint8)(val >> 5);
            if (eoi == 1) {             /* non-specific EOI */
                for (int i = 0; i < 8; i++) {
                    if (p->isr & (1u << i)) {
                        p->isr &= (uint8)~(1u << i);
                        break;
                    }
                }
            } else if (eoi == 3) {      /* specific EOI */
                p->isr &= (uint8)~(1u << (val & 7u));
            }
            if (idx == 1) {
                if ((pic[1].irr & (uint8)~pic[1].imr & (uint8)~pic[1].isr) != 0)
                    pic[0].irr |= (1u << 2);
                else
                    pic[0].irr &= (uint8)~(1u << 2);
            }
        }
    } else {
        if (p->icw_step == 1) {         /* ICW2: vector base */
            p->vec_base = (uint8)(val & 0xF8u);
            p->icw[1] = val;
            p->icw_step = 2;
        } else if (p->icw_step == 2) {  /* ICW3 */
            p->icw[2] = val;
            p->icw_step = (p->icw[0] & 1u) ? 3 : 0;
        } else if (p->icw_step == 3) {  /* ICW4 */
            p->icw[3] = val;
            p->icw_step = 0;
        } else {                        /* OCW1: IMR */
            p->imr = val;
            if (idx == 1) {
                if ((pic[1].irr & (uint8)~pic[1].imr & (uint8)~pic[1].isr) != 0)
                    pic[0].irr |= (1u << 2);
                else
                    pic[0].irr &= (uint8)~(1u << 2);
            }
        }
    }
    pic_update_hint_locked ();
}

/* =========================================================================
 * 8254 Programmable Interval Timer (0x40-0x43)
 * ========================================================================= */
typedef struct {
    uint16   reload[3];
    uint16   count[3];
    uint16   latch[3];
    t_uint64 start_ns[3];
    t_uint64 start_insn[3];
    t_bool   latched[3];
    t_bool   wr_hi[3];
    t_bool   rd_hi[3];
    uint8    ctrl[3];
} PIT8254;

static PIT8254 pit;
static _Atomic uint32 x86_pit_steps = 0u;

static void pit_reset (void)
{
    memset (&pit, 0, sizeof (pit));
    atomic_store_explicit (&x86_pit_steps, 0u, memory_order_release);
}

static inline t_uint64 pit_elapsed_ticks (int ch)
{
    t_uint64 now = x86_monotonic_ns ();
    t_uint64 insn = x86_cpus[0].insn_count;
    if (pit.start_ns[ch] == 0ull) {
        pit.start_ns[ch] = now;
        pit.start_insn[ch] = insn;
    }
    t_uint64 ns = (now >= pit.start_ns[ch]) ? (now - pit.start_ns[ch]) : 0ull;
    t_uint64 wall_ticks = (ns / 1000000000ull) * 1193182ull +
                          ((ns % 1000000000ull) * 1193182ull) / 1000000000ull;
    if (ch == 0) {
        /* [8254] Enforce a 200 MHz PPro ceiling (at most 128 guest insns per
         * 1.193 MHz PIT tick) on ch0 so tight JIT polling loops (Win95C IOS/NDIS
         * KB192841) never divide-overflow while normal execution stays locked
         * to monotonic wall-clock time. */
        t_uint64 insn_delta = (insn >= pit.start_insn[0]) ? (insn - pit.start_insn[0]) : 0ull;
        t_uint64 insn_ticks = insn_delta >> 7;
        return (insn_ticks > wall_ticks) ? insn_ticks : wall_ticks;
    }
    return wall_ticks;
}

static uint16 pit_current_count (int ch)
{
    uint32 reload = pit.reload[ch] ? (uint32)pit.reload[ch] : 65536u;
    /* [8254] Drive all 3 PIT channels from the same monotonic wall-clock
     * 1.193182 MHz timebase as x86_io_thread_fn and the 200 MHz RDTSC so
     * Linux/BSD TSC calibration and timecounters stay phase-locked across
     * JIT/NOJIT and never drift or jump backwards. */
    t_uint64 delta = pit_elapsed_ticks (ch);
    uint8 mode = (uint8)((pit.ctrl[ch] >> 1) & 7u);
    if (mode == 0u || mode == 4u) {
        if (delta >= (t_uint64)reload)
            return 0u;
        return (uint16)((reload - (uint32)delta) & 0xFFFFu);
    }
    uint32 elapsed = (uint32)(delta % reload);
    return (uint16)((reload - elapsed) & 0xFFFFu);
}

/* [IBM-PCAT] Port 61h bit 5 reflects 8254 PIT channel 2 OUT2 state, polled by
 * Linux/BSD TSC calibration loops (pit_calibrate_tsc / delay()). */
static t_bool pit_ch2_out (void)
{
    uint32 reload = pit.reload[2] ? (uint32)pit.reload[2] : 65536u;
    uint8 mode = (uint8)((pit.ctrl[2] >> 1) & 7u);
    t_uint64 delta = pit_elapsed_ticks (2);
    if (mode == 0u || mode == 4u)
        return (delta >= (t_uint64)reload);
    if (mode == 3u)
        return ((delta % reload) < (reload >> 1));
    return TRUE;
}

static uint8 pit_rd (uint16 port)
{
    int ch = port & 3;
    if (ch == 3)
        return 0xFFu;
    uint16 v = pit.latched[ch] ? pit.latch[ch] : pit_current_count (ch);
    uint8 res = pit.rd_hi[ch] ? (uint8)(v >> 8) : (uint8)(v & 0xFFu);
    pit.rd_hi[ch] = !pit.rd_hi[ch];
    if (!pit.rd_hi[ch])
        pit.latched[ch] = FALSE;
    return res;
}

static void pit_wr (uint16 port, uint8 val)
{
    int ch = port & 3;
    if (ch == 3) {
        int c = (val >> 6) & 3;
        int rw = (val >> 4) & 3;
        if (c == 3)
            return;
        if (rw == 0) {
            pit.latch[c] = pit_current_count (c);
            pit.latched[c] = TRUE;
            pit.rd_hi[c] = FALSE;
        } else {
            pit.ctrl[c] = val;
            pit.wr_hi[c] = (rw == 2);
            pit.rd_hi[c] = (rw == 2);
        }
        return;
    }
    int rw = (pit.ctrl[ch] >> 4) & 3;
    t_bool loaded = FALSE;
    if (rw == 1) {
        pit.reload[ch] = (uint16)((pit.reload[ch] & 0xFF00u) | val);
        pit.count[ch] = pit.reload[ch];
        loaded = TRUE;
    } else if (rw == 2) {
        pit.reload[ch] = (uint16)((pit.reload[ch] & 0x00FFu) | ((uint16)val << 8));
        pit.count[ch] = pit.reload[ch];
        loaded = TRUE;
    } else {
        if (!pit.wr_hi[ch]) {
            pit.reload[ch] = (uint16)((pit.reload[ch] & 0xFF00u) | val);
            pit.wr_hi[ch] = TRUE;
        } else {
            pit.reload[ch] = (uint16)((pit.reload[ch] & 0x00FFu) | ((uint16)val << 8));
            pit.count[ch] = pit.reload[ch];
            pit.wr_hi[ch] = FALSE;
            loaded = TRUE;
        }
    }
    if (loaded) {
        pit.start_ns[ch] = x86_monotonic_ns ();
        pit.start_insn[ch] = x86_cpus[0].insn_count;
        if (ch == 0)
            atomic_store_explicit (&x86_pit_steps, 0u, memory_order_release);
    }
}

/* =========================================================================
 * MC146818 CMOS / Real-Time Clock (0x70-0x71)
 * ========================================================================= */
static uint8 cmos_idx = 0;
static uint8 cmos_ram[128];
static t_uint64 x86_next_rtc_ns = 0;
static t_int64  cmos_guest_offset = 0;  /* guest RTC - host wall clock (seconds) */
static time_t   cmos_last_sec = 0;

static t_uint64 cmos_rtc_period_ns (void)
{
    /* [MC146818] Reg A bits 3:0 rate selector (32.768 kHz timebase) */
    uint8 rs = cmos_ram[0x0Au] & 0x0Fu;
    if (rs == 0u)
        return 0ull;
    uint32 hz = (rs <= 2u) ? (512u >> rs) : (32768u >> (rs - 1u));
    if (hz == 0u)
        return 0ull;
    t_uint64 p = 1000000000ull / (t_uint64)hz;
    return (p < 1000000ull) ? 1000000ull : p; /* clamp >= 1 ms host tick */
}

static uint8 to_bcd (int v)
{
    if (v < 0) v = 0;
    if (v > 99) v = 99;
    return (uint8)(((v / 10) << 4) | (v % 10));
}

static int from_bcd (uint8 b)
{
    return ((b >> 4) & 0x0Fu) * 10 + (b & 0x0Fu);
}

static uint8 rtc_enc (int v, t_bool dm_bin)
{
    return dm_bin ? (uint8)(v & 0xFF) : to_bcd (v);
}

static int rtc_dec (uint8 raw, t_bool dm_bin)
{
    return dm_bin ? (int)raw : from_bcd (raw);
}

static void cmos_refresh_time (void)
{
    /* [MC146818] Reg B bit 7 (SET): freeze RTC updates while guest writes time */
    if (cmos_ram[0x0Bu] & 0x80u)
        return;
    time_t eff = time (NULL) + (time_t)cmos_guest_offset;
    if (eff == cmos_last_sec)
        return;
    struct tm tm_buf;
#if defined(_WIN32)
    struct tm *t = (localtime_s (&tm_buf, &eff) == 0) ? &tm_buf : NULL;
#else
    struct tm *t = localtime_r (&eff, &tm_buf);
#endif
    if (!t)
        return;
    cmos_last_sec = eff;
    t_bool dm_bin = (cmos_ram[0x0Bu] & 0x04u) != 0;
    t_bool hr_24  = (cmos_ram[0x0Bu] & 0x02u) != 0;
    int hr = t->tm_hour;
    uint8 hr_reg;
    if (hr_24) {
        hr_reg = rtc_enc (hr, dm_bin);
    } else {
        uint8 pm = (hr >= 12) ? 0x80u : 0x00u;
        int h12 = hr % 12;
        if (h12 == 0) h12 = 12;
        hr_reg = (uint8)(rtc_enc (h12, dm_bin) | pm);
    }
    cmos_ram[0x00] = rtc_enc (t->tm_sec, dm_bin);
    cmos_ram[0x02] = rtc_enc (t->tm_min, dm_bin);
    cmos_ram[0x04] = hr_reg;
    cmos_ram[0x06] = rtc_enc (t->tm_wday + 1, dm_bin);
    cmos_ram[0x07] = rtc_enc (t->tm_mday, dm_bin);
    cmos_ram[0x08] = rtc_enc (t->tm_mon + 1, dm_bin);
    cmos_ram[0x09] = rtc_enc (t->tm_year % 100, dm_bin);
    cmos_ram[0x32] = rtc_enc ((t->tm_year + 1900) / 100, dm_bin);
}

static void cmos_commit_guest_time (void)
{
    t_bool dm_bin = (cmos_ram[0x0Bu] & 0x04u) != 0;
    t_bool hr_24  = (cmos_ram[0x0Bu] & 0x02u) != 0;
    int sec = rtc_dec (cmos_ram[0x00], dm_bin);
    int min = rtc_dec (cmos_ram[0x02], dm_bin);
    uint8 hr_raw = cmos_ram[0x04];
    int hour;
    if (hr_24) {
        hour = rtc_dec (hr_raw, dm_bin);
    } else {
        t_bool pm = (hr_raw & 0x80u) != 0;
        hour = rtc_dec ((uint8)(hr_raw & 0x7Fu), dm_bin) % 12;
        if (pm) hour += 12;
    }
    int mday = rtc_dec (cmos_ram[0x07], dm_bin);
    int mon  = rtc_dec (cmos_ram[0x08], dm_bin);
    int yr   = rtc_dec (cmos_ram[0x09], dm_bin);
    int cent = rtc_dec (cmos_ram[0x32], dm_bin);
    int full_yr = (cent >= 19 && cent <= 21) ? (cent * 100 + yr) : ((yr < 70) ? (2000 + yr) : (1900 + yr));

    struct tm gt;
    memset (&gt, 0, sizeof (gt));
    gt.tm_sec   = sec;
    gt.tm_min   = min;
    gt.tm_hour  = hour;
    gt.tm_mday  = (mday >= 1 && mday <= 31) ? mday : 1;
    gt.tm_mon   = (mon >= 1 && mon <= 12) ? (mon - 1) : 0;
    gt.tm_year  = full_yr - 1900;
    gt.tm_isdst = -1;
    time_t gtime = mktime (&gt);
    if (gtime != (time_t)-1) {
        cmos_guest_offset = (t_int64)gtime - (t_int64)time (NULL);
        cmos_last_sec = 0;
    }
}

static void cmos_reset (void)
{
    /* Preserve valid FB-017 Setup NVRAM block (0x3C..0x3F) across warm resets
     * so Boot Order and Fast Boot edits saved with F10 survive reboot. */
    uint8 saved_sig  = cmos_ram[0x3Cu];
    uint8 saved_boot = cmos_ram[0x3Du];
    uint8 saved_flg  = cmos_ram[0x3Eu];
    uint8 saved_sum  = cmos_ram[0x3Fu];
    t_bool setup_ok  = (saved_sig == 0xA5u) && (saved_boot < 3u) &&
                       (((uint8)(saved_sig + saved_boot + saved_flg)) == saved_sum);

    memset (cmos_ram, 0, sizeof (cmos_ram));
    cmos_guest_offset = 0;
    cmos_last_sec = 0;
    cmos_ram[0x0A] = 0x26u;     /* 32.768 kHz timebase, 1024 Hz rate */
    cmos_ram[0x0B] = 0x02u;     /* 24-hour mode, BCD */
    cmos_ram[0x0D] = 0x80u;     /* CMOS battery valid */
    cmos_ram[0x10] = 0x40u;     /* Drive A: 1.44 MB 3.5" floppy, Drive B: none */
    cmos_ram[0x12] = 0xF0u;     /* Fixed disk C: extended type (reg 0x19) */
    cmos_ram[0x14] = 0x07u;     /* Equipment: 1 floppy, FPU, PS/2 pointing device, EGA/VGA */
    cmos_ram[0x15] = 0x80u;     /* 640 KB base memory (0x0280) */
    cmos_ram[0x16] = 0x02u;
    cmos_ram[0x19] = 47u;       /* Fixed disk C: user-defined type 47 */
    /* [IBM-PCAT] / [RBIL] CMOS 1Bh-23h: drive 0 user-defined (type 47)
     * parameters.  Must match INT 13h AH=08h, the INT 41h FDPT and IDENTIFY
     * (1024 cyl / 16 heads / 63 spt, 504 MB): Win95 ESDI_506.PDR reads the
     * type-47 CMOS geometry and, with these bytes left zero, logged
     * "ESDI head mismatch" and punted the disk to real-mode INT 13h
     * compatibility mode (every sector a V86 BIOS PIO round-trip). */
    cmos_ram[0x1B] = 0x00u;     /* cylinders 1024 (low)  */
    cmos_ram[0x1C] = 0x04u;     /* cylinders 1024 (high) */
    cmos_ram[0x1D] = 16u;       /* heads */
    cmos_ram[0x1E] = 0xFFu;     /* write precomp: none (FFFFh) */
    cmos_ram[0x1F] = 0xFFu;
    cmos_ram[0x20] = 0xC8u;     /* control: no retries/ECC, >8 heads */
    cmos_ram[0x21] = 0x00u;     /* landing zone 1024 */
    cmos_ram[0x22] = 0x04u;
    cmos_ram[0x23] = 63u;       /* sectors per track */
    uint32 ext_kb = (x86_sys.mem_size > 0x100000u) ? ((x86_sys.mem_size - 0x100000u) / 1024u) : 0u;
    if (ext_kb > 0xFFFFu)
        ext_kb = 0xFFFFu;
    cmos_ram[0x17] = (uint8)(ext_kb & 0xFFu);
    cmos_ram[0x18] = (uint8)((ext_kb >> 8) & 0xFFu);
    cmos_ram[0x30] = cmos_ram[0x17];
    cmos_ram[0x31] = cmos_ram[0x18];
    /* [IBM-PCAT] / [RBIL] CMOS 34h-35h: extended memory above 16 MB in 64 KB blocks. */
    {
        uint32 ext16_64k = (x86_sys.mem_size > 0x1000000u)
            ? ((x86_sys.mem_size - 0x1000000u) / 65536u) : 0u;
        if (ext16_64k > 0xFFFFu)
            ext16_64k = 0xFFFFu;
        cmos_ram[0x34] = (uint8)(ext16_64k & 0xFFu);
        cmos_ram[0x35] = (uint8)((ext16_64k >> 8) & 0xFFu);
    }
    {
        /* [IBM-PCAT] CMOS 2Eh-2Fh: 16-bit sum of bytes 10h-2Dh (big-endian). */
        uint16 sum = 0;
        for (int i = 0x10; i <= 0x2D; i++)
            sum = (uint16)(sum + cmos_ram[i]);
        cmos_ram[0x2E] = (uint8)(sum >> 8);
        cmos_ram[0x2F] = (uint8)(sum & 0xFFu);
    }
    /* CMOS 0x5F: live extra-CPU count (NCPUS - 1) for dynamic BIOS POST readout. */
    cmos_ram[0x5F] = (uint8)((x86_sys.ncpus > 0u) ? (x86_sys.ncpus - 1u) : 0u);
    /* FB-017 Setup NVRAM block (0x3C..0x3F): preserve across warm reset if valid,
     * otherwise initialize default Boot Order (FD->HDD->CD) + FASTBOOT state. */
    if (setup_ok) {
        cmos_ram[0x3Cu] = saved_sig;
        cmos_ram[0x3Du] = saved_boot;
        cmos_ram[0x3Eu] = saved_flg;
        cmos_ram[0x3Fu] = saved_sum;
    } else {
        cmos_ram[0x3Cu] = 0xA5u;
        cmos_ram[0x3Du] = 2u;   /* Default: Floppy -> HDD -> CD-ROM */
        cmos_ram[0x3Eu] = x86_sys.nofastboot ? 0x00u : 0x01u;
        cmos_ram[0x3Fu] = (uint8)(cmos_ram[0x3Cu] + cmos_ram[0x3Du] + cmos_ram[0x3Eu]);
    }
    cmos_refresh_time ();
}

void x86_cmos_set_fastboot (t_bool enable)
{
    uint8 boot = (cmos_ram[0x3Cu] == 0xA5u && cmos_ram[0x3Du] < 3u) ? cmos_ram[0x3Du] : 2u;
    cmos_ram[0x3Cu] = 0xA5u;
    cmos_ram[0x3Du] = boot;
    cmos_ram[0x3Eu] = enable ? 0x01u : 0x00u;
    cmos_ram[0x3Fu] = (uint8)(cmos_ram[0x3Cu] + cmos_ram[0x3Du] + cmos_ram[0x3Eu]);
}

/* =========================================================================
 * 2 x NS16550A Serial Ports (COM1-COM2) + USRobotics Modem on COM2
 *   COM1: 0x3F8-0x3FF (IRQ 4) - wired to SIMH console
 *   COM2: 0x2F8-0x2FF (IRQ 3) - wired to USRobotics Sportster 56k AT modem
 * Legacy ISA COM3/COM4 are omitted so Windows 2000 Device Manager does
 * not mark COM1-COM4 with non-shared ISA IRQ 4/3 conflicts; expansion ports
 * are provided by the OX16PCI954 PCI quad-UART card (MSER, shared INTA#).
 * ========================================================================= */
#define X86_NUM_UARTS       2
#define MODEM_BUF_SIZE      256

static const uint16 uart_bases[X86_NUM_UARTS] = { 0x3F8u, 0x2F8u };
static const uint32 uart_irqs[X86_NUM_UARTS]  = { 4u, 3u };

typedef struct {
    uint8  ier, iir, lcr, mcr, scr, dll, dlm;
    t_bool tx_irq_pending;
    uint8  rx_buf[MODEM_BUF_SIZE];
    uint32 rx_head, rx_tail;
} X86_UART;

static X86_UART uarts[X86_NUM_UARTS];

/* USRobotics Sportster/Courier Hayes AT modem state (attached to COM2) */
static struct {
    char   cmd[80];
    int    cmd_len;
    t_bool echo;
    t_bool verbose;
    t_bool online;
} usr_modem = { "", 0, TRUE, TRUE, FALSE };

static void uart_rx_push (int idx, uint8 b)
{
    X86_UART *u = &uarts[idx];
    uint32 next = (u->rx_head + 1u) % MODEM_BUF_SIZE;
    if (next != u->rx_tail) {
        u->rx_buf[u->rx_head] = b;
        u->rx_head = next;
        if (u->ier & 0x01u)
            x86_pic_set_irq (uart_irqs[idx], TRUE);
    }
}

static t_bool uart_rx_has (int idx)
{
    return uarts[idx].rx_head != uarts[idx].rx_tail;
}

static uint8 uart_rx_pop (int idx)
{
    X86_UART *u = &uarts[idx];
    if (u->rx_head == u->rx_tail)
        return 0;
    uint8 b = u->rx_buf[u->rx_tail];
    u->rx_tail = (u->rx_tail + 1u) % MODEM_BUF_SIZE;
    if (u->rx_head == u->rx_tail)
        x86_pic_set_irq (uart_irqs[idx], FALSE);
    return b;
}

static void modem_reply (const char *s)
{
    while (*s)
        uart_rx_push (1, (uint8)*s++);
}

static void modem_reset (void)
{
    memset (&usr_modem, 0, sizeof (usr_modem));
    usr_modem.echo = TRUE;
    usr_modem.verbose = TRUE;
}

static void modem_exec_cmd (const char *cmd)
{
    if (cmd[0] != 'A' && cmd[0] != 'a')
        return;
    if (cmd[1] != 'T' && cmd[1] != 't')
        return;
    const char *p = cmd + 2;
    if (*p == '\0') {
        modem_reply (usr_modem.verbose ? "\r\nOK\r\n" : "0\r");
        return;
    }
    if (*p == 'Z' || *p == 'z') {
        modem_reset ();
        modem_reply (usr_modem.verbose ? "\r\nOK\r\n" : "0\r");
        return;
    }
    if (*p == 'E' || *p == 'e') {
        usr_modem.echo = (p[1] != '0');
        modem_reply (usr_modem.verbose ? "\r\nOK\r\n" : "0\r");
        return;
    }
    if (*p == 'V' || *p == 'v') {
        usr_modem.verbose = (p[1] != '0');
        modem_reply (usr_modem.verbose ? "\r\nOK\r\n" : "0\r");
        return;
    }
    if (*p == 'I' || *p == 'i') {
        char id = p[1];
        if (id == '0' || id == '\0')
            modem_reply ("\r\n5601\r\nOK\r\n");
        else if (id == '3')
            modem_reply ("\r\nU.S. Robotics 56K FAX EXT V4.12.4\r\nOK\r\n");
        else if (id == '4')
            modem_reply ("\r\nU.S. Robotics Sportster 56000 Settings\r\nOK\r\n");
        else
            modem_reply ("\r\nUSRobotics Sportster 56K\r\nOK\r\n");
        return;
    }
    if (*p == 'D' || *p == 'd') {
        modem_reply ("\r\nNO CARRIER\r\n");
        return;
    }
    if (*p == 'H' || *p == 'h') {
        usr_modem.online = FALSE;
        modem_reply (usr_modem.verbose ? "\r\nOK\r\n" : "0\r");
        return;
    }
    modem_reply (usr_modem.verbose ? "\r\nOK\r\n" : "0\r");
}

static void modem_tx_byte (uint8 val)
{
    if (usr_modem.echo)
        uart_rx_push (1, val);
    if (val == '\r' || val == '\n') {
        if (usr_modem.cmd_len > 0) {
            usr_modem.cmd[usr_modem.cmd_len] = '\0';
            modem_exec_cmd (usr_modem.cmd);
            usr_modem.cmd_len = 0;
        }
    } else if (val == 0x08 || val == 0x7F) {
        if (usr_modem.cmd_len > 0)
            usr_modem.cmd_len--;
    } else if (usr_modem.cmd_len < (int)sizeof (usr_modem.cmd) - 1) {
        usr_modem.cmd[usr_modem.cmd_len++] = (char)val;
    }
}

static void uarts_reset (void)
{
    memset (uarts, 0, sizeof (uarts));
    for (int i = 0; i < X86_NUM_UARTS; i++) {
        uarts[i].iir = 0xC1u;
        uarts[i].dll = 1;
    }
    modem_reset ();
}

static void uart_update_irq (int idx)
{
    X86_UART *u = &uarts[idx];
    t_bool rx = (u->rx_head != u->rx_tail) && ((u->ier & 0x01u) != 0);
    t_bool tx = u->tx_irq_pending && ((u->ier & 0x02u) != 0);
    if (rx || tx) {
        if ((u->mcr & 0x08u) || idx == 0)
            x86_pic_set_irq (uart_irqs[idx], TRUE);
        else
            x86_pic_set_irq (uart_irqs[idx], FALSE);
    } else {
        x86_pic_set_irq (uart_irqs[idx], FALSE);
    }
}

static uint8 uart_rd (int idx, uint16 off)
{
    X86_UART *u = &uarts[idx];
    switch (off) {
    case 0:
        if (u->lcr & 0x80u)
            return u->dll;
        if (idx == 0 && !uart_rx_has (0)) {
            int32 ch = sim_poll_kbd ();
            if (ch & SCPE_KFLAG)
                uart_rx_push (0, (uint8)(ch & 0xFF));
        }
        return uart_rx_pop (idx);
    case 1:
        return (u->lcr & 0x80u) ? u->dlm : u->ier;
    case 2:
        if (uart_rx_has (idx) && (u->ier & 0x01u))
            return 0xC4u;
        if (u->tx_irq_pending && (u->ier & 0x02u)) {
            /* [NS16550D] §8.6.2 reading IIR clears THRE interrupt */
            u->tx_irq_pending = FALSE;
            uart_update_irq (idx);
            return 0xC2u;
        }
        return 0xC1u;
    case 3:
        return u->lcr;
    case 4:
        return u->mcr;
    case 5: {
        uint8 lsr = 0x60u;      /* THRE | TEMT always ready */
        if (idx == 0 && !uart_rx_has (0)) {
            int32 ch = sim_poll_kbd ();
            if (ch & SCPE_KFLAG)
                uart_rx_push (0, (uint8)(ch & 0xFF));
        }
        if (uart_rx_has (idx))
            lsr |= 0x01u;
        return lsr;
    }
    case 6:
        return (idx == 1) ? 0x30u : 0xB0u; /* COM2 modem: DSR | CTS */
    case 7:
        return u->scr;
    default:
        return 0xFFu;
    }
}

static void uart_wr (int idx, uint16 off, uint8 val)
{
    X86_UART *u = &uarts[idx];
    switch (off) {
    case 0:
        if (u->lcr & 0x80u) {
            u->dll = val;
        } else if (u->mcr & 0x10u) {
            uart_rx_push (idx, val);    /* 16550 local loopback mode */
        } else if (idx == 0) {
            sim_putchar (val);
            u->tx_irq_pending = TRUE;
            uart_update_irq (idx);
        } else if (idx == 1) {
            modem_tx_byte (val);
            u->tx_irq_pending = TRUE;
            uart_update_irq (idx);
        }
        break;
    case 1:
        if (u->lcr & 0x80u) {
            u->dlm = val;
        } else {
            uint8 old_ier = u->ier;
            u->ier = val;
            if ((val & 0x02u) && !(old_ier & 0x02u))
                u->tx_irq_pending = TRUE;
            else if (!(val & 0x02u))
                u->tx_irq_pending = FALSE;
            uart_update_irq (idx);
        }
        break;
    case 3:
        u->lcr = val;
        break;
    case 4:
        u->mcr = val;
        uart_update_irq (idx);
        break;
    case 7:
        u->scr = val;
        break;
    default:
        break;
    }
}

static int uart_match_port (uint16 port, uint16 *off)
{
    for (int i = 0; i < X86_NUM_UARTS; i++) {
        if (port >= uart_bases[i] && port <= (uint16)(uart_bases[i] + 7u)) {
            *off = (uint16)(port - uart_bases[i]);
            return i;
        }
    }
    return -1;
}

/* =========================================================================
 * i8042 PS/2 Keyboard stub & A20 gate (0x60, 0x64, 0x92)
 * ========================================================================= */
static uint8 kbd_port61 = 0;

/* =========================================================================
 * VGA text-mode CRTC stub (0x3D4-0x3D5, 0x3DA)
 * ========================================================================= */
static uint8 vga_crtc_idx = 0;
static uint8 vga_crtc[32];
static uint8 vga_status = 0;

/* =========================================================================
 * Dual-Channel Primary/Secondary IDE Controller (0x1F0/0x3F6 IRQ 14 and
 * 0x170/0x376 IRQ 15) backed by sim_disk (4 units: IDE0-IDE3).
 *   IDE0 (Primary Master):   ATA Hard Disk (C:, DL=0x80)
 *   IDE1 (Primary Slave):    ATAPI CD-ROM
 *   IDE2 (Secondary Master): ATAPI CD-ROM
 *   IDE3 (Secondary Slave):  ATA Hard Disk
 * Supports IDENTIFY DEVICE (0xEC), IDENTIFY PACKET DEVICE (0xA1),
 * ATAPI PACKET (0xA0), DEVICE RESET (0x08), READ/WRITE SECTORS (0x20/0x30),
 * and SET FEATURES (0xEF).
 * Reference: ANSI ATA-2 (X3.279-1996) & SFF-8020i ATAPI Specification.
 * ========================================================================= */
#define IDE_SR_BSY          0x80u
#define IDE_SR_DRDY         0x40u
#define IDE_SR_DSC          0x10u
#define IDE_SR_DRQ          0x08u
#define IDE_SR_ERR          0x01u

typedef struct {
    uint8  error;
    uint8  features;
    uint8  sec_cnt;
    uint8  sec_num;
    uint8  cyl_lo;
    uint8  cyl_hi;
    uint8  drive_head;
    uint8  status;
    uint8  ctrl;
    uint8  buf[2048];
    uint32 buf_pos;
    uint32 buf_len;
    t_bool buf_write;
    t_bool atapi_cdb_wait;
    t_bool atapi_data_read;
    t_bool sig_valid;       /* per-drive reset/diag signature active on 0x1F6 switch */
    uint32 sec_rem;
    t_uint64 cur_lba;
    uint8  sense_key;
    uint8  sense_asc;
} X86_IDE;

static X86_IDE ide_ch[2];

static UNIT ide_units[4] = {
    { UDATA (NULL, UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0) }
};

/* Layer 1 SIMH-ZBLK container tracking per IDE unit (raw .img/.iso pass through). */
static uint32 ide_zblk_id[4] = {
    SIMH_BLKIO_INVALID_ID, SIMH_BLKIO_INVALID_ID,
    SIMH_BLKIO_INVALID_ID, SIMH_BLKIO_INVALID_ID
};
static t_bool ide_is_zblk[4] = { FALSE, FALSE, FALSE, FALSE };

/* FB-030: Authentic 1996-2000 PC IDE/ATAPI identity presets (PERIPHERAL_IDENTITY_CATALOG.md §2.4).
 * When unset (model_idx == -1), exact legacy default IDENTIFY strings are preserved. */
typedef struct {
    const char *preset;
    const char *model;
    const char *serial;
    const char *fw;
    t_bool      is_atapi;
} X86_IDE_PRESET;

static const X86_IDE_PRESET ide_presets[] = {
    { "pc_ata_2g",    "WDC AC22100H",             "SNPC-2G00001", "12.01A12", FALSE },
    { "pc_ata_3g",    "QUANTUM FIREBALL_TM3200A", "SNPC-3G00001", "A6B.2400", FALSE },
    { "pc_ata_4g",    "WDC AC34000L",             "SNPC-4G00001", "21.01N21", FALSE },
    { "pc_ata_8g",    "MAXTOR 90845D4",           "SNPC-8G00001", "GAS54112", FALSE },
    { "pc_ata_10g",   "IBM-DTTA-351010",          "SNPC-10G0001", "T56OA7A3", FALSE },
    { "pc_atapi_32x", "NEC CDR-2800A",            "SNPC-CD32001", "1.04",     TRUE  },
};

static int ide_model_preset[4] = { -1, -1, -1, -1 };

static int ide_unit_idx (const UNIT *uptr)
{
    int idx = (int)(uptr - ide_units);
    return (idx >= 0 && idx < 4) ? idx : -1;
}

static t_stat ide_blk_rdsect (UNIT *u, t_lba lba, uint8 *buf, uint32 *out_done, uint32 nsect)
{
    int idx = ide_unit_idx (u);
    if (idx >= 0 && ide_is_zblk[idx] && ide_zblk_id[idx] != SIMH_BLKIO_INVALID_ID) {
        uint32 bytes = nsect * 512u;
        int rc = simh_blkio_read_sync (ide_zblk_id[idx], (uint64_t)lba * 512ull, bytes, buf);
        if (rc != 0) {
            if (out_done) *out_done = 0u;
            return SCPE_IOERR;
        }
        if (out_done) *out_done = nsect;
        return SCPE_OK;
    }
    return sim_disk_rdsect (u, lba, buf, out_done, nsect);
}

static t_stat ide_blk_wrsect (UNIT *u, t_lba lba, const uint8 *buf, uint32 *out_done, uint32 nsect)
{
    int idx = ide_unit_idx (u);
    if (idx >= 0 && ide_is_zblk[idx] && ide_zblk_id[idx] != SIMH_BLKIO_INVALID_ID) {
        uint32 bytes = nsect * 512u;
        int rc = simh_blkio_write_sync (ide_zblk_id[idx], (uint64_t)lba * 512ull, bytes, buf);
        if (rc != 0) {
            if (out_done) *out_done = 0u;
            return SCPE_IOERR;
        }
        if (out_done) *out_done = nsect;
        return SCPE_OK;
    }
    return sim_disk_wrsect (u, lba, (uint8 *)(uintptr_t)buf, out_done, nsect);
}

static void ide_blk_flush (UNIT *u)
{
    int idx = ide_unit_idx (u);
    if (idx >= 0 && ide_is_zblk[idx] && ide_zblk_id[idx] != SIMH_BLKIO_INVALID_ID) {
        (void)simh_blkio_flush_sync (ide_zblk_id[idx]);
        return;
    }
    if (u->io_flush)
        u->io_flush (u);
}

static t_stat ide_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)val;
    (void)desc;
    int idx = ide_unit_idx (uptr);
    if (idx < 0 || !cptr || !*cptr)
        return SCPE_ARG;
    if (strcmp (cptr, "default") == 0 || strcmp (cptr, "DEFAULT") == 0) {
        ide_model_preset[idx] = -1;
        return SCPE_OK;
    }
    for (size_t i = 0; i < sizeof (ide_presets) / sizeof (ide_presets[0]); i++) {
#ifdef _WIN32
        if (_stricmp (cptr, ide_presets[i].preset) == 0) {
#else
        if (strcasecmp (cptr, ide_presets[i].preset) == 0) {
#endif
            ide_model_preset[idx] = (int)i;
            return SCPE_OK;
        }
    }
    return SCPE_ARG;
}

static t_stat ide_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)val;
    (void)desc;
    int idx = ide_unit_idx (uptr);
    if (idx < 0)
        return SCPE_ARG;
    int p = ide_model_preset[idx];
    if (p >= 0)
        fprintf (st, "MODEL=%s (%s)%s", ide_presets[p].preset, ide_presets[p].model,
                 ide_is_zblk[idx] ? " [SMHZBLK1]" : "");
    else
        fprintf (st, "MODEL=default%s", ide_is_zblk[idx] ? " [SMHZBLK1]" : "");
    return SCPE_OK;
}

static MTAB ide_mod[] = {
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL",
      &ide_set_model, &ide_show_model, NULL,
      "Set IDE/ATAPI identity preset (pc_ata_2g/3g/4g/8g/10g, pc_atapi_32x, default)" },
    { 0 }
};

static inline uint32 ide_irq_num (int ch)
{
    return (ch == 0) ? 14u : 15u;
}

/*
 * Deferred INTRQ with BSY window.  [ATA2] §9 (PIO data-in/out protocols): the
 * device sets BSY after a command is written and asserts INTRQ only once it is
 * ready, some time after the host's OUT to the command register returns.
 * Asserting INTRQ synchronously inside that OUT let the interrupt arrive
 * before Win95 ESDI_506.PDR had armed its completion wait, so its probe read
 * failed ("ESDI access to drive failed (IRQ?), so punting" in IOS.LOG) and the
 * disk fell back to slow real-mode INT 13h compatibility mode.  The countdown
 * is in guest instructions (x86_chipset_tick); a halted CPU flushes it at once
 * (x86_ide_flush_irq) so HLT-parked guests never wait on wall-clock ticks.
 */
#define IDE_DBG_CMD         0x0001u
#define IDE_DBG_ATAPI       0x0002u
#define IDE_DBG_APIC        0x0004u
#define IDE_DBG_REG         0x0008u
extern DEVICE ide_dev;

#define IDE_IRQ_DELAY_STEPS 256u
static uint32 ide_irq_delay[2];

static void ide_raise_irq (int ch)
{
    ide_irq_delay[ch] = IDE_IRQ_DELAY_STEPS;
}

static uint8 ide_status_view (int ch, uint8 st)
{
    /* Report BSY (and hide DRQ) until the deferred INTRQ fires. */
    return ide_irq_delay[ch] ? (uint8)((st & (uint8)~IDE_SR_DRQ) | 0x80u) : st;
}

static void ide_irq_advance (uint32 steps)
{
    int fire[2] = { 0, 0 };
    x86_io_lock_acquire ();
    for (int ch = 0; ch < 2; ch++) {
        if (ide_irq_delay[ch]) {
            if (ide_irq_delay[ch] <= steps) {
                ide_irq_delay[ch] = 0;
                fire[ch] = 1;
            } else {
                ide_irq_delay[ch] -= steps;
            }
        }
    }
    x86_io_lock_release ();
    for (int ch = 0; ch < 2; ch++)
        if (fire[ch] && (ide_ch[ch].ctrl & 0x02u) == 0u) { /* [ATA2] gate INTRQ on nIEN */
            x86_pic_set_irq (ide_irq_num (ch), FALSE);
            x86_pic_set_irq (ide_irq_num (ch), TRUE);
            sim_debug (IDE_DBG_REG, &ide_dev,
                       "INTRQ ch%d asserted: PIC0 imr=%02X irr=%02X isr=%02X PIC1 imr=%02X irr=%02X isr=%02X\n",
                       ch, pic[0].imr, pic[0].irr, pic[0].isr, pic[1].imr, pic[1].irr, pic[1].isr);
        }
}

t_bool x86_ide_flush_irq (void)
{
    if (!ide_irq_delay[0] && !ide_irq_delay[1])
        return FALSE;
    ide_irq_advance (0xFFFFFFFFu);
    return TRUE;
}

static inline t_bool ide_is_atapi (int ch, int dev)
{
    /* IDE1 (Primary Slave) and IDE2 (Secondary Master) act as ATAPI CD-ROMs */
    return (ch == 0 && dev == 1) || (ch == 1 && dev == 0);
}

static t_stat ide_attach (UNIT *uptr, CONST char *cptr)
{
    int idx = ide_unit_idx (uptr);
    if (idx >= 0 && simh_zblk_is_zblk_path (cptr)) {
        t_bool ro = ((uptr->flags & UNIT_RO) != 0) || ((sim_switches & SWMASK ('R')) != 0);
        int flags = ro ? O_RDONLY : O_RDWR;
#ifdef _WIN32
        flags |= _O_BINARY;
#endif
        int fd = open (cptr, flags);
        if (fd < 0 && !ro) {
            ro = TRUE;
            flags = O_RDONLY;
#ifdef _WIN32
            flags |= _O_BINARY;
#endif
            fd = open (cptr, flags);
        }
        if (fd < 0)
            return SCPE_OPENERR;
        uint32 blk_id = SIMH_BLKIO_INVALID_ID;
        bool is_zblk = false;
        uint64_t raw_sz = 0u;
        int rc = simh_zblk_open_auto_fd (fd, raw_sz, false, ro, &blk_id, &is_zblk);
        close (fd);
        if (rc != 0 || !is_zblk)
            return SCPE_OPENERR;
        if (ide_zblk_id[idx] != SIMH_BLKIO_INVALID_ID)
            simh_blkio_close (ide_zblk_id[idx]);
        ide_zblk_id[idx] = blk_id;
        ide_is_zblk[idx] = TRUE;
        uptr->capac = (t_addr)simh_blkio_get_capacity (blk_id);
        uptr->filename = (char *)calloc (CBUFSIZE, sizeof (char));
        if (uptr->filename)
            strncpy (uptr->filename, cptr, CBUFSIZE - 1);
        uptr->flags |= UNIT_ATT;
        if (ro)
            uptr->flags |= UNIT_RO;
        else
            uptr->flags &= ~UNIT_RO;
        return SCPE_OK;
    }
    if (idx >= 0 && ide_is_zblk[idx]) {
        if (ide_zblk_id[idx] != SIMH_BLKIO_INVALID_ID)
            simh_blkio_close (ide_zblk_id[idx]);
        ide_zblk_id[idx] = SIMH_BLKIO_INVALID_ID;
        ide_is_zblk[idx] = FALSE;
    }
    /* Pre-size capacity so sim_disk_attach accepts arbitrary ISO/disk images */
    FILE *tf = sim_fopen (cptr, "rb");
    if (tf) {
        uptr->capac = (t_addr)sim_fsize_ex (tf);
        fclose (tf);
    }
    return sim_disk_attach (uptr, cptr, 512, 1, TRUE, 0, "IDE", 0, 0);
}

static t_stat ide_detach (UNIT *uptr)
{
    int idx = ide_unit_idx (uptr);
    if (idx >= 0 && ide_is_zblk[idx]) {
        if (ide_zblk_id[idx] != SIMH_BLKIO_INVALID_ID)
            simh_blkio_close (ide_zblk_id[idx]);
        ide_zblk_id[idx] = SIMH_BLKIO_INVALID_ID;
        ide_is_zblk[idx] = FALSE;
        free (uptr->filename);
        uptr->filename = NULL;
        uptr->flags &= ~(UNIT_ATT | UNIT_RO);
        return SCPE_OK;
    }
    return sim_disk_detach (uptr);
}

static void ide_load_sig (int ch)
{
    X86_IDE *ide = &ide_ch[ch];
    int dev = (ide->drive_head >> 4) & 1;
    UNIT *u = &ide_units[ch * 2 + dev];
    ide->sec_cnt = 1;
    ide->sec_num = 1;
    if (ide_is_atapi (ch, dev) && (u->flags & UNIT_ATT)) {
        /* ATAPI CD-ROM signature (0xEB14) so OAKCDROM.SYS detects CD-ROM */
        ide->cyl_lo = 0x14u;
        ide->cyl_hi = 0xEBu;
    } else {
        ide->cyl_lo = 0x00u;
        ide->cyl_hi = 0x00u;
    }
}

static inline t_bool ide_ch_has_drive (int ch)
{
    return ((ide_units[ch * 2].flags & UNIT_ATT) != 0) ||
           ((ide_units[ch * 2 + 1].flags & UNIT_ATT) != 0);
}

static void ide_reset_ch (int ch)
{
    X86_IDE *ide = &ide_ch[ch];
    memset (ide, 0, sizeof (*ide));
    ide_irq_delay[ch] = 0;
    if (!ide_ch_has_drive (ch)) {
        ide->status = 0xFFu;
        return;
    }
    ide->drive_head = 0xA0u;
    ide->error = 0x01u;     /* [ATA2] §8.10 reset diagnostic passed */
    ide->status = IDE_SR_DRDY | IDE_SR_DSC;
    ide->sig_valid = TRUE;
    ide_load_sig (ch);
}

static t_stat ide_reset (DEVICE *dptr)
{
    (void)dptr;
    ide_reset_ch (0);
    ide_reset_ch (1);
    return SCPE_OK;
}

static t_uint64 ide_calc_lba (int ch, UNIT *u)
{
    X86_IDE *ide = &ide_ch[ch];
    if (ide->drive_head & 0x40u) {
        return (t_uint64)(ide->sec_num) |
               ((t_uint64)ide->cyl_lo << 8) |
               ((t_uint64)ide->cyl_hi << 16) |
               ((t_uint64)(ide->drive_head & 0x0Fu) << 24);
    }
    /* Match CHS geometry to attached image:
     * 1.44 MB floppy (1,474,560 B) uses 2 heads x 18 spt;
     * hard disks use standard 16 heads x 63 spt. */
    uint32 heads = 16u;
    uint32 spt   = 63u;
    if (u && u->capac == 1474560u) {
        heads = 2u;
        spt   = 18u;
    } else if (u && u->capac == 737280u) {
        heads = 2u;
        spt   = 9u;
    }
    uint32 cyl = (uint32)ide->cyl_lo | ((uint32)ide->cyl_hi << 8);
    uint32 head = ide->drive_head & 0x0Fu;
    uint32 sec = ide->sec_num ? ide->sec_num : 1u;
    return ((t_uint64)cyl * heads + head) * spt + (sec - 1ull);
}

static void ide_put_str (uint16 *w, int start, int nwords, const char *s)
{
    size_t len = strlen (s);
    for (int i = 0; i < nwords; i++) {
        uint8 hi = ((size_t)(i * 2) < len) ? (uint8)s[i * 2] : ' ';
        uint8 lo = ((size_t)(i * 2 + 1) < len) ? (uint8)s[i * 2 + 1] : ' ';
        w[start + i] = (uint16)(((uint16)hi << 8) | lo);
    }
}


static DEBTAB ide_debug[] = {
    { "CMD",   IDE_DBG_CMD,   "IDE ATA commands" },
    { "ATAPI", IDE_DBG_ATAPI, "ATAPI CDB commands" },
    { "APIC",  IDE_DBG_APIC,  "IOAPIC/LAPIC IRQ routing" },
    { "REG",   IDE_DBG_REG,   "IDE task-file register reads/writes (non-data)" },
    { NULL, 0 }
};

DEVICE ide_dev;

static void ide_read_atapi_sector (int ch, UNIT *u)
{
    X86_IDE *ide = &ide_ch[ch];
    t_uint64 total_512 = (t_uint64)(u->capac / 512u);
    t_uint64 lba_512 = ide->cur_lba * 4u;
    if (lba_512 + 4u > total_512) {
        ide->sense_key = 0x05u; /* ILLEGAL REQUEST */
        ide->sense_asc = 0x21u; /* LOGICAL BLOCK ADDRESS OUT OF RANGE */
        ide->error = (uint8)(ide->sense_key << 4);
        ide->sec_rem = 0;
        ide->atapi_data_read = FALSE;
        ide->sec_cnt = 0x03u;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
        ide_raise_irq (ch);
        return;
    }
    uint32 sect_read = 0;
    memset (ide->buf, 0, 2048);
    t_stat rc = ide_blk_rdsect (u, (t_lba)lba_512, ide->buf, &sect_read, 4);
    if (rc != SCPE_OK || sect_read < 4) {
        ide->sense_key = 0x03u; /* MEDIUM ERROR */
        ide->sense_asc = 0x11u; /* UNRECOVERED READ ERROR */
        ide->error = (uint8)(ide->sense_key << 4);
        ide->sec_rem = 0;
        ide->atapi_data_read = FALSE;
        ide->sec_cnt = 0x03u;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
        ide_raise_irq (ch);
        return;
    }
    sim_debug (IDE_DBG_ATAPI, &ide_dev,
               "ch%d ATAPI RD lba=%llu sect_read=%u data=%02X%02X%02X%02X%02X%02X\n",
               ch, (unsigned long long)ide->cur_lba, sect_read,
               ide->buf[0], ide->buf[1], ide->buf[2], ide->buf[3], ide->buf[4], ide->buf[5]);
    ide->buf_pos = 0;
    ide->buf_len = 2048;
    ide->buf_write = FALSE;
    ide->atapi_data_read = TRUE;
    ide->sec_cnt = 0x02u;       /* I/O=1, CoD=0 (data to host) */
    ide->cyl_lo  = 0x00u;       /* 2048 = 0x0800 */
    ide->cyl_hi  = 0x08u;
    ide->status  = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
    ide_raise_irq (ch);
}

static void atapi_set_data (int ch, uint32 len)
{
    X86_IDE *ide = &ide_ch[ch];
    ide->buf_pos = 0;
    ide->buf_len = len;
    ide->buf_write = FALSE;
    ide->atapi_data_read = FALSE;
    ide->sec_rem = 1;
    ide->sec_cnt = 0x02u;       /* I/O=1, CoD=0 */
    ide->cyl_lo  = (uint8)(len & 0xFFu);
    ide->cyl_hi  = (uint8)((len >> 8) & 0xFFu);
    ide->status  = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
    ide_raise_irq (ch);
}

static void atapi_exec_cdb (int ch, UNIT *u, const uint8 *cdb)
{
    X86_IDE *ide = &ide_ch[ch];
    uint8 op = cdb[0];
    sim_debug (IDE_DBG_ATAPI, &ide_dev,
               "ch%d CDB %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X att=%d\n",
               ch, cdb[0], cdb[1], cdb[2], cdb[3], cdb[4],
               cdb[5], cdb[6], cdb[7], cdb[8], cdb[9], (u->flags & UNIT_ATT) ? 1 : 0);
    ide->atapi_cdb_wait = FALSE;
    ide->error = 0;

    if (!(u->flags & UNIT_ATT) && op != 0x12u && op != 0x03u) {
        ide->sense_key = 0x02u; /* NOT READY */
        ide->sense_asc = 0x3Au; /* MEDIUM NOT PRESENT */
        ide->error = (uint8)(ide->sense_key << 4);
        ide->sec_cnt = 0x03u;   /* I/O=1, CoD=1 (status) */
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
        ide_raise_irq (ch);
        return;
    }

    switch (op) {
    case 0x00u:                 /* TEST UNIT READY */
        ide->sense_key = 0;
        ide->sense_asc = 0;
        ide->sec_cnt = 0x03u;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        ide_raise_irq (ch);
        break;

    case 0x03u:                 /* REQUEST SENSE */
        memset (ide->buf, 0, 18);
        ide->buf[0]  = 0x70u;
        ide->buf[2]  = ide->sense_key;
        ide->buf[7]  = 10u;
        ide->buf[12] = ide->sense_asc;
        ide->sense_key = 0;
        ide->sense_asc = 0;
        atapi_set_data (ch, 18);
        break;

    case 0x12u:                 /* INQUIRY */
        memset (ide->buf, 0, 36);
        ide->buf[0] = 0x05u;    /* CD-ROM / DVD */
        ide->buf[1] = 0x80u;    /* Removable */
        ide->buf[2] = 0x00u;
        ide->buf[3] = 0x21u;
        ide->buf[4] = 31u;
        memcpy (ide->buf + 8,  "TOSHIBA ", 8);
        memcpy (ide->buf + 16, "CD-ROM XM-5702B ", 16);
        memcpy (ide->buf + 32, "3476", 4);
        atapi_set_data (ch, 36);
        break;

    case 0x1Eu:                 /* PREVENT/ALLOW MEDIUM REMOVAL */
        ide->sense_key = 0;
        ide->sense_asc = 0;
        ide->sec_cnt = 0x03u;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        ide_raise_irq (ch);
        break;

    case 0x25u: {               /* READ CAPACITY(10) */
        uint32 blocks = (uint32)(u->capac / 2048u);
        uint32 last = blocks ? (blocks - 1u) : 0u;
        memset (ide->buf, 0, 8);
        ide->buf[0] = (uint8)((last >> 24) & 0xFFu);
        ide->buf[1] = (uint8)((last >> 16) & 0xFFu);
        ide->buf[2] = (uint8)((last >> 8)  & 0xFFu);
        ide->buf[3] = (uint8)(last & 0xFFu);
        ide->buf[4] = 0x00u;
        ide->buf[5] = 0x00u;
        ide->buf[6] = 0x08u;    /* 2048 bytes/sector */
        ide->buf[7] = 0x00u;
        atapi_set_data (ch, 8);
        break;
    }

    case 0x28u:                 /* READ(10) */
    case 0xA8u: {               /* READ(12) */
        uint32 lba = ((uint32)cdb[2] << 24) | ((uint32)cdb[3] << 16) |
                     ((uint32)cdb[4] << 8)  | (uint32)cdb[5];
        uint32 cnt = (op == 0x28u)
            ? (((uint32)cdb[7] << 8) | (uint32)cdb[8])
            : (((uint32)cdb[6] << 24) | ((uint32)cdb[7] << 16) |
               ((uint32)cdb[8] << 8)  | (uint32)cdb[9]);
        if (cnt == 0) {
            ide->sec_cnt = 0x03u;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC;
            ide_raise_irq (ch);
            break;
        }
        ide->cur_lba = lba;
        ide->sec_rem = cnt;
        ide_read_atapi_sector (ch, u);
        break;
    }

    case 0x43u: {               /* READ TOC ([MMC-2] / SFF-8020i) */
        uint32 blocks = (uint32)(u->capac / 2048u);
        uint32 alloc_len = ((uint32)cdb[7] << 8) | (uint32)cdb[8];
        uint8 fmt = (uint8)((cdb[2] & 0x0Fu) ? (cdb[2] & 0x0Fu) : ((cdb[9] >> 6) & 0x03u));
        uint32 resp_len;
        memset (ide->buf, 0, 20);
        if (fmt == 1u) {        /* Format 1: Session Info (12 bytes) */
            ide->buf[0] = 0x00u;
            ide->buf[1] = 0x0Au;    /* data length = 10 */
            ide->buf[2] = 1u;       /* first complete session */
            ide->buf[3] = 1u;       /* last complete session */
            ide->buf[5] = 0x14u;    /* ADR/CONTROL: data track */
            ide->buf[6] = 1u;       /* first track number in last complete session */
            resp_len = 12u;
        } else {                /* Format 0: Formatted TOC (20 bytes) */
            ide->buf[0]  = 0x00u;
            ide->buf[1]  = 0x12u;   /* data length = 18 */
            ide->buf[2]  = 1u;      /* first track */
            ide->buf[3]  = 1u;      /* last track */
            /* Track 1 entry */
            ide->buf[5]  = 0x14u;   /* data track */
            ide->buf[6]  = 1u;
            /* Lead-out track 0xAA */
            ide->buf[13] = 0x14u;
            ide->buf[14] = 0xAAu;
            ide->buf[16] = (uint8)((blocks >> 24) & 0xFFu);
            ide->buf[17] = (uint8)((blocks >> 16) & 0xFFu);
            ide->buf[18] = (uint8)((blocks >> 8)  & 0xFFu);
            ide->buf[19] = (uint8)(blocks & 0xFFu);
            resp_len = 20u;
        }
        /* Clamp transfer length to CDB Allocation Length so the guest does not
         * leave trailing bytes stuck with DRQ=1 (Windows 2000 ATAPI.SYS sends
         * READ TOC with alloc_len=12, cdb[9]=0x40 and waits for completion). */
        if (resp_len > alloc_len)
            resp_len = alloc_len;
        if (resp_len == 0u) {
            ide->sec_cnt = 0x03u;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC;
            ide_raise_irq (ch);
        } else {
            atapi_set_data (ch, resp_len);
        }
        break;
    }

    case 0x5Au:                 /* MODE SENSE(10) */
        memset (ide->buf, 0, 8);
        ide->buf[1] = 6u;
        ide->buf[2] = 0x01u;    /* 120mm CD-ROM data */
        atapi_set_data (ch, 8);
        break;

    default:
        ide->sense_key = 0x05u; /* ILLEGAL REQUEST */
        ide->sense_asc = 0x20u; /* INVALID COMMAND OPERATION CODE */
        ide->error = (uint8)(ide->sense_key << 4);
        ide->sec_cnt = 0x03u;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
        ide_raise_irq (ch);
        break;
    }
}

static void ide_read_next_sector (int ch, UNIT *u)
{
    X86_IDE *ide = &ide_ch[ch];
    t_uint64 total_sec = (t_uint64)(u->capac / 512u);
    if (ide->cur_lba >= total_sec) {
        ide->error = 0x10u;     /* IDNF: sector ID not found */
        ide->sec_rem = 0;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
        ide_raise_irq (ch);
        return;
    }
    uint32 sect_read = 0;
    memset (ide->buf, 0, sizeof (ide->buf));
    t_stat rc = ide_blk_rdsect (u, (t_lba)ide->cur_lba, ide->buf, &sect_read, 1);
    if (rc != SCPE_OK || sect_read < 1) {
        ide->error = 0x40u;     /* UNC: uncorrectable data error */
        ide->sec_rem = 0;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
        ide_raise_irq (ch);
        return;
    }
    ide->buf_pos = 0;
    ide->buf_len = 512;
    ide->buf_write = FALSE;
    ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
    ide_raise_irq (ch);
}

static void ide_cmd (int ch, uint8 cmd)
{
    X86_IDE *ide = &ide_ch[ch];
    int dev = (ide->drive_head >> 4) & 1;
    UNIT *u = &ide_units[ch * 2 + dev];
    sim_debug (IDE_DBG_CMD, &ide_dev, "ch%d dev=%d cmd=%02X att=%d\n",
               ch, dev, cmd, (u->flags & UNIT_ATT) ? 1 : 0);
    if (!(u->flags & UNIT_ATT)) {
        if (!ide_ch_has_drive (ch))
            return;             /* floating bus: no drives on channel */
        ide->error = 0x04u;     /* ABRT */
        ide->status = IDE_SR_DRDY | IDE_SR_ERR;
        ide_raise_irq (ch);
        return;
    }

    ide->error = 0;
    if (cmd != 0x90u && cmd != 0x08u)
        ide->sig_valid = FALSE;
    switch (cmd) {
    case 0xECu: {               /* IDENTIFY DEVICE */
        if (ide_is_atapi (ch, dev)) {
            /* ATAPI CD-ROM must abort ATA IDENTIFY with 0xEB14 signature */
            ide->error  = 0x04u;
            ide->cyl_lo = 0x14u;
            ide->cyl_hi = 0xEBu;
            ide->status = IDE_SR_DRDY | IDE_SR_ERR;
            ide_raise_irq (ch);
            break;
        }
        uint16 id[256];
        memset (id, 0, sizeof (id));
        uint32 total_sec = (uint32)(u->capac / 512u);
        uint32 cyl = total_sec / (16u * 63u);
        if (cyl > 16383u)
            cyl = 16383u;
        id[0]  = 0x0040u;
        id[1]  = (uint16)cyl;
        id[3]  = 16u;
        id[6]  = 63u;
        int pidx = ide_model_preset[ch * 2 + dev];
        if (pidx >= 0 && !ide_presets[pidx].is_atapi) {
            ide_put_str (id, 10, 10, ide_presets[pidx].serial);
            ide_put_str (id, 23, 4,  ide_presets[pidx].fw);
            ide_put_str (id, 27, 20, ide_presets[pidx].model);
        } else {
            ide_put_str (id, 10, 10, "WD-WM3241987601");
            ide_put_str (id, 23, 4,  "12.01A12");
            ide_put_str (id, 27, 20, "WDC AC2540H");
        }
        id[47] = 0x8001u;
        id[49] = 0x0200u;       /* LBA supported */
        id[53] = 0x0001u;
        id[54] = id[1];
        id[55] = id[3];
        id[56] = id[6];
        id[57] = (uint16)(total_sec & 0xFFFFu);
        id[58] = (uint16)(total_sec >> 16);
        id[60] = (uint16)(total_sec & 0xFFFFu);
        id[61] = (uint16)(total_sec >> 16);
        memcpy (ide->buf, id, 512);
        ide->buf_pos = 0;
        ide->buf_len = 512;
        ide->buf_write = FALSE;
        ide->sec_rem = 1;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
        ide_raise_irq (ch);
        break;
    }
    case 0x20u:
    case 0x21u:                 /* READ SECTORS */
    case 0xC4u:                 /* READ MULTIPLE (1 sector/IRQ matches id[47]=0x8001) */
        ide->cur_lba = ide_calc_lba (ch, u);
        ide->sec_rem = ide->sec_cnt ? ide->sec_cnt : 256u;
        ide_read_next_sector (ch, u);
        break;
    case 0x30u:
    case 0x31u:                 /* WRITE SECTORS */
    case 0xC5u: {               /* WRITE MULTIPLE (1 sector/IRQ matches id[47]=0x8001) */
        if (u->flags & UNIT_RO) {
            ide->error = 0x04u; /* ABRT */
            ide->sec_rem = 0;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
            ide_raise_irq (ch);
            break;
        }
        ide->cur_lba = ide_calc_lba (ch, u);
        if (ide->cur_lba >= (t_uint64)(u->capac / 512u)) {
            ide->error = 0x10u; /* IDNF */
            ide->sec_rem = 0;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
            ide_raise_irq (ch);
            break;
        }
        ide->sec_rem = ide->sec_cnt ? ide->sec_cnt : 256u;
        ide->buf_pos = 0;
        ide->buf_len = 512;
        ide->buf_write = TRUE;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
        break;
    }
    case 0x08u:                 /* ATAPI DEVICE RESET */
        ide->sec_rem = 0;
        ide->buf_pos = 0;
        ide->buf_len = 0;
        ide->buf_write = FALSE;
        ide->atapi_cdb_wait = FALSE;
        ide->atapi_data_read = FALSE;
        ide_irq_delay[ch] = 0;
        ide->error = 0x01u;
        ide->sig_valid = TRUE;
        ide_load_sig (ch);
        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        break;
    case 0x90u:                 /* [ATA2]/[ATA4] §8.10 EXECUTE DEVICE DIAGNOSTIC */
        ide->error = 0x01u;     /* device 0 passed (dev 1 passed/not present) */
        ide->sig_valid = TRUE;
        ide_load_sig (ch);
        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        ide_raise_irq (ch);
        break;
    case 0xA0u:                 /* ATAPI PACKET */
        if (!ide_is_atapi (ch, dev)) {
            ide->error = 0x04u;
            ide->status = IDE_SR_DRDY | IDE_SR_ERR;
            ide_raise_irq (ch);
            break;
        }
        ide->cyl_lo = 0x14u;
        ide->cyl_hi = 0xEBu;
        ide->sec_cnt = 0x01u;   /* I/O=0, CoD=1 (expecting command packet) */
        ide->buf_pos = 0;
        ide->buf_len = 12;
        ide->buf_write = TRUE;
        ide->atapi_cdb_wait = TRUE;
        ide->atapi_data_read = FALSE;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
        break;
    case 0xA1u: {               /* ATAPI IDENTIFY PACKET DEVICE */
        if (!ide_is_atapi (ch, dev)) {
            ide->error = 0x04u;
            ide->status = IDE_SR_DRDY | IDE_SR_ERR;
            ide_raise_irq (ch);
            break;
        }
        uint16 id[256];
        memset (id, 0, sizeof (id));
        id[0] = 0x8580u;        /* ATAPI CD-ROM, removable */
        int pidx = ide_model_preset[ch * 2 + dev];
        if (pidx >= 0 && ide_presets[pidx].is_atapi) {
            ide_put_str (id, 10, 10, ide_presets[pidx].serial);
            ide_put_str (id, 23, 4,  ide_presets[pidx].fw);
            ide_put_str (id, 27, 20, ide_presets[pidx].model);
        } else {
            ide_put_str (id, 10, 10, "X6120948152");
            ide_put_str (id, 23, 4,  "3476");
            ide_put_str (id, 27, 20, "TOSHIBA CD-ROM XM-5702B");
        }
        memcpy (ide->buf, id, 512);
        ide->buf_pos = 0;
        ide->buf_len = 512;
        ide->buf_write = FALSE;
        ide->sec_rem = 1;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
        ide_raise_irq (ch);
        break;
    }
    case 0x10u:                 /* [ATA2] RECALIBRATE (0x10-0x1F) */
    case 0x40u:                 /* READ VERIFY SECTORS */
    case 0x70u:                 /* SEEK */
    case 0x91u:                 /* INITIALIZE DEVICE PARAMETERS */
    case 0xC6u:                 /* SET MULTIPLE MODE */
    case 0xE0u:                 /* STANDBY IMMEDIATE */
    case 0xE1u:                 /* IDLE IMMEDIATE */
    case 0xE2u:                 /* STANDBY */
    case 0xE3u:                 /* IDLE */
    case 0xE6u:                 /* SLEEP */
    case 0xEFu:                 /* SET FEATURES */
        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        ide_raise_irq (ch);
        break;
    case 0xE7u:                 /* [ATA2] FLUSH CACHE */
    case 0xEAu:                 /* [ATA6] FLUSH CACHE EXT */
        if ((u->flags & UNIT_ATT) && !(u->flags & UNIT_RO))
            ide_blk_flush (u);
        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        ide_raise_irq (ch);
        break;
    case 0xE5u:                 /* CHECK POWER MODE (active/idle = 0xFF) */
        ide->sec_cnt = 0xFFu;
        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        ide_raise_irq (ch);
        break;
    default:
        ide->error = 0x04u;
        ide->status = IDE_SR_DRDY | IDE_SR_ERR;
        ide_raise_irq (ch);
        break;
    }
}

static uint16 ide_data_rd16 (int ch)
{
    X86_IDE *ide = &ide_ch[ch];
    if (!(ide->status & IDE_SR_DRQ) || ide->buf_write)
        return 0;
    uint16 v = (uint16)ide->buf[ide->buf_pos] |
               ((uint16)ide->buf[ide->buf_pos + 1] << 8);
    ide->buf_pos += 2;
    if (ide->buf_pos >= ide->buf_len) {
        if (ide->sec_rem > 1) {
            ide->sec_rem--;
            ide->cur_lba++;
            int dev = (ide->drive_head >> 4) & 1;
            UNIT *u = &ide_units[ch * 2 + dev];
            if (ide->atapi_data_read)
                ide_read_atapi_sector (ch, u);
            else
                ide_read_next_sector (ch, u);
        } else {
            ide->sec_rem = 0;
            ide->atapi_data_read = FALSE;
            ide->sec_cnt = 0x03u;   /* I/O=1, CoD=1 (command complete) */
            ide->status = IDE_SR_DRDY | IDE_SR_DSC;
            sim_debug (IDE_DBG_ATAPI, &ide_dev, "ch%d ATAPI XFER DONE len=%u\n", ch, ide->buf_len);
            ide_raise_irq (ch);
        }
    }
    return v;
}

static void ide_data_wr16 (int ch, uint16 v)
{
    X86_IDE *ide = &ide_ch[ch];
    if (!(ide->status & IDE_SR_DRQ) || !ide->buf_write)
        return;
    ide->buf[ide->buf_pos]     = (uint8)(v & 0xFFu);
    ide->buf[ide->buf_pos + 1] = (uint8)(v >> 8);
    ide->buf_pos += 2;
    if (ide->buf_pos >= ide->buf_len) {
        int dev = (ide->drive_head >> 4) & 1;
        UNIT *u = &ide_units[ch * 2 + dev];
        if (ide->atapi_cdb_wait) {
            atapi_exec_cdb (ch, u, ide->buf);
            return;
        }
        if ((u->flags & UNIT_RO) || ide->cur_lba >= (t_uint64)(u->capac / 512u)) {
            ide->error = (u->flags & UNIT_RO) ? 0x04u : 0x10u; /* ABRT / IDNF */
            ide->sec_rem = 0;
            ide->buf_pos = 0;
            ide->buf_write = FALSE;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
            ide_raise_irq (ch);
            return;
        }
        uint32 sect_wr = 0;
        t_stat rc = ide_blk_wrsect (u, (t_lba)ide->cur_lba, ide->buf, &sect_wr, 1);
        if (rc != SCPE_OK || sect_wr < 1) {
            ide->error = 0x04u; /* ABRT */
            ide->sec_rem = 0;
            ide->buf_pos = 0;
            ide->buf_write = FALSE;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
            ide_raise_irq (ch);
            return;
        }
        ide->buf_pos = 0;
        if (ide->sec_rem > 1) {
            ide->sec_rem--;
            ide->cur_lba++;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
        } else {
            ide->sec_rem = 0;
            ide->status = IDE_SR_DRDY | IDE_SR_DSC;
        }
        ide_raise_irq (ch);
    }
}

/* [P8] Batched IDE PIO read/write helpers for REP INSW/INSD & REP OUTSW/OUTSD:
 * transfers up to one full sector buffer under a single x86_io_lock acquisition. */
uint32 x86_ide_pio_rd_batch (int ch, uint8 *dst, uint32 max_bytes, uint32 align)
{
    if (ch < 0 || ch > 1 || max_bytes < align)
        return 0u;
    x86_io_lock_acquire ();
    uint32 done = 0u;
    if (!ide_ch_has_drive (ch)) {
        x86_io_lock_release ();
        return 0u;
    }
    X86_IDE *ide = &ide_ch[ch];
    if (!(ide->status & IDE_SR_DRQ) || ide->buf_write ||
        ide->buf_pos >= ide->buf_len || (ide->buf_pos & (align - 1u)) != 0u) {
        x86_io_lock_release ();
        return 0u;
    }
    uint32 rem = ide->buf_len - ide->buf_pos;
    uint32 chunk = (max_bytes < rem) ? max_bytes : rem;
    chunk &= ~(align - 1u);
    if (chunk > 0u) {
        memcpy (dst, &ide->buf[ide->buf_pos], chunk);
        ide->buf_pos += chunk;
        done = chunk;
        if (ide->buf_pos >= ide->buf_len) {
            if (ide->sec_rem > 1) {
                ide->sec_rem--;
                ide->cur_lba++;
                int dev = (ide->drive_head >> 4) & 1;
                UNIT *u = &ide_units[ch * 2 + dev];
                if (ide->atapi_data_read)
                    ide_read_atapi_sector (ch, u);
                else
                    ide_read_next_sector (ch, u);
            } else {
                ide->sec_rem = 0;
                ide->atapi_data_read = FALSE;
                ide->sec_cnt = 0x03u;
                ide->status = IDE_SR_DRDY | IDE_SR_DSC;
                sim_debug (IDE_DBG_ATAPI, &ide_dev, "ch%d ATAPI XFER DONE len=%u\n", ch, ide->buf_len);
                ide_raise_irq (ch);
            }
        }
    }
    x86_io_lock_release ();
    return done;
}

uint32 x86_ide_pio_wr_batch (int ch, const uint8 *src, uint32 max_bytes, uint32 align)
{
    if (ch < 0 || ch > 1 || max_bytes < align)
        return 0u;
    x86_io_lock_acquire ();
    uint32 done = 0u;
    if (!ide_ch_has_drive (ch)) {
        x86_io_lock_release ();
        return 0u;
    }
    X86_IDE *ide = &ide_ch[ch];
    if (!(ide->status & IDE_SR_DRQ) || !ide->buf_write ||
        ide->buf_pos >= ide->buf_len || (ide->buf_pos & (align - 1u)) != 0u) {
        x86_io_lock_release ();
        return 0u;
    }
    uint32 rem = ide->buf_len - ide->buf_pos;
    uint32 chunk = (max_bytes < rem) ? max_bytes : rem;
    chunk &= ~(align - 1u);
    if (chunk > 0u) {
        memcpy (&ide->buf[ide->buf_pos], src, chunk);
        ide->buf_pos += chunk;
        done = chunk;
        if (ide->buf_pos >= ide->buf_len) {
            int dev = (ide->drive_head >> 4) & 1;
            UNIT *u = &ide_units[ch * 2 + dev];
            if (ide->atapi_cdb_wait) {
                atapi_exec_cdb (ch, u, ide->buf);
            } else if ((u->flags & UNIT_RO) || ide->cur_lba >= (t_uint64)(u->capac / 512u)) {
                ide->error = (u->flags & UNIT_RO) ? 0x04u : 0x10u; /* ABRT / IDNF */
                ide->sec_rem = 0;
                ide->buf_pos = 0;
                ide->buf_write = FALSE;
                ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
                ide_raise_irq (ch);
            } else {
                uint32 sect_wr = 0;
                t_stat rc = ide_blk_wrsect (u, (t_lba)ide->cur_lba, ide->buf, &sect_wr, 1);
                if (rc != SCPE_OK || sect_wr < 1) {
                    ide->error = 0x04u; /* ABRT */
                    ide->sec_rem = 0;
                    ide->buf_pos = 0;
                    ide->buf_write = FALSE;
                    ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_ERR;
                    ide_raise_irq (ch);
                } else {
                    ide->buf_pos = 0;
                    if (ide->sec_rem > 1) {
                        ide->sec_rem--;
                        ide->cur_lba++;
                        ide->status = IDE_SR_DRDY | IDE_SR_DSC | IDE_SR_DRQ;
                    } else {
                        ide->sec_rem = 0;
                        ide->status = IDE_SR_DRDY | IDE_SR_DSC;
                    }
                    ide_raise_irq (ch);
                }
            }
        }
    }
    x86_io_lock_release ();
    return done;
}

static const char *ide_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Intel 82371SB PIIX3 Dual-Channel IDE/ATAPI Controller (0x1F0/0x170)";
}

DEVICE ide_dev = {
    "IDE", ide_units, NULL, ide_mod,
    4, 16, 32, 1, 16, 8,
    NULL, NULL, &ide_reset,
    NULL, &ide_attach, &ide_detach,
    NULL, DEV_DISK | DEV_DEBUG, 0, ide_debug,
    NULL, NULL, NULL, NULL, NULL,
    &ide_desc
};

/* =========================================================================
 * Dual Cascaded Intel 8237A ISA DMA Controllers [8237A]
 *   DMA1 (8-bit,  Ch 0-3): ports 0x00-0x0F, pages 0x87, 0x83, 0x81, 0x82
 *   DMA2 (16-bit, Ch 4-7): ports 0xC0-0xDF, pages 0x8F, 0x8B, 0x89, 0x8A
 * Used by 82077AA FDC (Ch 2) and Sound Blaster 16 (Ch 1 8-bit, Ch 5 16-bit).
 * ========================================================================= */
typedef struct {
    uint16 addr[4];
    uint16 base_addr[4];
    uint16 count[4];
    uint16 base_count[4];
    uint8  page[4];
    uint8  mode[4];
    uint8  mask;
    uint8  tc_status;
    t_bool flipflop;
} X86_DMA_CTRL;

static X86_DMA_CTRL dma1;
static X86_DMA_CTRL dma2;

static void dma_ctrl_reset (X86_DMA_CTRL *d)
{
    memset (d, 0, sizeof (*d));
    d->mask = 0x0Fu;
}

static void dma1_reset (void)
{
    dma_ctrl_reset (&dma1);
    dma_ctrl_reset (&dma2);
}

static uint8 dma_ctrl_rd (X86_DMA_CTRL *d, uint8 reg)
{
    if (reg < 0x08u) {
        int ch = reg >> 1;
        uint16 v = (reg & 1u) ? d->count[ch] : d->addr[ch];
        uint8 res = d->flipflop ? (uint8)(v >> 8) : (uint8)(v & 0xFFu);
        d->flipflop = !d->flipflop;
        return res;
    }
    if (reg == 0x08u) {
        uint8 st = d->tc_status;
        d->tc_status = 0;
        return st;
    }
    return 0xFFu;
}

static void dma_ctrl_wr (X86_DMA_CTRL *d, uint8 reg, uint8 val)
{
    if (reg < 0x08u) {
        int ch = reg >> 1;
        uint16 *cur  = (reg & 1u) ? &d->count[ch]      : &d->addr[ch];
        uint16 *base = (reg & 1u) ? &d->base_count[ch] : &d->base_addr[ch];
        if (!d->flipflop) {
            *cur  = (uint16)((*cur  & 0xFF00u) | val);
            *base = *cur;
        } else {
            *cur  = (uint16)((*cur  & 0x00FFu) | ((uint16)val << 8));
            *base = *cur;
        }
        d->flipflop = !d->flipflop;
        return;
    }
    switch (reg) {
    case 0x0Au:
        if (val & 0x04u) d->mask |= (uint8)(1u << (val & 3u));
        else             d->mask &= (uint8)~(1u << (val & 3u));
        break;
    case 0x0Bu:
        d->mode[val & 3u] = val;
        break;
    case 0x0Cu:
        d->flipflop = FALSE;
        break;
    case 0x0Du:
        dma_ctrl_reset (d);
        break;
    case 0x0Eu:
        d->mask = 0;
        break;
    case 0x0Fu:
        d->mask = val & 0x0Fu;
        break;
    default:
        break;
    }
}

static uint8 dma1_rd (uint16 port) { return dma_ctrl_rd (&dma1, (uint8)(port & 0x0Fu)); }
static void  dma1_wr (uint16 port, uint8 val) { dma_ctrl_wr (&dma1, (uint8)(port & 0x0Fu), val); }
static uint8 dma2_rd (uint16 port) { return dma_ctrl_rd (&dma2, (uint8)((port - 0xC0u) >> 1)); }
static void  dma2_wr (uint16 port, uint8 val) { dma_ctrl_wr (&dma2, (uint8)((port - 0xC0u) >> 1), val); }

t_bool x86_dma_ch_enabled (int ch)
{
    if (ch >= 0 && ch < 4)
        return (dma1.mask & (1u << ch)) == 0;
    if (ch >= 4 && ch < 8)
        return (dma2.mask & (1u << (ch - 4))) == 0;
    return FALSE;
}

uint32 x86_dma_read_ch (int ch, uint8 *buf, uint32 max_bytes, t_bool *hit_tc)
{
    if (hit_tc)
        *hit_tc = FALSE;
    if (ch >= 0 && ch < 4) {
        if (dma1.mask & (1u << ch))
            return 0;
        int32 step = (dma1.mode[ch] & 0x20u) ? -1 : 1;
        uint32 base = (uint32)dma1.page[ch] << 16;
        uint32 done = 0;
        while (done < max_bytes) {
            buf[done++] = x86_phys_rd8 (base | dma1.addr[ch]);
            dma1.addr[ch] = (uint16)(dma1.addr[ch] + step);
            if (dma1.count[ch] == 0) {
                dma1.tc_status |= (uint8)(1u << ch);
                if (hit_tc) *hit_tc = TRUE;
                if (dma1.mode[ch] & 0x10u) {    /* Auto-init reload */
                    dma1.addr[ch]  = dma1.base_addr[ch];
                    dma1.count[ch] = dma1.base_count[ch];
                } else {
                    dma1.count[ch] = 0xFFFFu;
                    break;
                }
            } else {
                dma1.count[ch]--;
            }
        }
        return done;
    }
    if (ch >= 4 && ch < 8) {
        int lch = ch - 4;
        if (dma2.mask & (1u << lch))
            return 0;
        int32 step = (dma2.mode[lch] & 0x20u) ? -1 : 1;
        uint32 base = ((uint32)(dma2.page[lch] & 0xFEu)) << 16;
        uint32 max_words = max_bytes >> 1;
        uint32 done = 0;
        while (done < max_words) {
            uint32 paddr = base | ((uint32)dma2.addr[lch] << 1);
            buf[done * 2u + 0u] = x86_phys_rd8 (paddr);
            buf[done * 2u + 1u] = x86_phys_rd8 (paddr + 1u);
            done++;
            dma2.addr[lch] = (uint16)(dma2.addr[lch] + step);
            if (dma2.count[lch] == 0) {
                dma2.tc_status |= (uint8)(1u << lch);
                if (hit_tc) *hit_tc = TRUE;
                if (dma2.mode[lch] & 0x10u) {   /* Auto-init reload */
                    dma2.addr[lch]  = dma2.base_addr[lch];
                    dma2.count[lch] = dma2.base_count[lch];
                } else {
                    dma2.count[lch] = 0xFFFFu;
                    break;
                }
            } else {
                dma2.count[lch]--;
            }
        }
        return done * 2u;
    }
    return 0;
}

uint32 x86_dma_write_ch (int ch, const uint8 *buf, uint32 len)
{
    if (ch >= 0 && ch < 4) {
        int32 step = (dma1.mode[ch] & 0x20u) ? -1 : 1;
        uint32 base = (uint32)dma1.page[ch] << 16;
        uint32 done = 0;
        while (done < len) {
            x86_phys_wr8 (base | dma1.addr[ch], buf[done++]);
            dma1.addr[ch] = (uint16)(dma1.addr[ch] + step);
            if (dma1.count[ch] == 0) {
                dma1.tc_status |= (uint8)(1u << ch);
                if (dma1.mode[ch] & 0x10u) {
                    dma1.addr[ch]  = dma1.base_addr[ch];
                    dma1.count[ch] = dma1.base_count[ch];
                } else {
                    dma1.count[ch] = 0xFFFFu;
                    break;
                }
            } else {
                dma1.count[ch]--;
            }
        }
        return done;
    }
    if (ch >= 4 && ch < 8) {
        int lch = ch - 4;
        int32 step = (dma2.mode[lch] & 0x20u) ? -1 : 1;
        uint32 base = ((uint32)(dma2.page[lch] & 0xFEu)) << 16;
        uint32 words = len >> 1;
        uint32 done = 0;
        while (done < words) {
            uint32 paddr = base | ((uint32)dma2.addr[lch] << 1);
            x86_phys_wr8 (paddr,      buf[done * 2u + 0u]);
            x86_phys_wr8 (paddr + 1u, buf[done * 2u + 1u]);
            done++;
            dma2.addr[lch] = (uint16)(dma2.addr[lch] + step);
            if (dma2.count[lch] == 0) {
                dma2.tc_status |= (uint8)(1u << lch);
                if (dma2.mode[lch] & 0x10u) {
                    dma2.addr[lch]  = dma2.base_addr[lch];
                    dma2.count[lch] = dma2.base_count[lch];
                } else {
                    dma2.count[lch] = 0xFFFFu;
                    break;
                }
            } else {
                dma2.count[lch]--;
            }
        }
        return done * 2u;
    }
    return 0;
}

static void dma1_xfer (int ch, uint8 *buf, uint32 len, t_bool to_mem)
{
    uint32 base = (uint32)dma1.page[ch] << 16;
    uint16 off  = dma1.addr[ch];
    for (uint32 i = 0; i < len; i++) {
        uint32 paddr = base | off;
        if (to_mem)
            x86_phys_wr8 (paddr, buf[i]);
        else
            buf[i] = x86_phys_rd8 (paddr);
        off = (uint16)(off + 1u);
    }
    dma1.addr[ch] = off;
    dma1.count[ch] = (uint16)(dma1.count[ch] - len);
}

/* =========================================================================
 * Intel 82077AA / NEC uPD765 Floppy Disk Controller (0x3F2, 0x3F4-0x3F5, 0x3F7)
 * Backed by sim_disk on FD0 (1.44 MB / 720 KB), IRQ 6, DMA Channel 2.
 * Reference: Intel 82077AA CHMOS Floppy Disk Controller Datasheet (290166-007).
 * ========================================================================= */
static UNIT fd_units[1] = {
    { UDATA (NULL, UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0) }
};

static struct {
    uint8  dor;
    uint8  ccr;
    uint8  pcn;
    uint8  st0;
    uint8  srt_hut;
    uint8  hlt_nd;
    uint8  cfg;
    uint8  reset_sense;         /* 4 pending reset-complete SENSE INTERRUPTs (drives 0..3) */
    t_bool locked;
    uint8  cmd_buf[10];
    uint32 cmd_pos;
    uint32 cmd_len;
    uint8  res_buf[16];
    uint32 res_pos;
    uint32 res_len;
    t_bool irq_pend;
} fdc;

static t_stat fd_attach (UNIT *uptr, CONST char *cptr)
{
    FILE *tf = sim_fopen (cptr, "rb");
    if (tf) {
        uptr->capac = (t_addr)sim_fsize_ex (tf);
        fclose (tf);
    }
    return sim_disk_attach (uptr, cptr, 512, 1, TRUE, 0, "FD", 0, 0);
}

static t_stat fd_detach (UNIT *uptr)
{
    return sim_disk_detach (uptr);
}

static t_stat fd_reset (DEVICE *dptr)
{
    (void)dptr;
    memset (&fdc, 0, sizeof (fdc));
    fdc.dor = 0x0Cu;            /* DMA/IRQ enabled, not in reset */
    return SCPE_OK;
}

static uint32 fdc_cmd_expected_len (uint8 cmd)
{
    switch (cmd & 0x1Fu) {
    case 0x03u: return 3u;      /* SPECIFY */
    case 0x04u: return 2u;      /* SENSE DRIVE STATUS */
    case 0x05u: return 9u;      /* WRITE DATA */
    case 0x06u: return 9u;      /* READ DATA */
    case 0x07u: return 2u;      /* RECALIBRATE */
    case 0x08u: return 1u;      /* SENSE INTERRUPT STATUS */
    case 0x0Au: return 2u;      /* READ ID */
    case 0x0Du: return 6u;      /* FORMAT TRACK */
    case 0x0Eu: return 1u;      /* DUMPREG */
    case 0x0Fu: return 3u;      /* SEEK */
    case 0x10u: return 1u;      /* VERSION */
    case 0x12u: return 2u;      /* PERPENDICULAR MODE */
    case 0x13u: return 4u;      /* CONFIGURE */
    case 0x14u: return 1u;      /* LOCK / UNLOCK */
    default:    return 1u;
    }
}

static void fdc_raise_irq (void)
{
    fdc.irq_pend = TRUE;
    if (fdc.dor & 0x08u)
        x86_pic_set_irq (6u, TRUE);
}

static void fdc_exec_cmd (void)
{
    uint8 cmd = fdc.cmd_buf[0] & 0x1Fu;
    UNIT *u = &fd_units[0];
    uint32 spt = (u->capac == 737280u) ? 9u : 18u;

    fdc.res_pos = 0;
    fdc.res_len = 0;

    switch (cmd) {
    case 0x03u:                 /* SPECIFY */
        fdc.srt_hut = fdc.cmd_buf[1];
        fdc.hlt_nd  = fdc.cmd_buf[2];
        break;

    case 0x12u:                 /* PERPENDICULAR MODE */
        break;

    case 0x13u:                 /* CONFIGURE */
        fdc.cfg = fdc.cmd_buf[2];
        break;

    case 0x14u:                 /* LOCK / UNLOCK (82077AA) */
        fdc.locked = (fdc.cmd_buf[0] & 0x80u) != 0;
        fdc.res_buf[0] = fdc.locked ? 0x10u : 0x00u;
        fdc.res_len = 1;
        break;

    case 0x0Eu:                 /* DUMPREG (82077AA: 10 result bytes) */
        fdc.res_buf[0] = fdc.pcn;
        fdc.res_buf[1] = 0;
        fdc.res_buf[2] = 0;
        fdc.res_buf[3] = 0;
        fdc.res_buf[4] = fdc.srt_hut;
        fdc.res_buf[5] = fdc.hlt_nd;
        fdc.res_buf[6] = (uint8)spt;
        fdc.res_buf[7] = fdc.locked ? 0x80u : 0x00u;
        fdc.res_buf[8] = fdc.cfg;
        fdc.res_buf[9] = 0;
        fdc.res_len = 10;
        break;

    case 0x04u: {               /* SENSE DRIVE STATUS */
        uint8 hd = (fdc.cmd_buf[1] >> 2) & 1u;
        uint8 st3 = (uint8)(0x28u | (hd << 2) | ((fdc.pcn == 0) ? 0x10u : 0x00u));
        if (u->flags & UNIT_RO)
            st3 |= 0x40u;
        fdc.res_buf[0] = st3;
        fdc.res_len = 1;
        break;
    }

    case 0x07u: {               /* RECALIBRATE */
        uint8 drv = fdc.cmd_buf[1] & 3u;
        fdc.pcn = 0;
        fdc.st0 = (drv == 0) ? 0x20u : (uint8)(0x70u | drv);
        fdc_raise_irq ();
        break;
    }

    case 0x08u:                 /* SENSE INTERRUPT STATUS */
        if (fdc.reset_sense > 0) {
            uint8 drv = (uint8)(4u - fdc.reset_sense);
            fdc.reset_sense--;
            fdc.res_buf[0] = (uint8)(0xC0u | drv);
            fdc.res_buf[1] = (drv == 0) ? fdc.pcn : 0u;
            fdc.res_len = 2;
            if (fdc.reset_sense == 0) {
                fdc.irq_pend = FALSE;
                x86_pic_set_irq (6u, FALSE);
            }
        } else if (fdc.irq_pend) {
            fdc.res_buf[0] = fdc.st0;
            fdc.res_buf[1] = fdc.pcn;
            fdc.res_len = 2;
            fdc.irq_pend = FALSE;
            x86_pic_set_irq (6u, FALSE);
        } else {
            fdc.res_buf[0] = 0x80u; /* invalid command (no pending IRQ) */
            fdc.res_len = 1;
        }
        break;

    case 0x0Fu:                 /* SEEK */
        fdc.pcn = fdc.cmd_buf[2];
        fdc.st0 = (uint8)(0x20u | (fdc.cmd_buf[1] & 7u));
        fdc_raise_irq ();
        break;

    case 0x10u:                 /* VERSION (82077AA) */
        fdc.res_buf[0] = 0x90u;
        fdc.res_len = 1;
        break;

    case 0x0Au: {               /* READ ID */
        uint8 drv = fdc.cmd_buf[1] & 3u;
        uint8 hd  = (fdc.cmd_buf[1] >> 2) & 1u;
        if (drv != 0 || !(u->flags & UNIT_ATT)) {
            fdc.res_buf[0] = (uint8)(0x48u | (hd << 2) | drv); /* abnormal + not ready */
            fdc.res_buf[1] = 0x04u; /* no data */
            fdc.res_buf[2] = 0x00u;
        } else {
            fdc.res_buf[0] = (uint8)(fdc.cmd_buf[1] & 7u);
            fdc.res_buf[1] = 0;
            fdc.res_buf[2] = 0;
        }
        fdc.res_buf[3] = fdc.pcn;
        fdc.res_buf[4] = hd;
        fdc.res_buf[5] = 1;
        fdc.res_buf[6] = 2;
        fdc.res_len = 7;
        fdc_raise_irq ();
        break;
    }

    case 0x06u:                 /* READ DATA */
    case 0x05u: {               /* WRITE DATA */
        uint8 drv = fdc.cmd_buf[1] & 3u;
        uint8 c   = fdc.cmd_buf[2];
        uint8 h   = fdc.cmd_buf[3];
        uint8 r   = fdc.cmd_buf[4];
        uint8 eot = fdc.cmd_buf[6];
        uint32 dma_bytes = (uint32)dma1.count[2] + 1u;
        uint32 nsecs = dma_bytes / 512u;
        if (nsecs == 0)
            nsecs = 1;
        if (drv != 0 || !(u->flags & UNIT_ATT)) {
            fdc.res_buf[0] = (uint8)(0x48u | (h << 2) | drv); /* abnormal + not ready */
            fdc.res_buf[1] = 0x04u;
            fdc.res_buf[2] = 0x00u;
            fdc.res_buf[3] = c;
            fdc.res_buf[4] = h;
            fdc.res_buf[5] = r;
            fdc.res_buf[6] = 2;
            fdc.res_len = 7;
            fdc_raise_irq ();
            break;
        }
        uint8 sbuf[512];
        for (uint32 i = 0; i < nsecs; i++) {
            uint32 lba = ((uint32)c * 2u + h) * spt + (uint32)(r ? (r - 1u) : 0u);
            uint32 done = 0;
            if (cmd == 0x06u) {
                memset (sbuf, 0, sizeof (sbuf));
                sim_disk_rdsect (u, (t_lba)lba, sbuf, &done, 1);
                dma1_xfer (2, sbuf, 512u, TRUE);
            } else {
                dma1_xfer (2, sbuf, 512u, FALSE);
                sim_disk_wrsect (u, (t_lba)lba, sbuf, &done, 1);
            }
            if (r < eot && r < spt) {
                r++;
            } else {
                r = 1;
                if (h == 0) h = 1;
                else { h = 0; c++; }
            }
        }
        fdc.pcn = c;
        fdc.res_buf[0] = (uint8)((h << 2) | drv);
        fdc.res_buf[1] = 0;
        fdc.res_buf[2] = 0;
        fdc.res_buf[3] = c;
        fdc.res_buf[4] = h;
        fdc.res_buf[5] = r;
        fdc.res_buf[6] = 2;
        fdc.res_len = 7;
        fdc_raise_irq ();
        break;
    }

    case 0x0Du:                 /* FORMAT TRACK */
        fdc.res_buf[0] = (uint8)(fdc.cmd_buf[1] & 7u);
        fdc.res_buf[1] = 0;
        fdc.res_buf[2] = 0;
        fdc.res_buf[3] = fdc.pcn;
        fdc.res_buf[4] = (fdc.cmd_buf[1] >> 2) & 1u;
        fdc.res_buf[5] = 1;
        fdc.res_buf[6] = 2;
        fdc.res_len = 7;
        fdc_raise_irq ();
        break;

    default:
        fdc.res_buf[0] = 0x80u; /* invalid command */
        fdc.res_len = 1;
        break;
    }
}

static uint8 fdc_rd (uint16 port)
{
    switch (port) {
    case 0x3F2u:
        return fdc.dor;
    case 0x3F4u: {              /* Main Status Register (MSR) */
        if (!(fdc.dor & 0x04u))
            return 0x00u;       /* controller held in reset */
        uint8 msr = 0x80u;      /* RQM=1 (ready for CPU transfer) */
        if (fdc.res_pos < fdc.res_len)
            msr |= 0x50u;       /* DIO=1 (FDC->CPU) | CB=1 */
        else if (fdc.cmd_pos > 0)
            msr |= 0x10u;       /* CB=1 */
        return msr;
    }
    case 0x3F5u:                /* Data FIFO */
        if (fdc.res_pos < fdc.res_len) {
            uint8 v = fdc.res_buf[fdc.res_pos++];
            if (fdc.res_pos >= fdc.res_len) {
                fdc.res_pos = 0;
                fdc.res_len = 0;
                x86_pic_set_irq (6u, FALSE);
            }
            return v;
        }
        return 0x00u;
    case 0x3F7u:                /* Digital Input Register (DIR) */
        return (fd_units[0].flags & UNIT_ATT) ? 0x00u : 0x80u;
    default:
        return 0xFFu;
    }
}

static void fdc_wr (uint16 port, uint8 val)
{
    switch (port) {
    case 0x3F2u: {              /* Digital Output Register (DOR) */
        t_bool was_reset = (fdc.dor & 0x04u) == 0;
        fdc.dor = val;
        if (!(val & 0x04u)) {
            fdc.cmd_pos = 0;
            fdc.cmd_len = 0;
            fdc.res_pos = 0;
            fdc.res_len = 0;
            fdc.reset_sense = 0;
            fdc.pcn = 0;
            x86_pic_set_irq (6u, FALSE);
        } else if (was_reset) {
            fdc.reset_sense = 4u; /* 82077AA: 4 polling interrupts (drives 0..3) */
            fdc.st0 = 0xC0u;
            fdc_raise_irq ();
        }
        break;
    }
    case 0x3F5u:                /* Data FIFO */
        if (fdc.cmd_pos == 0)
            fdc.cmd_len = fdc_cmd_expected_len (val);
        if (fdc.cmd_pos < sizeof (fdc.cmd_buf))
            fdc.cmd_buf[fdc.cmd_pos++] = val;
        if (fdc.cmd_pos >= fdc.cmd_len) {
            fdc.cmd_pos = 0;
            fdc.cmd_len = 0;
            fdc_exec_cmd ();
        }
        break;
    case 0x3F7u:                /* Configuration Control Register (CCR) */
        fdc.ccr = val & 0x03u;
        break;
    default:
        break;
    }
}

static const char *fd_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Intel 82077AA Floppy Disk Controller (1.44 MB 3.5-inch, 0x3F0, IRQ 6, DMA 2)";
}

DEVICE fd_dev = {
    "FD", fd_units, NULL, NULL,
    1, 16, 32, 1, 16, 8,
    NULL, NULL, &fd_reset,
    NULL, &fd_attach, &fd_detach,
    NULL, DEV_DISK, 0, NULL,
    NULL, NULL, NULL, NULL, NULL,
    &fd_desc
};

/* =========================================================================
 * BIOS ROM loader
 * ========================================================================= */
t_stat x86_load_bios_file (const char *path)
{
    FILE *f = fopen (path, "rb");
    if (!f)
        return SCPE_OPENERR;
    fseek (f, 0, SEEK_END);
    long sz = ftell (f);
    fseek (f, 0, SEEK_SET);
    if (sz <= 0 || sz > (long)X86_ROM_MAX) {
        fclose (f);
        return SCPE_FMT;
    }
    memset (x86_sys.rom, 0xFF, sizeof (x86_sys.rom));
    size_t got = fread (x86_sys.rom, 1, (size_t)sz, f);
    fclose (f);
    if (got != (size_t)sz)
        return SCPE_IOERR;
    x86_sys.rom_size = (uint32)sz;
    x86_sys.rom_base = X86_ROM_TOP - x86_sys.rom_size;
    return SCPE_OK;
}

static UNIT rom_unit = { UDATA (NULL, UNIT_ATTABLE + UNIT_RO, 0) };

static t_stat rom_attach (UNIT *uptr, CONST char *cptr)
{
    t_stat r = x86_load_bios_file (cptr);
    if (r != SCPE_OK)
        return r;
    return attach_unit (uptr, cptr);
}

static t_stat rom_detach (UNIT *uptr)
{
    x86_sys.rom_size = 0;
    x86_sys.rom_base = X86_ROM_TOP;
    return detach_unit (uptr);
}

/* ==================== Option ROM Window (0xC8000..0xEFFFF) ==================== */
#define X86_OPTROM_MIN   0xC8000u
#define X86_OPTROM_MAX   0xF0000u
#define X86_OPTROM_SPACE (X86_OPTROM_MAX - X86_OPTROM_MIN)

static uint8  g_optrom_img[X86_OPTROM_SPACE];
static t_bool g_optrom_present[X86_OPTROM_SPACE / 512u];
static char   g_optrom_desc[128];

static t_bool optrom_mmio_rd (uint32 paddr, uint32 size, uint32 *val)
{
    if (paddr < X86_OPTROM_MIN || paddr >= X86_OPTROM_MAX)
        return FALSE;
    uint32 off = paddr - X86_OPTROM_MIN;
    if (!g_optrom_present[off / 512u] || paddr + size > X86_OPTROM_MAX)
        return FALSE;
    uint32 v = 0u;
    for (uint32 i = 0u; i < size; i++)
        v |= ((uint32)g_optrom_img[off + i]) << (i * 8u);
    *val = v;
    return TRUE;
}

static t_bool optrom_mmio_wr (uint32 paddr, uint32 val, uint32 size)
{
    (void)val;
    (void)size;
    if (paddr < X86_OPTROM_MIN || paddr >= X86_OPTROM_MAX)
        return FALSE;
    return g_optrom_present[(paddr - X86_OPTROM_MIN) / 512u];
}

static const X86_PERIPH_OPS optrom_ops = {
    "OPTROM",
    NULL,
    NULL,
    optrom_mmio_rd,
    optrom_mmio_wr,
    NULL
};

static void x86_optrom_register (void)
{
    x86_register_periph (&optrom_ops);
}

t_stat x86_optrom_load (uint32 base_addr, const char *path)
{
    if (!path || base_addr < X86_OPTROM_MIN || base_addr >= X86_OPTROM_MAX ||
        (base_addr & 0x7FFu) != 0u)
        return sim_messagef (SCPE_ARG, "OPTROM address must be 2 KB-aligned in C8000-EE000\n");
    FILE *fp = fopen (path, "rb");
    if (!fp)
        return SCPE_OPENERR;
    fseek (fp, 0, SEEK_END);
    long sz = ftell (fp);
    fseek (fp, 0, SEEK_SET);
    if (sz <= 0 || (uint64_t)base_addr + (uint64_t)sz > X86_OPTROM_MAX) {
        fclose (fp);
        return SCPE_ARG;
    }
    uint32 off = base_addr - X86_OPTROM_MIN;
    size_t got = fread (&g_optrom_img[off], 1, (size_t)sz, fp);
    fclose (fp);
    if (got != (size_t)sz)
        return SCPE_IOERR;
    uint32 nblk = ((uint32)sz + 511u) / 512u;
    for (uint32 i = 0u; i < nblk; i++)
        g_optrom_present[(off / 512u) + i] = TRUE;
    snprintf (g_optrom_desc, sizeof (g_optrom_desc), "0x%05X (%ld B)", base_addr, sz);
    return SCPE_OK;
}

static t_stat rom_set_optrom (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)desc;
    if (!cptr || *cptr == '\0')
        return SCPE_ARG;
    if (strcasecmp (cptr, "OFF") == 0 || strcasecmp (cptr, "CLEAR") == 0) {
        memset (g_optrom_present, 0, sizeof (g_optrom_present));
        g_optrom_desc[0] = '\0';
        return SCPE_OK;
    }
    const char *colon = strchr (cptr, ':');
    if (!colon)
        return SCPE_ARG;
    char *endp = NULL;
    uint32 addr = (uint32)strtoul (cptr, &endp, 16);
    if (endp != colon)
        return SCPE_ARG;
    return x86_optrom_load (addr, colon + 1);
}

static t_stat rom_show_optrom (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf (st, "%s", g_optrom_desc[0] ? g_optrom_desc : "none");
    return SCPE_OK;
}

static MTAB rom_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "OPTROM", "OPTROM=<hexaddr>:<path>|OFF",
      &rom_set_optrom, &rom_show_optrom, NULL, "Map read-only Option ROM in C8000-EE000" },
    { 0 }
};

static const char *rom_desc (DEVICE *dptr)
{
    (void)dptr;
    return "System BIOS ROM (64 KB-256 KB, 0xF0000-0xFFFFF)";
}

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 20, 1, 16, 8,
    NULL, NULL, NULL,
    NULL, &rom_attach, &rom_detach,
    NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL,
    &rom_desc
};

/* =========================================================================
 * Console / VGA devices
 * ========================================================================= */
static const char *tti_desc (DEVICE *dptr)
{
    (void)dptr;
    return "COM1 16550A Serial Console UART (0x3F8, IRQ 4)";
}

static UNIT tti_unit = { UDATA (NULL, 0, 0) };
DEVICE tti_dev = {
    "TTI", &tti_unit, NULL, NULL,
    1, 8, 8, 1, 8, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL,
    &tti_desc
};

static MTAB vga_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "TEXT", NULL, NULL, &x86_vga_show_text, NULL, "Display 80x25 VGA text buffer" },
    { MTAB_XTD | MTAB_VDV, 0, "MODE", NULL, NULL, &x86_vga_show_mode, NULL, "Display active VGA/SVGA resolution & mode" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "TYPE", "TYPE", &x86_vga_set_type, NULL, NULL, "Inject ASCII keystrokes into i8042" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "PASTE", "PASTE", &x86_vga_set_paste, NULL, NULL, "Enqueue ASCII text into Tier 1 paste queue" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "MOUSE", "MOUSE", &x86_vga_set_mouse, NULL, NULL, "Inject PS/2 mouse packet (dx,dy,btn)" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "SCREENSHOT", "SCREENSHOT", &x86_vga_set_screenshot, NULL, NULL, "Dump rendered VGA/SVGA frame to PPM" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "WINDOW", &x86_vga_set_window, NULL, NULL, "Open SDL2 VGA/SVGA display window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOWINDOW", &x86_vga_set_window, NULL, NULL, "Close SDL2 VGA/SVGA display window" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "FULLSCREEN", &x86_vga_set_fullscreen, NULL, NULL, "Enable native fullscreen mode" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOFULLSCREEN", &x86_vga_set_fullscreen, NULL, NULL, "Disable fullscreen mode (windowed)" },
    { MTAB_XTD | MTAB_VDV, 0, "FULLSCREEN", NULL, NULL, &x86_vga_show_fullscreen, NULL, "Display fullscreen state" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "STRETCH", &x86_vga_set_stretch, NULL, NULL, "Stretch video to fill window/screen (ignore aspect ratio)" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOSTRETCH", &x86_vga_set_stretch, NULL, NULL, "Preserve guest aspect ratio" },
    { MTAB_XTD | MTAB_VDV, 0, "STRETCH", NULL, NULL, &x86_vga_show_stretch, NULL, "Display aspect-stretch state" },
    { 0 }
};

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
static DEBTAB vga_deb[] = {
    { "KEY",    SIM_VID_DBG_KEY,    "SDL2 keyboard events" },
    { "MOUSE",  SIM_VID_DBG_MOUSE,  "SDL2 mouse events" },
    { "CURSOR", SIM_VID_DBG_CURSOR, "SDL2 cursor events" },
    { "VIDEO",  SIM_VID_DBG_VIDEO,  "SDL2 video window events" },
    { NULL, 0 }
};
#endif

static const char *vga_desc (DEVICE *dptr)
{
    (void)dptr;
    return "S3 Trio64V+ (86C765) PCI SVGA Adapter (64 MB LFB, 8514/A 2D GE, VBE 2.0)";
}

static UNIT vga_unit = { UDATA (NULL, 0, 0) };
DEVICE vga_dev = {
    "VGA", &vga_unit, NULL, vga_mod,
    1, 16, 20, 1, 16, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL,
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    DEV_DEBUG, 0, vga_deb,
#else
    0, 0, NULL,
#endif
    NULL, NULL, NULL, NULL, NULL,
    &vga_desc
};

/* =========================================================================
 * P6 Local APIC (0xFEE00000-0xFEE00FFF) & 82093AA I/O APIC (0xFEC00000)
 * ========================================================================= */
static uint32 lapic_svr[X86_MAX_CPUS];
static uint32 lapic_icr_lo[X86_MAX_CPUS];
static uint32 lapic_icr_hi[X86_MAX_CPUS];
static uint32 lapic_tpr[X86_MAX_CPUS];
static uint32 lapic_ldr[X86_MAX_CPUS];
static uint32 lapic_dfr[X86_MAX_CPUS];
static uint32 lapic_esr[X86_MAX_CPUS];
static uint32 lapic_lvt_timer[X86_MAX_CPUS];
static uint32 lapic_lvt_lint0[X86_MAX_CPUS];
static uint32 lapic_lvt_lint1[X86_MAX_CPUS];
static uint32 lapic_lvt_err[X86_MAX_CPUS];
static uint32 lapic_tmr_init[X86_MAX_CPUS];
static uint32 lapic_tmr_div[X86_MAX_CPUS];
static t_uint64 lapic_tmr_start_ns[X86_MAX_CPUS];
static t_uint64 lapic_tmr_next_ns[X86_MAX_CPUS];
static _Atomic uint32 lapic_irr[X86_MAX_CPUS][8];
static uint32 lapic_isr[X86_MAX_CPUS][8];

/* [INTEL-SDM Vol. 3] §8.6.2: Physical vs Logical (Flat/Cluster) APIC ID match */
static t_bool lapic_dest_match_locked (uint32 cpu, uint32 dst_mask, t_bool logical)
{
    if (cpu >= x86_sys.ncpus)
        return FALSE;
    if (!logical)
        return (dst_mask == 0xFFu) || (x86_cpus[cpu].apic_id == dst_mask);
    uint32 ldr = (lapic_ldr[cpu] >> 24) & 0xFFu;
    uint32 dfr = (lapic_dfr[cpu] >> 28) & 0x0Fu;
    if (dfr == 0x0Fu)
        return (ldr & dst_mask) != 0u; /* Flat model */
    if (dfr == 0x00u)
        return ((ldr >> 4) == (dst_mask >> 4)) && ((ldr & dst_mask & 0x0Fu) != 0u); /* Cluster */
    return FALSE;
}

t_bool x86_lapic_match_dest (uint32 cpu, uint32 dst_mask, t_bool logical)
{
    pthread_mutex_lock (&x86_apic_lock);
    t_bool m = lapic_dest_match_locked (cpu, dst_mask, logical);
    pthread_mutex_unlock (&x86_apic_lock);
    return m;
}

/* [INTEL-SDM Vol. 3] §8.5.4: Local APIC timer divide value encoding (bits 3,1,0) */
static uint32 lapic_tmr_divisor (uint32 dcr)
{
    uint32 code = ((dcr >> 1) & 0x04u) | (dcr & 0x03u);
    static const uint32 divs[8] = { 2u, 4u, 8u, 16u, 32u, 64u, 128u, 1u };
    return divs[code & 7u];
}

static t_uint64 lapic_tmr_period_ns_locked (uint32 cpu)
{
    if (lapic_tmr_init[cpu] == 0u)
        return 0ull;
    /* P6 66 MHz bus clock scaled by Divide Configuration Register */
    uint32 div = lapic_tmr_divisor (lapic_tmr_div[cpu]);
    t_uint64 bus_ns = ((t_uint64)lapic_tmr_init[cpu] * (t_uint64)div * 1000ull) / 66ull;
    if (bus_ns < 1000000ull)
        bus_ns = 1000000ull; /* 1 ms host floor prevents timer storms */
    return bus_ns;
}

static void lapic_timer_tick (t_uint64 now_ns)
{
    uint8 fire_vec[X86_MAX_CPUS];
    memset (fire_vec, 0, sizeof (fire_vec));
    pthread_mutex_lock (&x86_apic_lock);
    for (uint32 cpu = 0; cpu < x86_sys.ncpus; cpu++) {
        if (lapic_tmr_next_ns[cpu] == 0ull || now_ns < lapic_tmr_next_ns[cpu])
            continue;
        uint32 lvt = lapic_lvt_timer[cpu];
        t_bool periodic = (lvt & (1u << 17)) != 0u;
        if (periodic) {
            t_uint64 p = lapic_tmr_period_ns_locked (cpu);
            lapic_tmr_start_ns[cpu] = now_ns;
            lapic_tmr_next_ns[cpu] = p ? (now_ns + p) : 0ull;
        } else {
            lapic_tmr_next_ns[cpu] = 0ull;
        }
        if ((lapic_svr[cpu] & 0x100u) != 0u && (lvt & (1u << 16)) == 0u)
            fire_vec[cpu] = (uint8)(lvt & 0xFFu);
    }
    pthread_mutex_unlock (&x86_apic_lock);
    for (uint32 cpu = 0; cpu < x86_sys.ncpus; cpu++) {
        if (fire_vec[cpu] >= 0x10u)
            x86_lapic_raise_vec (cpu, fire_vec[cpu]);
    }
}

static uint32 ioapic_sel = 0;
static uint32 ioapic_id  = 0x02000000u; /* I/O APIC ID = 2 */
static uint32 ioapic_redir[24 * 2];

static int lapic_highest_bit (const uint32 words[8])
{
    for (int w = 7; w >= 0; w--) {
        if (words[w]) {
            for (int b = 31; b >= 0; b--) {
                if (words[w] & (1u << b))
                    return (w << 5) | b;
            }
        }
    }
    return -1;
}

static int lapic_highest_atomic_bit (const _Atomic uint32 words[8])
{
    for (int w = 7; w >= 0; w--) {
        uint32 v = atomic_load_explicit (&words[w], memory_order_acquire);
        if (v) {
            for (int b = 31; b >= 0; b--) {
                if (v & (1u << b))
                    return (w << 5) | b;
            }
        }
    }
    return -1;
}

void x86_lapic_raise_vec (uint32 cpu, uint8 vec)
{
    if (cpu >= X86_MAX_CPUS || vec < 0x10u)
        return;
    atomic_fetch_or_explicit (&lapic_irr[cpu][vec >> 5], (1u << (vec & 31u)), memory_order_release);
    atomic_store_explicit (&x86_lapic_irq_hint[cpu], 1u, memory_order_release);
    x86_cpu_wake (cpu);
}

static void lapic_try_route_irq (uint32 irq)
{
    pthread_mutex_lock (&x86_apic_lock);
    if (irq >= 24u || (lapic_svr[0] & 0x100u) == 0u) {
        pthread_mutex_unlock (&x86_apic_lock);
        return;
    }
    uint32 lo = ioapic_redir[irq * 2u];
    if (lo & (1u << 16)) {
        pthread_mutex_unlock (&x86_apic_lock);
        return; /* masked in I/O APIC */
    }
    if ((lo & (1u << 15)) != 0u) {
        if ((lo & (1u << 14)) != 0u) {
            pthread_mutex_unlock (&x86_apic_lock);
            return; /* Remote-IRR already in flight for level-triggered IRQ */
        }
        ioapic_redir[irq * 2u] |= (1u << 14); /* Set Remote-IRR */
    }
    uint8 vec = (uint8)(lo & 0xFFu);
    uint32 dmode = (lo >> 8) & 7u; /* [82093AA] §3.2.4: 0=Fixed, 1=LowestPri */
    t_bool logical = (lo & (1u << 11)) != 0u;
    uint32 dst_id = ioapic_redir[irq * 2u + 1u] >> 24;
    t_bool targets[X86_MAX_CPUS];
    t_bool any = FALSE;
    for (uint32 c = 0; c < x86_sys.ncpus; c++) {
        targets[c] = lapic_dest_match_locked (c, dst_id, logical);
        if (targets[c])
            any = TRUE;
    }
    if (!any && !logical)
        targets[0] = TRUE;
    if (dmode == 1u && x86_sys.ncpus > 1u) {
        /* [82093AA] §3.2.4 / [INTEL-SDM] Vol. 3A §10.6.2: Lowest-Priority
         * delivery routes an interrupt to a single matching processor (lowest
         * TPR, round-robin tie-break). Broadcasting to every CPU causes dual
         * KiInterruptDispatch spinlock contention under NT 4.0 HALMPS. */
        static uint32 lp_rr = 0u;
        uint32 best = 0u;
        uint32 best_tpr = 0xFFFFFFFFu;
        t_bool found = FALSE;
        for (uint32 i = 0; i < x86_sys.ncpus; i++) {
            uint32 c = (lp_rr + i) % x86_sys.ncpus;
            if (!targets[c])
                continue;
            uint32 tpr = lapic_tpr[c] & 0xFFu;
            if (!found || tpr < best_tpr) {
                best = c;
                best_tpr = tpr;
                found = TRUE;
            }
        }
        for (uint32 c = 0; c < x86_sys.ncpus; c++)
            targets[c] = (found && c == best);
        if (found)
            lp_rr = (best + 1u) % x86_sys.ncpus;
    }
    sim_debug (IDE_DBG_APIC, &ide_dev, "IOAPIC irq=%u -> vec=%02X dm=%u dst=%02X (%s) t=%u%u svr=%08X\n",
               irq, vec, dmode, (unsigned)dst_id, logical ? "log" : "phys",
               targets[0] ? 1u : 0u, (x86_sys.ncpus > 1u && targets[1]) ? 1u : 0u, lapic_svr[0]);
    pthread_mutex_unlock (&x86_apic_lock);
    if (vec < 0x10u)
        return;
    for (uint32 c = 0; c < x86_sys.ncpus; c++) {
        if (targets[c])
            x86_lapic_raise_vec (c, vec);
    }
}

static void x86_ioapic_set_level (uint32 irq, t_bool level)
{
    if (irq >= 24u)
        return;
    pthread_mutex_lock (&x86_apic_lock);
    uint8 prev = atomic_exchange_explicit (&ioapic_line_level[irq], level ? 1u : 0u, memory_order_acq_rel);
    uint32 lo = ioapic_redir[irq * 2u];
    t_bool is_level = (lo & (1u << 15)) != 0u;
    pthread_mutex_unlock (&x86_apic_lock);
    if (!level)
        return;
    /* [B10] Edge-triggered IRQs only fire on rising edge; level-triggered fire while asserted */
    if (!is_level && prev)
        return;
    lapic_try_route_irq (irq);
}

/* Return TRUE if legacy IRQ (0..15) is unmasked on either the 8259 PIC or
 * the I/O APIC (when LAPIC software enable bit 8 is set). Used so PS/2 mouse
 * polling does not silently drop packets on SMP/IOAPIC guests (NT 4.0 MPS,
 * Windows 2000 HALMPS) where 8259 IMRs are both 0xFF. */
t_bool x86_irq_is_unmasked (uint32 irq)
{
    if (irq < 16u) {
        t_bool pic_unmasked;
        x86_io_lock_acquire ();
        if (irq < 8u)
            pic_unmasked = (pic[0].imr & (1u << irq)) == 0u;
        else
            pic_unmasked = (pic[1].imr & (1u << (irq - 8u))) == 0u;
        x86_io_lock_release ();
        if (pic_unmasked)
            return TRUE;
    }
    if (irq < 24u) {
        t_bool apic_unmasked;
        pthread_mutex_lock (&x86_apic_lock);
        apic_unmasked = ((lapic_svr[0] & 0x100u) != 0u) &&
                        ((ioapic_redir[irq * 2u] & (1u << 16)) == 0u);
        pthread_mutex_unlock (&x86_apic_lock);
        if (apic_unmasked)
            return TRUE;
    }
    return FALSE;
}

static t_bool lapic_has_pending_irq (const X86_CPU_CTX *ctx)
{
    uint32 cpu = ctx ? ctx->apic_id : 0u;
    if (cpu >= X86_MAX_CPUS)
        return FALSE;
    int irr_top = lapic_highest_atomic_bit (lapic_irr[cpu]);
    if (irr_top < 0x10) {
        atomic_store_explicit (&x86_lapic_irq_hint[cpu], 0u, memory_order_release);
        return FALSE;
    }
    pthread_mutex_lock (&x86_apic_lock);
    t_bool ok = FALSE;
    if ((lapic_svr[cpu] & 0x100u) != 0u) {
        int isr_top = lapic_highest_bit (lapic_isr[cpu]);
        int tpr_prio = (int)(lapic_tpr[cpu] & 0xF0u);
        if ((irr_top & 0xF0) > tpr_prio &&
            (isr_top < 0 || (irr_top & 0xF0) > (isr_top & 0xF0)))
            ok = TRUE;
    }
    pthread_mutex_unlock (&x86_apic_lock);
    return ok;
}

static uint8 lapic_ack_pending_irq (X86_CPU_CTX *ctx)
{
    uint32 cpu = ctx ? ctx->apic_id : 0u;
    if (cpu >= X86_MAX_CPUS)
        return 0xFFu;
    pthread_mutex_lock (&x86_apic_lock);
    uint8 out = 0xFFu;
    if ((lapic_svr[cpu] & 0x100u) != 0u) {
        int vec = lapic_highest_atomic_bit (lapic_irr[cpu]);
        if (vec >= 0x10) {
            int isr_top = lapic_highest_bit (lapic_isr[cpu]);
            int tpr_prio = (int)(lapic_tpr[cpu] & 0xF0u);
            if ((vec & 0xF0) > tpr_prio &&
                (isr_top < 0 || (vec & 0xF0) > (isr_top & 0xF0))) {
                atomic_fetch_and_explicit (&lapic_irr[cpu][vec >> 5], ~(1u << (vec & 31)), memory_order_acq_rel);
                lapic_isr[cpu][vec >> 5] |= (1u << (vec & 31));
                out = (uint8)vec;
            }
        }
    }
    pthread_mutex_unlock (&x86_apic_lock);
    return out;
}

static uint32 lapic_rd32 (const X86_CPU_CTX *ctx, uint32 off)
{
    uint32 cpu = ctx ? ctx->apic_id : 0u;
    if (cpu >= X86_MAX_CPUS) cpu = 0u;
    if ((off & 0xF00u) == 0x200u) {
        uint32 idx = ((off & 0xFFu) >> 4) & 7u;
        return atomic_load_explicit (&lapic_irr[cpu][idx], memory_order_acquire);
    }
    pthread_mutex_lock (&x86_apic_lock);
    uint32 v = 0u;
    switch (off & 0xFF0u) {
    case 0x020: v = cpu << 24; break;           /* LAPIC ID */
    case 0x030: v = 0x00040011u; break;         /* P6 version: 0x11, 5 LVT entries */
    case 0x080: v = lapic_tpr[cpu]; break;      /* Task Priority */
    case 0x0A0: v = 0u; break;                  /* Processor Priority (simplified) */
    case 0x0D0: v = lapic_ldr[cpu]; break;      /* Logical Destination */
    case 0x0E0: v = lapic_dfr[cpu]; break;      /* Destination Format */
    case 0x0F0: v = lapic_svr[cpu]; break;      /* Spurious Interrupt Vector */
    case 0x280: v = lapic_esr[cpu]; break;      /* Error Status */
    case 0x300: v = lapic_icr_lo[cpu] & ~(1u << 12); break; /* Delivery idle */
    case 0x310: v = lapic_icr_hi[cpu]; break;
    case 0x320: v = lapic_lvt_timer[cpu]; break;
    case 0x350: v = lapic_lvt_lint0[cpu]; break;
    case 0x360: v = lapic_lvt_lint1[cpu]; break;
    case 0x370: v = lapic_lvt_err[cpu]; break;
    case 0x380: v = lapic_tmr_init[cpu]; break;
    case 0x390: {                               /* Timer Current Count */
        t_uint64 p = lapic_tmr_period_ns_locked (cpu);
        t_uint64 now = x86_monotonic_ns ();
        if (lapic_tmr_next_ns[cpu] == 0ull || p == 0ull)
            v = 0u;
        else if (now >= lapic_tmr_next_ns[cpu])
            v = 0u;
        else {
            t_uint64 rem = lapic_tmr_next_ns[cpu] - now;
            if (rem > p) rem = p;
            v = (uint32)(((t_uint64)lapic_tmr_init[cpu] * rem) / p);
        }
        break;
    }
    case 0x3E0: v = lapic_tmr_div[cpu]; break;
    default:
        if ((off & 0xF00u) == 0x100u) {
            uint32 idx = ((off & 0xFFu) >> 4) & 7u;
            v = lapic_isr[cpu][idx];
        }
        break;
    }
    sim_debug (IDE_DBG_APIC, &ide_dev, "LAPIC[%u] rd %03X = %08X\n", cpu, off & 0xFF0u, v);
    pthread_mutex_unlock (&x86_apic_lock);
    return v;
}

static void lapic_wr32 (X86_CPU_CTX *ctx, uint32 off, uint32 val)
{
    uint32 cpu = ctx ? ctx->apic_id : 0u;
    if (cpu >= X86_MAX_CPUS) cpu = 0u;
    t_bool send_ipi = FALSE;
    uint32 icr_hi = 0u;
    pthread_mutex_lock (&x86_apic_lock);
    sim_debug (IDE_DBG_APIC, &ide_dev, "LAPIC[%u] wr %03X = %08X\n", cpu, off & 0xFF0u, val);
    switch (off & 0xFF0u) {
    case 0x080:
        lapic_tpr[cpu] = val;
        break;
    case 0x0B0: {
        /* [INTEL-SDM] EOI clears highest-priority bit in ISR.
         * [B10] Also clear IOAPIC Remote-IRR (bit 14) for level-triggered entries
         * matching this vector, and re-assert if the line is still high. */
        int top = lapic_highest_bit (lapic_isr[cpu]);
        uint32 reassert_mask = 0u;
        if (top >= 0) {
            lapic_isr[cpu][top >> 5] &= ~(1u << (top & 31));
            for (uint32 q = 0; q < 24u; q++) {
                uint32 lo = ioapic_redir[q * 2u];
                if ((lo & (1u << 15)) && (lo & (1u << 14)) && ((lo & 0xFFu) == (uint32)top)) {
                    ioapic_redir[q * 2u] = lo & ~(1u << 14);
                    if (atomic_load_explicit (&ioapic_line_level[q], memory_order_acquire) && !(lo & (1u << 16)))
                        reassert_mask |= (1u << q);
                }
            }
        }
        pthread_mutex_unlock (&x86_apic_lock);
        for (uint32 q = 0; reassert_mask && q < 24u; q++) {
            if (reassert_mask & (1u << q))
                lapic_try_route_irq (q);
        }
        return;
    }
    case 0x0D0:
        lapic_ldr[cpu] = val & 0xFF000000u;
        break;
    case 0x0E0:
        lapic_dfr[cpu] = val | 0x0FFFFFFFu;
        break;
    case 0x0F0:
        lapic_svr[cpu] = val;
        break;
    case 0x280:
        lapic_esr[cpu] = 0u;
        break;
    case 0x300:
        lapic_icr_lo[cpu] = val;
        icr_hi = lapic_icr_hi[cpu];
        send_ipi = TRUE;
        break;
    case 0x310:
        lapic_icr_hi[cpu] = val;
        break;
    case 0x320:
        lapic_lvt_timer[cpu] = val;
        break;
    case 0x350:
        lapic_lvt_lint0[cpu] = val;
        break;
    case 0x360:
        lapic_lvt_lint1[cpu] = val;
        break;
    case 0x370:
        lapic_lvt_err[cpu] = val;
        break;
    case 0x380: {
        lapic_tmr_init[cpu] = val;
        t_uint64 p = lapic_tmr_period_ns_locked (cpu);
        t_uint64 now = x86_monotonic_ns ();
        lapic_tmr_start_ns[cpu] = now;
        lapic_tmr_next_ns[cpu] = p ? (now + p) : 0ull;
        break;
    }
    case 0x3E0:
        lapic_tmr_div[cpu] = val & 0x0Bu;
        break;
    default:
        break;
    }
    pthread_mutex_unlock (&x86_apic_lock);
    if (send_ipi)
        x86_lapic_send_ipi (ctx, val, icr_hi);
}

static uint32 ioapic_rd32 (uint32 off)
{
    uint32 v = 0u;
    pthread_mutex_lock (&x86_apic_lock);
    if ((off & 0xFFu) == 0x00u)
        v = ioapic_sel;
    else if ((off & 0xFFu) == 0x10u) {
        switch (ioapic_sel & 0xFFu) {
        case 0x00: v = ioapic_id; break;
        case 0x01: v = 0x00170011u; break;      /* 82093AA: ver 0x11, 24 entries */
        case 0x02: v = ioapic_id; break;        /* Arbitration ID */
        default:
            if (ioapic_sel >= 0x10u && ioapic_sel < 0x40u)
                v = ioapic_redir[ioapic_sel - 0x10u];
            break;
        }
    }
    pthread_mutex_unlock (&x86_apic_lock);
    return v;
}

static void ioapic_wr32 (uint32 off, uint32 val)
{
    pthread_mutex_lock (&x86_apic_lock);
    if ((off & 0xFFu) == 0x00u) {
        ioapic_sel = val & 0xFFu;
    } else if ((off & 0xFFu) == 0x10u) {
        switch (ioapic_sel & 0xFFu) {
        case 0x00:
            ioapic_id = val & 0x0F000000u;
            break;
        default:
            if (ioapic_sel >= 0x10u && ioapic_sel < 0x40u) {
                uint32 idx = ioapic_sel - 0x10u;
                uint32 old_lo = ioapic_redir[idx];
                if ((idx & 1u) == 0u) {
                    /* [82093AA] §3.2.4: Remote-IRR (bit 14) is RO; cleared if switching to edge */
                    uint32 rirr = (val & (1u << 15)) ? (old_lo & (1u << 14)) : 0u;
                    ioapic_redir[idx] = (val & ~(1u << 14)) | rirr;
                } else {
                    ioapic_redir[idx] = val;
                }
                sim_debug (IDE_DBG_APIC, &ide_dev, "IOAPIC wr redir[%02X] = %08X\n",
                           idx, ioapic_redir[idx]);
                if ((idx & 1u) == 0u) {
                    uint32 q = idx >> 1;
                    uint32 new_lo = ioapic_redir[idx];
                    /* If newly unmasked level-triggered pin is asserted, route immediately */
                    if ((new_lo & (1u << 15)) && !(new_lo & (1u << 16)) && !(new_lo & (1u << 14)) &&
                        atomic_load_explicit (&ioapic_line_level[q], memory_order_acquire)) {
                        pthread_mutex_unlock (&x86_apic_lock);
                        lapic_try_route_irq (q);
                        return;
                    }
                }
            }
            break;
        }
    }
    pthread_mutex_unlock (&x86_apic_lock);
}

/* =========================================================================
 * Intel MultiProcessor Specification 1.4 Tables (_MP_ + PCMP)
 * Enables Windows NT 4.0 / Linux SMP to discover both Pentium Pro CPUs.
 * ========================================================================= */
static uint8 mp_checksum (const uint8 *p, uint32 len)
{
    uint8 sum = 0;
    for (uint32 i = 0; i < len; i++)
        sum = (uint8)(sum + p[i]);
    return (uint8)(0u - sum);
}

static void wr_le16 (uint8 *p, uint16 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)(v >> 8);
}

static void wr_le32 (uint8 *p, uint32 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
}

void x86_mp_build_tables (void)
{
    if (!x86_sys.mem || x86_sys.mem_size <= X86_MP_CT_ADDR + 256u)
        return;
    if (x86_sys.ncpus < 2u) {
        /* Do not publish an MP 1.4 _MP_ table when configured with a single CPU;
         * NCPUS=2 builds the full Dual-P6 _MP_ + PCMP configuration table. */
        memset (x86_sys.mem + X86_MP_FP_ADDR, 0, 16);
        return;
    }

    /* Build PCMP configuration table at X86_MP_CT_ADDR */
    uint8 *ct = x86_sys.mem + X86_MP_CT_ADDR;
    memset (ct, 0, 512);
    memcpy (ct + 0,  "PCMP", 4);
    wr_le16 (ct + 4, 0);                        /* base table length (filled below) */
    ct[6] = 4;                                  /* MP Spec 1.4 */
    memcpy (ct + 8,  "INTEL   ", 8);            /* OEM ID */
    memcpy (ct + 16, "PR440FX     ", 12);       /* Product ID (Intel Providence PR440FX) */
    wr_le16 (ct + 34, 0);                       /* entry count (filled below) */
    wr_le32 (ct + 36, X86_LAPIC_BASE);          /* Local APIC base */

    uint32 off = 44;
    uint16 entries = 0;

    /* Processor entries (Type 0, 20 bytes each) */
    for (uint32 i = 0; i < x86_sys.ncpus; i++) {
        uint8 *e = ct + off;
        e[0] = 0;                               /* Entry type: Processor */
        e[1] = (uint8)i;                        /* Local APIC ID */
        e[2] = 0x11;                            /* Local APIC version (P6) */
        e[3] = (i == 0) ? 0x03 : 0x01;          /* EN=1, BP=1 for CPU0 */
        wr_le32 (e + 4, PPRO_CPUID_SIG);        /* Family 6 / Model 1 / Stepping 9 */
        wr_le32 (e + 8, PPRO_CPUID_EDX);        /* Feature flags */
        off += 20;
        entries++;
    }

    /* Bus entries (Type 1, 8 bytes each): Bus 0 = PCI, Bus 1 = ISA [MP14] §4.3.2 */
    {
        uint8 *e = ct + off;
        e[0] = 1;                               /* Entry type: Bus */
        e[1] = 0;                               /* Bus ID 0: PCI */
        memcpy (e + 2, "PCI   ", 6);
        off += 8;
        entries++;
    }
    {
        uint8 *e = ct + off;
        e[0] = 1;                               /* Entry type: Bus */
        e[1] = 1;                               /* Bus ID 1: ISA */
        memcpy (e + 2, "ISA   ", 6);
        off += 8;
        entries++;
    }

    /* I/O APIC entry (Type 2, 8 bytes) */
    {
        uint8 *e = ct + off;
        e[0] = 2;                               /* Entry type: I/O APIC */
        e[1] = 2;                               /* I/O APIC ID = 2 */
        e[2] = 0x11;                            /* 82093AA version */
        e[3] = 0x01;                            /* Enabled */
        wr_le32 (e + 4, X86_IOAPIC_BASE);
        off += 8;
        entries++;
    }

    /* I/O Interrupt Assignment entries (Type 3, 8 bytes each) [MP14] §4.3.4:
     * ISA IRQs 0..15 on Bus 1, reserving INTINs used by enabled PCI devices
     * (RTL8139, MSER, SYM) for level-triggered PCI INTA# entries on Bus 0. */
    t_bool has_mser = x86_mser_is_enabled ();
    t_bool has_rl   = x86_rtl8139_is_attached ();
    t_bool has_sym  = x86_sym_is_enabled ();
    uint32 mser_slot = x86_mser_get_slot ();
    uint32 sym_slot  = x86_sym_get_slot ();
    uint32 rl_irq   = has_rl   ? x86_pci_route_irq (3u, 1u)        : 0u;
    uint32 mser_irq = has_mser ? x86_pci_route_irq (mser_slot, 1u) : 0u;
    uint32 sym_irq  = has_sym  ? x86_pci_route_irq (sym_slot, 1u)  : 0u;
    for (uint8 irq = 0; irq < 16; irq++) {
        if ((has_rl && irq == rl_irq) ||
            (has_mser && irq == mser_irq) ||
            (has_sym && irq == sym_irq))
            continue;
        uint8 *e = ct + off;
        e[0] = 3;                               /* Entry type: I/O Interrupt Assignment */
        e[1] = 0;                               /* INT (vectored) */
        wr_le16 (e + 2, 0);                     /* Default polarity/trigger (ISA edge) */
        e[4] = 1;                               /* Source bus: ISA (Bus ID 1) */
        e[5] = irq;                             /* Source bus IRQ */
        e[6] = 2;                               /* Destination I/O APIC ID = 2 */
        e[7] = irq;                             /* Destination I/O APIC INTIN */
        off += 8;
        entries++;
    }

    /* PCI Bus 0 INTA# entries (Type 3): active-low, level-triggered (flags=0x000F).
     * Source Bus IRQ encoding: bits [7:2] = PCI device number, bits [1:0] = pin (0=INTA#). */
    if (has_rl) {
        uint8 *e = ct + off;
        e[0] = 3;                               /* Entry type: I/O Interrupt Assignment */
        e[1] = 0;                               /* INT (vectored) */
        wr_le16 (e + 2, 0x000Fu);               /* Active-low, level-triggered */
        e[4] = 0;                               /* Source bus: PCI (Bus ID 0) */
        e[5] = (uint8)((3u << 2) | 0u);         /* PCI 00:03.0 INTA# (RTL8139) */
        e[6] = 2;                               /* Destination I/O APIC ID = 2 */
        e[7] = (uint8)rl_irq;                   /* Destination I/O APIC INTIN */
        off += 8;
        entries++;
    }
    if (has_mser) {
        uint8 *e = ct + off;
        e[0] = 3;                               /* Entry type: I/O Interrupt Assignment */
        e[1] = 0;                               /* INT (vectored) */
        wr_le16 (e + 2, 0x000Fu);               /* Active-low, level-triggered */
        e[4] = 0;                               /* Source bus: PCI (Bus ID 0) */
        e[5] = (uint8)((mser_slot << 2) | 0u);  /* Dynamic PCI MSER slot INTA# */
        e[6] = 2;                               /* Destination I/O APIC ID = 2 */
        e[7] = (uint8)mser_irq;                 /* Destination I/O APIC INTIN */
        off += 8;
        entries++;
    }
    if (has_sym) {
        uint8 *e = ct + off;
        e[0] = 3;                               /* Entry type: I/O Interrupt Assignment */
        e[1] = 0;                               /* INT (vectored) */
        wr_le16 (e + 2, 0x000Fu);               /* Active-low, level-triggered */
        e[4] = 0;                               /* Source bus: PCI (Bus ID 0) */
        e[5] = (uint8)((sym_slot << 2) | 0u);   /* Dynamic PCI SYM 53C875 slot INTA# */
        e[6] = 2;                               /* Destination I/O APIC ID = 2 */
        e[7] = (uint8)sym_irq;                  /* Destination I/O APIC INTIN */
        off += 8;
        entries++;
    }

    /* Local APIC LINT0/LINT1 entries (Type 4, 8 bytes each) */
    for (uint8 lint = 0; lint < 2; lint++) {
        uint8 *e = ct + off;
        e[0] = 4;                               /* Local Interrupt Assignment */
        e[1] = (lint == 0) ? 3 : 1;             /* LINT0 = ExtINT, LINT1 = NMI */
        wr_le16 (e + 2, 0);                     /* Default polarity/trigger */
        e[4] = 1;                               /* Source bus: ISA (Bus ID 1) */
        e[5] = 0;                               /* Source IRQ */
        e[6] = 0xFF;                            /* All Local APICs */
        e[7] = lint;
        off += 8;
        entries++;
    }

    wr_le16 (ct + 4, (uint16)off);
    wr_le16 (ct + 34, entries);
    ct[7] = mp_checksum (ct, off);

    /* Build _MP_ floating pointer structure at X86_MP_FP_ADDR (16 bytes) */
    uint8 *fp = x86_sys.mem + X86_MP_FP_ADDR;
    memset (fp, 0, 16);
    memcpy (fp + 0, "_MP_", 4);
    wr_le32 (fp + 4, X86_MP_CT_ADDR);
    fp[8] = 1;                                  /* Length = 1 paragraph (16 bytes) */
    fp[9] = 4;                                  /* MP Spec 1.4 */
    fp[10] = mp_checksum (fp, 16);
}

/* =========================================================================
 * Physical memory & I/O dispatch with thin peripheral callbacks
 * ========================================================================= */
static inline t_bool phys_is_direct_ram (uint32 paddr, uint32 size)
{
    return (paddr <= 0x000A0000u && size <= 0x000A0000u - paddr) ||
           (paddr >= 0x00100000u && paddr <= x86_sys.mem_size &&
            size <= x86_sys.mem_size - paddr);
}

t_bool x86_phys_is_direct_ram (uint32 paddr, uint32 size)
{
    return phys_is_direct_ram (paddr, size);
}

static t_bool periph_mmio_rd (uint32 addr, uint32 size, uint32 *out_v)
{
    x86_io_lock_acquire ();
    for (int i = 0; i < x86_periph_count; i++) {
        uint32 v = 0;
        if (x86_periphs[i]->mem_rd && x86_periphs[i]->mem_rd (addr, size, &v)) {
            *out_v = v;
            x86_io_lock_release ();
            return TRUE;
        }
    }
    x86_io_lock_release ();
    return FALSE;
}

static t_bool periph_mmio_wr (uint32 addr, uint32 val, uint32 size)
{
    x86_io_lock_acquire ();
    for (int i = 0; i < x86_periph_count; i++) {
        if (x86_periphs[i]->mem_wr && x86_periphs[i]->mem_wr (addr, val, size)) {
            x86_io_lock_release ();
            return TRUE;
        }
    }
    x86_io_lock_release ();
    return FALSE;
}

uint8 x86_cpu_phys_rd8 (X86_CPU_CTX *ctx, uint32 paddr)
{
    paddr &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if (phys_is_direct_ram (paddr, 1u))
        return x86_sys.mem[paddr];
    if (paddr >= X86_LAPIC_BASE && paddr < (X86_LAPIC_BASE + X86_LAPIC_SIZE)) {
        uint32 v = lapic_rd32 (ctx, paddr - X86_LAPIC_BASE);
        return (uint8)(v >> ((paddr & 3u) * 8u));
    }
    if (paddr >= X86_IOAPIC_BASE && paddr < (X86_IOAPIC_BASE + X86_IOAPIC_SIZE)) {
        uint32 v = ioapic_rd32 (paddr - X86_IOAPIC_BASE);
        return (uint8)(v >> ((paddr & 3u) * 8u));
    }
    /* [P3] Lockless BIOS ROM & VGA LFB fast paths before peripheral MMIO lock */
    if (x86_sys.rom_size && paddr >= x86_sys.rom_base && paddr < X86_ROM_TOP)
        return x86_sys.rom[paddr - x86_sys.rom_base];
    {
        uint8 *lfbp = x86_vga_lfb_direct (paddr, 1u, FALSE);
        if (lfbp)
            return *lfbp;
    }
    {
        uint32 v = 0;
        if (periph_mmio_rd (paddr, 1u, &v))
            return (uint8)v;
    }
    if (paddr < x86_sys.mem_size)
        return x86_sys.mem[paddr];
    return 0xFFu;
}

uint8 x86_phys_rd8 (uint32 paddr)
{
    return x86_cpu_phys_rd8 (&x86_cpus[0], paddr);
}

uint16 x86_cpu_phys_rd16 (X86_CPU_CTX *ctx, uint32 paddr)
{
    uint32 a = paddr & (x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF);
    if (phys_is_direct_ram (a, 2u)) {
#if X86_HOST_LITTLE_ENDIAN
        uint16 v;
        memcpy (&v, x86_sys.mem + a, 2u);
        return v;
#else
        return (uint16)x86_sys.mem[a] | ((uint16)x86_sys.mem[a + 1u] << 8);
#endif
    }
    if (a >= 0xA0000u) {
        uint8 *lfbp = x86_vga_lfb_direct (a, 2u, FALSE);
        if (lfbp) {
#if X86_HOST_LITTLE_ENDIAN
            uint16 v;
            memcpy (&v, lfbp, 2u);
            return v;
#else
            return (uint16)lfbp[0] | ((uint16)lfbp[1] << 8);
#endif
        }
        uint32 v = 0;
        if (periph_mmio_rd (a, 2u, &v))
            return (uint16)(v & 0xFFFFu);
    }
    uint8 lo = x86_cpu_phys_rd8 (ctx, paddr);
    uint8 hi = x86_cpu_phys_rd8 (ctx, paddr + 1u);
    return (uint16)lo | ((uint16)hi << 8);
}

uint16 x86_phys_rd16 (uint32 paddr)
{
    return x86_cpu_phys_rd16 (&x86_cpus[0], paddr);
}

uint32 x86_cpu_phys_rd32 (X86_CPU_CTX *ctx, uint32 paddr)
{
    uint32 a = paddr & (x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF);
    if (phys_is_direct_ram (a, 4u)) {
#if X86_HOST_LITTLE_ENDIAN
        uint32 v;
        memcpy (&v, x86_sys.mem + a, 4u);
        return v;
#else
        return (uint32)x86_sys.mem[a] | ((uint32)x86_sys.mem[a + 1u] << 8) |
               ((uint32)x86_sys.mem[a + 2u] << 16) | ((uint32)x86_sys.mem[a + 3u] << 24);
#endif
    }
    if (a >= X86_LAPIC_BASE && a < (X86_LAPIC_BASE + X86_LAPIC_SIZE))
        return lapic_rd32 (ctx, a - X86_LAPIC_BASE);
    if (a >= X86_IOAPIC_BASE && a < (X86_IOAPIC_BASE + X86_IOAPIC_SIZE))
        return ioapic_rd32 (a - X86_IOAPIC_BASE);
    if (a >= 0xA0000u) {
        uint8 *lfbp = x86_vga_lfb_direct (a, 4u, FALSE);
        if (lfbp) {
#if X86_HOST_LITTLE_ENDIAN
            uint32 v;
            memcpy (&v, lfbp, 4u);
            return v;
#else
            return (uint32)lfbp[0] | ((uint32)lfbp[1] << 8) |
                   ((uint32)lfbp[2] << 16) | ((uint32)lfbp[3] << 24);
#endif
        }
        uint32 v = 0;
        if (periph_mmio_rd (a, 4u, &v))
            return v;
    }
    return (uint32)x86_cpu_phys_rd16 (ctx, paddr) | ((uint32)x86_cpu_phys_rd16 (ctx, paddr + 2u) << 16);
}

uint32 x86_phys_rd32 (uint32 paddr)
{
    return x86_cpu_phys_rd32 (&x86_cpus[0], paddr);
}

void x86_phys_wr8 (uint32 paddr, uint8 val)
{
    paddr &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if (phys_is_direct_ram (paddr, 1u)) {
        x86_sys.mem[paddr] = val;
        x86_jit_invalidate_phys (paddr);
        return;
    }
    {
        uint8 *lfbp = x86_vga_lfb_direct (paddr, 1u, TRUE);
        if (lfbp) {
            *lfbp = val;
            return;
        }
    }
    if (periph_mmio_wr (paddr, val, 1u))
        return;
    /* BIOS ROM is read-only */
    if (x86_sys.rom_size && paddr >= x86_sys.rom_base && paddr < X86_ROM_TOP)
        return;
    if (paddr < x86_sys.mem_size) {
        x86_sys.mem[paddr] = val;
        x86_jit_invalidate_phys (paddr);
    }
}

void x86_phys_wr16 (uint32 paddr, uint16 val)
{
    uint32 a = paddr & (x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF);
    if (phys_is_direct_ram (a, 2u)) {
#if X86_HOST_LITTLE_ENDIAN
        memcpy (x86_sys.mem + a, &val, 2u);
#else
        x86_sys.mem[a]      = (uint8)(val & 0xFFu);
        x86_sys.mem[a + 1u] = (uint8)(val >> 8);
#endif
        x86_jit_invalidate_phys (a);
        if ((a & 0xFFFu) == 0xFFFu)
            x86_jit_invalidate_phys (a + 1u);
        return;
    }
    if (a >= 0xA0000u) {
        uint8 *lfbp = x86_vga_lfb_direct (a, 2u, TRUE);
        if (lfbp) {
#if X86_HOST_LITTLE_ENDIAN
            memcpy (lfbp, &val, 2u);
#else
            lfbp[0] = (uint8)(val & 0xFFu);
            lfbp[1] = (uint8)(val >> 8);
#endif
            return;
        }
        if (periph_mmio_wr (a, (uint32)val, 2u))
            return;
    }
    x86_phys_wr8 (paddr, (uint8)(val & 0xFFu));
    x86_phys_wr8 (paddr + 1u, (uint8)(val >> 8));
}

void x86_cpu_phys_wr8 (X86_CPU_CTX *ctx, uint32 paddr, uint8 val)
{
    (void)ctx;
    x86_phys_wr8 (paddr, val);
}

void x86_cpu_phys_wr16 (X86_CPU_CTX *ctx, uint32 paddr, uint16 val)
{
    (void)ctx;
    x86_phys_wr16 (paddr, val);
}

void x86_cpu_phys_wr32 (X86_CPU_CTX *ctx, uint32 paddr, uint32 val)
{
    uint32 a = paddr & (x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF);
    if (phys_is_direct_ram (a, 4u)) {
#if X86_HOST_LITTLE_ENDIAN
        memcpy (x86_sys.mem + a, &val, 4u);
#else
        x86_sys.mem[a]      = (uint8)(val & 0xFFu);
        x86_sys.mem[a + 1u] = (uint8)((val >> 8) & 0xFFu);
        x86_sys.mem[a + 2u] = (uint8)((val >> 16) & 0xFFu);
        x86_sys.mem[a + 3u] = (uint8)(val >> 24);
#endif
        x86_jit_invalidate_phys (a);
        if ((a & 0xFFFu) > 0xFFCu)
            x86_jit_invalidate_phys (a + 3u);
        return;
    }
    if (a >= X86_LAPIC_BASE && a < (X86_LAPIC_BASE + X86_LAPIC_SIZE)) {
        lapic_wr32 (ctx, a - X86_LAPIC_BASE, val);
        return;
    }
    if (a >= X86_IOAPIC_BASE && a < (X86_IOAPIC_BASE + X86_IOAPIC_SIZE)) {
        ioapic_wr32 (a - X86_IOAPIC_BASE, val);
        return;
    }
    if (a >= 0xA0000u) {
        uint8 *lfbp = x86_vga_lfb_direct (a, 4u, TRUE);
        if (lfbp) {
#if X86_HOST_LITTLE_ENDIAN
            memcpy (lfbp, &val, 4u);
#else
            lfbp[0] = (uint8)(val & 0xFFu);
            lfbp[1] = (uint8)((val >> 8) & 0xFFu);
            lfbp[2] = (uint8)((val >> 16) & 0xFFu);
            lfbp[3] = (uint8)((val >> 24) & 0xFFu);
#endif
            return;
        }
        if (periph_mmio_wr (a, val, 4u))
            return;
    }
    x86_phys_wr16 (paddr, (uint16)(val & 0xFFFFu));
    x86_phys_wr16 (paddr + 2u, (uint16)(val >> 16));
}

void x86_phys_wr32 (uint32 paddr, uint32 val)
{
    x86_cpu_phys_wr32 (&x86_cpus[0], paddr, val);
}

static uint32 pci_ide_bar4 = 0x0000C001u;              /* PIIX3 16-byte I/O BMIBA (PIO-only stub) */
static t_bool pci_ide_bar4_probe = FALSE;
static uint16 pci_ide_cmd  = 0x0005u;                  /* I/O Space + Bus Master Enable */
static uint8  pci_ide_bm[16];                          /* PIIX3 BMIDE registers (0xC000..0xC00F) */

static uint8 x86_io_rd8_impl (uint16 port);

uint8 x86_io_rd8 (uint16 port)
{
    x86_io_lock_acquire ();
    uint8 v = x86_io_rd8_impl (port);
    x86_io_lock_release ();
    return v;
}

static uint32 pci_cfg_addr = 0;
static uint32 pci_cfg_rd32 (uint32 addr);

static uint8 x86_io_rd8_impl (uint16 port)
{
    uint32 pv = 0;
    if (x86_acpi_io_rd (port, 1u, &pv))
        return (uint8)pv;
    if (x86_io_periph_rd (port, 1u, &pv, x86_io_rd8_tab))
        return (uint8)pv;
    if (port <= 0x0Fu)
        return dma1_rd (port);
    if (port >= 0xC0u && port <= 0xDFu)
        return dma2_rd (port);
    if (port == 0x81u) return dma1.page[2];
    if (port == 0x82u) return dma1.page[3];
    if (port == 0x83u) return dma1.page[1];
    if (port == 0x87u) return dma1.page[0];
    if (port == 0x89u) return dma2.page[2];
    if (port == 0x8Au) return dma2.page[3];
    if (port == 0x8Bu) return dma2.page[1];
    if (port == 0x8Fu) return dma2.page[0];
    if (port == 0x20 || port == 0x21)
        return pic_rd (0, port - 0x20);
    if (port == 0xA0 || port == 0xA1)
        return pic_rd (1, port - 0xA0);
    if (port >= 0x40 && port <= 0x43)
        return pit_rd (port);
    if (port == 0x60)
        return 0;
    if (port == 0x61) {
        kbd_port61 ^= 0x10u;    /* toggle refresh detect bit for BIOS delay loops */
        return (uint8)((kbd_port61 & (uint8)~0x20u) | (pit_ch2_out () ? 0x20u : 0x00u));
    }
    if (port == 0x64)
        return 0x14u;           /* self-test passed, no output buffer full */
    if (port == 0x71) {
        uint8 reg = cmos_idx & 0x7Fu;
        if (reg == 0x5Fu)
            return (uint8)((x86_sys.ncpus > 0u) ? (x86_sys.ncpus - 1u) : 0u);
        cmos_refresh_time ();
        uint8 val = cmos_ram[reg];
        if (reg == 0x0Au) {
            /* [MC146818] §2.1: Align UIP (bit 7) to the 2 ms window before each
             * real wall-clock second rollover (clear when Reg B SET is active). */
            if (cmos_ram[0x0Bu] & 0x80u) {
                val &= 0x7Fu;
            } else {
                struct timespec ts;
                if (clock_gettime (CLOCK_REALTIME, &ts) == 0 && ts.tv_nsec >= 998000000L)
                    val |= 0x80u;
                else
                    val &= 0x7Fu;
            }
        }
        if (reg == 0x0Cu) {
            /* [MC146818] Reading Status Register C clears interrupt flags and IRQ 8 */
            cmos_ram[0x0Cu] = 0u;
            x86_pic_set_irq (8, FALSE);
        }
        return val;
    }
    if (port == 0x92)
        return x86_sys.a20_enabled ? 0x02u : 0x00u;
    if (port >= 0xCFCu && port <= 0xCFFu)
        return (uint8)((pci_cfg_rd32 (pci_cfg_addr) >> ((port & 3u) * 8u)) & 0xFFu);
    if ((port >= 0x1F0 && port <= 0x1F7) || (port >= 0x170 && port <= 0x177)) {
        int ch = (port >= 0x1F0) ? 0 : 1;
        if (!ide_ch_has_drive (ch)) {
            sim_debug (IDE_DBG_REG, &ide_dev, "rd %03X = FF (no drive)\n", port);
            return 0xFFu;       /* floating bus when channel has no attached drives */
        }
        uint16 off = (uint16)(port & 7u);
        X86_IDE *ide = &ide_ch[ch];
        uint8 rv = 0xFFu;
        switch (off) {
        case 0: return (uint8)(ide_data_rd16 (ch) & 0xFFu);
        case 1: rv = ide->error; break;
        case 2: rv = ide->sec_cnt; break;
        case 3: rv = ide->sec_num; break;
        case 4: rv = ide->cyl_lo; break;
        case 5: rv = ide->cyl_hi; break;
        case 6: rv = ide->drive_head; break;
        case 7:
            x86_pic_set_irq (ide_irq_num (ch), FALSE);
            rv = ide_status_view (ch, ide->status);
            break;
        }
        sim_debug (IDE_DBG_REG, &ide_dev, "rd %03X = %02X\n", port, rv);
        return rv;
    }
    if (port == 0x3F6)
        return ide_ch_has_drive (0) ? ide_status_view (0, ide_ch[0].status) : 0xFFu;
    if (port == 0x376)
        return ide_ch_has_drive (1) ? ide_status_view (1, ide_ch[1].status) : 0xFFu;
    if (port == 0x3F2 || port == 0x3F4 || port == 0x3F5 || port == 0x3F7)
        return fdc_rd (port);
    if (port == 0x3D4)
        return vga_crtc_idx;
    if (port == 0x3D5)
        return vga_crtc[vga_crtc_idx & 0x1Fu];
    if (port == 0x3DA) {
        vga_status ^= 0x09u;    /* toggle VBlank/retrace for BIOS polls */
        return vga_status;
    }
    {
        uint16 uoff = 0;
        int uidx = uart_match_port (port, &uoff);
        if (uidx >= 0)
            return uart_rd (uidx, uoff);
    }
    {
        uint16 bm_base = (uint16)(pci_ide_bar4 & 0xFFF0u);
        if (bm_base && port >= bm_base && port < (uint16)(bm_base + 16u))
            return pci_ide_bm[port - bm_base];
    }
    return 0xFFu;
}

uint16 x86_io_rd16 (uint16 port)
{
    x86_io_lock_acquire ();
    uint16 res = 0u;
    /* [P8] Fast IDE data-port path before peripheral scan */
    if (port == 0x1F0) {
        res = ide_ch_has_drive (0) ? ide_data_rd16 (0) : 0xFFFFu;
        goto done;
    }
    if (port == 0x170) {
        res = ide_ch_has_drive (1) ? ide_data_rd16 (1) : 0xFFFFu;
        goto done;
    }
    uint32 pv = 0;
    if (x86_acpi_io_rd (port, 2u, &pv)) {
        res = (uint16)pv;
        goto done;
    }
    if (x86_io_periph_rd (port, 2u, &pv, x86_io_rd16_tab)) {
        res = (uint16)pv;
        goto done;
    }
    if (port >= 0xCFCu && port <= 0xCFEu) {
        res = (uint16)((pci_cfg_rd32 (pci_cfg_addr) >> ((port & 3u) * 8u)) & 0xFFFFu);
        goto done;
    }
    res = (uint16)x86_io_rd8_impl (port) | ((uint16)x86_io_rd8_impl ((uint16)(port + 1)) << 8);
done:
    x86_io_lock_release ();
    return res;
}

/* =========================================================================
 * PCI Type-1 Config Space (0xCF8 / 0xCFC) - Intel 440FX + PIIX3 + S3 Trio64V+
 *   00:00.0  Intel 440FX Natoma Host Bridge   (8086:1237, class 060000)
 *   00:01.0  Intel PIIX3 ISA Bridge           (8086:7000, class 060100)
 *   00:01.1  Intel PIIX3 IDE Controller       (8086:7010, class 010180)
 *   00:02.0  S3 Trio64V+ VGA Adapter          (5333:8811, class 030000)
 * ========================================================================= */
static uint32 pci_vga_bar0 = X86_VGA_LFB_BASE | 0x08u; /* 16 MB prefetchable LFB */
static t_bool pci_vga_bar0_probe = FALSE;
static uint16 pci_vga_cmd  = 0x0003u;                  /* I/O + Memory space enabled */
static uint32 pci_piix3_pirqrc = 0x80808080u;          /* PIIX3 00:01.0 regs 0x60..0x63 */
static uint8  pci_int_line[3] = { 0, 0, 0 };           /* 01.0, 01.1, 02.0 reg 0x3C */

uint32 x86_pci_route_irq (uint32 dev, uint32 pin)
{
    static const uint8 def_pirq[4] = { 9u, 10u, 9u, 11u };
    uint32 pirq = (dev + (pin ? (pin - 1u) : 0u)) & 3u;
    uint32 cfg = (pci_piix3_pirqrc >> (pirq * 8u)) & 0xFFu;
    if ((cfg & 0x80u) == 0u && cfg >= 1u && cfg <= 15u)
        return cfg;
    return (uint32)def_pirq[pirq];
}

t_bool x86_pci_slot_in_use (uint32 dev, const char *self_name)
{
    if (dev <= 2u || dev >= 32u)
        return TRUE;
    if (dev == 3u && x86_rtl8139_is_attached () &&
        (!self_name || strcmp (self_name, "RL") != 0))
        return TRUE;
    if (dev == x86_mser_get_slot () && x86_mser_is_enabled () &&
        (!self_name || strcmp (self_name, "MSER") != 0))
        return TRUE;
    if (dev == x86_sym_get_slot () && x86_sym_is_enabled () &&
        (!self_name || strcmp (self_name, "SYM") != 0))
        return TRUE;
    return FALSE;
}

void x86_mp_rebuild (void)
{
    if (x86_sys.mem != NULL) {
        x86_mp_build_tables ();
        if (x86_sys.machine == X86_MACH_K8)
            x86_acpi_build_tables ();
    }
}

static uint32 pci_cfg_rd32 (uint32 addr)
{
    if (!(addr & 0x80000000u))
        return 0xFFFFFFFFu;
    uint32 bus = (addr >> 16) & 0xFFu;
    uint32 dev = (addr >> 11) & 0x1Fu;
    uint32 fn  = (addr >> 8)  & 0x07u;
    uint32 reg = addr & 0xFCu;
    if (bus != 0)
        return 0xFFFFFFFFu;

    /* AMD Opteron K8 Northbridge + AMD-8131 PCI-X Tunnel + AMD-8111 I/O Hub [AMD-K8-BKDG] */
    if (x86_sys.machine == X86_MACH_K8) {
        if (dev == 0 && fn == 0) {      /* AMD-8131 PCI-X Bridge/Tunnel */
            if (reg == 0x00) return 0x74501022u;
            if (reg == 0x08) return 0x06040012u;
            return 0x00000000u;
        }
        if (dev == 1 && fn == 0) {      /* AMD-8111 LPC/ISA Bridge */
            if (reg == 0x00) return 0x74681022u;
            if (reg == 0x08) return 0x06010005u;
            if (reg == 0x0C) return 0x00800000u; /* multi-function */
            if (reg == 0x3C) return (uint32)pci_int_line[0];
            if (reg == 0x60) return pci_piix3_pirqrc;
            return 0x00000000u;
        }
        if (dev == 1 && fn == 1) {      /* AMD-8111 Ultra-ATA/133 IDE */
            if (reg == 0x00) return 0x74691022u;
            if (reg == 0x04) return (uint32)pci_ide_cmd;
            if (reg == 0x08) return 0x01018A03u;
            if (reg == 0x20) return pci_ide_bar4_probe ? 0xFFFFFFF1u : pci_ide_bar4;
            if (reg == 0x3C) return (uint32)pci_int_line[1];
            if (reg == 0x40) return 0x80008000u;
            return 0x00000000u;
        }
        if (dev == 1 && fn == 3) {      /* AMD-8111 ACPI Controller */
            if (reg == 0x00) return 0x746B1022u;
            if (reg == 0x08) return 0x06800005u;
            if (reg == 0x58) return X86_ACPI_PM_BASE | 1u;
            return 0x00000000u;
        }
        if (dev == 0x18 && fn <= 3) {   /* K8 Integrated Northbridge (1022:1100..1103) */
            if (reg == 0x00) return (0x11001022u | (fn << 16));
            if (reg == 0x08) return 0x06000000u;
            if (reg == 0x0C) return (fn == 0) ? 0x00800000u : 0x00000000u;
            return 0x00000000u;
        }
    }

    if (dev == 0 && fn == 0) {          /* 440FX Host Bridge */
        if (reg == 0x00) return 0x12378086u;
        if (reg == 0x08) return 0x06000002u;
        return 0x00000000u;
    }
    if (dev == 1 && fn == 0) {          /* PIIX3 ISA Bridge */
        if (reg == 0x00) return 0x70008086u;
        if (reg == 0x08) return 0x06010000u;
        if (reg == 0x0C) return 0x00800000u; /* multi-function header */
        if (reg == 0x3C) return (uint32)pci_int_line[0];
        if (reg == 0x60) return pci_piix3_pirqrc;
        return 0x00000000u;
    }
    if (dev == 1 && fn == 1) {          /* PIIX3 IDE Controller */
        if (reg == 0x00) return 0x70108086u;
        if (reg == 0x04) return (uint32)pci_ide_cmd;
        if (reg == 0x08) return 0x01018000u; /* Legacy IDE + BMIBA (drives advertise PIO-only) */
        if (reg == 0x20) return pci_ide_bar4_probe ? 0xFFFFFFF1u : pci_ide_bar4;
        if (reg == 0x3C) return (uint32)pci_int_line[1];
        if (reg == 0x40) return 0x80008000u; /* IDETIM: primary + secondary decode enabled */
        return 0x00000000u;
    }
    if (dev == 2 && fn == 0) {          /* S3 Trio64V+ VGA (64 MB BAR0: LFB + New MMIO @ +16 MB) */
        if (reg == 0x00) return 0x88115333u;
        if (reg == 0x04) return (uint32)pci_vga_cmd;
        if (reg == 0x08) return 0x03000040u;    /* Display VGA, Rev 0x40 = Trio64V+ (matches CR2F) */
        if (reg == 0x10) return pci_vga_bar0_probe ? 0xFC000008u : pci_vga_bar0;
        if (reg == 0x3C) return (uint32)pci_int_line[2] | 0x00000100u; /* INTA# */
        return 0x00000000u;
    }
    if (dev == 3 && fn == 0 && x86_rtl8139_is_attached ())
        return x86_rtl8139_pci_rd (reg);
    if (dev == x86_mser_get_slot () && fn == 0 && x86_mser_is_enabled ())
        return x86_mser_pci_rd (reg);
    if (dev == x86_sym_get_slot () && fn == 0 && x86_sym_is_enabled ())
        return x86_sym_pci_rd (reg);
    return 0xFFFFFFFFu;
}

static void pci_cfg_wr32 (uint32 addr, uint32 val)
{
    if (!(addr & 0x80000000u))
        return;
    uint32 bus = (addr >> 16) & 0xFFu;
    uint32 dev = (addr >> 11) & 0x1Fu;
    uint32 fn  = (addr >> 8)  & 0x07u;
    uint32 reg = addr & 0xFCu;
    if (bus != 0)
        return;
    if (dev == 1 && fn == 0) {
        if (reg == 0x3C)
            pci_int_line[0] = (uint8)(val & 0xFFu);
        else if (reg == 0x60)
            pci_piix3_pirqrc = val;
        return;
    }
    if (dev == 1 && fn == 1) {
        if (reg == 0x04) {
            pci_ide_cmd = (uint16)(val & 0xFFFFu);
        } else if (reg == 0x20) {
            if (val == 0xFFFFFFFFu) {
                pci_ide_bar4_probe = TRUE;
            } else {
                pci_ide_bar4_probe = FALSE;
                pci_ide_bar4 = (val & 0x0000FFF0u) | 0x01u;
            }
        } else if (reg == 0x3C) {
            pci_int_line[1] = (uint8)(val & 0xFFu);
        }
        return;
    }
    if (dev == 2 && fn == 0) {
        if (reg == 0x04) {
            pci_vga_cmd = (uint16)(val & 0xFFFFu);
        } else if (reg == 0x10) {
            if (val == 0xFFFFFFFFu) {
                pci_vga_bar0_probe = TRUE;
            } else {
                pci_vga_bar0_probe = FALSE;
                pci_vga_bar0 = (val & 0xFC000000u) | 0x08u;
                x86_vga_set_lfb_base (val & 0xFC000000u);
            }
        } else if (reg == 0x3C) {
            pci_int_line[2] = (uint8)(val & 0xFFu);
        }
        return;
    }
    if (dev == 3 && fn == 0 && x86_rtl8139_is_attached ()) {
        x86_rtl8139_pci_wr (reg, val);
        return;
    }
    if (dev == x86_mser_get_slot () && fn == 0 && x86_mser_is_enabled ()) {
        x86_mser_pci_wr (reg, val);
        return;
    }
    if (dev == x86_sym_get_slot () && fn == 0 && x86_sym_is_enabled ()) {
        x86_sym_pci_wr (reg, val);
        return;
    }
}

static uint32 x86_io_rd32_impl (uint16 port)
{
    if (port == 0xCF8u)
        return pci_cfg_addr;
    if (port >= 0xCFCu && port <= 0xCFFu)
        return pci_cfg_rd32 (pci_cfg_addr);
    {
        uint32 av = 0;
        if (x86_acpi_io_rd (port, 4u, &av))
            return av;
    }
    for (int i = 0; i < x86_periph_count; i++) {
        uint32 v = 0;
        if (x86_periphs[i]->io_rd && x86_periphs[i]->io_rd (port, 4, &v))
            return v;
    }
    if (port == 0x1F0u || port == 0x170u) {
        /* 32-bit IDE PIO (REP INSD) reads two 16-bit FIFO words from the same data port */
        int ch = (port == 0x1F0u) ? 0 : 1;
        if (!ide_ch_has_drive (ch))
            return 0xFFFFFFFFu;
        uint32 lo = (uint32)ide_data_rd16 (ch);
        uint32 hi = (uint32)ide_data_rd16 (ch);
        return lo | (hi << 16);
    }
    return (uint32)x86_io_rd16 (port) | ((uint32)x86_io_rd16 ((uint16)(port + 2)) << 16);
}

static void x86_io_wr32_impl (uint16 port, uint32 val)
{
    if (port == 0xCF8u) {
        pci_cfg_addr = val;
        return;
    }
    if (port >= 0xCFCu && port <= 0xCFFu) {
        pci_cfg_wr32 (pci_cfg_addr, val);
        return;
    }
    if (x86_acpi_io_wr (port, val, 4u))
        return;
    for (int i = 0; i < x86_periph_count; i++) {
        if (x86_periphs[i]->io_wr && x86_periphs[i]->io_wr (port, val, 4))
            return;
    }
    if (port == 0x1F0u || port == 0x170u) {
        /* 32-bit IDE PIO (REP OUTSD) writes two 16-bit FIFO words to the same data port */
        int ch = (port == 0x1F0u) ? 0 : 1;
        ide_data_wr16 (ch, (uint16)(val & 0xFFFFu));
        ide_data_wr16 (ch, (uint16)(val >> 16));
        return;
    }
    x86_io_wr16 (port, (uint16)(val & 0xFFFFu));
    x86_io_wr16 ((uint16)(port + 2), (uint16)(val >> 16));
}

uint32 x86_io_rd32 (uint16 port)
{
    x86_io_lock_acquire ();
    uint32 v = x86_io_rd32_impl (port);
    x86_io_lock_release ();
    return v;
}

static void x86_io_wr8_impl (uint16 port, uint8 val);

void x86_io_wr8 (uint16 port, uint8 val)
{
    x86_io_lock_acquire ();
    x86_io_wr8_impl (port, val);
    x86_io_lock_release ();
}

static void x86_io_wr8_impl (uint16 port, uint8 val)
{
    if (x86_acpi_io_wr (port, val, 1u))
        return;
    if (x86_io_periph_wr (port, val, 1u, x86_io_wr8_tab))
        return;
    if (port <= 0x0Fu) {
        dma1_wr (port, val);
        return;
    }
    if (port >= 0xC0u && port <= 0xDFu) {
        dma2_wr (port, val);
        return;
    }
    if (port == 0x81u) { dma1.page[2] = val; return; }
    if (port == 0x82u) { dma1.page[3] = val; return; }
    if (port == 0x83u) { dma1.page[1] = val; return; }
    if (port == 0x87u) { dma1.page[0] = val; return; }
    if (port == 0x89u) { dma2.page[2] = val; return; }
    if (port == 0x8Au) { dma2.page[3] = val; return; }
    if (port == 0x8Bu) { dma2.page[1] = val; return; }
    if (port == 0x8Fu) { dma2.page[0] = val; return; }
    if (port == 0x20 || port == 0x21) {
        pic_wr (0, port - 0x20, val);
        return;
    }
    if (port == 0xA0 || port == 0xA1) {
        pic_wr (1, port - 0xA0, val);
        return;
    }
    if (port >= 0x40 && port <= 0x43) {
        pit_wr (port, val);
        return;
    }
    if (port == 0x61) {
        if (!(kbd_port61 & 0x01u) && (val & 0x01u))
            pit.start_ns[2] = x86_monotonic_ns ();
        kbd_port61 = (uint8)((kbd_port61 & 0x10u) | (val & 0x0Fu));
        return;
    }
    if (port == 0x70) {
        cmos_idx = val;
        return;
    }
    if (port == 0x71) {
        uint8 reg = cmos_idx & 0x7Fu;
        uint8 prev_b = cmos_ram[0x0Bu];
        if (reg != 0x0Cu && reg != 0x0Du)
            cmos_ram[reg] = val;
        if (reg == 0x00u || reg == 0x02u || reg == 0x04u ||
            reg == 0x06u || reg == 0x07u || reg == 0x08u ||
            reg == 0x09u || reg == 0x32u) {
            cmos_commit_guest_time ();
        }
        if (reg == 0x0Bu) {
            if ((prev_b & 0x80u) && !(val & 0x80u))
                cmos_commit_guest_time ();
            if ((prev_b ^ val) & 0x06u)
                cmos_last_sec = 0; /* DM or 24/12 mode changed */
            if ((val & 0x40u) == 0u) {
                cmos_ram[0x0Cu] &= (uint8)~0x40u;
                if ((cmos_ram[0x0Cu] & 0x70u) == 0u) {
                    cmos_ram[0x0Cu] = 0u;
                    x86_pic_set_irq (8, FALSE);
                }
            }
        }
        return;
    }
    if (port == 0x92) {
        t_bool new_a20 = (val & 0x02u) != 0;
        if (new_a20 != x86_sys.a20_enabled) {
            x86_sys.a20_enabled = new_a20;
            x86_tlb_flush_all_cpus ();
        }
        if (val & 0x01u)
            x86_request_reset ();   /* [IBM-PS2] Fast CPU reset (System Control Port A bit 0) */
        return;
    }
    if (port >= 0xCFCu && port <= 0xCFFu) {
        uint32 shift = (uint32)(port & 3u) * 8u;
        uint32 cur = pci_cfg_rd32 (pci_cfg_addr);
        cur = (cur & ~(0xFFu << shift)) | ((uint32)val << shift);
        pci_cfg_wr32 (pci_cfg_addr, cur);
        return;
    }
    if ((port >= 0x1F0 && port <= 0x1F7) || (port >= 0x170 && port <= 0x177)) {
        int ch = (port >= 0x1F0) ? 0 : 1;
        uint16 off = (uint16)(port & 7u);
        X86_IDE *ide = &ide_ch[ch];
        if (off)
            sim_debug (IDE_DBG_REG, &ide_dev, "wr %03X = %02X\n", port, val);
        switch (off) {
        case 0: ide_data_wr16 (ch, val); break;
        case 1: ide->features = val; break;
        case 2: ide->sec_cnt = val; break;
        case 3: ide->sec_num = val; break;
        case 4: ide->cyl_lo = val; ide->sig_valid = FALSE; break;
        case 5: ide->cyl_hi = val; ide->sig_valid = FALSE; break;
        case 6: {
            int prev_dev = (ide->drive_head >> 4) & 1;
            ide->drive_head = val;
            if (ide->sig_valid && (((val >> 4) & 1) != prev_dev))
                ide_load_sig (ch);
            break;
        }
        case 7: ide_cmd (ch, val); break;
        }
        return;
    }
    if (port == 0x3F6 || port == 0x376) {
        int ch = (port == 0x3F6) ? 0 : 1;
        sim_debug (IDE_DBG_REG, &ide_dev, "wr %03X = %02X (devctl)\n", port, val);
        if ((val & 0x04u) && !(ide_ch[ch].ctrl & 0x04u))
            ide_reset_ch (ch);
        if (val & 0x02u) /* [ATA2] nIEN=1 deasserts INTRQ */
            x86_pic_set_irq (ide_irq_num (ch), FALSE);
        ide_ch[ch].ctrl = val;
        return;
    }
    if (port == 0x3F2 || port == 0x3F5 || port == 0x3F7) {
        fdc_wr (port, val);
        return;
    }
    if (port == 0x3D4) {
        vga_crtc_idx = val;
        return;
    }
    if (port == 0x3D5) {
        vga_crtc[vga_crtc_idx & 0x1Fu] = val;
        return;
    }
    {
        uint16 uoff = 0;
        int uidx = uart_match_port (port, &uoff);
        if (uidx >= 0) {
            uart_wr (uidx, uoff, val);
            return;
        }
    }
    /* b-dmitry1/BIOS debug port (ioports.inc DEBUG_UART = 0xBC) */
    if (port == 0xBC) {
        sim_putchar (val);
        return;
    }
    {
        uint16 bm_base = (uint16)(pci_ide_bar4 & 0xFFF0u);
        if (bm_base && port >= bm_base && port < (uint16)(bm_base + 16u)) {
            pci_ide_bm[port - bm_base] = val;
            return;
        }
    }
}

void x86_io_wr16 (uint16 port, uint16 val)
{
    x86_io_lock_acquire ();
    /* [P8] Fast IDE data-port write path before peripheral dispatch */
    if (port == 0x1F0) {
        ide_data_wr16 (0, val);
        x86_io_lock_release ();
        return;
    }
    if (port == 0x170) {
        ide_data_wr16 (1, val);
        x86_io_lock_release ();
        return;
    }
    if (x86_acpi_io_wr (port, val, 2u)) {
        x86_io_lock_release ();
        return;
    }
    if (x86_io_periph_wr (port, val, 2u, x86_io_wr16_tab)) {
        x86_io_lock_release ();
        return;
    }
    if (port >= 0xCFCu && port <= 0xCFEu) {
        uint32 shift = (uint32)(port & 3u) * 8u;
        uint32 cur = pci_cfg_rd32 (pci_cfg_addr);
        cur = (cur & ~(0xFFFFu << shift)) | ((uint32)val << shift);
        pci_cfg_wr32 (pci_cfg_addr, cur);
        x86_io_lock_release ();
        return;
    }
    x86_io_wr8_impl (port, (uint8)(val & 0xFFu));
    x86_io_wr8_impl ((uint16)(port + 1), (uint8)(val >> 8));
    x86_io_lock_release ();
}

void x86_io_wr32 (uint16 port, uint32 val)
{
    x86_io_lock_acquire ();
    x86_io_wr32_impl (port, val);
    x86_io_lock_release ();
}

/* =========================================================================
 * Bus callback table passed to external/shared PC peripherals
 * ========================================================================= */
static uint32 cb_io_rd (void *ctx, uint16 port, uint32 size)
{
    (void)ctx;
    return (size >= 2) ? x86_io_rd16 (port) : x86_io_rd8 (port);
}

static void cb_io_wr (void *ctx, uint16 port, uint32 val, uint32 size)
{
    (void)ctx;
    if (size >= 2)
        x86_io_wr16 (port, (uint16)val);
    else
        x86_io_wr8 (port, (uint8)val);
}

static uint32 cb_mem_rd (void *ctx, uint32 paddr, uint32 size)
{
    (void)ctx;
    return (size >= 2) ? x86_phys_rd16 (paddr) : x86_phys_rd8 (paddr);
}

static void cb_mem_wr (void *ctx, uint32 paddr, uint32 val, uint32 size)
{
    (void)ctx;
    if (size >= 2)
        x86_phys_wr16 (paddr, (uint16)val);
    else
        x86_phys_wr8 (paddr, (uint8)val);
}

static void cb_irq_set (void *ctx, uint32 irq, t_bool level)
{
    (void)ctx;
    x86_pic_set_irq (irq, level);
}

static t_bool cb_dma_rd (void *ctx, uint32 paddr, uint8 *buf, uint32 len)
{
    (void)ctx;
    for (uint32 i = 0; i < len; i++)
        buf[i] = x86_phys_rd8 (paddr + i);
    return TRUE;
}

static t_bool cb_dma_wr (void *ctx, uint32 paddr, const uint8 *buf, uint32 len)
{
    (void)ctx;
    for (uint32 i = 0; i < len; i++)
        x86_phys_wr8 (paddr + i, buf[i]);
    return TRUE;
}

const X86_BUS_CB x86_bus = {
    NULL,
    cb_io_rd,
    cb_io_wr,
    cb_mem_rd,
    cb_mem_wr,
    cb_irq_set,
    cb_dma_rd,
    cb_dma_wr
};

t_stat x86_chipset_init (void)
{
    if (x86_sys.mem == NULL) {
        x86_sys.ncpus = X86_MAX_CPUS;
        if (x86_sys.mem_size == 0)
            x86_sys.mem_size = X86_MEM_DEFAULT;
        x86_sys.mem = (uint8 *)calloc (1, x86_sys.mem_size);
        if (x86_sys.mem == NULL)
            return SCPE_MEM;
        x86_vga_kbd_register ();
        x86_ne2000_register ();
        x86_rtl8139_register ();
        x86_mser_register ();
        x86_sym_register ();
        x86_sb16_register ();
        x86_hostfs_register ();
        x86_optrom_register ();
    }
    return SCPE_OK;
}

t_stat x86_chipset_set_mem_size (uint32 new_size)
{
    if (new_size < (16u * 1024u * 1024u) || new_size > X86_MEM_MAX ||
        (new_size & 0xFFFFFu) != 0)
        return SCPE_ARG;
    if (x86_sys.mem != NULL && x86_sys.mem_size == new_size)
        return SCPE_OK;
    uint8 *fresh = (uint8 *)calloc (1, new_size);
    if (fresh == NULL)
        return SCPE_MEM;
    free (x86_sys.mem);
    x86_sys.mem = fresh;
    x86_sys.mem_size = new_size;
    cmos_reset ();
    return SCPE_OK;
}

static t_uint64 x86_next_poll_ns = 0;
static t_uint64 x86_next_pit_ns = 0;

t_uint64 x86_monotonic_ns (void)
{
    struct timespec ts;
    clock_gettime (CLOCK_MONOTONIC, &ts);
    return (t_uint64)ts.tv_sec * 1000000000ull + (t_uint64)ts.tv_nsec;
}

void x86_chipset_reset (void)
{
    /* Acquire I/O lock before APIC lock to match the live I/O thread and
     * device->x86_pic_set_irq() lock order (avoiding AB-BA deadlock during
     * guest-initiated warm resets while the I/O thread is active). */
    x86_io_lock_acquire ();
    pthread_mutex_lock (&x86_apic_lock);
    x86_next_poll_ns = 0;
    x86_next_pit_ns = 0;
    pci_piix3_pirqrc = 0x80808080u;
    pci_ide_bar4 = 0x0000C001u;
    pci_ide_bar4_probe = FALSE;
    pci_ide_cmd = 0x0005u;
    memset (pci_ide_bm, 0, sizeof (pci_ide_bm));
    memset (pci_int_line, 0, sizeof (pci_int_line));
    pic_reset ();
    pit_reset ();
    cmos_reset ();
    dma1_reset ();
    fd_reset (&fd_dev);
    ide_reset (&ide_dev);
    memset (lapic_icr_lo, 0, sizeof (lapic_icr_lo));
    memset (lapic_icr_hi, 0, sizeof (lapic_icr_hi));
    memset (lapic_tpr, 0, sizeof (lapic_tpr));
    memset (lapic_ldr, 0, sizeof (lapic_ldr));
    memset (lapic_esr, 0, sizeof (lapic_esr));
    memset (lapic_tmr_init, 0, sizeof (lapic_tmr_init));
    memset (lapic_tmr_div, 0, sizeof (lapic_tmr_div));
    memset (lapic_tmr_start_ns, 0, sizeof (lapic_tmr_start_ns));
    memset (lapic_tmr_next_ns, 0, sizeof (lapic_tmr_next_ns));
    memset (ioapic_redir, 0, sizeof (ioapic_redir));
    for (uint32 q = 0; q < 24u; q++)
        atomic_store_explicit (&ioapic_line_level[q], 0u, memory_order_release);
    for (uint32 c = 0; c < X86_MAX_CPUS; c++)
        atomic_store_explicit (&x86_lapic_irq_hint[c], 0u, memory_order_release);
    x86_io_port_tabs_clear ();
    ioapic_sel = 0;
    ioapic_id = 0x02000000u;
    memset ((void *)lapic_irr, 0, sizeof (lapic_irr));
    memset (lapic_isr, 0, sizeof (lapic_isr));
    memset (lapic_svr, 0, sizeof (lapic_svr));
    for (uint32 c = 0; c < X86_MAX_CPUS; c++) {
        lapic_dfr[c]       = 0xFFFFFFFFu;       /* Flat model on reset */
        lapic_svr[c]       = 0x000001FFu;
        lapic_lvt_timer[c] = 0x00010000u;       /* Masked on reset */
        lapic_lvt_lint0[c] = 0x00010000u;
        lapic_lvt_lint1[c] = 0x00010000u;
        lapic_lvt_err[c]   = 0x00010000u;
    }
    for (uint32 i = 0; i < 24u; i++) {
        ioapic_redir[i * 2u]      = (1u << 16); /* [82093AA] masked on reset */
        ioapic_redir[i * 2u + 1u] = 0u;
    }
    x86_mp_build_tables ();
    if (x86_sys.machine == X86_MACH_K8) {
        x86_acpi_reset ();
        x86_acpi_build_tables ();
    }
    kbd_port61 = 0;
    vga_crtc_idx = 0;
    vga_status = 0;
    uarts_reset ();
    for (int i = 0; i < x86_periph_count; i++) {
        if (x86_periphs[i]->reset)
            x86_periphs[i]->reset (&x86_bus);
    }
    pthread_mutex_unlock (&x86_apic_lock);
    x86_io_lock_release ();
}

static pthread_mutex_t x86_io_wait_mu = PTHREAD_MUTEX_INITIALIZER;

static void *x86_io_thread_fn (void *arg)
{
    (void)arg;
    t_uint64 now_ns = x86_monotonic_ns ();
    if (x86_next_poll_ns == 0ull)
        x86_next_poll_ns = now_ns;
    if (x86_next_pit_ns == 0ull)
        x86_next_pit_ns = now_ns;

    while (!atomic_load_explicit (&x86_io_stop_flag, memory_order_acquire)) {
        now_ns = x86_monotonic_ns ();

        if (now_ns >= x86_next_poll_ns) {
            x86_io_lock_acquire ();
            t_stat st = x86_vga_poll ();
            if (st != SCPE_OK) {
                x86_io_lock_release ();
                atomic_store_explicit (&x86_io_stop_reason, (int32)st, memory_order_release);
                x86_cpu_wake (0u);
                x86_cpu_wake (1u);
                break;
            }
            x86_ne2000_poll ();
            x86_rtl8139_poll ();
            x86_mser_poll ();
            x86_sb16_poll ();
            x86_io_lock_release ();
            /* [P2] Render VGA framebuffer & SDL2 draw completely outside x86_io_lock */
            x86_vga_refresh ();
            x86_next_poll_ns = x86_monotonic_ns () + 2000000ull; /* 2 ms poll cadence */
        }

        t_bool fire_rtc = FALSE;
        t_bool fire_pit = FALSE;
        x86_io_lock_acquire ();
        now_ns = x86_monotonic_ns ();
        if (cmos_ram[0x0Bu] & 0x40u) {
            t_uint64 rtc_p = cmos_rtc_period_ns ();
            if (rtc_p > 0ull) {
                if (x86_next_rtc_ns == 0ull)
                    x86_next_rtc_ns = now_ns + rtc_p;
                if (now_ns >= x86_next_rtc_ns) {
                    x86_next_rtc_ns += rtc_p;
                    if (x86_next_rtc_ns <= now_ns)
                        x86_next_rtc_ns = now_ns + rtc_p;
                    cmos_ram[0x0Cu] |= 0xC0u; /* IRQF | PF */
                    fire_rtc = TRUE;
                }
            }
        } else {
            x86_next_rtc_ns = 0ull;
        }

        uint32 reload = pit.reload[0] ? (uint32)pit.reload[0] : 65536u;
        t_uint64 period_ns = ((t_uint64)reload * 1000000000ull) / 1193182ull;
        if (period_ns < 1000000ull)
            period_ns = 1000000ull;
        if (now_ns >= x86_next_pit_ns) {
            x86_next_pit_ns += period_ns;
            if (x86_next_pit_ns <= now_ns)
                x86_next_pit_ns = now_ns + period_ns;
            atomic_store_explicit (&x86_pit_steps, 0u, memory_order_release);
            fire_pit = TRUE;
        }
        x86_io_lock_release ();

        /* Fire IRQs outside x86_io_lock to preserve strict lock order:
         * x86_mem_lock -> x86_apic_lock -> x86_io_lock */
        if (fire_rtc) {
            x86_pic_set_irq (8, FALSE);
            x86_pic_set_irq (8, TRUE);
        }
        if (fire_pit) {
            /* [8254] PIT Channel 0 outputs a rising-edge pulse on each expiration */
            x86_pic_set_irq (0, FALSE);
            x86_pic_set_irq (0, TRUE);
        }
        lapic_timer_tick (x86_monotonic_ns ());

        t_uint64 next_ns = x86_next_poll_ns;
        if (x86_next_pit_ns < next_ns)
            next_ns = x86_next_pit_ns;
        if (x86_next_rtc_ns != 0ull && x86_next_rtc_ns < next_ns)
            next_ns = x86_next_rtc_ns;

        now_ns = x86_monotonic_ns ();
        t_uint64 wait_ns = (next_ns > now_ns) ? (next_ns - now_ns) : 500000ull;
        if (wait_ns > 5000000ull)
            wait_ns = 5000000ull;

        pthread_mutex_lock (&x86_io_wait_mu);
        if (!atomic_load_explicit (&x86_io_stop_flag, memory_order_acquire)) {
            struct timespec ts;
            clock_gettime (CLOCK_REALTIME, &ts);
            t_uint64 abs_ns = (t_uint64)ts.tv_sec * 1000000000ull + (t_uint64)ts.tv_nsec + wait_ns;
            ts.tv_sec  = (time_t)(abs_ns / 1000000000ull);
            ts.tv_nsec = (long)(abs_ns % 1000000000ull);
            pthread_cond_timedwait (&x86_io_cond, &x86_io_wait_mu, &ts);
        }
        pthread_mutex_unlock (&x86_io_wait_mu);
    }
    return NULL;
}

t_stat x86_io_start (void)
{
    if (x86_io_running)
        return SCPE_OK;
    atomic_store_explicit (&x86_io_stop_flag, FALSE, memory_order_release);
    atomic_store_explicit (&x86_io_stop_reason, (int32)SCPE_OK, memory_order_release);
    if (pthread_create (&x86_io_thread, NULL, x86_io_thread_fn, NULL) != 0)
        return SCPE_IERR;
    x86_io_running = TRUE;
    return SCPE_OK;
}

void x86_io_stop_and_join (void)
{
    if (!x86_io_running)
        return;
    atomic_store_explicit (&x86_io_stop_flag, TRUE, memory_order_release);
    pthread_mutex_lock (&x86_io_wait_mu);
    pthread_cond_signal (&x86_io_cond);
    pthread_mutex_unlock (&x86_io_wait_mu);
    pthread_join (x86_io_thread, NULL);
    x86_io_running = FALSE;
}

t_stat x86_io_poll_stop_reason (void)
{
    return (t_stat)atomic_load_explicit (&x86_io_stop_reason, memory_order_acquire);
}

t_stat x86_chipset_tick (uint32 steps)
{
    t_stat stop_st = x86_io_poll_stop_reason ();
    if (stop_st != SCPE_OK)
        return stop_st;

    /*
     * Workaround (Windows 95 OSR 2.5 IOS/NDIS fast-CPU calibration & NT 4.0 HAL):
     * Pure wall-clock PIT IRQ 0 lets >2M tight-loop JIT instructions run between
     * ticks, overflowing Win95C IOS/NDIS (KB192841) and NT 4.0 HAL
     * HalpInitializeStallExecution. Cap max instructions between IRQ 0 ticks at
     * 200,000 and push x86_next_pit_ns forward so the monotonic I/O thread never
     * double-fires IRQ 0 back-to-back (preserving OpenBSD ATAPI timeouts).
     */
    if (steps == 0)
        steps = 1u;
    if (ide_irq_delay[0] | ide_irq_delay[1])
        ide_irq_advance (steps);
    uint32 reload = pit.reload[0] ? (uint32)pit.reload[0] : 65536u;
    uint32 cur = atomic_fetch_add_explicit (&x86_pit_steps, steps, memory_order_acq_rel) + steps;
    if (cur >= 200000u) {
        atomic_store_explicit (&x86_pit_steps, 0u, memory_order_release);
        x86_io_lock_acquire ();
        t_uint64 period_ns = ((t_uint64)reload * 1000000000ull) / 1193182ull;
        if (period_ns < 1000000ull)
            period_ns = 1000000ull;
        x86_next_pit_ns = x86_monotonic_ns () + period_ns;
        x86_io_lock_release ();
        x86_pic_set_irq (0, FALSE);
        x86_pic_set_irq (0, TRUE);
    }
    return SCPE_OK;
}
