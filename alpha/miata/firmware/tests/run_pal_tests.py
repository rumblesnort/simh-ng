#!/usr/bin/env python3
# run_pal_tests.py: End-to-End Clean-Room Alpha PALcode & Firmware Test Runner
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

"""Build pal_verify.bin onto a synthetic Alpha SRM bootblock disk image and run
end-to-end verification inside miata:
  1. Boot clean-room miata_fw.bin -> SRM prompt (>>>)
  2. Issue 'BOOT' -> QLogic ISP1020 reads LBN 0 bootblock, validates checksum,
     loads pal_verify.bin to VA 0x20000000, and jumps via HW_REI
  3. Verify HWRPB + CRB callbacks, OSF/1 PALcode, and OpenVMS PALcode tests pass.
"""

import argparse
import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import time

FW_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PALCODE_DIR = os.path.normpath(os.path.join(FW_DIR, "..", "..", "PALcode"))
sys.path.insert(0, os.path.join(PALCODE_DIR, "tools"))
import alpha_asm


def build_srm_boot_disk(payload: bytes, out_disk: str) -> None:
    """Create raw disk image with valid Alpha SRM bootblock in sector 0 ([AARM3] Sec 26.3)."""
    sec_cnt = (len(payload) + 511) // 512
    padded_payload = payload.ljust(sec_cnt * 512, b"\x00")
    bb = bytearray(512)
    struct.pack_into("<QQQ", bb, 480, sec_cnt, 1, 0)  # count=sec_cnt, start_lbn=1, flags=0
    qwords = struct.unpack("<63Q", bb[:504])
    chk = sum(qwords) & 0xFFFFFFFFFFFFFFFF
    struct.pack_into("<Q", bb, 504, chk)
    with open(out_disk, "wb") as f:
        f.write(bb)
        f.write(padded_payload)


