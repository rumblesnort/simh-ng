#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# mk_sys.py: Clean-room ELF32 -> Windows NT/2000/XP PE32 kernel driver (.sys) linker.
#
# Takes a 32-bit x86 relocatable ELF object (produced by `nasm -f elf32`)
# exporting symbol `DriverEntry` and referencing `imp_<Name>` externals
# imported from `ntoskrnl.exe`, and emits a minimal relocatable PE32
# IMAGE_SUBSYSTEM_NATIVE driver with a valid PE checksum.
#
# References:
#   - [PECOFF] Microsoft Portable Executable and Common Object File Format Spec
#   - [NT-IO]  Windows NT/2000 Native Driver Loading & I/O Manager ABI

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

# PE32 constants ([PECOFF])
FILE_ALIGN          = 0x200
SECT_ALIGN          = 0x1000
IMAGE_BASE          = 0x00010000
IMAGE_SUBSYSTEM_NAT = 1      # IMAGE_SUBSYSTEM_NATIVE
IMAGE_SCN_CODE      = 0x60000020  # CNT_CODE | MEM_EXECUTE | MEM_READ
IMAGE_SCN_DATA      = 0xC0000040  # CNT_INITIALIZED_DATA | MEM_READ | MEM_WRITE
IMAGE_SCN_RWE       = 0xE0000060  # CNT_CODE | CNT_INITIALIZED_DATA | MEM_R/W/X
IMAGE_SCN_IDATA     = 0xC0000040
IMAGE_SCN_RELOC     = 0x42000040  # CNT_INITIALIZED_DATA | MEM_DISCARDABLE | MEM_READ
IMAGE_REL_HIGHLOW   = 3


def align_up(val, align):
    return (val + align - 1) & ~(align - 1)


def pe_checksum(data, checksum_off):
    """Compute standard PE32 16-bit folded checksum + file length."""
    buf = bytearray(data)
    struct.pack_into("<I", buf, checksum_off, 0)
    if len(buf) & 1:
        buf.append(0)
    total = 0
    for i in range(0, len(buf), 2):
        total += buf[i] | (buf[i + 1] << 8)
        total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return (total + len(data)) & 0xFFFFFFFF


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

    def get_str(tab_off, tab_size, pos):
        if pos >= tab_size:
            raise ValueError(f"ELF32 string offset {pos} out of range ({tab_size})")
        limit = tab_off + tab_size
        end = data.find(b"\x00", tab_off + pos, limit)
        if end < 0:
            raise ValueError("Unterminated string in ELF32 string table")
        return data[tab_off + pos:end].decode("ascii", "replace")

    shstr_sec = shdrs[e_shstrndx]
    for s in shdrs:
        s["name"] = get_str(shstr_sec["offset"], shstr_sec["size"], s["name_off"])

    # Layout all SHF_ALLOC sections into a single flat RWE .text image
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

    syms = []
    sym_by_name = {}
    for s in shdrs:
        if s["type"] == SHT_SYMTAB:
            if s["link"] >= e_shnum:
                raise ValueError(f"ELF32 symtab link ({s['link']}) out of range")
            str_sec = shdrs[s["link"]]
            count = s["size"] // 16
            for i in range(count):
                st_name, st_val, st_size, st_info, st_other, st_shndx = \
                    struct.unpack_from("<IIIBBH", data, s["offset"] + i * 16)
                name = get_str(str_sec["offset"], str_sec["size"], st_name) if st_name else ""
                sym = {"name": name, "value": st_val, "shndx": st_shndx, "info": st_info}
                syms.append(sym)
                if name:
                    sym_by_name[name] = sym

    if "DriverEntry" not in sym_by_name:
        raise ValueError("Missing exported symbol 'DriverEntry'")
    de = sym_by_name["DriverEntry"]
    if de["shndx"] not in sec_base:
        raise ValueError("'DriverEntry' is not in an allocated section")
    entry_off = sec_base[de["shndx"]] + de["value"]
    if entry_off >= len(image):
        raise ValueError("'DriverEntry' offset past end of image")

    # Gather relocations and imported symbols (imp_<Name>)
    rels = []
    imports = []
    imp_index = {}
    for s in shdrs:
        if s["type"] == SHT_REL:
            target_idx = s["info"]
            if target_idx not in sec_base:
                continue
            count = s["size"] // 8
            for i in range(count):
                r_off, r_info = struct.unpack_from("<II", data, s["offset"] + i * 8)
                r_sym = r_info >> 8
                r_type = r_info & 0xFF
                if r_sym >= len(syms):
                    raise ValueError(f"Relocation symbol index {r_sym} out of range")
                sym = syms[r_sym]
                patch_off = sec_base[target_idx] + r_off
                if patch_off + 4 > len(image):
                    raise ValueError(f"Relocation at 0x{patch_off:x} extends past image")
                if sym["shndx"] == 0:
                    if not sym["name"].startswith("imp_"):
                        raise ValueError(f"Undefined external symbol '{sym['name']}' (expected imp_<Name>)")
                    imp_name = sym["name"][4:]
                    if imp_name not in imp_index:
                        imp_index[imp_name] = len(imports)
                        imports.append(imp_name)
                rels.append((patch_off, sym, r_type))

    return image, entry_off, sec_base, rels, imports


