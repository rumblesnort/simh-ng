/* netrat1_io.c: Sun Netra t1 Model 100/105 physical bus, Sabre/Simba PCI,
                 EBus2, M48T59 NVRAM/RTC, SAB82532 serial, LOMlite (SUNW,lom),
                 dual HME (hme0/hme1), dual SYM53C875 (glm0/glm1), and MSER.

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
     [NETRAT1UG]   Sun Netra t1 Model 100/105 Server User's Guide (806-1305)
     [LOMLITE]     Sun Netra t1 Lights Out Management (LOMlite) Administration Guide
     [OPENBSD-LOM] OpenBSD sparc64 lom(4) factual idx/data register reference (no code copied)
     [PCIO]        STP2003QFP PCI Input Output Controller (PCIO) User's Manual
     [M48T59]      STMicroelectronics M48T59 Timekeeper SRAM Data Sheet
     [SAB82532]    Siemens SAB 82532 Dual ESCC User's Manual
     [SYM53C875]   Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual
*/

#include "netrat1_defs.h"
#include "sparc_hostfs.h"
#include "sparc_jit.h"
#include "sim_tmxr.h"
#include "simh_blkio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ==================== ROM / PROM Backing Store ==================== */

static uint8 netrat1_prom[U5_PROM_SIZE];
static t_bool netrat1_prom_loaded = FALSE;

static void netrat1_prom_ensure_size(void)
{
    if (!netrat1_prom_loaded)
        memset(netrat1_prom, 0, sizeof(netrat1_prom));
}

void ultra5_prom_patch_u32(uint32 off, uint32 val)
{
    if (off + 4u > U5_PROM_SIZE)
        return;
    netrat1_prom[off + 0u] = (uint8)((val >> 24) & 0xFFu);
    netrat1_prom[off + 1u] = (uint8)((val >> 16) & 0xFFu);
    netrat1_prom[off + 2u] = (uint8)((val >>  8) & 0xFFu);
    netrat1_prom[off + 3u] = (uint8)(val & 0xFFu);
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
    return ((uint32)netrat1_prom[off + 0u] << 24) |
           ((uint32)netrat1_prom[off + 1u] << 16) |
           ((uint32)netrat1_prom[off + 2u] <<  8) |
           ((uint32)netrat1_prom[off + 3u]);
}

void ultra5_prom_write_bytes(uint32 off, const void *src, uint32 len)
{
    if (!src || off >= U5_PROM_SIZE || len > U5_PROM_SIZE - off)
        return;
    memcpy(netrat1_prom + off, src, len);
}

void ultra5_prom_zero_scratch(void)
{
    if (U5_PROM_SCRATCH_OFF < U5_PROM_SIZE)
        memset(netrat1_prom + U5_PROM_SCRATCH_OFF, 0, U5_PROM_SIZE - U5_PROM_SCRATCH_OFF);
}

/* ==================== Shared IOMMU / IMR / ICR State ==================== */

SPARC_PSYCHO_BUS netrat1_bus;

/* ==================== M48T59 NVRAM / IDPROM / RTC ==================== */

#define M48T59_SIZE 8192u
static uint8 netrat1_nvram[M48T59_SIZE];
static t_bool netrat1_nvram_inited = FALSE;
static time_t netrat1_rtc_boot_epoch = 0;

static uint8 to_bcd(int v)
{
    if (v < 0) v = 0;
    if (v > 99) v = 99;
    return (uint8)(((v / 10) << 4) | (v % 10));
}

static void netrat1_nvram_init(void)
{
    uint8 csum = 0u;
    uint32 i;
    if (netrat1_nvram_inited)
        return;
    memset(netrat1_nvram, 0, sizeof(netrat1_nvram));
    netrat1_rtc_boot_epoch = time(NULL);
    if (netrat1_rtc_boot_epoch <= 0)
        netrat1_rtc_boot_epoch = (time_t)946684800;
    /* [M48T59] sun4u IDPROM at 0x1FD8..0x1FF7 */
    netrat1_nvram[0x1FD8] = 0x01u;
    netrat1_nvram[0x1FD9] = 0x80u;
    netrat1_nvram[0x1FDA] = 0x08u;
    netrat1_nvram[0x1FDB] = 0x00u;
    netrat1_nvram[0x1FDC] = 0x20u;
    netrat1_nvram[0x1FDD] = 0xAAu;
    netrat1_nvram[0x1FDE] = 0x55u;
    netrat1_nvram[0x1FDF] = SPARC_MACH_IDPROM_MAC5;
    netrat1_nvram[0x1FE4] = 0xAAu;
    netrat1_nvram[0x1FE5] = 0x55u;
    netrat1_nvram[0x1FE6] = SPARC_MACH_IDPROM_MAC5;
    for (i = 0u; i < 15u; i++)
        csum ^= netrat1_nvram[0x1FD8u + i];
    netrat1_nvram[0x1FE7] = csum;
    netrat1_nvram_inited = TRUE;
}

void ultra5_get_nvram_mac(uint8 mac_out[6])
{
    uint32 i;
    netrat1_nvram_init();
    for (i = 0u; i < 6u; i++)
        mac_out[i] = netrat1_nvram[0x1FDAu + i];
}

uint32 ultra5_get_hostid(void)
{
    netrat1_nvram_init();
    return ((uint32)netrat1_nvram[0x1FD9] << 24) |
           ((uint32)netrat1_nvram[0x1FE4] << 16) |
           ((uint32)netrat1_nvram[0x1FE5] <<  8) |
           ((uint32)netrat1_nvram[0x1FE6]);
}

