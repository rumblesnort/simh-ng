/* ultra5_prom.c: Clean-room IEEE 1275 Open Firmware PROM & UFS/ELF Bootloader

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
*/

#include "ultra5_defs.h"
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
#define OF_IH_DYN_START 5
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

typedef struct {
    t_bool   used;
    uint32   phandle;
    int      ide_unit;
    t_uint64 part_offset;
    t_uint64 seek_pos;
    char     path[128];
} OF_IHANDLE;

static OF_NODE of_nodes[OF_MAX_NODES];
static uint32  of_nnodes = 0;
static OF_IHANDLE of_ihandles[OF_MAX_IHANDLES];
static t_bool  of_initialized = FALSE;
static t_uint64 of_claim_next = 0x02000000ULL;
static t_uint64 of_phys_next  = 0x02000000ULL;
static t_uint64 of_virt_next  = 0x02000000ULL;
static uint32  of_chosen_id = 0;
static uint32  of_stdout_ph = 0;
static uint32  of_mem_ph = 0;
static uint32  of_vmem_ph = 0;
static uint32  of_cd_ph = 0;
static uint32  of_disk_ph = 0;
static uint32  of_unknown_log_cnt = 0;

static t_bool of_trace_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SPARC_OFW_TRACE");
        cached = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    return cached ? TRUE : FALSE;
}

#define OF_MAX_MAPS 512
typedef struct {
    t_uint64 va;
    t_uint64 pa;
    t_uint64 size;
    t_uint64 mode;
    t_bool   valid;
} OF_MAP;

static OF_MAP of_maps[OF_MAX_MAPS];

typedef struct {
    t_uint64 start;
    t_uint64 end;
} OF_RANGE;

#define OF_MAX_PHYS_USED 128
static OF_RANGE of_phys_used[OF_MAX_PHYS_USED];
static uint32   of_n_phys_used = 0;

static void of_phys_record_used(t_uint64 start, t_uint64 sz)
{
    t_uint64 rsz = (sz + 0x1FFFULL) & ~0x1FFFULL;
    t_uint64 end;
    if (rsz == 0) rsz = 8192ULL;
    start &= ~0x1FFFULL;
    end = start + rsz;
    if (end <= start) return;
    if (of_n_phys_used < OF_MAX_PHYS_USED) {
        of_phys_used[of_n_phys_used].start = start;
        of_phys_used[of_n_phys_used].end = end;
        of_n_phys_used++;
    }
}

static t_uint64 of_phys_alloc(t_uint64 sz, t_uint64 align)
{
    t_uint64 al = (align >= 8192ULL) ? align : 8192ULL;
    t_uint64 rsz = (sz + 0x1FFFULL) & ~0x1FFFULL;
    t_uint64 pa;
    if (rsz == 0) rsz = 8192ULL;
    pa = (of_phys_next + al - 1ULL) & ~(al - 1ULL);
    if (pa + rsz > sparc_mem_size) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] of_phys_alloc FAILED sz=0x%llx align=0x%llx next=0x%llx mem=0x%llx\n",
                    (unsigned long long)sz, (unsigned long long)align,
                    (unsigned long long)of_phys_next, (unsigned long long)sparc_mem_size);
        return 0;
    }
    of_phys_next = pa + rsz;
    return pa;
}

static void of_install_tte_range(t_uint64 va, t_uint64 pa, t_uint64 size, t_bool exec_ok, t_bool locked)
{
    t_uint64 off = 0;
    while (off < size) {
        t_uint64 rem = size - off;
        t_uint64 cva = va + off;
        t_uint64 cpa = pa + off;
        t_uint64 psz = 8192ULL;
        t_uint64 sz_bits = 0ULL;
        if (rem >= 0x400000ULL && ((cva | cpa) & 0x3FFFFFULL) == 0) {
            psz = 0x400000ULL; sz_bits = 3ULL;
        } else if (rem >= 0x80000ULL && ((cva | cpa) & 0x7FFFFULL) == 0) {
            psz = 0x80000ULL; sz_bits = 2ULL;
        } else if (rem >= 0x10000ULL && ((cva | cpa) & 0xFFFFULL) == 0) {
            psz = 0x10000ULL; sz_bits = 1ULL;
        }
        {
            t_uint64 tte = (1ULL << 63) | (sz_bits << 61) |
                           (cpa & 0x000001FFFFFFE000ULL) |
                           (locked ? (1ULL << 6) : 0ULL) |
                           ((cpa >= sparc_mem_size) ? (1ULL << 3) : 0ULL) |
                           (1ULL << 2) | (1ULL << 1);
            if (exec_ok) {
                sparc_cpu.immu.tag_access = cva & ~0x1FFFULL;
                sparc_asi_store(&sparc_cpu, 0, ASI_ITLB_DATA_IN, 8, tte);
            }
            sparc_cpu.dmmu.tag_access = cva & ~0x1FFFULL;
            sparc_asi_store(&sparc_cpu, 0, ASI_DTLB_DATA_IN, 8, tte);
        }
        off += psz;
    }
}

static void of_map_add(t_uint64 va, t_uint64 pa, t_uint64 size, t_uint64 mode)
{
    uint32 i;
    va &= ~0x1FFFULL;
    pa &= ~0x1FFFULL;
    size = (size + 0x1FFFULL) & ~0x1FFFULL;
    if (size == 0) return;
    if (mode == (t_uint64)-1LL || mode == 0ULL)
        mode = 0x36ULL; /* CP|CV|P|W [US2I] */
    for (i = 0; i < OF_MAX_MAPS; i++) {
        if (of_maps[i].valid && of_maps[i].va == va && of_maps[i].size == size) {
            of_maps[i].pa = pa;
            of_maps[i].mode = mode;
            of_install_tte_range(va, pa, size, TRUE, FALSE);
            return;
        }
    }
    for (i = 0; i < OF_MAX_MAPS; i++) {
        if (!of_maps[i].valid) {
            of_maps[i].va = va;
            of_maps[i].pa = pa;
            of_maps[i].size = size;
            of_maps[i].mode = mode;
            of_maps[i].valid = TRUE;
            of_install_tte_range(va, pa, size, TRUE, FALSE);
            return;
        }
    }
    if (of_trace_enabled())
        fprintf(stderr, "[OFW] of_map_add FULL (%d entries) va=0x%llx pa=0x%llx sz=0x%llx\n",
                OF_MAX_MAPS, (unsigned long long)va, (unsigned long long)pa, (unsigned long long)size);
}

static void of_map_remove(t_uint64 va, t_uint64 size)
{
    uint32 i;
    t_uint64 off, end;
    va &= ~0x1FFFULL;
    size = (size + 0x1FFFULL) & ~0x1FFFULL;
    if (size == 0) return;
    end = (va + size < va) ? 0xFFFFFFFFFFFFE000ULL : (va + size);
    for (i = 0; i < OF_MAX_MAPS; i++) {
        t_uint64 mva, mend;
        if (!of_maps[i].valid) continue;
        mva = of_maps[i].va;
        mend = (mva + of_maps[i].size < mva) ? 0xFFFFFFFFFFFFE000ULL : (mva + of_maps[i].size);
        if (mend <= va || mva >= end) continue;
        if (mva >= va && mend <= end) {
            of_maps[i].valid = FALSE;
        } else if (mva < va && mend > end) {
            t_uint64 right_va = end;
            t_uint64 right_pa = of_maps[i].pa + (end - mva);
            t_uint64 right_sz = mend - end;
            t_uint64 mode = of_maps[i].mode;
            uint32 j;
            of_maps[i].size = va - mva;
            for (j = 0; j < OF_MAX_MAPS; j++) {
                if (!of_maps[j].valid) {
                    of_maps[j].va = right_va;
                    of_maps[j].pa = right_pa;
                    of_maps[j].size = right_sz;
                    of_maps[j].mode = mode;
                    of_maps[j].valid = TRUE;
                    break;
                }
            }
        } else if (mva < va) {
            of_maps[i].size = va - mva;
        } else {
            t_uint64 diff = end - mva;
            of_maps[i].va = end;
            of_maps[i].pa += diff;
            of_maps[i].size = mend - end;
        }
    }
    if (size <= 0x80000ULL) {
        for (off = 0; off < size; off += 0x2000ULL) {
            sparc_asi_store(&sparc_cpu, va + off, ASI_IMMU_DEMAP, 8, 0);
            sparc_asi_store(&sparc_cpu, va + off, ASI_DMMU_DEMAP, 8, 0);
        }
    } else {
        /* Demap All (type=2 at VA bit 7:6 -> 0x80) */
        sparc_asi_store(&sparc_cpu, 0x80ULL, ASI_IMMU_DEMAP, 8, 0);
        sparc_asi_store(&sparc_cpu, 0x80ULL, ASI_DMMU_DEMAP, 8, 0);
    }
}

