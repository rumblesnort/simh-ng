/* ultra5_m64.c: ATI Mach64 / 3D Rage II+ (SUNW,m64B) PCI Framebuffer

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
     [MACH64] ATI Technologies, 3D Rage II+ / Mach64 Register Reference Guide
*/

#include "ultra5_defs.h"
#include "ultra5_logo.h"
#include "ultra5_font5x7.h"
#include "sparc_machines.h"
#include "sparc_hostfs.h"
#include "sparc_clip.h"
#include "sparc_macos_menu.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#ifdef HAVE_LIBSDL
#include <SDL.h>
#endif
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define M64_DEFAULT_W       1152u
#define M64_DEFAULT_H       900u
#define M64_MAX_W           1600u
#define M64_MAX_H           1200u
#define M64_VRAM_SIZE       (4u * 1024u * 1024u)
#define M64_REFRESH_TICKS       50000u   /* Legacy fixed 20 Hz (SIMH_PERIPH_SLEEP=0) */
#define M64_ACTIVE_US           16667u   /* 60 Hz active cadence */
#define M64_IDLE_GUI_US         50000u   /* 20 Hz idle GUI cadence */
#define M64_IDLE_HEADLESS_US    200000u  /* 5 Hz idle headless cadence */
#define M64_IDLE_HOLD_MS        1500u    /* hold 60 Hz for 1.5 s after activity */

enum {
    M64_SLEEP_ACTIVE = 0,
    M64_SLEEP_IDLE_GUI = 1,
    M64_SLEEP_IDLE_HEADLESS = 2
};

/* [MACH64] CRTC_INT_CNTL (0x018) interrupt enable, read-only status, and W1C bits */
#define M64_CRTC_VBLANK         0x00000001u
#define M64_CRTC_VBLANK_INT_EN  0x00000002u
#define M64_CRTC_VBLANK_INT     0x00000004u
#define M64_CRTC_VLINE_INT      0x00000008u
#define M64_CRTC_VLINE_INT_EN   0x00000010u
#define M64_CRTC_INT_W1C        (M64_CRTC_VBLANK_INT | M64_CRTC_VLINE_INT)

#define M64_RESIZE_DEBOUNCE_MS  350u
#define M64_FS_RETRY1_MS        500u
#define M64_FS_RETRY2_MS        1000u
#define M64_PASTE_BUF_SIZE      4096u

static struct {
    uint8  *vram;
    uint32 *fb_rgb;
    uint8   palette[256][3];
    uint32  regs[256];
    uint32  aux[256];
    uint8   pll[64];

    uint8   dac_w_idx;
    uint8   dac_r_idx;
    uint8   dac_mask;
    uint8   dac_comp;

    /* [MACH64] Active HOST_DATA0..15 expansion/blit state */
    t_bool  hb_active;
    t_bool  hb_mono;
    int32   hb_dx;
    int32   hb_dy;
    int32   hb_w;
    int32   hb_h;
    int32   hb_x;
    int32   hb_y;
    uint32  hb_pitch;
    uint32  hb_base;
    uint8   hb_fg;
    uint8   hb_bg;
    uint8   hb_fg_mix;
    uint8   hb_bg_mix;

    uint32  width;
    uint32  height;
    uint32  pitch;
    uint32  base_off;
    uint32  vblank_phase;
    t_bool  dirty;
    t_bool  geom_dirty;
    t_bool  geom_debounce_active;
    uint32  geom_debounce_since_ms;
    uint32  geom_debounce_w;
    uint32  geom_debounce_h;
    t_bool  window_en;
    t_bool  fullscreen_wanted;
    t_bool  stretch_wanted;
    t_bool  stretch_reopen_req;
    uint32  fs_retry_base_ms;
    uint32  fs_retry_stage; /* 0=idle, 1=wait +500ms, 2=wait +1000ms */
    t_bool  vid_open;
    t_bool  screen_cons;
    t_bool  splash_active;
    t_bool  kbd_shift;
    t_bool  kbd_shift_l;
    t_bool  kbd_shift_r;
    t_bool  kbd_ctrl;
    t_bool  kbd_ctrl_l;
    t_bool  kbd_ctrl_r;
    t_bool  kbd_alt_l;
    t_bool  kbd_alt_r;
    t_bool  fs_hotkey_swallow_f_up;
    t_bool  paste_hotkey_swallow_v_up;
    t_bool  paste_req;
    uint8   paste_buf[M64_PASTE_BUF_SIZE];
    uint32  paste_head;
    uint32  paste_tail;
    int32   mse_last_x;
    int32   mse_last_y;
    t_bool  mse_have_pos;
    uint8   mse_buttons;
    uint32  last_active_ms;
    uint32  cur_interval_us;
    uint8   sleep_state;
} m64;

static const char *m64_sleep_state_name(uint8 st)
{
    switch (st) {
    case M64_SLEEP_ACTIVE:        return "active";
    case M64_SLEEP_IDLE_GUI:      return "idle-gui";
    case M64_SLEEP_IDLE_HEADLESS: return "idle-headless";
    default:                      return "unknown";
    }
}

extern UNIT m64_unit;

void ultra5_m64_wake(void)
{
    m64.last_active_ms = sim_os_msec();
    if (!ultra5_periph_sleep_enabled())
        return;
    if (!m64.vid_open && !ultra5_cs4231_is_active() &&
        !(m64.regs[0x018u >> 2] & (M64_CRTC_VBLANK_INT_EN | M64_CRTC_VLINE_INT_EN)) &&
        m64.paste_head == m64.paste_tail)
        return;
    if (m64.cur_interval_us > M64_ACTIVE_US) {
        uint8 prev = m64.sleep_state;
        m64.sleep_state = M64_SLEEP_ACTIVE;
        m64.cur_interval_us = M64_ACTIVE_US;
        if (ultra5_sleep_trace_enabled() && prev != M64_SLEEP_ACTIVE)
            fprintf(stderr, "[SLEEP] M64 %s -> active (%uus)\n",
                    m64_sleep_state_name(prev), M64_ACTIVE_US);
        sim_activate_after_abs(&m64_unit, M64_ACTIVE_US);
    }
}

static t_stat m64_svc(UNIT *uptr);
static t_stat m64_reset(DEVICE *dptr);
static t_stat m64_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat m64_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat m64_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat m64_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat m64_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat m64_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat m64_set_console(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat m64_show_console(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat m64_set_snapshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc);

static const char *m64_description(DEVICE *dptr)
{
    (void)dptr;
    return "ATI Mach64 / 3D Rage II+ PCI Framebuffer (SUNW,m64B, 1152x900, 4 MB VRAM)";
}

static MTAB m64_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, "DISPLAY", "WINDOW", &m64_set_display, &m64_show_display, NULL, "Enable SDL2 display window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL,      "HEADLESS", &m64_set_display, NULL, NULL, "Disable display window (headless)" },
    { MTAB_XTD | MTAB_VDV, 1, "FULLSCREEN", "FULLSCREEN", &m64_set_fullscreen, &m64_show_fullscreen, NULL, "Enable fullscreen display (native macOS Spaces)" },
    { MTAB_XTD | MTAB_VDV, 0, NULL,         "NOFULLSCREEN", &m64_set_fullscreen, NULL, NULL, "Disable fullscreen display (windowed)" },
    { MTAB_XTD | MTAB_VDV, 1, "STRETCH", "STRETCH", &m64_set_stretch, &m64_show_stretch, NULL, "Stretch video output to fill screen (ignore aspect ratio)" },
    { MTAB_XTD | MTAB_VDV, 0, NULL,      "NOSTRETCH", &m64_set_stretch, NULL, NULL, "Preserve aspect ratio (disable stretch)" },
    { MTAB_XTD | MTAB_VDV, 1, "CONSOLE", "SCREENCONS", &m64_set_console, &m64_show_console, NULL, "Set Clean-Room Open Firmware output-device=screen" },
    { MTAB_XTD | MTAB_VDV, 0, NULL,      "SERIALCONS", &m64_set_console, NULL, NULL, "Set Clean-Room Open Firmware output-device=ttya" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, NULL, "SNAPSHOT", &m64_set_snapshot, NULL, NULL, "Write PPM framebuffer snapshot" },
    { 0 }
};

t_bool ultra5_m64_screen_console(void)
{
    const char *env = getenv("SPARC_CONSOLE");
    if (env && (strcmp(env, "screen") == 0 || strcmp(env, "SCREEN") == 0))
        return TRUE;
    return m64.screen_cons;
}

t_bool ultra5_m64_window_open(void)
{
    return m64.vid_open;
}

void ultra5_m64_get_res(uint32 *w_out, uint32 *h_out)
{
    if (w_out)
        *w_out = (m64.width >= 64u) ? m64.width : M64_DEFAULT_W;
    if (h_out)
        *h_out = (m64.height >= 64u) ? m64.height : M64_DEFAULT_H;
}

static void m64_splash_put_px(uint32 x, uint32 y, uint8 idx)
{
    if (m64.vram == NULL || x >= m64.width || y >= m64.height)
        return;
    uint32 off = m64.base_off + y * m64.pitch + x;
    if (off < M64_VRAM_SIZE)
        m64.vram[off] = idx;
}

static void m64_splash_draw_str(uint32 x0, uint32 y0, const char *s, uint8 fg, uint32 scale)
{
    uint32 cx = x0;
    const char *p;
    if (!s || !scale)
        return;
    for (p = s; *p != '\0'; p++) {
        uint8 ch = (uint8)*p;
        if (ch < 0x20u || ch > 0x7Eu) {
            cx += 6u * scale;
            continue;
        }
        const uint8_t *g = u5_font5x7[ch - 0x20u];
        uint32 col, row, sx, sy;
        for (col = 0; col < 5u; col++) {
            uint8 bits = g[col];
            for (row = 0; row < 7u; row++) {
                if (bits & (1u << row)) {
                    for (sy = 0; sy < scale; sy++) {
                        for (sx = 0; sx < scale; sx++)
                            m64_splash_put_px(cx + col * scale + sx,
                                              y0 + row * scale + sy, fg);
                    }
                }
            }
        }
        cx += 6u * scale;
    }
}

static void m64_ensure_vram(void);

