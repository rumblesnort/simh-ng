/* sparc_jit.c: Optional ARM64 basic-block JIT for SPARC v9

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
     [SPARCV9] The SPARC Architecture Manual, Version 9 (SPARC International, 1994)
     [US2I]    UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
*/

#include "sparc_jit.h"

#if SPARC_HAS_ARM64_JIT

#include <stddef.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if SPARC_OS_APPLE
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#elif SPARC_HAS_PTHREAD
#include <pthread.h>
#endif

#if SPARC_JIT_USE_MEMFD
#include <fcntl.h>
#include <sys/syscall.h>
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#endif

typedef char sparc_utlb_sz_check[(sizeof(SPARC_UTLB_ENTRY) == 32) ? 1 : -1];
typedef char sparc_utlb_dbits_check[(SPARC_UTLB_D_BITS >= 1u && SPARC_UTLB_D_BITS <= 16u) ? 1 : -1];

/*
 * ARM64 register conventions for SPARC JIT blocks:
 *   x0        : entry arg (SPARC_CPU *cpu) -> moved to x19; return value (insns)
 *   x9..x15   : caller-saved temporaries
 *   x19       : pinned SPARC_CPU *cpu
 *   x20..x26  : up to 7 hot guest regs (1..31, or globals 1..7 if block has SAVE/RESTORE)
 *   x27       : pinned &cpu->regwin[(cwp + 1) & 7][0] (%o0..%o7 base)
 *   x28       : pinned &cpu->regwin[cwp & 7][0] (%i0..%i7, %l0..%l7 base)
 *   x29, x30  : FP, LR
 */
#define A64_X0   0u
#define A64_X9   9u
#define A64_X10  10u
#define A64_X11  11u
#define A64_X12  12u
#define A64_X13  13u
#define A64_X14  14u
#define A64_X15  15u
#define A64_X19  19u
#define A64_X27  27u
#define A64_X28  28u
#define A64_XZR  31u

#define A64_COND_EQ 0u
#define A64_COND_NE 1u
#define A64_COND_CS 2u
#define A64_COND_CC 3u
#define A64_COND_MI 4u
#define A64_COND_PL 5u
#define A64_COND_VS 6u
#define A64_COND_VC 7u
#define A64_COND_HI 8u
#define A64_COND_LS 9u
#define A64_COND_GE 10u
#define A64_COND_LT 11u
#define A64_COND_GT 12u
#define A64_COND_LE 13u

#define JIT_BITMAP_PAGES (SPARC_MAXMEMSIZE / SPARC_PAGE_SIZE) /* 1024 MB / 8 KB = 131072 pages */
#define JIT_BITMAP_WORDS (JIT_BITMAP_PAGES / 64u)

typedef uint32 (*sparc_jit_fn)(SPARC_CPU *cpu);

typedef struct SPARC_JIT_SLOT {
    t_uint64     vpage;
    t_uint64     ppage;
    t_uint64     start_pc;
    uint32       gen;
    uint16       ctx_key;
    uint8        win_key;
    uint8        code_bytes; /* compiled guest range length (max 128 bytes) */
    uint16       hits;
    uint8        is_pure_poll; /* store-free, window-stable, no-CALL block */
    uint8        pad2;
    sparc_jit_fn fn;
    t_uint64     chain_pc;
    struct SPARC_JIT_SLOT *chain_slot;
} SPARC_JIT_SLOT;

struct SPARC_JIT_STATE {
    uint8          *arena;
    uint8          *arena_rw;
#if SPARC_JIT_USE_MEMFD
    int             memfd;
    t_bool          using_memfd;
#endif
    uint32          arena_used;
    uint32          gen;
    SPARC_JIT_SLOT  cache[SPARC_JIT_CACHE_SIZE];
    t_uint64        stat_compiled;
    t_uint64        stat_exec;
    t_uint64        stat_insns;
    t_uint64        stat_invals;
    t_uint64        stat_arena_resets;
};

/* Shared atomic page-presence bitmap for SMC and async DMA coherency. */
static t_uint64 jit_code_bitmap[JIT_BITMAP_WORDS];

#if SPARC_HAS_PTHREAD
static pthread_mutex_t jit_bitmap_lock = PTHREAD_MUTEX_INITIALIZER;
#define JIT_BITMAP_LOCK()   pthread_mutex_lock(&jit_bitmap_lock)
#define JIT_BITMAP_UNLOCK() pthread_mutex_unlock(&jit_bitmap_lock)
#else
#define JIT_BITMAP_LOCK()   do {} while (0)
#define JIT_BITMAP_UNLOCK() do {} while (0)
#endif

static void jit_write_begin(struct SPARC_JIT_STATE *st, void *rx_start, size_t len)
{
#if SPARC_OS_APPLE
    (void)st;
    (void)rx_start;
    (void)len;
    pthread_jit_write_protect_np(0);
#elif SPARC_OS_LINUX
#if SPARC_JIT_USE_MEMFD
    if (st->using_memfd) {
        (void)rx_start;
        (void)len;
        return; /* Write directly via st->arena_rw alias; zero mprotect() syscalls! */
    }
#else
    (void)st;
#endif
    uintptr_t ps = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a0 = (uintptr_t)rx_start & ~(ps - 1u);
    uintptr_t a1 = ((uintptr_t)rx_start + len + ps - 1u) & ~(ps - 1u);
    mprotect((void *)a0, (size_t)(a1 - a0), PROT_READ | PROT_WRITE);
#endif
}

static void jit_write_end(struct SPARC_JIT_STATE *st, void *rx_start, size_t len)
{
#if SPARC_OS_APPLE
    (void)st;
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(rx_start, len);
#elif SPARC_OS_LINUX
#if SPARC_JIT_USE_MEMFD
    if (st->using_memfd) {
        __builtin___clear_cache((char *)rx_start, (char *)rx_start + len);
        return;
    }
#else
    (void)st;
#endif
    uintptr_t ps = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a0 = (uintptr_t)rx_start & ~(ps - 1u);
    uintptr_t a1 = ((uintptr_t)rx_start + len + ps - 1u) & ~(ps - 1u);
    mprotect((void *)a0, (size_t)(a1 - a0), PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)rx_start, (char *)rx_start + len);
#endif
}

static void jit_clear_bitmap_all(void)
{
    uint32 i;
    JIT_BITMAP_LOCK();
    for (i = 0; i < JIT_BITMAP_WORDS; i++)
        __atomic_store_n(&jit_code_bitmap[i], 0ULL, __ATOMIC_RELEASE);
    JIT_BITMAP_UNLOCK();
}

