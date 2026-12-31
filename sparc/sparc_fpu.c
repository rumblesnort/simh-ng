/* sparc_fpu.c: SPARC v9 FPU and UltraSPARC VIS 1.0 implementation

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

   Clean-Room Sources Cited:
     [SPARCV9] The SPARC Architecture Manual, Version 9 (Ch. 6, Appendix A)
     [US2I]    UltraSPARC-IIi User's Manual (VIS 1.0 instructions)
*/

#include "sparc_defs.h"
#include <fenv.h>
#include <math.h>
#include <string.h>

static SIM_INLINE int sparc_fpu_begin_round(const SPARC_CPU *cpu)
{
    uint32 rm = (uint32)((cpu->fsr >> FSR_RD_SHIFT) & 3u);
    if (rm == 0u)
        return 0;
    /* SPARC v9 FSR.RD: 0=nearest, 1=toward-zero, 2=+inf, 3=-inf [SPARCV9 Table 9] */
    switch (rm) {
    case 1u: fesetround(FE_TOWARDZERO); break;
    case 2u: fesetround(FE_UPWARD);     break;
    case 3u: fesetround(FE_DOWNWARD);   break;
    default: break;
    }
    return 1;
}

static SIM_INLINE void sparc_fpu_end_round(int changed)
{
    if (changed)
        fesetround(FE_TONEAREST);
}

static SIM_INLINE float get_f32(const SPARC_CPU *cpu, uint32 r)
{
    float v;
    memcpy(&v, &cpu->f[r & 0x1Fu], sizeof(v));
    return v;
}

static SIM_INLINE void set_f32(SPARC_CPU *cpu, uint32 r, float v)
{
    memcpy(&cpu->f[r & 0x1Fu], &v, sizeof(v));
    cpu->fprs |= FPRS_DL;
}

static SIM_INLINE double get_f64(const SPARC_CPU *cpu, uint32 r)
{
    uint32 idx = SPARC_DFREG(r);
    t_uint64 bits = ((t_uint64)cpu->f[idx] << 32) | (t_uint64)cpu->f[idx + 1];
    double v;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

static SIM_INLINE void set_f64(SPARC_CPU *cpu, uint32 r, double v)
{
    uint32 idx = SPARC_DFREG(r);
    t_uint64 bits;
    memcpy(&bits, &v, sizeof(bits));
    cpu->f[idx] = (uint32)(bits >> 32);
    cpu->f[idx + 1] = (uint32)bits;
    cpu->fprs |= (idx < 32) ? FPRS_DL : FPRS_DU;
}

static SIM_INLINE t_uint64 get_f64_bits(const SPARC_CPU *cpu, uint32 r)
{
    uint32 idx = SPARC_DFREG(r);
    return ((t_uint64)cpu->f[idx] << 32) | (t_uint64)cpu->f[idx + 1];
}

static SIM_INLINE void set_f64_bits(SPARC_CPU *cpu, uint32 r, t_uint64 bits)
{
    uint32 idx = SPARC_DFREG(r);
    cpu->f[idx] = (uint32)(bits >> 32);
    cpu->f[idx + 1] = (uint32)bits;
    cpu->fprs |= (idx < 32) ? FPRS_DL : FPRS_DU;
}

/* [SPARCV9] A.15: Saturating float/double-to-int conversions (always RZ; NaN -> MAX). */
static SIM_INLINE int32 sparc_ftoi(double v)
{
    if (isnan(v) || v >= 2147483648.0)
        return 0x7FFFFFFF;
    if (v <= -2147483649.0)
        return (-0x7FFFFFFF - 1);
    return (int32)trunc(v);
}

static SIM_INLINE t_int64 sparc_ftox(double v)
{
    if (isnan(v) || v >= 9223372036854775808.0)
        return 0x7FFFFFFFFFFFFFFFLL;
    if (v < -9223372036854775808.0)
        return (-0x7FFFFFFFFFFFFFFFLL - 1LL);
    return (t_int64)trunc(v);
}

static t_bool check_fp_enabled(SPARC_CPU *cpu)
{
    /*
     * Return FALSE immediately after raising TT_FP_DIS: sparc_trap() sets
     * PSTATE.PEF=1 on trap entry per [SPARCV9] Sec. 7.5.1, so re-checking
     * PSTATE.PEF after check_fp_enabled() falsely sees PEF=1 and executes the
     * faulting FP/VIS instruction inside the TT_FP_DIS handler (crashing NetBSD
     * 11.1 OpenSSL probing faesencx with a recursive TT_ILL_INSN at pc=0x1000400).
     */
    if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) {
        sparc_trap(cpu, TT_FP_DIS);
        return FALSE;
    }
    return TRUE;
}

