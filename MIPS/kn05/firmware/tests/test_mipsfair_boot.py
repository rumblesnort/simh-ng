#!/usr/bin/env python3
# test_mipsfair_boot.py: ULTRIX V4.5 Boot & Interactive Shell Verification for
#                        DECsystem 5400 (KN210 / MIPSfair) Q-bus Server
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

import os
import pty
import select
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import install_watchdog, popen_tracked, safe_close_proc

REPO_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", ".."))
SIMH = os.path.join(REPO_ROOT, "BIN", "mipsfair")
REX = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build", "kn210_rex.bin")
def find_image(subpath: str, filename: str) -> str:
    env_dir = os.environ.get("SIMH_IMAGES_DIR")
    candidates = []
    if env_dir:
        candidates.extend([os.path.join(env_dir, subpath, filename), os.path.join(env_dir, filename)])
    candidates.extend([
        os.path.join(REPO_ROOT, "..", "simh-images", subpath, filename),
        os.path.join(REPO_ROOT, "..", "simh-images", filename),
        os.path.join(REPO_ROOT, "3MAX+", filename),
    ])
    for c in candidates:
        if os.path.exists(c):
            return c
    return candidates[0]


ULTRIX_IMG = find_image("Ultrix", "Ultrix_RISC_4.5.img")


def close_proc(proc, master):
    safe_close_proc(proc, master)


def main():
    install_watchdog(120.0, os.path.basename(__file__))
    master, slave = pty.openpty()
    proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = bytearray()

    def read_until(pat: bytes, tout: float, start: int = 0) -> bool:
        t0 = time.monotonic()
        while time.monotonic() - t0 < tout:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                chunk = os.read(master, 4096)
                if not chunk:
                    return False
                buf.extend(chunk)
                if pat in buf[start:]:
                    return True
        return False

    try:
        if not read_until(b"sim>", 5.0):
            raise RuntimeError("[mipsfair] Timed out waiting for sim>")
        cmds = (
            f"SET CPU 64M\n"
            f"SET RQ0 RAUSER\n"
            f"ATTACH -R RQ0 {ULTRIX_IMG}\n"
            f"LOAD -R {REX}\n"
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">> ", 5.0):
            raise RuntimeError("[mipsfair] Timed out waiting for REX >>")
        os.write(master, b"boot 0/ra0/vmunix\r")
        if not read_until(b"Enter your choice: ", 45.0):
            raise AssertionError(
                f"[mipsfair] Timed out waiting for ULTRIX menu:\n{buf.decode('latin1', 'replace')[-1200:]}"
            )
        out = buf.decode("latin1", errors="replace")
        for expected in (
            "DECsystem 5400 - system rev 1",
            "ln0 at ibus0",
            "Q22 bus",
            "uda0 at uba0",
            "uq0 at uda0 csr 172150",
            "ra0 at uq0 slave 0",
            "klesiu0 at uba0",
            "uq16 at klesiu0 csr 174500",
            "tms0 at uq16 slave 0 (TK50)",
            "STANDALONE ULTRIX ENVIRONMENT",
        ):
            if expected not in out:
                raise AssertionError(f"[mipsfair] Expected {expected!r} in boot output:\n{out[-1200:]}")

        mark = len(buf)
        time.sleep(0.2)
        os.write(master, b"3\r")
        if not read_until(b"# ", 15.0, mark):
            raise AssertionError(
                f"[mipsfair] Timed out waiting for ULTRIX shell # :\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        mark = len(buf)
        time.sleep(0.1)
        os.write(master, b"echo MIPSFAIR_OK; ls /vmunix\r")
        if not read_until(b"/vmunix", 10.0, mark):
            raise AssertionError(
                f"[mipsfair] Timed out waiting for shell output:\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        if b"MIPSFAIR_OK" not in buf[mark:]:
            raise AssertionError(
                f"[mipsfair] Expected MIPSFAIR_OK in shell output:\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        print("[mipsfair] ULTRIX V4.5 booted to # (DECsystem 5400, Q22 bus, uq0/ra0, ln0) PASSED!")
    finally:
        close_proc(proc, master)


if __name__ == "__main__":
    main()
