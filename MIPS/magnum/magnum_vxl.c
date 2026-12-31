/* magnum_vxl.c: MIPS Magnum / Jazz VXL484 (Jaguar + Brooktree Bt484) Video

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   1. Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
   2. Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
   3. Neither the name of the copyright holder nor the names of its
      contributors may be used to endorse or promote products derived from
      this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [BT484]      Brooktree Bt484/Bt485 170 MHz Monolithic CMOS True-Color
                  RAMDAC Data Sheet (indexed palette, CR0..CR3, cursor regs)
     [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) Architecture
                  (VRAM PA 0x40000000 4 MB, control PA 0x60000000 4 MB:
                   +0x100000 Bt484 RAMDAC, +0x200000 clock/ctrl, +0x300000 board)
*/

#include "magnum_defs.h"
#include <string.h>

/* Bt484 register offsets within PA 0x60100000 (stride 8 or 1) [BT484] */
#define VXL_RAMDAC_BASE         0x100000u
#define VXL_RAMDAC_END          0x100100u
#define VXL_CLOCK_BASE          0x200000u
#define VXL_CLOCK_END           0x200200u
#define VXL_BOARD_BASE          0x300000u
#define VXL_BOARD_END           0x300200u

typedef struct {
    uint8  pal_wr_addr;
    uint8  pal_wr_comp;
    uint8  pal_rd_addr;
    uint8  pal_rd_comp;
    uint8  pix_mask;
    uint8  ovl_wr_addr;
    uint8  ovl_wr_comp;
    uint8  cr0;
    uint8  cr1;
    uint8  cr2;
    uint8  cr3;
    uint8  cur_x_lo;
    uint8  cur_x_hi;
    uint8  cur_y_lo;
    uint8  cur_y_hi;
    uint32 palette[256];
    uint32 ovl_pal[4];
    uint8  cur_ram[1024];
    uint32 clock_regs[64];
    uint32 board_regs[128];
    uint32 w;
    uint32 h;
    uint32 bpp;
    uint32 fill_addr;
    uint32 fill_color;
    t_bool irq_en;
    t_bool irq_pending;
    t_bool dirty;
} MAGNUM_VXL_STATE;

static MAGNUM_VXL_STATE vxl;

void magnum_vxl_reset(void)
{
    uint32 i;
    memset(&vxl, 0, sizeof(vxl));
    vxl.pix_mask = 0xFFu;
    vxl.w = 640u;
    vxl.h = 480u;
    vxl.bpp = 8u;
    for (i = 0u; i < 256u; i++) {
        uint8 v = (uint8)i;
        vxl.palette[i] = ((uint32)v << 16) | ((uint32)v << 8) | v;
    }
    vxl.dirty = TRUE;
}

t_bool magnum_vxl_dirty(void)
{
    return vxl.dirty;
}

void magnum_vxl_clear_dirty(void)
{
    vxl.dirty = FALSE;
}

void magnum_vxl_get_mode(uint32 *w, uint32 *h, uint32 *bpp)
{
    if (w) *w = vxl.w;
    if (h) *h = vxl.h;
    if (bpp) *bpp = vxl.bpp;
}

t_bool magnum_vxl_irq_en(void)
{
    return vxl.irq_en;
}

void magnum_vxl_vblank(void)
{
    if (vxl.irq_en) {
        vxl.irq_pending = TRUE;
        magnum_irq_set(MAGNUM_IRQ_VIDEO);
    }
}

