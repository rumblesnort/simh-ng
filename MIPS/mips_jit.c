/* mips_jit.c: Minimal ARM64 basic-block JIT for MIPS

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

#include "mips_jit.h"
#include "mips_machines.h"

#if MIPS_HAS_ARM64_JIT

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if MIPS_JIT_OS_APPLE && defined(__aarch64__)
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#elif MIPS_JIT_USE_MEMFD
#include <sys/syscall.h>
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001u
#endif
#endif

#if MIPS_UTLB_SIZE == 256u
#define MIPS_UTLB_UBFM_IMMS 19u
#elif MIPS_UTLB_SIZE == 512u
#define MIPS_UTLB_UBFM_IMMS 20u
#elif MIPS_UTLB_SIZE == 1024u
#define MIPS_UTLB_UBFM_IMMS 21u
#elif MIPS_UTLB_SIZE == 2048u
#define MIPS_UTLB_UBFM_IMMS 22u
#elif MIPS_UTLB_SIZE == 4096u
#define MIPS_UTLB_UBFM_IMMS 23u
#else
#error "Unsupported MIPS_UTLB_SIZE"
#endif

typedef char mips_utlb_sz_check[(sizeof(MIPS_UTLB_ENTRY) == 32) ? 1 : -1];

/*
 * ARM64 register conventions for JIT blocks:
 *   x0        : entry arg 0 (MIPS_CPU *c) -> x19; return value (total insns)
 *   x1        : entry arg 1 (uint32 slice budget) -> w26
 *   x9..x15   : caller-saved temporaries
 *   x19       : pinned MIPS_CPU *c
 *   x20..x25  : up to 6 hot guest GPRs (1..31)
 *   x26       : pinned remaining slice budget (w26)
 *   x27       : pinned total executed insns across chained slice (w27)
 *   x28       : pinned c->ram_host_base
 *   x29, x30  : FP, LR
 */
#define A64_X0   0u
#define A64_X1   1u
#define A64_X9   9u
#define A64_X10  10u
#define A64_X11  11u
#define A64_X12  12u
#define A64_X13  13u
#define A64_X14  14u
#define A64_X15  15u
#define A64_X19  19u
#define A64_X26  26u
#define A64_X27  27u
#define A64_X28  28u
#define A64_SP   31u
#define A64_XZR  31u

#define JIT_MAX_HOT_GPRS 6u

#define A64_COND_EQ 0u
#define A64_COND_NE 1u
#define A64_COND_CS 2u
#define A64_COND_CC 3u
#define A64_COND_VS 6u
#define A64_COND_HI 8u
#define A64_COND_LS 9u
#define A64_COND_GE 10u
#define A64_COND_LT 11u
#define A64_COND_GT 12u
#define A64_COND_LE 13u

#define JIT_BITMAP_PAGES (512u * 1024u / 4u) /* 512 MB / 4 KB = 131072 pages */
#define JIT_BITMAP_WORDS (JIT_BITMAP_PAGES / 64u)
#define MIPS_JIT_INVAL_RING 64u

typedef uint32 (*jit_block_fn)(MIPS_CPU *c, uint32 budget);

typedef struct {
    t_uint64 vpage;
    t_uint64 ppage;
    t_uint64 start_pc;
    uint32 gen;
    uint16 asid_ctx;
    uint16 hits;
    jit_block_fn fn;
    void *inner_fn;
} MIPS_JIT_SLOT;

typedef char mips_jit_slot_sz_check[(sizeof(MIPS_JIT_SLOT) == 48) ? 1 : -1];

typedef struct {
    t_uint64 p0;
    t_uint64 p1;
} MIPS_JIT_INVAL_RANGE;

typedef struct MIPS_JIT_STATE {
    uint8 *arena;
    uint8 *arena_rw;
#if MIPS_JIT_USE_MEMFD
    int memfd;
    t_bool using_memfd;
#endif
    uint32 tramp_size;
    uint32 tramp_dyn_off;
    uint32 arena_used;
    uint32 gen;
    MIPS_JIT_SLOT cache[MIPS_JIT_CACHE_SIZE];
    t_uint64 stat_compiled;
    t_uint64 stat_exec;
    t_uint64 stat_insns;
    t_uint64 stat_invals;
    t_uint64 stat_arena_resets;
#if MIPS_HAS_PTHREAD
    pthread_mutex_t lock;
    _Atomic uint32 inval_pending;
    _Atomic uint32 pending_inval_all;
    _Atomic uint32 pending_inval_gen;
    MIPS_JIT_INVAL_RANGE inval_ring[MIPS_JIT_INVAL_RING];
    uint32 inval_head;
    uint32 inval_tail;
#endif
} MIPS_JIT_STATE;

#if MIPS_HAS_PTHREAD
static _Atomic t_uint64 jit_code_bitmap[JIT_BITMAP_WORDS];
static _Atomic t_uint64 jit_ram_phys_base = MIPS_MACH_RAM_BASE;
#else
static t_uint64 jit_code_bitmap[JIT_BITMAP_WORDS];
static t_uint64 jit_ram_phys_base = MIPS_MACH_RAM_BASE;
#endif

static inline t_uint64 jit_bmp_load_acq(uint32 word_idx)
{
#if MIPS_HAS_PTHREAD
    return atomic_load_explicit(&jit_code_bitmap[word_idx], memory_order_acquire);
#else
    return jit_code_bitmap[word_idx];
#endif
}

static inline t_uint64 jit_bmp_or_rel(uint32 word_idx, t_uint64 mask)
{
#if MIPS_HAS_PTHREAD
    return atomic_fetch_or_explicit(&jit_code_bitmap[word_idx], mask, memory_order_release);
#else
    t_uint64 old = jit_code_bitmap[word_idx];
    jit_code_bitmap[word_idx] = old | mask;
    return old;
#endif
}

static inline void jit_bmp_and_rel(uint32 word_idx, t_uint64 mask)
{
#if MIPS_HAS_PTHREAD
    atomic_fetch_and_explicit(&jit_code_bitmap[word_idx], mask, memory_order_release);
#else
    jit_code_bitmap[word_idx] &= mask;
#endif
}

static inline t_uint64 jit_get_ram_base(void)
{
#if MIPS_HAS_PTHREAD
    return atomic_load_explicit(&jit_ram_phys_base, memory_order_acquire);
#else
    return jit_ram_phys_base;
#endif
}

static inline void jit_set_ram_base(t_uint64 base)
{
#if MIPS_HAS_PTHREAD
    atomic_store_explicit(&jit_ram_phys_base, base, memory_order_release);
#else
    jit_ram_phys_base = base;
#endif
}

/* --- Host OS W^X & I-Cache Isolation --- */

static void jit_write_begin(MIPS_JIT_STATE *js, void *rx_start, size_t len)
{
#if MIPS_JIT_OS_APPLE && defined(__aarch64__)
    (void)js;
    (void)rx_start;
    (void)len;
    pthread_jit_write_protect_np(0);
#elif MIPS_JIT_OS_LINUX && defined(__aarch64__)
#if MIPS_JIT_USE_MEMFD
    if (js != NULL && js->using_memfd) {
        (void)rx_start;
        (void)len;
        return; /* Write directly via js->arena_rw alias; zero mprotect() syscalls */
    }
#else
    (void)js;
#endif
    uintptr_t ps = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a0 = (uintptr_t)rx_start & ~(ps - 1u);
    uintptr_t a1 = ((uintptr_t)rx_start + len + ps - 1u) & ~(ps - 1u);
    mprotect((void *)a0, (size_t)(a1 - a0), PROT_READ | PROT_WRITE);
#else
    (void)js;
    (void)rx_start;
    (void)len;
#endif
}

static void jit_write_end(MIPS_JIT_STATE *js, void *rx_start, size_t len)
{
#if MIPS_JIT_OS_APPLE && defined(__aarch64__)
    (void)js;
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(rx_start, len);
#elif MIPS_JIT_OS_LINUX && defined(__aarch64__)
#if MIPS_JIT_USE_MEMFD
    if (js != NULL && js->using_memfd) {
        __builtin___clear_cache((char *)rx_start, (char *)rx_start + len);
        return;
    }
#else
    (void)js;
#endif
    uintptr_t ps = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a0 = (uintptr_t)rx_start & ~(ps - 1u);
    uintptr_t a1 = ((uintptr_t)rx_start + len + ps - 1u) & ~(ps - 1u);
    mprotect((void *)a0, (size_t)(a1 - a0), PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)rx_start, (char *)rx_start + len);
#else
    (void)js;
    (void)rx_start;
    (void)len;
#endif
}

static void emit_chain_trampoline(MIPS_JIT_STATE *js);

static void jit_reset_state_locked(MIPS_JIT_STATE *js)
{
    js->stat_invals++;
    js->arena_used = js->tramp_size;
    js->gen++;
    if (js->gen == 0u)
        js->gen = 1u;
    memset(js->cache, 0, sizeof(js->cache));
}

static void jit_clear_phys_range_locked(MIPS_JIT_STATE *js, t_uint64 base, t_uint64 p0, t_uint64 p1)
{
    uint32 i;
    js->stat_invals++;
    for (i = 0; i < MIPS_JIT_CACHE_SIZE; i++) {
        if (js->cache[i].fn != NULL && js->cache[i].ppage >= base) {
            t_uint64 cp = (js->cache[i].ppage - base) >> 12;
            if (cp >= p0 && cp <= p1) {
                js->cache[i].fn = NULL;
                js->cache[i].inner_fn = NULL;
                js->cache[i].hits = 0;
            }
        }
    }
}

static MIPS_JIT_STATE *jit_alloc_cpu(MIPS_CPU *c)
{
    MIPS_JIT_STATE *js = c->jit;
    t_bool newly_alloc = FALSE;
    if (js == NULL) {
        js = (MIPS_JIT_STATE *)calloc(1u, sizeof(MIPS_JIT_STATE));
        if (js == NULL)
            return NULL;
#if MIPS_JIT_USE_MEMFD
        js->memfd = -1;
#endif
#if MIPS_HAS_PTHREAD
        pthread_mutex_init(&js->lock, NULL);
#endif
        newly_alloc = TRUE;
    }
    if (js->arena == NULL) {
#if MIPS_JIT_OS_APPLE && defined(__aarch64__)
        js->arena = (uint8 *)mmap(NULL, MIPS_JIT_CODE_SIZE,
                                  PROT_READ | PROT_WRITE | PROT_EXEC,
                                  MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        js->arena_rw = js->arena;
#elif MIPS_JIT_OS_LINUX && defined(__aarch64__)
#if MIPS_JIT_USE_MEMFD && defined(__NR_memfd_create)
        {
            int fd = (int)syscall(__NR_memfd_create, "mips_jit", MFD_CLOEXEC);
            if (fd >= 0 && ftruncate(fd, (off_t)MIPS_JIT_CODE_SIZE) == 0) {
                uint8 *rw = (uint8 *)mmap(NULL, MIPS_JIT_CODE_SIZE,
                                          PROT_READ | PROT_WRITE,
                                          MAP_SHARED, fd, 0);
                uint8 *rx = (uint8 *)mmap(NULL, MIPS_JIT_CODE_SIZE,
                                          PROT_READ | PROT_EXEC,
                                          MAP_SHARED, fd, 0);
                if (rw != MAP_FAILED && rx != MAP_FAILED) {
                    js->memfd = fd;
                    js->arena_rw = rw;
                    js->arena = rx;
                    js->using_memfd = TRUE;
                } else {
                    if (rw != MAP_FAILED) munmap(rw, MIPS_JIT_CODE_SIZE);
                    if (rx != MAP_FAILED) munmap(rx, MIPS_JIT_CODE_SIZE);
                    close(fd);
                }
            } else if (fd >= 0) {
                close(fd);
            }
        }
#endif
        if (js->arena == NULL) {
            js->arena = (uint8 *)mmap(NULL, MIPS_JIT_CODE_SIZE,
                                      PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANON, -1, 0);
            js->arena_rw = js->arena;
        }
#endif
        if (js->arena == MAP_FAILED) {
            js->arena = NULL;
            js->arena_rw = NULL;
        }
    }
    js->tramp_size = 0;
    if (js->arena != NULL)
        emit_chain_trampoline(js);
    js->arena_used = js->tramp_size;
    js->gen = 1u;
    memset(js->cache, 0, sizeof(js->cache));
#if MIPS_HAS_PTHREAD
    atomic_store_explicit(&js->inval_pending, 0u, memory_order_release);
    atomic_store_explicit(&js->pending_inval_all, 0u, memory_order_release);
    atomic_store_explicit(&js->pending_inval_gen, 0u, memory_order_release);
    js->inval_head = 0u;
    js->inval_tail = 0u;
    if (newly_alloc) {
        /* Publish fully initialized JIT state only after arena & trampoline are ready */
        atomic_thread_fence(memory_order_release);
        c->jit = js;
    }
#else
    if (newly_alloc)
        c->jit = js;
#endif
    return js;
}

void mips_jit_init(void)
{
    uint32 i;
    for (i = 0; i < JIT_BITMAP_WORDS; i++) {
#if MIPS_HAS_PTHREAD
        atomic_store_explicit(&jit_code_bitmap[i], 0ULL, memory_order_release);
#else
        jit_code_bitmap[i] = 0ULL;
#endif
    }
    for (i = 0; i < mips_ncpus && i < MIPS_MAX_CPUS; i++)
        jit_alloc_cpu(&mips_cpu[i]);
}

void mips_jit_free_all(void)
{
    uint32 i;
    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_JIT_STATE *js = mips_cpu[i].jit;
        if (js == NULL)
            continue;
        if (js->arena != NULL) {
#if MIPS_JIT_USE_MEMFD
            if (js->using_memfd) {
                if (js->arena_rw != NULL && js->arena_rw != js->arena)
                    munmap(js->arena_rw, MIPS_JIT_CODE_SIZE);
                munmap(js->arena, MIPS_JIT_CODE_SIZE);
                if (js->memfd >= 0)
                    close(js->memfd);
            } else
#endif
            {
                munmap(js->arena, MIPS_JIT_CODE_SIZE);
            }
        }
#if MIPS_HAS_PTHREAD
        pthread_mutex_destroy(&js->lock);
#endif
        free(js);
        mips_cpu[i].jit = NULL;
    }
}

