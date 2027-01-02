/* mips_fpu.c: R4400 CP1 Floating-Point Unit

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
     [R4400UM] MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich, 1994):
               - Ch. 6-7: CP1 FPU, Status.FR=0/1 register pairing, FIR/FCSR,
                 rounding modes, and IEEE-754 .S/.D/.W/.L operations
*/

#include "mips_defs.h"
#include <math.h>
#include <fenv.h>

static uint32 fpr_read_u32(MIPS_CPU *c, uint32 reg)
{
    return (uint32)(c->fpr[reg & 31u] & 0xFFFFFFFFu);
}

static void fpr_write_u32(MIPS_CPU *c, uint32 reg, uint32 val)
{
    reg &= 31u;
    if (c->cp0[CP0_STATUS] & ST_FR)
        c->fpr[reg] = (t_uint64)val;
    else
        c->fpr[reg] = (c->fpr[reg] & 0xFFFFFFFF00000000ULL) | (t_uint64)val;
}

static t_uint64 fpr_read_u64(MIPS_CPU *c, uint32 reg)
{
    reg &= 31u;
    if (c->cp0[CP0_STATUS] & ST_FR)
        return c->fpr[reg];
    reg &= ~1u;
    return (c->fpr[reg] & 0xFFFFFFFFULL) |
           ((c->fpr[reg + 1u] & 0xFFFFFFFFULL) << 32);
}

static void fpr_write_u64(MIPS_CPU *c, uint32 reg, t_uint64 val)
{
    reg &= 31u;
    if (c->cp0[CP0_STATUS] & ST_FR) {
        c->fpr[reg] = val;
    } else {
        reg &= ~1u;
        c->fpr[reg] = val & 0xFFFFFFFFULL;
        c->fpr[reg + 1u] = (val >> 32) & 0xFFFFFFFFULL;
    }
}

static float fpr_read_f32(MIPS_CPU *c, uint32 reg)
{
    union { uint32 u; float f; } v;
    v.u = fpr_read_u32(c, reg);
    return v.f;
}

static void fpr_write_f32(MIPS_CPU *c, uint32 reg, float f)
{
    union { uint32 u; float f; } v;
    v.f = f;
    fpr_write_u32(c, reg, v.u);
}

static double fpr_read_f64(MIPS_CPU *c, uint32 reg)
{
    union { t_uint64 u; double d; } v;
    v.u = fpr_read_u64(c, reg);
    return v.d;
}

static void fpr_write_f64(MIPS_CPU *c, uint32 reg, double d)
{
    union { t_uint64 u; double d; } v;
    v.d = d;
    fpr_write_u64(c, reg, v.u);
}

/* Fast-path FCSR.RM == 0 (default IEEE FE_TONEAREST) to avoid fesetround() overhead */
static inline int fpu_enter_rm(uint32 fcsr, t_bool *changed)
{
    uint32 rm = fcsr & 3u;
    if (rm == 0u) {
        *changed = FALSE;
        return FE_TONEAREST;
    }
    {
        int old = fegetround();
        switch (rm) {
        case 1u: fesetround(FE_TOWARDZERO); break;
        case 2u: fesetround(FE_UPWARD); break;
        case 3u: fesetround(FE_DOWNWARD); break;
        default: fesetround(FE_TONEAREST); break;
        }
        *changed = TRUE;
        return old;
    }
}

static inline void fpu_leave_rm(int old_rnd, t_bool changed)
{
    if (changed)
        fesetround(old_rnd);
}

/* [R4400UM] Ch. 7: IEEE round-to-nearest-even independent of FCSR.RM */
static double fpu_round_rne(double x)
{
    int cur = fegetround();
    double r;
    if (cur != FE_TONEAREST)
        fesetround(FE_TONEAREST);
    r = nearbyint(x);
    if (cur != FE_TONEAREST)
        fesetround(cur);
    return r;
}

/* [R4400UM] §7.3: Explicit overflow/NaN clamping to MIPS 0x7FFFFFFF /
   0x7FFFFFFFFFFFFFFF without invoking C undefined behavior on out-of-range casts. */
