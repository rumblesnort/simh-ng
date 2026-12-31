#!/usr/bin/env python3
# test_3max_boot.py: NetBSD 11.1/pmax Boot Verification for 3MAX (KN02)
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

SIMH_3MAX = os.path.join(REPO_ROOT, "BIN", "3max")
REX_KN02 = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build", "kn02_rex.bin")


def send_dz(master: int, data: bytes):
    time.sleep(0.08)
    for b in data:
        os.write(master, bytes([b]))
        time.sleep(0.03)


def main():
    install_watchdog(120.0, os.path.basename(__file__))
    tmp_fd, tmp_img = tempfile.mkstemp(prefix="netbsd111_3max_", suffix=".img")
    os.close(tmp_fd)
    master, slave = pty.openpty()
    proc = None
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
        extract_miniroot(NETBSD_ISO, tmp_img)
        proc = popen_tracked([SIMH_3MAX], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
        os.close(slave)

        if not read_until(b"sim>", 5.0):
            raise RuntimeError("Timed out waiting for sim>")
        cmds = (
            f"SET CPU 64M\n"
            f"SET RZ0 RZUSER\n"
            f"ATTACH -R RZ0 {tmp_img}\n"
            f"LOAD -R {REX_KN02}\n"
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">> ", 5.0):
            raise RuntimeError("Timed out waiting for REX >>")
        os.write(master, b"boot 5/rz0/netbsd -s\r")
        if not read_until(b"root device (default sd0a): ", 25.0):
            raise AssertionError(f"Timed out waiting for root device:\n{buf.decode('latin1', 'replace')[-800:]}")
        out = buf.decode("latin1", errors="replace")
        for expected in ("DECstation 5000/200 (3MAX)", "asc0 at tc0 slot 5", "le0 at tc0 slot 6", "dz0 at ibus0"):
            if expected not in out:
                raise AssertionError(f"Expected {expected!r} in boot output:\n{out[-800:]}")
        send_dz(master, b"sd0c\r")
        if not read_until(b"dump device (default sd0b): ", 10.0):
            raise AssertionError("Timed out waiting for dump device")
        send_dz(master, b"\r")
        if not read_until(b"file system (default generic): ", 10.0):
            raise AssertionError("Timed out waiting for file system")
        send_dz(master, b"\r")
        if not read_until(b"init path (default /sbin/init): ", 10.0):
            raise AssertionError("Timed out waiting for init path")
        send_dz(master, b"\r")
        if not read_until(b"Terminal type? ", 20.0):
            raise AssertionError("Timed out waiting for Terminal type?")
        time.sleep(0.1)
        os.write(master, b"vt100\r")
        if not read_until(b"a: Installation messages in English", 15.0):
            raise AssertionError("Timed out waiting for sysinst")
        time.sleep(0.1)
        os.write(master, b"a\r")
        if not read_until(b"x: Exit Install System", 15.0):
            raise AssertionError("Timed out waiting for sysinst exit")
        time.sleep(0.1)
        os.write(master, b"x\r")
        if not read_until(b"# ", 15.0):
            raise AssertionError("Timed out waiting for # ")
        print("[3max] NetBSD 11.1/pmax booted to # (DECstation 5000/200 (3MAX)) PASSED!")
    finally:
        if proc is not None:
            close_proc(proc, master)
        else:
            os.close(master)
        if os.path.exists(tmp_img):
            os.unlink(tmp_img)


if __name__ == "__main__":
    main()
