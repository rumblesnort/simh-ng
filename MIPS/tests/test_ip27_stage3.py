#!/usr/bin/env python3
# test_ip27_stage3.py: Stage 3 verification for SGI Origin 200 (IP27)
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SIM_BIN = os.path.join(REPO_ROOT, "BIN", "ip27.exe" if os.name == "nt" else "ip27")
PROM_BIN = os.path.join(REPO_ROOT, "MIPS", "ip27", "firmware", "build", "ip27_prom.bin")
ASM_PY = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "tools", "mips_asm.py")


def build_elf64_payload() -> bytes:
    """Assemble a tiny big-endian ELF64 payload that tests MIPS IV + TLB[63] + ARCS64 SPB."""
    src = """
    # $a0 = ARCS64 SPB pointer (0xA8000000_00001000)
    # $s7 = SN0 IO base (0x92000000_00000000)
    # Verify SPB magic == "ARCS" (0x53435241)
    lw      $t0, 0($a0)
    li      $t1, 0x53435241
    bne     $t0, $t1, fail
    nop

    # Verify MIPS IV MOVZ / MOVN / PREF
    li      $t2, 42
    li      $t3, 0
    li      $t4, 1
    li      $t5, 99
    movz    $t5, $t2, $t3     # $t3 == 0 -> $t5 = 42
    bne     $t5, $t2, fail
    nop
    li      $t6, 11
    movn    $t5, $t6, $t4     # $t4 != 0 -> $t5 = 11
    bne     $t5, $t6, fail
    nop
    pref    0, 0($a0)

    # Verify 64-entry R10K TLB entry index 63 (tlbwi / tlbp)
    li      $t0, 63
    mtc0    $t0, $index
    lui     $t1, 0x4000       # unique VPN2
    dmtc0   $t1, $entryhi
    li      $t2, 0x0003       # V=1, G=1
    dmtc0   $t2, $entrylo0
    dmtc0   $t2, $entrylo1
    tlbwi
    tlbp
    mfc0    $t3, $index
    li      $t0, 63
    bne     $t3, $t0, fail
    nop

    # Print IP27_STAGE3_BOOT_OK via IOC3 UART A
    la      $s0, msg_ok
    b       print_loop
    nop
fail:
    la      $s0, msg_fail
print_loop:
    lui     $t9, 0x9200
    dsll32  $t9, $t9, 0
    li      $t8, 0x0F240178
    daddu   $t9, $t9, $t8
1:
    lbu     $t0, 0($s0)
    beqz    $t0, 2f
    nop
    sb      $t0, 0($t9)
    daddiu  $s0, $s0, 1
    b       1b
    nop
2:
    # SIMH halt sentinel (BREAK 0xFFFFF)
    .word   0x03FFFFCD

.align 4
msg_ok:   .asciiz "IP27_STAGE3_BOOT_OK\\r\\n"
msg_fail: .asciiz "IP27_STAGE3_BOOT_FAIL\\r\\n"
"""
    with tempfile.TemporaryDirectory() as td:
        s_path = os.path.join(td, "payload.S")
        b_path = os.path.join(td, "payload.bin")
        with open(s_path, "w", encoding="ascii") as f:
            f.write(src)
        r = subprocess.run(
            [sys.executable, ASM_PY, s_path, "-o", b_path, "--base", "0x80300000", "--big-endian"],
            capture_output=True, text=True, timeout=30,
        )
        if r.returncode != 0:
            raise RuntimeError(f"payload asm failed: {r.stderr}")
        with open(b_path, "rb") as f:
            code = f.read()

    # Wrap in minimal big-endian ELF64 (entry = 0xFFFFFFFF80300000 -> RAM PA 0x00300000)
    entry = 0xFFFFFFFF80300000
    ehdr_sz = 64
    phdr_sz = 56
    data_off = ehdr_sz + phdr_sz
    ehdr = bytearray(ehdr_sz)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 2  # ELFCLASS64
    ehdr[5] = 2  # ELFDATA2MSB
    ehdr[6] = 1  # EV_CURRENT
    struct.pack_into(">HHIQQQIHHHHHH", ehdr, 16,
                     2, 8, 1, entry, ehdr_sz, 0, 0, ehdr_sz, phdr_sz, 1, 0, 0, 0)
    phdr = struct.pack(">IIQQQQQQ",
                       1, 7, data_off, entry, entry, len(code), len(code), 8)
    return bytes(ehdr) + phdr + code