uint32 magnum_vxl_pixel_rgb(uint32 x, uint32 y, const uint8 *vram, uint32 vram_size)
{
    uint32 rgb = 0u;
    if (vxl.bpp == 16u) {
        uint32 off = (y * vxl.w + x) * 2u;
        if (off + 2u <= vram_size) {
            uint16 p = (uint16)vram[off] | ((uint16)vram[off + 1u] << 8);
            uint32 r = ((p >> 10) & 0x1Fu) << 3;
            uint32 g = ((p >> 5) & 0x1Fu) << 3;
            uint32 b = (p & 0x1Fu) << 3;
            rgb = (r << 16) | (g << 8) | b;
        }
    } else {
        uint32 off = y * vxl.w + x;
        if (off < vram_size)
            rgb = vxl.palette[vram[off] & vxl.pix_mask];
    }

    /* Overlay 64x64 hardware cursor when CR2[1:0] != 0 [BT484] */
    if ((vxl.cr2 & 0x03u) != 0u) {
        int32 cx = (int32)((uint32)vxl.cur_x_lo | ((uint32)(vxl.cur_x_hi & 0x0Fu) << 8)) - 64;
        int32 cy = (int32)((uint32)vxl.cur_y_lo | ((uint32)(vxl.cur_y_hi & 0x0Fu) << 8)) - 64;
        if ((int32)x >= cx && (int32)x < cx + 64 && (int32)y >= cy && (int32)y < cy + 64) {
            uint32 rx = (uint32)((int32)x - cx);
            uint32 ry = (uint32)((int32)y - cy);
            uint32 bidx = ry * 8u + (rx >> 3);
            uint32 bit = 7u - (rx & 7u);
            uint32 plane0 = (vxl.cur_ram[bidx] >> bit) & 1u;
            uint32 plane1 = (vxl.cur_ram[512u + bidx] >> bit) & 1u;
            uint32 cp = plane0 | (plane1 << 1);
            if (cp != 0u)
                rgb = vxl.ovl_pal[cp];
        }
    }
    return rgb;
}

static t_uint64 vxl_ramdac_read(uint32 reg)
{
    switch (reg & 0x0Fu) {
    case 0x00u: return vxl.pal_wr_addr;
    case 0x01u: {
        uint32 rgb = vxl.palette[vxl.pal_rd_addr];
        uint32 val = (vxl.pal_rd_comp == 0u) ? ((rgb >> 16) & 0xFFu)
                   : (vxl.pal_rd_comp == 1u) ? ((rgb >> 8) & 0xFFu)
                                             : (rgb & 0xFFu);
        vxl.pal_rd_comp++;
        if (vxl.pal_rd_comp >= 3u) {
            vxl.pal_rd_comp = 0u;
            vxl.pal_rd_addr++;
        }
        return val;
    }
    case 0x02u: return vxl.pix_mask;
    case 0x03u: return vxl.pal_rd_addr;
    case 0x04u: return vxl.ovl_wr_addr;
    case 0x06u: return vxl.cr0;
    case 0x07u: return vxl.cr1;
    case 0x08u: return vxl.cr2;
    case 0x09u: return vxl.cr3;
    case 0x0Au: return 0x40u; /* Bt484 / Bt485 status/ID [BT484] */
    case 0x0Cu: return vxl.cur_x_lo;
    case 0x0Du: return vxl.cur_x_hi;
    case 0x0Eu: return vxl.cur_y_lo;
    case 0x0Fu: return vxl.cur_y_hi;
    default:    return 0u;
    }
}

