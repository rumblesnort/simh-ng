/* ultra5_glm.c: Sun X6540A Dual-Channel Symbios 53C875 PCI UltraSCSI (glm)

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

   Standards / Manuals Cited:
     [SYM53C875] Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual
     [SIMBA]     SME2411BGA-66 Advanced PCI Bridge (APB) User's Manual
     [IEEE1275]  IEEE Std 1275-1994 PCI Bus Binding

   PCI Topology (Sun X6540A Dual-Channel UltraSCSI, disabled by default on Ultra 5):
     fn 0 (Channel A, glm0/siop0): BAR0 256B I/O, BAR1 256B MMIO, BAR2 4KB RAM
       - GLM0..GLM6, GLM8..GLM15 -> Channel A targets 0..6, 8..15 (any disk/CD/tape)
       - GLM7                    -> reserved as HBA Initiator ID 7
     fn 1 (Channel B, glm1/siop1): BAR0 256B I/O, BAR1 256B MMIO, BAR2 4KB RAM
       - GLMB0..GLMB6, GLMB8..GLMB15 -> Channel B targets 0..6, 8..15 (any disk/CD/tape)
       - GLMB7                       -> reserved as HBA Initiator ID 7
       - ST0                         -> Channel B target 4 (alias w/ conflict guard vs GLMB4)
       - ST1                         -> Channel B target 5 (alias w/ conflict guard vs GLMB5)
*/

#include "ultra5_defs.h"
#include "simh_hba_53c8xx.h"
#include "simh_zblk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <unistd.h>
#else
#include <io.h>
#include <windows.h>
#endif

#define GLM_NUM_CHANNELS   2u
#define GLM_INITIATOR_ID   7u
#define GLM_NUM_TARGETS    SIMH_53C8XX_MAX_TARGETS /* 16 */
#define GLM_NUM_TAPES      2u

typedef struct GLM_CH_STATE {
    SIMH_53C8XX   hba;
    SIMH_SCSI_DEV devs[SIMH_53C8XX_MAX_TARGETS];
    uint32        bar0_io;
    uint32        bar1_mmio;
    uint32        bar2_ram;
    t_bool        io_en;
    t_bool        mem_en;
    uint32        ino;
    t_bool        inited;
} GLM_CH_STATE;

#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO || defined(SPARC_MACH_NETRAT1)
#define GLM_ONBOARD_DUAL 1
#else
#define GLM_ONBOARD_DUAL 0
#endif

static GLM_CH_STATE g_glm[GLM_NUM_CHANNELS];
#if GLM_ONBOARD_DUAL
/* [E450SM]/[NETRAT1UG] Onboard dual SYM53C875 UltraSCSI (scsi@2 glm0, scsi@3 glm1). */
static t_bool g_glm_enabled = TRUE;
static uint32 g_glm_bus = 1u;
static uint32 g_glm_dev = 2u;
#else
static t_bool g_glm_enabled = FALSE; /* DISABLED by default for zero IDE-only regression */
static uint32 g_glm_bus = 2u;        /* Default Simba A (pci@1,0) */
static uint32 g_glm_dev = 1u;        /* Default slot 2:1 */
#endif

/* Channel A (GLM0..GLM15) and Channel B (GLMB0..GLMB15) per-target presets */
static SIMH_SCSI_PRESET g_presets[GLM_NUM_CHANNELS][GLM_NUM_TARGETS] = {
    {
        SIMH_SCSI_SUN_9_0G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,
        SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_XM6201, SIMH_SCSI_SUN_4_2G,
        SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,
        SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G
    },
    {
        SIMH_SCSI_SUN_9_0G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,
        SIMH_SCSI_TAPE_DDS3,  SIMH_SCSI_TAPE_DLT7000, SIMH_SCSI_SUN_XM6201, SIMH_SCSI_SUN_4_2G,
        SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,
        SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G,   SIMH_SCSI_SUN_4_2G
    }
};

static SIMH_SCSI_PRESET g_tape_presets[GLM_NUM_TAPES] = {
    SIMH_SCSI_TAPE_DDS3,
    SIMH_SCSI_TAPE_DLT7000
};

static t_bool g_glm_blkio_ready = FALSE;

static void glm_ensure_blkio(void)
{
    if (!g_glm_blkio_ready) {
        (void)simh_blkio_init(4u);
        g_glm_blkio_ready = TRUE;
    }
}