def build_idata(imports, idata_rva):
    """Build .idata containing 1 IMAGE_IMPORT_DESCRIPTOR (ntoskrnl.exe) + ILT + IAT + names."""
    # Layout:
    #   0x00: 2 x IMAGE_IMPORT_DESCRIPTOR (2 * 20 = 40 bytes; second is null terminator)
    #   0x28: ILT ((N+1) * 4 bytes)
    #   ... : IAT ((N+1) * 4 bytes)
    #   ... : DLL name "ntoskrnl.exe\0" (padded to 2)
    #   ... : IMAGE_IMPORT_BY_NAME entries (2-byte hint + ascii + NUL, padded to 2)
    n = len(imports)
    desc_sz = 40
    ilt_off = desc_sz
    iat_off = ilt_off + (n + 1) * 4
    str_off = iat_off + (n + 1) * 4

    buf = bytearray(str_off)
    dll_name_off = len(buf)
    buf.extend(b"ntoskrnl.exe\x00")
    if len(buf) & 1:
        buf.append(0)

    iat_rvas = {}
    for i, name in enumerate(imports):
        ibn_off = len(buf)
        buf.extend(struct.pack("<H", 0))
        buf.extend(name.encode("ascii") + b"\x00")
        if len(buf) & 1:
            buf.append(0)
        ibn_rva = idata_rva + ibn_off
        struct.pack_into("<I", buf, ilt_off + i * 4, ibn_rva)
        struct.pack_into("<I", buf, iat_off + i * 4, ibn_rva)
        iat_rvas[name] = idata_rva + iat_off + i * 4

    # IMAGE_IMPORT_DESCRIPTOR
    struct.pack_into("<IIIII", buf, 0,
                     idata_rva + ilt_off,       # OriginalFirstThunk
                     0,                         # TimeDateStamp
                     0,                         # ForwarderChain
                     idata_rva + dll_name_off,  # Name
                     idata_rva + iat_off)       # FirstThunk
    return buf, iat_rvas, iat_off, (n + 1) * 4


def build_reloc(reloc_rvas):
    """Build PE32 .reloc base relocation section grouped by 4 KB page."""
    pages = {}
    for rva in sorted(set(reloc_rvas)):
        pg = rva & ~0xFFF
        pages.setdefault(pg, []).append(rva & 0xFFF)
    out = bytearray()
    for pg in sorted(pages.keys()):
        entries = pages[pg]
        if len(entries) & 1:
            entries.append(None)  # pad to 4-byte alignment
        block_sz = 8 + len(entries) * 2
        out.extend(struct.pack("<II", pg, block_sz))
        for off in entries:
            if off is None:
                out.extend(struct.pack("<H", 0))
            else:
                out.extend(struct.pack("<H", (IMAGE_REL_HIGHLOW << 12) | off))
    return out