void sparc_jit_init(SPARC_CPU *cpu)
{
    struct SPARC_JIT_STATE *st;
    if (cpu == NULL)
        return;
    if (cpu->jit == NULL) {
        cpu->jit = (struct SPARC_JIT_STATE *)calloc(1, sizeof(struct SPARC_JIT_STATE));
        if (cpu->jit == NULL)
            return;
#if SPARC_JIT_USE_MEMFD
        cpu->jit->memfd = -1;
#endif
    }
    st = cpu->jit;
    if (st->arena == NULL) {
#if SPARC_OS_APPLE
        st->arena = (uint8 *)mmap(NULL, SPARC_JIT_CODE_SIZE,
                                  PROT_READ | PROT_WRITE | PROT_EXEC,
                                  MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        st->arena_rw = st->arena;
#elif SPARC_OS_LINUX
#if SPARC_JIT_USE_MEMFD && defined(__NR_memfd_create)
        {
            int fd = (int)syscall(__NR_memfd_create, "sparc_jit", MFD_CLOEXEC);
            if (fd >= 0 && ftruncate(fd, (off_t)SPARC_JIT_CODE_SIZE) == 0) {
                uint8 *rw = (uint8 *)mmap(NULL, SPARC_JIT_CODE_SIZE,
                                          PROT_READ | PROT_WRITE,
                                          MAP_SHARED, fd, 0);
                uint8 *rx = (uint8 *)mmap(NULL, SPARC_JIT_CODE_SIZE,
                                          PROT_READ | PROT_EXEC,
                                          MAP_SHARED, fd, 0);
                if (rw != MAP_FAILED && rx != MAP_FAILED) {
                    st->memfd = fd;
                    st->arena_rw = rw;
                    st->arena = rx;
                    st->using_memfd = TRUE;
                } else {
                    if (rw != MAP_FAILED) munmap(rw, SPARC_JIT_CODE_SIZE);
                    if (rx != MAP_FAILED) munmap(rx, SPARC_JIT_CODE_SIZE);
                    close(fd);
                }
            } else if (fd >= 0) {
                close(fd);
            }
        }
#endif
        if (st->arena == NULL) {
            st->arena = (uint8 *)mmap(NULL, SPARC_JIT_CODE_SIZE,
                                      PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANON, -1, 0);
            st->arena_rw = st->arena;
        }
#endif
        if (st->arena == MAP_FAILED) {
            st->arena = NULL;
            st->arena_rw = NULL;
        }
    }
    st->arena_used = 0;
    st->gen = 1u;
    memset(st->cache, 0, sizeof(st->cache));
    cpu->smc_head = 0u;
    cpu->smc_tail = 0u;
    cpu->smc_overflow = 0u;
    jit_clear_bitmap_all();
}

void sparc_jit_invalidate_all(SPARC_CPU *cpu)
{
    struct SPARC_JIT_STATE *st;
    if (cpu == NULL || cpu->jit == NULL)
        return;
    st = cpu->jit;
    st->stat_invals++;
    st->arena_used = 0;
    st->gen++;
    if (st->gen == 0u)
        st->gen = 1u;
    memset(st->cache, 0, sizeof(st->cache));
    jit_clear_bitmap_all();
}

void sparc_jit_invalidate_gen(SPARC_CPU *cpu)
{
    struct SPARC_JIT_STATE *st;
    if (cpu == NULL || cpu->jit == NULL)
        return;
    st = cpu->jit;
    st->stat_invals++;
    st->gen++;
    if (st->gen == 0u)
        sparc_jit_invalidate_all(cpu);
}

t_bool sparc_jit_is_code_page(t_uint64 ppage)
{
    t_uint64 p = ppage >> SPARC_PAGE_SHIFT;
    if (p >= JIT_BITMAP_PAGES)
        return FALSE;
    return (__atomic_load_n(&jit_code_bitmap[p >> 6], __ATOMIC_ACQUIRE) &
            (1ULL << (p & 63u))) != 0ULL;
}

static void jit_apply_inval_range(SPARC_CPU *cpu, t_uint64 pa, t_uint64 len)
{
    struct SPARC_JIT_STATE *st = cpu->jit;
    t_uint64 end, p0, p1, p;
    t_bool any_evicted = FALSE;
    uint32 i;
    if (st == NULL || len == 0)
        return;
    end = pa + len - 1ULL;
    p0 = pa >> SPARC_PAGE_SHIFT;
    p1 = end >> SPARC_PAGE_SHIFT;
    if (p0 >= JIT_BITMAP_PAGES)
        return;
    if (p1 >= JIT_BITMAP_PAGES)
        p1 = JIT_BITMAP_PAGES - 1ULL;
    /* Exact sub-page range invalidation reduces 8 KB false-sharing churn. */
    for (i = 0; i < SPARC_JIT_CACHE_SIZE; i++) {
        if (st->cache[i].fn != NULL) {
            t_uint64 cp = st->cache[i].ppage >> SPARC_PAGE_SHIFT;
            if (cp >= p0 && cp <= p1) {
                t_uint64 c_start = st->cache[i].ppage + (st->cache[i].start_pc & SPARC_PAGE_MASK);
                t_uint64 c_end = c_start + (t_uint64)st->cache[i].code_bytes - 1ULL;
                if (c_start <= end && c_end >= pa) {
                    st->cache[i].fn = NULL;
                    st->cache[i].hits = 0;
                    st->cache[i].code_bytes = 0;
                    any_evicted = TRUE;
                }
            }
        }
    }
    if (!any_evicted)
        return;
    st->stat_invals++;
    /* Only clear jit_code_bitmap[p] once no live compiled slot remains on page p. */
    JIT_BITMAP_LOCK();
    for (p = p0; p <= p1; p++) {
        t_bool still_has_code = FALSE;
        for (i = 0; i < SPARC_JIT_CACHE_SIZE; i++) {
            if (st->cache[i].fn != NULL && (st->cache[i].ppage >> SPARC_PAGE_SHIFT) == p) {
                still_has_code = TRUE;
                break;
            }
        }
        if (!still_has_code)
            __atomic_fetch_and(&jit_code_bitmap[p >> 6], ~(1ULL << (p & 63u)), __ATOMIC_ACQ_REL);
    }
    JIT_BITMAP_UNLOCK();
}

void sparc_jit_drain_smc(SPARC_CPU *cpu)
{
    uint32 tail, head;
    if (cpu == NULL || cpu->jit == NULL)
        return;
    if (__atomic_load_n(&cpu->smc_overflow, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&cpu->smc_overflow, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cpu->smc_tail,
                         __atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE),
                         __ATOMIC_RELEASE);
        sparc_jit_invalidate_all(cpu);
        return;
    }
    tail = __atomic_load_n(&cpu->smc_tail, __ATOMIC_RELAXED);
    head = __atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE);
    while (tail != head) {
        SPARC_SMC_INVAL_ENTRY e = cpu->smc_ring[tail & SPARC_SMC_RING_MASK];
        jit_apply_inval_range(cpu, e.pa, e.len);
        tail++;
        __atomic_store_n(&cpu->smc_tail, tail, __ATOMIC_RELEASE);
        head = __atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE);
    }
}

void sparc_jit_invalidate_phys(t_uint64 pa, t_uint64 len)
{
    t_uint64 end, p0, p1, p;
    t_bool hit = FALSE;
    uint32 head, tail;
    if (len == 0)
        return;
    end = pa + len - 1ULL;
    p0 = pa >> SPARC_PAGE_SHIFT;
    p1 = end >> SPARC_PAGE_SHIFT;
    if (p0 >= JIT_BITMAP_PAGES)
        return;
    if (p1 >= JIT_BITMAP_PAGES)
        p1 = JIT_BITMAP_PAGES - 1ULL;
    for (p = p0; p <= p1; p++) {
        if (__atomic_load_n(&jit_code_bitmap[p >> 6], __ATOMIC_ACQUIRE) &
            (1ULL << (p & 63u))) {
            hit = TRUE;
            break;
        }
    }
    if (!hit)
        return;
    /* Enqueue on per-vCPU smc_ring under jit_bitmap_lock (multi-producer safe). */
    JIT_BITMAP_LOCK();
    head = __atomic_load_n(&sparc_cpu.smc_head, __ATOMIC_RELAXED);
    tail = __atomic_load_n(&sparc_cpu.smc_tail, __ATOMIC_ACQUIRE);
    if ((uint32)(head - tail) >= SPARC_SMC_RING_SIZE) {
        __atomic_store_n(&sparc_cpu.smc_overflow, 1u, __ATOMIC_RELEASE);
    } else {
        sparc_cpu.smc_ring[head & SPARC_SMC_RING_MASK].pa = pa;
        sparc_cpu.smc_ring[head & SPARC_SMC_RING_MASK].len = len;
        __atomic_store_n(&sparc_cpu.smc_head, head + 1u, __ATOMIC_RELEASE);
    }
    JIT_BITMAP_UNLOCK();
    __atomic_store_n(&sparc_irq_dirty, 1u, __ATOMIC_RELEASE);
}

void sparc_jit_stats(const SPARC_CPU *cpu, t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                     t_uint64 *insns_exec, t_uint64 *invals,
                     t_uint64 *arena_resets, uint32 *arena_used)
{
    const struct SPARC_JIT_STATE *st = (cpu != NULL) ? cpu->jit : NULL;
    if (st == NULL) {
        if (blocks_compiled) *blocks_compiled = 0;
        if (blocks_exec)     *blocks_exec     = 0;
        if (insns_exec)      *insns_exec      = 0;
        if (invals)          *invals          = 0;
        if (arena_resets)    *arena_resets    = 0;
        if (arena_used)      *arena_used      = 0;
        return;
    }
    if (blocks_compiled) *blocks_compiled = st->stat_compiled;
    if (blocks_exec)     *blocks_exec     = st->stat_exec;
    if (insns_exec)      *insns_exec      = st->stat_insns;
    if (invals)          *invals          = st->stat_invals;
    if (arena_resets)    *arena_resets    = st->stat_arena_resets;
    if (arena_used)      *arena_used      = st->arena_used;
}

/* --- ARM64 Code Emitter --- */

typedef struct {
    uint32  *buf;
    uint32   len;
    uint32   cap;
    uint32   gbank;
    int8     gpr_map[32];
    uint32   mapped_mask;
    uint32   written_mask;
    uint32   bail_patches[256];
    t_uint64 bail_pcs[256];
    t_uint64 bail_npcs[256];
    uint32   bail_insns[256];
    uint32   bail_count;
    t_bool   overflow;
} JIT_CTX;

static uint32 sparc_global_offset(uint32 r, uint32 gbank)
{
    uint32 base;
    switch (gbank) {
    case 3u: base = (uint32)offsetof(SPARC_CPU, r_g_intr[0]); break;
    case 2u: base = (uint32)offsetof(SPARC_CPU, r_g_mmu[0]); break;
    case 1u: base = (uint32)offsetof(SPARC_CPU, r_g_alt[0]); break;
    default: base = (uint32)offsetof(SPARC_CPU, r_g_norm[0]); break;
    }
    return base + r * 8u;
}

static SIM_INLINE void emit32(JIT_CTX *j, uint32 insn)
{
    if (j->len < j->cap)
        j->buf[j->len++] = insn;
    else
        j->overflow = TRUE;
}

static void emit_mov_imm64(JIT_CTX *j, uint32 rd, t_uint64 val)
{
    emit32(j, 0xD2800000u | ((uint32)(val & 0xFFFFu) << 5) | rd);
    if ((val >> 16) & 0xFFFFu)
        emit32(j, 0xF2A00000u | ((uint32)((val >> 16) & 0xFFFFu) << 5) | rd);
    if ((val >> 32) & 0xFFFFu)
        emit32(j, 0xF2C00000u | ((uint32)((val >> 32) & 0xFFFFu) << 5) | rd);
    if ((val >> 48) & 0xFFFFu)
        emit32(j, 0xF2E00000u | ((uint32)((val >> 48) & 0xFFFFu) << 5) | rd);
}

