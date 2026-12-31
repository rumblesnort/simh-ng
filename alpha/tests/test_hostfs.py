#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Automated integration & security test for clean-room alpha HOSTFS."""

import os
import pty
import re
import select
import struct
import subprocess
import sys
import tempfile
import time

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
CLIPPER_BIN = os.path.join(REPO, "BIN", "clipper")
CLIPPER_FW = os.path.join(REPO, "alpha", "clipper", "firmware", "build", "clipper_fw.elf")

HOSTFS_MMIO = 0x000000FFE0000000
HOSTFS_REQ_PA = 0x00073000
HOSTFS_PATH_PA = 0x00073200
HOSTFS_BUF_PA = 0x00073400
ELF_PA = 0x00200000


def make_alpha_elf(entry_pa, ret_imm16):
    """Build a minimal 64-bit little-endian Alpha ELF64 that sets R0=ret_imm16 and HALTs."""
    # lda $0, ret_imm16($31): op=0x08, ra=0, rb=31, disp=ret_imm16
    # call_pal 0x00 (HALT):   0x00000000
    insns = struct.pack("<II", (0x08 << 26) | (0 << 21) | (31 << 16) | (ret_imm16 & 0xFFFF), 0x00000000)

    # ELF64 header (64 bytes) + 1 program header (56 bytes) + payload at offset 0x100
    e_ident = b"\x7fELF\x02\x01\x01" + b"\x00" * 9
    ehdr = struct.pack(
        "<16sHHIQQQIHHHHHH",
        e_ident,
        2,              # ET_EXEC
        0x9026,         # EM_ALPHA
        1,              # EV_CURRENT
        entry_pa,       # e_entry
        64,             # e_phoff
        0,              # e_shoff
        0,              # e_flags
        64,             # e_ehsize
        56,             # e_phentsize
        1,              # e_phnum
        0, 0, 0,
    )
    phdr = struct.pack(
        "<IIQQQQQQ",
        1,              # PT_LOAD
        5,              # PF_R | PF_X
        0x100,          # p_offset
        entry_pa,       # p_vaddr
        entry_pa,       # p_paddr
        len(insns),     # p_filesz
        len(insns),     # p_memsz
        0x1000,         # p_align
    )
    pad = b"\x00" * (0x100 - len(ehdr) - len(phdr))
    return ehdr + phdr + pad + insns


def run_sim_cmd(cmds, timeout=15.0):
    """Run BIN/clipper with stdin script (portable across macOS/Linux)."""
    script = "\n".join(cmds) + "\n"
    res = subprocess.run(
        [CLIPPER_BIN],
        input=script,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )
    return res.returncode, res.stdout