static void m64_draw_boot_splash(void)
{
    uint32 i, x, y, lx = 28u, ly = 24u, line_y = 132u;
    uint32 mem_mb = (uint32)(sparc_mem_size >> 20);
    uint32 bank0 = (mem_mb + 1u) >> 1;
    uint32 bank1 = mem_mb - bank0;
    uint32 mhz = (uint32)(SPARC_MACH_CLOCK_HZ / 1000000u);
    uint32 hostid = ultra5_get_hostid();
    uint32 mbus = 1u, mdev = 4u;
    uint8 mac[6];
    char buf[160];

    m64_ensure_vram();
    if (m64.vram == NULL)
        return;
    memset(m64.vram, 0, M64_VRAM_SIZE);

    /* [STYLE_GUIDE] §1.2 / §2.0 / Fig. 1: Black text on Paper White (#FFFFFF) + Sun Violet (#534292) */
    memset(m64.palette, 0, sizeof(m64.palette));
    m64.palette[0][0] = 0xFFu; m64.palette[0][1] = 0xFFu; m64.palette[0][2] = 0xFFu; /* #FFFFFF Paper White */
    m64.palette[1][0] = 0x00u; m64.palette[1][1] = 0x00u; m64.palette[1][2] = 0x00u; /* #000000 Black fg */
    m64.palette[2][0] = 0x47u; m64.palette[2][1] = 0x55u; m64.palette[2][2] = 0x69u; /* #475569 Slate muted */
    m64.palette[3][0] = 0x53u; m64.palette[3][1] = 0x42u; m64.palette[3][2] = 0x92u; /* #534292 Sun Violet */
    m64.palette[4][0] = 0x53u; m64.palette[4][1] = 0x42u; m64.palette[4][2] = 0x92u; /* #534292 Sun Violet accent */
    for (i = 0; i < U5_LOGO_PAL_COUNT; i++) {
        uint32 slot = U5_LOGO_PAL_BASE + i;
        if (slot < 256u) {
            m64.palette[slot][0] = u5_logo_pal[i][0];
            m64.palette[slot][1] = u5_logo_pal[i][1];
            m64.palette[slot][2] = u5_logo_pal[i][2];
        }
    }

    /* Draw official downscaled simh-ng 8-bit emblem top-left (composited on #FFFFFF) */
    for (y = 0; y < U5_LOGO_H; y++) {
        for (x = 0; x < U5_LOGO_W; x++) {
            uint8 px = u5_logo_px[y * U5_LOGO_W + x];
            if (px != 0u)
                m64_splash_put_px(lx + x, ly + y, px);
        }
    }

    ultra5_get_nvram_mac(mac);

    snprintf(buf, sizeof(buf), "simh-ng %s Clean-Room Open Firmware", SPARC_MACH_BANNER);
    m64_splash_draw_str(124u, 32u, buf, 1u, 2u);
    snprintf(buf, sizeof(buf), "Clean-Room Open Firmware 3.x (OBP-compatible) -- %u MHz, %u MB RAM",
             mhz, mem_mb);
    m64_splash_draw_str(124u, 54u, buf, 3u, 2u);
    snprintf(buf, sizeof(buf), "Ethernet %x:%x:%x:%x:%x:%x  |  Host ID: %08x  |  BSD-3-Clause",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], hostid);
    m64_splash_draw_str(124u, 76u, buf, 2u, 2u);

    /* Sun Violet accent divider rule */
    for (x = 28u; x + 28u < m64.width; x++) {
        m64_splash_put_px(x, 114u, 3u);
        m64_splash_put_px(x, 115u, 3u);
    }

    /* Mirrored dynamic hardware probe readout */
    m64_splash_draw_str(28u, line_y, "simh-ng Clean-Room Open Firmware V1.0 (Sun Ultra 5 / sun4u)", 1u, 2u);
    line_y += 20u;
    m64_splash_draw_str(28u, line_y, "(C) 2026 rumblesnort (github.com/rumblesnort/simh-ng) | SPDX-License-Identifier: BSD-3-Clause", 2u, 2u);
    line_y += 28u;

    m64_splash_draw_str(28u, line_y, "Probing memory...", 3u, 2u);
    line_y += 20u;
    snprintf(buf, sizeof(buf), "  Bank 0: %u MB (DIMM 0/1)  OK", bank0);
    m64_splash_draw_str(28u, line_y, buf, 1u, 2u);
    line_y += 20u;
    if (bank1 > 0u) {
        snprintf(buf, sizeof(buf), "  Bank 1: %u MB (DIMM 2/3)  OK", bank1);
        m64_splash_draw_str(28u, line_y, buf, 1u, 2u);
        line_y += 20u;
    }
    line_y += 10u;

    m64_splash_draw_str(28u, line_y, "Probing /pci@1f,0 (Sabre / Simba PCI Host Bridge)...", 3u, 2u);
    line_y += 20u;
    m64_splash_draw_str(28u, line_y, "  /pci@1f,0/pci@1,1/ebus@1      Cheerio EBus / se / su / fdthree / SUNW,CS4231", 1u, 2u);
    line_y += 20u;
    m64_splash_draw_str(28u, line_y, "  /pci@1f,0/pci@1,1/network@1,1 hme0 (Happy Meal 10/100 Ethernet)", 1u, 2u);
    line_y += 20u;
    m64_splash_draw_str(28u, line_y, "  /pci@1f,0/pci@1,1/ide@3       CMD646 PCI-EIDE Controller", 1u, 2u);
    line_y += 20u;
    for (i = 0; i < 4u; i++) {
        t_bool pres = FALSE, atapi = FALSE;
        uint32 sects = 0u;
        char model[48];
        model[0] = '\0';
        ultra5_prom_get_ide_info((int)i, &pres, &atapi, &sects, model, (uint32)sizeof(model));
        if (!pres)
            continue;
        if (atapi) {
            snprintf(buf, sizeof(buf), "    /cdrom@%u,0  %s  CD-ROM",
                     i, model[0] ? model : "ATAPI CD-ROM");
        } else if (sects >= 2097152u) {
            uint32 tenths = (uint32)(((uint64_t)sects * 10u) >> 21);
            snprintf(buf, sizeof(buf), "    /disk@%u,0   %s  %u.%u GB",
                     i, model[0] ? model : "ATA DISK", tenths / 10u, tenths % 10u);
        } else {
            uint32 mb = sects >> 11;
            snprintf(buf, sizeof(buf), "    /disk@%u,0   %s  %u MB",
                     i, model[0] ? model : "ATA DISK", mb ? mb : 1u);
        }
        m64_splash_draw_str(28u, line_y, buf, 1u, 2u);
        line_y += 20u;
    }
    snprintf(buf, sizeof(buf), "  /pci@1f,0/pci@1,1/SUNW,m64B@2 ATI Rage II+ / Mach64 (%ux%u)", m64.width, m64.height);
    m64_splash_draw_str(28u, line_y, buf, 1u, 2u);
    line_y += 20u;
    if (ultra5_mser_is_enabled()) {
        ultra5_mser_get_slot(&mbus, &mdev);
        snprintf(buf, sizeof(buf), "  /pci@1f,0/pci@1,%u/serial@%x    pci1415,9501 (OX16PCI954 Quad 16550A)",
                 (mbus == 2u) ? 0u : 1u, mdev);
        m64_splash_draw_str(28u, line_y, buf, 1u, 2u);
        line_y += 20u;
    }
    line_y += 10u;

    snprintf(buf, sizeof(buf), "Console: %s",
             ultra5_m64_screen_console() ? "/pci@1f,0/pci@1,1/SUNW,m64B@2" : "ttya (9600,8,n,1)");
    m64_splash_draw_str(28u, line_y, buf, 2u, 2u);
    line_y += 22u;
    snprintf(buf, sizeof(buf), "Open Firmware Environment: auto-boot?=false  output-device=%s",
             ultra5_m64_screen_console() ? "screen" : "ttya");
    m64_splash_draw_str(28u, line_y, buf, 2u, 2u);
    line_y += 26u;
    m64_splash_draw_str(28u, line_y, "ok ", 1u, 2u);
    /* Solid black block cursor right after "ok " (STYLE_GUIDE §2.1 / Figure 1) */
    for (y = 0; y < 14u; y++) {
        for (x = 0; x < 10u; x++)
            m64_splash_put_px(28u + 3u * 12u + x, line_y + y, 1u);
    }
    m64.dirty = TRUE;
}

void ultra5_m64_refresh_splash(void)
{
    if (m64.splash_active)
        m64_draw_boot_splash();
}

UNIT m64_unit = { UDATA(&m64_svc, UNIT_IDLE, 0), M64_REFRESH_TICKS };
DEVICE m64_dev = {
    "M64", &m64_unit, NULL, m64_mod,
    1, 16, 24, 4, 16, 32,
    NULL, NULL, &m64_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &m64_description
};

static uint32 m64_bswap32(uint32 v)
{
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
           ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
}

static uint16 m64_bswap16(uint16 v)
{
    return (uint16)(((v & 0xFFu) << 8) | ((v >> 8) & 0xFFu));
}

static void m64_ensure_vram(void)
{
    if (m64.vram == NULL)
        m64.vram = (uint8 *)calloc(M64_VRAM_SIZE, 1u);
    if (m64.fb_rgb == NULL)
        m64.fb_rgb = (uint32 *)calloc((size_t)M64_MAX_W * M64_MAX_H, sizeof(uint32));
}

static void m64_update_crtc_geom(void)
{
    uint32 h_disp = ((m64.regs[0x000u >> 2] >> 16) & 0xFFu);
    uint32 v_disp = ((m64.regs[0x008u >> 2] >> 16) & 0x7FFu);
    uint32 off_pitch = m64.regs[0x014u >> 2];
    uint32 nw = (h_disp + 1u) * 8u;
    uint32 nh = v_disp + 1u;
    uint32 npitch = ((off_pitch >> 22) & 0x3FFu) * 8u;
    uint32 nbase = (off_pitch & 0xFFFFFu) * 8u;

    if (nw >= 64u && nw <= M64_MAX_W && nh >= 64u && nh <= M64_MAX_H) {
        if (nw != m64.width || nh != m64.height) {
            m64.width = nw;
            m64.height = nh;
            m64.geom_dirty = TRUE;
        }
    }
    if (npitch >= m64.width && npitch <= M64_MAX_W * 4u)
        m64.pitch = npitch;
    else
        m64.pitch = m64.width;
    m64.base_off = (nbase < M64_VRAM_SIZE) ? nbase : 0u;
    m64.dirty = TRUE;
}