def run_simh_session(simh_bin: str, fw_bin: str, disk_img: str, timeout: float = 15.0) -> str:
    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [simh_bin],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        close_fds=True,
    )
    os.close(slave)

    buf = bytearray()

    def read_until(pat: bytes, tout: float) -> bool:
        t0 = time.monotonic()
        while time.monotonic() - t0 < tout:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                chunk = os.read(master, 4096)
                if not chunk:
                    return False
                buf.extend(chunk)
                if pat in buf:
                    return True
        return False

    try:
        if not read_until(b"sim>", 5.0):
            raise RuntimeError("Timed out waiting for sim> prompt")

        cmds = (
            f"SET CPU 256M\n"
            f"ATTACH DKA0 {disk_img}\n"
            f"LOAD -O {fw_bin} 400000\n"
            f"DEP PC 400250\n"
            f"DEP R26 400240\n"
            f"DEP R30 400000\n"
            f'EXPECT "ALL CLEAN-ROOM PAL TESTS PASSED" QUIT\n'
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">>> ", 5.0):
            raise RuntimeError("Timed out waiting for SRM >>> prompt")

        os.write(master, b"BOOT\r")
        ok = read_until(b"Goodbye", timeout)
        out = buf.decode("latin1", errors="replace")
        if not ok or "ALL CLEAN-ROOM PAL TESTS PASSED" not in out:
            raise AssertionError(f"PALcode verification failed!\nOutput:\n{out}")
        proc.wait(timeout=3)
        return out
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=3.0)
        try:
            os.kill(proc.pid, 0)
            raise AssertionError(f"Simulator PID {proc.pid} still alive after cleanup")
        except ProcessLookupError:
            pass
        os.close(master)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=True)
    ap.add_argument("--fw-bin", required=True)
    ap.add_argument("--fw-elf", required=False)
    args = ap.parse_args()

    verify_src = os.path.join(FW_DIR, "tests", "pal_verify.S")
    out_dir = os.path.join(FW_DIR, "tests", "build")
    os.makedirs(out_dir, exist_ok=True)
    payload, _, base, _ = alpha_asm.assemble(verify_src, default_base=0x20000000)
    print(f"Assembled test suite pal_verify.S ({len(payload)} bytes at 0x{base:X})")

    with tempfile.NamedTemporaryFile("wb", suffix=".img", delete=False) as tf:
        disk_path = tf.name
    try:
        build_srm_boot_disk(payload, disk_path)
        out = run_simh_session(args.simh, args.fw_bin, disk_path)
        for line in out.splitlines():
            if any(k in line for k in ("Clean-Room", "[TEST]", "[PASS]", "[FAIL]", "ALL CLEAN-ROOM", "Booting DKA0")):
                print(line.strip())
    finally:
        if os.path.exists(disk_path):
            os.remove(disk_path)

    # Also verify ELF64 direct load cleanly reaches SRM banner without -O/DEP
    if args.fw_elf:
        cmd = f'SET CPU 256M\nLOAD {args.fw_elf}\nEXPECT ">>> " QUIT\nGO\n'
        res = subprocess.run([args.simh], input=cmd, text=True, capture_output=True, timeout=15)
        if "simh-ng Alpha Miata 433au Clean-Room SRM Firmware" not in res.stdout:
            raise AssertionError(f"ELF64 boot check failed!\n{res.stdout}")
        print("[PASS] ELF64 direct LOAD & boot check verified")

        # Multi-model SET CPU verification (433a/au, 500a/au, 600a/au)
        miata_models = [
            ("433a",  "Miata 433a Clean-Room SRM Firmware",  "433 MHz", 433000000, 433, 33),
            ("433au", "Miata 433au Clean-Room SRM Firmware", "433 MHz", 433000000, 433, 34),
            ("500a",  "Miata 500a Clean-Room SRM Firmware",  "500 MHz", 500000000, 500, 33),
            ("500au", "Miata 500au Clean-Room SRM Firmware", "500 MHz", 500000000, 500, 34),
            ("600a",  "Miata 600a Clean-Room SRM Firmware",  "600 MHz", 600000000, 600, 33),
            ("600au", "Miata 600au Clean-Room SRM Firmware", "600 MHz", 600000000, 600, 34),
        ]
        for mod, banner_mod, mhz_str, cyc_hz, smm, namelen in miata_models:
            mcmd = (
                f"SET CPU 256M\n"
                f"SET CPU {mod}\n"
                f"SHOW CPU MODEL\n"
                f"LOAD {args.fw_elf}\n"
                f'EXPECT ">>> "\n'
                f"GO\n"
                f"EX -P 2070\n"
                f"EX -P 2900\n"
                f"EX -P 2928\n"
                f"QUIT\n"
            )
            mres = subprocess.run([args.simh], input=mcmd, text=True, capture_output=True, timeout=15)
            mout = mres.stdout + mres.stderr
            if f"WorkStation {mod} (Miata)" not in mout:
                raise AssertionError(f"SHOW CPU MODEL failed for {mod}:\n{mout}")
            if banner_mod not in mout or mhz_str not in mout:
                raise AssertionError(f"SRM banner failed for {mod}:\n{mout}")
            if f"{cyc_hz:016X}" not in mout or f"{smm:016X}" not in mout or f"{namelen:016X}" not in mout:
                raise AssertionError(f"HWRPB/DSRDB mismatch for {mod}:\n{mout}")
        print("[PASS] Multi-model Miata SET CPU (433a/au, 500a/au, 600a/au) verified")

        # Verify SRM Graphics Console CTB Type 4 (SET VGA GRAPHICS -> ctb_term_type=3, ctb_turboslot=0x3010C)
        gcmd = (
            f"SET CPU 256M\n"
            f"SET VGA ENABLE\n"
            f"SET VGA PBXGA\n"
            f"SET VGA GRAPHICS\n"
            f"SHOW VGA CONSOLE\n"
            f"LOAD {args.fw_elf}\n"
            f'EXPECT ">>> "\n'
            f"GO\n"
            f"EX -P 20B8\n"
            f"EX -P 2438\n"
            f"EX -P 24F0\n"
            f"QUIT\n"
        )
        gres = subprocess.run([args.simh], input=gcmd, text=True, capture_output=True, timeout=15)
        gout = gres.stdout + gres.stderr
        for expected in ("console=graphics", "0000000000000400", "0000000000000003", "000000000003010C"):
            if expected not in gout:
                raise AssertionError(f"Miata graphics CTB mismatch ({expected}):\n{gout}")
        print("[PASS] Miata SRM Graphics Console CTB Type 4 (ctb_term_type=3, turboslot=0x3010C) verified")

    return 0


if __name__ == "__main__":
    sys.exit(main())
