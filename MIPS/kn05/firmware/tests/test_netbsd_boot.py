#!/usr/bin/env python3
# test_netbsd_boot.py: Automated NetBSD 11.1/pmax Boot, Networking,
#                      Root Password Change, and Cold-Reboot Survival Regression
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

import gzip
import os
import pty
import select
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import install_watchdog, popen_tracked, safe_close_proc

REPO_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", ".."))
SIMH = os.path.join(REPO_ROOT, "BIN", "ds5900")
REX_BIN = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build", "kn05_rex.bin")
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


NETBSD_ISO = find_image("netbsd", "NetBSD-11.1-pmax.iso")


def extract_miniroot(iso_path: str, out_path: str):
    with open(iso_path, "rb") as f:
        def find(lba, length, target):
            f.seek(lba * 2048)
            data = f.read(length)
            pos = 0
            while pos < len(data):
                l = data[pos]
                if l == 0:
                    pos = ((pos // 2048) + 1) * 2048
                    continue
                nlen = data[pos + 32]
                name = data[pos + 33:pos + 33 + nlen].decode(errors="replace")
                flags = data[pos + 25]
                clba = int.from_bytes(data[pos + 2:pos + 6], "little")
                clen = int.from_bytes(data[pos + 10:pos + 14], "little")
                if name not in ("\x00", "\x01"):
                    if flags & 2:
                        r = find(clba, clen, target)
                        if r:
                            return r
                    elif target in name:
                        return (clba, clen)
                pos += l
            return None

        f.seek(16 * 2048)
        pvd = f.read(2048)
        rlba = int.from_bytes(pvd[158:162], "little")
        rlen = int.from_bytes(pvd[166:170], "little")
        loc = find(rlba, rlen, "MINIROOT.FS_GZ")
        if not loc:
            raise RuntimeError("MINIROOT.FS_GZ not found in NetBSD ISO")
        f.seek(loc[0] * 2048)
        raw = gzip.decompress(f.read(loc[1]))
    with open(out_path, "wb") as out:
        out.write(raw)


def start_simh():
    master, slave = pty.openpty()
    proc = popen_tracked(
        [SIMH],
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

    return proc, master, buf, read_until


def close_proc(proc, master):
    safe_close_proc(proc, master)


def boot_to_shell(proc, master, buf, read_until, tmp_img: str, attach_nat: bool):
    if not read_until(b"sim>", 5.0):
        raise RuntimeError("Timed out waiting for sim>")
    nat_cmd = "ATTACH LN NAT:\n" if attach_nat else ""
    cmds = (
        f"SET CPU 128M\n"
        f"SET RZ0 RZUSER\n"
        f"ATTACH RZ0 {tmp_img}\n"
        f"SET RZ4 ENABLE\n"
        f"SET RZ4 RRD42\n"
        f"ATTACH -R RZ4 {NETBSD_ISO}\n"
        f"{nat_cmd}"
        f"LOAD -R {REX_BIN}\n"
        f"GO\n"
    )
    os.write(master, cmds.encode("ascii"))
    if not read_until(b">> ", 5.0):
        raise RuntimeError("Timed out waiting for REX >> prompt")

    os.write(master, b"boot 3/rz0/netbsd -s\r")
    if not read_until(b"root device (default sd0a): ", 25.0):
        raise AssertionError("Timed out waiting for root device prompt")
    time.sleep(0.15)
    os.write(master, b"sd0c\r")
    if not read_until(b"dump device (default sd0b): ", 10.0):
        raise AssertionError("Timed out waiting for dump device prompt")
    time.sleep(0.15)
    os.write(master, b"\r")
    if not read_until(b"file system (default generic): ", 10.0):
        raise AssertionError("Timed out waiting for file system prompt")
    time.sleep(0.15)
    os.write(master, b"\r")
    if not read_until(b"init path (default /sbin/init): ", 10.0):
        raise AssertionError("Timed out waiting for init path prompt")
    time.sleep(0.15)
    os.write(master, b"\r")
    if not read_until(b"Terminal type? ", 20.0):
        raise AssertionError("Timed out waiting for Terminal type? prompt")
    time.sleep(0.15)
    os.write(master, b"vt100\r")
    if not read_until(b"a: Installation messages in English", 15.0):
        raise AssertionError("Timed out waiting for sysinst language menu")
    os.write(master, b"a\r")
    if not read_until(b"x: Exit Install System", 15.0):
        raise AssertionError("Timed out waiting for sysinst main menu")
    os.write(master, b"x\r")
    if not read_until(b"# ", 15.0):
        raise AssertionError("Timed out waiting for # ")


def main():
    install_watchdog(180.0, os.path.basename(__file__))
    tmp_fd, tmp_img = tempfile.mkstemp(prefix="netbsd111_", suffix=".img")
    os.close(tmp_fd)
    try:
        print(f"Extracting MINIROOT.FS_GZ from {NETBSD_ISO} -> {tmp_img} (ISO untouched)...")
        extract_miniroot(NETBSD_ISO, tmp_img)

        # --- Pass 1: Boot, Networking, Root Password Change, Sync & Halt ---
        proc, master, buf, read_until = start_simh()
        try:
            boot_to_shell(proc, master, buf, read_until, tmp_img, True)
            out = buf.decode("latin1", errors="replace")
            for expected in ("NetBSD/pmax", "NetBSD 11.1", "DECsystem 5900-260",
                             "mainbus0", "tc0", "ioasic0", "le0", "zsc1", "asc0", "sd0", "cd0"):
                if expected not in out:
                    raise AssertionError(f"Missing expected NetBSD boot string: {expected}")

            buf.clear()
            os.write(master, b"mount -u -o rw /dev/sd0c /\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out remounting / rw")

            # Networking: configure le0 and ping SLiRP 10.0.2.2
            buf.clear()
            os.write(master, b"ifconfig le0 10.0.2.15 netmask 255.255.255.0 up\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out on ifconfig le0 up")
            buf.clear()
            os.write(master, b"ifconfig -w 5\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out on ifconfig -w 5")
            buf.clear()
            os.write(master, b"ifconfig le0\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out on ifconfig le0")
            if_out = buf.decode("latin1", errors="replace")
            if "10.0.2.15" not in if_out or "UP" not in if_out or "RUNNING" not in if_out:
                raise AssertionError(f"ifconfig le0 unexpected: {if_out}")

            buf.clear()
            os.write(master, b"ping -c 3 10.0.2.2\r")
            if not read_until(b"# ", 15.0):
                raise AssertionError("Timed out on ping 10.0.2.2")
            ping_out = buf.decode("latin1", errors="replace")
            print("NetBSD ping 10.0.2.2 output:\n" + ping_out)
            if "bytes from 10.0.2.2" not in ping_out:
                raise AssertionError(f"Expected ping reply from 10.0.2.2, got: {ping_out}")

            # Change root password hash in /etc/master.passwd and /etc/passwd
            buf.clear()
            os.write(master, b"sed 's/^root:[^:]*:/root:$1$ds5900$TestHashSurvivesReboot:/' /etc/master.passwd > /tmp/mp && mv /tmp/mp /etc/master.passwd\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out updating /etc/master.passwd")
            buf.clear()
            os.write(master, b"sed 's/^root:[^:]*:/root:$1$ds5900$TestHashSurvivesReboot:/' /etc/passwd > /tmp/pw && mv /tmp/pw /etc/passwd\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out updating /etc/passwd")

            buf.clear()
            os.write(master, b"sync; sync; halt\r")
            read_until(b"halted", 10.0)
        finally:
            close_proc(proc, master)

        # --- Pass 2: Cold Reboot Survival Check ---
        proc, master, buf, read_until = start_simh()
        try:
            boot_to_shell(proc, master, buf, read_until, tmp_img, False)
            buf.clear()
            os.write(master, b"sed -n '/^root:/p' /etc/master.passwd /etc/passwd\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out checking /etc/master.passwd on reboot")
            pw_out = buf.decode("latin1", errors="replace")
            print("NetBSD /etc/master.passwd & /etc/passwd after cold reboot:\n" + pw_out)
            if "TestHashSurvivesReboot" not in pw_out:
                raise AssertionError("Root password change did NOT survive cold reboot!")
        finally:
            close_proc(proc, master)

        print("NetBSD 11.1/pmax boot, networking, root password & cold-reboot regression PASSED!")
    finally:
        if os.path.exists(tmp_img):
            os.unlink(tmp_img)


if __name__ == "__main__":
    main()
