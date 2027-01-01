/* ultra5_prom.c: Static Board OFWT Device-Tree Serializer & Thin SIMH Boot Wrapper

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
     [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
     [OBP3]     OpenBoot 3.x Command Reference Manual (Sun Part Nos. 802-3242 / 802-5837)
     [US2I]     UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
     [ECMA119]  ECMA-119 / ISO-9660 Volume and File Structure of CDROM
     [RRIP]     IEEE P1282 Rock Ridge Interchange Protocol (Rev. 1.12)
*/

#include "ultra5_defs.h"
#include "sparc_hostfs.h"
#include "sparc_jit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OF_MAX_NODES    48
#define OF_MAX_PROPS    24
#define OF_MAX_IHANDLES 32

#define OF_IH_BASE      0xE0000000u
#define OF_IH_STDIN     0xE0000001u
#define OF_IH_STDOUT    0xE0000002u
#define OF_IH_MEMORY    0xE0000003u
#define OF_IH_MMU       0xE0000004u
#define U5_OFW_EEPROM_VA 0xF0800000ULL

typedef struct {
    char   name[32];
    uint8  data[1024];
    uint32 len;
} OF_PROP;

typedef struct {
    uint32  phandle;
    uint32  parent;
    uint32  child;
    uint32  peer;
    char    name[48];
    char    path[128];
    OF_PROP props[OF_MAX_PROPS];
    uint32  nprops;
} OF_NODE;

static OF_NODE of_nodes[OF_MAX_NODES];
static uint32  of_nnodes = 0;
static t_bool  of_initialized = FALSE;
static uint32  of_chosen_id = 0;
static uint32  of_stdout_ph = 0;
static uint32  of_mem_ph = 0;
static uint32  of_vmem_ph = 0;
static uint32  of_cd_ph = 0;
static uint32  of_disk_ph = 0;
static uint32  of_rd_ph = 0;
static t_bool  of_want_rd_node = FALSE;
#define OFW_TREE_MAGIC 0x4F465754u /* "OFWT" */

typedef struct {
    t_bool present;
    t_bool atapi;
    uint32 sectors;
    char   model[48];
} OF_IDE_PROBE_INFO;
static OF_IDE_PROBE_INFO of_ide_info[4];

/*
 * OBP runtime state workspace in PROM scratch SRAM (0x1FFF0070000..0x1FFF007FFFF),
 * single source of truth shared directly between C and SPARC v9 ASM firmware
 * (ultra5_prom.S / ofw_cif.S):
 *   +0x000: of_mem_size        (uint64)
 *   +0x008: of_myself          (uint64)
 *   +0x010: of_kmem64_base     (uint64)
 *   +0x018: of_kmem64_end      (uint64)
 *   +0x020: of_kmem64_pagemask (uint64)
 *   +0x028: of_kmem64_template (uint64)
 *   +0x030: of_map_count       (uint32, high-water slot count <= 1024)
 *   +0x034: board_clock_khz    (uint32, SPARC_MACH_CLOCK_HZ / 1000)
 *   +0x038: of_callback        (uint64)
 *   +0x040: ide_sectors[4]     (uint64 each: total 512-byte sectors per IDE unit)
 *   +0x060: tree_off           (uint32, U5_PROM_TREE_OFF)
 *   +0x064: board_id           (uint32, SPARC_MACH_BUS)
 *   +0x068: board_clock_hz     (uint64, SPARC_MACH_CLOCK_HZ)
 *   +0x080: asm_scratch[16]    (128 B leaf ASM parser workspace)
 *   +0x100: of_ihandles[32]    (32 B each: used, phandle, ide_unit, flags,
 *                               seek_pos, part_offset)
 *   +0x800: of_maps[1024]      (32 B each: va, pa, size [0=free], mode)
 */
#define OF_SRAM_MEM_SIZE    (U5_PROM_SCRATCH_OFF + 0x000u)
#define OF_SRAM_CLOCK_KHZ   (U5_PROM_SCRATCH_OFF + 0x034u)
#define OF_SRAM_IDE_SECTS   (U5_PROM_SCRATCH_OFF + 0x040u)
#define OF_SRAM_TREE_OFF    (U5_PROM_SCRATCH_OFF + 0x060u)
#define OF_SRAM_BOARD_ID    (U5_PROM_SCRATCH_OFF + 0x064u)
#define OF_SRAM_CLOCK_HZ    (U5_PROM_SCRATCH_OFF + 0x068u)
#define OF_SRAM_IHANDLES    (U5_PROM_SCRATCH_OFF + 0x100u)
#define OF_SRAM_IH_STRIDE   32u
#define OF_SRAM_PHYS_NEXT   (U5_PROM_SCRATCH_OFF + 0x500u)
#define OF_SRAM_VIRT_NEXT   (U5_PROM_SCRATCH_OFF + 0x508u)
#define OF_SRAM_ALIGN_4M    (U5_PROM_SCRATCH_OFF + 0x518u)
#define OF_SRAM_MEM_PH      (U5_PROM_SCRATCH_OFF + 0x51Cu)
#define OF_SRAM_VMEM_PH     (U5_PROM_SCRATCH_OFF + 0x520u)
#define OF_SRAM_BOARD_FLAGS (U5_PROM_SCRATCH_OFF + 0x600u)
#define OF_SRAM_DISK_PH     (U5_PROM_SCRATCH_OFF + 0x604u)
#define OF_SRAM_CD_PH       (U5_PROM_SCRATCH_OFF + 0x608u)
#define OF_SRAM_RD_PH       (U5_PROM_SCRATCH_OFF + 0x60Cu)
#define OF_SRAM_CHOSEN_PH   (U5_PROM_SCRATCH_OFF + 0x620u)
#define OF_SRAM_BOOT_MODE   (U5_PROM_SCRATCH_OFF + 0x624u)
#define OF_SRAM_BOOT_UNIT   (U5_PROM_SCRATCH_OFF + 0x628u)
#define OF_SRAM_BOOT_GO     (U5_PROM_SCRATCH_OFF + 0x62Cu)
#define OF_SRAM_BOOT_PATH   (U5_PROM_SCRATCH_OFF + 0x630u)
#define OF_SRAM_NVRAM_MAC   (U5_PROM_SCRATCH_OFF + 0x070u)
#define OF_SRAM_HOSTID      (U5_PROM_SCRATCH_OFF + 0x078u)
#define OF_SRAM_IDE_TYPES   (U5_PROM_SCRATCH_OFF + 0x07Cu)
#define OF_SRAM_M64_W       (U5_PROM_SCRATCH_OFF + 0x610u)
#define OF_SRAM_M64_H       (U5_PROM_SCRATCH_OFF + 0x614u)
#define OF_SRAM_BOARD_FL2   (U5_PROM_SCRATCH_OFF + 0x618u)
/* 4 x 48 B probed ATA/ATAPI IDENTIFY model strings (0xFB40..0xFBFF, free in ofw_boot.S/ofw_cif.S) */
#define OF_SRAM_IDE_MODELS  (U5_PROM_SCRATCH_OFF + 0xFB40u)
#define OF_SRAM_IDE_MDL_STRIDE 48u
/* Probed X6540A 53C875 SCSI target INQUIRY summary table (0xFC00..0xFE87, free in all OFW ASM) */
#define OF_SRAM_GLM_CNT     (U5_PROM_SCRATCH_OFF + 0xFC00u)
#define OF_SRAM_GLM_TBL     (U5_PROM_SCRATCH_OFF + 0xFC08u)
#define OF_SRAM_GLM_STRIDE  64u
#define OF_SRAM_GLM_MAX     10u
#define OF_SRAM_GLM_BAR1_0  (U5_PROM_SCRATCH_OFF + 0xFE90u)
#define OF_SRAM_GLM_BAR2_0  (U5_PROM_SCRATCH_OFF + 0xFE94u)
#define OF_SRAM_GLM_BAR1_1  (U5_PROM_SCRATCH_OFF + 0xFE98u)
#define OF_SRAM_GLM_BAR2_1  (U5_PROM_SCRATCH_OFF + 0xFE9Cu)
#define OF_SRAM_GLM_BOOT_CH (U5_PROM_SCRATCH_OFF + 0xFEF0u)
#define OF_SRAM_GLM_BOOT_TID (U5_PROM_SCRATCH_OFF + 0xFEF4u)

void ultra5_prom_get_ide_info(int unit, t_bool *present_out, t_bool *atapi_out,
                              uint32 *sectors_out, char *model_out, uint32 model_sz)
{
    if (unit < 0 || unit >= 4) {
        if (present_out) *present_out = FALSE;
        if (atapi_out)   *atapi_out = FALSE;
        if (sectors_out) *sectors_out = 0u;
        if (model_out && model_sz > 0u) model_out[0] = '\0';
        return;
    }
    if (of_ide_info[unit].present || ultra5_ide_is_attached(unit)) {
        if (present_out) *present_out = ultra5_ide_is_attached(unit);
        if (atapi_out)   *atapi_out = of_ide_info[unit].present ? of_ide_info[unit].atapi : ultra5_ide_is_cdrom(unit);
        if (sectors_out) *sectors_out = of_ide_info[unit].present ? of_ide_info[unit].sectors : ultra5_ide_sector_count(unit);
        if (model_out && model_sz > 0u) {
            const char *src = of_ide_info[unit].model;
            if (!src[0])
                src = ultra5_ide_is_cdrom(unit) ? "ATAPI CD-ROM" : "ATA DISK";
            snprintf(model_out, model_sz, "%s", src);
        }
    } else {
        if (present_out) *present_out = FALSE;
        if (atapi_out)   *atapi_out = FALSE;
        if (sectors_out) *sectors_out = 0u;
        if (model_out && model_sz > 0u) model_out[0] = '\0';
    }
}

static void of_sram_refresh_board_header(void)
{
    uint32 u;
    uint32 ide_types = 0u;
    uint32 mw = 1152u, mh = 900u;
    uint32 bfl2 = 0u;
    uint8 mac[6];
    uint32 bflags = ((uint32)SPARC_MACH_ID & 7u) |
                    ((SPARC_MACH_HAS_FAS ? 1u : 0u) << 8) |
                    ((SPARC_MACH_HAS_HME ? 1u : 0u) << 9) |
                    ((SPARC_MACH_HAS_ERI ? 1u : 0u) << 10);
    ultra5_get_nvram_mac(mac);
    ultra5_m64_get_res(&mw, &mh);
    if (ultra5_m64_screen_console()) bfl2 |= 1u;
    if (ultra5_mser_is_enabled())    bfl2 |= 2u;
    ultra5_prom_patch_u64(OF_SRAM_MEM_SIZE,    sparc_mem_size);
    ultra5_prom_patch_u32(OF_SRAM_CLOCK_KHZ,   (uint32)(SPARC_MACH_CLOCK_HZ / 1000u));
    ultra5_prom_patch_u32(OF_SRAM_TREE_OFF,    U5_PROM_TREE_OFF);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_ID,    (uint32)SPARC_MACH_BUS);
    ultra5_prom_patch_u64(OF_SRAM_CLOCK_HZ,    (t_uint64)SPARC_MACH_CLOCK_HZ);
    ultra5_prom_write_bytes(OF_SRAM_NVRAM_MAC, mac, 6u);
    ultra5_prom_patch_u32(OF_SRAM_HOSTID,      ultra5_get_hostid());
    ultra5_prom_patch_u32(OF_SRAM_MEM_PH,      of_mem_ph);
    ultra5_prom_patch_u32(OF_SRAM_VMEM_PH,     of_vmem_ph);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_FLAGS, bflags);
    ultra5_prom_patch_u32(OF_SRAM_M64_W,       mw);
    ultra5_prom_patch_u32(OF_SRAM_M64_H,       mh);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_FL2,   bfl2);
    ultra5_prom_patch_u32(OF_SRAM_DISK_PH,     of_disk_ph);
    ultra5_prom_patch_u32(OF_SRAM_CD_PH,       of_cd_ph);
    ultra5_prom_patch_u32(OF_SRAM_RD_PH,       of_rd_ph);
    ultra5_prom_patch_u32(OF_SRAM_CHOSEN_PH,   (of_chosen_id < of_nnodes) ? of_nodes[of_chosen_id].phandle : 0u);
    for (u = 0; u < 4u; u++) {
        t_bool pres = FALSE, atapi = FALSE;
        uint32 sects = 0u;
        char mdl[OF_SRAM_IDE_MDL_STRIDE];
        memset(mdl, 0, sizeof(mdl));
        ultra5_prom_get_ide_info((int)u, &pres, &atapi, &sects, mdl, (uint32)sizeof(mdl));
        if (pres) {
            ide_types |= (1u << u);
            if (atapi)
                ide_types |= (1u << (u + 4u));
        }
        ultra5_prom_patch_u64(OF_SRAM_IDE_SECTS + u * 8u, (t_uint64)sects);
        ultra5_prom_write_bytes(OF_SRAM_IDE_MODELS + u * OF_SRAM_IDE_MDL_STRIDE, mdl, (uint32)sizeof(mdl));
    }
    ultra5_prom_patch_u32(OF_SRAM_IDE_TYPES,   ide_types);
    {
        uint32 glm_cnt = 0u, ch, tid;
        uint32 b1_0 = 0u, b2_0 = 0u, b1_1 = 0u, b2_1 = 0u;
        ultra5_glm_get_bars(0u, NULL, &b1_0, &b2_0);
        ultra5_glm_get_bars(1u, NULL, &b1_1, &b2_1);
        ultra5_prom_patch_u32(OF_SRAM_GLM_BAR1_0, b1_0);
        ultra5_prom_patch_u32(OF_SRAM_GLM_BAR2_0, b2_0);
        ultra5_prom_patch_u32(OF_SRAM_GLM_BAR1_1, b1_1);
        ultra5_prom_patch_u32(OF_SRAM_GLM_BAR2_1, b2_1);
        ultra5_prom_patch_u32(OF_SRAM_GLM_CNT, 0u);
        if (ultra5_glm_is_enabled()) {
            for (ch = 0u; ch < 2u && glm_cnt < OF_SRAM_GLM_MAX; ch++) {
                for (tid = 0u; tid < 16u && glm_cnt < OF_SRAM_GLM_MAX; tid++) {
                    t_bool pres = FALSE;
                    uint8 dtype = 0u;
                    t_uint64 blks = 0ULL;
                    uint32 bsz = 512u;
                    char ven[9], prod[17], rev[5], line[56];
                    uint32 off = OF_SRAM_GLM_TBL + glm_cnt * OF_SRAM_GLM_STRIDE;
                    uint8 hdr[8];
                    int vl, pl;
                    ultra5_glm_get_inquiry(ch, tid, &pres, &dtype, &blks, &bsz, ven, prod, rev);
                    if (!pres)
                        continue;
                    vl = 8; while (vl > 0 && ven[vl - 1] == ' ') vl--; ven[vl] = '\0';
                    pl = 16; while (pl > 0 && prod[pl - 1] == ' ') pl--; prod[pl] = '\0';
                    memset(line, 0, sizeof(line));
                    if (dtype == 0x01u) {
                        snprintf(line, sizeof(line), "%s %s (tape)", ven, prod);
                    } else if (dtype == 0x05u) {
                        snprintf(line, sizeof(line), "%s %s (CD-ROM)", ven, prod);
                    } else {
                        t_uint64 mb = (blks * (t_uint64)bsz) / (1024ULL * 1024ULL);
                        snprintf(line, sizeof(line), "%s %s (%llu MB)", ven, prod, (unsigned long long)mb);
                    }
                    hdr[0] = (uint8)ch; hdr[1] = (uint8)tid; hdr[2] = dtype; hdr[3] = 0u;
                    hdr[4] = 0u; hdr[5] = 0u; hdr[6] = 0u; hdr[7] = 0u;
                    ultra5_prom_write_bytes(off, hdr, 8u);
                    ultra5_prom_write_bytes(off + 8u, line, (uint32)sizeof(line));
                    glm_cnt++;
                }
            }
            ultra5_prom_patch_u32(OF_SRAM_GLM_CNT, glm_cnt);
        }
    }
}

