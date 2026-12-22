/*
 * Copyright (c) 2026 Richard Fogle
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_vga.c: Clean-room VGA/SVGA register & framebuffer model (0x3C0-0x3DF,
 * 0xA0000-0xBFFFF) and i8042 PS/2 keyboard/mouse controller (0x60/0x64)
 * registered via thin X86_PERIPH_OPS callbacks.
 *
 * Reference: IBM VGA Technical Reference, S3 Trio64V+ Programmer's Guide,
 * and IBM PS/2 Technical Reference (8042 Keyboard/Auxiliary Controller).
 */

#include "x86_defs.h"
#include <string.h>

/* =========================================================================
 * VGA Registers & 256 KB VRAM (mapped through 0xA0000-0xBFFFF)
 * ========================================================================= */
static struct {
    const X86_BUS_CB *cb;
    uint8 misc_out;
    uint8 seq_idx, seq[8];
    uint8 crtc_idx, crtc[32];
    uint8 gc_idx, gc[16];
    uint8 attr_idx, attr[32];
    t_bool attr_flip;
    uint8 dac_rd_idx, dac_wr_idx, dac_sub;
    uint8 dac[256 * 3];
    uint8 status;
    uint8 vram[256u * 1024u];
} vga;

/* =========================================================================
 * i8042 PS/2 Keyboard & Mouse Controller (0x60 / 0x64)
 * ========================================================================= */
#define KBD_QSIZE           32

static struct {
    uint8  cmd_byte;
    uint8  out_port;
    uint8  pending_cmd;
    uint8  q[KBD_QSIZE];
    uint32 q_head, q_tail;
    t_bool aux_data;
} kbd;

static void kbd_q_push (uint8 b, t_bool aux)
{
    uint32 next = (kbd.q_head + 1u) % KBD_QSIZE;
    if (next != kbd.q_tail) {
        kbd.q[kbd.q_head] = b;
        kbd.q_head = next;
        kbd.aux_data = aux;
        if (vga.cb && vga.cb->irq_set)
            vga.cb->irq_set (vga.cb->ctx, aux ? 12u : 1u, TRUE);
    }
}

static uint8 kbd_q_pop (void)
{
    if (kbd.q_head == kbd.q_tail)
        return 0;
    uint8 b = kbd.q[kbd.q_tail];
    kbd.q_tail = (kbd.q_tail + 1u) % KBD_QSIZE;
    if (kbd.q_head == kbd.q_tail && vga.cb && vga.cb->irq_set) {
        vga.cb->irq_set (vga.cb->ctx, 1u, FALSE);
        vga.cb->irq_set (vga.cb->ctx, 12u, FALSE);
    }
    return b;
}

static t_bool kbd_q_has (void)
{
    return kbd.q_head != kbd.q_tail;
}

static void vga_kbd_reset (const X86_BUS_CB *cb)
{
    memset (&vga, 0, sizeof (vga));
    vga.cb = cb;
    vga.misc_out = 0x67u;
    memset (&kbd, 0, sizeof (kbd));
    kbd.cmd_byte = 0x45u;   /* IRQ1 enabled, translation on, system flag set */
    kbd.out_port = 0xDFu;   /* A20 enabled by default when written */
}

static t_bool vga_kbd_io_rd (uint16 port, uint32 size, uint32 *val)
{
    (void)size;
    /* i8042 PS/2 keyboard/mouse */
    if (port == 0x60u) {
        *val = kbd_q_pop ();
        return TRUE;
    }
    if (port == 0x64u) {
        uint8 st = 0x14u;   /* self-test passed, keyboard unlocked */
        if (kbd_q_has ()) {
            st |= 0x01u;    /* OBF */
            if (kbd.aux_data)
                st |= 0x20u;/* AUXB */
        }
        *val = st;
        return TRUE;
    }

    /* VGA registers */
    switch (port) {
    case 0x3C0: *val = vga.attr_idx; return TRUE;
    case 0x3C1: *val = vga.attr[vga.attr_idx & 0x1Fu]; return TRUE;
    case 0x3C2: *val = 0x10u; return TRUE;
    case 0x3C4: *val = vga.seq_idx; return TRUE;
    case 0x3C5: *val = vga.seq[vga.seq_idx & 7u]; return TRUE;
    case 0x3C7: *val = 0x03u; return TRUE;
    case 0x3C8: *val = vga.dac_wr_idx; return TRUE;
    case 0x3C9: {
        uint32 idx = ((uint32)vga.dac_rd_idx * 3u + vga.dac_sub) % sizeof (vga.dac);
        *val = vga.dac[idx];
        if (++vga.dac_sub >= 3) { vga.dac_sub = 0; vga.dac_rd_idx++; }
        return TRUE;
    }
    case 0x3CC: *val = vga.misc_out; return TRUE;
    case 0x3CE: *val = vga.gc_idx; return TRUE;
    case 0x3CF: *val = vga.gc[vga.gc_idx & 0x0Fu]; return TRUE;
    case 0x3D4: *val = vga.crtc_idx; return TRUE;
    case 0x3D5: *val = vga.crtc[vga.crtc_idx & 0x1Fu]; return TRUE;
    case 0x3DA:
        vga.attr_flip = FALSE;
        vga.status ^= 0x09u; /* Toggle display enable / VBlank */
        *val = vga.status;
        return TRUE;
    default:
        return FALSE;
    }
}

