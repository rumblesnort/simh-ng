#!/usr/bin/env python3
# mips_asm.py: Clean-room two-pass MIPS-III assembler (LE / BE)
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

from __future__ import annotations

import argparse
import os
import re
import struct
import sys
from typing import Dict, List, NamedTuple, Optional, Tuple


class AsmError(Exception):
    def __init__(self, msg: str, loc: str = ""):
        super().__init__(f"{loc}: {msg}" if loc else msg)
        self.msg = msg
        self.loc = loc


class SourceLine(NamedTuple):
    loc: str
    text: str
    raw: str


GPR_MAP: Dict[str, int] = {
    "zero": 0, "at": 1, "v0": 2, "v1": 3,
    "a0": 4, "a1": 5, "a2": 6, "a3": 7,
    "t0": 8, "t1": 9, "t2": 10, "t3": 11, "t4": 12, "t5": 13, "t6": 14, "t7": 15,
    "s0": 16, "s1": 17, "s2": 18, "s3": 19, "s4": 20, "s5": 21, "s6": 22, "s7": 23,
    "t8": 24, "t9": 25, "k0": 26, "k1": 27, "gp": 28, "sp": 29, "fp": 30, "s8": 30, "ra": 31,
}
for _i in range(32):
    GPR_MAP[str(_i)] = _i

CP0_MAP: Dict[str, int] = {
    "index": 0, "random": 1, "entrylo0": 2, "entrylo1": 3,
    "context": 4, "pagemask": 5, "wired": 6, "badvaddr": 8,
    "count": 9, "entryhi": 10, "compare": 11, "status": 12,
    "cause": 13, "epc": 14, "prid": 15, "config": 16,
    "lladdr": 17, "watchlo": 18, "watchhi": 19, "xcontext": 20, "framemask": 21,
    "ecc": 26, "cacheerr": 27, "taglo": 28, "taghi": 29, "errorepc": 30,
}


def strip_comment(line: str) -> str:
    """Strip '#' or '//' comments outside double/single quoted string literals."""
    in_dq = False
    in_sq = False
    esc = False
    i = 0
    n = len(line)
    while i < n:
        ch = line[i]
        if esc:
            esc = False
            i += 1
            continue
        if ch == "\\" and (in_dq or in_sq):
            esc = True
            i += 1
            continue
        if ch == '"' and not in_sq:
            in_dq = not in_dq
        elif ch == "'" and not in_dq:
            in_sq = not in_sq
        elif not in_dq and not in_sq:
            if ch == "#" or (ch == "/" and i + 1 < n and line[i + 1] == "/"):
                return line[:i]
        i += 1
    return line


def split_args(s: str) -> List[str]:
    """Split comma-separated arguments respecting quotes, escapes, and parens."""
    if not s.strip():
        return []
    out: List[str] = []
    cur: List[str] = []
    depth = 0
    in_dq = False
    in_sq = False
    esc = False
    for ch in s:
        if esc:
            cur.append(ch)
            esc = False
            continue
        if ch == "\\" and (in_dq or in_sq):
            cur.append(ch)
            esc = True
            continue
        if ch == '"' and not in_sq:
            in_dq = not in_dq
        elif ch == "'" and not in_dq:
            in_sq = not in_sq
        elif not in_dq and not in_sq:
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth = max(0, depth - 1)
            elif ch == "," and depth == 0:
                out.append("".join(cur).strip())
                cur = []
                continue
        cur.append(ch)
    tail = "".join(cur).strip()
    if tail or out:
        out.append(tail)
    return out


def parse_c_string(token: str, loc: str) -> bytes:
    """Decode a quoted C-style ASCII string literal."""
    token = token.strip()
    if len(token) < 2 or token[0] != '"' or token[-1] != '"':
        raise AsmError(f"Expected quoted string literal, got {token!r}", loc)
    inner = token[1:-1]
    res = bytearray()
    i = 0
    n = len(inner)
    esc_map = {
        "a": 7, "b": 8, "f": 12, "n": 10, "r": 13, "t": 9, "v": 11,
        "\\": 92, '"': 34, "'": 39,
    }
    while i < n:
        ch = inner[i]
        if ch == "\\":
            i += 1
            if i >= n:
                raise AsmError("Trailing backslash in string literal", loc)
            c = inner[i]
            if c in esc_map:
                res.append(esc_map[c])
                i += 1
            elif c == "x":
                if i + 2 >= n:
                    raise AsmError("Invalid \\x escape in string literal", loc)
                try:
                    res.append(int(inner[i + 1 : i + 3], 16))
                except ValueError as exc:
                    raise AsmError("Invalid \\x hex escape in string literal", loc) from exc
                i += 3
            elif "0" <= c <= "7":
                j = i
                while j < n and j < i + 3 and "0" <= inner[j] <= "7":
                    j += 1
                res.append(int(inner[i:j], 8) & 0xFF)
                i = j
            else:
                # Preserve unknown escape sequence as literal backslash + char (matches Python unicode_escape)
                res.append(ord("\\"))
                res.append(ord(c))
                i += 1
        else:
            b = ord(ch)
            if b > 0xFF:
                raise AsmError(f"Non-latin1 character in string literal: {ch!r}", loc)
            res.append(b)
            i += 1
    return bytes(res)


_TOK_RE = re.compile(
    r"""
    \s*(?:
        (?P<reloc>%hi|%lo)\b
      | (?P<hex>0[xX][0-9a-fA-F_]+)
      | (?P<bin>0[bB][01_]+)
      | (?P<dec>[0-9]+)
      | (?P<char>'(?:\\.|[^\\'])')
      | (?P<sh><<|>>)
      | (?P<id>[A-Za-z_.$][A-Za-z0-9_.$]*)
      | (?P<op>[+\-*/%&|^~()])
    )
    """,
    re.VERBOSE,
)

