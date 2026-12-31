#!/usr/bin/env python3
# test_miata_vga.py: Miata PCI VGA / PBXGA (21030 TGA) & i8042 PS/2 Regression Suite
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

"""Regression suite for Miata PCI VGA / PBXGA-AA (21030 TGA) & i8042 PS/2:
  1. CLI display/model/capture mode verification.
  2. Bare-metal EV56 PBXGA (PCI1 1011:0004, MMIO, Bt485 RAMDAC, LFB) & i8042 PS/2 test.
  3. Bare-metal EV56 S3Trio64 VGA text (0xB8000), DAC/CRTC, and 0x3BC LPT isolation test.
  4. Optional NetBSD 11.1 and OpenBSD 8.0 live-ISO tga0/wsdisplay0/VRAM_WRITES checks.
"""

import argparse
import os
import pty
import re
import select
import struct
import subprocess
import sys
import tempfile
import time

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.normpath(os.path.join(FW_DIR, "..", "..", ".."))
PALCODE_DIR = os.path.normpath(os.path.join(FW_DIR, "..", "..", "PALcode"))
sys.path.insert(0, os.path.join(PALCODE_DIR, "tools"))
import alpha_asm


def find_image(subpath: str, filename: str) -> str:
    env_dir = os.environ.get("SIMH_IMAGES_DIR")
    candidates = []
    if env_dir:
        candidates.extend([os.path.join(env_dir, subpath, filename), os.path.join(env_dir, filename)])
    candidates.extend([
        os.path.join(REPO_ROOT, "..", "simh-images", subpath, filename),
        os.path.join(REPO_ROOT, "..", "simh-images", filename),
    ])
    for c in candidates:
        if os.path.exists(c):
            return c
    return ""


def build_srm_boot_disk(payload: bytes, out_disk: str) -> None:
    """Create raw disk image with valid Alpha SRM bootblock in sector 0."""
    sec_cnt = (len(payload) + 511) // 512
    padded = payload.ljust(sec_cnt * 512, b"\x00")
    bb = bytearray(512)
    struct.pack_into("<QQQ", bb, 480, sec_cnt, 1, 0)
    chk = sum(struct.unpack("<63Q", bb[:504])) & 0xFFFFFFFFFFFFFFFF
    struct.pack_into("<Q", bb, 504, chk)
    with open(out_disk, "wb") as f:
        f.write(bb)
        f.write(padded)


def assemble_payload(src_text: str, tmp_dir: str, name: str) -> bytes:
    src_path = os.path.join(tmp_dir, f"{name}.S")
    bin_path = os.path.join(tmp_dir, f"{name}.bin")
    with open(src_path, "w") as f:
        f.write(src_text)
    asm_py = os.path.join(PALCODE_DIR, "tools", "alpha_asm.py")
    subprocess.run([sys.executable, asm_py, src_path, "-o", bin_path, "--format", "bin", "--base", "0x20000000"], check=True)
    with open(bin_path, "rb") as f:
        return f.read()


