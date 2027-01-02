/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_sse.c: Clean-room MMX, SSE, SSE2, and FXSAVE/FXRSTOR execution engine
 * for the AMD Opteron K8 (x86-64 Long Mode) target.
 *
 * Architecture references:
 *   - [AMD64-APM] AMD64 Architecture Programmer's Manual, Vol. 1, 3 & 4
 *                 (24592, 24594, 26568)
 */

#include "x86_defs.h"
#include <math.h>
#include <string.h>

#define SSE_MXCSR_MASK  0x0000FFFFu

static float u32_to_f32 (uint32 u)
{
    float f;
    memcpy (&f, &u, sizeof (f));
    return f;
}

static uint32 f32_to_u32 (float f)
{
    uint32 u;
    memcpy (&u, &f, sizeof (u));
    return u;
}

static double u64_to_f64 (t_uint64 u)
{
    double d;
    memcpy (&d, &u, sizeof (d));
    return d;
}

static t_uint64 f64_to_u64 (double d)
{
    t_uint64 u;
    memcpy (&u, &d, sizeof (u));
    return u;
}

static uint8 sse_fetch8 (X86_CPU_CTX *ctx)
{
    uint8 b = 0;
    if (!x86_lm_rd_mem (ctx, ctx->rip, &b, 1u, TRUE))
        return 0;
    ctx->rip += 1ULL;
    return b;
}

static inline void sse_get_xmm_bytes (const X86_CPU_CTX *ctx, uint32 reg, uint8 out[16])
{
    memcpy (out, &ctx->xmm[reg & 15u][0], 8);
    memcpy (out + 8, &ctx->xmm[reg & 15u][1], 8);
}

static inline void sse_set_xmm_bytes (X86_CPU_CTX *ctx, uint32 reg, const uint8 in[16])
{
    memcpy (&ctx->xmm[reg & 15u][0], in, 8);
    memcpy (&ctx->xmm[reg & 15u][1], in + 8, 8);
}

/* Mark x87 tag word valid & TOP=0 when entering MMX state (P1-24) */
static inline void mmx_enter (X86_CPU_CTX *ctx)
{
    ctx->fpu.top = 0;
    ctx->fpu.ftw = 0x0000u;
    ctx->fpu.fsw &= ~0x3800u;
}

/*
 * Read SSE/scalar memory operand with exact architectural width (4, 8, or 16 B)
 * so scalar ops never over-read past a page boundary or into MMIO (P1-18).
 */
static t_bool sse_read_rm_sz (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                              uint8 out[16], uint32 mem_sz, t_bool need_align16,
                              t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8))
{
    if ((modrm >> 6) == 3u) {
        uint32 rm = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
        sse_get_xmm_bytes (ctx, rm, out);
        return TRUE;
    }
    t_uint64 ea = read_ea (ctx, modrm, rex);
    if (ctx->lm_faulted)
        return FALSE;
    if (need_align16 && (ea & 0xFULL)) {
        x86_lm_raise_fault (ctx, 13u, 0u); /* #GP(0) misaligned MOVAPS/MOVAPD/MOVDQA */
        return FALSE;
    }
    memset (out, 0, 16);
    return x86_lm_rd_mem (ctx, ea, out, mem_sz, FALSE);
}

static t_bool sse_read_xmm_rm (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                               uint8 out[16],
                               t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8))
{
    return sse_read_rm_sz (ctx, modrm, rex, out, 16u, FALSE, read_ea);
}

static t_bool sse_write_xmm_rm_align (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                                      const uint8 in[16], t_bool need_align16,
                                      t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8))
{
    if ((modrm >> 6) == 3u) {
        uint32 rm = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
        sse_set_xmm_bytes (ctx, rm, in);
        return TRUE;
    }
    t_uint64 ea = read_ea (ctx, modrm, rex);
    if (ctx->lm_faulted)
        return FALSE;
    if (need_align16 && (ea & 0xFULL)) {
        x86_lm_raise_fault (ctx, 13u, 0u);
        return FALSE;
    }
    return x86_lm_wr_mem (ctx, ea, in, 16u);
}

static t_bool mmx_read_rm (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                           t_uint64 *out,
                           t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8))
{
    if ((modrm >> 6) == 3u) {
        *out = ctx->mm[modrm & 7u];
        return TRUE;
    }
    t_uint64 ea = read_ea (ctx, modrm, rex);
    if (ctx->lm_faulted)
        return FALSE;
    return x86_lm_rd_mem (ctx, ea, out, 8u, FALSE);
}

static t_bool mmx_write_rm (X86_CPU_CTX *ctx, uint8 modrm, uint8 rex,
                            t_uint64 val,
                            t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8))
{
    if ((modrm >> 6) == 3u) {
        ctx->mm[modrm & 7u] = val;
        return TRUE;
    }
    t_uint64 ea = read_ea (ctx, modrm, rex);
    if (ctx->lm_faulted)
        return FALSE;
    return x86_lm_wr_mem (ctx, ea, &val, 8u);
}

/* Lazy FPU / SSE trap gate (P0-8) [AMD64-APM] Vol. 2 §11.1 */
static t_bool sse_check_enabled (X86_CPU_CTX *ctx, t_bool need_osfxsr, t_bool is_mmx)
{
    if (ctx->cr0 & CR0_EM) {
        x86_lm_raise_fault (ctx, is_mmx ? 6u : 7u, 0u);
        return FALSE;
    }
    if (need_osfxsr && !(ctx->cr4 & CR4_OSFXSR)) {
        x86_lm_raise_fault (ctx, 6u, 0u); /* #UD */
        return FALSE;
    }
    if (ctx->cr0 & CR0_TS) {
        x86_lm_raise_fault (ctx, 7u, 0u); /* #NM(7) */
        return FALSE;
    }
    return TRUE;
}

void x86_sse_fxsave (X86_CPU_CTX *ctx, t_uint64 va)
{
    if (va & 0xFULL) {
        x86_lm_raise_fault (ctx, 13u, 0u); /* #GP(0) 16-byte alignment required */
        return;
    }
    uint8 area[512];
    memset (area, 0, sizeof (area));
    uint16 sw = (uint16)((ctx->fpu.fsw & ~0x3800u) | ((ctx->fpu.top & 7) << 11));
    memcpy (area + 0, &ctx->fpu.fcw, 2);
    memcpy (area + 2, &sw, 2);
    uint8 ftw = 0;
    for (int i = 0; i < 8; i++) {
        if (((ctx->fpu.ftw >> (i * 2)) & 3u) != 3u)
            ftw |= (uint8)(1u << i);
    }
    area[4] = ftw;
    memcpy (area + 24, &ctx->mxcsr, 4);
    uint32 mxcsr_mask = SSE_MXCSR_MASK;
    memcpy (area + 28, &mxcsr_mask, 4);
    for (int i = 0; i < 8; i++)
        memcpy (area + 32 + i * 16, &ctx->mm[i], 8);
    for (int i = 0; i < 16; i++)
        sse_get_xmm_bytes (ctx, (uint32)i, area + 160 + i * 16);
    x86_lm_wr_mem (ctx, va, area, 512u);
}

