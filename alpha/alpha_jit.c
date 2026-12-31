/* alpha_jit.c: Optional ARM64 basic-block JIT for Alpha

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
*/

#include "alpha_defs.h"

/* PERF [ARM64 JIT: macOS Apple Silicon + Linux AArch64]: Optional ARM64
   basic-block JIT prototype. Compiles hot non-PAL basic blocks (LDA/LDAH,
   non-trapping IALU, ILOG, ISHFT, utlb-backed aligned little-endian
   loads/stores, and block-terminating branches) with 8 KB page write-TLB SMC
   exclusion. Enabled by default on ARM64 (ALPHA_JIT_ENABLE=1). */

#if ALPHA_HAS_ARM64_JIT

#include <stddef.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if ALPHA_OS_APPLE
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#elif ALPHA_OS_LINUX
#include <sys/syscall.h>
#if defined(__NR_memfd_create)
#define ALPHA_JIT_USE_MEMFD 1
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001u
#endif
#else
#define ALPHA_JIT_USE_MEMFD 0
#endif
#endif

typedef char alpha_utlb_sz_check[(sizeof (ALPHA_UTLB_ENTRY) == 32) ? 1 : -1];
typedef char alpha_utlb_pow2_check[((ALPHA_UTLB_SIZE & (ALPHA_UTLB_SIZE - 1u)) == 0u) ? 1 : -1];
typedef char alpha_jit_sets_pow2_check[((ALPHA_JIT_CACHE_SETS & (ALPHA_JIT_CACHE_SETS - 1u)) == 0u) ? 1 : -1];

#if ALPHA_UTLB_SIZE == 256u
#define ALPHA_UTLB_IDX_IMMS 20u
#elif ALPHA_UTLB_SIZE == 512u
#define ALPHA_UTLB_IDX_IMMS 21u
#elif ALPHA_UTLB_SIZE == 1024u
#define ALPHA_UTLB_IDX_IMMS 22u
#elif ALPHA_UTLB_SIZE == 2048u
#define ALPHA_UTLB_IDX_IMMS 23u
#elif ALPHA_UTLB_SIZE == 4096u
#define ALPHA_UTLB_IDX_IMMS 24u
#else
#error "Unsupported ALPHA_UTLB_SIZE for ARM64 JIT UBFM mask"
#endif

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
#define A64_COND_HI 8u
#define A64_COND_GE 10u
#define A64_COND_LT 11u
#define A64_COND_GT 12u
#define A64_COND_LE 13u

#define JIT_BITMAP_PAGES (1024u * 1024u / 8u) /* 1024 MB / 8 KB = 131072 pages */
#define JIT_BITMAP_WORDS (JIT_BITMAP_PAGES / 64u)
#define JIT_PROLOGUE_INSNS 9u
#define JIT_CHAIN_PENDING_MAX 8192u
#define JIT_CHAIN_HASH_SIZE 1024u

typedef void (*alpha_jit_fn)(ALPHA_JIT_CTX *ctx);

typedef struct {
    t_uint64 vpage;
    t_uint64 ppage;
    t_uint64 start_pc;
    uint32   gen;
    uint16   mode_ctx;
    uint16   hits;
    uint32   block_flags;
    alpha_jit_fn fn;
} ALPHA_JIT_SLOT;

typedef struct {
    uint32  *patch_addr;
    t_uint64 target_pc;
    t_uint64 ppage;
    uint32   gen;
    int32    next;
    uint16   mode_ctx;
    uint16   valid;
} ALPHA_JIT_CHAIN_SITE;

/* Per-vCPU private JIT code cache and arena state (zero shared mutable
   code-cache pointers across threads). */
typedef struct {
    uint8               *arena;
    uint8               *arena_rw;
#if ALPHA_OS_LINUX && ALPHA_JIT_USE_MEMFD
    int                  memfd;
    t_bool               using_memfd;
#endif
    uint32               arena_used;
    uint32               gen;
    ALPHA_JIT_SLOT       cache[ALPHA_JIT_CACHE_SETS][ALPHA_JIT_CACHE_WAYS];
    uint8                cache_rr[ALPHA_JIT_CACHE_SETS];
    ALPHA_JIT_CHAIN_SITE chain_sites[JIT_CHAIN_PENDING_MAX];
    uint32               chain_count;
    int32                chain_head[JIT_CHAIN_HASH_SIZE];
    t_uint64             stat_compiled;
    t_uint64             stat_exec;
    t_uint64             stat_insns;
    t_uint64             stat_invals;
    t_uint64             stat_arena_resets;
} ALPHA_JIT_STATE;

/* Shared atomic SMC bitmap: relaxed loads on KSEG fast path; cold 0->1
   transitions serialized by alpha_jit_bm_lock (lowest lock in hierarchy). */
static _Atomic t_uint64 jit_code_bitmap[JIT_BITMAP_WORDS];

static ALPHA_JIT_STATE *jit_cur_state (void)
{
ALPHA_VCPU *v = alpha_smp_cur_vcpu ();
if (v->jit_state == NULL)
    v->jit_state = alpha_jit_state_create ();
return (ALPHA_JIT_STATE *) v->jit_state;
}

static void jit_write_begin (ALPHA_JIT_STATE *st, void *rx_start, size_t len)
{
#if ALPHA_OS_APPLE
    (void) st;
    (void) rx_start;
    (void) len;
    pthread_jit_write_protect_np (0);
#elif ALPHA_OS_LINUX
#if ALPHA_JIT_USE_MEMFD
    if (st != NULL && st->using_memfd) {
        (void) rx_start;
        (void) len;
        return; /* Write directly via st->arena_rw alias; zero mprotect() TLB shootdowns */
        }
#else
    (void) st;
#endif
    {
        uintptr_t ps = (uintptr_t) sysconf (_SC_PAGESIZE);
        uintptr_t a0 = (uintptr_t) rx_start & ~(ps - 1u);
        uintptr_t a1 = ((uintptr_t) rx_start + len + ps - 1u) & ~(ps - 1u);
        mprotect ((void *) a0, (size_t) (a1 - a0), PROT_READ | PROT_WRITE);
    }
#endif
}

static void jit_write_end (ALPHA_JIT_STATE *st, void *rx_start, size_t len)
{
#if ALPHA_OS_APPLE
    (void) st;
    pthread_jit_write_protect_np (1);
    sys_icache_invalidate (rx_start, len);
#elif ALPHA_OS_LINUX
#if ALPHA_JIT_USE_MEMFD
    if (st != NULL && st->using_memfd) {
        __builtin___clear_cache ((char *) rx_start, (char *) rx_start + len);
        return;
        }
#else
    (void) st;
#endif
    {
        uintptr_t ps = (uintptr_t) sysconf (_SC_PAGESIZE);
        uintptr_t a0 = (uintptr_t) rx_start & ~(ps - 1u);
        uintptr_t a1 = ((uintptr_t) rx_start + len + ps - 1u) & ~(ps - 1u);
        mprotect ((void *) a0, (size_t) (a1 - a0), PROT_READ | PROT_EXEC);
        __builtin___clear_cache ((char *) rx_start, (char *) rx_start + len);
    }
#endif
}

