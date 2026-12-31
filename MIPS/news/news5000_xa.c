/* news5000_xa.c: Sony NEWS NWS-5000 XA (xafb) Color Framebuffer & APbus Kbd/Mouse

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
     [NEWS5000]    Sony NEWS NWS-5000 Hardware Architecture (APbus, XA/xafb)
     [NETBSD-NEWS] NetBSD 11.1/newsmips (xafb.c, kb_ap.c, ms_ap.c, news5000.c)
                   - factual register offsets, palette writes, scancode layout,
                   and 3-byte mouse packet format cross-reference only
     [NEWSOS421]   Sony NEWS-OS 4.2.1R (xa/xafb driver) - factual cross-reference
*/

#include "kn05/kn05_defs.h"
#include "mips_sleep.h"
#include "mips_macos_menu.h"
#include "mips_async_io.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include "mips_fb_hotkey.h"
#include "mips_splash.h"
static MipsFbHotkeyState xa_fs_hotkey;
static MipsFbPasteQueue xa_paste_q;
#endif
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdatomic.h>

#define XA_WIDTH            1280u
#define XA_HEIGHT           1024u
#define XA_STRIDE           2048u               /* [NETBSD-NEWS] xafb_common_init linebytes */
#define XA_VRAM_SIZE        (XA_HEIGHT * XA_STRIDE) /* 2 MB (0x00200000) */
#define XA_VBLANK_US        16667u              /* ~60 Hz SDL2 refresh/poll */
#define XA_FIFO_MASK        63u

extern void news5000_kbd_irq_set(void);
extern void news5000_kbd_irq_clr(void);

static uint8  *xa_vram = NULL;
#ifdef USE_SIM_VIDEO
static uint32 *xa_scan = NULL;
static t_bool  xa_vid_open = FALSE;
static atomic_int xa_close_req = 0;
static uint32  xa_mapped_pal[256];
#endif
static uint32  xa_palette[256];
static uint32  xa_pal_idx = 0;
static uint32  xa_pal_sub = 0;
static uint8   xa_pal_rgb[3];
static uint32  xa_ctl_reg = 0;
static t_bool  xa_dirty = FALSE;
static t_bool  xa_pal_dirty = TRUE;
static t_bool  xa_row_dirty[XA_HEIGHT];
static t_bool  xa_window_en = FALSE;
static t_bool  xa_fullscreen_wanted = FALSE;
static _Atomic int xa_stretch_wanted = 0;
#ifdef USE_SIM_VIDEO
static MipsFbFsRetry xa_fs_retry;
#endif
static t_bool  xa_console_en = FALSE; /* DIPSW bit 0: 0 = serial console (safe for NetBSD 11.1 GENERIC), 1 = FB console */

/* APbus Keyboard (kb_ap) state [NETBSD-NEWS] */
static uint8   kb_fifo[64];
static uint32  kb_head = 0, kb_tail = 0;
static uint32  kb_ien = 0;
static uint32  kb_reg0c = 0, kb_reg10 = 0, kb_reg3c = 0;

/* APbus Mouse (ms_ap) state [NETBSD-NEWS] */
static uint8   ms_fifo[64];
static uint32  ms_head = 0, ms_tail = 0;
static uint32  ms_ien = 0;
static uint32  ms_reg0c = 0, ms_reg10 = 0;
static uint8   ms_btns = 0;
static int32   ms_last_x = 0, ms_last_y = 0;
static t_bool  ms_have_pos = FALSE;

