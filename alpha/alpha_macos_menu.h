/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Native macOS menu bar integration for SIMH Alpha SDL2 windows.
 * Parameterized via AlphaMenuConfig so Miata/Clipper/Alcor (VGA/PBXGA/TGA)
 * and DEC 3000 (PMAGB-BA CFB) share one implementation.
 *
 * All menu callbacks run on the AppKit main thread and enqueue actions into
 * a mutex-protected ring buffer drained on the simulator polling thread,
 * avoiding concurrent device attach/detach hazards.
 * On non-macOS or headless builds, this header compiles to no-op stubs.
 */

#ifndef ALPHA_MACOS_MENU_H
#define ALPHA_MACOS_MENU_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    ALPHA_MENU_NONE = 0,
    ALPHA_MENU_SEND_CAD,
    ALPHA_MENU_SEND_CTRL_ESC,
    ALPHA_MENU_SEND_BREAK,
    ALPHA_MENU_MOUNT_CD,
    ALPHA_MENU_EJECT_CD,
    ALPHA_MENU_MOUNT_TAPE,
    ALPHA_MENU_EJECT_TAPE,
    ALPHA_MENU_MOUNT_FLOPPY,
    ALPHA_MENU_EJECT_FLOPPY,
    ALPHA_MENU_SET_HOSTFS,
    ALPHA_MENU_DETACH_HOSTFS,
    ALPHA_MENU_SCREENSHOT,
    ALPHA_MENU_TOGGLE_FULLSCREEN,
    ALPHA_MENU_TOGGLE_STRETCH,
    ALPHA_MENU_PASTE,
    ALPHA_MENU_BREAK
} AlphaMenuAction;

typedef struct {
    const char *default_png_name;
    const char *cd_label;
    int has_cad;
    int has_ctrl_esc;
    int has_break;
    int has_cd;
    int has_tape;
    int has_floppy;
    int has_hostfs;
} AlphaMenuConfig;

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

void alpha_macos_menu_install (const AlphaMenuConfig *cfg);
void alpha_macos_menu_set_fullscreen (int on);
int  alpha_macos_menu_pop (AlphaMenuAction *act, char *path_out, size_t path_sz);
int  alpha_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h);
char *alpha_macos_clip_get (void);
void alpha_macos_clip_set (const char *utf8);

#else

static inline void alpha_macos_menu_install (const AlphaMenuConfig *cfg)
{
    (void) cfg;
}

static inline void alpha_macos_menu_set_fullscreen (int on)
{
    (void) on;
}

static inline int alpha_macos_menu_pop (AlphaMenuAction *act, char *path_out, size_t path_sz)
{
    (void) act; (void) path_out; (void) path_sz;
    return 0;
}

static inline int alpha_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    (void) path; (void) argb; (void) w; (void) h;
    return -1;
}

static inline char *alpha_macos_clip_get (void)
{
    return NULL;
}

static inline void alpha_macos_clip_set (const char *utf8)
{
    (void) utf8;
}

#endif

#endif /* ALPHA_MACOS_MENU_H */