static void set_fcc(SPARC_CPU *cpu, uint32 cc, uint32 fcc_val)
{
    static const uint32 shifts[4] = {
        FSR_FCC0_SHIFT, FSR_FCC1_SHIFT, FSR_FCC2_SHIFT, FSR_FCC3_SHIFT
    };
    uint32 sh = shifts[cc & 3u];
    cpu->fsr = (cpu->fsr & ~(0x3ULL << sh)) | ((t_uint64)(fcc_val & 3u) << sh);
}

void sparc_exec_fpop1(SPARC_CPU *cpu, uint32 insn)
{
    uint32 opf = SPARC_OPF(insn);
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rs2 = SPARC_RS2(insn);
    uint32 rd  = SPARC_RD(insn);

    if (!check_fp_enabled(cpu))
        return;

    switch (opf) {
    case 0x001: cpu->f[rd & 0x1Fu] = cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FMOVs */
    case 0x002: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs2)); break; /* FMOVd */
    case 0x005: cpu->f[rd & 0x1Fu] = cpu->f[rs2 & 0x1Fu] ^ 0x80000000u; cpu->fprs |= FPRS_DL; break; /* FNEGs */
    case 0x006: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs2) ^ (1ULL << 63)); break; /* FNEGd */
    case 0x009: cpu->f[rd & 0x1Fu] = cpu->f[rs2 & 0x1Fu] & 0x7FFFFFFFu; cpu->fprs |= FPRS_DL; break; /* FABSs */
    case 0x00A: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs2) & ~(1ULL << 63)); break; /* FABSd */
    case 0x029: { /* FSQRTs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile float b = get_f32(cpu, rs2);
        volatile float r = sqrtf(b);
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x02A: { /* FSQRTd */
        int chg = sparc_fpu_begin_round(cpu);
        volatile double b = get_f64(cpu, rs2);
        volatile double r = sqrt(b);
        sparc_fpu_end_round(chg);
        set_f64(cpu, rd, r);
        break;
    }
    case 0x041: { /* FADDs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile float a = get_f32(cpu, rs1), b = get_f32(cpu, rs2);
        volatile float r = a + b;
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x042: { /* FADDd */
        int chg = sparc_fpu_begin_round(cpu);
        volatile double a = get_f64(cpu, rs1), b = get_f64(cpu, rs2);
        volatile double r = a + b;
        sparc_fpu_end_round(chg);
        set_f64(cpu, rd, r);
        break;
    }
    case 0x045: { /* FSUBs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile float a = get_f32(cpu, rs1), b = get_f32(cpu, rs2);
        volatile float r = a - b;
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x046: { /* FSUBd */
        int chg = sparc_fpu_begin_round(cpu);
        volatile double a = get_f64(cpu, rs1), b = get_f64(cpu, rs2);
        volatile double r = a - b;
        sparc_fpu_end_round(chg);
        set_f64(cpu, rd, r);
        break;
    }
    case 0x049: { /* FMULs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile float a = get_f32(cpu, rs1), b = get_f32(cpu, rs2);
        volatile float r = a * b;
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x04A: { /* FMULd */
        int chg = sparc_fpu_begin_round(cpu);
        volatile double a = get_f64(cpu, rs1), b = get_f64(cpu, rs2);
        volatile double r = a * b;
        sparc_fpu_end_round(chg);
        set_f64(cpu, rd, r);
        break;
    }
    case 0x04D: { /* FDIVs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile float a = get_f32(cpu, rs1), b = get_f32(cpu, rs2);
        volatile float r = a / b;
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x04E: { /* FDIVd */
        int chg = sparc_fpu_begin_round(cpu);
        volatile double a = get_f64(cpu, rs1), b = get_f64(cpu, rs2);
        volatile double r = a / b;
        sparc_fpu_end_round(chg);
        set_f64(cpu, rd, r);
        break;
    }
    case 0x069: { /* FsMULd */
        int chg = sparc_fpu_begin_round(cpu);
        volatile double a = (double)get_f32(cpu, rs1), b = (double)get_f32(cpu, rs2);
        volatile double r = a * b;
        sparc_fpu_end_round(chg);
        set_f64(cpu, rd, r);
        break;
    }
    case 0x081: set_f64_bits(cpu, rd, (t_uint64)sparc_ftox((double)get_f32(cpu, rs2))); break; /* FsTOx (always RZ) [SPARCV9 A.15] */
    case 0x082: set_f64_bits(cpu, rd, (t_uint64)sparc_ftox(get_f64(cpu, rs2))); break; /* FdTOx (always RZ) [SPARCV9 A.15] */
    case 0x084: { /* FxTOs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile t_int64 iv = (t_int64)get_f64_bits(cpu, rs2);
        volatile float r = (float)iv;
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x088: { /* FxTOd */
        int chg = sparc_fpu_begin_round(cpu);
        volatile t_int64 iv = (t_int64)get_f64_bits(cpu, rs2);
        volatile double r = (double)iv;
        sparc_fpu_end_round(chg);
        set_f64(cpu, rd, r);
        break;
    }
    case 0x0C4: { /* FiTOs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile int32 iv = (int32)cpu->f[rs2 & 0x1Fu];
        volatile float r = (float)iv;
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x0C6: { /* FdTOs */
        int chg = sparc_fpu_begin_round(cpu);
        volatile double dv = get_f64(cpu, rs2);
        volatile float r = (float)dv;
        sparc_fpu_end_round(chg);
        set_f32(cpu, rd, r);
        break;
    }
    case 0x0C8: set_f64(cpu, rd, (double)(int32)cpu->f[rs2 & 0x1Fu]); break; /* FiTOd (exact) */
    case 0x0C9: set_f64(cpu, rd, (double)get_f32(cpu, rs2)); break; /* FsTOd (exact) */
    case 0x0D1: { int32 iv = sparc_ftoi((double)get_f32(cpu, rs2)); memcpy(&cpu->f[rd & 0x1Fu], &iv, 4); cpu->fprs |= FPRS_DL; break; } /* FsTOi [SPARCV9 A.15] */
    case 0x0D2: { int32 iv = sparc_ftoi(get_f64(cpu, rs2)); memcpy(&cpu->f[rd & 0x1Fu], &iv, 4); cpu->fprs |= FPRS_DL; break; } /* FdTOi [SPARCV9 A.15] */
    case 0x003: case 0x007: case 0x00B: case 0x02B:
    case 0x043: case 0x047: case 0x04B: case 0x04F:
    case 0x06E: case 0x083: case 0x08C: case 0x0C7:
    case 0x0CB: case 0x0CC: case 0x0CD: case 0x0CE: case 0x0D3:
        /* Quad FP operations raise fp_exception_other with ftt = unimplemented_FPop */
        cpu->fsr = (cpu->fsr & ~FSR_FTT_MASK) | ((t_uint64)FSR_FTT_UNIMP << FSR_FTT_SHIFT);
        sparc_trap(cpu, TT_FP_OTHER);
        break;
    default:
        cpu->fsr = (cpu->fsr & ~FSR_FTT_MASK) | ((t_uint64)FSR_FTT_UNIMP << FSR_FTT_SHIFT);
        sparc_trap(cpu, TT_FP_OTHER);
        break;
    }
}

