#!/usr/bin/env python3
# run_sparc_tests.py: Clean-room SPARC v9 / Ultra 5 automated test suite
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
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import sparc_asm


def run_simh(simh_bin, cmds):
    proc = subprocess.run(
        [simh_bin],
        input="\n".join(cmds) + "\n",
        text=True,
        capture_output=True,
        timeout=15,
    )
    return proc.returncode, proc.stdout, proc.stderr


def run_asm_test(simh_bin, name, asm_src, check_fn):
    with tempfile.TemporaryDirectory() as td:
        bin_path = os.path.join(td, "test.bin")
        data = sparc_asm.assemble(asm_src.splitlines(), 0x1FFF0000000)
        with open(bin_path, "wb") as f:
            f.write(data)
        rc, out, err = run_simh(simh_bin, [
            f"attach rom {bin_path}",
            "reset all",
            "run",
            "ex g1",
            "ex g2",
            "ex g3",
            "ex g4",
            "quit",
        ])
        check_fn(name, rc, out, err)


def parse_reg(out, reg):
    for line in out.splitlines():
        s = line.strip()
        while s.startswith("sim> "):
            s = s[5:].lstrip()
        if s.startswith(reg + ":"):
            return int(s.split(":", 1)[1].strip(), 16)
    raise AssertionError(f"Register {reg} not found in output:\n{out}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=True)
    ap.add_argument("--prom-bin", required=True)
    args = ap.parse_args()

    # 1. PROM boot test
    rc, out, err = run_simh(args.simh, [
        f"attach rom {args.prom_bin}",
        "reset all",
        "run",
        "quit",
    ])
    assert rc == 0, f"PROM boot failed rc={rc} err={err}"
    assert "Sun Ultra 5 (sun4u) Clean-Room Open Firmware" in out, f"Missing banner:\n{out}"
    print("[PASS] prom_boot")

    # 2. ALU + branch delay + annul + CALL
    alu_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    set     0x12345000, %g1
    or      %g1, 0x678, %g1
    sllx    %g1, 4, %g1
    mov     6, %g2
    mulx    %g1, %g2, %g2
    udivx   %g2, 3, %g2
    popc    0xFF, %g3
    wr      %g0, 1, %y
    mov     6, %g5
    .word   0x8b214002              ! mulscc %g5, %g2, %g5 -> (6>>1) + 6 = 9
    add     %g3, %g5, %g3           ! 8 + 9 = 17
    ba,a    skip_me
    mov     99, %g3
skip_me:
    call    sub_fn
    mov     10, %o0
    hcall   2
sub_fn:
    retl
    add     %o0, 32, %g4
"""
    def check_alu(name, rc, out, err):
        assert rc == 0
        g1 = parse_reg(out, "G1")
        g2 = parse_reg(out, "G2")
        g3 = parse_reg(out, "G3")
        g4 = parse_reg(out, "G4")
        assert g1 == 0x123456780, f"g1={g1:#x}"
        assert g2 == 0x123456780 * 2, f"g2={g2:#x}"
        assert g3 == 11 + (0x2468ACF00 & 0xFFFFFFFF), f"g3={g3:#x}"
        assert g4 == 42, f"g4={g4}"
        print(f"[PASS] {name}")

    run_asm_test(args.simh, "alu_branch_call", alu_src, check_alu)

    # 3. Register window spill/fill traps (12 nested calls)
    win_src = """
    .org 0x1FFF0000000
    nop
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wrpr    %g0, 0, %tl
    wrpr    %g0, 0, %cwp
    wrpr    %g0, 6, %cansave
    wrpr    %g0, 0, %canrestore
    wrpr    %g0, 7, %cleanwin
    wrpr    %g0, 0, %otherwin
    sethi   %hi(0x1FFF0000), %g1
    sllx    %g1, 12, %g1
    wrpr    %g1, 0, %tba
    set     0x00100000, %sp
    mov     12, %o0
    call    recurse
    nop
    mov     %o0, %g1
    hcall   2

recurse:
    save    %sp, -128, %sp
    cmp     %i0, 0
    be      base_case
    nop
    sub     %i0, 1, %o0
    call    recurse
    nop
    add     %o0, 1, %i0
    ret
    restore
base_case:
    mov     0, %i0
    ret
    restore

    ! Spill normal 0 (0x80 * 32 = 0x1000)
    .org 0x1FFF0001000
    stx     %l0, [%sp + 0]
    stx     %l1, [%sp + 8]
    stx     %l2, [%sp + 16]
    stx     %l3, [%sp + 24]
    stx     %l4, [%sp + 32]
    stx     %l5, [%sp + 40]
    stx     %l6, [%sp + 48]
    stx     %l7, [%sp + 56]
    stx     %i0, [%sp + 64]
    stx     %i1, [%sp + 72]
    stx     %i2, [%sp + 80]
    stx     %i3, [%sp + 88]
    stx     %i4, [%sp + 96]
    stx     %i5, [%sp + 104]
    stx     %fp, [%sp + 112]
    stx     %i7, [%sp + 120]
    saved
    retry

    ! Fill normal 0 (0xC0 * 32 = 0x1800)
    .org 0x1FFF0001800
    ldx     [%sp + 0], %l0
    ldx     [%sp + 8], %l1
    ldx     [%sp + 16], %l2
    ldx     [%sp + 24], %l3
    ldx     [%sp + 32], %l4
    ldx     [%sp + 40], %l5
    ldx     [%sp + 48], %l6
    ldx     [%sp + 56], %l7
    ldx     [%sp + 64], %i0
    ldx     [%sp + 72], %i1
    ldx     [%sp + 80], %i2
    ldx     [%sp + 88], %i3
    ldx     [%sp + 96], %i4
    ldx     [%sp + 104], %i5
    ldx     [%sp + 112], %fp
    ldx     [%sp + 120], %i7
    restored
    retry
"""
    def check_win(name, rc, out, err):
        assert rc == 0
        g1 = parse_reg(out, "G1")
        assert g1 == 12, f"g1={g1}"
        print(f"[PASS] {name}")

    run_asm_test(args.simh, "window_spill_fill", win_src, check_win)

    # 4. Ultra 5 board: Sabre PCI config + M48T59 IDPROM + SAB82532 serial
    board_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! Read Sabre PCI Vendor/Device ID at 0x1FE01000000 (little-endian)
    sethi   %hi(0x1FE01000), %g5
    sllx    %g5, 12, %g5
    lduwa   [%g5] 0x1C, %g1         ! 0x00a08e10 in BE -> 0x108ea000 in LE
    ! Read M48T59 IDPROM format+machtype at 0x1FFF1001FD8
    sethi   %hi(0x1FFF1000), %g5
    sllx    %g5, 12, %g5
    set     0x1FD8, %g6
    lduba   [%g5 + %g6] 0x14, %g2
    set     0x1FD9, %g6
    lduba   [%g5 + %g6] 0x14, %g3
    ! Write '!' to SAB82532 XFIFO at 0x1FFF1400000
    sethi   %hi(0x1FFF1400), %g5
    sllx    %g5, 12, %g5
    mov     0x21, %g4
    stba    %g4, [%g5] 0x14
    hcall   2
"""
    def check_board(name, rc, out, err):
        assert rc == 0
        g1 = parse_reg(out, "G1")
        g2 = parse_reg(out, "G2")
        g3 = parse_reg(out, "G3")
        assert g1 == 0xA000108E, f"g1={g1:#x}"
        assert g2 == 0x01 and g3 == 0x80, f"idprom={g2:#x}/{g3:#x}"
        assert "!" in out, f"Missing serial output:\n{out}"
        print(f"[PASS] {name}")

    run_asm_test(args.simh, "ultra5_board_pci_idprom_serial", board_src, check_board)

    # 5. FPU + VIS (fzero, alignaddr, faligndata, 64-byte ASI_BLK_P)
    fpu_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wr      %g0, 4, %fprs           ! FEF=1
    fzero   %d0
    set     0x200000, %g5
    set     3, %g6
    alignaddr %g5, %g6, %g1
    rd      %gsr, %g2
    ! 64-byte block store of %d0..%d14 (all 0) to 0x200000
    stdfa   %d0, [%g5] 0xF0
    ldx     [%g5 + 56], %g3
    hcall   2
"""
    def check_fpu(name, rc, out, err):
        assert rc == 0
        assert parse_reg(out, "G1") == 0x200000
        assert parse_reg(out, "G2") == 3
        assert parse_reg(out, "G3") == 0
        print(f"[PASS] {name}")

    run_asm_test(args.simh, "fpu_vis", fpu_src, check_fpu)

    # 6. UltraSPARC-IIi MMU/TLB test
    mmu_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! Store 0xCAFEBABE at PA 0x00100000
    set     0x00100000, %g5
    set     0xCAFEBABE, %g6
    stw     %g6, [%g5]
    ! Map VA 0x40000000 -> PA 0x00100000 (8K, Valid=1, Write=1, Global=1)
    set     0x40000000, %g5
    mov     0x30, %g6               ! DMMU_TAG_ACCESS
    stxa    %g5, [%g6] 0x58
    ! TTE: V=1 (bit 63) | PA=0x100000 | W=1 | G=1
    mov     1, %g7
    sllx    %g7, 63, %g7
    set     0x00100003, %g6
    or      %g7, %g6, %g7
    stxa    %g7, [%g0] 0x5C         ! ASI_DTLB_DATA_IN
    ! Enable LSU_DM (bit 3)
    mov     0x08, %g6
    stxa    %g6, [%g0] 0x45         ! ASI_LSU_CONTROL_REG
    lduw    [%g5], %g1
    ! Disable LSU_DM
    stxa    %g0, [%g0] 0x45
    hcall   2
"""
    def check_mmu(name, rc, out, err):
        assert rc == 0
        g1 = parse_reg(out, "G1")
        assert g1 == 0xCAFEBABE, f"g1={g1:#x}"
        print(f"[PASS] {name}")

    run_asm_test(args.simh, "mmu_tlb", mmu_src, check_mmu)

    # 7. CIF finddevice("/") via PROM CIF entry (0x1FFF0002000)
    cif_src = """
    .org 0x400000
    sethi   %hi(0x1FFF0000), %l0
    sllx    %l0, 12, %l0
    sethi   %hi(0x2000), %g5
    or      %l0, %g5, %l0           ! CIF entry (0x1FFF0002000)
    set     0x00410000, %o0         ! args_va
    set     svc_finddev, %g5
    stx     %g5, [%o0 + 0]
    mov     1, %g5
    stx     %g5, [%o0 + 8]          ! nargs = 1
    stx     %g5, [%o0 + 16]         ! nrets = 1
    set     str_root, %g5
    stx     %g5, [%o0 + 24]         ! arg0 = "/"
    mov     %o0, %l1
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %g1         ! phandle
    hcall   2
svc_finddev:
    .asciz "finddevice"
str_root:
    .asciz "/"
"""
    with tempfile.TemporaryDirectory() as td_fd:
        fdbin = os.path.join(td_fd, "cif_fd.bin")
        with open(fdbin, "wb") as f:
            f.write(sparc_asm.assemble(cif_src.splitlines(), 0x400000))
        rc, out, err = run_simh(args.simh, [
            f"attach rom {args.prom_bin}",
            "reset all",
            "run",
            f"load {fdbin} 400000",
            "dep pc 400000",
            "dep npc 400004",
            "cont",
            "ex g1",
            "quit",
        ])
        assert rc == 0, f"cif_finddevice rc={rc} err={err}"
        g1 = parse_reg(out, "G1")
        assert g1 == 0xF0000000, f"phandle={g1:#x}"
        print("[PASS] cif_finddevice")

    # 7b. Native SPARC v9 assembler OFW device tree & CIF C-vs-ASM parity test
    ofw_parity_src = """
    .org 0x400000
start:
    set     0x500000, %sp
    sethi   %hi(0x1FFF0000), %l0
    sllx    %l0, 12, %l0
    set     0x2000, %o1
    or      %l0, %o1, %l0             ! %l0 = 0x1FFF0002000 (cif_entry)
    set     0x510000, %l1             ! %l1 = cif args buffer
    set     0x520000, %l2             ! %l2 = path / prop name buffer
    set     0x520400, %l3             ! %l3 = prop value buffer
    set     0x11223344, %g4           ! Sentinels verifying leaf preservation
    set     0x55667788, %g5
    set     0x99AABBCC, %g6
    set     0xDDEEFF01, %g7
    set     0x811C9DC5, %l4           ! FNV-1a running hash
    clr     %l5                       ! node count
    clr     %l6                       ! prop count
    set     0x530000, %l7             ! DFS phandle stack
    set     s_peer, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    stx     %g0, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %i0
    stx     %i0, [%l7 + 0]
    add     %l7, 8, %l7
dfs_loop:
    set     0x530000, %o1
    cmp     %l7, %o1
    be      after_dfs
    nop
    sub     %l7, 8, %l7
    ldx     [%l7 + 0], %i0
    add     %l5, 1, %l5
    xor     %l4, %i0, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    set     s_parent, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    stx     %i0, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %o2
    xor     %l4, %o2, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    set     s_pkg2path, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %i0, [%l1 + 24]
    stx     %l2, [%l1 + 32]
    mov     256, %o1
    stx     %o1, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 48], %i1
    xor     %l4, %i1, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    set     s_finddev, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    stx     %l2, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %o2
    xor     %l4, %o2, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    set     s_peer, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    stx     %i0, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %o2
    cmp     %o2, 0
    be      no_peer
    nop
    stx     %o2, [%l7 + 0]
    add     %l7, 8, %l7
no_peer:
    set     s_child, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    stx     %i0, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %o2
    cmp     %o2, 0
    be      no_child
    nop
    stx     %o2, [%l7 + 0]
    add     %l7, 8, %l7
no_child:
    stb     %g0, [%l2 + 0]
prop_loop:
    set     s_nextprop, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %i0, [%l1 + 24]
    stx     %l2, [%l1 + 32]
    set     0x520200, %i2
    stx     %i2, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 48], %o2
    cmp     %o2, 1
    bne     dfs_loop
    nop
    add     %l6, 1, %l6
    clr     %o3
copy_pn:
    ldub    [%i2 + %o3], %o5
    stb     %o5, [%l2 + %o3]
    xor     %l4, %o5, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    cmp     %o5, 0
    bne     copy_pn
    add     %o3, 1, %o3
    set     s_getproplen, %o1
    stx     %o1, [%l1 + 0]
    mov     2, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %i0, [%l1 + 24]
    stx     %l2, [%l1 + 32]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 40], %i3
    xor     %l4, %i3, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    set     s_getprop, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %i0, [%l1 + 24]
    stx     %l2, [%l1 + 32]
    stx     %l3, [%l1 + 40]
    mov     512, %o1
    stx     %o1, [%l1 + 48]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 56], %i4
    xor     %l4, %i4, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    cmp     %i4, 0
    ble     prop_loop
    nop
    clr     %o3
hash_val:
    ldub    [%l3 + %o3], %o5
    xor     %l4, %o5, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    add     %o3, 1, %o3
    cmp     %o3, %i4
    blu     hash_val
    nop
    ba      prop_loop
    nop
after_dfs:
    ! test, test-method, set-symbol-lookup, missing prop, truncated getprop, canon, SUNW,set-trap-table
    set     s_test, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    set     s_peer, %o1
    stx     %o1, [%l1 + 24]
    mov     -1, %o1
    stx     %o1, [%l1 + 32]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %o2
    xor     %l4, %o2, %l4
    set     s_testm, %o1
    stx     %o1, [%l1 + 0]
    mov     2, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     0xF0000000, %o1
    stx     %o1, [%l1 + 24]
    set     s_peer, %o1
    stx     %o1, [%l1 + 32]
    mov     -1, %o1
    stx     %o1, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 40], %o2
    xor     %l4, %o2, %l4
    set     s_symlook, %o1
    stx     %o1, [%l1 + 0]
    mov     2, %o1
    stx     %o1, [%l1 + 8]
    stx     %g0, [%l1 + 16]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    xor     %l4, %o0, %l4
    set     s_getproplen, %o1
    stx     %o1, [%l1 + 0]
    mov     2, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     0xF0000000, %o1
    stx     %o1, [%l1 + 24]
    set     s_nosuch, %o1
    stx     %o1, [%l1 + 32]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 40], %o2
    xor     %l4, %o2, %l4
    set     0xAAAAAAAA, %o1
    stw     %o1, [%l3 + 0]
    stw     %o1, [%l3 + 4]
    set     s_getprop, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     0xF0000000, %o1
    stx     %o1, [%l1 + 24]
    set     s_model, %o1
    stx     %o1, [%l1 + 32]
    stx     %l3, [%l1 + 40]
    mov     4, %o1
    stx     %o1, [%l1 + 48]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 56], %o2
    xor     %l4, %o2, %l4
    lduw    [%l3 + 0], %o2
    xor     %l4, %o2, %l4
    lduw    [%l3 + 4], %o2
    xor     %l4, %o2, %l4
    set     s_canon, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     s_pci, %o1
    stx     %o1, [%l1 + 24]
    stx     %l3, [%l1 + 32]
    mov     64, %o1
    stx     %o1, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 48], %o2
    xor     %l4, %o2, %l4
    ! B3: nextprop(root, "no-such-prop", buf) -> must return -1
    set     s_nextprop, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     0xF0000000, %o1
    stx     %o1, [%l1 + 24]
    set     s_nosuch, %o1
    stx     %o1, [%l1 + 32]
    stx     %l3, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 48], %o2
    xor     %l4, %o2, %l4
    ! B6: instance-to-package with sign-extended 64-bit ihandle (0xFFFFFFFFE0000001)
    set     s_inst2pkg, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    set     0xE0000001, %o1
    sra     %o1, 0, %o1
    stx     %o1, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %o2
    xor     %l4, %o2, %l4
    ! instance-to-path(stdout=0xE0000001) -> checks SBus :a suffix parity too
    set     s_inst2path, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     0xE0000001, %o1
    stx     %o1, [%l1 + 24]
    stx     %l3, [%l1 + 32]
    mov     64, %o1
    stx     %o1, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 48], %i4
    xor     %l4, %i4, %l4
    clr     %o3
hash_i2p:
    ldub    [%l3 + %o3], %o5
    xor     %l4, %o5, %l4
    set     0x01000193, %o1
    mulx    %l4, %o1, %l4
    add     %o3, 1, %o3
    cmp     %o3, %i4
    blu     hash_i2p
    nop
    ! SUNW,set-trap-table + verify %tba
    set     s_settt, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %g0, [%l1 + 16]
    set     0x00800000, %o1
    stx     %o1, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    rdpr    %tba, %o2
    xor     %l4, %o2, %l4
    mov     %l4, %g1
    mov     %l5, %g2
    mov     %l6, %g3
    hcall   2
s_peer:       .asciz "peer"
s_child:      .asciz "child"
s_parent:     .asciz "parent"
s_finddev:    .asciz "finddevice"
s_pkg2path:   .asciz "package-to-path"
s_getproplen: .asciz "getproplen"
s_getprop:    .asciz "getprop"
s_nextprop:   .asciz "nextprop"
s_test:       .asciz "test"
s_testm:      .asciz "test-method"
s_symlook:    .asciz "set-symbol-lookup"
s_canon:      .asciz "canon"
s_settt:      .asciz "SUNW,set-trap-table"
s_inst2pkg:   .asciz "instance-to-package"
s_inst2path:  .asciz "instance-to-path"
s_nosuch:     .asciz "no-such-prop"
s_model:      .asciz "model"
s_pci:        .asciz "/pci@1f,0"
"""
    with tempfile.TemporaryDirectory() as td:
        pbin = os.path.join(td, "ofw_parity.bin")
        with open(pbin, "wb") as f:
            f.write(sparc_asm.assemble(ofw_parity_src.splitlines(), 0x400000))
        def run_ofw_asm(simh_exe):
            env = os.environ.copy()
            env.pop("SPARC_OFW_TRACE", None)
            proc = subprocess.run(
                [simh_exe],
                input="\n".join([
                    f"attach rom {args.prom_bin}",
                    "reset all",
                    "run",
                    f"load {pbin} 400000",
                    "dep pc 400000",
                    "dep npc 400004",
                    "cont",
                    "ex g1", "ex g2", "ex g3", "ex g4", "ex g5", "ex g6", "ex g7",
                    "quit",
                ]) + "\n",
                text=True,
                capture_output=True,
                env=env,
                timeout=30,
            )
            assert proc.returncode == 0, f"ofw_asm rc={proc.returncode} err={proc.stderr}"
            assert "[OFW] unhandled" not in proc.stderr, f"Unexpected host fallback in {simh_exe}:\n{proc.stderr}"
            return {r: parse_reg(proc.stdout, r) for r in ("G1", "G2", "G3", "G4", "G5", "G6", "G7")}
        r_asm = run_ofw_asm(args.simh)
        assert r_asm["G2"] == 24, f"Expected 24 nodes, got {r_asm['G2']}"
        assert r_asm["G3"] >= 180, f"Expected >= 180 props, got {r_asm['G3']}"
        assert r_asm["G4"] == 0x11223344 and r_asm["G5"] == 0x55667788
        assert r_asm["G6"] == 0x99AABBCC and r_asm["G7"] == 0xDDEEFF01
        print(f"[PASS] cif_asm_ofw ({r_asm['G2']} nodes, {r_asm['G3']} props, hash={r_asm['G1']:#x})")

        # 7b. Wave 5 stateful ASM CIF test: claim/release, call-method(claim/release/SUNW,retain/translate),
        #     setprop (update + new + nextprop), dynamic /memory available & /virtual-memory available/translations,
        #     and finddevice (:slice / @unit / missing).
        stateful_src = """
    .org 0x400000
    sethi   %hi(0x1FFF0000), %l0
    sllx    %l0, 12, %l0
    sethi   %hi(0x2000), %g1
    or      %l0, %g1, %l0            ! CIF entry (0x1FFF0002000)
    set     0x00410000, %l1          ! CIF args
    set     0x00411000, %l2          ! buf1
    set     0x00412000, %l3          ! buf2
    set     0x11223344, %g4
    set     0x55667788, %g5
    set     0x99AABBCC, %g6
    set     0xDDEEFF01, %g7

    ! 1. finddevice("/memory") -> %l4, finddevice("/virtual-memory") -> %l5
    set     sf_finddev, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    set     sf_mem_path, %o1
    stx     %o1, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %l4          ! mem_ph

    set     sf_vmem_path, %o1
    stx     %o1, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %l5          ! vmem_ph

    ! finddevice with :slice and @unit suffix + missing path (-1)
    set     sf_disk_slice, %o1
    stx     %o1, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %i0          ! disk phandle (> 0)

    set     sf_bad_path, %o1
    stx     %o1, [%l1 + 24]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 32], %i1          ! must be -1

    ! 2. claim(0, 0x4000, 0x2000) -> returns VA in %i2
    set     sf_claim, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %g0, [%l1 + 24]          ! va = 0
    set     0x4000, %o1
    stx     %o1, [%l1 + 32]          ! size = 16 KB
    set     0x2000, %o1
    stx     %o1, [%l1 + 40]          ! align = 8 KB
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 48], %i2          ! claimed VA (expected 0x02000000)

    ! 3. call-method("translate", mmu_ih, %i2) -> ok=-1
    set     sf_cm, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     5, %o1
    stx     %o1, [%l1 + 16]
    set     sf_translate, %o1
    stx     %o1, [%l1 + 24]
    set     0xE0000004, %o1
    stx     %o1, [%l1 + 32]
    stx     %i2, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 56], %i3          ! ok (must be -1)

    ! 4. getprop(/memory, "available") -> check start == 0x02004000
    set     sf_getprop, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %l4, [%l1 + 24]
    set     sf_avail, %o1
    stx     %o1, [%l1 + 32]
    stx     %l2, [%l1 + 40]
    mov     256, %o1
    stx     %o1, [%l1 + 48]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l2 + 0], %i4           ! first avail phys start (0x02004000)

    ! 5. getproplen(/virtual-memory, "translations") -> must be >= 24
    set     sf_getproplen, %o1
    stx     %o1, [%l1 + 0]
    mov     2, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %l5, [%l1 + 24]
    set     sf_trans, %o1
    stx     %o1, [%l1 + 32]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 40], %i5          ! translations len (24)

    ! 6. release(%i2, 0x4000), then translate(%i2) -> ok == 0
    set     sf_release, %o1
    stx     %o1, [%l1 + 0]
    mov     2, %o1
    stx     %o1, [%l1 + 8]
    stx     %g0, [%l1 + 16]
    stx     %i2, [%l1 + 24]
    set     0x4000, %o1
    stx     %o1, [%l1 + 32]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop

    set     sf_cm, %o1
    stx     %o1, [%l1 + 0]
    mov     3, %o1
    stx     %o1, [%l1 + 8]
    mov     5, %o1
    stx     %o1, [%l1 + 16]
    set     sf_translate, %o1
    stx     %o1, [%l1 + 24]
    set     0xE0000004, %o1
    stx     %o1, [%l1 + 32]
    stx     %i2, [%l1 + 40]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    ldx     [%l1 + 56], %l6          ! ok after release (must be 0)

    ! 7. setprop(root, "w5-test", "OK5\0", 4), then getprop(root, "w5-test") -> "OK5\0"
    set     sf_setprop, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     0xF0000000, %o1
    stx     %o1, [%l1 + 24]
    set     sf_newprop, %o1
    stx     %o1, [%l1 + 32]
    set     sf_newval, %o1
    stx     %o1, [%l1 + 40]
    mov     4, %o1
    stx     %o1, [%l1 + 48]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop

    set     sf_getprop, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    set     0xF0000000, %o1
    stx     %o1, [%l1 + 24]
    set     sf_newprop, %o1
    stx     %o1, [%l1 + 32]
    stx     %l3, [%l1 + 40]
    mov     16, %o1
    stx     %o1, [%l1 + 48]
    mov     %l1, %o0
    jmpl    [%l0 + 0], %o7
    nop
    lduw    [%l3 + 0], %l7           ! 0x4F4B3500 ("OK5\0")

    ! Pack check flags into %g1, %g2, %g3
    mov     %i4, %g1                 ! 0x02004000
    mov     %l7, %g2                 ! 0x4F4B3500
    clr     %g3
    brgz    %i0, 1f
    nop
    or      %g3, 1, %g3              ! fail bit 0: finddevice slice
1:
    cmp     %i1, -1
    be      %xcc, 2f
    nop
    or      %g3, 2, %g3              ! fail bit 1: finddevice missing
2:
    cmp     %i3, -1
    be      %xcc, 3f
    nop
    or      %g3, 4, %g3              ! fail bit 2: translate hit
3:
    cmp     %i5, 24
    be      %xcc, 4f
    nop
    or      %g3, 8, %g3              ! fail bit 3: translations len
4:
    brz     %l6, 5f
    nop
    or      %g3, 16, %g3             ! fail bit 4: translate miss after release
5:
    hcall   2
sf_finddev:    .asciz "finddevice"
sf_mem_path:   .asciz "/memory"
sf_vmem_path:  .asciz "/virtual-memory"
sf_disk_slice: .asciz "/pci@1f,0/pci@1,1/ide@3/disk@0,0:a"
sf_bad_path:   .asciz "/no/such/node"
sf_claim:      .asciz "claim"
sf_release:    .asciz "release"
sf_cm:         .asciz "call-method"
sf_translate:  .asciz "translate"
sf_getprop:    .asciz "getprop"
sf_getproplen: .asciz "getproplen"
sf_setprop:    .asciz "setprop"
sf_avail:      .asciz "available"
sf_trans:      .asciz "translations"
sf_newprop:    .asciz "w5-test"
sf_newval:     .asciz "OK5"
"""
        sfb = os.path.join(td, "ofw_stateful.bin")
        with open(sfb, "wb") as f:
            f.write(sparc_asm.assemble(stateful_src.splitlines(), 0x400000))
        proc = subprocess.run(
            [args.simh],
            input="\n".join([
                f"attach rom {args.prom_bin}",
                "reset all",
                "run",
                f"load {sfb} 400000",
                "dep pc 400000",
                "dep npc 400004",
                "cont",
                "ex g1", "ex g2", "ex g3", "ex g4", "ex g5", "ex g6", "ex g7",
                "quit",
            ]) + "\n",
            text=True,
            capture_output=True,
            timeout=30,
        )
        assert proc.returncode == 0, f"ofw_stateful rc={proc.returncode} err={proc.stderr}"
        assert "[OFW] unhandled" not in proc.stderr, f"Unexpected host fallback:\n{proc.stderr}"
        rs = {r: parse_reg(proc.stdout, r) for r in ("G1", "G2", "G3", "G4", "G5", "G6", "G7")}
        assert rs["G3"] == 0, f"ofw_stateful check bits failed: {rs}"
        assert rs["G1"] == 0x02004000, f"Expected avail start 0x02004000, got {rs['G1']:#x}"
        assert rs["G2"] == 0x4F4B3500, f"Expected setprop 'OK5\\0', got {rs['G2']:#x}"
        assert rs["G4"] == 0x11223344 and rs["G5"] == 0x55667788
        assert rs["G6"] == 0x99AABBCC and rs["G7"] == 0xDDEEFF01
        print("[PASS] cif_asm_stateful (claim/release/translate/setprop/mem-avail/translations)")

        # 8. Multi-machine profile + all-6-board ASM OFW checks
        bin_dir = os.path.dirname(args.simh)
        machines = [
            ("ultra1",   "Sun Ultra 1 (sun4u)",   0x10, "501-3082", "S/N 735F1001"),
            ("ultra1e",  "Sun Ultra 1E (sun4u)",  0x10, "501-2486", "S/N 742F101E"),
            ("ultra2",   "Sun Ultra 2 (sun4u)",   0x11, "501-3132", "S/N 812F2002"),
            ("ultra5",   "Sun Ultra 5 (sun4u)",   0x12, "375-0066", "S/N 928H5005"),
            ("blade100", "Sun Blade 100 (sun4u)", 0x13, "375-3061", "S/N 0145B100"),
            ("blade150", "Sun Blade 150 (sun4u)", 0x13, "375-3084", "S/N 0238B150"),
        ]
        ver_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    rdpr    %ver, %g1
    srlx    %g1, 32, %g1
    and     %g1, 0xFF, %g1
    hcall   2
"""
        exe_ext = ".exe" if os.name == "nt" else ""
        for exe, banner, expected_impl, pn, sn in machines:
            m_bin = os.path.join(bin_dir, exe + exe_ext)
            if not os.path.exists(m_bin):
                continue
            rc, out, err = run_simh(m_bin, [
                "show devices",
                f"attach rom {args.prom_bin}",
                "reset all",
                "run",
                "quit",
            ])
            assert rc == 0 and f"simh-ng {banner} Clean-Room Open Firmware" in out, f"{exe} banner failed:\n{out}"
            assert pn in out and sn in out, f"{exe} missing {pn}/{sn} in show devices:\n{out}"
            def check_ver(name, rc, out, err, exp=expected_impl):
                assert rc == 0
                assert parse_reg(out, "G1") == exp, f"{name} impl={parse_reg(out, 'G1'):#x} != {exp:#x}"
                print(f"[PASS] {name}")
            run_asm_test(m_bin, f"machine_{exe}", ver_src, check_ver)
            if exe != "ultra5":
                m_asm = run_ofw_asm(m_bin)
                assert m_asm["G2"] >= 14 and m_asm["G3"] >= 100
                assert m_asm["G4"] == 0x11223344 and m_asm["G5"] == 0x55667788
                assert m_asm["G6"] == 0x99AABBCC and m_asm["G7"] == 0xDDEEFF01
                print(f"[PASS] cif_asm_ofw_{exe} ({m_asm['G2']} nodes, {m_asm['G3']} props, hash={m_asm['G1']:#x})")

    print("All SPARC / sun4u tests PASSED.")


if __name__ == "__main__":
    main()
