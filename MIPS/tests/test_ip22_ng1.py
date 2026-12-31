#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Headless regression test for SGI Indy (ip22) Newport (NG1) REX3 fast-clear RGB.

Verifies HT-017: IRIX 6.5 Xsgi loads 0x00BBGGRR directly into REX3 COLORVRAM
for FASTCLEAR + RGBMODE fills (Motif gray 0xC0C0C0, scrollbar thumb 0x999999,
and asymmetric BGR 0x00112233 -> RGB(0x33, 0x22, 0x11)).
"""

import os
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE_EXT = ".exe" if os.name == "nt" else ""
IP22_BIN = os.path.join(REPO_ROOT, "BIN", f"ip22{EXE_EXT}")

# MIPS-III encoders
def I(op, rs, rt, imm):
    return ((op & 0x3F) << 26) | ((rs & 0x1F) << 21) | ((rt & 0x1F) << 16) | (imm & 0xFFFF)

def LUI(rt, imm):       return I(0x0F, 0, rt, imm)
def ORI(rt, rs, imm):   return I(0x0D, rs, rt, imm)
def SW(rt, off, rs):    return I(0x2B, rs, rt, off)
NOP  = 0x00000000
HALT = 0x03FFFFCD  # BREAK 0xFFFFF -> STOP_HALT

# REX3 register offsets from NG1 base (kseg1 VA 0xBF0F0000)
REX3_DRAWMODE1 = 0x0000
REX3_DRAWMODE0 = 0x0004
REX3_COLORVRAM = 0x001C
REX3_XYSTARTI  = 0x0150
REX3_XYENDI    = 0x0154
REX3_WRMASK    = 0x0220
REX3_XYWIN     = 0x1324
REX3_CLIPMODE  = 0x1328
REX3_GO        = 0x0800

DM1_FASTCLEAR_RGB24 = (1 << 17) | (1 << 15) | 0x18 | 0x01  # FASTCLEAR|RGBMODE|DD24|PLANES=1
DM0_DRAW_BLOCK      = 0x06                                  # DRAW | BLOCK


def load_imm32(reg, val):
    hi = (val >> 16) & 0xFFFF
    lo = val & 0xFFFF
    out = [LUI(reg, hi)]
    if lo:
        out.append(ORI(reg, reg, lo))
    return out


def xy(x, y):
    return ((x & 0xFFFF) << 16) | (y & 0xFFFF)


def build_program():
    # t0 = 0xBF0F0000 (NG1 REX3 base in kseg1)
    code = [LUI(8, 0xBF0F)]
    # XYWIN = 0x10081000, CLIPMODE = 0, WRMASK = 0x00FFFFFF
    for reg_off, val in [
        (REX3_XYWIN, 0x10081000),
        (REX3_CLIPMODE, 0),
        (REX3_WRMASK, 0x00FFFFFF),
        (REX3_DRAWMODE1, DM1_FASTCLEAR_RGB24),
        (REX3_DRAWMODE0, DM0_DRAW_BLOCK),
    ]:
        code += load_imm32(9, val)
        code.append(SW(9, reg_off, 8))

    # Draw 3 16x16 rectangles using COLORVRAM fast-clear RGB fills
    rects = [
        (0x00C0C0C0, 0,  0, 15, 15),  # Motif gray menu bar (was olive 0x242109)
        (0x00999999, 16, 0, 31, 15),  # Scrollbar thumb gray (was orange 0xCC6633)
        (0x00112233, 32, 0, 47, 15),  # Asymmetric 0x00BBGGRR -> RGB(0x33, 0x22, 0x11)
    ]
    for cvram, x0, y0, x1, y1 in rects:
        code += load_imm32(9, cvram)
        code.append(SW(9, REX3_COLORVRAM, 8))
        code += load_imm32(9, xy(x0, y0))
        code.append(SW(9, REX3_XYSTARTI, 8))
        code += load_imm32(9, xy(x1, y1))
        code.append(SW(9, REX3_XYENDI | REX3_GO, 8))

    code += [NOP, HALT, NOP]
    return code


def read_ppm(path):
    with open(path, "rb") as f:
        magic = f.readline().strip()
        assert magic == b"P6", f"unexpected PPM magic: {magic!r}"
        dims = f.readline().strip().split()
        w, h = int(dims[0]), int(dims[1])
        maxv = f.readline().strip()
        assert maxv == b"255", f"unexpected PPM maxval: {maxv!r}"
        data = f.read()
    assert len(data) == w * h * 3, f"truncated PPM: {len(data)}"
    return w, h, data


def pixel(data, w, x, y):
    i = (y * w + x) * 3
    return (data[i], data[i + 1], data[i + 2])


def main():
    if not os.path.exists(IP22_BIN):
        print(f"SKIP: missing {IP22_BIN}")
        return 0

    code = build_program()
    with tempfile.TemporaryDirectory() as td:
        ppm_name = "ng1_test.ppm"
        ppm_path = os.path.join(td, ppm_name)
        ini_path = os.path.join(td, "ng1_test.ini")
        lines = [
            "SET CPU INDY-R4400",
            "SET CPU 64M",
            "SET CPU NOIDLE",
            "SET NG1 ENABLE",
            "SET NG1 24BIT",
            "SET NG1 HEADLESS",
        ]
        addr = 0x08001000
        for insn in code:
            lines.append(f"DEPOSIT {addr:X} {insn:08X}")
            addr += 4
        lines.append("DEPOSIT STATUS 0")
        lines.append("DEPOSIT PC FFFFFFFF88001000")
        lines.append("GO")
        lines.append("EXAMINE PC")
        lines.append("EXAMINE NG1 DRAW_OPS")
        lines.append("EXAMINE NG1 PIXELS")
        # Pass bare filename (SIMH uppercases unquoted SET NG1 SNAPSHOT=... args,
        # which breaks mixed-case parent paths on case-sensitive Linux filesystems).
        lines.append(f"SET NG1 SNAPSHOT={ppm_name}")
        lines.append("QUIT")
        with open(ini_path, "w") as f:
            f.write("\n".join(lines) + "\n")

        res = subprocess.run(
            [IP22_BIN, ini_path],
            cwd=td,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=30,
        )
        # SIMH may uppercase unquoted SNAPSHOT filenames
        actual_ppm = ppm_path
        if not os.path.exists(actual_ppm):
            upper = os.path.join(td, ppm_name.upper())
            if os.path.exists(upper):
                actual_ppm = upper
        if not os.path.exists(actual_ppm):
            print(f"FAIL: snapshot not written (rc={res.returncode}):\n{res.stdout}")
            return 1

        w, h, data = read_ppm(actual_ppm)
        checks = [
            ("Motif gray menu bar",  4, 4, (0xC0, 0xC0, 0xC0)),
            ("Scrollbar thumb gray", 20, 4, (0x99, 0x99, 0x99)),
            ("BGR 0x00112233",       36, 4, (0x33, 0x22, 0x11)),
        ]
        ok = True
        for name, x, y, exp in checks:
            got = pixel(data, w, x, y)
            if got != exp:
                print(f"FAIL [{name}] ({x},{y}): got RGB{got}, expected RGB{exp}")
                ok = False
            else:
                print(f"PASS [{name}] ({x},{y}): RGB{got}")
        if not ok:
            print(res.stdout)
        return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
