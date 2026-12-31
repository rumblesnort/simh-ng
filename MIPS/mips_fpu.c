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

static int apply_fcsr_round(uint32 fcsr)
{
    int old = fegetround();
    switch (fcsr & 3u) {
    case 0: fesetround(FE_TONEAREST); break;
    case 1: fesetround(FE_TOWARDZERO); break;
    case 2: fesetround(FE_UPWARD); break;
    case 3: fesetround(FE_DOWNWARD); break;
    }
    return old;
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
        if (fs == 31)
            c->fcsr = (uint32)c->gpr[rt] & 0x0183FFFFu;
        return TRUE;
    case 8: { /* BC1* */
        t_bool cond = (c->fcsr & (1u << 23)) != 0;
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
        int old_rnd = apply_fcsr_round(c->fcsr);
        float s = fpr_read_f32(c, fs);
        float t = fpr_read_f32(c, ft);
        if (fn >= 48) {
            t_bool unord = isnan(s) || isnan(t);
            t_bool eq = !unord && (s == t);
            t_bool lt = !unord && (s < t);
            t_bool res = ((fn & 1u) && unord) || ((fn & 2u) && eq) || ((fn & 4u) && lt);
            if (res) c->fcsr |= (1u << 23);
            else     c->fcsr &= ~(1u << 23);
            fesetround(old_rnd);
            return TRUE;
        }
        switch (fn) {
        case 0:  fpr_write_f32(c, fd, s + t); break;
        case 1:  fpr_write_f32(c, fd, s - t); break;
        case 2:  fpr_write_f32(c, fd, s * t); break;
        case 3:  fpr_write_f32(c, fd, s / t); break;
        case 4:  fpr_write_f32(c, fd, sqrtf(s)); break;
        case 5:  fpr_write_f32(c, fd, fabsf(s)); break;
        case 6:  fpr_write_f32(c, fd, s); break;
        case 7:  fpr_write_f32(c, fd, -s); break;
        case 8:  fpr_write_u64(c, fd, (t_uint64)(t_int64)llroundf(s)); break;
        case 9:  fpr_write_u64(c, fd, (t_uint64)(t_int64)truncf(s)); break;
        case 10: fpr_write_u64(c, fd, (t_uint64)(t_int64)ceilf(s)); break;
        case 11: fpr_write_u64(c, fd, (t_uint64)(t_int64)floorf(s)); break;
        case 12: fpr_write_u32(c, fd, (uint32)(int32)lrintf(s)); break;
        case 13: fpr_write_u32(c, fd, (uint32)(int32)truncf(s)); break;
        case 14: fpr_write_u32(c, fd, (uint32)(int32)ceilf(s)); break;
        case 15: fpr_write_u32(c, fd, (uint32)(int32)floorf(s)); break;
        case 33: fpr_write_f64(c, fd, (double)s); break;
        case 36: fpr_write_u32(c, fd, (uint32)(int32)nearbyintf(s)); break;
        case 37: fpr_write_u64(c, fd, (t_uint64)(t_int64)nearbyintf(s)); break;
        default:
            fesetround(old_rnd);
            mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
            return FALSE;
        }
        fesetround(old_rnd);
        return TRUE;
    }
    case 17: { /* D (double) */
        int old_rnd = apply_fcsr_round(c->fcsr);
        double s = fpr_read_f64(c, fs);
        double t = fpr_read_f64(c, ft);
        if (fn >= 48) {
            t_bool unord = isnan(s) || isnan(t);
            t_bool eq = !unord && (s == t);
            t_bool lt = !unord && (s < t);
            t_bool res = ((fn & 1u) && unord) || ((fn & 2u) && eq) || ((fn & 4u) && lt);
            if (res) c->fcsr |= (1u << 23);
            else     c->fcsr &= ~(1u << 23);
            fesetround(old_rnd);
            return TRUE;
        }
        switch (fn) {
        case 0:  fpr_write_f64(c, fd, s + t); break;
        case 1:  fpr_write_f64(c, fd, s - t); break;
        case 2:  fpr_write_f64(c, fd, s * t); break;
        case 3:  fpr_write_f64(c, fd, s / t); break;
        case 4:  fpr_write_f64(c, fd, sqrt(s)); break;
        case 5:  fpr_write_f64(c, fd, fabs(s)); break;
        case 6:  fpr_write_f64(c, fd, s); break;
        case 7:  fpr_write_f64(c, fd, -s); break;
        case 8:  fpr_write_u64(c, fd, (t_uint64)(t_int64)llround(s)); break;
        case 9:  fpr_write_u64(c, fd, (t_uint64)(t_int64)trunc(s)); break;
        case 10: fpr_write_u64(c, fd, (t_uint64)(t_int64)ceil(s)); break;
        case 11: fpr_write_u64(c, fd, (t_uint64)(t_int64)floor(s)); break;
        case 12: fpr_write_u32(c, fd, (uint32)(int32)lrint(s)); break;
        case 13: fpr_write_u32(c, fd, (uint32)(int32)trunc(s)); break;
        case 14: fpr_write_u32(c, fd, (uint32)(int32)ceil(s)); break;
        case 15: fpr_write_u32(c, fd, (uint32)(int32)floor(s)); break;
        case 32: fpr_write_f32(c, fd, (float)s); break;
        case 36: fpr_write_u32(c, fd, (uint32)(int32)nearbyint(s)); break;
        case 37: fpr_write_u64(c, fd, (t_uint64)(t_int64)nearbyint(s)); break;
        default:
            fesetround(old_rnd);
            mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
            return FALSE;
        }
        fesetround(old_rnd);
        return TRUE;
    }
    case 20: { /* W (32-bit int) */
        int32 s = (int32)fpr_read_u32(c, fs);
        switch (fn) {
        case 32: fpr_write_f32(c, fd, (float)s); break;
        case 33: fpr_write_f64(c, fd, (double)s); break;
        default:
            mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
            return FALSE;
        }
        return TRUE;
    }
    case 21: { /* L (64-bit int) */
        t_int64 s = (t_int64)fpr_read_u64(c, fs);
        switch (fn) {
        case 32: fpr_write_f32(c, fd, (float)s); break;
        case 33: fpr_write_f64(c, fd, (double)s); break;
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