void *alpha_jit_state_create (void)
{
ALPHA_JIT_STATE *st = (ALPHA_JIT_STATE *) calloc (1u, sizeof (ALPHA_JIT_STATE));
if (st == NULL)
    return NULL;
#if ALPHA_OS_LINUX && ALPHA_JIT_USE_MEMFD
st->memfd = -1;
#endif
#if ALPHA_OS_APPLE
st->arena = (uint8 *) mmap (NULL, ALPHA_JIT_CODE_SIZE,
                            PROT_READ | PROT_WRITE | PROT_EXEC,
                            MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
st->arena_rw = st->arena;
#elif ALPHA_OS_LINUX
#if ALPHA_JIT_USE_MEMFD
{
    int fd = (int) syscall (__NR_memfd_create, "alpha_jit", MFD_CLOEXEC);
    if (fd >= 0 && ftruncate (fd, (off_t) ALPHA_JIT_CODE_SIZE) == 0) {
        uint8 *rw = (uint8 *) mmap (NULL, ALPHA_JIT_CODE_SIZE,
                                    PROT_READ | PROT_WRITE,
                                    MAP_SHARED, fd, 0);
        uint8 *rx = (uint8 *) mmap (NULL, ALPHA_JIT_CODE_SIZE,
                                    PROT_READ | PROT_EXEC,
                                    MAP_SHARED, fd, 0);
        if (rw != MAP_FAILED && rx != MAP_FAILED) {
            st->memfd = fd;
            st->arena_rw = rw;
            st->arena = rx;
            st->using_memfd = TRUE;
            }
        else {
            if (rw != MAP_FAILED) munmap (rw, ALPHA_JIT_CODE_SIZE);
            if (rx != MAP_FAILED) munmap (rx, ALPHA_JIT_CODE_SIZE);
            close (fd);
            }
        }
    else if (fd >= 0) {
        close (fd);
        }
}
#endif
if (st->arena == NULL) {
    st->arena = (uint8 *) mmap (NULL, ALPHA_JIT_CODE_SIZE,
                                PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANON, -1, 0);
    st->arena_rw = st->arena;
    }
#endif
if (st->arena == MAP_FAILED) {
    st->arena = NULL;
    st->arena_rw = NULL;
    }
st->arena_used = 0u;
st->gen = 1u;
st->chain_count = 0u;
memset (st->chain_head, 0xFF, sizeof (st->chain_head));
return st;
}

void alpha_jit_state_free (void *state)
{
ALPHA_JIT_STATE *st = (ALPHA_JIT_STATE *) state;
if (st == NULL)
    return;
#if ALPHA_OS_LINUX && ALPHA_JIT_USE_MEMFD
if (st->using_memfd) {
    if (st->arena_rw != NULL && st->arena_rw != st->arena)
        munmap (st->arena_rw, ALPHA_JIT_CODE_SIZE);
    if (st->memfd >= 0)
        close (st->memfd);
    }
#endif
if (st->arena != NULL)
    munmap (st->arena, ALPHA_JIT_CODE_SIZE);
free (st);
}

void alpha_jit_init (void)
{
ALPHA_JIT_STATE *st = jit_cur_state ();
uint32 i;
if (st == NULL)
    return;
st->arena_used = 0u;
st->gen = 1u;
memset (st->cache, 0, sizeof (st->cache));
memset (st->cache_rr, 0, sizeof (st->cache_rr));
for (i = 0; i < JIT_BITMAP_WORDS; i++)
    atomic_store_explicit (&jit_code_bitmap[i], 0ULL, memory_order_relaxed);
st->chain_count = 0u;
memset (st->chain_head, 0xFF, sizeof (st->chain_head));
}

void alpha_jit_invalidate_all (void)
{
ALPHA_JIT_STATE *st = jit_cur_state ();
uint32 i;
if (st == NULL)
    return;
st->stat_invals++;
st->arena_used = 0u;
st->gen++;
if (st->gen == 0u)
    st->gen = 1u;
memset (st->cache, 0, sizeof (st->cache));
memset (st->cache_rr, 0, sizeof (st->cache_rr));
if (alpha_ncpus <= 1u) {
    for (i = 0; i < JIT_BITMAP_WORDS; i++)
        atomic_store_explicit (&jit_code_bitmap[i], 0ULL, memory_order_relaxed);
    }
st->chain_count = 0u;
memset (st->chain_head, 0xFF, sizeof (st->chain_head));
}

void alpha_jit_invalidate_gen (void)
{
ALPHA_JIT_STATE *st = jit_cur_state ();
if (st == NULL)
    return;
st->stat_invals++;
st->gen++;
st->chain_count = 0u;
memset (st->chain_head, 0xFF, sizeof (st->chain_head));
if (st->gen == 0u)
    alpha_jit_invalidate_all ();
}

t_bool alpha_jit_is_code_page (t_uint64 ppage)
{
t_uint64 p = ppage >> ALPHA_PAGE_SHIFT;
if (p >= JIT_BITMAP_PAGES)
    return FALSE;
return (atomic_load_explicit (&jit_code_bitmap[p >> 6], memory_order_relaxed) &
        (1ULL << (p & 63u))) != 0ULL;
}

static void jit_inval_state_range (ALPHA_JIT_STATE *st, t_uint64 p0, t_uint64 p1)
{
if (st == NULL)
    return;
st->stat_invals++;
for (uint32 s = 0; s < ALPHA_JIT_CACHE_SETS; s++) {
    for (uint32 w = 0; w < ALPHA_JIT_CACHE_WAYS; w++) {
        if (st->cache[s][w].fn != NULL) {
            t_uint64 cp = st->cache[s][w].ppage >> ALPHA_PAGE_SHIFT;
            if (cp >= p0 && cp <= p1) {
                st->cache[s][w].fn = NULL;
                st->cache[s][w].hits = 0;
                }
            }
        }
    }
for (uint32 i = 0; i < st->chain_count; i++) {
    if (st->chain_sites[i].valid) {
        t_uint64 cp = st->chain_sites[i].ppage >> ALPHA_PAGE_SHIFT;
        if (cp >= p0 && cp <= p1)
            st->chain_sites[i].valid = 0u;
        }
    }
}

void alpha_jit_clear_bitmap_phys (t_uint64 pa, t_uint64 len)
{
t_uint64 end, p0, p1, p;
if (len == 0)
    return;
end = pa + len - 1ULL;
p0 = pa >> ALPHA_PAGE_SHIFT;
p1 = end >> ALPHA_PAGE_SHIFT;
if (p0 >= JIT_BITMAP_PAGES)
    return;
if (p1 >= JIT_BITMAP_PAGES)
    p1 = JIT_BITMAP_PAGES - 1ULL;
for (p = p0; p <= p1; p++) {
    t_uint64 mask = ~(1ULL << (p & 63u));
    atomic_fetch_and_explicit (&jit_code_bitmap[p >> 6], mask, memory_order_release);
    }
}

/* Unconditional local invalidation used when draining cross-vCPU SMC rings
   (never gated on jit_code_bitmap, which the sender clears after broadcast). */
void alpha_jit_invalidate_phys_local (t_uint64 pa, t_uint64 len)
{
ALPHA_JIT_STATE *st = (alpha_cur_vcpu != NULL) ? (ALPHA_JIT_STATE *) alpha_cur_vcpu->jit_state : NULL;
t_uint64 end, p0, p1;
if (st == NULL || len == 0)
    return;
end = pa + len - 1ULL;
p0 = pa >> ALPHA_PAGE_SHIFT;
p1 = end >> ALPHA_PAGE_SHIFT;
if (p0 >= JIT_BITMAP_PAGES)
    return;
if (p1 >= JIT_BITMAP_PAGES)
    p1 = JIT_BITMAP_PAGES - 1ULL;
jit_inval_state_range (st, p0, p1);
}

void alpha_jit_invalidate_phys (t_uint64 pa, t_uint64 len)
{
t_uint64 end, p0, p1, p;
t_bool hit = FALSE;
if (len == 0)
    return;
end = pa + len - 1ULL;
p0 = pa >> ALPHA_PAGE_SHIFT;
p1 = end >> ALPHA_PAGE_SHIFT;
if (p0 >= JIT_BITMAP_PAGES)
    return;
if (p1 >= JIT_BITMAP_PAGES)
    p1 = JIT_BITMAP_PAGES - 1ULL;
for (p = p0; p <= p1; p++) {
    if (atomic_load_explicit (&jit_code_bitmap[p >> 6], memory_order_relaxed) &
        (1ULL << (p & 63u))) {
        hit = TRUE;
        break;
        }
    }
if (!hit)
    return;
if (alpha_cur_vcpu != NULL) {
    jit_inval_state_range (jit_cur_state (), p0, p1);
    /* Broadcast to remote vCPUs BEFORE clearing jit_code_bitmap so remote
       vCPUs see the invalidation even if another thread inspects the bitmap. */
    if (alpha_ncpus > 1u)
        alpha_smp_broadcast_phys_inval (pa, len, alpha_cur_vcpu->cpu_id);
    }
else {
    /* Non-vCPU thread (async I/O worker): broadcast to ALL vCPUs incl. CPU 0. */
    alpha_smp_broadcast_phys_inval (pa, len, ALPHA_MAX_CPUS);
    }
for (p = p0; p <= p1; p++) {
    t_uint64 mask = ~(1ULL << (p & 63u));
    atomic_fetch_and_explicit (&jit_code_bitmap[p >> 6], mask, memory_order_release);
    }
}

static uint32 *jit_lookup_chain_entry (ALPHA_JIT_STATE *st, t_uint64 target_pc,
                                       t_uint64 ppage, uint16 mode_ctx)
{
uint32 set = (uint32) ((target_pc >> 2) & (ALPHA_JIT_CACHE_SETS - 1u));
for (uint32 w = 0; w < ALPHA_JIT_CACHE_WAYS; w++) {
    ALPHA_JIT_SLOT *cand = &st->cache[set][w];
    if (cand->gen == st->gen && cand->fn != NULL &&
        cand->start_pc == target_pc && cand->ppage == ppage &&
        cand->mode_ctx == mode_ctx) {
        return ((uint32 *) (void *) cand->fn) + JIT_PROLOGUE_INSNS;
        }
    }
return NULL;
}

static void jit_chain_register (ALPHA_JIT_STATE *st, uint32 *patch_addr,
                                t_uint64 target_pc, t_uint64 ppage, uint16 mode_ctx)
{
uint32 h = (uint32) ((target_pc >> 2) & (JIT_CHAIN_HASH_SIZE - 1u));
if (st->chain_count >= JIT_CHAIN_PENDING_MAX)
    return;
ALPHA_JIT_CHAIN_SITE *s = &st->chain_sites[st->chain_count];
s->patch_addr = patch_addr;
s->target_pc = target_pc;
s->ppage = ppage;
s->gen = st->gen;
s->mode_ctx = mode_ctx;
s->valid = 1u;
s->next = st->chain_head[h];
st->chain_head[h] = (int32) st->chain_count;
st->chain_count++;
}

static void jit_chain_patch_incoming (ALPHA_JIT_STATE *st, t_uint64 target_pc,
                                      t_uint64 ppage, uint16 mode_ctx,
                                      uint32 *target_chain_entry)
{
uint32 h = (uint32) ((target_pc >> 2) & (JIT_CHAIN_HASH_SIZE - 1u));
int32 idx = st->chain_head[h];
while (idx >= 0) {
    ALPHA_JIT_CHAIN_SITE *s = &st->chain_sites[idx];
    if (s->valid && s->gen == st->gen && s->target_pc == target_pc &&
        s->ppage == ppage && s->mode_ctx == mode_ctx) {
        ptrdiff_t diff = target_chain_entry - s->patch_addr;
        if (diff >= -33554432 && diff <= 33554431) {
            uint32 *rw_patch = (uint32 *) (void *) (st->arena_rw + ((uint8 *) (void *) s->patch_addr - st->arena));
            jit_write_begin (st, s->patch_addr, 4u);
            *rw_patch = 0x14000000u | ((uint32) diff & 0x3FFFFFFu);
            jit_write_end (st, s->patch_addr, 4u);
            }
        s->valid = 0u;
        }
    idx = s->next;
    }
}

void alpha_jit_stats (t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                      t_uint64 *insns_exec, t_uint64 *invals,
                      t_uint64 *arena_resets, t_uint64 *arena_used)
{
ALPHA_JIT_STATE *st = jit_cur_state ();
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
if (arena_used)      *arena_used      = (t_uint64) st->arena_used;
}

typedef struct {
    uint32 *buf;
    uint32 len;
    uint32 cap;
    int8   gpr_map[32];
    uint32 mapped_mask;
    uint32 written_mask;
    uint32 bail_patches[256];
    t_uint64 bail_pcs[256];
    uint32 bail_insns[256];
    uint32 bail_count;
    t_bool overflow;
} JIT_CTX;

static inline void emit32 (JIT_CTX *j, uint32 insn)
{
if (j->len < j->cap)
    j->buf[j->len++] = insn;
else
    j->overflow = TRUE;
}

static void emit_mov_imm64 (JIT_CTX *j, uint32 rd, t_uint64 val)
{
emit32 (j, 0xD2800000u | ((uint32) (val & 0xFFFFu) << 5) | rd);
if ((val >> 16) & 0xFFFFu)
    emit32 (j, 0xF2A00000u | ((uint32) ((val >> 16) & 0xFFFFu) << 5) | rd);
if ((val >> 32) & 0xFFFFu)
    emit32 (j, 0xF2C00000u | ((uint32) ((val >> 32) & 0xFFFFu) << 5) | rd);
if ((val >> 48) & 0xFFFFu)
    emit32 (j, 0xF2E00000u | ((uint32) ((val >> 48) & 0xFFFFu) << 5) | rd);
}

static void emit_add_imm (JIT_CTX *j, uint32 rd, uint32 rn, uint32 imm)
{
if (imm <= 0xFFFu) {
    emit32 (j, 0x91000000u | (imm << 10) | (rn << 5) | rd);
    }
else if (rd != rn) {
    emit_mov_imm64 (j, rd, (t_uint64) imm);
    emit32 (j, 0x8B000000u | (rd << 16) | (rn << 5) | rd);
    }
else {
    emit_mov_imm64 (j, A64_X14, (t_uint64) imm);
    emit32 (j, 0x8B000000u | (A64_X14 << 16) | (rn << 5) | rd);
    }
}

static void emit_ldr64_off (JIT_CTX *j, uint32 rt, uint32 rn, uint32 off)
{
if ((off & 7u) == 0u && (off >> 3) <= 0xFFFu) {
    emit32 (j, 0xF9400000u | ((off >> 3) << 10) | (rn << 5) | rt);
    }
else {
    emit_add_imm (j, A64_X14, rn, off);
    emit32 (j, 0xF9400000u | (A64_X14 << 5) | rt);
    }
}

static void emit_str64_off (JIT_CTX *j, uint32 rt, uint32 rn, uint32 off)
{
if ((off & 7u) == 0u && (off >> 3) <= 0xFFFu) {
    emit32 (j, 0xF9000000u | ((off >> 3) << 10) | (rn << 5) | rt);
    }
else {
    emit_add_imm (j, A64_X14, rn, off);
    emit32 (j, 0xF9000000u | (A64_X14 << 5) | rt);
    }
}

static void emit_ldr32_off (JIT_CTX *j, uint32 wt, uint32 rn, uint32 off)
{
if ((off & 3u) == 0u && (off >> 2) <= 0xFFFu) {
    emit32 (j, 0xB9400000u | ((off >> 2) << 10) | (rn << 5) | wt);
    }
else {
    emit_add_imm (j, A64_X14, rn, off);
    emit32 (j, 0xB9400000u | (A64_X14 << 5) | wt);
    }
}

static void emit_str32_off (JIT_CTX *j, uint32 wt, uint32 rn, uint32 off)
{
if ((off & 3u) == 0u && (off >> 2) <= 0xFFFu) {
    emit32 (j, 0xB9000000u | ((off >> 2) << 10) | (rn << 5) | wt);
    }
else {
    emit_add_imm (j, A64_X14, rn, off);
    emit32 (j, 0xB9000000u | (A64_X14 << 5) | wt);
    }
}

static uint32 guest_read (JIT_CTX *j, uint32 greg, uint32 scratch)
{
if (greg == 31u)
    return A64_XZR;
if (j->gpr_map[greg] >= 0)
    return (uint32) j->gpr_map[greg];
emit_ldr64_off (j, scratch, A64_X28, greg * 8u);
return scratch;
}

static uint32 guest_write_reg (JIT_CTX *j, uint32 greg, uint32 scratch)
{
if (greg == 31u)
    return A64_XZR;
if (j->gpr_map[greg] >= 0) {
    j->written_mask |= (1u << greg);
    return (uint32) j->gpr_map[greg];
    }
return scratch;
}

static void guest_commit (JIT_CTX *j, uint32 greg, uint32 src_reg)
{
if (greg == 31u)
    return;
if (j->gpr_map[greg] >= 0) {
    j->written_mask |= (1u << greg);
    return;
    }
emit_str64_off (j, src_reg, A64_X28, greg * 8u);
}

static void emit_bail_bcond (JIT_CTX *j, uint32 cond, t_uint64 bail_pc, uint32 executed)
{
if (j->len < j->cap && j->bail_count < 256u) {
    j->bail_patches[j->bail_count] = j->len;
    j->bail_pcs[j->bail_count] = bail_pc;
    j->bail_insns[j->bail_count] = executed;
    j->bail_count++;
    }
else {
    j->overflow = TRUE;
    }
emit32 (j, 0x54000000u | cond);
}

static void emit_epilogue_regs (JIT_CTX *j)
{
emit_str32_off (j, A64_X27, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, budget));
emit32 (j, 0xA94153F3u); /* ldp x19, x20, [sp, #16] */
emit32 (j, 0xA9425BF5u); /* ldp x21, x22, [sp, #32] */
emit32 (j, 0xA94363F7u); /* ldp x23, x24, [sp, #48] */
emit32 (j, 0xA9446BF9u); /* ldp x25, x26, [sp, #64] */
emit32 (j, 0xA94573FBu); /* ldp x27, x28, [sp, #80] */
emit32 (j, 0xA8C67BFDu); /* ldp x29, x30, [sp], #96 */
emit32 (j, 0xD65F03C0u); /* ret */
}

