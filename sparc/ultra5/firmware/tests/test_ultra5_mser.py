#!/usr/bin/env python3
# test_ultra5_mser.py: Oxford OX16PCI954 4-port PCI 16550A + USR 56K modem tests
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

import argparse
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import sparc_asm
from test_timeout import install_watchdog


def run_asm(simh_bin, asm_src, mem_size=None):
    with tempfile.TemporaryDirectory() as td:
        bin_path = os.path.join(td, "test.bin")
        data = sparc_asm.assemble(asm_src.splitlines(), 0x1FFF0000000)
        with open(bin_path, "wb") as f:
            f.write(data)
        cmds = []
        if mem_size:
            cmds.append(f"set cpu {mem_size}")
        cmds.extend([f"attach rom {bin_path}", "reset all", "run",
                     "ex g1", "ex g2", "ex g3", "ex g4", "quit"])
        proc = subprocess.run([simh_bin], input="\n".join(cmds) + "\n",
                              text=True, capture_output=True, timeout=20)
        assert proc.returncode == 0, f"rc={proc.returncode} err={proc.stderr}"
        return proc.stdout, b""


def parse_reg(out, reg):
    for line in out.splitlines():
        s = line.strip()
        while s.startswith("sim> "):
            s = s[5:].lstrip()
        if s.startswith(reg + ":"):
            return int(s.split(":", 1)[1].strip(), 16)
    raise AssertionError(f"Register {reg} not found in:\n{out}")