def make_sgi_vh_disk(elf_bytes: bytes, size_bytes: int = 1024 * 1024) -> bytes:
    """Create a minimal disk image with SGI Volume Header (0x0BE5A941) at LBA 0 and ELF64 at LBA 1."""
    img = bytearray(size_bytes)
    struct.pack_into(">I", img, 0, 0x0BE5A941)
    img[512 : 512 + len(elf_bytes)] = elf_bytes
    return bytes(img)


def make_simh_zblk_disk(raw: bytes) -> bytes:
    """Encode raw bytes into a valid SIMH-ZBLK v1 (SMHZBLK1) sparse disk container."""
    magic = b"SMHZBLK1"
    cluster_sz = 65536
    hdr_sz = 64
    l1_entries = (len(raw) + cluster_sz - 1) // cluster_sz
    l1_off = hdr_sz
    l1_bytes = l1_entries * 8
    cur_off = (l1_off + l1_bytes + 7) & ~7
    l1 = bytearray(l1_bytes)
    payload = bytearray()
    for i in range(l1_entries):
        chunk = raw[i * cluster_sz : (i + 1) * cluster_sz]
        if any(chunk):
            comp = zlib.compress(chunk, 1)
            if len(comp) < len(chunk):
                entry = (cur_off & ((1 << 40) - 1)) | ((len(comp) & 0xFFFF) << 40) | (1 << 63)
                payload.extend(comp)
                cur_off += len(comp)
            else:
                entry = (cur_off & ((1 << 40) - 1)) | ((len(chunk) & 0xFFFF) << 40)
                payload.extend(chunk)
                cur_off += len(chunk)
            struct.pack_into("<Q", l1, i * 8, entry)
    hdr = bytearray(hdr_sz)
    hdr[0:8] = magic
    struct.pack_into("<HHIQIIQQ", hdr, 8, 1, 1, cluster_sz, len(raw), l1_entries, 0, l1_off, 0)
    pad = bytes((l1_off + l1_bytes + 7 & ~7) - (l1_off + l1_bytes))
    return bytes(hdr) + bytes(l1) + pad + bytes(payload)


def run_ip27_commands(cmds: str, timeout: int = 30) -> str:
    r = subprocess.run(
        [SIM_BIN],
        input=cmds,
        capture_output=True,
        text=True,
        timeout=timeout,
        cwd=REPO_ROOT,
    )
    return r.stdout + r.stderr


