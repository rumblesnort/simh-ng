/* ip27_hub.c: SGI Origin 200 (IP27) SN0 Hub ASIC & memory/bus dispatch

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
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [R10KUM]      MIPS R10000 Microprocessor User's Manual v2.0
     [SGI-SN0]     SGI Origin 2000/SN0 Hub ASIC Programmer's Guide
     [ORIGIN200]   SGI Origin 200 Server Owner's Guide & Technical Report
*/

#include "ip27_defs.h"
#include "mips_machines.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern UNIT cpu_unit;

static uint8 *ip27_ram = NULL;
static t_addr ip27_ram_size = 0;

/* Rate-limited debug counter for unmodelled Hub/IO/MSPEC and DBE misses */
#define IP27_DBG_MISS_LIMIT     256u
static uint32 ip27_dbg_miss_count = 0u;

static void ip27_log_miss(const char *kind, t_uint64 pa, uint32 width)
{
    if (ip27_dbg_miss_count < IP27_DBG_MISS_LIMIT) {
        ip27_dbg_miss_count++;
        sim_debug(IP27_DBG_HUB, &ip27_dev,
                  "[IP27 %s] pa=%016llx w=%u pc=%016llx (#%u)\n",
                  kind, (unsigned long long)pa, width,
                  (unsigned long long)mips_cpu[mips_current_cpu_id()].pc,
                  ip27_dbg_miss_count);
    }
}

typedef struct {
    uint64_t rt_compare_a;
    uint64_t rt_compare_b;
    uint64_t int_pend0;
    uint64_t int_pend1;
    uint64_t int_mask0_a;
    uint64_t int_mask1_a;
    uint64_t int_mask0_b;
    uint64_t int_mask1_b;
    uint64_t cc_pend_a;
    uint64_t cc_pend_b;
    uint64_t calias_size;
    uint64_t ii_wstat;
    uint64_t ii_wcr;
    uint64_t ii_ibls0;
    double   rt_base_gtime;
    t_bool   rt_irq_a;
    t_bool   rt_irq_b;
} IP27_HUB_STATE;

static IP27_HUB_STATE hub;

static uint64_t ip27_rt_count_now(void)
{
    /* [SGI-SN0] PI_RT_COUNT ticks at 1.25 MHz derived from deterministic sim_gtime(). */
    double dt = sim_gtime() - hub.rt_base_gtime;
    if (dt < 0.0)
        return 0ULL;
    return (uint64_t)(dt / 80.0); /* ~1.25 MHz @ 100 MHz effective sim_gtime rate */
}

static void ip27_eval_cpu_irq(void)
{
    /* [SGI-SN0] Split Hub IRQ pins:
       IP2 = PI_INT_PEND0, IP3 = PI_INT_PEND1, IP4 = RT_COMPARE, IP5 = CC_PEND */
    if (hub.int_pend0 & hub.int_mask0_a) mips_irq_set(0u, CAUSE_IP2);
    else                                 mips_irq_clr(0u, CAUSE_IP2);
    if (hub.int_pend1 & hub.int_mask1_a) mips_irq_set(0u, CAUSE_IP3);
    else                                 mips_irq_clr(0u, CAUSE_IP3);
    if (hub.rt_irq_a)                    mips_irq_set(0u, CAUSE_IP4);
    else                                 mips_irq_clr(0u, CAUSE_IP4);
    if (hub.cc_pend_a)                   mips_irq_set(0u, CAUSE_IP5);
    else                                 mips_irq_clr(0u, CAUSE_IP5);

    if (mips_ncpus > 1u) {
        if (hub.int_pend0 & hub.int_mask0_b) mips_irq_set(1u, CAUSE_IP2);
        else                                 mips_irq_clr(1u, CAUSE_IP2);
        if (hub.int_pend1 & hub.int_mask1_b) mips_irq_set(1u, CAUSE_IP3);
        else                                 mips_irq_clr(1u, CAUSE_IP3);
        if (hub.rt_irq_b)                    mips_irq_set(1u, CAUSE_IP4);
        else                                 mips_irq_clr(1u, CAUSE_IP4);
        if (hub.cc_pend_b)                   mips_irq_set(1u, CAUSE_IP5);
        else                                 mips_irq_clr(1u, CAUSE_IP5);
    }
}

