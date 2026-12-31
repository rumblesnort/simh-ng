#!/usr/bin/env python3
# test_hostfs.py: Automated verification for Tier 1 clean-room SPARC HostFS
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(SCRIPT_DIR)
TOOLS_DIR = os.path.join(FW_DIR, "tools")
sys.path.insert(0, TOOLS_DIR)

import sparc_asm  # noqa: E402


def make_elf64_be(entry, load_pa, payload):
    """Build a minimal big-endian SPARC v9 ELF64 with one PT_LOAD segment."""
    ehdr_size = 64
    phdr_size = 56
    p_offset = ehdr_size + phdr_size
    e_ident = b"\x7fELF" + bytes([2, 2, 1, 0]) + (b"\x00" * 8)
    ehdr = e_ident + struct.pack(
        ">HHIQQQIHHHHHH",
        2,              # ET_EXEC
        43,             # EM_SPARCV9
        1,              # EV_CURRENT
        entry,          # e_entry
        ehdr_size,      # e_phoff
        0,              # e_shoff
        0,              # e_flags
        ehdr_size,      # e_ehsize
        phdr_size,      # e_phentsize
        1,              # e_phnum
        0, 0, 0,        # shentsize, shnum, shstrndx
    )
    phdr = struct.pack(
        ">IIQQQQQQ",
        1,              # PT_LOAD
        7,              # PF_R | PF_W | PF_X
        p_offset,       # p_offset
        load_pa,        # p_vaddr
        load_pa,        # p_paddr
        len(payload),   # p_filesz
        len(payload),   # p_memsz
        0x1000,         # p_align
    )
    return ehdr + phdr + payload


def asm_bytes(lines, base=0x4000):
    return sparc_asm.assemble(lines, base)


def run_simh(simh, cmds, env=None, timeout=30):
    script = "\n".join(cmds) + "\nquit\n"
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    proc = subprocess.run(
        [simh],
        input=script.encode("ascii"),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=full_env,
        timeout=timeout,
        start_new_session=True,
    )
    return proc.stdout.decode("latin1", errors="replace"), proc.returncode


def parse_reg(out, name):
    m = re.search(rf"\b{re.escape(name)}:\s+([0-9A-Fa-f]+)", out)
    if not m:
        raise AssertionError(f"Register {name} not found in output:\n{out[-1200:]}")
    return int(m.group(1), 16)