void sparc_exec_fpop2(SPARC_CPU *cpu, uint32 insn)
{
    uint32 opf = SPARC_OPF(insn);
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rs2 = SPARC_RS2(insn);
    uint32 rd  = SPARC_RD(insn);
    uint32 cc  = rd & 3u;

    if (!check_fp_enabled(cpu))
        return;

    /* FCMPs / FCMPEs */
    if (opf == 0x051 || opf == 0x055) {
        float a = get_f32(cpu, rs1), b = get_f32(cpu, rs2);
        uint32 res = (isnan(a) || isnan(b)) ? 3 : (a < b) ? 1 : (a > b) ? 2 : 0;
        set_fcc(cpu, cc, res);
        return;
    }
    /* FCMPd / FCMPEd */
    if (opf == 0x052 || opf == 0x056) {
        double a = get_f64(cpu, rs1), b = get_f64(cpu, rs2);
        uint32 res = (isnan(a) || isnan(b)) ? 3 : (a < b) ? 1 : (a > b) ? 2 : 0;
        set_fcc(cpu, cc, res);
        return;
    }
    /* FMOVcc: insn[18] == 0, opf[5:0] = 0x01 (s) or 0x02 (d) with opf_cc in insn[13:11] */
    {
        uint32 low6 = opf & 0x3Fu;
        uint32 low5 = opf & 0x1Fu;
        uint32 opf_cc = (insn >> 11) & 0x7u;
        uint32 cond = SPARC_MCOND(insn);
        if (((insn & (1u << 18)) == 0) && (low6 == 0x01 || low6 == 0x02)) {
            t_bool take = FALSE;
            if (opf_cc == 4)      take = sparc_eval_icc_xcc(cpu->ccr, cond, FALSE);
            else if (opf_cc == 6) take = sparc_eval_icc_xcc(cpu->ccr, cond, TRUE);
            else if (opf_cc < 4)  take = sparc_eval_fcc(cpu->fsr, opf_cc, cond);
            if (take) {
                if (low6 == 0x01) {
                    cpu->f[rd & 0x1Fu] = cpu->f[rs2 & 0x1Fu];
                    cpu->fprs |= FPRS_DL;
                } else {
                    set_f64_bits(cpu, rd, get_f64_bits(cpu, rs2));
                }
            }
            return;
        }
        /* FMOVr: bit 13 == 0, rcond = insn[12:10], low5 = 0x05 (s) or 0x06 (d) */
        if (!SPARC_I(insn) && (low5 == 0x05 || low5 == 0x06)) {
            t_int64 v = (t_int64)sparc_get_reg(cpu, rs1);
            uint32 rcond = SPARC_RCOND(insn);
            t_bool take = FALSE;
            switch (rcond) {
            case 1: take = (v == 0); break;
            case 2: take = (v <= 0); break;
            case 3: take = (v < 0);  break;
            case 5: take = (v != 0); break;
            case 6: take = (v > 0);  break;
            case 7: take = (v >= 0); break;
            default: break;
            }
            if (take) {
                if (low5 == 0x05) {
                    cpu->f[rd & 0x1Fu] = cpu->f[rs2 & 0x1Fu];
                    cpu->fprs |= FPRS_DL;
                } else {
                    set_f64_bits(cpu, rd, get_f64_bits(cpu, rs2));
                }
            }
            return;
        }
    }

    cpu->fsr = (cpu->fsr & ~FSR_FTT_MASK) | ((t_uint64)FSR_FTT_UNIMP << FSR_FTT_SHIFT);
    sparc_trap(cpu, TT_FP_OTHER);
}

