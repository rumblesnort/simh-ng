/* maxine_io.c: Personal DECstation 5000/xx (KN02-CA/KN04-CA / MAXINE)
                on-board devices: xcfb0 (IMS G332), dtop0, fdc0 (82077AA), bba0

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
     [KN02CASYS] Personal DECstation 5000/20, /25, /33, /50 (MAXINE) System Manual
                 (PA 0x0A000000 XCFB VRAM, 0x1C140000 IMS G332, 0x1C240000 DTOP,
                  0x1C280000 Am79C30A BBA, 0x1C2C0000 Intel 82077AA FDC)
     [IMSG332]   INMOS IMS G332 Colour Video Controller Data Sheet
     [I82077AA]  Intel 82077AA CHMOS Single-Chip Floppy Disk Controller Data Sheet
     [AM79C30]   AMD Am79C30A Digital Subscriber Controller Data Sheet
     [NETBSD]    NetBSD 11.x sys/arch/pmax/pmax/maxine.h, sys/dev/tc/xcfb.c,
                 sys/arch/pmax/ibus/dtop.c (cross-check only)
*/

#include "kn05_defs.h"
#include "mips_sleep.h"
#include "mips_macos_menu.h"
#include "mips_async_io.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include "mips_fb_hotkey.h"
#include "mips_splash.h"
static MipsFbHotkeyState dtop_fs_hotkey;
static MipsFbPasteQueue dtop_paste_q;
static _Atomic int xcfb_close_req = 0;

static void xcfb_quit_callback(void)
{
    atomic_store_explicit(&xcfb_close_req, 1, memory_order_release);
    stop_cpu = 1;
    mips_idle_wake();
}
#endif

#define XCFB_W          1024u
#define XCFB_H          768u
#define XCFB_VRAM_SIZE  (1024u * 1024u)

/* ============================================================================
 * XCFB: On-board 1024x768x8 Color Framebuffer + INMOS IMS G332 VDAC
 * ============================================================================ */

static uint8 *xcfb_vram = NULL;
static uint32 ims_cmap[256];
static uint32 ims_csr = 0;
static t_bool xcfb_window_en = FALSE;
static t_bool xcfb_capture_en = FALSE;
static t_bool xcfb_fullscreen_wanted = FALSE;
static _Atomic int xcfb_stretch_wanted = 0;
static t_bool xcfb_vid_open = FALSE;
#ifdef USE_SIM_VIDEO
static MipsFbFsRetry xcfb_fs_retry;
#endif
static uint32 xcfb_vram_writes = 0;
static t_bool xcfb_dirty[XCFB_H];
static t_bool xcfb_cmap_dirty = TRUE;
#ifdef USE_SIM_VIDEO
static uint32 xcfb_scan_buf[XCFB_W * XCFB_H];
static uint32 xcfb_mapped_pal[256];
static t_bool xcfb_pal_inited = FALSE;
#endif

static t_stat xcfb_reset(DEVICE *dptr);
static t_stat xcfb_svc(UNIT *uptr);
static t_stat xcfb_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xcfb_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat xcfb_set_capture(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xcfb_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xcfb_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat xcfb_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xcfb_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT xcfb_unit = { UDATA(&xcfb_svc, UNIT_IDLE, 0), 16667 };
static MipsFbSleep xcfb_sleep;

static REG xcfb_reg[] = {
    { FLDATA(WINDOW, xcfb_window_en, 0) },
    { FLDATA(CAPTURE, xcfb_capture_en, 0) },
    { DRDATA(VRAM_WRITES, xcfb_vram_writes, 32) },
    { NULL }
};

static const char *xcfb_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC PMAG-DV / KN02-CA (54-20922-01) On-Board xcfb0 1024x768x8 FB (PA 0x0A000000, IMS G332 at 0x1C140000, S/N AB24011902)";
}