static void of_sram_ih_write(uint32 idx, t_bool used, uint32 phandle, int ide_unit,
                             t_bool is_ramdisk, t_uint64 seek_pos, t_uint64 part_offset)
{
    uint32 off;
    if (idx >= OF_MAX_IHANDLES)
        return;
    off = OF_SRAM_IHANDLES + idx * OF_SRAM_IH_STRIDE;
    ultra5_prom_patch_u32(off + 0u,  used ? 1u : 0u);
    ultra5_prom_patch_u32(off + 4u,  phandle);
    ultra5_prom_patch_u32(off + 8u,  (uint32)(int32)ide_unit);
    ultra5_prom_patch_u32(off + 12u, is_ramdisk ? 1u : 0u);
    ultra5_prom_patch_u64(off + 16u, seek_pos);
    ultra5_prom_patch_u64(off + 24u, part_offset);
}

static void of_serialize_tree_to_prom(void);

static uint32 of_add_node(uint32 parent, const char *name, const char *path)
{
    uint32 id = of_nnodes++;
    OF_NODE *n = &of_nodes[id];
    memset(n, 0, sizeof(*n));
    n->phandle = 0xF0000000u + id;
    /*
     * IEEE 1275 "parent" returns the root package's phandle for top-level
     * nodes; only the root itself has parent 0. FreeBSD 12 sparc64
     * OF_decode_addr() walks "ranges" while OF_parent() != 0, so returning 0
     * for /pci@1f,0 skipped the Sabre ranges and its early uart console
     * faulted on an untranslated PCI address (pa=0xf140003e).
     */
    n->parent = (id == 0) ? 0 : of_nodes[parent].phandle;
    snprintf(n->name, sizeof(n->name), "%s", name);
    snprintf(n->path, sizeof(n->path), "%s", path);
    if (parent != 0 || id != 0) {
        if (of_nodes[parent].child == 0) {
            of_nodes[parent].child = n->phandle;
        } else {
            uint32 cur = of_nodes[parent].child - 0xF0000000u;
            while (of_nodes[cur].peer != 0)
                cur = of_nodes[cur].peer - 0xF0000000u;
            of_nodes[cur].peer = n->phandle;
        }
    }
    return id;
}

static void of_set_prop(uint32 node_id, const char *name, const void *data, uint32 len)
{
    OF_NODE *n = &of_nodes[node_id];
    uint32 i;
    if (len > 1024) len = 1024;
    for (i = 0; i < n->nprops; i++) {
        if (strcmp(n->props[i].name, name) == 0) {
            if (len > 0 && data) memcpy(n->props[i].data, data, len);
            n->props[i].len = len;
            return;
        }
    }
    if (n->nprops < OF_MAX_PROPS) {
        OF_PROP *p = &n->props[n->nprops++];
        snprintf(p->name, sizeof(p->name), "%s", name);
        if (len > 0 && data) memcpy(p->data, data, len);
        p->len = len;
    }
}

static void of_set_str(uint32 node_id, const char *name, const char *val)
{
    of_set_prop(node_id, name, val, (uint32)strlen(val) + 1u);
}

static void of_set_u32(uint32 node_id, const char *name, uint32 val)
{
    uint8 b[4];
    b[0] = (uint8)(val >> 24); b[1] = (uint8)(val >> 16);
    b[2] = (uint8)(val >> 8);  b[3] = (uint8)val;
    of_set_prop(node_id, name, b, 4);
}

static void of_set_u32_arr(uint32 node_id, const char *name, const uint32 *vals, uint32 count)
{
    uint8 b[1024];
    uint32 i;
    if (count > 256u) count = 256u;
    for (i = 0; i < count; i++) {
        b[i * 4u + 0u] = (uint8)(vals[i] >> 24);
        b[i * 4u + 1u] = (uint8)(vals[i] >> 16);
        b[i * 4u + 2u] = (uint8)(vals[i] >> 8);
        b[i * 4u + 3u] = (uint8)vals[i];
    }
    of_set_prop(node_id, name, b, count * 4u);
}

static uint32 of_pci_bswap32(uint32 v)
{
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
           ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
}

static t_uint64 of_pci_cfg_pa(uint32 bus, uint32 dev, uint32 fn, uint32 reg)
{
    return U5_PHYS_PCI_CFG + ((t_uint64)bus << 16) + ((t_uint64)dev << 11) +
           ((t_uint64)fn << 8) + (t_uint64)reg;
}

static uint32 of_pci_cfg_rd32_le(uint32 bus, uint32 dev, uint32 fn, uint32 reg)
{
    t_uint64 v = 0;
    if (!sparc_phys_read(of_pci_cfg_pa(bus, dev, fn, reg), 4u, &v))
        return 0xFFFFFFFFu;
    return of_pci_bswap32((uint32)v);
}

static void of_pci_cfg_wr32_le(uint32 bus, uint32 dev, uint32 fn, uint32 reg, uint32 val)
{
    (void)sparc_phys_write(of_pci_cfg_pa(bus, dev, fn, reg), 4u, (t_uint64)of_pci_bswap32(val));
}

static uint8 of_pci_cfg_rd8(uint32 bus, uint32 dev, uint32 fn, uint32 reg)
{
    t_uint64 v = 0;
    if (!sparc_phys_read(of_pci_cfg_pa(bus, dev, fn, reg), 1u, &v))
        return 0xFFu;
    return (uint8)(v & 0xFFu);
}

static void of_pci_cfg_wr8(uint32 bus, uint32 dev, uint32 fn, uint32 reg, uint8 val)
{
    (void)sparc_phys_write(of_pci_cfg_pa(bus, dev, fn, reg), 1u, (t_uint64)val);
}

static uint16 of_pci_cfg_rd16_le(uint32 bus, uint32 dev, uint32 fn, uint32 reg)
{
    uint32 lo = of_pci_cfg_rd8(bus, dev, fn, reg);
    uint32 hi = of_pci_cfg_rd8(bus, dev, fn, reg + 1u);
    return (uint16)(lo | (hi << 8));
}

static void of_pci_cfg_wr16_le(uint32 bus, uint32 dev, uint32 fn, uint32 reg, uint16 val)
{
    of_pci_cfg_wr8(bus, dev, fn, reg, (uint8)(val & 0xFFu));
    of_pci_cfg_wr8(bus, dev, fn, reg + 1u, (uint8)((val >> 8) & 0xFFu));
}

/*
 * Probe CMD646 Primary/Secondary Master & Slave via real ATA IDENTIFY DEVICE (0xEC)
 * / ATAPI IDENTIFY PACKET DEVICE (0xA1) through live PCI IDE BARs.
 * Results feed both OFW metadata and the scratch SRAM banner/splash tables.
 */
static void of_probe_cmd646_ide(uint32 bus, uint32 dev, uint32 fn)
{
    uint32 bar0 = of_pci_cfg_rd32_le(bus, dev, fn, 0x10u);
    uint32 bar2 = of_pci_cfg_rd32_le(bus, dev, fn, 0x18u);
    uint32 bar4 = of_pci_cfg_rd32_le(bus, dev, fn, 0x20u);
    uint32 cmd_bases[2];
    int unit;

    memset(of_ide_info, 0, sizeof(of_ide_info));
    if ((bar0 & 1u) == 0u || (bar2 & 1u) == 0u)
        return;
    cmd_bases[0] = bar0 & ~0x3u;
    cmd_bases[1] = bar2 & ~0x3u;

    for (unit = 0; unit < 4; unit++) {
        int ch = unit >> 1;
        int drv = unit & 1;
        uint32 base = cmd_bases[ch];
        t_uint64 st = 0, lba1 = 0, lba2 = 0;
        t_bool is_atapi = FALSE;
        uint16 idw[256];
        uint32 i;
        char mdl[41];
        int end;

        (void)sparc_phys_write(U5_PHYS_PCI_IO + base + 6u, 1u, (t_uint64)(0xA0u | ((uint32)drv << 4)));
        (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 7u, 1u, &st);
        if (st == 0xFFu || st == 0x00u)
            continue;
        (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 4u, 1u, &lba1);
        (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 5u, 1u, &lba2);
        if (lba1 == 0x14u && lba2 == 0xEBu) {
            is_atapi = TRUE;
            (void)sparc_phys_write(U5_PHYS_PCI_IO + base + 7u, 1u, 0xA1u);
        } else {
            (void)sparc_phys_write(U5_PHYS_PCI_IO + base + 7u, 1u, 0xECu);
            (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 7u, 1u, &st);
            if (st & 0x01u) {
                (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 4u, 1u, &lba1);
                (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 5u, 1u, &lba2);
                if (lba1 == 0x14u && lba2 == 0xEBu) {
                    is_atapi = TRUE;
                    (void)sparc_phys_write(U5_PHYS_PCI_IO + base + 7u, 1u, 0xA1u);
                }
            }
        }
        (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 7u, 1u, &st);
        if ((st & 0x08u) == 0u) /* DRQ must be asserted */
            continue;
        for (i = 0; i < 256u; i++) {
            t_uint64 w = 0;
            (void)sparc_phys_read(U5_PHYS_PCI_IO + base, 2u, &w);
            idw[i] = (uint16)(w & 0xFFFFu);
        }
        /* Clear latched CMD646 interrupt status cleanly */
        (void)sparc_phys_read(U5_PHYS_PCI_IO + base + 7u, 1u, &st);
        if (bar4 & 1u)
            (void)sparc_phys_write(U5_PHYS_PCI_IO + (bar4 & ~0x3u) + 1u, 1u, 0x0Cu);

        for (i = 0; i < 20u; i++) {
            uint16 w = idw[27u + i];
            mdl[i * 2u + 0u] = (char)(w & 0xFFu);
            mdl[i * 2u + 1u] = (char)((w >> 8) & 0xFFu);
        }
        mdl[40] = '\0';
        for (end = 39; end >= 0 && (mdl[end] == ' ' || mdl[end] == '\0'); end--)
            mdl[end] = '\0';

        {
            uint32 w60 = (((uint32)idw[60] & 0xFFu) << 8) | (((uint32)idw[60] >> 8) & 0xFFu);
            uint32 w61 = (((uint32)idw[61] & 0xFFu) << 8) | (((uint32)idw[61] >> 8) & 0xFFu);
            of_ide_info[unit].present = TRUE;
            of_ide_info[unit].atapi = is_atapi;
            of_ide_info[unit].sectors = w60 | (w61 << 16);
            snprintf(of_ide_info[unit].model, sizeof(of_ide_info[unit].model), "%s", mdl);
        }
    }
    /* Reselect master on both channels cleanly after probing */
    (void)sparc_phys_write(U5_PHYS_PCI_IO + cmd_bases[0] + 6u, 1u, 0xA0u);
    (void)sparc_phys_write(U5_PHYS_PCI_IO + cmd_bases[1] + 6u, 1u, 0xA0u);
}

#if SPARC_MACH_BUS == SPARC_BUS_SABRE
/*
 * Generic Sabre/Simba PCI bus probe & IEEE 1275 OFW node synthesizer.
 * Walks (dev 0..31, fn 0..7) via live PCI config space, probes BAR sizes
 * with 0xFFFFFFFF write/readback, allocates naturally aligned BARs inside
 * the bridge's window, routes INTA..INTD -> INO dynamically, and populates
 * child OFW nodes + bridge interrupt-map entries with zero hardcoded slots.
 */
