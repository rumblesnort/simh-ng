#!/usr/bin/env python3
# test_ip22_boot.py: SGI Indy / Indigo2 / Challenge S (IP22 / IP24) regression test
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
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import break_to_sim, install_watchdog, popen_tracked, safe_close_proc

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../../.."))
SIMH = os.path.join(ROOT, "BIN/ip22")
ROM = os.path.join(ROOT, "MIPS/kn05/firmware/build/ip22_arcs.bin")
SIMH_IMG_DIR = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
SIMH_MIPS_DIR = os.environ.get("SIMH_IMAGES_DIR", os.path.join(SIMH_IMG_DIR, "MIPS"))
ISO = os.path.abspath(os.path.join(ROOT, "../simh-images/netbsd/sgimips/NetBSD-11.1-sgimips.iso"))
IRIX_DISK = os.environ.get("IRIX_DISK_IMG", os.path.join(SIMH_MIPS_DIR, "irix_rz1.dsk"))

MODELS = [
    "INDY-R4400", "INDY-R4600", "INDY-R5000", "INDY-R4000",
    "INDIGO2-R4400", "INDIGO2-R4000",
    "CHALLENGES-R4400", "CHALLENGES-R4600", "CHALLENGES-R5000",
]


def test_models():
    for m in MODELS:
        p = subprocess.run([SIMH], input=f"set cpu {m}\nshow cpu\nq\n".encode(),
                           capture_output=True, timeout=15)
        out = p.stdout.decode("latin1", "replace")
        assert f"model={m}" in out, f"Model {m} missing in SHOW CPU:\n{out}"
    print(f"[PASS] All {len(MODELS)} IP22/IP24 SET CPU models verified")


