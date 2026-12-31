#!/usr/bin/env python3
# test_alpha_asm.py: Unit & negative tests for alpha_asm.py
#
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Unit and negative regression tests for alpha/PALcode/tools/alpha_asm.py."""

from __future__ import annotations

import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
TOOLS_DIR = os.path.normpath(os.path.join(SCRIPT_DIR, "..", "tools"))
ASM_PATH = os.path.join(TOOLS_DIR, "alpha_asm.py")
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import alpha_asm  # noqa: E402


def sim_alpha_li(insts: list[int], rd: int) -> int:
    """Execute Alpha LDA/LDAH/SLL/BIS instruction sequence and return R[rd]."""
    regs = [0] * 32
    for word in insts:
        op = (word >> 26) & 0x3F
        ra = (word >> 21) & 0x1F
        rb = (word >> 16) & 0x1F
        disp = word & 0xFFFF
        if disp & 0x8000:
            disp -= 0x10000
        if op == 0x08:  # LDA
            val = (regs[rb] + disp) & 0xFFFFFFFFFFFFFFFF
            if ra != 31:
                regs[ra] = val
        elif op == 0x09:  # LDAH
            val = (regs[rb] + (disp << 16)) & 0xFFFFFFFFFFFFFFFF
            if ra != 31:
                regs[ra] = val
        elif op == 0x12 and ((word >> 5) & 0x7F) == 0x39 and ((word >> 12) & 1):  # SLL lit
            lit = (word >> 13) & 0xFF
            rc = word & 0x1F
            val = (regs[ra] << (lit & 63)) & 0xFFFFFFFFFFFFFFFF
            if rc != 31:
                regs[rc] = val
        elif op == 0x11 and ((word >> 5) & 0x7F) == 0x20:  # BIS
            rc = word & 0x1F
            b = ((word >> 13) & 0xFF) if ((word >> 12) & 1) else regs[rb]
            if rc != 31:
                regs[rc] = (regs[ra] | b) & 0xFFFFFFFFFFFFFFFF
        else:
            raise AssertionError(f"Unexpected opcode in emit_li64: op={op:#x} word={word:#010x}")
    return regs[rd]


class TestAlphaAsm(unittest.TestCase):
    def _run_asm(self, src: str, extra_args: list[str] | None = None) -> tuple[subprocess.CompletedProcess, bytes]:
        with tempfile.TemporaryDirectory(prefix="alpha_asm_test_") as td:
            src_path = os.path.join(td, "test.S")
            out_path = os.path.join(td, "test.bin")
            with open(src_path, "w", encoding="utf-8") as f:
                f.write(src)
            cmd = [sys.executable, ASM_PATH, src_path, "-o", out_path, "--base", "0x10000"]
            if extra_args:
                cmd.extend(extra_args)
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
            data = b""
            if proc.returncode == 0 and os.path.exists(out_path):
                with open(out_path, "rb") as f:
                    data = f.read()
            return proc, data

    def test_reject_out_of_range_mem_disp(self) -> None:
        for bad_line in (
            "LDQ $1, 0x8000($2)\n",
            "STQ $1, 0xFFFF($2)\n",
            "LDA $1, 0x8000($31)\n",
            "LDAH $1, 0x8000($31)\n",
            "LDQ $1, -0x8001($2)\n",
        ):
            with self.subTest(line=bad_line.strip()):
                proc, _ = self._run_asm(bad_line)
                self.assertNotEqual(proc.returncode, 0, f"Expected error for {bad_line!r}")

    def test_accept_signed_mem_disp_bounds(self) -> None:
        src = (
            "LDQ $1, -0x8000($2)\n"
            "LDQ $1, 0x7FFF($2)\n"
            "LDA $1, -0x8000($31)\n"
            "LDAH $1, 0x7FFF($31)\n"
        )
        proc, data = self._run_asm(src)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(len(data), 16)

    def test_reject_duplicate_label(self) -> None:
        src = (
            "dup_lbl:\n"
            "    NOP\n"
            "dup_lbl:\n"
            "    NOP\n"
        )
        proc, _ = self._run_asm(src)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("Duplicate label", proc.stderr)

    def test_reject_duplicate_label_same_addr(self) -> None:
        src = (
            "same_lbl:\n"
            "same_lbl:\n"
            "    NOP\n"
        )
        proc, _ = self._run_asm(src)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("Duplicate label", proc.stderr)

    def test_reject_misaligned_instruction(self) -> None:
        src = (
            ".byte 0xAA\n"
            "NOP\n"
        )
        proc, _ = self._run_asm(src)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("Misaligned instruction", proc.stderr)

    def test_accept_aligned_after_byte(self) -> None:
        src = (
            ".byte 0xAA\n"
            ".balign 4\n"
            "NOP\n"
        )
        proc, data = self._run_asm(src)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(len(data), 8)

    def test_reject_out_of_range_ipr_and_scbd(self) -> None:
        cases = [
            ("HW_MFPR $1, 0x10000\n", ["--arch", "ev5"]),
            ("HW_MTPR $1, -1\n", ["--arch", "ev5"]),
            ("HW_MFPR $1, 0x100, 1\n", ["--arch", "ev5"]),
            ("HW_MFPR $1, 0x100\n", ["--arch", "ev6"]),
            ("HW_MTPR $1, -1\n", ["--arch", "ev6"]),
            ("HW_MFPR $1, 0x40, 0x100\n", ["--arch", "ev6"]),
            ("HW_MTPR $1, 0x40, -1\n", ["--arch", "ev6"]),
            # EV5_IPRS must not resolve implicitly in --arch ev6 mode
            ("HW_MFPR $1, EV5_IPL\n", ["--arch", "ev6"]),
            ("HW_MFPR $1, ICSR\n", ["--arch", "ev6"]),
        ]
        for src, flags in cases:
            with self.subTest(src=src.strip(), flags=flags):
                proc, _ = self._run_asm(src, flags)
                self.assertNotEqual(proc.returncode, 0, f"Expected error for {src!r} {flags}")

    def test_mov_forward_ref_pass_invariance(self) -> None:
        src = (
            "start:\n"
            "    MOV fwd_target, $1\n"
            "    MOV fwd_small, $2\n"
            "after:\n"
            "    NOP\n"
            "fwd_target:\n"
            "    NOP\n"
            ".equ fwd_small, 7\n"
        )
        proc, data = self._run_asm(src)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        # 5 words for fwd_target + 5 words for fwd_small + 2 NOPs = 12 words (48 bytes)
        self.assertEqual(len(data), 48)
        words = list(struct.unpack("<12I", data))
        # fwd_target is at 0x10000 + 11*4 = 0x1002C
        self.assertEqual(sim_alpha_li(words[0:5], 1), 0x1002C)
        self.assertEqual(sim_alpha_li(words[5:10], 2), 7)

    def test_cli_def_flag(self) -> None:
        src = (
            "LI $1, FOO\n"
            "LI $2, BAR\n"
            "LI $3, FLAG_ONLY\n"
        )
        proc, data = self._run_asm(src, ["--def", "FOO=0x1234", "--def", "BAR=-16", "--def", "FLAG_ONLY"])
        self.assertEqual(proc.returncode, 0, proc.stderr)
        words = list(struct.unpack(f"<{len(data)//4}I", data))
        self.assertEqual(len(words), 3)
        self.assertEqual(sim_alpha_li([words[0]], 1), 0x1234)
        self.assertEqual(sim_alpha_li([words[1]], 2), (-16) & 0xFFFFFFFFFFFFFFFF)
        self.assertEqual(sim_alpha_li([words[2]], 3), 1)

    def test_quote_aware_comment_stripping(self) -> None:
        src = '.asciz "Welcome08#;not_a_comment//still_str"\n'
        proc, data = self._run_asm(src)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(data, b"Welcome08#;not_a_comment//still_str\x00")

    def test_emit_li64_exhaustive_boundaries(self) -> None:
        # Critical 32-bit and 64-bit corner values including 0x7FFF8000..0x7FFFFFFF
        edge_values = [
            0, 1, 0x7FFF, 0x8000, 0xFFFF,
            0x7FFF7FFF, 0x7FFF8000, 0x7FFF8001, 0x7FFFFFFE, 0x7FFFFFFF,
            0x80000000, 0x80000001, 0xFFFF7FFF, 0xFFFF8000, 0xFFFFFFFF,
            0x7FFF800000000000, 0x7FFF800000000001, 0x7FFF80007FFF8000,
            0x7FFF800080000000, 0x7FFF800080008000, 0x7FFF8000FFFFFFFF,
            0x7FFFFFFF00000000, 0x7FFFFFFF7FFF8000, 0x7FFFFFFF80000000,
            0x7FFFFFFF80008000, 0x7FFFFFFFFFFFFFFF,
            0x8000000000000000, 0x800000007FFF8000, 0x8000000080000000,
            0xFFFF7FFF7FFF8000, 0xFFFF80007FFF8000, 0xFFFFFFFF7FFF8000,
            0xFFFFFFFF80000000, 0xFFFFFFFFFFFFFFFF,
            0x0001000100010001, 0x123456789ABCDEF0, 0xFFFFFC0000000000,
        ]
        # Full 8^4 = 4,096 cross-product of 16-bit signed/unsigned boundary limbs
        limbs = (0x0000, 0x0001, 0x7FFE, 0x7FFF, 0x8000, 0x8001, 0xFFFE, 0xFFFF)
        for a in limbs:
            for b in limbs:
                for c in limbs:
                    for d in limbs:
                        edge_values.append((a << 48) | (b << 32) | (c << 16) | d)

        rng = random.Random(0xA1FA64)
        for _ in range(2000):
            edge_values.append(rng.getrandbits(64))

        for val in edge_values:
            insts = alpha_asm.emit_li64(1, val)
            self.assertLessEqual(len(insts), 5, f"emit_li64({val:#018x}) emitted {len(insts)} insns")
            got = sim_alpha_li(insts, 1)
            self.assertEqual(got, val, f"emit_li64({val:#018x}) simulated to {got:#018x}")


if __name__ == "__main__":
    unittest.main()