static void of_probe_simba_bus(uint32 bridge_n, uint32 pci_ph, uint32 bus,
                               const char *bridge_path, t_bool skip_onboard)
{
    uint32 io_cur  = (bus == 2u) ? U5_SIMBA_A_IO_BASE : 0xC400u;
    uint32 io_lim  = (bus == 2u) ? (U5_SIMBA_A_IO_BASE + U5_SIMBA_A_IO_SIZE) : 0x10000u;
    uint32 mem_cur = (bus == 2u) ? U5_SIMBA_A_MEM_BASE : 0xF3000000u;
    uint32 mem_lim = (bus == 2u) ? (U5_SIMBA_A_MEM_BASE + U5_SIMBA_A_MEM_SIZE) : 0xFE000000u;
    t_bool used_io = FALSE, used_mem = FALSE;
    uint32 imap[6 * 16];
    uint32 imap_cnt = 0u;
    static const uint32 imap_mask[4] = { 0x0000FF00u, 0u, 0u, 0x00000007u };
    uint32 dev, fn;

    if (skip_onboard) {
        /* Fixed soldered Simba B onboard devices (1:1.1 HME, 1:2.0 m64B, 1:3.0 IDE);
         * match imap_mask[0] = 0x0000FF00 (dev:fn only, bus bits masked off per [IEEE1275]). */
        imap[imap_cnt * 6u + 0u] = (3u << 11); imap[imap_cnt * 6u + 1u] = 0u; imap[imap_cnt * 6u + 2u] = 0u;
        imap[imap_cnt * 6u + 3u] = 1u; imap[imap_cnt * 6u + 4u] = pci_ph; imap[imap_cnt * 6u + 5u] = ultra5_pci_route_ino(bus, 3u, 1u);
        imap_cnt++;
        imap[imap_cnt * 6u + 0u] = (1u << 11) | (1u << 8); imap[imap_cnt * 6u + 1u] = 0u; imap[imap_cnt * 6u + 2u] = 0u;
        imap[imap_cnt * 6u + 3u] = 1u; imap[imap_cnt * 6u + 4u] = pci_ph; imap[imap_cnt * 6u + 5u] = ultra5_pci_route_ino(bus, 1u, 1u);
        imap_cnt++;
        imap[imap_cnt * 6u + 0u] = (2u << 11); imap[imap_cnt * 6u + 1u] = 0u; imap[imap_cnt * 6u + 2u] = 0u;
        imap[imap_cnt * 6u + 3u] = 1u; imap[imap_cnt * 6u + 4u] = pci_ph; imap[imap_cnt * 6u + 5u] = ultra5_pci_route_ino(bus, 2u, 1u);
        imap_cnt++;
    }

    for (dev = 0u; dev < 32u; dev++) {
        uint8 hdr_type;
        uint32 max_fn = 1u;
        for (fn = 0u; fn < max_fn; fn++) {
            uint32 viddid = of_pci_cfg_rd32_le(bus, dev, fn, 0x00u);
            uint32 vid, did, rev_class, class_code, rev_id;
            uint32 sub_viddid, sub_vid, sub_id, int_pin, ino;
            uint32 reg_arr[35], aa_arr[30];
            uint32 reg_n = 0u, aa_n = 0u, bi;
            uint16 pcmd;
            uint32 phys_hi_cfg = (bus << 16) | (dev << 11) | (fn << 8);
            const char *name_str = NULL;
            const char *dtype_str = NULL;
            char name_buf[32], path_buf[128], compat_buf[64];
            uint32 compat_len, node_n;

            if (viddid == 0xFFFFFFFFu || viddid == 0u)
                continue;
            if (fn == 0u) {
                hdr_type = of_pci_cfg_rd8(bus, dev, fn, 0x0Eu);
                if (hdr_type & 0x80u)
                    max_fn = 8u;
            }
            if (skip_onboard && ((dev == 1u && (fn == 0u || fn == 1u)) ||
                                 (dev == 2u && fn == 0u) ||
                                 (dev == 3u && fn == 0u)))
                continue;

            vid = viddid & 0xFFFFu;
            did = (viddid >> 16) & 0xFFFFu;
            rev_class = of_pci_cfg_rd32_le(bus, dev, fn, 0x08u);
            rev_id = rev_class & 0xFFu;
            class_code = (rev_class >> 8) & 0xFFFFFFu;
            sub_viddid = of_pci_cfg_rd32_le(bus, dev, fn, 0x2Cu);
            sub_vid = sub_viddid & 0xFFFFu;
            sub_id = (sub_viddid >> 16) & 0xFFFFu;
            int_pin = of_pci_cfg_rd8(bus, dev, fn, 0x3Du);
            if (int_pin == 0u || int_pin > 4u)
                int_pin = 1u;
            ino = ultra5_pci_route_ino(bus, dev, int_pin);
            of_pci_cfg_wr8(bus, dev, fn, 0x3Cu, (uint8)ino);

            /* First reg tuple: config space */
            reg_arr[reg_n++] = phys_hi_cfg;
            reg_arr[reg_n++] = 0u; reg_arr[reg_n++] = 0u; reg_arr[reg_n++] = 0u; reg_arr[reg_n++] = 0u;

            pcmd = of_pci_cfg_rd16_le(bus, dev, fn, 0x04u);
            for (bi = 0u; bi < 6u; bi++) {
                uint32 bar_off = 0x10u + bi * 4u;
                uint32 mask, is_io, size_mask, bar_sz, base;
                of_pci_cfg_wr32_le(bus, dev, fn, bar_off, 0xFFFFFFFFu);
                mask = of_pci_cfg_rd32_le(bus, dev, fn, bar_off);
                if (mask == 0u || mask == 0xFFFFFFFFu) {
                    of_pci_cfg_wr32_le(bus, dev, fn, bar_off, 0u);
                    continue;
                }
                is_io = (mask & 1u);
                size_mask = is_io ? (mask & ~0x3u) : (mask & ~0xFu);
                if (size_mask == 0u) {
                    of_pci_cfg_wr32_le(bus, dev, fn, bar_off, 0u);
                    continue;
                }
                bar_sz = (~size_mask) + 1u;
                if (is_io) {
                    base = (io_cur + bar_sz - 1u) & ~(bar_sz - 1u);
                    if (base + bar_sz > io_lim)
                        continue;
                    io_cur = base + bar_sz;
                    of_pci_cfg_wr32_le(bus, dev, fn, bar_off, base | 1u);
                    pcmd |= 0x0001u; /* PCI_COMMAND_IO */
                    used_io = TRUE;
                } else {
                    base = (mem_cur + bar_sz - 1u) & ~(bar_sz - 1u);
                    if (base + bar_sz > mem_lim)
                        continue;
                    mem_cur = base + bar_sz;
                    of_pci_cfg_wr32_le(bus, dev, fn, bar_off, base);
                    pcmd |= 0x0002u; /* PCI_COMMAND_MEM */
                    used_mem = TRUE;
                }
                reg_arr[reg_n++] = (is_io ? 0x01000000u : 0x02000000u) | phys_hi_cfg | bar_off;
                reg_arr[reg_n++] = 0u; reg_arr[reg_n++] = 0u;
                reg_arr[reg_n++] = 0u; reg_arr[reg_n++] = bar_sz;

                aa_arr[aa_n++] = (is_io ? 0x81000000u : 0x82000000u) | phys_hi_cfg | bar_off;
                aa_arr[aa_n++] = 0u; aa_arr[aa_n++] = base;
                aa_arr[aa_n++] = 0u; aa_arr[aa_n++] = bar_sz;
            }
            of_pci_cfg_wr16_le(bus, dev, fn, 0x04u, pcmd);

            if ((class_code >> 8) == 0x0700u)      { name_str = "serial";  dtype_str = "serial"; }
            else if ((class_code >> 8) == 0x0100u) { name_str = "scsi";    dtype_str = "scsi"; }
            else if ((class_code >> 8) == 0x0101u) { name_str = "ide";     dtype_str = "ide"; }
            else if ((class_code >> 8) == 0x0200u) { name_str = "network"; dtype_str = "network"; }
            else if ((class_code >> 8) == 0x0300u) { name_str = "display"; dtype_str = "display"; }
            else {
                snprintf(name_buf, sizeof(name_buf), "pci%x,%x", vid, did);
                name_str = name_buf;
            }

            if (fn == 0u)
                snprintf(path_buf, sizeof(path_buf), "%s/%s@%x", bridge_path, name_str, dev);
            else
                snprintf(path_buf, sizeof(path_buf), "%s/%s@%x,%x", bridge_path, name_str, dev, fn);

            {
                int l1 = snprintf(compat_buf, sizeof(compat_buf), "pci%x,%x", vid, did);
                if (vid == U5_PCI_VID_SYMBIOS && did == U5_PCI_DID_53C875) {
                    static const char glm_c[] = "pci1000,f\0SUNW,glm\0pciclass,010000";
                    memcpy(compat_buf, glm_c, sizeof(glm_c));
                    compat_len = (uint32)sizeof(glm_c);
                    dtype_str = "scsi-2";
                } else if (l1 > 0 && (size_t)l1 + 1u < sizeof(compat_buf)) {
                    int l2 = snprintf(compat_buf + l1 + 1, sizeof(compat_buf) - (size_t)l1 - 1u,
                                      "pciclass,%06x", class_code);
                    compat_len = (uint32)(l1 + 1 + ((l2 > 0) ? (l2 + 1) : 0));
                } else {
                    compat_len = (l1 > 0) ? (uint32)(l1 + 1) : 1u;
                }
            }

            node_n = of_add_node(bridge_n, name_str, path_buf);
            of_set_str(node_n, "name", name_str);
            if (dtype_str)
                of_set_str(node_n, "device_type", dtype_str);
            of_set_prop(node_n, "compatible", compat_buf, compat_len);
            if (vid == U5_PCI_VID_SYMBIOS && did == U5_PCI_DID_53C875) {
                of_set_u32(node_n, "scsi-initiator-id", 7u);
                of_set_u32(node_n, "#address-cells", 2u);
                of_set_u32(node_n, "#size-cells", 0u);
            }
            of_set_u32(node_n, "vendor-id", vid);
            of_set_u32(node_n, "device-id", did);
            of_set_u32(node_n, "subsystem-vendor-id", sub_vid);
            of_set_u32(node_n, "subsystem-id", sub_id);
            of_set_u32(node_n, "revision-id", rev_id);
            of_set_u32(node_n, "class-code", class_code);
            of_set_u32(node_n, "interrupts", int_pin);
            of_set_u32_arr(node_n, "reg", reg_arr, reg_n);
            if (aa_n > 0u)
                of_set_u32_arr(node_n, "assigned-addresses", aa_arr, aa_n);

            if (imap_cnt < 16u) {
                imap[imap_cnt * 6u + 0u] = phys_hi_cfg & 0x0000FF00u;
                imap[imap_cnt * 6u + 1u] = 0u;
                imap[imap_cnt * 6u + 2u] = 0u;
                imap[imap_cnt * 6u + 3u] = int_pin;
                imap[imap_cnt * 6u + 4u] = pci_ph;
                imap[imap_cnt * 6u + 5u] = ino;
                imap_cnt++;
            }
        }
    }

    if (bus == 2u) {
        uint8 de = of_pci_cfg_rd8(0u, 1u, 0u, 0xDEu);
        uint8 df = of_pci_cfg_rd8(0u, 1u, 0u, 0xDFu);
        uint8 cmd = 0u;
        uint32 ranges_a[16];
        uint32 rn = 0u;
        if (used_io) {
            de |= 0x02u; /* APB 2 MB I/O window: 0x200000..0x3FFFFF */
            cmd |= 0x05u; /* IO + BUS_MASTER */
            ranges_a[rn++] = 0x01000000u; ranges_a[rn++] = 0u; ranges_a[rn++] = U5_SIMBA_A_IO_BASE;
            ranges_a[rn++] = 0x01000000u; ranges_a[rn++] = 0u; ranges_a[rn++] = U5_SIMBA_A_IO_BASE;
            ranges_a[rn++] = 0u;          ranges_a[rn++] = U5_SIMBA_A_IO_SIZE;
        }
        if (used_mem) {
            df |= 0x20u; /* APB 512 MB Mem window: 0xA0000000..0xBFFFFFFF */
            cmd |= 0x06u; /* MEM + BUS_MASTER */
            ranges_a[rn++] = 0x02000000u; ranges_a[rn++] = 0u; ranges_a[rn++] = U5_SIMBA_A_MEM_BASE;
            ranges_a[rn++] = 0x02000000u; ranges_a[rn++] = 0u; ranges_a[rn++] = U5_SIMBA_A_MEM_BASE;
            ranges_a[rn++] = 0u;          ranges_a[rn++] = U5_SIMBA_A_MEM_SIZE;
        }
        of_pci_cfg_wr8(0u, 1u, 0u, 0x04u, cmd);
        of_pci_cfg_wr8(0u, 1u, 0u, 0xDEu, de);
        of_pci_cfg_wr8(0u, 1u, 0u, 0xDFu, df);
        if (rn > 0u)
            of_set_u32_arr(bridge_n, "ranges", ranges_a, rn);
    }

    if (imap_cnt > 0u) {
        of_set_u32_arr(bridge_n, "interrupt-map-mask", imap_mask, 4u);
        of_set_u32_arr(bridge_n, "interrupt-map", imap, imap_cnt * 6u);
    }
}
#endif

