#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Headless ARM64 JIT vs NOJIT bit-exact parity & SMC regression test (LE + BE).

Tests runtime SET CPU JIT / SET CPU NOJIT on both Little-Endian (BIN/ds5900)
and Big-Endian (BIN/ip22) R4400 simulators by executing an inline MIPS-III
machine-code stress kernel covering:
  - Hot self-loops & block chaining (> MIPS_JIT_HOT_THRESH)
  - Unaligned LWL / LWR / SWL / SWR at all 4 byte alignments (0..3) in LE & BE
  - 32/64-bit ALU, variable shifts, MULT / MULTU / MFHI / MFLO, LB/LH/LW/LD/SB/SH/SW/SD
  - Branch-Likely (BNEL) self-loop with delay-slot register updates
  - Self-Modifying Code (SMC): patching an instruction inside a JIT-compiled page
"""

import os
import re
import subprocess
import sys

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN_DIR = os.path.join(REPO_ROOT, "BIN")

# MIPS-III instruction encoders (32-bit big/little endianness handled by SIMH DEPOSIT)
def R(op, rs, rt, rd, sa, fn):
    return ((op & 0x3F) << 26) | ((rs & 0x1F) << 21) | ((rt & 0x1F) << 16) | ((rd & 0x1F) << 11) | ((sa & 0x1F) << 6) | (fn & 0x3F)

def I(op, rs, rt, imm):
    return ((op & 0x3F) << 26) | ((rs & 0x1F) << 21) | ((rt & 0x1F) << 16) | (imm & 0xFFFF)

def J(op, target):
    return ((op & 0x3F) << 26) | ((target >> 2) & 0x03FFFFFF)

NOP   = 0x00000000
HALT  = 0x03FFFFCD  # BREAK 0xFFFFF -> STOP_HALT

def ADDIU(rt, rs, imm):  return I(0x09, rs, rt, imm)
def DADDIU(rt, rs, imm): return I(0x19, rs, rt, imm)
def ANDI(rt, rs, imm):   return I(0x0C, rs, rt, imm)
def ORI(rt, rs, imm):    return I(0x0D, rs, rt, imm)
def XORI(rt, rs, imm):   return I(0x0E, rs, rt, imm)
def LUI(rt, imm):        return I(0x0F, 0, rt, imm)
def SLTI(rt, rs, imm):   return I(0x0A, rs, rt, imm)
def SLTIU(rt, rs, imm):  return I(0x0B, rs, rt, imm)
def ADDU(rd, rs, rt):    return R(0, rs, rt, rd, 0, 0x21)
def SUBU(rd, rs, rt):    return R(0, rs, rt, rd, 0, 0x23)
def DADDU(rd, rs, rt):   return R(0, rs, rt, rd, 0, 0x2D)
def DSUBU(rd, rs, rt):   return R(0, rs, rt, rd, 0, 0x2F)
def AND(rd, rs, rt):     return R(0, rs, rt, rd, 0, 0x24)
def OR(rd, rs, rt):      return R(0, rs, rt, rd, 0, 0x25)
def XOR(rd, rs, rt):     return R(0, rs, rt, rd, 0, 0x26)
def NOR(rd, rs, rt):     return R(0, rs, rt, rd, 0, 0x27)
def SLT(rd, rs, rt):     return R(0, rs, rt, rd, 0, 0x2A)
def SLTU(rd, rs, rt):    return R(0, rs, rt, rd, 0, 0x2B)
def SLL(rd, rt, sa):     return R(0, 0, rt, rd, sa, 0x00)
def SRL(rd, rt, sa):     return R(0, 0, rt, rd, sa, 0x02)
def SRA(rd, rt, sa):     return R(0, 0, rt, rd, sa, 0x03)
def SLLV(rd, rt, rs):    return R(0, rs, rt, rd, 0, 0x04)
def SRLV(rd, rt, rs):    return R(0, rs, rt, rd, 0, 0x06)
def SRAV(rd, rt, rs):    return R(0, rs, rt, rd, 0, 0x07)
def DSLL(rd, rt, sa):    return R(0, 0, rt, rd, sa, 0x38)
def DSRL(rd, rt, sa):    return R(0, 0, rt, rd, sa, 0x3A)
def DSRA(rd, rt, sa):    return R(0, 0, rt, rd, sa, 0x3B)
def DSLL32(rd, rt, sa):  return R(0, 0, rt, rd, sa, 0x3C)
def DSRL32(rd, rt, sa):  return R(0, 0, rt, rd, sa, 0x3E)
def DSRA32(rd, rt, sa):  return R(0, 0, rt, rd, sa, 0x3F)
def MULT(rs, rt):        return R(0, rs, rt, 0, 0, 0x18)
def MULTU(rs, rt):       return R(0, rs, rt, 0, 0, 0x19)
def MFHI(rd):            return R(0, 0, 0, rd, 0, 0x10)
def MFLO(rd):            return R(0, 0, 0, rd, 0, 0x12)
def LB(rt, off, rs):     return I(0x20, rs, rt, off)
def LH(rt, off, rs):     return I(0x21, rs, rt, off)
def LWL(rt, off, rs):    return I(0x22, rs, rt, off)
def LW(rt, off, rs):     return I(0x23, rs, rt, off)
def LBU(rt, off, rs):    return I(0x24, rs, rt, off)
def LHU(rt, off, rs):    return I(0x25, rs, rt, off)
def LWR(rt, off, rs):    return I(0x26, rs, rt, off)
def LWU(rt, off, rs):    return I(0x27, rs, rt, off)
def LD(rt, off, rs):     return I(0x37, rs, rt, off)
def SB(rt, off, rs):     return I(0x28, rs, rt, off)
def SH(rt, off, rs):     return I(0x29, rs, rt, off)
def SWL(rt, off, rs):    return I(0x2A, rs, rt, off)
def SW(rt, off, rs):     return I(0x2B, rs, rt, off)
def SWR(rt, off, rs):    return I(0x2E, rs, rt, off)
def SD(rt, off, rs):     return I(0x3F, rs, rt, off)
def BNE(rs, rt, off):    return I(0x05, rs, rt, off)
def BNEL(rs, rt, off):   return I(0x15, rs, rt, off)
def JAL(target):         return J(0x03, target)
def JR(rs):              return R(0, rs, 0, 0, 0, 0x08)

# Register indices
R0  = 0
T0, T1, T2, T3, T4, T5, T6, T7 = 8, 9, 10, 11, 12, 13, 14, 15
S0, S1, S2, S3, S4, S5, S6, S7 = 16, 17, 18, 19, 20, 21, 22, 23
RA = 31


def build_stress_program(code_pa, data_pa):
    """Build deterministic MIPS-III program in KSEG0 RAM.

    Outputs:
      $s0: ALU + shift + MULT/MULTU accumulator
      $s1: Unaligned LWL/LWR/SWL/SWR hash across alignments 0..3
      $s2: Branch-likely (BNEL) self-loop accumulator
      $s3: 64-bit LD/SD + DSLL32/DSRL32/DSRA32 + LB/LBU/LH/LHU/LWU accumulator
      $s5: SMC test result (must reflect patched instruction!)
      data_pa[0..63]: written unaligned/aligned bytes for memory-level check
    """
    code_va = 0x80000000 | code_pa
    data_va = 0x80000000 | data_pa
    insns = []

    def emit(w):
        insns.append(w & 0xFFFFFFFF)

    def load_addr(reg, va):
        hi = (va >> 16) & 0xFFFF
        lo = va & 0xFFFF
        emit(LUI(reg, hi))
        if lo:
            emit(ORI(reg, reg, lo))

    # --- Init ---
    load_addr(T7, data_va)      # $t7 = data_va (0x80110000 / 0x88110000)
    emit(LUI(S0, 0x1357))
    emit(ORI(S0, S0, 0x9BDF))   # $s0 = seed
    emit(ADDIU(S1, R0, 0))
    emit(ADDIU(S2, R0, 0))
    emit(ADDIU(S3, R0, 0))
    emit(ADDIU(S5, R0, 0))

    # --- Test 1: 128-iteration ALU + variable shifts + MULT/MULTU hot loop ---
    emit(ADDIU(T0, R0, 128))
    emit(LUI(T1, 0x9E37))
    emit(ORI(T1, T1, 0x79B9))
    loop1 = len(insns)
    emit(ADDU(S0, S0, T1))
    emit(XOR(S0, S0, T0))
    emit(ANDI(T2, T0, 31))
    emit(SLLV(T3, S0, T2))
    emit(SRLV(T4, S0, T2))
    emit(SRAV(T5, S0, T2))
    emit(XOR(S0, S0, T3))
    emit(ADDU(S0, S0, T4))
    emit(SUBU(S0, S0, T5))
    emit(MULT(S0, T1))
    emit(MFLO(T3))
    emit(MFHI(T4))
    emit(XOR(S0, T3, T4))
    emit(MULTU(S0, T0))
    emit(MFLO(T3))
    emit(MFHI(T4))
    emit(ADDU(S0, S0, T3))
    emit(NOR(T4, T4, T0))
    emit(XOR(S0, S0, T4))
    emit(SLT(T5, S0, T1))
    emit(SLTU(T6, S0, T1))
    emit(ADDU(S0, S0, T5))
    emit(ADDU(S0, S0, T6))
    emit(ADDIU(T0, T0, -1))
    emit(BNE(T0, R0, loop1 - (len(insns) + 1)))
    emit(ADDIU(S0, S0, 17))     # delay slot

    # --- Test 2: Unaligned SWL/SWR + LWL/LWR at all 4 byte alignments (128 iters) ---
    # Seed 64 bytes of scratch RAM
    emit(ADDIU(T0, R0, 0))
    seed_loop = len(insns)
    emit(ADDU(T2, T7, T0))
    emit(ADDU(T3, S0, T0))
    emit(SW(T3, 0, T2))
    emit(ADDIU(T0, T0, 4))
    emit(SLTIU(T4, T0, 64))
    emit(BNE(T4, R0, seed_loop - (len(insns) + 1)))
    emit(NOP)

    # 128 iterations storing & loading unaligned 32-bit words at offsets +0,+1,+2,+3
    emit(ADDIU(T0, R0, 128))
    emit(LUI(T1, 0xA55A))
    emit(ORI(T1, T1, 0x1234))
    loop2 = len(insns)
    emit(ANDI(T2, T0, 31))      # offset 0..31 (hits all 4 alignments 0,1,2,3!)
    emit(ADDU(T3, T7, T2))      # $t3 = unaligned ptr
    emit(ADDU(T1, T1, T0))
    emit(SLL(T4, T1, 3))
    emit(XOR(T1, T1, T4))
    # Store unaligned word (both BE & LE pair: SWL at +0/+3, SWR at +3/+0)
    emit(SWL(T1, 0, T3))
    emit(SWR(T1, 3, T3))
    # Read back with pre-seeded $t5 to verify partial-lane merge!
    emit(LUI(T5, 0xDEAD))
    emit(ORI(T5, T5, 0xBEEF))
    emit(LWL(T5, 0, T3))
    emit(LWR(T5, 3, T3))
    emit(XOR(S1, S1, T5))
    # Also test single LWL and single LWR partial merges individually
    emit(LUI(T6, 0x1122))
    emit(ORI(T6, T6, 0x3344))
    emit(LWL(T6, 1, T3))
    emit(ADDU(S1, S1, T6))
    emit(LUI(T6, 0x5566))
    emit(ORI(T6, T6, 0x7788))
    emit(LWR(T6, 2, T3))
    emit(XOR(S1, S1, T6))
    emit(ADDIU(T0, T0, -1))
    emit(BNE(T0, R0, loop2 - (len(insns) + 1)))
    emit(SLL(S1, S1, 1))        # delay slot

    # --- Test 3: Branch-Likely (BNEL) tight self-loop with delay-slot write ---
    emit(ADDIU(T0, R0, 64))
    loop3 = len(insns)
    emit(ADDIU(T0, T0, -1))
    emit(BNEL(T0, R0, loop3 - (len(insns) + 1)))
    emit(ADDIU(S2, S2, 3))      # executed 63 times, nullified on last! (63*3 = 189)

    # --- Test 4: 64-bit LD/SD + DSLL32/DSRL32/DSRA32 + LB/LBU/LH/LHU/LWU ---
    emit(ADDIU(T0, R0, 64))
    emit(LUI(T1, 0xCAFE))
    emit(ORI(T1, T1, 0xBABE))
    emit(DSLL32(T1, T1, 0))
    emit(ORI(T1, T1, 0x55AA))
    loop4 = len(insns)
    emit(DADDIU(T1, T1, 0x123))
    emit(SD(T1, 48, T7))
    emit(LD(T2, 48, T7))
    emit(DSRL32(T3, T2, 1))
    emit(DSRA32(T4, T2, 2))
    emit(LB(T5, 49, T7))
    emit(LBU(T6, 50, T7))
    emit(DADDU(S3, S3, T2))
    emit(XOR(S3, S3, T3))
    emit(DADDU(S3, S3, T4))
    emit(DADDU(S3, S3, T5))
    emit(DADDU(S3, S3, T6))
    emit(LH(T5, 52, T7))
    emit(LHU(T6, 54, T7))
    emit(LWU(T3, 48, T7))
    emit(DADDU(S3, S3, T5))
    emit(XOR(S3, S3, T6))
    emit(DADDU(S3, S3, T3))
    emit(ADDIU(T0, T0, -1))
    emit(BNE(T0, R0, loop4 - (len(insns) + 1)))
    emit(NOP)

    # --- Test 5: Self-Modifying Code (SMC) inside a JIT-compiled page ---
    # Call smc_helper once (64 iters -> compiles smc_helper into JIT!),
    # then overwrite its `ADDIU $s5, $s5, 1` with `ADDIU $s5, $s5, 7`,
    # then call smc_helper again! Expected $s5 = 64*1 + 64*7 = 512!
    patch_call1 = len(insns)
    emit(NOP)  # placeholder for JAL smc_helper
    emit(NOP)
    # Load address of smc_target_insn and overwrite with ADDIU $s5, $s5, 7
    patch_load_hi = len(insns)
    emit(NOP)
    patch_load_lo = len(insns)
    emit(NOP)
    new_insn = ADDIU(S5, S5, 7)
    emit(LUI(T1, (new_insn >> 16) & 0xFFFF))
    emit(ORI(T1, T1, new_insn & 0xFFFF))
    emit(SW(T1, 0, T2))
    patch_call2 = len(insns)
    emit(NOP)  # placeholder for JAL smc_helper
    emit(NOP)

    # --- Test 6: [QA-014-M1] Basic-block emit overflow guard (>2048 ARM64 insns) ---
    # 30 consecutive SWL instructions inside one hot basic block exceed j.cap=2048
    # inside emit_mem_op(). Prior to patch_or(), j->buf[idx] |= ... wrote past the
    # end of the 8 KB block slot (SIGSEGV at the 32 MB MAP_JIT arena guard page).
    emit(ADDIU(T0, R0, 32))
    emit(ADDIU(T1, R0, 0x5A))
    ovf_loop = len(insns)
    for k in range(30):
        emit(SWL(T1, 64 + (k % 4), T7))
    emit(ADDIU(T0, T0, -1))
    emit(BNE(T0, R0, ovf_loop - (len(insns) + 1)))
    emit(ADDIU(S4, S4, 1))
    emit(HALT)

    # smc_helper: 64 iterations of `addiu $s5, $s5, 1` (patched to +7 on 2nd call)
    smc_helper_idx = len(insns)
    smc_helper_va = code_va + smc_helper_idx * 4
    emit(ADDIU(T0, R0, 64))
    smc_loop = len(insns)
    smc_target_idx = len(insns)
    emit(ADDIU(S5, S5, 1))
    emit(ADDIU(T0, T0, -1))
    emit(BNE(T0, R0, smc_loop - (len(insns) + 1)))
    emit(NOP)
    emit(JR(RA))
    emit(NOP)

    # Patch placeholders
    smc_target_va = code_va + smc_target_idx * 4
    insns[patch_call1] = JAL(smc_helper_va)
    insns[patch_call2] = JAL(smc_helper_va)
    insns[patch_load_hi] = LUI(T2, (smc_target_va >> 16) & 0xFFFF)
    insns[patch_load_lo] = ORI(T2, T2, smc_target_va & 0xFFFF)

    return insns, code_va, data_pa


def run_sim(bin_path, code_pa, data_pa, insns, jit_cmd):
    script = [
        "SET CPU 64M",
        "SET CPU NOIDLE",
        f"SET CPU {jit_cmd}",
    ]
    for i, w in enumerate(insns):
        script.append(f"DEPOSIT {code_pa + i * 4:X} {w:08X}")
    script += [
        "DEPOSIT STATUS 0",
        f"DEPOSIT PC {0xFFFFFFFF80000000 | code_pa:016X}",
        "GO",
        "SHOW CPU CFG",
        "EXAMINE R16-R23",
        "EXAMINE HI",
        "EXAMINE LO",
        f"EXAMINE {data_pa:X}-{data_pa + 60:X}",
        "QUIT",
    ]
    res = subprocess.run(
        [bin_path],
        input="\n".join(script) + "\n",
        capture_output=True,
        text=True,
        timeout=30,
    )
    out = res.stdout + "\n" + res.stderr
    if "HALT" not in out and "STOP_HALT" not in out and "Halted" not in out and "R16:" not in out:
        raise RuntimeError(f"{bin_path} ({jit_cmd}) failed:\n{out}")

    state = {}
    for m in re.finditer(r"^(?:sim>\s*)*(R\d+|HI|LO):\s*([0-9A-Fa-f]+)", out, re.MULTILINE):
        state[m.group(1)] = m.group(2).upper()
    mem = []
    for m in re.finditer(r"^(?:sim>\s*)*([0-9A-Fa-f]+):\s*([0-9A-Fa-f]+)\s*$", out, re.MULTILINE):
        addr = int(m.group(1), 16)
        if data_pa <= addr <= data_pa + 60:
            mem.append((addr, m.group(2).upper()))
    cfg = ""
    for ln in out.splitlines():
        if "ncpus=" in ln:
            cfg = ln.strip()
            break
    return state, mem, cfg, out


def verify_board(name, bin_name, code_pa, data_pa):
    exe_ext = ".exe" if os.name == "nt" else ""
    bin_path = os.path.join(BIN_DIR, f"{bin_name}{exe_ext}")
    if not os.path.exists(bin_path):
        raise RuntimeError(f"Missing binary: {bin_path}")
    insns, _, _ = build_stress_program(code_pa, data_pa)

    st_nojit, mem_nojit, cfg_nojit, out_nojit = run_sim(bin_path, code_pa, data_pa, insns, "NOJIT")
    assert len(st_nojit) >= 10, f"{name} NOJIT missing regs:\n{out_nojit}"
    assert len(mem_nojit) >= 16, f"{name} NOJIT expected >=16 mem words, got {len(mem_nojit)}"
    assert int(st_nojit["R18"], 16) == 189, f"{name} NOJIT BNEL expected 189, got {st_nojit['R18']}"
    assert int(st_nojit["R21"], 16) == 512, f"{name} NOJIT SMC expected 512, got {st_nojit['R21']}"

    has_arm64_jit = "ARM64-JIT(" in cfg_nojit
    if has_arm64_jit:
        assert "ARM64-JIT(OFF," in cfg_nojit and "insns=0," in cfg_nojit, f"{name} NOJIT did not disable JIT: {cfg_nojit}"
        st_jit, mem_jit, cfg_jit, out_jit = run_sim(bin_path, code_pa, data_pa, insns, "JIT")
        m_insns = re.search(r"ARM64-JIT\(ON, compiled=(\d+), exec=\d+, insns=(\d+),", cfg_jit)
        assert m_insns and int(m_insns.group(1)) > 0 and int(m_insns.group(2)) > 0, f"{name} JIT did not compile/exec: {cfg_jit}"
        if st_jit != st_nojit or mem_jit != mem_nojit:
            raise AssertionError(
                f"{name} JIT vs NOJIT MISMATCH!\n"
                f"  NOJIT regs={st_nojit}\n"
                f"  JIT   regs={st_jit}\n"
                f"  NOJIT mem ={mem_nojit}\n"
                f"  JIT   mem ={mem_jit}"
            )
        print(f"PASS {name}: JIT == NOJIT exact match (R16={st_jit['R16']}, R17={st_jit['R17']}, R18={st_jit['R18']}, R19={st_jit['R19']}, R21={st_jit['R21']}; compiled={m_insns.group(1)}, insns={m_insns.group(2)})")
    else:
        print(f"PASS {name}: portable-C NOJIT verified (R16={st_nojit['R16']}, R17={st_nojit['R17']}, R18={st_nojit['R18']}, R19={st_nojit['R19']}, R21={st_nojit['R21']})")


def main():
    verify_board("ds5900-LE", "ds5900", 0x00100000, 0x00110000)
    verify_board("ip22-BE",   "ip22",   0x08100000, 0x08110000)
    print("ALL MIPS JIT PARITY & SMC TESTS PASSED")


if __name__ == "__main__":
    main()
