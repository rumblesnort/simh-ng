/* mips_splash.h: Depth-Matched Framebuffer Boot Splash Helpers [FB-021]
 *
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Clean-Room Sources Cited:
 *   [STYLE] simh-ng STYLE_GUIDE.md §1.2 (palette) & §2.0 (dual-surface emblem).
 *
 * All helpers are guarded by USE_SIM_VIDEO so headless builds stay warning-free.
 * Each framebuffer driver invokes its depth-matched splash right after
 * vid_open() and stops painting the instant guest software writes VRAM.
 */

#ifndef MIPS_SPLASH_H
#define MIPS_SPLASH_H

#if defined(USE_SIM_VIDEO)

#include "sim_video.h"
#include "mips_logo_32bit.h"
#include "mips_logo_8bit.h"
#include "mips_logo_1bit.h"
#include <stdlib.h>

#define MIPS_SPLASH_BG_RGB      0x000B0F19u /* Dark Console (#0B0F19) */
#define MIPS_SPLASH_ACCENT_DEC  0x008A1538u /* DEC Burgundy (#8A1538) */
#define MIPS_SPLASH_ACCENT_SGI  0x000891B2u /* SGI Teal     (#0891B2) */
#define MIPS_SPLASH_MONO_FG     0x00EAECEFu /* Clean off-white on #0B0F19 */

static inline uint32_t mips_splash_rgb (uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xFFu;
    uint32_t g = (rgb >> 8)  & 0xFFu;
    uint32_t b = rgb & 0xFFu;
    return vid_map_rgb ((uint8)r, (uint8)g, (uint8)b);
}

static inline void mips_splash_paint_bar (uint32 *buf, uint32 w, uint32 h, uint32 x0, uint32 y0, uint32 bw, uint32 bh, uint32 col)
{
    uint32 y, x;
    if (y0 >= h || x0 >= w)
        return;
    if (y0 + bh > h)
        bh = h - y0;
    if (x0 + bw > w)
        bw = w - x0;
    for (y = y0; y < y0 + bh; y++) {
        uint32 *row = buf + (size_t)y * (size_t)w;
        for (x = x0; x < x0 + bw; x++)
            row[x] = col;
    }
}

static inline void mips_splash_paint_32bit (uint32 w, uint32 h, uint32 accent_rgb)
{
    uint32 *buf;
    uint32 bg, ac, x, y, i;
    size_t npx;

    if (w < 160u || h < 160u)
        return;
    npx = (size_t)w * (size_t)h;
    buf = (uint32 *)malloc (npx * sizeof (uint32));
    if (!buf)
        return;
    bg = mips_splash_rgb (MIPS_SPLASH_BG_RGB);
    ac = mips_splash_rgb (accent_rgb);
    for (i = 0; i < (uint32)npx; i++)
        buf[i] = bg;

    /* 80x80 32-bit Interlocking S-Diamond emblem in upper-left margin */
    for (y = 0; y < MIPS_LOGO_32BIT_H; y++) {
        uint32 *dst = buf + (size_t)(32u + y) * (size_t)w + 32u;
        const uint32_t *src = mips_logo_32bit_px + (size_t)y * MIPS_LOGO_32BIT_W;
        for (x = 0; x < MIPS_LOGO_32BIT_W; x++) {
            uint32_t p = src[x];
            if ((p & 0x00FFFFFFu) != 0u)
                dst[x] = mips_splash_rgb (p);
        }
    }
    /* Accent rule beside emblem */
    mips_splash_paint_bar (buf, w, h, 32u, 124u, w - 64u, 2u, ac);
    vid_draw (0, 0, (int32)w, (int32)h, buf);
    vid_refresh ();
    free (buf);
}

static inline void mips_splash_paint_8bit (uint32 w, uint32 h, uint32 accent_rgb)
{
    uint32 *buf;
    uint32 bg, ac, x, y, i;
    uint32 pal_mapped[MIPS_LOGO_8BIT_PAL_N];
    size_t npx;

    if (w < 160u || h < 160u)
        return;
    npx = (size_t)w * (size_t)h;
    buf = (uint32 *)malloc (npx * sizeof (uint32));
    if (!buf)
        return;
    bg = mips_splash_rgb (MIPS_SPLASH_BG_RGB);
    ac = mips_splash_rgb (accent_rgb);
    for (i = 0; i < (uint32)npx; i++)
        buf[i] = bg;
    for (i = 0; i < MIPS_LOGO_8BIT_PAL_N; i++)
        pal_mapped[i] = mips_splash_rgb (mips_logo_8bit_pal[i]);

    for (y = 0; y < MIPS_LOGO_8BIT_H; y++) {
        uint32 *dst = buf + (size_t)(32u + y) * (size_t)w + 32u;
        const uint8_t *src = mips_logo_8bit_px + (size_t)y * MIPS_LOGO_8BIT_W;
        for (x = 0; x < MIPS_LOGO_8BIT_W; x++) {
            uint8_t idx = src[x];
            if (idx != 0u && idx < MIPS_LOGO_8BIT_PAL_N)
                dst[x] = pal_mapped[idx];
        }
    }
    mips_splash_paint_bar (buf, w, h, 32u, 124u, w - 64u, 2u, ac);
    vid_draw (0, 0, (int32)w, (int32)h, buf);
    vid_refresh ();
    free (buf);
}

static inline void mips_splash_paint_1bit (uint32 w, uint32 h)
{
    uint32 *buf;
    uint32 bg, fg, x, y, i;
    size_t npx;

    if (w < 160u || h < 160u)
        return;
    npx = (size_t)w * (size_t)h;
    buf = (uint32 *)malloc (npx * sizeof (uint32));
    if (!buf)
        return;
    bg = mips_splash_rgb (MIPS_SPLASH_BG_RGB);
    fg = mips_splash_rgb (MIPS_SPLASH_MONO_FG);
    for (i = 0; i < (uint32)npx; i++)
        buf[i] = bg;

    for (y = 0; y < MIPS_LOGO_1BIT_H; y++) {
        uint32 *dst = buf + (size_t)(32u + y) * (size_t)w + 32u;
        const uint8_t *src = mips_logo_1bit_px + (size_t)y * MIPS_LOGO_1BIT_STRIDE;
        for (x = 0; x < MIPS_LOGO_1BIT_W; x++) {
            if (src[x >> 3] & (0x80u >> (x & 7u)))
                dst[x] = fg;
        }
    }
    mips_splash_paint_bar (buf, w, h, 32u, 124u, w - 64u, 2u, fg);
    vid_draw (0, 0, (int32)w, (int32)h, buf);
    vid_refresh ();
    free (buf);
}

#endif /* USE_SIM_VIDEO */

#endif /* MIPS_SPLASH_H */