def run_baremetal_test(simh_bin: str, fw_bin: str, disk_img: str, simh_setup: str,
                       expect_str: str, timeout: float = 15.0) -> str:
    master, slave = pty.openpty()
    proc = subprocess.Popen([simh_bin], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = bytearray()

    def read_until(pat: bytes, tout: float, start: int = 0) -> bool:
        t0 = time.monotonic()
        while time.monotonic() - t0 < tout:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                try:
                    chunk = os.read(master, 4096)
                except OSError:
                    return False
                if not chunk:
                    return False
                buf.extend(chunk)
                if pat in buf[start:]:
                    return True
        return False

    try:
        if not read_until(b"sim>", 5.0):
            raise RuntimeError("Timed out waiting for sim> prompt")
        cmds = (
            f"SET CPU 64M\n"
            f"{simh_setup}"
            f"ATTACH DKA0 {disk_img}\n"
            f"LOAD -O {fw_bin} 400000\n"
            f"DEP PC 400250\n"
            f"DEP R26 400240\n"
            f"DEP R30 400000\n"
            f'EXPECT "{expect_str}" E VGA VRAM_WRITES; QUIT\n'
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">>> ", 5.0):
            raise RuntimeError("Timed out waiting for SRM >>> prompt")
        os.write(master, b"BOOT\r")
        if not read_until(b"Goodbye", timeout):
            out = buf.decode("latin1", errors="replace")
            raise AssertionError(f"Timed out waiting for {expect_str!r}:\n{out[-1500:]}")
        out = buf.decode("latin1", errors="replace")
        if expect_str not in out:
            raise AssertionError(f"Missing {expect_str!r} in:\n{out[-1500:]}")
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=2)
        return out
    finally:
        try:
            os.close(master)
        except OSError:
            pass
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def test_cli_display_modes(simh_bin: str) -> None:
    script = (
        "SET VGA ENABLE\n"
        "SET VGA HEADLESS\n"
        "SET VGA CAPTURE\n"
        "SET VGA PBXGA\n"
        "SHOW VGA\n"
        "SHOW VGA DISPLAY\n"
        "SET VGA S3VIRGE\n"
        "SET VGA MACH64\n"
        "SET VGA MILLENNIUM\n"
        "SET VGA 4D40T\n"
        "SET VGA S3TRIO64\n"
        "SET VGA NOCAPTURE\n"
        "SHOW VGA DISPLAY\n"
        "QUIT\n"
    )
    res = subprocess.run([simh_bin], input=script, text=True, capture_output=True, timeout=10)
    out = res.stdout + res.stderr
    if res.returncode != 0 or "%SIM-ERROR" in out:
        raise AssertionError(f"CLI display test failed (rc={res.returncode}):\n{out}")
    for exp in (
        "HEADLESS 640x480 PBXGA (CAPTURE, SDL2 available, 0 VRAM writes)",
        "HEADLESS 640x400 S3TRIO64 (NOCAPTURE, SDL2 available, 0 VRAM writes)",
    ):
        if exp not in out:
            raise AssertionError(f"Missing {exp!r} in CLI output:\n{out}")
    print("[PASS] CLI VGA display modes, models, and CAPTURE/NOCAPTURE")