void mips_jit_invalidate_all(void)
{
    uint32 i;
#if MIPS_HAS_PTHREAD
    uint32 self = mips_current_cpu_id();
#endif
    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_JIT_STATE *js = mips_cpu[i].jit;
        if (js == NULL)
            continue;
#if MIPS_HAS_PTHREAD
        pthread_mutex_lock(&js->lock);
        if (mips_ncpus > 1u && i != self && mips_cpu[i].cpu_active) {
            /* Never mutate a live remote vCPU's cache/arena_used/gen directly */
            atomic_store_explicit(&js->pending_inval_all, 1u, memory_order_release);
            atomic_store_explicit(&js->inval_pending, 1u, memory_order_release);
        } else {
            jit_reset_state_locked(js);
            atomic_store_explicit(&js->inval_pending, 0u, memory_order_release);
            atomic_store_explicit(&js->pending_inval_all, 0u, memory_order_release);
            atomic_store_explicit(&js->pending_inval_gen, 0u, memory_order_release);
            js->inval_head = 0u;
            js->inval_tail = 0u;
        }
        pthread_mutex_unlock(&js->lock);
#else
        jit_reset_state_locked(js);
#endif
    }
    for (i = 0; i < JIT_BITMAP_WORDS; i++) {
#if MIPS_HAS_PTHREAD
        atomic_store_explicit(&jit_code_bitmap[i], 0ULL, memory_order_release);
#else
        jit_code_bitmap[i] = 0ULL;
#endif
    }
}

void mips_jit_invalidate_gen(void)
{
    uint32 i;
#if MIPS_HAS_PTHREAD
    uint32 self = mips_current_cpu_id();
#endif
    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_JIT_STATE *js = mips_cpu[i].jit;
        if (js == NULL)
            continue;
#if MIPS_HAS_PTHREAD
        pthread_mutex_lock(&js->lock);
        if (mips_ncpus > 1u && i != self && mips_cpu[i].cpu_active) {
            atomic_store_explicit(&js->pending_inval_gen, 1u, memory_order_release);
            atomic_store_explicit(&js->inval_pending, 1u, memory_order_release);
        } else {
            js->stat_invals++;
            js->gen++;
            if (js->gen == 0u)
                jit_reset_state_locked(js);
        }
        pthread_mutex_unlock(&js->lock);
#else
        js->stat_invals++;
        js->gen++;
        if (js->gen == 0u)
            jit_reset_state_locked(js);
#endif
    }
}

t_bool mips_jit_page_has_code(const MIPS_CPU *c, t_uint64 phys_page)
{
    t_uint64 base = (c != NULL && c->ram_host_base != NULL) ? c->ram_phys_base : jit_get_ram_base();
    t_uint64 pg;
    if (phys_page < base)
        return FALSE;
    pg = (phys_page - base) >> 12;
    if (pg >= JIT_BITMAP_PAGES)
        return FALSE;
    return (jit_bmp_load_acq((uint32)(pg >> 6)) & (1ULL << (pg & 63u))) != 0ULL;
}

void mips_jit_invalidate_phys(t_uint64 pa, t_uint64 len)
{
    t_uint64 base = jit_get_ram_base();
    t_uint64 end, start_off, end_off, p0, p1, p;
    t_bool hit = FALSE;
    uint32 i;
    if (len == 0)
        return;
    end = pa + len - 1ULL;
    if (end < base)
        return;
    start_off = (pa < base) ? 0ULL : (pa - base);
    end_off = end - base;
    p0 = start_off >> 12;
    p1 = end_off >> 12;
    if (p0 >= JIT_BITMAP_PAGES)
        return;
    if (p1 >= JIT_BITMAP_PAGES)
        p1 = JIT_BITMAP_PAGES - 1ULL;
    for (p = p0; p <= p1; p++) {
        if (jit_bmp_load_acq((uint32)(p >> 6)) & (1ULL << (p & 63u))) {
            hit = TRUE;
            break;
        }
    }
    if (!hit)
        return;

    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_JIT_STATE *js = mips_cpu[i].jit;
        if (js == NULL)
            continue;
#if MIPS_HAS_PTHREAD
        if (mips_ncpus > 1u) {
            /* Cross-vCPU / async-DMA safe mailbox push (drained at vCPU JIT entry) */
            pthread_mutex_lock(&js->lock);
            uint32 next_head = (js->inval_head + 1u) & (MIPS_JIT_INVAL_RING - 1u);
            if (next_head == js->inval_tail) {
                atomic_store_explicit(&js->pending_inval_all, 1u, memory_order_release);
            } else {
                js->inval_ring[js->inval_head].p0 = p0;
                js->inval_ring[js->inval_head].p1 = p1;
                js->inval_head = next_head;
            }
            atomic_store_explicit(&js->inval_pending, 1u, memory_order_release);
            pthread_mutex_unlock(&js->lock);
        } else {
            pthread_mutex_lock(&js->lock);
            jit_clear_phys_range_locked(js, base, p0, p1);
            pthread_mutex_unlock(&js->lock);
        }
#else
        jit_clear_phys_range_locked(js, base, p0, p1);
#endif
    }
    for (p = p0; p <= p1; p++)
        jit_bmp_and_rel((uint32)(p >> 6), ~(1ULL << (p & 63u)));
}

static void jit_drain_mailbox(MIPS_CPU *c, MIPS_JIT_STATE *js)
{
#if MIPS_HAS_PTHREAD
    t_uint64 base = jit_get_ram_base();
    if (atomic_load_explicit(&js->inval_pending, memory_order_acquire) == 0u)
        return;
    pthread_mutex_lock(&js->lock);
    if (atomic_exchange_explicit(&js->pending_inval_all, 0u, memory_order_acq_rel) != 0u) {
        atomic_store_explicit(&js->pending_inval_gen, 0u, memory_order_release);
        js->inval_tail = js->inval_head;
        jit_reset_state_locked(js);
        c->ifetch_page.valid = FALSE;
        mips_utlb_invalidate_d(c);
    } else {
        if (atomic_exchange_explicit(&js->pending_inval_gen, 0u, memory_order_acq_rel) != 0u) {
            js->stat_invals++;
            js->gen++;
            if (js->gen == 0u)
                jit_reset_state_locked(js);
            c->ifetch_page.valid = FALSE;
        }
        while (js->inval_tail != js->inval_head) {
            MIPS_JIT_INVAL_RANGE r = js->inval_ring[js->inval_tail];
            js->inval_tail = (js->inval_tail + 1u) & (MIPS_JIT_INVAL_RING - 1u);
            jit_clear_phys_range_locked(js, base, r.p0, r.p1);
            c->ifetch_page.valid = FALSE;
            if (r.p1 - r.p0 >= 64ULL) {
                mips_utlb_invalidate_d(c);
            } else {
                t_uint64 p;
                for (p = r.p0; p <= r.p1; p++)
                    mips_utlb_evict_phys_write(c, base + (p << 12));
            }
        }
    }
    atomic_store_explicit(&js->inval_pending, 0u, memory_order_release);
    pthread_mutex_unlock(&js->lock);
#else
    (void)c;
    (void)js;
#endif
}

void mips_jit_stats(t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                    t_uint64 *insns_exec, t_uint64 *invals,
                    t_uint64 *arena_used, t_uint64 *arena_resets)
{
    t_uint64 bc = 0, be = 0, ie = 0, inv = 0, used = 0, resets = 0;
    uint32 i;
    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_JIT_STATE *js = mips_cpu[i].jit;
        if (js == NULL)
            continue;
        bc     += js->stat_compiled;
        be     += js->stat_exec;
        ie     += js->stat_insns;
        inv    += js->stat_invals;
        used   += (t_uint64)js->arena_used;
        resets += js->stat_arena_resets;
    }
    if (blocks_compiled) *blocks_compiled = bc;
    if (blocks_exec)     *blocks_exec     = be;
    if (insns_exec)      *insns_exec      = ie;
    if (invals)          *invals          = inv;
    if (arena_used)      *arena_used      = used;
    if (arena_resets)    *arena_resets    = resets;
}

/* --- ARM64 Code Emitter --- */

typedef struct {
    uint32 *buf;
    uint32 *rx_buf;
    uint32 len;
    uint32 cap;
    int8 gpr_map[32];      /* guest reg -> A64 reg (20..27), or -1 */
    uint32 mapped_mask;    /* bitmask of mapped guest regs */
    uint32 written_mask;   /* bitmask of guest regs written so far */
    uint32 bail_patches[256];
    t_uint64 bail_pcs[256];
    uint32 bail_insns[256];
    uint32 bail_count;
    t_bool overflow;
    t_bool has_store_mark;
} JIT_CTX;

static inline void emit32(JIT_CTX *j, uint32 insn)
{
    if (j->len < j->cap)
        j->buf[j->len++] = insn;
    else
        j->overflow = TRUE;
}

static inline void patch_or(JIT_CTX *j, uint32 idx, uint32 bits)
{
    if (idx < j->cap)
        j->buf[idx] |= bits;
    else
        j->overflow = TRUE;
}

