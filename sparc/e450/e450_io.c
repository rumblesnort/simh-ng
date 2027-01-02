/* e450_io.c: Sun Enterprise 450 (SUNW,Ultra-4) physical bus, Psycho, EBus2,
              M48T59 NVRAM/RTC, SAB82532 dual serial, PCF8584 I2C envctrl stub,
              and PCI routing to shared HME / GLM / M64 / MSER devices.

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
     [E450OG]   Sun Enterprise 450 Server Owner's Guide (Part No. 805-0429-12)
     [E450SM]   Sun Enterprise 450 Server Service Manual (Part No. 805-0430-11)
     [PSYCHO]   Sun Psycho (108e:8000) UPA-to-PCI Bridge Programmer's Reference
     [PCF8584]  Philips PCF8584 I2C-Bus Controller Data Sheet
     [PCIO]     STP2003QFP PCI Input Output Controller (PCIO) User's Manual
     [M48T59]   STMicroelectronics M48T59 Timekeeper SRAM Data Sheet
     [SAB82532] Siemens SAB 82532 Dual ESCC User's Manual
     [SYM53C875] Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual
*/

#include "e450_defs.h"
#include "sparc_hostfs.h"
#include "sparc_jit.h"
#include "sim_tmxr.h"
#include "simh_blkio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ==================== ROM / PROM Backing Store ==================== */

static uint8 e450_prom[U5_PROM_SIZE];
static t_bool e450_prom_loaded = FALSE;

static void e450_prom_ensure_size(void)
{
    if (!e450_prom_loaded) {
        memset(e450_prom, 0, sizeof(e450_prom));
    }
}

void ultra5_prom_patch_u32(uint32 off, uint32 val)
{
    if (off + 4u > U5_PROM_SIZE)
        return;
    e450_prom[off + 0u] = (uint8)((val >> 24) & 0xFFu);
    e450_prom[off + 1u] = (uint8)((val >> 16) & 0xFFu);
    e450_prom[off + 2u] = (uint8)((val >>  8) & 0xFFu);
    e450_prom[off + 3u] = (uint8)(val & 0xFFu);
}

void ultra5_prom_patch_u64(uint32 off, t_uint64 val)
{
    if (off + 8u > U5_PROM_SIZE)
        return;
    ultra5_prom_patch_u32(off, (uint32)(val >> 32));
    ultra5_prom_patch_u32(off + 4u, (uint32)(val & 0xFFFFFFFFULL));
}

uint32 ultra5_prom_read_u32(uint32 off)
{
    if (off + 4u > U5_PROM_SIZE)
        return 0u;
    return ((uint32)e450_prom[off + 0u] << 24) |
           ((uint32)e450_prom[off + 1u] << 16) |
           ((uint32)e450_prom[off + 2u] <<  8) |
           ((uint32)e450_prom[off + 3u]);
}

void ultra5_prom_write_bytes(uint32 off, const void *src, uint32 len)
{
    if (!src || off >= U5_PROM_SIZE || len > U5_PROM_SIZE - off)
        return;
    memcpy(e450_prom + off, src, len);
}

void ultra5_prom_zero_scratch(void)
{
    if (U5_PROM_SCRATCH_OFF < U5_PROM_SIZE)
        memset(e450_prom + U5_PROM_SCRATCH_OFF, 0, U5_PROM_SIZE - U5_PROM_SCRATCH_OFF);
}

/* ==================== Shared Psycho Bridge State ==================== */

SPARC_PSYCHO_BUS e450_psycho;

/* ==================== M48T59 NVRAM / IDPROM / RTC ==================== */

#define M48T59_SIZE 8192u
static uint8 e450_nvram[M48T59_SIZE];
static t_bool e450_nvram_inited = FALSE;

static uint8 to_bcd(int v)
{
    if (v < 0) v = 0;
    if (v > 99) v = 99;
    return (uint8)(((v / 10) << 4) | (v % 10));
}

static int from_bcd(uint8 b)
{
    return (int)(((b >> 4) & 0x0Fu) * 10u + (b & 0x0Fu));
}