def build_pe_sys(elf_bytes):
    image, entry_off, sec_base, rels, imports = parse_elf32(elf_bytes)

    text_rva = SECT_ALIGN
    text_vsz = len(image)
    text_rsz = align_up(max(text_vsz, 1), FILE_ALIGN)

    idata_rva = align_up(text_rva + max(text_vsz, 1), SECT_ALIGN)
    idata_buf, iat_rvas, iat_off, iat_sz = build_idata(imports, idata_rva)
    idata_vsz = len(idata_buf)
    idata_rsz = align_up(max(idata_vsz, 1), FILE_ALIGN)

    # Apply ELF32 relocations against final IMAGE_BASE + RVAs
    abs_reloc_rvas = []
    for patch_off, sym, r_type in rels:
        addend = struct.unpack_from("<i", image, patch_off)[0]
        if sym["shndx"] == 0:
            imp_name = sym["name"][4:]
            target_rva = iat_rvas[imp_name]
            target_va = IMAGE_BASE + target_rva
        else:
            target_rva = text_rva + sec_base[sym["shndx"]] + sym["value"]
            target_va = IMAGE_BASE + target_rva

        if r_type == R_386_32:
            struct.pack_into("<I", image, patch_off, (target_va + addend) & 0xFFFFFFFF)
            abs_reloc_rvas.append(text_rva + patch_off)
        elif r_type == R_386_PC32:
            pc_va = IMAGE_BASE + text_rva + patch_off
            struct.pack_into("<i", image, patch_off, (target_va + addend) - pc_va)
        else:
            raise ValueError(f"Unsupported ELF32 relocation type {r_type}")

    reloc_rva = align_up(idata_rva + max(idata_vsz, 1), SECT_ALIGN)
    reloc_buf = build_reloc(abs_reloc_rvas)
    reloc_vsz = len(reloc_buf)
    reloc_rsz = align_up(max(reloc_vsz, 1), FILE_ALIGN)

    size_of_headers = 0x200
    size_of_image = align_up(reloc_rva + max(reloc_vsz, 1), SECT_ALIGN)

    text_foff = size_of_headers
    idata_foff = text_foff + text_rsz
    reloc_foff = idata_foff + idata_rsz
    total_file_sz = reloc_foff + reloc_rsz

    pe = bytearray(total_file_sz)

    # DOS header (e_lfanew = 0x80)
    pe[0:2] = b"MZ"
    struct.pack_into("<I", pe, 0x3C, 0x80)

    # PE signature + IMAGE_FILE_HEADER (24 bytes at 0x80)
    pe[0x80:0x84] = b"PE\x00\x00"
    struct.pack_into("<HHIIIHH", pe, 0x84,
                     0x014C,  # IMAGE_FILE_MACHINE_I386
                     3,       # NumberOfSections (.text, .idata, .reloc)
                     0,       # TimeDateStamp
                     0,       # PointerToSymbolTable
                     0,       # NumberOfSymbols
                     0xE0,    # SizeOfOptionalHeader (224 bytes for PE32)
                     0x0102)  # EXECUTABLE_IMAGE | 32BIT_MACHINE

    # IMAGE_OPTIONAL_HEADER32 (at 0x98, size 0xE0)
    opt = 0x98
    struct.pack_into("<HBBIIIII", pe, opt,
                     0x010B,             # Magic (PE32)
                     1, 0,               # Linker major/minor
                     text_rsz,           # SizeOfCode
                     idata_rsz + reloc_rsz,  # SizeOfInitializedData
                     0,                  # SizeOfUninitializedData
                     text_rva + entry_off,   # AddressOfEntryPoint
                     text_rva)           # BaseOfCode
    struct.pack_into("<IIIIHHHH", pe, opt + 24,
                     idata_rva,          # BaseOfData
                     IMAGE_BASE,         # ImageBase
                     SECT_ALIGN,         # SectionAlignment
                     FILE_ALIGN,         # FileAlignment
                     4, 0,               # OS version 4.0 (NT4/Win2K/XP/2003)
                     1, 0)               # Image version 1.0
    struct.pack_into("<HHIIIIHH", pe, opt + 48,
                     4, 0,               # Subsystem version 4.0
                     0,                  # Win32VersionValue
                     size_of_image,
                     size_of_headers,
                     0,                  # CheckSum (filled below)
                     IMAGE_SUBSYSTEM_NAT,
                     0)                  # DllCharacteristics
    struct.pack_into("<IIIIII", pe, opt + 72,
                     0x10000, 0x1000,    # SizeOfStackReserve / Commit
                     0x10000, 0x1000,    # SizeOfHeapReserve / Commit
                     0,                  # LoaderFlags
                     16)                 # NumberOfRvaAndSizes

    # Data directories (16 x 8 bytes starting at opt + 96 = 0xF8)
    dd = opt + 96
    # [1] Import table
    struct.pack_into("<II", pe, dd + 1 * 8, idata_rva, idata_vsz)
    # [5] Base relocation table
    if reloc_vsz:
        struct.pack_into("<II", pe, dd + 5 * 8, reloc_rva, reloc_vsz)
    # [12] IAT
    struct.pack_into("<II", pe, dd + 12 * 8, idata_rva + iat_off, iat_sz)

    # Section headers (3 x 40 bytes starting at opt + 0xE0 = 0x178)
    sh = opt + 0xE0
    def put_shdr(idx, name, vsz, rva, rsz, foff, chars):
        off = sh + idx * 40
        pe[off:off + 8] = name.encode("ascii").ljust(8, b"\x00")[:8]
        struct.pack_into("<IIIIIIHHI", pe, off + 8,
                         vsz, rva, rsz, foff, 0, 0, 0, 0, chars)

    put_shdr(0, ".text",  text_vsz,  text_rva,  text_rsz,  text_foff,  IMAGE_SCN_RWE)
    put_shdr(1, ".idata", idata_vsz, idata_rva, idata_rsz, idata_foff, IMAGE_SCN_IDATA)
    put_shdr(2, ".reloc", reloc_vsz, reloc_rva, reloc_rsz, reloc_foff, IMAGE_SCN_RELOC)

    # Copy section payloads
    pe[text_foff:text_foff + len(image)] = image
    pe[idata_foff:idata_foff + len(idata_buf)] = idata_buf
    pe[reloc_foff:reloc_foff + len(reloc_buf)] = reloc_buf

    # Compute and write PE checksum (opt + 64 = 0xD8)
    csum = pe_checksum(pe, opt + 64)
    struct.pack_into("<I", pe, opt + 64, csum)
    return bytes(pe)


def main():
    if len(sys.argv) != 3:
        print("usage: mk_sys.py <input.o> <output.sys>", file=sys.stderr)
        return 2
    try:
        with open(sys.argv[1], "rb") as f:
            elf_bytes = f.read()
        pe_bytes = build_pe_sys(elf_bytes)
        with open(sys.argv[2], "wb") as f:
            f.write(pe_bytes)
    except Exception as exc:
        print(f"mk_sys.py error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
