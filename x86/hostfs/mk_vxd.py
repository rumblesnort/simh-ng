#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# mk_vxd.py: Clean-room ELF32 -> Windows 95 Linear Executable (LE) VxD linker.
#
# Takes a 32-bit x86 relocatable ELF object (produced by `nasm -f elf32`)
# exporting symbol `HOSTFS_DDB` (a Windows 4.00 VxD_Desc_Block) and emits a
# minimal single-object flat 32-bit locked LE VxD suitable for Windows 95 VMM.
#
# References:
#   - [IBM-LX]  IBM OS/2 2.0/3.0 Linear Executable (LE/LX) Module Format Spec
#   - [WIN95-DDK] Windows 95 DDK VMM.INC (VxD_Desc_Block / LE VxD loader ABI)

import struct
import sys

# ELF32 constants
EM_386       = 3
SHT_PROGBITS = 1
SHT_SYMTAB   = 2
SHT_STRTAB   = 3
SHT_NOBITS   = 8
SHT_REL      = 9
SHF_ALLOC    = 0x2
R_386_32     = 1
R_386_PC32   = 2

# LE header constants ([IBM-LX])
LE_PAGE_SIZE   = 4096
LE_MFLAGS_VXD  = 0x00028000  # Virtual Device Driver (VDD / Win386 VxD)
LE_OBJ_FLAGS   = 0x00002047  # READ|WRITE|EXEC|PRELOAD|BIG32 (locked flat 32-bit)
LE_FIX_SRC32   = 0x07        # 32-bit offset source
LE_FIX_TGT32   = 0x10        # Internal target, 8-bit obj num, 32-bit target offset


