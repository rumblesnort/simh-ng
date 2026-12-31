#!/usr/bin/env python3
# test_sparc_asm.py: Unit & negative tests for sparc_asm.py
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

import os
import struct
import subprocess
import sys
import tempfile

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
TOOLS_DIR = os.path.join(FW_DIR, "tools")
ASM_PATH = os.path.join(TOOLS_DIR, "sparc_asm.py")
sys.path.insert(0, TOOLS_DIR)

import sparc_asm  # noqa: E402


def run_cli(src, base="0x1000", extra_args=None):
    with tempfile.TemporaryDirectory() as td:
        in_p = os.path.join(td, "in.S")
        out_p = os.path.join(td, "out.bin")
        with open(in_p, "w") as f:
            f.write(src)
        cmd = [sys.executable, ASM_PATH, in_p, "-o", out_p, "--base", base]
        if extra_args:
            cmd.extend(extra_args)
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
        data = open(out_p, "rb").read() if (proc.returncode == 0 and os.path.exists(out_p)) else b""
        return proc.returncode, data, proc.stdout, proc.stderr


def assert_fails(name, src, expected_substr, base="0x1000"):
    rc, _, _, err = run_cli(src, base=base)
    assert rc != 0, f"[{name}] unexpectedly succeeded!"
    assert expected_substr.lower() in err.lower(), (
        f"[{name}] stderr missing {expected_substr!r}: {err!r}"
    )
    print(f"[PASS] neg_{name}")


def words_of(data):
    assert len(data) % 4 == 0
    return list(struct.unpack(f">{len(data) // 4}I", data))