def main():
    install_watchdog(50.0, "test_ultra5_mser")
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=True)
    args = ap.parse_args()

    # 1. PCI config space enumeration & BAR0/BAR1 sizing (1:4.0 = 0x1415:0x9501)
    pci_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wr      %g0, 0x1C, %asi
    sethi   %hi(0x1FE01000), %g5
    sllx    %g5, 12, %g5
    set     0x12000, %g6
    add     %g5, %g6, %g5
    lduwa   [%g5] %asi, %g1             ! VID:DID LE = 0x95011415
    lduwa   [%g5 + 0x10] %asi, %g2      ! BAR0 = 0xC401
    mov     -1, %g6
    stwa    %g6, [%g5 + 0x10] %asi
    lduwa   [%g5 + 0x10] %asi, %g3      ! BAR0 size mask = 0xFFFFFFE1
    stwa    %g2, [%g5 + 0x10] %asi      ! restore BAR0
    lduwa   [%g5 + 0x14] %asi, %g4      ! BAR1 = 0xC421
    hcall   2
    """
    out, _ = run_asm(args.simh, pci_src)
    g1 = parse_reg(out, "G1")
    g2 = parse_reg(out, "G2")
    g3 = parse_reg(out, "G3")
    g4 = parse_reg(out, "G4")
    assert g1 == 0x95011415, f"bad VID:DID: 0x{g1:08x}"
    assert g2 == 0x0000C401, f"bad BAR0: 0x{g2:08x}"
    assert g3 == 0xFFFFFFE1, f"bad BAR0 mask: 0x{g3:08x}"
    assert g4 == 0x0000C421, f"bad BAR1: 0x{g4:08x}"
    print("  [PASS] 1. OX16PCI954 PCI config & BAR0/BAR1 sizing")

    # 2. 16550A FIFO + MCR.OUT2 tri-state gating + shared GIS across ports 0..3
    gis_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wr      %g0, 0x14, %asi
    sethi   %hi(0x1FE02000), %g5
    sllx    %g5, 12, %g5
    set     0xC400, %g6
    add     %g5, %g6, %g5               ! BAR0 base
    add     %g5, 0x20, %g7              ! BAR1 GIS base
    ! Enable FCR (FIFO) + IER THRE on port 0 and port 2 with MCR.OUT2=0
    mov     0x07, %g6
    stba    %g6, [%g5 + 2] %asi
    stba    %g6, [%g5 + 18] %asi
    mov     0x02, %g6
    stba    %g6, [%g5 + 1] %asi
    stba    %g6, [%g5 + 17] %asi
    lduba   [%g7] %asi, %g1             ! GIS must be 0x00 while MCR.OUT2=0
    ! Assert MCR.OUT2 (0x08) on port 0 and port 2 -> GIS=0x05
    mov     0x08, %g6
    stba    %g6, [%g5 + 4] %asi
    stba    %g6, [%g5 + 20] %asi
    lduba   [%g7] %asi, %g2             ! GIS should be 0x05 (bits 0 and 2)
    ! Clear MCR.OUT2 on port 0 -> GIS=0x04 while internal IIR remains pending
    stba    %g0, [%g5 + 4] %asi
    lduba   [%g7] %asi, %g3             ! GIS should be 0x04
    ! Re-assert MCR.OUT2 on port 0, read IIR port 0 & port 2 -> GIS=0x00
    stba    %g6, [%g5 + 4] %asi
    lduba   [%g5 + 2] %asi, %g4         ! IIR port 0 (FIFO en 0xC0 | THRE 0x02 = 0xC2)
    lduba   [%g7] %asi, %g5             ! GIS should now be 0x04
    sllx    %g4, 8, %g4
    or      %g4, %g5, %g4               ! pack IIR0<<8 | GIS_after_IIR0
    sethi   %hi(0x1FE02000), %g5
    sllx    %g5, 12, %g5
    set     0xC400, %g6
    add     %g5, %g6, %g5
    lduba   [%g5 + 18] %asi, %g6        ! read IIR port 2
    lduba   [%g7] %asi, %g6             ! GIS should now be 0x00
    sllx    %g4, 8, %g4
    or      %g4, %g6, %g4               ! pack IIR0<<16 | GIS_after_IIR0<<8 | GIS_final
    hcall   2
    """
    out, _ = run_asm(args.simh, gis_src)
    assert parse_reg(out, "G1") == 0x00, f"GIS_gated=0x{parse_reg(out, 'G1'):x}"
    assert parse_reg(out, "G2") == 0x05, f"GIS1=0x{parse_reg(out, 'G2'):x}"
    assert parse_reg(out, "G3") == 0x04, f"GIS_out2_off=0x{parse_reg(out, 'G3'):x}"
    g4 = parse_reg(out, "G4")
    assert ((g4 >> 16) & 0xFF) == 0xC2, f"IIR0=0x{(g4 >> 16) & 0xFF:x}"
    assert ((g4 >> 8) & 0xFF) == 0x04, f"GIS2=0x{(g4 >> 8) & 0xFF:x}"
    assert (g4 & 0xFF) == 0x00, f"GIS3=0x{g4 & 0xFF:x}"
    print("  [PASS] 2. 16550A FIFO + MCR.OUT2 tri-state + shared BAR1 GIS assert/deassert")

    # 3. PnP ID frame + USR 56K AT / ATI3 / ATDT LOOP1 <-> ATA loopback + data + +++ + ATH
    # Echo drained P0 and P1 streams directly to SAB82532 console Ch A (0x1FFF1400000)
    at_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wr      %g0, 0x14, %asi
    sethi   %hi(0x1FE02000), %g5
    sllx    %g5, 12, %g5
    set     0xC400, %g6
    add     %g5, %g6, %g5               ! BAR0 base
    sethi   %hi(0x1FFF1400), %l2
    sllx    %l2, 12, %l2                ! SAB82532 console base
    mov     0, %l0
    mov     0, %l1
    ! Print tag "P0:"
    mov     0x50, %g6
    stba    %g6, [%l2] %asi
    mov     0x30, %g6
    stba    %g6, [%l2] %asi
    mov     0x3A, %g6
    stba    %g6, [%l2] %asi
    ! [PNP-SER10A] §4.2: simultaneous DTR+RTS (0->3) must NOT emit PnP ID
    mov     0x03, %g6
    stba    %g6, [%g5 + 4] %asi
    lduba   [%g5 + 5] %asi, %g3
    and     %g3, 1, %g3                 ! must be 0 (no RX data)
    ! Drop DTR (3->0), then assert DTR=1 and RTS 0->1 -> MUST emit PnP ID
    stba    %g0, [%g5 + 4] %asi
    mov     0x01, %g6
    stba    %g6, [%g5 + 4] %asi
    mov     0x03, %g6
    stba    %g6, [%g5 + 4] %asi
1:  lduba   [%g5 + 5] %asi, %g6
    andcc   %g6, 1, %g0
    be      2f
    nop
    lduba   [%g5] %asi, %g6
    stba    %g6, [%l2] %asi
    add     %l0, 1, %l0
    ba      1b
    nop
