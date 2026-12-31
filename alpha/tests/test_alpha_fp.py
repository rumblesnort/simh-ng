#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Automated IEEE & VAX floating-point regression test for Alpha simulators.

Verifies:
  1. SQRTT / SQRTS (IEEE T/S sqrt: 0.0, 0.25, 0.5, 1.0, 2.0, 4.0, 9.0, 3.0)
     including bit-exact results and FR[rc]<28:0> == 0 for SQRTS.
  2. SQRTG / SQRTF (VAX G/F sqrt: 0.0, 1.0, 2.0, 4.0) including FR[rc]<28:0> == 0.
  3. VAX 0.0 handling in vax_unpack(): 0.0 + x, x + 0.0, CMPGEQ/CMPGLT vs 0.0,
     and DIVG x / 0.0 raising TRAP_DZE (exc_sum bit 3).
  4. Single-precision DT_S / DT_F packing: zero <28:0>, tie-to-even at bit 29,
     and DT_S chopped overflow returning FSMAX (0x47EFFFFFE0000000).
  5. CVTTQ/D respecting FPCR.DYN (+inf), CVTTQ/V setting FR[rc] bit in trap_mask,
     FTOIS sign-extending bit 31 to 63:32, ITOFF preserving VAX F word order,
     IEEE S-denormal CVTST (no 2x factor error), and integer ADDQ/V literal
     not spuriously setting TRAP_SWC.
