/*
 * Copyright (c) 2026 Richard Fogle
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_jit.c: Optional ARM64 basic-block JIT for the clean-room x86 simulator.
 *
 * Host architecture support:
 *   - Enabled on macOS Apple Silicon and Linux AArch64 (__aarch64__).
 *   - All other host architectures (e.g., x86_64) use the portable C
 *     interpreter fallback with identical semantics.
 *
 * Invariants:
 *   - Uses offsetof(X86_CPU_CTX, ...) for all guest register/state accesses.
 *   - Only compiles non-paged blocks (CR0.PG == 0) in 16-bit code segments
 *     (!CS.db32) without prefixes, keeping the hot real-mode/DOS/BIOS path
 *     exact while falling back cleanly to x86_step() for everything else.
 *   - Self-modifying code (SMC) safety: maintains a 4 KB physical-page bitmap
 *     covering X86_MEM_DEFAULT (64 MB). x86_jit_invalidate_phys() bumps the
 *     global generation counter whenever a compiled page is written.
 */

#include "x86_defs.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#if defined(__aarch64__) && (defined(__APPLE__) || defined(__linux__))
#define X86_HAS_ARM64_JIT 1
#else
#define X86_HAS_ARM64_JIT 0
#endif

/* Disabled by default until memory/branch/32-bit PM coverage is expanded;
 * enable at runtime with SET CPU JIT (inspect with SHOW CPU JIT). */
t_bool x86_jit_enabled = FALSE;

#if X86_HAS_ARM64_JIT

#include <sys/mman.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#endif

/* ARM64 registers */
#define A64_W0   0u
#define A64_X0   0u
#define A64_W1   1u
#define A64_W2   2u
#define A64_W3   3u
#define A64_W9   9u
#define A64_W10  10u
#define A64_W11  11u
#define A64_X11  11u
#define A64_W12  12u
#define A64_W13  13u
#define A64_W14  14u
#define A64_W15  15u
#define A64_X19  19u
#define A64_W20  20u
#define A64_X29  29u
#define A64_X30  30u
#define A64_SP   31u
#define A64_WZR  31u
#define A64_XZR  31u

#define A64_COND_EQ 0u
#define A64_COND_NE 1u

#define JIT_ARENA_SIZE   (4u * 1024u * 1024u)
#define JIT_CACHE_SIZE   4096u
#define JIT_HOT_THRESH   16u
#define JIT_MAX_INSNS    32u
#define JIT_MAX_EMIT     256u
#define JIT_BITMAP_PAGES (64u * 1024u / 4u)   /* 64 MB / 4 KB = 16384 pages */
#define JIT_BITMAP_WORDS (JIT_BITMAP_PAGES / 64u)
#define JIT_SMC_LIMIT    4u                   /* quarantine self-modifying pages */

typedef uint32 (*x86_jit_fn)(X86_CPU_CTX *ctx);

typedef struct {
    uint32     cs_base;
    uint32     start_eip;
    uint32     flags_key;
    uint32     gen;
    uint32     page_idx;
    uint32     page_gen;
    uint32     page_idx2;
    uint32     page_gen2;
    uint16     hits;
    uint16     pad;
    x86_jit_fn fn;
} X86_JIT_SLOT;

static uint8 *jit_arena = NULL;
static uint32 jit_arena_used = 0;
static uint32 jit_gen = 1u;
static X86_JIT_SLOT jit_cache[JIT_CACHE_SIZE];
static t_uint64 jit_code_bitmap[JIT_BITMAP_WORDS];
static uint32   jit_page_gen[JIT_BITMAP_PAGES];
static uint8    jit_page_smc[JIT_BITMAP_PAGES];

static t_uint64 jit_stat_compiled = 0;
static t_uint64 jit_stat_exec = 0;
static t_uint64 jit_stat_insns = 0;
static t_uint64 jit_stat_invals = 0;

/* Platform W^X transitions + icache coherency */
static void jit_write_begin (void *start, size_t len)
{
#if defined(__APPLE__)
    (void)start;
    (void)len;
    pthread_jit_write_protect_np (0);
#else
    uintptr_t ps = (uintptr_t)sysconf (_SC_PAGESIZE);
    uintptr_t a0 = (uintptr_t)start & ~(ps - 1u);
    uintptr_t a1 = ((uintptr_t)start + len + ps - 1u) & ~(ps - 1u);
    (void)mprotect ((void *)a0, (size_t)(a1 - a0), PROT_READ | PROT_WRITE);
#endif
}

