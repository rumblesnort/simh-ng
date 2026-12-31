#!/usr/bin/env python3
# alpha_asm.py: Two-pass DEC Alpha AXP (EV56) Macro Assembler & Linker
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
# Architectural Encoding References:
# - [AARM3] Alpha Architecture Reference Manual, 3rd Ed. (Sites & Witek),
#   Part I, Ch. 3 "Instruction Formats", pp. 3-1..3-18; Ch. 4, pp. 4-1..4-135.
# - [AAHBK3] Alpha Architecture Handbook v3 (EC-QD2KB-TE), Appendix A/B.
# - [EV5HRM] Alpha 21164/21164A Hardware Reference Manual (EC-QAEQB-TE),
#   Ch. 2 (HW_MFPR/HW_LD/HW_MTPR/HW_REI/HW_ST) & Ch. 5 (EV5/EV56 IPRs).

"""Clean-room two-pass DEC Alpha AXP EV56 assembler.

Supports standard Alpha memory/branch/operate/FP-misc/PALcode instructions,
EV5 hardware PAL instructions (HW_LD, HW_ST, HW_MFPR, HW_MTPR, HW_REI),
64-bit pseudo-operations (LI, MOV, CLR, NOP), numeric local labels (1:, 1f, 1b),
.include/#include preprocessing, and raw binary or ELF64 (EM_ALPHA) output.
"""

from __future__ import annotations

import argparse
import os
import re
import struct
import sys
from typing import Dict, List, Optional, Tuple


# ---------------------------------------------------------------------------
# Register Names ([AARM3] Part I Sec. 3.1; Tru64 / OpenVMS ABI conventions)
# ---------------------------------------------------------------------------
INT_REGS: Dict[str, int] = {f"r{i}": i for i in range(32)}
INT_REGS.update({f"${i}": i for i in range(32)})
INT_REGS.update({
    "v0": 0,
    "t0": 1, "t1": 2, "t2": 3, "t3": 4, "t4": 5, "t5": 6, "t6": 7, "t7": 8,
    "s0": 9, "s1": 10, "s2": 11, "s3": 12, "s4": 13, "s5": 14, "fp": 15,
    "a0": 16, "a1": 17, "a2": 18, "a3": 19, "a4": 20, "a5": 21,
    "t8": 22, "t9": 23, "t10": 24, "t11": 25,
    "ra": 26, "pv": 27, "t12": 27, "at": 28, "gp": 29, "sp": 30, "zero": 31,
})
FP_REGS: Dict[str, int] = {f"f{i}": i for i in range(32)}
FP_REGS.update({f"$f{i}": i for i in range(32)})


# ---------------------------------------------------------------------------
# EV5 / EV56 Internal Processor Registers ([EV5HRM] Ch. 5, Tables 5-1 & 5-2)
# ---------------------------------------------------------------------------
EV5_IPRS: Dict[str, int] = {
    "ISR": 0x100, "ITB_TAG": 0x101, "ITB_PTE": 0x102, "ITB_ASN": 0x103,
    "ITB_PTE_TEMP": 0x104, "ITB_IA": 0x105, "ITB_IAP": 0x106, "ITB_IS": 0x107,
    "SIRR": 0x108, "ASTRR": 0x109, "ASTEN": 0x10A, "EXC_ADDR": 0x10B,
    "EXC_SUM": 0x10C, "EXC_SUMM": 0x10C, "EXC_MASK": 0x10D,
    "PAL_BASE": 0x10E, "ICM": 0x10F,
    "IPL": 0x110, "IPLR": 0x110, "INTID": 0x111,
    "IFAULT_VA_FORM": 0x112, "IVPTBR": 0x113,
    "HWINT_CLR": 0x115, "SL_XMIT": 0x116, "SL_RCV": 0x117,
    "ICSR": 0x118, "IC_FLUSH_CTL": 0x119, "ICPERR_STAT": 0x11A, "PMCTR": 0x11C,
    "DTB_ASN": 0x200, "DTB_CM": 0x201, "DTB_TAG": 0x202, "DTB_PTE": 0x203,
    "DTB_PTE_TEMP": 0x204, "MM_STAT": 0x205, "VA": 0x206, "VA_FORM": 0x207,
    "MVPTBR": 0x208, "DTB_IAP": 0x209, "DTB_IA": 0x20A, "DTB_IS": 0x20B,
    "ALT_MODE": 0x20C, "ALTMODE": 0x20C, "CC": 0x20D, "CC_CTL": 0x20E,
    "MCSR": 0x20F, "DC_FLUSH": 0x210, "DC_PERR_STAT": 0x212,
    "DC_TEST_CTL": 0x213, "DC_TEST_TAG": 0x214, "DC_TEST_TAG_TEMP": 0x215,
    "DC_MODE": 0x216, "MAF_MODE": 0x217,
}
for _idx in range(24):
    EV5_IPRS[f"PALTEMP{_idx}"] = 0x140 + _idx
    EV5_IPRS[f"PAL_TEMP{_idx}"] = 0x140 + _idx
    EV5_IPRS[f"PT{_idx}"] = 0x140 + _idx


# ---------------------------------------------------------------------------
# Standard & PALcode Opcode Tables ([AARM3] Ch. 3-4, Ch. 6; [AAHBK3] App. A)
# ---------------------------------------------------------------------------
MEM_OPS: Dict[str, int] = {
    "LDA": 0x08, "LDAH": 0x09, "LDBU": 0x0A, "LDQ_U": 0x0B,
    "LDWU": 0x0C, "STW": 0x0D, "STB": 0x0E, "STQ_U": 0x0F,
    "LDF": 0x20, "LDG": 0x21, "LDS": 0x22, "LDT": 0x23,
    "STF": 0x24, "STG": 0x25, "STS": 0x26, "STT": 0x27,
    "LDL": 0x28, "LDQ": 0x29, "LDL_L": 0x2A, "LDQ_L": 0x2B,
    "STL": 0x2C, "STQ": 0x2D, "STL_C": 0x2E, "STQ_C": 0x2F,
}
FP_MEM_OPS = {"LDF", "LDG", "LDS", "LDT", "STF", "STG", "STS", "STT"}

JMP_OPS: Dict[str, int] = {
    "JMP": 0, "JSR": 1, "RET": 2, "JSR_COROUTINE": 3,
}

BR_OPS: Dict[str, int] = {
    "BR": 0x30, "FBEQ": 0x31, "FBLT": 0x32, "FBLE": 0x33,
    "BSR": 0x34, "FBNE": 0x35, "FBGE": 0x36, "FBGT": 0x37,
    "BLBC": 0x38, "BEQ": 0x39, "BLT": 0x3A, "BLE": 0x3B,
    "BLBS": 0x3C, "BNE": 0x3D, "BGE": 0x3E, "BGT": 0x3F,
}
FP_BR_OPS = {"FBEQ", "FBLT", "FBLE", "FBNE", "FBGE", "FBGT"}

