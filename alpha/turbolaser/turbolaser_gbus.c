/* turbolaser_gbus.c: KN8AE GBUS Console UARTs, MC146818 TOY/RTC, SCM/OCP & SRM CCB

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [TL-TM]        AlphaServer 8200/8400 System Technical Manual (EK-T8030-TM)
   - [KN8AE-TM]     KN8AE CPU Module Technical Reference (EK-KN8AE-TM)
   - [NETBSD-ALPHA] NetBSD/alpha gbusreg.h & mcclock_tlsb.c (register cross-ref)

   Primary KN8AE GBUS physical map (base 0xFF_9000_0000):
     +0x00000000 : Flash ROM window (1 MB mirror of clean-room PALcode/SRM)
     +0x01000000 : ttya console UART (16550A-compatible, 64-byte stride reg << 6)
     +0x01002000 : ttyb secondary UART (16550A-compatible, 64-byte stride reg << 6)
     +0x02000000 : MC146818 TOY/RTC clock (64-byte stride reg << 6, 1024 Hz IPL 22)
     +0x03000000 : GBUS_WHAMI (CPU logical ID)
     +0x03000040 : GBUS_MISC (status/control)
     +0x04000000 : Clean-room SCM / OCP chassis telemetry (Model, PSUs, Fans, Temp, LCD)
*/

#include "turbolaser_defs.h"
#include "alpha_isa.h"
#include "alpha_sleep.h"
#include "alpha_smp.h"
#include <string.h>
#include <time.h>

extern t_uint64 R[32];
extern uint32 int_req[IPL_HLVL];
extern uint32 alpha_irq_dirty;
extern t_uint64 ev5_paltemp[];
extern t_uint64 trans_c (t_uint64 va);

#define GBUS_DBG_UART   0x0001u
#define GBUS_DBG_RTC    0x0002u
#define GBUS_DBG_SCM    0x0004u

static DEBTAB gbus_deb[] = {
    { "UART", GBUS_DBG_UART, "GBUS ttya/ttyb serial UART accesses" },
    { "RTC",  GBUS_DBG_RTC,  "GBUS MC146818 TOY/RTC accesses" },
    { "SCM",  GBUS_DBG_SCM,  "GBUS SCM/OCP chassis telemetry accesses" },
    { NULL, 0 }
    };

/* ======================================================================
   1. GBUS Console Serial UARTs (ttya & ttyb, 64-byte register stride)
   ====================================================================== */

static t_bool gbus_uart_irq_state[2] = { FALSE, FALSE };
static uint32 gbus_misc_reg = 0u;

static void gbus_uart_set_irq (uint32 irq, t_bool active)
{
uint32 ch = (irq == 3u) ? 1u : 0u;
t_bool any;
gbus_uart_irq_state[ch] = active;
any = gbus_uart_irq_state[0] || gbus_uart_irq_state[1];
if (any)
    gbus_misc_reg |= 0x01u;
else
    gbus_misc_reg &= ~0x01u;
turbolaser_tlsb_set_irq (TLSB_IRQ_GBUS_UART, any);
}

static t_stat gbus_tx_svc (UNIT *uptr);
static t_stat gbus_tti_svc (UNIT *uptr);

static UNIT tti_units[3] = {
    { UDATA (&gbus_tti_svc, UNIT_IDLE, 0), 5000 },
    { UDATA (&gbus_tx_svc, 0, 0), 2000 },
    { UDATA (&gbus_tx_svc, 0, 0), 2000 }
    };

static ALPHA_UART_CTX gbus_uart = {
    { { { 0 } }, { { 0 } } },
    &tti_units[1],
    gbus_uart_set_irq,
    NULL
    };

uint8 turbolaser_gbus_com_rd (uint32 ch, uint32 reg)
{
uint8 v = alpha_uart_rd (&gbus_uart, ch & 1u, reg & 7u);
sim_debug (GBUS_DBG_UART, &gbus_dev, "GBUS tty%c(COM) RD reg=%u -> 0x%02X\n",
           (ch & 1u) ? 'b' : 'a', reg & 7u, v);
return v;
}

void turbolaser_gbus_com_wr (uint32 ch, uint32 reg, uint8 val)
{
sim_debug (GBUS_DBG_UART, &gbus_dev, "GBUS tty%c(COM) WR reg=%u <- 0x%02X\n",
           (ch & 1u) ? 'b' : 'a', reg & 7u, val);
alpha_uart_wr (&gbus_uart, ch & 1u, reg & 7u, val);
}

static t_stat gbus_tx_svc (UNIT *uptr)
{
return alpha_uart_tx_svc (&gbus_uart, (uint32) (uptr - &tti_units[1]));
}

