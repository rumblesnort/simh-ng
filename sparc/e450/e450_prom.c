/* e450_prom.c: Thin SUNW,Ultra-4 OFWT device-tree serializer & boot wrapper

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

   Note: Strictly zero C CIF handlers and zero C filesystem/boot loaders.
   All Open Firmware CIF execution, Psycho PCI probing, and SYM53C875 SCSI
   block reading run in clean-room SPARC v9 assembler.

   Clean-Room Sources Cited:
     [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
     [OBP3]     OpenBoot 3.x Command Reference Manual
     [E450SM]   Sun Enterprise 450 Server Service Manual (Part No. 805-0430-11)
     [PSYCHO]   Sun Psycho (108e:8000) UPA-to-PCI Bridge Programmer's Reference
*/

#include "e450_defs.h"
#include "sparc_hostfs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OF_MAX_NODES    32u
#define OF_MAX_PROPS    20u
#define OFW_TREE_MAGIC  0x4F465754u /* "OFWT" */

#define OF_IH_BASE      0xE0000000u
#define OF_IH_STDIN     0xE0000001u
#define OF_IH_STDOUT    0xE0000002u
#define OF_IH_MEMORY    0xE0000003u
#define OF_IH_MMU       0xE0000004u

/* Shared PROM scratch SRAM offsets (matches ultra5_prom.S / ofw_cif.S / ofw_boot.S) */
#define OF_SRAM_MEM_SIZE    (U5_PROM_SCRATCH_OFF + 0x000u)
#define OF_SRAM_CLOCK_KHZ   (U5_PROM_SCRATCH_OFF + 0x034u)
#define OF_SRAM_TREE_OFF    (U5_PROM_SCRATCH_OFF + 0x060u)
#define OF_SRAM_BOARD_ID    (U5_PROM_SCRATCH_OFF + 0x064u)
#define OF_SRAM_CLOCK_HZ    (U5_PROM_SCRATCH_OFF + 0x068u)
#define OF_SRAM_IHANDLES    (U5_PROM_SCRATCH_OFF + 0x100u)
#define OF_SRAM_IH_STRIDE   32u
#define OF_SRAM_NVRAM_MAC   (U5_PROM_SCRATCH_OFF + 0x070u)
#define OF_SRAM_HOSTID      (U5_PROM_SCRATCH_OFF + 0x078u)
#define OF_SRAM_MEM_PH      (U5_PROM_SCRATCH_OFF + 0x51Cu)
#define OF_SRAM_VMEM_PH     (U5_PROM_SCRATCH_OFF + 0x520u)
#define OF_SRAM_BOARD_FLAGS (U5_PROM_SCRATCH_OFF + 0x600u)
#define OF_SRAM_DISK_PH     (U5_PROM_SCRATCH_OFF + 0x604u)
#define OF_SRAM_CD_PH       (U5_PROM_SCRATCH_OFF + 0x608u)
#define OF_SRAM_RD_PH       (U5_PROM_SCRATCH_OFF + 0x60Cu)
#define OF_SRAM_M64_W       (U5_PROM_SCRATCH_OFF + 0x610u)
#define OF_SRAM_M64_H       (U5_PROM_SCRATCH_OFF + 0x614u)
#define OF_SRAM_BOARD_FL2   (U5_PROM_SCRATCH_OFF + 0x618u)
#define OF_SRAM_NCPUS       (U5_PROM_SCRATCH_OFF + 0x61Cu)
#define OF_SRAM_CHOSEN_PH   (U5_PROM_SCRATCH_OFF + 0x620u)
#define OF_SRAM_BOOT_MODE   (U5_PROM_SCRATCH_OFF + 0x624u)
#define OF_SRAM_BOOT_UNIT   (U5_PROM_SCRATCH_OFF + 0x628u)
#define OF_SRAM_BOOT_GO     (U5_PROM_SCRATCH_OFF + 0x62Cu)
#define OF_SRAM_BOOT_PATH   (U5_PROM_SCRATCH_OFF + 0x630u)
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

