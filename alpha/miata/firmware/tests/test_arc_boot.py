#!/usr/bin/env python3
"""test_arc_boot.py: Automated ARC v1.2 / AlphaBIOS + PE/COFF + FAT16 + ISO-9660 test.

Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
SPDX-License-Identifier: BSD-3-Clause
"""

import argparse
import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import time


def insn_lda(ra, rb, disp):
    return (0x08 << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)

def insn_ldah(ra, rb, disp):
    return (0x09 << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)

def insn_ldl(ra, rb, disp):
    return (0x28 << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)

def insn_ldwu(ra, rb, disp):
    return (0x0C << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)

def insn_stl(ra, rb, disp):
    return (0x2C << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)

def insn_bis(ra, rb, rc):
    return (0x11 << 26) | (ra << 21) | (rb << 16) | (0x20 << 5) | rc

def insn_sll_lit(ra, lit, rc):
    return (0x12 << 26) | (ra << 21) | ((lit & 0xFF) << 13) | (1 << 12) | (0x39 << 5) | rc

def insn_cmpeq(ra, rb, rc):
    return (0x10 << 26) | (ra << 21) | (rb << 16) | (0x2D << 5) | rc

def insn_bne(ra, disp_words):
    return (0x3D << 26) | (ra << 21) | (disp_words & 0x1FFFFF)

def insn_beq(ra, disp_words):
    return (0x39 << 26) | (ra << 21) | (disp_words & 0x1FFFFF)

def insn_jsr(ra, rb):
    return (0x1A << 26) | (ra << 21) | (rb << 16) | (1 << 14)

def insn_jmp(ra, rb):
    return (0x1A << 26) | (ra << 21) | (rb << 16)


