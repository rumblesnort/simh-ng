/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_jit.c: Optional ARM64 basic-block JIT for the clean-room Dual Pentium
 * Pro 200 (x86) simulator (32-bit flat Protected Mode + 16-bit Real Mode).
 *
 * Host architecture support:
 *   - Enabled on macOS Apple Silicon and Linux AArch64 (__aarch64__), gated
 *     centralized via x86_caps.h (X86_HAS_ARM64_JIT) and overridable with
 *     -DX86_JIT_ENABLE=0.
 *   - All other host architectures (e.g. x86_64) use the portable C
 *     interpreter fallback with identical semantics (plus the shared 4096-entry
 *     Software TLB in x86_cpu.c).
 *
 * Invariants:
 *   - Uses offsetof(X86_CPU_CTX, ...) for all guest register/state accesses.
 *   - 32-bit flat Protected-Mode blocks (CR0.PE=1, !VM86, CS.db32=1, SS.db32=1,
 *     CS/DS/SS bases == 0) are page-bounded and keyed by (phys_pc, start_eip,
 *     cpl3), translating hot ALU, ModRM+SIB memory (via 4-insn inline Software
 *     TLB lookup), stack, shift, LEA, MOVZX/MOVSX, and Jcc/JMP/CALL/RET ops
 *     natively to ARM64.
 *   - Demand paging / #PF safety: every slow-path TLB miss records step_eip,
 *     eip, and step_esp before invoking x86_jit_mem_*, and x86_jit_try_exec()
 *     executes inside sim_instr()'s setjmp(x86_fault_jb) handler.
 *   - Self-modifying code (SMC) safety: maintains a 4 KB physical-page bitmap
 *     covering X86_MEM_DEFAULT (64 MB). Compiled code pages are never cached
 *     in the write TLB (tlb_wr), so any store into compiled code triggers
 *     x86_jit_invalidate_phys() and bumps per-page jit_page_gen[pg].
 */

#include "x86_defs.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

/* Default ON on ARM64 hosts (toggle with SET CPU NOJIT / SET CPU JIT, inspect with SHOW CPU JIT). */
#if X86_HAS_ARM64_JIT
t_bool x86_jit_enabled = TRUE;
#else
t_bool x86_jit_enabled = FALSE;
#endif

#if X86_HAS_ARM64_JIT

#include <sys/mman.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#endif

/* ARM64 register numbers */
#define A64_W0   0u
#define A64_X0   0u
#define A64_W1   1u
#define A64_W2   2u
#define A64_W3   3u
#define A64_W4   4u
#define A64_W5   5u
#define A64_W6   6u
#define A64_W7   7u
#define A64_W8   8u
#define A64_W9   9u
#define A64_X9   9u
#define A64_W10  10u
#define A64_X10  10u
#define A64_W11  11u
#define A64_X11  11u
#define A64_W12  12u
#define A64_X12  12u
#define A64_W13  13u
#define A64_X13  13u
#define A64_W14  14u
#define A64_X14  14u
#define A64_W15  15u
#define A64_X15  15u
#define A64_X19  19u    /* ctx pointer */
#define A64_W20  20u    /* executed instruction counter */
#define A64_X21  21u    /* ctx->tlb_rd */
#define A64_X22  22u    /* ctx->tlb_wr */
#define A64_W23  23u    /* (cpl3 ? 2 : 0) | 1 */
#define A64_W24  24u    /* pinned EAX */
#define A64_W25  25u    /* pinned ECX */
#define A64_W26  26u    /* pinned EDX */
#define A64_W27  27u    /* pinned EBX */
#define A64_W28  28u    /* pinned ESP */
#define A64_WZR  31u
#define A64_XZR  31u

/* Pinned 32-bit x86 GPR mapping in 32-bit PM blocks:
 *   EAX..ESP (0..4) -> W24..W28 (callee-saved across C helper calls)
 *   EBP..EDI (5..7) -> W6..W8   (caller-saved; spilled/reloaded around C calls) */
static const uint32 pin_gpr[8] = {
    A64_W24, A64_W25, A64_W26, A64_W27, A64_W28, A64_W6, A64_W7, A64_W8
};

/* ARM64 condition codes */
#define A64_EQ   0u
#define A64_NE   1u
#define A64_CS   2u
#define A64_CC   3u
#define A64_MI   4u
#define A64_PL   5u
#define A64_VS   6u
#define A64_VC   7u
#define A64_HI   8u
#define A64_LS   9u
#define A64_GE   10u
#define A64_LT   11u
#define A64_GT   12u
#define A64_LE   13u

#define JIT_ARENA_SIZE   (64u * 1024u * 1024u)
#define JIT_CACHE_SETS   32768u
#define JIT_CACHE_WAYS   2u
#define JIT_HOT_THRESH   12u
#define JIT_MAX_INSNS    64u
#define JIT_MAX_EMIT     2048u
#define JIT_BITMAP_PAGES (512u * 1024u / 4u)  /* 512 MB / 4 KB = 131072 pages */
#define JIT_BITMAP_WORDS (JIT_BITMAP_PAGES / 64u)
#define JIT_SMC_LIMIT       8u                /* cooldown threshold on 64-byte line SMC */
#define JIT_SMC_COOLDOWN    128u              /* base interpreter hits before re-enabling JIT */
#define JIT_CHAIN_BUDGET    4096u             /* max insns per chained PM32 invocation */
#define JIT_MAX_CHAIN_LINKS 8192u             /* forward-patch table for PM32 block chaining */

typedef uint32 (*x86_jit_fn)(X86_CPU_CTX *ctx);

typedef struct {
    uint32     start_pa;    /* physical PC (for PM) or cs_base (for RM) */
    uint32     start_eip;   /* linear EIP (PM) or 16-bit IP (RM) */
    uint32     flags_key;   /* bit 0=PE, bit 1=A20, bit 2=CPL3, bit 3=PM32 */
    uint32     gen;
    uint32     page_idx;
    uint32     page_gen;
    uint16     hits;
    uint16     pad;
    x86_jit_fn fn;
    void      *body;        /* pinned-GPR entry after em_enter_pm32 (for direct chaining) */
} X86_JIT_SLOT;

typedef struct {
    uint32 *insn_ptr;
    uint32  start_pa;
    uint32  start_eip;
    uint32  flags_key;
    uint32  gen;
    uint32  page_idx;
    uint32  page_gen;
} JIT_CHAIN_LINK;

typedef struct {
    uint8          *arena;
    uint32          arena_used;
    uint32          gen;
    X86_JIT_SLOT    cache[JIT_CACHE_SETS][JIT_CACHE_WAYS];
    JIT_CHAIN_LINK  chain_links[JIT_MAX_CHAIN_LINKS];
    uint32          chain_count;
    t_uint64        stat_compiled_16;
    t_uint64        stat_compiled_pm16;
    t_uint64        stat_compiled_32;
    t_uint64        stat_exec;
    t_uint64        stat_insns;
    t_uint64        stat_arena_resets;
} X86_JIT_VCPU;

static X86_JIT_VCPU jit_vcpu[X86_MAX_CPUS];

/* Cross-CPU shared SMC tracking (atomic for lock-free invalidation) */
static _Atomic t_uint64 jit_code_bitmap[JIT_BITMAP_WORDS];
static _Atomic t_uint64 jit_page_lines[JIT_BITMAP_PAGES]; /* 64-byte code line mask per 4 KB page */
static _Atomic uint32   jit_page_gen[JIT_BITMAP_PAGES];
static _Atomic uint8    jit_page_smc[JIT_BITMAP_PAGES];
static _Atomic uint8    jit_page_smc_strikes[JIT_BITMAP_PAGES];
static _Atomic uint16   jit_page_cooldown[JIT_BITMAP_PAGES];
static _Atomic t_uint64 jit_stat_invals = 0;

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

static t_stat jit_ensure_arena (X86_JIT_VCPU *jv)
{
    if (jv->arena != NULL)
        return SCPE_OK;
    int flags = MAP_PRIVATE | MAP_ANON;
#if defined(__APPLE__) && defined(MAP_JIT)
    flags |= MAP_JIT;
#endif
    void *p = mmap (NULL, JIT_ARENA_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, flags, -1, 0);
    if (p == MAP_FAILED)
        return SCPE_MEM;
    jv->arena = (uint8 *)p;
    jv->arena_used = 0;
    if (jv->gen == 0u)
        jv->gen = 1u;
    return SCPE_OK;
}

static inline void jit_mark_page (X86_CPU_CTX *ctx, uint32 paddr, uint32 len)
{
    uint32 pg = paddr >> 12;
    if (pg < JIT_BITMAP_PAGES) {
        uint32 off0 = paddr & 0xFFFu;
        uint32 off1 = (len > 0u) ? (off0 + len - 1u) : off0;
        if (off1 > 0xFFFu)
            off1 = 0xFFFu;
        uint32 l0 = off0 >> 6;
        uint32 l1 = off1 >> 6;
        t_uint64 lmask = 0;
        for (uint32 l = l0; l <= l1; l++)
            lmask |= 1ull << l;
        atomic_fetch_or_explicit (&jit_page_lines[pg], lmask, memory_order_release);

        t_uint64 mask = 1ull << (pg & 63u);
        t_uint64 prev = atomic_fetch_or_explicit (&jit_code_bitmap[pg >> 6], mask, memory_order_acq_rel);
        if ((prev & mask) == 0) {
            /* Ensure no write-TLB entry bypasses SMC invalidation on any CPU */
            x86_tlb_flush_wr (ctx);
            x86_tlb_request_wr_flush_all ();
        }
    }
}

t_bool x86_jit_page_is_code (uint32 paddr)
{
    uint32 pg = paddr >> 12;
    if (pg >= JIT_BITMAP_PAGES)
        return FALSE;
    return (atomic_load_explicit (&jit_code_bitmap[pg >> 6], memory_order_acquire) & (1ull << (pg & 63u))) != 0;
}

static inline void jit_invalidate_page_mask (uint32 pg, t_uint64 lmask)
{
    t_uint64 lines = atomic_load_explicit (&jit_page_lines[pg], memory_order_acquire);
    if ((lines & lmask) == 0)
        return; /* Non-code 64-byte line on same 4 KB page: no false-sharing SMC */
    atomic_fetch_add_explicit (&jit_page_gen[pg], 1u, memory_order_acq_rel);
    t_uint64 rem = atomic_fetch_and_explicit (&jit_page_lines[pg], ~lmask, memory_order_acq_rel) & ~lmask;
    uint8 smc = atomic_load_explicit (&jit_page_smc[pg], memory_order_relaxed);
    if (smc < 255u) {
        smc++;
        atomic_store_explicit (&jit_page_smc[pg], smc, memory_order_relaxed);
    }
    if (smc >= JIT_SMC_LIMIT) {
        uint8 st = atomic_load_explicit (&jit_page_smc_strikes[pg], memory_order_relaxed);
        if (st < 8u) {
            st++;
            atomic_store_explicit (&jit_page_smc_strikes[pg], st, memory_order_relaxed);
        }
        uint32 cd = JIT_SMC_COOLDOWN << (st - 1u);
        atomic_store_explicit (&jit_page_cooldown[pg], (cd > 65535u) ? 65535u : (uint16)cd, memory_order_relaxed);
    }
    if (rem == 0) {
        atomic_fetch_and_explicit (&jit_code_bitmap[pg >> 6], ~(1ull << (pg & 63u)), memory_order_acq_rel);
        /* [B9] Re-read jit_page_lines so a concurrent jit_mark_page() cannot lose its bitmap bit */
        if (atomic_load_explicit (&jit_page_lines[pg], memory_order_acquire) != 0)
            atomic_fetch_or_explicit (&jit_code_bitmap[pg >> 6], (1ull << (pg & 63u)), memory_order_release);
    }
    atomic_fetch_add_explicit (&jit_stat_invals, 1ull, memory_order_relaxed);
}

void x86_jit_invalidate_phys (uint32 paddr)
{
    uint32 pg = paddr >> 12;
    if (pg >= JIT_BITMAP_PAGES)
        return;
    if ((atomic_load_explicit (&jit_code_bitmap[pg >> 6], memory_order_acquire) & (1ull << (pg & 63u))) != 0) {
        uint32 off = paddr & 0xFFFu;
        t_uint64 lbit = 1ull << (off >> 6);
        t_uint64 lmask = lbit;
        if ((off & 0x3Fu) >= 61u && (off >> 6) < 63u)
            lmask |= (lbit << 1); /* cover unaligned 16/32-bit writes crossing 64B line */
        jit_invalidate_page_mask (pg, lmask);
    }
}

void x86_jit_invalidate_phys_range (uint32 paddr, uint32 len)
{
    if (len == 0u)
        return;
    uint32 cur = paddr;
    uint32 rem = len;
    while (rem > 0u) {
        uint32 pg = cur >> 12;
        if (pg >= JIT_BITMAP_PAGES)
            break;
        uint32 off0 = cur & 0xFFFu;
        uint32 page_rem = 0x1000u - off0;
        uint32 chunk = (rem < page_rem) ? rem : page_rem;
        if ((atomic_load_explicit (&jit_code_bitmap[pg >> 6], memory_order_acquire) & (1ull << (pg & 63u))) != 0) {
            uint32 l0 = off0 >> 6;
            uint32 l1 = (off0 + chunk - 1u) >> 6;
            t_uint64 lmask = (~0ull << l0) & (~0ull >> (63u - l1));
            jit_invalidate_page_mask (pg, lmask);
        }
        cur += chunk;
        rem -= chunk;
    }
}

static void jit_flush_vcpu (X86_JIT_VCPU *jv)
{
    if (jv->arena_used > 0)
        jv->stat_arena_resets++;
    jv->gen++;
    jv->arena_used = 0;
    jv->chain_count = 0;
    memset (jv->cache, 0, sizeof (jv->cache));
}

void x86_jit_flush (void)
{
    for (uint32 c = 0; c < X86_MAX_CPUS; c++)
        jit_flush_vcpu (&jit_vcpu[c]);
    memset (jit_code_bitmap, 0, sizeof (jit_code_bitmap));
    memset (jit_page_lines, 0, sizeof (jit_page_lines));
    memset (jit_page_smc, 0, sizeof (jit_page_smc));
    memset (jit_page_smc_strikes, 0, sizeof (jit_page_smc_strikes));
    memset (jit_page_cooldown, 0, sizeof (jit_page_cooldown));
}

/* =========================================================================
 * ARM64 Emitter Helpers
 * ========================================================================= */
typedef struct {
    uint32 *buf;
    uint32  n;
    uint32  max;
    t_bool  overflow;
    t_bool  smp_tso;
    uint32  smc_pg;
    uint32  smc_pgen;
    uint32  smc_next_eip;
    uint32  smc_esp_sub;
    uint32 *exit_patches;
    uint32 *n_exit_patches;
    uint32  max_exit_patches;
} EMIT;

static inline void em (EMIT *e, uint32 insn)
{
    if (e->n < e->max)
        e->buf[e->n++] = insn;
    else
        e->overflow = TRUE;
}

static inline void em_movz_w (EMIT *e, uint32 rd, uint32 imm16, uint32 shift)
{
    em (e, 0x52800000u | ((shift / 16u) << 21) | ((imm16 & 0xFFFFu) << 5) | rd);
}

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

static inline void em_ldr_x (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0xF9400000u | ((off >> 3) << 10) | (rn << 5) | rt);
}

static inline void em_ldr_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0xB9400000u | ((off >> 2) << 10) | (rn << 5) | rt);
}

static inline void em_str_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0xB9000000u | ((off >> 2) << 10) | (rn << 5) | rt);
}

static inline void em_ldrh_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x79400000u | ((off >> 1) << 10) | (rn << 5) | rt);
}

static inline void em_strh_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x79000000u | ((off >> 1) << 10) | (rn << 5) | rt);
}

static inline void em_ldrb_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x39400000u | (off << 10) | (rn << 5) | rt);
}

static inline void em_strb_w (EMIT *e, uint32 rt, uint32 rn, uint32 off)
{
    em (e, 0x39000000u | (off << 10) | (rn << 5) | rt);
}

/* Register-indexed loads/stores [Xn, Xm] (32-bit W index zero-extended in Xm) */
static inline void em_ldrb_reg (EMIT *e, uint32 rt, uint32 rn, uint32 rm)
{
    em (e, 0x38606800u | (rm << 16) | (rn << 5) | rt);
}

static inline void em_ldrh_reg (EMIT *e, uint32 rt, uint32 rn, uint32 rm)
{
    em (e, 0x78606800u | (rm << 16) | (rn << 5) | rt);
}

static inline void em_ldr_w_reg (EMIT *e, uint32 rt, uint32 rn, uint32 rm)
{
    em (e, 0xB8606800u | (rm << 16) | (rn << 5) | rt);
}

static inline void em_strb_reg (EMIT *e, uint32 rt, uint32 rn, uint32 rm)
{
    em (e, 0x38206800u | (rm << 16) | (rn << 5) | rt);
}

static inline void em_strh_reg (EMIT *e, uint32 rt, uint32 rn, uint32 rm)
{
    em (e, 0x78206800u | (rm << 16) | (rn << 5) | rt);
}

static inline void em_str_w_reg (EMIT *e, uint32 rt, uint32 rn, uint32 rm)
{
    em (e, 0xB8206800u | (rm << 16) | (rn << 5) | rt);
}

static inline void em_add_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 imm12)
{
    em (e, 0x11000000u | ((imm12 & 0xFFFu) << 10) | (rn << 5) | rd);
}

static inline void em_sub_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 imm12)
{
    em (e, 0x51000000u | ((imm12 & 0xFFFu) << 10) | (rn << 5) | rd);
}

static inline void em_subs_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 imm12)
{
    em (e, 0x71000000u | ((imm12 & 0xFFFu) << 10) | (rn << 5) | rd);
}

static inline void em_add_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x0B000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_add_w_lsl (EMIT *e, uint32 rd, uint32 rn, uint32 rm, uint32 sh)
{
    em (e, 0x0B000000u | (rm << 16) | ((sh & 31u) << 10) | (rn << 5) | rd);
}

static inline void em_adds_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x2B000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_sub_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x4B000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_subs_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x6B000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_add_x_lsl4 (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x8B001000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_and_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x0A000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_ands_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x6A000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_orr_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x2A000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_eor_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x4A000000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_bic_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x0A200000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_mvn_w (EMIT *e, uint32 rd, uint32 rm)
{
    em (e, 0x2A2003E0u | (rm << 16) | rd);
}

static inline void em_mul_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x1B007C00u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_ubfx_w (EMIT *e, uint32 rd, uint32 rn, uint32 lsb, uint32 width)
{
    em (e, 0x53000000u | ((lsb & 31u) << 16) | (((lsb + width - 1u) & 31u) << 10) | (rn << 5) | rd);
}

static inline void em_lsr_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 sh)
{
    em (e, 0x53007C00u | ((sh & 31u) << 16) | (rn << 5) | rd);
}

static inline void em_lsl_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 sh)
{
    em (e, 0x53000000u | (((32u - sh) & 31u) << 16) | (((31u - sh) & 31u) << 10) | (rn << 5) | rd);
}

static inline void em_asr_w_imm (EMIT *e, uint32 rd, uint32 rn, uint32 sh)
{
    em (e, 0x13007C00u | ((sh & 31u) << 16) | (rn << 5) | rd);
}

static inline void em_lsrv_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x1AC02400u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_lslv_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x1AC02000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_add_x_uxtw (EMIT *e, uint32 rd, uint32 rn, uint32 rm)
{
    em (e, 0x8B204000u | (rm << 16) | (rn << 5) | rd);
}

static inline void em_ldaxr_w (EMIT *e, uint32 rt, uint32 rn)
{
    em (e, 0x885FFC00u | (rn << 5) | rt);
}

static inline void em_stlxr_w (EMIT *e, uint32 ws, uint32 wt, uint32 rn)
{
    /* [ARMv8-ARM] C6.2.288: STLXR Ws, Wt, [Xn] requires o0=1 (bit 15 -> 0x8800FC00)
     * for release semantics; 0x88007C00 encodes plain STXR without release ordering. */
    em (e, 0x8800FC00u | (ws << 16) | (rn << 5) | wt);
}

/* [B6] AArch64 TSO memory ordering emitters (verified via clang/objdump) */
static inline void em_dmb_ish (EMIT *e)
{
    em (e, 0xD5033BBFu);            /* DMB ISH */
}

static inline void em_ldarb (EMIT *e, uint32 rt, uint32 rn)
{
    em (e, 0x08DFFC00u | (rn << 5) | rt);
}

static inline void em_ldarh (EMIT *e, uint32 rt, uint32 rn)
{
    em (e, 0x48DFFC00u | (rn << 5) | rt);
}

static inline void em_ldar_w (EMIT *e, uint32 rt, uint32 rn)
{
    em (e, 0x88DFFC00u | (rn << 5) | rt);
}

static inline void em_stlrb (EMIT *e, uint32 rt, uint32 rn)
{
    em (e, 0x089FFC00u | (rn << 5) | rt);
}

static inline void em_stlrh (EMIT *e, uint32 rt, uint32 rn)
{
    em (e, 0x489FFC00u | (rn << 5) | rt);
}

static inline void em_stlr_w (EMIT *e, uint32 rt, uint32 rn)
{
    em (e, 0x889FFC00u | (rn << 5) | rt);
}

static inline void em_tst_w_imm1 (EMIT *e, uint32 rn)
{
    em (e, 0x7200001Fu | (rn << 5)); /* TST Wn, #1 */
}

static inline void em_tst_w_imm3 (EMIT *e, uint32 rn)
{
    em (e, 0x7200041Fu | (rn << 5)); /* TST Wn, #3 */
}

static inline void em_cbnz_w (EMIT *e, uint32 rt, int32 rel_insns)
{
    em (e, 0x35000000u | (((uint32)rel_insns & 0x7FFFFu) << 5) | rt);
}

static inline void em_sxtb_w (EMIT *e, uint32 rd, uint32 rn)
{
    em (e, 0x13001C00u | (rn << 5) | rd);
}

static inline void em_sxth_w (EMIT *e, uint32 rd, uint32 rn)
{
    em (e, 0x13003C00u | (rn << 5) | rd);
}

static inline void em_cset_w (EMIT *e, uint32 rd, uint32 cond)
{
    em (e, 0x1A9F07E0u | (((cond ^ 1u) & 0xFu) << 12) | rd);
}

static inline void em_mov_x (EMIT *e, uint32 rd, uint32 rm)
{
    em (e, 0xAA000000u | (rm << 16) | (A64_XZR << 5) | rd);
}

static inline void em_mov_w (EMIT *e, uint32 rd, uint32 rm)
{
    em (e, 0x2A000000u | (rm << 16) | (A64_WZR << 5) | rd);
}

static inline void em_blr (EMIT *e, uint32 rn)
{
    em (e, 0xD63F0000u | (rn << 5));
}

static inline uint32 em_b_placeholder (EMIT *e)
{
    uint32 idx = e->n;
    em (e, 0x14000000u);
    return idx;
}

static inline void em_patch_b (EMIT *e, uint32 idx, uint32 target)
{
    if (idx < e->n) {
        int32 rel = (int32)target - (int32)idx;
        e->buf[idx] = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
    }
}

static inline uint32 em_bcond_placeholder (EMIT *e, uint32 cond)
{
    uint32 idx = e->n;
    em (e, 0x54000000u | (cond & 0xFu));
    return idx;
}

static inline void em_patch_bcond (EMIT *e, uint32 idx, uint32 target)
{
    if (idx < e->n) {
        int32 rel = (int32)target - (int32)idx;
        uint32 cond = e->buf[idx] & 0xFu;
        e->buf[idx] = 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | cond;
    }
}

static inline uint32 em_cbz_placeholder (EMIT *e, uint32 rt, t_bool nz)
{
    uint32 idx = e->n;
    em (e, (nz ? 0x35000000u : 0x34000000u) | rt);
    return idx;
}

static inline void em_patch_cbz (EMIT *e, uint32 idx, uint32 target)
{
    if (idx < e->n) {
        int32 rel = (int32)target - (int32)idx;
        e->buf[idx] = (e->buf[idx] & 0xFF00001Fu) | (((uint32)rel & 0x7FFFFu) << 5);
    }
}

static inline void em_bfi_w (EMIT *e, uint32 rd, uint32 rn, uint32 lsb, uint32 width)
{
    uint32 immr = (32u - lsb) & 31u;
    uint32 imms = width - 1u;
    em (e, 0x33000000u | (immr << 16) | (imms << 10) | (rn << 5) | rd);
}

static inline void em_csel_w (EMIT *e, uint32 rd, uint32 rn, uint32 rm, uint32 cond)
{
    em (e, 0x1A800000u | (rm << 16) | ((cond & 0xFu) << 12) | (rn << 5) | rd);
}

static inline void em_stp_w (EMIT *e, uint32 wt1, uint32 wt2, uint32 xn, uint32 off)
{
    em (e, 0x29000000u | (((off >> 2) & 0x7Fu) << 15) | (wt2 << 10) | (xn << 5) | wt1);
}

static inline void em_ldp_w (EMIT *e, uint32 wt1, uint32 wt2, uint32 xn, uint32 off)
{
    em (e, 0x29400000u | (((off >> 2) & 0x7Fu) << 15) | (wt2 << 10) | (xn << 5) | wt1);
}

static inline void em_pin_rd8 (EMIT *e, uint32 dst_w, int r8)
{
    uint32 lsb = (r8 >= 4) ? 8u : 0u;
    em (e, 0x53000000u | (lsb << 16) | ((lsb + 7u) << 10) | (pin_gpr[r8 & 3] << 5) | dst_w);
}

static inline void em_pin_wr8 (EMIT *e, int r8, uint32 src_w)
{
    uint32 lsb = (r8 >= 4) ? 8u : 0u;
    em_bfi_w (e, pin_gpr[r8 & 3], src_w, lsb, 8u);
}

static inline void em_pin_rd16 (EMIT *e, uint32 dst_w, int r)
{
    em (e, 0x53003C00u | (pin_gpr[r & 7] << 5) | dst_w);
}

static inline void em_pin_wr16 (EMIT *e, int r, uint32 src_w)
{
    em_bfi_w (e, pin_gpr[r & 7], src_w, 0u, 16u);
}

static inline void em_pin_spill_all (EMIT *e)
{
    uint32 er0 = (uint32)offsetof (X86_CPU_CTX, er);
    em_stp_w (e, A64_W24, A64_W25, A64_X19, er0);
    em_stp_w (e, A64_W26, A64_W27, A64_X19, er0 + 8u);
    em_stp_w (e, A64_W28, A64_W6,  A64_X19, er0 + 16u);
    em_stp_w (e, A64_W7,  A64_W8,  A64_X19, er0 + 24u);
}

static inline void em_pin_reload_all (EMIT *e)
{
    uint32 er0 = (uint32)offsetof (X86_CPU_CTX, er);
    em_ldp_w (e, A64_W24, A64_W25, A64_X19, er0);
    em_ldp_w (e, A64_W26, A64_W27, A64_X19, er0 + 8u);
    em_ldp_w (e, A64_W28, A64_W6,  A64_X19, er0 + 16u);
    em_ldp_w (e, A64_W7,  A64_W8,  A64_X19, er0 + 24u);
}

static inline void em_pin_spill_caller (EMIT *e)
{
    uint32 er0 = (uint32)offsetof (X86_CPU_CTX, er);
    em_stp_w (e, A64_W6, A64_W7, A64_X19, er0 + 20u);
    em_str_w (e, A64_W8, A64_X19, er0 + 28u);
}

static inline void em_pin_reload_caller (EMIT *e)
{
    uint32 er0 = (uint32)offsetof (X86_CPU_CTX, er);
    em_ldp_w (e, A64_W6, A64_W7, A64_X19, er0 + 20u);
    em_ldr_w (e, A64_W8, A64_X19, er0 + 28u);
}

/* 112-byte frame prologue/epilogue for 32-bit PM with all 8 x86 GPRs pinned ([SP, #96] scratch) */
static inline void em_enter_pm32 (EMIT *e, uint32 uflag_valid)
{
    em (e, 0xA9B97BFDu);            /* STP X29, X30, [SP, #-112]! */
    em (e, 0xA90153F3u);            /* STP X19, X20, [SP, #16]   */
    em (e, 0xA9025BF5u);            /* STP X21, X22, [SP, #32]   */
    em (e, 0xA90363F7u);            /* STP X23, X24, [SP, #48]   */
    em (e, 0xA9046BF9u);            /* STP X25, X26, [SP, #64]   */
    em (e, 0xA90573FBu);            /* STP X27, X28, [SP, #80]   */
    em_mov_x (e, A64_X19, A64_X0);  /* X19 = ctx */
    em_movz_w (e, A64_W20, 0, 0);   /* W20 = insn_count */
    em_ldr_x (e, A64_X21, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_rd));
    em_ldr_x (e, A64_X22, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_wr));
    em_movz_w (e, A64_W23, uflag_valid, 0);
    em_pin_reload_all (e);
}

static inline void em_leave_pm32 (EMIT *e)
{
    em_str_w (e, A64_WZR, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eflags_valid));
    em_pin_spill_all (e);
    em_mov_w (e, A64_W0, A64_W20);  /* return W20 */
    em (e, 0xA94573FBu);            /* LDP X27, X28, [SP, #80]   */
    em (e, 0xA9446BF9u);            /* LDP X25, X26, [SP, #64]   */
    em (e, 0xA94363F7u);            /* LDP X23, X24, [SP, #48]   */
    em (e, 0xA9425BF5u);            /* LDP X21, X22, [SP, #32]   */
    em (e, 0xA94153F3u);            /* LDP X19, X20, [SP, #16]   */
    em (e, 0xA8C77BFDu);            /* LDP X29, X30, [SP], #112  */
    em (e, 0xD65F03C0u);            /* RET */
}

/* 64-byte frame prologue/epilogue saving X29, X30, X19, X20, X21, X22, X23 */
static inline void em_enter (EMIT *e, uint32 uflag_valid)
{
    em (e, 0xA9BC7BFDu);            /* STP X29, X30, [SP, #-64]! */
    em (e, 0xA90153F3u);            /* STP X19, X20, [SP, #16]   */
    em (e, 0xA9025BF5u);            /* STP X21, X22, [SP, #32]   */
    em (e, 0xF9001BF7u);            /* STR X23, [SP, #48]        */
    em_mov_x (e, A64_X19, A64_X0);  /* X19 = ctx */
    em_movz_w (e, A64_W20, 0, 0);   /* W20 = insn_count */
    em_ldr_x (e, A64_X21, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_rd));
    em_ldr_x (e, A64_X22, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_wr));
    em_movz_w (e, A64_W23, uflag_valid, 0);
}

static inline void em_leave (EMIT *e)
{
    em_mov_w (e, A64_W0, A64_W20);  /* return W20 */
    em (e, 0xF9401BF7u);            /* LDR X23, [SP, #48]        */
    em (e, 0xA9425BF5u);            /* LDP X21, X22, [SP, #32]   */
    em (e, 0xA94153F3u);            /* LDP X19, X20, [SP, #16]   */
    em (e, 0xA8C47BFDu);            /* LDP X29, X30, [SP], #64   */
    em (e, 0xD65F03C0u);            /* RET */
}

static inline uint32 reg_off32 (int r)
{
    return (uint32)offsetof (X86_CPU_CTX, er) + (uint32)(r & 7) * 4u;
}

static inline uint32 reg_off16 (int r)
{
    return reg_off32 (r);
}

