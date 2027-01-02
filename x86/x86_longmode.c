/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_longmode.c: Clean-room AMD64 (x86-64) Long Mode execution engine,
 * 4-level PML4/PDPT/PD/PT page walker with 64-entry software TLB,
 * 64-bit IDT/TSS/IST interrupt delivery, and AMD Opteron K8 CPUID/MSR core.
 * (Portable C fallback, zero overhead on Intel PR440FX.)
 *
 * Architecture references:
 *   - [AMD64-APM] AMD64 Architecture Programmer's Manual, Vol. 1, 2 & 3
 *                 (24592, 24593, 24594)
 */

#include "x86_defs.h"
#include "x86_acpi.h"
#include <string.h>

/* Long Mode page table entry bits [AMD64-APM] Vol. 2 §5.4 */
#define LM_PTE_P        (1ULL << 0)
#define LM_PTE_W        (1ULL << 1)
#define LM_PTE_U        (1ULL << 2)
#define LM_PTE_A        (1ULL << 5)
#define LM_PTE_D        (1ULL << 6)
#define LM_PTE_PS       (1ULL << 7)
#define LM_PTE_G        (1ULL << 8)
#define LM_PTE_NX       (1ULL << 63)
#define LM_PTE_ADDR_MK  0x000FFFFFFFFFF000ULL

/* Software TLB entry flags */
#define LM_TLB_V        (1u << 0)
#define LM_TLB_W        (1u << 1)
#define LM_TLB_U        (1u << 2)
#define LM_TLB_NX       (1u << 3)
#define LM_TLB_G        (1u << 4)
#define LM_TLB_D        (1u << 5)

/* K8 / MTRR MSR addresses */
#define MSR_K8_SYSCFG       0xC0010010u
#define MSR_K8_HWCR         0xC0010015u
#define MSR_K8_TOP_MEM      0xC001001Au
#define MSR_K8_TOP_MEM2     0xC001001Du
#define MSR_MTRR_FIX64K     0x00000250u
#define MSR_MTRR_FIX16K_80  0x00000258u
#define MSR_MTRR_FIX16K_A0  0x00000259u
#define MSR_MTRR_FIX4K_C0   0x00000268u
#define MSR_MTRR_FIX4K_F8   0x0000026Fu

static inline t_bool lm_is_canonical (t_uint64 va)
{
    t_uint64 sign = va >> 47;
    return (sign == 0ULL) || (sign == 0x1FFFFULL);
}

static inline t_bool lm_is_stack_modrm (uint8 modrm, uint8 rex)
{
    uint32 mod = (modrm >> 6) & 3u;
    uint32 rm  = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
    if (mod == 3u)
        return FALSE;
    return (rm == REG_SP) || (rm == REG_BP && mod != 0u);
}

void x86_lm_tlb_flush_all (X86_CPU_CTX *ctx)
{
    memset (ctx->lm_tlb, 0, sizeof (ctx->lm_tlb));
    ctx->lm_fetch_valid = FALSE;
    ctx->lm_fetch_host = NULL;
}

void x86_lm_tlb_flush_nonglobal (X86_CPU_CTX *ctx)
{
    for (uint32 i = 0; i < X86_LM_TLB_ENTRIES; i++) {
        if ((ctx->lm_tlb[i].flags & (LM_TLB_V | LM_TLB_G)) == LM_TLB_V)
            ctx->lm_tlb[i].flags = 0u;
    }
    ctx->lm_fetch_valid = FALSE;
    ctx->lm_fetch_host = NULL;
}

void x86_lm_tlb_invlpg (X86_CPU_CTX *ctx, t_uint64 va)
{
    t_uint64 page = va & ~0xFFFULL;
    uint32 idx = (uint32)((page >> 12) & X86_LM_TLB_MASK);
    if (ctx->lm_tlb[idx].va_page == page)
        ctx->lm_tlb[idx].flags = 0u;
    if (ctx->lm_fetch_valid && ctx->lm_fetch_va_page == page) {
        ctx->lm_fetch_valid = FALSE;
        ctx->lm_fetch_host = NULL;
    }
}

void x86_lm_sync_from_32 (X86_CPU_CTX *ctx)
{
    for (int i = 0; i < 8; i++)
        ctx->r64[i] = (t_uint64)ctx->er[i];
    ctx->rip    = (t_uint64)ctx->eip;
    ctx->rflags = (t_uint64)ctx->eflags;
    ctx->cr2_64 = (t_uint64)ctx->cr2;
    ctx->cr3_64 = (t_uint64)ctx->cr3;
    if (ctx->gdtr.base64 == 0ULL && ctx->gdtr.base != 0u)
        ctx->gdtr.base64 = (t_uint64)ctx->gdtr.base;
    if (ctx->idtr.base64 == 0ULL && ctx->idtr.base != 0u)
        ctx->idtr.base64 = (t_uint64)ctx->idtr.base;
    if (ctx->tr_c.base64 == 0ULL && ctx->tr_c.base != 0u)
        ctx->tr_c.base64 = (t_uint64)ctx->tr_c.base;
    if (ctx->ldtr_c.base64 == 0ULL && ctx->ldtr_c.base != 0u)
        ctx->ldtr_c.base64 = (t_uint64)ctx->ldtr_c.base;
}

void x86_lm_sync_to_32 (X86_CPU_CTX *ctx)
{
    for (int i = 0; i < 8; i++)
        ctx->er[i] = (uint32)(ctx->r64[i] & 0xFFFFFFFFULL);
    ctx->eip    = (uint32)(ctx->rip & 0xFFFFFFFFULL);
    ctx->eflags = (uint32)(ctx->rflags & FL_MASK);
    ctx->cr2    = (uint32)(ctx->cr2_64 & 0xFFFFFFFFULL);
    ctx->cr3    = (uint32)(ctx->cr3_64 & 0xFFFFFFFFULL);
}

void x86_lm_update_lma (X86_CPU_CTX *ctx)
{
    t_bool was_lma = (ctx->efer & EFER_LMA) != 0ULL;
    t_bool want_lma = (ctx->cr0 & CR0_PG) && (ctx->cr4 & CR4_PAE) &&
                      ((ctx->efer & EFER_LME) != 0ULL);
    if (want_lma && !was_lma) {
        ctx->efer |= EFER_LMA;
        x86_lm_sync_from_32 (ctx);
        x86_tlb_flush_all (ctx);
    } else if (!want_lma && was_lma && !(ctx->cr0 & CR0_PG)) {
        ctx->efer &= ~EFER_LMA;
        x86_lm_sync_to_32 (ctx);
        x86_tlb_flush_all (ctx);
    }
}

void x86_lm_raise_fault (X86_CPU_CTX *ctx, uint32 vec, uint32 err)
{
    if (!ctx->lm_faulted) {
        ctx->lm_faulted = TRUE;
        ctx->lm_fault_vec = vec;
        ctx->lm_fault_err = err;
    }
}

/*
 * Natural-width physical memory access honoring phys_is_direct_ram(),
 * VGA/ROM shadow protection, JIT SMC invalidation, and MMIO dword semantics.
 * [AMD64-APM] Vol. 2 / P0-7.
 */
static t_bool lm_phys_rd_bytes (X86_CPU_CTX *ctx, t_uint64 pa, uint8 *dst, uint32 len)
{
    if (pa < 0x100000000ULL && x86_phys_is_direct_ram ((uint32)pa, len)) {
        memcpy (dst, x86_sys.mem + pa, len);
        return TRUE;
    }
    if (pa < 0x100000000ULL) {
        uint32 p32 = (uint32)pa;
        if (len == 1u) {
            dst[0] = x86_cpu_phys_rd8 (ctx, p32);
        } else if (len == 2u) {
            uint16 v = x86_cpu_phys_rd16 (ctx, p32);
            memcpy (dst, &v, 2u);
        } else if (len == 4u) {
            uint32 v = x86_cpu_phys_rd32 (ctx, p32);
            memcpy (dst, &v, 4u);
        } else if (len == 8u) {
            uint32 lo = x86_cpu_phys_rd32 (ctx, p32);
            uint32 hi = x86_cpu_phys_rd32 (ctx, p32 + 4u);
            memcpy (dst, &lo, 4u);
            memcpy (dst + 4u, &hi, 4u);
        } else {
            for (uint32 i = 0; i < len; i++)
                dst[i] = x86_cpu_phys_rd8 (ctx, p32 + i);
        }
        return TRUE;
    }
    memset (dst, 0xFF, len);
    return TRUE;
}

static t_bool lm_phys_wr_bytes (X86_CPU_CTX *ctx, t_uint64 pa, const uint8 *src, uint32 len)
{
    if (pa < 0x100000000ULL && x86_phys_is_direct_ram ((uint32)pa, len)) {
        memcpy (x86_sys.mem + pa, src, len);
        x86_jit_invalidate_phys ((uint32)pa);
        if (len > 1u && (((uint32)pa ^ ((uint32)pa + len - 1u)) & ~0xFFFu))
            x86_jit_invalidate_phys ((uint32)pa + len - 1u);
        return TRUE;
    }
    if (pa < 0x100000000ULL) {
        uint32 p32 = (uint32)pa;
        if (len == 1u) {
            x86_cpu_phys_wr8 (ctx, p32, src[0]);
        } else if (len == 2u) {
            uint16 v = 0;
            memcpy (&v, src, 2u);
            x86_cpu_phys_wr16 (ctx, p32, v);
        } else if (len == 4u) {
            uint32 v = 0;
            memcpy (&v, src, 4u);
            x86_cpu_phys_wr32 (ctx, p32, v);
        } else if (len == 8u) {
            uint32 lo = 0, hi = 0;
            memcpy (&lo, src, 4u);
            memcpy (&hi, src + 4u, 4u);
            x86_cpu_phys_wr32 (ctx, p32, lo);
            x86_cpu_phys_wr32 (ctx, p32 + 4u, hi);
        } else {
            for (uint32 i = 0; i < len; i++)
                x86_cpu_phys_wr8 (ctx, p32 + i, src[i]);
        }
        return TRUE;
    }
    return TRUE;
}

static t_uint64 lm_phys_rd64 (X86_CPU_CTX *ctx, t_uint64 pa)
{
    t_uint64 v = 0;
    lm_phys_rd_bytes (ctx, pa, (uint8 *)&v, 8u);
    return v;
}

static void lm_phys_wr64 (X86_CPU_CTX *ctx, t_uint64 pa, t_uint64 v)
{
    lm_phys_wr_bytes (ctx, pa, (const uint8 *)&v, 8u);
}

/*
 * 4-Level Long Mode Page Walker with 64-entry Software TLB [AMD64-APM] Vol. 2 §5.3:
 *   PML4 -> PDPT (1 GB PS) -> PD (2 MB PS) -> PT (4 KB)
 * Enforces canonical VA (#GP/#SS), P, R/W, U/S, NX (only when EFER.NXE=1).
 */
t_bool x86_lm_translate_ex (X86_CPU_CTX *ctx, t_uint64 va, t_bool is_write,
                            t_bool is_exec, t_bool is_user, t_bool is_stack,
                            t_uint64 *out_pa)
{
    if (!lm_is_canonical (va)) {
        x86_lm_raise_fault (ctx, is_stack ? 12u : 13u, 0u); /* #SS(0) / #GP(0) */
        return FALSE;
    }
    if (!(ctx->cr0 & CR0_PG)) {
        *out_pa = va;
        return TRUE;
    }

    t_bool nxe = (ctx->efer & EFER_NXE) != 0ULL;
    t_bool wp  = (ctx->cr0 & CR0_WP) != 0u;
    t_uint64 page = va & ~0xFFFULL;
    uint32 tidx = (uint32)((page >> 12) & X86_LM_TLB_MASK);
    X86_LM_TLB_ENTRY *te = &ctx->lm_tlb[tidx];

    /* Fast path: 64-entry direct-mapped software TLB hit */
    if ((te->flags & LM_TLB_V) && te->va_page == page) {
        if ((!is_user || (te->flags & LM_TLB_U)) &&
            (!is_write || ((te->flags & LM_TLB_W) && (te->flags & LM_TLB_D))) &&
            (!(is_exec && nxe) || !(te->flags & LM_TLB_NX))) {
            *out_pa = te->pa_page | (va & 0xFFFULL);
            return TRUE;
        }
    }

    uint32 pf_base = (is_write ? 2u : 0u) | (is_user ? 4u : 0u) |
                     ((is_exec && nxe) ? 16u : 0u);
    t_uint64 table = ctx->cr3_64 & LM_PTE_ADDR_MK;
    t_bool eff_w = TRUE;
    t_bool eff_u = TRUE;
    t_bool eff_nx = FALSE;

    for (int level = 4; level >= 1; level--) {
        uint32 shift = 12u + (uint32)(level - 1) * 9u;
        t_uint64 idx = (va >> shift) & 0x1FFULL;
        t_uint64 ent_pa = table + idx * 8ULL;
        t_uint64 ent = lm_phys_rd64 (ctx, ent_pa);

        if (!(ent & LM_PTE_P)) {
            ctx->cr2_64 = va;
            x86_lm_raise_fault (ctx, 14u, pf_base); /* #PF not present */
            return FALSE;
        }
        if (level == 4 && (ent & LM_PTE_PS)) {
            ctx->cr2_64 = va;
            x86_lm_raise_fault (ctx, 14u, pf_base | 9u); /* #PF RSVD */
            return FALSE;
        }
        if (!nxe && (ent & LM_PTE_NX)) {
            ctx->cr2_64 = va;
            x86_lm_raise_fault (ctx, 14u, pf_base | 9u); /* #PF RSVD (NX with NXE=0) */
            return FALSE;
        }
        eff_w = eff_w && ((ent & LM_PTE_W) != 0ULL);
        eff_u = eff_u && ((ent & LM_PTE_U) != 0ULL);
        if (ent & LM_PTE_NX)
            eff_nx = TRUE;

        if (nxe && is_exec && eff_nx) {
            ctx->cr2_64 = va;
            x86_lm_raise_fault (ctx, 14u, pf_base | 1u); /* #PF NX violation */
            return FALSE;
        }

        t_bool is_leaf = (level == 1) ||
                         ((level == 2 || level == 3) && (ent & LM_PTE_PS));
        if (is_leaf) {
            if ((is_user && !eff_u) || (is_write && !eff_w && (is_user || wp))) {
                ctx->cr2_64 = va;
                x86_lm_raise_fault (ctx, 14u, pf_base | 1u);
                return FALSE;
            }
            t_uint64 nent = ent | LM_PTE_A | (is_write ? LM_PTE_D : 0ULL);
            if (nent != ent)
                lm_phys_wr64 (ctx, ent_pa, nent);
            t_uint64 pa = 0;
            if (level == 3)
                pa = (ent & 0x000FFFFFC0000000ULL) | (va & 0x3FFFFFFFULL);
            else if (level == 2)
                pa = (ent & 0x000FFFFFFFE00000ULL) | (va & 0x1FFFFFULL);
            else
                pa = (ent & LM_PTE_ADDR_MK) | (va & 0xFFFULL);
            *out_pa = pa;
            te->va_page = page;
            te->pa_page = pa & ~0xFFFULL;
            te->flags = LM_TLB_V |
                        (eff_w ? LM_TLB_W : 0u) |
                        (eff_u ? LM_TLB_U : 0u) |
                        (eff_nx ? LM_TLB_NX : 0u) |
                        (((ctx->cr4 & CR4_PGE) && (ent & LM_PTE_G)) ? LM_TLB_G : 0u) |
                        ((nent & LM_PTE_D) ? LM_TLB_D : 0u);
            return TRUE;
        }
        if (!(ent & LM_PTE_A))
            lm_phys_wr64 (ctx, ent_pa, ent | LM_PTE_A);
        table = ent & LM_PTE_ADDR_MK;
    }
    return FALSE;
}