/* Portable C99 UTC epoch calculation (avoids non-standard timegm()). */
static time_t e450_rtc_utc_epoch(int year, int mon, int mday, int hour, int min, int sec)
{
    int y = year - (mon <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + mday - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    t_int64 days = (t_int64)era * 146097 + (t_int64)doe - 719468;
    return (time_t)(days * 86400 + (t_int64)hour * 3600 + (t_int64)min * 60 + (t_int64)sec);
}

static time_t e450_rtc_boot_epoch = 0;
static time_t e450_rtc_latched_time = 0;
static time_t e450_rtc_cached_now = (time_t)-1;
static struct tm e450_rtc_cached_tm;
static t_bool e450_rtc_read_locked = FALSE;
static t_bool e450_rtc_write_mode = FALSE;

static time_t e450_rtc_current_time(void)
{
    return e450_rtc_boot_epoch + (time_t)(sparc_cpu.tick / (t_uint64)sparc_cpu_clock_hz);
}

static void e450_nvram_init(void)
{
    uint8 csum = 0u;
    uint32 i;
    if (e450_nvram_inited)
        return;
    memset(e450_nvram, 0, sizeof(e450_nvram));
    e450_rtc_boot_epoch = time(NULL);
    if (e450_rtc_boot_epoch <= 0)
        e450_rtc_boot_epoch = (time_t)946684800;
    e450_rtc_latched_time = e450_rtc_boot_epoch;
    e450_rtc_cached_now = (time_t)-1;
    e450_rtc_read_locked = FALSE;
    e450_rtc_write_mode = FALSE;
    /* [M48T59] sun4u IDPROM at 0x1FD8..0x1FF7 */
    e450_nvram[0x1FD8] = 0x01u; /* format version 1 */
    e450_nvram[0x1FD9] = 0x80u; /* sun4u machine type */
    e450_nvram[0x1FDA] = 0x08u; /* MAC 08:00:20:AA:55:45 */
    e450_nvram[0x1FDB] = 0x00u;
    e450_nvram[0x1FDC] = 0x20u;
    e450_nvram[0x1FDD] = 0xAAu;
    e450_nvram[0x1FDE] = 0x55u;
    e450_nvram[0x1FDF] = SPARC_MACH_IDPROM_MAC5;
    /* HostID 80AA5545 */
    e450_nvram[0x1FE4] = 0xAAu;
    e450_nvram[0x1FE5] = 0x55u;
    e450_nvram[0x1FE6] = SPARC_MACH_IDPROM_MAC5;
    for (i = 0u; i < 15u; i++)
        csum ^= e450_nvram[0x1FD8u + i];
    e450_nvram[0x1FE7] = csum;
    e450_nvram_inited = TRUE;
}

void ultra5_get_nvram_mac(uint8 mac_out[6])
{
    uint32 i;
    e450_nvram_init();
    for (i = 0u; i < 6u; i++)
        mac_out[i] = e450_nvram[0x1FDAu + i];
}

uint32 ultra5_get_hostid(void)
{
    e450_nvram_init();
    return ((uint32)e450_nvram[0x1FD9] << 24) |
           ((uint32)e450_nvram[0x1FE4] << 16) |
           ((uint32)e450_nvram[0x1FE5] <<  8) |
           ((uint32)e450_nvram[0x1FE6]);
}

static uint8 e450_rtc_read_byte(uint32 off)
{
    e450_nvram_init();
    off &= (M48T59_SIZE - 1u);
    if (off >= 0x1FF9u) {
        /* [M48T59] Drive TOD from guest TICK so calibration loops match clock-frequency. */
        time_t now = e450_rtc_read_locked ? e450_rtc_latched_time : e450_rtc_current_time();
        struct tm *tm = &e450_rtc_cached_tm;
        if (now != e450_rtc_cached_now) {
#if defined(_WIN32)
            struct tm *tmp = gmtime(&now);
            if (tmp)
                e450_rtc_cached_tm = *tmp;
#else
            struct tm tmp;
            if (gmtime_r(&now, &tmp) != NULL)
                e450_rtc_cached_tm = tmp;
#endif
            e450_rtc_cached_now = now;
        }
        switch (off) {
        case 0x1FF9u: return to_bcd(tm->tm_sec);
        case 0x1FFAu: return to_bcd(tm->tm_min);
        case 0x1FFBu: return to_bcd(tm->tm_hour);
        case 0x1FFCu: return (uint8)(tm->tm_wday + 1);
        case 0x1FFDu: return to_bcd(tm->tm_mday);
        case 0x1FFEu: return to_bcd(tm->tm_mon + 1);
        /* Sun sun4u M48T59 YRBASE=1968 (matches Solaris todm48t59 / ultra5_io.c). */
        case 0x1FFFu: return to_bcd((tm->tm_year >= 68) ? (tm->tm_year - 68) : 0);
        default: break;
        }
    }
    return e450_nvram[off];
}

static void e450_rtc_write_byte(uint32 off, uint8 val)
{
    e450_nvram_init();
    off &= (M48T59_SIZE - 1u);
    if (off >= 0x1FD8u && off <= 0x1FE7u)
        return; /* protect IDPROM */
    e450_nvram[off] = val;
    if (off == 0x1FF8u) {
        if ((val & 0x40u) && !e450_rtc_read_locked) {
            e450_rtc_latched_time = e450_rtc_current_time();
            e450_rtc_read_locked = TRUE;
        } else if (!(val & 0x40u)) {
            e450_rtc_read_locked = FALSE;
        }
        /* [M48T59] Table 7: Control bit 7 (W) latches written TOD on 1->0. */
        if (val & 0x80u) {
            e450_rtc_write_mode = TRUE;
        } else if (e450_rtc_write_mode) {
            int sec  = from_bcd(e450_nvram[0x1FF9u] & 0x7Fu);
            int min  = from_bcd(e450_nvram[0x1FFAu] & 0x7Fu);
            int hour = from_bcd(e450_nvram[0x1FFBu] & 0x3Fu);
            int mday = from_bcd(e450_nvram[0x1FFDu] & 0x3Fu);
            int mon  = from_bcd(e450_nvram[0x1FFEu] & 0x1Fu);
            int yr   = from_bcd(e450_nvram[0x1FFFu]);
            e450_rtc_write_mode = FALSE;
            if (mon >= 1 && mon <= 12 && mday >= 1 && mday <= 31 &&
                hour >= 0 && hour <= 23 && min >= 0 && min <= 59 &&
                sec >= 0 && sec <= 59) {
                time_t new_ep = e450_rtc_utc_epoch(1968 + yr, mon, mday, hour, min, sec);
                e450_rtc_boot_epoch = new_ep - (time_t)(sparc_cpu.tick / (t_uint64)sparc_cpu_clock_hz);
                e450_rtc_latched_time = new_ep;
                e450_rtc_cached_now = (time_t)-1;
            }
        }
    }
}

/* ==================== PCF8584 I2C Environmental Controller Stub ==================== */
/* [PCF8584] / [E450SM] Minimal clean-room stub so Solaris prtdiag/envctrl probes cleanly. */

typedef struct {
    uint8 s0;
    uint8 s1;
    uint8 own;
    uint8 clk;
} E450_ENV_STATE;

static E450_ENV_STATE e450_env = { 0x00u, 0x81u, 0x00u, 0x00u };

static uint8 e450_env_read_byte(uint32 off)
{
    /* [PCF8584] S1 status: bit 7 PIN=1 (not pending), bit 0 BB=1 (bus free/ready). */
    switch (off & 1u) {
    case 0u: return e450_env.s0;
    case 1u: return (uint8)((e450_env.s1 & 0x7Eu) | 0x81u);
    default: return 0u;
    }
}

static void e450_env_write_byte(uint32 off, uint8 val)
{
    if ((off & 1u) == 0u) {
        if (e450_env.s1 & 0x20u)
            e450_env.clk = val;
        else if (e450_env.s1 & 0x10u)
            e450_env.own = val;
        else
            e450_env.s0 = val;
    } else {
        e450_env.s1 = (uint8)(val & 0xDFu);
    }
}

static t_stat env_reset(DEVICE *dptr)
{
    (void)dptr;
    e450_env.s0 = 0x00u;
    e450_env.s1 = 0x81u;
    e450_env.own = 0x00u;
    e450_env.clk = 0x00u;
    return SCPE_OK;
}

static const char *env_description(DEVICE *dptr)
{
    (void)dptr;
    return "Philips PCF8584 I2C Environmental Controller (envctrl, EBus 0x14,600000)";
}

UNIT env_unit = { UDATA(NULL, 0, 0) };
DEVICE env_dev = {
    "ENV", &env_unit, NULL, NULL,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &env_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &env_description
};

/* ==================== SAB82532 Dual Serial (ttya / ttyb) ==================== */

#define SE_RX_SIZE 1024u
typedef struct {
    uint8  rx_buf[SE_RX_SIZE];
    uint32 rx_head;
    uint32 rx_tail;
    uint8  imr0;
    uint8  imr1;
    uint8  isr0;
    uint8  isr1;
    uint8  regs[64];
    t_bool rx_status_phase;
} E450_SE_CH;

static E450_SE_CH e450_se[2] = {
    { {0}, 0u, 0u, 0xFFu, 0xFFu, 0u, 0u, {0}, FALSE },
    { {0}, 0u, 0u, 0xFFu, 0xFFu, 0u, 0u, {0}, FALSE }
};

static void e450_se_update_irq(void)
{
    uint32 c;
    t_bool assert_irq = FALSE;
    for (c = 0u; c < 2u; c++) {
        uint8 m0 = (uint8)(e450_se[c].isr0 & ~e450_se[c].imr0);
        uint8 m1 = (uint8)(e450_se[c].isr1 & ~e450_se[c].imr1);
        if (m0 || m1)
            assert_irq = TRUE;
    }
    ultra5_set_irq(E450_INO_SE, assert_irq);
}

static t_bool e450_se_push_rx(uint32 ch, uint8 c)
{
    E450_SE_CH *s = &e450_se[ch & 1u];
    uint32 next = (s->rx_head + 1u) % SE_RX_SIZE;
    if (next != s->rx_tail) {
        s->rx_buf[s->rx_head] = c;
        s->rx_head = next;
        s->isr0 |= 0x80u; /* [SAB82532] TCD (matches ultra5_io.c) */
        e450_se_update_irq();
        return TRUE;
    }
    return FALSE;
}

void ultra5_se_inject_rx(uint8 c)
{
    t_bool wake;
    if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
        sparc_io_lock();
        wake = e450_se_push_rx(0u, c);
        sparc_io_unlock();
    } else {
        wake = e450_se_push_rx(0u, c);
    }
    if (wake)
        sparc_vcpu_wake(&sparc_cpu);
}