static inline uint32 reg_off8 (int r)
{
    return (uint32)offsetof (X86_CPU_CTX, er) + (uint32)(r & 3) * 4u + (uint32)((r >= 4) ? 1u : 0u);
}

/* =========================================================================
 * Exact C ALU / Shift Helpers (for 8-bit, 16-bit, ADC/SBB, and shifts)
 * ========================================================================= */
static const uint8 jit_parity[16] = {
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4
};

static inline uint32 jit_par8 (uint8 v)
{
    return jit_parity[(v ^ (v >> 4)) & 0x0Fu];
}

static uint8 jit_alu8_helper (X86_CPU_CTX *ctx, uint32 op, uint32 a32, uint32 b32)
{
    uint8 a = (uint8)a32;
    uint8 b = (uint8)b32;
    uint32 res = 0;
    uint32 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0: /* ADD */
        res = (uint32)a + b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFu) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 1: /* OR */
        res = (uint32)(a | b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 2: /* ADC */
        res = (uint32)a + b + cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFu) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 3: /* SBB */
        res = (uint32)a - b - cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if ((uint32)a < (uint32)b + cf_in) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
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
        if (((a ^ b) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 6: /* XOR */
        res = (uint32)(a ^ b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    default:
        return a;
    }
    uint8 r8 = (uint8)res;
    ctx->eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r8 == 0)     ctx->eflags |= FL_ZF;
    if (r8 & 0x80u)  ctx->eflags |= FL_SF;
    ctx->eflags |= jit_par8 (r8);
    return (op == 7) ? a : r8;
}

static uint16 jit_alu16_helper (X86_CPU_CTX *ctx, uint32 op, uint32 a32, uint32 b32)
{
    uint16 a = (uint16)a32;
    uint16 b = (uint16)b32;
    uint32 res = 0;
    uint32 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0:
        res = (uint32)a + b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 1:
        res = (uint32)(a | b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 2:
        res = (uint32)a + b + cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 3:
        res = (uint32)a - b - cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if ((uint32)a < (uint32)b + cf_in) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 4:
        res = (uint32)(a & b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 5:
    case 7:
        res = (uint32)a - b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 6:
        res = (uint32)(a ^ b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 8: /* INC: preserves CF */
        res = (uint32)a + 1u;
        ctx->eflags &= ~(FL_OF | FL_AF);
        if (((a ^ 1u ^ 0xFFFFu) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ 1u ^ res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 9: /* DEC: preserves CF */
        res = (uint32)a - 1u;
        ctx->eflags &= ~(FL_OF | FL_AF);
        if (((a ^ 1u) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ 1u ^ res) & 0x10u) ctx->eflags |= FL_AF;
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

/* Exact 8-bit shift/rotate helper matching [INTEL-SDM] flag semantics. */
static uint8 jit_shift8_helper (X86_CPU_CTX *ctx, uint32 sub, uint32 v32, uint32 cnt)
{
    uint8 v = (uint8)v32;
    cnt &= 31u;
    if (cnt == 0u)
        return v;
    uint32 r = v;
    uint32 cf = (ctx->eflags & FL_CF) ? 1u : 0u;
    uint32 of = 0u;
    uint32 c;
    switch (sub & 7u) {
    case 0: /* ROL */
        c = cnt & 7u;
        r = (c == 0u) ? v : (((uint32)v << c) | ((uint32)v >> (8u - c))) & 0xFFu;
        cf = r & 1u;
        of = ((r >> 7) ^ cf) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint8)r;
    case 1: /* ROR */
        c = cnt & 7u;
        r = (c == 0u) ? v : (((uint32)v >> c) | ((uint32)v << (8u - c))) & 0xFFu;
        cf = (r >> 7) & 1u;
        of = ((r >> 7) ^ (r >> 6)) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint8)r;
    case 2: /* RCL */
        c = cnt % 9u;
        r = v;
        for (uint32 i = 0; i < c; i++) {
            uint32 ncf = (r >> 7) & 1u;
            r = ((r << 1) | cf) & 0xFFu;
            cf = ncf;
        }
        of = ((r >> 7) ^ cf) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint8)r;
    case 3: /* RCR */
        c = cnt % 9u;
        of = ((v >> 7) ^ cf) & 1u;
        r = v;
        for (uint32 i = 0; i < c; i++) {
            uint32 ncf = r & 1u;
            r = ((r >> 1) | (cf << 7)) & 0xFFu;
            cf = ncf;
        }
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint8)r;
    case 4:
    case 6: /* SHL/SAL */
        if (cnt > 8u) {
            cf = 0u;
            r = 0u;
            of = 0u;
        } else {
            cf = ((uint32)v >> (8u - cnt)) & 1u;
            r = ((uint32)v << cnt) & 0xFFu;
            of = ((r >> 7) ^ cf) & 1u;
        }
        break;
    case 5: /* SHR */
        if (cnt > 8u) {
            cf = 0u;
            r = 0u;
        } else {
            cf = ((uint32)v >> (cnt - 1u)) & 1u;
            r = (uint32)v >> cnt;
        }
        of = (v >> 7) & 1u;
        break;
    case 7: /* SAR */
        if (cnt >= 8u) {
            cf = (v >> 7) & 1u;
            r = cf ? 0xFFu : 0u;
        } else {
            cf = ((uint32)v >> (cnt - 1u)) & 1u;
            r = (uint32)((int32)(int8)v >> cnt) & 0xFFu;
        }
        of = 0u;
        break;
    default:
        return v;
    }
    ctx->eflags &= ~(FL_CF | FL_OF | FL_SF | FL_ZF | FL_PF);
    if (cf)              ctx->eflags |= FL_CF;
    if (cnt == 1u && of) ctx->eflags |= FL_OF;
    if (r == 0u)         ctx->eflags |= FL_ZF;
    if (r & 0x80u)       ctx->eflags |= FL_SF;
    ctx->eflags |= jit_par8 ((uint8)r);
    return (uint8)r;
}

/* Exact 16-bit shift/rotate helper matching [INTEL-SDM] flag semantics. */
static uint16 jit_shift16_helper (X86_CPU_CTX *ctx, uint32 sub, uint32 v32, uint32 cnt)
{
    uint16 v = (uint16)v32;
    cnt &= 31u;
    if (cnt == 0u)
        return v;
    uint32 r = v;
    uint32 cf = (ctx->eflags & FL_CF) ? 1u : 0u;
    uint32 of = 0u;
    uint32 c;
    switch (sub & 7u) {
    case 0: /* ROL */
        c = cnt & 15u;
        r = (c == 0u) ? v : (((uint32)v << c) | ((uint32)v >> (16u - c))) & 0xFFFFu;
        cf = r & 1u;
        of = ((r >> 15) ^ cf) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint16)r;
    case 1: /* ROR */
        c = cnt & 15u;
        r = (c == 0u) ? v : (((uint32)v >> c) | ((uint32)v << (16u - c))) & 0xFFFFu;
        cf = (r >> 15) & 1u;
        of = ((r >> 15) ^ (r >> 14)) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint16)r;
    case 2: /* RCL */
        c = cnt % 17u;
        r = v;
        for (uint32 i = 0; i < c; i++) {
            uint32 ncf = (r >> 15) & 1u;
            r = ((r << 1) | cf) & 0xFFFFu;
            cf = ncf;
        }
        of = ((r >> 15) ^ cf) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint16)r;
    case 3: /* RCR */
        c = cnt % 17u;
        of = ((v >> 15) ^ cf) & 1u;
        r = v;
        for (uint32 i = 0; i < c; i++) {
            uint32 ncf = r & 1u;
            r = ((r >> 1) | (cf << 15)) & 0xFFFFu;
            cf = ncf;
        }
        ctx->eflags = (ctx->eflags & ~(FL_CF | (cnt == 1u ? FL_OF : 0u))) |
                      (cf ? FL_CF : 0u) | ((cnt == 1u && of) ? FL_OF : 0u);
        return (uint16)r;
    case 4:
    case 6: /* SHL/SAL */
        if (cnt > 16u) {
            cf = 0u;
            r = 0u;
            of = 0u;
        } else {
            cf = ((uint32)v >> (16u - cnt)) & 1u;
            r = ((uint32)v << cnt) & 0xFFFFu;
            of = ((r >> 15) ^ cf) & 1u;
        }
        break;
    case 5: /* SHR */
        if (cnt > 16u) {
            cf = 0u;
            r = 0u;
        } else {
            cf = ((uint32)v >> (cnt - 1u)) & 1u;
            r = (uint32)v >> cnt;
        }
        of = (v >> 15) & 1u;
        break;
    case 7: /* SAR */
        if (cnt >= 16u) {
            cf = (v >> 15) & 1u;
            r = cf ? 0xFFFFu : 0u;
        } else {
            cf = ((uint32)v >> (cnt - 1u)) & 1u;
            r = (uint32)((int32)(int16)v >> cnt) & 0xFFFFu;
        }
        of = 0u;
        break;
    default:
        return v;
    }
    ctx->eflags &= ~(FL_CF | FL_OF | FL_SF | FL_ZF | FL_PF);
    if (cf)              ctx->eflags |= FL_CF;
    if (cnt == 1u && of) ctx->eflags |= FL_OF;
    if (r == 0u)         ctx->eflags |= FL_ZF;
    if (r & 0x8000u)     ctx->eflags |= FL_SF;
    ctx->eflags |= jit_par8 ((uint8)r);
    return (uint16)r;
}

static uint8 jit_alu8_incdec_helper (X86_CPU_CTX *ctx, uint32 is_dec, uint32 a32)
{
    uint32 saved_cf = ctx->eflags & FL_CF;
    uint8 res = jit_alu8_helper (ctx, is_dec ? 5u : 0u, a32, 1u);
    ctx->eflags = (ctx->eflags & ~FL_CF) | saved_cf;
    return res;
}

static uint32 jit_alu32_helper (X86_CPU_CTX *ctx, uint32 op, uint32 a, uint32 b)
{
    t_uint64 res = 0;
    t_uint64 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0: /* ADD */
        res = (t_uint64)a + b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFFFFFu) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 1: /* OR */
        res = (t_uint64)(a | b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 2: /* ADC */
        res = (t_uint64)a + b + cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFFFFFu) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 3: /* SBB */
        res = (t_uint64)a - b - cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if ((t_uint64)a < (t_uint64)b + cf_in) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 4: /* AND */
        res = (t_uint64)(a & b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    case 5: /* SUB */
    case 7: /* CMP */
        res = (t_uint64)a - b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        break;
    case 6: /* XOR */
        res = (t_uint64)(a ^ b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        break;
    default:
        return a;
    }
    uint32 r = (uint32)res;
    ctx->eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r == 0)          ctx->eflags |= FL_ZF;
    if (r & 0x80000000u) ctx->eflags |= FL_SF;
    ctx->eflags |= jit_par8 ((uint8)r);
    return r;
}

static uint32 jit_shift32_helper (X86_CPU_CTX *ctx, uint32 sub, uint32 v, uint32 cnt)
{
    cnt &= 31u;
    if (cnt == 0)
        return v;
    uint32 r = v;
    uint32 cf = 0;
    uint32 of = 0;
    switch (sub) {
    case 0: /* ROL */
        r = (v << cnt) | (v >> (32u - cnt));
        cf = r & 1u;
        of = ((r >> 31) ^ cf) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | FL_OF)) | (cf ? FL_CF : 0u) | (of ? FL_OF : 0u);
        return r;
    case 1: /* ROR */
        r = (v >> cnt) | (v << (32u - cnt));
        cf = (r >> 31) & 1u;
        of = ((r >> 31) ^ (r >> 30)) & 1u;
        ctx->eflags = (ctx->eflags & ~(FL_CF | FL_OF)) | (cf ? FL_CF : 0u) | (of ? FL_OF : 0u);
        return r;
    case 4:
    case 6: /* SHL */
        cf = (v >> (32u - cnt)) & 1u;
        r = v << cnt;
        of = ((r >> 31) ^ cf) & 1u;
        break;
    case 5: /* SHR */
        cf = (v >> (cnt - 1u)) & 1u;
        r = v >> cnt;
        of = (v >> 31) & 1u;
        break;
    case 7: /* SAR */
        cf = (v >> (cnt - 1u)) & 1u;
        r = (uint32)((int32)v >> cnt);
        of = 0;
        break;
    default:
        return v;
    }
    ctx->eflags &= ~(FL_CF | FL_OF | FL_SF | FL_ZF | FL_PF);
    if (cf)              ctx->eflags |= FL_CF;
    if (cnt == 1u && of) ctx->eflags |= FL_OF;
    if (r == 0)          ctx->eflags |= FL_ZF;
    if (r & 0x80000000u) ctx->eflags |= FL_SF;
    ctx->eflags |= jit_par8 ((uint8)r);
    return r;
}

static uint32 jit_imul32_helper (X86_CPU_CTX *ctx, uint32 a, uint32 b)
{
    t_int64 prod = (t_int64)(int32)a * (t_int64)(int32)b;
    uint32 r = (uint32)prod;
    ctx->eflags &= ~(FL_CF | FL_OF);
    if ((t_int64)(int32)r != prod)
        ctx->eflags |= (FL_CF | FL_OF);
    return r;
}

static inline void jit_rep_stos_page_chunk (uint8 *dst, uint32 eax, uint32 sz, uint32 elems)
{
    if (sz == 1u || eax == 0u) {
        memset (dst, (int)(eax & 0xFFu), (size_t)elems * sz);
    } else {
        for (uint32 k = 0; k < elems; k++)
            memcpy (dst + k * 4u, &eax, 4u);
    }
}

static void jit_rep_str32_helper (X86_CPU_CTX *ctx, uint32 op, uint32 insn_eip)
{
    uint32 cnt = ctx->er[REG_CX];
    if (cnt == 0)
        return;
    ctx->step_eip = insn_eip;
    ctx->eip      = insn_eip;
    ctx->step_esp = ctx->er[REG_SP];
    int32 step = (ctx->eflags & FL_DF) ? -1 : 1;
    uint32 sz = (op == 0xA5u || op == 0xABu) ? 4u : 1u;
    int32 delta = step * (int32)sz;
    uint32 cpl_bit = (((ctx->seg[SEG_CS] & 3u) == 3u) ? 2u : 0u) | 1u;

    if (op == 0xAAu || op == 0xABu) { /* REP STOSB / STOSD */
        uint32 eax = ctx->er[REG_AX];
        uint32 edi = ctx->er[REG_DI];
        while (cnt > 0) {
            uint32 off = edi & 0xFFFu;
            if (step > 0 && (sz == 1u || (off & 3u) == 0u)) {
                X86_TLB_ENTRY *e = &ctx->tlb_wr[(edi >> 12) & (X86_TLB_ENTRIES - 1u)];
                if (e->tag == ((edi & 0xFFFFF000u) | cpl_bit)) {
                    uint32 max_e = (0x1000u - off) / sz;
                    uint32 chunk = (cnt < max_e) ? cnt : max_e;
                    jit_rep_stos_page_chunk (e->host_base + off, eax, sz, chunk);
                    edi += chunk * sz;
                    cnt -= chunk;
                    ctx->er[REG_DI] = edi;
                    ctx->er[REG_CX] = cnt;
                    continue;
                }
                /* Miss: write 1 element first (handles #PF/MMIO/dirty-bit and refills TLB if non-code RAM) */
                if (sz == 4u) x86_jit_mem_wr32 (ctx, edi, eax);
                else          x86_jit_mem_wr8  (ctx, edi, (uint8)eax);
                edi += sz;
                cnt -= 1u;
                ctx->er[REG_DI] = edi;
                ctx->er[REG_CX] = cnt;
                /* If still uncached (e.g. code page), chunk remaining 4KB page + single SMC range inval */
                if (cnt > 0u && (edi & 0xFFFu) != 0u && e->tag != ((edi & 0xFFFFF000u) | cpl_bit)) {
                    uint32 pa = 0;
                    uint32 rem_e = (0x1000u - (edi & 0xFFFu)) / sz;
                    uint32 chunk = (cnt < rem_e) ? cnt : rem_e;
                    uint32 nbytes = chunk * sz;
                    if (chunk > 0u && x86_lin_translate_nofault (ctx, edi, &pa) &&
                        x86_sys.mem != NULL && pa < x86_sys.mem_size &&
                        nbytes <= x86_sys.mem_size - pa &&
                        (pa + nbytes <= 0xA0000u || pa >= 0x100000u)) {
                        jit_rep_stos_page_chunk (x86_sys.mem + pa, eax, sz, chunk);
                        x86_jit_invalidate_phys_range (pa, nbytes);
                        edi += nbytes;
                        cnt -= chunk;
                        ctx->er[REG_DI] = edi;
                        ctx->er[REG_CX] = cnt;
                    }
                }
                continue;
            }
            if (sz == 4u) x86_jit_mem_wr32 (ctx, edi, eax);
            else          x86_jit_mem_wr8  (ctx, edi, (uint8)eax);
            edi = (uint32)((int32)edi + delta);
            cnt--;
            ctx->er[REG_DI] = edi;
            ctx->er[REG_CX] = cnt;
        }
        return;
    }

    /* REP MOVSB / MOVSD */
    uint32 esi = ctx->er[REG_SI];
    uint32 edi = ctx->er[REG_DI];
    while (cnt > 0) {
        if (step > 0) {
            uint32 soff = esi & 0xFFFu;
            uint32 doff = edi & 0xFFFu;
            X86_TLB_ENTRY *er = &ctx->tlb_rd[(esi >> 12) & (X86_TLB_ENTRIES - 1u)];
            X86_TLB_ENTRY *ew = &ctx->tlb_wr[(edi >> 12) & (X86_TLB_ENTRIES - 1u)];
            if (er->tag == ((esi & 0xFFFFF000u) | cpl_bit) &&
                ew->tag == ((edi & 0xFFFFF000u) | cpl_bit)) {
                uint32 sr = 0x1000u - soff;
                uint32 dr = 0x1000u - doff;
                uint32 avail = (sr < dr) ? sr : dr;
                uint32 elems = (sz == 4u) ? (avail >> 2) : avail;
                if (elems > 0) {
                    if (elems > cnt) elems = cnt;
                    uint32 nbytes = elems * sz;
                    /* Avoid aliasing corruption if src and dst overlap inside same page */
                    if (er->host_base != ew->host_base || doff + nbytes <= soff || soff + nbytes <= doff) {
                        memcpy (ew->host_base + doff, er->host_base + soff, nbytes);
                        esi += nbytes;
                        edi += nbytes;
                        cnt -= elems;
                        ctx->er[REG_SI] = esi;
                        ctx->er[REG_DI] = edi;
                        ctx->er[REG_CX] = cnt;
                        continue;
                    }
                }
            } else if (sz == 1u || ((soff & 3u) == 0u && (doff & 3u) == 0u)) {
                /* Miss: move 1 element first to handle faults/dirty-bits/TLB fill */
                if (sz == 4u) {
                    uint32 v = x86_jit_mem_rd32 (ctx, esi);
                    x86_jit_mem_wr32 (ctx, edi, v);
                } else {
                    uint8 v = x86_jit_mem_rd8 (ctx, esi);
                    x86_jit_mem_wr8 (ctx, edi, v);
                }
                esi += sz;
                edi += sz;
                cnt -= 1u;
                ctx->er[REG_SI] = esi;
                ctx->er[REG_DI] = edi;
                ctx->er[REG_CX] = cnt;
                /* If dest is a code page (tlb_wr still uncached), chunk remaining 4KB page + 1 SMC range inval */
                if (cnt > 0u && (esi & 0xFFFu) != 0u && (edi & 0xFFFu) != 0u &&
                    ew->tag != ((edi & 0xFFFFF000u) | cpl_bit)) {
                    uint32 spa = 0, dpa = 0;
                    uint32 sr = 0x1000u - (esi & 0xFFFu);
                    uint32 dr = 0x1000u - (edi & 0xFFFu);
                    uint32 avail = (sr < dr) ? sr : dr;
                    uint32 elems = (sz == 4u) ? (avail >> 2) : avail;
                    if (elems > cnt) elems = cnt;
                    uint32 nbytes = elems * sz;
                    if (elems > 0u &&
                        x86_lin_translate_nofault (ctx, esi, &spa) &&
                        x86_lin_translate_nofault (ctx, edi, &dpa) &&
                        x86_sys.mem != NULL &&
                        spa < x86_sys.mem_size && nbytes <= x86_sys.mem_size - spa &&
                        dpa < x86_sys.mem_size && nbytes <= x86_sys.mem_size - dpa &&
                        (spa + nbytes <= 0xA0000u || spa >= 0x100000u) &&
                        (dpa + nbytes <= 0xA0000u || dpa >= 0x100000u) &&
                        (dpa + nbytes <= spa || spa + nbytes <= dpa)) {
                        memcpy (x86_sys.mem + dpa, x86_sys.mem + spa, nbytes);
                        x86_jit_invalidate_phys_range (dpa, nbytes);
                        esi += nbytes;
                        edi += nbytes;
                        cnt -= elems;
                        ctx->er[REG_SI] = esi;
                        ctx->er[REG_DI] = edi;
                        ctx->er[REG_CX] = cnt;
                    }
                }
                continue;
            }
        }
        if (sz == 4u) {
            uint32 v = x86_jit_mem_rd32 (ctx, esi);
            x86_jit_mem_wr32 (ctx, edi, v);
        } else {
            uint8 v = x86_jit_mem_rd8 (ctx, esi);
            x86_jit_mem_wr8 (ctx, edi, v);
        }
        esi = (uint32)((int32)esi + delta);
        edi = (uint32)((int32)edi + delta);
        cnt--;
        ctx->er[REG_SI] = esi;
        ctx->er[REG_DI] = edi;
        ctx->er[REG_CX] = cnt;
    }
}

/* =========================================================================
 * Inline ARM64 Codegen Primitives for 32-Bit Protected Mode
 * ========================================================================= */

/* [C15] Snapshot pre-instruction EFLAGS across memory-destination RMW ops so
 * a demand-page/COW #PF on the store restarts with original EFLAGS (e.g. CF). */
static inline void em_save_step_eflags (EMIT *e)
{
    em_ldr_w (e, A64_W13, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
    em_str_w (e, A64_W13, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eflags));
    em_movz_w (e, A64_W13, 1u, 0u);
    em_str_w (e, A64_W13, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eflags_valid));
}

static inline void em_clear_step_eflags (EMIT *e)
{
    em_str_w (e, A64_WZR, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eflags_valid));
}

static inline void em_smc_set (EMIT *e, uint32 next_eip, uint32 esp_sub)
{
    e->smc_next_eip = next_eip;
    e->smc_esp_sub  = esp_sub;
}

/* [C14] Emit same-block SMC check after a helper-based store (RM16) */
static void em_smc_check_exit (EMIT *e, uint32 pg, uint32 cur_pgen, uint32 next_eip)
{
    if (pg >= JIT_BITMAP_PAGES || !e->exit_patches ||
        !e->n_exit_patches || (*e->n_exit_patches) + 4u >= e->max_exit_patches)
        return;
    em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)&jit_page_gen[pg]);
    em_ldr_w (e, A64_W12, A64_X11, 0u);
    em_mov_imm32 (e, A64_W13, cur_pgen);
    em_subs_w (e, A64_WZR, A64_W12, A64_W13);
    uint32 b_ok = em_bcond_placeholder (e, A64_EQ);
    em_add_w_imm (e, A64_W20, A64_W20, 1u);
    em_mov_imm32 (e, A64_W9, next_eip);
    em_str_w (e, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eip));
    e->exit_patches[(*e->n_exit_patches)++] = em_b_placeholder (e);
    em_patch_bcond (e, b_ok, e->n);
}

/* Emit inline Software TLB memory load: linear addr in W9 -> value in dst_w.
 * Preserves W9 (if dst_w != W9). Clobbers W0-W3, W11-W15, X11-X15. */
static void em_tlb_load_ex (EMIT *e, uint32 dst_w, uint32 size, uint32 insn_eip, t_bool pinned)
{
    uint32 b_cross = 0;
    if (size > 1u) {
        em_ubfx_w (e, A64_W11, A64_W9, 0u, 12u);
        em_subs_w_imm (e, A64_WZR, A64_W11, 0x1000u - size);
        b_cross = em_bcond_placeholder (e, A64_HI);
    } else {
        em_ubfx_w (e, A64_W11, A64_W9, 0u, 12u);
    }
    em_ubfx_w (e, A64_W12, A64_W9, 12u, 12u);           /* idx = (lin>>12)&0xFFF */
    em_add_x_lsl4 (e, A64_X13, A64_X21, A64_X12);       /* &tlb_rd[idx] */
    em_ldr_w (e, A64_W14, A64_X13, 0u);                 /* e->tag */
    em_sub_w (e, A64_W15, A64_W9, A64_W11);             /* lin & ~0xFFF */
    em_orr_w (e, A64_W15, A64_W15, A64_W23);            /* want_tag */
    em_subs_w (e, A64_WZR, A64_W14, A64_W15);
    uint32 b_miss = em_bcond_placeholder (e, A64_NE);

    /* Fast path: direct host RAM load ([B6] ordered LDAR on aligned SMP loads, zero cost on UP) */
    em_ldr_x (e, A64_X14, A64_X13, 8u);                 /* host_base */
    if (!e->smp_tso) {
        if (size == 1u)      em_ldrb_reg (e, dst_w, A64_X14, A64_X11);
        else if (size == 2u) em_ldrh_reg (e, dst_w, A64_X14, A64_X11);
        else                 em_ldr_w_reg (e, dst_w, A64_X14, A64_X11);
    } else if (size == 1u) {
        em_add_x_uxtw (e, A64_X15, A64_X14, A64_W11);
        em_ldarb (e, dst_w, A64_X15);
    } else {
        if (size == 2u) em_tst_w_imm1 (e, A64_W11);
        else            em_tst_w_imm3 (e, A64_W11);
        uint32 b_unalign = em_bcond_placeholder (e, A64_NE);
        em_add_x_uxtw (e, A64_X15, A64_X14, A64_W11);
        if (size == 2u) em_ldarh (e, dst_w, A64_X15);
        else            em_ldar_w (e, dst_w, A64_X15);
        uint32 b_al_done = em_b_placeholder (e);
        em_patch_bcond (e, b_unalign, e->n);
        if (size == 2u) em_ldrh_reg (e, dst_w, A64_X14, A64_X11);
        else            em_ldr_w_reg (e, dst_w, A64_X14, A64_X11);
        em_dmb_ish (e);
        em_patch_b (e, b_al_done, e->n);
    }
    uint32 b_done = em_b_placeholder (e);

    /* Slow path: record fault recovery state and call C helper */
    uint32 slow_lbl = e->n;
    if (size > 1u)
        em_patch_bcond (e, b_cross, slow_lbl);
    em_patch_bcond (e, b_miss, slow_lbl);

    if (pinned)
        em_pin_spill_all (e);
    em_mov_imm32 (e, A64_W11, insn_eip);
    em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eip));
    em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, eip));
    if (pinned) {
        em_str_w (e, A64_W28, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_esp));
    } else {
        em_ldr_w (e, A64_W11, A64_X19, reg_off32 (REG_SP));
        em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_esp));
    }

    em_mov_x (e, A64_X0, A64_X19);
    em_mov_w (e, A64_W1, A64_W9);
    t_uint64 fn = (size == 1u) ? (t_uint64)(uintptr_t)x86_jit_mem_rd8 :
                  (size == 2u) ? (t_uint64)(uintptr_t)x86_jit_mem_rd16 :
                                 (t_uint64)(uintptr_t)x86_jit_mem_rd32;
    em_mov_x_imm64 (e, A64_X11, fn);
    em_blr (e, A64_X11);
    if (pinned)
        em_pin_reload_caller (e);
    if (dst_w != A64_W0)
        em_mov_w (e, dst_w, A64_W0);

    em_patch_b (e, b_done, e->n);
}

static inline void em_tlb_load (EMIT *e, uint32 dst_w, uint32 size, uint32 insn_eip)
{
    em_tlb_load_ex (e, dst_w, size, insn_eip, FALSE);
}

static inline void em_tlb_load_pin (EMIT *e, uint32 dst_w, uint32 size, uint32 insn_eip)
{
    em_tlb_load_ex (e, dst_w, size, insn_eip, TRUE);
}

/* Emit inline Software TLB memory store: linear addr in W9, value in val_w.
 * Preserves val_w by staging into W10 before touching W11-W15.
 * Clobbers W0-W3, W10-W15, X11-X15. */
static void em_tlb_store_ex (EMIT *e, uint32 val_w, uint32 size, uint32 insn_eip, t_bool pinned)
{
    if (val_w != A64_W10) {
        em_mov_w (e, A64_W10, val_w);
        val_w = A64_W10;
    }
    uint32 b_cross = 0;
    if (size > 1u) {
        em_ubfx_w (e, A64_W11, A64_W9, 0u, 12u);
        em_subs_w_imm (e, A64_WZR, A64_W11, 0x1000u - size);
        b_cross = em_bcond_placeholder (e, A64_HI);
    } else {
        em_ubfx_w (e, A64_W11, A64_W9, 0u, 12u);
    }
    em_ubfx_w (e, A64_W12, A64_W9, 12u, 12u);
    em_add_x_lsl4 (e, A64_X13, A64_X22, A64_X12);       /* &tlb_wr[idx] */
    em_ldr_w (e, A64_W14, A64_X13, 0u);
    em_sub_w (e, A64_W15, A64_W9, A64_W11);
    em_orr_w (e, A64_W15, A64_W15, A64_W23);
    em_subs_w (e, A64_WZR, A64_W14, A64_W15);
    uint32 b_miss = em_bcond_placeholder (e, A64_NE);

    /* Fast path: direct host RAM store (never a JIT code page; [B6] STLR on SMP) */
    em_ldr_x (e, A64_X14, A64_X13, 8u);
    if (!e->smp_tso) {
        if (size == 1u)      em_strb_reg (e, val_w, A64_X14, A64_X11);
        else if (size == 2u) em_strh_reg (e, val_w, A64_X14, A64_X11);
        else                 em_str_w_reg (e, val_w, A64_X14, A64_X11);
    } else if (size == 1u) {
        em_add_x_uxtw (e, A64_X15, A64_X14, A64_W11);
        em_stlrb (e, val_w, A64_X15);
    } else {
        if (size == 2u) em_tst_w_imm1 (e, A64_W11);
        else            em_tst_w_imm3 (e, A64_W11);
        uint32 b_unalign = em_bcond_placeholder (e, A64_NE);
        em_add_x_uxtw (e, A64_X15, A64_X14, A64_W11);
        if (size == 2u) em_stlrh (e, val_w, A64_X15);
        else            em_stlr_w (e, val_w, A64_X15);
        uint32 b_al_done = em_b_placeholder (e);
        em_patch_bcond (e, b_unalign, e->n);
        if (size == 2u) em_strh_reg (e, val_w, A64_X14, A64_X11);
        else            em_str_w_reg (e, val_w, A64_X14, A64_X11);
        em_dmb_ish (e);
        em_patch_b (e, b_al_done, e->n);
    }
    uint32 b_done = em_b_placeholder (e);

    /* Slow path */
    uint32 slow_lbl = e->n;
    if (size > 1u)
        em_patch_bcond (e, b_cross, slow_lbl);
    em_patch_bcond (e, b_miss, slow_lbl);

    if (pinned)
        em_pin_spill_all (e);
    em_mov_imm32 (e, A64_W11, insn_eip);
    em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eip));
    em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, eip));
    if (pinned) {
        em_str_w (e, A64_W28, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_esp));
    } else {
        em_ldr_w (e, A64_W11, A64_X19, reg_off32 (REG_SP));
        em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_esp));
    }

    em_mov_x (e, A64_X0, A64_X19);
    em_mov_w (e, A64_W1, A64_W9);
    em_mov_w (e, A64_W2, val_w);
    t_uint64 fn = (size == 1u) ? (t_uint64)(uintptr_t)x86_jit_mem_wr8 :
                  (size == 2u) ? (t_uint64)(uintptr_t)x86_jit_mem_wr16 :
                                 (t_uint64)(uintptr_t)x86_jit_mem_wr32;
    em_mov_x_imm64 (e, A64_X11, fn);
    em_blr (e, A64_X11);
    if (pinned)
        em_pin_reload_caller (e);
    /* [C14] Same-block store SMC check: slow-path store to our own code page
     * bumps jit_page_gen[smc_pg]; exit cleanly to next_eip so patched bytes run. */
    if (e->smc_pg < JIT_BITMAP_PAGES && e->smc_next_eip != 0xFFFFFFFFu &&
        e->exit_patches && e->n_exit_patches && (*e->n_exit_patches) + 4u < e->max_exit_patches) {
        em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)&jit_page_gen[e->smc_pg]);
        em_ldr_w (e, A64_W12, A64_X11, 0u);
        em_mov_imm32 (e, A64_W13, e->smc_pgen);
        em_subs_w (e, A64_WZR, A64_W12, A64_W13);
        uint32 b_smc_ok = em_bcond_placeholder (e, A64_EQ);
        if (pinned && e->smc_esp_sub != 0u)
            em_sub_w_imm (e, A64_W28, A64_W28, e->smc_esp_sub);
        em_str_w (e, A64_WZR, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eflags_valid));
        em_add_w_imm (e, A64_W20, A64_W20, 1u);
        em_mov_imm32 (e, A64_W10, e->smc_next_eip);
        em_str_w (e, A64_W10, A64_X19, (uint32)offsetof (X86_CPU_CTX, eip));
        e->exit_patches[(*e->n_exit_patches)++] = em_b_placeholder (e);
        em_patch_bcond (e, b_smc_ok, e->n);
    }
    e->smc_next_eip = 0xFFFFFFFFu;
    e->smc_esp_sub  = 0u;

    em_patch_b (e, b_done, e->n);
}