def parse_elf32(data):
    if len(data) < 52:
        raise ValueError("Input too small to be an ELF32 header")
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError("Input must be 32-bit little-endian ELF")
    e_machine = struct.unpack_from("<H", data, 18)[0]
    if e_machine != EM_386:
        raise ValueError(f"Input ELF e_machine must be EM_386 (3), got {e_machine}")
    e_shoff = struct.unpack_from("<I", data, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 46)
    if e_shnum == 0 or e_shentsize < 40:
        raise ValueError("Invalid ELF32 section header table")
    if e_shoff + e_shnum * e_shentsize > len(data):
        raise ValueError("ELF32 section header table extends past EOF")
    if e_shstrndx >= e_shnum:
        raise ValueError(f"ELF32 e_shstrndx ({e_shstrndx}) out of range (e_shnum={e_shnum})")

    shdrs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        fields = struct.unpack_from("<IIIIIIIIII", data, off)
        shdr = {
            "idx": i,
            "name_off": fields[0],
            "type": fields[1],
            "flags": fields[2],
            "addr": fields[3],
            "offset": fields[4],
            "size": fields[5],
            "link": fields[6],
            "info": fields[7],
            "addralign": max(fields[8], 1),
            "entsize": fields[9],
        }
        if shdr["type"] != SHT_NOBITS and shdr["offset"] + shdr["size"] > len(data):
            raise ValueError(f"ELF32 section {i} extends past EOF")
        shdrs.append(shdr)

    shstr_sec = shdrs[e_shstrndx]
    shstr_off = shstr_sec["offset"]
    shstr_size = shstr_sec["size"]

    def get_str(tab_off, tab_size, pos):
        if pos >= tab_size:
            raise ValueError(f"ELF32 string offset {pos} out of range ({tab_size})")
        limit = tab_off + tab_size
        end = data.find(b"\x00", tab_off + pos, limit)
        if end < 0:
            raise ValueError("Unterminated string in ELF32 string table")
        return data[tab_off + pos:end].decode("ascii", "replace")

    for s in shdrs:
        s["name"] = get_str(shstr_off, shstr_size, s["name_off"])

    # Layout all SHF_ALLOC sections sequentially into Object 1
    sec_base = {}
    image = bytearray()
    for s in shdrs:
        if not (s["flags"] & SHF_ALLOC):
            continue
        align = s["addralign"]
        if len(image) % align:
            image.extend(b"\x00" * (align - (len(image) % align)))
        sec_base[s["idx"]] = len(image)
        if s["type"] == SHT_NOBITS:
            image.extend(b"\x00" * s["size"])
        else:
            image.extend(data[s["offset"]:s["offset"] + s["size"]])

    # Parse symbol table
    syms = []
    sym_by_name = {}
    for s in shdrs:
        if s["type"] == SHT_SYMTAB:
            if s["link"] >= e_shnum:
                raise ValueError(f"ELF32 symtab link ({s['link']}) out of range")
            str_sec = shdrs[s["link"]]
            str_off = str_sec["offset"]
            str_size = str_sec["size"]
            count = s["size"] // 16
            for i in range(count):
                st_name, st_val, st_size, st_info, st_other, st_shndx = \
                    struct.unpack_from("<IIIBBH", data, s["offset"] + i * 16)
                name = get_str(str_off, str_size, st_name) if st_name else ""
                syms.append({
                    "name": name,
                    "val": st_val,
                    "shndx": st_shndx,
                    "bind": st_info >> 4,
                    "type": st_info & 0xF,
                })
                if name and st_shndx in sec_base:
                    sym_by_name[name] = sec_base[st_shndx] + st_val

    # Resolve relocations and collect internal 32-bit LE fixups
    fixups = []  # list of (src_offset_in_obj1, target_offset_in_obj1)
    for s in shdrs:
        if s["type"] != SHT_REL:
            continue
        tgt_sec = s["info"]
        if tgt_sec not in sec_base:
            continue
        base = sec_base[tgt_sec]
        count = s["size"] // 8
        for i in range(count):
            r_off, r_info = struct.unpack_from("<II", data, s["offset"] + i * 8)
            r_type = r_info & 0xFF
            r_sym  = r_info >> 8
            if r_sym >= len(syms):
                raise ValueError(f"ELF32 relocation symbol index {r_sym} out of range")
            sym = syms[r_sym]
            if sym["shndx"] not in sec_base:
                raise ValueError(f"Unresolved external symbol: {sym['name']}")
            sym_addr = sec_base[sym["shndx"]] + sym["val"]
            loc = base + r_off
            if loc + 4 > len(image):
                raise ValueError(f"ELF32 relocation offset 0x{loc:x} out of image bounds ({len(image)})")
            addend = struct.unpack_from("<i", image, loc)[0]
            if r_type == R_386_32:
                target = (sym_addr + addend) & 0xFFFFFFFF
                struct.pack_into("<I", image, loc, target)
                fixups.append((loc, target))
            elif r_type == R_386_PC32:
                rel = (sym_addr + addend - loc) & 0xFFFFFFFF
                struct.pack_into("<I", image, loc, rel)
            else:
                raise ValueError(f"Unsupported ELF32 reloc type {r_type}")

    return bytes(image), sym_by_name, fixups