static void emit_mov_imm64(JIT_CTX *j, uint32 rd, t_uint64 val)
{
    uint32 hw0 = (uint32)(val & 0xFFFFu);
    uint32 hw1 = (uint32)((val >> 16) & 0xFFFFu);
    uint32 hw2 = (uint32)((val >> 32) & 0xFFFFu);
    uint32 hw3 = (uint32)((val >> 48) & 0xFFFFu);
    uint32 ones = (hw0 == 0xFFFFu) + (hw1 == 0xFFFFu) + (hw2 == 0xFFFFu) + (hw3 == 0xFFFFu);
    uint32 zeros = (hw0 == 0u) + (hw1 == 0u) + (hw2 == 0u) + (hw3 == 0u);
    uint32 hws[4] = { hw0, hw1, hw2, hw3 };
    if (ones > zeros) {
        t_bool first = TRUE;
        for (uint32 i = 0u; i < 4u; i++) {
            if (hws[i] != 0xFFFFu) {
                if (first) {
                    emit32(j, 0x92800000u | (i << 21) | ((~hws[i] & 0xFFFFu) << 5) | rd); /* MOVN */
                    first = FALSE;
                } else {
                    emit32(j, 0xF2800000u | (i << 21) | (hws[i] << 5) | rd); /* MOVK */
                }
            }
        }
        if (first)
            emit32(j, 0x92800000u | rd); /* MOVN Xd, #0 => -1 */
    } else {
        t_bool first = TRUE;
        for (uint32 i = 0u; i < 4u; i++) {
            if (hws[i] != 0u) {
                if (first) {
                    emit32(j, 0xD2800000u | (i << 21) | (hws[i] << 5) | rd); /* MOVZ */
                    first = FALSE;
                } else {
                    emit32(j, 0xF2800000u | (i << 21) | (hws[i] << 5) | rd); /* MOVK */
                }
            }
        }
        if (first)
            emit32(j, 0xD2800000u | rd); /* MOVZ Xd, #0 */
    }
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

static void emit_sxtw(JIT_CTX *j, uint32 xd, uint32 wn)
{
    emit32(j, 0x93407C00u | (wn << 5) | xd);
}

static uint32 guest_read(JIT_CTX *j, uint32 greg, uint32 scratch)
{
    if (greg == 0u)
        return A64_XZR;
    if (j->gpr_map[greg] >= 0)
        return (uint32)j->gpr_map[greg];
    emit_ldr64_off(j, scratch, A64_X19, (uint32)offsetof(MIPS_CPU, gpr[0]) + greg * 8u);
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
    emit_str64_off(j, src_reg, A64_X19, (uint32)offsetof(MIPS_CPU, gpr[0]) + greg * 8u);
}

static void emit_bail_bcond(JIT_CTX *j, uint32 cond, t_uint64 bail_pc, uint32 executed)
{
    if (j->bail_count < 256u) {
        j->bail_patches[j->bail_count] = j->len;
        j->bail_pcs[j->bail_count] = bail_pc;
        j->bail_insns[j->bail_count] = executed;
        j->bail_count++;
    } else {
        j->overflow = TRUE;
    }
    emit32(j, 0x54000000u | cond);
}

static void emit_epilogue_restore_ret(JIT_CTX *j)
{
    /* Restore x19..x30 from [sp, #0..95] and add sp, sp, #96 */
    emit32(j, 0xA94153F3u); /* ldp x19, x20, [sp, #16] */
    emit32(j, 0xA9425BF5u); /* ldp x21, x22, [sp, #32] */
    emit32(j, 0xA94363F7u); /* ldp x23, x24, [sp, #48] */
    emit32(j, 0xA9446BF9u); /* ldp x25, x26, [sp, #64] */
    emit32(j, 0xA94573FBu); /* ldp x27, x28, [sp, #80] */
    emit32(j, 0xA8C67BFDu); /* ldp x29, x30, [sp], #96 */
    emit32(j, 0xD65F03C0u); /* ret */
}

static void emit_writeback_dirty(JIT_CTX *j, uint32 wmask)
{
    for (uint32 r = 1u; r < 32u; r++) {
        if ((wmask & (1u << r)) && j->gpr_map[r] >= 0) {
            emit_str64_off(j, (uint32)j->gpr_map[r], A64_X19,
                           (uint32)offsetof(MIPS_CPU, gpr[0]) + r * 8u);
        }
    }
}

static t_bool resolve_static_chain_ppage(const MIPS_CPU *c, t_uint64 start_pc,
                                          t_uint64 ppage, t_uint64 target_pc,
                                          t_bool is_kseg_kern, t_uint64 *out_ppage)
{
    if (target_pc & 3ULL)
        return FALSE;
    if ((target_pc & ~0xFFFULL) == (start_pc & ~0xFFFULL)) {
        *out_ppage = ppage;
        return TRUE;
    }
    if (is_kseg_kern) {
        t_uint64 tpp = 0;
        if (c->is_r3000) {
            uint32 va32 = (uint32)target_pc;
            if (va32 < 0x80000000u || va32 >= 0xC0000000u)
                return FALSE;
            tpp = (t_uint64)(va32 & 0x1FFFF000u);
        } else {
            if ((target_pc >> 30) != 0x3FFFFFFFEULL)
                return FALSE;
            tpp = (target_pc & 0x1FFFFFFFULL) & ~0xFFFULL;
        }
        if (c->ram_host_base != NULL && tpp >= c->ram_phys_base &&
            (tpp - c->ram_phys_base) + 0x1000ULL <= (t_uint64)c->ram_size_bytes) {
            *out_ppage = tpp;
            return TRUE;
        }
    }
    return FALSE;
}

static void emit_chain_trampoline(MIPS_JIT_STATE *js)
{
    JIT_CTX j;
    uint32 p_budget, p_nopp, lookup_idx, exit_idx;
    uint32 p_dyn_budget, p_dyn_align, p_dyn_notk, p_dyn_r4k, p_dyn_k3_miss, p_dyn_k4_miss;
    uint32 p_dyn_kdone, p_dyn_rlo, p_dyn_rhi;
    uint32 p_utlb_gen, p_utlb_ctx, p_utlb_r4k, p_utlb_r3_done, p_utlb_vpn, p_utlb_hp;
    memset(&j, 0, sizeof(j));
    j.buf = (uint32 *)js->arena_rw;
    j.rx_buf = (uint32 *)js->arena;
    j.cap = 256u;
    jit_write_begin(js, j.rx_buf, 1024u);

    /*
     * Entry 0 (offset 0): Static direct-chain & slice-exit trampoline.
     * Inputs: x19=c, w26=rem_budget, w27=total_insns, x28=ram_host_base,
     *         x14=target_pc, x13=target_ppage (0 => exit), w12=block_ctx.
     */
    emit32(&j, 0x7100001Fu | (MIPS_JIT_MAX_INSNS << 10) | (A64_X26 << 5)); /* cmp w26, #32 */
    p_budget = j.len;
    emit32(&j, 0x54000000u | A64_COND_LT); /* b.lt exit */
    p_nopp = j.len;
    emit32(&j, 0xB4000000u | A64_X13); /* cbz x13, exit */

    /* lookup_cache: */
    lookup_idx = j.len;
    /* set_idx = (target_pc >> 2) & 0x7FFF (MIPS_JIT_CACHE_SETS == 32768) */
    emit32(&j, 0xD3424000u | (A64_X14 << 5) | A64_X15); /* ubfm x15, x14, #2, #16 */
    /* sizeof(MIPS_JIT_SLOT) == 48, 2 ways = 96 bytes per set: x15 = (x15 + x15*2) << 5 */
    emit32(&j, 0x8B000400u | (A64_X15 << 16) | (A64_X15 << 5) | A64_X15); /* add x15, x15, x15, lsl #1 */
    emit32(&j, 0xD37BE800u | (A64_X15 << 5) | A64_X15); /* lsl x15, x15, #5 */
    emit_mov_imm64(&j, A64_X11, (t_uint64)(uintptr_t)js->cache);
    emit32(&j, 0x8B000000u | (A64_X15 << 16) | (A64_X11 << 5) | A64_X15); /* add x15, x11, x15 */
    emit_mov_imm64(&j, A64_X11, (t_uint64)(uintptr_t)&js->gen);
    emit_ldr32_off(&j, A64_X11, A64_X11, 0u);

    for (uint32 w = 0u; w < MIPS_JIT_CACHE_WAYS; w++) {
        uint32 base = w * (uint32)sizeof(MIPS_JIT_SLOT);
        uint32 p_no_fn, p_gen, p_ctx, p_pc, p_pp;
        emit_ldr64_off(&j, A64_X10, A64_X15, base + (uint32)offsetof(MIPS_JIT_SLOT, inner_fn));
        p_no_fn = j.len;
        emit32(&j, 0xB4000000u | A64_X10); /* cbz x10, next_way */
        emit_ldr32_off(&j, A64_X9, A64_X15, base + (uint32)offsetof(MIPS_JIT_SLOT, gen));
        emit32(&j, 0x6B000000u | (A64_X11 << 16) | (A64_X9 << 5) | A64_XZR);
        p_gen = j.len;
        emit32(&j, 0x54000000u | A64_COND_NE);
        emit32(&j, 0x79400000u | (((base + (uint32)offsetof(MIPS_JIT_SLOT, asid_ctx)) >> 1) << 10) | (A64_X15 << 5) | A64_X9);
        emit32(&j, 0x6B000000u | (A64_X12 << 16) | (A64_X9 << 5) | A64_XZR);
        p_ctx = j.len;
        emit32(&j, 0x54000000u | A64_COND_NE);
        emit_ldr64_off(&j, A64_X9, A64_X15, base + (uint32)offsetof(MIPS_JIT_SLOT, start_pc));
        emit32(&j, 0xEB000000u | (A64_X14 << 16) | (A64_X9 << 5) | A64_XZR);
        p_pc = j.len;
        emit32(&j, 0x54000000u | A64_COND_NE);
        emit_ldr64_off(&j, A64_X9, A64_X15, base + (uint32)offsetof(MIPS_JIT_SLOT, ppage));
        emit32(&j, 0xEB000000u | (A64_X13 << 16) | (A64_X9 << 5) | A64_XZR);
        p_pp = j.len;
        emit32(&j, 0x54000000u | A64_COND_NE);
        emit32(&j, 0xD61F0000u | (A64_X10 << 5)); /* br x10 */
        /* next_way: */
        j.buf[p_no_fn] |= ((j.len - p_no_fn) & 0x7FFFFu) << 5;
        j.buf[p_gen]   |= ((j.len - p_gen)   & 0x7FFFFu) << 5;
        j.buf[p_ctx]   |= ((j.len - p_ctx)   & 0x7FFFFu) << 5;
        j.buf[p_pc]    |= ((j.len - p_pc)    & 0x7FFFFu) << 5;
        j.buf[p_pp]    |= ((j.len - p_pp)    & 0x7FFFFu) << 5;
    }

    /* exit: */
    exit_idx = j.len;
    j.buf[p_budget] |= ((exit_idx - p_budget) & 0x7FFFFu) << 5;
    j.buf[p_nopp]   |= ((exit_idx - p_nopp)   & 0x7FFFFu) << 5;
    emit_str64_off(&j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, pc));
    emit32(&j, 0x2A0003E0u | (A64_X27 << 16) | A64_X0); /* mov w0, w27 */
    emit_epilogue_restore_ret(&j);

    /*
     * Entry 1 (tramp_dyn_off): Dynamic indirect-jump (JR/JALR) chain trampoline.
     * Inputs: x14=target_pc, w12=block_ctx, x19=c, w26=rem_budget, w27=total_insns.
     * Resolves target_ppage via KSEG0/1 fast path or c->utlb_ifetch, then branches
     * to lookup_cache (or exit if unaligned / unmapped / budget low).
     */
    js->tramp_dyn_off = j.len * 4u;
    emit32(&j, 0x7100001Fu | (MIPS_JIT_MAX_INSNS << 10) | (A64_X26 << 5)); /* cmp w26, #32 */
    p_dyn_budget = j.len;
    emit32(&j, 0x54000000u | A64_COND_LT);
    emit32(&j, 0xF240041Fu | (A64_X14 << 5)); /* tst x14, #3 */
    p_dyn_align = j.len;
    emit32(&j, 0x54000000u | A64_COND_NE);

    /* Kernel mode iff ((block_ctx >> 8) & 3) == 0 (both R3000 & R4400) */
    emit32(&j, 0x53082400u | (A64_X12 << 5) | A64_X9); /* ubfx w9, w12, #8, #2 */
    p_dyn_notk = j.len;
    emit32(&j, 0x35000000u | A64_X9); /* cbnz w9, try_utlb */
    /* R3000 has bit 15 set in block_ctx; R4400 has bit 15 clear */
    p_dyn_r4k = j.len;
    emit32(&j, 0x36780000u | A64_X12); /* tbz w12, #15, r4k_kseg */
    /* R3000 KSEG0/1: (w14 >> 30) == 2 */
    emit32(&j, 0x531E7C00u | (A64_X14 << 5) | A64_X9); /* lsr w9, w14, #30 */
    emit32(&j, 0x7100081Fu | (A64_X9 << 5)); /* cmp w9, #2 */
    p_dyn_k3_miss = j.len;
    emit32(&j, 0x54000000u | A64_COND_NE);
    p_dyn_kdone = j.len;
    emit32(&j, 0x14000000u); /* b kseg_ok */
    /* r4k_kseg: R4400 KSEG0/1: ((int64)x14 >> 30) == -2 */
    j.buf[p_dyn_r4k] |= (((j.len - p_dyn_r4k) & 0x3FFFu) << 5);
    emit32(&j, 0x935EFC00u | (A64_X14 << 5) | A64_X9); /* asr x9, x14, #30 */
    emit32(&j, 0xB100081Fu | (A64_X9 << 5)); /* cmn x9, #2 */
    p_dyn_k4_miss = j.len;
    emit32(&j, 0x54000000u | A64_COND_NE);
    /* kseg_ok: x13 = (x14 & 0x1FFFFFFF) & ~0xFFF; verify inside [ram_phys_base, +ram_size_bytes) */
    j.buf[p_dyn_kdone] |= ((j.len - p_dyn_kdone) & 0x3FFFFFFu);
    emit32(&j, 0x92407000u | (A64_X14 << 5) | A64_X13); /* and x13, x14, #0x1FFFFFFF */
    emit32(&j, 0xD34CFC00u | (A64_X13 << 5) | A64_X13); /* lsr x13, x13, #12 */
    emit32(&j, 0xD374CC00u | (A64_X13 << 5) | A64_X13); /* lsl x13, x13, #12 */
    emit_ldr64_off(&j, A64_X9, A64_X19, (uint32)offsetof(MIPS_CPU, ram_phys_base));
    emit32(&j, 0xEB000000u | (A64_X9 << 16) | (A64_X13 << 5) | A64_X10); /* subs x10, x13, x9 */
    p_dyn_rlo = j.len;
    emit32(&j, 0x54000000u | A64_COND_CC);
    emit_ldr64_off(&j, A64_X9, A64_X19, (uint32)offsetof(MIPS_CPU, ram_size_bytes));
    emit32(&j, 0x91400400u | (A64_X10 << 5) | A64_X10); /* add x10, x10, #0x1000 */
    emit32(&j, 0xEB000000u | (A64_X9 << 16) | (A64_X10 << 5) | A64_XZR);
    p_dyn_rhi = j.len;
    emit32(&j, 0x54000000u | A64_COND_HI);
    emit32(&j, 0x14000000u | ((uint32)(int32)(lookup_idx - j.len) & 0x3FFFFFFu)); /* b lookup_cache */

    /* try_utlb: lookup c->utlb_ifetch[(target_pc >> 12) & MIPS_UTLB_MASK] */
    j.buf[p_dyn_notk]    |= ((j.len - p_dyn_notk)    & 0x7FFFFu) << 5;
    j.buf[p_dyn_k3_miss] |= ((j.len - p_dyn_k3_miss) & 0x7FFFFu) << 5;
    j.buf[p_dyn_k4_miss] |= ((j.len - p_dyn_k4_miss) & 0x7FFFFu) << 5;
    emit_add_imm(&j, A64_X15, A64_X19, (uint32)offsetof(MIPS_CPU, utlb_ifetch));
    emit32(&j, 0xD34C0000u | (MIPS_UTLB_UBFM_IMMS << 10) | (A64_X14 << 5) | A64_X9);
    emit32(&j, 0xD37BE800u | (A64_X9 << 5) | A64_X9); /* lsl x9, x9, #5 */
    emit32(&j, 0x8B000000u | (A64_X9 << 16) | (A64_X15 << 5) | A64_X15);
    emit_ldr32_off(&j, A64_X9, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, gen));
    emit_ldr32_off(&j, A64_X10, A64_X19, (uint32)offsetof(MIPS_CPU, utlb_igen));
    emit32(&j, 0x6B000000u | (A64_X10 << 16) | (A64_X9 << 5) | A64_XZR);
    p_utlb_gen = j.len;
    emit32(&j, 0x54000000u | A64_COND_NE);
    emit32(&j, 0x79400000u | (((uint32)offsetof(MIPS_UTLB_ENTRY, asid_ctx) >> 1) << 10) | (A64_X15 << 5) | A64_X9);
    emit32(&j, 0x79400000u | (((uint32)offsetof(MIPS_CPU, cur_ctx) >> 1) << 10) | (A64_X19 << 5) | A64_X10);
    emit32(&j, 0x6B000000u | (A64_X10 << 16) | (A64_X9 << 5) | A64_XZR);
    p_utlb_ctx = j.len;
    emit32(&j, 0x54000000u | A64_COND_NE);
    /* Compute vpage: R3000 = (uint32)pc & ~0xFFF, R4400 = pc & ~0xFFF */
    p_utlb_r4k = j.len;
    emit32(&j, 0x36780000u | A64_X12); /* tbz w12, #15, utlb_r4k */
    emit32(&j, 0x530C7C00u | (A64_X14 << 5) | A64_X9); /* lsr w9, w14, #12 (zero-ext to 64) */
    emit32(&j, 0xD374CC00u | (A64_X9 << 5) | A64_X9);  /* lsl x9, x9, #12 */
    p_utlb_r3_done = j.len;
    emit32(&j, 0x14000000u);
    j.buf[p_utlb_r4k] |= (((j.len - p_utlb_r4k) & 0x3FFFu) << 5);
    emit32(&j, 0xD34CFC00u | (A64_X14 << 5) | A64_X9); /* lsr x9, x14, #12 */
    emit32(&j, 0xD374CC00u | (A64_X9 << 5) | A64_X9);  /* lsl x9, x9, #12 */
    j.buf[p_utlb_r3_done] |= ((j.len - p_utlb_r3_done) & 0x3FFFFFFu);
    emit_ldr64_off(&j, A64_X10, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, vpn_tag));
    emit32(&j, 0xEB000000u | (A64_X10 << 16) | (A64_X9 << 5) | A64_XZR);
    p_utlb_vpn = j.len;
    emit32(&j, 0x54000000u | A64_COND_NE);
    emit_ldr64_off(&j, A64_X9, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, host_page));
    p_utlb_hp = j.len;
    emit32(&j, 0xB4000000u | A64_X9); /* cbz x9, exit */
    emit_ldr64_off(&j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, phys_page));
    emit32(&j, 0x14000000u | ((uint32)(int32)(lookup_idx - j.len) & 0x3FFFFFFu)); /* b lookup_cache */

    /* Patch all dynamic-entry misses to shared exit: */
    j.buf[p_dyn_budget] |= ((uint32)(int32)(exit_idx - p_dyn_budget) & 0x7FFFFu) << 5;
    j.buf[p_dyn_align]  |= ((uint32)(int32)(exit_idx - p_dyn_align)  & 0x7FFFFu) << 5;
    j.buf[p_dyn_rlo]    |= ((uint32)(int32)(exit_idx - p_dyn_rlo)    & 0x7FFFFu) << 5;
    j.buf[p_dyn_rhi]    |= ((uint32)(int32)(exit_idx - p_dyn_rhi)    & 0x7FFFFu) << 5;
    j.buf[p_utlb_gen]   |= ((uint32)(int32)(exit_idx - p_utlb_gen)   & 0x7FFFFu) << 5;
    j.buf[p_utlb_ctx]   |= ((uint32)(int32)(exit_idx - p_utlb_ctx)   & 0x7FFFFu) << 5;
    j.buf[p_utlb_vpn]   |= ((uint32)(int32)(exit_idx - p_utlb_vpn)   & 0x7FFFFu) << 5;
    j.buf[p_utlb_hp]    |= ((uint32)(int32)(exit_idx - p_utlb_hp)    & 0x7FFFFu) << 5;

    js->tramp_size = (j.len * 4u + 15u) & ~15u;
    jit_write_end(js, j.rx_buf, js->tramp_size);
}