PBXGA_ASM = r"""
.set    PYXIS_BWX_MEM_BASE,  0x0000008800000000
.set    PYXIS_BWX_IO_BASE,   0x0000008900000000
.set    PYXIS_BWX_CFG1_BASE, 0x0000008B00000000

.text
_start:
    BR      r27, 1f
1:  LDA     r27, -4(r27)

    ; 1. Verify PCI1 slot 12 (PBXGA 1011:0004) & BAR0 (0x06000008)
    LDQ     r1, (cfg_vga - _start)(r27)
    LDL     r2, 0x00(r1)
    LDQ     r3, (exp_vid - _start)(r27)
    CMPEQ   r2, r3, r4
    BEQ     r4, fail
    LDL     r2, 0x10(r1)
    LDQ     r3, (exp_bar0 - _start)(r27)
    CMPEQ   r2, r3, r4
    BEQ     r4, fail

    ; 2. Verify TGA MMIO: DEEP(0x50)=0, GREV(0x54)=3, VHCR(0x64)=0xA0, VVCR(0x68)=0x1E0, VVVR(0x6C)=1
    LDQ     r1, (tga_mmio - _start)(r27)
    LDL     r2, 0x50(r1)
    BNE     r2, fail
    LDL     r2, 0x54(r1)
    CMPEQ   r2, 3, r4
    BEQ     r4, fail
    LDL     r2, 0x64(r1)
    CMPEQ   r2, 0xA0, r4
    BEQ     r4, fail
    LDL     r2, 0x68(r1)
    LDQ     r3, (exp_vvcr - _start)(r27)
    CMPEQ   r2, r3, r4
    BEQ     r4, fail
    LDL     r2, 0x6C(r1)
    CMPEQ   r2, 1, r4
    BEQ     r4, fail

    ; 3. Bt485 RAMDAC write/readback via EPSR(0xC0) & EPDR(0x1F0)
    ; Write palette addr 0x10 (reg 0)
    LDA     r2, 0x0010(r31)
    STL     r2, 0x1F0(r1)
    ; Write R=0x12, G=0x34, B=0x56 (reg 1 => 0x0200 | val)
    LDA     r2, 0x0212(r31)
    STL     r2, 0x1F0(r1)
    LDA     r2, 0x0234(r31)
    STL     r2, 0x1F0(r1)
    LDA     r2, 0x0256(r31)
    STL     r2, 0x1F0(r1)
    ; Select read palette addr 0x10 (reg 3 => 0x0610)
    LDA     r2, 0x0610(r31)
    STL     r2, 0x1F0(r1)
    ; Set EPSR = (1 << 1) | 1 = 3 (read reg 1)
    LDA     r2, 3(r31)
    STL     r2, 0xC0(r1)
    LDL     r2, 0x1F0(r1)
    SRL     r2, 16, r2
    AND     r2, 0xFF, r2
    CMPEQ   r2, 0x12, r4
    BEQ     r4, fail
    LDL     r2, 0x1F0(r1)
    SRL     r2, 16, r2
    AND     r2, 0xFF, r2
    CMPEQ   r2, 0x34, r4
    BEQ     r4, fail
    LDL     r2, 0x1F0(r1)
    SRL     r2, 16, r2
    AND     r2, 0xFF, r2
    CMPEQ   r2, 0x56, r4
    BEQ     r4, fail

    ; 4. TGA LFB (0x06200000) 4-dword write/readback
    LDQ     r1, (tga_lfb - _start)(r27)
    LDQ     r3, (pat_lfb - _start)(r27)
    STL     r3, 0(r1)
    STL     r3, 4(r1)
    STL     r3, 8(r1)
    STL     r3, 12(r1)
    MB
    LDL     r2, 0(r1)
    CMPEQ   r2, r3, r4
    BEQ     r4, fail
    LDL     r2, 12(r1)
    CMPEQ   r2, r3, r4
    BEQ     r4, fail

    ; 5. i8042 PS/2 self-test (0xAA -> 0x55), KBD ID (0xF2 -> FA AB 83), AUX (D4 F4 -> FA, D4 E9 -> FA 20 02 64)
    LDQ     r1, (io_base - _start)(r27)
    LDA     r2, 0xAA(r31)
    STB     r2, 0x64(r1)
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0x55, r4
    BEQ     r4, fail

    LDA     r2, 0xF2(r31)
    STB     r2, 0x60(r1)
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0xFA, r4
    BEQ     r4, fail
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0xAB, r4
    BEQ     r4, fail
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0x83, r4
    BEQ     r4, fail

    LDA     r2, 0xD4(r31)
    STB     r2, 0x64(r1)
    LDA     r2, 0xF4(r31)
    STB     r2, 0x60(r1)
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0xFA, r4
    BEQ     r4, fail

    LDA     r2, 0xD4(r31)
    STB     r2, 0x64(r1)
    LDA     r2, 0xE9(r31)
    STB     r2, 0x60(r1)
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0xFA, r4
    BEQ     r4, fail
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0x20, r4
    BEQ     r4, fail
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0x02, r4
    BEQ     r4, fail
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0x64, r4
    BEQ     r4, fail

    LDA     r2, 0xD4(r31)
    STB     r2, 0x64(r1)
    LDA     r2, 0xF5(r31)
    STB     r2, 0x60(r1)
    LDBU    r2, 0x60(r1)
    CMPEQ   r2, 0xFA, r4
    BEQ     r4, fail

    LDA     r16, (msg_pass - _start)(r27)
    BSR     r26, puts
    CALL_PAL 0

fail:
    LDA     r16, (msg_fail - _start)(r27)
    BSR     r26, puts
    CALL_PAL 0

puts:
    LDQ     r1, (io_base - _start)(r27)
    LDA     r1, 0x3F8(r1)
2:  LDBU    r2, 0(r16)
    BEQ     r2, 3f
4:  LDBU    r3, 5(r1)
    AND     r3, 0x20, r3
    BEQ     r3, 4b
    STB     r2, 0(r1)
    MB
    LDA     r16, 1(r16)
    BR      r31, 2b
3:  RET     r31, (r26), 1

.align 3
cfg_vga:  .quad 0xFFFFFC0000000000 | PYXIS_BWX_CFG1_BASE + (1 << 16) + (12 << 11)
tga_mmio: .quad 0xFFFFFC0000000000 | PYXIS_BWX_MEM_BASE + 0x06100000
tga_lfb:  .quad 0xFFFFFC0000000000 | PYXIS_BWX_MEM_BASE + 0x06200000
io_base:  .quad 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE
exp_vid:  .quad 0x0000000000041011
exp_bar0: .quad 0x0000000006000008
exp_vvcr: .quad 0x00000000000001E0
pat_lfb:  .quad 0x0000000012345678
msg_pass: .asciz "[PASS] PBXGA (21030 TGA + Bt485 + LFB) & i8042 PS/2\r\nALL PBXGA TESTS PASSED\r\n"
msg_fail: .asciz "[FAIL] PBXGA / i8042 test failed\r\n"
"""