static t_bool vga_kbd_io_wr (uint16 port, uint32 val, uint32 size)
{
    (void)size;
    uint8 b = (uint8)(val & 0xFFu);

    /* i8042 PS/2 keyboard/mouse */
    if (port == 0x64u) {
        switch (b) {
        case 0x20: kbd_q_push (kbd.cmd_byte, FALSE); break;
        case 0x60: kbd.pending_cmd = b; break;
        case 0xAA: kbd_q_push (0x55u, FALSE); break; /* self-test OK */
        case 0xAB: kbd_q_push (0x00u, FALSE); break; /* kbd port OK */
        case 0xA9: kbd_q_push (0x00u, FALSE); break; /* aux port OK */
        case 0xD0: kbd_q_push (kbd.out_port, FALSE); break;
        case 0xD1: kbd.pending_cmd = b; break;
        case 0xD4: kbd.pending_cmd = b; break;
        default: break;
        }
        return TRUE;
    }
    if (port == 0x60u) {
        if (kbd.pending_cmd == 0x60u) {
            kbd.cmd_byte = b;
            kbd.pending_cmd = 0;
        } else if (kbd.pending_cmd == 0xD1u) {
            kbd.out_port = b;
            x86_sys.a20_enabled = (b & 0x02u) != 0;
            kbd.pending_cmd = 0;
        } else if (kbd.pending_cmd == 0xD4u) {
            /* Mouse ACK (0xFA) for Win95 PS/2 mouse probe */
            kbd_q_push (0xFAu, TRUE);
            kbd.pending_cmd = 0;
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
        else vga.attr[vga.attr_idx & 0x1Fu] = b;
        vga.attr_flip = !vga.attr_flip;
        return TRUE;
    case 0x3C2: vga.misc_out = b; return TRUE;
    case 0x3C4: vga.seq_idx = b; return TRUE;
    case 0x3C5: vga.seq[vga.seq_idx & 7u] = b; return TRUE;
    case 0x3C7: vga.dac_rd_idx = b; vga.dac_sub = 0; return TRUE;
    case 0x3C8: vga.dac_wr_idx = b; vga.dac_sub = 0; return TRUE;
    case 0x3C9: {
        uint32 idx = ((uint32)vga.dac_wr_idx * 3u + vga.dac_sub) % sizeof (vga.dac);
        vga.dac[idx] = b;
        if (++vga.dac_sub >= 3) { vga.dac_sub = 0; vga.dac_wr_idx++; }
        return TRUE;
    }
    case 0x3CE: vga.gc_idx = b; return TRUE;
    case 0x3CF: vga.gc[vga.gc_idx & 0x0Fu] = b; return TRUE;
    case 0x3D4: vga.crtc_idx = b; return TRUE;
    case 0x3D5: vga.crtc[vga.crtc_idx & 0x1Fu] = b; return TRUE;
    default:
        return FALSE;
    }
}

static t_bool vga_mem_rd (uint32 paddr, uint32 size, uint32 *val)
{
    (void)size;
    if (paddr >= 0xA0000u && paddr < 0xC0000u) {
        *val = vga.vram[paddr - 0xA0000u];
        return TRUE;
    }
    return FALSE;
}

static t_bool vga_mem_wr (uint32 paddr, uint32 val, uint32 size)
{
    (void)size;
    if (paddr >= 0xA0000u && paddr < 0xC0000u) {
        vga.vram[paddr - 0xA0000u] = (uint8)(val & 0xFFu);
        return TRUE;
    }
    return FALSE;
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