static void emit_flush_written (JIT_CTX *j, uint32 wmask)
{
for (uint32 r = 0u; r < 31u; r++) {
    if ((wmask & (1u << r)) && j->gpr_map[r] >= 0)
        emit_str64_off (j, (uint32) j->gpr_map[r], A64_X28, r * 8u);
    }
}

static void emit_epilogue_common (JIT_CTX *j, uint32 wmask, uint32 ret_insns)
{
emit_flush_written (j, wmask);
emit32 (j, 0x51000000u | ((ret_insns & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27); /* sub w27, w27, #ret_insns */
emit_epilogue_regs (j);
}

/* Emit a direct-chain exit edge for next_pc. Self-loops branch directly to
   loop_entry (skipping both written-GPR flushes and GPR reloads on the hot
   back-edge, flushing only when budget expires). Non-self-loop same-page edges
   flush written GPRs and record a patchable B imm26 to target_chain_entry. */
static void emit_chain_edge (ALPHA_JIT_STATE *st, JIT_CTX *j, uint32 *rx_buf,
                             uint32 loop_entry, t_uint64 start_pc,
                             t_uint64 next_pc, t_uint64 ppage, uint16 mode_ctx,
                             uint32 count, t_bool allow_chain, uint32 *pending_idx,
                             t_uint64 *pending_target)
{
if (allow_chain && next_pc == start_pc) {
    /* Self-loop fast path: keep mapped GPRs live in x20..x26 across iterations! */
    uint32 bgt_pos;
    int32 self_diff;
    emit32 (j, 0x71000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27); /* subs w27, w27, #count */
    bgt_pos = j->len;
    self_diff = (int32) loop_entry - (int32) bgt_pos;
    emit32 (j, 0x54000000u | (((uint32) self_diff & 0x7FFFFu) << 5) | A64_COND_GT); /* b.gt loop_entry */
    emit_flush_written (j, j->written_mask);
    emit_mov_imm64 (j, A64_X14, next_pc);
    emit_str64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, pc));
    emit_epilogue_regs (j);
    return;
    }
emit_flush_written (j, j->written_mask);
if (allow_chain && ((next_pc & ~ALPHA_PAGE_MASK) == (start_pc & ~ALPHA_PAGE_MASK))) {
    uint32 ble_pos;
    uint32 b_pos;
    uint32 exit_pos;
    int32 diff;
    emit32 (j, 0x71000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27); /* subs w27, w27, #count */
    ble_pos = j->len;
    emit32 (j, 0x54000000u | A64_COND_LE); /* b.le exit_pos */
    b_pos = j->len;
    emit32 (j, 0x14000001u); /* b exit_pos (patchable to target_chain_entry) */
    exit_pos = j->len;
    diff = (int32) (exit_pos - ble_pos);
    if (ble_pos < j->cap)
        j->buf[ble_pos] = (j->buf[ble_pos] & 0xFF00001Fu) | (((uint32) diff & 0x7FFFFu) << 5);
    if (b_pos < j->cap) {
        uint32 *target_entry = jit_lookup_chain_entry (st, next_pc, ppage, mode_ctx);
        if (target_entry != NULL) {
            ptrdiff_t tdiff = target_entry - (rx_buf + b_pos);
            if (tdiff >= -33554432 && tdiff <= 33554431)
                j->buf[b_pos] = 0x14000000u | ((uint32) tdiff & 0x3FFFFFFu);
            }
        else if (pending_idx != NULL && pending_target != NULL) {
            *pending_idx = b_pos;
            *pending_target = next_pc;
            }
        }
    }
else {
    emit32 (j, 0x51000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27); /* sub w27, w27, #count */
    }
emit_mov_imm64 (j, A64_X14, next_pc);
emit_str64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, pc));
emit_epilogue_regs (j);
}

static t_bool is_branch_insn (uint32 ir, t_bool fpen_on)
{
uint32 op = I_GETOP (ir);
switch (op) {
    case OP_JMP:
    case OP_BR:   case OP_BSR:
    case OP_BLBC: case OP_BEQ:  case OP_BLT: case OP_BLE:
    case OP_BLBS: case OP_BNE:  case OP_BGE: case OP_BGT:
        return TRUE;
    case OP_FBEQ: case OP_FBLT: case OP_FBLE:
    case OP_FBNE: case OP_FBGE: case OP_FBGT:
        return fpen_on;
    default:
        return FALSE;
    }
}

static t_bool is_supported_insn (uint32 ir, uint32 amask, uint32 smp_active,
                                 t_bool fpen_on, t_bool has_unique, t_bool *is_mem)
{
uint32 op = I_GETOP (ir);
uint32 fnc = I_GETIFNC (ir);
switch (op) {
    case OP_PAL:
        {
            uint32 pf = I_GETPAL (ir);
            if (pf == 0x86u)
                return TRUE; /* IMB */
            if ((pf == 0x9Eu || pf == 0x9Fu) && has_unique)
                return TRUE; /* RDUNIQUE / WRUNIQUE */
            return FALSE;
        }
    case OP_LDA:
    case OP_LDAH:
        return TRUE;
    case OP_IALU:
        switch (fnc) {
            case 0x00: case 0x02: case 0x09: case 0x0B:
            case 0x0F: /* CMPBGE */
            case 0x12: case 0x1B: case 0x1D:
            case 0x20: case 0x22: case 0x29: case 0x2B:
            case 0x2D: case 0x32: case 0x3B: case 0x3D:
            case 0x4D: case 0x6D:
                return TRUE;
            default:
                return FALSE;
            }
    case OP_ILOG:
        switch (fnc) {
            case 0x00: case 0x08: case 0x14: case 0x16:
            case 0x20: case 0x24: case 0x26: case 0x28:
            case 0x40: case 0x44: case 0x46: case 0x48:
            case 0x64: case 0x66:
                return TRUE;
            default:
                return FALSE;
            }
    case OP_ISHFT:
        switch (fnc) {
            case 0x02: case 0x06: case 0x0B:
            case 0x12: case 0x16: case 0x1B:
            case 0x22: case 0x26: case 0x2B:
            case 0x32: case 0x34: case 0x36:
            case 0x39: case 0x3C:
                return TRUE;
            case 0x30: case 0x31:
                return (ir & I_ILIT) != 0u;
            default:
                return FALSE;
            }
    case OP_IMUL:
        return (fnc == 0x00u || fnc == 0x20u || fnc == 0x30u);
    case OP_FLTI:
        if (!(amask & AMASK_BWX))
            return FALSE;
        return (fnc == 0x00u || fnc == 0x01u); /* SEXTB / SEXTW */
    case OP_FP:
        if (!fpen_on)
            return FALSE;
        {
            uint32 ff = I_GETFFNC (ir);
            if ((ir & (I_FTRP | I_FRND | I_FSRC)) != 0u)
                return FALSE;
            return (ff == 0x20u || ff == 0x21u || ff == 0x22u ||
                    (ff >= 0x2Au && ff <= 0x2Fu));
        }
    case OP_MISC:
        {
            uint32 mdsp = (uint32) I_GETMDSP (ir);
            return (mdsp == 0x4000u || mdsp == 0x4400u); /* MB / WMB */
        }
    case OP_LDBU: case OP_LDWU: case OP_STB: case OP_STW:
        if (!(amask & AMASK_BWX))
            return FALSE;
        *is_mem = TRUE;
        return TRUE;
    case OP_LDS: case OP_LDT: case OP_STS: case OP_STT:
        if (!fpen_on)
            return FALSE;
        *is_mem = TRUE;
        return TRUE;
    case OP_LDL: case OP_LDQ: case OP_LDQ_U:
    case OP_STL: case OP_STQ: case OP_STQ_U:
        *is_mem = TRUE;
        return TRUE;
    case OP_LDL_L: case OP_LDQ_L:
    case OP_STL_C: case OP_STQ_C:
        if (smp_active)
            return FALSE; /* Route SMP LL/SC through C alpha_llsc_lock helper */
        *is_mem = TRUE;
        return TRUE;
    default:
        return FALSE;
    }
}