static void emit_add_imm(JIT_CTX *j, uint32 rd, uint32 rn, uint32 imm)
{
    if (imm <= 0xFFFu) {
        emit32(j, 0x91000000u | (imm << 10) | (rn << 5) | rd);
    } else if (rd != rn) {
        emit_mov_imm64(j, rd, (t_uint64)imm);
        emit32(j, 0x8B000000u | (rd << 16) | (rn << 5) | rd);
    } else {
        emit_mov_imm64(j, A64_X14, (t_uint64)imm);
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (rn << 5) | rd);
    }
}

static void emit_ldr64_off(JIT_CTX *j, uint32 rt, uint32 rn, uint32 off)
{
    if ((off & 7u) == 0u && (off >> 3) <= 0xFFFu) {
        emit32(j, 0xF9400000u | ((off >> 3) << 10) | (rn << 5) | rt);
    } else {
        emit_add_imm(j, A64_X14, rn, off);
        emit32(j, 0xF9400000u | (A64_X14 << 5) | rt);
    }
}

static void emit_str64_off(JIT_CTX *j, uint32 rt, uint32 rn, uint32 off)
{
    if ((off & 7u) == 0u && (off >> 3) <= 0xFFFu) {
        emit32(j, 0xF9000000u | ((off >> 3) << 10) | (rn << 5) | rt);
    } else {
        emit_add_imm(j, A64_X14, rn, off);
        emit32(j, 0xF9000000u | (A64_X14 << 5) | rt);
    }
}

static void emit_ldr32_off(JIT_CTX *j, uint32 wt, uint32 rn, uint32 off)
{
    if ((off & 3u) == 0u && (off >> 2) <= 0xFFFu) {
        emit32(j, 0xB9400000u | ((off >> 2) << 10) | (rn << 5) | wt);
    } else {
        emit_add_imm(j, A64_X14, rn, off);
        emit32(j, 0xB9400000u | (A64_X14 << 5) | wt);
    }
}

static void emit_str32_off(JIT_CTX *j, uint32 wt, uint32 rn, uint32 off)
{
    if ((off & 3u) == 0u && (off >> 2) <= 0xFFFu) {
        emit32(j, 0xB9000000u | ((off >> 2) << 10) | (rn << 5) | wt);
    } else {
        emit_add_imm(j, A64_X14, rn, off);
        emit32(j, 0xB9000000u | (A64_X14 << 5) | wt);
    }
}

static void emit_load_guest_reg(JIT_CTX *j, uint32 rt, uint32 greg)
{
    if (greg == 0u) {
        emit32(j, 0xD2800000u | rt); /* mov xt, #0 */
    } else if (greg < 8u) {
        emit_ldr64_off(j, rt, A64_X19, sparc_global_offset(greg, j->gbank));
    } else if (greg < 16u) {
        emit_ldr64_off(j, rt, A64_X27, (greg - 8u) * 8u);
    } else if (greg < 24u) {
        emit_ldr64_off(j, rt, A64_X28, (greg - 8u) * 8u);
    } else {
        emit_ldr64_off(j, rt, A64_X28, (greg - 24u) * 8u);
    }
}

static void emit_store_guest_reg(JIT_CTX *j, uint32 rs, uint32 greg)
{
    if (greg == 0u) {
        return;
    } else if (greg < 8u) {
        emit_str64_off(j, rs, A64_X19, sparc_global_offset(greg, j->gbank));
    } else if (greg < 16u) {
        emit_str64_off(j, rs, A64_X27, (greg - 8u) * 8u);
    } else if (greg < 24u) {
        emit_str64_off(j, rs, A64_X28, (greg - 8u) * 8u);
    } else {
        emit_str64_off(j, rs, A64_X28, (greg - 24u) * 8u);
    }
}

static void emit_recompute_win_ptrs(JIT_CTX *j, uint32 w_cwp, t_bool need_il, t_bool need_o)
{
    if (!need_il && !need_o)
        return;
    /* x10 = &cpu->regwin[0][0]; x28 = &regwin[cwp][0]; x27 = &regwin[(cwp+1)&7][0] */
    emit_add_imm(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, regwin[0][0]));
    if (need_il)
        emit32(j, 0x8B001C00u | (w_cwp << 16) | (A64_X10 << 5) | A64_X28); /* add x28, x10, x_cwp, lsl #7 */
    if (need_o) {
        emit32(j, 0x11000400u | (w_cwp << 5) | w_cwp);                     /* add w_cwp, w_cwp, #1 */
        emit32(j, 0x12000800u | (w_cwp << 5) | w_cwp);                     /* and w_cwp, w_cwp, #7 */
        emit32(j, 0x8B001C00u | (w_cwp << 16) | (A64_X10 << 5) | A64_X27); /* add x27, x10, x_cwp, lsl #7 */
    }
}

static uint32 guest_read(JIT_CTX *j, uint32 greg, uint32 scratch)
{
    if (greg == 0u)
        return A64_XZR;
    if (j->gpr_map[greg] >= 0)
        return (uint32)j->gpr_map[greg];
    emit_load_guest_reg(j, scratch, greg);
    return scratch;
}

static uint32 guest_write_reg(JIT_CTX *j, uint32 greg, uint32 scratch)
{
    if (greg == 0u)
        return A64_XZR;
    if (j->gpr_map[greg] >= 0) {
        j->written_mask |= (1u << greg);
        return (uint32)j->gpr_map[greg];
    }
    return scratch;
}

static void guest_commit(JIT_CTX *j, uint32 greg, uint32 src_reg)
{
    if (greg == 0u)
        return;
    if (j->gpr_map[greg] >= 0) {
        j->written_mask |= (1u << greg);
        return;
    }
    emit_store_guest_reg(j, src_reg, greg);
}

static void emit_bail_bcond_npc(JIT_CTX *j, uint32 cond, t_uint64 bail_pc,
                                t_uint64 bail_npc, uint32 executed)
{
    if (j->bail_count < 256u) {
        j->bail_patches[j->bail_count] = j->len;
        j->bail_pcs[j->bail_count] = bail_pc;
        j->bail_npcs[j->bail_count] = bail_npc;
        j->bail_insns[j->bail_count] = executed;
        j->bail_count++;
    } else {
        j->overflow = TRUE;
    }
    emit32(j, 0x54000000u | cond);
}

static void emit_bail_bcond(JIT_CTX *j, uint32 cond, t_uint64 bail_pc, uint32 executed)
{
    emit_bail_bcond_npc(j, cond, bail_pc, bail_pc + 4ULL, executed);
}

static void emit_epilogue_common(JIT_CTX *j, uint32 wmask, uint32 ret_insns)
{
    uint32 r;
    for (r = 1u; r < 32u; r++) {
        if ((wmask & (1u << r)) && j->gpr_map[r] >= 0) {
            emit_store_guest_reg(j, (uint32)j->gpr_map[r], r);
        }
    }
    emit_mov_imm64(j, A64_X0, (t_uint64)ret_insns);
    emit32(j, 0xA94153F3u); /* ldp x19, x20, [sp, #16] */
    emit32(j, 0xA9425BF5u); /* ldp x21, x22, [sp, #32] */
    emit32(j, 0xA94363F7u); /* ldp x23, x24, [sp, #48] */
    emit32(j, 0xA9446BF9u); /* ldp x25, x26, [sp, #64] */
    emit32(j, 0xA94573FBu); /* ldp x27, x28, [sp, #80] */
    emit32(j, 0xA8C77BFDu); /* ldp x29, x30, [sp], #112 */
    emit32(j, 0xD65F03C0u); /* ret */
}

/* --- Instruction Classification --- */

static t_bool is_pure_alu_or_sethi(uint32 insn)
{
    uint32 op = SPARC_OP(insn);
    if (op == 0u)
        return (SPARC_OP2(insn) == 4u); /* SETHI / NOP */
    if (op == 2u) {
        uint32 op3 = SPARC_OP3(insn);
        switch (op3) {
        case 0x00: case 0x01: case 0x02: case 0x03:
        case 0x04: case 0x05: case 0x06: case 0x07:
        case 0x09:
        case 0x10: case 0x11: case 0x12: case 0x13:
        case 0x14: case 0x15: case 0x16: case 0x17:
        case 0x25: case 0x26: case 0x27:
        case 0x2F:
            return TRUE;
        default:
            return FALSE;
        }
    }
    return FALSE;
}