void ultra5_kbd_event(uint8 sun_code, t_bool down)
{
    (void)sun_code;
    (void)down;
}

void ultra5_mse_event(int32 dx, int32 dy, uint8 buttons)
{
    (void)dx;
    (void)dy;
    (void)buttons;
}

static t_stat se_svc(UNIT *uptr)
{
    int32 c = sim_poll_kbd();
    if (c >= SCPE_KFLAG) {
        uint8 ch = (uint8)(c & 0xFF);
        ultra5_se_inject_rx(ch);
    }
    sim_activate_after_abs(uptr, 5000u);
    return SCPE_OK;
}

static uint8 e450_se_pop_rx(uint32 ch)
{
    E450_SE_CH *s = &e450_se[ch & 1u];
    uint8 v = 0u;
    if (s->rx_tail != s->rx_head) {
        v = s->rx_buf[s->rx_tail];
        s->rx_tail = (s->rx_tail + 1u) % SE_RX_SIZE;
    }
    if (s->rx_tail == s->rx_head) {
        s->isr0 &= ~0x81u;
        e450_se_update_irq();
    }
    return v;
}

static uint32 e450_se_rx_count(const E450_SE_CH *s)
{
    return (s->rx_head + SE_RX_SIZE - s->rx_tail) % SE_RX_SIZE;
}

static uint8 e450_se_read_byte(uint32 off)
{
    uint32 ch = (off >= 0x40u) ? 1u : 0u;
    uint32 reg = off & 0x3Fu;
    E450_SE_CH *s = &e450_se[ch];
    t_bool rfdf_pair = (s->regs[0x28u] & 0x10u) != 0u;
    uint32 cnt = e450_se_rx_count(s);

    if (reg < 0x20u) { /* [SAB82532] RFIFO (matches ultra5_io.c) */
        if (ch == 0u && rfdf_pair) {
            if (!s->rx_status_phase) {
                uint8 v = e450_se_pop_rx(ch);
                s->rx_status_phase = TRUE;
                return v;
            }
            s->rx_status_phase = FALSE;
            return 0x00u; /* clean status */
        }
        return (ch == 0u) ? e450_se_pop_rx(ch) : 0u;
    }
    switch (reg) {
    case 0x20u: /* STAR: XFW | CTS | RFNE */
        return (uint8)(0x42u | ((ch == 0u && (cnt > 0u || s->rx_status_phase)) ? 0x20u : 0x00u));
    case 0x21u: /* RSTA */
        return 0u;
    case 0x2Au: { /* RBCL */
        if (ch == 0u) {
            uint32 n = rfdf_pair ? (cnt * 2u + (s->rx_status_phase ? 1u : 0u)) : cnt;
            if (n >= 32u) n = 30u;
            return (uint8)(n & 0x1Fu);
        }
        return 0u;
    }
    case 0x2Bu: /* RBCH */
        return 0u;
    case 0x34u: /* VSTR: ESCC2 v3.2, CD=0 (Carrier Present) */
        return 0x02u;
    case 0x38u: { /* GIS: ISB0=0, ISB1=1, ISA0=2, ISA1=3 */
        uint8 gis = 0u;
        if (e450_se[1].isr0 & ~e450_se[1].imr0) gis |= 0x01u;
        if (e450_se[1].isr1 & ~e450_se[1].imr1) gis |= 0x02u;
        if (e450_se[0].isr0 & ~e450_se[0].imr0) gis |= 0x04u;
        if (e450_se[0].isr1 & ~e450_se[0].imr1) gis |= 0x08u;
        return gis;
    }
    case 0x3Au: { /* ISR0 (read clears) */
        uint8 v = s->isr0;
        s->isr0 = 0u;
        e450_se_update_irq();
        return v;
    }
    case 0x3Bu: { /* ISR1 (read clears) */
        uint8 v = s->isr1;
        s->isr1 = 0u;
        e450_se_update_irq();
        return v;
    }
    case 0x3Cu: /* PVR (shared, active-low DSR) */
        return (uint8)(e450_se[0].regs[0x3Cu] & ~0x0Cu);
    case 0x3Du: /* PIS */
        return 0u;
    default:
        return s->regs[reg];
    }
}

static void e450_se_write_byte(uint32 off, uint8 val)
{
    uint32 ch = (off >= 0x40u) ? 1u : 0u;
    uint32 reg = off & 0x3Fu;
    E450_SE_CH *s = &e450_se[ch];
    if (reg < 0x20u) { /* [SAB82532] XFIFO */
        if (ch == 0u) {
            sim_putchar((int32)val);
            fflush(stdout);
        }
        return;
    }
    s->regs[reg] = val;
    if (reg == 0x20u) { /* CMDR */
        if (val & 0x80u) { /* RMC */
            s->rx_status_phase = FALSE;
            if (ch == 0u && e450_se_rx_count(s) > 0u)
                s->isr0 |= 0x80u; /* TCD */
        }
        if (val & 0x40u) {
            if (ch == 0u) {
                s->rx_head = s->rx_tail = 0u;
                s->rx_status_phase = FALSE;
            }
            s->isr0 &= ~0x83u;
        }
        if (val & 0x08u) /* XTF */
            s->isr1 |= 0x21u; /* ALLS | XPR */
        if (val & 0x01u) /* XRES */
            s->isr1 |= 0x01u; /* XPR */
        e450_se_update_irq();
        return;
    }
    if (reg == 0x35u) { /* TIC: Transmit Immediate Character */
        if (ch == 0u) {
            sim_putchar((int32)val);
            fflush(stdout);
        }
        s->isr1 |= 0x20u; /* ALLS */
        e450_se_update_irq();
        return;
    }
    if (reg == 0x3Au) { s->imr0 = val; e450_se_update_irq(); return; }
    if (reg == 0x3Bu) {
        /* NetBSD sabtty_start() unmasks XPR (bit 0: 1->0) expecting an immediate XPR IRQ. */
        uint8 prev = s->imr1;
        s->imr1 = val;
        if ((prev & 0x01u) && !(val & 0x01u))
            s->isr1 |= 0x01u;
        e450_se_update_irq();
        return;
    }
    if (reg == 0x3Cu) { e450_se[0].regs[0x3Cu] = val; return; }
}

UNIT se_unit = { UDATA(&se_svc, 0, 0) };
static const char *se_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_SER_DESC;
}

DEVICE se_dev = {
    "SE", &se_unit, NULL, NULL,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &se_description
};

/* ==================== PCI Config Space Table ==================== */

enum {
    PCI_FN_EBUS = 0,
    PCI_FN_HME,
    PCI_FN_GLM0,
    PCI_FN_GLM1,
    PCI_FN_M64,
    PCI_FN_MSER,
    PCI_FN_COUNT
};

