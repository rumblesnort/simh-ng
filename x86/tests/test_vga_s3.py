#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Fast bare-metal unit test for S3 Trio64V+ pattern Y coords, hi-res geometry,
fullscreen preservation, and clean-room VBE 2.0 widescreen mode table."""

import os
try:
    import pty
except ImportError:
    pty = None
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO_ROOT = os.path.dirname(ROOT)
SIM_BIN = os.path.join(REPO_ROOT, "BIN", "x86" + (".exe" if os.name == "nt" else ""))
VGA_C = os.path.join(ROOT, "x86_vga.c")
MENU_M = os.path.join(ROOT, "x86_macos_menu.m")
BIOS_ASM = os.path.join(ROOT, "BIOS", "bios.asm")
SVGA_ASM = os.path.join(ROOT, "BIOS", "isr", "int10_video_svga.asm")
BIOS_BIN = os.path.join(ROOT, "BIOS", "build", "bios_simh.bin")

C_HARNESS = r"""
#include <stdio.h>
#include <stdint.h>

typedef uint8_t  uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef int32_t  int32;

static struct {
    uint8  crtc[128];
    uint16 s3_clip_b;
    uint16 s3_advfunc;
} vga;

/* Must mirror s3_coord_y() in x86/x86_vga.c */
static inline int32 s3_coord_y(uint32 v)
{
    v &= 0x0FFFu;
    if (vga.s3_clip_b > 2047u)
        return (int32)v;
    return (v & 0x0800u) ? (int32)(v | 0xFFFFF000u) : (int32)v;
}

static uint32 decode_s3_w_h(uint32 raw_w, uint32 raw_h, uint8 cm, uint32 *out_w, uint32 *out_h)
{
    uint32 hd = (raw_w / 8u) - 1u;
    uint32 vd = raw_h - 1u;
    vga.crtc[0x01] = (uint8)(hd & 0xFFu);
    vga.crtc[0x5D] = (uint8)((hd & 0x100u) ? 0x02u : 0x00u);
    vga.crtc[0x12] = (uint8)(vd & 0xFFu);
    vga.crtc[0x07] = (uint8)(((vd & 0x100u) ? 0x02u : 0x00u) |
                             ((vd & 0x200u) ? 0x40u : 0x00u));
    vga.crtc[0x5E] = (uint8)((vd & 0x400u) ? 0x02u : 0x00u);
    vga.crtc[0x67] = (uint8)(cm << 4);

    uint32 rhd = (uint32)vga.crtc[1] | (((uint32)vga.crtc[0x5D] & 0x02u) << 7);
    uint32 rvd = (uint32)vga.crtc[0x12] |
                 (((uint32)vga.crtc[7] & 0x02u) << 7) |
                 (((uint32)vga.crtc[7] & 0x40u) << 3) |
                 (((uint32)vga.crtc[0x5E] & 0x02u) << 9);
    uint32 w = (rhd + 1u) * 8u;
    uint32 h = rvd + 1u;
    uint8  rcm = (vga.crtc[0x67] >> 4) & 0x0Fu;
    if (rcm == 0x02u || rcm == 0x04u ||
        ((rcm == 0x03u || rcm == 0x05u) &&
         ((w == 1280u && h == 480u) ||
          (w == 1600u && h == 600u) ||
          (w == 2048u && h == 768u) ||
          (w == 2304u && h == 864u) ||
          (w == 2560u && h == 720u) ||
          (w == 2560u && h == 1024u) ||
          (w == 3200u && h == 900u) ||
          (w == 3200u && h == 1200u) ||
          (w == 3840u && h == 1080u))))
        w >>= 1;
    *out_w = w;
    *out_h = h;
    return (w >= 320u && w <= 2560u && h >= 200u && h <= 1600u) ? 1u : 0u;
}