static t_bool is_mem_insn(uint32 insn, t_bool *is_store, uint32 *width, t_bool *is_signed)
{
    uint32 op3 = SPARC_OP3(insn);
    if (SPARC_OP(insn) != 3u)
        return FALSE;
    switch (op3) {
    case 0x00: *is_store = FALSE; *width = 4u; *is_signed = FALSE; return TRUE; /* LDUW */
    case 0x01: *is_store = FALSE; *width = 1u; *is_signed = FALSE; return TRUE; /* LDUB */
    case 0x02: *is_store = FALSE; *width = 2u; *is_signed = FALSE; return TRUE; /* LDUH */
    case 0x04: *is_store = TRUE;  *width = 4u; *is_signed = FALSE; return TRUE; /* STW */
    case 0x05: *is_store = TRUE;  *width = 1u; *is_signed = FALSE; return TRUE; /* STB */
    case 0x06: *is_store = TRUE;  *width = 2u; *is_signed = FALSE; return TRUE; /* STH */
    case 0x08: *is_store = FALSE; *width = 4u; *is_signed = TRUE;  return TRUE; /* LDSW */
    case 0x09: *is_store = FALSE; *width = 1u; *is_signed = TRUE;  return TRUE; /* LDSB */
    case 0x0A: *is_store = FALSE; *width = 2u; *is_signed = TRUE;  return TRUE; /* LDSH */
    case 0x0B: *is_store = FALSE; *width = 8u; *is_signed = FALSE; return TRUE; /* LDX */
    case 0x0E: *is_store = TRUE;  *width = 8u; *is_signed = FALSE; return TRUE; /* STX */
    default:   return FALSE;
    }
}

static t_bool is_save_or_restore(uint32 insn)
{
    if (SPARC_OP(insn) != 2u)
        return FALSE;
    {
        uint32 op3 = SPARC_OP3(insn);
        return (op3 == 0x3Cu || op3 == 0x3Du);
    }
}

static t_bool is_supported_straight(uint32 insn)
{
    t_bool is_store, is_signed;
    uint32 width;
    if (is_pure_alu_or_sethi(insn) || is_save_or_restore(insn))
        return TRUE;
    return is_mem_insn(insn, &is_store, &width, &is_signed);
}

static t_bool is_supported_branch_or_call(uint32 insn)
{
    uint32 op = SPARC_OP(insn);
    if (op == 1u) /* CALL */
        return TRUE;
    if (op == 0u) {
        uint32 op2 = SPARC_OP2(insn);
        if (op2 == 1u || op2 == 2u) { /* BPcc / Bicc */
            if (SPARC_A(insn) == 0u)
                return TRUE;
            return (SPARC_COND(insn) == 8u); /* BA,a */
        }
        if (op2 == 3u && SPARC_A(insn) == 0u) { /* BPr */
            uint32 rc = (insn >> 25) & 0x7u;
            return (rc >= 1u && rc <= 3u) || (rc >= 5u && rc <= 7u);
        }
    }
    return FALSE;
}

static void count_gpr_uses(uint32 insn, uint32 counts[32])
{
    uint32 op = SPARC_OP(insn);
    if (op == 0u) {
        uint32 op2 = SPARC_OP2(insn);
        if (op2 == 4u)
            counts[SPARC_RD(insn)]++;
        else if (op2 == 3u)
            counts[SPARC_RS1(insn)]++; /* BPr reads rs1 */
    } else if (op == 2u || op == 3u) {
        counts[SPARC_RS1(insn)]++;
        counts[SPARC_RD(insn)]++;
        if (!SPARC_I(insn))
            counts[SPARC_RS2(insn)]++;
    }
}

/* --- CCR Helpers --- */

/*
 * Emit code to write SPARC cpu->ccr from ARM64 NZCV flags.
 * For 64-bit op: xcc = nzcv >> 28 (with C inverted if invert_c).
 * For 32-bit op: icc = nzcv >> 28 (with C inverted if invert_c).
 * Uses X13 to accumulate ccr, X14 as scratch.
 */
static void emit_ccr_from_nzcv_logic(JIT_CTX *j, uint32 x_res)
{
    /* Logic ops: N/Z set, V=0, C=0 */
    /* xcc: 64-bit TST x_res, x_res */
    emit32(j, 0xEA000000u | (x_res << 16) | (x_res << 5) | A64_XZR); /* tst x_res, x_res */
    emit32(j, 0xD53B420Du); /* mrs x13, nzcv */
    emit32(j, 0xD35CFDADu); /* lsr x13, x13, #28 -> bits 3:0 = N,Z,0,0 */
    emit32(j, 0xD37CEDADu); /* lsl x13, x13, #4  -> bits 7:4 = xcc */
    /* icc: 32-bit TST w_res, w_res */
    emit32(j, 0x6A000000u | (x_res << 16) | (x_res << 5) | A64_XZR); /* tst w_res, w_res */
    emit32(j, 0xD53B420Eu); /* mrs x14, nzcv */
    emit32(j, 0xD35CFDCEu); /* lsr x14, x14, #28 */
    emit32(j, 0xAA0E01ADu); /* orr x13, x13, x14 */
    emit_str32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
}

static void emit_nzcv_to_sparc_nibble(JIT_CTX *j, uint32 x_reg, t_bool invert_c)
{
    /* Input x_reg[3:0] = N(3), Z(2), C(1), V(0) -> Output x_reg[3:0] = N(3), Z(2), V(1), C(0) */
    emit32(j, 0xD341040Eu | (x_reg << 5)); /* lsr x14, x_reg, #1 (C -> bit 0) */
    emit32(j, 0x924001CEu);                /* and x14, x14, #1 */
    if (invert_c)
        emit32(j, 0xD24001CEu);            /* eor x14, x14, #1 */
    emit32(j, 0xD37FF80Fu | (x_reg << 5)); /* lsl x15, x_reg, #1 (V -> bit 1) */
    emit32(j, 0x927F01EFu);                /* and x15, x15, #2 */
    emit32(j, 0x927E0400u | (x_reg << 5) | x_reg); /* and x_reg, x_reg, #0xC */
    emit32(j, 0xAA0E0000u | (x_reg << 5) | x_reg); /* orr x_reg, x_reg, x14 */
    emit32(j, 0xAA0F0000u | (x_reg << 5) | x_reg); /* orr x_reg, x_reg, x15 */
}

static void emit_ccr_add_sub(JIT_CTX *j, uint32 x_a, uint32 x_b, t_bool is_sub)
{
    /* 64-bit ADDS/SUBS xzr, x_a, x_b */
    emit32(j, (is_sub ? 0xEB000000u : 0xAB000000u) | (x_b << 16) | (x_a << 5) | A64_XZR);
    emit32(j, 0xD53B420Du); /* mrs x13, nzcv */
    emit32(j, 0xD35CFDADu); /* lsr x13, x13, #28 */
    emit_nzcv_to_sparc_nibble(j, A64_X13, is_sub);
    emit32(j, 0xD37CEDADu); /* lsl x13, x13, #4 -> xcc */

    /* 32-bit ADDS/SUBS wzr, w_a, w_b */
    emit32(j, (is_sub ? 0x6B000000u : 0x2B000000u) | (x_b << 16) | (x_a << 5) | A64_XZR);
    emit32(j, 0xD53B420Cu); /* mrs x12, nzcv */
    emit32(j, 0xD35CFD8Cu); /* lsr x12, x12, #28 */
    emit_nzcv_to_sparc_nibble(j, A64_X12, is_sub);
    emit32(j, 0xAA0C01ADu); /* orr x13, x13, x12 */
    emit_str32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
}

/* --- Straight-Line ALU / SETHI / Memory Code Generation --- */

