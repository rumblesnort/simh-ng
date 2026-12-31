/* mips_tc_fb.c: TURBOchannel framebuffers (PMAG-AA, PMAG-BA, PMAGB-BA, PMAG-JA)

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

   Clean-room implementation based on:
   - [TCFW]   DEC TURBOchannel Firmware Specification (EK-TCFW-OM-001).
   - [TCHW]   DEC TURBOchannel Hardware Specification (EK-TCHW-OM-001).
   - [BT459]  Brooktree Bt459 135 MHz Monolithic CMOS 256x24 Color Palette RAMDAC.
   - [BT455]  Brooktree Bt455 16-Color Palette RAMDAC Data Sheet.
   - [BT431]  Brooktree Bt431 Monolithic 64x64 Cursor Generator Data Sheet.
   - [PMAG]   DEC PMAG-AA/BA/B-BA/JA Framebuffer Functional Specifications.
   - [NETBSD] NetBSD sys/dev/tc/mfb.c, cfb.c, sfb.c, tfb.c (cross-check only).
*/

#include "mips_defs.h"
#include "mips_sleep.h"
#include "mips_macos_menu.h"
#include "mips_async_io.h"
#include "kn05/kn05_defs.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include "mips_fb_hotkey.h"
#include "mips_splash.h"
static _Atomic int tc_fb_close_req = 0;
static MipsFbFsRetry fb_fs_retry;

static void tc_fb_quit_callback(void)
{
    atomic_store_explicit(&tc_fb_close_req, 1, memory_order_release);
    stop_cpu = 1;
    mips_idle_wake();
}
#endif

extern void mips_lk201_poll_video(t_bool *fullscreen_wanted);
extern void mips_lk201_hotkey_reset(void);
extern void mips_lk201_paste_from_host(void);
extern void mips_tc_irq_set(uint32 slot);
extern void mips_tc_irq_clr(uint32 slot);

#define FB_TYPE_PMAG_AA     0   /* MFB: 1280x1024x1 monochrome */
#define FB_TYPE_PMAG_BA     1   /* CFB: 1024x864x8 color */
#define FB_TYPE_PMAGB_BA    2   /* SFB: 1280x1024x8 smart framebuffer */
#define FB_TYPE_PMAG_JA     3   /* TFB: 1280x1024x24 true color */

static uint32 fb_type = FB_TYPE_PMAG_BA;

uint32 mips_tc_fb_get_type(void)
{
    return fb_type;
}
static uint8 *fb_vram = NULL;
static uint32 fb_vram_size = 0x200000u; /* 2 MB */
static uint32 fb_cmap[256];
static uint8  fb_dac_addr_lo = 0;
static uint8  fb_dac_addr_hi = 0;
static uint8  fb_dac_rgb_idx = 0;
static uint8  fb_bt459_ctl[0x800];
static uint32 fb_cur_cmap[3];
static uint8  fb_cur_rgb_idx = 0;
static int32  fb_cur_x = -100, fb_cur_y = -100;
static int32  fb_prev_cur_x = -100, fb_prev_cur_y = -100;
static t_bool fb_prev_cur_en = FALSE;
static uint8  fb_bt431_ram[512];
static uint8  fb_bt431_regs[16];
static uint8  fb_bt455_regs[16];
static uint32 fb_bt455_cmap[16];
static uint8  fb_bt455_idx = 0, fb_bt455_rgb_idx = 0;
static t_bool fb_window_en = FALSE;
static t_bool fb_capture_en = FALSE;
static t_bool fb_fullscreen_wanted = FALSE;
static _Atomic int fb_stretch_wanted = 0;
static t_bool fb_vid_open = FALSE;
static uint32 fb_vram_writes = 0;
static t_bool fb_dirty[1024];
static t_bool fb_cmap_dirty = TRUE;
static uint32 sfb_regs[64];
static t_bool sfb_intr_en = FALSE;
static t_bool mfb_intr_en = FALSE;
#ifdef USE_SIM_VIDEO
static uint32 fb_scan_buf[1280u * 1024u];
static uint32 fb_mapped_pal[256];
static uint32 fb_mapped_bt455[2];
static uint32 fb_mapped_cur[3];
static t_bool fb_pal_inited = FALSE;
#endif

static t_stat fb_reset(DEVICE *dptr);
static t_stat fb_svc(UNIT *uptr);
static t_stat fb_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_capture(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc);

static UNIT fb_unit = { UDATA(&fb_svc, UNIT_IDLE, 0), 16667 };
static MipsFbSleep tc_fb_sleep;

static REG fb_reg[] = {
    { DRDATA(TYPE, fb_type, 32) },
    { FLDATA(WINDOW, fb_window_en, 0) },
    { FLDATA(CAPTURE, fb_capture_en, 0) },
    { DRDATA(VRAM_WRITES, fb_vram_writes, 32) },
    { DRDATA(CUR_X, fb_cur_x, 32) },
    { DRDATA(CUR_Y, fb_cur_y, 32) },
    { NULL }
};

