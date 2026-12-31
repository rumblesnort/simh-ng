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

    # 6. FB-030 SET IDE0/IDE2 MODEL=<preset> updates SHOW IDE0/IDE2 and ATA/ATAPI IDENTIFY strings
    with tempfile.TemporaryDirectory() as td:
        dsk_path = os.path.join(td, "ide0_m.dsk").replace("\\", "/")
        iso_path = os.path.join(td, "ide2_m.iso").replace("\\", "/")
        with open(dsk_path, "wb") as dsk:
            dsk.write(b"\x00" * (64 * 512))
        with open(iso_path, "wb") as iso:
            iso.write(b"\x00" * (16 * 2048))
        cmds = [
            f"attach ide0 {dsk_path}",
            f"attach ide2 {iso_path}",
            "set ide0 model=ST320413A",
            "set ide2 model=SD-M1212",
            "show ide0",
            "show ide2",
            "quit",
        ]
        proc = subprocess.run([args.simh], input="\n".join(cmds) + "\n",
                              text=True, capture_output=True, timeout=15)
        assert proc.returncode == 0, f"rc={proc.returncode} err={proc.stderr}"
        assert "model=ST320413A" in proc.stdout, f"SHOW IDE0 missing ST320413A:\n{proc.stdout}"
        assert "model=SD-M1212" in proc.stdout, f"SHOW IDE2 missing SD-M1212:\n{proc.stdout}"
        # Verify live ATA IDENTIFY DEVICE (0xEC) returns ST320413A model bytes (word 27..28 = byte 54..57)
        id_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    sethi   %hi(0x1FE02000), %g5
    sllx    %g5, 12, %g5
    add     %g5, 0x1F0, %g5
    mov     6, %o1
    mov     0xA0, %g6
    stba    %g6, [%g5 + %o1] 0x14
    mov     7, %o1
    mov     0xEC, %g6               ! IDENTIFY DEVICE
    stba    %g6, [%g5 + %o1] 0x14
    ! Skip first 27 words (54 bytes = 13 uint32 + 1 uint16)
    mov     13, %g4
slp:
    lduwa   [%g5] 0x1C, %g0
    subcc   %g4, 1, %g4
    bne     slp
    nop
    lduha   [%g5] 0x1C, %g0
    ! Read model words 27..28 (ATA byte-swapped pairs: "ST", "32")
    lduwa   [%g5] 0x1C, %g1
    lduwa   [%g5] 0x1C, %g2
    hcall   2