static void emit_chain_to_target(JIT_CTX *j, const MIPS_CPU *c, MIPS_JIT_STATE *js,
                                 uint16 block_ctx, t_uint64 start_pc, t_uint64 ppage,
                                 t_uint64 target_pc, uint32 loop_entry_idx,
                                 uint32 written_mask, t_bool is_kseg_kern)
{
    t_uint64 target_ppage = 0;

    if (target_pc == start_pc) {
        /* Tight self-loop: skip 6-GPR spill/reload on back-edge, jump straight
           to loop_entry_idx (post-load). Write back dirty GPRs only on budget exit. */
        uint32 patch_budget;
        emit32(j, 0x7100001Fu | (MIPS_JIT_MAX_INSNS << 10) | (A64_X26 << 5)); /* cmp w26, #32 */
        patch_budget = j->len;
        emit32(j, 0x54000000u | A64_COND_LT); /* b.lt exit */
        {
            int32 diff = (int32)(loop_entry_idx - j->len);
            emit32(j, 0x14000000u | ((uint32)diff & 0x3FFFFFFu));
        }
        patch_or(j, patch_budget, ((j->len - patch_budget) & 0x7FFFFu) << 5);
        emit_writeback_dirty(j, written_mask);
        emit_mov_imm64(j, A64_X14, target_pc);
        emit_str64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, pc));
        emit32(j, 0x2A0003E0u | (A64_X27 << 16) | A64_X0); /* mov w0, w27 */
        emit_epilogue_restore_ret(j);
        return;
    }

    emit_writeback_dirty(j, written_mask);
    emit_mov_imm64(j, A64_X14, target_pc);
    if (resolve_static_chain_ppage(c, start_pc, ppage, target_pc, is_kseg_kern, &target_ppage))
        emit_mov_imm64(j, A64_X13, target_ppage);
    else
        emit32(j, 0xD2800000u | A64_X13); /* movz x13, #0 => exit */
    emit32(j, 0x52800000u | (((uint32)block_ctx & 0xFFFFu) << 5) | A64_X12); /* movz w12, #block_ctx */
    {
        /* Branch to shared trampoline at offset 0 of js->arena (always within ±32 MB) */
        int32 diff = (int32)((uint32 *)js->arena - (j->rx_buf + j->len));
        emit32(j, 0x14000000u | ((uint32)diff & 0x3FFFFFFu));
    }
}

/* --- Instruction Classification --- */

static t_bool is_branch_or_jump(uint32 inst, t_bool is_r3000)
{
    uint32 op = MIPS_OP(inst);
    uint32 fn = MIPS_FN(inst);
    if (op == 0x00u && (fn == 0x08u || fn == 0x09u)) /* JR, JALR */
        return TRUE;
    if (op == 0x01u) { /* REGIMM */
        uint32 rt = MIPS_RT(inst);
        if (rt == 0x00u || rt == 0x01u || rt == 0x10u || rt == 0x11u)
            return TRUE;
        if (!is_r3000 && (rt == 0x02u || rt == 0x03u || rt == 0x12u || rt == 0x13u))
            return TRUE; /* BLTZL, BGEZL, BLTZALL, BGEZALL */
    }
    if (op >= 0x02u && op <= 0x07u) /* J, JAL, BEQ, BNE, BLEZ, BGTZ */
        return TRUE;
    if (!is_r3000 && op >= 0x14u && op <= 0x17u) /* BEQL, BNEL, BLEZL, BGTZL */
        return TRUE;
    return FALSE;
}

static t_bool is_simple_alu(uint32 inst)
{
    uint32 op = MIPS_OP(inst);
    uint32 fn = MIPS_FN(inst);
    switch (op) {
    case 0x00u:
        switch (fn) {
        case 0x00u: case 0x02u: case 0x03u:
        case 0x04u: case 0x06u: case 0x07u:
        case 0x0Fu:
        case 0x10u: case 0x12u: /* MFHI, MFLO */
        case 0x14u: case 0x16u: case 0x17u:
        case 0x18u: case 0x19u: /* MULT, MULTU */
        case 0x21u: case 0x23u:
        case 0x24u: case 0x25u: case 0x26u: case 0x27u:
        case 0x2Au: case 0x2Bu:
        case 0x2Du: case 0x2Fu:
        case 0x38u: case 0x3Au: case 0x3Bu:
        case 0x3Cu: case 0x3Eu: case 0x3Fu:
            return TRUE;
        default:
            return FALSE;
        }
    case 0x09u: case 0x0Au: case 0x0Bu:
    case 0x0Cu: case 0x0Du: case 0x0Eu: case 0x0Fu:
    case 0x19u:
        return TRUE;
    default:
        return FALSE;
    }
}

static t_bool is_supported_insn(uint32 inst, t_bool *is_mem)
{
    uint32 op = MIPS_OP(inst);
    uint32 fn = MIPS_FN(inst);
    if (is_simple_alu(inst))
        return TRUE;
    switch (op) {
    case 0x00u:
        return (fn == 0x20u || fn == 0x22u); /* ADD, SUB */
    case 0x08u: /* ADDI */
        return TRUE;
    case 0x20u: case 0x21u: case 0x22u: case 0x23u: case 0x24u:
    case 0x25u: case 0x26u: case 0x27u: case 0x37u: /* LB, LH, LWL, LW, LBU, LHU, LWR, LWU, LD */
    case 0x28u: case 0x29u: case 0x2Au: case 0x2Bu: case 0x2Eu: case 0x3Fu: /* SB, SH, SWL, SW, SWR, SD */
        *is_mem = TRUE;
        return TRUE;
    default:
        return FALSE;
    }
}

static void count_gpr_uses(uint32 inst, uint32 counts[32])
{
    uint32 op = MIPS_OP(inst);
    uint32 rs = MIPS_RS(inst);
    uint32 rt = MIPS_RT(inst);
    uint32 rd = MIPS_RD(inst);
    counts[rs]++;
    counts[rt]++;
    if (op == 0x00u)
        counts[rd]++;
}

/* --- Code Generation for a Single Non-Branch Instruction --- */

static void emit_mem_op(JIT_CTX *j, const MIPS_CPU *c, uint16 block_ctx,
                        uint32 inst, t_uint64 pc, uint32 executed, t_bool is_store,
                        uint32 width, t_bool is_signed, t_bool is_kseg_kern)
{
    uint32 rs = MIPS_RS(inst);
    uint32 rt = MIPS_RT(inst);
    t_int64 simm = (t_int64)MIPS_SIMM(inst);
    uint32 base_reg = guest_read(j, rs, A64_X9);
    uint32 x_va = A64_X10;
    uint32 x_hp = A64_X11;
    uint32 x_pa = A64_X12;

    if (rs == 0u) {
        emit_mov_imm64(j, x_va, (t_uint64)simm);
    } else if (simm >= 0 && simm <= 0xFFFu) {
        emit32(j, 0x91000000u | ((uint32)simm << 10) | (base_reg << 5) | x_va);
    } else {
        emit_mov_imm64(j, A64_X14, (t_uint64)simm);
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (base_reg << 5) | x_va);
    }

    if (width > 1u) {
        emit_mov_imm64(j, A64_X14, (t_uint64)(width - 1u));
        emit32(j, 0xEA000000u | (A64_X14 << 16) | (x_va << 5) | A64_XZR); /* TST x_va, width-1 */
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
    }

    if (is_kseg_kern) {
        /*
         * Fast 2-insn KSEG0/KSEG1 check with uTLB fallback for KSEG2/KSEG3/user:
         *   R3000: ((uint32)va >> 30) == 2   (LSR w14, w_va, #30; CMP w14, #2)
         *   R4400: ((int64)va  >> 30) == -2  (ASR x14, x_va, #30; CMN x14, #2)
         */
        uint32 patch_miss;
        if (c->is_r3000) {
            emit32(j, 0x531E7C00u | (x_va << 5) | A64_X14); /* LSR w14, w_va, #30 */
            emit32(j, 0x7100081Fu | (A64_X14 << 5));        /* CMP w14, #2 */
            patch_miss = j->len;
            emit32(j, 0x54000000u | A64_COND_NE);
        } else {
            emit32(j, 0x935EFC00u | (x_va << 5) | A64_X14); /* ASR x14, x_va, #30 */
            emit32(j, 0xB100081Fu | (A64_X14 << 5));        /* CMN x14, #2 */
            patch_miss = j->len;
            emit32(j, 0x54000000u | A64_COND_NE);
        }
        /* pa = va & 0x1FFFFFFF (1 insn) */
        emit32(j, 0x92407000u | (x_va << 5) | x_pa);
        /* x13 = pa - ram_phys_base; if (pa < ram_phys_base || x13 + width > ram_size_bytes) bail */
        emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ram_phys_base));
        emit32(j, 0xEB000000u | (A64_X14 << 16) | (x_pa << 5) | A64_X13); /* SUBS x13, x_pa, x14 */
        emit_bail_bcond(j, A64_COND_CC, pc, executed);
        emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ram_size_bytes));
        emit_add_imm(j, A64_X15, A64_X13, width);
        emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_HI, pc, executed);
        /* hp = x28 + x13 */
        emit32(j, 0x8B000000u | (A64_X13 << 16) | (A64_X28 << 5) | x_hp);
        {
            uint32 patch_done = j->len;
            emit32(j, 0x14000000u);
            /* uTLB fallback for non-KSEG0/1 in kernel mode */
            patch_or(j, patch_miss, ((j->len - patch_miss) & 0x7FFFFu) << 5);
            {
                uint32 tbl_off = is_store ? (uint32)offsetof(MIPS_CPU, utlb_write)
                                          : (uint32)offsetof(MIPS_CPU, utlb_read);
                emit_add_imm(j, A64_X15, A64_X19, tbl_off);
                emit32(j, 0xD34C0000u | (MIPS_UTLB_UBFM_IMMS << 10) | (x_va << 5) | A64_X14);
                emit32(j, 0xD37BE800u | (A64_X14 << 5) | A64_X14);
                emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_X15);
                emit_ldr32_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, gen));
                emit_ldr32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, utlb_dgen));
                emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_UTLB_ENTRY, asid_ctx) >> 1) << 10) | (A64_X15 << 5) | A64_X13);
                emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_CPU, cur_ctx) >> 1) << 10) | (A64_X19 << 5) | A64_X14);
                emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                emit_mov_imm64(j, A64_X14, c->is_r3000 ? 0xFFFFF000ULL : ~0xFFFULL);
                if (c->is_r3000)
                    emit32(j, 0x0A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
                else
                    emit32(j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
                emit_ldr64_off(j, A64_X14, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, vpn_tag));
                emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, host_page));
                emit32(j, 0xF100001Fu | (A64_X13 << 5));
                emit_bail_bcond(j, A64_COND_EQ, pc, executed);
                emit32(j, 0x92402C00u | (x_va << 5) | A64_X14);
                emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_hp);
                emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, phys_page));
                emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_pa);
            }
            patch_or(j, patch_done, ((j->len - patch_done) & 0x3FFFFFFu));
        }
    } else {
        /* User/Supervisor mode: uTLB lookup (mapped writes exclude code pages) */
        uint32 tbl_off = is_store ? (uint32)offsetof(MIPS_CPU, utlb_write)
                                  : (uint32)offsetof(MIPS_CPU, utlb_read);
        emit_add_imm(j, A64_X15, A64_X19, tbl_off);
        emit32(j, 0xD34C0000u | (MIPS_UTLB_UBFM_IMMS << 10) | (x_va << 5) | A64_X14); /* UBFM x14, x_va, #12, #imms */
        emit32(j, 0xD37BE800u | (A64_X14 << 5) | A64_X14); /* LSL x14, x14, #5 */
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_X15);
        emit_ldr32_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, gen));
        emit_ldr32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, utlb_dgen));
        emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
        emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_UTLB_ENTRY, asid_ctx) >> 1) << 10) | (A64_X15 << 5) | A64_X13);
        emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_CPU, cur_ctx) >> 1) << 10) | (A64_X19 << 5) | A64_X14);
        emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
        emit_mov_imm64(j, A64_X14, c->is_r3000 ? 0xFFFFF000ULL : ~0xFFFULL);
        if (c->is_r3000)
            emit32(j, 0x0A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
        else
            emit32(j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
        emit_ldr64_off(j, A64_X14, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, vpn_tag));
        emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
        emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, host_page));
        emit32(j, 0xF100001Fu | (A64_X13 << 5));
        emit_bail_bcond(j, A64_COND_EQ, pc, executed);
        emit32(j, 0x92402C00u | (x_va << 5) | A64_X14);
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_hp);
        emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, phys_page));
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_pa);
    }

    if (is_store) {
        if (!j->has_store_mark) {
            /* Mark vCPU as having executed a store so idle parking never stalls real JIT loops */
            emit32(j, 0x52800020u | A64_X14); /* MOVZ w14, #1 */
            emit_str32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, idle_dirty));
            j->has_store_mark = TRUE;
        }

        /*
         * Safe SMC check before executing STR:
         * - Single-CPU mapped utlb_write excludes pages in jit_code_bitmap.
         * - KSEG0/1 kernel stores AND SMP (mips_ncpus > 1) stores always check
         *   jit_code_bitmap with atomic LDAR so remote compiled code pages are
         *   never silently overwritten via a sibling's cached utlb_write.
         */
        if (is_kseg_kern || mips_ncpus > 1u) {
            emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ram_phys_base));
            emit32(j, 0xEB000000u | (A64_X14 << 16) | (x_pa << 5) | A64_X13); /* SUBS x13, x_pa, x14 */
            {
                uint32 skip_bmp = j->len;
                emit32(j, 0x54000000u | A64_COND_CC); /* B.CC skip_bmp (non-RAM) */
                emit32(j, 0xD34CFC00u | (A64_X13 << 5) | A64_X13); /* LSR x13, x13, #12 */
                emit_mov_imm64(j, A64_X14, (t_uint64)JIT_BITMAP_PAGES);
                emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_CS, pc, executed);
                emit_mov_imm64(j, A64_X14, (t_uint64)(uintptr_t)jit_code_bitmap);
                emit32(j, 0xD346FC00u | (A64_X13 << 5) | A64_X15); /* LSR x15, x13, #6 */
                emit32(j, 0x8B000C00u | (A64_X15 << 16) | (A64_X14 << 5) | A64_X14); /* ADD x14, x14, x15, LSL #3 */
#if MIPS_HAS_PTHREAD
                if (mips_ncpus > 1u)
                    emit32(j, 0xC8DFFC00u | (A64_X14 << 5) | A64_X14); /* LDAR x14, [x14] */
                else