static void emit_alu_or_sethi(JIT_CTX *j, uint32 insn)
{
    uint32 op = SPARC_OP(insn);
    uint32 rd = SPARC_RD(insn);

    if (op == 0u) { /* SETHI / NOP */
        if (rd != 0u) {
            uint32 xd = guest_write_reg(j, rd, A64_X9);
            t_uint64 imm22 = (t_uint64)(insn & 0x3FFFFFu) << 10;
            emit_mov_imm64(j, xd, imm22);
            guest_commit(j, rd, xd);
        }
        return;
    }

    {
        uint32 op3 = SPARC_OP3(insn);
        uint32 rs1 = SPARC_RS1(insn);
        uint32 xa = guest_read(j, rs1, A64_X9);
        uint32 xb;
        uint32 xd = guest_write_reg(j, rd, A64_X11);

        if (SPARC_I(insn)) {
            t_uint64 simm = (op3 == 0x2Fu) ? SEXT10(insn) : SEXT13(insn);
            if (simm == 0ULL) {
                xb = A64_XZR;
            } else {
                emit_mov_imm64(j, A64_X10, simm);
                xb = A64_X10;
            }
        } else {
            xb = guest_read(j, SPARC_RS2(insn), A64_X10);
        }

        switch (op3) {
        case 0x00: /* ADD */
            emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | xd);
            guest_commit(j, rd, xd);
            break;
        case 0x10: /* ADDcc */
            if (xd == xa || xd == xb) {
                emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | A64_X11);
                emit_ccr_add_sub(j, xa, xb, FALSE);
                emit32(j, 0xAA0B03E0u | xd); /* mov xd, x11 */
            } else {
                emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | xd);
                emit_ccr_add_sub(j, xa, xb, FALSE);
            }
            guest_commit(j, rd, xd);
            break;
        case 0x04: /* SUB */
            emit32(j, 0xCB000000u | (xb << 16) | (xa << 5) | xd);
            guest_commit(j, rd, xd);
            break;
        case 0x14: /* SUBcc */
            if (xd == xa || xd == xb) {
                emit32(j, 0xCB000000u | (xb << 16) | (xa << 5) | A64_X11);
                emit_ccr_add_sub(j, xa, xb, TRUE);
                emit32(j, 0xAA0B03E0u | xd);
            } else {
                emit32(j, 0xCB000000u | (xb << 16) | (xa << 5) | xd);
                emit_ccr_add_sub(j, xa, xb, TRUE);
            }
            guest_commit(j, rd, xd);
            break;
        case 0x01: case 0x11: { /* AND / ANDcc */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            emit32(j, 0x8A000000u | (xb << 16) | (xa << 5) | out_r);
            if (op3 == 0x11) emit_ccr_from_nzcv_logic(j, out_r);
            guest_commit(j, rd, out_r);
            break;
        }
        case 0x02: case 0x12: { /* OR / ORcc */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            emit32(j, 0xAA000000u | (xb << 16) | (xa << 5) | out_r);
            if (op3 == 0x12) emit_ccr_from_nzcv_logic(j, out_r);
            guest_commit(j, rd, out_r);
            break;
        }
        case 0x03: case 0x13: { /* XOR / XORcc */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            emit32(j, 0xCA000000u | (xb << 16) | (xa << 5) | out_r);
            if (op3 == 0x13) emit_ccr_from_nzcv_logic(j, out_r);
            guest_commit(j, rd, out_r);
            break;
        }
        case 0x05: case 0x15: { /* ANDN / ANDNcc (BIC) */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            emit32(j, 0x8A200000u | (xb << 16) | (xa << 5) | out_r);
            if (op3 == 0x15) emit_ccr_from_nzcv_logic(j, out_r);
            guest_commit(j, rd, out_r);
            break;
        }
        case 0x06: case 0x16: { /* ORN / ORNcc */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            emit32(j, 0xAA200000u | (xb << 16) | (xa << 5) | out_r);
            if (op3 == 0x16) emit_ccr_from_nzcv_logic(j, out_r);
            guest_commit(j, rd, out_r);
            break;
        }
        case 0x07: case 0x17: { /* XNOR / XNORcc (EON) */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            emit32(j, 0xCA200000u | (xb << 16) | (xa << 5) | out_r);
            if (op3 == 0x17) emit_ccr_from_nzcv_logic(j, out_r);
            guest_commit(j, rd, out_r);
            break;
        }
        case 0x09: /* MULX */
            emit32(j, 0x9B007C00u | (xb << 16) | (xa << 5) | xd);
            guest_commit(j, rd, xd);
            break;
        case 0x25: /* SLL / SLLX */
            if ((insn >> 12) & 1u) {
                emit32(j, 0x9AC02000u | (xb << 16) | (xa << 5) | xd); /* LSLV Xd, Xa, Xb */
            } else {
                emit32(j, 0x9240100Bu | (xb << 5));                    /* AND X11, Xb, #0x1F */
                emit32(j, 0x9AC02000u | (A64_X11 << 16) | (xa << 5) | xd); /* LSLV Xd, Xa, X11 */
            }
            guest_commit(j, rd, xd);
            break;
        case 0x26: /* SRL / SRLX */
            if ((insn >> 12) & 1u)
                emit32(j, 0x9AC02400u | (xb << 16) | (xa << 5) | xd); /* LSRV Xd, Xa, Xb */
            else
                emit32(j, 0x1AC02400u | (xb << 16) | (xa << 5) | xd); /* LSRV Wd, Wa, Wb */
            guest_commit(j, rd, xd);
            break;
        case 0x27: /* SRA / SRAX */
            if ((insn >> 12) & 1u)
                emit32(j, 0x9AC02800u | (xb << 16) | (xa << 5) | xd); /* ASRV Xd, Xa, Xb */
            else {
                emit32(j, 0x1AC02800u | (xb << 16) | (xa << 5) | xd); /* ASRV Wd, Wa, Wb */
                emit32(j, 0x93407C00u | (xd << 5) | xd);             /* SXTW Xd, Wd */
            }
            guest_commit(j, rd, xd);
            break;
        case 0x2F: { /* MOVr */
            uint32 rcond = (insn >> 10) & 0x7u;
            uint32 a64c = A64_COND_EQ;
            uint32 patch_skip;
            switch (rcond) {
            case 1: a64c = A64_COND_NE; break; /* Z -> skip if NE */
            case 2: a64c = A64_COND_GT; break; /* LEZ -> skip if GT */
            case 3: a64c = A64_COND_GE; break; /* LZ -> skip if GE */
            case 5: a64c = A64_COND_EQ; break; /* NZ -> skip if EQ */
            case 6: a64c = A64_COND_LE; break; /* GZ -> skip if LE */
            case 7: a64c = A64_COND_LT; break; /* GEZ -> skip if LT */
            default: return;
            }
            emit32(j, 0xEB1F0000u | (xa << 5) | A64_XZR); /* cmp xa, xzr */
            patch_skip = j->len;
            emit32(j, 0x54000000u | a64c);
            if (rd != 0u) {
                emit32(j, 0xAA0003E0u | (xb << 16) | xd); /* mov xd, xb */
                guest_commit(j, rd, xd);
            }
            j->buf[patch_skip] |= ((j->len - patch_skip) & 0x7FFFFu) << 5;
            break;
        }
        default:
            break;
        }
    }
}

static void emit_mem_op(JIT_CTX *j, uint16 ctx_key, uint32 insn, t_uint64 pc,
                        uint32 executed, t_bool is_store, uint32 width, t_bool is_signed)
{
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rd = SPARC_RD(insn);
    uint32 x_va = A64_X10;
    uint32 x_hp = A64_X11;
    uint32 xa = guest_read(j, rs1, A64_X9);

    if (SPARC_I(insn)) {
        t_uint64 simm = SEXT13(insn);
        if (simm == 0ULL) {
            emit32(j, 0xAA0003E0u | (xa << 16) | x_va); /* mov x_va, xa */
        } else {
            emit_mov_imm64(j, A64_X14, simm);
            emit32(j, 0x8B000000u | (A64_X14 << 16) | (xa << 5) | x_va);
        }
    } else {
        uint32 xb = guest_read(j, SPARC_RS2(insn), A64_X14);
        emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | x_va);
    }

    if (width > 1u) {
        emit_mov_imm64(j, A64_X14, (t_uint64)(width - 1u));
        emit32(j, 0xEA000000u | (A64_X14 << 16) | (x_va << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
    }

    /* Inline uTLB lookup (load utlb_dgen into x13 before x14 is used for uTLB entry ptr) */
    emit_ldr32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, utlb_dgen));
    emit32(j, 0xD34D0149u | ((13u + SPARC_UTLB_D_BITS - 1u) << 10)); /* ubfx x9, x10, #13, #SPARC_UTLB_D_BITS */
    emit_add_imm(j, A64_X14, A64_X19,
                 is_store ? (uint32)offsetof(SPARC_CPU, utlb_write[0])
                          : (uint32)offsetof(SPARC_CPU, utlb_read[0]));
    emit32(j, 0x8B0915CEu); /* add x14, x14, x9, lsl #5 */

    /* Check gen */
    emit_ldr32_off(j, A64_X15, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, gen));
    emit32(j, 0x6B0D01FFu); /* cmp w15, w13 */
    emit_bail_bcond(j, A64_COND_NE, pc, executed);

    /* Check ctx_key (16-bit) and flags (bit 0 == 0, big-endian) */
    emit32(j, 0x79400000u | (((uint32)offsetof(SPARC_UTLB_ENTRY, ctx_key) >> 1) << 10) | (A64_X14 << 5) | A64_X15); /* ldrh w15, [x14, #ctx_key] */
    emit_mov_imm64(j, A64_X9, (t_uint64)ctx_key);
    emit32(j, 0x6B0901FFu); /* cmp w15, w9 */
    emit_bail_bcond(j, A64_COND_NE, pc, executed);

    emit32(j, 0x79400000u | (((uint32)offsetof(SPARC_UTLB_ENTRY, flags) >> 1) << 10) | (A64_X14 << 5) | A64_X15); /* ldrh w15, [x14, #flags] */
    emit32(j, 0x720001FFu); /* tst w15, #1 */
    emit_bail_bcond(j, A64_COND_NE, pc, executed);

    /* Check vpn_tag == (va & ~0x1FFF) */
    emit32(j, 0x9273C949u); /* and x9, x10, #~0x1FFF */
    emit_ldr64_off(j, A64_X15, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, vpn_tag));
    emit32(j, 0xEB0901FFu); /* cmp x15, x9 */
    emit_bail_bcond(j, A64_COND_NE, pc, executed);

    emit_ldr64_off(j, x_hp, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, host_page));
    emit32(j, 0xEB1F0000u | (x_hp << 5) | A64_XZR);
    emit_bail_bcond(j, A64_COND_EQ, pc, executed);

    /*
     * Write-TLB SMC exclusion: pages with compiled JIT code are never cached
     * in utlb_write (and all aliasing entries are evicted on 0 -> 1 bitmap
     * transition), so a utlb_write hit needs zero inline SMC bitmap checks.
     */

    /* x9 = host_page + (va & 0x1FFF) */
    emit32(j, 0x92403149u); /* and x9, x10, #0x1FFF */
    emit32(j, 0x8B090169u); /* add x9, x11, x9 */

    if (!is_store) {
        uint32 xd = guest_write_reg(j, rd, A64_X15);
        switch (width) {
        case 1:
            emit32(j, (is_signed ? 0x39800120u : 0x39400120u) | xd); /* ldrsb/ldrb */
            break;
        case 2:
            emit32(j, 0x79400120u | xd); /* ldrh wd, [x9] */
            emit32(j, 0x5AC00400u | (xd << 5) | xd); /* rev16 wd, wd */
            if (is_signed)
                emit32(j, 0x93403C00u | (xd << 5) | xd); /* sxth xd, wd */
            break;
        case 4:
            emit32(j, 0xB9400120u | xd); /* ldr wd, [x9] */
            emit32(j, 0x5AC00800u | (xd << 5) | xd); /* rev32 wd, wd */
            if (is_signed)
                emit32(j, 0x93407C00u | (xd << 5) | xd); /* sxtw xd, wd */
            break;
        case 8:
            emit32(j, 0xF9400120u | xd); /* ldr xd, [x9] */
            emit32(j, 0xDAC00C00u | (xd << 5) | xd); /* rev xd, xd */
            break;
        }
        guest_commit(j, rd, xd);
    } else {
        uint32 xs = guest_read(j, rd, A64_X15);
        switch (width) {
        case 1:
            emit32(j, 0x39000120u | xs); /* strb ws, [x9] */
            break;
        case 2:
            emit32(j, 0x5AC0040Fu | (xs << 5)); /* rev16 w15, ws */
            emit32(j, 0x7900012Fu);             /* strh w15, [x9] */
            break;
        case 4:
            emit32(j, 0x5AC0080Fu | (xs << 5)); /* rev32 w15, ws */
            emit32(j, 0xB900012Fu);             /* str w15, [x9] */
            break;
        case 8:
            emit32(j, 0xDAC00C0Fu | (xs << 5)); /* rev x15, xs */
            emit32(j, 0xF900012Fu);             /* str x15, [x9] */
            break;
        }
    }
}

