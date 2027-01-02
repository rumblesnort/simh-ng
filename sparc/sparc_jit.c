/* sparc_jit.c: Optional ARM64 basic-block JIT for SPARC v9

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
typedef char sparc_utlb_ibits_check[(SPARC_UTLB_I_BITS >= 1u && SPARC_UTLB_I_BITS <= 16u) ? 1 : -1];
typedef char sparc_utlb_dbits_check[(SPARC_UTLB_D_BITS >= 1u && SPARC_UTLB_D_BITS <= 16u) ? 1 : -1];

/*
 * ARM64 register conventions for SPARC JIT slices and chained blocks:
 *   x0..x5    : outer entry args (cpu, max_budget, exec_count_out, cur_vpage,
 *               cur_ppage, ctx_win_key); x0 returns total_insns on slice exit
 *   x9..x15   : caller-saved temporaries
 *   x19       : pinned SPARC_CPU *cpu (live across entire chained slice)
 *   x20..x26  : up to 7 hot guest regs (1..31, or globals 1..7 if block has SAVE/RESTORE)
 *   x27       : pinned &cpu->regwin[(cwp + 1) & 7][0] (%o0..%o7 base, live across chain)
 *   x28       : pinned &cpu->regwin[cwp & 7][0] (%i0..%i7, %l0..%l7 base, live across chain)
 *   x29, x30  : FP, LR
 *
 * Slice stack frame (160 bytes, 16-byte aligned):
 *   [sp, #96]  : scratch (branch condition)
 *   [sp, #100] : uint32 total_insns
 *   [sp, #104] : int32  rem_budget
 *   [sp, #108] : uint32 chain_exec_count
 *   [sp, #112] : uint64 cur_vpage
 *   [sp, #120] : uint64 cur_ppage
 *   [sp, #128] : uint32 entry_pstate
 *   [sp, #132] : uint32 ctx_win_key ([15:0]=ctx_key, [23:16]=win_key)
 *   [sp, #136] : SPARC_JIT_STATE *st
 *   [sp, #144] : uint32 *exec_count_out
 */
#define JIT_FRAME_SIZE     160u
#define JIT_OFF_BRCOND     96u
#define JIT_OFF_TOTAL      100u
#define JIT_OFF_BUDGET     104u
#define JIT_OFF_EXECCNT    108u
#define JIT_OFF_VPAGE      112u
#define JIT_OFF_PPAGE      120u
#define JIT_OFF_PSTATE     128u
#define JIT_OFF_CTXWIN     132u
#define JIT_OFF_STATE      136u
#define JIT_OFF_EXECOUT    144u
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

typedef uint32 (*sparc_jit_fn)(SPARC_CPU *cpu, int32 max_budget,
                               uint32 *exec_count_out,
                               t_uint64 cur_vpage, t_uint64 cur_ppage,
                               uint32 ctx_win_key);

/* Deduplicate 13-bit primary_ctx out of the JIT block key while preserving
 * priv (bit 13), bypass (bit 14), and win_key (gbank[1:0] | am[2]) ([23:16]).
 * Live ctx_key stays in JIT_OFF_CTXWIN for exact uTLB checks. */
#define SPARC_JIT_MODE_KEY(ctx_key) ((uint16)((ctx_key) & 0x6000u))
#define SPARC_JIT_PACK_TAG(gen, win_key, ctx_key) \
    (((t_uint64)(gen) << 32) | ((t_uint64)(win_key) << 16) | (t_uint64)SPARC_JIT_MODE_KEY(ctx_key))
#define SPARC_JIT_FLAG_PURE_POLL  0x01u
#define SPARC_JIT_FLAG_PATCHED0   0x02u
#define SPARC_JIT_FLAG_PATCHED1   0x04u
#define SPARC_JIT_BLOCK_MAX_BYTES 16384u

typedef struct SPARC_JIT_SLOT {
    t_uint64     vpage;              /* offset  0 */
    t_uint64     ppage;              /* offset  8 */
    t_uint64     start_pc;           /* offset 16 */
    sparc_jit_fn entry;              /* offset 24: C-ABI outer slice entry */
    void        *chain_entry;        /* offset 32: fast inner chained entry */
    t_uint64     tag;                /* offset 40: ((gen << 32) | (win_key << 16) | mode_key) */
    uint16       hits;               /* offset 48 */
    uint16       code_bytes;         /* offset 50: compiled guest range length (max 256 bytes) */
    uint8        flags;              /* offset 52: bit 0=pure_poll, bit 1=patched0, bit 2=patched1 */
    uint8        pad[3];             /* offset 53..55 */
    uint32       direct_exit_off[2]; /* offset 56..63: byte offsets in st->arena of patchable B */
} SPARC_JIT_SLOT;

typedef char sparc_jit_slot_sz_check[(sizeof(SPARC_JIT_SLOT) == 64) ? 1 : -1];

struct SPARC_JIT_STATE {
    uint8          *arena;
    uint8          *arena_rw;
#if SPARC_JIT_USE_MEMFD
    int             memfd;
    t_bool          using_memfd;
#endif
    uint32          arena_init_used;
    uint32          arena_used;
    uint32          slice_exit_off;
    uint32          trampoline_off;
    uint32          gen;
    SPARC_JIT_SLOT  cache[SPARC_JIT_CACHE_SIZE];
    t_uint64        direct_target[SPARC_JIT_CACHE_SIZE][2];
    int32           page_head[JIT_BITMAP_PAGES];
    int32           slot_prev[SPARC_JIT_CACHE_SIZE];
    int32           slot_next[SPARC_JIT_CACHE_SIZE];
    int32           slot_pidx[SPARC_JIT_CACHE_SIZE];
    t_uint64        stat_compiled;
    t_uint64        stat_exec;
    t_uint64        stat_insns;
    t_uint64        stat_invals;
    t_uint64        stat_arena_resets;
    t_bool          index_inited;
};

/*
 * Shared atomic page-presence bitmap + 128-byte sub-page mask (64 bits per 8 KB
 * page) + per-page live-block refcount for SMC and async DMA coherency.
 * The sub-page mask filters out false sharing when guest data/stack lives on
 * the same 8 KB page as compiled code, avoiding O(SPARC_JIT_CACHE_SIZE)
 * smc_ring scans on unrelated writes.
 */
static t_uint64 jit_code_bitmap[JIT_BITMAP_WORDS];
static t_uint64 jit_subpage_bitmap[JIT_BITMAP_PAGES];
static uint16   jit_page_refcnt[JIT_BITMAP_PAGES];

static SIM_INLINE t_uint64 jit_subpage_mask(uint32 off0, uint32 off1)
{
    uint32 b0 = (off0 >> 7) & 63u;
    uint32 b1 = (off1 >> 7) & 63u;
    uint32 width = (b1 >= b0) ? (b1 - b0 + 1u) : 64u;
    t_uint64 m = (width >= 64u) ? ~0ULL : ((1ULL << width) - 1ULL);
    return m << b0;
}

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

static void jit_write_end(struct SPARC_JIT_STATE *st, void *rx_start,
                          size_t protect_len, size_t icache_len)
{
#if SPARC_OS_APPLE
    (void)st;
    (void)protect_len;
    pthread_jit_write_protect_np(1);
    if (icache_len > 0u)
        sys_icache_invalidate(rx_start, icache_len);
#elif SPARC_OS_LINUX
#if SPARC_JIT_USE_MEMFD
    if (st->using_memfd) {
        (void)protect_len;
        if (icache_len > 0u)
            __builtin___clear_cache((char *)rx_start, (char *)rx_start + icache_len);
        return;
    }
#else
    (void)st;
#endif
    uintptr_t ps = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a0 = (uintptr_t)rx_start & ~(ps - 1u);
    uintptr_t a1 = ((uintptr_t)rx_start + protect_len + ps - 1u) & ~(ps - 1u);
    mprotect((void *)a0, (size_t)(a1 - a0), PROT_READ | PROT_EXEC);
    if (icache_len > 0u)
        __builtin___clear_cache((char *)rx_start, (char *)rx_start + icache_len);
#endif
}

static void jit_patch_branch_site(struct SPARC_JIT_STATE *st, uint32 exit_off, uint32 target_off)
{
    int32 rel = (int32)((t_int64)target_off - (t_int64)exit_off) / 4;
    uint32 *p_rx = (uint32 *)(st->arena + exit_off);
    uint32 *p_rw = (uint32 *)(st->arena_rw + exit_off);
    jit_write_begin(st, p_rx, 4u);
    *p_rw = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
    jit_write_end(st, p_rx, 4u, 4u);
}

static void jit_page_ref_dec(uint32 p)
{
    uint16 prev;
    if (p >= JIT_BITMAP_PAGES)
        return;
    prev = __atomic_fetch_sub(&jit_page_refcnt[p], 1u, __ATOMIC_ACQ_REL);
    if (prev == 1u) {
        JIT_BITMAP_LOCK();
        if (__atomic_load_n(&jit_page_refcnt[p], __ATOMIC_ACQUIRE) == 0u) {
            __atomic_store_n(&jit_subpage_bitmap[p], 0ULL, __ATOMIC_RELEASE);
            __atomic_fetch_and(&jit_code_bitmap[p >> 6], ~(1ULL << (p & 63u)), __ATOMIC_ACQ_REL);
        }
        JIT_BITMAP_UNLOCK();
    }
}

static void jit_reset_page_index(struct SPARC_JIT_STATE *st)
{
    if (st->index_inited) {
        uint32 i;
        for (i = 0u; i < SPARC_JIT_CACHE_SIZE; i++) {
            int32 p = st->slot_pidx[i];
            if (p >= 0)
                jit_page_ref_dec((uint32)p);
        }
    }
    memset(st->page_head, 0xFF, sizeof(st->page_head));
    memset(st->slot_prev, 0xFF, sizeof(st->slot_prev));
    memset(st->slot_next, 0xFF, sizeof(st->slot_next));
    memset(st->slot_pidx, 0xFF, sizeof(st->slot_pidx));
    memset(st->direct_target, 0, sizeof(st->direct_target));
    st->index_inited = TRUE;
}

static void jit_slot_unlink(struct SPARC_JIT_STATE *st, int32 idx)
{
    int32 p = st->slot_pidx[idx];
    int32 prev, next;
    if (p < 0)
        return;
    prev = st->slot_prev[idx];
    next = st->slot_next[idx];
    if (prev >= 0)
        st->slot_next[prev] = next;
    else
        st->page_head[p] = next;
    if (next >= 0)
        st->slot_prev[next] = prev;
    st->slot_prev[idx] = -1;
    st->slot_next[idx] = -1;
    st->slot_pidx[idx] = -1;
    jit_page_ref_dec((uint32)p);
}

static void jit_slot_link(struct SPARC_JIT_STATE *st, int32 idx, uint32 p)
{
    int32 head;
    if (p >= JIT_BITMAP_PAGES)
        return;
    if (st->slot_pidx[idx] >= 0)
        jit_slot_unlink(st, idx);
    __atomic_fetch_add(&jit_page_refcnt[p], 1u, __ATOMIC_ACQ_REL);
    head = st->page_head[p];
    st->slot_prev[idx] = -1;
    st->slot_next[idx] = head;
    st->slot_pidx[idx] = (int32)p;
    if (head >= 0)
        st->slot_prev[head] = idx;
    st->page_head[p] = idx;
}

/* Evict one compiled slot and unpatch any same-page direct branches targeting it. */
static void jit_evict_slot(struct SPARC_JIT_STATE *st, int32 idx)
{
    SPARC_JIT_SLOT *s = &st->cache[idx];
    int32 p = st->slot_pidx[idx];
    t_uint64 dead_pc = s->start_pc;
    t_uint64 dead_tag = s->tag;
    t_bool had_code = (s->entry != NULL);

    jit_slot_unlink(st, idx);
    s->entry = NULL;
    s->chain_entry = NULL;
    s->flags = 0u;
    s->direct_exit_off[0] = 0u;
    s->direct_exit_off[1] = 0u;
    st->direct_target[idx][0] = 0ULL;
    st->direct_target[idx][1] = 0ULL;
    s->hits = 0u;
    s->code_bytes = 0u;

    if (had_code && p >= 0) {
        int32 k;
        for (k = st->page_head[p]; k >= 0; k = st->slot_next[k]) {
            SPARC_JIT_SLOT *caller = &st->cache[k];
            uint32 e;
            if (caller->tag != dead_tag)
                continue;
            for (e = 0u; e < 2u; e++) {
                uint8 pbit = (uint8)(SPARC_JIT_FLAG_PATCHED0 << e);
                if ((caller->flags & pbit) &&
                    caller->direct_exit_off[e] != 0u &&
                    st->direct_target[k][e] == dead_pc) {
                    jit_patch_branch_site(st, caller->direct_exit_off[e], st->trampoline_off);
                    caller->flags &= (uint8)~pbit;
                }
            }
        }
    }
}

static void jit_clear_bitmap_all(void)
{
    uint32 i;
    JIT_BITMAP_LOCK();
    for (i = 0; i < JIT_BITMAP_WORDS; i++) {
        t_uint64 word = __atomic_load_n(&jit_code_bitmap[i], __ATOMIC_RELAXED);
        if (word != 0ULL) {
            uint32 b;
            for (b = 0u; b < 64u; b++) {
                if (word & (1ULL << b))
                    __atomic_store_n(&jit_subpage_bitmap[(i << 6) + b], 0ULL, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&jit_code_bitmap[i], 0ULL, __ATOMIC_RELEASE);
        }
    }
    JIT_BITMAP_UNLOCK();
}

static void emit_shared_stubs(struct SPARC_JIT_STATE *st);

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
        st->arena_init_used = 0u;
    }
    if (st->arena != NULL && st->arena_init_used == 0u)
        emit_shared_stubs(st);
    st->arena_used = st->arena_init_used;
    st->gen = 1u;
    memset(st->cache, 0, sizeof(st->cache));
    jit_reset_page_index(st);
    cpu->smc_head = 0u;
    cpu->smc_tail = 0u;
    cpu->smc_overflow = 0u;
    /* Only clear shared SMC bitmap on CPU 0 reset when SMP is inactive. */
    if (cpu == &sparc_cpus[0] && !__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED))
        jit_clear_bitmap_all();
}