void x86_sse_fxrstor (X86_CPU_CTX *ctx, t_uint64 va)
{
    if (va & 0xFULL) {
        x86_lm_raise_fault (ctx, 13u, 0u); /* #GP(0) 16-byte alignment required */
        return;
    }
    uint8 area[512];
    if (!x86_lm_rd_mem (ctx, va, area, 512u, FALSE))
        return;
    uint32 mx = 0x1F80u;
    memcpy (&mx, area + 24, 4);
    if (mx & ~SSE_MXCSR_MASK) {
        x86_lm_raise_fault (ctx, 13u, 0u); /* #GP(0) reserved MXCSR bits set */
        return;
    }
    memcpy (&ctx->fpu.fcw, area + 0, 2);
    uint16 sw = 0;
    memcpy (&sw, area + 2, 2);
    ctx->fpu.fsw = sw;
    ctx->fpu.top = (sw >> 11) & 7;
    /* Reconstruct full 16-bit tag word from abridged FXSAVE tag byte */
    uint8 ftw_ab = area[4];
    uint16 ftw = 0;
    for (int i = 0; i < 8; i++)
        ftw |= (uint16)(((ftw_ab & (1u << i)) ? 0u : 3u) << (i * 2));
    ctx->fpu.ftw = ftw;
    ctx->mxcsr = mx;
    for (int i = 0; i < 8; i++)
        memcpy (&ctx->mm[i], area + 32 + i * 16, 8);
    for (int i = 0; i < 16; i++)
        sse_set_xmm_bytes (ctx, (uint32)i, area + 160 + i * 16);
}

static void sse_set_cmp_flags (X86_CPU_CTX *ctx, double a, double b)
{
    t_uint64 f = ctx->rflags & ~(FL_ZF | FL_PF | FL_CF | FL_OF | FL_SF | FL_AF);
    if (isnan (a) || isnan (b))
        f |= FL_ZF | FL_PF | FL_CF;
    else if (a == b)
        f |= FL_ZF;
    else if (a < b)
        f |= FL_CF;
    ctx->rflags = f;
}

static t_bool sse_fp_cmp (double a, double b, uint8 imm)
{
    t_bool unord = isnan (a) || isnan (b);
    switch (imm & 7u) {
    case 0: return !unord && (a == b);
    case 1: return !unord && (a < b);
    case 2: return !unord && (a <= b);
    case 3: return unord;
    case 4: return unord || (a != b);
    case 5: return unord || !(a < b);
    case 6: return unord || !(a <= b);
    case 7: return !unord;
    default: return FALSE;
    }
}

static double sse_fp_binop (uint8 op, double a, double b)
{
    switch (op) {
    case 0x58: return a + b;
    case 0x5C: return a - b;
    case 0x59: return a * b;
    case 0x5E: return a / b;
    case 0x5D: return (a < b) ? a : b;
    case 0x5F: return (a > b) ? a : b;
    case 0x51: return sqrt (b);
    default:   return b;
    }
}

static float sse_fp_binop_f (uint8 op, float a, float b)
{
    switch (op) {
    case 0x58: return a + b;
    case 0x5C: return a - b;
    case 0x59: return a * b;
    case 0x5E: return a / b;
    case 0x5D: return (a < b) ? a : b;
    case 0x5F: return (a > b) ? a : b;
    case 0x51: return sqrtf (b);
    default:   return b;
    }
}

static inline uint8 sat_u8 (int32 v) { return (v < 0) ? 0u : (v > 255) ? 255u : (uint8)v; }
static inline int8  sat_s8 (int32 v) { return (v < -128) ? -128 : (v > 127) ? 127 : (int8)v; }
static inline int16 sat_s16 (int32 v) { return (v < -32768) ? -32768 : (v > 32767) ? 32767 : (int16)v; }

/*
 * Execute 0x0F-prefixed MMX/SSE/SSE2/FXSAVE instruction in Long Mode.
 * pfx: 0 = none, 0x66 = packed double/int128, 0xF2 = scalar double, 0xF3 = scalar float.
 * Returns TRUE if opcode was handled, FALSE if caller should handle it.
 */