def test_mmio_and_security(simh, prom_bin, env, label):
    with tempfile.TemporaryDirectory(prefix="sparc_hfs_mmio_") as tmp:
        share = os.path.join(tmp, "share")
        outside = os.path.join(tmp, "outside")
        os.makedirs(share)
        os.makedirs(outside)

        hello_data = b"Hello from SIMH HostFS!\n"
        with open(os.path.join(share, "hello.txt"), "wb") as f:
            f.write(hello_data)
        with open(os.path.join(outside, "secret.txt"), "wb") as f:
            f.write(b"TOP_SECRET")
        os.symlink(os.path.join(outside, "secret.txt"), os.path.join(share, "escape.txt"))

        # Guest SPARC v9 test program loaded at PA 0x4000.
        # Calls the clean-room SPARC v9 firmware HostFS doorbell directly at PA 0x1FFF1500000.
        # Writes results to PA 0x8000..0x803F:
        #   0x8000: MAGIC
        #   0x8004: open("hello.txt") fd
        #   0x8008: read bytes
        #   0x800C: close status
        #   0x8010: open("../outside/secret.txt") status (must be <0)
        #   0x8014: open("escape.txt") status (must be <0)
        #   0x8018: open("out.txt", O_WRONLY|O_CREAT|O_TRUNC) fd
        #   0x801C: write bytes
        #   0x8020: close status
        #   0x8024: stat("hello.txt") status
        #   0x8028: stat("hello.txt") file_size (low 32)
        #   0x802C: readdir(0) status
        #   0x8100: read buffer for hello.txt
        req_pa = 0x9000
        res_pa = 0x8000
        buf_pa = 0x8100
        p_hello = 0x9100
        p_trav = 0x9140
        p_sym = 0x9180
        p_out = 0x91C0
        p_wdata = 0x9200
        wbytes = b"written-by-sparc64"

        def store_str_blob(pa, s):
            lines = []
            for i, b in enumerate(s):
                lines.append(f"    set 0x{pa + i:x}, %g1")
                lines.append(f"    mov {b}, %g2")
                lines.append(f"    stb %g2, [%g1]")
            return lines

        def emit_req(op, flags, fd, offset, bpa, blen, ppa, plen):
            return [
                f"    set 0x{req_pa:x}, %l0",
                "    stx %g0, [%l0 + 0]",
                "    stx %g0, [%l0 + 8]",
                "    stx %g0, [%l0 + 16]",
                "    stx %g0, [%l0 + 24]",
                "    stx %g0, [%l0 + 32]",
                "    stx %g0, [%l0 + 40]",
                "    stx %g0, [%l0 + 48]",
                "    stx %g0, [%l0 + 56]",
                f"    mov {op}, %g1",
                "    stw %g1, [%l0 + 0]",
                f"    mov {flags}, %g1",
                "    stw %g1, [%l0 + 4]",
                f"    mov {fd}, %g1",
                "    stw %g1, [%l0 + 8]",
                f"    set 0x{offset:x}, %g1",
                "    stx %g1, [%l0 + 16]",
                f"    set 0x{bpa:x}, %g1",
                "    stx %g1, [%l0 + 24]",
                f"    set 0x{blen:x}, %g1",
                "    stw %g1, [%l0 + 32]",
                f"    set 0x{plen:x}, %g1",
                "    stw %g1, [%l0 + 36]",
                f"    set 0x{ppa:x}, %g1",
                "    stx %g1, [%l0 + 40]",
                "    set 0x1FFF0000, %l1",
                "    sllx %l1, 12, %l1",
                "    sethi %hi(0x01500000), %l2",
                "    or %l1, %l2, %l1",
                "    mov 4, %l2",
                "    stwa %l0, [%l1 + %l2] 0x14",
                "    mov 8, %l2",
                "    stwa %g0, [%l1 + %l2] 0x14",
                "    mov 12, %l2",
                "    mov 1, %l3",
                "    stwa %l3, [%l1 + %l2] 0x14",
                "    ldswa [%l1 + %l2] 0x14, %o0",
            ]

        prog = [
            ".org 0x4000",
            "    wrpr %g0, 0x14, %pstate",
            "    set 0x1FFF0000, %l1",
            "    sllx %l1, 12, %l1",
            "    sethi %hi(0x01500000), %l2",
            "    or %l1, %l2, %l1",
            "    lduwa [%l1 + %g0] 0x14, %g3",  # MAGIC
            f"    set 0x{res_pa:x}, %l4",
            "    stw %g3, [%l4 + 0]",
        ]
        prog += store_str_blob(p_hello, b"hello.txt\x00")
        prog += store_str_blob(p_trav, b"../outside/secret.txt\x00")
        prog += store_str_blob(p_sym, b"escape.txt\x00")
        prog += store_str_blob(p_out, b"out.txt\x00")
        prog += store_str_blob(p_wdata, wbytes)

        # OPEN hello.txt
        prog += emit_req(1, 0, 0, 0, 0, 0, p_hello, len(b"hello.txt"))
        prog += ["    stw %o0, [%l4 + 4]", "    mov %o0, %l5"]
        # READ hello.txt
        prog += [
            f"    set 0x{req_pa:x}, %l0",
            "    stx %g0, [%l0 + 0]",
            "    stx %g0, [%l0 + 8]",
            "    stx %g0, [%l0 + 16]",
            "    stx %g0, [%l0 + 24]",
            "    stx %g0, [%l0 + 32]",
            "    stx %g0, [%l0 + 40]",
            "    stx %g0, [%l0 + 48]",
            "    stx %g0, [%l0 + 56]",
            "    mov 2, %g1",
            "    stw %g1, [%l0 + 0]",
            "    stw %l5, [%l0 + 8]",
            f"    set 0x{buf_pa:x}, %g1",
            "    stx %g1, [%l0 + 24]",
            "    mov 64, %g1",
            "    stw %g1, [%l0 + 32]",
            "    mov 4, %l2",
            "    stwa %l0, [%l1 + %l2] 0x14",
            "    mov 8, %l2",
            "    stwa %g0, [%l1 + %l2] 0x14",
            "    mov 12, %l2",
            "    mov 1, %l3",
            "    stwa %l3, [%l1 + %l2] 0x14",
            "    ldswa [%l1 + %l2] 0x14, %o0",
            "    stw %o0, [%l4 + 8]",
        ]
        # CLOSE hello.txt
        prog += [
            "    mov 4, %g1",
            "    stw %g1, [%l0 + 0]",
            "    stw %l5, [%l0 + 8]",
            "    mov 12, %l2",
            "    mov 1, %l3",
            "    stwa %l3, [%l1 + %l2] 0x14",
            "    ldswa [%l1 + %l2] 0x14, %o0",
            "    stw %o0, [%l4 + 12]",
        ]
        # OPEN ../outside/secret.txt (traversal -> must fail)
        prog += emit_req(1, 0, 0, 0, 0, 0, p_trav, len(b"../outside/secret.txt"))
        prog += ["    stw %o0, [%l4 + 16]"]
        # OPEN escape.txt (escaping symlink -> must fail)
        prog += emit_req(1, 0, 0, 0, 0, 0, p_sym, len(b"escape.txt"))
        prog += ["    stw %o0, [%l4 + 20]"]
        # OPEN out.txt O_WRONLY|O_CREAT|O_TRUNC (1|4|8 = 13)
        prog += emit_req(1, 13, 0, 0, 0, 0, p_out, len(b"out.txt"))
        prog += ["    stw %o0, [%l4 + 24]", "    mov %o0, %l6"]
        # WRITE out.txt
        prog += [
            f"    set 0x{req_pa:x}, %l0",
            "    mov 3, %g1",
            "    stw %g1, [%l0 + 0]",
            "    stw %l6, [%l0 + 8]",
            "    stx %g0, [%l0 + 16]",
            f"    set 0x{p_wdata:x}, %g1",
            "    stx %g1, [%l0 + 24]",
            f"    mov {len(wbytes)}, %g1",
            "    stw %g1, [%l0 + 32]",
            "    mov 12, %l2",
            "    mov 1, %l3",
            "    stwa %l3, [%l1 + %l2] 0x14",
            "    ldswa [%l1 + %l2] 0x14, %o0",
            "    stw %o0, [%l4 + 28]",
        ]
        # CLOSE out.txt
        prog += [
            "    mov 4, %g1",
            "    stw %g1, [%l0 + 0]",
            "    stw %l6, [%l0 + 8]",
            "    mov 12, %l2",
            "    mov 1, %l3",
            "    stwa %l3, [%l1 + %l2] 0x14",
            "    ldswa [%l1 + %l2] 0x14, %o0",
            "    stw %o0, [%l4 + 32]",
        ]
        # STAT hello.txt
        prog += emit_req(5, 0, 0, 0, 0, 0, p_hello, len(b"hello.txt"))
        prog += [
            "    stw %o0, [%l4 + 36]",
            "    lduw [%l0 + 52], %g1",   # low 32 bits of file_size at +0x34
            "    stw %g1, [%l4 + 40]",
        ]
        # READDIR index 0
        prog += emit_req(6, 0, 0, 0, buf_pa + 0x80, 128, p_hello, 0)
        prog += [
            "    stw %o0, [%l4 + 44]",
            # Pack 12 32-bit result words into %g1..%g6 (two per 64-bit global) + hello.txt in %g7?
            # Use two 64-bit loads for results (10 words) and %g7 = hello check, OR just pack 12 words in %g1..%g6
            "    ldx [%l4 + 0], %g1",     # hi=MAGIC, lo=open hello fd
            "    ldx [%l4 + 8], %g2",     # hi=read len, lo=close hello
            "    ldx [%l4 + 16], %g3",    # hi=traversal, lo=symlink escape
            "    ldx [%l4 + 24], %g4",    # hi=open out fd, lo=write len
            "    ldx [%l4 + 32], %g5",    # hi=close out, lo=stat status
            "    ldx [%l4 + 40], %g6",    # hi=stat size, lo=readdir len
            f"    set 0x{buf_pa:x}, %l7",
            "    ldx [%l7 + 0], %g7",     # first 8 bytes of hello.txt ("Hello fr")
            "    hcall 2",
        ]

        raw_path = os.path.join(tmp, "mmio_test.bin")
        with open(raw_path, "wb") as f:
            f.write(asm_bytes(prog, 0x4000))

        # Test RW mode
        out, rc = run_simh(simh, [
            f"attach rom {prom_bin}",
            f"attach hostfs {share}",
            f'set hostfs bootfile="mmio_test.bin"',
            f"load {raw_path} 4000",
            "d pc 4000",
            "d npc 4004",
            "go",
            "show hostfs state",
            "ex g1", "ex g2", "ex g3", "ex g4", "ex g5", "ex g6", "ex g7",
        ], env=env)
        assert rc == 0, f"[{label}] RW simh rc={rc}:\n{out}"
        assert "HOSTFS state:" in out, f"[{label}] SHOW HOSTFS STATE missing"

        def s32(v):
            v &= 0xFFFFFFFF
            return v - 0x100000000 if v >= 0x80000000 else v

        def hi32(v):
            return (v >> 32) & 0xFFFFFFFF

        def lo32(v):
            return v & 0xFFFFFFFF

        g1 = parse_reg(out, "G1")
        g2 = parse_reg(out, "G2")
        g3 = parse_reg(out, "G3")
        g4 = parse_reg(out, "G4")
        g5 = parse_reg(out, "G5")
        g6 = parse_reg(out, "G6")
        g7 = parse_reg(out, "G7")

        assert hi32(g1) == 0x48463031, f"[{label}] bad MAGIC: {hex(hi32(g1))}"
        assert s32(lo32(g1)) >= 0, f"[{label}] open hello.txt failed"
        assert s32(hi32(g2)) == len(hello_data), f"[{label}] read len mismatch"
        assert s32(lo32(g2)) == 0, f"[{label}] close hello.txt failed"
        assert s32(hi32(g3)) == -13, f"[{label}] traversal not rejected: {s32(hi32(g3))}"
        assert s32(lo32(g3)) == -13, f"[{label}] symlink escape not rejected: {s32(lo32(g3))}"
        assert s32(hi32(g4)) >= 0, f"[{label}] open out.txt failed"
        assert s32(lo32(g4)) == len(wbytes), f"[{label}] write len mismatch"
        assert s32(hi32(g5)) == 0, f"[{label}] close out.txt failed"
        assert s32(lo32(g5)) == 0, f"[{label}] stat hello.txt failed"
        assert s32(hi32(g6)) == len(hello_data), f"[{label}] stat size mismatch"
        assert s32(lo32(g6)) > 0, f"[{label}] readdir failed"

        assert struct.pack(">Q", g7) == hello_data[:8], f"[{label}] guest hello.txt prefix mismatch"
        with open(os.path.join(share, "out.txt"), "rb") as f:
            got = f.read()
        assert got == wbytes, f"[{label}] host out.txt mismatch: {got!r} != {wbytes!r}"

        # Verify read-only (-R) blocks writes with HOSTFS_EROFS (-30)
        os.remove(os.path.join(share, "out.txt"))
        out_ro, rc_ro = run_simh(simh, [
            f"attach rom {prom_bin}",
            f"attach -r hostfs {share}",
            f"load {raw_path} 4000",
            "d pc 4000",
            "d npc 4004",
            "go",
            "ex g4",
        ], env=env)
        assert rc_ro == 0, f"[{label}] RO simh rc={rc_ro}:\n{out_ro}"
        ro_s = s32(hi32(parse_reg(out_ro, "G4")))
        assert ro_s == -30, f"[{label}] RO open did not return HOSTFS_EROFS (-30): got {ro_s}"
        assert not os.path.exists(os.path.join(share, "out.txt")), f"[{label}] RO mode created out.txt!"