static uint8 netrat1_rtc_read_byte(uint32 off)
{
    netrat1_nvram_init();
    off &= (M48T59_SIZE - 1u);
    if (off >= 0x1FF9u) {
        time_t now = netrat1_rtc_boot_epoch + (time_t)(sparc_cpu.tick / (t_uint64)sparc_cpu_clock_hz);
        struct tm tm_val;
#if defined(_WIN32)
        struct tm *tmp = gmtime(&now);
        if (!tmp) return 0u;
        tm_val = *tmp;
#else
        if (gmtime_r(&now, &tm_val) == NULL)
            return 0u;
#endif
        switch (off) {
        case 0x1FF9u: return to_bcd(tm_val.tm_sec);
        case 0x1FFAu: return to_bcd(tm_val.tm_min);
        case 0x1FFBu: return to_bcd(tm_val.tm_hour);
        case 0x1FFCu: return (uint8)(tm_val.tm_wday + 1);
        case 0x1FFDu: return to_bcd(tm_val.tm_mday);
        case 0x1FFEu: return to_bcd(tm_val.tm_mon + 1);
        case 0x1FFFu: return to_bcd((tm_val.tm_year >= 68) ? (tm_val.tm_year - 68) : 0);
        default: break;
        }
    }
    return netrat1_nvram[off];
}

static void netrat1_rtc_write_byte(uint32 off, uint8 val)
{
    netrat1_nvram_init();
    off &= (M48T59_SIZE - 1u);
    if (off >= 0x1FD8u && off <= 0x1FE7u)
        return;
    netrat1_nvram[off] = val;
}

/* ==================== SAB82532 Dual Serial (LOM A/ttya, ttyb) ==================== */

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
} NETRAT1_SE_CH;

static NETRAT1_SE_CH netrat1_se[2] = {
    { {0}, 0u, 0u, 0xFFu, 0xFFu, 0u, 0u, {0}, FALSE },
    { {0}, 0u, 0u, 0xFFu, 0xFFu, 0u, 0u, {0}, FALSE }
};

static void netrat1_se_update_irq(void)
{
    uint32 c;
    t_bool assert_irq = FALSE;
    for (c = 0u; c < 2u; c++) {
        if ((netrat1_se[c].isr0 & ~netrat1_se[c].imr0) ||
            (netrat1_se[c].isr1 & ~netrat1_se[c].imr1))
            assert_irq = TRUE;
    }
    ultra5_set_irq(NETRAT1_INO_SE, assert_irq);
}

static t_bool netrat1_se_push_rx(uint32 ch, uint8 c)
{
    NETRAT1_SE_CH *s = &netrat1_se[ch & 1u];
    uint32 next = (s->rx_head + 1u) % SE_RX_SIZE;
    if (next != s->rx_tail) {
        s->rx_buf[s->rx_head] = c;
        s->rx_head = next;
        s->isr0 |= 0x80u;
        netrat1_se_update_irq();
        return TRUE;
    }
    return FALSE;
}

void ultra5_se_inject_rx(uint8 c)
{
    t_bool wake;
    if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
        sparc_io_lock();
        wake = netrat1_se_push_rx(0u, c);
        sparc_io_unlock();
    } else {
        wake = netrat1_se_push_rx(0u, c);
    }
    if (wake)
        sparc_vcpu_wake(&sparc_cpu);
}

void ultra5_kbd_event(uint8 sun_code, t_bool down)
{
    (void)sun_code; (void)down;
}

void ultra5_mse_event(int32 dx, int32 dy, uint8 buttons)
{
    (void)dx; (void)dy; (void)buttons;
}

static t_stat se_svc(UNIT *uptr)
{
    int32 c = sim_poll_kbd();
    if (c >= SCPE_KFLAG) {
        uint8 ch = (uint8)(c & 0xFF);
        if (!netrat1_lom_filter_rx(ch))
            ultra5_se_inject_rx(ch);
    }
    sim_activate_after_abs(uptr, 5000u);
    return SCPE_OK;
}

static uint8 netrat1_se_pop_rx(uint32 ch)
{
    NETRAT1_SE_CH *s = &netrat1_se[ch & 1u];
    uint8 v = 0u;
    if (s->rx_tail != s->rx_head) {
        v = s->rx_buf[s->rx_tail];
        s->rx_tail = (s->rx_tail + 1u) % SE_RX_SIZE;
    }
    if (s->rx_tail == s->rx_head) {
        s->isr0 &= ~0x81u;
        netrat1_se_update_irq();
    }
    return v;
}

static uint32 netrat1_se_rx_count(const NETRAT1_SE_CH *s)
{
    return (s->rx_head + SE_RX_SIZE - s->rx_tail) % SE_RX_SIZE;
}