# Integer Operate (opcode, func): (Ra, Rb|#lit, Rc)
INT_OPR_3: Dict[str, Tuple[int, int]] = {
    # Opcode 0x10: Arithmetic
    "ADDL": (0x10, 0x00), "S4ADDL": (0x10, 0x02), "SUBL": (0x10, 0x09),
    "S4SUBL": (0x10, 0x0B), "CMPBGE": (0x10, 0x0F), "S8ADDL": (0x10, 0x12),
    "S8SUBL": (0x10, 0x1B), "CMPULT": (0x10, 0x1D),
    "ADDQ": (0x10, 0x20), "S4ADDQ": (0x10, 0x22), "SUBQ": (0x10, 0x29),
    "S4SUBQ": (0x10, 0x2B), "CMPEQ": (0x10, 0x2D), "S8ADDQ": (0x10, 0x32),
    "S8SUBQ": (0x10, 0x3B), "CMPULE": (0x10, 0x3D),
    "ADDL/V": (0x10, 0x40), "SUBL/V": (0x10, 0x49), "CMPLT": (0x10, 0x4D),
    "ADDQ/V": (0x10, 0x60), "SUBQ/V": (0x10, 0x69), "CMPLE": (0x10, 0x6D),
    # Opcode 0x11: Logical / Conditional Move
    "AND": (0x11, 0x00), "BIC": (0x11, 0x08),
    "CMOVLBS": (0x11, 0x14), "CMOVLBC": (0x11, 0x16),
    "BIS": (0x11, 0x20), "CMOVEQ": (0x11, 0x24), "CMOVNE": (0x11, 0x26),
    "ORNOT": (0x11, 0x28), "XOR": (0x11, 0x40),
    "CMOVLT": (0x11, 0x44), "CMOVGE": (0x11, 0x46), "EQV": (0x11, 0x48),
    "CMOVLE": (0x11, 0x64), "CMOVGT": (0x11, 0x66),
    # Opcode 0x12: Shift / Byte Manipulation
    "MSKBL": (0x12, 0x02), "EXTBL": (0x12, 0x06), "INSBL": (0x12, 0x0B),
    "MSKWL": (0x12, 0x12), "EXTWL": (0x12, 0x16), "INSWL": (0x12, 0x1B),
    "MSKLL": (0x12, 0x22), "EXTLL": (0x12, 0x26), "INSLL": (0x12, 0x2B),
    "ZAP": (0x12, 0x30), "ZAPNOT": (0x12, 0x31),
    "MSKQL": (0x12, 0x32), "SRL": (0x12, 0x34), "EXTQL": (0x12, 0x36),
    "SLL": (0x12, 0x39), "INSQL": (0x12, 0x3B), "SRA": (0x12, 0x3C),
    "MSKWH": (0x12, 0x52), "INSWH": (0x12, 0x57), "EXTWH": (0x12, 0x5A),
    "MSKLH": (0x12, 0x62), "INSLH": (0x12, 0x67), "EXTLH": (0x12, 0x6A),
    "MSKQH": (0x12, 0x72), "INSQH": (0x12, 0x77), "EXTQH": (0x12, 0x7A),
    # Opcode 0x13: Multiply
    "MULL": (0x13, 0x00), "MULQ": (0x13, 0x20), "UMULH": (0x13, 0x30),
    "MULL/V": (0x13, 0x40), "MULQ/V": (0x13, 0x60),
}

# 2-operand unary operate (Ra=R31, Rb|#lit -> Rc)
INT_OPR_2_UNARY: Dict[str, Tuple[int, int]] = {
    "SEXTB": (0x1C, 0x00), "SEXTW": (0x1C, 0x01),
    "CTPOP": (0x1C, 0x30), "CTLZ": (0x1C, 0x32), "CTTZ": (0x1C, 0x33),
}

# Miscellaneous 0-op / 1-op ([AARM3] Ch. 4.11)
MISC_0OP: Dict[str, int] = {
    "TRAPB": (0x18 << 26) | 0x0000,
    "EXCB": (0x18 << 26) | 0x0400,
    "MB": (0x18 << 26) | 0x4000,
    "WMB": (0x18 << 26) | 0x4400,
}
MISC_RA_MEM: Dict[str, int] = {
    "FETCH": (0x18 << 26) | 0x8000,
    "FETCH_M": (0x18 << 26) | 0xA000,
}
MISC_RA_ONLY: Dict[str, int] = {
    "RPCC": (0x18 << 26) | 0xC000,
    "RC": (0x18 << 26) | 0xE000,
    "RS": (0x18 << 26) | 0xF000,
}

# Named CALL_PAL codes ([AARM3] Part II-A, Part II-B, Part I Ch. 6)
CALL_PAL_CODES: Dict[str, int] = {
    # Common / Console
    "HALT": 0x00, "CFLUSH": 0x01, "DRAINA": 0x02,
    "CSERVE": 0x09, "SWPPAL": 0x0A, "WTINT": 0x3E,
    "BPT": 0x80, "BUGCHK": 0x81, "IMB": 0x86,
    "GENTRAP": 0xAA, "CLRFEN": 0xAE,
    # OpenVMS PALcode privileged
    "LDQP": 0x03, "STQP": 0x04, "SWPCTX_VMS": 0x05, "MFPR_ASN": 0x06,
    "MTPR_ASTEN": 0x07, "MTPR_ASTSR": 0x08, "MFPR_FEN": 0x0B, "MTPR_FEN": 0x0C,
    "MTPR_IPIR": 0x0D, "MFPR_IPL": 0x0E, "MTPR_IPL": 0x0F,
    "MFPR_MCES": 0x10, "MTPR_MCES": 0x11, "MFPR_PCBB": 0x12, "MFPR_PRBR": 0x13,
    "MTPR_PRBR": 0x14, "MFPR_PTBR": 0x15, "MFPR_SCBB": 0x16, "MTPR_SCBB": 0x17,
    "MTPR_SIRR": 0x18, "MFPR_SISR": 0x19, "MFPR_TBCHK": 0x1A, "MTPR_TBIA": 0x1B,
    "MTPR_TBIAP": 0x1C, "MTPR_TBIS": 0x1D, "MFPR_ESP": 0x1E, "MTPR_ESP": 0x1F,
    "MFPR_SSP": 0x20, "MTPR_SSP": 0x21, "MFPR_USP": 0x22, "MTPR_USP": 0x23,
    "MTPR_TBISD": 0x24, "MTPR_TBISI": 0x25, "MFPR_ASTEN": 0x26, "MFPR_ASTSR": 0x27,
    "MFPR_VTBR": 0x29, "MTPR_VTBR": 0x2A, "MTPR_PERFMON": 0x2B, "MTPR_DATFX": 0x2E,
    "MFPR_VIRBND": 0x30, "MTPR_VIRBND": 0x31, "MFPR_SYSPTBR": 0x32, "MTPR_SYSPTBR": 0x33,
    "MFPR_WHAMI": 0x3F,
    # OpenVMS PALcode unprivileged
    "CHME": 0x82, "CHMK": 0x83, "CHMS": 0x84, "CHMU": 0x85,
    "INSQHIL": 0x87, "INSQTIL": 0x88, "INSQHIQ": 0x89, "INSQTIQ": 0x8A,
    "INSQUEL": 0x8B, "INSQUEQ": 0x8C, "INSQUELD": 0x8D, "INSQUEQD": 0x8E,
    "PROBER": 0x8F, "PROBEW": 0x90, "RD_PS": 0x91, "REI": 0x92,
    "REMQHIL": 0x93, "REMQTIL": 0x94, "REMQHIQ": 0x95, "REMQTIQ": 0x96,
    "REMQUEL": 0x97, "REMQUEQ": 0x98, "REMQUELD": 0x99, "REMQUEQD": 0x9A,
    "SWASTEN": 0x9B, "WR_PS_SW": 0x9C, "RSCC": 0x9D, "RD_UNQ": 0x9E, "WR_UNQ": 0x9F,
    "AMOVRR": 0xA0, "AMOVRM": 0xA1,
    # Tru64 / OSF/1 PALcode
    "RDMCES": 0x10, "WRMCES": 0x11, "WRVIRBND": 0x13, "WRSYSPTBR": 0x14,
    "WRFEN": 0x2B, "WRVPTPTR": 0x2D, "WRASN": 0x2E,
    "SWPCTX": 0x30, "WRVAL": 0x31, "RDVAL": 0x32, "TBI": 0x33,
    "WRENT": 0x34, "SWPIPL": 0x35, "RDPS": 0x36, "WRKGP": 0x37,
    "WRUSP": 0x38, "WRPERFMON": 0x39, "RDUSP": 0x3A,
    "WHAMI": 0x3C, "RETSYS": 0x3D, "RTI": 0x3F,
    "CALLSYS": 0x83, "SYSCALL": 0x83, "URTI": 0x92,
    "RDUNIQUE": 0x9E, "WRUNIQUE": 0x9F,
}