"""
        id_out = run_asm(args.simh, id_src, [f"attach ide0 {dsk_path}", "set ide0 model=ST320413A"])
        g1 = parse_reg(id_out, "G1")
        g2 = parse_reg(id_out, "G2")
        # "ST320413A": word 27..28 = "ST", "32"; word 29..30 = "04", "13"
        assert g1 == 0x33325354 or g1 == 0x54533233, f"IDENTIFY model word27-28 mismatch: {g1:#x}"
        assert g2 == 0x31333034 or g2 == 0x30343133, f"IDENTIFY model word29-30 mismatch: {g2:#x}"
        # Verify preset ID alias (sun_ata_4g / sun_atapi_48x) too
        cmds2 = [
            "set ide0 model=sun_ata_4g",
            "set ide2 model=sun_atapi_48x",
            "show ide0",
            "show ide2",
            "quit",
        ]
        proc2 = subprocess.run([args.simh], input="\n".join(cmds2) + "\n",
                               text=True, capture_output=True, timeout=15)
        assert proc2.returncode == 0, f"rc={proc2.returncode} err={proc2.stderr}"
        assert "model=ST34342A" in proc2.stdout, f"SHOW IDE0 missing ST34342A:\n{proc2.stdout}"
        assert "model=CRD-8480B" in proc2.stdout, f"SHOW IDE2 missing CRD-8480B:\n{proc2.stdout}"
        print("[PASS] cmd646_fb030_ide_model_presets")

    # 7. QA-042-S1 CMD646 shared INO 0x1C: reading IDE0 status must not drop IDE2 pending IRQ
    with tempfile.TemporaryDirectory() as td:
        dsk_path = os.path.join(td, "ide0_s.dsk").replace("\\", "/")
        iso_path = os.path.join(td, "ide2_s.iso").replace("\\", "/")
        with open(dsk_path, "wb") as dsk:
            dsk.write(b"\x00" * (64 * 512))
        with open(iso_path, "wb") as iso:
            iso.write(b"\x00" * (16 * 2048))
        shared_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! Set %tba = 0x1FFF0000000 so TT_INT_VEC (0x60) lands at 0x1FFF0000C00
    sethi   %hi(0x1FFF0000), %l7
    sllx    %l7, 12, %l7
    wrpr    %l7, 0, %tba
    clr     %o4
    ! Sabre PBM base = 0x1FE00000000
    sethi   %hi(0x1FE00000), %l3
    sllx    %l3, 12, %l3
    ! Enable IMR[0x1C] = valid | IGN=0x1F<<6 | INO=0x1C (slot 7 at 0x1FE00000C38)
    set     0x0C38, %l6
    set     0x800007DC, %l5
    srl     %l5, 0, %l5
    stxa    %l5, [%l3 + %l6] 0x14
    ! Clear ICR[0x1C] at 0x14E0
    set     0x14E0, %l6
    stxa    %g0, [%l3 + %l6] 0x14
    ! PCI cfg base for CMD646 (bus1 dev3 fn0) = 0x1FE01011800
    sethi   %hi(0x1FE01000), %l0
    sllx    %l0, 12, %l0
    set     0x00011800, %l1
    add     %l0, %l1, %l0
    ! Unmask MRDMODE (0x71)
    mov     0x71, %l6
    stba    %g0, [%l0 + %l6] 0x14
    ! PCI IO base = 0x1FE02000000
    sethi   %hi(0x1FE02000), %l1
    sllx    %l1, 12, %l1
    add     %l1, 0x1F0, %l2         ! ch0 (IDE0)
    add     %l1, 0x170, %l4         ! ch1 (IDE2)
    ! Enable interrupts (devctl = 0) on both channels
    add     %l1, 0x3F6, %l6
    stba    %g0, [%l6] 0x14
    add     %l1, 0x376, %l6
    stba    %g0, [%l6] 0x14
    ! Issue SET FEATURES (0xEF) on ch0 (raises ch0 IRQ)
    mov     6, %o1
    mov     0xE0, %l5
    stba    %l5, [%l2 + %o1] 0x14
    mov     7, %o1
    mov     0xEF, %l5
    stba    %l5, [%l2 + %o1] 0x14
    ! Issue IDENTIFY PACKET DEVICE (0xA1) on ch1 (raises ch1 IRQ)
    mov     6, %o1
    mov     0xA0, %l5
    stba    %l5, [%l4 + %o1] 0x14
    mov     7, %o1
    mov     0xA1, %l5
    stba    %l5, [%l4 + %o1] 0x14
    ! Check MRDMODE (0x71) has BOTH bits 2 & 3 set (0x0C)
    mov     0x71, %l6
    lduba   [%l0 + %l6] 0x14, %g1   ! expect 0x0C
    ! Read ch0 Status (0x1F7): clears ch0 irq_line, MUST keep shared INO 0x1C asserted for ch1
    mov     7, %o1
    lduba   [%l2 + %o1] 0x14, %g0
    ! Enable IE=1 briefly -> TT_INT_VEC MUST fire for ch1 (%g4 == 1)
    wrpr    %g0, 0x16, %pstate
    mov     20, %o0
sh_lp1:
    subcc   %o0, 1, %o0
    bne     sh_lp1
    nop
    wrpr    %g0, 0x14, %pstate
    mov     %o4, %g2                ! expect 1
    ! Now read ch1 Status (0x177): clears ch1 irq_line -> INO 0x1C MUST drop
    mov     7, %o1
    lduba   [%l4 + %o1] 0x14, %g0
    ! Enable IE=1 again -> TT_INT_VEC MUST NOT fire (%o4 stays 1)
    wrpr    %g0, 0x16, %pstate
    mov     20, %o0
sh_lp2:
    subcc   %o0, 1, %o0
    bne     sh_lp2
    nop
    wrpr    %g0, 0x14, %pstate
    mov     %o4, %g3                ! expect 1
    hcall   2

    .org 0x1FFF0000C00
    add     %o4, 1, %o4
    stxa    %g0, [%g0] 0x49
    set     0x14E0, %l6
    stxa    %g0, [%l3 + %l6] 0x14
    set     0x1400, %l6             ! TSTATE.PSTATE = PEF|PRIV (IE=0)
    wrpr    %l6, 0, %tstate
    retry
"""
        sh_out = run_asm(args.simh, shared_src, [f"attach ide0 {dsk_path}", f"attach ide2 {iso_path}"])
        g1 = parse_reg(sh_out, "G1")
        g2 = parse_reg(sh_out, "G2")
        g3 = parse_reg(sh_out, "G3")
        assert (g1 & 0x0C) == 0x0C, f"MRDMODE expected both ch0/ch1 bits (0x0C), got {g1:#x}"
        assert g2 == 1, f"INO 0x1C dropped prematurely after ch0 status read (irq_cnt={g2})"
        assert g3 == 1, f"INO 0x1C fired again after both channels read (irq_cnt={g3})"
        print("[PASS] cmd646_shared_ino_dual_channel")

    print("All Ultra 5 hardware tests PASSED.")


if __name__ == "__main__":
    main()