static t_bool m64_scissor_ok(int32 px, int32 py)
{
    uint32 lr = m64.regs[0x2A8u >> 2]; /* [MACH64] SC_LEFT_RIGHT: [12:0]=left, [28:16]=right */
    uint32 tb = m64.regs[0x2B4u >> 2]; /* [MACH64] SC_TOP_BOTTOM: [13:0]=top, [29:16]=bottom */
    int32 sc_l = (int32)(lr & 0x1FFFu);
    int32 sc_r = (int32)((lr >> 16) & 0x1FFFu);
    int32 sc_t = (int32)(tb & 0x3FFFu);
    int32 sc_b = (int32)((tb >> 16) & 0x3FFFu);
    if (px < 0 || py < 0)
        return FALSE;
    return (px >= sc_l && px <= sc_r && py >= sc_t && py <= sc_b) ? TRUE : FALSE;
}

static void m64_host_data_write(uint32 val)
{
    uint32 b;
    if (!m64.hb_active || m64.vram == NULL || m64.hb_pitch == 0u)
        return;
    if (m64.hb_mono) {
        for (b = 0; b < 4u && m64.hb_y < m64.hb_h; b++) {
            uint8 byte = (uint8)((val >> (b * 8u)) & 0xFFu);
            int32 bit;
            for (bit = 7; bit >= 0; bit--) {
                uint8 on = (uint8)((byte >> bit) & 1u);
                uint8 mix = on ? m64.hb_fg_mix : m64.hb_bg_mix;
                uint8 clr = on ? m64.hb_fg : m64.hb_bg;
                int32 px = m64.hb_dx + m64.hb_x;
                int32 py = m64.hb_dy + m64.hb_y;
                if (mix != 0x03u && m64_scissor_ok(px, py)) { /* 0x03 = LEAVE_ALONE */
                    uint32 idx = m64.hb_base + (uint32)py * m64.hb_pitch + (uint32)px;
                    if (idx < M64_VRAM_SIZE)
                        m64.vram[idx] = clr;
                }
                m64.hb_x++;
                if (m64.hb_x >= m64.hb_w) {
                    m64.hb_x = 0;
                    m64.hb_y++;
                    break;
                }
            }
        }
    } else {
        /* [MACH64] 8bpp color HOST_DATA blit (frgd_src = 2) */
        for (b = 0; b < 4u && m64.hb_y < m64.hb_h; b++) {
            uint8 clr = (uint8)((val >> (b * 8u)) & 0xFFu);
            int32 px = m64.hb_dx + m64.hb_x;
            int32 py = m64.hb_dy + m64.hb_y;
            if (m64.hb_fg_mix != 0x03u && m64_scissor_ok(px, py)) {
                uint32 idx = m64.hb_base + (uint32)py * m64.hb_pitch + (uint32)px;
                if (idx < M64_VRAM_SIZE)
                    m64.vram[idx] = clr;
            }
            m64.hb_x++;
            if (m64.hb_x >= m64.hb_w) {
                m64.hb_x = 0;
                m64.hb_y++;
            }
        }
    }
    if (m64.hb_y >= m64.hb_h)
        m64.hb_active = FALSE;
    m64.dirty = TRUE;
    ultra5_m64_wake();
}

static void m64_gui_exec(void)
{
    uint32 dst_off_pitch = m64.regs[0x100u >> 2];
    uint32 dst_yx = m64.regs[0x10Cu >> 2];
    uint32 dst_hw = m64.regs[0x118u >> 2];
    uint32 src_off_pitch = m64.regs[0x180u >> 2];
    uint32 src_yx = m64.regs[0x18Cu >> 2];
    uint32 dst_cntl = m64.regs[0x130u >> 2];
    uint32 dp_bkgd = m64.regs[0x2C0u >> 2];
    uint32 dp_frgd = m64.regs[0x2C4u >> 2];
    uint32 dp_mix = m64.regs[0x2D4u >> 2];
    uint32 dp_src = m64.regs[0x2D8u >> 2]; /* [MACH64] DP_SRC is 0x2D8, not 0x2CC */
    uint32 pitch = ((dst_off_pitch >> 22) & 0x3FFu) * 8u;
    uint32 base_off = (dst_off_pitch & 0xFFFFFu) * 8u;
    uint32 spitch = ((src_off_pitch >> 22) & 0x3FFu) * 8u;
    uint32 sbase_off = (src_off_pitch & 0xFFFFFu) * 8u;
    int32 dx = (int32)(int16)(dst_yx >> 16);
    int32 dy = (int32)(int16)(dst_yx & 0xFFFFu);
    int32 w = (int32)(dst_hw >> 16);
    int32 h = (int32)(dst_hw & 0xFFFFu);
    int32 sx = (int32)(int16)(src_yx >> 16);
    int32 sy = (int32)(int16)(src_yx & 0xFFFFu);
    uint32 mono_src = (dp_src >> 16) & 0x7u;
    uint32 frgd_src = (dp_src >> 8) & 0x7u;
    uint32 lr = m64.regs[0x2A8u >> 2];
    uint32 tb = m64.regs[0x2B4u >> 2];
    int32 sc_l = (int32)(lr & 0x1FFFu);
    int32 sc_r = (int32)((lr >> 16) & 0x1FFFu);
    int32 sc_t = (int32)(tb & 0x3FFFu);
    int32 sc_b = (int32)((tb >> 16) & 0x3FFFu);
    int32 y, x;

    m64_ensure_vram();
    if (m64.vram == NULL || pitch == 0u || w <= 0 || h <= 0)
        return;
    if (spitch == 0u)
        spitch = pitch;

    if (mono_src == 2u || frgd_src == 2u) {
        /* [MACH64] MONO_SRC_HOST or FRGD_SRC_HOST: arm HOST_DATA0..15 transfer */
        m64.hb_active = TRUE;
        m64.hb_mono = (mono_src == 2u) ? TRUE : FALSE;
        m64.hb_dx = dx;
        m64.hb_dy = dy;
        m64.hb_w = w;
        m64.hb_h = h;
        m64.hb_x = 0;
        m64.hb_y = 0;
        m64.hb_pitch = pitch;
        m64.hb_base = base_off;
        m64.hb_fg = (uint8)(dp_frgd & 0xFFu);
        m64.hb_bg = (uint8)(dp_bkgd & 0xFFu);
        m64.hb_fg_mix = (uint8)((dp_mix >> 16) & 0x1Fu);
        m64.hb_bg_mix = (uint8)(dp_mix & 0x1Fu);
        return;
    }

    if (frgd_src == 1u) {
        /* Solid fill using DP_FRGD_CLR, clamped to active scissor rectangle */
        uint8 c = (uint8)(dp_frgd & 0xFFu);
        int32 x0 = (dx > sc_l) ? dx : sc_l;
        int32 x1 = (dx + w - 1 < sc_r) ? (dx + w - 1) : sc_r;
        int32 y0 = (dy > sc_t) ? dy : sc_t;
        int32 y1 = (dy + h - 1 < sc_b) ? (dy + h - 1) : sc_b;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x0 > x1 || y0 > y1)
            return;
        for (y = y0; y <= y1; y++) {
            uint32 row = base_off + (uint32)y * pitch;
            for (x = x0; x <= x1; x++) {
                uint32 idx = row + (uint32)x;
                if (idx < M64_VRAM_SIZE)
                    m64.vram[idx] = c;
            }
        }
        m64.dirty = TRUE;
    } else if (frgd_src == 3u) {
        /* Screen-to-screen blit respecting SRC_OFF_PITCH and DST_CNTL X/Y dirs,
         * clamped to active scissor rectangle to prevent 65535x65535 stalls. */
        int32 x_dir = (dst_cntl & 0x01u) ? 1 : -1;
        int32 y_dir = (dst_cntl & 0x02u) ? 1 : -1;
        int32 y_lo = (y_dir > 0) ? (sc_t - dy) : (dy - sc_b);
        int32 y_hi = (y_dir > 0) ? (sc_b - dy) : (dy - sc_t);
        int32 x_lo = (x_dir > 0) ? (sc_l - dx) : (dx - sc_r);
        int32 x_hi = (x_dir > 0) ? (sc_r - dx) : (dx - sc_l);
        if (y_lo < 0) y_lo = 0;
        if (y_hi >= h) y_hi = h - 1;
        if (x_lo < 0) x_lo = 0;
        if (x_hi >= w) x_hi = w - 1;
        if (x_lo > x_hi || y_lo > y_hi)
            return;
        for (y = y_lo; y <= y_hi; y++) {
            int32 ry = (y_dir > 0) ? y : -y;
            int32 py = dy + ry;
            int32 qy = sy + ry;
            uint32 drow, srow;
            if (py < 0 || qy < 0) continue;
            drow = base_off + (uint32)py * pitch;
            srow = sbase_off + (uint32)qy * spitch;
            for (x = x_lo; x <= x_hi; x++) {
                int32 rx = (x_dir > 0) ? x : -x;
                int32 px = dx + rx;
                int32 qx = sx + rx;
                uint32 didx, sidx;
                if (px < 0 || qx < 0 || !m64_scissor_ok(px, py)) continue;
                didx = drow + (uint32)px;
                sidx = srow + (uint32)qx;
                if (didx < M64_VRAM_SIZE && sidx < M64_VRAM_SIZE)
                    m64.vram[didx] = m64.vram[sidx];
            }
        }
        m64.dirty = TRUE;
    }
}

static t_bool m64_trace_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SPARC_M64_TRACE");
        cached = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    return cached ? TRUE : FALSE;
}

static uint32 m64_reg_read(uint32 reg)
{
    uint32 res;
    switch (reg) {
    case 0x0018: { /* [MACH64] CRTC_INT_CNTL: cycle read-only VBLANK status bit */
        uint32 phase = m64.vblank_phase++;
        /* Stay asserted long enough for Solaris atim64_cmap_write()'s 256-entry
         * per-entry VBLANK check while still cycling 1->0 for edge-polling guests. */
        res = (m64.regs[reg >> 2] & ~M64_CRTC_VBLANK) |
              (((phase & 0x1FFu) < 0x120u) ? M64_CRTC_VBLANK : 0u);
        break;
    }
    case 0x0090: { /* CLOCK_CNTL */
        uint32 v = m64.regs[reg >> 2];
        uint32 pll_addr = (v >> 10) & 0x3Fu;
        res = (v & ~0x00FF0000u) | ((uint32)m64.pll[pll_addr] << 16);
        break;
    }
    case 0x00C0: /* DAC_REGS */
        res = ((uint32)m64.dac_r_idx << 24) | ((uint32)m64.dac_mask << 16) | (uint32)m64.dac_w_idx;
        break;
    case 0x00E0: /* CONFIG_CHIP_ID */
        res = 0x9A004754u;
        break;
    case 0x00E4: /* CONFIG_STAT0 */
        res = 0x00000004u;
        break;
    case 0x0310: /* FIFO_STAT: bitmask of occupied slots (0 = all empty) */
        res = 0x00000000u;
        break;
    case 0x0338: /* [MACH64] GUI_STAT: GUI_ACTIVE=0 (bit 0), FIFO_CNT=64 free slots (bits 22:16) */
        /* Solaris 9 ddxSUNWm64.so.1 m64PolyFillSGRAM1Rect spins in bcs,a until
         * GUI_STAT >= 0x000a0000 (10 free slots) and >= 0x00100000 (16 free slots).
         * Returning 0 (or 0x00100000 after subtracting reserved slots) deadlocks
         * Xsun behind the CDE dthello splash screen. */
        res = 0x00400000u;
        break;
    default:
        res = m64.regs[reg >> 2];
        break;
    }
    if (m64_trace_enabled())
        fprintf(stderr, "[M64] R reg=0x%03x -> 0x%08x\n", reg, res);
    return res;
}

