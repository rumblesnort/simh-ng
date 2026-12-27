/* ultra5_prom.c: Clean-room IEEE 1275 Open Firmware PROM & UFS/ELF Bootloader

   Copyright (c) 2026, Richard Fogle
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

#if defined(HAVE_ZLIB_NG)
#include <zlib-ng.h>
typedef size_t of_zlen_t;
#define OF_Z_UNCOMPRESS(dst, dlen, src, slen) zng_uncompress((dst), (dlen), (src), (slen))
#define OF_HAS_ZLIB 1
#elif defined(HAVE_ZLIB)
#include <zlib.h>
typedef uLongf of_zlen_t;
#define OF_Z_UNCOMPRESS(dst, dlen, src, slen) uncompress((dst), (dlen), (src), (slen))
#define OF_HAS_ZLIB 1
#else
#define OF_HAS_ZLIB 0
#endif

#define OF_MAX_NODES    48
#define OF_MAX_PROPS    24
#define OF_MAX_IHANDLES 32

#define OF_IH_BASE      0xE0000000u
#define OF_IH_STDIN     0xE0000001u
#define OF_IH_STDOUT    0xE0000002u
#define OF_IH_MEMORY    0xE0000003u
#define OF_IH_MMU       0xE0000004u
#define OF_IH_BOOTFS    0xE0000005u
#define OF_IH_DYN_START 6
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
    t_bool   is_ramdisk;
    uint32   phandle;
    int      ide_unit;
    t_uint64 part_offset;
    t_uint64 seek_pos;
} OF_IHANDLE;

static OF_NODE of_nodes[OF_MAX_NODES];
static uint32  of_nnodes = 0;
static t_bool  of_initialized = FALSE;
static t_uint64 of_claim_next = 0x02000000ULL;
static t_uint64 of_phys_next  = 0x02000000ULL;
static t_uint64 of_phys_limit = 0ULL;
static t_bool   of_align_phys_4m = FALSE; /* TRUE only for FreeBSD /boot/loader */
static t_uint64 of_virt_next  = 0x02000000ULL;
static uint32  of_chosen_id = 0;
static uint32  of_stdout_ph = 0;
static uint32  of_mem_ph = 0;
static uint32  of_vmem_ph = 0;
static uint32  of_cd_ph = 0;
static uint32  of_disk_ph = 0;
static uint32  of_rd_ph = 0;
static t_uint64 of_rd_pa = 0;
static t_uint64 of_rd_size = 0;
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

#define OF_MAX_MAPS    1024u
#define OFW_TREE_MAGIC 0x4F465754u /* "OFWT" */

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
 *   +0x100: of_ihandles[32]    (32 B each: used, phandle, ide_unit, flags,
 *                               seek_pos, part_offset)
 *   +0x800: of_maps[1024]      (32 B each: va, pa, size [0=free], mode)
 */
#define OF_SRAM_MEM_SIZE    (U5_PROM_SCRATCH_OFF + 0x000u)
#define OF_SRAM_MYSELF      (U5_PROM_SCRATCH_OFF + 0x008u)
#define OF_SRAM_KMEM64_BASE (U5_PROM_SCRATCH_OFF + 0x010u)
#define OF_SRAM_KMEM64_END  (U5_PROM_SCRATCH_OFF + 0x018u)
#define OF_SRAM_KMEM64_MASK (U5_PROM_SCRATCH_OFF + 0x020u)
#define OF_SRAM_KMEM64_TMPL (U5_PROM_SCRATCH_OFF + 0x028u)
#define OF_SRAM_MAP_COUNT   (U5_PROM_SCRATCH_OFF + 0x030u)
#define OF_SRAM_CLOCK_KHZ   (U5_PROM_SCRATCH_OFF + 0x034u)
#define OF_SRAM_CALLBACK    (U5_PROM_SCRATCH_OFF + 0x038u)
#define OF_SRAM_IDE_SECTS   (U5_PROM_SCRATCH_OFF + 0x040u)
#define OF_SRAM_TREE_OFF    (U5_PROM_SCRATCH_OFF + 0x060u)
#define OF_SRAM_BOARD_ID    (U5_PROM_SCRATCH_OFF + 0x064u)
#define OF_SRAM_CLOCK_HZ    (U5_PROM_SCRATCH_OFF + 0x068u)
#define OF_SRAM_IHANDLES    (U5_PROM_SCRATCH_OFF + 0x100u)
#define OF_SRAM_IH_STRIDE   32u
#define OF_SRAM_MAPS        (U5_PROM_SCRATCH_OFF + 0x800u)
#define OF_SRAM_MAP_STRIDE  32u

static void of_sram_refresh_board_header(void)
{
    uint32 u;
    ultra5_prom_patch_u64(OF_SRAM_MEM_SIZE,  sparc_mem_size);
    ultra5_prom_patch_u32(OF_SRAM_CLOCK_KHZ, (uint32)(SPARC_MACH_CLOCK_HZ / 1000u));
    ultra5_prom_patch_u32(OF_SRAM_TREE_OFF,  U5_PROM_TREE_OFF);
    ultra5_prom_patch_u32(OF_SRAM_BOARD_ID,  (uint32)SPARC_MACH_BUS);
    ultra5_prom_patch_u64(OF_SRAM_CLOCK_HZ,  (t_uint64)SPARC_MACH_CLOCK_HZ);
    for (u = 0; u < 4u; u++)
        ultra5_prom_patch_u64(OF_SRAM_IDE_SECTS + u * 8u,
                              (t_uint64)ultra5_ide_sector_count((int)u));
}

static t_bool of_sram_ih_read(uint32 idx, OF_IHANDLE *out)
{
    uint32 off, used;
    if (idx >= OF_MAX_IHANDLES)
        return FALSE;
    off = OF_SRAM_IHANDLES + idx * OF_SRAM_IH_STRIDE;
    used = ultra5_prom_read_u32(off + 0u);
    if (!used)
        return FALSE;
    if (out) {
        out->used        = TRUE;
        out->phandle     = ultra5_prom_read_u32(off + 4u);
        out->ide_unit    = (int)(int32)ultra5_prom_read_u32(off + 8u);
        out->is_ramdisk  = (ultra5_prom_read_u32(off + 12u) & 1u) ? TRUE : FALSE;
        out->seek_pos    = ultra5_prom_read_u64(off + 16u);
        out->part_offset = ultra5_prom_read_u64(off + 24u);
    }
    return TRUE;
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

static void of_sram_ih_set_seek(uint32 idx, t_uint64 seek_pos)
{
    if (idx < OF_MAX_IHANDLES)
        ultra5_prom_patch_u64(OF_SRAM_IHANDLES + idx * OF_SRAM_IH_STRIDE + 16u, seek_pos);
}

static void of_sram_ih_clear_dyn(void)
{
    if (OF_MAX_IHANDLES > OF_IH_DYN_START)
        ultra5_prom_write_bytes(OF_SRAM_IHANDLES + OF_IH_DYN_START * OF_SRAM_IH_STRIDE,
                                NULL, (OF_MAX_IHANDLES - OF_IH_DYN_START) * OF_SRAM_IH_STRIDE);
}

static uint32 of_sram_map_count(void)
{
    uint32 cnt = ultra5_prom_read_u32(OF_SRAM_MAP_COUNT);
    return (cnt <= OF_MAX_MAPS) ? cnt : OF_MAX_MAPS;
}

static t_bool of_sram_map_read(uint32 idx, t_uint64 *va, t_uint64 *pa, t_uint64 *size, t_uint64 *mode)
{
    uint32 off;
    t_uint64 sz;
    if (idx >= OF_MAX_MAPS)
        return FALSE;
    off = OF_SRAM_MAPS + idx * OF_SRAM_MAP_STRIDE;
    sz = ultra5_prom_read_u64(off + 16u);
    if (sz == 0ULL)
        return FALSE;
    if (va)   *va   = ultra5_prom_read_u64(off + 0u);
    if (pa)   *pa   = ultra5_prom_read_u64(off + 8u);
    if (size) *size = sz;
    if (mode) *mode = ultra5_prom_read_u64(off + 24u);
    return TRUE;
}

static void of_sram_map_write(uint32 idx, t_uint64 va, t_uint64 pa, t_uint64 size, t_uint64 mode)
{
    uint32 off;
    if (idx >= OF_MAX_MAPS)
        return;
    off = OF_SRAM_MAPS + idx * OF_SRAM_MAP_STRIDE;
    ultra5_prom_patch_u64(off + 0u,  va);
    ultra5_prom_patch_u64(off + 8u,  pa);
    ultra5_prom_patch_u64(off + 16u, size);
    ultra5_prom_patch_u64(off + 24u, mode);
    if (size != 0ULL && idx + 1u > of_sram_map_count())
        ultra5_prom_patch_u32(OF_SRAM_MAP_COUNT, idx + 1u);
}

static void of_sram_clear_maps(void)
{
    ultra5_prom_write_bytes(OF_SRAM_MAPS, NULL, OF_MAX_MAPS * OF_SRAM_MAP_STRIDE);
    ultra5_prom_patch_u32(OF_SRAM_MAP_COUNT, 0u);
}

static void of_sram_reset_runtime(void)
{
    of_sram_clear_maps();
    ultra5_prom_patch_u64(OF_SRAM_KMEM64_BASE, 0ULL);
    ultra5_prom_patch_u64(OF_SRAM_KMEM64_END,  0ULL);
    ultra5_prom_patch_u64(OF_SRAM_KMEM64_MASK, 0ULL);
    ultra5_prom_patch_u64(OF_SRAM_KMEM64_TMPL, 0ULL);
    ultra5_prom_patch_u64(OF_SRAM_CALLBACK,    0ULL);
    of_sram_refresh_board_header();
}

static void of_serialize_tree_to_prom(void);

typedef struct {
    t_uint64 start;
    t_uint64 end;
} OF_RANGE;

#define OF_MAX_PHYS_USED 128
static OF_RANGE of_phys_used[OF_MAX_PHYS_USED];
static uint32   of_n_phys_used = 0;

#define OF_MAX_VIRT_USED 512
static OF_RANGE of_virt_used[OF_MAX_VIRT_USED];
static uint32   of_n_virt_used = 0;

static void of_virt_record_used(t_uint64 start, t_uint64 sz)
{
    t_uint64 rsz = (sz + 0x1FFFULL) & ~0x1FFFULL;
    t_uint64 end;
    uint32 i;
    if (rsz == 0) rsz = 8192ULL;
    start &= ~0x1FFFULL;
    end = (start + rsz < start) ? 0xFFFFFFFFFFFFE000ULL : (start + rsz);
    if (end <= start) return;
    /* Coalesce with any overlapping or adjacent range */
    for (i = 0; i < of_n_virt_used; i++) {
        if (of_virt_used[i].end >= start && of_virt_used[i].start <= end) {
            if (start < of_virt_used[i].start) of_virt_used[i].start = start;
            if (end > of_virt_used[i].end) of_virt_used[i].end = end;
            return;
        }
    }
    if (of_n_virt_used < OF_MAX_VIRT_USED) {
        of_virt_used[of_n_virt_used].start = start;
        of_virt_used[of_n_virt_used].end = end;
        of_n_virt_used++;
    }
}

static uint32 of_subtract_range(OF_RANGE *ranges, uint32 nr, uint32 max_r, t_uint64 s, t_uint64 e);

static void of_virt_release(t_uint64 start, t_uint64 sz)
{
    t_uint64 rsz = (sz + 0x1FFFULL) & ~0x1FFFULL;
    t_uint64 end;
    if (rsz == 0) return;
    start &= ~0x1FFFULL;
    end = (start + rsz < start) ? 0xFFFFFFFFFFFFE000ULL : (start + rsz);
    of_n_virt_used = of_subtract_range(of_virt_used, of_n_virt_used, OF_MAX_VIRT_USED, start, end);
}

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
    t_uint64 lim = (of_phys_limit > 0 && of_phys_limit <= sparc_mem_size) ? of_phys_limit : sparc_mem_size;
    t_uint64 pa;
    if (rsz == 0) rsz = 8192ULL;
    pa = (of_phys_next + al - 1ULL) & ~(al - 1ULL);
    if (pa + rsz > lim) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] of_phys_alloc FAILED sz=0x%llx align=0x%llx next=0x%llx lim=0x%llx\n",
                    (unsigned long long)sz, (unsigned long long)align,
                    (unsigned long long)of_phys_next, (unsigned long long)lim);
        return 0;
    }
    of_phys_next = pa + rsz;
    return pa;
}

static void of_install_tte_range(t_uint64 va, t_uint64 pa, t_uint64 size, t_bool exec_ok, t_bool locked)
{
    t_uint64 off = 0;
    uint32 nttes = 0;
    if (!locked) {
        while (off < size) {
            t_uint64 rem = size - off;
            t_uint64 cva = va + off;
            t_uint64 cpa = pa + off;
            t_uint64 psz = 8192ULL;
            if (rem >= 0x400000ULL && ((cva | cpa) & 0x3FFFFFULL) == 0)
                psz = 0x400000ULL;
            else if (rem >= 0x80000ULL && ((cva | cpa) & 0x7FFFFULL) == 0)
                psz = 0x80000ULL;
            else if (rem >= 0x10000ULL && ((cva | cpa) & 0xFFFFULL) == 0)
                psz = 0x10000ULL;
            off += psz;
            if (++nttes > 8u)
                return; /* Large unaligned mapping: let PROM TLB miss handler demand-fill without evicting active stack/code TTEs */
        }
        off = 0;
    }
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
    uint32 i, cnt = of_sram_map_count();
    va &= ~0x1FFFULL;
    pa &= ~0x1FFFULL;
    size = (size + 0x1FFFULL) & ~0x1FFFULL;
    if (size == 0) return;
    if (mode == (t_uint64)-1LL || mode == 0ULL)
        mode = (pa >= sparc_mem_size) ? 0x0EULL : 0x36ULL; /* E|P|W for I/O, CP|CV|P|W for RAM [US2I] */
    for (i = 0; i < cnt; i++) {
        t_uint64 mva, msz;
        if (of_sram_map_read(i, &mva, NULL, &msz, NULL) && mva == va && msz == size) {
            of_sram_map_write(i, va, pa, size, mode);
            of_install_tte_range(va, pa, size, TRUE, FALSE);
            return;
        }
    }
    for (i = 0; i < OF_MAX_MAPS; i++) {
        if (!of_sram_map_read(i, NULL, NULL, NULL, NULL)) {
            of_sram_map_write(i, va, pa, size, mode);
            of_install_tte_range(va, pa, size, TRUE, FALSE);
            return;
        }
    }
    if (of_trace_enabled())
        fprintf(stderr, "[OFW] of_map_add FULL (%u entries) va=0x%llx pa=0x%llx sz=0x%llx\n",
                OF_MAX_MAPS, (unsigned long long)va, (unsigned long long)pa, (unsigned long long)size);
}