/* --- Branch / CALL Code Generation --- */

static void emit_eval_icc_xcc_to_w12(JIT_CTX *j, uint32 cond, t_bool use_xcc)
{
    uint32 sh = use_xcc ? 4u : 0u;
    emit_ldr32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
    if (sh)
        emit32(j, 0xD344FC0Du | (A64_X13 << 5)); /* lsr x13, x13, #4 */
    switch (cond & 7u) {
    case 0:
        emit_mov_imm64(j, A64_X12, 0ULL);
        break;
    case 1:
        emit32(j, 0xD34209ACu); /* ubfx x12, x13, #2, #1 */
        break;
    case 2:
        emit32(j, 0xD3430DACu);
        emit32(j, 0xD34105AEu);
        emit32(j, 0xCA0E018Cu);
        emit32(j, 0xD34209AEu);
        emit32(j, 0xAA0E018Cu);
        break;
    case 3:
        emit32(j, 0xD3430DACu);
        emit32(j, 0xD34105AEu);
        emit32(j, 0xCA0E018Cu);
        break;
    case 4:
        emit32(j, 0xD34001ACu);
        emit32(j, 0xD34209AEu);
        emit32(j, 0xAA0E018Cu);
        break;
    case 5:
        emit32(j, 0xD34001ACu);
        break;
    case 6:
        emit32(j, 0xD3430DACu);
        break;
    case 7:
        emit32(j, 0xD34105ACu);
        break;
    }
    if (cond & 8u)
        emit32(j, 0xD240018Cu); /* eor x12, x12, #1 */
}

/*
 * Inline non-trapping SAVE (op3=0x3C) and RESTORE (op3=0x3D) [SPARCV9 A.45/A.46].
 * Bails to the interpreter on spill/fill/clean_window traps before mutating CWP
 * or window counters. Blocks containing SAVE/RESTORE only cache globals (%g1-%g7)
 * in x20..x26, so window registers always reflect the live x27/x28 base pointers.
 */
static void emit_save_restore(JIT_CTX *j, uint32 insn, t_uint64 bail_pc,
                              t_uint64 bail_npc, uint32 executed)
{
    t_bool is_save = (SPARC_OP3(insn) == 0x3Cu);
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rd = SPARC_RD(insn);
    uint32 xa = guest_read(j, rs1, A64_X9);
    uint32 xb;

    if (SPARC_I(insn)) {
        t_uint64 simm = SEXT13(insn);
        if (simm == 0ULL) {
            xb = A64_XZR;
        } else {
            emit_mov_imm64(j, A64_X10, simm);
            xb = A64_X10;
        }
    } else {
        xb = guest_read(j, SPARC_RS2(insn), A64_X10);
    }

    /* Compute sum = rs1 + rs2/imm using the OLD window into x12 */
    emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | A64_X12);

    if (is_save) {
        /* If cansave == 0, bail for spill trap */
        emit_ldr32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cansave));
        emit32(j, 0x7100013Fu); /* cmp w9, #0 */
        emit_bail_bcond_npc(j, A64_COND_EQ, bail_pc, bail_npc, executed);

        /* If cleanwin == canrestore, bail for clean_window trap */
        emit_ldr32_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, canrestore));
        emit_ldr32_off(j, A64_X11, A64_X19, (uint32)offsetof(SPARC_CPU, cleanwin));
        emit32(j, 0x6B0A017Fu); /* cmp w11, w10 */
        emit_bail_bcond_npc(j, A64_COND_EQ, bail_pc, bail_npc, executed);

        /* cansave--, canrestore++, cwp = (cwp + 1) & 7 */
        emit32(j, 0x51000529u); /* sub w9, w9, #1 */
        emit32(j, 0x1100054Au); /* add w10, w10, #1 */
        emit_str32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cansave));
        emit_str32_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, canrestore));

        emit_ldr32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cwp));
        emit32(j, 0x11000529u); /* add w9, w9, #1 */
        emit32(j, 0x12000929u); /* and w9, w9, #7 */
        emit_str32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cwp));
    } else {
        /* If canrestore == 0, bail for fill trap */
        emit_ldr32_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, canrestore));
        emit32(j, 0x7100015Fu); /* cmp w10, #0 */
        emit_bail_bcond_npc(j, A64_COND_EQ, bail_pc, bail_npc, executed);

        emit_ldr32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cansave));
        emit32(j, 0x5100054Au); /* sub w10, w10, #1 */
        emit32(j, 0x11000529u); /* add w9, w9, #1 */
        emit_str32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cansave));
        emit_str32_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, canrestore));

        emit_ldr32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cwp));
        emit32(j, 0x51000529u); /* sub w9, w9, #1 */
        emit32(j, 0x12000929u); /* and w9, w9, #7 */
        emit_str32_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cwp));
    }

    emit_recompute_win_ptrs(j, A64_X9, TRUE, TRUE);

    if (rd != 0u) {
        if (j->gpr_map[rd] >= 0) {
            emit32(j, 0xAA0C03E0u | (uint32)j->gpr_map[rd]); /* mov xd, x12 */
            j->written_mask |= (1u << rd);
        } else {
            emit_store_guest_reg(j, A64_X12, rd);
        }
    }
}