static t_stat xa_svc(UNIT *uptr);
static t_stat xa_reset(DEVICE *dptr);
static t_stat xa_set_window(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xa_show_window(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat xa_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xa_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat xa_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xa_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat xa_set_console(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xa_show_console(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat xa_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc);

static UNIT xa_unit = { UDATA(&xa_svc, UNIT_IDLE, 0), XA_VBLANK_US };
static MipsFbSleep xa_sleep;

static MTAB xa_mod[] = {
    { MTAB_XTD|MTAB_VDV, 1, "WINDOW", "WINDOW", &xa_set_window, &xa_show_window, NULL, "Open SDL2 framebuffer window" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOWINDOW", &xa_set_window, NULL, NULL, "Disable SDL2 framebuffer window" },
    { MTAB_XTD|MTAB_VDV, 1, "FULLSCREEN", "FULLSCREEN", &xa_set_fullscreen, &xa_show_fullscreen, NULL, "Enable fullscreen SDL2 display" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOFULLSCREEN", &xa_set_fullscreen, NULL, NULL, "Use windowed SDL2 display" },
    { MTAB_XTD|MTAB_VDV, 1, "STRETCH", "STRETCH", &xa_set_stretch, &xa_show_stretch, NULL, "Stretch display to fill window/screen" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOSTRETCH", &xa_set_stretch, NULL, NULL, "Preserve aspect ratio (default)" },
    { MTAB_XTD|MTAB_VDV, 1, "CONSOLE", "CONSOLE", &xa_set_console, &xa_show_console, NULL, "Set DIPSW bit 0 for framebuffer boot console" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOCONSOLE", &xa_set_console, NULL, NULL, "Clear DIPSW bit 0 for serial boot console (default)" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "SCREENSHOT", &xa_set_screenshot, NULL, NULL, "Save framebuffer to PPM file" },
    { 0 }
};

static const char *xa_description(DEVICE *dptr)
{
    (void)dptr;
    return "Sony NWS-5000 XA (xafb) 1280x1024 8bpp APbus Framebuffer & Kbd/Mouse";
}

DEVICE xa_dev = {
    "XA", &xa_unit, NULL, xa_mod,
    1, 16, 21, 4, 16, 32,
    NULL, NULL, &xa_reset,
    NULL, NULL, NULL, NULL, DEV_DISABLE | DEV_DIS, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &xa_description
};

static t_bool kb_fifo_empty(void)
{
    return kb_head == kb_tail;
}

static t_bool ms_fifo_empty(void)
{
    return ms_head == ms_tail;
}

static void xa_update_kbd_irq(void)
{
    if ((kb_ien && !kb_fifo_empty()) || (ms_ien && !ms_fifo_empty()))
        news5000_kbd_irq_set();
    else
        news5000_kbd_irq_clr();
}

#ifdef USE_SIM_VIDEO
static void kb_fifo_push(uint8 code)
{
    uint32 next = (kb_head + 1u) & XA_FIFO_MASK;
    if (next != kb_tail) {
        kb_fifo[kb_head] = code;
        kb_head = next;
    }
    xa_update_kbd_irq();
}

static void ms_fifo_push(uint8 b)
{
    uint32 next = (ms_head + 1u) & XA_FIFO_MASK;
    if (next != ms_tail) {
        ms_fifo[ms_head] = b;
        ms_head = next;
    }
}
#endif

t_bool news5000_xa_enabled(void)
{
    return (xa_dev.flags & DEV_DIS) == 0u;
}

t_bool news5000_xa_console_enabled(void)
{
    return news5000_xa_enabled() && xa_console_en;
}

static void xa_ensure_vram(void)
{
    if (!xa_vram)
        xa_vram = (uint8 *)calloc(1, XA_VRAM_SIZE);
}

uint32 news5000_xa_vram_read(uint32 off, uint32 width)
{
    uint32 v = 0, i;
    xa_ensure_vram();
    if (!xa_vram || (off + width) > XA_VRAM_SIZE)
        return 0;
    for (i = 0; i < width; i++)
        v = (v << 8) | xa_vram[off + i];
    return v;
}

void news5000_xa_vram_write(uint32 off, uint32 width, uint32 val)
{
    uint32 i, y0, y1, y;
    xa_ensure_vram();
    if (!xa_vram || (off + width) > XA_VRAM_SIZE)
        return;
    for (i = 0; i < width; i++)
        xa_vram[off + i] = (uint8)((val >> ((width - 1u - i) * 8u)) & 0xFFu);
    y0 = off / XA_STRIDE;
    y1 = (off + width - 1u) / XA_STRIDE;
    if (y1 >= XA_HEIGHT)
        y1 = XA_HEIGHT - 1u;
    for (y = y0; y <= y1; y++)
        xa_row_dirty[y] = TRUE;
    xa_dirty = TRUE;
}

uint32 news5000_xa_reg_read(uint32 off)
{
    switch (off & 0xFFu) {
    case 0x04u:
        return xa_pal_idx;
    case 0x0Cu:
        return xa_ctl_reg;
    case 0x1Cu: {
        uint32 rgb = xa_palette[xa_pal_idx & 0xFFu];
        uint32 v = (xa_pal_sub == 0u) ? ((rgb >> 16) & 0xFFu) :
                   (xa_pal_sub == 1u) ? ((rgb >> 8) & 0xFFu) :
                                        (rgb & 0xFFu);
        xa_pal_sub = (xa_pal_sub + 1u) % 3u;
        return v;
    }
    default:
        return 0;
    }
}

void news5000_xa_reg_write(uint32 off, uint32 val)
{
    switch (off & 0xFFu) {
    case 0x04u:
        xa_pal_idx = val & 0xFFu;
        xa_pal_sub = 0;
        break;
    case 0x0Cu:
        xa_ctl_reg = val;
        xa_pal_sub = 0;
        break;
    case 0x1Cu:
        /* [NETBSD-NEWS] xafb_common_init/xafb_putcmap write R, G, B sequentially */
        xa_pal_rgb[xa_pal_sub] = (uint8)(val & 0xFFu);
        xa_pal_sub++;
        if (xa_pal_sub >= 3u) {
            xa_palette[xa_pal_idx & 0xFFu] =
                ((uint32)xa_pal_rgb[0] << 16) |
                ((uint32)xa_pal_rgb[1] << 8)  |
                ((uint32)xa_pal_rgb[2]);
            xa_pal_idx = (xa_pal_idx + 1u) & 0xFFu;
            xa_pal_sub = 0;
            xa_pal_dirty = TRUE;
            xa_dirty = TRUE;
        }
        break;
    default:
        break;
    }
}

/* APbus keyboard register interface (PA 0x1F900000) [NETBSD-NEWS] */
uint32 news5000_kb_read(uint32 off)
{
    switch (off & 0xFFu) {
    case 0x00u: {
        uint8 c = 0;
        if (!kb_fifo_empty()) {
            c = kb_fifo[kb_tail];
            kb_tail = (kb_tail + 1u) & XA_FIFO_MASK;
        }
        xa_update_kbd_irq();
        return c;
    }
    case 0x04u:
        return kb_fifo_empty() ? 0u : 0x02u; /* bit 1: RX ready */
    case 0x08u:
        return kb_ien;
    case 0x0Cu:
        return kb_reg0c;
    case 0x10u:
        return kb_reg10;
    case 0x34u:
        return 0x01u; /* [NEWSOS421] kb0 TX FIFO ready */
    case 0x3Cu:
        return kb_reg3c;
    default:
        return 0;
    }
}

void news5000_kb_write(uint32 off, uint32 val)
{
    switch (off & 0xFFu) {
    case 0x08u:
        kb_ien = val & 1u;
        xa_update_kbd_irq();
        break;
    case 0x0Cu:
        kb_reg0c = val;
        break;
    case 0x10u:
        kb_reg10 = val;
        break;
    case 0x3Cu:
        kb_reg3c = val;
        break;
    default:
        break;
    }
}

/* APbus mouse register interface (PA 0x1F900100) [NETBSD-NEWS] */
uint32 news5000_ms_read(uint32 off)
{
    switch (off & 0xFFu) {
    case 0x00u: {
        uint8 c = 0;
        if (!ms_fifo_empty()) {
            c = ms_fifo[ms_tail];
            ms_tail = (ms_tail + 1u) & XA_FIFO_MASK;
        }
        xa_update_kbd_irq();
        return c;
    }
    case 0x04u:
        return ms_fifo_empty() ? 0u : 0x02u; /* bit 1: RX ready */
    case 0x08u:
        return ms_ien;
    case 0x0Cu:
        return ms_reg0c;
    case 0x10u:
        return ms_reg10;
    case 0x34u:
        return 0x01u; /* [NEWSOS421] ms0 TX FIFO ready */
    default:
        return 0;
    }
}

void news5000_ms_write(uint32 off, uint32 val)
{
    switch (off & 0xFFu) {
    case 0x08u:
        ms_ien = val & 1u;
        xa_update_kbd_irq();
        break;
    case 0x0Cu:
        ms_reg0c = val;
        break;
    case 0x10u:
        ms_reg10 = val;
        break;
    default:
        break;
    }
}

#ifdef USE_SIM_VIDEO
/* Map SIMH SIM_KEY_* to Sony NEWS APbus keyboard scancode [NETBSD-NEWS] */
static uint8 sim_key_to_news(uint32 key)
{
    switch (key) {
    case SIM_KEY_ESC:          return 0x0Bu;
    case SIM_KEY_1:            return 0x0Cu;
    case SIM_KEY_2:            return 0x0Du;
    case SIM_KEY_3:            return 0x0Eu;
    case SIM_KEY_4:            return 0x0Fu;
    case SIM_KEY_5:            return 0x10u;
    case SIM_KEY_6:            return 0x11u;
    case SIM_KEY_7:            return 0x12u;
    case SIM_KEY_8:            return 0x13u;
    case SIM_KEY_9:            return 0x14u;
    case SIM_KEY_0:            return 0x15u;
    case SIM_KEY_MINUS:        return 0x16u;
    case SIM_KEY_EQUALS:       return 0x17u;
    case SIM_KEY_BACKSLASH:    return 0x18u;
    case SIM_KEY_BACKSPACE:    return 0x19u;
    case SIM_KEY_TAB:          return 0x1Au;
    case SIM_KEY_Q:            return 0x1Bu;
    case SIM_KEY_W:            return 0x1Cu;
    case SIM_KEY_E:            return 0x1Du;
    case SIM_KEY_R:            return 0x1Eu;
    case SIM_KEY_T:            return 0x1Fu;
    case SIM_KEY_Y:            return 0x20u;
    case SIM_KEY_U:            return 0x21u;
    case SIM_KEY_I:            return 0x22u;
    case SIM_KEY_O:            return 0x23u;
    case SIM_KEY_P:            return 0x24u;
    case SIM_KEY_LEFT_BRACKET: return 0x25u;
    case SIM_KEY_RIGHT_BRACKET:return 0x26u;
    case SIM_KEY_DELETE:       return 0x27u;
    case SIM_KEY_CTRL_L:
    case SIM_KEY_CTRL_R:       return 0x28u;
    case SIM_KEY_A:            return 0x29u;
    case SIM_KEY_S:            return 0x2Au;
    case SIM_KEY_D:            return 0x2Bu;
    case SIM_KEY_F:            return 0x2Cu;
    case SIM_KEY_G:            return 0x2Du;
    case SIM_KEY_H:            return 0x2Eu;
    case SIM_KEY_J:            return 0x2Fu;
    case SIM_KEY_K:            return 0x30u;
    case SIM_KEY_L:            return 0x31u;
    case SIM_KEY_SEMICOLON:    return 0x32u;
    case SIM_KEY_SINGLE_QUOTE: return 0x33u;
    case SIM_KEY_BACKQUOTE:    return 0x34u;
    case SIM_KEY_ENTER:        return 0x35u;
    case SIM_KEY_SHIFT_L:      return 0x36u;
    case SIM_KEY_Z:            return 0x37u;
    case SIM_KEY_X:            return 0x38u;
    case SIM_KEY_C:            return 0x39u;
    case SIM_KEY_V:            return 0x3Au;
    case SIM_KEY_B:            return 0x3Bu;
    case SIM_KEY_N:            return 0x3Cu;
    case SIM_KEY_M:            return 0x3Du;
    case SIM_KEY_COMMA:        return 0x3Eu;
    case SIM_KEY_PERIOD:       return 0x3Fu;
    case SIM_KEY_SLASH:        return 0x40u;
    case SIM_KEY_SHIFT_R:      return 0x42u;
    case SIM_KEY_ALT_L:
    case SIM_KEY_ALT_R:        return 0x44u;
    case SIM_KEY_SPACE:        return 0x46u;
    default:                   return 0u;
    }
}

static void xa_push_mouse(int32 dx, int32 dy, uint8 btns)
{
    /* [NETBSD-NEWS] ms_ap_intr 3-byte packet:
     *   byte 0: 0x80 | btn_bits (bit0=L, bit1=R, bit2=M) | (dx<0?0x08:0) | (dy<0?0x10:0)
     *   byte 1: dx & 0x7F
     *   byte 2: dy & 0x7F (ms_ap_intr negates Y before wsmouse_input) */
    uint8 b0 = 0x80u | (btns & 0x07u);
    if (dx < -127) dx = -127;
    if (dx >  127) dx =  127;
    if (dy < -127) dy = -127;
    if (dy >  127) dy =  127;
    if (dx < 0) b0 |= 0x08u;
    if (dy < 0) b0 |= 0x10u;
    ms_fifo_push(b0);
    ms_fifo_push((uint8)(dx & 0x7Fu));
    ms_fifo_push((uint8)(dy & 0x7Fu));
    xa_update_kbd_irq();
}

static void xa_quit_callback(void)
{
    atomic_store_explicit(&xa_close_req, 1, memory_order_release);
}

static void xa_handle_close_req(void)
{
    if (atomic_exchange_explicit(&xa_close_req, 0, memory_order_acq_rel)) {
        if (xa_vid_open) {
            vid_close();
            xa_vid_open = FALSE;
            mips_fb_hotkey_reset(&xa_fs_hotkey);
    mips_fb_paste_reset(&xa_paste_q);
            mips_fb_fs_retry_reset(&xa_fs_retry);
        }
        xa_fullscreen_wanted = FALSE;
        sim_printf("%%NEWS5000-XA: Window closed; broke to sim>\n");
        stop_cpu = 1;
        mips_idle_wake();
    }
}

static t_stat xa_save_ppm(const char *path)
{
    FILE *fp;
    uint32 y, x;
    if (!xa_vram || !path || !*path)
        return SCPE_ARG;
    fp = fopen(path, "wb");
    if (!fp)
        return SCPE_IOERR;
    fprintf(fp, "P6\n%u %u\n255\n", XA_WIDTH, XA_HEIGHT);
    for (y = 0; y < XA_HEIGHT; y++) {
        const uint8 *row = xa_vram + y * XA_STRIDE;
        for (x = 0; x < XA_WIDTH; x++) {
            uint32 rgb = xa_palette[row[x]];
            uint8 px[3] = {
                (uint8)((rgb >> 16) & 0xFFu),
                (uint8)((rgb >> 8) & 0xFFu),
                (uint8)(rgb & 0xFFu)
            };
            fwrite(px, 1, 3, fp);
        }
    }
    fclose(fp);
    return SCPE_OK;
}

static void xa_process_menu_actions(void)
{
    extern DEVICE rz_dev, hostfs_dev;
    MipsMenuAction act = MIPS_MENU_NONE;
    char path[1024];

    while (mips_macos_menu_pop(&act, path, sizeof(path))) {
        switch (act) {
        case MIPS_MENU_MOUNT_CD: {
            UNIT *u = &rz_dev.units[6];
            if (u->flags & UNIT_ATT)
                (void)rz_dev.detach(u);
            int32 saved_sw = sim_switches;
            sim_switches |= SWMASK('R');
            t_stat st = rz_dev.attach(u, path);
            sim_switches = saved_sw;
            sim_printf("%%NEWS5000-MENU: RZ6 %s (%s)\n",
                       (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case MIPS_MENU_EJECT_CD: {
            UNIT *u = &rz_dev.units[6];
            if (u->flags & UNIT_ATT) {
                (void)rz_dev.detach(u);
                sim_printf("%%NEWS5000-MENU: RZ6 ejected\n");
            }
            break;
        }
        case MIPS_MENU_SET_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT)
                (void)hostfs_dev.detach(u);
            t_stat st = hostfs_dev.attach(u, path);
            sim_printf("%%NEWS5000-MENU: HostFS %s (%s)\n",
                       (st == SCPE_OK) ? "mounted" : "mount failed", path);
            break;
        }
        case MIPS_MENU_DETACH_HOSTFS: {
            UNIT *u = &hostfs_dev.units[0];
            if (u->flags & UNIT_ATT) {
                (void)hostfs_dev.detach(u);
                sim_printf("%%NEWS5000-MENU: HostFS detached\n");
            }
            break;
        }
        case MIPS_MENU_SCREENSHOT: {
            size_t len = strlen(path);
            if (len > 4 && (strcmp(path + len - 4, ".ppm") == 0 ||
                            strcmp(path + len - 4, ".PPM") == 0)) {
                t_stat st = xa_save_ppm(path);
                sim_printf("%%NEWS5000-MENU: screenshot %s (%s)\n",
                           (st == SCPE_OK) ? "saved" : "failed", path);
            } else if (xa_vram) {
                uint32 *argb = (uint32 *)malloc((size_t)XA_WIDTH * (size_t)XA_HEIGHT * sizeof(uint32));
                if (argb) {
                    uint32 y, x;
                    for (y = 0; y < XA_HEIGHT; y++) {
                        const uint8 *row = xa_vram + y * XA_STRIDE;
                        for (x = 0; x < XA_WIDTH; x++)
                            argb[y * XA_WIDTH + x] = 0xFF000000u | xa_palette[row[x]];
                    }
                    int rc = mips_macos_save_png(path, argb, XA_WIDTH, XA_HEIGHT);
                    free(argb);
                    sim_printf("%%NEWS5000-MENU: screenshot %s (%s)\n",
                               (rc == 0) ? "saved" : "failed", path);
                }
            }
            break;
        }
        case MIPS_MENU_TOGGLE_FULLSCREEN:
            xa_fullscreen_wanted = (path[0] == '1');
            mips_fb_fs_retry_disarm(&xa_fs_retry);
            break;
        case MIPS_MENU_TOGGLE_STRETCH: {
            int want = atomic_load_explicit(&xa_stretch_wanted, memory_order_acquire) ? 0 : 1;
            (void)xa_set_stretch(&xa_unit, want, NULL, NULL);
            break;
        }
        case MIPS_MENU_PASTE:
            mips_fb_paste_from_host(&xa_paste_q);
            break;
        case MIPS_MENU_BREAK:
            stop_cpu = 1;
            break;
        default:
            break;
        }
    }
}
static void xa_paste_key(uint32 key, uint32 state)
{
    uint8 sc = sim_key_to_news(key);
    if (sc == 0u)
        return;
    if (state == SIM_KEYPRESS_DOWN)
        kb_fifo_push(sc);
    else if (state == SIM_KEYPRESS_UP)
        kb_fifo_push((uint8)(sc | 0x80u));
}
#endif /* USE_SIM_VIDEO */

static t_stat xa_svc(UNIT *uptr)
{
#ifdef USE_SIM_VIDEO
    xa_handle_close_req();
    if (!(xa_dev.flags & DEV_DIS) && xa_window_en && !stop_cpu) {
        if (!xa_vid_open) {
            int flags = SIM_VID_RESIZABLE | SIM_VID_INPUTCAPTURED |
                        (atomic_load_explicit(&xa_stretch_wanted, memory_order_acquire) ? SIM_VID_IGNORE_VBAR : 0);
            vid_register_quit_callback(xa_quit_callback);
            mips_vid_register_close_hook(xa_handle_close_req);
            mips_fb_set_linear_scale_hint();
            if (vid_open(&xa_dev, "simh-ng: Sony NEWS-5000 (ROM / XA)", XA_WIDTH, XA_HEIGHT, flags) == SCPE_OK) {
                static const MipsMenuConfig mcfg = {
                    "simh-news5000-screenshot.png", "RZ6", 0, 0, 0, 1, 1
                };
                xa_vid_open = TRUE;
#ifdef USE_SIM_VIDEO
                mips_splash_paint_8bit(XA_WIDTH, XA_HEIGHT, MIPS_SPLASH_ACCENT_SGI);
#endif
                xa_pal_dirty = TRUE;
                memset(xa_row_dirty, 1, sizeof(xa_row_dirty));
                xa_dirty = TRUE;
                mips_macos_menu_set_stretch(atomic_load_explicit(&xa_stretch_wanted, memory_order_acquire));
                if (xa_fullscreen_wanted) {
                    (void)vid_set_fullscreen(TRUE);
                    mips_fb_fs_retry_arm(&xa_fs_retry, TRUE);
                } else {
                    mips_fb_fs_retry_disarm(&xa_fs_retry);
                }
                mips_macos_menu_install(&mcfg);
            }
        }
        if (xa_vid_open) {
            SIM_KEY_EVENT kev;
            SIM_MOUSE_EVENT mev;
            xa_process_menu_actions();
            mips_fb_fs_retry_tick(&xa_fs_retry, xa_vid_open, &xa_fullscreen_wanted);
            while (vid_poll_kb(&kev) == SCPE_OK) {
                uint8 sc;
                if (mips_fb_hotkey_check_ex(&xa_fs_hotkey, &kev, &xa_fullscreen_wanted, &xa_fs_retry))
                    continue;
                if (mips_fb_hotkey_check_paste(&xa_fs_hotkey, &kev, &xa_paste_q, xa_paste_key))
                    continue;
                sc = sim_key_to_news(kev.key);
                if (sc != 0u) {
                    if (kev.state == SIM_KEYPRESS_DOWN)
                        kb_fifo_push(sc);
                    else if (kev.state == SIM_KEYPRESS_UP)
                        kb_fifo_push((uint8)(sc | 0x80u));
                }
            }
            mips_fb_paste_tick(&xa_paste_q, xa_paste_key);
            while (vid_poll_mouse(&mev) == SCPE_OK) {
                uint8 nb = 0;
                int32 dx = 0, dy = 0;
                if (mev.b1_state) nb |= 0x01u; /* left */
                if (mev.b3_state) nb |= 0x02u; /* right -> wsmouse 0x04 */
                if (mev.b2_state) nb |= 0x04u; /* middle -> wsmouse 0x02 */
                if (mev.x_rel != 0 || mev.y_rel != 0) {
                    dx = mev.x_rel;
                    dy = mev.y_rel;
                } else if (ms_have_pos) {
                    dx = mev.x_pos - ms_last_x;
                    dy = mev.y_pos - ms_last_y;
                }
                ms_last_x = mev.x_pos;
                ms_last_y = mev.y_pos;
                ms_have_pos = TRUE;
                if (dx != 0 || dy != 0 || nb != ms_btns) {
                    ms_btns = nb;
                    xa_push_mouse(dx, dy, nb);
                }
            }
            if (xa_dirty && xa_vram && xa_scan) {
                uint32 y, span = 0;
                t_bool any = FALSE;
                if (xa_pal_dirty) {
                    uint32 i;
                    for (i = 0; i < 256u; i++) {
                        uint32 rgb = xa_palette[i];
                        xa_mapped_pal[i] = vid_map_rgb((uint8)(rgb >> 16), (uint8)(rgb >> 8), (uint8)rgb);
                    }
                    memset(xa_row_dirty, 1, sizeof(xa_row_dirty));
                    xa_pal_dirty = FALSE;
                }
                for (y = 0; y < XA_HEIGHT; y++) {
                    if (xa_row_dirty[y]) {
                        const uint8 *src = xa_vram + y * XA_STRIDE;
                        uint32 *dst = xa_scan + y * XA_WIDTH;
                        uint32 x;
                        for (x = 0; x < XA_WIDTH; x++)
                            dst[x] = xa_mapped_pal[src[x]];
                        xa_row_dirty[y] = FALSE;
                        span++;
                        any = TRUE;
                    } else if (span > 0u) {
                        vid_draw(0, (int32)(y - span), XA_WIDTH, (int32)span,
                                 xa_scan + (y - span) * XA_WIDTH);
                        span = 0u;
                    }
                }
                if (span > 0u)
                    vid_draw(0, (int32)(XA_HEIGHT - span), XA_WIDTH, (int32)span,
                             xa_scan + (XA_HEIGHT - span) * XA_WIDTH);
                if (any)
                    vid_refresh();
                xa_dirty = FALSE;
            }
        }
    } else if (xa_vid_open) {
        vid_close();
        xa_vid_open = FALSE;
        mips_fb_hotkey_reset(&xa_fs_hotkey);
    mips_fb_paste_reset(&xa_paste_q);
        mips_fb_fs_retry_reset(&xa_fs_retry);
    }
#endif
    if (!(xa_dev.flags & DEV_DIS) && xa_window_en) {
#ifdef USE_SIM_VIDEO
        t_bool v_open = xa_vid_open;
        t_bool active_now = (v_open && xa_dirty);
        if (xa_fs_retry.retry_stage != 0u || xa_fs_retry.debounce_pending != 0u ||
            xa_paste_q.head < xa_paste_q.len)
            active_now = TRUE;
#else
        t_bool v_open = FALSE;
        t_bool active_now = FALSE;
#endif
        sim_activate_after(uptr, mips_fb_sleep_next_us(&xa_sleep, "XAFB", v_open, active_now));
    }
    return SCPE_OK;
}

static t_stat xa_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
#ifdef USE_SIM_VIDEO
    mips_fb_hotkey_reset(&xa_fs_hotkey);
    mips_fb_paste_reset(&xa_paste_q);
    mips_fb_fs_retry_reset(&xa_fs_retry);
#endif
    xa_ensure_vram();
#ifdef USE_SIM_VIDEO
    if (!xa_scan)
        xa_scan = (uint32 *)calloc((size_t)XA_WIDTH * (size_t)XA_HEIGHT, sizeof(uint32));
#endif
    for (i = 0; i < 256u; i++)
        xa_palette[i] = (i << 16) | (i << 8) | i;
    xa_pal_idx = 0;
    xa_pal_sub = 0;
    xa_ctl_reg = 0;
    kb_head = kb_tail = 0;
    kb_ien = 0;
    ms_head = ms_tail = 0;
    ms_ien = 0;
    ms_btns = 0;
    ms_have_pos = FALSE;
    xa_pal_dirty = TRUE;
    memset(xa_row_dirty, 1, sizeof(xa_row_dirty));
    xa_dirty = TRUE;
    if (!(xa_dev.flags & DEV_DIS) && xa_window_en)
        sim_activate_after(&xa_unit, XA_VBLANK_US);
    return SCPE_OK;
}

static t_stat xa_set_window(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    xa_window_en = (val != 0);
    if (xa_window_en && !(xa_dev.flags & DEV_DIS))
        sim_activate_after(&xa_unit, XA_VBLANK_US);
    return SCPE_OK;
}

static t_stat xa_show_window(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s", xa_window_en ? "WINDOW" : "NOWINDOW");
    return SCPE_OK;
}

static t_stat xa_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    xa_fullscreen_wanted = (val != 0);
#ifdef USE_SIM_VIDEO
    if (!xa_fullscreen_wanted)
        mips_fb_fs_retry_disarm(&xa_fs_retry);
    if (xa_vid_open)
        (void)vid_set_fullscreen(xa_fullscreen_wanted);
#endif
    return SCPE_OK;
}

static t_stat xa_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    t_bool active = xa_fullscreen_wanted;
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    if (xa_vid_open)
        active = vid_is_fullscreen();
#endif
    fprintf(st, "fullscreen=%s", active ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat xa_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    int want = (val != 0) ? 1 : 0;
    int prev = atomic_exchange_explicit(&xa_stretch_wanted, want, memory_order_acq_rel);
    (void)uptr; (void)cptr; (void)desc;
    mips_macos_menu_set_stretch(want);
#ifdef USE_SIM_VIDEO
    if (prev != want && xa_vid_open) {
        int flags = SIM_VID_RESIZABLE | SIM_VID_INPUTCAPTURED |
                    (want ? SIM_VID_IGNORE_VBAR : 0);
        mips_fb_fs_preserve_before_close(&xa_fs_retry, &xa_fullscreen_wanted);
        vid_close();
        xa_vid_open = FALSE;
        mips_fb_hotkey_reset(&xa_fs_hotkey);
    mips_fb_paste_reset(&xa_paste_q);
        vid_register_quit_callback(xa_quit_callback);
        mips_vid_register_close_hook(xa_handle_close_req);
        mips_fb_set_linear_scale_hint();
        if (vid_open(&xa_dev, "simh-ng: Sony NEWS-5000 (ROM / XA)", XA_WIDTH, XA_HEIGHT, flags) == SCPE_OK) {
            xa_vid_open = TRUE;
            xa_pal_dirty = TRUE;
            memset(xa_row_dirty, 1, sizeof(xa_row_dirty));
            xa_dirty = TRUE;
            if (xa_fullscreen_wanted) {
                (void)vid_set_fullscreen(TRUE);
                mips_fb_fs_retry_arm(&xa_fs_retry, TRUE);
            } else {
                mips_fb_fs_retry_disarm(&xa_fs_retry);
            }
        }
    }
#else
    (void)prev;
#endif
    return SCPE_OK;
}

static t_stat xa_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "stretch=%s",
            atomic_load_explicit(&xa_stretch_wanted, memory_order_acquire) ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat xa_set_console(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    xa_console_en = (val != 0);
    return SCPE_OK;
}

static t_stat xa_show_console(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s", xa_console_en ? "CONSOLE" : "NOCONSOLE");
    return SCPE_OK;
}

static t_stat xa_set_screenshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)desc;
#ifdef USE_SIM_VIDEO
    return xa_save_ppm(cptr);
#else
    (void)cptr;
    return SCPE_NOFNC;
#endif
}