static MTAB xcfb_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC PMAG-DV / KN02-CA (54-20922-01) On-Board xcfb0 1024x768x8 FB (S/N AB24011902)", NULL, NULL, NULL, NULL, "Display xcfb0 framebuffer" },
    { MTAB_XTD | MTAB_VDV, 0, "DISPLAY", NULL, NULL, &xcfb_show_display, NULL, "Show video window status" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "WINDOW",   &xcfb_set_display, NULL, NULL, "Enable SDL2 display window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "HEADLESS", &xcfb_set_display, NULL, NULL, "Use headless framebuffer" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "CAPTURE",  &xcfb_set_capture, NULL, NULL, "Capture mouse/keyboard in SDL2 window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOCAPTURE",&xcfb_set_capture, NULL, NULL, "Do not capture mouse/keyboard" },
    { MTAB_XTD | MTAB_VDV, 1, "FULLSCREEN", "FULLSCREEN", &xcfb_set_fullscreen, &xcfb_show_fullscreen, NULL, "Enable fullscreen SDL2 display" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOFULLSCREEN", &xcfb_set_fullscreen, NULL, NULL, "Use windowed SDL2 display" },
    { MTAB_XTD | MTAB_VDV, 1, "STRETCH", "STRETCH", &xcfb_set_stretch, &xcfb_show_stretch, NULL, "Stretch display to fill window/screen" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOSTRETCH", &xcfb_set_stretch, NULL, NULL, "Preserve aspect ratio (default)" },
    { 0 }
};

DEVICE xcfb_dev = {
    "XCFB", &xcfb_unit, xcfb_reg, xcfb_mod,
    1, 16, 24, 1, 16, 8,
    NULL, NULL, &xcfb_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DISPLAY | DEV_DEBUG, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &xcfb_description
};

uint32 maxine_xcfb_vram_read(uint32 off, uint32 width)
{
    uint32 v = 0;
    if (xcfb_vram != NULL && off + width <= XCFB_VRAM_SIZE)
        memcpy(&v, xcfb_vram + off, width);
    return v;
}

void maxine_xcfb_vram_write(uint32 off, uint32 width, uint32 data)
{
    if (xcfb_vram != NULL && off + width <= XCFB_VRAM_SIZE) {
        uint32 y = off >> 10;
        memcpy(xcfb_vram + off, &data, width);
        xcfb_vram_writes++;
        if (y < XCFB_H)
            xcfb_dirty[y] = TRUE;
    }
}

uint32 maxine_ims332_read(uint32 off)
{
    uint32 reg = (off >> 2) & 0x3FFu;
    if (reg == 0x060u)
        return ims_csr;
    if (reg >= 0x100u && reg < 0x200u)
        return ims_cmap[reg - 0x100u];
    return 0;
}

void maxine_ims332_write(uint32 off, uint32 data)
{
    uint32 reg = (off >> 2) & 0x3FFu;
    if (reg == 0x060u) {
        ims_csr = data;
    } else if (reg >= 0x100u && reg < 0x200u) {
        ims_cmap[reg - 0x100u] = data & 0xFFFFFFu;
        xcfb_cmap_dirty = TRUE;
    }
}

/* ============================================================================
 * DTOP: ACCESS.bus Desktop Bus Keyboard & Mouse (PA 0x1C240000)
 * ============================================================================ */

static uint8 dtop_rx_buf[64];
static uint32 dtop_rx_head = 0, dtop_rx_tail = 0;

static t_stat dtop_reset(DEVICE *dptr)
{
    (void)dptr;
    dtop_rx_head = dtop_rx_tail = 0;
#ifdef USE_SIM_VIDEO
    mips_fb_hotkey_reset(&dtop_fs_hotkey);
    mips_fb_paste_reset(&dtop_paste_q);
    mips_fb_fs_retry_reset(&xcfb_fs_retry);
#endif
    return SCPE_OK;
}

static const char *dtop_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC KN02-CA (54-20922-01) ACCESS.bus Desktop Bus Controller (dt0/dtop0, PA 0x1C280000, S/N AB24011902)";
}

static MTAB dtop_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC KN02-CA (54-20922-01) ACCESS.bus Desktop Bus Controller (dt0/dtop0, PA 0x1C280000, S/N AB24011902)", NULL, NULL, NULL, NULL, "Display DTOP controller" },
    { 0 }
};

static UNIT dtop_unit = { UDATA(NULL, 0, 0) };

DEVICE dtop_dev = {
    "DTOP", &dtop_unit, NULL, dtop_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &dtop_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &dtop_description
};