_LOC_REF_RE = re.compile(r"([0-9]+)([fbFB])\b")


class ExprParser:
    """Safe recursive-descent integer expression evaluator (zero Python eval)."""

    def __init__(
        self,
        syms: Dict[str, int],
        dot: int,
        local_fwd: Optional[Dict[int, int]] = None,
        local_bwd: Optional[Dict[int, int]] = None,
        allow_unresolved: bool = False,
        loc: str = "",
    ):
        self.syms = syms
        self.dot = dot
        self.local_fwd = local_fwd or {}
        self.local_bwd = local_bwd or {}
        self.allow_unresolved = allow_unresolved
        self.loc = loc
        self.unresolved = False
        self.tokens: List[Tuple[str, str]] = []
        self.pos = 0

    def eval(self, text: str) -> int:
        self.tokens = []
        self.pos = 0
        self.unresolved = False
        s = text.strip()
        if not s:
            raise AsmError("Empty expression", self.loc)
        idx = 0
        n = len(s)
        while idx < n:
            if s[idx].isspace():
                idx += 1
                continue
            m_loc = _LOC_REF_RE.match(s, idx)
            if m_loc:
                self.tokens.append(("loc", m_loc.group(0)))
                idx = m_loc.end()
                continue
            m = _TOK_RE.match(s, idx)
            if not m or m.lastgroup is None:
                raise AsmError(f"Unexpected character in expression near {s[idx:]!r}", self.loc)
            kind = m.lastgroup
            val = m.group(kind)
            self.tokens.append((kind, val))
            idx = m.end()
        v = self._or()
        if self.pos != len(self.tokens):
            raise AsmError(f"Trailing tokens in expression {text!r}", self.loc)
        return v

    def _peek(self) -> Optional[Tuple[str, str]]:
        return self.tokens[self.pos] if self.pos < len(self.tokens) else None

    def _next(self) -> Tuple[str, str]:
        if self.pos >= len(self.tokens):
            raise AsmError("Unexpected end of expression", self.loc)
        t = self.tokens[self.pos]
        self.pos += 1
        return t

    def _or(self) -> int:
        v = self._xor()
        while (t := self._peek()) is not None and t == ("op", "|"):
            self._next()
            v = v | self._xor()
        return v

    def _xor(self) -> int:
        v = self._and()
        while (t := self._peek()) is not None and t == ("op", "^"):
            self._next()
            v = v ^ self._and()
        return v

    def _and(self) -> int:
        v = self._shift()
        while (t := self._peek()) is not None and t == ("op", "&"):
            self._next()
            v = v & self._shift()
        return v

    def _shift(self) -> int:
        v = self._add()
        while (t := self._peek()) is not None and t[0] == "sh":
            op = self._next()[1]
            r = self._add()
            if r < 0:
                if self.allow_unresolved:
                    return 0
                raise AsmError(f"Negative shift count {r} in expression", self.loc)
            v = (v << r) if op == "<<" else (v >> r)
        return v

    def _add(self) -> int:
        v = self._mul()
        while (t := self._peek()) is not None and t[0] == "op" and t[1] in ("+", "-"):
            op = self._next()[1]
            r = self._mul()
            v = (v + r) if op == "+" else (v - r)
        return v

    def _mul(self) -> int:
        v = self._unary()
        while (t := self._peek()) is not None and t[0] == "op" and t[1] in ("*", "/", "%"):
            op = self._next()[1]
            r = self._unary()
            if op == "*":
                v = v * r
            elif op == "/":
                if r == 0:
                    if self.allow_unresolved:
                        return 0
                    raise AsmError("Division by zero in expression", self.loc)
                v = v // r
            else:
                if r == 0:
                    if self.allow_unresolved:
                        return 0
                    raise AsmError("Modulo by zero in expression", self.loc)
                v = v % r
        return v

    def _unary(self) -> int:
        t = self._peek()
        if t is None:
            raise AsmError("Unexpected end of expression", self.loc)
        if t == ("op", "-"):
            self._next()
            return -self._unary()
        if t == ("op", "+"):
            self._next()
            return self._unary()
        if t == ("op", "~"):
            self._next()
            return ~self._unary()
        return self._atom()

    def _atom(self) -> int:
        kind, val = self._next()
        if kind == "op" and val == "(":
            v = self._or()
            cl = self._peek()
            if cl != ("op", ")"):
                raise AsmError("Missing closing ')' in expression", self.loc)
            self._next()
            return v
        if kind == "reloc":
            opn = self._peek()
            if opn != ("op", "("):
                raise AsmError(f"Expected '(' after {val}", self.loc)
            self._next()
            v = self._or()
            cl = self._peek()
            if cl != ("op", ")"):
                raise AsmError(f"Missing closing ')' for {val}(...)", self.loc)
            self._next()
            if val == "%hi":
                return ((v + 0x8000) >> 16) & 0xFFFF
            # %lo(v): signed 16-bit relocation matching MIPS R_MIPS_LO16
            lo = v & 0xFFFF
            return lo - 0x10000 if (lo & 0x8000) else lo
        if kind == "hex":
            return int(val.replace("_", ""), 16)
        if kind == "bin":
            return int(val.replace("_", ""), 2)
        if kind == "dec":
            return int(val, 10)
        if kind == "char":
            inner = val[1:-1]
            if inner.startswith("\\"):
                esc = {"n": 10, "r": 13, "t": 9, "\\": 92, "'": 39, '"': 34, "0": 0}
                return esc.get(inner[1], ord(inner[1]))
            return ord(inner)
        if kind == "loc":
            num = int(val[:-1], 10)
            direction = val[-1].lower()
            table = self.local_fwd if direction == "f" else self.local_bwd
            if num in table:
                return table[num]
            if self.allow_unresolved:
                self.unresolved = True
                return 0
            raise AsmError(f"Undefined numeric local label {val!r}", self.loc)
        if kind == "id":
            if val == ".":
                return self.dot
            if val in self.syms:
                return self.syms[val]
            if self.allow_unresolved:
                self.unresolved = True
                return 0
            raise AsmError(f"Undefined symbol {val!r}", self.loc)
        raise AsmError(f"Unexpected token {val!r} in expression", self.loc)


