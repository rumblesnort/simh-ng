#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Headless CI unit test for Oxford OX16PCI954 4-port PCI 16550A (MSER) + USR 56K modems."""

import os
try:
    import pty
except ImportError:
    pty = None
import re
import select
import signal
import struct
import subprocess
import sys
import tempfile
import time

SIM_BIN = os.environ.get("SIMH_X86_BIN", os.path.join("BIN", "x86" + (".exe" if os.name == "nt" else "")))
BIOS_BIN = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "BIOS", "build", "bios_simh.bin",
)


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
    if pty is None:
        print("SKIP: test_mser.py requires POSIX pty")
        return 0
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
        ("Win2K inbox USR3040 PnP ID", r"\(!\$USR3040\)"),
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

    # Bare-metal PCI BIOS 2.1 (INT 1Ah AH=B1h) check against bios_simh.bin
    if os.path.exists(BIOS_BIN):
        failed += run_pci_bios_test()
    else:
        print(f"SKIP: {BIOS_BIN} not present")

    return 1 if failed else 0


def build_pci_bios_boot_disk() -> bytes:
    """Build a minimal 64 KB raw HDD image whose MBR calls PCI BIOS 2.1 INT 1Ah."""
    code = bytearray()
    # cli; cld; xor ax,ax; mov ds,ax; mov es,ax; mov ss,ax; mov sp,0x7000; sti
    code += b"\xFA\xFC\x31\xC0\x8E\xD8\x8E\xC0\x8E\xD0\xBC\x00\x70\xFB"
    # 1. INT 1Ah AX=B101h (Installation Check) -> [0500..050A]
    code += b"\xB8\x01\xB1\x66\x31\xFF\xCD\x1A"
    code += b"\xA3\x00\x05\x89\x1E\x02\x05\x89\x0E\x04\x05\x66\x89\x16\x06\x05"
    code += b"\x0F\x92\xC0\xA2\x0A\x05"
    # 2. INT 1Ah AX=B102h (Find OX16PCI954 1415:9501, SI=0) -> [0510..0514]
    code += b"\xB8\x02\xB1\xB9\x01\x95\xBA\x15\x14\x31\xF6\xCD\x1A"
    code += b"\xA3\x10\x05\x89\x1E\x12\x05\x0F\x92\xC0\xA2\x14\x05"
    # 3. INT 1Ah AX=B10Ah (Read Config Dword 0 at 00:04.0 BX=0020h) -> [0518..051E]
    code += b"\xB8\x0A\xB1\xBB\x20\x00\x31\xFF\xCD\x1A"
    code += b"\xA3\x18\x05\x66\x89\x0E\x1A\x05\x0F\x92\xC0\xA2\x1E\x05"
    # 4. INT 1Ah AX=B1FFh (Unsupported -> AH=81h, CF=1) -> [0520..0522]
    code += b"\xB8\xFF\xB1\xCD\x1A\xA3\x20\x05\x0F\x92\xC0\xA2\x22\x05"
    # cli; hlt; jmp -2
    code += b"\xFA\xF4\xEB\xFD"

    disk = bytearray(65536)
    disk[0 : len(code)] = code
    disk[510] = 0x55
    disk[511] = 0xAA
    return bytes(disk)


def run_pci_bios_test() -> int:
    failed = 0
    with tempfile.NamedTemporaryFile(suffix=".img", delete=False) as tf:
        tf.write(build_pci_bios_boot_disk())
        disk_path = tf.name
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

    def read_until(marker: bytes, start_off: int = 0, to: float = 8.0) -> bool:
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
        read_until(b"sim> ", 0, 8.0)
        for c in [
            "set cpu jit",
            f"attach rom {BIOS_BIN}",
            f"attach ide0 {disk_path}",
        ]:
            off = len(out)
            os.write(master, (c + "\n").encode())
            read_until(b"sim> ", off, 8.0)
        os.write(master, b"boot cpu\n")
        time.sleep(0.4)
        off = len(out)
        os.write(master, b"\x05")
        read_until(b"sim> ", off, 8.0)
        off = len(out)
        os.write(master, b"ex 500-522\n")
        read_until(b"sim> ", off, 8.0)
        os.write(master, b"quit\n")
        read_until(b"Goodbye", len(out), 5.0)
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
        try:
            os.unlink(disk_path)
        except OSError:
            pass

    text = out.decode("latin1", "replace")
    mem = {}
    for m in re.finditer(r"^([0-9A-Fa-f]+):\s+([0-9A-Fa-f]{2})\b", text, re.M):
        mem[int(m.group(1), 16)] = int(m.group(2), 16)

    def u16(a: int) -> int:
        return mem.get(a, -1) | (mem.get(a + 1, -1) << 8)

    def u32(a: int) -> int:
        return (
            mem.get(a, 0)
            | (mem.get(a + 1, 0) << 8)
            | (mem.get(a + 2, 0) << 16)
            | (mem.get(a + 3, 0) << 24)
        )

    pci_checks = [
        ("PCI BIOS B101h present (AH=00, AL=01)", mem.get(0x501) == 0x00 and mem.get(0x500) == 0x01 and mem.get(0x50A) == 0x00),
        ("PCI BIOS B101h rev 2.10 (BX=0210h, CL=00)", u16(0x502) == 0x0210 and mem.get(0x504) == 0x00),
        ("PCI BIOS B101h sig 'PCI ' (EDX=20494350h)", u32(0x506) == 0x20494350),
        ("PCI BIOS B102h found 1415:9501 at 00:04.0 (BX=0020h)", mem.get(0x511) == 0x00 and u16(0x512) == 0x0020 and mem.get(0x514) == 0x00),
        ("PCI BIOS B10Ah cfg dword 0 == 95011415h", mem.get(0x519) == 0x00 and u32(0x51A) == 0x95011415 and mem.get(0x51E) == 0x00),
        ("PCI BIOS B1FFh unsupported (AH=81h, CF=1)", mem.get(0x521) == 0x81 and mem.get(0x522) == 0x01),
    ]
    for name, ok in pci_checks:
        if not ok:
            print(f"FAIL: {name}", file=sys.stderr)
            failed += 1
        else:
            print(f"PASS: {name}")
    if failed:
        print("Dumped bytes 0500..0522:", {hex(k): hex(v) for k, v in sorted(mem.items()) if 0x500 <= k <= 0x522}, file=sys.stderr)
    return failed


if __name__ == "__main__":
    sys.exit(main())