t_bool x86_lm_translate (X86_CPU_CTX *ctx, t_uint64 va, t_bool is_write,
                         t_bool is_exec, t_bool is_user, t_uint64 *out_pa)
{
    return x86_lm_translate_ex (ctx, va, is_write, is_exec, is_user, FALSE, out_pa);
}

t_bool x86_lm_rd_mem_ex (X86_CPU_CTX *ctx, t_uint64 va, void *dst, uint32 len,
                         t_bool is_exec, t_bool is_stack)
{
    uint8 *out = (uint8 *)dst;
    t_bool is_user = (ctx->seg[SEG_CS] & 3u) == 3u;
    uint32 done = 0;
    while (done < len) {
        t_uint64 cur = va + done;
        t_uint64 pa = 0;
        if (!x86_lm_translate_ex (ctx, cur, FALSE, is_exec, is_user, is_stack, &pa))
            return FALSE;
        uint32 pg_rem = 4096u - (uint32)(cur & 0xFFFULL);
        uint32 chunk = (len - done < pg_rem) ? (len - done) : pg_rem;
        lm_phys_rd_bytes (ctx, pa, out + done, chunk);
        done += chunk;
    }
    return TRUE;
}

t_bool x86_lm_wr_mem_ex (X86_CPU_CTX *ctx, t_uint64 va, const void *src, uint32 len,
                         t_bool is_stack)
{
    const uint8 *in = (const uint8 *)src;
    t_bool is_user = (ctx->seg[SEG_CS] & 3u) == 3u;
    /* Translate first page (and second if crossing 4 KB boundary) before writing
     * so split-page writes remain atomic on #PF (P2-1). */
    t_uint64 pa0 = 0, pa1 = 0;
    uint32 pg_rem = 4096u - (uint32)(va & 0xFFFULL);
    uint32 c0 = (len < pg_rem) ? len : pg_rem;
    if (!x86_lm_translate_ex (ctx, va, TRUE, FALSE, is_user, is_stack, &pa0))
        return FALSE;
    if (c0 < len) {
        if (!x86_lm_translate_ex (ctx, va + c0, TRUE, FALSE, is_user, is_stack, &pa1))
            return FALSE;
    }
    lm_phys_wr_bytes (ctx, pa0, in, c0);
    if (c0 < len)
        lm_phys_wr_bytes (ctx, pa1, in + c0, len - c0);
    return TRUE;
}

t_bool x86_lm_rd_mem (X86_CPU_CTX *ctx, t_uint64 va, void *dst, uint32 len, t_bool is_exec)
{
    return x86_lm_rd_mem_ex (ctx, va, dst, len, is_exec, FALSE);
}

t_bool x86_lm_wr_mem (X86_CPU_CTX *ctx, t_uint64 va, const void *src, uint32 len)
{
    return x86_lm_wr_mem_ex (ctx, va, src, len, FALSE);
}

/* Instruction fetch fast path using 4 KB direct-RAM fetch page cache (Perf-1) */
static inline uint8 lm_fetch8 (X86_CPU_CTX *ctx)
{
    t_uint64 rip = ctx->rip;
    t_uint64 page = rip & ~0xFFFULL;
    if (ctx->lm_fetch_valid && ctx->lm_fetch_va_page == page && ctx->lm_fetch_host) {
        ctx->rip = rip + 1ULL;
        return ctx->lm_fetch_host[rip & 0xFFFULL];
    }
    t_uint64 pa = 0;
    t_bool is_user = (ctx->seg[SEG_CS] & 3u) == 3u;
    if (!x86_lm_translate_ex (ctx, rip, FALSE, TRUE, is_user, FALSE, &pa))
        return 0;
    if (pa < 0x100000000ULL && x86_phys_is_direct_ram ((uint32)(pa & ~0xFFFULL), 4096u)) {
        ctx->lm_fetch_va_page = page;
        ctx->lm_fetch_pa_page = pa & ~0xFFFULL;
        ctx->lm_fetch_host = x86_sys.mem + ctx->lm_fetch_pa_page;
        ctx->lm_fetch_valid = TRUE;
        ctx->rip = rip + 1ULL;
        return ctx->lm_fetch_host[rip & 0xFFFULL];
    }
    uint8 v = 0;
    lm_phys_rd_bytes (ctx, pa, &v, 1u);
    ctx->rip = rip + 1ULL;
    return v;
}

static uint16 lm_fetch16 (X86_CPU_CTX *ctx)
{
    uint16 v = 0;
    if (!x86_lm_rd_mem (ctx, ctx->rip, &v, 2u, TRUE))
        return 0;
    ctx->rip += 2ULL;
    return v;
}

static uint32 lm_fetch32 (X86_CPU_CTX *ctx)
{
    uint32 v = 0;
    if (!x86_lm_rd_mem (ctx, ctx->rip, &v, 4u, TRUE))
        return 0;
    ctx->rip += 4ULL;
    return v;
}

static t_uint64 lm_fetch64 (X86_CPU_CTX *ctx)
{
    t_uint64 v = 0;
    if (!x86_lm_rd_mem (ctx, ctx->rip, &v, 8u, TRUE))
        return 0;
    ctx->rip += 8ULL;
    return v;
}

static inline t_uint64 lm_mask_sz (uint32 sz)
{
    if (sz == 1u) return 0xFFULL;
    if (sz == 2u) return 0xFFFFULL;
    if (sz == 4u) return 0xFFFFFFFFULL;
    return ~0ULL;
}

static inline t_int64 lm_sext_sz (t_uint64 v, uint32 sz)
{
    if (sz == 1u) return (t_int64)(int8)(v & 0xFFULL);
    if (sz == 2u) return (t_int64)(int16)(v & 0xFFFFULL);
    if (sz == 4u) return (t_int64)(int32)(v & 0xFFFFFFFFULL);
    return (t_int64)v;
}

static inline t_uint64 lm_get_gpr (const X86_CPU_CTX *ctx, uint32 idx, uint32 sz, uint8 rex)
{
    if (sz == 1u && rex == 0u && idx >= 4u && idx < 8u)
        return (ctx->r64[idx - 4u] >> 8) & 0xFFULL;
    return ctx->r64[idx & 15u] & lm_mask_sz (sz);
}

static inline void lm_set_gpr (X86_CPU_CTX *ctx, uint32 idx, uint32 sz, t_uint64 val, uint8 rex)
{
    if (sz == 1u && rex == 0u && idx >= 4u && idx < 8u) {
        t_uint64 cur = ctx->r64[idx - 4u];
        ctx->r64[idx - 4u] = (cur & ~0xFF00ULL) | ((val & 0xFFULL) << 8);
    } else if (sz == 1u) {
        ctx->r64[idx & 15u] = (ctx->r64[idx & 15u] & ~0xFFULL) | (val & 0xFFULL);
    } else if (sz == 2u) {
        ctx->r64[idx & 15u] = (ctx->r64[idx & 15u] & ~0xFFFFULL) | (val & 0xFFFFULL);
    } else if (sz == 4u) {
        /* Architectural AMD64 rule: 32-bit GPR writes zero-extend to 64 bits */
        ctx->r64[idx & 15u] = val & 0xFFFFFFFFULL;
    } else {
        ctx->r64[idx & 15u] = val;
    }
}

static inline t_uint64 lm_seg_base (const X86_CPU_CTX *ctx, int32 seg_ovr)
{
    if (seg_ovr == SEG_FS) return ctx->msr_fs_base;
    if (seg_ovr == SEG_GS) return ctx->msr_gs_base;
    return 0ULL;
}

