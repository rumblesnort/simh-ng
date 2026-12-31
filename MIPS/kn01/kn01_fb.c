/* kn01_fb.c: DECstation 3100/2100 (KN01 / PMAX) on-board pm0 framebuffer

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
     [KN01SYS] DECstation 3100/2100 (KN01) Functional Specification
               (PA 0x0FC00000 VRAM, PA 0x11000000 DC503 PCC, PA 0x12000000 Bt478)
     [DC503]   DEC DC503 Programmable Cursor Chip Technical Reference
     [BT478]   Brooktree Bt478 80MHz 256x24 Color Palette RAMDAC Data Sheet
     [NETBSD]  NetBSD 11.x sys/arch/pmax/ibus/pm.c, kn01.h (cross-check only)
*/

#include "mips_defs.h"
#include "mips_sleep.h"
#include "mips_macos_menu.h"
#include "mips_async_io.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include "mips_fb_hotkey.h"
#include "mips_splash.h"
static _Atomic int pm_close_req = 0;
static MipsFbFsRetry pm_fs_retry;

static void pm_quit_callback(void)
{
    atomic_store_explicit(&pm_close_req, 1, memory_order_release);
    stop_cpu = 1;
    mips_idle_wake();
}
#endif

extern void mips_lk201_poll_video(t_bool *fullscreen_wanted);
extern void mips_lk201_hotkey_reset(void);
extern void mips_lk201_paste_text(const char *text);
extern void mips_lk201_paste_tick(void);
extern void mips_lk201_paste_from_host(void);

#define KN01_VRAM_SIZE  (1024u * 1024u) /* 1 MB */
#define KN01_FB_W       1024u
#define KN01_FB_H       864u

static uint8 *pm_vram = NULL;
static t_bool pm_color = FALSE; /* FALSE = 1bpp mono, TRUE = 8bpp color */

t_bool kn01_fb_is_color(void)
{
    return pm_color;
}
static uint32 pm_cmap[256];
static uint8  pm_dac_addr = 0;
static uint8  pm_dac_rgb_idx = 0;
static uint8  pm_dac_mask = 0xFFu;
static uint8  pm_planemask = 0xFFu;
static uint16 pm_pcc_regs[16];
static t_bool pm_window_en = FALSE;
static t_bool pm_capture_en = FALSE;
static t_bool pm_fullscreen_wanted = FALSE;
static _Atomic int pm_stretch_wanted = 0;
static t_bool pm_vid_open = FALSE;
static uint32 pm_vram_writes = 0;
static t_bool pm_dirty[KN01_FB_H];
static t_bool pm_cmap_dirty = TRUE;
#ifdef USE_SIM_VIDEO
static uint32 pm_scan_buf[KN01_FB_W * KN01_FB_H];
static uint32 pm_mapped_pal[256];
static uint32 pm_mapped_mono[2];
static t_bool pm_pal_inited = FALSE;
#endif

static t_stat pm_reset(DEVICE *dptr);
static t_stat pm_svc(UNIT *uptr);
static t_stat pm_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat pm_show_mode(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat pm_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat pm_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat pm_set_capture(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat pm_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat pm_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat pm_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat pm_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat pm_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat pm_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);

static UNIT pm_unit = { UDATA(&pm_svc, UNIT_IDLE, 0), 16667 };
static MipsFbSleep pm_sleep;

static REG pm_reg[] = {
    { FLDATA(COLOR, pm_color, 0) },
    { FLDATA(WINDOW, pm_window_en, 0) },
    { FLDATA(CAPTURE, pm_capture_en, 0) },
    { DRDATA(VRAM_WRITES, pm_vram_writes, 32) },
    { NULL }
};

static const char *pm_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC KN01-AA (54-18701-01) On-Board pm0 Framebuffer (PA 0x0FC00000, DC503 PCC, Bt478 VDAC, S/N KA19042108)";
}