static t_bool of_map_lookup(t_uint64 va, t_uint64 *pa, t_uint64 *mode, t_uint64 *sz_bits)
{
    uint32 i;
    for (i = 0; i < OF_MAX_MAPS; i++) {
        if (of_maps[i].valid && va >= of_maps[i].va && va < of_maps[i].va + of_maps[i].size) {
            t_uint64 base_pa = of_maps[i].pa + (va - of_maps[i].va);
            t_uint64 sb = 0ULL;
            if (of_maps[i].size >= 0x400000ULL && ((of_maps[i].va | of_maps[i].pa) & 0x3FFFFFULL) == 0)
                sb = 3ULL;
            else if (of_maps[i].size >= 0x80000ULL && ((of_maps[i].va | of_maps[i].pa) & 0x7FFFFULL) == 0)
                sb = 2ULL;
            else if (of_maps[i].size >= 0x10000ULL && ((of_maps[i].va | of_maps[i].pa) & 0xFFFFULL) == 0)
                sb = 1ULL;
            if (pa) *pa = base_pa;
            if (mode) *mode = of_maps[i].mode;
            if (sz_bits) *sz_bits = sb;
            return TRUE;
        }
    }
    return FALSE;
}

static void of_handle_tlb_miss(SPARC_CPU *cpu, t_bool is_immu)
{
    t_uint64 tag = is_immu ? cpu->immu.tag_access : cpu->dmmu.tag_access;
    t_uint64 va = tag & ~0x1FFFULL;
    t_uint64 pa = 0;
    if (of_map_lookup(va, &pa, NULL, NULL)) {
        t_uint64 tte = (1ULL << 63) | (pa & 0x000001FFFFFFE000ULL) | 0x06ULL;
        if (is_immu)
            sparc_asi_store(cpu, 0, ASI_ITLB_DATA_IN, 8, tte);
        else
            sparc_asi_store(cpu, 0, ASI_DTLB_DATA_IN, 8, tte);
        return;
    }
    if (va < sparc_mem_size) {
        t_uint64 tte = (1ULL << 63) | (va & 0x000001FFFFFFE000ULL) | 0x06ULL;
        if (is_immu)
            sparc_asi_store(cpu, 0, ASI_ITLB_DATA_IN, 8, tte);
        else
            sparc_asi_store(cpu, 0, ASI_DTLB_DATA_IN, 8, tte);
        return;
    }
    fprintf(stderr, "[OFW] unmapped %s TLB miss va=0x%llx\n", is_immu ? "IMMU" : "DMMU", (unsigned long long)va);
    sparc_halt_req = TRUE;
}

static uint16 be16(const uint8 *p)
{
    return (uint16)(((uint16)p[0] << 8) | p[1]);
}

static uint32 be32(const uint8 *p)
{
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}

static t_uint64 be64(const uint8 *p)
{
    return ((t_uint64)be32(p) << 32) | be32(p + 4);
}

