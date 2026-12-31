/* magnum_g364.c: Inmos G364 (Jazz Video) Framebuffer & SDL2 Display for Magnum R4000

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
      the following disclaimer in the documentation and/or other materials
      provided with the distribution.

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
     [G364]       INMOS IMS G364 Colour Video Controller Data Sheet
     [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) Architecture
     [NETBSD-ARC] NetBSD/arc (sys/arch/arc/jazz/g364.c) - factual register
                  offset cross-reference only
*/

#include "magnum_defs.h"
#include "../mips_sleep.h"
#include "mips_macos_menu.h"
#include "mips_async_io.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include "mips_fb_hotkey.h"
#include "mips_splash.h"
static MipsFbHotkeyState g364_fs_hotkey;
static MipsFbPasteQueue g364_paste_q;
#endif
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define G364_MAX_W          1280u
#define G364_MAX_H          1024u
#define G364_VBLANK_US      16667u  /* ~60 Hz wall-clock VBlank / SDL2 poll */

static uint8  *g364_vram = NULL;
#ifdef USE_SIM_VIDEO
static uint32 *g364_scan = NULL;
static t_bool  g364_vid_open = FALSE;
static uint32  g364_vid_w = 0;
static uint32  g364_vid_h = 0;
static uint32  g364_mapped_pal[256];
static uint32  g364_mapped_cur[3];
static t_bool  g364_prev_cur_en = FALSE;
static int32   g364_prev_cx = -100;
static int32   g364_prev_cy = -100;
#endif
static uint32  g364_boot = 0;
static uint32  g364_ctrl = 0;
static uint32  g364_hdisp = 0xA0u;   /* 0xA0 * 4 = 640 */
static uint32  g364_vdisp = 0x3C0u;  /* 0x3C0 / 2 = 480 */
static uint32  g364_w = 640u;
static uint32  g364_h = 480u;
static uint32  g364_palette[256];
static uint32  g364_cur_pal[3];
static uint32  g364_cur_pos = 0;
static uint16  g364_cur_bmp[512];    /* 64x64 x 2bpp hardware cursor [G364] */
static t_bool  g364_dirty = FALSE;
static t_bool  g364_pal_dirty = TRUE;
static t_bool  g364_cur_dirty = TRUE;
static t_bool  g364_row_dirty[G364_MAX_H];
static t_bool  g364_window_en = FALSE;
static t_bool  g364_fullscreen_wanted = FALSE;
static _Atomic int g364_stretch_wanted = 0;
#ifdef USE_SIM_VIDEO
static MipsFbFsRetry g364_fs_retry;
#endif
static uint32  g364_fb_mode = 0u;    /* 0 = Jazz G364, 1 = Jazz VXL484 */

static void g364_mark_all_dirty(void)
{
    memset(g364_row_dirty, 1, sizeof(g364_row_dirty));
    g364_dirty = TRUE;
}