def eval_expr(
    expr: str,
    syms: Dict[str, int],
    dot: int = 0,
    local_fwd: Optional[Dict[int, int]] = None,
    local_bwd: Optional[Dict[int, int]] = None,
    allow_unresolved: bool = False,
    loc: str = "",
) -> Tuple[int, bool]:
    p = ExprParser(syms, dot, local_fwd, local_bwd, allow_unresolved=allow_unresolved, loc=loc)
    v = p.eval(expr)
    return v, p.unresolved


def need_args(op: str, args: List[str], expected: int, loc: str) -> None:
    if len(args) != expected:
        raise AsmError(f"'{op}' expects {expected} operand(s), got {len(args)}: {args}", loc)


def need_args_range(op: str, args: List[str], lo: int, hi: int, loc: str) -> None:
    if not (lo <= len(args) <= hi):
        raise AsmError(f"'{op}' expects {lo}..{hi} operand(s), got {len(args)}: {args}", loc)


def parse_reg(tok: str, loc: str = "") -> int:
    t = tok.strip().lower()
    if t.startswith("$"):
        t = t[1:]
    if t in GPR_MAP:
        return GPR_MAP[t]
    raise AsmError(f"Unknown GPR: {tok!r}", loc)


def parse_freg(tok: str, loc: str = "") -> int:
    t = tok.strip().lower()
    if t.startswith("$f"):
        s = t[2:]
    elif t.startswith("$"):
        s = t[1:]
    else:
        raise AsmError(f"Unknown FPR: {tok!r}", loc)
    try:
        r = int(s, 10)
    except ValueError as exc:
        raise AsmError(f"Unknown FPR: {tok!r}", loc) from exc
    if not (0 <= r <= 31):
        raise AsmError(f"FPR out of range (0..31): {tok!r}", loc)
    return r


def parse_cp0(tok: str, loc: str = "") -> int:
    t = tok.strip().lower()
    if t.startswith("$"):
        t = t[1:]
    if t in CP0_MAP:
        return CP0_MAP[t]
    try:
        r = int(t, 0)
    except ValueError as exc:
        raise AsmError(f"Unknown CP0 register: {tok!r}", loc) from exc
    if not (0 <= r <= 31):
        raise AsmError(f"CP0 register out of range (0..31): {tok!r}", loc)
    return r