typedef struct {
    char   name[32];
    uint8  data[256];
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

static OF_NODE e450_nodes[OF_MAX_NODES];
static uint32  e450_nnodes = 0u;
static uint32  e450_chosen_ph = 0u;
static uint32  e450_mem_ph = 0u;
static uint32  e450_vmem_ph = 0u;
static uint32  e450_disk_ph = 0u;
static uint32  e450_cd_ph = 0u;
static uint32  e450_stdout_ph = 0u;
static uint32  e450_cpu_ph[SPARC_MAX_CPUS];

static void e450_sram_ih_write(uint32 idx, t_bool used, uint32 phandle, int unit,
                               t_bool is_ramdisk, t_uint64 seek_pos, t_uint64 part_offset)
{
    uint32 off;
    if (idx >= 32u)
        return;
    off = OF_SRAM_IHANDLES + idx * OF_SRAM_IH_STRIDE;
    ultra5_prom_patch_u32(off + 0u,  used ? 1u : 0u);
    ultra5_prom_patch_u32(off + 4u,  phandle);
    ultra5_prom_patch_u32(off + 8u,  (uint32)(int32)unit);
    ultra5_prom_patch_u32(off + 12u, is_ramdisk ? 1u : 0u);
    ultra5_prom_patch_u64(off + 16u, seek_pos);
    ultra5_prom_patch_u64(off + 24u, part_offset);
}

static uint32 of_fnv1a_32(const char *s)
{
    uint32 h = 0x811C9DC5u;
    while (*s) {
        h ^= (uint8)*s++;
        h *= 0x01000193u;
    }
    return h;
}

static uint32 of_add_node(uint32 parent_idx, const char *name, const char *path)
{
    uint32 idx = e450_nnodes;
    OF_NODE *n;
    if (idx >= OF_MAX_NODES)
        return 0u;
    n = &e450_nodes[idx];
    memset(n, 0, sizeof(*n));
    n->phandle = 0xF0000000u + idx;
    snprintf(n->name, sizeof(n->name), "%s", name);
    snprintf(n->path, sizeof(n->path), "%s", path);
    if (idx > 0u) {
        OF_NODE *p = &e450_nodes[parent_idx];
        n->parent = p->phandle;
        if (p->child == 0u) {
            p->child = n->phandle;
        } else {
            uint32 cur = p->child - 0xF0000000u;
            while (cur < e450_nnodes && e450_nodes[cur].peer != 0u)
                cur = e450_nodes[cur].peer - 0xF0000000u;
            if (cur < e450_nnodes)
                e450_nodes[cur].peer = n->phandle;
        }
    }
    e450_nnodes++;
    return idx;
}

static void of_set_prop(uint32 idx, const char *name, const void *data, uint32 len)
{
    OF_NODE *n;
    OF_PROP *p;
    if (idx >= e450_nnodes || len > sizeof(p->data))
        return;
    n = &e450_nodes[idx];
    if (n->nprops >= OF_MAX_PROPS)
        return;
    p = &n->props[n->nprops++];
    snprintf(p->name, sizeof(p->name), "%s", name);
    if (len > 0u && data)
        memcpy(p->data, data, len);
    p->len = len;
}

static void of_set_str(uint32 idx, const char *name, const char *val)
{
    of_set_prop(idx, name, val, (uint32)strlen(val) + 1u);
}

static void of_set_u32(uint32 idx, const char *name, uint32 val)
{
    uint8 b[4];
    b[0] = (uint8)((val >> 24) & 0xFFu);
    b[1] = (uint8)((val >> 16) & 0xFFu);
    b[2] = (uint8)((val >>  8) & 0xFFu);
    b[3] = (uint8)(val & 0xFFu);
    of_set_prop(idx, name, b, 4u);
}

static void of_set_u32_arr(uint32 idx, const char *name, const uint32 *vals, uint32 count)
{
    uint8 buf[256];
    uint32 i;
    if (!vals || count * 4u > sizeof(buf))
        return;
    for (i = 0u; i < count; i++) {
        uint32 v = vals[i];
        buf[i * 4u + 0u] = (uint8)((v >> 24) & 0xFFu);
        buf[i * 4u + 1u] = (uint8)((v >> 16) & 0xFFu);
        buf[i * 4u + 2u] = (uint8)((v >>  8) & 0xFFu);
        buf[i * 4u + 3u] = (uint8)(v & 0xFFu);
    }
    of_set_prop(idx, name, buf, count * 4u);
}

static uint32 of_tree_append(uint32 *pool_cur, const void *src, uint32 len, uint32 align)
{
    uint32 off = (*pool_cur + align - 1u) & ~(align - 1u);
    if (off + len > U5_PROM_TREE_SIZE)
        return 0u;
    ultra5_prom_write_bytes(U5_PROM_TREE_OFF + off, src, len);
    *pool_cur = off + len;
    return off;
}

void ultra5_prom_refresh_sram(void)
{
    uint8 mac[6];
    uint32 mw = 1152u, mh = 900u;
    uint32 bfl2 = 0u;
    uint32 bflags = ((uint32)SPARC_MACH_ID & 7u) |
                    ((SPARC_MACH_HAS_HME ? 1u : 0u) << 9);
    uint32 glm_cnt = 0u, ch, tid;

    ultra5_get_nvram_mac(mac);
    ultra5_m64_get_res(&mw, &mh);
    if (ultra5_m64_screen_console()) bfl2 |= 1u;
    if (ultra5_mser_is_enabled())    bfl2 |= 2u;
    if (sparc_e450_mfg_options == 0u) bfl2 |= 4u; /* Ultra 450 workstation mode */

    ultra5_prom_patch_u64(OF_SRAM_MEM_SIZE,    sparc_mem_size);
    ultra5_prom_patch_u32(OF_SRAM_CLOCK_KHZ,   (uint32)(sparc_cpu_clock_hz / 1000u));
    ultra5_prom_patch_u32(OF_SRAM_TREE_OFF,    U5_PROM_TREE_OFF);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_ID,    (uint32)SPARC_MACH_BUS);
    ultra5_prom_patch_u64(OF_SRAM_CLOCK_HZ,    (t_uint64)sparc_cpu_clock_hz);
    ultra5_prom_write_bytes(OF_SRAM_NVRAM_MAC, mac, 6u);
    ultra5_prom_patch_u32(OF_SRAM_HOSTID,      ultra5_get_hostid());
    ultra5_prom_patch_u32(OF_SRAM_MEM_PH,      e450_mem_ph);
    ultra5_prom_patch_u32(OF_SRAM_VMEM_PH,     e450_vmem_ph);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_FLAGS, bflags);
    ultra5_prom_patch_u32(OF_SRAM_M64_W,       mw);
    ultra5_prom_patch_u32(OF_SRAM_M64_H,       mh);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_FL2,   bfl2);
    ultra5_prom_patch_u32(OF_SRAM_NCPUS,       sparc_ncpus);
    ultra5_prom_patch_u32(OF_SRAM_DISK_PH,     e450_disk_ph);
    ultra5_prom_patch_u32(OF_SRAM_CD_PH,       e450_cd_ph);
    ultra5_prom_patch_u32(OF_SRAM_RD_PH,       0u);
    ultra5_prom_patch_u32(OF_SRAM_CHOSEN_PH,   e450_chosen_ph);

    /* Publish live GLM BAR1/BAR2 bases for clean-room ASM SYM53C875 driver */
    ultra5_prom_patch_u32(OF_SRAM_GLM_BAR1_0, e450_glm_get_bar1(0u));
    ultra5_prom_patch_u32(OF_SRAM_GLM_BAR2_0, e450_glm_get_bar2(0u));
    ultra5_prom_patch_u32(OF_SRAM_GLM_BAR1_1, e450_glm_get_bar1(1u));
    ultra5_prom_patch_u32(OF_SRAM_GLM_BAR2_1, e450_glm_get_bar2(1u));

    /* Live SCSI INQUIRY summary table for OFW banner */
    ultra5_prom_patch_u32(OF_SRAM_GLM_CNT, 0u);
    if (ultra5_glm_is_enabled()) {
        for (ch = 0u; ch < 2u; ch++) {
            for (tid = 0u; tid < 16u && glm_cnt < OF_SRAM_GLM_MAX; tid++) {
                t_bool pres = FALSE;
                uint8 dtype = 0u;
                t_uint64 blks = 0ULL;
                uint32 bsz = 512u;
                char vendor[16], prod[24], rev[8], line[96];
                uint8 rec[OF_SRAM_GLM_STRIDE];
                memset(vendor, 0, sizeof(vendor));
                memset(prod, 0, sizeof(prod));
                memset(rev, 0, sizeof(rev));
                ultra5_glm_get_inquiry(ch, tid, &pres, &dtype, &blks, &bsz, vendor, prod, rev);
                if (!pres)
                    continue;
                memset(rec, 0, sizeof(rec));
                rec[0] = (uint8)ch;
                rec[1] = (uint8)tid;
                rec[2] = dtype;
                if (dtype == 0x05u) {
                    snprintf(line, sizeof(line), "%s %s (CD-ROM)", vendor, prod);
                } else if (dtype == 0x01u) {
                    snprintf(line, sizeof(line), "%s %s (Tape)", vendor, prod);
                } else {
                    unsigned long mb = (unsigned long)((blks * (t_uint64)bsz) / (1024ULL * 1024ULL));
                    snprintf(line, sizeof(line), "%s %s (%lu MB)", vendor, prod, mb);
                }
                snprintf((char *)(rec + 8u), sizeof(rec) - 8u, "%.55s", line);
                ultra5_prom_write_bytes(OF_SRAM_GLM_TBL + glm_cnt * OF_SRAM_GLM_STRIDE,
                                        rec, (uint32)sizeof(rec));
                glm_cnt++;
            }
        }
        ultra5_prom_patch_u32(OF_SRAM_GLM_CNT, glm_cnt);
    }
}