def test_arcs_and_ip2xboot():
    if not os.path.exists(ISO):
        print(f"[SKIP] {ISO} not found")
        return
    master, slave = pty.openpty()
    proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = b""
    t0 = time.time()
    sent_ini = False
    sent_hinv = False
    sent_boot = False
    try:
        while time.time() - t0 < 90:
            r, _, _ = select.select([master], [], [], 0.2)
            if master in r:
                try:
                    data = os.read(master, 4096)
                except OSError:
                    break
                if not data:
                    break
                buf += data
                s = buf.decode("latin1", "replace")
                if not sent_ini and "sim>" in s:
                    ini = (f"set cpu INDY-R4400\nset cpu 128m\nset ng1 enable\nset ng1 headless\n"
                           f"attach sq NAT:\nload -r {ROM}\nattach -r rz4 {ISO}\ngo\n")
                    os.write(master, ini.encode())
                    sent_ini = True
                if sent_ini and not sent_hinv and ">> " in s:
                    os.write(master, b"hinv\r")
                    sent_hinv = True
                if sent_hinv and not sent_boot and "Memory size: 128 Mbytes" in s:
                    os.write(master, b"boot\r")
                    sent_boot = True
                if "NetBSD/sgimips 11.1" in s and "Installation messages in English" in s:
                    break
    finally:
        if "Installation messages in English" in buf.decode("latin1", "replace"):
            # Drop to /bin/sh from sysinst and verify cd0 mount + sq0 ping
            os.write(master, b"\r")
            time.sleep(1.5)
            os.write(master, b"e\r")
            time.sleep(1.5)
            os.write(master, b"a\r")
            dl = time.time() + 15.0
            while time.time() < dl:
                r, _, _ = select.select([master], [], [], 0.2)
                if master in r:
                    d = os.read(master, 4096)
                    if not d:
                        break
                    buf += d
                    if b"# " in buf[-128:]:
                        break
            os.write(master, b"mount_cd9660 /dev/cd0a /mnt && ls /mnt && umount /mnt\r")
            dl = time.time() + 20.0
            while time.time() < dl:
                r, _, _ = select.select([master], [], [], 0.2)
                if master in r:
                    d = os.read(master, 4096)
                    if not d:
                        break
                    buf += d
                    if b"sgimips" in buf[-512:] and b"# " in buf[-64:]:
                        break
            os.write(master, b"ifconfig sq0 10.0.2.15 netmask 255.255.255.0 up && ping -c 2 10.0.2.2\r")
            dl = time.time() + 20.0
            while time.time() < dl:
                r, _, _ = select.select([master], [], [], 0.2)
                if master in r:
                    d = os.read(master, 4096)
                    if not d:
                        break
                    buf += d
                    if b"packet loss" in buf[-256:]:
                        break
        safe_close_proc(proc, master)
    out = buf.decode("latin1", "replace")
    assert "simh-ng MIPS IP22/IP24 Clean-Room ARCS Firmware" in out, f"ARCS banner missing:\n{out}"
    assert "NetBSD/sgimips 11.1 Bootstrap" in out, f"ip2xboot banner missing:\n{out}"
    assert "wdsc0 at hpc0 offset 0x44000" in out, f"wdsc0 missing:\n{out}"
    assert "scsibus0 at wdsc0" in out and "cd0 at scsibus0" in out, f"cd0 missing:\n{out}"
    assert "pckbd0 at pckbc0" in out and "wskbd0 at pckbd0" in out and "pms0 at pckbc0" in out, f"pckbd/wskbd/pms missing:\n{out}"
    assert "pckbd_enable: command error" not in out and "attach error" not in out, f"PS/2 attach error:\n{out}"
    assert "sq0 at hpc0 offset 0x54000" in out, f"sq0 missing:\n{out}"
    assert "newport0 at gio0" in out and "depth 24" in out, f"newport0 depth 24 missing:\n{out}"
    assert "NetBSD/sgimips 11.1" in out and "Installation messages in English" in out, f"NetBSD/sgimips sysinst missing:\n{out[-1000:]}"
    assert "sgimips" in out, f"cd0 mount/ls failed:\n{out[-1000:]}"
    assert "0.0% packet loss" in out or "bytes from 10.0.2.2" in out, f"sq0 ping failed:\n{out[-1000:]}"
    print("[PASS] IP22 ARCS PROM + ip2xboot + NetBSD/sgimips 11.1 sysinst + cd0 + sq0 + pckbd0/pms0 verified")


def test_ng1_device():
    master, slave = pty.openpty()
    proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = b""
    t0 = time.time()
    sent_ini = False
    sent_hinv = False
    try:
        while time.time() - t0 < 15:
            r, _, _ = select.select([master], [], [], 0.2)
            if master in r:
                try:
                    data = os.read(master, 4096)
                except OSError:
                    break
                if not data:
                    break
                buf += data
                s = buf.decode("latin1", "replace")
                if not sent_ini and "sim>" in s:
                    ini = (f"set cpu INDY-R4400\nset cpu 64m\nset ng1 enable\n"
                           f"set ng1 headless\nshow ng1\nload -r {ROM}\ngo\n")
                    os.write(master, ini.encode())
                    sent_ini = True
                if sent_ini and not sent_hinv and ">> " in s:
                    os.write(master, b"hinv\r")
                    sent_hinv = True
                if sent_hinv and "Memory size: 64 Mbytes" in s:
                    break
    finally:
        safe_close_proc(proc, master)
    out = buf.decode("latin1", "replace")
    assert "NG1" in out and "HEADLESS" in out, f"SHOW NG1 missing:\n{out}"
    assert "simh-ng MIPS IP22/IP24 Clean-Room ARCS Firmware" in out, f"ARCS banner missing:\n{out}"
    print("[PASS] IP22 NG1 device (SET NG1 ENABLE/HEADLESS + ARCS hinv) verified")