static t_stat fb_svc(UNIT *uptr);
static t_stat fb_reset(DEVICE *dptr);
static t_stat fb_set_window(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_window(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_show_mode(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat fb_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat fb_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);

static UNIT fb_unit = { UDATA(&fb_svc, UNIT_IDLE, 0), G364_VBLANK_US };
static MipsFbSleep g364_sleep;

static MTAB fb_mod[] = {
    { MTAB_XTD|MTAB_VDV, 1, "WINDOW", "WINDOW", &fb_set_window, &fb_show_window, NULL, "Open SDL2 framebuffer window" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOWINDOW", &fb_set_window, NULL, NULL, "Disable SDL2 framebuffer window" },
    { MTAB_XTD|MTAB_VDV, 1, "FULLSCREEN", "FULLSCREEN", &fb_set_fullscreen, &fb_show_fullscreen, NULL, "Enable fullscreen SDL2 display" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOFULLSCREEN", &fb_set_fullscreen, NULL, NULL, "Use windowed SDL2 display" },
    { MTAB_XTD|MTAB_VDV, 1, "STRETCH", "STRETCH", &fb_set_stretch, &fb_show_stretch, NULL, "Stretch display to fill window/screen" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOSTRETCH", &fb_set_stretch, NULL, NULL, "Preserve aspect ratio (default)" },
    { MTAB_XTD|MTAB_VDV, 0, "MODE", "G364", &fb_set_mode, &fb_show_mode, NULL, "Select Jazz G364 video adapter (default)" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "VXL484", &fb_set_mode, NULL, NULL, "Select Jazz VXL484 (Bt484/Jaguar) video adapter" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "SCREENSHOT", &fb_set_screenshot, NULL, NULL, "Save framebuffer to PPM file" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR|MTAB_NC, 0, NULL, "TYPE", &fb_set_type, NULL, NULL, "Inject PS/2 keystrokes into i8042 keyboard" },
    { 0 }
};

static const char *fb_description(DEVICE *dptr)
{
    (void)dptr;
    return "Magnum R4000 Jazz G364 Color Framebuffer (2MB VRAM, 8bpp)";
}

DEVICE fb_dev = {
    "FB", &fb_unit, NULL, fb_mod,
    1, 16, 21, 4, 16, 32,
    NULL, NULL, &fb_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &fb_description
};

static void g364_recalc_mode(void)
{
    uint32 nw = g364_hdisp * 4u;
    uint32 nh = g364_vdisp / 2u;
    if (nw >= 320u && nw <= G364_MAX_W && nh >= 200u && nh <= G364_MAX_H &&
        (nw * nh) <= MAGNUM_FB_RAM_SIZE) {
        if (nw != g364_w || nh != g364_h) {
            g364_w = nw;
            g364_h = nh;
            g364_mark_all_dirty();
        }
    }
}

t_uint64 magnum_g364_vram_read(uint32 off, uint32 width)
{
    t_uint64 v = 0;
    uint32 i;
    if (!g364_vram || (off + width) > MAGNUM_FB_RAM_SIZE)
        return 0;
    for (i = 0; i < width; i++)
        v |= ((t_uint64)g364_vram[off + i]) << (i * 8u);
    return v;
}

void magnum_g364_vram_write(uint32 off, uint32 width, t_uint64 val)
{
    uint32 i;
    if (!g364_vram)
        return;
    if (g364_fb_mode == 1u && off >= 0x400000u && off < 0x400020u) {
        magnum_vxl_fill_write(off - 0x400000u, (uint32)val, g364_vram, MAGNUM_FB_RAM_SIZE);
        g364_mark_all_dirty();
        return;
    }
    if ((off + width) > MAGNUM_FB_RAM_SIZE)
        return;
    for (i = 0; i < width; i++)
        g364_vram[off + i] = (uint8)((val >> (i * 8u)) & 0xFFu);
    if (g364_w > 0u) {
        uint32 y0 = off / g364_w;
        uint32 y1 = (off + width - 1u) / g364_w;
        uint32 y;
        if (y1 >= G364_MAX_H)
            y1 = G364_MAX_H - 1u;
        for (y = y0; y <= y1; y++)
            g364_row_dirty[y] = TRUE;
    }
    g364_dirty = TRUE;
}

uint32 magnum_fb_get_mode(void)
{
    return g364_fb_mode;
}

t_uint64 magnum_g364_reg_read(uint32 off)
{
    if (g364_fb_mode == 1u)
        return magnum_vxl_reg_read(off);
    if (off == 0x080000u)
        return g364_boot;
    if (off == 0x080118u)
        return g364_hdisp;
    if (off == 0x080150u)
        return g364_vdisp;
    if (off == 0x080300u || off == 0x100000u)
        return g364_ctrl;
    if (off >= 0x080508u && off <= 0x080518u)
        return g364_cur_pal[(off - 0x080508u) >> 3];
    if (off == 0x080638u)
        return g364_cur_pos;
    if (off >= 0x080800u && off < 0x081000u)
        return g364_palette[(off - 0x080800u) >> 3];
    if (off >= 0x081000u && off < 0x082000u)
        return g364_cur_bmp[(off - 0x081000u) >> 3];
    return 0;
}

void magnum_g364_reg_write(uint32 off, uint32 val)
{
    if (g364_fb_mode == 1u) {
        magnum_vxl_reg_write(off, val);
        return;
    }
    if (off == 0x080000u) {
        g364_boot = val;
    } else if (off == 0x080118u) {
        g364_hdisp = val;
        g364_recalc_mode();
    } else if (off == 0x080150u) {
        g364_vdisp = val;
        g364_recalc_mode();
    } else if (off == 0x080300u || off == 0x100000u) {
        if ((g364_ctrl ^ val) & 0x00800000u)
            g364_cur_dirty = TRUE;
        g364_ctrl = val;
        g364_dirty = TRUE;
    } else if (off >= 0x080508u && off <= 0x080518u) {
        g364_cur_pal[(off - 0x080508u) >> 3] = val & 0x00FFFFFFu;
        g364_pal_dirty = TRUE;
        g364_cur_dirty = TRUE;
        g364_dirty = TRUE;
    } else if (off == 0x080638u) {
        if (g364_cur_pos != val) {
            g364_cur_pos = val;
            g364_cur_dirty = TRUE;
            g364_dirty = TRUE;
        }
    } else if (off >= 0x080800u && off < 0x081000u) {
        uint32 idx = (off - 0x080800u) >> 3;
        uint32 nv = val & 0x00FFFFFFu;
        if (g364_palette[idx] != nv) {
            g364_palette[idx] = nv;
            g364_pal_dirty = TRUE;
            g364_mark_all_dirty();
        }
    } else if (off >= 0x081000u && off < 0x082000u) {
        g364_cur_bmp[(off - 0x081000u) >> 3] = (uint16)(val & 0xFFFFu);
        g364_cur_dirty = TRUE;
        g364_dirty = TRUE;
    } else if (off == 0x180000u) {
        magnum_irq_clr(MAGNUM_IRQ_VIDEO);
    }
}

/* Sample G364 64x64 2bpp hardware cursor pixel (0 = transparent, 1..3 = cur_pal[0..2]) [G364] */
static inline uint32 g364_pixel_rgb(uint32 x, uint32 y, uint8 idx)
{
    uint32 rgb;
    if (g364_fb_mode == 1u)
        return magnum_vxl_pixel_rgb(x, y, g364_vram, MAGNUM_FB_RAM_SIZE);
    rgb = g364_palette[idx];
    if ((g364_ctrl & 0x00800000u) == 0u) { /* Bit 23 = 0 => hardware cursor enabled */
        int32 cx = (int32)((g364_cur_pos >> 12) & 0xFFFu);
        int32 cy = (int32)(g364_cur_pos & 0xFFFu);
        if (cx & 0x800) cx |= ~0xFFF;
        if (cy & 0x800) cy |= ~0xFFF;
        if ((int32)x >= cx && (int32)x < cx + 64 && (int32)y >= cy && (int32)y < cy + 64) {
            uint32 rx = (uint32)((int32)x - cx);
            uint32 ry = (uint32)((int32)y - cy);
            uint32 widx = ry * 8u + (rx >> 3);
            /* G364 cursor word layout: pixel 0 in LSBs [1:0], pixel 7 in MSBs [15:14] [G364] */
            uint32 shift = (rx & 7u) * 2u;
            uint32 cp = (g364_cur_bmp[widx] >> shift) & 3u;
            if (cp != 0u)
                rgb = g364_cur_pal[cp - 1u];
        }
    }
    return rgb;
}

static t_stat g364_save_ppm(const char *path)
{
    FILE *fp;
    uint32 y, x;
    uint32 w = g364_w, h = g364_h;
    if (!g364_vram)
        return SCPE_UNATT;
    if (g364_fb_mode == 1u)
        magnum_vxl_get_mode(&w, &h, NULL);
    fp = fopen(path, "wb");
    if (!fp)
        return SCPE_OPENERR;
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    for (y = 0; y < h; y++) {
        const uint8 *row = g364_vram + y * w;
        for (x = 0; x < w; x++) {
            uint32 rgb = g364_pixel_rgb(x, y, row[x]);
            uint8 px[3];
            /* G364 RAMDAC entry format: [23:16]=R, [15:8]=G, [7:0]=B [G364] */
            px[0] = (uint8)((rgb >> 16) & 0xFFu);
            px[1] = (uint8)((rgb >> 8) & 0xFFu);
            px[2] = (uint8)(rgb & 0xFFu);
            fwrite(px, 1, 3, fp);
        }
    }
    fclose(fp);
    return SCPE_OK;
}

#ifdef USE_SIM_VIDEO
static _Atomic int g364_close_req = 0;

/* Thread-safe 2-step window close: quit_callback runs on macOS main thread
 * (vid_thread), where calling vid_close() would deadlock. Set the request flag,
 * wake parked idle vCPUs, and let the simulator thread call vid_close(). */
static void g364_quit_callback(void)
{
    atomic_store_explicit(&g364_close_req, 1, memory_order_release);
    stop_cpu = 1;
    mips_idle_wake();
}

static void g364_handle_close_req(void)
{
    if (atomic_exchange_explicit(&g364_close_req, 0, memory_order_acq_rel)) {
        if (g364_vid_open) {
            vid_close();
            g364_vid_open = FALSE;
            mips_fb_hotkey_reset(&g364_fs_hotkey);
    mips_fb_paste_reset(&g364_paste_q);
            mips_fb_fs_retry_reset(&g364_fs_retry);
        }
        g364_fullscreen_wanted = FALSE;
        sim_printf("%%MAGNUM-FB: Window closed; broke to sim>\n");
        stop_cpu = 1;
    }
}

static void g364_process_menu_actions(void)
{
    extern DEVICE rz_dev, hostfs_dev;
    MipsMenuAction act = MIPS_MENU_NONE;
    char path[1024];

    while (mips_macos_menu_pop(&act, path, sizeof(path))) {
        switch (act) {
        case MIPS_MENU_SEND_CAD:
            magnum_kbc_type_string("<cad>");
            break;
        case MIPS_MENU_SEND_CTRL_ESC:
            magnum_kbc_type_string("<ctrl-esc>");
            break;
        case MIPS_MENU_MOUNT_CD: {
            UNIT *u = &rz_dev.units[4];
            if (u->flags & UNIT_ATT)
                (void)rz_dev.detach(u);
            int32 saved_sw = sim_switches;
            sim_switches |= SWMASK('R');
            t_stat st = rz_dev.attach(u, path);
            sim_switches = saved_sw;
            sim_printf("%%MAGNUM-MENU: RZ4 %s (%s)\n",
                       (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case MIPS_MENU_EJECT_CD: {
            UNIT *u = &rz_dev.units[4];
            if (u->flags & UNIT_ATT) {
                (void)rz_dev.detach(u);
                sim_printf("%%MAGNUM-MENU: RZ4 ejected\n");
            }
            break;
        }
        case MIPS_MENU_SET_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT)
                (void)hostfs_dev.detach(u);
            t_stat st = hostfs_dev.attach(u, path);
            sim_printf("%%MAGNUM-MENU: HostFS %s (%s)\n",
                       (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case MIPS_MENU_DETACH_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT) {
                (void)hostfs_dev.detach(u);
                sim_printf("%%MAGNUM-MENU: HostFS detached\n");
            }
            break;
        }
        case MIPS_MENU_SCREENSHOT: {
            size_t len = strlen(path);
            if (len > 4 && (strcmp(path + len - 4, ".ppm") == 0 ||
                            strcmp(path + len - 4, ".PPM") == 0)) {
                t_stat st = g364_save_ppm(path);
                sim_printf("%%MAGNUM-MENU: screenshot %s (%s)\n",
                           (st == SCPE_OK) ? "saved" : "failed", path);
            } else if (g364_vram) {
                uint32 *argb = (uint32 *)malloc((size_t)g364_w * (size_t)g364_h * sizeof(uint32));
                if (argb) {
                    uint32 y, x;
                    for (y = 0; y < g364_h; y++) {
                        const uint8 *row = g364_vram + y * g364_w;
                        for (x = 0; x < g364_w; x++)
                            argb[y * g364_w + x] = 0xFF000000u | g364_pixel_rgb(x, y, row[x]);
                    }
                    int rc = mips_macos_save_png(path, argb, g364_w, g364_h);
                    free(argb);
                    sim_printf("%%MAGNUM-MENU: screenshot %s (%s)\n",
                               (rc == 0) ? "saved" : "failed", path);
                }
            }
            break;
        }
        case MIPS_MENU_TOGGLE_FULLSCREEN:
            g364_fullscreen_wanted = (path[0] == '1');
            mips_fb_fs_retry_disarm(&g364_fs_retry);
            break;
        case MIPS_MENU_TOGGLE_STRETCH: {
            int want = atomic_load_explicit(&g364_stretch_wanted, memory_order_acquire) ? 0 : 1;
            (void)fb_set_stretch(&fb_unit, want, NULL, NULL);
            break;
        }
        case MIPS_MENU_PASTE:
            mips_fb_paste_from_host(&g364_paste_q);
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
    /* Assert VBlank interrupt when video is enabled so jazzg364.sys / jzvxl484.sys
     * ISR updates RAMDAC palette & hardware cursor during vertical blank [G364] [BT484] */
    if (g364_fb_mode == 1u)
        magnum_vxl_vblank();
    else if ((g364_ctrl & 0x01u) != 0u)
        magnum_irq_set(MAGNUM_IRQ_VIDEO);

#ifdef USE_SIM_VIDEO
    g364_handle_close_req();
    if (!(fb_dev.flags & DEV_DIS) && g364_window_en && !stop_cpu) {
        if (g364_fb_mode == 1u) {
            uint32 vw = g364_w, vh = g364_h;
            magnum_vxl_get_mode(&vw, &vh, NULL);
            if (vw >= 320u && vw <= G364_MAX_W && vh >= 200u && vh <= G364_MAX_H) {
                g364_w = vw;
                g364_h = vh;
            }
        }
        if (!g364_vid_open ||
            mips_fb_mode_debounce_ready(&g364_fs_retry, g364_vid_w, g364_vid_h, g364_w, g364_h)) {
            int flags = SIM_VID_RESIZABLE | SIM_VID_INPUTCAPTURED |
                        (atomic_load_explicit(&g364_stretch_wanted, memory_order_acquire) ? SIM_VID_IGNORE_VBAR : 0);
            if (g364_vid_open) {
                mips_fb_fs_preserve_before_close(&g364_fs_retry, &g364_fullscreen_wanted);
                vid_close();
                g364_vid_open = FALSE;
                mips_fb_hotkey_reset(&g364_fs_hotkey);
    mips_fb_paste_reset(&g364_paste_q);
            }
            vid_register_quit_callback(g364_quit_callback);
            mips_vid_register_close_hook(g364_handle_close_req);
            mips_fb_set_linear_scale_hint();
            if (vid_open(&fb_dev, "simh-ng: MIPS Magnum 4000 (ARC / G364)", g364_w, g364_h, flags) == SCPE_OK) {
                static const MipsMenuConfig mcfg = {
                    "simh-magnum-screenshot.png", "RZ4", 1, 1, 0, 1, 1
                };
                g364_vid_open = TRUE;
                g364_vid_w = g364_w;
                g364_vid_h = g364_h;
#ifdef USE_SIM_VIDEO
                mips_splash_paint_8bit(g364_w, g364_h, MIPS_SPLASH_ACCENT_SGI);
#endif
                g364_pal_dirty = TRUE;
                g364_cur_dirty = TRUE;
                g364_mark_all_dirty();
                mips_macos_menu_set_stretch(atomic_load_explicit(&g364_stretch_wanted, memory_order_acquire));
                if (g364_fullscreen_wanted) {
                    (void)vid_set_fullscreen(TRUE);
                    mips_fb_fs_retry_arm(&g364_fs_retry, TRUE);
                } else {
                    mips_fb_fs_retry_disarm(&g364_fs_retry);
                }
                mips_macos_menu_install(&mcfg);
            }
        }
        if (g364_vid_open) {
            SIM_KEY_EVENT kev;
            SIM_MOUSE_EVENT mev;
            g364_process_menu_actions();
            mips_fb_fs_retry_tick(&g364_fs_retry, g364_vid_open, &g364_fullscreen_wanted);
            while (vid_poll_kb(&kev) == SCPE_OK) {
                if (mips_fb_hotkey_check_ex(&g364_fs_hotkey, &kev, &g364_fullscreen_wanted, &g364_fs_retry))
                    continue;
                if (mips_fb_hotkey_check_paste(&g364_fs_hotkey, &kev, &g364_paste_q, magnum_kbc_key_event))
                    continue;
                magnum_kbc_key_event(kev.key, kev.state);
            }
            mips_fb_paste_tick(&g364_paste_q, magnum_kbc_key_event);
            while (vid_poll_mouse(&mev) == SCPE_OK)
                magnum_kbc_mouse_event(mev.x_rel, mev.y_rel, mev.b1_state, mev.b2_state, mev.b3_state);
            if ((g364_dirty || (g364_fb_mode == 1u && magnum_vxl_dirty())) && g364_vram && g364_scan) {
                uint32 y, span = 0;
                t_bool any = FALSE;
                if (g364_fb_mode == 0u) {
                    t_bool cur_en = ((g364_ctrl & 0x00800000u) == 0u);
                    int32 cx = (int32)((g364_cur_pos >> 12) & 0xFFFu);
                    int32 cy = (int32)(g364_cur_pos & 0xFFFu);
                    if (cx & 0x800) cx |= ~0xFFF;
                    if (cy & 0x800) cy |= ~0xFFF;
                    if (g364_pal_dirty) {
                        uint32 i;
                        for (i = 0; i < 256u; i++) {
                            uint32 rgb = g364_palette[i];
                            g364_mapped_pal[i] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                        }
                        for (i = 0; i < 3u; i++) {
                            uint32 rgb = g364_cur_pal[i];
                            g364_mapped_cur[i] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                        }
                        g364_pal_dirty = FALSE;
                    }
                    if (g364_cur_dirty || cur_en != g364_prev_cur_en ||
                        (cur_en && (cx != g364_prev_cx || cy != g364_prev_cy))) {
                        int32 r;
                        for (r = 0; r < 64; r++) {
                            if (g364_prev_cur_en && g364_prev_cy + r >= 0 && g364_prev_cy + r < (int32)g364_h)
                                g364_row_dirty[g364_prev_cy + r] = TRUE;
                            if (cur_en && cy + r >= 0 && cy + r < (int32)g364_h)
                                g364_row_dirty[cy + r] = TRUE;
                        }
                        g364_prev_cur_en = cur_en;
                        g364_prev_cx = cx;
                        g364_prev_cy = cy;
                        g364_cur_dirty = FALSE;
                    }
                    for (y = 0; y < g364_h; y++) {
                        if (g364_row_dirty[y]) {
                            const uint8 *src = g364_vram + y * g364_w;
                            uint32 *dst = g364_scan + y * g364_w;
                            uint32 x;
                            for (x = 0; x < g364_w; x++)
                                dst[x] = g364_mapped_pal[src[x]];
                            if (cur_en && (int32)y >= cy && (int32)y < cy + 64) {
                                uint32 ry = (uint32)((int32)y - cy);
                                uint32 rx;
                                for (rx = 0; rx < 64u; rx++) {
                                    int32 sx = cx + (int32)rx;
                                    if (sx >= 0 && sx < (int32)g364_w) {
                                        uint32 cp = (g364_cur_bmp[ry * 8u + (rx >> 3)] >> ((rx & 7u) * 2u)) & 3u;
                                        if (cp != 0u)
                                            dst[sx] = g364_mapped_cur[cp - 1u];
                                    }
                                }
                            }
                            g364_row_dirty[y] = FALSE;
                            span++;
                            any = TRUE;
                        } else if (span > 0u) {
                            vid_draw(0, (int32)(y - span), (int32)g364_w, (int32)span,
                                     g364_scan + (y - span) * g364_w);
                            span = 0u;
                        }
                    }
                    if (span > 0u)
                        vid_draw(0, (int32)(g364_h - span), (int32)g364_w, (int32)span,
                                 g364_scan + (g364_h - span) * g364_w);
                } else {
                    if (magnum_vxl_dirty())
                        g364_mark_all_dirty();
                    for (y = 0; y < g364_h; y++) {
                        if (g364_row_dirty[y]) {
                            const uint8 *src = g364_vram + y * g364_w;
                            uint32 *dst = g364_scan + y * g364_w;
                            uint32 x;
                            for (x = 0; x < g364_w; x++) {
                                uint32 rgb = magnum_vxl_pixel_rgb(x, y, g364_vram, MAGNUM_FB_RAM_SIZE);
                                (void)src;
                                dst[x] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                            }
                            g364_row_dirty[y] = FALSE;
                            span++;
                            any = TRUE;
                        } else if (span > 0u) {
                            vid_draw(0, (int32)(y - span), (int32)g364_w, (int32)span,
                                     g364_scan + (y - span) * g364_w);
                            span = 0u;
                        }
                    }
                    if (span > 0u)
                        vid_draw(0, (int32)(g364_h - span), (int32)g364_w, (int32)span,
                                 g364_scan + (g364_h - span) * g364_w);
                    magnum_vxl_clear_dirty();
                }
                if (any)
                    vid_refresh();
                g364_dirty = FALSE;
            }
        }
    } else if (g364_vid_open) {
        vid_close();
        g364_vid_open = FALSE;
        mips_fb_hotkey_reset(&g364_fs_hotkey);
    mips_fb_paste_reset(&g364_paste_q);
        mips_fb_fs_retry_reset(&g364_fs_retry);
    }
#endif
    {
#ifdef USE_SIM_VIDEO
        t_bool v_open = g364_vid_open;
        t_bool active_now = (v_open && g364_dirty) || magnum_sound_is_active();
        if (g364_fs_retry.retry_stage != 0u || g364_fs_retry.debounce_pending != 0u ||
            g364_paste_q.head < g364_paste_q.len)
            active_now = TRUE;
#else
        t_bool v_open = FALSE;
        t_bool active_now = magnum_sound_is_active();
#endif
        sim_activate_after(uptr, mips_fb_sleep_next_us(&g364_sleep, "G364", v_open, active_now));
    }
    return SCPE_OK;
}

static t_stat fb_reset(DEVICE *dptr)
{
    (void)dptr;
#ifdef USE_SIM_VIDEO
    mips_fb_hotkey_reset(&g364_fs_hotkey);
    mips_fb_paste_reset(&g364_paste_q);
    mips_fb_fs_retry_reset(&g364_fs_retry);
#endif
    if (!g364_vram)
        g364_vram = (uint8 *)calloc(1, MAGNUM_FB_RAM_SIZE);
    else
        memset(g364_vram, 0, MAGNUM_FB_RAM_SIZE);
#ifdef USE_SIM_VIDEO
    if (!g364_scan)
        g364_scan = (uint32 *)calloc(G364_MAX_W * G364_MAX_H, sizeof(uint32));
#endif
    g364_boot = 0;
    g364_ctrl = 0;
    g364_hdisp = 0xA0u;
    g364_vdisp = 0x3C0u;
    g364_w = 640u;
    g364_h = 480u;
    memset(g364_palette, 0, sizeof(g364_palette));
    memset(g364_cur_pal, 0, sizeof(g364_cur_pal));
    memset(g364_cur_bmp, 0, sizeof(g364_cur_bmp));
    g364_cur_pos = 0;
    magnum_vxl_reset();
    g364_pal_dirty = TRUE;
    g364_cur_dirty = TRUE;
    g364_mark_all_dirty();
#ifdef USE_SIM_VIDEO
    g364_prev_cur_en = FALSE;
    g364_prev_cx = -100;
    g364_prev_cy = -100;
#endif
    sim_activate_after(&fb_unit, G364_VBLANK_US);
    return SCPE_OK;
}

static t_stat fb_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    g364_fb_mode = (val != 0) ? 1u : 0u;
    g364_pal_dirty = TRUE;
    g364_cur_dirty = TRUE;
    g364_mark_all_dirty();
    return SCPE_OK;
}

static t_stat fb_show_mode(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s", (g364_fb_mode == 1u) ? "VXL484" : "G364");
    return SCPE_OK;
}

static t_stat fb_set_window(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    g364_window_en = (val != 0);
    return SCPE_OK;
}

static t_stat fb_show_window(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s (%ux%u)", g364_window_en ? "WINDOW" : "NOWINDOW", g364_w, g364_h);
    return SCPE_OK;
}

static t_stat fb_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    g364_fullscreen_wanted = (val != 0);
#ifdef USE_SIM_VIDEO
    if (!g364_fullscreen_wanted)
        mips_fb_fs_retry_disarm(&g364_fs_retry);
    if (g364_vid_open)
        (void)vid_set_fullscreen(g364_fullscreen_wanted);
#endif
    return SCPE_OK;
}

static t_stat fb_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    t_bool active = g364_fullscreen_wanted;
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    if (g364_vid_open)
        active = vid_is_fullscreen();
#endif
    fprintf(st, "fullscreen=%s", active ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat fb_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    int want = (val != 0) ? 1 : 0;
    int prev = atomic_exchange_explicit(&g364_stretch_wanted, want, memory_order_acq_rel);
    (void)uptr; (void)cptr; (void)desc;
    mips_macos_menu_set_stretch(want);
#ifdef USE_SIM_VIDEO
    if (prev != want && g364_vid_open) {
        int flags = SIM_VID_RESIZABLE | SIM_VID_INPUTCAPTURED |
                    (want ? SIM_VID_IGNORE_VBAR : 0);
        mips_fb_fs_preserve_before_close(&g364_fs_retry, &g364_fullscreen_wanted);
        vid_close();
        g364_vid_open = FALSE;
        mips_fb_hotkey_reset(&g364_fs_hotkey);
    mips_fb_paste_reset(&g364_paste_q);
        vid_register_quit_callback(g364_quit_callback);
        mips_vid_register_close_hook(g364_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&fb_dev, "simh-ng: MIPS Magnum 4000 (ARC / G364)", g364_w, g364_h, flags) == SCPE_OK) {
            g364_vid_open = TRUE;
            g364_vid_w = g364_w;
            g364_vid_h = g364_h;
            g364_pal_dirty = TRUE;
            g364_cur_dirty = TRUE;
            g364_mark_all_dirty();
            if (g364_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&g364_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&g364_fs_retry);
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
            atomic_load_explicit(&g364_stretch_wanted, memory_order_acquire) ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat fb_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)desc;
    if (!cptr || !*cptr)
        return SCPE_ARG;
    return g364_save_ppm(cptr);
}

static t_stat fb_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)desc;
    if (!cptr || !*cptr)
        return SCPE_ARG;
    magnum_kbc_type_string(cptr);
    return SCPE_OK;
}