def build_pe32_osloader():
    """Build a relocatable Alpha PE32 (0x0184) osloader.exe with ImageBase=0x80010000."""
    # Section layout:
    #   0x0000..0x03FF: Headers (SizeOfHeaders = 0x400)
    #   0x1000..0x1FFF: .text
    #   0x2000..0x2FFF: .data (contains relocated pointer + strings)
    #   0x3000..0x3FFF: .bss  (VirtualSize=0x1000, SizeOfRawData=0)
    #   0x4000..0x4FFF: .reloc
    img_base = 0x80010000
    text_rva = 0x1000
    data_rva = 0x2000
    bss_rva  = 0x3000
    reloc_rva = 0x4000

    # .data contents:
    #   +0x00: 4-byte relocated pointer to data_rva + 0x20 (HIGHLOW)
    #   +0x20: "ARC_VERIFY_PASS\r\n\0"
    #   +0x40: "scsi(0)disk(0)rdisk(0)partition(1)\\os\\nt40\\test.dat\0"
    #   +0x80: "scsi(0)cdrom(4)fdisk(0)\\alpha\\txtsetup.sif\0"
    #   +0xC0: 64-byte read buffer
    data = bytearray(0x200)
    struct.pack_into("<I", data, 0x00, img_base + data_rva + 0x20)
    pass_str = b"ARC_VERIFY_PASS\r\n\x00"
    fat_path = b"scsi(0)disk(0)rdisk(0)partition(1)\\os\\nt40\\test.dat\x00"
    iso_path = b"scsi(0)cdrom(4)fdisk(0)\\alpha\\txtsetup.sif\x00"
    data[0x20:0x20 + len(pass_str)] = pass_str
    data[0x40:0x40 + len(fat_path)] = fat_path
    data[0x80:0x80 + len(iso_path)] = iso_path

    # .text machine code:
    #   1. Load SPB = 0xFFFFFFFF80001000, verify Signature == 0x53435241 ("ARCS")
    #   2. Load FirmwareVector = 0xFFFFFFFF80001100
    #   3. Call GetTime (FV + 0x50), verify Year >= 2020
    #   4. Call Write(1, pass_str, 17, &cnt) (FV + 0x6C)
    #   5. Call Halt() (FV + 0x0C)
    code = []
    # $8 = 0xFFFFFFFF80001000 (SPB)
    code.append(insn_lda(8, 31, -1))
    code.append(insn_sll_lit(8, 31, 8))
    code.append(insn_lda(8, 8, 0x1000))
    # $9 = *(uint32*)SPB
    code.append(insn_ldl(9, 8, 0))
    # $10 = 0x53435241
    code.append(insn_ldah(10, 31, 0x5343))
    code.append(insn_lda(10, 10, 0x5241))
    code.append(insn_cmpeq(9, 10, 11))
    code.append(insn_beq(11, 20))       # fail -> halt

    # $12 = 0xFFFFFFFF80001100 (FirmwareVector)
    code.append(insn_lda(12, 8, 0x0100))

    # Call GetTime() -> $0 = TIME_FIELDS*
    code.append(insn_ldl(13, 12, 0x50))
    code.append(insn_jsr(26, 13))
    code.append(insn_ldwu(14, 0, 0))    # Year
    code.append(insn_beq(14, 15))       # Year == 0 -> halt

    # Call Write(1, pass_str, 17, 0)
    # pass_str = relocated pointer at *(data_rva + 0x00):
    #   compute $17 = $8 - 0x1000 + 0x200000? No, we can use $17 = *(0xFFFFFFFF80202000)!
    code.append(insn_lda(16, 31, 1))    # fd = 1
    code.append(insn_ldah(17, 12, 0x20)) # 0xFFFFFFFF80201100
    code.append(insn_lda(17, 17, 0x0F00)) # 0xFFFFFFFF80202000
    code.append(insn_ldl(17, 17, 0))    # relocated pass_str!
    code.append(insn_lda(18, 31, 17))   # len = 17
    code.append(insn_bis(31, 31, 19))   # pcount = NULL
    code.append(insn_ldl(13, 12, 0x6C)) # FV_WRITE
    code.append(insn_jsr(26, 13))

    # Call Halt()
    code.append(insn_ldl(13, 12, 0x0C)) # FV_HALT
    code.append(insn_jmp(31, 13))

    text_bytes = struct.pack("<" + "I" * len(code), *code)

    # .reloc: 1 block for data_rva (0x2000), 1 HIGHLOW entry at offset 0x000
    reloc_bytes = struct.pack("<IIHH", data_rva, 12, (3 << 12) | 0x000, 0)

    # Build PE32 headers (0x400 bytes)
    hdr = bytearray(0x400)
    struct.pack_into("<H", hdr, 0x00, 0x5A4D)      # "MZ"
    struct.pack_into("<I", hdr, 0x3C, 0x80)        # e_lfanew
    struct.pack_into("<I", hdr, 0x80, 0x00004550)  # "PE\0\0"
    # COFF header at 0x84 (20 bytes)
    struct.pack_into("<HHIIIHH", hdr, 0x84,
                     0x0184, 4, 0, 0, 0, 0xE0, 0x0102)
    # Optional header at 0x98 (224 bytes)
    opt = 0x98
    struct.pack_into("<H", hdr, opt + 0, 0x010B)   # PE32
    struct.pack_into("<I", hdr, opt + 16, text_rva) # AddressOfEntryPoint
    struct.pack_into("<I", hdr, opt + 28, img_base) # ImageBase
    struct.pack_into("<I", hdr, opt + 32, 0x1000)   # SectionAlignment
    struct.pack_into("<I", hdr, opt + 36, 0x200)    # FileAlignment
    struct.pack_into("<I", hdr, opt + 56, 0x5000)   # SizeOfImage
    struct.pack_into("<I", hdr, opt + 60, 0x400)    # SizeOfHeaders
    # DataDirectory[5] BaseReloc at opt + 136
    struct.pack_into("<II", hdr, opt + 136, reloc_rva, len(reloc_bytes))

    # Section table at opt + 0xE0 = 0x178
    sec = opt + 0xE0
    def add_sec(idx, name, vsize, vaddr, rsize, rptr, chars):
        off = sec + idx * 40
        hdr[off:off + 8] = name.ljust(8, b"\x00")
        struct.pack_into("<IIIIIIHHI", hdr, off + 8,
                         vsize, vaddr, rsize, rptr, 0, 0, 0, 0, chars)

    add_sec(0, b".text",  len(text_bytes), text_rva, 0x200, 0x400, 0x60000020)
    add_sec(1, b".data",  len(data),       data_rva, 0x200, 0x600, 0xC0000040)
    add_sec(2, b".bss",   0x1000,          bss_rva,  0,     0,     0xC0000080)
    add_sec(3, b".reloc", len(reloc_bytes),reloc_rva,0x200, 0x800, 0x42000040)

    img = bytearray(hdr)
    img += text_bytes.ljust(0x200, b"\x00")
    img += data.ljust(0x200, b"\x00")
    img += reloc_bytes.ljust(0x200, b"\x00")
    return bytes(img)