/* Compute effective virtual address (supports SIB + RIP-relative + trailing imm + FS/GS base) */
static t_uint64 lm_calc_ea_tail (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                                 t_bool addr32, int32 seg_ovr, uint32 tail)
{
    uint32 mod = (modrm >> 6) & 3u;
    uint32 rm  = modrm & 7u;
    uint32 rex_b = (rex & 1u) ? 8u : 0u;
    uint32 rex_x = (rex & 2u) ? 8u : 0u;
    t_uint64 base = 0ULL;

    if (rm == 4u) { /* SIB byte */
        uint8 sib = lm_fetch8 (ctx);
        if (ctx->lm_faulted) return 0;
        uint32 scale = (sib >> 6) & 3u;
        uint32 idx   = ((sib >> 3) & 7u) | rex_x;
        uint32 b     = (sib & 7u) | rex_b;
        if ((b & 7u) == 5u && mod == 0u) {
            base = (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
        } else {
            base = ctx->r64[b];
        }
        if (idx != 4u)
            base += ctx->r64[idx] << scale;
    } else if (rm == 5u && mod == 0u) {
        /* RIP-relative addressing [AMD64-APM] Vol. 3 §1.7.1: includes trailing imm */
        int32 disp = (int32)lm_fetch32 (ctx);
        base = ctx->rip + (t_int64)disp + (t_uint64)tail;
    } else {
        base = ctx->r64[rm | rex_b];
    }

    if (mod == 1u) {
        int8 d8 = (int8)lm_fetch8 (ctx);
        base += (t_int64)d8;
    } else if (mod == 2u) {
        int32 d32 = (int32)lm_fetch32 (ctx);
        base += (t_int64)d32;
    }
    if (addr32)
        base &= 0xFFFFFFFFULL;
    return base + lm_seg_base (ctx, seg_ovr);
}

static t_uint64 lm_calc_ea_impl (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                                 t_bool addr32, int32 seg_ovr)
{
    return lm_calc_ea_tail (ctx, modrm, rex, addr32, seg_ovr, 0u);
}

static t_uint64 lm_calc_ea_default (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex)
{
    return lm_calc_ea_tail (ctx, modrm, rex, FALSE, ctx->seg_ovr, 0u);
}

static t_uint64 lm_rd_rm_tail (X86_CPU_CTX *ctx, uint8 modrm, uint32 sz, uint8 rex,
                               t_bool addr32, int32 seg_ovr, uint32 tail, t_uint64 *ea_out)
{
    if ((modrm >> 6) == 3u) {
        uint32 rm = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
        return lm_get_gpr (ctx, rm, sz, rex);
    }
    t_uint64 ea = lm_calc_ea_tail (ctx, modrm, rex, addr32, seg_ovr, tail);
    if (ea_out) *ea_out = ea;
    if (ctx->lm_faulted) return 0;
    t_uint64 v = 0;
    x86_lm_rd_mem_ex (ctx, ea, &v, sz, FALSE, lm_is_stack_modrm (modrm, rex));
    return v & lm_mask_sz (sz);
}

static t_uint64 lm_rd_rm (X86_CPU_CTX *ctx, uint8 modrm, uint32 sz, uint8 rex,
                          t_bool addr32, int32 seg_ovr, t_uint64 *ea_out)
{
    return lm_rd_rm_tail (ctx, modrm, sz, rex, addr32, seg_ovr, 0u, ea_out);
}

static t_bool lm_wr_rm (X86_CPU_CTX *ctx, uint8 modrm, uint32 sz, uint8 rex,
                        t_bool addr32, int32 seg_ovr, t_uint64 val,
                        t_bool have_ea, t_uint64 ea_in)
{
    if ((modrm >> 6) == 3u) {
        uint32 rm = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
        lm_set_gpr (ctx, rm, sz, val, rex);
        return TRUE;
    }
    t_uint64 ea = have_ea ? ea_in : lm_calc_ea_tail (ctx, modrm, rex, addr32, seg_ovr, 0u);
    if (ctx->lm_faulted) return FALSE;
    t_uint64 tmp = val & lm_mask_sz (sz);
    return x86_lm_wr_mem_ex (ctx, ea, &tmp, sz, lm_is_stack_modrm (modrm, rex));
}

static inline t_bool lm_parity8 (uint8 b)
{
    return (__builtin_parity (b) & 1) == 0;
}

static t_uint64 lm_szp_flags (t_uint64 base_f, t_uint64 r, uint32 sz)
{
    t_uint64 mk = lm_mask_sz (sz);
    t_uint64 sbit = 1ULL << (sz * 8u - 1u);
    r &= mk;
    t_uint64 f = base_f & ~(FL_ZF | FL_SF | FL_PF);
    if (r == 0ULL) f |= FL_ZF;
    if (r & sbit)  f |= FL_SF;
    if (lm_parity8 ((uint8)(r & 0xFFULL))) f |= FL_PF;
    return f;
}

static void lm_set_szp (X86_CPU_CTX *ctx, t_uint64 r, uint32 sz)
{
    ctx->rflags = lm_szp_flags (ctx->rflags, r, sz);
}

/* Compute ALU result and new RFLAGS without mutating ctx->rflags (P1-3) */
static t_uint64 lm_alu_calc (t_uint64 in_flags, uint32 op, t_uint64 a, t_uint64 b,
                             uint32 sz, t_uint64 *out_flags)
{
    t_uint64 mk = lm_mask_sz (sz);
    t_uint64 sbit = 1ULL << (sz * 8u - 1u);
    a &= mk; b &= mk;
    t_uint64 r = 0;
    t_bool cf = FALSE, of = FALSE;
    t_bool cin = (in_flags & FL_CF) != 0ULL;

    switch (op & 7u) {
    case 0: /* ADD */
        r = (a + b) & mk;
        cf = (r < a);
        of = (((a ^ r) & (b ^ r)) & sbit) != 0ULL;
        break;
    case 1: /* OR */
        r = a | b;
        break;
    case 2: /* ADC */
        r = (a + b + (cin ? 1ULL : 0ULL)) & mk;
        cf = cin ? (r <= a) : (r < a);
        of = (((a ^ r) & (b ^ r)) & sbit) != 0ULL;
        break;
    case 3: /* SBB */
        r = (a - b - (cin ? 1ULL : 0ULL)) & mk;
        cf = cin ? (a <= b) : (a < b);
        of = (((a ^ b) & (a ^ r)) & sbit) != 0ULL;
        break;
    case 4: /* AND */
        r = a & b;
        break;
    case 5: /* SUB */
    case 7: /* CMP */
        r = (a - b) & mk;
        cf = (a < b);
        of = (((a ^ b) & (a ^ r)) & sbit) != 0ULL;
        break;
    case 6: /* XOR */
        r = a ^ b;
        break;
    }
    t_uint64 f = in_flags & ~(FL_CF | FL_OF | FL_AF);
    if (cf) f |= FL_CF;
    if (of) f |= FL_OF;
    *out_flags = lm_szp_flags (f, r, sz);
    return r;
}

static t_uint64 lm_alu (X86_CPU_CTX *ctx, uint32 op, t_uint64 a, t_uint64 b, uint32 sz)
{
    t_uint64 nf = 0;
    t_uint64 r = lm_alu_calc (ctx->rflags, op, a, b, sz, &nf);
    ctx->rflags = nf;
    return r;
}

static t_bool lm_cond (const X86_CPU_CTX *ctx, uint32 cc)
{
    t_bool cf = (ctx->rflags & FL_CF) != 0ULL;
    t_bool zf = (ctx->rflags & FL_ZF) != 0ULL;
    t_bool sf = (ctx->rflags & FL_SF) != 0ULL;
    t_bool of = (ctx->rflags & FL_OF) != 0ULL;
    t_bool pf = (ctx->rflags & FL_PF) != 0ULL;
    switch (cc & 15u) {
    case 0:  return of;
    case 1:  return !of;
    case 2:  return cf;
    case 3:  return !cf;
    case 4:  return zf;
    case 5:  return !zf;
    case 6:  return cf || zf;
    case 7:  return !cf && !zf;
    case 8:  return sf;
    case 9:  return !sf;
    case 10: return pf;
    case 11: return !pf;
    case 12: return sf != of;
    case 13: return sf == of;
    case 14: return zf || (sf != of);
    case 15: return !zf && (sf == of);
    default: return FALSE;
    }
}

/* Commit RSP only after memory write succeeds (P0-4) */
static t_bool lm_push64 (X86_CPU_CTX *ctx, t_uint64 v)
{
    t_uint64 nsp = ctx->r64[REG_SP] - 8ULL;
    if (!x86_lm_wr_mem_ex (ctx, nsp, &v, 8u, TRUE))
        return FALSE;
    ctx->r64[REG_SP] = nsp;
    return TRUE;
}

static t_uint64 lm_pop64 (X86_CPU_CTX *ctx)
{
    t_uint64 v = 0;
    if (x86_lm_rd_mem_ex (ctx, ctx->r64[REG_SP], &v, 8u, FALSE, TRUE))
        ctx->r64[REG_SP] += 8ULL;
    return v;
}

static t_uint64 lm_mask_rflags_cpl (t_uint64 cur, t_uint64 val, uint32 cpl)
{
    const t_uint64 iopl_mk = (3ULL << 12);
    t_uint64 mask = 0x00277FD5ULL;
    t_uint64 out = (val & mask) | 2ULL;
    if (cpl > 0u) {
        out = (out & ~iopl_mk) | (cur & iopl_mk);
        uint32 iopl = (uint32)((cur >> 12) & 3u);
        if (cpl > iopl)
            out = (out & ~FL_IF) | (cur & FL_IF);
    }
    return out;
}

/* Load CS/SS descriptor cache entry from GDT/LDT (P1-4) */
static t_bool lm_load_cs_cache (X86_CPU_CTX *ctx, uint16 sel, X86_SEG_CACHE *out_c)
{
    uint16 idx = sel & 0xFFF8u;
    if (idx == 0u)
        return FALSE;
    t_bool ti = (sel & 4u) != 0u;
    t_uint64 tbl_base = ti ? ctx->ldtr_c.base64 : ctx->gdtr.base64;
    uint16 tbl_lim = ti ? (uint16)ctx->ldtr_c.limit : ctx->gdtr.limit;
    if ((uint32)idx + 7u > (uint32)tbl_lim)
        return FALSE;
    uint8 d[8];
    if (!x86_lm_rd_mem (ctx, tbl_base + idx, d, 8u, FALSE))
        return FALSE;
    out_c->access = d[5];
    out_c->l = (d[6] & 0x20u) != 0u;
    out_c->db32 = (d[6] & 0x40u) != 0u;
    out_c->gran = (d[6] & 0x80u) != 0u;
    out_c->base = 0u;
    out_c->base64 = 0ULL;
    out_c->limit = 0xFFFFFFFFu;
    return (d[5] & 0x80u) != 0u; /* Present */
}

static void lm_load_ss_cache (X86_CPU_CTX *ctx, uint16 sel)
{
    ctx->seg[SEG_SS] = sel;
    uint16 idx = sel & 0xFFF8u;
    if (idx == 0u) {
        ctx->segc[SEG_SS].access = (uint8)(((sel & 3u) << 5) | 0x92u);
        ctx->segc[SEG_SS].db32 = FALSE;
        ctx->segc[SEG_SS].base = 0u;
        ctx->segc[SEG_SS].base64 = 0ULL;
        return;
    }
    t_bool ti = (sel & 4u) != 0u;
    t_uint64 tbl_base = ti ? ctx->ldtr_c.base64 : ctx->gdtr.base64;
    uint16 tbl_lim = ti ? (uint16)ctx->ldtr_c.limit : ctx->gdtr.limit;
    if ((uint32)idx + 7u <= (uint32)tbl_lim) {
        uint8 d[8];
        if (x86_lm_rd_mem (ctx, tbl_base + idx, d, 8u, FALSE)) {
            ctx->segc[SEG_SS].access = d[5];
            ctx->segc[SEG_SS].db32 = (d[6] & 0x40u) != 0u;
            ctx->segc[SEG_SS].l = FALSE;
            ctx->segc[SEG_SS].base = 0u;
            ctx->segc[SEG_SS].base64 = 0ULL;
        }
    }
}

/* Load 16-byte system descriptor (TSS / LDT) in Long Mode (P0-3 / P0-6) */
static t_bool lm_load_sys_desc (X86_CPU_CTX *ctx, uint16 sel, t_bool is_tr)
{
    uint16 idx = sel & 0xFFF8u;
    if (idx == 0u) {
        if (is_tr) return FALSE;
        ctx->ldtr = 0u;
        memset (&ctx->ldtr_c, 0, sizeof (ctx->ldtr_c));
        return TRUE;
    }
    if ((uint32)idx + 15u > (uint32)ctx->gdtr.limit) {
        x86_lm_raise_fault (ctx, 13u, idx);
        return FALSE;
    }
    uint8 d[16];
    if (!x86_lm_rd_mem (ctx, ctx->gdtr.base64 + idx, d, 16u, FALSE))
        return FALSE;
    if (!(d[5] & 0x80u)) {
        x86_lm_raise_fault (ctx, 11u, idx);
        return FALSE;
    }
    uint32 lo_lim = (uint32)d[0] | ((uint32)d[1] << 8) | ((uint32)(d[6] & 0x0Fu) << 16);
    if (d[6] & 0x80u) lo_lim = (lo_lim << 12) | 0xFFFu;
    uint32 b_lo = (uint32)d[2] | ((uint32)d[3] << 8) | ((uint32)d[4] << 16) | ((uint32)d[7] << 24);
    uint32 b_hi = 0;
    memcpy (&b_hi, d + 8, 4);
    t_uint64 b64 = (t_uint64)b_lo | ((t_uint64)b_hi << 32);
    if (is_tr) {
        ctx->tr = sel;
        ctx->tr_c.base = b_lo;
        ctx->tr_c.base64 = b64;
        ctx->tr_c.limit = lo_lim;
        ctx->tr_c.access = (uint8)(d[5] | 0x02u); /* mark busy */
        d[5] |= 0x02u;
        x86_lm_wr_mem (ctx, ctx->gdtr.base64 + idx + 5u, &d[5], 1u);
    } else {
        ctx->ldtr = sel;
        ctx->ldtr_c.base = b_lo;
        ctx->ldtr_c.base64 = b64;
        ctx->ldtr_c.limit = lo_lim;
        ctx->ldtr_c.access = d[5];
    }
    return TRUE;
}

/* Single authoritative AMD Opteron K8 CPUID table (P0-9) */
void x86_k8_cpuid (X86_CPU_CTX *ctx, uint32 leaf,
                   uint32 *a, uint32 *b, uint32 *c, uint32 *d)
{
    *a = *b = *c = *d = 0u;
    switch (leaf) {
    case 0x00000000u:
        *a = 0x00000001u;
        *b = 0x68747541u; /* "Auth" */
        *d = 0x69746E65u; /* "enti" */
        *c = 0x444D4163u; /* "cAMD" */
        break;
    case 0x00000001u:
        *a = 0x00000F58u; /* AMD Opteron K8 (Family 0Fh, Model 5, Stepping 8) */
        *b = (ctx->apic_id << 24) | 0x00000800u;
        *c = 0x00000000u; /* SSE3=0 (K8 launch honesty: no false SSE3 bit) */
        *d = (1u << 0)  | (1u << 2)  | (1u << 3)  | (1u << 4)  | (1u << 5)  |
             (1u << 6)  | (1u << 7)  | (1u << 8)  | (1u << 9)  | (1u << 12) |
             (1u << 13) | (1u << 14) | (1u << 15) | (1u << 16) | (1u << 23) |
             (1u << 24) | (1u << 25) | (1u << 26); /* CX8, MTRR, PAT, MMX, FXSR, SSE, SSE2 */
        break;
    case 0x80000000u:
        *a = 0x80000008u;
        *b = 0x68747541u; *d = 0x69746E65u; *c = 0x444D4163u;
        break;
    case 0x80000001u:
        *a = 0x00000F58u;
        *c = (1u << 0);   /* LAHF/SAHF */
        *d = (1u << 11) | /* SYSCALL/SYSRET */
             (1u << 20) | /* NX */
             (1u << 23) | /* MMX */
             (1u << 24) | /* FXSR */
             (1u << 29);  /* LM (Long Mode) */
        break;
    case 0x80000002u:
        memcpy (a, "AMD ", 4); memcpy (b, "Opte", 4); memcpy (c, "ron(", 4); memcpy (d, "tm) ", 4);
        break;
    case 0x80000003u:
        memcpy (a, "Proc", 4); memcpy (b, "esso", 4); memcpy (c, "r 24", 4); memcpy (d, "6   ", 4);
        break;
    case 0x80000004u:
        memcpy (a, "    ", 4); memcpy (b, "    ", 4); memcpy (c, "    ", 4); memcpy (d, "    ", 4);
        break;
    case 0x80000008u:
        *a = 0x00003028u; /* 48-bit VA, 40-bit PA */
        break;
    default:
        break;
    }
}

static t_uint64 lm_rdmsr (X86_CPU_CTX *ctx, uint32 msr)
{
    switch (msr) {
    case MSR_IA32_TSC:       return ctx->tsc;
    case MSR_IA32_APIC_BASE: return ctx->msr_apic_base;
    case MSR_IA32_MTRRCAP:   return 0x00000508ULL;
    case MSR_IA32_MTRR_DEF:  return ctx->msr_mtrr_def;
    case MSR_IA32_PAT:       return ctx->msr_pat;
    case MSR_IA32_EFER:      return ctx->efer;
    case MSR_IA32_STAR:      return ctx->msr_star;
    case MSR_IA32_LSTAR:     return ctx->msr_lstar;
    case MSR_IA32_CSTAR:     return ctx->msr_cstar;
    case MSR_IA32_SFMASK:    return ctx->msr_sfmask;
    case MSR_IA32_FS_BASE:   return ctx->msr_fs_base;
    case MSR_IA32_GS_BASE:   return ctx->msr_gs_base;
    case MSR_IA32_KGS_BASE:  return ctx->msr_kgs_base;
    case MSR_K8_SYSCFG:      return ctx->msr_k8_syscfg;
    case MSR_K8_HWCR:        return ctx->msr_k8_hwcr;
    case MSR_K8_TOP_MEM:     return ctx->msr_k8_top_mem ? ctx->msr_k8_top_mem : (t_uint64)x86_sys.mem_size;
    case MSR_K8_TOP_MEM2:    return ctx->msr_k8_top_mem2;
    case MSR_MTRR_FIX64K:    return ctx->msr_mtrr_fix[0];
    case MSR_MTRR_FIX16K_80: return ctx->msr_mtrr_fix[1];
    case MSR_MTRR_FIX16K_A0: return ctx->msr_mtrr_fix[2];
    default:
        if (msr >= 0x200u && msr <= 0x20Fu) {
            uint32 i = (msr - 0x200u) >> 1;
            return (msr & 1u) ? ctx->msr_mtrr_physmask[i] : ctx->msr_mtrr_physbase[i];
        }
        if (msr >= MSR_MTRR_FIX4K_C0 && msr <= MSR_MTRR_FIX4K_F8)
            return ctx->msr_mtrr_fix[3u + (msr - MSR_MTRR_FIX4K_C0)];
        return 0ULL;
    }
}

static void lm_wrmsr (X86_CPU_CTX *ctx, uint32 msr, t_uint64 val)
{
    switch (msr) {
    case MSR_IA32_APIC_BASE: ctx->msr_apic_base = val; break;
    case MSR_IA32_MTRR_DEF:  ctx->msr_mtrr_def = val; break;
    case MSR_IA32_PAT:       ctx->msr_pat = val; break;
    case MSR_IA32_EFER:
        ctx->efer = (ctx->efer & EFER_LMA) | (val & (EFER_SCE | EFER_LME | EFER_NXE));
        x86_lm_update_lma (ctx);
        break;
    case MSR_IA32_STAR:      ctx->msr_star = val; break;
    case MSR_IA32_LSTAR:     ctx->msr_lstar = val; break;
    case MSR_IA32_CSTAR:     ctx->msr_cstar = val; break;
    case MSR_IA32_SFMASK:    ctx->msr_sfmask = val; break;
    case MSR_IA32_FS_BASE:   ctx->msr_fs_base = val; break;
    case MSR_IA32_GS_BASE:   ctx->msr_gs_base = val; break;
    case MSR_IA32_KGS_BASE:  ctx->msr_kgs_base = val; break;
    case MSR_K8_SYSCFG:      ctx->msr_k8_syscfg = val; break;
    case MSR_K8_HWCR:        ctx->msr_k8_hwcr = val; break;
    case MSR_K8_TOP_MEM:     ctx->msr_k8_top_mem = val; break;
    case MSR_K8_TOP_MEM2:    ctx->msr_k8_top_mem2 = val; break;
    case MSR_MTRR_FIX64K:    ctx->msr_mtrr_fix[0] = val; break;
    case MSR_MTRR_FIX16K_80: ctx->msr_mtrr_fix[1] = val; break;
    case MSR_MTRR_FIX16K_A0: ctx->msr_mtrr_fix[2] = val; break;
    default:
        if (msr >= 0x200u && msr <= 0x20Fu) {
            uint32 i = (msr - 0x200u) >> 1;
            if (msr & 1u) ctx->msr_mtrr_physmask[i] = val;
            else          ctx->msr_mtrr_physbase[i] = val;
        } else if (msr >= MSR_MTRR_FIX4K_C0 && msr <= MSR_MTRR_FIX4K_F8) {
            ctx->msr_mtrr_fix[3u + (msr - MSR_MTRR_FIX4K_C0)] = val;
        }
        break;
    }
}

/*
 * Full 64-bit Interrupt / Exception Delivery [AMD64-APM] Vol. 2 §8.9
 * Handles high-half IDT, P/DPL checks, IST 1..7, TSS.RSP0 stack switch,
 * 16-byte stack alignment, CS descriptor reload, #DF & triple-fault reset.
 */
static void lm_deliver_exception (X86_CPU_CTX *ctx, uint32 vec, uint32 err,
                                  t_bool has_err, t_bool is_sw)
{
    ctx->halted = FALSE;
    ctx->lm_intr_depth++;
    if (ctx->lm_intr_depth >= 3u) {
        /* Triple fault -> reset platform */
        ctx->lm_intr_depth = 0u;
        x86_request_reset ();
        return;
    }

    t_uint64 gate_va = ctx->idtr.base64 + (t_uint64)vec * 16ULL;
    if ((t_uint64)vec * 16u + 15u > (t_uint64)ctx->idtr.limit) {
        if (vec == 8u) {
            ctx->lm_intr_depth = 0u;
            x86_request_reset ();
            return;
        }
        lm_deliver_exception (ctx, 8u, 0u, TRUE, FALSE);
        return;
    }

    uint8 g[16];
    t_uint64 saved_rip = ctx->rip;
    t_uint64 saved_rsp = ctx->r64[REG_SP];
    t_uint64 saved_rfl = ctx->rflags;
    uint16 saved_cs = ctx->seg[SEG_CS];
    uint16 saved_ss = ctx->seg[SEG_SS];
    uint32 old_cpl = ctx->seg[SEG_CS] & 3u;

    ctx->lm_faulted = FALSE;
    if (!x86_lm_rd_mem (ctx, gate_va, g, 16u, FALSE)) {
        if (vec == 8u) {
            ctx->lm_intr_depth = 0u;
            x86_request_reset ();
            return;
        }
        lm_deliver_exception (ctx, 8u, 0u, TRUE, FALSE);
        return;
    }

    uint8 gate_type = g[5] & 0x0Fu;
    uint8 gate_dpl  = (g[5] >> 5) & 3u;
    if (is_sw && gate_dpl < old_cpl) {
        ctx->lm_intr_depth--;
        lm_deliver_exception (ctx, 13u, (vec << 3) | 2u, TRUE, FALSE);
        return;
    }
    if (!(g[5] & 0x80u)) { /* Not present */
        ctx->lm_intr_depth--;
        lm_deliver_exception (ctx, 11u, (vec << 3) | 2u, TRUE, FALSE);
        return;
    }

    uint16 lo = 0, sel = 0, mid = 0; uint32 hi = 0;
    memcpy (&lo,  g + 0, 2);
    memcpy (&sel, g + 2, 2);
    memcpy (&mid, g + 6, 2);
    memcpy (&hi,  g + 8, 4);
    t_uint64 target = (t_uint64)lo | ((t_uint64)mid << 16) | ((t_uint64)hi << 32);

    X86_SEG_CACHE new_cs_c;
    memset (&new_cs_c, 0, sizeof (new_cs_c));
    t_bool have_cs = lm_load_cs_cache (ctx, sel, &new_cs_c);
    uint32 new_cpl = have_cs ? ((new_cs_c.access >> 5) & 3u) : (sel & 3u);

    uint8 ist = g[4] & 7u;
    t_uint64 new_rsp = saved_rsp;
    uint16 new_ss = saved_ss;
    if (ist != 0u && ctx->tr_c.base64 != 0ULL) {
        t_uint64 ist_addr = ctx->tr_c.base64 + 0x24ULL + (t_uint64)(ist - 1u) * 8ULL;
        if (!x86_lm_rd_mem (ctx, ist_addr, &new_rsp, 8u, FALSE)) {
            if (vec == 8u) { ctx->lm_intr_depth = 0u; x86_request_reset (); return; }
            lm_deliver_exception (ctx, 8u, 0u, TRUE, FALSE);
            return;
        }
        new_ss = (uint16)new_cpl;
    } else if (new_cpl < old_cpl && ctx->tr_c.base64 != 0ULL) {
        t_uint64 rsp0_addr = ctx->tr_c.base64 + 4ULL + (t_uint64)new_cpl * 8ULL;
        if (!x86_lm_rd_mem (ctx, rsp0_addr, &new_rsp, 8u, FALSE)) {
            if (vec == 8u) { ctx->lm_intr_depth = 0u; x86_request_reset (); return; }
            lm_deliver_exception (ctx, 8u, 0u, TRUE, FALSE);
            return;
        }
        new_ss = (uint16)new_cpl;
    }

    /* Architectural 16-byte stack alignment before pushing 64-bit frame */
    new_rsp &= ~0xFULL;
    ctx->r64[REG_SP] = new_rsp;
    ctx->seg[SEG_CS] = (uint16)((sel & 0xFFFCu) | new_cpl);
    if (have_cs)
        ctx->segc[SEG_CS] = new_cs_c;
    else {
        ctx->segc[SEG_CS].l = TRUE;
        ctx->segc[SEG_CS].db32 = FALSE;
        ctx->segc[SEG_CS].access = (uint8)(0x9Au | (new_cpl << 5));
    }
    lm_load_ss_cache (ctx, new_ss);

    t_bool ok = TRUE;
    ok = ok && lm_push64 (ctx, saved_ss);
    ok = ok && lm_push64 (ctx, saved_rsp);
    ok = ok && lm_push64 (ctx, saved_rfl);
    ok = ok && lm_push64 (ctx, saved_cs);
    ok = ok && lm_push64 (ctx, saved_rip);
    if (has_err)
        ok = ok && lm_push64 (ctx, (t_uint64)err);
    if (!ok) {
        if (vec == 8u) {
            ctx->lm_intr_depth = 0u;
            x86_request_reset ();
            return;
        }
        lm_deliver_exception (ctx, 8u, 0u, TRUE, FALSE);
        return;
    }

    ctx->rip = target;
    ctx->rflags &= ~(FL_TF | FL_NT | FL_RF | FL_VM | (1ULL << 18)); /* FL_AC */
    if (gate_type == 0x0Eu) /* Interrupt gate clears IF */
        ctx->rflags &= ~FL_IF;
    ctx->lm_intr_depth = 0u;
    ctx->eip = (uint32)(ctx->rip & 0xFFFFFFFFULL);
    ctx->eflags = (uint32)(ctx->rflags & FL_MASK);
}

void x86_lm_deliver_irq (X86_CPU_CTX *ctx, uint8 vec)
{
    ctx->lm_intr_depth = 0u;
    lm_deliver_exception (ctx, vec, 0u, FALSE, FALSE);
}

/* Minimal-complete Long Mode x87 handler (FNINIT/FNSTCW/FLDCW/FNSTSW/FNCLEX/FWAIT) */
t_bool x86_lm_exec_x87 (X86_CPU_CTX *ctx, uint8 op, uint8 rex,
                        t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8))
{
    if (ctx->cr0 & (CR0_EM | CR0_TS)) {
        x86_lm_raise_fault (ctx, 7u, 0u); /* #NM(7) */
        return TRUE;
    }
    uint8 modrm = lm_fetch8 (ctx);
    if (ctx->lm_faulted)
        return TRUE;
    uint32 mod = (modrm >> 6) & 3u;
    uint32 sub = (modrm >> 3) & 7u;
    t_uint64 ea = 0;
    if (mod != 3u) {
        ea = read_ea (ctx, modrm, rex);
        if (ctx->lm_faulted) return TRUE;
    }
    switch (op) {
    case 0xD9:
        if (mod != 3u) {
            if (sub == 5u) { /* FLDCW m16 */
                uint16 cw = 0;
                if (x86_lm_rd_mem (ctx, ea, &cw, 2u, FALSE))
                    ctx->fpu.fcw = cw;
            } else if (sub == 7u) { /* FNSTCW m16 */
                x86_lm_wr_mem (ctx, ea, &ctx->fpu.fcw, 2u);
            }
        }
        break;
    case 0xDB:
        if (modrm == 0xE3u) { /* FNINIT */
            ctx->fpu.fcw = 0x037Fu;
            ctx->fpu.fsw = 0u;
            ctx->fpu.ftw = 0xFFFFu;
            ctx->fpu.top = 0;
        } else if (modrm == 0xE2u) { /* FNCLEX */
            ctx->fpu.fsw &= 0x7F00u;
        }
        break;
    case 0xDD:
        if (mod != 3u && sub == 7u) { /* FNSTSW m16 */
            uint16 sw = (uint16)((ctx->fpu.fsw & ~0x3800u) | ((ctx->fpu.top & 7) << 11));
            x86_lm_wr_mem (ctx, ea, &sw, 2u);
        }
        break;
    case 0xDF:
        if (modrm == 0xE0u) { /* FNSTSW AX */
            uint16 sw = (uint16)((ctx->fpu.fsw & ~0x3800u) | ((ctx->fpu.top & 7) << 11));
            lm_set_gpr (ctx, REG_AX, 2u, sw, 0u);
        }
        break;
    default:
        break;
    }
    return TRUE;
}