static uint8 netrat1_se_read_byte(uint32 off)
{
    uint32 ch = (off >= 0x40u) ? 1u : 0u;
    uint32 reg = off & 0x3Fu;
    NETRAT1_SE_CH *s = &netrat1_se[ch];
    t_bool rfdf_pair = (s->regs[0x28u] & 0x10u) != 0u;
    uint32 cnt = netrat1_se_rx_count(s);

    if (reg < 0x20u) {
        if (ch == 0u && rfdf_pair) {
            if (!s->rx_status_phase) {
                uint8 v = netrat1_se_pop_rx(ch);
                s->rx_status_phase = TRUE;
                return v;
            }
            s->rx_status_phase = FALSE;
            return 0x00u;
        }
        return (ch == 0u) ? netrat1_se_pop_rx(ch) : 0u;
    }
    switch (reg) {
    case 0x20u:
        return (uint8)(0x42u | ((ch == 0u && (cnt > 0u || s->rx_status_phase)) ? 0x20u : 0x00u));
    case 0x2Au:
        if (ch == 0u) {
            uint32 n = rfdf_pair ? (cnt * 2u + (s->rx_status_phase ? 1u : 0u)) : cnt;
            if (n >= 32u) n = 30u;
            return (uint8)(n & 0x1Fu);
        }
        return 0u;
    case 0x34u: return 0x02u;
    case 0x38u: {
        uint8 gis = 0u;
        if (netrat1_se[1].isr0 & ~netrat1_se[1].imr0) gis |= 0x01u;
        if (netrat1_se[1].isr1 & ~netrat1_se[1].imr1) gis |= 0x02u;
        if (netrat1_se[0].isr0 & ~netrat1_se[0].imr0) gis |= 0x04u;
        if (netrat1_se[0].isr1 & ~netrat1_se[0].imr1) gis |= 0x08u;
        return gis;
    }
    case 0x3Au: { uint8 v = s->isr0; s->isr0 = 0u; netrat1_se_update_irq(); return v; }
    case 0x3Bu: { uint8 v = s->isr1; s->isr1 = 0u; netrat1_se_update_irq(); return v; }
    case 0x3Cu: return (uint8)(netrat1_se[0].regs[0x3Cu] & ~0x0Cu);
    default:    return s->regs[reg];
    }
}

static void netrat1_se_write_byte(uint32 off, uint8 val)
{
    uint32 ch = (off >= 0x40u) ? 1u : 0u;
    uint32 reg = off & 0x3Fu;
    NETRAT1_SE_CH *s = &netrat1_se[ch];
    if (reg < 0x20u) {
        if (ch == 0u) {
            sim_putchar((int32)val);
            fflush(stdout);
        }
        return;
    }
    s->regs[reg] = val;
    if (reg == 0x20u) {
        if (val & 0x80u) {
            s->rx_status_phase = FALSE;
            if (ch == 0u && netrat1_se_rx_count(s) > 0u)
                s->isr0 |= 0x80u;
        }
        if (val & 0x40u) {
            if (ch == 0u) {
                s->rx_head = s->rx_tail = 0u;
                s->rx_status_phase = FALSE;
            }
            s->isr0 &= ~0x83u;
        }
        if (val & 0x08u) s->isr1 |= 0x21u;
        if (val & 0x01u) s->isr1 |= 0x01u;
        netrat1_se_update_irq();
        return;
    }
    if (reg == 0x35u) {
        if (ch == 0u) {
            sim_putchar((int32)val);
            fflush(stdout);
        }
        s->isr1 |= 0x20u;
        netrat1_se_update_irq();
        return;
    }
    if (reg == 0x3Au) { s->imr0 = val; netrat1_se_update_irq(); return; }
    if (reg == 0x3Bu) {
        uint8 prev = s->imr1;
        s->imr1 = val;
        if ((prev & 0x01u) && !(val & 0x01u))
            s->isr1 |= 0x01u;
        netrat1_se_update_irq();
        return;
    }
    if (reg == 0x3Cu) { netrat1_se[0].regs[0x3Cu] = val; return; }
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
    NT_PCI_EBUS = 0,
    NT_PCI_HME0,
    NT_PCI_HME1,
    NT_PCI_GLM0,
    NT_PCI_GLM1,
    NT_PCI_MSER,
    NT_PCI_COUNT
};

static SPARC_PSYCHO_PCI_FN netrat1_pci_fn[NT_PCI_COUNT];
static uint32 netrat1_ebus_bar0 = NETRAT1_EBUS_BAR0_BASE;
static uint32 netrat1_ebus_bar1 = NETRAT1_EBUS_BAR1_BASE;
static uint32 netrat1_hme0_bar0 = NETRAT1_HME0_BAR0_BASE;
static uint32 netrat1_hme1_bar0 = NETRAT1_HME1_BAR0_BASE;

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

static void netrat1_sync_glm_bars(void)
{
    uint32 bar0, bar1, bar2;
    uint8 cmd;

    bar0 = sparc_psycho_cfg_rd(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x10u, 4u);
    bar1 = sparc_psycho_cfg_rd(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x14u, 4u) & ~0xFu;
    bar2 = sparc_psycho_cfg_rd(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x18u, 4u) & ~0xFu;
    cmd  = netrat1_pci_fn[NT_PCI_GLM0].cfg[0x04u];
    ultra5_glm_set_bars(0u, bar0, bar1, bar2, cmd);

    bar0 = sparc_psycho_cfg_rd(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x10u, 4u);
    bar1 = sparc_psycho_cfg_rd(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x14u, 4u) & ~0xFu;
    bar2 = sparc_psycho_cfg_rd(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x18u, 4u) & ~0xFu;
    cmd  = netrat1_pci_fn[NT_PCI_GLM1].cfg[0x04u];
    ultra5_glm_set_bars(1u, bar0, bar1, bar2, cmd);
}

uint32 netrat1_glm_get_bar0(uint32 ch)
{
    uint32 b0 = 0u;
    ultra5_glm_get_bars(ch, &b0, NULL, NULL);
    return b0;
}