static t_stat ip27_rt_svc(UNIT *uptr)
{
    uint64_t now = ip27_rt_count_now();
    uint64_t next_delta = 0ULL;

    if (hub.rt_compare_a != 0ULL) {
        if (now >= hub.rt_compare_a) {
            hub.rt_irq_a = TRUE;
        } else {
            uint64_t d = hub.rt_compare_a - now;
            if (next_delta == 0ULL || d < next_delta)
                next_delta = d;
        }
    }
    if (hub.rt_compare_b != 0ULL) {
        if (now >= hub.rt_compare_b) {
            hub.rt_irq_b = TRUE;
        } else {
            uint64_t d = hub.rt_compare_b - now;
            if (next_delta == 0ULL || d < next_delta)
                next_delta = d;
        }
    }
    ip27_eval_cpu_irq();
    if (next_delta != 0ULL) {
        int32 wait = (next_delta > 0x00FFFFFFULL) ? 1000000 : (int32)(next_delta * 80ULL);
        if (wait < 100) wait = 100;
        sim_activate(uptr, wait);
    }
    return SCPE_OK;
}

static UNIT ip27_unit = { UDATA(&ip27_rt_svc, 0, 0) };

static void ip27_schedule_rt(void)
{
    uint64_t now = ip27_rt_count_now();
    uint64_t next_delta = 0ULL;
    if (hub.rt_compare_a != 0ULL && hub.rt_compare_a > now) {
        next_delta = hub.rt_compare_a - now;
    }
    if (hub.rt_compare_b != 0ULL && hub.rt_compare_b > now) {
        uint64_t d = hub.rt_compare_b - now;
        if (next_delta == 0ULL || d < next_delta)
            next_delta = d;
    }
    sim_cancel(&ip27_unit);
    if (next_delta != 0ULL) {
        int32 wait = (next_delta > 0x00FFFFFFULL) ? 1000000 : (int32)(next_delta * 80ULL);
        if (wait < 100) wait = 100;
        sim_activate(&ip27_unit, wait);
    }
}

void ip27_hub_irq_set(uint32 bit)
{
    if (bit < 64u)
        hub.int_pend0 |= (1ULL << bit);
    else if (bit < 128u)
        hub.int_pend1 |= (1ULL << (bit - 64u));
    ip27_eval_cpu_irq();
}

void ip27_hub_irq_clr(uint32 bit)
{
    if (bit < 64u)
        hub.int_pend0 &= ~(1ULL << bit);
    else if (bit < 128u)
        hub.int_pend1 &= ~(1ULL << (bit - 64u));
    ip27_eval_cpu_irq();
}

void ip27_hub_reset(void)
{
    sim_cancel(&ip27_unit);
    memset(&hub, 0, sizeof(hub));
    hub.rt_base_gtime = sim_gtime();
    hub.calias_size = 1ULL; /* 8 KB default */
    hub.ii_wstat = 0ULL;
    ip27_dbg_miss_count = 0u;
    ip27_eval_cpu_irq();
}

static uint64_t ip27_md_memcfg(void)
{
    /* [SGI-SN0] MD_MEMORY_CONFIG encodes populated bank sizes.
       Encode bank 0 matching configured RAM size in MB (bits [11:0] MB count
       plus valid bit 0x10000 for clean-room IP27 firmware discovery). */
    uint64_t mb = (uint64_t)(ip27_ram_size >> 20);
    return (mb & 0xFFFFULL) | (1ULL << 16);
}

static uint64_t ip27_extract_be(uint64_t v, uint32 off, uint32 width)
{
    uint32 shift;
    uint64_t mask;
    if (width >= 8u)
        return v;
    shift = (8u - (off & 7u) - width) * 8u;
    mask = (width == 4u) ? 0xFFFFFFFFULL : ((width == 2u) ? 0xFFFFULL : 0xFFULL);
    return (v >> shift) & mask;
}

static uint64_t ip27_merge_be(uint64_t oldv, uint32 off, uint32 width, uint64_t val)
{
    uint32 shift;
    uint64_t mask;
    if (width >= 8u)
        return val;
    shift = (8u - (off & 7u) - width) * 8u;
    mask = ((width == 4u) ? 0xFFFFFFFFULL : ((width == 2u) ? 0xFFFFULL : 0xFFULL)) << shift;
    return (oldv & ~mask) | ((val << shift) & mask);
}