static t_uint64 lm_shift_op (X86_CPU_CTX *ctx, uint32 sub, t_uint64 v, uint32 cnt, uint32 sz)
{
    uint32 bits = sz * 8u;
    t_uint64 mk = lm_mask_sz (sz);
    t_uint64 sbit = 1ULL << (bits - 1u);
    cnt &= (sz == 8u) ? 63u : 31u;
    if (cnt == 0u) return v & mk;
    v &= mk;
    t_bool cf = (ctx->rflags & FL_CF) != 0ULL;
    t_uint64 r = v;
    switch (sub & 7u) {
    case 4: case 6: /* SHL/SAL */
        cf = (cnt <= bits) && (((v << (cnt - 1u)) & sbit) != 0ULL);
        r = (cnt >= bits) ? 0ULL : ((v << cnt) & mk);
        break;
    case 5: /* SHR */
        cf = (cnt <= bits) && (((v >> (cnt - 1u)) & 1ULL) != 0ULL);
        r = (cnt >= bits) ? 0ULL : (v >> cnt);
        break;
    case 7: /* SAR */ {
        t_int64 sv = lm_sext_sz (v, sz);
        cf = (cnt <= bits) && (((sv >> (cnt - 1u)) & 1LL) != 0LL);
        r = (cnt >= bits) ? ((sv < 0) ? mk : 0ULL) : ((t_uint64)(sv >> cnt) & mk);
        break;
    }
    case 0: /* ROL */ {
        uint32 c = cnt % bits;
        r = c ? (((v << c) | (v >> (bits - c))) & mk) : v;
        cf = (r & 1ULL) != 0ULL;
        break;
    }
    case 1: /* ROR */ {
        uint32 c = cnt % bits;
        r = c ? (((v >> c) | (v << (bits - c))) & mk) : v;
        cf = (r & sbit) != 0ULL;
        break;
    }
    case 2: /* RCL (P1-11) */ {
        uint32 c = cnt % (bits + 1u);
        for (uint32 i = 0; i < c; i++) {
            t_bool ncf = (r & sbit) != 0ULL;
            r = ((r << 1) | (cf ? 1ULL : 0ULL)) & mk;
            cf = ncf;
        }
        break;
    }
    case 3: /* RCR (P1-11) */ {
        uint32 c = cnt % (bits + 1u);
        for (uint32 i = 0; i < c; i++) {
            t_bool ncf = (r & 1ULL) != 0ULL;
            r = ((r >> 1) | (cf ? sbit : 0ULL)) & mk;
            cf = ncf;
        }
        break;
    }
    }
    t_uint64 nf = (ctx->rflags & ~FL_CF) | (cf ? FL_CF : 0ULL);
    if (cnt == 1u) {
        t_bool of = FALSE;
        if (sub == 4u || sub == 6u || sub == 0u || sub == 2u)
            of = (((r & sbit) != 0ULL) != cf);
        else if (sub == 5u)
            of = (v & sbit) != 0ULL;
        else if (sub == 1u || sub == 3u)
            of = (((r ^ (r << 1)) & sbit) != 0ULL);
        nf = (nf & ~FL_OF) | (of ? FL_OF : 0ULL);
    }
    ctx->rflags = nf;
    if (sub >= 4u)
        lm_set_szp (ctx, r, sz);
    return r;
}

static t_bool lm_exc_has_err (uint32 vec)
{
    return vec == 8u || vec == 10u || vec == 11u || vec == 12u || vec == 13u || vec == 14u || vec == 17u;
}

