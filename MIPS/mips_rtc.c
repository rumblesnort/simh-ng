/* mips_rtc.c: Dallas DS1287 / MC146818 RTC & NVRAM for KN03/KN05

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
     [DS1287]    Dallas Semiconductor DS1287 / MC146818 Data Sheet (Reg A UIP &
                 RS rate, Reg B PIE, Reg C read-to-clear IRQF/PF, Reg D VRT)
     [KN05SYS]   DECstation/DECsystem 5000/240 & 5900 Manuals (CPU IP3 IRQ line)
     [NETBSD]    NetBSD 10.x/11.x pmax (kn03.h) - factual IRQ bit verification
     [LINUX-DEC] Linux 6.x DECstation (kn03.h: KN03_CPU_INR_RTC=3) - factual
                 IRQ bit verification only; no GPL code copied
*/

#include "mips_defs.h"
#include "kn05/kn05_defs.h"
#include <time.h>

static void rtc_irq_set(void)
{
#if defined(MIPS_MACH_3MIN)
    ioasic_irq_set(IO_INR_RTC);
#elif defined(MIPS_MACH_PMAX)
    mips_irq_set(0, CAUSE_IP5);
#elif defined(MIPS_MACH_MIPSMATE)
    mips_irq_set(0, CAUSE_IP4);
#else
    mips_irq_set(0, CAUSE_IP3);
#endif
}

static void rtc_irq_clr(void)
{
#if defined(MIPS_MACH_3MIN)
    ioasic_irq_clr(IO_INR_RTC);
#elif defined(MIPS_MACH_PMAX)
    mips_irq_clr(0, CAUSE_IP5);
#elif defined(MIPS_MACH_MIPSMATE)
    mips_irq_clr(0, CAUSE_IP4);
#else
    mips_irq_clr(0, CAUSE_IP3);
#endif
}

static uint8 rtc_ram[64];
static uint32 rtc_cal_ticks = 0;
static uint32 rtc_uip_toggle = 0;

static t_stat rtc_svc(UNIT *uptr);
static t_stat rtc_reset(DEVICE *dptr);

static UNIT rtc_unit = { UDATA(&rtc_svc, 0, 0), 15625 }; /* ~64 Hz */

static const char *rtc_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    return "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1C200000, 256 Hz periodic IRQ";
#elif defined(MIPS_MACH_3MAX)
    return "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1FE80000, 256 Hz periodic IRQ";
#elif defined(MIPS_MACH_PMAX) || defined(MIPS_MACH_MIPSMATE)
    return "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1D000000, 256 Hz periodic IRQ";
#else
    return "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1FA00000, 256 Hz periodic IRQ";
#endif
}

static MTAB rtc_mod[] = {
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    { MTAB_XTD|MTAB_VDV, 0, "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1C200000, 256 Hz periodic IRQ", NULL, NULL, NULL, NULL, "Display RTC configuration" },
#elif defined(MIPS_MACH_3MAX)
    { MTAB_XTD|MTAB_VDV, 0, "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1FE80000, 256 Hz periodic IRQ", NULL, NULL, NULL, NULL, "Display RTC configuration" },
#elif defined(MIPS_MACH_PMAX) || defined(MIPS_MACH_MIPSMATE)
    { MTAB_XTD|MTAB_VDV, 0, "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1D000000, 256 Hz periodic IRQ", NULL, NULL, NULL, NULL, "Display RTC configuration" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "Dallas DS1287 / MC146818 TOY RTC + 64B NVRAM, PA 0x1FA00000, 256 Hz periodic IRQ", NULL, NULL, NULL, NULL, "Display RTC configuration" },
#endif
    { 0 }
};

DEVICE rtc_dev = {
    "RTC", &rtc_unit, NULL, rtc_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &rtc_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rtc_description
};

static uint8 to_bcd(uint8 v) { return ((v / 10) << 4) | (v % 10); }