static inline void em_tlb_store (EMIT *e, uint32 val_w, uint32 size, uint32 insn_eip)
{
    em_tlb_store_ex (e, val_w, size, insn_eip, FALSE);
}

static inline void em_tlb_store_pin (EMIT *e, uint32 val_w, uint32 size, uint32 insn_eip)
{
    em_tlb_store_ex (e, val_w, size, insn_eip, TRUE);
}

/* Inline 32-bit EFLAGS update for logical ops (AND/OR/XOR/TEST):
 * result in res_w, clears CF/OF/AF, updates SF/ZF/PF. Clobbers W13-W15. */
static void em_flags_logic32 (EMIT *e, uint32 res_w)
{
    uint32 eflags_off = (uint32)offsetof (X86_CPU_CTX, eflags);
    em_ldr_w (e, A64_W13, A64_X19, eflags_off);
    em_mov_imm32 (e, A64_W14, FL_CF | FL_PF | FL_AF | FL_ZF | FL_SF | FL_OF);
    em_bic_w (e, A64_W13, A64_W13, A64_W14);

    /* ZF (bit 6) and SF (bit 7) */
    em_subs_w_imm (e, A64_WZR, res_w, 0u);
    em_cset_w (e, A64_W14, A64_EQ);
    em_lsl_w_imm (e, A64_W14, A64_W14, 6u);
    em_orr_w (e, A64_W13, A64_W13, A64_W14);

    em_lsr_w_imm (e, A64_W14, res_w, 31u);
    em_lsl_w_imm (e, A64_W14, A64_W14, 7u);
    em_orr_w (e, A64_W13, A64_W13, A64_W14);

    /* PF (bit 2): even parity of low byte via 0x9669 lookup */
    em_lsr_w_imm (e, A64_W15, res_w, 4u);
    em_eor_w (e, A64_W15, A64_W15, res_w);
    em_ubfx_w (e, A64_W15, A64_W15, 0u, 4u);
    em_movz_w (e, A64_W14, 0x9669u, 0u);
    em_lsrv_w (e, A64_W14, A64_W14, A64_W15);
    em_ubfx_w (e, A64_W14, A64_W14, 0u, 1u);
    em_lsl_w_imm (e, A64_W14, A64_W14, 2u);
    em_orr_w (e, A64_W13, A64_W13, A64_W14);

    em_str_w (e, A64_W13, A64_X19, eflags_off);
}

/* Inline 32-bit ADD/SUB/CMP/INC/DEC with exact x86 EFLAGS.
 * a in a_w, b in b_w, result written to res_w (may alias a_w? No, keep res_w distinct).
 * op: 0=ADD, 5=SUB, 7=CMP, 8=INC (preserve CF), 9=DEC (preserve CF).
 * Clobbers W13, W14, W15. */
static void em_alu32_arith (EMIT *e, int op, uint32 res_w, uint32 a_w, uint32 b_w)
{
    uint32 eflags_off = (uint32)offsetof (X86_CPU_CTX, eflags);
    t_bool is_sub = (op == 5 || op == 7 || op == 9);
    t_bool keep_cf = (op == 8 || op == 9);

    if (is_sub)
        em_subs_w (e, res_w, a_w, b_w);
    else
        em_adds_w (e, res_w, a_w, b_w);

    /* Capture NZCV immediately before any other flag-setting insn */
    em_cset_w (e, A64_W14, A64_VS);             /* OF */
    em_lsl_w_imm (e, A64_W14, A64_W14, 11u);
    em_cset_w (e, A64_W15, A64_EQ);             /* ZF */
    em_lsl_w_imm (e, A64_W15, A64_W15, 6u);
    em_orr_w (e, A64_W14, A64_W14, A64_W15);
    em_cset_w (e, A64_W15, A64_MI);             /* SF */
    em_lsl_w_imm (e, A64_W15, A64_W15, 7u);
    em_orr_w (e, A64_W14, A64_W14, A64_W15);
    if (!keep_cf) {
        em_cset_w (e, A64_W15, is_sub ? A64_CC : A64_CS); /* CF */
        em_orr_w (e, A64_W14, A64_W14, A64_W15);
    }

    /* AF (bit 4): (a ^ b ^ res) & 0x10 */
    em_eor_w (e, A64_W15, a_w, b_w);
    em_eor_w (e, A64_W15, A64_W15, res_w);
    em_movz_w (e, A64_W13, FL_AF, 0u);
    em_and_w (e, A64_W15, A64_W15, A64_W13);
    em_orr_w (e, A64_W14, A64_W14, A64_W15);

    /* PF (bit 2) */
    em_lsr_w_imm (e, A64_W15, res_w, 4u);
    em_eor_w (e, A64_W15, A64_W15, res_w);
    em_ubfx_w (e, A64_W15, A64_W15, 0u, 4u);
    em_movz_w (e, A64_W13, 0x9669u, 0u);
    em_lsrv_w (e, A64_W13, A64_W13, A64_W15);
    em_ubfx_w (e, A64_W13, A64_W13, 0u, 1u);
    em_lsl_w_imm (e, A64_W13, A64_W13, 2u);
    em_orr_w (e, A64_W14, A64_W14, A64_W13);

    /* Merge into ctx->eflags */
    em_ldr_w (e, A64_W13, A64_X19, eflags_off);
    uint32 clr = (keep_cf ? 0u : FL_CF) | FL_PF | FL_AF | FL_ZF | FL_SF | FL_OF;
    em_mov_imm32 (e, A64_W15, clr);
    em_bic_w (e, A64_W13, A64_W13, A64_W15);
    em_orr_w (e, A64_W13, A64_W13, A64_W14);
    em_str_w (e, A64_W13, A64_X19, eflags_off);
}

/* Dispatch any 32-bit ALU op (0..7: ADD,OR,ADC,SBB,AND,SUB,XOR,CMP):
 * inputs in W10 (a) and W11 (b), result in W12 (distinct from W10, W11). */
static void em_alu32_op_ex (EMIT *e, int op, t_bool pinned, t_bool dead_flags)
{
    if (dead_flags) {
        switch (op) {
        case 0: em_add_w (e, A64_W12, A64_W10, A64_W11); return;
        case 1: em_orr_w (e, A64_W12, A64_W10, A64_W11); return;
        case 4: em_and_w (e, A64_W12, A64_W10, A64_W11); return;
        case 5: em_sub_w (e, A64_W12, A64_W10, A64_W11); return;
        case 6: em_eor_w (e, A64_W12, A64_W10, A64_W11); return;
        default: break;
        }
    }
    switch (op) {
    case 0: case 5: case 7:
        em_alu32_arith (e, op, A64_W12, A64_W10, A64_W11);
        break;
    case 1: /* OR */
        em_orr_w (e, A64_W12, A64_W10, A64_W11);
        em_flags_logic32 (e, A64_W12);
        break;
    case 4: /* AND */
        em_and_w (e, A64_W12, A64_W10, A64_W11);
        em_flags_logic32 (e, A64_W12);
        break;
    case 6: /* XOR */
        em_eor_w (e, A64_W12, A64_W10, A64_W11);
        em_flags_logic32 (e, A64_W12);
        break;
    default: /* ADC (2) / SBB (3) */
        if (pinned)
            em_pin_spill_caller (e);
        em_mov_x (e, A64_X0, A64_X19);
        em_mov_imm32 (e, A64_W1, (uint32)op);
        em_mov_w (e, A64_W2, A64_W10);
        em_mov_w (e, A64_W3, A64_W11);
        em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)jit_alu32_helper);
        em_blr (e, A64_X11);
        if (pinned)
            em_pin_reload_caller (e);
        em_mov_w (e, A64_W12, A64_W0);
        break;
    }
}

/* Decode 32-bit ModRM + optional SIB + disp8/disp32 from code page `page_ptr`.
 * Emits ARM64 code to compute the 32-bit linear EA into W9 (for mod != 3).
 * Advances *off past ModRM/SIB/disp. Returns FALSE if crossing page boundary. */
typedef struct {
    int    mod;
    int    reg;
    int    rm;
    t_bool is_mem;
    /* Saved for re-computing EA after a slow-path load clobbers W9 */
    uint8  sib;
    t_bool has_sib;
    uint32 disp;
    t_bool has_disp;
} MODRM32;

static t_bool decode_modrm32 (const uint8 *page_ptr, uint32 *off, MODRM32 *m)
{
    if (*off >= 0x1000u)
        return FALSE;
    uint8 modrm = page_ptr[(*off)++];
    m->mod = (modrm >> 6) & 3;
    m->reg = (modrm >> 3) & 7;
    m->rm  = modrm & 7;
    m->is_mem = (m->mod != 3);
    m->has_sib = FALSE;
    m->sib = 0;
    m->has_disp = FALSE;
    m->disp = 0;
    if (!m->is_mem)
        return TRUE;

    if (m->rm == 4) {
        if (*off >= 0x1000u)
            return FALSE;
        m->has_sib = TRUE;
        m->sib = page_ptr[(*off)++];
    }
    int disp_bytes = 0;
    if (m->mod == 1)
        disp_bytes = 1;
    else if (m->mod == 2)
        disp_bytes = 4;
    else if (m->mod == 0 && (m->rm == 5 || (m->has_sib && (m->sib & 7) == 5)))
        disp_bytes = 4;

    if (*off + (uint32)disp_bytes > 0x1000u)
        return FALSE;
    if (disp_bytes == 1) {
        m->has_disp = TRUE;
        m->disp = (uint32)(int32)(int8)page_ptr[(*off)++];
    } else if (disp_bytes == 4) {
        m->has_disp = TRUE;
        m->disp = (uint32)page_ptr[*off] |
                  ((uint32)page_ptr[*off + 1u] << 8) |
                  ((uint32)page_ptr[*off + 2u] << 16) |
                  ((uint32)page_ptr[*off + 3u] << 24);
        *off += 4u;
    }
    return TRUE;
}

/* Emit ARM64 code computing 32-bit EA into W9. Clobbers W14, W15. */
static void emit_ea32 (EMIT *e, const MODRM32 *m)
{
    t_bool have_base = FALSE;
    if (!m->has_sib) {
        if (m->mod == 0 && m->rm == 5) {
            em_mov_imm32 (e, A64_W9, m->disp);
            return;
        }
        em_ldr_w (e, A64_W9, A64_X19, reg_off32 (m->rm));
        have_base = TRUE;
    } else {
        int scale = (m->sib >> 6) & 3;
        int index = (m->sib >> 3) & 7;
        int base  = m->sib & 7;
        if (!(m->mod == 0 && base == 5)) {
            em_ldr_w (e, A64_W9, A64_X19, reg_off32 (base));
            have_base = TRUE;
        }
        if (index != 4) {
            em_ldr_w (e, A64_W14, A64_X19, reg_off32 (index));
            if (have_base) {
                em_add_w_lsl (e, A64_W9, A64_W9, A64_W14, (uint32)scale);
            } else {
                if (scale > 0)
                    em_lsl_w_imm (e, A64_W9, A64_W14, (uint32)scale);
                else
                    em_mov_w (e, A64_W9, A64_W14);
                have_base = TRUE;
            }
        }
    }
    if (!have_base) {
        em_mov_imm32 (e, A64_W9, m->disp);
    } else if (m->has_disp && m->disp != 0) {
        if (m->disp < 4096u) {
            em_add_w_imm (e, A64_W9, A64_W9, m->disp);
        } else if ((uint32)(0u - m->disp) < 4096u) {
            em_sub_w_imm (e, A64_W9, A64_W9, (uint32)(0u - m->disp));
        } else {
            em_mov_imm32 (e, A64_W14, m->disp);
            em_add_w (e, A64_W9, A64_W9, A64_W14);
        }
    }
}

static void emit_seg_add (EMIT *e, int seg)
{
    if (seg >= 0 && seg < 6) {
        uint32 base_off = (uint32)offsetof (X86_CPU_CTX, segc) +
                          (uint32)seg * (uint32)sizeof (X86_SEG_CACHE) +
                          (uint32)offsetof (X86_SEG_CACHE, base);
        em_ldr_w (e, A64_W14, A64_X19, base_off);
        em_add_w (e, A64_W9, A64_W9, A64_W14);
    }
}

static void emit_ea32_pin (EMIT *e, const MODRM32 *m)
{
    t_bool have_base = FALSE;
    if (!m->has_sib) {
        if (m->mod == 0 && m->rm == 5) {
            em_mov_imm32 (e, A64_W9, m->disp);
            return;
        }
        em_mov_w (e, A64_W9, pin_gpr[m->rm]);
        have_base = TRUE;
    } else {
        int scale = (m->sib >> 6) & 3;
        int index = (m->sib >> 3) & 7;
        int base  = m->sib & 7;
        if (!(m->mod == 0 && base == 5)) {
            em_mov_w (e, A64_W9, pin_gpr[base]);
            have_base = TRUE;
        }
        if (index != 4) {
            uint32 idx_w = pin_gpr[index];
            if (have_base) {
                em_add_w_lsl (e, A64_W9, A64_W9, idx_w, (uint32)scale);
            } else {
                if (scale > 0)
                    em_lsl_w_imm (e, A64_W9, idx_w, (uint32)scale);
                else
                    em_mov_w (e, A64_W9, idx_w);
                have_base = TRUE;
            }
        }
    }
    if (!have_base) {
        em_mov_imm32 (e, A64_W9, m->disp);
    } else if (m->has_disp && m->disp != 0) {
        if (m->disp < 4096u) {
            em_add_w_imm (e, A64_W9, A64_W9, m->disp);
        } else if ((uint32)(0u - m->disp) < 4096u) {
            em_sub_w_imm (e, A64_W9, A64_W9, (uint32)(0u - m->disp));
        } else {
            em_mov_imm32 (e, A64_W14, m->disp);
            em_add_w (e, A64_W9, A64_W9, A64_W14);
        }
    }
}

static void emit_ea32_pin_seg (EMIT *e, const MODRM32 *m, int seg_ovr)
{
    emit_ea32_pin (e, m);
    if (seg_ovr == SEG_FS || seg_ovr == SEG_GS)
        emit_seg_add (e, seg_ovr);
}

/* Intra-block dead-flag lookahead: peek past up to 3 flag-transparent instructions
 * and return TRUE if the next instruction overwrites all 6 arithmetic flags
 * (CF, PF, AF, ZF, SF, OF) without reading any of them. */
static t_bool next_insn_kills_flags (const uint8 *page_ptr, uint32 noff)
{
    for (int step = 0; step < 4 && noff < 0x1000u; step++) {
        uint8 op = page_ptr[noff];
        if (op == 0x26u || op == 0x2Eu || op == 0x36u || op == 0x3Eu || op == 0x64u || op == 0x65u)
            return FALSE;
        /* Flag-transparent instructions */
        if (op == 0x90u || (op >= 0x50u && op <= 0x5Fu)) {
            noff += 1u;
            continue;
        }
        if (op >= 0xB0u && op <= 0xB7u) { noff += 2u; continue; }
        if (op >= 0xB8u && op <= 0xBFu) { noff += 5u; continue; }
        if (op == 0x68u) { noff += 5u; continue; }
        if (op == 0x6Au) { noff += 2u; continue; }
        if (op == 0x88u || op == 0x89u || op == 0x8Au || op == 0x8Bu || op == 0x8Du) {
            uint32 t = noff + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &t, &m))
                return FALSE;
            noff = t;
            continue;
        }
        /* Full-6-flag writers that do NOT read CF: ADD(0), OR(1), AND(4), SUB(5), XOR(6), CMP(7) */
        if ((op & 0xC0u) == 0 && (op & 7u) <= 5u) {
            int aop = (op >> 3) & 7;
            return (aop != 2 && aop != 3); /* ADC/SBB read CF! */
        }
        if (op == 0x80u || op == 0x81u || op == 0x83u) {
            if (noff + 1u >= 0x1000u)
                return FALSE;
            int aop = (page_ptr[noff + 1u] >> 3) & 7;
            return (aop != 2 && aop != 3);
        }
        if (op == 0x84u || op == 0x85u || op == 0xA8u || op == 0xA9u)
            return TRUE;
        return FALSE;
    }
    return FALSE;
}

/* Emit test of x86 condition code `cc` (0..15) from ctx->eflags -> W9 = 1 if taken, 0 if not.
 * Clobbers W9, W10, W11. */
static void emit_eval_jcc (EMIT *e, int cc)
{
    uint32 eflags_off = (uint32)offsetof (X86_CPU_CTX, eflags);
    em_ldr_w (e, A64_W10, A64_X19, eflags_off);
    switch (cc >> 1) {
    case 0: /* O / NO: OF (bit 11) */
        em_ubfx_w (e, A64_W9, A64_W10, 11u, 1u);
        break;
    case 1: /* B / AE: CF (bit 0) */
        em_ubfx_w (e, A64_W9, A64_W10, 0u, 1u);
        break;
    case 2: /* E / NE: ZF (bit 6) */
        em_ubfx_w (e, A64_W9, A64_W10, 6u, 1u);
        break;
    case 3: /* BE / A: CF | ZF */
        em_ubfx_w (e, A64_W9, A64_W10, 0u, 1u);
        em_ubfx_w (e, A64_W11, A64_W10, 6u, 1u);
        em_orr_w (e, A64_W9, A64_W9, A64_W11);
        break;
    case 4: /* S / NS: SF (bit 7) */
        em_ubfx_w (e, A64_W9, A64_W10, 7u, 1u);
        break;
    case 5: /* P / NP: PF (bit 2) */
        em_ubfx_w (e, A64_W9, A64_W10, 2u, 1u);
        break;
    case 6: /* L / GE: SF ^ OF */
        em_ubfx_w (e, A64_W9, A64_W10, 7u, 1u);
        em_ubfx_w (e, A64_W11, A64_W10, 11u, 1u);
        em_eor_w (e, A64_W9, A64_W9, A64_W11);
        break;
    case 7: /* LE / G: ZF | (SF ^ OF) */
        em_ubfx_w (e, A64_W9, A64_W10, 7u, 1u);
        em_ubfx_w (e, A64_W11, A64_W10, 11u, 1u);
        em_eor_w (e, A64_W9, A64_W9, A64_W11);
        em_ubfx_w (e, A64_W11, A64_W10, 6u, 1u);
        em_orr_w (e, A64_W9, A64_W9, A64_W11);
        break;
    }
    if (cc & 1) {
        em_movz_w (e, A64_W11, 1u, 0u);
        em_eor_w (e, A64_W9, A64_W9, A64_W11);
    }
}

/* Map x86 condition code (0..15) to ARM64 condition code using live NZCV.
 * nzcv_mode: 1 = SUBS (C=!CF), 2 = ADDS (C=CF), 3 = TST/logic32 (Z,N valid, V=0).
 * Returns -1 when fallback to emit_eval_jcc() is required. */
static inline int jit_nzcv_to_a64_cond (int nzcv_mode, int cc)
{
    if (nzcv_mode == 0)
        return -1;
    if (nzcv_mode == 3) {
        switch (cc) {
        case 4: return A64_EQ;
        case 5: return A64_NE;
        case 8: return A64_MI;
        case 9: return A64_PL;
        default: return -1;
        }
    }
    switch (cc) {
    case 0:  return A64_VS;
    case 1:  return A64_VC;
    case 2:  return (nzcv_mode == 1) ? A64_CC : A64_CS;
    case 3:  return (nzcv_mode == 1) ? A64_CS : A64_CC;
    case 4:  return A64_EQ;
    case 5:  return A64_NE;
    case 6:  return (nzcv_mode == 1) ? A64_LS : -1;
    case 7:  return (nzcv_mode == 1) ? A64_HI : -1;
    case 8:  return A64_MI;
    case 9:  return A64_PL;
    case 12: return A64_LT;
    case 13: return A64_GE;
    case 14: return A64_LE;
    case 15: return A64_GT;
    default: return -1;
    }
}

typedef struct {
    uint32 code_idx;
    uint32 target_pa;
    uint32 target_eip;
    uint32 target_pg;
    uint32 target_pgen;
} PM32_CHAIN_SITE;

/* Emit ARM64 LDAXR/STLXR atomic 32-bit RMW for LOCK-prefixed memory ops (and XCHG m32, r32). */
static t_bool emit_pm32_lock_rmw (EMIT *e, const uint8 *page_ptr, uint32 *noff,
                                  uint8 op, uint32 op_off, int seg_ovr, uint32 insn_eip)
{
    MODRM32 m;
    uint32 lock_op = 0u;
    t_bool is_imm = FALSE;
    uint32 imm = 0u;
    uint32 alu_op = 0u;
    t_bool set_flags = TRUE;
    t_bool preserve_cf = FALSE;
    t_bool is_bt = FALSE;

    if (op == 0x87u) {
        if (!decode_modrm32 (page_ptr, noff, &m) || !m.is_mem) return FALSE;
        lock_op = X86_LOCK_XCHG;
        set_flags = FALSE;
    } else if (op == 0x01u || op == 0x09u || op == 0x21u || op == 0x29u || op == 0x31u) {
        if (!decode_modrm32 (page_ptr, noff, &m) || !m.is_mem) return FALSE;
        alu_op = (uint32)((op >> 3) & 7u);
        lock_op = alu_op;
    } else if (op == 0x81u || op == 0x83u) {
        if (!decode_modrm32 (page_ptr, noff, &m) || !m.is_mem) return FALSE;
        if (m.reg != 0 && m.reg != 1 && m.reg != 4 && m.reg != 5 && m.reg != 6) return FALSE;
        uint32 sz = (op == 0x83u) ? 1u : 4u;
        if (*noff + sz > 0x1000u) return FALSE;
        imm = (op == 0x83u)
            ? (uint32)(int32)(int8)page_ptr[*noff]
            : ((uint32)page_ptr[*noff] | ((uint32)page_ptr[*noff + 1u] << 8) |
               ((uint32)page_ptr[*noff + 2u] << 16) | ((uint32)page_ptr[*noff + 3u] << 24));
        *noff += sz;
        is_imm = TRUE;
        alu_op = (uint32)m.reg;
        lock_op = alu_op;
    } else if (op == 0xFFu) {
        if (!decode_modrm32 (page_ptr, noff, &m) || !m.is_mem) return FALSE;
        if (m.reg != 0 && m.reg != 1) return FALSE;
        is_imm = TRUE;
        imm = 1u;
        alu_op = (m.reg == 0) ? 0u : 5u;
        lock_op = (m.reg == 0) ? X86_LOCK_INC : X86_LOCK_DEC;
        preserve_cf = TRUE;
    } else if (op == 0x0Fu) {
        if (op_off + 1u >= 0x1000u) return FALSE;
        uint8 op2 = page_ptr[op_off + 1u];
        *noff = op_off + 2u;
        if (!decode_modrm32 (page_ptr, noff, &m) || !m.is_mem) return FALSE;
        if (op2 == 0xB1u) {
            lock_op = X86_LOCK_CMPXCHG;
            alu_op = 7u;
        } else if (op2 == 0xC1u) {
            lock_op = X86_LOCK_XADD;
            alu_op = 0u;
        } else if (op2 == 0xBAu) {
            if (m.reg < 5 || *noff >= 0x1000u) return FALSE;
            imm = (uint32)(page_ptr[*noff] & 31u);
            (*noff)++;
            is_imm = TRUE;
            is_bt = TRUE;
            lock_op = (m.reg == 5) ? X86_LOCK_BTS : (m.reg == 6) ? X86_LOCK_BTR : X86_LOCK_BTC;
        } else if (op2 == 0xABu || op2 == 0xB3u || op2 == 0xBBu) {
            is_bt = TRUE;
            lock_op = (op2 == 0xABu) ? X86_LOCK_BTS : (op2 == 0xB3u) ? X86_LOCK_BTR : X86_LOCK_BTC;
        } else {
            return FALSE;
        }
    } else {
        return FALSE;
    }

    emit_ea32_pin_seg (e, &m, seg_ovr);
    if (is_bt && !is_imm) {
        em_asr_w_imm (e, A64_W10, pin_gpr[m.reg], 5u);
        em_add_w_lsl (e, A64_W9, A64_W9, A64_W10, 2u);
    }

    em_movz_w (e, A64_W10, 3u, 0u);
    em_ands_w (e, A64_WZR, A64_W9, A64_W10);
    uint32 b_unalign = em_bcond_placeholder (e, A64_NE);

    em_ubfx_w (e, A64_W11, A64_W9, 0u, 12u);
    em_ubfx_w (e, A64_W12, A64_W9, 12u, 12u);
    em_add_x_lsl4 (e, A64_X13, A64_X22, A64_X12);
    em_ldr_w (e, A64_W14, A64_X13, 0u);
    em_sub_w (e, A64_W15, A64_W9, A64_W11);
    em_orr_w (e, A64_W15, A64_W15, A64_W23);
    em_subs_w (e, A64_WZR, A64_W14, A64_W15);
    uint32 b_miss = em_bcond_placeholder (e, A64_NE);

    em_ldr_x (e, A64_X14, A64_X13, 8u);
    em_add_x_uxtw (e, A64_X14, A64_X14, A64_W11);

    if (is_bt) {
        em_movz_w (e, A64_W13, 1u, 0u);
        if (is_imm) {
            if (imm != 0u)
                em_lsl_w_imm (e, A64_W13, A64_W13, imm);
        } else {
            em_movz_w (e, A64_W12, 31u, 0u);
            em_and_w (e, A64_W12, pin_gpr[m.reg], A64_W12);
            em_lslv_w (e, A64_W13, A64_W13, A64_W12);
        }
    } else if (is_imm) {
        em_mov_imm32 (e, A64_W13, imm);
    } else {
        em_mov_w (e, A64_W13, pin_gpr[m.reg]);
    }

    uint32 loop_lbl = e->n;
    em_ldaxr_w (e, A64_W10, A64_X14);
    uint32 b_cmp_ne = 0;
    switch (lock_op) {
    case X86_LOCK_ADD:
    case X86_LOCK_XADD:
    case X86_LOCK_INC:     em_add_w (e, A64_W11, A64_W10, A64_W13); break;
    case X86_LOCK_SUB:
    case X86_LOCK_DEC:     em_sub_w (e, A64_W11, A64_W10, A64_W13); break;
    case X86_LOCK_OR:
    case X86_LOCK_BTS:     em_orr_w (e, A64_W11, A64_W10, A64_W13); break;
    case X86_LOCK_AND:     em_and_w (e, A64_W11, A64_W10, A64_W13); break;
    case X86_LOCK_BTR:     em_bic_w (e, A64_W11, A64_W10, A64_W13); break;
    case X86_LOCK_XOR:
    case X86_LOCK_BTC:     em_eor_w (e, A64_W11, A64_W10, A64_W13); break;
    case X86_LOCK_XCHG:    em_mov_w (e, A64_W11, A64_W13); break;
    case X86_LOCK_CMPXCHG:
        em_subs_w (e, A64_WZR, A64_W10, A64_W24);
        b_cmp_ne = em_bcond_placeholder (e, A64_NE);
        em_mov_w (e, A64_W11, A64_W13);
        break;
    default: break;
    }
    em_stlxr_w (e, A64_W12, A64_W11, A64_X14);
    em_cbnz_w (e, A64_W12, (int32)loop_lbl - (int32)e->n);
    if (lock_op == X86_LOCK_CMPXCHG)
        em_patch_bcond (e, b_cmp_ne, e->n);
    /* [B6] Trailing DMB ISH on SMP so subsequent loads cannot hoist past LOCK/XCHG */
    if (e->smp_tso)
        em_dmb_ish (e);
    uint32 b_done = em_b_placeholder (e);

    uint32 slow_lbl = e->n;
    em_patch_bcond (e, b_unalign, slow_lbl);
    em_patch_bcond (e, b_miss, slow_lbl);

    em_pin_spill_all (e);
    em_mov_imm32 (e, A64_W11, insn_eip);
    em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_eip));
    em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, eip));
    em_str_w (e, A64_W28, A64_X19, (uint32)offsetof (X86_CPU_CTX, step_esp));
    em_mov_x (e, A64_X0, A64_X19);
    em_mov_w (e, A64_W1, A64_W9);
    em_mov_imm32 (e, A64_W2, lock_op);
    if (is_imm) {
        em_mov_imm32 (e, A64_W3, imm);
    } else if (is_bt) {
        em_movz_w (e, A64_W12, 31u, 0u);
        em_and_w (e, A64_W3, pin_gpr[m.reg], A64_W12);
    } else {
        em_mov_w (e, A64_W3, pin_gpr[m.reg]);
    }
    em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)x86_jit_lock_rmw32);
    em_blr (e, A64_X11);
    em_pin_reload_caller (e);
    em_mov_w (e, A64_W10, A64_W0);

    em_patch_b (e, b_done, e->n);

    if (is_bt) {
        if (is_imm) {
            em_ubfx_w (e, A64_W11, A64_W10, imm, 1u);
        } else {
            em_movz_w (e, A64_W12, 31u, 0u);
            em_and_w (e, A64_W12, pin_gpr[m.reg], A64_W12);
            em_lsrv_w (e, A64_W11, A64_W10, A64_W12);
            em_movz_w (e, A64_W12, 1u, 0u);
            em_and_w (e, A64_W11, A64_W11, A64_W12);
        }
        em_ldr_w (e, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
        em_bfi_w (e, A64_W9, A64_W11, 0u, 1u);
        em_str_w (e, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
    } else if (set_flags) {
        if (preserve_cf) {
            em_ldr_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
            em_str_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, seg_ovr));
        }
        if (lock_op == X86_LOCK_CMPXCHG) {
            em_mov_w (e, A64_W2, A64_W24);
            em_mov_w (e, A64_W3, A64_W10);
            em_subs_w (e, A64_WZR, A64_W10, A64_W24);
            em_csel_w (e, A64_W24, A64_W24, A64_W10, A64_EQ);
        } else {
            em_mov_w (e, A64_W2, A64_W10);
            if (is_imm) em_mov_imm32 (e, A64_W3, imm);
            else        em_mov_w (e, A64_W3, pin_gpr[m.reg]);
        }
        if (lock_op == X86_LOCK_XADD)
            em_mov_w (e, pin_gpr[m.reg], A64_W10);
        em_pin_spill_all (e);
        em_mov_x (e, A64_X0, A64_X19);
        em_mov_imm32 (e, A64_W1, alu_op);
        em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)jit_alu32_helper);
        em_blr (e, A64_X11);
        em_pin_reload_caller (e);
        if (preserve_cf) {
            em_ldr_w (e, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
            em_ldr_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, seg_ovr));
            em_bfi_w (e, A64_W9, A64_W11, 0u, 1u);
            em_str_w (e, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
        }
    } else if (lock_op == X86_LOCK_XCHG) {
        em_mov_w (e, pin_gpr[m.reg], A64_W10);
    }

    return TRUE;
}