void sparc_jit_invalidate_all(SPARC_CPU *cpu)
{
    struct SPARC_JIT_STATE *st;
    if (cpu == NULL || cpu->jit == NULL)
        return;
    st = cpu->jit;
    st->stat_invals++;
    st->arena_used = st->arena_init_used;
    st->gen++;
    if (st->gen == 0u)
        st->gen = 1u;
    memset(st->cache, 0, sizeof(st->cache));
    jit_reset_page_index(st);
    /* Never clear shared bitmap while other vCPUs may hold live compiled blocks. */
    if (sparc_ncpus <= 1u)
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
    if (st == NULL || len == 0)
        return;
    end = pa + len - 1ULL;
    p0 = pa >> SPARC_PAGE_SHIFT;
    p1 = end >> SPARC_PAGE_SHIFT;
    if (p0 >= JIT_BITMAP_PAGES)
        return;
    if (p1 >= JIT_BITMAP_PAGES)
        p1 = JIT_BITMAP_PAGES - 1ULL;
    /* O(blocks_on_page) invalidation via per-physical-page intrusive list. */
    for (p = p0; p <= p1; p++) {
        int32 idx = st->page_head[p];
        t_bool page_changed = FALSE;
        t_uint64 live_mask = 0ULL;
        if (idx < 0)
            continue;
        while (idx >= 0) {
            int32 next_idx = st->slot_next[idx];
            SPARC_JIT_SLOT *s = &st->cache[idx];
            if (s->entry == NULL || (uint32)(s->tag >> 32) != st->gen) {
                jit_evict_slot(st, idx);
                page_changed = TRUE;
            } else {
                t_uint64 c_start = s->ppage + (s->start_pc & SPARC_PAGE_MASK);
                t_uint64 c_end = c_start + (t_uint64)s->code_bytes - 1ULL;
                if (c_start <= end && c_end >= pa) {
                    jit_evict_slot(st, idx);
                    page_changed = TRUE;
                    any_evicted = TRUE;
                } else {
                    uint32 off0 = (uint32)(s->start_pc & SPARC_PAGE_MASK);
                    uint32 off1 = off0 + (uint32)s->code_bytes - 1u;
                    live_mask |= jit_subpage_mask(off0, off1);
                }
            }
            idx = next_idx;
        }
        if (page_changed && sparc_ncpus <= 1u) {
            JIT_BITMAP_LOCK();
            __atomic_store_n(&jit_subpage_bitmap[p], live_mask, __ATOMIC_RELEASE);
            if (live_mask == 0ULL)
                __atomic_fetch_and(&jit_code_bitmap[p >> 6], ~(1ULL << (p & 63u)), __ATOMIC_ACQ_REL);
            JIT_BITMAP_UNLOCK();
        }
    }
    if (any_evicted)
        st->stat_invals++;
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
        cpu->idle_mmio_seq++;
        sparc_jit_invalidate_all(cpu);
        return;
    }
    tail = __atomic_load_n(&cpu->smc_tail, __ATOMIC_RELAXED);
    head = __atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE);
    if (tail != head)
        cpu->idle_mmio_seq++;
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
            t_uint64 pbase = p << SPARC_PAGE_SHIFT;
            uint32 off0 = (pa > pbase) ? (uint32)(pa - pbase) : 0u;
            uint32 off1 = (end < (pbase + SPARC_PAGE_MASK))
                              ? (uint32)(end - pbase) : (uint32)SPARC_PAGE_MASK;
            t_uint64 sub = __atomic_load_n(&jit_subpage_bitmap[p], __ATOMIC_ACQUIRE);
            if (sub & jit_subpage_mask(off0, off1)) {
                hit = TRUE;
                break;
            }
        }
    }
    if (!hit)
        return;
    /* Broadcast invalidation to every configured vCPU's smc_ring (multi-producer safe). */
    JIT_BITMAP_LOCK();
    {
        uint32 ci;
        uint32 n = (sparc_ncpus > SPARC_MAX_CPUS) ? SPARC_MAX_CPUS : sparc_ncpus;
        if (n == 0u) n = 1u;
        for (ci = 0u; ci < n; ci++) {
            SPARC_CPU *tc = &sparc_cpus[ci];
            head = __atomic_load_n(&tc->smc_head, __ATOMIC_RELAXED);
            tail = __atomic_load_n(&tc->smc_tail, __ATOMIC_ACQUIRE);
            if (head != tail) {
                /* Coalesce overlapping or adjacent same-page SMC invalidations. */
                SPARC_SMC_INVAL_ENTRY *last = &tc->smc_ring[(head - 1u) & SPARC_SMC_RING_MASK];
                t_uint64 last_p0 = last->pa >> SPARC_PAGE_SHIFT;
                t_uint64 last_end = last->pa + last->len - 1ULL;
                if (last_p0 == p0 && (p1 == p0) &&
                    pa <= last_end + 1ULL && end + 1ULL >= last->pa) {
                    t_uint64 new_pa = (pa < last->pa) ? pa : last->pa;
                    t_uint64 new_end = (end > last_end) ? end : last_end;
                    last->pa = new_pa;
                    last->len = new_end - new_pa + 1ULL;
                    __atomic_store_n(&tc->irq_dirty, 1u, __ATOMIC_RELEASE);
                    continue;
                }
            }
            if ((uint32)(head - tail) >= SPARC_SMC_RING_SIZE) {
                __atomic_store_n(&tc->smc_overflow, 1u, __ATOMIC_RELEASE);
            } else {
                tc->smc_ring[head & SPARC_SMC_RING_MASK].pa = pa;
                tc->smc_ring[head & SPARC_SMC_RING_MASK].len = len;
                __atomic_store_n(&tc->smc_head, head + 1u, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&tc->irq_dirty, 1u, __ATOMIC_RELEASE);
        }
    }
    JIT_BITMAP_UNLOCK();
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

#define SPARC_JIT_MAX_BAILS 512u

typedef struct {
    uint32  *buf;
    uint32   len;
    uint32   cap;
    uint32   gbank;
    t_bool   am_mode;
    t_bool   priv_mode;
    t_bool   bypass_mode;
    t_bool   pef_mode;
    t_bool   smp_mode;
    uint32   code_base_off;      /* byte offset of this block in st->arena */
    uint32   slice_exit_off;     /* byte offset of shared slice_exit stub */
    uint32   trampoline_off;     /* byte offset of shared trampoline stub */
    uint32   direct_exit_off[2]; /* byte offsets of patchable B trampoline (0 if none) */
    t_uint64 direct_target[2];   /* static target PCs (0 if dynamic) */
    t_uint64 block_start_pc;
    t_bool   is_pure_poll;
    int8     gpr_map[32];
    uint32   mapped_mask;
    uint32   written_mask;
    uint32   bail_patches[SPARC_JIT_MAX_BAILS];
    t_uint64 bail_pcs[SPARC_JIT_MAX_BAILS];
    t_uint64 bail_npcs[SPARC_JIT_MAX_BAILS];
    uint32   bail_insns[SPARC_JIT_MAX_BAILS];
    uint8    bail_keep_npc[SPARC_JIT_MAX_BAILS];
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

static SIM_INLINE void patch_or(JIT_CTX *j, uint32 idx, uint32 bits)
{
    if (idx < j->cap)
        j->buf[idx] |= bits;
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
    if (j->am_mode) {
        bail_pc &= 0xFFFFFFFFULL;
        bail_npc &= 0xFFFFFFFFULL;
    }
    if (j->bail_count < SPARC_JIT_MAX_BAILS) {
        j->bail_patches[j->bail_count] = j->len;
        j->bail_pcs[j->bail_count] = bail_pc;
        j->bail_npcs[j->bail_count] = bail_npc;
        j->bail_insns[j->bail_count] = executed;
        j->bail_keep_npc[j->bail_count] = 0u;
        j->bail_count++;
    } else {
        j->overflow = TRUE;
    }
    emit32(j, 0x54000000u | cond);
}

static void emit_bail_bcond_keep_npc(JIT_CTX *j, uint32 cond, t_uint64 bail_pc,
                                     uint32 executed)
{
    if (j->am_mode)
        bail_pc &= 0xFFFFFFFFULL;
    if (j->bail_count < SPARC_JIT_MAX_BAILS) {
        j->bail_patches[j->bail_count] = j->len;
        j->bail_pcs[j->bail_count] = bail_pc;
        j->bail_npcs[j->bail_count] = 0ULL;
        j->bail_insns[j->bail_count] = executed;
        j->bail_keep_npc[j->bail_count] = 1u;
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

static void emit_ldr64_sp(JIT_CTX *j, uint32 rt, uint32 off)
{
    emit32(j, 0xF94003E0u | ((off >> 3) << 10) | rt);
}

static void emit_str64_sp(JIT_CTX *j, uint32 rt, uint32 off)
{
    emit32(j, 0xF90003E0u | ((off >> 3) << 10) | rt);
}

static void emit_ldr32_sp(JIT_CTX *j, uint32 wt, uint32 off)
{
    emit32(j, 0xB94003E0u | ((off >> 2) << 10) | wt);
}

static void emit_str32_sp(JIT_CTX *j, uint32 wt, uint32 off)
{
    emit32(j, 0xB90003E0u | ((off >> 2) << 10) | wt);
}

static void emit_ldrb_off(JIT_CTX *j, uint32 wt, uint32 rn, uint32 off)
{
    if (off <= 0xFFFu) {
        emit32(j, 0x39400000u | (off << 10) | (rn << 5) | wt);
    } else {
        emit_add_imm(j, A64_X14, rn, off);
        emit32(j, 0x39400000u | (A64_X14 << 5) | wt);
    }
}

static void emit_ldrh_off(JIT_CTX *j, uint32 wt, uint32 rn, uint32 off)
{
    if ((off & 1u) == 0u && (off >> 1) <= 0xFFFu) {
        emit32(j, 0x79400000u | ((off >> 1) << 10) | (rn << 5) | wt);
    } else {
        emit_add_imm(j, A64_X14, rn, off);
        emit32(j, 0x79400000u | (A64_X14 << 5) | wt);
    }
}

static void emit_b_abs(JIT_CTX *j, uint32 target_off)
{
    uint32 cur_off = j->code_base_off + j->len * 4u;
    int32 rel = (int32)((t_int64)target_off - (t_int64)cur_off) / 4;
    emit32(j, 0x14000000u | ((uint32)rel & 0x03FFFFFFu));
}

static void emit_bcond_abs(JIT_CTX *j, uint32 cond, uint32 target_off)
{
    uint32 cur_off = j->code_base_off + j->len * 4u;
    int32 rel = (int32)((t_int64)target_off - (t_int64)cur_off) / 4;
    emit32(j, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | cond);
}

static void emit_epilogue_bail(JIT_CTX *j, uint32 wmask, uint32 ret_insns)
{
    uint32 r;
    for (r = 1u; r < 32u; r++) {
        if ((wmask & (1u << r)) && j->gpr_map[r] >= 0) {
            emit_store_guest_reg(j, (uint32)j->gpr_map[r], r);
        }
    }
    if (ret_insns > 0u) {
        emit_ldr32_sp(j, A64_X12, JIT_OFF_TOTAL);
        emit32(j, 0x1100018Cu | (ret_insns << 10)); /* add w12, w12, #ret_insns */
        emit_str32_sp(j, A64_X12, JIT_OFF_TOTAL);
        emit_ldr32_sp(j, A64_X12, JIT_OFF_EXECCNT);
        emit32(j, 0x1100058Cu); /* add w12, w12, #1 */
        emit_str32_sp(j, A64_X12, JIT_OFF_EXECCNT);
    }
    emit_b_abs(j, j->slice_exit_off);
}

/*
 * Emit block exit that chains to the next block via either patchable direct
 * branch(es) (for statically known targets) or the shared 2-way cache trampoline.
 * Expects x9 to hold target_pc (cpu->pc and cpu->npc already updated).
 * When has_dual_targets is TRUE, [sp, #JIT_OFF_BRCOND] selects edge 0 (taken, !=0)
 * vs edge 1 (fallthrough, ==0).
 */
static void emit_block_chain_exit(JIT_CTX *j, uint32 wmask, uint32 ret_insns,
                                  t_bool has_static0, t_uint64 target0,
                                  t_bool has_dual, t_uint64 target1)
{
    uint32 r;
    for (r = 1u; r < 32u; r++) {
        if ((wmask & (1u << r)) && j->gpr_map[r] >= 0) {
            emit_store_guest_reg(j, (uint32)j->gpr_map[r], r);
        }
    }
    /* Update total_insns, rem_budget, and chain_exec_count */
    emit_ldr32_sp(j, A64_X12, JIT_OFF_TOTAL);
    emit32(j, 0x1100018Cu | (ret_insns << 10)); /* add w12, w12, #ret_insns */
    emit_str32_sp(j, A64_X12, JIT_OFF_TOTAL);

    emit_ldr32_sp(j, A64_X12, JIT_OFF_BUDGET);
    emit32(j, 0x5100018Cu | (ret_insns << 10)); /* sub w12, w12, #ret_insns */
    emit_str32_sp(j, A64_X12, JIT_OFF_BUDGET);

    emit_ldr32_sp(j, A64_X13, JIT_OFF_EXECCNT);
    emit32(j, 0x110005ADu); /* add w13, w13, #1 */
    emit_str32_sp(j, A64_X13, JIT_OFF_EXECCNT);

    /* Check rem_budget >= SPARC_JIT_MAX_INSNS (w12 still holds rem_budget).
     * Use short skip + B imm26 (+-128 MB) because slice_exit may be >1 MB away. */
    emit32(j, 0x7100019Fu | (SPARC_JIT_MAX_INSNS << 10)); /* cmp w12, #MAX_INSNS */
    emit32(j, 0x5400004Au); /* b.ge +8 (skip B imm26) */
    emit_b_abs(j, j->slice_exit_off);

    /* Check !cpu->irq_dirty (single 1-insn load off x19) */
    emit_ldr32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, irq_dirty));
    emit32(j, 0x3400004Du); /* cbz w13, +8 (skip B imm26) */
    emit_b_abs(j, j->slice_exit_off);

    if (has_dual) {
        emit32(j, 0xB94063ECu); /* ldr w12, [sp, #JIT_OFF_BRCOND] */
        emit32(j, 0x3400004Cu); /* cbz w12, +8 (fallthrough edge) */
        j->direct_exit_off[0] = j->code_base_off + j->len * 4u;
        j->direct_target[0] = target0;
        emit_b_abs(j, j->trampoline_off);
        j->direct_exit_off[1] = j->code_base_off + j->len * 4u;
        j->direct_target[1] = target1;
        emit_b_abs(j, j->trampoline_off);
    } else {
        if (has_static0) {
            j->direct_exit_off[0] = j->code_base_off + j->len * 4u;
            j->direct_target[0] = target0;
        }
        emit_b_abs(j, j->trampoline_off);
    }
}

/*
 * Emit shared slice_exit and 2-way cache-lookup trampoline at offset 0 of
 * st->arena. Called once per arena allocation; preserved across invalidations.
 */
static void emit_shared_stubs(struct SPARC_JIT_STATE *st)
{
    JIT_CTX j;
    uint32 way;
    uint32 *dst_rx = (uint32 *)st->arena;
    uint32 *dst_rw = (uint32 *)st->arena_rw;
    uint32 vpage_ok_patch;

    memset(&j, 0, sizeof(j));
    j.buf = dst_rw;
    j.cap = 256u;
    j.code_base_off = 0u;
    st->slice_exit_off = 0u;

    jit_write_begin(st, dst_rx, 1024u);

    /* --- slice_exit (offset 0) --- */
    emit_ldr64_sp(&j, A64_X12, JIT_OFF_EXECOUT);
    emit32(&j, 0xB400006Cu); /* cbz x12, +12 (skip 2 insns to ldr w0) */
    emit_ldr32_sp(&j, A64_X13, JIT_OFF_EXECCNT);
    emit32(&j, 0xB900018Du); /* str w13, [x12] */
    emit_ldr32_sp(&j, A64_X0, JIT_OFF_TOTAL);
    emit32(&j, 0xA94153F3u); /* ldp x19, x20, [sp, #16] */
    emit32(&j, 0xA9425BF5u); /* ldp x21, x22, [sp, #32] */
    emit32(&j, 0xA94363F7u); /* ldp x23, x24, [sp, #48] */
    emit32(&j, 0xA9446BF9u); /* ldp x25, x26, [sp, #64] */
    emit32(&j, 0xA94573FBu); /* ldp x27, x28, [sp, #80] */
    emit32(&j, 0xA8CA7BFDu); /* ldp x29, x30, [sp], #160 */
    emit32(&j, 0xD65F03C0u); /* ret */

    /* --- shared trampoline (x9 = target_pc, x19 = cpu, x27/x28 live) --- */
    st->trampoline_off = j.len * 4u;

    /* Check cpu->pstate == entry_pstate */
    emit_ldr32_off(&j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, pstate));
    emit_ldr32_sp(&j, A64_X13, JIT_OFF_PSTATE);
    emit32(&j, 0x6B0D019Fu); /* cmp w12, w13 */
    emit_bcond_abs(&j, A64_COND_NE, st->slice_exit_off);

    /* Check target vpage against cached cur_vpage; cross-page via utlb_ifetch[uidx] */
    emit32(&j, 0x9273C92Au); /* and x10, x9, #~0x1FFF */
    emit_ldr64_sp(&j, A64_X11, JIT_OFF_VPAGE);
    emit32(&j, 0xEB0B015Fu); /* cmp x10, x11 */
    vpage_ok_patch = j.len;
    emit32(&j, 0x54000000u | A64_COND_EQ); /* b.eq .vpage_ok */

    emit32(&j, 0xD34D014Cu | ((13u + SPARC_UTLB_I_BITS - 1u) << 10)); /* ubfx x12, x10, #13, #SPARC_UTLB_I_BITS */
    emit_add_imm(&j, A64_X14, A64_X19, (uint32)offsetof(SPARC_CPU, utlb_ifetch[0]));
    emit32(&j, 0x8B0C15CEu); /* add x14, x14, x12, lsl #5 (sizeof(SPARC_UTLB_ENTRY)==32) */

    emit_ldr32_off(&j, A64_X12, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, gen));
    emit_ldr32_off(&j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, utlb_igen));
    emit32(&j, 0x6B0D019Fu); /* cmp w12, w13 */
    emit_bcond_abs(&j, A64_COND_NE, st->slice_exit_off);

    emit_ldrh_off(&j, A64_X12, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, ctx_key));
    emit_ldr32_sp(&j, A64_X13, JIT_OFF_CTXWIN);
    emit32(&j, 0x12003DADu); /* and w13, w13, #0xFFFF */
    emit32(&j, 0x6B0D019Fu); /* cmp w12, w13 */
    emit_bcond_abs(&j, A64_COND_NE, st->slice_exit_off);

    emit_ldr64_off(&j, A64_X12, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, vpn_tag));
    emit32(&j, 0xEB0A019Fu); /* cmp x12, x10 */
    emit_bcond_abs(&j, A64_COND_NE, st->slice_exit_off);

    emit_ldr64_off(&j, A64_X12, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, host_page));
    emit32(&j, 0xEB1F019Fu); /* cmp x12, xzr */
    emit_bcond_abs(&j, A64_COND_EQ, st->slice_exit_off);

    emit_ldr64_off(&j, A64_X11, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, phys_page));
    emit_ldr64_off(&j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, ram_size_bytes));
    emit32(&j, 0xEB0C017Fu); /* cmp x11, x12 */
    emit_bcond_abs(&j, A64_COND_CS, st->slice_exit_off); /* b.hs slice_exit */

    emit_str64_sp(&j, A64_X10, JIT_OFF_VPAGE);
    emit_str64_sp(&j, A64_X11, JIT_OFF_PPAGE);
    {
        uint32 have_ppage_patch = j.len;
        emit32(&j, 0x14000000u); /* b .have_ppage */
        /* .vpage_ok: */
        patch_or(&j, vpage_ok_patch, ((uint32)(j.len - vpage_ok_patch) & 0x7FFFFu) << 5);
        emit_ldr64_sp(&j, A64_X11, JIT_OFF_PPAGE);
        /* .have_ppage: */
        patch_or(&j, have_ppage_patch, ((uint32)(j.len - have_ppage_patch) & 0x03FFFFFFu));
    }

    /* Probe 2-way cache bucket using packed 64-bit tag ((gen<<32)|(win_key<<16)|mode_key) */
    emit_ldr64_sp(&j, A64_X14, JIT_OFF_STATE);
    emit_ldr32_off(&j, A64_X15, A64_X14, (uint32)offsetof(struct SPARC_JIT_STATE, gen));
    emit_ldr32_sp(&j, A64_X10, JIT_OFF_CTXWIN);
    emit_mov_imm64(&j, A64_X13, 0x00FF6000ULL);
    emit32(&j, 0x0A0D014Au); /* and w10, w10, w13 (keep win_key + priv + bypass; drop primary_ctx) */
    emit32(&j, 0xAA0F814Fu); /* orr x15, x10, x15, lsl #32 */

    emit32(&j, 0xD342FD2Cu); /* lsr x12, x9, #2 */
    emit32(&j, 0xCA49358Cu); /* eor x12, x12, x9, lsr #13 */
    emit_mov_imm64(&j, A64_X13, (t_uint64)(SPARC_JIT_CACHE_SETS - 1u));
    emit32(&j, 0x8A0D018Cu); /* and x12, x12, x13 */
    emit_add_imm(&j, A64_X13, A64_X14, (uint32)offsetof(struct SPARC_JIT_STATE, cache[0]));
    /* sizeof(SPARC_JIT_SLOT)==64; 4 ways = 256 bytes (lsl #8) */
    emit32(&j, 0x8B0C21ADu); /* add x13, x13, x12, lsl #8 */

    for (way = 0u; way < SPARC_JIT_CACHE_WAYS; way++) {
        uint32 miss_patches[4];
        uint32 m = 0u;

        emit_ldr64_off(&j, A64_X12, A64_X13, (uint32)offsetof(SPARC_JIT_SLOT, tag));
        emit32(&j, 0xEB0F019Fu); /* cmp x12, x15 */
        miss_patches[m++] = j.len; emit32(&j, 0x54000000u | A64_COND_NE);

        emit_ldr64_off(&j, A64_X12, A64_X13, (uint32)offsetof(SPARC_JIT_SLOT, start_pc));
        emit32(&j, 0xEB09019Fu); /* cmp x12, x9 */
        miss_patches[m++] = j.len; emit32(&j, 0x54000000u | A64_COND_NE);

        emit_ldr64_off(&j, A64_X12, A64_X13, (uint32)offsetof(SPARC_JIT_SLOT, ppage));
        emit32(&j, 0xEB0B019Fu); /* cmp x12, x11 */
        miss_patches[m++] = j.len; emit32(&j, 0x54000000u | A64_COND_NE);

        emit_ldr64_off(&j, A64_X12, A64_X13, (uint32)offsetof(SPARC_JIT_SLOT, chain_entry));
        miss_patches[m++] = j.len; emit32(&j, 0xB400000Cu); /* cbz x12, .next_way */

        emit32(&j, 0xD61F0180u); /* br x12 -> jump directly to chain_entry! */

        /* .next_way: */
        {
            uint32 k;
            for (k = 0u; k < m; k++)
                patch_or(&j, miss_patches[k], ((uint32)(j.len - miss_patches[k]) & 0x7FFFFu) << 5);
        }
        if (way + 1u < SPARC_JIT_CACHE_WAYS)
            emit_add_imm(&j, A64_X13, A64_X13, (uint32)sizeof(SPARC_JIT_SLOT));
    }

    emit_b_abs(&j, st->slice_exit_off);

    jit_write_end(st, dst_rx, 1024u, (size_t)j.len * 4u);
    st->arena_init_used = ((j.len * 4u) + 15u) & ~15u;
}