static SPARC_PSYCHO_PCI_FN e450_pci_fn[PCI_FN_COUNT];
static uint32 e450_ebus_bar0 = E450_EBUS_BAR0_BASE;
static uint32 e450_ebus_bar1 = E450_EBUS_BAR1_BASE;
static uint32 e450_hme_bar0  = E450_HME_BAR0_BASE;
static uint32 e450_m64_bar0  = U5_M64_BAR0_BASE;

static void cfg_set16(uint8 cfg[256], uint32 off, uint16 v)
{
    cfg[off] = (uint8)(v & 0xFFu);
    cfg[off + 1u] = (uint8)((v >> 8) & 0xFFu);
}

static void cfg_set32(uint8 cfg[256], uint32 off, uint32 v)
{
    cfg[off] = (uint8)(v & 0xFFu);
    cfg[off + 1u] = (uint8)((v >> 8) & 0xFFu);
    cfg[off + 2u] = (uint8)((v >> 16) & 0xFFu);
    cfg[off + 3u] = (uint8)((v >> 24) & 0xFFu);
}

static void e450_sync_glm_bars(void)
{
    uint32 bar0, bar1, bar2;
    uint8 cmd;

    bar0 = sparc_psycho_cfg_rd(e450_pci_fn[PCI_FN_GLM0].cfg, 0x10u, 4u);
    bar1 = sparc_psycho_cfg_rd(e450_pci_fn[PCI_FN_GLM0].cfg, 0x14u, 4u) & ~0xFu;
    bar2 = sparc_psycho_cfg_rd(e450_pci_fn[PCI_FN_GLM0].cfg, 0x18u, 4u) & ~0xFu;
    cmd  = e450_pci_fn[PCI_FN_GLM0].cfg[0x04u];
    ultra5_glm_set_bars(0u, bar0, bar1, bar2, cmd);

    bar0 = sparc_psycho_cfg_rd(e450_pci_fn[PCI_FN_GLM1].cfg, 0x10u, 4u);
    bar1 = sparc_psycho_cfg_rd(e450_pci_fn[PCI_FN_GLM1].cfg, 0x14u, 4u) & ~0xFu;
    bar2 = sparc_psycho_cfg_rd(e450_pci_fn[PCI_FN_GLM1].cfg, 0x18u, 4u) & ~0xFu;
    cmd  = e450_pci_fn[PCI_FN_GLM1].cfg[0x04u];
    ultra5_glm_set_bars(1u, bar0, bar1, bar2, cmd);
}

uint32 e450_glm_get_bar0(uint32 ch)
{
    uint32 b0 = 0u;
    ultra5_glm_get_bars(ch, &b0, NULL, NULL);
    return b0;
}

uint32 e450_glm_get_bar1(uint32 ch)
{
    uint32 b1 = 0u;
    ultra5_glm_get_bars(ch, NULL, &b1, NULL);
    return b1;
}

uint32 e450_glm_get_bar2(uint32 ch)
{
    uint32 b2 = 0u;
    ultra5_glm_get_bars(ch, NULL, NULL, &b2);
    return b2;
}