static MTAB pm_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC KN01-AA (54-18701-01) On-Board pm0 Framebuffer (S/N KA19042108)", NULL, NULL, NULL, NULL, "Display framebuffer capabilities" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "MONO",     &pm_set_mode, NULL, NULL, "1024x864x1 monochrome mode" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "COLOR",    &pm_set_mode, NULL, NULL, "1024x864x8 color mode" },
    { MTAB_XTD | MTAB_VDV, 0, "MODE", NULL, NULL, &pm_show_mode, NULL },
    { MTAB_XTD | MTAB_VDV, 0, "DISPLAY", NULL, NULL, &pm_show_display, NULL, "Show video window status" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "WINDOW",   &pm_set_display, NULL, NULL, "Enable SDL2 display window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "HEADLESS", &pm_set_display, NULL, NULL, "Use headless framebuffer" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "CAPTURE",  &pm_set_capture, NULL, NULL, "Capture mouse/keyboard in SDL2 window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOCAPTURE",&pm_set_capture, NULL, NULL, "Do not capture mouse/keyboard" },
    { MTAB_XTD | MTAB_VDV, 1, "FULLSCREEN", "FULLSCREEN", &pm_set_fullscreen, &pm_show_fullscreen, NULL, "Enable fullscreen SDL2 display" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOFULLSCREEN", &pm_set_fullscreen, NULL, NULL, "Use windowed SDL2 display" },
    { MTAB_XTD | MTAB_VDV, 1, "STRETCH", "STRETCH", &pm_set_stretch, &pm_show_stretch, NULL, "Stretch display to fill window/screen" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOSTRETCH", &pm_set_stretch, NULL, NULL, "Preserve aspect ratio (default)" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, NULL, "SCREENSHOT", &pm_set_screenshot, NULL, NULL, "Save framebuffer to PPM file" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, NULL, "TYPE", &pm_set_type, NULL, NULL, "Inject LK201 keystrokes (<cr> for Enter)" },
    { 0 }
};

static DEBTAB pm_debug[] = {
    { "REG", 0x0001, "PCC & VDAC register accesses" },
    { 0 }
};

DEVICE fb_dev = {
    "FB", &pm_unit, pm_reg, pm_mod,
    1, 16, 24, 1, 16, 8,
    NULL, NULL, &pm_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DISPLAY | DEV_DEBUG, 0, pm_debug,
    NULL, NULL, NULL, NULL, NULL, &pm_description
};

t_bool kn01_fb_is_mono(void)
{
    return !pm_color;
}

uint32 kn01_fb_vram_read(uint32 off, uint32 width)
{
    uint32 v = 0;
    if (pm_vram != NULL && off + width <= KN01_VRAM_SIZE)
        memcpy(&v, pm_vram + off, width);
    return v;
}

void kn01_fb_vram_write(uint32 off, uint32 width, uint32 data)
{
    if (pm_vram != NULL && off + width <= KN01_VRAM_SIZE) {
        uint32 y = pm_color ? (off >> 10) : (off >> 8);
        memcpy(pm_vram + off, &data, width);
        pm_vram_writes++;
        if (y < KN01_FB_H)
            pm_dirty[y] = TRUE;
    }
}

uint32 kn01_colmask_read(void)
{
    return pm_planemask;
}

void kn01_colmask_write(uint32 data)
{
    pm_planemask = (uint8)(data & 0xFFu);
}

uint32 kn01_pcc_read(uint32 off)
{
    uint32 reg = (off >> 2) & 0xFu;
    return pm_pcc_regs[reg];
}

void kn01_pcc_write(uint32 off, uint32 data)
{
    uint32 reg = (off >> 2) & 0xFu;
    pm_pcc_regs[reg] = (uint16)(data & 0xFFFFu);
}

uint32 kn01_vdac_read(uint32 off)
{
    uint32 reg = (off >> 2) & 7u;
    if (reg == 0u || reg == 3u)
        return pm_dac_addr;
    if (reg == 2u)
        return pm_dac_mask;
    if (reg == 1u) {
        uint32 c = pm_cmap[pm_dac_addr];
        uint32 b = (pm_dac_rgb_idx == 0u) ? ((c >> 16) & 0xFFu) :
                   (pm_dac_rgb_idx == 1u) ? ((c >> 8) & 0xFFu) : (c & 0xFFu);
        if (++pm_dac_rgb_idx >= 3u) {
            pm_dac_rgb_idx = 0;
            pm_dac_addr++;
        }
        return b;
    }
    return 0;
}

void kn01_vdac_write(uint32 off, uint32 data)
{
    uint32 reg = (off >> 2) & 7u;
    uint32 b = data & 0xFFu;
    if (reg == 0u || reg == 3u) {
        pm_dac_addr = (uint8)b;
        pm_dac_rgb_idx = 0;
    } else if (reg == 2u) {
        pm_dac_mask = (uint8)b;
    } else if (reg == 1u) {
        uint32 c = pm_cmap[pm_dac_addr];
        if (pm_dac_rgb_idx == 0u) c = (c & 0x00FFFFu) | (b << 16);
        else if (pm_dac_rgb_idx == 1u) c = (c & 0xFF00FFu) | (b << 8);
        else c = (c & 0xFFFF00u) | b;
        pm_cmap[pm_dac_addr] = c;
        if (++pm_dac_rgb_idx >= 3u) {
            pm_dac_rgb_idx = 0;
            pm_dac_addr++;
        }
        pm_cmap_dirty = TRUE;
    }
}

#ifdef USE_SIM_VIDEO
static void pm_handle_close_req(void)
{
    if (atomic_exchange_explicit(&pm_close_req, 0, memory_order_acq_rel)) {
        if (pm_vid_open) {
            vid_close();
            pm_vid_open = FALSE;
            mips_lk201_hotkey_reset();
            mips_fb_fs_retry_reset(&pm_fs_retry);
        }
        pm_fullscreen_wanted = FALSE;
        sim_printf("%%PM0: Window closed; broke to sim>\n");
        stop_cpu = 1;
    }
}

static void pm_process_menu_actions(void)
{
    MipsMenuAction act = MIPS_MENU_NONE;
    char path[1024];

    while (mips_macos_menu_pop(&act, path, sizeof(path))) {
        switch (act) {
        case MIPS_MENU_SCREENSHOT: {
            if (pm_vram != NULL) {
                uint32 *argb = (uint32 *)malloc((size_t)KN01_FB_W * (size_t)KN01_FB_H * sizeof(uint32));
                if (argb) {
                    uint32 y, x;
                    for (y = 0; y < KN01_FB_H; y++) {
                        if (pm_color) {
                            const uint8 *src = &pm_vram[y * KN01_FB_W];
                            for (x = 0; x < KN01_FB_W; x++)
                                argb[y * KN01_FB_W + x] = 0xFF000000u | pm_cmap[src[x] & pm_dac_mask];
                        } else {
                            const uint8 *src = &pm_vram[y * 256u];
                            for (x = 0; x < KN01_FB_W; x++) {
                                uint8 bit = (src[x >> 3] >> (x & 7u)) & 1u;
                                argb[y * KN01_FB_W + x] = bit ? 0xFFFFFFFFu : 0xFF000000u;
                            }
                        }
                    }
                    int rc = mips_macos_save_png(path, argb, KN01_FB_W, KN01_FB_H);
                    free(argb);
                    sim_printf("%%PM0-MENU: screenshot %s (%s)\n",
                               (rc == 0) ? "saved" : "failed", path);
                }
            }
            break;
        }
        case MIPS_MENU_TOGGLE_FULLSCREEN:
            pm_fullscreen_wanted = (path[0] == '1');
            mips_fb_fs_retry_disarm(&pm_fs_retry);
            break;
        case MIPS_MENU_TOGGLE_STRETCH: {
            int want = atomic_load_explicit(&pm_stretch_wanted, memory_order_acquire) ? 0 : 1;
            (void)pm_set_stretch(&pm_unit, want, NULL, NULL);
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

static t_stat pm_svc(UNIT *uptr)
{
    if (!(fb_dev.flags & DEV_DIS)) {
        {
            t_bool prev_fs = pm_fullscreen_wanted;
            mips_lk201_poll_video(&pm_fullscreen_wanted);
#ifdef USE_SIM_VIDEO
            if (pm_fullscreen_wanted != prev_fs)
                mips_fb_fs_retry_disarm(&pm_fs_retry);
#else
            (void)prev_fs;
#endif
        }
#ifndef USE_SIM_VIDEO
        mips_lk201_paste_tick();
#endif
#ifdef USE_SIM_VIDEO
        pm_handle_close_req();
        if (pm_vid_open && pm_vram != NULL) {
            pm_process_menu_actions();
            mips_fb_fs_retry_tick(&pm_fs_retry, pm_vid_open, &pm_fullscreen_wanted);
            uint32 y, span = 0;
            t_bool any = FALSE;
            if (pm_cmap_dirty || !pm_pal_inited) {
                uint32 i;
                for (i = 0; i < 256u; i++) {
                    uint32 rgb = pm_cmap[i];
                    pm_mapped_pal[i] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                }
                pm_mapped_mono[0] = vid_map_rgb(0u, 0u, 0u);
                pm_mapped_mono[1] = vid_map_rgb(0xFFu, 0xFFu, 0xFFu);
                pm_pal_inited = TRUE;
            }
            for (y = 0; y < KN01_FB_H; y++) {
                if (pm_dirty[y] || pm_cmap_dirty) {
                    uint32 x;
                    uint32 *dst = &pm_scan_buf[y * KN01_FB_W];
                    if (pm_color) {
                        const uint8 *src = &pm_vram[y * KN01_FB_W];
                        uint8 mask = pm_dac_mask;
                        for (x = 0; x < KN01_FB_W; x++)
                            dst[x] = pm_mapped_pal[src[x] & mask];
                    } else {
                        const uint8 *src = &pm_vram[y * 256u];
                        for (x = 0; x < KN01_FB_W; x++) {
                            uint8 bit = (src[x >> 3] >> (x & 7u)) & 1u;
                            dst[x] = pm_mapped_mono[bit];
                        }
                    }
                    pm_dirty[y] = FALSE;
                    span++;
                    any = TRUE;
                } else if (span > 0u) {
                    vid_draw(0, (int32)(y - span), KN01_FB_W, (int32)span, &pm_scan_buf[(y - span) * KN01_FB_W]);
                    span = 0;
                }
            }
            if (span > 0u)
                vid_draw(0, (int32)(KN01_FB_H - span), KN01_FB_W, (int32)span, &pm_scan_buf[(KN01_FB_H - span) * KN01_FB_W]);
            pm_cmap_dirty = FALSE;
            if (any)
                vid_refresh();
        }
#endif
        {
#ifdef USE_SIM_VIDEO
            t_bool v_open = pm_vid_open;
            t_bool active_now = (v_open && pm_cmap_dirty);
            if (pm_fs_retry.retry_stage != 0u || pm_fs_retry.debounce_pending != 0u)
                active_now = TRUE;
#else
            t_bool v_open = FALSE;
            t_bool active_now = FALSE;
#endif
            sim_activate_after(uptr, mips_fb_sleep_next_us(&pm_sleep, "PMFB", v_open, active_now));
        }
    }
    return SCPE_OK;
}

static t_stat pm_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    if (pm_vram == NULL)
        pm_vram = (uint8 *)calloc(1, KN01_VRAM_SIZE);
    for (i = 0; i < 256u; i++)
        pm_cmap[i] = (i << 16) | (i << 8) | i;
    pm_dac_addr = 0;
    pm_dac_rgb_idx = 0;
    pm_dac_mask = 0xFFu;
    pm_planemask = 0xFFu;
    memset(pm_pcc_regs, 0, sizeof(pm_pcc_regs));
    pm_vram_writes = 0;
    memset(pm_dirty, 1, sizeof(pm_dirty));
    pm_cmap_dirty = TRUE;

#ifdef USE_SIM_VIDEO
    if (!(fb_dev.flags & DEV_DIS) && pm_window_en && !pm_vid_open) {
        int flags = SIM_VID_RESIZABLE |
                    (pm_capture_en ? SIM_VID_INPUTCAPTURED : 0) |
                    (atomic_load_explicit(&pm_stretch_wanted, memory_order_acquire) ? SIM_VID_IGNORE_VBAR : 0);
        vid_register_quit_callback(pm_quit_callback);
        mips_vid_register_close_hook(pm_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&fb_dev, "simh-ng: DECstation 3100 (OpenKN01 / pm0)", KN01_FB_W, KN01_FB_H, flags) == SCPE_OK) {
            static const MipsMenuConfig mcfg = {
                "simh-pmax-screenshot.png", "RZ4", 0, 0, 0, 0, 0
            };
            pm_vid_open = TRUE;
#ifdef USE_SIM_VIDEO
            if (pm_color)
                mips_splash_paint_8bit(KN01_FB_W, KN01_FB_H, MIPS_SPLASH_ACCENT_DEC);
            else
                mips_splash_paint_1bit(KN01_FB_W, KN01_FB_H);
#endif
            mips_macos_menu_set_stretch(atomic_load_explicit(&pm_stretch_wanted, memory_order_acquire));
            if (pm_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&pm_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&pm_fs_retry);
            }
            mips_macos_menu_install(&mcfg);
        }
    }
    if (((fb_dev.flags & DEV_DIS) || !pm_window_en) && pm_vid_open) {
        vid_close();
        pm_vid_open = FALSE;
        mips_lk201_hotkey_reset();
        mips_fb_fs_retry_reset(&pm_fs_retry);
    }
#endif
    if (fb_dev.flags & DEV_DIS)
        sim_cancel(&pm_unit);
    else
        sim_activate_after(&pm_unit, pm_unit.wait);
    return SCPE_OK;
}

static t_stat pm_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    pm_color = (val != 0);
    return SCPE_OK;
}

static t_stat pm_show_mode(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s", pm_color ? "COLOR (1024x864x8)" : "MONO (1024x864x1)");
    return SCPE_OK;
}

static t_stat pm_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    pm_window_en = (val != 0);
    return pm_reset(&fb_dev);
}

static t_stat pm_set_capture(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    pm_capture_en = (val != 0);
    return pm_reset(&fb_dev);
}

static t_stat pm_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    pm_fullscreen_wanted = (val != 0);
#ifdef USE_SIM_VIDEO
    if (!pm_fullscreen_wanted)
        mips_fb_fs_retry_disarm(&pm_fs_retry);
    if (pm_vid_open)
        (void)vid_set_fullscreen(pm_fullscreen_wanted);
#endif
    return SCPE_OK;
}

