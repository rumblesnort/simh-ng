#!/usr/bin/env python3
# test_mips_asm.py: Unit & negative regression tests for mips_asm.py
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

from __future__ import annotations

import os
import struct
import subprocess
import sys
import tempfile
import unittest

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
ASM_PATH = os.path.join(FW_DIR, "tools", "mips_asm.py")


def run_asm(
    src_text: str,
    *,
    base: str = "0xBFC00000",
    extra_args: list[str] | None = None,
    extra_files: dict[str, str] | None = None,
) -> tuple[int, bytes, str, str, dict[str, int], str]:
    with tempfile.TemporaryDirectory(prefix="test_mips_asm_") as td:
        src_path = os.path.join(td, "test.S")
        out_path = os.path.join(td, "test.bin")
        map_path = os.path.join(td, "test.map")
        lst_path = os.path.join(td, "test.lst")
        with open(src_path, "w", encoding="utf-8") as f:
            f.write(src_text)
        if extra_files:
            for rel, content in extra_files.items():
                p = os.path.join(td, rel)
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "w", encoding="utf-8") as f:
                    f.write(content)

        cmd = [
            sys.executable,
            ASM_PATH,
            src_path,
            "-o",
            out_path,
            "--base",
            base,
            "--symmap",
            map_path,
            "--listing",
            lst_path,
        ]
        if extra_args:
            cmd.extend(extra_args)

        res = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
        data = b""
        syms: dict[str, int] = {}
        lst = ""
        if res.returncode == 0:
            with open(out_path, "rb") as f:
                data = f.read()
            if os.path.exists(map_path):
                with open(map_path, "r", encoding="utf-8") as f:
                    for line in f:
                        parts = line.strip().split()
                        if len(parts) == 2:
                            syms[parts[1]] = int(parts[0], 16)
            if os.path.exists(lst_path):
                with open(lst_path, "r", encoding="utf-8") as f:
                    lst = f.read()
        return res.returncode, data, res.stdout, res.stderr, syms, lst


class TestMipsAsmNegative(unittest.TestCase):
    def assertFails(self, src: str, expected_substr: str = "", **kwargs):
        rc, _, _, stderr, _, _ = run_asm(src, **kwargs)
        self.assertNotEqual(rc, 0, f"Expected assembler failure, but succeeded:\n{src}")
        self.assertNotIn("Traceback", stderr, f"Raw Python traceback on stderr:\n{stderr}")
        if expected_substr:
            self.assertIn(expected_substr.lower(), stderr.lower(), f"stderr was:\n{stderr}")

    def test_andi_negative_imm(self):
        self.assertFails("andi $t0, $t1, -1\n", "unsigned 16-bit")
        self.assertFails("andi $t0, $t1, ~1\n", "unsigned 16-bit")

    def test_andi_over_range_imm(self):
        self.assertFails("andi $t0, $t1, 0x10000\n", "unsigned 16-bit")
        self.assertFails("ori $t0, $t1, 65536\n", "unsigned 16-bit")
        self.assertFails("lui $t0, 0x10000\n", "unsigned 16-bit")

    def test_signed_addiu_overflow(self):
        self.assertFails("addiu $t0, $t1, 32768\n", "signed 16-bit")
        self.assertFails("addiu $t0, $t1, -32769\n", "signed 16-bit")
        self.assertFails("lw $t0, 0x8000($t1)\n", "signed 16-bit")

    def test_shift_amount_out_of_range(self):
        self.assertFails("sll $t0, $t1, 32\n", "shift amount")
        self.assertFails("srl $t0, $t1, -1\n", "shift amount")

    def test_branch_out_of_range(self):
        src = "beq $zero, $zero, far\nnop\n.space 131080\nfar:\nnop\n"
        self.assertFails(src, "out of range")

    def test_branch_misaligned_target(self):
        src = "b bad\nnop\n.byte 1\nbad:\n.align 2\nnop\n"
        self.assertFails(src, "misaligned")

    def test_jump_outside_256mb_region(self):
        self.assertFails("j 0x80000000\nnop\n", "256 mb", base="0xBFC00000")
        self.assertFails("j 0xBFC00002\nnop\n", "misaligned", base="0xBFC00000")

    def test_unaligned_instruction_after_byte(self):
        self.assertFails(".byte 0x42\nnop\n", "unaligned instruction")

    def test_duplicate_label(self):
        self.assertFails("foo:\nnop\nfoo:\nnop\n", "duplicate label")

    def test_undefined_symbol(self):
        self.assertFails("li $t0, no_such_symbol\n", "undefined symbol")
        self.assertFails("b no_such_target\nnop\n", "undefined symbol")

    def test_org_backwards(self):
        self.assertFails(".org 0xBFC00010\nnop\n.org 0xBFC00008\n", ".org")

    def test_bad_operand_arity(self):
        self.assertFails("addiu $t0, $t1\n", "expects 3 operand")
        self.assertFails("nop $t0\n", "expects 0 operand")
        self.assertFails("cache 0x10\n", "expects 2 operand")

    def test_include_cycle(self):
        self.assertFails(
            '.include "a.inc"\n',
            "cycle",
            extra_files={"a.inc": '.include "b.inc"\n', "b.inc": '.include "a.inc"\n'},
        )


