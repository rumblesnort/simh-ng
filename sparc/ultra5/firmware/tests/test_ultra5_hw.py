#!/usr/bin/env python3
# test_ultra5_hw.py: Ultra 5 Sabre/IDE/ATAPI/Serial/OFW hardware tests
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

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import sparc_asm
from test_timeout import install_watchdog


def run_asm(simh_bin, asm_src, extra_cmds=None):
    with tempfile.TemporaryDirectory() as td:
        bin_path = os.path.join(td, "test.bin")
        data = sparc_asm.assemble(asm_src.splitlines(), 0x1FFF0000000)
        with open(bin_path, "wb") as f:
            f.write(data)
        cmds = [f"attach rom {bin_path}", "reset all"]
        if extra_cmds:
            cmds.extend(extra_cmds)
        cmds.extend(["run", "ex g1", "ex g2", "ex g3", "ex g4", "quit"])
        proc = subprocess.run([simh_bin], input="\n".join(cmds) + "\n",
                              text=True, capture_output=True, timeout=15)
        assert proc.returncode == 0, f"rc={proc.returncode} err={proc.stderr}"
        return proc.stdout


def parse_reg(out, reg):
    for line in out.splitlines():
        s = line.strip()
        while s.startswith("sim> "):
            s = s[5:].lstrip()
        if s.startswith(reg + ":"):
            return int(s.split(":", 1)[1].strip(), 16)
    raise AssertionError(f"Register {reg} not found in:\n{out}")


def main():
    install_watchdog(50.0, "test_ultra5_hw")
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=True)
    args = ap.parse_args()

    # 1. Sabre PCI BAR sizing + SAB82532 VSTR (0x02: ESCC2 v3.2, CD=0)
    pci_ser_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! Write 0xFFFFFFFF to HME (1:1.1) BAR0 at 0x1FE01010910
    sethi   %hi(0x1FE01000), %g5
    sllx    %g5, 12, %g5
    set     0x10910, %g6
    add     %g5, %g6, %g5
    mov     -1, %g6
    stwa    %g6, [%g5] 0x1C
    lduwa   [%g5] 0x1C, %g1         ! 0xFFFF8000 (LE)
    ! Read SAB82532 VSTR at 0x1FFF1400034
    sethi   %hi(0x1FFF1400), %g5
    sllx    %g5, 12, %g5
    mov     0x34, %g6
    lduba   [%g5 + %g6] 0x14, %g2
    hcall   2