static bool preset_is_tape(SIMH_SCSI_PRESET p)
{
    return (p == SIMH_SCSI_TAPE_DDS3 || p == SIMH_SCSI_TAPE_DDS4 ||
            p == SIMH_SCSI_TAPE_EXB8505 || p == SIMH_SCSI_TAPE_DLT7000);
}

static bool preset_is_cdrom(SIMH_SCSI_PRESET p)
{
    return (p == SIMH_SCSI_SUN_XM6201 || p == SIMH_SCSI_CDROM_SUN);
}

static void glm_tape_map(uint32 unit_idx, uint32 *ch_out, uint32 *tid_out)
{
    *ch_out = 1u;
    *tid_out = (unit_idx == 0u) ? 4u : 5u;
}

/* ==================== Bus Callbacks (CPU Thread Only) ==================== */

static bool glm_cb_dma_read(void *ctx, uint32_t dma_addr, uint8_t *dst, uint32_t len)
{
    (void)ctx;
    return ultra5_dma_copy_from_guest(dma_addr, dst, len) ? true : false;
}

static bool glm_cb_dma_write(void *ctx, uint32_t dma_addr, const uint8_t *src, uint32_t len)
{
    (void)ctx;
    return ultra5_dma_copy_to_guest(dma_addr, src, len) ? true : false;
}

static void glm_cb_set_irq(void *ctx, bool level)
{
    GLM_CH_STATE *ch = (GLM_CH_STATE *)ctx;
    ultra5_set_irq(ch->ino, level ? TRUE : FALSE);
}

static void glm_cb_wake_cpu(void *ctx)
{
    (void)ctx;
    sparc_vcpu_wake(&sparc_cpu);
}

static void glm_ensure_init(void)
{
    uint32 c, t;
    const char *tr = getenv("SPARC_GLM_TRACE");
    bool trace_on = (tr && tr[0] && tr[0] != '0');

    for (c = 0u; c < GLM_NUM_CHANNELS; c++) {
        if (g_glm[c].inited)
            continue;
        SIMH_53C8XX_BUS bus;
        memset(&bus, 0, sizeof(bus));
        bus.ctx = &g_glm[c];
        bus.dma_read = glm_cb_dma_read;
        bus.dma_write = glm_cb_dma_write;
        bus.set_irq = glm_cb_set_irq;
        bus.wake_cpu = glm_cb_wake_cpu;
        for (t = 0u; t < SIMH_53C8XX_MAX_TARGETS; t++)
            bus.targets[t] = &g_glm[c].devs[t];
        (void)simh_53c8xx_init(&g_glm[c].hba, &bus, (int)c);
        simh_53c8xx_set_trace(&g_glm[c].hba, trace_on);
#if GLM_ONBOARD_DUAL
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev + c, 1u);
#else
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev, c + 1u);
#endif
        g_glm[c].inited = TRUE;
    }
}

/* ==================== Board Interface Helpers ==================== */

t_bool ultra5_glm_is_enabled(void)
{
    return g_glm_enabled;
}

void ultra5_glm_get_slot(uint32 *bus_out, uint32 *dev_out)
{
    if (bus_out) *bus_out = g_glm_bus;
    if (dev_out) *dev_out = g_glm_dev;
}

void ultra5_glm_set_bars(uint32 fn, uint32 bar0, uint32 bar1, uint32 bar2, uint8 cmd)
{
    if (fn >= GLM_NUM_CHANNELS)
        return;
    glm_ensure_init();
    g_glm[fn].bar0_io = bar0 & ~0x3u;
    g_glm[fn].bar1_mmio = bar1 & ~0xFu;
    g_glm[fn].bar2_ram = bar2 & ~0xFu;
    g_glm[fn].io_en = ((cmd & 0x01u) != 0u) && ((bar0 & 1u) != 0u) && (g_glm[fn].bar0_io != 0u) &&
                      (g_glm[fn].bar0_io != 0xFFFFFF00u);
    g_glm[fn].mem_en = ((cmd & 0x02u) != 0u);
    simh_53c8xx_set_ram_bar(&g_glm[fn].hba, g_glm[fn].bar2_ram,
                            g_glm[fn].mem_en && (g_glm[fn].bar2_ram != 0u) &&
                            (g_glm[fn].bar2_ram != 0xFFFFF000u));
}