void ultra5_pci_reinit_cfg(void)
{
    uint32 i;
    for (i = 0u; i < PCI_FN_COUNT; i++)
        memset(&e450_pci_fn[i], 0, sizeof(e450_pci_fn[i]));

    /* 1:1.0 EBus2 (108e:1000) */
    cfg_set16(e450_pci_fn[PCI_FN_EBUS].cfg, 0x00u, U5_PCI_VID_SUN);
    cfg_set16(e450_pci_fn[PCI_FN_EBUS].cfg, 0x02u, U5_PCI_DID_EBUS2);
    cfg_set16(e450_pci_fn[PCI_FN_EBUS].cfg, 0x04u, 0x0007u);
    cfg_set32(e450_pci_fn[PCI_FN_EBUS].cfg, 0x08u, 0x06800001u);
    e450_pci_fn[PCI_FN_EBUS].cfg[0x0Eu] = 0x80u;
    cfg_set32(e450_pci_fn[PCI_FN_EBUS].cfg, 0x10u, e450_ebus_bar0);
    cfg_set32(e450_pci_fn[PCI_FN_EBUS].cfg, 0x14u, e450_ebus_bar1);
    e450_pci_fn[PCI_FN_EBUS].bar_mask[0] = 0xFF000000ULL;
    e450_pci_fn[PCI_FN_EBUS].bar_mask[1] = 0xFF000000ULL;

    /* 1:1.1 HME (108e:1001) */
    cfg_set16(e450_pci_fn[PCI_FN_HME].cfg, 0x00u, U5_PCI_VID_SUN);
    cfg_set16(e450_pci_fn[PCI_FN_HME].cfg, 0x02u, U5_PCI_DID_HME);
    cfg_set16(e450_pci_fn[PCI_FN_HME].cfg, 0x04u, 0x0006u);
    cfg_set32(e450_pci_fn[PCI_FN_HME].cfg, 0x08u, 0x02000001u);
    cfg_set32(e450_pci_fn[PCI_FN_HME].cfg, 0x10u, e450_hme_bar0);
    e450_pci_fn[PCI_FN_HME].bar_mask[0] = 0xFFFF8000ULL;
    e450_pci_fn[PCI_FN_HME].cfg[0x3Cu] = (uint8)E450_INO_HME;
    e450_pci_fn[PCI_FN_HME].cfg[0x3Du] = 0x01u;

    /* 1:2.0 Onboard SYM53C875 #0 (glm0: internal 4-bay) */
    cfg_set16(e450_pci_fn[PCI_FN_GLM0].cfg, 0x00u, U5_PCI_VID_SYMBIOS);
    cfg_set16(e450_pci_fn[PCI_FN_GLM0].cfg, 0x02u, U5_PCI_DID_53C875);
    cfg_set16(e450_pci_fn[PCI_FN_GLM0].cfg, 0x04u, 0x0007u);
    cfg_set32(e450_pci_fn[PCI_FN_GLM0].cfg, 0x08u, 0x01000004u);
    cfg_set32(e450_pci_fn[PCI_FN_GLM0].cfg, 0x10u, E450_GLM0_IO_BASE | 1u);
    cfg_set32(e450_pci_fn[PCI_FN_GLM0].cfg, 0x14u, E450_GLM0_MEM_BASE);
    cfg_set32(e450_pci_fn[PCI_FN_GLM0].cfg, 0x18u, E450_GLM0_RAM_BASE);
    e450_pci_fn[PCI_FN_GLM0].bar_mask[0] = 0xFFFFFF01ULL;
    e450_pci_fn[PCI_FN_GLM0].bar_mask[1] = 0xFFFFFF00ULL;
    e450_pci_fn[PCI_FN_GLM0].bar_mask[2] = 0xFFFFF000ULL;
    e450_pci_fn[PCI_FN_GLM0].cfg[0x3Cu] = (uint8)ultra5_glm_get_ino(0u);
    e450_pci_fn[PCI_FN_GLM0].cfg[0x3Du] = 0x01u;

    /* 1:3.0 Onboard SYM53C875 #1 (glm1: removable CD-ROM/tape/ext) */
    cfg_set16(e450_pci_fn[PCI_FN_GLM1].cfg, 0x00u, U5_PCI_VID_SYMBIOS);
    cfg_set16(e450_pci_fn[PCI_FN_GLM1].cfg, 0x02u, U5_PCI_DID_53C875);
    cfg_set16(e450_pci_fn[PCI_FN_GLM1].cfg, 0x04u, 0x0007u);
    cfg_set32(e450_pci_fn[PCI_FN_GLM1].cfg, 0x08u, 0x01000004u);
    cfg_set32(e450_pci_fn[PCI_FN_GLM1].cfg, 0x10u, E450_GLM1_IO_BASE | 1u);
    cfg_set32(e450_pci_fn[PCI_FN_GLM1].cfg, 0x14u, E450_GLM1_MEM_BASE);
    cfg_set32(e450_pci_fn[PCI_FN_GLM1].cfg, 0x18u, E450_GLM1_RAM_BASE);
    e450_pci_fn[PCI_FN_GLM1].bar_mask[0] = 0xFFFFFF01ULL;
    e450_pci_fn[PCI_FN_GLM1].bar_mask[1] = 0xFFFFFF00ULL;
    e450_pci_fn[PCI_FN_GLM1].bar_mask[2] = 0xFFFFF000ULL;
    e450_pci_fn[PCI_FN_GLM1].cfg[0x3Cu] = (uint8)ultra5_glm_get_ino(1u);
    e450_pci_fn[PCI_FN_GLM1].cfg[0x3Du] = 0x01u;

    /* 2:1.0 Optional PGX24 / SUNW,m64B (ATI Mach64 1002:4754) */
    cfg_set16(e450_pci_fn[PCI_FN_M64].cfg, 0x00u, U5_PCI_VID_ATI);
    cfg_set16(e450_pci_fn[PCI_FN_M64].cfg, 0x02u, U5_PCI_DID_M64);
    cfg_set16(e450_pci_fn[PCI_FN_M64].cfg, 0x04u, 0x0002u);
    cfg_set32(e450_pci_fn[PCI_FN_M64].cfg, 0x08u, 0x0300005Cu);
    cfg_set32(e450_pci_fn[PCI_FN_M64].cfg, 0x10u, e450_m64_bar0);
    e450_pci_fn[PCI_FN_M64].bar_mask[0] = 0xFF000000ULL;
    e450_pci_fn[PCI_FN_M64].cfg[0x3Cu] = (uint8)E450_INO_M64;
    e450_pci_fn[PCI_FN_M64].cfg[0x3Du] = 0x01u;

    /* Dynamic optional MSER (Oxford OX16PCI954 1415:9501) */
    if (ultra5_mser_is_enabled()) {
        uint32 b0 = 0u, b1 = 0u;
        ultra5_mser_get_bars(&b0, &b1);
        cfg_set16(e450_pci_fn[PCI_FN_MSER].cfg, 0x00u, U5_PCI_VID_OXFORD);
        cfg_set16(e450_pci_fn[PCI_FN_MSER].cfg, 0x02u, U5_PCI_DID_OX954);
        cfg_set16(e450_pci_fn[PCI_FN_MSER].cfg, 0x04u, 0x0001u);
        cfg_set32(e450_pci_fn[PCI_FN_MSER].cfg, 0x08u, 0x07000201u);
        cfg_set32(e450_pci_fn[PCI_FN_MSER].cfg, 0x10u, b0 | 1u);
        cfg_set32(e450_pci_fn[PCI_FN_MSER].cfg, 0x14u, b1 | 1u);
        e450_pci_fn[PCI_FN_MSER].bar_mask[0] = 0xFFFFFFE1ULL;
        e450_pci_fn[PCI_FN_MSER].bar_mask[1] = 0xFFFFFFE1ULL;
        e450_pci_fn[PCI_FN_MSER].cfg[0x3Cu] = (uint8)ultra5_mser_get_ino();
        e450_pci_fn[PCI_FN_MSER].cfg[0x3Du] = 0x01u;
    }

    e450_sync_glm_bars();
}

static SPARC_PSYCHO_PCI_FN *e450_cfg_lookup(uint32 bus, uint32 dev, uint32 fn)
{
    uint32 mb = 0u, md = 0u;
    if (bus == PSYCHO_BUS_PBMB && dev == E450_DEV_EBUS_HME && fn == 0u)
        return &e450_pci_fn[PCI_FN_EBUS];
    if (bus == PSYCHO_BUS_PBMB && dev == E450_DEV_EBUS_HME && fn == 1u)
        return &e450_pci_fn[PCI_FN_HME];
    if (bus == PSYCHO_BUS_PBMB && dev == E450_DEV_GLM0 && fn == 0u)
        return ultra5_glm_is_enabled() ? &e450_pci_fn[PCI_FN_GLM0] : NULL;
    if (bus == PSYCHO_BUS_PBMB && dev == E450_DEV_GLM1 && fn == 0u)
        return ultra5_glm_is_enabled() ? &e450_pci_fn[PCI_FN_GLM1] : NULL;
    if (bus == PSYCHO_BUS_PBMA && dev == 1u && fn == 0u)
        return (ultra5_m64_screen_console() || ultra5_m64_window_open()) ? &e450_pci_fn[PCI_FN_M64] : NULL;
    if (ultra5_mser_is_enabled()) {
        ultra5_mser_get_slot(&mb, &md);
        if (bus == mb && dev == md && fn == 0u)
            return &e450_pci_fn[PCI_FN_MSER];
    }
    return NULL;
}