static void of_build_tree(void)
{
    uint32 root, cpu_n, mem_n, vmem_n, chosen_n, aliases_n, opts_n, oprom_n;
    uint32 su_kbd_parent = 0xFFFFFFFFu;

    of_nnodes = 0;
    of_rd_ph = 0;
    ultra5_prom_patch_u32(0x2024u, 0u);
    ultra5_prom_patch_u64(0x2028u, 0ULL);
    ultra5_prom_zero_scratch();
    ultra5_prom_patch_u64(OF_SRAM_PHYS_NEXT, 0x02000000ULL);
    ultra5_prom_patch_u64(OF_SRAM_VIRT_NEXT, 0x02000000ULL);
    ultra5_prom_patch_u32(OF_SRAM_ALIGN_4M,  0u);

    root = of_add_node(0, SPARC_MACH_OFW_NAME, "/");
    of_set_str(root, "name", SPARC_MACH_OFW_NAME);
    of_set_str(root, "compatible", SPARC_MACH_OFW_NAME);
    of_set_str(root, "model", SPARC_MACH_OFW_MODEL);
    of_set_str(root, "device_type", "upa");
    of_set_u32(root, "#address-cells", 2);
    of_set_u32(root, "#size-cells", 2);
    of_set_u32(root, "clock-frequency", SPARC_MACH_CLOCK_HZ);
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
    /*
     * [US2E]/[SB100SM] Solaris 11 SUNW,UltraSPARC-IIe:cpu_init_tick_freq()
     * reads root "stick-frequency" and panics with "invalid system_clock_freq
     * 0x0" when absent.
     */
    of_set_u32(root, "stick-frequency", SPARC_MACH_CLOCK_HZ);
#endif
    of_set_u32(root, "upa-portid", 0);
    of_set_str(root, "banner-name", SPARC_MACH_BANNER);
    /*
     * OS QUIRK (Solaris 11 sun4u): Solaris 11 unix mlsetup() checks root property
     * "boot-s11-unsupported" before refusing UltraSPARC-IIi CPUs; when present,
     * it prints a warning and continues booting instead of halting.
     */
    of_set_prop(root, "boot-s11-unsupported", NULL, 0);
    {
        uint8 idp[32];
        uint8 csum = 0;
        int k;
        memset(idp, 0, sizeof(idp));
        idp[0] = 0x01; idp[1] = 0x80;
        idp[2] = 0x08; idp[3] = 0x00; idp[4] = 0x20;
        idp[5] = 0xAA; idp[6] = 0x55; idp[7] = SPARC_MACH_IDPROM_MAC5;
        idp[12] = 0x80; idp[13] = 0xAA; idp[14] = 0x55; idp[15] = SPARC_MACH_IDPROM_MAC5;
        for (k = 0; k < 15; k++) csum ^= idp[k];
        idp[15] = csum;
        of_set_prop(root, "idprom", idp, 32);
    }

    cpu_n = of_add_node(root, SPARC_MACH_CPU_NAME, "/" SPARC_MACH_CPU_NAME);
    of_set_str(cpu_n, "name", SPARC_MACH_CPU_NAME);
    of_set_str(cpu_n, "device_type", "cpu");
    of_set_u32(cpu_n, "upa-portid", 0);
    of_set_u32(cpu_n, "clock-frequency", SPARC_MACH_CLOCK_HZ);
    of_set_u32(cpu_n, "dcache-size", 16384);
    of_set_u32(cpu_n, "dcache-line-size", 32);
    of_set_u32(cpu_n, "dcache-associativity", 1);
    of_set_u32(cpu_n, "icache-size", 16384);
    of_set_u32(cpu_n, "icache-line-size", 32);
    of_set_u32(cpu_n, "icache-associativity", 2);
    of_set_u32(cpu_n, "ecache-size", 262144);
    of_set_u32(cpu_n, "ecache-line-size", 64);
    of_set_u32(cpu_n, "ecache-associativity", 1);
    of_set_u32(cpu_n, "#itlb-entries", SPARC_TLB_ENTRIES);
    of_set_u32(cpu_n, "#dtlb-entries", SPARC_TLB_ENTRIES);
    of_set_u32(cpu_n, "sparc-version", 9);
    of_set_u32(cpu_n, "implementation#", (uint32)((SPARC_MACH_VER >> 32) & 0xFFFFu));
    of_set_u32(cpu_n, "mask#", (uint32)((SPARC_MACH_VER >> 24) & 0xFFu));

    mem_n = of_add_node(root, "memory", "/memory");
    of_mem_ph = of_nodes[mem_n].phandle;
    of_set_str(mem_n, "name", "memory");
    of_set_str(mem_n, "device_type", "memory");
    {
        uint32 reg[4] = {
            0, 0,
            (uint32)(sparc_mem_size >> 32),
            (uint32)(sparc_mem_size & 0xFFFFFFFFULL)
        };
        uint8 b[16];
        int i;
        for (i = 0; i < 4; i++) {
            b[i*4+0] = (uint8)(reg[i] >> 24); b[i*4+1] = (uint8)(reg[i] >> 16);
            b[i*4+2] = (uint8)(reg[i] >> 8);  b[i*4+3] = (uint8)reg[i];
        }
        of_set_prop(mem_n, "reg", b, 16);
        of_set_prop(mem_n, "available", b, 16);
    }

    vmem_n = of_add_node(root, "virtual-memory", "/virtual-memory");
    of_vmem_ph = of_nodes[vmem_n].phandle;
    of_set_str(vmem_n, "name", "virtual-memory");
    {
        uint32 avail[4] = { 0, 0x02000000u, 0, 0xDE000000u };
        uint8 b[16];
        int i;
        for (i = 0; i < 4; i++) {
            b[i*4+0] = (uint8)(avail[i] >> 24); b[i*4+1] = (uint8)(avail[i] >> 16);
            b[i*4+2] = (uint8)(avail[i] >> 8);  b[i*4+3] = (uint8)avail[i];
        }
        of_set_prop(vmem_n, "available", b, 16);
    }

    chosen_n = of_add_node(root, "chosen", "/chosen");
    of_chosen_id = chosen_n;
    of_set_str(chosen_n, "name", "chosen");
    {
        const char *ba = getenv("SPARC_BOOTARGS");
        of_set_str(chosen_n, "bootargs", ba ? ba : "");
    }
    of_set_u32(chosen_n, "stdin", OF_IH_STDIN);
    of_set_u32(chosen_n, "stdout", OF_IH_STDOUT);
    of_set_u32(chosen_n, "memory", OF_IH_MEMORY);
    of_set_u32(chosen_n, "mmu", OF_IH_MMU);

    aliases_n = of_add_node(root, "aliases", "/aliases");
    of_set_str(aliases_n, "name", "aliases");
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
    of_set_str(aliases_n, "ttya", "/pci@1f,0/pci@1,1/ebus@1/se@14,400000:a");
    of_set_str(aliases_n, "ttyb", "/pci@1f,0/pci@1,1/ebus@1/se@14,400000:b");
    of_set_str(aliases_n, "disk", "/pci@1f,0/pci@1,1/ide@3/disk@0,0");
    of_set_str(aliases_n, "cdrom", "/pci@1f,0/pci@1,1/ide@3/cdrom@2,0:f");
    of_set_str(aliases_n, "net", "/pci@1f,0/pci@1,1/network@1,1");
    of_set_str(aliases_n, "screen", "/pci@1f,0/pci@1,1/SUNW,m64B@2");
#elif SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
    of_set_str(aliases_n, "ttya", "/pci@1f,0/ebus@c/se@14,400000:a");
    of_set_str(aliases_n, "ttyb", "/pci@1f,0/ebus@c/se@14,400000:b");
    of_set_str(aliases_n, "disk", "/pci@1f,0/ide@d/disk@0,0");
    of_set_str(aliases_n, "cdrom", "/pci@1f,0/ide@d/cdrom@2,0:f");
    of_set_str(aliases_n, "net", "/pci@1f,0/network@c,1");
    of_set_str(aliases_n, "screen", "/pci@1f,0/SUNW,m64B@2");
#endif
    of_set_str(aliases_n, "host", "/hostfs");
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
    of_set_str(aliases_n, "keyboard", "/pci@1f,0/pci@1,1/ebus@1/su@14,3083f8");
    of_set_str(aliases_n, "mouse", "/pci@1f,0/pci@1,1/ebus@1/su@14,3062f8");
#elif SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
    of_set_str(aliases_n, "keyboard", "/pci@1f,0/ebus@c/su@14,3083f8");
    of_set_str(aliases_n, "mouse", "/pci@1f,0/ebus@c/su@14,3062f8");
#endif

    opts_n = of_add_node(root, "options", "/options");
    of_set_str(opts_n, "name", "options");
    /* Keep input-device on ttya until full Sun Type 5 kbd/mouse su protocol is wired;
       SDL2 window keystrokes are forwarded to ttya RX via ultra5_se_inject_rx(). */
    of_set_str(opts_n, "input-device", "ttya");
    of_set_str(opts_n, "output-device", ultra5_m64_screen_console() ? "screen" : "ttya");
    of_set_str(opts_n, "boot-device", "disk net");
    of_set_str(opts_n, "ttya-ignore-cd", "true");
    of_set_str(opts_n, "ttyb-ignore-cd", "true");
    of_set_str(opts_n, "ttya-mode", "9600,8,n,1,-");
    of_set_str(opts_n, "ttyb-mode", "9600,8,n,1,-");
    /*
     * [OBP3] Default Sun 1152x900 text console dimensions in /options NVRAM.
     * FreeBSD 12.4 sparc64 machfb_init() queries "screen-#rows" and
     * "screen-#columns" from /options and aborts attach with ENXIO if absent.
     */
    of_set_str(opts_n, "screen-#rows", "34");
    of_set_str(opts_n, "screen-#columns", "80");

    oprom_n = of_add_node(root, "openprom", "/openprom");
    of_set_str(oprom_n, "name", "openprom");
    of_set_str(oprom_n, "model", "SUNW,3.11");
    of_set_prop(oprom_n, "aligned-allocator", NULL, 0);

#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    {
        /*
         * [US12]/[Z8530]/[FAS366]/[STP2002QFP] Sun Ultra 1 / 1E / 2 SysIO SBus
         * bridge at UPA portid 0x1F (PA 0x1FE00000000 regs, slots 0..15 at
         * 0x1FF00000000 + (slot << 28)).
         */
        uint32 sbus_n, zs_n, eeprom_n, auxio_n, scsi_n, sd_n, net_n;
        uint32 sbus_ph;
        uint8 mac[6] = { 0x08, 0x00, 0x20, 0xAA, 0x55, SPARC_MACH_IDPROM_MAC5 };

        sbus_n = of_add_node(root, "sbus", "/sbus@1f,0");
        sbus_ph = of_nodes[sbus_n].phandle;
        of_set_str(sbus_n, "name", "sbus");
        of_set_str(sbus_n, "device_type", "sbus");
        of_set_str(sbus_n, "compatible", "SUNW,sbus");
        of_set_u32(sbus_n, "#address-cells", 2);
        of_set_u32(sbus_n, "#size-cells", 1);
        of_set_u32(sbus_n, "#interrupt-cells", 1);
        of_set_u32(sbus_n, "upa-portid", 0x1Fu);
        of_set_u32(sbus_n, "clock-frequency", 25000000u);
        of_set_u32(sbus_n, "slot-address-bits", 28u);
        of_set_u32(sbus_n, "burst-sizes", 0x3Fu);
        of_set_u32(sbus_n, "slave-burst-sizes", 0x3Fu);
        of_set_u32(sbus_n, "up-burst-sizes", 0x3Fu);
        of_set_u32(sbus_n, "address", (uint32)(U5_OFW_EEPROM_VA + 0x4000ULL));
        {
            static const uint32 sb_reg[4] = {
                0x000001FEu, 0x00000000u, 0u, 0x00005000u
            };
            static const uint32 sb_vdma[2] = { 0xC0000000u, 0x20000000u };
            static const uint32 sb_ranges[10] = {
                0x0Eu, 0x00000000u,  0x000001FFu, 0xE0000000u,  0x10000000u,
                0x0Fu, 0x00000000u,  0x000001FFu, 0xF0000000u,  0x10000000u
            };
            static const uint32 sb_imap_mask[3] = { 0x0Fu, 0x0FF00000u, 0x00000007u };
            uint32 sb_imap[15];
            sb_imap[0]  = 0x0Eu; sb_imap[1]  = 0x08800000u; sb_imap[2]  = 1u;
            sb_imap[3]  = sbus_ph; sb_imap[4]  = 0x20u; /* SBUS_INO_SCSI */
            sb_imap[5]  = 0x0Eu; sb_imap[6]  = 0x08C00000u; sb_imap[7]  = 1u;
            sb_imap[8]  = sbus_ph; sb_imap[9]  = 0x21u; /* SBUS_INO_ETH */
            sb_imap[10] = 0x0Fu; sb_imap[11] = 0x01100000u; sb_imap[12] = 1u;
            sb_imap[13] = sbus_ph; sb_imap[14] = 0x28u; /* SBUS_INO_ZS */
            of_set_u32_arr(sbus_n, "reg", sb_reg, 4);
            of_set_u32_arr(sbus_n, "virtual-dma", sb_vdma, 2);
            of_set_u32_arr(sbus_n, "ranges", sb_ranges, 10);
            {
                /*
                 * [US12]/[NETBSD-SPARC64] SysIO error & environmental INOs
                 * (IGN 0x1F << 6 | INO): UE=0x34, CE=0x35, SBusErr=0x36,
                 * PowerFail=0x24, OverTemp/Thermal=0x2A. FreeBSD 12.4
                 * sbus_attach allocates rid=4 as thermal and checks
                 * INTVEC(reg[0x3038]) == rid4. Linux sparc64 rejects 0x2E
                 * as an invalid SYSIO INO.
                 */
                static const uint32 sb_ints[5] = { 0x7F4u, 0x7F5u, 0x7F6u, 0x7E4u, 0x7EAu };
                of_set_u32_arr(sbus_n, "interrupts", sb_ints, 5);
            }
            of_set_u32_arr(sbus_n, "interrupt-map-mask", sb_imap_mask, 3);
            of_set_u32_arr(sbus_n, "interrupt-map", sb_imap, 15);
        }

        zs_n = of_add_node(sbus_n, "zs", "/sbus@1f,0/zs@f,1100000");
        of_stdout_ph = of_nodes[zs_n].phandle;
        of_set_str(zs_n, "name", "zs");
        of_set_str(zs_n, "device_type", "serial");
        of_set_u32(zs_n, "interrupts", 0x28u);
        of_set_prop(zs_n, "port-a-ignore-cd", NULL, 0);
        of_set_prop(zs_n, "port-b-ignore-cd", NULL, 0);
        {
            static const uint32 zs_reg[3] = { 0x0Fu, 0x01100000u, 0x00000008u };
            of_set_u32_arr(zs_n, "reg", zs_reg, 3);
        }

        eeprom_n = of_add_node(sbus_n, "eeprom", "/sbus@1f,0/eeprom@f,1200000");
        of_set_str(eeprom_n, "name", "eeprom");
        of_set_str(eeprom_n, "model", "mk48t59");
        of_set_u32(eeprom_n, "address", (uint32)U5_OFW_EEPROM_VA);
        {
            static const uint32 eep_reg[3] = { 0x0Fu, 0x01200000u, 0x00002000u };
            of_set_u32_arr(eeprom_n, "reg", eep_reg, 3);
        }

        auxio_n = of_add_node(sbus_n, "auxio", "/sbus@1f,0/auxio@f,1900000");
        of_set_str(auxio_n, "name", "auxio");
        of_set_u32(auxio_n, "address", (uint32)(U5_OFW_EEPROM_VA + 0x2000ULL));
        {
            static const uint32 aux_reg[3] = { 0x0Fu, 0x01900000u, 0x00000001u };
            of_set_u32_arr(auxio_n, "reg", aux_reg, 3);
        }

#if SPARC_MACH_HAS_FAS
        scsi_n = of_add_node(sbus_n, "SUNW,fas", "/sbus@1f,0/SUNW,fas@e,8800000");
        of_set_str(scsi_n, "name", "SUNW,fas");
        of_set_str(scsi_n, "compatible", "SUNW,fas");
        of_set_u32(scsi_n, "#address-cells", 2);
        of_set_u32(scsi_n, "#size-cells", 0);
        of_set_u32(scsi_n, "clock-frequency", 40000000u);
        of_set_u32(scsi_n, "hm-rev", 0x22u);
        of_set_u32(scsi_n, "interrupts", 0x20u);
        {
            static const uint32 fas_reg[6] = {
                0x0Eu, 0x08800000u, 0x00000010u,
                0x0Eu, 0x08810000u, 0x00000040u
            };
            of_set_u32_arr(scsi_n, "reg", fas_reg, 6);
        }
        sd_n = of_add_node(scsi_n, "sd", "/sbus@1f,0/SUNW,fas@e,8800000/sd");
        of_set_str(chosen_n, "bootpath", "/sbus@1f,0/SUNW,fas@e,8800000/sd@6,0:f");
        of_set_str(aliases_n, "disk", "/sbus@1f,0/SUNW,fas@e,8800000/sd@0,0");
        of_set_str(aliases_n, "cdrom", "/sbus@1f,0/SUNW,fas@e,8800000/sd@6,0:f");
#else
        {
            uint32 dma_n = of_add_node(sbus_n, "espdma", "/sbus@1f,0/espdma@e,8400000");
            static const uint32 dma_reg[3] = { 0x0Eu, 0x08400000u, 0x00000010u };
            of_set_str(dma_n, "name", "espdma");
            of_set_u32(dma_n, "#address-cells", 2);
            of_set_u32(dma_n, "#size-cells", 1);
            of_set_u32_arr(dma_n, "reg", dma_reg, 3);
            scsi_n = of_add_node(dma_n, "esp", "/sbus@1f,0/espdma@e,8400000/esp@e,8800000");
        }
        of_set_str(scsi_n, "name", "esp");
        of_set_str(scsi_n, "compatible", "SUNW,esp");
        of_set_u32(scsi_n, "#address-cells", 2);
        of_set_u32(scsi_n, "#size-cells", 0);
        of_set_u32(scsi_n, "clock-frequency", 40000000u);
        of_set_u32(scsi_n, "interrupts", 0x20u);
        {
            static const uint32 esp_reg[3] = { 0x0Eu, 0x08800000u, 0x00000040u };
            of_set_u32_arr(scsi_n, "reg", esp_reg, 3);
        }
        sd_n = of_add_node(scsi_n, "sd", "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd");
        of_set_str(chosen_n, "bootpath", "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd@6,0:f");
        of_set_str(aliases_n, "disk", "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd@0,0");
        of_set_str(aliases_n, "cdrom", "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd@6,0:f");
#endif
        of_cd_ph = of_nodes[sd_n].phandle;
        of_disk_ph = of_nodes[sd_n].phandle;
        of_set_str(scsi_n, "device_type", "scsi");
        of_set_str(sd_n, "name", "sd");
        of_set_str(sd_n, "device_type", "block");
        of_set_str(sd_n, "compatible", "sd");

#if SPARC_MACH_HAS_HME
        net_n = of_add_node(sbus_n, "SUNW,hme", "/sbus@1f,0/SUNW,hme@e,8c00000");
        of_set_str(net_n, "name", "SUNW,hme");
        of_set_str(net_n, "compatible", "SUNW,hme");
        of_set_u32(net_n, "hm-rev", 0x22u);
        of_set_u32(net_n, "interrupts", 0x21u);
        of_set_u32(net_n, "address-bits", 48u);
        of_set_prop(net_n, "local-mac-address", mac, 6);
        {
            static const uint32 hme_reg[15] = {
                0x0Eu, 0x08C00000u, 0x00000108u,
                0x0Eu, 0x08C02000u, 0x00002000u,
                0x0Eu, 0x08C04000u, 0x00002000u,
                0x0Eu, 0x08C06000u, 0x00002000u,
                0x0Eu, 0x08C07000u, 0x00000020u
            };
            of_set_u32_arr(net_n, "reg", hme_reg, 15);
        }
        of_set_str(aliases_n, "net", "/sbus@1f,0/SUNW,hme@e,8c00000");
#else
        {
            uint32 ledma_n = of_add_node(sbus_n, "ledma", "/sbus@1f,0/ledma@e,8400010");
            static const uint32 ledma_reg[3] = { 0x0Eu, 0x08400010u, 0x00000020u };
            of_set_str(ledma_n, "name", "ledma");
            of_set_u32(ledma_n, "#address-cells", 2);
            of_set_u32(ledma_n, "#size-cells", 1);
            of_set_u32(ledma_n, "burst-sizes", 0x3Fu);
            of_set_str(ledma_n, "cable-selection", "tpe");
            of_set_u32_arr(ledma_n, "reg", ledma_reg, 3);
            net_n = of_add_node(ledma_n, "le", "/sbus@1f,0/ledma@e,8400010/le@e,8c00000");
        }
        of_set_str(net_n, "name", "le");
        of_set_u32(net_n, "interrupts", 0x21u);
        of_set_u32(net_n, "address-bits", 48u);
        of_set_u32(net_n, "busmaster-regval", 0x00000007u);
        of_set_prop(net_n, "local-mac-address", mac, 6);
        {
            static const uint32 le_reg[3] = { 0x0Eu, 0x08C00000u, 0x00000004u };
            of_set_u32_arr(net_n, "reg", le_reg, 3);
        }
        of_set_str(aliases_n, "net", "/sbus@1f,0/ledma@e,8400010/le@e,8c00000");
#endif
        of_set_str(net_n, "device_type", "network");
        of_set_str(aliases_n, "ttya", "/sbus@1f,0/zs@f,1100000:a");
        of_set_str(aliases_n, "ttyb", "/sbus@1f,0/zs@f,1100000:b");
    }
