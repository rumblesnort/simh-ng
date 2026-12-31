#!/usr/bin/env python3
# test_ioasic_family.py: NetBSD 11.1/pmax Boot Verification for 3MAX+ (R3000),
#                        3MIN (KN02-BA/KN04-BA), and MAXINE (KN02-CA/KN04-CA)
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


def run_case(name: str, bin_name: str, rex_name: str, cpu_cmd: str, expected_substr: str, tmp_img: str):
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
            f"{cpu_cmd}\n"
            f"SET RZ0 RZUSER\n"
            f"ATTACH -R RZ0 {tmp_img}\n"
            f"LOAD -R {rex}\n"
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">> ", 5.0):
            raise RuntimeError(f"[{name}] Timed out waiting for REX >>")
        os.write(master, b"boot 3/rz0/netbsd -s\r")
        if not read_until(b"root device (default sd0a): ", 25.0):
            raise AssertionError(f"[{name}] Timed out waiting for root device:\n{buf.decode('latin1', 'replace')[-600:]}")
        out = buf.decode("latin1", errors="replace")
        if expected_substr not in out:
            raise AssertionError(f"[{name}] Expected {expected_substr!r} in boot output:\n{out[-600:]}")
        time.sleep(0.15)
        os.write(master, b"sd0c\r")
        if not read_until(b"dump device (default sd0b): ", 10.0):
            raise AssertionError(f"[{name}] Timed out waiting for dump device:\n{buf.decode('latin1', 'replace')[-600:]}")
        time.sleep(0.15)
        os.write(master, b"\r")
        if not read_until(b"file system (default generic): ", 10.0):
            raise AssertionError(f"[{name}] Timed out waiting for file system:\n{buf.decode('latin1', 'replace')[-600:]}")
        time.sleep(0.15)
        os.write(master, b"\r")
        if not read_until(b"init path (default /sbin/init): ", 10.0):
            raise AssertionError(f"[{name}] Timed out waiting for init path:\n{buf.decode('latin1', 'replace')[-600:]}")
        time.sleep(0.15)
        os.write(master, b"\r")
        if not read_until(b"Terminal type? ", 20.0):
            raise AssertionError(f"[{name}] Timed out waiting for Terminal type?:\n{buf.decode('latin1', 'replace')[-600:]}")
        time.sleep(0.15)
        os.write(master, b"vt100\r")
        if not read_until(b"a: Installation messages in English", 15.0):
            raise AssertionError(f"[{name}] Timed out waiting for sysinst:\n{buf.decode('latin1', 'replace')[-600:]}")
        time.sleep(0.15)
        os.write(master, b"a\r")
        if not read_until(b"x: Exit Install System", 15.0):
            raise AssertionError(f"[{name}] Timed out waiting for sysinst exit:\n{buf.decode('latin1', 'replace')[-600:]}")
        time.sleep(0.15)
        os.write(master, b"x\r")
        if not read_until(b"# ", 15.0):
            raise AssertionError(f"[{name}] Timed out waiting for # :\n{buf.decode('latin1', 'replace')[-600:]}")
        print(f"[{name}] NetBSD 11.1/pmax booted to # ({expected_substr}) PASSED!")
    finally:
        close_proc(proc, master)


def main():
    install_watchdog(240.0, os.path.basename(__file__))
    tmp_fd, tmp_img = tempfile.mkstemp(prefix="netbsd111_fam_", suffix=".img")
    os.close(tmp_fd)
    try:
        extract_miniroot(NETBSD_ISO, tmp_img)
        run_case("3maxplus-R3000", "3maxplus", "kn05_rex.bin", "SET CPU 64M\nSET CPU R3000", "3MAXPLUS", tmp_img)
        run_case("3min-R4000", "3min", "kmin_rex.bin", "SET CPU 64M", "DECstation 5000/1", tmp_img)
        run_case("3min-R3000", "3min", "kmin_rex.bin", "SET CPU 64M\nSET CPU R3000", "DECstation 5000/1", tmp_img)
        run_case("maxine-R4000", "maxine", "xine_rex.bin", "SET CPU 32M", "Personal DECstation 5000/", tmp_img)
        run_case("maxine-R3000", "maxine", "xine_rex.bin", "SET CPU 32M\nSET CPU R3000", "Personal DECstation 5000/", tmp_img)
        print("All IOASIC family NetBSD 11.1/pmax boots PASSED!")
    finally:
        if os.path.exists(tmp_img):
            os.unlink(tmp_img)


if __name__ == "__main__":
    main()
