/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Native macOS menu bar integration for SIMH SPARC SDL2 windows.
 * Parameterized via SparcMenuConfig so Ultra 5 (m64B) and sibling sun4u
 * boards share one implementation.
 *
 * All menu callbacks run on the AppKit main thread and enqueue actions into
 * a mutex-protected ring buffer drained on the simulator polling thread,
 * avoiding concurrent device/audio attach/detach hazards.
 * On non-macOS or headless builds, this header compiles to no-op stubs.
 */

#ifndef SPARC_MACOS_MENU_H
#define SPARC_MACOS_MENU_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    SPARC_MENU_NONE = 0,
    SPARC_MENU_SEND_STOP_A,
    SPARC_MENU_SEND_CTRL_C,
    SPARC_MENU_TOGGLE_CONSOLE,
    SPARC_MENU_MOUNT_CD,
    SPARC_MENU_EJECT_CD,
    SPARC_MENU_SET_HOSTFS,
    SPARC_MENU_SHOW_HOSTFS_CMD,
    SPARC_MENU_DETACH_HOSTFS,
    SPARC_MENU_SCREENSHOT,
    SPARC_MENU_BREAK
} SparcMenuAction;

typedef struct {
    const char *default_png_name;
    const char *cd_label;
    int has_stop_a;
    int has_ctrl_c;
    int has_console_toggle;
    int has_cd;
    int has_hostfs;
    int  (*is_fullscreen)(void);
    void (*on_toggle_fullscreen)(void);
    int  (*is_stretch)(void);
    void (*on_toggle_stretch)(void);
    void (*on_paste)(void);
} SparcMenuConfig;

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

void sparc_macos_menu_install (const SparcMenuConfig *cfg);
int  sparc_macos_menu_pop (SparcMenuAction *act, char *path_out, size_t path_sz);
void sparc_macos_show_hostfs_mount_popup (const char *attached_path, const char *os_token);
int  sparc_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h);
char *sparc_macos_clip_get (void);
void sparc_macos_clip_set (const char *utf8);

#else

static inline void sparc_macos_menu_install (const SparcMenuConfig *cfg)
{
    (void)cfg;
}

static inline int sparc_macos_menu_pop (SparcMenuAction *act, char *path_out, size_t path_sz)
{
    (void)act; (void)path_out; (void)path_sz;
    return 0;
}

static inline void sparc_macos_show_hostfs_mount_popup (const char *attached_path, const char *os_token)
{
    (void)attached_path; (void)os_token;
}

static inline int sparc_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    (void)path; (void)argb; (void)w; (void)h;
    return -1;
}

static inline char *sparc_macos_clip_get (void)
{
    return NULL;
}

static inline void sparc_macos_clip_set (const char *utf8)
{
    (void)utf8;
}

#endif

#endif /* SPARC_MACOS_MENU_H */
