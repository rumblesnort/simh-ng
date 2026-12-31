/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_vga.c: Clean-room VGA/SVGA (S3 Trio64V+ & VBE 2.0) register & framebuffer
 * model (0x3C0-0x3DF, 0x01CE/0x01CF, 0xA0000-0xBFFFF, PCI LFB 0xE0000000) and
 * i8042 PS/2 keyboard/mouse controller (0x60/0x64) registered via thin
 * X86_PERIPH_OPS callbacks.
 *
 * Supported display modes (rendered natively via sim_video SDL2 & PPM capture):
 *   - 80x25 VGA Text Mode (640x400)
 *   - VGA 16-color planar modes: Mode 0Dh/0Eh/10h/12h (640x480), Mode 6Ah/102h (800x600)
 *   - VGA Mode 13h (320x200 256-color, 2x scaled to 640x400)
 *   - VBE 2.0 / Bochs Dispi & S3 Trio64V+ SVGA modes up to 2560x1600 at 4/8/15/16/24/32 bpp
 *
 * References:
 *   - IBM VGA Technical Reference (Graphics Controller, Sequencer, CRTC, DAC)
 *   - S3 Trio64V+ Integrated Graphics/Video Accelerator Databook
 *   - VESA BIOS Extension (VBE) Core Functions Standard v2.0
 *   - IBM PS/2 Technical Reference (8042 Keyboard/Auxiliary Controller)
 */

#include "x86_defs.h"
#include "x86_sleep.h"

static uint32 vga_last_act_ms = 0u;
#include "x86_clip.h"
#include "x86_fb_hotkey.h"
#include "x86_macos_menu.h"
#include "sim_video.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
#include <SDL.h>
#endif

#define X86_VGA_MAX_W       2560u
#define X86_VGA_MAX_H       1600u

/* Bochs VBE Dispi register indices (ports 0x01CE index / 0x01CF data) */
#define VBE_DISPI_INDEX_ID          0x00u
#define VBE_DISPI_INDEX_XRES        0x01u
#define VBE_DISPI_INDEX_YRES        0x02u
#define VBE_DISPI_INDEX_BPP         0x03u
#define VBE_DISPI_INDEX_ENABLE      0x04u
#define VBE_DISPI_INDEX_BANK        0x05u
#define VBE_DISPI_INDEX_VIRT_WIDTH  0x06u
#define VBE_DISPI_INDEX_VIRT_HEIGHT 0x07u
#define VBE_DISPI_INDEX_X_OFFSET    0x08u
#define VBE_DISPI_INDEX_Y_OFFSET    0x09u
#define VBE_DISPI_INDEX_VIDEO_MEM64K 0x0Au
#define VBE_DISPI_ID5               0xB0C5u
#define VBE_DISPI_ENABLED           0x0001u
#define VBE_DISPI_LFB_ENABLED       0x0040u
#define VBE_DISPI_NOCLEARMEM        0x0080u

/* =========================================================================
 * VGA / SVGA State (16 MB VRAM + 32 KB Text Buffer)
 * ========================================================================= */
static struct {
    const X86_BUS_CB *cb;
    uint8  misc_out;
    uint8  seq_idx, seq[32];        /* 0x00..0x04 standard VGA + S3 SR08..SR1F PLL/RAMDAC */
    uint8  crtc_idx, crtc[128];     /* 0x00..0x18 standard VGA + S3 CR2D..CR6F */
    uint8  gc_idx, gc[16];
    uint8  attr_idx, attr[32];
    t_bool attr_flip;
    uint8  dac_mask;
    uint8  dac_rd_idx, dac_wr_idx, dac_sub;
    uint8  dac[256 * 3];
    uint8  status;
    uint8  latch[4];                /* 32-bit planar VGA read latches */

    /* VBE Dispi & SVGA banking / LFB state */
    uint16 vbe_idx;
    uint16 vbe_reg[16];
    t_bool vbe_enabled;
    uint32 vbe_w, vbe_h, vbe_bpp;
    uint32 vbe_virt_w;
    uint32 svga_bank;               /* 64 KB window bank for 0xA0000 */
    uint32 lfb_base;                /* PCI BAR0 linear framebuffer base */

    /* S3 Trio64V+ 8514/A Enhanced 2D Graphics Engine [S3-TRIO64VP] §18-20 */
    uint16 s3_advfunc;              /* 0x4AE8 ADVFUNC_CNTL */
    uint16 s3_subsys_cntl;          /* 0x42E8 SUBSYS_CNTL */
    int32  s3_cur_x, s3_cur_y;      /* 0x86E8 CUR_X, 0x82E8 CUR_Y */
    int32  s3_dest_x, s3_dest_y;    /* 0x8EE8 DESTX_DIASTP, 0x8AE8 DESTY_AXSTP */
    int32  s3_err_term;             /* 0x92E8 ERR_TERM */
    uint16 s3_maj_axis;             /* 0x96E8 MAJ_AXIS_PCNT (width - 1) */
    uint16 s3_min_axis;             /* 0xBEE8 idx 0: MIN_AXIS_PCNT (height - 1) */
    uint16 s3_cmd;                  /* 0x9AE8 CMD */
    uint32 s3_bkgd_color;           /* 0xA2E8 BKGD_COLOR */
    uint32 s3_frgd_color;           /* 0xA6E8 FRGD_COLOR */
    uint32 s3_wrt_mask;             /* 0xAAE8 WRT_MASK */
    uint32 s3_rd_mask;              /* 0xAEE8 RD_MASK */
    uint32 s3_color_cmp;            /* 0xB2E8 COLOR_CMP */
    uint16 s3_bkgd_mix;             /* 0xB6E8 BKGD_MIX */
    uint16 s3_frgd_mix;             /* 0xBAE8 FRGD_MIX */
    uint16 s3_clip_t, s3_clip_l;    /* 0xBEE8 idx 1/2: SCISSORS_T / SCISSORS_L */
    uint16 s3_clip_b, s3_clip_r;    /* 0xBEE8 idx 3/4: SCISSORS_B / SCISSORS_R */
    uint16 s3_pix_cntl;             /* 0xBEE8 idx A: PIX_CNTL */
    uint16 s3_mult_misc;            /* 0xBEE8 idx E: MULT_MISC */
    uint16 s3_mult_misc2;           /* 0xBEE8 idx D: MULT_MISC2 */
    uint16 s3_read_sel;             /* 0xBEE8 idx F: READ_SEL */
    t_bool s3_color32_hi;           /* 2-write 32-bit reg toggle (MULT_MISC bit 4) */
    /* Active CPU->Screen PIX_TRANS transfer state */
    t_bool s3_xfer_active;
    uint16 s3_xfer_cmd;
    int32  s3_xfer_x0, s3_xfer_y0;
    uint32 s3_xfer_col, s3_xfer_row;
    uint32 s3_xfer_w, s3_xfer_h;
    int32  s3_xfer_dx, s3_xfer_dy;
    uint32 s3_ge_ops;
    /* S3 Hardware Graphics Cursor color stacks (CR4A / CR4B) */
    uint8  s3_cur_fg[4];
    uint8  s3_cur_bg[4];
    uint8  s3_cur_fg_idx;
    uint8  s3_cur_bg_idx;

    uint8 *vram;                    /* 16 MB VRAM (allocated once) */
    uint8  text_ram[32768];         /* 0xB8000-0xBFFFF text buffer */
    _Atomic int dirty;
    uint32 last_refresh_ms;
    uint32 a000_wr_cnt;
} vga;

static uint32 *vga_fb = NULL;       /* ARGB8888 render target (up to 2560x1600) */
static uint32  vga_fb_cap = 0;

/* Standard 64-entry EGA-compatible 6-bit DAC defaults (covers 0x00..0x07, 0x14, 0x38..0x3F) */
static void vga_init_default_dac (void)
{
    for (uint32 i = 0; i < 64u; i++) {
        uint8 r = (uint8)(((i & 0x04u) ? 42u : 0u) + ((i & 0x20u) ? 21u : 0u));
        uint8 g = (uint8)(((i & 0x02u) ? 42u : 0u) + ((i & 0x10u) ? 21u : 0u));
        uint8 b = (uint8)(((i & 0x01u) ? 42u : 0u) + ((i & 0x08u) ? 21u : 0u));
        vga.dac[i * 3u + 0u] = r;
        vga.dac[i * 3u + 1u] = g;
        vga.dac[i * 3u + 2u] = b;
    }
    /* Standard EGA/VGA attribute palette indices 0..15 */
    static const uint8 def_attr[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07,
        0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F
    };
    memcpy (vga.attr, def_attr, 16);
}

static uint32 *vga_ensure_fb (uint32 w, uint32 h)
{
    t_uint64 need64 = (t_uint64)w * (t_uint64)h;
    if (need64 == 0ull || need64 > (t_uint64)X86_VGA_MAX_W * (t_uint64)X86_VGA_MAX_H)
        return NULL;
    uint32 need = (uint32)need64;
    /* Guarantee at least 640x400 so Mode 13h 2x scaling can never overrun. */
    if (need < 640u * 400u)
        need = 640u * 400u;
    if (need > vga_fb_cap) {
        uint32 *nb = (uint32 *)realloc (vga_fb, (size_t)need * sizeof (uint32));
        if (!nb)
            return NULL;
        vga_fb = nb;
        vga_fb_cap = need;
    }
    return vga_fb;
}

uint32 x86_vga_get_lfb_base (void)
{
    return vga.lfb_base ? vga.lfb_base : X86_VGA_LFB_BASE;
}

void x86_vga_set_lfb_base (uint32 base)
{
    vga.lfb_base = base & 0xFC000000u;
    vga.crtc[0x59] = (uint8)(vga.lfb_base >> 24);
    vga.crtc[0x5A] = (uint8)((vga.lfb_base >> 16) & 0xFFu);
}

/* =========================================================================
 * i8042 PS/2 Keyboard & Mouse Controller (0x60 / 0x64, IRQ 1 / IRQ 12)
 * ========================================================================= */
#define KBD_QSIZE           256
#define KBD_PACE_QSIZE      512
#define KBD_PASTE_QSIZE     4096u

static struct {
    uint8  cmd_byte;
    uint8  out_port;
    uint8  pending_cmd;
    t_bool ctrl_reply_valid;        /* Isolated i8042 command reply (never mixed in q[]) */
    uint8  ctrl_reply_byte;
    uint8  q[KBD_QSIZE];
    uint8  q_aux[KBD_QSIZE];        /* 1 = AUX (PS/2 mouse, IRQ 12), 0 = KBD (IRQ 1) */
    uint32 q_head, q_tail;
    uint8  pace_q[KBD_PACE_QSIZE];
    uint32 pace_head, pace_tail;
    uint8  paste_q[KBD_PASTE_QSIZE]; /* Tier 1 paced ASCII clipboard paste queue */
    uint32 paste_head, paste_tail;
    /* PS/2 mouse state */
    t_bool mouse_enabled;
    uint8  mouse_expect_arg;        /* Pending arg byte for 0xE8/0xF3 */
    uint8  mouse_rate;
    uint8  mouse_res;
    uint8  mouse_buttons;
} kbd;

static uint32 kbd_pace_free (void)
{
    uint32 used = (kbd.pace_head - kbd.pace_tail) % KBD_PACE_QSIZE;
    return (KBD_PACE_QSIZE - 1u) - used;
}

static void kbd_pace_push (uint8 sc)
{
    uint32 next = (kbd.pace_head + 1u) % KBD_PACE_QSIZE;
    if (next != kbd.pace_tail) {
        kbd.pace_q[kbd.pace_head] = sc;
        kbd.pace_head = next;
    }
}

static t_bool kbd_pace_push_atomic (const uint8 *bytes, uint32 n)
{
    if (kbd_pace_free () < n)
        return FALSE;
    for (uint32 i = 0; i < n; i++) {
        kbd.pace_q[kbd.pace_head] = bytes[i];
        kbd.pace_head = (kbd.pace_head + 1u) % KBD_PACE_QSIZE;
    }
    return TRUE;
}

static uint32 kbd_q_free (void)
{
    uint32 used = (kbd.q_head - kbd.q_tail) % KBD_QSIZE;
    return (KBD_QSIZE - 1u) - used;
}

static void kbd_update_irqs (void)
{
    if (!vga.cb || !vga.cb->irq_set)
        return;
    if (kbd.ctrl_reply_valid) {
        /* Controller command reply sits in port 0x60 without asserting IRQ1/12 */
        vga.cb->irq_set (vga.cb->ctx, 1u, FALSE);
        vga.cb->irq_set (vga.cb->ctx, 12u, FALSE);
        return;
    }
    if (kbd.q_head == kbd.q_tail) {
        vga.cb->irq_set (vga.cb->ctx, 1u, FALSE);
        vga.cb->irq_set (vga.cb->ctx, 12u, FALSE);
    } else if (kbd.q_aux[kbd.q_tail]) {
        vga.cb->irq_set (vga.cb->ctx, 1u, FALSE);
        if (kbd.cmd_byte & 0x02u)   /* IRQ12 enabled in i8042 command byte */
            vga.cb->irq_set (vga.cb->ctx, 12u, TRUE);
    } else {
        vga.cb->irq_set (vga.cb->ctx, 12u, FALSE);
        if (kbd.cmd_byte & 0x01u)   /* IRQ1 enabled in i8042 command byte */
            vga.cb->irq_set (vga.cb->ctx, 1u, TRUE);
    }
}

static void kbd_set_ctrl_reply (uint8 b)
{
    kbd.ctrl_reply_byte  = b;
    kbd.ctrl_reply_valid = TRUE;
    kbd_update_irqs ();
}

static void kbd_q_push (uint8 b, t_bool aux)
{
    uint32 next = (kbd.q_head + 1u) % KBD_QSIZE;
    if (next != kbd.q_tail) {
        kbd.q[kbd.q_head] = b;
        kbd.q_aux[kbd.q_head] = aux ? 1u : 0u;
        kbd.q_head = next;
        kbd_update_irqs ();
    }
}

static t_bool kbd_q_push_atomic (const uint8 *bytes, uint32 n, t_bool aux)
{
    if (kbd_q_free () < n)
        return FALSE;
    for (uint32 i = 0; i < n; i++) {
        kbd.q[kbd.q_head] = bytes[i];
        kbd.q_aux[kbd.q_head] = aux ? 1u : 0u;
        kbd.q_head = (kbd.q_head + 1u) % KBD_QSIZE;
    }
    kbd_update_irqs ();
    return TRUE;
}

static uint8 kbd_q_pop (void)
{
    if (kbd.ctrl_reply_valid) {
        uint8 b = kbd.ctrl_reply_byte;
        kbd.ctrl_reply_valid = FALSE;
        kbd_update_irqs ();
        return b;
    }
    if (kbd.q_head == kbd.q_tail)
        return 0;
    uint8 b = kbd.q[kbd.q_tail];
    kbd.q_tail = (kbd.q_tail + 1u) % KBD_QSIZE;
    /* [8042] Reading port 0x60 drops OBF momentarily before asserting the next queued byte,
     * generating a fresh rising edge on edge-triggered I/O APIC IRQ 1 / IRQ 12. */
    if (vga.cb && vga.cb->irq_set) {
        vga.cb->irq_set (vga.cb->ctx, 1u, FALSE);
        vga.cb->irq_set (vga.cb->ctx, 12u, FALSE);
    }
    kbd_update_irqs ();
    return b;
}

static t_bool kbd_q_has (void)
{
    return kbd.ctrl_reply_valid || (kbd.q_head != kbd.q_tail);
}

static void mouse_handle_cmd (uint8 b)
{
    if (kbd.mouse_expect_arg) {
        if (kbd.mouse_expect_arg == 0xF3u)      kbd.mouse_rate = b;
        else if (kbd.mouse_expect_arg == 0xE8u) kbd.mouse_res = b;
        kbd.mouse_expect_arg = 0;
        kbd_q_push (0xFAu, TRUE);
        return;
    }
    switch (b) {
    case 0xFFu: { /* Reset */
        static const uint8 rsp[3] = { 0xFAu, 0xAAu, 0x00u };
        kbd.mouse_enabled = FALSE;
        kbd.mouse_rate = 100;
        kbd.mouse_res = 2;
        kbd_q_push_atomic (rsp, 3u, TRUE);
        break;
    }
    case 0xF2u: { /* Get Device ID */
        static const uint8 rsp[2] = { 0xFAu, 0x00u }; /* Standard 3-byte PS/2 mouse */
        kbd_q_push_atomic (rsp, 2u, TRUE);
        break;
    }
    case 0xF4u: /* Enable Data Reporting */
        kbd.mouse_enabled = TRUE;
        kbd_q_push (0xFAu, TRUE);
        break;
    case 0xF5u: /* Disable Data Reporting */
        kbd.mouse_enabled = FALSE;
        kbd_q_push (0xFAu, TRUE);
        break;
    case 0xF6u: /* Set Defaults */
        kbd.mouse_enabled = FALSE;
        kbd.mouse_rate = 100;
        kbd.mouse_res = 2;
        kbd_q_push (0xFAu, TRUE);
        break;
    case 0xE9u: { /* Status Request */
        uint8 rsp[4] = {
            0xFAu,
            (uint8)((kbd.mouse_enabled ? 0x20u : 0x00u) | (kbd.mouse_buttons & 0x07u)),
            kbd.mouse_res,
            kbd.mouse_rate
        };
        kbd_q_push_atomic (rsp, 4u, TRUE);
        break;
    }
    case 0xE8u: /* Set Resolution (1 arg byte follows) */
    case 0xF3u: /* Set Sample Rate (1 arg byte follows) */
        kbd.mouse_expect_arg = b;
        kbd_q_push (0xFAu, TRUE);
        break;
    default:
        kbd_q_push (0xFAu, TRUE);
        break;
    }
}

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
/* Cross-platform Ctrl+Alt+F fullscreen & Ctrl+Shift+V paste hotkey tracker. */
static X86_FB_HOTKEY vga_hotkey;
#endif

static void vga_paste_clear (void)
{
    kbd.paste_head = 0u;
    kbd.paste_tail = 0u;
}

static void vga_paste_enqueue_utf8 (const char *utf8)
{
    if (!utf8 || !*utf8)
        return;
    for (const uint8 *p = (const uint8 *)utf8; *p; p++) {
        uint8 c = *p;
        if (c == '\r') {
            if (p[1] == '\n')
                p++;
            c = '\r';
        } else if (c == '\n') {
            c = '\r';
        } else if (c != '\t' && (c < 0x20u || c > 0x7Eu)) {
            continue;
        }
        uint32 next = (kbd.paste_head + 1u) % KBD_PASTE_QSIZE;
        if (next == kbd.paste_tail)
            break; /* 4,096-byte paste queue full */
        kbd.paste_q[kbd.paste_head] = c;
        kbd.paste_head = next;
    }
}