def test_irix_ng1_x11_and_reboot():
    if not os.path.exists(IRIX_DISK) or not os.access(IRIX_DISK, os.R_OK | os.W_OK):
        print(f"[SKIP] {IRIX_DISK} not accessible")
        return
    master, slave = pty.openpty()
    proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = b""

    def wait_for(pat: bytes, timeout: float = 120.0, start: int = 0) -> bool:
        nonlocal buf
        dl = time.time() + timeout
        while time.time() < dl:
            if pat in buf[start:]:
                return True
            r, _, _ = select.select([master], [], [], 0.3)
            if master in r:
                try:
                    d = os.read(master, 4096)
                    if not d:
                        break
                    buf += d
                except OSError:
                    break
        return False

    def login_and_hinv(start_idx: int):
        assert wait_for(b"login:", 240.0, start_idx), "Timed out waiting for IRIX login:"
        m = len(buf)
        os.write(master, b"root\r")
        ok = wait_for(b"Password:", 10.0, m)
        if ok:
            m = len(buf)
            os.write(master, b"Welcome08#\r")
        assert wait_for(b"TERM =", 30.0, m) or wait_for(b"# ", 5.0, m), "Login failed"
        if b"TERM =" in buf[m:]:
            m = len(buf)
            os.write(master, b"\r")
            assert wait_for(b"# ", 30.0, m), "Timed out waiting for # "
        m = len(buf)
        os.write(master, b"hinv\r")
        assert wait_for(b"# ", 30.0, m), "Timed out on hinv"
        out_h = buf[m:].decode("latin1", "replace")
        assert "Graphics board: Indy 24-bit" in out_h, f"Missing NG1 24-bit in hinv:\n{out_h}"

    os.makedirs(SIMH_MIPS_DIR, exist_ok=True)
    clone_disk = os.path.join(SIMH_MIPS_DIR, f"irix_rz1_test_{os.getpid()}.dsk")
    try:
        try:
            subprocess.run(["cp", "-c", IRIX_DISK, clone_disk], check=True, timeout=60)
        except Exception:
            shutil.copy2(IRIX_DISK, clone_disk)
        assert wait_for(b"sim>", 10.0), "Timed out waiting for sim>"
        m = len(buf)
        ini = (f"set cpu INDY-R4400\nset cpu 128m\nset ng1 enable\nset ng1 headless\n"
               f"load -r {ROM}\nattach rz1 {clone_disk}\ngo\n")
        os.write(master, ini.encode())
        assert wait_for(b">> ", 15.0, m), "Timed out waiting for >> "
        m = len(buf)
        os.write(master, b"boot\r")
        login_and_hinv(m)

        m = len(buf)
        os.write(master, b"/usr/bin/X11/Xsgi :0 >& /tmp/xsgi.log &\r")
        assert wait_for(b"# ", 30.0, m)
        time.sleep(5.0)
        m = len(buf)
        os.write(master, b"setenv DISPLAY :0; /usr/bin/X11/xdpyinfo | head -n 10\r")
        assert wait_for(b"# ", 30.0, m)
        assert b"Silicon Graphics" in buf[m:], "xdpyinfo did not connect to Xsgi"
        m = len(buf)
        os.write(master, b"/usr/bin/X11/4Dwm &\r")
        assert wait_for(b"# ", 15.0, m)
        m = len(buf)
        os.write(master, b"/usr/bin/X11/xclock &\r")
        assert wait_for(b"# ", 15.0, m)
        time.sleep(2.0)
        m = len(buf)
        os.write(master, b"ps -ef | grep -E 'Xsgi|4Dwm|xclock'\r")
        assert wait_for(b"# ", 30.0, m)
        ps_out = buf[m:].decode("latin1", "replace")
        assert "Xsgi" in ps_out and "4Dwm" in ps_out and "xclock" in ps_out, f"Missing X11 procs:\n{ps_out}"

        # Reboot from framebuffer
        m = len(buf)
        os.write(master, b"reboot\r")
        assert wait_for(b">> ", 120.0, m), "Timed out waiting for >> after reboot"
        time.sleep(0.5)
        m = len(buf)
        os.write(master, b"boot\r")
        login_and_hinv(m)

        # Verify NG1 draw/pixel counters
        m = len(buf)
        assert break_to_sim(proc, master, wait_for, 10.0, m)
        m = len(buf)
        os.write(master, b"e ng1 draw_ops\ne ng1 pixels\n")
        assert wait_for(b"PIXELS:", 10.0, m)
        ng1_out = buf[m:].decode("latin1", "replace")
        import re
        d_m = re.search(r"DRAW_OPS:\s*([0-9]+)", ng1_out)
        p_m = re.search(r"PIXELS:\s*([0-9]+)", ng1_out)
        d_ops = int(d_m.group(1)) if d_m else 0
        pix = int(p_m.group(1)) if p_m else 0
        assert d_ops > 1000 and pix > 1000, f"Expected DRAW_OPS/PIXELS > 1000, got {d_ops}/{pix}"
        print(f"[PASS] IP22 IRIX 6.5.22m NG1 + Xsgi + 4Dwm + xclock + reboot from FB (DRAW_OPS={d_ops}, PIXELS={pix})")
    finally:
        safe_close_proc(proc, master)
        try:
            if os.path.exists(clone_disk):
                os.unlink(clone_disk)
        except OSError:
            pass