def test_security_and_ro(host_dir, outside_file):
    """Verify .. traversal, escaping symlink, and -R RO enforcement via doorbell."""
    def write_bytes_cmds(pa, data):
        out = []
        for i, b in enumerate(data):
            out.append(f"DEP -B {pa + i:X} {b:02X}")
        return out

    def doorbell_test(label, op, flags, rel_path, expected_status, ro=True):
        # Build 64-byte HOSTFS_REQ at HOSTFS_REQ_PA
        req = struct.pack(
            "<IIiiQQIIQQII",
            op,
            flags,
            0,                  # fd
            0,                  # status
            0,                  # offset
            HOSTFS_BUF_PA,      # buf_pa
            64,                 # buf_len
            len(rel_path),      # path_len
            HOSTFS_PATH_PA,     # path_pa
            0,                  # file_size
            0,                  # mode
            0,                  # reserved
        )
        # Tiny Alpha stub at 0x200000: write REQ_PA_LO/HI, write DOORBELL, read status -> R0, HALT
        # Using DEP on MMIO? SIMH DEP only hits RAM; instead run 7 Alpha insns via LOAD/DEP.
        code_pa = 0x200000
        # Build insns using host-relative registers (R1=MMIO, R2=REQ_PA)
        insns = [
            0x20200000 | (0 << 16) | 0,
        ]
        # Simpler: invoke clipper firmware? No — direct Alpha stub assembled via alpha_asm or hand-encoded:
        #   stl $2, 0x04($1)
        #   srl $2, 32, $3
        #   stl $3, 0x08($1)
        #   stl $31, 0x0C($1)
        #   ldl $0, 0x0C($1)
        #   call_pal 0x00
        code = struct.pack(
            "<IIIIII",
            (0x2C << 26) | (2 << 21) | (1 << 16) | 0x04,    # stl $2, 4($1)
            (0x12 << 26) | (2 << 21) | (32 << 13) | (1 << 12) | (0x34 << 5) | 3,  # srl $2, 32, $3
            (0x2C << 26) | (3 << 21) | (1 << 16) | 0x08,    # stl $3, 8($1)
            (0x2C << 26) | (31 << 21) | (1 << 16) | 0x0C,   # stl $31, 12($1)
            (0x28 << 26) | (0 << 21) | (1 << 16) | 0x0C,    # ldl $0, 12($1)
            0x00000000,                                     # call_pal HALT
        )
        attach_flag = "-R " if ro else ""
        cmds = [
            "SET CPU ES40",
            "SET CPU 256M",
            "SET CPU NOJIT",
            f"ATTACH {attach_flag}HOSTFS {host_dir}",
            "SHOW HOSTFS STATE",
            *write_bytes_cmds(HOSTFS_REQ_PA, req),
            *write_bytes_cmds(HOSTFS_PATH_PA, rel_path.encode("ascii")),
            *write_bytes_cmds(code_pa, code),
            "DEP PALMODE 1",
            "DEP DMAPEN 0",
            f"DEP R1 {HOSTFS_MMIO:X}",
            f"DEP R2 {HOSTFS_REQ_PA:X}",
            f"DEP PC {code_pa:X}",
            "GO",
            "E R0",
            "QUIT",
        ]
        rc, out = run_sim_cmd(cmds)
        if rc != 0:
            raise AssertionError(f"{label}: rc={rc}\n{out}")
        # Parse R0 line (64-bit hex, signed 32-bit status)
        m = re.search(r"R0:\s*([0-9A-Fa-f]+)", out)
        if not m:
            raise AssertionError(f"{label}: R0 not found in output:\n{out}")
        r0 = int(m.group(1), 16)
        # Sign-extend 32-bit ldl result
        st = r0 & 0xFFFFFFFF
        if st >= 0x80000000:
            st -= 0x100000000
        if st != expected_status:
            raise AssertionError(f"{label}: expected status={expected_status}, got {st}\n{out}")
        print(f"PASS [{label}]: status={st}")

    # Valid read-only OPEN of hello.txt -> fd=0
    doorbell_test("security: valid OPEN", 1, 0, "hello.txt", 0)
    # .. traversal -> HOSTFS_EINVAL (-22)
    doorbell_test("security: reject .. traversal", 1, 0, "../outside.txt", -22)
    # Escaping symlink -> HOSTFS_EACCES (-13)
    doorbell_test("security: reject escaping symlink", 1, 0, "escape_link", -13)
    # Write/create on -R RO attach -> HOSTFS_EROFS (-30)
    doorbell_test("security: reject write on -R attach", 1, 1 | 4, "newfile.txt", -30)
    # FIFO open must fail immediately with HOSTFS_EACCES (-13) instead of stalling
    if hasattr(os, "mkfifo"):
        doorbell_test("security: reject FIFO open", 1, 0, "pipe_node", -13)
    # Dangling symlink create on RW attach must fail with HOSTFS_EACCES (-13)
    doorbell_test("security: reject dangling symlink create", 1, 1 | 4, "dangling_link", -13, ro=False)


def run_srm_session(host_dir, jit_flag, commands, stop_marker, timeout=12.0):
    """Run clipper SRM in an isolated PTY, send SRM commands, return output."""
    with tempfile.NamedTemporaryFile("w", suffix=".ini", delete=False) as f:
        ini_path = f.name
        f.write("\n".join([
            "SET CPU ES40",
            "SET CPU 256M",
            jit_flag,
            "SET CPU NOIDLE",
            f"ATTACH HOSTFS {host_dir}",
            f"LOAD {CLIPPER_FW}",
            "DEP PALMODE 1",
            "DEP PC 10000",
            "GO",
        ]) + "\n")
    master, slave = pty.openpty()
    p = subprocess.Popen(
        [CLIPPER_BIN, ini_path],
        stdin=slave, stdout=slave, stderr=slave,
        start_new_session=True, close_fds=True,
    )
    os.close(slave)
    buf = bytearray()
    try:
        t0 = time.monotonic()
        while time.monotonic() - t0 < 8.0:
            r, _, _ = select.select([master], [], [], 0.05)
            if master in r:
                d = os.read(master, 4096)
                if not d:
                    break
                buf.extend(d)
                if b">>> " in buf:
                    break
        if b">>> " not in buf:
            raise AssertionError(f"SRM prompt not reached:\n{buf.decode(errors='replace')}")
        for cmd in commands:
            os.write(master, (cmd + "\r").encode("ascii"))
            time.sleep(0.15)
        t1 = time.monotonic()
        while time.monotonic() - t1 < timeout:
            r, _, _ = select.select([master], [], [], 0.05)
            if master in r:
                try:
                    d = os.read(master, 4096)
                except OSError:
                    break
                if not d:
                    break
                buf.extend(d)
                if stop_marker.encode("ascii") in buf:
                    break
        if stop_marker.encode("ascii") in buf:
            os.write(master, b"E R0\r")
            t2 = time.monotonic()
            while time.monotonic() - t2 < 1.5:
                r, _, _ = select.select([master], [], [], 0.05)
                if master in r:
                    try:
                        d = os.read(master, 4096)
                    except OSError:
                        break
                    if not d:
                        break
                    buf.extend(d)
                    if b"R0:" in buf:
                        break
    finally:
        try:
            p.kill()
            p.wait(timeout=2)
        except Exception:
            pass
        os.close(master)
        try:
            os.remove(ini_path)
        except Exception:
            pass
    return buf.decode(errors="replace")