void ultra5_prom_init_tree(void)
{
    uint32 root, chosen, aliases, mem_n, vmem_n, cpu_n;
    uint32 pcib, ebus_n, hme_n, glm0_n, glm1_n, sd_n, cd_n, pcia;
    const char *alias_name[12];
    uint32 alias_target[12];
    uint32 naliases = 0u;
    uint32 i, nodes_off, nodes_bytes, aliases_off, prop_cur, pool_cur;

    const char *banner_name = (sparc_e450_mfg_options == 0u)
                              ? "Sun Ultra 450 (sun4u)"
                              : "Sun Enterprise 450 (sun4u)";
    char mfg_str[16];
    snprintf(mfg_str, sizeof(mfg_str), "%u", sparc_e450_mfg_options);

    e450_nnodes = 0u;
    root = of_add_node(0u, SPARC_MACH_OFW_NAME, "/");
    of_set_str(root, "name", SPARC_MACH_OFW_NAME);
    of_set_str(root, "compatible", SPARC_MACH_OFW_NAME);
    of_set_str(root, "model", SPARC_MACH_OFW_MODEL);
    of_set_str(root, "device_type", "upa");
    of_set_str(root, "banner-name", banner_name);
    of_set_u32(root, "#address-cells", 2u);
    of_set_u32(root, "#size-cells", 2u);
    of_set_u32(root, "clock-frequency", sparc_cpu_clock_hz);
    of_set_u32(root, "upa-portid", 0u);
    {
        uint8 idp[32];
        uint8 csum = 0u;
        int k;
        memset(idp, 0, sizeof(idp));
        idp[0] = 0x01u; idp[1] = 0x80u;
        idp[2] = 0x08u; idp[3] = 0x00u; idp[4] = 0x20u;
        idp[5] = 0xAAu; idp[6] = 0x55u; idp[7] = SPARC_MACH_IDPROM_MAC5;
        idp[12] = 0x80u; idp[13] = 0xAAu; idp[14] = 0x55u; idp[15] = SPARC_MACH_IDPROM_MAC5;
        for (k = 0; k < 15; k++) csum ^= idp[k];
        idp[15] = csum;
        of_set_prop(root, "idprom", idp, 32u);
    }

    chosen = of_add_node(root, "chosen", "/chosen");
    of_set_str(chosen, "name", "chosen");
    of_set_str(chosen, "bootpath", "/pci@1f,4000/scsi@2/disk@0,0:a");
    {
        const char *ba = getenv("SPARC_BOOTARGS");
        of_set_str(chosen, "bootargs", ba ? ba : "");
    }
    of_set_u32(chosen, "stdin", OF_IH_STDIN);
    of_set_u32(chosen, "stdout", OF_IH_STDOUT);
    of_set_u32(chosen, "memory", OF_IH_MEMORY);
    of_set_u32(chosen, "mmu", OF_IH_MMU);
    e450_chosen_ph = e450_nodes[chosen].phandle;

    {
        uint32 opts_n = of_add_node(root, "options", "/options");
        of_set_str(opts_n, "name", "options");
        of_set_str(opts_n, "boot-device", "disk");
        of_set_str(opts_n, "input-device", "ttya");
        of_set_str(opts_n, "output-device", "ttya");
        of_set_str(opts_n, "mfg-options", mfg_str);
    }

    aliases = of_add_node(root, "aliases", "/aliases");
    of_set_str(aliases, "name", "aliases");
    of_set_str(aliases, "ttya", "/pci@1f,4000/ebus@1/se@14,400000:a");
    of_set_str(aliases, "ttyb", "/pci@1f,4000/ebus@1/se@14,400000:b");
    of_set_str(aliases, "disk", "/pci@1f,4000/scsi@2/disk@0,0");
    of_set_str(aliases, "disk0", "/pci@1f,4000/scsi@2/disk@0,0");
    of_set_str(aliases, "cdrom", "/pci@1f,4000/scsi@3/disk@6,0");
    of_set_str(aliases, "net", "/pci@1f,4000/network@1,1");

    mem_n = of_add_node(root, "memory", "/memory");
    of_set_str(mem_n, "name", "memory");
    of_set_str(mem_n, "device_type", "memory");
    {
        uint32 mem_reg[4] = {
            0u, 0u,
            (uint32)(sparc_mem_size >> 32),
            (uint32)(sparc_mem_size & 0xFFFFFFFFULL)
        };
        of_set_u32_arr(mem_n, "reg", mem_reg, 4u);
        of_set_u32_arr(mem_n, "available", mem_reg, 4u);
    }
    e450_mem_ph = e450_nodes[mem_n].phandle;

    vmem_n = of_add_node(root, "virtual-memory", "/virtual-memory");
    of_set_str(vmem_n, "name", "virtual-memory");
    {
        static const uint32 vm_avail[4] = { 0u, 0x02000000u, 0u, 0xDE000000u };
        of_set_u32_arr(vmem_n, "available", vm_avail, 4u);
    }
    e450_vmem_ph = e450_nodes[vmem_n].phandle;

    {
        uint32 oprom_n = of_add_node(root, "openprom", "/openprom");
        of_set_str(oprom_n, "name", "openprom");
        of_set_str(oprom_n, "model", "SUNW,3.1");
        of_set_prop(oprom_n, "relative-addressing", NULL, 0u);
    }

    memset(e450_cpu_ph, 0, sizeof(e450_cpu_ph));
    for (i = 0u; i < sparc_ncpus && i < SPARC_MAX_CPUS; i++) {
        char cpu_path[64];
        if (sparc_ncpus > 1u)
            snprintf(cpu_path, sizeof(cpu_path), "/%s@%u,0", SPARC_MACH_CPU_NAME, i);
        else
            snprintf(cpu_path, sizeof(cpu_path), "/%s", SPARC_MACH_CPU_NAME);
        cpu_n = of_add_node(root, SPARC_MACH_CPU_NAME, cpu_path);
        e450_cpu_ph[i] = e450_nodes[cpu_n].phandle;
        of_set_str(cpu_n, "name", SPARC_MACH_CPU_NAME);
        of_set_str(cpu_n, "device_type", "cpu");
        of_set_u32(cpu_n, "upa-portid", i);
        of_set_u32(cpu_n, "clock-frequency", sparc_cpu_clock_hz);
        of_set_u32(cpu_n, "dcache-size", 16384u);
        of_set_u32(cpu_n, "dcache-line-size", 32u);
        of_set_u32(cpu_n, "dcache-associativity", 1u);
        of_set_u32(cpu_n, "icache-size", 16384u);
        of_set_u32(cpu_n, "icache-line-size", 32u);
        of_set_u32(cpu_n, "icache-associativity", 2u);
        of_set_u32(cpu_n, "ecache-size", sparc_cpu_ecache_bytes);
        of_set_u32(cpu_n, "ecache-line-size", 64u);
        of_set_u32(cpu_n, "ecache-associativity", 1u);
        of_set_u32(cpu_n, "#itlb-entries", SPARC_TLB_ENTRIES);
        of_set_u32(cpu_n, "#dtlb-entries", SPARC_TLB_ENTRIES);
        of_set_u32(cpu_n, "sparc-version", 9u);
        of_set_u32(cpu_n, "implementation#", (uint32)((SPARC_MACH_VER >> 32) & 0xFFFFu));
        of_set_u32(cpu_n, "mask#", (uint32)((SPARC_MACH_VER >> 24) & 0xFFu));
    }

    /* Psycho 0 PBM B (pci@1f,4000, 33 MHz) */
    pcib = of_add_node(root, "pci", "/pci@1f,4000");
    {
        uint32 pcib_ph = e450_nodes[pcib].phandle;
        static const uint32 bus_r[2] = { PSYCHO_BUS_PBMB, PSYCHO_BUS_PBMB };
        static const uint32 vdma[2] = { 0xC0000000u, 0x20000000u };
        static const uint32 pbmb_reg[12] = {
            0x000001FEu, 0x00004000u, 0u, 0x00000100u,
            0x000001FEu, 0x01000000u, 0u, 0x01000000u,
            0x000001FEu, 0x00000000u, 0u, 0x00010000u
        };
        static const uint32 pbmb_ranges[21] = {
            0x00000000u, 0u, 0u,  0x000001FEu, 0x01000000u,  0u, 0x01000000u,
            0x01000000u, 0u, 0u,  0x000001FEu, 0x02000000u,  0u, 0x01000000u,
            0x02000000u, 0u, 0u,  0x000001FFu, 0x00000000u,  1u, 0x00000000u
        };
        static const uint32 pbmb_avail[10] = {
            0x01000000u, 0u, 0x00010000u,  0u, 0x00FF0000u,
            0x02000000u, 0u, 0x80000000u,  0u, 0x5F000000u
        };
        static const uint32 imap_mask[4] = { 0x0000FF00u, 0u, 0u, 0x00000007u };
        uint32 pbmb_imap[24];
        pbmb_imap[0]  = 0x00000900u; pbmb_imap[1]  = 0u; pbmb_imap[2]  = 0u;
        pbmb_imap[3]  = 1u; pbmb_imap[4]  = pcib_ph; pbmb_imap[5]  = E450_INO_HME;
        pbmb_imap[6]  = 0x00001000u; pbmb_imap[7]  = 0u; pbmb_imap[8]  = 0u;
        pbmb_imap[9]  = 1u; pbmb_imap[10] = pcib_ph; pbmb_imap[11] = E450_INO_GLM0;
        pbmb_imap[12] = 0x00001800u; pbmb_imap[13] = 0u; pbmb_imap[14] = 0u;
        pbmb_imap[15] = 1u; pbmb_imap[16] = pcib_ph; pbmb_imap[17] = E450_INO_GLM1;
        pbmb_imap[18] = 0x00002000u; pbmb_imap[19] = 0u; pbmb_imap[20] = 0u;
        pbmb_imap[21] = 1u; pbmb_imap[22] = pcib_ph; pbmb_imap[23] = E450_INO_MSER;

        static const char psy_compat[] = "pci108e,8000\0pciclass,060000";
        of_set_str(pcib, "name", "pci");
        of_set_str(pcib, "device_type", "pci");
        of_set_prop(pcib, "compatible", psy_compat, (uint32)sizeof(psy_compat));
        of_set_str(pcib, "model", "SUNW,psycho");
        of_set_u32(pcib, "upa-portid", PSYCHO_MID_0);
        of_set_u32(pcib, "clock-frequency", 33333333u);
        of_set_u32(pcib, "#address-cells", 3u);
        of_set_u32(pcib, "#size-cells", 2u);
        of_set_u32(pcib, "#interrupt-cells", 1u);
        of_set_u32_arr(pcib, "bus-range", bus_r, 2u);
        of_set_u32_arr(pcib, "virtual-dma", vdma, 2u);
        of_set_u32_arr(pcib, "reg", pbmb_reg, 12u);
        of_set_u32_arr(pcib, "ranges", pbmb_ranges, 21u);
        of_set_u32_arr(pcib, "available", pbmb_avail, 10u);
        of_set_u32_arr(pcib, "interrupt-map-mask", imap_mask, 4u);
        of_set_u32_arr(pcib, "interrupt-map", pbmb_imap, 24u);
        {
            /* [PSYCHO]/[E450SM] Mondo error/power INOs (IGN 0x1F = 0x7C0 | ino). */
            static const uint32 pbmb_ints[4] = { 0x7EEu, 0x7EFu, 0x7E5u, 0x7F3u };
            of_set_u32_arr(pcib, "interrupts", pbmb_ints, 4u);
        }

        ebus_n = of_add_node(pcib, "ebus", "/pci@1f,4000/ebus@1");
        of_set_str(ebus_n, "name", "ebus");
        of_set_str(ebus_n, "compatible", "pci108e,1000");
        of_set_u32(ebus_n, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(ebus_n, "device-id", U5_PCI_DID_EBUS2);
        of_set_u32(ebus_n, "revision-id", 0x01u);
        of_set_u32(ebus_n, "class-code", 0x068000u);
        of_set_u32(ebus_n, "#address-cells", 2u);
        of_set_u32(ebus_n, "#size-cells", 1u);
        of_set_u32(ebus_n, "#interrupt-cells", 1u);
        {
            static const uint32 ebus_reg[15] = {
                0x00010800u, 0u, 0u, 0u, 0u,
                0x02010810u, 0u, 0u, 0u, 0x01000000u,
                0x02010814u, 0u, 0u, 0u, 0x01000000u
            };
            static const uint32 ebus_aa[10] = {
                0x82010810u, 0u, E450_EBUS_BAR0_BASE, 0u, 0x01000000u,
                0x82010814u, 0u, E450_EBUS_BAR1_BASE, 0u, 0x01000000u
            };
            static const uint32 ebus_ranges[12] = {
                0x10u, 0x00000000u, 0x82010810u, 0u, E450_EBUS_BAR0_BASE, 0x01000000u,
                0x14u, 0x00000000u, 0x82010814u, 0u, E450_EBUS_BAR1_BASE, 0x01000000u
            };
            static const uint32 ebus_imap_mask[3] = { 0x1Fu, 0x00FFFFFFu, 0x00000007u };
            uint32 ebus_imap[10];
            uint32 eep_n, se_n, env_n;
            static const uint32 eep_reg[3] = { 0x14u, 0x000000u, 0x2000u };
            static const uint32 se_reg[3]  = { 0x14u, 0x400000u, 0x80u };
            static const uint32 env_reg[3] = { 0x14u, E450_EBUS_ENV_OFF, 0x02u };
            ebus_imap[0] = 0x14u; ebus_imap[1] = 0x00400000u; ebus_imap[2] = 1u;
            ebus_imap[3] = pcib_ph; ebus_imap[4] = E450_INO_SE;
            ebus_imap[5] = 0x14u; ebus_imap[6] = E450_EBUS_ENV_OFF; ebus_imap[7] = 1u;
            ebus_imap[8] = pcib_ph; ebus_imap[9] = E450_INO_ENV;
            of_set_u32_arr(ebus_n, "reg", ebus_reg, 15u);
            of_set_u32_arr(ebus_n, "assigned-addresses", ebus_aa, 10u);
            of_set_u32_arr(ebus_n, "ranges", ebus_ranges, 12u);
            of_set_u32_arr(ebus_n, "interrupt-map-mask", ebus_imap_mask, 3u);
            of_set_u32_arr(ebus_n, "interrupt-map", ebus_imap, 10u);

            eep_n = of_add_node(ebus_n, "eeprom", "/pci@1f,4000/ebus@1/eeprom@14,0");
            of_set_str(eep_n, "name", "eeprom");
            of_set_str(eep_n, "model", "mk48t59");
            /* [OBP3]/[M48T59]/[E450SM] Publish pre-mapped OBP VA (locked dTLB[47])
               so Solaris 9 clock calibration reads M48T59 +0x1FF9 instead of VA 0x1FF9. */
            of_set_u32(eep_n, "address", 0xF0800000u);
            of_set_u32_arr(eep_n, "reg", eep_reg, 3u);

            se_n = of_add_node(ebus_n, "se", "/pci@1f,4000/ebus@1/se@14,400000");
            e450_stdout_ph = e450_nodes[se_n].phandle;
            of_set_str(se_n, "name", "se");
            of_set_str(se_n, "device_type", "serial");
            of_set_str(se_n, "compatible", "sab82532");
            of_set_u32_arr(se_n, "reg", se_reg, 3u);
            of_set_u32(se_n, "interrupts", 1u);
            of_set_prop(se_n, "port-a-ignore-cd", NULL, 0u);
            of_set_prop(se_n, "port-b-ignore-cd", NULL, 0u);

            env_n = of_add_node(ebus_n, "envctrl", "/pci@1f,4000/ebus@1/envctrl@14,600000");
            of_set_str(env_n, "name", "envctrl");
            of_set_str(env_n, "compatible", "SUNW,envctrl");
            of_set_u32_arr(env_n, "reg", env_reg, 3u);
            of_set_u32(env_n, "interrupts", 1u);
        }

        hme_n = of_add_node(pcib, "network", "/pci@1f,4000/network@1,1");
        of_set_str(hme_n, "name", "network");
        of_set_str(hme_n, "device_type", "network");
        of_set_str(hme_n, "compatible", "SUNW,hme");
        of_set_u32(hme_n, "vendor-id", U5_PCI_VID_SUN);
        of_set_u32(hme_n, "device-id", U5_PCI_DID_HME);
        of_set_u32(hme_n, "class-code", 0x020000u);
        of_set_u32(hme_n, "interrupts", 1u);
        of_set_u32(hme_n, "hm-rev", 0xC1u);
        of_set_u32(hme_n, "address-bits", 48u);
        of_set_u32(hme_n, "max-frame-size", 1518u);
        {
            uint32 hme_reg[10] = {
                0x00010900u, 0u, 0u, 0u, 0u,
                0x02010910u, 0u, 0u, 0u, 0x00008000u
            };
            uint32 hme_aa[5] = { 0x82010910u, 0u, E450_HME_BAR0_BASE, 0u, 0x00008000u };
            uint8 mac[6];
            ultra5_get_nvram_mac(mac);
            of_set_u32_arr(hme_n, "reg", hme_reg, 10u);
            of_set_u32_arr(hme_n, "assigned-addresses", hme_aa, 5u);
            of_set_prop(hme_n, "local-mac-address", mac, 6u);
        }

        static const char glm_compat[] = "pci1000,f\0SUNW,glm\0pciclass,010000";
        glm0_n = of_add_node(pcib, "scsi", "/pci@1f,4000/scsi@2");
        of_set_str(glm0_n, "name", "scsi");
        of_set_str(glm0_n, "device_type", "scsi-2");
        of_set_prop(glm0_n, "compatible", glm_compat, (uint32)sizeof(glm_compat));
        of_set_u32(glm0_n, "vendor-id", U5_PCI_VID_SYMBIOS);
        of_set_u32(glm0_n, "device-id", U5_PCI_DID_53C875);
        of_set_u32(glm0_n, "class-code", 0x010000u);
        of_set_u32(glm0_n, "interrupts", 1u);
        of_set_u32(glm0_n, "scsi-initiator-id", 7u);
        of_set_u32(glm0_n, "#address-cells", 2u);
        of_set_u32(glm0_n, "#size-cells", 0u);
        {
            uint32 g0_reg[20] = {
                0x00011000u, 0u, 0u, 0u, 0u,
                0x01011010u, 0u, 0u, 0u, 0x00000100u,
                0x02011014u, 0u, 0u, 0u, 0x00000100u,
                0x02011018u, 0u, 0u, 0u, 0x00001000u
            };
            uint32 g0_aa[15] = {
                0x81011010u, 0u, E450_GLM0_IO_BASE,  0u, 0x00000100u,
                0x82011014u, 0u, E450_GLM0_MEM_BASE, 0u, 0x00000100u,
                0x82011018u, 0u, E450_GLM0_RAM_BASE, 0u, 0x00001000u
            };
            of_set_u32_arr(glm0_n, "reg", g0_reg, 20u);
            of_set_u32_arr(glm0_n, "assigned-addresses", g0_aa, 15u);
        }

        sd_n = of_add_node(glm0_n, "disk", "/pci@1f,4000/scsi@2/disk@0,0");
        of_set_str(sd_n, "name", "disk");
        of_set_str(sd_n, "device_type", "block");
        of_set_str(sd_n, "compatible", "sd");
        of_set_u32(sd_n, "target", 0u);
        of_set_u32(sd_n, "lun", 0u);
        {
            static const uint32 sd_reg[2] = { 0u, 0u };
            of_set_u32_arr(sd_n, "reg", sd_reg, 2u);
        }
        e450_disk_ph = e450_nodes[sd_n].phandle;

        glm1_n = of_add_node(pcib, "scsi", "/pci@1f,4000/scsi@3");
        of_set_str(glm1_n, "name", "scsi");
        of_set_str(glm1_n, "device_type", "scsi-2");
        of_set_prop(glm1_n, "compatible", glm_compat, (uint32)sizeof(glm_compat));
        of_set_u32(glm1_n, "vendor-id", U5_PCI_VID_SYMBIOS);
        of_set_u32(glm1_n, "device-id", U5_PCI_DID_53C875);
        of_set_u32(glm1_n, "class-code", 0x010000u);
        of_set_u32(glm1_n, "interrupts", 1u);
        of_set_u32(glm1_n, "scsi-initiator-id", 7u);
        of_set_u32(glm1_n, "#address-cells", 2u);
        of_set_u32(glm1_n, "#size-cells", 0u);
        {
            uint32 g1_reg[20] = {
                0x00011800u, 0u, 0u, 0u, 0u,
                0x01011810u, 0u, 0u, 0u, 0x00000100u,
                0x02011814u, 0u, 0u, 0u, 0x00000100u,
                0x02011818u, 0u, 0u, 0u, 0x00001000u
            };
            uint32 g1_aa[15] = {
                0x81011810u, 0u, E450_GLM1_IO_BASE,  0u, 0x00000100u,
                0x82011814u, 0u, E450_GLM1_MEM_BASE, 0u, 0x00000100u,
                0x82011818u, 0u, E450_GLM1_RAM_BASE, 0u, 0x00001000u
            };
            of_set_u32_arr(glm1_n, "reg", g1_reg, 20u);
            of_set_u32_arr(glm1_n, "assigned-addresses", g1_aa, 15u);
        }

        cd_n = of_add_node(glm1_n, "cdrom", "/pci@1f,4000/scsi@3/disk@6,0");
        of_set_str(cd_n, "name", "disk");
        of_set_str(cd_n, "device_type", "block");
        of_set_str(cd_n, "compatible", "sd");
        of_set_u32(cd_n, "target", 6u);
        of_set_u32(cd_n, "lun", 0u);
        {
            static const uint32 cd_reg[2] = { 6u, 0u };
            of_set_u32_arr(cd_n, "reg", cd_reg, 2u);
        }
        e450_cd_ph = e450_nodes[cd_n].phandle;
    }

    /* Psycho 0 PBM A (pci@1f,2000, 66 MHz) */
    pcia = of_add_node(root, "pci", "/pci@1f,2000");
    {
        uint32 pcia_ph = e450_nodes[pcia].phandle;
        static const uint32 bus_r[2] = { PSYCHO_BUS_PBMA, PSYCHO_BUS_PBMA };
        static const uint32 vdma[2] = { 0xC0000000u, 0x20000000u };
        static const uint32 pbma_reg[12] = {
            0x000001FEu, 0x00002000u, 0u, 0x00000100u,
            0x000001FEu, 0x01000000u, 0u, 0x01000000u,
            0x000001FEu, 0x00000000u, 0u, 0x00010000u
        };
        static const uint32 pbma_ranges[21] = {
            0x00000000u, 0u, 0u,  0x000001FEu, 0x01000000u,  0u, 0x01000000u,
            0x01000000u, 0u, 0u,  0x000001FEu, 0x02000000u,  0u, 0x01000000u,
            0x02000000u, 0u, 0u,  0x000001FFu, 0x00000000u,  1u, 0x00000000u
        };
        static const uint32 pbma_avail[10] = {
            0x01000000u, 0u, 0x00000100u,  0u, 0x0000FF00u,
            0x02000000u, 0u, 0x00100000u,  0u, 0x7FF00000u
        };
        static const uint32 imap_mask[4] = { 0x0000FF00u, 0u, 0u, 0x00000007u };
        uint32 pbma_imap[6];
        pbma_imap[0] = 0x00000800u; pbma_imap[1] = 0u; pbma_imap[2] = 0u;
        pbma_imap[3] = 1u; pbma_imap[4] = pcia_ph; pbma_imap[5] = E450_INO_M64;

        static const char psy_compat[] = "pci108e,8000\0pciclass,060000";
        of_set_str(pcia, "name", "pci");
        of_set_str(pcia, "device_type", "pci");
        of_set_prop(pcia, "compatible", psy_compat, (uint32)sizeof(psy_compat));
        of_set_str(pcia, "model", "SUNW,psycho");
        of_set_u32(pcia, "upa-portid", PSYCHO_MID_0);
        of_set_u32(pcia, "clock-frequency", 66666666u);
        of_set_u32(pcia, "#address-cells", 3u);
        of_set_u32(pcia, "#size-cells", 2u);
        of_set_u32(pcia, "#interrupt-cells", 1u);
        of_set_u32_arr(pcia, "bus-range", bus_r, 2u);
        of_set_u32_arr(pcia, "virtual-dma", vdma, 2u);
        of_set_u32_arr(pcia, "reg", pbma_reg, 12u);
        of_set_u32_arr(pcia, "ranges", pbma_ranges, 21u);
        of_set_u32_arr(pcia, "available", pbma_avail, 10u);
        of_set_u32_arr(pcia, "interrupt-map-mask", imap_mask, 4u);
        of_set_u32_arr(pcia, "interrupt-map", pbma_imap, 6u);
        {
            /* [PSYCHO]/[E450SM] Distinct PBM A error mondo (avoid colliding with PBM B 0x7EE/0x7EF/0x7E5). */
            static const uint32 pcia_ints[1] = { 0x7F2u };
            of_set_u32_arr(pcia, "interrupts", pcia_ints, 1u);
        }
    }

    if (ultra5_m64_screen_console() || ultra5_m64_window_open()) {
        uint32 m64_n = of_add_node(pcia, "SUNW,m64B", "/pci@1f,2000/SUNW,m64B@1");
        of_set_str(m64_n, "name", "SUNW,m64B");
        of_set_str(m64_n, "device_type", "display");
    }

    if (ultra5_mser_is_enabled()) {
        uint32 mb = 0u, md = 0u;
        char path[64];
        ultra5_mser_get_slot(&mb, &md);
        snprintf(path, sizeof(path), "/pci@1f,%s/serial@%u",
                 (mb == PSYCHO_BUS_PBMA) ? "2000" : "4000", md);
        uint32 mser_n = of_add_node((mb == PSYCHO_BUS_PBMA) ? pcia : pcib, "serial", path);
        of_set_str(mser_n, "name", "serial");
        of_set_str(mser_n, "compatible", "pci1415,9501");
    }

    /* Standard E450 aliases */
    alias_name[naliases] = "disk";  alias_target[naliases++] = e450_disk_ph;
    alias_name[naliases] = "disk0"; alias_target[naliases++] = e450_disk_ph;
    alias_name[naliases] = "cdrom"; alias_target[naliases++] = e450_cd_ph;
    alias_name[naliases] = "net";   alias_target[naliases++] = e450_nodes[hme_n].phandle;

    /* Serialize "OFWT" blob to U5_PROM_TREE_OFF */
    nodes_off = 32u;
    nodes_bytes = e450_nnodes * 32u;
    aliases_off = nodes_off + nodes_bytes;
    prop_cur = aliases_off + naliases * 8u;
    pool_cur = prop_cur;
    for (i = 0u; i < e450_nnodes; i++)
        pool_cur += (e450_nodes[i].nprops + 1u) * 16u;

    for (i = 0u; i < e450_nnodes; i++) {
        OF_NODE *n = &e450_nodes[i];
        uint32 noff = U5_PROM_TREE_OFF + nodes_off + i * 32u;
        uint32 inst_path_off = of_tree_append(&pool_cur, n->path, (uint32)strlen(n->path) + 1u, 1u);
        uint32 path_off = inst_path_off;
        uint32 n_props_off = prop_cur;
        uint32 p_i;
        for (p_i = 0u; p_i < n->nprops; p_i++) {
            OF_PROP *p = &n->props[p_i];
            uint32 poff = U5_PROM_TREE_OFF + prop_cur;
            uint32 pname_off = of_tree_append(&pool_cur, p->name, (uint32)strlen(p->name) + 1u, 1u);
            uint32 pval_off = 0u;
            if (p->len > 0u)
                pval_off = of_tree_append(&pool_cur, p->data, p->len, 4u);
            ultra5_prom_patch_u32(poff + 0u,  pname_off);
            ultra5_prom_patch_u32(poff + 4u,  pval_off);
            ultra5_prom_patch_u32(poff + 8u,  p->len);
            ultra5_prom_patch_u32(poff + 12u, of_fnv1a_32(p->name));
            prop_cur += 16u;
        }
        ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 0u,  0u);
        ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 4u,  0u);
        ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 8u,  0u);
        ultra5_prom_patch_u32(U5_PROM_TREE_OFF + prop_cur + 12u, 0u);
        prop_cur += 16u;

        ultra5_prom_patch_u32(noff + 0u,  n->phandle);
        ultra5_prom_patch_u32(noff + 4u,  n->parent);
        ultra5_prom_patch_u32(noff + 8u,  n->child);
        ultra5_prom_patch_u32(noff + 12u, n->peer);
        ultra5_prom_patch_u32(noff + 16u, inst_path_off);
        ultra5_prom_patch_u32(noff + 20u, path_off);
        ultra5_prom_patch_u32(noff + 24u, n_props_off);
        ultra5_prom_patch_u32(noff + 28u, n->nprops);
    }

    for (i = 0u; i < naliases; i++) {
        uint32 aoff = U5_PROM_TREE_OFF + aliases_off + i * 8u;
        uint32 aname_off = of_tree_append(&pool_cur, alias_name[i], (uint32)strlen(alias_name[i]) + 1u, 1u);
        ultra5_prom_patch_u32(aoff + 0u, aname_off);
        ultra5_prom_patch_u32(aoff + 4u, alias_target[i]);
    }

    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 4u,  e450_nnodes);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 8u,  nodes_off);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 12u, naliases);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 16u, aliases_off);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 20u, nodes_bytes);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 24u, naliases * 8u);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 28u, (uint32)SPARC_MACH_BUS);
    ultra5_prom_patch_u32(U5_PROM_TREE_OFF + 0u,  OFW_TREE_MAGIC);

    e450_sram_ih_write(1u, TRUE, e450_stdout_ph, -1, FALSE, 0ULL, 0ULL);
    e450_sram_ih_write(2u, TRUE, e450_stdout_ph, -1, FALSE, 0ULL, 0ULL);
    e450_sram_ih_write(3u, TRUE, e450_mem_ph,    -1, FALSE, 0ULL, 0ULL);
    e450_sram_ih_write(4u, TRUE, e450_vmem_ph,   -1, FALSE, 0ULL, 0ULL);

    ultra5_prom_refresh_sram();
}

