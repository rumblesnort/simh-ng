#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Self-contained bare-metal unit test for cross-page #PF write atomicity.

Verifies that 32-bit and 16-bit cross-page RMW memory stores (e.g., Windows PE
LdrRelocateImage `ADD [mem], delta` straddling a 4 KB page boundary where page 0
is RW and page 1 faults with a write #PF under CR0.WP=1) do NOT mutate page 0
before page 1 write permissions are verified, so restarting the instruction
after #PF applies the RMW update exactly once.

Tests both SET CPU NOJIT and SET CPU JIT in <1s with zero external media.

Run from repository root:
    python3 x86/tests/test_cpu_pf_atomic.py [--bin BIN/x86]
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


def build_pf_atomic_rom() -> bytes:
    """Assemble a 64 KB clean-room ROM exercising cross-page #PF atomicity."""
    rom = bytearray([0x90] * 65536)

    # ------------------------------------------------------------------
    # 16-bit real-mode entry at 0xF000:E000 (phys 0xFE000)
    # ------------------------------------------------------------------
    rm = bytearray()
    rm += b"\xFA\xFC"                          # cli; cld
    rm += b"\x31\xC0\x8E\xD8\x8E\xC0"          # xor ax,ax; mov ds,ax; mov es,ax

    # Write 3-entry GDT at 0x0500 (null, flat 32-bit code 0x08, flat 32-bit data 0x10)
    gdt = struct.pack("<QQQ",
                      0x0000000000000000,
                      0x00CF9A000000FFFF,      # 0x08: base=0, limit=4G, code rx
                      0x00CF92000000FFFF)      # 0x10: base=0, limit=4G, data rw
    for i in range(0, len(gdt), 2):
        w = struct.unpack_from("<H", gdt, i)[0]
        rm += b"\xC7\x06" + struct.pack("<HH", 0x0500 + i, w)

    # GDTR at 0x0520: limit=23, base=0x00000500
    gdtr = struct.pack("<HI", len(gdt) - 1, 0x00000500)
    for i in range(0, len(gdtr), 2):
        w = struct.unpack_from("<H", gdtr, i)[0]
        rm += b"\xC7\x06" + struct.pack("<HH", 0x0520 + i, w)

    # Zero IDT (32 * 8 = 256 bytes at 0x0600) and install vector 14 (#PF -> 0x000FE200)
    # rep stosw: di=0x0600, cx=128, ax=0
    rm += b"\xBF\x00\x06\xB9\x80\x00\x31\xC0\xF3\xAB"
    pf_handler = 0x000FE200
    idt14 = struct.pack("<HHBBH",
                        pf_handler & 0xFFFF,
                        0x0008,
                        0x00,
                        0x8E,                  # present, DPL=0, 32-bit interrupt gate
                        (pf_handler >> 16) & 0xFFFF)
    for i in range(0, len(idt14), 2):
        w = struct.unpack_from("<H", idt14, i)[0]
        rm += b"\xC7\x06" + struct.pack("<HH", 0x0600 + 14 * 8 + i, w)

    # IDTR at 0x0530: limit=255, base=0x00000600
    idtr = struct.pack("<HI", 32 * 8 - 1, 0x00000600)
    for i in range(0, len(idtr), 2):
        w = struct.unpack_from("<H", idtr, i)[0]
        rm += b"\xC7\x06" + struct.pack("<HH", 0x0530 + i, w)

    # lgdt [0x0520]; lidt [0x0530]
    rm += b"\x0F\x01\x16\x20\x05"
    rm += b"\x0F\x01\x1E\x30\x05"

    # Enable PE (CR0 |= 1)
    rm += b"\x0F\x20\xC0"                      # mov eax, cr0
    rm += b"\x0C\x01"                          # or al, 1
    rm += b"\x0F\x22\xC0"                      # mov cr0, eax

    # 32-bit far jump to 0x08:0x000FE0C0
    rm += b"\x66\xEA" + struct.pack("<IH", 0x000FE0C0, 0x0008)
    assert len(rm) <= 0xC0, f"RM code too large: {len(rm)}"
    rom[0xE000 : 0xE000 + len(rm)] = rm

    # ------------------------------------------------------------------
    # 32-bit protected-mode entry at phys 0x000FE0C0
    # ------------------------------------------------------------------
    pm = bytearray()
    pm += b"\x66\xB8\x10\x00"                  # mov ax, 0x10
    pm += b"\x8E\xD8\x8E\xC0\x8E\xD0"          # mov ds,ax; mov es,ax; mov ss,ax
    pm += b"\xBC" + struct.pack("<I", 0x00009000)  # mov esp, 0x9000

    # Zero PD (0x20000, 1024 dwords)
    pm += b"\xBF" + struct.pack("<I", 0x00020000)  # mov edi, 0x20000
    pm += b"\xB9" + struct.pack("<I", 1024)        # mov ecx, 1024
    pm += b"\x31\xC0\xF3\xAB"                      # xor eax,eax; rep stosd

    # PD[0] = 0x00021003 (PT at 0x21000, P|W)
    pm += b"\xC7\x05" + struct.pack("<II", 0x00020000, 0x00021003)

    # Identity-map PT[0..1023] = (i<<12) | 3
    pm += b"\xBF" + struct.pack("<I", 0x00021000)  # mov edi, 0x21000
    pm += b"\xB8" + struct.pack("<I", 0x00000003)  # mov eax, 3
    pm += b"\xB9" + struct.pack("<I", 1024)        # mov ecx, 1024
    loop_top = len(pm)
    pm += b"\xAB"                                  # stosd
    pm += b"\x05" + struct.pack("<I", 0x00001000)  # add eax, 0x1000
    pm += b"\x49"                                  # dec ecx
    pm += b"\x75" + struct.pack("<b", loop_top - (len(pm) + 2))  # jnz loop_top

    # Make page 0x11 (0x11000) and page 0x13 (0x13000) Read-Only (P=1, W=0)
    pm += b"\xC7\x05" + struct.pack("<II", 0x00021000 + 0x11 * 4, 0x00011001)
    pm += b"\xC7\x05" + struct.pack("<II", 0x00021000 + 0x13 * 4, 0x00013001)

    # Initialize straddling targets and result mailbox at 0x0550..0x0574
    # 32-bit target at 0x10FFE..0x11001: initial = 0x11223344
    pm += b"\xC7\x05" + struct.pack("<II", 0x00010FFE, 0x11223344)
    # 16-bit target at 0x12FFF..0x13000: initial = 0x5566 (pad surrounding bytes)
    pm += b"\x66\xC7\x05" + struct.pack("<IH", 0x00012FFF, 0x5566)
    # Clear mailbox 0x0550..0x0574
    for addr in range(0x0550, 0x0578, 4):
        pm += b"\xC7\x05" + struct.pack("<II", addr, 0)

    # Load CR3 = 0x20000 and CR0 = 0x80010001 (PG | WP | PE)
    pm += b"\xB8" + struct.pack("<I", 0x00020000)  # mov eax, 0x20000
    pm += b"\x0F\x22\xD8"                          # mov cr3, eax
    pm += b"\xB8" + struct.pack("<I", 0x80010001)  # mov eax, 0x80010001
    pm += b"\x0F\x22\xC0"                          # mov cr0, eax

    # Test 1: 32-bit cross-page RMW ADD across RW page 0x10 -> RO page 0x11
    # add dword ptr [0x00010FFE], 0x00441234
    pm += b"\x81\x05" + struct.pack("<II", 0x00010FFE, 0x00441234)
    # Store post-PF 32-bit result at 0x055C
    pm += b"\xA1" + struct.pack("<I", 0x00010FFE)  # mov eax, [0x10FFE]
    pm += b"\xA3" + struct.pack("<I", 0x0000055C)  # mov [0x055C], eax

    # Test 2: 16-bit cross-page RMW ADD across RW page 0x12 -> RO page 0x13
    # add word ptr [0x00012FFF], 0x1234
    pm += b"\x66\x81\x05" + struct.pack("<IH", 0x00012FFF, 0x1234)
    # Store post-PF 16-bit result at 0x056C
    pm += b"\x0F\xB7\x05" + struct.pack("<I", 0x00012FFF)  # movzx eax, word [0x12FFF]
    pm += b"\xA3" + struct.pack("<I", 0x0000056C)          # mov [0x056C], eax

    # Done sentinel 0xCAFEBABE at 0x0570; halt
    pm += b"\xC7\x05" + struct.pack("<II", 0x00000570, 0xCAFEBABE)
    pm += b"\xFA\xF4\xEB\xFD"                      # cli; hlt; jmp -2

    assert len(pm) <= 0x140, f"PM code too large: {len(pm)}"
    rom[0xE0C0 : 0xE0C0 + len(pm)] = pm

    # ------------------------------------------------------------------
    # 32-bit #PF (vector 14) handler at phys 0x000FE200
    # ------------------------------------------------------------------
    pf = bytearray()
    pf += b"\x50\x53"                              # push eax; push ebx
    pf += b"\xFF\x05" + struct.pack("<I", 0x00000550)  # inc dword [0x0550] (pf_count)
    pf += b"\x0F\x20\xD0"                          # mov eax, cr2
    pf += b"\x3D" + struct.pack("<I", 0x00011000)  # cmp eax, 0x11000
    j_not_11 = len(pf)
    pf += b"\x75\x00"                              # jnz check_13 (patched below)

    # Handle #PF on 0x11000: snapshot [0x10FFE] BEFORE enabling write!
    pf += b"\xA3" + struct.pack("<I", 0x00000558)  # mov [0x0558], eax (cr2_1)
    pf += b"\x8B\x1D" + struct.pack("<I", 0x00010FFE)  # mov ebx, [0x10FFE]
    pf += b"\x89\x1D" + struct.pack("<I", 0x00000554)  # mov [0x0554], ebx (pre_pf_32)
    pf += b"\xC7\x05" + struct.pack("<II", 0x00021000 + 0x11 * 4, 0x00011003)
    pf += b"\x0F\x01\x3D" + struct.pack("<I", 0x00011000)  # invlpg [0x11000]
    j_done1 = len(pf)
    pf += b"\xEB\x00"                              # jmp pf_ret

    # check_13:
    check_13 = len(pf)
    pf[j_not_11 + 1] = check_13 - (j_not_11 + 2)
    pf += b"\xA3" + struct.pack("<I", 0x00000568)  # mov [0x0568], eax (cr2_2)
    pf += b"\x0F\xB7\x1D" + struct.pack("<I", 0x00012FFF)  # movzx ebx, word [0x12FFF]
    pf += b"\x89\x1D" + struct.pack("<I", 0x00000564)      # mov [0x0564], ebx (pre_pf_16)
    pf += b"\xC7\x05" + struct.pack("<II", 0x00021000 + 0x13 * 4, 0x00013003)
    pf += b"\x0F\x01\x3D" + struct.pack("<I", 0x00013000)  # invlpg [0x13000]

    # pf_ret:
    pf_ret = len(pf)
    pf[j_done1 + 1] = pf_ret - (j_done1 + 2)
    pf += b"\x5B\x58"                              # pop ebx; pop eax
    pf += b"\x83\xC4\x04"                          # add esp, 4 (pop #PF error code)
    pf += b"\xCF"                                  # iretd

    rom[0xE200 : 0xE200 + len(pf)] = pf

    # Reset vector at F000:FFF0 -> jmp far F000:E000
    rom[0xFFF0 : 0xFFF5] = b"\xEA\x00\xE0\x00\xF0"
    return bytes(rom)


def sanitize(raw: bytes) -> str:
    txt = raw.decode("utf-8", errors="replace")
    txt = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", txt)
    return txt.replace("\r", "").replace("\x00", "")


def read_until(master_fd: int, deadline: float, marker: str) -> bytes:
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
        if marker in sanitize(bytes(buf)):
            break
    return bytes(buf)


def parse_le32_range(text: str, base: int) -> int | None:
    vals: dict[int, int] = {}
    for line in text.splitlines():
        m = re.match(r"^\s*([0-9A-Fa-f]+):\s+([0-9A-Fa-f]{2})\s*$", line)
        if m:
            vals[int(m.group(1), 16)] = int(m.group(2), 16)
    if all((base + i) in vals for i in range(4)):
        return (vals[base] | (vals[base + 1] << 8) |
                (vals[base + 2] << 16) | (vals[base + 3] << 24))
    return None


def run_mode(sim_bin: str, rom_path: str, jit: bool, timeout_s: float) -> tuple[bool, str]:
    label = "JIT" if jit else "NOJIT"
    master_fd, slave_fd = pty.openpty()
    proc = None
    try:
        proc = subprocess.Popen(
            [sim_bin],
            stdin=slave_fd,
            stdout=slave_fd,
            stderr=slave_fd,
            start_new_session=True,
            close_fds=True,
        )
        os.close(slave_fd)
        slave_fd = -1

        boot = read_until(master_fd, time.monotonic() + timeout_s, "sim>")
        if "sim>" not in sanitize(boot):
            return False, f"{label}: did not reach initial sim> prompt"

        setup = [
            f"SET CPU {'JIT' if jit else 'NOJIT'}",
            "DEP NCPUS 1",
            f"ATTACH ROM {rom_path}",
            "BOOT CPU",
        ]
        for cmd in setup:
            os.write(master_fd, (cmd + "\r").encode())
            time.sleep(0.05)

        run_out = read_until(master_fd, time.monotonic() + timeout_s, "HLT instruction")
        out_s = sanitize(run_out)
        if "HLT instruction" not in out_s:
            return False, f"{label}: did not reach HLT (output tail: {out_s[-300:]!r})"
        if "sim>" not in out_s.split("HLT instruction", 1)[-1]:
            run_out += read_until(master_fd, time.monotonic() + 3.0, "sim>")

        os.write(master_fd, b"EXAMINE 550-573\r")
        ex_out = sanitize(read_until(master_fd, time.monotonic() + 5.0, "sim>"))

        os.write(master_fd, b"EXIT\r")
        try:
            proc.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            pass

        pf_count = parse_le32_range(ex_out, 0x550)
        pre_32   = parse_le32_range(ex_out, 0x554)
        cr2_1    = parse_le32_range(ex_out, 0x558)
        post_32  = parse_le32_range(ex_out, 0x55C)
        pre_16   = parse_le32_range(ex_out, 0x564)
        cr2_2    = parse_le32_range(ex_out, 0x568)
        post_16  = parse_le32_range(ex_out, 0x56C)
        magic    = parse_le32_range(ex_out, 0x570)

        checks = [
            ("magic",    magic,    0xCAFEBABE),
            ("pf_count", pf_count, 2),
            ("cr2_1",    cr2_1,    0x00011000),
            ("pre_32",   pre_32,   0x11223344),
            ("post_32",  post_32,  0x11664578),
            ("cr2_2",    cr2_2,    0x00013000),
            ("pre_16",   pre_16,   0x00005566),
            ("post_16",  post_16,  0x0000679A),
        ]
        for name, got, exp in checks:
            if got != exp:
                got_s = f"0x{got:08X}" if got is not None else "None"
                return False, f"{label}: {name}={got_s}, expected 0x{exp:08X}"

        return True, (
            f"{label}: PASS (pf_count=2, pre32=0x{pre_32:08X}->0x{post_32:08X}, "
            f"pre16=0x{pre_16:04X}->0x{post_16:04X})"
        )
    finally:
        if slave_fd >= 0:
            try:
                os.close(slave_fd)
            except OSError:
                pass
        try:
            os.close(master_fd)
        except OSError:
            pass
        if proc is not None and proc.poll() is None:
            try:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
            except OSError:
                pass
            try:
                proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                pass


def main() -> int:
    ap = argparse.ArgumentParser(description="Cross-page #PF write atomicity unit test")
    ap.add_argument("--bin", default="BIN/x86" + (".exe" if os.name == "nt" else ""), help="Path to simh-ng x86 binary")
    ap.add_argument("--timeout", type=float, default=15.0, help="Per-mode timeout (s)")
    args = ap.parse_args()

    if pty is None:
        print("SKIP: test_cpu_pf_atomic.py requires POSIX pty")
        return 0

    if not os.path.exists(args.bin):
        print(f"FAIL: simulator binary not found: {args.bin}", file=sys.stderr)
        return 1

    rom_bytes = build_pf_atomic_rom()
    with tempfile.TemporaryDirectory(prefix="x86_pf_atomic_") as td:
        rom_path = os.path.join(td, "pf_atomic.rom")
        with open(rom_path, "wb") as f:
            f.write(rom_bytes)

        failed = 0
        for jit in (False, True):
            ok, msg = run_mode(args.bin, rom_path, jit=jit, timeout_s=args.timeout)
            print(msg, file=sys.stdout if ok else sys.stderr)
            if not ok:
                failed += 1
        return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
