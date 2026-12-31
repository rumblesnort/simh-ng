#!/usr/bin/env python3
# mips_asm.py: Clean-room two-pass little-endian MIPS-III assembler
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions are met:
#
# 1. Redistributions of source code must retain the above copyright notice,
#    this list of conditions and the following disclaimer.
# 2. Redistributions in binary form must reproduce the above copyright notice,
#    this list of conditions and the following disclaimer in the documentation
#    and/or other materials provided with the distribution.
# 3. Neither the name of the copyright holder nor the names of its
#    contributors may be used to endorse or promote products derived from
#    this software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
# AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
# IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
# LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
# CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
# SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
# INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
# CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
# ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
# POSSIBILITY OF SUCH DAMAGE.
#
# Clean-Room Sources Cited:
#   [R4400UM] MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich, 1994)

import argparse
import os
import re
import struct
import sys

GPR_MAP = {
    "zero": 0, "at": 1, "v0": 2, "v1": 3,
    "a0": 4, "a1": 5, "a2": 6, "a3": 7,
    "t0": 8, "t1": 9, "t2": 10, "t3": 11, "t4": 12, "t5": 13, "t6": 14, "t7": 15,
    "s0": 16, "s1": 17, "s2": 18, "s3": 19, "s4": 20, "s5": 21, "s6": 22, "s7": 23,
    "t8": 24, "t9": 25, "k0": 26, "k1": 27, "gp": 28, "sp": 29, "fp": 30, "s8": 30, "ra": 31,
}
for i in range(32):
    GPR_MAP[str(i)] = i

CP0_MAP = {
    "index": 0, "random": 1, "entrylo0": 2, "entrylo1": 3,
    "context": 4, "pagemask": 5, "wired": 6, "badvaddr": 8,
    "count": 9, "entryhi": 10, "compare": 11, "status": 12,
    "cause": 13, "epc": 14, "prid": 15, "config": 16,
    "lladdr": 17, "watchlo": 18, "watchhi": 19, "xcontext": 20,
    "ecc": 26, "cacheerr": 27, "taglo": 28, "taghi": 29, "errorepc": 30,
}

def parse_reg(tok: str) -> int:
    t = tok.strip().lower()
    if t.startswith("$"):
        t = t[1:]
    if t in GPR_MAP:
        return GPR_MAP[t]
    raise ValueError(f"Unknown GPR: {tok}")

def parse_freg(tok: str) -> int:
    t = tok.strip().lower()
    if t.startswith("$f"):
        return int(t[2:])
    if t.startswith("$"):
        return int(t[1:])
    raise ValueError(f"Unknown FPR: {tok}")

def parse_cp0(tok: str) -> int:
    t = tok.strip().lower()
    if t.startswith("$"):
        t = t[1:]
    if t in CP0_MAP:
        return CP0_MAP[t]
    return int(t, 0)

def eval_expr(expr: str, syms: dict) -> int:
    e = expr.strip()
    m = re.match(r"^%hi\((.+)\)$", e)
    if m:
        v = eval_expr(m.group(1), syms)
        return ((v + 0x8000) >> 16) & 0xFFFF
    m = re.match(r"^%lo\((.+)\)$", e)
    if m:
        v = eval_expr(m.group(1), syms)
        return v & 0xFFFF
    # Replace symbol names
    def repl(match):
        name = match.group(0)
        if name in syms:
            return str(syms[name])
        return name
    # Don't replace hex literals 0x...
    tokens = re.split(r"(0x[0-9a-fA-F]+|0b[01]+|\b[A-Za-z_][A-Za-z0-9_]*\b)", e)
    out = []
    for tok in tokens:
        if not tok:
            continue
        if tok.startswith(("0x", "0b")) or tok[0].isdigit():
            out.append(tok)
        elif re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", tok) and tok in syms:
            out.append(str(syms[tok]))
        else:
            out.append(tok)
    return int(eval("".join(out), {"__builtins__": {}}, {}))

def split_args(s: str):
    args, cur, in_q = [], [], False
    for ch in s:
        if ch == '"':
            in_q = not in_q
            cur.append(ch)
        elif ch == ',' and not in_q:
            args.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur:
        args.append("".join(cur).strip())
    return args

def parse_mem_op(tok: str, syms: dict):
    m = re.match(r"^(.*)\(([^)]+)\)$", tok.strip())
    if not m:
        raise ValueError(f"Bad memory operand: {tok}")
    off_s, base_s = m.group(1).strip(), m.group(2).strip()
    off = eval_expr(off_s, syms) if off_s else 0
    return off, parse_reg(base_s)