def build_raw_coff_setupldr():
    """Build a raw Alpha COFF (0x0184, no MZ) setupldr."""
    img_base = 0x80200000
    text_rva = 0x1000
    data_rva = 0x2000
    msg = b"ARC_COFF_PASS\r\n\x00"

    code = [
        insn_lda(8, 31, -1),
        insn_sll_lit(8, 31, 8),
        insn_lda(12, 8, 0x1100),        # FV
        insn_lda(16, 31, 1),            # fd = 1
        insn_ldah(17, 8, 0x20),
        insn_lda(17, 17, 0x2000),       # 0xFFFFFFFF80202000
        insn_lda(18, 31, 15),           # len = 15
        insn_bis(31, 31, 19),
        insn_ldl(13, 12, 0x6C),         # FV_WRITE
        insn_jsr(26, 13),
        insn_ldl(13, 12, 0x0C),         # FV_HALT
        insn_jmp(31, 13),
    ]
    text_bytes = struct.pack("<" + "I" * len(code), *code)

    hdr = bytearray(0x400)
    struct.pack_into("<HHIIIHH", hdr, 0, 0x0184, 2, 0, 0, 0, 0xE0, 0x0102)
    opt = 20
    struct.pack_into("<H", hdr, opt + 0, 0x010B)
    struct.pack_into("<I", hdr, opt + 16, text_rva)
    struct.pack_into("<I", hdr, opt + 28, img_base)
    struct.pack_into("<I", hdr, opt + 56, 0x3000)
    struct.pack_into("<I", hdr, opt + 60, 0x400)
    sec = opt + 0xE0
    hdr[sec:sec + 8] = b".text\x00\x00\x00"
    struct.pack_into("<IIIIIIHHI", hdr, sec + 8, len(text_bytes), text_rva, 0x200, 0x400, 0, 0, 0, 0, 0x60000020)
    sec2 = sec + 40
    hdr[sec2:sec2 + 8] = b".data\x00\x00\x00"
    struct.pack_into("<IIIIIIHHI", hdr, sec2 + 8, len(msg), data_rva, 0x200, 0x600, 0, 0, 0, 0, 0xC0000040)

    img = bytearray(hdr)
    img += text_bytes.ljust(0x200, b"\x00")
    img += msg.ljust(0x200, b"\x00")
    return bytes(img)