t_stat ultra5_prom_boot_host(const char *rel_path, t_bool go)
{
    size_t len;
    if (!rel_path || !rel_path[0])
        return SCPE_ARG;
    if (!sparc_hostfs_is_attached()) {
        sim_printf("HOSTFS: not attached\n");
        return SCPE_UNATT;
    }
    ultra5_prom_init_tree();
    len = strlen(rel_path);
    if (len > 207u) len = 207u;
    ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, rel_path, (uint32)len);
    {
        uint8 nul = 0u;
        ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH + (uint32)len, &nul, 1u);
    }
    ultra5_prom_patch_u32(OF_SRAM_BOOT_MODE, 1u); /* host: */
    ultra5_prom_patch_u32(OF_SRAM_BOOT_UNIT, 0u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_GO, go ? 1u : 0u);
    sparc_cpu.pc = U5_PHYS_PROM + 0x2080ULL;
    sparc_cpu.npc = sparc_cpu.pc + 4ULL;
    return SCPE_OK;
}

t_stat ultra5_prom_boot_device(int unit)
{
    ultra5_prom_init_tree();
    ultra5_prom_patch_u32(OF_SRAM_BOOT_MODE, 2u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_UNIT, (uint32)unit);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_GO, 1u);
    sparc_cpu.pc = U5_PHYS_PROM + 0x2080ULL;
    sparc_cpu.npc = sparc_cpu.pc + 4ULL;
    return SCPE_OK;
}