def enc_r(op, rs, rt, rd, sa, fn):
    return ((op & 63) << 26) | ((rs & 31) << 21) | ((rt & 31) << 16) | ((rd & 31) << 11) | ((sa & 31) << 6) | (fn & 63)

def enc_i(op, rs, rt, imm):
    return ((op & 63) << 26) | ((rs & 31) << 21) | ((rt & 31) << 16) | (imm & 0xFFFF)

def enc_j(op, target):
    return ((op & 63) << 26) | ((target >> 2) & 0x03FFFFFF)

def enc_f(fmt, ft, fs, fd, fn):
    return (0x11 << 26) | ((fmt & 31) << 21) | ((ft & 31) << 16) | ((fs & 31) << 11) | ((fd & 31) << 6) | (fn & 63)

SPECIAL_R = {
    "sll": (0x00, "sa"), "srl": (0x02, "sa"), "sra": (0x03, "sa"),
    "sllv": (0x04, "v"), "srlv": (0x06, "v"), "srav": (0x07, "v"),
    "dsllv": (0x14, "v"), "dsrlv": (0x16, "v"), "dsrav": (0x17, "v"),
    "add": (0x20, "3"), "addu": (0x21, "3"), "sub": (0x22, "3"), "subu": (0x23, "3"),
    "and": (0x24, "3"), "or": (0x25, "3"), "xor": (0x26, "3"), "nor": (0x27, "3"),
    "slt": (0x2A, "3"), "sltu": (0x2B, "3"),
    "dadd": (0x2C, "3"), "daddu": (0x2D, "3"), "dsub": (0x2E, "3"), "dsubu": (0x2F, "3"),
    "dsll": (0x38, "sa"), "dsrl": (0x3A, "sa"), "dsra": (0x3B, "sa"),
    "dsll32": (0x3C, "sa"), "dsrl32": (0x3E, "sa"), "dsra32": (0x3F, "sa"),
}

MULDIV_R = {
    "mult": 0x18, "multu": 0x19, "div": 0x1A, "divu": 0x1B,
    "dmult": 0x1C, "dmultu": 0x1D, "ddiv": 0x1E, "ddivu": 0x1F,
    "tge": 0x30, "tgeu": 0x31, "tlt": 0x32, "tltu": 0x33, "teq": 0x34, "tne": 0x36,
}

I_ALU = {
    "addi": 0x08, "addiu": 0x09, "slti": 0x0A, "sltiu": 0x0B,
    "andi": 0x0C, "ori": 0x0D, "xori": 0x0E, "daddi": 0x18, "daddiu": 0x19,
}

MEM_OPS = {
    "ldl": 0x1A, "ldr": 0x1B, "lb": 0x20, "lh": 0x21, "lwl": 0x22, "lw": 0x23,
    "lbu": 0x24, "lhu": 0x25, "lwr": 0x26, "lwu": 0x27, "sb": 0x28, "sh": 0x29,
    "swl": 0x2A, "sw": 0x2B, "sdl": 0x2C, "sdr": 0x2D, "swr": 0x2E,
    "ll": 0x30, "lld": 0x34, "ld": 0x37, "sc": 0x38, "scd": 0x3C, "sd": 0x3F,
}

F_MEM_OPS = {"lwc1": 0x31, "ldc1": 0x35, "swc1": 0x39, "sdc1": 0x3D}

BRANCH_2 = {"beq": 0x04, "bne": 0x05, "beql": 0x14, "bnel": 0x15}
BRANCH_1 = {"blez": 0x06, "bgtz": 0x07, "blezl": 0x16, "bgtzl": 0x17}
REGIMM_BR = {
    "bltz": 0x00, "bgez": 0x01, "bltzl": 0x02, "bgezl": 0x03,
    "bltzal": 0x10, "bgezal": 0x11, "bltzall": 0x12, "bgezall": 0x13,
}

FPU_2 = {"sqrt": 4, "abs": 5, "mov": 6, "neg": 7, "round.l": 8, "trunc.l": 9, "ceil.l": 10, "floor.l": 11,
         "round.w": 12, "trunc.w": 13, "ceil.w": 14, "floor.w": 15,
         "cvt.s": 32, "cvt.d": 33, "cvt.w": 36, "cvt.l": 37}