# EV5 HW_LD / HW_ST option flags ([EV5HRM] Sec. 2.5; alpha_ev5_pal.c):
#   bit 15 (0x8000) = Physical (HW_LD_V in simh naming = bit 15)
#   bit 14 (0x4000) = ALT
#   bit 13 (0x2000) = WCH
#   bit 12 (0x1000) = Q (quad; clear = L)
#   bit 11 (0x0800) = PTE
#   bit 10 (0x0400) = LCK
EV5_LD_ST_MODS: Dict[str, int] = {
    "V": 0x8000,   # Physical mode bit in EV5 (1 = physical, 0 = virtual)
    "A": 0x4000,   # ALTMODE
    "W": 0x2000,   # Write check (Virtual)
    "Q": 0x1000,   # Quadword
    "P": 0x0800,   # PTE fetch (sets VA/DTB_TAG lock semantics on miss)
    "L": 0x0400,   # Locked / Conditional store
    # Friendly aliases (cannot combine P with L arbitrarily if ambiguous, use PHYS/LOCK)
    "PHYS": 0x8000,
    "VIRT": 0x0000,
    "ALT": 0x4000,
    "WCH": 0x2000,
    "QUAD": 0x1000,
    "LONG": 0x0000,
    "PTE": 0x0800,
    "LOCK": 0x0400,
}


class AsmError(Exception):
    def __init__(self, msg: str, loc: str = ""):
        super().__init__(f"{loc}: {msg}" if loc else msg)


def strip_comment(line: str) -> str:
    """Strip ';' or '//' comments outside double/single quotes."""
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
            if ch == ";" or (ch == "/" and i + 1 < n and line[i + 1] == "/"):
                return line[:i]
            if ch == "#" and line[:i].strip() == "":
                # '#' at column 0 unless #include
                if not re.match(r"^\s*#include\b", line):
                    return ""
        i += 1
    return line


def split_args(s: str) -> List[str]:
    """Split comma-separated arguments respecting quotes and parentheses."""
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
    """Decode a quoted ASCII string literal."""
    token = token.strip()
    if len(token) < 2 or token[0] != '"' or token[-1] != '"':
        raise AsmError(f"Expected quoted string, got {token!r}", loc)
    inner = token[1:-1]
    res = bytearray()
    i = 0
    while i < len(inner):
        if inner[i] == "\\":
            i += 1
            if i >= len(inner):
                raise AsmError("Trailing backslash in string", loc)
            c = inner[i]
            esc_map = {"n": 10, "r": 13, "t": 9, "\\": 92, '"': 34, "'": 39, "0": 0}
            if c in esc_map:
                res.append(esc_map[c])
            elif c == "x" and i + 2 < len(inner):
                res.append(int(inner[i + 1 : i + 3], 16))
                i += 2
            else:
                res.append(ord(c))
        else:
            res.append(ord(inner[i]))
        i += 1
    return bytes(res)