void ultra5_glm_get_bars(uint32 fn, uint32 *bar0_out, uint32 *bar1_out, uint32 *bar2_out)
{
    if (fn >= GLM_NUM_CHANNELS)
        return;
    if (bar0_out) *bar0_out = g_glm[fn].bar0_io;
    if (bar1_out) *bar1_out = g_glm[fn].bar1_mmio;
    if (bar2_out) *bar2_out = g_glm[fn].bar2_ram;
}

uint32 ultra5_glm_get_ino(uint32 fn)
{
    if (fn >= GLM_NUM_CHANNELS)
        return 0u;
#if GLM_ONBOARD_DUAL
    return ultra5_pci_route_ino(g_glm_bus, g_glm_dev + fn, 1u);
#else
    return ultra5_pci_route_ino(g_glm_bus, g_glm_dev, fn + 1u);
#endif
}

void ultra5_glm_quiesce(void)
{
    uint32 c, t;
    for (c = 0u; c < GLM_NUM_CHANNELS; c++) {
        for (t = 0u; t < SIMH_53C8XX_MAX_TARGETS; t++) {
            if (g_glm[c].devs[t].present &&
                g_glm[c].devs[t].blk_id != SIMH_BLKIO_INVALID_ID) {
                (void)simh_blkio_drain_target(g_glm[c].devs[t].blk_id);
            }
        }
    }
}

t_bool ultra5_glm_io_read(uint32 port, uint32 size, t_uint64 *val)
{
    uint32 c;
    if (!g_glm_enabled)
        return FALSE;
    glm_ensure_init();
    for (c = 0u; c < GLM_NUM_CHANNELS; c++) {
        if (g_glm[c].io_en && port >= g_glm[c].bar0_io &&
            port + size <= g_glm[c].bar0_io + SIMH_53C8XX_REG_SIZE) {
            uint32 off = port - g_glm[c].bar0_io;
            t_uint64 v = 0ULL;
            uint32 i;
            /* SPARC big-endian bus view over little-endian PCI register bytes */
            for (i = 0u; i < size; i++)
                v = (v << 8) | (t_uint64)simh_53c8xx_read_byte(&g_glm[c].hba, off + i);
            *val = v;
            return TRUE;
        }
    }
    return FALSE;
}

t_bool ultra5_glm_io_write(uint32 port, uint32 size, t_uint64 val)
{
    uint32 c;
    if (!g_glm_enabled)
        return FALSE;
    glm_ensure_init();
    for (c = 0u; c < GLM_NUM_CHANNELS; c++) {
        if (g_glm[c].io_en && port >= g_glm[c].bar0_io &&
            port + size <= g_glm[c].bar0_io + SIMH_53C8XX_REG_SIZE) {
            uint32 off = port - g_glm[c].bar0_io;
            uint32 i;
            for (i = 0u; i < size; i++) {
                uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
                simh_53c8xx_write_byte(&g_glm[c].hba, off + i, b);
            }
            return TRUE;
        }
    }
    return FALSE;
}

t_bool ultra5_glm_mem_read(uint32 addr, uint32 size, t_uint64 *val)
{
    uint32 c;
    if (!g_glm_enabled)
        return FALSE;
    glm_ensure_init();
    for (c = 0u; c < GLM_NUM_CHANNELS; c++) {
        if (!g_glm[c].mem_en)
            continue;
        if (g_glm[c].bar1_mmio != 0u && addr >= g_glm[c].bar1_mmio &&
            addr + size <= g_glm[c].bar1_mmio + SIMH_53C8XX_REG_SIZE) {
            uint32 off = addr - g_glm[c].bar1_mmio;
            t_uint64 v = 0ULL;
            uint32 i;
            for (i = 0u; i < size; i++)
                v = (v << 8) | (t_uint64)simh_53c8xx_read_byte(&g_glm[c].hba, off + i);
            *val = v;
            return TRUE;
        }
        if (g_glm[c].bar2_ram != 0u && addr >= g_glm[c].bar2_ram &&
            addr + size <= g_glm[c].bar2_ram + SIMH_53C8XX_RAM_SIZE) {
            uint32 off = addr - g_glm[c].bar2_ram;
            t_uint64 v = 0ULL;
            uint32 i;
            for (i = 0u; i < size; i++)
                v = (v << 8) | (t_uint64)simh_53c8xx_ram_read_byte(&g_glm[c].hba, off + i);
            *val = v;
            return TRUE;
        }
    }
    return FALSE;
}