FPU_3 = {"add": 0, "sub": 1, "mul": 2, "div": 3}

def expand_pseudo(op, args, pc, syms, pass_num):
    if op == "nop":
        return [0]
    if op == "move":
        return [enc_r(0, parse_reg(args[1]), 0, parse_reg(args[0]), 0, 0x25)]
    if op in ("li", "la"):
        rd = parse_reg(args[0])
        if pass_num == 1:
            try:
                val = eval_expr(args[1], syms)
            except Exception:
                val = 0x10000000 # assume 2 words if symbol not yet defined
        else:
            val = eval_expr(args[1], syms)
        if op == "li" and -32768 <= val <= 32767:
            return [enc_i(0x09, 0, rd, val)]
        if op == "li" and 0 <= val <= 0xFFFF:
            return [enc_i(0x0D, 0, rd, val)]
        hi = (val >> 16) & 0xFFFF
        lo = val & 0xFFFF
        return [enc_i(0x0F, 0, rd, hi), enc_i(0x0D, rd, rd, lo)]
    if op == "b":
        off = 0 if pass_num == 1 else ((eval_expr(args[0], syms) - (pc + 4)) >> 2)
        return [enc_i(0x04, 0, 0, off)]
    if op == "beqz":
        off = 0 if pass_num == 1 else ((eval_expr(args[1], syms) - (pc + 4)) >> 2)
        return [enc_i(0x04, parse_reg(args[0]), 0, off)]
    if op == "bnez":
        off = 0 if pass_num == 1 else ((eval_expr(args[1], syms) - (pc + 4)) >> 2)
        return [enc_i(0x05, parse_reg(args[0]), 0, off)]
    if op in ("blt", "bge", "ble", "bgt", "bltu", "bgeu"):
        rs, rt = parse_reg(args[0]), parse_reg(args[1])
        off = 0 if pass_num == 1 else ((eval_expr(args[2], syms) - (pc + 8)) >> 2)
        slt_fn = 0x2B if op.endswith("u") else 0x2A
        if op in ("blt", "bltu"):
            return [enc_r(0, rs, rt, 1, 0, slt_fn), enc_i(0x05, 1, 0, off)]
        if op in ("bge", "bgeu"):
            return [enc_r(0, rs, rt, 1, 0, slt_fn), enc_i(0x04, 1, 0, off)]
        if op == "bgt":
            return [enc_r(0, rt, rs, 1, 0, 0x2A), enc_i(0x05, 1, 0, off)]
        if op == "ble":
            return [enc_r(0, rt, rs, 1, 0, 0x2A), enc_i(0x04, 1, 0, off)]
    return None