static void emit_mem_op (JIT_CTX *j, uint32 ir, t_uint64 pc, uint32 executed,
                         uint32 kseg_spage, uint32 smp_active)
{
uint32 op = I_GETOP (ir);
uint32 ra = I_GETRA (ir);
uint32 rb = I_GETRB (ir);
t_uint64 dsp = I_GETMDSP (ir);
t_int64 simm = (t_int64) SEXT_MDSP (dsp);
t_bool is_ll = (op == OP_LDL_L || op == OP_LDQ_L);
t_bool is_sc = (op == OP_STL_C || op == OP_STQ_C);
t_bool is_fp_mem = (op == OP_LDS || op == OP_LDT || op == OP_STS || op == OP_STT);
t_bool is_store = (op == OP_STB || op == OP_STW || op == OP_STL || op == OP_STQ ||
                   op == OP_STQ_U || op == OP_STS || op == OP_STT || is_sc);
t_bool is_unaligned_q = (op == OP_LDQ_U || op == OP_STQ_U);
uint32 width = (op == OP_LDBU || op == OP_STB) ? 1u :
               (op == OP_LDWU || op == OP_STW) ? 2u :
               (op == OP_LDL  || op == OP_STL || op == OP_LDL_L || op == OP_STL_C ||
                op == OP_LDS  || op == OP_STS) ? 4u : 8u;
uint32 base_reg = guest_read (j, rb, A64_X9);
uint32 x_va = A64_X10;
uint32 x_hp = A64_X11;
uint32 x_pa = A64_X12;
uint32 sc_fail_pos = 0xFFFFFFFFu;
uint32 kseg_hit_patches[3];
uint32 kseg_hit_count = 0;

if (is_sc) {
    /* UP ST*_C: if lock_flag == 0, skip store and write 0 to Ra.
       Keep lock_flag set until after translation/SMC checks succeed so
       a bailout into the C interpreter sees the original lock_flag. */
    emit_ldr32_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, lock_flag));
    sc_fail_pos = j->len;
    emit32 (j, 0x34000000u | A64_X14); /* cbz w14, sc_fail */
    }

if (rb == 31u) {
    emit_mov_imm64 (j, x_va, (t_uint64) simm);
    }
else if (simm >= 0 && simm <= 0xFFFu) {
    emit32 (j, 0x91000000u | ((uint32) simm << 10) | (base_reg << 5) | x_va);
    }
else {
    emit_mov_imm64 (j, A64_X14, (t_uint64) simm);
    emit32 (j, 0x8B000000u | (A64_X14 << 16) | (base_reg << 5) | x_va);
    }
if (is_unaligned_q) {
    emit32 (j, 0x927DF000u | (x_va << 5) | x_va); /* AND x_va, x_va, #~7 */
    }
else if (width > 1u) {
    emit_mov_imm64 (j, A64_X14, (t_uint64) (width - 1u));
    emit32 (j, 0xEA000000u | (A64_X14 << 16) | (x_va << 5) | A64_XZR);
    emit_bail_bcond (j, A64_COND_NE, pc, executed);
    }

/* Zero-uTLB kernel KSEG fast path (SPEN_43 / SPEN_48 / SPEN_32).
   mode_ctx encodes kseg_spage = 0 whenever dtlb_cm != MODE_K. */
if (kseg_spage != 0u) {
    uint32 sp_next[3];
    uint32 sp_next_cnt = 0;
    if (kseg_spage & 2u) { /* SPEN_43 RAM half: 0xFFFFFC0000000000..0xFFFFFCFFFFFFFFFF (VA[40]==0) */
        /* On 44-bit EV6, VA[40]==1 (0xFFFFFD...) maps to PA[43] I/O space ([EV6HRM] / ev6_kseg_trans);
           require VA[40]==0 here so EV6 I/O accesses never alias low guest RAM. */
        emit32 (j, 0xD368FC00u | (x_va << 5) | A64_X13); /* lsr x13, x_va, #40 */
        emit_mov_imm64 (j, A64_X14, 0xFFFFFCULL);
        emit32 (j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        sp_next[sp_next_cnt] = j->len;
        emit32 (j, 0x54000000u | A64_COND_NE); /* b.ne next_sp */
        emit_mov_imm64 (j, A64_X14, 0x000000FFFFFFFFFFULL);
        emit32 (j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | x_pa);
        kseg_hit_patches[kseg_hit_count++] = j->len;
        emit32 (j, 0x14000000u); /* b kseg_check_ram */
        {
            uint32 dst = j->len;
            int32 d = (int32) (dst - sp_next[sp_next_cnt]);
            if (sp_next[sp_next_cnt] < j->cap)
                j->buf[sp_next[sp_next_cnt]] |= (((uint32) d & 0x7FFFFu) << 5);
        }
        sp_next_cnt++;
        }
    if (kseg_spage & 4u) { /* SPEN_48: EV6 48-bit superpage */
        emit32 (j, 0xD36EFC00u | (x_va << 5) | A64_X13); /* lsr x13, x_va, #46 */
        emit_mov_imm64 (j, A64_X14, 0x3FFFEULL);
        emit32 (j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        sp_next[sp_next_cnt] = j->len;
        emit32 (j, 0x54000000u | A64_COND_NE);
        emit_mov_imm64 (j, A64_X14, 0x00000FFFFFFFFFFFULL);
        emit32 (j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | x_pa);
        kseg_hit_patches[kseg_hit_count++] = j->len;
        emit32 (j, 0x14000000u);
        {
            uint32 dst = j->len;
            int32 d = (int32) (dst - sp_next[sp_next_cnt]);
            if (sp_next[sp_next_cnt] < j->cap)
                j->buf[sp_next[sp_next_cnt]] |= (((uint32) d & 0x7FFFFu) << 5);
        }
        sp_next_cnt++;
        }
    if (kseg_spage & 1u) { /* SPEN_32: 0xFFFFFFFF80000000..0xFFFFFFFFBFFFFFFF */
        emit32 (j, 0xD35EFC00u | (x_va << 5) | A64_X13); /* lsr x13, x_va, #30 */
        emit_mov_imm64 (j, A64_X14, 0x00000003FFFFFFFEULL);
        emit32 (j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        sp_next[sp_next_cnt] = j->len;
        emit32 (j, 0x54000000u | A64_COND_NE);
        emit_mov_imm64 (j, A64_X14, 0x000000003FFFFFFFULL);
        emit32 (j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | x_pa);
        kseg_hit_patches[kseg_hit_count++] = j->len;
        emit32 (j, 0x14000000u);
        {
            uint32 dst = j->len;
            int32 d = (int32) (dst - sp_next[sp_next_cnt]);
            if (sp_next[sp_next_cnt] < j->cap)
                j->buf[sp_next[sp_next_cnt]] |= (((uint32) d & 0x7FFFFu) << 5);
        }
        sp_next_cnt++;
        }
    /* Fallthrough: not a KSEG address -> skip to uTLB lookup */
    {
        uint32 skip_to_utlb = j->len;
        emit32 (j, 0x14000000u);
        uint32 kseg_check = j->len;
        for (uint32 ki = 0; ki < kseg_hit_count; ki++) {
            if (kseg_hit_patches[ki] < j->cap)
                j->buf[kseg_hit_patches[ki]] |= ((kseg_check - kseg_hit_patches[ki]) & 0x3FFFFFFu);
            }
        /* Verify RAM-backed PA (also guarantees EV6 KSEG VA[40]==0) */
        emit_ldr64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, ram_size_bytes));
        emit32 (j, 0xEB000000u | (A64_X14 << 16) | (x_pa << 5) | A64_XZR);
        emit_bail_bcond (j, A64_COND_CS, pc, executed); /* b.hs bail (MMIO / OOB) */
        if (is_store) {
            /* Alias-safe KSEG store SMC check against jit_code_bitmap */
            emit32 (j, 0xD34DFC00u | (x_pa << 5) | A64_X13); /* lsr x13, x_pa, #13 (page #) */
            emit_mov_imm64 (j, A64_X14, (t_uint64) JIT_BITMAP_PAGES);
            emit32 (j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
            uint32 bm_skip = j->len;
            emit32 (j, 0x54000000u | A64_COND_CS); /* b.hs bm_ok */
            emit_mov_imm64 (j, A64_X15, (t_uint64) (uintptr_t) jit_code_bitmap);
            emit32 (j, 0xD346FC00u | (A64_X13 << 5) | A64_X14); /* lsr x14, x13, #6 (word idx) */
            emit32 (j, 0xF86E79EEu); /* ldr x14, [x15, x14, lsl #3] */
            emit32 (j, 0x9AC025CEu | (A64_X13 << 16)); /* lsr x14, x14, x13 (mod 64) */
            emit32 (j, 0xF24001DFu); /* tst x14, #1 */
            emit_bail_bcond (j, A64_COND_NE, pc, executed); /* code page -> bail */
            {
                uint32 dst = j->len;
                int32 d = (int32) (dst - bm_skip);
                if (bm_skip < j->cap)
                    j->buf[bm_skip] |= (((uint32) d & 0x7FFFFu) << 5);
            }
            }
        emit_ldr64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, ram_base));
        emit32 (j, 0x8B000000u | (x_pa << 16) | (A64_X14 << 5) | x_hp);
        kseg_hit_patches[0] = j->len;
        emit32 (j, 0x14000000u); /* b do_mem_op */
        kseg_hit_count = 1;
        {
            uint32 dst = j->len;
            if (skip_to_utlb < j->cap)
                j->buf[skip_to_utlb] |= ((dst - skip_to_utlb) & 0x3FFFFFFu);
        }
        }
    }
else {
    kseg_hit_count = 0;
    }

/* uTLB lookup: idx = (va >> 13) & ALPHA_UTLB_MASK */
emit_ldr64_off (j, A64_X15, A64_X19,
                is_store ? (uint32) offsetof (ALPHA_JIT_CTX, utlb_write)
                         : (uint32) offsetof (ALPHA_JIT_CTX, utlb_read));
emit32 (j, 0xD34D0000u | (ALPHA_UTLB_IDX_IMMS << 10) | (x_va << 5) | A64_X14); /* UBFM x14, x_va, #13, #imms */
emit32 (j, 0xD37BE800u | (A64_X14 << 5) | A64_X14); /* LSL x14, x14, #5 (* 32) */
emit32 (j, 0x8B000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_X15);
emit_ldr32_off (j, A64_X13, A64_X15, (uint32) offsetof (ALPHA_UTLB_ENTRY, gen));
emit_ldr32_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, utlb_gen));
emit32 (j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
emit_bail_bcond (j, A64_COND_NE, pc, executed);

/* Verify (cm, asn) or global (ASM/KSEG) tag in ALPHA_UTLB_ENTRY.pad */
emit_ldr32_off (j, A64_X13, A64_X15, (uint32) offsetof (ALPHA_UTLB_ENTRY, pad));
emit_ldr32_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, utlb_tag));
emit32 (j, 0x4A000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_X14); /* eor w14, w13, w14 */
emit32 (j, 0x721805DFu); /* tst w14, #0x300 (cm bits 9:8 must match) */
emit_bail_bcond (j, A64_COND_NE, pc, executed);
emit32 (j, 0x721605BFu); /* tst w13, #0xC00 (ASM | KSEG?) */
{
    uint32 global_ok = j->len;
    emit32 (j, 0x54000000u | A64_COND_NE); /* b.ne tag_ok */
    emit32 (j, 0x72001DDFu); /* tst w14, #0xFF (asn bits 7:0 must match) */
    emit_bail_bcond (j, A64_COND_NE, pc, executed);
    {
        uint32 dst = j->len;
        int32 d = (int32) (dst - global_ok);
        if (global_ok < j->cap)
            j->buf[global_ok] |= (((uint32) d & 0x7FFFFu) << 5);
    }
}

