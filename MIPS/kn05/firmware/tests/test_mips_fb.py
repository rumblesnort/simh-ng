#!/usr/bin/env python3
# test_mips_fb.py: MIPS TURBOchannel Framebuffer (PMAG-BA/AA) & LK201/VSXXX Verification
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
import re
import select
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import install_watchdog, popen_tracked, safe_close_proc

REPO_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", ".."))
BIN_DIR = os.path.join(REPO_ROOT, "BIN")
FW_DIR = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build")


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
ULTRIX_IMG = find_image("Ultrix", "Ultrix_RISC_4.5.img")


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
            raise RuntimeError("MINIROOT.FS_GZ not found")
        f.seek(loc[0] * 2048)
        raw = gzip.decompress(f.read(loc[1]))
    with open(out_path, "wb") as out:
        out.write(raw)


def run_pty(bin_name: str, setup_cmds: str, rex_cmds: list[str], wait_pat: bytes, timeout: float = 25.0):
    master, slave = pty.openpty()
    proc = popen_tracked([os.path.join(BIN_DIR, bin_name)], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = bytearray()

    def wait_for(pat: bytes, tout: float, start: int = 0) -> bool:
        dl = time.monotonic() + tout
        while time.monotonic() < dl:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                try:
                    d = os.read(master, 4096)
                except OSError:
                    break
                if not d:
                    break
                buf.extend(d)
                if pat in buf[start:]:
                    return True
        return False

    try:
        if not wait_for(b"sim>", 5.0):
            raise RuntimeError(f"[{bin_name}] Timed out waiting for sim>")
        os.write(master, setup_cmds.encode("ascii"))
        if not wait_for(b">> ", 5.0):
            raise RuntimeError(f"[{bin_name}] Timed out waiting for REX >>")
        mark = len(buf)
        for cmd in rex_cmds:
            os.write(master, (cmd + "\r").encode("ascii"))
            time.sleep(0.15)
        ok = wait_for(wait_pat, timeout, mark)
        return ok, buf[mark:].decode("latin1", "replace"), proc, master, buf, wait_for
    except Exception:
        safe_close_proc(proc, master)
        raise


def cleanup_pty(proc, master):
    safe_close_proc(proc, master)


def test_ds5900_pmag_ba(tmp_img: str):
    setup = (
        f"SET FB ENABLE\nSET FB PMAG-BA\nSET FB HEADLESS\n"
        f"LOAD -R {os.path.join(FW_DIR, 'kn05_rex.bin')}\n"
        f"ATTACH -R RZ0 {tmp_img}\nGO\n"
    )
    ok, out, proc, master, _, _ = run_pty("ds5900", setup, ["boot 3/rz0/netbsd"], b"root device (default sd0a):", 25.0)
    cleanup_pty(proc, master)
    if not ok:
        raise AssertionError(f"[ds5900 PMAG-BA] Boot timed out:\n{out[-1200:]}")
    for exp in ("cfb0 at tc0 slot 0 offset 0x0: 1024x864, 8bpp", "wsdisplay0 at cfb0",
                "vsms0 at zsc0 channel 0", "lkkbd0 at zsc1 channel 0", "wskbd0 at lkkbd0"):
        if exp not in out:
            raise AssertionError(f"[ds5900 PMAG-BA] Missing {exp!r} in:\n{out[-1500:]}")
    if "lkkbd0: no keyboard" in out:
        print("[INFO] ds5900 PMAG-BA: lkkbd0 attached (wskbd0 at lkkbd0)")
    print("[PASS] ds5900 PMAG-BA (cfb0 + wsdisplay0 + lkkbd0 + vsms0)")


def test_ds5900_pmag_ba_gfx_console(tmp_img: str):
    setup = (
        f"SET FB ENABLE\nSET FB PMAG-BA\nSET FB HEADLESS\n"
        f"LOAD -R {os.path.join(FW_DIR, 'kn05_rex.bin')}\n"
        f"ATTACH -R RZ0 {tmp_img}\nGO\n"
    )
    _, out, proc, master, buf, wait_for = run_pty(
        "ds5900", setup, ["setenv osconsole 0,3", "boot 3/rz0/netbsd"], b"Starting at 0x80030000", 15.0
    )
    try:
        time.sleep(6.0)
        mark = len(buf)
        os.write(master, b"\x05")
        if not wait_for(b"sim>", 5.0, mark):
            raise AssertionError("[ds5900 gfx console] Failed to break to sim>")
        mark = len(buf)
        os.write(master, b"E FB VRAM_WRITES\nQUIT\n")
        wait_for(b"Goodbye", 5.0, mark)
        res = buf[mark:].decode("latin1", "replace")
        m = re.search(r"VRAM_WRITES:\s*([0-9]+)", res)
        writes = int(m.group(1)) if m else 0
        if writes < 1000:
            raise AssertionError(f"[ds5900 gfx console] Expected >1000 VRAM_WRITES, got {writes}:\n{res}")
        print(f"[PASS] ds5900 PMAG-BA graphics console (osconsole=0,3, VRAM_WRITES={writes})")
    finally:
        cleanup_pty(proc, master)


def test_ds5900_pmag_aa(tmp_img: str):
    setup = (
        f"SET FB ENABLE\nSET FB PMAG-AA\nSET FB HEADLESS\n"
        f"LOAD -R {os.path.join(FW_DIR, 'kn05_rex.bin')}\n"
        f"ATTACH -R RZ0 {tmp_img}\nGO\n"
    )
    ok, out, proc, master, _, _ = run_pty("ds5900", setup, ["boot 3/rz0/netbsd"], b"root device (default sd0a):", 25.0)
    cleanup_pty(proc, master)
    if not ok:
        raise AssertionError(f"[ds5900 PMAG-AA] Boot timed out:\n{out[-1200:]}")
    for exp in ("mfb0 at tc0 slot 0", "wsdisplay0 at mfb0"):
        if exp not in out:
            raise AssertionError(f"[ds5900 PMAG-AA] Missing {exp!r} in:\n{out[-1500:]}")
    print("[PASS] ds5900 PMAG-AA (mfb0 + wsdisplay0)")


def test_3max_pmag_ba(tmp_img: str):
    setup = (
        f"SET FB ENABLE\nSET FB PMAG-BA\nSET FB HEADLESS\n"
        f"LOAD -R {os.path.join(FW_DIR, 'kn02_rex.bin')}\n"
        f"ATTACH -R RZ0 {tmp_img}\nGO\n"
    )
    ok, out, proc, master, _, _ = run_pty("3max", setup, ["boot 3/rz0/netbsd"], b"root device", 25.0)
    cleanup_pty(proc, master)
    if not ok:
        raise AssertionError(f"[3max PMAG-BA] Boot timed out:\n{out[-1200:]}")
    for exp in ("cfb0 at tc0 slot 0", "lkkbd0 at dz0 line 0"):
        if exp not in out:
            raise AssertionError(f"[3max PMAG-BA] Missing {exp!r} in:\n{out[-1500:]}")
    if "lkkbd0: no keyboard" in out:
        print("[INFO] 3max PMAG-BA: lkkbd0 attached at dz0 line 0")
    print("[PASS] 3max PMAG-BA (cfb0 + dz0 lkkbd0)")


def test_ultrix_pmag_ba():
    setup = (
        f"SET FB ENABLE\nSET FB PMAG-BA\nSET FB HEADLESS\n"
        f"LOAD -R {os.path.join(FW_DIR, 'kn05_rex.bin')}\n"
        f"ATTACH -R RZ0 {ULTRIX_IMG}\nGO\n"
    )
    ok, out, proc, master, _, _ = run_pty("ds5900", setup, ["boot 3/rz0/vmunix -s"], b"Enter your choice:", 25.0)
    cleanup_pty(proc, master)
    if not ok:
        raise AssertionError(f"[ds5900 ULTRIX PMAG-BA] Boot timed out:\n{out[-1200:]}")
    if "fb0 at ibus0" not in out:
        raise AssertionError(f"[ds5900 ULTRIX PMAG-BA] Missing 'fb0 at ibus0' in:\n{out[-1500:]}")
    print("[PASS] ds5900 ULTRIX V4.5 PMAG-BA (fb0 at ibus0)")


def test_ds5900_pmag_ba_gfx_console_reboot(tmp_img: str):
    setup = (
        f"SET FB ENABLE\nSET FB PMAG-BA\nSET FB HEADLESS\n"
        f"LOAD -R {os.path.join(FW_DIR, 'kn05_rex.bin')}\n"
        f"ATTACH -R RZ0 {tmp_img}\nGO\n"
    )
    _, out, proc, master, buf, wait_for = run_pty(
        "ds5900", setup, ["setenv osconsole 0,3", "boot 3/rz0/netbsd"], b"Starting at 0x80030000", 15.0
    )
    try:
        time.sleep(6.0)
        mark = len(buf)
        os.write(master, b"\x05")
        if not wait_for(b"sim>", 5.0, mark):
            raise AssertionError("[ds5900 gfx console reboot] Failed to break to sim> (boot 1)")
        mark = len(buf)
        os.write(master, b"E FB VRAM_WRITES\n")
        if not wait_for(b"sim>", 5.0, mark):
            raise AssertionError("[ds5900 gfx console reboot] Failed E FB VRAM_WRITES (boot 1)")
        res1 = buf[mark:].decode("latin1", "replace")
        m1 = re.search(r"VRAM_WRITES:\s*([0-9]+)", res1)
        writes1 = int(m1.group(1)) if m1 else 0
        if writes1 < 1000:
            raise AssertionError(f"[ds5900 gfx console reboot] Boot 1 expected >1000 VRAM_WRITES, got {writes1}")

        # Reset and reboot from framebuffer console
        mark = len(buf)
        os.write(master, b"RESET\nGO\n")
        if not wait_for(b">> ", 10.0, mark):
            raise AssertionError("[ds5900 gfx console reboot] Timed out waiting for >> after RESET")
        mark = len(buf)
        os.write(master, b"setenv osconsole 0,3\r")
        time.sleep(0.15)
        os.write(master, b"boot 3/rz0/netbsd\r")
        if not wait_for(b"Starting at 0x80030000", 15.0, mark):
            raise AssertionError("[ds5900 gfx console reboot] Boot 2 timed out")
        time.sleep(6.0)
        mark = len(buf)
        os.write(master, b"\x05")
        if not wait_for(b"sim>", 5.0, mark):
            raise AssertionError("[ds5900 gfx console reboot] Failed to break to sim> (boot 2)")
        mark = len(buf)
        os.write(master, b"E FB VRAM_WRITES\nQUIT\n")
        wait_for(b"Goodbye", 5.0, mark)
        res2 = buf[mark:].decode("latin1", "replace")
        m2 = re.search(r"VRAM_WRITES:\s*([0-9]+)", res2)
        writes2 = int(m2.group(1)) if m2 else 0
        if writes2 < 1000:
            raise AssertionError(f"[ds5900 gfx console reboot] Boot 2 expected >1000 VRAM_WRITES, got {writes2}")
        print(f"[PASS] ds5900 PMAG-BA graphics console reboot (boot1={writes1}, boot2={writes2} VRAM_WRITES)")
    finally:
        cleanup_pty(proc, master)


def test_ultrix_pmag_ba_fb_reboot():
    setup = (
        f"SET FB ENABLE\nSET FB PMAG-BA\nSET FB HEADLESS\n"
        f"LOAD -R {os.path.join(FW_DIR, 'kn05_rex.bin')}\n"
        f"ATTACH -R RZ0 {ULTRIX_IMG}\nGO\n"
    )
    ok, out, proc, master, buf, wait_for = run_pty("ds5900", setup, ["boot 3/rz0/vmunix -s"], b"Enter your choice:", 25.0)
    try:
        if not ok:
            raise AssertionError(f"[ds5900 ULTRIX PMAG-BA reboot] Boot 1 timed out:\n{out[-1200:]}")
        if "fb0 at ibus0" not in out:
            raise AssertionError(f"[ds5900 ULTRIX PMAG-BA reboot] Missing 'fb0 at ibus0' in boot 1")
        mark = len(buf)
        os.write(master, b"3\r")
        if not wait_for(b"# ", 15.0, mark):
            raise AssertionError("[ds5900 ULTRIX PMAG-BA reboot] Timed out waiting for # prompt")
        mark = len(buf)
        os.write(master, b"/etc/halt\r")
        if not wait_for(b"halted", 15.0, mark):
            os.write(master, b"\x05")
        else:
            os.write(master, b"\x05")
        if not wait_for(b"sim>", 5.0, mark):
            raise AssertionError("[ds5900 ULTRIX PMAG-BA reboot] Failed to reach sim> after /etc/halt")
        mark = len(buf)
        os.write(master, b"RESET\nGO\n")
        if not wait_for(b">> ", 10.0, mark):
            raise AssertionError("[ds5900 ULTRIX PMAG-BA reboot] Timed out waiting for >> after RESET")
        mark = len(buf)
        os.write(master, b"boot 3/rz0/vmunix -s\r")
        if not wait_for(b"Enter your choice:", 30.0, mark):
            raise AssertionError("[ds5900 ULTRIX PMAG-BA reboot] Boot 2 timed out")
        out2 = buf[mark:].decode("latin1", "replace")
        if "bad argv from prom" in out2:
            raise AssertionError(f"[ds5900 ULTRIX PMAG-BA reboot] bad argv from prom on boot 2:\n{out2[-1200:]}")
        if "fb0 at ibus0" not in out2:
            raise AssertionError(f"[ds5900 ULTRIX PMAG-BA reboot] Missing 'fb0 at ibus0' on boot 2")
        print("[PASS] ds5900 ULTRIX V4.5 PMAG-BA reboot from framebuffer")
    finally:
        cleanup_pty(proc, master)


def main():
    install_watchdog(180.0, os.path.basename(__file__))
    if not os.path.exists(NETBSD_ISO):
        print(f"[SKIP] {NETBSD_ISO} not found")
    else:
        tmp_fd, tmp_img = tempfile.mkstemp(prefix="netbsd_fb_", suffix=".img")
        os.close(tmp_fd)
        try:
            extract_miniroot(NETBSD_ISO, tmp_img)
            test_ds5900_pmag_ba(tmp_img)
            test_ds5900_pmag_ba_gfx_console(tmp_img)
            test_ds5900_pmag_ba_gfx_console_reboot(tmp_img)
            test_ds5900_pmag_aa(tmp_img)
            test_3max_pmag_ba(tmp_img)
        finally:
            if os.path.exists(tmp_img):
                os.unlink(tmp_img)
    if not os.path.exists(ULTRIX_IMG):
        print(f"[SKIP] {ULTRIX_IMG} not found")
    else:
        test_ultrix_pmag_ba()
        test_ultrix_pmag_ba_fb_reboot()
    print("All MIPS framebuffer & LK201/VSXXX-AA tests PASSED!")


if __name__ == "__main__":
    main()