uint32 netrat1_glm_get_bar1(uint32 ch)
{
    uint32 b1 = 0u;
    ultra5_glm_get_bars(ch, NULL, &b1, NULL);
    return b1;
}

uint32 netrat1_glm_get_bar2(uint32 ch)
{
    uint32 b2 = 0u;
    ultra5_glm_get_bars(ch, NULL, NULL, &b2);
    return b2;
}

void ultra5_pci_reinit_cfg(void)
{
    uint32 i;
    for (i = 0u; i < NT_PCI_COUNT; i++)
        memset(&netrat1_pci_fn[i], 0, sizeof(netrat1_pci_fn[i]));

    ultra5_hme_set_ino(0u, NETRAT1_INO_HME0);
    ultra5_hme_set_ino(1u, NETRAT1_INO_HME1);

    /* 1:1.0 EBus2 (108e:1000) */
    cfg_set16(netrat1_pci_fn[NT_PCI_EBUS].cfg, 0x00u, U5_PCI_VID_SUN);
    cfg_set16(netrat1_pci_fn[NT_PCI_EBUS].cfg, 0x02u, U5_PCI_DID_EBUS2);
    cfg_set16(netrat1_pci_fn[NT_PCI_EBUS].cfg, 0x04u, 0x0007u);
    cfg_set32(netrat1_pci_fn[NT_PCI_EBUS].cfg, 0x08u, 0x06800001u);
    netrat1_pci_fn[NT_PCI_EBUS].cfg[0x0Eu] = 0x80u;
    cfg_set32(netrat1_pci_fn[NT_PCI_EBUS].cfg, 0x10u, netrat1_ebus_bar0);
    cfg_set32(netrat1_pci_fn[NT_PCI_EBUS].cfg, 0x14u, netrat1_ebus_bar1);
    netrat1_pci_fn[NT_PCI_EBUS].bar_mask[0] = 0xFF000000ULL;
    netrat1_pci_fn[NT_PCI_EBUS].bar_mask[1] = 0xFF000000ULL;

    /* 1:1.1 HME0 (108e:1001) */
    cfg_set16(netrat1_pci_fn[NT_PCI_HME0].cfg, 0x00u, U5_PCI_VID_SUN);
    cfg_set16(netrat1_pci_fn[NT_PCI_HME0].cfg, 0x02u, U5_PCI_DID_HME);
    cfg_set16(netrat1_pci_fn[NT_PCI_HME0].cfg, 0x04u, 0x0006u);
    cfg_set32(netrat1_pci_fn[NT_PCI_HME0].cfg, 0x08u, 0x02000001u);
    cfg_set32(netrat1_pci_fn[NT_PCI_HME0].cfg, 0x10u, netrat1_hme0_bar0);
    netrat1_pci_fn[NT_PCI_HME0].bar_mask[0] = 0xFFFF8000ULL;
    netrat1_pci_fn[NT_PCI_HME0].cfg[0x3Cu] = (uint8)NETRAT1_INO_HME0;
    netrat1_pci_fn[NT_PCI_HME0].cfg[0x3Du] = 0x01u;

    /* 1:4.0 HME1 (108e:1001) */
    cfg_set16(netrat1_pci_fn[NT_PCI_HME1].cfg, 0x00u, U5_PCI_VID_SUN);
    cfg_set16(netrat1_pci_fn[NT_PCI_HME1].cfg, 0x02u, U5_PCI_DID_HME);
    cfg_set16(netrat1_pci_fn[NT_PCI_HME1].cfg, 0x04u, 0x0006u);
    cfg_set32(netrat1_pci_fn[NT_PCI_HME1].cfg, 0x08u, 0x02000001u);
    cfg_set32(netrat1_pci_fn[NT_PCI_HME1].cfg, 0x10u, netrat1_hme1_bar0);
    netrat1_pci_fn[NT_PCI_HME1].bar_mask[0] = 0xFFFF8000ULL;
    netrat1_pci_fn[NT_PCI_HME1].cfg[0x3Cu] = (uint8)NETRAT1_INO_HME1;
    netrat1_pci_fn[NT_PCI_HME1].cfg[0x3Du] = 0x01u;

    /* 1:2.0 Onboard SYM53C875 #0 (glm0: front SCA bays) */
    cfg_set16(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x00u, U5_PCI_VID_SYMBIOS);
    cfg_set16(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x02u, U5_PCI_DID_53C875);
    cfg_set16(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x04u, 0x0007u);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x08u, 0x01000004u);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x10u, NETRAT1_GLM0_IO_BASE | 1u);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x14u, NETRAT1_GLM0_MEM_BASE);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM0].cfg, 0x18u, NETRAT1_GLM0_RAM_BASE);
    netrat1_pci_fn[NT_PCI_GLM0].bar_mask[0] = 0xFFFFFF01ULL;
    netrat1_pci_fn[NT_PCI_GLM0].bar_mask[1] = 0xFFFFFF00ULL;
    netrat1_pci_fn[NT_PCI_GLM0].bar_mask[2] = 0xFFFFF000ULL;
    netrat1_pci_fn[NT_PCI_GLM0].cfg[0x3Cu] = (uint8)ultra5_glm_get_ino(0u);
    netrat1_pci_fn[NT_PCI_GLM0].cfg[0x3Du] = 0x01u;

    /* 1:3.0 Onboard SYM53C875 #1 (glm1: external UltraSCSI) */
    cfg_set16(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x00u, U5_PCI_VID_SYMBIOS);
    cfg_set16(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x02u, U5_PCI_DID_53C875);
    cfg_set16(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x04u, 0x0007u);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x08u, 0x01000004u);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x10u, NETRAT1_GLM1_IO_BASE | 1u);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x14u, NETRAT1_GLM1_MEM_BASE);
    cfg_set32(netrat1_pci_fn[NT_PCI_GLM1].cfg, 0x18u, NETRAT1_GLM1_RAM_BASE);
    netrat1_pci_fn[NT_PCI_GLM1].bar_mask[0] = 0xFFFFFF01ULL;
    netrat1_pci_fn[NT_PCI_GLM1].bar_mask[1] = 0xFFFFFF00ULL;
    netrat1_pci_fn[NT_PCI_GLM1].bar_mask[2] = 0xFFFFF000ULL;
    netrat1_pci_fn[NT_PCI_GLM1].cfg[0x3Cu] = (uint8)ultra5_glm_get_ino(1u);
    netrat1_pci_fn[NT_PCI_GLM1].cfg[0x3Du] = 0x01u;

    /* Optional MSER expansion card */
    if (ultra5_mser_is_enabled()) {
        uint32 b0 = 0u, b1 = 0u;
        ultra5_mser_get_bars(&b0, &b1);
        cfg_set16(netrat1_pci_fn[NT_PCI_MSER].cfg, 0x00u, U5_PCI_VID_OXFORD);
        cfg_set16(netrat1_pci_fn[NT_PCI_MSER].cfg, 0x02u, U5_PCI_DID_OX954);
        cfg_set16(netrat1_pci_fn[NT_PCI_MSER].cfg, 0x04u, 0x0001u);
        cfg_set32(netrat1_pci_fn[NT_PCI_MSER].cfg, 0x08u, 0x07000201u);
        cfg_set32(netrat1_pci_fn[NT_PCI_MSER].cfg, 0x10u, b0 | 1u);
        cfg_set32(netrat1_pci_fn[NT_PCI_MSER].cfg, 0x14u, b1 | 1u);
        netrat1_pci_fn[NT_PCI_MSER].bar_mask[0] = 0xFFFFFFE1ULL;
        netrat1_pci_fn[NT_PCI_MSER].bar_mask[1] = 0xFFFFFFE1ULL;
        netrat1_pci_fn[NT_PCI_MSER].cfg[0x3Cu] = (uint8)ultra5_mser_get_ino();
        netrat1_pci_fn[NT_PCI_MSER].cfg[0x3Du] = 0x01u;
    }

    netrat1_sync_glm_bars();
}