static t_uint64 e450_pci_cfg_read(uint32 off, uint32 size)
{
    uint32 bus = (off >> 16) & 0xFFu;
    uint32 dev = (off >> 11) & 0x1Fu;
    uint32 fn  = (off >> 8) & 0x07u;
    uint32 reg = off & 0xFFu;
    SPARC_PSYCHO_PCI_FN *pfn;
    uint32 v = 0u, i;

    /* Root Psycho host bridge (0:0.0) — raw PCI byte order (BE-packed for SPARC) */
    if (bus == 0u && dev == 0u && fn == 0u) {
        static const uint8 host_cfg[16] = {
            0x8Eu, 0x10u, 0x00u, 0x80u, 0x06u, 0x00u, 0x00u, 0x00u,
            0x01u, 0x00u, 0x00u, 0x06u, 0x00u, 0x00u, 0x00u, 0x00u
        };
        if (reg < 16u) {
            for (i = 0u; i < size && reg + i < 16u; i++)
                v = (v << 8) | (uint32)host_cfg[reg + i];
            return (t_uint64)v;
        }
        return 0ULL;
    }

    pfn = e450_cfg_lookup(bus, dev, fn);
    if (!pfn) {
        return (size == 1u) ? 0xFFULL :
               (size == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
    }
    /* Return raw PCI bytes packed BE (matches ultra5_io.c / SPARC ASI 0x14 view) */
    for (i = 0u; i < size && (reg + i) < 256u; i++)
        v = (v << 8) | (uint32)pfn->cfg[reg + i];
    return (t_uint64)v;
}

static void e450_pci_cfg_write(uint32 off, uint32 size, t_uint64 val)
{
    uint32 bus = (off >> 16) & 0xFFu;
    uint32 dev = (off >> 11) & 0x1Fu;
    uint32 fn  = (off >> 8) & 0x07u;
    uint32 reg = off & 0xFFu;
    SPARC_PSYCHO_PCI_FN *pfn = e450_cfg_lookup(bus, dev, fn);
    t_bool bar_changed = FALSE;
    uint32 i;

    if (!pfn)
        return;

    if (reg >= 0x10u && reg < 0x28u && size == 4u) {
        /* Convert SPARC BE-packed raw PCI word into LE uint32 for BAR sizing */
        uint32 le_val = (((uint32)val & 0x000000FFu) << 24) |
                        (((uint32)val & 0x0000FF00u) <<  8) |
                        (((uint32)val & 0x00FF0000u) >>  8) |
                        (((uint32)val & 0xFF000000u) >> 24);
        sparc_psycho_cfg_wr_bar(pfn, reg, size, le_val, &bar_changed);
        if (bar_changed) {
            if (pfn == &e450_pci_fn[PCI_FN_EBUS]) {
                e450_ebus_bar0 = sparc_psycho_cfg_rd(pfn->cfg, 0x10u, 4u) & ~0xFu;
                e450_ebus_bar1 = sparc_psycho_cfg_rd(pfn->cfg, 0x14u, 4u) & ~0xFu;
            } else if (pfn == &e450_pci_fn[PCI_FN_HME]) {
                e450_hme_bar0 = sparc_psycho_cfg_rd(pfn->cfg, 0x10u, 4u) & ~0xFu;
            } else if (pfn == &e450_pci_fn[PCI_FN_M64]) {
                e450_m64_bar0 = sparc_psycho_cfg_rd(pfn->cfg, 0x10u, 4u) & ~0xFu;
            } else if (pfn == &e450_pci_fn[PCI_FN_GLM0] || pfn == &e450_pci_fn[PCI_FN_GLM1]) {
                e450_sync_glm_bars();
            } else if (pfn == &e450_pci_fn[PCI_FN_MSER]) {
                uint32 b0 = sparc_psycho_cfg_rd(pfn->cfg, 0x10u, 4u) & ~0x3u;
                uint32 b1 = sparc_psycho_cfg_rd(pfn->cfg, 0x14u, 4u) & ~0x3u;
                ultra5_mser_set_bars(b0, b1);
            }
        }
        return;
    }

    for (i = 0u; i < size && (reg + i) < 256u; i++) {
        uint32 r = reg + i;
        if (r < 0x04u || (r >= 0x08u && r < 0x10u))
            continue;
        pfn->cfg[r] = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
    }
    if (pfn == &e450_pci_fn[PCI_FN_GLM0] || pfn == &e450_pci_fn[PCI_FN_GLM1])
        e450_sync_glm_bars();
}

/* ==================== Board Physical Address Dispatch ==================== */

static t_bool e450_ebus_mem_read(uint32 off, uint32 size, t_uint64 *val)
{
    uint32 i;
    t_uint64 v = 0ULL;
    if (off >= 0x400000u && off < 0x400100u) {
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)e450_se_read_byte((off - 0x400000u) + i);
        *val = v;
        return TRUE;
    }
    if (off >= E450_EBUS_ENV_OFF && off < E450_EBUS_ENV_OFF + E450_EBUS_ENV_SIZE) {
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)e450_env_read_byte((off - E450_EBUS_ENV_OFF) + i);
        *val = v;
        return TRUE;
    }
    if (off < M48T59_SIZE) {
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)e450_rtc_read_byte(off + i);
        *val = v;
        return TRUE;
    }
    *val = 0ULL;
    return TRUE;
}

static t_bool e450_ebus_mem_write(uint32 off, uint32 size, t_uint64 val)
{
    uint32 i;
    if (off >= 0x400000u && off < 0x400100u) {
        for (i = 0u; i < size; i++) {
            uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
            e450_se_write_byte((off - 0x400000u) + i, b);
        }
        return TRUE;
    }
    if (off >= E450_EBUS_ENV_OFF && off < E450_EBUS_ENV_OFF + E450_EBUS_ENV_SIZE) {
        for (i = 0u; i < size; i++) {
            uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
            e450_env_write_byte((off - E450_EBUS_ENV_OFF) + i, b);
        }
        return TRUE;
    }
    if (off < M48T59_SIZE) {
        for (i = 0u; i < size; i++) {
            uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
            e450_rtc_write_byte(off + i, b);
        }
        return TRUE;
    }
    return TRUE;
}

static t_bool e450_mmio_read(t_uint64 pa, uint32 size, t_uint64 *val)
{
    uint32 i;
    t_uint64 v = 0ULL;

    /* Clean-room PROM / OFWT / Scratch SRAM */
    if (pa >= U5_PHYS_PROM && pa <= U5_PHYS_PROM_END) {
        uint32 off = (uint32)(pa - U5_PHYS_PROM);
        if (off + size > U5_PROM_SIZE)
            return FALSE;
        e450_prom_ensure_size();
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)e450_prom[off + i];
        *val = v;
        return TRUE;
    }

    /* Tier 1 HostFS MMIO Doorbell (0x1FFF1500000) */
    if (pa >= SPARC_HOSTFS_PA && pa < SPARC_HOSTFS_PA + SPARC_HOSTFS_SIZE) {
        *val = sparc_hostfs_read((uint32)(pa - SPARC_HOSTFS_PA), size);
        return TRUE;
    }

    /* Fixed OBP polled UART / RTC aliases (0x1FFF1400000) */
    if (pa >= 0x1FFF1400000ULL && pa < 0x1FFF1400100ULL) {
        return e450_ebus_mem_read(0x400000u + (uint32)(pa - 0x1FFF1400000ULL), size, val);
    }

    /* Psycho 0 PBM control / IOMMU / IMR / ICR */
    if (pa >= PSYCHO_PHYS_PBM_BASE && pa <= PSYCHO_PHYS_PBM_END) {
        *val = sparc_psycho_pbm_read(&e450_psycho.ctrl[0],
                                     (uint32)(pa - PSYCHO_PHYS_PBM_BASE), size);
        return TRUE;
    }

    /* PCI Configuration Space */
    if (pa >= PSYCHO_PHYS_PCI_CFG && pa <= PSYCHO_PHYS_PCI_CFG_END) {
        *val = e450_pci_cfg_read((uint32)(pa - PSYCHO_PHYS_PCI_CFG), size);
        return TRUE;
    }

    /* PCI I/O Space (PBM A + PBM B) */
    if (pa >= PSYCHO_PHYS_PBMA_IO && pa <= PSYCHO_PHYS_PBMB_IO_END) {
        uint32 port = (uint32)(pa - PSYCHO_PHYS_PBMA_IO);
        if (ultra5_glm_io_read(port, size, val))
            return TRUE;
        if (ultra5_mser_io_read(port, size, val))
            return TRUE;
        *val = 0xFFFFFFFFULL;
        return TRUE;
    }

    /* PCI Memory Space (PBM A + PBM B) */
    if (pa >= PSYCHO_PHYS_PBMA_MEM && pa <= PSYCHO_PHYS_PBMB_MEM_END) {
        uint32 maddr = (uint32)(pa & 0xFFFFFFFFULL);
        if (ultra5_glm_mem_read(maddr, size, val))
            return TRUE;
        if (maddr >= e450_ebus_bar1 && maddr < e450_ebus_bar1 + 0x01000000u)
            return e450_ebus_mem_read(maddr - e450_ebus_bar1, size, val);
        if (maddr >= e450_hme_bar0 && maddr < e450_hme_bar0 + 0x8000u) {
            *val = ultra5_hme_read(maddr - e450_hme_bar0, size);
            return TRUE;
        }
        if (maddr >= e450_m64_bar0 && maddr < e450_m64_bar0 + U5_M64_BAR0_SIZE) {
            *val = ultra5_m64_read(maddr - e450_m64_bar0, size);
            return TRUE;
        }
        *val = 0ULL;
        return TRUE;
    }

    *val = 0ULL;
    return TRUE;
}