t_stat ultra5_prom_boot_scsi(uint32 ch, uint32 tid, t_bool is_cdrom)
{
    const char *ba;
    ultra5_prom_init_tree();
    {
        uint8 z[208];
        memset(z, 0, sizeof(z));
        ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, z, sizeof(z));
    }
    ba = getenv("SPARC_BOOTARGS");
    if (ba && ba[0]) {
        size_t len = strlen(ba);
        if (len > 207u) len = 207u;
        ultra5_prom_write_bytes(OF_SRAM_BOOT_PATH, ba, (uint32)len);
    }
    ultra5_prom_patch_u32(OF_SRAM_BOOT_MODE, 3u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_UNIT, is_cdrom ? 2u : 0u);
    ultra5_prom_patch_u32(OF_SRAM_BOOT_GO, 1u);
    ultra5_prom_patch_u32(OF_SRAM_GLM_BOOT_CH, ch);
    ultra5_prom_patch_u32(OF_SRAM_GLM_BOOT_TID, tid);
    sparc_cpu.pc = U5_PHYS_PROM + 0x2080ULL;
    sparc_cpu.npc = sparc_cpu.pc + 4ULL;
    sparc_halt_req = FALSE;
    return SCPE_OK;
}

void ultra5_prom_get_ide_info(int unit, t_bool *present_out, t_bool *atapi_out,
                              uint32 *sectors_out, char *model_out, uint32 model_sz)
{
    (void)unit;
    if (present_out) *present_out = FALSE;
    if (atapi_out)   *atapi_out = FALSE;
    if (sectors_out) *sectors_out = 0u;
    if (model_out && model_sz > 0u) model_out[0] = '\0';
}

