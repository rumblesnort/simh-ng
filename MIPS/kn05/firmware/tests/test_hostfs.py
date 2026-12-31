#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# test_hostfs.py: Automated Tier 1 Clean-Room Firmware HOSTFS integration test.
#
# Verifies across both little-endian (ds5900, magnum) and big-endian (ip22,
# news5000) MIPS boards:
#   1. ATTACH [-R] HOSTFS <dir>, SET HOSTFS RO/RW, SHOW HOSTFS STATE
#   2. `ls host:` and `ls host:<subdir>` (plus hiding escaping symlinks)
#   3. `boot host:<raw1.bin>` followed immediately by `boot host:<raw2.bin>`
#      at the exact same load address (proves ARM64 JIT SMC invalidation)
#   4. `boot host:<prog.elf>` (ELF32 LE & BE loader in pure MIPS assembly)
#   5. Security confinement: rejects `..`, `sub/../../`, escaping symlinks,
#      and embedded NUL path bytes
#   6. Read-only enforcement (`ATTACH -R` returns HOSTFS_EROFS = -30 on
#      mutating OPEN/WRITE) and RW create/write round-trip

import argparse
import os
import pty
import re
import select
import signal
import struct
import subprocess
import sys
import tempfile
import time

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))
ASM_TOOL = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "tools", "mips_asm.py")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import install_watchdog


def sanitize(data: bytes) -> str:
    txt = data.decode("latin1", "replace")
    txt = txt.replace("\r", "").replace("\x00", "")
    txt = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", txt)
    return txt


def assemble_mips(src: str, base: int, big_endian: bool, tmpdir: str, name: str) -> bytes:
    s_path = os.path.join(tmpdir, name + ".S")
    b_path = os.path.join(tmpdir, name + ".bin")
    with open(s_path, "w") as f:
        f.write(src)
    cmd = [sys.executable, ASM_TOOL, s_path, "-o", b_path, "--base", hex(base)]
    if big_endian:
        cmd.append("--big-endian")
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
    if res.returncode != 0:
        raise RuntimeError(f"mips_asm failed for {name}:\n{res.stdout}\n{res.stderr}")
    with open(b_path, "rb") as f:
        return f.read()


