#!/usr/bin/env python3
# sparc_asm.py: Clean-room two-pass SPARC v9 big-endian assembler
#
# Copyright (c) 2026, Richard Fogle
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

import argparse
import os
import re
import struct
import sys

REGS = {}
for i in range(8):
    REGS[f"%g{i}"] = i
    REGS[f"%o{i}"] = 8 + i
    REGS[f"%l{i}"] = 16 + i
    REGS[f"%i{i}"] = 24 + i
    REGS[f"%r{i}"] = i
    REGS[f"%r{8+i}"] = 8 + i
    REGS[f"%r{16+i}"] = 16 + i
    REGS[f"%r{24+i}"] = 24 + i
REGS["%sp"] = 14
REGS["%fp"] = 30

FREGS = {f"%f{i}": i for i in range(64)}
for i in range(0, 64, 2):
    # Double-precision encoding: bit 5 in bit 0
    FREGS[f"%d{i}"] = (i & 0x1E) | ((i >> 5) & 1)

PREGS = {
    "%tpc": 0, "%tnpc": 1, "%tstate": 2, "%tt": 3, "%tick": 4,
    "%tba": 5, "%pstate": 6, "%tl": 7, "%pil": 8, "%cwp": 9,
    "%cansave": 10, "%canrestore": 11, "%cleanwin": 12, "%otherwin": 13,
    "%wstate": 14, "%ver": 31,
}

ASRS = {
    "%y": 0, "%ccr": 2, "%asi": 3, "%tick": 4, "%pc": 5, "%fprs": 6,
    "%gsr": 19, "%set_softint": 20, "%clear_softint": 21, "%softint": 22,
    "%tick_cmpr": 23,
}

FP_OP1 = {
    "fmovs": 0x001, "fmovd": 0x002, "fnegs": 0x005, "fnegd": 0x006,
    "fabss": 0x009, "fabsd": 0x00A, "fsqrts": 0x029, "fsqrtd": 0x02A,
    "fadds": 0x041, "faddd": 0x042, "fsubs": 0x045, "fsubd": 0x046,
    "fmuls": 0x049, "fmuld": 0x04A, "fdivs": 0x04D, "fdivd": 0x04E,
    "fsmuld": 0x069, "fitos": 0x0C4, "fitod": 0x0C8, "fstod": 0x0C6,
    "fdtos": 0x0C9, "fstoi": 0x0D1, "fdtoi": 0x0D2,
}

VIS_OP = {
    "alignaddr": 0x018, "alignaddrl": 0x01A, "faligndata": 0x048,
    "fzero": 0x060, "fzeros": 0x061, "fone": 0x07E, "fones": 0x07F,
    "fsrc1": 0x074, "fsrc2": 0x078, "fnot1": 0x06A, "fnot2": 0x066,
    "for": 0x07C, "fand": 0x070, "fxor": 0x06C,
}

ALU_OP3 = {
    "add": 0x00, "and": 0x01, "or": 0x02, "xor": 0x03,
    "sub": 0x04, "andn": 0x05, "orn": 0x06, "xnor": 0x07,
    "addc": 0x08, "mulx": 0x09, "umul": 0x0A, "smul": 0x0B,
    "subc": 0x0C, "udivx": 0x0D, "udiv": 0x0E, "sdiv": 0x0F,
    "addcc": 0x10, "andcc": 0x11, "orcc": 0x12, "xorcc": 0x13,
    "addc": 0x08, "subc": 0x0C, "addccc": 0x18, "subccc": 0x1C,
    "subcc": 0x14, "andncc": 0x15, "orncc": 0x16, "xnorcc": 0x17,
    "sdivx": 0x1D,
    "sll": 0x25, "srl": 0x26, "sra": 0x27,
    "sllx": 0x25, "srlx": 0x26, "srax": 0x27,
    "popc": 0x2E,
}

BR_COND = {
    "bn": 0, "be": 1, "bz": 1, "ble": 2, "bl": 3, "bleu": 4,
    "bcs": 5, "blu": 5, "bneg": 6, "bvs": 7,
    "ba": 8, "bne": 9, "bnz": 9, "bg": 10, "bge": 11, "bgu": 12,
    "bcc": 13, "bgeu": 13, "bpos": 14, "bvc": 15,
}

