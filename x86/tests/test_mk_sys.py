#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# test_mk_sys.py: Unit tests for clean-room ELF32 -> PE32 NT kernel driver linker.

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
HOSTFS_DIR = os.path.normpath(os.path.join(HERE, "..", "hostfs"))
sys.path.insert(0, HOSTFS_DIR)
import mk_sys  # noqa: E402


def build_minimal_elf32(entry_name="DriverEntry", e_machine=3,
                        bad_shstrndx=False, undef_sym=None):
    """Build a tiny valid ELF32 relocatable object in memory."""
    text = b"\x33\xc0\xc2\x08\x00"  # xor eax, eax; ret 8
    shstr = b"\x00.text\x00.symtab\x00.strtab\x00.shstrtab\x00"
    strtab = b"\x00" + entry_name.encode("ascii") + b"\x00"
    if undef_sym:
        strtab += undef_sym.encode("ascii") + b"\x00"

    sym0 = struct.pack("<IIIBBH", 0, 0, 0, 0, 0, 0)
    sym1 = struct.pack("<IIIBBH", 1, 0, len(text), 0x12, 0, 1)
    symtab = sym0 + sym1
    if undef_sym:
        u_off = 1 + len(entry_name) + 1
        symtab += struct.pack("<IIIBBH", u_off, 0, 0, 0x10, 0, 0)

    off_text = 52
    off_sym = off_text + len(text)
    off_str = off_sym + len(symtab)
    off_shstr = off_str + len(strtab)
    e_shoff = off_shstr + len(shstr)

    sh0 = struct.pack("<IIIIIIIIII", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    sh1 = struct.pack("<IIIIIIIIII", 1, 1, 6, 0, off_text, len(text), 0, 0, 4, 0)
    sh2 = struct.pack("<IIIIIIIIII", 7, 2, 0, 0, off_sym, len(symtab), 3, 1, 4, 16)
    sh3 = struct.pack("<IIIIIIIIII", 15, 3, 0, 0, off_str, len(strtab), 0, 0, 1, 0)
    sh4 = struct.pack("<IIIIIIIIII", 23, 3, 0, 0, off_shstr, len(shstr), 0, 0, 1, 0)

    shstrndx = 99 if bad_shstrndx else 4
    ehdr = struct.pack("<16sHHIIIIIHHHHHH",
                       b"\x7fELF\x01\x01\x01" + b"\x00" * 9,
                       1, e_machine, 1, 0, 0, e_shoff, 0,
                       52, 0, 0, 40, 5, shstrndx)
    return ehdr + text + symtab + strtab + shstr + sh0 + sh1 + sh2 + sh3 + sh4


class TestMkSys(unittest.TestCase):
    def test_valid_pe32_headers_and_checksum(self):
        elf = build_minimal_elf32()
        pe = mk_sys.build_pe_sys(elf)
        self.assertEqual(pe[:2], b"MZ")
        lfanew = struct.unpack_from("<I", pe, 0x3C)[0]
        self.assertEqual(pe[lfanew:lfanew + 4], b"PE\x00\x00")
        mach, nsec, _, _, _, opt_sz, _ = struct.unpack_from("<HHIIIHH", pe, lfanew + 4)
        self.assertEqual(mach, 0x014C)
        self.assertEqual(nsec, 3)
        self.assertEqual(opt_sz, 0xE0)
        opt = lfanew + 24
        self.assertEqual(struct.unpack_from("<H", pe, opt)[0], 0x010B)
        osmaj, osmin, _, _, ssmaj, ssmin = struct.unpack_from("<HHHHHH", pe, opt + 40)
        self.assertEqual((osmaj, osmin, ssmaj, ssmin), (4, 0, 4, 0))
        csum, subsys = struct.unpack_from("<IH", pe, opt + 64)
        self.assertEqual(subsys, 1)  # IMAGE_SUBSYSTEM_NATIVE
        self.assertEqual(csum, mk_sys.pe_checksum(pe, opt + 64))

    def test_reject_truncated(self):
        with self.assertRaises(ValueError):
            mk_sys.build_pe_sys(b"\x7fELF")

    def test_reject_wrong_machine(self):
        with self.assertRaises(ValueError):
            mk_sys.build_pe_sys(build_minimal_elf32(e_machine=62))

    def test_reject_bad_shstrndx(self):
        with self.assertRaises(ValueError):
            mk_sys.build_pe_sys(build_minimal_elf32(bad_shstrndx=True))

    def test_reject_missing_driver_entry(self):
        with self.assertRaises(ValueError):
            mk_sys.build_pe_sys(build_minimal_elf32(entry_name="NotEntry"))

    def test_live_hostfs_sys_roundtrip(self):
        nasm = shutil.which("nasm") or ("/opt/homebrew/bin/nasm" if os.path.exists("/opt/homebrew/bin/nasm") else None)
        if not nasm:
            self.skipTest("nasm not installed")
        asm = os.path.join(HOSTFS_DIR, "hostfs_sys.asm")
        with tempfile.TemporaryDirectory() as td:
            obj = os.path.join(td, "hostfs_sys.o")
            sys_out = os.path.join(td, "hostfs.sys")
            subprocess.run([nasm, "-f", "elf32", "-Werror", asm, "-o", obj], check=True)
            with open(obj, "rb") as f:
                pe = mk_sys.build_pe_sys(f.read())
            with open(sys_out, "wb") as f:
                f.write(pe)
            self.assertGreater(len(pe), 2048)
            opt = struct.unpack_from("<I", pe, 0x3C)[0] + 24
            csum = struct.unpack_from("<I", pe, opt + 64)[0]
            self.assertEqual(csum, mk_sys.pe_checksum(pe, opt + 64))
            rel_rva, rel_sz = struct.unpack_from("<II", pe, opt + 96 + 5 * 8)
            self.assertGreater(rel_sz, 0)
            self.assertGreater(rel_rva, 0)


if __name__ == "__main__":
    unittest.main()