static void jit_write_end (void *start, size_t len)
{
#if defined(__APPLE__)
    pthread_jit_write_protect_np (1);
    sys_icache_invalidate (start, len);
#else
    uintptr_t ps = (uintptr_t)sysconf (_SC_PAGESIZE);
    uintptr_t a0 = (uintptr_t)start & ~(ps - 1u);
    uintptr_t a1 = ((uintptr_t)start + len + ps - 1u) & ~(ps - 1u);
    (void)mprotect ((void *)a0, (size_t)(a1 - a0), PROT_READ | PROT_EXEC);
    __builtin___clear_cache ((char *)start, (char *)start + len);
#endif
}

static t_stat jit_ensure_arena (void)
{
    if (jit_arena != NULL)
        return SCPE_OK;
    int flags = MAP_PRIVATE | MAP_ANON;
#if defined(__APPLE__) && defined(MAP_JIT)
    flags |= MAP_JIT;
#endif
    void *p = mmap (NULL, JIT_ARENA_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, flags, -1, 0);
    if (p == MAP_FAILED)
        return SCPE_MEM;
    jit_arena = (uint8 *)p;
    jit_arena_used = 0;
    return SCPE_OK;
}

static inline void jit_mark_page (uint32 paddr)
{
    uint32 pg = paddr >> 12;
    if (pg < JIT_BITMAP_PAGES)
        jit_code_bitmap[pg >> 6] |= (1ull << (pg & 63u));
}

void x86_jit_invalidate_phys (uint32 paddr)
{
    uint32 pg = paddr >> 12;
    if (pg >= JIT_BITMAP_PAGES)
        return;
    if ((jit_code_bitmap[pg >> 6] & (1ull << (pg & 63u))) != 0) {
        /* Per-page SMC invalidation: only blocks touching this 4 KB page
         * go stale; unrelated BIOS/DOS/Win95 code stays compiled. */
        jit_page_gen[pg]++;
        if (jit_page_smc[pg] < 255u)
            jit_page_smc[pg]++;
        jit_code_bitmap[pg >> 6] &= ~(1ull << (pg & 63u));
        jit_stat_invals++;
    }
}

void x86_jit_flush (void)
{
    jit_gen++;
    jit_arena_used = 0;
    memset (jit_cache, 0, sizeof (jit_cache));
    memset (jit_code_bitmap, 0, sizeof (jit_code_bitmap));
    memset (jit_page_smc, 0, sizeof (jit_page_smc));
}

/* =========================================================================
 * Minimal ARM64 emitter helpers
 * ========================================================================= */
typedef struct {
    uint32 *buf;
    uint32  n;
    uint32  max;
} EMIT;

static inline void em (EMIT *e, uint32 insn)
{
    if (e->n < e->max)
        e->buf[e->n++] = insn;
}

/* MOVZ Wd, #imm16, LSL #shift */
static inline void em_movz_w (EMIT *e, uint32 rd, uint32 imm16, uint32 shift)
{
    em (e, 0x52800000u | ((shift / 16u) << 21) | ((imm16 & 0xFFFFu) << 5) | rd);
}

/* MOVK Wd, #imm16, LSL #shift */
static inline void em_movk_w (EMIT *e, uint32 rd, uint32 imm16, uint32 shift)
{
    em (e, 0x72800000u | ((shift / 16u) << 21) | ((imm16 & 0xFFFFu) << 5) | rd);
}

static inline void em_mov_imm32 (EMIT *e, uint32 rd, uint32 val)
{
    em_movz_w (e, rd, val & 0xFFFFu, 0);
    if (val > 0xFFFFu)
        em_movk_w (e, rd, (val >> 16) & 0xFFFFu, 16);
}

static inline void em_mov_x_imm64 (EMIT *e, uint32 rd, t_uint64 val)
{
    em (e, 0xD2800000u | ((uint32)(val & 0xFFFFu) << 5) | rd);
    if ((val >> 16) & 0xFFFFu) em (e, 0xF2A00000u | ((uint32)((val >> 16) & 0xFFFFu) << 5) | rd);
    if ((val >> 32) & 0xFFFFu) em (e, 0xF2C00000u | ((uint32)((val >> 32) & 0xFFFFu) << 5) | rd);
    if ((val >> 48) & 0xFFFFu) em (e, 0xF2E00000u | ((uint32)((val >> 48) & 0xFFFFu) << 5) | rd);
}