t_bool ultra5_glm_mem_write(uint32 addr, uint32 size, t_uint64 val)
{
    uint32 c;
    if (!g_glm_enabled)
        return FALSE;
    glm_ensure_init();
    for (c = 0u; c < GLM_NUM_CHANNELS; c++) {
        if (!g_glm[c].mem_en)
            continue;
        if (g_glm[c].bar1_mmio != 0u && addr >= g_glm[c].bar1_mmio &&
            addr + size <= g_glm[c].bar1_mmio + SIMH_53C8XX_REG_SIZE) {
            uint32 off = addr - g_glm[c].bar1_mmio;
            uint32 i;
            for (i = 0u; i < size; i++) {
                uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
                simh_53c8xx_write_byte(&g_glm[c].hba, off + i, b);
            }
            return TRUE;
        }
        if (g_glm[c].bar2_ram != 0u && addr >= g_glm[c].bar2_ram &&
            addr + size <= g_glm[c].bar2_ram + SIMH_53C8XX_RAM_SIZE) {
            uint32 off = addr - g_glm[c].bar2_ram;
            uint32 i;
            for (i = 0u; i < size; i++) {
                uint8 b = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
                simh_53c8xx_ram_write_byte(&g_glm[c].hba, off + i, b);
            }
            return TRUE;
        }
    }
    return FALSE;
}

void ultra5_glm_get_inquiry(uint32 fn, uint32 tid, t_bool *present_out,
                            uint8 *dev_type_out, t_uint64 *blocks_out,
                            uint32 *blk_sz_out, char *vendor_out,
                            char *product_out, char *rev_out)
{
    if (present_out) *present_out = FALSE;
    if (!g_glm_enabled || fn >= GLM_NUM_CHANNELS || tid >= SIMH_53C8XX_MAX_TARGETS)
        return;
    glm_ensure_init();
    const SIMH_SCSI_DEV *d = &g_glm[fn].devs[tid];
    if (!d->present)
        return;
    if (present_out) *present_out = TRUE;
    if (dev_type_out) *dev_type_out = d->dev_type;
    if (blocks_out) *blocks_out = d->block_count;
    if (blk_sz_out) *blk_sz_out = d->block_size;
    if (vendor_out) memcpy(vendor_out, d->vendor, 9u);
    if (product_out) memcpy(product_out, d->product, 17u);
    if (rev_out) memcpy(rev_out, d->revision, 5u);
}

/* ==================== Attach / Detach / Reset ==================== */

static t_stat glm_attach_common(UNIT *uptr, CONST char *cptr,
                                uint32 ch, uint32 tid, SIMH_SCSI_PRESET preset)
{
    t_stat r;
    int fd;
    uint64_t size_bytes = 0u;
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    bool ro, is_tape, is_zblk = false;
    char serial[17];

    glm_ensure_init();
    glm_ensure_blkio();
    if (!uptr || !cptr)
        return SCPE_ARG;
    if (g_glm[ch].devs[tid].present && g_glm[ch].devs[tid].blk_id != SIMH_BLKIO_INVALID_ID) {
        (void)simh_blkio_drain_target(g_glm[ch].devs[tid].blk_id);
        simh_blkio_close(g_glm[ch].devs[tid].blk_id);
        memset(&g_glm[ch].devs[tid], 0, sizeof(g_glm[ch].devs[tid]));
    }
    r = attach_unit(uptr, cptr);
    if (r != SCPE_OK)
        return r;
    ro = ((uptr->flags & UNIT_RO) != 0) || preset_is_cdrom(preset);
    is_tape = preset_is_tape(preset);
    fd = fileno(uptr->fileref);
    if (fd < 0) {
        detach_unit(uptr);
        return SCPE_IOERR;
    }
#if defined(_WIN32)
    {
        HANDLE h = (HANDLE)_get_osfhandle(fd);
        LARGE_INTEGER li;
        if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h, &li)) {
            detach_unit(uptr);
            return SCPE_IOERR;
        }
        size_bytes = (li.QuadPart > 0) ? (uint64_t)li.QuadPart : 0u;
    }