static void maxine_dtop_push_byte(uint8 b)
{
    uint32 next = (dtop_rx_head + 1u) & 63u;
    if (next != dtop_rx_tail) {
        dtop_rx_buf[dtop_rx_head] = b;
        dtop_rx_head = next;
    }
}

#ifdef USE_SIM_VIDEO
static void maxine_dtop_paste_key(uint32 key, uint32 state)
{
    if (state != SIM_KEYPRESS_DOWN)
        return;
    if (key == SIM_KEY_SHIFT_L || key == SIM_KEY_SHIFT_R ||
        key == SIM_KEY_CTRL_L || key == SIM_KEY_CTRL_R)
        return;
    maxine_dtop_push_byte((uint8)(key & 0xFFu));
}
#endif

static void maxine_dtop_poll_video(void)
{
#ifdef USE_SIM_VIDEO
    SIM_KEY_EVENT kev;
    SIM_MOUSE_EVENT mev;
    while (vid_poll_kb(&kev) == SCPE_OK) {
        if (mips_fb_hotkey_check_ex(&dtop_fs_hotkey, &kev, &xcfb_fullscreen_wanted, &xcfb_fs_retry))
            continue;
        if (mips_fb_hotkey_check_paste(&dtop_fs_hotkey, &kev, &dtop_paste_q, maxine_dtop_paste_key))
            continue;
        maxine_dtop_push_byte((uint8)(kev.key & 0xFFu));
    }
    mips_fb_paste_tick(&dtop_paste_q, maxine_dtop_paste_key);
    while (vid_poll_mouse(&mev) == SCPE_OK) {
        (void)mev;
    }
#endif
}

uint32 maxine_dtop_read(uint32 off)
{
    (void)off;
    if (dtop_rx_head != dtop_rx_tail) {
        uint8 b = dtop_rx_buf[dtop_rx_tail];
        dtop_rx_tail = (dtop_rx_tail + 1u) & 63u;
        return (uint32)b;
    }
    return 0;
}

void maxine_dtop_write(uint32 off, uint32 data)
{
    (void)off;
    (void)data;
}

/* ============================================================================
 * BBA: AMD Am79C30A ISDN / Audio Controller (PA 0x1C280000)
 * ============================================================================ */

static uint32 bba_regs[16];

static t_stat bba_reset(DEVICE *dptr)
{
    (void)dptr;
    memset(bba_regs, 0, sizeof(bba_regs));
    return SCPE_OK;
}

static const char *bba_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC KN02-CA (54-20922-01) AMD Am79C30A ISDN/Audio Codec (bba0/audio0, PA 0x1C240000, S/N AB24011902)";
}

static MTAB bba_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC KN02-CA (54-20922-01) AMD Am79C30A ISDN/Audio Codec (bba0/audio0, PA 0x1C240000, S/N AB24011902)", NULL, NULL, NULL, NULL, "Display BBA codec" },
    { 0 }
};

static UNIT bba_unit = { UDATA(NULL, 0, 0) };

DEVICE bba_dev = {
    "BBA", &bba_unit, NULL, bba_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &bba_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &bba_description
};

uint32 maxine_bba_read(uint32 off)
{
    return bba_regs[(off >> 2) & 0xFu];
}

void maxine_bba_write(uint32 off, uint32 data)
{
    bba_regs[(off >> 2) & 0xFu] = data & 0xFFu;
}

/* ============================================================================
 * FD: Intel 82077AA Floppy Disk Controller (PA 0x1C2C0000)
 * ============================================================================ */

static uint8 fdc_dor = 0;
static uint8 fdc_msr = 0x80u; /* RQM */
static uint8 fdc_fifo[16];
static uint32 fdc_fifo_idx = 0, fdc_fifo_len = 0;

static t_stat fd_reset(DEVICE *dptr)
{
    (void)dptr;
    fdc_dor = 0;
    fdc_msr = 0x80u;
    fdc_fifo_idx = fdc_fifo_len = 0;
    return SCPE_OK;
}

static const char *fd_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC RX26 / Intel 82077AA (54-20922-01) 3.5\" Floppy Controller (fdc0, PA 0x1C2C0000, 1.44MB/2.88MB, S/N AB24011902)";
}

static MTAB fd_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC RX26 / Intel 82077AA (54-20922-01) 3.5\" Floppy Controller (fdc0, PA 0x1C2C0000, S/N AB24011902)", NULL, NULL, NULL, NULL, "Display floppy controller" },
    { 0 }
};