static const char *fb_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC PMAG-BA/AA/B-BA/JA (54-20193-01 / 54-20755-01) TURBOchannel Framebuffer, Bt455/Bt459/Bt463 RAMDAC (S/N AB23018411)";
}

static MTAB fb_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC PMAG-BA/AA/B-BA/JA (54-20193-01 / 54-20755-01) TURBOchannel Framebuffer (S/N AB23018411)", NULL, NULL, NULL, NULL, "Display framebuffer capabilities" },
    { MTAB_XTD | MTAB_VDV, FB_TYPE_PMAG_AA,  NULL, "PMAG-AA",  &fb_set_type, NULL, NULL },
    { MTAB_XTD | MTAB_VDV, FB_TYPE_PMAG_BA,  NULL, "PMAG-BA",  &fb_set_type, NULL, NULL },
    { MTAB_XTD | MTAB_VDV, FB_TYPE_PMAGB_BA, NULL, "PMAGB-BA", &fb_set_type, NULL, NULL },
    { MTAB_XTD | MTAB_VDV, FB_TYPE_PMAG_JA,  NULL, "PMAG-JA",  &fb_set_type, NULL, NULL },
    { MTAB_XTD | MTAB_VDV, 0, "TYPE", NULL, NULL, &fb_show_type, NULL },
    { MTAB_XTD | MTAB_VDV, 0, "DISPLAY", NULL, NULL, &fb_show_display, NULL, "Show video window status" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "WINDOW",   &fb_set_display, NULL, NULL, "Enable SDL2 display window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "HEADLESS", &fb_set_display, NULL, NULL, "Use headless framebuffer" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "CAPTURE",  &fb_set_capture, NULL, NULL, "Capture mouse/keyboard in SDL2 window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOCAPTURE",&fb_set_capture, NULL, NULL, "Do not capture mouse/keyboard" },
    { MTAB_XTD | MTAB_VDV, 1, "FULLSCREEN", "FULLSCREEN", &fb_set_fullscreen, &fb_show_fullscreen, NULL, "Enable fullscreen SDL2 display" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOFULLSCREEN", &fb_set_fullscreen, NULL, NULL, "Use windowed SDL2 display" },
    { MTAB_XTD | MTAB_VDV, 1, "STRETCH", "STRETCH", &fb_set_stretch, &fb_show_stretch, NULL, "Stretch display to fill window/screen" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOSTRETCH", &fb_set_stretch, NULL, NULL, "Preserve aspect ratio (default)" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, NULL, "SCREENSHOT", &fb_set_screenshot, NULL, NULL, "Save framebuffer to PPM file" },
    { 0 }
};

static DEBTAB fb_debug[] = {
    { "REG", 0x0001, "RAMDAC & register accesses" },
    { 0 }
};

DEVICE fb_dev = {
    "FB", &fb_unit, fb_reg, fb_mod,
    1, 16, 24, 1, 16, 8,
    NULL, NULL, &fb_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DISPLAY | DEV_DEBUG, 0, fb_debug,
    NULL, NULL, NULL, NULL, NULL, &fb_description
};

const char *mips_tc_fb_rom_name(void)
{
    switch (fb_type) {
    case FB_TYPE_PMAG_AA:  return "PMAG-AA ";
    case FB_TYPE_PMAG_BA:  return "PMAG-BA ";
    case FB_TYPE_PMAGB_BA: return "PMAGB-BA";
    case FB_TYPE_PMAG_JA:  return "PMAG-JA ";
    default:               return "PMAG-BA ";
    }
}

static uint32 fb_tc_rom_read(uint32 off)
{
    const char *name = mips_tc_fb_rom_name();
    uint32 roff = off & 0x3FFFFu;
    uint32 idx = (roff >> 2) & 0x3FFu;
    if (idx == 0x3E0 / 4) return 0x01; /* width = 1 */
    if (idx == 0x3E4 / 4) return 0x04; /* stride = 4 */
    if (idx == 0x3E8 / 4) return 0x01; /* rom size = 1 */
    if (idx == 0x3EC / 4) return 0x01; /* slot size = 4MB */
    if (idx == 0x3F0 / 4) return 0x55;
    if (idx == 0x3F4 / 4) return 0x00;
    if (idx == 0x3F8 / 4) return 0xAA;
    if (idx == 0x3FC / 4) return 0xFF;
    if (idx >= 0x400 / 4 && idx < 0x420 / 4)
        return (uint32)(uint8)"V1.0    "[idx - (0x400 / 4)];
    if (idx >= 0x420 / 4 && idx < 0x440 / 4)
        return (uint32)(uint8)"DEC     "[idx - (0x420 / 4)];
    if (idx >= 0x440 / 4 && idx < 0x460 / 4)
        return (uint32)(uint8)name[idx - (0x440 / 4)];
    if (idx >= 0x460 / 4 && idx < 0x470 / 4)
        return (uint32)(uint8)"TCF0"[idx - (0x460 / 4)];
    return 0;
}

static uint32 vram_read(uint32 voff, uint32 width)
{
    uint32 v = 0;
    if (fb_vram != NULL && voff + width <= fb_vram_size)
        memcpy(&v, fb_vram + voff, width);
    return v;
}

static void vram_write(uint32 voff, uint32 width, uint32 data, uint32 stride_shift)
{
    if (fb_vram != NULL && voff + width <= fb_vram_size) {
        uint32 y = voff >> stride_shift;
        memcpy(fb_vram + voff, &data, width);
        fb_vram_writes++;
        if (y < 1024u)
            fb_dirty[y] = TRUE;
    }
}

static uint32 bt459_read(uint32 reg)
{
    uint16 addr = (uint16)(((uint16)fb_dac_addr_hi << 8) | fb_dac_addr_lo);
    if (reg == 0u) return fb_dac_addr_lo;
    if (reg == 1u) return fb_dac_addr_hi;
    if (reg == 2u) {
        uint8 v = (addr < sizeof(fb_bt459_ctl)) ? fb_bt459_ctl[addr] : 0u;
        addr++;
        fb_dac_addr_lo = (uint8)(addr & 0xFFu);
        fb_dac_addr_hi = (uint8)(addr >> 8);
        return v;
    }
    if (reg == 3u) {
        uint8 idx = fb_dac_addr_lo;
        uint32 c = fb_cmap[idx];
        uint32 b = (fb_dac_rgb_idx == 0) ? ((c >> 16) & 0xFFu) :
                   (fb_dac_rgb_idx == 1) ? ((c >> 8) & 0xFFu) : (c & 0xFFu);
        fb_dac_rgb_idx++;
        if (fb_dac_rgb_idx >= 3u) {
            fb_dac_rgb_idx = 0;
            fb_dac_addr_lo++;
        }
        return b;
    }
    return 0;
}

static void bt459_write(uint32 reg, uint32 data)
{
    uint16 addr = (uint16)(((uint16)fb_dac_addr_hi << 8) | fb_dac_addr_lo);
    if (reg == 0u) {
        fb_dac_addr_lo = (uint8)(data & 0xFFu);
        fb_dac_rgb_idx = 0;
    } else if (reg == 1u) {
        fb_dac_addr_hi = (uint8)(data & 0xFFu);
    } else if (reg == 2u) {
        uint32 b = data & 0xFFu;
        if (addr >= 0x0181u && addr <= 0x0183u) {
            uint32 ci = addr - 0x0181u;
            uint32 c = fb_cur_cmap[ci];
            if (fb_cur_rgb_idx == 0u) c = (c & 0x00FFFFu) | (b << 16);
            else if (fb_cur_rgb_idx == 1u) c = (c & 0xFF00FFu) | (b << 8);
            else c = (c & 0xFFFF00u) | b;
            fb_cur_cmap[ci] = c;
            if (++fb_cur_rgb_idx >= 3u) {
                fb_cur_rgb_idx = 0;
                addr++;
            }
        } else {
            if (addr < sizeof(fb_bt459_ctl))
                fb_bt459_ctl[addr] = (uint8)b;
            addr++;
        }
        fb_dac_addr_lo = (uint8)(addr & 0xFFu);
        fb_dac_addr_hi = (uint8)(addr >> 8);
        fb_cmap_dirty = TRUE;
    } else if (reg == 3u) {
        uint8 idx = fb_dac_addr_lo;
        uint32 c = fb_cmap[idx];
        uint32 b = data & 0xFFu;
        if (fb_dac_rgb_idx == 0u)
            c = (c & 0x00FFFFu) | (b << 16);
        else if (fb_dac_rgb_idx == 1u)
            c = (c & 0xFF00FFu) | (b << 8);
        else
            c = (c & 0xFFFF00u) | b;
        fb_cmap[idx] = c;
        fb_dac_rgb_idx++;
        if (fb_dac_rgb_idx >= 3u) {
            fb_dac_rgb_idx = 0;
            fb_dac_addr_lo++;
        }
        fb_cmap_dirty = TRUE;
    }
}

uint32 mips_tc_fb_read(uint32 slot_off, uint32 width)
{
    if (fb_dev.flags & DEV_DIS)
        return 0;

    if (fb_type == FB_TYPE_PMAGB_BA) {
        if (slot_off < 0x040000u || (slot_off >= 0x3C0000u && slot_off < 0x400000u))
            return fb_tc_rom_read(slot_off);
        if (slot_off >= 0x100000u && slot_off < 0x100100u)
            return sfb_regs[(slot_off >> 2) & 0x3Fu];
        if (slot_off >= 0x1C0000u && slot_off < 0x1C0010u)
            return bt459_read((slot_off >> 2) & 3u);
        if (slot_off >= 0x200000u && slot_off < 0x400000u)
            return vram_read(slot_off - 0x200000u, width);
        return 0;
    }

    if (fb_type == FB_TYPE_PMAG_AA) {
        if (slot_off >= 0x3C0000u && slot_off < 0x400000u)
            return fb_tc_rom_read(slot_off);
        if (slot_off >= 0x200000u && slot_off < 0x400000u)
            return vram_read(slot_off - 0x200000u, width);
        /* PMAG-AA (MX): reading MX_IREQ_OFFSET (0x080000) acknowledges/clears pending VBL IRQ. */
        if (slot_off >= 0x080000u && slot_off < 0x080010u) {
            mips_tc_irq_clr(0u);
            return mfb_intr_en ? 1u : 0u;
        }
        if (slot_off >= 0x100000u && slot_off < 0x100010u)
            return fb_bt455_regs[(slot_off >> 2) & 0xFu];
        if (slot_off >= 0x180000u && slot_off < 0x180010u)
            return fb_bt431_regs[(slot_off >> 2) & 0xFu];
        return 0;
    }

    /* PMAG-BA (CFB) */
    if (slot_off < 0x200000u)
        return vram_read(slot_off, width);
    if (slot_off >= 0x380000u && slot_off < 0x400000u)
        return fb_tc_rom_read(slot_off);
    if (slot_off >= 0x200000u && slot_off < 0x200010u)
        return bt459_read((slot_off >> 2) & 3u);
    return 0;
}

void mips_tc_fb_write(uint32 slot_off, uint32 width, uint32 data)
{
    if (fb_dev.flags & DEV_DIS)
        return;

    if (fb_type == FB_TYPE_PMAGB_BA) {
        if (slot_off >= 0x200000u && slot_off < 0x400000u) {
            uint32 voff = slot_off - 0x200000u;
            if (fb_vram != NULL && voff + width <= fb_vram_size) {
                uint32 y = voff / 1280u;
                memcpy(fb_vram + voff, &data, width);
                fb_vram_writes++;
                if (y < 1024u)
                    fb_dirty[y] = TRUE;
            }
            return;
        }
        if (slot_off >= 0x100000u && slot_off < 0x100100u) {
            uint32 reg = (slot_off >> 2) & 0x3Fu;
            sfb_regs[reg] = data;
            if (slot_off == 0x100058u)
                mips_tc_irq_clr(0u);
            else if (slot_off == 0x100074u)
                sfb_intr_en = (data != 0u);
            return;
        }
        if (slot_off >= 0x1C0000u && slot_off < 0x1C0010u) {
            bt459_write((slot_off >> 2) & 3u, data);
            return;
        }
        return;
    }

    if (fb_type == FB_TYPE_PMAG_AA) {
        if (slot_off >= 0x200000u && slot_off < 0x400000u) {
            vram_write(slot_off - 0x200000u, width, data, 11u);
            return;
        }
        /* PMAG-AA (MX): IREQ at 0x080000 (write bit 0 enables/disables VBL IRQ; read clears IRQ),
         * Bt455 at 0x100000, Bt431 at 0x180000. */
        if (slot_off >= 0x080000u && slot_off < 0x080010u) {
            mfb_intr_en = ((data & 1u) != 0u);
            if (!mfb_intr_en)
                mips_tc_irq_clr(0u);
            return;
        }
        if (slot_off >= 0x100000u && slot_off < 0x100010u) {
            uint32 reg = (slot_off >> 2) & 3u;
            fb_bt455_regs[reg] = (uint8)data;
            if (reg == 0u) {
                fb_bt455_idx = (uint8)(data & 0x0Fu);
                fb_bt455_rgb_idx = 0;
            } else if (reg == 1u) {
                uint32 c = fb_bt455_cmap[fb_bt455_idx];
                uint32 b = (data & 0x0Fu) * 0x11u;
                if (fb_bt455_rgb_idx == 0u) c = (c & 0x00FFFFu) | (b << 16);
                else if (fb_bt455_rgb_idx == 1u) c = (c & 0xFF00FFu) | (b << 8);
                else c = (c & 0xFFFF00u) | b;
                fb_bt455_cmap[fb_bt455_idx] = c;
                if (++fb_bt455_rgb_idx >= 3u) {
                    fb_bt455_rgb_idx = 0;
                    fb_bt455_idx = (uint8)((fb_bt455_idx + 1u) & 0x0Fu);
                }
                fb_cmap_dirty = TRUE;
            }
            return;
        }
        if (slot_off >= 0x180000u && slot_off < 0x180010u) {
            fb_bt431_regs[(slot_off >> 2) & 0xFu] = (uint8)data;
            return;
        }
        return;
    }

    /* PMAG-BA (CFB) */
    if (slot_off < 0x200000u) {
        vram_write(slot_off, width, data, 10u);
        return;
    }
    if (slot_off >= 0x300000u && slot_off < 0x300010u) {
        mips_tc_irq_clr(0u);
        return;
    }
    if (slot_off >= 0x200000u && slot_off < 0x200010u)
        bt459_write((slot_off >> 2) & 3u, data);
}

#ifdef USE_SIM_VIDEO
static void tc_fb_handle_close_req(void)
{
    if (atomic_exchange_explicit(&tc_fb_close_req, 0, memory_order_acq_rel)) {
        if (fb_vid_open) {
            vid_close();
            fb_vid_open = FALSE;
            mips_lk201_hotkey_reset();
            mips_fb_fs_retry_reset(&fb_fs_retry);
        }
        fb_fullscreen_wanted = FALSE;
        sim_printf("%%FB: Window closed; broke to sim>\n");
        stop_cpu = 1;
    }
}

static void tc_fb_process_menu_actions(void)
{
    extern DEVICE rz_dev, hostfs_dev;
    MipsMenuAction act = MIPS_MENU_NONE;
    char path[1024];

    while (mips_macos_menu_pop(&act, path, sizeof(path))) {
        switch (act) {
        case MIPS_MENU_SEND_BREAK:
            sim_printf("%%FB-MENU: Console break requested; broke to sim>\n");
            stop_cpu = 1;
            break;
        case MIPS_MENU_MOUNT_CD: {
            UNIT *u = &rz_dev.units[4];
            if (u->flags & UNIT_ATT)
                (void)rz_dev.detach(u);
            int32 saved_sw = sim_switches;
            sim_switches |= SWMASK('R');
            t_stat st = rz_dev.attach(u, path);
            sim_switches = saved_sw;
            sim_printf("%%FB-MENU: RZ4 %s (%s)\n",
                       (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case MIPS_MENU_EJECT_CD: {
            UNIT *u = &rz_dev.units[4];
            if (u->flags & UNIT_ATT) {
                (void)rz_dev.detach(u);
                sim_printf("%%FB-MENU: RZ4 ejected\n");
            }
            break;
        }
        case MIPS_MENU_SET_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT)
                (void)hostfs_dev.detach(u);
            t_stat st = hostfs_dev.attach(u, path);
            sim_printf("%%FB-MENU: HostFS %s (%s)\n",
                       (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case MIPS_MENU_DETACH_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT) {
                (void)hostfs_dev.detach(u);
                sim_printf("%%FB-MENU: HostFS detached\n");
            }
            break;
        }
        case MIPS_MENU_SCREENSHOT: {
            if (fb_vram != NULL) {
                uint32 w = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
                uint32 h = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1024u : 864u;
                uint32 stride = (fb_type == FB_TYPE_PMAG_AA) ? 2048u :
                                (fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
                uint32 *argb = (uint32 *)malloc((size_t)w * (size_t)h * sizeof(uint32));
                if (argb) {
                    uint32 y, x;
                    for (y = 0; y < h; y++) {
                        const uint8 *src = &fb_vram[y * stride];
                        for (x = 0; x < w; x++) {
                            uint32 rgb;
                            if (fb_type == FB_TYPE_PMAG_AA) {
                                /* [PMAG] VR319 monochrome monitor is driven by Bt455 green DAC. */
                                uint32 g = (fb_bt455_cmap[src[x] & 1u] >> 8) & 0xFFu;
                                rgb = (g << 16) | (g << 8) | g;
                            } else {
                                rgb = fb_cmap[src[x]];
                            }
                            argb[y * w + x] = 0xFF000000u | rgb;
                        }
                    }
                    int rc = mips_macos_save_png(path, argb, w, h);
                    free(argb);
                    sim_printf("%%FB-MENU: screenshot %s (%s)\n",
                               (rc == 0) ? "saved" : "failed", path);
                }
            }
            break;
        }
        case MIPS_MENU_TOGGLE_FULLSCREEN:
            fb_fullscreen_wanted = (path[0] == '1');
            mips_fb_fs_retry_disarm(&fb_fs_retry);
            break;
        case MIPS_MENU_TOGGLE_STRETCH: {
            int want = atomic_load_explicit(&fb_stretch_wanted, memory_order_acquire) ? 0 : 1;
            (void)fb_set_stretch(&fb_unit, want, NULL, NULL);
            break;
        }
        case MIPS_MENU_PASTE:
            mips_lk201_paste_from_host();
            break;
        case MIPS_MENU_BREAK:
            stop_cpu = 1;
            break;
        default:
            break;
        }
    }
}
#endif

static t_stat fb_svc(UNIT *uptr)
{
    if (!(fb_dev.flags & DEV_DIS)) {
        t_bool cur_en = (fb_type != FB_TYPE_PMAG_AA) && ((fb_bt459_ctl[0x0300] & 0xC0u) != 0u);
        if (cur_en) {
            fb_cur_x = (int32)(((uint32)fb_bt459_ctl[0x0302] << 8) | fb_bt459_ctl[0x0301]) - 219;
            fb_cur_y = (int32)(((uint32)fb_bt459_ctl[0x0304] << 8) | fb_bt459_ctl[0x0303]) - 34;
        }
        {
            t_bool prev_fs = fb_fullscreen_wanted;
            mips_lk201_poll_video(&fb_fullscreen_wanted);
#ifdef USE_SIM_VIDEO
            if (fb_fullscreen_wanted != prev_fs)
                mips_fb_fs_retry_disarm(&fb_fs_retry);
#else
            (void)prev_fs;
#endif
        }
#ifdef USE_SIM_VIDEO
        tc_fb_handle_close_req();
        if (fb_vid_open && fb_vram != NULL) {
            tc_fb_process_menu_actions();
            mips_fb_fs_retry_tick(&fb_fs_retry, fb_vid_open, &fb_fullscreen_wanted);
            uint32 w = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
            uint32 h = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1024u : 864u;
            uint32 stride = (fb_type == FB_TYPE_PMAG_AA) ? 2048u :
                            (fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
            uint32 y, span = 0;
            t_bool any = FALSE;

            if (fb_cmap_dirty || !fb_pal_inited) {
                uint32 i;
                for (i = 0; i < 256u; i++) {
                    uint32 rgb = fb_cmap[i];
                    fb_mapped_pal[i] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                }
                for (i = 0; i < 2u; i++) {
                    uint8 g = (uint8)((fb_bt455_cmap[i] >> 8) & 0xFFu);
                    fb_mapped_bt455[i] = vid_map_rgb(g, g, g);
                }
                for (i = 0; i < 3u; i++) {
                    uint32 rgb = fb_cur_cmap[i];
                    fb_mapped_cur[i] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                }
                fb_pal_inited = TRUE;
            }

            if (cur_en != fb_prev_cur_en || (cur_en && (fb_cur_x != fb_prev_cur_x || fb_cur_y != fb_prev_cur_y))) {
                int32 r;
                for (r = 0; r < 64; r++) {
                    if (fb_prev_cur_en && fb_prev_cur_y + r >= 0 && fb_prev_cur_y + r < (int32)h)
                        fb_dirty[fb_prev_cur_y + r] = TRUE;
                    if (cur_en && fb_cur_y + r >= 0 && fb_cur_y + r < (int32)h)
                        fb_dirty[fb_cur_y + r] = TRUE;
                }
                fb_prev_cur_x = fb_cur_x;
                fb_prev_cur_y = fb_cur_y;
                fb_prev_cur_en = cur_en;
            }

            for (y = 0; y < h; y++) {
                if (fb_dirty[y] || fb_cmap_dirty) {
                    uint32 x;
                    uint32 *dst = &fb_scan_buf[y * w];
                    const uint8 *src = &fb_vram[y * stride];
                    if (fb_type == FB_TYPE_PMAG_AA) {
                        for (x = 0; x < w; x++)
                            dst[x] = fb_mapped_bt455[src[x] & 1u];
                    } else {
                        for (x = 0; x < w; x++)
                            dst[x] = fb_mapped_pal[src[x]];
                    }
                    if (cur_en && (int32)y >= fb_cur_y && (int32)y < fb_cur_y + 64) {
                        uint32 row = (uint32)((int32)y - fb_cur_y);
                        uint32 col;
                        for (col = 0; col < 64u; col++) {
                            int32 sx = fb_cur_x + (int32)col;
                            if (sx >= 0 && sx < (int32)w) {
                                uint8 cbyte = fb_bt459_ctl[0x0400u + row * 16u + (col >> 2)];
                                uint8 cpix = (uint8)((cbyte >> ((col & 3u) * 2u)) & 3u);
                                if (cpix != 0u)
                                    dst[sx] = fb_mapped_cur[cpix - 1u];
                            }
                        }
                    }
                    fb_dirty[y] = FALSE;
                    span++;
                    any = TRUE;
                } else if (span > 0u) {
                    vid_draw(0, (int32)(y - span), (int32)w, (int32)span, &fb_scan_buf[(y - span) * w]);
                    span = 0;
                }
            }
            if (span > 0u)
                vid_draw(0, (int32)(h - span), (int32)w, (int32)span, &fb_scan_buf[(h - span) * w]);
            fb_cmap_dirty = FALSE;
            if (any)
                vid_refresh();
        }
#endif
        /* PMAG-BA (CFB) uses unconditional 60 Hz VBL IRQ for Bt459 colormap/cursor updates.
         * PMAG-AA (MX/mfb) gates VBL IRQ on MX_IREQ_OFFSET bit 0 (mfb_intr_en; read clears IRQ).
         * PMAGB-BA (SFB) gates VBL IRQ on sfb_intr_en. */
        if (fb_type == FB_TYPE_PMAG_BA ||
            (fb_type == FB_TYPE_PMAG_AA && mfb_intr_en) ||
            (fb_type == FB_TYPE_PMAGB_BA && sfb_intr_en))
            mips_tc_irq_set(0u);
        {
            t_bool active_now = (fb_type == FB_TYPE_PMAG_BA ||
                                 (fb_type == FB_TYPE_PMAG_AA && mfb_intr_en) ||
                                 (fb_type == FB_TYPE_PMAGB_BA && sfb_intr_en));
#ifdef USE_SIM_VIDEO
            t_bool v_open = fb_vid_open;
            if ((v_open && fb_cmap_dirty) || fb_fs_retry.retry_stage != 0u || fb_fs_retry.debounce_pending != 0u)
                active_now = TRUE;
#else
            t_bool v_open = FALSE;
#endif
            sim_activate_after(uptr, mips_fb_sleep_next_us(&tc_fb_sleep, "TCFB", v_open, active_now));
        }
    }
    return SCPE_OK;
}

static t_stat fb_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    if (fb_vram == NULL)
        fb_vram = (uint8 *)calloc(1, fb_vram_size);
    for (i = 0; i < 256u; i++)
        fb_cmap[i] = (i << 16) | (i << 8) | i;
    memset(fb_bt459_ctl, 0, sizeof(fb_bt459_ctl));
    fb_cur_cmap[0] = 0x000000u;
    fb_cur_cmap[1] = 0xFFFFFFu;
    fb_cur_cmap[2] = 0xFFFFFFu;
    fb_cur_rgb_idx = 0;
    fb_cur_x = fb_prev_cur_x = -100;
    fb_cur_y = fb_prev_cur_y = -100;
    fb_prev_cur_en = FALSE;
    memset(fb_bt431_ram, 0, sizeof(fb_bt431_ram));
    memset(fb_bt431_regs, 0, sizeof(fb_bt431_regs));
    memset(fb_bt455_regs, 0, sizeof(fb_bt455_regs));
    fb_bt455_cmap[0] = 0x000000u;
    for (i = 1u; i < 16u; i++)
        fb_bt455_cmap[i] = 0xFFFFFFu;
    fb_bt455_idx = fb_bt455_rgb_idx = 0;
    fb_vram_writes = 0;
    memset(fb_dirty, 1, sizeof(fb_dirty));
    fb_cmap_dirty = TRUE;
    memset(sfb_regs, 0, sizeof(sfb_regs));
    sfb_regs[0x2C / 4] = 0x03u;         /* ROP = GXcopy */
    sfb_regs[0x38 / 4] = 0xFFFFFFFFu;   /* PLANEMASK */
    sfb_regs[0x3C / 4] = 0xFFFFFFFFu;   /* PIXELMASK */
    sfb_regs[0x64 / 4] = 1280u / 4u;    /* VIDEO_HSETUP */
    sfb_regs[0x68 / 4] = 1024u;         /* VIDEO_VSETUP */
    sfb_regs[0x70 / 4] = 1u;            /* VIDEO_VALID */
    sfb_intr_en = FALSE;
    mfb_intr_en = FALSE;

#ifdef USE_SIM_VIDEO
    if (!(fb_dev.flags & DEV_DIS) && fb_window_en && !fb_vid_open) {
        uint32 w = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
        uint32 h = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1024u : 864u;
        int flags = SIM_VID_RESIZABLE |
                    (fb_capture_en ? SIM_VID_INPUTCAPTURED : 0) |
                    (atomic_load_explicit(&fb_stretch_wanted, memory_order_acquire) ? SIM_VID_IGNORE_VBAR : 0);
        vid_register_quit_callback(tc_fb_quit_callback);
        mips_vid_register_close_hook(tc_fb_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&fb_dev, (fb_type == FB_TYPE_PMAG_AA) ? "simh-ng: DECstation 5000 (OpenKN05 / PMAG-AA)" : "simh-ng: DECstation 5000 (OpenKN05 / PMAGB-BA)", w, h, flags) == SCPE_OK) {
            static const MipsMenuConfig mcfg = {
                "simh-decstation-screenshot.png", "RZ4", 0, 0, 1, 1, 1
            };
            fb_vid_open = TRUE;
#ifdef USE_SIM_VIDEO
            if (fb_type == FB_TYPE_PMAG_AA)
                mips_splash_paint_1bit(w, h);
            else
                mips_splash_paint_8bit(w, h, MIPS_SPLASH_ACCENT_DEC);
#endif
            mips_macos_menu_set_stretch(atomic_load_explicit(&fb_stretch_wanted, memory_order_acquire));
            if (fb_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&fb_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&fb_fs_retry);
            }
            mips_macos_menu_install(&mcfg);
        }
    }
    if (((fb_dev.flags & DEV_DIS) || !fb_window_en) && fb_vid_open) {
        vid_close();
        fb_vid_open = FALSE;
        mips_lk201_hotkey_reset();
        mips_fb_fs_retry_reset(&fb_fs_retry);
    }
#endif
    if (fb_dev.flags & DEV_DIS)
        sim_cancel(&fb_unit);
    else
        sim_activate_after(&fb_unit, fb_unit.wait);
    return SCPE_OK;
}

static t_stat fb_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    fb_type = (uint32)val;
    return SCPE_OK;
}

static t_stat fb_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s", mips_tc_fb_rom_name());
    return SCPE_OK;
}

static t_stat fb_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    fb_window_en = (val != 0);
    return fb_reset(&fb_dev);
}