static void vga_paste_drain_one (void)
{
    if (kbd.paste_head == kbd.paste_tail || kbd_pace_free () < 8u)
        return;
    uint8 ch = kbd.paste_q[kbd.paste_tail];
    kbd.paste_tail = (kbd.paste_tail + 1u) % KBD_PASTE_QSIZE;
    x86_kbd_inject_ascii (ch);
}

static void vga_kbd_reset (const X86_BUS_CB *cb)
{
    uint8 *saved_vram = vga.vram;
    memset (&vga, 0, sizeof (vga));
    vga.vram = saved_vram;
    if (!vga.vram)
        vga.vram = (uint8 *)calloc (1u, X86_VGA_VRAM_SIZE);
    else
        memset (vga.vram, 0, X86_VGA_VRAM_SIZE);
    vga.cb = cb;
    vga.misc_out = 0x67u;
    vga.dac_mask = 0xFFu;
    vga.lfb_base = X86_VGA_LFB_BASE;
    vga.seq[2] = 0x0Fu;             /* Map Mask: all 4 planes */
    vga.seq[0x10] = 0x42u;          /* [S3-TRIO64VP] §16.4: Default MCLK/DCLK PLL regs */
    vga.seq[0x11] = 0x41u;
    vga.seq[0x12] = 0x42u;
    vga.seq[0x13] = 0x41u;
    vga.gc[8]  = 0xFFu;             /* Bit Mask: all 8 bits */
    /* S3 Trio64V+ identification defaults [S3-TRIO64VP] §15-17 */
    vga.crtc[0x2D] = 0x88u;         /* Chip ID high (8811) */
    vga.crtc[0x2E] = 0x11u;         /* Chip ID low */
    vga.crtc[0x2F] = 0x40u;         /* Trio64V+ revision */
    vga.crtc[0x30] = 0xE1u;         /* Trio64V+ Chip ID */
    vga.crtc[0x36] = 0x1Au;         /* PCI bus, 4 MB DRAM */
    vga.crtc[0x59] = (uint8)(X86_VGA_LFB_BASE >> 24);
    vga.crtc[0x5A] = (uint8)((X86_VGA_LFB_BASE >> 16) & 0xFFu);
    vga.s3_wrt_mask = 0xFFFFFFFFu;
    vga.s3_rd_mask  = 0xFFFFFFFFu;
    vga.s3_clip_r   = 2047u;
    vga.s3_clip_b   = 2047u;
    vga.s3_frgd_mix = 0x0027u;      /* Frgd color, SRC COPY */
    vga.s3_bkgd_mix = 0x0007u;      /* Bkgd color, SRC COPY */
    vga_init_default_dac ();
    vga.dirty = TRUE;

    memset (&kbd, 0, sizeof (kbd));
    kbd.cmd_byte = 0x45u;           /* IRQ1 enabled, IRQ12 off until PS/2 mouse driver enables it */
    kbd.out_port = 0xDFu;           /* A20 enabled when written */
    kbd.mouse_rate = 100;
    kbd.mouse_res = 2;
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    x86_fb_hotkey_reset (&vga_hotkey);
#endif
    vga_paste_clear ();
}

/* =========================================================================
 * VGA / Bochs VBE Dispi / S3 Extended CRTC I/O
 * ========================================================================= */
static void vbe_update_mode (void)
{
    uint16 en = vga.vbe_reg[VBE_DISPI_INDEX_ENABLE];
    vga.vbe_enabled = (en & VBE_DISPI_ENABLED) != 0;
    if (vga.vbe_enabled) {
        uint32 w = vga.vbe_reg[VBE_DISPI_INDEX_XRES];
        uint32 h = vga.vbe_reg[VBE_DISPI_INDEX_YRES];
        uint32 bpp = vga.vbe_reg[VBE_DISPI_INDEX_BPP];
        if (w < 320u) w = 640u;
        if (w > X86_VGA_MAX_W) w = X86_VGA_MAX_W;
        if (h < 200u) h = 480u;
        if (h > X86_VGA_MAX_H) h = X86_VGA_MAX_H;
        if (bpp != 4u && bpp != 8u && bpp != 15u && bpp != 16u && bpp != 24u && bpp != 32u)
            bpp = 8u;
        vga.vbe_w = w;
        vga.vbe_h = h;
        vga.vbe_bpp = bpp;
        uint32 bpp_bytes = (bpp + 7u) / 8u;
        uint32 vw = (vga.vbe_reg[VBE_DISPI_INDEX_VIRT_WIDTH] >= w)
                    ? vga.vbe_reg[VBE_DISPI_INDEX_VIRT_WIDTH] : w;
        if (bpp >= 8u && bpp_bytes > 0u) {
            uint32 max_vw = X86_VGA_MAX_W;
            uint32 crtc_max_vw = 8184u / bpp_bytes; /* CR13/CR51 10-bit max pitch = 8184 B */
            if (crtc_max_vw > max_vw) max_vw = crtc_max_vw;
            if (vw > max_vw) vw = max_vw;
        }
        vga.vbe_virt_w = vw;
        if (vga.vbe_reg[VBE_DISPI_INDEX_X_OFFSET] >= vga.vbe_virt_w)
            vga.vbe_reg[VBE_DISPI_INDEX_X_OFFSET] = 0u;
        if (bpp >= 8u && bpp_bytes > 0u && vga.vbe_virt_w > 0u) {
            uint32 max_yoff = X86_VGA_VRAM_SIZE / (vga.vbe_virt_w * bpp_bytes);
            if (vga.vbe_reg[VBE_DISPI_INDEX_Y_OFFSET] > max_yoff)
                vga.vbe_reg[VBE_DISPI_INDEX_Y_OFFSET] = 0u;
        }
        if (!(en & VBE_DISPI_NOCLEARMEM) && vga.vram) {
            t_uint64 bytes = (bpp == 4u) ? (4ull * 65536ull)
                                         : ((t_uint64)vga.vbe_virt_w * h * bpp_bytes);
            if (bytes > X86_VGA_VRAM_SIZE) bytes = X86_VGA_VRAM_SIZE;
            memset (vga.vram, 0, (size_t)bytes);
        }
        /*
         * Sync S3 Trio64V+ CRTC/Sequencer registers on packed/direct VBE modes
         * [S3-TRIO64VP] §15, §17. Windows 95 s3.drv / s3mm.drv sets the mode
         * via INT 10h AX=4F02h and then reads back CR01/CR12/CR13/CR51/CR67 to
         * compute wScreenWidthBytes and wMaxWidth; without syncing CR13, it
         * reads text-mode 0x28 (320 bytes < 640) and aborts mode init.
         */
        if (bpp >= 8u) {
            uint32 bpp_bytes = (bpp + 7u) / 8u;
            uint32 stride = vga.vbe_virt_w * bpp_bytes;
            uint32 pitch8 = stride >> 3;
            uint32 s3_pitch8 = (pitch8 > 0x3FFu) ? 0x3FFu : pitch8;
            uint32 hd = (w >> 3) - 1u;
            uint32 vd = h - 1u;
            vga.gc[6] = (uint8)((vga.gc[6] & ~0x0Cu) | 0x05u);  /* Graphics, 64KB @ A0000 */
            vga.seq[4] = 0x0Eu;                                 /* Chain-4 + ext mem */
            vga.crtc[0x01] = (uint8)(hd & 0xFFu);
            vga.crtc[0x5D] = (uint8)((vga.crtc[0x5D] & ~0x02u) | ((hd & 0x100u) ? 0x02u : 0u));
            vga.crtc[0x12] = (uint8)(vd & 0xFFu);
            vga.crtc[0x07] = (uint8)((vga.crtc[0x07] & ~0x42u) |
                                     ((vd & 0x100u) ? 0x02u : 0u) |
                                     ((vd & 0x200u) ? 0x40u : 0u));
            vga.crtc[0x5E] = (uint8)((vga.crtc[0x5E] & ~0x02u) | ((vd & 0x400u) ? 0x02u : 0u));
            vga.crtc[0x13] = (uint8)(s3_pitch8 & 0xFFu);
            vga.crtc[0x51] = (uint8)((vga.crtc[0x51] & ~0x30u) | (((s3_pitch8 >> 8) & 3u) << 4));
            vga.crtc[0x31] = (uint8)((vga.crtc[0x31] & ~0x09u) | 0x09u);
            vga.crtc[0x58] = 0x13u;                             /* Linear addressing + 4 MB LAW */
            uint8 cr50_w = (w == 640u) ? 0x40u : (w == 800u) ? 0x80u :
                           (w == 1280u) ? 0xC0u : (w == 1600u) ? 0x01u : 0x00u;
            uint8 cr50_p = (bpp >= 24u) ? 0x30u : (bpp >= 15u) ? 0x10u : 0x00u;
            vga.crtc[0x50] = (uint8)(cr50_p | cr50_w);
            vga.crtc[0x67] = (bpp >= 24u) ? 0xD0u : (bpp == 16u) ? 0x50u :
                             (bpp == 15u) ? 0x30u : 0x00u;
            vga.s3_advfunc = 0x0001u;
        } else {
            vga.crtc[0x31] &= (uint8)~0x09u;
            vga.crtc[0x58] &= (uint8)~0x10u;
            vga.s3_advfunc = 0u;
        }
    } else {
        vga.crtc[0x31] &= (uint8)~0x09u;
        vga.crtc[0x58] &= (uint8)~0x10u;
        vga.s3_advfunc = 0u;
    }
    vga.dirty = TRUE;
}

static t_bool vga_kbd_io_rd8 (uint16 port, uint8 *out)
{
    /* i8042 PS/2 keyboard/mouse */
    if (port == 0x60u) {
        *out = kbd_q_pop ();
        return TRUE;
    }
    if (port == 0x64u) {
        uint8 st = 0x14u;   /* self-test passed, keyboard unlocked */
        if (kbd.ctrl_reply_valid) {
            st |= 0x01u;    /* OBF (controller reply has priority, AUXB=0) */
        } else if (kbd.q_head != kbd.q_tail) {
            st |= 0x01u;    /* OBF */
            if (kbd.q_aux[kbd.q_tail])
                st |= 0x20u;/* AUXB */
        }
        *out = st;
        return TRUE;
    }

    /* VGA registers */
    switch (port) {
    case 0x3C0: *out = vga.attr_idx; return TRUE;
    case 0x3C1: *out = vga.attr[vga.attr_idx & 0x1Fu]; return TRUE;
    case 0x3C2: *out = 0x10u; return TRUE;
    case 0x3C4: *out = vga.seq_idx; return TRUE;
    case 0x3C5: *out = vga.seq[vga.seq_idx & 0x1Fu]; return TRUE;
    case 0x3C6: *out = vga.dac_mask; return TRUE;
    case 0x3C7: *out = 0x03u; return TRUE;
    case 0x3C8: *out = vga.dac_wr_idx; return TRUE;
    case 0x3C9: {
        uint32 idx = ((uint32)vga.dac_rd_idx * 3u + vga.dac_sub) % sizeof (vga.dac);
        *out = vga.dac[idx];
        if (++vga.dac_sub >= 3) { vga.dac_sub = 0; vga.dac_rd_idx++; }
        return TRUE;
    }
    case 0x3CC: *out = vga.misc_out; return TRUE;
    case 0x3CE: *out = vga.gc_idx; return TRUE;
    case 0x3CF: *out = vga.gc[vga.gc_idx & 0x0Fu]; return TRUE;
    case 0x3D4: *out = vga.crtc_idx; return TRUE;
    case 0x3D5: {
        uint8 idx = vga.crtc_idx & 0x7Fu;
        /* [S3-TRIO64VP] §17.13: Reading CR45 resets hardware cursor color stack indices */
        if (idx == 0x45u) {
            vga.s3_cur_fg_idx = 0;
            vga.s3_cur_bg_idx = 0;
        }
        *out = vga.crtc[idx];
        return TRUE;
    }
    case 0x3DA: {
        /* [VGA-IBMVGA] / [S3-TRIO64VP] Input Status 1: reset attribute flip-flop
         * and synthesize real-time 60 Hz VBlank (bit 3) and 31.5 kHz HBlank (bit 0)
         * from the unified PIT/TSC monotonic clock. Toggling bit 3 on every read
         * makes NT 4.0 s3.dll measure a 0-tick VSYNC interval and divide by zero. */
        t_uint64 now_ns = x86_monotonic_ns ();
        uint8 st = 0u;
        if ((now_ns % 16666667ull) < 1500000ull)
            st |= 0x09u;        /* Vertical retrace + display disabled */
        else if ((now_ns % 31746ull) < 6000ull)
            st |= 0x01u;        /* Horizontal retrace / display disabled */
        vga.attr_flip = FALSE;
        vga.status = st;
        *out = st;
        return TRUE;
    }
    case 0x3DC:
        *out = (uint8)(vga.svga_bank & 0xFFu);
        return TRUE;
    default:
        return FALSE;
    }
}

static t_bool vga_kbd_io_wr8 (uint16 port, uint8 b)
{
    /* i8042 PS/2 keyboard/mouse */
    if (port == 0x64u) {
        switch (b) {
        case 0x20: kbd_set_ctrl_reply (kbd.cmd_byte); break;
        case 0x60: kbd.pending_cmd = b; break;
        case 0xA7: kbd.cmd_byte |= 0x20u; break;        /* disable aux */
        case 0xA8: kbd.cmd_byte &= (uint8)~0x20u; break;/* enable aux */
        case 0xA9: kbd_set_ctrl_reply (0x00u); break;   /* aux port OK */
        case 0xAA: kbd_set_ctrl_reply (0x55u); break;   /* self-test OK */
        case 0xAB: kbd_set_ctrl_reply (0x00u); break;   /* kbd port OK */
        case 0xAD: kbd.cmd_byte |= 0x10u; break;        /* disable kbd */
        case 0xAE: kbd.cmd_byte &= (uint8)~0x10u; break;/* enable kbd */
        case 0xD0: kbd_set_ctrl_reply (kbd.out_port); break;
        case 0xD1: kbd.pending_cmd = b; break;
        case 0xD3: kbd.pending_cmd = b; break;          /* write aux output buf */
        case 0xD4: kbd.pending_cmd = b; break;          /* send byte to aux */
        case 0xFE: x86_request_reset (); break;         /* [IBM-PS2] Pulse CPU reset line */
        default: break;
        }
        return TRUE;
    }
    if (port == 0x60u) {
        if (kbd.pending_cmd == 0x60u) {
            kbd.cmd_byte = b;
            kbd.pending_cmd = 0;
            kbd_update_irqs ();
        } else if (kbd.pending_cmd == 0xD1u) {
            t_bool new_a20 = (b & 0x02u) != 0;
            kbd.out_port = b;
            if (new_a20 != x86_sys.a20_enabled) {
                x86_sys.a20_enabled = new_a20;
                x86_tlb_flush_all_cpus ();
            }
            kbd.pending_cmd = 0;
        } else if (kbd.pending_cmd == 0xD3u) {
            kbd_q_push (b, TRUE);
            kbd.pending_cmd = 0;
        } else if (kbd.pending_cmd == 0xD4u) {
            kbd.pending_cmd = 0;
            mouse_handle_cmd (b);
        } else if (b == 0xEEu) {
            kbd_q_push (0xEEu, FALSE); /* [IBM-PS2] Echo */
        } else if (b == 0xF2u) {
            static const uint8 rsp[3] = { 0xFAu, 0xABu, 0x83u }; /* [IBM-PS2] MF2 AT Keyboard ID */
            kbd_q_push_atomic (rsp, 3u, FALSE);
        } else if (b == 0xFFu) {
            static const uint8 rsp[2] = { 0xFAu, 0xAAu }; /* ACK + BAT OK */
            kbd_q_push_atomic (rsp, 2u, FALSE);
        } else {
            kbd_q_push (0xFAu, FALSE); /* ACK */
        }
        return TRUE;
    }

    /* VGA registers */
    switch (port) {
    case 0x3C0:
        if (!vga.attr_flip) vga.attr_idx = b;
        else { vga.attr[vga.attr_idx & 0x1Fu] = b; vga.dirty = TRUE; }
        vga.attr_flip = !vga.attr_flip;
        return TRUE;
    case 0x3C2: vga.misc_out = b; vga.dirty = TRUE; return TRUE;
    case 0x3C4: vga.seq_idx = b; return TRUE;
    case 0x3C5: {
        uint8 sidx = vga.seq_idx & 0x1Fu;
        /* [S3-TRIO64VP] §16.1: SR08=0x06 unlocks extended sequencer SR09..SR1F */
        if (sidx <= 0x08u || (vga.seq[0x08] & 0x0Fu) == 0x06u) {
            vga.seq[sidx] = b;
            vga.dirty = TRUE;
        }
        return TRUE;
    }
    case 0x3C6: vga.dac_mask = b; return TRUE;
    case 0x3C7: vga.dac_rd_idx = b; vga.dac_sub = 0; return TRUE;
    case 0x3C8: vga.dac_wr_idx = b; vga.dac_sub = 0; return TRUE;
    case 0x3C9: {
        uint32 idx = ((uint32)vga.dac_wr_idx * 3u + vga.dac_sub) % sizeof (vga.dac);
        vga.dac[idx] = b;
        if (++vga.dac_sub >= 3) { vga.dac_sub = 0; vga.dac_wr_idx++; }
        vga.dirty = TRUE;
        return TRUE;
    }
    case 0x3CE: vga.gc_idx = b; return TRUE;
    case 0x3CF: vga.gc[vga.gc_idx & 0x0Fu] = b; vga.dirty = TRUE; return TRUE;
    case 0x3D4: vga.crtc_idx = b; return TRUE;
    case 0x3D5: {
        uint8 idx = vga.crtc_idx & 0x7Fu;
        /*
         * [S3-TRIO64VP] §17.1-2: Enforce S3 Register Lock 1 (CR38=0x48 unlocks
         * CR2D..CR3F) and Register Lock 2 (CR39 bit 7|5 = 0xA0/0xA5 unlocks
         * CR40..CR7F). Windows 95 s3.drv / s3mm.drv chip detection explicitly
         * verifies that CR35/CR31 cannot be modified while CR38 is locked.
         */
        if (idx == 0x2Du || idx == 0x2Eu || idx == 0x2Fu || idx == 0x30u)
            return TRUE;    /* Read-only S3 Trio64V+ Chip ID / Revision */
        if (idx >= 0x2Du && idx <= 0x3Fu && idx != 0x38u && idx != 0x39u) {
            if ((vga.crtc[0x38] & 0xCCu) != 0x48u)
                return TRUE;
        }
        if (idx >= 0x40u && idx <= 0x7Fu) {
            if ((vga.crtc[0x39] & 0xA0u) != 0xA0u)
                return TRUE;
        }
        vga.crtc[idx] = b;
        if (idx == 0x35u)
            vga.svga_bank = (vga.svga_bank & ~0x0Fu) | (b & 0x0Fu);
        else if (idx == 0x51u)
            vga.svga_bank = (vga.svga_bank & 0x0Fu) | (((uint32)(b & 0x0Cu)) << 2);
        else if (idx == 0x6Au)
            vga.svga_bank = b & 0x3Fu;
        else if (idx == 0x4Au) {
            vga.s3_cur_fg[vga.s3_cur_fg_idx & 3u] = b;
            vga.s3_cur_fg_idx = (uint8)((vga.s3_cur_fg_idx + 1u) & 3u);
        } else if (idx == 0x4Bu) {
            vga.s3_cur_bg[vga.s3_cur_bg_idx & 3u] = b;
            vga.s3_cur_bg_idx = (uint8)((vga.s3_cur_bg_idx + 1u) & 3u);
        } else if (idx == 0x59u || idx == 0x5Au) {
            uint32 base = ((uint32)vga.crtc[0x59] << 24) | ((uint32)vga.crtc[0x5A] << 16);
            if (base >= 0x10000000u)
                vga.lfb_base = base & 0xFFFF0000u;
        }
        vga.dirty = TRUE;
        return TRUE;
    }
    case 0x3DC:
        /* Legacy SVGA 64 KB bank select port (used by BIOS VBE 4F05h) */
        vga.svga_bank = b;
        return TRUE;
    default:
        return FALSE;
    }
}