#elif SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
    {
        /*
         * [US2I]/[SB100SM]/[SB150SM] Sun Blade 100/150 Hummingbird (108e:a001)
         * shares Sabre's PA map (0x1FE00000000 / 0x1FE01000000 / 0x1FF00000000)
         * with PCI bus 0 devices attached directly under /pci@1f,0 (no Simba).
         * Expose the simulated PCIO/HME/Mach64/CMD646 PCI IDs so guest drivers
         * match the simulator's implemented register sets cleanly.
         */
        uint32 pci_n, ebus_n, eeprom_n, se_n, su_n, ide_n, disk_n, cd_n, net_n, m64_n;
        uint32 pci_ph;
        uint8 mac[6] = { 0x08, 0x00, 0x20, 0xAA, 0x55, SPARC_MACH_IDPROM_MAC5 };
        pci_n = of_add_node(root, "pci", "/pci@1f,0");
        pci_ph = of_nodes[pci_n].phandle;
        of_set_str(pci_n, "name", "pci");
        of_set_str(pci_n, "device_type", "pci");
        of_set_str(pci_n, "compatible", "pci108e,a001");
        /* OS QUIRK (Linux 7.0 sparc64): irq_trans_init matches model "SUNW,sabre"
         * on /pci@1f,0; "SUNW,hummingbird" leaves ebus children (su/se) on irq=1. */
        of_set_str(pci_n, "model", "SUNW,sabre");
        of_set_u32(pci_n, "#address-cells", 3);
        of_set_u32(pci_n, "#size-cells", 2);
        of_set_u32(pci_n, "#interrupt-cells", 1);
        of_set_u32(pci_n, "upa-portid", 0x1Fu);
        of_set_u32(pci_n, "clock-frequency", 33000000u);
        of_set_prop(pci_n, "no-streaming-cache", NULL, 0);
        {
            static const uint32 bus_r[2] = { 0u, 0u };
            static const uint32 vdma[2] = { 0xC0000000u, 0x20000000u };
            static const uint32 hb_reg[12] = {
                0x000001FEu, 0x00000000u, 0u, 0x00010000u,
                0x000001FEu, 0x01000000u, 0u, 0x01000000u,
                0x000001FEu, 0x00000000u, 0u, 0x00010000u
            };
            static const uint32 hb_ranges[21] = {
                0x00000000u, 0u, 0u,  0x000001FEu, 0x01000000u,  0u, 0x01000000u,
                0x01000000u, 0u, 0u,  0x000001FEu, 0x02000000u,  0u, 0x01000000u,
                0x02000000u, 0u, 0u,  0x000001FFu, 0x00000000u,  1u, 0x00000000u
            };
            static const uint32 hb_ints[4] = { 0x7F0u, 0x7EEu, 0x7EFu, 0x7E5u };
            static const uint32 hb_avail[10] = {
                0x01000000u, 0u, 0x00010000u,  0u, 0x00FF0000u,
                0x02000000u, 0u, 0x00000000u,  0u, 0xDF000000u
            };
            static const uint32 hb_imap_mask[4] = { 0x0000FF00u, 0u, 0u, 0x00000007u };
            uint32 hb_imap[18];
            hb_imap[0]  = 0x00006800u; hb_imap[1]  = 0u; hb_imap[2]  = 0u;
            hb_imap[3]  = 1u; hb_imap[4]  = pci_ph; hb_imap[5]  = U5_INO_IDE;
            hb_imap[6]  = 0x00006100u; hb_imap[7]  = 0u; hb_imap[8]  = 0u;
            hb_imap[9]  = 1u; hb_imap[10] = pci_ph; hb_imap[11] = U5_INO_HME;
            hb_imap[12] = 0x00001000u; hb_imap[13] = 0u; hb_imap[14] = 0u;
            hb_imap[15] = 1u; hb_imap[16] = pci_ph; hb_imap[17] = 0x22u;
            of_set_u32_arr(pci_n, "bus-range", bus_r, 2);
            of_set_u32_arr(pci_n, "virtual-dma", vdma, 2);
            of_set_u32_arr(pci_n, "reg", hb_reg, 12);
            of_set_u32_arr(pci_n, "ranges", hb_ranges, 21);
            of_set_u32_arr(pci_n, "available", hb_avail, 10);
            of_set_u32_arr(pci_n, "interrupts", hb_ints, 4);
            of_set_u32_arr(pci_n, "interrupt-map-mask", hb_imap_mask, 4);
            of_set_u32_arr(pci_n, "interrupt-map", hb_imap, 18);
        }

        ebus_n = of_add_node(pci_n, "ebus", "/pci@1f,0/ebus@c");
        su_kbd_parent = ebus_n;
        of_set_str(ebus_n, "name", "ebus");
        of_set_str(ebus_n, "compatible", "pci108e,1000");
        of_set_u32(ebus_n, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(ebus_n, "device-id", U5_PCI_DID_EBUS2);
        of_set_u32(ebus_n, "revision-id", 0x01u);
        of_set_u32(ebus_n, "class-code", 0x068000u);
        of_set_u32(ebus_n, "#address-cells", 2);
        of_set_u32(ebus_n, "#size-cells", 1);
        of_set_u32(ebus_n, "#interrupt-cells", 1);
        {
            static const uint32 ebus_reg[15] = {
                0x00006000u, 0u, 0u, 0u, 0u,
                0x02006010u, 0u, 0u, 0u, 0x01000000u,
                0x02006014u, 0u, 0u, 0u, 0x01000000u
            };
            static const uint32 ebus_aa[10] = {
                0x82006010u, 0u, U5_EBUS_BAR0_BASE, 0u, 0x01000000u,
                0x82006014u, 0u, U5_EBUS_BAR1_BASE, 0u, 0x01000000u
            };
            static const uint32 ebus_ranges[12] = {
                0x10u, 0x00000000u, 0x82006010u, 0u, U5_EBUS_BAR0_BASE, 0x01000000u,
                0x14u, 0x00000000u, 0x82006014u, 0u, U5_EBUS_BAR1_BASE, 0x01000000u
            };
            static const uint32 ebus_imap_mask[3] = { 0x1Fu, 0x00FFFFFFu, 0x00000007u };
            uint32 ebus_imap[25];
            ebus_imap[0]  = 0x14u; ebus_imap[1]  = 0x00400000u; ebus_imap[2]  = 1u;
            ebus_imap[3]  = pci_ph; ebus_imap[4]  = U5_INO_SE;
            ebus_imap[5]  = 0x14u; ebus_imap[6]  = 0x003062F8u; ebus_imap[7]  = 1u;
            ebus_imap[8]  = pci_ph; ebus_imap[9]  = U5_INO_SU_MSE;
            ebus_imap[10] = 0x14u; ebus_imap[11] = 0x003083F8u; ebus_imap[12] = 1u;
            ebus_imap[13] = pci_ph; ebus_imap[14] = U5_INO_SU_KBD;
            ebus_imap[15] = 0x14u; ebus_imap[16] = 0x00200000u; ebus_imap[17] = 1u;
            ebus_imap[18] = pci_ph; ebus_imap[19] = U5_INO_CS4231_REC;
            ebus_imap[20] = 0x14u; ebus_imap[21] = 0x00200000u; ebus_imap[22] = 2u;
            ebus_imap[23] = pci_ph; ebus_imap[24] = U5_INO_CS4231_PLAY;
            of_set_u32_arr(ebus_n, "reg", ebus_reg, 15);
            of_set_u32_arr(ebus_n, "assigned-addresses", ebus_aa, 10);
            of_set_u32_arr(ebus_n, "ranges", ebus_ranges, 12);
            of_set_u32_arr(ebus_n, "interrupt-map-mask", ebus_imap_mask, 3);
            of_set_u32_arr(ebus_n, "interrupt-map", ebus_imap, 25);
        }

        eeprom_n = of_add_node(ebus_n, "eeprom", "/pci@1f,0/ebus@c/eeprom@14,0");
        of_set_str(eeprom_n, "name", "eeprom");
        of_set_str(eeprom_n, "model", "mk48t59");
        of_set_u32(eeprom_n, "address", (uint32)U5_OFW_EEPROM_VA);
        {
            static const uint32 eep_reg[3] = { 0x14u, 0x000000u, 0x2000u };
            of_set_u32_arr(eeprom_n, "reg", eep_reg, 3);
        }

        se_n = of_add_node(ebus_n, "se", "/pci@1f,0/ebus@c/se@14,400000");
        of_stdout_ph = of_nodes[se_n].phandle;
        of_set_str(se_n, "name", "se");
        of_set_str(se_n, "device_type", "serial");
        of_set_str(se_n, "compatible", "sab82532");
        {
            static const uint32 se_reg[3] = { 0x14u, 0x400000u, 0x80u };
            of_set_u32_arr(se_n, "reg", se_reg, 3);
        }
        of_set_u32(se_n, "interrupts", 1u);
        of_set_prop(se_n, "port-a-ignore-cd", NULL, 0);
        of_set_prop(se_n, "port-b-ignore-cd", NULL, 0);

        su_n = of_add_node(ebus_n, "su", "/pci@1f,0/ebus@c/su@14,3062f8");
        of_set_str(su_n, "name", "su");
        of_set_str(su_n, "device_type", "serial");
        {
            static const uint32 su_reg[3] = { 0x14u, 0x3062F8u, 0x8u };
            of_set_u32_arr(su_n, "reg", su_reg, 3);
        }
        of_set_u32(su_n, "interrupts", 1u);
        of_set_prop(su_n, "mouse", NULL, 0);

        ide_n = of_add_node(pci_n, "ide", "/pci@1f,0/ide@d");
        of_set_str(ide_n, "name", "ide");
        of_set_str(ide_n, "device_type", "ide");
        of_set_str(ide_n, "compatible", "pci1095,646");
        of_set_u32(ide_n, "vendor-id", U5_PCI_VID_CMD);
        of_set_u32(ide_n, "device-id", U5_PCI_DID_CMD646);
        of_set_u32(ide_n, "revision-id", 0x03u);
        of_set_u32(ide_n, "class-code", 0x01018Fu);
        of_set_u32(ide_n, "#address-cells", 2);
        of_set_u32(ide_n, "#size-cells", 0);
        {
            static const uint32 ide_reg[30] = {
                0x00006800u, 0u, 0u, 0u, 0u,
                0x01006810u, 0u, 0u, 0u, 8u,
                0x01006814u, 0u, 0u, 0u, 4u,
                0x01006818u, 0u, 0u, 0u, 8u,
                0x0100681Cu, 0u, 0u, 0u, 4u,
                0x01006820u, 0u, 0u, 0u, 16u
            };
            static const uint32 ide_aa[25] = {
                0x81006810u, 0u, 0x01F0u, 0u, 8u,
                0x81006814u, 0u, 0x03F4u, 0u, 4u,
                0x81006818u, 0u, 0x0170u, 0u, 8u,
                0x8100681Cu, 0u, 0x0374u, 0u, 4u,
                0x81006820u, 0u, 0xC000u, 0u, 16u
            };
            of_set_u32_arr(ide_n, "reg", ide_reg, 30);
            of_set_u32_arr(ide_n, "assigned-addresses", ide_aa, 25);
        }
        of_set_u32(ide_n, "interrupts", 1u);

        disk_n = of_add_node(ide_n, "disk", "/pci@1f,0/ide@d/disk");
        of_disk_ph = of_nodes[disk_n].phandle;
        of_set_str(disk_n, "name", "disk");
        of_set_str(disk_n, "device_type", "block");
        of_set_str(disk_n, "compatible", "dad");
        of_set_str(disk_n, "class_prop", "dada");
        of_set_u32(disk_n, "target", 0u);
        of_set_u32(disk_n, "lun", 0u);
        {
            static const uint32 d_reg[2] = { 0u, 0u };
            of_set_u32_arr(disk_n, "reg", d_reg, 2);
        }

        cd_n = of_add_node(ide_n, "cdrom", "/pci@1f,0/ide@d/cdrom");
        of_cd_ph = of_nodes[cd_n].phandle;
        of_set_str(cd_n, "name", "cdrom");
        of_set_str(cd_n, "device_type", "block");
        /* OS QUIRK (Solaris 8/9/10 CD boot): ufsboot requires compatible="sd",
         * class_prop="atapi", target/lun, and reg={2,0} to load cdrom@2,0:b. */
        of_set_str(cd_n, "compatible", "sd");
        of_set_str(cd_n, "class_prop", "atapi");
        of_set_u32(cd_n, "target", 2u);
        of_set_u32(cd_n, "lun", 0u);
        {
            static const uint32 cd_reg[2] = { 2u, 0u };
            of_set_u32_arr(cd_n, "reg", cd_reg, 2);
        }

        net_n = of_add_node(pci_n, "network", "/pci@1f,0/network@c,1");
        of_set_str(net_n, "name", "network");
        of_set_str(net_n, "device_type", "network");
        of_set_str(net_n, "compatible", "SUNW,hme");
        of_set_str(net_n, "model", "SUNW,cheerio");
        of_set_u32(net_n, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(net_n, "device-id", U5_PCI_DID_HME);
        of_set_u32(net_n, "revision-id", 0x01u);
        of_set_u32(net_n, "hm-rev", 0xC1u);
        of_set_u32(net_n, "address-bits", 48u);
        of_set_u32(net_n, "max-frame-size", 16384u);
        of_set_u32(net_n, "class-code", 0x020000u);
        {
            static const uint32 net_reg[10] = {
                0x00006100u, 0u, 0u, 0u, 0u,
                0x02006110u, 0u, 0u, 0u, 0x8000u
            };
            static const uint32 net_aa[5] = {
                0x82006110u, 0u, U5_HME_BAR0_BASE, 0u, 0x8000u
            };
            of_set_u32_arr(net_n, "reg", net_reg, 10);
            of_set_u32_arr(net_n, "assigned-addresses", net_aa, 5);
        }
        of_set_u32(net_n, "interrupts", 1u);
        of_set_prop(net_n, "local-mac-address", mac, 6);

        m64_n = of_add_node(pci_n, "SUNW,m64B", "/pci@1f,0/SUNW,m64B@2");
        of_set_str(m64_n, "name", "SUNW,m64B");
        of_set_str(m64_n, "device_type", "display");
        of_set_str(m64_n, "compatible", "SUNW,m64B");
        of_set_str(m64_n, "model", "ATY,GT-B");
        of_set_u32(m64_n, "vendor-id", U5_PCI_VID_ATI);
        of_set_u32(m64_n, "device-id", U5_PCI_DID_M64);
        of_set_u32(m64_n, "revision-id", 0x9Au);
        of_set_u32(m64_n, "class-code", 0x030000u);
        of_set_u32(m64_n, "width", 1152u);
        of_set_u32(m64_n, "height", 900u);
        of_set_u32(m64_n, "depth", 8u);
        of_set_u32(m64_n, "linebytes", 1152u);
        of_set_str(m64_n, "character-set", "ISO8859-1");
        of_set_u32(m64_n, "interrupts", 1u);
        {
            static const uint32 m64_reg[10] = {
                0x00001000u, 0u, 0u, 0u, 0u,
                0x02001010u, 0u, 0u, 0u, U5_M64_BAR0_SIZE
            };
            static const uint32 m64_aa[5] = {
                0x82001010u, 0u, U5_M64_BAR0_BASE, 0u, U5_M64_BAR0_SIZE
            };
            of_set_u32_arr(m64_n, "reg", m64_reg, 10);
            of_set_u32_arr(m64_n, "assigned-addresses", m64_aa, 5);
        }

        if (ultra5_mser_is_enabled()) {
            uint32 mser_n = of_add_node(simba_b, "serial", "/pci@1f,0/pci@1,1/serial@4");
            static const uint32 mser_reg[15] = {
                0x00012000u, 0u, 0u, 0u, 0u,
                0x01012010u, 0u, 0u, 0u, 0x20u,
                0x01012014u, 0u, 0u, 0u, 0x20u
            };
            static const uint32 mser_aa[10] = {
                0x81012010u, 0u, U5_MSER_BAR0_BASE, 0u, 0x20u,
                0x81012014u, 0u, U5_MSER_BAR1_BASE, 0u, 0x20u
            };
            static const char mser_compat[] = "pci1415,9501\0pciclass,070002\0";
            of_set_str(mser_n, "name", "serial");
            of_set_str(mser_n, "device_type", "serial");
            of_set_prop(mser_n, "compatible", mser_compat, (uint32)sizeof(mser_compat));
            of_set_u32(mser_n, "vendor-id", U5_PCI_VID_OXFORD);
            of_set_u32(mser_n, "device-id", U5_PCI_DID_OX954);
            of_set_u32(mser_n, "subsystem-vendor-id", U5_PCI_VID_OXFORD);
            of_set_u32(mser_n, "subsystem-id", 0x0000u);
            of_set_u32(mser_n, "revision-id", 0x01u);
            of_set_u32(mser_n, "class-code", 0x070002u);
            of_set_u32(mser_n, "interrupts", 1u);
            of_set_u32_arr(mser_n, "reg", mser_reg, 15);
            of_set_u32_arr(mser_n, "assigned-addresses", mser_aa, 10);
        }

        of_set_str(chosen_n, "bootpath", "/pci@1f,0/ide@d/cdrom@2,0:f");
        of_set_str(aliases_n, "disk", "/pci@1f,0/ide@d/disk@0,0");
        of_set_str(aliases_n, "cdrom", "/pci@1f,0/ide@d/cdrom@2,0:f");
        of_set_str(aliases_n, "ttya", "/pci@1f,0/ebus@c/se@14,400000:a");
        of_set_str(aliases_n, "net", "/pci@1f,0/network@c,1");

        /*
         * [SB100SM] Solaris 9 SUNW,Sun-Blade-100 post_startup() requires the
         * "isa" driver (ALi M1533/M1535D+ southbridge node) to exist in the tree.
         */
        {
            uint32 isa_n = of_add_node(pci_n, "isa", "/pci@1f,0/isa@7");
            static const uint32 isa_reg[5] = { 0x00003800u, 0u, 0u, 0u, 0u };
            /* [SB100SM] IEEE 1275 PCI-ISA binding: map 64 KB ISA I/O space to PCI I/O space 0 */
            static const uint32 isa_ranges[6] = {
                0x00000001u, 0x00000000u,
                0x01000000u, 0x00000000u, 0x00000000u,
                0x00010000u
            };
            of_set_str(isa_n, "name", "isa");
            of_set_str(isa_n, "device_type", "isa");
            of_set_str(isa_n, "compatible", "pci10b9,1533");
            of_set_u32(isa_n, "vendor-id", 0x10B9u);
            of_set_u32(isa_n, "device-id", 0x1533u);
            of_set_u32(isa_n, "class-code", 0x060100u);
            of_set_u32(isa_n, "#address-cells", 2u);
            of_set_u32(isa_n, "#size-cells", 1u);
            of_set_u32_arr(isa_n, "reg", isa_reg, 5);
            of_set_u32_arr(isa_n, "ranges", isa_ranges, 6);
        }
    }
#else /* SPARC_BUS_SABRE (Ultra 5) */
    {
        uint32 pci_n, simba_a, simba_b, ebus_n, eeprom_n, se_n, su_n, ide_n, disk_n, cd_n, net_n, m64_n;
        uint32 pci_ph;
        uint8 mac[6] = { 0x08, 0x00, 0x20, 0xAA, 0x55, SPARC_MACH_IDPROM_MAC5 };
        pci_n = of_add_node(root, "pci", "/pci@1f,0");
        pci_ph = of_nodes[pci_n].phandle;
        of_set_str(pci_n, "name", "pci");
        of_set_str(pci_n, "device_type", "pci");
        of_set_str(pci_n, "compatible", "pci108e,a000");
        of_set_str(pci_n, "model", "SUNW,sabre");
        of_set_u32(pci_n, "#address-cells", 3);
        of_set_u32(pci_n, "#size-cells", 2);
        of_set_u32(pci_n, "#interrupt-cells", 1);
        of_set_u32(pci_n, "upa-portid", 0x1Fu);
        of_set_u32(pci_n, "clock-frequency", 33000000u);
        of_set_prop(pci_n, "no-streaming-cache", NULL, 0);
        {
            static const uint32 bus_r[2] = { 0u, 2u };
            /*
             * Sabre DVMA window: 0xC0000000..0xDFFFFFFF (512 MB), leaving
             * 0xE0000000..0xFFFFFFFF free for onboard Mach64, EBus2, and HME BARs.
             * With size 0x40000000, Linux 7.0 sparc64 reports IOMMU address conflict
             * against Simba B bridge window and refuses to claim sab/su/hme/atyfb.
             */
            static const uint32 vdma[2] = { 0xC0000000u, 0x20000000u };
            static const uint32 sabre_reg[12] = {
                0x000001FEu, 0x00000000u, 0u, 0x00010000u,
                0x000001FEu, 0x01000000u, 0u, 0x01000000u,
                0x000001FEu, 0x00000000u, 0u, 0x00010000u
            };
            static const uint32 sabre_ranges[21] = {
                0x00000000u, 0u, 0u,  0x000001FEu, 0x01000000u,  0u, 0x01000000u,
                0x01000000u, 0u, 0u,  0x000001FEu, 0x02000000u,  0u, 0x01000000u,
                0x02000000u, 0u, 0u,  0x000001FFu, 0x00000000u,  1u, 0x00000000u
            };
            /* Match Sabre IMAP offsets: UE=0x1070 (INO 0x2E), CE=0x1078 (0x2F), POWER=0x1028 (0x25) */
            static const uint32 sabre_ints[4] = { 0x7F0u, 0x7EEu, 0x7EFu, 0x7E5u };
            static const uint32 sabre_avail[10] = {
                0x01000000u, 0u, 0x00010000u,  0u, 0x00FF0000u,
                0x02000000u, 0u, 0x00000000u,  0u, 0xDF000000u
            };
            of_set_u32_arr(pci_n, "bus-range", bus_r, 2);
            of_set_u32_arr(pci_n, "virtual-dma", vdma, 2);
            of_set_u32_arr(pci_n, "reg", sabre_reg, 12);
            of_set_u32_arr(pci_n, "ranges", sabre_ranges, 21);
            of_set_u32_arr(pci_n, "available", sabre_avail, 10);
            of_set_u32_arr(pci_n, "interrupts", sabre_ints, 4);
        }

        /* Simba A (0:1.0, Bus 2 — expansion PCI slots) */
        simba_a = of_add_node(pci_n, "pci", "/pci@1f,0/pci@1,0");
        of_set_str(simba_a, "name", "pci");
        of_set_str(simba_a, "device_type", "pci");
        of_set_str(simba_a, "compatible", "pci108e,5000");
        of_set_u32(simba_a, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(simba_a, "device-id", U5_PCI_DID_SIMBA);
        of_set_u32(simba_a, "revision-id", 0x13u);
        of_set_u32(simba_a, "class-code", 0x060400u);
        of_set_u32(simba_a, "#address-cells", 3);
        of_set_u32(simba_a, "#size-cells", 2);
        of_set_u32(simba_a, "#interrupt-cells", 1);
        {
            static const uint32 simba_a_reg[5] = { 0x00000800u, 0u, 0u, 0u, 0u };
            static const uint32 simba_a_bus[2] = { 2u, 2u };
            of_set_u32_arr(simba_a, "reg", simba_a_reg, 5);
            of_set_u32_arr(simba_a, "bus-range", simba_a_bus, 2);
        }
        of_probe_simba_bus(simba_a, pci_ph, 2u, "/pci@1f,0/pci@1,0", FALSE);

        /* Simba B (0:1.1, Bus 1 — onboard I/O + expansion slots 4..5) */
        simba_b = of_add_node(pci_n, "pci", "/pci@1f,0/pci@1,1");
        of_set_str(simba_b, "name", "pci");
        of_set_str(simba_b, "device_type", "pci");
        of_set_str(simba_b, "compatible", "pci108e,5000");
        of_set_u32(simba_b, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(simba_b, "device-id", U5_PCI_DID_SIMBA);
        of_set_u32(simba_b, "revision-id", 0x13u);
        of_set_u32(simba_b, "class-code", 0x060400u);
        of_set_u32(simba_b, "#address-cells", 3);
        of_set_u32(simba_b, "#size-cells", 2);
        of_set_u32(simba_b, "#interrupt-cells", 1);
        {
            static const uint32 simba_reg[5] = { 0x00000900u, 0u, 0u, 0u, 0u };
            static const uint32 simba_bus[2] = { 1u, 1u };
            /*
             * Keep Simba B I/O window at 0x000000..0x1FFFFF (2 MB, APB 0xDE=0x01),
             * strictly disjoint from Simba A (0x200000..0x3FFFFF, APB 0xDE=0x02),
             * and memory window at 0xE0000000..0xFFFFFFFF (512 MB), disjoint from
             * Sabre DVMA IOMMU (0xC0000000..0xDFFFFFFF). Covers Mach64 (0xE0000000),
             * EBus2 (0xF0000000/0xF1000000), HME (0xF2000000).
             */
            static const uint32 simba_ranges[16] = {
                0x01000000u, 0u, 0u,          0x01000000u, 0u, 0u,          0u, 0x00200000u,
                0x02000000u, 0u, 0xE0000000u, 0x02000000u, 0u, 0xE0000000u, 0u, 0x20000000u
            };
            of_set_u32_arr(simba_b, "reg", simba_reg, 5);
            of_set_u32_arr(simba_b, "bus-range", simba_bus, 2);
            of_set_u32_arr(simba_b, "ranges", simba_ranges, 16);
        }

        ebus_n = of_add_node(simba_b, "ebus", "/pci@1f,0/pci@1,1/ebus@1");
        su_kbd_parent = ebus_n;
        of_set_str(ebus_n, "name", "ebus");
        of_set_str(ebus_n, "compatible", "pci108e,1000");
        of_set_u32(ebus_n, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(ebus_n, "device-id", U5_PCI_DID_EBUS2);
        of_set_u32(ebus_n, "revision-id", 0x01u);
        of_set_u32(ebus_n, "class-code", 0x068000u);
        of_set_u32(ebus_n, "#address-cells", 2);
        of_set_u32(ebus_n, "#size-cells", 1);
        of_set_u32(ebus_n, "#interrupt-cells", 1);
        {
            static const uint32 ebus_reg[15] = {
                0x00010800u, 0u, 0u, 0u, 0u,
                0x02010810u, 0u, 0u, 0u, 0x01000000u,
                0x02010814u, 0u, 0u, 0u, 0x01000000u
            };
            static const uint32 ebus_aa[10] = {
                0x82010810u, 0u, U5_EBUS_BAR0_BASE, 0u, 0x01000000u,
                0x82010814u, 0u, U5_EBUS_BAR1_BASE, 0u, 0x01000000u
            };
            /*
             * Expose both EBus2 BAR0 (0x10 -> 0xF0000000) and BAR1 (0x14 -> 0xF1000000)
             * in 'ranges'. FreeBSD 12 sparc64 ebus(4) checks range 0 against BAR0 and
             * fails attach with "mismatch in start of range 0 (0xf0000000/0xf1000000)"
             * if only BAR1 is listed.
             */
            static const uint32 ebus_ranges[12] = {
                0x10u, 0x00000000u, 0x82010810u, 0u, U5_EBUS_BAR0_BASE, 0x01000000u,
                0x14u, 0x00000000u, 0x82010814u, 0u, U5_EBUS_BAR1_BASE, 0x01000000u
            };
            static const uint32 ebus_imap_mask[3] = { 0x1Fu, 0x00FFFFFFu, 0x00000007u };
            uint32 ebus_imap[25];
            ebus_imap[0]  = 0x14u; ebus_imap[1]  = 0x00400000u; ebus_imap[2]  = 1u;
            ebus_imap[3]  = pci_ph; ebus_imap[4]  = U5_INO_SE;
            ebus_imap[5]  = 0x14u; ebus_imap[6]  = 0x003062F8u; ebus_imap[7]  = 1u;
            ebus_imap[8]  = pci_ph; ebus_imap[9]  = U5_INO_SU_MSE;
            ebus_imap[10] = 0x14u; ebus_imap[11] = 0x003083F8u; ebus_imap[12] = 1u;
            ebus_imap[13] = pci_ph; ebus_imap[14] = U5_INO_SU_KBD;
            ebus_imap[15] = 0x14u; ebus_imap[16] = 0x00200000u; ebus_imap[17] = 1u;
            ebus_imap[18] = pci_ph; ebus_imap[19] = U5_INO_CS4231_REC;
            ebus_imap[20] = 0x14u; ebus_imap[21] = 0x00200000u; ebus_imap[22] = 2u;
            ebus_imap[23] = pci_ph; ebus_imap[24] = U5_INO_CS4231_PLAY;
            of_set_u32_arr(ebus_n, "reg", ebus_reg, 15);
            of_set_u32_arr(ebus_n, "assigned-addresses", ebus_aa, 10);
            of_set_u32_arr(ebus_n, "ranges", ebus_ranges, 12);
            of_set_u32_arr(ebus_n, "interrupt-map-mask", ebus_imap_mask, 3);
            of_set_u32_arr(ebus_n, "interrupt-map", ebus_imap, 25);
        }

        eeprom_n = of_add_node(ebus_n, "eeprom", "/pci@1f,0/pci@1,1/ebus@1/eeprom@14,0");
        of_set_str(eeprom_n, "name", "eeprom");
        of_set_str(eeprom_n, "model", "mk48t59");
        of_set_u32(eeprom_n, "address", (uint32)U5_OFW_EEPROM_VA);
        {
            static const uint32 eep_reg[3] = { 0x14u, 0x000000u, 0x2000u };
            of_set_u32_arr(eeprom_n, "reg", eep_reg, 3);
        }

        se_n = of_add_node(ebus_n, "se", "/pci@1f,0/pci@1,1/ebus@1/se@14,400000");
        of_stdout_ph = of_nodes[se_n].phandle;
        of_set_str(se_n, "name", "se");
        of_set_str(se_n, "device_type", "serial");
        of_set_str(se_n, "compatible", "sab82532");
        {
            static const uint32 se_reg[3] = { 0x14u, 0x400000u, 0x80u };
            of_set_u32_arr(se_n, "reg", se_reg, 3);
        }
        of_set_u32(se_n, "interrupts", 1u);
        of_set_prop(se_n, "port-a-ignore-cd", NULL, 0);
        of_set_prop(se_n, "port-b-ignore-cd", NULL, 0);

        su_n = of_add_node(ebus_n, "su", "/pci@1f,0/pci@1,1/ebus@1/su@14,3062f8");
        of_set_str(su_n, "name", "su");
        of_set_str(su_n, "device_type", "serial");
        {
            static const uint32 su_reg[3] = { 0x14u, 0x3062F8u, 0x8u };
            of_set_u32_arr(su_n, "reg", su_reg, 3);
        }
        of_set_u32(su_n, "interrupts", 1u);
        of_set_prop(su_n, "mouse", NULL, 0);

        ide_n = of_add_node(simba_b, "ide", "/pci@1f,0/pci@1,1/ide@3");
        of_set_str(ide_n, "name", "ide");
        of_set_str(ide_n, "device_type", "ide");
        of_set_str(ide_n, "compatible", "pci1095,646");
        of_set_u32(ide_n, "vendor-id", U5_PCI_VID_CMD);
        of_set_u32(ide_n, "device-id", U5_PCI_DID_CMD646);
        of_set_u32(ide_n, "revision-id", 0x03u);
        of_set_u32(ide_n, "class-code", 0x01018Fu);
        of_set_u32(ide_n, "#address-cells", 2);
        of_set_u32(ide_n, "#size-cells", 0);
        {
            static const uint32 ide_reg[30] = {
                0x00011800u, 0u, 0u, 0u, 0u,
                0x01011810u, 0u, 0u, 0u, 8u,
                0x01011814u, 0u, 0u, 0u, 4u,
                0x01011818u, 0u, 0u, 0u, 8u,
                0x0101181Cu, 0u, 0u, 0u, 4u,
                0x01011820u, 0u, 0u, 0u, 16u
            };
            static const uint32 ide_aa[25] = {
                0x81011810u, 0u, 0x01F0u, 0u, 8u,
                0x81011814u, 0u, 0x03F4u, 0u, 4u,
                0x81011818u, 0u, 0x0170u, 0u, 8u,
                0x8101181Cu, 0u, 0x0374u, 0u, 4u,
                0x81011820u, 0u, 0xC000u, 0u, 16u
            };
            of_set_u32_arr(ide_n, "reg", ide_reg, 30);
            of_set_u32_arr(ide_n, "assigned-addresses", ide_aa, 25);
        }
        of_set_u32(ide_n, "interrupts", 1u);

        disk_n = of_add_node(ide_n, "disk", "/pci@1f,0/pci@1,1/ide@3/disk");
        of_disk_ph = of_nodes[disk_n].phandle;
        of_set_str(disk_n, "name", "disk");
        of_set_str(disk_n, "device_type", "block");
        /* OS QUIRK (Solaris 8): Solaris DDI binds Ultra 5 uata disk/cdrom OBP nodes to dad/sd */
        of_set_str(disk_n, "compatible", "dad");
        of_set_str(disk_n, "class_prop", "dada");
        of_set_u32(disk_n, "target", 0u);
        of_set_u32(disk_n, "lun", 0u);
        {
            static const uint32 d_reg[2] = { 0u, 0u };
            of_set_u32_arr(disk_n, "reg", d_reg, 2);
        }

        cd_n = of_add_node(ide_n, "cdrom", "/pci@1f,0/pci@1,1/ide@3/cdrom");
        of_cd_ph = of_nodes[cd_n].phandle;
        of_set_str(cd_n, "name", "cdrom");
        of_set_str(cd_n, "device_type", "block");
        /* OS QUIRK (Solaris 8/9/10 CD boot): ufsboot requires compatible="sd",
         * class_prop="atapi", target/lun, and reg={2,0} to load cdrom@2,0:b. */
        of_set_str(cd_n, "compatible", "sd");
        of_set_str(cd_n, "class_prop", "atapi");
        of_set_u32(cd_n, "target", 2u);
        of_set_u32(cd_n, "lun", 0u);
        {
            static const uint32 cd_reg[2] = { 2u, 0u };
            of_set_u32_arr(cd_n, "reg", cd_reg, 2);
        }

        net_n = of_add_node(simba_b, "network", "/pci@1f,0/pci@1,1/network@1,1");
        of_set_str(net_n, "name", "network");
        of_set_str(net_n, "device_type", "network");
        of_set_str(net_n, "compatible", "SUNW,hme");
        of_set_str(net_n, "model", "SUNW,cheerio");
        of_set_u32(net_n, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(net_n, "device-id", U5_PCI_DID_HME);
        of_set_u32(net_n, "revision-id", 0x01u);
        of_set_u32(net_n, "hm-rev", 0xC1u);
        of_set_u32(net_n, "address-bits", 48u);
        of_set_u32(net_n, "max-frame-size", 16384u);
        of_set_u32(net_n, "class-code", 0x020000u);
        {
            static const uint32 net_reg[10] = {
                0x00010900u, 0u, 0u, 0u, 0u,
                0x02010910u, 0u, 0u, 0u, 0x8000u
            };
            static const uint32 net_aa[5] = {
                0x82010910u, 0u, U5_HME_BAR0_BASE, 0u, 0x8000u
            };
            of_set_u32_arr(net_n, "reg", net_reg, 10);
            of_set_u32_arr(net_n, "assigned-addresses", net_aa, 5);
        }
        of_set_u32(net_n, "interrupts", 1u);
        of_set_prop(net_n, "local-mac-address", mac, 6);

        m64_n = of_add_node(simba_b, "SUNW,m64B", "/pci@1f,0/pci@1,1/SUNW,m64B@2");
        of_set_str(m64_n, "name", "SUNW,m64B");
        of_set_str(m64_n, "device_type", "display");
        of_set_str(m64_n, "compatible", "SUNW,m64B");
        of_set_str(m64_n, "model", "ATY,GT-B");
        of_set_u32(m64_n, "vendor-id", U5_PCI_VID_ATI);
        of_set_u32(m64_n, "device-id", U5_PCI_DID_M64);
        of_set_u32(m64_n, "revision-id", 0x9Au);
        of_set_u32(m64_n, "class-code", 0x030000u);
        of_set_u32(m64_n, "width", 1152u);
        of_set_u32(m64_n, "height", 900u);
        of_set_u32(m64_n, "depth", 8u);
        of_set_u32(m64_n, "linebytes", 1152u);
        of_set_str(m64_n, "character-set", "ISO8859-1");
        of_set_u32(m64_n, "interrupts", 1u);
        {
            static const uint32 m64_reg[10] = {
                0x00011000u, 0u, 0u, 0u, 0u,
                0x02011010u, 0u, 0u, 0u, U5_M64_BAR0_SIZE
            };
            static const uint32 m64_aa[5] = {
                0x82011010u, 0u, U5_M64_BAR0_BASE, 0u, U5_M64_BAR0_SIZE
            };
            of_set_u32_arr(m64_n, "reg", m64_reg, 10);
            of_set_u32_arr(m64_n, "assigned-addresses", m64_aa, 5);
        }

        /* Probe attached CMD646 drives via real ATA/ATAPI IDENTIFY through live BARs */
        of_probe_cmd646_ide(1u, 3u, 0u);

        /* Dynamically probe Simba B expansion slots (1:4..1:5, or any future PCI card) */
        of_probe_simba_bus(simba_b, pci_ph, 1u, "/pci@1f,0/pci@1,1", TRUE);

        of_set_str(chosen_n, "bootpath", "/pci@1f,0/pci@1,1/ide@3/cdrom@2,0:f");
        of_set_str(aliases_n, "disk", "/pci@1f,0/pci@1,1/ide@3/disk@0,0");
        of_set_str(aliases_n, "cdrom", "/pci@1f,0/pci@1,1/ide@3/cdrom@2,0:f");
        of_set_str(aliases_n, "ttya", "/pci@1f,0/pci@1,1/ebus@1/se@14,400000:a");
        of_set_str(aliases_n, "net", "/pci@1f,0/pci@1,1/network@1,1");
    }
#endif

    {
        uint32 hostfs_n = of_add_node(root, "hostfs", "/hostfs");
        static const uint32 hfs_reg[3] = {
            (uint32)(SPARC_HOSTFS_PA >> 32),
            (uint32)(SPARC_HOSTFS_PA & 0xFFFFFFFFULL),
            SPARC_HOSTFS_SIZE
        };
        of_set_str(hostfs_n, "name", "hostfs");
        of_set_str(hostfs_n, "device_type", "hostfs");
        of_set_str(hostfs_n, "compatible", "simh-ng,hostfs-v1");
        of_set_u32_arr(hostfs_n, "reg", hfs_reg, 3);
    }

    {
        if (su_kbd_parent != 0xFFFFFFFFu) {
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
            const char *su_kbd_path = "/pci@1f,0/ebus@c/su@14,3083f8";
            const char *cs_path = "/pci@1f,0/ebus@c/SUNW,CS4231@14,200000";
#else
            const char *su_kbd_path = "/pci@1f,0/pci@1,1/ebus@1/su@14,3083f8";
            const char *cs_path = "/pci@1f,0/pci@1,1/ebus@1/SUNW,CS4231@14,200000";
#endif
            uint32 su_kbd_n = of_add_node(su_kbd_parent, "su", su_kbd_path);
            static const uint32 su_kbd_reg[3] = { 0x14u, 0x3083F8u, 0x8u };
            of_set_str(su_kbd_n, "name", "su");
            of_set_str(su_kbd_n, "device_type", "serial");
            of_set_u32_arr(su_kbd_n, "reg", su_kbd_reg, 3);
            of_set_u32(su_kbd_n, "interrupts", 1u);
            of_set_prop(su_kbd_n, "keyboard", NULL, 0);
            uint32 cs_n = of_add_node(su_kbd_parent, "SUNW,CS4231", cs_path);
            static const uint32 cs_reg[12] = {
                0x14u, 0x200000u, 0x10u,
                0x14u, 0x702000u, 0x10u,
                0x14u, 0x704000u, 0x10u,
                0x14u, 0x722000u, 0x04u
            };
            static const uint32 cs_irq[2] = { 1u, 2u };
            of_set_str(cs_n, "name", "SUNW,CS4231");
            of_set_str(cs_n, "compatible", "SUNW,CS4231");
            of_set_str(cs_n, "dma-model", "eb2dma");
            of_set_u32_arr(cs_n, "reg", cs_reg, 12);
            of_set_u32_arr(cs_n, "interrupts", cs_irq, 2);
        }
    }

    if (of_want_rd_node) {
        uint32 rd_n = of_add_node(0, "ramdisk-root", "/ramdisk-root");
        static const uint32 zero_exist[4] = { 0u, 0u, 0u, 0u };
        of_rd_ph = of_nodes[rd_n].phandle;
        of_set_str(rd_n, "name", "ramdisk-root");
        of_set_str(rd_n, "compatible", "SUNW,ramdisk");
        of_set_str(rd_n, "device_type", "block");
        of_set_u32_arr(rd_n, "existing", zero_exist, 4);
    }

    of_sram_ih_write(1u, TRUE, of_stdout_ph, -1, FALSE, 0ULL, 0ULL);
    of_sram_ih_write(2u, TRUE, of_stdout_ph, -1, FALSE, 0ULL, 0ULL);
    of_sram_ih_write(3u, TRUE, of_mem_ph,    -1, FALSE, 0ULL, 0ULL);
    of_sram_ih_write(4u, TRUE, of_vmem_ph,   -1, FALSE, 0ULL, 0ULL);
    of_sram_refresh_board_header();
    of_initialized = TRUE;
    of_serialize_tree_to_prom();
}

static void of_ensure_initialized(void)
{
    if (!of_initialized || ultra5_prom_read_u32(U5_PROM_TREE_OFF) != OFW_TREE_MAGIC)
        of_build_tree();
}

void ultra5_prom_init_tree(void)
{
    of_initialized = FALSE;
    of_build_tree();
}

void ultra5_prom_refresh_sram(void)
{
    if (of_initialized)
        of_sram_refresh_board_header();
    ultra5_m64_refresh_splash();
}

static OF_NODE *of_find_by_path(const char *path)
{
    uint32 i;
    char clean[128];
    size_t len;
    if (!path || !*path)
        return NULL;
    if (path[0] != '/') {
        OF_NODE *al = of_find_by_path("/aliases");
        if (al) {
            for (i = 0; i < al->nprops; i++) {
                if (strcmp(al->props[i].name, path) == 0 && al->props[i].len > 0) {
                    char target[128];
                    uint32 cpy = (al->props[i].len < sizeof(target) - 1u) ? al->props[i].len : (uint32)(sizeof(target) - 1u);
                    memcpy(target, al->props[i].data, cpy);
                    target[cpy] = '\0';
                    return of_find_by_path(target);
                }
            }
        }
    }
    snprintf(clean, sizeof(clean), "%s", path);
    {
        char *colon = strchr(clean, ':');
        if (colon) *colon = '\0';
    }
    len = strlen(clean);
    if (len > 1 && clean[len - 1] == '/')
        clean[len - 1] = '\0';
    for (i = 0; i < of_nnodes; i++) {
        if (strcmp(of_nodes[i].path, clean) == 0)
            return &of_nodes[i];
    }
    /* Fallback: match without @unit suffix on last component */
    {
        char *at = strrchr(clean, '@');
        if (at) {
            *at = '\0';
            for (i = 0; i < of_nnodes; i++) {
                if (strcmp(of_nodes[i].path, clean) == 0)
                    return &of_nodes[i];
            }
        }
    }
    return NULL;
}

static uint32 of_tree_append(uint32 *pool_cur, const void *src, uint32 len, uint32 align)
{
    uint32 off = *pool_cur;
    if (align > 1u)
        off = (off + align - 1u) & ~(align - 1u);
    if (off > U5_PROM_TREE_SIZE || len > U5_PROM_TREE_SIZE - off)
        return 0u;
    ultra5_prom_write_bytes(U5_PROM_TREE_OFF + off, src, len);
    *pool_cur = off + len;
    return off;
}

static uint32 of_fnv1a_32(const char *s)
{
    uint32 h = 0x811c9dc5u;
    while (*s) {
        h ^= (uint32)(uint8)(*s++);
        h *= 0x01000193u;
    }
    return h;
}

static void of_serialize_tree_to_prom(void)
{
    uint32 nodes_off = 32u;
    uint32 nodes_bytes = of_nnodes * 32u;
    uint32 aliases_off = nodes_off + nodes_bytes;
    uint32 naliases = 0u;
    uint32 alias_target[OF_MAX_PROPS];
    const char *alias_name[OF_MAX_PROPS];
    OF_NODE *al_node;
    uint32 props_base, prop_cur, pool_cur, i, j;

    /* Clear magic first so incomplete state falls back cleanly to host */
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 0u, 0u);

    al_node = of_find_by_path("/aliases");
    if (al_node) {
        for (i = 0; i < al_node->nprops && naliases < OF_MAX_PROPS; i++) {
            char tpath[128];
            uint32 cpy;
            OF_NODE *tgt;
            if (strcmp(al_node->props[i].name, "name") == 0 || al_node->props[i].len == 0u)
                continue;
            cpy = (al_node->props[i].len < sizeof(tpath) - 1u)
                      ? al_node->props[i].len
                      : (uint32)(sizeof(tpath) - 1u);
            memcpy(tpath, al_node->props[i].data, cpy);
            tpath[cpy] = '\0';
            tgt = of_find_by_path(tpath);
            if (tgt) {
                alias_name[naliases] = al_node->props[i].name;
                alias_target[naliases] = tgt->phandle;
                naliases++;
            }
        }
    }

    props_base = aliases_off + naliases * 8u;
    /* Compute total property entry array bytes (16 B per prop + 16 B sentinel per node) */
    prop_cur = props_base;
    for (i = 0; i < of_nnodes; i++) {
        const OF_NODE *n = &of_nodes[i];
        if (n->nprops > 0u)
            prop_cur += (n->nprops + 1u) * 16u;
    }
    pool_cur = (prop_cur + 3u) & ~3u;
    if (pool_cur >= U5_PROM_TREE_SIZE)
        return;

    /* Emit node table and per-node property tables (all nodes, incl. /memory, /virtual-memory, /chosen, /options) */
    prop_cur = props_base;
    for (i = 0; i < of_nnodes; i++) {
        const OF_NODE *n = &of_nodes[i];
        uint32 noff = U5_PROM_TREE_OFF + nodes_off + i * 32u;
        uint32 path_off = of_tree_append(&pool_cur, n->path, (uint32)strlen(n->path) + 1u, 1u);
        uint32 inst_path_off = path_off;
        uint32 n_props_off = 0u;
        uint32 n_nprops = 0u;

        if (path_off == 0u)
            return;
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
        if (n->phandle == of_stdout_ph) {
            char ibuf[160];
            snprintf(ibuf, sizeof(ibuf), "%s:a", n->path);
            inst_path_off = of_tree_append(&pool_cur, ibuf, (uint32)strlen(ibuf) + 1u, 1u);
            if (inst_path_off == 0u)
                return;
        }
#endif
        if (n->nprops > 0u) {
            n_props_off = prop_cur;
            n_nprops = n->nprops;
            for (j = 0; j < n->nprops; j++) {
                const OF_PROP *p = &n->props[j];
                uint32 poff = U5_PROM_TREE_OFF + prop_cur;
                uint32 pname_off = of_tree_append(&pool_cur, p->name, (uint32)strlen(p->name) + 1u, 1u);
                uint32 pval_off = 0u;
                if (pname_off == 0u)
                    return;
                if (p->len > 0u) {
                    pval_off = of_tree_append(&pool_cur, p->data, p->len, 4u);
                    if (pval_off == 0u)
                        return;
                }
                ultra5_prom_patch_u32(poff + 0u,  pname_off);
                ultra5_prom_patch_u32(poff + 4u,  pval_off);
                ultra5_prom_patch_u32(poff + 8u,  p->len);
                ultra5_prom_patch_u32(poff + 12u, of_fnv1a_32(p->name)); /* O4 */
                prop_cur += 16u;
            }
            /* End-of-property-list sentinel */
            ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 0u,  0u);
            ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 4u,  0u);
            ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 8u,  0u);
            ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 12u, 0u);
            prop_cur += 16u;
        }

        ultra5_prom_patch_u32(noff + 0u,  n->phandle);
        ultra5_prom_patch_u32(noff + 4u,  n->parent);
        ultra5_prom_patch_u32(noff + 8u,  n->child);
        ultra5_prom_patch_u32(noff + 12u, n->peer);
        ultra5_prom_patch_u32(noff + 16u, inst_path_off);
        ultra5_prom_patch_u32(noff + 20u, path_off);
        ultra5_prom_patch_u32(noff + 24u, n_props_off);
        ultra5_prom_patch_u32(noff + 28u, n_nprops);
    }

    /* Emit alias table */
    for (i = 0; i < naliases; i++) {
        uint32 aoff = U5_PROM_TREE_OFF + aliases_off + i * 8u;
        uint32 aname_off = of_tree_append(&pool_cur, alias_name[i], (uint32)strlen(alias_name[i]) + 1u, 1u);
        if (aname_off == 0u)
            return;
        ultra5_prom_patch_u32(aoff + 0u, aname_off);
        ultra5_prom_patch_u32(aoff + 4u, alias_target[i]);
    }

    /* Publish header & magic last */
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 4u,  of_nnodes);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 8u,  nodes_off);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 12u, naliases);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 16u, aliases_off);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 20u, nodes_bytes);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 24u, naliases * 8u);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 28u, (uint32)SPARC_MACH_BUS);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 0u,  OFW_TREE_MAGIC);
}