VGATEXT_ASM = r"""
.set    PYXIS_BWX_MEM_BASE,  0x0000008800000000
.set    PYXIS_BWX_IO_BASE,   0x0000008900000000
.set    PYXIS_BWX_CFG1_BASE, 0x0000008B00000000

.text
_start:
    BR      r27, 1f
1:  LDA     r27, -4(r27)

    ; 1. Verify PCI1 slot 12 (S3Trio64 5333:8811) & BAR0 (0x06000000)
    LDQ     r1, (cfg_vga - _start)(r27)
    LDL     r2, 0x00(r1)
    LDQ     r3, (exp_vid - _start)(r27)
    CMPEQ   r2, r3, r4
    BEQ     r4, fail
    LDL     r2, 0x10(r1)
    LDQ     r3, (exp_bar0 - _start)(r27)
    CMPEQ   r2, r3, r4
    BEQ     r4, fail

    ; 2. VGA DAC write/readback (index 5 = 0x11, 0x22, 0x33) & CRTC cursor (0x0E=1, 0x0F=0x50)
    LDQ     r1, (io_base - _start)(r27)
    LDA     r2, 5(r31)
    STB     r2, 0x3C8(r1)
    LDA     r2, 0x11(r31)
    STB     r2, 0x3C9(r1)
    LDA     r2, 0x22(r31)
    STB     r2, 0x3C9(r1)
    LDA     r2, 0x33(r31)
    STB     r2, 0x3C9(r1)
    LDA     r2, 5(r31)
    STB     r2, 0x3C7(r1)
    LDBU    r2, 0x3C9(r1)
    CMPEQ   r2, 0x11, r4
    BEQ     r4, fail
    LDBU    r2, 0x3C9(r1)
    CMPEQ   r2, 0x22, r4
    BEQ     r4, fail
    LDBU    r2, 0x3C9(r1)
    CMPEQ   r2, 0x33, r4
    BEQ     r4, fail

    LDA     r2, 0x0E(r31)
    STB     r2, 0x3D4(r1)
    LDA     r2, 0x01(r31)
    STB     r2, 0x3D5(r1)
    LDBU    r2, 0x3D5(r1)
    CMPEQ   r2, 1, r4
    BEQ     r4, fail

    ; 3. LPT1 isolation: 0x3BC must return 0xFF when LPT is disabled
    LDBU    r2, 0x3BC(r1)
    CMPEQ   r2, 0xFF, r4
    BEQ     r4, fail

    ; 4. VGA Text Buffer (0xB8000): write 'H'(0x0748), 'i'(0x0769) & read back
    LDQ     r1, (vga_text - _start)(r27)
    LDA     r2, 0x0748(r31)
    STW     r2, 0(r1)
    LDA     r2, 0x0769(r31)
    STW     r2, 2(r1)
    MB
    LDWU    r3, 0(r1)
    LDA     r2, 0x0748(r31)
    CMPEQ   r3, r2, r4
    BEQ     r4, fail
    LDWU    r3, 2(r1)
    LDA     r2, 0x0769(r31)
    CMPEQ   r3, r2, r4
    BEQ     r4, fail

    LDA     r16, (msg_pass - _start)(r27)
    BSR     r26, puts
    CALL_PAL 0

fail:
    LDA     r16, (msg_fail - _start)(r27)
    BSR     r26, puts
    CALL_PAL 0

puts:
    LDQ     r1, (io_base - _start)(r27)
    LDA     r1, 0x3F8(r1)
2:  LDBU    r2, 0(r16)
    BEQ     r2, 3f
4:  LDBU    r3, 5(r1)
    AND     r3, 0x20, r3
    BEQ     r3, 4b
    STB     r2, 0(r1)
    MB
    LDA     r16, 1(r16)
    BR      r31, 2b
3:  RET     r31, (r26), 1

.align 3
cfg_vga:  .quad 0xFFFFFC0000000000 | PYXIS_BWX_CFG1_BASE + (1 << 16) + (12 << 11)
vga_text: .quad 0xFFFFFC0000000000 | PYXIS_BWX_MEM_BASE + 0x000B8000
io_base:  .quad 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE
exp_vid:  .quad 0xFFFFFFFF88115333
exp_bar0: .quad 0x0000000006000000
msg_pass: .asciz "[PASS] S3Trio64 VGA Text (0xB8000) + DAC/CRTC + 0x3BC isolation\r\nALL VGA TEXT TESTS PASSED\r\n"
msg_fail: .asciz "[FAIL] S3Trio64 VGA text test failed\r\n"
"""


