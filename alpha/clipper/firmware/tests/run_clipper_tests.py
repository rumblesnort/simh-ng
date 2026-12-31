#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Run clean-room EV6 Clipper firmware & PALcode verification tests via SRM BOOT DKA0."""

import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(HERE)
SIM = os.path.abspath(os.path.join(FW_DIR, "..", "..", "..", "BIN", "clipper"))
FW_ELF = os.path.join(FW_DIR, "build", "clipper_fw.elf")
TEST_BIN = os.path.join(HERE, "build", "pal_ev6_verify.bin")


def build_srm_boot_disk(payload: bytes, out_disk: str) -> None:
    sec_cnt = (len(payload) + 511) // 512
    padded = payload.ljust(sec_cnt * 512, b"\x00")
    bb = bytearray(512)
    struct.pack_into("<QQQ", bb, 480, sec_cnt, 1, 0)
    chk = sum(struct.unpack("<63Q", bb[:504])) & 0xFFFFFFFFFFFFFFFF
    struct.pack_into("<Q", bb, 504, chk)
    with open(out_disk, "wb") as f:
        f.write(bb)
        f.write(padded)


def main() -> int:
    if not os.path.exists(SIM) or not os.path.exists(FW_ELF) or not os.path.exists(TEST_BIN):
        print("ERROR: simulator, firmware, or test binary missing", file=sys.stderr)
        return 1

    with tempfile.NamedTemporaryFile(suffix=".dsk", delete=False) as tf:
        disk_path = tf.name

    try:
        build_srm_boot_disk(open(TEST_BIN, "rb").read(), disk_path)
        script = (
            f"set cpu 256m\n"
            f"attach dka0 {disk_path}\n"
            f"load {FW_ELF}\n"
            f"dep palmode 1\n"
            f"dep pc 10000\n"
            f'expect ">>> " send "BOOT DKA0\\r"; continue\n'
            f"go\n"
            f"quit\n"
        )
        proc = subprocess.run([SIM], input=script, text=True, capture_output=True, timeout=15)
        out = proc.stdout + proc.stderr
        print(out)
        if "ALL CLEAN-ROOM EV6 CLIPPER TESTS PASSED" not in out:
            print("FAIL: expected pass banner not found", file=sys.stderr)
            return 1

        # Multi-model SET CPU verification (ES40, ES45, DS20, DS20E, DS10, DP264)
        clipper_models = [
            ("ES40",  "AlphaServer ES40",  "simh-ng Alpha Clipper (ES40 / EV6) Clean-Room SRM Firmware",     34, 0x1401, 500000000,  8,  2016, "0000000000004000"),
            ("ES45",  "AlphaServer ES45",  "simh-ng Alpha Privateer (ES45 / EV68CB) Clean-Room SRM Firmware", 38, 0x0401, 1000000000, 12, 2026, "0000000000004000"),
            ("DS20",  "AlphaServer DS20",  "simh-ng Alpha Goldrush (DS20 / EV6) Clean-Room SRM Firmware",     34, 0x1801, 500000000,  8,  2009, "0000000000004000"),
            ("DS20E", "AlphaServer DS20E", "simh-ng Alpha Goldrush (DS20E / EV67) Clean-Room SRM Firmware",   34, 0x1801, 667000000,  11, 2019, "0000000000004000"),
            ("DS10",  "AlphaServer DS10",  "simh-ng Alpha Webbrick (DS10 / EV6) Clean-Room SRM Firmware",     34, 0x1C01, 466000000,  8,  2017, "0000000000000000"),
            ("DP264", "AlphaPC 264DP",     "simh-ng Alpha DP264 (264DP / EV6) Clean-Room SRM Firmware",       34, 0x0401, 500000000,  8,  2002, "0000000000004000"),
        ]
        for mod, desc_key, banner_key, stype, svar, cyc, ctype, smm, csc_hex in clipper_models:
            mcmd = (
                f"set cpu 256m\n"
                f"set cpu {mod}\n"
                f"show cpu model\n"
                f"show cpu arch\n"
                f"load {FW_ELF}\n"
                f'expect ">>> " send "H\\r"; continue\n'
                f"go\n"
                f"ex tsunami csc\n"
                f"ex -p 80050\n"
                f"ex -p 80058\n"
                f"ex -p 80070\n"
                f"ex -p 800D8\n"
                f"ex -p 80230\n"
                f"ex -p 80900\n"
                f"ex -p 80E38\n"
                f"quit\n"
            )
            mproc = subprocess.run([SIM], input=mcmd, text=True, capture_output=True, timeout=15)
            mout = mproc.stdout + mproc.stderr
            if desc_key not in mout or banner_key not in mout:
                print(f"FAIL: model/banner mismatch for {mod}:\n{mout}", file=sys.stderr)
                return 1
            for expected in (csc_hex, f"{stype:016X}", f"{svar:016X}", f"{cyc:016X}", f"{ctype:016X}", f"{smm:016X}", "0000000000000E00", "59584C4700000000"):
                if expected not in mout:
                    print(f"FAIL: HWRPB/CSC mismatch ({expected}) for {mod}:\n{mout}", file=sys.stderr)
                    return 1
        print("[PASS] Multi-model Clipper SET CPU (ES40, ES45, DS20, DS20E, DS10, DP264) verified")

        # Verify SRM Graphics Console CTB Type 4 (SET VGA GRAPHICS -> ctb_term_type=3, ctb_turboslot=0x30004)
        gcmd = (
            f"set cpu 256m\n"
            f"set vga enable\n"
            f"set vga pbxga\n"
            f"set vga graphics\n"
            f"show vga console\n"
            f"load {FW_ELF}\n"
            f'expect ">>> " send "H\\r"; continue\n'
            f"go\n"
            f"ex -p 800B8\n"
            f"ex -p 80438\n"
            f"ex -p 804F0\n"
            f"quit\n"
        )
        gproc = subprocess.run([SIM], input=gcmd, text=True, capture_output=True, timeout=15)
        gout = gproc.stdout + gproc.stderr
        for expected in ("console=graphics", "0000000000000400", "0000000000000003", "0000000000030004"):
            if expected not in gout:
                print(f"FAIL: Clipper graphics CTB mismatch ({expected}):\n{gout}", file=sys.stderr)
                return 1
        print("[PASS] Clipper SRM Graphics Console CTB Type 4 (ctb_term_type=3, turboslot=0x30004) verified")
        return 0
    finally:
        if os.path.exists(disk_path):
            os.unlink(disk_path)


if __name__ == "__main__":
    sys.exit(main())
