#!/usr/bin/env python3
# test_ultra5_bus_probe.py: Verify Ultra 5 dynamic PCI bus probe, BAR/INO
# routing, virtual slot relocation, live ATA IDENTIFY, and Paper White splash.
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

import argparse
import os
import re
import signal
import subprocess
import sys
import tempfile

EXE = ".exe" if os.name == "nt" else ""
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.normpath(os.path.join(FW_DIR, "..", "..", ".."))
SCRATCH_ROOT = os.path.join(os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas"), "sparc")

sys.path.insert(0, os.path.join(FW_DIR, "tools"))
import sparc_asm


def _run_simh(simh: str, commands: list[str], timeout: float = 25.0) -> tuple[int, str, str]:
    script = "\n".join(commands) + "\n"
    proc = subprocess.Popen(
        [simh],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    try:
        out, err = proc.communicate(script, timeout=timeout)
        return proc.returncode, out, err
    except subprocess.TimeoutExpired:
        if hasattr(os, "killpg") and hasattr(signal, "SIGKILL"):
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
        proc.kill()
        raise


def _parse_reg(out: str, reg: str) -> int:
    for line in out.splitlines():
        s = line.strip()
        while s.startswith("sim> "):
            s = s[5:].lstrip()
        if s.startswith(reg + ":"):
            return int(s.split(":", 1)[1].strip(), 16)
    raise AssertionError(f"Register {reg} not found in:\n{out}")


def _build_ofw_probe_bin(out_path: str, target_path: str, bridge_path: str) -> None:
    """Assemble a SPARC v9 OFW CIF probe that checks target_path existence,
    assigned-addresses BAR0/BAR1, and bridge interrupt-map for target node."""
    src = f"""
    .org 0x400000
    ! Enter CIF directly at 0x1FFF0002000 (PA)
    setx    0x1FFF0002000, %o1, %l0
    set     0x500000, %sp
    ! Stack frame / CIF args buffer at 0x510000, prop buf at 0x520000
    set     0x510000, %l1
    set     0x520000, %l2
p_base:
    rd      %pc, %l3
    ! 1. finddevice(target_path) -> %g1 (phandle or -1)
    set     s_finddev - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    set     s_target - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 24]
    stx     %g0, [%l1 + 32]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 32], %g1
    ! Check absent if ph == 0 or ph == -1
    mov     -1, %g5
    cmp     %g1, %g5
    be      %xcc, 9f
    nop
    brz     %g1, 9f
    nop

    ! 2. getprop(ph, "assigned-addresses", 0x520000, 64) -> BAR0 at +8, BAR1 at +28
    set     s_getprop - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %g1, [%l1 + 24]
    set     s_aa - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 32]
    stx     %l2, [%l1 + 40]
    mov     64, %o1
    stx     %o1, [%l1 + 48]
    stx     %g0, [%l1 + 56]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    lduw    [%l2 + 8], %g2            ! BAR0 base
    lduw    [%l2 + 28], %g3           ! BAR1 base

    ! 3. finddevice(bridge_path) -> read interrupt-map entry count & last INO
    set     s_finddev - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    set     s_bridge - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 24]
    stx     %g0, [%l1 + 32]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 32], %l4           ! bridge phandle

    set     s_getprop - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %l4, [%l1 + 24]
    set     s_imap - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 32]
    stx     %l2, [%l1 + 40]
    mov     256, %o1
    stx     %o1, [%l1 + 48]
    stx     %g0, [%l1 + 56]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 56], %o2           ! byte len of interrupt-map
    clr     %g4
    cmp     %o2, 24
    blu     %xcc, 9f
    nop
    sub     %o2, 4, %o3
    lduw    [%l2 + %o3], %g4          ! INO of last interrupt-map entry
9:
    hcall   2
s_finddev: .asciz "finddevice"
s_getprop: .asciz "getprop"
s_aa:      .asciz "assigned-addresses"
s_imap:    .asciz "interrupt-map"
s_target:  .asciz "{target_path}"
s_bridge:  .asciz "{bridge_path}"
"""
    with open(out_path, "wb") as f:
        f.write(sparc_asm.assemble(src.splitlines(), 0x400000))


def _probe_slot_case(
    simh: str,
    prom_bin: str,
    td: str,
    name: str,
    setup_cmds: list[str],
    target_path: str,
    bridge_path: str,
    expect_present: bool,
    expect_bar0: int = 0,
    expect_bar1: int = 0,
    expect_ino: int = 0,
    expect_in_banner: str = "",
    forbid_in_banner: list[str] | None = None,
) -> None:
    probe_bin = os.path.join(td, f"probe_{name}.bin")
    _build_ofw_probe_bin(probe_bin, target_path, bridge_path)
    cmds = [
        *setup_cmds,
        f"attach rom {prom_bin}",
        "reset all",
        "show mser",
        "run",
        f"load {probe_bin} 400000",
        "dep pc 400000",
        "dep npc 400004",
        "cont",
        "ex g1", "ex g2", "ex g3", "ex g4",
        "quit",
    ]
    rc, out, err = _run_simh(simh, cmds)
    assert rc == 0, f"{name}: rc={rc} err={err}"
    g1 = _parse_reg(out, "G1")
    g2 = _parse_reg(out, "G2")
    g3 = _parse_reg(out, "G3")
    g4 = _parse_reg(out, "G4")
    if expect_present:
        assert g1 not in (0, 0xFFFFFFFFFFFFFFFF), f"{name}: expected {target_path} present, got G1={g1:#x}\n{out}"
        assert g2 == expect_bar0, f"{name}: BAR0 got {g2:#x}, expected {expect_bar0:#x}\n{out}"
        assert g3 == expect_bar1, f"{name}: BAR1 got {g3:#x}, expected {expect_bar1:#x}\n{out}"
        assert g4 == expect_ino, f"{name}: INO got {g4:#x}, expected {expect_ino:#x}\n{out}"
        if expect_in_banner:
            assert expect_in_banner in out, f"{name}: missing {expect_in_banner!r} in banner:\n{out}"
    else:
        assert g1 in (0, 0xFFFFFFFFFFFFFFFF), f"{name}: expected {target_path} absent, got G1={g1:#x}"
    for bad in (forbid_in_banner or []):
        assert bad not in out, f"{name}: forbidden string {bad!r} found in output:\n{out}"
    print(f"[PASS] {name} (BAR0={g2:#x} BAR1={g3:#x} INO={g4:#x})")


def main() -> int:
    ap = argparse.ArgumentParser(description="Ultra 5 true bus-probed OFW & virtual slot-move tests (FB-025).")
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", f"ultra5{EXE}"))
    ap.add_argument("--prom-bin", default=os.path.join(FW_DIR, "build", "ultra5_prom.bin"))
    args = ap.parse_args()

    work_dir = SCRATCH_ROOT if os.path.isdir(SCRATCH_ROOT) else None
    with tempfile.TemporaryDirectory(prefix="u5_bprobe_", dir=work_dir) as td:
        # 1. Default Bus 1 Slot 4 (Simba B)
        _probe_slot_case(
            args.simh, args.prom_bin, td, "mser_default_1_4",
            ["set mser enable", "set mser slot=1:4"],
            "/pci@1f,0/pci@1,1/serial@4", "/pci@1f,0/pci@1,1",
            expect_present=True, expect_bar0=0xC400, expect_bar1=0xC420, expect_ino=0x1D,
            expect_in_banner="/pci@1f,0/pci@1,1/serial@4",
            forbid_in_banner=["/serial@5", "/pci@1f,0/pci@1,0/serial@"],
        )

        # 2. Relocated within Simba B to Bus 1 Slot 5
        _probe_slot_case(
            args.simh, args.prom_bin, td, "mser_simba_b_1_5",
            ["set mser enable", "set mser slot=1:5"],
            "/pci@1f,0/pci@1,1/serial@5", "/pci@1f,0/pci@1,1",
            expect_present=True, expect_bar0=0xC400, expect_bar1=0xC420, expect_ino=0x08,
            expect_in_banner="/pci@1f,0/pci@1,1/serial@5",
            forbid_in_banner=["/serial@4", "/pci@1f,0/pci@1,0/serial@"],
        )

        # 3. Relocated across bridge to Simba A (Bus 2, Slot 2)
        _probe_slot_case(
            args.simh, args.prom_bin, td, "mser_simba_a_2_2",
            ["set mser enable", "set mser slot=2:2"],
            "/pci@1f,0/pci@1,0/serial@2", "/pci@1f,0/pci@1,0",
            expect_present=True, expect_bar0=0x200000, expect_bar1=0x200020, expect_ino=0x11,
            expect_in_banner="/pci@1f,0/pci@1,0/serial@2",
            forbid_in_banner=["/pci@1f,0/pci@1,1/serial@"],
        )

        # 4. Verify old serial@4 absent when MSER moved to 2:2 and absent when disabled
        _probe_slot_case(
            args.simh, args.prom_bin, td, "mser_disabled",
            ["set mser disable"],
            "/pci@1f,0/pci@1,1/serial@4", "/pci@1f,0/pci@1,1",
            expect_present=False,
            forbid_in_banner=["serial@4", "serial@5", "serial@2", "pci1415,9501"],
        )

        # 5. Live ATA/ATAPI IDENTIFY + dynamic RAM + Paper White #FFFFFF splash verification
        dummy_disk = os.path.join(td, "disk0.img")
        dummy_cd = os.path.join(td, "cd2.iso")
        snap_ppm = os.path.join(td, "splash_white.ppm")
        with open(dummy_disk, "wb") as f:
            f.seek(16 * 1024 * 1024 - 1)
            f.write(b"\x00")
        with open(dummy_cd, "wb") as f:
            f.seek(4 * 1024 * 1024 - 1)
            f.write(b"\x00")

        rc, out, err = _run_simh(args.simh, [
            "set cpu 512M",
            "set mser slot=2:2",
            f"attach ide0 {dummy_disk}",
            f"attach ide2 {dummy_cd}",
            f"attach rom {args.prom_bin}",
            "reset all",
            f"set m64 snapshot={snap_ppm}",
            "run",
            "quit",
        ])
        assert rc == 0, f"identify run failed rc={rc} err={err}"
        assert "512 MB memory installed." in out, out
        assert "Bank 0: 256 MB" in out and "Bank 1: 256 MB" in out, out
        assert "SIMH ULTRA5 DISK" in out and "16 MB" in out, f"Missing live ATA IDENTIFY disk:\n{out}"
        assert "CD-ROM XM-6201TA" in out and "CD-ROM" in out, f"Missing live ATAPI IDENTIFY cdrom:\n{out}"
        assert "/pci@1f,0/pci@1,0/serial@2" in out, f"Missing Simba A MSER banner line:\n{out}"
        # Verify 6-line compact Interlocking S-Diamond ASCII emblem
        assert "/###/\\###\\" in out and "rumblesnort (github.com/rumblesnort/simh-ng)" in out, out
        # Verify Paper White (#FFFFFF) background pixel in splash PPM
        with open(snap_ppm, "rb") as f:
            hdr_end = 0
            nl = 0
            raw = f.read()
            while nl < 3:
                if raw[hdr_end] == 10:
                    nl += 1
                hdr_end += 1
            bg_rgb = tuple(raw[hdr_end:hdr_end + 3])
        assert bg_rgb == (255, 255, 255), f"Expected Paper White #FFFFFF splash bg, got RGB={bg_rgb}"
        print(f"[PASS] live_ata_identify_512m_paperwhite_splash (bg={bg_rgb})")

        # 6. Invalid slot rejection
        rc, out, err = _run_simh(args.simh, [
            "set mser slot=1:1",
            "set mser slot=3:0",
            "quit",
        ])
        assert "unsupported expansion slot" in out, f"Expected slot rejection:\n{out}"
        print("[PASS] invalid_slot_rejected")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