def test_baremetal_pbxga_and_i8042(simh_bin: str, fw_bin: str) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        payload = assemble_payload(PBXGA_ASM, tmp, "pbxga_test")
        dsk = os.path.join(tmp, "pbxga.dsk")
        build_srm_boot_disk(payload, dsk)
        out = run_baremetal_test(
            simh_bin, fw_bin, dsk,
            "SET VGA ENABLE\nSET VGA PBXGA\nSET VGA HEADLESS\n",
            "ALL PBXGA TESTS PASSED",
        )
        m = re.search(r"VRAM_WRITES:\s*([0-9]+)", out)
        writes = int(m.group(1)) if m else 0
        if writes < 4:
            raise AssertionError(f"Expected VRAM_WRITES >= 4, got {writes}:\n{out}")
        print(f"[PASS] Bare-metal PBXGA + Bt485 + i8042 PS/2 (VRAM_WRITES={writes})")


def test_baremetal_vga_text_and_lpt_isolation(simh_bin: str, fw_bin: str) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        payload = assemble_payload(VGATEXT_ASM, tmp, "vgatext_test")
        dsk = os.path.join(tmp, "vgatext.dsk")
        build_srm_boot_disk(payload, dsk)
        out = run_baremetal_test(
            simh_bin, fw_bin, dsk,
            "SET VGA ENABLE\nSET VGA S3TRIO64\nSET VGA HEADLESS\nSET LPT DISABLE\n",
            "ALL VGA TEXT TESTS PASSED",
        )
        m = re.search(r"VRAM_WRITES:\s*([0-9]+)", out)
        writes = int(m.group(1)) if m else 0
        if writes < 2:
            raise AssertionError(f"Expected VRAM_WRITES >= 2, got {writes}:\n{out}")
        print(f"[PASS] Bare-metal S3Trio64 VGA Text + DAC/CRTC + 0x3BC isolation (VRAM_WRITES={writes})")