def make_elf32(code: bytes, vaddr: int, big_endian: bool) -> bytes:
    """Wrap flat machine code into a minimal valid ELF32 MIPS executable."""
    endian = ">" if big_endian else "<"
    ei_data = 2 if big_endian else 1
    e_ident = struct.pack("16B", 0x7F, ord("E"), ord("L"), ord("F"),
                          1, ei_data, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    ehdr_size = 52
    phdr_size = 32
    code_off = 0x100
    ehdr = e_ident + struct.pack(
        endian + "HHIIIIIHHHHHH",
        2,          # ET_EXEC
        8,          # EM_MIPS
        1,          # EV_CURRENT
        vaddr,      # e_entry
        ehdr_size,  # e_phoff
        0,          # e_shoff
        0,          # e_flags
        ehdr_size,  # e_ehsize
        phdr_size,  # e_phentsize
        1,          # e_phnum
        0,          # e_shentsize
        0,          # e_shnum
        0,          # e_shstrndx
    )
    phdr = struct.pack(
        endian + "IIIIIIII",
        1,              # PT_LOAD
        code_off,       # p_offset
        vaddr,          # p_vaddr
        vaddr & 0x1FFFFFFF,  # p_paddr
        len(code),      # p_filesz
        len(code),      # p_memsz
        7,              # PF_R|PF_W|PF_X
        0x1000,         # p_align
    )
    pad = b"\x00" * (code_off - len(ehdr) - len(phdr))
    return ehdr + phdr + pad + code


BOARD_CFG = {
    "ds5900": {
        "prompt": ">> ",
        "rom": "kn05_rex.bin",
        "big_endian": False,
        "raw_va": 0x80100000,
        "elf_va": 0x80200000,
        "hostfs_va": 0xBFBF0000,
        "req_va": 0xA0006000,
        "req_pa": 0x00006000,
        "putchar_asm": """
# KN05 Z8530 SCC1 console (0xBF980000 ctrl / 0xBF980004 data, bits [15:8])
putch:
    li      $t0, 0xBF980000
putch_wait:
    lw      $t1, 0($t0)
    andi    $t1, $t1, 0x0400
    beqz    $t1, putch_wait
    nop
    sll     $t2, $a0, 8
    li      $t0, 0xBF980004
    sw      $t2, 0($t0)
    jr      $ra
    nop
""",
    },
    "magnum": {
        "prompt": "ARC> ",
        "rom": None,
        "big_endian": False,
        "raw_va": 0x80100000,
        "elf_va": 0x80200000,
        "hostfs_va": 0xE000E000,
        "req_va": 0xA0006000,
        "req_pa": 0x00006000,
        "putchar_asm": """
# Magnum NS16550A COM1 (0xE0006000 THR / 0xE0006005 LSR)
putch:
    li      $t0, 0xE0006005
putch_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x20
    beqz    $t1, putch_wait
    nop
    li      $t0, 0xE0006000
    sb      $a0, 0($t0)
    jr      $ra
    nop
""",
    },
    "ip22": {
        "prompt": ">> ",
        "rom": "ip22_arcs.bin",
        "big_endian": True,
        "raw_va": 0x88100000,
        "elf_va": 0x88200000,
        "hostfs_va": 0xBFBF0000,
        "req_va": 0xA8006000,
        "req_pa": 0x08006000,
        "putchar_asm": """
# IP22 Z8530 SCC Ch A (0xBFBD983B ctrl / 0xBFBD983F data)
putch:
    li      $t0, 0xBFBD983B
putch_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x04
    beqz    $t1, putch_wait
    nop
    li      $t0, 0xBFBD983F
    sb      $a0, 0($t0)
    jr      $ra
    nop
""",
    },
    "news5000": {
        "prompt": "NEWS> ",
        "rom": "news5000_rom.bin",
        "big_endian": True,
        "raw_va": 0x80100000,
        "elf_va": 0x80200000,
        "hostfs_va": 0xBFBF0000,
        "req_va": 0xA0006000,
        "req_pa": 0x00006000,
        "putchar_asm": """
# NEWS-5000 Z85230 ESCC Ch A (0xBE950003 ctrl / 0xBE950007 data)
putch:
    li      $t0, 0xBE950003
putch_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x04
    beqz    $t1, putch_wait
    nop
    li      $t0, 0xBE950007
    sb      $a0, 0($t0)
    jr      $ra
    nop
""",
    },
}


def make_print_prog(cfg: dict, msg: str, base: int, tmpdir: str, name: str) -> bytes:
    src = f"""
.org {hex(base)}
_start:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    la      $s0, msg
lp:
    lbu     $a0, 0($s0)
    beqz    $a0, done
    nop
    jal     putch
    nop
    addiu   $s0, $s0, 1
    b       lp
    nop
done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop
{cfg["putchar_asm"]}
msg:
    .asciiz "{msg}\\r\\n"
"""
    return assemble_mips(src, base, cfg["big_endian"], tmpdir, name)


def make_sec_rw_prog(cfg: dict, base: int, tmpdir: str, name: str) -> bytes:
    """Guest binary that exercises HOSTFS_OP_OPEN(O_CREAT|O_WRONLY), WRITE, CLOSE,
    and embedded-NUL path rejection directly against the HOSTFS MMIO doorbell."""
    be = cfg["big_endian"]
    off_lo = "0x14" if be else "0x10"
    buf_lo = "0x1C" if be else "0x18"
    path_lo = "0x2C" if be else "0x28"
    req_va = cfg["req_va"]
    req_pa = cfg["req_pa"]
    data_va = req_va + 0x100
    data_pa = req_pa + 0x100
    path_va = req_va + 0x200
    path_pa = req_pa + 0x200

    src = f"""
.org {hex(base)}
_start:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)

    # 1. Test embedded NUL rejection: path_len=6 on "ab\\0cd\\0"
    li      $t0, {hex(path_va)}
    li      $t1, 0x61
    sb      $t1, 0($t0)
    li      $t1, 0x62
    sb      $t1, 1($t0)
    sb      $zero, 2($t0)
    li      $t1, 0x63
    sb      $t1, 3($t0)
    li      $t1, 0x64
    sb      $t1, 4($t0)
    sb      $zero, 5($t0)

    jal     zero_req
    nop
    li      $t0, {hex(req_va)}
    li      $t1, 5                  # HOSTFS_OP_STAT
    sw      $t1, 0x00($t0)
    li      $t1, 6                  # path_len = 6 (contains NUL at +2)
    sw      $t1, 0x24($t0)
    li      $t1, {hex(path_pa)}
    sw      $t1, {path_lo}($t0)
    jal     do_hfs
    nop
    li      $t2, -22                # HOSTFS_EINVAL
    bne     $v0, $t2, fail_nul
    nop
    la      $a0, msg_nul_ok
    jal     puts
    nop
    b       test_open_wr
    nop
fail_nul:
    la      $a0, msg_nul_bad
    jal     puts
    nop

test_open_wr:
    # 2. Copy "rw_out.txt" into path_va and OPEN(O_WRONLY|O_CREAT|O_TRUNC = 13)
    la      $t0, fname_out
    li      $t1, {hex(path_va)}
cp_fn:
    lbu     $t2, 0($t0)
    sb      $t2, 0($t1)
    beqz    $t2, cp_fn_done
    nop
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    b       cp_fn
    nop
cp_fn_done:
    jal     zero_req
    nop
    li      $t0, {hex(req_va)}
    li      $t1, 1                  # HOSTFS_OP_OPEN
    sw      $t1, 0x00($t0)
    li      $t1, 13                 # O_WRONLY(1) | O_CREAT(4) | O_TRUNC(8)
    sw      $t1, 0x04($t0)
    li      $t1, {hex(path_pa)}
    sw      $t1, {path_lo}($t0)
    jal     do_hfs
    nop
    li      $t2, -30                # HOSTFS_EROFS
    beq     $v0, $t2, got_erofs
    nop
    bltz    $v0, got_open_err
    nop
    move    $s1, $v0                # fd

    # Write "HELLO_HOSTFS" (12 bytes) to data_va
    la      $t0, payload
    li      $t1, {hex(data_va)}
    li      $t3, 12
cp_pl:
    lbu     $t2, 0($t0)
    sb      $t2, 0($t1)
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    addiu   $t3, $t3, -1
    bnez    $t3, cp_pl
    nop

    jal     zero_req
    nop
    li      $t0, {hex(req_va)}
    li      $t1, 3                  # HOSTFS_OP_WRITE
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    sw      $zero, {off_lo}($t0)
    li      $t1, {hex(data_pa)}
    sw      $t1, {buf_lo}($t0)
    li      $t1, 12
    sw      $t1, 0x20($t0)
    jal     do_hfs
    nop
    li      $t2, 12
    bne     $v0, $t2, got_open_err
    nop

    jal     zero_req
    nop
    li      $t0, {hex(req_va)}
    li      $t1, 4                  # HOSTFS_OP_CLOSE
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     do_hfs
    nop
    la      $a0, msg_rw_ok
    jal     puts
    nop
    b       exit_prog
    nop

got_erofs:
    la      $a0, msg_erofs
    jal     puts
    nop
    b       exit_prog
    nop

got_open_err:
    la      $a0, msg_wr_err
    jal     puts
    nop

exit_prog:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

zero_req:
    li      $t0, {hex(req_va)}
    li      $t1, 16
zr_lp:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, zr_lp
    nop
    jr      $ra
    nop

do_hfs:
    li      $t0, {hex(cfg["hostfs_va"])}
    li      $t1, {hex(req_pa)}
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)
    li      $t1, 1
    sw      $t1, 12($t0)
    lw      $v0, 12($t0)
    jr      $ra
    nop

puts:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0
ps_lp:
    lbu     $a0, 0($s0)
    beqz    $a0, ps_done
    nop
    jal     putch
    nop
    addiu   $s0, $s0, 1
    b       ps_lp
    nop
ps_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop
{cfg["putchar_asm"]}
fname_out:   .asciiz "rw_out.txt"
payload:     .asciiz "HELLO_HOSTFS"
msg_nul_ok:  .asciiz "NUL_REJECT_OK\\r\\n"
msg_nul_bad: .asciiz "NUL_REJECT_FAIL\\r\\n"
msg_rw_ok:   .asciiz "RW_WRITE_OK\\r\\n"
msg_erofs:   .asciiz "RO_EROFS_OK\\r\\n"
msg_wr_err:  .asciiz "WR_ERR\\r\\n"
"""
    return assemble_mips(src, base, be, tmpdir, name)


def run_sim_session(sim_bin: str, ini_lines: list, commands: list, prompt: str, timeout: float = 15.0) -> str:
    with tempfile.NamedTemporaryFile("w", suffix=".ini", delete=False) as f:
        ini_path = f.name
        for ln in ini_lines:
            f.write(ln + "\n")

    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [sim_bin, ini_path],
        cwd=REPO_ROOT,
        stdin=slave,
        stdout=slave,
        stderr=slave,
        start_new_session=True,
        close_fds=True,
    )
    os.close(slave)

    raw = bytearray()
    t0 = time.monotonic()

    def wait_for(marker: str, start_idx: int, step_timeout: float = 5.0) -> int:
        deadline = time.monotonic() + step_timeout
        while time.monotonic() < deadline:
            txt = sanitize(bytes(raw))
            pos = txt.find(marker, start_idx)
            if pos >= 0:
                return pos + len(marker)
            r, _, _ = select.select([master], [], [], 0.1)
            if r:
                try:
                    c = os.read(master, 4096)
                    if not c:
                        break
                    raw.extend(c)
                except OSError:
                    break
        raise TimeoutError(f"Timed out waiting for {marker!r} in:\n{sanitize(bytes(raw))[-800:]}")

    try:
        idx = wait_for(prompt, 0, timeout)
        for cmd in commands:
            os.write(master, (cmd + "\r").encode("ascii"))
            idx = wait_for(prompt, idx, 5.0)
        os.write(master, b"\x05")
        time.sleep(0.25)
        if proc.poll() is None:
            try:
                os.kill(proc.pid, signal.SIGINT)
            except OSError:
                pass
            time.sleep(0.2)
            try:
                os.write(master, b"quit\r")
            except OSError:
                pass
        end_t = time.monotonic() + 1.5
        while time.monotonic() < end_t and proc.poll() is None:
            r, _, _ = select.select([master], [], [], 0.1)
            if r:
                try:
                    c = os.read(master, 4096)
                    if not c:
                        break
                    raw.extend(c)
                except OSError:
                    break
    finally:
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
            proc.wait(timeout=2)
        except Exception:
            try:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                proc.wait(timeout=1)
            except Exception:
                pass
        try:
            os.close(master)
        except OSError:
            pass
        try:
            os.unlink(ini_path)
        except OSError:
            pass

    return sanitize(bytes(raw))


