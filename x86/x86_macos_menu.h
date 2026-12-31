/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Native macOS menu bar integration for the SIMH x86 SDL2 window.
 * Provides dropdown actions for special key chords (Ctrl+Alt+Del, Ctrl+Esc),
 * mounting/ejecting CD-ROM (IDE1), Floppy (FD0), HostFS shared folder,
 * saving screenshots, and breaking cleanly to the sim> prompt.
 *
 * All menu callbacks run on the AppKit main thread and enqueue actions into
 * a mutex-protected ring buffer drained by the CPU thread inside
 * vga_poll_sdl_input(), avoiding concurrent device attach/detach hazards.
 * On non-macOS or headless builds, this header compiles to no-op stubs.
 */

#ifndef X86_MACOS_MENU_H
#define X86_MACOS_MENU_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    X86_MENU_NONE = 0,
    X86_MENU_SEND_CAD,
    X86_MENU_SEND_CTRL_ESC,
    X86_MENU_MOUNT_CD,
    X86_MENU_EJECT_CD,
    X86_MENU_MOUNT_FD0,
    X86_MENU_EJECT_FD0,
    X86_MENU_SET_HOSTFS,
    X86_MENU_DETACH_HOSTFS,
    X86_MENU_SCREENSHOT,
    X86_MENU_TOGGLE_FULLSCREEN,
    X86_MENU_TOGGLE_STRETCH,
    X86_MENU_PASTE,
    X86_MENU_BREAK
} X86MenuAction;

typedef struct {
    const char *default_png_name;
    const char *cd_label;
    const char *fd_label;
    const char *hostfs_label;
    int has_cad;
    int has_ctrl_esc;
    int has_cd;
    int has_fd;
    int has_hostfs;
} X86MenuConfig;

#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)

void x86_macos_menu_install (const X86MenuConfig *cfg);
int  x86_macos_menu_pop (X86MenuAction *act, char *path_out, size_t path_sz);
int  x86_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h);
char *x86_macos_clip_get (void);
void x86_macos_clip_set (const char *utf8);

#else

static inline void x86_macos_menu_install (const X86MenuConfig *cfg) { (void)cfg; }
static inline int  x86_macos_menu_pop (X86MenuAction *act, char *path_out, size_t path_sz)
{
    (void)act; (void)path_out; (void)path_sz;
    return 0;
}
static inline int  x86_macos_save_png (const char *path, const uint32_t *argb, uint32_t w, uint32_t h)
{
    (void)path; (void)argb; (void)w; (void)h;
    return -1;
}
static inline char *x86_macos_clip_get (void) { return NULL; }
static inline void  x86_macos_clip_set (const char *utf8) { (void)utf8; }

#endif

#endif /* X86_MACOS_MENU_H */