t_stat x86_lm_step (X86_CPU_CTX *ctx)
{
    ctx->lm_faulted = FALSE;
    ctx->lm_fault_vec = 0;
    ctx->lm_fault_err = 0;
    t_uint64 start_rip = ctx->rip;
    ctx->seg_ovr = -1;
    ctx->rep = 0;

    t_bool pfx66 = FALSE, pfx67 = FALSE;
    uint8 sse_pfx = 0;
    uint8 rex = 0;
    uint8 op = 0;
    t_bool got_op = FALSE;

    /* Prefix scan (max 15 bytes) */
    for (int i = 0; i < 15; i++) {
        op = lm_fetch8 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        if (op == 0x66u) { pfx66 = TRUE; sse_pfx = 0x66u; rex = 0; continue; }
        if (op == 0x67u) { pfx67 = TRUE; rex = 0; continue; }
        if (op == 0xF2u) { ctx->rep = 2; sse_pfx = 0xF2u; rex = 0; continue; }
        if (op == 0xF3u) { ctx->rep = 1; sse_pfx = 0xF3u; rex = 0; continue; }
        if (op == 0xF0u) { rex = 0; continue; }
        if (op == 0x26u) { ctx->seg_ovr = SEG_ES; rex = 0; continue; }
        if (op == 0x2Eu) { ctx->seg_ovr = SEG_CS; rex = 0; continue; }
        if (op == 0x36u) { ctx->seg_ovr = SEG_SS; rex = 0; continue; }
        if (op == 0x3Eu) { ctx->seg_ovr = SEG_DS; rex = 0; continue; }
        if (op == 0x64u) { ctx->seg_ovr = SEG_FS; rex = 0; continue; }
        if (op == 0x65u) { ctx->seg_ovr = SEG_GS; rex = 0; continue; }
        if (op >= 0x40u && op <= 0x4Fu) { rex = op; continue; }
        got_op = TRUE;
        break;
    }
    if (!got_op) {
        x86_lm_raise_fault (ctx, 13u, 0u);
        goto handle_fault;
    }

    ctx->lm_rex = rex;
    t_bool w64 = (rex & 8u) != 0u;
    uint32 sz = w64 ? 8u : (pfx66 ? 2u : 4u);
    uint32 rex_r = (rex & 4u) ? 8u : 0u;
    uint32 rex_b = (rex & 1u) ? 8u : 0u;
    t_bool addr32 = pfx67;
    int32 sov = ctx->seg_ovr;

    /* Jump-table switch dispatch (Perf-3) */
    switch (op) {
    /* ALU r/m, r / r, r/m / acc, imm (0x00..0x3D) */
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D:
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25:
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D:
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35:
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: {
        uint32 alu = (op >> 3) & 7u;
        uint32 dir = op & 7u;
        uint32 osz = (dir == 0u || dir == 2u || dir == 4u) ? 1u : sz;
        if (dir == 0u || dir == 1u) {
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 ea = 0;
            t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            t_uint64 b = lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, osz, rex);
            t_uint64 nf = 0;
            t_uint64 r = lm_alu_calc (ctx->rflags, alu, a, b, osz, &nf);
            if (alu != 7u) {
                if (!lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea))
                    goto handle_fault;
            }
            ctx->rflags = nf; /* commit flags only after store succeeds (P1-3) */
        } else if (dir == 2u || dir == 3u) {
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 b = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, NULL);
            if (ctx->lm_faulted) goto handle_fault;
            uint32 rd = ((modrm >> 3) & 7u) | rex_r;
            t_uint64 r = lm_alu (ctx, alu, lm_get_gpr (ctx, rd, osz, rex), b, osz);
            if (alu != 7u) lm_set_gpr (ctx, rd, osz, r, rex);
        } else {
            t_uint64 imm = (osz == 1u) ? lm_fetch8 (ctx) :
                           (osz == 2u) ? lm_fetch16 (ctx) :
                           (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
            if (ctx->lm_faulted) goto handle_fault;
            t_uint64 r = lm_alu (ctx, alu, lm_get_gpr (ctx, REG_AX, osz, rex), imm, osz);
            if (alu != 7u) lm_set_gpr (ctx, REG_AX, osz, r, rex);
        }
        goto done;
    }

    /* PUSH r64 (50..57) */
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57:
        lm_push64 (ctx, ctx->r64[(op & 7u) | rex_b]);
        goto done;

    /* POP r64 (58..5F) */
    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
        t_uint64 v = lm_pop64 (ctx);
        if (!ctx->lm_faulted)
            ctx->r64[(op & 7u) | rex_b] = v;
        goto done;
    }

    /* MOVSXD r, r/m32 (0x63) */
    case 0x63: {
        uint8 modrm = lm_fetch8 (ctx);
        t_uint64 v = lm_rd_rm (ctx, modrm, 4u, rex, addr32, sov, NULL);
        if (ctx->lm_faulted) goto handle_fault;
        uint32 rd = ((modrm >> 3) & 7u) | rex_r;
        lm_set_gpr (ctx, rd, sz, (t_uint64)(t_int64)(int32)v, rex);
        goto done;
    }

    /* PUSH imm (68 / 6A) */
    case 0x68: case 0x6A: {
        t_uint64 imm = (op == 0x6Au) ? (t_uint64)(t_int64)(int8)lm_fetch8 (ctx)
                                     : (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        lm_push64 (ctx, imm);
        goto done;
    }

    /* IMUL r, r/m, imm (69 / 6B) */
    case 0x69: case 0x6B: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 tail = (op == 0x6Bu) ? 1u : ((sz == 2u) ? 2u : 4u);
        t_uint64 a = lm_rd_rm_tail (ctx, modrm, sz, rex, addr32, sov, tail, NULL);
        if (ctx->lm_faulted) goto handle_fault;
        t_int64 imm = (op == 0x6Bu) ? (t_int64)(int8)lm_fetch8 (ctx)
                                    : ((sz == 2u) ? (t_int64)(int16)lm_fetch16 (ctx)
                                                  : (t_int64)(int32)lm_fetch32 (ctx));
        if (ctx->lm_faulted) goto handle_fault;
        __int128 prod = (__int128)lm_sext_sz (a, sz) * (__int128)imm;
        t_uint64 r = (t_uint64)prod & lm_mask_sz (sz);
        t_bool ov = ((__int128)lm_sext_sz (r, sz) != prod);
        ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
        lm_set_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, r, rex);
        goto done;
    }

    /* INS / OUTS (6C..6F) */
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: {
        uint32 osz = (op == 0x6Cu || op == 0x6Eu) ? 1u : (pfx66 ? 2u : 4u);
        t_int64 step = (ctx->rflags & FL_DF) ? -(t_int64)osz : (t_int64)osz;
        uint16 port = (uint16)(ctx->r64[REG_DX] & 0xFFFFu);
        t_uint64 cnt = ctx->rep ? (addr32 ? (ctx->r64[REG_CX] & 0xFFFFFFFFULL) : ctx->r64[REG_CX]) : 1ULL;
        while (cnt > 0ULL && !ctx->lm_faulted) {
            if (op == 0x6Cu || op == 0x6Du) {
                t_uint64 v = (osz == 1u) ? x86_io_rd8 (port) :
                             (osz == 2u) ? x86_io_rd16 (port) : x86_io_rd32 (port);
                if (!x86_lm_wr_mem (ctx, ctx->r64[REG_DI], &v, osz)) break;
                ctx->r64[REG_DI] += step;
            } else {
                t_uint64 v = 0;
                if (!x86_lm_rd_mem (ctx, ctx->r64[REG_SI] + lm_seg_base (ctx, sov), &v, osz, FALSE)) break;
                if (osz == 1u) x86_io_wr8 (port, (uint8)v);
                else if (osz == 2u) x86_io_wr16 (port, (uint16)v);
                else x86_io_wr32 (port, (uint32)v);
                ctx->r64[REG_SI] += step;
            }
            cnt--;
            if (ctx->rep) ctx->r64[REG_CX] = cnt;
        }
        goto done;
    }

    /* Jcc rel8 (70..7F) */
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        int8 disp = (int8)lm_fetch8 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        if (lm_cond (ctx, op & 0x0Fu))
            ctx->rip += (t_int64)disp;
        goto done;
    }

    /* Group 1 ALU r/m, imm (80, 81, 83) */
    case 0x80: case 0x81: case 0x83: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0x80u) ? 1u : sz;
        uint32 tail = (op == 0x80u || op == 0x83u) ? 1u : ((osz == 2u) ? 2u : 4u);
        t_uint64 ea = 0;
        t_uint64 a = lm_rd_rm_tail (ctx, modrm, osz, rex, addr32, sov, tail, &ea);
        if (ctx->lm_faulted) goto handle_fault;
        t_uint64 imm = (op == 0x80u || op == 0x83u)
                       ? (t_uint64)(t_int64)(int8)lm_fetch8 (ctx)
                       : ((osz == 2u) ? (t_uint64)lm_fetch16 (ctx)
                                      : (t_uint64)(t_int64)(int32)lm_fetch32 (ctx));
        if (ctx->lm_faulted) goto handle_fault;
        uint32 alu = (modrm >> 3) & 7u;
        t_uint64 nf = 0;
        t_uint64 r = lm_alu_calc (ctx->rflags, alu, a, imm, osz, &nf);
        if (alu != 7u) {
            if (!lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea))
                goto handle_fault;
        }
        ctx->rflags = nf;
        goto done;
    }

    /* TEST r/m, r (84, 85) */
    case 0x84: case 0x85: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0x84u) ? 1u : sz;
        t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, NULL);
        if (ctx->lm_faulted) goto handle_fault;
        t_uint64 b = lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, osz, rex);
        lm_alu (ctx, 4u, a, b, osz);
        goto done;
    }

    /* XCHG r/m, r (86, 87) */
    case 0x86: case 0x87: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0x86u) ? 1u : sz;
        t_uint64 ea = 0;
        t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
        if (ctx->lm_faulted) goto handle_fault;
        uint32 rd = ((modrm >> 3) & 7u) | rex_r;
        t_uint64 b = lm_get_gpr (ctx, rd, osz, rex);
        if (!lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, b, TRUE, ea))
            goto handle_fault;
        lm_set_gpr (ctx, rd, osz, a, rex);
        goto done;
    }

    /* MOV r/m, r (88, 89) & MOV r, r/m (8A, 8B) */
    case 0x88: case 0x89: case 0x8A: case 0x8B: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0x88u || op == 0x8Au) ? 1u : sz;
        uint32 reg = ((modrm >> 3) & 7u) | rex_r;
        if (op == 0x88u || op == 0x89u) {
            lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, lm_get_gpr (ctx, reg, osz, rex), FALSE, 0);
        } else {
            t_uint64 v = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) lm_set_gpr (ctx, reg, osz, v, rex);
        }
        goto done;
    }

    /* MOV r/m, sreg (8C) / MOV sreg, r/m (8E) */
    case 0x8C: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 sr = (modrm >> 3) & 7u;
        lm_wr_rm (ctx, modrm, ((modrm >> 6) == 3u) ? sz : 2u, rex, addr32, sov,
                  (t_uint64)ctx->seg[sr % 6u], FALSE, 0);
        goto done;
    }
    case 0x8E: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 sr = (modrm >> 3) & 7u;
        if (sr == SEG_CS || sr >= 6u) {
            x86_lm_raise_fault (ctx, 6u, 0u);
            goto handle_fault;
        }
        t_uint64 v = lm_rd_rm (ctx, modrm, 2u, rex, addr32, sov, NULL);
        if (!ctx->lm_faulted) {
            uint16 sel = (uint16)(v & 0xFFFFu);
            if (sr == SEG_SS) lm_load_ss_cache (ctx, sel);
            else ctx->seg[sr] = sel;
        }
        goto done;
    }

    /* LEA (8D) */
    case 0x8D: {
        uint8 modrm = lm_fetch8 (ctx);
        t_uint64 ea = lm_calc_ea_tail (ctx, modrm, rex, addr32, -1, 0u);
        if (ctx->lm_faulted) goto handle_fault;
        lm_set_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, ea, rex);
        goto done;
    }

    /* POP r/m64 (8F /0) */
    case 0x8F: {
        uint8 modrm = lm_fetch8 (ctx);
        if (((modrm >> 3) & 7u) != 0u) {
            x86_lm_raise_fault (ctx, 6u, 0u);
            goto handle_fault;
        }
        t_uint64 v = lm_pop64 (ctx);
        if (!ctx->lm_faulted)
            lm_wr_rm (ctx, modrm, 8u, rex, addr32, sov, v, FALSE, 0);
        goto done;
    }

    /* NOP / XCHG rax, r (90..97) */
    case 0x90: case 0x91: case 0x92: case 0x93:
    case 0x94: case 0x95: case 0x96: case 0x97:
        if (op == 0x90u && !rex_b)
            goto done;
        {
            uint32 rm = (op & 7u) | rex_b;
            t_uint64 tmp = lm_get_gpr (ctx, REG_AX, sz, rex);
            lm_set_gpr (ctx, REG_AX, sz, lm_get_gpr (ctx, rm, sz, rex), rex);
            lm_set_gpr (ctx, rm, sz, tmp, rex);
            goto done;
        }

    /* CBW/CWDE/CDQE (98), CWD/CDQ/CQO (99) */
    case 0x98:
        if (w64) ctx->r64[REG_AX] = (t_uint64)(t_int64)(int32)ctx->r64[REG_AX];
        else if (pfx66) lm_set_gpr (ctx, REG_AX, 2u, (t_uint64)(t_int64)(int8)ctx->r64[REG_AX], rex);
        else ctx->r64[REG_AX] = (t_uint64)(uint32)(int32)(int16)ctx->r64[REG_AX];
        goto done;
    case 0x99:
        if (w64) ctx->r64[REG_DX] = ((t_int64)ctx->r64[REG_AX] < 0) ? ~0ULL : 0ULL;
        else if (pfx66) lm_set_gpr (ctx, REG_DX, 2u, ((int16)ctx->r64[REG_AX] < 0) ? 0xFFFFULL : 0ULL, rex);
        else ctx->r64[REG_DX] = ((int32)ctx->r64[REG_AX] < 0) ? 0xFFFFFFFFULL : 0ULL;
        goto done;

    /* FWAIT / WAIT (9B) */
    case 0x9B:
        if (ctx->cr0 & (CR0_EM | CR0_TS))
            x86_lm_raise_fault (ctx, 7u, 0u);
        goto done;

    /* PUSHFQ (9C) / POPFQ (9D) */
    case 0x9C: lm_push64 (ctx, ctx->rflags); goto done;
    case 0x9D: {
        t_uint64 v = lm_pop64 (ctx);
        if (!ctx->lm_faulted)
            ctx->rflags = lm_mask_rflags_cpl (ctx->rflags, v, ctx->seg[SEG_CS] & 3u);
        goto done;
    }

    /* SAHF (9E) / LAHF (9F) */
    case 0x9E: {
        uint8 ah = (uint8)((ctx->r64[REG_AX] >> 8) & 0xD5u);
        ctx->rflags = (ctx->rflags & ~0xD5ULL) | ah | 2ULL;
        goto done;
    }
    case 0x9F: {
        uint8 ah = (uint8)((ctx->rflags & 0xD5ULL) | 2ULL);
        ctx->r64[REG_AX] = (ctx->r64[REG_AX] & ~0xFF00ULL) | ((t_uint64)ah << 8);
        goto done;
    }

    /* MOVABS moffs (A0..A3) */
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        t_uint64 addr = addr32 ? (t_uint64)lm_fetch32 (ctx) : lm_fetch64 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        addr += lm_seg_base (ctx, sov);
        uint32 osz = (op == 0xA0u || op == 0xA2u) ? 1u : sz;
        if (op == 0xA0u || op == 0xA1u) {
            t_uint64 v = 0;
            if (x86_lm_rd_mem (ctx, addr, &v, osz, FALSE))
                lm_set_gpr (ctx, REG_AX, osz, v, rex);
        } else {
            t_uint64 v = lm_get_gpr (ctx, REG_AX, osz, rex);
            x86_lm_wr_mem (ctx, addr, &v, osz);
        }
        goto done;
    }

    /* String ops: MOVS/CMPS/STOS/LODS/SCAS (A4..A7, AA..AF) */
    case 0xA4: case 0xA5: case 0xA6: case 0xA7:
    case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF: {
        uint32 osz = (op == 0xA4u || op == 0xA6u || op == 0xAAu || op == 0xACu || op == 0xAEu) ? 1u : sz;
        t_int64 step = (ctx->rflags & FL_DF) ? -(t_int64)osz : (t_int64)osz;
        t_uint64 cnt = ctx->rep ? (addr32 ? (ctx->r64[REG_CX] & 0xFFFFFFFFULL) : ctx->r64[REG_CX]) : 1ULL;
        t_uint64 sbase = lm_seg_base (ctx, sov);
        while (cnt > 0ULL && !ctx->lm_faulted) {
            t_uint64 si = addr32 ? (ctx->r64[REG_SI] & 0xFFFFFFFFULL) : ctx->r64[REG_SI];
            t_uint64 di = addr32 ? (ctx->r64[REG_DI] & 0xFFFFFFFFULL) : ctx->r64[REG_DI];
            if (op == 0xA4u || op == 0xA5u) {
                t_uint64 v = 0;
                if (!x86_lm_rd_mem (ctx, si + sbase, &v, osz, FALSE)) break;
                if (!x86_lm_wr_mem (ctx, di, &v, osz)) break;
                ctx->r64[REG_SI] = addr32 ? ((si + step) & 0xFFFFFFFFULL) : (si + step);
                ctx->r64[REG_DI] = addr32 ? ((di + step) & 0xFFFFFFFFULL) : (di + step);
            } else if (op == 0xA6u || op == 0xA7u) {
                t_uint64 a = 0, b = 0;
                if (!x86_lm_rd_mem (ctx, si + sbase, &a, osz, FALSE)) break;
                if (!x86_lm_rd_mem (ctx, di, &b, osz, FALSE)) break;
                lm_alu (ctx, 7u, a, b, osz);
                ctx->r64[REG_SI] = addr32 ? ((si + step) & 0xFFFFFFFFULL) : (si + step);
                ctx->r64[REG_DI] = addr32 ? ((di + step) & 0xFFFFFFFFULL) : (di + step);
                cnt--;
                if (ctx->rep) ctx->r64[REG_CX] = cnt;
                if (ctx->rep == 1 && !(ctx->rflags & FL_ZF)) break; /* REPE */
                if (ctx->rep == 2 &&  (ctx->rflags & FL_ZF)) break; /* REPNE */
                continue;
            } else if (op == 0xAAu || op == 0xABu) {
                t_uint64 v = lm_get_gpr (ctx, REG_AX, osz, rex);
                if (!x86_lm_wr_mem (ctx, di, &v, osz)) break;
                ctx->r64[REG_DI] = addr32 ? ((di + step) & 0xFFFFFFFFULL) : (di + step);
            } else if (op == 0xACu || op == 0xADu) {
                t_uint64 v = 0;
                if (!x86_lm_rd_mem (ctx, si + sbase, &v, osz, FALSE)) break;
                lm_set_gpr (ctx, REG_AX, osz, v, rex);
                ctx->r64[REG_SI] = addr32 ? ((si + step) & 0xFFFFFFFFULL) : (si + step);
            } else { /* SCAS (AE/AF) */
                t_uint64 b = 0;
                if (!x86_lm_rd_mem (ctx, di, &b, osz, FALSE)) break;
                lm_alu (ctx, 7u, lm_get_gpr (ctx, REG_AX, osz, rex), b, osz);
                ctx->r64[REG_DI] = addr32 ? ((di + step) & 0xFFFFFFFFULL) : (di + step);
                cnt--;
                if (ctx->rep) ctx->r64[REG_CX] = cnt;
                if (ctx->rep == 1 && !(ctx->rflags & FL_ZF)) break; /* REPE */
                if (ctx->rep == 2 &&  (ctx->rflags & FL_ZF)) break; /* REPNE */
                continue;
            }
            cnt--;
            if (ctx->rep) ctx->r64[REG_CX] = cnt;
        }
        goto done;
    }

    /* TEST acc, imm (A8, A9) */
    case 0xA8: case 0xA9: {
        uint32 osz = (op == 0xA8u) ? 1u : sz;
        t_uint64 imm = (osz == 1u) ? lm_fetch8 (ctx) :
                       (osz == 2u) ? lm_fetch16 (ctx) :
                       (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
        lm_alu (ctx, 4u, lm_get_gpr (ctx, REG_AX, osz, rex), imm, osz);
        goto done;
    }

    /* MOV r8, imm8 (B0..B7) */
    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        lm_set_gpr (ctx, (op & 7u) | rex_b, 1u, lm_fetch8 (ctx), rex);
        goto done;

    /* MOV r, imm (B8..BF, incl. REX.W imm64) */
    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF: {
        t_uint64 imm = (sz == 8u) ? lm_fetch64 (ctx) :
                       (sz == 2u) ? lm_fetch16 (ctx) : lm_fetch32 (ctx);
        lm_set_gpr (ctx, (op & 7u) | rex_b, sz, imm, rex);
        goto done;
    }

    /* Shifts C0/C1/D0/D1/D2/D3 */
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0xC0u || op == 0xD0u || op == 0xD2u) ? 1u : sz;
        uint32 tail = (op == 0xC0u || op == 0xC1u) ? 1u : 0u;
        t_uint64 ea = 0;
        t_uint64 v = lm_rd_rm_tail (ctx, modrm, osz, rex, addr32, sov, tail, &ea);
        if (ctx->lm_faulted) goto handle_fault;
        uint32 cnt = (op == 0xC0u || op == 0xC1u) ? lm_fetch8 (ctx) :
                     (op == 0xD0u || op == 0xD1u) ? 1u : (uint32)(ctx->r64[REG_CX] & 63ULL);
        t_uint64 r = lm_shift_op (ctx, (modrm >> 3) & 7u, v, cnt, osz);
        lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea);
        goto done;
    }

    /* RET (C2, C3) */
    case 0xC2: case 0xC3: {
        uint16 adj = (op == 0xC2u) ? lm_fetch16 (ctx) : 0u;
        t_uint64 ret = lm_pop64 (ctx);
        if (!ctx->lm_faulted) {
            if (!lm_is_canonical (ret)) {
                x86_lm_raise_fault (ctx, 13u, 0u);
                goto handle_fault;
            }
            ctx->r64[REG_SP] += adj;
            ctx->rip = ret;
        }
        goto done;
    }

    /* MOV r/m, imm (C6, C7) */
    case 0xC6: case 0xC7: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0xC6u) ? 1u : sz;
        uint32 tail = (osz == 1u) ? 1u : ((osz == 2u) ? 2u : 4u);
        t_uint64 ea = 0;
        if ((modrm >> 6) != 3u)
            ea = lm_calc_ea_tail (ctx, modrm, rex, addr32, sov, tail);
        if (ctx->lm_faulted) goto handle_fault;
        t_uint64 imm = (osz == 1u) ? lm_fetch8 (ctx) :
                       (osz == 2u) ? lm_fetch16 (ctx) :
                       (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, imm, TRUE, ea);
        goto done;
    }

    /* LEAVE (C9): commit RSP/RBP only after memory read succeeds (P0-4) */
    case 0xC9: {
        t_uint64 v = 0;
        t_uint64 nsp = ctx->r64[REG_BP];
        if (!x86_lm_rd_mem_ex (ctx, nsp, &v, 8u, FALSE, TRUE))
            goto handle_fault;
        ctx->r64[REG_SP] = nsp + 8ULL;
        ctx->r64[REG_BP] = v;
        goto done;
    }

    /* INT3 (CC) / INT n (CD) */
    case 0xCC:
        lm_deliver_exception (ctx, 3u, 0u, FALSE, TRUE);
        goto done;
    case 0xCD: {
        uint8 vec = lm_fetch8 (ctx);
        lm_deliver_exception (ctx, vec, 0u, FALSE, TRUE);
        goto done;
    }

    /* IRETQ (CF) */
    case 0xCF: {
        t_uint64 saved_rsp = ctx->r64[REG_SP];
        t_uint64 rip = lm_pop64 (ctx);
        t_uint64 cs  = lm_pop64 (ctx);
        t_uint64 rfl = lm_pop64 (ctx);
        t_uint64 rsp = lm_pop64 (ctx);
        t_uint64 ss  = lm_pop64 (ctx);
        if (ctx->lm_faulted) {
            ctx->r64[REG_SP] = saved_rsp;
            goto handle_fault;
        }
        uint32 old_cpl = ctx->seg[SEG_CS] & 3u;
        X86_SEG_CACHE new_cs_c;
        memset (&new_cs_c, 0, sizeof (new_cs_c));
        t_bool have_cs = lm_load_cs_cache (ctx, (uint16)cs, &new_cs_c);
        ctx->rip = rip;
        ctx->seg[SEG_CS] = (uint16)cs;
        if (have_cs)
            ctx->segc[SEG_CS] = new_cs_c;
        ctx->rflags = lm_mask_rflags_cpl (ctx->rflags, rfl, old_cpl);
        ctx->r64[REG_SP] = rsp;
        lm_load_ss_cache (ctx, (uint16)ss);
        goto done;
    }

    /* x87 escape opcodes (D8..DF) */
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        x86_lm_exec_x87 (ctx, op, rex, lm_calc_ea_default);
        goto done;

    /* LOOPNE / LOOPE / LOOP / JRCXZ (E0..E3) */
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        int8 disp = (int8)lm_fetch8 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        if (op == 0xE3u) {
            t_uint64 c = addr32 ? (ctx->r64[REG_CX] & 0xFFFFFFFFULL) : ctx->r64[REG_CX];
            if (c == 0ULL) ctx->rip += (t_int64)disp;
        } else {
            t_uint64 c = addr32 ? ((ctx->r64[REG_CX] - 1ULL) & 0xFFFFFFFFULL)
                                : (ctx->r64[REG_CX] - 1ULL);
            ctx->r64[REG_CX] = c;
            t_bool zf = (ctx->rflags & FL_ZF) != 0ULL;
            t_bool take = (c != 0ULL) &&
                          ((op == 0xE2u) || (op == 0xE1u && zf) || (op == 0xE0u && !zf));
            if (take) ctx->rip += (t_int64)disp;
        }
        goto done;
    }

    /* IN / OUT (E4..E7, EC..EF) */
    case 0xE4: case 0xE5: case 0xEC: case 0xED: {
        uint16 port = (op == 0xE4u || op == 0xE5u) ? lm_fetch8 (ctx)
                                                   : (uint16)(ctx->r64[REG_DX] & 0xFFFFu);
        uint32 osz = (op == 0xE4u || op == 0xECu) ? 1u : (pfx66 ? 2u : 4u);
        t_uint64 v = (osz == 1u) ? x86_io_rd8 (port) :
                     (osz == 2u) ? x86_io_rd16 (port) : x86_io_rd32 (port);
        lm_set_gpr (ctx, REG_AX, osz, v, 0);
        goto done;
    }
    case 0xE6: case 0xE7: case 0xEE: case 0xEF: {
        uint16 port = (op == 0xE6u || op == 0xE7u) ? lm_fetch8 (ctx)
                                                   : (uint16)(ctx->r64[REG_DX] & 0xFFFFu);
        uint32 osz = (op == 0xE6u || op == 0xEEu) ? 1u : (pfx66 ? 2u : 4u);
        t_uint64 v = lm_get_gpr (ctx, REG_AX, osz, 0);
        if (osz == 1u) x86_io_wr8 (port, (uint8)v);
        else if (osz == 2u) x86_io_wr16 (port, (uint16)v);
        else x86_io_wr32 (port, (uint32)v);
        if (x86_acpi_poweroff_requested ()) {
            ctx->tsc++;
            ctx->eip = (uint32)(ctx->rip & 0xFFFFFFFFULL);
            ctx->eflags = (uint32)(ctx->rflags & FL_MASK);
            x86_acpi_clear_poweroff ();
            return STOP_POWEROFF;
        }
        goto done;
    }

    /* CALL rel32 (E8), JMP rel32 (E9), JMP rel8 (EB) */
    case 0xE8: {
        int32 disp = (int32)lm_fetch32 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        if (lm_push64 (ctx, ctx->rip))
            ctx->rip += (t_int64)disp;
        goto done;
    }
    case 0xE9: {
        int32 disp = (int32)lm_fetch32 (ctx);
        if (!ctx->lm_faulted) ctx->rip += (t_int64)disp;
        goto done;
    }
    case 0xEB: {
        int8 disp = (int8)lm_fetch8 (ctx);
        if (!ctx->lm_faulted) ctx->rip += (t_int64)disp;
        goto done;
    }

    /* Flag ops & HLT */
    case 0xF4:
        ctx->halted = TRUE;
        ctx->tsc++;
        ctx->eip = (uint32)(ctx->rip & 0xFFFFFFFFULL);
        ctx->eflags = (uint32)(ctx->rflags & FL_MASK);
        return STOP_HALT;
    case 0xF5: ctx->rflags ^= FL_CF; goto done;
    case 0xF8: ctx->rflags &= ~FL_CF; goto done;
    case 0xF9: ctx->rflags |= FL_CF; goto done;
    case 0xFA: ctx->rflags &= ~FL_IF; goto done;
    case 0xFB: ctx->rflags |= FL_IF; goto done;
    case 0xFC: ctx->rflags &= ~FL_DF; goto done;
    case 0xFD: ctx->rflags |= FL_DF; goto done;

    /* Group 3: F6/F7 (TEST/NOT/NEG/MUL/IMUL/DIV/IDIV) */
    case 0xF6: case 0xF7: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0xF6u) ? 1u : sz;
        uint32 sub = (modrm >> 3) & 7u;
        uint32 tail = (sub <= 1u) ? ((osz == 1u) ? 1u : ((osz == 2u) ? 2u : 4u)) : 0u;
        t_uint64 ea = 0;
        t_uint64 a = lm_rd_rm_tail (ctx, modrm, osz, rex, addr32, sov, tail, &ea);
        if (ctx->lm_faulted) goto handle_fault;
        switch (sub) {
        case 0: case 1: {
            t_uint64 imm = (osz == 1u) ? lm_fetch8 (ctx) :
                           (osz == 2u) ? lm_fetch16 (ctx) :
                           (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
            lm_alu (ctx, 4u, a, imm, osz);
            break;
        }
        case 2: /* NOT */
            lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, (~a) & lm_mask_sz (osz), TRUE, ea);
            break;
        case 3: { /* NEG */
            t_uint64 nf = 0;
            t_uint64 r = lm_alu_calc (ctx->rflags, 5u, 0ULL, a, osz, &nf);
            if (!lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea))
                goto handle_fault;
            ctx->rflags = nf;
            break;
        }
        case 4: /* MUL (P1-2: 8-bit writes AX, sets CF/OF) */
            if (osz == 1u) {
                uint16 prod = (uint16)((uint8)ctx->r64[REG_AX] * (uint8)a);
                lm_set_gpr (ctx, REG_AX, 2u, prod, 0u);
                t_bool ov = (prod >> 8) != 0u;
                ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
            } else if (osz == 8u) {
                unsigned __int128 prod = (unsigned __int128)ctx->r64[REG_AX] * (unsigned __int128)a;
                ctx->r64[REG_AX] = (t_uint64)prod;
                ctx->r64[REG_DX] = (t_uint64)(prod >> 64);
                t_bool ov = (ctx->r64[REG_DX] != 0ULL);
                ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
            } else {
                t_uint64 prod = lm_get_gpr (ctx, REG_AX, osz, rex) * a;
                t_uint64 hi = prod >> (osz * 8u);
                lm_set_gpr (ctx, REG_AX, osz, prod, rex);
                lm_set_gpr (ctx, REG_DX, osz, hi, rex);
                t_bool ov = (hi != 0ULL);
                ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
            }
            break;
        case 5: /* IMUL (P1-2: 8-bit writes AX, sets CF/OF) */
            if (osz == 1u) {
                int16 prod = (int16)((int8)(uint8)ctx->r64[REG_AX] * (int8)(uint8)a);
                lm_set_gpr (ctx, REG_AX, 2u, (uint16)prod, 0u);
                t_bool ov = ((int16)(int8)(uint8)prod != prod);
                ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
            } else if (osz == 8u) {
                __int128 prod = (__int128)(t_int64)ctx->r64[REG_AX] * (__int128)(t_int64)a;
                ctx->r64[REG_AX] = (t_uint64)prod;
                ctx->r64[REG_DX] = (t_uint64)(prod >> 64);
                t_bool ov = ((__int128)(t_int64)ctx->r64[REG_AX] != prod);
                ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
            } else {
                t_int64 prod = lm_sext_sz (lm_get_gpr (ctx, REG_AX, osz, rex), osz) * lm_sext_sz (a, osz);
                lm_set_gpr (ctx, REG_AX, osz, (t_uint64)prod, rex);
                lm_set_gpr (ctx, REG_DX, osz, ((t_uint64)prod) >> (osz * 8u), rex);
                t_bool ov = (lm_sext_sz ((t_uint64)prod, osz) != prod);
                ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
            }
            break;
        case 6: /* DIV (P0-6) */
            if (a == 0ULL) { x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault; }
            if (osz == 1u) {
                uint16 num = (uint16)(ctx->r64[REG_AX] & 0xFFFFu);
                uint16 q = num / (uint16)a;
                uint16 r = num % (uint16)a;
                if (q > 0xFFu) { x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault; }
                lm_set_gpr (ctx, REG_AX, 2u, (uint16)(q | (r << 8)), 0u);
            } else if (osz == 8u) {
                unsigned __int128 num = ((unsigned __int128)ctx->r64[REG_DX] << 64) | ctx->r64[REG_AX];
                unsigned __int128 q = num / a;
                unsigned __int128 r = num % a;
                if ((q >> 64) != 0) { x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault; }
                ctx->r64[REG_AX] = (t_uint64)q;
                ctx->r64[REG_DX] = (t_uint64)r;
            } else {
                uint32 bits = osz * 8u;
                t_uint64 num = (lm_get_gpr (ctx, REG_DX, osz, rex) << bits) | lm_get_gpr (ctx, REG_AX, osz, rex);
                t_uint64 q = num / a;
                t_uint64 r = num % a;
                if (q > lm_mask_sz (osz)) { x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault; }
                lm_set_gpr (ctx, REG_AX, osz, q, rex);
                lm_set_gpr (ctx, REG_DX, osz, r, rex);
            }
            break;
        case 7: /* IDIV (P0-6) */
            if (a == 0ULL) { x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault; }
            if (osz == 1u) {
                int16 num = (int16)(ctx->r64[REG_AX] & 0xFFFFu);
                int16 den = (int16)(int8)(uint8)a;
                if (num == -32768 && den == -1) { x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault; }
                int16 q = num / den;
                int16 r = num % den;
                if (q < -128 || q > 127) { x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault; }
                lm_set_gpr (ctx, REG_AX, 2u, (uint16)(((uint8)q) | (((uint8)r) << 8)), 0u);
            } else if (osz == 8u) {
                __int128 num = ((__int128)(t_int64)ctx->r64[REG_DX] << 64) | (unsigned __int128)ctx->r64[REG_AX];
                __int128 den = (__int128)(t_int64)a;
                if (den == -1 && ctx->r64[REG_DX] == 0x8000000000000000ULL && ctx->r64[REG_AX] == 0ULL) {
                    x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault;
                }
                __int128 q = num / den;
                __int128 r = num % den;
                if (q < ((__int128)-1 << 63) || q > (((__int128)1 << 63) - 1)) {
                    x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault;
                }
                ctx->r64[REG_AX] = (t_uint64)q;
                ctx->r64[REG_DX] = (t_uint64)r;
            } else {
                uint32 bits = osz * 8u;
                t_int64 num = (t_int64)((lm_get_gpr (ctx, REG_DX, osz, rex) << bits) | lm_get_gpr (ctx, REG_AX, osz, rex));
                if (osz == 2u) num = (int32)(uint32)num;
                t_int64 den = lm_sext_sz (a, osz);
                t_int64 q = num / den;
                t_int64 r = num % den;
                if (lm_sext_sz ((t_uint64)q, osz) != q) {
                    x86_lm_raise_fault (ctx, 0u, 0u); goto handle_fault;
                }
                lm_set_gpr (ctx, REG_AX, osz, (t_uint64)q, rex);
                lm_set_gpr (ctx, REG_DX, osz, (t_uint64)r, rex);
            }
            break;
        }
        goto done;
    }

    /* Group 5: FE / FF (INC/DEC/CALL/JMP/PUSH) */
    case 0xFE: case 0xFF: {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 sub = (modrm >> 3) & 7u;
        uint32 osz = (op == 0xFEu) ? 1u : sz;
        t_uint64 ea = 0;
        if (sub == 0u || sub == 1u) {
            t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            t_uint64 saved_cf = ctx->rflags & FL_CF;
            t_uint64 nf = 0;
            t_uint64 r = lm_alu_calc (ctx->rflags, (sub == 0u) ? 0u : 5u, a, 1ULL, osz, &nf);
            nf = (nf & ~FL_CF) | saved_cf;
            if (!lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea))
                goto handle_fault;
            ctx->rflags = nf;
        } else if (sub == 2u) { /* CALL r/m64 */
            t_uint64 target = lm_rd_rm (ctx, modrm, 8u, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) {
                if (!lm_is_canonical (target)) { x86_lm_raise_fault (ctx, 13u, 0u); goto handle_fault; }
                if (lm_push64 (ctx, ctx->rip)) ctx->rip = target;
            }
        } else if (sub == 4u) { /* JMP r/m64 */
            t_uint64 target = lm_rd_rm (ctx, modrm, 8u, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) {
                if (!lm_is_canonical (target)) { x86_lm_raise_fault (ctx, 13u, 0u); goto handle_fault; }
                ctx->rip = target;
            }
        } else if (sub == 6u) { /* PUSH r/m64 */
            t_uint64 v = lm_rd_rm (ctx, modrm, 8u, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) lm_push64 (ctx, v);
        } else {
            x86_lm_raise_fault (ctx, 6u, 0u);
        }
        goto done;
    }

    /* Two-byte 0x0F opcodes */
    case 0x0F: {
        uint8 op2 = lm_fetch8 (ctx);
        if (ctx->lm_faulted) goto handle_fault;

        /* First try MMX/SSE/SSE2/FXSAVE/fences */
        if (x86_sse_exec_0f (ctx, sse_pfx, op2, rex, w64, lm_calc_ea_default))
            goto done;

        switch (op2) {
        case 0x00: { /* SLDT/STR/LLDT/LTR/VERR/VERW (P0-6) */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 sub = (modrm >> 3) & 7u;
            if (sub == 0u) {
                lm_wr_rm (ctx, modrm, 2u, rex, addr32, sov, ctx->ldtr, FALSE, 0);
            } else if (sub == 1u) {
                lm_wr_rm (ctx, modrm, 2u, rex, addr32, sov, ctx->tr, FALSE, 0);
            } else if (sub == 2u) {
                t_uint64 v = lm_rd_rm (ctx, modrm, 2u, rex, addr32, sov, NULL);
                if (!ctx->lm_faulted) lm_load_sys_desc (ctx, (uint16)v, FALSE);
            } else if (sub == 3u) {
                t_uint64 v = lm_rd_rm (ctx, modrm, 2u, rex, addr32, sov, NULL);
                if (!ctx->lm_faulted) lm_load_sys_desc (ctx, (uint16)v, TRUE);
            } else if (sub == 4u || sub == 5u) {
                ctx->rflags |= FL_ZF;
            } else {
                x86_lm_raise_fault (ctx, 6u, 0u);
            }
            goto done;
        }
        case 0x01: { /* SWAPGS / SGDT / SIDT / LGDT / LIDT / INVLPG (P0-3 / P1-12) */
            uint8 modrm = lm_fetch8 (ctx);
            if (modrm == 0xF8u) { /* SWAPGS */
                t_uint64 tmp = ctx->msr_gs_base;
                ctx->msr_gs_base = ctx->msr_kgs_base;
                ctx->msr_kgs_base = tmp;
                goto done;
            }
            uint32 sub = (modrm >> 3) & 7u;
            t_uint64 ea = lm_calc_ea_tail (ctx, modrm, rex, addr32, sov, 0u);
            if (ctx->lm_faulted) goto handle_fault;
            if (sub == 0u) { /* SGDT */
                x86_lm_wr_mem (ctx, ea, &ctx->gdtr.limit, 2u);
                x86_lm_wr_mem (ctx, ea + 2u, &ctx->gdtr.base64, 8u);
            } else if (sub == 1u) { /* SIDT */
                x86_lm_wr_mem (ctx, ea, &ctx->idtr.limit, 2u);
                x86_lm_wr_mem (ctx, ea + 2u, &ctx->idtr.base64, 8u);
            } else if (sub == 2u) { /* LGDT */
                uint16 lim = 0; t_uint64 b = 0;
                if (x86_lm_rd_mem (ctx, ea, &lim, 2u, FALSE) &&
                    x86_lm_rd_mem (ctx, ea + 2u, &b, 8u, FALSE)) {
                    ctx->gdtr.limit = lim;
                    ctx->gdtr.base64 = b;
                    ctx->gdtr.base = (uint32)(b & 0xFFFFFFFFULL);
                }
            } else if (sub == 3u) { /* LIDT */
                uint16 lim = 0; t_uint64 b = 0;
                if (x86_lm_rd_mem (ctx, ea, &lim, 2u, FALSE) &&
                    x86_lm_rd_mem (ctx, ea + 2u, &b, 8u, FALSE)) {
                    ctx->idtr.limit = lim;
                    ctx->idtr.base64 = b;
                    ctx->idtr.base = (uint32)(b & 0xFFFFFFFFULL);
                }
            } else if (sub == 4u) { /* SMSW */
                lm_wr_rm (ctx, modrm, 2u, rex, addr32, sov, ctx->cr0 & 0xFFFFu, TRUE, ea);
            } else if (sub == 7u) { /* INVLPG */
                x86_lm_tlb_invlpg (ctx, ea);
            }
            goto done;
        }
        case 0x05: { /* SYSCALL [AMD64-APM] Vol. 3 */
            if (!(ctx->efer & EFER_SCE)) { x86_lm_raise_fault (ctx, 6u, 0u); goto handle_fault; }
            ctx->r64[REG_CX] = ctx->rip;
            ctx->r64[11]     = ctx->rflags;
            ctx->rflags     &= ~(ctx->msr_sfmask | FL_RF);
            uint16 kcs = (uint16)((ctx->msr_star >> 32) & 0xFFFCu);
            ctx->seg[SEG_CS] = kcs;
            ctx->segc[SEG_CS].l = TRUE;
            ctx->segc[SEG_CS].db32 = FALSE;
            ctx->segc[SEG_CS].access = 0x9Au; /* DPL=0 */
            lm_load_ss_cache (ctx, (uint16)(kcs + 8u));
            ctx->rip = ctx->msr_lstar;
            goto done;
        }
        case 0x06: /* CLTS (P0-6 / P0-8) */
            ctx->cr0 &= ~CR0_TS;
            goto done;
        case 0x07: { /* SYSRET */
            if ((ctx->seg[SEG_CS] & 3u) != 0u) { x86_lm_raise_fault (ctx, 13u, 0u); goto handle_fault; }
            if (!lm_is_canonical (ctx->r64[REG_CX])) { x86_lm_raise_fault (ctx, 13u, 0u); goto handle_fault; }
            ctx->rip    = ctx->r64[REG_CX];
            ctx->rflags = lm_mask_rflags_cpl (ctx->rflags, ctx->r64[11], 0u);
            uint16 base_sel  = (uint16)((ctx->msr_star >> 48) & 0xFFFFu);
            uint16 ucs = (uint16)(base_sel + (w64 ? 16u : 0u)) | 3u;
            ctx->seg[SEG_CS] = ucs;
            ctx->segc[SEG_CS].l = w64;
            ctx->segc[SEG_CS].db32 = !w64;
            ctx->segc[SEG_CS].access = 0xFAu; /* DPL=3 */
            lm_load_ss_cache (ctx, (uint16)(base_sel + 8u) | 3u);
            if (!w64)
                x86_lm_sync_to_32 (ctx);
            goto done;
        }
        case 0x09: /* WBINVD */
            goto done;
        case 0x1F: { /* Multi-byte NOP */
            uint8 modrm = lm_fetch8 (ctx);
            if ((modrm >> 6) != 3u)
                (void)lm_calc_ea_tail (ctx, modrm, rex, addr32, sov, 0u);
            goto done;
        }
        case 0x20: case 0x22: { /* MOV CRn */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 cr = ((modrm >> 3) & 7u) | rex_r;
            uint32 rm = (modrm & 7u) | rex_b;
            if (op2 == 0x20u) {
                t_uint64 v = (cr == 0u) ? ctx->cr0 : (cr == 2u) ? ctx->cr2_64 :
                             (cr == 3u) ? ctx->cr3_64 : (cr == 4u) ? ctx->cr4 :
                             (cr == 8u) ? ctx->cr8 : 0ULL;
                ctx->r64[rm] = v;
            } else {
                t_uint64 v = ctx->r64[rm];
                if (cr == 0u) { ctx->cr0 = (uint32)v; x86_lm_update_lma (ctx); x86_tlb_flush_all (ctx); }
                else if (cr == 2u) ctx->cr2_64 = v;
                else if (cr == 3u) {
                    ctx->cr3_64 = v;
                    ctx->cr3 = (uint32)v;
                    if (ctx->cr4 & CR4_PGE) x86_tlb_flush_nonglobal (ctx);
                    else x86_tlb_flush_all (ctx);
                } else if (cr == 4u) {
                    ctx->cr4 = (uint32)v;
                    x86_lm_update_lma (ctx);
                    x86_tlb_flush_all (ctx);
                } else if (cr == 8u) {
                    ctx->cr8 = (uint8)(v & 0x0Fu);
                }
            }
            goto done;
        }
        case 0x30: { /* WRMSR */
            t_uint64 v = (ctx->r64[REG_DX] << 32) | (ctx->r64[REG_AX] & 0xFFFFFFFFULL);
            lm_wrmsr (ctx, (uint32)(ctx->r64[REG_CX] & 0xFFFFFFFFULL), v);
            goto done;
        }
        case 0x31: /* RDTSC */
            ctx->r64[REG_AX] = ctx->tsc & 0xFFFFFFFFULL;
            ctx->r64[REG_DX] = ctx->tsc >> 32;
            goto done;
        case 0x32: { /* RDMSR */
            t_uint64 v = lm_rdmsr (ctx, (uint32)(ctx->r64[REG_CX] & 0xFFFFFFFFULL));
            ctx->r64[REG_AX] = v & 0xFFFFFFFFULL;
            ctx->r64[REG_DX] = v >> 32;
            goto done;
        }
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
        case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
            /* CMOVcc (P1-1: false case still zero-extends 32-bit dest!) */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 rd = ((modrm >> 3) & 7u) | rex_r;
            t_uint64 v = lm_rd_rm (ctx, modrm, sz, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) {
                if (lm_cond (ctx, op2 & 0x0Fu))
                    lm_set_gpr (ctx, rd, sz, v, rex);
                else if (sz == 4u)
                    ctx->r64[rd] &= 0xFFFFFFFFULL;
            }
            goto done;
        }
        case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86: case 0x87:
        case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8E: case 0x8F: {
            int32 disp = (int32)lm_fetch32 (ctx);
            if (!ctx->lm_faulted && lm_cond (ctx, op2 & 0x0Fu))
                ctx->rip += (t_int64)disp;
            goto done;
        }
        case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        case 0x98: case 0x99: case 0x9A: case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F: {
            uint8 modrm = lm_fetch8 (ctx);
            lm_wr_rm (ctx, modrm, 1u, rex, addr32, sov, lm_cond (ctx, op2 & 0x0Fu) ? 1ULL : 0ULL, FALSE, 0);
            goto done;
        }
        case 0xA2: { /* CPUID */
            uint32 a = 0, b = 0, c = 0, d = 0;
            x86_k8_cpuid (ctx, (uint32)(ctx->r64[REG_AX] & 0xFFFFFFFFULL), &a, &b, &c, &d);
            ctx->r64[REG_AX] = a; ctx->r64[REG_BX] = b; ctx->r64[REG_CX] = c; ctx->r64[REG_DX] = d;
            goto done;
        }
        case 0xA3: case 0xAB: case 0xB3: case 0xBB: case 0xBA: {
            /* BT/BTS/BTR/BTC (P0-6: full write-back for /5,/6,/7 & 0F AB/B3/BB!) */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 tail = (op2 == 0xBAu) ? 1u : 0u;
            t_uint64 ea = 0;
            t_uint64 v = lm_rd_rm_tail (ctx, modrm, sz, rex, addr32, sov, tail, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            uint32 bits = sz * 8u;
            uint32 bit = (op2 == 0xBAu) ? (lm_fetch8 (ctx) & (bits - 1u))
                                        : (uint32)(lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, rex) & (bits - 1u));
            t_uint64 mask = 1ULL << bit;
            t_bool set = (v & mask) != 0ULL;
            uint32 sub = (op2 == 0xBAu) ? ((modrm >> 3) & 7u) :
                         (op2 == 0xA3u) ? 4u : (op2 == 0xABu) ? 5u : (op2 == 0xB3u) ? 6u : 7u;
            t_uint64 nv = v;
            if (sub == 5u) nv |= mask;       /* BTS */
            else if (sub == 6u) nv &= ~mask; /* BTR */
            else if (sub == 7u) nv ^= mask;  /* BTC */
            if (sub >= 5u) {
                if (!lm_wr_rm (ctx, modrm, sz, rex, addr32, sov, nv, TRUE, ea))
                    goto handle_fault;
            }
            ctx->rflags = (ctx->rflags & ~FL_CF) | (set ? FL_CF : 0ULL);
            goto done;
        }
        case 0xA4: case 0xA5: case 0xAC: case 0xAD: { /* SHLD / SHRD (P0-6) */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 tail = (op2 == 0xA4u || op2 == 0xACu) ? 1u : 0u;
            t_uint64 ea = 0;
            t_uint64 dst = lm_rd_rm_tail (ctx, modrm, sz, rex, addr32, sov, tail, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            t_uint64 src = lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, rex);
            uint32 bits = sz * 8u;
            uint32 cnt = (tail ? lm_fetch8 (ctx) : (uint32)(ctx->r64[REG_CX] & 63ULL)) & ((sz == 8u) ? 63u : 31u);
            if (cnt > 0u) {
                t_uint64 r = dst;
                t_bool cf = FALSE;
                if (op2 == 0xA4u || op2 == 0xA5u) { /* SHLD */
                    cf = ((dst >> (bits - cnt)) & 1ULL) != 0ULL;
                    r = (cnt < bits) ? (((dst << cnt) | (src >> (bits - cnt))) & lm_mask_sz (sz)) : 0ULL;
                } else { /* SHRD */
                    cf = ((dst >> (cnt - 1u)) & 1ULL) != 0ULL;
                    r = (cnt < bits) ? (((dst >> cnt) | (src << (bits - cnt))) & lm_mask_sz (sz)) : 0ULL;
                }
                if (!lm_wr_rm (ctx, modrm, sz, rex, addr32, sov, r, TRUE, ea))
                    goto handle_fault;
                ctx->rflags = (ctx->rflags & ~FL_CF) | (cf ? FL_CF : 0ULL);
                lm_set_szp (ctx, r, sz);
            }
            goto done;
        }
        case 0xAF: { /* IMUL r, r/m (P1-2: __int128 + CF/OF) */
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 b = lm_rd_rm (ctx, modrm, sz, rex, addr32, sov, NULL);
            if (ctx->lm_faulted) goto handle_fault;
            uint32 rd = ((modrm >> 3) & 7u) | rex_r;
            __int128 prod = (__int128)lm_sext_sz (lm_get_gpr (ctx, rd, sz, rex), sz) *
                            (__int128)lm_sext_sz (b, sz);
            t_uint64 r = (t_uint64)prod & lm_mask_sz (sz);
            t_bool ov = ((__int128)lm_sext_sz (r, sz) != prod);
            ctx->rflags = (ctx->rflags & ~(FL_CF | FL_OF)) | (ov ? (FL_CF | FL_OF) : 0ULL);
            lm_set_gpr (ctx, rd, sz, r, rex);
            goto done;
        }
        case 0xB0: case 0xB1: { /* CMPXCHG (P0-6) */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 osz = (op2 == 0xB0u) ? 1u : sz;
            t_uint64 ea = 0;
            t_uint64 dst = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            t_uint64 acc = lm_get_gpr (ctx, REG_AX, osz, rex);
            t_uint64 nf = 0;
            (void)lm_alu_calc (ctx->rflags, 7u, acc, dst, osz, &nf);
            if (acc == dst) {
                t_uint64 src = lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, osz, rex);
                if (!lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, src, TRUE, ea))
                    goto handle_fault;
            } else {
                lm_set_gpr (ctx, REG_AX, osz, dst, rex);
            }
            ctx->rflags = nf;
            goto done;
        }
        case 0xB6: case 0xB7: case 0xBE: case 0xBF: { /* MOVZX / MOVSX */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 ssz = (op2 == 0xB6u || op2 == 0xBEu) ? 1u : 2u;
            t_uint64 v = lm_rd_rm (ctx, modrm, ssz, rex, addr32, sov, NULL);
            if (ctx->lm_faulted) goto handle_fault;
            if (op2 == 0xBEu || op2 == 0xBFu)
                v = (t_uint64)lm_sext_sz (v, ssz);
            lm_set_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, v, rex);
            goto done;
        }
        case 0xBC: case 0xBD: { /* BSF / BSR (P0-6) */
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 v = lm_rd_rm (ctx, modrm, sz, rex, addr32, sov, NULL);
            if (ctx->lm_faulted) goto handle_fault;
            uint32 rd = ((modrm >> 3) & 7u) | rex_r;
            if (v == 0ULL) {
                ctx->rflags |= FL_ZF;
            } else {
                ctx->rflags &= ~FL_ZF;
                uint32 idx = (op2 == 0xBCu)
                    ? (uint32)__builtin_ctzll (v)
                    : (uint32)(63 - __builtin_clzll (v));
                lm_set_gpr (ctx, rd, sz, idx, rex);
            }
            goto done;
        }
        case 0xC0: case 0xC1: { /* XADD (P0-6) */
            uint8 modrm = lm_fetch8 (ctx);
            uint32 osz = (op2 == 0xC0u) ? 1u : sz;
            t_uint64 ea = 0;
            t_uint64 dst = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            uint32 reg = ((modrm >> 3) & 7u) | rex_r;
            t_uint64 src = lm_get_gpr (ctx, reg, osz, rex);
            t_uint64 nf = 0;
            t_uint64 sum = lm_alu_calc (ctx->rflags, 0u, dst, src, osz, &nf);
            if (!lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, sum, TRUE, ea))
                goto handle_fault;
            lm_set_gpr (ctx, reg, osz, dst, rex);
            ctx->rflags = nf;
            goto done;
        }
        case 0xC7: { /* CMPXCHG8B / CMPXCHG16B (0F C7 /1) */
            uint8 modrm = lm_fetch8 (ctx);
            if (((modrm >> 3) & 7u) != 1u || (modrm >> 6) == 3u) {
                x86_lm_raise_fault (ctx, 6u, 0u);
                goto handle_fault;
            }
            t_uint64 ea = lm_calc_ea_tail (ctx, modrm, rex, addr32, sov, 0u);
            if (ctx->lm_faulted) goto handle_fault;
            if (w64) {
                t_uint64 mlo = 0, mhi = 0;
                if (!x86_lm_rd_mem (ctx, ea, &mlo, 8u, FALSE) ||
                    !x86_lm_rd_mem (ctx, ea + 8u, &mhi, 8u, FALSE))
                    goto handle_fault;
                if (mlo == ctx->r64[REG_AX] && mhi == ctx->r64[REG_DX]) {
                    if (!x86_lm_wr_mem (ctx, ea, &ctx->r64[REG_BX], 8u) ||
                        !x86_lm_wr_mem (ctx, ea + 8u, &ctx->r64[REG_CX], 8u))
                        goto handle_fault;
                    ctx->rflags |= FL_ZF;
                } else {
                    ctx->r64[REG_AX] = mlo;
                    ctx->r64[REG_DX] = mhi;
                    ctx->rflags &= ~FL_ZF;
                }
            } else {
                uint32 mlo = 0, mhi = 0;
                if (!x86_lm_rd_mem (ctx, ea, &mlo, 4u, FALSE) ||
                    !x86_lm_rd_mem (ctx, ea + 4u, &mhi, 4u, FALSE))
                    goto handle_fault;
                if (mlo == (uint32)ctx->r64[REG_AX] && mhi == (uint32)ctx->r64[REG_DX]) {
                    uint32 blo = (uint32)ctx->r64[REG_BX], bhi = (uint32)ctx->r64[REG_CX];
                    if (!x86_lm_wr_mem (ctx, ea, &blo, 4u) ||
                        !x86_lm_wr_mem (ctx, ea + 4u, &bhi, 4u))
                        goto handle_fault;
                    ctx->rflags |= FL_ZF;
                } else {
                    ctx->r64[REG_AX] = mlo;
                    ctx->r64[REG_DX] = mhi;
                    ctx->rflags &= ~FL_ZF;
                }
            }
            goto done;
        }
        case 0xC8: case 0xC9: case 0xCA: case 0xCB:
        case 0xCC: case 0xCD: case 0xCE: case 0xCF: { /* BSWAP */
            uint32 rd = (op2 & 7u) | rex_b;
            if (w64) {
                t_uint64 v = ctx->r64[rd], o = 0;
                for (int i = 0; i < 8; i++) o = (o << 8) | ((v >> (i * 8)) & 0xFFULL);
                ctx->r64[rd] = o;
            } else {
                uint32 v = (uint32)ctx->r64[rd];
                v = ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
                ctx->r64[rd] = v;
            }
            goto done;
        }
        default:
            break;
        }
        break;
    }

    default:
        break;
    }

    x86_lm_raise_fault (ctx, 6u, 0u); /* #UD */

handle_fault:
    if (ctx->lm_faulted) {
        ctx->rip = start_rip;
        if ((t_uint64)ctx->lm_fault_vec * 16u + 15u <= (t_uint64)ctx->idtr.limit) {
            lm_deliver_exception (ctx, ctx->lm_fault_vec, ctx->lm_fault_err,
                                  lm_exc_has_err (ctx->lm_fault_vec), FALSE);
            return SCPE_OK;
        }
        return STOP_INVOP;
    }

done:
    if (ctx->lm_faulted)
        goto handle_fault;
    ctx->tsc++;
    for (int i = 0; i < 8; i++)
        ctx->er[i] = (uint32)(ctx->r64[i] & 0xFFFFFFFFULL);
    ctx->eip = (uint32)(ctx->rip & 0xFFFFFFFFULL);
    ctx->eflags = (uint32)(ctx->rflags & FL_MASK);
    return SCPE_OK;
}