/* --- Instruction Classification --- */

#define JIT_ASI_DEFAULT 0u /* non-ASI or ASI_P (0x80) */
#define JIT_ASI_NUCLEUS 1u /* ASI_N (0x04), requires priv_mode */
#define JIT_ASI_SECOND  2u /* ASI_S (0x81) */

static t_bool is_movcc_int(uint32 insn)
{
    if (SPARC_OP(insn) != 2u || SPARC_OP3(insn) != 0x2Cu)
        return FALSE;
    /* [SPARCV9] A.34: MOVcc integer conditions have cc2 (bit 18) == 1, cc0 (bit 11) == 0. */
    return (((insn >> 18) & 1u) == 1u) && (((insn >> 11) & 1u) == 0u);
}

static t_bool is_divx_insn(uint32 insn)
{
    uint32 op3 = SPARC_OP3(insn);
    return (SPARC_OP(insn) == 2u) && (op3 == 0x0Du || op3 == 0x2Du); /* UDIVX / SDIVX */
}

static t_bool is_jmpl_insn(uint32 insn)
{
    return (SPARC_OP(insn) == 2u) && (SPARC_OP3(insn) == 0x38u); /* JMPL / ret / retl */
}

static t_bool is_rd_asr_insn(uint32 insn)
{
    uint32 rs1;
    if (SPARC_OP(insn) != 2u || SPARC_OP3(insn) != 0x28u)
        return FALSE;
    rs1 = SPARC_RS1(insn);
    /* Y(0), CCR(2), ASI(3), TICK(4), PC(5), FPRS(6), MEMBAR/STBAR(15) */
    return (rs1 == 0u || rs1 == 2u || rs1 == 3u || rs1 == 4u ||
            rs1 == 5u || rs1 == 6u || rs1 == 15u);
}

static t_bool is_scalar_fp_insn(uint32 insn, t_bool pef_mode)
{
    uint32 opf;
    if (!pef_mode || SPARC_OP(insn) != 2u || SPARC_OP3(insn) != 0x34u)
        return FALSE;
    opf = SPARC_OPF(insn);
    switch (opf) {
    case 0x001: case 0x002: /* FMOVs/d */
    case 0x005: case 0x006: /* FNEGs/d */
    case 0x009: case 0x00A: /* FABSs/d */
    case 0x041: case 0x042: /* FADDs/d */
    case 0x045: case 0x046: /* FSUBs/d */
    case 0x049: case 0x04A: /* FMULs/d */
    case 0x04D: case 0x04E: /* FDIVs/d */
        return TRUE;
    default:
        return FALSE;
    }
}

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
        case 0x08: case 0x09: case 0x0C:
        case 0x10: case 0x11: case 0x12: case 0x13:
        case 0x14: case 0x15: case 0x16: case 0x17:
        case 0x18: case 0x1C:
        case 0x25: case 0x26: case 0x27:
        case 0x2F:
            return TRUE;
        case 0x28:
            /* MEMBAR/STBAR is a pure no-op in single-vCPU JIT (safe in delay slots). */
            return (SPARC_RS1(insn) == 15u);
        case 0x2C:
            return is_movcc_int(insn);
        default:
            return FALSE;
        }
    }
    return FALSE;
}

static t_bool decode_imm_asi_kind(uint32 insn, t_bool priv_mode, uint32 *asi_kind_out)
{
    uint32 imm_asi;
    if (SPARC_I(insn))
        return FALSE; /* %asi register is dynamic; bail to interpreter */
    imm_asi = SPARC_ASI(insn);
    if (imm_asi == ASI_P) {
        *asi_kind_out = JIT_ASI_DEFAULT;
        return TRUE;
    }
    if (imm_asi == ASI_N && priv_mode) {
        *asi_kind_out = JIT_ASI_NUCLEUS;
        return TRUE;
    }
    if (imm_asi == ASI_S) {
        *asi_kind_out = JIT_ASI_SECOND;
        return TRUE;
    }
    return FALSE;
}

static t_bool is_mem_insn_ex(uint32 insn, t_bool priv_mode, t_bool *is_store,
                             uint32 *width, t_bool *is_signed, uint32 *asi_kind)
{
    uint32 op3 = SPARC_OP3(insn);
    uint32 base_op3 = op3;
    if (SPARC_OP(insn) != 3u)
        return FALSE;
    *asi_kind = JIT_ASI_DEFAULT;
    if ((op3 & 0x10u) != 0u && op3 <= 0x1Eu) {
        if (!decode_imm_asi_kind(insn, priv_mode, asi_kind))
            return FALSE;
        base_op3 = op3 & ~0x10u;
    }
    switch (base_op3) {
    case 0x00: *is_store = FALSE; *width = 4u; *is_signed = FALSE; return TRUE; /* LDUW / LDUWA */
    case 0x01: *is_store = FALSE; *width = 1u; *is_signed = FALSE; return TRUE; /* LDUB / LDUBA */
    case 0x02: *is_store = FALSE; *width = 2u; *is_signed = FALSE; return TRUE; /* LDUH / LDUHA */
    case 0x04: *is_store = TRUE;  *width = 4u; *is_signed = FALSE; return TRUE; /* STW / STWA */
    case 0x05: *is_store = TRUE;  *width = 1u; *is_signed = FALSE; return TRUE; /* STB / STBA */
    case 0x06: *is_store = TRUE;  *width = 2u; *is_signed = FALSE; return TRUE; /* STH / STHA */
    case 0x08: *is_store = FALSE; *width = 4u; *is_signed = TRUE;  return TRUE; /* LDSW / LDSWA */
    case 0x09: *is_store = FALSE; *width = 1u; *is_signed = TRUE;  return TRUE; /* LDSB / LDSBA */
    case 0x0A: *is_store = FALSE; *width = 2u; *is_signed = TRUE;  return TRUE; /* LDSH / LDSHA */
    case 0x0B: *is_store = FALSE; *width = 8u; *is_signed = FALSE; return TRUE; /* LDX / LDXA */
    case 0x0E: *is_store = TRUE;  *width = 8u; *is_signed = FALSE; return TRUE; /* STX / STXA */
    default:   return FALSE;
    }
}

static t_bool is_ldd_std_insn(uint32 insn, t_bool *is_store)
{
    uint32 op3 = SPARC_OP3(insn);
    if (SPARC_OP(insn) != 3u)
        return FALSE;
    if (op3 == 0x03u) { *is_store = FALSE; return TRUE; } /* LDD */
    if (op3 == 0x07u) { *is_store = TRUE;  return TRUE; } /* STD */
    return FALSE;
}

static t_bool is_fp_mem_insn(uint32 insn, t_bool pef_mode, t_bool *is_store, t_bool *is_double)
{
    uint32 op3 = SPARC_OP3(insn);
    if (!pef_mode || SPARC_OP(insn) != 3u)
        return FALSE;
    switch (op3) {
    case 0x20: *is_store = FALSE; *is_double = FALSE; return TRUE; /* LDF */
    case 0x23: *is_store = FALSE; *is_double = TRUE;  return TRUE; /* LDDF */
    case 0x24: *is_store = TRUE;  *is_double = FALSE; return TRUE; /* STF */
    case 0x27: *is_store = TRUE;  *is_double = TRUE;  return TRUE; /* STDF */
    default:   return FALSE;
    }
}

static void emit_membar_barrier(JIT_CTX *j, uint32 insn)
{
    if (!j->smp_mode)
        return;
    /* [SPARCV9 A.31] Enforce ARM64 inner-shareable barriers when SMP is active. */
    if (SPARC_I(insn)) {
        uint32 mm = insn & 0x7Fu;
        if ((mm & 0x72u) != 0u || ((mm & 0x08u) != 0u && (mm & 0x05u) != 0u))
            emit32(j, 0xD5033BBFu);  /* dmb ish (incl. #StoreStore|#LoadStore/LoadLoad) */
        else if ((mm & 0x08u) != 0u) /* #StoreStore only */
            emit32(j, 0xD5033ABFu);  /* dmb ishst */
        else if ((mm & 0x05u) != 0u) /* #LoadLoad | #LoadStore only */
            emit32(j, 0xD50339BFu);  /* dmb ishld */
    } else {
        emit32(j, 0xD5033ABFu);      /* STBAR -> dmb ishst */
    }
}

static t_bool is_swap_or_ldstub_insn(uint32 insn, t_bool priv_mode, t_bool *is_ldstub, uint32 *asi_kind)
{
    uint32 op3 = SPARC_OP3(insn);
    if (SPARC_OP(insn) != 3u)
        return FALSE;
    *asi_kind = JIT_ASI_DEFAULT;
    if (op3 == 0x0Du) { *is_ldstub = TRUE;  return TRUE; }
    if (op3 == 0x0Fu) { *is_ldstub = FALSE; return TRUE; }
    if (op3 == 0x1Du || op3 == 0x1Fu) {
        if (!decode_imm_asi_kind(insn, priv_mode, asi_kind))
            return FALSE;
        *is_ldstub = (op3 == 0x1Du);
        return TRUE;
    }
    return FALSE;
}