static UNIT fd_unit = { UDATA(NULL, UNIT_FIX | UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 1474560u) };

DEVICE fd_dev = {
    "FD", &fd_unit, NULL, fd_mod,
    1, 16, 20, 1, 16, 8,
    NULL, NULL, &fd_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE | DEV_DIS, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &fd_description
};

uint32 maxine_fdc_read(uint32 off)
{
    uint32 reg = (off >> 2) & 7u;
    switch (reg) {
    case 2: return fdc_dor;
    case 4: return fdc_msr;
    case 5:
        if (fdc_fifo_idx < fdc_fifo_len) {
            uint8 v = fdc_fifo[fdc_fifo_idx++];
            if (fdc_fifo_idx >= fdc_fifo_len)
                fdc_msr = 0x80u;
            return v;
        }
        return 0;
    case 7: return 0x00u; /* DIR */
    default: return 0;
    }
}

void maxine_fdc_write(uint32 off, uint32 data)
{
    uint32 reg = (off >> 2) & 7u;
    uint8 b = (uint8)(data & 0xFFu);
    if (reg == 2u) {
        fdc_dor = b;
        if (!(b & 0x04u)) {
            fdc_msr = 0x80u;
            fdc_fifo_idx = fdc_fifo_len = 0;
        }
    } else if (reg == 5u) {
        if (b == 0x10u) { /* VERSION */
            fdc_fifo[0] = 0x90u; /* 82077AA */
            fdc_fifo_idx = 0;
            fdc_fifo_len = 1;
            fdc_msr = 0xD0u; /* RQM | DIO | CB */
        } else if (b == 0x08u) { /* SENSE INTERRUPT */
            fdc_fifo[0] = 0x80u;
            fdc_fifo[1] = 0x00u;
            fdc_fifo_idx = 0;
            fdc_fifo_len = 2;
            fdc_msr = 0xD0u;
        }
    }
}

#ifdef USE_SIM_VIDEO
static void xcfb_handle_close_req(void)
{
    if (atomic_exchange_explicit(&xcfb_close_req, 0, memory_order_acq_rel)) {
        if (xcfb_vid_open) {
            vid_close();
            xcfb_vid_open = FALSE;
            mips_fb_hotkey_reset(&dtop_fs_hotkey);
    mips_fb_paste_reset(&dtop_paste_q);
            mips_fb_fs_retry_reset(&xcfb_fs_retry);
        }
        xcfb_fullscreen_wanted = FALSE;
        sim_printf("%%XCFB0: Window closed; broke to sim>\n");
        stop_cpu = 1;
    }
}