def test_srm_ls_and_boot(host_dir):
    """Verify LS HOST: and BOOT HOST:<elf> under JIT ON, NOJIT, and SMC reload."""
    # 1. LS HOST:
    out = run_srm_session(host_dir, "SET CPU JIT", ["LS HOST:"], "HALT", timeout=4.0)
    if "hello.txt" not in out or "t1.elf" not in out or "<DIR> sub" not in out:
        raise AssertionError(f"LS HOST: missing expected entries:\n{out}")
    print("PASS [SRM LS HOST:]: listed hello.txt, t1.elf, <DIR> sub")

    # 2. BOOT HOST:t1.elf under JIT ON and NOJIT
    for mode in ("SET CPU JIT", "SET CPU NOJIT"):
        out = run_srm_session(host_dir, mode, ["BOOT HOST:t1.elf"], "HALT instruction", timeout=5.0)
        if "HALT instruction" not in out or "0000000000001111" not in out:
            raise AssertionError(f"BOOT HOST:t1.elf ({mode}) failed:\n{out}")
        print(f"PASS [SRM BOOT HOST:t1.elf | {mode}]: R0=0x1111, halted cleanly")

    # 3. Load t1.elf, overwrite SAME PA 0x200000 with t2.elf, boot t2.elf (SMC test)
    out = run_srm_session(
        host_dir, "SET CPU JIT",
        ["LOAD HOST:t1.elf", "LOAD HOST:t2.elf", "BOOT HOST:t2.elf"],
        "HALT instruction", timeout=5.0,
    )
    if out.count("HOSTFS loaded OK") < 2 or "HALT instruction" not in out or "0000000000002222" not in out:
        raise AssertionError(f"SRM LOAD+BOOT SMC test failed:\n{out}")
    print("PASS [SRM LOAD+BOOT SMC | JIT]: loaded t1.elf, overwrote with t2.elf, R0=0x2222")


def main():
    if not os.path.exists(CLIPPER_BIN):
        print(f"SKIP: {CLIPPER_BIN} not found")
        return 0
    if not os.path.exists(CLIPPER_FW):
        print(f"SKIP: {CLIPPER_FW} not found")
        return 0

    with tempfile.TemporaryDirectory() as outer:
        host_dir = os.path.join(outer, "shared")
        os.mkdir(host_dir)
        os.mkdir(os.path.join(host_dir, "sub"))
        outside_file = os.path.join(outer, "outside.txt")
        with open(outside_file, "w") as f:
            f.write("secret")
        with open(os.path.join(host_dir, "hello.txt"), "w") as f:
            f.write("hello hostfs\n")
        os.symlink(outside_file, os.path.join(host_dir, "escape_link"))
        os.symlink(os.path.join(outer, "nonexistent_target"), os.path.join(host_dir, "dangling_link"))
        if hasattr(os, "mkfifo"):
            os.mkfifo(os.path.join(host_dir, "pipe_node"))
        with open(os.path.join(host_dir, "t1.elf"), "wb") as f:
            f.write(make_alpha_elf(ELF_PA, 0x1111))
        with open(os.path.join(host_dir, "t2.elf"), "wb") as f:
            f.write(make_alpha_elf(ELF_PA, 0x2222))

        test_security_and_ro(host_dir, outside_file)
        test_srm_ls_and_boot(host_dir)

    print("ALL HOSTFS TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