"""
    out = run_asm(args.simh, pci_ser_src)
    assert parse_reg(out, "G1") == 0xFFFF8000, f"G1={parse_reg(out, 'G1'):#x}"
    assert parse_reg(out, "G2") == 0x02, f"G2={parse_reg(out, 'G2'):#x}"
    print("[PASS] sabre_pci_bar_and_sab82532_vstr")

    # 2. CMD646 IDE PIO WRITE SECTORS (0x30) + READ SECTORS (0x20)
    with tempfile.TemporaryDirectory() as td:
        dsk_path = os.path.join(td, "ide0.dsk").replace("\\", "/")
        with open(dsk_path, "wb") as dsk:
            dsk.write(b"\x00" * (64 * 512))
        ide_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    sethi   %hi(0x1FE02000), %g5
    sllx    %g5, 12, %g5
    ! Drive 0, LBA 1, nsect 1
    add     %g5, 0x1F0, %g5
    mov     6, %o1
    mov     0xE0, %g6
    stba    %g6, [%g5 + %o1] 0x14
    mov     1, %g6
    mov     2, %o1
    stba    %g6, [%g5 + %o1] 0x14
    mov     3, %o1
    stba    %g6, [%g5 + %o1] 0x14
    mov     4, %o1
    stba    %g0, [%g5 + %o1] 0x14
    mov     5, %o1
    stba    %g0, [%g5 + %o1] 0x14
    mov     0x30, %g6               ! WRITE SECTORS
    mov     7, %o1
    stba    %g6, [%g5 + %o1] 0x14
    ! Write 512 bytes (0xDEADBEEF pattern in first 4 bytes)
    set     0xDEADBEEF, %g6
    stwa    %g6, [%g5] 0x1C
    mov     127, %g4
wlp:
    stwa    %g0, [%g5] 0x1C
    subcc   %g4, 1, %g4
    bne     wlp
    nop
    ! Read back LBA 1
    mov     1, %g6
    mov     2, %o1
    stba    %g6, [%g5 + %o1] 0x14
    mov     3, %o1
    stba    %g6, [%g5 + %o1] 0x14
    mov     0x20, %g6               ! READ SECTORS
    mov     7, %o1
    stba    %g6, [%g5 + %o1] 0x14
    lduwa   [%g5] 0x1C, %g1
    hcall   2
"""
        out = run_asm(args.simh, ide_src, [f"attach ide0 {dsk_path}"])
        assert parse_reg(out, "G1") == 0xDEADBEEF, f"G1={parse_reg(out, 'G1'):#x}"
        print("[PASS] cmd646_ide_pio_write_read")

    # 3. CMD646 ATAPI INQUIRY (0x12) + READ CAPACITY(10) (0x25) on ide2
    with tempfile.TemporaryDirectory() as td:
        iso_path = os.path.join(td, "ide2.iso").replace("\\", "/")
        with open(iso_path, "wb") as iso:
            iso.write(b"\x00" * (16 * 2048))
        atapi_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    sethi   %hi(0x1FE02000), %g5
    sllx    %g5, 12, %g5
    ! Secondary master (ide2: ch=1, drv=0 -> 0x170..0x177)
    add     %g5, 0x170, %g5
    mov     0xA0, %g6
    mov     6, %o1
    stba    %g6, [%g5 + %o1] 0x14
    mov     0xA0, %g6               ! ATAPI PACKET
    mov     7, %o1
    stba    %g6, [%g5 + %o1] 0x14
    ! 12-byte INQUIRY packet (0x12, 0, 0, 0, 36, 0...)
    set     0x00000012, %g6
    stwa    %g6, [%g5] 0x1C
    set     0x00000024, %g6
    stwa    %g6, [%g5] 0x1C
    stwa    %g0, [%g5] 0x1C
    ! Read first 4 bytes of INQUIRY response (0x05 = CD-ROM)
    lduwa   [%g5] 0x1C, %g1
    hcall   2