t_bool sparc_phys_read(t_uint64 pa, uint32 size, t_uint64 *val)
{
    uint32 i;
    t_uint64 v = 0ULL;
    t_bool rc;

    if (!val)
        return FALSE;

    /* Guest RAM stays lock-free in both 1-CPU and SMP modes; use atomic aligned loads. */
    if (sparc_mem && pa < sparc_mem_size) {
        if (size > sparc_mem_size - pa)
            return FALSE;
        if ((pa & (size - 1u)) == 0u) {
            switch (size) {
            case 1u:
                *val = __atomic_load_n((const uint8 *)(sparc_mem + pa), __ATOMIC_ACQUIRE);
                return TRUE;
            case 2u: {
                uint16 t = __atomic_load_n((const uint16 *)(sparc_mem + pa), __ATOMIC_ACQUIRE);
                *val = SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap16(t) : t;
                return TRUE;
            }
            case 4u: {
                uint32 t = __atomic_load_n((const uint32 *)(sparc_mem + pa), __ATOMIC_ACQUIRE);
                *val = SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap32(t) : t;
                return TRUE;
            }
            case 8u: {
                t_uint64 t = __atomic_load_n((const t_uint64 *)(sparc_mem + pa), __ATOMIC_ACQUIRE);
                *val = SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap64(t) : t;
                return TRUE;
            }
            default:
                break;
            }
        }
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)sparc_mem[pa + i];
        *val = v;
        return TRUE;
    }

    if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
        sparc_io_lock();
        rc = e450_mmio_read(pa, size, val);
        sparc_io_unlock();
        return rc;
    }
    return e450_mmio_read(pa, size, val);
}

static t_bool e450_mmio_write(t_uint64 pa, uint32 size, t_uint64 val)
{
    uint32 i;

    /* PROM scratch SRAM (top 64 KB writable to OFW ASM) */
    if (pa >= U5_PHYS_PROM + U5_PROM_SCRATCH_OFF && pa <= U5_PHYS_PROM_END) {
        uint32 off = (uint32)(pa - U5_PHYS_PROM);
        if (off + size > U5_PROM_SIZE)
            return FALSE;
        for (i = 0u; i < size; i++)
            e450_prom[off + i] = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
        return TRUE;
    }

    /* Tier 1 HostFS MMIO Doorbell */
    if (pa >= SPARC_HOSTFS_PA && pa < SPARC_HOSTFS_PA + SPARC_HOSTFS_SIZE) {
        sparc_hostfs_write((uint32)(pa - SPARC_HOSTFS_PA), size, val);
        return TRUE;
    }

    /* Fixed OBP polled UART alias */
    if (pa >= 0x1FFF1400000ULL && pa < 0x1FFF1400100ULL) {
        return e450_ebus_mem_write(0x400000u + (uint32)(pa - 0x1FFF1400000ULL), size, val);
    }

    /* Psycho 0 PBM control / IOMMU / IMR / ICR */
    if (pa >= PSYCHO_PHYS_PBM_BASE && pa <= PSYCHO_PHYS_PBM_END) {
        sparc_psycho_pbm_write(&e450_psycho.ctrl[0],
                               (uint32)(pa - PSYCHO_PHYS_PBM_BASE), size, val);
        return TRUE;
    }

    /* PCI Configuration Space */
    if (pa >= PSYCHO_PHYS_PCI_CFG && pa <= PSYCHO_PHYS_PCI_CFG_END) {
        e450_pci_cfg_write((uint32)(pa - PSYCHO_PHYS_PCI_CFG), size, val);
        return TRUE;
    }

    /* PCI I/O Space (PBM A + PBM B) */
    if (pa >= PSYCHO_PHYS_PBMA_IO && pa <= PSYCHO_PHYS_PBMB_IO_END) {
        uint32 port = (uint32)(pa - PSYCHO_PHYS_PBMA_IO);
        if (ultra5_glm_io_write(port, size, val))
            return TRUE;
        if (ultra5_mser_io_write(port, size, val))
            return TRUE;
        return TRUE;
    }

    /* PCI Memory Space (PBM A + PBM B) */
    if (pa >= PSYCHO_PHYS_PBMA_MEM && pa <= PSYCHO_PHYS_PBMB_MEM_END) {
        uint32 maddr = (uint32)(pa & 0xFFFFFFFFULL);
        if (ultra5_glm_mem_write(maddr, size, val))
            return TRUE;
        if (maddr >= e450_ebus_bar1 && maddr < e450_ebus_bar1 + 0x01000000u)
            return e450_ebus_mem_write(maddr - e450_ebus_bar1, size, val);
        if (maddr >= e450_hme_bar0 && maddr < e450_hme_bar0 + 0x8000u) {
            ultra5_hme_write(maddr - e450_hme_bar0, size, val);
            return TRUE;
        }
        if (maddr >= e450_m64_bar0 && maddr < e450_m64_bar0 + U5_M64_BAR0_SIZE) {
            ultra5_m64_write(maddr - e450_m64_bar0, size, val);
            return TRUE;
        }
        return TRUE;
    }

    return TRUE;
}

t_bool sparc_phys_write(t_uint64 pa, uint32 size, t_uint64 val)
{
    uint32 i;
    t_bool rc;

    /* Guest RAM stays lock-free in both 1-CPU and SMP modes; use atomic aligned stores. */
    if (sparc_mem && pa < sparc_mem_size) {
        if (size > sparc_mem_size - pa)
            return FALSE;
        if ((pa & (size - 1u)) == 0u) {
            switch (size) {
            case 1u:
                __atomic_store_n((uint8 *)(sparc_mem + pa), (uint8)val, __ATOMIC_RELEASE);
                sparc_jit_invalidate_phys(pa, size);
                return TRUE;
            case 2u:
                __atomic_store_n((uint16 *)(sparc_mem + pa),
                                 SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap16((uint16)val) : (uint16)val,
                                 __ATOMIC_RELEASE);
                sparc_jit_invalidate_phys(pa, size);
                return TRUE;
            case 4u:
                __atomic_store_n((uint32 *)(sparc_mem + pa),
                                 SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap32((uint32)val) : (uint32)val,
                                 __ATOMIC_RELEASE);
                sparc_jit_invalidate_phys(pa, size);
                return TRUE;
            case 8u:
                __atomic_store_n((t_uint64 *)(sparc_mem + pa),
                                 SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap64(val) : val,
                                 __ATOMIC_RELEASE);
                sparc_jit_invalidate_phys(pa, size);
                return TRUE;
            default:
                break;
            }
        }
        for (i = 0u; i < size; i++)
            sparc_mem[pa + i] = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
        sparc_jit_invalidate_phys(pa, size);
        return TRUE;
    }

    if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
        sparc_io_lock();
        rc = e450_mmio_write(pa, size, val);
        sparc_io_unlock();
        return rc;
    }
    return e450_mmio_write(pa, size, val);
}

