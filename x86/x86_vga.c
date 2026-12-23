/*
 * Copyright (c) 2026 Richard Fogle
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
 *   - VBE 2.0 / Bochs Dispi & S3 Trio64V+ SVGA modes up to 1920x1080 at 4/8/15/16/24/32 bpp
 *
 * References:
 *   - IBM VGA Technical Reference (Graphics Controller, Sequencer, CRTC, DAC)
 *   - S3 Trio64V+ Integrated Graphics/Video Accelerator Databook
 *   - VESA BIOS Extension (VBE) Core Functions Standard v2.0
 *   - IBM PS/2 Technical Reference (8042 Keyboard/Auxiliary Controller)
 */

#include "x86_defs.h"
#include "sim_video.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define X86_VGA_MAX_W       1920u
#define X86_VGA_MAX_H       1080u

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
    uint8  seq_idx, seq[8];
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

    uint8 *vram;                    /* 16 MB VRAM (allocated once) */
    uint8  text_ram[32768];         /* 0xB8000-0xBFFFF text buffer */
    t_bool dirty;
    uint32 last_refresh_ms;
    uint32 a000_wr_cnt;
} vga;

static uint32 *vga_fb = NULL;       /* ARGB8888 render target (up to 1920x1080) */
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
    uint32 need = w * h;
    if (need == 0)
        return NULL;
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
    vga.lfb_base = base & 0xFF000000u;
}

/* =========================================================================
 * i8042 PS/2 Keyboard & Mouse Controller (0x60 / 0x64, IRQ 1 / IRQ 12)
 * ========================================================================= */
#define KBD_QSIZE           256
#define KBD_PACE_QSIZE      512

static struct {
    uint8  cmd_byte;
    uint8  out_port;
    uint8  pending_cmd;
    uint8  q[KBD_QSIZE];
    uint8  q_aux[KBD_QSIZE];        /* 1 = AUX (PS/2 mouse, IRQ 12), 0 = KBD (IRQ 1) */
    uint32 q_head, q_tail;
    uint8  pace_q[KBD_PACE_QSIZE];
    uint32 pace_head, pace_tail;
    /* PS/2 mouse state */
    t_bool mouse_enabled;
    uint8  mouse_expect_arg;        /* Pending arg byte for 0xE8/0xF3 */
    uint8  mouse_rate;
    uint8  mouse_res;
    uint8  mouse_buttons;
} kbd;

static void kbd_pace_push (uint8 sc)
{
    uint32 next = (kbd.pace_head + 1u) % KBD_PACE_QSIZE;
    if (next != kbd.pace_tail) {
        kbd.pace_q[kbd.pace_head] = sc;
        kbd.pace_head = next;
    }
}