static void emit_branch_or_call(JIT_CTX *j, uint32 insn, uint32 delay_insn, t_bool has_delay,
                                t_uint64 pc, uint32 total_executed)
{
    uint32 op = SPARC_OP(insn);
    t_uint64 target = 0;

    if (op == 1u) { /* CALL */
        t_int64 disp30 = (t_int64)(int32)(insn << 2);
        target = pc + (t_uint64)disp30;
        {
            uint32 xo7 = guest_write_reg(j, 15u, A64_X9);
            emit_mov_imm64(j, xo7, pc);
            guest_commit(j, 15u, xo7);
        }
        if (has_delay) {
            if (is_save_or_restore(delay_insn))
                emit_save_restore(j, delay_insn, pc + 4ULL, target, total_executed - 1u);
            else
                emit_alu_or_sethi(j, delay_insn);
        }
        emit_mov_imm64(j, A64_X9, target);
        emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
        emit_mov_imm64(j, A64_X9, target + 4ULL);
        emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        emit_epilogue_common(j, j->written_mask, total_executed);
        return;
    }

    {
        uint32 op2 = SPARC_OP2(insn);
        if ((op2 == 1u || op2 == 2u) && SPARC_COND(insn) == 8u && SPARC_A(insn) == 1u) {
            target = pc + ((op2 == 1u) ? (SEXT19(insn) << 2) : (SEXT22(insn) << 2));
            emit_mov_imm64(j, A64_X9, target);
            emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
            emit_mov_imm64(j, A64_X9, target + 4ULL);
            emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
            emit_epilogue_common(j, j->written_mask, total_executed);
            return;
        }

        if (op2 == 1u || op2 == 2u) {
            target = pc + ((op2 == 1u) ? (SEXT19(insn) << 2) : (SEXT22(insn) << 2));
            emit_eval_icc_xcc_to_w12(j, SPARC_COND(insn), (op2 == 1u) && (SPARC_BP_CC1(insn) != 0u));
        } else { /* BPr */
            t_int64 disp16 = (t_int64)SEXT16((((insn >> 20) & 3u) << 14) | (insn & 0x3FFFu));
            uint32 xa = guest_read(j, SPARC_RS1(insn), A64_X9);
            /* [SPARCV9] A.3: BPr rcond field is bits [27:25], not [12:10] (which is MOVr). */
            uint32 rcond = (insn >> 25) & 0x7u;
            uint32 a64c = A64_COND_EQ;
            target = pc + ((t_uint64)disp16 << 2);
            switch (rcond) {
            case 1: a64c = A64_COND_EQ; break;
            case 2: a64c = A64_COND_LE; break;
            case 3: a64c = A64_COND_LT; break;
            case 5: a64c = A64_COND_NE; break;
            case 6: a64c = A64_COND_GT; break;
            case 7: a64c = A64_COND_GE; break;
            }
            emit32(j, 0xEB1F0000u | (xa << 5) | A64_XZR); /* cmp xa, xzr */
            emit32(j, 0x9A9F07ECu | ((a64c ^ 1u) << 12)); /* cset x12, a64c */
        }

        emit32(j, 0xB90063ECu); /* str w12, [sp, #96] */

        if (has_delay)
            emit_alu_or_sethi(j, delay_insn);

        emit32(j, 0xB94063ECu); /* ldr w12, [sp, #96] */
        emit32(j, 0x7100019Fu); /* cmp w12, #0 */
        emit_mov_imm64(j, A64_X9, target);
        emit_mov_imm64(j, A64_X10, pc + 8ULL);
        emit32(j, 0x9A8A1129u); /* csel x9, x9, x10, ne */
        emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
        emit32(j, 0x9100112Au); /* add x10, x9, #4 */
        emit_str64_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        emit_epilogue_common(j, j->written_mask, total_executed);
    }
}

/* --- Block Compiler --- */

static sparc_jit_fn compile_block(SPARC_CPU *cpu, t_uint64 start_pc, t_uint64 vpage,
                                  t_uint64 ppage, uint16 ctx_key, const uint8 *hp,
                                  uint8 *code_bytes_out, uint8 *is_pure_poll_out)
{
    struct SPARC_JIT_STATE *st = cpu->jit;
    uint32 insns[SPARC_JIT_MAX_INSNS];
    t_bool is_br[SPARC_JIT_MAX_INSNS];
    uint32 n = 0;
    uint32 counts[32];
    JIT_CTX j;
    uint32 i, r;
    t_bool has_win_op = FALSE;
    t_bool has_store = FALSE;
    t_bool has_call = FALSE;
    uint32 gbank = (cpu->pstate & PSTATE_IG) ? 3u :
                   (cpu->pstate & PSTATE_MG) ? 2u :
                   (cpu->pstate & PSTATE_AG) ? 1u : 0u;
    uint32 *code_dst_rx;
    uint32 *code_dst_rw;
    uint32 max_insns = SPARC_JIT_MAX_INSNS;

    if (st == NULL || st->arena == NULL || st->arena_rw == NULL)
        return NULL;
    if (st->arena_used + 8192u > SPARC_JIT_CODE_SIZE) {
        st->stat_arena_resets++;
        sparc_jit_invalidate_all(cpu);
    }

    memset(counts, 0, sizeof(counts));
    memset(is_br, 0, sizeof(is_br));

    while (n < max_insns) {
        t_uint64 cur_pc = start_pc + (t_uint64)n * 4ULL;
        uint32 insn;
        if ((cur_pc & ~SPARC_PAGE_MASK) != vpage)
            break;
        insn = (uint32)sparc_ram_load_be(hp + (cur_pc & SPARC_PAGE_MASK), 4);
        if (is_supported_branch_or_call(insn)) {
            t_bool annul_ba = (SPARC_OP(insn) == 0u &&
                               (SPARC_OP2(insn) == 1u || SPARC_OP2(insn) == 2u) &&
                               SPARC_COND(insn) == 8u && SPARC_A(insn) == 1u);
            if (annul_ba) {
                insns[n] = insn;
                is_br[n] = TRUE;
                n++;
                break;
            }
            if (n + 1u < max_insns && ((cur_pc + 4ULL) & ~SPARC_PAGE_MASK) == vpage) {
                uint32 dinsn = (uint32)sparc_ram_load_be(hp + ((cur_pc + 4ULL) & SPARC_PAGE_MASK), 4);
                t_bool call_delay_ok = (SPARC_OP(insn) == 1u) && is_save_or_restore(dinsn);
                if (is_pure_alu_or_sethi(dinsn) || call_delay_ok) {
                    if (is_save_or_restore(dinsn))
                        has_win_op = TRUE;
                    insns[n] = insn;
                    is_br[n] = TRUE;
                    count_gpr_uses(insn, counts);
                    count_gpr_uses(dinsn, counts);
                    n++;
                    insns[n] = dinsn;
                    n++;
                    break;
                }
            }
            break;
        }
        if (!is_supported_straight(insn))
            break;
        if (is_save_or_restore(insn))
            has_win_op = TRUE;
        insns[n] = insn;
        count_gpr_uses(insn, counts);
        n++;
    }

    if (n < 2u)
        return NULL;

    memset(&j, 0, sizeof(j));
    code_dst_rx = (uint32 *)(st->arena + st->arena_used);
    code_dst_rw = (uint32 *)(st->arena_rw + st->arena_used);
    j.buf = code_dst_rw;
    j.cap = (SPARC_JIT_CODE_SIZE - st->arena_used) / 4u;
    j.gbank = gbank;
    for (r = 0; r < 32u; r++)
        j.gpr_map[r] = -1;

    /* x27/x28 hold live window base pointers; x20..x26 cache up to 7 hot regs. */
    {
        uint32 max_r = has_win_op ? 8u : 32u;
        for (i = 0; i < 7u; i++) {
            uint32 best_r = 0, best_c = 1u;
            for (r = 1u; r < max_r; r++) {
                if (j.gpr_map[r] < 0 && counts[r] > best_c) {
                    best_c = counts[r];
                    best_r = r;
                }
            }
            if (best_r == 0u)
                break;
            j.gpr_map[best_r] = (int8)(20u + i);
            j.mapped_mask |= (1u << best_r);
        }
    }

    jit_write_begin(st, code_dst_rx, 8192u);

    /* Prologue: save x19..x30, sp -= 112 */
    emit32(&j, 0xA9B97BFDu); /* stp x29, x30, [sp, #-112]! */
    emit32(&j, 0xA90153F3u); /* stp x19, x20, [sp, #16] */
    emit32(&j, 0xA9025BF5u); /* stp x21, x22, [sp, #32] */
    emit32(&j, 0xA90363F7u); /* stp x23, x24, [sp, #48] */
    emit32(&j, 0xA9046BF9u); /* stp x25, x26, [sp, #64] */
    emit32(&j, 0xA90573FBu); /* stp x27, x28, [sp, #80] */
    emit32(&j, 0xAA0003F3u); /* mov x19, x0 */

    /* Load live CWP and initialize only the window base pointers actually used. */
    {
        t_bool need_o = has_win_op;
        t_bool need_il = has_win_op;
        for (r = 8u; r < 16u; r++)
            if (counts[r] > 0u) need_o = TRUE;
        for (r = 16u; r < 32u; r++)
            if (counts[r] > 0u) need_il = TRUE;
        for (i = 0; i < n; i++) {
            if (is_br[i] && SPARC_OP(insns[i]) == 1u)
                need_o = TRUE; /* CALL writes %o7 (r15) */
        }
        if (need_o || need_il) {
            emit_ldr32_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cwp));
            emit32(&j, 0x12000929u); /* and w9, w9, #7 */
            emit_recompute_win_ptrs(&j, A64_X9, need_il, need_o);
        }
    }

    for (r = 1u; r < 32u; r++) {
        if (j.gpr_map[r] >= 0)
            emit_load_guest_reg(&j, (uint32)j.gpr_map[r], r);
    }

    for (i = 0; i < n; i++) {
        t_uint64 cur_pc = start_pc + (t_uint64)i * 4ULL;
        uint32 insn = insns[i];
        t_bool is_store = FALSE, is_signed = FALSE;
        uint32 width = 0;

        if (is_br[i]) {
            t_bool has_delay = (i + 1u < n);
            if (SPARC_OP(insn) == 1u)
                has_call = TRUE;
            emit_branch_or_call(&j, insn, has_delay ? insns[i + 1u] : 0u, has_delay, cur_pc, n);
            break;
        }
        if (is_mem_insn(insn, &is_store, &width, &is_signed)) {
            if (is_store)
                has_store = TRUE;
            emit_mem_op(&j, ctx_key, insn, cur_pc, i, is_store, width, is_signed);
        } else if (is_save_or_restore(insn))
            emit_save_restore(&j, insn, cur_pc, cur_pc + 4ULL, i);
        else
            emit_alu_or_sethi(&j, insn);

        if (i + 1u == n) {
            t_uint64 end_pc = start_pc + (t_uint64)n * 4ULL;
            emit_mov_imm64(&j, A64_X9, end_pc);
            emit_str64_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
            emit_mov_imm64(&j, A64_X9, end_pc + 4ULL);
            emit_str64_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
            emit_epilogue_common(&j, j.written_mask, n);
        }
    }

    /* Emit bail stubs */
    for (i = 0; i < j.bail_count; i++) {
        uint32 patch_idx = j.bail_patches[i];
        int32 rel = (int32)(j.len - patch_idx);
        j.buf[patch_idx] |= ((uint32)rel & 0x7FFFFu) << 5;
        emit_mov_imm64(&j, A64_X9, j.bail_pcs[i]);
        emit_str64_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
        emit_mov_imm64(&j, A64_X9, j.bail_npcs[i]);
        emit_str64_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        emit_epilogue_common(&j, j.mapped_mask, j.bail_insns[i]);
    }

    if (j.overflow) {
        jit_write_end(st, code_dst_rx, 4u);
        return NULL;
    }

    jit_write_end(st, code_dst_rx, (size_t)j.len * 4u);
    st->arena_used += ((j.len * 4u) + 15u) & ~15u;
    st->stat_compiled++;

    {
        t_uint64 p = ppage >> SPARC_PAGE_SHIFT;
        if (p < JIT_BITMAP_PAGES) {
            t_uint64 bit = 1ULL << (p & 63u);
            t_uint64 prev = __atomic_fetch_or(&jit_code_bitmap[p >> 6], bit, __ATOMIC_ACQ_REL);
            if ((prev & bit) == 0ULL)
                sparc_utlb_evict_write_phys(cpu, ppage);
        }
    }
    if (code_bytes_out != NULL)
        *code_bytes_out = (uint8)(n * 4u);
    if (is_pure_poll_out != NULL)
        *is_pure_poll_out = (!has_store && !has_win_op && !has_call) ? 1u : 0u;
    return (sparc_jit_fn)(uintptr_t)code_dst_rx;
}