static inline void *jit_pm32_lookup_body (X86_JIT_VCPU *jv, uint32 target_pa, uint32 target_eip,
                                          uint32 flags_key, uint32 target_pgen)
{
    uint32 set_idx = ((target_pa >> 2) ^ (target_eip * 2654435761u)) & (JIT_CACHE_SETS - 1u);
    X86_JIT_SLOT *ways = jv->cache[set_idx];
    for (uint32 w = 0; w < JIT_CACHE_WAYS; w++) {
        X86_JIT_SLOT *s = &ways[w];
        if (s->gen == jv->gen && s->body != NULL &&
            s->start_pa == target_pa && s->start_eip == target_eip &&
            s->flags_key == flags_key && s->page_gen == target_pgen)
            return s->body;
    }
    return NULL;
}

static void emit_pm32_chain_exit (X86_CPU_CTX *ctx, EMIT *e, uint32 target_eip,
                                  uint32 pa_page, uint32 page_lin, uint32 cur_pg,
                                  uint32 cur_pgen, uint32 eip_off,
                                  PM32_CHAIN_SITE *chains, uint32 *n_chains,
                                  uint32 *exit_patches, uint32 *n_exit_patches,
                                  t_bool is_fallthrough_exit)
{
    uint32 t_pa = 0;
    uint32 t_pg = 0;
    uint32 t_pgen = 0;
    t_bool same_page = ((target_eip & 0xFFFFF000u) == page_lin);
    t_bool can_chain = FALSE;

    if (*n_chains < 4u && *n_exit_patches < e->max_exit_patches && e->n + 30u < e->max) {
        if (same_page) {
            t_pa = pa_page | (target_eip & 0xFFFu);
            t_pg = cur_pg;
            t_pgen = cur_pgen;
            can_chain = TRUE;
        } else if (x86_jit_translate_code (ctx, target_eip, &t_pa)) {
            t_pg = t_pa >> 12;
            if (t_pg < JIT_BITMAP_PAGES && !(t_pa >= 0x000A0000u && t_pa < 0x00100000u)) {
                t_pgen = jit_page_gen[t_pg];
                can_chain = TRUE;
            }
        }
    }

    if (can_chain) {
        em_subs_w_imm (e, A64_WZR, A64_W20, JIT_CHAIN_BUDGET - 1u);
        uint32 b_budget = em_bcond_placeholder (e, A64_HI);
        /* [B9] Poll remote write-TLB shootdown request at chain edge on SMP */
        uint32 b_wrflush = 0;
        if (e->smp_tso) {
            em_ldr_w (e, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_flush_wr_req));
            b_wrflush = em_cbz_placeholder (e, A64_W11, TRUE); /* CBNZ -> slow_lbl */
        }
        uint32 b_tlb1 = 0, b_tlb2 = 0;
        if (!same_page) {
            em_movz_w (e, A64_W11, (target_eip >> 12) & 0xFFFu, 0u);
            em_add_x_lsl4 (e, A64_X13, A64_X21, A64_X11);
            em_ldr_w (e, A64_W14, A64_X13, 0u);
            em_mov_imm32 (e, A64_W15, target_eip & 0xFFFFF000u);
            em_orr_w (e, A64_W15, A64_W15, A64_W23);
            em_subs_w (e, A64_WZR, A64_W14, A64_W15);
            b_tlb1 = em_bcond_placeholder (e, A64_NE);
            em_ldr_w (e, A64_W14, A64_X13, 4u);
            em_lsr_w_imm (e, A64_W14, A64_W14, 12u);
            em_mov_imm32 (e, A64_W15, t_pg);
            em_subs_w (e, A64_WZR, A64_W14, A64_W15);
            b_tlb2 = em_bcond_placeholder (e, A64_NE);
        }
        em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)&jit_page_gen[t_pg]);
        em_ldr_w (e, A64_W12, A64_X11, 0u);
        em_mov_imm32 (e, A64_W13, t_pgen);
        em_subs_w (e, A64_WZR, A64_W12, A64_W13);
        uint32 b_pgen = em_bcond_placeholder (e, A64_NE);

        uint32 chain_idx = em_b_placeholder (e);
        PM32_CHAIN_SITE *cs = &chains[(*n_chains)++];
        cs->code_idx    = chain_idx;
        cs->target_pa   = t_pa;
        cs->target_eip  = target_eip;
        cs->target_pg   = t_pg;
        cs->target_pgen = t_pgen;

        uint32 slow_lbl = e->n;
        em_patch_bcond (e, b_budget, slow_lbl);
        if (e->smp_tso)
            em_patch_cbz (e, b_wrflush, slow_lbl);
        if (!same_page) {
            em_patch_bcond (e, b_tlb1, slow_lbl);
            em_patch_bcond (e, b_tlb2, slow_lbl);
        }
        em_patch_bcond (e, b_pgen, slow_lbl);
        em_patch_b (e, chain_idx, slow_lbl);
    }

    em_mov_imm32 (e, A64_W10, target_eip);
    em_str_w (e, A64_W10, A64_X19, eip_off);
    if (!is_fallthrough_exit)
        exit_patches[(*n_exit_patches)++] = em_b_placeholder (e);
}

/* =========================================================================
 * 32-Bit Flat Protected-Mode Block Compiler
 * ========================================================================= */