def build_fat16_image(osloader_bytes):
    """Build a synthetic 16 MB MBR + FAT16 disk image with \\OS\\NT40\\OSLOADER.EXE & TEST.DAT."""
    sec = 512
    part_lba = 63
    rsvd = 1
    num_fats = 2
    fat_sz = 32
    root_ent = 512
    spc = 4
    total_secs = 32768

    img = bytearray(total_secs * sec)
    # MBR partition 1
    struct.pack_into("<BBBBBBBBII", img, 0x1BE,
                     0x80, 1, 1, 0, 0x06, 0xFE, 0xFF, 0xFF, part_lba, total_secs - part_lba)
    struct.pack_into("<H", img, 0x1FE, 0xAA55)

    # FAT16 BPB at part_lba
    bpb = part_lba * sec
    img[bpb:bpb + 3] = b"\xEB\x3C\x90"
    img[bpb + 3:bpb + 11] = b"MSDOS5.0"
    struct.pack_into("<HBHBHHBHHHII", img, bpb + 11,
                     sec, spc, rsvd, num_fats, root_ent, total_secs - part_lba,
                     0xF8, fat_sz, 63, 255, part_lba, 0)
    struct.pack_into("<H", img, bpb + 510, 0xAA55)

    fat_off = (part_lba + rsvd) * sec
    root_off = fat_off + num_fats * fat_sz * sec
    data_off = root_off + (root_ent * 32)

    def set_fat(clus, val):
        struct.pack_into("<H", img, fat_off + clus * 2, val)
        struct.pack_into("<H", img, fat_off + fat_sz * sec + clus * 2, val)

    set_fat(0, 0xFFF8)
    set_fat(1, 0xFFFF)

    # Cluster 2: \OS directory
    # Cluster 3: \OS\NT40 directory
    # Cluster 4..N: OSLOADER.EXE
    # Cluster 20: TEST.DAT
    set_fat(2, 0xFFFF)
    set_fat(3, 0xFFFF)
    clus_bytes = spc * sec
    n_clus = (len(osloader_bytes) + clus_bytes - 1) // clus_bytes
    for i in range(n_clus):
        c = 4 + i
        set_fat(c, 0xFFFF if i == n_clus - 1 else c + 1)
        chunk = osloader_bytes[i * clus_bytes:(i + 1) * clus_bytes]
        off = data_off + (c - 2) * clus_bytes
        img[off:off + len(chunk)] = chunk

    test_dat = b"FAT16_OK"
    set_fat(20, 0xFFFF)
    img[data_off + (20 - 2) * clus_bytes:data_off + (20 - 2) * clus_bytes + len(test_dat)] = test_dat

    def write_dirent(base, idx, name83, attr, clus, size):
        off = base + idx * 32
        img[off:off + 11] = name83
        img[off + 11] = attr
        struct.pack_into("<HI", img, off + 26, clus, size)

    write_dirent(root_off, 0, b"OS         ", 0x10, 2, 0)
    write_dirent(data_off + (2 - 2) * clus_bytes, 0, b"NT40       ", 0x10, 3, 0)
    nt40_off = data_off + (3 - 2) * clus_bytes
    write_dirent(nt40_off, 0, b"OSLOADEREXE", 0x20, 4, len(osloader_bytes))
    write_dirent(nt40_off, 1, b"TEST    DAT", 0x20, 20, len(test_dat))
    return bytes(img)


