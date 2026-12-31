#!/usr/bin/env python3
# test_ultrix_boot.py: Automated ULTRIX V4.5 (RISC/pmax) Boot, Networking,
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

import os
import pty
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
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


ULTRIX_IMG = find_image("Ultrix", "Ultrix_RISC_4.5.img")


def boot_ultrix(disk_img: str, attach_nat: bool):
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


def main():
    install_watchdog(180.0, os.path.basename(__file__))
    tmp_fd, tmp_disk = tempfile.mkstemp(prefix="ultrix45_rz1_", suffix=".dsk")
    os.close(tmp_fd)
    with open(tmp_disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.bind(("127.0.0.1", 0))
    srv.listen(2)
    port = srv.getsockname()[1]
    received = []
    got_tcp = threading.Event()

    def serve():
        while True:
            try:
                conn, _ = srv.accept()
            except OSError:
                break
            with conn:
                conn.settimeout(5.0)
                try:
                    data = conn.recv(512)
                    received.append(data)
                    conn.sendall(b"\x00SLIRP_TCP_OK\n")
                    got_tcp.set()
                except OSError:
                    pass

    threading.Thread(target=serve, daemon=True).start()
    try:
        print(f"Using read-only {ULTRIX_IMG} + 16MB RZ1 {tmp_disk} (golden image untouched)...")

        # --- Pass 1: Boot, Networking, Root Password Change, Sync & Halt ---
        proc, master, buf, read_until = boot_ultrix(ULTRIX_IMG, True)
        try:
            if not read_until(b"sim>", 5.0):
                raise RuntimeError("Timed out waiting for sim>")
            cmds = (
                f"SET CPU 128M\n"
                f"SET RZ0 RZUSER\n"
                f"ATTACH -R RZ0 {ULTRIX_IMG}\n"
                f"SET RZ1 ENABLE\n"
                f"SET RZ1 RZ24\n"
                f"ATTACH RZ1 {tmp_disk}\n"
                f"ATTACH LN NAT:\n"
                f"LOAD -R {REX_BIN}\n"
                f"GO\n"
            )
            os.write(master, cmds.encode("ascii"))
            if not read_until(b">> ", 5.0):
                raise RuntimeError("Timed out waiting for REX >> prompt")

            os.write(master, b"boot 3/rz0/vmunix\r")
            if not read_until(b"Enter your choice: ", 35.0):
                raise AssertionError("Timed out waiting for ULTRIX installer prompt")

            out = buf.decode("latin1", errors="replace")
            for expected in ("ULTRIX V4.5", "DECsystem 5900", "KN05 Processor",
                             "asc0 at ibus3", "rz0 at asc0", "ln0 at ibus3",
                             "08:00:2b:59:00:01"):
                if expected not in out:
                    raise AssertionError(f"Missing expected boot string: {expected}")
            if "has bad ROM format" in out:
                raise AssertionError("Unexpected TC bad ROM format message")

            os.write(master, b"3\r")
            if not read_until(b"# ", 15.0):
                raise AssertionError("Timed out waiting for ULTRIX shell prompt # ")

            buf.clear()
            os.write(master, b"/bin/machine\r")
            if not read_until(b"mips", 10.0) or not read_until(b"# ", 5.0):
                raise AssertionError("Timed out waiting for /bin/machine output")

            # Networking: configure ln0 and test SLiRP 10.0.2.2
            buf.clear()
            os.write(master, b"/etc/ifconfig ln0 10.0.2.15 netmask 255.255.255.0 up\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out on ifconfig up")
            buf.clear()
            os.write(master, b"/etc/ifconfig ln0\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out on ifconfig ln0")
            if_out = buf.decode("latin1", errors="replace")
            if "10.0.2.15" not in if_out or "UP" not in if_out or "RUNNING" not in if_out:
                raise AssertionError(f"ifconfig ln0 unexpected: {if_out}")

            buf.clear()
            os.write(master, b"echo '10.0.2.2 slirp' >> /etc/hosts\r")
            if not read_until(b"# ", 5.0):
                raise AssertionError("Timed out updating /etc/hosts")
            buf.clear()
            os.write(master, f"/bin/ed /etc/services << EOF\n/shell/s/514/{port}/\nw\nq\nEOF\necho ED_DONE\r".encode("ascii"))
            if not read_until(b"ED_DONE\r\n# ", 10.0):
                raise AssertionError("Timed out updating /etc/services")
            buf.clear()
            os.write(master, b"/bin/rsh slirp -n true\r")
            t_end = time.monotonic() + 15.0
            while not got_tcp.is_set() and time.monotonic() < t_end:
                r, _, _ = select.select([master], [], [], 0.05)
                if r:
                    chunk = os.read(master, 4096)
                    if not chunk:
                        break
                    buf.extend(chunk)
            if not got_tcp.is_set() or not any(b"\x00" in d and len(d) >= 2 for d in received):
                raise AssertionError(f"Expected TCP handshake/data from ULTRIX ln0 on 10.0.2.2:{port}, got: {received}")
            print("Host TCP server received from ULTRIX ln0:", received)
            os.write(master, b"\x03")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out returning to # after rsh")

            # Format RZ1 UFS, mount on /mnt, copy /etc/passwd, and change root password
            buf.clear()
            os.write(master, b"/etc/mknod /dev/rz1a b 21 8; /etc/mknod /dev/rrz1a c 56 8\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out creating /dev/rz1a")
            buf.clear()
            os.write(master, b"/etc/mkfs /dev/rrz1a 16384\r")
            if not read_until(b"# ", 15.0):
                raise AssertionError("Timed out running mkfs on /dev/rrz1a")
            buf.clear()
            os.write(master, b"/etc/mount /dev/rz1a /mnt && /bin/dd if=/etc/passwd of=/mnt/passwd\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out mounting /dev/rz1a or copying /etc/passwd")
            buf.clear()
            os.write(master, b"/bin/ed /mnt/passwd << EOF\n1s/^root::/root:a9T2kJ7Q9kM01:/\nw\nq\nEOF\necho PW_DONE\r")
            if not read_until(b"PW_DONE\r\n# ", 10.0):
                raise AssertionError("Timed out updating /mnt/passwd")

            buf.clear()
            os.write(master, b"/etc/umount /mnt; /bin/sync; /bin/sync; /etc/halt\r")
            read_until(b"halted", 10.0)
        finally:
            close_proc(proc, master)

        # --- Pass 2: Cold Reboot Survival Check ---
        proc, master, buf, read_until = boot_ultrix(ULTRIX_IMG, False)
        try:
            if not read_until(b"sim>", 5.0):
                raise RuntimeError("Timed out waiting for sim> on reboot")
            cmds = (
                f"SET CPU 128M\n"
                f"SET RZ0 RZUSER\n"
                f"ATTACH -R RZ0 {ULTRIX_IMG}\n"
                f"SET RZ1 ENABLE\n"
                f"SET RZ1 RZ24\n"
                f"ATTACH RZ1 {tmp_disk}\n"
                f"LOAD -R {REX_BIN}\n"
                f"GO\n"
            )
            os.write(master, cmds.encode("ascii"))
            if not read_until(b">> ", 5.0):
                raise RuntimeError("Timed out waiting for REX >> on reboot")

            os.write(master, b"boot 3/rz0/vmunix\r")
            if not read_until(b"Enter your choice: ", 35.0):
                raise AssertionError("Timed out waiting for ULTRIX prompt on reboot")
            os.write(master, b"3\r")
            if not read_until(b"# ", 15.0):
                raise AssertionError("Timed out waiting for # on reboot")

            buf.clear()
            os.write(master, b"/etc/mknod /dev/rz1a b 21 8 && /etc/mount /dev/rz1a /mnt\r")
            if not read_until(b"# ", 10.0):
                raise AssertionError("Timed out mounting /dev/rz1a on reboot")
            buf.clear()
            os.write(master, b"/bin/ed /mnt/passwd << EOF\n1p\nq\nEOF\necho CHK_DONE\r")
            if not read_until(b"CHK_DONE\r\n# ", 10.0):
                raise AssertionError("Timed out reading /mnt/passwd on reboot")
            pw_out = buf.decode("latin1", errors="replace")
            print("ULTRIX /mnt/passwd after cold reboot:", repr(pw_out))
            if "root:a9T2kJ7Q9kM01:" not in pw_out:
                raise AssertionError("Root password change did NOT survive cold reboot!")
        finally:
            close_proc(proc, master)

        print("ULTRIX 4.5 boot, networking, root password & cold-reboot regression PASSED!")
    finally:
        try:
            srv.close()
        except OSError:
            pass
        if os.path.exists(tmp_disk):
            os.unlink(tmp_disk)


if __name__ == "__main__":
    main()