static void vxl_ramdac_write(uint32 reg, uint32 val)
{
    uint8 b = (uint8)(val & 0xFFu);
    switch (reg & 0x0Fu) {
    case 0x00u:
        vxl.pal_wr_addr = b;
        vxl.pal_wr_comp = 0u;
        break;
    case 0x01u: {
        uint32 rgb = vxl.palette[vxl.pal_wr_addr];
        if (vxl.pal_wr_comp == 0u)
            rgb = (rgb & 0x00FFFFu) | ((uint32)b << 16);
        else if (vxl.pal_wr_comp == 1u)
            rgb = (rgb & 0xFF00FFu) | ((uint32)b << 8);
        else
            rgb = (rgb & 0xFFFF00u) | b;
        vxl.palette[vxl.pal_wr_addr] = rgb;
        vxl.pal_wr_comp++;
        if (vxl.pal_wr_comp >= 3u) {
            vxl.pal_wr_comp = 0u;
            vxl.pal_wr_addr++;
        }
        vxl.dirty = TRUE;
        break;
    }
    case 0x02u: vxl.pix_mask = b; vxl.dirty = TRUE; break;
    case 0x03u: vxl.pal_rd_addr = b; vxl.pal_rd_comp = 0u; break;
    case 0x04u: vxl.ovl_wr_addr = b; vxl.ovl_wr_comp = 0u; break;
    case 0x05u: {
        uint32 idx = vxl.ovl_wr_addr & 3u;
        uint32 rgb = vxl.ovl_pal[idx];
        if (vxl.ovl_wr_comp == 0u)
            rgb = (rgb & 0x00FFFFu) | ((uint32)b << 16);
        else if (vxl.ovl_wr_comp == 1u)
            rgb = (rgb & 0xFF00FFu) | ((uint32)b << 8);
        else
            rgb = (rgb & 0xFFFF00u) | b;
        vxl.ovl_pal[idx] = rgb;
        vxl.ovl_wr_comp++;
        if (vxl.ovl_wr_comp >= 3u) {
            vxl.ovl_wr_comp = 0u;
            vxl.ovl_wr_addr++;
        }
        vxl.dirty = TRUE;
        break;
    }
    case 0x06u: vxl.cr0 = b; vxl.dirty = TRUE; break;
    case 0x07u:
        vxl.cr1 = b;
        vxl.bpp = ((b & 0x60u) == 0x60u || (b & 0x60u) == 0x20u) ? 16u : 8u;
        vxl.dirty = TRUE;
        break;
    case 0x08u: vxl.cr2 = b; vxl.dirty = TRUE; break;
    case 0x09u: vxl.cr3 = b; vxl.dirty = TRUE; break;
    case 0x0Bu:
        vxl.cur_ram[vxl.pal_wr_addr & 0xFFu] = b;
        vxl.pal_wr_addr++;
        vxl.dirty = TRUE;
        break;
    case 0x0Cu: vxl.cur_x_lo = b; vxl.dirty = TRUE; break;
    case 0x0Du: vxl.cur_x_hi = b; vxl.dirty = TRUE; break;
    case 0x0Eu: vxl.cur_y_lo = b; vxl.dirty = TRUE; break;
    case 0x0Fu: vxl.cur_y_hi = b; vxl.dirty = TRUE; break;
    default: break;
    }
}

t_uint64 magnum_vxl_reg_read(uint32 off)
{
    if (off >= VXL_RAMDAC_BASE && off < VXL_RAMDAC_END)
        return vxl_ramdac_read((off - VXL_RAMDAC_BASE) >> 3);
    if (off >= VXL_CLOCK_BASE && off < VXL_CLOCK_END)
        return vxl.clock_regs[((off - VXL_CLOCK_BASE) >> 2) & 63u];
    if (off >= VXL_BOARD_BASE && off < VXL_BOARD_END) {
        uint32 rel = off - VXL_BOARD_BASE;
        /* Jaguar VBlank IRQ status register (0x300060): bit 0 = pending. */
        if (rel == 0x60u)
            return vxl.irq_pending ? 1u : 0u;
        return vxl.board_regs[(rel >> 2) & 127u];
    }
    return 0u;
}