2:  ! Send ATI3\\r on port 0
    mov     0x41, %g6
    stba    %g6, [%g5] %asi
    mov     0x54, %g6
    stba    %g6, [%g5] %asi
    mov     0x49, %g6
    stba    %g6, [%g5] %asi
    mov     0x33, %g6
    stba    %g6, [%g5] %asi
    mov     13,  %g6
    stba    %g6, [%g5] %asi
    ! Send ATDT LOOP1\\r on port 0
    mov     0x41, %g6
    stba    %g6, [%g5] %asi
    mov     0x54, %g6
    stba    %g6, [%g5] %asi
    mov     0x44, %g6
    stba    %g6, [%g5] %asi
    mov     0x54, %g6
    stba    %g6, [%g5] %asi
    mov     0x20, %g6
    stba    %g6, [%g5] %asi
    mov     0x4C, %g6
    stba    %g6, [%g5] %asi
    mov     0x4F, %g6
    stba    %g6, [%g5] %asi
    mov     0x4F, %g6
    stba    %g6, [%g5] %asi
    mov     0x50, %g6
    stba    %g6, [%g5] %asi
    mov     0x31, %g6
    stba    %g6, [%g5] %asi
    mov     13,  %g6
    stba    %g6, [%g5] %asi
    ! Port 1: ATA\\r
    mov     0x41, %g6
    stba    %g6, [%g5 + 8] %asi
    mov     0x54, %g6
    stba    %g6, [%g5 + 8] %asi
    mov     0x41, %g6
    stba    %g6, [%g5 + 8] %asi
    mov     13,  %g6
    stba    %g6, [%g5 + 8] %asi
    ! Bidirectional data: P0 sends "HI!", P1 sends "OK!"
    mov     0x48, %g6
    stba    %g6, [%g5] %asi
    mov     0x49, %g6
    stba    %g6, [%g5] %asi
    mov     0x21, %g6
    stba    %g6, [%g5] %asi
    mov     0x4F, %g6
    stba    %g6, [%g5 + 8] %asi
    mov     0x4B, %g6
    stba    %g6, [%g5 + 8] %asi
    mov     0x21, %g6
    stba    %g6, [%g5 + 8] %asi
    ! Escape + hangup on P0: +++ ATH\\r
    mov     0x2B, %g6
    stba    %g6, [%g5] %asi
    mov     0x2B, %g6
    stba    %g6, [%g5] %asi
    mov     0x2B, %g6
    stba    %g6, [%g5] %asi
    mov     0x41, %g6
    stba    %g6, [%g5] %asi
    mov     0x54, %g6
    stba    %g6, [%g5] %asi
    mov     0x48, %g6
    stba    %g6, [%g5] %asi
    mov     13,  %g6
    stba    %g6, [%g5] %asi
3:  lduba   [%g5 + 5] %asi, %g6
    andcc   %g6, 1, %g0
    be      4f
    nop
    lduba   [%g5] %asi, %g6
    stba    %g6, [%l2] %asi
    add     %l0, 1, %l0
    ba      3b
    nop
4:  mov     10, %g6
    stba    %g6, [%l2] %asi
    mov     0x50, %g6
    stba    %g6, [%l2] %asi
    mov     0x31, %g6
    stba    %g6, [%l2] %asi
    mov     0x3A, %g6
    stba    %g6, [%l2] %asi
41: lduba   [%g5 + 13] %asi, %g6
    andcc   %g6, 1, %g0
    be      5f
    nop
    lduba   [%g5 + 8] %asi, %g6
    stba    %g6, [%l2] %asi
    add     %l1, 1, %l1
    ba      41b
    nop
5:  mov     10, %g6
    stba    %g6, [%l2] %asi
    mov     %l0, %g1
    mov     %l1, %g2
    hcall   2
    """
    out, _ = run_asm(args.simh, at_src)
    assert parse_reg(out, "G3") == 0, f"simultaneous DTR+RTS spuriously set LSR.DR: G3=0x{parse_reg(out, 'G3'):x}"
    assert "USR3070" in out and "U.S. Robotics 56K FAX EXT" in out, f"missing PnP ID: {out!r}"
    assert "V5.2.1" in out, f"missing ATI3: {out!r}"
    assert "CONNECT 57600" in out and "HI!" in out and "OK!" in out, f"missing CONNECT/data: {out!r}"
    assert "RING" in out and "NO CARRIER" in out, f"missing RING/NO CARRIER: {out!r}"
    assert parse_reg(out, "G1") > 80 and parse_reg(out, "G2") > 40
    print("  [PASS] 3. USR 56K PnP ID, ATI3, ATDT LOOP1 <-> ATA, data, +++, ATH")
    print("ALL 3 MSER TESTS PASSED")


if __name__ == "__main__":
    main()
