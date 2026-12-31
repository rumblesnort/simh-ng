#!/usr/bin/env python3
# sparc_asm.py: Clean-room two-pass SPARC v9 big-endian assembler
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

import argparse
import os
import re
import struct
import sys


class AsmError(ValueError):
    """Assembler diagnostic with source (file:line) location."""

    def __init__(self, msg, loc=None):
        self.loc = loc
        self.msg = msg
        super().__init__(f"{loc}: {msg}" if loc else msg)


REGS = {}
for _i in range(8):
    REGS[f"%g{_i}"] = _i
    REGS[f"%o{_i}"] = 8 + _i
    REGS[f"%l{_i}"] = 16 + _i
    REGS[f"%i{_i}"] = 24 + _i
    REGS[f"%r{_i}"] = _i
    REGS[f"%r{8 + _i}"] = 8 + _i
    REGS[f"%r{16 + _i}"] = 16 + _i
    REGS[f"%r{24 + _i}"] = 24 + _i
REGS["%sp"] = 14
REGS["%fp"] = 30

FREGS = {f"%f{i}": i for i in range(64)}
for _i in range(0, 64, 2):
    # Double-precision encoding: bit 5 in bit 0 [SPARCV9 §5.1.4.1]
    FREGS[f"%d{_i}"] = (_i & 0x1E) | ((_i >> 5) & 1)

PREGS = {
    "%tpc": 0, "%tnpc": 1, "%tstate": 2, "%tt": 3, "%tick": 4,
    "%tba": 5, "%pstate": 6, "%tl": 7, "%pil": 8, "%cwp": 9,
    "%cansave": 10, "%canrestore": 11, "%cleanwin": 12, "%otherwin": 13,
    "%wstate": 14, "%ver": 31,
}

ASRS = {
    "%y": 0, "%ccr": 2, "%asi": 3, "%tick": 4, "%pc": 5, "%fprs": 6,
    "%gsr": 19, "%set_softint": 20, "%clear_softint": 21, "%softint": 22,
    "%tick_cmpr": 23, "%stick": 24, "%stick_cmpr": 25,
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
    "subcc": 0x14, "andncc": 0x15, "orncc": 0x16, "xnorcc": 0x17,
    "addccc": 0x18, "subccc": 0x1C, "sdivx": 0x1D,
    "sll": 0x25, "srl": 0x26, "sra": 0x27,
    "sllx": 0x25, "srlx": 0x26, "srax": 0x27,
    "popc": 0x2E,
}

SHIFT32_OPS = {"sll", "srl", "sra"}
SHIFT64_OPS = {"sllx", "srlx", "srax"}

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

MOVCC_COND = {
    "movn": 0, "move": 1, "movz": 1, "movle": 2, "movl": 3, "movleu": 4,
    "movcs": 5, "movlu": 5, "movneg": 6, "movvs": 7,
    "mova": 8, "movne": 9, "movnz": 9, "movg": 10, "movge": 11, "movgu": 12,
    "movcc": 13, "movgeu": 13, "movpos": 14, "movvc": 15,
}

MOVCC_CC = {
    "%icc": (1, 0, 0),
    "%xcc": (1, 1, 0),
    "%fcc0": (0, 0, 0),
    "%fcc1": (0, 0, 1),
    "%fcc2": (0, 1, 0),
    "%fcc3": (0, 1, 1),
}

MOVR_COND = {
    "movrz": 1, "movre": 1, "movrlez": 2, "movrlz": 3,
    "movrnz": 5, "movrne": 5, "movrgz": 6, "movrgez": 7,
}

# [SPARCV9 §A.30] MEMBAR cmask[6:4] | mmask[3:0]
MEMBAR_MASKS = {
    "#loadload": 0x01,
    "#storeload": 0x02,
    "#loadstore": 0x04,
    "#storestore": 0x08,
    "#lookaside": 0x10,
    "#memissue": 0x20,
    "#sync": 0x40,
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

CAS_OP3 = {
    "cas": (0x3C, True),
    "casx": (0x3E, True),
    "casa": (0x3C, False),
    "casxa": (0x3E, False),
}

_LABEL_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_.$]*|\d+)\s*:(.*)$")
_LOCAL_REF_RE = re.compile(r"^(\d+)([fb])$")
_TOK_RE = re.compile(
    r"\s*(?:"
    r"(%[a-zA-Z]+(?=\s*\())|"          # relocation function: %hi, %lo, %hh, %hm
    r"(#[A-Za-z_][A-Za-z0-9_]*)|"      # membar mask token: #Sync, etc.
    r"(0[xX][0-9a-fA-F]+|0[bB][01]+|0[oO][0-7]+|\d+[fb]\b|\d+)|"  # number or local ref
    r"([A-Za-z_.$][A-Za-z0-9_.$]*)|"   # symbol identifier
    r"(<<|>>|[()+\-*/%&|^~])"          # operators & parens
    r")"
)


def _tokenize_expr(text, loc):
    tokens = []
    pos = 0
    n = len(text)
    while pos < n:
        if text[pos].isspace():
            pos += 1
            continue
        m = _TOK_RE.match(text, pos)
        if not m:
            raise AsmError(f"Unexpected token near {text[pos:]!r} in expression {text!r}", loc)
        pos = m.end()
        if m.group(1):
            tokens.append(("REL", m.group(1).lower()))
        elif m.group(2):
            tokens.append(("MASK", m.group(2).lower()))
        elif m.group(3):
            tok = m.group(3)
            if _LOCAL_REF_RE.match(tok):
                tokens.append(("LOCAL", tok))
            else:
                tokens.append(("NUM", int(tok, 0)))
        elif m.group(4):
            tokens.append(("IDENT", m.group(4)))
        else:
            tokens.append(("OP", m.group(5)))
    tokens.append(("EOF", None))
    return tokens