static void m64_update_irq(void)
{
    uint32 crtc_int = m64.regs[0x018u >> 2];
    t_bool lvl = (((crtc_int & M64_CRTC_VBLANK_INT_EN) && (crtc_int & M64_CRTC_VBLANK_INT)) ||
                  ((crtc_int & M64_CRTC_VLINE_INT_EN)  && (crtc_int & M64_CRTC_VLINE_INT))) ? TRUE : FALSE;
    ultra5_set_irq(U5_INO_M64, lvl);
}

static void m64_reg_write(uint32 reg, uint32 val)
{
    if (m64_trace_enabled())
        fprintf(stderr, "[M64] W reg=0x%03x <- 0x%08x\n", reg, val);
    if (reg == 0x018u) {
        /* [MACH64] CRTC_INT_CNTL: VBLANK (bit 0) is read-only; VBLANK_INT/VLINE_INT
         * (bits 2/3) are W1C. Workaround for Solaris 9 m64.c 8.28 atim64_intr: after
         * executing atim64_cmap_write() and updating the cursor, it writes back
         * (old & ~VLINE_INT) (0x11) expecting the IRQ line to drop; without clearing
         * latched bits when none are set in val, U5_INO_M64 stays stuck in an IRQ storm. */
        uint32 cur = m64.regs[0x018u >> 2];
        uint32 status = (val & M64_CRTC_INT_W1C) ? ((cur & M64_CRTC_INT_W1C) & ~(val & M64_CRTC_INT_W1C)) : 0u;
        m64.regs[0x018u >> 2] = (val & ~(M64_CRTC_INT_W1C | M64_CRTC_VBLANK)) | status;
        m64_update_irq();
        if (val & (M64_CRTC_VBLANK_INT_EN | M64_CRTC_VLINE_INT_EN))
            ultra5_m64_wake();
        return;
    }
    m64.regs[reg >> 2] = val;
    if (reg == 0x000u || reg == 0x008u || reg == 0x014u) {
        m64.splash_active = FALSE;
        m64_update_crtc_geom();
    } else if (reg == 0x060u || reg == 0x064u || reg == 0x068u ||
               reg == 0x06Cu || reg == 0x070u || reg == 0x0D0u) {
        m64.dirty = TRUE;
        ultra5_m64_wake();
    } else if (reg == 0x0090u) {
        if (val & 0x00000200u) { /* PLL_WR_EN */
            uint32 pll_addr = (val >> 10) & 0x3Fu;
            m64.pll[pll_addr] = (uint8)((val >> 16) & 0xFFu);
        }
    } else if (reg == 0x0118u || reg == 0x0114u) {
        m64.splash_active = FALSE;
        m64_gui_exec();
    } else if (reg >= 0x0200u && reg <= 0x023Cu) {
        m64.splash_active = FALSE;
        m64_host_data_write(val);
    }
}

static uint8 m64_dac_read_byte(uint32 b_off)
{
    uint8 v = 0;
    switch (b_off & 3u) {
    case 0u: v = m64.dac_w_idx; break;
    case 1u:
        v = m64.palette[m64.dac_r_idx][m64.dac_comp++];
        if (m64.dac_comp >= 3u) {
            m64.dac_comp = 0u;
            m64.dac_r_idx++;
        }
        break;
    case 2u: v = m64.dac_mask; break;
    case 3u: v = m64.dac_r_idx; break;
    }
    if (m64_trace_enabled())
        fprintf(stderr, "[M64] R DAC+%u -> 0x%02x\n", b_off & 3u, v);
    return v;
}

static void m64_dac_write_byte(uint32 b_off, uint8 v)
{
    if (m64_trace_enabled())
        fprintf(stderr, "[M64] W DAC+%u <- 0x%02x\n", b_off & 3u, v);
    switch (b_off & 3u) {
    case 0u: m64.dac_w_idx = v; m64.dac_comp = 0u; break;
    case 1u:
        m64.splash_active = FALSE;
        m64.palette[m64.dac_w_idx][m64.dac_comp++] = v;
        if (m64.dac_comp >= 3u) {
            m64.dac_comp = 0u;
            m64.dac_w_idx++;
        }
        m64.dirty = TRUE;
        ultra5_m64_wake();
        break;
    case 2u: m64.dac_mask = v; break;
    case 3u: m64.dac_r_idx = v; m64.dac_comp = 0u; break;
    }
}

t_uint64 ultra5_m64_read(uint32 off, uint32 size)
{
    m64_ensure_vram();
    if (off < 0x400000u || (off >= 0x800000u && off < 0xC00000u)) {
        uint32 voff = off & 0x3FFFFFu;
        t_uint64 v = 0;
        uint32 i;
        if (m64.vram == NULL)
            return 0;
        for (i = 0; i < size && voff + i < M64_VRAM_SIZE; i++)
            v = (v << 8) | m64.vram[voff + i];
        return v;
    }
    if ((off >= 0x7FFC00u && off <= 0x7FFFFFu) || (off >= 0xFFFC00u && off <= 0xFFFFFFu)) {
        uint32 reg = off & 0x3FFu;
        if (size == 1u && (reg & ~3u) == 0x00C0u)
            return (t_uint64)m64_dac_read_byte(reg & 3u);
        uint32 v = m64_reg_read(reg & ~3u);
        if (size == 4u) return (t_uint64)m64_bswap32(v);
        if (size == 2u) return (t_uint64)m64_bswap16((uint16)((v >> ((reg & 2u) * 8u)) & 0xFFFFu));
        return (t_uint64)((v >> ((reg & 3u) * 8u)) & 0xFFu);
    }
    if ((off >= 0x7FF800u && off <= 0x7FFBFFu) || (off >= 0xFFF800u && off <= 0xFFFBFFu)) {
        uint32 reg = off & 0x3FFu;
        uint32 v = m64.aux[reg >> 2];
        if (m64_trace_enabled())
            fprintf(stderr, "[M64] R aux=0x%03x sz=%u -> 0x%08x\n", reg, size, v);
        if (size == 4u) return (t_uint64)m64_bswap32(v);
        if (size == 2u) return (t_uint64)m64_bswap16((uint16)((v >> ((reg & 2u) * 8u)) & 0xFFFFu));
        return (t_uint64)((v >> ((reg & 3u) * 8u)) & 0xFFu);
    }
    return 0;
}

void ultra5_m64_write(uint32 off, uint32 size, t_uint64 val)
{
    m64_ensure_vram();
    if (off < 0x400000u || (off >= 0x800000u && off < 0xC00000u)) {
        uint32 voff = off & 0x3FFFFFu;
        uint32 i;
        if (m64.vram == NULL)
            return;
        for (i = 0; i < size && voff + i < M64_VRAM_SIZE; i++)
            m64.vram[voff + i] = (uint8)(val >> ((size - 1u - i) * 8u));
        m64.splash_active = FALSE;
        m64.dirty = TRUE;
        ultra5_m64_wake();
        return;
    }
    if ((off >= 0x7FFC00u && off <= 0x7FFFFFu) || (off >= 0xFFFC00u && off <= 0xFFFFFFu)) {
        uint32 reg = off & 0x3FFu;
        if (size == 1u && (reg & ~3u) == 0x00C0u) {
            m64_dac_write_byte(reg & 3u, (uint8)val);
            return;
        }
        if (size == 8u) {
            uint32 rbase = reg & ~7u;
            m64_reg_write(rbase, m64_bswap32((uint32)(val >> 32)));
            m64_reg_write(rbase + 4u, m64_bswap32((uint32)val));
        } else if (size == 4u) {
            m64_reg_write(reg & ~3u, m64_bswap32((uint32)val));
        } else if (size == 2u) {
            uint32 rbase = reg & ~3u;
            uint32 sh = (reg & 2u) * 8u;
            uint32 cur = m64.regs[rbase >> 2] & ~(0xFFFFu << sh);
            m64_reg_write(rbase, cur | ((uint32)m64_bswap16((uint16)val) << sh));
        } else {
            uint32 rbase = reg & ~3u;
            uint32 sh = (reg & 3u) * 8u;
            uint32 cur = m64.regs[rbase >> 2] & ~(0xFFu << sh);
            m64_reg_write(rbase, cur | ((uint32)(val & 0xFFu) << sh));
        }
        return;
    }
    if ((off >= 0x7FF800u && off <= 0x7FFBFFu) || (off >= 0xFFF800u && off <= 0xFFFBFFu)) {
        uint32 reg = off & 0x3FFu;
        uint32 v = (size == 4u) ? m64_bswap32((uint32)val) : (uint32)val;
        if (m64_trace_enabled())
            fprintf(stderr, "[M64] W aux=0x%03x sz=%u <- 0x%08x\n", reg, size, v);
        m64.aux[reg >> 2] = v;
        return;
    }
    if (m64_trace_enabled())
        fprintf(stderr, "[M64] W UNHANDLED off=0x%06x sz=%u <- 0x%llx\n",
                off, size, (unsigned long long)val);
}