uint32 sparc_jit_exec(SPARC_CPU *cpu, int32 max_budget)
{
    static int no_jit = -1;
    struct SPARC_JIT_STATE *st = cpu->jit;
    uint32 total_insns = 0u;
    uint32 entry_pstate;
    uint16 ctx_key;
    uint8 gbank, win_key;
    uint8 all_pure_poll = 1u;
    t_uint64 vpage = 0ULL;
    t_uint64 ppage = 0ULL;
    const uint8 *hp = NULL;
    SPARC_JIT_SLOT *prev = NULL;

    cpu->last_jit_pure_poll = 0u;
    if (no_jit < 0) {
        const char *env = getenv("SPARC_NO_JIT");
        no_jit = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    if (no_jit || max_budget <= 0 || st == NULL)
        return 0u;

    /* Drain any queued SMC / async-DMA invalidations before running cached code. */
    if (__atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE) !=
        __atomic_load_n(&cpu->smc_tail, __ATOMIC_RELAXED) ||
        __atomic_load_n(&cpu->smc_overflow, __ATOMIC_ACQUIRE)) {
        sparc_jit_drain_smc(cpu);
    }

    entry_pstate = cpu->pstate;
    ctx_key = sparc_immu_ctx_key(cpu);
    gbank = (uint8)((entry_pstate & PSTATE_IG) ? 3u :
                    (entry_pstate & PSTATE_MG) ? 2u :
                    (entry_pstate & PSTATE_AG) ? 1u : 0u);
    /* CWP-independent: window registers are addressed via live x27/x28 base pointers. */
    win_key = gbank;

    /*
     * Bounded block-to-block chaining loop: follows cached MRU chain edges
     * directly without returning to sim_instr() or hashing st->cache between
     * blocks, while honoring max_budget so tick_cmpr and events stay crisp.
     */
    while ((int32)total_insns + (int32)SPARC_JIT_MAX_INSNS <= max_budget) {
        t_uint64 pc = cpu->pc;
        t_uint64 cur_vpage = pc & ~SPARC_PAGE_MASK;
        SPARC_JIT_SLOT *s = NULL;

        if (cur_vpage != vpage || hp == NULL) {
            if (cpu->ifetch_page.valid &&
                cpu->ifetch_page.gen == cpu->utlb_igen &&
                cpu->ifetch_page.ctx_key == ctx_key &&
                cpu->ifetch_page.vpage_base == cur_vpage) {
                ppage = cpu->ifetch_page.ppage_base;
                hp = cpu->ifetch_page.host_page;
            } else {
                uint32 insn_dummy = 0;
                if (!sparc_ifetch_fast(cpu, pc, &insn_dummy))
                    break;
                if (!cpu->ifetch_page.valid || cpu->ifetch_page.vpage_base != cur_vpage)
                    break;
                ppage = cpu->ifetch_page.ppage_base;
                hp = cpu->ifetch_page.host_page;
            }
            if (ppage >= cpu->ram_size_bytes || hp == NULL)
                break;
            vpage = cur_vpage;
        }

        /* Fast path: follow validated MRU chain edge without hashing st->cache. */
        if (prev != NULL && prev->chain_pc == pc && prev->chain_slot != NULL) {
            SPARC_JIT_SLOT *cand = prev->chain_slot;
            if (cand->gen == st->gen && cand->start_pc == pc &&
                cand->ppage == ppage && cand->ctx_key == ctx_key &&
                cand->win_key == win_key && cand->fn != NULL) {
                s = cand;
            }
        }

        if (s == NULL) {
            uint32 set = (uint32)(((pc >> 2) ^ (pc >> 13)) & (SPARC_JIT_CACHE_SETS - 1u));
            SPARC_JIT_SLOT *bucket = &st->cache[set * SPARC_JIT_CACHE_WAYS];
            uint32 w;
            for (w = 0u; w < SPARC_JIT_CACHE_WAYS; w++) {
                SPARC_JIT_SLOT *cand = &bucket[w];
                if (cand->gen == st->gen && cand->start_pc == pc &&
                    cand->ppage == ppage && cand->ctx_key == ctx_key && cand->win_key == win_key) {
                    s = cand;
                    break;
                }
            }
            if (s != NULL && s->fn == NULL) {
                if (s->hits < SPARC_JIT_HOT_THRESH) {
                    s->hits++;
                    break;
                }
                {
                    uint8 code_bytes = 0u;
                    uint8 is_pure_poll = 0u;
                    sparc_jit_fn fn = compile_block(cpu, pc, vpage, ppage, ctx_key, hp,
                                                    &code_bytes, &is_pure_poll);
                    if (fn == NULL)
                        break;
                    s->fn = fn;
                    s->code_bytes = code_bytes;
                    s->is_pure_poll = is_pure_poll;
                    prev = NULL; /* compile_block may reset st->arena / st->gen */
                }
            } else if (s == NULL) {
                /* Miss: pick empty/stale way first, otherwise coldest way (lowest hits). */
                s = &bucket[0];
                for (w = 0u; w < SPARC_JIT_CACHE_WAYS; w++) {
                    if (bucket[w].gen != st->gen || (bucket[w].fn == NULL && bucket[w].hits == 0u)) {
                        s = &bucket[w];
                        break;
                    }
                    if (bucket[w].hits < s->hits)
                        s = &bucket[w];
                }
                s->start_pc = pc;
                s->vpage = vpage;
                s->ppage = ppage;
                s->gen = st->gen;
                s->ctx_key = ctx_key;
                s->win_key = win_key;
                s->hits = 1u;
                s->code_bytes = 0u;
                s->is_pure_poll = 0u;
                s->fn = NULL;
                s->chain_pc = 0ULL;
                s->chain_slot = NULL;
                break;
            }
        }

        if (prev != NULL && prev->gen == st->gen) {
            prev->chain_pc = pc;
            prev->chain_slot = s;
        }

        {
            uint32 n = s->fn(cpu);
            if (n > 0u) {
                st->stat_exec++;
                st->stat_insns += n;
                total_insns += n;
            }
            if (s->hits < 65535u)
                s->hits++;
            if (!s->is_pure_poll)
                all_pure_poll = 0u;
            if (cpu->idle_enabled && s->is_pure_poll && cpu->pc == pc) {
                cpu->last_jit_pure_poll = 1u;
                break; /* Return to sim_instr() for idle streak detection */
            }
            if (n == 0u || cpu->npc != cpu->pc + 4ULL ||
                cpu->pstate != entry_pstate ||
                __atomic_load_n(&sparc_irq_dirty, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE) !=
                __atomic_load_n(&cpu->smc_tail, __ATOMIC_RELAXED) ||
                __atomic_load_n(&cpu->smc_overflow, __ATOMIC_ACQUIRE)) {
                break;
            }
        }
        prev = s;
    }

    if (total_insns > 0u && all_pure_poll)
        cpu->last_jit_pure_poll = 1u;
    return total_insns;
}

#else

typedef int sparc_jit_unused_tu_t;

#endif /* SPARC_HAS_ARM64_JIT */