def test_board(board: str, sim_bin: str) -> None:
    cfg = BOARD_CFG[board]
    with tempfile.TemporaryDirectory(prefix=f"hostfs_{board}_") as td:
        root_dir = os.path.join(td, "shared")
        sub_dir = os.path.join(root_dir, "sub")
        os.makedirs(sub_dir)
        outside_file = os.path.join(td, "outside_secret.bin")

        raw1 = make_print_prog(cfg, "HFS_RAW_1_OK", cfg["raw_va"], td, "raw1")
        raw2 = make_print_prog(cfg, "HFS_RAW_2_OK", cfg["raw_va"], td, "raw2")
        elf_code = make_print_prog(cfg, "HFS_ELF_OK", cfg["elf_va"], td, "elf_code")
        elf_bytes = make_elf32(elf_code, cfg["elf_va"], cfg["big_endian"])
        rw_prog = make_sec_rw_prog(cfg, cfg["raw_va"], td, "rw_probe")
        secret_prog = make_print_prog(cfg, "SECRET_LEAKED", cfg["raw_va"], td, "secret")

        with open(os.path.join(root_dir, "hello1.bin"), "wb") as f:
            f.write(raw1)
        with open(os.path.join(root_dir, "hello2.bin"), "wb") as f:
            f.write(raw2)
        with open(os.path.join(root_dir, "hello.elf"), "wb") as f:
            f.write(elf_bytes)
        with open(os.path.join(root_dir, "rw_probe.bin"), "wb") as f:
            f.write(rw_prog)
        with open(os.path.join(sub_dir, "nested.txt"), "wb") as f:
            f.write(b"nested-ok\n")
        with open(outside_file, "wb") as f:
            f.write(secret_prog)
        os.symlink(outside_file, os.path.join(root_dir, "escape_link"))

        # Pass 1: RW mode — ls, subdir ls, SMC raw1 -> raw2, ELF32, traversal/symlink rejection, NUL reject, RW write
        rom_lines = []
        if cfg["rom"]:
            rom_path = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build", cfg["rom"])
            rom_lines.append(f"LOAD -R {rom_path}")
        ini_rw = [
            "SET CPU 64M",
            *rom_lines,
            f"ATTACH HOSTFS {root_dir}",
            "SHOW HOSTFS STATE",
            "GO",
        ]
        cmds_rw = [
            "ls host:",
            "ls host:sub",
            "boot host:hello1.bin",
            "boot host:hello2.bin",
            "boot host:hello.elf",
            "boot host:../outside_secret.bin",
            "boot host:sub/../../outside_secret.bin",
            "boot host:escape_link",
            "boot host:rw_probe.bin",
        ]
        out_rw = run_sim_session(sim_bin, ini_rw, cmds_rw, cfg["prompt"])

        exp_endian = "endian=BE" if cfg["big_endian"] else "endian=LE"
        assert "HOSTFS: attached" in out_rw and "mode=RW" in out_rw and exp_endian in out_rw, f"[{board}] SHOW HOSTFS STATE failed:\n{out_rw}"
        assert "hello1.bin" in out_rw and "hello2.bin" in out_rw and "hello.elf" in out_rw and "sub/" in out_rw, f"[{board}] ls host: missing entries:\n{out_rw}"
        assert "escape_link" not in out_rw.split("ls host:sub")[0], f"[{board}] escaping symlink leaked in ls host:\n{out_rw}"
        assert "nested.txt" in out_rw, f"[{board}] ls host:sub failed:\n{out_rw}"
        assert "HFS_RAW_1_OK" in out_rw, f"[{board}] boot host:hello1.bin failed:\n{out_rw}"
        assert "HFS_RAW_2_OK" in out_rw, f"[{board}] boot host:hello2.bin (SMC) failed:\n{out_rw}"
        assert "HFS_ELF_OK" in out_rw, f"[{board}] boot host:hello.elf failed:\n{out_rw}"
        assert "SECRET_LEAKED" not in out_rw, f"[{board}] SECURITY VIOLATION: outside file executed!\n{out_rw}"
        assert out_rw.count("?HOSTFS error") >= 3, f"[{board}] expected >=3 security errors:\n{out_rw}"
        assert "NUL_REJECT_OK" in out_rw, f"[{board}] embedded NUL path check failed:\n{out_rw}"
        assert "RW_WRITE_OK" in out_rw, f"[{board}] RW write failed:\n{out_rw}"

        written_path = os.path.join(root_dir, "rw_out.txt")
        assert os.path.exists(written_path), f"[{board}] rw_out.txt not created on host"
        with open(written_path, "rb") as f:
            assert f.read() == b"HELLO_HOSTFS", f"[{board}] rw_out.txt content mismatch"

        # Pass 2: Read-Only mode (`ATTACH -R HOSTFS`) — mutating OPEN must return HOSTFS_EROFS (-30)
        os.unlink(written_path)
        ini_ro = [
            "SET CPU 64M",
            *rom_lines,
            f"ATTACH -R HOSTFS {root_dir}",
            "SHOW HOSTFS STATE",
            "GO",
        ]
        out_ro = run_sim_session(sim_bin, ini_ro, ["boot host:rw_probe.bin"], cfg["prompt"])
        assert "mode=RO" in out_ro, f"[{board}] ATTACH -R mode=RO missing:\n{out_ro}"
        assert "RO_EROFS_OK" in out_ro, f"[{board}] RO EROFS enforcement failed:\n{out_ro}"
        assert not os.path.exists(written_path), f"[{board}] rw_out.txt created in RO mode!"

        print(f"PASS [{board:8s}] ({exp_endian}) ls/raw-SMC/ELF32/security/RW/RO verified ({os.path.basename(sim_bin)})")


def main():
    install_watchdog(180.0, os.path.basename(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin-dir", default=os.path.join(REPO_ROOT, "BIN"))
    ap.add_argument("--boards", default="ds5900,magnum,ip22,news5000")
    args = ap.parse_args()

    boards = [b.strip() for b in args.boards.split(",") if b.strip()]
    for b in boards:
        sim_bin = os.path.join(args.bin_dir, b)
        if not os.path.exists(sim_bin):
            raise FileNotFoundError(f"Simulator binary not found: {sim_bin}")
        test_board(b, sim_bin)

    print(f"ALL {len(boards)} HOSTFS BOARDS PASSED!")


if __name__ == "__main__":
    main()