def main():
    # ==================== Negative Tests ====================
    assert_fails("simm13_overflow", "add %o1, 5000, %o2\n", "simm13")
    assert_fails("simm13_underflow", "add %o1, -4097, %o2\n", "simm13")
    assert_fails("sethi_overflow", "sethi 0x400000, %o0\n", "imm22")
    assert_fails("ba_out_of_range", "ba 0x4000000\nnop\n", "disp22", base="0x1000")
    assert_fails("bpcc_out_of_range", "be %xcc, 0x400000\nnop\n", "disp19", base="0x1000")
    assert_fails("bpr_out_of_range", "brz %o0, 0x40000\nnop\n", "disp16", base="0x1000")
    assert_fails("branch_unaligned", "ba 0x1002\nnop\n", "aligned", base="0x1000")
    assert_fails("call_unaligned", "call 0x1002\nnop\n", "aligned", base="0x1000")
    assert_fails("org_overlap", ".org 0x1000\nnop\nnop\n.org 0x1004\nnop\n", "backwards", base="0x1000")
    assert_fails("sll_neg_shift", "sll %o0, -1, %o0\n", "shift count")
    assert_fails("sll_32_shift", "sll %o0, 32, %o0\n", "shift count")
    assert_fails("sllx_64_shift", "sllx %o0, 64, %o0\n", "shift count")
    assert_fails("dup_label", "foo:\nnop\nfoo:\nnop\n", "duplicate label")
    assert_fails("unaligned_insn", '.byte 1\nnop\n', "unaligned instruction")
    assert_fails("bad_align_nonpow2", ".align 3\nnop\n", "power of 2")
    assert_fails("set_over_32bit", "set 0x100000000, %o0\n", "32-bit range")
    assert_fails("asi_overflow", "ldxa [%o0] 0x100, %o1\n", "asi")
    assert_fails("bad_arity", "add %o0, %o1\n", "expects 3 operand")
    assert_fails("bicc_pred_rejected", "be,pt 0x1000\nnop\n", "%icc/%xcc")

    # Circular .include detection
    with tempfile.TemporaryDirectory() as td:
        a_p = os.path.join(td, "a.S")
        b_p = os.path.join(td, "b.S")
        with open(a_p, "w") as f:
            f.write('.include "b.S"\n')
        with open(b_p, "w") as f:
            f.write('.include "a.S"\n')
        out_p = os.path.join(td, "out.bin")
        proc = subprocess.run(
            [sys.executable, ASM_PATH, a_p, "-o", out_p, "--base", "0x1000"],
            capture_output=True, text=True, timeout=15,
        )
        assert proc.returncode != 0 and "circular" in proc.stderr.lower(), proc.stderr
        print("[PASS] neg_circular_include")

    # ==================== Positive Tests ====================
    # 1. membar #Sync and compound masks
    rc, data, _, err = run_cli(
        "membar #Sync\n"
        "membar #LoadLoad | #StoreStore\n"
        "membar #MemIssue | #Lookaside\n"
        "stbar\n"
    )
    assert rc == 0, err
    w = words_of(data)
    assert w[0] == 0x8143E040, f"membar #Sync: {w[0]:#x}"
    assert w[1] == 0x8143E009, f"membar #LoadLoad|#StoreStore: {w[1]:#x}"
    assert w[2] == 0x8143E030, f"membar #MemIssue|#Lookaside: {w[2]:#x}"
    assert w[3] == 0x8143C000, f"stbar: {w[3]:#x}"
    print("[PASS] pos_membar")

    # 2. set 0xE0000000 (unsigned 32-bit allowed) + setx 64-bit
    rc, data, _, err = run_cli(
        "set 0xE0000000, %o0\n"
        "set -1, %o1\n"
        "setx 0x1FFF0070000, %g1, %o2\n"
    )
    assert rc == 0, err
    w = words_of(data)
    assert w[0] == ((0 << 30) | (8 << 25) | (4 << 22) | (0xE0000000 >> 10))
    assert w[1] == ((2 << 30) | (8 << 25) | (2 << 19) | (8 << 14) | (1 << 13) | 0)
    assert len(w) == 10  # 2 + 2 + 6
    print("[PASS] pos_set_and_setx")

    # 3. Parenthesized & precedence expressions (a - (b + c), shifts, bitwise)
    rc, data, _, err = run_cli(
        ".equ A, 100\n"
        ".equ B, 20\n"
        ".equ C, 5\n"
        ".word A - (B + C)\n"
        ".word (1 << 4) | (3 & 6)\n"
        ".word ~0 & 0xFF\n"
        "add %o0, A - (B + C), %o1\n"
    )
    assert rc == 0, err
    w = words_of(data)
    assert w[0] == 75
    assert w[1] == 18
    assert w[2] == 0xFF
    assert (w[3] & 0x1FFF) == 75
    print("[PASS] pos_expr_parser")

    # 4. Branch prediction ,pt / ,pn on BPcc and BPr + numeric local labels
    rc, data, _, err = run_cli(
        "1:\n"
        "be,pt %xcc, 1f\n"
        "nop\n"
        "be,pn %xcc, 1b\n"
        "nop\n"
        "brz,a,pn %o0, 1f\n"
        "nop\n"
        "1:\n"
        "nop\n"
    )
    assert rc == 0, err
    w = words_of(data)
    # w[0]: be,pt %xcc, +6 words -> p=1 (bit 19)
    assert ((w[0] >> 19) & 1) == 1 and (w[0] & 0x7FFFF) == 6, f"{w[0]:#x}"
    # w[2]: be,pn %xcc, -2 words -> p=0 (bit 19)
    assert ((w[2] >> 19) & 1) == 0 and (w[2] & 0x7FFFF) == (0x7FFFF & -2), f"{w[2]:#x}"
    # w[4]: brz,a,pn %o0, +2 words -> a=1 (bit 29), p=0 (bit 19)
    assert ((w[4] >> 29) & 1) == 1 and ((w[4] >> 19) & 1) == 0 and (w[4] & 0x3FFF) == 2, f"{w[4]:#x}"
    print("[PASS] pos_branch_pred_and_local_labels")

    # 5. cas / casx / casa / casxa + movcc / movr
    rc, data, _, err = run_cli(
        "cas [%o0], %o1, %o2\n"
        "casx [%o0], %o1, %o2\n"
        "casa [%o0] 0x80, %o1, %o2\n"
        "casxa [%o0] %asi, %o1, %o2\n"
        "move %xcc, 42, %o0\n"
        "movrnz %o1, %o2, %o3\n"
    )
    assert rc == 0, err
    w = words_of(data)
    # cas == casa [rs1] 0x80, rs2, rd
    assert w[0] == w[2], f"cas {w[0]:#x} != casa 0x80 {w[2]:#x}"
    assert ((w[1] >> 19) & 0x3F) == 0x3E and ((w[1] >> 5) & 0xFF) == 0x80
    assert ((w[3] >> 19) & 0x3F) == 0x3E and ((w[3] >> 13) & 1) == 1
    assert ((w[4] >> 19) & 0x3F) == 0x2C and (w[4] & 0x7FF) == 42
    assert ((w[5] >> 19) & 0x3F) == 0x2F and ((w[5] >> 10) & 7) == 5
    print("[PASS] pos_casx_movcc_movr")

    # 6. --def, --listing, --symmap, and '#' inside quoted string
    with tempfile.TemporaryDirectory() as td:
        lst_p = os.path.join(td, "out.lst")
        sym_p = os.path.join(td, "out.sym")
        rc, data, _, err = run_cli(
            "start:\n"
            "mov MYVAL, %o0\n"
            'lbl_str: .asciz "Welcome08#"\n',
            extra_args=["--def", "MYVAL=77", "--listing", lst_p, "--symmap", sym_p],
        )
        assert rc == 0, err
        assert b"Welcome08#\x00" in data, f"hash in string corrupted: {data!r}"
        lst = open(lst_p).read()
        sym = open(sym_p).read()
        assert "mov MYVAL, %o0" in lst
        assert "lbl_str" in sym and "MYVAL" in sym
        print("[PASS] pos_cli_def_listing_symmap_hash_string")

    print("All sparc_asm.py unit tests PASSED.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