static t_bool is_cas_insn(uint32 insn, t_bool priv_mode, t_bool *is_64, uint32 *asi_kind)
{
    uint32 op3 = SPARC_OP3(insn);
    if (SPARC_OP(insn) != 3u || (op3 != 0x3Cu && op3 != 0x3Eu))
        return FALSE;
    if (!decode_imm_asi_kind(insn, priv_mode, asi_kind))
        return FALSE;
    *is_64 = (op3 == 0x3Eu);
    return TRUE;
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

static t_bool is_supported_straight(uint32 insn, t_bool priv_mode, t_bool pef_mode)
{
    t_bool is_store, is_signed, is_dbl, is_64;
    uint32 width, asi_kind;
    if (is_pure_alu_or_sethi(insn) || is_save_or_restore(insn) ||
        is_divx_insn(insn) || is_rd_asr_insn(insn) ||
        is_scalar_fp_insn(insn, pef_mode))
        return TRUE;
    if (is_mem_insn_ex(insn, priv_mode, &is_store, &width, &is_signed, &asi_kind))
        return TRUE;
    if (is_ldd_std_insn(insn, &is_store))
        return TRUE;
    if (is_fp_mem_insn(insn, pef_mode, &is_store, &is_dbl))
        return TRUE;
    if (is_swap_or_ldstub_insn(insn, priv_mode, &is_dbl, &asi_kind))
        return TRUE;
    return is_cas_insn(insn, priv_mode, &is_64, &asi_kind);
}

static t_bool is_supported_branch_or_call(uint32 insn)
{
    uint32 op = SPARC_OP(insn);
    if (op == 1u || is_jmpl_insn(insn)) /* CALL / JMPL */
        return TRUE;
    if (op == 0u) {
        uint32 op2 = SPARC_OP2(insn);
        if (op2 == 1u || op2 == 2u) /* BPcc / Bicc (including annulled a=1) */
            return TRUE;
        if (op2 == 3u) { /* BPr (including annulled a=1) */
            uint32 rc = (insn >> 25) & 0x7u;
            return (rc >= 1u && rc <= 3u) || (rc >= 5u && rc <= 7u);
        }
    }
    return FALSE;
}

static t_bool insn_writes_ccr(uint32 insn)
{
    uint32 op3;
    if (SPARC_OP(insn) != 2u)
        return FALSE;
    op3 = SPARC_OP3(insn);
    return (op3 >= 0x10u && op3 <= 0x18u) || op3 == 0x1Cu;
}

static t_bool insn_reads_ccr(uint32 insn)
{
    uint32 op = SPARC_OP(insn);
    if (op == 0u) {
        uint32 op2 = SPARC_OP2(insn);
        return (op2 == 1u || op2 == 2u); /* BPcc / Bicc */
    }
    if (op == 2u) {
        uint32 op3 = SPARC_OP3(insn);
        if (op3 == 0x08u || op3 == 0x18u || op3 == 0x0Cu || op3 == 0x1Cu || op3 == 0x2Cu)
            return TRUE;
        if (op3 == 0x28u && SPARC_RS1(insn) == 2u) /* RD %ccr */
            return TRUE;
    }
    return FALSE;
}

static t_bool insn_can_bail(uint32 insn, t_bool priv_mode, t_bool pef_mode)
{
    t_bool b1, b2;
    uint32 u1, u2;
    if (is_mem_insn_ex(insn, priv_mode, &b1, &u1, &b2, &u2) ||
        is_ldd_std_insn(insn, &b1) ||
        is_fp_mem_insn(insn, pef_mode, &b1, &b2) ||
        is_cas_insn(insn, priv_mode, &b1, &u1) ||
        is_save_or_restore(insn) ||
        is_divx_insn(insn) ||
        is_jmpl_insn(insn) ||
        is_scalar_fp_insn(insn, pef_mode))
        return TRUE;
    if (SPARC_OP(insn) == 2u && SPARC_OP3(insn) == 0x28u && SPARC_RS1(insn) == 4u && !priv_mode)
        return TRUE; /* RD %tick can bail on TICK.NPT when unprivileged */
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
    } else if (op == 2u) {
        uint32 op3 = SPARC_OP3(insn);
        if (op3 == 0x34u)
            return; /* FPOP1 does not touch integer GPRs */
        if (op3 == 0x28u) { /* RD */
            if (SPARC_RS1(insn) != 15u)
                counts[SPARC_RD(insn)]++;
            return;
        }
        counts[SPARC_RS1(insn)]++;
        counts[SPARC_RD(insn)]++;
        if (!SPARC_I(insn))
            counts[SPARC_RS2(insn)]++;
    } else if (op == 3u) {
        uint32 op3 = SPARC_OP3(insn);
        counts[SPARC_RS1(insn)]++;
        if (op3 == 0x03u || op3 == 0x07u) { /* LDD / STD touch rd&~1 and rd|1 */
            uint32 rd = SPARC_RD(insn);
            counts[rd & ~1u]++;
            counts[rd | 1u]++;
        } else if (op3 != 0x20u && op3 != 0x23u && op3 != 0x24u && op3 != 0x27u) {
            counts[SPARC_RD(insn)]++;
        }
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
    /* Logic ops: V=0, C=0; compute N/Z directly with pure ALU (zero mrs nzcv). */
    emit32(j, 0xD37FFC0Du | (x_res << 5)); /* lsr x13, x_res, #63 */
    emit32(j, 0xD379E1ADu);                /* lsl x13, x13, #7 -> xcc.N */
    emit32(j, 0xF100001Fu | (x_res << 5)); /* cmp x_res, #0 */
    emit32(j, 0x9A9F17EEu);                /* cset x14, eq */
    emit32(j, 0xAA0E19ADu);                /* orr x13, x13, x14, lsl #6 -> xcc.Z */
    emit32(j, 0x531F7C0Eu | (x_res << 5)); /* lsr w14, w_res, #31 */
    emit32(j, 0xAA0E0DADu);                /* orr x13, x13, x14, lsl #3 -> icc.N */
    emit32(j, 0x7100001Fu | (x_res << 5)); /* cmp w_res, #0 */
    emit32(j, 0x1A9F17EEu);                /* cset w14, eq */
    emit32(j, 0xAA0E09ADu);                /* orr x13, x13, x14, lsl #2 -> icc.Z */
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

static void emit_eval_icc_xcc_to_w12(JIT_CTX *j, uint32 cond, t_bool use_xcc);

/* --- Straight-Line ALU / SETHI / Memory Code Generation --- */

static void emit_alu_or_sethi(JIT_CTX *j, uint32 insn, t_bool write_ccr)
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
        uint32 xa, xb, xd;

        if (op3 == 0x28u && rs1 == 15u) { /* MEMBAR / STBAR */
            emit_membar_barrier(j, insn);
            return;
        }

        xa = guest_read(j, rs1, A64_X9);
        xd = guest_write_reg(j, rd, A64_X11);

        if (SPARC_I(insn)) {
            t_uint64 simm;
            if (op3 == 0x2Fu)
                simm = SEXT10(insn);
            else if (op3 == 0x2Cu)
                simm = (t_uint64)(t_int64)(((int32)(insn << 21)) >> 21); /* SEXT11 */
            else
                simm = SEXT13(insn);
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
        case 0x08: case 0x18: { /* ADDC / ADDCcc [SPARCV9 A.2] */
            emit_ldr32_off(j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
            emit32(j, 0x1200018Cu); /* and w12, w12, #1 (icc.c) */
            emit32(j, 0x7100059Fu); /* cmp w12, #1 -> ARM64 C = icc.c */
            emit32(j, 0xBA000000u | (xb << 16) | (xa << 5) | A64_X11); /* adcs x11, xa, xb */
            if (op3 == 0x18 && write_ccr) {
                emit32(j, 0xD53B420Du); /* mrs x13, nzcv */
                emit32(j, 0xD35CFDADu); /* lsr x13, x13, #28 */
                emit_nzcv_to_sparc_nibble(j, A64_X13, FALSE);
                emit32(j, 0xD37CEDADu); /* lsl x13, x13, #4 -> xcc */
                emit_ldr32_off(j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
                emit32(j, 0x1200018Cu); /* and w12, w12, #1 */
                emit32(j, 0x7100059Fu); /* cmp w12, #1 */
                emit32(j, 0x3A000000u | (xb << 16) | (xa << 5) | A64_XZR); /* adcs wzr, wa, wb */
                emit32(j, 0xD53B420Cu); /* mrs x12, nzcv */
                emit32(j, 0xD35CFD8Cu); /* lsr x12, x12, #28 */
                emit_nzcv_to_sparc_nibble(j, A64_X12, FALSE);
                emit32(j, 0xAA0C01ADu); /* orr x13, x13, x12 */
                emit_str32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
            }
            if (rd != 0u) {
                if (xd != A64_X11)
                    emit32(j, 0xAA0B03E0u | xd); /* mov xd, x11 */
                guest_commit(j, rd, xd);
            }
            break;
        }
        case 0x0C: case 0x1C: { /* SUBC / SUBCcc [SPARCV9 A.55] */
            emit_ldr32_off(j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
            emit32(j, 0x1200018Cu); /* and w12, w12, #1 (icc.c = borrow) */
            emit32(j, 0x5200018Cu); /* eor w12, w12, #1 (ARM64 C = !borrow) */
            emit32(j, 0x7100059Fu); /* cmp w12, #1 */
            emit32(j, 0xFA000000u | (xb << 16) | (xa << 5) | A64_X11); /* sbcs x11, xa, xb */
            if (op3 == 0x1C && write_ccr) {
                emit32(j, 0xD53B420Du); /* mrs x13, nzcv */
                emit32(j, 0xD35CFDADu); /* lsr x13, x13, #28 */
                emit_nzcv_to_sparc_nibble(j, A64_X13, TRUE);
                emit32(j, 0xD37CEDADu); /* lsl x13, x13, #4 -> xcc */
                emit_ldr32_off(j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
                emit32(j, 0x1200018Cu); /* and w12, w12, #1 */
                emit32(j, 0x5200018Cu); /* eor w12, w12, #1 */
                emit32(j, 0x7100059Fu); /* cmp w12, #1 */
                emit32(j, 0x7A000000u | (xb << 16) | (xa << 5) | A64_XZR); /* sbcs wzr, wa, wb */
                emit32(j, 0xD53B420Cu); /* mrs x12, nzcv */
                emit32(j, 0xD35CFD8Cu); /* lsr x12, x12, #28 */
                emit_nzcv_to_sparc_nibble(j, A64_X12, TRUE);
                emit32(j, 0xAA0C01ADu); /* orr x13, x13, x12 */
                emit_str32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
            }
            if (rd != 0u) {
                if (xd != A64_X11)
                    emit32(j, 0xAA0B03E0u | xd);
                guest_commit(j, rd, xd);
            }
            break;
        }
        case 0x10: /* ADDcc */
            if (!write_ccr) {
                if (rd != 0u) {
                    emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | xd);
                    guest_commit(j, rd, xd);
                }
                break;
            }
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
            if (!write_ccr) {
                if (rd != 0u) {
                    emit32(j, 0xCB000000u | (xb << 16) | (xa << 5) | xd);
                    guest_commit(j, rd, xd);
                }
                break;
            }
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
            if (rd != 0u || (op3 == 0x11 && write_ccr)) {
                emit32(j, 0x8A000000u | (xb << 16) | (xa << 5) | out_r);
                if (op3 == 0x11 && write_ccr) emit_ccr_from_nzcv_logic(j, out_r);
                guest_commit(j, rd, out_r);
            }
            break;
        }
        case 0x02: case 0x12: { /* OR / ORcc */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            if (rd != 0u || (op3 == 0x12 && write_ccr)) {
                emit32(j, 0xAA000000u | (xb << 16) | (xa << 5) | out_r);
                if (op3 == 0x12 && write_ccr) emit_ccr_from_nzcv_logic(j, out_r);
                guest_commit(j, rd, out_r);
            }
            break;
        }
        case 0x03: case 0x13: { /* XOR / XORcc */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            if (rd != 0u || (op3 == 0x13 && write_ccr)) {
                emit32(j, 0xCA000000u | (xb << 16) | (xa << 5) | out_r);
                if (op3 == 0x13 && write_ccr) emit_ccr_from_nzcv_logic(j, out_r);
                guest_commit(j, rd, out_r);
            }
            break;
        }
        case 0x05: case 0x15: { /* ANDN / ANDNcc (BIC) */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            if (rd != 0u || (op3 == 0x15 && write_ccr)) {
                emit32(j, 0x8A200000u | (xb << 16) | (xa << 5) | out_r);
                if (op3 == 0x15 && write_ccr) emit_ccr_from_nzcv_logic(j, out_r);
                guest_commit(j, rd, out_r);
            }
            break;
        }
        case 0x06: case 0x16: { /* ORN / ORNcc */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            if (rd != 0u || (op3 == 0x16 && write_ccr)) {
                emit32(j, 0xAA200000u | (xb << 16) | (xa << 5) | out_r);
                if (op3 == 0x16 && write_ccr) emit_ccr_from_nzcv_logic(j, out_r);
                guest_commit(j, rd, out_r);
            }
            break;
        }
        case 0x07: case 0x17: { /* XNOR / XNORcc (EON) */
            uint32 out_r = (rd == 0u) ? A64_X11 : xd;
            if (rd != 0u || (op3 == 0x17 && write_ccr)) {
                emit32(j, 0xCA200000u | (xb << 16) | (xa << 5) | out_r);
                if (op3 == 0x17 && write_ccr) emit_ccr_from_nzcv_logic(j, out_r);
                guest_commit(j, rd, out_r);
            }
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
        case 0x2C: { /* MOVcc (integer icc/xcc) [SPARCV9 A.34] */
            uint32 cond = (insn >> 14) & 0xFu;
            t_bool use_xcc = ((insn >> 12) & 1u) != 0u;
            uint32 patch_skip;
            /* Save xb in x10 only if needed (xb may already be x10 or mapped reg). */
            emit_eval_icc_xcc_to_w12(j, cond, use_xcc);
            emit32(j, 0x7100019Fu); /* cmp w12, #0 */
            patch_skip = j->len;
            emit32(j, 0x54000000u | A64_COND_EQ); /* b.eq .skip */
            if (rd != 0u) {
                emit32(j, 0xAA0003E0u | (xb << 16) | xd); /* mov xd, xb */
                guest_commit(j, rd, xd);
            }
            patch_or(j, patch_skip, ((j->len - patch_skip) & 0x7FFFFu) << 5);
            break;
        }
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
            patch_or(j, patch_skip, ((j->len - patch_skip) & 0x7FFFFu) << 5);
            break;
        }
        default:
            break;
        }
    }
}

static void emit_divx_op(JIT_CTX *j, uint32 insn, t_uint64 pc, uint32 executed)
{
    t_bool is_signed = (SPARC_OP3(insn) == 0x2Du);
    uint32 rd = SPARC_RD(insn);
    uint32 xa = guest_read(j, SPARC_RS1(insn), A64_X9);
    uint32 xb;
    uint32 xd = guest_write_reg(j, rd, A64_X11);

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

    emit32(j, 0xEB1F0000u | (xb << 5) | A64_XZR); /* cmp xb, xzr */
    emit_bail_bcond(j, A64_COND_EQ, pc, executed); /* bail on divide-by-zero */
    if (rd != 0u) {
        emit32(j, (is_signed ? 0x9AC00C00u : 0x9AC00800u) | (xb << 16) | (xa << 5) | xd);
        guest_commit(j, rd, xd);
    }
}

static void emit_rd_asr_op(JIT_CTX *j, uint32 insn, t_uint64 pc, uint32 executed)
{
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rd = SPARC_RD(insn);
    uint32 xd;

    if (rs1 == 15u) { /* MEMBAR / STBAR */
        emit_membar_barrier(j, insn);
        return;
    }
    if (rs1 == 4u) { /* RD %tick [SPARCV9 A.43] */
        if (j->smp_mode) {
            emit_ldr64_off(j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, gtick_ptr));
            emit32(j, 0xF940018Cu); /* ldr x12, [x12] */
            emit_ldr64_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, tick_offset));
            emit32(j, 0x8B0D018Cu); /* add x12, x12, x13 */
            emit32(j, 0x9240F98Cu); /* and x12, x12, #0x7FFFFFFFFFFFFFFF */
            emit_ldr64_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, tick_npt));
            emit32(j, 0xAA0D018Cu); /* orr x12, x12, x13 */
            if (!j->priv_mode) {
                emit32(j, 0xF100019Fu); /* cmp x12, #0 (bit 63 = TICK.NPT) */
                emit_bail_bcond(j, A64_COND_LT, pc, executed);
            }
            if (rd != 0u) {
                xd = guest_write_reg(j, rd, A64_X11);
                if (xd != A64_X12)
                    emit32(j, 0xAA0C03E0u | xd);
                guest_commit(j, rd, xd);
            }
            return;
        }
        emit_ldr64_off(j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, tick));
        if (!j->priv_mode) {
            emit32(j, 0xF100019Fu); /* cmp x12, #0 (bit 63 = TICK.NPT) */
            emit_bail_bcond(j, A64_COND_LT, pc, executed);
        }
        if (rd != 0u) {
            xd = guest_write_reg(j, rd, A64_X11);
            emit_ldr32_sp(j, A64_X13, JIT_OFF_TOTAL);
            if (executed > 0u)
                emit32(j, 0x910001ADu | (executed << 10)); /* add x13, x13, #executed */
            emit32(j, 0x8B0D0180u | xd); /* add xd, x12, x13 */
            guest_commit(j, rd, xd);
        }
        return;
    }
    if (rd == 0u)
        return;
    xd = guest_write_reg(j, rd, A64_X11);
    switch (rs1) {
    case 0u: emit_ldr64_off(j, xd, A64_X19, (uint32)offsetof(SPARC_CPU, y)); break;
    case 2u: emit_ldr32_off(j, xd, A64_X19, (uint32)offsetof(SPARC_CPU, ccr)); break;
    case 3u: emit_ldr32_off(j, xd, A64_X19, (uint32)offsetof(SPARC_CPU, asi)); break;
    case 5u: emit_mov_imm64(j, xd, j->am_mode ? (pc & 0xFFFFFFFFULL) : pc); break;
    case 6u: emit_ldr32_off(j, xd, A64_X19, (uint32)offsetof(SPARC_CPU, fprs)); break;
    default: break;
    }
    guest_commit(j, rd, xd);
}

static void emit_fp_check_fef(JIT_CTX *j, t_uint64 pc, t_uint64 bail_npc,
                              uint32 executed, t_bool keep_npc)
{
    emit_ldr32_off(j, A64_X15, A64_X19, (uint32)offsetof(SPARC_CPU, fprs));
    emit32(j, 0x530209EFu); /* ubfx w15, w15, #2, #1 (FPRS_FEF) */
    emit32(j, 0x710001FFu); /* cmp w15, #0 */
    if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_EQ, pc, executed);
    else          emit_bail_bcond_npc(j, A64_COND_EQ, pc, bail_npc, executed);
}

static void emit_fp_mark_dirty(JIT_CTX *j, uint32 f_idx)
{
    emit_ldr32_off(j, A64_X15, A64_X19, (uint32)offsetof(SPARC_CPU, fprs));
    emit32(j, (f_idx < 32u) ? 0x320001EFu : 0x321F01EFu); /* orr w15, w15, #FPRS_DL/#FPRS_DU */
    emit_str32_off(j, A64_X15, A64_X19, (uint32)offsetof(SPARC_CPU, fprs));
}