/* LDR Wt, [Xn, #uimm] (4-byte scaled) */
static inline void em_ldr_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0xB9400000u | ((off >> 2) << 10) | (rn << 5) | rt);
}

/* STR Wt, [Xn, #uimm] (4-byte scaled) */
static inline void em_str_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0xB9000000u | ((off >> 2) << 10) | (rn << 5) | rt);
}

/* LDRH Wt, [Xn, #uimm] (2-byte scaled) */
static inline void em_ldrh_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x79400000u | ((off >> 1) << 10) | (rn << 5) | rt);
}

/* STRH Wt, [Xn, #uimm] (2-byte scaled) */
static inline void em_strh_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x79000000u | ((off >> 1) << 10) | (rn << 5) | rt);
}

/* LDRB Wt, [Xn, #uimm] */
static inline void em_ldrb_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x39400000u | (off << 10) | (rn << 5) | rt);
}

/* STRB Wt, [Xn, #uimm] */
static inline void em_strb_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x39000000u | (off << 10) | (rn << 5) | rt);
}

/* ADD Wd, Wn, #imm12 */
static inline void em_add_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 imm12)
{
    em (e, 0x11000000u | ((imm12 & 0xFFFu) << 10) | (rn << 5) | rd);
}

/* SUBS Wd, Wn, #imm12 */
static inline void em_subs_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 imm12)
{
    em (e, 0x71000000u | ((imm12 & 0xFFFu) << 10) | (rn << 5) | rd);
}

/* ORR Wd, Wn, Wm */
static inline void em_orr_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x2A000000u | (rm << 16) | (rn << 5) | rd);
}

/* BIC Wd, Wn, Wm */
static inline void em_bic_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x0A200000u | (rm << 16) | (rn << 5) | rd);
}

/* MOV Xd, Xm */
static inline void em_mov_x (EMIT *e, uint32 rd, uint32 rm)
{
    em (e, 0xAA000000u | (rm << 16) | (A64_XZR << 5) | rd);
}

/* MOV Wd, Wm */
static inline void em_mov_w (EMIT *e, uint32 rd, uint32 rm)
{
    em (e, 0x2A000000u | (rm << 16) | (A64_WZR << 5) | rd);
}

/* Clean 32-byte frame prologue/epilogue saving X19, X20, X29, X30 */
static inline void em_enter (EMIT *e)
{
    em (e, 0xA9BE7BFDu); /* STP X29, X30, [SP, #-32]! */
    em (e, 0xA90153F3u); /* STP X19, X20, [SP, #16]  */
    em_mov_x (e, A64_X19, A64_X0); /* X19 = ctx */
    em_movz_w (e, A64_W20, 0, 0);  /* W20 = insn count */
}

static inline void em_leave (EMIT *e)
{
    em_mov_w (e, A64_W0, A64_W20); /* return W20 */
    em (e, 0xA94153F3u); /* LDP X19, X20, [SP, #16] */
    em (e, 0xA8C27BFDu); /* LDP X29, X30, [SP], #32 */
    em (e, 0xD65F03C0u); /* RET */
}

static inline void em_blr (EMIT *e, uint32 rn)
{
    em (e, 0xD63F0000u | (rn << 5));
}

/* C helper for exact 16-bit x86 ALU flags (matches alu16 in x86_cpu.c) */
static const uint8 jit_parity[16] = {
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4
};

static inline uint32 jit_par8 (uint8 v)
{
    return jit_parity[(v ^ (v >> 4)) & 0x0Fu];
}