static SPARC_PSYCHO_PCI_FN *netrat1_cfg_lookup(uint32 bus, uint32 dev, uint32 fn)
{
    uint32 mb = 0u, md = 0u;
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_EBUS_HME0 && fn == 0u)
        return &netrat1_pci_fn[NT_PCI_EBUS];
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_EBUS_HME0 && fn == 1u)
        return &netrat1_pci_fn[NT_PCI_HME0];
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_HME1 && fn == 0u)
        return &netrat1_pci_fn[NT_PCI_HME1];
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_GLM0 && fn == 0u)
        return ultra5_glm_is_enabled() ? &netrat1_pci_fn[NT_PCI_GLM0] : NULL;
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_GLM1 && fn == 0u)
        return ultra5_glm_is_enabled() ? &netrat1_pci_fn[NT_PCI_GLM1] : NULL;
    if (ultra5_mser_is_enabled()) {
        ultra5_mser_get_slot(&mb, &md);
        if (bus == mb && dev == md && fn == 0u)
            return &netrat1_pci_fn[NT_PCI_MSER];
    }
    return NULL;
}

static t_uint64 netrat1_pci_cfg_read(uint32 off, uint32 size)
{
    uint32 bus = (off >> 16) & 0xFFu;
    uint32 dev = (off >> 11) & 0x1Fu;
    uint32 fn  = (off >> 8) & 0x07u;
    uint32 reg = off & 0xFFu;
    SPARC_PSYCHO_PCI_FN *pfn;
    uint32 v = 0u, i;

    /* Root Sabre host bridge (0:0.0) */
    if (bus == 0u && dev == 0u && fn == 0u) {
        static const uint8 host_cfg[16] = {
            0x8Eu, 0x10u, 0x00u, 0xA0u, 0x06u, 0x00u, 0x00u, 0x00u,
            0x01u, 0x00u, 0x00u, 0x06u, 0x00u, 0x00u, 0x00u, 0x00u
        };
        if (reg < 16u) {
            for (i = 0u; i < size && reg + i < 16u; i++)
                v = (v << 8) | (uint32)host_cfg[reg + i];
            return (t_uint64)v;
        }
        return 0ULL;
    }

    pfn = netrat1_cfg_lookup(bus, dev, fn);
    if (!pfn) {
        return (size == 1u) ? 0xFFULL :
               (size == 2u) ? 0xFFFFULL : 0xFFFFFFFFULL;
    }
    for (i = 0u; i < size && (reg + i) < 256u; i++)
        v = (v << 8) | (uint32)pfn->cfg[reg + i];
    return (t_uint64)v;
}