uint64_t ip27_hub_read(uint32 off, uint32 width)
{
    uint64_t v = 0ULL;
    uint32 reg = off & ~7u;
    switch (reg) {
    case HUB_PI_CPU_NUM:
        v = (uint64_t)mips_current_cpu_id();
        break;
    case HUB_PI_CALIAS_SIZE:
        v = hub.calias_size;
        break;
    case HUB_PI_RT_COUNT:
        v = ip27_rt_count_now();
        break;
    case HUB_PI_RT_COMPARE_A:
        v = hub.rt_compare_a;
        break;
    case HUB_PI_RT_COMPARE_B:
        v = hub.rt_compare_b;
        break;
    case HUB_PI_INT_PEND0:
        v = hub.int_pend0;
        break;
    case HUB_PI_INT_PEND1:
        v = hub.int_pend1;
        break;
    case HUB_PI_INT_MASK0_A:
        v = hub.int_mask0_a;
        break;
    case HUB_PI_INT_MASK1_A:
        v = hub.int_mask1_a;
        break;
    case HUB_PI_INT_MASK0_B:
        v = hub.int_mask0_b;
        break;
    case HUB_PI_INT_MASK1_B:
        v = hub.int_mask1_b;
        break;
    case HUB_PI_CC_PEND_SET_A:
        v = hub.cc_pend_a;
        break;
    case HUB_PI_CC_PEND_SET_B:
        v = hub.cc_pend_b;
        break;
    case HUB_MD_MEMORY_CONFIG:
        v = ip27_md_memcfg();
        break;
    case HUB_II_WID_ID:
        v = (uint64_t)HUB_II_WID_ID_VAL;
        break;
    case HUB_II_WSTAT:
        v = hub.ii_wstat;
        break;
    case HUB_II_WCR:
        v = hub.ii_wcr;
        break;
    case HUB_II_IBLS0:
        v = hub.ii_ibls0;
        break;
    case HUB_NI_STATUS_REV_ID:
        v = HUB_NI_STATUS_REV_VAL;
        break;
    default:
        ip27_log_miss("HUB_RD", IP27_PA_IO_BIT | (t_uint64)off, width);
        v = 0ULL;
        break;
    }
    return ip27_extract_be(v, off, width);
}