def assemble_insn(op, args, pc, syms, pass_num):
    ps = expand_pseudo(op, args, pc, syms, pass_num)
    if ps is not None:
        return ps

    if op in SPECIAL_R:
        fn, kind = SPECIAL_R[op]
        rd, a1, a2 = parse_reg(args[0]), parse_reg(args[1]), args[2]
        if kind == "3":
            return [enc_r(0, a1, parse_reg(a2), rd, 0, fn)]
        if kind == "v":
            return [enc_r(0, parse_reg(a2), a1, rd, 0, fn)]
        sa = 0 if pass_num == 1 else eval_expr(a2, syms)
        return [enc_r(0, 0, a1, rd, sa, fn)]

    if op in MULDIV_R:
        return [enc_r(0, parse_reg(args[0]), parse_reg(args[1]), 0, 0, MULDIV_R[op])]

    if op == "jr":
        return [enc_r(0, parse_reg(args[0]), 0, 0, 0, 0x08)]
    if op == "jalr":
        if len(args) == 1:
            return [enc_r(0, parse_reg(args[0]), 0, 31, 0, 0x09)]
        return [enc_r(0, parse_reg(args[1]), 0, parse_reg(args[0]), 0, 0x09)]
    if op == "mfhi": return [enc_r(0, 0, 0, parse_reg(args[0]), 0, 0x10)]
    if op == "mthi": return [enc_r(0, parse_reg(args[0]), 0, 0, 0, 0x11)]
    if op == "mflo": return [enc_r(0, 0, 0, parse_reg(args[0]), 0, 0x12)]
    if op == "mtlo": return [enc_r(0, parse_reg(args[0]), 0, 0, 0, 0x13)]
    if op == "syscall": return [0x0000000C]
    if op == "sync": return [0x0000000F]
    if op == "break":
        code = 0 if not args else (0 if pass_num == 1 else eval_expr(args[0], syms))
        return [((code & 0xFFFFF) << 6) | 0x0D]

    if op in I_ALU:
        imm = 0 if pass_num == 1 else eval_expr(args[2], syms)
        return [enc_i(I_ALU[op], parse_reg(args[1]), parse_reg(args[0]), imm)]
    if op == "lui":
        imm = 0 if pass_num == 1 else eval_expr(args[1], syms)
        return [enc_i(0x0F, 0, parse_reg(args[0]), imm)]

    if op in MEM_OPS:
        off, base = (0, 0) if pass_num == 1 else parse_mem_op(args[1], syms)
        if pass_num == 1:
            _, base = parse_mem_op("0(" + args[1].split("(")[1], {})
        return [enc_i(MEM_OPS[op], base, parse_reg(args[0]), off)]

    if op in F_MEM_OPS:
        off, base = (0, 0) if pass_num == 1 else parse_mem_op(args[1], syms)
        return [enc_i(F_MEM_OPS[op], base, parse_freg(args[0]), off)]

    if op in ("j", "jal"):
        t = 0 if pass_num == 1 else eval_expr(args[0], syms)
        return [enc_j(0x02 if op == "j" else 0x03, t)]

    if op in BRANCH_2:
        off = 0 if pass_num == 1 else ((eval_expr(args[2], syms) - (pc + 4)) >> 2)
        return [enc_i(BRANCH_2[op], parse_reg(args[0]), parse_reg(args[1]), off)]
    if op in BRANCH_1:
        off = 0 if pass_num == 1 else ((eval_expr(args[1], syms) - (pc + 4)) >> 2)
        return [enc_i(BRANCH_1[op], parse_reg(args[0]), 0, off)]
    if op in REGIMM_BR:
        off = 0 if pass_num == 1 else ((eval_expr(args[1], syms) - (pc + 4)) >> 2)
        return [enc_i(0x01, parse_reg(args[0]), REGIMM_BR[op], off)]

    if op in ("mfc0", "dmfc0", "mtc0", "dmtc0"):
        rs_map = {"mfc0": 0, "dmfc0": 1, "mtc0": 4, "dmtc0": 5}
        return [(0x10 << 26) | (rs_map[op] << 21) | (parse_reg(args[0]) << 16) | (parse_cp0(args[1]) << 11)]
    if op == "tlbr":  return [0x42000001]
    if op == "tlbwi": return [0x42000002]
    if op == "tlbwr": return [0x42000006]
    if op == "tlbp":  return [0x42000008]
    if op == "eret":  return [0x42000018]
    if op == "rfe":   return [0x42000010]

    if op in ("mfc1", "dmfc1", "cfc1", "mtc1", "dmtc1", "ctc1"):
        rs_map = {"mfc1": 0, "dmfc1": 1, "cfc1": 2, "mtc1": 4, "dmtc1": 5, "ctc1": 6}
        return [enc_f(rs_map[op], parse_reg(args[0]), parse_freg(args[1]), 0, 0)]
    if op in ("bc1f", "bc1t", "bc1fl", "bc1tl"):
        ft_map = {"bc1f": 0, "bc1t": 1, "bc1fl": 2, "bc1tl": 3}
        off = 0 if pass_num == 1 else ((eval_expr(args[0], syms) - (pc + 4)) >> 2)
        return [enc_i(0x11, 8, ft_map[op], off)]

    if "." in op:
        base_op, fmt_s = op.rsplit(".", 1)
        fmt_map = {"s": 16, "d": 17, "w": 20, "l": 21}
        if fmt_s in fmt_map:
            fmt = fmt_map[fmt_s]
            if base_op in FPU_3:
                return [enc_f(fmt, parse_freg(args[2]), parse_freg(args[1]), parse_freg(args[0]), FPU_3[base_op])]
            if base_op in FPU_2:
                return [enc_f(fmt, 0, parse_freg(args[1]), parse_freg(args[0]), FPU_2[base_op])]
            if base_op.startswith("c."):
                cond_map = {"c.f": 48, "c.un": 49, "c.eq": 50, "c.ueq": 51, "c.olt": 52, "c.ult": 53,
                            "c.ole": 54, "c.ule": 55, "c.sf": 56, "c.ngle": 57, "c.seq": 58, "c.ngl": 59,
                            "c.lt": 60, "c.nge": 61, "c.le": 62, "c.ngt": 63}
                if base_op in cond_map:
                    return [enc_f(fmt, parse_freg(args[1]), parse_freg(args[0]), 0, cond_map[base_op])]

    raise ValueError(f"Unknown instruction: {op} {args}")

