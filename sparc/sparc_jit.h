/* sparc_jit.h: Optional ARM64 basic-block JIT interface for SPARC v9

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

#ifndef _SPARC_JIT_H_
#define _SPARC_JIT_H_ 0

#include "sparc_defs.h"

#define SPARC_JIT_MAX_INSNS   64u
#define SPARC_JIT_HOT_THRESH  8u
#define SPARC_JIT_CACHE_SETS  32768u
#define SPARC_JIT_CACHE_WAYS  4u
#define SPARC_JIT_CACHE_SIZE  (SPARC_JIT_CACHE_SETS * SPARC_JIT_CACHE_WAYS)
/* 128 MB virtual arena (demand-paged): backward B imm26 reaches -(128MB - 4). */
#define SPARC_JIT_CODE_SIZE   (128u * 1024u * 1024u)

#if SPARC_HAS_ARM64_JIT
void sparc_jit_init(SPARC_CPU *cpu);
void sparc_jit_invalidate_all(SPARC_CPU *cpu);
void sparc_jit_invalidate_gen(SPARC_CPU *cpu);
void sparc_jit_invalidate_phys(t_uint64 pa, t_uint64 len);
void sparc_jit_drain_smc(SPARC_CPU *cpu);
t_bool sparc_jit_is_code_page(t_uint64 ppage);
uint32 sparc_jit_exec(SPARC_CPU *cpu, int32 max_budget);
void sparc_jit_stats(const SPARC_CPU *cpu, t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                     t_uint64 *insns_exec, t_uint64 *invals,
                     t_uint64 *arena_resets, uint32 *arena_used);
#else
static SIM_INLINE void sparc_jit_init(SPARC_CPU *cpu) { (void)cpu; }
static SIM_INLINE void sparc_jit_invalidate_all(SPARC_CPU *cpu) { (void)cpu; }
static SIM_INLINE void sparc_jit_invalidate_gen(SPARC_CPU *cpu) { (void)cpu; }
static SIM_INLINE void sparc_jit_invalidate_phys(t_uint64 pa, t_uint64 len) { (void)pa; (void)len; }
static SIM_INLINE void sparc_jit_drain_smc(SPARC_CPU *cpu) { (void)cpu; }
static SIM_INLINE t_bool sparc_jit_is_code_page(t_uint64 ppage) { (void)ppage; return FALSE; }
static SIM_INLINE uint32 sparc_jit_exec(SPARC_CPU *cpu, int32 max_budget) { (void)cpu; (void)max_budget; return 0u; }
static SIM_INLINE void sparc_jit_stats(const SPARC_CPU *cpu, t_uint64 *blocks_compiled, t_uint64 *blocks_exec,
                                       t_uint64 *insns_exec, t_uint64 *invals,
                                       t_uint64 *arena_resets, uint32 *arena_used)
{
    (void)cpu;
    if (blocks_compiled) *blocks_compiled = 0;
    if (blocks_exec) *blocks_exec = 0;
    if (insns_exec) *insns_exec = 0;
    if (invals) *invals = 0;
    if (arena_resets) *arena_resets = 0;
    if (arena_used) *arena_used = 0;
}
#endif

#endif /* _SPARC_JIT_H_ */