static uint32 of_add_node(uint32 parent, const char *name, const char *path)
{
    uint32 id = of_nnodes++;
    OF_NODE *n = &of_nodes[id];
    memset(n, 0, sizeof(*n));
    n->phandle = 0xF0000000u + id;
    n->parent = parent ? of_nodes[parent].phandle : 0;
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

static void of_build_tree(void)
{
    uint32 root, cpu_n, mem_n, vmem_n, chosen_n, aliases_n, opts_n, oprom_n;

    of_nnodes = 0;
    memset(of_ihandles, 0, sizeof(of_ihandles));

    root = of_add_node(0, SPARC_MACH_OFW_NAME, "/");
    of_set_str(root, "name", SPARC_MACH_OFW_NAME);
    of_set_str(root, "compatible", SPARC_MACH_OFW_NAME);
    of_set_str(root, "model", SPARC_MACH_OFW_MODEL);
    of_set_str(root, "device_type", "upa");
    of_set_u32(root, "#address-cells", 2);
    of_set_u32(root, "#size-cells", 2);
    of_set_u32(root, "clock-frequency", SPARC_MACH_CLOCK_HZ);
    of_set_u32(root, "upa-portid", 0);
    of_set_str(root, "banner-name", SPARC_MACH_BANNER);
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
        uint32 reg[4] = { 0, 0, 0, (uint32)sparc_mem_size };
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

    opts_n = of_add_node(root, "options", "/options");
    of_set_str(opts_n, "name", "options");
    of_set_str(opts_n, "input-device", "ttya");
    of_set_str(opts_n, "output-device", "ttya");
    of_set_str(opts_n, "boot-device", "disk net");
    of_set_str(opts_n, "ttya-ignore-cd", "true");
    of_set_str(opts_n, "ttyb-ignore-cd", "true");
    of_set_str(opts_n, "ttya-mode", "9600,8,n,1,-");
    of_set_str(opts_n, "ttyb-mode", "9600,8,n,1,-");

    oprom_n = of_add_node(root, "openprom", "/openprom");
    of_set_str(oprom_n, "name", "openprom");
    of_set_str(oprom_n, "model", "SUNW,3.11");
    of_set_prop(oprom_n, "aligned-allocator", NULL, 0);

#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    {
        uint32 sbus_n, zs_n, eeprom_n, scsi_n, sd_n, net_n;
        sbus_n = of_add_node(root, "sbus", "/sbus@1f,0");
        of_set_str(sbus_n, "name", "sbus");
        of_set_str(sbus_n, "device_type", "sbus");

        zs_n = of_add_node(sbus_n, "zs", "/sbus@1f,0/zs@f,1100000");
        of_stdout_ph = of_nodes[zs_n].phandle;
        of_set_str(zs_n, "name", "zs");
        of_set_str(zs_n, "device_type", "serial");

        eeprom_n = of_add_node(sbus_n, "eeprom", "/sbus@1f,0/eeprom@f,1200000");
        of_set_str(eeprom_n, "name", "eeprom");

#if SPARC_MACH_HAS_FAS
        scsi_n = of_add_node(sbus_n, "SUNW,fas", "/sbus@1f,0/SUNW,fas@e,8800000");
        of_set_str(scsi_n, "name", "SUNW,fas");
        sd_n = of_add_node(scsi_n, "sd", "/sbus@1f,0/SUNW,fas@e,8800000/sd");
        of_set_str(chosen_n, "bootpath", "/sbus@1f,0/SUNW,fas@e,8800000/sd@6,0:f");
        of_set_str(aliases_n, "disk", "/sbus@1f,0/SUNW,fas@e,8800000/sd@0,0");
        of_set_str(aliases_n, "cdrom", "/sbus@1f,0/SUNW,fas@e,8800000/sd@6,0:f");
#else
        scsi_n = of_add_node(sbus_n, "SUNW,esp", "/sbus@1f,0/SUNW,esp@e,8800000");
        of_set_str(scsi_n, "name", "SUNW,esp");
        sd_n = of_add_node(scsi_n, "sd", "/sbus@1f,0/SUNW,esp@e,8800000/sd");
        of_set_str(chosen_n, "bootpath", "/sbus@1f,0/SUNW,esp@e,8800000/sd@6,0:f");
        of_set_str(aliases_n, "disk", "/sbus@1f,0/SUNW,esp@e,8800000/sd@0,0");
        of_set_str(aliases_n, "cdrom", "/sbus@1f,0/SUNW,esp@e,8800000/sd@6,0:f");
#endif
        of_cd_ph = of_nodes[sd_n].phandle;
        of_disk_ph = of_nodes[sd_n].phandle;
        of_set_str(scsi_n, "device_type", "scsi");
        of_set_str(sd_n, "name", "sd");
        of_set_str(sd_n, "device_type", "block");

#if SPARC_MACH_HAS_HME
        net_n = of_add_node(sbus_n, "SUNW,hme", "/sbus@1f,0/SUNW,hme@e,8c00000");
        of_set_str(net_n, "name", "SUNW,hme");
        of_set_str(aliases_n, "net", "/sbus@1f,0/SUNW,hme@e,8c00000");
#else
        net_n = of_add_node(sbus_n, "le", "/sbus@1f,0/le@e,c00000");
        of_set_str(net_n, "name", "le");
        of_set_str(aliases_n, "net", "/sbus@1f,0/le@e,c00000");
#endif
        of_set_str(net_n, "device_type", "network");
        of_set_str(aliases_n, "ttya", "/sbus@1f,0/zs@f,1100000:a");
    }
#elif SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
    {
        uint32 pci_n, ebus_n, net_n, isa_n, ser_n, rtc_n, ide_n, disk_n, cd_n;
        pci_n = of_add_node(root, "pci", "/pci@1f,0");
        of_set_str(pci_n, "name", "pci");
        of_set_str(pci_n, "device_type", "pci");
        of_set_str(pci_n, "compatible", "pci108e,a001");

        ebus_n = of_add_node(pci_n, "ebus", "/pci@1f,0/ebus@c");
        of_set_str(ebus_n, "name", "ebus");
        of_set_str(ebus_n, "compatible", "pci108e,1100");

        net_n = of_add_node(pci_n, "network", "/pci@1f,0/network@c,1");
        of_set_str(net_n, "name", "network");
        of_set_str(net_n, "device_type", "network");
        of_set_str(net_n, "compatible", "SUNW,eri");

        isa_n = of_add_node(pci_n, "isa", "/pci@1f,0/isa@7");
        of_set_str(isa_n, "name", "isa");
        of_set_str(isa_n, "compatible", "pci10b9,1533");

        ser_n = of_add_node(isa_n, "serial", "/pci@1f,0/isa@7/serial@0,3f8");
        of_stdout_ph = of_nodes[ser_n].phandle;
        of_set_str(ser_n, "name", "serial");
        of_set_str(ser_n, "device_type", "serial");

        rtc_n = of_add_node(isa_n, "rtc", "/pci@1f,0/isa@7/rtc@0,70");
        of_set_str(rtc_n, "name", "rtc");

        ide_n = of_add_node(pci_n, "ide", "/pci@1f,0/ide@d");
        of_set_str(ide_n, "name", "ide");
        of_set_str(ide_n, "device_type", "ide");
        of_set_str(ide_n, "compatible", "pci10b9,5229");

        disk_n = of_add_node(ide_n, "disk", "/pci@1f,0/ide@d/disk");
        of_disk_ph = of_nodes[disk_n].phandle;
        of_set_str(disk_n, "name", "disk");
        of_set_str(disk_n, "device_type", "block");

        cd_n = of_add_node(ide_n, "cdrom", "/pci@1f,0/ide@d/cdrom");
        of_cd_ph = of_nodes[cd_n].phandle;
        of_set_str(cd_n, "name", "cdrom");
        of_set_str(cd_n, "device_type", "block");

        of_set_str(chosen_n, "bootpath", "/pci@1f,0/ide@d/cdrom@2,0:f");
        of_set_str(aliases_n, "disk", "/pci@1f,0/ide@d/disk@0,0");
        of_set_str(aliases_n, "cdrom", "/pci@1f,0/ide@d/cdrom@2,0:f");
        of_set_str(aliases_n, "ttya", "/pci@1f,0/isa@7/serial@0,3f8");
        of_set_str(aliases_n, "net", "/pci@1f,0/network@c,1");
    }
#else /* SPARC_BUS_SABRE (Ultra 5) */
    {
        uint32 pci_n, simba_b, ebus_n, eeprom_n, se_n, su_n, ide_n, disk_n, cd_n, net_n, m64_n;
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
            static const uint32 vdma[2] = { 0xC0000000u, 0x40000000u };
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
            static const uint32 sabre_ints[4] = { 0x7F0u, 0x7F1u, 0x7F2u, 0x7EEu };
            of_set_u32_arr(pci_n, "bus-range", bus_r, 2);
            of_set_u32_arr(pci_n, "virtual-dma", vdma, 2);
            of_set_u32_arr(pci_n, "reg", sabre_reg, 12);
            of_set_u32_arr(pci_n, "ranges", sabre_ranges, 21);
            of_set_u32_arr(pci_n, "interrupts", sabre_ints, 4);
        }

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
            static const uint32 simba_ranges[16] = {
                0x01000000u, 0u, 0u,  0x01000000u, 0u, 0u,  0u, 0x01000000u,
                0x02000000u, 0u, 0u,  0x02000000u, 0u, 0u,  0u, 0xFFF00000u
            };
            static const uint32 simba_imap_mask[4] = { 0x0000FF00u, 0u, 0u, 0x00000007u };
            uint32 simba_imap[18];
            simba_imap[0] = 0x00001800u; simba_imap[1] = 0u; simba_imap[2] = 0u;
            simba_imap[3] = 1u; simba_imap[4] = pci_ph; simba_imap[5] = U5_INO_IDE;
            simba_imap[6] = 0x00000900u; simba_imap[7] = 0u; simba_imap[8] = 0u;
            simba_imap[9] = 1u; simba_imap[10] = pci_ph; simba_imap[11] = U5_INO_HME;
            simba_imap[12] = 0x00001000u; simba_imap[13] = 0u; simba_imap[14] = 0u;
            simba_imap[15] = 1u; simba_imap[16] = pci_ph; simba_imap[17] = 0x22u;
            of_set_u32_arr(simba_b, "reg", simba_reg, 5);
            of_set_u32_arr(simba_b, "bus-range", simba_bus, 2);
            of_set_u32_arr(simba_b, "ranges", simba_ranges, 16);
            of_set_u32_arr(simba_b, "interrupt-map-mask", simba_imap_mask, 4);
            of_set_u32_arr(simba_b, "interrupt-map", simba_imap, 18);
        }

        ebus_n = of_add_node(simba_b, "ebus", "/pci@1f,0/pci@1,1/ebus@1");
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
            static const uint32 ebus_ranges[6] = {
                0x14u, 0x00000000u, 0x82010814u, 0u, U5_EBUS_BAR1_BASE, 0x01000000u
            };
            static const uint32 ebus_imap_mask[3] = { 0x1Fu, 0x00FFFFFFu, 0x00000007u };
            uint32 ebus_imap[10];
            ebus_imap[0] = 0x14u; ebus_imap[1] = 0x00400000u; ebus_imap[2] = 1u;
            ebus_imap[3] = pci_ph; ebus_imap[4] = U5_INO_SE;
            ebus_imap[5] = 0x14u; ebus_imap[6] = 0x003062F8u; ebus_imap[7] = 1u;
            ebus_imap[8] = pci_ph; ebus_imap[9] = U5_INO_SU_KBD;
            of_set_u32_arr(ebus_n, "reg", ebus_reg, 15);
            of_set_u32_arr(ebus_n, "assigned-addresses", ebus_aa, 10);
            of_set_u32_arr(ebus_n, "ranges", ebus_ranges, 6);
            of_set_u32_arr(ebus_n, "interrupt-map-mask", ebus_imap_mask, 3);
            of_set_u32_arr(ebus_n, "interrupt-map", ebus_imap, 10);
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

        of_set_str(chosen_n, "bootpath", "/pci@1f,0/pci@1,1/ide@3/cdrom@2,0:f");
        of_set_str(aliases_n, "disk", "/pci@1f,0/pci@1,1/ide@3/disk@0,0");
        of_set_str(aliases_n, "cdrom", "/pci@1f,0/pci@1,1/ide@3/cdrom@2,0:f");
        of_set_str(aliases_n, "ttya", "/pci@1f,0/pci@1,1/ebus@1/se@14,400000:a");
        of_set_str(aliases_n, "net", "/pci@1f,0/pci@1,1/network@1,1");
    }
#endif

    of_ihandles[1].used = TRUE; of_ihandles[1].phandle = of_stdout_ph; of_ihandles[1].ide_unit = -1;
    of_ihandles[2].used = TRUE; of_ihandles[2].phandle = of_stdout_ph; of_ihandles[2].ide_unit = -1;
    of_ihandles[3].used = TRUE; of_ihandles[3].phandle = of_mem_ph;    of_ihandles[3].ide_unit = -1;
    of_ihandles[4].used = TRUE; of_ihandles[4].phandle = of_vmem_ph;   of_ihandles[4].ide_unit = -1;
    of_initialized = TRUE;
}

static OF_NODE *of_find_by_phandle(uint32 ph)
{
    uint32 idx;
    if (ph < 0xF0000000u)
        return NULL;
    idx = ph - 0xF0000000u;
    if (idx >= of_nnodes)
        return NULL;
    return &of_nodes[idx];
}

static OF_IHANDLE *of_find_ihandle(uint32 ih)
{
    uint32 idx;
    if (ih < OF_IH_BASE)
        return NULL;
    idx = ih - OF_IH_BASE;
    if (idx >= OF_MAX_IHANDLES || !of_ihandles[idx].used)
        return NULL;
    return &of_ihandles[idx];
}