class ExprParser:
    """Safe recursive-descent integer expression parser (zero eval())."""

    def __init__(self, text, syms, loc=None, local_labels=None, cur_pc=None, allow_masks=False):
        self.text = text
        self.syms = syms
        self.loc = loc
        self.local_labels = local_labels or {}
        self.cur_pc = cur_pc
        self.allow_masks = allow_masks
        self.tokens = _tokenize_expr(text, loc)
        self.idx = 0

    def _peek(self):
        return self.tokens[self.idx]

    def _consume(self, expected_kind=None, expected_val=None):
        kind, val = self.tokens[self.idx]
        if expected_kind is not None and kind != expected_kind:
            raise AsmError(f"Expected {expected_kind}, got {val!r} in expression {self.text!r}", self.loc)
        if expected_val is not None and val != expected_val:
            raise AsmError(f"Expected {expected_val!r}, got {val!r} in expression {self.text!r}", self.loc)
        self.idx += 1
        return kind, val

    def parse(self):
        val = self._parse_bitor()
        if self._peek()[0] != "EOF":
            raise AsmError(f"Trailing token {self._peek()[1]!r} in expression {self.text!r}", self.loc)
        return val

    def _parse_bitor(self):
        val = self._parse_bitxor()
        while self._peek() == ("OP", "|"):
            self._consume()
            val |= self._parse_bitxor()
        return val

    def _parse_bitxor(self):
        val = self._parse_bitand()
        while self._peek() == ("OP", "^"):
            self._consume()
            val ^= self._parse_bitand()
        return val

    def _parse_bitand(self):
        val = self._parse_shift()
        while self._peek() == ("OP", "&"):
            self._consume()
            val &= self._parse_shift()
        return val

    def _parse_shift(self):
        val = self._parse_add()
        while self._peek()[0] == "OP" and self._peek()[1] in ("<<", ">>"):
            _, op = self._consume()
            rhs = self._parse_add()
            if rhs < 0:
                raise AsmError(f"Negative shift count {rhs} in expression {self.text!r}", self.loc)
            val = (val << rhs) if op == "<<" else (val >> rhs)
        return val

    def _parse_add(self):
        val = self._parse_mul()
        while self._peek()[0] == "OP" and self._peek()[1] in ("+", "-"):
            _, op = self._consume()
            rhs = self._parse_mul()
            val = (val + rhs) if op == "+" else (val - rhs)
        return val

    def _parse_mul(self):
        val = self._parse_unary()
        while self._peek()[0] == "OP" and self._peek()[1] in ("*", "/", "%"):
            _, op = self._consume()
            rhs = self._parse_unary()
            if op == "*":
                val *= rhs
            elif op == "/":
                if rhs == 0:
                    raise AsmError(f"Division by zero in expression {self.text!r}", self.loc)
                val = int(val // rhs)
            else:
                if rhs == 0:
                    raise AsmError(f"Modulo by zero in expression {self.text!r}", self.loc)
                val %= rhs
        return val

    def _parse_unary(self):
        kind, val = self._peek()
        if kind == "OP" and val in ("+", "-", "~"):
            self._consume()
            operand = self._parse_unary()
            if val == "+":
                return operand
            if val == "-":
                return -operand
            return ~operand
        return self._parse_primary()

    def _parse_primary(self):
        kind, val = self._peek()
        if kind == "NUM":
            self._consume()
            return val
        if kind == "OP" and val == "(":
            self._consume()
            inner = self._parse_bitor()
            self._consume("OP", ")")
            return inner
        if kind == "REL":
            self._consume()
            self._consume("OP", "(")
            inner = self._parse_bitor()
            self._consume("OP", ")")
            if val == "%hi":
                return (inner >> 10) & 0x3FFFFF
            if val == "%lo":
                return inner & 0x3FF
            if val == "%hh":
                return (inner >> 42) & 0x3FFFFF
            if val == "%hm":
                return (inner >> 32) & 0x3FF
            raise AsmError(f"Unknown relocation operator {val!r}", self.loc)
        if kind == "MASK":
            if not self.allow_masks or val not in MEMBAR_MASKS:
                raise AsmError(f"Unknown mask token {val!r}", self.loc)
            self._consume()
            return MEMBAR_MASKS[val]
        if kind == "LOCAL":
            self._consume()
            m = _LOCAL_REF_RE.match(val)
            num, direction = m.group(1), m.group(2)
            addrs = self.local_labels.get(num, [])
            if self.cur_pc is None:
                raise AsmError(f"Local label reference {val!r} not allowed here", self.loc)
            if direction == "f":
                for addr in addrs:
                    if addr > self.cur_pc:
                        return addr
                raise AsmError(f"Undefined forward local label {val!r}", self.loc)
            else:
                found = None
                for addr in addrs:
                    if addr <= self.cur_pc:
                        found = addr
                    else:
                        break
                if found is None:
                    raise AsmError(f"Undefined backward local label {val!r}", self.loc)
                return found
        if kind == "IDENT":
            self._consume()
            if val == "." and self.cur_pc is not None:
                return self.cur_pc
            if val not in self.syms:
                raise AsmError(f"Undefined symbol {val!r}", self.loc)
            return self.syms[val]
        raise AsmError(f"Unexpected {val!r} in expression {self.text!r}", self.loc)


def parse_imm(tok, syms, loc=None, local_labels=None, cur_pc=None, allow_masks=False):
    tok = tok.strip()
    if not tok:
        raise AsmError("Empty expression", loc)
    return ExprParser(tok, syms, loc=loc, local_labels=local_labels,
                      cur_pc=cur_pc, allow_masks=allow_masks).parse()


def check_signed(val, bits, kind, loc):
    lo = -(1 << (bits - 1))
    hi = (1 << (bits - 1)) - 1
    if not (lo <= val <= hi):
        raise AsmError(f"{kind} out of {bits}-bit signed range [{lo}, {hi}]: {val} ({val:#x})", loc)
    return val


def check_unsigned(val, bits, kind, loc):
    hi = (1 << bits) - 1
    if not (0 <= val <= hi):
        raise AsmError(f"{kind} out of {bits}-bit unsigned range [0, {hi:#x}]: {val} ({val:#x})", loc)
    return val


def check_branch_disp(target, ipc, bits, kind, loc):
    off = target - ipc
    if off & 3:
        raise AsmError(f"{kind} target 0x{target:x} is not 4-byte aligned (offset {off})", loc)
    disp = off >> 2
    check_signed(disp, bits, kind, loc)
    return disp


def parse_reg(tok, loc):
    if tok not in REGS:
        raise AsmError(f"Expected integer register, got {tok!r}", loc)
    return REGS[tok]


def parse_freg(tok, loc):
    if tok not in FREGS:
        raise AsmError(f"Expected FP register, got {tok!r}", loc)
    return FREGS[tok]


def parse_preg(tok, loc):
    if tok not in PREGS:
        raise AsmError(f"Expected privileged register, got {tok!r}", loc)
    return PREGS[tok]


def parse_asr(tok, loc):
    if tok not in ASRS:
        raise AsmError(f"Expected ancillary state register, got {tok!r}", loc)
    return ASRS[tok]


def require_args(args, expected, op, loc):
    if isinstance(expected, int):
        if len(args) != expected:
            raise AsmError(f"'{op}' expects {expected} operand(s), got {len(args)}", loc)
    else:
        if len(args) not in expected:
            opts = "/".join(str(x) for x in expected)
            raise AsmError(f"'{op}' expects {opts} operand(s), got {len(args)}", loc)


def enc_fmt3_i(op, rd, op3, rs1, rs2):
    return (op << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | rs2


def enc_fmt3_imm(op, rd, op3, rs1, simm13, loc=None):
    check_signed(simm13, 13, "simm13", loc)
    return (op << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (1 << 13) | (simm13 & 0x1FFF)


def parse_mem_arg(arg, syms, loc=None, local_labels=None, cur_pc=None):
    arg = arg.strip()
    if not (arg.startswith("[") and arg.endswith("]")):
        raise AsmError(f"Bad memory operand: {arg!r}", loc)
    inner = arg[1:-1].strip()
    if not inner:
        raise AsmError(f"Empty memory operand: {arg!r}", loc)
    m = re.match(r"^(%[a-zA-Z0-9]+)\s*(.*)$", inner)
    if not m or m.group(1) not in REGS:
        raise AsmError(f"Bad base register in memory operand: {arg!r}", loc)
    r1 = REGS[m.group(1)]
    tail = m.group(2).strip()
    if not tail:
        return r1, True, 0
    if tail[0] == "+":
        rhs = tail[1:].strip()
        if rhs in REGS:
            return r1, False, REGS[rhs]
        return r1, True, parse_imm(rhs, syms, loc=loc, local_labels=local_labels, cur_pc=cur_pc)
    if tail[0] == "-":
        return r1, True, parse_imm(tail, syms, loc=loc, local_labels=local_labels, cur_pc=cur_pc)
    raise AsmError(f"Bad offset in memory operand: {arg!r}", loc)


def strip_comment(raw):
    """Strip SPARC comments (! anywhere outside quotes; # only at start of line)."""
    in_str = False
    esc = False
    out = []
    seen_code = False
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
            seen_code = True
            out.append(ch)
        elif ch == "!":
            break
        elif ch == "#" and not seen_code:
            break
        else:
            if not ch.isspace():
                seen_code = True
            out.append(ch)
    return "".join(out).strip()


def split_operands(rest):
    """Split comma-separated operands outside brackets/parentheses/quotes."""
    if not rest:
        return []
    args = []
    cur = []
    depth_p = 0
    depth_b = 0
    in_str = False
    esc = False
    for ch in rest:
        if esc:
            cur.append(ch)
            esc = False
            continue
        if in_str:
            cur.append(ch)
            if ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
            cur.append(ch)
        elif ch == "(":
            depth_p += 1
            cur.append(ch)
        elif ch == ")":
            depth_p -= 1
            cur.append(ch)
        elif ch == "[":
            depth_b += 1
            cur.append(ch)
        elif ch == "]":
            depth_b -= 1
            cur.append(ch)
        elif ch == "," and depth_p == 0 and depth_b == 0:
            args.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    args.append("".join(cur).strip())
    return args


def _parse_branch_op(op, table, loc):
    """Parse mnemonic with optional ,a / ,pt / ,pn suffixes.

    Returns (base_name, annul, pred_explicit, pred_bit) or None if not in table.
    """
    parts = op.split(",")
    base = parts[0]
    if base not in table:
        return None
    annul = 0
    pred_explicit = False
    pred_bit = 1
    for mod in parts[1:]:
        if mod == "a":
            if annul:
                raise AsmError(f"Duplicate ',a' modifier in {op!r}", loc)
            annul = 1
        elif mod == "pt":
            if pred_explicit:
                raise AsmError(f"Duplicate prediction modifier in {op!r}", loc)
            pred_explicit = True
            pred_bit = 1
        elif mod == "pn":
            if pred_explicit:
                raise AsmError(f"Duplicate prediction modifier in {op!r}", loc)
            pred_explicit = True
            pred_bit = 0
        else:
            raise AsmError(f"Unknown branch modifier ',{mod}' in {op!r}", loc)
    return base, annul, pred_explicit, pred_bit


def expand_includes(lines, inc_dir=None, depth=0, filename="<input>", include_stack=None):
    if depth > 16:
        raise AsmError("Include nesting too deep (> 16)", f"{filename}:1")
    stack = set(include_stack) if include_stack is not None else set()
    result = []
    for lineno, raw in enumerate(lines, 1):
        loc = f"{filename}:{lineno}"
        line = strip_comment(raw)
        if line.lower().startswith(".include"):
            rest = line[8:].strip()
            if not rest:
                raise AsmError(".include requires a filename", loc)
            path = rest.strip('"')
            full = os.path.join(inc_dir, path) if (inc_dir and not os.path.isabs(path)) else path
            real = os.path.realpath(full)
            if real in stack:
                raise AsmError(f"Circular .include detected: {path!r}", loc)
            if not os.path.isfile(full):
                raise AsmError(f"Included file not found: {full!r}", loc)
            with open(full, "r") as f:
                sub = f.readlines()
            result.extend(expand_includes(
                sub, inc_dir=os.path.dirname(full), depth=depth + 1,
                filename=full, include_stack=stack | {real},
            ))
        else:
            result.append((loc, raw))
    return result


def _assemble_full(lines, base_addr, inc_dir=None, filename="<input>", defs=None):
    init_stack = set()
    if filename != "<input>" and os.path.exists(filename):
        init_stack.add(os.path.realpath(filename))
    expanded = expand_includes(lines, inc_dir=inc_dir, filename=filename, include_stack=init_stack)

    syms = dict(defs) if defs else {}
    defined_labels = set()
    local_labels = {}
    items = []
    pc = base_addr

    # ==================== Pass 1: Layout & Symbol Resolution ====================
    for loc, raw in expanded:
        line = strip_comment(raw)
        if not line:
            continue
        while True:
            m = _LABEL_RE.match(line)
            if not m:
                break
            lbl = m.group(1)
            if lbl.isdigit():
                local_labels.setdefault(lbl, []).append(pc)
            else:
                if lbl in defined_labels:
                    raise AsmError(f"Duplicate label {lbl!r} (previously at 0x{syms[lbl]:x})", loc)
                defined_labels.add(lbl)
                syms[lbl] = pc
            line = m.group(2).strip()
            if not line:
                break
        if not line:
            continue

        parts = line.split(None, 1)
        op = parts[0].lower()
        rest = parts[1].strip() if len(parts) > 1 else ""

        if op == ".org":
            if not rest:
                raise AsmError(".org requires an address", loc)
            new_pc = parse_imm(rest, syms, loc=loc, local_labels=local_labels, cur_pc=pc)
            if new_pc < base_addr:
                raise AsmError(f".org 0x{new_pc:x} is below base address 0x{base_addr:x}", loc)
            if new_pc < pc:
                raise AsmError(f".org 0x{new_pc:x} moves backwards/overlaps (current pc 0x{pc:x})", loc)
            pc = new_pc
            items.append(("org", pc, loc, line))
        elif op == ".align":
            if not rest:
                raise AsmError(".align requires an alignment", loc)
            al = parse_imm(rest, syms, loc=loc, local_labels=local_labels, cur_pc=pc)
            if al <= 0 or (al & (al - 1)) != 0:
                raise AsmError(f".align requires a positive power of 2, got {al}", loc)
            pc = (pc + al - 1) & ~(al - 1)
            items.append(("org", pc, loc, line))
        elif op == ".equ":
            eq_args = split_operands(rest)
            require_args(eq_args, 2, ".equ", loc)
            name, val_s = eq_args[0], eq_args[1]
            if name in defined_labels:
                raise AsmError(f".equ {name!r} conflicts with existing label", loc)
            syms[name] = parse_imm(val_s, syms, loc=loc, local_labels=local_labels, cur_pc=pc)
        elif op == ".space":
            if not rest:
                raise AsmError(".space requires a byte count", loc)
            n = parse_imm(rest, syms, loc=loc, local_labels=local_labels, cur_pc=pc)
            if n < 0:
                raise AsmError(f".space count cannot be negative: {n}", loc)
            items.append(("bytes", pc, b"\x00" * n, loc, line))
            pc += n
        elif op == ".word":
            vals = split_operands(rest)
            if not vals or any(v == "" for v in vals):
                raise AsmError(".word requires one or more expressions", loc)
            items.append(("word", pc, vals, loc, line))
            pc += 4 * len(vals)
        elif op == ".half":
            vals = split_operands(rest)
            if not vals or any(v == "" for v in vals):
                raise AsmError(".half requires one or more expressions", loc)
            items.append(("half", pc, vals, loc, line))
            pc += 2 * len(vals)
        elif op == ".xword":
            vals = split_operands(rest)
            if not vals or any(v == "" for v in vals):
                raise AsmError(".xword requires one or more expressions", loc)
            items.append(("xword", pc, vals, loc, line))
            pc += 8 * len(vals)
        elif op == ".byte":
            vals = split_operands(rest)
            if not vals or any(v == "" for v in vals):
                raise AsmError(".byte requires one or more expressions", loc)
            items.append(("byte", pc, vals, loc, line))
            pc += len(vals)
        elif op in (".asciz", ".ascii"):
            raw_s = rest.strip()
            if not (len(raw_s) >= 2 and raw_s.startswith('"') and raw_s.endswith('"')):
                raise AsmError(f"{op} requires a double-quoted string literal", loc)
            s = bytes(raw_s[1:-1], "utf-8").decode("unicode_escape").encode("latin1")
            if op == ".asciz":
                s += b"\x00"
            items.append(("bytes", pc, s, loc, line))
            pc += len(s)
        elif op == "set":
            if pc & 3:
                raise AsmError(f"Unaligned instruction 'set' at 0x{pc:x} (missing .align 4)", loc)
            items.append(("set", pc, rest, loc, line))
            pc += 8
        elif op == "setx":
            if pc & 3:
                raise AsmError(f"Unaligned instruction 'setx' at 0x{pc:x} (missing .align 4)", loc)
            items.append(("setx", pc, rest, loc, line))
            pc += 24
        else:
            if pc & 3:
                raise AsmError(f"Unaligned instruction '{op}' at 0x{pc:x} (missing .align 4)", loc)
            items.append(("insn", pc, op, rest, loc, line))
            pc += 4

    # ==================== Pass 2: Encoding & Validation ====================
    out = bytearray()
    listing = []
    cur_pc = base_addr

    for it in items:
        kind = it[0]
        if kind == "org":
            _, target, loc, src_line = it
            if target < cur_pc:
                raise AsmError(f".org 0x{target:x} overlaps previous output (cur_pc 0x{cur_pc:x})", loc)
            if target > cur_pc:
                out.extend(b"\x00" * (target - cur_pc))
            cur_pc = target
            listing.append((target, b"", src_line))
            continue

        ipc = it[1]
        if ipc < cur_pc:
            loc = it[-2]
            raise AsmError(f"Output overlap at 0x{ipc:x} (cur_pc 0x{cur_pc:x})", loc)
        if ipc > cur_pc:
            out.extend(b"\x00" * (ipc - cur_pc))
            cur_pc = ipc

        if kind == "word":
            _, _, vals, loc, src_line = it
            chunk = bytearray()
            for v in vals:
                iv = parse_imm(v, syms, loc=loc, local_labels=local_labels, cur_pc=cur_pc)
                if not (-0x80000000 <= iv <= 0xFFFFFFFF):
                    raise AsmError(f".word value out of 32-bit range: {iv} ({iv:#x})", loc)
                chunk.extend(struct.pack(">I", iv & 0xFFFFFFFF))
                cur_pc += 4
            out.extend(chunk)
            listing.append((ipc, bytes(chunk), src_line))
        elif kind == "half":
            _, _, vals, loc, src_line = it
            chunk = bytearray()
            for v in vals:
                iv = parse_imm(v, syms, loc=loc, local_labels=local_labels, cur_pc=cur_pc)
                if not (-0x8000 <= iv <= 0xFFFF):
                    raise AsmError(f".half value out of 16-bit range: {iv} ({iv:#x})", loc)
                chunk.extend(struct.pack(">H", iv & 0xFFFF))
                cur_pc += 2
            out.extend(chunk)
            listing.append((ipc, bytes(chunk), src_line))
        elif kind == "xword":
            _, _, vals, loc, src_line = it
            chunk = bytearray()
            for v in vals:
                iv = parse_imm(v, syms, loc=loc, local_labels=local_labels, cur_pc=cur_pc)
                if not (-(1 << 63) <= iv <= 0xFFFFFFFFFFFFFFFF):
                    raise AsmError(f".xword value out of 64-bit range: {iv} ({iv:#x})", loc)
                chunk.extend(struct.pack(">Q", iv & 0xFFFFFFFFFFFFFFFF))
                cur_pc += 8
            out.extend(chunk)
            listing.append((ipc, bytes(chunk), src_line))
        elif kind == "byte":
            _, _, vals, loc, src_line = it
            chunk = bytearray()
            for v in vals:
                iv = parse_imm(v, syms, loc=loc, local_labels=local_labels, cur_pc=cur_pc)
                if not (-128 <= iv <= 0xFF):
                    raise AsmError(f".byte value out of 8-bit range: {iv} ({iv:#x})", loc)
                chunk.append(iv & 0xFF)
                cur_pc += 1
            out.extend(chunk)
            listing.append((ipc, bytes(chunk), src_line))
        elif kind == "bytes":
            _, _, data_b, loc, src_line = it
            out.extend(data_b)
            cur_pc += len(data_b)
            listing.append((ipc, data_b, src_line))
        elif kind == "set":
            _, _, rest, loc, src_line = it
            s_args = split_operands(rest)
            require_args(s_args, 2, "set", loc)
            raw_val = parse_imm(s_args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
            if not (-0x80000000 <= raw_val <= 0xFFFFFFFF):
                raise AsmError(
                    f"'set' value out of 32-bit range [-0x80000000, 0xFFFFFFFF]: {raw_val:#x} (use 'setx' for 64-bit)",
                    loc,
                )
            val = raw_val & 0xFFFFFFFF
            rd = parse_reg(s_args[1], loc)
            w0 = (0 << 30) | (rd << 25) | (4 << 22) | ((val >> 10) & 0x3FFFFF)
            w1 = enc_fmt3_imm(2, rd, 0x02, rd, val & 0x3FF, loc=loc)
            chunk = struct.pack(">II", w0, w1)
            out.extend(chunk)
            cur_pc += 8
            listing.append((ipc, chunk, src_line))
        elif kind == "setx":
            _, _, rest, loc, src_line = it
            s_args = split_operands(rest)
            require_args(s_args, 3, "setx", loc)
            raw_val = parse_imm(s_args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
            if not (-(1 << 63) <= raw_val <= 0xFFFFFFFFFFFFFFFF):
                raise AsmError(f"'setx' value out of 64-bit range: {raw_val:#x}", loc)
            val = raw_val & 0xFFFFFFFFFFFFFFFF
            rtmp = parse_reg(s_args[1], loc)
            rd = parse_reg(s_args[2], loc)
            if rtmp == 0 or rtmp == rd:
                raise AsmError("'setx' tmp register must be non-zero and distinct from destination", loc)
            hh = (val >> 42) & 0x3FFFFF
            hm = (val >> 32) & 0x3FF
            hi = (val >> 10) & 0x3FFFFF
            lo = val & 0x3FF
            words = [
                (0 << 30) | (rtmp << 25) | (4 << 22) | hh,               # sethi %hh(val), rtmp
                enc_fmt3_imm(2, rtmp, 0x02, rtmp, hm, loc=loc),          # or rtmp, %hm(val), rtmp
                enc_fmt3_imm(2, rtmp, 0x25, rtmp, 32, loc=loc) | (1 << 12),  # sllx rtmp, 32, rtmp
                (0 << 30) | (rd << 25) | (4 << 22) | hi,                 # sethi %hi(val), rd
                enc_fmt3_imm(2, rd, 0x02, rd, lo, loc=loc),              # or rd, %lo(val), rd
                enc_fmt3_i(2, rd, 0x02, rd, rtmp),                       # or rd, rtmp, rd
            ]
            chunk = struct.pack(">6I", *words)
            out.extend(chunk)
            cur_pc += 24
            listing.append((ipc, chunk, src_line))
        elif kind == "insn":
            _, _, op, rest, loc, src_line = it
            args = split_operands(rest) if rest else []
            word = 0

            if op == "nop":
                require_args(args, 0, op, loc)
                word = 0x01000000
            elif op == "ret":
                require_args(args, 0, op, loc)
                word = enc_fmt3_imm(2, 0, 0x38, 31, 8, loc=loc)
            elif op == "retl":
                require_args(args, 0, op, loc)
                word = enc_fmt3_imm(2, 0, 0x38, 15, 8, loc=loc)
            elif op == "stbar":
                require_args(args, 0, op, loc)
                word = enc_fmt3_i(2, 0, 0x28, 15, 0)
            elif op == "membar":
                require_args(args, 1, op, loc)
                mask = parse_imm(args[0], syms, loc=loc, local_labels=local_labels,
                                 cur_pc=ipc, allow_masks=True)
                check_unsigned(mask, 7, "membar mask", loc)
                word = (2 << 30) | (0 << 25) | (0x28 << 19) | (15 << 14) | (1 << 13) | mask
            elif op == "sethi":
                require_args(args, 2, op, loc)
                imm22 = check_unsigned(
                    parse_imm(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc),
                    22, "sethi imm22", loc,
                )
                word = (0 << 30) | (parse_reg(args[1], loc) << 25) | (4 << 22) | imm22
            elif op == "call":
                require_args(args, 1, op, loc)
                target = parse_imm(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                disp30 = check_branch_disp(target, ipc, 30, "call disp30", loc)
                word = (1 << 30) | (disp30 & 0x3FFFFFFF)
            elif op == "clr":
                require_args(args, 1, op, loc)
                word = enc_fmt3_i(2, parse_reg(args[0], loc), 0x02, 0, 0)
            elif op == "mov":
                require_args(args, 2, op, loc)
                rd = parse_reg(args[1], loc)
                if args[0] in REGS:
                    word = enc_fmt3_i(2, rd, 0x02, 0, REGS[args[0]])
                else:
                    imm = parse_imm(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                    word = enc_fmt3_imm(2, rd, 0x02, 0, imm, loc=loc)
            elif op == "cmp":
                require_args(args, 2, op, loc)
                rs1 = parse_reg(args[0], loc)
                if args[1] in REGS:
                    word = enc_fmt3_i(2, 0, 0x14, rs1, REGS[args[1]])
                else:
                    imm = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                    word = enc_fmt3_imm(2, 0, 0x14, rs1, imm, loc=loc)
            elif op in ALU_OP3:
                op3 = ALU_OP3[op]
                if op == "popc":
                    require_args(args, 2, op, loc)
                    rd = parse_reg(args[1], loc)
                    if args[0] in REGS:
                        word = enc_fmt3_i(2, rd, op3, 0, REGS[args[0]])
                    else:
                        imm = parse_imm(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                        word = enc_fmt3_imm(2, rd, op3, 0, imm, loc=loc)
                elif op in SHIFT32_OPS or op in SHIFT64_OPS:
                    require_args(args, 3, op, loc)
                    rs1 = parse_reg(args[0], loc)
                    rd = parse_reg(args[2], loc)
                    xbit = (1 << 12) if op in SHIFT64_OPS else 0
                    if args[1] in REGS:
                        word = enc_fmt3_i(2, rd, op3, rs1, REGS[args[1]]) | xbit
                    else:
                        shcnt = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                        if op in SHIFT32_OPS:
                            check_unsigned(shcnt, 5, f"{op} shift count", loc)
                        else:
                            check_unsigned(shcnt, 6, f"{op} shift count", loc)
                        word = (2 << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (1 << 13) | xbit | shcnt
                else:
                    require_args(args, 3, op, loc)
                    rs1 = parse_reg(args[0], loc)
                    rd = parse_reg(args[2], loc)
                    if args[1] in REGS:
                        word = enc_fmt3_i(2, rd, op3, rs1, REGS[args[1]])
                    else:
                        imm = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                        word = enc_fmt3_imm(2, rd, op3, rs1, imm, loc=loc)
            elif op in ("save", "restore"):
                op3 = 0x3C if op == "save" else 0x3D
                require_args(args, (0, 3), op, loc)
                if not args:
                    word = enc_fmt3_i(2, 0, op3, 0, 0)
                else:
                    rs1 = parse_reg(args[0], loc)
                    rd = parse_reg(args[2], loc)
                    if args[1] in REGS:
                        word = enc_fmt3_i(2, rd, op3, rs1, REGS[args[1]])
                    else:
                        imm = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                        word = enc_fmt3_imm(2, rd, op3, rs1, imm, loc=loc)
            elif op in ("saved", "restored"):
                require_args(args, 0, op, loc)
                word = enc_fmt3_i(2, 0 if op == "saved" else 1, 0x31, 0, 0)
            elif op in ("done", "retry"):
                require_args(args, 0, op, loc)
                word = enc_fmt3_i(2, 0 if op == "done" else 1, 0x3E, 0, 0)
            elif op == "flushw":
                require_args(args, 0, op, loc)
                word = enc_fmt3_i(2, 0, 0x2B, 0, 0)
            elif op == "jmpl":
                require_args(args, 2, op, loc)
                rs1, is_i, op2 = parse_mem_arg(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                rd = parse_reg(args[1], loc)
                word = enc_fmt3_imm(2, rd, 0x38, rs1, op2, loc=loc) if is_i else enc_fmt3_i(2, rd, 0x38, rs1, op2)
            elif op == "flush":
                require_args(args, 1, op, loc)
                rs1, is_i, op2 = parse_mem_arg(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                word = enc_fmt3_imm(2, 0, 0x3B, rs1, op2, loc=loc) if is_i else enc_fmt3_i(2, 0, 0x3B, rs1, op2)
            elif op == "rdpr":
                require_args(args, 2, op, loc)
                word = enc_fmt3_i(2, parse_reg(args[1], loc), 0x2A, parse_preg(args[0], loc), 0)
            elif op == "wrpr":
                require_args(args, 3, op, loc)
                rs1 = parse_reg(args[0], loc)
                rd = parse_preg(args[2], loc)
                if args[1] in REGS:
                    word = enc_fmt3_i(2, rd, 0x32, rs1, REGS[args[1]])
                else:
                    imm = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                    word = enc_fmt3_imm(2, rd, 0x32, rs1, imm, loc=loc)
            elif op == "hcall":
                require_args(args, 1, op, loc)
                imm = check_unsigned(
                    parse_imm(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc),
                    12, "hcall immediate", loc,
                )
                word = enc_fmt3_imm(2, 0, 0x37, 0, imm, loc=loc)
            elif op == "wr":
                require_args(args, 3, op, loc)
                rs1 = parse_reg(args[0], loc)
                rd = parse_asr(args[2], loc)
                if args[1] in REGS:
                    word = enc_fmt3_i(2, rd, 0x30, rs1, REGS[args[1]])
                else:
                    imm = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                    word = enc_fmt3_imm(2, rd, 0x30, rs1, imm, loc=loc)
            elif op == "rd":
                require_args(args, 2, op, loc)
                word = enc_fmt3_i(2, parse_reg(args[1], loc), 0x28, parse_asr(args[0], loc), 0)
            elif op in MOVCC_COND:
                # [SPARCV9 §A.35] movcc %icc|%xcc|%fccN, rs2_or_simm11, rd
                require_args(args, 3, op, loc)
                cc_key = args[0].lower()
                if cc_key not in MOVCC_CC:
                    raise AsmError(f"Expected condition code (%icc/%xcc/%fcc0..3), got {args[0]!r}", loc)
                cc2, cc1, cc0 = MOVCC_CC[cc_key]
                cond = MOVCC_COND[op]
                rd = parse_reg(args[2], loc)
                if args[1] in REGS:
                    word = ((2 << 30) | (rd << 25) | (0x2C << 19) | (cc2 << 18) |
                            (cond << 14) | (0 << 13) | (cc1 << 12) | (cc0 << 11) | REGS[args[1]])
                else:
                    simm11 = check_signed(
                        parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc),
                        11, "movcc simm11", loc,
                    )
                    word = ((2 << 30) | (rd << 25) | (0x2C << 19) | (cc2 << 18) |
                            (cond << 14) | (1 << 13) | (cc1 << 12) | (cc0 << 11) | (simm11 & 0x7FF))
            elif op in MOVR_COND:
                # [SPARCV9 §A.36] movr rs1, rs2_or_simm10, rd
                require_args(args, 3, op, loc)
                rcond = MOVR_COND[op]
                rs1 = parse_reg(args[0], loc)
                rd = parse_reg(args[2], loc)
                if args[1] in REGS:
                    word = ((2 << 30) | (rd << 25) | (0x2F << 19) | (rs1 << 14) |
                            (0 << 13) | (rcond << 10) | REGS[args[1]])
                else:
                    simm10 = check_signed(
                        parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc),
                        10, "movr simm10", loc,
                    )
                    word = ((2 << 30) | (rd << 25) | (0x2F << 19) | (rs1 << 14) |
                            (1 << 13) | (rcond << 10) | (simm10 & 0x3FF))
            elif op in FP_OP1:
                require_args(args, (2, 3), op, loc)
                opf = FP_OP1[op]
                if len(args) == 2:
                    rs1, rs2, rd = 0, parse_freg(args[0], loc), parse_freg(args[1], loc)
                else:
                    rs1, rs2, rd = parse_freg(args[0], loc), parse_freg(args[1], loc), parse_freg(args[2], loc)
                word = (2 << 30) | (rd << 25) | (0x34 << 19) | (rs1 << 14) | (opf << 5) | rs2
            elif op in ("fcmps", "fcmpd"):
                require_args(args, 2, op, loc)
                opf = 0x051 if op == "fcmps" else 0x052
                word = ((2 << 30) | (0 << 25) | (0x35 << 19) |
                        (parse_freg(args[0], loc) << 14) | (opf << 5) | parse_freg(args[1], loc))
            elif op in VIS_OP:
                opf = VIS_OP[op]
                if op in ("fzero", "fzeros", "fone", "fones"):
                    require_args(args, 1, op, loc)
                    rs1, rs2, rd = 0, 0, parse_freg(args[0], loc)
                elif op in ("alignaddr", "alignaddrl"):
                    require_args(args, 3, op, loc)
                    rs1, rs2, rd = parse_reg(args[0], loc), parse_reg(args[1], loc), parse_reg(args[2], loc)
                else:
                    require_args(args, 3, op, loc)
                    rs1, rs2, rd = parse_freg(args[0], loc), parse_freg(args[1], loc), parse_freg(args[2], loc)
                word = (2 << 30) | (rd << 25) | (0x36 << 19) | (rs1 << 14) | (opf << 5) | rs2
            elif op in CAS_OP3:
                # [SPARCV9 §A.9] cas/casx [rs1], rs2, rd  |  casa/casxa [rs1] asi|%asi, rs2, rd
                require_args(args, 3, op, loc)
                op3, is_synthetic = CAS_OP3[op]
                m_arg = args[0]
                rs2 = parse_reg(args[1], loc)
                rd = parse_reg(args[2], loc)
                asi_str = None
                if "]" in m_arg and not m_arg.endswith("]"):
                    m_part, asi_str = m_arg.split("]", 1)
                    m_arg = m_part.strip() + "]"
                    asi_str = asi_str.strip()
                rs1, is_i, op2 = parse_mem_arg(m_arg, syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                if not is_i or op2 != 0:
                    raise AsmError(f"'{op}' allows only [rs1] with no offset", loc)
                if is_synthetic:
                    if asi_str is not None:
                        raise AsmError(f"'{op}' does not take an explicit ASI (use '{op}a')", loc)
                    word = (3 << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (0x80 << 5) | rs2
                else:
                    if asi_str is None:
                        raise AsmError(f"'{op}' requires an ASI operand ([rs1] asi or [rs1] %asi)", loc)
                    if asi_str.lower() == "%asi":
                        word = (3 << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (1 << 13) | rs2
                    else:
                        asi = check_unsigned(
                            parse_imm(asi_str, syms, loc=loc, local_labels=local_labels, cur_pc=ipc),
                            8, "ASI", loc,
                        )
                        word = (3 << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (asi << 5) | rs2
            elif op in MEM_OP3:
                require_args(args, 2, op, loc)
                op3 = MEM_OP3[op]
                is_st = op.startswith("st")
                m_arg = args[1] if is_st else args[0]
                r_arg = args[0] if is_st else args[1]
                asi_str = None
                if "]" in m_arg and not m_arg.endswith("]"):
                    m_part, asi_str = m_arg.split("]", 1)
                    m_arg = m_part.strip() + "]"
                    asi_str = asi_str.strip()
                rs1, is_i, op2 = parse_mem_arg(m_arg, syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                if r_arg in FREGS:
                    rd = FREGS[r_arg]
                elif r_arg in REGS:
                    rd = REGS[r_arg]
                else:
                    raise AsmError(f"Expected register, got {r_arg!r}", loc)
                if asi_str is not None:
                    if asi_str.lower() == "%asi":
                        if is_i:
                            word = enc_fmt3_imm(3, rd, op3, rs1, op2, loc=loc)
                        else:
                            raise AsmError(f"Register offset with %asi is invalid in '{op}'", loc)
                    else:
                        if is_i and op2 != 0:
                            raise AsmError(f"Immediate offset {op2} not allowed with immediate ASI in '{op}'", loc)
                        asi = check_unsigned(
                            parse_imm(asi_str, syms, loc=loc, local_labels=local_labels, cur_pc=ipc),
                            8, "ASI", loc,
                        )
                        rs2 = 0 if is_i else op2
                        word = (3 << 30) | (rd << 25) | (op3 << 19) | (rs1 << 14) | (asi << 5) | rs2
                elif is_i:
                    word = enc_fmt3_imm(3, rd, op3, rs1, op2, loc=loc)
                else:
                    word = enc_fmt3_i(3, rd, op3, rs1, op2)
            else:
                br_info = _parse_branch_op(op, BR_COND, loc)
                if br_info is not None:
                    bname, annul, pred_explicit, pred_bit = br_info
                    cond = BR_COND[bname]
                    if len(args) == 2 and args[0] in ("%xcc", "%icc"):
                        cc1 = 1 if args[0] == "%xcc" else 0
                        target = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                        disp19 = check_branch_disp(target, ipc, 19, "BPcc disp19", loc)
                        word = ((0 << 30) | (annul << 29) | (cond << 25) | (1 << 22) |
                                (cc1 << 21) | (pred_bit << 19) | (disp19 & 0x7FFFF))
                    elif len(args) == 1:
                        if pred_explicit:
                            raise AsmError(f"Prediction modifier requires %icc/%xcc in {op!r}", loc)
                        target = parse_imm(args[0], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                        disp22 = check_branch_disp(target, ipc, 22, "Bicc disp22", loc)
                        word = (0 << 30) | (annul << 29) | (cond << 25) | (2 << 22) | (disp22 & 0x3FFFFF)
                    else:
                        raise AsmError(f"Bad operands for branch '{op}': {rest!r}", loc)
                else:
                    bpr_info = _parse_branch_op(op, BPR_COND, loc)
                    if bpr_info is not None:
                        bname, annul, _pred_explicit, pred_bit = bpr_info
                        require_args(args, 2, op, loc)
                        rcond = BPR_COND[bname]
                        rs1 = parse_reg(args[0], loc)
                        target = parse_imm(args[1], syms, loc=loc, local_labels=local_labels, cur_pc=ipc)
                        disp16 = check_branch_disp(target, ipc, 16, "BPr disp16", loc)
                        d16hi = (disp16 >> 14) & 3
                        d16lo = disp16 & 0x3FFF
                        word = ((0 << 30) | (annul << 29) | (rcond << 25) | (3 << 22) |
                                (d16hi << 20) | (pred_bit << 19) | (rs1 << 14) | d16lo)
                    else:
                        raise AsmError(f"Unknown opcode '{op}' at 0x{ipc:x}", loc)

            chunk = struct.pack(">I", word & 0xFFFFFFFF)
            out.extend(chunk)
            cur_pc += 4
            listing.append((ipc, chunk, src_line))

    return bytes(out), syms, listing


def assemble(lines, base_addr, inc_dir=None, filename="<input>", defs=None):
    data, _, _ = _assemble_full(lines, base_addr, inc_dir=inc_dir, filename=filename, defs=defs)
    return data


def _parse_defs(def_list):
    defs = {}
    for item in def_list or []:
        if "=" in item:
            k, v = item.split("=", 1)
            defs[k.strip()] = int(v.strip(), 0)
        else:
            defs[item.strip()] = 1
    return defs


def main():
    ap = argparse.ArgumentParser(description="Clean-room two-pass SPARC v9 big-endian assembler")
    ap.add_argument("input")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--base", default="0x1FFF0000000")
    ap.add_argument("--listing", default=None, help="Write address/hex/source listing to PATH")
    ap.add_argument("--symmap", default=None, help="Write sorted symbol map to PATH")
    ap.add_argument("--def", dest="defs", action="append", default=[],
                    metavar="NAME=VAL", help="Predefine symbol constant (repeatable)")
    args = ap.parse_args()

    try:
        defs = _parse_defs(args.defs)
        in_path = os.path.abspath(args.input)
        with open(in_path, "r") as f:
            lines = f.readlines()
        data, syms, listing = _assemble_full(
            lines, int(args.base, 0),
            inc_dir=os.path.dirname(in_path),
            filename=in_path,
            defs=defs,
        )
    except (AsmError, ValueError, OSError) as exc:
        print(f"sparc_asm: error: {exc}", file=sys.stderr)
        return 1

    with open(args.output, "wb") as f:
        f.write(data)

    if args.listing:
        with open(args.listing, "w") as lf:
            for addr, chunk, src in listing:
                hx = chunk.hex() if len(chunk) <= 16 else (chunk[:16].hex() + "...")
                lf.write(f"0x{addr:011x}: {hx:<35s}  {src}\n")

    if args.symmap:
        with open(args.symmap, "w") as sf:
            for name, addr in sorted(syms.items(), key=lambda kv: (kv[1], kv[0])):
                sf.write(f"0x{addr:016x} {name}\n")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