static void xcfb_process_menu_actions(void)
{
    MipsMenuAction act = MIPS_MENU_NONE;
    char path[1024];

    while (mips_macos_menu_pop(&act, path, sizeof(path))) {
        switch (act) {
        case MIPS_MENU_SCREENSHOT: {
            if (xcfb_vram != NULL) {
                uint32 *argb = (uint32 *)malloc((size_t)XCFB_W * (size_t)XCFB_H * sizeof(uint32));
                if (argb) {
                    uint32 y, x;
                    for (y = 0; y < XCFB_H; y++) {
                        const uint8 *src = &xcfb_vram[y * XCFB_W];
                        for (x = 0; x < XCFB_W; x++)
                            argb[y * XCFB_W + x] = 0xFF000000u | ims_cmap[src[x]];
                    }
                    int rc = mips_macos_save_png(path, argb, XCFB_W, XCFB_H);
                    free(argb);
                    sim_printf("%%XCFB0-MENU: screenshot %s (%s)\n",
                               (rc == 0) ? "saved" : "failed", path);
                }
            }
            break;
        }
        case MIPS_MENU_TOGGLE_FULLSCREEN:
            xcfb_fullscreen_wanted = (path[0] == '1');
            mips_fb_fs_retry_disarm(&xcfb_fs_retry);
            break;
        case MIPS_MENU_TOGGLE_STRETCH: {
            int want = atomic_load_explicit(&xcfb_stretch_wanted, memory_order_acquire) ? 0 : 1;
            (void)xcfb_set_stretch(&xcfb_unit, want, NULL, NULL);
            break;
        }
        case MIPS_MENU_PASTE:
            mips_fb_paste_from_host(&dtop_paste_q);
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

static t_stat xcfb_svc(UNIT *uptr)
{
    if (!(xcfb_dev.flags & DEV_DIS)) {
        maxine_dtop_poll_video();
#ifdef USE_SIM_VIDEO
        xcfb_handle_close_req();
        if (xcfb_vid_open && xcfb_vram != NULL) {
            xcfb_process_menu_actions();
            mips_fb_fs_retry_tick(&xcfb_fs_retry, xcfb_vid_open, &xcfb_fullscreen_wanted);
            uint32 y, span = 0;
            t_bool any = FALSE;
            if (xcfb_cmap_dirty || !xcfb_pal_inited) {
                uint32 i;
                for (i = 0; i < 256u; i++) {
                    uint32 rgb = ims_cmap[i];
                    xcfb_mapped_pal[i] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                }
                xcfb_pal_inited = TRUE;
            }
            for (y = 0; y < XCFB_H; y++) {
                if (xcfb_dirty[y] || xcfb_cmap_dirty) {
                    uint32 x;
                    uint32 *dst = &xcfb_scan_buf[y * XCFB_W];
                    const uint8 *src = &xcfb_vram[y * XCFB_W];
                    for (x = 0; x < XCFB_W; x++)
                        dst[x] = xcfb_mapped_pal[src[x]];
                    xcfb_dirty[y] = FALSE;
                    span++;
                    any = TRUE;
                } else if (span > 0u) {
                    vid_draw(0, (int32)(y - span), XCFB_W, (int32)span, &xcfb_scan_buf[(y - span) * XCFB_W]);
                    span = 0;
                }
            }
            if (span > 0u)
                vid_draw(0, (int32)(XCFB_H - span), XCFB_W, (int32)span, &xcfb_scan_buf[(XCFB_H - span) * XCFB_W]);
            xcfb_cmap_dirty = FALSE;
            if (any)
                vid_refresh();
        }
#endif
        {
#ifdef USE_SIM_VIDEO
            t_bool v_open = xcfb_vid_open;
            t_bool active_now = (v_open && xcfb_cmap_dirty);
            if (xcfb_fs_retry.retry_stage != 0u || xcfb_fs_retry.debounce_pending != 0u ||
                dtop_paste_q.head < dtop_paste_q.len)
                active_now = TRUE;
#else
            t_bool v_open = FALSE;
            t_bool active_now = FALSE;
#endif
            sim_activate_after(uptr, mips_fb_sleep_next_us(&xcfb_sleep, "XCFB", v_open, active_now));
        }
    }
    return SCPE_OK;
}

static t_stat xcfb_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
#ifdef USE_SIM_VIDEO
    mips_fb_hotkey_reset(&dtop_fs_hotkey);
    mips_fb_paste_reset(&dtop_paste_q);
    mips_fb_fs_retry_reset(&xcfb_fs_retry);
#endif
    if (xcfb_vram == NULL)
        xcfb_vram = (uint8 *)calloc(1, XCFB_VRAM_SIZE);
    for (i = 0; i < 256u; i++)
        ims_cmap[i] = (i << 16) | (i << 8) | i;
    ims_csr = 0;
    xcfb_vram_writes = 0;
    memset(xcfb_dirty, 1, sizeof(xcfb_dirty));
    xcfb_cmap_dirty = TRUE;

#ifdef USE_SIM_VIDEO
    if (!(xcfb_dev.flags & DEV_DIS) && xcfb_window_en && !xcfb_vid_open) {
        int flags = SIM_VID_RESIZABLE |
                    (xcfb_capture_en ? SIM_VID_INPUTCAPTURED : 0) |
                    (atomic_load_explicit(&xcfb_stretch_wanted, memory_order_acquire) ? SIM_VID_IGNORE_VBAR : 0);
        vid_register_quit_callback(xcfb_quit_callback);
        mips_vid_register_close_hook(xcfb_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&xcfb_dev, "simh-ng: Personal DECstation 5000/50 (OpenKN02 / xcfb0)", XCFB_W, XCFB_H, flags) == SCPE_OK) {
            static const MipsMenuConfig mcfg = {
                "simh-maxine-screenshot.png", "RZ4", 0, 0, 0, 0, 0
            };
            xcfb_vid_open = TRUE;
#ifdef USE_SIM_VIDEO
            mips_splash_paint_8bit(XCFB_W, XCFB_H, MIPS_SPLASH_ACCENT_DEC);
#endif
            mips_macos_menu_set_stretch(atomic_load_explicit(&xcfb_stretch_wanted, memory_order_acquire));
            if (xcfb_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&xcfb_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&xcfb_fs_retry);
            }
            mips_macos_menu_install(&mcfg);
        }
    }
    if (((xcfb_dev.flags & DEV_DIS) || !xcfb_window_en) && xcfb_vid_open) {
        vid_close();
        xcfb_vid_open = FALSE;
        mips_fb_hotkey_reset(&dtop_fs_hotkey);
    mips_fb_paste_reset(&dtop_paste_q);
        mips_fb_fs_retry_reset(&xcfb_fs_retry);
    }
#endif
    if (xcfb_dev.flags & DEV_DIS)
        sim_cancel(&xcfb_unit);
    else
        sim_activate_after(&xcfb_unit, xcfb_unit.wait);
    return SCPE_OK;
}