static void emit_scalar_fp_op(JIT_CTX *j, uint32 insn, t_uint64 pc, uint32 executed)
{
    uint32 opf = SPARC_OPF(insn);
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rs2 = SPARC_RS2(insn);
    uint32 rd  = SPARC_RD(insn);
    uint32 fbase = (uint32)offsetof(SPARC_CPU, f[0]);

    emit_fp_check_fef(j, pc, pc + 4ULL, executed, FALSE);

    /* Non-rounding single/double bit ops: FMOV/FNEG/FABS */
    if (opf == 0x001u || opf == 0x005u || opf == 0x009u) {
        uint32 s_idx = rs2 & 0x1Fu, d_idx = rd & 0x1Fu;
        emit_ldr32_off(j, A64_X12, A64_X19, fbase + s_idx * 4u);
        if (opf == 0x005u) emit32(j, 0x5201018Cu);      /* eor w12, w12, #0x80000000 */
        else if (opf == 0x009u) emit32(j, 0x1200798Cu); /* and w12, w12, #0x7FFFFFFF */
        emit_str32_off(j, A64_X12, A64_X19, fbase + d_idx * 4u);
        emit_fp_mark_dirty(j, d_idx);
        return;
    }
    if (opf == 0x002u || opf == 0x006u || opf == 0x00Au) {
        uint32 s_idx = SPARC_DFREG(rs2), d_idx = SPARC_DFREG(rd);
        emit_ldr32_off(j, A64_X12, A64_X19, fbase + s_idx * 4u);
        emit_ldr32_off(j, A64_X13, A64_X19, fbase + (s_idx + 1u) * 4u);
        if (opf == 0x006u) emit32(j, 0x5201018Cu);      /* eor w12, w12, #0x80000000 */
        else if (opf == 0x00Au) emit32(j, 0x1200798Cu); /* and w12, w12, #0x7FFFFFFF */
        emit_str32_off(j, A64_X12, A64_X19, fbase + d_idx * 4u);
        emit_str32_off(j, A64_X13, A64_X19, fbase + (d_idx + 1u) * 4u);
        emit_fp_mark_dirty(j, d_idx);
        return;
    }

    /* Arithmetic ops require default round-to-nearest (FSR.RD == 0); bail otherwise. */
    emit_ldr64_off(j, A64_X15, A64_X19, (uint32)offsetof(SPARC_CPU, fsr));
    emit32(j, 0xD35E7DFFu); /* ubfx x15, x15, #30, #2 */
    emit32(j, 0x710001FFu); /* cmp w15, #0 */
    emit_bail_bcond(j, A64_COND_NE, pc, executed);

    if (opf == 0x041u || opf == 0x045u || opf == 0x049u || opf == 0x04Du) {
        uint32 a_idx = rs1 & 0x1Fu, b_idx = rs2 & 0x1Fu, d_idx = rd & 0x1Fu;
        uint32 fp_op = (opf == 0x041u) ? 0x1E212800u : /* fadd s0, s0, s1 */
                       (opf == 0x045u) ? 0x1E213800u : /* fsub s0, s0, s1 */
                       (opf == 0x049u) ? 0x1E210800u : /* fmul s0, s0, s1 */
                                         0x1E211800u;  /* fdiv s0, s0, s1 */
        emit_ldr32_off(j, A64_X12, A64_X19, fbase + a_idx * 4u);
        emit_ldr32_off(j, A64_X13, A64_X19, fbase + b_idx * 4u);
        emit32(j, 0x1E270180u); /* fmov s0, w12 */
        emit32(j, 0x1E2701A1u); /* fmov s1, w13 */
        emit32(j, fp_op);
        emit32(j, 0x1E26000Cu); /* fmov w12, s0 */
        emit_str32_off(j, A64_X12, A64_X19, fbase + d_idx * 4u);
        emit_fp_mark_dirty(j, d_idx);
    } else {
        uint32 a_idx = SPARC_DFREG(rs1), b_idx = SPARC_DFREG(rs2), d_idx = SPARC_DFREG(rd);
        uint32 fp_op = (opf == 0x042u) ? 0x1E612800u : /* fadd d0, d0, d1 */
                       (opf == 0x046u) ? 0x1E613800u : /* fsub d0, d0, d1 */
                       (opf == 0x04Au) ? 0x1E610800u : /* fmul d0, d0, d1 */
                                         0x1E611800u;  /* fdiv d0, d0, d1 */
        emit_ldr32_off(j, A64_X12, A64_X19, fbase + a_idx * 4u);
        emit_ldr32_off(j, A64_X13, A64_X19, fbase + (a_idx + 1u) * 4u);
        emit32(j, 0xAA0C81ACu); /* orr x12, x13, x12, lsl #32 */
        emit32(j, 0x9E670180u); /* fmov d0, x12 */
        emit_ldr32_off(j, A64_X12, A64_X19, fbase + b_idx * 4u);
        emit_ldr32_off(j, A64_X13, A64_X19, fbase + (b_idx + 1u) * 4u);
        emit32(j, 0xAA0C81ACu); /* orr x12, x13, x12, lsl #32 */
        emit32(j, 0x9E670181u); /* fmov d1, x12 */
        emit32(j, fp_op);
        emit32(j, 0x9E66000Cu); /* fmov x12, d0 */
        emit32(j, 0xD360FD8Du); /* lsr x13, x12, #32 */
        emit_str32_off(j, A64_X13, A64_X19, fbase + d_idx * 4u);
        emit_str32_off(j, A64_X12, A64_X19, fbase + (d_idx + 1u) * 4u);
        emit_fp_mark_dirty(j, d_idx);
    }
}

/*
 * Shared inline uTLB probe: expects VA in x10 (already masked under PSTATE_AM).
 * Checks natural alignment (`align_width`), uTLB gen/ctx_key/flags/vpn_tag/host_page,
 * and leaves host pointer `host_page + (va & 0x1FFF)` in x9 on hit.
 */
static void emit_utlb_probe(JIT_CTX *j, t_uint64 pc, t_uint64 bail_npc,
                            uint32 executed, t_bool use_write_tlb,
                            uint32 align_width, uint32 asi_kind, t_bool keep_npc)
{
    uint32 x_va = A64_X10;
    uint32 x_hp = A64_X11;

    if (j->am_mode)
        emit32(j, 0x2A0A03EAu); /* mov w10, w10 (zero-extend 32-bit VA) */

    if (align_width > 1u) {
        emit_mov_imm64(j, A64_X14, (t_uint64)(align_width - 1u));
        emit32(j, 0xEA000000u | (A64_X14 << 16) | (x_va << 5) | A64_XZR);
        if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_NE, pc, executed);
        else          emit_bail_bcond_npc(j, A64_COND_NE, pc, bail_npc, executed);
    }

    /* Inline uTLB lookup (load utlb_dgen into x13 before x14 is used for uTLB entry ptr) */
    emit_ldr32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, utlb_dgen));
    emit32(j, 0xD34D0149u | ((13u + SPARC_UTLB_D_BITS - 1u) << 10)); /* ubfx x9, x10, #13, #SPARC_UTLB_D_BITS */
    emit_add_imm(j, A64_X14, A64_X19,
                 use_write_tlb ? (uint32)offsetof(SPARC_CPU, utlb_write[0])
                               : (uint32)offsetof(SPARC_CPU, utlb_read[0]));
    emit32(j, 0x8B0915CEu); /* add x14, x14, x9, lsl #5 */

    /* Check gen */
    emit_ldr32_off(j, A64_X15, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, gen));
    emit32(j, 0x6B0D01FFu); /* cmp w15, w13 */
    if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_NE, pc, executed);
    else          emit_bail_bcond_npc(j, A64_COND_NE, pc, bail_npc, executed);

    /* Check ctx_key (16-bit live value derived from JIT_OFF_CTXWIN / secondary_ctx) */
    emit32(j, 0x79400000u | (((uint32)offsetof(SPARC_UTLB_ENTRY, ctx_key) >> 1) << 10) | (A64_X14 << 5) | A64_X15); /* ldrh w15, [x14, #ctx_key] */
    emit_ldr32_sp(j, A64_X9, JIT_OFF_CTXWIN);
    if (asi_kind == JIT_ASI_NUCLEUS) {
        emit32(j, 0x12130929u); /* and w9, w9, #0xE000 (ctx=0) */
    } else if (asi_kind == JIT_ASI_SECOND) {
        emit32(j, 0x12130929u); /* and w9, w9, #0xE000 */
        if (!j->bypass_mode) {
            emit_ldr32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, dmmu.secondary_ctx));
            emit32(j, 0x120031ADu); /* and w13, w13, #0x1FFF */
            emit32(j, 0x2A0D0129u); /* orr w9, w9, w13 */
        }
    } else {
        emit32(j, 0x12003D29u); /* and w9, w9, #0xFFFF */
    }
    emit32(j, 0x6B0901FFu); /* cmp w15, w9 */
    if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_NE, pc, executed);
    else          emit_bail_bcond_npc(j, A64_COND_NE, pc, bail_npc, executed);

    /* Check flags bit 0 == 0 (big-endian) */
    emit32(j, 0x79400000u | (((uint32)offsetof(SPARC_UTLB_ENTRY, flags) >> 1) << 10) | (A64_X14 << 5) | A64_X15); /* ldrh w15, [x14, #flags] */
    emit32(j, 0x720001FFu); /* tst w15, #1 */
    if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_NE, pc, executed);
    else          emit_bail_bcond_npc(j, A64_COND_NE, pc, bail_npc, executed);

    /* Check vpn_tag == (va & ~0x1FFF) */
    emit32(j, 0x9273C949u); /* and x9, x10, #~0x1FFF */
    emit_ldr64_off(j, A64_X15, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, vpn_tag));
    emit32(j, 0xEB0901FFu); /* cmp x15, x9 */
    if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_NE, pc, executed);
    else          emit_bail_bcond_npc(j, A64_COND_NE, pc, bail_npc, executed);

    emit_ldr64_off(j, x_hp, A64_X14, (uint32)offsetof(SPARC_UTLB_ENTRY, host_page));
    emit32(j, 0xEB1F0000u | (x_hp << 5) | A64_XZR);
    if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_EQ, pc, executed);
    else          emit_bail_bcond_npc(j, A64_COND_EQ, pc, bail_npc, executed);

    /*
     * Write-TLB SMC exclusion: pages with compiled JIT code are never cached
     * in utlb_write (and all aliasing entries are evicted on 0 -> 1 bitmap
     * transition), so a utlb_write hit needs zero inline SMC bitmap checks.
     */
    emit32(j, 0x92403149u); /* and x9, x10, #0x1FFF */
    emit32(j, 0x8B090169u); /* add x9, x11, x9 */
}

static void emit_compute_ea_to_x10(JIT_CTX *j, uint32 insn)
{
    uint32 xa = guest_read(j, SPARC_RS1(insn), A64_X9);
    if (SPARC_I(insn)) {
        t_uint64 simm = SEXT13(insn);
        if (simm == 0ULL) {
            emit32(j, 0xAA0003E0u | (xa << 16) | A64_X10);
        } else {
            emit_mov_imm64(j, A64_X14, simm);
            emit32(j, 0x8B000000u | (A64_X14 << 16) | (xa << 5) | A64_X10);
        }
    } else {
        uint32 xb = guest_read(j, SPARC_RS2(insn), A64_X14);
        emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | A64_X10);
    }
}

static void emit_mem_op(JIT_CTX *j, uint16 ctx_key, uint32 insn, t_uint64 pc,
                        t_uint64 bail_npc, uint32 executed,
                        t_bool is_store, uint32 width, t_bool is_signed,
                        uint32 asi_kind, t_bool keep_npc)
{
    uint32 rd = SPARC_RD(insn);
    (void)ctx_key;

    emit_compute_ea_to_x10(j, insn);
    emit_utlb_probe(j, pc, bail_npc, executed, is_store, width, asi_kind, keep_npc);

    if (!is_store) {
        uint32 xd = guest_write_reg(j, rd, A64_X15);
        if (j->smp_mode) {
            /* [SPARCV9] TSO load-acquire ordering on weakly-ordered AArch64 hosts. */
            switch (width) {
            case 1:
                emit32(j, 0x08DFFD20u | xd); /* ldarb wd, [x9] */
                if (is_signed)
                    emit32(j, 0x93401C00u | (xd << 5) | xd); /* sxtb xd, wd */
                break;
            case 2:
                emit32(j, 0x48DFFD20u | xd); /* ldarh wd, [x9] */
                emit32(j, 0x5AC00400u | (xd << 5) | xd); /* rev16 wd, wd */
                if (is_signed)
                    emit32(j, 0x93403C00u | (xd << 5) | xd); /* sxth xd, wd */
                break;
            case 4:
                emit32(j, 0x88DFFD20u | xd); /* ldar wd, [x9] */
                emit32(j, 0x5AC00800u | (xd << 5) | xd); /* rev32 wd, wd */
                if (is_signed)
                    emit32(j, 0x93407C00u | (xd << 5) | xd); /* sxtw xd, wd */
                break;
            case 8:
                emit32(j, 0xC8DFFD20u | xd); /* ldar xd, [x9] */
                emit32(j, 0xDAC00C00u | (xd << 5) | xd); /* rev xd, xd */
                break;
            }
        } else {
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
        }
        guest_commit(j, rd, xd);
    } else {
        uint32 xs = guest_read(j, rd, A64_X15);
        if (j->smp_mode) {
            /* [SPARCV9] TSO store-release ordering (STLR + LDAR preserves Store->Load too). */
            switch (width) {
            case 1:
                emit32(j, 0x089FFD20u | xs); /* stlrb ws, [x9] */
                break;
            case 2:
                emit32(j, 0x5AC0040Fu | (xs << 5)); /* rev16 w15, ws */
                emit32(j, 0x489FFD2Fu);             /* stlrh w15, [x9] */
                break;
            case 4:
                emit32(j, 0x5AC0080Fu | (xs << 5)); /* rev32 w15, ws */
                emit32(j, 0x889FFD2Fu);             /* stlr w15, [x9] */
                break;
            case 8:
                emit32(j, 0xDAC00C0Fu | (xs << 5)); /* rev x15, xs */
                emit32(j, 0xC89FFD2Fu);             /* stlr x15, [x9] */
                break;
            }
        } else {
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
}

static void emit_ldd_std_op(JIT_CTX *j, uint32 insn, t_uint64 pc, t_uint64 bail_npc,
                            uint32 executed, t_bool is_store, t_bool keep_npc)
{
    uint32 rd_hi = SPARC_RD(insn) & ~1u;
    uint32 rd_lo = SPARC_RD(insn) | 1u;

    emit_compute_ea_to_x10(j, insn);
    emit_utlb_probe(j, pc, bail_npc, executed, is_store, 8u, JIT_ASI_DEFAULT, keep_npc);

    if (!is_store) {
        emit32(j, j->smp_mode ? 0xC8DFFD2Fu : 0xF940012Fu); /* ldar/ldr x15, [x9] */
        emit32(j, 0xDAC00DEFu); /* rev x15, x15 */
        if (rd_hi != 0u) {
            uint32 xh = guest_write_reg(j, rd_hi, A64_X12);
            emit32(j, 0xD360FDE0u | xh); /* lsr xh, x15, #32 */
            guest_commit(j, rd_hi, xh);
        }
        {
            uint32 xl = guest_write_reg(j, rd_lo, A64_X12);
            emit32(j, 0x2A0F03E0u | xl); /* mov wl, w15 (zero-extend low 32 bits) */
            guest_commit(j, rd_lo, xl);
        }
    } else {
        uint32 xh = guest_read(j, rd_hi, A64_X13);
        uint32 xl = guest_read(j, rd_lo, A64_X14);
        emit32(j, 0x2A0003ECu | (xl << 16)); /* mov w12, wl */
        emit32(j, 0xAA00818Fu | (xh << 16)); /* orr x15, x12, xh, lsl #32 */
        emit32(j, 0xDAC00DEFu);              /* rev x15, x15 */
        emit32(j, j->smp_mode ? 0xC89FFD2Fu : 0xF900012Fu); /* stlr/str x15, [x9] */
    }
}

static void emit_fp_mem_op(JIT_CTX *j, uint32 insn, t_uint64 pc, t_uint64 bail_npc,
                           uint32 executed, t_bool is_store, t_bool is_double, t_bool keep_npc)
{
    uint32 rd = SPARC_RD(insn);
    uint32 fbase = (uint32)offsetof(SPARC_CPU, f[0]);

    emit_fp_check_fef(j, pc, bail_npc, executed, keep_npc);
    emit_compute_ea_to_x10(j, insn);
    emit_utlb_probe(j, pc, bail_npc, executed, is_store, is_double ? 8u : 4u,
                    JIT_ASI_DEFAULT, keep_npc);

    if (!is_store) {
        if (!is_double) {
            uint32 idx = rd & 0x1Fu;
            emit32(j, j->smp_mode ? 0x88DFFD2Cu : 0xB940012Cu); /* ldar/ldr w12, [x9] */
            emit32(j, 0x5AC0098Cu); /* rev32 w12, w12 */
            emit_str32_off(j, A64_X12, A64_X19, fbase + idx * 4u);
            emit_fp_mark_dirty(j, idx);
        } else {
            uint32 idx = SPARC_DFREG(rd);
            emit32(j, j->smp_mode ? 0xC8DFFD2Cu : 0xF940012Cu); /* ldar/ldr x12, [x9] */
            emit32(j, 0xDAC00D8Cu); /* rev x12, x12 */
            emit32(j, 0xD360FD8Du); /* lsr x13, x12, #32 */
            emit_str32_off(j, A64_X13, A64_X19, fbase + idx * 4u);
            emit_str32_off(j, A64_X12, A64_X19, fbase + (idx + 1u) * 4u);
            emit_fp_mark_dirty(j, idx);
        }
    } else {
        if (!is_double) {
            uint32 idx = rd & 0x1Fu;
            emit_ldr32_off(j, A64_X12, A64_X19, fbase + idx * 4u);
            emit32(j, 0x5AC0098Cu); /* rev32 w12, w12 */
            emit32(j, j->smp_mode ? 0x889FFD2Cu : 0xB900012Cu); /* stlr/str w12, [x9] */
        } else {
            uint32 idx = SPARC_DFREG(rd);
            emit_ldr32_off(j, A64_X13, A64_X19, fbase + idx * 4u);
            emit_ldr32_off(j, A64_X12, A64_X19, fbase + (idx + 1u) * 4u);
            emit32(j, 0xAA0D818Fu); /* orr x15, x12, x13, lsl #32 */
            emit32(j, 0xDAC00DEFu); /* rev x15, x15 */
            emit32(j, j->smp_mode ? 0xC89FFD2Fu : 0xF900012Fu); /* stlr/str x15, [x9] */
        }
    }
}

static void emit_swap_or_ldstub_op(JIT_CTX *j, uint32 insn, t_uint64 pc, uint32 executed,
                                   t_bool is_ldstub, uint32 asi_kind)
{
    uint32 rd = SPARC_RD(insn);
    uint32 x_swp;

    emit_compute_ea_to_x10(j, insn);
    emit_utlb_probe(j, pc, pc + 4ULL, executed, TRUE, is_ldstub ? 1u : 4u, asi_kind, FALSE);

    if (is_ldstub) {
        /* [SPARCV9 A.29] Host-atomic LDSTUB/LDSTUBA via ldaxrb/stlxrb + dmb ish. */
        emit32(j, 0x52801FEEu); /* mov w14, #0xFF */
        emit32(j, 0x085FFD2Fu); /* retry: ldaxrb w15, [x9] */
        emit32(j, 0x080CFD2Eu); /* stlxrb w12, w14, [x9] */
        emit32(j, 0x35FFFFCCu); /* cbnz w12, -8 (retry) */
        emit32(j, 0xD5033BBFu); /* dmb ish */
    } else {
        /* [SPARCV9 A.53] Host-atomic SWAP/SWAPA via ldaxr/stlxr + dmb ish. */
        x_swp = guest_read(j, rd, A64_X14);
        emit32(j, 0x5AC0080Eu | (x_swp << 5)); /* rev32 w14, w_swp */
        emit32(j, 0x885FFD2Fu); /* retry: ldaxr w15, [x9] */
        emit32(j, 0x880CFD2Eu); /* stlxr w12, w14, [x9] */
        emit32(j, 0x35FFFFCCu); /* cbnz w12, -8 (retry) */
        emit32(j, 0xD5033BBFu); /* dmb ish */
        emit32(j, 0x5AC009EFu); /* rev32 w15, w15 */
    }
    if (rd != 0u) {
        uint32 xd = guest_write_reg(j, rd, A64_X15);
        if (xd != A64_X15)
            emit32(j, 0xAA0F03E0u | xd);
        guest_commit(j, rd, xd);
    }
}

static void emit_casa_op(JIT_CTX *j, uint32 insn, t_uint64 pc, uint32 executed,
                         t_bool is_64, uint32 asi_kind)
{
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rs2 = SPARC_RS2(insn);
    uint32 rd  = SPARC_RD(insn);
    uint32 xa  = guest_read(j, rs1, A64_X9);
    uint32 x_cmp, x_swp;

    /* [SPARCV9 A.9]: Effective address is [rs1] only; rs2 is compare operand. */
    emit32(j, 0xAA0003E0u | (xa << 16) | A64_X10);
    /* Probe utlb_write: guarantees RW permissions, big-endian, and non-code page. */
    emit_utlb_probe(j, pc, pc + 4ULL, executed, TRUE, is_64 ? 8u : 4u, asi_kind, FALSE);

    /* Host-atomic big-endian CAS via ARM64 ldaxr/stlxr + clrex + dmb ish (__ATOMIC_SEQ_CST). */
    x_cmp = guest_read(j, rs2, A64_X13);
    x_swp = guest_read(j, rd,  A64_X14);
    if (!is_64) {
        emit32(j, 0x5AC0080Du | (x_cmp << 5)); /* rev32 w13, w_cmp */
        emit32(j, 0x5AC0080Eu | (x_swp << 5)); /* rev32 w14, w_swp */
        emit32(j, 0x885FFD2Fu);                /* retry: ldaxr w15, [x9] */
        emit32(j, 0x6B0D01FFu);                /* cmp w15, w13 */
        emit32(j, 0x54000061u);                /* b.ne +12 (clrex) */
        emit32(j, 0x880CFD2Eu);                /* stlxr w12, w14, [x9] */
        emit32(j, 0x35FFFF8Cu);                /* cbnz w12, -16 (retry) */
        emit32(j, 0xD5033F5Fu);                /* clrex */
        emit32(j, 0xD5033BBFu);                /* dmb ish */
        emit32(j, 0x5AC009EFu);                /* rev32 w15, w15 */
    } else {
        emit32(j, 0xDAC00C0Du | (x_cmp << 5)); /* rev x13, x_cmp */
        emit32(j, 0xDAC00C0Eu | (x_swp << 5)); /* rev x14, x_swp */
        emit32(j, 0xC85FFD2Fu);                /* retry: ldaxr x15, [x9] */
        emit32(j, 0xEB0D01FFu);                /* cmp x15, x13 */
        emit32(j, 0x54000061u);                /* b.ne +12 (clrex) */
        emit32(j, 0xC80CFD2Eu);                /* stlxr w12, x14, [x9] */
        emit32(j, 0x35FFFF8Cu);                /* cbnz w12, -16 (retry) */
        emit32(j, 0xD5033F5Fu);                /* clrex */
        emit32(j, 0xD5033BBFu);                /* dmb ish */
        emit32(j, 0xDAC00DEFu);                /* rev x15, x15 */
    }
    if (rd != 0u) {
        uint32 xd = guest_write_reg(j, rd, A64_X15);
        if (xd != A64_X15)
            emit32(j, 0xAA0F03E0u | xd); /* mov xd, x15 */
        guest_commit(j, rd, xd);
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
                              t_uint64 bail_npc, uint32 executed, t_bool keep_npc)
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
        if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_EQ, bail_pc, executed);
        else          emit_bail_bcond_npc(j, A64_COND_EQ, bail_pc, bail_npc, executed);

        /* If cleanwin == canrestore, bail for clean_window trap */
        emit_ldr32_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, canrestore));
        emit_ldr32_off(j, A64_X11, A64_X19, (uint32)offsetof(SPARC_CPU, cleanwin));
        emit32(j, 0x6B0A017Fu); /* cmp w11, w10 */
        if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_EQ, bail_pc, executed);
        else          emit_bail_bcond_npc(j, A64_COND_EQ, bail_pc, bail_npc, executed);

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
        if (keep_npc) emit_bail_bcond_keep_npc(j, A64_COND_EQ, bail_pc, executed);
        else          emit_bail_bcond_npc(j, A64_COND_EQ, bail_pc, bail_npc, executed);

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