/* ==================== PROM Boot Wrappers (Pure-ASM Execution at PA 0x1FFF0002080) ==================== */
/* Thin SIMH BOOT HOSTFS wrapper: writes boot request to PROM scratch SRAM
   and transfers execution to the pure SPARC v9 ASM HostFS + ELF/a.out loader
   at PA 0x1FFF0002080 (ofw_boot.S + ofw_hostfs.S). */
t_stat ultra5_prom_boot_host(const char *rel_path, t_bool go)
{
    size_t len;
    if (rel_path == NULL || rel_path[0] == '\0')
        return SCPE_ARG;
    if (!sparc_hostfs_is_attached()) {
        sim_printf("HOSTFS: not attached\n");
        return SCPE_UNATT;
    }
    of_want_rd_node = FALSE;
    of_ensure_initialized();
    of_sram_refresh_board_header();
    len = strlen(rel_path);
    if (len > 207u)
        len = 207u;
    ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, NULL, 208u);
    ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, rel_path, (uint32)len);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_MODE, 1u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_GO, go ? 1u : 0u);

    if (mmu_dev.reset != NULL)
        mmu_dev.reset(&mmu_dev);
    sparc_cpu.lsu_ctrl = 0ULL;
    sparc_cpu.tba = U5_PHYS_PROM;
    sparc_cpu.pstate = PSTATE_PRIV | PSTATE_PEF;
    sparc_cpu.tl = 0;
    sparc_cpu.cwp = 0;
    sparc_cpu.cansave = 6;
    sparc_cpu.canrestore = 0;
    sparc_cpu.cleanwin = 7;
    sparc_cpu.otherwin = 0;
    sparc_cpu.wstate = 0;
    sparc_cpu.pc = U5_PHYS_PROM + 0x2080ULL;
    sparc_cpu.npc = sparc_cpu.pc + 4ULL;
    sparc_halt_req = FALSE;
    return SCPE_OK;
}

