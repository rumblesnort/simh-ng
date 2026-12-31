#!/usr/bin/env python3
# test_news5000_boot.py: Sony NEWS NWS-5000 (R4400 Big-Endian, APbus)
#                        Clean-Room PROM + NetBSD 11.1/newsmips Boot Test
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
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import install_watchdog, popen_tracked, safe_close_proc

REPO_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", ".."))
SIMH = os.path.join(REPO_ROOT, "BIN", "news5000")
ROM_BIN = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build", "news5000_rom.bin")


def find_image(subpath: str, filename: str) -> str:
    env_dir = os.environ.get("SIMH_IMAGES_DIR")
    candidates = []
    if env_dir:
        candidates.extend([os.path.join(env_dir, subpath, filename), os.path.join(env_dir, filename)])
    candidates.extend([
        os.path.join(REPO_ROOT, "..", "simh-images", subpath, filename),
        os.path.join(REPO_ROOT, "..", "simh-images", filename),
    ])
    for c in candidates:
        if os.path.exists(c):
            return c
    return candidates[0]


NETBSD_ISO = find_image("netbsd", "NetBSD-11.1-newsmips.iso")


def extract_iso_file(iso_path: str, parts: list, out_path: str):
    with open(iso_path, "rb") as f:
        f.seek(16 * 2048)
        pvd = f.read(2048)
        root_lba = struct.unpack_from("<I", pvd, 156 + 2)[0]
        root_len = struct.unpack_from("<I", pvd, 156 + 10)[0]

        def find_entry(lba: int, ln: int, p: list):
            f.seek(lba * 2048)
            rd = f.read(ln)
            pos = 0
            while pos < len(rd):
                l = rd[pos]
                if l == 0:
                    pos = ((pos // 2048) + 1) * 2048
                    continue
                clba = struct.unpack_from("<I", rd, pos + 2)[0]
                clen = struct.unpack_from("<I", rd, pos + 10)[0]
                name = rd[pos + 33:pos + 33 + rd[pos + 32]].decode("ascii", "ignore")
                if name.upper().startswith(p[0].upper()):
                    if len(p) == 1:
                        return clba, clen
                    return find_entry(clba, clen, p[1:])
                pos += l
            raise FileNotFoundError(f"ISO entry not found: {p}")

        lba, ln = find_entry(root_lba, root_len, parts)
        f.seek(lba * 2048)
        data = gzip.decompress(f.read(ln))
        with open(out_path, "wb") as out_f:
            out_f.write(data)


def close_proc(proc, master):
    safe_close_proc(proc, master)


def run_rom_test():
    master, slave = pty.openpty()
    proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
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
            raise RuntimeError("[news5000-rom] Timed out waiting for sim>")
        os.write(master, f"SET CPU 64M\nLOAD -R {ROM_BIN}\nGO\n".encode("ascii"))
        if not read_until(b"NEWS> ", 5.0):
            raise AssertionError(f"[news5000-rom] Timed out waiting for NEWS>:\n{buf.decode('latin1', 'replace')}")
        out = buf.decode("latin1", errors="replace")
        if "simh-ng MIPS NEWS-5000 Clean-Room ROM Firmware" not in out:
            raise AssertionError(f"[news5000-rom] Missing PROM banner:\n{out}")
        print("[news5000-rom] Clean-room PROM banner + NEWS> PASSED!")
    finally:
        close_proc(proc, master)


def run_netbsd_boot():
    if not os.path.exists(NETBSD_ISO):
        raise FileNotFoundError(f"NetBSD/newsmips ISO not found: {NETBSD_ISO}")
    fd, tmp_elf = tempfile.mkstemp(prefix="newsmips_install_", suffix=".elf")
    os.close(fd)
    extract_iso_file(NETBSD_ISO, ["NEWSMIPS", "BINARY", "KERNEL", "NETBSD_INSTALL.GZ"], tmp_elf)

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
            raise RuntimeError("[news5000-netbsd-11.1] Timed out waiting for sim>")
        cmds = (
            f"SET CPU 64M\n"
            f"SET RZ6 RRD42\n"
            "SET RZ4 DISABLE\n"
            "ATTACH SN NAT:\n"
            f"ATTACH -R RZ6 {NETBSD_ISO}\n"
            f"LOAD -R {ROM_BIN}\n"
            f"LOAD {tmp_elf}\n"
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b"Terminal type", 45.0):
            raise AssertionError(
                f"[news5000-netbsd-11.1] Timed out waiting for NetBSD installer:\n{buf.decode('latin1', 'replace')[-1800:]}"
            )
        out = buf.decode("latin1", errors="replace")
        for expected in (
            "SONY NET WORK STATION",
            "news5000",
            "ap0 at mainbus0",
            "zsc0 at ap0",
            "mkclock0 at ap0",
            "dmac0 at ap0",
            "spifi0 at ap0",
            "scsibus0 at spifi0",
            "cd0 at scsibus0 target 6 lun 0",
            "sn0 at ap0",
            "Ethernet address 08:00:46:50:00:01",
        ):
            if expected not in out:
                raise AssertionError(f"[news5000-netbsd-11.1] Missing {expected!r} in boot output:\n{out[-1800:]}")

        mark = len(buf)
        time.sleep(0.2)
        os.write(master, b"vt100\r")
        if not read_until(b"(S)hell", 15.0, mark):
            raise AssertionError(
                f"[news5000-netbsd-11.1] Timed out waiting for (S)hell prompt:\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        mark = len(buf)
        time.sleep(0.2)
        os.write(master, b"S\r")
        if not read_until(b"# ", 10.0, mark):
            raise AssertionError(
                f"[news5000-netbsd-11.1] Timed out waiting for # :\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        mark = len(buf)
        time.sleep(0.1)
        os.write(master, b"mount -t cd9660 -o ro /dev/cd0a /mnt && ls /mnt\r")
        if not read_until(b"newsmips", 10.0, mark):
            raise AssertionError(
                f"[news5000-netbsd-11.1] Timed out waiting for cd0 mount/ls:\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        mark = len(buf)
        time.sleep(0.1)
        os.write(master, b"ifconfig sn0 10.0.2.15 netmask 255.255.255.0 up\r")
        if not read_until(b"# ", 10.0, mark):
            raise AssertionError(
                f"[news5000-netbsd-11.1] Timed out waiting for ifconfig sn0:\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        mark = len(buf)
        time.sleep(1.5)
        os.write(master, b"ping -c 1 10.0.2.2\r")
        if not read_until(b"1 packets received", 12.0, mark):
            raise AssertionError(
                f"[news5000-netbsd-11.1] Timed out waiting for sn0 ping:\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        print("[news5000-netbsd-11.1] NetBSD 11.1/newsmips boot + cd0 mount + sn0 ping PASSED!")
    finally:
        close_proc(proc, master)
        if os.path.exists(tmp_elf):
            os.unlink(tmp_elf)


def main():
    install_watchdog(180.0, os.path.basename(__file__))
    run_rom_test()
    run_netbsd_boot()
    print("All Sony NEWS NWS-5000 (news5000) checks PASSED!")


if __name__ == "__main__":
    main()