t_bool x86_sse_exec_0f (X86_CPU_CTX *ctx, uint8 pfx, uint8 op, uint8 rex,
                        t_bool is_64,
                        t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8))
{
    /* PREFETCH* (0F 18 /0..3, hint NOP) */
    if (op == 0x18u) {
        uint8 modrm = sse_fetch8 (ctx);
        if (!ctx->lm_faulted && (modrm >> 6) != 3u)
            (void)read_ea (ctx, modrm, rex);
        return TRUE;
    }

    /* EMMS (0F 77) */
    if (op == 0x77u) {
        if (!sse_check_enabled (ctx, FALSE, TRUE))
            return TRUE;
        ctx->fpu.ftw = 0xFFFFu;
        return TRUE;
    }

    /* Group 15: 0F AE (FXSAVE/FXRSTOR/LDMXCSR/STMXCSR/LFENCE/MFENCE/SFENCE/CLFLUSH) */
    if (op == 0xAEu) {
        uint8 modrm = sse_fetch8 (ctx);
        if (ctx->lm_faulted)
            return TRUE;
        uint32 reg = (modrm >> 3) & 7u;
        if ((modrm >> 6) == 3u) {
            if (reg >= 5u && reg <= 7u) /* LFENCE / MFENCE / SFENCE */
                return TRUE;
            x86_lm_raise_fault (ctx, 6u, 0u);
            return TRUE;
        }
        if (reg == 7u) { /* CLFLUSH */
            (void)read_ea (ctx, modrm, rex);
            return TRUE;
        }
        if (reg <= 1u) {
            if (!sse_check_enabled (ctx, FALSE, FALSE))
                return TRUE;
        } else if (reg <= 3u) {
            if (!sse_check_enabled (ctx, TRUE, FALSE))
                return TRUE;
        }
        t_uint64 ea = read_ea (ctx, modrm, rex);
        if (ctx->lm_faulted)
            return TRUE;
        switch (reg) {
        case 0: x86_sse_fxsave (ctx, ea); return TRUE;
        case 1: x86_sse_fxrstor (ctx, ea); return TRUE;
        case 2: {
            uint32 mx = 0;
            if (x86_lm_rd_mem (ctx, ea, &mx, 4u, FALSE)) {
                if (mx & ~SSE_MXCSR_MASK)
                    x86_lm_raise_fault (ctx, 13u, 0u);
                else
                    ctx->mxcsr = mx;
            }
            return TRUE;
        }
        case 3:
            x86_lm_wr_mem (ctx, ea, &ctx->mxcsr, 4u);
            return TRUE;
        default:
            x86_lm_raise_fault (ctx, 6u, 0u);
            return TRUE;
        }
    }

    /* Quick filter: only handle SSE/SSE2/MMX opcodes */
    switch (op) {
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:
    case 0x16: case 0x17:
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F:
    case 0x50: case 0x51: case 0x54: case 0x55: case 0x56: case 0x57:
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
    case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66:
    case 0x67: case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D:
    case 0x6E: case 0x6F: case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x7E: case 0x7F:
    case 0xC2: case 0xC4: case 0xC5: case 0xC6:
    case 0xD1: case 0xD2: case 0xD3: case 0xD4: case 0xD5: case 0xD6: case 0xD7:
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE5: case 0xE7: case 0xE8: case 0xE9:
    case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF:
    case 0xF1: case 0xF2: case 0xF3: case 0xF5: case 0xF8: case 0xF9: case 0xFA:
    case 0xFB: case 0xFC: case 0xFD: case 0xFE:
        break;
    default:
        return FALSE;
    }

    t_bool is_mmx_only = (pfx == 0u) && (op >= 0x60u && op != 0xC2u && op != 0xC6u);
    if (!sse_check_enabled (ctx, !is_mmx_only, is_mmx_only))
        return TRUE;
    if (is_mmx_only)
        mmx_enter (ctx);

    uint8 modrm = sse_fetch8 (ctx);
    if (ctx->lm_faulted)
        return TRUE;
    uint32 reg = ((modrm >> 3) & 7u) | ((rex & 4u) ? 8u : 0u);
    uint32 rm_idx = (modrm & 7u) | ((rex & 1u) ? 8u : 0u);
    uint8 dst[16], src[16];
    memset (dst, 0, sizeof (dst));
    memset (src, 0, sizeof (src));

    /* MOVUPS/MOVUPD/MOVSS/MOVSD/MOVAPS/MOVAPD/MOVDQA/MOVDQU loads */
    if (op == 0x10u || op == 0x28u || op == 0x6Fu) {
        if (op == 0x6Fu && pfx == 0u) {
            t_uint64 v = 0;
            if (mmx_read_rm (ctx, modrm, rex, &v, read_ea))
                ctx->mm[reg & 7u] = v;
            return TRUE;
        }
        if ((op == 0x10u) && (pfx == 0xF3u || pfx == 0xF2u)) {
            uint32 sz = (pfx == 0xF3u) ? 4u : 8u;
            sse_get_xmm_bytes (ctx, reg, dst);
            if ((modrm >> 6) == 3u) {
                sse_get_xmm_bytes (ctx, rm_idx, src);
                memcpy (dst, src, sz);
            } else {
                t_uint64 ea = read_ea (ctx, modrm, rex);
                if (ctx->lm_faulted) return TRUE;
                memset (dst, 0, 16);
                if (!x86_lm_rd_mem (ctx, ea, dst, sz, FALSE)) return TRUE;
            }
            sse_set_xmm_bytes (ctx, reg, dst);
            return TRUE;
        }
        t_bool align16 = (op == 0x28u) || (op == 0x6Fu && pfx == 0x66u);
        if (sse_read_rm_sz (ctx, modrm, rex, src, 16u, align16, read_ea))
            sse_set_xmm_bytes (ctx, reg, src);
        return TRUE;
    }

    /* Stores: 0F 11, 0F 29, 0F 2B (MOVNTPS), 0F 7F, 0F E7 (MOVNTDQ) */
    if (op == 0x11u || op == 0x29u || op == 0x2Bu || op == 0x7Fu || op == 0xE7u) {
        if (op == 0x7Fu && pfx == 0u) {
            mmx_write_rm (ctx, modrm, rex, ctx->mm[reg & 7u], read_ea);
            return TRUE;
        }
        sse_get_xmm_bytes (ctx, reg, src);
        if ((op == 0x11u) && (pfx == 0xF3u || pfx == 0xF2u)) {
            uint32 sz = (pfx == 0xF3u) ? 4u : 8u;
            if ((modrm >> 6) == 3u) {
                sse_get_xmm_bytes (ctx, rm_idx, dst);
                memcpy (dst, src, sz);
                sse_set_xmm_bytes (ctx, rm_idx, dst);
            } else {
                t_uint64 ea = read_ea (ctx, modrm, rex);
                if (ctx->lm_faulted) return TRUE;
                x86_lm_wr_mem (ctx, ea, src, sz);
            }
            return TRUE;
        }
        t_bool align16 = (op == 0x29u) || (op == 0x2Bu) ||
                         (op == 0xE7u) || (op == 0x7Fu && pfx == 0x66u);
        sse_write_xmm_rm_align (ctx, modrm, rex, src, align16, read_ea);
        return TRUE;
    }

    /* MOVLPS/MOVLPD/MOVHLPS (0F 12/13), MOVHPS/MOVHPD/MOVLHPS (0F 16/17) */
    if (op == 0x12u || op == 0x16u) {
        sse_get_xmm_bytes (ctx, reg, dst);
        if ((modrm >> 6) == 3u) {
            sse_get_xmm_bytes (ctx, rm_idx, src);
            if (op == 0x12u) memcpy (dst, src + 8, 8); /* MOVHLPS */
            else             memcpy (dst + 8, src, 8); /* MOVLHPS */
        } else {
            t_uint64 ea = read_ea (ctx, modrm, rex);
            if (ctx->lm_faulted) return TRUE;
            if (op == 0x12u) { if (!x86_lm_rd_mem (ctx, ea, dst, 8u, FALSE)) return TRUE; }
            else             { if (!x86_lm_rd_mem (ctx, ea, dst + 8, 8u, FALSE)) return TRUE; }
        }
        sse_set_xmm_bytes (ctx, reg, dst);
        return TRUE;
    }
    if (op == 0x13u || op == 0x17u) {
        if ((modrm >> 6) == 3u) { x86_lm_raise_fault (ctx, 6u, 0u); return TRUE; }
        t_uint64 ea = read_ea (ctx, modrm, rex);
        if (ctx->lm_faulted) return TRUE;
        sse_get_xmm_bytes (ctx, reg, src);
        x86_lm_wr_mem (ctx, ea, (op == 0x13u) ? src : (src + 8), 8u);
        return TRUE;
    }

    /* MOVD / MOVQ (0F 6E, 0F 7E, 66 0F D6) */
    if (op == 0x6Eu) {
        t_uint64 val = 0;
        uint32 sz = is_64 ? 8u : 4u;
        if ((modrm >> 6) == 3u) {
            val = is_64 ? ctx->r64[rm_idx] : (t_uint64)(uint32)ctx->r64[rm_idx];
        } else {
            t_uint64 ea = read_ea (ctx, modrm, rex);
            if (ctx->lm_faulted) return TRUE;
            if (!x86_lm_rd_mem (ctx, ea, &val, sz, FALSE)) return TRUE;
        }
        if (pfx == 0x66u) {
            ctx->xmm[reg][0] = val;
            ctx->xmm[reg][1] = 0ULL;
        } else {
            ctx->mm[reg & 7u] = val;
        }
        return TRUE;
    }
    if (op == 0x7Eu) {
        if (pfx == 0xF3u) {
            t_uint64 v = 0;
            if ((modrm >> 6) == 3u) {
                v = ctx->xmm[rm_idx][0];
            } else {
                t_uint64 ea = read_ea (ctx, modrm, rex);
                if (ctx->lm_faulted) return TRUE;
                if (!x86_lm_rd_mem (ctx, ea, &v, 8u, FALSE)) return TRUE;
            }
            ctx->xmm[reg][0] = v;
            ctx->xmm[reg][1] = 0ULL;
            return TRUE;
        }
        t_uint64 val = (pfx == 0x66u) ? ctx->xmm[reg][0] : ctx->mm[reg & 7u];
        uint32 sz = is_64 ? 8u : 4u;
        if ((modrm >> 6) == 3u) {
            ctx->r64[rm_idx] = is_64 ? val : (t_uint64)(uint32)val;
        } else {
            t_uint64 ea = read_ea (ctx, modrm, rex);
            if (ctx->lm_faulted) return TRUE;
            x86_lm_wr_mem (ctx, ea, &val, sz);
        }
        return TRUE;
    }
    if (op == 0xD6u && pfx == 0x66u) {
        t_uint64 v = ctx->xmm[reg][0];
        if ((modrm >> 6) == 3u) {
            ctx->xmm[rm_idx][0] = v;
            ctx->xmm[rm_idx][1] = 0ULL;
        } else {
            t_uint64 ea = read_ea (ctx, modrm, rex);
            if (ctx->lm_faulted) return TRUE;
            x86_lm_wr_mem (ctx, ea, &v, 8u);
        }
        return TRUE;
    }

    /* Arithmetic: ADD/SUB/MUL/DIV/SQRT/MIN/MAX (PS/PD/SS/SD) with exact scalar width (P1-18) */
    if (op == 0x58u || op == 0x5Cu || op == 0x59u || op == 0x5Eu ||
        op == 0x51u || op == 0x5Du || op == 0x5Fu) {
        uint32 msz = (pfx == 0xF3u) ? 4u : (pfx == 0xF2u) ? 8u : 16u;
        sse_get_xmm_bytes (ctx, reg, dst);
        if (!sse_read_rm_sz (ctx, modrm, rex, src, msz, FALSE, read_ea))
            return TRUE;
        if (pfx == 0xF2u) {
            double a = u64_to_f64 (ctx->xmm[reg][0]);
            t_uint64 sb; memcpy (&sb, src, 8);
            ctx->xmm[reg][0] = f64_to_u64 (sse_fp_binop (op, a, u64_to_f64 (sb)));
        } else if (pfx == 0xF3u) {
            uint32 au, bu; memcpy (&au, dst, 4); memcpy (&bu, src, 4);
            uint32 ru = f32_to_u32 (sse_fp_binop_f (op, u32_to_f32 (au), u32_to_f32 (bu)));
            memcpy (dst, &ru, 4);
            sse_set_xmm_bytes (ctx, reg, dst);
        } else if (pfx == 0x66u) {
            for (int i = 0; i < 2; i++) {
                t_uint64 au, bu;
                memcpy (&au, dst + i * 8, 8);
                memcpy (&bu, src + i * 8, 8);
                t_uint64 ru = f64_to_u64 (sse_fp_binop (op, u64_to_f64 (au), u64_to_f64 (bu)));
                memcpy (dst + i * 8, &ru, 8);
            }
            sse_set_xmm_bytes (ctx, reg, dst);
        } else {
            for (int i = 0; i < 4; i++) {
                uint32 au, bu;
                memcpy (&au, dst + i * 4, 4);
                memcpy (&bu, src + i * 4, 4);
                uint32 ru = f32_to_u32 (sse_fp_binop_f (op, u32_to_f32 (au), u32_to_f32 (bu)));
                memcpy (dst + i * 4, &ru, 4);
            }
            sse_set_xmm_bytes (ctx, reg, dst);
        }
        return TRUE;
    }

    /* Bitwise FP logic: AND/ANDN/OR/XOR (0F 54..57) */
    if (op >= 0x54u && op <= 0x57u) {
        sse_get_xmm_bytes (ctx, reg, dst);
        if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea))
            return TRUE;
        for (int i = 0; i < 16; i++) {
            if (op == 0x54u) dst[i] &= src[i];
            else if (op == 0x55u) dst[i] = (uint8)((~dst[i]) & src[i]);
            else if (op == 0x56u) dst[i] |= src[i];
            else dst[i] ^= src[i];
        }
        sse_set_xmm_bytes (ctx, reg, dst);
        return TRUE;
    }

    /* UCOMISS/UCOMISD/COMISS/COMISD (0F 2E, 0F 2F) — exact scalar width (P1-18) */
    if (op == 0x2Eu || op == 0x2Fu) {
        uint32 msz = (pfx == 0x66u) ? 8u : 4u;
        if (!sse_read_rm_sz (ctx, modrm, rex, src, msz, FALSE, read_ea))
            return TRUE;
        double a, b;
        if (pfx == 0x66u) {
            t_uint64 bu; memcpy (&bu, src, 8);
            a = u64_to_f64 (ctx->xmm[reg][0]);
            b = u64_to_f64 (bu);
        } else {
            uint32 au = (uint32)(ctx->xmm[reg][0] & 0xFFFFFFFFu);
            uint32 bu; memcpy (&bu, src, 4);
            a = (double)u32_to_f32 (au);
            b = (double)u32_to_f32 (bu);
        }
        sse_set_cmp_flags (ctx, a, b);
        return TRUE;
    }

    /* CMPPS/CMPPD/CMPSS/CMPSD (0F C2) */
    if (op == 0xC2u) {
        uint32 msz = (pfx == 0xF3u) ? 4u : (pfx == 0xF2u) ? 8u : 16u;
        sse_get_xmm_bytes (ctx, reg, dst);
        if (!sse_read_rm_sz (ctx, modrm, rex, src, msz, FALSE, read_ea))
            return TRUE;
        uint8 imm = sse_fetch8 (ctx);
        if (ctx->lm_faulted) return TRUE;
        if (pfx == 0xF2u) {
            t_uint64 au, bu; memcpy (&au, dst, 8); memcpy (&bu, src, 8);
            t_uint64 mask = sse_fp_cmp (u64_to_f64 (au), u64_to_f64 (bu), imm) ? ~0ULL : 0ULL;
            memcpy (dst, &mask, 8);
        } else if (pfx == 0xF3u) {
            uint32 au, bu; memcpy (&au, dst, 4); memcpy (&bu, src, 4);
            uint32 mask = sse_fp_cmp (u32_to_f32 (au), u32_to_f32 (bu), imm) ? ~0u : 0u;
            memcpy (dst, &mask, 4);
        } else if (pfx == 0x66u) {
            for (int i = 0; i < 2; i++) {
                t_uint64 au, bu; memcpy (&au, dst + i * 8, 8); memcpy (&bu, src + i * 8, 8);
                t_uint64 mask = sse_fp_cmp (u64_to_f64 (au), u64_to_f64 (bu), imm) ? ~0ULL : 0ULL;
                memcpy (dst + i * 8, &mask, 8);
            }
        } else {
            for (int i = 0; i < 4; i++) {
                uint32 au, bu; memcpy (&au, dst + i * 4, 4); memcpy (&bu, src + i * 4, 4);
                uint32 mask = sse_fp_cmp (u32_to_f32 (au), u32_to_f32 (bu), imm) ? ~0u : 0u;
                memcpy (dst + i * 4, &mask, 4);
            }
        }
        sse_set_xmm_bytes (ctx, reg, dst);
        return TRUE;
    }

    /* CVTSI2SS / CVTSI2SD (0F 2A) */
    if (op == 0x2Au && (pfx == 0xF2u || pfx == 0xF3u)) {
        t_int64 sval = 0;
        if ((modrm >> 6) == 3u) {
            sval = is_64 ? (t_int64)ctx->r64[rm_idx] : (t_int64)(int32)(uint32)ctx->r64[rm_idx];
        } else {
            t_uint64 ea = read_ea (ctx, modrm, rex);
            if (ctx->lm_faulted) return TRUE;
            if (is_64) {
                t_uint64 tmp = 0;
                if (!x86_lm_rd_mem (ctx, ea, &tmp, 8u, FALSE)) return TRUE;
                sval = (t_int64)tmp;
            } else {
                uint32 tmp = 0;
                if (!x86_lm_rd_mem (ctx, ea, &tmp, 4u, FALSE)) return TRUE;
                sval = (t_int64)(int32)tmp;
            }
        }
        if (pfx == 0xF2u) {
            ctx->xmm[reg][0] = f64_to_u64 ((double)sval);
        } else {
            uint32 f = f32_to_u32 ((float)sval);
            ctx->xmm[reg][0] = (ctx->xmm[reg][0] & 0xFFFFFFFF00000000ULL) | (t_uint64)f;
        }
        return TRUE;
    }

    /* CVTT/CVTSD2SI / CVTT/CVTSS2SI (0F 2C, 0F 2D) — exact scalar width (P1-18) */
    if ((op == 0x2Cu || op == 0x2Du) && (pfx == 0xF2u || pfx == 0xF3u)) {
        uint32 msz = (pfx == 0xF2u) ? 8u : 4u;
        if (!sse_read_rm_sz (ctx, modrm, rex, src, msz, FALSE, read_ea))
            return TRUE;
        double d;
        if (pfx == 0xF2u) {
            t_uint64 bu; memcpy (&bu, src, 8);
            d = u64_to_f64 (bu);
        } else {
            uint32 bu; memcpy (&bu, src, 4);
            d = (double)u32_to_f32 (bu);
        }
        if (op == 0x2Du)
            d = rint (d);
        if (is_64) {
            if (isnan (d) || d >= 9223372036854775808.0 || d < -9223372036854775808.0)
                ctx->r64[reg] = 0x8000000000000000ULL; /* integer indefinite */
            else
                ctx->r64[reg] = (t_uint64)(t_int64)d;
        } else {
            if (isnan (d) || d >= 2147483648.0 || d < -2147483648.0)
                ctx->r64[reg] = 0x80000000ULL;
            else
                ctx->r64[reg] = (t_uint64)(uint32)(int32)d;
        }
        return TRUE;
    }

    /* CVTSS2SD / CVTSD2SS / CVTPS2PD / CVTPD2PS (0F 5A) */
    if (op == 0x5Au) {
        uint32 msz = (pfx == 0xF3u) ? 4u : (pfx == 0xF2u) ? 8u : 16u;
        sse_get_xmm_bytes (ctx, reg, dst);
        if (!sse_read_rm_sz (ctx, modrm, rex, src, msz, FALSE, read_ea))
            return TRUE;
        if (pfx == 0xF3u) {
            uint32 bu; memcpy (&bu, src, 4);
            ctx->xmm[reg][0] = f64_to_u64 ((double)u32_to_f32 (bu));
        } else if (pfx == 0xF2u) {
            t_uint64 bu; memcpy (&bu, src, 8);
            uint32 fu = f32_to_u32 ((float)u64_to_f64 (bu));
            ctx->xmm[reg][0] = (ctx->xmm[reg][0] & 0xFFFFFFFF00000000ULL) | fu;
        } else if (pfx == 0x66u) {
            memset (dst, 0, 16);
            for (int i = 0; i < 2; i++) {
                t_uint64 bu; memcpy (&bu, src + i * 8, 8);
                uint32 fu = f32_to_u32 ((float)u64_to_f64 (bu));
                memcpy (dst + i * 4, &fu, 4);
            }
            sse_set_xmm_bytes (ctx, reg, dst);
        } else {
            for (int i = 0; i < 2; i++) {
                uint32 bu; memcpy (&bu, src + i * 4, 4);
                t_uint64 du = f64_to_u64 ((double)u32_to_f32 (bu));
                memcpy (dst + i * 8, &du, 8);
            }
            sse_set_xmm_bytes (ctx, reg, dst);
        }
        return TRUE;
    }

    /* CVTDQ2PS / CVTPS2DQ / CVTTPS2DQ (0F 5B) */
    if (op == 0x5Bu) {
        if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea))
            return TRUE;
        for (int i = 0; i < 4; i++) {
            if (pfx == 0u) { /* CVTDQ2PS */
                int32 si; memcpy (&si, src + i * 4, 4);
                uint32 fu = f32_to_u32 ((float)si);
                memcpy (dst + i * 4, &fu, 4);
            } else { /* CVTPS2DQ (66) / CVTTPS2DQ (F3) */
                uint32 fu; memcpy (&fu, src + i * 4, 4);
                float f = (pfx == 0x66u) ? rintf (u32_to_f32 (fu)) : u32_to_f32 (fu);
                int32 si = (isnan (f) || f >= 2147483648.0f || f < -2147483648.0f)
                           ? (int32)0x80000000u : (int32)f;
                memcpy (dst + i * 4, &si, 4);
            }
        }
        sse_set_xmm_bytes (ctx, reg, dst);
        return TRUE;
    }

    /* PUNPCKL* (0F 60/61/62/6C) & PUNPCKH* (0F 68/69/6A/6D) (P1-19) */
    if (op == 0x60u || op == 0x61u || op == 0x62u || op == 0x6Cu ||
        op == 0x68u || op == 0x69u || op == 0x6Au || op == 0x6Du) {
        t_bool is_hi = (op == 0x68u || op == 0x69u || op == 0x6Au || op == 0x6Du);
        uint32 esz = (op == 0x60u || op == 0x68u) ? 1u :
                     (op == 0x61u || op == 0x69u) ? 2u :
                     (op == 0x62u || op == 0x6Au) ? 4u : 8u;
        uint32 tot = (pfx == 0x66u) ? 16u : 8u;
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, reg, dst);
            if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea)) return TRUE;
        } else {
            t_uint64 s = 0;
            if (!mmx_read_rm (ctx, modrm, rex, &s, read_ea)) return TRUE;
            memcpy (dst, &ctx->mm[reg & 7u], 8);
            memcpy (src, &s, 8);
        }
        uint8 out[16];
        uint32 half = tot / 2u;
        uint32 base = is_hi ? half : 0u;
        uint32 pairs = half / esz;
        for (uint32 i = 0; i < pairs; i++) {
            memcpy (out + (i * 2u) * esz,       dst + base + i * esz, esz);
            memcpy (out + (i * 2u + 1u) * esz,  src + base + i * esz, esz);
        }
        if (pfx == 0x66u) sse_set_xmm_bytes (ctx, reg, out);
        else memcpy (&ctx->mm[reg & 7u], out, 8);
        return TRUE;
    }

    /* PACKSSWB (0F 63), PACKUSWB (0F 67), PACKSSDW (0F 6B) */
    if (op == 0x63u || op == 0x67u || op == 0x6Bu) {
        uint32 tot = (pfx == 0x66u) ? 16u : 8u;
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, reg, dst);
            if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea)) return TRUE;
        } else {
            t_uint64 s = 0;
            if (!mmx_read_rm (ctx, modrm, rex, &s, read_ea)) return TRUE;
            memcpy (dst, &ctx->mm[reg & 7u], 8);
            memcpy (src, &s, 8);
        }
        uint8 out[16];
        uint32 half = tot / 2u;
        if (op == 0x63u || op == 0x67u) {
            for (uint32 i = 0; i < half; i++) {
                int16 a, b;
                memcpy (&a, dst + i * 2u, 2);
                memcpy (&b, src + i * 2u, 2);
                out[i]        = (op == 0x63u) ? (uint8)sat_s8 (a) : sat_u8 (a);
                out[half + i] = (op == 0x63u) ? (uint8)sat_s8 (b) : sat_u8 (b);
            }
        } else {
            uint32 n = half / 2u;
            for (uint32 i = 0; i < n; i++) {
                int32 a, b;
                memcpy (&a, dst + i * 4u, 4);
                memcpy (&b, src + i * 4u, 4);
                int16 sa = sat_s16 (a), sb = sat_s16 (b);
                memcpy (out + i * 2u, &sa, 2);
                memcpy (out + half + i * 2u, &sb, 2);
            }
        }
        if (pfx == 0x66u) sse_set_xmm_bytes (ctx, reg, out);
        else memcpy (&ctx->mm[reg & 7u], out, 8);
        return TRUE;
    }

    /* MMX & SSE2 Packed Integer Logic: PXOR(EF), POR(EB), PAND(DB), PANDN(DF) */
    if (op == 0xEFu || op == 0xEBu || op == 0xDBu || op == 0xDFu) {
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, reg, dst);
            if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea))
                return TRUE;
            for (int i = 0; i < 16; i++) {
                if (op == 0xEFu) dst[i] ^= src[i];
                else if (op == 0xEBu) dst[i] |= src[i];
                else if (op == 0xDBu) dst[i] &= src[i];
                else dst[i] = (uint8)((~dst[i]) & src[i]);
            }
            sse_set_xmm_bytes (ctx, reg, dst);
        } else {
            t_uint64 s = 0;
            if (!mmx_read_rm (ctx, modrm, rex, &s, read_ea))
                return TRUE;
            t_uint64 *d = &ctx->mm[reg & 7u];
            if (op == 0xEFu) *d ^= s;
            else if (op == 0xEBu) *d |= s;
            else if (op == 0xDBu) *d &= s;
            else *d = (~(*d)) & s;
        }
        return TRUE;
    }

    /* Packed Add/Sub: PADDB/W/D/Q, PSUBB/W/D/Q, PMULLW(D5), PMULHW(E5), PMIN/PMAX(DA/DE/EA/EE) */
    if (op == 0xFCu || op == 0xFDu || op == 0xFEu || op == 0xD4u ||
        op == 0xF8u || op == 0xF9u || op == 0xFAu || op == 0xFBu ||
        op == 0xD5u || op == 0xE5u ||
        op == 0xDAu || op == 0xDEu || op == 0xEAu || op == 0xEEu) {
        uint32 tot = (pfx == 0x66u) ? 16u : 8u;
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, reg, dst);
            if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea)) return TRUE;
        } else {
            t_uint64 s = 0;
            if (!mmx_read_rm (ctx, modrm, rex, &s, read_ea)) return TRUE;
            memcpy (dst, &ctx->mm[reg & 7u], 8);
            memcpy (src, &s, 8);
        }
        if (op == 0xDAu || op == 0xDEu) { /* PMINUB / PMAXUB */
            for (uint32 i = 0; i < tot; i++)
                dst[i] = (op == 0xDAu) ? ((dst[i] < src[i]) ? dst[i] : src[i])
                                       : ((dst[i] > src[i]) ? dst[i] : src[i]);
        } else if (op == 0xEAu || op == 0xEEu || op == 0xD5u || op == 0xE5u) {
            for (uint32 off = 0; off < tot; off += 2u) {
                int16 a, b, r;
                memcpy (&a, dst + off, 2); memcpy (&b, src + off, 2);
                if (op == 0xEAu) r = (a < b) ? a : b;
                else if (op == 0xEEu) r = (a > b) ? a : b;
                else if (op == 0xD5u) r = (int16)((uint16)a * (uint16)b);
                else r = (int16)(((int32)a * (int32)b) >> 16);
                memcpy (dst + off, &r, 2);
            }
        } else {
            t_bool is_add = (op == 0xFCu || op == 0xFDu || op == 0xFEu || op == 0xD4u);
            uint32 esz = (op == 0xFCu || op == 0xF8u) ? 1u :
                         (op == 0xFDu || op == 0xF9u) ? 2u :
                         (op == 0xFEu || op == 0xFAu) ? 4u : 8u;
            for (uint32 off = 0; off < tot; off += esz) {
                if (esz == 1u) {
                    dst[off] = is_add ? (uint8)(dst[off] + src[off]) : (uint8)(dst[off] - src[off]);
                } else if (esz == 2u) {
                    uint16 a, b, r; memcpy (&a, dst + off, 2); memcpy (&b, src + off, 2);
                    r = is_add ? (uint16)(a + b) : (uint16)(a - b);
                    memcpy (dst + off, &r, 2);
                } else if (esz == 4u) {
                    uint32 a, b, r; memcpy (&a, dst + off, 4); memcpy (&b, src + off, 4);
                    r = is_add ? (a + b) : (a - b);
                    memcpy (dst + off, &r, 4);
                } else {
                    t_uint64 a, b, r; memcpy (&a, dst + off, 8); memcpy (&b, src + off, 8);
                    r = is_add ? (a + b) : (a - b);
                    memcpy (dst + off, &r, 8);
                }
            }
        }
        if (pfx == 0x66u) sse_set_xmm_bytes (ctx, reg, dst);
        else memcpy (&ctx->mm[reg & 7u], dst, 8);
        return TRUE;
    }

    /* PMOVMSKB (0F D7) (P1-19) */
    if (op == 0xD7u) {
        uint32 mask = 0;
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, rm_idx, src);
            for (int i = 0; i < 16; i++)
                if (src[i] & 0x80u) mask |= (1u << i);
        } else {
            memcpy (src, &ctx->mm[rm_idx & 7u], 8);
            for (int i = 0; i < 8; i++)
                if (src[i] & 0x80u) mask |= (1u << i);
        }
        ctx->r64[reg] = mask;
        return TRUE;
    }

    /* PINSRW (0F C4) & PEXTRW (0F C5) */
    if (op == 0xC4u) {
        uint16 v = 0;
        if ((modrm >> 6) == 3u) v = (uint16)ctx->r64[rm_idx];
        else {
            t_uint64 ea = read_ea (ctx, modrm, rex);
            if (ctx->lm_faulted) return TRUE;
            if (!x86_lm_rd_mem (ctx, ea, &v, 2u, FALSE)) return TRUE;
        }
        uint8 imm = sse_fetch8 (ctx);
        if (ctx->lm_faulted) return TRUE;
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, reg, dst);
            memcpy (dst + (imm & 7u) * 2u, &v, 2);
            sse_set_xmm_bytes (ctx, reg, dst);
        } else {
            memcpy (dst, &ctx->mm[reg & 7u], 8);
            memcpy (dst + (imm & 3u) * 2u, &v, 2);
            memcpy (&ctx->mm[reg & 7u], dst, 8);
        }
        return TRUE;
    }
    if (op == 0xC5u) {
        uint8 imm = sse_fetch8 (ctx);
        if (ctx->lm_faulted) return TRUE;
        uint16 v = 0;
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, rm_idx, src);
            memcpy (&v, src + (imm & 7u) * 2u, 2);
        } else {
            memcpy (src, &ctx->mm[rm_idx & 7u], 8);
            memcpy (&v, src + (imm & 3u) * 2u, 2);
        }
        ctx->r64[reg] = v;
        return TRUE;
    }

    /* PCMPEQ B/W/D (74/75/76) & PCMPGT B/W/D (64/65/66) */
    if (op == 0x74u || op == 0x75u || op == 0x76u ||
        op == 0x64u || op == 0x65u || op == 0x66u) {
        t_bool is_eq = (op >= 0x74u);
        uint32 esz = (op == 0x74u || op == 0x64u) ? 1u :
                     (op == 0x75u || op == 0x65u) ? 2u : 4u;
        uint32 tot = (pfx == 0x66u) ? 16u : 8u;
        if (pfx == 0x66u) {
            sse_get_xmm_bytes (ctx, reg, dst);
            if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea)) return TRUE;
        } else {
            t_uint64 s = 0;
            if (!mmx_read_rm (ctx, modrm, rex, &s, read_ea)) return TRUE;
            memcpy (dst, &ctx->mm[reg & 7u], 8);
            memcpy (src, &s, 8);
        }
        for (uint32 off = 0; off < tot; off += esz) {
            if (esz == 1u) {
                t_bool m = is_eq ? (dst[off] == src[off]) : ((int8)dst[off] > (int8)src[off]);
                dst[off] = m ? 0xFFu : 0x00u;
            } else if (esz == 2u) {
                int16 a, b; memcpy (&a, dst + off, 2); memcpy (&b, src + off, 2);
                uint16 r = (is_eq ? (a == b) : (a > b)) ? 0xFFFFu : 0u;
                memcpy (dst + off, &r, 2);
            } else {
                int32 a, b; memcpy (&a, dst + off, 4); memcpy (&b, src + off, 4);
                uint32 r = (is_eq ? (a == b) : (a > b)) ? 0xFFFFFFFFu : 0u;
                memcpy (dst + off, &r, 4);
            }
        }
        if (pfx == 0x66u) sse_set_xmm_bytes (ctx, reg, dst);
        else memcpy (&ctx->mm[reg & 7u], dst, 8);
        return TRUE;
    }

    /* PSHUFD (66) / PSHUFLW (F2) / PSHUFHW (F3) / PSHUFW (none) (0F 70) (P1-19) */
    if (op == 0x70u) {
        if (pfx == 0u) {
            t_uint64 s = 0;
            if (!mmx_read_rm (ctx, modrm, rex, &s, read_ea)) return TRUE;
            uint8 imm = sse_fetch8 (ctx);
            if (ctx->lm_faulted) return TRUE;
            memcpy (src, &s, 8);
            for (int i = 0; i < 4; i++)
                memcpy (dst + i * 2, src + ((imm >> (i * 2)) & 3u) * 2, 2);
            memcpy (&ctx->mm[reg & 7u], dst, 8);
            return TRUE;
        }
        if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea)) return TRUE;
        uint8 imm = sse_fetch8 (ctx);
        if (ctx->lm_faulted) return TRUE;
        if (pfx == 0x66u) {
            for (int i = 0; i < 4; i++)
                memcpy (dst + i * 4, src + ((imm >> (i * 2)) & 3u) * 4, 4);
        } else if (pfx == 0xF2u) { /* PSHUFLW */
            for (int i = 0; i < 4; i++)
                memcpy (dst + i * 2, src + ((imm >> (i * 2)) & 3u) * 2, 2);
            memcpy (dst + 8, src + 8, 8);
        } else { /* PSHUFHW */
            memcpy (dst, src, 8);
            for (int i = 0; i < 4; i++)
                memcpy (dst + 8 + i * 2, src + 8 + ((imm >> (i * 2)) & 3u) * 2, 2);
        }
        sse_set_xmm_bytes (ctx, reg, dst);
        return TRUE;
    }

    /* SHUFPS / SHUFPD (0F C6) */
    if (op == 0xC6u) {
        sse_get_xmm_bytes (ctx, reg, dst);
        if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea)) return TRUE;
        uint8 imm = sse_fetch8 (ctx);
        if (ctx->lm_faulted) return TRUE;
        uint8 out[16];
        if (pfx == 0x66u) {
            memcpy (out + 0, dst + ((imm & 1u) ? 8 : 0), 8);
            memcpy (out + 8, src + ((imm & 2u) ? 8 : 0), 8);
        } else {
            memcpy (out + 0,  dst + (((imm >> 0) & 3u) * 4), 4);
            memcpy (out + 4,  dst + (((imm >> 2) & 3u) * 4), 4);
            memcpy (out + 8,  src + (((imm >> 4) & 3u) * 4), 4);
            memcpy (out + 12, src + (((imm >> 6) & 3u) * 4), 4);
        }
        sse_set_xmm_bytes (ctx, reg, out);
        return TRUE;
    }

    /* Shift immediate groups: 0F 71 (W), 0F 72 (D), 0F 73 (Q/DQ) */
    if (op == 0x71u || op == 0x72u || op == 0x73u) {
        uint8 imm = sse_fetch8 (ctx);
        if (ctx->lm_faulted) return TRUE;
        uint32 sub = (modrm >> 3) & 7u;
        uint32 esz = (op == 0x71u) ? 2u : (op == 0x72u) ? 4u : 8u;
        uint32 tot = (pfx == 0x66u) ? 16u : 8u;
        if (pfx == 0x66u)
            sse_get_xmm_bytes (ctx, rm_idx, dst);
        else
            memcpy (dst, &ctx->mm[rm_idx & 7u], 8);

        if (pfx == 0x66u && op == 0x73u && (sub == 3u || sub == 7u)) {
            uint8 out[16]; memset (out, 0, 16);
            if (imm < 16u) {
                if (sub == 3u) memcpy (out, dst + imm, 16u - imm);
                else memcpy (out + imm, dst, 16u - imm);
            }
            sse_set_xmm_bytes (ctx, rm_idx, out);
            return TRUE;
        }
        for (uint32 off = 0; off < tot; off += esz) {
            if (esz == 2u) {
                uint16 v; memcpy (&v, dst + off, 2);
                if (sub == 2u) v = (imm >= 16u) ? 0u : (uint16)(v >> imm);
                else if (sub == 4u) v = (imm >= 16u) ? (uint16)((int16)v >> 15) : (uint16)((int16)v >> imm);
                else if (sub == 6u) v = (imm >= 16u) ? 0u : (uint16)(v << imm);
                memcpy (dst + off, &v, 2);
            } else if (esz == 4u) {
                uint32 v; memcpy (&v, dst + off, 4);
                if (sub == 2u) v = (imm >= 32u) ? 0u : (v >> imm);
                else if (sub == 4u) v = (imm >= 32u) ? (uint32)((int32)v >> 31) : (uint32)((int32)v >> imm);
                else if (sub == 6u) v = (imm >= 32u) ? 0u : (v << imm);
                memcpy (dst + off, &v, 4);
            } else {
                t_uint64 v; memcpy (&v, dst + off, 8);
                if (sub == 2u) v = (imm >= 64u) ? 0ULL : (v >> imm);
                else if (sub == 6u) v = (imm >= 64u) ? 0ULL : (v << imm);
                memcpy (dst + off, &v, 8);
            }
        }
        if (pfx == 0x66u) sse_set_xmm_bytes (ctx, rm_idx, dst);
        else memcpy (&ctx->mm[rm_idx & 7u], dst, 8);
        return TRUE;
    }

    /* UNPCKLPS/PD (0F 14) & UNPCKHPS/PD (0F 15) */
    if (op == 0x14u || op == 0x15u) {
        sse_get_xmm_bytes (ctx, reg, dst);
        if (!sse_read_xmm_rm (ctx, modrm, rex, src, read_ea)) return TRUE;
        uint8 out[16];
        if (pfx == 0x66u) {
            uint32 off = (op == 0x15u) ? 8u : 0u;
            memcpy (out + 0, dst + off, 8);
            memcpy (out + 8, src + off, 8);
        } else {
            uint32 off = (op == 0x15u) ? 8u : 0u;
            memcpy (out + 0,  dst + off,     4);
            memcpy (out + 4,  src + off,     4);
            memcpy (out + 8,  dst + off + 4, 4);
            memcpy (out + 12, src + off + 4, 4);
        }
        sse_set_xmm_bytes (ctx, reg, out);
        return TRUE;
    }

    /* MOVMSKPS / MOVMSKPD (0F 50) */
    if (op == 0x50u) {
        sse_get_xmm_bytes (ctx, rm_idx, src);
        uint32 mask = 0;
        if (pfx == 0x66u) {
            if (src[7] & 0x80u) mask |= 1u;
            if (src[15] & 0x80u) mask |= 2u;
        } else {
            for (int i = 0; i < 4; i++)
                if (src[i * 4 + 3] & 0x80u) mask |= (1u << i);
        }
        ctx->r64[reg] = mask;
        return TRUE;
    }

    return FALSE;
}