static t_stat pm_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    t_bool active = pm_fullscreen_wanted;
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    if (pm_vid_open)
        active = vid_is_fullscreen();
#endif
    fprintf(st, "fullscreen=%s", active ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat pm_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    int want = (val != 0) ? 1 : 0;
    int prev = atomic_exchange_explicit(&pm_stretch_wanted, want, memory_order_acq_rel);
    (void)uptr; (void)cptr; (void)desc;
    mips_macos_menu_set_stretch(want);
#ifdef USE_SIM_VIDEO
    if (prev != want && pm_vid_open) {
        int flags = SIM_VID_RESIZABLE |
                    (pm_capture_en ? SIM_VID_INPUTCAPTURED : 0) |
                    (want ? SIM_VID_IGNORE_VBAR : 0);
        mips_fb_fs_preserve_before_close(&pm_fs_retry, &pm_fullscreen_wanted);
        vid_close();
        pm_vid_open = FALSE;
        mips_lk201_hotkey_reset();
        vid_register_quit_callback(pm_quit_callback);
        mips_vid_register_close_hook(pm_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&fb_dev, "simh-ng: DECstation 3100 (OpenKN01 / pm0)", KN01_FB_W, KN01_FB_H, flags) == SCPE_OK) {
            pm_vid_open = TRUE;
            memset(pm_dirty, 1, sizeof(pm_dirty));
            pm_cmap_dirty = TRUE;
            if (pm_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&pm_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&pm_fs_retry);
            }
        }
    }