def run_os_vga_check(simh_bin: str, fw_bin: str, setup_cmds: str, srm_boot: str,
                      boot_cmd: str | None, wait_pats: list[bytes], expected: tuple[str, ...],
                      label: str) -> None:
    master, slave = pty.openpty()
    proc = subprocess.Popen([simh_bin], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = bytearray()

    def read_until(pats: list[bytes], tout: float, start: int = 0) -> bytes | None:
        t0 = time.monotonic()
        while time.monotonic() - t0 < tout:
            r, _, _ = select.select([master], [], [], 0.1)
            if r:
                try:
                    chunk = os.read(master, 4096)
                except OSError:
                    return None
                if not chunk:
                    return None
                buf.extend(chunk)
                for p in pats:
                    if p in buf[start:]:
                        return p
        return None

    try:
        if read_until([b"sim>"], 5.0) is None:
            raise RuntimeError(f"[{label}] Timed out waiting for sim>")
        cmds = (
            f"SET CPU 256M\nSET BCACHE 2M\nSET RTC DS1287\n"
            f"{setup_cmds}"
            f"LOAD -O {fw_bin} 400000\nDEP PC 400250\nDEP R26 400240\nDEP R30 400000\nGO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if read_until([b">>> "], 15.0) is None:
            raise RuntimeError(f"[{label}] Timed out waiting for SRM >>>")
        os.write(master, (srm_boot + "\r").encode("ascii"))
        if boot_cmd is not None:
            if read_until([b"boot>"], 30.0) is None:
                raise RuntimeError(f"[{label}] Timed out waiting for boot>")
            os.write(master, (boot_cmd + "\r").encode("ascii"))
        if read_until(wait_pats, 90.0) is None:
            out = buf.decode("latin1", errors="replace")
            raise AssertionError(f"[{label}] Boot timed out:\n{out[-1500:]}")
        mark = len(buf)
        os.write(master, b"\x05")
        if read_until([b"sim>"], 5.0, mark) is None:
            raise AssertionError(f"[{label}] Failed to break to sim>")
        mark2 = len(buf)
        os.write(master, b"E VGA VRAM_WRITES\nQUIT\n")
        read_until([b"Goodbye"], 5.0, mark2)
        out = buf.decode("latin1", errors="replace")
        for exp in expected:
            if exp not in out:
                raise AssertionError(f"[{label}] Missing {exp!r} in:\n{out[-2000:]}")
        m = re.search(r"VRAM_WRITES:\s*([0-9]+)", out[mark2:])
        writes = int(m.group(1)) if m else 0
        if writes <= 0:
            raise AssertionError(f"[{label}] Expected VRAM_WRITES > 0, got {writes}")
        print(f"[PASS] {label} (tga0 + wsdisplay0, VRAM_WRITES={writes})")
    finally:
        try:
            os.close(master)
        except OSError:
            pass
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", "miata"))
    ap.add_argument("--fw-bin", default=os.path.join(FW_DIR, "build", "miata_fw.bin"))
    ap.add_argument("--no-os", action="store_true", help="Skip NetBSD/OpenBSD ISO checks")
    args = ap.parse_args()

    test_cli_display_modes(args.simh)
    test_baremetal_pbxga_and_i8042(args.simh, args.fw_bin)
    test_baremetal_vga_text_and_lpt_isolation(args.simh, args.fw_bin)

    if not args.no_os:
        nbsd_iso = find_image("netbsd", "NetBSD-11.1-alpha.iso")
        if nbsd_iso:
            run_os_vga_check(
                args.simh, args.fw_bin,
                f"SET VGA ENABLE\nSET VGA PBXGA\nSET VGA HEADLESS\nSET LPT ENABLE\nSET DKA0 CDROM\nATTACH -R DKA0 {nbsd_iso}\n",
                "BOOT -FL S DKA0", None,
                [b"Terminal type?", b"Enter pathname of shell"],
                ("tga0 at pci1 dev 12 function 0", "wsdisplay0 at tga0", "pckbc0"),
                "NetBSD 11.1 PBXGA",
            )
        else:
            print("[SKIP] NetBSD 11.1 ISO not found")

        obsd_iso = find_image("openbsd", "install80.iso")
        if obsd_iso:
            run_os_vga_check(
                args.simh, args.fw_bin,
                f"SET VGA ENABLE\nSET VGA PBXGA\nSET VGA HEADLESS\nSET DKA0 CDROM\nATTACH -R DKA0 {obsd_iso}\n",
                "BOOT DKA0", "boot -s",
                [b"erase ^?", b"(S)hell?", b"RETURN for sh:"],
                ('tga0 at pci1 dev 12 function 0 "DEC 21030" rev 0x03: DC21030 step C, board type T8-02',
                 "tga0: 640 x 480, 8bpp, Bt485 RAMDAC",
                 "wsdisplay0 at tga0",
                 "wskbd0: connecting to wsdisplay0"),
                "OpenBSD 8.0 PBXGA",
            )
        else:
            print("[SKIP] OpenBSD 8.0 ISO not found")

    print("ALL MIATA VGA REGRESSION TESTS PASSED")


if __name__ == "__main__":
    main()