def parse_mem_op(
    tok: str,
    syms: Dict[str, int],
    dot: int,
    local_fwd: Optional[Dict[int, int]],
    local_bwd: Optional[Dict[int, int]],
    pass_num: int,
    loc: str,
) -> Tuple[int, int]:
    m = re.match(r"^(.*)\(([^)]+)\)$", tok.strip())
    if not m:
        raise AsmError(f"Bad memory operand: {tok!r}", loc)
    off_s, base_s = m.group(1).strip(), m.group(2).strip()
    base = parse_reg(base_s, loc)
    if pass_num == 1 or not off_s:
        return 0, base
    off, _ = eval_expr(off_s, syms, dot, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
    return off, base


def enc_r(op: int, rs: int, rt: int, rd: int, sa: int, fn: int, loc: str = "") -> int:
    if not (0 <= sa <= 31):
        raise AsmError(f"Shift amount out of range (0..31): {sa}", loc)
    return ((op & 63) << 26) | ((rs & 31) << 21) | ((rt & 31) << 16) | ((rd & 31) << 11) | ((sa & 31) << 6) | (fn & 63)


def enc_i(op: int, rs: int, rt: int, imm: int, loc: str = "", signed: bool = True) -> int:
    if signed:
        if not (-32768 <= imm <= 32767):
            raise AsmError(f"Signed 16-bit immediate out of range (-32768..32767): {imm}", loc)
    else:
        if not (0 <= imm <= 65535):
            raise AsmError(f"Unsigned 16-bit immediate out of range (0..65535): {imm}", loc)
    return ((op & 63) << 26) | ((rs & 31) << 21) | ((rt & 31) << 16) | (imm & 0xFFFF)


def enc_j(op: int, target: int, pc: int, loc: str = "") -> int:
    if (target & 3) != 0:
        raise AsmError(f"Misaligned jump target 0x{target:08x}", loc)
    delay_pc = pc + 4
    if (target & 0xF0000000) != (delay_pc & 0xF0000000):
        raise AsmError(
            f"Jump target 0x{target:08x} outside 256 MB region of PC+4 (0x{delay_pc:08x})",
            loc,
        )
    return ((op & 63) << 26) | ((target >> 2) & 0x03FFFFFF)


def enc_f(fmt: int, ft: int, fs: int, fd: int, fn: int) -> int:
    return (0x11 << 26) | ((fmt & 31) << 21) | ((ft & 31) << 16) | ((fs & 31) << 11) | ((fd & 31) << 6) | (fn & 63)


def calc_branch_off(target: int, delay_pc: int, loc: str) -> int:
    if (target & 3) != 0:
        raise AsmError(f"Misaligned branch target 0x{target:08x}", loc)
    delta = target - delay_pc
    if (delta & 3) != 0:
        raise AsmError(f"Misaligned branch displacement {delta}", loc)
    off = delta >> 2
    if not (-32768 <= off <= 32767):
        raise AsmError(
            f"Branch target 0x{target:08x} out of range from 0x{delay_pc - 4:08x} (offset {off} words)",
            loc,
        )
    return off


SPECIAL_R = {
    "sll": (0x00, "sa"), "srl": (0x02, "sa"), "sra": (0x03, "sa"),
    "sllv": (0x04, "v"), "srlv": (0x06, "v"), "srav": (0x07, "v"),
    "dsllv": (0x14, "v"), "dsrlv": (0x16, "v"), "dsrav": (0x17, "v"),
    "add": (0x20, "3"), "addu": (0x21, "3"), "sub": (0x22, "3"), "subu": (0x23, "3"),
    "and": (0x24, "3"), "or": (0x25, "3"), "xor": (0x26, "3"), "nor": (0x27, "3"),
    "slt": (0x2A, "3"), "sltu": (0x2B, "3"),
    "dadd": (0x2C, "3"), "daddu": (0x2D, "3"), "dsub": (0x2E, "3"), "dsubu": (0x2F, "3"),
    "movz": (0x0A, "3"), "movn": (0x0B, "3"),
    "dsll": (0x38, "sa"), "dsrl": (0x3A, "sa"), "dsra": (0x3B, "sa"),
    "dsll32": (0x3C, "sa"), "dsrl32": (0x3E, "sa"), "dsra32": (0x3F, "sa"),
}

MULDIV_R = {
    "mult": 0x18, "multu": 0x19, "div": 0x1A, "divu": 0x1B,
    "dmult": 0x1C, "dmultu": 0x1D, "ddiv": 0x1E, "ddivu": 0x1F,
    "tge": 0x30, "tgeu": 0x31, "tlt": 0x32, "tltu": 0x33, "teq": 0x34, "tne": 0x36,
}

I_ALU_SIGNED = {
    "addi": 0x08, "addiu": 0x09, "slti": 0x0A, "sltiu": 0x0B,
    "daddi": 0x18, "daddiu": 0x19,
}

I_ALU_UNSIGNED = {
    "andi": 0x0C, "ori": 0x0D, "xori": 0x0E,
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

FPU_2 = {
    "sqrt": 4, "abs": 5, "mov": 6, "neg": 7,
    "round.l": 8, "trunc.l": 9, "ceil.l": 10, "floor.l": 11,
    "round.w": 12, "trunc.w": 13, "ceil.w": 14, "floor.w": 15,
    "cvt.s": 32, "cvt.d": 33, "cvt.w": 36, "cvt.l": 37,
}
FPU_3 = {"add": 0, "sub": 1, "mul": 2, "div": 3}

FPU_COND = {
    "c.f": 48, "c.un": 49, "c.eq": 50, "c.ueq": 51,
    "c.olt": 52, "c.ult": 53, "c.ole": 54, "c.ule": 55,
    "c.sf": 56, "c.ngle": 57, "c.seq": 58, "c.ngl": 59,
    "c.lt": 60, "c.nge": 61, "c.le": 62, "c.ngt": 63,
}


def expand_pseudo(
    op: str,
    args: List[str],
    pc: int,
    syms: Dict[str, int],
    pass_num: int,
    s_idx: int,
    li_lens: Dict[int, int],
    local_fwd: Optional[Dict[int, int]],
    local_bwd: Optional[Dict[int, int]],
    loc: str,
) -> Optional[List[int]]:
    if op == "nop":
        need_args(op, args, 0, loc)
        return [0]
    if op == "move":
        need_args(op, args, 2, loc)
        return [enc_r(0, parse_reg(args[1], loc), 0, parse_reg(args[0], loc), 0, 0x25, loc)]
    if op in ("li", "la"):
        need_args(op, args, 2, loc)
        rd = parse_reg(args[0], loc)
        if pass_num == 1:
            if op == "la":
                li_lens[s_idx] = 2
                return [0, 0]
            val, unresolved = eval_expr(
                args[1], syms, pc, local_fwd, local_bwd, allow_unresolved=True, loc=loc
            )
            if unresolved:
                # Reserve 2 words for forward refs so Pass 2 never shifts downstream labels.
                li_lens[s_idx] = 2
                return [0, 0]
            if (-32768 <= val <= 32767) or (0 <= val <= 0xFFFF):
                li_lens[s_idx] = 1
                return [0]
            li_lens[s_idx] = 2
            return [0, 0]
        val, _ = eval_expr(args[1], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        if not (-0x80000000 <= val <= 0xFFFFFFFF):
            raise AsmError(f"'{op}' immediate out of 32-bit range: {val}", loc)
        want_len = li_lens[s_idx]
        if op == "li" and want_len == 1:
            if -32768 <= val <= 32767:
                return [enc_i(0x09, 0, rd, val, loc, signed=True)]
            if 0 <= val <= 0xFFFF:
                return [enc_i(0x0D, 0, rd, val, loc, signed=False)]
            raise AsmError(
                f"Internal Pass-1/Pass-2 size mismatch for '{op}' (pass1=1, val=0x{val & 0xFFFFFFFF:x})",
                loc,
            )
        hi = (val >> 16) & 0xFFFF
        lo = val & 0xFFFF
        return [
            enc_i(0x0F, 0, rd, hi, loc, signed=False),
            enc_i(0x0D, rd, rd, lo, loc, signed=False),
        ]
    if op == "b":
        need_args(op, args, 1, loc)
        if pass_num == 1:
            return [0]
        target, _ = eval_expr(args[0], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 4, loc)
        return [enc_i(0x04, 0, 0, off, loc, signed=True)]
    if op == "beqz":
        need_args(op, args, 2, loc)
        rs = parse_reg(args[0], loc)
        if pass_num == 1:
            return [0]
        target, _ = eval_expr(args[1], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 4, loc)
        return [enc_i(0x04, rs, 0, off, loc, signed=True)]
    if op == "bnez":
        need_args(op, args, 2, loc)
        rs = parse_reg(args[0], loc)
        if pass_num == 1:
            return [0]
        target, _ = eval_expr(args[1], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 4, loc)
        return [enc_i(0x05, rs, 0, off, loc, signed=True)]
    if op in ("blt", "bge", "ble", "bgt", "bltu", "bgeu", "bleu", "bgtu"):
        need_args(op, args, 3, loc)
        rs, rt = parse_reg(args[0], loc), parse_reg(args[1], loc)
        if pass_num == 1:
            return [0, 0]
        target, _ = eval_expr(args[2], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 8, loc)
        slt_fn = 0x2B if op.endswith("u") else 0x2A
        if op in ("blt", "bltu"):
            return [enc_r(0, rs, rt, 1, 0, slt_fn, loc), enc_i(0x05, 1, 0, off, loc, signed=True)]
        if op in ("bge", "bgeu"):
            return [enc_r(0, rs, rt, 1, 0, slt_fn, loc), enc_i(0x04, 1, 0, off, loc, signed=True)]
        if op in ("bgt", "bgtu"):
            return [enc_r(0, rt, rs, 1, 0, slt_fn, loc), enc_i(0x05, 1, 0, off, loc, signed=True)]
        # ble / bleu
        return [enc_r(0, rt, rs, 1, 0, slt_fn, loc), enc_i(0x04, 1, 0, off, loc, signed=True)]
    return None


def assemble_insn(
    op: str,
    args: List[str],
    pc: int,
    syms: Dict[str, int],
    pass_num: int,
    s_idx: int,
    li_lens: Dict[int, int],
    local_fwd: Optional[Dict[int, int]],
    local_bwd: Optional[Dict[int, int]],
    loc: str,
) -> List[int]:
    ps = expand_pseudo(op, args, pc, syms, pass_num, s_idx, li_lens, local_fwd, local_bwd, loc)
    if ps is not None:
        return ps

    if op in SPECIAL_R:
        need_args(op, args, 3, loc)
        fn, kind = SPECIAL_R[op]
        rd, a1, a2 = parse_reg(args[0], loc), parse_reg(args[1], loc), args[2]
        if kind == "3":
            return [enc_r(0, a1, parse_reg(a2, loc), rd, 0, fn, loc)]
        if kind == "v":
            return [enc_r(0, parse_reg(a2, loc), a1, rd, 0, fn, loc)]
        if pass_num == 1:
            return [0]
        sa, _ = eval_expr(a2, syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        return [enc_r(0, 0, a1, rd, sa, fn, loc)]

    if op in MULDIV_R:
        need_args(op, args, 2, loc)
        return [enc_r(0, parse_reg(args[0], loc), parse_reg(args[1], loc), 0, 0, MULDIV_R[op], loc)]

    if op == "jr":
        need_args(op, args, 1, loc)
        return [enc_r(0, parse_reg(args[0], loc), 0, 0, 0, 0x08, loc)]
    if op == "jalr":
        need_args_range(op, args, 1, 2, loc)
        if len(args) == 1:
            return [enc_r(0, parse_reg(args[0], loc), 0, 31, 0, 0x09, loc)]
        return [enc_r(0, parse_reg(args[1], loc), 0, parse_reg(args[0], loc), 0, 0x09, loc)]
    if op == "mfhi":
        need_args(op, args, 1, loc)
        return [enc_r(0, 0, 0, parse_reg(args[0], loc), 0, 0x10, loc)]
    if op == "mthi":
        need_args(op, args, 1, loc)
        return [enc_r(0, parse_reg(args[0], loc), 0, 0, 0, 0x11, loc)]
    if op == "mflo":
        need_args(op, args, 1, loc)
        return [enc_r(0, 0, 0, parse_reg(args[0], loc), 0, 0x12, loc)]
    if op == "mtlo":
        need_args(op, args, 1, loc)
        return [enc_r(0, parse_reg(args[0], loc), 0, 0, 0, 0x13, loc)]
    if op == "syscall":
        need_args_range(op, args, 0, 1, loc)
        if not args or pass_num == 1:
            return [0x0000000C]
        code, _ = eval_expr(args[0], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        if not (0 <= code <= 0xFFFFF):
            raise AsmError(f"syscall code out of range (0..0xFFFFF): {code}", loc)
        return [((code & 0xFFFFF) << 6) | 0x0C]
    if op == "sync":
        need_args(op, args, 0, loc)
        return [0x0000000F]
    if op == "break":
        need_args_range(op, args, 0, 1, loc)
        if not args or pass_num == 1:
            return [0x0000000D]
        code, _ = eval_expr(args[0], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        if not (0 <= code <= 0xFFFFF):
            raise AsmError(f"break code out of range (0..0xFFFFF): {code}", loc)
        return [((code & 0xFFFFF) << 6) | 0x0D]

    if op in I_ALU_SIGNED:
        need_args(op, args, 3, loc)
        rt, rs = parse_reg(args[0], loc), parse_reg(args[1], loc)
        if pass_num == 1:
            return [0]
        imm, _ = eval_expr(args[2], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        return [enc_i(I_ALU_SIGNED[op], rs, rt, imm, loc, signed=True)]

    if op in I_ALU_UNSIGNED:
        need_args(op, args, 3, loc)
        rt, rs = parse_reg(args[0], loc), parse_reg(args[1], loc)
        if pass_num == 1:
            return [0]
        imm, _ = eval_expr(args[2], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        return [enc_i(I_ALU_UNSIGNED[op], rs, rt, imm, loc, signed=False)]

    if op == "lui":
        need_args(op, args, 2, loc)
        rt = parse_reg(args[0], loc)
        if pass_num == 1:
            return [0]
        imm, _ = eval_expr(args[1], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        return [enc_i(0x0F, 0, rt, imm, loc, signed=False)]

    if op in MEM_OPS:
        need_args(op, args, 2, loc)
        rt = parse_reg(args[0], loc)
        off, base = parse_mem_op(args[1], syms, pc, local_fwd, local_bwd, pass_num, loc)
        if pass_num == 1:
            return [0]
        return [enc_i(MEM_OPS[op], base, rt, off, loc, signed=True)]

    if op in F_MEM_OPS:
        need_args(op, args, 2, loc)
        ft = parse_freg(args[0], loc)
        off, base = parse_mem_op(args[1], syms, pc, local_fwd, local_bwd, pass_num, loc)
        if pass_num == 1:
            return [0]
        return [enc_i(F_MEM_OPS[op], base, ft, off, loc, signed=True)]

    if op == "cache":
        # [R4400UM] CACHE op, offset(base) -> opcode 0x2F, rs=base, rt=op (0..31)
        need_args(op, args, 2, loc)
        off, base = parse_mem_op(args[1], syms, pc, local_fwd, local_bwd, pass_num, loc)
        if pass_num == 1:
            return [0]
        cache_op, _ = eval_expr(args[0], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        if not (0 <= cache_op <= 31):
            raise AsmError(f"cache op out of range (0..31): {cache_op}", loc)
        return [enc_i(0x2F, base, cache_op, off, loc, signed=True)]

    if op == "pref":
        # [R10KUM] §6.5: PREF hint, offset(base) -> opcode 0x33, rs=base, rt=hint (0..31)
        need_args(op, args, 2, loc)
        off, base = parse_mem_op(args[1], syms, pc, local_fwd, local_bwd, pass_num, loc)
        if pass_num == 1:
            return [0]
        hint, _ = eval_expr(args[0], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        if not (0 <= hint <= 31):
            raise AsmError(f"pref hint out of range (0..31): {hint}", loc)
        return [enc_i(0x33, base, hint, off, loc, signed=True)]

    if op in ("j", "jal"):
        need_args(op, args, 1, loc)
        if pass_num == 1:
            return [0]
        t, _ = eval_expr(args[0], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        return [enc_j(0x02 if op == "j" else 0x03, t, pc, loc)]

    if op in BRANCH_2:
        need_args(op, args, 3, loc)
        rs, rt = parse_reg(args[0], loc), parse_reg(args[1], loc)
        if pass_num == 1:
            return [0]
        target, _ = eval_expr(args[2], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 4, loc)
        return [enc_i(BRANCH_2[op], rs, rt, off, loc, signed=True)]

    if op in BRANCH_1:
        need_args(op, args, 2, loc)
        rs = parse_reg(args[0], loc)
        if pass_num == 1:
            return [0]
        target, _ = eval_expr(args[1], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 4, loc)
        return [enc_i(BRANCH_1[op], rs, 0, off, loc, signed=True)]

    if op in REGIMM_BR:
        need_args(op, args, 2, loc)
        rs = parse_reg(args[0], loc)
        if pass_num == 1:
            return [0]
        target, _ = eval_expr(args[1], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 4, loc)
        return [enc_i(0x01, rs, REGIMM_BR[op], off, loc, signed=True)]

    if op in ("mfc0", "dmfc0", "mtc0", "dmtc0"):
        need_args(op, args, 2, loc)
        rs_map = {"mfc0": 0, "dmfc0": 1, "mtc0": 4, "dmtc0": 5}
        return [(0x10 << 26) | (rs_map[op] << 21) | (parse_reg(args[0], loc) << 16) | (parse_cp0(args[1], loc) << 11)]
    if op == "tlbr":
        need_args(op, args, 0, loc)
        return [0x42000001]
    if op == "tlbwi":
        need_args(op, args, 0, loc)
        return [0x42000002]
    if op == "tlbwr":
        need_args(op, args, 0, loc)
        return [0x42000006]
    if op == "tlbp":
        need_args(op, args, 0, loc)
        return [0x42000008]
    if op == "eret":
        need_args(op, args, 0, loc)
        return [0x42000018]
    if op == "rfe":
        need_args(op, args, 0, loc)
        return [0x42000010]

    if op in ("mfc1", "dmfc1", "cfc1", "mtc1", "dmtc1", "ctc1"):
        need_args(op, args, 2, loc)
        rs_map = {"mfc1": 0, "dmfc1": 1, "cfc1": 2, "mtc1": 4, "dmtc1": 5, "ctc1": 6}
        return [enc_f(rs_map[op], parse_reg(args[0], loc), parse_freg(args[1], loc), 0, 0)]
    if op in ("bc1f", "bc1t", "bc1fl", "bc1tl"):
        need_args(op, args, 1, loc)
        ft_map = {"bc1f": 0, "bc1t": 1, "bc1fl": 2, "bc1tl": 3}
        if pass_num == 1:
            return [0]
        target, _ = eval_expr(args[0], syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
        off = calc_branch_off(target, pc + 4, loc)
        return [enc_i(0x11, 8, ft_map[op], off, loc, signed=True)]

    if "." in op:
        base_op, fmt_s = op.rsplit(".", 1)
        fmt_map = {"s": 16, "d": 17, "w": 20, "l": 21}
        if fmt_s in fmt_map:
            fmt = fmt_map[fmt_s]
            if base_op in FPU_3:
                need_args(op, args, 3, loc)
                return [enc_f(fmt, parse_freg(args[2], loc), parse_freg(args[1], loc), parse_freg(args[0], loc), FPU_3[base_op])]
            if base_op in FPU_2:
                need_args(op, args, 2, loc)
                return [enc_f(fmt, 0, parse_freg(args[1], loc), parse_freg(args[0], loc), FPU_2[base_op])]
            if base_op in FPU_COND:
                need_args(op, args, 2, loc)
                return [enc_f(fmt, parse_freg(args[1], loc), parse_freg(args[0], loc), 0, FPU_COND[base_op])]

    raise AsmError(f"Unknown instruction: {op} {args}", loc)


_INCLUDE_RE = re.compile(r'^\.include\s+"([^"]+)"\s*$', re.IGNORECASE)
_NUMLBL_RE = re.compile(r"^([0-9]+)\s*:\s*(.*)$")
_SYMLBL_RE = re.compile(r"^([A-Za-z_$][A-Za-z0-9_.$]*)\s*:\s*(.*)$")


def preprocess_file(path: str, stack: Optional[List[str]] = None) -> List[SourceLine]:
    real = os.path.realpath(path)
    active = list(stack) if stack else []
    if real in active:
        cycle = " -> ".join(active + [real])
        raise AsmError(f"Recursive .include cycle detected: {cycle}", path)
    active.append(real)

    try:
        with open(path, "r", encoding="utf-8") as f:
            raw_lines = f.readlines()
    except OSError as exc:
        raise AsmError(f"Cannot read source file {path!r}: {exc}", path) from exc

    out: List[SourceLine] = []
    base_dir = os.path.dirname(os.path.abspath(path))
    for lineno, raw in enumerate(raw_lines, 1):
        loc = f"{path}:{lineno}"
        clean = strip_comment(raw).strip()
        if clean.lower().startswith(".include"):
            m = _INCLUDE_RE.match(clean)
            if not m:
                raise AsmError(f"Malformed .include directive: {clean!r}", loc)
            inc_rel = m.group(1)
            inc_path = inc_rel if os.path.isabs(inc_rel) else os.path.join(base_dir, inc_rel)
            if not os.path.exists(inc_path):
                raise AsmError(f"Included file not found: {inc_rel!r}", loc)
            out.extend(preprocess_file(inc_path, active))
            continue
        out.append(SourceLine(loc=loc, text=clean, raw=raw.rstrip("\r\n")))
    return out


def _build_local_maps(
    local_defs: Dict[int, List[Tuple[int, int]]], cur_idx: int
) -> Tuple[Dict[int, int], Dict[int, int]]:
    fwd: Dict[int, int] = {}
    bwd: Dict[int, int] = {}
    for num, entries in local_defs.items():
        last_bwd: Optional[int] = None
        first_fwd: Optional[int] = None
        for def_idx, addr in entries:
            if def_idx <= cur_idx:
                last_bwd = addr
            elif first_fwd is None:
                first_fwd = addr
        if last_bwd is not None:
            bwd[num] = last_bwd
        if first_fwd is not None:
            fwd[num] = first_fwd
    return fwd, bwd


def assemble_file(
    path: str,
    base_addr: int,
    predefs: Optional[Dict[str, int]] = None,
    big_endian: bool = False,
) -> Tuple[bytes, Dict[str, int], List[Tuple[int, bytes, str, str]]]:
    ep = ">" if big_endian else "<"
    src_lines = preprocess_file(path)

    predef_set = set(predefs.keys()) if predefs else set()
    syms: Dict[str, int] = dict(predefs) if predefs else {}
    label_defs: Dict[str, str] = {}
    local_defs: Dict[int, List[Tuple[int, int]]] = {}
    li_lens: Dict[int, int] = {}
    listing: List[Tuple[int, bytes, str, str]] = []
    out = bytearray()

    for pass_num in (1, 2):
        pc = base_addr
        out = bytearray()
        if pass_num == 2:
            listing = []

        for s_idx, sl in enumerate(src_lines):
            line = sl.text
            loc = sl.loc
            if not line:
                if pass_num == 2 and sl.raw.strip():
                    listing.append((pc, b"", loc, sl.raw))
                continue

            # Parse zero or more labels (named or numeric local) at the start of the line.
            while line:
                m_num = _NUMLBL_RE.match(line)
                if m_num:
                    num = int(m_num.group(1), 10)
                    line = m_num.group(2).strip()
                    if pass_num == 1:
                        local_defs.setdefault(num, []).append((s_idx, pc))
                    continue
                if not line.startswith("."):
                    m_sym = _SYMLBL_RE.match(line)
                    if m_sym:
                        lbl = m_sym.group(1)
                        line = m_sym.group(2).strip()
                        if pass_num == 1:
                            if lbl in label_defs:
                                raise AsmError(
                                    f"Duplicate label {lbl!r} (previously defined at {label_defs[lbl]})",
                                    loc,
                                )
                            label_defs[lbl] = loc
                            syms[lbl] = pc
                        continue
                break

            if not line:
                if pass_num == 2:
                    listing.append((pc, b"", loc, sl.raw))
                continue

            local_fwd, local_bwd = (
                (None, None) if pass_num == 1 else _build_local_maps(local_defs, s_idx)
            )
            parts = line.split(None, 1)
            op = parts[0].lower()
            rest = parts[1].strip() if len(parts) > 1 else ""
            stmt_pc = pc
            emitted = bytearray()

            if op in (".equ", ".set"):
                eq_args = split_args(rest)
                need_args(op, eq_args, 2, loc)
                key = eq_args[0].strip()
                if not re.match(r"^[A-Za-z_.$][A-Za-z0-9_.$]*$", key):
                    raise AsmError(f"Invalid symbol name in {op}: {key!r}", loc)
                if key not in predef_set:
                    val, unresolved = eval_expr(
                        eq_args[1],
                        syms,
                        pc,
                        local_fwd,
                        local_bwd,
                        allow_unresolved=(pass_num == 1),
                        loc=loc,
                    )
                    if pass_num == 2 or not unresolved:
                        syms[key] = val
            elif op == ".org":
                if not rest:
                    raise AsmError(".org requires an address expression", loc)
                target, _ = eval_expr(rest, syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
                if target < pc:
                    raise AsmError(f".org 0x{target:x} < current pc 0x{pc:x}", loc)
                if pass_num == 2:
                    out.extend(b"\x00" * (target - pc))
                pc = target
            elif op == ".align":
                if not rest:
                    raise AsmError(".align requires a power-of-two exponent", loc)
                n, _ = eval_expr(rest, syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
                if not (0 <= n <= 30):
                    raise AsmError(f".align exponent out of range (0..30): {n}", loc)
                align = 1 << n
                pad = (align - (pc % align)) % align
                if pass_num == 2 and pad:
                    pad_bytes = b"\x00" * pad
                    out.extend(pad_bytes)
                    emitted.extend(pad_bytes)
                pc += pad
            elif op == ".space":
                if not rest:
                    raise AsmError(".space requires a byte count", loc)
                n, _ = eval_expr(rest, syms, pc, local_fwd, local_bwd, allow_unresolved=False, loc=loc)
                if n < 0:
                    raise AsmError(f".space count cannot be negative: {n}", loc)
                if pass_num == 2 and n:
                    out.extend(b"\x00" * n)
                pc += n
            elif op == ".word":
                wargs = split_args(rest)
                if not wargs:
                    raise AsmError(".word requires at least one operand", loc)
                for a in wargs:
                    v = 0 if pass_num == 1 else eval_expr(a, syms, pc, local_fwd, local_bwd, False, loc)[0]
                    if pass_num == 2:
                        b = struct.pack(ep + "I", v & 0xFFFFFFFF)
                        out.extend(b)
                        emitted.extend(b)
                    pc += 4
            elif op == ".dword":
                dargs = split_args(rest)
                if not dargs:
                    raise AsmError(".dword requires at least one operand", loc)
                for a in dargs:
                    v = 0 if pass_num == 1 else eval_expr(a, syms, pc, local_fwd, local_bwd, False, loc)[0]
                    if pass_num == 2:
                        b = struct.pack(ep + "Q", v & 0xFFFFFFFFFFFFFFFF)
                        out.extend(b)
                        emitted.extend(b)
                    pc += 8
            elif op == ".half":
                hargs = split_args(rest)
                if not hargs:
                    raise AsmError(".half requires at least one operand", loc)
                for a in hargs:
                    v = 0 if pass_num == 1 else eval_expr(a, syms, pc, local_fwd, local_bwd, False, loc)[0]
                    if pass_num == 2:
                        b = struct.pack(ep + "H", v & 0xFFFF)
                        out.extend(b)
                        emitted.extend(b)
                    pc += 2
            elif op == ".byte":
                bargs = split_args(rest)
                if not bargs:
                    raise AsmError(".byte requires at least one operand", loc)
                for a in bargs:
                    v = 0 if pass_num == 1 else eval_expr(a, syms, pc, local_fwd, local_bwd, False, loc)[0]
                    if pass_num == 2:
                        bv = v & 0xFF
                        out.append(bv)
                        emitted.append(bv)
                    pc += 1
            elif op in (".ascii", ".asciiz"):
                s = parse_c_string(rest, loc)
                if op == ".asciiz":
                    s += b"\x00"
                if pass_num == 2:
                    out.extend(s)
                    emitted.extend(s)
                pc += len(s)
            else:
                if (pc & 3) != 0:
                    raise AsmError(
                        f"Unaligned instruction '{op}' at PC 0x{pc:08x} (insert .align 2 after byte data)",
                        loc,
                    )
                args = split_args(rest)
                words = assemble_insn(op, args, pc, syms, pass_num, s_idx, li_lens, local_fwd, local_bwd, loc)
                if pass_num == 2:
                    for w in words:
                        b = struct.pack(ep + "I", w & 0xFFFFFFFF)
                        out.extend(b)
                        emitted.extend(b)
                pc += 4 * len(words)

            if pass_num == 2:
                listing.append((stmt_pc, bytes(emitted), loc, sl.raw))

    return bytes(out), syms, listing


def write_listing(path: str, listing: List[Tuple[int, bytes, str, str]], big_endian: bool) -> None:
    ep = ">" if big_endian else "<"
    with open(path, "w", encoding="utf-8") as f:
        for pc, emitted, loc, raw in listing:
            if len(emitted) == 0:
                hex_col = " " * 17
            elif len(emitted) % 4 == 0 and len(emitted) <= 8:
                words = [struct.unpack(ep + "I", emitted[i : i + 4])[0] for i in range(0, len(emitted), 4)]
                hex_col = " ".join(f"{w:08x}" for w in words).ljust(17)
            else:
                preview = emitted[:8].hex()
                if len(emitted) > 8:
                    preview = preview[:14] + ".."
                hex_col = preview.ljust(17)
            f.write(f"0x{pc:08x}  {hex_col}  {loc}: {raw}\n")


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Clean-room two-pass MIPS-III assembler")
    ap.add_argument("input")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--base", default="0xBFC00000")
    ap.add_argument("--symmap", default=None)
    ap.add_argument("--listing", default=None)
    ap.add_argument("--def", dest="defs", action="append", default=[])
    ap.add_argument("--big-endian", "-EB", action="store_true", default=False)
    args = ap.parse_args(argv)

    predefs: Dict[str, int] = {}
    try:
        for d in args.defs:
            if "=" not in d:
                raise AsmError(f"Invalid --def argument (expected NAME=VAL): {d!r}")
            k, v = d.split("=", 1)
            predefs[k.strip()] = int(v.strip(), 0)
        base = int(args.base, 0)
        data, syms, listing = assemble_file(args.input, base, predefs, big_endian=args.big_endian)
    except AsmError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(data)
    if args.symmap:
        with open(args.symmap, "w", encoding="utf-8") as f:
            for k in sorted(syms, key=lambda x: syms[x]):
                f.write(f"0x{syms[k]:08x} {k}\n")
    if args.listing:
        write_listing(args.listing, listing, big_endian=args.big_endian)
    return 0


if __name__ == "__main__":
    sys.exit(main())