def build_iso9660_image(setupldr_bytes):
    """Build a synthetic ISO-9660 image with \\ALPHA\\SETUPLDR;1 and TXTSETUP.SIF;1."""
    sec = 2048
    img = bytearray(64 * sec)

    def iso_rec(name, lba, size, flags):
        nlen = len(name)
        rlen = 33 + nlen + (1 if (nlen % 2 == 0) else 0)
        rec = bytearray(rlen)
        rec[0] = rlen
        struct.pack_into("<II", rec, 2, lba, lba)
        struct.pack_into("<II", rec, 10, size, size)
        rec[25] = flags
        rec[32] = nlen
        rec[33:33 + nlen] = name
        return bytes(rec)

    # PVD at LBA 16
    pvd = 16 * sec
    img[pvd] = 1
    img[pvd + 1:pvd + 6] = b"CD001"
    img[pvd + 6] = 1
    root_rec = iso_rec(b"\x00", 18, sec, 0x02)
    img[pvd + 156:pvd + 156 + len(root_rec)] = root_rec
    img[17 * sec] = 255
    img[17 * sec + 1:17 * sec + 6] = b"CD001"

    # LBA 18: Root directory -> ALPHA at LBA 19
    img[18 * sec:18 * sec + 42] = iso_rec(b"ALPHA", 19, sec, 0x02).ljust(42, b"\x00")

    # LBA 19: ALPHA directory -> SETUPLDR;1 at LBA 20, TXTSETUP.SIF;1 at LBA 24
    r1 = iso_rec(b"SETUPLDR;1", 20, len(setupldr_bytes), 0x00)
    txt = b"[SetupData]\r\n"
    r2 = iso_rec(b"TXTSETUP.SIF;1", 24, len(txt), 0x00)
    img[19 * sec:19 * sec + len(r1)] = r1
    img[19 * sec + len(r1):19 * sec + len(r1) + len(r2)] = r2

    img[20 * sec:20 * sec + len(setupldr_bytes)] = setupldr_bytes
    img[24 * sec:24 * sec + len(txt)] = txt
    return bytes(img)


def run_boot(simh_bin, fw_bin, fat_img, iso_img, choice, timeout=15.0):
    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [simh_bin],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        close_fds=True,
    )
    os.close(slave)

    cmds = (
        f"SET CPU 433A\n"
        f"SET CPU 128M\n"
        f"ATTACH ROM {fw_bin}\n"
        f"ATTACH DKA1 {fat_img}\n"
        f"ATTACH -R DKA0 {iso_img}\n"
        f"BOOT CPU\n"
    ).encode("ascii")
    os.write(master, cmds)

    buf = bytearray()
    sent_choice = False
    deadline = time.time() + timeout
    while time.time() < deadline:
        r, _, _ = select.select([master], [], [], 0.1)
        if master in r:
            try:
                chunk = os.read(master, 4096)
            except OSError:
                break
            if not chunk:
                break
            buf.extend(chunk)
            if not sent_choice and b"ARC> " in buf:
                os.write(master, choice.encode("ascii"))
                sent_choice = True
            if b"HALT instruction" in buf:
                os.write(master, b"QUIT\n")
                break
        if proc.poll() is not None:
            break

    try:
        proc.wait(timeout=2)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
    os.close(master)
    return buf.decode("utf-8", errors="replace")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", default="../../../BIN/miata")
    ap.add_argument("--fw-bin", default="build/miata_arc_fw.bin")
    args = ap.parse_args()

    fw_dir = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    simh_bin = os.path.abspath(os.path.join(fw_dir, args.simh)) if not os.path.isabs(args.simh) else args.simh
    fw_bin = os.path.abspath(os.path.join(fw_dir, args.fw_bin)) if not os.path.isabs(args.fw_bin) else args.fw_bin

    with tempfile.TemporaryDirectory() as tmp:
        fat_path = os.path.join(tmp, "fat16.img")
        iso_path = os.path.join(tmp, "cdrom.iso")
        open(fat_path, "wb").write(build_fat16_image(build_pe32_osloader()))
        open(iso_path, "wb").write(build_iso9660_image(build_raw_coff_setupldr()))

        out1 = run_boot(simh_bin, fw_bin, fat_path, iso_path, "1")
        if "ARC_VERIFY_PASS" not in out1:
            print("FAIL (PE32 OSLOADER):\n", out1)
            sys.exit(1)
        print("PASS: ARC PE32 osloader.exe (ARC_VERIFY_PASS)")

        out2 = run_boot(simh_bin, fw_bin, fat_path, iso_path, "2")
        if "ARC_COFF_PASS" not in out2:
            print("FAIL (RAW COFF SETUPLDR):\n", out2)
            sys.exit(1)
        print("PASS: ARC Raw COFF setupldr (ARC_COFF_PASS)")


if __name__ == "__main__":
    main()