static void emit_delay_insn(JIT_CTX *j, uint16 ctx_key, uint32 delay_insn,
                            t_uint64 delay_pc, t_uint64 bail_npc,
                            uint32 executed_before, t_bool keep_npc)
{
    t_bool d_store = FALSE, d_signed = FALSE, d_dbl = FALSE;
    uint32 d_width = 0u, d_asi = JIT_ASI_DEFAULT;
    if (is_save_or_restore(delay_insn))
        emit_save_restore(j, delay_insn, delay_pc, bail_npc, executed_before, keep_npc);
    else if (is_mem_insn_ex(delay_insn, j->priv_mode, &d_store, &d_width, &d_signed, &d_asi))
        emit_mem_op(j, ctx_key, delay_insn, delay_pc, bail_npc, executed_before,
                    d_store, d_width, d_signed, d_asi, keep_npc);
    else if (is_ldd_std_insn(delay_insn, &d_store))
        emit_ldd_std_op(j, delay_insn, delay_pc, bail_npc, executed_before, d_store, keep_npc);
    else if (is_fp_mem_insn(delay_insn, j->pef_mode, &d_store, &d_dbl))
        emit_fp_mem_op(j, delay_insn, delay_pc, bail_npc, executed_before, d_store, d_dbl, keep_npc);
    else
        emit_alu_or_sethi(j, delay_insn, TRUE);
}

static t_bool is_fusable_cc_alu(uint32 insn)
{
    uint32 op3;
    if (SPARC_OP(insn) != 2u)
        return FALSE;
    op3 = SPARC_OP3(insn);
    return (op3 == 0x10u || op3 == 0x11u || op3 == 0x12u ||
            op3 == 0x13u || op3 == 0x14u);
}

static t_bool delay_reads_ccr(uint32 insn)
{
    uint32 op3;
    if (SPARC_OP(insn) != 2u)
        return FALSE;
    op3 = SPARC_OP3(insn);
    return (op3 == 0x08u || op3 == 0x18u || op3 == 0x0Cu ||
            op3 == 0x1Cu || op3 == 0x2Cu);
}

static t_bool sparc_cond_to_a64_fused(uint32 cond, uint32 op3, uint32 *a64_cond_out)
{
    if (op3 == 0x14u) { /* SUBcc: ARM64 C == !SPARC borrow */
        switch (cond) {
        case 1:  *a64_cond_out = A64_COND_EQ; return TRUE;
        case 2:  *a64_cond_out = A64_COND_LE; return TRUE;
        case 3:  *a64_cond_out = A64_COND_LT; return TRUE;
        case 4:  *a64_cond_out = A64_COND_LS; return TRUE;
        case 5:  *a64_cond_out = A64_COND_CC; return TRUE;
        case 6:  *a64_cond_out = A64_COND_MI; return TRUE;
        case 7:  *a64_cond_out = A64_COND_VS; return TRUE;
        case 9:  *a64_cond_out = A64_COND_NE; return TRUE;
        case 10: *a64_cond_out = A64_COND_GT; return TRUE;
        case 11: *a64_cond_out = A64_COND_GE; return TRUE;
        case 12: *a64_cond_out = A64_COND_HI; return TRUE;
        case 13: *a64_cond_out = A64_COND_CS; return TRUE;
        case 14: *a64_cond_out = A64_COND_PL; return TRUE;
        case 15: *a64_cond_out = A64_COND_VC; return TRUE;
        default: return FALSE;
        }
    }
    if (op3 == 0x10u) { /* ADDcc: ARM64 C == SPARC carry */
        switch (cond) {
        case 1:  *a64_cond_out = A64_COND_EQ; return TRUE;
        case 2:  *a64_cond_out = A64_COND_LE; return TRUE;
        case 3:  *a64_cond_out = A64_COND_LT; return TRUE;
        case 5:  *a64_cond_out = A64_COND_CS; return TRUE;
        case 6:  *a64_cond_out = A64_COND_MI; return TRUE;
        case 7:  *a64_cond_out = A64_COND_VS; return TRUE;
        case 9:  *a64_cond_out = A64_COND_NE; return TRUE;
        case 10: *a64_cond_out = A64_COND_GT; return TRUE;
        case 11: *a64_cond_out = A64_COND_GE; return TRUE;
        case 13: *a64_cond_out = A64_COND_CC; return TRUE;
        case 14: *a64_cond_out = A64_COND_PL; return TRUE;
        case 15: *a64_cond_out = A64_COND_VC; return TRUE;
        default: return FALSE;
        }
    }
    /* ANDcc / ORcc / XORcc: V=0, C=0 */
    switch (cond) {
    case 1:  *a64_cond_out = A64_COND_EQ; return TRUE;
    case 2:  *a64_cond_out = A64_COND_LE; return TRUE;
    case 3:  *a64_cond_out = A64_COND_LT; return TRUE;
    case 6:  *a64_cond_out = A64_COND_MI; return TRUE;
    case 9:  *a64_cond_out = A64_COND_NE; return TRUE;
    case 10: *a64_cond_out = A64_COND_GT; return TRUE;
    case 11: *a64_cond_out = A64_COND_GE; return TRUE;
    case 14: *a64_cond_out = A64_COND_PL; return TRUE;
    default: return FALSE;
    }
}

/*
 * Emit fused *cc ALU op -> BPcc/Bicc condition captured directly from ARM64
 * hardware NZCV into [sp, #JIT_OFF_BRCOND], writing cpu->ccr when `write_ccr`.
 */
static void emit_fused_cc_alu(JIT_CTX *j, uint32 insn, uint32 a64_cond,
                              t_bool use_xcc, t_bool write_ccr)
{
    uint32 op3 = SPARC_OP3(insn);
    uint32 rd = SPARC_RD(insn);
    uint32 xa = guest_read(j, SPARC_RS1(insn), A64_X9);
    uint32 xb;
    uint32 xd = guest_write_reg(j, rd, A64_X11);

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

    if (op3 == 0x10u || op3 == 0x14u) {
        t_bool is_sub = (op3 == 0x14u);
        /* 64-bit ADDS/SUBS x11, xa, xb */
        emit32(j, (is_sub ? 0xEB000000u : 0xAB000000u) | (xb << 16) | (xa << 5) | A64_X11);
        if (use_xcc) {
            emit32(j, 0x9A9F07ECu | ((a64_cond ^ 1u) << 12)); /* cset x12, a64_cond */
            emit32(j, 0xB90063ECu); /* str w12, [sp, #JIT_OFF_BRCOND] */
        }
        if (write_ccr) {
            emit32(j, 0xD53B420Du); /* mrs x13, nzcv */
            emit32(j, 0xD35CFDADu); /* lsr x13, x13, #28 */
            emit_nzcv_to_sparc_nibble(j, A64_X13, is_sub);
            emit32(j, 0xD37CEDADu); /* lsl x13, x13, #4 -> xcc */
        }
        if (!use_xcc || write_ccr) {
            /* 32-bit ADDS/SUBS wzr, wa, wb */
            emit32(j, (is_sub ? 0x6B000000u : 0x2B000000u) | (xb << 16) | (xa << 5) | A64_XZR);
            if (!use_xcc) {
                emit32(j, 0x9A9F07ECu | ((a64_cond ^ 1u) << 12)); /* cset x12, a64_cond */
                emit32(j, 0xB90063ECu); /* str w12, [sp, #JIT_OFF_BRCOND] */
            }
        }
        if (write_ccr) {
            emit32(j, 0xD53B420Cu); /* mrs x12, nzcv */
            emit32(j, 0xD35CFD8Cu); /* lsr x12, x12, #28 */
            emit_nzcv_to_sparc_nibble(j, A64_X12, is_sub);
            emit32(j, 0xAA0C01ADu); /* orr x13, x13, x12 */
            emit_str32_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, ccr));
        }

        if (rd != 0u) {
            if (xd != A64_X11)
                emit32(j, 0xAA0B03E0u | xd);
            guest_commit(j, rd, xd);
        }
    } else {
        uint32 out_r = (rd == 0u) ? A64_X11 : xd;
        uint32 base_op = (op3 == 0x11u) ? 0x8A000000u :
                         (op3 == 0x12u) ? 0xAA000000u : 0xCA000000u;
        emit32(j, base_op | (xb << 16) | (xa << 5) | out_r);
        if (use_xcc) {
            emit32(j, 0xEA000000u | (out_r << 16) | (out_r << 5) | A64_XZR); /* tst x, x */
            emit32(j, 0x9A9F07ECu | ((a64_cond ^ 1u) << 12));
            emit32(j, 0xB90063ECu);
        } else {
            emit32(j, 0x6A000000u | (out_r << 16) | (out_r << 5) | A64_XZR); /* tst w, w */
            emit32(j, 0x9A9F07ECu | ((a64_cond ^ 1u) << 12));
            emit32(j, 0xB90063ECu);
        }
        if (write_ccr)
            emit_ccr_from_nzcv_logic(j, out_r);
        guest_commit(j, rd, out_r);
    }
}