static uint32 fpu_double_to_w(double r)
{
    if (isnan(r) || r < -2147483648.0 || r > 2147483647.0)
        return 0x7FFFFFFFu;
    return (uint32)(int32)r;
}

static t_uint64 fpu_double_to_l(double r)
{
    if (isnan(r) || r < -9223372036854775808.0 || r >= 9223372036854775808.0)
        return 0x7FFFFFFFFFFFFFFFULL;
    return (t_uint64)(t_int64)r;
}

t_bool mips_fpu_get_fcc(const MIPS_CPU *c, uint32 cc)
{
    /* [R10KUM] §7.1: FCSR FCC[0] = bit 23, FCC[1..7] = bits 25..31 */
    uint32 bit = (cc == 0u || !c->is_mips4) ? 23u : (24u + (cc & 7u));
    return (c->fcsr & (1u << bit)) != 0u;
}

static void fpu_set_fcc(MIPS_CPU *c, uint32 cc, t_bool val)
{
    uint32 bit = (cc == 0u || !c->is_mips4) ? 23u : (24u + (cc & 7u));
    if (val) c->fcsr |= (1u << bit);
    else     c->fcsr &= ~(1u << bit);
}

t_bool mips_cop1x_fp_exec(MIPS_CPU *c, uint32 inst)
{
    /* [R10KUM] §7.4: MIPS IV COP1X fused multiply-add/sub & PREFX */
    uint32 fn = MIPS_FN(inst);
    uint32 fr = MIPS_RS(inst);
    uint32 ft = MIPS_RT(inst);
    uint32 fs = MIPS_RD(inst);
    uint32 fd = MIPS_SA(inst);
    t_bool changed = FALSE;
    int old_rnd;

    if (!c->is_mips4) {
        mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
        return FALSE;
    }
    if (!(c->cp0[CP0_STATUS] & ST_CU1)) {
        mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 1);
        return FALSE;
    }
    if (fn == 0x0Fu) /* PREFX */
        return TRUE;

    old_rnd = fpu_enter_rm(c->fcsr, &changed);
    switch (fn) {
    case 0x20u: { /* MADD.S */
        float r = fpr_read_f32(c, fr), s = fpr_read_f32(c, fs), t = fpr_read_f32(c, ft);
        fpr_write_f32(c, fd, (s * t) + r);
        break;
    }
    case 0x21u: { /* MADD.D */
        double r = fpr_read_f64(c, fr), s = fpr_read_f64(c, fs), t = fpr_read_f64(c, ft);
        fpr_write_f64(c, fd, (s * t) + r);
        break;
    }
    case 0x28u: { /* MSUB.S */
        float r = fpr_read_f32(c, fr), s = fpr_read_f32(c, fs), t = fpr_read_f32(c, ft);
        fpr_write_f32(c, fd, (s * t) - r);
        break;
    }
    case 0x29u: { /* MSUB.D */
        double r = fpr_read_f64(c, fr), s = fpr_read_f64(c, fs), t = fpr_read_f64(c, ft);
        fpr_write_f64(c, fd, (s * t) - r);
        break;
    }
    case 0x30u: { /* NMADD.S */
        float r = fpr_read_f32(c, fr), s = fpr_read_f32(c, fs), t = fpr_read_f32(c, ft);
        fpr_write_f32(c, fd, -((s * t) + r));
        break;
    }
    case 0x31u: { /* NMADD.D */
        double r = fpr_read_f64(c, fr), s = fpr_read_f64(c, fs), t = fpr_read_f64(c, ft);
        fpr_write_f64(c, fd, -((s * t) + r));
        break;
    }
    case 0x38u: { /* NMSUB.S */
        float r = fpr_read_f32(c, fr), s = fpr_read_f32(c, fs), t = fpr_read_f32(c, ft);
        fpr_write_f32(c, fd, -((s * t) - r));
        break;
    }
    case 0x39u: { /* NMSUB.D */
        double r = fpr_read_f64(c, fr), s = fpr_read_f64(c, fs), t = fpr_read_f64(c, ft);
        fpr_write_f64(c, fd, -((s * t) - r));
        break;
    }
    default:
        fpu_leave_rm(old_rnd, changed);
        mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
        return FALSE;
    }
    fpu_leave_rm(old_rnd, changed);
    return TRUE;
}