def assemble_file(path: str, base_addr: int, predefs: dict = None, big_endian: bool = False):
    ep = ">" if big_endian else "<"
    with open(path, "r") as f:
        lines = f.readlines()

    syms = dict(predefs) if predefs else {}
    out = bytearray()

    for pass_num in (1, 2):
        pc = base_addr
        out = bytearray()
        for lineno, raw in enumerate(lines, 1):
            line = re.sub(r"#.*$|//.*$", "", raw).strip()
            if not line:
                continue
            while ":" in line and not line.startswith("."):
                m = re.match(r"^([A-Za-z_.$][A-Za-z0-9_.$]*)\s*:\s*(.*)$", line)
                if not m:
                    break
                lbl, line = m.group(1), m.group(2).strip()
                if pass_num == 1:
                    syms[lbl] = pc
                if not line:
                    break
            if not line:
                continue

            parts = line.split(None, 1)
            op = parts[0].lower()
            rest = parts[1].strip() if len(parts) > 1 else ""

            if op == ".equ":
                k, v = split_args(rest)
                key = k.strip()
                if key not in (predefs or {}):
                    syms[key] = eval_expr(v, syms)
            elif op == ".org":
                target = eval_expr(rest, syms)
                if target < pc:
                    raise ValueError(f"Line {lineno}: .org 0x{target:x} < pc 0x{pc:x}")
                if pass_num == 2:
                    out.extend(b"\x00" * (target - pc))
                pc = target
            elif op == ".align":
                n = eval_expr(rest, syms)
                align = 1 << n
                pad = (align - (pc % align)) % align
                if pass_num == 2:
                    out.extend(b"\x00" * pad)
                pc += pad
            elif op == ".space":
                n = eval_expr(rest, syms)
                if pass_num == 2:
                    out.extend(b"\x00" * n)
                pc += n
            elif op == ".word":
                for a in split_args(rest):
                    v = 0 if pass_num == 1 else eval_expr(a, syms)
                    if pass_num == 2:
                        out.extend(struct.pack(ep + "I", v & 0xFFFFFFFF))
                    pc += 4
            elif op == ".dword":
                for a in split_args(rest):
                    v = 0 if pass_num == 1 else eval_expr(a, syms)
                    if pass_num == 2:
                        out.extend(struct.pack(ep + "Q", v & 0xFFFFFFFFFFFFFFFF))
                    pc += 8
            elif op == ".half":
                for a in split_args(rest):
                    v = 0 if pass_num == 1 else eval_expr(a, syms)
                    if pass_num == 2:
                        out.extend(struct.pack(ep + "H", v & 0xFFFF))
                    pc += 2
            elif op == ".byte":
                for a in split_args(rest):
                    v = 0 if pass_num == 1 else eval_expr(a, syms)
                    if pass_num == 2:
                        out.append(v & 0xFF)
                    pc += 1
            elif op in (".ascii", ".asciiz"):
                s = bytes(rest.strip()[1:-1], "utf-8").decode("unicode_escape").encode("latin1")
                if op == ".asciiz":
                    s += b"\x00"
                if pass_num == 2:
                    out.extend(s)
                pc += len(s)
            else:
                args = split_args(rest) if rest else []
                words = assemble_insn(op, args, pc, syms, pass_num)
                if pass_num == 2:
                    for w in words:
                        out.extend(struct.pack(ep + "I", w & 0xFFFFFFFF))
                pc += 4 * len(words)

    return bytes(out), syms

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--base", default="0xBFC00000")
    ap.add_argument("--symmap", default=None)
    ap.add_argument("--def", dest="defs", action="append", default=[])
    ap.add_argument("--big-endian", "-EB", action="store_true", default=False)
    args = ap.parse_args()

    predefs = {}
    for d in args.defs:
        k, v = d.split("=", 1)
        predefs[k.strip()] = int(v.strip(), 0)

    base = int(args.base, 0)
    data, syms = assemble_file(args.input, base, predefs, big_endian=args.big_endian)
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(data)
    if args.symmap:
        with open(args.symmap, "w") as f:
            for k in sorted(syms, key=lambda x: syms[x]):
                f.write(f"0x{syms[k]:08x} {k}\n")

if __name__ == "__main__":
    main()