/* =========================================================================
 * S3 Trio64V+ 8514/A Enhanced 2D Graphics Engine [S3-TRIO64VP] §18-20
 * ========================================================================= */
static inline int32 s3_sext12 (uint32 v)
{
    v &= 0x0FFFu;
    return (v & 0x0800u) ? (int32)(v | 0xFFFFF000u) : (int32)v;
}

/* [S3-TRIO64VP] §19.1: Windows 2000 s3.sys places 8x8 brush/pattern tiles in
 * offscreen VRAM at Y=4080 (0x0FF0) and sets SCISSORS_B=4093 (>2047). Treat
 * Y coordinates as unsigned 12-bit [0..4095] when SCISSORS_B > 2047 so those
 * pattern uploads and Pattern Fill (type 7) reads are not sign-extended to
 * negative rows (which caused black sidebars/taskbar buttons). */
static inline int32 s3_coord_y (uint32 v)
{
    v &= 0x0FFFu;
    if (vga.s3_clip_b > 2047u)
        return (int32)v;
    return (v & 0x0800u) ? (int32)(v | 0xFFFFF000u) : (int32)v;
}

static inline int32 s3_sext13 (uint32 v)
{
    v &= 0x1FFFu;
    return (v & 0x1000u) ? (int32)(v | 0xFFFFE000u) : (int32)v;
}

static uint32 s3_bpp_bytes (void)
{
    uint8 cm = (vga.crtc[0x67] >> 4) & 0x0Fu;
    if (cm >= 0x0Du) return 4u;
    if (cm >= 0x02u) return 2u;
    /* [S3-TRIO64VP] §17.15: CR50 bits 5:4 = PLEN (00=8bpp, 01=16bpp, 11=32bpp) */
    uint8 p = (vga.crtc[0x50] >> 4) & 3u;
    if (p == 3u) return 4u;
    if (p == 1u) return 2u;
    return 1u;
}

static uint32 s3_pitch_bytes (void)
{
    uint32 off = (uint32)vga.crtc[0x13] | (((uint32)vga.crtc[0x51] & 0x30u) << 4);
    if (off > 0u)
        return off * 8u;
    uint32 bpp = s3_bpp_bytes ();
    uint32 gw = 1024u;
    /* [S3-TRIO64VP] §17.15: CR50 bits 7:6 + bit 0 = GE_PWIDTH */
    uint8 wbits = (uint8)(((vga.crtc[0x50] >> 5) & 6u) | (vga.crtc[0x50] & 1u));
    switch (wbits) {
    case 2: gw = 640u; break;
    case 4: gw = 800u; break;
    case 6: gw = 1280u; break;
    case 1: gw = 1600u; break;
    case 7: gw = 2048u; break;
    default: gw = 1024u; break;
    }
    return gw * bpp;
}

static uint32 s3_vram_rd_pix (int32 x, int32 y, uint32 bpp, uint32 pitch)
{
    if (!vga.vram || x < 0 || y < 0)
        return 0;
    uint32 a = (uint32)y * pitch + (uint32)x * bpp;
    if (a + bpp > X86_VGA_VRAM_SIZE)
        return 0;
    if (bpp == 1u) return vga.vram[a];
    if (bpp == 2u) return (uint32)vga.vram[a] | ((uint32)vga.vram[a + 1u] << 8);
    return (uint32)vga.vram[a] | ((uint32)vga.vram[a + 1u] << 8) |
           ((uint32)vga.vram[a + 2u] << 16) | ((uint32)vga.vram[a + 3u] << 24);
}

static uint32 s3_rop (uint8 mix, uint32 s, uint32 d)
{
    switch (mix & 0x0Fu) {
    case 0x00: return ~d;
    case 0x01: return 0u;
    case 0x02: return 0xFFFFFFFFu;
    case 0x03: return d;
    case 0x04: return ~s;
    case 0x05: return s ^ d;
    case 0x06: return ~(s ^ d);
    case 0x07: return s;
    case 0x08: return ~(s & d);
    case 0x09: return (~s) | d;
    case 0x0A: return s | (~d);
    case 0x0B: return s | d;
    case 0x0C: return s & d;
    case 0x0D: return (~s) & d;
    case 0x0E: return s & (~d);
    case 0x0F: return ~(s | d);
    default:   return s;
    }
}

static uint32 s3_mix_src (uint8 mix, uint32 cpu_pix, uint32 vram_pix)
{
    switch ((mix >> 5) & 3u) {
    case 0: return vga.s3_bkgd_color;
    case 1: return vga.s3_frgd_color;
    case 2: return cpu_pix;
    case 3: return vram_pix;
    default: return vga.s3_frgd_color;
    }
}