#endif
                    emit32(j, 0xF9400000u | (A64_X14 << 5) | A64_X14); /* LDR x14, [x14] */
                emit32(j, 0x9AC02400u | (A64_X13 << 16) | (A64_X14 << 5) | A64_X14); /* LSR x14, x14, x13 */
                emit32(j, 0xF240001Fu | (A64_X14 << 5)); /* TST x14, #1 */
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                patch_or(j, skip_bmp, ((j->len - skip_bmp) & 0x7FFFFu) << 5);
            }
        }

        /* Perform store from guest rt */
        {
            uint32 src = guest_read(j, rt, A64_X9);
#if defined(MIPS_BIG_ENDIAN)
            if (width == 2u) {
                emit32(j, 0x5AC00400u | (src << 5) | A64_X14);
                src = A64_X14;
            } else if (width == 4u) {
                emit32(j, 0x5AC00800u | (src << 5) | A64_X14);
                src = A64_X14;
            } else if (width == 8u) {
                emit32(j, 0xDAC00C00u | (src << 5) | A64_X14);
                src = A64_X14;
            }
#endif
            if (width == 1u)
                emit32(j, 0x39000000u | (x_hp << 5) | src);
            else if (width == 2u)
                emit32(j, 0x79000000u | (x_hp << 5) | src);
            else if (width == 4u)
                emit32(j, 0xB9000000u | (x_hp << 5) | src);
            else
                emit32(j, 0xF9000000u | (x_hp << 5) | src);
        }

        /* Post-store LL/SC invalidation: on SMP issue full StoreLoad barrier (DMB ISH)
           then check mips_ll_active_mask AFTER STR so concurrent LL/LLD cannot miss it. */
#if MIPS_HAS_PTHREAD
        if (mips_ncpus > 1u) {
            uint32 skip_llsc;
            emit32(j, 0xD5033BBFu); /* DMB ISH */
            emit_mov_imm64(j, A64_X14, (t_uint64)(uintptr_t)&mips_ll_active_mask);
            emit32(j, 0xF9400000u | (A64_X14 << 5) | A64_X14); /* LDR x14, [x14] */
            skip_llsc = j->len;
            emit32(j, 0xB4000000u | A64_X14); /* CBZ x14, skip_llsc */
            emit32(j, 0xA9BF7FEFu); /* STP x15, xzr, [sp, #-16]! */
            emit32(j, 0xAA0003E0u | (x_pa << 16) | A64_X0); /* MOV x0, x_pa */
            emit_mov_imm64(j, A64_X14, (t_uint64)(uintptr_t)&mips_llsc_clear_pa);
            emit32(j, 0xD63F0000u | (A64_X14 << 5)); /* BLR x14 */
            emit32(j, 0xA8C17FEFu); /* LDP x15, xzr, [sp], #16 */
            patch_or(j, skip_llsc, ((j->len - skip_llsc) & 0x7FFFFu) << 5);
        } else
#endif
        {
            /* Inline ll_bit clear if store 8-byte line (~7ULL) matches ll_addr */
            emit_ldr32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ll_bit));
            {
                uint32 skip_ll = j->len;
                uint32 skip_ll2;
                emit32(j, 0x34000000u | A64_X14); /* CBZ w14, skip_ll */
                emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ll_addr));
                emit32(j, 0xCA000000u | (x_pa << 16) | (A64_X14 << 5) | A64_X14); /* EOR x14, x14, x_pa */
                emit32(j, 0xD343FC00u | (A64_X14 << 5) | A64_X14); /* LSR x14, x14, #3 */
                skip_ll2 = j->len;
                emit32(j, 0xB5000000u | A64_X14); /* CBNZ x14, skip_ll */
                emit_str32_off(j, A64_XZR, A64_X19, (uint32)offsetof(MIPS_CPU, ll_bit));
                patch_or(j, skip_ll,  ((j->len - skip_ll)  & 0x7FFFFu) << 5);
                patch_or(j, skip_ll2, ((j->len - skip_ll2) & 0x7FFFFu) << 5);
            }
        }
    } else {
        /* Perform load into guest rt */
        uint32 dst = guest_write_reg(j, rt, A64_X9);
        if (rt != 0u) {
            if (width == 1u) {
                emit32(j, 0x39400000u | (x_hp << 5) | dst);
                if (is_signed)
                    emit32(j, 0x93401C00u | (dst << 5) | dst); /* SXTB Xd, Wn */
            } else if (width == 2u) {
                emit32(j, 0x79400000u | (x_hp << 5) | dst);
#if defined(MIPS_BIG_ENDIAN)
                emit32(j, 0x5AC00400u | (dst << 5) | dst);
#endif
                if (is_signed)
                    emit32(j, 0x93403C00u | (dst << 5) | dst); /* SXTH Xd, Wn */
            } else if (width == 4u) {
                emit32(j, 0xB9400000u | (x_hp << 5) | dst);
#if defined(MIPS_BIG_ENDIAN)
                emit32(j, 0x5AC00800u | (dst << 5) | dst);
#endif
                if (is_signed)
                    emit_sxtw(j, dst, dst);
            } else {
                emit32(j, 0xF9400000u | (x_hp << 5) | dst);
#if defined(MIPS_BIG_ENDIAN)
                emit32(j, 0xDAC00C00u | (dst << 5) | dst);
#endif
            }
            guest_commit(j, rt, dst);
        }
    }
}

static void emit_unaligned_mem_op(JIT_CTX *j, const MIPS_CPU *c, uint16 block_ctx,
                                  uint32 inst, t_uint64 pc, uint32 executed,
                                  t_bool is_store, t_bool is_left, t_bool is_kseg_kern)
{
    uint32 rs = MIPS_RS(inst);
    uint32 rt = MIPS_RT(inst);
    t_int64 simm = (t_int64)MIPS_SIMM(inst);
    uint32 base_reg = guest_read(j, rs, A64_X9);
    uint32 x_va_orig = A64_X10;
    uint32 x_va = A64_X10;
    uint32 x_hp = A64_X11;
    uint32 x_pa = A64_X12;
    (void)block_ctx;

    if (rs == 0u) {
        emit_mov_imm64(j, x_va_orig, (t_uint64)simm);
    } else if (simm >= 0 && simm <= 0xFFFu) {
        emit32(j, 0x91000000u | ((uint32)simm << 10) | (base_reg << 5) | x_va_orig);
    } else {
        emit_mov_imm64(j, A64_X14, (t_uint64)simm);
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (base_reg << 5) | x_va_orig);
    }

    /* Save lane byte offset into x9 (Wait: x9 is free throughout translation) */
    emit32(j, 0x92400400u | (x_va_orig << 5) | A64_X9); /* and x9, x10, #3 */
#if defined(MIPS_BIG_ENDIAN)
    emit32(j, 0x52000400u | (A64_X9 << 5) | A64_X9); /* eor w9, w9, #3 */
#endif
    /* Align va down to 4-byte boundary for word translation */
    emit32(j, 0x927EF400u | (x_va_orig << 5) | x_va); /* and x10, x10, #~3 */

    if (is_kseg_kern) {
        uint32 patch_miss;
        if (c->is_r3000) {
            emit32(j, 0x531E7C00u | (x_va << 5) | A64_X14); /* LSR w14, w_va, #30 */
            emit32(j, 0x7100081Fu | (A64_X14 << 5));        /* CMP w14, #2 */
            patch_miss = j->len;
            emit32(j, 0x54000000u | A64_COND_NE);
        } else {
            emit32(j, 0x935EFC00u | (x_va << 5) | A64_X14); /* ASR x14, x_va, #30 */
            emit32(j, 0xB100081Fu | (A64_X14 << 5));        /* CMN x14, #2 */
            patch_miss = j->len;
            emit32(j, 0x54000000u | A64_COND_NE);
        }
        emit32(j, 0x92407000u | (x_va << 5) | x_pa); /* AND x_pa, x_va, #0x1FFFFFFF */
        emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ram_phys_base));
        emit32(j, 0xEB000000u | (A64_X14 << 16) | (x_pa << 5) | A64_X13);
        emit_bail_bcond(j, A64_COND_CC, pc, executed);
        emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ram_size_bytes));
        emit_add_imm(j, A64_X15, A64_X13, 4u);
        emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_HI, pc, executed);
        emit32(j, 0x8B000000u | (A64_X13 << 16) | (A64_X28 << 5) | x_hp);
        {
            uint32 patch_done = j->len;
            emit32(j, 0x14000000u);
            patch_or(j, patch_miss, ((j->len - patch_miss) & 0x7FFFFu) << 5);
            {
                uint32 tbl_off = is_store ? (uint32)offsetof(MIPS_CPU, utlb_write)
                                          : (uint32)offsetof(MIPS_CPU, utlb_read);
                emit_add_imm(j, A64_X15, A64_X19, tbl_off);
                emit32(j, 0xD34C0000u | (MIPS_UTLB_UBFM_IMMS << 10) | (x_va << 5) | A64_X14);
                emit32(j, 0xD37BE800u | (A64_X14 << 5) | A64_X14);
                emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_X15);
                emit_ldr32_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, gen));
                emit_ldr32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, utlb_dgen));
                emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_UTLB_ENTRY, asid_ctx) >> 1) << 10) | (A64_X15 << 5) | A64_X13);
                emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_CPU, cur_ctx) >> 1) << 10) | (A64_X19 << 5) | A64_X14);
                emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                emit_mov_imm64(j, A64_X14, c->is_r3000 ? 0xFFFFF000ULL : ~0xFFFULL);
                if (c->is_r3000)
                    emit32(j, 0x0A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
                else
                    emit32(j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
                emit_ldr64_off(j, A64_X14, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, vpn_tag));
                emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, host_page));
                emit32(j, 0xF100001Fu | (A64_X13 << 5));
                emit_bail_bcond(j, A64_COND_EQ, pc, executed);
                emit32(j, 0x92402C00u | (x_va << 5) | A64_X14);
                emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_hp);
                emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, phys_page));
                emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_pa);
            }
            patch_or(j, patch_done, ((j->len - patch_done) & 0x3FFFFFFu));
        }
    } else {
        uint32 tbl_off = is_store ? (uint32)offsetof(MIPS_CPU, utlb_write)
                                  : (uint32)offsetof(MIPS_CPU, utlb_read);
        emit_add_imm(j, A64_X15, A64_X19, tbl_off);
        emit32(j, 0xD34C0000u | (MIPS_UTLB_UBFM_IMMS << 10) | (x_va << 5) | A64_X14);
        emit32(j, 0xD37BE800u | (A64_X14 << 5) | A64_X14);
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_X15);
        emit_ldr32_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, gen));
        emit_ldr32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, utlb_dgen));
        emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
        emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_UTLB_ENTRY, asid_ctx) >> 1) << 10) | (A64_X15 << 5) | A64_X13);
        emit32(j, 0x79400000u | (((uint32)offsetof(MIPS_CPU, cur_ctx) >> 1) << 10) | (A64_X19 << 5) | A64_X14);
        emit32(j, 0x6B000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
        emit_mov_imm64(j, A64_X14, c->is_r3000 ? 0xFFFFF000ULL : ~0xFFFULL);
        if (c->is_r3000)
            emit32(j, 0x0A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
        else
            emit32(j, 0x8A000000u | (A64_X14 << 16) | (x_va << 5) | A64_X13);
        emit_ldr64_off(j, A64_X14, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, vpn_tag));
        emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X13 << 5) | A64_XZR);
        emit_bail_bcond(j, A64_COND_NE, pc, executed);
        emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, host_page));
        emit32(j, 0xF100001Fu | (A64_X13 << 5));
        emit_bail_bcond(j, A64_COND_EQ, pc, executed);
        emit32(j, 0x92402C00u | (x_va << 5) | A64_X14);
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_hp);
        emit_ldr64_off(j, A64_X13, A64_X15, (uint32)offsetof(MIPS_UTLB_ENTRY, phys_page));
        emit32(j, 0x8B000000u | (A64_X14 << 16) | (A64_X13 << 5) | x_pa);
    }

    /* w13 = sh = lane * 8 in {0, 8, 16, 24} */
    emit32(j, 0x531D7000u | (A64_X9 << 5) | A64_X13); /* lsl w13, w9, #3 */
    /* w10 = *(uint32*)hp (byte-swapped on BE) */
    emit32(j, 0xB9400000u | (x_hp << 5) | A64_X10);
#if defined(MIPS_BIG_ENDIAN)
    emit32(j, 0x5AC00800u | (A64_X10 << 5) | A64_X10);