static void netrat1_pci_cfg_write(uint32 off, uint32 size, t_uint64 val)
{
    uint32 bus = (off >> 16) & 0xFFu;
    uint32 dev = (off >> 11) & 0x1Fu;
    uint32 fn  = (off >> 8) & 0x07u;
    uint32 reg = off & 0xFFu;
    SPARC_PSYCHO_PCI_FN *pfn = netrat1_cfg_lookup(bus, dev, fn);
    t_bool bar_changed = FALSE;
    uint32 i;

    if (!pfn)
        return;

    if (reg >= 0x10u && reg < 0x28u && size == 4u) {
        uint32 le_val = (((uint32)val & 0x000000FFu) << 24) |
                        (((uint32)val & 0x0000FF00u) <<  8) |
                        (((uint32)val & 0x00FF0000u) >>  8) |
                        (((uint32)val & 0xFF000000u) >> 24);
        sparc_psycho_cfg_wr_bar(pfn, reg, size, le_val, &bar_changed);
        if (bar_changed) {
            if (pfn == &netrat1_pci_fn[NT_PCI_EBUS]) {
                netrat1_ebus_bar0 = sparc_psycho_cfg_rd(pfn->cfg, 0x10u, 4u) & ~0xFu;
                netrat1_ebus_bar1 = sparc_psycho_cfg_rd(pfn->cfg, 0x14u, 4u) & ~0xFu;
            } else if (pfn == &netrat1_pci_fn[NT_PCI_HME0]) {
                netrat1_hme0_bar0 = sparc_psycho_cfg_rd(pfn->cfg, 0x10u, 4u) & ~0xFu;
            } else if (pfn == &netrat1_pci_fn[NT_PCI_HME1]) {
                netrat1_hme1_bar0 = sparc_psycho_cfg_rd(pfn->cfg, 0x10u, 4u) & ~0xFu;
            } else if (pfn == &netrat1_pci_fn[NT_PCI_GLM0] || pfn == &netrat1_pci_fn[NT_PCI_GLM1]) {
                netrat1_sync_glm_bars();
            } else if (pfn == &netrat1_pci_fn[NT_PCI_MSER]) {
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
    if (pfn == &netrat1_pci_fn[NT_PCI_GLM0] || pfn == &netrat1_pci_fn[NT_PCI_GLM1])
        netrat1_sync_glm_bars();
}

/* ==================== Board Physical Address Dispatch ==================== */

static t_bool netrat1_ebus_mem_read(uint32 off, uint32 size, t_uint64 *val)
{
    uint32 i;
    t_uint64 v = 0ULL;
    if (off >= 0x400000u && off < 0x400100u) {
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)netrat1_se_read_byte((off - 0x400000u) + i);
        *val = v;
        return TRUE;
    }
    if (off >= NETRAT1_EBUS_LOM_OFF && off < NETRAT1_EBUS_LOM_OFF + NETRAT1_EBUS_LOM_SIZE) {
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)netrat1_lom_read((off - NETRAT1_EBUS_LOM_OFF) + i);
        *val = v;
        return TRUE;
    }
    if (off < M48T59_SIZE) {
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)netrat1_rtc_read_byte(off + i);
        *val = v;
        return TRUE;
    }
    *val = 0ULL;
    return TRUE;
}

static t_bool netrat1_ebus_mem_write(uint32 off, uint32 size, t_uint64 val)
{
    uint32 i;
    if (off >= 0x400000u && off < 0x400100u) {
        for (i = 0u; i < size; i++) {
            uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
            netrat1_se_write_byte((off - 0x400000u) + i, b);
        }
        return TRUE;
    }
    if (off >= NETRAT1_EBUS_LOM_OFF && off < NETRAT1_EBUS_LOM_OFF + NETRAT1_EBUS_LOM_SIZE) {
        for (i = 0u; i < size; i++) {
            uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
            netrat1_lom_write((off - NETRAT1_EBUS_LOM_OFF) + i, b);
        }
        return TRUE;
    }
    if (off < M48T59_SIZE) {
        for (i = 0u; i < size; i++) {
            uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
            netrat1_rtc_write_byte(off + i, b);
        }
        return TRUE;
    }
    return TRUE;
}