class TestIP27Stage3(unittest.TestCase):
    def setUp(self) -> None:
        self.assertTrue(os.path.exists(SIM_BIN), f"missing {SIM_BIN}")
        self.assertTrue(os.path.exists(PROM_BIN), f"missing {PROM_BIN}")

    def _run_pty(self, setup_cmds: list[bytes], user_cmd: bytes | None = None,
                 cmd_wait: float = 0.8) -> str:
        if os.name == "nt":
            # Windows fallback using piped stdin
            p = subprocess.Popen(
                [SIM_BIN], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, cwd=REPO_ROOT,
            )
            assert p.stdin is not None and p.stdout is not None
            try:
                for cmd in setup_cmds:
                    p.stdin.write(cmd + b"\n")
                p.stdin.flush()
                import time
                time.sleep(0.8)
                if user_cmd is not None:
                    p.stdin.write(user_cmd + b"\r")
                    p.stdin.flush()
                    time.sleep(cmd_wait)
                p.stdin.write(b"QUIT\n")
                p.stdin.flush()
                out = p.communicate(timeout=20)[0]
            finally:
                if p.poll() is None:
                    p.kill()
            return out.decode("latin1", "replace")

        import pty
        import select
        import time
        master, slave = pty.openpty()
        p = subprocess.Popen(
            [SIM_BIN], stdin=slave, stdout=slave, stderr=slave,
            cwd=REPO_ROOT, start_new_session=True,
        )
        os.close(slave)

        def read_for(secs: float) -> bytes:
            buf = b""
            end = time.time() + secs
            while time.time() < end:
                r, _, _ = select.select([master], [], [], 0.05)
                if r:
                    try:
                        d = os.read(master, 4096)
                        if not d:
                            break
                        buf += d
                    except OSError:
                        break
            return buf

        def wait_until(pat: bytes, secs: float = 4.0) -> bytes:
            buf = b""
            end = time.time() + secs
            while time.time() < end:
                r, _, _ = select.select([master], [], [], 0.05)
                if r:
                    try:
                        d = os.read(master, 4096)
                        if not d:
                            break
                        buf += d
                        if pat in buf:
                            return buf
                    except OSError:
                        break
            return buf

        try:
            out = wait_until(b"sim> ")
            for cmd in setup_cmds:
                os.write(master, cmd + b"\r")
                if cmd == b"GO":
                    out += wait_until(b">> ", 5.0)
                else:
                    out += wait_until(b"sim> ", 4.0)
            if user_cmd is not None:
                for ch in user_cmd + b"\r":
                    os.write(master, bytes([ch]))
                    out += read_for(0.08)
                out += read_for(cmd_wait)
            if b"sim>" not in out[-64:]:
                os.write(master, b"\x05")
                out += wait_until(b"sim> ", 2.0)
            os.write(master, b"QUIT\r")
            out += read_for(0.5)
        finally:
            os.close(master)
            if p.poll() is None:
                p.kill()
                p.wait(timeout=5)
        return out.decode("latin1", "replace")

    def test_01_r10k_banner_hinv_and_r12k(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            dsk = os.path.join(td, "dummy.dsk")
            with open(dsk, "wb") as f:
                f.write(b"\x00" * 65536)
            setup = [
                f"ATTACH ROM {PROM_BIN}".encode("ascii"),
                b"SET CPU R10000",
                b"SET CPU 512M",
                b"SET CPU NOJIT",
                b"SET ISP00 MODEL=ip27_9g",
                f"ATTACH ISP00 {dsk}".encode("ascii"),
                b"GO",
            ]
            out = self._run_pty(setup, user_cmd=b"hinv", cmd_wait=0.6)
            self.assertIn("SGI Origin 200 (IP27)", out)
            self.assertIn("MIPS R10000", out)
            self.assertIn("512 MB", out)
            self.assertIn("ISP1040B", out)
            self.assertIn("IOC3", out)
            self.assertIn("SEAGATE ST39102LC", out)
            self.assertIn("CPU: 1 x MIPS R10000", out)
            self.assertIn(">> ", out)

            # R12000 check
            setup_r12k = [
                f"ATTACH ROM {PROM_BIN}".encode("ascii"),
                b"SET CPU R12000",
                b"SET CPU 512M",
                b"SET CPU NOJIT",
                b"GO",
            ]
            out12 = self._run_pty(setup_r12k, user_cmd=b"hinv", cmd_wait=0.6)
            self.assertIn("MIPS R12000", out12)
            self.assertIn("PRId 0x0E23", out12)

    def test_02_boot_elf64_mips4_tlb63_nojit_and_jit(self) -> None:
        elf = build_elf64_payload()
        raw = make_sgi_vh_disk(elf)
        with tempfile.TemporaryDirectory() as td:
            dsk = os.path.join(td, "boot_vh.dsk")
            with open(dsk, "wb") as f:
                f.write(raw)
            for mode in ("NOJIT", "JIT"):
                with self.subTest(mode=mode):
                    setup = [
                        f"ATTACH ROM {PROM_BIN}".encode("ascii"),
                        b"SET CPU R10000",
                        b"SET CPU 512M",
                        f"SET CPU {mode}".encode("ascii"),
                        b"SET ISP00 MODEL=ip27_9g",
                        f"ATTACH ISP00 {dsk}".encode("ascii"),
                        b"GO",
                    ]
                    out = self._run_pty(setup, user_cmd=b"boot", cmd_wait=0.8)
                    self.assertIn("IP27_STAGE3_BOOT_OK", out, f"{mode} output:\n{out}")


if __name__ == "__main__":
    unittest.main()
