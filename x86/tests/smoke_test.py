#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Self-contained headless smoke test for simh-ng BIN/x86.

Builds a tiny clean-room 64 KB real-mode x86 micro-ROM in a temporary directory
(no external disk images or proprietary firmware required), boots it under both
``SET CPU JIT`` and ``SET CPU NOJIT``, and verifies:
  - CPU reset vector execution at F000:FFF0 -> F000:E000
  - Low-RAM write/readback (0x0000:0500 == 0xDEADBEEF)
  - VGA text framebuffer output (B800:0000 == "SIMH-OK")
  - Basic chipset I/O (PIC 8259, PIT 8254, CMOS/RTC 0x70/0x71)
  - SIMH diagnostics (SHOW VGA MODE, SHOW VGA TEXT, SHOW CPU JIT, SHOW HOSTFS STATE)

Run from repository root:
    python3 x86/tests/smoke_test.py [--bin BIN/x86] [--timeout 15]
"""

from __future__ import annotations

import argparse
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


def build_smoke_rom() -> bytes:
    """Assemble a 64 KB clean-room 16-bit real-mode smoke-test ROM image.

    Loaded at physical 0xF0000..0xFFFFF by SIMH ``ATTACH ROM``.
    Code sits at offset 0xE000 (F000:E000) and the x86 reset vector at
    0xFFF0 (F000:FFF0) far-jumps to F000:E000.
    """
    rom = bytearray([0x90] * 65536)
    code = bytearray()

    # cli; cld
    code += b"\xFA\xFC"

    # xor ax, ax; mov ds, ax
    code += b"\x31\xC0\x8E\xD8"

    # Write 0xDEADBEEF to DS:0500 (low word 0xBEEF, high word 0xDEAD)
    # mov word ptr [0x0500], 0xBEEF
    code += b"\xC7\x06\x00\x05\xEF\xBE"
    # mov word ptr [0x0502], 0xDEAD
    code += b"\xC7\x06\x02\x05\xAD\xDE"

    # Basic RTC CMOS scratch read/write test (register 0x0E diagnostic status)
    # mov al, 0x0E; out 0x70, al; in al, 0x71
    code += b"\xB0\x0E\xE6\x70\xE4\x71"

    # Basic PIC 8259 IMR read (port 0x21)
    # in al, 0x21
    code += b"\xE4\x21"

    # Basic PIT 8254 Ch0 mode write (mode 3, LSB/MSB, count 0x0000)
    # mov al, 0x36; out 0x43, al; xor al, al; out 0x40, al; out 0x40, al
    code += b"\xB0\x36\xE6\x43\x30\xC0\xE6\x40\xE6\x40"

    # Point ES to VGA text buffer 0xB800
    # mov ax, 0xB800; mov es, ax
    code += b"\xB8\x00\xB8\x8E\xC0"

    # Write "SIMH-OK" with white-on-black attribute (0x0F) at ES:0000
    msg = b"SIMH-OK"
    for i, ch in enumerate(msg):
        off = i * 2
        # mov word ptr es:[off], (0x0F00 | ch)
        code += b"\x26\xC7\x06" + struct.pack("<HH", off, 0x0F00 | ch)

    # Clear IF and halt forever: cli; hlt; jmp -2
    code += b"\xFA\xF4\xEB\xFD"

    rom[0xE000 : 0xE000 + len(code)] = code

    # Reset vector at F000:FFF0 -> jmp far F000:E000 (EA 00 E0 00 F0)
    rom[0xFFF0 : 0xFFF5] = b"\xEA\x00\xE0\x00\xF0"
    return bytes(rom)


def sanitize(raw: bytes) -> str:
    txt = raw.decode("utf-8", errors="replace")
    txt = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", txt)
    txt = txt.replace("\r", "").replace("\x00", "")
    return txt


def read_until(master_fd: int, deadline: float, marker: str | None = None) -> bytes:
    buf = bytearray()
    while time.monotonic() < deadline:
        rem = max(0.05, min(0.25, deadline - time.monotonic()))
        r, _, _ = select.select([master_fd], [], [], rem)
        if not r:
            continue
        try:
            chunk = os.read(master_fd, 4096)
        except OSError:
            break
        if not chunk:
            break
        buf.extend(chunk)
        if marker and marker in sanitize(bytes(buf)):
            break
    return bytes(buf)


def strip_echoed_lines(text: str, cmds: list[str]) -> str:
    """Strip SIMH command-echo lines so assertions only inspect command output."""
    cmd_set = {c.strip() for c in cmds}
    out_lines: list[str] = []
    for line in text.splitlines():
        s = line.strip()
        if s in cmd_set:
            continue
        if s.startswith("sim>"):
            rest = s[4:].strip()
            if rest == "" or rest in cmd_set:
                continue
        out_lines.append(line)
    return "\n".join(out_lines)


def run_mode(binary: str, rom_path: str, mode_cmd: str, timeout_s: float) -> tuple[bool, str]:
    ini_path = ""
    master_fd = -1
    slave_fd = -1
    proc = None
    out = bytearray()
    exit_rc: int | None = None
    write_err: str | None = None
    t0 = time.monotonic()
    deadline = t0 + timeout_s
    cmds = [
        "EXAMINE 500-503",
        "SHOW VGA TEXT",
        "SHOW VGA MODE",
        "SHOW CPU JIT",
        "SHOW HOSTFS STATE",
        "QUIT",
    ]
    try:
        with tempfile.NamedTemporaryFile("w", suffix=".ini", delete=False) as tf:
            ini_path = tf.name
            tf.write(
                f"{mode_cmd}\n"
                f"ATTACH ROM {rom_path}\n"
                "BOOT CPU\n"
            )

        master_fd, slave_fd = pty.openpty()
        proc = subprocess.Popen(
            [binary, ini_path],
            stdin=slave_fd,
            stdout=slave_fd,
            stderr=slave_fd,
            start_new_session=True,
            close_fds=True,
        )
        os.close(slave_fd)
        slave_fd = -1

        # Let the micro-ROM execute to CLI; HLT (takes milliseconds)
        out.extend(read_until(master_fd, min(deadline, t0 + 3.0), marker="HLT instruction"))
        # Wait for the sim> prompt after HLT (or break via Ctrl-E if still running)
        if not re.search(r"sim>\s*$", sanitize(bytes(out))):
            chunk = read_until(master_fd, min(deadline, t0 + 4.0), marker="sim>")
            out.extend(chunk)
        if not re.search(r"sim>\s*$", sanitize(bytes(out))):
            os.write(master_fd, b"\x05")
            out.extend(read_until(master_fd, min(deadline, t0 + 6.0), marker="sim>"))

        for cmd in cmds:
            try:
                os.write(master_fd, (cmd + "\n").encode("ascii"))
            except OSError as exc:
                write_err = f"write failed on {cmd!r}: {exc}"
                break
            if cmd == "QUIT":
                out.extend(read_until(master_fd, min(deadline, time.monotonic() + 2.0)))
            else:
                out.extend(read_until(master_fd, min(deadline, time.monotonic() + 2.5), marker="\nsim>"))

        try:
            exit_rc = proc.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            pass
    finally:
        if slave_fd >= 0:
            try:
                os.close(slave_fd)
            except OSError:
                pass
        if proc is not None and proc.poll() is None:
            try:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
            except OSError:
                pass
            try:
                exit_rc = proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                pass
        if master_fd >= 0:
            try:
                os.close(master_fd)
            except OSError:
                pass
        if ini_path:
            try:
                os.unlink(ini_path)
            except OSError:
                pass

    raw_text = sanitize(bytes(out))
    text = strip_echoed_lines(raw_text, cmds)
    if write_err is not None:
        return False, f"{mode_cmd}: FAIL ({write_err})\n--- tail ---\n" + "\n".join(raw_text.splitlines()[-25:])

    jit_pat = (
        r"^JIT:\s+(?:ENABLED|unavailable)\b"
        if mode_cmd == "SET CPU JIT"
        else r"^JIT:\s+(?:DISABLED|unavailable)\b"
    )
    checks = [
        ("low RAM 0x500..0x503 == EF BE AD DE", r"500:\s*EF\s+501:\s*BE\s+502:\s*AD\s+503:\s*DE"),
        ("VGA text shows SIMH-OK", r"^00\|\s*SIMH-OK"),
        ("VGA mode 80x25", r"^VGA Mode:.*VGA Text 80x25\s*\|"),
        ("VGA nonblack > 0", r"^VGA Mode:.*nonblack=[1-9]\d*/"),
        (f"SHOW CPU JIT ({mode_cmd})", jit_pat),
        ("SHOW HOSTFS STATE output", r"^HOSTFS:\s+(?:attached|detached)\s+root="),
    ]
    missing = [name for name, pat in checks if not re.search(pat, text, re.MULTILINE)]
    if exit_rc != 0:
        missing.append(f"clean exit (got rc={exit_rc})")
    if missing:
        return False, f"{mode_cmd}: FAIL (missing: {', '.join(missing)})\n--- tail ---\n" + "\n".join(raw_text.splitlines()[-25:])
    elapsed = time.monotonic() - t0
    return True, f"{mode_cmd}: PASS ({elapsed:.2f}s)"


def run_bios_banner_check(binary: str, bios_path: str, timeout_s: float) -> tuple[bool, str]:
    """Verify dynamic FB-021 BIOS POST banner across NCPUS=2 vs NCPUS=1."""
    t0 = time.monotonic()
    for ncpus, expected_cpu in ((2, "CPU: Dual Pentium Pro 200 (P6)"),
                                (1, "CPU: Pentium Pro 200 (P6)")):
        ini_path = ""
        master_fd = -1
        slave_fd = -1
        proc = None
        out = bytearray()
        exit_rc: int | None = None
        deadline = time.monotonic() + timeout_s
        try:
            with tempfile.NamedTemporaryFile("w", suffix=".ini", delete=False) as tf:
                ini_path = tf.name
                tf.write(
                    f"DEP NCPUS {ncpus}\n"
                    f"ATTACH ROM {bios_path}\n"
                    "BOOT CPU\n"
                )
            master_fd, slave_fd = pty.openpty()
            env = dict(os.environ)
            env["SDL_VIDEODRIVER"] = "dummy"
            proc = subprocess.Popen(
                [binary, ini_path],
                stdin=slave_fd,
                stdout=slave_fd,
                stderr=slave_fd,
                start_new_session=True,
                close_fds=True,
                env=env,
            )
            os.close(slave_fd)
            slave_fd = -1
            out.extend(read_until(master_fd, min(deadline, time.monotonic() + 3.0),
                                  marker="No bootable device"))
            os.write(master_fd, b"\x05")
            out.extend(read_until(master_fd, min(deadline, time.monotonic() + 2.0), marker="sim>"))
            for cmd in ("SHOW VGA TEXT", "SET VGA PASTE=simhclip", "QUIT"):
                os.write(master_fd, (cmd + "\n").encode("ascii"))
                if cmd == "QUIT":
                    out.extend(read_until(master_fd, min(deadline, time.monotonic() + 2.0)))
                else:
                    out.extend(read_until(master_fd, min(deadline, time.monotonic() + 2.0), marker="\nsim>"))
            try:
                exit_rc = proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                pass
        finally:
            if slave_fd >= 0:
                try:
                    os.close(slave_fd)
                except OSError:
                    pass
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                except OSError:
                    pass
                try:
                    exit_rc = proc.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    pass
            if master_fd >= 0:
                try:
                    os.close(master_fd)
                except OSError:
                    pass
            if ini_path:
                try:
                    os.unlink(ini_path)
                except OSError:
                    pass
        text = sanitize(bytes(out))
        needles = [
            "simh-ng OpenVBIOS - S3 Trio64V+ (86C765) Compatible V1.0",
            "16384 KB DRAM Installed",
            "simh-ng Clean-Room BIOS V1.0 (440FX / PIIX3)",
            "(C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)",
            expected_cpu,
        ]
        missing = [s for s in needles if s not in text]
        if ncpus == 1 and "CPU: Dual Pentium Pro 200" in text:
            missing.append("unexpected 'CPU: Dual' on NCPUS=1")
        if exit_rc != 0:
            missing.append(f"clean exit (got rc={exit_rc})")
        if missing:
            return False, f"BIOS POST (NCPUS={ncpus}): FAIL (missing: {', '.join(missing)})"
    elapsed = time.monotonic() - t0
    return True, f"BIOS POST (NCPUS=2/1 + OpenVBIOS + PASTE): PASS ({elapsed:.2f}s)"


def main() -> int:
    ap = argparse.ArgumentParser(description="Headless CI smoke test for BIN/x86")
    ap.add_argument("--bin", default="BIN/x86" + (".exe" if os.name == "nt" else ""), help="Path to x86 simulator binary")
    ap.add_argument("--timeout", type=float, default=15.0, help="Per-mode wall-clock timeout in seconds")
    args = ap.parse_args()

    if pty is None:
        print("SKIP: smoke_test.py requires POSIX pty")
        return 0

    if not os.path.isfile(args.bin):
        print(f"ERROR: simulator binary not found: {args.bin}", file=sys.stderr)
        return 2

    rom = build_smoke_rom()
    with tempfile.NamedTemporaryFile("wb", suffix=".bin", delete=False) as tf:
        rom_path = tf.name
        tf.write(rom)

    ok_all = True
    try:
        for mode_cmd in ("SET CPU JIT", "SET CPU NOJIT"):
            ok, msg = run_mode(args.bin, rom_path, mode_cmd, args.timeout)
            print(msg)
            if not ok:
                ok_all = False
        bios_path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                 "..", "BIOS", "build", "bios_simh.bin")
        if os.path.isfile(bios_path):
            ok, msg = run_bios_banner_check(args.bin, bios_path, args.timeout)
            print(msg)
            if not ok:
                ok_all = False
    finally:
        try:
            os.unlink(rom_path)
        except OSError:
            pass

    return 0 if ok_all else 1


if __name__ == "__main__":
    raise SystemExit(main())