static t_bool netrat1_mmio_read(t_uint64 pa, uint32 size, t_uint64 *val)
{
    uint32 i;
    t_uint64 v = 0ULL;

    if (pa >= U5_PHYS_PROM && pa <= U5_PHYS_PROM_END) {
        uint32 off = (uint32)(pa - U5_PHYS_PROM);
        if (off + size > U5_PROM_SIZE)
            return FALSE;
        netrat1_prom_ensure_size();
        for (i = 0u; i < size; i++)
            v = (v << 8) | (t_uint64)netrat1_prom[off + i];
        *val = v;
        return TRUE;
    }
    if (pa >= SPARC_HOSTFS_PA && pa < SPARC_HOSTFS_PA + SPARC_HOSTFS_SIZE) {
        *val = sparc_hostfs_read((uint32)(pa - SPARC_HOSTFS_PA), size);
        return TRUE;
    }
    if (pa >= 0x1FFF1400000ULL && pa < 0x1FFF1400100ULL)
        return netrat1_ebus_mem_read(0x400000u + (uint32)(pa - 0x1FFF1400000ULL), size, val);
    if (pa >= PSYCHO_PHYS_PBM_BASE && pa <= PSYCHO_PHYS_PBM_END) {
        *val = sparc_psycho_pbm_read(&netrat1_bus.ctrl[0],
                                     (uint32)(pa - PSYCHO_PHYS_PBM_BASE), size);
        return TRUE;
    }
    if (pa >= PSYCHO_PHYS_PCI_CFG && pa <= PSYCHO_PHYS_PCI_CFG_END) {
        *val = netrat1_pci_cfg_read((uint32)(pa - PSYCHO_PHYS_PCI_CFG), size);
        return TRUE;
    }
    if (pa >= PSYCHO_PHYS_PBMA_IO && pa <= PSYCHO_PHYS_PBMB_IO_END) {
        uint32 port = (uint32)(pa - PSYCHO_PHYS_PBMA_IO);
        if (ultra5_glm_io_read(port, size, val))
            return TRUE;
        if (ultra5_mser_io_read(port, size, val))
            return TRUE;
        *val = 0xFFFFFFFFULL;
        return TRUE;
    }
    if (pa >= PSYCHO_PHYS_PBMA_MEM && pa <= PSYCHO_PHYS_PBMB_MEM_END) {
        uint32 maddr = (uint32)(pa & 0xFFFFFFFFULL);
        if (ultra5_glm_mem_read(maddr, size, val))
            return TRUE;
        if (maddr >= netrat1_ebus_bar1 && maddr < netrat1_ebus_bar1 + 0x01000000u)
            return netrat1_ebus_mem_read(maddr - netrat1_ebus_bar1, size, val);
        if (maddr >= netrat1_hme0_bar0 && maddr < netrat1_hme0_bar0 + 0x8000u) {
            *val = ultra5_hme_read_inst(0u, maddr - netrat1_hme0_bar0, size);
            return TRUE;
        }
        if (maddr >= netrat1_hme1_bar0 && maddr < netrat1_hme1_bar0 + 0x8000u) {
            *val = ultra5_hme_read_inst(1u, maddr - netrat1_hme1_bar0, size);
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
    if (!val)
        return FALSE;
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
    return netrat1_mmio_read(pa, size, val);
}

static t_bool netrat1_mmio_write(t_uint64 pa, uint32 size, t_uint64 val)
{
    uint32 i;
    if (pa >= U5_PHYS_PROM + U5_PROM_SCRATCH_OFF && pa <= U5_PHYS_PROM_END) {
        uint32 off = (uint32)(pa - U5_PHYS_PROM);
        if (off + size > U5_PROM_SIZE)
            return FALSE;
        for (i = 0u; i < size; i++)
            netrat1_prom[off + i] = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
        return TRUE;
    }
    if (pa >= SPARC_HOSTFS_PA && pa < SPARC_HOSTFS_PA + SPARC_HOSTFS_SIZE) {
        sparc_hostfs_write((uint32)(pa - SPARC_HOSTFS_PA), size, val);
        return TRUE;
    }
    if (pa >= 0x1FFF1400000ULL && pa < 0x1FFF1400100ULL)
        return netrat1_ebus_mem_write(0x400000u + (uint32)(pa - 0x1FFF1400000ULL), size, val);
    if (pa >= PSYCHO_PHYS_PBM_BASE && pa <= PSYCHO_PHYS_PBM_END) {
        sparc_psycho_pbm_write(&netrat1_bus.ctrl[0],
                               (uint32)(pa - PSYCHO_PHYS_PBM_BASE), size, val);
        return TRUE;
    }
    if (pa >= PSYCHO_PHYS_PCI_CFG && pa <= PSYCHO_PHYS_PCI_CFG_END) {
        netrat1_pci_cfg_write((uint32)(pa - PSYCHO_PHYS_PCI_CFG), size, val);
        return TRUE;
    }
    if (pa >= PSYCHO_PHYS_PBMA_IO && pa <= PSYCHO_PHYS_PBMB_IO_END) {
        uint32 port = (uint32)(pa - PSYCHO_PHYS_PBMA_IO);
        if (ultra5_glm_io_write(port, size, val))
            return TRUE;
        if (ultra5_mser_io_write(port, size, val))
            return TRUE;
        return TRUE;
    }
    if (pa >= PSYCHO_PHYS_PBMA_MEM && pa <= PSYCHO_PHYS_PBMB_MEM_END) {
        uint32 maddr = (uint32)(pa & 0xFFFFFFFFULL);
        if (ultra5_glm_mem_write(maddr, size, val))
            return TRUE;
        if (maddr >= netrat1_ebus_bar1 && maddr < netrat1_ebus_bar1 + 0x01000000u)
            return netrat1_ebus_mem_write(maddr - netrat1_ebus_bar1, size, val);
        if (maddr >= netrat1_hme0_bar0 && maddr < netrat1_hme0_bar0 + 0x8000u) {
            ultra5_hme_write_inst(0u, maddr - netrat1_hme0_bar0, size, val);
            return TRUE;
        }
        if (maddr >= netrat1_hme1_bar0 && maddr < netrat1_hme1_bar0 + 0x8000u) {
            ultra5_hme_write_inst(1u, maddr - netrat1_hme1_bar0, size, val);
            return TRUE;
        }
        return TRUE;
    }
    return TRUE;
}

t_bool sparc_phys_write(t_uint64 pa, uint32 size, t_uint64 val)
{
    uint32 i;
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
    return netrat1_mmio_write(pa, size, val);
}

const uint8 *sparc_phys_host_ptr(t_uint64 pa_page)
{
    if (sparc_mem && pa_page < sparc_mem_size && SPARC_PAGE_SIZE <= sparc_mem_size - pa_page)
        return sparc_mem + pa_page;
    if (pa_page >= U5_PHYS_PROM && pa_page <= U5_PHYS_PROM_END) {
        uint32 off = (uint32)(pa_page - U5_PHYS_PROM);
        if (off <= U5_PROM_SIZE && SPARC_PAGE_SIZE <= U5_PROM_SIZE - off) {
            netrat1_prom_ensure_size();
            return netrat1_prom + off;
        }
    }
    return NULL;
}

/* ==================== Shared Board Hook Contract ==================== */

void ultra5_set_irq(uint32 ino, t_bool level)
{
    sparc_psycho_set_irq(&netrat1_bus.ctrl[0], ino, level);
}

uint32 ultra5_pci_route_ino(uint32 bus, uint32 dev, uint32 pin)
{
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_GLM0)
        return NETRAT1_INO_GLM0;
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_GLM1)
        return NETRAT1_INO_GLM1;
    if (bus == PSYCHO_BUS_PBMB && dev == NETRAT1_DEV_HME1)
        return NETRAT1_INO_HME1;
    return sparc_psycho_route_ino(bus, dev, pin);
}