void sparc_exec_vis(SPARC_CPU *cpu, uint32 insn)
{
    uint32 opf = SPARC_OPF(insn);
    uint32 rs1 = SPARC_RS1(insn);
    uint32 rs2 = SPARC_RS2(insn);
    uint32 rd  = SPARC_RD(insn);

    /* ALIGNADDR / ALIGNADDRL do not require FEF */
    if (opf == 0x018 || opf == 0x01A) {
        t_uint64 sum = sparc_get_reg(cpu, rs1) + sparc_get_reg(cpu, rs2);
        uint32 off = (uint32)(sum & 7u);
        if (opf == 0x01A)
            off = (8u - off) & 7u;
        cpu->gsr = (cpu->gsr & ~7ULL) | (t_uint64)off;
        sparc_set_reg(cpu, rd, sum & ~7ULL);
        return;
    }

    if (opf == 0x080) { /* SHUTDOWN */
        return;
    }

    /* EDGE8/8L/16/16L/32/32L (integer-only, do not require FEF) */
    if (opf == 0x000 || opf == 0x002 || opf == 0x004 ||
        opf == 0x006 || opf == 0x008 || opf == 0x00A) {
        t_uint64 a = sparc_get_reg(cpu, rs1);
        t_uint64 b = sparc_get_reg(cpu, rs2);
        t_uint64 res = a - b;
        uint32 a32 = (uint32)a, b32 = (uint32)b, r32 = (uint32)res;
        uint32 ccr = 0;
        t_uint64 aa = (cpu->pstate & PSTATE_AM) ? (a & 0xFFFFFFFFULL) : a;
        t_uint64 bb = (cpu->pstate & PSTATE_AM) ? (b & 0xFFFFFFFFULL) : b;
        t_bool same = ((aa & ~7ULL) == (bb & ~7ULL));
        uint32 l = 0, r = 0, mask = 0;

        if (r32 >> 31) ccr |= CCR_ICC_N;
        if (r32 == 0)  ccr |= CCR_ICC_Z;
        if ((((a32 ^ b32) & (a32 ^ r32)) >> 31) & 1u) ccr |= CCR_ICC_V;
        if ((t_uint64)a32 < (t_uint64)b32) ccr |= CCR_ICC_C;
        if (res >> 63) ccr |= CCR_XCC_N;
        if (res == 0)  ccr |= CCR_XCC_Z;
        if ((((a ^ b) & (a ^ res)) >> 63) & 1ULL) ccr |= CCR_XCC_V;
        if (a < b) ccr |= CCR_XCC_C;
        cpu->ccr = ccr;

        switch (opf) {
        case 0x000: l = 0xFFu >> (a & 7u); r = (0xFFu << (7u - (b & 7u))) & 0xFFu; break;
        case 0x002: l = (0xFFu << (a & 7u)) & 0xFFu; r = 0xFFu >> (7u - (b & 7u)); break;
        case 0x004: l = 0xFu >> ((a >> 1) & 3u); r = (0xFu << (3u - ((b >> 1) & 3u))) & 0xFu; break;
        case 0x006: l = (0xFu << ((a >> 1) & 3u)) & 0xFu; r = 0xFu >> (3u - ((b >> 1) & 3u)); break;
        case 0x008: l = 0x3u >> ((a >> 2) & 1u); r = (0x3u << (1u - ((b >> 2) & 1u))) & 0x3u; break;
        case 0x00A: l = (0x3u << ((a >> 2) & 1u)) & 0x3u; r = 0x3u >> (1u - ((b >> 2) & 1u)); break;
        }
        mask = same ? (l & r) : l;
        sparc_set_reg(cpu, rd, mask);
        return;
    }

    if (!check_fp_enabled(cpu))
        return;

    switch (opf) {
    case 0x020: case 0x022: case 0x024: case 0x026:
    case 0x028: case 0x02A: case 0x02C: case 0x02E: {
        t_uint64 a = get_f64_bits(cpu, rs1);
        t_uint64 b = get_f64_bits(cpu, rs2);
        uint32 mask = 0, i;
        if (opf == 0x020 || opf == 0x022 || opf == 0x028 || opf == 0x02A) {
            for (i = 0; i < 4; i++) {
                uint32 sh = i * 16u;
                int16 sa = (int16)(uint16)(a >> sh);
                int16 sb = (int16)(uint16)(b >> sh);
                t_bool hit = (opf == 0x020) ? (sa <= sb) :
                             (opf == 0x022) ? (sa != sb) :
                             (opf == 0x028) ? (sa > sb) : (sa == sb);
                if (hit) mask |= (1u << i);
            }
        } else {
            for (i = 0; i < 2; i++) {
                uint32 sh = i * 32u;
                int32 sa = (int32)(uint32)(a >> sh);
                int32 sb = (int32)(uint32)(b >> sh);
                t_bool hit = (opf == 0x024) ? (sa <= sb) :
                             (opf == 0x026) ? (sa != sb) :
                             (opf == 0x02C) ? (sa > sb) : (sa == sb);
                if (hit) mask |= (1u << i);
            }
        }
        sparc_set_reg(cpu, rd, mask);
        break;
    }
    case 0x031: case 0x033: case 0x035: { /* FMUL8x16, FMUL8x16AU, FMUL8x16AL [US2I Ch.13] */
        uint32 a32 = cpu->f[rs1 & 0x1Fu];
        t_uint64 b64 = (opf == 0x031) ? get_f64_bits(cpu, rs2) : 0ULL;
        uint32 b32 = (opf != 0x031) ? cpu->f[rs2 & 0x1Fu] : 0u;
        t_uint64 res = 0ULL;
        int i;
        for (i = 0; i < 4; i++) {
            int32 u = (int32)((a32 >> (i * 8)) & 0xFFu);
            int32 v = (opf == 0x031) ? (int32)(int16)(uint16)(b64 >> (i * 16)) :
                      (opf == 0x033) ? (int32)(int16)(uint16)(b32 >> 16) :
                                       (int32)(int16)(uint16)(b32 & 0xFFFFu);
            int32 p = u * v + 0x80;
            int32 q = (p >= 0) ? (p >> 8) : -(((-p) + 0xFF) >> 8);
            res |= ((t_uint64)(uint16)(int16)q) << (i * 16);
        }
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x036: case 0x037: { /* FMUL8SUx16, FMUL8ULx16 [US2I Ch.13] */
        t_uint64 a64 = get_f64_bits(cpu, rs1);
        t_uint64 b64 = get_f64_bits(cpu, rs2);
        t_uint64 res = 0ULL;
        int i;
        for (i = 0; i < 4; i++) {
            uint16 aw = (uint16)(a64 >> (i * 16));
            int32 v = (int32)(int16)(uint16)(b64 >> (i * 16));
            int32 q;
            if (opf == 0x036) {
                int32 u = (int32)(int8)(uint8)(aw >> 8);
                int32 p = u * v + 0x80;
                q = (p >= 0) ? (p >> 8) : -(((-p) + 0xFF) >> 8);
            } else {
                int32 u = (int32)(aw & 0xFFu);
                int32 p = u * v + 0x8000;
                q = (p >= 0) ? (p >> 16) : -(((-p) + 0xFFFF) >> 16);
            }
            res |= ((t_uint64)(uint16)(int16)q) << (i * 16);
        }
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x038: case 0x039: { /* FMULD8SUx16, FMULD8ULx16 [US2I Ch.13] */
        uint32 a32 = cpu->f[rs1 & 0x1Fu];
        uint32 b32 = cpu->f[rs2 & 0x1Fu];
        t_uint64 res = 0ULL;
        int i;
        for (i = 0; i < 2; i++) {
            uint16 aw = (uint16)(a32 >> (i * 16));
            int32 v = (int32)(int16)(uint16)(b32 >> (i * 16));
            uint32 out32;
            if (opf == 0x038) {
                int32 u = (int32)(int8)(uint8)(aw >> 8);
                out32 = (uint32)(u * v) << 8;
            } else {
                int32 u = (int32)(aw & 0xFFu);
                out32 = (uint32)(u * v);
            }
            res |= ((t_uint64)out32) << (i * 32);
        }
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x03A: { /* FPACK32 [US2I Ch.13] */
        t_uint64 a64 = get_f64_bits(cpu, rs1);
        t_uint64 b64 = get_f64_bits(cpu, rs2);
        uint32 sf = (uint32)((cpu->gsr >> 3) & 0x1Fu);
        t_uint64 res = 0ULL;
        int i;
        for (i = 0; i < 2; i++) {
            int32 v = (int32)(uint32)(a64 >> (i * 32));
            t_int64 sv = (t_int64)((t_uint64)(t_int64)v << sf) >> 23;
            uint32 byte_v = (sv < 0) ? 0u : (sv > 255) ? 255u : (uint32)sv;
            uint32 lane_b = (uint32)(b64 >> (i * 32));
            uint32 out32 = (lane_b << 8) | byte_v;
            res |= ((t_uint64)out32) << (i * 32);
        }
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x03B: { /* FPACK16 [US2I Ch.13] */
        t_uint64 b64 = get_f64_bits(cpu, rs2);
        uint32 sf = (uint32)((cpu->gsr >> 3) & 0x1Fu);
        uint32 res = 0u;
        int i;
        for (i = 0; i < 4; i++) {
            int32 v = (int32)(int16)(uint16)(b64 >> (i * 16));
            t_int64 sv = (t_int64)((t_uint64)(t_int64)v << sf) >> 7;
            uint32 byte_v = (sv < 0) ? 0u : (sv > 255) ? 255u : (uint32)sv;
            res |= byte_v << (i * 8);
        }
        cpu->f[rd & 0x1Fu] = res;
        cpu->fprs |= FPRS_DL;
        break;
    }
    case 0x03D: { /* FPACKFIX [US2I Ch.13] */
        t_uint64 b64 = get_f64_bits(cpu, rs2);
        uint32 sf = (uint32)((cpu->gsr >> 3) & 0x1Fu);
        uint32 res = 0u;
        int i;
        for (i = 0; i < 2; i++) {
            int32 v = (int32)(uint32)(b64 >> (i * 32));
            t_int64 sv = (t_int64)((t_uint64)(t_int64)v << sf) >> 16;
            int16 hw = (sv < -32768) ? -32768 : (sv > 32767) ? 32767 : (int16)sv;
            res |= ((uint32)(uint16)hw) << (i * 16);
        }
        cpu->f[rd & 0x1Fu] = res;
        cpu->fprs |= FPRS_DL;
        break;
    }
    case 0x048: { /* FALIGNDATA */
        uint32 off = (uint32)(cpu->gsr & 7u);
        t_uint64 hi = get_f64_bits(cpu, rs1);
        t_uint64 lo = get_f64_bits(cpu, rs2);
        t_uint64 res = (off == 0) ? hi : ((hi << (off * 8u)) | (lo >> ((8u - off) * 8u)));
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x04B: { /* FPMERGE [US2I Ch.13] */
        uint32 a32 = cpu->f[rs1 & 0x1Fu];
        uint32 b32 = cpu->f[rs2 & 0x1Fu];
        t_uint64 res = 0ULL;
        int i;
        for (i = 0; i < 4; i++) {
            t_uint64 ba = (a32 >> (i * 8)) & 0xFFu;
            t_uint64 bb = (b32 >> (i * 8)) & 0xFFu;
            res |= (bb << (i * 16)) | (ba << (i * 16 + 8));
        }
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x04D: { /* FEXPAND [US2I Ch.13] */
        uint32 b32 = cpu->f[rs2 & 0x1Fu];
        t_uint64 res = 0ULL;
        int i;
        for (i = 0; i < 4; i++) {
            t_uint64 bv = (b32 >> (i * 8)) & 0xFFu;
            res |= (bv << 4) << (i * 16);
        }
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x050: case 0x054: { /* FPADD16, FPSUB16 [US2I Ch.13] */
        t_uint64 a = get_f64_bits(cpu, rs1);
        t_uint64 b = get_f64_bits(cpu, rs2);
        t_uint64 res = 0ULL;
        int i;
        for (i = 0; i < 4; i++) {
            uint16 la = (uint16)(a >> (i * 16));
            uint16 lb = (uint16)(b >> (i * 16));
            uint16 lr = (opf == 0x050) ? (uint16)(la + lb) : (uint16)(la - lb);
            res |= ((t_uint64)lr) << (i * 16);
        }
        set_f64_bits(cpu, rd, res);
        break;
    }
    case 0x051: case 0x055: { /* FPADD16s, FPSUB16s [US2I Ch.13] */
        uint32 a = cpu->f[rs1 & 0x1Fu];
        uint32 b = cpu->f[rs2 & 0x1Fu];
        uint16 hi = (opf == 0x051) ? (uint16)((a >> 16) + (b >> 16)) : (uint16)((a >> 16) - (b >> 16));
        uint16 lo = (opf == 0x051) ? (uint16)((a & 0xFFFFu) + (b & 0xFFFFu)) : (uint16)((a & 0xFFFFu) - (b & 0xFFFFu));
        cpu->f[rd & 0x1Fu] = ((uint32)hi << 16) | (uint32)lo;
        cpu->fprs |= FPRS_DL;
        break;
    }
    case 0x052: case 0x056: { /* FPADD32, FPSUB32 [US2I Ch.13] */
        t_uint64 a = get_f64_bits(cpu, rs1);
        t_uint64 b = get_f64_bits(cpu, rs2);
        uint32 hi = (opf == 0x052) ? (uint32)((a >> 32) + (b >> 32)) : (uint32)((a >> 32) - (b >> 32));
        uint32 lo = (opf == 0x052) ? (uint32)(a + b) : (uint32)(a - b);
        set_f64_bits(cpu, rd, ((t_uint64)hi << 32) | (t_uint64)lo);
        break;
    }
    case 0x053: case 0x057: { /* FPADD32s, FPSUB32s [US2I Ch.13] */
        uint32 a = cpu->f[rs1 & 0x1Fu];
        uint32 b = cpu->f[rs2 & 0x1Fu];
        cpu->f[rd & 0x1Fu] = (opf == 0x053) ? (a + b) : (a - b);
        cpu->fprs |= FPRS_DL;
        break;
    }
    case 0x060: set_f64_bits(cpu, rd, 0ULL); break; /* FZERO */
    case 0x061: set_f32(cpu, rd, 0.0f); break;      /* FZEROS */
    case 0x07E: set_f64_bits(cpu, rd, ~0ULL); break; /* FONE */
    case 0x07F: { uint32 all1 = ~0u; memcpy(&cpu->f[rd & 0x1Fu], &all1, 4); cpu->fprs |= FPRS_DL; break; } /* FONES */
    case 0x074: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs1)); break; /* FSRC1 */
    case 0x078: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs2)); break; /* FSRC2 */
    case 0x06A: set_f64_bits(cpu, rd, ~get_f64_bits(cpu, rs1)); break; /* FNOT1 */
    case 0x066: set_f64_bits(cpu, rd, ~get_f64_bits(cpu, rs2)); break; /* FNOT2 */
    case 0x07C: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs1) | get_f64_bits(cpu, rs2)); break; /* FOR */
    case 0x070: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs1) & get_f64_bits(cpu, rs2)); break; /* FAND */
    case 0x06C: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs1) ^ get_f64_bits(cpu, rs2)); break; /* FXOR */
    case 0x062: set_f64_bits(cpu, rd, ~(get_f64_bits(cpu, rs1) | get_f64_bits(cpu, rs2))); break; /* FNOR */
    case 0x06E: set_f64_bits(cpu, rd, ~(get_f64_bits(cpu, rs1) & get_f64_bits(cpu, rs2))); break; /* FNAND */
    case 0x072: set_f64_bits(cpu, rd, ~(get_f64_bits(cpu, rs1) ^ get_f64_bits(cpu, rs2))); break; /* FXNOR */
    case 0x068: set_f64_bits(cpu, rd, (~get_f64_bits(cpu, rs1)) & get_f64_bits(cpu, rs2)); break; /* FANDNOT1 */
    case 0x064: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs1) & (~get_f64_bits(cpu, rs2))); break; /* FANDNOT2 */
    case 0x07A: set_f64_bits(cpu, rd, (~get_f64_bits(cpu, rs1)) | get_f64_bits(cpu, rs2)); break; /* FORNOT1 */
    case 0x076: set_f64_bits(cpu, rd, get_f64_bits(cpu, rs1) | (~get_f64_bits(cpu, rs2))); break; /* FORNOT2 */
    case 0x063: cpu->f[rd & 0x1Fu] = ~(cpu->f[rs1 & 0x1Fu] | cpu->f[rs2 & 0x1Fu]); cpu->fprs |= FPRS_DL; break; /* FNORs */
    case 0x065: cpu->f[rd & 0x1Fu] = cpu->f[rs1 & 0x1Fu] & (~cpu->f[rs2 & 0x1Fu]); cpu->fprs |= FPRS_DL; break; /* FANDNOT2s */
    case 0x067: cpu->f[rd & 0x1Fu] = ~cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FNOT2s */
    case 0x069: cpu->f[rd & 0x1Fu] = (~cpu->f[rs1 & 0x1Fu]) & cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FANDNOT1s */
    case 0x06B: cpu->f[rd & 0x1Fu] = ~cpu->f[rs1 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FNOT1s */
    case 0x06D: cpu->f[rd & 0x1Fu] = cpu->f[rs1 & 0x1Fu] ^ cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FXORs */
    case 0x06F: cpu->f[rd & 0x1Fu] = ~(cpu->f[rs1 & 0x1Fu] & cpu->f[rs2 & 0x1Fu]); cpu->fprs |= FPRS_DL; break; /* FNANDs */
    case 0x071: cpu->f[rd & 0x1Fu] = cpu->f[rs1 & 0x1Fu] & cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FANDs */
    case 0x073: cpu->f[rd & 0x1Fu] = ~(cpu->f[rs1 & 0x1Fu] ^ cpu->f[rs2 & 0x1Fu]); cpu->fprs |= FPRS_DL; break; /* FXNORs */
    case 0x075: cpu->f[rd & 0x1Fu] = cpu->f[rs1 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FSRC1s */
    case 0x077: cpu->f[rd & 0x1Fu] = cpu->f[rs1 & 0x1Fu] | (~cpu->f[rs2 & 0x1Fu]); cpu->fprs |= FPRS_DL; break; /* FORNOT2s */
    case 0x079: cpu->f[rd & 0x1Fu] = cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FSRC2s */
    case 0x07B: cpu->f[rd & 0x1Fu] = (~cpu->f[rs1 & 0x1Fu]) | cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FORNOT1s */
    case 0x07D: cpu->f[rd & 0x1Fu] = cpu->f[rs1 & 0x1Fu] | cpu->f[rs2 & 0x1Fu]; cpu->fprs |= FPRS_DL; break; /* FORs */
    default:
        sparc_trap(cpu, TT_ILL_INSN);
        break;
    }
}