#ifdef USE_SIM_VIDEO
static uint8 m64_key_to_ascii(uint32 key, t_bool shift, t_bool ctrl)
{
    static const char digits_s[10] = ")!@#$%^&*(";
    if (key >= SIM_KEY_A && key <= SIM_KEY_Z) {
        uint8 base = (uint8)(key - SIM_KEY_A);
        if (ctrl) return (uint8)(1u + base);
        return (uint8)((shift ? 'A' : 'a') + base);
    }
    if (key >= SIM_KEY_0 && key <= SIM_KEY_9) {
        uint32 d = key - SIM_KEY_0;
        return (uint8)(shift ? digits_s[d] : ('0' + d));
    }
    switch (key) {
    case SIM_KEY_SPACE:         return ' ';
    case SIM_KEY_ENTER:
    case SIM_KEY_KP_ENTER:      return '\r';
    case SIM_KEY_BACKSPACE:     return '\b';
    case SIM_KEY_TAB:           return '\t';
    case SIM_KEY_ESC:           return 0x1Bu;
    case SIM_KEY_BACKQUOTE:     return shift ? '~' : '`';
    case SIM_KEY_MINUS:         return shift ? '_' : '-';
    case SIM_KEY_EQUALS:        return shift ? '+' : '=';
    case SIM_KEY_LEFT_BRACKET:  return shift ? '{' : '[';
    case SIM_KEY_RIGHT_BRACKET: return shift ? '}' : ']';
    case SIM_KEY_SEMICOLON:     return shift ? ':' : ';';
    case SIM_KEY_SINGLE_QUOTE:  return shift ? '"' : '\'';
    case SIM_KEY_BACKSLASH:
    case SIM_KEY_LEFT_BACKSLASH:return shift ? '|' : '\\';
    case SIM_KEY_COMMA:         return shift ? '<' : ',';
    case SIM_KEY_PERIOD:        return shift ? '>' : '.';
    case SIM_KEY_SLASH:         return shift ? '?' : '/';
    default:                    return 0u;
    }
}

static uint8 m64_key_to_sun(uint32 key)
{
    /* Sun Type 5 US keyboard scancodes (make code; break = make | 0x80) */
    switch (key) {
    case SIM_KEY_ESC:           return 0x1Du;
    case SIM_KEY_1:             return 0x1Eu;
    case SIM_KEY_2:             return 0x1Fu;
    case SIM_KEY_3:             return 0x20u;
    case SIM_KEY_4:             return 0x21u;
    case SIM_KEY_5:             return 0x22u;
    case SIM_KEY_6:             return 0x23u;
    case SIM_KEY_7:             return 0x24u;
    case SIM_KEY_8:             return 0x25u;
    case SIM_KEY_9:             return 0x26u;
    case SIM_KEY_0:             return 0x27u;
    case SIM_KEY_MINUS:         return 0x28u;
    case SIM_KEY_EQUALS:        return 0x29u;
    case SIM_KEY_BACKSLASH:
    case SIM_KEY_LEFT_BACKSLASH:return 0x58u;
    case SIM_KEY_BACKSPACE:     return 0x2Bu;
    case SIM_KEY_BACKQUOTE:     return 0x2Au;
    case SIM_KEY_TAB:           return 0x35u;
    case SIM_KEY_Q:             return 0x36u;
    case SIM_KEY_W:             return 0x37u;
    case SIM_KEY_E:             return 0x38u;
    case SIM_KEY_R:             return 0x39u;
    case SIM_KEY_T:             return 0x3Au;
    case SIM_KEY_Y:             return 0x3Bu;
    case SIM_KEY_U:             return 0x3Cu;
    case SIM_KEY_I:             return 0x3Du;
    case SIM_KEY_O:             return 0x3Eu;
    case SIM_KEY_P:             return 0x3Fu;
    case SIM_KEY_LEFT_BRACKET:  return 0x40u;
    case SIM_KEY_RIGHT_BRACKET: return 0x41u;
    case SIM_KEY_CTRL_L:
    case SIM_KEY_CTRL_R:        return 0x4Cu;
    case SIM_KEY_A:             return 0x4Du;
    case SIM_KEY_S:             return 0x4Eu;
    case SIM_KEY_D:             return 0x4Fu;
    case SIM_KEY_F:             return 0x50u;
    case SIM_KEY_G:             return 0x51u;
    case SIM_KEY_H:             return 0x52u;
    case SIM_KEY_J:             return 0x53u;
    case SIM_KEY_K:             return 0x54u;
    case SIM_KEY_L:             return 0x55u;
    case SIM_KEY_SEMICOLON:     return 0x56u;
    case SIM_KEY_SINGLE_QUOTE:  return 0x57u;
    case SIM_KEY_ENTER:
    case SIM_KEY_KP_ENTER:      return 0x59u;
    case SIM_KEY_SHIFT_L:       return 0x63u;
    case SIM_KEY_Z:             return 0x64u;
    case SIM_KEY_X:             return 0x65u;
    case SIM_KEY_C:             return 0x66u;
    case SIM_KEY_V:             return 0x67u;
    case SIM_KEY_B:             return 0x68u;
    case SIM_KEY_N:             return 0x69u;
    case SIM_KEY_M:             return 0x6Au;
    case SIM_KEY_COMMA:         return 0x6Bu;
    case SIM_KEY_PERIOD:        return 0x6Cu;
    case SIM_KEY_SLASH:         return 0x6Du;
    case SIM_KEY_SHIFT_R:       return 0x6Eu;
    case SIM_KEY_SPACE:         return 0x79u;
    case SIM_KEY_ALT_L:         return 0x13u;
    case SIM_KEY_ALT_R:         return 0x0Du;
    case SIM_KEY_DELETE:        return 0x42u;
    case SIM_KEY_UP:            return 0x14u;
    case SIM_KEY_DOWN:          return 0x1Bu;
    case SIM_KEY_LEFT:          return 0x18u;
    case SIM_KEY_RIGHT:         return 0x1Cu;
    default:                    return 0u;
    }
}
#endif

static volatile int m64_close_req = 0;

/* [MACH64] Composite 64x64 2-bpp hardware cursor from VRAM onto RGB framebuffer.
 * Pixel codes: 0=CUR_CLR0, 1=CUR_CLR1, 2=transparent, 3=XOR complement. */
static void m64_composite_cursor(uint32 *fb, uint32 width, uint32 height)
{
    uint32 gen = m64.regs[0x00D0u >> 2];
    uint32 cur_off, pos, off, clr0, clr1;
    int32 pos_x, pos_y, off_x, off_y, cy, cx;
    if (!(gen & 0x00000080u) || m64.vram == NULL || fb == NULL)
        return;
    cur_off = (m64.regs[0x0068u >> 2] & 0x000FFFFFu) << 3;
    if (cur_off + 1024u > M64_VRAM_SIZE)
        return;
    clr0 = (m64.regs[0x0060u >> 2] >> 8) & 0x00FFFFFFu;
    clr1 = (m64.regs[0x0064u >> 2] >> 8) & 0x00FFFFFFu;
    pos = m64.regs[0x006Cu >> 2];
    off = m64.regs[0x0070u >> 2];
    pos_x = (int32)(pos & 0x7FFu);
    pos_y = (int32)((pos >> 16) & 0x7FFu);
    off_x = (int32)(off & 0x3Fu);
    off_y = (int32)((off >> 16) & 0x3Fu);
    for (cy = off_y; cy < 64; cy++) {
        int32 sy = pos_y + (cy - off_y);
        if (sy < 0 || (uint32)sy >= height)
            continue;
        for (cx = off_x; cx < 64; cx++) {
            int32 sx = pos_x + (cx - off_x);
            uint8 byte, px;
            if (sx < 0 || (uint32)sx >= width)
                continue;
            byte = m64.vram[cur_off + (uint32)cy * 16u + (uint32)(cx >> 2)];
            px = (uint8)((byte >> ((cx & 3) * 2)) & 3u);
            if (px == 0u)
                fb[(uint32)sy * width + (uint32)sx] = clr0;
            else if (px == 1u)
                fb[(uint32)sy * width + (uint32)sx] = clr1;
            else if (px == 3u)
                fb[(uint32)sy * width + (uint32)sx] ^= 0x00FFFFFFu;
        }
    }
}

static void m64_render_fb(uint32 *nz_out)
{
    uint32 y, x, nz = 0;
    uint32 stride = (m64.pitch >= m64.width) ? m64.pitch : m64.width;
    if (m64.vram == NULL || m64.fb_rgb == NULL)
        return;
    for (y = 0; y < m64.height; y++) {
        uint32 row = m64.base_off + y * stride;
        for (x = 0; x < m64.width; x++) {
            uint32 vidx = row + x;
            uint8 idx = (vidx < M64_VRAM_SIZE) ? m64.vram[vidx] : 0u;
            if (idx != 0u)
                nz++;
            m64.fb_rgb[y * m64.width + x] =
                ((uint32)m64.palette[idx][0] << 16) |
                ((uint32)m64.palette[idx][1] << 8) |
                (uint32)m64.palette[idx][2];
        }
    }
    m64_composite_cursor(m64.fb_rgb, m64.width, m64.height);
    if (nz_out)
        *nz_out = nz;
}

static void m64_clear_kb_mods(void)
{
    m64.kbd_shift = FALSE;
    m64.kbd_shift_l = FALSE;
    m64.kbd_shift_r = FALSE;
    m64.kbd_ctrl = FALSE;
    m64.kbd_ctrl_l = FALSE;
    m64.kbd_ctrl_r = FALSE;
    m64.kbd_alt_l = FALSE;
    m64.kbd_alt_r = FALSE;
    m64.fs_hotkey_swallow_f_up = FALSE;
    m64.paste_hotkey_swallow_v_up = FALSE;
    m64.paste_head = 0u;
    m64.paste_tail = 0u;
    __atomic_store_n(&m64.paste_req, FALSE, __ATOMIC_RELEASE);
}