def build_le_vxd(mod_name, ddb_symbol, image, sym_by_name, fixups):
    if ddb_symbol not in sym_by_name:
        raise ValueError(f"Exported DDB symbol '{ddb_symbol}' not found")
    if len(image) == 0:
        raise ValueError("Empty VxD image")
    ddb_off = sym_by_name[ddb_symbol]
    if ddb_off < 0 or ddb_off >= len(image):
        raise ValueError(f"DDB offset 0x{ddb_off:x} out of range for image size {len(image)}")
    for src_off, _tgt_off in fixups:
        if src_off < 0 or src_off + 4 > len(image):
            raise ValueError(f"Fixup source offset 0x{src_off:x} out of range for image size {len(image)}")

    num_pages = (len(image) + LE_PAGE_SIZE - 1) // LE_PAGE_SIZE
    last_page_size = len(image) - (num_pages - 1) * LE_PAGE_SIZE

    # Build tables relative to LE header (which sits at file offset 0x40)
    le_hdr_size = 0xC4

    # 1. Object Table (1 entry = 24 bytes)
    obj_table = struct.pack(
        "<IIIIII",
        len(image),       # o32_size (virtual size)
        0,                # o32_base (reloc base)
        LE_OBJ_FLAGS,     # o32_flags
        1,                # o32_pagemap (1-based index into Object Page Table)
        num_pages,        # o32_mapsize (number of pages)
        0,                # o32_reserved
    )

    # 2. Object Page Table (4 bytes per page: 3-byte big-endian 1-based page# + 1-byte flags)
    obj_pagemap = bytearray()
    for p in range(1, num_pages + 1):
        obj_pagemap.extend(struct.pack(">HB", p >> 8, p & 0xFF))
        obj_pagemap.append(0x00)  # legal/valid page

    # 3. Resource Table (empty)
    rsrctab = b""

    # 4. Resident Name Table: module name (ordinal 0) + DDB export (ordinal 1) + terminator 0
    mbytes = mod_name.upper().encode("ascii")
    dbytes = ddb_symbol.upper().encode("ascii")
    restab = (
        bytes([len(mbytes)]) + mbytes + struct.pack("<H", 0)
        + bytes([len(dbytes)]) + dbytes + struct.pack("<H", 1)
        + b"\x00"
    )

    # 5. Entry Table: 1 bundle of type 3 (32-bit entry) for ordinal 1 -> DDB
    # Bundle header: count=1, type=3, obj=1 (u16); entry: flags=1 (exported), off=ddb_off (u32)
    enttab = struct.pack("<BBHBI", 1, 3, 1, 0x01, ddb_off) + b"\x00"

    # 6. Fixup Page Table & Fixup Record Table
    per_page = [[] for _ in range(num_pages)]
    for src_off, tgt_off in sorted(fixups):
        p_idx = src_off // LE_PAGE_SIZE
        p_off = src_off % LE_PAGE_SIZE
        per_page[p_idx].append((p_off, tgt_off))
        # Handle fixup crossing a 4KB page boundary (rare, emit negative offset on next page)
        if p_off + 4 > LE_PAGE_SIZE and p_idx + 1 < num_pages:
            per_page[p_idx + 1].append((p_off - LE_PAGE_SIZE, tgt_off))

    fpagetab = bytearray()
    frectab = bytearray()
    for p_idx in range(num_pages):
        fpagetab.extend(struct.pack("<I", len(frectab)))
        for p_off, tgt_off in per_page[p_idx]:
            # SRC=0x07 (32-bit offset), FLAGS=0x10 (internal, 32-bit target offset)
            # SRCOFF (s16), OBJNUM (u8=1), TGTOFF (u32)
            frectab.extend(struct.pack("<BBhBI", LE_FIX_SRC32, LE_FIX_TGT32, p_off, 1, tgt_off))
    fpagetab.extend(struct.pack("<I", len(frectab)))

    # 7. Import Module Table (empty) & Import Procedure Table (1 zero byte)
    impmod = b""
    impproc = b"\x00"

    # Compute LE-relative offsets
    off_objtab   = le_hdr_size
    off_objmap   = off_objtab + len(obj_table)
    off_rsrctab  = off_objmap + len(obj_pagemap)
    off_restab   = off_rsrctab + len(rsrctab)
    off_enttab   = off_restab + len(restab)
    off_fpagetab = off_enttab + len(enttab)
    off_frectab  = off_fpagetab + len(fpagetab)
    off_impmod   = off_frectab + len(frectab)
    off_impproc  = off_impmod + len(impmod)
    end_le_tabs  = off_impproc + len(impproc)

    ldr_size   = off_fpagetab - off_objtab
    fixup_size = end_le_tabs - off_fpagetab

    mz_size = 0x40
    # Align data pages to 512 bytes for clean loader compatibility
    datapage_abs = ((mz_size + end_le_tabs) + 511) & ~511

    # DOS MZ stub header (64 bytes)
    mz = bytearray(mz_size)
    mz[0:2] = b"MZ"
    struct.pack_into("<H", mz, 0x02, mz_size)  # e_cblp
    struct.pack_into("<H", mz, 0x04, 1)        # e_cp
    struct.pack_into("<H", mz, 0x08, 4)        # e_cparhdr
    struct.pack_into("<H", mz, 0x18, 0x40)     # e_lfarlc (>= 0x40 marks NE/LE/PE)
    struct.pack_into("<I", mz, 0x3C, mz_size)  # e_lfanew -> LE header

    # LE Header (0xC4 bytes)
    le = bytearray(le_hdr_size)
    le[0:2] = b"LE"
    struct.pack_into("<BB", le, 0x02, 0, 0)              # byte/word order = little-endian
    struct.pack_into("<I",  le, 0x04, 0)                 # format level
    struct.pack_into("<HH", le, 0x08, 2, 4)              # CPU=i386, OS=Win386 (4)
    struct.pack_into("<I",  le, 0x0C, 0)                 # module version
    struct.pack_into("<I",  le, 0x10, LE_MFLAGS_VXD)     # e32_mflags
    struct.pack_into("<I",  le, 0x14, num_pages)         # e32_mpages
    struct.pack_into("<I",  le, 0x28, LE_PAGE_SIZE)      # e32_pagesize
    struct.pack_into("<I",  le, 0x2C, last_page_size)    # e32_lastpagesize
    struct.pack_into("<I",  le, 0x30, fixup_size)        # e32_fixupsize
    struct.pack_into("<I",  le, 0x38, ldr_size)          # e32_ldrsize
    struct.pack_into("<II", le, 0x40, off_objtab, 1)     # e32_objtab, e32_objcnt
    struct.pack_into("<I",  le, 0x48, off_objmap)        # e32_objmap
    struct.pack_into("<II", le, 0x50, off_rsrctab, 0)    # e32_rsrctab, e32_rsrccnt
    struct.pack_into("<I",  le, 0x58, off_restab)        # e32_restab
    struct.pack_into("<I",  le, 0x5C, off_enttab)        # e32_enttab
    struct.pack_into("<I",  le, 0x68, off_fpagetab)      # e32_fpagetab
    struct.pack_into("<I",  le, 0x6C, off_frectab)       # e32_frectab
    struct.pack_into("<II", le, 0x70, off_impmod, 0)     # e32_impmod, e32_impmodcnt
    struct.pack_into("<I",  le, 0x78, off_impproc)       # e32_impproc
    struct.pack_into("<I",  le, 0x80, datapage_abs)      # e32_datapage (absolute file offset)
    struct.pack_into("<HH", le, 0xC0, 0x0000, 0x0400)    # e32_devid=0, e32_ddkver=0x0400 (Win95)

    out = bytearray()
    out.extend(mz)
    out.extend(le)
    out.extend(obj_table)
    out.extend(obj_pagemap)
    out.extend(rsrctab)
    out.extend(restab)
    out.extend(enttab)
    out.extend(fpagetab)
    out.extend(frectab)
    out.extend(impmod)
    out.extend(impproc)
    assert len(out) <= datapage_abs
    out.extend(b"\x00" * (datapage_abs - len(out)))
    out.extend(image)
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <input.o> <output.vxd>", file=sys.stderr)
        sys.exit(2)
    try:
        with open(sys.argv[1], "rb") as f:
            obj_data = f.read()
        image, syms, fixups = parse_elf32(obj_data)
        vxd = build_le_vxd("HOSTFS", "HOSTFS_DDB", image, syms, fixups)
        with open(sys.argv[2], "wb") as f:
            f.write(vxd)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
    print(f"Built {sys.argv[2]} ({len(vxd)} bytes; image={len(image)}B, "
          f"DDB=0x{syms['HOSTFS_DDB']:x}, fixups={len(fixups)})")


if __name__ == "__main__":
    main()