/* Thin SIMH BOOT IDE0/IDE2 wrapper: resets RAM/CPU, serializes board "OFWT"
   tree + SRAM boot request, and starts the CPU at PA 0x1FFF0002080 where
   100% of disk reading, VTOC/UFS/ISO/a.out/ELF/HdrS parsing, and OS handoff
   executes natively in clean-room SPARC v9 ASM (ofw_blk.S/ofw_fs.S/ofw_devboot.S). */
t_stat ultra5_prom_boot_device(int ide_unit)
{
    const char *ba;
    if (!ultra5_ide_is_attached(ide_unit))
        return SCPE_UNATT;
    if (!sparc_mem)
        cpu_dev.reset(&cpu_dev);
    if (sparc_mem && sparc_mem_size > 0) {
        memset(sparc_mem, 0, (size_t)sparc_mem_size);
        sparc_jit_invalidate_all(&sparc_cpu);
    }
    cpu_dev.reset(&cpu_dev);
    of_want_rd_node = ultra5_ide_is_cdrom(ide_unit);
    of_build_tree();
    of_sram_refresh_board_header();

    ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, NULL, 208u);
    ba = getenv("SPARC_BOOTARGS");
    if (ba && ba[0]) {
        size_t len = strlen(ba);
        if (len > 207u) len = 207u;
        ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, ba, (uint32)len);
    }
    ultra5_prom_patch_u32(OF_SRAM_BOOT_MODE, 2u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_UNIT, (uint32)ide_unit);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_GO,   1u);

    sparc_cpu.lsu_ctrl = 0ULL;
    sparc_cpu.tba = U5_PHYS_PROM;
    sparc_cpu.pstate = PSTATE_PRIV | PSTATE_PEF;
    sparc_cpu.tl = 0;
    sparc_cpu.cwp = 0;
    sparc_cpu.cansave = 6;
    sparc_cpu.canrestore = 0;
    sparc_cpu.cleanwin = 7;
    sparc_cpu.otherwin = 0;
    sparc_cpu.wstate = 0;
    sparc_cpu.pc = U5_PHYS_PROM + 0x2080ULL;
    sparc_cpu.npc = sparc_cpu.pc + 4ULL;
    sparc_halt_req = FALSE;
    return SCPE_OK;
}