static uint32 jit_compile_pm32 (X86_CPU_CTX *ctx, X86_JIT_SLOT *slot,
                                uint32 start_pa, uint32 start_eip, uint32 flags_key)
{
    X86_JIT_VCPU *jv = &jit_vcpu[ctx->apic_id];
    if (jit_ensure_arena (jv) != SCPE_OK)
        return 0;
    if (jv->arena_used + (JIT_MAX_EMIT * 4u) > JIT_ARENA_SIZE)
        jit_flush_vcpu (jv);

    uint32 code_buf[JIT_MAX_EMIT];
    uint32 pa_page = start_pa & 0xFFFFF000u;
    uint32 pg = pa_page >> 12;
    const uint8 *page_ptr = x86_sys.mem + pa_page;
    uint32 page_lin = start_eip & 0xFFFFF000u;
    uint32 start_off = start_eip & 0xFFFu;
    uint32 off = start_off;
    uint32 n_insns = 0;
    uint32 eip_off = (uint32)offsetof (X86_CPU_CTX, eip);
    uint32 uflag_valid = ((flags_key & 4u) ? 2u : 0u) | 1u;
    /* [B9] Arm code bitmap + initial 64 B line BEFORE snapshotting gen & decoding */
    jit_mark_page (ctx, start_pa, 1u);
    uint32 marked_line = start_off >> 6;
    uint32 cur_pgen = (pg < JIT_BITMAP_PAGES) ? atomic_load_explicit (&jit_page_gen[pg], memory_order_acquire) : 0u;
    t_bool term_wrote_eip = FALSE;
    int nzcv_mode = 0;
    PM32_CHAIN_SITE chains[4];
    uint32 n_chains = 0;
    uint32 exit_patches[128];
    uint32 n_exit_patches = 0;

    EMIT em_s = { code_buf, 0, JIT_MAX_EMIT, FALSE, (flags_key & 0x20u) != 0u,
                  pg, cur_pgen, 0xFFFFFFFFu, 0u, exit_patches, &n_exit_patches, 128u };

    em_enter_pm32 (&em_s, uflag_valid);
    uint32 loop_top_idx = em_s.n;

    while (n_insns < JIT_MAX_INSNS && em_s.n < (JIT_MAX_EMIT - 160u) && off < 0x1000u) {
        /* [B9] Pre-mark each new 64 B line before reading bytes from it */
        uint32 cur_line = (off + 15u < 0x1000u) ? ((off + 15u) >> 6) : 63u;
        if (cur_line > marked_line) {
            jit_mark_page (ctx, pa_page + (marked_line + 1u) * 64u, (cur_line - marked_line) * 64u);
            marked_line = cur_line;
        }
        int prev_nzcv = nzcv_mode;
        nzcv_mode = 0;
        uint32 insn_off = off;
        uint32 insn_eip = page_lin | insn_off;
        int seg_ovr = -1;
        t_bool lock_pfx = FALSE;
        uint32 op_off = off;
        while (op_off < 0x1000u) {
            uint8 pb = page_ptr[op_off];
            if (pb == 0x26u)      { seg_ovr = SEG_ES; op_off++; }
            else if (pb == 0x2Eu) { seg_ovr = SEG_CS; op_off++; }
            else if (pb == 0x36u) { seg_ovr = SEG_SS; op_off++; }
            else if (pb == 0x3Eu) { seg_ovr = SEG_DS; op_off++; }
            else if (pb == 0x64u) { seg_ovr = SEG_FS; op_off++; }
            else if (pb == 0x65u) { seg_ovr = SEG_GS; op_off++; }
            else if (pb == 0xF0u) { lock_pfx = TRUE; op_off++; }
            else break;
        }
        if (op_off >= 0x1000u) break;
        uint8 op = page_ptr[op_off];
        if (seg_ovr != -1) {
            t_bool ok_seg = (op == 0x88u || op == 0x8Au || op == 0x89u || op == 0x8Bu ||
                             op == 0x87u ||
                             op == 0xC6u || op == 0xC7u || (op >= 0xA0u && op <= 0xA3u) ||
                             ((op & 0xC0u) == 0 && (op & 7u) <= 3u) ||
                             op == 0x80u || op == 0x81u || op == 0x83u ||
                             op == 0x84u || op == 0x85u || op == 0xF6u || op == 0xF7u ||
                             op == 0xC0u || op == 0xC1u || (op >= 0xD0u && op <= 0xD3u) ||
                             op == 0xFEu || op == 0xFFu);
            if (!ok_seg && op == 0x0Fu && op_off + 1u < 0x1000u) {
                uint8 op2 = page_ptr[op_off + 1u];
                ok_seg = (op2 == 0xB6u || op2 == 0xB7u || op2 == 0xBEu || op2 == 0xBFu ||
                          op2 == 0xAFu || op2 == 0xB1u || op2 == 0xC1u ||
                          op2 == 0xBAu || op2 == 0xABu || op2 == 0xB3u || op2 == 0xBBu ||
                          (op2 >= 0x40u && op2 <= 0x4Fu) || (op2 >= 0x90u && op2 <= 0x9Fu));
            }
            if (!ok_seg)
                break;
        }

        if (lock_pfx || op == 0x87u) {
            uint32 noff = op_off + 1u;
            if (!emit_pm32_lock_rmw (&em_s, page_ptr, &noff, op, op_off, seg_ovr, insn_eip))
                break;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* NOP */
        if (op == 0x90u) {
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            nzcv_mode = prev_nzcv;
            continue;
        }

        /* CLC/STC/CLD/STD (0xF8/0xF9/0xFC/0xFD) */
        if (op == 0xF8u || op == 0xFCu) {
            uint32 bit = (op == 0xF8u) ? FL_CF : FL_DF;
            em_ldr_w (&em_s, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
            em_mov_imm32 (&em_s, A64_W10, bit);
            em_bic_w (&em_s, A64_W9, A64_W9, A64_W10);
            em_str_w (&em_s, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0xF9u || op == 0xFDu) {
            uint32 bit = (op == 0xF9u) ? FL_CF : FL_DF;
            em_ldr_w (&em_s, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
            em_mov_imm32 (&em_s, A64_W10, bit);
            em_orr_w (&em_s, A64_W9, A64_W9, A64_W10);
            em_str_w (&em_s, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, eflags));
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* XCHG EAX, r32 (0x91..0x97) */
        if (op >= 0x91u && op <= 0x97u) {
            int r = op & 7;
            em_mov_w (&em_s, A64_W9, pin_gpr[REG_AX]);
            em_mov_w (&em_s, pin_gpr[REG_AX], pin_gpr[r]);
            em_mov_w (&em_s, pin_gpr[r], A64_W9);
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* REP MOVSB/MOVSD/STOSB/STOSD (0xF3 A4/A5/AA/AB) */
        if (op == 0xF3u) {
            if (off + 2u > 0x1000u) break;
            uint8 op2 = page_ptr[off + 1u];
            if (op2 == 0xA4u || op2 == 0xA5u || op2 == 0xAAu || op2 == 0xABu) {
                em_pin_spill_all (&em_s);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_movz_w (&em_s, A64_W1, op2, 0u);
                em_mov_imm32 (&em_s, A64_W2, insn_eip);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rep_str32_helper);
                em_blr (&em_s, A64_X11);
                em_pin_reload_all (&em_s);
                off += 2u;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            break;
        }

        /* IMUL r32, r/m32, imm32 (0x69) / imm8 (0x6B) */
        if (op == 0x69u || op == 0x6Bu) {
            uint32 noff = off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            uint32 isz = (op == 0x69u) ? 4u : 1u;
            if (noff + isz > 0x1000u) break;
            uint32 imm = (isz == 1u)
                ? (uint32)(int32)(int8)page_ptr[noff]
                : ((uint32)page_ptr[noff] | ((uint32)page_ptr[noff + 1u] << 8) |
                   ((uint32)page_ptr[noff + 2u] << 16) | ((uint32)page_ptr[noff + 3u] << 24));
            noff += isz;
            if (m.is_mem) {
                emit_ea32_pin (&em_s, &m);
                em_tlb_load_pin (&em_s, A64_W1, 4u, insn_eip);
            } else {
                em_mov_w (&em_s, A64_W1, pin_gpr[m.rm]);
            }
            em_pin_spill_caller (&em_s);
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W2, imm);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_imul32_helper);
            em_blr (&em_s, A64_X11);
            em_pin_reload_caller (&em_s);
            em_mov_w (&em_s, pin_gpr[m.reg], A64_W0);
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* PUSH r32 (0x50..0x57) */
        if (op >= 0x50u && op <= 0x57u) {
            int r = op & 7;
            em_sub_w_imm (&em_s, A64_W9, A64_W28, 4u);
            em_smc_set (&em_s, page_lin + off + 1u, 4u);
            em_tlb_store_pin (&em_s, pin_gpr[r], 4u, insn_eip);
            em_sub_w_imm (&em_s, A64_W28, A64_W28, 4u);
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* POP r32 (0x58..0x5F) */
        if (op >= 0x58u && op <= 0x5Fu) {
            int r = op & 7;
            em_mov_w (&em_s, A64_W9, A64_W28);
            em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
            em_add_w_imm (&em_s, A64_W28, A64_W28, 4u);
            em_mov_w (&em_s, pin_gpr[r], A64_W10);
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* PUSH imm32 (0x68) / PUSH imm8 (0x6A) */
        if (op == 0x68u || op == 0x6Au) {
            uint32 need = (op == 0x68u) ? 5u : 2u;
            if (off + need > 0x1000u) break;
            uint32 imm = (op == 0x6Au)
                ? (uint32)(int32)(int8)page_ptr[off + 1u]
                : ((uint32)page_ptr[off + 1u] | ((uint32)page_ptr[off + 2u] << 8) |
                   ((uint32)page_ptr[off + 3u] << 16) | ((uint32)page_ptr[off + 4u] << 24));
            em_sub_w_imm (&em_s, A64_W9, A64_W28, 4u);
            em_mov_imm32 (&em_s, A64_W10, imm);
            em_smc_set (&em_s, page_lin + off + need, 4u);
            em_tlb_store_pin (&em_s, A64_W10, 4u, insn_eip);
            em_sub_w_imm (&em_s, A64_W28, A64_W28, 4u);
            off += need;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* INC / DEC r32 (0x40..0x4F) */
        if (op >= 0x40u && op <= 0x4Fu) {
            int r = op & 7;
            if (next_insn_kills_flags (page_ptr, off + 1u)) {
                if (op < 0x48u) em_add_w_imm (&em_s, pin_gpr[r], pin_gpr[r], 1u);
                else             em_sub_w_imm (&em_s, pin_gpr[r], pin_gpr[r], 1u);
            } else {
                int aop = (op < 0x48u) ? 8 : 9;
                em_movz_w (&em_s, A64_W11, 1u, 0u);
                em_alu32_arith (&em_s, aop, A64_W12, pin_gpr[r], A64_W11);
                em_mov_w (&em_s, pin_gpr[r], A64_W12);
            }
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r8, imm8 (0xB0..0xB7) */
        if (op >= 0xB0u && op <= 0xB7u) {
            if (off + 2u > 0x1000u) break;
            em_movz_w (&em_s, A64_W9, page_ptr[off + 1u], 0u);
            em_pin_wr8 (&em_s, op & 7, A64_W9);
            off += 2u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r32, imm32 (0xB8..0xBF) */
        if (op >= 0xB8u && op <= 0xBFu) {
            if (off + 5u > 0x1000u) break;
            uint32 imm = (uint32)page_ptr[off + 1u] | ((uint32)page_ptr[off + 2u] << 8) |
                         ((uint32)page_ptr[off + 3u] << 16) | ((uint32)page_ptr[off + 4u] << 24);
            em_mov_imm32 (&em_s, pin_gpr[op & 7], imm);
            off += 5u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            nzcv_mode = prev_nzcv;
            continue;
        }

        /* CDQ (0x99) */
        if (op == 0x99u) {
            em_asr_w_imm (&em_s, pin_gpr[REG_DX], pin_gpr[REG_AX], 31u);
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* LEAVE (0xC9): MOV ESP, EBP; POP EBP */
        if (op == 0xC9u) {
            em_mov_w (&em_s, A64_W9, pin_gpr[REG_BP]);
            em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
            em_add_w_imm (&em_s, A64_W28, pin_gpr[REG_BP], 4u);
            em_mov_w (&em_s, pin_gpr[REG_BP], A64_W10);
            off += 1u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r/m8, r8 (0x88) / MOV r8, r/m8 (0x8A) */
        if (op == 0x88u || op == 0x8Au) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (op == 0x88u) {
                em_pin_rd8 (&em_s, A64_W10, m.reg);
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_smc_set (&em_s, page_lin + noff, 0u);
                    em_tlb_store_pin (&em_s, A64_W10, 1u, insn_eip);
                } else {
                    em_pin_wr8 (&em_s, m.rm, A64_W10);
                }
            } else {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, 1u, insn_eip);
                } else {
                    em_pin_rd8 (&em_s, A64_W10, m.rm);
                }
                em_pin_wr8 (&em_s, m.reg, A64_W10);
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r/m32, r32 (0x89) / MOV r32, r/m32 (0x8B) */
        if (op == 0x89u || op == 0x8Bu) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (op == 0x89u) {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_smc_set (&em_s, page_lin + noff, 0u);
                    em_tlb_store_pin (&em_s, pin_gpr[m.reg], 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, pin_gpr[m.rm], pin_gpr[m.reg]);
                }
            } else {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, pin_gpr[m.reg], 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, pin_gpr[m.reg], pin_gpr[m.rm]);
                }
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* LEA r32, m (0x8D) */
        if (op == 0x8Du) {
            uint32 noff = off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m) || !m.is_mem) break;
            emit_ea32_pin (&em_s, &m);
            em_mov_w (&em_s, pin_gpr[m.reg], A64_W9);
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r/m8, imm8 (0xC6 /0) / MOV r/m32, imm32 (0xC7 /0) */
        if (op == 0xC6u || op == 0xC7u) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m) || m.reg != 0) break;
            uint32 sz = (op == 0xC6u) ? 1u : 4u;
            if (noff + sz > 0x1000u) break;
            uint32 imm = (sz == 1u)
                ? (uint32)page_ptr[noff]
                : ((uint32)page_ptr[noff] | ((uint32)page_ptr[noff + 1u] << 8) |
                   ((uint32)page_ptr[noff + 2u] << 16) | ((uint32)page_ptr[noff + 3u] << 24));
            noff += sz;
            if (m.is_mem) {
                em_mov_imm32 (&em_s, A64_W10, imm);
                emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                em_smc_set (&em_s, page_lin + noff, 0u);
                em_tlb_store_pin (&em_s, A64_W10, sz, insn_eip);
            } else if (sz == 1u) {
                em_mov_imm32 (&em_s, A64_W10, imm);
                em_pin_wr8 (&em_s, m.rm, A64_W10);
            } else {
                em_mov_imm32 (&em_s, pin_gpr[m.rm], imm);
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV AL/EAX, moffs32 / moffs32, AL/EAX (0xA0..0xA3) */
        if (op >= 0xA0u && op <= 0xA3u) {
            if (op_off + 5u > 0x1000u) break;
            uint32 addr = (uint32)page_ptr[op_off + 1u] | ((uint32)page_ptr[op_off + 2u] << 8) |
                          ((uint32)page_ptr[op_off + 3u] << 16) | ((uint32)page_ptr[op_off + 4u] << 24);
            uint32 sz = (op & 1u) ? 4u : 1u;
            em_mov_imm32 (&em_s, A64_W9, addr);
            if (seg_ovr == SEG_FS || seg_ovr == SEG_GS)
                emit_seg_add (&em_s, seg_ovr);
            if (op < 0xA2u) {
                em_tlb_load_pin (&em_s, A64_W10, sz, insn_eip);
                if (sz == 1u) em_pin_wr8 (&em_s, 0, A64_W10);
                else          em_mov_w (&em_s, pin_gpr[REG_AX], A64_W10);
            } else {
                em_smc_set (&em_s, page_lin + op_off + 5u, 0u);
                if (sz == 1u) {
                    em_pin_rd8 (&em_s, A64_W10, 0);
                    em_tlb_store_pin (&em_s, A64_W10, 1u, insn_eip);
                } else {
                    em_tlb_store_pin (&em_s, pin_gpr[REG_AX], 4u, insn_eip);
                }
            }
            off = op_off + 5u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* ALU r/m8 <-> r8 (0x00,0x02, 0x08,0x0A, ..., 0x38,0x3A) */
        if ((op & 0xC0u) == 0 && ((op & 7u) == 0u || (op & 7u) == 2u)) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            int aop = (op >> 3) & 7;
            t_bool dst_is_rm = ((op & 7u) == 0u);
            if (dst_is_rm) {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W2, 1u, insn_eip);
                    if (aop != 7)
                        em_save_step_eflags (&em_s);
                } else {
                    em_pin_rd8 (&em_s, A64_W2, m.rm);
                }
                em_pin_rd8 (&em_s, A64_W3, m.reg);
                em_pin_spill_caller (&em_s);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
                em_blr (&em_s, A64_X11);
                em_pin_reload_caller (&em_s);
                if (aop != 7) {
                    if (m.is_mem) {
                        em_mov_w (&em_s, A64_W10, A64_W0);
                        emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                        em_smc_set (&em_s, page_lin + noff, 0u);
                        em_tlb_store_pin (&em_s, A64_W10, 1u, insn_eip);
                        em_clear_step_eflags (&em_s);
                    } else {
                        em_pin_wr8 (&em_s, m.rm, A64_W0);
                    }
                }
            } else {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W3, 1u, insn_eip);
                } else {
                    em_pin_rd8 (&em_s, A64_W3, m.rm);
                }
                em_pin_rd8 (&em_s, A64_W2, m.reg);
                em_pin_spill_caller (&em_s);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
                em_blr (&em_s, A64_X11);
                em_pin_reload_caller (&em_s);
                if (aop != 7)
                    em_pin_wr8 (&em_s, m.reg, A64_W0);
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* ALU r/m32 <-> r32 (0x01,0x03, 0x09,0x0B, ..., 0x39,0x3B) */
        if ((op & 0xC0u) == 0 && ((op & 7u) == 1u || (op & 7u) == 3u)) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            int aop = (op >> 3) & 7;
            t_bool dst_is_rm = ((op & 7u) == 1u);
            t_bool dead_f = (aop != 7) && next_insn_kills_flags (page_ptr, noff);
            if (dst_is_rm) {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
                    if (aop != 7 && !dead_f)
                        em_save_step_eflags (&em_s);
                } else {
                    em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
                }
                em_mov_w (&em_s, A64_W11, pin_gpr[m.reg]);
                em_alu32_op_ex (&em_s, aop, TRUE, dead_f);
                if (aop != 7) {
                    if (m.is_mem) {
                        emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                        em_smc_set (&em_s, page_lin + noff, 0u);
                        em_tlb_store_pin (&em_s, A64_W12, 4u, insn_eip);
                        if (!dead_f)
                            em_clear_step_eflags (&em_s);
                    } else {
                        em_mov_w (&em_s, pin_gpr[m.rm], A64_W12);
                    }
                }
            } else {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W11, 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, A64_W11, pin_gpr[m.rm]);
                }
                em_mov_w (&em_s, A64_W10, pin_gpr[m.reg]);
                em_alu32_op_ex (&em_s, aop, TRUE, dead_f);
                if (aop != 7)
                    em_mov_w (&em_s, pin_gpr[m.reg], A64_W12);
            }
            if (!dead_f && (!m.is_mem || aop == 7)) {
                if (aop == 0)      nzcv_mode = 2;
                else if (aop == 5 || aop == 7) nzcv_mode = 1;
                else if (aop == 1 || aop == 4 || aop == 6) nzcv_mode = 3;
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* ALU EAX, imm32 (0x05,0x0D,...,0x3D) */
        if ((op & 0xC0u) == 0 && (op & 7u) == 5u) {
            if (off + 5u > 0x1000u) break;
            int aop = (op >> 3) & 7;
            uint32 imm = (uint32)page_ptr[off + 1u] | ((uint32)page_ptr[off + 2u] << 8) |
                         ((uint32)page_ptr[off + 3u] << 16) | ((uint32)page_ptr[off + 4u] << 24);
            t_bool dead_f = (aop != 7) && next_insn_kills_flags (page_ptr, off + 5u);
            em_mov_w (&em_s, A64_W10, pin_gpr[REG_AX]);
            em_mov_imm32 (&em_s, A64_W11, imm);
            em_alu32_op_ex (&em_s, aop, TRUE, dead_f);
            if (aop != 7)
                em_mov_w (&em_s, pin_gpr[REG_AX], A64_W12);
            if (!dead_f) {
                if (aop == 0)      nzcv_mode = 2;
                else if (aop == 5 || aop == 7) nzcv_mode = 1;
                else if (aop == 1 || aop == 4 || aop == 6) nzcv_mode = 3;
            }
            off += 5u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* ALU AL, imm8 (0x04,0x0C,...,0x3C) */
        if ((op & 0xC0u) == 0 && (op & 7u) == 4u) {
            if (off + 2u > 0x1000u) break;
            int aop = (op >> 3) & 7;
            em_pin_rd8 (&em_s, A64_W2, 0);
            em_pin_spill_caller (&em_s);
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
            em_movz_w (&em_s, A64_W3, page_ptr[off + 1u], 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
            em_blr (&em_s, A64_X11);
            em_pin_reload_caller (&em_s);
            if (aop != 7)
                em_pin_wr8 (&em_s, 0, A64_W0);
            off += 2u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Group 1: r/m32, imm32 (0x81) or sign-ext imm8 (0x83) */
        if (op == 0x81u || op == 0x83u) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            uint32 isz = (op == 0x81u) ? 4u : 1u;
            if (noff + isz > 0x1000u) break;
            uint32 imm = (isz == 1u)
                ? (uint32)(int32)(int8)page_ptr[noff]
                : ((uint32)page_ptr[noff] | ((uint32)page_ptr[noff + 1u] << 8) |
                   ((uint32)page_ptr[noff + 2u] << 16) | ((uint32)page_ptr[noff + 3u] << 24));
            noff += isz;
            t_bool dead_f = (m.reg != 7) && next_insn_kills_flags (page_ptr, noff);
            if (m.is_mem) {
                emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
                if (m.reg != 7 && !dead_f)
                    em_save_step_eflags (&em_s);
            } else {
                em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
            }
            em_mov_imm32 (&em_s, A64_W11, imm);
            em_alu32_op_ex (&em_s, m.reg, TRUE, dead_f);
            if (m.reg != 7) {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_smc_set (&em_s, page_lin + noff, 0u);
                    em_tlb_store_pin (&em_s, A64_W12, 4u, insn_eip);
                    if (!dead_f)
                        em_clear_step_eflags (&em_s);
                } else {
                    em_mov_w (&em_s, pin_gpr[m.rm], A64_W12);
                }
            }
            if (!dead_f && (!m.is_mem || m.reg == 7)) {
                if (m.reg == 0)      nzcv_mode = 2;
                else if (m.reg == 5 || m.reg == 7) nzcv_mode = 1;
                else if (m.reg == 1 || m.reg == 4 || m.reg == 6) nzcv_mode = 3;
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Group 1: r/m8, imm8 (0x80) */
        if (op == 0x80u) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (noff + 1u > 0x1000u) break;
            uint8 imm = page_ptr[noff++];
            if (m.is_mem) {
                emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                em_tlb_load_pin (&em_s, A64_W2, 1u, insn_eip);
                if (m.reg != 7)
                    em_save_step_eflags (&em_s);
            } else {
                em_pin_rd8 (&em_s, A64_W2, m.rm);
            }
            em_pin_spill_caller (&em_s);
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)m.reg);
            em_movz_w (&em_s, A64_W3, imm, 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
            em_blr (&em_s, A64_X11);
            em_pin_reload_caller (&em_s);
            if (m.reg != 7) {
                if (m.is_mem) {
                    em_mov_w (&em_s, A64_W10, A64_W0);
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_smc_set (&em_s, page_lin + noff, 0u);
                    em_tlb_store_pin (&em_s, A64_W10, 1u, insn_eip);
                    em_clear_step_eflags (&em_s);
                } else {
                    em_pin_wr8 (&em_s, m.rm, A64_W0);
                }
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* TEST r/m32, r32 (0x85) / TEST EAX, imm32 (0xA9) */
        if (op == 0x85u) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
            } else {
                em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
            }
            em_and_w (&em_s, A64_W12, A64_W10, pin_gpr[m.reg]);
            em_flags_logic32 (&em_s, A64_W12);
            nzcv_mode = 3;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0xA9u) {
            if (off + 5u > 0x1000u) break;
            uint32 imm = (uint32)page_ptr[off + 1u] | ((uint32)page_ptr[off + 2u] << 8) |
                         ((uint32)page_ptr[off + 3u] << 16) | ((uint32)page_ptr[off + 4u] << 24);
            em_mov_imm32 (&em_s, A64_W11, imm);
            em_and_w (&em_s, A64_W12, pin_gpr[REG_AX], A64_W11);
            em_flags_logic32 (&em_s, A64_W12);
            nzcv_mode = 3;
            off += 5u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* TEST r/m8, r8 (0x84) / TEST AL, imm8 (0xA8) */
        if (op == 0x84u) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                em_tlb_load_pin (&em_s, A64_W2, 1u, insn_eip);
            } else {
                em_pin_rd8 (&em_s, A64_W2, m.rm);
            }
            em_pin_rd8 (&em_s, A64_W3, m.reg);
            em_pin_spill_caller (&em_s);
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, 4u); /* AND flags */
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
            em_blr (&em_s, A64_X11);
            em_pin_reload_caller (&em_s);
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if (op == 0xA8u) {
            if (off + 2u > 0x1000u) break;
            em_pin_rd8 (&em_s, A64_W2, 0);
            em_pin_spill_caller (&em_s);
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, 4u);
            em_movz_w (&em_s, A64_W3, page_ptr[off + 1u], 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
            em_blr (&em_s, A64_X11);
            em_pin_reload_caller (&em_s);
            off += 2u;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Group 3 (0xF7): /0 TEST r/m32, imm32; /2 NOT r/m32; /3 NEG r/m32 */
        if (op == 0xF7u) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (m.reg == 0) {
                if (noff + 4u > 0x1000u) break;
                uint32 imm = (uint32)page_ptr[noff] | ((uint32)page_ptr[noff + 1u] << 8) |
                             ((uint32)page_ptr[noff + 2u] << 16) | ((uint32)page_ptr[noff + 3u] << 24);
                noff += 4u;
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
                }
                em_mov_imm32 (&em_s, A64_W11, imm);
                em_and_w (&em_s, A64_W12, A64_W10, A64_W11);
                em_flags_logic32 (&em_s, A64_W12);
                nzcv_mode = 3;
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            if (m.reg == 2 || m.reg == 3) {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W11, 4u, insn_eip);
                    if (m.reg == 3)
                        em_save_step_eflags (&em_s);
                } else {
                    em_mov_w (&em_s, A64_W11, pin_gpr[m.rm]);
                }
                if (m.reg == 2) {
                    em_mvn_w (&em_s, A64_W12, A64_W11);
                } else {
                    em_movz_w (&em_s, A64_W10, 0u, 0u);
                    em_alu32_arith (&em_s, 5, A64_W12, A64_W10, A64_W11);
                }
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_smc_set (&em_s, page_lin + noff, 0u);
                    em_tlb_store_pin (&em_s, A64_W12, 4u, insn_eip);
                    if (m.reg == 3)
                        em_clear_step_eflags (&em_s);
                } else {
                    em_mov_w (&em_s, pin_gpr[m.rm], A64_W12);
                }
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            break;
        }

        /* Shifts 32-bit (0xC1 imm8, 0xD1 1, 0xD3 CL) for ROL/ROR/SHL/SHR/SAR */
        if (op == 0xC1u || op == 0xD1u || op == 0xD3u) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (m.reg == 2 || m.reg == 3) break; /* RCL/RCR -> fallback */
            uint32 imm = 1u;
            if (op == 0xC1u) {
                if (noff + 1u > 0x1000u) break;
                imm = page_ptr[noff++];
            }
            if (m.is_mem) {
                emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                em_tlb_load_pin (&em_s, A64_W2, 4u, insn_eip);
                em_save_step_eflags (&em_s);
            } else {
                em_mov_w (&em_s, A64_W2, pin_gpr[m.rm]);
            }
            if (op == 0xD3u) em_pin_rd8 (&em_s, A64_W3, 1); /* CL */
            else             em_movz_w (&em_s, A64_W3, imm, 0u);
            em_pin_spill_caller (&em_s);
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)m.reg);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_shift32_helper);
            em_blr (&em_s, A64_X11);
            em_pin_reload_caller (&em_s);
            if (m.is_mem) {
                em_mov_w (&em_s, A64_W10, A64_W0);
                emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                em_smc_set (&em_s, page_lin + noff, 0u);
                em_tlb_store_pin (&em_s, A64_W10, 4u, insn_eip);
                em_clear_step_eflags (&em_s);
            } else {
                em_mov_w (&em_s, pin_gpr[m.rm], A64_W0);
            }
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Group 5 (0xFF): /0 INC r/m32, /1 DEC r/m32, /2 CALL r/m32, /4 JMP r/m32, /6 PUSH r/m32 */
        if (op == 0xFFu) {
            uint32 noff = op_off + 1u;
            MODRM32 m;
            if (!decode_modrm32 (page_ptr, &noff, &m)) break;
            if (m.reg == 0 || m.reg == 1) {
                t_bool dead_f = next_insn_kills_flags (page_ptr, noff);
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
                    if (!dead_f)
                        em_save_step_eflags (&em_s);
                } else {
                    em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
                }
                if (dead_f) {
                    if (m.reg == 0) em_add_w_imm (&em_s, A64_W12, A64_W10, 1u);
                    else            em_sub_w_imm (&em_s, A64_W12, A64_W10, 1u);
                } else {
                    em_movz_w (&em_s, A64_W11, 1u, 0u);
                    em_alu32_arith (&em_s, (m.reg == 0) ? 8 : 9, A64_W12, A64_W10, A64_W11);
                }
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_smc_set (&em_s, page_lin + noff, 0u);
                    em_tlb_store_pin (&em_s, A64_W12, 4u, insn_eip);
                    if (!dead_f)
                        em_clear_step_eflags (&em_s);
                } else {
                    em_mov_w (&em_s, pin_gpr[m.rm], A64_W12);
                }
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            if (m.reg == 6) {
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
                }
                em_sub_w_imm (&em_s, A64_W9, A64_W28, 4u);
                em_smc_set (&em_s, page_lin + noff, 4u);
                em_tlb_store_pin (&em_s, A64_W10, 4u, insn_eip);
                em_sub_w_imm (&em_s, A64_W28, A64_W28, 4u);
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            if (m.reg == 2) { /* CALL r/m32 (block terminator) */
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
                }
                em_str_w (&em_s, A64_W10, 31u, 96u); /* stash target in [SP, #96] */
                em_sub_w_imm (&em_s, A64_W9, A64_W28, 4u);
                em_mov_imm32 (&em_s, A64_W10, page_lin + noff);
                em_tlb_store_pin (&em_s, A64_W10, 4u, insn_eip);
                em_sub_w_imm (&em_s, A64_W28, A64_W28, 4u);
                em_ldr_w (&em_s, A64_W10, 31u, 96u);
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                term_wrote_eip = TRUE;
                break;
            }
            if (m.reg == 4) { /* JMP r/m32 (block terminator) */
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, A64_W10, pin_gpr[m.rm]);
                }
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                term_wrote_eip = TRUE;
                break;
            }
            break;
        }

        /* Two-byte 0x0F opcodes: CMOVcc (40..4F), MOVZX (B6/B7), MOVSX (BE/BF), IMUL (AF), SETcc (90..9F), Jcc rel32 (80..8F) */
        if (op == 0x0Fu) {
            if (op_off + 2u > 0x1000u) break;
            uint8 op2 = page_ptr[op_off + 1u];
            if (op2 >= 0x40u && op2 <= 0x4Fu) { /* CMOVcc r32, r/m32 -> CSEL */
                uint32 noff = op_off + 2u;
                MODRM32 m;
                if (!decode_modrm32 (page_ptr, &noff, &m)) break;
                int a64_cc = (!m.is_mem) ? jit_nzcv_to_a64_cond (prev_nzcv, op2 & 0x0F) : -1;
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W12, 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, A64_W12, pin_gpr[m.rm]);
                }
                if (a64_cc >= 0) {
                    em_csel_w (&em_s, pin_gpr[m.reg], A64_W12, pin_gpr[m.reg], (uint32)a64_cc);
                    nzcv_mode = prev_nzcv;
                } else {
                    emit_eval_jcc (&em_s, op2 & 0x0F);
                    em_subs_w_imm (&em_s, A64_WZR, A64_W9, 0u);
                    em_csel_w (&em_s, pin_gpr[m.reg], A64_W12, pin_gpr[m.reg], A64_NE);
                }
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            if (op2 == 0xB6u || op2 == 0xB7u || op2 == 0xBEu || op2 == 0xBFu) {
                uint32 noff = op_off + 2u;
                MODRM32 m;
                if (!decode_modrm32 (page_ptr, &noff, &m)) break;
                uint32 sz = (op2 == 0xB6u || op2 == 0xBEu) ? 1u : 2u;
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W10, sz, insn_eip);
                } else if (sz == 1u) {
                    em_pin_rd8 (&em_s, A64_W10, m.rm);
                } else {
                    em_pin_rd16 (&em_s, A64_W10, m.rm);
                }
                if (op2 == 0xBEu)      em_sxtb_w (&em_s, A64_W10, A64_W10);
                else if (op2 == 0xBFu) em_sxth_w (&em_s, A64_W10, A64_W10);
                em_mov_w (&em_s, pin_gpr[m.reg], A64_W10);
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            if (op2 == 0xAFu) { /* IMUL r32, r/m32 */
                uint32 noff = op_off + 2u;
                MODRM32 m;
                if (!decode_modrm32 (page_ptr, &noff, &m)) break;
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_tlb_load_pin (&em_s, A64_W2, 4u, insn_eip);
                } else {
                    em_mov_w (&em_s, A64_W2, pin_gpr[m.rm]);
                }
                em_mov_w (&em_s, A64_W1, pin_gpr[m.reg]);
                em_pin_spill_caller (&em_s);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_imul32_helper);
                em_blr (&em_s, A64_X11);
                em_pin_reload_caller (&em_s);
                em_mov_w (&em_s, pin_gpr[m.reg], A64_W0);
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            if (op2 >= 0x90u && op2 <= 0x9Fu) { /* SETcc r/m8 */
                uint32 noff = op_off + 2u;
                MODRM32 m;
                if (!decode_modrm32 (page_ptr, &noff, &m)) break;
                int a64_cc = jit_nzcv_to_a64_cond (prev_nzcv, op2 & 0x0F);
                if (a64_cc >= 0) {
                    em_cset_w (&em_s, A64_W10, (uint32)a64_cc);
                } else {
                    emit_eval_jcc (&em_s, op2 & 0x0F);
                    em_mov_w (&em_s, A64_W10, A64_W9);
                }
                if (m.is_mem) {
                    emit_ea32_pin_seg (&em_s, &m, seg_ovr);
                    em_smc_set (&em_s, page_lin + noff, 0u);
                    em_tlb_store_pin (&em_s, A64_W10, 1u, insn_eip);
                } else {
                    em_pin_wr8 (&em_s, m.rm, A64_W10);
                    if (a64_cc >= 0)
                        nzcv_mode = prev_nzcv;
                }
                off = noff;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            if (op2 >= 0x80u && op2 <= 0x8Fu) {
                if (off + 6u > 0x1000u) break;
                int32 disp = (int32)((uint32)page_ptr[off + 2u] | ((uint32)page_ptr[off + 3u] << 8) |
                                     ((uint32)page_ptr[off + 4u] << 16) | ((uint32)page_ptr[off + 5u] << 24));
                uint32 fall = insn_eip + 6u;
                uint32 targ = (uint32)((int32)fall + disp);
                int a64_cc = jit_nzcv_to_a64_cond (prev_nzcv, op2 & 0x0F);
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                uint32 b_taken = 0;
                if (a64_cc >= 0) {
                    b_taken = em_bcond_placeholder (&em_s, (uint32)a64_cc);
                } else {
                    emit_eval_jcc (&em_s, op2 & 0x0F);
                    b_taken = em_cbz_placeholder (&em_s, A64_W9, TRUE); /* CBNZ */
                }
                /* Not taken -> fall */
                if (fall == start_eip) {
                    em_subs_w_imm (&em_s, A64_WZR, A64_W20, JIT_CHAIN_BUDGET - 1u);
                    int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                    em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                    em_mov_imm32 (&em_s, A64_W10, fall);
                    em_str_w (&em_s, A64_W10, A64_X19, eip_off);
                    exit_patches[n_exit_patches++] = em_b_placeholder (&em_s);
                } else {
                    emit_pm32_chain_exit (ctx, &em_s, fall, pa_page, page_lin, pg, cur_pgen,
                                          eip_off, chains, &n_chains, exit_patches, &n_exit_patches, FALSE);
                }
                /* Taken -> targ */
                if (a64_cc >= 0) em_patch_bcond (&em_s, b_taken, em_s.n);
                else             em_patch_cbz (&em_s, b_taken, em_s.n);
                if (targ == start_eip) {
                    uint32 b_wrf = 0;
                    if (em_s.smp_tso) {
                        em_ldr_w (&em_s, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_flush_wr_req));
                        b_wrf = em_cbz_placeholder (&em_s, A64_W11, TRUE);
                    }
                    em_subs_w_imm (&em_s, A64_WZR, A64_W20, JIT_CHAIN_BUDGET - 1u);
                    int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                    em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                    if (em_s.smp_tso) em_patch_cbz (&em_s, b_wrf, em_s.n);
                    em_mov_imm32 (&em_s, A64_W10, targ);
                    em_str_w (&em_s, A64_W10, A64_X19, eip_off);
                } else {
                    emit_pm32_chain_exit (ctx, &em_s, targ, pa_page, page_lin, pg, cur_pgen,
                                          eip_off, chains, &n_chains, exit_patches, &n_exit_patches, TRUE);
                }
                off += 6u;
                n_insns++;
                term_wrote_eip = TRUE;
                break;
            }
            break;
        }

        /* Jcc rel8 (0x70..0x7F) */
        if (op >= 0x70u && op <= 0x7Fu) {
            if (off + 2u > 0x1000u) break;
            int32 disp = (int32)(int8)page_ptr[off + 1u];
            uint32 fall = insn_eip + 2u;
            uint32 targ = (uint32)((int32)fall + disp);
            int a64_cc = jit_nzcv_to_a64_cond (prev_nzcv, op & 0x0F);
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            uint32 b_taken = 0;
            if (a64_cc >= 0) {
                b_taken = em_bcond_placeholder (&em_s, (uint32)a64_cc);
            } else {
                emit_eval_jcc (&em_s, op & 0x0F);
                b_taken = em_cbz_placeholder (&em_s, A64_W9, TRUE); /* CBNZ */
            }
            if (fall == start_eip) {
                uint32 b_wrf = 0;
                if (em_s.smp_tso) {
                    em_ldr_w (&em_s, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_flush_wr_req));
                    b_wrf = em_cbz_placeholder (&em_s, A64_W11, TRUE);
                }
                em_subs_w_imm (&em_s, A64_WZR, A64_W20, JIT_CHAIN_BUDGET - 1u);
                int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                if (em_s.smp_tso) em_patch_cbz (&em_s, b_wrf, em_s.n);
                em_mov_imm32 (&em_s, A64_W10, fall);
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
                exit_patches[n_exit_patches++] = em_b_placeholder (&em_s);
            } else {
                emit_pm32_chain_exit (ctx, &em_s, fall, pa_page, page_lin, pg, cur_pgen,
                                      eip_off, chains, &n_chains, exit_patches, &n_exit_patches, FALSE);
            }
            if (a64_cc >= 0) em_patch_bcond (&em_s, b_taken, em_s.n);
            else             em_patch_cbz (&em_s, b_taken, em_s.n);
            if (targ == start_eip) {
                uint32 b_wrf = 0;
                if (em_s.smp_tso) {
                    em_ldr_w (&em_s, A64_W11, A64_X19, (uint32)offsetof (X86_CPU_CTX, tlb_flush_wr_req));
                    b_wrf = em_cbz_placeholder (&em_s, A64_W11, TRUE);
                }
                em_subs_w_imm (&em_s, A64_WZR, A64_W20, JIT_CHAIN_BUDGET - 1u);
                int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                if (em_s.smp_tso) em_patch_cbz (&em_s, b_wrf, em_s.n);
                em_mov_imm32 (&em_s, A64_W10, targ);
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
            } else {
                emit_pm32_chain_exit (ctx, &em_s, targ, pa_page, page_lin, pg, cur_pgen,
                                      eip_off, chains, &n_chains, exit_patches, &n_exit_patches, TRUE);
            }
            off += 2u;
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        /* LOOP rel8 (0xE2) / JECXZ rel8 (0xE3) */
        if (op == 0xE2u || op == 0xE3u) {
            if (off + 2u > 0x1000u) break;
            int32 disp = (int32)(int8)page_ptr[off + 1u];
            uint32 fall = insn_eip + 2u;
            uint32 targ = (uint32)((int32)fall + disp);
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            if (op == 0xE2u) {
                em_sub_w_imm (&em_s, A64_W25, A64_W25, 1u);
                if (targ == start_eip) {
                    uint32 b_not_taken = em_cbz_placeholder (&em_s, A64_W25, FALSE);
                    em_subs_w_imm (&em_s, A64_WZR, A64_W20, 4095u);
                    int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                    em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                    em_mov_imm32 (&em_s, A64_W10, targ);
                    uint32 b_end = em_b_placeholder (&em_s);
                    em_patch_cbz (&em_s, b_not_taken, em_s.n);
                    em_mov_imm32 (&em_s, A64_W10, fall);
                    em_patch_b (&em_s, b_end, em_s.n);
                } else {
                    uint32 b_not_taken = em_cbz_placeholder (&em_s, A64_W25, FALSE);
                    em_mov_imm32 (&em_s, A64_W10, targ);
                    uint32 b_end = em_b_placeholder (&em_s);
                    em_patch_cbz (&em_s, b_not_taken, em_s.n);
                    em_mov_imm32 (&em_s, A64_W10, fall);
                    em_patch_b (&em_s, b_end, em_s.n);
                }
            } else { /* JECXZ: branch if ECX == 0 */
                uint32 b_not_taken = em_cbz_placeholder (&em_s, A64_W25, TRUE);
                em_mov_imm32 (&em_s, A64_W10, targ);
                uint32 b_end = em_b_placeholder (&em_s);
                em_patch_cbz (&em_s, b_not_taken, em_s.n);
                em_mov_imm32 (&em_s, A64_W10, fall);
                em_patch_b (&em_s, b_end, em_s.n);
            }
            em_str_w (&em_s, A64_W10, A64_X19, eip_off);
            off += 2u;
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        /* JMP rel8 (0xEB) / JMP rel32 (0xE9) */
        if (op == 0xEBu || op == 0xE9u) {
            uint32 sz = (op == 0xEBu) ? 2u : 5u;
            if (off + sz > 0x1000u) break;
            int32 disp = (op == 0xEBu)
                ? (int32)(int8)page_ptr[off + 1u]
                : (int32)((uint32)page_ptr[off + 1u] | ((uint32)page_ptr[off + 2u] << 8) |
                          ((uint32)page_ptr[off + 3u] << 16) | ((uint32)page_ptr[off + 4u] << 24));
            uint32 targ = (uint32)((int32)(insn_eip + sz) + disp);
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            emit_pm32_chain_exit (ctx, &em_s, targ, pa_page, page_lin, pg, cur_pgen,
                                  eip_off, chains, &n_chains, exit_patches, &n_exit_patches, TRUE);
            off += sz;
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        /* CALL rel32 (0xE8) */
        if (op == 0xE8u) {
            if (off + 5u > 0x1000u) break;
            int32 disp = (int32)((uint32)page_ptr[off + 1u] | ((uint32)page_ptr[off + 2u] << 8) |
                                 ((uint32)page_ptr[off + 3u] << 16) | ((uint32)page_ptr[off + 4u] << 24));
            uint32 ret_eip = insn_eip + 5u;
            uint32 targ = (uint32)((int32)ret_eip + disp);
            em_sub_w_imm (&em_s, A64_W9, A64_W28, 4u);
            em_mov_imm32 (&em_s, A64_W10, ret_eip);
            em_tlb_store_pin (&em_s, A64_W10, 4u, insn_eip);
            em_sub_w_imm (&em_s, A64_W28, A64_W28, 4u);
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            emit_pm32_chain_exit (ctx, &em_s, targ, pa_page, page_lin, pg, cur_pgen,
                                  eip_off, chains, &n_chains, exit_patches, &n_exit_patches, TRUE);
            off += 5u;
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        /* RET (0xC3) / RET imm16 (0xC2) */
        if (op == 0xC3u || op == 0xC2u) {
            uint32 sz = (op == 0xC2u) ? 3u : 1u;
            if (off + sz > 0x1000u) break;
            uint32 pop_extra = (op == 0xC2u)
                ? ((uint32)page_ptr[off + 1u] | ((uint32)page_ptr[off + 2u] << 8))
                : 0u;
            em_mov_w (&em_s, A64_W9, A64_W28);
            em_tlb_load_pin (&em_s, A64_W10, 4u, insn_eip);
            if (4u + pop_extra < 4096u) {
                em_add_w_imm (&em_s, A64_W28, A64_W28, 4u + pop_extra);
            } else {
                em_mov_imm32 (&em_s, A64_W11, 4u + pop_extra);
                em_add_w (&em_s, A64_W28, A64_W28, A64_W11);
            }
            em_str_w (&em_s, A64_W10, A64_X19, eip_off);
            off += sz;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        break;
    }

    if (n_insns == 0 || em_s.overflow)
        return 0;

    if (!term_wrote_eip) {
        emit_pm32_chain_exit (ctx, &em_s, page_lin + off, pa_page, page_lin, pg, cur_pgen,
                              eip_off, chains, &n_chains, exit_patches, &n_exit_patches, TRUE);
    }
    uint32 exit_lbl = em_s.n;
    for (uint32 ep = 0; ep < n_exit_patches; ep++)
        em_patch_b (&em_s, exit_patches[ep], exit_lbl);
    em_leave_pm32 (&em_s);
    if (em_s.overflow)
        return 0;

    size_t byte_len = (size_t)em_s.n * 4u;
    if (jv->arena_used + byte_len + 16u > JIT_ARENA_SIZE)
        jit_flush_vcpu (jv);
    /* [B9/C13] Mark exact decoded byte span (including all terminator bytes) and re-check gen */
    {
        uint32 span = (off > start_off) ? (off - start_off) : 1u;
        jit_mark_page (ctx, start_pa, span);
        if (pg < JIT_BITMAP_PAGES &&
            atomic_load_explicit (&jit_page_gen[pg], memory_order_acquire) != cur_pgen)
            return 0;
    }
    uint8 *dst = jv->arena + jv->arena_used;
    void *dst_body = (void *)(dst + loop_top_idx * 4u);

    /* Resolve forward chains to already-compiled targets before copying to arena */
    for (uint32 c = 0; c < n_chains; c++) {
        PM32_CHAIN_SITE *cs = &chains[c];
        void *tbody = jit_pm32_lookup_body (jv, cs->target_pa, cs->target_eip, flags_key, cs->target_pgen);
        if (tbody != NULL) {
            ptrdiff_t rel = ((const uint8 *)tbody - (dst + cs->code_idx * 4u)) >> 2;
            if (rel >= -0x02000000 && rel <= 0x01FFFFFF)
                code_buf[cs->code_idx] = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
        } else if (jv->chain_count < JIT_MAX_CHAIN_LINKS) {
            JIT_CHAIN_LINK *lk = &jv->chain_links[jv->chain_count++];
            lk->insn_ptr  = (uint32 *)(void *)(dst + cs->code_idx * 4u);
            lk->start_pa  = cs->target_pa;
            lk->start_eip = cs->target_eip;
            lk->flags_key = flags_key;
            lk->gen       = jv->gen;
            lk->page_idx  = cs->target_pg;
            lk->page_gen  = cs->target_pgen;
        }
    }

    jit_write_begin (dst, byte_len);
    memcpy (dst, code_buf, byte_len);
    jit_write_end (dst, byte_len);
    jv->arena_used += (uint32)((byte_len + 15u) & ~15u);

    slot->start_pa  = start_pa;
    slot->start_eip = start_eip;
    slot->flags_key = flags_key;
    slot->gen       = jv->gen;
    slot->page_idx  = pg;
    slot->page_gen  = (pg < JIT_BITMAP_PAGES) ? jit_page_gen[pg] : 0u;
    slot->hits      = 0;
    slot->fn        = (x86_jit_fn)(void *)dst;
    slot->body      = dst_body;
    jv->stat_compiled_32++;

    /* Back-patch any earlier blocks waiting to chain directly into this block */
    for (uint32 i = 0; i < jv->chain_count; ) {
        JIT_CHAIN_LINK *lk = &jv->chain_links[i];
        if (lk->gen == jv->gen && lk->start_pa == start_pa &&
            lk->start_eip == start_eip && lk->flags_key == flags_key &&
            lk->page_idx == pg && lk->page_gen == slot->page_gen) {
            ptrdiff_t rel = ((const uint8 *)dst_body - (const uint8 *)lk->insn_ptr) >> 2;
            if (rel >= -0x02000000 && rel <= 0x01FFFFFF) {
                jit_write_begin (lk->insn_ptr, 4u);
                *lk->insn_ptr = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
                jit_write_end (lk->insn_ptr, 4u);
            }
            jv->chain_links[i] = jv->chain_links[--jv->chain_count];
            continue;
        }
        i++;
    }

    return slot->fn (ctx);
}

/* =========================================================================
 * 16-Bit Real-Mode Block Compiler (page-bounded, SMC-safe)
 * ========================================================================= */
static void emit_call_alu16 (EMIT *e, int aop, uint32 b_is_reg, uint32 b_val, int dst_reg, int src_reg)
{
    int no_wb = (aop & 0x10) != 0;
    int real_op = aop & 0x0F;
    em_mov_x (e, A64_X0, A64_X19);
    em_mov_imm32 (e, A64_W1, (uint32)real_op);
    em_ldrh_w (e, A64_W2, A64_X19, reg_off16 (src_reg));
    if (b_is_reg)
        em_ldrh_w (e, A64_W3, A64_X19, reg_off16 ((int)b_val));
    else
        em_mov_imm32 (e, A64_W3, b_val & 0xFFFFu);
    em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)jit_alu16_helper);
    em_blr (e, A64_X11);
    if (!no_wb && real_op != 7)
        em_strh_w (e, A64_W0, A64_X19, reg_off16 (dst_reg));
}

static void emit_call_alu8 (EMIT *e, int aop, uint32 b_is_reg, uint32 b_val, int dst_reg, int src_reg)
{
    int no_wb = (aop & 0x10) != 0;
    int real_op = aop & 0x0F;
    em_mov_x (e, A64_X0, A64_X19);
    em_mov_imm32 (e, A64_W1, (uint32)real_op);
    em_ldrb_w (e, A64_W2, A64_X19, reg_off8 (src_reg));
    if (b_is_reg)
        em_ldrb_w (e, A64_W3, A64_X19, reg_off8 ((int)b_val));
    else
        em_mov_imm32 (e, A64_W3, b_val & 0xFFu);
    em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
    em_blr (e, A64_X11);
    if (!no_wb && real_op != 7)
        em_strb_w (e, A64_W0, A64_X19, reg_off8 (dst_reg));
}

static void jit_rm16_incdec_helper (X86_CPU_CTX *ctx, uint32 reg, uint32 is_dec)
{
    uint32 saved_cf = ctx->eflags & FL_CF;
    uint16 res = jit_alu16_helper (ctx, is_dec ? 5u : 0u, (uint16)ctx->er[reg], 1u);
    ctx->eflags = (ctx->eflags & ~FL_CF) | saved_cf;
    ctx->er[reg] = (ctx->er[reg] & 0xFFFF0000u) | (uint32)res;
}

static void jit_rm16_push16_helper (X86_CPU_CTX *ctx, uint32 val)
{
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    uint16 sp = (uint16)((ctx->er[REG_SP] - 2u) & 0xFFFFu);
    ctx->er[REG_SP] = (ctx->er[REG_SP] & 0xFFFF0000u) | sp;
    uint32 pa = (ctx->segc[SEG_SS].base + (uint32)sp) & a20;
    x86_phys_wr16 (pa, (uint16)val);
    x86_jit_invalidate_phys_range (pa, 2u);
}

static uint32 jit_rm16_pop16_helper (X86_CPU_CTX *ctx)
{
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    uint16 sp = (uint16)(ctx->er[REG_SP] & 0xFFFFu);
    uint32 pa = (ctx->segc[SEG_SS].base + (uint32)sp) & a20;
    uint16 val = x86_phys_rd16 (pa);
    ctx->er[REG_SP] = (ctx->er[REG_SP] & 0xFFFF0000u) | (uint16)((sp + 2u) & 0xFFFFu);
    return val;
}

static void jit_rm16_pop_seg_helper (X86_CPU_CTX *ctx, uint32 seg_i)
{
    uint16 val = (uint16)jit_rm16_pop16_helper (ctx);
    ctx->seg[seg_i] = val;
    ctx->segc[seg_i].base = ((uint32)val) << 4;
}

/* Compute 16-bit effective offset (without segment base) for ModRM (mod != 3). */
static uint16 jit_rm16_ea_off (const X86_CPU_CTX *ctx, uint32 rm, int32 disp)
{
    uint32 off = 0;
    switch (rm & 7u) {
    case 0: off = (ctx->er[REG_BX] & 0xFFFFu) + (ctx->er[REG_SI] & 0xFFFFu); break;
    case 1: off = (ctx->er[REG_BX] & 0xFFFFu) + (ctx->er[REG_DI] & 0xFFFFu); break;
    case 2: off = (ctx->er[REG_BP] & 0xFFFFu) + (ctx->er[REG_SI] & 0xFFFFu); break;
    case 3: off = (ctx->er[REG_BP] & 0xFFFFu) + (ctx->er[REG_DI] & 0xFFFFu); break;
    case 4: off = (ctx->er[REG_SI] & 0xFFFFu); break;
    case 5: off = (ctx->er[REG_DI] & 0xFFFFu); break;
    case 6: off = (ctx->er[REG_BP] & 0xFFFFu); break;
    case 7: off = (ctx->er[REG_BX] & 0xFFFFu); break;
    }
    return (uint16)((off + (uint32)disp) & 0xFFFFu);
}

static uint32 jit_rm16_mem_rd_helper (X86_CPU_CTX *ctx, uint32 seg_rm_mod, int32 disp, uint32 is_word)
{
    uint32 seg_idx = (seg_rm_mod >> 8) & 3u;
    uint32 mod = (seg_rm_mod >> 4) & 3u;
    uint32 rm  = seg_rm_mod & 7u;
    uint16 off = (mod == 0u && rm == 6u) ? (uint16)(disp & 0xFFFF) : jit_rm16_ea_off (ctx, rm, disp);
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    uint32 pa  = (ctx->segc[seg_idx].base + (uint32)off) & a20;
    return is_word ? (uint32)x86_phys_rd16 (pa) : (uint32)x86_phys_rd8 (pa);
}

static void jit_rm16_mem_wr_helper (X86_CPU_CTX *ctx, uint32 seg_rm_mod, int32 disp, uint32 val)
{
    uint32 is_word = (seg_rm_mod >> 16) & 1u;
    uint32 seg_idx = (seg_rm_mod >> 8) & 3u;
    uint32 mod = (seg_rm_mod >> 4) & 3u;
    uint32 rm  = seg_rm_mod & 7u;
    uint16 off = (mod == 0u && rm == 6u) ? (uint16)(disp & 0xFFFF) : jit_rm16_ea_off (ctx, rm, disp);
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    uint32 pa  = (ctx->segc[seg_idx].base + (uint32)off) & a20;
    if (is_word) {
        x86_phys_wr16 (pa, (uint16)val);
        x86_jit_invalidate_phys_range (pa, 2u);
    } else {
        x86_phys_wr8 (pa, (uint8)val);
        x86_jit_invalidate_phys_range (pa, 1u);
    }
}