int main(void)
{
    int fail = 0;

    /* 1. Pattern Y coordinate check (HT-010: Win2K s3.sys Y=4080 with SCISSORS_B=4093) */
    vga.s3_clip_b = 4093u;
    if (s3_coord_y(0x0FF0u) != 4080) {
        fprintf(stderr, "FAIL: s3_coord_y(0x0FF0) with clip_b=4093 got %d\n", s3_coord_y(0x0FF0u));
        fail++;
    }
    vga.s3_clip_b = 767u;
    if (s3_coord_y(0x0FF0u) != -16) {
        fprintf(stderr, "FAIL: s3_coord_y(0x0FF0) with clip_b=767 got %d\n", s3_coord_y(0x0FF0u));
        fail++;
    }

    /* 2. S3 geometry check across standard, hi-res, and widescreen modes */
    struct { uint32 rw, rh, ew, eh; uint8 cm; } cases[] = {
        /* Win2K s3.sys doubled 16-bpp (cm=0x05) */
        { 1280u,  480u,  640u,  480u, 0x05u },
        { 1600u,  600u,  800u,  600u, 0x05u },
        { 2048u,  768u, 1024u,  768u, 0x05u },
        { 2304u,  864u, 1152u,  864u, 0x05u },
        { 2560u,  720u, 1280u,  720u, 0x05u },
        { 2560u, 1024u, 1280u, 1024u, 0x05u },
        { 3200u,  900u, 1600u,  900u, 0x05u },
        { 3200u, 1200u, 1600u, 1200u, 0x05u },
        { 3840u, 1080u, 1920u, 1080u, 0x05u },
        /* Win95C / VBE 1x 16-bpp (cm=0x05) and 32-bpp (cm=0x0D) */
        {  640u,  480u,  640u,  480u, 0x05u },
        {  800u,  600u,  800u,  600u, 0x05u },
        { 1024u,  768u, 1024u,  768u, 0x05u },
        { 1152u,  864u, 1152u,  864u, 0x05u },
        { 1280u, 1024u, 1280u, 1024u, 0x05u },
        { 1600u, 1200u, 1600u, 1200u, 0x0Du },
        { 1920u, 1080u, 1920u, 1080u, 0x0Du },
        /* MacBook Pro 16" Retina 16:10 / XDR modes */
        { 1440u,  900u, 1440u,  900u, 0x05u },
        { 1728u, 1117u, 1728u, 1117u, 0x05u },
        { 1920u, 1200u, 1920u, 1200u, 0x0Du },
        { 2056u, 1329u, 2056u, 1329u, 0x05u },
        { 2560u, 1600u, 2560u, 1600u, 0x05u },
        { 2560u, 1600u, 2560u, 1600u, 0x0Du },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint32 w = 0, h = 0;
        uint32 ok = decode_s3_w_h(cases[i].rw, cases[i].rh, cases[i].cm, &w, &h);
        if (!ok || w != cases[i].ew || h != cases[i].eh) {
            fprintf(stderr, "FAIL: mode %ux%u cm=%02X -> %ux%u (ok=%u), expected %ux%u\n",
                    cases[i].rw, cases[i].rh, cases[i].cm, w, h, ok, cases[i].ew, cases[i].eh);
            fail++;
        }
    }
    /* 3. 16 MB VRAM fit check for 2560x1600x32 and 1728x1117x16 */
    if ((uint64_t)2560u * 1600u * 4u > (16u * 1024u * 1024u) ||
        (uint64_t)1728u * 1117u * 2u > (16u * 1024u * 1024u)) {
        fprintf(stderr, "FAIL: Retina VBE VRAM size exceeds 16 MB\n");
        fail++;
    }
    if (!fail)
        printf("PASS: C S3 coord_y + %zu geometry cases\n", sizeof(cases) / sizeof(cases[0]));
    return fail ? 1 : 0;
}
"""


def _build_vbe_lfb_prog(w, h, bpp, tl_pix, br_pix):
    """Assemble tiny 16-bit real-mode code at 0x7C00 that sets VBE Dispi
    w x h x bpp, writes tl_pix at (0,0) and br_pix at (w-1,h-1) via banked
    0xA0000, and halts."""
    bpp_bytes = (bpp + 7) // 8
    stride = w * bpp_bytes
    br_off = (h - 1) * stride + (w - 1) * bpp_bytes
    br_bank = br_off >> 16
    br_win = br_off & 0xFFFF

    code = bytearray()

    def out_dispi(idx, val):
        code.extend(b"\xBA\xCE\x01")            # mov dx, 0x01CE
        code.extend(b"\xB8" + struct.pack("<H", idx))
        code.extend(b"\xEF")                    # out dx, ax
        code.extend(b"\x42")                    # inc dx (0x01CF)
        code.extend(b"\xB8" + struct.pack("<H", val))
        code.extend(b"\xEF")                    # out dx, ax

    out_dispi(4, 0x0000)                        # disable
    out_dispi(1, w)                             # xres
    out_dispi(2, h)                             # yres
    out_dispi(3, bpp)                           # bpp
    out_dispi(5, 0)                             # bank 0
    out_dispi(4, 0x0041)                        # ENABLE | LFB (clears VRAM)

    code.extend(b"\xB8\x00\xA0\x8E\xC0")        # mov ax, 0xA000; mov es, ax
    # Write top-left pixel at es:[0]
    code.extend(b"\xBF\x00\x00")                # mov di, 0
    if bpp == 16:
        code.extend(b"\xB8" + struct.pack("<H", tl_pix & 0xFFFF))
        code.extend(b"\x26\x89\x05")            # mov [es:di], ax
    else:
        code.extend(b"\xB8" + struct.pack("<H", tl_pix & 0xFFFF))
        code.extend(b"\x26\x89\x05")            # mov [es:di], ax
        code.extend(b"\xB8" + struct.pack("<H", (tl_pix >> 16) & 0xFFFF))
        code.extend(b"\x26\x89\x45\x02")        # mov [es:di+2], ax

    # Switch bank to bottom-right pixel and write it
    out_dispi(5, br_bank)
    code.extend(b"\xBF" + struct.pack("<H", br_win))
    if bpp == 16:
        code.extend(b"\xB8" + struct.pack("<H", br_pix & 0xFFFF))
        code.extend(b"\x26\x89\x05")            # mov [es:di], ax
    else:
        code.extend(b"\xB8" + struct.pack("<H", br_pix & 0xFFFF))
        code.extend(b"\x26\x89\x05")            # mov [es:di], ax
        code.extend(b"\xB8" + struct.pack("<H", (br_pix >> 16) & 0xFFFF))
        code.extend(b"\x26\x89\x45\x02")        # mov [es:di+2], ax

    code.extend(b"\xF4")                        # hlt
    return bytes(code)


def _run_live_vbe_lfb_test(w, h, bpp, tl_pix, tl_rgb, br_pix, br_rgb):
    """Run BIN/x86 bare-metal to verify SHOW VGA MODE and SET VGA SCREENSHOT=
    at w x h x bpp with corner-pixel validation and zero overflow."""
    if pty is None:
        print(f"SKIP: live {w}x{h}x{bpp} LFB test (POSIX pty unavailable on this OS)")
        return True
    if not os.path.exists(SIM_BIN):
        print(f"SKIP: live {w}x{h}x{bpp} LFB test (BIN/x86 not built)")
        return True

    scratch_base = os.path.join(os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas"), "x86")
    td_parent = scratch_base if (os.path.isdir(scratch_base) and os.access(scratch_base, os.W_OK)) else None

    code = _build_vbe_lfb_prog(w, h, bpp, tl_pix, br_pix)
    stride = w * ((bpp + 7) // 8)

    with tempfile.TemporaryDirectory(dir=td_parent, prefix="tmp_vga_s3_") as td:
        ppm_path = os.path.join(td, f"fb_{w}x{h}x{bpp}.ppm")
        ini_path = os.path.join(td, "run.ini")
        lines = [
            "SET CPU NOJIT",
            "SET VGA NOWINDOW",
            "DEP CS 0",
            "DEP EIP 7C00",
        ]
        for i, b in enumerate(code):
            lines.append(f"DEP {0x7C00 + i:X} {b:02X}")
        lines += [
            "GO",
            "SHOW VGA MODE",
            f"SET VGA SCREENSHOT={ppm_path}",
            "QUIT",
        ]
        with open(ini_path, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")

        master, slave = pty.openpty()
        proc = subprocess.Popen(
            [SIM_BIN, ini_path],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            start_new_session=True,
            close_fds=True,
        )
        os.close(slave)
        out = bytearray()
        deadline = time.monotonic() + 20.0
        try:
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    while True:
                        r, _, _ = select.select([master], [], [], 0.05)
                        if not r:
                            break
                        try:
                            chunk = os.read(master, 4096)
                            if not chunk:
                                break
                            out.extend(chunk)
                        except OSError:
                            break
                    break
                r, _, _ = select.select([master], [], [], 0.1)
                if r:
                    try:
                        chunk = os.read(master, 4096)
                        if chunk:
                            out.extend(chunk)
                    except OSError:
                        break
            else:
                os.killpg(proc.pid, signal.SIGKILL)
                print(f"FAIL: live {w}x{h}x{bpp} timed out", file=sys.stderr)
                return False
        finally:
            try:
                os.close(master)
            except OSError:
                pass
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except OSError:
                    pass
                proc.wait(timeout=3)

        text = out.decode("latin1", errors="replace")
        expect_mode = f"| {w}x{h} | {bpp} bpp | stride={stride} | VBE=ON"
        if expect_mode not in text:
            print(f"FAIL: live {w}x{h}x{bpp} missing {expect_mode!r}\n{text[-800:]}", file=sys.stderr)
            return False
        if not os.path.exists(ppm_path):
            print(f"FAIL: live {w}x{h}x{bpp} screenshot not written", file=sys.stderr)
            return False
        with open(ppm_path, "rb") as f:
            ppm = f.read()
        hdr = f"P6\n{w} {h}\n255\n".encode("ascii")
        if not ppm.startswith(hdr):
            print(f"FAIL: live {w}x{h}x{bpp} bad PPM header {ppm[:32]!r}", file=sys.stderr)
            return False
        pix = ppm[len(hdr):]
        expect_len = w * h * 3
        if len(pix) != expect_len:
            print(f"FAIL: live {w}x{h}x{bpp} PPM payload {len(pix)} != {expect_len}", file=sys.stderr)
            return False
        got_tl = tuple(pix[0:3])
        got_br = tuple(pix[-3:])
        if got_tl != tl_rgb or got_br != br_rgb:
            print(f"FAIL: live {w}x{h}x{bpp} corners got TL={got_tl} BR={got_br}, want TL={tl_rgb} BR={br_rgb}", file=sys.stderr)
            return False
        print(f"PASS: live BIN/x86 LFB render {w}x{h}x{bpp} (stride={stride}, TL={got_tl}, BR={got_br})")
        return True


def main():
    failed = 0

    with open(VGA_C, "r", encoding="utf-8") as f:
        vga_src = f.read()

    src_checks = [
        ("X86_VGA_MAX_W == 2560", r"#define\s+X86_VGA_MAX_W\s+2560u"),
        ("X86_VGA_MAX_H == 1600", r"#define\s+X86_VGA_MAX_H\s+1600u"),
        ("VBE stride > 8184B S3 CRTC bypass", r"vbe_stride\s*>\s*8184ull"),
        ("s3_coord_y clip_b guard", r"if\s*\(\s*vga\.s3_clip_b\s*>\s*2047u\s*\)\s*return\s*\(int32\)v;"),
        ("Pattern Fill non-8-aligned pat_y0", r"int32\s+py\s*=\s*pat_y0\s*\+\s*\(\(ty\s*-\s*pat_y0\)\s*&\s*7\);"),
        ("CR01 2304x864 halving", r"w\s*==\s*2304u\s*&&\s*h\s*==\s*864u"),
        ("CR01 2560x1024 halving", r"w\s*==\s*2560u\s*&&\s*h\s*==\s*1024u"),
        ("CR01 3200x1200 halving", r"w\s*==\s*3200u\s*&&\s*h\s*==\s*1200u"),
        ("CR01 3840x1080 halving", r"w\s*==\s*3840u\s*&&\s*h\s*==\s*1080u"),
        ("350ms mode-switch debounce", r"#define\s+VGA_RESIZE_DEBOUNCE_MS\s+350u"),
        ("500ms fullscreen retry 1", r"#define\s+VGA_FS_RETRY1_MS\s+500u"),
        ("1000ms fullscreen retry 2", r"#define\s+VGA_FS_RETRY2_MS\s+1000u"),
        ("preserve fullscreen before vid_close", r"atomic_store_explicit\s*\(\s*&vga_fullscreen_wanted,\s*vid_is_fullscreen\s*\(\s*\)\s*\?\s*1\s*:\s*0"),
        ("0x3DA 60Hz VBlank monotonic timing", r"case\s+0x3DA:\s*\{[\s\S]*?x86_monotonic_ns\s*\(\s*\)[\s\S]*?16666667ull"),
        ("canonical simh-ng window title", r'vid_open\s*\(\s*dptr,\s*"simh-ng: Dual Pentium Pro 200 \(S3 Trio64V\+ / Clean-Room BIOS\)"'),
        ("VBE_DISPI_INDEX_VIDEO_MEM64K", r"VBE_DISPI_INDEX_VIDEO_MEM64K\s+0x0Au"),
        ("Tier 1 4096B paste queue", r"#define\s+KBD_PASTE_QSIZE\s+4096u"),
    ]
    for name, pat in src_checks:
        if not re.search(pat, vga_src):
            print(f"FAIL: {name}", file=sys.stderr)
            failed += 1
        else:
            print(f"PASS: {name}")

    with open(SVGA_ASM, "r", encoding="utf-8") as f:
        asm_src = f.read()

    vbe_modes = [
        ("VBE 1280x1024x8",  r"dw\s+0x0107,\s*1280,\s*1024,\s*1280"),
        ("VBE 1280x1024x16", r"dw\s+0x011A,\s*1280,\s*1024,\s*2560"),
        ("VBE 1280x1024x32", r"dw\s+0x011B,\s*1280,\s*1024,\s*5120"),
        ("VBE 1600x1200x16", r"dw\s+0x011E,\s*1600,\s*1200,\s*3200"),
        ("VBE 1152x864x8",   r"dw\s+0x0207,\s*1152,\s*864,\s*1152"),
        ("VBE 1152x864x16",  r"dw\s+0x0211,\s*1152,\s*864,\s*2304"),
        ("VBE 1920x1080x8",  r"dw\s+0x0140,\s*1920,\s*1080,\s*1920"),
        ("VBE 1920x1080x16", r"dw\s+0x0141,\s*1920,\s*1080,\s*3840"),
        ("VBE 1920x1080x32", r"dw\s+0x0142,\s*1920,\s*1080,\s*7680"),
        ("VBE 1280x720x16",  r"dw\s+0x0143,\s*1280,\s*720,\s*2560"),
        ("VBE 1280x720x32",  r"dw\s+0x0144,\s*1280,\s*720,\s*5120"),
        ("VBE 1600x900x16",  r"dw\s+0x0145,\s*1600,\s*900,\s*3200"),
        ("VBE 1600x900x32",  r"dw\s+0x0146,\s*1600,\s*900,\s*6400"),
        ("VBE 1152x720x16",  r"dw\s+0x0147,\s*1152,\s*720,\s*2304"),
        ("VBE 1152x720x32",  r"dw\s+0x0148,\s*1152,\s*720,\s*4608"),
        ("VBE 1312x848x16",  r"dw\s+0x0149,\s*1312,\s*848,\s*2624"),
        ("VBE 1312x848x32",  r"dw\s+0x014A,\s*1312,\s*848,\s*5248"),
        ("VBE 1440x900x16",  r"dw\s+0x014B,\s*1440,\s*900,\s*2880"),
        ("VBE 1440x900x32",  r"dw\s+0x014C,\s*1440,\s*900,\s*5760"),
        ("VBE 1496x967x16",  r"dw\s+0x014D,\s*1496,\s*967,\s*2992"),
        ("VBE 1496x967x32",  r"dw\s+0x014E,\s*1496,\s*967,\s*5984"),
        ("VBE 1680x1050x16", r"dw\s+0x014F,\s*1680,\s*1050,\s*3360"),
        ("VBE 1680x1050x32", r"dw\s+0x0150,\s*1680,\s*1050,\s*6720"),
        ("VBE 1728x1080x16", r"dw\s+0x0151,\s*1728,\s*1080,\s*3456"),
        ("VBE 1728x1080x32", r"dw\s+0x0152,\s*1728,\s*1080,\s*6912"),
        ("VBE 1728x1117x16", r"dw\s+0x0153,\s*1728,\s*1117,\s*3456"),
        ("VBE 1728x1117x32", r"dw\s+0x0154,\s*1728,\s*1117,\s*6912"),
        ("VBE 1920x1200x16", r"dw\s+0x0155,\s*1920,\s*1200,\s*3840"),
        ("VBE 1920x1200x32", r"dw\s+0x0156,\s*1920,\s*1200,\s*7680"),
        ("VBE 2056x1329x16", r"dw\s+0x0157,\s*2056,\s*1329,\s*4112"),
        ("VBE 2056x1329x32", r"dw\s+0x0158,\s*2056,\s*1329,\s*8224"),
        ("VBE 2560x1600x16", r"dw\s+0x0159,\s*2560,\s*1600,\s*5120"),
        ("VBE 2560x1600x32", r"dw\s+0x015A,\s*2560,\s*1600,\s*10240"),
    ]
    for name, pat in vbe_modes:
        if not re.search(pat, asm_src):
            print(f"FAIL: {name}", file=sys.stderr)
            failed += 1
        else:
            print(f"PASS: {name}")

    with open(BIOS_ASM, "r", encoding="utf-8") as f:
        bios_src = f.read()

    optrom_asm = os.path.join(os.path.dirname(BIOS_ASM), "drivers", "optrom.asm")
    with open(optrom_asm, "r", encoding="utf-8") as f:
        optrom_src = f.read()

    for name, pat in [
        ("bios.asm calls optrom_scan (2KB stride 0x0080)", r"call\s+optrom_scan"),
        ("bios.asm 6-line ASCII S-Diamond", r"/###/\\###\\"),
        ("bios.asm dynamic CMOS 0x5F CPU count", r"mov\s+al,\s*0x5F[\s\S]*?out\s+0x70,\s*al"),
        ("bios.asm dynamic OpenVBIOS VRAM query", r"mov\s+dx,\s*0x01CE[\s\S]*?mov\s+ax,\s*0x000A"),
    ]:
        ok = bool(re.search(pat, bios_src))
        if "optrom_scan" in name:
            ok = ok and bool(re.search(r"0x0080", optrom_src))
        if not ok:
            print(f"FAIL: {name}", file=sys.stderr)
            failed += 1
        else:
            print(f"PASS: {name}")

    with open(MENU_M, "r", encoding="utf-8") as f:
        menu_src = f.read()

    for name, pat in [
        ("macos_menu g_menu_ready guard", r"static\s+atomic_int\s+g_menu_ready\s*=\s*0;"),
        ("macos_menu 32-bit Dock icon", r"setApplicationIconImage:\s*iconImg"),
        ("macos_menu Edit -> Paste Cmd+V", r'@"Paste",\s*@selector\(onPaste:\),\s*@"v"'),
    ]:
        if not re.search(pat, menu_src):
            print(f"FAIL: {name}", file=sys.stderr)
            failed += 1
        else:
            print(f"PASS: {name}")

    if os.path.exists(BIOS_BIN):
        sz = os.path.getsize(BIOS_BIN)
        if sz != 65536:
            print(f"FAIL: bios_simh.bin size {sz} != 65536", file=sys.stderr)
            failed += 1
        else:
            print("PASS: bios_simh.bin exact 65536 B")
        with open(BIOS_BIN, "rb") as f:
            bdata = f.read()
        for needle in (b"simh-ng Clean-Room BIOS V1.0", b"simh-ng OpenVBIOS", b"rumblesnort"):
            if needle not in bdata:
                print(f"FAIL: bios_simh.bin missing {needle!r}", file=sys.stderr)
                failed += 1
            else:
                print(f"PASS: bios_simh.bin contains {needle.decode()}")

    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("FAIL: no C compiler found", file=sys.stderr)
        return 1
    with tempfile.TemporaryDirectory() as td:
        cpath = os.path.join(td, "test_vga_s3.c")
        exe = os.path.join(td, "test_vga_s3" + (".exe" if os.name == "nt" else ""))
        with open(cpath, "w", encoding="utf-8") as f:
            f.write(C_HARNESS)
        rc = subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", cpath, "-o", exe]).returncode
        if rc != 0:
            print("FAIL: C harness compile failed", file=sys.stderr)
            return 1
        rc = subprocess.run([exe]).returncode
        if rc != 0:
            return 1

    if not _run_live_vbe_lfb_test(1728, 1117, 16, 0xF800, (255, 0, 0), 0x07E0, (0, 255, 0)):
        failed += 1
    if not _run_live_vbe_lfb_test(2560, 1600, 32, 0x00123456, (0x12, 0x34, 0x56), 0x00ABCDEF, (0xAB, 0xCD, 0xEF)):
        failed += 1

    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
