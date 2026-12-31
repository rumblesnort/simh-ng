/* mips_jit.h: Minimal ARM64 basic-block JIT interface for MIPS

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

#ifndef MIPS_JIT_H
#define MIPS_JIT_H

#include "mips_defs.h"

#define MIPS_JIT_MAX_INSNS   32u
#define MIPS_JIT_HOT_THRESH  12u
#define MIPS_JIT_CACHE_SETS  32768u
#define MIPS_JIT_CACHE_WAYS  2u
#define MIPS_JIT_CACHE_SIZE  (MIPS_JIT_CACHE_SETS * MIPS_JIT_CACHE_WAYS)
#define MIPS_JIT_CODE_SIZE   (32u * 1024u * 1024u)

#if MIPS_HAS_ARM64_JIT
void mips_jit_init(void);
void mips_jit_free_all(void);
void mips_jit_invalidate_all(void);
void mips_jit_invalidate_gen(void);
void mips_jit_invalidate_phys(t_uint64 pa, t_uint64 len);
t_bool mips_jit_page_has_code(const MIPS_CPU *c, t_uint64 phys_page);
uint32 mips_jit_exec(MIPS_CPU *c, uint16 mode_ctx, uint32 budget);
void mips_jit_stats(t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                    t_uint64 *insns_exec, t_uint64 *invals,
                    t_uint64 *arena_used, t_uint64 *arena_resets);
#else
static inline void mips_jit_init(void) {}
static inline void mips_jit_free_all(void) {}
static inline void mips_jit_invalidate_all(void) {}
static inline void mips_jit_invalidate_gen(void) {}
static inline void mips_jit_invalidate_phys(t_uint64 pa, t_uint64 len) { (void)pa; (void)len; }
static inline t_bool mips_jit_page_has_code(const MIPS_CPU *c, t_uint64 phys_page) { (void)c; (void)phys_page; return FALSE; }
static inline uint32 mips_jit_exec(MIPS_CPU *c, uint16 mode_ctx, uint32 budget) { (void)c; (void)mode_ctx; (void)budget; return 0u; }
static inline void mips_jit_stats(t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                                  t_uint64 *insns_exec, t_uint64 *invals,
                                  t_uint64 *arena_used, t_uint64 *arena_resets)
{
    if (blocks_compiled) *blocks_compiled = 0;
    if (blocks_exec) *blocks_exec = 0;
    if (insns_exec) *insns_exec = 0;
    if (invals) *invals = 0;
    if (arena_used) *arena_used = 0;
    if (arena_resets) *arena_resets = 0;
}
#endif

#endif /* MIPS_JIT_H */