static uint16 jit_alu16_helper (X86_CPU_CTX *ctx, uint32 op, uint32 a32, uint32 b32)
{
    uint16 a = (uint16)a32;
    uint16 b = (uint16)b32;
    uint32 res = 0;
    uint32 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0: /* ADD */
        res = (uint32)a + b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 1: /* OR */
        res = (uint32)(a | b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 2: /* ADC */
        res = (uint32)a + b + cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 3: /* SBB */
        res = (uint32)a - b - cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 4: /* AND */
        res = (uint32)(a & b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 5: /* SUB */
    case 7: /* CMP */
        res = (uint32)a - b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 6: /* XOR */
        res = (uint32)(a ^ b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    default:
        return a;
    }
    uint16 r16 = (uint16)res;
    ctx->eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r16 == 0)      ctx->eflags |= FL_ZF;
    if (r16 & 0x8000u) ctx->eflags |= FL_SF;
    ctx->eflags |= jit_par8 ((uint8)r16);
    return (op == 7) ? a : r16;
}

static uint32 reg_off16 (int r)
{
    return (uint32)offsetof (X86_CPU_CTX, er) + (uint32)r * 4u;
}

static uint32 reg_off8 (int r)
{
    return (uint32)offsetof (X86_CPU_CTX, er) + (uint32)(r & 3) * 4u + (uint32)((r >= 4) ? 1u : 0u);
}

static void emit_call_alu16 (EMIT *e, int aop, uint32 b_is_reg, uint32 b_val, int dst_reg, int src_reg)
{
    em_mov_x (e, A64_X0, A64_X19);
    em_mov_imm32 (e, A64_W1, (uint32)aop);
    em_ldrh_w (e, A64_W2, A64_X19, reg_off16 (src_reg));
    if (b_is_reg)
        em_ldrh_w (e, A64_W3, A64_X19, reg_off16 ((int)b_val));
    else
        em_mov_imm32 (e, A64_W3, b_val & 0xFFFFu);
    em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)jit_alu16_helper);
    em_blr (e, A64_X11);
    if (aop != 7)
        em_strh_w (e, A64_W0, A64_X19, reg_off16 (dst_reg));
}