#else
    {
        struct stat st;
        if (fstat(fd, &st) != 0) {
            detach_unit(uptr);
            return SCPE_IOERR;
        }
        size_bytes = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
    }
#endif
    if (simh_zblk_open_auto_fd(fd, size_bytes, is_tape, ro, &blk_id, &is_zblk) != 0) {
        detach_unit(uptr);
        return SCPE_IOERR;
    }
    if (is_zblk && !is_tape)
        size_bytes = simh_blkio_get_capacity(blk_id);
    uptr->capac = (t_addr)size_bytes;
    simh_proto_scsi_format_serial(serial, sizeof(serial), "SP", ch, tid, (uint32_t)preset);
    simh_proto_scsi_init_dev(&g_glm[ch].devs[tid], preset, blk_id, size_bytes, ro, serial);
    if (g_glm_enabled)
        ultra5_prom_refresh_sram();
    return SCPE_OK;
}

static t_stat glm_detach_common(UNIT *uptr, uint32 ch, uint32 tid)
{
    t_stat r;
    if (!uptr)
        return SCPE_ARG;
    if (g_glm[ch].devs[tid].present && g_glm[ch].devs[tid].blk_id != SIMH_BLKIO_INVALID_ID) {
        (void)simh_blkio_drain_target(g_glm[ch].devs[tid].blk_id);
        simh_blkio_close(g_glm[ch].devs[tid].blk_id);
        memset(&g_glm[ch].devs[tid], 0, sizeof(g_glm[ch].devs[tid]));
    }
    r = detach_unit(uptr);
    if (g_glm_enabled)
        ultra5_prom_refresh_sram();
    return r;
}

static t_stat glm_attach_ch(UNIT *uptr, CONST char *cptr, uint32 ch, uint32 tid)
{
    if (tid >= GLM_NUM_TARGETS)
        return SCPE_ARG;
    if (tid == GLM_INITIATOR_ID) {
        sim_printf("%s%u is reserved as SCSI initiator ID 7\n",
                   (ch == 0u) ? "GLM" : "GLMB", tid);
        return SCPE_NOATT;
    }
    if (ch == 1u && (tid == 4u || tid == 5u)) {
        uint32 st_idx = tid - 4u;
        if (st_dev.units[st_idx].flags & UNIT_ATT) {
            sim_printf("GLMB%u conflict: Channel B target %u is already attached via ST%u\n",
                       tid, tid, st_idx);
            return SCPE_ARG;
        }
    }
    return glm_attach_common(uptr, cptr, ch, tid, g_presets[ch][tid]);
}

static t_stat glm_attach(UNIT *uptr, CONST char *cptr)
{
    uint32 tid = (uint32)(uptr - glm_dev.units);
    return glm_attach_ch(uptr, cptr, 0u, tid);
}

static t_stat glm_detach(UNIT *uptr)
{
    uint32 tid = (uint32)(uptr - glm_dev.units);
    if (tid >= GLM_NUM_TARGETS)
        return SCPE_ARG;
    return glm_detach_common(uptr, 0u, tid);
}

static t_stat glmb_attach(UNIT *uptr, CONST char *cptr)
{
    uint32 tid = (uint32)(uptr - glmb_dev.units);
    return glm_attach_ch(uptr, cptr, 1u, tid);
}

static t_stat glmb_detach(UNIT *uptr)
{
    uint32 tid = (uint32)(uptr - glmb_dev.units);
    if (tid >= GLM_NUM_TARGETS)
        return SCPE_ARG;
    return glm_detach_common(uptr, 1u, tid);
}

static t_stat st_attach(UNIT *uptr, CONST char *cptr)
{
    uint32 idx = (uint32)(uptr - st_dev.units);
    uint32 ch = 0u, tid = 0u;
    if (idx >= GLM_NUM_TAPES)
        return SCPE_ARG;
    glm_tape_map(idx, &ch, &tid);
    if (glmb_dev.units[tid].flags & UNIT_ATT) {
        sim_printf("ST%u conflict: Channel B target %u is already attached via GLMB%u\n",
                   idx, tid, tid);
        return SCPE_ARG;
    }
    return glm_attach_common(uptr, cptr, ch, tid, g_tape_presets[idx]);
}