#else
    (void)prev;
#endif
    return SCPE_OK;
}

static t_stat pm_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "stretch=%s",
            atomic_load_explicit(&pm_stretch_wanted, memory_order_acquire) ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat pm_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    FILE *fp;
    uint32 y, x;
    uint32 nz_pixels = 0;
    uint8 row[KN01_FB_W * 3u];
    (void)uptr; (void)val; (void)desc;
    if (cptr == NULL || *cptr == '\0')
        return SCPE_ARG;
    if (pm_vram == NULL)
        return SCPE_UNATT;
    fp = fopen(cptr, "wb");
    if (fp == NULL)
        return SCPE_OPENERR;
    fprintf(fp, "P6\n%u %u\n255\n", KN01_FB_W, KN01_FB_H);
    for (y = 0; y < KN01_FB_H; y++) {
        if (pm_color) {
            const uint8 *src = &pm_vram[y * KN01_FB_W];
            for (x = 0; x < KN01_FB_W; x++) {
                uint8 idx = src[x];
                uint32 rgb = pm_cmap[idx & pm_dac_mask];
                if (idx != 0u)
                    nz_pixels++;
                row[x * 3u + 0u] = (uint8)((rgb >> 16) & 0xFFu);
                row[x * 3u + 1u] = (uint8)((rgb >> 8) & 0xFFu);
                row[x * 3u + 2u] = (uint8)(rgb & 0xFFu);
            }
        } else {
            const uint8 *src = &pm_vram[y * 256u];
            for (x = 0; x < KN01_FB_W; x++) {
                uint8 bit = (src[x >> 3] >> (x & 7u)) & 1u;
                uint8 v = bit ? 0xFFu : 0x00u;
                if (bit != 0u)
                    nz_pixels++;
                row[x * 3u + 0u] = v;
                row[x * 3u + 1u] = v;
                row[x * 3u + 2u] = v;
            }
        }
        fwrite(row, 1, sizeof(row), fp);
    }
    fclose(fp);
    sim_printf("%%PM0: screenshot saved (%s, %s, nz_pixels=%u, vram_writes=%u)\n",
               cptr, pm_color ? "COLOR" : "MONO", nz_pixels, pm_vram_writes);
    return SCPE_OK;
}