static t_bool m64_ascii_to_sun(uint8 ch, uint8 *code_out, t_bool *shift_out)
{
    uint8 code = 0u;
    t_bool sh = FALSE;
    if (ch >= 'a' && ch <= 'z') {
        static const uint8 lut[26] = {
            0x4Du, 0x68u, 0x66u, 0x4Fu, 0x38u, 0x50u, 0x51u, 0x52u, 0x3Du,
            0x53u, 0x54u, 0x55u, 0x6Au, 0x69u, 0x3Eu, 0x3Fu, 0x36u, 0x39u,
            0x4Eu, 0x3Au, 0x3Cu, 0x67u, 0x37u, 0x65u, 0x3Bu, 0x64u
        };
        code = lut[ch - 'a'];
    } else if (ch >= 'A' && ch <= 'Z') {
        (void)m64_ascii_to_sun((uint8)(ch + 32u), &code, &sh);
        sh = TRUE;
    } else {
        switch (ch) {
        case '1': code = 0x1Eu; break; case '!': code = 0x1Eu; sh = TRUE; break;
        case '2': code = 0x1Fu; break; case '@': code = 0x1Fu; sh = TRUE; break;
        case '3': code = 0x20u; break; case '#': code = 0x20u; sh = TRUE; break;
        case '4': code = 0x21u; break; case '$': code = 0x21u; sh = TRUE; break;
        case '5': code = 0x22u; break; case '%': code = 0x22u; sh = TRUE; break;
        case '6': code = 0x23u; break; case '^': code = 0x23u; sh = TRUE; break;
        case '7': code = 0x24u; break; case '&': code = 0x24u; sh = TRUE; break;
        case '8': code = 0x25u; break; case '*': code = 0x25u; sh = TRUE; break;
        case '9': code = 0x26u; break; case '(': code = 0x26u; sh = TRUE; break;
        case '0': code = 0x27u; break; case ')': code = 0x27u; sh = TRUE; break;
        case '-': code = 0x28u; break; case '_': code = 0x28u; sh = TRUE; break;
        case '=': code = 0x29u; break; case '+': code = 0x29u; sh = TRUE; break;
        case '`': code = 0x2Au; break; case '~': code = 0x2Au; sh = TRUE; break;
        case '[': code = 0x40u; break; case '{': code = 0x40u; sh = TRUE; break;
        case ']': code = 0x41u; break; case '}': code = 0x41u; sh = TRUE; break;
        case '\\':code = 0x58u; break; case '|': code = 0x58u; sh = TRUE; break;
        case ';': code = 0x56u; break; case ':': code = 0x56u; sh = TRUE; break;
        case '\'':code = 0x57u; break; case '"': code = 0x57u; sh = TRUE; break;
        case ',': code = 0x6Bu; break; case '<': code = 0x6Bu; sh = TRUE; break;
        case '.': code = 0x6Cu; break; case '>': code = 0x6Cu; sh = TRUE; break;
        case '/': code = 0x6Du; break; case '?': code = 0x6Du; sh = TRUE; break;
        case ' ': code = 0x79u; break;
        case '\t':code = 0x35u; break;
        case '\r':
        case '\n':code = 0x59u; break;
        default:  return FALSE;
        }
    }
    *code_out = code;
    *shift_out = sh;
    return TRUE;
}

static void m64_paste_text(const char *s)
{
    uint32 i;
    if (!s)
        return;
    for (i = 0; s[i] != '\0'; i++) {
        uint8 c = (uint8)s[i];
        uint32 next;
        if (c == '\r') {
            if (s[i + 1] == '\n')
                i++;
            c = '\r';
        } else if (c == '\n') {
            c = '\r';
        } else if (c != '\t' && (c < 0x20u || c > 0x7Eu)) {
            continue;
        }
        next = (m64.paste_head + 1u) % M64_PASTE_BUF_SIZE;
        if (next == m64.paste_tail)
            break;
        m64.paste_buf[m64.paste_head] = c;
        m64.paste_head = next;
    }
    if (m64.paste_head != m64.paste_tail)
        ultra5_m64_wake();
}

static void m64_paste_from_host(void)
{
    char *txt = sparc_clip_get_host_utf8();
    if (txt) {
        m64_paste_text(txt);
        free(txt);
    }
}

static void m64_paste_tick(void)
{
    uint8 ch, code = 0u;
    t_bool sh = FALSE;
    if (m64.paste_tail == m64.paste_head)
        return;
    ch = m64.paste_buf[m64.paste_tail];
    m64.paste_tail = (m64.paste_tail + 1u) % M64_PASTE_BUF_SIZE;
    if (!m64_ascii_to_sun(ch, &code, &sh))
        return;
    if (sh)
        ultra5_kbd_event(0x63u, TRUE);
    ultra5_kbd_event(code, TRUE);
    ultra5_kbd_event(code, FALSE);
    if (sh)
        ultra5_kbd_event(0x63u, FALSE);
}

void ultra5_m64_handle_close(void)
{
#ifdef USE_SIM_VIDEO
    if (__atomic_exchange_n(&m64_close_req, 0, __ATOMIC_ACQ_REL)) {
        if (m64.vid_open) {
            vid_close();
            m64.vid_open = FALSE;
        }
        __atomic_store_n(&m64.fullscreen_wanted, FALSE, __ATOMIC_RELEASE);
        m64.fs_retry_stage = 0u;
        m64.geom_debounce_active = FALSE;
        __atomic_store_n(&m64.stretch_reopen_req, FALSE, __ATOMIC_RELEASE);
        m64.mse_have_pos = FALSE;
        m64_clear_kb_mods();
        sim_printf("\nM64: Window closed; broke to sim>\n");
        stop_cpu = 1;
    }
#endif
}

#ifdef USE_SIM_VIDEO
#if SPARC_MACH_ID == SPARC_MACH_ID_BLADE100
#define M64_WIN_TITLE   "simh-ng: Sun Blade 100 (Open Firmware / m64B)"
#define M64_PNG_DEFAULT "blade100-screenshot.png"
#elif SPARC_MACH_ID == SPARC_MACH_ID_BLADE150
#define M64_WIN_TITLE   "simh-ng: Sun Blade 150 (Open Firmware / m64B)"
#define M64_PNG_DEFAULT "blade150-screenshot.png"
#elif SPARC_MACH_ID == SPARC_MACH_ID_E450
#define M64_WIN_TITLE   ((sparc_e450_mfg_options == 0u) ? \
                         "simh-ng: Sun Ultra 450 (PGX24 / Open Firmware)" : \
                         "simh-ng: Sun Enterprise 450 (PGX24 / Open Firmware)")
#define M64_PNG_DEFAULT "e450-screenshot.png"
#else
#define M64_WIN_TITLE   "simh-ng: Sun Ultra 5 (Open Firmware / m64B)"
#define M64_PNG_DEFAULT "ultra5-screenshot.png"
#endif

static int m64_menu_is_fullscreen(void)
{
    if (!m64.vid_open)
        return 0;
    return vid_is_fullscreen() ? 1 : 0;
}

static void m64_menu_toggle_fullscreen(void)
{
    if (!m64.vid_open)
        return;
    t_bool next = !vid_is_fullscreen();
    __atomic_store_n(&m64.fullscreen_wanted, next, __ATOMIC_RELEASE);
    m64.fs_retry_stage = 0u;
    vid_set_fullscreen(next);
}

static int m64_menu_is_stretch(void)
{
    return __atomic_load_n(&m64.stretch_wanted, __ATOMIC_ACQUIRE) ? 1 : 0;
}

static void m64_menu_toggle_stretch(void)
{
    t_bool cur = __atomic_load_n(&m64.stretch_wanted, __ATOMIC_ACQUIRE);
    __atomic_store_n(&m64.stretch_wanted, !cur, __ATOMIC_RELEASE);
    /* Defer vid_close()/vid_open() to the simulator thread in m64_svc() to
     * avoid deadlocking the macOS AppKit main thread inside vid_thread. */
    __atomic_store_n(&m64.stretch_reopen_req, TRUE, __ATOMIC_RELEASE);
}

static void m64_menu_on_paste(void)
{
    __atomic_store_n(&m64.paste_req, TRUE, __ATOMIC_RELEASE);
}

static const SparcMenuConfig m64_menu_cfg = {
    M64_PNG_DEFAULT,
    "IDE2",
    1, /* has_stop_a */
    1, /* has_ctrl_c */
    1, /* has_console_toggle */
    1, /* has_cd */
    1, /* has_hostfs */
    m64_menu_is_fullscreen,
    m64_menu_toggle_fullscreen,
    m64_menu_is_stretch,
    m64_menu_toggle_stretch,
    m64_menu_on_paste
};

static void m64_quit_callback(void)
{
    /* Never call vid_close() here: vid_thread invokes this callback on the
     * macOS main thread, so blocking on EVENT_CLOSE would deadlock. */
    __atomic_store_n(&m64_close_req, 1, __ATOMIC_RELEASE);
    stop_cpu = 1;
    sparc_vcpu_wake(&sparc_cpu);
}

static t_bool m64_open_window(void)
{
    int32 open_flags = SIM_VID_RESIZABLE | SIM_VID_INPUTCAPTURED;
#ifdef HAVE_LIBSDL
    if (getenv("SDL_RENDER_SCALE_QUALITY") == NULL)
        (void)SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
#endif
    if (__atomic_load_n(&m64.stretch_wanted, __ATOMIC_ACQUIRE))
        open_flags |= SIM_VID_IGNORE_VBAR;
    if (vid_open(&m64_dev, M64_WIN_TITLE, m64.width, m64.height, open_flags) == SCPE_OK) {
        m64.vid_open = TRUE;
        m64.mse_have_pos = FALSE;
        vid_register_quit_callback(&m64_quit_callback);
        sparc_macos_menu_install(&m64_menu_cfg);
        if (__atomic_load_n(&m64.fullscreen_wanted, __ATOMIC_ACQUIRE)) {
            vid_set_fullscreen(TRUE);
            m64.fs_retry_base_ms = sim_os_msec();
            m64.fs_retry_stage = 1u;
        } else {
            m64.fs_retry_stage = 0u;
        }
        return TRUE;
    }
    return FALSE;
}

static void m64_reopen_window(void)
{
    /* Preserve macOS green-button fullscreen across reopen when not already
     * inside a post-reopen Spaces retry window. */
    if (m64.fs_retry_stage == 0u)
        __atomic_store_n(&m64.fullscreen_wanted, vid_is_fullscreen() ? TRUE : FALSE, __ATOMIC_RELEASE);
    vid_close();
    m64.vid_open = FALSE;
    m64_open_window();
    m64.dirty = TRUE;
}