static t_stat xcfb_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    xcfb_window_en = (val != 0);
    return xcfb_reset(&xcfb_dev);
}

static t_stat xcfb_set_capture(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    xcfb_capture_en = (val != 0);
    return xcfb_reset(&xcfb_dev);
}

static t_stat xcfb_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    xcfb_fullscreen_wanted = (val != 0);
#ifdef USE_SIM_VIDEO
    if (!xcfb_fullscreen_wanted)
        mips_fb_fs_retry_disarm(&xcfb_fs_retry);
    if (xcfb_vid_open)
        (void)vid_set_fullscreen(xcfb_fullscreen_wanted);
#endif
    return SCPE_OK;
}

static t_stat xcfb_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    t_bool active = xcfb_fullscreen_wanted;
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    if (xcfb_vid_open)
        active = vid_is_fullscreen();
#endif
    fprintf(st, "fullscreen=%s", active ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat xcfb_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    int want = (val != 0) ? 1 : 0;
    int prev = atomic_exchange_explicit(&xcfb_stretch_wanted, want, memory_order_acq_rel);
    (void)uptr; (void)cptr; (void)desc;
    mips_macos_menu_set_stretch(want);
#ifdef USE_SIM_VIDEO
    if (prev != want && xcfb_vid_open) {
        int flags = SIM_VID_RESIZABLE |
                    (xcfb_capture_en ? SIM_VID_INPUTCAPTURED : 0) |
                    (want ? SIM_VID_IGNORE_VBAR : 0);
        mips_fb_fs_preserve_before_close(&xcfb_fs_retry, &xcfb_fullscreen_wanted);
        vid_close();
        xcfb_vid_open = FALSE;
        mips_fb_hotkey_reset(&dtop_fs_hotkey);
    mips_fb_paste_reset(&dtop_paste_q);
        vid_register_quit_callback(xcfb_quit_callback);
        mips_vid_register_close_hook(xcfb_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&xcfb_dev, "simh-ng: Personal DECstation 5000/50 (OpenKN02 / xcfb0)", XCFB_W, XCFB_H, flags) == SCPE_OK) {
            xcfb_vid_open = TRUE;
            memset(xcfb_dirty, 1, sizeof(xcfb_dirty));
            xcfb_cmap_dirty = TRUE;
            if (xcfb_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&xcfb_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&xcfb_fs_retry);
            }
        }
    }
#else
    (void)prev;
#endif
    return SCPE_OK;
}

static t_stat xcfb_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "stretch=%s",
            atomic_load_explicit(&xcfb_stretch_wanted, memory_order_acquire) ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat xcfb_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    fprintf(st, "%s 1024x768 %s (SDL2 available, %u VRAM writes)",
            xcfb_window_en ? "WINDOW" : "HEADLESS",
            xcfb_capture_en ? "CAPTURE" : "NOCAPTURE",
            xcfb_vram_writes);
#else
    fprintf(st, "HEADLESS 1024x768 (compiled without USE_SIM_VIDEO, %u VRAM writes)",
            xcfb_vram_writes);
#endif
    return SCPE_OK;
}