static t_stat pm_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    char buf[512];
    size_t i = 0, o = 0;
    (void)uptr; (void)val; (void)desc;
    if (cptr == NULL || *cptr == '\0')
        return SCPE_ARG;
    while (cptr[i] != '\0' && o + 1 < sizeof(buf)) {
        if (strncmp(&cptr[i], "<cr>", 4) == 0 || strncmp(&cptr[i], "<CR>", 4) == 0) {
            buf[o++] = '\r';
            i += 4;
        } else if (strncmp(&cptr[i], "<sp>", 4) == 0 || strncmp(&cptr[i], "<SP>", 4) == 0) {
            buf[o++] = ' ';
            i += 4;
        } else {
            buf[o++] = cptr[i++];
        }
    }
    buf[o] = '\0';
    mips_lk201_paste_text(buf);
    return SCPE_OK;
}

static t_stat pm_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    fprintf(st, "%s 1024x864 %s (%s, SDL2 available, %u VRAM writes)",
            pm_window_en ? "WINDOW" : "HEADLESS",
            pm_color ? "COLOR" : "MONO",
            pm_capture_en ? "CAPTURE" : "NOCAPTURE",
            pm_vram_writes);
#else
    fprintf(st, "HEADLESS 1024x864 %s (compiled without USE_SIM_VIDEO, %u VRAM writes)",
            pm_color ? "COLOR" : "MONO", pm_vram_writes);
#endif
    return SCPE_OK;
}