static void m64_poll_menu(void)
{
    SparcMenuAction act = SPARC_MENU_NONE;
    char path[1024];
    while (sparc_macos_menu_pop(&act, path, sizeof(path))) {
        switch (act) {
        case SPARC_MENU_SEND_STOP_A:
            /* Sun Type 5 Stop/L1 (0x01) + A (0x4D) break chord */
            ultra5_kbd_event(0x01u, TRUE);
            ultra5_kbd_event(0x4Du, TRUE);
            ultra5_kbd_event(0x4Du, FALSE);
            ultra5_kbd_event(0x01u, FALSE);
            break;
        case SPARC_MENU_SEND_CTRL_C:
            if (ultra5_m64_screen_console()) {
                ultra5_kbd_event(0x4Cu, TRUE);
                ultra5_kbd_event(0x66u, TRUE);
                ultra5_kbd_event(0x66u, FALSE);
                ultra5_kbd_event(0x4Cu, FALSE);
            } else {
                ultra5_se_inject_rx(0x03u);
            }
            break;
        case SPARC_MENU_TOGGLE_CONSOLE:
            m64.screen_cons = !m64.screen_cons;
            sim_printf("\nM64: Console toggled to %s (effective on next boot/reset)\n",
                       m64.screen_cons ? "SCREENCONS" : "SERIALCONS");
            break;
        case SPARC_MENU_MOUNT_CD: {
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
            /* [E450SM] Pure UltraSCSI: CD-ROM is GLM6 (glm1 target 6). */
            UNIT *cd = &glm_dev.units[6];
            t_stat st;
            ultra5_io_quiesce();
            if (cd->flags & UNIT_ATT)
                detach_unit(cd);
            st = glm_dev.attach ? glm_dev.attach(cd, path) : attach_unit(cd, path);
            if (st == SCPE_OK)
                sim_printf("\nM64: Mounted CD-ROM (GLM6): %s\n", path);
            else
                sim_printf("\nM64: Failed to mount CD-ROM (GLM6): %s (status %d)\n", path, st);
#else
            UNIT *cd = &ide_dev.units[2];
            t_stat st;
            ultra5_io_quiesce();
            if (cd->flags & UNIT_ATT)
                detach_unit(cd);
            st = ide_dev.attach ? ide_dev.attach(cd, path) : attach_unit(cd, path);
            if (st == SCPE_OK)
                sim_printf("\nM64: Mounted CD-ROM (IDE2): %s\n", path);
            else
                sim_printf("\nM64: Failed to mount CD-ROM (IDE2): %s (status %d)\n", path, st);
#endif
            break;
        }
        case SPARC_MENU_EJECT_CD: {
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
            UNIT *cd = &glm_dev.units[6];
            if (cd->flags & UNIT_ATT) {
                ultra5_io_quiesce();
                detach_unit(cd);
                sim_printf("\nM64: Ejected CD-ROM (GLM6)\n");
            }
#else
            UNIT *cd = &ide_dev.units[2];
            if (cd->flags & UNIT_ATT) {
                ultra5_io_quiesce();
                detach_unit(cd);
                sim_printf("\nM64: Ejected CD-ROM (IDE2)\n");
            }
#endif
            break;
        }
        case SPARC_MENU_SET_HOSTFS: {
            UNIT *hu = hostfs_dev.units;
            if (hu) {
                t_stat st;
                if ((hu->flags & UNIT_ATT) && hostfs_dev.detach)
                    hostfs_dev.detach(hu);
                st = hostfs_dev.attach ? hostfs_dev.attach(hu, path) : attach_unit(hu, path);
                if (st == SCPE_OK)
                    sim_printf("\nM64: Attached HOSTFS: %s\n", path);
                else
                    sim_printf("\nM64: Failed to attach HOSTFS: %s (status %d)\n", path, st);
            }
            break;
        }
        case SPARC_MENU_DETACH_HOSTFS: {
            UNIT *hu = hostfs_dev.units;
            if (hu && (hu->flags & UNIT_ATT)) {
                if (hostfs_dev.detach)
                    hostfs_dev.detach(hu);
                else
                    detach_unit(hu);
                sim_printf("\nM64: Detached HOSTFS\n");
            }
            break;
        }
        case SPARC_MENU_SCREENSHOT:
            m64_ensure_vram();
            if (m64.vram && m64.fb_rgb) {
                m64_render_fb(NULL);
                if (sparc_macos_save_png(path, m64.fb_rgb, m64.width, m64.height) == 0)
                    sim_printf("\nM64: Saved PNG screenshot: %s (%ux%u)\n", path, m64.width, m64.height);
                else
                    sim_printf("\nM64: Failed to save PNG screenshot: %s\n", path);
            }
            break;
        case SPARC_MENU_BREAK:
            sim_printf("\nM64: Break to sim> requested from menu\n");
            stop_cpu = 1;
            sparc_vcpu_wake(&sparc_cpu);
            break;
        default:
            break;
        }
    }
}

static void m64_poll_input(void)
{
    SIM_KEY_EVENT kev;
    SIM_MOUSE_EVENT mev;
    ultra5_m64_handle_close();
    m64_poll_menu();
    if (!m64.vid_open)
        return;
    while (vid_poll_kb(&kev) == SCPE_OK) {
        t_bool down = (kev.state == SIM_KEYPRESS_DOWN || kev.state == SIM_KEYPRESS_REPEAT);
        uint8 sun_code;
        ultra5_m64_wake();
        /* Track left/right Shift, Ctrl and Alt for hotkeys. */
        if (kev.key == SIM_KEY_SHIFT_L)
            m64.kbd_shift_l = (kev.state != SIM_KEYPRESS_UP);
        else if (kev.key == SIM_KEY_SHIFT_R)
            m64.kbd_shift_r = (kev.state != SIM_KEYPRESS_UP);
        else if (kev.key == SIM_KEY_CTRL_L)
            m64.kbd_ctrl_l = (kev.state != SIM_KEYPRESS_UP);
        else if (kev.key == SIM_KEY_CTRL_R)
            m64.kbd_ctrl_r = (kev.state != SIM_KEYPRESS_UP);
        else if (kev.key == SIM_KEY_ALT_L)
            m64.kbd_alt_l = (kev.state != SIM_KEYPRESS_UP);
        else if (kev.key == SIM_KEY_ALT_R)
            m64.kbd_alt_r = (kev.state != SIM_KEYPRESS_UP);

        if (kev.key == SIM_KEY_V) {
            if (kev.state == SIM_KEYPRESS_DOWN &&
                (m64.kbd_ctrl_l || m64.kbd_ctrl_r) &&
                (m64.kbd_shift_l || m64.kbd_shift_r)) {
                m64_paste_from_host();
                m64.paste_hotkey_swallow_v_up = TRUE;
                continue;
            }
            if (kev.state == SIM_KEYPRESS_REPEAT && m64.paste_hotkey_swallow_v_up)
                continue;
            if (kev.state == SIM_KEYPRESS_UP && m64.paste_hotkey_swallow_v_up) {
                m64.paste_hotkey_swallow_v_up = FALSE;
                continue;
            }
        }

        if (kev.key == SIM_KEY_F) {
            if (kev.state == SIM_KEYPRESS_DOWN &&
                (m64.kbd_ctrl_l || m64.kbd_ctrl_r) &&
                (m64.kbd_alt_l || m64.kbd_alt_r)) {
                t_bool next = !vid_is_fullscreen();
                __atomic_store_n(&m64.fullscreen_wanted, next, __ATOMIC_RELEASE);
                m64.fs_retry_stage = 0u;
                vid_set_fullscreen(next);
                m64.fs_hotkey_swallow_f_up = TRUE;
                continue;
            }
            if (kev.state == SIM_KEYPRESS_REPEAT && m64.fs_hotkey_swallow_f_up)
                continue;
            if (kev.state == SIM_KEYPRESS_UP && m64.fs_hotkey_swallow_f_up) {
                m64.fs_hotkey_swallow_f_up = FALSE;
                continue;
            }
        }

        sun_code = m64_key_to_sun(kev.key);
        if (sun_code != 0u)
            ultra5_kbd_event(sun_code, down);
        if (kev.key == SIM_KEY_SHIFT_L || kev.key == SIM_KEY_SHIFT_R) {
            m64.kbd_shift = (m64.kbd_shift_l || m64.kbd_shift_r);
            continue;
        }
        if (kev.key == SIM_KEY_CTRL_L || kev.key == SIM_KEY_CTRL_R) {
            m64.kbd_ctrl = (m64.kbd_ctrl_l || m64.kbd_ctrl_r);
            continue;
        }
        if (down && !ultra5_m64_screen_console()) {
            uint8 ch = m64_key_to_ascii(kev.key, m64.kbd_shift, m64.kbd_ctrl);
            if (ch != 0u)
                ultra5_se_inject_rx(ch);
        }
    }
    while (vid_poll_mouse(&mev) == SCPE_OK) {
        uint8 btns = (uint8)((mev.b1_state ? 0x04u : 0u) |
                             (mev.b2_state ? 0x02u : 0u) |
                             (mev.b3_state ? 0x01u : 0u));
        int32 dx = mev.x_rel;
        int32 dy = -mev.y_rel; /* Mouse Systems: +Y is up */
        /* With SIM_VID_INPUTCAPTURED, SDL2 delivers relative x_rel/y_rel deltas.
         * Reset mse_have_pos on capture/ungrab edges; fall back to x_pos/y_pos
         * diffs only when rel is zero and absolute coords are provided. */
        if (dx == 0 && dy == 0 && (mev.x_pos != 0 || mev.y_pos != 0)) {
            if (m64.mse_have_pos) {
                dx = mev.x_pos - m64.mse_last_x;
                dy = -(mev.y_pos - m64.mse_last_y);
            }
            m64.mse_last_x = mev.x_pos;
            m64.mse_last_y = mev.y_pos;
            m64.mse_have_pos = TRUE;
        } else {
            m64.mse_have_pos = FALSE;
        }
        if (dx != 0 || dy != 0 || btns != m64.mse_buttons) {
            m64.mse_buttons = btns;
            ultra5_m64_wake();
            ultra5_mse_event(dx, dy, btns);
        }
    }
}
#endif