static t_stat fb_set_capture(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    fb_capture_en = (val != 0);
    return fb_reset(&fb_dev);
}

static t_stat fb_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    fb_fullscreen_wanted = (val != 0);
#ifdef USE_SIM_VIDEO
    if (!fb_fullscreen_wanted)
        mips_fb_fs_retry_disarm(&fb_fs_retry);
    if (fb_vid_open)
        (void)vid_set_fullscreen(fb_fullscreen_wanted);
#endif
    return SCPE_OK;
}

static t_stat fb_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    t_bool active = fb_fullscreen_wanted;
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    if (fb_vid_open)
        active = vid_is_fullscreen();
#endif
    fprintf(st, "fullscreen=%s", active ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat fb_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    int want = (val != 0) ? 1 : 0;
    int prev = atomic_exchange_explicit(&fb_stretch_wanted, want, memory_order_acq_rel);
    (void)uptr; (void)cptr; (void)desc;
    mips_macos_menu_set_stretch(want);
#ifdef USE_SIM_VIDEO
    if (prev != want && fb_vid_open) {
        uint32 w = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
        uint32 h = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1024u : 864u;
        int flags = SIM_VID_RESIZABLE |
                    (fb_capture_en ? SIM_VID_INPUTCAPTURED : 0) |
                    (want ? SIM_VID_IGNORE_VBAR : 0);
        mips_fb_fs_preserve_before_close(&fb_fs_retry, &fb_fullscreen_wanted);
        vid_close();
        fb_vid_open = FALSE;
        mips_lk201_hotkey_reset();
        vid_register_quit_callback(tc_fb_quit_callback);
        mips_vid_register_close_hook(tc_fb_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&fb_dev, (fb_type == FB_TYPE_PMAG_AA) ? "simh-ng: DECstation 5000 (OpenKN05 / PMAG-AA)" : "simh-ng: DECstation 5000 (OpenKN05 / PMAGB-BA)", w, h, flags) == SCPE_OK) {
            fb_vid_open = TRUE;
            memset(fb_dirty, 1, sizeof(fb_dirty));
            fb_cmap_dirty = TRUE;
            if (fb_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&fb_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&fb_fs_retry);
            }
        }
    }