static t_stat gbus_tti_svc (UNIT *uptr)
{
static uint32 tti_last_active_ms = 0u;
static t_bool tti_sleeping = FALSE;
t_bool got_rx = FALSE;
int burst = 0;
t_stat stop_st = SCPE_OK;

while (burst++ < 16) {
    int32 c = sim_poll_kbd ();
    if (c < SCPE_KFLAG) {
        if (c != SCPE_OK)
            stop_st = c;
        break;
        }
    got_rx = TRUE;
    alpha_uart_rx_push (&gbus_uart, 0u, (uint8) (c & 0x7Fu));
    }

if (alpha_periph_sleep_enabled ()) {
    uint32 now = sim_os_msec ();
    t_bool active;
    if (got_rx || tti_last_active_ms == 0u)
        tti_last_active_ms = now;
    active = ((uint32) (now - tti_last_active_ms) < ALPHA_SLEEP_SER_ACTIVE_MS);
    if (active) {
        if (tti_sleeping) {
            tti_sleeping = FALSE;
            ALPHA_SLEEP_TRACE ("TTI idle -> active (%uus)", ALPHA_SLEEP_SER_ACTIVE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_ACTIVE_US);
        }
    else {
        if (!tti_sleeping) {
            tti_sleeping = TRUE;
            ALPHA_SLEEP_TRACE ("TTI active -> idle (%uus)", ALPHA_SLEEP_SER_IDLE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_IDLE_US);
        }
    }
else if (sim_clock_coschedule_tmr (uptr, TMR_CLK, 20) != SCPE_OK) {
    sim_activate (uptr, 5000);
    }
return stop_st;
}

static t_stat tti_reset (DEVICE *dptr)
{
(void) dptr;
gbus_uart_irq_state[0] = FALSE;
gbus_uart_irq_state[1] = FALSE;
gbus_misc_reg &= ~0x01u;
alpha_uart_reset (&gbus_uart);
if (alpha_periph_sleep_enabled ())
    sim_activate_after (dptr->units, ALPHA_SLEEP_SER_ACTIVE_US);
else if (sim_clock_coschedule_tmr (dptr->units, TMR_CLK, 20) != SCPE_OK)
    sim_activate (dptr->units, 5000);
return SCPE_OK;
}

DEVICE tti_dev = {
    "TTI", tti_units, NULL, NULL, 3, 16, 8, 1, 16, 8,
    NULL, NULL, &tti_reset, NULL, NULL, NULL, NULL,
    0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* ======================================================================
   2. GBUS MC146818 TOY / RTC Clock (64-byte stride, PIE-gated, date-persist)
   ====================================================================== */

static uint8   rtc_ram[128];
static uint32  rtc_tick_div = 0u;
static t_int64 rtc_time_offset = 0;                     /* guest_epoch - host_epoch */
static uint32  rtc_cur_hz = 0u;

static UNIT rtc_unit;

static uint8 rtc_to_fmt (int v)
{
return alpha_rtc_enc (v, (rtc_ram[0x0B] & 0x04u) != 0u);
}

static int rtc_from_fmt (uint8 v)
{
if (rtc_ram[0x0B] & 0x04u)
    return (int) v;
return (int) (((v >> 4) * 10u) + (v & 0x0Fu));
}

static uint32 rtc_rate_hz (uint8 reg_a)
{
uint8 rs = reg_a & 0x0Fu;
if (rs == 0u || ((reg_a & 0x70u) != 0x20u))
    return 0u;
if (rs == 1u) return 256u;
if (rs == 2u) return 128u;
return 32768u >> (rs - 1u);
}

static void rtc_eval_irq (void)
{
uint8 c = rtc_ram[0x0C];
uint8 b = rtc_ram[0x0B];
t_bool irq = (((c & 0x40u) && (b & 0x40u)) ||
              ((c & 0x10u) && (b & 0x10u)) ||
              ((c & 0x20u) && (b & 0x20u)));
uint32 nv = irq ? 1u : 0u;
if (irq)
    rtc_ram[0x0C] |= 0x80u;
else
    rtc_ram[0x0C] &= (uint8) ~0x80u;
if (int_req[2] != nv) {
    int_req[2] = nv;
    alpha_irq_dirty = 1u;
    }
}

static void rtc_sync_to_ram (void)
{
time_t eff;
struct tm *tm;
if (rtc_ram[0x0B] & 0x80u)                              /* SET=1 freezes updates */
    return;
eff = (time_t) ((t_int64) time (NULL) + rtc_time_offset);
tm = localtime (&eff);
if (!tm)
    return;
rtc_ram[0x00] = rtc_to_fmt (tm->tm_sec);
rtc_ram[0x02] = rtc_to_fmt (tm->tm_min);
rtc_ram[0x04] = rtc_to_fmt (tm->tm_hour);
rtc_ram[0x06] = rtc_to_fmt (tm->tm_wday + 1);
rtc_ram[0x07] = rtc_to_fmt (tm->tm_mday);
rtc_ram[0x08] = rtc_to_fmt (tm->tm_mon + 1);
/* Alpha SRM epoch: year offset from 1952 (matches alcor/miata/clipper & NetBSD/Tru64) */
rtc_ram[0x09] = rtc_to_fmt ((tm->tm_year >= 52) ? (tm->tm_year - 52) : (tm->tm_year % 100));
rtc_ram[0x32] = rtc_to_fmt ((tm->tm_year + 1900) / 100);
}

static void rtc_update_offset_from_ram (void)
{
struct tm tm;
time_t guest_t;
memset (&tm, 0, sizeof (tm));
tm.tm_sec   = rtc_from_fmt (rtc_ram[0x00]);
tm.tm_min   = rtc_from_fmt (rtc_ram[0x02]);
tm.tm_hour  = rtc_from_fmt (rtc_ram[0x04]);
tm.tm_mday  = rtc_from_fmt (rtc_ram[0x07]);
tm.tm_mon   = rtc_from_fmt (rtc_ram[0x08]) - 1;
tm.tm_year  = 52 + rtc_from_fmt (rtc_ram[0x09]);
tm.tm_isdst = -1;
guest_t = mktime (&tm);
if (guest_t != (time_t) -1)
    rtc_time_offset = (t_int64) guest_t - (t_int64) time (NULL);
}

static void rtc_reschedule (void)
{
uint8 b = rtc_ram[0x0B];
uint32 hz = 0u;
if ((b & 0x40u) != 0u)
    hz = rtc_rate_hz (rtc_ram[0x0A]);
if (hz == 0u && (b & 0x30u) != 0u)
    hz = 1u;
if (hz == 0u) {
    rtc_cur_hz = 0u;
    sim_cancel (&rtc_unit);
    return;
    }
if (hz != rtc_cur_hz || !sim_is_active (&rtc_unit)) {
    rtc_cur_hz = hz;
    sim_activate (&rtc_unit, sim_rtcn_init_unit (&rtc_unit, (int32) (1000000u / hz), TMR_CLK));
    }
}

static t_stat rtc_svc (UNIT *uptr)
{
uint8 b = rtc_ram[0x0B];
uint32 hz = ((b & 0x40u) != 0u) ? rtc_rate_hz (rtc_ram[0x0A]) : 0u;
if (hz > 0u) {
    int32 t = sim_rtcn_calb ((int32) hz, TMR_CLK);
    sim_activate (uptr, t);
    rtc_ram[0x0C] |= 0x40u;
    if (++rtc_tick_div >= hz) {
        rtc_tick_div = 0u;
        if (!(b & 0x80u))
            rtc_ram[0x0C] |= 0x10u;
        }
    rtc_eval_irq ();
    }
else if ((b & 0x30u) != 0u) {
    int32 t = sim_rtcn_calb (1, TMR_CLK);
    sim_activate (uptr, t);
    if (!(b & 0x80u))
        rtc_ram[0x0C] |= 0x10u;
    rtc_eval_irq ();
    }
else {
    rtc_cur_hz = 0u;
    }
return SCPE_OK;
}

static t_stat rtc_reset (DEVICE *dptr)
{
sim_register_clock_unit_tmr (dptr->units, TMR_CLK);
rtc_tick_div = 0u;
rtc_time_offset = 0;
rtc_cur_hz = 0u;
memset (rtc_ram, 0, sizeof (rtc_ram));
rtc_ram[0x0A] = 0x26u;                                  /* 32.768 kHz divider, 1024 Hz RS */
rtc_ram[0x0B] = 0x0Eu;                                  /* DM | 24h | SQWE (PIE off at reset) */
rtc_ram[0x0C] = 0x00u;
rtc_ram[0x0D] = 0x80u;                                  /* VRT = 1 (battery good) */
rtc_sync_to_ram ();
int_req[2] = 0u;
sim_cancel (dptr->units);
return SCPE_OK;
}

static UNIT rtc_unit = { UDATA (&rtc_svc, UNIT_IDLE, 0) };
DEVICE rtc_dev = {
    "RTC", &rtc_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &rtc_reset, NULL, NULL, NULL, NULL,
    0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

static uint8 gbus_rtc_rd (uint32 reg)
{
uint8 r = (uint8) (reg & 0x7Fu);
uint8 v;
if (r <= 0x09u || r == 0x32u)
    rtc_sync_to_ram ();
v = rtc_ram[r];
if (r == 0x0Au) {
    uint32 hz = rtc_cur_hz ? rtc_cur_hz : 1024u;
    if (!(rtc_ram[0x0Bu] & 0x80u) && (hz >= 4u) && (rtc_tick_div >= (hz - 4u)))
        v |= 0x80u;
    else
        v &= 0x7Fu;
    }
else if (r == 0x0Cu) {
    rtc_ram[0x0Cu] = 0u;
    int_req[2] = 0u;
    alpha_irq_dirty = 1u;
    sim_rtcn_tick_ack (TRUE, TMR_CLK);
    }
else if (r == 0x0Du) {
    v = 0x80u;
    }
sim_debug (GBUS_DBG_RTC, &gbus_dev, "GBUS RTC RD reg=0x%02X -> 0x%02X\n", r, v);
return v;
}

static void gbus_rtc_wr (uint32 reg, uint8 val)
{
uint8 r = (uint8) (reg & 0x7Fu);
uint8 old_b = rtc_ram[0x0B];
sim_debug (GBUS_DBG_RTC, &gbus_dev, "GBUS RTC WR reg=0x%02X <- 0x%02X\n", r, val);
if (r == 0x0Cu || r == 0x0Du)
    return;
rtc_ram[r] = val;
if (r == 0x00u || r == 0x02u || r == 0x04u || r == 0x07u || r == 0x08u || r == 0x09u) {
    if (!(rtc_ram[0x0Bu] & 0x80u))
        rtc_update_offset_from_ram ();
    }
else if (r == 0x0Au) {
    rtc_reschedule ();
    }
else if (r == 0x0Bu) {
    if ((old_b & 0x80u) && !(val & 0x80u))
        rtc_update_offset_from_ram ();
    rtc_eval_irq ();
    rtc_reschedule ();
    }
}

/* ======================================================================
   3. Clean-Room SCM / OCP Chassis Telemetry [TL-TM]
   ====================================================================== */

static uint32 scm_psu_stat = 0x0000000Fu;               /* 4/4 Power Supplies OK */
static uint32 scm_fan_stat = 0x0000003Fu;               /* 6/6 Cooling Fans OK */
static uint32 scm_temp_c   = 29u;                       /* 29 C nominal inlet */
static uint32 scm_fault_led = 0u;                       /* 0 = no active faults */
static char   scm_ocp_text[16] = "simh-ng AS8400  ";

static void scm_refresh_default_text (void)
{
if (turbolaser_is_8200 ())
    memcpy (scm_ocp_text, "simh-ng AS8200  ", 16u);
else
    memcpy (scm_ocp_text, "simh-ng AS8400  ", 16u);
}

/* ======================================================================
   4. GBUS Physical MMIO Read/Write Dispatch (0xFF_9000_0000..0xFF_9FFF_FFFF)
   ====================================================================== */

t_bool turbolaser_gbus_read (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
uint32 off;

if (pa < TLSB_GBUS_BASE || pa >= TLSB_GBUS_END)
    return FALSE;

off = (uint32) (pa - TLSB_GBUS_BASE);

/* Flash ROM window (+0x00000000 .. +0x000FFFFF) */
if (off < GBUS_FLASH_SIZE)
    return turbolaser_rom_read ((t_uint64) off, val, lnt);

/* Console UART0 ttya (compact +0x01000000 & real +0x10000000, 64-byte stride reg << 6) */
if ((off >= GBUS_UART0_OFF && off < (GBUS_UART0_OFF + 0x1000u)) ||
    (off >= GBUS_DUART0_REAL_OFF && off < (GBUS_DUART0_REAL_OFF + 0x1000u))) {
    uint32 base = (off >= GBUS_DUART0_REAL_OFF) ? GBUS_DUART0_REAL_OFF : GBUS_UART0_OFF;
    uint32 reg = (off - base) >> 6;
    uint8 v = (reg < 8u) ? alpha_uart_rd (&gbus_uart, 0u, reg) : 0xFFu;
    sim_debug (GBUS_DBG_UART, &gbus_dev, "GBUS ttya RD reg=%u -> 0x%02X\n", reg, v);
    *val = (t_uint64) v;
    return TRUE;
    }

/* Secondary UART1 ttyb (compact +0x01002000 & real +0x11000000, 64-byte stride reg << 6) */
if ((off >= GBUS_UART1_OFF && off < (GBUS_UART1_OFF + 0x1000u)) ||
    (off >= GBUS_DUART1_REAL_OFF && off < (GBUS_DUART1_REAL_OFF + 0x1000u))) {
    uint32 base = (off >= GBUS_DUART1_REAL_OFF) ? GBUS_DUART1_REAL_OFF : GBUS_UART1_OFF;
    uint32 reg = (off - base) >> 6;
    uint8 v = (reg < 8u) ? alpha_uart_rd (&gbus_uart, 1u, reg) : 0xFFu;
    sim_debug (GBUS_DBG_UART, &gbus_dev, "GBUS ttyb RD reg=%u -> 0x%02X\n", reg, v);
    *val = (t_uint64) v;
    return TRUE;
    }

/* MC146818 TOY/RTC (compact +0x02000000 & real +0x20000000 = 0xFF_B000_0000) [KN8AE-TM] */
if ((off >= GBUS_CLOCK_OFF && off < (GBUS_CLOCK_OFF + 0x2000u)) ||
    (off >= GBUS_RTC_REAL_OFF && off < (GBUS_RTC_REAL_OFF + 0x2000u))) {
    uint32 base = (off >= GBUS_RTC_REAL_OFF) ? GBUS_RTC_REAL_OFF : GBUS_CLOCK_OFF;
    uint32 reg = (off - base) >> 6;
    *val = (t_uint64) gbus_rtc_rd (reg);
    return TRUE;
    }

/* GBUS WHAMI (compact +0x03000000 & real +0x30000000 = 0xFF_C000_0000) & MISC */
if (off == GBUS_WHAMI_OFF || off == GBUS_WHAMI_REAL_OFF) {
    *val = (alpha_cur_vcpu != NULL) ? (t_uint64) alpha_cur_vcpu->cpu_id : 0ULL;
    return TRUE;
    }
if (off == GBUS_MISC_OFF || off == GBUS_MISCR_REAL_OFF || off == GBUS_MISCW_REAL_OFF) {
    *val = (t_uint64) gbus_misc_reg;
    return TRUE;
    }
if (off == GBUS_SERNUM_REAL_OFF) {
    *val = 0x00000000544C3834ULL;                       /* deterministic serial "TL84" */
    return TRUE;
    }

/* Clean-room SCM / OCP chassis telemetry (+0x04000000) */
if (off >= GBUS_SCM_OFF && off < (GBUS_SCM_OFF + 0x1000u)) {
    uint32 roff = off - GBUS_SCM_OFF;
    if (roff == SCM_REG_MODEL_ID) {
        *val = turbolaser_is_8200 () ? 0x8200ULL : 0x8400ULL;
        }
    else if (roff == SCM_REG_PSU_STAT) {
        *val = (t_uint64) scm_psu_stat;
        }
    else if (roff == SCM_REG_FAN_STAT) {
        *val = (t_uint64) scm_fan_stat;
        }
    else if (roff == SCM_REG_TEMP_C) {
        *val = (t_uint64) scm_temp_c;
        }
    else if (roff == SCM_REG_FAULT_LED) {
        *val = (t_uint64) scm_fault_led;
        }
    else if (roff >= SCM_REG_OCP_TEXT && roff < (SCM_REG_OCP_TEXT + 16u)) {
        uint32 idx = roff - SCM_REG_OCP_TEXT;
        t_uint64 v = 0ULL;
        uint32 i, nbytes = 1u << (lnt & 3u);
        for (i = 0u; i < nbytes && (idx + i) < 16u; i++)
            v |= ((t_uint64) (uint8) scm_ocp_text[idx + i]) << (i * 8u);
        *val = v;
        }
    else {
        *val = 0ULL;
        }
    sim_debug (GBUS_DBG_SCM, &gbus_dev, "GBUS SCM RD off=0x%04X -> 0x%016llX\n",
               roff, (unsigned long long) *val);
    return TRUE;
    }

*val = 0ULL;
return TRUE;
}

t_bool turbolaser_gbus_write (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
uint32 off;

if (pa < TLSB_GBUS_BASE || pa >= TLSB_GBUS_END)
    return FALSE;

off = (uint32) (pa - TLSB_GBUS_BASE);

if (off < GBUS_FLASH_SIZE)
    return turbolaser_rom_write ((t_uint64) off, dat, lnt);

if ((off >= GBUS_UART0_OFF && off < (GBUS_UART0_OFF + 0x1000u)) ||
    (off >= GBUS_DUART0_REAL_OFF && off < (GBUS_DUART0_REAL_OFF + 0x1000u))) {
    uint32 base = (off >= GBUS_DUART0_REAL_OFF) ? GBUS_DUART0_REAL_OFF : GBUS_UART0_OFF;
    uint32 reg = (off - base) >> 6;
    if (reg < 8u) {
        sim_debug (GBUS_DBG_UART, &gbus_dev, "GBUS ttya WR reg=%u <- 0x%02X\n",
                   reg, (uint32) (dat & 0xFFu));
        alpha_uart_wr (&gbus_uart, 0u, reg, (uint8) (dat & 0xFFu));
        }
    return TRUE;
    }

if ((off >= GBUS_UART1_OFF && off < (GBUS_UART1_OFF + 0x1000u)) ||
    (off >= GBUS_DUART1_REAL_OFF && off < (GBUS_DUART1_REAL_OFF + 0x1000u))) {
    uint32 base = (off >= GBUS_DUART1_REAL_OFF) ? GBUS_DUART1_REAL_OFF : GBUS_UART1_OFF;
    uint32 reg = (off - base) >> 6;
    if (reg < 8u) {
        sim_debug (GBUS_DBG_UART, &gbus_dev, "GBUS ttyb WR reg=%u <- 0x%02X\n",
                   reg, (uint32) (dat & 0xFFu));
        alpha_uart_wr (&gbus_uart, 1u, reg, (uint8) (dat & 0xFFu));
        }
    return TRUE;
    }

if ((off >= GBUS_CLOCK_OFF && off < (GBUS_CLOCK_OFF + 0x2000u)) ||
    (off >= GBUS_RTC_REAL_OFF && off < (GBUS_RTC_REAL_OFF + 0x2000u))) {
    uint32 base = (off >= GBUS_RTC_REAL_OFF) ? GBUS_RTC_REAL_OFF : GBUS_CLOCK_OFF;
    uint32 reg = (off - base) >> 6;
    gbus_rtc_wr (reg, (uint8) (dat & 0xFFu));
    return TRUE;
    }

if (off == GBUS_MISC_OFF || off == GBUS_MISCW_REAL_OFF) {
    gbus_misc_reg = (gbus_misc_reg & 0x01u) | ((uint32) dat & ~0x01u);
    return TRUE;
    }

if (off >= GBUS_SCM_OFF && off < (GBUS_SCM_OFF + 0x1000u)) {
    uint32 roff = off - GBUS_SCM_OFF;
    if (roff == SCM_REG_FAULT_LED) {
        scm_fault_led = (uint32) dat;
        }
    else if (roff >= SCM_REG_OCP_TEXT && roff < (SCM_REG_OCP_TEXT + 16u)) {
        uint32 idx = roff - SCM_REG_OCP_TEXT;
        uint32 i, nbytes = 1u << (lnt & 3u);
        for (i = 0u; i < nbytes && (idx + i) < 16u; i++)
            scm_ocp_text[idx + i] = (char) ((dat >> (i * 8u)) & 0xFFu);
        }
    return TRUE;
    }

return TRUE;
}

/* ======================================================================
   5. SRM Console Callbacks (srm_try_ccb) for OS Bootloaders & Kernels
   ====================================================================== */

static t_uint64 ccb_va_to_pa (t_uint64 va)
{
t_uint64 pa, ptbr, pte1, pte2, pte3;
uint32 l1, l2, l3;
if (((va >> 41) & 0x7FFFFFULL) == 0x7FFFFEULL)
    return va & PA_MASK;
pa = trans_c (va);
if (pa != M64)
    return pa;
ptbr = (ev5_paltemp[20] != 0 && ADDR_IS_MEM (ev5_paltemp[20] & PA_MASK))
    ? (ev5_paltemp[20] & PA_MASK)
    : 0x84000ULL;
if (ptbr != 0 && ADDR_IS_MEM (ptbr)) {
    l1 = (uint32) ((va >> 33) & 0x3FFu);
    l2 = (uint32) ((va >> 23) & 0x3FFu);
    l3 = (uint32) ((va >> 13) & 0x3FFu);
    pte1 = ReadPQ (ptbr + (t_uint64) l1 * 8u);
    if (pte1 & 1ULL) {
        t_uint64 l2_pa = ((pte1 >> 32) << 13) & PA_MASK;
        if (ADDR_IS_MEM (l2_pa)) {
            pte2 = ReadPQ (l2_pa + (t_uint64) l2 * 8u);
            if (pte2 & 1ULL) {
                t_uint64 l3_pa = ((pte2 >> 32) << 13) & PA_MASK;
                if (ADDR_IS_MEM (l3_pa)) {
                    pte3 = ReadPQ (l3_pa + (t_uint64) l3 * 8u);
                    if (pte3 & 1ULL)
                        return (((pte3 >> 32) << 13) | (va & 0x1FFFULL)) & PA_MASK;
                    }
                }
            }
        }
    }
return M64;                                             /* P2-3: fail closed on unmapped VA */
}

t_bool srm_try_ccb (void)
{
uint32 ccb_op;
if (R[25] != 0x43434200ULL)
    return FALSE;
ccb_op = (uint32) (R[16] & M32);

if (ccb_op == 0x01u) {                                  /* CCB_GETC */
    if (gbus_uart.ch[0].lsr & 0x01u) {
        R[0] = (t_uint64) alpha_uart_rd (&gbus_uart, 0u, 0u);
        alpha_smp_note_uart_activity ();
        }
    else {
        int32 c = sim_poll_kbd ();
        if (c >= SCPE_KFLAG) {
            R[0] = (t_uint64) (c & 0xFFu);
            alpha_smp_note_uart_activity ();
            }
        else {
            R[0] = 0x8000000000000000ULL;
            alpha_smp_note_uart_poll (1u);
            alpha_smp_check_idle_park ();
            }
        }
    }
else if (ccb_op == 0x02u) {                             /* CCB_PUTS */
    t_uint64 str_va = R[18];
    uint32 len = (uint32) (R[19] & 0xFFFFu), i;
    for (i = 0u; i < len; i++) {
        t_uint64 pa = ccb_va_to_pa (str_va + i);
        if (pa != M64 && ADDR_IS_MEM (pa))
            alpha_uart_wr (&gbus_uart, 0u, 0u, (uint8) ReadPB (pa));
        }
    R[0] = (t_uint64) len;
    }
else if (ccb_op == 0x04u) {                             /* CCB_SET_TERM_INT */
    uint32 mask = (uint32) (R[18] & M32);
    uint32 tx_mode = mask & 3u;
    uint32 rx_mode = (mask >> 8) & 3u;
    uint8 ier = gbus_uart.ch[0].ier;
    if (tx_mode == 0u) ier &= (uint8) ~0x02u;
    else if (tx_mode != 3u) ier |= 0x02u;
    if (rx_mode == 0u) ier &= (uint8) ~0x01u;
    else if (rx_mode != 3u) ier |= 0x01u;
    alpha_uart_wr (&gbus_uart, 0u, 1u, ier);
    R[0] = 0ULL;
    }
else if (ccb_op == 0x10u) {                             /* CCB_OPEN */
    /* PA 0x700F0 = boot_ctrl (0=DKA/ISP1020, 1=DKB/53C875), PA 0x700F8 = boot_tid */
    uint32 boot_ctrl = (uint32) (ReadPB (0x700F0ULL) & 1u);
    uint32 boot_tid  = (uint32) (ReadPB (0x700F8ULL) & 15u);
    R[0] = (t_uint64) ((boot_ctrl != 0u) ? (0x200u + boot_tid) : (boot_tid + 1u));
    }
else if (ccb_op == 0x11u || ccb_op == 0x03u || ccb_op == 0x05u ||
         ccb_op == 0x20u || ccb_op == 0x21u || ccb_op == 0x23u) {
    R[0] = 0ULL;
    }
else if (ccb_op == 0x13u) {                             /* CCB_READ */
    uint32 bytes = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    uint32 boot_ctrl = (uint32) (ReadPB (0x700F0ULL) & 1u);
    uint32 boot_tid  = (uint32) (ReadPB (0x700F8ULL) & 15u);
    t_bool use_sym = (R[17] >= 0x200u && R[17] < 0x210u) ||
                     (R[17] == 0ULL && boot_ctrl != 0u);
    uint32 tid = use_sym
        ? ((R[17] >= 0x200u && R[17] < 0x210u) ? (uint32) (R[17] - 0x200u) : boot_tid)
        : ((R[17] >= 1u && R[17] <= 8u) ? (uint32) (R[17] - 1u)
           : ((R[17] >= 0x100u && R[17] < 0x108u) ? (uint32) (R[17] - 0x100u) : (boot_tid & 7u)));
    UNIT *u = (!use_sym && tid < 8u) ? &dka_units[tid] : NULL;
    if ((use_sym || (u && (u->flags & UNIT_ATT))) &&
        bytes > 0u && bytes <= (16u * 1024u * 1024u)) {
        uint8 ccb_buf[8192];
        uint32 done = 0u, total_rd = 0u;
        t_bool ok = TRUE;
        while (done < bytes) {
            uint32 chunk = ((bytes - done) > sizeof (ccb_buf)) ? (uint32) sizeof (ccb_buf) : (bytes - done);
            uint32 rd = 0u, pos = 0u;
            if (use_sym) {
                if (!turbolaser_sym_read_bytes (tid, (t_offset) ((t_uint64) lbn * 512ULL + done), ccb_buf, chunk, &rd)) {
                    ok = FALSE;
                    break;
                    }
                }
            else if (alpha_disk_read_bytes (u, (t_offset) ((t_uint64) lbn * 512ULL + done), ccb_buf, chunk, &rd) != SCPE_OK) {
                ok = FALSE;
                break;
                }
            if (rd > chunk) rd = chunk;
            if (rd < chunk) memset (ccb_buf + rd, 0, chunk - rd);
            total_rd += rd;
            while (pos < chunk) {
                t_uint64 va = buf_va + done + pos;
                t_uint64 pa = ccb_va_to_pa (va);
                uint32 p_rem = 0x2000u - (uint32) (va & 0x1FFFu);
                uint32 seg = ((chunk - pos) < p_rem) ? (chunk - pos) : p_rem;
                if (pa != M64 && ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
                    memcpy ((uint8 *) M + pa, ccb_buf + pos, seg);
                    alpha_ifetch_invalidate_phys (pa, (t_uint64) seg);
#else
                    uint32 k;
                    for (k = 0u; k < seg; k++) WritePB (pa + k, ccb_buf[pos + k]);
#endif
                    }
                else {
                    ok = FALSE;
                    break;
                    }
                pos += seg;
                }
            if (!ok)
                break;
            done += chunk;
            }
        R[0] = ok ? (t_uint64) total_rd : 0x8000000000000000ULL;
        }
    else {
        R[0] = 0x8000000000000000ULL;
        }
    }
else if (ccb_op == 0x14u) {                             /* CCB_WRITE */
    uint32 bytes = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    uint32 boot_ctrl = (uint32) (ReadPB (0x700F0ULL) & 1u);
    uint32 boot_tid  = (uint32) (ReadPB (0x700F8ULL) & 15u);
    t_bool use_sym = (R[17] >= 0x200u && R[17] < 0x210u) ||
                     (R[17] == 0ULL && boot_ctrl != 0u);
    uint32 tid = use_sym
        ? ((R[17] >= 0x200u && R[17] < 0x210u) ? (uint32) (R[17] - 0x200u) : boot_tid)
        : ((R[17] >= 1u && R[17] <= 8u) ? (uint32) (R[17] - 1u)
           : ((R[17] >= 0x100u && R[17] < 0x108u) ? (uint32) (R[17] - 0x100u) : (boot_tid & 7u)));
    UNIT *u = (!use_sym && tid < 8u) ? &dka_units[tid] : NULL;
    if ((use_sym || (u && (u->flags & UNIT_ATT) && !(u->flags & UNIT_RO))) &&
        bytes > 0u && bytes <= (16u * 1024u * 1024u)) {
        uint8 ccb_buf[8192];
        uint32 done = 0u;
        t_bool ok = TRUE;
        while (done < bytes) {
            uint32 chunk = ((bytes - done) > sizeof (ccb_buf)) ? (uint32) sizeof (ccb_buf) : (bytes - done);
            uint32 wr = 0u, pos = 0u;
            while (pos < chunk) {
                t_uint64 va = buf_va + done + pos;
                t_uint64 pa = ccb_va_to_pa (va);
                uint32 p_rem = 0x2000u - (uint32) (va & 0x1FFFu);
                uint32 seg = ((chunk - pos) < p_rem) ? (chunk - pos) : p_rem;
                if (pa != M64 && ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
                    memcpy (ccb_buf + pos, (const uint8 *) M + pa, seg);
#else
                    uint32 k;
                    for (k = 0u; k < seg; k++) ccb_buf[pos + k] = (uint8) ReadPB (pa + k);
#endif
                    }
                else {
                    ok = FALSE;
                    break;
                    }
                pos += seg;
                }
            if (!ok)
                break;
            if (use_sym) {
                if (!turbolaser_sym_write_bytes (tid, (t_offset) ((t_uint64) lbn * 512ULL + done), ccb_buf, chunk, &wr)) {
                    ok = FALSE;
                    break;
                    }
                }
            else if (alpha_disk_write_bytes (u, (t_offset) ((t_uint64) lbn * 512ULL + done), ccb_buf, chunk, &wr) != SCPE_OK) {
                ok = FALSE;
                break;
                }
            done += chunk;
            }
        R[0] = ok ? (t_uint64) bytes : 0x8000000000000000ULL;
        }
    else {
        R[0] = 0x8000000000000000ULL;
        }
    }
else if (ccb_op == 0x22u) {                             /* CCB_GET_ENV */
    uint32 eid = (uint32) (R[17] & M32);
    t_uint64 buf_va = R[18];
    uint32 max_len = (uint32) (R[19] & M32), i;
    uint32 boot_ctrl = (uint32) (ReadPB (0x700F0ULL) & 1u);
    uint32 boot_tid  = (uint32) (ReadPB (0x700F8ULL) & 15u);
    const char *val = NULL;
    char bootdev[160], srm_dev[64];
    if (eid == 0x01u) val = "HALT";
    else if (eid == 0x02u || eid == 0x03u) {
        snprintf (srm_dev, sizeof (srm_dev), "%s%u", boot_ctrl ? "DKB" : "DKA", boot_tid);
        val = srm_dev;
        }
    else if (eid == 0x04u) {
        uint32 slot = boot_ctrl ? TL_SLOT_SYM : TL_SLOT_ISP;
        snprintf (bootdev, sizeof (bootdev), "SCSI 0 %u 0 %u %u 0 0", slot, boot_tid, boot_tid * 100u);
        val = bootdev;
        }
    else if (eid == 0x05u || eid == 0x06u) {
        static char bootfile[160];
        char cmd[128];
        uint32 k, fi = 0u;
        bootfile[0] = '\0';
        for (k = 0u; k < sizeof (cmd) - 1u; k++) {
            uint8 ch = (uint8) ReadPB (0x70000ULL + k);
            cmd[k] = (char) ch;
            if (ch == 0u) break;
            }
        cmd[k] = '\0';
        for (k = 0u; cmd[k] != '\0'; k++) {
            if (cmd[k] == '-' && (cmd[k + 1] == 'f' || cmd[k + 1] == 'F') &&
                (cmd[k + 2] == 'i' || cmd[k + 2] == 'I') &&
                (cmd[k + 3] == ' ' || cmd[k + 3] == '\t')) {
                uint32 p = k + 3u;
                while (cmd[p] == ' ' || cmd[p] == '\t') p++;
                while (cmd[p] != '\0' && cmd[p] != ' ' && cmd[p] != '\t' &&
                       fi < sizeof (bootfile) - 1u)
                    bootfile[fi++] = cmd[p++];
                bootfile[fi] = '\0';
                break;
                }
            }
        val = bootfile;
        }
    else if (eid == 0x07u || eid == 0x08u) {
        static char osflags[32];
        char cmd[128];
        uint32 k, fi = 0u;
        osflags[0] = '\0';
        for (k = 0u; k < sizeof (cmd) - 1u; k++) {
            uint8 ch = (uint8) ReadPB (0x70000ULL + k);
            cmd[k] = (char) ch;
            if (ch == 0u) break;
            }
        cmd[k] = '\0';
        for (k = 0u; cmd[k] != '\0'; k++) {
            if (cmd[k] == '-' && (cmd[k + 1] == 'f' || cmd[k + 1] == 'F') &&
                (cmd[k + 2] == 'l' || cmd[k + 2] == 'L')) {
                uint32 p = k + 3u;
                while (cmd[p] == ' ' || cmd[p] == '\t') p++;
                while (cmd[p] != '\0' && cmd[p] != ' ' && cmd[p] != '\t' &&
                       fi < sizeof (osflags) - 1u)
                    osflags[fi++] = cmd[p++];
                osflags[fi] = '\0';
                break;
                }
            }
        val = osflags;
        }
    else if (eid == 0x09u) val = "ON";
    else if (eid == 0x0Fu) val = "0";
    else if (eid == 0x12u) val = "serial";

    if (val == NULL) {
        R[0] = 0x8000000000000000ULL;
        }
    else {
        uint32 clen = (uint32) strlen (val);
        if (clen > max_len) clen = max_len;
        for (i = 0u; i < clen; i++) {
            t_uint64 pa = ccb_va_to_pa (buf_va + i);
            if (ADDR_IS_MEM (pa)) WritePB (pa, (uint8) val[i]);
            }
        if (clen < max_len) {
            t_uint64 pa = ccb_va_to_pa (buf_va + clen);
            if (ADDR_IS_MEM (pa)) WritePB (pa, 0u);
            }
        R[0] = (t_uint64) clen;
        }
    }
else {
    R[0] = 0ULL;
    }
return TRUE;
}

/* ======================================================================
   6. GBUS & ROM SIMH Devices
   ====================================================================== */

static t_stat gbus_reset (DEVICE *dptr)
{
(void) dptr;
gbus_misc_reg = 0u;
scm_psu_stat = 0x0000000Fu;
scm_fan_stat = 0x0000003Fu;
scm_temp_c   = 29u;
scm_fault_led = 0u;
scm_refresh_default_text ();
return SCPE_OK;
}

static t_stat gbus_show_scm (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "model=AS%04X psus=0x%X fans=0x%X temp=%uC faults=0x%X ocp=\"%.16s\"",
         turbolaser_is_8200 () ? 0x8200u : 0x8400u,
         scm_psu_stat, scm_fan_stat, scm_temp_c, scm_fault_led, scm_ocp_text);
return SCPE_OK;
}

static MTAB gbus_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_NMO, 0, "SCM", NULL,
      NULL, &gbus_show_scm, NULL, "Display SCM/OCP chassis telemetry" },
    { 0 }
    };

static UNIT gbus_unit = { UDATA (NULL, 0, 0) };
DEVICE gbus_dev = {
    "GBUS", &gbus_unit, NULL, gbus_mod, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &gbus_reset, NULL, NULL, NULL, NULL,
    DEV_DEBUG, 0, gbus_deb, NULL, NULL, NULL, NULL, NULL, NULL
    };

static UNIT rom_unit = { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE, 0) };
DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL,
    0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