t_bool ultra5_iommu_translate(t_uint64 dma_addr, t_uint64 *pa)
{
    return sparc_psycho_iommu_translate(&netrat1_bus.ctrl[0], dma_addr, pa);
}

t_bool ultra5_dma_copy_to_guest(uint32 dma_addr, const uint8 *src, uint32 len)
{
    return sparc_psycho_dma_copy_to_guest(&netrat1_bus.ctrl[0], dma_addr, src, len);
}

t_bool ultra5_dma_copy_from_guest(uint32 dma_addr, uint8 *dst, uint32 len)
{
    return sparc_psycho_dma_copy_from_guest(&netrat1_bus.ctrl[0], dma_addr, dst, len);
}

void sparc_check_irqs(SPARC_CPU *cpu)
{
    if (!cpu || !(cpu->pstate & PSTATE_IE))
        return;
    (void)sparc_psycho_deliver_pending(&netrat1_bus.ctrl[0], cpu);
}

t_bool sparc_has_pending_ext_irq(void)
{
    return sparc_psycho_has_pending_irq(&netrat1_bus.ctrl[0]);
}

void sparc_board_poll(void) {}
void ultra5_io_quiesce(void) { ultra5_glm_quiesce(); }
t_bool ultra5_io_has_active_cmd(void) { return (simh_blkio_pending_count() != 0u) ? TRUE : FALSE; }
void ultra5_io_poll_done(void) {}
t_bool ultra5_periph_sleep_enabled(void) { return TRUE; }
t_bool ultra5_sleep_trace_enabled(void) { return FALSE; }
t_bool ultra5_cs4231_is_active(void) { return FALSE; }
void ultra5_cs4231_tick(void) {}

/* Headless Netra t1: zero video, zero audio, zero IDE */
t_bool ultra5_m64_screen_console(void) { return FALSE; }
t_bool ultra5_m64_window_open(void) { return FALSE; }
void ultra5_m64_handle_close(void) {}
void ultra5_m64_get_res(uint32 *w_out, uint32 *h_out)
{
    if (w_out) *w_out = 0u;
    if (h_out) *h_out = 0u;
}
void ultra5_m64_refresh_splash(void) {}
void ultra5_m64_wake(void) {}
t_uint64 ultra5_m64_read(uint32 off, uint32 size) { (void)off; (void)size; return 0ULL; }
void ultra5_m64_write(uint32 off, uint32 size, t_uint64 val) { (void)off; (void)size; (void)val; }

t_bool ultra5_ide_read_sectors(int u, t_uint64 l, uint32 c, uint8 *b)
{ (void)u; (void)l; (void)c; (void)b; return FALSE; }
t_bool ultra5_ide_write_sectors(int u, t_uint64 l, uint32 c, const uint8 *b)
{ (void)u; (void)l; (void)c; (void)b; return FALSE; }
t_bool ultra5_ide_is_attached(int u) { (void)u; return FALSE; }
t_bool ultra5_ide_is_cdrom(int u) { (void)u; return FALSE; }
uint32 ultra5_ide_sector_count(int u) { (void)u; return 0u; }

/* ==================== ROM / Sabre / EBus2 / RTC Devices ==================== */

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
    memset(netrat1_prom, 0, sizeof(netrat1_prom));
    n = fread(netrat1_prom, 1, U5_PROM_SIZE, fp);
    if (n == 0u)
        return SCPE_IOERR;
    netrat1_prom_loaded = TRUE;
    ultra5_pci_reinit_cfg();
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    netrat1_prom_ensure_size();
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

static t_stat netrat1_sabre_reset(DEVICE *dptr)
{
    (void)dptr;
    if (!netrat1_bus.ctrl[0].present)
        sparc_psycho_init(&netrat1_bus);
    else
        sparc_psycho_reset(&netrat1_bus);
    ultra5_pci_reinit_cfg();
    sim_activate_after_abs(&se_unit, 5000u);
    return SCPE_OK;
}

static const char *netrat1_sabre_desc(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_BUS_DESC;
}

UNIT netrat1_sabre_unit = { UDATA(NULL, 0, 0) };
DEVICE netrat1_sabre_dev = {
    "SABRE", &netrat1_sabre_unit, NULL, NULL,
    1, 16, 20, 1, 16, 64,
    NULL, NULL, &netrat1_sabre_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &netrat1_sabre_desc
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