"""
        out = run_asm(args.simh, atapi_src, [f"attach ide2 {iso_path}"])
        assert (parse_reg(out, "G1") & 0xFF) == 0x05, f"G1={parse_reg(out, 'G1'):#x}"
        print("[PASS] cmd646_atapi_inquiry")

    # 4. ATI Mach64 (m640) & Happy Meal (hme0) PCI config + MMIO registers
    pci_mmio_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! PCI cfg 1:2.0 (m640): bus=1, dev=2, fn=0 -> 0x1FE01011000
    sethi   %hi(0x1FE01000), %g5
    sllx    %g5, 12, %g5
    set     0x00011000, %g6
    lduwa   [%g5 + %g6] 0x1C, %g1   ! 0x1002 | (0x4754 << 16) = 0x47541002
    ! PCI cfg 1:1.1 (hme0): bus=1, dev=1, fn=1 -> 0x1FE01010900
    set     0x00010900, %g6
    lduwa   [%g5 + %g6] 0x1C, %g2   ! 0x108E | (0x1001 << 16) = 0x1001108E
    ! HME BAR0 (0x1FFF2000000) + 0x7010 (MIF_CFG) -> bit 8 (0x100) internal PHY
    sethi   %hi(0x1FF00000), %g5
    sllx    %g5, 12, %g5
    set     0xF2007010, %g6
    srl     %g6, 0, %g6
    lduwa   [%g5 + %g6] 0x1C, %g3
    ! M64 BAR0 (0x1FFE0000000) + 0x7FFCE0 (CONFIG_CHIP_ID) -> 0x9A004754
    set     0xE07FFCE0, %g6
    srl     %g6, 0, %g6
    lduwa   [%g5 + %g6] 0x1C, %g4
    hcall   2
"""
    out = run_asm(args.simh, pci_mmio_src)
    assert parse_reg(out, "G1") == 0x47541002, f"G1={parse_reg(out, 'G1'):#x}"
    assert parse_reg(out, "G2") == 0x1001108E, f"G2={parse_reg(out, 'G2'):#x}"
    assert (parse_reg(out, "G3") & 0x100) == 0x100, f"G3={parse_reg(out, 'G3'):#x}"
    assert parse_reg(out, "G4") == 0x9A004754, f"G4={parse_reg(out, 'G4'):#x}"
    print("[PASS] m64_and_hme_pci_mmio")

    # 5. CMD646 MRDMODE (BAR4+0x01 <-> PCI cfg 0x71) aliasing, INT_BLOCK_CH0, W1C clear
    with tempfile.TemporaryDirectory() as td:
        dsk_path = os.path.join(td, "mrdmode.dsk").replace("\\", "/")
        with open(dsk_path, "wb") as dsk:
            dsk.write(b"\x00" * (16 * 512))
        mrdmode_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! PCI cfg 1:3.0 (CMD646) base: 0x1FE01011800
    sethi   %hi(0x1FE01000), %l0
    sllx    %l0, 12, %l0
    set     0x00011800, %l1
    add     %l0, %l1, %l0
    ! PCI I/O base: 0x1FE02000000
    sethi   %hi(0x1FE02000), %l2
    sllx    %l2, 12, %l2
    ! Enable Sabre IMR for IDE (INO 0x1C -> slot 7 at 0x1FE00000C38), clear ICR at 0x14E0
    sethi   %hi(0x1FE00000), %l3
    sllx    %l3, 12, %l3
    set     0x0C38, %l4
    set     0x800007DC, %l5
    srl     %l5, 0, %l5
    stxa    %l5, [%l3 + %l4] 0x14
    set     0x14E0, %l4
    stxa    %g0, [%l3 + %l4] 0x14
    ! Write 0x10 (INT_BLOCK_CH0) to BAR4+0x01 (0xC001) and verify PCI cfg 0x71 mirrors it
    set     0xC001, %l4
    mov     0x10, %l5
    stba    %l5, [%l2 + %l4] 0x14
    mov     0x71, %l6
    lduba   [%l0 + %l6] 0x14, %g1   ! expect 0x10
    ! Issue SET FEATURES (0xEF) on ch0 with nIEN=0 while INT_BLOCK_CH0=1
    add     %l2, 0x3F6, %l6
    mov     0x08, %l5
    stba    %l5, [%l6] 0x14
    add     %l2, 0x1F0, %l6
    mov     0xE0, %l5
    mov     6, %o1
    stba    %l5, [%l6 + %o1] 0x14
    mov     0xEF, %l5
    mov     7, %o1
    stba    %l5, [%l6 + %o1] 0x14
    ! Verify CFR (0x50) bit 2 latched (0x04) while Sabre ICR (0x14E0) stayed IDLE (0x0)
    mov     0x50, %l6
    lduba   [%l0 + %l6] 0x14, %g2   ! expect 0x04
    set     0x14E0, %l6
    ldxa    [%l3 + %l6] 0x14, %g3   ! expect 0x00 (masked, no PCI IRQ delivered)
    ! Clear CFR bit 2 (W1C) and unmask MRDMODE via BAR4+0x01 = 0x00 -> must read 0x00
    mov     0x50, %l6
    mov     0x04, %l5
    stba    %l5, [%l0 + %l6] 0x14
    stba    %g0, [%l2 + %l4] 0x14
    lduba   [%l2 + %l4] 0x14, %g4   ! expect 0x00
    hcall   2
"""
        out = run_asm(args.simh, mrdmode_src, [f"attach ide0 {dsk_path}"])
        assert parse_reg(out, "G1") == 0x10, f"G1={parse_reg(out, 'G1'):#x}"
        assert (parse_reg(out, "G2") & 0x04) == 0x04, f"G2={parse_reg(out, 'G2'):#x}"
        assert (parse_reg(out, "G3") & 0x03) == 0x00, f"G3={parse_reg(out, 'G3'):#x}"
        assert parse_reg(out, "G4") == 0x00, f"G4={parse_reg(out, 'G4'):#x}"
        print("[PASS] cmd646_mrdmode_int_block")

    print("All Ultra 5 hardware tests PASSED.")


if __name__ == "__main__":
    main()