emit_mov_imm64 (j, A64_X14, ~ALPHA_PAGE_MASK);
emit32 (j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
emit_ldr64_off (j, A64_X14, A64_X15, (uint32) offsetof (ALPHA_UTLB_ENTRY, vpn_tag));
emit32 (j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
emit_bail_bcond (j, A64_COND_NE, pc, executed);

emit_ldr64_off (j, A64_X13, A64_X15, (uint32) offsetof (ALPHA_UTLB_ENTRY, host_page));
emit32 (j, 0xF100001Fu | (A64_X13 << 5));
emit_bail_bcond (j, A64_COND_EQ, pc, executed);

emit32 (j, 0x92403000u | (x_va << 5) | A64_X14); /* AND x14, x_va, #0x1FFF */
emit32 (j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_hp);

if (kseg_hit_count > 0u) {
    uint32 dst = j->len;
    if (kseg_hit_patches[0] < j->cap)
        j->buf[kseg_hit_patches[0]] |= ((dst - kseg_hit_patches[0]) & 0x3FFFFFFu);
    }

if (is_store) {
    /* Alias-safe SMC exclusion: pages in jit_code_bitmap (including the
       current ifetch page once compiled) have host_page == NULL in
       alpha_utlb_write (and are checked above on KSEG stores), so stores
       to code pages already bailed out into Write* -> alpha_ifetch_check_store_pa(). */
    uint32 src;
    if (is_fp_mem) {
        if (ra == 31u) {
            src = A64_XZR;
            }
        else {
            emit_ldr64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, fr));
            emit_ldr64_off (j, A64_X9, A64_X14, ra * 8u);
            if (op == OP_STS) {
                /* Inline op_sts(FR[ra]) -> 32-bit IEEE S in w9 */
                emit32 (j, 0xD37FFD2Cu); /* lsr x12, x9, #63 */
                emit32 (j, 0xD361818Cu); /* lsl x12, x12, #31 */
                emit32 (j, 0xD374F92Eu); /* ubfx x14, x9, #52, #11 */
                emit32 (j, 0xB40000EEu); /* cbz x14, +7 (done_exp) */
                emit32 (j, 0xF11FFDDFu); /* cmp x14, #0x7FF */
                emit32 (j, 0x54000061u); /* b.ne +3 (normal) */
                emit32 (j, 0xD2801FEEu); /* mov x14, #0xFF */
                emit32 (j, 0x14000003u); /* b +3 (done_exp) */
                emit32 (j, 0xD10E01CEu); /* sub x14, x14, #0x380 */
                emit32 (j, 0x92401DCEu); /* and x14, x14, #0xFF */
                /* done_exp: */
                emit32 (j, 0xD369A1CEu); /* lsl x14, x14, #23 */
                emit32 (j, 0xD35DCD2Du); /* ubfx x13, x9, #29, #23 */
                emit32 (j, 0xAA0E01ADu); /* orr x13, x13, x14 */
                emit32 (j, 0xAA0C01A9u); /* orr x9, x13, x12 */
                }
            src = A64_X9;
            }
        }
    else {
        src = guest_read (j, ra, A64_X9);
        }
    if (width == 1u)      emit32 (j, 0x39000000u | (x_hp << 5) | src);
    else if (width == 2u) emit32 (j, 0x79000000u | (x_hp << 5) | src);
    else if (width == 4u) emit32 (j, 0xB9000000u | (x_hp << 5) | src);
    else                  emit32 (j, 0xF9000000u | (x_hp << 5) | src);
    if (smp_active) {
        /* SMP LL/SC coherency: pair with seq_cst valid=1 in alpha_smp_ld*_l.
           Fast path checks atomic valid == 0 without acquiring alpha_llsc_lock. */
        emit32 (j, 0xD5033BBFu); /* dmb ish */
        emit_mov_imm64 (j, A64_X14, (t_uint64) (uintptr_t) &alpha_llsc_lock.valid);
        emit32 (j, 0xB9400000u | (A64_X14 << 5) | A64_X13); /* ldr w13, [x14] */
        emit32 (j, 0x34000040u | A64_X13);                  /* cbz w13, +2 */
        emit32 (j, 0x889FFC00u | (A64_X14 << 5) | A64_XZR); /* stlr wzr, [x14] */
        }
    if (is_sc) {
        emit_str32_off (j, A64_XZR, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, lock_flag));
        if (ra != 31u) {
            uint32 dst = guest_write_reg (j, ra, A64_X9);
            emit32 (j, 0xD2800020u | dst); /* mov xd, #1 */
            guest_commit (j, ra, dst);
            }
        uint32 sc_done_pos = j->len;
        emit32 (j, 0x14000000u); /* b sc_done */
        {
            uint32 fail_dst = j->len;
            int32 d = (int32) (fail_dst - sc_fail_pos);
            if (sc_fail_pos < j->cap)
                j->buf[sc_fail_pos] |= (((uint32) d & 0x7FFFFu) << 5);
        }
        emit_str32_off (j, A64_XZR, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, lock_flag));
        if (ra != 31u) {
            uint32 dst = guest_write_reg (j, ra, A64_X9);
            emit32 (j, 0xD2800000u | dst); /* mov xd, #0 */
            guest_commit (j, ra, dst);
            }
        {
            uint32 done_dst = j->len;
            if (sc_done_pos < j->cap)
                j->buf[sc_done_pos] |= ((done_dst - sc_done_pos) & 0x3FFFFFFu);
        }
        }
    }
else if (ra != 31u) {
    if (is_fp_mem) {
        if (op == OP_LDS) {
            emit32 (j, 0xB9400000u | (x_hp << 5) | A64_X9); /* ldr w9, [x_hp] */
            /* Inline op_lds(w9) -> 64-bit Alpha reg format in x9 */
            emit32 (j, 0xD35FFD2Cu); /* lsr x12, x9, #31 */
            emit32 (j, 0xD341018Cu); /* lsl x12, x12, #63 */
            emit32 (j, 0xD357792Eu); /* ubfx x14, x9, #23, #8 */
            emit32 (j, 0xB40000CEu); /* cbz x14, +6 (done_exp) */
            emit32 (j, 0xF103FDDFu); /* cmp x14, #0xFF */
            emit32 (j, 0x54000061u); /* b.ne +3 (normal) */
            emit32 (j, 0xD280FFEEu); /* mov x14, #0x7FF */
            emit32 (j, 0x14000002u); /* b +2 (done_exp) */
            emit32 (j, 0x910E01CEu); /* add x14, x14, #0x380 */
            /* done_exp: */
            emit32 (j, 0xD34C2DCEu); /* lsl x14, x14, #52 */
            emit32 (j, 0xD340592Du); /* ubfx x13, x9, #0, #23 */
            emit32 (j, 0xD36389ADu); /* lsl x13, x13, #29 */
            emit32 (j, 0xAA0E01ADu); /* orr x13, x13, x14 */
            emit32 (j, 0xAA0C01A9u); /* orr x9, x13, x12 */
            }
        else {
            emit32 (j, 0xF9400000u | (x_hp << 5) | A64_X9); /* ldr x9, [x_hp] */
            }
        emit_ldr64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, fr));
        emit_str64_off (j, A64_X9, A64_X14, ra * 8u);
        }
    else {
        uint32 dst = guest_write_reg (j, ra, A64_X9);
        if (width == 1u)      emit32 (j, 0x39400000u | (x_hp << 5) | dst);
        else if (width == 2u) emit32 (j, 0x79400000u | (x_hp << 5) | dst);
        else if (width == 4u) {
            emit32 (j, 0xB9400000u | (x_hp << 5) | dst);
            emit32 (j, 0x93407C00u | (dst << 5) | dst); /* SXTW Xd, Wn */
            }
        else {
            emit32 (j, 0xF9400000u | (x_hp << 5) | dst);
            }
        guest_commit (j, ra, dst);
        if (is_ll) {
            emit32 (j, 0x5280002Eu); /* mov w14, #1 */
            emit_str32_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, lock_flag));
            }
        }
    }
}

static void emit_alu_op (JIT_CTX *j, uint32 ir, uint32 smp_active)
{
uint32 op = I_GETOP (ir);
uint32 ra = I_GETRA (ir);
uint32 rb = I_GETRB (ir);
uint32 rc = I_GETRC (ir);
uint32 fnc = I_GETIFNC (ir);

if (op == OP_LDA || op == OP_LDAH) {
    if (ra == 31u) return;
    t_uint64 dsp = (op == OP_LDAH) ? SEXT_L_Q (I_GETMDSP (ir) << 16) : SEXT_MDSP (I_GETMDSP (ir));
    uint32 s1 = guest_read (j, rb, A64_X9);
    uint32 d = guest_write_reg (j, ra, A64_X9);
    emit_mov_imm64 (j, A64_X10, dsp);
    emit32 (j, 0x8B000000u | (A64_X10 << 16) | (s1 << 5) | d);
    guest_commit (j, ra, d);
    return;
    }

if (op == OP_PAL) {
    uint32 pf = I_GETPAL (ir);
    if (pf == 0x86u) {
        if (smp_active)
            emit32 (j, 0xD5033BBFu); /* DMB ISH */
        return;
        }
    if (pf == 0x9Eu) { /* RDUNIQUE -> R[0] */
        uint32 d = guest_write_reg (j, 0u, A64_X9);
        emit_ldr64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, unique_ptr));
        emit32 (j, 0xF9400000u | (A64_X14 << 5) | d); /* ldr xd, [x14] */
        guest_commit (j, 0u, d);
        return;
        }
    if (pf == 0x9Fu) { /* WRUNIQUE <- R[16] */
        uint32 s = guest_read (j, 16u, A64_X9);
        emit_ldr64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, unique_ptr));
        emit32 (j, 0xF9000000u | (A64_X14 << 5) | s); /* str xs, [x14] */
        emit_ldr64_off (j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, unique_aux_ptr));
        emit32 (j, 0xB400004Eu); /* cbz x14, +2 (skip aux store) */
        emit32 (j, 0xF9000000u | (A64_X14 << 5) | s); /* str xs, [x14] */
        return;
        }
    return;
    }