static t_stat st_detach(UNIT *uptr)
{
    uint32 idx = (uint32)(uptr - st_dev.units);
    uint32 ch = 0u, tid = 0u;
    if (idx >= GLM_NUM_TAPES)
        return SCPE_ARG;
    glm_tape_map(idx, &ch, &tid);
    return glm_detach_common(uptr, ch, tid);
}

static t_stat glm_reset(DEVICE *dptr)
{
    uint32 c;
    (void)dptr;
    glm_ensure_init();
    ultra5_glm_quiesce();
    for (c = 0u; c < GLM_NUM_CHANNELS; c++) {
#if GLM_ONBOARD_DUAL
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev + c, 1u);
#else
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev, c + 1u);
#endif
        simh_53c8xx_reset(&g_glm[c].hba);
    }
    return SCPE_OK;
}

static t_stat st_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    glm_ensure_init();
    for (i = 0u; i < GLM_NUM_TAPES; i++) {
        uint32 ch = 0u, tid = 0u;
        glm_tape_map(i, &ch, &tid);
        if (g_glm[ch].devs[tid].present && g_glm[ch].devs[tid].dev_type == 0x01u) {
            void *tctx = NULL;
            const SIMH_BLKIO_TAPE_OPS *tops =
                simh_blkio_get_tape_ops(g_glm[ch].devs[tid].blk_id, &tctx);
            if (tops && tops->rewind) {
                (void)simh_blkio_drain_target(g_glm[ch].devs[tid].blk_id);
                (void)tops->rewind(tctx);
            }
            g_glm[ch].devs[tid].tape_pos_bytes = 0u;
            g_glm[ch].devs[tid].tape_file_no = 0u;
            g_glm[ch].devs[tid].tape_eom = false;
            g_glm[ch].devs[tid].sense_filemark = false;
        }
    }
    return SCPE_OK;
}

/* ==================== SIMH SET / SHOW Modifiers ==================== */

static t_stat glm_set_enable(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 c;
    (void)uptr; (void)cptr; (void)desc;
    g_glm_enabled = val ? TRUE : FALSE;
    if (g_glm_enabled)
        glm_dev.flags &= ~DEV_DIS;
    else
        glm_dev.flags |= DEV_DIS;
    glm_ensure_init();
    for (c = 0u; c < GLM_NUM_CHANNELS; c++)
#if GLM_ONBOARD_DUAL
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev + c, 1u);
#else
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev, c + 1u);
#endif
    ultra5_pci_reinit_cfg();
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat glm_set_slot(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    unsigned int bus = 0u, dev = 0u;
    uint32 c;
    (void)uptr; (void)val; (void)desc;
    if (!cptr || sscanf(cptr, "%u:%u", &bus, &dev) != 2)
        return SCPE_ARG;
    if ((bus != 1u && bus != 2u) || dev == 0u || dev >= 32u)
        return SCPE_ARG;
    if (bus == 1u && (dev == 1u || dev == 2u || dev == 3u))
        return SCPE_ARG;
#ifdef SPARC_MACH_NETRAT1
    if (bus == 1u && dev == 4u) /* collides with onboard HME1 (P2-25) */
        return SCPE_ARG;
#endif
    g_glm_bus = (uint32)bus;
    g_glm_dev = (uint32)dev;
    glm_ensure_init();
    for (c = 0u; c < GLM_NUM_CHANNELS; c++)
#if GLM_ONBOARD_DUAL
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev + c, 1u);
#else
        g_glm[c].ino = ultra5_pci_route_ino(g_glm_bus, g_glm_dev, c + 1u);
#endif
    ultra5_pci_reinit_cfg();
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat glm_show_slot(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s slot=%u:%u (inoA=0x%x inoB=0x%x)",
            g_glm_enabled ? "enabled" : "disabled",
            g_glm_bus, g_glm_dev,
            ultra5_glm_get_ino(0u), ultra5_glm_get_ino(1u));
    return SCPE_OK;
}