/* Exact 16-bit Real-Mode REP MOVSB/MOVSW/STOSB/STOSW helper (A20 & SMC-safe). */
static void jit_rm16_rep_str_helper (X86_CPU_CTX *ctx, uint32 op_seg)
{
    uint32 op      = op_seg & 0xFFu;
    uint32 src_seg = (op_seg >> 8) & 3u;
    uint16 cnt     = (uint16)(ctx->er[REG_CX] & 0xFFFFu);
    if (cnt == 0u)
        return;
    uint32 a20  = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    int32  step = (ctx->eflags & FL_DF) ? -1 : 1;
    uint16 sz   = (op == 0xA5u || op == 0xABu) ? 2u : 1u;
    int32  delta = step * (int32)sz;
    uint32 sbase = ctx->segc[src_seg].base;
    uint32 dbase = ctx->segc[SEG_ES].base;
    uint16 si    = (uint16)(ctx->er[REG_SI] & 0xFFFFu);
    uint16 di    = (uint16)(ctx->er[REG_DI] & 0xFFFFu);
    uint16 ax    = (uint16)(ctx->er[REG_AX] & 0xFFFFu);

    if (op == 0xAAu || op == 0xABu) { /* REP STOSB / STOSW */
        while (cnt > 0u) {
            uint32 dpa = (dbase + di) & a20;
            if (sz == 2u) {
                x86_phys_wr16 (dpa, ax);
                x86_jit_invalidate_phys_range (dpa, 2u);
            } else {
                x86_phys_wr8 (dpa, (uint8)ax);
                x86_jit_invalidate_phys_range (dpa, 1u);
            }
            di = (uint16)((di + delta) & 0xFFFFu);
            cnt--;
        }
        ctx->er[REG_DI] = (ctx->er[REG_DI] & 0xFFFF0000u) | di;
        ctx->er[REG_CX] = (ctx->er[REG_CX] & 0xFFFF0000u);
    } else if (op == 0xA4u || op == 0xA5u) { /* REP MOVSB / MOVSW */
        while (cnt > 0u) {
            uint32 spa = (sbase + si) & a20;
            uint32 dpa = (dbase + di) & a20;
            if (sz == 2u) {
                uint16 v = x86_phys_rd16 (spa);
                x86_phys_wr16 (dpa, v);
                x86_jit_invalidate_phys_range (dpa, 2u);
            } else {
                uint8 v = x86_phys_rd8 (spa);
                x86_phys_wr8 (dpa, v);
                x86_jit_invalidate_phys_range (dpa, 1u);
            }
            si = (uint16)((si + delta) & 0xFFFFu);
            di = (uint16)((di + delta) & 0xFFFFu);
            cnt--;
        }
        ctx->er[REG_SI] = (ctx->er[REG_SI] & 0xFFFF0000u) | si;
        ctx->er[REG_DI] = (ctx->er[REG_DI] & 0xFFFF0000u) | di;
        ctx->er[REG_CX] = (ctx->er[REG_CX] & 0xFFFF0000u);
    }
}

/* Decode 16-bit ModRM displacement length and signed displacement; returns FALSE on page boundary. */
static t_bool jit_rm16_read_disp (uint32 paddr, uint32 pg1, uint8 modrm, int32 *out_disp, uint32 *out_len)
{
    uint32 mod = (modrm >> 6) & 3u;
    uint32 rm  = modrm & 7u;
    if (mod == 1u) {
        if (((paddr + 2u) >> 12) != pg1) return FALSE;
        *out_disp = (int32)(int8)x86_phys_rd8 (paddr + 2u);
        *out_len  = 1u;
        return TRUE;
    }
    if (mod == 2u || (mod == 0u && rm == 6u)) {
        if (((paddr + 3u) >> 12) != pg1) return FALSE;
        uint16 d = (uint16)x86_phys_rd8 (paddr + 2u) | ((uint16)x86_phys_rd8 (paddr + 3u) << 8);
        *out_disp = (mod == 2u) ? (int32)(int16)d : (int32)(uint32)d;
        *out_len  = 2u;
        return TRUE;
    }
    *out_disp = 0;
    *out_len  = 0u;
    return TRUE;
}

static uint32 jit_rm16_default_seg (uint32 mod, uint32 rm, int seg_ovr)
{
    if (seg_ovr >= 0)
        return (uint32)seg_ovr;
    if ((rm == 2u || rm == 3u) || (rm == 6u && mod != 0u))
        return SEG_SS;
    return SEG_DS;
}

static uint32 jit_rm16_cond_eval (X86_CPU_CTX *ctx, uint32 cc)
{
    uint32 f = ctx->eflags;
    t_bool cf = (f & FL_CF) != 0u;
    t_bool pf = (f & FL_PF) != 0u;
    t_bool zf = (f & FL_ZF) != 0u;
    t_bool sf = (f & FL_SF) != 0u;
    t_bool of = (f & FL_OF) != 0u;
    switch (cc & 0xFu) {
    case 0: return of;
    case 1: return !of;
    case 2: return cf;
    case 3: return !cf;
    case 4: return zf;
    case 5: return !zf;
    case 6: return cf || zf;
    case 7: return !cf && !zf;
    case 8: return sf;
    case 9: return !sf;
    case 10: return pf;
    case 11: return !pf;
    case 12: return sf != of;
    case 13: return sf == of;
    case 14: return zf || (sf != of);
    case 15: return !zf && (sf == of);
    }
    return 0u;
}

typedef struct {
    uint8  mod, reg, rm;
    t_bool is_mem;
    uint16 disp;
    int    default_seg;
} MODRM16;

static void emit_ea16 (EMIT *e, const MODRM16 *m);

typedef struct {
    uint32 code_idx;
    uint32 target_pa;
    uint32 target_eip;
    uint32 target_flags;
    uint32 target_pg;
    uint32 target_pgen;
} RM16_CHAIN_SITE;

static inline void *jit_slot_lookup_body (X86_JIT_VCPU *jv, uint32 set_idx,
                                          uint32 target_pa, uint32 target_eip,
                                          uint32 flags_key, uint32 target_pgen)
{
    X86_JIT_SLOT *ways = jv->cache[set_idx];
    for (uint32 w = 0; w < JIT_CACHE_WAYS; w++) {
        X86_JIT_SLOT *s = &ways[w];
        if (s->gen == jv->gen && s->body != NULL &&
            s->start_pa == target_pa && s->start_eip == target_eip &&
            s->flags_key == flags_key && s->page_gen == target_pgen)
            return s->body;
    }
    return NULL;
}

static void jit_apply_chain_links (X86_JIT_VCPU *jv, uint8 *dst, void *dst_body,
                                   uint32 start_pa, uint32 start_eip, uint32 flags_key,
                                   uint32 pg, uint32 page_gen)
{
    (void)dst;
    for (uint32 i = 0; i < jv->chain_count; ) {
        JIT_CHAIN_LINK *lk = &jv->chain_links[i];
        if (lk->gen == jv->gen && lk->start_pa == start_pa &&
            lk->start_eip == start_eip && lk->flags_key == flags_key &&
            lk->page_idx == pg && lk->page_gen == page_gen) {
            ptrdiff_t rel = ((const uint8 *)dst_body - (const uint8 *)lk->insn_ptr) >> 2;
            if (rel >= -0x02000000 && rel <= 0x01FFFFFF) {
                jit_write_begin (lk->insn_ptr, 4u);
                *lk->insn_ptr = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
                jit_write_end (lk->insn_ptr, 4u);
            }
            jv->chain_links[i] = jv->chain_links[--jv->chain_count];
            continue;
        }
        i++;
    }
}

static void emit_16_chain_exit (EMIT *e, uint32 target_pa, uint32 target_eip,
                                uint32 target_flags, uint32 target_pg, uint32 target_pgen,
                                uint32 eip_off, uint32 store_eip_val,
                                RM16_CHAIN_SITE *chains, uint32 *n_chains,
                                uint32 *exit_patches, uint32 *n_exit_patches)
{
    if (*n_chains < 4u && *n_exit_patches < e->max_exit_patches && e->n + 20u < e->max) {
        em_subs_w_imm (e, A64_WZR, A64_W20, JIT_CHAIN_BUDGET - 1u);
        uint32 b_budget = em_bcond_placeholder (e, A64_HI);
        em_mov_x_imm64 (e, A64_X11, (t_uint64)(uintptr_t)&jit_page_gen[target_pg]);
        em_ldr_w (e, A64_W12, A64_X11, 0u);
        em_mov_imm32 (e, A64_W13, target_pgen);
        em_subs_w (e, A64_WZR, A64_W12, A64_W13);
        uint32 b_pgen = em_bcond_placeholder (e, A64_NE);
        uint32 chain_idx = em_b_placeholder (e);

        RM16_CHAIN_SITE *cs = &chains[(*n_chains)++];
        cs->code_idx     = chain_idx;
        cs->target_pa    = target_pa;
        cs->target_eip   = target_eip;
        cs->target_flags = target_flags;
        cs->target_pg    = target_pg;
        cs->target_pgen  = target_pgen;

        uint32 miss_lbl = e->n;
        em_patch_b (e, chain_idx, miss_lbl);
        em_patch_bcond (e, b_budget, miss_lbl);
        em_patch_bcond (e, b_pgen, miss_lbl);
        em_movz_w (e, A64_W9, store_eip_val & 0xFFFFu, 0u);
        em_str_w (e, A64_W9, A64_X19, eip_off);
        exit_patches[(*n_exit_patches)++] = em_b_placeholder (e);
        return;
    }
    em_movz_w (e, A64_W9, store_eip_val & 0xFFFFu, 0u);
    em_str_w (e, A64_W9, A64_X19, eip_off);
    if (*n_exit_patches < e->max_exit_patches)
        exit_patches[(*n_exit_patches)++] = em_b_placeholder (e);
    else
        e->overflow = TRUE;
}

static uint32 jit_compile_rm16 (X86_CPU_CTX *ctx, X86_JIT_SLOT *slot,
                                uint32 cs_base, uint32 start_eip, uint32 flags_key)
{
    X86_JIT_VCPU *jv = &jit_vcpu[ctx->apic_id];
    if (jit_ensure_arena (jv) != SCPE_OK)
        return 0;
    if (jv->arena_used + (JIT_MAX_EMIT * 4u) > JIT_ARENA_SIZE)
        jit_flush_vcpu (jv);

    uint32 code_buf[JIT_MAX_EMIT];
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    uint32 start_pa = (cs_base + start_eip) & a20;
    uint32 pg1 = start_pa >> 12;
    uint32 cur_pgen = 0;
    uint32 eip = start_eip;
    uint32 start_off = start_pa & 0xFFFu;
    uint32 max_off = start_off + 1u;
    uint32 n_insns = 0;
    uint32 eflags_off = (uint32)offsetof (X86_CPU_CTX, eflags);
    uint32 eip_off    = (uint32)offsetof (X86_CPU_CTX, eip);
    uint32 cx_off     = reg_off16 (REG_CX);
    t_bool have_loop  = FALSE;
    t_bool term_wrote_eip = FALSE;
    RM16_CHAIN_SITE chains[4];
    uint32 n_chains = 0;
    uint32 exit_patches[64];
    uint32 n_exit_patches = 0;

    if (pg1 >= JIT_BITMAP_PAGES)
        return 0;
    /* [B9] Arm code bitmap + initial line BEFORE snapshotting gen & decoding */
    jit_mark_page (ctx, start_pa, 1u);
    cur_pgen = atomic_load_explicit (&jit_page_gen[pg1], memory_order_acquire);

    EMIT em_s = { code_buf, 0, JIT_MAX_EMIT, FALSE, (flags_key & 0x20u) != 0u,
                  pg1, cur_pgen, 0xFFFFFFFFu, 0u, exit_patches, &n_exit_patches, 64u };

    em_enter (&em_s, 1u);
    uint32 loop_top_idx = em_s.n;

    while (n_insns < JIT_MAX_INSNS && em_s.n < (JIT_MAX_EMIT - 160u)) {
        uint32 paddr = (cs_base + eip) & a20;
        /* Keep every 16-bit block strictly inside one 4 KB physical page */
        if ((paddr >> 12) != pg1 || (paddr & 0xFFFu) > 0xFF8u)
            break;
        uint32 insn_start_off = paddr & 0xFFFu;
        if (insn_start_off + 8u > max_off)
            max_off = (insn_start_off + 8u <= 0x1000u) ? (insn_start_off + 8u) : 0x1000u;

        /* Optional segment override prefix (ES/CS/SS/DS) */
        int seg_ovr = -1;
        uint32 pfx_len = 0;
        uint8 op = x86_phys_rd8 (paddr);
        if (op == 0x26u || op == 0x2Eu || op == 0x36u || op == 0x3Eu) {
            seg_ovr = (op == 0x26u) ? SEG_ES : (op == 0x2Eu) ? SEG_CS :
                      (op == 0x36u) ? SEG_SS : SEG_DS;
            pfx_len = 1u;
            paddr = (cs_base + ((eip + 1u) & 0xFFFFu)) & a20;
            if ((paddr >> 12) != pg1)
                break;
            op = x86_phys_rd8 (paddr);
        }

        /* REP/REPE (0xF3) + MOVSB/MOVSW/STOSB/STOSW */
        if (op == 0xF3u) {
            uint8 op2 = x86_phys_rd8 (paddr + 1u);
            if (op2 == 0xA4u || op2 == 0xA5u || op2 == 0xAAu || op2 == 0xABu) {
                uint32 sseg = (seg_ovr >= 0) ? (uint32)seg_ovr : SEG_DS;
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (sseg << 8) | op2);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_rep_str_helper);
                em_blr (&em_s, A64_X11);
                eip = (eip + pfx_len + 2u) & 0xFFFFu;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                /* Break after REP so caller re-checks SMC page generation */
                break;
            }
            break;
        }

        /* Unprefixed segment overrides only make sense on memory/string ops */
        if (op == 0x90u && seg_ovr < 0) {
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        if ((op == 0xF8u || op == 0xFAu || op == 0xFCu) && seg_ovr < 0) {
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
        if ((op == 0xF9u || op == 0xFDu) && seg_ovr < 0) {
            uint32 bit = (op == 0xF9u) ? FL_CF : FL_DF;
            em_ldr_w (&em_s, A64_W9, A64_X19, eflags_off);
            em_mov_imm32 (&em_s, A64_W10, bit);
            em_orr_w (&em_s, A64_W9, A64_W9, A64_W10);
            em_str_w (&em_s, A64_W9, A64_X19, eflags_off);
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* INC r16 (0x40..0x47) / DEC r16 (0x48..0x4F) */
        if (op >= 0x40u && op <= 0x4Fu && seg_ovr < 0) {
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)(op & 7u));
            em_mov_imm32 (&em_s, A64_W2, (op >= 0x48u) ? 1u : 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_incdec_helper);
            em_blr (&em_s, A64_X11);
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* PUSH r16 (0x50..0x57) */
        if (op >= 0x50u && op <= 0x57u && seg_ovr < 0) {
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_ldrh_w (&em_s, A64_W1, A64_X19, reg_off16 (op & 7));
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_push16_helper);
            em_blr (&em_s, A64_X11);
            eip = (eip + 1u) & 0xFFFFu;
            em_smc_check_exit (&em_s, pg1, cur_pgen, eip);
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* POP r16 (0x58..0x5F) */
        if (op >= 0x58u && op <= 0x5Fu && seg_ovr < 0) {
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_pop16_helper);
            em_blr (&em_s, A64_X11);
            em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (op & 7));
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* PUSH ES/CS/SS/DS */
        if ((op == 0x06u || op == 0x0Eu || op == 0x16u || op == 0x1Eu) && seg_ovr < 0) {
            uint32 seg_i = (op >> 3) & 3u;
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_ldrh_w (&em_s, A64_W1, A64_X19, (uint32)offsetof (X86_CPU_CTX, seg[seg_i]));
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_push16_helper);
            em_blr (&em_s, A64_X11);
            eip = (eip + 1u) & 0xFFFFu;
            em_smc_check_exit (&em_s, pg1, cur_pgen, eip);
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* POP ES/SS/DS (updates both selector and hidden real-mode base) */
        if ((op == 0x07u || op == 0x17u || op == 0x1Fu) && seg_ovr < 0) {
            uint32 seg_i = (op >> 3) & 3u;
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, seg_i);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_pop_seg_helper);
            em_blr (&em_s, A64_X11);
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            /* [C16] POP SS creates a 1-instruction interrupt shadow; break block cleanly */
            if (op == 0x17u) {
                em_mov_imm32 (&em_s, A64_W9, 1u);
                em_str_w (&em_s, A64_W9, A64_X19, (uint32)offsetof (X86_CPU_CTX, irq_shadow));
                break;
            }
            continue;
        }
        /* XCHG AX, r16 (0x91..0x97) */
        if (op >= 0x91u && op <= 0x97u && seg_ovr < 0) {
            int r = op & 7;
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_AX));
            em_ldrh_w (&em_s, A64_W10, A64_X19, reg_off16 (r));
            em_strh_w (&em_s, A64_W10, A64_X19, reg_off16 (REG_AX));
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (r));
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* CBW (0x98) */
        if (op == 0x98u && seg_ovr < 0) {
            em_ldrb_w (&em_s, A64_W9, A64_X19, reg_off8 (0));
            em (&em_s, 0x13001D29u); /* sxtb w9, w9 */
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_AX));
            eip = (eip + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* MOV r8, imm8 (0xB0..0xB7) */
        if (op >= 0xB0u && op <= 0xB7u && seg_ovr < 0) {
            uint8 imm = x86_phys_rd8 (paddr + 1u);
            em_movz_w (&em_s, A64_W9, imm, 0);
            em_strb_w (&em_s, A64_W9, A64_X19, reg_off8 (op & 7));
            eip = (eip + 2u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* MOV r16, imm16 (0xB8..0xBF) */
        if (op >= 0xB8u && op <= 0xBFu && seg_ovr < 0) {
            uint16 imm = (uint16)x86_phys_rd8 (paddr + 1u) |
                         ((uint16)x86_phys_rd8 (paddr + 2u) << 8);
            em_movz_w (&em_s, A64_W9, imm, 0);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (op & 7));
            eip = (eip + 3u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* MOV r/m8/16, r or MOV r, r/m8/16 (0x88..0x8B) */
        if (op >= 0x88u && op <= 0x8Bu) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            t_bool is_word = (op == 0x89u || op == 0x8Bu);
            t_bool to_reg  = (op == 0x8Au || op == 0x8Bu);
            if (mod == 3u) {
                int dst = to_reg ? reg : rm;
                int src = to_reg ? rm  : reg;
                if (is_word) {
                    em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (src));
                    em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (dst));
                } else {
                    em_ldrb_w (&em_s, A64_W9, A64_X19, reg_off8 (src));
                    em_strb_w (&em_s, A64_W9, A64_X19, reg_off8 (dst));
                }
                eip = (eip + pfx_len + 2u) & 0xFFFFu;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            int32 disp = 0; uint32 dlen = 0;
            if (!jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                break;
            uint32 sseg = jit_rm16_default_seg (mod, (uint32)rm, seg_ovr);
            uint32 desc = (sseg << 8) | (mod << 4) | (uint32)rm | (is_word ? (1u << 16) : 0u);
            if (to_reg) {
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                em_mov_imm32 (&em_s, A64_W3, is_word ? 1u : 0u);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_rd_helper);
                em_blr (&em_s, A64_X11);
                if (is_word) em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (reg));
                else         em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (reg));
            } else {
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                if (is_word) em_ldrh_w (&em_s, A64_W3, A64_X19, reg_off16 (reg));
                else         em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (reg));
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_wr_helper);
                em_blr (&em_s, A64_X11);
                em_smc_check_exit (&em_s, pg1, cur_pgen, (eip + pfx_len + 2u + dlen) & 0xFFFFu);
            }
            eip = (eip + pfx_len + 2u + dlen) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* LEA r16, m (0x8D) */
        if (op == 0x8Du) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            if (mod == 3u) break;
            int32 disp = 0; uint32 dlen = 0;
            if (!jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                break;
            if (mod == 0u && rm == 6u) {
                em_movz_w (&em_s, A64_W9, (uint32)disp & 0xFFFFu, 0u);
            } else {
                MODRM16 m16;
                m16.mod = (uint8)mod; m16.reg = (uint8)reg; m16.rm = (uint8)rm;
                m16.is_mem = TRUE; m16.disp = (uint16)disp; m16.default_seg = SEG_DS;
                emit_ea16 (&em_s, &m16);
            }
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (reg));
            eip = (eip + pfx_len + 2u + dlen) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* MOV r/m8, imm8 (0xC6 /0) / MOV r/m16, imm16 (0xC7 /0) */
        if (op == 0xC6u || op == 0xC7u) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            if (reg != 0) break;
            t_bool is_word = (op == 0xC7u);
            uint32 isz = is_word ? 2u : 1u;
            int32 disp = 0; uint32 dlen = 0;
            if (mod != 3u && !jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                break;
            if (((paddr + 2u + dlen + isz - 1u) >> 12) != pg1)
                break;
            uint32 imm = is_word
                ? ((uint32)x86_phys_rd8 (paddr + 2u + dlen) | ((uint32)x86_phys_rd8 (paddr + 3u + dlen) << 8))
                : (uint32)x86_phys_rd8 (paddr + 2u + dlen);
            if (mod == 3u) {
                em_movz_w (&em_s, A64_W9, imm, 0u);
                if (is_word) em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (rm));
                else         em_strb_w (&em_s, A64_W9, A64_X19, reg_off8 (rm));
            } else {
                uint32 sseg = jit_rm16_default_seg (mod, (uint32)rm, seg_ovr);
                uint32 desc = (sseg << 8) | (mod << 4) | (uint32)rm | (is_word ? (1u << 16) : 0u);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                em_mov_imm32 (&em_s, A64_W3, imm);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_wr_helper);
                em_blr (&em_s, A64_X11);
                em_smc_check_exit (&em_s, pg1, cur_pgen, (eip + pfx_len + 2u + dlen + isz) & 0xFFFFu);
            }
            eip = (eip + pfx_len + 2u + dlen + isz) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* ALU r/m8/16, r8/16 or r8/16, r/m8/16 */
        if ((op & 0xC0u) == 0 && (op & 7u) <= 3u) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int aop = (op >> 3) & 7;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            t_bool is_word = ((op & 1u) != 0u);
            t_bool to_reg  = ((op & 2u) != 0u);
            if (mod == 3u) {
                int dst = to_reg ? reg : rm;
                int src = to_reg ? rm  : reg;
                if (is_word)
                    emit_call_alu16 (&em_s, aop, 1u, (uint32)src, dst, dst);
                else
                    emit_call_alu8 (&em_s, aop, 1u, (uint32)src, dst, dst);
                eip = (eip + pfx_len + 2u) & 0xFFFFu;
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                n_insns++;
                continue;
            }
            int32 disp = 0; uint32 dlen = 0;
            if (!jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                break;
            uint32 sseg = jit_rm16_default_seg (mod, (uint32)rm, seg_ovr);
            uint32 desc = (sseg << 8) | (mod << 4) | (uint32)rm | (is_word ? (1u << 16) : 0u);
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, desc);
            em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
            em_mov_imm32 (&em_s, A64_W3, is_word ? 1u : 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_rd_helper);
            em_blr (&em_s, A64_X11);
            if (to_reg) {
                em_mov_w (&em_s, A64_W3, A64_W0);
                if (is_word) em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (reg));
                else         em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (reg));
            } else {
                em_mov_w (&em_s, A64_W2, A64_W0);
                if (is_word) em_ldrh_w (&em_s, A64_W3, A64_X19, reg_off16 (reg));
                else         em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (reg));
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_alu16_helper : (void *)jit_alu8_helper));
            em_blr (&em_s, A64_X11);
            if (aop != 7) {
                if (to_reg) {
                    if (is_word) em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (reg));
                    else         em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (reg));
                } else {
                    em_mov_w (&em_s, A64_W3, A64_W0);
                    em_mov_x (&em_s, A64_X0, A64_X19);
                    em_mov_imm32 (&em_s, A64_W1, desc);
                    em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                    em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_wr_helper);
                    em_blr (&em_s, A64_X11);
                    em_smc_check_exit (&em_s, pg1, cur_pgen, (eip + pfx_len + 2u + dlen) & 0xFFFFu);
                }
            }
            eip = (eip + pfx_len + 2u + dlen) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* ALU AL, imm8 / ALU AX, imm16 */
        if ((op & 0xC0u) == 0 && ((op & 7u) == 4u || (op & 7u) == 5u) && seg_ovr < 0) {
            int aop = (op >> 3) & 7;
            if ((op & 7u) == 4u) {
                uint8 imm = x86_phys_rd8 (paddr + 1u);
                emit_call_alu8 (&em_s, aop, 0u, imm, 0, 0);
                eip = (eip + 2u) & 0xFFFFu;
            } else {
                uint16 imm = (uint16)x86_phys_rd8 (paddr + 1u) |
                             ((uint16)x86_phys_rd8 (paddr + 2u) << 8);
                emit_call_alu16 (&em_s, aop, 0u, imm, REG_AX, REG_AX);
                eip = (eip + 3u) & 0xFFFFu;
            }
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* ALU r/m8, imm8 (0x80/0x82), r/m16, imm16 (0x81), r/m16, imm8 (0x83) */
        if (op == 0x80u || op == 0x81u || op == 0x82u || op == 0x83u) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int aop = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            t_bool is_word = (op == 0x81u || op == 0x83u);
            uint32 isz = (op == 0x81u) ? 2u : 1u;
            int32 disp = 0; uint32 dlen = 0;
            if (mod != 3u && !jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                break;
            if (((paddr + 2u + dlen + isz - 1u) >> 12) != pg1)
                break;
            uint32 imm = 0;
            if (op == 0x83u)
                imm = (uint32)(uint16)(int16)(int8)x86_phys_rd8 (paddr + 2u + dlen);
            else if (op == 0x81u)
                imm = (uint32)x86_phys_rd8 (paddr + 2u + dlen) | ((uint32)x86_phys_rd8 (paddr + 3u + dlen) << 8);
            else
                imm = (uint32)x86_phys_rd8 (paddr + 2u + dlen);
            if (mod == 3u) {
                if (is_word) emit_call_alu16 (&em_s, aop, 0u, imm, rm, rm);
                else         emit_call_alu8 (&em_s, aop, 0u, imm, rm, rm);
            } else {
                uint32 sseg = jit_rm16_default_seg (mod, (uint32)rm, seg_ovr);
                uint32 desc = (sseg << 8) | (mod << 4) | (uint32)rm | (is_word ? (1u << 16) : 0u);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                em_mov_imm32 (&em_s, A64_W3, is_word ? 1u : 0u);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_rd_helper);
                em_blr (&em_s, A64_X11);
                em_mov_w (&em_s, A64_W2, A64_W0);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
                em_mov_imm32 (&em_s, A64_W3, imm);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_alu16_helper : (void *)jit_alu8_helper));
                em_blr (&em_s, A64_X11);
                if (aop != 7) {
                    em_mov_w (&em_s, A64_W3, A64_W0);
                    em_mov_x (&em_s, A64_X0, A64_X19);
                    em_mov_imm32 (&em_s, A64_W1, desc);
                    em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                    em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_wr_helper);
                    em_blr (&em_s, A64_X11);
                    em_smc_check_exit (&em_s, pg1, cur_pgen, (eip + pfx_len + 2u + dlen + isz) & 0xFFFFu);
                }
            }
            eip = (eip + pfx_len + 2u + dlen + isz) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* TEST r/m8, r8 (0x84) / TEST r/m16, r16 (0x85) */
        if (op == 0x84u || op == 0x85u) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int reg = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            t_bool is_word = (op == 0x85u);
            if (mod == 3u) {
                if (is_word) emit_call_alu16 (&em_s, 0x14, 1u, (uint32)reg, rm, rm);
                else         emit_call_alu8 (&em_s, 0x14, 1u, (uint32)reg, rm, rm);
                eip = (eip + pfx_len + 2u) & 0xFFFFu;
            } else {
                int32 disp = 0; uint32 dlen = 0;
                if (!jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                    break;
                uint32 sseg = jit_rm16_default_seg (mod, (uint32)rm, seg_ovr);
                uint32 desc = (sseg << 8) | (mod << 4) | (uint32)rm | (is_word ? (1u << 16) : 0u);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                em_mov_imm32 (&em_s, A64_W3, is_word ? 1u : 0u);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_rd_helper);
                em_blr (&em_s, A64_X11);
                em_mov_w (&em_s, A64_W2, A64_W0);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, 4u);
                if (is_word) em_ldrh_w (&em_s, A64_W3, A64_X19, reg_off16 (reg));
                else         em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (reg));
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_alu16_helper : (void *)jit_alu8_helper));
                em_blr (&em_s, A64_X11);
                eip = (eip + pfx_len + 2u + dlen) & 0xFFFFu;
            }
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* TEST AL, imm8 (0xA8) / TEST AX, imm16 (0xA9) */
        if ((op == 0xA8u || op == 0xA9u) && seg_ovr < 0) {
            if (op == 0xA8u) {
                uint8 imm = x86_phys_rd8 (paddr + 1u);
                emit_call_alu8 (&em_s, 0x14, 0u, imm, 0, 0);
                eip = (eip + 2u) & 0xFFFFu;
            } else {
                uint16 imm = (uint16)x86_phys_rd8 (paddr + 1u) |
                             ((uint16)x86_phys_rd8 (paddr + 2u) << 8);
                emit_call_alu16 (&em_s, 0x14, 0u, imm, REG_AX, REG_AX);
                eip = (eip + 3u) & 0xFFFFu;
            }
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* TEST r/m8, imm8 (0xF6 /0) / TEST r/m16, imm16 (0xF7 /0) */
        if (op == 0xF6u || op == 0xF7u) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int sub = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            if (sub != 0 && sub != 1) break;
            t_bool is_word = (op == 0xF7u);
            uint32 isz = is_word ? 2u : 1u;
            int32 disp = 0; uint32 dlen = 0;
            if (mod != 3u && !jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                break;
            if (((paddr + 2u + dlen + isz - 1u) >> 12) != pg1)
                break;
            uint32 imm = is_word
                ? ((uint32)x86_phys_rd8 (paddr + 2u + dlen) | ((uint32)x86_phys_rd8 (paddr + 3u + dlen) << 8))
                : (uint32)x86_phys_rd8 (paddr + 2u + dlen);
            if (mod == 3u) {
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, 4u);
                if (is_word) em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (rm));
                else         em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (rm));
                em_mov_imm32 (&em_s, A64_W3, imm);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_alu16_helper : (void *)jit_alu8_helper));
                em_blr (&em_s, A64_X11);
            } else {
                uint32 sseg = jit_rm16_default_seg (mod, (uint32)rm, seg_ovr);
                uint32 desc = (sseg << 8) | (mod << 4) | (uint32)rm | (is_word ? (1u << 16) : 0u);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                em_mov_imm32 (&em_s, A64_W3, is_word ? 1u : 0u);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_rd_helper);
                em_blr (&em_s, A64_X11);
                em_mov_w (&em_s, A64_W2, A64_W0);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, 4u);
                em_mov_imm32 (&em_s, A64_W3, imm);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_alu16_helper : (void *)jit_alu8_helper));
                em_blr (&em_s, A64_X11);
            }
            eip = (eip + pfx_len + 2u + dlen + isz) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* Shifts/rotates: 0xC0/0xC1 (imm8), 0xD0/0xD1 (1), 0xD2/0xD3 (CL) */
        if (op == 0xC0u || op == 0xC1u || op == 0xD0u || op == 0xD1u || op == 0xD2u || op == 0xD3u) {
            uint8 modrm = x86_phys_rd8 (paddr + 1u);
            uint32 mod = (modrm >> 6) & 3u;
            int sub = (modrm >> 3) & 7;
            int rm  = modrm & 7;
            t_bool is_word = ((op & 1u) != 0u);
            t_bool is_imm  = (op == 0xC0u || op == 0xC1u);
            t_bool is_cl   = (op == 0xD2u || op == 0xD3u);
            int32 disp = 0; uint32 dlen = 0;
            if (mod != 3u && !jit_rm16_read_disp (paddr, pg1, modrm, &disp, &dlen))
                break;
            uint32 ilen = is_imm ? 1u : 0u;
            if (is_imm && (((paddr + 2u + dlen) >> 12) != pg1))
                break;
            uint32 cnt_imm = is_imm ? (uint32)x86_phys_rd8 (paddr + 2u + dlen) : 1u;
            uint32 sseg = jit_rm16_default_seg (mod, (uint32)rm, seg_ovr);
            uint32 desc = (sseg << 8) | (mod << 4) | (uint32)rm | (is_word ? (1u << 16) : 0u);
            if (mod == 3u) {
                if (is_word) em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (rm));
                else         em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (rm));
            } else {
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                em_mov_imm32 (&em_s, A64_W3, is_word ? 1u : 0u);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_rd_helper);
                em_blr (&em_s, A64_X11);
                em_mov_w (&em_s, A64_W2, A64_W0);
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)sub);
            if (is_cl) em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (REG_CX));
            else       em_mov_imm32 (&em_s, A64_W3, cnt_imm);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_shift16_helper : (void *)jit_shift8_helper));
            em_blr (&em_s, A64_X11);
            if (mod == 3u) {
                if (is_word) em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (rm));
                else         em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (rm));
            } else {
                em_mov_w (&em_s, A64_W3, A64_W0);
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, desc);
                em_mov_imm32 (&em_s, A64_W2, (uint32)disp);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_mem_wr_helper);
                em_blr (&em_s, A64_X11);
                em_smc_check_exit (&em_s, pg1, cur_pgen, (eip + pfx_len + 2u + dlen + ilen) & 0xFFFFu);
            }
            eip = (eip + pfx_len + 2u + dlen + ilen) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }
        /* JMP rel8 (0xEB) / JMP rel16 (0xE9) */
        if ((op == 0xEBu || op == 0xE9u) && seg_ovr < 0) {
            uint32 need = (op == 0xEBu) ? 2u : 3u;
            if (((paddr + need - 1u) >> 12) != pg1) break;
            int32 disp = (op == 0xEBu)
                ? (int32)(int8)x86_phys_rd8 (paddr + 1u)
                : (int32)(int16)((uint16)x86_phys_rd8 (paddr + 1u) | ((uint16)x86_phys_rd8 (paddr + 2u) << 8));
            uint32 next_eip = (eip + need) & 0xFFFFu;
            uint32 target   = (uint32)((int32)next_eip + disp) & 0xFFFFu;
            uint32 tpa      = (cs_base + target) & a20;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            if (target == start_eip && !have_loop) {
                em_subs_w_imm (&em_s, A64_WZR, A64_W20, 4095u);
                int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                eip = target;
                have_loop = TRUE;
                break;
            }
            if ((tpa >> 12) == pg1 && n_insns < JIT_MAX_INSNS && target > eip) {
                eip = target;
                continue;
            }
            if ((tpa >> 12) == pg1) {
                emit_16_chain_exit (&em_s, cs_base, target, flags_key, pg1, cur_pgen,
                                    eip_off, target, chains, &n_chains, exit_patches, &n_exit_patches);
                term_wrote_eip = TRUE;
            }
            eip = target;
            break;
        }
        /* Jcc rel8 (0x70..0x7F) / Jcc rel16 (0x0F 80..8F) */
        if (((op >= 0x70u && op <= 0x7Fu) || op == 0x0Fu) && seg_ovr < 0) {
            uint32 cc = 0;
            int32 disp = 0;
            uint32 need = 2u;
            if (op == 0x0Fu) {
                uint8 op2 = x86_phys_rd8 (paddr + 1u);
                if (op2 < 0x80u || op2 > 0x8Fu) break;
                if (((paddr + 3u) >> 12) != pg1) break;
                cc = op2 & 0xFu;
                disp = (int32)(int16)((uint16)x86_phys_rd8 (paddr + 2u) | ((uint16)x86_phys_rd8 (paddr + 3u) << 8));
                need = 4u;
            } else {
                cc = op & 0xFu;
                disp = (int32)(int8)x86_phys_rd8 (paddr + 1u);
            }
            uint32 next_eip = (eip + need) & 0xFFFFu;
            uint32 target   = (uint32)((int32)next_eip + disp) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, cc);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_cond_eval);
            em_blr (&em_s, A64_X11);
            if (target == start_eip && !have_loop) {
                /* [C12] When taken and 4095-insn budget expires, exit to target (start_eip), not next_eip */
                uint32 b_done = em_cbz_placeholder (&em_s, A64_W0, FALSE);
                em_subs_w_imm (&em_s, A64_WZR, A64_W20, 4095u);
                int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                em_mov_imm32 (&em_s, A64_W9, target);
                em_str_w (&em_s, A64_W9, A64_X19, eip_off);
                exit_patches[n_exit_patches++] = em_b_placeholder (&em_s);
                em_patch_cbz (&em_s, b_done, em_s.n);
                eip = next_eip;
                have_loop = TRUE;
                break;
            }
            uint32 b_not_taken = em_cbz_placeholder (&em_s, A64_W0, FALSE);
            uint32 tpa = (cs_base + target) & a20;
            uint32 fpa = (cs_base + next_eip) & a20;
            if ((tpa >> 12) == pg1) {
                emit_16_chain_exit (&em_s, cs_base, target, flags_key, pg1, cur_pgen,
                                    eip_off, target, chains, &n_chains, exit_patches, &n_exit_patches);
            } else {
                em_movz_w (&em_s, A64_W9, target, 0u);
                em_str_w (&em_s, A64_W9, A64_X19, eip_off);
                exit_patches[n_exit_patches++] = em_b_placeholder (&em_s);
            }
            em_patch_cbz (&em_s, b_not_taken, em_s.n);
            if ((fpa >> 12) == pg1) {
                emit_16_chain_exit (&em_s, cs_base, next_eip, flags_key, pg1, cur_pgen,
                                    eip_off, next_eip, chains, &n_chains, exit_patches, &n_exit_patches);
            } else {
                em_movz_w (&em_s, A64_W9, next_eip, 0u);
                em_str_w (&em_s, A64_W9, A64_X19, eip_off);
            }
            eip = next_eip;
            term_wrote_eip = TRUE;
            break;
        }
        /* CALL rel16 (0xE8) */
        if (op == 0xE8u && seg_ovr < 0) {
            if (((paddr + 2u) >> 12) != pg1) break;
            int32 disp = (int32)(int16)((uint16)x86_phys_rd8 (paddr + 1u) | ((uint16)x86_phys_rd8 (paddr + 2u) << 8));
            uint32 ret_ip = (eip + 3u) & 0xFFFFu;
            uint32 target = (uint32)((int32)ret_ip + disp) & 0xFFFFu;
            uint32 tpa    = (cs_base + target) & a20;
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, ret_ip);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_push16_helper);
            em_blr (&em_s, A64_X11);
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            if ((tpa >> 12) == pg1) {
                emit_16_chain_exit (&em_s, cs_base, target, flags_key, pg1, cur_pgen,
                                    eip_off, target, chains, &n_chains, exit_patches, &n_exit_patches);
                term_wrote_eip = TRUE;
            }
            eip = target;
            break;
        }
        /* RET near (0xC3 / 0xC2 imm16) */
        if ((op == 0xC3u || op == 0xC2u) && seg_ovr < 0) {
            uint32 pop_extra = 0;
            uint32 need = 1u;
            if (op == 0xC2u) {
                if (((paddr + 2u) >> 12) != pg1) break;
                need = 3u;
                pop_extra = (uint32)x86_phys_rd8 (paddr + 1u) | ((uint32)x86_phys_rd8 (paddr + 2u) << 8);
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_rm16_pop16_helper);
            em_blr (&em_s, A64_X11);
            em_str_w (&em_s, A64_W0, A64_X19, eip_off);
            if (pop_extra != 0u) {
                em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
                if (pop_extra < 4096u) {
                    em_add_w_imm (&em_s, A64_W9, A64_W9, pop_extra);
                } else {
                    em_mov_imm32 (&em_s, A64_W10, pop_extra);
                    em_add_w (&em_s, A64_W9, A64_W9, A64_W10);
                }
                em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            }
            eip = (eip + need) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }
        /* LOOP rel8 (0xE2) */
        if (op == 0xE2u && seg_ovr < 0) {
            int8 d = (int8)x86_phys_rd8 (paddr + 1u);
            uint32 next_eip = (eip + 2u) & 0xFFFFu;
            uint32 target   = (uint32)((int32)next_eip + (int32)d) & 0xFFFFu;
            if (target == start_eip && !have_loop) {
                em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
                em_ldrh_w (&em_s, A64_W9, A64_X19, cx_off);
                em_sub_w_imm (&em_s, A64_W9, A64_W9, 1u);
                em_ubfx_w (&em_s, A64_W9, A64_W9, 0u, 16u);
                em_strh_w (&em_s, A64_W9, A64_X19, cx_off);
                uint32 b_done = em_cbz_placeholder (&em_s, A64_W9, FALSE);
                em_subs_w_imm (&em_s, A64_WZR, A64_W20, 4095u);
                int32 rel = (int32)loop_top_idx - (int32)em_s.n;
                em (&em_s, 0x54000000u | (((uint32)rel & 0x7FFFFu) << 5) | A64_LS);
                /* [C12] When CX != 0 and 4095-insn budget expires, exit to loop target */
                em_mov_imm32 (&em_s, A64_W9, target);
                em_str_w (&em_s, A64_W9, A64_X19, eip_off);
                exit_patches[n_exit_patches++] = em_b_placeholder (&em_s);
                em_patch_cbz (&em_s, b_done, em_s.n);
                eip = next_eip;
                n_insns++;
                have_loop = TRUE;
                break;
            }
            break;
        }
        break;
    }

    if (n_insns == 0 || (n_insns < 2u && !have_loop) || em_s.overflow)
        return 0;

    if (!term_wrote_eip) {
        em_mov_imm32 (&em_s, A64_W9, eip);
        em_str_w (&em_s, A64_W9, A64_X19, eip_off);
    }
    uint32 exit_lbl = em_s.n;
    for (uint32 ep = 0; ep < n_exit_patches; ep++)
        em_patch_b (&em_s, exit_patches[ep], exit_lbl);
    em_leave (&em_s);
    if (em_s.overflow)
        return 0;

    size_t byte_len = (size_t)em_s.n * 4u;
    if (jv->arena_used + byte_len + 16u > JIT_ARENA_SIZE)
        jit_flush_vcpu (jv);
    /* [B9/C13] Mark exact decoded byte range (including taken-JMP/CALL terminators) */
    {
        uint32 span = (max_off > start_off) ? (max_off - start_off) : 1u;
        jit_mark_page (ctx, start_pa, span);
        if (pg1 < JIT_BITMAP_PAGES &&
            atomic_load_explicit (&jit_page_gen[pg1], memory_order_acquire) != cur_pgen)
            return 0;
    }
    uint8 *dst = jv->arena + jv->arena_used;
    void *dst_body = (void *)(dst + loop_top_idx * 4u);

    for (uint32 c = 0; c < n_chains; c++) {
        RM16_CHAIN_SITE *cs = &chains[c];
        uint32 set_idx = ((cs->target_pa >> 4) ^ (cs->target_eip * 2654435761u)) & (JIT_CACHE_SETS - 1u);
        void *tbody = jit_slot_lookup_body (jv, set_idx, cs->target_pa, cs->target_eip, cs->target_flags, cs->target_pgen);
        if (tbody != NULL) {
            ptrdiff_t rel = ((const uint8 *)tbody - (dst + cs->code_idx * 4u)) >> 2;
            if (rel >= -0x02000000 && rel <= 0x01FFFFFF)
                code_buf[cs->code_idx] = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
        } else if (jv->chain_count < JIT_MAX_CHAIN_LINKS) {
            JIT_CHAIN_LINK *lk = &jv->chain_links[jv->chain_count++];
            lk->insn_ptr  = (uint32 *)(void *)(dst + cs->code_idx * 4u);
            lk->start_pa  = cs->target_pa;
            lk->start_eip = cs->target_eip;
            lk->flags_key = cs->target_flags;
            lk->gen       = jv->gen;
            lk->page_idx  = cs->target_pg;
            lk->page_gen  = cs->target_pgen;
        }
    }

    jit_write_begin (dst, byte_len);
    memcpy (dst, code_buf, byte_len);
    jit_write_end (dst, byte_len);
    jv->arena_used += (uint32)((byte_len + 15u) & ~15u);

    slot->start_pa  = cs_base;
    slot->start_eip = start_eip;
    slot->flags_key = flags_key;
    slot->gen       = jv->gen;
    slot->page_idx  = pg1;
    slot->page_gen  = cur_pgen;
    slot->hits      = 0;
    slot->fn        = (x86_jit_fn)(void *)dst;
    slot->body      = dst_body;
    jv->stat_compiled_16++;
    jit_apply_chain_links (jv, dst, dst_body, cs_base, start_eip, flags_key, pg1, cur_pgen);
    return slot->fn (ctx);
}