if (op == OP_FP) {
    uint32 ff = I_GETFFNC (ir);
    if (rc == 31u)
        return;
    emit_ldr64_off (j, A64_X15, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, fr));
    if (ra == 31u) emit32 (j, 0xD2800009u); /* mov x9, #0 */
    else           emit_ldr64_off (j, A64_X9, A64_X15, ra * 8u);
    if (rb == 31u) emit32 (j, 0xD280000Au); /* mov x10, #0 */
    else           emit_ldr64_off (j, A64_X10, A64_X15, rb * 8u);
    if (ff == 0x20u || ff == 0x21u || ff == 0x22u) {
        t_uint64 smask = (ff == 0x22u) ? (FPR_SIGN | FPR_EXP) : FPR_SIGN;
        if (ff == 0x21u) { /* CPYSN: flip sign of x9 */
            emit_mov_imm64 (j, A64_X14, FPR_SIGN);
            emit32 (j, 0xCA000000u | (A64_X14 << 16) | (A64_X9 << 5) | A64_X9);
            }
        emit_mov_imm64 (j, A64_X14, smask);
        emit32 (j, 0x8A000000u | (A64_X14 << 16) | (A64_X9 << 5) | A64_X11);  /* and x11, x9, smask */
        emit32 (j, 0x8A200000u | (A64_X14 << 16) | (A64_X10 << 5) | A64_X12); /* bic x12, x10, smask */
        emit32 (j, 0xAA000000u | (A64_X12 << 16) | (A64_X11 << 5) | A64_X11); /* orr x11, x11, x12 */
        emit_str64_off (j, A64_X11, A64_X15, rc * 8u);
        return;
        }
    /* FCMOVEQ..FCMOVGT (0x2A..0x2F) */
    {
        uint32 cond = A64_COND_EQ;
        emit_ldr64_off (j, A64_X12, A64_X15, rc * 8u);
        if (ff == 0x2Au || ff == 0x2Bu) {
            emit32 (j, 0xD37FF92Eu); /* lsl x14, x9, #1 */
            emit32 (j, 0xEB1F01DFu); /* subs xzr, x14, xzr */
            cond = (ff == 0x2Au) ? A64_COND_EQ : A64_COND_NE;
            }
        else if (ff == 0x2Cu || ff == 0x2Du) {
            emit_mov_imm64 (j, A64_X14, FPR_SIGN);
            emit32 (j, 0xEB0E013Fu); /* subs xzr, x9, x14 */
            cond = (ff == 0x2Cu) ? A64_COND_HI : 9u /* LS */;
            }
        else {
            emit32 (j, 0xEB1F013Fu); /* subs xzr, x9, xzr */
            cond = (ff == 0x2Eu) ? A64_COND_LE : A64_COND_GT;
            }
        emit32 (j, 0x9A800000u | (A64_X12 << 16) | (cond << 12) | (A64_X10 << 5) | A64_X11); /* csel x11, x10, x12, cond */
        emit_str64_off (j, A64_X11, A64_X15, rc * 8u);
        return;
    }
    }

if (op == OP_MISC) {
    if (smp_active) {
        uint32 mdsp = (uint32) I_GETMDSP (ir);
        if (mdsp == 0x4000u)
            emit32 (j, 0xD5033BBFu); /* DMB ISH for Alpha MB */
        else if (mdsp == 0x4400u)
            emit32 (j, 0xD5033ABFu); /* DMB ISHST for Alpha WMB */
        }
    return;
    }

if (rc == 31u) return;