_TOK_RE = re.compile(
    r"""
    \s*(?:
        (?P<hex>0[xX][0-9a-fA-F_]+)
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


class ExprParser:
    """Recursive-descent 64-bit expression evaluator."""

    def __init__(
        self,
        syms: Dict[str, int],
        dot: int,
        local_fwd: Optional[Dict[int, int]] = None,
        local_bwd: Optional[Dict[int, int]] = None,
        allow_unresolved: bool = False,
        loc: str = "",
        arch: str = "ev5",
    ):
        self.syms = syms
        self.dot = dot
        self.local_fwd = local_fwd or {}
        self.local_bwd = local_bwd or {}
        self.allow_unresolved = allow_unresolved
        self.loc = loc
        self.arch = arch
        self.unresolved = False
        self.tokens: List[Tuple[str, str]] = []
        self.pos = 0

    def eval(self, text: str) -> int:
        self.tokens = []
        self.pos = 0
        self.unresolved = False
        idx = 0
        s = text.strip()
        while idx < len(s):
            if s[idx].isspace():
                idx += 1
                continue
            # Check numeric local label ref e.g. 1f / 1b
            m_loc = re.match(r"([0-9]+)([fbFB])\b", s[idx:])
            if m_loc:
                self.tokens.append(("LOC", m_loc.group(0)))
                idx += len(m_loc.group(0))
                continue
            m = _TOK_RE.match(s, idx)
            if not m:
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
        t = self.tokens[self.pos]
        self.pos += 1
        return t

    def _or(self) -> int:
        v = self._xor()
        while (t := self._peek()) and t[1] == "|":
            self._next()
            v = v | self._xor()
        return v

    def _xor(self) -> int:
        v = self._and()
        while (t := self._peek()) and t[1] == "^":
            self._next()
            v = v ^ self._and()
        return v

    def _and(self) -> int:
        v = self._shift()
        while (t := self._peek()) and t[1] == "&":
            self._next()
            v = v & self._shift()
        return v

    def _shift(self) -> int:
        v = self._add()
        while (t := self._peek()) and t[1] in ("<<", ">>"):
            op = self._next()[1]
            r = self._add()
            v = (v << r) if op == "<<" else (v >> r)
        return v

    def _add(self) -> int:
        v = self._mul()
        while (t := self._peek()) and t[1] in ("+", "-"):
            op = self._next()[1]
            r = self._mul()
            v = (v + r) if op == "+" else (v - r)
        return v

    def _mul(self) -> int:
        v = self._unary()
        while (t := self._peek()) and t[1] in ("*", "/", "%"):
            op = self._next()[1]
            r = self._unary()
            if op == "*":
                v *= r
            elif op == "/":
                v = 0 if (self.allow_unresolved and r == 0) else (v // r)
            else:
                v = 0 if (self.allow_unresolved and r == 0) else (v % r)
        return v

    def _unary(self) -> int:
        t = self._peek()
        if not t:
            raise AsmError("Unexpected end of expression", self.loc)
        if t[1] == "-":
            self._next()
            return -self._unary()
        if t[1] == "+":
            self._next()
            return self._unary()
        if t[1] == "~":
            self._next()
            return (~self._unary()) & 0xFFFFFFFFFFFFFFFF
        return self._atom()

    def _atom(self) -> int:
        t = self._next()
        kind, val = t
        if val == "(":
            v = self._or()
            cl = self._peek()
            if not cl or cl[1] != ")":
                raise AsmError("Missing closing ')'", self.loc)
            self._next()
            return v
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
        if kind == "LOC":
            num = int(val[:-1])
            dir_ch = val[-1].lower()
            table = self.local_fwd if dir_ch == "f" else self.local_bwd
            if num in table:
                return table[num]
            if self.allow_unresolved:
                self.unresolved = True
                return self.dot
            raise AsmError(f"Unresolved local label {val!r}", self.loc)
        if kind == "id":
            if val == ".":
                return self.dot
            if val in self.syms:
                return self.syms[val]
            if self.arch == "ev5" and val.upper() in EV5_IPRS:
                return EV5_IPRS[val.upper()]
            if self.allow_unresolved:
                self.unresolved = True
                return 0
            raise AsmError(f"Undefined symbol {val!r}", self.loc)
        raise AsmError(f"Unexpected token {val!r}", self.loc)


def parse_ireg(tok: str, loc: str) -> int:
    key = tok.strip().lower()
    if key not in INT_REGS:
        raise AsmError(f"Invalid integer register {tok!r}", loc)
    return INT_REGS[key]


def parse_freg(tok: str, loc: str) -> int:
    key = tok.strip().lower()
    if key not in FP_REGS:
        raise AsmError(f"Invalid FP register {tok!r}", loc)
    return FP_REGS[key]


def parse_mem_op(arg: str, parser: ExprParser, loc: str) -> Tuple[int, int]:
    """Parse disp(rb) or (rb) -> (disp, rb)."""
    s = arg.strip()
    m = re.match(r"^(.*)\(([^()]+)\)$", s)
    if m:
        disp_str = m.group(1).strip()
        rb = parse_ireg(m.group(2), loc)
        disp = parser.eval(disp_str) if disp_str else 0
        return disp, rb
    # Allow pure symbol/expression relative to zero (r31)
    return parser.eval(s), 31


def encode_mem(op: int, ra: int, rb: int, disp: int, loc: str) -> int:
    if disp < -0x8000 or disp > 0x7FFF:
        raise AsmError(f"Memory displacement out of signed 16-bit range (-0x8000..0x7FFF): {disp:#x}", loc)
    return ((op & 0x3F) << 26) | ((ra & 0x1F) << 21) | ((rb & 0x1F) << 16) | (disp & 0xFFFF)


def encode_br(op: int, ra: int, target_pc: int, cur_pc: int, loc: str) -> int:
    delta_bytes = target_pc - (cur_pc + 4)
    if delta_bytes & 3:
        raise AsmError(f"Branch target {target_pc:#x} is not 4-byte aligned", loc)
    disp = delta_bytes >> 2
    if disp < -0x100000 or disp > 0x0FFFFF:
        raise AsmError(f"Branch target out of 21-bit signed range ({delta_bytes:#x})", loc)
    return ((op & 0x3F) << 26) | ((ra & 0x1F) << 21) | (disp & 0x1FFFFF)


def encode_jmp(hint_op: int, ra: int, rb: int, hint: int = 0) -> int:
    return (0x1A << 26) | ((ra & 0x1F) << 21) | ((rb & 0x1F) << 16) | ((hint_op & 3) << 14) | (hint & 0x3FFF)


def encode_opr_reg(op: int, ra: int, rb: int, func: int, rc: int) -> int:
    return ((op & 0x3F) << 26) | ((ra & 0x1F) << 21) | ((rb & 0x1F) << 16) | ((func & 0x7F) << 5) | (rc & 0x1F)


def encode_opr_lit(op: int, ra: int, lit: int, func: int, rc: int, loc: str) -> int:
    if lit < 0 or lit > 255:
        raise AsmError(f"Operate literal must be 0..255, got {lit:#x}", loc)
    return ((op & 0x3F) << 26) | ((ra & 0x1F) << 21) | ((lit & 0xFF) << 13) | (1 << 12) | ((func & 0x7F) << 5) | (rc & 0x1F)


def emit_li64(rd: int, val: int) -> List[int]:
    """Emit minimal 1..5 instruction sequence loading any 64-bit constant into rd."""
    val_u = val & 0xFFFFFFFFFFFFFFFF
    # Sign-extend helper
    def s16(x: int) -> int:
        x &= 0xFFFF
        return x - 0x10000 if (x & 0x8000) else x

    def fit32_pair(v32s: int) -> Optional[Tuple[int, int]]:
        lo = s16(v32s & 0xFFFF)
        hi = s16(((v32s - lo) >> 16) & 0xFFFF)
        if ((hi << 16) + lo) == v32s:
            return lo, hi
        return None

    # Check signed 32-bit value
    v_s64 = val_u - 0x10000000000000000 if (val_u & (1 << 63)) else val_u
    if -0x8000 <= v_s64 <= 0x7FFF:
        return [encode_mem(0x08, rd, 31, v_s64, "LI")]
    if -0x80000000 <= v_s64 <= 0x7FFFFFFF:
        pair = fit32_pair(v_s64)
        if pair is not None:
            lo, hi = pair
            if hi == 0:
                return [encode_mem(0x08, rd, 31, lo, "LI")]
            if lo == 0:
                return [encode_mem(0x09, rd, 31, hi, "LI")]
            return [
                encode_mem(0x09, rd, 31, hi, "LI"),
                encode_mem(0x08, rd, rd, lo, "LI"),
            ]
    # General 64-bit load: load upper 32 bits (signed 32-bit with low-adjust) -> SLL 32 -> add lower 32 bits
    lo32_s = s16(val_u & 0xFFFF)
    lo_rem = (val_u & 0xFFFFFFFF) - lo32_s
    hi16_lo = s16((lo_rem >> 16) & 0xFFFF)
    carry_to_32 = ((lo_rem - (hi16_lo << 16)) >> 32)
    upper32 = ((val_u >> 32) + carry_to_32) & 0xFFFFFFFF
    upper32_s = upper32 - 0x100000000 if (upper32 & 0x80000000) else upper32

    insts: List[int] = []
    # Load upper32_s into rd
    if -0x8000 <= upper32_s <= 0x7FFF:
        insts.append(encode_mem(0x08, rd, 31, upper32_s, "LI"))
    else:
        u_pair = fit32_pair(upper32_s)
        if u_pair is None:
            # upper32_s is in 0x7FFF8000..0x7FFFFFFF: LDAH -0x8000 + LDA u_lo yields
            # 0xFFFFFFFF_7FFFxxxx, and the following SLL rd, 32, rd discards the upper
            # 32 sign-extension bits, leaving exact (upper32 << 32).
            u_lo = s16(upper32_s & 0xFFFF)
            u_hi = s16(((upper32_s - u_lo) >> 16) & 0xFFFF)
            insts.append(encode_mem(0x09, rd, 31, u_hi, "LI"))
            insts.append(encode_mem(0x08, rd, rd, u_lo, "LI"))
        else:
            u_lo, u_hi = u_pair
            if u_hi != 0:
                insts.append(encode_mem(0x09, rd, 31, u_hi, "LI"))
            if u_lo != 0 or u_hi == 0:
                src = 31 if u_hi == 0 else rd
                insts.append(encode_mem(0x08, rd, src, u_lo, "LI"))
    insts.append(encode_opr_lit(0x12, rd, 32, 0x39, rd, "LI"))  # SLL rd, 32, rd
    if hi16_lo != 0:
        insts.append(encode_mem(0x09, rd, rd, hi16_lo, "LI"))
    if lo32_s != 0:
        insts.append(encode_mem(0x08, rd, rd, lo32_s, "LI"))
    return insts


class SourceLine:
    def __init__(self, path: str, lineno: int, raw: str, text: str):
        self.path = path
        self.lineno = lineno
        self.raw = raw
        self.text = text

    @property
    def loc(self) -> str:
        return f"{os.path.basename(self.path)}:{self.lineno}"


def preprocess_file(path: str, included_stack: Optional[Tuple[str, ...]] = None) -> List[SourceLine]:
    abs_path = os.path.abspath(path)
    stack = included_stack or ()
    if abs_path in stack:
        raise AsmError(f"Recursive include detected: {abs_path}")
    lines: List[SourceLine] = []
    with open(abs_path, "r", encoding="utf-8") as f:
        raw_lines = f.read().splitlines()
    base_dir = os.path.dirname(abs_path)
    for idx, raw in enumerate(raw_lines, 1):
        clean = strip_comment(raw).strip()
        if not clean:
            continue
        m_inc = re.match(r'^(?:\.include|#include)\s+"([^"]+)"\s*$', clean)
        if m_inc:
            inc_path = os.path.join(base_dir, m_inc.group(1))
            lines.extend(preprocess_file(inc_path, stack + (abs_path,)))
            continue
        lines.append(SourceLine(abs_path, idx, raw, clean))
    return lines


def _extract_labels(stmt: str) -> Tuple[List[str], str]:
    labels: List[str] = []
    rest = stmt.strip()
    while True:
        m = re.match(r"^([A-Za-z_.$][A-Za-z0-9_.$]*|[0-9]+):\s*(.*)$", rest)
        if not m:
            break
        labels.append(m.group(1))
        rest = m.group(2).strip()
    return labels, rest


def assemble(
    entry_path: str,
    default_base: int = 0,
    arch: str = "ev5",
    defines: Optional[Dict[str, int]] = None,
) -> Tuple[bytes, Dict[str, int], int, List[str]]:
    lines = preprocess_file(entry_path)
    syms: Dict[str, int] = dict(defines or {})
    defined_labels: set[str] = set()
    local_addrs: List[Tuple[int, int, int]] = []  # (stmt_idx, num, addr)

    def run_pass(pass_num: int) -> Tuple[bytearray, int, List[str]]:
        nonlocal local_addrs
        dot = default_base
        base_addr: Optional[int] = None
        buf = bytearray()
        pass_locals: List[Tuple[int, int, int]] = []
        listing: List[str] = []

        # Build fast lookup maps per statement index for pass 2
        fwd_map: List[Dict[int, int]] = []
        bwd_map: List[Dict[int, int]] = []
        if pass_num == 2:
            # Compute backward and forward closest local labels for each stmt_idx
            last_bwd: Dict[int, int] = {}
            bwd_map = [{} for _ in range(len(lines))]
            fwd_map = [{} for _ in range(len(lines))]
            by_idx: Dict[int, List[Tuple[int, int]]] = {}
            for s_idx, num, addr in local_addrs:
                by_idx.setdefault(s_idx, []).append((num, addr))
            for s_idx in range(len(lines)):
                for num, addr in by_idx.get(s_idx, []):
                    last_bwd[num] = addr
                bwd_map[s_idx] = dict(last_bwd)
            next_fwd: Dict[int, int] = {}
            for s_idx in range(len(lines) - 1, -1, -1):
                fwd_map[s_idx] = dict(next_fwd)
                for num, addr in by_idx.get(s_idx, []):
                    next_fwd[num] = addr

        def emit_bytes(b: bytes, addr: int) -> None:
            nonlocal base_addr
            if base_addr is None:
                base_addr = addr
            if addr < base_addr:
                raise AsmError(f"Address {addr:#x} precedes base {base_addr:#x}")
            off = addr - base_addr
            if off > len(buf):
                buf.extend(b"\x00" * (off - len(buf)))
            if off == len(buf):
                buf.extend(b)
            else:
                buf[off : off + len(b)] = b

        for s_idx, sl in enumerate(lines):
            labels, rest = _extract_labels(sl.text)
            for lbl in labels:
                if lbl.isdigit():
                    if pass_num == 1:
                        pass_locals.append((s_idx, int(lbl), dot))
                else:
                    if pass_num == 1:
                        if lbl in defined_labels:
                            raise AsmError(f"Duplicate label {lbl!r}", sl.loc)
                        defined_labels.add(lbl)
                    syms[lbl] = dot
            if not rest:
                continue

            parser = ExprParser(
                syms,
                dot,
                local_fwd=(fwd_map[s_idx] if pass_num == 2 else {}),
                local_bwd=(bwd_map[s_idx] if pass_num == 2 else {}),
                allow_unresolved=(pass_num == 1),
                loc=sl.loc,
                arch=arch,
            )

            # Assignment: sym = expr
            m_eq = re.match(r"^([A-Za-z_.$][A-Za-z0-9_.$]*)\s*=\s*(.+)$", rest)
            if m_eq:
                syms[m_eq.group(1)] = parser.eval(m_eq.group(2))
                continue

            parts = rest.split(None, 1)
            op_raw = parts[0]
            op = op_raw.upper()
            arg_str = parts[1].strip() if len(parts) > 1 else ""

            # Directives
            if op in (".TEXT", ".DATA", ".RODATA", ".GLOBL", ".GLOBAL", ".TYPE", ".SIZE", ".ARCH"):
                continue
            if op in (".EQU", ".SET"):
                args = split_args(arg_str)
                if len(args) != 2:
                    raise AsmError(f"{op} requires 2 arguments", sl.loc)
                syms[args[0].strip()] = parser.eval(args[1])
                continue
            if op == ".ORG":
                new_dot = parser.eval(arg_str)
                if new_dot < dot:
                    raise AsmError(f".org {new_dot:#x} < current PC {dot:#x}", sl.loc)
                if base_addr is None:
                    base_addr = new_dot
                dot = new_dot
                continue
            if op == ".ALIGN":
                # Power of 2 alignment (e.g. .align 14 -> 16KB; also accept byte count if >= 64? Standard GAS Alpha .align N = 2^N!)
                n = parser.eval(arg_str)
                align = (1 << n) if n < 32 else n
                dot = (dot + align - 1) & ~(align - 1)
                if base_addr is None:
                    base_addr = dot
                continue
            if op == ".BALIGN":
                align = parser.eval(arg_str)
                dot = (dot + align - 1) & ~(align - 1)
                if base_addr is None:
                    base_addr = dot
                continue
            if op == ".SPACE":
                args = split_args(arg_str)
                cnt = parser.eval(args[0])
                fill = parser.eval(args[1]) & 0xFF if len(args) > 1 else 0
                if pass_num == 2 and cnt > 0:
                    emit_bytes(bytes([fill]) * cnt, dot)
                dot += cnt
                continue
            if op == ".INCBIN":
                inc_name = arg_str.strip().strip('"').strip("'")
                inc_path = inc_name if os.path.isabs(inc_name) else os.path.normpath(os.path.join(os.path.dirname(sl.path), inc_name))
                with open(inc_path, "rb") as bf:
                    raw_inc = bf.read()
                if pass_num == 2 and raw_inc:
                    emit_bytes(raw_inc, dot)
                dot += len(raw_inc)
                continue
            if op == ".BYTE":
                args = split_args(arg_str)
                if pass_num == 2:
                    emit_bytes(bytes(parser.eval(a) & 0xFF for a in args), dot)
                dot += len(args)
                continue
            if op == ".WORD":
                args = split_args(arg_str)
                if pass_num == 2:
                    emit_bytes(b"".join(struct.pack("<H", parser.eval(a) & 0xFFFF) for a in args), dot)
                dot += 2 * len(args)
                continue
            if op in (".LONG", ".INT"):
                args = split_args(arg_str)
                if pass_num == 2:
                    emit_bytes(b"".join(struct.pack("<I", parser.eval(a) & 0xFFFFFFFF) for a in args), dot)
                dot += 4 * len(args)
                continue
            if op == ".QUAD":
                args = split_args(arg_str)
                if pass_num == 2:
                    emit_bytes(b"".join(struct.pack("<Q", parser.eval(a) & 0xFFFFFFFFFFFFFFFF) for a in args), dot)
                dot += 8 * len(args)
                continue
            if op in (".ASCII", ".ASCIZ"):
                raw_b = parse_c_string(arg_str, sl.loc)
                if op == ".ASCIZ":
                    raw_b += b"\x00"
                if pass_num == 2:
                    emit_bytes(raw_b, dot)
                dot += len(raw_b)
                continue

            # Enforce 4-byte instruction alignment
            if dot & 3:
                raise AsmError(
                    f"Misaligned instruction at {dot:#x} (must be 4-byte aligned; insert .balign 4 or .align 2)",
                    sl.loc,
                )

            args = split_args(arg_str) if arg_str else []
            words: List[int] = []

            if op == "NOP":
                words = [encode_opr_reg(0x11, 31, 31, 0x20, 31)]
            elif op == "CLR":
                if len(args) != 1:
                    raise AsmError("CLR requires 1 operand", sl.loc)
                rc = parse_ireg(args[0], sl.loc)
                words = [encode_opr_reg(0x11, 31, 31, 0x20, rc)]
            elif op == "MOV":
                if len(args) != 2:
                    raise AsmError("MOV requires 2 operands", sl.loc)
                rc = parse_ireg(args[1], sl.loc)
                src = args[0].strip()
                if src.lower() in INT_REGS:
                    rb = parse_ireg(src, sl.loc)
                    words = [encode_opr_reg(0x11, 31, rb, 0x20, rc)]
                else:
                    if src.startswith("#"):
                        src = src[1:]
                    val = parser.eval(src)
                    if pass_num == 1 and parser.unresolved:
                        words = [0] * 5
                    elif 0 <= val <= 255:
                        words = [encode_opr_lit(0x11, 31, val, 0x20, rc, sl.loc)]
                    else:
                        words = emit_li64(rc, val)
                    if pass_num == 1:
                        syms[f"__li_len_{s_idx}"] = len(words)
                    else:
                        need = syms.get(f"__li_len_{s_idx}", len(words))
                        if len(words) > need:
                            raise AsmError(f"MOV expansion grew from {need} to {len(words)} words", sl.loc)
                        while len(words) < need:
                            words.append(encode_opr_reg(0x11, 31, 31, 0x20, 31))
            elif op == "LI":
                if len(args) != 2:
                    raise AsmError("LI requires 2 operands (rd, expr)", sl.loc)
                rd = parse_ireg(args[0], sl.loc)
                val_s = args[1].strip()
                if val_s.startswith("#"):
                    val_s = val_s[1:]
                val = parser.eval(val_s)
                # Keep deterministic fixed instruction count between pass 1 & 2 if unresolved in pass 1:
                if pass_num == 1 and parser.unresolved:
                    words = [0] * 4
                else:
                    val_no_num = re.sub(r"0[xX][0-9a-fA-F_]+|0[bB][01_]+", "0", val_s)
                    expr_tokens = re.findall(r"[A-Za-z_.$][A-Za-z0-9_.$]*", val_no_num)
                    has_label_ref = any(
                        t not in ("0", ".")
                        and not (arch == "ev5" and t.upper() in EV5_IPRS)
                        and t not in syms
                        for t in expr_tokens
                    )
                    words = emit_li64(rd, val)
                    if pass_num == 1 and has_label_ref:
                        words = [0] * 4
                # Cache pass-1 reserved length by line index
                if pass_num == 1:
                    syms[f"__li_len_{s_idx}"] = len(words)
                else:
                    need = syms.get(f"__li_len_{s_idx}", len(words))
                    if len(words) > need:
                        raise AsmError(f"LI expansion grew from {need} to {len(words)} words", sl.loc)
                    while len(words) < need:
                        words.append(encode_opr_reg(0x11, 31, 31, 0x20, 31))
            elif op in MEM_OPS:
                if len(args) != 2:
                    raise AsmError(f"{op} requires 2 operands", sl.loc)
                ra = parse_freg(args[0], sl.loc) if op in FP_MEM_OPS else parse_ireg(args[0], sl.loc)
                disp, rb = parse_mem_op(args[1], parser, sl.loc)
                if pass_num == 1 and parser.unresolved:
                    disp = 0
                words = [encode_mem(MEM_OPS[op], ra, rb, disp, sl.loc)]
            elif op in JMP_OPS:
                # Formats: JMP ra,(rb),hint  or  JMP (rb)  or  RET (ra) / RET ra,(rb),hint / RET
                hint_op = JMP_OPS[op]
                if op == "RET" and len(args) == 0:
                    ra, rb, hint = 31, 26, 0
                elif len(args) == 1:
                    s0 = args[0].strip()
                    if s0.startswith("(") and s0.endswith(")"):
                        ra = 26 if op in ("JSR", "JSR_COROUTINE") else 31
                        rb = parse_ireg(s0[1:-1], sl.loc)
                    else:
                        ra = 31
                        rb = parse_ireg(s0, sl.loc)
                    hint = 0
                elif len(args) in (2, 3):
                    ra = parse_ireg(args[0], sl.loc)
                    m = re.match(r"^\(([^()]+)\)$", args[1].strip())
                    rb = parse_ireg(m.group(1) if m else args[1], sl.loc)
                    hint = parser.eval(args[2]) if len(args) == 3 else 0
                else:
                    raise AsmError(f"{op} bad operand count", sl.loc)
                words = [encode_jmp(hint_op, ra, rb, hint)]
            elif op in BR_OPS:
                if len(args) == 1 and op in ("BR", "BSR"):
                    ra = 31 if op == "BR" else 26
                    tgt = parser.eval(args[0])
                elif len(args) == 2:
                    ra = parse_freg(args[0], sl.loc) if op in FP_BR_OPS else parse_ireg(args[0], sl.loc)
                    tgt = parser.eval(args[1])
                else:
                    raise AsmError(f"{op} requires (ra, label) or (label)", sl.loc)
                if pass_num == 1:
                    tgt = dot + 4
                words = [encode_br(BR_OPS[op], ra, tgt, dot, sl.loc)]
            elif op in INT_OPR_3:
                if len(args) != 3:
                    raise AsmError(f"{op} requires 3 operands", sl.loc)
                opc, func = INT_OPR_3[op]
                ra = parse_ireg(args[0], sl.loc)
                rc = parse_ireg(args[2], sl.loc)
                mid = args[1].strip()
                if mid.lower() in INT_REGS:
                    rb = parse_ireg(mid, sl.loc)
                    words = [encode_opr_reg(opc, ra, rb, func, rc)]
                else:
                    if mid.startswith("#"):
                        mid = mid[1:]
                    lit = parser.eval(mid) if pass_num == 2 or not parser.unresolved else 0
                    words = [encode_opr_lit(opc, ra, lit, func, rc, sl.loc)]
            elif op in INT_OPR_2_UNARY:
                if len(args) != 2:
                    raise AsmError(f"{op} requires 2 operands", sl.loc)
                opc, func = INT_OPR_2_UNARY[op]
                rc = parse_ireg(args[1], sl.loc)
                src = args[0].strip()
                if src.lower() in INT_REGS:
                    rb = parse_ireg(src, sl.loc)
                    words = [encode_opr_reg(opc, 31, rb, func, rc)]
                else:
                    if src.startswith("#"):
                        src = src[1:]
                    lit = parser.eval(src) if pass_num == 2 or not parser.unresolved else 0
                    words = [encode_opr_lit(opc, 31, lit, func, rc, sl.loc)]
            elif op in MISC_0OP:
                words = [MISC_0OP[op]]
            elif op in MISC_RA_MEM:
                if len(args) != 1:
                    raise AsmError(f"{op} requires 1 operand", sl.loc)
                _, rb = parse_mem_op(args[0], parser, sl.loc)
                words = [MISC_RA_MEM[op] | (rb << 16)]
            elif op in MISC_RA_ONLY:
                if len(args) != 1:
                    raise AsmError(f"{op} requires 1 operand", sl.loc)
                ra = parse_ireg(args[0], sl.loc)
                words = [MISC_RA_ONLY[op] | (ra << 21)]
            elif op == "CALL_PAL":
                if len(args) != 1:
                    raise AsmError("CALL_PAL requires 1 operand", sl.loc)
                parg = args[0].strip()
                key = parg.upper().replace("/", "")
                if parg in syms:
                    fn = parser.eval(parg)
                elif key in CALL_PAL_CODES:
                    fn = CALL_PAL_CODES[key]
                else:
                    fn = parser.eval(parg)
                if fn < 0 or fn > 0x3FFFFFF:
                    raise AsmError(f"CALL_PAL code out of range: {fn:#x}", sl.loc)
                words = [fn]
            elif op in ("HW_MFPR", "HW_MTPR"):
                if len(args) not in (2, 3):
                    raise AsmError(f"{op} requires 2 or 3 operands (reg, ipr[, scbd])", sl.loc)
                reg = parse_ireg(args[0], sl.loc)
                ipr = parser.eval(args[1])
                scbd = parser.eval(args[2]) if len(args) == 3 else 0
                opc = 0x19 if op == "HW_MFPR" else 0x1D
                if pass_num == 1 and parser.unresolved:
                    ipr = 0
                    scbd = 0
                if arch == "ev6":
                    if ipr < 0 or ipr > 0xFF:
                        raise AsmError(f"EV6 {op} IPR index out of range (0..0xFF): {ipr:#x}", sl.loc)
                    if scbd < 0 or scbd > 0xFF:
                        raise AsmError(f"EV6 {op} scoreboard mask out of range (0..0xFF): {scbd:#x}", sl.loc)
                    if op == "HW_MFPR":
                        words = [(opc << 26) | (reg << 21) | (31 << 16) | (ipr << 8) | scbd]
                    else:
                        words = [(opc << 26) | (31 << 21) | (reg << 16) | (ipr << 8) | scbd]
                else:
                    if len(args) == 3:
                        raise AsmError(f"EV5 {op} does not accept a scoreboard operand", sl.loc)
                    if ipr < 0 or ipr > 0xFFFF:
                        raise AsmError(f"EV5 {op} IPR index out of range (0..0xFFFF): {ipr:#x}", sl.loc)
                    words = [(opc << 26) | (reg << 21) | (reg << 16) | ipr]
            elif op.startswith("HW_LD") or op.startswith("HW_ST"):
                if len(args) != 2:
                    raise AsmError(f"{op} requires 2 operands (ra, disp(rb))", sl.loc)
                base_op, _, mod_str = op.partition("/")
                opc = 0x1B if base_op == "HW_LD" else 0x1F
                flags = 0
                if arch == "ev6":
                    ev6_mods = {"P": 0x0000, "L": 0x0000, "Q": 0x1000, "V": 0x2000, "A": 0x4000, "C": 0x8000,
                                "PHYS": 0x0000, "LONG": 0x0000, "QUAD": 0x1000, "VIRT": 0x2000, "ALT": 0x4000, "LOCK": 0x8000}
                    if mod_str:
                        if "/" in mod_str or mod_str.upper() in ev6_mods:
                            for tok in mod_str.split("/"):
                                if tok.upper() not in ev6_mods:
                                    raise AsmError(f"Unknown EV6 HW_LD/HW_ST modifier /{tok}", sl.loc)
                                flags |= ev6_mods[tok.upper()]
                        else:
                            for ch in mod_str:
                                if ch.upper() not in ev6_mods:
                                    raise AsmError(f"Unknown EV6 HW_LD/HW_ST flag '{ch}' in {op}", sl.loc)
                                flags |= ev6_mods[ch.upper()]
                    ra = parse_ireg(args[0], sl.loc)
                    disp, rb = parse_mem_op(args[1], parser, sl.loc)
                    if pass_num == 1 and parser.unresolved:
                        disp = 0
                    if disp < -0x800 or disp > 0x7FF:
                        raise AsmError(f"EV6 HW_LD/HW_ST 12-bit displacement out of range (-2048..2047): {disp}", sl.loc)
                    words = [(opc << 26) | (ra << 21) | (rb << 16) | flags | (disp & 0xFFF)]
                else:
                    if mod_str:
                        # Support single-letter chains (/VQ, /V, /PQ, /A, /QL) or slash-separated words (/PHYS/QUAD)
                        if "/" in mod_str or len(mod_str) > 3 and mod_str.upper() in EV5_LD_ST_MODS:
                            for tok in mod_str.split("/"):
                                if tok not in EV5_LD_ST_MODS:
                                    raise AsmError(f"Unknown HW_LD/HW_ST modifier /{tok}", sl.loc)
                                flags |= EV5_LD_ST_MODS[tok]
                        else:
                            for ch in mod_str:
                                if ch not in EV5_LD_ST_MODS:
                                    raise AsmError(f"Unknown HW_LD/HW_ST flag '{ch}' in {op}", sl.loc)
                                flags |= EV5_LD_ST_MODS[ch]
                    ra = parse_ireg(args[0], sl.loc)
                    disp, rb = parse_mem_op(args[1], parser, sl.loc)
                    if pass_num == 1 and parser.unresolved:
                        disp = 0
                    if disp < -0x200 or disp > 0x1FF:
                        raise AsmError(f"HW_LD/HW_ST 10-bit displacement out of range (-512..511): {disp}", sl.loc)
                    words = [(opc << 26) | (ra << 21) | (rb << 16) | flags | (disp & 0x3FF)]
            elif op in ("HW_RET", "HW_RET_STALL", "HW_RET/STALL"):
                if len(args) != 1:
                    raise AsmError(f"{op} requires 1 operand ((rb))", sl.loc)
                rb_tok = args[0].strip()
                if rb_tok.startswith("(") and rb_tok.endswith(")"):
                    rb_tok = rb_tok[1:-1].strip()
                rb = parse_ireg(rb_tok, sl.loc)
                stall = 0x8000 if op != "HW_RET" else 0
                words = [(0x1E << 26) | (31 << 21) | (rb << 16) | stall]
            elif op in ("HW_REI", "HW_REI/S"):
                # [EV5HRM] Sec. 2.5 / alpha_ev5_pal.c: opcode 0x1E, bit 15=1 (0x8000), bit 14=HW_REI/S (0x4000)
                val = (0x1E << 26) | (0x1F << 21) | (0x1F << 16) | 0x8000
                if op == "HW_REI/S":
                    val |= 0x4000
                words = [val]
            else:
                raise AsmError(f"Unknown instruction or directive: {op_raw!r}", sl.loc)

            if pass_num == 2 and words:
                emit_bytes(b"".join(struct.pack("<I", w & 0xFFFFFFFF) for w in words), dot)
                hex_w = " ".join(f"{w:08X}" for w in words)
                listing.append(f"{dot:08X}: {hex_w:<20s}  {sl.text}")
            dot += 4 * len(words)

        if pass_num == 1:
            local_addrs = pass_locals
        return buf, (base_addr if base_addr is not None else default_base), listing

    run_pass(1)
    image, base_addr, listing = run_pass(2)
    return bytes(image), syms, base_addr, listing


def make_elf64_alpha(payload: bytes, load_pa: int, entry_pa: int) -> bytes:
    """Wrap raw payload as minimal ELF64 little-endian Alpha executable (EM_ALPHA=0x9026)."""
    ehdr_sz = 64
    phdr_sz = 56
    p_offset = 0x1000  # page-aligned payload offset
    e_hdr = struct.pack(
        "<16sHHIQQQIHHHHHH",
        b"\x7fELF\x02\x01\x01" + b"\x00" * 9,  # ELF64 LE
        2,              # ET_EXEC
        0x9026,         # EM_ALPHA
        1,              # EV_CURRENT
        entry_pa,       # e_entry
        ehdr_sz,        # e_phoff
        0,              # e_shoff
        0,              # e_flags
        ehdr_sz,        # e_ehsize
        phdr_sz,        # e_phentsize
        1,              # e_phnum
        0, 0, 0,
    )
    p_hdr = struct.pack(
        "<IIQQQQQQ",
        1,              # PT_LOAD
        7,              # PF_R|PF_W|PF_X
        p_offset,       # p_offset
        load_pa,        # p_vaddr
        load_pa,        # p_paddr
        len(payload),   # p_filesz
        len(payload),   # p_memsz
        0x4000,         # p_align
    )
    pad = b"\x00" * (p_offset - len(e_hdr) - len(p_hdr))
    return e_hdr + p_hdr + pad + payload


def main() -> int:
    ap = argparse.ArgumentParser(description="Clean-room DEC Alpha EV56 Macro Assembler")
    ap.add_argument("input", help="Top-level Alpha assembly file (.S)")
    ap.add_argument("-o", "--output", required=True, help="Output file path")
    ap.add_argument("--format", choices=("bin", "elf64"), default="bin", help="Output format")
    ap.add_argument("--base", default="0x400000", help="Default origin/load address")
    ap.add_argument("--entry-sym", default="_srm_entry", help="Entry symbol for ELF64")
    ap.add_argument("--arch", choices=("ev5", "ev6"), default="ev5", help="Target Alpha microarchitecture")
    ap.add_argument("--listing", help="Optional assembly listing output path")
    ap.add_argument("--symmap", help="Optional symbol map output path")
    ap.add_argument(
        "--def",
        dest="defines",
        action="append",
        default=[],
        metavar="NAME=VAL",
        help="Predefine integer symbol (repeatable; defaults to 1 if =VAL omitted)",
    )
    args = ap.parse_args()

    defines: Dict[str, int] = {}
    for item in args.defines:
        if "=" in item:
            name, val_s = item.split("=", 1)
            name = name.strip()
            if not re.match(r"^[A-Za-z_.$][A-Za-z0-9_.$]*$", name):
                ap.error(f"Invalid --def symbol name: {name!r}")
            try:
                defines[name] = int(val_s.strip(), 0)
            except ValueError as exc:
                ap.error(f"Invalid --def value for {name!r}: {val_s!r} ({exc})")
        else:
            name = item.strip()
            if not re.match(r"^[A-Za-z_.$][A-Za-z0-9_.$]*$", name):
                ap.error(f"Invalid --def symbol name: {name!r}")
            defines[name] = 1

    default_base = int(args.base, 0)
    data, syms, actual_base, listing = assemble(
        args.input, default_base=default_base, arch=args.arch, defines=defines
    )

    out_dir = os.path.dirname(os.path.abspath(args.output))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)

    if args.format == "elf64":
        entry_pa = syms.get(args.entry_sym, actual_base)
        out_bytes = make_elf64_alpha(data, actual_base, entry_pa)
    else:
        out_bytes = data

    with open(args.output, "wb") as f:
        f.write(out_bytes)

    if args.listing:
        with open(args.listing, "w", encoding="utf-8") as f:
            f.write("\n".join(listing) + "\n")
    if args.symmap:
        with open(args.symmap, "w", encoding="utf-8") as f:
            for k in sorted(k for k in syms if not k.startswith("__li_len_")):
                f.write(f"{syms[k]:016X}  {k}\n")

    print(f"Assembled {args.input} -> {args.output} ({len(out_bytes)} bytes, base=0x{actual_base:X})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