def test_midi_device():
    """Verify IP22 MIDI device (SHOW MIDI, LOOPBACK, FILE:<path>, DETACH)."""
    bin_path = SIMH
    midi_out = "/tmp/ip22_midi_test.bin"
    if os.path.exists(midi_out):
        os.remove(midi_out)
    script = (
        "show midi\n"
        "attach midi loopback\n"
        "show midi\n"
        f"attach midi file:{midi_out}\n"
        "detach midi\n"
        "exit\n"
    )
    res = subprocess.run([bin_path], input=script, text=True, capture_output=True, timeout=15)
    assert res.returncode == 0, f"MIDI test failed: {res.stdout}\n{res.stderr}"
    assert "LOOPBACK" in res.stdout, f"Missing LOOPBACK in SHOW MIDI:\n{res.stdout}"
    assert os.path.exists(midi_out), "FILE:<path> did not create output file"
    os.remove(midi_out)
    print("[PASS] IP22 MIDI device (SHOW/LOOPBACK/FILE/DETACH)")


def test_hal2_device():
    """Verify IP22 HAL2 audio device (SHOW HAL2, HEADLESS, WAV attach/detach)."""
    bin_path = SIMH
    wav_out = "/tmp/ip22_hal2_test.wav"
    if os.path.exists(wav_out):
        os.remove(wav_out)
    script = (
        "set hal2 headless\n"
        "show hal2\n"
        f"attach hal2 {wav_out}\n"
        "detach hal2\n"
        "exit\n"
    )
    res = subprocess.run([bin_path], input=script, text=True, capture_output=True, timeout=15)
    assert res.returncode == 0, f"HAL2 test failed: {res.stdout}\n{res.stderr}"
    assert "HEADLESS" in res.stdout and "48000 Hz" in res.stdout, f"Unexpected SHOW HAL2:\n{res.stdout}"
    assert os.path.exists(wav_out) and os.path.getsize(wav_out) >= 44, "HAL2 WAV header missing"
    with open(wav_out, "rb") as f:
        hdr = f.read(12)
    assert hdr[:4] == b"RIFF" and hdr[8:12] == b"WAVE", f"Invalid WAV header: {hdr!r}"
    os.remove(wav_out)
    print("[PASS] IP22 HAL2 audio device (SHOW/HEADLESS/WAV)")


def main():
    install_watchdog(480.0, os.path.basename(__file__))
    test_models()
    test_ng1_device()
    test_midi_device()
    test_hal2_device()
    test_arcs_and_ip2xboot()
    test_irix_ng1_x11_and_reboot()
    print("All SGI IP22/IP24 checks PASSED!")


if __name__ == "__main__":
    main()