static void emit_branch_or_call(JIT_CTX *j, uint16 ctx_key, uint32 insn,
                                uint32 delay_insn, t_bool has_delay,
                                t_uint64 pc, uint32 total_executed,
                                t_bool brcond_fused)
{
    uint32 op = SPARC_OP(insn);
    t_uint64 target = 0;

    if (op == 1u) { /* CALL */
        t_int64 disp30 = (t_int64)(int32)(insn << 2);
        t_uint64 target_npc;
        target = pc + (t_uint64)disp30;
        if (j->am_mode)
            target &= 0xFFFFFFFFULL;
        target_npc = target + 4ULL;
        if (j->am_mode)
            target_npc &= 0xFFFFFFFFULL;
        {
            uint32 xo7 = guest_write_reg(j, 15u, A64_X9);
            emit_mov_imm64(j, xo7, j->am_mode ? (pc & 0xFFFFFFFFULL) : pc);
            guest_commit(j, 15u, xo7);
        }
        if (has_delay)
            emit_delay_insn(j, ctx_key, delay_insn, pc + 4ULL, target, total_executed - 1u, FALSE);
        emit_mov_imm64(j, A64_X9, target);
        emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
        emit_mov_imm64(j, A64_X10, target_npc);
        emit_str64_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        emit_block_chain_exit(j, j->written_mask, total_executed, TRUE, target, FALSE, 0ULL);
        return;
    }

    if (is_jmpl_insn(insn)) { /* JMPL / ret / retl / indirect call [SPARCV9 A.24] */
        uint32 rd = SPARC_RD(insn);
        uint32 xa = guest_read(j, SPARC_RS1(insn), A64_X9);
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
        /* target = (rs1 + rs2/simm13) in x13; mask under PSTATE_AM; bail on misaligned target */
        emit32(j, 0x8B000000u | (xb << 16) | (xa << 5) | A64_X13);
        if (j->am_mode)
            emit32(j, 0x2A0D03EDu); /* mov w13, w13 */
        emit32(j, 0xF24005BFu); /* tst x13, #3 */
        emit_bail_bcond(j, A64_COND_NE, pc, total_executed - (has_delay ? 2u : 1u));
        /* Save dynamic target in cpu->npc across delay slot (also exact if delay bails). */
        emit_str64_off(j, A64_X13, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        if (rd != 0u) {
            uint32 xd = guest_write_reg(j, rd, A64_X11);
            emit_mov_imm64(j, xd, j->am_mode ? (pc & 0xFFFFFFFFULL) : pc);
            guest_commit(j, rd, xd);
        }
        if (has_delay)
            emit_delay_insn(j, ctx_key, delay_insn, pc + 4ULL, 0ULL, total_executed - 1u, TRUE);
        emit_ldr64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
        emit32(j, j->am_mode ? 0x1100112Au : 0x9100112Au); /* add w10/x10, w9/x9, #4 */
        emit_str64_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        emit_block_chain_exit(j, j->written_mask, total_executed, FALSE, 0ULL, FALSE, 0ULL);
        return;
    }

    {
        uint32 op2 = SPARC_OP2(insn);
        t_bool annul = (SPARC_A(insn) != 0u);
        t_uint64 fall_pc = pc + 8ULL;
        if (j->am_mode)
            fall_pc &= 0xFFFFFFFFULL;

        if ((op2 == 1u || op2 == 2u) && SPARC_COND(insn) == 8u && annul) {
            t_uint64 target_npc;
            target = pc + ((op2 == 1u) ? (SEXT19(insn) << 2) : (SEXT22(insn) << 2));
            if (j->am_mode)
                target &= 0xFFFFFFFFULL;
            target_npc = target + 4ULL;
            if (j->am_mode)
                target_npc &= 0xFFFFFFFFULL;
            emit_mov_imm64(j, A64_X9, target);
            emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
            emit_mov_imm64(j, A64_X10, target_npc);
            emit_str64_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
            emit_block_chain_exit(j, j->written_mask, total_executed, TRUE, target, FALSE, 0ULL);
            return;
        }

        if (op2 == 1u || op2 == 2u) {
            target = pc + ((op2 == 1u) ? (SEXT19(insn) << 2) : (SEXT22(insn) << 2));
            if (j->am_mode)
                target &= 0xFFFFFFFFULL;
            if (brcond_fused) {
                emit32(j, 0xB94063ECu); /* ldr w12, [sp, #JIT_OFF_BRCOND] */
            } else {
                emit_eval_icc_xcc_to_w12(j, SPARC_COND(insn), (op2 == 1u) && (SPARC_BP_CC1(insn) != 0u));
                emit32(j, 0xB90063ECu); /* str w12, [sp, #JIT_OFF_BRCOND] */
            }
        } else { /* BPr */
            t_int64 disp16 = (t_int64)SEXT16((((insn >> 20) & 3u) << 14) | (insn & 0x3FFFu));
            uint32 xa = guest_read(j, SPARC_RS1(insn), A64_X9);
            /* [SPARCV9] A.3: BPr rcond field is bits [27:25], not [12:10] (which is MOVr). */
            uint32 rcond = (insn >> 25) & 0x7u;
            uint32 a64c = A64_COND_EQ;
            target = pc + ((t_uint64)disp16 << 2);
            if (j->am_mode)
                target &= 0xFFFFFFFFULL;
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
            emit32(j, 0xB90063ECu); /* str w12, [sp, #JIT_OFF_BRCOND] */
        }

        if (has_delay) {
            t_bool d_store = FALSE, d_signed = FALSE, d_dbl = FALSE;
            uint32 d_width = 0u, d_asi = JIT_ASI_DEFAULT;
            t_bool d_can_bail = is_save_or_restore(delay_insn) ||
                                is_mem_insn_ex(delay_insn, j->priv_mode, &d_store, &d_width, &d_signed, &d_asi) ||
                                is_ldd_std_insn(delay_insn, &d_store) ||
                                is_fp_mem_insn(delay_insn, j->pef_mode, &d_store, &d_dbl);
            uint32 skip_delay_patch = 0u;
            if (d_can_bail) {
                /* Store exact dynamic npc before delay slot in case it bails. */
                emit32(j, 0x7100019Fu); /* cmp w12, #0 */
                emit_mov_imm64(j, A64_X9, target);
                emit_mov_imm64(j, A64_X10, fall_pc);
                emit32(j, 0x9A8A1129u); /* csel x9, x9, x10, ne */
                emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
            }
            if (annul) {
                skip_delay_patch = j->len;
                emit32(j, 0x3400000Cu); /* cbz w12, .skip_delay */
            }
            emit_delay_insn(j, ctx_key, delay_insn, pc + 4ULL, 0ULL, total_executed - 1u, TRUE);
            if (annul)
                patch_or(j, skip_delay_patch, ((uint32)(j->len - skip_delay_patch) & 0x7FFFFu) << 5);
        }

        emit32(j, 0xB94063ECu); /* ldr w12, [sp, #96] */
        emit32(j, 0x7100019Fu); /* cmp w12, #0 */
        emit_mov_imm64(j, A64_X9, target);
        emit_mov_imm64(j, A64_X10, fall_pc);
        emit32(j, 0x9A8A1129u); /* csel x9, x9, x10, ne */
        emit_str64_off(j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
        emit32(j, j->am_mode ? 0x1100112Au : 0x9100112Au); /* add w10/x10, w9/x9, #4 */
        emit_str64_off(j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
        emit_block_chain_exit(j, j->written_mask, total_executed, TRUE, target, TRUE, fall_pc);
    }
}

/* --- Block Compiler --- */

static sparc_jit_fn compile_block(SPARC_CPU *cpu, t_uint64 start_pc, t_uint64 vpage,
                                  t_uint64 ppage, uint16 ctx_key, uint8 win_key,
                                  const uint8 *hp,
                                  void **chain_entry_out, uint16 *code_bytes_out,
                                  uint8 *is_pure_poll_out, uint32 direct_exit_off_out[2],
                                  t_uint64 direct_target_out[2], uint8 *direct_patched_mask_out)
{
    struct SPARC_JIT_STATE *st = cpu->jit;
    uint32 insns[SPARC_JIT_MAX_INSNS];
    t_bool is_br[SPARC_JIT_MAX_INSNS];
    t_bool ccr_needed[SPARC_JIT_MAX_INSNS];
    uint32 n = 0;
    uint32 counts[32];
    JIT_CTX j;
    uint32 i, r;
    t_bool has_win_op = FALSE;
    t_bool has_store = FALSE;
    t_bool has_call = FALSE;
    t_bool has_tick_rd = FALSE;
    t_bool is_pure_poll = FALSE;
    uint32 gbank = (cpu->pstate & PSTATE_IG) ? 3u :
                   (cpu->pstate & PSTATE_MG) ? 2u :
                   (cpu->pstate & PSTATE_AG) ? 1u : 0u;
    t_bool am_mode = (cpu->pstate & PSTATE_AM) != 0u;
    t_bool priv_mode = (cpu->pstate & PSTATE_PRIV) != 0u;
    t_bool bypass_mode = (ctx_key & 0x4000u) != 0u;
    t_bool pef_mode = (cpu->pstate & PSTATE_PEF) != 0u;
    uint32 *code_dst_rx;
    uint32 *code_dst_rw;
    uint32 chain_entry_off;
    uint32 max_insns = SPARC_JIT_MAX_INSNS;
    t_uint64 want_tag;

    if (st == NULL || st->arena == NULL || st->arena_rw == NULL)
        return NULL;
    if (st->arena_used + SPARC_JIT_BLOCK_MAX_BYTES > SPARC_JIT_CODE_SIZE) {
        st->stat_arena_resets++;
        sparc_jit_invalidate_all(cpu);
    }

    memset(counts, 0, sizeof(counts));
    memset(is_br, 0, sizeof(is_br));

    /* Publish conservative code-page/subpage bits before reading guest instructions (P1-5). */
    {
        t_uint64 p = ppage >> SPARC_PAGE_SHIFT;
        if (p < JIT_BITMAP_PAGES) {
            uint32 off0 = (uint32)(start_pc & SPARC_PAGE_MASK);
            uint32 off1 = off0 + (uint32)(max_insns * 4u) - 1u;
            t_uint64 smask, bit, prev;
            if (off1 > (uint32)SPARC_PAGE_MASK)
                off1 = (uint32)SPARC_PAGE_MASK;
            smask = jit_subpage_mask(off0, off1);
            bit = 1ULL << (p & 63u);
            __atomic_fetch_or(&jit_subpage_bitmap[p], smask, __ATOMIC_ACQ_REL);
            prev = __atomic_fetch_or(&jit_code_bitmap[p >> 6], bit, __ATOMIC_ACQ_REL);
            if ((prev & bit) == 0ULL) {
                sparc_utlb_evict_write_phys(cpu, ppage);
                if (sparc_ncpus > 1u) {
                    uint32 ci;
                    for (ci = 0u; ci < sparc_ncpus && ci < SPARC_MAX_CPUS; ci++) {
                        if (ci != cpu->upa_mid)
                            __atomic_fetch_add(&sparc_cpus[ci].utlb_dgen, 1u, __ATOMIC_RELEASE);
                    }
                }
            }
        }
    }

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
            if (SPARC_OP(insn) == 1u)
                has_call = TRUE;
            if (annul_ba) {
                insns[n] = insn;
                is_br[n] = TRUE;
                n++;
                break;
            }
            if (n + 1u < max_insns && ((cur_pc + 4ULL) & ~SPARC_PAGE_MASK) == vpage) {
                uint32 dinsn = (uint32)sparc_ram_load_be(hp + ((cur_pc + 4ULL) & SPARC_PAGE_MASK), 4);
                t_bool d_store = FALSE, d_signed = FALSE, d_dbl = FALSE;
                uint32 d_width = 0u, d_asi = JIT_ASI_DEFAULT;
                t_bool d_mem = is_mem_insn_ex(dinsn, priv_mode, &d_store, &d_width, &d_signed, &d_asi);
                t_bool d_ldd = is_ldd_std_insn(dinsn, &d_store);
                t_bool d_fpm = is_fp_mem_insn(dinsn, pef_mode, &d_store, &d_dbl);
                /* CALL delay-slot memory ops preserve cpu->npc=target on bailout ([SPARCV9] 6.3.5). */
                t_bool d_sr = is_save_or_restore(dinsn);
                if (is_pure_alu_or_sethi(dinsn) || d_sr || d_mem || d_ldd || d_fpm) {
                    if (d_sr)
                        has_win_op = TRUE;
                    if ((d_mem || d_ldd || d_fpm) && d_store)
                        has_store = TRUE;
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
        if (!is_supported_straight(insn, priv_mode, pef_mode))
            break;
        if (is_save_or_restore(insn))
            has_win_op = TRUE;
        if (SPARC_OP(insn) == 2u && SPARC_OP3(insn) == 0x28u && SPARC_RS1(insn) == 4u)
            has_tick_rd = TRUE;
        {
            t_bool st_flag = FALSE, sg_flag = FALSE, dbl_flag = FALSE, is64_flag = FALSE;
            uint32 w_dummy = 0, asi_dummy = 0;
            if ((is_mem_insn_ex(insn, priv_mode, &st_flag, &w_dummy, &sg_flag, &asi_dummy) && st_flag) ||
                (is_ldd_std_insn(insn, &st_flag) && st_flag) ||
                (is_fp_mem_insn(insn, pef_mode, &st_flag, &dbl_flag) && st_flag) ||
                is_swap_or_ldstub_insn(insn, priv_mode, &dbl_flag, &asi_dummy) ||
                is_cas_insn(insn, priv_mode, &is64_flag, &asi_dummy))
                has_store = TRUE;
        }
        insns[n] = insn;
        count_gpr_uses(insn, counts);
        n++;
    }

    if (n < 2u)
        return NULL;

    is_pure_poll = (!has_store && !has_win_op && !has_call && !has_tick_rd);

    /* Backward dead-CCR liveness pass over insns[0..n-1] (live at exit & every bail). */
    {
        t_bool live = TRUE;
        int k;
        for (k = (int)n - 1; k >= 0; k--) {
            uint32 ins = insns[k];
            t_bool is_annul_delay = (k >= 1 && is_br[k - 1] && SPARC_A(insns[k - 1]) != 0u);
            if (insn_writes_ccr(ins)) {
                ccr_needed[k] = live;
                /* An annulled delay slot executes conditionally, so it cannot kill live CCR. */
                if (!is_annul_delay)
                    live = FALSE;
            } else {
                ccr_needed[k] = FALSE;
            }
            if (insn_reads_ccr(ins) || insn_can_bail(ins, priv_mode, pef_mode))
                live = TRUE;
        }
    }

    memset(&j, 0, sizeof(j));
    code_dst_rx = (uint32 *)(st->arena + st->arena_used);
    code_dst_rw = (uint32 *)(st->arena_rw + st->arena_used);
    j.buf = code_dst_rw;
    j.cap = SPARC_JIT_BLOCK_MAX_BYTES / 4u;
    j.gbank = gbank;
    j.am_mode = am_mode;
    j.priv_mode = priv_mode;
    j.bypass_mode = bypass_mode;
    j.pef_mode = pef_mode;
    j.smp_mode = ((win_key & 16u) != 0u);
    j.code_base_off = st->arena_used;
    j.slice_exit_off = st->slice_exit_off;
    j.trampoline_off = st->trampoline_off;
    j.block_start_pc = start_pc;
    j.is_pure_poll = is_pure_poll;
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

    jit_write_begin(st, code_dst_rx, SPARC_JIT_BLOCK_MAX_BYTES);

    /* Outer C-ABI slice entry prologue: save x19..x30, sp -= 160 */
    emit32(&j, 0xA9B67BFDu); /* stp x29, x30, [sp, #-160]! */
    emit32(&j, 0xA90153F3u); /* stp x19, x20, [sp, #16] */
    emit32(&j, 0xA9025BF5u); /* stp x21, x22, [sp, #32] */
    emit32(&j, 0xA90363F7u); /* stp x23, x24, [sp, #48] */
    emit32(&j, 0xA9046BF9u); /* stp x25, x26, [sp, #64] */
    emit32(&j, 0xA90573FBu); /* stp x27, x28, [sp, #80] */
    emit32(&j, 0xAA0003F3u); /* mov x19, x0 (cpu) */

    emit_str32_sp(&j, A64_XZR, JIT_OFF_TOTAL);    /* total_insns = 0 */
    emit_str32_sp(&j, 1u, JIT_OFF_BUDGET);        /* rem_budget = w1 */
    emit_str32_sp(&j, A64_XZR, JIT_OFF_EXECCNT);  /* chain_exec_count = 0 */
    emit_str64_sp(&j, 2u, JIT_OFF_EXECOUT);       /* exec_count_out = x2 */
    emit_str64_sp(&j, 3u, JIT_OFF_VPAGE);         /* cur_vpage = x3 */
    emit_str64_sp(&j, 4u, JIT_OFF_PPAGE);         /* cur_ppage = x4 */
    emit_str32_sp(&j, 5u, JIT_OFF_CTXWIN);        /* ctx_win_key = w5 */

    emit_ldr32_off(&j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, pstate));
    emit_str32_sp(&j, A64_X12, JIT_OFF_PSTATE);
    emit_ldr64_off(&j, A64_X12, A64_X19, (uint32)offsetof(SPARC_CPU, jit));
    emit_str64_sp(&j, A64_X12, JIT_OFF_STATE);

    /* Always initialize both x27/x28 once per slice so chained blocks stay live. */
    emit_ldr32_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, cwp));
    emit32(&j, 0x12000929u); /* and w9, w9, #7 */
    emit_recompute_win_ptrs(&j, A64_X9, TRUE, TRUE);

    /* Fast inner chained entry skips the slice prologue entirely. */
    chain_entry_off = j.code_base_off + j.len * 4u;

    for (r = 1u; r < 32u; r++) {
        if (j.gpr_map[r] >= 0)
            emit_load_guest_reg(&j, (uint32)j.gpr_map[r], r);
    }

    for (i = 0; i < n; i++) {
        t_uint64 cur_pc = start_pc + (t_uint64)i * 4ULL;
        uint32 insn = insns[i];
        t_bool is_store = FALSE, is_signed = FALSE, is_dbl = FALSE, is_64 = FALSE;
        uint32 width = 0, asi_kind = JIT_ASI_DEFAULT;

        if (j.overflow)
            break;
        if (is_br[i]) {
            t_bool has_delay = (i + 1u < n);
            emit_branch_or_call(&j, ctx_key, insn, has_delay ? insns[i + 1u] : 0u,
                                has_delay, cur_pc, n, FALSE);
            break;
        }
        /* Fuse *cc ALU immediately followed by BPcc/Bicc directly via ARM64 NZCV. */
        if (i + 1u < n && is_br[i + 1u] && is_fusable_cc_alu(insn)) {
            uint32 br_insn = insns[i + 1u];
            uint32 op2 = SPARC_OP2(br_insn);
            t_bool has_delay = (i + 2u < n);
            t_bool delay_ok = (!has_delay || !delay_reads_ccr(insns[i + 2u]));
            if (SPARC_OP(br_insn) == 0u && (op2 == 1u || op2 == 2u) && delay_ok) {
                t_bool use_xcc = (op2 == 1u) && (SPARC_BP_CC1(br_insn) != 0u);
                uint32 a64_cond = 0u;
                if (sparc_cond_to_a64_fused(SPARC_COND(br_insn), SPARC_OP3(insn), &a64_cond)) {
                    /* If delay slot unconditionally overwrites CCR without reading/bailing, skip cpu->ccr store. */
                    t_bool fused_write_ccr = TRUE;
                    if (has_delay && insn_writes_ccr(insns[i + 2u]) &&
                        !insn_reads_ccr(insns[i + 2u]) &&
                        !insn_can_bail(insns[i + 2u], priv_mode, pef_mode) &&
                        SPARC_A(br_insn) == 0u) {
                        fused_write_ccr = FALSE;
                    }
                    emit_fused_cc_alu(&j, insn, a64_cond, use_xcc, fused_write_ccr);
                    emit_branch_or_call(&j, ctx_key, br_insn, has_delay ? insns[i + 2u] : 0u,
                                        has_delay, cur_pc + 4ULL, n, TRUE);
                    break;
                }
            }
        }
        if (is_mem_insn_ex(insn, priv_mode, &is_store, &width, &is_signed, &asi_kind)) {
            emit_mem_op(&j, ctx_key, insn, cur_pc, cur_pc + 4ULL, i,
                        is_store, width, is_signed, asi_kind, FALSE);
        } else if (is_ldd_std_insn(insn, &is_store)) {
            emit_ldd_std_op(&j, insn, cur_pc, cur_pc + 4ULL, i, is_store, FALSE);
        } else if (is_fp_mem_insn(insn, pef_mode, &is_store, &is_dbl)) {
            emit_fp_mem_op(&j, insn, cur_pc, cur_pc + 4ULL, i, is_store, is_dbl, FALSE);
        } else if (is_swap_or_ldstub_insn(insn, priv_mode, &is_dbl, &asi_kind)) {
            emit_swap_or_ldstub_op(&j, insn, cur_pc, i, is_dbl, asi_kind);
        } else if (is_cas_insn(insn, priv_mode, &is_64, &asi_kind)) {
            emit_casa_op(&j, insn, cur_pc, i, is_64, asi_kind);
        } else if (is_save_or_restore(insn)) {
            emit_save_restore(&j, insn, cur_pc, cur_pc + 4ULL, i, FALSE);
        } else if (is_divx_insn(insn)) {
            emit_divx_op(&j, insn, cur_pc, i);
        } else if (is_rd_asr_insn(insn)) {
            emit_rd_asr_op(&j, insn, cur_pc, i);
        } else if (is_scalar_fp_insn(insn, pef_mode)) {
            emit_scalar_fp_op(&j, insn, cur_pc, i);
        } else {
            emit_alu_or_sethi(&j, insn, ccr_needed[i]);
        }

        if (i + 1u == n) {
            t_uint64 end_pc = start_pc + (t_uint64)n * 4ULL;
            t_uint64 end_npc;
            if (am_mode)
                end_pc &= 0xFFFFFFFFULL;
            end_npc = end_pc + 4ULL;
            if (am_mode)
                end_npc &= 0xFFFFFFFFULL;
            emit_mov_imm64(&j, A64_X9, end_pc);
            emit_str64_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
            emit_mov_imm64(&j, A64_X10, end_npc);
            emit_str64_off(&j, A64_X10, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
            emit_block_chain_exit(&j, j.written_mask, n, TRUE, end_pc, FALSE, 0ULL);
        }
    }

    /* Emit coalesced bail stubs (identical consecutive sites share one stub). */
    {
        uint32 last_stub_idx = 0u;
        for (i = 0; i < j.bail_count; i++) {
            uint32 patch_idx;
            t_bool reuse;
            if (j.overflow)
                break;
            patch_idx = j.bail_patches[i];
            reuse = (i > 0u &&
                     j.bail_pcs[i] == j.bail_pcs[i - 1u] &&
                     j.bail_npcs[i] == j.bail_npcs[i - 1u] &&
                     j.bail_insns[i] == j.bail_insns[i - 1u] &&
                     j.bail_keep_npc[i] == j.bail_keep_npc[i - 1u]);
            if (reuse) {
                int32 rel = (int32)(last_stub_idx - patch_idx);
                patch_or(&j, patch_idx, ((uint32)rel & 0x7FFFFu) << 5);
            } else {
                int32 rel = (int32)(j.len - patch_idx);
                last_stub_idx = j.len;
                patch_or(&j, patch_idx, ((uint32)rel & 0x7FFFFu) << 5);
                emit_mov_imm64(&j, A64_X9, j.bail_pcs[i]);
                emit_str64_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, pc));
                if (!j.bail_keep_npc[i]) {
                    emit_mov_imm64(&j, A64_X9, j.bail_npcs[i]);
                    emit_str64_off(&j, A64_X9, A64_X19, (uint32)offsetof(SPARC_CPU, npc));
                }
                emit_epilogue_bail(&j, j.mapped_mask, j.bail_insns[i]);
            }
        }
    }

    if (j.overflow) {
        jit_write_end(st, code_dst_rx, SPARC_JIT_BLOCK_MAX_BYTES, 0u);
        return NULL;
    }

    /* Patch static same-page direct edges immediately at compile time (zero extra barrier):
     * self-loops -> own chain_entry; already-compiled same-page targets -> their chain_entry. */
    *direct_patched_mask_out = 0u;
    want_tag = SPARC_JIT_PACK_TAG(st->gen, win_key, ctx_key);
    {
        uint32 e;
        for (e = 0u; e < 2u; e++) {
            uint32 exit_off = j.direct_exit_off[e];
            t_uint64 tgt = j.direct_target[e];
            if (exit_off == 0u || ((tgt & ~SPARC_PAGE_MASK) != vpage))
                continue;
            if (tgt == start_pc) {
                int32 rel = (int32)((t_int64)chain_entry_off - (t_int64)exit_off) / 4;
                uint32 *p_rw = (uint32 *)(st->arena_rw + exit_off);
                *p_rw = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
                *direct_patched_mask_out |= (uint8)(SPARC_JIT_FLAG_PATCHED0 << e);
            } else {
                uint32 tset = (uint32)(((tgt >> 2) ^ (tgt >> 13)) & (SPARC_JIT_CACHE_SETS - 1u));
                SPARC_JIT_SLOT *tb = &st->cache[tset * SPARC_JIT_CACHE_WAYS];
                uint32 tw;
                for (tw = 0u; tw < SPARC_JIT_CACHE_WAYS; tw++) {
                    if (tb[tw].chain_entry != NULL && tb[tw].tag == want_tag &&
                        tb[tw].vpage == vpage && tb[tw].start_pc == tgt && tb[tw].ppage == ppage) {
                        uint32 tgt_off = (uint32)((uintptr_t)tb[tw].chain_entry - (uintptr_t)st->arena);
                        int32 rel = (int32)((t_int64)tgt_off - (t_int64)exit_off) / 4;
                        uint32 *p_rw = (uint32 *)(st->arena_rw + exit_off);
                        *p_rw = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
                        *direct_patched_mask_out |= (uint8)(SPARC_JIT_FLAG_PATCHED0 << e);
                        break;
                    }
                }
            }
        }
    }

    jit_write_end(st, code_dst_rx, SPARC_JIT_BLOCK_MAX_BYTES, (size_t)j.len * 4u);
    st->arena_used += ((j.len * 4u) + 15u) & ~15u;
    st->stat_compiled++;

    {
        t_uint64 p = ppage >> SPARC_PAGE_SHIFT;
        if (p < JIT_BITMAP_PAGES) {
            uint32 off0 = (uint32)(start_pc & SPARC_PAGE_MASK);
            uint32 off1 = off0 + (uint32)(n * 4u) - 1u;
            t_uint64 smask = jit_subpage_mask(off0, off1);
            t_uint64 bit = 1ULL << (p & 63u);
            t_uint64 prev;
            /* Publish sub-page bits before coarse page bit & utlb_write eviction. */
            __atomic_fetch_or(&jit_subpage_bitmap[p], smask, __ATOMIC_ACQ_REL);
            prev = __atomic_fetch_or(&jit_code_bitmap[p >> 6], bit, __ATOMIC_ACQ_REL);
            if ((prev & bit) == 0ULL) {
                sparc_utlb_evict_write_phys(cpu, ppage);
                if (sparc_ncpus > 1u) {
                    /* Evict stale utlb_write entries on sibling vCPUs atomically. */
                    uint32 ci;
                    for (ci = 0u; ci < sparc_ncpus && ci < SPARC_MAX_CPUS; ci++) {
                        if (ci != cpu->upa_mid)
                            __atomic_fetch_add(&sparc_cpus[ci].utlb_dgen, 1u, __ATOMIC_RELEASE);
                    }
                }
            }
        }
    }
    *chain_entry_out = (void *)(uintptr_t)(st->arena + chain_entry_off);
    *code_bytes_out = (uint16)(n * 4u);
    *is_pure_poll_out = is_pure_poll ? 1u : 0u;
    direct_exit_off_out[0] = j.direct_exit_off[0];
    direct_exit_off_out[1] = j.direct_exit_off[1];
    direct_target_out[0] = j.direct_target[0];
    direct_target_out[1] = j.direct_target[1];
    return (sparc_jit_fn)(uintptr_t)code_dst_rx;
}