static uint32 jit_compile_block (X86_CPU_CTX *ctx, X86_JIT_SLOT *slot,
                                 uint32 cs_base, uint32 start_eip, uint32 flags_key)
{
    if (jit_ensure_arena () != SCPE_OK)
        return 0;
    if (jit_arena_used + (JIT_MAX_EMIT * 4u) > JIT_ARENA_SIZE)
        x86_jit_flush ();

    uint32 code_buf[JIT_MAX_EMIT];
    EMIT em_s = { code_buf, 0, JIT_MAX_EMIT };
    uint32 eip = start_eip;
    uint32 n_insns = 0;
    uint32 eflags_off = (uint32)offsetof (X86_CPU_CTX, eflags);
    uint32 eip_off    = (uint32)offsetof (X86_CPU_CTX, eip);
    uint32 cx_off     = reg_off16 (REG_CX);
    uint32 loop_top_idx = 0;
    uint32 pg1 = 0xFFFFFFFFu, pg2 = 0xFFFFFFFFu;
    t_bool have_loop = FALSE;

    em_enter (&em_s);
    loop_top_idx = em_s.n;

    while (n_insns < JIT_MAX_INSNS && em_s.n < (JIT_MAX_EMIT - 32u)) {
        uint32 paddr = (cs_base + eip) & (x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF);
        uint32 pg = paddr >> 12;
        if (pg < JIT_BITMAP_PAGES) {
            if (pg1 == 0xFFFFFFFFu) pg1 = pg;
            else if (pg != pg1 && pg2 == 0xFFFFFFFFu) pg2 = pg;
            else if (pg != pg1 && pg != pg2) break;
            jit_mark_page (paddr);
        }
        uint8 op = x86_phys_rd8 (paddr);

        if (op == 0x90u) {                  /* NOP */
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0xF8u || op == 0xFAu || op == 0xFCu) { /* CLC / CLI / CLD */
            uint32 bit = (op == 0xF8u) ? FL_CF : (op == 0xFAu) ? FL_IF : FL_DF;
            em_ldr_w (&em_s, A64_W9, A64_X19, eflags_off);
            em_mov_imm32 (&em_s, A64_W10, bit);
            em_bic_w (&em_s, A64_W9, A64_W9, A64_W10);
            em_str_w (&em_s, A64_W9, A64_X19, eflags_off);
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0xF9u || op == 0xFBu || op == 0xFDu) { /* STC / STI / STD */
            uint32 bit = (op == 0xF9u) ? FL_CF : (op == 0xFBu) ? FL_IF : FL_DF;
            em_ldr_w (&em_s, A64_W9, A64_X19, eflags_off);
            em_mov_imm32 (&em_s, A64_W10, bit);
            em_orr_w (&em_s, A64_W9, A64_W9, A64_W10);
            em_str_w (&em_s, A64_W9, A64_X19, eflags_off);
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op >= 0xB0u && op <= 0xB7u) {   /* MOV r8, imm8 */
            uint8 imm = x86_phys_rd8 (paddr + 1u);
            em_movz_w (&em_s, A64_W9, imm, 0);
            em_strb_w (&em_s, A64_W9, A64_X19, reg_off8 (op & 7));
            eip = (eip + 2u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op >= 0xB8u && op <= 0xBFu) {   /* MOV r16, imm16 */
            uint16 imm = (uint16)x86_phys_rd8 (paddr + 1u) |
                         ((uint16)x86_phys_rd8 (paddr + 2u) << 8);
            em_movz_w (&em_s, A64_W9, imm, 0);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (op & 7));
            eip = (eip + 3u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0x89u || op == 0x8Bu) {   /* MOV r16, r16 (mod==3) */
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            if ((modrm >> 6) != 3) break;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            int dst = (op == 0x89u) ? rm : reg;
            int src = (op == 0x89u) ? reg : rm;
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (src));
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (dst));
            eip = (eip + 2u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0x88u || op == 0x8Au) {   /* MOV r8, r8 (mod==3) */
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            if ((modrm >> 6) != 3) break;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            int dst = (op == 0x88u) ? rm : reg;
            int src = (op == 0x88u) ? reg : rm;
            em_ldrb_w (&em_s, A64_W9, A64_X19, reg_off8 (src));
            em_strb_w (&em_s, A64_W9, A64_X19, reg_off8 (dst));
            eip = (eip + 2u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if ((op & 0xC0u) == 0 && ((op & 7u) == 1u || (op & 7u) == 3u)) { /* ALU r16, r16 (mod==3) */
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            if ((modrm >> 6) != 3) break;
            int aop = (op >> 3) & 7;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            int dst = ((op & 7u) == 1u) ? rm : reg;
            int src = ((op & 7u) == 1u) ? reg : rm;
            emit_call_alu16 (&em_s, aop, 1u, (uint32)src, dst, dst);
            eip = (eip + 2u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0x83u) {                  /* Group 1 r16, imm8 (mod==3) */
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            if ((modrm >> 6) != 3) break;
            int aop = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            int8 s8 = (int8)x86_phys_rd8 (paddr + 2u);
            emit_call_alu16 (&em_s, aop, 0u, (uint32)(uint16)(int16)s8, rm, rm);
            eip = (eip + 3u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0xE2u) {                  /* LOOP rel8 (self-loop fast path) */
            int8 d = (int8)x86_phys_rd8 (paddr + 1u);
            uint32 next_eip = (eip + 2u) & 0xFFFFu;
            uint32 target   = (uint32)((int32)next_eip + (int32)d) & 0xFFFFu;
            if (target == start_eip && !have_loop) {
                /* CX--; if (CX != 0 && W20 < 4096) goto loop_top */
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                em_ldrh_w (&em_s, A64_W9, A64_X19, cx_off);
                em_subs_w_imm (&em_s, A64_W9, A64_W9, 1u);
                em_strh_w (&em_s, A64_W9, A64_X19, cx_off);
                /* CBZ W9, skip (imm19 = 3 instructions -> right past B.LS) */
                em (&em_s, 0x34000060u | A64_W9);
                /* CMP W20, #4095 */
                em_subs_w_imm (&em_s, A64_WZR, A64_W20, 4095u);
                /* B.LS loop_top (cond 9) */
                int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | 9u);
                eip = next_eip;
                n_insns++;
                have_loop = TRUE;
                break;
            }
            break;
        }
        break;
    }

    if (n_insns == 0 || (n_insns < 2u && !have_loop))
        return 0;

    em_mov_imm32 (&em_s, A64_W9, eip);
    em_str_w (&em_s, A64_W9, A64_X19, eip_off);
    em_leave (&em_s);

    size_t byte_len = (size_t)em_s.n * 4u;
    uint8 *dst = jit_arena + jit_arena_used;
    jit_write_begin (dst, byte_len);
    memcpy (dst, code_buf, byte_len);
    jit_write_end (dst, byte_len);
    jit_arena_used += (uint32)((byte_len + 15u) & ~15u);

    slot->cs_base   = cs_base;
    slot->start_eip = start_eip;
    slot->flags_key = flags_key;
    slot->gen       = jit_gen;
    slot->page_idx  = pg1;
    slot->page_gen  = (pg1 < JIT_BITMAP_PAGES) ? jit_page_gen[pg1] : 0u;
    slot->page_idx2 = pg2;
    slot->page_gen2 = (pg2 < JIT_BITMAP_PAGES) ? jit_page_gen[pg2] : 0u;
    slot->fn        = (x86_jit_fn)(void *)dst;
    jit_stat_compiled++;
    return slot->fn (ctx);
}

uint32 x86_jit_try_exec (X86_CPU_CTX *ctx)
{
    if (!x86_jit_enabled)
        return 0;
    /* Only compile non-paged 16-bit code segments (real mode / 16-bit PM) */
    if ((ctx->cr0 & CR0_PG) || ctx->segc[SEG_CS].db32)
        return 0;

    uint32 cs_base   = ctx->segc[SEG_CS].base;
    uint32 start_eip = ctx->eip & 0xFFFFu;
    uint32 pg0 = ((cs_base + start_eip) & (x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF)) >> 12;
    if (pg0 < JIT_BITMAP_PAGES && jit_page_smc[pg0] >= JIT_SMC_LIMIT)
        return 0;
    uint32 flags_key = (ctx->cr0 & CR0_PE) | (x86_sys.a20_enabled ? 2u : 0u);
    uint32 idx = ((cs_base >> 4) ^ (start_eip * 2654435761u)) & (JIT_CACHE_SIZE - 1u);
    X86_JIT_SLOT *slot = &jit_cache[idx];

    if (slot->fn != NULL && slot->gen == jit_gen &&
        slot->cs_base == cs_base && slot->start_eip == start_eip &&
        slot->flags_key == flags_key &&
        (slot->page_idx >= JIT_BITMAP_PAGES || jit_page_gen[slot->page_idx] == slot->page_gen) &&
        (slot->page_idx2 >= JIT_BITMAP_PAGES || jit_page_gen[slot->page_idx2] == slot->page_gen2)) {
        uint32 executed = slot->fn (ctx);
        jit_stat_exec++;
        jit_stat_insns += executed;
        return executed;
    }

    if (slot->cs_base == cs_base && slot->start_eip == start_eip &&
        slot->flags_key == flags_key && slot->gen == jit_gen) {
        if (++slot->hits >= JIT_HOT_THRESH) {
            slot->hits = 0;
            uint32 executed = jit_compile_block (ctx, slot, cs_base, start_eip, flags_key);
            if (executed > 0) {
                jit_stat_exec++;
                jit_stat_insns += executed;
            }
            return executed;
        }
    } else {
        slot->cs_base   = cs_base;
        slot->start_eip = start_eip;
        slot->flags_key = flags_key;
        slot->gen       = jit_gen;
        slot->hits      = 1;
        slot->fn        = NULL;
    }
    return 0;
}

t_stat x86_jit_show (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf (st, "JIT: %s (ARM64 backend)\n", x86_jit_enabled ? "ENABLED" : "DISABLED");
    fprintf (st, "  compiled blocks: %llu\n", (unsigned long long)jit_stat_compiled);
    fprintf (st, "  executions:      %llu\n", (unsigned long long)jit_stat_exec);
    fprintf (st, "  insns executed:  %llu\n", (unsigned long long)jit_stat_insns);
    fprintf (st, "  SMC invals:      %llu\n", (unsigned long long)jit_stat_invals);
    fprintf (st, "  arena used:      %u / %u bytes\n", jit_arena_used, JIT_ARENA_SIZE);
    return SCPE_OK;
}

#else /* Portable C fallback on non-ARM64 hosts */

void x86_jit_invalidate_phys (uint32 paddr) { (void)paddr; }
void x86_jit_flush (void) {}
uint32 x86_jit_try_exec (X86_CPU_CTX *ctx) { (void)ctx; return 0; }

t_stat x86_jit_show (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf (st, "JIT: unavailable on this host architecture (using portable C interpreter)\n");
    return SCPE_OK;
}

#endif /* X86_HAS_ARM64_JIT */

t_stat x86_jit_set (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
#if X86_HAS_ARM64_JIT
    x86_jit_enabled = (val != 0);
    if (!x86_jit_enabled)
        x86_jit_flush ();
    return SCPE_OK;
#else
    if (val != 0)
        return SCPE_NOFNC;
    x86_jit_enabled = FALSE;
    return SCPE_OK;
#endif
}