static t_stat glm_set_model_ch(UNIT *uptr, uint32 ch, uint32 tid, CONST char *cptr)
{
    SIMH_SCSI_PRESET preset;
    if (tid >= GLM_NUM_TARGETS)
        return SCPE_ARG;
    if (tid == GLM_INITIATOR_ID) {
        sim_printf("%s%u is reserved as SCSI initiator ID 7\n",
                   (ch == 0u) ? "GLM" : "GLMB", tid);
        return SCPE_NOATT;
    }
    if (!cptr || !simh_proto_scsi_preset_by_name(cptr, &preset))
        return SCPE_ARG;
    g_presets[ch][tid] = preset;
    if (g_glm[ch].devs[tid].present) {
        char serial[17];
        bool ro = ((uptr->flags & UNIT_RO) != 0) || preset_is_cdrom(preset);
        uint32_t blk_id = g_glm[ch].devs[tid].blk_id;
        uint64_t size_bytes = simh_blkio_get_capacity(blk_id);
        simh_proto_scsi_format_serial(serial, sizeof(serial), "SP", ch, tid, (uint32_t)preset);
        simh_proto_scsi_init_dev(&g_glm[ch].devs[tid], preset, blk_id, size_bytes, ro, serial);
    }
    if (g_glm_enabled)
        ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat glm_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 tid = (uint32)(uptr - glm_dev.units);
    (void)val; (void)desc;
    return glm_set_model_ch(uptr, 0u, tid, cptr);
}

static t_stat glmb_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 tid = (uint32)(uptr - glmb_dev.units);
    (void)val; (void)desc;
    return glm_set_model_ch(uptr, 1u, tid, cptr);
}

static t_stat glm_show_model_ch(FILE *st, uint32 ch, uint32 tid)
{
    if (tid >= GLM_NUM_TARGETS)
        return SCPE_ARG;
    if (tid == GLM_INITIATOR_ID) {
        fprintf(st, "initiator (ID 7)");
        return SCPE_OK;
    }
    fprintf(st, "model=%s", simh_proto_scsi_preset_name(g_presets[ch][tid]));
    return SCPE_OK;
}

static t_stat glm_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 tid = (uint32)(uptr - glm_dev.units);
    (void)val; (void)desc;
    return glm_show_model_ch(st, 0u, tid);
}

static t_stat glmb_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 tid = (uint32)(uptr - glmb_dev.units);
    (void)val; (void)desc;
    return glm_show_model_ch(st, 1u, tid);
}

static t_stat st_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 idx = (uint32)(uptr - st_dev.units);
    uint32 ch = 0u, tid = 0u;
    SIMH_SCSI_PRESET preset;
    (void)val; (void)desc;
    if (idx >= GLM_NUM_TAPES || !cptr || !simh_proto_scsi_preset_by_name(cptr, &preset))
        return SCPE_ARG;
    if (!preset_is_tape(preset))
        return SCPE_ARG;
    g_tape_presets[idx] = preset;
    glm_tape_map(idx, &ch, &tid);
    if ((uptr->flags & UNIT_ATT) && g_glm[ch].devs[tid].present) {
        char serial[17];
        bool ro = ((uptr->flags & UNIT_RO) != 0);
        uint32_t blk_id = g_glm[ch].devs[tid].blk_id;
        uint64_t size_bytes = simh_blkio_get_capacity(blk_id);
        simh_proto_scsi_format_serial(serial, sizeof(serial), "SP", ch, tid, (uint32_t)preset);
        simh_proto_scsi_init_dev(&g_glm[ch].devs[tid], preset, blk_id, size_bytes, ro, serial);
    }
    if (g_glm_enabled)
        ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat st_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 idx = (uint32)(uptr - st_dev.units);
    (void)val; (void)desc;
    if (idx >= GLM_NUM_TAPES)
        return SCPE_ARG;
    fprintf(st, "model=%s", simh_proto_scsi_preset_name(g_tape_presets[idx]));
    return SCPE_OK;
}

static const char *glm_description(DEVICE *dptr)
{
    (void)dptr;
    return "Sun X6540A Dual-Channel Symbios 53C875 UltraSCSI HBA Channel A (GLM0..15, ID 7 initiator)";
}

static const char *glmb_description(DEVICE *dptr)
{
    (void)dptr;
    return "Sun X6540A Dual-Channel Symbios 53C875 UltraSCSI HBA Channel B (GLMB0..15, ID 7 initiator)";
}

static const char *st_description(DEVICE *dptr)
{
    (void)dptr;
    return "SCSI-2 Sequential Tape Drives (Channel B targets 4..5 alias for GLMB4..GLMB5)";
}