uint32 sparc_jit_exec(SPARC_CPU *cpu, int32 max_budget)
{
    static int no_jit = -1;
    struct SPARC_JIT_STATE *st = cpu->jit;
    uint32 total_insns = 0u;
    uint32 exec_cnt = 0u;
    uint32 entry_pstate;
    uint16 ctx_key;
    uint8 gbank, win_key;
    uint32 ctx_win_key;
    t_uint64 pc = cpu->pc;
    t_uint64 cur_vpage;
    t_uint64 ppage = 0ULL;
    const uint8 *hp = NULL;
    uint32 set, w;
    SPARC_JIT_SLOT *bucket, *s = NULL;

    if (no_jit < 0) {
        const char *env = getenv("SPARC_NO_JIT");
        no_jit = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    if (no_jit || max_budget < (int32)SPARC_JIT_MAX_INSNS || st == NULL)
        return 0u;

    /* Drain any queued SMC / async-DMA invalidations before running cached code. */
    if (__atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE) !=
        __atomic_load_n(&cpu->smc_tail, __ATOMIC_RELAXED) ||
        __atomic_load_n(&cpu->smc_overflow, __ATOMIC_ACQUIRE)) {
        sparc_jit_drain_smc(cpu);
    }

    entry_pstate = cpu->pstate;
    if (entry_pstate & PSTATE_AM)
        pc &= 0xFFFFFFFFULL;
    cur_vpage = pc & ~SPARC_PAGE_MASK;
    ctx_key = sparc_immu_ctx_key(cpu);
    gbank = (uint8)((entry_pstate & PSTATE_IG) ? 3u :
                    (entry_pstate & PSTATE_MG) ? 2u :
                    (entry_pstate & PSTATE_AG) ? 1u : 0u);
    /* CWP-independent; pack PSTATE_AM (bit 2), PSTATE_PEF (bit 3), and smp_active (bit 4). */
    win_key = (uint8)(gbank | ((entry_pstate & PSTATE_AM) ? 4u : 0u) |
                      ((entry_pstate & PSTATE_PEF) ? 8u : 0u) |
                      (__atomic_load_n(&sparc_smp_active, __ATOMIC_ACQUIRE) ? 16u : 0u));
    ctx_win_key = (uint32)ctx_key | ((uint32)win_key << 16);

    if (cpu->ifetch_page.valid &&
        cpu->ifetch_page.gen == cpu->utlb_igen &&
        cpu->ifetch_page.ctx_key == ctx_key &&
        cpu->ifetch_page.vpage_base == cur_vpage) {
        ppage = cpu->ifetch_page.ppage_base;
        hp = cpu->ifetch_page.host_page;
    } else {
        uint32 insn_dummy = 0;
        if (!sparc_ifetch_fast(cpu, pc, &insn_dummy))
            return 0u;
        if (!cpu->ifetch_page.valid || cpu->ifetch_page.vpage_base != cur_vpage)
            return 0u;
        ppage = cpu->ifetch_page.ppage_base;
        hp = cpu->ifetch_page.host_page;
    }
    if (ppage >= cpu->ram_size_bytes || hp == NULL)
        return 0u;

    set = (uint32)(((pc >> 2) ^ (pc >> 13)) & (SPARC_JIT_CACHE_SETS - 1u));
    bucket = &st->cache[set * SPARC_JIT_CACHE_WAYS];
    {
        t_uint64 want_tag = SPARC_JIT_PACK_TAG(st->gen, win_key, ctx_key);
        for (w = 0u; w < SPARC_JIT_CACHE_WAYS; w++) {
            SPARC_JIT_SLOT *cand = &bucket[w];
            if (cand->tag == want_tag && cand->start_pc == pc && cand->ppage == ppage) {
                s = cand;
                break;
            }
        }
    }

    if (s != NULL && s->entry == NULL) {
        if (s->hits < SPARC_JIT_HOT_THRESH) {
            s->hits++;
            return 0u;
        }
        {
            void *chain_entry = NULL;
            uint16 code_bytes = 0u;
            uint8 is_pure_poll = 0u;
            uint32 direct_exit_off[2] = { 0u, 0u };
            t_uint64 direct_target[2] = { 0ULL, 0ULL };
            uint8 direct_patched_mask = 0u;
            int32 s_idx = (int32)(s - st->cache);
            sparc_jit_fn fn = compile_block(cpu, pc, cur_vpage, ppage, ctx_key, win_key, hp,
                                            &chain_entry, &code_bytes, &is_pure_poll,
                                            direct_exit_off, direct_target, &direct_patched_mask);
            if (fn == NULL)
                return 0u;
            /*
             * compile_block() may trigger sparc_jit_invalidate_all() on arena
             * exhaustion, zeroing the slot and bumping st->gen. Re-populate
             * the slot identity before publishing s->entry.
             */
            s->start_pc = pc;
            s->vpage = cur_vpage;
            s->ppage = ppage;
            s->tag = SPARC_JIT_PACK_TAG(st->gen, win_key, ctx_key);
            /* Shield freshly compiled blocks from instant 1-hit cold eviction. */
            if (s->hits < SPARC_JIT_HOT_THRESH * 4u)
                s->hits = (uint16)(SPARC_JIT_HOT_THRESH * 4u);
            s->entry = fn;
            s->chain_entry = chain_entry;
            s->code_bytes = code_bytes;
            s->flags = (uint8)((is_pure_poll ? SPARC_JIT_FLAG_PURE_POLL : 0u) |
                               direct_patched_mask);
            s->direct_exit_off[0] = direct_exit_off[0];
            s->direct_exit_off[1] = direct_exit_off[1];
            st->direct_target[s_idx][0] = direct_target[0];
            st->direct_target[s_idx][1] = direct_target[1];
            {
                uint32 p = (uint32)(ppage >> SPARC_PAGE_SHIFT);
                if (p < JIT_BITMAP_PAGES) {
                    uint32 new_chain_off = (uint32)((uintptr_t)chain_entry - (uintptr_t)st->arena);
                    int32 k;
                    jit_slot_link(st, s_idx, p);
                    /* Backpatch any already-compiled same-page callers targeting pc. */
                    for (k = st->page_head[p]; k >= 0; k = st->slot_next[k]) {
                        SPARC_JIT_SLOT *caller = &st->cache[k];
                        uint32 e;
                        if (k == s_idx || caller->tag != s->tag || caller->vpage != cur_vpage)
                            continue;
                        for (e = 0u; e < 2u; e++) {
                            uint8 pbit = (uint8)(SPARC_JIT_FLAG_PATCHED0 << e);
                            if (caller->direct_exit_off[e] != 0u &&
                                !(caller->flags & pbit) &&
                                st->direct_target[k][e] == pc) {
                                jit_patch_branch_site(st, caller->direct_exit_off[e], new_chain_off);
                                caller->flags |= pbit;
                            }
                        }
                    }
                }
            }
        }
    } else if (s == NULL) {
        /* Miss: pick empty/stale way first, otherwise coldest way. Protect hot
         * compiled blocks from 1-hit cold-miss thrashing via hit-decay admission. */
        int32 s_idx;
        t_bool found_free = FALSE;
        s = &bucket[0];
        for (w = 0u; w < SPARC_JIT_CACHE_WAYS; w++) {
            if ((uint32)(bucket[w].tag >> 32) != st->gen ||
                (bucket[w].entry == NULL && bucket[w].hits == 0u)) {
                s = &bucket[w];
                found_free = TRUE;
                break;
            }
            if (bucket[w].hits < s->hits)
                s = &bucket[w];
        }
        if (!found_free && s->entry != NULL && s->hits > SPARC_JIT_HOT_THRESH) {
            s->hits >>= 1;
            return 0u;
        }
        s_idx = (int32)(s - st->cache);
        if (s->entry != NULL || st->slot_pidx[s_idx] >= 0)
            jit_evict_slot(st, s_idx);
        s->start_pc = pc;
        s->vpage = cur_vpage;
        s->ppage = ppage;
        s->tag = SPARC_JIT_PACK_TAG(st->gen, win_key, ctx_key);
        s->hits = 1u;
        s->code_bytes = 0u;
        s->flags = 0u;
        s->direct_exit_off[0] = 0u;
        s->direct_exit_off[1] = 0u;
        st->direct_target[s_idx][0] = 0ULL;
        st->direct_target[s_idx][1] = 0ULL;
        s->entry = NULL;
        s->chain_entry = NULL;
        return 0u;
    }

    total_insns = s->entry(cpu, max_budget, &exec_cnt, cur_vpage, ppage, ctx_win_key);
    if (total_insns > 0u) {
        st->stat_exec += exec_cnt;
        st->stat_insns += total_insns;
    }
    if (s->hits < 65535u)
        s->hits++;
    return total_insns;
}

#else

typedef int sparc_jit_unused_tu_t;

#endif /* SPARC_HAS_ARM64_JIT */
