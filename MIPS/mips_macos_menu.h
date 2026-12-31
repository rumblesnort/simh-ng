/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Native macOS menu bar integration for SIMH MIPS SDL2 windows.
 * Parameterized via MipsMenuConfig so Magnum (G364), Indy (NG1), and
 * DECstation (PMAG-BA/AA, pm0, xcfb0) share one implementation.
 *
 * All menu callbacks run on the AppKit main thread and enqueue actions into
 * a mutex-protected ring buffer drained on the simulator polling thread,
 * avoiding concurrent device attach/detach hazards.
 * On non-macOS or headless builds, this header compiles to no-op stubs.
 */

#ifndef MIPS_MACOS_MENU_H
#define MIPS_MACOS_MENU_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    MIPS_MENU_NONE = 0,
    MIPS_MENU_SEND_CAD,
    MIPS_MENU_SEND_CTRL_ESC,
    MIPS_MENU_SEND_BREAK,
    MIPS_MENU_MOUNT_CD,
    MIPS_MENU_EJECT_CD,
    MIPS_MENU_SET_HOSTFS,
    MIPS_MENU_DETACH_HOSTFS,
    MIPS_MENU_SCREENSHOT,
    MIPS_MENU_TOGGLE_FULLSCREEN,
    MIPS_MENU_TOGGLE_STRETCH,
    MIPS_MENU_PASTE,
    MIPS_MENU_BREAK
} MipsMenuAction;

typedef struct {
    const char *default_png_name;
    const char *cd_label;
    int has_cad;
    int has_ctrl_esc;
    int has_break;
    int has_cd;
    int has_hostfs;
} MipsMenuConfig;

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

void mips_macos_menu_install (const MipsMenuConfig *cfg);
int  mips_macos_menu_pop (MipsMenuAction *act, char *path_out, size_t path_sz);
void mips_macos_menu_set_stretch (int on);
int  mips_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h);
char *mips_macos_clip_get (void);
void mips_macos_clip_set (const char *utf8);

#else

static inline void mips_macos_menu_install (const MipsMenuConfig *cfg)
{
    (void)cfg;
}

static inline int mips_macos_menu_pop (MipsMenuAction *act, char *path_out, size_t path_sz)
{
    (void)act; (void)path_out; (void)path_sz;
    return 0;
}

static inline void mips_macos_menu_set_stretch (int on)
{
    (void)on;
}

static inline int mips_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    (void)path; (void)argb; (void)w; (void)h;
    return -1;
}

static inline char *mips_macos_clip_get (void)
{
    return NULL;
}

static inline void mips_macos_clip_set (const char *utf8)
{
    (void)utf8;
}

#endif

#endif /* MIPS_MACOS_MENU_H */
