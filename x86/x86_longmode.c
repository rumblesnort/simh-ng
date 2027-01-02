/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_longmode.c: Clean-room AMD64 (x86-64) Long Mode execution engine &
 * 4-level PML4/PDPT/PD/PT page walker (portable C fallback, zero overhead on
 * Intel PR440FX).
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
#define LM_PTE_NX       (1ULL << 63)
#define LM_PTE_ADDR_MK  0x000FFFFFFFFFF000ULL

static t_bool lm_is_canonical (t_uint64 va)
{
    t_uint64 sign = va >> 47;
    return (sign == 0ULL) || (sign == 0x1FFFFULL);
}

void x86_lm_sync_from_32 (X86_CPU_CTX *ctx)
{
    for (int i = 0; i < 8; i++)
        ctx->r64[i] = (t_uint64)ctx->er[i];
    ctx->rip    = (t_uint64)ctx->eip;
    ctx->rflags = (t_uint64)ctx->eflags;
    ctx->cr2_64 = (t_uint64)ctx->cr2;
    ctx->cr3_64 = (t_uint64)ctx->cr3;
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

static t_bool lm_phys_rd_bytes (X86_CPU_CTX *ctx, t_uint64 pa, uint8 *dst, uint32 len)
{
    if (pa < (t_uint64)x86_sys.mem_size && pa + len <= (t_uint64)x86_sys.mem_size) {
        memcpy (dst, x86_sys.mem + pa, len);
        return TRUE;
    }
    if (pa < 0x100000000ULL) {
        for (uint32 i = 0; i < len; i++)
            dst[i] = x86_cpu_phys_rd8 (ctx, (uint32)(pa + i));
        return TRUE;
    }
    memset (dst, 0xFF, len);
    return TRUE;
}

static t_bool lm_phys_wr_bytes (X86_CPU_CTX *ctx, t_uint64 pa, const uint8 *src, uint32 len)
{
    if (pa < (t_uint64)x86_sys.mem_size && pa + len <= (t_uint64)x86_sys.mem_size) {
        memcpy (x86_sys.mem + pa, src, len);
        return TRUE;
    }
    if (pa < 0x100000000ULL) {
        for (uint32 i = 0; i < len; i++)
            x86_cpu_phys_wr8 (ctx, (uint32)(pa + i), src[i]);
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
 * 4-Level Long Mode Page Walker [AMD64-APM] Vol. 2 §5.3:
 *   PML4 -> PDPT (1 GB PS) -> PD (2 MB PS) -> PT (4 KB)
 * Enforces P, R/W, U/S, and NX (when EFER.NXE=1).
 */
t_bool x86_lm_translate (X86_CPU_CTX *ctx, t_uint64 va, t_bool is_write,
                         t_bool is_exec, t_bool is_user, t_uint64 *out_pa)
{
    if (!lm_is_canonical (va)) {
        x86_lm_raise_fault (ctx, 13u, 0u); /* #GP(0) */
        return FALSE;
    }
    if (!(ctx->cr0 & CR0_PG)) {
        *out_pa = va;
        return TRUE;
    }

    t_bool nxe = (ctx->efer & EFER_NXE) != 0ULL;
    t_bool wp  = (ctx->cr0 & CR0_WP) != 0u;
    uint32 pf_base = (is_write ? 2u : 0u) | (is_user ? 4u : 0u) | (is_exec ? 16u : 0u);
    t_uint64 table = ctx->cr3_64 & LM_PTE_ADDR_MK;
    t_bool eff_w = TRUE;
    t_bool eff_u = TRUE;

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
        eff_w = eff_w && ((ent & LM_PTE_W) != 0ULL);
        eff_u = eff_u && ((ent & LM_PTE_U) != 0ULL);
        if (nxe && is_exec && (ent & LM_PTE_NX)) {
            ctx->cr2_64 = va;
            x86_lm_raise_fault (ctx, 14u, pf_base | 1u); /* #PF NX violation */
            return FALSE;
        }

        if (level == 3 && (ent & LM_PTE_PS)) { /* 1 GB page */
            if ((is_user && !eff_u) || (is_write && !eff_w && (is_user || wp))) {
                ctx->cr2_64 = va;
                x86_lm_raise_fault (ctx, 14u, pf_base | 1u);
                return FALSE;
            }
            t_uint64 nent = ent | LM_PTE_A | (is_write ? LM_PTE_D : 0ULL);
            if (nent != ent) lm_phys_wr64 (ctx, ent_pa, nent);
            *out_pa = (ent & 0x000FFFFFC0000000ULL) | (va & 0x3FFFFFFFULL);
            return TRUE;
        }
        if (level == 2 && (ent & LM_PTE_PS)) { /* 2 MB page */
            if ((is_user && !eff_u) || (is_write && !eff_w && (is_user || wp))) {
                ctx->cr2_64 = va;
                x86_lm_raise_fault (ctx, 14u, pf_base | 1u);
                return FALSE;
            }
            t_uint64 nent = ent | LM_PTE_A | (is_write ? LM_PTE_D : 0ULL);
            if (nent != ent) lm_phys_wr64 (ctx, ent_pa, nent);
            *out_pa = (ent & 0x000FFFFFFFE00000ULL) | (va & 0x1FFFFFULL);
            return TRUE;
        }
        if (level == 1) { /* 4 KB page */
            if ((is_user && !eff_u) || (is_write && !eff_w && (is_user || wp))) {
                ctx->cr2_64 = va;
                x86_lm_raise_fault (ctx, 14u, pf_base | 1u);
                return FALSE;
            }
            t_uint64 nent = ent | LM_PTE_A | (is_write ? LM_PTE_D : 0ULL);
            if (nent != ent) lm_phys_wr64 (ctx, ent_pa, nent);
            *out_pa = (ent & LM_PTE_ADDR_MK) | (va & 0xFFFULL);
            return TRUE;
        }
        if (!(ent & LM_PTE_A))
            lm_phys_wr64 (ctx, ent_pa, ent | LM_PTE_A);
        table = ent & LM_PTE_ADDR_MK;
    }
    return FALSE;
}

t_bool x86_lm_rd_mem (X86_CPU_CTX *ctx, t_uint64 va, void *dst, uint32 len, t_bool is_exec)
{
    uint8 *out = (uint8 *)dst;
    t_bool is_user = (ctx->seg[SEG_CS] & 3u) == 3u;
    uint32 done = 0;
    while (done < len) {
        t_uint64 cur = va + done;
        t_uint64 pa = 0;
        if (!x86_lm_translate (ctx, cur, FALSE, is_exec, is_user, &pa))
            return FALSE;
        uint32 pg_rem = 4096u - (uint32)(cur & 0xFFFULL);
        uint32 chunk = (len - done < pg_rem) ? (len - done) : pg_rem;
        lm_phys_rd_bytes (ctx, pa, out + done, chunk);
        done += chunk;
    }
    return TRUE;
}

t_bool x86_lm_wr_mem (X86_CPU_CTX *ctx, t_uint64 va, const void *src, uint32 len)
{
    const uint8 *in = (const uint8 *)src;
    t_bool is_user = (ctx->seg[SEG_CS] & 3u) == 3u;
    uint32 done = 0;
    while (done < len) {
        t_uint64 cur = va + done;
        t_uint64 pa = 0;
        if (!x86_lm_translate (ctx, cur, TRUE, FALSE, is_user, &pa))
            return FALSE;
        uint32 pg_rem = 4096u - (uint32)(cur & 0xFFFULL);
        uint32 chunk = (len - done < pg_rem) ? (len - done) : pg_rem;
        lm_phys_wr_bytes (ctx, pa, in + done, chunk);
        done += chunk;
    }
    return TRUE;
}

static uint8 lm_fetch8 (X86_CPU_CTX *ctx)
{
    uint8 v = 0;
    if (!x86_lm_rd_mem (ctx, ctx->rip, &v, 1u, TRUE))
        return 0;
    ctx->rip += 1ULL;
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

static t_uint64 lm_mask_sz (uint32 sz)
{
    if (sz == 1u) return 0xFFULL;
    if (sz == 2u) return 0xFFFFULL;
    if (sz == 4u) return 0xFFFFFFFFULL;
    return ~0ULL;
}

static t_int64 lm_sext_sz (t_uint64 v, uint32 sz)
{
    if (sz == 1u) return (t_int64)(int8)(v & 0xFFULL);
    if (sz == 2u) return (t_int64)(int16)(v & 0xFFFFULL);
    if (sz == 4u) return (t_int64)(int32)(v & 0xFFFFFFFFULL);
    return (t_int64)v;
}

static t_uint64 lm_get_gpr (const X86_CPU_CTX *ctx, uint32 idx, uint32 sz, uint8 rex)
{
    if (sz == 1u && rex == 0u && idx >= 4u && idx < 8u)
        return (ctx->r64[idx - 4u] >> 8) & 0xFFULL;
    return ctx->r64[idx & 15u] & lm_mask_sz (sz);
}

static void lm_set_gpr (X86_CPU_CTX *ctx, uint32 idx, uint32 sz, t_uint64 val, uint8 rex)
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

static t_uint64 lm_seg_base (const X86_CPU_CTX *ctx, int32 seg_ovr)
{
    if (seg_ovr == SEG_FS) return ctx->msr_fs_base;
    if (seg_ovr == SEG_GS) return ctx->msr_gs_base;
    return 0ULL;
}

/* Compute effective virtual address (supports SIB + RIP-relative + FS/GS base) */
static t_uint64 lm_calc_ea_impl (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                                 t_bool addr32, int32 seg_ovr)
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
        /* RIP-relative addressing [AMD64-APM] Vol. 3 §1.7.1 */
        int32 disp = (int32)lm_fetch32 (ctx);
        base = ctx->rip + (t_int64)disp;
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

static t_uint64 lm_calc_ea_default (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex)
{
    return lm_calc_ea_impl (ctx, modrm, rex, FALSE, ctx->seg_ovr);
}

static t_uint64 lm_rd_rm (X86_CPU_CTX *ctx, uint8 modrm, uint32 sz, uint8 rex,
                          t_bool addr32, int32 seg_ovr, t_uint64 *ea_out)
{
    if ((modrm >> 6) == 3u) {
        uint32 rm = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
        return lm_get_gpr (ctx, rm, sz, rex);
    }
    t_uint64 ea = lm_calc_ea_impl (ctx, modrm, rex, addr32, seg_ovr);
    if (ea_out) *ea_out = ea;
    if (ctx->lm_faulted) return 0;
    t_uint64 v = 0;
    x86_lm_rd_mem (ctx, ea, &v, sz, FALSE);
    return v & lm_mask_sz (sz);
}

static void lm_wr_rm (X86_CPU_CTX *ctx, uint8 modrm, uint32 sz, uint8 rex,
                      t_bool addr32, int32 seg_ovr, t_uint64 val,
                      t_bool have_ea, t_uint64 ea_in)
{
    if ((modrm >> 6) == 3u) {
        uint32 rm = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
        lm_set_gpr (ctx, rm, sz, val, rex);
        return;
    }
    t_uint64 ea = have_ea ? ea_in : lm_calc_ea_impl (ctx, modrm, rex, addr32, seg_ovr);
    if (ctx->lm_faulted) return;
    t_uint64 tmp = val & lm_mask_sz (sz);
    x86_lm_wr_mem (ctx, ea, &tmp, sz);
}

static t_bool lm_parity8 (uint8 b)
{
    b ^= b >> 4; b ^= b >> 2; b ^= b >> 1;
    return (b & 1u) == 0u;
}

static void lm_set_szp (X86_CPU_CTX *ctx, t_uint64 r, uint32 sz)
{
    t_uint64 mk = lm_mask_sz (sz);
    t_uint64 sbit = 1ULL << (sz * 8u - 1u);
    r &= mk;
    t_uint64 f = ctx->rflags & ~(FL_ZF | FL_SF | FL_PF);
    if (r == 0ULL) f |= FL_ZF;
    if (r & sbit)  f |= FL_SF;
    if (lm_parity8 ((uint8)(r & 0xFFULL))) f |= FL_PF;
    ctx->rflags = f;
}

static t_uint64 lm_alu (X86_CPU_CTX *ctx, uint32 op, t_uint64 a, t_uint64 b, uint32 sz)
{
    t_uint64 mk = lm_mask_sz (sz);
    t_uint64 sbit = 1ULL << (sz * 8u - 1u);
    a &= mk; b &= mk;
    t_uint64 r = 0;
    t_bool cf = FALSE, of = FALSE;
    t_bool cin = (ctx->rflags & FL_CF) != 0ULL;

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
    ctx->rflags &= ~(FL_CF | FL_OF | FL_AF);
    if (cf) ctx->rflags |= FL_CF;
    if (of) ctx->rflags |= FL_OF;
    lm_set_szp (ctx, r, sz);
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

static void lm_push64 (X86_CPU_CTX *ctx, t_uint64 v)
{
    ctx->r64[REG_SP] -= 8ULL;
    x86_lm_wr_mem (ctx, ctx->r64[REG_SP], &v, 8u);
}

static t_uint64 lm_pop64 (X86_CPU_CTX *ctx)
{
    t_uint64 v = 0;
    if (x86_lm_rd_mem (ctx, ctx->r64[REG_SP], &v, 8u, FALSE))
        ctx->r64[REG_SP] += 8ULL;
    return v;
}

static void lm_cpuid (X86_CPU_CTX *ctx)
{
    uint32 leaf = (uint32)(ctx->r64[REG_AX] & 0xFFFFFFFFULL);
    uint32 a = 0, b = 0, c = 0, d = 0;
    switch (leaf) {
    case 0x00000000u:
        a = 0x00000001u;
        b = 0x68747541u; /* "Auth" */
        d = 0x69746E65u; /* "enti" */
        c = 0x444D4163u; /* "cAMD" */
        break;
    case 0x00000001u:
        a = 0x00000F58u; /* AMD Opteron K8 (Family 0Fh, Model 5, Stepping 8) */
        b = (ctx->apic_id << 24) | 0x00000800u;
        c = 0x00000001u; /* SSE3=0 (K8 launch), leave minimal */
        d = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) |
            (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 12) |
            (1u << 13) | (1u << 14) | (1u << 15) | (1u << 16) | (1u << 23) |
            (1u << 24) | (1u << 25) | (1u << 26); /* MMX, FXSR, SSE, SSE2 */
        break;
    case 0x80000000u:
        a = 0x80000008u;
        b = 0x68747541u; d = 0x69746E65u; c = 0x444D4163u;
        break;
    case 0x80000001u:
        a = 0x00000F58u;
        c = (1u << 0); /* LAHF/SAHF */
        d = (1u << 11) | /* SYSCALL/SYSRET */
            (1u << 20) | /* NX */
            (1u << 23) | /* MMX */
            (1u << 24) | /* FXSR */
            (1u << 29);  /* LM (Long Mode) */
        break;
    case 0x80000002u: memcpy (&a, "AMD ", 4); memcpy (&b, "Opte", 4); memcpy (&c, "ron(", 4); memcpy (&d, "tm) ", 4); break;
    case 0x80000003u: memcpy (&a, "Proc", 4); memcpy (&b, "esso", 4); memcpy (&c, "r 24", 4); memcpy (&d, "6   ", 4); break;
    case 0x80000004u: memcpy (&a, "    ", 4); memcpy (&b, "    ", 4); memcpy (&c, "    ", 4); memcpy (&d, "    ", 4); break;
    case 0x80000008u:
        a = 0x00003028u; /* 48-bit VA, 40-bit PA */
        break;
    default:
        break;
    }
    ctx->r64[REG_AX] = a;
    ctx->r64[REG_BX] = b;
    ctx->r64[REG_CX] = c;
    ctx->r64[REG_DX] = d;
}

static t_uint64 lm_rdmsr (X86_CPU_CTX *ctx, uint32 msr)
{
    switch (msr) {
    case MSR_IA32_TSC:       return ctx->tsc;
    case MSR_IA32_APIC_BASE: return ctx->msr_apic_base;
    case MSR_IA32_PAT:       return ctx->msr_pat;
    case MSR_IA32_EFER:      return ctx->efer;
    case MSR_IA32_STAR:      return ctx->msr_star;
    case MSR_IA32_LSTAR:     return ctx->msr_lstar;
    case MSR_IA32_CSTAR:     return ctx->msr_cstar;
    case MSR_IA32_SFMASK:    return ctx->msr_sfmask;
    case MSR_IA32_FS_BASE:   return ctx->msr_fs_base;
    case MSR_IA32_GS_BASE:   return ctx->msr_gs_base;
    case MSR_IA32_KGS_BASE:  return ctx->msr_kgs_base;
    default:                 return 0ULL;
    }
}

static void lm_wrmsr (X86_CPU_CTX *ctx, uint32 msr, t_uint64 val)
{
    switch (msr) {
    case MSR_IA32_APIC_BASE: ctx->msr_apic_base = val; break;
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
    default:                 break;
    }
}

static void lm_deliver_exception (X86_CPU_CTX *ctx, uint32 vec, uint32 err, t_bool has_err)
{
    /* Read 16-byte 64-bit IDT gate descriptor */
    t_uint64 gate_va = (t_uint64)ctx->idtr.base + (t_uint64)vec * 16ULL;
    uint8 g[16];
    t_uint64 saved_rip = ctx->rip;
    t_uint64 saved_rsp = ctx->r64[REG_SP];
    t_uint64 saved_rfl = ctx->rflags;
    uint16 saved_cs = ctx->seg[SEG_CS];
    uint16 saved_ss = ctx->seg[SEG_SS];
    ctx->lm_faulted = FALSE;
    if (!x86_lm_rd_mem (ctx, gate_va, g, 16u, FALSE))
        return;
    uint16 lo = 0, sel = 0, mid = 0; uint32 hi = 0;
    memcpy (&lo,  g + 0, 2);
    memcpy (&sel, g + 2, 2);
    memcpy (&mid, g + 6, 2);
    memcpy (&hi,  g + 8, 4);
    t_uint64 target = (t_uint64)lo | ((t_uint64)mid << 16) | ((t_uint64)hi << 32);
    lm_push64 (ctx, saved_ss);
    lm_push64 (ctx, saved_rsp);
    lm_push64 (ctx, saved_rfl);
    lm_push64 (ctx, saved_cs);
    lm_push64 (ctx, saved_rip);
    if (has_err)
        lm_push64 (ctx, (t_uint64)err);
    ctx->seg[SEG_CS] = sel;
    ctx->rip = target;
    if ((g[5] & 0x0Fu) == 0x0Eu) /* Interrupt gate clears IF */
        ctx->rflags &= ~FL_IF;
}

static t_uint64 lm_shift_op (X86_CPU_CTX *ctx, uint32 sub, t_uint64 v, uint32 cnt, uint32 sz)
{
    uint32 bits = sz * 8u;
    t_uint64 mk = lm_mask_sz (sz);
    t_uint64 sbit = 1ULL << (bits - 1u);
    cnt &= (sz == 8u) ? 63u : 31u;
    if (cnt == 0u) return v & mk;
    v &= mk;
    t_bool cf = FALSE;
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
    default:
        break;
    }
    ctx->rflags = (ctx->rflags & ~FL_CF) | (cf ? FL_CF : 0ULL);
    if (sub >= 4u)
        lm_set_szp (ctx, r, sz);
    return r;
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
        break;
    }

    ctx->lm_rex = rex;
    t_bool w64 = (rex & 8u) != 0u;
    uint32 sz = w64 ? 8u : (pfx66 ? 2u : 4u);
    uint32 rex_r = (rex & 4u) ? 8u : 0u;
    uint32 rex_b = (rex & 1u) ? 8u : 0u;
    t_bool addr32 = pfx67;
    int32 sov = ctx->seg_ovr;

    /* Primary 1-byte opcodes */
    /* ALU r/m, r / r, r/m / acc, imm (0x00..0x3D) */
    if ((op & 0xC0u) == 0x00u && (op & 7u) <= 5u) {
        uint32 alu = (op >> 3) & 7u;
        uint32 dir = op & 7u;
        uint32 osz = (dir == 0u || dir == 2u || dir == 4u) ? 1u : sz;
        if (dir == 0u || dir == 1u) {
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 ea = 0;
            t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            t_uint64 b = lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, osz, rex);
            t_uint64 r = lm_alu (ctx, alu, a, b, osz);
            if (alu != 7u) lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea);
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

    /* PUSH r64 (50..57) & POP r64 (58..5F) */
    if (op >= 0x50u && op <= 0x57u) {
        lm_push64 (ctx, ctx->r64[(op & 7u) | rex_b]);
        goto done;
    }
    if (op >= 0x58u && op <= 0x5Fu) {
        t_uint64 v = lm_pop64 (ctx);
        if (!ctx->lm_faulted)
            ctx->r64[(op & 7u) | rex_b] = v;
        goto done;
    }

    /* MOVSXD r, r/m32 (0x63) */
    if (op == 0x63u) {
        uint8 modrm = lm_fetch8 (ctx);
        t_uint64 v = lm_rd_rm (ctx, modrm, 4u, rex, addr32, sov, NULL);
        if (ctx->lm_faulted) goto handle_fault;
        uint32 rd = ((modrm >> 3) & 7u) | rex_r;
        lm_set_gpr (ctx, rd, sz, (t_uint64)(t_int64)(int32)v, rex);
        goto done;
    }

    /* PUSH imm (68 / 6A) */
    if (op == 0x68u || op == 0x6Au) {
        t_uint64 imm = (op == 0x6Au) ? (t_uint64)(t_int64)(int8)lm_fetch8 (ctx)
                                     : (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        lm_push64 (ctx, imm);
        goto done;
    }

    /* Jcc rel8 (70..7F) */
    if (op >= 0x70u && op <= 0x7Fu) {
        int8 disp = (int8)lm_fetch8 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        if (lm_cond (ctx, op & 0x0Fu))
            ctx->rip += (t_int64)disp;
        goto done;
    }

    /* Group 1 ALU r/m, imm (80, 81, 83) */
    if (op == 0x80u || op == 0x81u || op == 0x83u) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0x80u) ? 1u : sz;
        t_uint64 ea = 0;
        t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
        if (ctx->lm_faulted) goto handle_fault;
        t_uint64 imm = (op == 0x80u || op == 0x83u)
                       ? (t_uint64)(t_int64)(int8)lm_fetch8 (ctx)
                       : ((osz == 2u) ? (t_uint64)lm_fetch16 (ctx)
                                      : (t_uint64)(t_int64)(int32)lm_fetch32 (ctx));
        if (ctx->lm_faulted) goto handle_fault;
        uint32 alu = (modrm >> 3) & 7u;
        t_uint64 r = lm_alu (ctx, alu, a, imm, osz);
        if (alu != 7u) lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea);
        goto done;
    }

    /* TEST r/m, r (84, 85) */
    if (op == 0x84u || op == 0x85u) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0x84u) ? 1u : sz;
        t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, NULL);
        if (ctx->lm_faulted) goto handle_fault;
        t_uint64 b = lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, osz, rex);
        lm_alu (ctx, 4u, a, b, osz);
        goto done;
    }

    /* XCHG r/m, r (86, 87) */
    if (op == 0x86u || op == 0x87u) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0x86u) ? 1u : sz;
        t_uint64 ea = 0;
        t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
        if (ctx->lm_faulted) goto handle_fault;
        uint32 rd = ((modrm >> 3) & 7u) | rex_r;
        t_uint64 b = lm_get_gpr (ctx, rd, osz, rex);
        lm_set_gpr (ctx, rd, osz, a, rex);
        lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, b, TRUE, ea);
        goto done;
    }

    /* MOV r/m, r (88, 89) & MOV r, r/m (8A, 8B) */
    if (op == 0x88u || op == 0x89u || op == 0x8Au || op == 0x8Bu) {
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

    /* MOV sreg (8C, 8E) */
    if (op == 0x8Cu) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 sr = (modrm >> 3) & 7u;
        lm_wr_rm (ctx, modrm, sz, rex, addr32, sov, ctx->seg[sr % 6u], FALSE, 0);
        goto done;
    }
    if (op == 0x8Eu) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 sr = (modrm >> 3) & 7u;
        t_uint64 v = lm_rd_rm (ctx, modrm, 2u, rex, addr32, sov, NULL);
        if (!ctx->lm_faulted && sr < 6u) ctx->seg[sr] = (uint16)(v & 0xFFFFu);
        goto done;
    }

    /* LEA (8D) */
    if (op == 0x8Du) {
        uint8 modrm = lm_fetch8 (ctx);
        t_uint64 ea = lm_calc_ea_impl (ctx, modrm, rex, addr32, -1);
        if (ctx->lm_faulted) goto handle_fault;
        uint32 reg = ((modrm >> 3) & 7u) | rex_r;
        lm_set_gpr (ctx, reg, sz, ea, rex);
        goto done;
    }

    /* NOP / XCHG rax, r (90..97) */
    if (op == 0x90u && !rex_b)
        goto done;
    if (op >= 0x90u && op <= 0x97u) {
        uint32 rm = (op & 7u) | rex_b;
        t_uint64 tmp = lm_get_gpr (ctx, REG_AX, sz, rex);
        lm_set_gpr (ctx, REG_AX, sz, lm_get_gpr (ctx, rm, sz, rex), rex);
        lm_set_gpr (ctx, rm, sz, tmp, rex);
        goto done;
    }

    /* CBW/CWDE/CDQE (98), CWD/CDQ/CQO (99) */
    if (op == 0x98u) {
        if (w64) ctx->r64[REG_AX] = (t_uint64)(t_int64)(int32)ctx->r64[REG_AX];
        else if (pfx66) lm_set_gpr (ctx, REG_AX, 2u, (t_uint64)(t_int64)(int8)ctx->r64[REG_AX], rex);
        else ctx->r64[REG_AX] = (t_uint64)(uint32)(int32)(int16)ctx->r64[REG_AX];
        goto done;
    }
    if (op == 0x99u) {
        if (w64) ctx->r64[REG_DX] = ((t_int64)ctx->r64[REG_AX] < 0) ? ~0ULL : 0ULL;
        else if (pfx66) lm_set_gpr (ctx, REG_DX, 2u, ((int16)ctx->r64[REG_AX] < 0) ? 0xFFFFULL : 0ULL, rex);
        else ctx->r64[REG_DX] = ((int32)ctx->r64[REG_AX] < 0) ? 0xFFFFFFFFULL : 0ULL;
        goto done;
    }

    /* PUSHFQ (9C) / POPFQ (9D) */
    if (op == 0x9Cu) { lm_push64 (ctx, ctx->rflags); goto done; }
    if (op == 0x9Du) {
        t_uint64 v = lm_pop64 (ctx);
        if (!ctx->lm_faulted) ctx->rflags = (v & 0x00277FD5ULL) | 2ULL;
        goto done;
    }

    /* String ops: MOVS/STOS/LODS (A4..A7, AA..AF) */
    if (op == 0xA4u || op == 0xA5u || op == 0xAAu || op == 0xABu || op == 0xACu || op == 0xADu) {
        uint32 osz = (op == 0xA4u || op == 0xAAu || op == 0xACu) ? 1u : sz;
        t_int64 step = (ctx->rflags & FL_DF) ? -(t_int64)osz : (t_int64)osz;
        t_uint64 cnt = ctx->rep ? ctx->r64[REG_CX] : 1ULL;
        while (cnt > 0ULL && !ctx->lm_faulted) {
            if (op == 0xA4u || op == 0xA5u) {
                t_uint64 v = 0;
                if (!x86_lm_rd_mem (ctx, ctx->r64[REG_SI], &v, osz, FALSE)) break;
                if (!x86_lm_wr_mem (ctx, ctx->r64[REG_DI], &v, osz)) break;
                ctx->r64[REG_SI] += step;
                ctx->r64[REG_DI] += step;
            } else if (op == 0xAAu || op == 0xABu) {
                t_uint64 v = lm_get_gpr (ctx, REG_AX, osz, rex);
                if (!x86_lm_wr_mem (ctx, ctx->r64[REG_DI], &v, osz)) break;
                ctx->r64[REG_DI] += step;
            } else {
                t_uint64 v = 0;
                if (!x86_lm_rd_mem (ctx, ctx->r64[REG_SI], &v, osz, FALSE)) break;
                lm_set_gpr (ctx, REG_AX, osz, v, rex);
                ctx->r64[REG_SI] += step;
            }
            cnt--;
            if (ctx->rep) ctx->r64[REG_CX] = cnt;
        }
        goto done;
    }

    /* TEST acc, imm (A8, A9) */
    if (op == 0xA8u || op == 0xA9u) {
        uint32 osz = (op == 0xA8u) ? 1u : sz;
        t_uint64 imm = (osz == 1u) ? lm_fetch8 (ctx) :
                       (osz == 2u) ? lm_fetch16 (ctx) :
                       (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
        lm_alu (ctx, 4u, lm_get_gpr (ctx, REG_AX, osz, rex), imm, osz);
        goto done;
    }

    /* MOV r, imm (B0..BF, incl. 64-bit imm64 for REX.W B8..BF) */
    if (op >= 0xB0u && op <= 0xB7u) {
        uint32 rd = (op & 7u) | rex_b;
        lm_set_gpr (ctx, rd, 1u, lm_fetch8 (ctx), rex);
        goto done;
    }
    if (op >= 0xB8u && op <= 0xBFu) {
        uint32 rd = (op & 7u) | rex_b;
        t_uint64 imm = (sz == 8u) ? lm_fetch64 (ctx) :
                       (sz == 2u) ? lm_fetch16 (ctx) : lm_fetch32 (ctx);
        lm_set_gpr (ctx, rd, sz, imm, rex);
        goto done;
    }

    /* Shifts C0/C1/D0/D1/D2/D3 */
    if (op == 0xC0u || op == 0xC1u || op == 0xD0u || op == 0xD1u || op == 0xD2u || op == 0xD3u) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0xC0u || op == 0xD0u || op == 0xD2u) ? 1u : sz;
        t_uint64 ea = 0;
        t_uint64 v = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
        if (ctx->lm_faulted) goto handle_fault;
        uint32 cnt = (op == 0xC0u || op == 0xC1u) ? lm_fetch8 (ctx) :
                     (op == 0xD0u || op == 0xD1u) ? 1u : (uint32)(ctx->r64[REG_CX] & 63ULL);
        t_uint64 r = lm_shift_op (ctx, (modrm >> 3) & 7u, v, cnt, osz);
        lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea);
        goto done;
    }

    /* RET (C3, C2) */
    if (op == 0xC3u || op == 0xC2u) {
        uint16 adj = (op == 0xC2u) ? lm_fetch16 (ctx) : 0u;
        t_uint64 ret = lm_pop64 (ctx);
        if (!ctx->lm_faulted) {
            ctx->r64[REG_SP] += adj;
            ctx->rip = ret;
        }
        goto done;
    }

    /* MOV r/m, imm (C6, C7) */
    if (op == 0xC6u || op == 0xC7u) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0xC6u) ? 1u : sz;
        t_uint64 ea = 0;
        if ((modrm >> 6) != 3u)
            ea = lm_calc_ea_impl (ctx, modrm, rex, addr32, sov);
        if (ctx->lm_faulted) goto handle_fault;
        t_uint64 imm = (osz == 1u) ? lm_fetch8 (ctx) :
                       (osz == 2u) ? lm_fetch16 (ctx) :
                       (t_uint64)(t_int64)(int32)lm_fetch32 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, imm, TRUE, ea);
        goto done;
    }

    /* LEAVE (C9) */
    if (op == 0xC9u) {
        ctx->r64[REG_SP] = ctx->r64[REG_BP];
        t_uint64 v = lm_pop64 (ctx);
        if (!ctx->lm_faulted) ctx->r64[REG_BP] = v;
        goto done;
    }

    /* INT n (CD) */
    if (op == 0xCDu) {
        uint8 vec = lm_fetch8 (ctx);
        lm_deliver_exception (ctx, vec, 0u, FALSE);
        goto done;
    }

    /* IRETQ (CF) */
    if (op == 0xCFu) {
        t_uint64 rip = lm_pop64 (ctx);
        t_uint64 cs  = lm_pop64 (ctx);
        t_uint64 rfl = lm_pop64 (ctx);
        t_uint64 rsp = lm_pop64 (ctx);
        t_uint64 ss  = lm_pop64 (ctx);
        if (!ctx->lm_faulted) {
            ctx->rip = rip;
            ctx->seg[SEG_CS] = (uint16)cs;
            ctx->rflags = (rfl & 0x00277FD5ULL) | 2ULL;
            ctx->r64[REG_SP] = rsp;
            ctx->seg[SEG_SS] = (uint16)ss;
        }
        goto done;
    }

    /* IN / OUT (E4..E7, EC..EF) */
    if (op == 0xE4u || op == 0xE5u || op == 0xECu || op == 0xEDu) {
        uint16 port = (op == 0xE4u || op == 0xE5u) ? lm_fetch8 (ctx)
                                                   : (uint16)(ctx->r64[REG_DX] & 0xFFFFu);
        uint32 osz = (op == 0xE4u || op == 0xECu) ? 1u : (pfx66 ? 2u : 4u);
        t_uint64 v = (osz == 1u) ? x86_io_rd8 (port) :
                     (osz == 2u) ? x86_io_rd16 (port) : x86_io_rd32 (port);
        lm_set_gpr (ctx, REG_AX, osz, v, 0);
        goto done;
    }
    if (op == 0xE6u || op == 0xE7u || op == 0xEEu || op == 0xEFu) {
        uint16 port = (op == 0xE6u || op == 0xE7u) ? lm_fetch8 (ctx)
                                                   : (uint16)(ctx->r64[REG_DX] & 0xFFFFu);
        uint32 osz = (op == 0xE6u || op == 0xEEu) ? 1u : (pfx66 ? 2u : 4u);
        t_uint64 v = lm_get_gpr (ctx, REG_AX, osz, 0);
        if (osz == 1u) x86_io_wr8 (port, (uint8)v);
        else if (osz == 2u) x86_io_wr16 (port, (uint16)v);
        else x86_io_wr32 (port, (uint32)v);
        if (x86_acpi_poweroff_requested ())
            return STOP_POWEROFF;
        goto done;
    }

    /* CALL rel32 (E8), JMP rel32 (E9), JMP rel8 (EB) */
    if (op == 0xE8u) {
        int32 disp = (int32)lm_fetch32 (ctx);
        if (ctx->lm_faulted) goto handle_fault;
        lm_push64 (ctx, ctx->rip);
        if (!ctx->lm_faulted) ctx->rip += (t_int64)disp;
        goto done;
    }
    if (op == 0xE9u) {
        int32 disp = (int32)lm_fetch32 (ctx);
        if (!ctx->lm_faulted) ctx->rip += (t_int64)disp;
        goto done;
    }
    if (op == 0xEBu) {
        int8 disp = (int8)lm_fetch8 (ctx);
        if (!ctx->lm_faulted) ctx->rip += (t_int64)disp;
        goto done;
    }

    /* Flag ops & HLT */
    if (op == 0xF4u) { ctx->halted = TRUE; return STOP_HALT; }
    if (op == 0xF5u) { ctx->rflags ^= FL_CF; goto done; }
    if (op == 0xF8u) { ctx->rflags &= ~FL_CF; goto done; }
    if (op == 0xF9u) { ctx->rflags |= FL_CF; goto done; }
    if (op == 0xFAu) { ctx->rflags &= ~FL_IF; goto done; }
    if (op == 0xFBu) { ctx->rflags |= FL_IF; goto done; }
    if (op == 0xFCu) { ctx->rflags &= ~FL_DF; goto done; }
    if (op == 0xFDu) { ctx->rflags |= FL_DF; goto done; }

    /* Group 3: F6/F7 (TEST/NOT/NEG/MUL/IMUL/DIV/IDIV) */
    if (op == 0xF6u || op == 0xF7u) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 osz = (op == 0xF6u) ? 1u : sz;
        uint32 sub = (modrm >> 3) & 7u;
        t_uint64 ea = 0;
        t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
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
        case 3: /* NEG */
            lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, lm_alu (ctx, 5u, 0ULL, a, osz), TRUE, ea);
            break;
        case 4: /* MUL */
            if (osz == 8u) {
                unsigned __int128 prod = (unsigned __int128)ctx->r64[REG_AX] * (unsigned __int128)a;
                ctx->r64[REG_AX] = (t_uint64)prod;
                ctx->r64[REG_DX] = (t_uint64)(prod >> 64);
            } else {
                t_uint64 prod = lm_get_gpr (ctx, REG_AX, osz, rex) * a;
                lm_set_gpr (ctx, REG_AX, osz, prod, rex);
                lm_set_gpr (ctx, REG_DX, osz, prod >> (osz * 8u), rex);
            }
            break;
        case 5: /* IMUL */
            if (osz == 8u) {
                __int128 prod = (__int128)(t_int64)ctx->r64[REG_AX] * (__int128)(t_int64)a;
                ctx->r64[REG_AX] = (t_uint64)prod;
                ctx->r64[REG_DX] = (t_uint64)(prod >> 64);
            } else {
                t_int64 prod = lm_sext_sz (lm_get_gpr (ctx, REG_AX, osz, rex), osz) * lm_sext_sz (a, osz);
                lm_set_gpr (ctx, REG_AX, osz, (t_uint64)prod, rex);
                lm_set_gpr (ctx, REG_DX, osz, ((t_uint64)prod) >> (osz * 8u), rex);
            }
            break;
        default:
            x86_lm_raise_fault (ctx, 6u, 0u);
            break;
        }
        goto done;
    }

    /* Group 5: FF (INC/DEC/CALL/JMP/PUSH) */
    if (op == 0xFFu || op == 0xFEu) {
        uint8 modrm = lm_fetch8 (ctx);
        uint32 sub = (modrm >> 3) & 7u;
        uint32 osz = (op == 0xFEu) ? 1u : sz;
        t_uint64 ea = 0;
        if (sub == 0u || sub == 1u) {
            t_uint64 a = lm_rd_rm (ctx, modrm, osz, rex, addr32, sov, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            t_uint64 saved_cf = ctx->rflags & FL_CF;
            t_uint64 r = lm_alu (ctx, (sub == 0u) ? 0u : 5u, a, 1ULL, osz);
            ctx->rflags = (ctx->rflags & ~FL_CF) | saved_cf;
            lm_wr_rm (ctx, modrm, osz, rex, addr32, sov, r, TRUE, ea);
        } else if (sub == 2u) { /* CALL r/m64 */
            t_uint64 target = lm_rd_rm (ctx, modrm, 8u, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) { lm_push64 (ctx, ctx->rip); ctx->rip = target; }
        } else if (sub == 4u) { /* JMP r/m64 */
            t_uint64 target = lm_rd_rm (ctx, modrm, 8u, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) ctx->rip = target;
        } else if (sub == 6u) { /* PUSH r/m64 */
            t_uint64 v = lm_rd_rm (ctx, modrm, 8u, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted) lm_push64 (ctx, v);
        } else {
            x86_lm_raise_fault (ctx, 6u, 0u);
        }
        goto done;
    }

    /* Two-byte 0x0F opcodes */
    if (op == 0x0Fu) {
        uint8 op2 = lm_fetch8 (ctx);
        if (ctx->lm_faulted) goto handle_fault;

        /* First try MMX/SSE/SSE2/FXSAVE/fences */
        if (x86_sse_exec_0f (ctx, sse_pfx, op2, rex, w64, lm_calc_ea_default))
            goto done;

        /* SYSCALL (0F 05) [AMD64-APM] Vol. 3 */
        if (op2 == 0x05u) {
            ctx->r64[REG_CX] = ctx->rip;
            ctx->r64[11]     = ctx->rflags; /* R11 = RFLAGS */
            ctx->rflags     &= ~ctx->msr_sfmask;
            ctx->seg[SEG_CS] = (uint16)((ctx->msr_star >> 32) & 0xFFFCu);
            ctx->seg[SEG_SS] = (uint16)(ctx->seg[SEG_CS] + 8u);
            ctx->rip         = ctx->msr_lstar;
            goto done;
        }

        /* SYSRET (0F 07) */
        if (op2 == 0x07u) {
            ctx->rip         = ctx->r64[REG_CX];
            ctx->rflags      = (ctx->r64[11] & 0x00277FD5ULL) | 2ULL;
            uint16 base_sel  = (uint16)((ctx->msr_star >> 48) & 0xFFFFu);
            ctx->seg[SEG_CS] = (uint16)(base_sel + (w64 ? 16u : 0u)) | 3u;
            ctx->seg[SEG_SS] = (uint16)(base_sel + 8u) | 3u;
            goto done;
        }

        /* SWAPGS / LGDT / LIDT / SGDT / SIDT / INVLPG (0F 01) */
        if (op2 == 0x01u) {
            uint8 modrm = lm_fetch8 (ctx);
            if (modrm == 0xF8u) { /* SWAPGS [AMD64-APM] Vol. 3 */
                t_uint64 tmp = ctx->msr_gs_base;
                ctx->msr_gs_base = ctx->msr_kgs_base;
                ctx->msr_kgs_base = tmp;
                goto done;
            }
            uint32 sub = (modrm >> 3) & 7u;
            t_uint64 ea = lm_calc_ea_impl (ctx, modrm, rex, addr32, sov);
            if (ctx->lm_faulted) goto handle_fault;
            if (sub == 2u) { /* LGDT */
                uint16 lim = 0; t_uint64 b = 0;
                x86_lm_rd_mem (ctx, ea, &lim, 2u, FALSE);
                x86_lm_rd_mem (ctx, ea + 2u, &b, 8u, FALSE);
                ctx->gdtr.limit = lim; ctx->gdtr.base = (uint32)b;
            } else if (sub == 3u) { /* LIDT */
                uint16 lim = 0; t_uint64 b = 0;
                x86_lm_rd_mem (ctx, ea, &lim, 2u, FALSE);
                x86_lm_rd_mem (ctx, ea + 2u, &b, 8u, FALSE);
                ctx->idtr.limit = lim; ctx->idtr.base = (uint32)b;
            } else if (sub == 7u) { /* INVLPG */
                x86_tlb_flush_all (ctx);
            }
            goto done;
        }

        /* WBINVD (0F 09) */
        if (op2 == 0x09u) goto done;

        /* MOV CRn (0F 20 / 0F 22) */
        if (op2 == 0x20u || op2 == 0x22u) {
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
                if (cr == 0u) { ctx->cr0 = (uint32)v; x86_lm_update_lma (ctx); }
                else if (cr == 2u) ctx->cr2_64 = v;
                else if (cr == 3u) { ctx->cr3_64 = v; ctx->cr3 = (uint32)v; x86_tlb_flush_all (ctx); }
                else if (cr == 4u) { ctx->cr4 = (uint32)v; x86_lm_update_lma (ctx); }
                else if (cr == 8u) ctx->cr8 = (uint8)(v & 0x0Fu);
            }
            goto done;
        }

        /* WRMSR (0F 30), RDTSC (0F 31), RDMSR (0F 32) */
        if (op2 == 0x30u) {
            t_uint64 v = (ctx->r64[REG_DX] << 32) | (ctx->r64[REG_AX] & 0xFFFFFFFFULL);
            lm_wrmsr (ctx, (uint32)(ctx->r64[REG_CX] & 0xFFFFFFFFULL), v);
            goto done;
        }
        if (op2 == 0x31u) {
            ctx->r64[REG_AX] = ctx->tsc & 0xFFFFFFFFULL;
            ctx->r64[REG_DX] = ctx->tsc >> 32;
            goto done;
        }
        if (op2 == 0x32u) {
            t_uint64 v = lm_rdmsr (ctx, (uint32)(ctx->r64[REG_CX] & 0xFFFFFFFFULL));
            ctx->r64[REG_AX] = v & 0xFFFFFFFFULL;
            ctx->r64[REG_DX] = v >> 32;
            goto done;
        }

        /* CMOVcc (0F 40..4F) */
        if (op2 >= 0x40u && op2 <= 0x4Fu) {
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 v = lm_rd_rm (ctx, modrm, sz, rex, addr32, sov, NULL);
            if (!ctx->lm_faulted && lm_cond (ctx, op2 & 0x0Fu))
                lm_set_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, v, rex);
            goto done;
        }

        /* Jcc rel32 (0F 80..8F) */
        if (op2 >= 0x80u && op2 <= 0x8Fu) {
            int32 disp = (int32)lm_fetch32 (ctx);
            if (!ctx->lm_faulted && lm_cond (ctx, op2 & 0x0Fu))
                ctx->rip += (t_int64)disp;
            goto done;
        }

        /* SETcc (0F 90..9F) */
        if (op2 >= 0x90u && op2 <= 0x9Fu) {
            uint8 modrm = lm_fetch8 (ctx);
            lm_wr_rm (ctx, modrm, 1u, rex, addr32, sov, lm_cond (ctx, op2 & 0x0Fu) ? 1ULL : 0ULL, FALSE, 0);
            goto done;
        }

        /* CPUID (0F A2) */
        if (op2 == 0xA2u) { lm_cpuid (ctx); goto done; }

        /* MOVZX (0F B6/B7) & MOVSX (0F BE/BF) */
        if (op2 == 0xB6u || op2 == 0xB7u || op2 == 0xBEu || op2 == 0xBFu) {
            uint8 modrm = lm_fetch8 (ctx);
            uint32 ssz = (op2 == 0xB6u || op2 == 0xBEu) ? 1u : 2u;
            t_uint64 v = lm_rd_rm (ctx, modrm, ssz, rex, addr32, sov, NULL);
            if (ctx->lm_faulted) goto handle_fault;
            if (op2 == 0xBEu || op2 == 0xBFu)
                v = (t_uint64)lm_sext_sz (v, ssz);
            lm_set_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, v, rex);
            goto done;
        }

        /* IMUL r, r/m (0F AF) */
        if (op2 == 0xAFu) {
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 b = lm_rd_rm (ctx, modrm, sz, rex, addr32, sov, NULL);
            if (ctx->lm_faulted) goto handle_fault;
            uint32 rd = ((modrm >> 3) & 7u) | rex_r;
            t_int64 r = lm_sext_sz (lm_get_gpr (ctx, rd, sz, rex), sz) * lm_sext_sz (b, sz);
            lm_set_gpr (ctx, rd, sz, (t_uint64)r, rex);
            goto done;
        }

        /* BSWAP (0F C8..CF) */
        if (op2 >= 0xC8u && op2 <= 0xCFu) {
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

        /* Multi-byte NOP (0F 1F) */
        if (op2 == 0x1Fu) {
            uint8 modrm = lm_fetch8 (ctx);
            if ((modrm >> 6) != 3u)
                (void)lm_calc_ea_impl (ctx, modrm, rex, addr32, sov);
            goto done;
        }

        /* BT (0F A3, 0F BA) */
        if (op2 == 0xA3u || op2 == 0xBAu) {
            uint8 modrm = lm_fetch8 (ctx);
            t_uint64 ea = 0;
            t_uint64 v = lm_rd_rm (ctx, modrm, sz, rex, addr32, sov, &ea);
            if (ctx->lm_faulted) goto handle_fault;
            uint32 bit = (op2 == 0xBAu) ? (lm_fetch8 (ctx) & (sz * 8u - 1u))
                                        : (uint32)(lm_get_gpr (ctx, ((modrm >> 3) & 7u) | rex_r, sz, rex) & (sz * 8u - 1u));
            t_bool set = ((v >> bit) & 1ULL) != 0ULL;
            ctx->rflags = (ctx->rflags & ~FL_CF) | (set ? FL_CF : 0ULL);
            goto done;
        }
    }

    x86_lm_raise_fault (ctx, 6u, 0u); /* #UD */

handle_fault:
    if (ctx->lm_faulted) {
        ctx->rip = start_rip;
        if (ctx->idtr.limit >= 255u) {
            lm_deliver_exception (ctx, ctx->lm_fault_vec, ctx->lm_fault_err,
                                  (ctx->lm_fault_vec == 13u || ctx->lm_fault_vec == 14u));
            return SCPE_OK;
        }
        return STOP_INVOP;
    }

done:
    if (ctx->lm_faulted)
        goto handle_fault;
    ctx->tsc++;
    ctx->eip = (uint32)(ctx->rip & 0xFFFFFFFFULL);
    ctx->eflags = (uint32)(ctx->rflags & FL_MASK);
    return SCPE_OK;
}
