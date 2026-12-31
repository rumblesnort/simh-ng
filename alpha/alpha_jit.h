/* alpha_jit.h: Optional ARM64 basic-block JIT for Alpha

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

#ifndef ALPHA_JIT_H_
#define ALPHA_JIT_H_ 0

#include "alpha_caps.h"

#define ALPHA_JIT_CODE_SIZE     (64u * 1024u * 1024u)
#define ALPHA_JIT_CACHE_SETS    16384u
#define ALPHA_JIT_CACHE_WAYS    2u
#define ALPHA_JIT_CACHE_SIZE    (ALPHA_JIT_CACHE_SETS * ALPHA_JIT_CACHE_WAYS)
#define ALPHA_JIT_HOT_THRESH    64u
#define ALPHA_JIT_MAX_INSNS     64u
#define ALPHA_JIT_CHAIN_BUDGET  256u

/* PERF [ARM64 JIT: macOS Apple Silicon + Linux AArch64]: Basic-block JIT
   interface with static inline no-op stubs when ALPHA_HAS_ARM64_JIT == 0. */

typedef struct {
    t_uint64 *r;
    t_uint64 *fr;
    t_uint64 *unique_ptr;
    t_uint64 *unique_aux_ptr;
    t_uint64 pc;
    t_uint64 ram_size_bytes;
    uint32   arch_mask;
    uint32   lock_flag;
    uint32   utlb_gen;
    int32    budget;
    uint32   utlb_tag;
    uint32   kseg_spage;
    uint32   smp_active;
    uint32   block_flags;
    uint8   *ram_base;
    void    *jit_state;
    void    *utlb_read;
    void    *utlb_write;
    t_uint64 ifetch_ppage_base;
    void    *ifetch_host_page;
    uint32   ifetch_valid;
    uint32   ifetch_gen;
    t_uint64 ifetch_vpage_base;
} ALPHA_JIT_CTX;

#define ALPHA_JIT_FLG_HAS_STORE 0x01u
#define ALPHA_JIT_FLG_WIDE_SPAN 0x02u

#if ALPHA_HAS_ARM64_JIT

void alpha_jit_init (void);
void *alpha_jit_state_create (void);
void alpha_jit_state_free (void *state);
void alpha_jit_invalidate_all (void);
void alpha_jit_invalidate_gen (void);
void alpha_jit_invalidate_phys (t_uint64 pa, t_uint64 len);
void alpha_jit_invalidate_phys_local (t_uint64 pa, t_uint64 len);
void alpha_jit_clear_bitmap_phys (t_uint64 pa, t_uint64 len);
t_bool alpha_jit_is_code_page (t_uint64 ppage);
uint32 alpha_jit_exec (ALPHA_JIT_CTX *ctx, t_uint64 pc, uint16 mode_ctx,
                       const uint8 *hpage, t_uint64 ppage);
void alpha_jit_stats (t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                      t_uint64 *insns_exec, t_uint64 *invals,
                      t_uint64 *arena_resets, t_uint64 *arena_used);

#else

static inline void alpha_jit_init (void) {}
static inline void *alpha_jit_state_create (void) { return NULL; }
static inline void alpha_jit_state_free (void *state) { (void) state; }
static inline void alpha_jit_invalidate_all (void) {}
static inline void alpha_jit_invalidate_gen (void) {}
static inline void alpha_jit_invalidate_phys (t_uint64 pa, t_uint64 len)
{
    (void) pa;
    (void) len;
}
static inline void alpha_jit_invalidate_phys_local (t_uint64 pa, t_uint64 len)
{
    (void) pa;
    (void) len;
}
static inline void alpha_jit_clear_bitmap_phys (t_uint64 pa, t_uint64 len)
{
    (void) pa;
    (void) len;
}
static inline t_bool alpha_jit_is_code_page (t_uint64 ppage)
{
    (void) ppage;
    return FALSE;
}
static inline uint32 alpha_jit_exec (ALPHA_JIT_CTX *ctx, t_uint64 pc, uint16 mode_ctx,
                                     const uint8 *hpage, t_uint64 ppage)
{
    (void) ctx;
    (void) pc;
    (void) mode_ctx;
    (void) hpage;
    (void) ppage;
    return 0u;
}
static inline void alpha_jit_stats (t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                                    t_uint64 *insns_exec, t_uint64 *invals,
                                    t_uint64 *arena_resets, t_uint64 *arena_used)
{
    if (blocks_compiled) *blocks_compiled = 0;
    if (blocks_exec)     *blocks_exec     = 0;
    if (insns_exec)      *insns_exec      = 0;
    if (invals)          *invals          = 0;
    if (arena_resets)    *arena_resets    = 0;
    if (arena_used)      *arena_used      = 0;
}

#endif /* ALPHA_HAS_ARM64_JIT */

#endif /* ALPHA_JIT_H_ */