static void of_map_remove(t_uint64 va, t_uint64 size)
{
    uint32 i, cnt = of_sram_map_count();
    t_uint64 off, end;
    va &= ~0x1FFFULL;
    size = (size + 0x1FFFULL) & ~0x1FFFULL;
    if (size == 0) return;
    end = (va + size < va) ? 0xFFFFFFFFFFFFE000ULL : (va + size);
    for (i = 0; i < cnt; i++) {
        t_uint64 mva, mpa, msz, mmode, mend;
        if (!of_sram_map_read(i, &mva, &mpa, &msz, &mmode)) continue;
        mend = (mva + msz < mva) ? 0xFFFFFFFFFFFFE000ULL : (mva + msz);
        if (mend <= va || mva >= end) continue;
        if (mva >= va && mend <= end) {
            of_sram_map_write(i, mva, mpa, 0ULL, mmode);
        } else if (mva < va && mend > end) {
            t_uint64 right_va = end;
            t_uint64 right_pa = mpa + (end - mva);
            t_uint64 right_sz = mend - end;
            uint32 j;
            of_sram_map_write(i, mva, mpa, va - mva, mmode);
            for (j = 0; j < OF_MAX_MAPS; j++) {
                if (!of_sram_map_read(j, NULL, NULL, NULL, NULL)) {
                    of_sram_map_write(j, right_va, right_pa, right_sz, mmode);
                    break;
                }
            }
        } else if (mva < va) {
            of_sram_map_write(i, mva, mpa, va - mva, mmode);
        } else {
            t_uint64 diff = end - mva;
            of_sram_map_write(i, end, mpa + diff, mend - end, mmode);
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
    uint32 i, cnt = of_sram_map_count();
    for (i = 0; i < cnt; i++) {
        t_uint64 mva, mpa, msz, mmode;
        if (of_sram_map_read(i, &mva, &mpa, &msz, &mmode) && va >= mva && va < mva + msz) {
            t_uint64 base_pa = mpa + (va - mva);
            t_uint64 sb = 0ULL;
            if (msz >= 0x400000ULL && ((mva | mpa) & 0x3FFFFFULL) == 0)
                sb = 3ULL;
            else if (msz >= 0x80000ULL && ((mva | mpa) & 0x7FFFFULL) == 0)
                sb = 2ULL;
            else if (msz >= 0x10000ULL && ((mva | mpa) & 0xFFFFULL) == 0)
                sb = 1ULL;
            if (pa) *pa = base_pa;
            if (mode) *mode = mmode;
            if (sz_bits) *sz_bits = sb;
            return TRUE;
        }
    }
    return FALSE;
}

static uint16 le16(const uint8 *p)
{
    return (uint16)(((uint16)p[1] << 8) | p[0]);
}

static uint32 le32(const uint8 *p)
{
    return ((uint32)p[3] << 24) | ((uint32)p[2] << 16) | ((uint32)p[1] << 8) | p[0];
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

static t_uint64 of_dirty_mask = 0;

static void of_build_tree(void)
{
    uint32 root, cpu_n, mem_n, vmem_n, chosen_n, aliases_n, opts_n, oprom_n;
    uint32 su_kbd_parent = 0xFFFFFFFFu;

    of_nnodes = 0;
    of_rd_ph = 0;
    of_rd_pa = 0;
    of_rd_size = 0;
    of_dirty_mask = 0;
    ultra5_prom_patch_u32(0x2024u, 0u);
    ultra5_prom_patch_u64(0x2028u, 0ULL);
    ultra5_prom_zero_scratch();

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
        net_n = of_add_node(sbus_n, "le", "/sbus@1f,0/le@e,c00000");
        of_set_str(net_n, "name", "le");
        of_set_u32(net_n, "interrupts", 0x21u);
        of_set_u32(net_n, "address-bits", 48u);
        of_set_prop(net_n, "local-mac-address", mac, 6);
        {
            static const uint32 le_reg[3] = { 0x0Eu, 0x00C00000u, 0x00000004u };
            of_set_u32_arr(net_n, "reg", le_reg, 3);
        }
        of_set_str(aliases_n, "net", "/sbus@1f,0/le@e,c00000");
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
             * Keep Simba B memory window at 0xE0000000..0xFFFFFFFF (512 MB),
             * disjoint from Sabre DVMA IOMMU (0xC0000000..0xDFFFFFFF). Covers
             * Mach64 (0xE0000000), EBus2 (0xF0000000/0xF1000000), HME (0xF2000000).
             */
            static const uint32 simba_ranges[16] = {
                0x01000000u, 0u, 0u,          0x01000000u, 0u, 0u,          0u, 0x01000000u,
                0x02000000u, 0u, 0xE0000000u, 0x02000000u, 0u, 0xE0000000u, 0u, 0x20000000u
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

static t_bool of_find_ihandle(uint32 ih, uint32 *idx_out, OF_IHANDLE *out)
{
    uint32 idx;
    if (ih < OF_IH_BASE)
        return FALSE;
    idx = ih - OF_IH_BASE;
    if (!of_sram_ih_read(idx, out))
        return FALSE;
    if (idx_out)
        *idx_out = idx;
    return TRUE;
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
    /* Compute total property entry array bytes (16 B per prop + 16 B sentinel per static node) */
    prop_cur = props_base;
    for (i = 0; i < of_nnodes; i++) {
        const OF_NODE *n = &of_nodes[i];
        t_bool is_dyn = (n->phandle == of_mem_ph || n->phandle == of_vmem_ph ||
                         i == of_chosen_id || strcmp(n->path, "/options") == 0);
        if (!is_dyn && n->nprops > 0u)
            prop_cur += (n->nprops + 1u) * 16u;
    }
    pool_cur = (prop_cur + 3u) & ~3u;
    if (pool_cur >= U5_PROM_TREE_SIZE)
        return;

    /* Emit node table and per-node property tables */
    prop_cur = props_base;
    for (i = 0; i < of_nnodes; i++) {
        const OF_NODE *n = &of_nodes[i];
        uint32 noff = U5_PROM_TREE_OFF + nodes_off + i * 32u;
        t_bool is_dyn = (n->phandle == of_mem_ph || n->phandle == of_vmem_ph ||
                         i == of_chosen_id || strcmp(n->path, "/options") == 0);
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
        if (!is_dyn && n->nprops > 0u) {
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
                ultra5_prom_patch_u32(poff + 12u, 0u);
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
        t_uint64 abs_off = part_off + off + cur;
        t_uint64 lba = abs_off / 512ULL;
        uint32 soff = (uint32)(abs_off % 512ULL);
        uint32 rem = len - (uint32)cur;
        if (soff == 0u && rem >= 512u) {
            uint32 nsec = rem / 512u;
            if (nsec > 256u)
                nsec = 256u;
            if (!ultra5_ide_read_sectors(ide_unit, lba, nsec, out + cur))
                return FALSE;
            cur += (t_uint64)nsec * 512ULL;
        } else {
            uint32 chunk = 512u - soff;
            if (chunk > rem)
                chunk = rem;
            if (!ultra5_ide_read_sectors(ide_unit, lba, 1, sec))
                return FALSE;
            memcpy(out + cur, sec + soff, chunk);
            cur += chunk;
        }
    }
    return TRUE;
}

typedef struct {
    int          ide_unit;
    t_uint64     part_off;
    const uint8 *mem_buf;
    t_uint64     mem_size;
} BOOT_DEV;

static t_bool boot_dev_read(const BOOT_DEV *dev, t_uint64 off, uint32 len, uint8 *out)
{
    if (len == 0u)
        return TRUE;
    if (dev->mem_buf != NULL) {
        if (off > dev->mem_size || (t_uint64)len > dev->mem_size - off)
            return FALSE;
        memcpy(out, dev->mem_buf + off, len);
        return TRUE;
    }
    return ufs_read_bytes(dev->ide_unit, dev->part_off, off, len, out);
}

typedef struct {
    BOOT_DEV dev;
    uint32   bsize;
    uint32   fsize;
    uint32   iblkno;
    uint32   cgoffset;
    uint32   cgmask;
    uint32   ipg;
    uint32   fpg;
    t_bool   is_ufs2;
} UFS_FS;

static t_bool ufs_mount_dev(const BOOT_DEV *dev, UFS_FS *fs)
{
    static const t_uint64 sb_offs[3] = { 8192ULL, 65536ULL, 262144ULL };
    uint8 sb[1536];
    int k;
    for (k = 0; k < 3; k++) {
        uint32 magic;
        if (!boot_dev_read(dev, sb_offs[k], sizeof(sb), sb))
            continue;
        magic = be32(sb + 1372);
        /*
         * Accept UFS1 (0x00011954), UFS2 (0x19540119, FreeBSD/OpenBSD), and
         * NetBSD 11.1 FFSv2ea (0x19012038, FS_UFS2EA_MAGIC, same superblock
         * and 256-byte dinode layout as UFS2).
         */
        if (magic != 0x00011954u && magic != 0x19540119u && magic != 0x19012038u)
            continue;
        fs->dev      = *dev;
        fs->iblkno   = be32(sb + 16);
        fs->cgoffset = be32(sb + 24);
        fs->cgmask   = be32(sb + 28);
        fs->bsize    = be32(sb + 48);
        fs->fsize    = be32(sb + 52);
        fs->ipg      = be32(sb + 184);
        fs->fpg      = be32(sb + 188);
        fs->is_ufs2  = (magic == 0x19540119u || magic == 0x19012038u);
        if (fs->bsize >= 4096 && fs->fsize >= 512 && fs->ipg > 0)
            return TRUE;
    }
    return FALSE;
}

static t_bool ufs_mount(int ide_unit, t_uint64 part_off, UFS_FS *fs)
{
    BOOT_DEV dev;
    memset(&dev, 0, sizeof(dev));
    dev.ide_unit = ide_unit;
    dev.part_off = part_off;
    return ufs_mount_dev(&dev, fs);
}

static void ufs_read_indirect(const UFS_FS *fs, t_uint64 blk, int level,
                              uint8 *buf, uint32 sz, uint32 *pos)
{
    uint32 ptr_sz = fs->is_ufs2 ? 8u : 4u;
    uint32 nptrs = fs->bsize / ptr_sz;
    uint8 *ptrs;
    uint32 i;
    if (*pos >= sz)
        return;
    if (blk == 0ULL) {
        t_uint64 span = fs->bsize;
        int lv;
        for (lv = 0; lv < level; lv++)
            span *= nptrs;
        if (span > (t_uint64)(sz - *pos))
            *pos = sz;
        else
            *pos += (uint32)span;
        return;
    }
    ptrs = (uint8 *)malloc(fs->bsize);
    if (!ptrs)
        return;
    if (boot_dev_read(&fs->dev, blk * fs->fsize, fs->bsize, ptrs)) {
        for (i = 0; i < nptrs && *pos < sz; i++) {
            t_uint64 ptr = fs->is_ufs2 ? be64(ptrs + i * 8u) : (t_uint64)be32(ptrs + i * 4u);
            if (level == 1) {
                uint32 chunk = (sz - *pos < fs->bsize) ? (sz - *pos) : fs->bsize;
                if (ptr)
                    boot_dev_read(&fs->dev, ptr * fs->fsize, chunk, buf + *pos);
                *pos += chunk;
            } else {
                ufs_read_indirect(fs, ptr, level - 1, buf, sz, pos);
            }
        }
    }
    free(ptrs);
}

static t_bool ufs_read_inode_data(const UFS_FS *fs, uint32 ino, uint8 **buf_out, uint32 *sz_out)
{
    uint32 cg = ino / fs->ipg;
    uint32 idx = ino % fs->ipg;
    uint32 cgstart = fs->fpg * cg + fs->cgoffset * (cg & ~fs->cgmask);
    uint32 ino_sz = fs->is_ufs2 ? 256u : 128u;
    t_uint64 ioff = (t_uint64)(cgstart + fs->iblkno) * fs->fsize + (t_uint64)idx * ino_sz;
    uint8 raw[256];
    uint32 sz, pos = 0, i;
    uint16 mode;
    uint8 *buf;

    if (!boot_dev_read(&fs->dev, ioff, ino_sz, raw))
        return FALSE;
    mode = be16(raw + 0);
    sz = (uint32)be64(raw + (fs->is_ufs2 ? 16u : 8u));
    if (sz > 384u * 1024u * 1024u)
        return FALSE;
    buf = (uint8 *)calloc(1, (size_t)sz + fs->bsize);
    if (!buf)
        return FALSE;

    /* Fast symlink stored inline in direct block pointers */
    if ((mode & 0170000u) == 0120000u) {
        uint32 max_inline = fs->is_ufs2 ? 120u : 60u;
        uint32 db_off = fs->is_ufs2 ? 112u : 40u;
        t_bool is_inline = fs->is_ufs2 ? (sz <= max_inline && be64(raw + 24) == 0ULL)
                                       : (sz <= max_inline && be32(raw + 40) != 0u && be32(raw + 104) == 0u);
        if (is_inline) {
            memcpy(buf, raw + db_off, sz);
            *buf_out = buf;
            *sz_out = sz;
            return TRUE;
        }
    }

    for (i = 0; i < 12 && pos < sz; i++) {
        t_uint64 blk = fs->is_ufs2 ? be64(raw + 112 + i * 8) : (t_uint64)be32(raw + 40 + i * 4);
        uint32 chunk = (sz - pos < fs->bsize) ? (sz - pos) : fs->bsize;
        if (blk)
            boot_dev_read(&fs->dev, blk * fs->fsize, chunk, buf + pos);
        pos += chunk;
    }
    for (i = 0; i < 3 && pos < sz; i++) {
        t_uint64 iblk = fs->is_ufs2 ? be64(raw + 208 + i * 8) : (t_uint64)be32(raw + 88 + i * 4);
        ufs_read_indirect(fs, iblk, (int)i + 1, buf, sz, &pos);
    }

    *buf_out = buf;
    *sz_out = sz;
    return TRUE;
}

static void append_path_seg(char *dir, size_t dir_sz, const char *seg)
{
    size_t cl = strlen(dir);
    size_t sl = strlen(seg);
    size_t slash = (cl == 1u && dir[0] == '/') ? 0u : 1u;
    if (cl + slash + sl >= dir_sz)
        return;
    if (slash)
        dir[cl++] = '/';
    memcpy(dir + cl, seg, sl + 1u);
}

static void boot_normalize_path(const char *in, char *out, size_t out_sz)
{
    char parts[32][64];
    int nparts = 0, i;
    char tmp[512];
    char *p, *tok;
    snprintf(tmp, sizeof(tmp), "%s", in);
    p = tmp;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        tok = p;
        while (*p && *p != '/') p++;
        if (*p == '/') *p++ = '\0';
        if (strcmp(tok, ".") == 0) {
            continue;
        } else if (strcmp(tok, "..") == 0) {
            if (nparts > 0) nparts--;
        } else if (nparts < 32) {
            size_t tlen = strlen(tok);
            if (tlen >= sizeof(parts[nparts]))
                tlen = sizeof(parts[nparts]) - 1u;
            memcpy(parts[nparts], tok, tlen);
            parts[nparts][tlen] = '\0';
            nparts++;
        }
    }
    if (out_sz == 0)
        return;
    out[0] = (out_sz > 1) ? '/' : '\0';
    if (out_sz > 1)
        out[1] = '\0';
    for (i = 0; i < nparts; i++)
        append_path_seg(out, out_sz, parts[i]);
}

static t_bool ufs_inode_mode(const UFS_FS *fs, uint32 ino, uint16 *mode_out)
{
    uint32 cg = ino / fs->ipg;
    uint32 idx = ino % fs->ipg;
    uint32 cgstart = fs->fpg * cg + fs->cgoffset * (cg & ~fs->cgmask);
    uint32 ino_sz = fs->is_ufs2 ? 256u : 128u;
    t_uint64 ioff = (t_uint64)(cgstart + fs->iblkno) * fs->fsize + (t_uint64)idx * ino_sz;
    uint8 raw[4];
    if (!boot_dev_read(&fs->dev, ioff, 4, raw))
        return FALSE;
    *mode_out = be16(raw);
    return TRUE;
}

static t_bool ufs_lookup_rec(const UFS_FS *fs, const char *path, uint32 *ino_out, int depth)
{
    uint32 ino = 2;
    char norm[512];
    char cur_dir[512];
    char *p, *tok;
    if (depth > 8)
        return FALSE;
    boot_normalize_path(path, norm, sizeof(norm));
    snprintf(cur_dir, sizeof(cur_dir), "/");
    p = norm;
    while (*p == '/') p++;
    while (*p) {
        uint8 *dir = NULL;
        uint32 dsz = 0, pos = 0;
        t_bool found = FALSE;
        uint16 mode = 0;
        char *rest;
        tok = p;
        while (*p && *p != '/') p++;
        if (*p == '/') { *p++ = '\0'; while (*p == '/') p++; }
        rest = p;
        if (!*tok) continue;
        if (!ufs_read_inode_data(fs, ino, &dir, &dsz))
            return FALSE;
        while (pos + 8 <= dsz) {
            uint32 d_ino = be32(dir + pos);
            uint16 reclen = be16(dir + pos + 4);
            /* Solaris UFS uses uint16 be d_namlen at +6 (high byte 0 for <=255); 4.4BSD/OpenBSD/NetBSD FFS uses uint8 d_type at +6 and uint8 d_namlen at +7 */
            uint16 namlen = dir[pos + 7];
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
        if (ufs_inode_mode(fs, ino, &mode) && (mode & 0170000u) == 0120000u) {
            uint8 *link_buf = NULL;
            uint32 link_sz = 0;
            if (ufs_read_inode_data(fs, ino, &link_buf, &link_sz)) {
                char target[256], next_path[1536];
                uint32 cpy = (link_sz < sizeof(target) - 1u) ? link_sz : (uint32)(sizeof(target) - 1u);
                memcpy(target, link_buf, cpy);
                target[cpy] = '\0';
                free(link_buf);
                if (target[0] == '/') {
                    if (*rest) snprintf(next_path, sizeof(next_path), "%s/%s", target, rest);
                    else snprintf(next_path, sizeof(next_path), "%s", target);
                } else {
                    if (*rest) snprintf(next_path, sizeof(next_path), "%s/%s/%s", cur_dir, target, rest);
                    else snprintf(next_path, sizeof(next_path), "%s/%s", cur_dir, target);
                }
                return ufs_lookup_rec(fs, next_path, ino_out, depth + 1);
            }
            return FALSE;
        }
        append_path_seg(cur_dir, sizeof(cur_dir), tok);
    }
    *ino_out = ino;
    return TRUE;
}

static t_bool ufs_lookup(const UFS_FS *fs, const char *path, uint32 *ino_out)
{
    return ufs_lookup_rec(fs, path, ino_out, 0);
}

/* ==================== Clean-Room ISO-9660 (HSFS) + Rock Ridge Reader [ECMA119, RRIP] ==================== */
typedef struct {
    BOOT_DEV dev;
    uint32   blk_size;
    uint32   root_lba;
    uint32   root_len;
} ISO_FS;

static t_bool iso_mount_dev(const BOOT_DEV *dev, ISO_FS *fs)
{
    uint8 pvd[2048];
    if (!boot_dev_read(dev, 16ULL * 2048ULL, sizeof(pvd), pvd))
        return FALSE;
    if (pvd[0] != 1u || memcmp(pvd + 1, "CD001", 5) != 0)
        return FALSE;
    fs->dev      = *dev;
    fs->blk_size = le16(pvd + 128);
    if (fs->blk_size == 0u)
        fs->blk_size = 2048u;
    fs->root_lba = le32(pvd + 156 + 2);
    fs->root_len = le32(pvd + 156 + 10);
    return (fs->root_lba > 0u && fs->root_len > 0u);
}

static void iso_parse_susp(const ISO_FS *fs, const uint8 *su, uint32 su_len,
                           char *rr_name, size_t rr_name_sz, t_bool *has_nm,
                           char *rr_sl, size_t rr_sl_sz, t_bool *has_sl,
                           t_bool *sl_cont, int depth)
{
    uint32 pos = 0;
    if (depth > 4)
        return;
    while (pos + 4u <= su_len) {
        uint8 s0 = su[pos], s1 = su[pos + 1u];
        uint32 slen = su[pos + 2u];
        if (slen < 4u || pos + slen > su_len)
            break;
        if (s0 == 'N' && s1 == 'M' && slen >= 5u) {
            uint32 nlen = slen - 5u;
            size_t cur = strlen(rr_name);
            if (cur + nlen + 1u > rr_name_sz)
                nlen = (rr_name_sz > cur + 1u) ? (uint32)(rr_name_sz - cur - 1u) : 0u;
            if (nlen > 0u) {
                memcpy(rr_name + cur, su + pos + 5u, nlen);
                rr_name[cur + nlen] = '\0';
            }
            *has_nm = TRUE;
        } else if (s0 == 'S' && s1 == 'L' && slen >= 5u) {
            uint32 cp = pos + 5u;
            *has_sl = TRUE;
            while (cp + 2u <= pos + slen) {
                uint8 cflags = su[cp];
                uint32 clen = su[cp + 1u];
                size_t cur = strlen(rr_sl);
                if (cp + 2u + clen > pos + slen)
                    break;
                if (cur > 0u && !*sl_cont && rr_sl[cur - 1u] != '/' && cur + 1u < rr_sl_sz) {
                    rr_sl[cur++] = '/';
                    rr_sl[cur] = '\0';
                }
                if (cflags & 0x08u) { /* ROOT */
                    if (cur + 1u < rr_sl_sz) { rr_sl[cur++] = '/'; rr_sl[cur] = '\0'; }
                } else if (cflags & 0x02u) { /* CURRENT */
                    if (cur + 1u < rr_sl_sz) { rr_sl[cur++] = '.'; rr_sl[cur] = '\0'; }
                } else if (cflags & 0x04u) { /* PARENT */
                    if (cur + 2u < rr_sl_sz) { rr_sl[cur++] = '.'; rr_sl[cur++] = '.'; rr_sl[cur] = '\0'; }
                } else if (clen > 0u) {
                    uint32 cpy = clen;
                    if (cur + cpy + 1u > rr_sl_sz)
                        cpy = (rr_sl_sz > cur + 1u) ? (uint32)(rr_sl_sz - cur - 1u) : 0u;
                    if (cpy > 0u) {
                        memcpy(rr_sl + cur, su + cp + 2u, cpy);
                        rr_sl[cur + cpy] = '\0';
                    }
                }
                *sl_cont = ((cflags & 0x01u) != 0u);
                cp += 2u + clen;
            }
        } else if (s0 == 'C' && s1 == 'E' && slen >= 28u) {
            uint32 ce_lba = le32(su + pos + 4u);
            uint32 ce_off = le32(su + pos + 12u);
            uint32 ce_len = le32(su + pos + 20u);
            if (ce_len > 0u && ce_len <= 4096u) {
                uint8 *ce_buf = (uint8 *)malloc(ce_len);
                if (ce_buf) {
                    if (boot_dev_read(&fs->dev, (t_uint64)ce_lba * fs->blk_size + ce_off, ce_len, ce_buf))
                        iso_parse_susp(fs, ce_buf, ce_len, rr_name, rr_name_sz, has_nm,
                                       rr_sl, rr_sl_sz, has_sl, sl_cont, depth + 1);
                    free(ce_buf);
                }
            }
        }
        pos += slen;
    }
}

static t_bool iso_lookup_rec(const ISO_FS *fs, const char *path,
                             t_uint64 *off_out, uint32 *len_out, t_bool *is_dir_out, int depth)
{
    char norm[512];
    char cur_dir[512];
    char *p;
    uint32 cur_lba = fs->root_lba;
    uint32 cur_len = fs->root_len;
    t_bool cur_is_dir = TRUE;

    if (depth > 8)
        return FALSE;
    boot_normalize_path(path, norm, sizeof(norm));
    snprintf(cur_dir, sizeof(cur_dir), "/");

    p = norm;
    while (*p == '/') p++;
    while (*p) {
        char *tok = p;
        char *rest;
        uint8 *dir;
        uint32 pos = 0;
        t_bool found = FALSE;
        t_bool found_sl = FALSE;
        char sl_target[256];

        if (!cur_is_dir)
            return FALSE;
        while (*p && *p != '/') p++;
        if (*p == '/') { *p++ = '\0'; while (*p == '/') p++; }
        rest = p;
        if (!*tok) continue;

        if (cur_len == 0u || cur_len > 4u * 1024u * 1024u)
            return FALSE;
        dir = (uint8 *)malloc(cur_len);
        if (!dir)
            return FALSE;
        if (!boot_dev_read(&fs->dev, (t_uint64)cur_lba * fs->blk_size, cur_len, dir)) {
            free(dir);
            return FALSE;
        }
        sl_target[0] = '\0';
        while (pos < cur_len) {
            uint32 rlen = dir[pos];
            uint32 elba, elen, nlen, su_off;
            uint8 flags;
            char rr_name[256], raw_name[128], sl_buf[256];
            t_bool has_nm = FALSE, has_sl = FALSE, sl_cont = FALSE;
            const char *ename;

            if (rlen == 0u) {
                pos = ((pos / fs->blk_size) + 1u) * fs->blk_size;
                continue;
            }
            if (pos + 33u > cur_len || pos + rlen > cur_len)
                break;
            elba  = le32(dir + pos + 2u);
            elen  = le32(dir + pos + 10u);
            flags = dir[pos + 25u];
            nlen  = dir[pos + 32u];
            if (33u + nlen > rlen) {
                pos += rlen;
                continue;
            }
            rr_name[0] = '\0';
            sl_buf[0] = '\0';
            su_off = 33u + nlen + ((nlen & 1u) == 0u ? 1u : 0u);
            if (su_off < rlen) {
                iso_parse_susp(fs, dir + pos + su_off, rlen - su_off,
                               rr_name, sizeof(rr_name), &has_nm,
                               sl_buf, sizeof(sl_buf), &has_sl, &sl_cont, 0);
            }
            if (has_nm) {
                ename = rr_name;
            } else {
                uint32 cpy = (nlen < sizeof(raw_name) - 1u) ? nlen : (uint32)(sizeof(raw_name) - 1u);
                char *semi;
                memcpy(raw_name, dir + pos + 33u, cpy);
                raw_name[cpy] = '\0';
                semi = strchr(raw_name, ';');
                if (semi) *semi = '\0';
                if (strlen(raw_name) > 0u && raw_name[strlen(raw_name) - 1u] == '.')
                    raw_name[strlen(raw_name) - 1u] = '\0';
                ename = raw_name;
            }
            if (strcmp(ename, tok) == 0) {
                cur_lba = elba;
                cur_len = elen;
                cur_is_dir = ((flags & 0x02u) != 0u);
                found = TRUE;
                if (has_sl && sl_buf[0] != '\0') {
                    found_sl = TRUE;
                    snprintf(sl_target, sizeof(sl_target), "%s", sl_buf);
                }
                break;
            }
            pos += rlen;
        }
        free(dir);
        if (!found)
            return FALSE;
        if (found_sl) {
            char next_path[1536];
            if (sl_target[0] == '/') {
                if (*rest)
                    snprintf(next_path, sizeof(next_path), "%s/%s", sl_target, rest);
                else
                    snprintf(next_path, sizeof(next_path), "%s", sl_target);
            } else {
                if (*rest)
                    snprintf(next_path, sizeof(next_path), "%s/%s/%s", cur_dir, sl_target, rest);
                else
                    snprintf(next_path, sizeof(next_path), "%s/%s", cur_dir, sl_target);
            }
            return iso_lookup_rec(fs, next_path, off_out, len_out, is_dir_out, depth + 1);
        }
        append_path_seg(cur_dir, sizeof(cur_dir), tok);
    }

    if (off_out) *off_out = (t_uint64)cur_lba * fs->blk_size;
    if (len_out) *len_out = cur_len;
    if (is_dir_out) *is_dir_out = cur_is_dir;
    return TRUE;
}

static t_bool iso_read_file(const ISO_FS *fs, const char *path, uint8 **buf_out, uint32 *sz_out)
{
    t_uint64 off = 0;
    uint32 len = 0;
    t_bool is_dir = FALSE;
    uint8 *buf;
    if (!iso_lookup_rec(fs, path, &off, &len, &is_dir, 0) || is_dir || len == 0u || len > 384u * 1024u * 1024u)
        return FALSE;
    buf = (uint8 *)malloc(len);
    if (!buf)
        return FALSE;
    if (!boot_dev_read(&fs->dev, off, len, buf)) {
        free(buf);
        return FALSE;
    }
    *buf_out = buf;
    *sz_out = len;
    return TRUE;
}

/* ==================== Newboot BootFS Package State ==================== */
#define OF_BOOTFS_NONE  0
#define OF_BOOTFS_UFS   1
#define OF_BOOTFS_ISO   2
#define OF_MAX_BOOTFDS  32

typedef struct {
    t_bool   used;
    uint8   *data;
    uint32   size;
    t_uint64 pos;
} OF_BOOTFS_FD;

static int          of_bootfs_type = OF_BOOTFS_NONE;
static UFS_FS       of_bootfs_ufs;
static ISO_FS       of_bootfs_iso;
static t_bool       of_bootfs_has_fallback = FALSE;
static UFS_FS       of_bootfs_fallback_ufs;
static uint8       *of_bootfs_host_buf = NULL;
static OF_BOOTFS_FD of_bootfds[OF_MAX_BOOTFDS];

static void of_bootfs_reset(void)
{
    int i;
    for (i = 0; i < OF_MAX_BOOTFDS; i++) {
        if (of_bootfds[i].data) {
            free(of_bootfds[i].data);
            of_bootfds[i].data = NULL;
        }
        of_bootfds[i].used = FALSE;
        of_bootfds[i].size = 0;
        of_bootfds[i].pos = 0;
    }
    if (of_bootfs_host_buf) {
        free(of_bootfs_host_buf);
        of_bootfs_host_buf = NULL;
    }
    of_bootfs_type = OF_BOOTFS_NONE;
    of_bootfs_has_fallback = FALSE;
}

#if OF_HAS_ZLIB
/*
 * Transparently decompress Solaris fiocompress/DCFS ('Zcmp' v1 zlib) files inside
 * boot_archive when opened via OFW bootfs open-file. The raw boot_archive in guest RAM
 * remains untouched for the Solaris kernel's own dcfs driver once root is mounted.
 */
static t_bool of_zcmp_try_decompress(uint8 **data_io, uint32 *sz_io)
{
    const uint8 *src = *data_io;
    uint32 ssz = *sz_io;
    t_uint64 magic, ver, alg, usize, bsize, nblks, b;
    uint8 *out;

    if (ssz < 48u)
        return FALSE;
    magic = be64(src + 0);
    ver   = be64(src + 8);
    alg   = be64(src + 16);
    usize = be64(src + 24);
    bsize = be64(src + 32);
    if (magic != 0x000000005A636D70ULL || ver != 1ULL || alg != 1ULL)
        return FALSE;
    if (bsize == 0ULL || usize > 64ULL * 1024ULL * 1024ULL)
        return FALSE;
    nblks = (usize + bsize - 1ULL) / bsize;
    if (40ULL + nblks * 8ULL > ssz)
        return FALSE;

    out = (uint8 *)calloc(1, (size_t)usize + 16u);
    if (!out)
        return FALSE;
    for (b = 0; b < nblks; b++) {
        t_uint64 soff = be64(src + 40ULL + b * 8ULL);
        t_uint64 eoff = (b + 1ULL < nblks) ? be64(src + 40ULL + (b + 1ULL) * 8ULL) : (t_uint64)ssz;
        t_uint64 expected = (usize - b * bsize < bsize) ? (usize - b * bsize) : bsize;
        of_zlen_t dlen = (of_zlen_t)expected;
        if (soff >= ssz || eoff > ssz || eoff <= soff) {
            free(out);
            return FALSE;
        }
        if (OF_Z_UNCOMPRESS(out + b * bsize, &dlen, src + soff, (of_zlen_t)(eoff - soff)) != Z_OK) {
            free(out);
            return FALSE;
        }
    }
    free(*data_io);
    *data_io = out;
    *sz_io = (uint32)usize;
    return TRUE;
}
#endif

static int of_bootfs_open(const char *path)
{
    uint8 *data = NULL;
    uint32 sz = 0;
    int i;
    if (of_bootfs_type == OF_BOOTFS_UFS) {
        uint32 ino = 0;
        if (ufs_lookup(&of_bootfs_ufs, path, &ino))
            ufs_read_inode_data(&of_bootfs_ufs, ino, &data, &sz);
    } else if (of_bootfs_type == OF_BOOTFS_ISO) {
        iso_read_file(&of_bootfs_iso, path, &data, &sz);
    }
    if (!data && of_bootfs_has_fallback) {
        uint32 ino = 0;
        if (ufs_lookup(&of_bootfs_fallback_ufs, path, &ino))
            ufs_read_inode_data(&of_bootfs_fallback_ufs, ino, &data, &sz);
    }
    if (!data)
        return 0;
#if OF_HAS_ZLIB
    of_zcmp_try_decompress(&data, &sz);
#endif
    for (i = 0; i < OF_MAX_BOOTFDS; i++) {
        if (!of_bootfds[i].used) {
            of_bootfds[i].used = TRUE;
            of_bootfds[i].data = data;
            of_bootfds[i].size = sz;
            of_bootfds[i].pos = 0;
            return i + 1;
        }
    }
    free(data);
    return 0;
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

static t_stat prom_finish_elf_boot(const uint8 *elf, uint32 elf_sz, t_bool is_newboot,
                                   t_bool is_ramdisk_root, const char *fstype,
                                   t_uint64 rd_pa, t_uint64 rd_sz, const char *boot_msg)
{
    t_uint64 entry = 0, phoff = 0;
    uint16 phent = 0, phnum = 0, i;
    t_uint64 max_va = 0x00800000ULL;

    if (elf_sz < 64 || elf[0] != 0x7F || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F' || elf[4] != 2)
        return SCPE_FMT;

    of_sram_ih_clear_dyn();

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
            if (va + msz > max_va)
                max_va = va + msz;
        }
    }

    /* Reset CPU & install initial TLB mappings */
    cpu_dev.reset(&cpu_dev);
    of_sram_reset_runtime();
    of_n_phys_used = 0;
    of_n_virt_used = 0;
    of_phys_limit = (is_newboot && is_ramdisk_root) ? rd_pa : 0ULL;

    if (is_newboot) {
        t_uint64 next_free = (max_va + 0x3FFFFFULL) & ~0x3FFFFFULL;
        if (next_free < 0x02000000ULL)
            next_free = 0x02000000ULL;
        of_phys_next = next_free;
        of_virt_next = next_free;
        of_claim_next = next_free;

        /* Map initial boot stack in OBP VA window (0xF00E0000..0xF0100000 -> PA 0xE0000..0x100000) */
        of_map_add(0xF00E0000ULL, 0x000E0000ULL, 0x00020000ULL, 0x36ULL);
        for (i = 0; i < phnum; i++) {
            const uint8 *ph = elf + phoff + i * phent;
            t_uint64 va, msz;
            if (be32(ph) != 1) continue;
            va = be64(ph + 16);
            msz = be64(ph + 40);
            if ((va & 0x3FFFFFULL) == 0ULL && msz <= 0x400000ULL) {
                /* 4 MB-aligned nucleus text/data segments (0x1000000, 0x1800000) */
                t_uint64 pa_chk = 0;
                if (!of_map_lookup(va, &pa_chk, NULL, NULL))
                    of_map_add(va, va, 0x400000ULL, 0x36ULL);
            } else {
                /* Exact 8 KB page-aligned range (e.g. krtld at 0x1402000, released before sfmmu takeover) */
                t_uint64 seg_s = va & ~0x1FFFULL;
                t_uint64 seg_e = (va + msz + 0x1FFFULL) & ~0x1FFFULL;
                of_map_add(seg_s, seg_s, seg_e - seg_s, 0x36ULL);
            }
        }
        of_map_add(0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, 0x0EULL);
        of_install_tte_range(0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, TRUE, TRUE);
#if SPARC_MACH_BUS == SPARC_BUS_SABRE || SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
        of_map_add(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE, 0x2000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE, 0x2000ULL, FALSE, TRUE);
#elif SPARC_MACH_BUS == SPARC_BUS_SBUS
        of_map_add(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + 0xF1200000ULL, 0x2000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + 0xF1200000ULL, 0x2000ULL, FALSE, TRUE);
        of_map_add(U5_OFW_EEPROM_VA + 0x2000ULL, U5_PHYS_PCI_MEM + 0xF1900000ULL, 0x2000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA + 0x2000ULL, U5_PHYS_PCI_MEM + 0xF1900000ULL, 0x2000ULL, FALSE, TRUE);
        of_map_add(U5_OFW_EEPROM_VA + 0x4000ULL, U5_PHYS_SABRE_PBM, 0x6000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA + 0x4000ULL, U5_PHYS_SABRE_PBM, 0x6000ULL, FALSE, TRUE);
#endif
        if (is_ramdisk_root)
            of_phys_record_used(rd_pa, rd_sz);

        /* Copy full ELF64 image for krtld/unix (/chosen elfheader-address & elfheader-length) */
        {
            t_uint64 eh_sz = ((t_uint64)elf_sz + 0x1FFFULL) & ~0x1FFFULL;
            t_uint64 eh_addr = of_phys_alloc(eh_sz, 0x2000ULL);
            if (eh_addr != 0ULL && sparc_mem != NULL && eh_addr + eh_sz <= sparc_mem_size) {
                memcpy(sparc_mem + eh_addr, elf, elf_sz);
                of_map_add(eh_addr, eh_addr, eh_sz, 0x36ULL);
                if (of_virt_next < eh_addr + eh_sz)
                    of_virt_next = eh_addr + eh_sz;
                of_set_u32(of_chosen_id, "elfheader-address", (uint32)eh_addr);
                of_set_u32(of_chosen_id, "elfheader-length", (uint32)eh_sz);
            }
        }

        /* Register /chosen Newboot properties (and /ramdisk-root for CD/DVD miniroot boots) */
        {
            of_set_str(of_chosen_id, "whoami", "/platform/sun4u/kernel/sparcv9/unix");
            of_set_str(of_chosen_id, "impl-arch-name", "sun4u");
            if (fstype && fstype[0])
                of_set_str(of_chosen_id, "fstype", fstype);
            of_set_str(of_chosen_id, "archive-fstype",
                       (of_bootfs_type == OF_BOOTFS_ISO) ? "hsfs" : "ufs");
            if (is_ramdisk_root) {
                uint32 rd_n = of_add_node(0, "ramdisk-root", "/ramdisk-root");
                uint32 exist[4] = {
                    (uint32)(rd_pa >> 32), (uint32)(rd_pa & 0xFFFFFFFFULL),
                    (uint32)(rd_sz >> 32), (uint32)(rd_sz & 0xFFFFFFFFULL)
                };
                of_rd_ph = of_nodes[rd_n].phandle;
                of_rd_pa = rd_pa;
                of_rd_size = rd_sz;
                of_set_str(rd_n, "name", "ramdisk-root");
                of_set_str(rd_n, "compatible", "SUNW,ramdisk");
                of_set_str(rd_n, "device_type", "block");
                of_set_u32_arr(rd_n, "existing", exist, 4);
                of_set_str(of_chosen_id, "bootarchive", "/ramdisk-root");
                of_sram_ih_write(5u, TRUE, of_rd_ph, -1, TRUE, 0ULL, 0ULL);
                of_serialize_tree_to_prom();
            } else {
                of_rd_ph = 0;
                of_rd_pa = 0;
                of_rd_size = 0;
                of_sram_ih_write(5u, TRUE, of_disk_ph, -1, FALSE, 0ULL, 0ULL);
            }
            of_set_u32(of_chosen_id, "bootfs", OF_IH_BOOTFS);
        }
    } else {
        of_phys_next = 0x00800000ULL;
        of_virt_next = 0x00800000ULL;
        of_claim_next = 0x00800000ULL;
        of_install_tte_range(0ULL, 0ULL, 0x00800000ULL, TRUE, FALSE);
        of_sram_map_write(0u, 0ULL, 0ULL, 0x00800000ULL, 0x36ULL);
        of_sram_map_write(1u, 0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, 0x0EULL);
        of_install_tte_range(0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, TRUE, TRUE);
#if SPARC_MACH_BUS == SPARC_BUS_SABRE || SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
        of_sram_map_write(2u, U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE, 0x2000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE, 0x2000ULL, FALSE, TRUE);
#elif SPARC_MACH_BUS == SPARC_BUS_SBUS
        of_sram_map_write(2u, U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + 0xF1200000ULL, 0x2000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + 0xF1200000ULL, 0x2000ULL, FALSE, TRUE);
        of_sram_map_write(3u, U5_OFW_EEPROM_VA + 0x2000ULL, U5_PHYS_PCI_MEM + 0xF1900000ULL, 0x2000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA + 0x2000ULL, U5_PHYS_PCI_MEM + 0xF1900000ULL, 0x2000ULL, FALSE, TRUE);
        of_sram_map_write(4u, U5_OFW_EEPROM_VA + 0x4000ULL, U5_PHYS_SABRE_PBM, 0x6000ULL, 0x0EULL);
        of_install_tte_range(U5_OFW_EEPROM_VA + 0x4000ULL, U5_PHYS_SABRE_PBM, 0x6000ULL, FALSE, TRUE);
#endif
    }

    of_sram_refresh_board_header();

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
    sparc_set_reg(&sparc_cpu, 14, (is_newboot ? 0xF00FE000ULL : 0x000FE000ULL) - 2047ULL); /* %sp (64-bit biased) */
    sparc_cpu.pc = entry;
    sparc_cpu.npc = entry + 4;

    prom_puts(boot_msg);
    return SCPE_OK;
}

static t_stat prom_boot_newboot_archive(const uint8 *archive_buf, t_bool is_ramdisk_root,
                                        const char *fstype, t_uint64 rd_pa, uint32 archive_len,
                                        const UFS_FS *fallback_ufs, const ISO_FS *fallback_iso)
{
    BOOT_DEV rd_dev;
    UFS_FS rd_ufs;
    ISO_FS rd_iso;
    uint8 *elf = NULL;
    uint32 elf_sz = 0;
    uint32 ino = 0;
    t_uint64 rd_sz_aligned = ((t_uint64)archive_len + 0x1FFFULL) & ~0x1FFFULL;
    t_stat st;

    memset(&rd_dev, 0, sizeof(rd_dev));
    rd_dev.ide_unit = -1;
    rd_dev.mem_buf = archive_buf;
    rd_dev.mem_size = archive_len;

    /* Extract /platform/sun4u/kernel/sparcv9/unix from UFS or HSFS boot_archive */
    if (ufs_mount_dev(&rd_dev, &rd_ufs)) {
        of_bootfs_type = OF_BOOTFS_UFS;
        of_bootfs_ufs = rd_ufs;
        if (ufs_lookup(&rd_ufs, "/platform/sun4u/kernel/sparcv9/unix", &ino))
            ufs_read_inode_data(&rd_ufs, ino, &elf, &elf_sz);
    } else if (iso_mount_dev(&rd_dev, &rd_iso)) {
        of_bootfs_type = OF_BOOTFS_ISO;
        of_bootfs_iso = rd_iso;
        iso_read_file(&rd_iso, "/platform/sun4u/kernel/sparcv9/unix", &elf, &elf_sz);
    }

    if (fallback_ufs != NULL) {
        of_bootfs_has_fallback = TRUE;
        of_bootfs_fallback_ufs = *fallback_ufs;
    }

    if (!elf && fallback_ufs != NULL &&
        ufs_lookup(fallback_ufs, "/platform/sun4u/kernel/sparcv9/unix", &ino)) {
        ufs_read_inode_data(fallback_ufs, ino, &elf, &elf_sz);
    }
    if (!elf && fallback_iso != NULL) {
        iso_read_file(fallback_iso, "/platform/sun4u/kernel/sparcv9/unix", &elf, &elf_sz);
    }
    if (!elf)
        return SCPE_FMT;

    st = prom_finish_elf_boot(elf, elf_sz, TRUE, is_ramdisk_root, fstype, rd_pa, rd_sz_aligned,
                              is_ramdisk_root
                                  ? "Booting /platform/sun4u/kernel/sparcv9/unix (ramdisk-root)...\n"
                                  : "Booting /platform/sun4u/kernel/sparcv9/unix (ufs-newboot)...\n");
    free(elf);
    return st;
}

/* Clean-room Tier 1 HostFS loader (HOSTFS_FIRMWARE_SPEC.md §2).
   Supports ELF64 (big-endian SPARC v9), ELF32 (big-endian SPARC), Sun a.out,
   and raw binary images loaded straight from the attached host directory.
   Every write into guest RAM invalidates ARM64 JIT SMC tracking atomically. */
static uint16 hfs_be16(const uint8 *p)
{
    return (uint16)(((uint16)p[0] << 8) | (uint16)p[1]);
}

static uint32 hfs_be32(const uint8 *p)
{
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
           ((uint32)p[2] << 8)  | (uint32)p[3];
}

static t_uint64 hfs_be64(const uint8 *p)
{
    return ((t_uint64)hfs_be32(p) << 32) | (t_uint64)hfs_be32(p + 4);
}

static t_bool hfs_load_seg(t_uint64 pa, const uint8 *src, t_uint64 filesz, t_uint64 memsz)
{
    if (sparc_mem == NULL || pa > sparc_mem_size || memsz > sparc_mem_size - pa || filesz > memsz)
        return FALSE;
    if (filesz > 0 && src != NULL)
        memcpy(sparc_mem + pa, src, (size_t)filesz);
    if (memsz > filesz)
        memset(sparc_mem + pa + filesz, 0, (size_t)(memsz - filesz));
    if (memsz > 0)
        sparc_jit_invalidate_phys(pa, memsz);
    return TRUE;
}

static void hfs_emit_line(const char *line)
{
    prom_puts(line);
}

t_stat ultra5_prom_boot_host(const char *rel_path, t_bool go)
{
    uint8 *buf = NULL;
    size_t len = 0;
    t_uint64 entry = 0x4000ULL;
    t_stat st;
    char clean_path[HOSTFS_MAX_PATH];
    const char *p = rel_path;

    of_ensure_initialized();
    if (!sparc_hostfs_is_attached()) {
        prom_puts("HOSTFS: not attached\n");
        return SCPE_UNATT;
    }
    if (p == NULL)
        return SCPE_ARG;
    if (strncmp(p, "host:", 5) == 0)
        p += 5;
    while (*p == ' ' || *p == '\t')
        p++;
    {
        size_t n = 0;
        while (p[n] != '\0' && p[n] != ' ' && p[n] != '\t' && n + 1 < sizeof(clean_path)) {
            clean_path[n] = p[n];
            n++;
        }
        clean_path[n] = '\0';
    }
    if (clean_path[0] == '\0') {
        prom_puts("HOSTFS: missing filename\n");
        return SCPE_ARG;
    }

    st = sparc_hostfs_read_file(clean_path, &buf, &len);
    if (st != SCPE_OK) {
        prom_puts("HOSTFS: cannot open host:");
        prom_puts(clean_path);
        prom_puts("\n");
        return st;
    }

    if (len >= 64 && buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F' &&
        buf[4] == 2 && buf[5] == 2) {
        /* ELF64 big-endian */
        t_uint64 phoff = hfs_be64(buf + 32);
        uint16 phentsz = hfs_be16(buf + 54);
        uint16 phnum = hfs_be16(buf + 56);
        uint16 i;
        entry = hfs_be64(buf + 24);
        for (i = 0; i < phnum; i++) {
            const uint8 *ph;
            t_uint64 p_type, p_off, p_pa, p_va, p_filesz, p_memsz;
            if (phoff + (t_uint64)(i + 1) * phentsz > len || phentsz < 56) {
                free(buf);
                return SCPE_FMT;
            }
            ph = buf + phoff + (t_uint64)i * phentsz;
            p_type = hfs_be32(ph + 0);
            if (p_type != 1u) /* PT_LOAD */
                continue;
            p_off = hfs_be64(ph + 8);
            p_va = hfs_be64(ph + 16);
            p_pa = hfs_be64(ph + 24);
            p_filesz = hfs_be64(ph + 32);
            p_memsz = hfs_be64(ph + 40);
            if (p_pa == 0ULL)
                p_pa = p_va;
            if (p_off + p_filesz > len || !hfs_load_seg(p_pa, buf + p_off, p_filesz, p_memsz)) {
                free(buf);
                prom_puts("HOSTFS: ELF64 segment out of range\n");
                return SCPE_MEM;
            }
        }
    } else if (len >= 52 && buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F' &&
               buf[4] == 1 && buf[5] == 2) {
        /* ELF32 big-endian */
        uint32 phoff = hfs_be32(buf + 28);
        uint16 phentsz = hfs_be16(buf + 42);
        uint16 phnum = hfs_be16(buf + 44);
        uint16 i;
        entry = (t_uint64)hfs_be32(buf + 24);
        for (i = 0; i < phnum; i++) {
            const uint8 *ph;
            uint32 p_type, p_off, p_pa, p_va, p_filesz, p_memsz;
            if ((size_t)phoff + (size_t)(i + 1) * phentsz > len || phentsz < 32) {
                free(buf);
                return SCPE_FMT;
            }
            ph = buf + phoff + (size_t)i * phentsz;
            p_type = hfs_be32(ph + 0);
            if (p_type != 1u)
                continue;
            p_off = hfs_be32(ph + 4);
            p_va = hfs_be32(ph + 8);
            p_pa = hfs_be32(ph + 12);
            p_filesz = hfs_be32(ph + 16);
            p_memsz = hfs_be32(ph + 20);
            if (p_pa == 0u)
                p_pa = p_va;
            if ((size_t)p_off + p_filesz > len || !hfs_load_seg((t_uint64)p_pa, buf + p_off, p_filesz, p_memsz)) {
                free(buf);
                prom_puts("HOSTFS: ELF32 segment out of range\n");
                return SCPE_MEM;
            }
        }
    } else if (len >= 32 && ((hfs_be32(buf) & 0xFFFFu) == 0x0103u || (hfs_be32(buf) & 0xFFFFu) == 0x0107u ||
                             hfs_be32(buf) == 0x01030107u || hfs_be32(buf) == 0x01030108u || hfs_be32(buf) == 0x0103010Bu)) {
        /* Sun a.out header (32 bytes), payload loaded at 0x4000 */
        uint32 a_text = hfs_be32(buf + 4);
        uint32 a_data = hfs_be32(buf + 8);
        uint32 a_bss = hfs_be32(buf + 12);
        entry = (t_uint64)hfs_be32(buf + 20);
        if (entry == 0ULL)
            entry = 0x4000ULL;
        if (32u + (size_t)a_text + (size_t)a_data > len ||
            !hfs_load_seg(0x4000ULL, buf + 32, (t_uint64)a_text + a_data, (t_uint64)a_text + a_data + a_bss)) {
            free(buf);
            prom_puts("HOSTFS: a.out image out of range\n");
            return SCPE_MEM;
        }
    } else {
        /* Raw binary loaded at 0x4000 */
        entry = 0x4000ULL;
        if (!hfs_load_seg(0x4000ULL, buf, len, len)) {
            free(buf);
            prom_puts("HOSTFS: raw image out of range\n");
            return SCPE_MEM;
        }
    }

    free(buf);

    if (go) {
        char bmsg[HOSTFS_MAX_PATH + 96];
        if (mmu_dev.reset != NULL)
            mmu_dev.reset(&mmu_dev);
        of_sram_clear_maps();
        of_sram_map_write(0u, 0ULL, 0ULL, sparc_mem_size, 0x06ULL);
        of_sram_map_write(1u, 0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, 0x0EULL);
        of_sram_refresh_board_header();
        of_install_tte_range(0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, TRUE, TRUE);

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

        sparc_set_reg(&sparc_cpu, 8, 0);
        sparc_set_reg(&sparc_cpu, 9, 0);
        sparc_set_reg(&sparc_cpu, 10, 0);
        sparc_set_reg(&sparc_cpu, 11, 0);
        sparc_set_reg(&sparc_cpu, 12, 0xF0002000ULL);
        sparc_set_reg(&sparc_cpu, 14, 0x000FE000ULL - 2047ULL);
        sparc_cpu.pc = entry;
        sparc_cpu.npc = entry + 4;
        sparc_halt_req = FALSE;

        snprintf(bmsg, sizeof(bmsg), "simh-ng HostFS booting host:%s (entry=0x%llx)\n",
                 clean_path, (unsigned long long)entry);
        prom_puts(bmsg);
    }
    return SCPE_OK;
}

t_stat ultra5_prom_boot_device(int ide_unit)
{
    UFS_FS fs;
    ISO_FS iso;
    BOOT_DEV bdev;
    t_uint64 part_off = 0;
    int slice = ultra5_ide_is_cdrom(ide_unit) ? 5 : 0;
    uint32 ino = 0;
    uint8 *elf = NULL;
    uint32 elf_sz = 0;
    t_stat st;

    if (!ultra5_ide_is_attached(ide_unit))
        return SCPE_UNATT;
    if (!sparc_mem)
        cpu_dev.reset(&cpu_dev);
    of_bootfs_reset();
    of_build_tree();
    of_align_phys_4m = FALSE;

    {
        char bp[128];
        if (ultra5_ide_is_cdrom(ide_unit)) {
            snprintf(bp, sizeof(bp), "%s@%d,0:f",
                     (SPARC_MACH_BUS == SPARC_BUS_SBUS) ?
                         (SPARC_MACH_HAS_FAS ? "/sbus@1f,0/SUNW,fas@e,8800000/sd" : "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd") :
                     (SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD) ? "/pci@1f,0/ide@d/cdrom" :
                     "/pci@1f,0/pci@1,1/ide@3/cdrom",
                     (SPARC_MACH_BUS == SPARC_BUS_SBUS) ? 6 : 2);
        } else {
            snprintf(bp, sizeof(bp), "%s@0,0:a",
                     (SPARC_MACH_BUS == SPARC_BUS_SBUS) ?
                         (SPARC_MACH_HAS_FAS ? "/sbus@1f,0/SUNW,fas@e,8800000/sd" : "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd") :
                     (SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD) ? "/pci@1f,0/ide@d/disk" :
                     "/pci@1f,0/pci@1,1/ide@3/disk");
        }
        of_set_str(of_chosen_id, "bootpath", bp);
    }

    /* Path 1: UFS slice (legacy ufsboot for Solaris 8/9, or Newboot boot_archive for Solaris 10 UFS) */
    if (vtoc_slice_offset(ide_unit, slice, &part_off) && ufs_mount(ide_unit, part_off, &fs)) {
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
                        snprintf(bp, sizeof(bp), "%s@%d,0:%c",
                                 (SPARC_MACH_BUS == SPARC_BUS_SBUS) ?
                                     (SPARC_MACH_HAS_FAS ? "/sbus@1f,0/SUNW,fas@e,8800000/sd" : "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd") :
                                 (SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD) ? "/pci@1f,0/ide@d/cdrom" :
                                 "/pci@1f,0/pci@1,1/ide@3/cdrom",
                                 (SPARC_MACH_BUS == SPARC_BUS_SBUS) ? 6 : 2,
                                 'a' + new_slice);
                        of_set_str(of_chosen_id, "bootpath", bp);
                    }
                }
                free(redir);
            }
        }

        if (ufs_lookup(&fs, "/platform/sun4u/ufsboot", &ino) &&
            ufs_read_inode_data(&fs, ino, &elf, &elf_sz)) {
            if (sparc_mem && sparc_mem_size > 0)
                memset(sparc_mem, 0, (size_t)sparc_mem_size);
            st = prom_finish_elf_boot(elf, elf_sz, FALSE, FALSE, NULL, 0ULL, 0ULL,
                                      "Booting /platform/sun4u/ufsboot...\n");
            free(elf);
            return st;
        }

        if (ufs_lookup(&fs, "/ofwboot", &ino) &&
            ufs_read_inode_data(&fs, ino, &elf, &elf_sz)) {
            if (sparc_mem && sparc_mem_size > 0)
                memset(sparc_mem, 0, (size_t)sparc_mem_size);
            st = prom_finish_elf_boot(elf, elf_sz, FALSE, FALSE, NULL, 0ULL, 0ULL,
                                      "Booting /ofwboot...\n");
            free(elf);
            return st;
        }

        if (ufs_lookup(&fs, "/boot/loader", &ino) &&
            ufs_read_inode_data(&fs, ino, &elf, &elf_sz)) {
            if (sparc_mem && sparc_mem_size > 0)
                memset(sparc_mem, 0, (size_t)sparc_mem_size);
            of_align_phys_4m = TRUE;
            st = prom_finish_elf_boot(elf, elf_sz, FALSE, FALSE, NULL, 0ULL, 0ULL,
                                      "Booting /boot/loader...\n");
            free(elf);
            return st;
        }

        if (ufs_lookup(&fs, "/platform/sun4u/boot_archive", &ino)) {
            uint8 *arch = NULL;
            uint32 arch_sz = 0;
            if (ufs_read_inode_data(&fs, ino, &arch, &arch_sz) && arch_sz > 0u) {
                t_bool is_cd = ultra5_ide_is_cdrom(ide_unit);
                if (is_cd) {
                    t_uint64 rd_sz_aligned = ((t_uint64)arch_sz + 0x1FFFULL) & ~0x1FFFULL;
                    t_uint64 rd_pa;
                    if (rd_sz_aligned + 0x04000000ULL > sparc_mem_size) {
                        fprintf(stderr, "[OFW] Not enough RAM for UFS boot_archive (%u MB); increase CPU RAM (e.g. 'set cpu 1024m')\n",
                                arch_sz / (1024u * 1024u));
                        free(arch);
                        return SCPE_MEM;
                    }
                    rd_pa = (sparc_mem_size - rd_sz_aligned) & ~0x3FFFFFULL;
                    memset(sparc_mem, 0, (size_t)sparc_mem_size);
                    memcpy(sparc_mem + rd_pa, arch, arch_sz);
                    free(arch);
                    return prom_boot_newboot_archive(sparc_mem + rd_pa, TRUE, "ufs", rd_pa, arch_sz, &fs, NULL);
                } else {
                    /* Installed UFS disk Newboot: keep boot_archive in host memory for OFW bootfs; real root is disk@0,0:a */
                    memset(sparc_mem, 0, (size_t)sparc_mem_size);
                    of_bootfs_host_buf = arch;
                    return prom_boot_newboot_archive(of_bootfs_host_buf, FALSE, "ufs", 0ULL, arch_sz, &fs, NULL);
                }
            }
            free(arch);
        }
    }

    /* Path 2: ISO-9660 (HSFS + Rock Ridge) SPARC Newboot (Solaris 10 U8 / Solaris 11 install media) */
    memset(&bdev, 0, sizeof(bdev));
    bdev.ide_unit = ide_unit;
    if (!vtoc_slice_offset(ide_unit, 0, &bdev.part_off))
        bdev.part_off = 0;
    if (iso_mount_dev(&bdev, &iso)) {
        t_uint64 arch_off = 0;
        uint32 arch_sz = 0;
        t_bool is_dir = FALSE;
        if (iso_lookup_rec(&iso, "/platform/sun4u/boot_archive", &arch_off, &arch_sz, &is_dir, 0) &&
            !is_dir && arch_sz > 0u) {
            t_uint64 rd_sz_aligned = ((t_uint64)arch_sz + 0x1FFFULL) & ~0x1FFFULL;
            t_uint64 rd_pa;
            if (rd_sz_aligned + 0x04000000ULL > sparc_mem_size) {
                fprintf(stderr, "[OFW] Not enough RAM for ISO boot_archive (%u MB); increase CPU RAM (e.g. 'set cpu 1024m')\n",
                        arch_sz / (1024u * 1024u));
                return SCPE_MEM;
            }
            rd_pa = (sparc_mem_size - rd_sz_aligned) & ~0x3FFFFFULL;
            memset(sparc_mem, 0, (size_t)sparc_mem_size);
            if (!boot_dev_read(&iso.dev, arch_off, arch_sz, sparc_mem + rd_pa))
                return SCPE_IOERR;
            return prom_boot_newboot_archive(sparc_mem + rd_pa, TRUE, "hsfs", rd_pa, arch_sz, NULL, &iso);
        }
        if (iso_read_file(&iso, "/boot/loader", &elf, &elf_sz)) {
            if (sparc_mem && sparc_mem_size > 0)
                memset(sparc_mem, 0, (size_t)sparc_mem_size);
            of_align_phys_4m = TRUE;
            st = prom_finish_elf_boot(elf, elf_sz, FALSE, FALSE, NULL, 0ULL, 0ULL,
                                      "Booting BSD ISO loader...\n");
            free(elf);
            return st;
        }
        if (iso_read_file(&iso, "/ofwboot", &elf, &elf_sz)) {
            if (sparc_mem && sparc_mem_size > 0)
                memset(sparc_mem, 0, (size_t)sparc_mem_size);
            of_align_phys_4m = FALSE;
            st = prom_finish_elf_boot(elf, elf_sz, FALSE, FALSE, NULL, 0ULL, 0ULL,
                                      "Booting BSD ISO loader...\n");
            free(elf);
            return st;
        }
        /* Path 3: Direct Linux sparc64 ISO boot (e.g. Debian /install/vmlinux + /install/initrd.gz) */
        if (iso_read_file(&iso, "/install/vmlinux", &elf, &elf_sz)) {
            /* Place initrd at 256 MB (inside 512 MB RAM, well clear of early kernel allocations) */
            t_uint64 rd_off = 0, rd_pa = 0x10000000ULL, rd_sz_aligned = 0;
            uint32 rd_sz = 0;
            t_bool is_dir = FALSE;
            t_bool has_rd = iso_lookup_rec(&iso, "/install/initrd.gz", &rd_off, &rd_sz, &is_dir, 0) &&
                            !is_dir && rd_sz > 0u;
            if (sparc_mem && sparc_mem_size > 0)
                memset(sparc_mem, 0, (size_t)sparc_mem_size);
            st = prom_finish_elf_boot(elf, elf_sz, FALSE, FALSE, NULL, 0ULL, 0ULL,
                                      "Booting Linux /install/vmlinux...\n");
            free(elf);
            if (st != SCPE_OK)
                return st;
            /* Extend identity map past 8 MB to cover the full ~18-24 MB Linux kernel */
            if (sparc_mem_size > 0x00800000ULL) {
                t_uint64 kmap_end = (sparc_mem_size < 0x02800000ULL) ? sparc_mem_size : 0x02800000ULL;
                of_map_add(0x00800000ULL, 0x00800000ULL, kmap_end - 0x00800000ULL, 0x36ULL);
                of_phys_next = kmap_end;
                of_virt_next = kmap_end;
                of_claim_next = kmap_end;
            }
            if (has_rd) {
                t_bool rd_ok = FALSE;
                rd_sz_aligned = ((t_uint64)rd_sz + 0x1FFFULL) & ~0x1FFFULL;
                if (rd_pa + rd_sz_aligned <= sparc_mem_size &&
                    boot_dev_read(&iso.dev, rd_off, rd_sz, sparc_mem + rd_pa)) {
                    rd_ok = TRUE;
                    of_map_add(rd_pa, rd_pa, rd_sz_aligned, 0x36ULL);
                    /*
                     * Linux sparc64 boot protocol (HdrS v0x0301 at entry + 8, i.e. 0x404008):
                     *   +0x00 magic "HdrS", +0x04 version, +0x08 hdrs_ver, +0x0a root_flags,
                     *   +0x0c root_dev (u16), +0x0e ram_flags (u16),
                     *   +0x10 sparc_ramdisk_image (u32), +0x14 sparc_ramdisk_size (u32),
                     *   +0x28 sparc_ramdisk_image64 (u64, checked by modern sparc64 kernels).
                     *
                     * OS QUIRK (Linux sparc64 arch/sparc/mm/init_64.c): Linux expects SILO-style
                     * HdrS ramdisk addresses normalized to KERNBASE (0x400000) and converts them
                     * back via `ramdisk_image = hdr_img - KERNBASE + phys_base`, where phys_base
                     * is the start of /memory 'available' (of_phys_next). Passing raw rd_pa makes
                     * Linux read from rd_pa + (phys_base - 0x400000) (all zeros), so initramfs
                     * unpacks nothing and panics with "Unable to mount root fs".
                     * Keep initrd inside /memory 'available' so Linux memblock reserves it
                     * via pfn_valid() rather than ignoring it as a memory hole.
                     */
                    if (0x404038ULL <= sparc_mem_size &&
                        memcmp(sparc_mem + 0x404008ULL, "HdrS", 4) == 0) {
                        uint8 *hdr = sparc_mem + 0x404008ULL;
                        t_uint64 hdr_img = rd_pa - of_phys_next + 0x00400000ULL;
                        uint32 img32 = (uint32)hdr_img;
                        uint32 sz32 = rd_sz;
                        t_uint64 img64 = hdr_img;
                        int k;
                        hdr[0x10] = (uint8)(img32 >> 24); hdr[0x11] = (uint8)(img32 >> 16);
                        hdr[0x12] = (uint8)(img32 >> 8);  hdr[0x13] = (uint8)img32;
                        hdr[0x14] = (uint8)(sz32 >> 24);  hdr[0x15] = (uint8)(sz32 >> 16);
                        hdr[0x16] = (uint8)(sz32 >> 8);   hdr[0x17] = (uint8)sz32;
                        for (k = 0; k < 8; k++)
                            hdr[0x28 + k] = (uint8)(img64 >> ((7 - k) * 8));
                    }
                    {
                        uint32 rd_start_be[2] = { 0u, (uint32)rd_pa };
                        uint32 rd_end_be[2] = { 0u, (uint32)(rd_pa + rd_sz) };
                        of_set_u32_arr(of_chosen_id, "linux,initrd-start", rd_start_be, 2);
                        of_set_u32_arr(of_chosen_id, "linux,initrd-end", rd_end_be, 2);
                    }
                    sparc_jit_invalidate_phys(rd_pa, rd_sz);
                }
                if (of_trace_enabled())
                    fprintf(stderr, "[OFW] Linux initrd: ok=%d pa=0x%llx sz=%u hdr='%.4s'\n",
                            rd_ok, (unsigned long long)rd_pa, rd_sz,
                            (0x40400CULL <= sparc_mem_size) ? (const char *)(sparc_mem + 0x404008ULL) : "?");
            }
            {
                /*
                 * Linux sparc64 probes sunsu (su@14,3062f8) as ttyS0 before
                 * sunsab (se@14,400000, the OFW stdout console) as ttyS1, so
                 * default to console=ttyS1,9600 for clean serial I/O and IRQs.
                 */
                const char *ba = getenv("SPARC_BOOTARGS");
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
                /* On SBus (Ultra 1/1E/2), Z8530 Channel A (ttya) is ttyS0. */
                of_set_str(of_chosen_id, "bootargs", ba ? ba : "console=ttyS0,9600 ---");
#else
                of_set_str(of_chosen_id, "bootargs", ba ? ba : "console=ttyS1,9600 ---");
#endif
            }
            return SCPE_OK;
        }
    }

    /* Path 4: Sun SPARC a.out bootblock (sectors 1..15 at offset 0x200, e.g. GRUB boot.img) */
    {
        uint8 blk[15 * 512];
        if (ultra5_ide_read_sectors(ide_unit, 1ULL, 15u, blk)) {
            uint32 magic = be32(blk);
            uint32 a_text = be32(blk + 4);
            uint32 a_data = be32(blk + 8);
            uint32 a_bss = be32(blk + 12);
            uint32 a_entry = be32(blk + 20);
            if (magic == 0x01030107u && a_text > 0u && a_text + a_data <= sizeof(blk) - 32u &&
                a_entry >= 0x4000u && (t_uint64)a_entry + a_text + a_data + a_bss <= sparc_mem_size) {
                t_uint64 j;
                of_sram_ih_clear_dyn();
                if (sparc_mem && sparc_mem_size > 0)
                    memset(sparc_mem, 0, (size_t)sparc_mem_size);
                for (j = 0; j < (t_uint64)(a_text + a_data); j++)
                    sparc_phys_write((t_uint64)a_entry + j, 1, blk[32u + j]);
                cpu_dev.reset(&cpu_dev);
                of_sram_reset_runtime();
                of_n_phys_used = 0;
                of_n_virt_used = 0;
                of_phys_limit = 0ULL;
                of_phys_next = 0x00800000ULL;
                of_virt_next = 0x00800000ULL;
                of_claim_next = 0x00800000ULL;
                of_install_tte_range(0ULL, 0ULL, 0x00800000ULL, TRUE, FALSE);
                of_sram_map_write(0u, 0ULL, 0ULL, 0x00800000ULL, 0x36ULL);
                of_sram_map_write(1u, 0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, 0x0EULL);
                of_install_tte_range(0xF0000000ULL, U5_PHYS_PROM, 0x00080000ULL, TRUE, TRUE);
#if SPARC_MACH_BUS == SPARC_BUS_SABRE || SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
                of_sram_map_write(2u, U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE, 0x2000ULL, 0x0EULL);
                of_install_tte_range(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE, 0x2000ULL, FALSE, TRUE);
#elif SPARC_MACH_BUS == SPARC_BUS_SBUS
                of_sram_map_write(2u, U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + 0xF1200000ULL, 0x2000ULL, 0x0EULL);
                of_install_tte_range(U5_OFW_EEPROM_VA, U5_PHYS_PCI_MEM + 0xF1200000ULL, 0x2000ULL, FALSE, TRUE);
                of_sram_map_write(3u, U5_OFW_EEPROM_VA + 0x2000ULL, U5_PHYS_PCI_MEM + 0xF1900000ULL, 0x2000ULL, 0x0EULL);
                of_install_tte_range(U5_OFW_EEPROM_VA + 0x2000ULL, U5_PHYS_PCI_MEM + 0xF1900000ULL, 0x2000ULL, FALSE, TRUE);
                of_sram_map_write(4u, U5_OFW_EEPROM_VA + 0x4000ULL, U5_PHYS_SABRE_PBM, 0x6000ULL, 0x0EULL);
                of_install_tte_range(U5_OFW_EEPROM_VA + 0x4000ULL, U5_PHYS_SABRE_PBM, 0x6000ULL, FALSE, TRUE);
#endif
                of_sram_refresh_board_header();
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
                sparc_set_reg(&sparc_cpu, 8, 0);
                sparc_set_reg(&sparc_cpu, 9, 0);
                sparc_set_reg(&sparc_cpu, 10, 0);
                sparc_set_reg(&sparc_cpu, 11, 0);
                sparc_set_reg(&sparc_cpu, 12, 0xF0002000ULL); /* %o4 = cif_entry */
                sparc_set_reg(&sparc_cpu, 14, 0x000FE000ULL - 2047ULL);
                sparc_cpu.pc = (t_uint64)a_entry;
                sparc_cpu.npc = (t_uint64)a_entry + 4ULL;
                prom_puts("Booting Sun a.out bootblock...\n");
                return SCPE_OK;
            }
        }
    }

    return SCPE_FMT;
}

/* ==================== CIF Service Dispatcher ==================== */
static t_bool of_copy_to_guest(SPARC_CPU *cpu, t_uint64 dst_va, const uint8 *src, uint32 len)
{
    uint32 off = 0;
    while (off < len) {
        t_uint64 cur_va = dst_va + off;
        uint32 page_rem = 0x2000u - (uint32)(cur_va & 0x1FFFULL);
        uint32 chunk = (len - off < page_rem) ? (len - off) : page_rem;
        t_uint64 pa = 0;
        if (of_map_lookup(cur_va, &pa, NULL, NULL) && sparc_mem != NULL && pa + chunk <= sparc_mem_size) {
            memcpy(sparc_mem + pa, src + off, chunk);
            sparc_jit_invalidate_phys(pa, chunk);
        } else {
            uint32 j;
            for (j = 0; j < chunk; j++) {
                if (!sparc_asi_store(cpu, cur_va + j, ASI_P, 1, src[off + j]))
                    return FALSE;
            }
        }
        off += chunk;
    }
    return TRUE;
}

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
static uint8 of_trans_buf[32768];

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
    /*
     * Only round of_phys_next up to 4 MB for FreeBSD /boot/loader so
     * pmap_bootstrap TSB allocation starts 4 MB-aligned. Solaris 8/9 ufsboot
     * allocates pages immediately above of_phys_next, and hiding the rounded-up
     * gap from /memory 'available' causes boot_alloc() to panic with
     * "boot_alloc: pp is NULL or free".
     */
    t_uint64 phys_lo_end = of_align_phys_4m
        ? ((of_phys_next + 0x3FFFFFULL) & ~0x3FFFFFULL)
        : of_phys_next;
    r[0].start = 0ULL;
    r[0].end = sparc_mem_size;
    nr = of_subtract_range(r, nr, 128, 0ULL, phys_lo_end);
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
    uint32 cnt = of_sram_map_count();
    for (i = 0; i < cnt; i++) {
        t_uint64 mva, msz, s, e;
        if (!of_sram_map_read(i, &mva, NULL, &msz, NULL)) continue;
        s = mva;
        e = (s + msz < s) ? 0xFFFFFFFFFFFFE000ULL : (s + msz);
        nr = of_subtract_range(r, nr, 256, s, e);
    }
    for (i = 0; i < of_n_virt_used; i++)
        nr = of_subtract_range(r, nr, 256, of_virt_used[i].start, of_virt_used[i].end);
    return of_encode_ranges(r, nr, of_vmem_avail_buf, sizeof(of_vmem_avail_buf));
}

static uint32 of_build_translations(void)
{
    typedef struct { t_uint64 va, pa, size, mode; } TRANS_ENT;
    TRANS_ENT ents[OF_MAX_MAPS];
    uint32 off = 0, i, n = 0, cnt = of_sram_map_count();
    for (i = 0; i < cnt; i++) {
        if (of_sram_map_read(i, &ents[n].va, &ents[n].pa, &ents[n].size, &ents[n].mode))
            n++;
    }
    /* Sort translations by virtual address (IEEE 1275 / OBP convention) */
    for (i = 1; i < n; i++) {
        TRANS_ENT key = ents[i];
        uint32 j = i;
        while (j > 0 && ents[j - 1].va > key.va) {
            ents[j] = ents[j - 1];
            j--;
        }
        ents[j] = key;
    }
    for (i = 0; i < n && off + 24u <= sizeof(of_trans_buf); i++) {
        t_uint64 sb = 0ULL, tte;
        t_uint64 vals[3];
        int k;
        if (ents[i].size >= 0x400000ULL && ((ents[i].va | ents[i].pa) & 0x3FFFFFULL) == 0)
            sb = 3ULL;
        else if (ents[i].size >= 0x80000ULL && ((ents[i].va | ents[i].pa) & 0x7FFFFULL) == 0)
            sb = 2ULL;
        else if (ents[i].size >= 0x10000ULL && ((ents[i].va | ents[i].pa) & 0xFFFFULL) == 0)
            sb = 1ULL;
        tte = (1ULL << 63) | (sb << 61) |
              (ents[i].pa & 0x000001FFFFFFE000ULL) |
              (ents[i].mode & 0x3FFULL);
        vals[0] = ents[i].va;
        vals[1] = ents[i].size;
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

static void of_demap_tlb_overlap(SPARC_TLB_ENTRY *tlb, uint32 skip_idx, t_uint64 va, t_uint64 tte)
{
    uint32 sz_bits = (uint32)((tte >> 61) & 3u);
    t_uint64 mask = (sz_bits == 3u) ? 0x3FFFFFULL :
                    (sz_bits == 2u) ? 0x7FFFFULL :
                    (sz_bits == 1u) ? 0xFFFFULL : 0x1FFFULL;
    t_uint64 base = va & ~mask;
    t_uint64 end = base + mask;
    uint32 i;
    for (i = 0; i < SPARC_TLB_ENTRIES; i++) {
        t_uint64 emask, ebase, eend;
        uint32 esz;
        if (i == skip_idx || !tlb[i].valid || !(tlb[i].data & (1ULL << 63)))
            continue;
        esz = (uint32)((tlb[i].data >> 61) & 3u);
        emask = (esz == 3u) ? 0x3FFFFFULL :
                (esz == 2u) ? 0x7FFFFULL :
                (esz == 1u) ? 0xFFFFULL : 0x1FFFULL;
        ebase = tlb[i].tag & ~emask;
        eend = ebase + emask;
        if (!(eend < base || ebase > end))
            tlb[i].valid = FALSE;
    }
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

    of_ensure_initialized();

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
    } else if (strcmp(svc, "test-method") == 0) {
        char ms[64];
        ms[0] = '\0';
        read_guest_str(a[1], ms, sizeof(ms));
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] test-method(0x%x, '%s') -> 0\n", (uint32)a[0], ms);
        sparc_asi_store(cpu, ret_va, ASI_P, 8, 0);
    } else if (strcmp(svc, "set-symbol-lookup") == 0) {
        /* Optional kernel debugger symbol callback; no-op in PROM */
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
        OF_IHANDLE ih;
        t_uint64 ph = of_find_ihandle((uint32)a[0], NULL, &ih) ? ih.phandle : (t_uint64)-1LL;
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
        OF_IHANDLE ih;
        OF_NODE *n = of_find_ihandle((uint32)a[0], NULL, &ih) ? of_find_by_phandle(ih.phandle) : NULL;
        t_int64 res = -1;
        if (n) {
            char pbuf[256];
            const char *pstr = n->path;
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
            if (n->phandle == of_stdout_ph) {
                snprintf(pbuf, sizeof(pbuf), "%s:a", n->path);
                pstr = pbuf;
            }
#else
            (void)pbuf;
#endif
            uint32 plen = (uint32)strlen(pstr) + 1u;
            uint32 cpy = (plen < (uint32)a[2]) ? plen : (uint32)a[2];
            uint32 j;
            for (j = 0; j < cpy; j++) {
                if (!sparc_asi_store(cpu, a[1] + j, ASI_P, 1, (uint8)pstr[j]))
                    return;
            }
            res = (t_int64)(plen - 1u);
            if (of_trace_enabled())
                fprintf(stderr, "[OFW] instance-to-path(0x%x) -> '%s' (%lld)\n",
                        (uint32)a[0], pstr, (long long)res);
        } else if (of_trace_enabled()) {
            fprintf(stderr, "[OFW] instance-to-path(0x%x) -> '?' (%lld)\n",
                    (uint32)a[0], (long long)res);
        }
        sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)res);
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
            (n->phandle == of_mem_ph || n->phandle == of_vmem_ph || n->phandle == of_rd_ph ||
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
            (n->phandle == of_mem_ph || n->phandle == of_vmem_ph || n->phandle == of_rd_ph ||
             strcmp(n->path, "/") == 0 || strcmp(n->path, "/openprom") == 0 ||
             strcmp(n->path, "/chosen") == 0 || strncmp(n->path, "/pci", 4) == 0))
            fprintf(stderr, "[OFW] getprop('%s', '%s', buflen=%llu) -> %lld\n",
                    n->path, pname, (unsigned long long)a[3], (long long)res);
    } else if (strcmp(svc, "nextprop") == 0) {
        OF_NODE *n = of_find_by_phandle((uint32)a[0]);
        char prev[32];
        t_int64 res = -1;
        prev[0] = '\0';
        if (n && (a[1] == 0 || read_guest_str(a[1], prev, sizeof(prev)))) {
            const char *next_name = NULL;
            if (prev[0] == '\0') {
                if (n->nprops > 0)
                    next_name = n->props[0].name;
                else
                    res = 0;
            } else {
                for (i = 0; i < n->nprops; i++) {
                    if (strcmp(n->props[i].name, prev) == 0) {
                        if (i + 1 < n->nprops)
                            next_name = n->props[i + 1].name;
                        else
                            res = 0;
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
                    if (!of_sram_ih_read(i, NULL)) {
                        char *colon = strchr(path, ':');
                        int slice = (colon && colon[1] >= 'a' && colon[1] <= 'h') ? (colon[1] - 'a') : 0;
                        t_bool is_rd = (of_rd_ph != 0u && n->phandle == of_rd_ph);
                        int ide_unit = is_rd ? -1 :
                                       (n->phandle == of_cd_ph && (strstr(path, "cdrom") || strstr(path, "@6,0"))) ? 2 :
                                       (n->phandle == of_disk_ph) ? 0 : -1;
                        t_uint64 part_off = 0ULL;
                        if (ide_unit >= 0)
                            vtoc_slice_offset(ide_unit, slice, &part_off);
                        of_sram_ih_write(i, TRUE, n->phandle, ide_unit, is_rd, 0ULL, part_off);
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
        uint32 idx = 0;
        if (of_find_ihandle((uint32)a[0], &idx, NULL) && idx >= OF_IH_DYN_START)
            of_sram_ih_write(idx, FALSE, 0u, -1, FALSE, 0ULL, 0ULL);
    } else if (strcmp(svc, "seek") == 0) {
        uint32 idx = 0;
        if (of_find_ihandle((uint32)a[0], &idx, NULL)) {
            of_sram_ih_set_seek(idx, (a[1] << 32) | (a[2] & 0xFFFFFFFFULL));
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
            uint32 idx = 0;
            OF_IHANDLE ih;
            t_bool valid = of_find_ihandle((uint32)a[0], &idx, &ih);
            t_int64 res = -1;
            if (valid && ih.is_ramdisk && sparc_mem != NULL && of_rd_pa + of_rd_size <= sparc_mem_size) {
                uint32 len = (uint32)a[2];
                if (ih.seek_pos >= of_rd_size) {
                    res = 0;
                } else {
                    t_uint64 avail = of_rd_size - ih.seek_pos;
                    uint32 actual = ((t_uint64)len > avail) ? (uint32)avail : len;
                    if (!of_copy_to_guest(cpu, a[1], sparc_mem + of_rd_pa + ih.seek_pos, actual))
                        return;
                    of_sram_ih_set_seek(idx, ih.seek_pos + actual);
                    res = (t_int64)actual;
                }
            } else if (valid && ih.ide_unit >= 0) {
                uint32 len = (uint32)a[2];
                uint8 *tmp = (uint8 *)malloc(len);
                if (tmp && ufs_read_bytes(ih.ide_unit, ih.part_offset, ih.seek_pos, len, tmp)) {
                    if (!of_copy_to_guest(cpu, a[1], tmp, len)) {
                        free(tmp);
                        return;
                    }
                    of_sram_ih_set_seek(idx, ih.seek_pos + len);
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
        t_uint64 old_cb = ultra5_prom_read_u64(OF_SRAM_CALLBACK);
        ultra5_prom_patch_u64(OF_SRAM_CALLBACK, a[0]);
        if (nrets >= 1)
            sparc_asi_store(cpu, ret_va, ASI_P, 8, old_cb);
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] set-callback(0x%llx) -> old=0x%llx\n",
                    (unsigned long long)a[0], (unsigned long long)old_cb);
    } else if (strcmp(svc, "milliseconds") == 0) {
        t_uint64 tick_val = cpu->tick & ~(1ULL << 63);
        sparc_asi_store(cpu, ret_va, ASI_P, 8, tick_val / ((t_uint64)SPARC_MACH_CLOCK_HZ / 1000ULL));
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
            if ((uint32)(n - of_nodes) < 64u) {
                of_dirty_mask |= (1ULL << (uint32)(n - of_nodes));
                ultra5_prom_patch_u64(0x2028u, of_dirty_mask);
            }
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
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] release(va=0x%llx, sz=0x%llx)\n",
                    (unsigned long long)a[0], (unsigned long long)a[1]);
        if (a[1] > 0ULL) {
            of_map_remove(a[0], a[1]);
            of_virt_release(a[0], a[1]);
        }
    } else if (strcmp(svc, "interpret") == 0) {
        char cmd[1024];
        if (nrets >= 1)
            sparc_asi_store(cpu, ret_va, ASI_P, 8, 0);
        if (read_guest_str(a[0], cmd, sizeof(cmd))) {
            if (of_trace_enabled())
                fprintf(stderr, "[OFW] interpret('%s', nargs=%llu, nrets=%llu, a1=0x%llx)\n",
                        cmd, (unsigned long long)nargs, (unsigned long long)nrets, (unsigned long long)a[1]);
            /*
             * OS QUIRK (Solaris 10/11 sun4u): kmem64_init() uses OFW CIF interpret to install
             * a Forth va>tte-data hook mapping [kmem64-base, kmem64-end) via kmem64-pagemask
             * and kmem64-template before the kernel takes over the trap table. Without parsing
             * these constants, PROM DMMU miss handling fails on the first kmem64 access.
             */
            if (strstr(cmd, "kmem64-base") && strstr(cmd, "kmem64-end") &&
                strstr(cmd, "kmem64-pagemask") && strstr(cmd, "kmem64-template")) {
                unsigned long long kbase = 0, kend = 0, kmask = 0, ktmpl = 0;
                const char *p = strstr(cmd, "h# ");
                if (p && sscanf(p, "h# %llx constant kmem64-base h# %llx constant kmem64-end h# %llx constant kmem64-pagemask h# %llx constant kmem64-template",
                                &kbase, &kend, &kmask, &ktmpl) == 4) {
                    /* Write directly to scratch SRAM (single source of truth). */
                    ultra5_prom_patch_u64(OF_SRAM_KMEM64_BASE, (t_uint64)kbase);
                    ultra5_prom_patch_u64(OF_SRAM_KMEM64_END,  (t_uint64)kend);
                    ultra5_prom_patch_u64(OF_SRAM_KMEM64_MASK, (t_uint64)kmask);
                    ultra5_prom_patch_u64(OF_SRAM_KMEM64_TMPL, (t_uint64)ktmpl);
                    if (of_trace_enabled())
                        fprintf(stderr, "[OFW] kmem64 hook installed: [0x%llx..0x%llx) mask=0x%llx tmpl=0x%llx\n",
                                kbase, kend, kmask, ktmpl);
                }
            } else if (strncmp(cmd, "dir host:", 9) == 0 || strncmp(cmd, "ls host:", 8) == 0) {
                const char *sub = (cmd[0] == 'd') ? (cmd + 9) : (cmd + 8);
                t_stat rst = sparc_hostfs_list_dir(sub, hfs_emit_line);
                if (rst != SCPE_OK)
                    prom_puts("HOSTFS: dir failed\n");
            } else if (strncmp(cmd, "boot host:", 10) == 0 || strncmp(cmd, "load host:", 10) == 0) {
                t_bool go = (cmd[0] == 'b');
                if (ultra5_prom_boot_host(cmd + 10, go) != SCPE_OK && nrets >= 1)
                    sparc_asi_store(cpu, ret_va, ASI_P, 8, (t_uint64)-1LL);
            } else if (strcmp(cmd, "my-self") == 0) {
                /*
                 * IEEE 1275 Forth words used by NetBSD/sparc64 ofwboot to query
                 * the opened boot device's unit address (target, lun) for
                 * BTINFO_BOOTDEV_UNIT; without these, NetBSD fails to match
                 * booted_device and prompts "root device:".
                 */
                t_uint64 myself = ultra5_prom_read_u64(OF_SRAM_MYSELF);
                if (nrets >= 2)
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, myself);
            } else if (strcmp(cmd, "to my-self") == 0) {
                if (nargs >= 2)
                    ultra5_prom_patch_u64(OF_SRAM_MYSELF, a[1]);
            } else if (strcmp(cmd, "depth") == 0) {
                if (nrets >= 2)
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, 0ULL);
            } else if (strcmp(cmd, "my-unit depth") == 0) {
                OF_IHANDLE ih;
                t_uint64 myself = ultra5_prom_read_u64(OF_SRAM_MYSELF);
                t_uint64 target = 0ULL, lun = 0ULL;
                if (of_find_ihandle((uint32)myself, NULL, &ih) && ih.ide_unit >= 0)
                    target = (t_uint64)ih.ide_unit;
                if (nrets >= 2) sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, 2ULL);
                if (nrets >= 3) sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, target);
                if (nrets >= 4) sparc_asi_store(cpu, ret_va + 24, ASI_P, 8, lun);
            }
        }
    } else if (strcmp(svc, "SUNW,set-trap-table") == 0) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] SUNW,set-trap-table(0x%llx) tl=%u tt1=0x%x tpc1=0x%llx\n",
                    (unsigned long long)a[0], cpu->tl, cpu->tt[1], (unsigned long long)cpu->tpc[1]);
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
            /*
             * Guard catch-result write against nrets == 0: OpenBSD 8.0 sparc64
             * calls OF_call_method("map", ..., nrets=0) with its stack-protector
             * canary immediately after the CIF args array, so an unconditional
             * store to ret_va zeroes the canary and triggers __stack_smash_handler.
             */
            if (nrets >= 1)
                sparc_asi_store(cpu, ret_va, ASI_P, 8, 0); /* catch = 0 */
            if (strcmp(mname, "block-size") == 0) {
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, 512);
            } else if (strcmp(mname, "translate") == 0) {
                t_uint64 pa = 0, mode = 0x36ULL, sz_bits = 0ULL;
                t_bool ok = of_map_lookup(a[2], &pa, &mode, &sz_bits);
                if (!ok) {
                    t_uint64 kbase = ultra5_prom_read_u64(OF_SRAM_KMEM64_BASE);
                    t_uint64 kend  = ultra5_prom_read_u64(OF_SRAM_KMEM64_END);
                    if (kend > kbase && a[2] >= kbase && a[2] < kend) {
                        t_uint64 kmask = ultra5_prom_read_u64(OF_SRAM_KMEM64_MASK);
                        t_uint64 ktmpl = ultra5_prom_read_u64(OF_SRAM_KMEM64_TMPL);
                        t_uint64 tte = ((a[2] & kmask) - kbase) + ktmpl;
                        pa = (tte & 0x000001FFFFFFE000ULL) | (a[2] & ~kmask);
                        mode = tte & 0x3FFULL;
                        sz_bits = (tte >> 61) & 3ULL;
                        ok = TRUE;
                    }
                }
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
                    /*
                     * IEEE 1275 / Solaris 10+: MMU claim removes [va, va+sz) from
                     * /virtual-memory 'available' even when not mapped via MMU 'map'
                     * (e.g. kmem64 mapped via Forth va>tte-data hook). Without this,
                     * Solaris startup_modules()/size_virtalloc() under-allocates
                     * nucleus_hblk8 and panics with "no nucleus hblk8 to allocate".
                     */
                    of_virt_record_used(va, sz);
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, va);
                }
            } else if (strcmp(mname, "SUNW,itlb-load") == 0) {
                uint32 slot = (uint32)(a[4] & 0x3FULL);
                of_demap_tlb_overlap(cpu->itlb, slot, a[2], a[3]);
                cpu->immu.tag_access = a[2] & ~0x1FFFULL;
                sparc_asi_store(cpu, (t_uint64)slot << 3, ASI_ITLB_DATA_ACCESS, 8, a[3]);
            } else if (strcmp(mname, "SUNW,dtlb-load") == 0) {
                uint32 slot = (uint32)(a[4] & 0x3FULL);
                of_demap_tlb_overlap(cpu->dtlb, slot, a[2], a[3]);
                cpu->dmmu.tag_access = a[2] & ~0x1FFFULL;
                sparc_asi_store(cpu, (t_uint64)slot << 3, ASI_DTLB_DATA_ACCESS, 8, a[3]);
            } else if (strcmp(mname, "SUNW,retain") == 0) {
                t_uint64 align = a[2], sz = a[3];
                t_uint64 pa = of_phys_alloc(sz, align);
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, pa >> 32);
                sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, pa & 0xFFFFFFFFULL);
            } else if (strcmp(mname, "release") == 0) {
                if ((uint32)a[1] == OF_IH_MMU && nargs >= 4 && a[2] > 0ULL) {
                    of_map_remove(a[3], a[2]);
                    of_virt_release(a[3], a[2]);
                }
            } else if (strcmp(mname, "open-file") == 0 && (uint32)a[1] == OF_IH_BOOTFS) {
                /* IEEE 1275 reversed stack: len(a[2]), addr(a[3]) -> catch, flag, fd */
                uint32 plen = (uint32)a[2];
                char fpath[256];
                uint32 j;
                int fd = 0;
                if (plen >= sizeof(fpath)) plen = (uint32)sizeof(fpath) - 1u;
                for (j = 0; j < plen; j++) {
                    t_uint64 ch = 0;
                    if (!sparc_asi_load(cpu, a[3] + j, ASI_P, 1, &ch))
                        return;
                    fpath[j] = (char)ch;
                }
                fpath[plen] = '\0';
                fd = of_bootfs_open(fpath);
                if (of_trace_enabled())
                    fprintf(stderr, "[OFW]   open-file('%s') -> fd=%d\n", fpath, fd);
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, (fd > 0) ? (t_uint64)-1LL : 0ULL);
                if (nrets >= 3)
                    sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, (t_uint64)fd);
            } else if (strcmp(mname, "close-file") == 0 && (uint32)a[1] == OF_IH_BOOTFS) {
                int fd = (int)a[2];
                if (fd >= 1 && fd <= OF_MAX_BOOTFDS && of_bootfds[fd - 1].used) {
                    free(of_bootfds[fd - 1].data);
                    of_bootfds[fd - 1].data = NULL;
                    of_bootfds[fd - 1].used = FALSE;
                    of_bootfds[fd - 1].size = 0;
                    of_bootfds[fd - 1].pos = 0;
                }
            } else if (strcmp(mname, "size-file") == 0 && (uint32)a[1] == OF_IH_BOOTFS) {
                int fd = (int)a[2];
                t_uint64 sz = (fd >= 1 && fd <= OF_MAX_BOOTFDS && of_bootfds[fd - 1].used)
                    ? (t_uint64)of_bootfds[fd - 1].size : (t_uint64)-1LL;
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, sz);
            } else if (strcmp(mname, "cinfo-file") == 0 && (uint32)a[1] == OF_IH_BOOTFS) {
                /* Forth: ( fd -- bsize fsize comp? ) -> catch=0, comp?=0, fsize, bsize=8192 */
                int fd = (int)a[2];
                t_uint64 fsz = (fd >= 1 && fd <= OF_MAX_BOOTFDS && of_bootfds[fd - 1].used)
                    ? (t_uint64)of_bootfds[fd - 1].size : 0ULL;
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, 0ULL);      /* is_compressed = 0 */
                if (nrets >= 3)
                    sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, fsz);  /* uncompressed file size */
                if (nrets >= 4)
                    sparc_asi_store(cpu, ret_va + 24, ASI_P, 8, 8192ULL); /* block size */
            } else if (strcmp(mname, "seek-file") == 0 && (uint32)a[1] == OF_IH_BOOTFS) {
                /* IEEE 1275 reversed stack: fd(a[2]), off(a[3]) -> catch, flag(-1=ok), pos */
                int fd = (int)a[2];
                t_uint64 off = (nargs >= 5) ? ((a[3] << 32) | (a[4] & 0xFFFFFFFFULL)) : a[3];
                if (fd >= 1 && fd <= OF_MAX_BOOTFDS && of_bootfds[fd - 1].used && off <= of_bootfds[fd - 1].size) {
                    of_bootfds[fd - 1].pos = off;
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, (t_uint64)-1LL);
                    if (nrets >= 3)
                        sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, off);
                } else {
                    sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, 0ULL);
                    if (nrets >= 3)
                        sparc_asi_store(cpu, ret_va + 16, ASI_P, 8, (t_uint64)-1LL);
                }
            } else if (strcmp(mname, "read-file") == 0 && (uint32)a[1] == OF_IH_BOOTFS) {
                /* IEEE 1275 reversed stack: fd(a[2]), len(a[3]), addr(a[4]) */
                int fd = (int)a[2];
                uint32 len = (uint32)a[3];
                t_uint64 dst = a[4];
                t_int64 res = -1;
                if (fd >= 1 && fd <= OF_MAX_BOOTFDS && of_bootfds[fd - 1].used) {
                    OF_BOOTFS_FD *f = &of_bootfds[fd - 1];
                    if (f->pos >= f->size) {
                        res = 0;
                    } else {
                        t_uint64 avail = f->size - f->pos;
                        uint32 actual = ((t_uint64)len > avail) ? (uint32)avail : len;
                        if (!of_copy_to_guest(cpu, dst, f->data + f->pos, actual))
                            return;
                        f->pos += actual;
                        res = (t_int64)actual;
                    }
                }
                sparc_asi_store(cpu, ret_va + 8, ASI_P, 8, (t_uint64)res);
            } else if (of_unknown_log_cnt < 16) {
                of_unknown_log_cnt++;
                fprintf(stderr, "[OFW] unhandled call-method '%s' (nargs=%llu)\n",
                        mname, (unsigned long long)nargs);
            }
            if (of_trace_enabled() && strcmp(mname, "translate") != 0) {
                t_uint64 r0 = 0, r1 = 0, r2 = 0;
                if (nrets >= 1) sparc_asi_load(cpu, ret_va, ASI_P, 8, &r0);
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
        if (strncmp(bspec, "host:", 5) == 0) {
            if (ultra5_prom_boot_host(bspec + 5, TRUE) == SCPE_OK) {
                const char *sp = strchr(bspec, ' ');
                of_set_str(of_chosen_id, "bootargs", (sp && sp[1]) ? (sp + 1) : "");
                return;
            }
            sparc_halt_req = TRUE;
        } else {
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
        }
    } else if (strcmp(svc, "SUNW,power-off") == 0 || strcmp(svc, "exit") == 0 || strcmp(svc, "enter") == 0) {
        if (of_trace_enabled())
            fprintf(stderr, "[OFW] %s() o7=0x%llx i7=0x%llx sp=0x%llx fp=0x%llx\n",
                    svc, (unsigned long long)sparc_get_reg(cpu, 15),
                    (unsigned long long)sparc_get_reg(cpu, 31),
                    (unsigned long long)sparc_get_reg(cpu, 14),
                    (unsigned long long)sparc_get_reg(cpu, 30));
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
        of_ensure_initialized();
        prom_puts("\n" SPARC_MACH_BANNER " Clean-Room Open Firmware\n");
        prom_puts("ok ");
        break;
    case 1: /* CIF entry */
        handle_cif(cpu);
        break;
    case 2: /* Halt / exit */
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