{
    uint32 s1 = guest_read (j, ra, A64_X9);
    uint32 s2;
    uint32 d = guest_write_reg (j, rc, A64_X11);
    if (ir & I_ILIT) {
        emit_mov_imm64 (j, A64_X10, I_GETLIT8 (ir));
        s2 = A64_X10;
        }
    else {
        s2 = guest_read (j, rb, A64_X10);
        }

    if (op == OP_IALU) {
        switch (fnc) {
            case 0x00: emit32 (j, 0x0B000000u | (s2 << 16) | (s1 << 5) | d); emit32 (j, 0x93407C00u | (d << 5) | d); break;
            case 0x02: emit32 (j, 0x0B000800u | (s1 << 16) | (s2 << 5) | d); emit32 (j, 0x93407C00u | (d << 5) | d); break;
            case 0x09: emit32 (j, 0x4B000000u | (s2 << 16) | (s1 << 5) | d); emit32 (j, 0x93407C00u | (d << 5) | d); break;
            case 0x0B:
                emit32 (j, 0xD37EF400u | (s1 << 5) | A64_X14);
                emit32 (j, 0x4B000000u | (s2 << 16) | (A64_X14 << 5) | d);
                emit32 (j, 0x93407C00u | (d << 5) | d);
                break;
            case 0x0F: /* CMPBGE (vectorized 6-insn ARM64 NEON) */
                emit32 (j, 0x9E670000u | (s1 << 5) | 0u);  /* fmov d0, s1 */
                emit32 (j, 0x9E670000u | (s2 << 5) | 1u);  /* fmov d1, s2 */
                emit32 (j, 0x2E213C00u);                    /* cmhs v0.8b, v0.8b, v1.8b */
                emit_mov_imm64 (j, A64_X14, 0x8040201008040201ULL);
                emit32 (j, 0x9E6701C2u);                    /* fmov d2, x14 */
                emit32 (j, 0x0E221C00u);                    /* and v0.8b, v0.8b, v2.8b */
                emit32 (j, 0x0E31B800u);                    /* addv b0, v0.8b */
                emit32 (j, 0x0E013C00u | d);                /* umov wd, v0.b[0] */
                break;
            case 0x12: emit32 (j, 0x0B000C00u | (s1 << 16) | (s2 << 5) | d); emit32 (j, 0x93407C00u | (d << 5) | d); break;
            case 0x1B:
                emit32 (j, 0xD37DF000u | (s1 << 5) | A64_X14);
                emit32 (j, 0x4B000000u | (s2 << 16) | (A64_X14 << 5) | d);
                emit32 (j, 0x93407C00u | (d << 5) | d);
                break;
            case 0x1D: emit32 (j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR); emit32 (j, 0x9A9F07E0u | ((A64_COND_CC ^ 1u) << 12) | d); break;
            case 0x20: emit32 (j, 0x8B000000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x22: emit32 (j, 0x8B000800u | (s1 << 16) | (s2 << 5) | d); break;
            case 0x29: emit32 (j, 0xCB000000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x2B:
                emit32 (j, 0xD37EF400u | (s1 << 5) | A64_X14);
                emit32 (j, 0xCB000000u | (s2 << 16) | (A64_X14 << 5) | d);
                break;
            case 0x2D: emit32 (j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR); emit32 (j, 0x9A9F07E0u | ((A64_COND_EQ ^ 1u) << 12) | d); break;
            case 0x32: emit32 (j, 0x8B000C00u | (s1 << 16) | (s2 << 5) | d); break;
            case 0x3B:
                emit32 (j, 0xD37DF000u | (s1 << 5) | A64_X14);
                emit32 (j, 0xCB000000u | (s2 << 16) | (A64_X14 << 5) | d);
                break;
            case 0x3D: emit32 (j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR); emit32 (j, 0x9A9F07E0u | ((9u ^ 1u) << 12) | d); break;
            case 0x4D: emit32 (j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR); emit32 (j, 0x9A9F07E0u | ((A64_COND_LT ^ 1u) << 12) | d); break;
            case 0x6D: emit32 (j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR); emit32 (j, 0x9A9F07E0u | ((A64_COND_LE ^ 1u) << 12) | d); break;
            default: break;
            }
        }
    else if (op == OP_ILOG) {
        switch (fnc) {
            case 0x00: emit32 (j, 0x8A000000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x08: emit32 (j, 0x8A200000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x20: emit32 (j, 0xAA000000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x28: emit32 (j, 0xAA200000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x40: emit32 (j, 0xCA000000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x48: emit32 (j, 0xCA200000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x14: case 0x16: {
                uint32 cond = (fnc == 0x14) ? A64_COND_NE : A64_COND_EQ;
                uint32 cur = guest_read (j, rc, A64_X12);
                emit32 (j, 0xF240001Fu | (s1 << 5));
                emit32 (j, 0x9A800000u | (cur << 16) | (cond << 12) | (s2 << 5) | d);
                break;
                }
            case 0x24: case 0x26: case 0x44: case 0x46: case 0x64: case 0x66: {
                uint32 cond = (fnc == 0x24) ? A64_COND_EQ :
                              (fnc == 0x26) ? A64_COND_NE :
                              (fnc == 0x44) ? A64_COND_LT :
                              (fnc == 0x46) ? A64_COND_GE :
                              (fnc == 0x64) ? A64_COND_LE : A64_COND_GT;
                uint32 cur = guest_read (j, rc, A64_X12);
                /* ARM64 invariant: use SUBS (shifted register) XZR, Xn, XZR rather than
                 * SUBS (immediate) XZR, Xn, #0, because Rn=31 encodes SP in immediate form.
                 * OpenBSD/alpha memcpy/memmove uses `cmoveq zero, ...` (s1=XZR=31), which
                 * otherwise compared SP against 0 and skipped swapping src/dst. */
                emit32 (j, 0xEB1F001Fu | (s1 << 5));
                emit32 (j, 0x9A800000u | (cur << 16) | (cond << 12) | (s2 << 5) | d);
                break;
                }
            default: break;
            }
        }
    else if (op == OP_ISHFT) {
        switch (fnc) {
            case 0x02:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit_mov_imm64 (j, A64_X13, 0xFFULL);
                emit32 (j, 0x9AC02000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_X13);
                emit32 (j, 0x8A200000u | (A64_X13 << 16) | (s1 << 5) | d);
                break;
            case 0x06:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit32 (j, 0x9AC02400u | (A64_X14 << 16) | (s1 << 5) | d);
                emit32 (j, 0x92401C00u | (d << 5) | d);
                break;
            case 0x0B:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit32 (j, 0x92401C00u | (s1 << 5) | A64_X13);
                emit32 (j, 0x9AC02000u | (A64_X14 << 16) | (A64_X13 << 5) | d);
                break;
            case 0x12:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit_mov_imm64 (j, A64_X13, 0xFFFFULL);
                emit32 (j, 0x9AC02000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_X13);
                emit32 (j, 0x8A200000u | (A64_X13 << 16) | (s1 << 5) | d);
                break;
            case 0x16:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit32 (j, 0x9AC02400u | (A64_X14 << 16) | (s1 << 5) | d);
                emit32 (j, 0x92403C00u | (d << 5) | d);
                break;
            case 0x1B:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit32 (j, 0x92403C00u | (s1 << 5) | A64_X13);
                emit32 (j, 0x9AC02000u | (A64_X14 << 16) | (A64_X13 << 5) | d);
                break;
            case 0x22:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit_mov_imm64 (j, A64_X13, 0xFFFFFFFFULL);
                emit32 (j, 0x9AC02000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_X13);
                emit32 (j, 0x8A200000u | (A64_X13 << 16) | (s1 << 5) | d);
                break;
            case 0x26:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit32 (j, 0x9AC02400u | (A64_X14 << 16) | (s1 << 5) | d);
                emit32 (j, 0x92407C00u | (d << 5) | d);
                break;
            case 0x2B:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit32 (j, 0x92407C00u | (s1 << 5) | A64_X13);
                emit32 (j, 0x9AC02000u | (A64_X14 << 16) | (A64_X13 << 5) | d);
                break;
            case 0x30: case 0x31: {
                t_uint64 mask = 0;
                uint32 lit = (uint32) I_GETLIT8 (ir);
                uint32 keep = (fnc == 0x30u) ? (~lit & 0xFFu) : (lit & 0xFFu);
                for (uint32 b = 0u; b < 8u; b++) {
                    if (keep & (1u << b))
                        mask |= 0xFFULL << (b * 8u);
                    }
                emit_mov_imm64 (j, A64_X14, mask);
                emit32 (j, 0x8A000000u | (A64_X14 << 16) | (s1 << 5) | d);
                break;
                }
            case 0x32:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit_mov_imm64 (j, A64_X13, 0xFFFFFFFFFFFFFFFFULL);
                emit32 (j, 0x9AC02000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_X13);
                emit32 (j, 0x8A200000u | (A64_X13 << 16) | (s1 << 5) | d);
                break;
            case 0x34: emit32 (j, 0x9AC02400u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x36:
                emit32 (j, 0xD37DF000u | (s2 << 5) | A64_X14);
                emit32 (j, 0x9AC02400u | (A64_X14 << 16) | (s1 << 5) | d);
                break;
            case 0x39: emit32 (j, 0x9AC02000u | (s2 << 16) | (s1 << 5) | d); break;
            case 0x3C: emit32 (j, 0x9AC02800u | (s2 << 16) | (s1 << 5) | d); break;
            default: break;
            }
        }
    else if (op == OP_IMUL) {
        switch (fnc) {
            case 0x00: /* MULL */
                emit32 (j, 0x1B007C00u | (s2 << 16) | (s1 << 5) | d);
                emit32 (j, 0x93407C00u | (d << 5) | d); /* SXTW Xd, Wd */
                break;
            case 0x20: /* MULQ */
                emit32 (j, 0x9B007C00u | (s2 << 16) | (s1 << 5) | d);
                break;
            case 0x30: /* UMULH */
                emit32 (j, 0x9BC07C00u | (s2 << 16) | (s1 << 5) | d);
                break;
            default: break;
            }
        }
    else if (op == OP_FLTI) {
        if (fnc == 0x00u)
            emit32 (j, 0x93401C00u | (s2 << 5) | d); /* SXTB Xd, Ws2 */
        else if (fnc == 0x01u)
            emit32 (j, 0x93403C00u | (s2 << 5) | d); /* SXTH Xd, Ws2 */
        }
    guest_commit (j, rc, d);
}
}

static alpha_jit_fn compile_block (ALPHA_JIT_STATE *st, const ALPHA_JIT_CTX *ctx,
                                   t_uint64 start_pc, uint16 mode_ctx,
                                   const uint8 *hpage, t_uint64 ppage,
                                   uint32 *out_flags)
{
uint32 insns[ALPHA_JIT_MAX_INSNS];
uint32 count = 0;
uint32 bflags = 0u;
t_bool has_branch = FALSE;
uint32 branch_ir = 0;
t_bool has_mem = FALSE;
uint32 off = (uint32) (start_pc & ALPHA_PAGE_MASK);
uint32 gpr_uses[32];
uint32 pend_idx[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
t_uint64 pend_tgt[2] = { 0ULL, 0ULL };
t_bool fpen_on = ((mode_ctx & (1u << 7)) != 0u);
t_bool has_unique = ((mode_ctx & (1u << 8)) != 0u);
uint32 *rx_buf;
uint32 loop_entry;
JIT_CTX j;

if (out_flags)
    *out_flags = 0u;
if (st == NULL || st->arena == NULL || st->arena_rw == NULL)
    return NULL;
if (st->arena_used + 8192u > ALPHA_JIT_CODE_SIZE) {
    st->stat_arena_resets++;
    alpha_jit_invalidate_all ();
    if (st->arena_used + 8192u > ALPHA_JIT_CODE_SIZE)
        return NULL;
    }

memset (gpr_uses, 0, sizeof (gpr_uses));
while (count < ALPHA_JIT_MAX_INSNS && off <= (ALPHA_PAGE_SIZE - 4u)) {
    uint32 ir;
    uint32 iop;
    memcpy (&ir, hpage + off, 4u);
    if (is_branch_insn (ir, fpen_on)) {
        has_branch = TRUE;
        branch_ir = ir;
        insns[count++] = ir;
        iop = I_GETOP (ir);
        if (iop != OP_FBEQ && iop != OP_FBLT && iop != OP_FBLE &&
            iop != OP_FBNE && iop != OP_FBGE && iop != OP_FBGT) {
            gpr_uses[I_GETRA (ir)]++;
            if (iop == OP_JMP) gpr_uses[I_GETRB (ir)]++;
            }
        break;
        }
    if (!is_supported_insn (ir, ctx->arch_mask, ctx->smp_active, fpen_on, has_unique, &has_mem))
        break;
    iop = I_GETOP (ir);
    if (iop == OP_STB || iop == OP_STW || iop == OP_STL || iop == OP_STQ ||
        iop == OP_STQ_U || iop == OP_STL_C || iop == OP_STQ_C ||
        iop == OP_STS || iop == OP_STT)
        bflags |= ALPHA_JIT_FLG_HAS_STORE;
    insns[count++] = ir;
    if (iop == OP_PAL) {
        uint32 pf = I_GETPAL (ir);
        if (pf == 0x9Eu) gpr_uses[0]++;
        else if (pf == 0x9Fu) gpr_uses[16]++;
        }
    else if (iop == OP_FP) {
        /* FP register operands only */
        }
    else if (iop == OP_LDS || iop == OP_LDT || iop == OP_STS || iop == OP_STT) {
        gpr_uses[I_GETRB (ir)]++;
        }
    else if (iop == OP_FLTI) {
        if ((ir & I_ILIT) == 0u)
            gpr_uses[I_GETRB (ir)]++;
        gpr_uses[I_GETRC (ir)]++;
        }
    else {
        if (iop != OP_MISC)
            gpr_uses[I_GETRA (ir)]++;
        if (iop == OP_IALU || iop == OP_ILOG || iop == OP_ISHFT || iop == OP_IMUL) {
            if ((ir & I_ILIT) == 0u)
                gpr_uses[I_GETRB (ir)]++;
            gpr_uses[I_GETRC (ir)]++;
            }
        else if (iop != OP_MISC) {
            gpr_uses[I_GETRB (ir)]++;
            }
        }
    off += 4u;
    }
(void) has_mem;

if (count < 2u)
    return NULL;
if (count > 16u)
    bflags |= ALPHA_JIT_FLG_WIDE_SPAN;

memset (&j, 0, sizeof (j));
j.buf = (uint32 *) (void *) (st->arena_rw + st->arena_used);
rx_buf = (uint32 *) (void *) (st->arena + st->arena_used);
j.cap = 2048u;
for (uint32 r = 0; r < 32u; r++)
    j.gpr_map[r] = -1;

for (uint32 slot = 0; slot < 7u; slot++) {
    uint32 best_r = 31u;
    uint32 best_cnt = 0;
    for (uint32 r = 0u; r < 31u; r++) {
        if (j.gpr_map[r] < 0 && gpr_uses[r] > best_cnt) {
            best_cnt = gpr_uses[r];
            best_r = r;
            }
        }
    if (best_r == 31u)
        break;
    j.gpr_map[best_r] = (int8) (20u + slot);
    j.mapped_mask |= (1u << best_r);
    }

jit_write_begin (st, rx_buf, 8192u);
/* Full C-ABI prologue (JIT_PROLOGUE_INSNS = 9 instructions).
   Chain edges jump directly to rx_buf + JIT_PROLOGUE_INSNS with
   x19=ctx, x28=ctx->r, w27=remaining budget already live. */
emit32 (&j, 0xA9BA7BFDu); /* [0] stp x29, x30, [sp, #-96]! */
emit32 (&j, 0xA90153F3u); /* [1] stp x19, x20, [sp, #16] */
emit32 (&j, 0xA9025BF5u); /* [2] stp x21, x22, [sp, #32] */
emit32 (&j, 0xA90363F7u); /* [3] stp x23, x24, [sp, #48] */
emit32 (&j, 0xA9046BF9u); /* [4] stp x25, x26, [sp, #64] */
emit32 (&j, 0xA90573FBu); /* [5] stp x27, x28, [sp, #80] */
emit32 (&j, 0xAA0003F3u); /* [6] mov x19, x0 */
emit_ldr64_off (&j, A64_X28, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, r));        /* [7] */
emit_ldr32_off (&j, A64_X27, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, budget));   /* [8] */

for (uint32 r = 0u; r < 31u; r++) {
    if (j.gpr_map[r] >= 0)
        emit_ldr64_off (&j, (uint32) j.gpr_map[r], A64_X28, r * 8u);
    }
loop_entry = j.len;

uint32 body = has_branch ? (count - 1u) : count;
for (uint32 i = 0; i < body; i++) {
    uint32 ir = insns[i];
    t_bool mem = FALSE;
    is_supported_insn (ir, ctx->arch_mask, ctx->smp_active, fpen_on, has_unique, &mem);
    if (mem) emit_mem_op (&j, ir, start_pc + (t_uint64) i * 4ULL, i, ctx->kseg_spage, ctx->smp_active);
    else     emit_alu_op (&j, ir, ctx->smp_active);
    }

if (!has_branch) {
    emit_chain_edge (st, &j, rx_buf, loop_entry, start_pc,
                     start_pc + (t_uint64) count * 4ULL,
                     ppage, mode_ctx, count, FALSE, NULL, NULL);
    }
else {
    t_uint64 bpc = start_pc + (t_uint64) body * 4ULL;
    t_uint64 fall_pc = bpc + 4ULL;
    uint32 op = I_GETOP (branch_ir);
    uint32 ra = I_GETRA (branch_ir);
    uint32 rb = I_GETRB (branch_ir);
    t_uint64 bdsp = SEXT_BDSP (I_GETBDSP (branch_ir));
    t_uint64 target_pc = (fall_pc + (bdsp << 2)) & M64;

    if (op == OP_JMP) {
        uint32 s1 = guest_read (&j, rb, A64_X15);
        if (s1 != A64_X15)
            emit32 (&j, 0xAA0003E0u | (s1 << 16) | A64_X15);
        emit32 (&j, 0xD342FDEFu); /* lsr x15, x15, #2 */
        emit32 (&j, 0xD37EF5EFu); /* lsl x15, x15, #2 */
        if (ra != 31u) {
            uint32 d = guest_write_reg (&j, ra, A64_X9);
            emit_mov_imm64 (&j, d, fall_pc);
            guest_commit (&j, ra, d);
            }
        emit_str64_off (&j, A64_X15, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, pc));
        emit_epilogue_common (&j, j.written_mask, count);
        }
    else if (op == OP_BR || op == OP_BSR) {
        if (ra != 31u) {
            uint32 d = guest_write_reg (&j, ra, A64_X9);
            emit_mov_imm64 (&j, d, fall_pc);
            guest_commit (&j, ra, d);
            }
        emit_chain_edge (st, &j, rx_buf, loop_entry, start_pc, target_pc,
                         ppage, mode_ctx, count, TRUE, &pend_idx[0], &pend_tgt[0]);
        }
    else if (op == OP_FBEQ || op == OP_FBLT || op == OP_FBLE ||
             op == OP_FBNE || op == OP_FBGE || op == OP_FBGT) {
        uint32 cond = A64_COND_EQ;
        uint32 bcond_pos, taken_pos;
        int32 bdiff;
        emit_ldr64_off (&j, A64_X15, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, fr));
        if (ra == 31u) emit32 (&j, 0xD2800009u); /* mov x9, #0 */
        else           emit_ldr64_off (&j, A64_X9, A64_X15, ra * 8u);
        if (op == OP_FBEQ || op == OP_FBNE) {
            emit32 (&j, 0xD37FF92Eu); /* lsl x14, x9, #1 */
            emit32 (&j, 0xEB1F01DFu); /* subs xzr, x14, xzr */
            cond = (op == OP_FBEQ) ? A64_COND_EQ : A64_COND_NE;
            }
        else if (op == OP_FBLT || op == OP_FBGE) {
            emit_mov_imm64 (&j, A64_X14, FPR_SIGN);
            emit32 (&j, 0xEB0E013Fu); /* subs xzr, x9, x14 */
            cond = (op == OP_FBLT) ? A64_COND_HI : 9u /* LS */;
            }
        else {
            emit32 (&j, 0xEB1F013Fu); /* subs xzr, x9, xzr */
            cond = (op == OP_FBLE) ? A64_COND_LE : A64_COND_GT;
            }
        bcond_pos = j.len;
        emit32 (&j, 0x54000000u | cond);
        emit_chain_edge (st, &j, rx_buf, loop_entry, start_pc, fall_pc,
                         ppage, mode_ctx, count, TRUE, &pend_idx[0], &pend_tgt[0]);
        taken_pos = j.len;
        bdiff = (int32) (taken_pos - bcond_pos);
        if (bcond_pos < j.cap)
            j.buf[bcond_pos] = (j.buf[bcond_pos] & 0xFF00001Fu) | (((uint32) bdiff & 0x7FFFFu) << 5);
        emit_chain_edge (st, &j, rx_buf, loop_entry, start_pc, target_pc,
                         ppage, mode_ctx, count, TRUE, &pend_idx[1], &pend_tgt[1]);
        }
    else {
        uint32 s1 = guest_read (&j, ra, A64_X9);
        uint32 cond = A64_COND_EQ;
        uint32 bcond_pos;
        uint32 taken_pos;
        int32 bdiff;
        if (op == OP_BLBC || op == OP_BLBS) {
            emit32 (&j, 0xF240001Fu | (s1 << 5));
            cond = (op == OP_BLBC) ? A64_COND_EQ : A64_COND_NE;
            }
        else {
            /* ARM64 invariant: use SUBS (shifted register) XZR, Xn, XZR so Rn=31
             * reads XZR rather than SP (e.g., BEQ/BNE r31, target). */
            emit32 (&j, 0xEB1F001Fu | (s1 << 5));
            cond = (op == OP_BEQ) ? A64_COND_EQ :
                   (op == OP_BNE) ? A64_COND_NE :
                   (op == OP_BLT) ? A64_COND_LT :
                   (op == OP_BLE) ? A64_COND_LE :
                   (op == OP_BGE) ? A64_COND_GE : A64_COND_GT;
            }
        bcond_pos = j.len;
        emit32 (&j, 0x54000000u | cond); /* b.cond taken_pos */
        /* Fallthrough arm */
        emit_chain_edge (st, &j, rx_buf, loop_entry, start_pc, fall_pc,
                         ppage, mode_ctx, count, TRUE, &pend_idx[0], &pend_tgt[0]);
        /* Taken arm */
        taken_pos = j.len;
        bdiff = (int32) (taken_pos - bcond_pos);
        if (bcond_pos < j.cap)
            j.buf[bcond_pos] = (j.buf[bcond_pos] & 0xFF00001Fu) | (((uint32) bdiff & 0x7FFFFu) << 5);
        emit_chain_edge (st, &j, rx_buf, loop_entry, start_pc, target_pc,
                         ppage, mode_ctx, count, TRUE, &pend_idx[1], &pend_tgt[1]);
        }
    }

if (!j.overflow && j.bail_count > 0u) {
    uint32 stub_addrs[256];
    uint32 stub_count = 0;
    uint32 epilogue_patch[256];
    for (uint32 b = 0; b < j.bail_count && !j.overflow; b++) {
        uint32 s;
        for (s = 0; s < stub_count; s++) {
            if (j.bail_pcs[s] == j.bail_pcs[b] && j.bail_insns[s] == j.bail_insns[b])
                break;
            }
        if (s == stub_count) {
            stub_addrs[stub_count] = j.len;
            j.bail_pcs[stub_count] = j.bail_pcs[b];
            j.bail_insns[stub_count] = j.bail_insns[b];
            emit_mov_imm64 (&j, A64_X14, j.bail_pcs[stub_count]);
            emit_str64_off (&j, A64_X14, A64_X19, (uint32) offsetof (ALPHA_JIT_CTX, pc));
            emit32 (&j, 0x51000000u | ((j.bail_insns[stub_count] & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27); /* sub w27, w27, #bail_insns */
            epilogue_patch[stub_count] = j.len;
            emit32 (&j, 0x14000000u);
            stub_count++;
            }
        if (j.bail_patches[b] < j.cap) {
            uint32 patch = j.bail_patches[b];
            uint32 op_word = j.buf[patch];
            int32 diff = (int32) (stub_addrs[s] - patch);
            j.buf[patch] = (op_word & 0xFF00001Fu) | (((uint32) diff & 0x7FFFFu) << 5);
        }
        }
    if (!j.overflow) {
        uint32 shared_ep = j.len;
        for (uint32 s = 0; s < stub_count; s++) {
            uint32 p = epilogue_patch[s];
            if (p < j.cap)
                j.buf[p] |= ((shared_ep - p) & 0x3FFFFFFu);
            }
        for (uint32 r = 0u; r < 31u; r++) {
            if (j.gpr_map[r] >= 0)
                emit_str64_off (&j, (uint32) j.gpr_map[r], A64_X28, r * 8u);
            }
        emit_epilogue_regs (&j);
    }
    }

if (j.overflow) {
    jit_write_end (st, rx_buf, 8192u);
    return NULL;
    }

{
    uint32 bytes = (j.len * 4u + 15u) & ~15u;
    jit_write_end (st, rx_buf, bytes);
    st->arena_used += bytes;
    for (uint32 pi = 0; pi < 2u; pi++) {
        if (pend_idx[pi] != 0xFFFFFFFFu)
            jit_chain_register (st, rx_buf + pend_idx[pi], pend_tgt[pi], ppage, mode_ctx);
        }
    jit_chain_patch_incoming (st, start_pc, ppage, mode_ctx, rx_buf + JIT_PROLOGUE_INSNS);
    {
        t_uint64 pg = ppage >> ALPHA_PAGE_SHIFT;
        if (pg < JIT_BITMAP_PAGES) {
            t_uint64 bit = 1ULL << (pg & 63u);
            if ((atomic_load_explicit (&jit_code_bitmap[pg >> 6], memory_order_relaxed) & bit) == 0ULL) {
                t_uint64 prev;
                pthread_mutex_lock (&alpha_jit_bm_lock);
                prev = atomic_fetch_or_explicit (&jit_code_bitmap[pg >> 6], bit,
                                                 memory_order_release);
                pthread_mutex_unlock (&alpha_jit_bm_lock);
                if ((prev & bit) == 0ULL) {
                    /* Cold 0 -> 1 transition: bump dgen once so no pre-existing
                       writable alias (e.g., kernel KSEG) stays cached in utlb_write. */
                    alpha_utlb_flush_d ();
                    if (alpha_ncpus > 1u)
                        alpha_smp_broadcast_tlb_shootdown (ALPHA_SHOOTDOWN_D,
                                                           alpha_smp_cur_vcpu ()->cpu_id);
                    }
                }
            }
    }
    st->stat_compiled++;
    if (out_flags)
        *out_flags = bflags;
    return (alpha_jit_fn) (void *) rx_buf;
}
}

uint32 alpha_jit_exec (ALPHA_JIT_CTX *ctx, t_uint64 pc, uint16 mode_ctx,
                       const uint8 *hpage, t_uint64 ppage)
{
ALPHA_JIT_STATE *st = (ctx->jit_state != NULL)
                      ? (ALPHA_JIT_STATE *) ctx->jit_state : jit_cur_state ();
t_uint64 vpage = pc & ~ALPHA_PAGE_MASK;
uint32 set = (uint32) ((pc >> 2) & (ALPHA_JIT_CACHE_SETS - 1u));
ALPHA_JIT_SLOT *ways;
ALPHA_JIT_SLOT *slot = NULL;
uint32 w;

if (st == NULL || (pc & 3ULL))
    return 0u;
ways = st->cache[set];

/* Fast path: check all ways for a matching compiled entry or warming entry. */
for (w = 0; w < ALPHA_JIT_CACHE_WAYS; w++) {
    ALPHA_JIT_SLOT *cand = &ways[w];
    if (cand->gen == st->gen && cand->start_pc == pc &&
        cand->ppage == ppage && cand->mode_ctx == mode_ctx) {
        if (cand->fn != NULL) {
            int32 start_budget = ctx->budget;
            cand->fn (ctx);
            {
                int32 ran = start_budget - ctx->budget;
                if (ran > 0) {
                    st->stat_exec++;
                    st->stat_insns += (t_uint64) ran;
                    ctx->block_flags = cand->block_flags;
                    return (uint32) ran;
                    }
            }
            return 0u;
            }
        if (cand->hits == 0xFFFFu)
            return 0u;
        if (cand->hits < ALPHA_JIT_HOT_THRESH) {
            cand->hits++;
            return 0u;
            }
        slot = cand;
        break;
        }
    }

/* Miss: prefer an empty/stale-gen way, else an uncompiled way, else round-robin. */
if (slot == NULL) {
    uint32 victim = st->cache_rr[set] & (ALPHA_JIT_CACHE_WAYS - 1u);
    for (w = 0; w < ALPHA_JIT_CACHE_WAYS; w++) {
        ALPHA_JIT_SLOT *cand = &ways[w];
        if (cand->gen != st->gen || (cand->fn == NULL && cand->hits == 0u)) {
            victim = w;
            break;
            }
        if (cand->fn == NULL && ways[victim].fn != NULL)
            victim = w;
        }
    st->cache_rr[set] = (uint8) ((victim + 1u) & (ALPHA_JIT_CACHE_WAYS - 1u));
    slot = &ways[victim];
    slot->start_pc = pc;
    slot->vpage = vpage;
    slot->ppage = ppage;
    slot->mode_ctx = mode_ctx;
    slot->gen = st->gen;
    slot->hits = 1u;
    slot->block_flags = 0u;
    slot->fn = NULL;
    return 0u;
    }

slot->fn = compile_block (st, ctx, pc, mode_ctx, hpage, ppage, &slot->block_flags);
/* Re-populate slot metadata in case compile_block() triggered an arena reset,
   and refresh ctx->utlb_gen after any cold 0->1 bitmap alpha_utlb_flush_d(). */
slot->start_pc = pc;
slot->vpage = vpage;
slot->ppage = ppage;
slot->mode_ctx = mode_ctx;
slot->gen = st->gen;
if (slot->fn != NULL) {
    int32 start_budget = ctx->budget;
    ctx->utlb_gen = alpha_utlb_dgen;
    slot->fn (ctx);
    {
        int32 ran = start_budget - ctx->budget;
        if (ran > 0) {
            st->stat_exec++;
            st->stat_insns += (t_uint64) ran;
            ctx->block_flags = slot->block_flags;
            return (uint32) ran;
            }
    }
    return 0u;
    }
slot->hits = 0xFFFFu;
return 0u;
}

#else /* !ALPHA_HAS_ARM64_JIT */

typedef int alpha_jit_unused_tu_t;

#endif /* ALPHA_HAS_ARM64_JIT */