static t_stat m64_svc(UNIT *uptr)
{
    uint32 crtc_int = m64.regs[0x018u >> 2];
    if (crtc_int & (M64_CRTC_VBLANK_INT_EN | M64_CRTC_VLINE_INT_EN)) {
        if (crtc_int & M64_CRTC_VBLANK_INT_EN)
            crtc_int |= M64_CRTC_VBLANK_INT;
        if (crtc_int & M64_CRTC_VLINE_INT_EN)
            crtc_int |= M64_CRTC_VLINE_INT;
        m64.regs[0x018u >> 2] = crtc_int;
        m64_update_irq();
    }
#ifdef USE_SIM_VIDEO
    {
        uint32 now = sim_os_msec();
        ultra5_m64_handle_close();
        /* Post-animation macOS Spaces fullscreen retry (+500 ms and +1000 ms). */
        if (m64.fs_retry_stage != 0u) {
            if (!__atomic_load_n(&m64.fullscreen_wanted, __ATOMIC_ACQUIRE) || !m64.vid_open) {
                m64.fs_retry_stage = 0u;
            } else {
                uint32 elapsed = (uint32)(now - m64.fs_retry_base_ms);
                if (m64.fs_retry_stage == 1u && elapsed >= M64_FS_RETRY1_MS) {
                    if (!vid_is_fullscreen())
                        vid_set_fullscreen(TRUE);
                    m64.fs_retry_stage = 2u;
                } else if (m64.fs_retry_stage == 2u && elapsed >= M64_FS_RETRY2_MS) {
                    if (!vid_is_fullscreen())
                        vid_set_fullscreen(TRUE);
                    m64.fs_retry_stage = 0u;
                }
            }
        }
        /* Deferred Stretch-to-Fill reopen requested from macOS View menu. */
        if (__atomic_exchange_n(&m64.stretch_reopen_req, FALSE, __ATOMIC_ACQ_REL) &&
            m64.window_en && m64.vid_open) {
            m64_reopen_window();
        }
        /* Debounce dynamic guest resolution switches by 350 ms so transient
         * intermediate modes do not thrash macOS Spaces. */
        if (m64.window_en && m64.geom_dirty && m64.vid_open) {
            if (!m64.geom_debounce_active ||
                m64.geom_debounce_w != m64.width ||
                m64.geom_debounce_h != m64.height) {
                m64.geom_debounce_active = TRUE;
                m64.geom_debounce_since_ms = now;
                m64.geom_debounce_w = m64.width;
                m64.geom_debounce_h = m64.height;
            } else if ((uint32)(now - m64.geom_debounce_since_ms) >= M64_RESIZE_DEBOUNCE_MS) {
                m64.geom_debounce_active = FALSE;
                m64.geom_dirty = FALSE;
                m64_reopen_window();
            }
        } else if (!m64.geom_dirty) {
            m64.geom_debounce_active = FALSE;
        }
    }
    if (m64.vid_open)
        m64_poll_input();
    if (m64.vid_open && m64.dirty && m64.vram && m64.fb_rgb) {
        m64_render_fb(NULL);
        vid_draw(0, 0, (int32)m64.width, (int32)m64.height, m64.fb_rgb);
        vid_refresh();
        m64.dirty = FALSE;
    }
#endif
    if (__atomic_exchange_n(&m64.paste_req, FALSE, __ATOMIC_ACQ_REL))
        m64_paste_from_host();
    m64_paste_tick();
    ultra5_cs4231_tick();
    {
        uint32 next_us = M64_REFRESH_TICKS;
        if (ultra5_periph_sleep_enabled()) {
            uint32 now_ms = sim_os_msec();
            t_bool vblank_en = (m64.regs[0x018u >> 2] & (M64_CRTC_VBLANK_INT_EN | M64_CRTC_VLINE_INT_EN)) != 0u;
            t_bool active = ((m64.vid_open && m64.dirty) ||
                             vblank_en ||
                             ultra5_cs4231_is_active() ||
                             m64.geom_dirty ||
                             m64.fs_retry_stage != 0u ||
                             (m64.paste_head != m64.paste_tail) ||
                             (m64.vid_open && (uint32)(now_ms - m64.last_active_ms) < M64_IDLE_HOLD_MS));
            uint8 next_state = active ? M64_SLEEP_ACTIVE :
                               (m64.vid_open ? M64_SLEEP_IDLE_GUI : M64_SLEEP_IDLE_HEADLESS);
            next_us = active ? M64_ACTIVE_US :
                      (m64.vid_open ? M64_IDLE_GUI_US : M64_IDLE_HEADLESS_US);
            if (next_state != m64.sleep_state) {
                if (ultra5_sleep_trace_enabled())
                    fprintf(stderr, "[SLEEP] M64 %s -> %s (%uus)\n",
                            m64_sleep_state_name(m64.sleep_state),
                            m64_sleep_state_name(next_state), next_us);
                m64.sleep_state = next_state;
            }
        } else {
            m64.sleep_state = M64_SLEEP_IDLE_GUI;
        }
        m64.cur_interval_us = next_us;
        sim_activate_after(uptr, next_us);
    }
    return SCPE_OK;
}

static t_stat m64_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    m64_ensure_vram();
    if (m64.vram)
        memset(m64.vram, 0, M64_VRAM_SIZE);
    memset(m64.regs, 0, sizeof(m64.regs));
    memset(m64.aux, 0, sizeof(m64.aux));
    memset(m64.pll, 0, sizeof(m64.pll));
    /* Default ATI 3D Rage II+ PLL registers (non-zero PLL_REF_DIV for NetBSD machfb) */
    m64.pll[0] = 0x10u; /* PLL_MACRO_CNTL */
    m64.pll[2] = 0x2Eu; /* PLL_REF_DIV */
    m64.pll[4] = 0x35u; /* MCLK_FB_DIV */
    m64.pll[6] = 0x03u; /* PLL_VCLK_CNTL */
    m64.pll[7] = 0x55u; /* VCLK0_FB_DIV */
    m64.pll[8] = 0x55u; /* VCLK1_FB_DIV */
    m64.pll[9] = 0x55u; /* VCLK2_FB_DIV */
    m64.pll[10] = 0x55u; /* VCLK3_FB_DIV */
    /* Classic Sun console default palette: index 0 = white background,
     * index 255 = black foreground, so zero-filled VRAM shows white. */
    for (i = 0; i < 256u; i++) {
        uint8 shade = (uint8)(255u - i);
        m64.palette[i][0] = shade;
        m64.palette[i][1] = shade;
        m64.palette[i][2] = shade;
    }
    m64.width = M64_DEFAULT_W;
    m64.height = M64_DEFAULT_H;
    m64.pitch = M64_DEFAULT_W;
    m64.base_off = 0u;
    m64.vblank_phase = 0u;
    m64.hb_active = FALSE;
    m64.geom_dirty = FALSE;
    m64.regs[0x0000u >> 2] = 0x008F00AFu; /* CRTC_H_TOTAL_DISP */
    m64.regs[0x0008u >> 2] = 0x038303A0u; /* CRTC_V_TOTAL_DISP */
    m64.regs[0x0014u >> 2] = (M64_DEFAULT_W / 8u) << 22; /* CRTC_OFF_PITCH */
    m64.regs[0x001Cu >> 2] = 0x02000200u; /* CRTC_GEN_CNTL: CRTC_EN | 8bpp */
    m64.regs[0x00B0u >> 2] = 0x00000007u; /* MEM_CNTL: 4 MB (GT-B MEM_SIZE_4M_GTB = 7) */
    m64.regs[0x00C4u >> 2] = 0x00000100u; /* DAC_CNTL: 8-bit */
    m64.regs[0x02A8u >> 2] = ((M64_DEFAULT_W - 1u) << 16); /* SC_LEFT_RIGHT */
    m64.regs[0x02B4u >> 2] = ((M64_DEFAULT_H - 1u) << 16); /* SC_TOP_BOTTOM */
    m64.splash_active = TRUE;
    m64_draw_boot_splash();
    m64.dirty = TRUE;
    m64.geom_debounce_active = FALSE;
    m64.fs_retry_stage = 0u;
    __atomic_store_n(&m64.stretch_reopen_req, FALSE, __ATOMIC_RELEASE);
    m64_clear_kb_mods();
    ultra5_set_irq(U5_INO_M64, FALSE);
#ifdef USE_SIM_VIDEO
    if (m64.window_en && !m64.vid_open) {
        m64_open_window();
    } else if (!m64.window_en && m64.vid_open) {
        vid_close();
        m64.vid_open = FALSE;
        m64.mse_have_pos = FALSE;
    }
#endif
    m64.last_active_ms = sim_os_msec();
    m64.sleep_state = ultra5_periph_sleep_enabled() ? M64_SLEEP_ACTIVE : M64_SLEEP_IDLE_GUI;
    m64.cur_interval_us = ultra5_periph_sleep_enabled() ? M64_ACTIVE_US : M64_REFRESH_TICKS;
    sim_activate_after_abs(&m64_unit, m64.cur_interval_us);
    return SCPE_OK;
}

static t_stat m64_set_display(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    m64.window_en = (val != 0);
    return m64_reset(&m64_dev);
}

static t_stat m64_show_display(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s (%s)", m64.window_en ? "WINDOW" : "HEADLESS",
            m64.vid_open ? "open" : "closed");
    return SCPE_OK;
}

static t_stat m64_set_fullscreen(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    t_bool want = (val != 0);
    (void)uptr; (void)cptr; (void)desc;
    __atomic_store_n(&m64.fullscreen_wanted, want, __ATOMIC_RELEASE);
    m64.fs_retry_stage = 0u;
#ifdef USE_SIM_VIDEO
    if (m64.vid_open)
        vid_set_fullscreen(want);
#endif
    return SCPE_OK;
}

static t_stat m64_show_fullscreen(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    t_bool want = __atomic_load_n(&m64.fullscreen_wanted, __ATOMIC_ACQUIRE);
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "fullscreen=%s", want ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat m64_set_stretch(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    t_bool want = (val != 0);
    t_bool prev;
    (void)uptr; (void)cptr; (void)desc;
    prev = __atomic_exchange_n(&m64.stretch_wanted, want, __ATOMIC_ACQ_REL);
#ifdef USE_SIM_VIDEO
    if (prev != want && m64.vid_open)
        m64_reopen_window();
#else
    (void)prev;
#endif
    return SCPE_OK;
}

static t_stat m64_show_stretch(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    t_bool want = __atomic_load_n(&m64.stretch_wanted, __ATOMIC_ACQUIRE);
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "stretch=%s", want ? "ON" : "OFF");
    return SCPE_OK;
}

static t_stat m64_set_console(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    m64.screen_cons = (val != 0);
    return SCPE_OK;
}

static t_stat m64_show_console(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "%s", ultra5_m64_screen_console() ? "SCREENCONS (output-device=screen)" : "SERIALCONS (output-device=ttya)");
    return SCPE_OK;
}

static t_stat m64_set_snapshot(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    FILE *fp;
    uint32 y, x, nz = 0;
    (void)uptr; (void)val; (void)desc;
    if (cptr == NULL || *cptr == '\0')
        return SCPE_ARG;
    m64_ensure_vram();
    if (m64.vram == NULL)
        return SCPE_MEM;
    fp = fopen(cptr, "wb");
    if (fp == NULL)
        return SCPE_OPENERR;
    fprintf(fp, "P6\n%u %u\n255\n", m64.width, m64.height);
    if (m64.fb_rgb != NULL) {
        m64_render_fb(&nz);
        for (y = 0; y < m64.height; y++) {
            uint8 line[M64_MAX_W * 3u];
            for (x = 0; x < m64.width; x++) {
                uint32 rgb = m64.fb_rgb[y * m64.width + x];
                line[x * 3u + 0u] = (uint8)((rgb >> 16) & 0xFFu);
                line[x * 3u + 1u] = (uint8)((rgb >> 8) & 0xFFu);
                line[x * 3u + 2u] = (uint8)(rgb & 0xFFu);
            }
            fwrite(line, 1, m64.width * 3u, fp);
        }
    }
    fclose(fp);
    sim_printf("M64 SNAPSHOT: %ux%u bpp=8 nz_pixels=%u -> %s\n", m64.width, m64.height, nz, cptr);
    return SCPE_OK;
}
