#!/usr/bin/env python3
# Copyright (c) 2026 Richard Fogle
# SPDX-License-Identifier: BSD-3-Clause
"""Headless CI unit test for Oxford OX16PCI954 4-port PCI 16550A (MSER) + USR 56K modems."""

import os
import pty
import re
import select
import signal
import subprocess
import sys
import time

SIM_BIN = os.environ.get("SIMH_X86_BIN", os.path.join("BIN", "x86"))


def run_simh(cmds, timeout=20.0):
    master, slave = pty.openpty()
    p = subprocess.Popen(
        [SIM_BIN],
        stdin=slave,
        stdout=slave,
        stderr=subprocess.STDOUT,
        start_new_session=True,
        close_fds=True,
    )
    os.close(slave)
    out = bytearray()

    def read_until(marker, start_off=0, to=10.0):
        t0 = time.time()
        while time.time() - t0 < to:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                try:
                    d = os.read(master, 8192)
                    if not d:
                        break
                    out.extend(d)
                except OSError:
                    break
            if marker in out[start_off:]:
                return True
        return False

    try:
        read_until(b"sim> ", 0, 10.0)
        for c in cmds:
            out_len = len(out)
            os.write(master, (c + "\n").encode())
            if c.lower() == "quit":
                read_until(b"Goodbye", out_len, 5.0)
                break
            read_until(b"sim> ", out_len, timeout)
        try:
            p.wait(timeout=5.0)
        except subprocess.TimeoutExpired:
            pass
    finally:
        if p.poll() is None:
            try:
                os.killpg(os.getpgid(p.pid), signal.SIGKILL)
            except OSError:
                pass
            p.wait()
        os.close(master)
    return out.decode("latin1", "replace"), p.returncode


def main():
    if not os.path.exists(SIM_BIN):
        print(f"ERROR: simulator binary not found: {SIM_BIN}", file=sys.stderr)
        return 1

    text, rc = run_simh([
        "show mser state",
        "set mser disable",
        "show mser state",
        "set mser enable",
        "show mser state",
        "quit",
    ])
    checks = [
        ("MSER enabled", r"MSER: ENABLED \| PCI 00:04\.0 \(1415:9501\) BAR0=0xC200 BAR1=0xC220 IRQ=9 GIS=0x00"),
        ("MSER port 0", r"Port 0: USR56K baud=115200"),
        ("MSER port 3", r"Port 3: USR56K baud=115200"),
        ("MSER disable", r"MSER: DISABLED|disabled"),
    ]
    failed = 0
    for name, pat in checks:
        if not re.search(pat, text):
            print(f"FAIL: {name} (pattern {pat!r})", file=sys.stderr)
            failed += 1
        else:
            print(f"PASS: {name}")

    # Verify [NS16550A] MCR.OUT2 tri-state gating and ATDT/ATDP whitespace skip in source.
    mser_c = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "x86_mser.c")
    with open(mser_c, "r", encoding="utf-8") as f:
        src = f.read()
    src_checks = [
        ("MCR.OUT2 GIS gate", r"if\s*\(\s*!\(\s*mser\.port\[i\]\.mcr\s*&\s*MCR_OUT2\s*\)\s*\)\s*continue;"),
        ("ATDT whitespace skip", r"if\s*\(\s*\*s\s*==\s*'T'\s*\|\|\s*\*s\s*==\s*'P'\s*\)\s*s\+\+;\s*while\s*\(\s*\*s\s*==\s*' '\s*\|\|\s*\*s\s*==\s*'\\t'\s*\)\s*s\+\+;"),
        ("Win2K inbox USR3040 PnP ID", r"\$USR3040\\\\00000001\\\\MODEM\\\\"),
    ]
    for name, pat in src_checks:
        if not re.search(pat, src):
            print(f"FAIL: {name} (pattern {pat!r})", file=sys.stderr)
            failed += 1
        else:
            print(f"PASS: {name}")

    if rc != 0:
        print(f"FAIL: unexpected exit code {rc}", file=sys.stderr)
        failed += 1
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
