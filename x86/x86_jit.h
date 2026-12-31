/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_jit.h: Optional ARM64 basic-block JIT interface for the clean-room
 * Dual Pentium Pro 200 (x86) simulator, with static inline hot-path fallback
 * stubs when X86_HAS_ARM64_JIT == 0 (e.g. x86_64 hosts or -DX86_JIT_ENABLE=0).
 */

#ifndef X86_JIT_H_
#define X86_JIT_H_ 0

#include "x86_caps.h"

/* Runtime JIT enable flag (controlled via SET CPU JIT / SET CPU NOJIT) */
extern t_bool x86_jit_enabled;

/* SIMH MTAB callbacks (implemented in x86_jit.c for all host builds) */
extern t_stat x86_jit_set (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat x86_jit_show (FILE *st, UNIT *uptr, int32 val, CONST void *desc);

#if X86_HAS_ARM64_JIT

extern void   x86_jit_invalidate_phys (uint32 paddr);
extern void   x86_jit_invalidate_phys_range (uint32 paddr, uint32 len);
extern t_bool x86_jit_page_is_code (uint32 paddr);
extern void   x86_jit_flush (void);
extern uint32 x86_jit_try_exec (X86_CPU_CTX *ctx);

#else

static inline void x86_jit_invalidate_phys (uint32 paddr)
{
    (void)paddr;
}

static inline void x86_jit_invalidate_phys_range (uint32 paddr, uint32 len)
{
    (void)paddr;
    (void)len;
}

static inline t_bool x86_jit_page_is_code (uint32 paddr)
{
    (void)paddr;
    return FALSE;
}

static inline void x86_jit_flush (void) {}

static inline uint32 x86_jit_try_exec (X86_CPU_CTX *ctx)
{
    (void)ctx;
    return 0u;
}

#endif /* X86_HAS_ARM64_JIT */

#endif /* X86_JIT_H_ */