const uint8 *sparc_phys_host_ptr(t_uint64 pa_page)
{
    if (sparc_mem && pa_page < sparc_mem_size && SPARC_PAGE_SIZE <= sparc_mem_size - pa_page)
        return sparc_mem + pa_page;
    if (pa_page >= U5_PHYS_PROM && pa_page <= U5_PHYS_PROM_END) {
        uint32 off = (uint32)(pa_page - U5_PHYS_PROM);
        if (off <= U5_PROM_SIZE && SPARC_PAGE_SIZE <= U5_PROM_SIZE - off) {
            e450_prom_ensure_size();
            return e450_prom + off;
        }
    }
    return NULL;
}

/* ==================== Shared Board Hook Contract ==================== */

void ultra5_set_irq(uint32 ino, t_bool level)
{
    sparc_psycho_set_irq(&e450_psycho.ctrl[0], ino, level);
}

uint32 ultra5_pci_route_ino(uint32 bus, uint32 dev, uint32 pin)
{
    if (bus == PSYCHO_BUS_PBMB && dev == E450_DEV_GLM0)
        return E450_INO_GLM0;
    if (bus == PSYCHO_BUS_PBMB && dev == E450_DEV_GLM1)
        return E450_INO_GLM1;
    return sparc_psycho_route_ino(bus, dev, pin);
}

t_bool ultra5_iommu_translate(t_uint64 dma_addr, t_uint64 *pa)
{
    return sparc_psycho_iommu_translate(&e450_psycho.ctrl[0], dma_addr, pa);
}

t_bool ultra5_dma_copy_to_guest(uint32 dma_addr, const uint8 *src, uint32 len)
{
    return sparc_psycho_dma_copy_to_guest(&e450_psycho.ctrl[0], dma_addr, src, len);
}

t_bool ultra5_dma_copy_from_guest(uint32 dma_addr, uint8 *dst, uint32 len)
{
    return sparc_psycho_dma_copy_from_guest(&e450_psycho.ctrl[0], dma_addr, dst, len);
}

void sparc_check_irqs(SPARC_CPU *cpu)
{
    if (!cpu)
        return;
    if (!(cpu->pstate & PSTATE_IE))
        return;
    (void)sparc_psycho_deliver_pending(&e450_psycho.ctrl[0], cpu);
}

t_bool sparc_has_pending_ext_irq(void)
{
    return sparc_psycho_has_pending_irq(&e450_psycho.ctrl[0]);
}

void sparc_board_poll(void)
{
}

void ultra5_io_quiesce(void)
{
    ultra5_glm_quiesce();
}

t_bool ultra5_io_has_active_cmd(void)
{
    return (simh_blkio_pending_count() != 0u) ? TRUE : FALSE;
}

void ultra5_io_poll_done(void)
{
}

t_bool ultra5_periph_sleep_enabled(void)
{
    return TRUE;
}

t_bool ultra5_sleep_trace_enabled(void)
{
    return FALSE;
}

t_bool ultra5_cs4231_is_active(void)
{
    return FALSE;
}

void ultra5_cs4231_tick(void)
{
}

/* Enterprise 450 is 100% pure UltraSCSI: zero IDE drives */
t_bool ultra5_ide_read_sectors(int unit, t_uint64 lba, uint32 count, uint8 *buf)
{
    (void)unit; (void)lba; (void)count; (void)buf;
    return FALSE;
}

t_bool ultra5_ide_write_sectors(int unit, t_uint64 lba, uint32 count, const uint8 *buf)
{
    (void)unit; (void)lba; (void)count; (void)buf;
    return FALSE;
}

t_bool ultra5_ide_is_attached(int unit)
{
    (void)unit;
    return FALSE;
}

t_bool ultra5_ide_is_cdrom(int unit)
{
    (void)unit;
    return FALSE;
}

uint32 ultra5_ide_sector_count(int unit)
{
    (void)unit;
    return 0u;
}

/* ==================== ROM / Psycho / EBus2 / RTC Devices ==================== */

static t_stat rom_attach(UNIT *uptr, CONST char *cptr)
{
    FILE *fp;
    size_t n;
    t_stat r = attach_unit(uptr, cptr);
    if (r != SCPE_OK)
        return r;
    fp = uptr->fileref;
    if (!fp)
        return SCPE_IOERR;
    fseek(fp, 0, SEEK_SET);
    memset(e450_prom, 0, sizeof(e450_prom));
    n = fread(e450_prom, 1, U5_PROM_SIZE, fp);
    if (n == 0u)
        return SCPE_IOERR;
    e450_prom_loaded = TRUE;
    ultra5_pci_reinit_cfg();
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    e450_prom_ensure_size();
    ultra5_prom_patch_u32(0x2020u, 1u); /* cif_asm_enable = 1 */
    ultra5_pci_reinit_cfg();
    ultra5_prom_init_tree();
    return SCPE_OK;
}

UNIT rom_unit = { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_RO, U5_PROM_SIZE) };
static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "Clean-room SPARC v9 Open Firmware PROM (512 KB, PA 0x1FFF0000000)";
}

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, NULL,
    1, 16, 20, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, &rom_attach, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

static t_stat psycho_reset(DEVICE *dptr)
{
    (void)dptr;
    if (!e450_psycho.ctrl[0].present)
        sparc_psycho_init(&e450_psycho);
    else
        sparc_psycho_reset(&e450_psycho);
    ultra5_pci_reinit_cfg();
    sim_activate_after_abs(&se_unit, 5000u);
    return SCPE_OK;
}

static const char *psycho_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_BUS_DESC;
}

UNIT psycho_unit = { UDATA(NULL, 0, 0) };
DEVICE psycho_dev = {
    "PSYCHO", &psycho_unit, NULL, NULL,
    1, 16, 20, 1, 16, 64,
    NULL, NULL, &psycho_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &psycho_description
};

static const char *ebus_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_EBUS_DESC;
}

UNIT ebus_unit = { UDATA(NULL, 0, 0) };
DEVICE ebus_dev = {
    "EBUS", &ebus_unit, NULL, NULL,
    1, 16, 24, 1, 16, 8,
    NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &ebus_description
};

static const char *rtc_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_RTC_DESC;
}

UNIT rtc_unit = { UDATA(NULL, 0, M48T59_SIZE) };
DEVICE rtc_dev = {
    "RTC", &rtc_unit, NULL, NULL,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rtc_description
};