/* =========================================================================
 * 16-Bit Protected-Mode Block Compiler (D=0, paged via Software TLB)
 * ========================================================================= */
static t_bool decode_modrm16 (const uint8 *page_ptr, uint32 *off, MODRM16 *m)
{
    if (*off >= 0x1000u)
        return FALSE;
    uint8 b = page_ptr[(*off)++];
    m->mod = (b >> 6) & 3u;
    m->reg = (b >> 3) & 7u;
    m->rm  = b & 7u;
    m->disp = 0;
    m->default_seg = SEG_DS;
    if (m->mod == 3u) {
        m->is_mem = FALSE;
        return TRUE;
    }
    m->is_mem = TRUE;
    int disp_bytes = 0;
    if (m->mod == 0u && m->rm == 6u) {
        disp_bytes = 2;
        m->default_seg = SEG_DS;
    } else if (m->mod == 0u) {
        m->default_seg = (m->rm == 2u || m->rm == 3u) ? SEG_SS : SEG_DS;
    } else if (m->mod == 1u) {
        disp_bytes = 1;
        m->default_seg = (m->rm == 2u || m->rm == 3u || m->rm == 6u) ? SEG_SS : SEG_DS;
    } else {
        disp_bytes = 2;
        m->default_seg = (m->rm == 2u || m->rm == 3u || m->rm == 6u) ? SEG_SS : SEG_DS;
    }
    if (*off + (uint32)disp_bytes > 0x1000u)
        return FALSE;
    if (disp_bytes == 1) {
        m->disp = (uint16)(int16)(int8)page_ptr[(*off)++];
    } else if (disp_bytes == 2) {
        m->disp = (uint16)page_ptr[*off] | ((uint16)page_ptr[*off + 1u] << 8);
        *off += 2u;
    }
    return TRUE;
}

static void emit_ea16 (EMIT *e, const MODRM16 *m)
{
    if (m->mod == 0u && m->rm == 6u) {
        em_movz_w (e, A64_W9, m->disp, 0u);
        return;
    }
    switch (m->rm) {
    case 0: /* BX + SI */
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_BX));
        em_ldrh_w (e, A64_W14, A64_X19, reg_off16 (REG_SI));
        em_add_w (e, A64_W9, A64_W9, A64_W14);
        break;
    case 1: /* BX + DI */
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_BX));
        em_ldrh_w (e, A64_W14, A64_X19, reg_off16 (REG_DI));
        em_add_w (e, A64_W9, A64_W9, A64_W14);
        break;
    case 2: /* BP + SI */
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_BP));
        em_ldrh_w (e, A64_W14, A64_X19, reg_off16 (REG_SI));
        em_add_w (e, A64_W9, A64_W9, A64_W14);
        break;
    case 3: /* BP + DI */
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_BP));
        em_ldrh_w (e, A64_W14, A64_X19, reg_off16 (REG_DI));
        em_add_w (e, A64_W9, A64_W9, A64_W14);
        break;
    case 4:
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_SI));
        break;
    case 5:
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_DI));
        break;
    case 6:
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_BP));
        break;
    default:
        em_ldrh_w (e, A64_W9, A64_X19, reg_off16 (REG_BX));
        break;
    }
    if (m->disp != 0) {
        if (m->disp < 4096u) {
            em_add_w_imm (e, A64_W9, A64_W9, m->disp);
        } else {
            em_movz_w (e, A64_W14, m->disp, 0u);
            em_add_w (e, A64_W9, A64_W9, A64_W14);
        }
    }
    em_ubfx_w (e, A64_W9, A64_W9, 0u, 16u);
}

static void emit_ea16_seg (EMIT *e, const MODRM16 *m, int seg_ovr)
{
    emit_ea16 (e, m);
    emit_seg_add (e, (seg_ovr != -1) ? seg_ovr : m->default_seg);
}