void magnum_vxl_reg_write(uint32 off, uint32 val)
{
    if (off >= VXL_RAMDAC_BASE && off < VXL_RAMDAC_END) {
        vxl_ramdac_write((off - VXL_RAMDAC_BASE) >> 3, val);
    } else if (off >= VXL_CLOCK_BASE && off < VXL_CLOCK_END) {
        vxl.clock_regs[((off - VXL_CLOCK_BASE) >> 2) & 63u] = val;
        vxl.dirty = TRUE;
    } else if (off >= VXL_BOARD_BASE && off < VXL_BOARD_END) {
        uint32 rel = off - VXL_BOARD_BASE;
        uint32 idx = (rel >> 2) & 127u;
        vxl.board_regs[idx] = val;
        if (idx == 0u) {
            vxl.irq_pending = FALSE;
            magnum_irq_clr(MAGNUM_IRQ_VIDEO);
        }
        /* Jaguar VBlank IRQ status register (0x300060): write-1-to-clear. */
        if (rel == 0x60u && (val & 1u) != 0u) {
            vxl.irq_pending = FALSE;
            magnum_irq_clr(MAGNUM_IRQ_VIDEO);
        }
        /* Jaguar VBlank / palette-flush interrupt register (0x300068) observed in
         * Windows NT 4.0 MIPS JZVXL484.SYS. */
        if (rel == 0x68u) {
            vxl.irq_en = ((val & 1u) != 0u);
            if (!vxl.irq_en) {
                vxl.irq_pending = FALSE;
                magnum_irq_clr(MAGNUM_IRQ_VIDEO);
            }
        }
        /* Jaguar horizontal active width (0x300058) and vertical total (0x3000C8)
         * observed from Windows NT 4.0 MIPS JZVXL484.SYS mode programming. */
        if (rel == 0x58u && val >= 320u && val <= 1280u)
            vxl.w = val;
        else if (rel == 0xC8u && val >= 480u) {
            if (val <= 540u)      vxl.h = 480u;
            else if (val <= 660u) vxl.h = 600u;
            else if (val <= 820u) vxl.h = 768u;
            else                  vxl.h = 1024u;
        }
        vxl.dirty = TRUE;
    }
}

/* Jaguar hardware solid-rectangle fill & 1bpp glyph blit aperture at
 * PA 0x40400000..0x4040001F observed from Windows NT 4.0 MIPS JZVXL484.DLL:
 *   +0x00: destination VRAM byte offset
 *   +0x08: 8-bit fill color (op 2) or VRAM source glyph offset (op 0/1)
 *   +0x10: trigger command; width = bits [10:0], height = bits [20:11],
 *          op = bits [23:21]: 2 = solid fill, 0/1 = 1bpp LSB-first glyph blit
 *          using foreground color from Jaguar board register 0x300048. */
void magnum_vxl_fill_write(uint32 off, uint32 val, uint8 *vram, uint32 vram_size)
{
    uint32 rel = off & 0x1Fu;
    if (rel == 0x00u) {
        vxl.fill_addr = val;
    } else if (rel == 0x08u) {
        vxl.fill_color = val;
    } else if (rel == 0x10u && vram && vxl.w > 0u) {
        uint32 fw = val & 0x7FFu;
        uint32 fh = (val >> 11) & 0x3FFu;
        uint32 op = (val >> 21) & 0x07u;
        uint32 dy;
        if (op == 2u) {
            uint8 c = (uint8)(vxl.fill_color & 0xFFu);
            for (dy = 0u; dy < fh; dy++) {
                uint32 row = vxl.fill_addr + dy * vxl.w;
                if (row >= vram_size)
                    break;
                if (fw > vram_size - row)
                    fw = vram_size - row;
                memset(vram + row, c, fw);
            }
            vxl.dirty = TRUE;
        } else if (op == 0u || op == 1u) {
            uint32 src_base = vxl.fill_color;
            uint8 fg = (uint8)(vxl.board_regs[0x48u >> 2] & 0xFFu);
            uint32 dx;
            for (dy = 0u; dy < fh; dy++) {
                uint32 srow = src_base + dy * 4u;
                uint32 drow = vxl.fill_addr + dy * vxl.w;
                uint32 bits;
                if (srow >= vram_size || vram_size - srow < 4u || drow >= vram_size)
                    break;
                bits = (uint32)vram[srow]
                     | ((uint32)vram[srow + 1u] << 8)
                     | ((uint32)vram[srow + 2u] << 16)
                     | ((uint32)vram[srow + 3u] << 24);
                for (dx = 0u; dx < fw && dx < 32u && drow + dx < vram_size; dx++) {
                    if ((bits >> dx) & 1u)
                        vram[drow + dx] = fg;
                }
            }
            vxl.dirty = TRUE;
        }
    }
}