t_stat ultra5_prom_boot_scsi(uint32 ch, uint32 tid, t_bool is_cdrom)
{
    const char *ba;
    if (!ultra5_glm_is_enabled())
        return SCPE_NOFNC;
    if (!sparc_mem)
        cpu_dev.reset(&cpu_dev);
    if (sparc_mem && sparc_mem_size > 0) {
        memset(sparc_mem, 0, (size_t)sparc_mem_size);
        sparc_jit_invalidate_all(&sparc_cpu);
    }
    cpu_dev.reset(&cpu_dev);
    of_want_rd_node = is_cdrom;
    of_build_tree();
    of_sram_refresh_board_header();

    ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, NULL, 208u);
    ba = getenv("SPARC_BOOTARGS");
    if (ba && ba[0]) {
        size_t len = strlen(ba);
        if (len > 207u) len = 207u;
        ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, ba, (uint32)len);
    }
    ultra5_prom_patch_u32(OF_SRAM_BOOT_MODE, 3u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_UNIT, is_cdrom ? 2u : 0u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_GO,   1u);
    ultra5_prom_patch_u32(OF_SRAM_GLM_BOOT_CH,  ch);
    ultra5_prom_patch_u32(OF_SRAM_GLM_BOOT_TID, tid);

    sparc_cpu.lsu_ctrl = 0ULL;
    sparc_cpu.tba = U5_PHYS_PROM;
    sparc_cpu.pstate = PSTATE_PRIV | PSTATE_PEF;
    sparc_cpu.tl = 0;
    sparc_cpu.cwp = 0;
    sparc_cpu.cansave = 6;
    sparc_cpu.canrestore = 0;
    sparc_cpu.cleanwin = 7;
    sparc_cpu.otherwin = 0;
    sparc_cpu.wstate = 0;
    sparc_cpu.pc = U5_PHYS_PROM + 0x2080ULL;
    sparc_cpu.npc = sparc_cpu.pc + 4ULL;
    sparc_halt_req = FALSE;
    return SCPE_OK;
}

/* ==================== Minimal PROM Hypercall (Halt & Fatal TLB Diagnostics Only) ==================== */
void sparc_prom_hypercall(SPARC_CPU *cpu, uint32 imm)
{
    switch (imm) {
    case 2: /* Board power-off / halt */
        sparc_halt_req = TRUE;
        break;
    case 3: /* Unmapped IMMU miss (fatal fallback from ASM ultra5_prom.S) */
    case 4: /* Unmapped DMMU miss (fatal fallback from ASM ultra5_prom.S) */
    {
        t_bool is_immu = (imm == 3u);
        t_uint64 tag = is_immu ? cpu->immu.tag_access : cpu->dmmu.tag_access;
        t_uint64 va = tag & ~0x1FFFULL;
        fprintf(stderr, "[OFW] unmapped %s TLB miss va=0x%llx tpc=0x%llx tnpc=0x%llx tl=%u tba=0x%llx o7=0x%llx\n",
                is_immu ? "IMMU" : "DMMU", (unsigned long long)va,
                (unsigned long long)(cpu->tl > 0 ? cpu->tpc[cpu->tl] : cpu->pc),
                (unsigned long long)(cpu->tl > 0 ? cpu->tnpc[cpu->tl] : cpu->npc),
                cpu->tl, (unsigned long long)cpu->tba,
                (unsigned long long)sparc_get_reg(cpu, 15));
        sparc_halt_req = TRUE;
        break;
    }
    default:
        break;
    }
}
