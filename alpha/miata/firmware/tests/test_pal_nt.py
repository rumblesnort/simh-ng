#!/usr/bin/env python3
"""test_pal_nt.py: Automated EV56 Windows NT PALcode verification test.

Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
SPDX-License-Identifier: BSD-3-Clause
"""

import argparse
import os
import subprocess
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", default="../../../BIN/miata")
    args = ap.parse_args()

    tests_dir = os.path.dirname(os.path.abspath(__file__))
    fw_dir = os.path.dirname(tests_dir)
    pal_dir = os.path.join(os.path.dirname(fw_dir), "..", "PALcode")
    asm = os.path.join(pal_dir, "tools", "alpha_asm.py")
    build_dir = os.path.join(fw_dir, "build")
    os.makedirs(build_dir, exist_ok=True)

    verify_bin = os.path.join(build_dir, "pal_nt_verify.bin")

    subprocess.run(
        [sys.executable, asm, os.path.join(tests_dir, "pal_nt_verify.S"),
         "-o", verify_bin, "--format", "bin", "--base", "0x400000"],
        check=True,
    )

    simh_bin = os.path.abspath(os.path.join(fw_dir, args.simh)) if not os.path.isabs(args.simh) else args.simh
    simh_cmd = (
        f"SET CPU 433A\n"
        f"ATTACH ROM {verify_bin}\n"
        f"BOOT CPU\n"
        f"QUIT\n"
    )
    res = subprocess.run(
        [simh_bin],
        input=simh_cmd,
        text=True,
        capture_output=True,
        timeout=30,
    )
    out = res.stdout + res.stderr
    if "PAL_NT_VERIFY_PASS" not in out:
        print(out)
        sys.exit(1)
    print("PASS: pal_nt_verify (PAL_NT_VERIFY_PASS)")


if __name__ == "__main__":
    main()
