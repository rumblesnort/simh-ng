#!/usr/bin/env python3
# test_pmax_mipsmate_boot.py: NetBSD 11.1/pmax Boot Verification for
#                              PMAX (KN01) and MIPSmate (KN230)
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
import tempfile
import time
from test_netbsd_boot import extract_miniroot, close_proc, NETBSD_ISO, REPO_ROOT
from test_timeout import install_watchdog, popen_tracked

FW_BUILD = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build")


def send_dz(master: int, data: bytes):
    time.sleep(0.08)
    for b in data:
        os.write(master, bytes([b]))
        time.sleep(0.03)


def run_case(name: str, bin_name: str, rex_name: str, mem_cmd: str, expected_banner: str, tmp_img: str):
    simh = os.path.join(REPO_ROOT, "BIN", bin_name)
    rex = os.path.join(FW_BUILD, rex_name)
    master, slave = pty.openpty()
    proc = popen_tracked([simh], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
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
            raise RuntimeError(f"[{name}] Timed out waiting for sim>")
        cmds = (
            f"{mem_cmd}\n"
            f"SET RZ0 RZUSER\n"
            f"ATTACH -R RZ0 {tmp_img}\n"
            f"LOAD -R {rex}\n"
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">> ", 5.0):
            raise RuntimeError(f"[{name}] Timed out waiting for REX >>")
        os.write(master, b"boot 0/rz0/netbsd -s\r")
        if not read_until(b"root device (default sd0a): ", 45.0):
            raise AssertionError(f"[{name}] Timed out waiting for root device:\n{buf.decode('latin1', 'replace')[-800:]}")
        out = buf.decode("latin1", errors="replace")
        for expected in (expected_banner, "sii0 at ibus0", "le0 at ibus0", "dz0 at ibus0"):
            if expected not in out:
                raise AssertionError(f"[{name}] Expected {expected!r} in boot output:\n{out[-800:]}")
        send_dz(master, b"sd0c\r")
        if not read_until(b"dump device (default sd0b): ", 10.0):
            raise AssertionError(f"[{name}] Timed out waiting for dump device")
        send_dz(master, b"\r")
        if not read_until(b"file system (default generic): ", 10.0):
            raise AssertionError(f"[{name}] Timed out waiting for file system")
        send_dz(master, b"\r")
        if not read_until(b"init path (default /sbin/init): ", 10.0):
            raise AssertionError(f"[{name}] Timed out waiting for init path")
        send_dz(master, b"\r")
        if not read_until(b"Terminal type? ", 20.0):
            raise AssertionError(f"[{name}] Timed out waiting for Terminal type?")
        time.sleep(0.1)
        os.write(master, b"vt100\r")
        if not read_until(b"a: Installation messages in English", 15.0):
            raise AssertionError(f"[{name}] Timed out waiting for sysinst")
        time.sleep(0.1)
        os.write(master, b"a\r")
        if not read_until(b"x: Exit Install System", 15.0):
            raise AssertionError(f"[{name}] Timed out waiting for sysinst exit")
        time.sleep(0.1)
        os.write(master, b"x\r")
        if not read_until(b"# ", 15.0):
            raise AssertionError(f"[{name}] Timed out waiting for # ")
        print(f"[{name}] NetBSD 11.1/pmax booted to # ({expected_banner}) PASSED!")
    finally:
        close_proc(proc, master)


def main():
    install_watchdog(120.0, os.path.basename(__file__))
    tmp_fd, tmp_img = tempfile.mkstemp(prefix="netbsd111_sii_", suffix=".img")
    os.close(tmp_fd)
    try:
        extract_miniroot(NETBSD_ISO, tmp_img)
        run_case("pmax", "pmax", "kn01_rex.bin", "SET CPU 24M", "(PMAX)", tmp_img)
        run_case("mipsmate", "mipsmate", "kn230_rex.bin", "SET CPU 64M", "DECsystem 5100 (MIPSMATE)", tmp_img)
        print("All SII family (PMAX + MIPSmate) NetBSD 11.1/pmax boots PASSED!")
    finally:
        if os.path.exists(tmp_img):
            os.unlink(tmp_img)


if __name__ == "__main__":
    main()