class TestMipsAsmPositive(unittest.TestCase):
    def test_string_preserves_hash_and_slashes(self):
        src = (
            '.asciiz "Welcome08#" # trailing comment\n'
            '.asciiz "http://host/path" // trailing slash comment\n'
            ".align 2\n"
            "nop\n"
        )
        rc, data, _, stderr, _, _ = run_asm(src)
        self.assertEqual(rc, 0, stderr)
        self.assertEqual(data[:11], b"Welcome08#\x00")
        self.assertEqual(data[11:28], b"http://host/path\x00")
        # 28 bytes is already 4-byte aligned, followed by nop (4 zero bytes)
        self.assertEqual(data[28:32], b"\x00\x00\x00\x00")

    def test_hi_lo_compound_expressions(self):
        src = (
            ".equ SYM_POS, 0x80011234\n"
            ".equ SYM_NEG, 0x80018004\n"
            "lui   $t0, %hi(SYM_POS) + 1\n"
            "addiu $t0, $t0, %lo(SYM_POS)\n"
            "lui   $t1, %hi(SYM_NEG)\n"
            "addiu $t1, $t1, %lo(SYM_NEG)\n"
        )
        rc, data, _, stderr, _, _ = run_asm(src)
        self.assertEqual(rc, 0, stderr)
        words = struct.unpack("<4I", data)
        # %hi(0x80011234) = 0x8001, + 1 = 0x8002
        self.assertEqual(words[0] & 0xFFFF, 0x8002)
        self.assertEqual(words[1] & 0xFFFF, 0x1234)
        # %hi(0x80018004) = (0x80018004 + 0x8000) >> 16 = 0x8002
        # %lo(0x80018004) = -32764 (0x8004)
        self.assertEqual(words[2] & 0xFFFF, 0x8002)
        self.assertEqual(words[3] & 0xFFFF, 0x8004)

    def test_include_directive_and_file_line_tracking(self):
        src = '.include "defs.inc"\nstart:\nli $t0, INC_VAL\n'
        rc, data, _, stderr, syms, lst = run_asm(
            src,
            extra_files={"defs.inc": ".equ INC_VAL, 0x1234\n"},
        )
        self.assertEqual(rc, 0, stderr)
        self.assertEqual(syms["INC_VAL"], 0x1234)
        self.assertEqual(struct.unpack("<I", data)[0], 0x24081234)  # addiu $t0, $zero, 0x1234
        self.assertIn("test.S:3:", lst)

        # Verify error inside included file reports included filename + line number
        rc2, _, _, stderr2, _, _ = run_asm(
            '.include "bad.inc"\n',
            extra_files={"bad.inc": "nop\nandi $t0, $t1, -5\n"},
        )
        self.assertNotEqual(rc2, 0)
        self.assertIn("bad.inc:2:", stderr2)

    def test_forward_ref_li_size_invariance(self):
        # Forward-ref .equ resolving to a small constant (42) must NOT shrink in Pass 2
        # and shift downstream labels.
        src = (
            "start:\n"
            "    li   $t0, FWD_SMALL\n"
            "after:\n"
            "    b    after\n"
            "    nop\n"
            ".equ FWD_SMALL, 42\n"
        )
        rc, data, _, stderr, syms, _ = run_asm(src, base="0xBFC00000")
        self.assertEqual(rc, 0, stderr)
        # start @ 0xBFC00000 (2 words: lui + ori), after @ 0xBFC00008, nop @ 0xBFC0000C
        self.assertEqual(syms["after"], 0xBFC00008)
        self.assertEqual(len(data), 16)
        w0, w1, w2, w3 = struct.unpack("<4I", data)
        # lui $t0, 0; ori $t0, $t0, 42
        self.assertEqual(w0, (0x0F << 26) | (8 << 16))
        self.assertEqual(w1, (0x0D << 26) | (8 << 21) | (8 << 16) | 42)
        # b after -> offset = (0xBFC00008 - 0xBFC0000C) >> 2 = -1 (0xFFFF)
        self.assertEqual(w2, (0x04 << 26) | 0xFFFF)
        self.assertEqual(w3, 0)

    def test_cache_bgtu_bleu_and_local_labels(self):
        src = (
            "1:\n"
            "    cache 0x15, -16($a0)\n"
            "    bgtu  $t0, $t1, 1f\n"
            "    nop\n"
            "    bleu  $t0, $t1, 1b\n"
            "    nop\n"
            "1:\n"
            "    nop\n"
        )
        rc, data, _, stderr, _, lst = run_asm(src, base="0xBFC00000")
        self.assertEqual(rc, 0, stderr)
        words = struct.unpack(f"<{len(data) // 4}I", data)
        # cache 0x15, -16($a0): op=0x2F, rs=$a0(4), rt=0x15, imm=-16(0xFFF0)
        self.assertEqual(words[0], (0x2F << 26) | (4 << 21) | (0x15 << 16) | 0xFFF0)
        # bgtu $t0(8), $t1(9), 1f (PC 0x04+0x08 -> target 0x1C): sltu $at, $t1, $t0; bne $at, $zero, +4
        self.assertEqual(words[1], (9 << 21) | (8 << 16) | (1 << 11) | 0x2B)
        self.assertEqual(words[2], (0x05 << 26) | (1 << 21) | 4)
        # words[3] = nop
        # bleu $t0(8), $t1(9), 1b (PC 0x10+0x14 -> target 0x00): sltu $at, $t1, $t0; beq $at, $zero, -6
        self.assertEqual(words[4], (9 << 21) | (8 << 16) | (1 << 11) | 0x2B)
        self.assertEqual(words[5], (0x04 << 26) | (1 << 21) | ((-6) & 0xFFFF))
        self.assertIn("cache 0x15, -16($a0)", lst)

    def test_big_endian_encoding(self):
        rc, data, _, stderr, _, _ = run_asm("addiu $v0, $zero, 1\n", extra_args=["--big-endian"])
        self.assertEqual(rc, 0, stderr)
        self.assertEqual(struct.unpack(">I", data)[0], 0x24020001)

    def test_mips4_and_r10k_encodings(self):
        src = (
            "    movz $t0, $t1, $t2\n"
            "    movn $t3, $t4, $t5\n"
            "    pref 0x1E, 64($a0)\n"
            "    dmfc0 $v0, $framemask\n"
            "    dmtc0 $v0, $framemask\n"
            "    dsll32 $a1, $a2, 16\n"
        )
        rc, data, _, stderr, _, _ = run_asm(src, extra_args=["--big-endian"])
        self.assertEqual(rc, 0, stderr)
        words = struct.unpack(f">{len(data) // 4}I", data)
        self.assertEqual(words[0], (9 << 21) | (10 << 16) | (8 << 11) | 0x0A)   # movz
        self.assertEqual(words[1], (12 << 21) | (13 << 16) | (11 << 11) | 0x0B) # movn
        self.assertEqual(words[2], (0x33 << 26) | (4 << 21) | (0x1E << 16) | 64) # pref
        self.assertEqual(words[3], (0x10 << 26) | (1 << 21) | (2 << 16) | (21 << 11)) # dmfc0 framemask
        self.assertEqual(words[4], (0x10 << 26) | (5 << 21) | (2 << 16) | (21 << 11)) # dmtc0 framemask
        self.assertEqual(words[5], (6 << 16) | (5 << 11) | (16 << 6) | 0x3C) # dsll32

    def test_pref_hint_out_of_range(self):
        rc, _, _, stderr, _, _ = run_asm("pref 32, 0($a0)\n")
        self.assertNotEqual(rc, 0)
        self.assertIn("pref hint out of range", stderr)


if __name__ == "__main__":
    unittest.main()