static void s3_plot (int32 x, int32 y, uint8 mix, uint32 cpu_pix, uint32 vram_pix,
                     uint32 bpp, uint32 pitch)
{
    if (!vga.vram)
        return;
    if (x < (int32)vga.s3_clip_l || x > (int32)vga.s3_clip_r ||
        y < (int32)vga.s3_clip_t || y > (int32)vga.s3_clip_b)
        return;
    if (x < 0 || y < 0)
        return;
    uint32 a = (uint32)y * pitch + (uint32)x * bpp;
    if (a + bpp > X86_VGA_VRAM_SIZE)
        return;

    uint32 mask_bpp = (bpp == 1u) ? 0xFFu : (bpp == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
    uint32 d = s3_vram_rd_pix (x, y, bpp, pitch);
    uint32 s = s3_mix_src (mix, cpu_pix, vram_pix);
    uint32 out = s3_rop (mix, s, d);

    /* Color compare (MULT_MISC bits 8..7): skip write on match if enabled */
    if (vga.s3_mult_misc & 0x0100u) {
        t_bool eq = ((out & mask_bpp) == (vga.s3_color_cmp & mask_bpp));
        if (((vga.s3_mult_misc & 0x0080u) != 0) ? eq : !eq)
            return;
    }

    uint32 wm = vga.s3_wrt_mask & mask_bpp;
    uint32 fin = (out & wm) | (d & ~wm);
    if (bpp == 1u) {
        vga.vram[a] = (uint8)(fin & 0xFFu);
    } else if (bpp == 2u) {
        vga.vram[a + 0u] = (uint8)(fin & 0xFFu);
        vga.vram[a + 1u] = (uint8)((fin >> 8) & 0xFFu);
    } else {
        vga.vram[a + 0u] = (uint8)(fin & 0xFFu);
        vga.vram[a + 1u] = (uint8)((fin >> 8) & 0xFFu);
        vga.vram[a + 2u] = (uint8)((fin >> 16) & 0xFFu);
        vga.vram[a + 3u] = (uint8)((fin >> 24) & 0xFFu);
    }
    vga.dirty = TRUE;
}

static void s3_pix_trans_wr (uint32 val, uint32 size)
{
    if (!vga.s3_xfer_active)
        return;
    uint32 bus = (vga.s3_xfer_cmd >> 9) & 3u;
    uint32 bus_bytes = (bus == 0u) ? 1u : (bus == 1u) ? 2u : 4u;
    /* [S3-TRIO64VP] §19.7 / §20.2: A 16- or 32-bit MMIO/IO write to PIX_TRANS
     * when CMD[10:9] selects a narrower bus width (8- or 16-bit) splits into
     * sequential little-endian bus-sized transfers so multi-row packed writes
     * (e.g. Win95 s3mm.drv streaming two 16-bit wide-glyph rows per DWORD) do
     * not drop the upper bytes and truncate >8px glyphs to half height. */
    if (size > bus_bytes) {
        for (uint32 off = 0; off < size && vga.s3_xfer_active; off += bus_bytes) {
            uint32 chunk = (bus_bytes == 1u) ? ((val >> (off * 8u)) & 0xFFu)
                                             : ((val >> (off * 8u)) & 0xFFFFu);
            s3_pix_trans_wr (chunk, bus_bytes);
        }
        return;
    }
    uint32 bpp = s3_bpp_bytes ();
    uint32 pitch = s3_pitch_bytes ();
    uint32 xbytes = size;

    /* [S3-TRIO64VP] §19.10: PIX_CNTL[7:6] = 10b selects CPU-data monochrome mix */
    t_bool mono = ((vga.s3_pix_cntl & 0x00C0u) == 0x0080u);
    if (mono) {
        t_bool bswap = (vga.s3_xfer_cmd & 0x1000u) != 0;
        uint8 bytes[4];
        if (xbytes == 1u) {
            bytes[0] = (uint8)(val & 0xFFu);
        } else if (xbytes == 2u) {
            if (bswap) { bytes[0] = (uint8)(val & 0xFFu); bytes[1] = (uint8)((val >> 8) & 0xFFu); }
            else       { bytes[0] = (uint8)((val >> 8) & 0xFFu); bytes[1] = (uint8)(val & 0xFFu); }
        } else {
            if (bswap) {
                bytes[0] = (uint8)(val & 0xFFu);
                bytes[1] = (uint8)((val >> 8) & 0xFFu);
                bytes[2] = (uint8)((val >> 16) & 0xFFu);
                bytes[3] = (uint8)((val >> 24) & 0xFFu);
            } else {
                bytes[0] = (uint8)((val >> 24) & 0xFFu);
                bytes[1] = (uint8)((val >> 16) & 0xFFu);
                bytes[2] = (uint8)((val >> 8) & 0xFFu);
                bytes[3] = (uint8)(val & 0xFFu);
            }
        }
        for (uint32 bi = 0; bi < xbytes && vga.s3_xfer_active; bi++) {
            uint8 bits = bytes[bi];
            for (int b = 7; b >= 0; b--) {
                uint8 mix = (bits & (1u << b)) ? (uint8)vga.s3_frgd_mix : (uint8)vga.s3_bkgd_mix;
                int32 px = vga.s3_xfer_x0 + (int32)vga.s3_xfer_col * vga.s3_xfer_dx;
                int32 py = vga.s3_xfer_y0 + (int32)vga.s3_xfer_row * vga.s3_xfer_dy;
                if (vga.s3_xfer_cmd & 0x0010u)
                    s3_plot (px, py, mix, vga.s3_frgd_color, 0u, bpp, pitch);
                if (++vga.s3_xfer_col >= vga.s3_xfer_w) {
                    vga.s3_xfer_col = 0;
                    if (++vga.s3_xfer_row >= vga.s3_xfer_h) {
                        vga.s3_xfer_active = FALSE;
                        vga.s3_cur_y = vga.s3_xfer_y0 + (int32)vga.s3_xfer_h * vga.s3_xfer_dy;
                    }
                    return; /* Discard remaining padding bits on this scanline */
                }
            }
        }
        return;
    }

    /* Direct color CPU-to-Screen pixel transfer */
    uint32 npix = (xbytes >= bpp) ? (xbytes / bpp) : 1u;
    for (uint32 i = 0; i < npix && vga.s3_xfer_active; i++) {
        uint32 pix = (bpp == 1u) ? ((val >> (i * 8u)) & 0xFFu) :
                     (bpp == 2u) ? ((val >> (i * 16u)) & 0xFFFFu) : val;
        int32 px = vga.s3_xfer_x0 + (int32)vga.s3_xfer_col * vga.s3_xfer_dx;
        int32 py = vga.s3_xfer_y0 + (int32)vga.s3_xfer_row * vga.s3_xfer_dy;
        if (vga.s3_xfer_cmd & 0x0010u)
            s3_plot (px, py, (uint8)vga.s3_frgd_mix, pix, 0u, bpp, pitch);
        if (++vga.s3_xfer_col >= vga.s3_xfer_w) {
            vga.s3_xfer_col = 0;
            if (++vga.s3_xfer_row >= vga.s3_xfer_h) {
                vga.s3_xfer_active = FALSE;
                vga.s3_cur_y = vga.s3_xfer_y0 + (int32)vga.s3_xfer_h * vga.s3_xfer_dy;
            }
            return; /* Scanline ends on word boundary */
        }
    }
}

static void s3_exec_cmd (uint16 cmd)
{
    vga.s3_cmd = cmd;
    vga.s3_xfer_active = FALSE;
    vga.s3_ge_ops++;
    uint32 type = (cmd >> 13) & 7u;
    uint32 bpp = s3_bpp_bytes ();
    uint32 pitch = s3_pitch_bytes ();
    int32 dx = (cmd & 0x0020u) ? 1 : -1;
    int32 dy = (cmd & 0x0080u) ? 1 : -1;
    uint32 w = (uint32)(vga.s3_maj_axis & 0x0FFFu) + 1u;
    uint32 h = (uint32)(vga.s3_min_axis & 0x0FFFu) + 1u;

    if (type == 0u)
        return;

    /* CPU->Screen image/text transfer (WAIT bit 8 set) */
    if (cmd & 0x0100u) {
        vga.s3_xfer_active = TRUE;
        vga.s3_xfer_cmd = cmd;
        vga.s3_xfer_x0  = vga.s3_cur_x;
        vga.s3_xfer_y0  = vga.s3_cur_y;
        vga.s3_xfer_col = 0;
        vga.s3_xfer_row = 0;
        vga.s3_xfer_w   = w;
        vga.s3_xfer_h   = (type == 1u) ? 1u : h;
        vga.s3_xfer_dx  = dx;
        vga.s3_xfer_dy  = dy;
        return;
    }

    if (type == 1u) { /* Draw Line (Radial or Bresenham) */
        int32 x = vga.s3_cur_x;
        int32 y = vga.s3_cur_y;
        uint32 cnt = (cmd & 0x0004u) ? (w - 1u) : w; /* LASTPIX omits final pixel */
        if (cmd & 0x0008u) { /* Radial */
            static const int32 rdx[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
            static const int32 rdy[8] = { 0, -1, -1, -1, 0, 1, 1, 1 };
            uint32 dir = (cmd >> 5) & 7u;
            for (uint32 i = 0; i < cnt; i++) {
                if (cmd & 0x0010u)
                    s3_plot (x, y, (uint8)vga.s3_frgd_mix, 0u, 0u, bpp, pitch);
                x += rdx[dir];
                y += rdy[dir];
            }
        } else { /* Bresenham */
            int32 err = s3_sext13 ((uint32)vga.s3_err_term);
            int32 ax  = s3_sext13 ((uint32)vga.s3_dest_y);
            int32 dia = s3_sext13 ((uint32)vga.s3_dest_x);
            t_bool ymaj = (cmd & 0x0040u) != 0;
            for (uint32 i = 0; i < cnt; i++) {
                if (cmd & 0x0010u)
                    s3_plot (x, y, (uint8)vga.s3_frgd_mix, 0u, 0u, bpp, pitch);
                if (err >= 0) {
                    err += dia;
                    x += dx;
                    y += dy;
                } else {
                    err += ax;
                    if (ymaj) y += dy;
                    else      x += dx;
                }
            }
            vga.s3_err_term = err;
        }
        vga.s3_cur_x = x;
        vga.s3_cur_y = y;
        return;
    }

    if (type == 2u || type == 3u) { /* Rectangle Fill */
        for (uint32 r = 0; r < h; r++) {
            int32 py = vga.s3_cur_y + (int32)r * dy;
            for (uint32 c = 0; c < w; c++) {
                int32 px = vga.s3_cur_x + (int32)c * dx;
                if (cmd & 0x0010u)
                    s3_plot (px, py, (uint8)vga.s3_frgd_mix, 0u, 0u, bpp, pitch);
            }
        }
        vga.s3_cur_y += (int32)h * dy;
        return;
    }

    if (type == 6u) { /* Screen-to-Screen BitBlt */
        /* [S3-TRIO64VP] §19.10: PIX_CNTL[7:6] = 11b selects VRAM-data monochrome mix */
        t_bool vram_mono = ((vga.s3_pix_cntl & 0x00C0u) == 0x00C0u);
        for (uint32 r = 0; r < h; r++) {
            int32 sy = vga.s3_cur_y + (int32)r * dy;
            int32 ty = vga.s3_dest_y + (int32)r * dy;
            for (uint32 c = 0; c < w; c++) {
                int32 sx = vga.s3_cur_x + (int32)c * dx;
                int32 tx = vga.s3_dest_x + (int32)c * dx;
                uint32 sp = s3_vram_rd_pix (sx, sy, bpp, pitch);
                uint8 mix = (uint8)vga.s3_frgd_mix;
                if (vram_mono)
                    mix = (sp & vga.s3_rd_mask) ? (uint8)vga.s3_frgd_mix : (uint8)vga.s3_bkgd_mix;
                if (cmd & 0x0010u)
                    s3_plot (tx, ty, mix, 0u, sp, bpp, pitch);
            }
        }
        vga.s3_cur_y  += (int32)h * dy;
        vga.s3_dest_y += (int32)h * dy;
        return;
    }

    if (type == 7u) { /* Pattern Fill (8x8 VRAM pattern tile at CUR_X, CUR_Y -> DESTX, DESTY) */
        /* [S3-TRIO64VP] §19.12: Index within [CUR_X..CUR_X+7] x [CUR_Y..CUR_Y+7]
         * preserving screen modulo-8 phase. When CUR_Y is not 8-aligned (e.g.
         * Win2K s3.dll at 1280x1024x16 in 4 MB VRAM placing the tile at Y=1630..1637
         * because 4194304/2560 = 1638 rows), masking CUR_Y with ~7 reads rows
         * 1624..1629 (blank VRAM) and leaves 6-of-8 scanlines black. */
        int32 pat_x0 = vga.s3_cur_x;
        int32 pat_y0 = vga.s3_cur_y;
        t_bool vram_mono = ((vga.s3_pix_cntl & 0x00C0u) == 0x00C0u);
        for (uint32 r = 0; r < h; r++) {
            int32 ty = vga.s3_dest_y + (int32)r * dy;
            int32 py = pat_y0 + ((ty - pat_y0) & 7);
            for (uint32 c = 0; c < w; c++) {
                int32 tx = vga.s3_dest_x + (int32)c * dx;
                int32 px = pat_x0 + ((tx - pat_x0) & 7);
                uint32 sp = s3_vram_rd_pix (px, py, bpp, pitch);
                uint8 mix = (uint8)vga.s3_frgd_mix;
                if (vram_mono)
                    mix = (sp & vga.s3_rd_mask) ? (uint8)vga.s3_frgd_mix : (uint8)vga.s3_bkgd_mix;
                if (cmd & 0x0010u)
                    s3_plot (tx, ty, mix, 0u, sp, bpp, pitch);
            }
        }
        vga.s3_dest_y += (int32)h * dy;
        return;
    }
}

static void s3_set_color32 (uint32 *reg, uint32 val, uint32 size)
{
    if (size == 4u) {
        *reg = val;
        vga.s3_color32_hi = FALSE;
    } else if (vga.s3_mult_misc & 0x0010u) {
        if (!vga.s3_color32_hi)
            *reg = (*reg & 0xFFFF0000u) | (val & 0xFFFFu);
        else
            *reg = (*reg & 0x0000FFFFu) | ((val & 0xFFFFu) << 16);
        vga.s3_color32_hi = !vga.s3_color32_hi;
    } else {
        *reg = val & 0xFFFFu;
    }
}

static t_bool s3_ge_io_rd (uint16 port, uint32 size, uint32 *val)
{
    (void)size;
    switch (port) {
    case 0x42E8u: *val = 0x0000u; return TRUE;          /* SUBSYS_STAT */
    case 0x4AE8u: *val = vga.s3_advfunc; return TRUE;   /* ADVFUNC_CNTL */
    case 0x82E8u: *val = (uint32)(vga.s3_cur_y & 0x0FFFu); return TRUE;
    case 0x86E8u: *val = (uint32)(vga.s3_cur_x & 0x0FFFu); return TRUE;
    case 0x9AE8u: *val = 0x0400u; return TRUE;          /* GP_STAT: AE=1 (all FIFO empty), GE idle [S3-TRIO64VP] §20.1 */
    case 0x9AE9u: *val = 0x04u;   return TRUE;          /* GP_STAT high byte: AE=1 */
    case 0xA2E8u: *val = vga.s3_bkgd_color; return TRUE;
    case 0xA6E8u: *val = vga.s3_frgd_color; return TRUE;
    case 0xAAE8u: *val = vga.s3_wrt_mask; return TRUE;
    case 0xAEE8u: *val = vga.s3_rd_mask; return TRUE;
    case 0xB2E8u: *val = vga.s3_color_cmp; return TRUE;
    case 0xB6E8u: *val = vga.s3_bkgd_mix; return TRUE;
    case 0xBAE8u: *val = vga.s3_frgd_mix; return TRUE;
    case 0xBEE8u: {
        uint32 sel = vga.s3_read_sel & 7u;
        if (sel == 0u)      *val = vga.s3_min_axis;
        else if (sel == 1u) *val = vga.s3_clip_t;
        else if (sel == 2u) *val = vga.s3_clip_l;
        else if (sel == 3u) *val = vga.s3_clip_b;
        else if (sel == 4u) *val = vga.s3_clip_r;
        else if (sel == 5u) *val = vga.s3_pix_cntl;
        else if (sel == 6u) *val = vga.s3_mult_misc2;
        else                *val = vga.s3_mult_misc;
        return TRUE;
    }
    case 0xE2E8u:
    case 0xE2EAu: *val = 0u; return TRUE;
    default: return FALSE;
    }
}

static t_bool s3_ge_io_wr (uint16 port, uint32 val, uint32 size)
{
    switch (port) {
    case 0x42E8u: /* SUBSYS_CNTL */
        vga.s3_subsys_cntl = (uint16)(val & 0xFFFFu);
        if ((val & 0xC000u) == 0x8000u) {
            vga.s3_xfer_active = FALSE;
            vga.s3_color32_hi = FALSE;
        }
        return TRUE;
    case 0x4AE8u: vga.s3_advfunc = (uint16)(val & 0xFFFFu); vga.dirty = TRUE; return TRUE;
    case 0x82E8u: vga.s3_cur_y = s3_coord_y (val); return TRUE;
    case 0x86E8u: vga.s3_cur_x = s3_sext12 (val); return TRUE;
    case 0x8AE8u: vga.s3_dest_y = s3_coord_y (val); return TRUE;
    case 0x8EE8u: vga.s3_dest_x = s3_sext12 (val); return TRUE;
    case 0x92E8u: vga.s3_err_term = s3_sext13 (val); return TRUE;
    case 0x96E8u: vga.s3_maj_axis = (uint16)(val & 0x0FFFu); return TRUE;
    case 0x9AE8u: s3_exec_cmd ((uint16)(val & 0xFFFFu)); return TRUE;
    case 0x9EE8u: return TRUE; /* SHORT_STROKE */
    case 0xA2E8u: s3_set_color32 (&vga.s3_bkgd_color, val, size); return TRUE;
    case 0xA6E8u: s3_set_color32 (&vga.s3_frgd_color, val, size); return TRUE;
    case 0xAAE8u: s3_set_color32 (&vga.s3_wrt_mask, val, size); return TRUE;
    case 0xAEE8u: s3_set_color32 (&vga.s3_rd_mask, val, size); return TRUE;
    case 0xB2E8u: s3_set_color32 (&vga.s3_color_cmp, val, size); return TRUE;
    case 0xB6E8u: vga.s3_bkgd_mix = (uint16)(val & 0xFFFFu); return TRUE;
    case 0xBAE8u: vga.s3_frgd_mix = (uint16)(val & 0xFFFFu); return TRUE;
    case 0xBEE8u: {
        uint32 idx = (val >> 12) & 0x0Fu;
        uint16 dat = (uint16)(val & 0x0FFFu);
        if (idx == 0x0u)      vga.s3_min_axis = dat;
        else if (idx == 0x1u) vga.s3_clip_t = dat;
        else if (idx == 0x2u) vga.s3_clip_l = dat;
        else if (idx == 0x3u) vga.s3_clip_b = dat;
        else if (idx == 0x4u) vga.s3_clip_r = dat;
        else if (idx == 0xAu) vga.s3_pix_cntl = dat;
        else if (idx == 0xDu) vga.s3_mult_misc2 = dat;
        else if (idx == 0xEu) { vga.s3_mult_misc = dat; vga.s3_color32_hi = FALSE; }
        else if (idx == 0xFu) vga.s3_read_sel = dat;
        return TRUE;
    }
    case 0xE2E8u:
    case 0xE2EAu:
        s3_pix_trans_wr (val, size);
        return TRUE;
    default:
        return FALSE;
    }
}

static t_bool vga_kbd_io_rd (uint16 port, uint32 size, uint32 *val);
static t_bool vga_kbd_io_wr (uint16 port, uint32 val, uint32 size);

/* S3 Trio64V+ Packed MMIO (0x8100..0x814C) + Classic MMIO (0x82E8..0xE2E8) */
static t_bool s3_mmio_rd (uint32 off, uint32 size, uint32 *val)
{
    if (off < 0x8000u) { *val = 0u; return TRUE; }
    if (off >= 0x83B0u && off <= 0x83DFu) {
        uint16 p = (uint16)(0x0300u | (off & 0xFFu));
        return vga_kbd_io_rd (p, size, val);
    }
    if (off == 0x8504u) { *val = 0x0000u; return TRUE; }
    if (off == 0x850Cu) { *val = vga.s3_advfunc; return TRUE; }
    if (off == 0x8100u) { *val = (uint32)(vga.s3_cur_y & 0xFFFFu) | ((uint32)(vga.s3_cur_x & 0xFFFFu) << 16); return TRUE; }
    if (off == 0x8118u) { *val = 0x0400u; return TRUE; } /* GP_STAT: AE=1 (all FIFO empty), GE idle */
    if (off == 0x8119u) { *val = 0x04u;   return TRUE; } /* GP_STAT high byte: AE=1 */
    if (s3_ge_io_rd ((uint16)(off & 0xFFFFu), size, val))
        return TRUE;
    *val = 0u;
    return TRUE;
}

static t_bool s3_mmio_wr (uint32 off, uint32 val, uint32 size)
{
    if (off < 0x8000u) {
        s3_pix_trans_wr (val, size);
        return TRUE;
    }
    if (off >= 0x83B0u && off <= 0x83DFu) {
        uint16 p = (uint16)(0x0300u | (off & 0xFFu));
        return vga_kbd_io_wr (p, val, size);
    }
    if (off == 0x8504u) return s3_ge_io_wr (0x42E8u, val, size);
    if (off == 0x850Cu) return s3_ge_io_wr (0x4AE8u, val, size);
    /* Trio64V+ Packed Enhanced Registers (0x8100..0x814A) [S3-TRIO64VP] §20.2 */
    switch (off) {
    case 0x8100u:
        vga.s3_cur_y = s3_coord_y (val);
        if (size == 4u) vga.s3_cur_x = s3_sext12 (val >> 16);
        return TRUE;
    case 0x8102u: vga.s3_cur_x = s3_sext12 (val); return TRUE;
    case 0x8108u:
        vga.s3_dest_y = s3_coord_y (val);
        if (size == 4u) vga.s3_dest_x = s3_sext12 (val >> 16);
        return TRUE;
    case 0x810Au: vga.s3_dest_x = s3_sext12 (val); return TRUE;
    case 0x8110u: vga.s3_err_term = s3_sext13 (val); return TRUE;
    case 0x8114u: vga.s3_maj_axis = (uint16)(val & 0x0FFFu); return TRUE;
    case 0x8118u: s3_exec_cmd ((uint16)(val & 0xFFFFu)); return TRUE;
    case 0x811Cu: return TRUE; /* SHORT_STROKE */
    case 0x8120u: vga.s3_bkgd_color = val; return TRUE;
    case 0x8124u: vga.s3_frgd_color = val; return TRUE;
    case 0x8128u: vga.s3_wrt_mask = val; return TRUE;
    case 0x812Cu: vga.s3_rd_mask = val; return TRUE;
    case 0x8130u: vga.s3_color_cmp = val; return TRUE;
    case 0x8134u:
        vga.s3_bkgd_mix = (uint16)(val & 0xFFFFu);
        if (size == 4u) vga.s3_frgd_mix = (uint16)((val >> 16) & 0xFFFFu);
        return TRUE;
    case 0x8136u: vga.s3_frgd_mix = (uint16)(val & 0xFFFFu); return TRUE;
    case 0x8138u:
        vga.s3_clip_t = (uint16)(val & 0x0FFFu);
        if (size == 4u) vga.s3_clip_l = (uint16)((val >> 16) & 0x0FFFu);
        return TRUE;
    case 0x813Au: vga.s3_clip_l = (uint16)(val & 0x0FFFu); return TRUE;
    case 0x813Cu:
        vga.s3_clip_b = (uint16)(val & 0x0FFFu);
        if (size == 4u) vga.s3_clip_r = (uint16)((val >> 16) & 0x0FFFu);
        return TRUE;
    case 0x813Eu: vga.s3_clip_r = (uint16)(val & 0x0FFFu); return TRUE;
    case 0x8140u:
        vga.s3_pix_cntl = (uint16)(val & 0x0FFFu);
        if (size == 4u) vga.s3_mult_misc2 = (uint16)((val >> 16) & 0x0FFFu);
        return TRUE;
    case 0x8142u: vga.s3_mult_misc2 = (uint16)(val & 0x0FFFu); return TRUE;
    case 0x8144u:
        vga.s3_mult_misc = (uint16)(val & 0x0FFFu);
        vga.s3_color32_hi = FALSE;
        if (size == 4u) vga.s3_read_sel = (uint16)((val >> 16) & 0x0FFFu);
        return TRUE;
    case 0x8146u: vga.s3_read_sel = (uint16)(val & 0x0FFFu); return TRUE;
    case 0x8148u:
        vga.s3_min_axis = (uint16)(val & 0x0FFFu);
        if (size == 4u) vga.s3_maj_axis = (uint16)((val >> 16) & 0x0FFFu);
        return TRUE;
    case 0x814Au: vga.s3_maj_axis = (uint16)(val & 0x0FFFu); return TRUE;
    default:
        break;
    }
    return s3_ge_io_wr ((uint16)(off & 0xFFFFu), val, size);
}

static t_bool vga_kbd_io_rd (uint16 port, uint32 size, uint32 *val)
{
    /* S3 Trio64V+ 8514/A Enhanced 2D ports (0x42E8..0xE2EA, incl. GP_STAT hi byte 0x9AE9) */
    if ((port & 0x03FFu) == 0x02E8u || port == 0x9AE9u || port == 0xE2EAu) {
        if (s3_ge_io_rd (port, size, val))
            return TRUE;
    }
    /* Native 16-bit Bochs VBE Dispi ports (0x01CE / 0x01CF).
     * Restrict to 16-bit accesses so Win95 DETECTMACH32 8-bit ATI probes
     * on 0x01CE/0x01CF read 0xFF instead of misidentifying an ATI Mach32. */
    if (size == 2u && port == 0x01CEu) {
        *val = vga.vbe_idx;
        return TRUE;
    }
    if (size == 2u && port == 0x01CFu) {
        if (vga.vbe_idx == VBE_DISPI_INDEX_ID)
            *val = VBE_DISPI_ID5;
        else if (vga.vbe_idx == VBE_DISPI_INDEX_VIDEO_MEM64K)
            *val = (uint16)(X86_VGA_VRAM_SIZE / 65536u);
        else if (vga.vbe_idx < 16u)
            *val = vga.vbe_reg[vga.vbe_idx];
        else
            *val = 0;
        return TRUE;
    }
    /* Split 16-bit VGA port reads across port and port+1 */
    if (size == 2u) {
        uint8 lo = 0, hi = 0;
        if (!vga_kbd_io_rd8 (port, &lo))
            return FALSE;
        (void)vga_kbd_io_rd8 ((uint16)(port + 1u), &hi);
        *val = (uint32)lo | ((uint32)hi << 8);
        return TRUE;
    }
    uint8 b = 0;
    if (!vga_kbd_io_rd8 (port, &b))
        return FALSE;
    *val = b;
    return TRUE;
}

static t_bool vga_kbd_io_wr (uint16 port, uint32 val, uint32 size)
{
    /* S3 Trio64V+ 8514/A Enhanced 2D ports (0x42E8..0xE2EA) */
    if ((port & 0x03FFu) == 0x02E8u || port == 0xE2EAu) {
        if (s3_ge_io_wr (port, val, size))
            return TRUE;
    }
    /* Native 16-bit Bochs VBE Dispi ports (0x01CE / 0x01CF) */
    if (size == 2u && port == 0x01CEu) {
        vga.vbe_idx = (uint16)(val & 0xFFFFu);
        return TRUE;
    }
    if (size == 2u && port == 0x01CFu) {
        uint16 v16 = (uint16)(val & 0xFFFFu);
        if (vga.vbe_idx < 16u)
            vga.vbe_reg[vga.vbe_idx] = v16;
        if (vga.vbe_idx == VBE_DISPI_INDEX_ENABLE)
            vbe_update_mode ();
        else if (vga.vbe_idx == VBE_DISPI_INDEX_BANK)
            vga.svga_bank = v16;
        return TRUE;
    }
    /*
     * 16-bit OUT DX, AX to VGA index ports (0x3C4/0x3CE/0x3D4) writes AL to
     * the index register and AH to the data register (port+1). Both BIOS
     * mode-set tables and Windows 95 VGA.DRV rely on this atomically.
     */
    if (size == 2u) {
        if (!vga_kbd_io_wr8 (port, (uint8)(val & 0xFFu)))
            return FALSE;
        (void)vga_kbd_io_wr8 ((uint16)(port + 1u), (uint8)((val >> 8) & 0xFFu));
        return TRUE;
    }
    return vga_kbd_io_wr8 (port, (uint8)(val & 0xFFu));
}

/* =========================================================================
 * VGA Planar (4-plane Graphics Controller) & Linear Framebuffer Memory
 * ========================================================================= */
static uint8 vga_planar_rd8 (uint32 off)
{
    if (!vga.vram || off >= 0x10000u)
        return 0xFFu;
    vga.latch[0] = vga.vram[0x00000u + off];
    vga.latch[1] = vga.vram[0x10000u + off];
    vga.latch[2] = vga.vram[0x20000u + off];
    vga.latch[3] = vga.vram[0x30000u + off];
    if (vga.gc[5] & 0x08u) {
        /* Read Mode 1: Color Compare against GC[2] masked by GC[7] */
        uint8 cc  = vga.gc[2] & 0x0Fu;
        uint8 cdc = vga.gc[7] & 0x0Fu;
        uint8 res = 0xFFu;
        for (int p = 0; p < 4; p++) {
            if (cdc & (1u << p)) {
                uint8 cmp = (cc & (1u << p)) ? 0xFFu : 0x00u;
                res &= (uint8)~(vga.latch[p] ^ cmp);
            }
        }
        return res;
    }
    /* Read Mode 0: Read Map Select GC[4] */
    return vga.latch[vga.gc[4] & 3u];
}

static void vga_planar_wr8 (uint32 off, uint8 val)
{
    if (!vga.vram || off >= 0x10000u)
        return;
    uint8 wm  = vga.gc[5] & 3u;
    uint8 mm  = vga.seq[2] & 0x0Fu;
    uint8 bm  = vga.gc[8];
    uint8 rot = vga.gc[3] & 7u;
    uint8 alu = (vga.gc[3] >> 3) & 3u;
    uint8 sr  = vga.gc[0];
    uint8 esr = vga.gc[1];
    uint8 rv  = (rot == 0) ? val : (uint8)((val >> rot) | (val << (8u - rot)));

    for (int p = 0; p < 4; p++) {
        if (!(mm & (1u << p)))
            continue;
        uint8 out;
        if (wm == 1u) {
            out = vga.latch[p];
        } else {
            uint8 src;
            uint8 mask = bm;
            if (wm == 0u) {
                src = (esr & (1u << p)) ? ((sr & (1u << p)) ? 0xFFu : 0x00u) : rv;
            } else if (wm == 2u) {
                src = (val & (1u << p)) ? 0xFFu : 0x00u;
            } else { /* Write Mode 3 */
                mask = (uint8)(bm & rv);
                src = (sr & (1u << p)) ? 0xFFu : 0x00u;
            }
            if (alu == 1u)      src &= vga.latch[p];
            else if (alu == 2u) src |= vga.latch[p];
            else if (alu == 3u) src ^= vga.latch[p];
            out = (uint8)((src & mask) | (vga.latch[p] & (uint8)~mask));
        }
        vga.vram[(uint32)p * 0x10000u + off] = out;
    }
    vga.dirty = TRUE;
}

static t_bool vga_is_linear_banked (void)
{
    if (vga.vbe_enabled && vga.vbe_bpp >= 8u)
        return TRUE;
    if (vga.seq[4] & 0x08u)     /* Chain-4 (Mode 13h / packed 256-color) */
        return TRUE;
    if (vga.crtc[0x31] & 0x09u) /* S3 enhanced memory mapping / bank */
        return TRUE;
    return FALSE;
}

static t_bool vga_mem_rd (uint32 paddr, uint32 size, uint32 *val)
{
    uint32 lfb = vga.lfb_base ? vga.lfb_base : X86_VGA_LFB_BASE;
    /* S3 Trio64V+ New MMIO window at LFB + 16 MB (CR53 bit 3) */
    if ((vga.crtc[0x53] & 0x08u) && paddr >= (lfb + 0x01000000u) && paddr < (lfb + 0x01010000u))
        return s3_mmio_rd (paddr - (lfb + 0x01000000u), size, val);
    if (paddr >= lfb && paddr < (lfb + X86_VGA_VRAM_SIZE)) {
        uint32 off = paddr - lfb;
        if (!vga.vram) { *val = 0xFFu; return TRUE; }
        if (size == 4u && off + 3u < X86_VGA_VRAM_SIZE) {
            *val = (uint32)vga.vram[off] | ((uint32)vga.vram[off + 1u] << 8) |
                   ((uint32)vga.vram[off + 2u] << 16) | ((uint32)vga.vram[off + 3u] << 24);
        } else if (size == 2u && off + 1u < X86_VGA_VRAM_SIZE) {
            *val = (uint32)vga.vram[off] | ((uint32)vga.vram[off + 1u] << 8);
        } else {
            *val = vga.vram[off];
        }
        return TRUE;
    }
    if (paddr < 0xA0000u || paddr >= 0xC0000u)
        return FALSE;

    /* S3 Legacy MMIO at 0xA0000..0xAFFFF (CR53 bit 4) */
    if ((vga.crtc[0x53] & 0x10u) && paddr < 0xB0000u)
        return s3_mmio_rd (paddr - 0xA0000u, size, val);

    if (paddr >= 0xB8000u && !(vga.gc[6] & 0x01u) && !vga.vbe_enabled) {
        uint32 o = paddr - 0xB8000u;
        uint32 r = 0;
        for (uint32 i = 0; i < size && o + i < sizeof (vga.text_ram); i++)
            r |= (uint32)vga.text_ram[o + i] << (i * 8u);
        *val = r;
        return TRUE;
    }
    if (paddr < 0xB0000u) {
        uint32 off = paddr - 0xA0000u;
        vga.a000_wr_cnt++;
        if (vga_is_linear_banked ()) {
            uint32 a = (vga.svga_bank << 16) + off;
            uint32 r = 0;
            for (uint32 i = 0; i < size; i++) {
                uint8 b = (vga.vram && a + i < X86_VGA_VRAM_SIZE) ? vga.vram[a + i] : 0xFFu;
                r |= (uint32)b << (i * 8u);
            }
            *val = r;
            return TRUE;
        }
        uint32 r = 0;
        for (uint32 i = 0; i < size; i++)
            r |= (uint32)vga_planar_rd8 (off + i) << (i * 8u);
        *val = r;
        return TRUE;
    }
    *val = 0xFFu;
    return TRUE;
}

/* [P3] Lockless direct-LFB pointer fast path: returns host pointer into vga.vram
 * when [paddr, paddr + size) lies wholly within the linear framebuffer window. */
uint8 *x86_vga_lfb_direct (uint32 paddr, uint32 size, t_bool is_write)
{
    uint32 lfb = vga.lfb_base ? vga.lfb_base : X86_VGA_LFB_BASE;
    if (!vga.vram || paddr < lfb || size == 0u || size > X86_VGA_VRAM_SIZE)
        return NULL;
    uint32 off = paddr - lfb;
    if (off > (X86_VGA_VRAM_SIZE - size))
        return NULL;
    if (is_write)
        vga.dirty = TRUE;
    return vga.vram + off;
}

static t_bool vga_mem_wr (uint32 paddr, uint32 val, uint32 size)
{
    uint32 lfb = vga.lfb_base ? vga.lfb_base : X86_VGA_LFB_BASE;
    /* S3 Trio64V+ New MMIO window at LFB + 16 MB (CR53 bit 3) */
    if ((vga.crtc[0x53] & 0x08u) && paddr >= (lfb + 0x01000000u) && paddr < (lfb + 0x01010000u))
        return s3_mmio_wr (paddr - (lfb + 0x01000000u), val, size);
    if (paddr >= lfb && paddr < (lfb + X86_VGA_VRAM_SIZE)) {
        uint32 off = paddr - lfb;
        if (!vga.vram) return TRUE;
        if (size == 4u && off + 3u < X86_VGA_VRAM_SIZE) {
            vga.vram[off + 0u] = (uint8)(val & 0xFFu);
            vga.vram[off + 1u] = (uint8)((val >> 8) & 0xFFu);
            vga.vram[off + 2u] = (uint8)((val >> 16) & 0xFFu);
            vga.vram[off + 3u] = (uint8)((val >> 24) & 0xFFu);
        } else if (size == 2u && off + 1u < X86_VGA_VRAM_SIZE) {
            vga.vram[off + 0u] = (uint8)(val & 0xFFu);
            vga.vram[off + 1u] = (uint8)((val >> 8) & 0xFFu);
        } else {
            vga.vram[off] = (uint8)(val & 0xFFu);
        }
        vga.dirty = TRUE;
        return TRUE;
    }
    if (paddr < 0xA0000u || paddr >= 0xC0000u)
        return FALSE;

    /* S3 Legacy MMIO at 0xA0000..0xAFFFF (CR53 bit 4) */
    if ((vga.crtc[0x53] & 0x10u) && paddr < 0xB0000u)
        return s3_mmio_wr (paddr - 0xA0000u, val, size);

    if (paddr >= 0xB8000u && !(vga.gc[6] & 0x01u) && !vga.vbe_enabled) {
        uint32 o = paddr - 0xB8000u;
        for (uint32 i = 0; i < size && o + i < sizeof (vga.text_ram); i++)
            vga.text_ram[o + i] = (uint8)((val >> (i * 8u)) & 0xFFu);
        vga.dirty = TRUE;
        return TRUE;
    }
    if (paddr < 0xB0000u) {
        uint32 off = paddr - 0xA0000u;
        vga.a000_wr_cnt++;
        if (vga_is_linear_banked ()) {
            uint32 a = (vga.svga_bank << 16) + off;
            for (uint32 i = 0; i < size; i++) {
                if (vga.vram && a + i < X86_VGA_VRAM_SIZE)
                    vga.vram[a + i] = (uint8)((val >> (i * 8u)) & 0xFFu);
            }
            vga.dirty = TRUE;
            return TRUE;
        }
        for (uint32 i = 0; i < size; i++)
            vga_planar_wr8 (off + i, (uint8)((val >> (i * 8u)) & 0xFFu));
        return TRUE;
    }
    return TRUE;
}

static const X86_PERIPH_OPS vga_kbd_ops = {
    "VGA+i8042",
    vga_kbd_io_rd,
    vga_kbd_io_wr,
    vga_mem_rd,
    vga_mem_wr,
    vga_kbd_reset
};

void x86_vga_kbd_register (void)
{
    x86_register_periph (&vga_kbd_ops);
}

/* Public helper for i8042 keyboard scancode injection */
void x86_kbd_enqueue (uint8 scancode, t_bool aux)
{
    kbd_q_push (scancode, aux);
}

/* IBM PC Set-1 XT scancode lookup for ASCII 0x20..0x7E (bit 7 = needs Shift) */
static uint8 ascii_to_xt (uint8 ch)
{
    static const uint8 map[95] = {
        /* 20..2F: sp ! " # $ % & ' ( ) * + , - . / */
        0x39, 0x82, 0xA8, 0x84, 0x85, 0x86, 0x88, 0x28,
        0x8A, 0x8B, 0x89, 0x8D, 0x33, 0x0C, 0x34, 0x35,
        /* 30..3F: 0..9 : ; < = > ? */
        0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x09, 0x0A, 0xA7, 0x27, 0xB3, 0x0D, 0xB4, 0xB5,
        /* 40..4F: @ A..O */
        0x83, 0x9E, 0xB0, 0xAE, 0xA0, 0x92, 0xA1, 0xA2,
        0xA3, 0x97, 0xA4, 0xA5, 0xA6, 0xB2, 0xB1, 0x98,
        /* 50..5F: P..Z [ \ ] ^ _ */
        0x99, 0x90, 0x93, 0x9F, 0x94, 0x96, 0xAF, 0x91,
        0xAD, 0x95, 0xAC, 0x1A, 0x2B, 0x1B, 0x87, 0x8C,
        /* 60..6F: ` a..o */
        0x29, 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22,
        0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18,
        /* 70..7E: p..z { | } ~ */
        0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11,
        0x2D, 0x15, 0x2C, 0x9A, 0xAB, 0x9B, 0xA9
    };
    if (ch == '\r' || ch == '\n') return 0x1Cu;
    if (ch == '\b' || ch == 0x7Fu) return 0x0Eu;
    if (ch == '\t') return 0x0Fu;
    if (ch == 0x1Bu) return 0x01u;
    if (ch >= 0x20u && ch <= 0x7Eu)
        return map[ch - 0x20u];
    return 0;
}

void x86_kbd_inject_ascii (uint8 ch)
{
    uint8 code = ascii_to_xt (ch);
    if (code == 0)
        return;
    t_bool shift = (code & 0x80u) != 0;
    uint8 sc = code & 0x7Fu;
    if (shift) kbd_pace_push (0x2Au);       /* Left Shift make */
    kbd_pace_push (sc);                     /* Key make */
    kbd_pace_push ((uint8)(sc | 0x80u));    /* Key break */
    if (shift) kbd_pace_push (0xAAu);       /* Left Shift break */
}

/* SET VGA TYPE=<text> : inject keystrokes (\n \r \s \t \e \b \d \u \l \i \aX \\) */
static void x86_kbd_inject_ctrl_esc (void)
{
    kbd_pace_push (0x1Du); kbd_pace_push (0x01u);   /* Ctrl+Esc (Start Menu) */
    kbd_pace_push (0x81u); kbd_pace_push (0x9Du);
}

static void x86_kbd_inject_cad (void)
{
    /* Ctrl+Alt+Del (keypad Del, set-1 0x53): Win95 Close Program
     * task list / NT4 Secure Attention Sequence for headless probes. */
    kbd_pace_push (0x1Du); kbd_pace_push (0x38u); kbd_pace_push (0x53u);
    kbd_pace_push (0xD3u); kbd_pace_push (0xB8u); kbd_pace_push (0x9Du);
}

t_stat x86_vga_set_type (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    if (!cptr)
        return SCPE_ARG;
    for (const char *p = cptr; *p; p++) {
        if (*p == '\\' && (p[1] == 'n' || p[1] == 'N' || p[1] == 'r' || p[1] == 'R')) {
            x86_kbd_inject_ascii ('\r');
            p++;
        } else if (*p == '\\' && (p[1] == 's' || p[1] == 'S')) {
            x86_kbd_inject_ascii (' ');
            p++;
        } else if (*p == '\\' && (p[1] == 't' || p[1] == 'T')) {
            x86_kbd_inject_ascii ('\t');
            p++;
        } else if (*p == '\\' && (p[1] == 'e' || p[1] == 'E')) {
            x86_kbd_inject_ascii (0x1Bu);
            p++;
        } else if (*p == '\\' && (p[1] == 'b' || p[1] == 'B')) {
            x86_kbd_inject_ascii ('\b');
            p++;
        } else if (*p == '\\' && (p[1] == 'd' || p[1] == 'D')) {
            kbd_pace_push (0x50u); kbd_pace_push (0xD0u);   /* Down arrow */
            p++;
        } else if (*p == '\\' && (p[1] == 'u' || p[1] == 'U')) {
            kbd_pace_push (0x48u); kbd_pace_push (0xC8u);   /* Up arrow */
            p++;
        } else if (*p == '\\' && (p[1] == 'l' || p[1] == 'L')) {
            kbd_pace_push (0x4Bu); kbd_pace_push (0xCBu);   /* Left arrow */
            p++;
        } else if (*p == '\\' && (p[1] == 'i' || p[1] == 'I')) {
            kbd_pace_push (0x4Du); kbd_pace_push (0xCDu);   /* Right arrow */
            p++;
        } else if (*p == '\\' && (p[1] == 'p' || p[1] == 'P')) {
            kbd_pace_push (0x51u); kbd_pace_push (0xD1u);   /* Page Down */
            p++;
        } else if (*p == '\\' && (p[1] == 'c' || p[1] == 'C')) {
            x86_kbd_inject_ctrl_esc ();
            p++;
        } else if (*p == '\\' && (p[1] == 'k' || p[1] == 'K')) {
            x86_kbd_inject_cad ();
            p++;
        } else if (*p == '\\' && (p[1] == 'f' || p[1] == 'F') && p[2] >= '0' && p[2] <= '9') {
            /* Function keys F1-F10: \f1..\f9 -> 0x3B..0x43, \f0 -> 0x44 (F10). */
            uint8 sc = (p[2] == '0') ? 0x44u : (uint8)(0x3Bu + (uint8)(p[2] - '1'));
            kbd_pace_push (sc);
            kbd_pace_push ((uint8)(sc | 0x80u));
            p += 2;
        } else if (*p == '\\' && (p[1] == 'a' || p[1] == 'A') && p[2]) {
            uint8 sc = ascii_to_xt ((uint8)p[2]) & 0x7Fu;
            if (sc) {
                kbd_pace_push (0x38u);                      /* Left Alt make */
                kbd_pace_push (sc);
                kbd_pace_push ((uint8)(sc | 0x80u));
                kbd_pace_push (0xB8u);                      /* Left Alt break */
            }
            p += 2;
        } else if (*p == '\\' && p[1] == '\\') {
            x86_kbd_inject_ascii ('\\');
            p++;
        } else {
            x86_kbd_inject_ascii ((uint8)*p);
        }
    }
    return SCPE_OK;
}

t_stat x86_vga_set_paste (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    if (!cptr)
        return SCPE_ARG;
    vga_paste_enqueue_utf8 (cptr);
    return SCPE_OK;
}

/* =========================================================================
 * Unified Mode-Aware Framebuffer Renderer (Text / Planar / 8/15/16/24/32 bpp)
 * ========================================================================= */
static const uint32 vga_pal16[16] = {
    0xFF000000u, 0xFF0000AAu, 0xFF00AA00u, 0xFF00AAAAu,
    0xFFAA0000u, 0xFFAA00AAu, 0xFFAA5500u, 0xFFAAAAAAu,
    0xFF555555u, 0xFF5555FFu, 0xFF55FF55u, 0xFF55FFFFu,
    0xFFFF5555u, 0xFFFF55FFu, 0xFFFFFF55u, 0xFFFFFFFFu
};

static inline uint32 vga_dac_argb (uint8 idx)
{
    uint32 r = (uint32)(vga.dac[(uint32)idx * 3u + 0u] & 0x3Fu);
    uint32 g = (uint32)(vga.dac[(uint32)idx * 3u + 1u] & 0x3Fu);
    uint32 b = (uint32)(vga.dac[(uint32)idx * 3u + 2u] & 0x3Fu);
    r = (r << 2) | (r >> 4);
    g = (g << 2) | (g >> 4);
    b = (b << 2) | (b >> 4);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

typedef enum {
    VGA_MODE_TEXT = 0,
    VGA_MODE_PLANAR,
    VGA_MODE_13H,
    VGA_MODE_PACKED
} VGA_MODE_KIND;

static VGA_MODE_KIND vga_detect_geometry (uint32 *out_w, uint32 *out_h, uint32 *out_bpp,
                                          uint32 *out_stride, const char **out_desc)
{
    if (vga.vbe_enabled && vga.vbe_bpp == 4u && vga.vbe_w >= 320u && vga.vbe_h >= 200u) {
        *out_w = vga.vbe_w;
        *out_h = vga.vbe_h;
        *out_bpp = 4u;
        *out_stride = vga.vbe_virt_w / 8u;
        *out_desc = "VBE SVGA 4bpp";
        return VGA_MODE_PLANAR;
    }
    if ((vga.gc[6] & 0x01u) == 0 && !vga.vbe_enabled) {
        *out_w = 640u;
        *out_h = 400u;
        *out_bpp = 0u;      /* Text mode */
        *out_stride = 160u;
        *out_desc = "VGA Text 80x25";
        return VGA_MODE_TEXT;
    }
    /* VBE modes whose stride exceeds S3's 10-bit CR13/CR51 pitch ceiling
     * (8184 B, e.g. 2056x1329x32 = 8224 B, 2560x1600x32 = 10240 B) or whose
     * width is not 8-pixel-aligned must bypass S3 CRTC geometry decoding. */
    if (vga.vbe_enabled && vga.vbe_w >= 320u && vga.vbe_h >= 200u) {
        t_uint64 vbe_stride = (t_uint64)vga.vbe_virt_w * ((vga.vbe_bpp + 7u) / 8u);
        if (vbe_stride > 8184ull || (vga.vbe_w & 7u) != 0u) {
            *out_w = vga.vbe_w;
            *out_h = vga.vbe_h;
            *out_bpp = vga.vbe_bpp;
            *out_stride = (uint32)vbe_stride;
            *out_desc = "VBE SVGA";
            return VGA_MODE_PACKED;
        }
    }
    /* S3 Trio64V+ extended CRTC mode (also synced by VBE packed/direct modes) */
    if ((vga.crtc[0x31] & 0x08u) || (vga.crtc[0x58] & 0x10u) || (vga.s3_advfunc & 0x0001u)) {
        uint32 hd = (uint32)vga.crtc[1] | (((uint32)vga.crtc[0x5D] & 0x02u) << 7);
        uint32 vd = (uint32)vga.crtc[0x12] |
                    (((uint32)vga.crtc[7] & 0x02u) << 7) |
                    (((uint32)vga.crtc[7] & 0x40u) << 3) |
                    (((uint32)vga.crtc[0x5E] & 0x02u) << 9);
        uint32 w = (hd + 1u) * 8u;
        uint32 h = vd + 1u;
        uint8  cm = (vga.crtc[0x67] >> 4) & 0x0Fu;
        uint32 bpp = (cm >= 0x0Du) ? 32u :
                     (cm == 0x05u || cm == 0x04u) ? 16u :
                     (cm == 0x03u || cm == 0x02u) ? 15u :
                     ((vga.crtc[0x50] & 0x30u) == 0x30u) ? 32u :
                     ((vga.crtc[0x50] & 0x30u) == 0x10u) ? 16u : 8u;
        /* [S3-TRIO64VP] §16.2: Windows 2000 s3.sys programs CR01 in doubled
         * pixel-clock units with CR67=0x50 (cm=0x05) for 16-bpp modes
         * (e.g. CR01=0x9F -> 1280x480 instead of 640x480, 2304x864 for
         * 1152x864, 2560x1024 for 1280x1024, 3200x1200 for 1600x1200).
         * Halve the width when it matches 2x standard modes so Win95C's 1x
         * CR01 (e.g. 800x600, 1024x768) remains untouched. */
        if (cm == 0x02u || cm == 0x04u ||
            ((cm == 0x03u || cm == 0x05u) &&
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
        uint32 stride = s3_pitch_bytes ();
        if (w >= 320u && w <= X86_VGA_MAX_W && h >= 200u && h <= X86_VGA_MAX_H) {
            *out_w = w;
            *out_h = h;
            *out_bpp = bpp;
            *out_stride = stride ? stride : (w * ((bpp + 7u) / 8u));
            *out_desc = "S3 Trio64V+ SVGA";
            return VGA_MODE_PACKED;
        }
    }
    if (vga.vbe_enabled && vga.vbe_w >= 320u && vga.vbe_h >= 200u) {
        *out_w = vga.vbe_w;
        *out_h = vga.vbe_h;
        *out_bpp = vga.vbe_bpp;
        *out_stride = vga.vbe_virt_w * ((vga.vbe_bpp + 7u) / 8u);
        *out_desc = "VBE SVGA";
        return VGA_MODE_PACKED;
    }
    /* Mode 13h (Chain-4 320x200 256-color) */
    if (vga.seq[4] & 0x08u) {
        *out_w = 640u;
        *out_h = 400u;
        *out_bpp = 8u;
        *out_stride = 320u;
        *out_desc = "VGA Mode 13h (320x200x8 -> 2x)";
        return VGA_MODE_13H;
    }
    /* Standard VGA 16-color planar (Mode 0Dh/0Eh/10h/12h 640x480, Mode 6Ah 800x600) */
    uint32 w = ((uint32)vga.crtc[1] + 1u) * 8u;
    uint32 h = ((uint32)vga.crtc[0x12] |
                (((uint32)vga.crtc[7] & 0x02u) << 7) |
                (((uint32)vga.crtc[7] & 0x40u) << 3)) + 1u;
    if (vga.crtc[9] & 0x80u)
        h >>= 1;
    if (w < 320u || w > X86_VGA_MAX_W) w = 640u;
    if (h < 200u || h > X86_VGA_MAX_H) h = 480u;
    uint32 stride = (uint32)vga.crtc[0x13] * 2u;
    if (stride < w / 8u) stride = w / 8u;
    *out_w = w;
    *out_h = h;
    *out_bpp = 4u;
    *out_stride = stride;
    *out_desc = "VGA Planar 16-color";
    return VGA_MODE_PLANAR;
}

static int vga_cp437_hi_row (uint8 ch, uint32 gy, uint8 *out)
{
    /* Standard IBM PC CP437 8x8 bitmaps for shade, block, and box-drawing
     * glyphs absent from the 128-char BIOS CGA font at 0xFFA6E (e.g. NTLDR /
     * Windows 2000 "Starting Windows..." progress bar 0xB0/0xDB). */
    switch (ch) {
    case 0xB0u: *out = (gy & 1u) ? 0x22u : 0x88u; return 1; /* light shade */
    case 0xB1u: *out = (gy & 1u) ? 0x55u : 0xAAu; return 1; /* medium shade */
    case 0xB2u: *out = (gy & 1u) ? 0x77u : 0xDDu; return 1; /* dark shade */
    case 0xB3u: *out = 0x18u; return 1;                     /* │ */
    case 0xBAu: *out = 0x66u; return 1;                     /* ║ */
    case 0xBBu: *out = (gy < 2u) ? 0x00u : (gy == 2u) ? 0xFEu : (gy == 3u) ? 0x06u : (gy == 4u) ? 0xE6u : 0x66u; return 1; /* ╗ */
    case 0xBCu: *out = (gy < 2u) ? 0x66u : (gy == 2u) ? 0xE6u : (gy == 3u) ? 0x06u : (gy == 4u) ? 0xFEu : 0x00u; return 1; /* ╝ */
    case 0xBFu: *out = (gy < 3u) ? 0x00u : (gy == 3u) ? 0xF8u : 0x18u; return 1; /* ┐ */
    case 0xC0u: *out = (gy < 3u) ? 0x18u : (gy == 3u) ? 0x1Fu : 0x00u; return 1; /* └ */
    case 0xC4u: *out = (gy == 3u) ? 0xFFu : 0x00u; return 1; /* ─ */
    case 0xC8u: *out = (gy < 2u) ? 0x66u : (gy == 2u) ? 0x67u : (gy == 3u) ? 0x60u : (gy == 4u) ? 0x7Fu : 0x00u; return 1; /* ╚ */
    case 0xC9u: *out = (gy < 2u) ? 0x00u : (gy == 2u) ? 0x7Fu : (gy == 3u) ? 0x60u : (gy == 4u) ? 0x67u : 0x66u; return 1; /* ╔ */
    case 0xCDu: *out = (gy == 2u || gy == 4u) ? 0xFFu : 0x00u; return 1; /* ═ */
    case 0xD9u: *out = (gy < 3u) ? 0x18u : (gy == 3u) ? 0xF8u : 0x00u; return 1; /* ┘ */
    case 0xDAu: *out = (gy < 3u) ? 0x00u : (gy == 3u) ? 0x1Fu : 0x18u; return 1; /* ┌ */
    case 0xDBu: *out = 0xFFu; return 1;                     /* █ full block */
    case 0xDCu: *out = (gy >= 4u) ? 0xFFu : 0x00u; return 1; /* ▄ lower half */
    case 0xDDu: *out = 0xF0u; return 1;                     /* ▌ left half */
    case 0xDEu: *out = 0x0Fu; return 1;                     /* ▐ right half */
    case 0xDFu: *out = (gy < 4u) ? 0xFFu : 0x00u; return 1; /* ▀ upper half */
    case 0xFEu: *out = (gy >= 2u && gy <= 5u) ? 0x3Cu : 0x00u; return 1; /* ■ */
    default: return 0;
    }
}

/* [P2] Double-buffered VGA frame snapshot captured briefly under x86_io_lock
 * so pixel conversion, HW cursor overlay, and SDL2 vid_draw/vid_refresh run
 * completely unlocked without stalling vCPU port I/O, IDE, PIC, or PIT. */
typedef struct {
    VGA_MODE_KIND mode;
    uint32 w;
    uint32 h;
    uint32 bpp;
    uint32 stride;
    uint32 xoff;
    uint32 yoff;
    uint32 start_addr;
    t_bool has_vram;
    uint8  text_ram[80 * 25 * 2];
    uint8  dac[256 * 3];
    uint8  attr[16];
    t_bool hwc_en;
    t_bool hwc_x11;
    t_bool hwc_valid;
    uint32 hwc_cx;
    uint32 hwc_cy;
    uint32 hwc_sx0;
    uint32 hwc_sy0;
    uint8  hwc_fg[3];
    uint8  hwc_bg[3];
    uint8  hwc_bits[1024];
    uint8 *vram;
    uint32 vram_cap;
    uint32 vram_len;
    t_uint64 vram_base;
} VGA_FRAME_SNAP;

static VGA_FRAME_SNAP vga_snap;

static inline uint32 vga_snap_dac_argb (const VGA_FRAME_SNAP *s, uint8 idx)
{
    uint32 r = (uint32)(s->dac[(uint32)idx * 3u + 0u] & 0x3Fu);
    uint32 g = (uint32)(s->dac[(uint32)idx * 3u + 1u] & 0x3Fu);
    uint32 b = (uint32)(s->dac[(uint32)idx * 3u + 2u] & 0x3Fu);
    r = (r << 2) | (r >> 4);
    g = (g << 2) | (g >> 4);
    b = (b << 2) | (b >> 4);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static t_bool vga_capture_snap (VGA_FRAME_SNAP *s)
{
    uint32 w = 640u, h = 400u, bpp = 0u, stride = 160u;
    const char *desc = NULL;
    s->mode = vga_detect_geometry (&w, &h, &bpp, &stride, &desc);
    s->w = w;
    s->h = h;
    s->bpp = bpp;
    s->stride = stride;
    s->xoff = vga.vbe_enabled ? vga.vbe_reg[VBE_DISPI_INDEX_X_OFFSET] : 0u;
    s->yoff = vga.vbe_enabled ? vga.vbe_reg[VBE_DISPI_INDEX_Y_OFFSET] : 0u;
    s->start_addr = ((uint32)vga.crtc[0x0C] << 8) | vga.crtc[0x0D];
    s->has_vram = (vga.vram != NULL);
    s->vram_len = 0u;
    s->vram_base = 0ull;
    s->hwc_en = FALSE;
    s->hwc_valid = FALSE;

    if (s->mode == VGA_MODE_TEXT) {
        /* [IBM-VGA] CRTC CR0C/CR0D start address (in 2-byte character cells)
         * selects the visible 80x25 window inside 32 KB 0xB8000-0xBFFFF text
         * RAM, used by Linux vgacon and BSD wsdisplay/vga hardware scrolling. */
        uint32 mask = (uint32)(sizeof (vga.text_ram) - 1u);
        uint32 base = (s->start_addr * 2u) & mask;
        uint32 len  = (uint32)sizeof (s->text_ram);
        uint32 first = (uint32)sizeof (vga.text_ram) - base;
        if (first >= len) {
            memcpy (s->text_ram, &vga.text_ram[base], len);
        } else {
            memcpy (s->text_ram, &vga.text_ram[base], first);
            memcpy (s->text_ram + first, vga.text_ram, len - first);
        }
        return TRUE;
    }

    memcpy (s->dac, vga.dac, sizeof (s->dac));
    memcpy (s->attr, vga.attr, sizeof (s->attr));
    if (!vga.vram)
        return TRUE;

    t_uint64 base = 0ull;
    t_uint64 need = 0ull;
    if (s->mode == VGA_MODE_PLANAR) {
        base = 0ull;
        need = 0x40000ull; /* 4 x 64 KB planes */
    } else if (s->mode == VGA_MODE_13H) {
        base = 0ull;
        need = 320ull * 200ull;
    } else {
        uint32 bpp_bytes = (bpp + 7u) / 8u;
        base = (t_uint64)s->yoff * stride;
        t_uint64 row_end = (h > 0u) ? ((t_uint64)(h - 1u) * stride + ((t_uint64)s->xoff + w) * bpp_bytes) : 0ull;
        if (base < (t_uint64)X86_VGA_VRAM_SIZE) {
            t_uint64 avail = (t_uint64)X86_VGA_VRAM_SIZE - base;
            need = (row_end <= avail) ? row_end : avail;
        }
    }
    if (need > 0ull) {
        if ((uint32)need > s->vram_cap) {
            uint8 *nb = (uint8 *)realloc (s->vram, (size_t)need);
            if (!nb)
                return FALSE;
            s->vram = nb;
            s->vram_cap = (uint32)need;
        }
        memcpy (s->vram, vga.vram + base, (size_t)need);
        s->vram_base = base;
        s->vram_len  = (uint32)need;
    }

    if (s->mode == VGA_MODE_PACKED && (vga.crtc[0x45] & 0x01u)) {
        s->hwc_en  = TRUE;
        s->hwc_cx  = ((uint32)(vga.crtc[0x46] & 0x07u) << 8) | vga.crtc[0x47];
        s->hwc_cy  = ((uint32)(vga.crtc[0x48] & 0x07u) << 8) | vga.crtc[0x49];
        s->hwc_sx0 = vga.crtc[0x4E] & 0x3Fu;
        s->hwc_sy0 = vga.crtc[0x4F] & 0x3Fu;
        s->hwc_x11 = (vga.crtc[0x55] & 0x10u) != 0;
        memcpy (s->hwc_fg, vga.s3_cur_fg, 3u);
        memcpy (s->hwc_bg, vga.s3_cur_bg, 3u);
        uint32 caddr = (((uint32)(vga.crtc[0x4C] & 0x0Fu) << 8) | vga.crtc[0x4D]) * 1024u;
        if (caddr + 1024u <= X86_VGA_VRAM_SIZE) {
            memcpy (s->hwc_bits, &vga.vram[caddr], 1024u);
            s->hwc_valid = TRUE;
        }
    }
    return TRUE;
}

static uint32 *vga_render_from_snap (const VGA_FRAME_SNAP *s, uint32 *out_w, uint32 *out_h)
{
    uint32 w = s->w, h = s->h, bpp = s->bpp, stride = s->stride;
    *out_w = w;
    *out_h = h;

    uint32 *fb = vga_ensure_fb (w, h);
    if (!fb)
        return NULL;

    /* 80x25 Text Mode (640x400) */
    if (s->mode == VGA_MODE_TEXT) {
        const uint8 *txt = s->text_ram;
        for (uint32 row = 0; row < 25u; row++) {
            for (uint32 col = 0; col < 80u; col++) {
                uint8 ch = txt[(row * 80u + col) * 2u];
                uint8 attr = txt[(row * 80u + col) * 2u + 1u];
                uint32 fg = vga_pal16[attr & 0x0Fu];
                uint32 bg = vga_pal16[(attr >> 4) & 0x0Fu];
                uint32 font_pa = 0xFFA6Eu + (uint32)(ch & 0x7Fu) * 8u;
                for (uint32 gy = 0; gy < 8u; gy++) {
                    uint8 bits = 0u;
                    if (ch < 0x80u || !vga_cp437_hi_row (ch, gy, &bits))
                        bits = x86_phys_rd8 (font_pa + gy);
                    uint32 *p0 = &fb[(row * 16u + gy * 2u) * 640u + col * 8u];
                    uint32 *p1 = p0 + 640u;
                    for (uint32 gx = 0; gx < 8u; gx++) {
                        uint32 pix = (bits & (0x80u >> gx)) ? fg : bg;
                        p0[gx] = p1[gx] = pix;
                    }
                }
            }
        }
        return fb;
    }

    if (!s->has_vram || !s->vram) {
        memset (fb, 0, (size_t)(w * h) * sizeof (uint32));
        return fb;
    }

    /* 4bpp Planar Graphics (Mode 12h 640x480, Mode 6Ah/102h 800x600, etc.) */
    if (s->mode == VGA_MODE_PLANAR) {
        if (s->vram_len < 0x40000u)
            return fb;
        uint32 pal[16];
        for (int i = 0; i < 16; i++)
            pal[i] = vga_snap_dac_argb (s, s->attr[i] & 0x3Fu);
        uint32 start = s->start_addr;
        for (uint32 y = 0; y < h; y++) {
            uint32 row_off = (start + y * stride) & 0xFFFFu;
            uint32 *dst = &fb[y * w];
            uint32 xbytes = w >> 3;
            for (uint32 xb = 0; xb < xbytes; xb++) {
                uint32 a = (row_off + xb) & 0xFFFFu;
                uint8 b0 = s->vram[0x00000u + a];
                uint8 b1 = s->vram[0x10000u + a];
                uint8 b2 = s->vram[0x20000u + a];
                uint8 b3 = s->vram[0x30000u + a];
                for (uint32 bit = 0; bit < 8u; bit++) {
                    uint8 m = (uint8)(0x80u >> bit);
                    uint8 c = (uint8)(((b0 & m) ? 1u : 0u) |
                                      ((b1 & m) ? 2u : 0u) |
                                      ((b2 & m) ? 4u : 0u) |
                                      ((b3 & m) ? 8u : 0u));
                    dst[xb * 8u + bit] = pal[c];
                }
            }
        }
        return fb;
    }

    /* Mode 13h (320x200 -> 640x400 2x scaled) */
    if (s->mode == VGA_MODE_13H) {
        if (s->vram_len < 320u * 200u)
            return fb;
        for (uint32 y = 0; y < 200u; y++) {
            uint32 *p0 = &fb[(y * 2u) * 640u];
            uint32 *p1 = p0 + 640u;
            const uint8 *src = &s->vram[y * 320u];
            for (uint32 x = 0; x < 320u; x++) {
                uint32 argb = vga_snap_dac_argb (s, src[x]);
                p0[x * 2u] = p0[x * 2u + 1u] = p1[x * 2u] = p1[x * 2u + 1u] = argb;
            }
        }
        return fb;
    }

    /* Packed Linear/Banked SVGA: 8 / 15 / 16 / 24 / 32 bpp (up to 2560x1600) */
    uint32 xoff = s->xoff;
    uint32 bpp_bytes = (bpp + 7u) / 8u;

    if (bpp == 8u) {
        uint32 pal256[256];
        for (uint32 i = 0; i < 256u; i++)
            pal256[i] = vga_snap_dac_argb (s, (uint8)i);
        for (uint32 y = 0; y < h; y++) {
            t_uint64 rel = (t_uint64)y * stride + xoff;
            uint32 *dst = &fb[y * w];
            if (rel <= s->vram_len && (t_uint64)w <= (t_uint64)s->vram_len - rel) {
                const uint8 *src = &s->vram[rel];
                for (uint32 x = 0; x < w; x++)
                    dst[x] = pal256[src[x]];
            }
        }
    } else if (bpp == 15u || bpp == 16u) {
        for (uint32 y = 0; y < h; y++) {
            t_uint64 rel = (t_uint64)y * stride + (t_uint64)xoff * 2ull;
            uint32 *dst = &fb[y * w];
            if (rel <= s->vram_len && (t_uint64)w * 2ull <= (t_uint64)s->vram_len - rel) {
                const uint8 *src = &s->vram[rel];
                for (uint32 x = 0; x < w; x++) {
                    uint16 p = (uint16)src[x * 2u] | ((uint16)src[x * 2u + 1u] << 8);
                    uint32 r, g, b;
                    if (bpp == 15u) {
                        r = ((p >> 10) & 0x1Fu); r = (r << 3) | (r >> 2);
                        g = ((p >> 5)  & 0x1Fu); g = (g << 3) | (g >> 2);
                        b = (p & 0x1Fu);         b = (b << 3) | (b >> 2);
                    } else {
                        r = ((p >> 11) & 0x1Fu); r = (r << 3) | (r >> 2);
                        g = ((p >> 5)  & 0x3Fu); g = (g << 2) | (g >> 4);
                        b = (p & 0x1Fu);         b = (b << 3) | (b >> 2);
                    }
                    dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
    } else if (bpp == 24u) {
        for (uint32 y = 0; y < h; y++) {
            t_uint64 rel = (t_uint64)y * stride + (t_uint64)xoff * 3ull;
            uint32 *dst = &fb[y * w];
            if (rel <= s->vram_len && (t_uint64)w * 3ull <= (t_uint64)s->vram_len - rel) {
                const uint8 *src = &s->vram[rel];
                for (uint32 x = 0; x < w; x++) {
                    uint32 b = src[x * 3u + 0u];
                    uint32 g = src[x * 3u + 1u];
                    uint32 r = src[x * 3u + 2u];
                    dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
    } else if (bpp == 32u) {
        for (uint32 y = 0; y < h; y++) {
            t_uint64 rel = (t_uint64)y * stride + (t_uint64)xoff * bpp_bytes;
            uint32 *dst = &fb[y * w];
            if (rel <= s->vram_len && (t_uint64)w * 4ull <= (t_uint64)s->vram_len - rel) {
                const uint8 *src = &s->vram[rel];
                for (uint32 x = 0; x < w; x++) {
                    uint32 b = src[x * 4u + 0u];
                    uint32 g = src[x * 4u + 1u];
                    uint32 r = src[x * 4u + 2u];
                    dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
    }
    /* S3 Trio64V+ 64x64 Hardware Graphics Cursor overlay (CR45..CR4F) [S3-TRIO64VP] §17.13 */
    if (s->hwc_en && s->hwc_valid) {
        uint32 cx = s->hwc_cx, cy = s->hwc_cy;
        uint32 sx0 = s->hwc_sx0, sy0 = s->hwc_sy0;
        uint32 fg_argb = 0xFFFFFFFFu;
        uint32 bg_argb = 0xFF000000u;
        if (bpp == 8u) {
            fg_argb = vga_snap_dac_argb (s, s->hwc_fg[0]);
            bg_argb = vga_snap_dac_argb (s, s->hwc_bg[0]);
        } else if (bpp == 15u || bpp == 16u) {
            uint16 fp = (uint16)s->hwc_fg[0] | ((uint16)s->hwc_fg[1] << 8);
            uint16 bp = (uint16)s->hwc_bg[0] | ((uint16)s->hwc_bg[1] << 8);
            uint32 fr = ((fp >> 11) & 0x1Fu); fr = (fr << 3) | (fr >> 2);
            uint32 fg = ((fp >> 5)  & 0x3Fu); fg = (fg << 2) | (fg >> 4);
            uint32 fb_c = (fp & 0x1Fu);       fb_c = (fb_c << 3) | (fb_c >> 2);
            uint32 br = ((bp >> 11) & 0x1Fu); br = (br << 3) | (br >> 2);
            uint32 bg = ((bp >> 5)  & 0x3Fu); bg = (bg << 2) | (bg >> 4);
            uint32 bb = (bp & 0x1Fu);         bb = (bb << 3) | (bb >> 2);
            fg_argb = 0xFF000000u | (fr << 16) | (fg << 8) | fb_c;
            bg_argb = 0xFF000000u | (br << 16) | (bg << 8) | bb;
        } else {
            fg_argb = 0xFF000000u | ((uint32)s->hwc_fg[2] << 16) | ((uint32)s->hwc_fg[1] << 8) | s->hwc_fg[0];
            bg_argb = 0xFF000000u | ((uint32)s->hwc_bg[2] << 16) | ((uint32)s->hwc_bg[1] << 8) | s->hwc_bg[0];
        }
        for (uint32 ry = sy0; ry < 64u; ry++) {
            uint32 dy = cy + (ry - sy0);
            if (dy >= h) break;
            const uint8 *rowp = &s->hwc_bits[ry * 16u];
            for (uint32 rx = sx0; rx < 64u; rx++) {
                uint32 dx = cx + (rx - sx0);
                if (dx >= w) break;
                uint32 grp = rx >> 4;
                uint32 bit = 15u - (rx & 15u);
                uint16 aw = (uint16)((uint16)rowp[grp * 4u + 0u] << 8) | rowp[grp * 4u + 1u];
                uint16 xw = (uint16)((uint16)rowp[grp * 4u + 2u] << 8) | rowp[grp * 4u + 3u];
                uint32 ab = (aw >> bit) & 1u;
                uint32 xb = (xw >> bit) & 1u;
                if (!s->hwc_x11) {
                    if (ab == 0u && xb == 0u)      fb[dy * w + dx] = bg_argb;
                    else if (ab == 0u && xb == 1u) fb[dy * w + dx] = fg_argb;
                    else if (ab == 1u && xb == 1u) fb[dy * w + dx] ^= 0x00FFFFFFu;
                } else {
                    if (ab == 1u)
                        fb[dy * w + dx] = xb ? fg_argb : bg_argb;
                }
            }
        }
    }
    return fb;
}

uint32 *vga_render_frame (uint32 *out_w, uint32 *out_h)
{
    if (!vga_capture_snap (&vga_snap))
        return NULL;
    return vga_render_from_snap (&vga_snap, out_w, out_h);
}

/* Persistent user preference for native fullscreen & aspect-stretch modes. */
static _Atomic int vga_fullscreen_wanted = 0;
static _Atomic int vga_stretch_wanted = 0;

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
/* Dynamic SDL2 framebuffer window (auto-resizes 640x400 -> 640x480 -> 800x600 -> 2560x1600) */
#define VGA_RESIZE_DEBOUNCE_MS  350u
#define VGA_FS_RETRY1_MS        500u
#define VGA_FS_RETRY2_MS        1000u

static t_bool vga_vid_open = FALSE;
static uint32 vga_win_w = 0, vga_win_h = 0;
static uint32 vga_pending_w = 0, vga_pending_h = 0;
static uint32 vga_pending_since_ms = 0;
static uint32 vga_fs_retry_base_ms = 0;
static uint32 vga_fs_retry_stage = 0; /* 0=idle, 1=wait +500ms, 2=wait +1000ms */

static uint8 vga_sim_key_to_xt (uint32 k, t_bool *is_ext)
{
    *is_ext = FALSE;
    if (k >= SIM_KEY_A && k <= SIM_KEY_Z) {
        static const uint8 az[26] = {
            0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
            0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C
        };
        return az[k - SIM_KEY_A];
    }
    if (k >= SIM_KEY_0 && k <= SIM_KEY_9)
        return (k == SIM_KEY_0) ? 0x0Bu : (uint8)(0x02u + (k - SIM_KEY_1));
    if (k >= SIM_KEY_F1 && k <= SIM_KEY_F10)
        return (uint8)(0x3Bu + (k - SIM_KEY_F1));
    switch (k) {
    case SIM_KEY_F11:        return 0x57u;
    case SIM_KEY_F12:        return 0x58u;
    case SIM_KEY_ENTER:      return 0x1Cu;
    case SIM_KEY_ESC:        return 0x01u;
    case SIM_KEY_BACKSPACE:  return 0x0Eu;
    case SIM_KEY_TAB:        return 0x0Fu;
    case SIM_KEY_SPACE:      return 0x39u;
    case SIM_KEY_MINUS:      return 0x0Cu;
    case SIM_KEY_EQUALS:     return 0x0Du;
    case SIM_KEY_LEFT_BRACKET:  return 0x1Au;
    case SIM_KEY_RIGHT_BRACKET: return 0x1Bu;
    case SIM_KEY_BACKSLASH:  return 0x2Bu;
    case SIM_KEY_SEMICOLON:  return 0x27u;
    case SIM_KEY_SINGLE_QUOTE: return 0x28u;
    case SIM_KEY_BACKQUOTE:  return 0x29u;
    case SIM_KEY_COMMA:      return 0x33u;
    case SIM_KEY_PERIOD:     return 0x34u;
    case SIM_KEY_SLASH:      return 0x35u;
    case SIM_KEY_SHIFT_L:    return 0x2Au;
    case SIM_KEY_SHIFT_R:    return 0x36u;
    case SIM_KEY_CTRL_L:     return 0x1Du;
    case SIM_KEY_CTRL_R:     *is_ext = TRUE; return 0x1Du;
    case SIM_KEY_ALT_L:      return 0x38u;
    case SIM_KEY_ALT_R:      *is_ext = TRUE; return 0x38u;
    case SIM_KEY_UP:         *is_ext = TRUE; return 0x48u;
    case SIM_KEY_DOWN:       *is_ext = TRUE; return 0x50u;
    case SIM_KEY_LEFT:       *is_ext = TRUE; return 0x4Bu;
    case SIM_KEY_RIGHT:      *is_ext = TRUE; return 0x4Du;
    case SIM_KEY_HOME:       *is_ext = TRUE; return 0x47u;
    case SIM_KEY_END:        *is_ext = TRUE; return 0x4Fu;
    case SIM_KEY_PAGE_UP:    *is_ext = TRUE; return 0x49u;
    case SIM_KEY_PAGE_DOWN:  *is_ext = TRUE; return 0x51u;
    case SIM_KEY_INSERT:     *is_ext = TRUE; return 0x52u;
    case SIM_KEY_DELETE:     *is_ext = TRUE; return 0x53u;
    case SIM_KEY_CAPS_LOCK:  return 0x3Au;
    case SIM_KEY_NUM_LOCK:   return 0x45u;
    case SIM_KEY_SCRL_LOCK:  return 0x46u;
    case SIM_KEY_KP_ENTER:   *is_ext = TRUE; return 0x1Cu;
    case SIM_KEY_WIN_L:      *is_ext = TRUE; return 0x5Bu;
    case SIM_KEY_WIN_R:      *is_ext = TRUE; return 0x5Cu;
    default:                 return 0;
    }
}

static _Atomic int vga_close_req = 0;

static void vga_quit_callback (void)
{
    /* Called on vid_thread (macOS main thread) on window close / Cmd+Q.
     * NEVER call vid_close() here (deadlocks waiting on vid_thread).
     * Flag the close request, break to sim>, and wake any parked idle vCPU. */
    atomic_store_explicit (&vga_close_req, 1, memory_order_release);
    stop_cpu = 1;
    x86_cpu_wake (0u);
    x86_cpu_wake (1u);
}

static t_bool vga_check_close_request (void)
{
    if (!atomic_exchange_explicit (&vga_close_req, 0, memory_order_acq_rel))
        return FALSE;
    if (vga_vid_open) {
        vid_close ();
        vga_vid_open = FALSE;
        vga_win_w = vga_win_h = 0;
        vga_pending_w = vga_pending_h = vga_pending_since_ms = 0;
        vga_fs_retry_stage = 0;
        x86_fb_hotkey_reset (&vga_hotkey);
        vga_paste_clear ();
    }
    sim_printf ("%%X86-VIDEO: Window closed; broke to sim>\n");
    stop_cpu = 1;
    return TRUE;
}

void x86_vga_check_close (void)
{
    (void)vga_check_close_request ();
}

static const X86MenuConfig x86_menu_cfg = {
    "simh-x86-screenshot.png",
    "IDE1",
    "FD0",
    "Z:",
    1, /* has_cad */
    1, /* has_ctrl_esc */
    1, /* has_cd */
    1, /* has_fd */
    1  /* has_hostfs */
};

t_stat x86_vga_open_window (DEVICE *dptr)
{
    uint32 w = 640u, h = 400u, bpp = 0u, stride = 0u;
    const char *desc = NULL;
    vga_detect_geometry (&w, &h, &bpp, &stride, &desc);
    if (vga_vid_open && vga_win_w == w && vga_win_h == h)
        return SCPE_OK;
    if (vga_vid_open) {
        /* Sync persistent fullscreen preference with macOS green-button state
         * when not inside a post-reopen Spaces retry window. */
        if (vga_fs_retry_stage == 0u)
            atomic_store_explicit (&vga_fullscreen_wanted,
                                   vid_is_fullscreen () ? 1 : 0,
                                   memory_order_release);
        vid_close ();
        vga_vid_open = FALSE;
    }
    /* SIM_VID_INPUTCAPTURED is required by sim_video.c so vid_cursor_visible is set
     * and left-click captures relative mouse motion for PS/2 mouse reporting. */
    if (getenv ("SDL_RENDER_SCALE_QUALITY") == NULL)
        (void)SDL_SetHint (SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    uint32 open_flags = SIM_VID_RESIZABLE | SIM_VID_INPUTCAPTURED;
    if (atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire))
        open_flags |= SIM_VID_IGNORE_VBAR;
    vid_register_quit_callback (vga_quit_callback);
    t_stat r = vid_open (dptr, "simh-ng: Dual Pentium Pro 200 (S3 Trio64V+ / Clean-Room BIOS)", w, h, open_flags);
    if (r == SCPE_OK) {
        vga_vid_open = TRUE;
        vga_win_w = w;
        vga_win_h = h;
        vga_pending_w = vga_pending_h = vga_pending_since_ms = 0;
        vga.dirty = TRUE;
        x86_macos_menu_install (&x86_menu_cfg);
        if (atomic_load_explicit (&vga_fullscreen_wanted, memory_order_acquire)) {
            (void)vid_set_fullscreen (TRUE);
            vga_fs_retry_base_ms = sim_os_msec ();
            vga_fs_retry_stage = 1u;
        } else {
            vga_fs_retry_stage = 0u;
        }
    }
    return r;
}

static void vga_process_menu_actions (void)
{
    extern DEVICE ide_dev, fd_dev, hostfs_dev;
    X86MenuAction act = X86_MENU_NONE;
    char path[1024];

    while (x86_macos_menu_pop (&act, path, sizeof (path))) {
        switch (act) {
        case X86_MENU_SEND_CAD:
            x86_kbd_inject_cad ();
            break;
        case X86_MENU_SEND_CTRL_ESC:
            x86_kbd_inject_ctrl_esc ();
            break;
        case X86_MENU_MOUNT_CD: {
            UNIT *u = &ide_dev.units[1];
            if (u->flags & UNIT_ATT)
                (void)ide_dev.detach (u);
            int32 saved_sw = sim_switches;
            sim_switches |= SWMASK ('R');
            t_stat st = ide_dev.attach (u, path);
            sim_switches = saved_sw;
            sim_printf ("%%X86-MENU: IDE1 %s (%s)\n",
                        (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case X86_MENU_EJECT_CD: {
            UNIT *u = &ide_dev.units[1];
            if (u->flags & UNIT_ATT) {
                (void)ide_dev.detach (u);
                sim_printf ("%%X86-MENU: IDE1 ejected\n");
            }
            break;
        }
        case X86_MENU_MOUNT_FD0: {
            UNIT *u = &fd_dev.units[0];
            if (u->flags & UNIT_ATT)
                (void)fd_dev.detach (u);
            t_stat st = fd_dev.attach (u, path);
            sim_printf ("%%X86-MENU: FD0 %s (%s)\n",
                        (st == SCPE_OK) ? "inserted" : "insert failed", path);
            break;
        }
        case X86_MENU_EJECT_FD0: {
            UNIT *u = &fd_dev.units[0];
            if (u->flags & UNIT_ATT) {
                (void)fd_dev.detach (u);
                sim_printf ("%%X86-MENU: FD0 ejected\n");
            }
            break;
        }
        case X86_MENU_SET_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT)
                (void)hostfs_dev.detach (u);
            t_stat st = hostfs_dev.attach (u, path);
            sim_printf ("%%X86-MENU: HostFS %s (%s)\n",
                        (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case X86_MENU_DETACH_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT) {
                (void)hostfs_dev.detach (u);
                sim_printf ("%%X86-MENU: HostFS detached\n");
            }
            break;
        }
        case X86_MENU_SCREENSHOT: {
            size_t len = strlen (path);
            if (len > 4 && (strcmp (path + len - 4, ".ppm") == 0 ||
                            strcmp (path + len - 4, ".PPM") == 0)) {
                t_stat st = x86_vga_set_screenshot (NULL, 0, path, NULL);
                sim_printf ("%%X86-MENU: Screenshot %s (%s)\n",
                            (st == SCPE_OK) ? "saved" : "failed", path);
            } else {
                uint32 w = 0, h = 0;
                uint32 *fb = vga_render_frame (&w, &h);
                int rc = fb ? x86_macos_save_png (path, fb, w, h) : -1;
                sim_printf ("%%X86-MENU: Screenshot %s (%s)\n",
                            (rc == 0) ? "saved" : "failed", path);
            }
            break;
        }
        case X86_MENU_TOGGLE_FULLSCREEN: {
            t_bool next = !vid_is_fullscreen ();
            atomic_store_explicit (&vga_fullscreen_wanted, next ? 1 : 0, memory_order_release);
            vga_fs_retry_stage = 0u;
            (void)vid_set_fullscreen (next);
            break;
        }
        case X86_MENU_TOGGLE_STRETCH: {
            int next = atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire) ? 0 : 1;
            atomic_store_explicit (&vga_stretch_wanted, next, memory_order_release);
            if (vga_vid_open) {
                if (vga_fs_retry_stage == 0u)
                    atomic_store_explicit (&vga_fullscreen_wanted,
                                           vid_is_fullscreen () ? 1 : 0,
                                           memory_order_release);
                vid_close ();
                vga_vid_open = FALSE;
                (void)x86_vga_open_window (&vga_dev);
            }
            break;
        }
        case X86_MENU_PASTE: {
            char *txt = x86_clip_get_host_utf8 ();
            if (txt) {
                vga_paste_enqueue_utf8 (txt);
                free (txt);
            }
            break;
        }
        case X86_MENU_BREAK:
            stop_cpu = 1;
            x86_cpu_wake (0u);
            x86_cpu_wake (1u);
            break;
        default:
            break;
        }
    }
}

static void vga_poll_sdl_input (void)
{
    if (vga_check_close_request ())
        return;
    if (!vga_vid_open)
        return;
    vga_process_menu_actions ();
    SIM_KEY_EVENT kev;
    while (vid_poll_kb (&kev) == SCPE_OK) {
        t_bool fs_toggle = FALSE;
        t_bool do_paste  = FALSE;
        if (x86_fb_hotkey_filter_ex (&vga_hotkey, kev.key, kev.state, &fs_toggle, &do_paste)) {
            if (fs_toggle) {
                t_bool next = !vid_is_fullscreen ();
                atomic_store_explicit (&vga_fullscreen_wanted, next ? 1 : 0, memory_order_release);
                vga_fs_retry_stage = 0u;
                (void)vid_set_fullscreen (next);
            }
            if (do_paste) {
                char *txt = x86_clip_get_host_utf8 ();
                if (txt) {
                    vga_paste_enqueue_utf8 (txt);
                    free (txt);
                }
            }
            continue;
        }
        t_bool ext = FALSE;
        uint8 sc = vga_sim_key_to_xt (kev.key, &ext);
        if (sc) {
            sim_debug (SIM_VID_DBG_KEY, &vga_dev, "SDL key=%u state=%d -> xt=%s%02X\n",
                       kev.key, (int)kev.state, ext ? "E0 " : "",
                       (kev.state == SIM_KEYPRESS_UP) ? (sc | 0x80u) : sc);
            if (kev.state == SIM_KEYPRESS_UP)
                sc |= 0x80u;
            if (ext) {
                uint8 seq[2] = { 0xE0u, sc };
                kbd_pace_push_atomic (seq, 2u);
            } else {
                kbd_pace_push (sc);
            }
        }
    }
    SIM_MOUSE_EVENT mev;
    while (vid_poll_mouse (&mev) == SCPE_OK) {
        uint8 btns = (uint8)((mev.b1_state ? 1u : 0u) |
                             (mev.b3_state ? 2u : 0u) |
                             (mev.b2_state ? 4u : 0u));
        kbd.mouse_buttons = btns;
        if (!kbd.mouse_enabled || (kbd.cmd_byte & 0x20u) || !(kbd.cmd_byte & 0x02u) ||
            !x86_irq_is_unmasked (12u)) {
            uint8 imr1 = 0xFFu;
            x86_pic_get_debug (NULL, NULL, NULL, &imr1, NULL, NULL);
            sim_debug (SIM_VID_DBG_MOUSE, &vga_dev, "SDL mouse dropped (en=%d cmd=%02X imr1=%02X) rel=(%d,%d) btn=%u\n",
                       (int)kbd.mouse_enabled, kbd.cmd_byte, imr1, mev.x_rel, mev.y_rel, btns);
            continue;
        }
        int32 dx = mev.x_rel;
        int32 dy = -mev.y_rel;      /* PS/2 +Y is upward, SDL +Y is downward */
        if (dx > 127) dx = 127; else if (dx < -127) dx = -127;
        if (dy > 127) dy = 127; else if (dy < -127) dy = -127;
        uint8 hdr = (uint8)(0x08u | btns | ((dx < 0) ? 0x10u : 0u) | ((dy < 0) ? 0x20u : 0u));
        sim_debug (SIM_VID_DBG_MOUSE, &vga_dev, "SDL mouse pkt=%02X %02X %02X (dx=%d dy=%d btn=%u)\n",
                   hdr, dx & 0xFF, dy & 0xFF, dx, dy, btns);
        uint8 pkt[3] = { hdr, (uint8)(dx & 0xFF), (uint8)(dy & 0xFF) };
        kbd_q_push_atomic (pkt, 3u, TRUE);
    }
}

void x86_vga_refresh (void)
{
    if (vga_check_close_request ())
        return;
    uint32 now = sim_os_msec ();
    t_bool sleep_on = x86_periph_sleep_enabled ();
    if (!vga_vid_open) {
        /* Headless: drop idle refresh check to ~5 Hz when clean and quiet. */
        if (sleep_on && !atomic_load_explicit (&vga.dirty, memory_order_acquire) &&
            !x86_sb16_audio_is_active () &&
            (now - vga_last_act_ms) >= X86_SLEEP_FB_ACTIVE_MS &&
            (now - vga.last_refresh_ms) < (X86_SLEEP_FB_IDLE_HEADLESS_US / 1000u)) {
            return;
        }
        vga.last_refresh_ms = now;
        return;
    }

    /* Post-animation macOS Spaces fullscreen retry (+500 ms and +1000 ms).
     * Explicit exits (View menu, Ctrl+Alt+F, SET VGA NOFULLSCREEN) clear
     * vga_fullscreen_wanted and vga_fs_retry_stage immediately so retry never
     * fights the user. */
    if (vga_fs_retry_stage != 0u) {
        if (!atomic_load_explicit (&vga_fullscreen_wanted, memory_order_acquire)) {
            vga_fs_retry_stage = 0u;
        } else {
            uint32 elapsed = now - vga_fs_retry_base_ms;
            if (vga_fs_retry_stage == 1u && elapsed >= VGA_FS_RETRY1_MS) {
                if (!vid_is_fullscreen ())
                    (void)vid_set_fullscreen (TRUE);
                vga_fs_retry_stage = 2u;
            } else if (vga_fs_retry_stage == 2u && elapsed >= VGA_FS_RETRY2_MS) {
                if (!vid_is_fullscreen ())
                    (void)vid_set_fullscreen (TRUE);
                vga_fs_retry_stage = 0u;
            }
        }
    }

    /* [P2] Snapshot active VGA registers + VRAM briefly under x86_io_lock,
     * then render pixels and call SDL2 vid_draw/vid_refresh completely unlocked.
     * Debounce mode switches for 350 ms so transient 50 ms intermediate VGA
     * modes during Win2K resolution changes never trigger back-to-back
     * vid_close()/vid_open() cycles. */
    t_bool do_render = FALSE;
    t_bool do_resize = FALSE;
    x86_io_lock_acquire ();
    if (vga_vid_open) {
        uint32 cur_w = vga_win_w, cur_h = vga_win_h, bpp = 0u, stride = 0u;
        const char *desc = NULL;
        vga_detect_geometry (&cur_w, &cur_h, &bpp, &stride, &desc);
        if (cur_w != vga_win_w || cur_h != vga_win_h) {
            if (cur_w != vga_pending_w || cur_h != vga_pending_h) {
                vga_pending_w = cur_w;
                vga_pending_h = cur_h;
                vga_pending_since_ms = now;
            } else if ((now - vga_pending_since_ms) >= VGA_RESIZE_DEBOUNCE_MS) {
                do_resize = TRUE;
            }
        } else {
            vga_pending_w = 0u;
            vga_pending_h = 0u;
            vga_pending_since_ms = 0u;
            uint32 dt = now - vga.last_refresh_ms;
            t_bool is_dirty = atomic_load_explicit (&vga.dirty, memory_order_acquire) != 0;
            t_bool is_active = is_dirty || x86_sb16_audio_is_active () ||
                               (kbd.paste_head != kbd.paste_tail) || (vga_fs_retry_stage != 0u) ||
                               ((now - vga_last_act_ms) < X86_SLEEP_FB_ACTIVE_MS);
            if (is_dirty)
                vga_last_act_ms = now;
            uint32 min_dt = (!sleep_on || is_active) ? 33u : (X86_SLEEP_FB_IDLE_GUI_US / 1000u);
            if (is_dirty && dt >= min_dt && (!vga.s3_xfer_active || dt >= 100u)) {
                vga.last_refresh_ms = now;
                atomic_store_explicit (&vga.dirty, 0, memory_order_release);
                do_render = vga_capture_snap (&vga_snap);
            }
        }
    }
    x86_io_lock_release ();

    if (do_resize) {
        if (x86_vga_open_window (&vga_dev) != SCPE_OK)
            return;
        x86_io_lock_acquire ();
        vga.last_refresh_ms = now;
        atomic_store_explicit (&vga.dirty, 0, memory_order_release);
        do_render = vga_capture_snap (&vga_snap);
        x86_io_lock_release ();
    }
    if (!do_render)
        return;

    uint32 w = 640u, h = 400u;
    uint32 *fb = vga_render_from_snap (&vga_snap, &w, &h);
    if (!fb || w != vga_win_w || h != vga_win_h)
        return;
    vid_draw (0, 0, (int32)w, (int32)h, fb);
    vid_refresh ();
}

t_stat x86_vga_set_window (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    if (val)
        return x86_vga_open_window (&vga_dev);
    if (vga_vid_open) {
        vid_close ();
        vga_vid_open = FALSE;
        vga_win_w = vga_win_h = 0;
        vga_pending_w = vga_pending_h = vga_pending_since_ms = 0;
        vga_fs_retry_stage = 0;
        x86_fb_hotkey_reset (&vga_hotkey);
        vga_paste_clear ();
    }
    return SCPE_OK;
}
#else
void x86_vga_check_close (void)
{
}

void x86_vga_refresh (void)
{
}

t_stat x86_vga_set_window (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)val;
    (void)cptr;
    (void)desc;
    return SCPE_NOFNC;
}
#endif

/* SET VGA FULLSCREEN / NOFULLSCREEN: persist preference and toggle active SDL2 window. */
t_stat x86_vga_set_fullscreen (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    t_bool want = (val != 0);
    atomic_store_explicit (&vga_fullscreen_wanted, want ? 1 : 0, memory_order_release);
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    vga_fs_retry_stage = 0u;
    if (vga_vid_open)
        (void)vid_set_fullscreen (want);
#endif
    return SCPE_OK;
}

/* SHOW VGA / SHOW VGA FULLSCREEN: print deterministic fullscreen state. */
t_stat x86_vga_show_fullscreen (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    t_bool on = atomic_load_explicit (&vga_fullscreen_wanted, memory_order_acquire) ? TRUE : FALSE;
    fprintf (st, "fullscreen=%s\n", on ? "ON" : "OFF");
    return SCPE_OK;
}

int x86_vga_get_stretch (void)
{
    return atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire);
}

/* SET VGA STRETCH / NOSTRETCH: persist aspect-stretch preference and reopen if open. */
t_stat x86_vga_set_stretch (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    int want = val ? 1 : 0;
    int prev = atomic_exchange_explicit (&vga_stretch_wanted, want, memory_order_acq_rel);
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    if (vga_vid_open && prev != want) {
        if (vga_fs_retry_stage == 0u)
            atomic_store_explicit (&vga_fullscreen_wanted,
                                   vid_is_fullscreen () ? 1 : 0,
                                   memory_order_release);
        vid_close ();
        vga_vid_open = FALSE;
        (void)x86_vga_open_window (&vga_dev);
    }
#else
    (void)prev;
#endif
    return SCPE_OK;
}

/* SHOW VGA / SHOW VGA STRETCH: print deterministic aspect-stretch state. */
t_stat x86_vga_show_stretch (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    t_bool on = atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire) ? TRUE : FALSE;
    fprintf (st, "stretch=%s\n", on ? "ON" : "OFF");
    return SCPE_OK;
}

/* Periodic poll: console stdin + paced XT scancodes -> i8042 IRQ 1 + SDL refresh */
t_stat x86_vga_poll (void)
{
    int32 c = sim_poll_kbd ();
    if (c == SCPE_STOP)
        return SCPE_STOP;
    if (c >= SCPE_KFLAG) {
        uint8 ch = (uint8)(c & 0x7Fu);
        vga_last_act_ms = sim_os_msec ();
        x86_kbd_inject_ascii (ch);
    }
    vga_paste_drain_one ();
    if (!kbd_q_has () && kbd.pace_head != kbd.pace_tail) {
        uint8 sc = kbd.pace_q[kbd.pace_tail];
        kbd.pace_tail = (kbd.pace_tail + 1u) % KBD_PACE_QSIZE;
        kbd_q_push (sc, FALSE);
    }
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    vga_poll_sdl_input ();
#endif
    return SCPE_OK;
}

/* SET VGA MOUSE=<dx>:<dy>:<btn>: inject one 3-byte PS/2 mouse packet */
t_stat x86_vga_set_mouse (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    if (!cptr || !*cptr)
        return SCPE_ARG;
    int dx = 0, dy = 0, btn = 0;
    if (sscanf (cptr, "%d:%d:%d", &dx, &dy, &btn) < 2 &&
        sscanf (cptr, "%d,%d,%d", &dx, &dy, &btn) < 2)
        return SCPE_ARG;
    if (dx > 127) dx = 127; else if (dx < -127) dx = -127;
    if (dy > 127) dy = 127; else if (dy < -127) dy = -127;
    uint8 btns = (uint8)(btn & 7);
    kbd.mouse_buttons = btns;
    uint8 hdr = (uint8)(0x08u | btns | ((dx < 0) ? 0x10u : 0u) | ((dy < 0) ? 0x20u : 0u));
    uint8 pkt[3] = { hdr, (uint8)(dx & 0xFF), (uint8)(dy & 0xFF) };
    kbd_q_push_atomic (pkt, 3u, TRUE);
    return SCPE_OK;
}

/* SHOW VGA TEXT: render current 80x25 VGA text buffer (0xB8000) to stream */
t_stat x86_vga_show_text (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    const uint8 *txt = vga.text_ram;
    uint32 mask = (uint32)(sizeof (vga.text_ram) - 1u);
    uint32 start_addr = ((uint32)vga.crtc[0x0C] << 8) | vga.crtc[0x0D];
    uint32 base = (start_addr * 2u) & mask;
    fprintf (st, "--- VGA 80x25 Text Screen (0xB8000 + 0x%04X) ---\n", base);
    for (int row = 0; row < 25; row++) {
        char line[81];
        int last = -1;
        for (int col = 0; col < 80; col++) {
            uint8 ch = txt[(base + (uint32)(row * 80 + col) * 2u) & mask];
            char c = (ch >= 32 && ch < 127) ? (char)ch : ' ';
            line[col] = c;
            if (c != ' ')
                last = col;
        }
        line[last + 1] = '\0';
        if (last >= 0)
            fprintf (st, "%02d| %s\n", row, line);
    }
    return SCPE_OK;
}

/* SHOW VGA MODE: inspect active video geometry, bpp, LFB, and pixel activity */
t_stat x86_vga_show_mode (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    uint32 w = 0, h = 0, bpp = 0, stride = 0;
    const char *mdesc = NULL;
    vga_detect_geometry (&w, &h, &bpp, &stride, &mdesc);
    uint32 rw = 0, rh = 0;
    uint32 *fb = vga_render_frame (&rw, &rh);
    uint32 nonblack = 0;
    if (fb) {
        uint32 n = rw * rh;
        for (uint32 i = 0; i < n; i++)
            if ((fb[i] & 0x00FFFFFFu) != 0)
                nonblack++;
    }
    uint8 imr0 = 0, irr0 = 0, isr0 = 0, imr1 = 0, irr1 = 0, isr1 = 0;
    x86_pic_get_debug (&imr0, &irr0, &isr0, &imr1, &irr1, &isr1);
    fprintf (st, "VGA Mode: %s | %ux%u | %u bpp | stride=%u | VBE=%s | LFB=%08X | bank=%u | a000_wr=%u | s3_ge=%u | s3(%02X/%02X/%02X/%02X/%02X/%04X cr01=%02X cr13=%02X cr51=%02X sr15=%02X sr18=%02X cr5d=%02X cr12=%02X cr07=%02X cr5e=%02X) | kbd(cmd=%02X q=%u/%u pace=%u/%u mouse=%d) | pic(%02X/%02X/%02X %02X/%02X/%02X) | nonblack=%u/%u\n",
             mdesc, w, h, bpp, stride, vga.vbe_enabled ? "ON" : "OFF",
             x86_vga_get_lfb_base (), vga.svga_bank, vga.a000_wr_cnt, vga.s3_ge_ops,
             vga.crtc[0x31], vga.crtc[0x50], vga.crtc[0x53], vga.crtc[0x58],
             vga.crtc[0x67], vga.s3_advfunc,
             vga.crtc[0x01], vga.crtc[0x13], vga.crtc[0x51], vga.seq[0x15], vga.seq[0x18],
             vga.crtc[0x5D], vga.crtc[0x12], vga.crtc[0x07], vga.crtc[0x5E],
             kbd.cmd_byte, kbd.q_head, kbd.q_tail, kbd.pace_head, kbd.pace_tail,
             (int)kbd.mouse_enabled,
             imr0, irr0, isr0, imr1, irr1, isr1,
             nonblack, rw * rh);
    return SCPE_OK;
}

/* SET VGA SCREENSHOT=<path.ppm>: dump current rendered framebuffer to P6 PPM */
t_stat x86_vga_set_screenshot (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    if (!cptr || !*cptr)
        return SCPE_ARG;
    uint32 w = 0, h = 0;
    uint32 *fb = vga_render_frame (&w, &h);
    if (!fb || w == 0 || h == 0)
        return SCPE_MEM;
    FILE *f = fopen (cptr, "wb");
    if (!f)
        return SCPE_OPENERR;
    fprintf (f, "P6\n%u %u\n255\n", w, h);
    uint8 *row = (uint8 *)malloc ((size_t)w * 3u);
    if (!row) {
        fclose (f);
        return SCPE_MEM;
    }
    for (uint32 y = 0; y < h; y++) {
        const uint32 *src = &fb[y * w];
        for (uint32 x = 0; x < w; x++) {
            uint32 p = src[x];
            row[x * 3u + 0u] = (uint8)((p >> 16) & 0xFFu);
            row[x * 3u + 1u] = (uint8)((p >> 8)  & 0xFFu);
            row[x * 3u + 2u] = (uint8)(p & 0xFFu);
        }
        fwrite (row, 1, (size_t)w * 3u, f);
    }
    free (row);
    fclose (f);
    return SCPE_OK;
}
