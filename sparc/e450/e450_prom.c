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
#include <string.h>

#define OF_MAX_NODES    32u
#define OF_MAX_PROPS    20u
#define OFW_TREE_MAGIC  0x4F465754u /* "OFWT" */

/* Shared PROM scratch SRAM offsets (matches ultra5_prom.S / ofw_cif.S / ofw_boot.S) */
#define OF_SRAM_MEM_SIZE    (U5_PROM_SCRATCH_OFF + 0x000u)
#define OF_SRAM_CLOCK_KHZ   (U5_PROM_SCRATCH_OFF + 0x034u)
#define OF_SRAM_TREE_OFF    (U5_PROM_SCRATCH_OFF + 0x060u)
#define OF_SRAM_BOARD_ID    (U5_PROM_SCRATCH_OFF + 0x064u)
#define OF_SRAM_CLOCK_HZ    (U5_PROM_SCRATCH_OFF + 0x068u)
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
    n->phandle = 0xF0000001u + idx;
    snprintf(n->name, sizeof(n->name), "%s", name);
    snprintf(n->path, sizeof(n->path), "%s", path);
    if (idx > 0u) {
        OF_NODE *p = &e450_nodes[parent_idx];
        n->parent = p->phandle;
        if (p->child == 0u) {
            p->child = n->phandle;
        } else {
            uint32 cur = p->child - 0xF0000001u;
            while (cur < e450_nnodes && e450_nodes[cur].peer != 0u)
                cur = e450_nodes[cur].peer - 0xF0000001u;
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

    ultra5_prom_patch_u64(OF_SRAM_MEM_SIZE,    sparc_mem_size);
    ultra5_prom_patch_u32(OF_SRAM_CLOCK_KHZ,   (uint32)(SPARC_MACH_CLOCK_HZ / 1000u));
    ultra5_prom_patch_u32(OF_SRAM_TREE_OFF,    U5_PROM_TREE_OFF);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_ID,    (uint32)SPARC_MACH_BUS);
    ultra5_prom_patch_u64(OF_SRAM_CLOCK_HZ,    (t_uint64)SPARC_MACH_CLOCK_HZ);
    ultra5_prom_write_bytes(OF_SRAM_NVRAM_MAC, mac, 6u);
    ultra5_prom_patch_u32(OF_SRAM_HOSTID,      ultra5_get_hostid());
    ultra5_prom_patch_u32(OF_SRAM_MEM_PH,      e450_mem_ph);
    ultra5_prom_patch_u32(OF_SRAM_VMEM_PH,     e450_vmem_ph);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_FLAGS, bflags);
    ultra5_prom_patch_u32(OF_SRAM_M64_W,       mw);
    ultra5_prom_patch_u32(OF_SRAM_M64_H,       mh);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_FL2,   bfl2);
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
                char vendor[16], prod[24], rev[8], line[56];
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
                snprintf((char *)(rec + 8u), sizeof(rec) - 8u, "%s", line);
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

    e450_nnodes = 0u;
    root = of_add_node(0u, SPARC_MACH_OFW_NAME, "/");
    of_set_str(root, "name", SPARC_MACH_OFW_NAME);
    of_set_str(root, "compatible", SPARC_MACH_OFW_NAME);
    of_set_str(root, "model", SPARC_MACH_OFW_MODEL);
    of_set_str(root, "device_type", "bootrom");
    of_set_str(root, "banner-name", SPARC_MACH_BANNER);
    of_set_u32(root, "#address-cells", 2u);
    of_set_u32(root, "#size-cells", 2u);
    of_set_u32(root, "clock-frequency", SPARC_MACH_CLOCK_HZ);

    chosen = of_add_node(root, "chosen", "/chosen");
    of_set_str(chosen, "name", "chosen");
    of_set_str(chosen, "bootpath", "/pci@1f,4000/scsi@2/disk@0,0:a");
    of_set_str(chosen, "bootargs", "");
    e450_chosen_ph = e450_nodes[chosen].phandle;

    aliases = of_add_node(root, "aliases", "/aliases");
    of_set_str(aliases, "name", "aliases");

    mem_n = of_add_node(root, "memory", "/memory@0,0");
    of_set_str(mem_n, "name", "memory");
    of_set_str(mem_n, "device_type", "memory");
    e450_mem_ph = e450_nodes[mem_n].phandle;

    vmem_n = of_add_node(root, "virtual-memory", "/virtual-memory");
    of_set_str(vmem_n, "name", "virtual-memory");
    e450_vmem_ph = e450_nodes[vmem_n].phandle;

    cpu_n = of_add_node(root, SPARC_MACH_CPU_NAME, "/" SPARC_MACH_CPU_NAME);
    of_set_str(cpu_n, "name", SPARC_MACH_CPU_NAME);
    of_set_str(cpu_n, "device_type", "cpu");
    of_set_u32(cpu_n, "clock-frequency", SPARC_MACH_CLOCK_HZ);
    of_set_u32(cpu_n, "ecache-size", 4u * 1024u * 1024u);
    of_set_u32(cpu_n, "upa-portid", 0u);
    of_set_u32(cpu_n, "implementation#", (uint32)((SPARC_MACH_VER >> 32) & 0xFFFFu));
    of_set_u32(cpu_n, "mask#", (uint32)((SPARC_MACH_VER >> 24) & 0xFFu));

    /* Psycho 0 PBM B (pci@1f,4000, 33 MHz) */
    pcib = of_add_node(root, "pci", "/pci@1f,4000");
    of_set_str(pcib, "name", "pci");
    of_set_str(pcib, "device_type", "pci");
    of_set_str(pcib, "compatible", "pci108e,8000");
    of_set_u32(pcib, "upa-portid", PSYCHO_MID_0);
    of_set_u32(pcib, "clock-frequency", 33333333u);

    ebus_n = of_add_node(pcib, "ebus", "/pci@1f,4000/ebus@1");
    of_set_str(ebus_n, "name", "ebus");
    of_set_str(ebus_n, "compatible", "pci108e,1000");

    hme_n = of_add_node(pcib, "network", "/pci@1f,4000/network@1,1");
    of_set_str(hme_n, "name", "network");
    of_set_str(hme_n, "device_type", "network");
    of_set_str(hme_n, "compatible", "SUNW,hme");

    glm0_n = of_add_node(pcib, "scsi", "/pci@1f,4000/scsi@2");
    of_set_str(glm0_n, "name", "scsi");
    of_set_str(glm0_n, "device_type", "scsi");
    of_set_str(glm0_n, "compatible", "pci1000,f");

    sd_n = of_add_node(glm0_n, "disk", "/pci@1f,4000/scsi@2/disk@0,0");
    of_set_str(sd_n, "name", "disk");
    of_set_str(sd_n, "device_type", "block");
    e450_disk_ph = e450_nodes[sd_n].phandle;

    glm1_n = of_add_node(pcib, "scsi", "/pci@1f,4000/scsi@3");
    of_set_str(glm1_n, "name", "scsi");
    of_set_str(glm1_n, "device_type", "scsi");
    of_set_str(glm1_n, "compatible", "pci1000,f");

    cd_n = of_add_node(glm1_n, "cdrom", "/pci@1f,4000/scsi@3/disk@6,0");
    of_set_str(cd_n, "name", "disk");
    of_set_str(cd_n, "device_type", "block");
    e450_cd_ph = e450_nodes[cd_n].phandle;

    /* Psycho 0 PBM A (pci@1f,2000, 66 MHz) */
    pcia = of_add_node(root, "pci", "/pci@1f,2000");
    of_set_str(pcia, "name", "pci");
    of_set_str(pcia, "device_type", "pci");
    of_set_str(pcia, "compatible", "pci108e,8000");
    of_set_u32(pcia, "upa-portid", PSYCHO_MID_0);
    of_set_u32(pcia, "clock-frequency", 66666666u);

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

void ultra5_prom_get_ide_info(int unit, t_bool *present_out, t_bool *atapi_out,
                              uint32 *sectors_out, char *model_out, uint32 model_sz)
{
    (void)unit;
    if (present_out) *present_out = FALSE;
    if (atapi_out)   *atapi_out = FALSE;
    if (sectors_out) *sectors_out = 0u;
    if (model_out && model_sz > 0u) model_out[0] = '\0';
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
    default:
        break;
    }
}