static uint32 jit_compile_pm16 (X86_CPU_CTX *ctx, X86_JIT_SLOT *slot,
                                uint32 start_pa, uint32 lin_pc, uint32 flags_key)
{
    X86_JIT_VCPU *jv = &jit_vcpu[ctx->apic_id];
    if (jit_ensure_arena (jv) != SCPE_OK)
        return 0;
    if (jv->arena_used + (JIT_MAX_EMIT * 4u) > JIT_ARENA_SIZE)
        jit_flush_vcpu (jv);

    uint32 code_buf[JIT_MAX_EMIT];
    uint32 pa_page = start_pa & 0xFFFFF000u;
    uint32 pg = pa_page >> 12;
    const uint8 *page_ptr = x86_sys.mem + pa_page;
    uint32 start_off = lin_pc & 0xFFFu;
    uint32 off = start_off;
    uint32 ip16 = ctx->eip & 0xFFFFu;
    uint32 n_insns = 0;
    uint32 eflags_off = (uint32)offsetof (X86_CPU_CTX, eflags);
    uint32 eip_off = (uint32)offsetof (X86_CPU_CTX, eip);
    uint32 uflag_valid = ((flags_key & 4u) ? 2u : 0u) | 1u;
    uint32 seg_ok = (flags_key >> 8) & 0x3Fu;
    uint32 cs_base = lin_pc - (ctx->eip & 0xFFFFu);
    /* [B9] Arm code bitmap + initial line BEFORE snapshotting gen & decoding */
    jit_mark_page (ctx, start_pa, 1u);
    uint32 cur_pgen = (pg < JIT_BITMAP_PAGES) ? atomic_load_explicit (&jit_page_gen[pg], memory_order_acquire) : 0u;
    t_bool term_wrote_eip = FALSE;
    RM16_CHAIN_SITE chains[4];
    uint32 n_chains = 0;
    uint32 exit_patches[64];
    uint32 n_exit_patches = 0;

    EMIT em_s = { code_buf, 0, JIT_MAX_EMIT, FALSE, (flags_key & 0x20u) != 0u,
                  pg, cur_pgen, 0xFFFFFFFFu, 0u, exit_patches, &n_exit_patches, 64u };

    em_enter (&em_s, uflag_valid);
    uint32 loop_top_idx = em_s.n;

    while (n_insns < JIT_MAX_INSNS && em_s.n < (JIT_MAX_EMIT - 160u) && off < 0x1000u) {
        uint32 insn_ip = ip16;
        int seg_ovr = -1;
        uint32 op_off = off;
        while (op_off < 0x1000u) {
            uint8 pb = page_ptr[op_off];
            if (pb == 0x26u)      { seg_ovr = SEG_ES; op_off++; }
            else if (pb == 0x2Eu) { seg_ovr = SEG_CS; op_off++; }
            else if (pb == 0x36u) { seg_ovr = SEG_SS; op_off++; }
            else if (pb == 0x3Eu) { seg_ovr = SEG_DS; op_off++; }
            else if (pb == 0x64u) { seg_ovr = SEG_FS; op_off++; }
            else if (pb == 0x65u) { seg_ovr = SEG_GS; op_off++; }
            else break;
        }
        if (op_off >= 0x1000u) break;
        uint8 op = page_ptr[op_off];
        uint32 pfx_len = op_off - off;

        /* NOP */
        if (op == 0x90u && seg_ovr == -1) {
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* CLC/STC/CLD/STD (0xF8/0xF9/0xFC/0xFD) */
        if ((op == 0xF8u || op == 0xF9u || op == 0xFCu || op == 0xFDu) && seg_ovr == -1) {
            uint32 bit = (op == 0xF8u || op == 0xF9u) ? FL_CF : FL_DF;
            em_ldr_w (&em_s, A64_W9, A64_X19, eflags_off);
            em_mov_imm32 (&em_s, A64_W10, bit);
            if (op == 0xF8u || op == 0xFCu)
                em_bic_w (&em_s, A64_W9, A64_W9, A64_W10);
            else
                em_orr_w (&em_s, A64_W9, A64_W9, A64_W10);
            em_str_w (&em_s, A64_W9, A64_X19, eflags_off);
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r8, imm8 (0xB0..0xB7) */
        if (op >= 0xB0u && op <= 0xB7u && seg_ovr == -1) {
            if (op_off + 2u > 0x1000u) break;
            em_movz_w (&em_s, A64_W9, page_ptr[op_off + 1u], 0u);
            em_strb_w (&em_s, A64_W9, A64_X19, reg_off8 (op & 7));
            off = op_off + 2u;
            ip16 = (ip16 + 2u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r16, imm16 (0xB8..0xBF) */
        if (op >= 0xB8u && op <= 0xBFu && seg_ovr == -1) {
            if (op_off + 3u > 0x1000u) break;
            uint16 imm = (uint16)page_ptr[op_off + 1u] | ((uint16)page_ptr[op_off + 2u] << 8);
            em_movz_w (&em_s, A64_W9, imm, 0u);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (op & 7));
            off = op_off + 3u;
            ip16 = (ip16 + 3u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* INC / DEC r16 (0x40..0x4F) */
        if (op >= 0x40u && op <= 0x4Fu && seg_ovr == -1) {
            int r = op & 7;
            int aop = (op < 0x48u) ? 8 : 9;
            emit_call_alu16 (&em_s, aop, 0u, 1u, r, r);
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* PUSH r16 (0x50..0x57) */
        if (op >= 0x50u && op <= 0x57u && seg_ovr == -1) {
            if (!(seg_ok & (1u << SEG_SS))) break;
            int r = op & 7;
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_sub_w_imm (&em_s, A64_W9, A64_W9, 2u);
            em_ubfx_w (&em_s, A64_W9, A64_W9, 0u, 16u);
            emit_seg_add (&em_s, SEG_SS);
            em_ldrh_w (&em_s, A64_W10, A64_X19, reg_off16 (r));
            em_tlb_store (&em_s, A64_W10, 2u, insn_ip);
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_sub_w_imm (&em_s, A64_W9, A64_W9, 2u);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* POP r16 (0x58..0x5F) */
        if (op >= 0x58u && op <= 0x5Fu && seg_ovr == -1) {
            if (!(seg_ok & (1u << SEG_SS))) break;
            int r = op & 7;
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            emit_seg_add (&em_s, SEG_SS);
            em_tlb_load (&em_s, A64_W10, 2u, insn_ip);
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_add_w_imm (&em_s, A64_W9, A64_W9, 2u);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_strh_w (&em_s, A64_W10, A64_X19, reg_off16 (r));
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* PUSH ES/CS/SS/DS (0x06/0x0E/0x16/0x1E) */
        if ((op == 0x06u || op == 0x0Eu || op == 0x16u || op == 0x1Eu) && seg_ovr == -1) {
            if (!(seg_ok & (1u << SEG_SS))) break;
            uint32 seg_i = (op >> 3) & 3u;
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_sub_w_imm (&em_s, A64_W9, A64_W9, 2u);
            em_ubfx_w (&em_s, A64_W9, A64_W9, 0u, 16u);
            emit_seg_add (&em_s, SEG_SS);
            em_ldrh_w (&em_s, A64_W10, A64_X19, (uint32)offsetof (X86_CPU_CTX, seg[seg_i]));
            em_tlb_store (&em_s, A64_W10, 2u, insn_ip);
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_sub_w_imm (&em_s, A64_W9, A64_W9, 2u);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* XCHG AX, r16 (0x91..0x97) */
        if (op >= 0x91u && op <= 0x97u && seg_ovr == -1) {
            int r = op & 7;
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_AX));
            em_ldrh_w (&em_s, A64_W10, A64_X19, reg_off16 (r));
            em_strh_w (&em_s, A64_W10, A64_X19, reg_off16 (REG_AX));
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (r));
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* CBW (0x98) */
        if (op == 0x98u && seg_ovr == -1) {
            em_ldrb_w (&em_s, A64_W9, A64_X19, reg_off8 (0));
            em (&em_s, 0x13001D29u); /* sxtb w9, w9 */
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_AX));
            off = op_off + 1u;
            ip16 = (ip16 + 1u) & 0xFFFFu;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r/m8 <-> r8 (0x88 / 0x8A) */
        if (op == 0x88u || op == 0x8Au) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            if (op == 0x88u) {
                em_ldrb_w (&em_s, A64_W10, A64_X19, reg_off8 (m.reg));
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_store (&em_s, A64_W10, 1u, insn_ip);
                } else {
                    em_strb_w (&em_s, A64_W10, A64_X19, reg_off8 (m.rm));
                }
            } else {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W10, 1u, insn_ip);
                } else {
                    em_ldrb_w (&em_s, A64_W10, A64_X19, reg_off8 (m.rm));
                }
                em_strb_w (&em_s, A64_W10, A64_X19, reg_off8 (m.reg));
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r/m16 <-> r16 (0x89 / 0x8B) */
        if (op == 0x89u || op == 0x8Bu) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            if (op == 0x89u) {
                em_ldrh_w (&em_s, A64_W10, A64_X19, reg_off16 (m.reg));
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_store (&em_s, A64_W10, 2u, insn_ip);
                } else {
                    em_strh_w (&em_s, A64_W10, A64_X19, reg_off16 (m.rm));
                }
            } else {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W10, 2u, insn_ip);
                } else {
                    em_ldrh_w (&em_s, A64_W10, A64_X19, reg_off16 (m.rm));
                }
                em_strh_w (&em_s, A64_W10, A64_X19, reg_off16 (m.reg));
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* LEA r16, m (0x8D) */
        if (op == 0x8Du) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m) || !m.is_mem) break;
            emit_ea16 (&em_s, &m);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (m.reg));
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* MOV r/m8, imm8 (0xC6 /0) / MOV r/m16, imm16 (0xC7 /0) */
        if (op == 0xC6u || op == 0xC7u) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m) || m.reg != 0) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            uint32 sz = (op == 0xC6u) ? 1u : 2u;
            if (noff + sz > 0x1000u) break;
            uint32 imm = (sz == 1u)
                ? (uint32)page_ptr[noff]
                : ((uint32)page_ptr[noff] | ((uint32)page_ptr[noff + 1u] << 8));
            noff += sz;
            em_movz_w (&em_s, A64_W10, imm, 0u);
            if (m.is_mem) {
                emit_ea16_seg (&em_s, &m, seg_ovr);
                em_tlb_store (&em_s, A64_W10, sz, insn_ip);
            } else if (sz == 1u) {
                em_strb_w (&em_s, A64_W10, A64_X19, reg_off8 (m.rm));
            } else {
                em_strh_w (&em_s, A64_W10, A64_X19, reg_off16 (m.rm));
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* ALU r/m8 <-> r8 (0x00,0x02, ..., 0x38,0x3A) */
        if ((op & 0xC0u) == 0 && ((op & 7u) == 0u || (op & 7u) == 2u)) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            int aop = (op >> 3) & 7;
            t_bool dst_is_rm = ((op & 7u) == 0u);
            if (dst_is_rm) {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W2, 1u, insn_ip);
                } else {
                    em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (m.rm));
                }
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
                em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (m.reg));
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
                em_blr (&em_s, A64_X11);
                if (aop != 7) {
                    if (m.is_mem) {
                        em_mov_w (&em_s, A64_W10, A64_W0);
                        emit_ea16_seg (&em_s, &m, seg_ovr);
                        em_tlb_store (&em_s, A64_W10, 1u, insn_ip);
                    } else {
                        em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (m.rm));
                    }
                }
            } else {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W3, 1u, insn_ip);
                } else {
                    em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (m.rm));
                }
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
                em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (m.reg));
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
                em_blr (&em_s, A64_X11);
                if (aop != 7)
                    em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (m.reg));
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* ALU AL, imm8 / ALU AX, imm16 */
        if ((op & 0xC0u) == 0 && ((op & 7u) == 4u || (op & 7u) == 5u) && seg_ovr == -1) {
            int aop = (op >> 3) & 7;
            if ((op & 7u) == 4u) {
                if (op_off + 2u > 0x1000u) break;
                emit_call_alu8 (&em_s, aop, 0u, page_ptr[op_off + 1u], 0, 0);
                off = op_off + 2u;
                ip16 = (ip16 + 2u) & 0xFFFFu;
            } else {
                if (op_off + 3u > 0x1000u) break;
                uint16 imm = (uint16)page_ptr[op_off + 1u] | ((uint16)page_ptr[op_off + 2u] << 8);
                emit_call_alu16 (&em_s, aop, 0u, imm, REG_AX, REG_AX);
                off = op_off + 3u;
                ip16 = (ip16 + 3u) & 0xFFFFu;
            }
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Group 1: r/m8, imm8 (0x80/0x82) */
        if (op == 0x80u || op == 0x82u) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            if (noff + 1u > 0x1000u) break;
            uint8 imm = page_ptr[noff++];
            if (m.is_mem) {
                emit_ea16_seg (&em_s, &m, seg_ovr);
                em_tlb_load (&em_s, A64_W2, 1u, insn_ip);
            } else {
                em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (m.rm));
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)m.reg);
            em_movz_w (&em_s, A64_W3, imm, 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_helper);
            em_blr (&em_s, A64_X11);
            if (m.reg != 7) {
                if (m.is_mem) {
                    em_mov_w (&em_s, A64_W10, A64_W0);
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_store (&em_s, A64_W10, 1u, insn_ip);
                } else {
                    em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (m.rm));
                }
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* ALU r/m16 <-> r16 (0x01,0x03, ..., 0x39,0x3B) */
        if ((op & 0xC0u) == 0 && ((op & 7u) == 1u || (op & 7u) == 3u)) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            int aop = (op >> 3) & 7;
            t_bool dst_is_rm = ((op & 7u) == 1u);
            if (dst_is_rm) {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W2, 2u, insn_ip);
                } else {
                    em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (m.rm));
                }
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
                em_ldrh_w (&em_s, A64_W3, A64_X19, reg_off16 (m.reg));
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu16_helper);
                em_blr (&em_s, A64_X11);
                if (aop != 7) {
                    if (m.is_mem) {
                        em_mov_w (&em_s, A64_W10, A64_W0);
                        emit_ea16_seg (&em_s, &m, seg_ovr);
                        em_tlb_store (&em_s, A64_W10, 2u, insn_ip);
                    } else {
                        em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (m.rm));
                    }
                }
            } else {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W3, 2u, insn_ip);
                } else {
                    em_ldrh_w (&em_s, A64_W3, A64_X19, reg_off16 (m.rm));
                }
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)aop);
                em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (m.reg));
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu16_helper);
                em_blr (&em_s, A64_X11);
                if (aop != 7)
                    em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (m.reg));
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Group 1: r/m16, imm16 (0x81) or sign-ext imm8 (0x83) */
        if (op == 0x81u || op == 0x83u) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            uint32 isz = (op == 0x81u) ? 2u : 1u;
            if (noff + isz > 0x1000u) break;
            uint16 imm = (isz == 1u)
                ? (uint16)(int16)(int8)page_ptr[noff]
                : (uint16)((uint16)page_ptr[noff] | ((uint16)page_ptr[noff + 1u] << 8));
            noff += isz;
            if (m.is_mem) {
                emit_ea16_seg (&em_s, &m, seg_ovr);
                em_tlb_load (&em_s, A64_W2, 2u, insn_ip);
            } else {
                em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (m.rm));
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)m.reg);
            em_movz_w (&em_s, A64_W3, imm, 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu16_helper);
            em_blr (&em_s, A64_X11);
            if (m.reg != 7) {
                if (m.is_mem) {
                    em_mov_w (&em_s, A64_W10, A64_W0);
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_store (&em_s, A64_W10, 2u, insn_ip);
                } else {
                    em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (m.rm));
                }
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* TEST r/m8, r8 (0x84) / TEST r/m16, r16 (0x85) */
        if (op == 0x84u || op == 0x85u) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            t_bool is_word = (op == 0x85u);
            if (m.is_mem) {
                emit_ea16_seg (&em_s, &m, seg_ovr);
                em_tlb_load (&em_s, A64_W2, is_word ? 2u : 1u, insn_ip);
            } else {
                if (is_word) em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (m.rm));
                else         em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (m.rm));
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, 4u); /* AND flags */
            if (is_word) em_ldrh_w (&em_s, A64_W3, A64_X19, reg_off16 (m.reg));
            else         em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (m.reg));
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_alu16_helper : (void *)jit_alu8_helper));
            em_blr (&em_s, A64_X11);
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* TEST AL, imm8 (0xA8) / TEST AX, imm16 (0xA9) */
        if ((op == 0xA8u || op == 0xA9u) && seg_ovr == -1) {
            if (op == 0xA8u) {
                if (op_off + 2u > 0x1000u) break;
                emit_call_alu8 (&em_s, 0x14, 0u, page_ptr[op_off + 1u], 0, 0);
                off = op_off + 2u;
                ip16 = (ip16 + 2u) & 0xFFFFu;
            } else {
                if (op_off + 3u > 0x1000u) break;
                uint16 imm = (uint16)page_ptr[op_off + 1u] | ((uint16)page_ptr[op_off + 2u] << 8);
                emit_call_alu16 (&em_s, 0x14, 0u, imm, REG_AX, REG_AX);
                off = op_off + 3u;
                ip16 = (ip16 + 3u) & 0xFFFFu;
            }
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* TEST r/m8, imm8 (0xF6 /0) / TEST r/m16, imm16 (0xF7 /0) */
        if (op == 0xF6u || op == 0xF7u) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m) || (m.reg != 0 && m.reg != 1)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            t_bool is_word = (op == 0xF7u);
            uint32 isz = is_word ? 2u : 1u;
            if (noff + isz > 0x1000u) break;
            uint32 imm = is_word
                ? ((uint32)page_ptr[noff] | ((uint32)page_ptr[noff + 1u] << 8))
                : (uint32)page_ptr[noff];
            noff += isz;
            if (m.is_mem) {
                emit_ea16_seg (&em_s, &m, seg_ovr);
                em_tlb_load (&em_s, A64_W2, isz, insn_ip);
            } else {
                if (is_word) em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (m.rm));
                else         em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (m.rm));
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, 4u);
            em_movz_w (&em_s, A64_W3, imm, 0u);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_alu16_helper : (void *)jit_alu8_helper));
            em_blr (&em_s, A64_X11);
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Shifts/rotates: 0xC0/0xC1 (imm8), 0xD0/0xD1 (1), 0xD2/0xD3 (CL) */
        if (op == 0xC0u || op == 0xC1u || op == 0xD0u || op == 0xD1u || op == 0xD2u || op == 0xD3u) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            t_bool is_word = ((op & 1u) != 0u);
            t_bool is_imm  = (op == 0xC0u || op == 0xC1u);
            t_bool is_cl   = (op == 0xD2u || op == 0xD3u);
            uint32 cnt_imm = 1u;
            if (is_imm) {
                if (noff + 1u > 0x1000u) break;
                cnt_imm = (uint32)page_ptr[noff++];
            }
            if (m.is_mem) {
                emit_ea16_seg (&em_s, &m, seg_ovr);
                em_tlb_load (&em_s, A64_W2, is_word ? 2u : 1u, insn_ip);
            } else {
                if (is_word) em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (m.rm));
                else         em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (m.rm));
            }
            em_mov_x (&em_s, A64_X0, A64_X19);
            em_mov_imm32 (&em_s, A64_W1, (uint32)m.reg);
            if (is_cl) em_ldrb_w (&em_s, A64_W3, A64_X19, reg_off8 (REG_CX));
            else       em_mov_imm32 (&em_s, A64_W3, cnt_imm);
            em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)(is_word ? (void *)jit_shift16_helper : (void *)jit_shift8_helper));
            em_blr (&em_s, A64_X11);
            if (m.is_mem) {
                em_mov_w (&em_s, A64_W10, A64_W0);
                emit_ea16_seg (&em_s, &m, seg_ovr);
                em_tlb_store (&em_s, A64_W10, is_word ? 2u : 1u, insn_ip);
            } else {
                if (is_word) em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (m.rm));
                else         em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (m.rm));
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* INC/DEC r/m8 (0xFE /0,/1) and INC/DEC r/m16 (0xFF /0,/1) */
        if (op == 0xFEu || op == 0xFFu) {
            uint32 noff = op_off + 1u;
            MODRM16 m;
            if (!decode_modrm16 (page_ptr, &noff, &m) || (m.reg != 0 && m.reg != 1)) break;
            if (m.is_mem) {
                int s = (seg_ovr != -1) ? seg_ovr : m.default_seg;
                if (!(seg_ok & (1u << s))) break;
            }
            t_bool is_word = (op == 0xFFu);
            if (is_word) {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W2, 2u, insn_ip);
                } else {
                    em_ldrh_w (&em_s, A64_W2, A64_X19, reg_off16 (m.rm));
                }
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (m.reg == 0) ? 8u : 9u);
                em_mov_imm32 (&em_s, A64_W3, 1u);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu16_helper);
                em_blr (&em_s, A64_X11);
                if (m.is_mem) {
                    em_mov_w (&em_s, A64_W10, A64_W0);
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_store (&em_s, A64_W10, 2u, insn_ip);
                } else {
                    em_strh_w (&em_s, A64_W0, A64_X19, reg_off16 (m.rm));
                }
            } else {
                if (m.is_mem) {
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_load (&em_s, A64_W2, 1u, insn_ip);
                } else {
                    em_ldrb_w (&em_s, A64_W2, A64_X19, reg_off8 (m.rm));
                }
                em_mov_x (&em_s, A64_X0, A64_X19);
                em_mov_imm32 (&em_s, A64_W1, (uint32)m.reg);
                em_mov_x_imm64 (&em_s, A64_X11, (t_uint64)(uintptr_t)jit_alu8_incdec_helper);
                em_blr (&em_s, A64_X11);
                if (m.is_mem) {
                    em_mov_w (&em_s, A64_W10, A64_W0);
                    emit_ea16_seg (&em_s, &m, seg_ovr);
                    em_tlb_store (&em_s, A64_W10, 1u, insn_ip);
                } else {
                    em_strb_w (&em_s, A64_W0, A64_X19, reg_off8 (m.rm));
                }
            }
            ip16 = (ip16 + pfx_len + (noff - op_off)) & 0xFFFFu;
            off = noff;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            continue;
        }

        /* Jcc rel8 (0x70..0x7F) / Jcc rel16 (0x0F 80..8F) */
        if (((op >= 0x70u && op <= 0x7Fu) || op == 0x0Fu) && seg_ovr == -1) {
            uint32 cc = 0;
            int32 disp = 0;
            uint32 need = 2u;
            if (op == 0x0Fu) {
                if (op_off + 4u > 0x1000u) break;
                uint8 op2 = page_ptr[op_off + 1u];
                if (op2 < 0x80u || op2 > 0x8Fu) break;
                cc = op2 & 0xFu;
                disp = (int32)(int16)((uint16)page_ptr[op_off + 2u] | ((uint16)page_ptr[op_off + 3u] << 8));
                need = 4u;
            } else {
                if (op_off + 2u > 0x1000u) break;
                cc = op & 0xFu;
                disp = (int32)(int8)page_ptr[op_off + 1u];
            }
            uint32 fall = (insn_ip + need) & 0xFFFFu;
            uint32 targ = (uint32)((int32)fall + disp) & 0xFFFFu;
            uint32 t_lin = cs_base + targ;
            uint32 f_lin = cs_base + fall;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            emit_eval_jcc (&em_s, (int)cc);
            uint32 b_not_taken = em_cbz_placeholder (&em_s, A64_W9, FALSE);
            if ((t_lin & 0xFFFFF000u) == (lin_pc & 0xFFFFF000u) && pg < JIT_BITMAP_PAGES) {
                uint32 t_pa = pa_page | (t_lin & 0xFFFu);
                uint32 t_flags = (flags_key & 0xFFFFu) | (targ << 16);
                emit_16_chain_exit (&em_s, t_pa, t_lin, t_flags, pg, cur_pgen,
                                    eip_off, targ, chains, &n_chains, exit_patches, &n_exit_patches);
            } else {
                em_movz_w (&em_s, A64_W10, targ, 0u);
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
                exit_patches[n_exit_patches++] = em_b_placeholder (&em_s);
            }
            em_patch_cbz (&em_s, b_not_taken, em_s.n);
            if ((f_lin & 0xFFFFF000u) == (lin_pc & 0xFFFFF000u) && pg < JIT_BITMAP_PAGES) {
                uint32 f_pa = pa_page | (f_lin & 0xFFFu);
                uint32 f_flags = (flags_key & 0xFFFFu) | (fall << 16);
                emit_16_chain_exit (&em_s, f_pa, f_lin, f_flags, pg, cur_pgen,
                                    eip_off, fall, chains, &n_chains, exit_patches, &n_exit_patches);
            } else {
                em_movz_w (&em_s, A64_W10, fall, 0u);
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
            }
            off = op_off + need;
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        /* JMP rel8 (0xEB) / JMP rel16 (0xE9) */
        if ((op == 0xEBu || op == 0xE9u) && seg_ovr == -1) {
            uint32 need = (op == 0xEBu) ? 2u : 3u;
            if (op_off + need > 0x1000u) break;
            int32 disp = (op == 0xEBu)
                ? (int32)(int8)page_ptr[op_off + 1u]
                : (int32)(int16)((uint16)page_ptr[op_off + 1u] | ((uint16)page_ptr[op_off + 2u] << 8));
            uint32 targ = (uint32)((int32)((insn_ip + need) & 0xFFFFu) + disp) & 0xFFFFu;
            uint32 t_lin = cs_base + targ;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            if ((t_lin & 0xFFFFF000u) == (lin_pc & 0xFFFFF000u) && pg < JIT_BITMAP_PAGES) {
                uint32 t_pa = pa_page | (t_lin & 0xFFFu);
                uint32 t_flags = (flags_key & 0xFFFFu) | (targ << 16);
                emit_16_chain_exit (&em_s, t_pa, t_lin, t_flags, pg, cur_pgen,
                                    eip_off, targ, chains, &n_chains, exit_patches, &n_exit_patches);
            } else {
                em_movz_w (&em_s, A64_W10, targ, 0u);
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
            }
            off = op_off + need;
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        /* CALL rel16 (0xE8) */
        if (op == 0xE8u && seg_ovr == -1) {
            if (!(seg_ok & (1u << SEG_SS))) break;
            if (op_off + 3u > 0x1000u) break;
            int32 disp = (int32)(int16)((uint16)page_ptr[op_off + 1u] | ((uint16)page_ptr[op_off + 2u] << 8));
            uint32 ret_ip = (insn_ip + 3u) & 0xFFFFu;
            uint32 targ = (uint32)((int32)ret_ip + disp) & 0xFFFFu;
            uint32 t_lin = cs_base + targ;
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_sub_w_imm (&em_s, A64_W9, A64_W9, 2u);
            em_ubfx_w (&em_s, A64_W9, A64_W9, 0u, 16u);
            emit_seg_add (&em_s, SEG_SS);
            em_movz_w (&em_s, A64_W10, ret_ip, 0u);
            em_tlb_store (&em_s, A64_W10, 2u, insn_ip);
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_sub_w_imm (&em_s, A64_W9, A64_W9, 2u);
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            if ((t_lin & 0xFFFFF000u) == (lin_pc & 0xFFFFF000u) && pg < JIT_BITMAP_PAGES) {
                uint32 t_pa = pa_page | (t_lin & 0xFFFu);
                uint32 t_flags = (flags_key & 0xFFFFu) | (targ << 16);
                emit_16_chain_exit (&em_s, t_pa, t_lin, t_flags, pg, cur_pgen,
                                    eip_off, targ, chains, &n_chains, exit_patches, &n_exit_patches);
            } else {
                em_movz_w (&em_s, A64_W10, targ, 0u);
                em_str_w (&em_s, A64_W10, A64_X19, eip_off);
            }
            off = op_off + 3u;
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        /* RET near (0xC3 / 0xC2 imm16) */
        if ((op == 0xC3u || op == 0xC2u) && seg_ovr == -1) {
            if (!(seg_ok & (1u << SEG_SS))) break;
            uint32 pop_extra = 0;
            uint32 need = 1u;
            if (op == 0xC2u) {
                need = 3u;
                if (op_off + 3u > 0x1000u) break;
                pop_extra = (uint32)page_ptr[op_off + 1u] | ((uint32)page_ptr[op_off + 2u] << 8);
            }
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            emit_seg_add (&em_s, SEG_SS);
            em_tlb_load (&em_s, A64_W10, 2u, insn_ip);
            em_ldrh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            if (2u + pop_extra < 4096u) {
                em_add_w_imm (&em_s, A64_W9, A64_W9, 2u + pop_extra);
            } else {
                em_mov_imm32 (&em_s, A64_W11, 2u + pop_extra);
                em_add_w (&em_s, A64_W9, A64_W9, A64_W11);
            }
            em_strh_w (&em_s, A64_W9, A64_X19, reg_off16 (REG_SP));
            em_str_w (&em_s, A64_W10, A64_X19, eip_off);
            off = op_off + need;
            em_add_w_imm (&em_s, A64_W20, A64_W20, 1u);
            n_insns++;
            term_wrote_eip = TRUE;
            break;
        }

        break;
    }

    if (n_insns == 0 || em_s.overflow)
        return 0;

    if (!term_wrote_eip) {
        em_movz_w (&em_s, A64_W9, ip16, 0u);
        em_str_w (&em_s, A64_W9, A64_X19, eip_off);
    }
    uint32 exit_lbl = em_s.n;
    for (uint32 ep = 0; ep < n_exit_patches; ep++)
        em_patch_b (&em_s, exit_patches[ep], exit_lbl);
    em_leave (&em_s);
    if (em_s.overflow)
        return 0;

    size_t byte_len = (size_t)em_s.n * 4u;
    if (jv->arena_used + byte_len + 16u > JIT_ARENA_SIZE)
        jit_flush_vcpu (jv);
    jit_mark_page (ctx, start_pa, (off > start_off) ? (off - start_off) : 1u);
    if (pg < JIT_BITMAP_PAGES &&
        atomic_load_explicit (&jit_page_gen[pg], memory_order_acquire) != cur_pgen)
        return 0;
    uint8 *dst = jv->arena + jv->arena_used;
    void *dst_body = (void *)(dst + loop_top_idx * 4u);

    for (uint32 c = 0; c < n_chains; c++) {
        RM16_CHAIN_SITE *cs = &chains[c];
        uint32 t_ip16 = cs->target_flags >> 16;
        uint32 set_idx = ((cs->target_pa >> 2) ^ (cs->target_eip * 2654435761u) ^ (t_ip16 << 3)) & (JIT_CACHE_SETS - 1u);
        void *tbody = jit_slot_lookup_body (jv, set_idx, cs->target_pa, cs->target_eip, cs->target_flags, cs->target_pgen);
        if (tbody != NULL) {
            ptrdiff_t rel = ((const uint8 *)tbody - (dst + cs->code_idx * 4u)) >> 2;
            if (rel >= -0x02000000 && rel <= 0x01FFFFFF)
                code_buf[cs->code_idx] = 0x14000000u | ((uint32)rel & 0x03FFFFFFu);
        } else if (jv->chain_count < JIT_MAX_CHAIN_LINKS) {
            JIT_CHAIN_LINK *lk = &jv->chain_links[jv->chain_count++];
            lk->insn_ptr  = (uint32 *)(void *)(dst + cs->code_idx * 4u);
            lk->start_pa  = cs->target_pa;
            lk->start_eip = cs->target_eip;
            lk->flags_key = cs->target_flags;
            lk->gen       = jv->gen;
            lk->page_idx  = cs->target_pg;
            lk->page_gen  = cs->target_pgen;
        }
    }

    jit_write_begin (dst, byte_len);
    memcpy (dst, code_buf, byte_len);
    jit_write_end (dst, byte_len);
    jv->arena_used += (uint32)((byte_len + 15u) & ~15u);

    slot->start_pa  = start_pa;
    slot->start_eip = lin_pc;
    slot->flags_key = flags_key;
    slot->gen       = jv->gen;
    slot->page_idx  = pg;
    slot->page_gen  = cur_pgen;
    slot->hits      = 0;
    slot->fn        = (x86_jit_fn)(void *)dst;
    slot->body      = dst_body;
    jv->stat_compiled_pm16++;
    jit_apply_chain_links (jv, dst, dst_body, start_pa, lin_pc, flags_key, pg, cur_pgen);
    return slot->fn (ctx);
}

/* 2-way set-associative probe to eliminate direct-mapped hash thrashing */
static inline X86_JIT_SLOT *jit_cache_probe (
    X86_JIT_VCPU *jv, uint32 set_idx, uint32 start_pa, uint32 start_eip,
    uint32 flags_key, uint32 cur_pg, int check_pg_idx, int *do_compile)
{
    X86_JIT_SLOT *ways = jv->cache[set_idx];
    for (uint32 w = 0; w < JIT_CACHE_WAYS; w++) {
        X86_JIT_SLOT *slot = &ways[w];
        if (slot->gen == jv->gen &&
            slot->start_pa == start_pa &&
            slot->start_eip == start_eip &&
            slot->flags_key == flags_key) {
            if (slot->fn != NULL) {
                uint32 pg_ok = check_pg_idx
                    ? (slot->page_idx >= JIT_BITMAP_PAGES || atomic_load_explicit (&jit_page_gen[slot->page_idx], memory_order_acquire) == slot->page_gen)
                    : (atomic_load_explicit (&jit_page_gen[cur_pg], memory_order_acquire) == slot->page_gen);
                if (pg_ok) {
                    *do_compile = 0;
                    return slot;
                }
            }
            if (++slot->hits >= JIT_HOT_THRESH) {
                slot->hits = 0;
                *do_compile = 1;
                return slot;
            }
            return NULL;
        }
    }
    uint32 v = (ways[0].gen != jv->gen || ways[0].fn == NULL) ? 0u
             : ((ways[1].gen != jv->gen || ways[1].fn == NULL) ? 1u
                : (uint32)(jv->stat_exec & 1u));
    X86_JIT_SLOT *slot = &ways[v];
    slot->start_pa  = start_pa;
    slot->start_eip = start_eip;
    slot->flags_key = flags_key;
    slot->gen       = jv->gen;
    slot->hits      = 1;
    slot->fn        = NULL;
    slot->body      = NULL;
    return NULL;
}

/* =========================================================================
 * Runtime Dispatch Entry
 * ========================================================================= */
uint32 x86_jit_try_exec (X86_CPU_CTX *ctx)
{
    X86_JIT_VCPU *jv = &jit_vcpu[ctx->apic_id];
    if (!x86_jit_enabled)
        return 0;
    if (ctx->eflags & FL_TF)
        return 0;

    /* Path 1: 32-bit flat Protected Mode (Win95 VMM/Win32, WinNT, DOS4GW) */
    if ((ctx->cr0 & CR0_PE) && !(ctx->eflags & FL_VM) &&
        ctx->segc[SEG_CS].db32 && ctx->segc[SEG_SS].db32 &&
        (ctx->segc[SEG_CS].access & 0x08u) &&
        ctx->segc[SEG_CS].base == 0u &&
        ctx->segc[SEG_DS].base == 0u &&
        ctx->segc[SEG_ES].base == 0u &&
        ctx->segc[SEG_SS].base == 0u &&
        ctx->segc[SEG_CS].limit == 0xFFFFFFFFu &&
        ctx->segc[SEG_DS].limit == 0xFFFFFFFFu &&
        ctx->segc[SEG_ES].limit == 0xFFFFFFFFu &&
        ctx->segc[SEG_SS].limit == 0xFFFFFFFFu) {
        uint32 start_eip = ctx->eip;
        uint32 cpl3 = ((ctx->seg[SEG_CS] & 3u) == 3u) ? 4u : 0u;
        uint32 start_pa = 0;
        /* Fast Software TLB lookup for code page (avoids 2-level page walk per block) */
        const X86_TLB_ENTRY *te = &ctx->tlb_rd[(start_eip >> 12) & (X86_TLB_ENTRIES - 1u)];
        uint32 want_tag = (start_eip & 0xFFFFF000u) | (cpl3 ? 2u : 0u) | 1u;
        if (te->tag == want_tag) {
            start_pa = (te->paddr_base & 0xFFFFF000u) | (start_eip & 0xFFFu);
        } else if (!x86_jit_translate_code (ctx, start_eip, &start_pa)) {
            return 0;
        }
        uint32 pg = start_pa >> 12;
        if (pg >= JIT_BITMAP_PAGES || (start_pa >= 0x000A0000u && start_pa < 0x00100000u))
            return 0;
        if (atomic_load_explicit (&jit_page_smc[pg], memory_order_relaxed) >= JIT_SMC_LIMIT) {
            uint16 cd = atomic_load_explicit (&jit_page_cooldown[pg], memory_order_relaxed);
            if (cd > 0) {
                atomic_store_explicit (&jit_page_cooldown[pg], (uint16)(cd - 1u), memory_order_relaxed);
                return 0;
            }
            atomic_store_explicit (&jit_page_smc[pg], 0u, memory_order_relaxed);
        }
        uint32 flags_key = 8u | cpl3 | (x86_smp_is_active () ? 0x20u : 0u);
        uint32 set_idx = ((start_pa >> 2) ^ (start_eip * 2654435761u)) & (JIT_CACHE_SETS - 1u);
        int do_compile = 0;
        X86_JIT_SLOT *slot = jit_cache_probe (jv, set_idx, start_pa, start_eip, flags_key, pg, 0, &do_compile);
        if (slot != NULL) {
            uint32 executed = do_compile
                ? jit_compile_pm32 (ctx, slot, start_pa, start_eip, flags_key)
                : slot->fn (ctx);
            if (executed > 0) {
                jv->stat_exec++;
                jv->stat_insns += executed;
            }
            return executed;
        }
        return 0;
    }

    /* Path 3: 16-bit Protected Mode (Win95 USER/GDI/KRNL386/S3.DRV) */
    if ((ctx->cr0 & CR0_PE) && !(ctx->eflags & FL_VM) &&
        !ctx->segc[SEG_CS].db32 && !ctx->segc[SEG_SS].db32 &&
        (ctx->segc[SEG_CS].access & 0x08u)) {
        uint32 ip16_start = ctx->eip & 0xFFFFu;
        uint32 lin_pc = ctx->segc[SEG_CS].base + ip16_start;
        uint32 cpl3 = ((ctx->seg[SEG_CS] & 3u) == 3u) ? 4u : 0u;
        uint32 start_pa = 0;
        const X86_TLB_ENTRY *te = &ctx->tlb_rd[(lin_pc >> 12) & (X86_TLB_ENTRIES - 1u)];
        uint32 want_tag = (lin_pc & 0xFFFFF000u) | (cpl3 ? 2u : 0u) | 1u;
        if (te->tag == want_tag) {
            start_pa = (te->paddr_base & 0xFFFFF000u) | (lin_pc & 0xFFFu);
        } else if (!x86_jit_translate_code (ctx, lin_pc, &start_pa)) {
            return 0;
        }
        uint32 pg = start_pa >> 12;
        if (pg >= JIT_BITMAP_PAGES || (start_pa >= 0x000A0000u && start_pa < 0x00100000u))
            return 0;
        if (atomic_load_explicit (&jit_page_smc[pg], memory_order_relaxed) >= JIT_SMC_LIMIT) {
            uint16 cd = atomic_load_explicit (&jit_page_cooldown[pg], memory_order_relaxed);
            if (cd > 0) {
                atomic_store_explicit (&jit_page_cooldown[pg], (uint16)(cd - 1u), memory_order_relaxed);
                return 0;
            }
            atomic_store_explicit (&jit_page_smc[pg], 0u, memory_order_relaxed);
        }
        /* Encode 16-bit IP and per-segment non-null/non-expand-down validity in flags_key:
         * jit_compile_pm16 bakes ip16 immediates into Jcc/JMP/CALL/exit and skips seg_addr_chk,
         * so two selectors aliasing lin_pc at different CS.base/IP or null/expand-down segments
         * (e.g. Win95 KRNL386 FS=013F / SETUPX.DLL null ES) must never silently bypass #GP. */
        uint32 seg_ok = (1u << SEG_CS);
        if ((ctx->segc[SEG_SS].access & 0x1Cu) != 0x14u)
            seg_ok |= (1u << SEG_SS);
        if ((ctx->seg[SEG_DS] & 0xFFFCu) != 0u && (ctx->segc[SEG_DS].access & 0x1Cu) != 0x14u)
            seg_ok |= (1u << SEG_DS);
        if ((ctx->seg[SEG_ES] & 0xFFFCu) != 0u && (ctx->segc[SEG_ES].access & 0x1Cu) != 0x14u)
            seg_ok |= (1u << SEG_ES);
        if ((ctx->seg[SEG_FS] & 0xFFFCu) != 0u && (ctx->segc[SEG_FS].access & 0x1Cu) != 0x14u)
            seg_ok |= (1u << SEG_FS);
        if ((ctx->seg[SEG_GS] & 0xFFFCu) != 0u && (ctx->segc[SEG_GS].access & 0x1Cu) != 0x14u)
            seg_ok |= (1u << SEG_GS);
        uint32 flags_key = 0x10u | cpl3 | (x86_smp_is_active () ? 0x20u : 0u) | (seg_ok << 8) | (ip16_start << 16);
        uint32 set_idx = ((start_pa >> 2) ^ (lin_pc * 2654435761u) ^ (ip16_start << 3)) & (JIT_CACHE_SETS - 1u);
        int do_compile = 0;
        X86_JIT_SLOT *slot = jit_cache_probe (jv, set_idx, start_pa, lin_pc, flags_key, pg, 0, &do_compile);
        if (slot != NULL) {
            uint32 executed = do_compile
                ? jit_compile_pm16 (ctx, slot, start_pa, lin_pc, flags_key)
                : slot->fn (ctx);
            if (executed > 0) {
                jv->stat_exec++;
                jv->stat_insns += executed;
            }
            return executed;
        }
        return 0;
    }

    /* Path 2: Non-paged 16-bit Real Mode (DOS / BIOS) */
    if ((ctx->cr0 & (CR0_PE | CR0_PG)) || ctx->segc[SEG_CS].db32)
        return 0;

    uint32 cs_base   = ctx->segc[SEG_CS].base;
    uint32 start_eip = ctx->eip & 0xFFFFu;
    uint32 pg0 = ((cs_base + start_eip) & (x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF)) >> 12;
    if (pg0 >= JIT_BITMAP_PAGES)
        return 0;
    if (atomic_load_explicit (&jit_page_smc[pg0], memory_order_relaxed) >= JIT_SMC_LIMIT) {
        uint16 cd = atomic_load_explicit (&jit_page_cooldown[pg0], memory_order_relaxed);
        if (cd > 0) {
            atomic_store_explicit (&jit_page_cooldown[pg0], (uint16)(cd - 1u), memory_order_relaxed);
            return 0;
        }
        atomic_store_explicit (&jit_page_smc[pg0], 0u, memory_order_relaxed);
    }
    uint32 flags_key = (ctx->cr0 & CR0_PE) | (x86_sys.a20_enabled ? 2u : 0u) | (x86_smp_is_active () ? 0x20u : 0u);
    uint32 set_idx = ((cs_base >> 4) ^ (start_eip * 2654435761u)) & (JIT_CACHE_SETS - 1u);
    int do_compile = 0;
    X86_JIT_SLOT *slot = jit_cache_probe (jv, set_idx, cs_base, start_eip, flags_key, pg0, 1, &do_compile);
    if (slot != NULL) {
        uint32 executed = do_compile
            ? jit_compile_rm16 (ctx, slot, cs_base, start_eip, flags_key)
            : slot->fn (ctx);
        if (executed > 0) {
            jv->stat_exec++;
            jv->stat_insns += executed;
        }
        return executed;
    }
    return 0;
}

t_stat x86_jit_show (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    t_uint64 tot = 0, jinsns = 0, c32 = 0, cpm16 = 0, c16 = 0, execs = 0, resets = 0;
    for (uint32 c = 0; c < x86_sys.ncpus; c++) {
        tot    += x86_cpus[c].insn_count;
        jinsns += jit_vcpu[c].stat_insns;
        c32    += jit_vcpu[c].stat_compiled_32;
        cpm16  += jit_vcpu[c].stat_compiled_pm16;
        c16    += jit_vcpu[c].stat_compiled_16;
        execs  += jit_vcpu[c].stat_exec;
        resets += jit_vcpu[c].stat_arena_resets;
    }
    double pct = tot ? (100.0 * (double)jinsns / (double)tot) : 0.0;
    t_uint64 invals = atomic_load_explicit (&jit_stat_invals, memory_order_relaxed);
    fprintf (st, "JIT: %s (ARM64 32-bit PM + 16-bit PM/RM backend, per-vCPU arenas)\n", x86_jit_enabled ? "ENABLED" : "DISABLED");
    fprintf (st, "  compiled 32-bit: %llu\n", (unsigned long long)c32);
    fprintf (st, "  compiled 16-PM:  %llu\n", (unsigned long long)cpm16);
    fprintf (st, "  compiled 16-RM:  %llu\n", (unsigned long long)c16);
    fprintf (st, "  executions:      %llu\n", (unsigned long long)execs);
    fprintf (st, "  insns executed:  %llu / %llu total (%.1f%% JIT)\n",
             (unsigned long long)jinsns, (unsigned long long)tot, pct);
    fprintf (st, "  SMC invals:      %llu\n", (unsigned long long)invals);
    fprintf (st, "  arena resets:    %llu\n", (unsigned long long)resets);
    fprintf (st, "  arena used:      CPU0 %u / %u, CPU1 %u / %u bytes\n",
             jit_vcpu[0].arena_used, JIT_ARENA_SIZE, jit_vcpu[1].arena_used, JIT_ARENA_SIZE);
    return SCPE_OK;
}

#else /* Portable C fallback on non-ARM64 hosts or -DX86_JIT_ENABLE=0 */

t_stat x86_jit_show (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf (st, "JIT: unavailable (X86_HAS_ARM64_JIT=0; using portable C interpreter)\n");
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