static MTAB glm_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "ENABLE",  &glm_set_enable, NULL, NULL, "Enable X6540A dual-channel PCI SCSI card" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "DISABLE", &glm_set_enable, NULL, NULL, "Disable X6540A dual-channel PCI SCSI card" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "SLOT", "SLOT", &glm_set_slot, &glm_show_slot, NULL, "Set PCI slot <bus>:<dev> (default 2:1)" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL", &glm_set_model, &glm_show_model, NULL, "Set SCSI preset (SUN4.2G/SUN9.0G/SUN18G/SUN36G/XM6201/DDS3/DDS4/EXB8505/DLT7000)" },
    { 0 }
};

static MTAB glmb_mod[] = {
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL", &glmb_set_model, &glmb_show_model, NULL, "Set SCSI preset (SUN4.2G/SUN9.0G/SUN18G/SUN36G/XM6201/DDS3/DDS4/EXB8505/DLT7000)" },
    { 0 }
};

static MTAB st_mod[] = {
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL", &st_set_model, &st_show_model, NULL, "Set SCSI tape preset (DDS3/DDS4/EXB8505/DLT7000)" },
    { 0 }
};

static UNIT glm_units[GLM_NUM_TARGETS] = {
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) }, /* ID 7 initiator */
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) }
};

static UNIT glmb_units[GLM_NUM_TARGETS] = {
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) }, /* ID 7 initiator */
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) }
};

static UNIT st_units[GLM_NUM_TAPES] = {
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE, 0) },
    { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE, 0) }
};

static t_stat glm_boot_ch(uint32 ch, int32 unitno)
{
    uint32 tid;
    if (!g_glm_enabled)
        return SCPE_NOFNC;
    if (unitno < 0 || (uint32)unitno >= GLM_NUM_TARGETS)
        return SCPE_ARG;
    tid = (uint32)unitno;
    if (tid == GLM_INITIATOR_ID) {
        sim_printf("%s%u is reserved as SCSI initiator ID 7\n",
                   (ch == 0u) ? "GLM" : "GLMB", tid);
        return SCPE_NOATT;
    }
#if GLM_ONBOARD_DUAL
    /* Backwards compatibility: if BOOT GLM6 is run with GLMB6 attached instead of GLM6, use Ch B tid 6. */
    if (ch == 0u && tid == 6u && !(glm_dev.units[6].flags & UNIT_ATT) &&
        (glmb_dev.units[6].flags & UNIT_ATT)) {
        ch = 1u;
    }
#endif
    if (!g_glm[ch].devs[tid].present)
        return SCPE_UNATT;
    if (g_glm[ch].devs[tid].dev_type == 0x01u)
        return SCPE_NOFNC; /* cannot boot directly from sequential tape */
    return ultra5_prom_boot_scsi(ch, tid,
                                 preset_is_cdrom(g_presets[ch][tid]) ? TRUE : FALSE);
}

static t_stat glm_boot(int32 unitno, DEVICE *dptr)
{
    (void)dptr;
    return glm_boot_ch(0u, unitno);
}

static t_stat glmb_boot(int32 unitno, DEVICE *dptr)
{
    (void)dptr;
    return glm_boot_ch(1u, unitno);
}

DEVICE glm_dev = {
    "GLM", glm_units, NULL, glm_mod,
    GLM_NUM_TARGETS, 16, 32, 4, 16, 32,
    NULL, NULL, &glm_reset,
    &glm_boot, &glm_attach, &glm_detach,
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO || defined(SPARC_MACH_NETRAT1)
    NULL, DEV_DISABLE, 0, NULL,
#else
    NULL, DEV_DISABLE | DEV_DIS, 0, NULL,
#endif
    NULL, NULL, NULL, NULL, NULL, &glm_description
};

/* Companion Channel B device: NO DEV_DIS; gated on parent glm_dev enable. */
DEVICE glmb_dev = {
    "GLMB", glmb_units, NULL, glmb_mod,
    GLM_NUM_TARGETS, 16, 32, 4, 16, 32,
    NULL, NULL, NULL,
    &glmb_boot, &glmb_attach, &glmb_detach,
    NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &glmb_description
};

DEVICE st_dev = {
    "ST", st_units, NULL, st_mod,
    GLM_NUM_TAPES, 16, 32, 4, 16, 32,
    NULL, NULL, &st_reset,
    NULL, &st_attach, &st_detach,
    NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &st_description
};