BPR_COND = {
    "brz": 1, "brlez": 2, "brlz": 3,
    "brnz": 5, "brgz": 6, "brgez": 7,
}

MEM_OP3 = {
    "lduw": 0x00, "ld": 0x00, "ldub": 0x01, "lduh": 0x02, "ldd": 0x03,
    "stw": 0x04, "st": 0x04, "stb": 0x05, "sth": 0x06, "std": 0x07,
    "ldsw": 0x08, "ldsb": 0x09, "ldsh": 0x0A, "ldx": 0x0B,
    "ldstub": 0x0D, "stx": 0x0E, "swap": 0x0F,
    "lduwa": 0x10, "lda": 0x10, "lduba": 0x11, "lduha": 0x12,
    "stwa": 0x14, "sta": 0x14, "stba": 0x15, "stha": 0x16,
    "ldswa": 0x18, "ldxa": 0x1B, "stxa": 0x1E,
    "ldf": 0x20, "lddf": 0x23, "stf": 0x24, "stdf": 0x27,
    "lddfa": 0x33, "stdfa": 0x37,
}

def parse_imm(tok, syms):
    tok = tok.strip()
    m = re.match(r"^%hi\((.+)\)$", tok)
    if m:
        return (parse_imm(m.group(1), syms) >> 10) & 0x3FFFFF
    m = re.match(r"^%lo\((.+)\)$", tok)
    if m:
        return parse_imm(m.group(1), syms) & 0x3FF
    m = re.match(r"^%hh\((.+)\)$", tok)
    if m:
        return (parse_imm(m.group(1), syms) >> 42) & 0x3FFFFF
    m = re.match(r"^%hm\((.+)\)$", tok)
    if m:
        return (parse_imm(m.group(1), syms) >> 32) & 0x3FF
    if tok in syms:
        return syms[tok]
    if "+" in tok and not tok.startswith("+"):
        p1, p2 = tok.rsplit("+", 1)
        return parse_imm(p1, syms) + parse_imm(p2, syms)
    if "-" in tok and not tok.startswith("-"):
        p1, p2 = tok.rsplit("-", 1)
        return parse_imm(p1, syms) - parse_imm(p2, syms)
    return int(tok, 0)