static t_bool e450_resolve_cpuid(t_uint64 node_or_id, uint32 *cpuid_out)
{
    uint32 v = (uint32)(node_or_id & 0xFFFFFFFFULL);
    uint32 i;
    if (v < sparc_ncpus && v < SPARC_MAX_CPUS) {
        *cpuid_out = v;
        return TRUE;
    }
    for (i = 0u; i < sparc_ncpus && i < SPARC_MAX_CPUS; i++) {
        if (e450_cpu_ph[i] != 0u && e450_cpu_ph[i] == v) {
            *cpuid_out = i;
            return TRUE;
        }
    }
    return FALSE;
}

void sparc_prom_hypercall(SPARC_CPU *cpu, uint32 imm)
{
    switch (imm) {
    case 2:
        sparc_halt_req = TRUE;
        break;
    case 3:
    case 4: {
        t_bool is_immu = (imm == 3u);
        t_uint64 tag = is_immu ? cpu->immu.tag_access : cpu->dmmu.tag_access;
        t_uint64 va = tag & ~0x1FFFULL;
        fprintf(stderr, "[E450-OFW] unmapped %s TLB miss va=0x%llx tpc=0x%llx tl=%u\n",
                is_immu ? "IMMU" : "DMMU", (unsigned long long)va,
                (unsigned long long)(cpu->tl > 0 ? cpu->tpc[cpu->tl] : cpu->pc),
                cpu->tl);
        sparc_halt_req = TRUE;
        break;
    }
    case 10: { /* [OBP3] SUNW,start-cpu / SUNW,start-cpu-by-cpuid (%o1=nodeid/cpuid, %o2=pc, %o3=arg) */
        uint32 cpuid = 0u;
        t_uint64 node_or_id = sparc_get_reg(cpu, 9u);
        t_uint64 entry_pc   = sparc_get_reg(cpu, 10u);
        t_uint64 entry_arg  = sparc_get_reg(cpu, 11u);
        t_bool ok = e450_resolve_cpuid(node_or_id, &cpuid);
        if (getenv("SPARC_SMP_TRACE")) {
            t_uint64 w0 = 0ULL, w1 = 0ULL, tpa = 0ULL;
            t_bool hit = FALSE;
            uint32 ti;
            if (sparc_mem && entry_pc + 8ULL <= sparc_mem_size) {
                sparc_phys_read(entry_pc, 4u, &w0);
                sparc_phys_read(entry_pc + 4ULL, 4u, &w1);
            }
            for (ti = 0u; ti < SPARC_TLB_ENTRIES; ti++) {
                t_uint64 td = cpu->itlb[ti].data, tg = cpu->itlb[ti].tag;
                t_uint64 mask;
                if (!cpu->itlb[ti].valid || !(td & (1ULL << 63))) continue;
                mask = (((td >> 61) & 3ULL) == 3ULL) ? 0x3FFFFFULL :
                       (((td >> 61) & 3ULL) == 2ULL) ? 0x7FFFFULL :
                       (((td >> 61) & 3ULL) == 1ULL) ? 0xFFFFULL : 0x1FFFULL;
                if ((tg & ~mask) == (entry_pc & ~mask)) {
                    tpa = (td & 0x000001FFFFFFE000ULL & ~mask) | (entry_pc & mask);
                    hit = TRUE;
                    break;
                }
            }
            fprintf(stderr, "[SMP] start-cpu node=0x%llx -> cpuid=%u (ok=%d) pc=0x%llx arg=0x%llx pa_insns=[0x%08x,0x%08x] itlb_hit=%d tpa=0x%llx lsu0=0x%llx\n",
                    (unsigned long long)node_or_id, cpuid, (int)ok,
                    (unsigned long long)entry_pc, (unsigned long long)entry_arg,
                    (uint32)w0, (uint32)w1, (int)hit, (unsigned long long)tpa,
                    (unsigned long long)cpu->lsu_ctrl);
            if (hit && sparc_mem && tpa + 8ULL <= sparc_mem_size) {
                t_uint64 tw0 = 0ULL, tw1 = 0ULL;
                sparc_phys_read(tpa, 4u, &tw0);
                sparc_phys_read(tpa + 4ULL, 4u, &tw1);
                fprintf(stderr, "[SMP]   tpa_insns=[0x%08x,0x%08x]\n", (uint32)tw0, (uint32)tw1);
            }
            fflush(stderr);
        }
        if (ok && sparc_smp_start_cpu(cpuid, entry_pc, entry_arg) == SCPE_OK) {
            sparc_set_reg(cpu, 9u, 0ULL);
        } else {
            sparc_set_reg(cpu, 9u, (t_uint64)-1LL);
        }
        break;
    }
    case 11: /* [OBP3] SUNW,stop-self */
        sparc_smp_stop_self(cpu);
        break;
    case 12: /* [OBP3] SUNW,idle-self */
        sparc_smp_idle_self(cpu);
        break;
    case 13: { /* [OBP3] SUNW,resume-cpu (%o1=nodeid/cpuid) */
        uint32 cpuid = 0u;
        t_uint64 node_or_id = sparc_get_reg(cpu, 9u);
        if (e450_resolve_cpuid(node_or_id, &cpuid) &&
            sparc_smp_resume_cpu(cpuid) == SCPE_OK) {
            sparc_set_reg(cpu, 9u, 0ULL);
        } else {
            sparc_set_reg(cpu, 9u, (t_uint64)-1LL);
        }
        break;
    }
    default:
        break;
    }
}