def test_elf64_boot_and_dir_host(simh, prom_bin, env, label):
    with tempfile.TemporaryDirectory(prefix="sparc_hfs_elf_") as tmp:
        with open(os.path.join(tmp, "alpha.txt"), "wb") as f:
            f.write(b"1234567")

        # Tiny SPARC v9 ELF64 loaded to PA 0x4000:
        # Sets %g5 = 0xCAFEBABE, executes loop to exercise JIT, then halts (hcall 2).
        code = asm_bytes([
            ".org 0x4000",
            "    sethi %hi(0xCAFEBABE), %g5",
            "    or %g5, 0x2BE, %g5",
            "    mov 16, %g4",
            "loop:",
            "    subcc %g4, 1, %g4",
            "    bne loop",
            "    nop",
            "    hcall 2",
        ], 0x4000)
        elf = make_elf64_be(0x4000, 0x4000, code)
        elf_path = os.path.join(tmp, "tiny.elf")
        with open(elf_path, "wb") as f:
            f.write(elf)

        # First test BOOT HOSTFS directly (exercises ELF64 loader + JIT SMC invalidation)
        out, rc = run_simh(simh, [
            f"attach rom {prom_bin}",
            f"attach hostfs {tmp}",
            'set hostfs bootfile=tiny.elf',
            "boot hostfs",
            "ex g5",
        ], env=env)
        assert rc == 0, f"[{label}] ELF64 boot rc={rc}:\n{out}"
        assert "simh-ng HostFS booting host:tiny.elf" in out, f"[{label}] Missing HostFS boot banner:\n{out}"
        g5 = parse_reg(out, "G5")
        assert g5 == 0xCAFEBABE, f"[{label}] ELF64 G5 mismatch: 0x{g5:x}"

        # Test dir host: and boot host:tiny.elf via standard OFW CIF entry (PA 0x1FFF0002000)
        cif_prog = asm_bytes([
            ".org 0x5000",
            "    wrpr %g0, 0x14, %pstate",
            "    setx 0x1FFF0002000, %g1, %l0",
            "    set 0x6000, %o0",
            "    set 0x6100, %g1",
            "    stx %g1, [%o0 + 0]",   # "interpret"
            "    mov 1, %g1",
            "    stx %g1, [%o0 + 8]",   # nargs = 1
            "    mov 1, %g1",
            "    stx %g1, [%o0 + 16]",  # nrets = 1
            "    set 0x6120, %g1",
            "    stx %g1, [%o0 + 24]",  # "dir host:"
            "    jmpl [%l0 + 0], %o7",
            "    nop",
            "    set 0x6000, %o0",
            "    set 0x6140, %g1",
            "    stx %g1, [%o0 + 24]",  # "boot host:tiny.elf"
            "    jmpl [%l0 + 0], %o7",
            "    nop",
            "    hcall 2",
        ], 0x5000)
        cif_path = os.path.join(tmp, "cif_test.bin")
        with open(cif_path, "wb") as f:
            f.write(cif_prog)

        # Store NUL-terminated strings right in guest RAM using deposit commands? No, load a blob.
        str_blob = bytearray(0x80)
        str_blob[0x00:0x0A] = b"interpret\x00"
        str_blob[0x20:0x2A] = b"dir host:\x00"
        str_blob[0x40:0x53] = b"boot host:tiny.elf\x00"
        str_path = os.path.join(tmp, "cif_strs.bin")
        with open(str_path, "wb") as f:
            f.write(str_blob)

        out2, rc2 = run_simh(simh, [
            f"attach rom {prom_bin}",
            f"attach hostfs {tmp}",
            f"load {cif_path} 5000",
            f"load {str_path} 6100",
            "d pc 5000",
            "d npc 5004",
            "go",
            "ex g5",
        ], env=env)
        assert rc2 == 0, f"[{label}] CIF dir/boot rc={rc2}:\n{out2}"
        assert "alpha.txt" in out2, f"[{label}] dir host: missing alpha.txt:\n{out2}"
        assert "tiny.elf" in out2, f"[{label}] dir host: missing tiny.elf:\n{out2}"
        assert parse_reg(out2, "G5") == 0xCAFEBABE, f"[{label}] CIF boot host:tiny.elf failed:\n{out2}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=True)
    ap.add_argument("--prom-bin", default=os.path.join(FW_DIR, "build", "ultra5_prom.bin"))
    args = ap.parse_args()

    modes = [("JIT", {})]
    if os.environ.get("SPARC_NO_JIT") != "1":
        modes.append(("NOJIT", {"SPARC_NO_JIT": "1"}))

    passed = 0
    for label, env in modes:
        test_mmio_and_security(args.simh, args.prom_bin, env, label)
        print(f"PASS hostfs_mmio_and_security ({label})")
        passed += 1
        test_elf64_boot_and_dir_host(args.simh, args.prom_bin, env, label)
        print(f"PASS hostfs_elf64_boot_and_dir_host ({label})")
        passed += 1

    print(f"ALL {passed}/{passed} HostFS tests PASSED")


if __name__ == "__main__":
    main()
