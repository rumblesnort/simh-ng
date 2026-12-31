#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Unit tests for x86/hostfs/mk_vxd.py (ELF32 -> Windows 95 LE VxD linker).

Uses synthetic in-memory ELF32 fixtures (stdlib only, no nasm required) so it
runs identically on all CI hosts, plus an optional real hostfs_vxd.asm assembly
round-trip when nasm is available on PATH.
"""

from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
MK_VXD = os.path.join(REPO_ROOT, "x86", "hostfs", "mk_vxd.py")
HOSTFS_DIR = os.path.join(REPO_ROOT, "x86", "hostfs")

EM_386 = 3
SHT_NULL = 0
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_REL = 9
SHF_ALLOC = 0x2
SHF_EXECINSTR = 0x4
R_386_32 = 1
R_386_PC32 = 2


def build_synthetic_elf32(
    *,
    e_machine: int = EM_386,
    e_shstrndx: int | None = None,
    text_size: int = 128,
    ddb_val: int = 0x20,
    ddb_name: bytes = b"HOSTFS_DDB",
    relocs: list[tuple[int, int, int]] | None = None,
) -> bytes:
    """Build a minimal valid 32-bit little-endian ELF relocatable object."""
    text = bytearray(text_size)
    # Place recognizable DDB header signature + two placeholder dwords for relocs
    if ddb_val + 8 <= text_size:
        text[ddb_val : ddb_val + 8] = b"HOSTFS  "
    if relocs is None:
        # reloc 0: R_386_32 at offset 0x04 pointing to symbol 1 (HOSTFS_DDB)
        # reloc 1: R_386_PC32 at offset 0x0C pointing to symbol 2 (helper)
        relocs = [(0x04, 1, R_386_32), (0x0C, 2, R_386_PC32)]
        struct.pack_into("<i", text, 0x04, 0)
        struct.pack_into("<i", text, 0x0C, -4)

    shstrtab = b"\x00.text\x00.symtab\x00.strtab\x00.shstrtab\x00.rel.text\x00"
    strtab = b"\x00" + ddb_name + b"\x00helper\x00"
    off_ddb_name = 1
    off_helper = 1 + len(ddb_name) + 1

    # 3 symbols: NULL (0), HOSTFS_DDB (1), helper (2)
    symtab = bytearray()
    symtab += struct.pack("<IIIBBH", 0, 0, 0, 0, 0, 0)
    symtab += struct.pack("<IIIBBH", off_ddb_name, ddb_val, 8, (1 << 4) | 1, 0, 1)
    symtab += struct.pack("<IIIBBH", off_helper, 0x40 if text_size > 0x40 else 0, 4, (1 << 4) | 2, 0, 1)

    rel_text = bytearray()
    for r_off, r_sym, r_type in relocs:
        rel_text += struct.pack("<II", r_off, (r_sym << 8) | (r_type & 0xFF))

    # Section layout after 52-byte ELF header:
    # 0: NULL, 1: .text, 2: .symtab, 3: .strtab, 4: .shstrtab, 5: .rel.text
    cur = 52
    off_text = cur
    cur += len(text)
    off_symtab = cur
    cur += len(symtab)
    off_strtab = cur
    cur += len(strtab)
    off_shstrtab = cur
    cur += len(shstrtab)
    off_rel = cur
    cur += len(rel_text)
    e_shoff = cur

    shdrs = [
        # (name_off, type, flags, addr, offset, size, link, info, align, entsize)
        (0, SHT_NULL, 0, 0, 0, 0, 0, 0, 0, 0),
        (shstrtab.index(b".text"), SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, 0, off_text, len(text), 0, 0, 16, 0),
        (shstrtab.index(b".symtab"), SHT_SYMTAB, 0, 0, off_symtab, len(symtab), 3, 1, 4, 16),
        (shstrtab.index(b".strtab"), SHT_STRTAB, 0, 0, off_strtab, len(strtab), 0, 0, 1, 0),
        (shstrtab.index(b".shstrtab"), SHT_STRTAB, 0, 0, off_shstrtab, len(shstrtab), 0, 0, 1, 0),
        (shstrtab.index(b".rel.text"), SHT_REL, 0, 0, off_rel, len(rel_text), 2, 1, 4, 8),
    ]
    shstrndx = 4 if e_shstrndx is None else e_shstrndx

    ehdr = bytearray(52)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 1  # ELFCLASS32
    ehdr[5] = 1  # ELFDATA2LSB
    ehdr[6] = 1  # EV_CURRENT
    struct.pack_into("<HHIIIIIHHHHHH", ehdr, 16,
                     1, e_machine, 1, 0, 0, e_shoff, 0, 52, 0, 0, 40, len(shdrs), shstrndx)

    out = bytearray(ehdr)
    out += text
    out += symtab
    out += strtab
    out += shstrtab
    out += rel_text
    for sh in shdrs:
        out += struct.pack("<IIIIIIIIII", *sh)
    return bytes(out)


def verify_le_vxd(tc: unittest.TestCase, vxd: bytes, expected_ddb_off: int | None, min_fixups: int) -> int:
    """Validate MZ/LE headers, DDB ordinal 1 export, and fixup page bounds."""
    tc.assertGreaterEqual(len(vxd), 0x40 + 0xC4)
    tc.assertEqual(vxd[0:2], b"MZ")
    e_lfarlc = struct.unpack_from("<H", vxd, 0x18)[0]
    e_lfanew = struct.unpack_from("<I", vxd, 0x3C)[0]
    tc.assertGreaterEqual(e_lfarlc, 0x40)
    tc.assertEqual(e_lfanew, 0x40)

    le = vxd[e_lfanew : e_lfanew + 0xC4]
    tc.assertEqual(le[0:2], b"LE")
    cpu, os_type = struct.unpack_from("<HH", le, 0x08)
    tc.assertEqual(cpu, 2)      # i386
    tc.assertEqual(os_type, 4)  # Win386
    mflags = struct.unpack_from("<I", le, 0x10)[0]
    mpages = struct.unpack_from("<I", le, 0x14)[0]
    pagesize = struct.unpack_from("<I", le, 0x28)[0]
    lastpagesize = struct.unpack_from("<I", le, 0x2C)[0]
    off_objtab, objcnt = struct.unpack_from("<II", le, 0x40)
    off_restab = struct.unpack_from("<I", le, 0x58)[0]
    off_enttab = struct.unpack_from("<I", le, 0x5C)[0]
    off_fpagetab = struct.unpack_from("<I", le, 0x68)[0]
    off_frectab = struct.unpack_from("<I", le, 0x6C)[0]
    off_impmod = struct.unpack_from("<I", le, 0x70)[0]
    datapage = struct.unpack_from("<I", le, 0x80)[0]
    _devid, ddkver = struct.unpack_from("<HH", le, 0xC0)

    tc.assertEqual(mflags, 0x00028000)
    tc.assertEqual(pagesize, 4096)
    tc.assertEqual(objcnt, 1)
    tc.assertEqual(ddkver, 0x0400)
    tc.assertGreater(mpages, 0)
    tc.assertTrue(1 <= lastpagesize <= pagesize)

    # Object table entry 1
    o32_size, _base, _flags, o32_pagemap, o32_mapsize, _res = struct.unpack_from(
        "<IIIIII", vxd, e_lfanew + off_objtab
    )
    tc.assertEqual(o32_pagemap, 1)
    tc.assertEqual(o32_mapsize, mpages)
    tc.assertEqual(o32_size, (mpages - 1) * pagesize + lastpagesize)
    tc.assertEqual(len(vxd), datapage + o32_size)

    # Resident Name Table: ordinal 0 = HOSTFS, ordinal 1 = HOSTFS_DDB
    pos = e_lfanew + off_restab
    names = []
    while vxd[pos] != 0:
        nlen = vxd[pos]
        name = vxd[pos + 1 : pos + 1 + nlen].decode("ascii")
        ordinal = struct.unpack_from("<H", vxd, pos + 1 + nlen)[0]
        names.append((name, ordinal))
        pos += 1 + nlen + 2
    tc.assertEqual(names, [("HOSTFS", 0), ("HOSTFS_DDB", 1)])

    # Entry Table: ordinal 1 exported 32-bit entry pointing to DDB in obj 1
    cnt, btype, objnum, eflags, ddb_off = struct.unpack_from("<BBHBI", vxd, e_lfanew + off_enttab)
    tc.assertEqual(cnt, 1)
    tc.assertEqual(btype, 3)
    tc.assertEqual(objnum, 1)
    tc.assertEqual(eflags, 0x01)
    if expected_ddb_off is not None:
        tc.assertEqual(ddb_off, expected_ddb_off)
    tc.assertLess(ddb_off, o32_size)

    # Fixup Page Table & Fixup Record Table bounds
    frec_len = off_impmod - off_frectab
    fp_offs = [
        struct.unpack_from("<I", vxd, e_lfanew + off_fpagetab + i * 4)[0]
        for i in range(mpages + 1)
    ]
    tc.assertEqual(fp_offs[0], 0)
    tc.assertEqual(fp_offs[-1], frec_len)
    for i in range(mpages):
        tc.assertLessEqual(fp_offs[i], fp_offs[i + 1])

    fixup_count = 0
    for p in range(mpages):
        cur = fp_offs[p]
        end = fp_offs[p + 1]
        while cur < end:
            tc.assertLessEqual(cur + 9, end)
            src_type, flags, src_off, f_obj, tgt_off = struct.unpack_from(
                "<BBhBI", vxd, e_lfanew + off_frectab + cur
            )
            tc.assertEqual(src_type, 0x07)
            tc.assertEqual(flags, 0x10)
            tc.assertEqual(f_obj, 1)
            tc.assertTrue(-3 <= src_off < pagesize)
            tc.assertLess(tgt_off, o32_size)
            cur += 9
            fixup_count += 1
    tc.assertGreaterEqual(fixup_count, min_fixups)
    return ddb_off


class TestMkVxd(unittest.TestCase):
    def _run_cli(self, elf_bytes: bytes) -> tuple[subprocess.CompletedProcess[str], bytes | None]:
        with tempfile.TemporaryDirectory() as td:
            obj_path = os.path.join(td, "in.o")
            vxd_path = os.path.join(td, "out.vxd")
            with open(obj_path, "wb") as f:
                f.write(elf_bytes)
            cp = subprocess.run(
                [sys.executable, MK_VXD, obj_path, vxd_path],
                capture_output=True,
                text=True,
                timeout=15,
            )
            vxd_bytes = None
            if cp.returncode == 0 and os.path.isfile(vxd_path):
                with open(vxd_path, "rb") as f:
                    vxd_bytes = f.read()
            return cp, vxd_bytes

    def test_valid_single_page_vxd(self) -> None:
        elf = build_synthetic_elf32(text_size=128, ddb_val=0x20)
        cp, vxd = self._run_cli(elf)
        self.assertEqual(cp.returncode, 0, cp.stderr)
        assert vxd is not None
        verify_le_vxd(self, vxd, expected_ddb_off=0x20, min_fixups=1)
        # Verify relocated bytes in data page: R_386_32 at 0x04 -> 0x20; R_386_PC32 at 0x0C -> 0x40 - 4 - 0x0C
        datapage = struct.unpack_from("<I", vxd, 0x40 + 0x80)[0]
        self.assertEqual(struct.unpack_from("<I", vxd, datapage + 0x04)[0], 0x20)
        self.assertEqual(struct.unpack_from("<i", vxd, datapage + 0x0C)[0], 0x40 - 4 - 0x0C)

    def test_valid_multipage_and_cross_page_fixup(self) -> None:
        # 5000-byte .text with a 32-bit fixup straddling the 4096-byte page boundary (4094..4097)
        elf = build_synthetic_elf32(
            text_size=5000,
            ddb_val=0x100,
            relocs=[(4094, 1, R_386_32)],
        )
        cp, vxd = self._run_cli(elf)
        self.assertEqual(cp.returncode, 0, cp.stderr)
        assert vxd is not None
        # Cross-page fixup emits 2 fixup records (page 0 at +4094 and page 1 at -2)
        verify_le_vxd(self, vxd, expected_ddb_off=0x100, min_fixups=2)

    def test_reject_non_em386(self) -> None:
        for bad_mach in (62, 183, 0):  # EM_X86_64, EM_AARCH64, EM_NONE
            elf = build_synthetic_elf32(e_machine=bad_mach)
            cp, _ = self._run_cli(elf)
            self.assertNotEqual(cp.returncode, 0, f"expected failure for e_machine={bad_mach}")
            self.assertIn("EM_386", cp.stderr)

    def test_reject_shstrndx_out_of_range(self) -> None:
        for bad_idx in (6, 99, 0xFFFF):
            elf = build_synthetic_elf32(e_shstrndx=bad_idx)
            cp, _ = self._run_cli(elf)
            self.assertNotEqual(cp.returncode, 0, f"expected failure for e_shstrndx={bad_idx}")
            self.assertIn("e_shstrndx", cp.stderr)

    def test_reject_ddb_off_out_of_range(self) -> None:
        for bad_ddb in (128, 0x2000):
            elf = build_synthetic_elf32(text_size=128, ddb_val=bad_ddb, relocs=[])
            cp, _ = self._run_cli(elf)
            self.assertNotEqual(cp.returncode, 0, f"expected failure for ddb_off={bad_ddb}")
            self.assertIn("DDB offset", cp.stderr)

    def test_reject_truncated_elf(self) -> None:
        cp, _ = self._run_cli(b"\x7fELF\x01\x01")
        self.assertNotEqual(cp.returncode, 0)

    def test_optional_real_hostfs_vxd_with_nasm(self) -> None:
        nasm = shutil.which("nasm") or ("/opt/homebrew/bin/nasm" if os.path.isfile("/opt/homebrew/bin/nasm") else None)
        if not nasm:
            self.skipTest("nasm not installed on this host")
        src = os.path.join(HOSTFS_DIR, "hostfs_vxd.asm")
        with tempfile.TemporaryDirectory() as td:
            obj_path = os.path.join(td, "hostfs_vxd.o")
            vxd_path = os.path.join(td, "hostfs.vxd")
            cp_asm = subprocess.run(
                [nasm, "-f", "elf32", "-Werror", src, "-o", obj_path],
                capture_output=True,
                text=True,
                timeout=15,
            )
            self.assertEqual(cp_asm.returncode, 0, cp_asm.stderr)
            cp_lnk = subprocess.run(
                [sys.executable, MK_VXD, obj_path, vxd_path],
                capture_output=True,
                text=True,
                timeout=15,
            )
            self.assertEqual(cp_lnk.returncode, 0, cp_lnk.stderr)
            with open(vxd_path, "rb") as f:
                vxd = f.read()
            ddb_off = verify_le_vxd(self, vxd, expected_ddb_off=None, min_fixups=1)
            datapage = struct.unpack_from("<I", vxd, 0x40 + 0x80)[0]
            # VxD_Desc_Block + 0x0C holds the 8-byte space-padded module name
            self.assertEqual(vxd[datapage + ddb_off + 12 : datapage + ddb_off + 20], b"HOSTFS  ")


if __name__ == "__main__":
    unittest.main()