void ip27_hub_write(uint32 off, uint32 width, uint64_t val)
{
    uint32 reg = off & ~7u;
    switch (reg) {
    case HUB_PI_CALIAS_SIZE:
        hub.calias_size = ip27_merge_be(hub.calias_size, off, width, val) & 0xFFULL;
        break;
    case HUB_PI_RT_COMPARE_A:
        hub.rt_compare_a = ip27_merge_be(hub.rt_compare_a, off, width, val);
        hub.rt_irq_a = FALSE;
        ip27_eval_cpu_irq();
        ip27_schedule_rt();
        break;
    case HUB_PI_RT_COMPARE_B:
        hub.rt_compare_b = ip27_merge_be(hub.rt_compare_b, off, width, val);
        hub.rt_irq_b = FALSE;
        ip27_eval_cpu_irq();
        ip27_schedule_rt();
        break;
    case HUB_PI_INT_PEND_MOD: {
        uint64_t mval = ip27_merge_be(0ULL, off, width, val);
        if (mval & (1ULL << 8))
            hub.int_pend0 |= (1ULL << (mval & 63ULL));
        else
            hub.int_pend0 &= ~(1ULL << (mval & 63ULL));
        ip27_eval_cpu_irq();
        break;
    }
    case HUB_PI_INT_MASK0_A:
        hub.int_mask0_a = ip27_merge_be(hub.int_mask0_a, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_INT_MASK1_A:
        hub.int_mask1_a = ip27_merge_be(hub.int_mask1_a, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_INT_MASK0_B:
        hub.int_mask0_b = ip27_merge_be(hub.int_mask0_b, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_INT_MASK1_B:
        hub.int_mask1_b = ip27_merge_be(hub.int_mask1_b, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_CC_PEND_SET_A:
        hub.cc_pend_a |= ip27_merge_be(0ULL, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_CC_PEND_SET_B:
        hub.cc_pend_b |= ip27_merge_be(0ULL, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_CC_PEND_CLR_A:
        hub.cc_pend_a &= ~ip27_merge_be(0ULL, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_CC_PEND_CLR_B:
        hub.cc_pend_b &= ~ip27_merge_be(0ULL, off, width, val);
        ip27_eval_cpu_irq();
        break;
    case HUB_II_WCR:
        hub.ii_wcr = ip27_merge_be(hub.ii_wcr, off, width, val);
        break;
    case HUB_II_IBLS0:
        hub.ii_ibls0 = ip27_merge_be(hub.ii_ibls0, off, width, val);
        break;
    default:
        ip27_log_miss("HUB_WR", IP27_PA_IO_BIT | (t_uint64)off, width);
        break;
    }
}

void ip27_cpu_config_init(MIPS_CPU *c)
{
    /* [R10KUM] §4.1: R10000/R12000 big-endian Config + 64-entry TLB + MIPS IV
       IC = 3 (32 KB), DC = 3 (32 KB), SS = 4 (4 MB L2), BE=1, K0=3 */
    c->is_r3000 = FALSE;
    c->is_r10k = TRUE;
    c->is_mips4 = TRUE;
    c->cp0[CP0_CONFIG] = (3ULL << 29) | (3ULL << 26) | (4ULL << 16) |
                         (1ULL << 15) | 0x00000003ULL;
    c->cp0[CP0_RANDOM] = MIPS_R10K_TLB_ENTRIES - 1;
    c->count_hz = 100000000u; /* 200 MHz PClock / 2 */
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    t_addr want = cpu_unit.capac;
    if (want < (16u * 1024u * 1024u))
        want = MIPS_MACH_INITMEM;
    if (want > IP27_PROM_BASE)
        want = IP27_PROM_BASE; /* Clamp below 0x1FC00000 PROM window (508 MB) */
    if (ip27_ram == NULL || ip27_ram_size != want) {
        uint8 *p = (uint8 *)realloc(ip27_ram, (size_t)want);
        if (p == NULL)
            return NULL;
        ip27_ram = p;
        ip27_ram_size = want;
        memset(ip27_ram, 0, (size_t)ip27_ram_size);
    }
    if (ram_size != NULL) {
        *ram_size = (ip27_ram_size > IP27_PROM_BASE) ? IP27_PROM_BASE : ip27_ram_size;
    }
    return ip27_ram;
}

uint8 *ip27_dma_ram_ptr(t_uint64 pa, uint32 len)
{
    if (ip27_ram == NULL || pa >= (t_uint64)ip27_ram_size)
        return NULL;
    if ((t_uint64)len > (t_uint64)ip27_ram_size - pa)
        return NULL;
    return ip27_ram + pa;
}

static uint64_t be_read_mem(const uint8 *p, uint32 width)
{
    uint64_t v = 0;
    uint32 i;
    for (i = 0; i < width; i++)
        v = (v << 8) | (uint64_t)p[i];
    return v;
}

static void be_write_mem(uint8 *p, uint32 width, uint64_t val)
{
    int i;
    for (i = (int)width - 1; i >= 0; i--) {
        p[i] = (uint8)(val & 0xFFu);
        val >>= 8;
    }
}

static t_bool ip27_bus_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    t_uint64 sub = pa & IP27_PA_SUBREG_MASK;
    t_uint64 addr = pa & IP27_PA_ADDR_MASK;
    *val = 0;

    if (sub == IP27_PA_HSPEC_BIT) {
        /* [SGI-SN0] HSPEC accesses node RAM with directory bypass (same bytes). */
        if (ip27_ram != NULL && addr < (t_uint64)IP27_HSPEC_SIZE &&
            addr < (t_uint64)ip27_ram_size &&
            (t_uint64)width <= (t_uint64)ip27_ram_size - addr) {
            *val = be_read_mem(ip27_ram + addr, width);
            return TRUE;
        }
        ip27_log_miss("HSPEC_RD", pa, width);
        return TRUE;
    }

    if (sub == IP27_PA_IO_BIT) {
        if (addr >= IP27_HUB_ALIAS_BASE && addr < IP27_HUB_ALIAS_END) {
            *val = ip27_hub_read((uint32)(addr - IP27_HUB_ALIAS_BASE), width);
            return TRUE;
        }
        if (addr >= IP27_HUB_BASE && addr < IP27_HUB_END) {
            *val = ip27_hub_read((uint32)(addr - IP27_HUB_BASE), width);
            return TRUE;
        }
        if (addr >= IP27_BRIDGE_BASE && addr <= IP27_BRIDGE_END) {
            *val = (t_uint64)ip27_bridge_read((uint32)(addr - IP27_BRIDGE_BASE), width);
            return TRUE;
        }
        if (addr >= IP27_BRIDGE_ALIAS_BASE && addr <= IP27_BRIDGE_ALIAS_END) {
            *val = (t_uint64)ip27_bridge_read((uint32)(addr - IP27_BRIDGE_ALIAS_BASE), width);
            return TRUE;
        }
        ip27_log_miss("IO_RD", pa, width);
        return TRUE;
    }

    if (sub == IP27_PA_MSPEC_BIT) {
        ip27_log_miss("MSPEC_RD", pa, width);
        return TRUE;
    }

    /* Normal RAM or PROM / CALIAS */
    if (addr >= IP27_PROM_BASE && addr < IP27_PROM_BASE + IP27_PROM_SIZE)
        return ip27_prom_read((uint32)(addr - IP27_PROM_BASE), width, val);

    if (ip27_ram != NULL && addr < (t_uint64)ip27_ram_size &&
        (t_uint64)width <= (t_uint64)ip27_ram_size - addr) {
        *val = be_read_mem(ip27_ram + addr, width);
        return TRUE;
    }

    ip27_log_miss("DBE_RD", pa, width);
    return FALSE;
}

static t_bool ip27_bus_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    t_uint64 sub = pa & IP27_PA_SUBREG_MASK;
    t_uint64 addr = pa & IP27_PA_ADDR_MASK;

    if (sub == IP27_PA_HSPEC_BIT) {
        /* [SGI-SN0] HSPEC accesses node RAM with directory bypass (same bytes). */
        if (ip27_ram != NULL && addr < (t_uint64)IP27_HSPEC_SIZE &&
            addr < (t_uint64)ip27_ram_size &&
            (t_uint64)width <= (t_uint64)ip27_ram_size - addr) {
            be_write_mem(ip27_ram + addr, width, val);
            return TRUE;
        }
        ip27_log_miss("HSPEC_WR", pa, width);
        return TRUE;
    }

    if (sub == IP27_PA_IO_BIT) {
        if (addr >= IP27_HUB_ALIAS_BASE && addr < IP27_HUB_ALIAS_END) {
            ip27_hub_write((uint32)(addr - IP27_HUB_ALIAS_BASE), width, val);
            return TRUE;
        }
        if (addr >= IP27_HUB_BASE && addr < IP27_HUB_END) {
            ip27_hub_write((uint32)(addr - IP27_HUB_BASE), width, val);
            return TRUE;
        }
        if (addr >= IP27_BRIDGE_BASE && addr <= IP27_BRIDGE_END) {
            ip27_bridge_write((uint32)(addr - IP27_BRIDGE_BASE), width, (uint32)val);
            return TRUE;
        }
        if (addr >= IP27_BRIDGE_ALIAS_BASE && addr <= IP27_BRIDGE_ALIAS_END) {
            ip27_bridge_write((uint32)(addr - IP27_BRIDGE_ALIAS_BASE), width, (uint32)val);
            return TRUE;
        }
        ip27_log_miss("IO_WR", pa, width);
        return TRUE;
    }

    if (sub == IP27_PA_MSPEC_BIT) {
        ip27_log_miss("MSPEC_WR", pa, width);
        return TRUE;
    }

    if (addr >= IP27_PROM_BASE && addr < IP27_PROM_BASE + IP27_PROM_SIZE)
        return TRUE; /* ROM writes ignored */

    if (ip27_ram != NULL && addr < (t_uint64)ip27_ram_size &&
        (t_uint64)width <= (t_uint64)ip27_ram_size - addr) {
        be_write_mem(ip27_ram + addr, width, val);
        return TRUE;
    }

    ip27_log_miss("DBE_WR", pa, width);
    return FALSE;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    return ip27_bus_read(pa, width, val);
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    return ip27_bus_write(pa, width, val);
}

void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val)
{
    (void)ip27_bus_read(pa, width, val);
}

void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val)
{
    (void)ip27_bus_write(pa, width, val);
}

/* IP27 board device */

static t_stat ip27_reset(DEVICE *dptr)
{
    (void)dptr;
    ip27_hub_reset();
    ip27_bridge_reset();
    ip27_ioc3_reset();
    ip27_isp_reset(0u);
    ip27_isp_reset(1u);
    return SCPE_OK;
}

static DEBTAB ip27_deb[] = {
    { "HUB",    IP27_DBG_HUB,    "SN0 Hub PI/MD/II accesses" },
    { "BRIDGE", IP27_DBG_BRIDGE, "Bridge XIO-to-PCI accesses" },
    { "IOC3",   IP27_DBG_IOC3,   "IOC3 SuperIO accesses" },
    { "ISP",    IP27_DBG_ISP,    "QLogic ISP1040B SCSI" },
    { NULL, 0 }
};

static const char *ip27_desc(DEVICE *dptr)
{
    (void)dptr;
    return "SGI Origin 200 (IP27) SN0 Hub & Bridge ASIC";
}

DEVICE ip27_dev = {
    "IP27", &ip27_unit, NULL, NULL,
    1, 16, 64, 4, 16, 32,
    NULL, NULL, &ip27_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, ip27_deb,
    NULL, NULL, NULL, NULL, NULL, &ip27_desc
};