static void rtc_sync_time(void)
{
    time_t now = time(NULL);
    struct tm *tm = gmtime(&now);
    t_bool bin = (rtc_ram[0x0B] & 0x04) != 0;
    if (!tm) return;
    uint8 sec = (uint8)tm->tm_sec;
    uint8 min = (uint8)tm->tm_min;
    uint8 hr  = (uint8)tm->tm_hour;
    uint8 dow = (uint8)(tm->tm_wday + 1);
    uint8 dom = (uint8)tm->tm_mday;
    uint8 mon = (uint8)(tm->tm_mon + 1);
    uint8 yr  = (uint8)(tm->tm_year % 100);
    rtc_ram[0x00] = bin ? sec : to_bcd(sec);
    rtc_ram[0x02] = bin ? min : to_bcd(min);
    rtc_ram[0x04] = bin ? hr  : to_bcd(hr);
    rtc_ram[0x06] = bin ? dow : to_bcd(dow);
    rtc_ram[0x07] = bin ? dom : to_bcd(dom);
    rtc_ram[0x08] = bin ? mon : to_bcd(mon);
    rtc_ram[0x09] = bin ? yr  : to_bcd(yr);
}

static t_stat rtc_reset(DEVICE *dptr)
{
    rtc_ram[0x0A] = 0x26; /* 32.768 kHz, 1024 Hz default */
    rtc_ram[0x0B] = 0x02; /* 24-hour mode */
    rtc_ram[0x0C] = 0x00;
    rtc_ram[0x0D] = 0x80; /* VRT = 1 */
    rtc_irq_clr();
    rtc_cal_ticks = 0;
    sim_rtcn_init(rtc_unit.wait, TMR_CLK);
    sim_activate(&rtc_unit, rtc_unit.wait);
    return SCPE_OK;
}

static int32 rtc_hz(void)
{
    uint8 rs = rtc_ram[0x0A] & 0x0Fu;
    int32 hz;
    if (rs < 3)
        return 64;
    hz = 32768 >> (rs - 1);
    if (hz < 16) hz = 16;
    if (hz > 1024) hz = 1024;
    return hz;
}

static int32 rtc_cal_interval(void)
{
    int32 hz = rtc_hz();
    uint32 insts_per_sec = mips_cpu[0].is_r3000 ? 25344000u : 76544000u;
    int32 t = (int32)(insts_per_sec / (uint32)hz);
    if (t < 1000)
        t = 1000;
    return t;
}

static t_stat rtc_svc(UNIT *uptr)
{
    int32 t;
    if (rtc_cal_ticks > 0u) {
        rtc_cal_ticks--;
        t = rtc_cal_interval();
        if (rtc_cal_ticks == 0u)
            sim_rtcn_init(rtc_unit.wait, TMR_CLK);
    } else {
        t = sim_rtcn_calb(rtc_hz(), TMR_CLK);
    }
    if (rtc_ram[0x0B] & 0x40) { /* PIE */
        rtc_ram[0x0C] |= 0xC0;  /* IRQF | PF */
        rtc_irq_set();
    }
    sim_activate(uptr, t);
    return SCPE_OK;
}

uint32 mips_rtc_read(uint32 offset)
{
    uint32 reg = (offset >> 2) & 0x3Fu;
    if (reg < 0x0A) {
        rtc_sync_time();
        return rtc_ram[reg];
    }
    if (reg == 0x0A) {
        rtc_uip_toggle ^= 0x80u;
        return (rtc_ram[0x0A] & 0x7Fu) | rtc_uip_toggle;
    }
    if (reg == 0x0C) {
        uint8 val = rtc_ram[0x0C];
        rtc_ram[0x0C] = 0;
        rtc_irq_clr();
        return val;
    }
    return rtc_ram[reg];
}

void mips_rtc_write(uint32 offset, uint32 data)
{
    uint32 reg = (offset >> 2) & 0x3Fu;
    uint8 val = (uint8)(data & 0xFFu);
    if (reg == 0x0C || reg == 0x0D)
        return;
    rtc_ram[reg] = val;
    if (reg == 0x0A) {
        int32 cal_t = rtc_cal_interval();
        rtc_cal_ticks = 3u;
        sim_rtcn_init(rtc_unit.wait, TMR_CLK);
        sim_cancel(&rtc_unit);
        sim_activate(&rtc_unit, cal_t);
    }
    if (reg == 0x0B && !(val & 0x40)) {
        rtc_ram[0x0C] = 0;
        rtc_irq_clr();
    }
}