def enc_fmt3_i(op, rd, op3, rs1, rs2):
    return (op << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | rs2

def enc_fmt3_imm(op, rd, op3, rs1, simm13):
    return (op << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (1 << 13) | (simm13 & 0x1FFF)

def parse_mem_arg(arg, syms):
    arg = arg.strip()
    if arg.startswith("[") and arg.endswith("]"):
        inner = arg[1:-1].strip()
        if "+" in inner:
            p1, p2 = inner.split("+", 1)
            r1 = REGS[p1.strip()]
            p2 = p2.strip()
            if p2 in REGS:
                return r1, False, REGS[p2]
            return r1, True, parse_imm(p2, syms)
        if "-" in inner:
            p1, p2 = inner.split("-", 1)
            return REGS[p1.strip()], True, -parse_imm(p2.strip(), syms)
        return REGS[inner], True, 0
    raise ValueError(f"Bad memory operand: {arg}")

def strip_comment(raw):
    in_str = False
    esc = False
    out = []
    for ch in raw:
        if esc:
            out.append(ch)
            esc = False
            continue
        if in_str:
            out.append(ch)
            if ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
        elif ch in ("!", "#"):
            break
        else:
            out.append(ch)
    return "".join(out).strip()

def expand_includes(lines, inc_dir=None, depth=0):
    if depth > 16:
        raise ValueError("Include nesting too deep")
    result = []
    for raw in lines:
        line = strip_comment(raw)
        if line.lower().startswith(".include"):
            rest = line[8:].strip()
            path = rest.strip('"')
            full = os.path.join(inc_dir, path) if (inc_dir and not os.path.isabs(path)) else path
            with open(full, "r") as f:
                sub = f.readlines()
            result.extend(expand_includes(sub, os.path.dirname(full), depth + 1))
        else:
            result.append(raw)
    return result

def assemble(lines, base_addr, inc_dir=None):
    lines = expand_includes(lines, inc_dir=inc_dir)
    syms = {}
    items = []
    pc = base_addr

    for raw in lines:
        line = strip_comment(raw)
        if not line:
            continue
        while ":" in line and not line.startswith("."):
            lbl, rest = line.split(":", 1)
            syms[lbl.strip()] = pc
            line = rest.strip()
            if not line:
                break
        if not line:
            continue

        parts = line.split(None, 1)
        op = parts[0].lower()
        rest = parts[1].strip() if len(parts) > 1 else ""

        if op == ".org":
            pc = parse_imm(rest, syms)
            items.append(("org", pc))
        elif op == ".align":
            al = parse_imm(rest, syms)
            pc = (pc + al - 1) & ~(al - 1)
            items.append(("org", pc))
        elif op == ".equ":
            name, val = [x.strip() for x in rest.split(",", 1)]
            syms[name] = parse_imm(val, syms)
        elif op == ".space":
            n = parse_imm(rest, syms)
            items.append(("bytes", pc, b"\x00" * n))
            pc += n
        elif op == ".word":
            vals = [x.strip() for x in rest.split(",")]
            items.append(("word", pc, vals))
            pc += 4 * len(vals)
        elif op == ".half":
            vals = [x.strip() for x in rest.split(",")]
            items.append(("half", pc, vals))
            pc += 2 * len(vals)
        elif op == ".xword":
            vals = [x.strip() for x in rest.split(",")]
            items.append(("xword", pc, vals))
            pc += 8 * len(vals)
        elif op == ".byte":
            vals = [x.strip() for x in rest.split(",")]
            items.append(("byte", pc, vals))
            pc += len(vals)
        elif op in (".asciz", ".ascii"):
            raw_s = rest.strip()
            if raw_s.startswith('"') and raw_s.endswith('"'):
                raw_s = raw_s[1:-1]
            s = bytes(raw_s, "utf-8").decode("unicode_escape").encode("latin1")
            if op == ".asciz":
                s += b"\x00"
            items.append(("bytes", pc, s))
            pc += len(s)
        elif op == "set":
            items.append(("set", pc, rest))
            pc += 8
        else:
            items.append(("insn", pc, op, rest))
            pc += 4

    out = bytearray()
    cur_pc = base_addr
    for it in items:
        kind = it[0]
        if kind == "org":
            target = it[1]
            if target > cur_pc:
                out.extend(b"\x00" * (target - cur_pc))
            cur_pc = target
            continue
        ipc = it[1]
        if ipc > cur_pc:
            out.extend(b"\x00" * (ipc - cur_pc))
            cur_pc = ipc

        if kind == "word":
            for v in it[2]:
                out.extend(struct.pack(">I", parse_imm(v, syms) & 0xFFFFFFFF))
                cur_pc += 4
        elif kind == "half":
            for v in it[2]:
                out.extend(struct.pack(">H", parse_imm(v, syms) & 0xFFFF))
                cur_pc += 2
        elif kind == "xword":
            for v in it[2]:
                out.extend(struct.pack(">Q", parse_imm(v, syms) & 0xFFFFFFFFFFFFFFFF))
                cur_pc += 8
        elif kind == "byte":
            for v in it[2]:
                out.append(parse_imm(v, syms) & 0xFF)
                cur_pc += 1
        elif kind == "bytes":
            out.extend(it[2])
            cur_pc += len(it[2])
        elif kind == "set":
            v_str, rd_str = [x.strip() for x in it[2].split(",")]
            val = parse_imm(v_str, syms) & 0xFFFFFFFF
            rd = REGS[rd_str]
            out.extend(struct.pack(">I", (0 << 30) | (rd << 25) | (4 << 22) | ((val >> 10) & 0x3FFFFF)))
            out.extend(struct.pack(">I", enc_fmt3_imm(2, rd, 0x02, rd, val & 0x3FF)))
            cur_pc += 8
        elif kind == "insn":
            _, _, op, rest = it
            args = [a.strip() for a in rest.split(",")] if rest else []
            word = 0

            if op == "nop":
                word = 0x01000000
            elif op == "ret":
                word = enc_fmt3_imm(2, 0, 0x38, 31, 8)
            elif op == "retl":
                word = enc_fmt3_imm(2, 0, 0x38, 15, 8)
            elif op == "sethi":
                imm22 = parse_imm(args[0], syms) & 0x3FFFFF
                word = (0 << 30) | (REGS[args[1]] << 25) | (4 << 22) | imm22
            elif op == "call":
                disp = (parse_imm(args[0], syms) - ipc) >> 2
                word = (1 << 30) | (disp & 0x3FFFFFFF)
            elif op in ("mov", "clr"):
                if op == "clr":
                    word = enc_fmt3_i(2, REGS[args[0]], 0x02, 0, 0)
                elif args[0] in REGS:
                    word = enc_fmt3_i(2, REGS[args[1]], 0x02, 0, REGS[args[0]])
                else:
                    word = enc_fmt3_imm(2, REGS[args[1]], 0x02, 0, parse_imm(args[0], syms))
            elif op == "cmp":
                if args[1] in REGS:
                    word = enc_fmt3_i(2, 0, 0x14, REGS[args[0]], REGS[args[1]])
                else:
                    word = enc_fmt3_imm(2, 0, 0x14, REGS[args[0]], parse_imm(args[1], syms))
            elif op in BR_COND or (op.endswith(",a") and op[:-2] in BR_COND):
                annul = 1 if op.endswith(",a") else 0
                bname = op[:-2] if annul else op
                cond = BR_COND[bname]
                if len(args) == 2 and args[0] in ("%xcc", "%icc"):
                    cc1 = 1 if args[0] == "%xcc" else 0
                    disp19 = (parse_imm(args[1], syms) - ipc) >> 2
                    word = (0 << 30) | (annul << 29) | (cond << 25) | (1 << 22) | (cc1 << 21) | (1 << 19) | (disp19 & 0x7FFFF)
                else:
                    disp22 = (parse_imm(args[0], syms) - ipc) >> 2
                    word = (0 << 30) | (annul << 29) | (cond << 25) | (2 << 22) | (disp22 & 0x3FFFFF)
            elif op in BPR_COND or (op.endswith(",a") and op[:-2] in BPR_COND):
                annul = 1 if op.endswith(",a") else 0
                bname = op[:-2] if annul else op
                rcond = BPR_COND[bname]
                rs1 = REGS[args[0]]
                disp16 = (parse_imm(args[1], syms) - ipc) >> 2
                d16hi = (disp16 >> 14) & 3
                d16lo = disp16 & 0x3FFF
                word = (0 << 30) | (annul << 29) | (rcond << 25) | (3 << 22) | (d16hi << 20) | (1 << 19) | (rs1 << 14) | d16lo
            elif op in ALU_OP3:
                op3 = ALU_OP3[op]
                xbit = (1 << 12) if op in ("sllx", "srlx", "srax") else 0
                if op == "popc":
                    rs2_or_imm = args[0]
                    rd = REGS[args[1]]
                    if rs2_or_imm in REGS:
                        word = enc_fmt3_i(2, rd, op3, 0, REGS[rs2_or_imm])
                    else:
                        word = enc_fmt3_imm(2, rd, op3, 0, parse_imm(rs2_or_imm, syms))
                else:
                    rs1 = REGS[args[0]]
                    rd = REGS[args[2]]
                    if args[1] in REGS:
                        word = enc_fmt3_i(2, rd, op3, rs1, REGS[args[1]]) | xbit
                    else:
                        word = enc_fmt3_imm(2, rd, op3, rs1, parse_imm(args[1], syms)) | xbit
            elif op in ("save", "restore"):
                op3 = 0x3C if op == "save" else 0x3D
                if not args:
                    word = enc_fmt3_i(2, 0, op3, 0, 0)
                else:
                    rs1 = REGS[args[0]]
                    rd = REGS[args[2]]
                    if args[1] in REGS:
                        word = enc_fmt3_i(2, rd, op3, rs1, REGS[args[1]])
                    else:
                        word = enc_fmt3_imm(2, rd, op3, rs1, parse_imm(args[1], syms))
            elif op in ("saved", "restored"):
                word = enc_fmt3_i(2, 0 if op == "saved" else 1, 0x31, 0, 0)
            elif op in ("done", "retry"):
                word = enc_fmt3_i(2, 0 if op == "done" else 1, 0x3E, 0, 0)
            elif op == "jmpl":
                rs1, is_i, op2 = parse_mem_arg(args[0], syms)
                rd = REGS[args[1]]
                word = enc_fmt3_imm(2, rd, 0x38, rs1, op2) if is_i else enc_fmt3_i(2, rd, 0x38, rs1, op2)
            elif op == "flush":
                rs1, is_i, op2 = parse_mem_arg(args[0], syms)
                word = enc_fmt3_imm(2, 0, 0x3B, rs1, op2) if is_i else enc_fmt3_i(2, 0, 0x3B, rs1, op2)
            elif op == "rdpr":
                word = enc_fmt3_i(2, REGS[args[1]], 0x2A, PREGS[args[0]], 0)
            elif op == "wrpr":
                rs1 = REGS[args[0]]
                rd = PREGS[args[2]]
                if args[1] in REGS:
                    word = enc_fmt3_i(2, rd, 0x32, rs1, REGS[args[1]])
                else:
                    word = enc_fmt3_imm(2, rd, 0x32, rs1, parse_imm(args[1], syms))
            elif op == "hcall":
                imm = parse_imm(args[0], syms) & 0x1FFF
                word = enc_fmt3_imm(2, 0, 0x37, 0, imm)
            elif op == "wr":
                rs1 = REGS[args[0]]
                rd = ASRS[args[2]]
                if args[1] in REGS:
                    word = enc_fmt3_i(2, rd, 0x30, rs1, REGS[args[1]])
                else:
                    word = enc_fmt3_imm(2, rd, 0x30, rs1, parse_imm(args[1], syms))
            elif op == "rd":
                word = enc_fmt3_i(2, REGS[args[1]], 0x28, ASRS[args[0]], 0)
            elif op in FP_OP1:
                opf = FP_OP1[op]
                if len(args) == 2:
                    rs1, rs2, rd = 0, FREGS[args[0]], FREGS[args[1]]
                else:
                    rs1, rs2, rd = FREGS[args[0]], FREGS[args[1]], FREGS[args[2]]
                word = (2 << 30) | (rd << 25) | (0x34 << 19) | (rs1 << 14) | (opf << 5) | rs2
            elif op in ("fcmps", "fcmpd"):
                opf = 0x051 if op == "fcmps" else 0x052
                word = (2 << 30) | (0 << 25) | (0x35 << 19) | (FREGS[args[0]] << 14) | (opf << 5) | FREGS[args[1]]
            elif op in VIS_OP:
                opf = VIS_OP[op]
                if op in ("fzero", "fzeros", "fone", "fones"):
                    rs1, rs2, rd = 0, 0, FREGS[args[0]]
                elif op in ("alignaddr", "alignaddrl"):
                    rs1, rs2, rd = REGS[args[0]], REGS[args[1]], REGS[args[2]]
                else:
                    rs1, rs2, rd = FREGS[args[0]], FREGS[args[1]], FREGS[args[2]]
                word = (2 << 30) | (rd << 25) | (0x36 << 19) | (rs1 << 14) | (opf << 5) | rs2
            elif op in MEM_OP3:
                op3 = MEM_OP3[op]
                is_st = op.startswith("st")
                m_arg = args[1] if is_st else args[0]
                r_arg = args[0] if is_st else args[1]
                asi_str = None
                if "]" in m_arg and not m_arg.endswith("]"):
                    m_part, asi_str = m_arg.split("]", 1)
                    m_arg = m_part.strip() + "]"
                    asi_str = asi_str.strip()
                rs1, is_i, op2 = parse_mem_arg(m_arg, syms)
                rd = FREGS[r_arg] if r_arg in FREGS else REGS[r_arg]
                if asi_str is not None:
                    if is_i and op2 != 0:
                        raise ValueError(f"Immediate offset {op2} not allowed with immediate ASI in '{op}'")
                    asi = parse_imm(asi_str, syms) & 0xFF
                    rs2 = 0 if is_i else op2
                    word = (3 << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (asi << 5) | rs2
                elif is_i:
                    word = enc_fmt3_imm(3, rd, op3, rs1, op2)
                else:
                    word = enc_fmt3_i(3, rd, op3, rs1, op2)
            else:
                raise ValueError(f"Unknown opcode '{op}' at 0x{ipc:x}")

            out.extend(struct.pack(">I", word & 0xFFFFFFFF))
            cur_pc += 4

    return bytes(out)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--base", default="0x1FFF0000000")
    args = ap.parse_args()
    with open(args.input, "r") as f:
        data = assemble(f.readlines(), int(args.base, 0), inc_dir=os.path.dirname(os.path.abspath(args.input)))
    with open(args.output, "wb") as f:
        f.write(data)

if __name__ == "__main__":
    main()