#endif

    if (!is_store) {
        if (rt == 0u)
            return;
        uint32 cur = guest_read(j, rt, A64_X14);
        uint32 dst = guest_write_reg(j, rt, A64_X9);
        if (is_left) {
            /* LWL: inv = 24 - sh; res = (mem << inv) | (cur & ((1 << inv) - 1)) */
            emit32(j, 0x52800300u | A64_X15); /* movz w15, #24 */
            emit32(j, 0x4B000000u | (A64_X13 << 16) | (A64_X15 << 5) | A64_X15); /* sub w15, w15, w13 */
            emit32(j, 0x1AC02000u | (A64_X15 << 16) | (A64_X10 << 5) | A64_X10); /* lsl w10, w10, w15 */
            emit32(j, 0x52800020u | A64_X13); /* movz w13, #1 */
            emit32(j, 0x1AC02000u | (A64_X15 << 16) | (A64_X13 << 5) | A64_X13); /* lsl w13, w13, w15 */
            emit32(j, 0x51000400u | (A64_X13 << 5) | A64_X13); /* sub w13, w13, #1 */
            emit32(j, 0x0A000000u | (A64_X13 << 16) | (cur << 5) | A64_X14); /* and w14, w_cur, w13 */
            emit32(j, 0x2A000000u | (A64_X14 << 16) | (A64_X10 << 5) | dst); /* orr w_dst, w10, w14 */
        } else {
            /* LWR: res = (sh == 0) ? mem : ((mem >> sh) | (cur & (~0u << (32 - sh)))) */
            uint32 skip_merge;
            emit32(j, 0x1AC02400u | (A64_X13 << 16) | (A64_X10 << 5) | A64_X10); /* lsr w10, w10, w13 */
            skip_merge = j->len;
            emit32(j, 0x34000000u | A64_X13); /* cbz w13, skip_merge */
            emit32(j, 0x52800400u | A64_X15); /* movz w15, #32 */
            emit32(j, 0x4B000000u | (A64_X13 << 16) | (A64_X15 << 5) | A64_X15); /* sub w15, w15, w13 */
            emit32(j, 0x12800000u | A64_X13); /* movn w13, #0 => 0xFFFFFFFF */
            emit32(j, 0x1AC02000u | (A64_X15 << 16) | (A64_X13 << 5) | A64_X13); /* lsl w13, w13, w15 */
            emit32(j, 0x0A000000u | (A64_X13 << 16) | (cur << 5) | A64_X14); /* and w14, w_cur, w13 */
            emit32(j, 0x2A000000u | (A64_X14 << 16) | (A64_X10 << 5) | A64_X10); /* orr w10, w10, w14 */
            patch_or(j, skip_merge, ((j->len - skip_merge) & 0x7FFFFu) << 5);
            emit32(j, 0x2A0003E0u | (A64_X10 << 16) | dst);
        }
        emit_sxtw(j, dst, dst);
        guest_commit(j, rt, dst);
    } else {
        if (!j->has_store_mark) {
            emit32(j, 0x52800020u | A64_X14); /* MOVZ w14, #1 */
            emit_str32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, idle_dirty));
            j->has_store_mark = TRUE;
        }
        /* Keep atomic LDAR SMC check on unmapped KSEG0/KSEG1 kernel stores and all SMP stores */
        if (is_kseg_kern || mips_ncpus > 1u) {
            emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ram_phys_base));
            emit32(j, 0xEB000000u | (A64_X14 << 16) | (x_pa << 5) | A64_X15);
            {
                uint32 skip_bmp = j->len;
                emit32(j, 0x54000000u | A64_COND_CC);
                emit32(j, 0xD34CFC00u | (A64_X15 << 5) | A64_X15);
                emit_mov_imm64(j, A64_X14, (t_uint64)JIT_BITMAP_PAGES);
                emit32(j, 0xEB000000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_XZR);
                emit_bail_bcond(j, A64_COND_CS, pc, executed);
                emit_mov_imm64(j, A64_X14, (t_uint64)(uintptr_t)jit_code_bitmap);
                emit32(j, 0xD346FC00u | (A64_X15 << 5) | A64_X9);
                emit32(j, 0x8B000C00u | (A64_X9 << 16) | (A64_X14 << 5) | A64_X14); /* ADD x14, x14, x9, LSL #3 */
#if MIPS_HAS_PTHREAD
                if (mips_ncpus > 1u)
                    emit32(j, 0xC8DFFC00u | (A64_X14 << 5) | A64_X14); /* LDAR x14, [x14] */
                else
#endif
                    emit32(j, 0xF9400000u | (A64_X14 << 5) | A64_X14); /* LDR x14, [x14] */
                emit32(j, 0x9AC02400u | (A64_X15 << 16) | (A64_X14 << 5) | A64_X14);
                emit32(j, 0xF240001Fu | (A64_X14 << 5));
                emit_bail_bcond(j, A64_COND_NE, pc, executed);
                patch_or(j, skip_bmp, ((j->len - skip_bmp) & 0x7FFFFu) << 5);
            }
        }
        {
            uint32 src = guest_read(j, rt, A64_X9);
            if (is_left) {
                /* SWL: mask = (sh == 24) ? ~0 : ((1 << (sh + 8)) - 1); res = (old & ~mask) | (src >> (24 - sh)) */
                uint32 p_have_mask;
                emit32(j, 0x12800000u | A64_X15); /* movn w15, #0 => ~0u */
                emit32(j, 0x7100601Fu | (A64_X13 << 5)); /* cmp w13, #24 */
                p_have_mask = j->len;
                emit32(j, 0x54000000u | A64_COND_EQ);
                emit32(j, 0x11002000u | (A64_X13 << 5) | A64_X14); /* add w14, w13, #8 */
                emit32(j, 0x52800020u | A64_X15); /* movz w15, #1 */
                emit32(j, 0x1AC02000u | (A64_X14 << 16) | (A64_X15 << 5) | A64_X15); /* lsl w15, w15, w14 */
                emit32(j, 0x51000400u | (A64_X15 << 5) | A64_X15); /* sub w15, w15, #1 */
                patch_or(j, p_have_mask, ((j->len - p_have_mask) & 0x7FFFFu) << 5);
                emit32(j, 0x0A200000u | (A64_X15 << 16) | (A64_X10 << 5) | A64_X10); /* bic w10, w10, w15 */
                emit32(j, 0x52800300u | A64_X14); /* movz w14, #24 */
                emit32(j, 0x4B000000u | (A64_X13 << 16) | (A64_X14 << 5) | A64_X14); /* sub w14, w14, w13 */
                emit32(j, 0x1AC02400u | (A64_X14 << 16) | (src << 5) | A64_X14); /* lsr w14, w_src, w14 */
                emit32(j, 0x2A000000u | (A64_X14 << 16) | (A64_X10 << 5) | A64_X10); /* orr w10, w10, w14 */
            } else {
                /* SWR: mask = ~0u << sh; res = (old & ~mask) | (src << sh) */
                emit32(j, 0x12800000u | A64_X15); /* movn w15, #0 */
                emit32(j, 0x1AC02000u | (A64_X13 << 16) | (A64_X15 << 5) | A64_X15); /* lsl w15, w15, w13 */
                emit32(j, 0x0A200000u | (A64_X15 << 16) | (A64_X10 << 5) | A64_X10); /* bic w10, w10, w15 */
                emit32(j, 0x1AC02000u | (A64_X13 << 16) | (src << 5) | A64_X14); /* lsl w14, w_src, w13 */
                emit32(j, 0x2A000000u | (A64_X14 << 16) | (A64_X10 << 5) | A64_X10); /* orr w10, w10, w14 */
            }
#if defined(MIPS_BIG_ENDIAN)
            emit32(j, 0x5AC00800u | (A64_X10 << 5) | A64_X10);
#endif
            emit32(j, 0xB9000000u | (x_hp << 5) | A64_X10);
        }
#if MIPS_HAS_PTHREAD
        if (mips_ncpus > 1u) {
            uint32 skip_llsc;
            emit32(j, 0xD5033BBFu); /* DMB ISH */
            emit_mov_imm64(j, A64_X14, (t_uint64)(uintptr_t)&mips_ll_active_mask);
            emit32(j, 0xF9400000u | (A64_X14 << 5) | A64_X14); /* LDR x14, [x14] */
            skip_llsc = j->len;
            emit32(j, 0xB4000000u | A64_X14); /* CBZ x14, skip_llsc */
            emit32(j, 0xA9BF7FEFu); /* STP x15, xzr, [sp, #-16]! */
            emit32(j, 0xAA0003E0u | (x_pa << 16) | A64_X0); /* MOV x0, x_pa */
            emit_mov_imm64(j, A64_X14, (t_uint64)(uintptr_t)&mips_llsc_clear_pa);
            emit32(j, 0xD63F0000u | (A64_X14 << 5)); /* BLR x14 */
            emit32(j, 0xA8C17FEFu); /* LDP x15, xzr, [sp], #16 */
            patch_or(j, skip_llsc, ((j->len - skip_llsc) & 0x7FFFFu) << 5);
        } else
#endif
        {
            /* Inline ll_bit clear if store 8-byte line (~7ULL) matches ll_addr */
            emit_ldr32_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ll_bit));
            {
                uint32 skip_ll = j->len, skip_ll2;
                emit32(j, 0x34000000u | A64_X14);
                emit_ldr64_off(j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, ll_addr));
                emit32(j, 0xCA000000u | (x_pa << 16) | (A64_X14 << 5) | A64_X14);
                emit32(j, 0xD343FC00u | (A64_X14 << 5) | A64_X14); /* LSR x14, x14, #3 */
                skip_ll2 = j->len;
                emit32(j, 0xB5000000u | A64_X14);
                emit_str32_off(j, A64_XZR, A64_X19, (uint32)offsetof(MIPS_CPU, ll_bit));
                patch_or(j, skip_ll,  ((j->len - skip_ll)  & 0x7FFFFu) << 5);
                patch_or(j, skip_ll2, ((j->len - skip_ll2) & 0x7FFFFu) << 5);
            }
        }
    }
}