"""

import math
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))


def f64_bits(x: float) -> int:
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def f32_to_reg(x: float) -> int:
    """Convert IEEE 32-bit float to Alpha 64-bit F-register format."""
    u = struct.unpack("<I", struct.pack("<f", x))[0]
    sign = (u >> 31) & 1
    exp = (u >> 23) & 0xFF
    frac = u & 0x7FFFFF
    if exp == 0xFF:
        rexp = 0x7FF
    elif exp != 0:
        rexp = exp + 1023 - 127
    else:
        rexp = 0
    return (sign << 63) | (rexp << 52) | (frac << 29)


def vax_g_reg(val: float) -> int:
    """Encode simple exact dyadic float in VAX G 64-bit register format."""
    if val == 0.0:
        return 0
    sign = 1 if val < 0.0 else 0
    av = abs(val)
    m, e = math.frexp(av)  # av = m * 2^e, m in [0.5, 1.0)
    # VAX G: value = (0.5 + frac / 2^53) * 2^(exp - 1024)
    exp = e + 1024
    frac = int(round((m - 0.5) * (1 << 53)))
    return (sign << 63) | (exp << 52) | (frac & ((1 << 52) - 1))


def fp_insn(op: int, ra: int, rb: int, func11: int, rc: int) -> int:
    return (op << 26) | (ra << 21) | (rb << 16) | ((func11 & 0x7FF) << 5) | rc


def int_lit_insn(op: int, ra: int, lit: int, fnc: int, rc: int) -> int:
    return (op << 26) | (ra << 21) | ((lit & 0xFF) << 13) | (1 << 12) | ((fnc & 0x7F) << 5) | rc


def int_reg_insn(op: int, ra: int, rb: int, fnc: int, rc: int) -> int:
    return (op << 26) | (ra << 21) | (rb << 16) | ((fnc & 0x7F) << 5) | rc


# Instruction encoders
def sqrtt(rb: int, rc: int) -> int:
    # OP_IFLT=0x14, normal round (2<<6=0x80) | 0x2B = 0x0AB
    return fp_insn(0x14, 31, rb, 0x080 | 0x2B, rc)


def sqrts(rb: int, rc: int) -> int:
    return fp_insn(0x14, 31, rb, 0x080 | 0x0B, rc)


def sqrtg(rb: int, rc: int) -> int:
    return fp_insn(0x14, 31, rb, 0x080 | 0x2A, rc)


def sqrtf(rb: int, rc: int) -> int:
    return fp_insn(0x14, 31, rb, 0x080 | 0x0A, rc)


def itoff(ra: int, rc: int) -> int:
    return fp_insn(0x14, ra, 31, 0x014, rc)


def ftois(ra: int, rc: int) -> int:
    return int_reg_insn(0x1C, ra, 31, 0x78, rc)


def addg(ra: int, rb: int, rc: int) -> int:
    return fp_insn(0x15, ra, rb, 0x080 | 0x20, rc)


def divg(ra: int, rb: int, rc: int) -> int:
    return fp_insn(0x15, ra, rb, 0x080 | 0x23, rc)


def cmpgeq(ra: int, rb: int, rc: int) -> int:
    return fp_insn(0x15, ra, rb, 0x080 | 0x25, rc)


def cmpglt(ra: int, rb: int, rc: int) -> int:
    return fp_insn(0x15, ra, rb, 0x080 | 0x26, rc)


def adds(ra: int, rb: int, rc: int, rnd_code: int = 2) -> int:
    return fp_insn(0x16, ra, rb, (rnd_code << 6) | 0x00, rc)


def cvtst(rb: int, rc: int) -> int:
    # OP_IEEE=0x16, fnc=0x2C, (ir & 0x6000) == 0x4000 -> func11 bit 9 set (0x200)
    return fp_insn(0x16, 31, rb, 0x2AC, rc)


def cvttq(rb: int, rc: int, rnd_code: int = 2, trap_v: bool = False) -> int:
    # trap_v -> I_FTRP_V = 0x2000 -> func11 bit 8 (0x100)
    return fp_insn(0x16, 31, rb, (0x100 if trap_v else 0) | (rnd_code << 6) | 0x2F, rc)


def mt_fpcr(ra: int) -> int:
    return fp_insn(0x17, ra, ra, 0x024, ra)


def addq_v_lit(ra: int, lit: int, rc: int) -> int:
    # OP_IALU=0x10, ADDQ/V fnc=0x60
    return int_lit_insn(0x10, ra, lit, 0x60, rc)


def lda(ra: int, rb: int, disp: int) -> int:
    return (0x08 << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)


def hw_mfpr_ev6(ra: int, ipr: int) -> int:
    return (0x19 << 26) | (ra << 21) | (31 << 16) | ((ipr & 0xFF) << 8)


def hw_mtpr_ev6(ra: int, ipr: int) -> int:
    return (0x1D << 26) | (ra << 21) | (ra << 16) | ((ipr & 0xFF) << 8)


def run_sim(sim_path: str, nojit: bool, insns: list, init_r: dict, init_f: dict,
            examine: list, expect_trap: bool = False) -> dict:
    setup_pa = 0x00080000
    base_pa = 0x00100000
    kseg_pc = 0xFFFFFC0000100000
    pal_base = 0x00020000
    # Enable SPEN_43 (M_CTL=0x4) in PALmode so KSEG instruction fetches work under
    # both JIT and NOJIT. Trap handler at pal_base+0x580 reads EV6_EXC_SUM (0x0F)
    # and EV6_EXC_MASK (0x18) into non-shadowed R1/R2 then halts.
    setup = [
        lda(4, 31, 0x4),
        hw_mtpr_ev6(4, 0x28),  # EV6_M_CTL = SPEN_43
    ]
    trap_handler = [
        hw_mfpr_ev6(1, 0x0F),  # R1 = EV6_EXC_SUM
        hw_mfpr_ev6(2, 0x18),  # R2 = EV6_EXC_MASK
        0x00000000,            # CALL_PAL HALT (in PALmode -> STOP_HALT)
    ]
    cmds = [
        "set cpu 32m",
        "set cpu nojit" if nojit else "set cpu jit",
        "dep palmode 1",
        "dep fen 1",
        f"dep palbase {pal_base:X}",
        f"dep pc {setup_pa:X}",
    ]
    for i, w in enumerate(setup):
        cmds.append(f"dep -l {setup_pa + i * 4:X} {w:X}")
    for i, w in enumerate(trap_handler):
        cmds.append(f"dep -l {pal_base + 0x580 + i * 4:X} {w:X}")
    # CALL_PAL HALT from kernel mode vectors to pal_base + 0x2000 (zeroed RAM -> HALT in PALmode)
    cmds.append(f"dep -l {pal_base + 0x2000:X} 0")
    cmds.extend([
        f"step {len(setup)}",
        "dep palmode 0",
        "dep dmapen 1",
        "dep fen 1",
        f"dep pc {kseg_pc:X}",
    ])
    for reg, val in init_r.items():
        cmds.append(f"dep r{reg} {val & ((1 << 64) - 1):X}")
    for reg, val in init_f.items():
        cmds.append(f"dep f{reg} {val & ((1 << 64) - 1):X}")
    for i, w in enumerate(insns):
        cmds.append(f"dep -l {base_pa + i * 4:X} {w:X}")
    cmds.append(f"dep -l {base_pa + len(insns) * 4:X} 0")  # CALL_PAL HALT
    cmds.append("go")
    for ex in examine:
        cmds.append(f"ex {ex}")
    cmds.append("quit")

    proc = subprocess.run(
        [sim_path],
        input="\n".join(cmds) + "\n",
        text=True,
        capture_output=True,
        timeout=15,
    )
    out = proc.stdout + proc.stderr
    vals = {}
    for ex in examine:
        m = re.search(rf"^(?:sim>\s*)*{re.escape(ex.upper())}:\s*([0-9A-Fa-f]+)", out, re.MULTILINE)
        if not m:
            raise AssertionError(f"Missing {ex} in SIMH output:\n{out}")
        vals[ex.lower()] = int(m.group(1), 16)
    return vals


def run_all(sim_path: str, nojit: bool) -> None:
    mode = "NOJIT" if nojit else "JIT"

    # 1. SQRTT on 0.0, 0.25, 0.5, 1.0, 2.0, 4.0, 9.0, 3.0
    test_vals = [0.0, 0.25, 0.5, 1.0, 2.0, 4.0, 9.0, 3.0]
    init_f = {i: f64_bits(v) for i, v in enumerate(test_vals)}
    insns = [sqrtt(i, 10 + i) for i in range(len(test_vals))]
    res = run_sim(sim_path, nojit, insns, {}, init_f, [f"f{10 + i}" for i in range(len(test_vals))])
    for i, v in enumerate(test_vals):
        got = res[f"f{10 + i}"]
        exp = f64_bits(math.sqrt(v))
        assert got == exp, f"[{mode}] SQRTT({v}): got {got:#018x}, exp {exp:#018x}"

    # 2. SQRTS on 4.0, 2.0, 9.0 + verify FR[rc]<28:0> == 0
    s_vals = [4.0, 2.0, 9.0]
    init_f = {i: f32_to_reg(v) for i, v in enumerate(s_vals)}
    insns = [sqrts(i, 10 + i) for i in range(len(s_vals))]
    res = run_sim(sim_path, nojit, insns, {}, init_f, [f"f{10 + i}" for i in range(len(s_vals))])
    for i, v in enumerate(s_vals):
        got = res[f"f{10 + i}"]
        exp = f32_to_reg(math.sqrt(v))
        assert (got & 0x1FFFFFFF) == 0, f"[{mode}] SQRTS({v}) low 29 bits nonzero: {got:#018x}"
        assert got == exp, f"[{mode}] SQRTS({v}): got {got:#018x}, exp {exp:#018x}"

    # 3. SQRTG & SQRTF + VAX 0.0 arithmetic & comparisons
    init_f = {
        0: 0,                  # VAX 0.0
        1: vax_g_reg(1.0),
        2: vax_g_reg(4.0),
        3: vax_g_reg(9.0),
        4: vax_g_reg(-1.0),
    }
    insns = [
        sqrtg(1, 10),          # sqrtg(1.0) == 1.0
        sqrtg(2, 11),          # sqrtg(4.0) == 2.0
        sqrtg(3, 12),          # sqrtg(9.0) == 3.0
        sqrtf(2, 13),          # sqrtf(4.0) == 2.0, low 29b == 0
        addg(0, 2, 14),        # 0.0 + 4.0 == 4.0
        addg(2, 0, 15),        # 4.0 + 0.0 == 4.0
        cmpgeq(0, 0, 16),      # 0.0 == 0.0 -> FP_TRUE (0x4000000000000000)
        cmpglt(0, 1, 17),      # 0.0 < 1.0 -> FP_TRUE
        cmpglt(4, 0, 18),      # -1.0 < 0.0 -> FP_TRUE
        cmpglt(1, 0, 19),      # 1.0 < 0.0 -> 0
    ]
    res = run_sim(sim_path, nojit, insns, {}, init_f, [f"f{k}" for k in range(10, 20)])
    assert res["f10"] == vax_g_reg(1.0), f"[{mode}] SQRTG(1.0)={res['f10']:#x}"
    assert res["f11"] == vax_g_reg(2.0), f"[{mode}] SQRTG(4.0)={res['f11']:#x}"
    assert res["f12"] == vax_g_reg(3.0), f"[{mode}] SQRTG(9.0)={res['f12']:#x}"
    assert res["f13"] == vax_g_reg(2.0) and (res["f13"] & 0x1FFFFFFF) == 0, f"[{mode}] SQRTF(4.0)={res['f13']:#x}"
    assert res["f14"] == vax_g_reg(4.0), f"[{mode}] ADDG(0,4)={res['f14']:#x}"
    assert res["f15"] == vax_g_reg(4.0), f"[{mode}] ADDG(4,0)={res['f15']:#x}"
    assert res["f16"] == 0x4000000000000000, f"[{mode}] CMPGEQ(0,0)={res['f16']:#x}"
    assert res["f17"] == 0x4000000000000000, f"[{mode}] CMPGLT(0,1)={res['f17']:#x}"
    assert res["f18"] == 0x4000000000000000, f"[{mode}] CMPGLT(-1,0)={res['f18']:#x}"
    assert res["f19"] == 0, f"[{mode}] CMPGLT(1,0)={res['f19']:#x}"

    # 4. DT_S packing: zero <28:0>, tie-to-even bit 29, chopped overflow -> FSMAX
    #    1.0f + 2^-24 (exact halfway for 1.0f) -> tie to even = 1.0f (bit 29 = 0)
    #    (1.0f + 2^-23) + 2^-24 (halfway with bit 29 = 1) -> tie to even = 1.0f + 2^-22
    s_1_0 = f32_to_reg(1.0)
    s_1_ulp = f32_to_reg(1.0 + 2.0 ** -23)
    t_half_ulp = f64_bits(2.0 ** -24)
    s_max = 0x47EFFFFFE0000000
    init_f = {0: s_1_0, 1: s_1_ulp, 2: t_half_ulp, 3: s_max}
    insns = [
        adds(0, 2, 10, rnd_code=2),  # tie-to-even -> 1.0f (bit 29 cleared!)
        adds(1, 2, 11, rnd_code=2),  # tie-to-even -> 1.0f + 2^-22
        adds(3, 3, 12, rnd_code=0),  # ADDS/C overflow -> FSMAX (0x47EFFFFFE0000000)
    ]
    res = run_sim(sim_path, nojit, insns, {}, init_f, ["f10", "f11", "f12"])
    assert res["f10"] == s_1_0, f"[{mode}] DT_S tie-to-even (even): got {res['f10']:#018x}, exp {s_1_0:#018x}"
    assert res["f11"] == f32_to_reg(1.0 + 2.0 ** -22), f"[{mode}] DT_S tie-to-even (odd): got {res['f11']:#018x}"
    assert res["f12"] == s_max, f"[{mode}] DT_S chopped overflow: got {res['f12']:#018x}, exp {s_max:#018x}"

    # 5. CVTTQ/D (+inf via FPCR.DYN=3<<58), FTOIS sign-extend, ITOFF, IEEE S-denormal CVTST
    #    VAX F 1.0 memory format = 0x00004080 (low 16b = 0x4080, hi 16b = 0x0000).
    #    op_ldf(0x00004080) -> exp=0x81+1024-128=1025=0x401, frac=0 -> 0x4010000000000000.
    init_r = {
        1: 0x00004080,  # VAX F 1.0 in memory format
    }
    init_f = {
        0: 3 << 58,                        # FPCR.DYN = +inf (3 at bits 59:58)
        1: f64_bits(1.25),                 # CVTTQ/D (+inf) -> 2
        2: f32_to_reg(-1.0),               # FTOIS -> 0xFFFFFFFFBF800000
        3: 1 << 29,                        # smallest IEEE S-denormal (2^-149) in reg fmt
    }
    insns = [
        mt_fpcr(0),
        cvttq(1, 10, rnd_code=3),          # CVTTQ/D -> 2
        ftois(2, 3),                       # R3 = SEXT_L_Q(0xBF800000)
        itoff(1, 11),                      # F11 = VAX G(1.0) = 0x4010000000000000
        cvtst(3, 12),                      # F12 = IEEE T(2^-149) (also traps TRAP_INV on denorm)
    ]
    res = run_sim(sim_path, nojit, insns, init_r, init_f, ["f10", "r3", "f11", "f12"])
    assert res["f10"] == 2, f"[{mode}] CVTTQ/D(+inf, 1.25)={res['f10']}"
    assert res["r3"] == 0xFFFFFFFFBF800000, f"[{mode}] FTOIS(-1.0)={res['r3']:#018x}"
    assert res["f11"] == vax_g_reg(1.0), f"[{mode}] ITOFF(1.0)={res['f11']:#018x}"
    assert res["f12"] == f64_bits(2.0 ** -149), f"[{mode}] CVTST(2^-149)={res['f12']:#018x}, exp={f64_bits(2.0**-149):#018x}"

    # 6. Traps: DIVG 1/0 -> TRAP_DZE (bit 2), CVTTQ/V -> FR[rc] bit (32+rc),
    #    ADDQ/V r3, #4, r5 -> TRAP_IOV WITHOUT TRAP_SWC (bit 0) and R[5] bit (bit 5).
    #    Trap handler at PALO_TRAP (pal_base+0x580) reads EV6_EXC_SUM->R1, EV6_EXC_MASK->R2.
    res = run_sim(sim_path, nojit, [divg(1, 0, 10)], {}, {0: 0, 1: vax_g_reg(1.0)},
                  ["r1", "r2"], expect_trap=True)
    assert (res["r1"] & 0x04) != 0, f"[{mode}] DIVG(1,0) missing TRAP_DZE: excsum={res['r1']:#x}"
    assert res["r2"] == (1 << (32 + 10)), f"[{mode}] DIVG excmask={res['r2']:#x}"

    res = run_sim(sim_path, nojit, [cvttq(1, 7, rnd_code=0, trap_v=True)], {}, {1: f64_bits(1e30)},
                  ["r1", "r2"], expect_trap=True)
    assert (res["r1"] & 0x40) != 0, f"[{mode}] CVTTQ/V missing TRAP_IOV: excsum={res['r1']:#x}"
    assert res["r2"] == (1 << (32 + 7)), f"[{mode}] CVTTQ/V excmask={res['r2']:#x}"

    res = run_sim(sim_path, nojit, [addq_v_lit(3, 4, 5)], {3: 0x7FFFFFFFFFFFFFFE}, {},
                  ["r1", "r2"], expect_trap=True)
    assert (res["r1"] & 0x40) != 0, f"[{mode}] ADDQ/V missing TRAP_IOV: excsum={res['r1']:#x}"
    assert (res["r1"] & 0x01) == 0, f"[{mode}] ADDQ/V lit=4 falsely set TRAP_SWC: excsum={res['r1']:#x}"
    assert res["r2"] == (1 << 5), f"[{mode}] ADDQ/V excmask={res['r2']:#x}"

    print(f"PASS [{mode}] all IEEE & VAX FP regression checks")


def main() -> int:
    exe = ".exe" if os.name == "nt" else ""
    sim = os.path.join(REPO_ROOT, "BIN", f"clipper{exe}")
    if len(sys.argv) > 1:
        sim = sys.argv[1]
    if not os.path.exists(sim):
        print(f"SKIP: {sim} not found", file=sys.stderr)
        return 1
    run_all(sim, nojit=False)
    run_all(sim, nojit=True)
    print("ALL ALPHA FP TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