t_bool mips_fpu_exec(MIPS_CPU *c, uint32 inst)
{
    uint32 fmt = MIPS_FMT(inst);
    uint32 ft = MIPS_FT(inst);
    uint32 fs = MIPS_FS(inst);
    uint32 fd = MIPS_FD(inst);
    uint32 fn = MIPS_FN(inst);
    uint32 rt = MIPS_RT(inst);

    if (!(c->cp0[CP0_STATUS] & ST_CU1)) {
        mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 1);
        return FALSE;
    }

    switch (fmt) {
    case 0: /* MFC1 */
        c->gpr[rt] = SEXT32(fpr_read_u32(c, fs));
        return TRUE;
    case 1: /* DMFC1 */
        c->gpr[rt] = fpr_read_u64(c, fs);
        return TRUE;
    case 2: /* CFC1 */
        if (fs == 0)
            c->gpr[rt] = SEXT32(c->fir);
        else if (fs == 31)
            c->gpr[rt] = SEXT32(c->fcsr);
        else
            c->gpr[rt] = 0;
        return TRUE;
    case 4: /* MTC1 */
        fpr_write_u32(c, fs, (uint32)c->gpr[rt]);
        return TRUE;
    case 5: /* DMTC1 */
        fpr_write_u64(c, fs, c->gpr[rt]);
        return TRUE;
    case 6: /* CTC1 */
        if (fs == 31) {
            uint32 mask = c->is_mips4 ? 0xFE83FFFFu : 0x0183FFFFu;
            c->fcsr = (uint32)c->gpr[rt] & mask;
        }
        return TRUE;
    case 8: { /* BC1* */
        uint32 cc = c->is_mips4 ? ((ft >> 2) & 7u) : 0u;
        t_bool cond = mips_fpu_get_fcc(c, cc);
        t_bool tf = (ft & 1u) != 0;
        t_bool likely = (ft & 2u) != 0;
        t_bool take = (cond == tf);
        t_uint64 target = c->pc + 4 + ((t_int64)MIPS_SIMM(inst) << 2);
        if (take) {
            c->in_delay_slot = TRUE;
            c->nullify_delay = FALSE;
            c->delay_pc = target;
        } else if (likely) {
            c->in_delay_slot = TRUE;
            c->nullify_delay = TRUE;
            c->delay_pc = c->pc + 8;
        }
        return TRUE;
    }
    case 16: { /* S (single) */
        float s = fpr_read_f32(c, fs);
        if (fn >= 48) {
            float t = fpr_read_f32(c, ft);
            uint32 cc = c->is_mips4 ? ((inst >> 8) & 7u) : 0u;
            t_bool unord = isnan(s) || isnan(t);
            t_bool eq = !unord && (s == t);
            t_bool lt = !unord && (s < t);
            t_bool res = ((fn & 1u) && unord) || ((fn & 2u) && eq) || ((fn & 4u) && lt);
            fpu_set_fcc(c, cc, res);
            return TRUE;
        }
        switch (fn) {
        case 5:  fpr_write_f32(c, fd, fabsf(s)); return TRUE;
        case 6:  fpr_write_f32(c, fd, s); return TRUE;
        case 7:  fpr_write_f32(c, fd, -s); return TRUE;
        case 8:  fpr_write_u64(c, fd, fpu_double_to_l(fpu_round_rne((double)s))); return TRUE;
        case 9:  fpr_write_u64(c, fd, fpu_double_to_l(trunc((double)s))); return TRUE;
        case 10: fpr_write_u64(c, fd, fpu_double_to_l(ceil((double)s))); return TRUE;
        case 11: fpr_write_u64(c, fd, fpu_double_to_l(floor((double)s))); return TRUE;
        case 12: fpr_write_u32(c, fd, fpu_double_to_w(fpu_round_rne((double)s))); return TRUE;
        case 13: fpr_write_u32(c, fd, fpu_double_to_w(trunc((double)s))); return TRUE;
        case 14: fpr_write_u32(c, fd, fpu_double_to_w(ceil((double)s))); return TRUE;
        case 15: fpr_write_u32(c, fd, fpu_double_to_w(floor((double)s))); return TRUE;
        case 17: /* MOVCF (MOVF.S / MOVT.S) [R10KUM] §7.4 */
            if (c->is_mips4) {
                t_bool cond = mips_fpu_get_fcc(c, (ft >> 2) & 7u);
                if (cond == ((ft & 1u) != 0u))
                    fpr_write_f32(c, fd, s);
                return TRUE;
            }
            break;
        case 18: /* MOVZ.S */
            if (c->is_mips4) {
                if (c->gpr[ft] == 0u) fpr_write_f32(c, fd, s);
                return TRUE;
            }
            break;
        case 19: /* MOVN.S */
            if (c->is_mips4) {
                if (c->gpr[ft] != 0u) fpr_write_f32(c, fd, s);
                return TRUE;
            }
            break;
        case 33: fpr_write_f64(c, fd, (double)s); return TRUE;
        default: break;
        }
        {
            t_bool changed = FALSE;
            int old_rnd = fpu_enter_rm(c->fcsr, &changed);
            float t = fpr_read_f32(c, ft);
            switch (fn) {
            case 0:  fpr_write_f32(c, fd, s + t); break;
            case 1:  fpr_write_f32(c, fd, s - t); break;
            case 2:  fpr_write_f32(c, fd, s * t); break;
            case 3:  fpr_write_f32(c, fd, s / t); break;
            case 4:  fpr_write_f32(c, fd, sqrtf(s)); break;
            case 21: /* RECIP.S */
                if (!c->is_mips4) { fpu_leave_rm(old_rnd, changed); mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0); return FALSE; }
                fpr_write_f32(c, fd, 1.0f / s);
                break;
            case 22: /* RSQRT.S */
                if (!c->is_mips4) { fpu_leave_rm(old_rnd, changed); mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0); return FALSE; }
                fpr_write_f32(c, fd, 1.0f / sqrtf(s));
                break;
            case 36: fpr_write_u32(c, fd, fpu_double_to_w(nearbyint((double)s))); break;
            case 37: fpr_write_u64(c, fd, fpu_double_to_l(nearbyint((double)s))); break;
            default:
                fpu_leave_rm(old_rnd, changed);
                mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                return FALSE;
            }
            fpu_leave_rm(old_rnd, changed);
            return TRUE;
        }
    }
    case 17: { /* D (double) */
        double s = fpr_read_f64(c, fs);
        if (fn >= 48) {
            double t = fpr_read_f64(c, ft);
            uint32 cc = c->is_mips4 ? ((inst >> 8) & 7u) : 0u;
            t_bool unord = isnan(s) || isnan(t);
            t_bool eq = !unord && (s == t);
            t_bool lt = !unord && (s < t);
            t_bool res = ((fn & 1u) && unord) || ((fn & 2u) && eq) || ((fn & 4u) && lt);
            fpu_set_fcc(c, cc, res);
            return TRUE;
        }
        switch (fn) {
        case 5:  fpr_write_f64(c, fd, fabs(s)); return TRUE;
        case 6:  fpr_write_f64(c, fd, s); return TRUE;
        case 7:  fpr_write_f64(c, fd, -s); return TRUE;
        case 8:  fpr_write_u64(c, fd, fpu_double_to_l(fpu_round_rne(s))); return TRUE;
        case 9:  fpr_write_u64(c, fd, fpu_double_to_l(trunc(s))); return TRUE;
        case 10: fpr_write_u64(c, fd, fpu_double_to_l(ceil(s))); return TRUE;
        case 11: fpr_write_u64(c, fd, fpu_double_to_l(floor(s))); return TRUE;
        case 12: fpr_write_u32(c, fd, fpu_double_to_w(fpu_round_rne(s))); return TRUE;
        case 13: fpr_write_u32(c, fd, fpu_double_to_w(trunc(s))); return TRUE;
        case 14: fpr_write_u32(c, fd, fpu_double_to_w(ceil(s))); return TRUE;
        case 15: fpr_write_u32(c, fd, fpu_double_to_w(floor(s))); return TRUE;
        case 17: /* MOVCF (MOVF.D / MOVT.D) [R10KUM] §7.4 */
            if (c->is_mips4) {
                t_bool cond = mips_fpu_get_fcc(c, (ft >> 2) & 7u);
                if (cond == ((ft & 1u) != 0u))
                    fpr_write_f64(c, fd, s);
                return TRUE;
            }
            break;
        case 18: /* MOVZ.D */
            if (c->is_mips4) {
                if (c->gpr[ft] == 0u) fpr_write_f64(c, fd, s);
                return TRUE;
            }
            break;
        case 19: /* MOVN.D */
            if (c->is_mips4) {
                if (c->gpr[ft] != 0u) fpr_write_f64(c, fd, s);
                return TRUE;
            }
            break;
        default: break;
        }
        {
            t_bool changed = FALSE;
            int old_rnd = fpu_enter_rm(c->fcsr, &changed);
            double t = fpr_read_f64(c, ft);
            switch (fn) {
            case 0:  fpr_write_f64(c, fd, s + t); break;
            case 1:  fpr_write_f64(c, fd, s - t); break;
            case 2:  fpr_write_f64(c, fd, s * t); break;
            case 3:  fpr_write_f64(c, fd, s / t); break;
            case 4:  fpr_write_f64(c, fd, sqrt(s)); break;
            case 21: /* RECIP.D */
                if (!c->is_mips4) { fpu_leave_rm(old_rnd, changed); mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0); return FALSE; }
                fpr_write_f64(c, fd, 1.0 / s);
                break;
            case 22: /* RSQRT.D */
                if (!c->is_mips4) { fpu_leave_rm(old_rnd, changed); mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0); return FALSE; }
                fpr_write_f64(c, fd, 1.0 / sqrt(s));
                break;
            case 32: fpr_write_f32(c, fd, (float)s); break;
            case 36: fpr_write_u32(c, fd, fpu_double_to_w(nearbyint(s))); break;
            case 37: fpr_write_u64(c, fd, fpu_double_to_l(nearbyint(s))); break;
            default:
                fpu_leave_rm(old_rnd, changed);
                mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                return FALSE;
            }
            fpu_leave_rm(old_rnd, changed);
            return TRUE;
        }
    }
    case 20: { /* W (32-bit int) */
        int32 s = (int32)fpr_read_u32(c, fs);
        switch (fn) {
        case 32: {
            t_bool changed = FALSE;
            int old_rnd = fpu_enter_rm(c->fcsr, &changed);
            fpr_write_f32(c, fd, (float)s);
            fpu_leave_rm(old_rnd, changed);
            break;
        }
        case 33:
            fpr_write_f64(c, fd, (double)s);
            break;
        default:
            mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
            return FALSE;
        }
        return TRUE;
    }
    case 21: { /* L (64-bit int) */
        t_int64 s = (t_int64)fpr_read_u64(c, fs);
        switch (fn) {
        case 32: {
            t_bool changed = FALSE;
            int old_rnd = fpu_enter_rm(c->fcsr, &changed);
            fpr_write_f32(c, fd, (float)s);
            fpu_leave_rm(old_rnd, changed);
            break;
        }
        case 33: {
            t_bool changed = FALSE;
            int old_rnd = fpu_enter_rm(c->fcsr, &changed);
            fpr_write_f64(c, fd, (double)s);
            fpu_leave_rm(old_rnd, changed);
            break;
        }
        default:
            mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
            return FALSE;
        }
        return TRUE;
    }
    default:
        mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
        return FALSE;
    }
}