static void emit_alu_insn(JIT_CTX *j, const MIPS_CPU *c, uint16 block_ctx,
                          uint32 inst, t_uint64 pc, uint32 executed)
{
    uint32 op = MIPS_OP(inst);
    uint32 rs = MIPS_RS(inst);
    uint32 rt = MIPS_RT(inst);
    uint32 rd = MIPS_RD(inst);
    uint32 sa = MIPS_SA(inst);
    uint32 fn = MIPS_FN(inst);
    t_int64 simm = (t_int64)MIPS_SIMM(inst);
    t_uint64 uimm = (t_uint64)MIPS_IMM(inst);

    switch (op) {
    case 0x00u: {
        uint32 s1, s2, d;
        switch (fn) {
        case 0x00u: /* SLL */
            if (rd == 0u) break;
            s2 = guest_read(j, rt, A64_X9);
            d = guest_write_reg(j, rd, A64_X9);
            if (sa == 0u) emit32(j, 0x2A0003E0u | (s2 << 16) | d);
            else emit32(j, 0x53000000u | (((32u - sa) & 31u) << 16) | ((31u - sa) << 10) | (s2 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x02u: /* SRL */
            if (rd == 0u) break;
            s2 = guest_read(j, rt, A64_X9);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x53007C00u | (sa << 16) | (s2 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x03u: /* SRA */
            if (rd == 0u) break;
            s2 = guest_read(j, rt, A64_X9);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x13007C00u | (sa << 16) | (s2 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x04u: /* SLLV */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x1AC02000u | (s1 << 16) | (s2 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x06u: /* SRLV */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x1AC02400u | (s1 << 16) | (s2 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x07u: /* SRAV */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x1AC02800u | (s1 << 16) | (s2 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x0Fu: /* SYNC */
            break;
        case 0x10u: /* MFHI */
            if (rd == 0u) break;
            d = guest_write_reg(j, rd, A64_X9);
            emit_ldr64_off(j, d, A64_X19, (uint32)offsetof(MIPS_CPU, hi));
            guest_commit(j, rd, d);
            break;
        case 0x12u: /* MFLO */
            if (rd == 0u) break;
            d = guest_write_reg(j, rd, A64_X9);
            emit_ldr64_off(j, d, A64_X19, (uint32)offsetof(MIPS_CPU, lo));
            guest_commit(j, rd, d);
            break;
        case 0x14u: /* DSLLV */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x9AC02000u | (s1 << 16) | (s2 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x16u: /* DSRLV */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x9AC02400u | (s1 << 16) | (s2 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x17u: /* DSRAV */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x9AC02800u | (s1 << 16) | (s2 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x18u: /* MULT */
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            emit32(j, 0x9B207C00u | (s2 << 16) | (s1 << 5) | A64_X11); /* smull x11, w_s1, w_s2 */
            emit_sxtw(j, A64_X12, A64_X11);
            emit_str64_off(j, A64_X12, A64_X19, (uint32)offsetof(MIPS_CPU, lo));
            emit32(j, 0x9360FC00u | (A64_X11 << 5) | A64_X13); /* asr x13, x11, #32 */
            emit_str64_off(j, A64_X13, A64_X19, (uint32)offsetof(MIPS_CPU, hi));
            break;
        case 0x19u: /* MULTU */
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            emit32(j, 0x9BA07C00u | (s2 << 16) | (s1 << 5) | A64_X11); /* umull x11, w_s1, w_s2 */
            emit_sxtw(j, A64_X12, A64_X11);
            emit_str64_off(j, A64_X12, A64_X19, (uint32)offsetof(MIPS_CPU, lo));
            emit32(j, 0x9360FC00u | (A64_X11 << 5) | A64_X13); /* asr x13, x11, #32 */
            emit_str64_off(j, A64_X13, A64_X19, (uint32)offsetof(MIPS_CPU, hi));
            break;
        case 0x20u: /* ADD */
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            emit32(j, 0x2B000000u | (s2 << 16) | (s1 << 5) | A64_X11);
            emit_bail_bcond(j, A64_COND_VS, pc, executed);
            if (rd != 0u) {
                d = guest_write_reg(j, rd, A64_X11);
                emit_sxtw(j, d, A64_X11);
                guest_commit(j, rd, d);
            }
            break;
        case 0x21u: /* ADDU */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x0B000000u | (s2 << 16) | (s1 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x22u: /* SUB */
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            emit32(j, 0x6B000000u | (s2 << 16) | (s1 << 5) | A64_X11);
            emit_bail_bcond(j, A64_COND_VS, pc, executed);
            if (rd != 0u) {
                d = guest_write_reg(j, rd, A64_X11);
                emit_sxtw(j, d, A64_X11);
                guest_commit(j, rd, d);
            }
            break;
        case 0x23u: /* SUBU */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x4B000000u | (s2 << 16) | (s1 << 5) | d);
            emit_sxtw(j, d, d);
            guest_commit(j, rd, d);
            break;
        case 0x24u: /* AND */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x8A000000u | (s2 << 16) | (s1 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x25u: /* OR */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0xAA000000u | (s2 << 16) | (s1 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x26u: /* XOR */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0xCA000000u | (s2 << 16) | (s1 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x27u: /* NOR */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0xAA000000u | (s2 << 16) | (s1 << 5) | d);
            emit32(j, 0xAA2003E0u | (d << 16) | d); /* MVN Xd, Xd */
            guest_commit(j, rd, d);
            break;
        case 0x2Au: /* SLT */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR);
            emit32(j, 0x9A9F07E0u | ((A64_COND_LT ^ 1u) << 12) | d);
            guest_commit(j, rd, d);
            break;
        case 0x2Bu: /* SLTU */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR);
            emit32(j, 0x9A9F07E0u | ((A64_COND_CC ^ 1u) << 12) | d);
            guest_commit(j, rd, d);
            break;
        case 0x2Du: /* DADDU */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x8B000000u | (s2 << 16) | (s1 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x2Fu: /* DSUBU */
            if (rd == 0u) break;
            s1 = guest_read(j, rs, A64_X9);
            s2 = guest_read(j, rt, A64_X10);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0xCB000000u | (s2 << 16) | (s1 << 5) | d);
            guest_commit(j, rd, d);
            break;
        case 0x38u: case 0x3Cu: { /* DSLL, DSLL32 */
            uint32 sh = sa + ((fn == 0x3Cu) ? 32u : 0u);
            if (rd == 0u) break;
            s2 = guest_read(j, rt, A64_X9);
            d = guest_write_reg(j, rd, A64_X9);
            if (sh == 0u) emit32(j, 0xAA0003E0u | (s2 << 16) | d);
            else emit32(j, 0xD3400000u | (((64u - sh) & 63u) << 16) | ((63u - sh) << 10) | (s2 << 5) | d);
            guest_commit(j, rd, d);
            break;
        }
        case 0x3Au: case 0x3Eu: { /* DSRL, DSRL32 */
            uint32 sh = sa + ((fn == 0x3Eu) ? 32u : 0u);
            if (rd == 0u) break;
            s2 = guest_read(j, rt, A64_X9);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0xD340FC00u | (sh << 16) | (s2 << 5) | d);
            guest_commit(j, rd, d);
            break;
        }
        case 0x3Bu: case 0x3Fu: { /* DSRA, DSRA32 */
            uint32 sh = sa + ((fn == 0x3Fu) ? 32u : 0u);
            if (rd == 0u) break;
            s2 = guest_read(j, rt, A64_X9);
            d = guest_write_reg(j, rd, A64_X9);
            emit32(j, 0x9340FC00u | (sh << 16) | (s2 << 5) | d);
            guest_commit(j, rd, d);
            break;
        }
        default:
            break;
        }
        break;
    }
    case 0x08u: { /* ADDI */
        uint32 s1 = guest_read(j, rs, A64_X9);
        emit_mov_imm64(j, A64_X10, (t_uint64)simm);
        emit32(j, 0x2B000000u | (A64_X10 << 16) | (s1 << 5) | A64_X11);
        emit_bail_bcond(j, A64_COND_VS, pc, executed);
        if (rt != 0u) {
            uint32 d = guest_write_reg(j, rt, A64_X11);
            emit_sxtw(j, d, A64_X11);
            guest_commit(j, rt, d);
        }
        break;
    }
    case 0x09u: { /* ADDIU */
        if (rt == 0u) break;
        uint32 s1 = guest_read(j, rs, A64_X9);
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, A64_X10, (t_uint64)simm);
        emit32(j, 0x0B000000u | (A64_X10 << 16) | (s1 << 5) | d);
        emit_sxtw(j, d, d);
        guest_commit(j, rt, d);
        break;
    }
    case 0x0Au: { /* SLTI */
        if (rt == 0u) break;
        uint32 s1 = guest_read(j, rs, A64_X9);
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, A64_X10, (t_uint64)simm);
        emit32(j, 0xEB000000u | (A64_X10 << 16) | (s1 << 5) | A64_XZR);
        emit32(j, 0x9A9F07E0u | ((A64_COND_LT ^ 1u) << 12) | d);
        guest_commit(j, rt, d);
        break;
    }
    case 0x0Bu: { /* SLTIU */
        if (rt == 0u) break;
        uint32 s1 = guest_read(j, rs, A64_X9);
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, A64_X10, (t_uint64)simm);
        emit32(j, 0xEB000000u | (A64_X10 << 16) | (s1 << 5) | A64_XZR);
        emit32(j, 0x9A9F07E0u | ((A64_COND_CC ^ 1u) << 12) | d);
        guest_commit(j, rt, d);
        break;
    }
    case 0x0Cu: { /* ANDI */
        if (rt == 0u) break;
        uint32 s1 = guest_read(j, rs, A64_X9);
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, A64_X10, uimm);
        emit32(j, 0x8A000000u | (A64_X10 << 16) | (s1 << 5) | d);
        guest_commit(j, rt, d);
        break;
    }
    case 0x0Du: { /* ORI */
        if (rt == 0u) break;
        uint32 s1 = guest_read(j, rs, A64_X9);
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, A64_X10, uimm);
        emit32(j, 0xAA000000u | (A64_X10 << 16) | (s1 << 5) | d);
        guest_commit(j, rt, d);
        break;
    }
    case 0x0Eu: { /* XORI */
        if (rt == 0u) break;
        uint32 s1 = guest_read(j, rs, A64_X9);
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, A64_X10, uimm);
        emit32(j, 0xCA000000u | (A64_X10 << 16) | (s1 << 5) | d);
        guest_commit(j, rt, d);
        break;
    }
    case 0x0Fu: { /* LUI */
        if (rt == 0u) break;
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, d, SEXT32((uint32)uimm << 16));
        guest_commit(j, rt, d);
        break;
    }
    case 0x19u: { /* DADDIU */
        if (rt == 0u) break;
        uint32 s1 = guest_read(j, rs, A64_X9);
        uint32 d = guest_write_reg(j, rt, A64_X9);
        emit_mov_imm64(j, A64_X10, (t_uint64)simm);
        emit32(j, 0x8B000000u | (A64_X10 << 16) | (s1 << 5) | d);
        guest_commit(j, rt, d);
        break;
    }
    case 0x20u: emit_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, 1u, TRUE,  c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x21u: emit_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, 2u, TRUE,  c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x22u: emit_unaligned_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, TRUE,  c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x23u: emit_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, 4u, TRUE,  c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x24u: emit_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, 1u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x25u: emit_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, 2u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x26u: emit_unaligned_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x27u: emit_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, 4u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x37u: emit_mem_op(j, c, block_ctx, inst, pc, executed, FALSE, 8u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x28u: emit_mem_op(j, c, block_ctx, inst, pc, executed, TRUE,  1u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x29u: emit_mem_op(j, c, block_ctx, inst, pc, executed, TRUE,  2u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x2Au: emit_unaligned_mem_op(j, c, block_ctx, inst, pc, executed, TRUE,  TRUE,  c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x2Bu: emit_mem_op(j, c, block_ctx, inst, pc, executed, TRUE,  4u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x2Eu: emit_unaligned_mem_op(j, c, block_ctx, inst, pc, executed, TRUE,  FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    case 0x3Fu: emit_mem_op(j, c, block_ctx, inst, pc, executed, TRUE,  8u, FALSE, c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0) : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) || ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u)); break;
    default:
        break;
    }
}

/* --- Basic-Block Compiler --- */

static inline uint32 read_guest_inst(const uint8 *hpage, uint32 off)
{
#if defined(MIPS_BIG_ENDIAN)
    return ((uint32)hpage[off] << 24) | ((uint32)hpage[off + 1u] << 16) |
           ((uint32)hpage[off + 2u] << 8) | (uint32)hpage[off + 3u];
#else
    uint32 v;
    memcpy(&v, hpage + off, 4);
    return v;
#endif
}

static jit_block_fn compile_block(MIPS_CPU *c, MIPS_JIT_STATE *js, uint16 block_ctx,
                                  t_uint64 start_pc, const uint8 *hpage, t_uint64 ppage,
                                  void **inner_fn_out)
{
    uint32 insns[MIPS_JIT_MAX_INSNS];
    uint32 count = 0;
    t_bool has_branch = FALSE;
    uint32 branch_inst = 0;
    uint32 delay_inst = 0;
    t_bool has_mem = FALSE;
    uint32 off = (uint32)(start_pc & 0xFFFu);
    uint32 gpr_uses[32];
    t_bool is_kseg_kern = c->is_r3000 ? ((c->cp0[CP0_STATUS] & ST_R3K_KUC) == 0)
                                      : ((c->cp0[CP0_STATUS] & (ST_EXL | ST_ERL)) ||
                                         ((c->cp0[CP0_STATUS] >> ST_KSU_SHIFT) & 3u) == 0u);
    uint32 inner_entry_idx, loop_entry_idx;
    JIT_CTX j;

    if (js == NULL || js->arena == NULL)
        return NULL;
    jit_set_ram_base(c->ram_phys_base);
    if (js->arena_used + 8192u > MIPS_JIT_CODE_SIZE) {
        js->stat_arena_resets++;
#if MIPS_HAS_PTHREAD
        pthread_mutex_lock(&js->lock);
        jit_reset_state_locked(js);
        pthread_mutex_unlock(&js->lock);
#else
        jit_reset_state_locked(js);
#endif
        if (js->arena_used + 8192u > MIPS_JIT_CODE_SIZE)
            return NULL;
    }

    memset(gpr_uses, 0, sizeof(gpr_uses));

    /* Set jit_code_bitmap BEFORE reading guest instructions so any concurrent
       DMA or sibling-vCPU store cannot race past SMC invalidation. */
    if (ppage >= c->ram_phys_base) {
        t_uint64 pg = (ppage - c->ram_phys_base) >> 12;
        if (pg < JIT_BITMAP_PAGES) {
            t_uint64 mask = 1ULL << (pg & 63u);
            if ((jit_bmp_or_rel((uint32)(pg >> 6), mask) & mask) == 0ULL)
                mips_utlb_evict_phys_write(c, ppage);
#if MIPS_HAS_PTHREAD
            if (mips_ncpus > 1u)
                atomic_thread_fence(memory_order_seq_cst);
#endif
        }
    }

    while (count < MIPS_JIT_MAX_INSNS && off <= 0xFFCu) {
        uint32 inst = read_guest_inst(hpage, off);
        if (is_branch_or_jump(inst, c->is_r3000)) {
            if (off + 4u <= 0xFFCu && count + 2u <= MIPS_JIT_MAX_INSNS) {
                uint32 dinst = read_guest_inst(hpage, off + 4u);
                if (is_simple_alu(dinst)) {
                    has_branch = TRUE;
                    branch_inst = inst;
                    delay_inst = dinst;
                    insns[count++] = inst;
                    insns[count++] = dinst;
                    count_gpr_uses(inst, gpr_uses);
                    count_gpr_uses(dinst, gpr_uses);
                }
            }
            break;
        }
        if (!is_supported_insn(inst, &has_mem))
            break;
        insns[count++] = inst;
        count_gpr_uses(inst, gpr_uses);
        off += 4u;
    }
    (void)has_mem;

    if (count < 2u)
        return NULL;

    memset(&j, 0, sizeof(j));
    j.buf = (uint32 *)(js->arena_rw + js->arena_used);
    j.rx_buf = (uint32 *)(js->arena + js->arena_used);
    j.cap = 2048u;
    for (uint32 r = 0; r < 32u; r++)
        j.gpr_map[r] = -1;

    /* Map up to 6 hottest guest GPRs (1..31) to x20..x25 (x26=budget, x27=insns, x28=ram_base) */
    for (uint32 slot = 0; slot < JIT_MAX_HOT_GPRS; slot++) {
        uint32 best_r = 0;
        uint32 best_cnt = 0;
        for (uint32 r = 1u; r < 32u; r++) {
            if (j.gpr_map[r] < 0 && gpr_uses[r] > best_cnt) {
                best_cnt = gpr_uses[r];
                best_r = r;
            }
        }
        if (best_r == 0u)
            break;
        j.gpr_map[best_r] = (int8)(20u + slot);
        j.mapped_mask |= (1u << best_r);
    }

    jit_write_begin(js, j.rx_buf, 8192u);

    /* Outer prologue: stp x29, x30, [sp, #-96]!; save x19..x28; init x19=c, w26=budget, w27=0, x28=ram_host_base */
    emit32(&j, 0xA9BA7BFDu); /* stp x29, x30, [sp, #-96]! */
    emit32(&j, 0xA90153F3u); /* stp x19, x20, [sp, #16] */
    emit32(&j, 0xA9025BF5u); /* stp x21, x22, [sp, #32] */
    emit32(&j, 0xA90363F7u); /* stp x23, x24, [sp, #48] */
    emit32(&j, 0xA9046BF9u); /* stp x25, x26, [sp, #64] */
    emit32(&j, 0xA90573FBu); /* stp x27, x28, [sp, #80] */
    emit32(&j, 0xAA0003F3u); /* mov x19, x0 */
    emit32(&j, 0x2A0103FAu); /* mov w26, w1 */
    emit32(&j, 0x2A1F03FBu); /* mov w27, wzr */
    emit_ldr64_off(&j, A64_X28, A64_X19, (uint32)offsetof(MIPS_CPU, ram_host_base));

    /* Inner entry point for direct block chaining (x19, w26, w27, x28 already live) */
    inner_entry_idx = j.len;

    for (uint32 r = 1u; r < 32u; r++) {
        if (j.gpr_map[r] >= 0) {
            emit_ldr64_off(&j, (uint32)j.gpr_map[r], A64_X19,
                           (uint32)offsetof(MIPS_CPU, gpr[0]) + r * 8u);
        }
    }

    /* Post-load loop entry for tight self-loops (all 6 mapped GPRs already live in x20..x25) */
    loop_entry_idx = j.len;

    uint32 body_count = has_branch ? (count - 2u) : count;
    for (uint32 i = 0; i < body_count; i++) {
        emit_alu_insn(&j, c, block_ctx, insns[i], start_pc + (t_uint64)i * 4ULL, i);
        if (j.overflow)
            break;
    }

    if (j.overflow) {
        jit_write_end(js, j.rx_buf, 8192u);
        return NULL;
    }

    if (!has_branch) {
        t_uint64 fall_pc = start_pc + (t_uint64)count * 4ULL;
        emit32(&j, 0x51000000u | ((count & 0xFFFu) << 10) | (A64_X26 << 5) | A64_X26); /* sub w26, w26, #count */
        emit32(&j, 0x11000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27); /* add w27, w27, #count */
        emit_chain_to_target(&j, c, js, block_ctx, start_pc, ppage, fall_pc, loop_entry_idx, j.written_mask, is_kseg_kern);
    } else {
        t_uint64 bpc = start_pc + (t_uint64)body_count * 4ULL;
        t_uint64 fall_pc = bpc + 8ULL;
        t_uint64 target_pc = bpc + 4ULL + ((t_uint64)MIPS_SIMM(branch_inst) << 2);
        uint32 op = MIPS_OP(branch_inst);
        uint32 rs = MIPS_RS(branch_inst);
        uint32 rt = MIPS_RT(branch_inst);
        uint32 rd = MIPS_RD(branch_inst);
        uint32 fn = MIPS_FN(branch_inst);
        t_bool is_reg_jump = (op == 0x00u && (fn == 0x08u || fn == 0x09u));
        t_bool is_uncond_j = (op == 0x02u || op == 0x03u);

        if (is_reg_jump) {
            uint32 s1 = guest_read(&j, rs, A64_X15);
            if (s1 != A64_X15)
                emit32(&j, 0xAA0003E0u | (s1 << 16) | A64_X15); /* mov x15, s1 */
            if (fn == 0x09u && rd != 0u) { /* JALR */
                uint32 d = guest_write_reg(&j, rd, A64_X9);
                emit_mov_imm64(&j, d, fall_pc);
                guest_commit(&j, rd, d);
            }
            emit_alu_insn(&j, c, block_ctx, delay_inst, bpc + 4ULL, body_count + 1u);
            emit_writeback_dirty(&j, j.written_mask);
            emit32(&j, 0x51000000u | ((count & 0xFFFu) << 10) | (A64_X26 << 5) | A64_X26);
            emit32(&j, 0x11000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27);
            /* Dynamic trampoline chaining for JR/JALR */
            emit32(&j, 0xAA0003E0u | (A64_X15 << 16) | A64_X14); /* mov x14, x15 */
            emit32(&j, 0x52800000u | (((uint32)block_ctx & 0xFFFFu) << 5) | A64_X12); /* movz w12, #block_ctx */
            {
                uint32 *dyn_rx = (uint32 *)(js->arena + js->tramp_dyn_off);
                int32 diff = (int32)(dyn_rx - (j.rx_buf + j.len));
                emit32(&j, 0x14000000u | ((uint32)diff & 0x3FFFFFFu));
            }
        } else if (is_uncond_j) {
            t_uint64 jtarget = ((bpc + 4ULL) & 0xFFFFFFFFF0000000ULL) | ((t_uint64)(branch_inst & 0x03FFFFFFu) << 2);
            if (op == 0x03u) { /* JAL */
                uint32 d = guest_write_reg(&j, 31u, A64_X9);
                emit_mov_imm64(&j, d, fall_pc);
                guest_commit(&j, 31u, d);
            }
            emit_alu_insn(&j, c, block_ctx, delay_inst, bpc + 4ULL, body_count + 1u);
            emit32(&j, 0x51000000u | ((count & 0xFFFu) << 10) | (A64_X26 << 5) | A64_X26);
            emit32(&j, 0x11000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27);
            emit_chain_to_target(&j, c, js, block_ctx, start_pc, ppage, jtarget, loop_entry_idx, j.written_mask, is_kseg_kern);
        } else {
            /* Conditional branch (normal or Branch-Likely): evaluate condition into x15 BEFORE delay slot */
            t_bool is_likely = (op >= 0x14u && op <= 0x17u) ||
                               (op == 0x01u && (rt == 0x02u || rt == 0x03u || rt == 0x12u || rt == 0x13u));
            t_bool is_link = (op == 0x01u && (rt == 0x10u || rt == 0x11u || rt == 0x12u || rt == 0x13u));
            uint32 s1 = guest_read(&j, rs, A64_X9);
            uint32 s2 = (op == 0x04u || op == 0x05u || op == 0x14u || op == 0x15u)
                        ? guest_read(&j, rt, A64_X10) : A64_XZR;
            uint32 cond = A64_COND_EQ;
            uint32 patch_fall;
            if (op == 0x04u || op == 0x14u) cond = A64_COND_EQ;      /* BEQ / BEQL */
            else if (op == 0x05u || op == 0x15u) cond = A64_COND_NE; /* BNE / BNEL */
            else if (op == 0x06u || op == 0x16u) cond = A64_COND_LE; /* BLEZ / BLEZL */
            else if (op == 0x07u || op == 0x17u) cond = A64_COND_GT; /* BGTZ / BGTZL */
            else if (op == 0x01u && (rt == 0x00u || rt == 0x02u || rt == 0x10u || rt == 0x12u))
                cond = A64_COND_LT; /* BLTZ / BLTZL / BLTZAL / BLTZALL */
            else
                cond = A64_COND_GE; /* BGEZ / BGEZL / BGEZAL / BGEZALL */

            emit32(&j, 0xEB000000u | (s2 << 16) | (s1 << 5) | A64_XZR); /* CMP s1, s2 */
            emit32(&j, 0x9A9F07E0u | ((cond ^ 1u) << 12) | A64_X15);    /* CSET x15, cond */

            if (is_link) { /* BLTZAL / BGEZAL / BLTZALL / BGEZALL */
                uint32 d = guest_write_reg(&j, 31u, A64_X9);
                emit_mov_imm64(&j, d, fall_pc);
                guest_commit(&j, 31u, d);
            }
            if (is_likely) {
                /* Branch-Likely: nullify (skip) delay slot on not-taken path.
                   Pass full j.written_mask on not-taken exit as well: if this block
                   is a tight self-loop (target_pc == start_pc), earlier taken
                   iterations updated delay-slot registers in x20..x25 without
                   spilling until the loop finally exits via fall_pc. */
                patch_fall = j.len;
                emit32(&j, 0xB4000000u | A64_X15); /* cbz x15, fall_path */
                /* Taken path: execute delay slot, charge count, chain to target_pc */
                emit_alu_insn(&j, c, block_ctx, delay_inst, bpc + 4ULL, body_count + 1u);
                emit32(&j, 0x51000000u | ((count & 0xFFFu) << 10) | (A64_X26 << 5) | A64_X26);
                emit32(&j, 0x11000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27);
                emit_chain_to_target(&j, c, js, block_ctx, start_pc, ppage, target_pc, loop_entry_idx, j.written_mask, is_kseg_kern);
                /* Not-taken path: delay slot skipped, charge count, chain to fall_pc */
                patch_or(&j, patch_fall, ((j.len - patch_fall) & 0x7FFFFu) << 5);
                emit32(&j, 0x51000000u | ((count & 0xFFFu) << 10) | (A64_X26 << 5) | A64_X26);
                emit32(&j, 0x11000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27);
                emit_chain_to_target(&j, c, js, block_ctx, start_pc, ppage, fall_pc, loop_entry_idx, j.written_mask, is_kseg_kern);
            } else {
                emit_alu_insn(&j, c, block_ctx, delay_inst, bpc + 4ULL, body_count + 1u);
                emit32(&j, 0x51000000u | ((count & 0xFFFu) << 10) | (A64_X26 << 5) | A64_X26);
                emit32(&j, 0x11000000u | ((count & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X27);
                patch_fall = j.len;
                emit32(&j, 0xB4000000u | A64_X15); /* cbz x15, fall_path */
                emit_chain_to_target(&j, c, js, block_ctx, start_pc, ppage, target_pc, loop_entry_idx, j.written_mask, is_kseg_kern);
                patch_or(&j, patch_fall, ((j.len - patch_fall) & 0x7FFFFu) << 5);
                emit_chain_to_target(&j, c, js, block_ctx, start_pc, ppage, fall_pc, loop_entry_idx, j.written_mask, is_kseg_kern);
            }
        }
    }

    /* Emit deduplicated bailout stubs -> shared epilogue */
    if (!j.overflow && j.bail_count > 0u) {
        uint32 stub_addrs[256];
        uint32 stub_count = 0;
        uint32 epilogue_patch[256];
        for (uint32 b = 0; b < j.bail_count; b++) {
            uint32 s;
            for (s = 0; s < stub_count; s++) {
                if (j.bail_pcs[s] == j.bail_pcs[b] && j.bail_insns[s] == j.bail_insns[b])
                    break;
            }
            if (s == stub_count) {
                stub_addrs[stub_count] = j.len;
                j.bail_pcs[stub_count] = j.bail_pcs[b];
                j.bail_insns[stub_count] = j.bail_insns[b];
                emit_mov_imm64(&j, A64_X14, j.bail_pcs[stub_count]);
                emit_str64_off(&j, A64_X14, A64_X19, (uint32)offsetof(MIPS_CPU, pc));
                emit32(&j, 0x11000000u | ((j.bail_insns[stub_count] & 0xFFFu) << 10) | (A64_X27 << 5) | A64_X0);
                epilogue_patch[stub_count] = j.len;
                emit32(&j, 0x14000000u);
                stub_count++;
            }
            {
                uint32 patch = j.bail_patches[b];
                if (patch < j.cap) {
                    uint32 op_word = j.buf[patch];
                    int32 diff = (int32)(stub_addrs[s] - patch);
                    if ((op_word & 0xFF000000u) == 0x54000000u)
                        j.buf[patch] = (op_word & 0xFF00001Fu) | (((uint32)diff & 0x7FFFFu) << 5);
                    else
                        j.buf[patch] = (op_word & 0xFC000000u) | ((uint32)diff & 0x3FFFFFFu);
                } else {
                    j.overflow = TRUE;
                }
            }
        }
        {
            uint32 shared_ep = j.len;
            for (uint32 s = 0; s < stub_count; s++) {
                uint32 p = epilogue_patch[s];
                patch_or(&j, p, ((shared_ep - p) & 0x3FFFFFFu));
            }
            emit_writeback_dirty(&j, j.mapped_mask);
            emit_epilogue_restore_ret(&j);
        }
    }

    if (j.overflow) {
        jit_write_end(js, j.rx_buf, 8192u);
        return NULL;
    }

    {
        uint32 bytes = (j.len * 4u + 15u) & ~15u;
        jit_write_end(js, j.rx_buf, bytes);
        js->arena_used += bytes;
        js->stat_compiled++;
        if (inner_fn_out != NULL)
            *inner_fn_out = (void *)(j.rx_buf + inner_entry_idx);
        return (jit_block_fn)(void *)j.rx_buf;
    }
}

static t_bool resolve_ifetch_ppage(const MIPS_CPU *c, t_uint64 pc, t_uint64 vpage,
                                   t_uint64 *ppage_out, const uint8 **hpage_out)
{
    uint32 st = (uint32)c->cp0[CP0_STATUS];
    if (c->is_r3000) {
        uint32 va32 = (uint32)pc;
        if ((st & ST_R3K_KUC) == 0 && va32 >= 0x80000000u && va32 < 0xC0000000u) {
            t_uint64 pp = (t_uint64)(va32 & 0x1FFFF000u);
            if (c->ram_host_base != NULL && pp >= c->ram_phys_base &&
                (pp - c->ram_phys_base) + 0x1000ULL <= (t_uint64)c->ram_size_bytes) {
                *ppage_out = pp;
                *hpage_out = c->ram_host_base + (pp - c->ram_phys_base);
                return TRUE;
            }
            return FALSE;
        }
    } else if (((st & (ST_EXL | ST_ERL)) || ((st & ST_KSU_MASK) == 0)) &&
               ((pc >> 30) == 0x3FFFFFFFEULL)) {
        t_uint64 pp = (pc & 0x1FFFFFFFULL) & ~0xFFFULL;
        if (c->ram_host_base != NULL && pp >= c->ram_phys_base &&
            (pp - c->ram_phys_base) + 0x1000ULL <= (t_uint64)c->ram_size_bytes) {
            *ppage_out = pp;
            *hpage_out = c->ram_host_base + (pp - c->ram_phys_base);
            return TRUE;
        }
        return FALSE;
    }
    if (c->ifetch_page.valid && c->ifetch_page.gen == c->utlb_igen &&
        c->ifetch_page.asid_ctx == c->cur_ctx && c->ifetch_page.vpage_base == vpage) {
        *ppage_out = c->ifetch_page.ppage_base;
        *hpage_out = c->ifetch_page.host_page;
        return TRUE;
    }
    {
        uint32 uidx = (uint32)((vpage >> 12) & MIPS_UTLB_MASK);
        const MIPS_UTLB_ENTRY *e = &c->utlb_ifetch[uidx];
        if (e->gen == c->utlb_igen && e->vpn_tag == vpage &&
            e->asid_ctx == c->cur_ctx && e->host_page != NULL) {
            *ppage_out = e->phys_page;
            *hpage_out = e->host_page;
            return TRUE;
        }
    }
    return FALSE;
}

uint32 mips_jit_exec(MIPS_CPU *c, uint16 mode_ctx, uint32 budget)
{
    MIPS_JIT_STATE *js = c->jit;
    t_uint64 pc = c->pc;
    t_uint64 vpage = c->is_r3000 ? (t_uint64)((uint32)pc & 0xFFFFF000u) : (pc & ~0xFFFULL);
    t_uint64 ppage = 0;
    const uint8 *hpage = NULL;
    uint32 set_idx = (uint32)((pc >> 2) & (MIPS_JIT_CACHE_SETS - 1u));
    MIPS_JIT_SLOT *set;
    MIPS_JIT_SLOT *slot = NULL;
    uint32 w;

    if (js == NULL) {
        js = jit_alloc_cpu(c);
        if (js == NULL)
            return 0u;
    }
    jit_drain_mailbox(c, js);
    set = &js->cache[set_idx * MIPS_JIT_CACHE_WAYS];

    if (pc & 3ULL)
        return 0u;

    if (!resolve_ifetch_ppage(c, pc, vpage, &ppage, &hpage))
        return 0u;

    /* 2-way physical-page + mode_ctx lookup (ASID-independent: shares KSEG & libs) */
    for (w = 0u; w < MIPS_JIT_CACHE_WAYS; w++) {
        MIPS_JIT_SLOT *s = &set[w];
        if (s->fn != NULL && s->gen == js->gen &&
            s->start_pc == pc && s->ppage == ppage && s->asid_ctx == mode_ctx) {
            uint32 n = s->fn(c, budget);
            if (s->hits < 0xFFFFu)
                s->hits++;
            if (n > 0u) {
                js->stat_exec++;
                js->stat_insns += n;
            }
            return n;
        }
    }

    for (w = 0u; w < MIPS_JIT_CACHE_WAYS; w++) {
        MIPS_JIT_SLOT *s = &set[w];
        if (s->gen == js->gen && s->start_pc == pc &&
            s->ppage == ppage && s->asid_ctx == mode_ctx) {
            slot = s;
            break;
        }
    }

    if (slot != NULL) {
        if (slot->hits < MIPS_JIT_HOT_THRESH) {
            slot->hits++;
            return 0u;
        }
    } else {
        /* Pick victim: prefer stale/invalid slot, else lowest hit count */
        uint32 victim = 0u;
        for (w = 0u; w < MIPS_JIT_CACHE_WAYS; w++) {
            if (set[w].gen != js->gen || (set[w].fn == NULL && set[w].hits == 0u)) {
                victim = w;
                break;
            }
            if (w > 0u && set[w].hits < set[victim].hits)
                victim = w;
        }
        slot = &set[victim];
        slot->start_pc = pc;
        slot->vpage = vpage;
        slot->ppage = ppage;
        slot->asid_ctx = mode_ctx;
        slot->gen = js->gen;
        slot->hits = 1u;
        slot->fn = NULL;
        slot->inner_fn = NULL;
        return 0u;
    }

    if (c->ram_host_base == NULL || ppage < c->ram_phys_base ||
        (ppage - c->ram_phys_base) + 0x1000ULL > (t_uint64)c->ram_size_bytes) {
        return 0u;
    }
    {
        void *inner_fn = NULL;
        jit_block_fn fn = compile_block(c, js, mode_ctx, pc, hpage, ppage, &inner_fn);
        if (fn != NULL) {
            /* If compile_block() triggered an arena reset, re-populate slot metadata */
            if (slot->gen != js->gen) {
                slot->start_pc = pc;
                slot->vpage = vpage;
                slot->ppage = ppage;
                slot->asid_ctx = mode_ctx;
                slot->gen = js->gen;
                slot->hits = MIPS_JIT_HOT_THRESH;
            }
            slot->fn = fn;
            slot->inner_fn = inner_fn;
            uint32 n = fn(c, budget);
            if (slot->hits < 0xFFFFu)
                slot->hits++;
            if (n > 0u) {
                js->stat_exec++;
                js->stat_insns += n;
            }
            return n;
        }
    }
    slot->hits = 0u;
    return 0u;
}

#else /* !MIPS_HAS_ARM64_JIT */

typedef int mips_jit_unused_tu_t;

#endif /* MIPS_HAS_ARM64_JIT */
