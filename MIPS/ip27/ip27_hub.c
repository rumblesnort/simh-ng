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
static uint8  ip27_hspec[IP27_HSPEC_SIZE];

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
    uint64_t rt_base_ns;
} IP27_HUB_STATE;

static IP27_HUB_STATE hub;

static uint64_t ip27_now_ns(void)
{
#if defined(_WIN32)
    return (uint64_t)sim_os_msec() * 1000000ULL;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

static uint64_t ip27_rt_count_now(void)
{
    /* [SGI-SN0] PI_RT_COUNT ticks at 1.25 MHz (800 ns per tick). */
    uint64_t dt = ip27_now_ns();
    if (dt < hub.rt_base_ns)
        return 0ULL;
    return (dt - hub.rt_base_ns) / 800ULL;
}

static void ip27_eval_cpu_irq(void)
{
    t_bool a_hit = ((hub.int_pend0 & hub.int_mask0_a) != 0ULL) ||
                   ((hub.int_pend1 & hub.int_mask1_a) != 0ULL);
    t_bool b_hit = ((hub.int_pend0 & hub.int_mask0_b) != 0ULL) ||
                   ((hub.int_pend1 & hub.int_mask1_b) != 0ULL);
    if (a_hit)
        mips_irq_set(0u, CAUSE_IP2);
    else
        mips_irq_clr(0u, CAUSE_IP2);
    if (mips_ncpus > 1u) {
        if (b_hit)
            mips_irq_set(1u, CAUSE_IP2);
        else
            mips_irq_clr(1u, CAUSE_IP2);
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
    memset(&hub, 0, sizeof(hub));
    hub.rt_base_ns = ip27_now_ns();
    hub.calias_size = 1ULL; /* 8 KB default */
    hub.ii_wstat = 0ULL;
    memset(ip27_hspec, 0, sizeof(ip27_hspec));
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
    default:
        v = 0ULL;
        break;
    }
    if (width == 4u) {
        if (off & 4u)
            return v & 0xFFFFFFFFULL;
        return (v >> 32) & 0xFFFFFFFFULL;
    }
    return v;
}

void ip27_hub_write(uint32 off, uint32 width, uint64_t val)
{
    uint32 reg = off & ~7u;
    (void)width;
    switch (reg) {
    case HUB_PI_CALIAS_SIZE:
        hub.calias_size = val & 0xFFULL;
        break;
    case HUB_PI_RT_COMPARE_A:
        hub.rt_compare_a = val;
        break;
    case HUB_PI_RT_COMPARE_B:
        hub.rt_compare_b = val;
        break;
    case HUB_PI_INT_PEND_MOD:
        if (val & (1ULL << 8))
            hub.int_pend0 |= (1ULL << (val & 63ULL));
        else
            hub.int_pend0 &= ~(1ULL << (val & 63ULL));
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_INT_MASK0_A:
        hub.int_mask0_a = val;
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_INT_MASK1_A:
        hub.int_mask1_a = val;
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_INT_MASK0_B:
        hub.int_mask0_b = val;
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_INT_MASK1_B:
        hub.int_mask1_b = val;
        ip27_eval_cpu_irq();
        break;
    case HUB_PI_CC_PEND_SET_A:
        hub.cc_pend_a |= val;
        break;
    case HUB_PI_CC_PEND_SET_B:
        hub.cc_pend_b |= val;
        break;
    case HUB_PI_CC_PEND_CLR_A:
        hub.cc_pend_a &= ~val;
        break;
    case HUB_PI_CC_PEND_CLR_B:
        hub.cc_pend_b &= ~val;
        break;
    case HUB_II_WCR:
        hub.ii_wcr = val;
        break;
    case HUB_II_IBLS0:
        hub.ii_ibls0 = val;
        break;
    default:
        break;
    }
}

void ip27_cpu_config_init(MIPS_CPU *c)
{
    /* [R10KUM] §4.1: R10000/R12000 big-endian Config + 64-entry TLB + MIPS IV */
    c->is_r3000 = FALSE;
    c->is_r10k = TRUE;
    c->is_mips4 = TRUE;
    c->cp0[CP0_CONFIG] = 0x00008003ULL | (1ULL << 15); /* BE=1, K0=3 (cacheable) */
    c->cp0[CP0_RANDOM] = MIPS_R10K_TLB_ENTRIES - 1;
    c->count_hz = 100000000u; /* 200 MHz PClock / 2 */
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    t_addr want = cpu_unit.capac;
    if (want < (16u * 1024u * 1024u))
        want = MIPS_MACH_INITMEM;
    if (ip27_ram == NULL || ip27_ram_size != want) {
        uint8 *p = (uint8 *)realloc(ip27_ram, (size_t)want);
        if (p == NULL)
            return NULL;
        ip27_ram = p;
        ip27_ram_size = want;
        memset(ip27_ram, 0, (size_t)ip27_ram_size);
    }
    if (ram_size != NULL) {
        /* Cap the direct RAM fast-path below the 0x1FC00000 PROM window so
           MIPS core ifetch/loads at KSEG1 0xBFC00000 always route through
           ip27_bus_read() -> ip27_prom_read(). MD_MEMORY_CONFIG & DMA still
           report and access the full configured ip27_ram_size (e.g. 512 MB). */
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
        if (addr <= (t_uint64)IP27_HSPEC_SIZE && width <= (t_uint64)IP27_HSPEC_SIZE - addr) {
            *val = be_read_mem(ip27_hspec + addr, width);
            return TRUE;
        }
        return TRUE;
    }

    if (sub == IP27_PA_IO_BIT) {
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
        return TRUE;
    }

    if (sub == IP27_PA_MSPEC_BIT)
        return TRUE;

    /* Normal RAM or PROM / CALIAS */
    if (addr >= IP27_PROM_BASE && addr < IP27_PROM_BASE + IP27_PROM_SIZE)
        return ip27_prom_read((uint32)(addr - IP27_PROM_BASE), width, val);

    if (ip27_ram != NULL && addr < (t_uint64)ip27_ram_size &&
        (t_uint64)width <= (t_uint64)ip27_ram_size - addr) {
        *val = be_read_mem(ip27_ram + addr, width);
        return TRUE;
    }

    return FALSE;
}

static t_bool ip27_bus_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    t_uint64 sub = pa & IP27_PA_SUBREG_MASK;
    t_uint64 addr = pa & IP27_PA_ADDR_MASK;

    if (sub == IP27_PA_HSPEC_BIT) {
        if (addr <= (t_uint64)IP27_HSPEC_SIZE && width <= (t_uint64)IP27_HSPEC_SIZE - addr) {
            be_write_mem(ip27_hspec + addr, width, val);
            return TRUE;
        }
        return TRUE;
    }

    if (sub == IP27_PA_IO_BIT) {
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
        return TRUE;
    }

    if (sub == IP27_PA_MSPEC_BIT)
        return TRUE;

    if (addr >= IP27_PROM_BASE && addr < IP27_PROM_BASE + IP27_PROM_SIZE)
        return TRUE; /* ROM writes ignored */

    if (ip27_ram != NULL && addr < (t_uint64)ip27_ram_size &&
        (t_uint64)width <= (t_uint64)ip27_ram_size - addr) {
        be_write_mem(ip27_ram + addr, width, val);
        return TRUE;
    }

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
static UNIT ip27_unit = { UDATA(NULL, 0, 0) };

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