#else
    (void)prev;
#endif
    return SCPE_OK;
}

static t_stat fb_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "stretch=%s",
            atomic_load_explicit(&fb_stretch_wanted, memory_order_acquire) ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat fb_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 w = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
    uint32 h = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1024u : 864u;
    uint32 stride = (fb_type == FB_TYPE_PMAG_AA) ? 2048u :
                    (fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
    t_bool cur_en = (fb_type != FB_TYPE_PMAG_AA) && ((fb_bt459_ctl[0x0300] & 0xC0u) != 0u);
    int32 cx = cur_en ? ((int32)(((uint32)fb_bt459_ctl[0x0302] << 8) | fb_bt459_ctl[0x0301]) - 219) : -100;
    int32 cy = cur_en ? ((int32)(((uint32)fb_bt459_ctl[0x0304] << 8) | fb_bt459_ctl[0x0303]) - 34) : -100;
    uint8 row[1280u * 3u];
    uint32 y, x, nz_pixels = 0;
    FILE *fp;

    (void)uptr; (void)val; (void)desc;
    if (cptr == NULL || *cptr == '\0')
        return SCPE_ARG;
    if (fb_vram == NULL)
        return SCPE_UNATT;
    fp = fopen(cptr, "wb");
    if (fp == NULL)
        return SCPE_OPENERR;
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    for (y = 0; y < h; y++) {
        const uint8 *src = &fb_vram[y * stride];
        for (x = 0; x < w; x++) {
            uint8 idx = src[x];
            uint32 rgb;
            if (fb_type == FB_TYPE_PMAG_AA) {
                uint32 g = (fb_bt455_cmap[idx & 1u] >> 8) & 0xFFu;
                rgb = (g << 16) | (g << 8) | g;
            } else {
                rgb = fb_cmap[idx];
            }
            if (idx != 0u)
                nz_pixels++;
            if (cur_en && (int32)y >= cy && (int32)y < cy + 64 &&
                (int32)x >= cx && (int32)x < cx + 64) {
                uint32 crow = (uint32)((int32)y - cy);
                uint32 ccol = (uint32)((int32)x - cx);
                uint8 cbyte = fb_bt459_ctl[0x0400u + crow * 16u + (ccol >> 2)];
                uint8 cpix = (uint8)((cbyte >> ((ccol & 3u) * 2u)) & 3u);
                if (cpix != 0u)
                    rgb = fb_cur_cmap[cpix - 1u];
            }
            row[x * 3u + 0u] = (uint8)((rgb >> 16) & 0xFFu);
            row[x * 3u + 1u] = (uint8)((rgb >> 8) & 0xFFu);
            row[x * 3u + 2u] = (uint8)(rgb & 0xFFu);
        }
        fwrite(row, 1, (size_t)w * 3u, fp);
    }
    fclose(fp);
    sim_printf("%%FB: screenshot saved (%s, %s, %ux%u, nz_pixels=%u, vram_writes=%u)\n",
               cptr, mips_tc_fb_rom_name(), w, h, nz_pixels, fb_vram_writes);
    return SCPE_OK;
}

static t_stat fb_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 w = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1280u : 1024u;
    uint32 h = (fb_type == FB_TYPE_PMAG_AA || fb_type == FB_TYPE_PMAGB_BA) ? 1024u : 864u;
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    fprintf(st, "%s %ux%u %s (SDL2 available, %u VRAM writes)",
            fb_window_en ? "WINDOW" : "HEADLESS", w, h,
            fb_capture_en ? "CAPTURE" : "NOCAPTURE", fb_vram_writes);
#else
    fprintf(st, "HEADLESS %ux%u (compiled without USE_SIM_VIDEO, %u VRAM writes)",
            w, h, fb_vram_writes);
#endif
    return SCPE_OK;
}