static OF_NODE *of_find_by_path(const char *path)
{
    uint32 i;
    char clean[128];
    size_t len;
    if (!path || !*path)
        return NULL;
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

/* ==================== Sun VTOC & Big-Endian UFS Reader ==================== */
static t_bool vtoc_slice_offset(int ide_unit, int slice, t_uint64 *byte_off)
{
    uint8 s0[512];
    uint16 magic, nhead, nsect;
    uint32 cyl, nblk;
    if (slice < 0 || slice > 7)
        return FALSE;
    if (!ultra5_ide_read_sectors(ide_unit, 0, 1, s0))
        return FALSE;
    magic = be16(s0 + 508);
    if (magic != 0xDABE) {
        *byte_off = 0;
        return TRUE;
    }
    nhead = be16(s0 + 436);
    nsect = be16(s0 + 438);
    cyl = be32(s0 + 444 + slice * 8);
    nblk = be32(s0 + 444 + slice * 8 + 4);
    if (nblk == 0)
        return FALSE;
    *byte_off = (t_uint64)cyl * (t_uint64)nhead * (t_uint64)nsect * 512ULL;
    return TRUE;
}

static t_bool ufs_read_bytes(int ide_unit, t_uint64 part_off, t_uint64 off, uint32 len, uint8 *out)
{
    uint8 sec[512];
    t_uint64 cur = 0;
    while (cur < len) {
        t_uint64 lba = (part_off + off + cur) / 512ULL;
        uint32 soff = (uint32)((part_off + off + cur) % 512ULL);
        uint32 chunk = 512u - soff;
        if (chunk > len - (uint32)cur)
            chunk = len - (uint32)cur;
        if (!ultra5_ide_read_sectors(ide_unit, lba, 1, sec))
            return FALSE;
        memcpy(out + cur, sec + soff, chunk);
        cur += chunk;
    }
    return TRUE;
}

typedef struct {
    int      ide_unit;
    t_uint64 part_off;
    uint32   bsize;
    uint32   fsize;
    uint32   iblkno;
    uint32   cgoffset;
    uint32   cgmask;
    uint32   ipg;
    uint32   fpg;
} UFS_FS;

static t_bool ufs_mount(int ide_unit, t_uint64 part_off, UFS_FS *fs)
{
    uint8 sb[1536];
    if (!ufs_read_bytes(ide_unit, part_off, 8192, sizeof(sb), sb))
        return FALSE;
    if (be32(sb + 1372) != 0x00011954u)
        return FALSE;
    fs->ide_unit = ide_unit;
    fs->part_off = part_off;
    fs->iblkno   = be32(sb + 16);
    fs->cgoffset = be32(sb + 24);
    fs->cgmask   = be32(sb + 28);
    fs->bsize    = be32(sb + 48);
    fs->fsize    = be32(sb + 52);
    fs->ipg      = be32(sb + 184);
    fs->fpg      = be32(sb + 188);
    return (fs->bsize >= 4096 && fs->fsize >= 512 && fs->ipg > 0);
}

static t_bool ufs_read_inode_data(const UFS_FS *fs, uint32 ino, uint8 **buf_out, uint32 *sz_out)
{
    uint32 cg = ino / fs->ipg;
    uint32 idx = ino % fs->ipg;
    uint32 cgstart = fs->fpg * cg + fs->cgoffset * (cg & ~fs->cgmask);
    t_uint64 ioff = (t_uint64)(cgstart + fs->iblkno) * fs->fsize + (t_uint64)idx * 128ULL;
    uint8 raw[128];
    uint32 sz, pos = 0, i;
    uint8 *buf;

    if (!ufs_read_bytes(fs->ide_unit, fs->part_off, ioff, 128, raw))
        return FALSE;
    sz = (uint32)be64(raw + 8);
    if (sz > 16u * 1024u * 1024u)
        return FALSE;
    buf = (uint8 *)calloc(1, sz + fs->bsize);
    if (!buf)
        return FALSE;

    for (i = 0; i < 12 && pos < sz; i++) {
        uint32 blk = be32(raw + 40 + i * 4);
        uint32 chunk = (sz - pos < fs->bsize) ? (sz - pos) : fs->bsize;
        if (blk)
            ufs_read_bytes(fs->ide_unit, fs->part_off, (t_uint64)blk * fs->fsize, chunk, buf + pos);
        pos += chunk;
    }
    if (pos < sz) {
        uint32 ib0 = be32(raw + 88);
        if (ib0) {
            uint8 *ptrs = (uint8 *)malloc(fs->bsize);
            if (ptrs) {
                if (ufs_read_bytes(fs->ide_unit, fs->part_off, (t_uint64)ib0 * fs->fsize, fs->bsize, ptrs)) {
                    uint32 nptrs = fs->bsize / 4u;
                    for (i = 0; i < nptrs && pos < sz; i++) {
                        uint32 blk = be32(ptrs + i * 4);
                        uint32 chunk = (sz - pos < fs->bsize) ? (sz - pos) : fs->bsize;
                        if (blk)
                            ufs_read_bytes(fs->ide_unit, fs->part_off, (t_uint64)blk * fs->fsize, chunk, buf + pos);
                        pos += chunk;
                    }
                }
                free(ptrs);
            }
        }
    }

    *buf_out = buf;
    *sz_out = sz;
    return TRUE;
}

static t_bool ufs_lookup(const UFS_FS *fs, const char *path, uint32 *ino_out)
{
    uint32 ino = 2;
    char tmp[256];
    char *p, *tok;
    snprintf(tmp, sizeof(tmp), "%s", path);
    p = tmp;
    while (*p == '/') p++;
    while (*p) {
        uint8 *dir = NULL;
        uint32 dsz = 0, pos = 0;
        t_bool found = FALSE;
        tok = p;
        while (*p && *p != '/') p++;
        if (*p == '/') *p++ = '\0';
        while (*p == '/') p++;
        if (!*tok) continue;
        if (!ufs_read_inode_data(fs, ino, &dir, &dsz))
            return FALSE;
        while (pos + 8 <= dsz) {
            uint32 d_ino = be32(dir + pos);
            uint16 reclen = be16(dir + pos + 4);
            uint16 namlen = be16(dir + pos + 6);
            if (reclen == 0) break;
            if (d_ino != 0 && namlen == strlen(tok) && memcmp(dir + pos + 8, tok, namlen) == 0) {
                ino = d_ino;
                found = TRUE;
                break;
            }
            pos += reclen;
        }
        free(dir);
        if (!found)
            return FALSE;
    }
    *ino_out = ino;
    return TRUE;
}

/* ==================== PROM Bootloader ==================== */
static void prom_puts(const char *s)
{
    while (*s) {
        if (*s == '\n')
            sim_putchar('\r');
        sim_putchar(*s++);
    }
}

t_stat ultra5_prom_boot_device(int ide_unit)
{
    UFS_FS fs;
    t_uint64 part_off = 0;
    int slice = ultra5_ide_is_cdrom(ide_unit) ? 5 : 0;
    uint32 ino = 0;
    uint8 *elf = NULL;
    uint32 elf_sz = 0;
    t_uint64 entry = 0, phoff = 0;
    uint16 phent = 0, phnum = 0, i;

    if (!ultra5_ide_is_attached(ide_unit))
        return SCPE_UNATT;
    if (!of_initialized)
        of_build_tree();

    {
        char bp[128];
        if (ultra5_ide_is_cdrom(ide_unit)) {
            snprintf(bp, sizeof(bp), "%s@2,0:f",
                     (SPARC_MACH_BUS == SPARC_BUS_SBUS) ? "/sbus@1f,0/SUNW,fas@e,8800000/sd" :
                     (SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD) ? "/pci@1f,0/ide@d/cdrom" :
                     "/pci@1f,0/pci@1,1/ide@3/cdrom");
        } else {
            snprintf(bp, sizeof(bp), "%s@0,0:a",
                     (SPARC_MACH_BUS == SPARC_BUS_SBUS) ? "/sbus@1f,0/SUNW,fas@e,8800000/sd" :
                     (SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD) ? "/pci@1f,0/ide@d/disk" :
                     "/pci@1f,0/pci@1,1/ide@3/disk");
        }
        of_set_str(of_chosen_id, "bootpath", bp);
    }

    if (!vtoc_slice_offset(ide_unit, slice, &part_off) || !ufs_mount(ide_unit, part_off, &fs))
        return SCPE_FMT;

    /* Check .SUNW-boot-redirect on CD-ROM :f -> :b */
    if (ultra5_ide_is_cdrom(ide_unit) && ufs_lookup(&fs, "/.SUNW-boot-redirect", &ino)) {
        uint8 *redir = NULL;
        uint32 rsz = 0;
        if (ufs_read_inode_data(&fs, ino, &redir, &rsz)) {
            if (rsz > 0 && redir[0] >= '0' && redir[0] <= '7') {
                int new_slice = redir[0] - '0';
                t_uint64 new_off = 0;
                if (vtoc_slice_offset(ide_unit, new_slice, &new_off) && ufs_mount(ide_unit, new_off, &fs)) {
                    char bp[128];
                    snprintf(bp, sizeof(bp), "%s@2,0:%c",
                             (SPARC_MACH_BUS == SPARC_BUS_SBUS) ? "/sbus@1f,0/SUNW,fas@e,8800000/sd" :
                             (SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD) ? "/pci@1f,0/ide@d/cdrom" :
                             "/pci@1f,0/pci@1,1/ide@3/cdrom", 'a' + new_slice);
                    of_set_str(of_chosen_id, "bootpath", bp);
                }
            }
            free(redir);
        }
    }

    if (!ufs_lookup(&fs, "/platform/sun4u/ufsboot", &ino) ||
        !ufs_read_inode_data(&fs, ino, &elf, &elf_sz)) {
        return SCPE_FMT;
    }

    if (elf_sz < 64 || elf[0] != 0x7F || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') {
        free(elf);
        return SCPE_FMT;
    }

    if (sparc_mem && sparc_mem_size > 0)
        memset(sparc_mem, 0, (size_t)sparc_mem_size);
    if (OF_MAX_IHANDLES > 5)
        memset(&of_ihandles[5], 0, sizeof(of_ihandles[0]) * (OF_MAX_IHANDLES - 5));

    if (elf[4] == 2) { /* ELF64 */
        entry = be64(elf + 24);
        phoff = be64(elf + 32);
        phent = be16(elf + 54);
        phnum = be16(elf + 56);
        for (i = 0; i < phnum; i++) {
            const uint8 *ph = elf + phoff + i * phent;
            if (be32(ph) != 1) continue;
            {
                t_uint64 off = be64(ph + 8);
                t_uint64 va  = be64(ph + 16);
                t_uint64 fsz = be64(ph + 32);
                t_uint64 msz = be64(ph + 40);
                t_uint64 j;
                for (j = 0; j < fsz && off + j < elf_sz; j++)
                    sparc_phys_write(va + j, 1, elf[off + j]);
                for (; j < msz; j++)
                    sparc_phys_write(va + j, 1, 0);
            }
        }
    } else {
        free(elf);
        return SCPE_FMT;
    }
    free(elf);

    /* Reset CPU & install initial 4 MB locked TLB mappings (0..8 MB + PROM) */
    cpu_dev.reset(&cpu_dev);
    memset(of_maps, 0, sizeof(of_maps));
    of_n_phys_used = 0;
    of_phys_next = 0x00800000ULL;
    of_virt_next = 0x00800000ULL;
    of_claim_next = 0x00800000ULL;
    of_install_tte_range(0ULL, 0ULL, 0x00800000ULL, TRUE, FALSE);
    of_maps[0].va = 0ULL; of_maps[0].pa = 0ULL; of_maps[0].size = 0x00800000ULL; of_maps[0].mode = 0x36ULL; of_maps[0].valid = TRUE;
    of_maps[1].va = 0xF0000000ULL; of_maps[1].pa = U5_PHYS_PROM; of_maps[1].size = 0x00080000ULL; of_maps[1].mode = 0x0EULL; of_maps[1].valid = TRUE;
    of_install_tte_range(0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, TRUE, TRUE);
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
    of_maps[2].va = U5_OFW_EEPROM_VA;
    of_maps[2].pa = U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE;
    of_maps[2].size = 0x2000ULL;
    of_maps[2].mode = 0x0EULL; /* E|P|W (uncached I/O) */
    of_maps[2].valid = TRUE;
    of_install_tte_range(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE, 0x2000ULL, FALSE, TRUE);
#endif

    sparc_cpu.lsu_ctrl = LSU_IM | LSU_DM;
    sparc_cpu.tba = 0xF0000000ULL;
    sparc_cpu.pstate = PSTATE_PRIV | PSTATE_PEF;
    sparc_cpu.tl = 0;
    sparc_cpu.cwp = 0;
    sparc_cpu.cansave = 6;
    sparc_cpu.canrestore = 0;
    sparc_cpu.cleanwin = 7;
    sparc_cpu.otherwin = 0;
    sparc_cpu.wstate = 0;

    sparc_set_reg(&sparc_cpu, 8, 0);              /* %o0 = 0 */
    sparc_set_reg(&sparc_cpu, 9, 0);              /* %o1 = 0 */
    sparc_set_reg(&sparc_cpu, 10, 0);             /* %o2 = 0 */
    sparc_set_reg(&sparc_cpu, 11, 0);             /* %o3 = 0 */
    sparc_set_reg(&sparc_cpu, 12, 0xF0002000ULL); /* %o4 = cif_entry */
    sparc_set_reg(&sparc_cpu, 14, 0x000FE000ULL - 2047ULL); /* %sp (64-bit biased) */
    sparc_cpu.pc = entry;
    sparc_cpu.npc = entry + 4;

    prom_puts("Booting /platform/sun4u/ufsboot...\n");
    return SCPE_OK;
}

/* ==================== CIF Service Dispatcher ==================== */
static t_bool read_guest_str(t_uint64 va, char *buf, size_t max_len)
{
    size_t i;
    for (i = 0; i + 1 < max_len; i++) {
        t_uint64 ch = 0;
        if (!sparc_asi_load(&sparc_cpu, va + i, ASI_P, 1, &ch))
            return FALSE;
        buf[i] = (char)ch;
        if (ch == 0)
            return TRUE;
    }
    buf[max_len - 1] = '\0';
    return TRUE;
}

static uint8 of_mem_avail_buf[2048];
static uint8 of_vmem_avail_buf[4096];
static uint8 of_trans_buf[16384];

static uint32 of_subtract_range(OF_RANGE *ranges, uint32 nr, uint32 max_r, t_uint64 s, t_uint64 e)
{
    uint32 i = 0;
    if (e <= s) return nr;
    while (i < nr) {
        t_uint64 rs = ranges[i].start;
        t_uint64 re = ranges[i].end;
        if (re <= s || rs >= e) {
            i++;
            continue;
        }
        if (rs >= s && re <= e) {
            ranges[i] = ranges[--nr];
            continue;
        }
        if (rs < s && re > e) {
            ranges[i].end = s;
            if (nr < max_r) {
                ranges[nr].start = e;
                ranges[nr].end = re;
                nr++;
            }
            i++;
        } else if (rs < s) {
            ranges[i].end = s;
            i++;
        } else {
            ranges[i].start = e;
            i++;
        }
    }
    return nr;
}

static uint32 of_encode_ranges(OF_RANGE *ranges, uint32 nr, uint8 *buf, uint32 max_bytes)
{
    uint32 off = 0, i;
    for (i = 1; i < nr; i++) {
        OF_RANGE key = ranges[i];
        uint32 j = i;
        while (j > 0 && ranges[j - 1].start > key.start) {
            ranges[j] = ranges[j - 1];
            j--;
        }
        ranges[j] = key;
    }
    for (i = 0; i < nr && off + 16u <= max_bytes; i++) {
        t_uint64 base = ranges[i].start;
        t_uint64 sz = ranges[i].end - ranges[i].start;
        uint32 cells[4] = {
            (uint32)(base >> 32), (uint32)(base & 0xFFFFFFFFULL),
            (uint32)(sz >> 32),   (uint32)(sz & 0xFFFFFFFFULL)
        };
        int k;
        for (k = 0; k < 4; k++) {
            buf[off++] = (uint8)(cells[k] >> 24);
            buf[off++] = (uint8)(cells[k] >> 16);
            buf[off++] = (uint8)(cells[k] >> 8);
            buf[off++] = (uint8)cells[k];
        }
    }
    return off;
}

static uint32 of_build_mem_available(void)
{
    OF_RANGE r[128];
    uint32 nr = 1, i;
    r[0].start = 0ULL;
    r[0].end = sparc_mem_size;
    nr = of_subtract_range(r, nr, 128, 0ULL, of_phys_next);
    for (i = 0; i < of_n_phys_used; i++)
        nr = of_subtract_range(r, nr, 128, of_phys_used[i].start, of_phys_used[i].end);
    return of_encode_ranges(r, nr, of_mem_avail_buf, sizeof(of_mem_avail_buf));
}

static uint32 of_build_vmem_available(void)
{
    OF_RANGE r[256];
    uint32 nr = 2, i;
    r[0].start = 0x0000000000000000ULL;
    r[0].end   = 0x0000080000000000ULL;
    r[1].start = 0xFFFFF80000000000ULL;
    r[1].end   = 0xFFFFFFFFFFFFE000ULL;
    for (i = 0; i < OF_MAX_MAPS; i++) {
        t_uint64 s, e;
        if (!of_maps[i].valid || of_maps[i].size == 0) continue;
        s = of_maps[i].va;
        e = (s + of_maps[i].size < s) ? 0xFFFFFFFFFFFFE000ULL : (s + of_maps[i].size);
        nr = of_subtract_range(r, nr, 256, s, e);
    }
    return of_encode_ranges(r, nr, of_vmem_avail_buf, sizeof(of_vmem_avail_buf));
}

static uint32 of_build_translations(void)
{
    uint32 off = 0, i;
    for (i = 0; i < OF_MAX_MAPS && off + 24u <= sizeof(of_trans_buf); i++) {
        t_uint64 sb = 0ULL, tte;
        t_uint64 vals[3];
        int k;
        if (!of_maps[i].valid) continue;
        if (of_maps[i].size >= 0x400000ULL && ((of_maps[i].va | of_maps[i].pa) & 0x3FFFFFULL) == 0)
            sb = 3ULL;
        else if (of_maps[i].size >= 0x80000ULL && ((of_maps[i].va | of_maps[i].pa) & 0x7FFFFULL) == 0)
            sb = 2ULL;
        else if (of_maps[i].size >= 0x10000ULL && ((of_maps[i].va | of_maps[i].pa) & 0xFFFFULL) == 0)
            sb = 1ULL;
        tte = (1ULL << 63) | (sb << 61) |
              (of_maps[i].pa & 0x000001FFFFFFE000ULL) |
              (of_maps[i].mode & 0x3FFULL);
        vals[0] = of_maps[i].va;
        vals[1] = of_maps[i].size;
        vals[2] = tte;
        for (k = 0; k < 3; k++) {
            of_trans_buf[off++] = (uint8)(vals[k] >> 56); of_trans_buf[off++] = (uint8)(vals[k] >> 48);
            of_trans_buf[off++] = (uint8)(vals[k] >> 40); of_trans_buf[off++] = (uint8)(vals[k] >> 32);
            of_trans_buf[off++] = (uint8)(vals[k] >> 24); of_trans_buf[off++] = (uint8)(vals[k] >> 16);
            of_trans_buf[off++] = (uint8)(vals[k] >> 8);  of_trans_buf[off++] = (uint8)vals[k];
        }
    }
    return off;
}

static void handle_cif(SPARC_CPU *cpu)
{
    t_uint64 args_va = sparc_get_reg(cpu, 8); /* %o0 */
    uint32 entry_tl = cpu->tl;
    t_uint64 svc_ptr = 0, nargs = 0, nrets = 0;
    char svc[64];
    t_uint64 a[8];
    uint32 i;
    t_uint64 ret_va;

    if (!of_initialized)
        of_build_tree();

    if (!sparc_asi_load(cpu, args_va + 0, ASI_P, 8, &svc_ptr) ||
        !sparc_asi_load(cpu, args_va + 8, ASI_P, 8, &nargs) ||
        !sparc_asi_load(cpu, args_va + 16, ASI_P, 8, &nrets)) {
        if (cpu->tl != entry_tl) return;
        sparc_set_reg(cpu, 8, (t_uint64)-1LL);
        return;
    }
    if (!read_guest_str(svc_ptr, svc, sizeof(svc))) {
        if (cpu->tl != entry_tl) return;
        sparc_set_reg(cpu, 8, (t_uint64)-1LL);
        return;
    }

    memset(a, 0, sizeof(a));
    for (i = 0; i < (uint32)nargs && i < 8; i++) {
        if (!sparc_asi_load(cpu, args_va + 24 + i * 8ULL, ASI_P, 8, &a[i]))
            return;
    }
    ret_va = args_va + 24 + nargs * 8ULL;
    if (nrets > 0) {
        t_uint64 probe = 0;
        uint32 nr = (nrets > 8u) ? 8u : (uint32)nrets;
        if (!sparc_asi_load(cpu, ret_va, ASI_P, 8, &probe))
            return;
        if (nr > 1u && !sparc_asi_load(cpu, ret_va + (nr - 1u) * 8ULL, ASI_P, 8, &probe))
            return;
    }

    if (strcmp(svc, "test") == 0) {
        if (of_trace_enabled()) {
            char ts[64];
            if (read_guest_str(a[0], ts, sizeof(ts)))
                fprintf(stderr, "[OFW] test('%s') -> 0\n", ts);
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, 0);
    } else if (strcmp(svc, "finddevice") == 0) {
        char path[128];
        if (!read_guest_str(a[0], path, sizeof(path)))
            return;
        OF_NODE *n = of_find_by_path(path);
        sparc_asi_store(cpu, ret_va, ASI_P, 8, n ? n->phandle : (t_uint64)-1LL);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] finddevice('%s') -> 0x%x\n", path, n ? n->phandle : 0xFFFFFFFFu);
    } else if (strcmp(svc, "peer") == 0) {
        OF_NODE *n = (a[0] == 0) ? &of_nodes[0] : of_find_by_phandle((uint32)a[0]);
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (a[0] == 0) ? of_nodes[0].phandle : (n ? n->peer : 0));
    } else if (strcmp(svc, "child") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        sparc_asi_store(cpu, ret_va, ASI_P, 8, n ? n->child : 0);
    } else if (strcmp(svc, "parent") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        sparc_asi_store(cpu, ret_va, ASI_P, 8, n ? n->parent : 0);
    } else if (strcmp(svc, "instance-to-package") == 0) {
        OF_IHANDLE *ih = of_find_ihandle((uint32)a[0]);
        t_uint64 ph = ih ? ih->phandle : (t_uint64)-1LL;
        sparc_asi_store(cpu, ret_va, ASI_P, 8, ph);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] instance-to-package(0x%llx) -> 0x%llx\n",
                    (unsigned long long)a[0], (unsigned long long)ph);
    } else if (strcmp(svc, "package-to-path") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        t_int64 res = -1;
        if (n) {
            uint32 plen = (uint32)strlen(n->path) + 1u;
            uint32 cpy = (plen < (uint32)a[2]) ? plen : (uint32)a[2];
            uint32 j;
            for (j = 0; j < cpy; j++) {
                if (!sparc_asi_store(cpu, a[1] + j, ASI_P, 1, (uint8)n->path[j]))
                    return;
            }
            res = (t_int64)(plen - 1u);
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] package-to-path(0x%x) -> '%s' (%lld)\n",
                    (uint32)a[0], n ? n->path : "?", (long long)res);
    } else if (strcmp(svc, "instance-to-path") == 0) {
        OF_IHANDLE *ih = of_find_ihandle((uint32)a[0]);
        OF_NODE *n = ih ? of_find_by_phandle(ih->phandle) : NULL;
        t_int64 res = -1;
        if (n) {
            uint32 plen = (uint32)strlen(n->path) + 1u;
            uint32 cpy = (plen < (uint32)a[2]) ? plen : (uint32)a[2];
            uint32 j;
            for (j = 0; j < cpy; j++) {
                if (!sparc_asi_store(cpu, a[1] + j, ASI_P, 1, (uint8)n->path[j]))
                    return;
            }
            res = (t_int64)(plen - 1u);
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] instance-to-path(0x%x) -> '%s' (%lld)\n",
                    (uint32)a[0], n ? n->path : "?", (long long)res);
    } else if (strcmp(svc, "getproplen") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        char pname[32];
        t_int64 res = -1;
        if (n && read_guest_str(a[1], pname, sizeof(pname))) {
            if (n->phandle == of_mem_ph && strcmp(pname, "available") == 0) {
                res = (t_int64)of_build_mem_available();
            } else if (n->phandle == of_vmem_ph && strcmp(pname, "available") == 0) {
                res = (t_int64)of_build_vmem_available();
            } else if (n->phandle == of_vmem_ph && strcmp(pname, "translations") == 0) {
                res = (t_int64)of_build_translations();
            } else {
                for (i = 0; i < n->nprops; i++) {
                    if (strcmp(n->props[i].name, pname) == 0) {
                        res = (t_int64)n->props[i].len;
                        break;
                    }
                }
            }
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
        if (of_trace_enabled() && n &&
            (n->phandle == of_mem_ph || n->phandle == of_vmem_ph ||
             strcmp(n->path, "/") == 0 || strcmp(n->path, "/openprom") == 0 ||
             strcmp(n->path, "/chosen") == 0 || strncmp(n->path, "/pci", 4) == 0))
            fprintf(stderr, "[OFW] getproplen('%s', '%s') -> %lld\n", n->path, pname, (long long)res);
    } else if (strcmp(svc, "getprop") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        char pname[32];
        t_int64 res = -1;
        if (n && read_guest_str(a[1], pname, sizeof(pname))) {
            const uint8 *dyn_buf = NULL;
            uint32 dyn_len = 0;
            if (n->phandle == of_mem_ph && strcmp(pname, "available") == 0) {
                dyn_buf = of_mem_avail_buf;
                dyn_len = of_build_mem_available();
            } else if (n->phandle == of_vmem_ph && strcmp(pname, "available") == 0) {
                dyn_buf = of_vmem_avail_buf;
                dyn_len = of_build_vmem_available();
            } else if (n->phandle == of_vmem_ph && strcmp(pname, "translations") == 0) {
                dyn_buf = of_trans_buf;
                dyn_len = of_build_translations();
            }
            if (dyn_buf) {
                uint32 cpy = (dyn_len < (uint32)a[3]) ? dyn_len : (uint32)a[3];
                uint32 j;
                for (j = 0; j < cpy; j++) {
                    if (!sparc_asi_store(cpu, a[2] + j, ASI_P, 1, dyn_buf[j]))
                        return;
                }
                res = (t_int64)dyn_len;
            } else {
                for (i = 0; i < n->nprops; i++) {
                    if (strcmp(n->props[i].name, pname) == 0) {
                        uint32 cpy = (n->props[i].len < (uint32)a[3]) ? n->props[i].len : (uint32)a[3];
                        uint32 j;
                        for (j = 0; j < cpy; j++) {
                            if (!sparc_asi_store(cpu, a[2] + j, ASI_P, 1, n->props[i].data[j]))
                                return;
                        }
                        res = (t_int64)n->props[i].len;
                        break;
                    }
                }
            }
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
        if (of_trace_enabled() && n &&
            (n->phandle == of_mem_ph || n->phandle == of_vmem_ph ||
             strcmp(n->path, "/") == 0 || strcmp(n->path, "/openprom") == 0 ||
             strcmp(n->path, "/chosen") == 0 || strncmp(n->path, "/pci", 4) == 0))
            fprintf(stderr, "[OFW] getprop('%s', '%s', buflen=%llu) -> %lld\n",
                    n->path, pname, (unsigned long long)a[3], (long long)res);
    } else if (strcmp(svc, "nextprop") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        char prev[32];
        t_int64 res = 0;
        prev[0] = '\0';
        if (n && (a[1] == 0 || read_guest_str(a[1], prev, sizeof(prev)))) {
            const char *next_name = NULL;
            if (prev[0] == '\0' && n->nprops > 0) {
                next_name = n->props[0].name;
            } else {
                for (i = 0; i + 1 < n->nprops; i++) {
                    if (strcmp(n->props[i].name, prev) == 0) {
                        next_name = n->props[i + 1].name;
                        break;
                    }
                }
            }
            if (next_name) {
                uint32 j;
                for (j = 0; next_name[j]; j++) {
                    if (!sparc_asi_store(cpu, a[2] + j, ASI_P, 1, (uint8)next_name[j]))
                        return;
                }
                if (!sparc_asi_store(cpu, a[2] + j, ASI_P, 1, 0))
                    return;
                res = 1;
            }
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
    } else if (strcmp(svc, "open") == 0) {
        char path[128];
        t_uint64 ih_ret = 0;
        if (!read_guest_str(a[0], path, sizeof(path)))
            return;
        {
            OF_NODE *n = of_find_by_path(path);
            if (n) {
                for (i = OF_IH_DYN_START; i < OF_MAX_IHANDLES; i++) {
                    if (!of_ihandles[i].used) {
                        char *colon = strchr(path, ':');
                        int slice = (colon && colon[1] >= 'a' && colon[1] <= 'h') ? (colon[1] - 'a') : 0;
                        of_ihandles[i].used = TRUE;
                        of_ihandles[i].phandle = n->phandle;
                        of_ihandles[i].ide_unit = (n->phandle == of_cd_ph && strstr(path, "cdrom")) ? 2 :
                                                  (n->phandle == of_disk_ph) ? 0 : -1;
                        of_ihandles[i].seek_pos = 0;
                        of_ihandles[i].part_offset = 0;
                        if (of_ihandles[i].ide_unit >= 0)
                            vtoc_slice_offset(of_ihandles[i].ide_unit, slice, &of_ihandles[i].part_offset);
                        ih_ret = OF_IH_BASE + i;
                        break;
                    }
                }
            }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, ih_ret);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] open('%s') -> 0x%llx\n", path, (unsigned long long)ih_ret);
        }
    } else if (strcmp(svc, "close") == 0) {
        OF_IHANDLE *ih = of_find_ihandle((uint32)a[0]);
        if (ih && (uint32)a[0] >= OF_IH_BASE + OF_IH_DYN_START)
            ih->used = FALSE;
    } else if (strcmp(svc, "seek") == 0) {
        OF_IHANDLE *ih = of_find_ihandle((uint32)a[0]);
        if (ih) {
            ih->seek_pos = (a[1] << 32) | (a[2] & 0xFFFFFFFFULL);
            sparc_asi_store(cpu, ret_va, ASI_P, 8, 0);
        } else {
            sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)-1LL);
        }
    } else if (strcmp(svc, "read") == 0) {
        if ((uint32)a[0] == OF_IH_STDIN) {
            int32 ch = sim_poll_kbd();
            t_int64 res = -2;
            if (ch > 0) {
                sparc_asi_store(cpu, a[1], ASI_P, 1, (uint8)(ch & 0xFF));
                res = 1;
            }
            sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
        } else {
            OF_IHANDLE *ih = of_find_ihandle((uint32)a[0]);
            t_int64 res = -1;
            if (ih && ih->ide_unit >= 0) {
                uint32 len = (uint32)a[2];
                uint8 *tmp = (uint8 *)malloc(len);
                if (tmp && ufs_read_bytes(ih->ide_unit, ih->part_offset, ih->seek_pos, len, tmp)) {
                    uint32 j;
                    for (j = 0; j < len; j++) {
                        if (!sparc_asi_store(cpu, a[1] + j, ASI_P, 1, tmp[j])) {
                            free(tmp);
                            return;
                        }
                    }
                    ih->seek_pos += len;
                    res = (t_int64)len;
                }
                free(tmp);
            }
            sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
        }
    } else if (strcmp(svc, "write") == 0) {
        for (i = 0; i < (uint32)a[2]; i++) {
            t_uint64 ch = 0;
            if (!sparc_asi_load(cpu, a[1] + i, ASI_P, 1, &ch))
                return;
            sim_putchar((int32)ch);
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, a[2]);
    } else if (strcmp(svc, "claim") == 0) {
        t_uint64 va = a[0], sz = a[1], align = a[2];
        t_uint64 pa;
        if (align != 0 || va == 0) {
            t_uint64 al = (align >= 8192ULL) ? align : 8192ULL;
            va = (of_virt_next + al - 1ULL) & ~(al - 1ULL);
            of_virt_next = va + ((sz + 0x1FFFULL) & ~0x1FFFULL);
            pa = of_phys_alloc(sz, al);
        } else {
            t_uint64 al = (sz >= 0x400000ULL && (va & 0x3FFFFFULL) == 0) ? 0x400000ULL : 8192ULL;
            pa = of_phys_alloc(sz, al);
        }
        if (pa != 0)
            of_map_add(va, pa, sz, 0x36ULL);
        else
            va = (t_uint64)-1LL;
        sparc_asi_store(cpu, ret_va, ASI_P, 8, va);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] claim(va=0x%llx, sz=0x%llx, align=0x%llx) -> va=0x%llx pa=0x%llx\n",
                    (unsigned long long)a[0], (unsigned long long)sz, (unsigned long long)align,
                    (unsigned long long)va, (unsigned long long)pa);
    } else if (strcmp(svc, "set-callback") == 0) {
        static t_uint64 of_callback = 0;
        t_uint64 old_cb = of_callback;
        of_callback = a[0];
        sparc_asi_store(cpu, ret_va, ASI_P, 8, old_cb);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] set-callback(0x%llx) -> old=0x%llx\n",
                    (unsigned long long)a[0], (unsigned long long)old_cb);
    } else if (strcmp(svc, "milliseconds") == 0) {
        sparc_asi_store(cpu, ret_va, ASI_P, 8, cpu->tick / ((t_uint64)SPARC_MACH_CLOCK_HZ / 1000ULL));
    } else if (strcmp(svc, "SUNW,itlb-load") == 0) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] SUNW,itlb-load(idx=0x%llx, tte=0x%llx, va=0x%llx)\n",
                    (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2]);
        cpu->immu.tag_access = a[2] & ~0x1FFFULL;
        sparc_asi_store(cpu, a[0] << 3, ASI_ITLB_DATA_ACCESS, 8, a[1]);
    } else if (strcmp(svc, "SUNW,dtlb-load") == 0) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] SUNW,dtlb-load(idx=0x%llx, tte=0x%llx, va=0x%llx)\n",
                    (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2]);
        cpu->dmmu.tag_access = a[2] & ~0x1FFFULL;
        sparc_asi_store(cpu, a[0] << 3, ASI_DTLB_DATA_ACCESS, 8, a[1]);
    } else if (strcmp(svc, "setprop") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        char pname[32];
        t_int64 res = -1;
        if (n && read_guest_str(a[1], pname, sizeof(pname))) {
            uint32 plen = (uint32)a[3];
            uint8 tmp[256];
            uint32 j;
            if (plen > sizeof(tmp)) plen = sizeof(tmp);
            for (j = 0; j < plen; j++) {
                t_uint64 b = 0;
                sparc_asi_load(cpu, a[2] + j, ASI_P, 1, &b);
                tmp[j] = (uint8)b;
            }
            of_set_prop((uint32)(n - of_nodes), pname, tmp, plen);
            res = (t_int64)plen;
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
    } else if (strcmp(svc, "canon") == 0) {
        char dev[128];
        t_int64 res = -1;
        if (read_guest_str(a[0], dev, sizeof(dev))) {
            uint32 plen = (uint32)strlen(dev) + 1u;
            uint32 cpy = (plen < (uint32)a[2]) ? plen : (uint32)a[2];
            uint32 j;
            for (j = 0; j < cpy; j++) {
                if (!sparc_asi_store(cpu, a[1] + j, ASI_P, 1, (uint8)dev[j]))
                    return;
            }
            res = (t_int64)(plen - 1u);
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] canon('%s') -> %lld\n", dev, (long long)res);
    } else if (strcmp(svc, "release") == 0) {
        /* no-op */
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] release(va=0x%llx, sz=0x%llx)\n",
                    (unsigned long long)a[0], (unsigned long long)a[1]);
    } else if (strcmp(svc, "interpret") == 0) {
        if (of_trace_enabled()) {
            char cmd[64];
            if (read_guest_str(a[0], cmd, sizeof(cmd)))
                fprintf(stderr, "[OFW] interpret('%s')\n", cmd);
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, 0);
    } else if (strcmp(svc, "SUNW,set-trap-table") == 0) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] SUNW,set-trap-table(0x%llx)\n", (unsigned long long)a[0]);
        cpu->tba = a[0] & ~0x7FFFULL;
    } else if (strcmp(svc, "call-method") == 0) {
        char mname[64];
        if (!read_guest_str(a[0], mname, sizeof(mname)))
            return;
        {
            if (of_trace_enabled() && strcmp(mname, "translate") != 0) {
                fprintf(stderr, "[OFW] call-method('%s', ih=0x%llx, nargs=%llu, nrets=%llu, a2..6=0x%llx,0x%llx,0x%llx,0x%llx,0x%llx)\n",
                        mname, (unsigned long long)a[1], (unsigned long long)nargs, (unsigned long long)nrets,
                        (unsigned long long)a[2], (unsigned long long)a[3],
                        (unsigned long long)a[4], (unsigned long long)a[5], (unsigned long long)a[6]);
                fflush(stderr);
            }
            sparc_asi_store(cpu, ret_va, ASI_P, 8, 0); /* catch = 0 */
            if (strcmp(mname, "block-size") == 0) {
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, 512);
            } else if (strcmp(mname, "translate") == 0) {
                t_uint64 pa = 0, mode = 0x36ULL, sz_bits = 0ULL;
                t_bool ok = of_map_lookup(a[2], &pa, &mode, &sz_bits);
                if (!ok) {
                    t_bool le = FALSE, nf = FALSE;
                    ok = sparc_dmmu_translate(cpu, a[2], ASI_P, FALSE, &le, &nf, &pa);
                }
                {
                    t_uint64 tte_mode = (1ULL << 63) | (sz_bits << 61) |
                                        (pa & 0x000001FFFFFFE000ULL) | (mode & 0x3FFULL);
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, ok ? (t_uint64)-1LL : 0);
                    sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, tte_mode);
                    sparc_asi_store(cpu, ret_va + 24, ASI_P, 8, pa >> 32);
                    sparc_asi_store(cpu, ret_va + 32, ASI_P, 8, pa & 0xFFFFFFFFULL);
                }
            } else if (strcmp(mname, "map") == 0) {
                /* IEEE 1275 reversed stack: mode(a[2]), size(a[3]), virt(a[4]), phys_hi(a[5]), phys_lo(a[6]) */
                t_uint64 mode = a[2];
                t_uint64 sz = a[3];
                t_uint64 va = a[4] & ~0x1FFFULL;
                t_uint64 pa = ((t_uint64)a[5] << 32) | (a[6] & 0xFFFFFFFFULL);
                of_map_add(va, pa, sz, mode);
            } else if (strcmp(mname, "unmap") == 0) {
                /* IEEE 1275 reversed stack: size(a[2]), virt(a[3]) */
                of_map_remove(a[3], a[2]);
            } else if (strcmp(mname, "claim") == 0) {
                if ((uint32)a[1] == OF_IH_MEMORY) {
                    t_uint64 align = a[2], pa = 0;
                    if (align != 0) {
                        t_uint64 sz = (nargs >= 5) ? ((a[3] << 32) | (a[4] & 0xFFFFFFFFULL)) : a[3];
                        pa = of_phys_alloc(sz, align);
                    } else {
                        t_uint64 sz = (nargs >= 7) ? ((a[3] << 32) | (a[4] & 0xFFFFFFFFULL)) : a[3];
                        pa = (nargs >= 7) ? ((a[5] << 32) | (a[6] & 0xFFFFFFFFULL)) :
                             (nargs >= 6) ? ((a[4] << 32) | (a[5] & 0xFFFFFFFFULL)) : a[4];
                        of_phys_record_used(pa, sz);
                    }
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, pa >> 32);
                    sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, pa & 0xFFFFFFFFULL);
                } else {
                    t_uint64 align = a[2], sz = a[3];
                    t_uint64 va = (nargs >= 5) ? a[4] : 0;
                    if (align != 0) {
                        va = (of_virt_next + align - 1ULL) & ~(align - 1ULL);
                        of_virt_next = va + ((sz + 0x1FFFULL) & ~0x1FFFULL);
                    }
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, va);
                }
            } else if (strcmp(mname, "SUNW,itlb-load") == 0) {
                cpu->immu.tag_access = a[2] & ~0x1FFFULL;
                sparc_asi_store(cpu, (a[4] & 0x3FULL) << 3, ASI_ITLB_DATA_ACCESS, 8, a[3]);
            } else if (strcmp(mname, "SUNW,dtlb-load") == 0) {
                cpu->dmmu.tag_access = a[2] & ~0x1FFFULL;
                sparc_asi_store(cpu, (a[4] & 0x3FULL) << 3, ASI_DTLB_DATA_ACCESS, 8, a[3]);
            } else if (strcmp(mname, "SUNW,retain") == 0) {
                t_uint64 align = a[2], sz = a[3];
                t_uint64 pa = of_phys_alloc(sz, align);
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, pa >> 32);
                sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, pa & 0xFFFFFFFFULL);
            } else if (strcmp(mname, "release") == 0) {
                /* no-op */
            } else if (of_unknown_log_cnt < 16) {
                of_unknown_log_cnt++;
                fprintf(stderr, "[OFW] unhandled call-method '%s' (nargs=%llu)\n",
                        mname, (unsigned long long)nargs);
            }
            if (of_trace_enabled() && strcmp(mname, "translate") != 0) {
                t_uint64 r0 = 0, r1 = 0, r2 = 0;
                sparc_asi_load(cpu, ret_va, ASI_P, 8, &r0);
                if (nrets >= 2) sparc_asi_load(cpu, ret_va + 8, ASI_P, 8, &r1);
                if (nrets >= 3) sparc_asi_load(cpu, ret_va + 16, ASI_P, 8, &r2);
                fprintf(stderr, "[OFW]   -> r=[0x%llx,0x%llx,0x%llx]\n",
                        (unsigned long long)r0, (unsigned long long)r1, (unsigned long long)r2);
                fflush(stderr);
            }
        }
    } else if (strcmp(svc, "boot") == 0 || strcmp(svc, "reset-all") == 0) {
        char bspec[128];
        int target_unit;
        bspec[0] = '\0';
        if (nargs >= 1 && a[0] != 0)
            read_guest_str(a[0], bspec, sizeof(bspec));
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] %s('%s')\n", svc, bspec);
        if (strstr(bspec, "cdrom") != NULL || strstr(bspec, "ide2") != NULL)
            target_unit = 2;
        else if (ultra5_ide_is_attached(0))
            target_unit = 0;
        else
            target_unit = 2;
        if (ultra5_prom_boot_device(target_unit) == SCPE_OK) {
            const char *sp = strchr(bspec, ' ');
            of_set_str(of_chosen_id, "bootargs", (sp && sp[1]) ? (sp + 1) : "");
            if (sabre_dev.reset) sabre_dev.reset(&sabre_dev);
            if (ide_dev.reset) ide_dev.reset(&ide_dev);
            if (se_dev.reset) se_dev.reset(&se_dev);
            if (rtc_dev.reset) rtc_dev.reset(&rtc_dev);
            if (hme_dev.reset) hme_dev.reset(&hme_dev);
            if (m64_dev.reset) m64_dev.reset(&m64_dev);
            return;
        }
        sparc_halt_req = TRUE;
    } else if (strcmp(svc, "SUNW,power-off") == 0 || strcmp(svc, "exit") == 0 || strcmp(svc, "enter") == 0) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] %s()\n", svc);
        sparc_halt_req = TRUE;
    } else {
        if (of_unknown_log_cnt < 16) {
            of_unknown_log_cnt++;
            fprintf(stderr, "[OFW] unhandled CIF '%s' (args=0x%llx svc=0x%llx nargs=%llu nrets=%llu o7=0x%llx tba=0x%llx tl=%u pstate=0x%x pctx=0x%llx)\n",
                    svc, (unsigned long long)args_va, (unsigned long long)svc_ptr,
                    (unsigned long long)nargs, (unsigned long long)nrets,
                    (unsigned long long)sparc_get_reg(cpu, 15),
                    (unsigned long long)cpu->tba, cpu->tl, cpu->pstate,
                    (unsigned long long)cpu->dmmu.primary_ctx);
        }
        if (nrets > 0)
            sparc_asi_store(cpu, ret_va, ASI_P, 8, 0);
    }

    if (cpu->tl != entry_tl)
        return;
    sparc_set_reg(cpu, 8, 0); /* %o0 = 0 (success) */
}

void sparc_prom_hypercall(SPARC_CPU *cpu, uint32 imm)
{
    switch (imm) {
    case 0: /* PROM init */
        if (!of_initialized)
            of_build_tree();
        prom_puts("\n" SPARC_MACH_BANNER " Clean-Room Open Firmware\n");
        prom_puts("ok ");
        break;
    case 1: /* CIF entry */
        handle_cif(cpu);
        break;
    case 2: /* Halt / exit */
        sparc_halt_req = TRUE;
        break;
    case 3: /* IMMU miss */
        of_handle_tlb_miss(cpu, TRUE);
        break;
    case 4: /* DMMU miss */
        of_handle_tlb_miss(cpu, FALSE);
        break;
    default:
        break;
    }
}