static void kbd_update_irqs (void)
{
    if (!vga.cb || !vga.cb->irq_set)
        return;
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

static uint8 kbd_q_pop (void)
{
    if (kbd.q_head == kbd.q_tail)
        return 0;
    uint8 b = kbd.q[kbd.q_tail];
    kbd.q_tail = (kbd.q_tail + 1u) % KBD_QSIZE;
    kbd_update_irqs ();
    return b;
}

static t_bool kbd_q_has (void)
{
    return kbd.q_head != kbd.q_tail;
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
    case 0xFFu: /* Reset */
        kbd.mouse_enabled = FALSE;
        kbd.mouse_rate = 100;
        kbd.mouse_res = 2;
        kbd_q_push (0xFAu, TRUE);
        kbd_q_push (0xAAu, TRUE);
        kbd_q_push (0x00u, TRUE);
        break;
    case 0xF2u: /* Get Device ID */
        kbd_q_push (0xFAu, TRUE);
        kbd_q_push (0x00u, TRUE);   /* Standard 3-byte PS/2 mouse */
        break;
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
    case 0xE9u: /* Status Request */
        kbd_q_push (0xFAu, TRUE);
        kbd_q_push ((uint8)((kbd.mouse_enabled ? 0x20u : 0x00u) | (kbd.mouse_buttons & 0x07u)), TRUE);
        kbd_q_push (kbd.mouse_res, TRUE);
        kbd_q_push (kbd.mouse_rate, TRUE);
        break;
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
    vga.gc[8]  = 0xFFu;             /* Bit Mask: all 8 bits */
    /* S3 Trio64V+ identification defaults */
    vga.crtc[0x2D] = 0x88u;         /* Chip ID high (8811) */
    vga.crtc[0x2E] = 0x11u;         /* Chip ID low */
    vga.crtc[0x2F] = 0x00u;         /* Revision */
    vga.crtc[0x30] = 0xE1u;         /* Trio64V+ Chip ID */
    vga.crtc[0x36] = 0x1Au;         /* PCI bus, 4 MB+ DRAM */
    vga_init_default_dac ();
    vga.dirty = TRUE;

    memset (&kbd, 0, sizeof (kbd));
    kbd.cmd_byte = 0x45u;           /* IRQ1 enabled, IRQ12 off until PS/2 mouse driver enables it */
    kbd.out_port = 0xDFu;           /* A20 enabled when written */
    kbd.mouse_rate = 100;
    kbd.mouse_res = 2;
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
        vga.vbe_virt_w = (vga.vbe_reg[VBE_DISPI_INDEX_VIRT_WIDTH] >= w)
                         ? vga.vbe_reg[VBE_DISPI_INDEX_VIRT_WIDTH] : w;
        if (!(en & VBE_DISPI_NOCLEARMEM) && vga.vram) {
            uint32 bytes = (bpp == 4u) ? (4u * 65536u) : (vga.vbe_virt_w * h * ((bpp + 7u) / 8u));
            if (bytes > X86_VGA_VRAM_SIZE) bytes = X86_VGA_VRAM_SIZE;
            memset (vga.vram, 0, bytes);
        }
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
        if (kbd_q_has ()) {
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
    case 0x3C5: *out = vga.seq[vga.seq_idx & 7u]; return TRUE;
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
    case 0x3D5: *out = vga.crtc[vga.crtc_idx & 0x7Fu]; return TRUE;
    case 0x3DA:
        vga.attr_flip = FALSE;
        vga.status ^= 0x09u; /* Toggle display enable / VBlank */
        *out = vga.status;
        return TRUE;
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
        case 0x20: kbd_q_push (kbd.cmd_byte, FALSE); break;
        case 0x60: kbd.pending_cmd = b; break;
        case 0xA7: kbd.cmd_byte |= 0x20u; break;        /* disable aux */
        case 0xA8: kbd.cmd_byte &= (uint8)~0x20u; break;/* enable aux */
        case 0xA9: kbd_q_push (0x00u, FALSE); break;    /* aux port OK */
        case 0xAA: kbd_q_push (0x55u, FALSE); break;    /* self-test OK */
        case 0xAB: kbd_q_push (0x00u, FALSE); break;    /* kbd port OK */
        case 0xAD: kbd.cmd_byte |= 0x10u; break;        /* disable kbd */
        case 0xAE: kbd.cmd_byte &= (uint8)~0x10u; break;/* enable kbd */
        case 0xD0: kbd_q_push (kbd.out_port, FALSE); break;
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
                x86_tlb_flush_all ();
            }
            kbd.pending_cmd = 0;
        } else if (kbd.pending_cmd == 0xD3u) {
            kbd_q_push (b, TRUE);
            kbd.pending_cmd = 0;
        } else if (kbd.pending_cmd == 0xD4u) {
            kbd.pending_cmd = 0;
            mouse_handle_cmd (b);
        } else if (b == 0xFFu) {
            kbd_q_push (0xFAu, FALSE); /* ACK */
            kbd_q_push (0xAAu, FALSE); /* BAT OK */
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
    case 0x3C5: vga.seq[vga.seq_idx & 7u] = b; vga.dirty = TRUE; return TRUE;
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
        /* Keep S3 Trio64V+ read-only ID registers intact */
        if (idx != 0x2Du && idx != 0x2Eu && idx != 0x30u)
            vga.crtc[idx] = b;
        if (idx == 0x35u)
            vga.svga_bank = (vga.svga_bank & ~0x0Fu) | (b & 0x0Fu);
        else if (idx == 0x51u)
            vga.svga_bank = (vga.svga_bank & 0x0Fu) | (((uint32)(b & 0x0Cu)) << 2);
        else if (idx == 0x6Au)
            vga.svga_bank = b & 0x3Fu;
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

static t_bool vga_kbd_io_rd (uint16 port, uint32 size, uint32 *val)
{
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

    if (paddr >= 0xB8000u && !(vga.gc[6] & 0x01u) && !vga.vbe_enabled) {
        *val = vga.text_ram[paddr - 0xB8000u];
        return TRUE;
    }
    if (paddr < 0xB0000u) {
        uint32 off = paddr - 0xA0000u;
        vga.a000_wr_cnt++;
        if (vga_is_linear_banked ()) {
            uint32 a = (vga.svga_bank << 16) + off;
            *val = (vga.vram && a < X86_VGA_VRAM_SIZE) ? vga.vram[a] : 0xFFu;
            return TRUE;
        }
        *val = vga_planar_rd8 (off);
        return TRUE;
    }
    *val = 0xFFu;
    return TRUE;
}

static t_bool vga_mem_wr (uint32 paddr, uint32 val, uint32 size)
{
    uint32 lfb = vga.lfb_base ? vga.lfb_base : X86_VGA_LFB_BASE;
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

    if (paddr >= 0xB8000u && !(vga.gc[6] & 0x01u) && !vga.vbe_enabled) {
        vga.text_ram[paddr - 0xB8000u] = (uint8)(val & 0xFFu);
        vga.dirty = TRUE;
        return TRUE;
    }
    if (paddr < 0xB0000u) {
        uint32 off = paddr - 0xA0000u;
        vga.a000_wr_cnt++;
        if (vga_is_linear_banked ()) {
            uint32 a = (vga.svga_bank << 16) + off;
            if (vga.vram && a < X86_VGA_VRAM_SIZE)
                vga.vram[a] = (uint8)(val & 0xFFu);
            vga.dirty = TRUE;
            return TRUE;
        }
        vga_planar_wr8 (off, (uint8)(val & 0xFFu));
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
        } else if (*p == '\\' && (p[1] == 'c' || p[1] == 'C')) {
            kbd_pace_push (0x1Du); kbd_pace_push (0x01u);   /* Ctrl+Esc (Start Menu) */
            kbd_pace_push (0x81u); kbd_pace_push (0x9Du);
            p++;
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

static void vga_detect_geometry (uint32 *out_w, uint32 *out_h, uint32 *out_bpp,
                                 uint32 *out_stride, const char **out_desc)
{
    if (vga.vbe_enabled && vga.vbe_w >= 320u && vga.vbe_h >= 200u) {
        *out_w = vga.vbe_w;
        *out_h = vga.vbe_h;
        *out_bpp = vga.vbe_bpp;
        if (vga.vbe_bpp == 4u)
            *out_stride = vga.vbe_virt_w / 8u;
        else
            *out_stride = vga.vbe_virt_w * ((vga.vbe_bpp + 7u) / 8u);
        *out_desc = "VBE SVGA";
        return;
    }
    if ((vga.gc[6] & 0x01u) == 0) {
        *out_w = 640u;
        *out_h = 400u;
        *out_bpp = 0u;      /* Text mode */
        *out_stride = 160u;
        *out_desc = "VGA Text 80x25";
        return;
    }
    /* S3 Trio64V+ extended CRTC mode (when S3.DRV enables enhanced addressing) */
    if ((vga.crtc[0x31] & 0x08u) || (vga.crtc[0x58] & 0x10u)) {
        uint32 hd = (uint32)vga.crtc[1] | (((uint32)vga.crtc[0x5D] & 0x02u) << 7);
        uint32 vd = (uint32)vga.crtc[0x12] |
                    (((uint32)vga.crtc[7] & 0x02u) << 7) |
                    (((uint32)vga.crtc[7] & 0x40u) << 3) |
                    (((uint32)vga.crtc[0x5E] & 0x02u) << 9);
        uint32 w = (hd + 1u) * 8u;
        uint32 h = vd + 1u;
        uint8  cm = (vga.crtc[0x67] >> 4) & 0x0Fu;
        uint32 bpp = (cm >= 0x0Du) ? 32u : (cm >= 0x05u) ? 16u : (cm >= 0x03u) ? 15u : 8u;
        uint32 off_reg = (uint32)vga.crtc[0x13] | (((uint32)vga.crtc[0x51] & 0x30u) << 4);
        if (w >= 320u && w <= X86_VGA_MAX_W && h >= 200u && h <= X86_VGA_MAX_H) {
            *out_w = w;
            *out_h = h;
            *out_bpp = bpp;
            *out_stride = off_reg ? (off_reg * 8u) : (w * ((bpp + 7u) / 8u));
            *out_desc = "S3 Trio64V+ SVGA";
            return;
        }
    }
    /* Mode 13h (Chain-4 320x200 256-color) */
    if (vga.seq[4] & 0x08u) {
        *out_w = 640u;
        *out_h = 400u;
        *out_bpp = 8u;
        *out_stride = 320u;
        *out_desc = "VGA Mode 13h (320x200x8 -> 2x)";
        return;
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
}

static uint32 *vga_render_frame (uint32 *out_w, uint32 *out_h)
{
    uint32 w = 640u, h = 400u, bpp = 0u, stride = 160u;
    const char *desc = NULL;
    vga_detect_geometry (&w, &h, &bpp, &stride, &desc);
    *out_w = w;
    *out_h = h;

    uint32 *fb = vga_ensure_fb (w, h);
    if (!fb)
        return NULL;

    /* 80x25 Text Mode (640x400) */
    if (bpp == 0u) {
        const uint8 *txt = vga.text_ram;
        for (uint32 row = 0; row < 25u; row++) {
            for (uint32 col = 0; col < 80u; col++) {
                uint8 ch = txt[(row * 80u + col) * 2u];
                uint8 attr = txt[(row * 80u + col) * 2u + 1u];
                uint32 fg = vga_pal16[attr & 0x0Fu];
                uint32 bg = vga_pal16[(attr >> 4) & 0x0Fu];
                uint32 font_pa = 0xFFA6Eu + (uint32)(ch & 0x7Fu) * 8u;
                for (uint32 gy = 0; gy < 8u; gy++) {
                    uint8 bits = x86_phys_rd8 (font_pa + gy);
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

    if (!vga.vram) {
        memset (fb, 0, (size_t)(w * h) * sizeof (uint32));
        return fb;
    }

    /* 4bpp Planar Graphics (Mode 12h 640x480, Mode 6Ah/102h 800x600, etc.) */
    if (bpp == 4u) {
        uint32 pal[16];
        for (int i = 0; i < 16; i++)
            pal[i] = vga_dac_argb (vga.attr[i] & 0x3Fu);
        uint32 start = ((uint32)vga.crtc[0x0C] << 8) | vga.crtc[0x0D];
        for (uint32 y = 0; y < h; y++) {
            uint32 row_off = (start + y * stride) & 0xFFFFu;
            uint32 *dst = &fb[y * w];
            uint32 xbytes = w >> 3;
            for (uint32 xb = 0; xb < xbytes; xb++) {
                uint32 a = (row_off + xb) & 0xFFFFu;
                uint8 b0 = vga.vram[0x00000u + a];
                uint8 b1 = vga.vram[0x10000u + a];
                uint8 b2 = vga.vram[0x20000u + a];
                uint8 b3 = vga.vram[0x30000u + a];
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
    if (!vga.vbe_enabled && (vga.seq[4] & 0x08u) && !(vga.crtc[0x31] & 0x08u)) {
        for (uint32 y = 0; y < 200u; y++) {
            uint32 *p0 = &fb[(y * 2u) * 640u];
            uint32 *p1 = p0 + 640u;
            const uint8 *src = &vga.vram[y * 320u];
            for (uint32 x = 0; x < 320u; x++) {
                uint32 argb = vga_dac_argb (src[x]);
                p0[x * 2u] = p0[x * 2u + 1u] = p1[x * 2u] = p1[x * 2u + 1u] = argb;
            }
        }
        return fb;
    }

    /* Packed Linear/Banked SVGA: 8 / 15 / 16 / 24 / 32 bpp (up to 1920x1080) */
    uint32 xoff = vga.vbe_enabled ? vga.vbe_reg[VBE_DISPI_INDEX_X_OFFSET] : 0u;
    uint32 yoff = vga.vbe_enabled ? vga.vbe_reg[VBE_DISPI_INDEX_Y_OFFSET] : 0u;
    uint32 bpp_bytes = (bpp + 7u) / 8u;

    if (bpp == 8u) {
        uint32 pal256[256];
        for (uint32 i = 0; i < 256u; i++)
            pal256[i] = vga_dac_argb ((uint8)i);
        for (uint32 y = 0; y < h; y++) {
            uint32 base = (y + yoff) * stride + xoff;
            uint32 *dst = &fb[y * w];
            if (base + w <= X86_VGA_VRAM_SIZE) {
                const uint8 *src = &vga.vram[base];
                for (uint32 x = 0; x < w; x++)
                    dst[x] = pal256[src[x]];
            }
        }
    } else if (bpp == 15u || bpp == 16u) {
        for (uint32 y = 0; y < h; y++) {
            uint32 base = (y + yoff) * stride + xoff * 2u;
            uint32 *dst = &fb[y * w];
            if (base + w * 2u <= X86_VGA_VRAM_SIZE) {
                const uint8 *src = &vga.vram[base];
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
            uint32 base = (y + yoff) * stride + xoff * 3u;
            uint32 *dst = &fb[y * w];
            if (base + w * 3u <= X86_VGA_VRAM_SIZE) {
                const uint8 *src = &vga.vram[base];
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
            uint32 base = (y + yoff) * stride + xoff * bpp_bytes;
            uint32 *dst = &fb[y * w];
            if (base + w * 4u <= X86_VGA_VRAM_SIZE) {
                const uint8 *src = &vga.vram[base];
                for (uint32 x = 0; x < w; x++) {
                    uint32 b = src[x * 4u + 0u];
                    uint32 g = src[x * 4u + 1u];
                    uint32 r = src[x * 4u + 2u];
                    dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
    }
    return fb;
}

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
/* Dynamic SDL2 framebuffer window (auto-resizes 640x400 -> 640x480 -> 800x600 -> 1920x1080) */
static t_bool vga_vid_open = FALSE;
static uint32 vga_win_w = 0, vga_win_h = 0;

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
    default:                 return 0;
    }
}

t_stat x86_vga_open_window (DEVICE *dptr)
{
    uint32 w = 640u, h = 400u, bpp = 0u, stride = 0u;
    const char *desc = NULL;
    vga_detect_geometry (&w, &h, &bpp, &stride, &desc);
    if (vga_vid_open && vga_win_w == w && vga_win_h == h)
        return SCPE_OK;
    if (vga_vid_open) {
        vid_close ();
        vga_vid_open = FALSE;
    }
    t_stat r = vid_open (dptr, "SIMH-NG Dual Pentium Pro 200 SVGA", w, h, SIM_VID_RESIZABLE);
    if (r == SCPE_OK) {
        vga_vid_open = TRUE;
        vga_win_w = w;
        vga_win_h = h;
        vga.dirty = TRUE;
    }
    return r;
}

static void vga_poll_sdl_input (void)
{
    if (!vga_vid_open)
        return;
    SIM_KEY_EVENT kev;
    while (vid_poll_kb (&kev) == SCPE_OK) {
        t_bool ext = FALSE;
        uint8 sc = vga_sim_key_to_xt (kev.key, &ext);
        if (sc) {
            if (ext) kbd_pace_push (0xE0u);
            if (kev.state == SIM_KEYPRESS_UP)
                sc |= 0x80u;
            kbd_pace_push (sc);
        }
    }
    SIM_MOUSE_EVENT mev;
    while (vid_poll_mouse (&mev) == SCPE_OK) {
        uint8 btns = (uint8)((mev.b1_state ? 1u : 0u) |
                             (mev.b3_state ? 2u : 0u) |
                             (mev.b2_state ? 4u : 0u));
        kbd.mouse_buttons = btns;
        if (!kbd.mouse_enabled)
            continue;
        int32 dx = mev.x_rel;
        int32 dy = -mev.y_rel;      /* PS/2 +Y is upward, SDL +Y is downward */
        if (dx > 127) dx = 127; else if (dx < -127) dx = -127;
        if (dy > 127) dy = 127; else if (dy < -127) dy = -127;
        uint8 hdr = (uint8)(0x08u | btns | ((dx < 0) ? 0x10u : 0u) | ((dy < 0) ? 0x20u : 0u));
        kbd_q_push (hdr, TRUE);
        kbd_q_push ((uint8)(dx & 0xFF), TRUE);
        kbd_q_push ((uint8)(dy & 0xFF), TRUE);
    }
}

void x86_vga_refresh (void)
{
    if (!vga_vid_open)
        return;
    vga_poll_sdl_input ();

    uint32 now = sim_os_msec ();
    if (!vga.dirty || (now - vga.last_refresh_ms) < 33u)
        return;
    vga.last_refresh_ms = now;
    vga.dirty = FALSE;

    uint32 w = 640u, h = 400u;
    uint32 *fb = vga_render_frame (&w, &h);
    if (!fb)
        return;
    if (w != vga_win_w || h != vga_win_h) {
        vid_close ();
        vga_vid_open = FALSE;
        if (vid_open (&vga_dev, "SIMH-NG Dual Pentium Pro 200 SVGA", w, h, SIM_VID_RESIZABLE) != SCPE_OK)
            return;
        vga_vid_open = TRUE;
        vga_win_w = w;
        vga_win_h = h;
    }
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
    }
    return SCPE_OK;
}
#else
t_stat x86_vga_set_window (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)val;
    (void)cptr;
    (void)desc;
    return SCPE_NOFNC;
}
#endif

/* Periodic poll: console stdin + paced XT scancodes -> i8042 IRQ 1 + SDL refresh */
t_stat x86_vga_poll (void)
{
    int32 c = sim_poll_kbd ();
    if (c == SCPE_STOP)
        return SCPE_STOP;
    if (c >= SCPE_KFLAG) {
        uint8 ch = (uint8)(c & 0x7Fu);
        x86_kbd_inject_ascii (ch);
    }
    if (!kbd_q_has () && kbd.pace_head != kbd.pace_tail) {
        uint8 sc = kbd.pace_q[kbd.pace_tail];
        kbd.pace_tail = (kbd.pace_tail + 1u) % KBD_PACE_QSIZE;
        kbd_q_push (sc, FALSE);
    }
#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    x86_vga_refresh ();
#endif
    return SCPE_OK;
}

/* SHOW VGA TEXT: render current 80x25 VGA text buffer (0xB8000) to stream */
t_stat x86_vga_show_text (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    const uint8 *txt = vga.text_ram;
    fprintf (st, "--- VGA 80x25 Text Screen (0xB8000) ---\n");
    for (int row = 0; row < 25; row++) {
        char line[81];
        int last = -1;
        for (int col = 0; col < 80; col++) {
            uint8 ch = txt[(row * 80 + col) * 2];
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
    fprintf (st, "VGA Mode: %s | %ux%u | %u bpp | stride=%u | VBE=%s | LFB=%08X | bank=%u | a000_wr=%u | nonblack=%u/%u\n",
             mdesc, w, h, bpp, stride, vga.vbe_enabled ? "ON" : "OFF",
             x86_vga_get_lfb_base (), vga.svga_bank, vga.a000_wr_cnt, nonblack, rw * rh);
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
