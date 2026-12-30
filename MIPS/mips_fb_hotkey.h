/* mips_fb_hotkey.h: Shared Ctrl+Alt+F Hotkey & Display Polish Helpers

   Copyright (c) 2026 Richard Fogle
   SPDX-License-Identifier: BSD-3-Clause

   1. Tracks left/right Ctrl and Alt modifier state across vid_poll_kb() events.
      On SIM_KEY_F SIM_KEYPRESS_DOWN (ignoring SIM_KEYPRESS_REPEAT) while both
      Ctrl and Alt are held, toggles fullscreen via vid_set_fullscreen() and
      swallows the down event, any repeats, and the matching release so the
      guest never sees a stray 'f' press or orphan break code.
   2. Provides shared FB-001c helpers for smooth linear SDL2 scaling, 350 ms
      mode-switch debounce, and +500 ms / +1000 ms macOS Spaces fullscreen
      re-application across vid_close()/vid_open() reopens.
*/

#ifndef MIPS_FB_HOTKEY_H
#define MIPS_FB_HOTKEY_H

#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include <stdlib.h>
#if defined(HAVE_LIBSDL)
#include <SDL.h>
#endif

typedef struct {
    t_bool ctrl_l;
    t_bool ctrl_r;
    t_bool alt_l;
    t_bool alt_r;
    t_bool swallow_f_up;
} MipsFbHotkeyState;

typedef struct {
    uint32 retry_stage;       /* 0=idle, 1=wait +500ms, 2=wait +1000ms */
    uint32 retry_next_ms;
    uint32 debounce_pending;
    uint32 debounce_w;
    uint32 debounce_h;
    uint32 debounce_start_ms;
} MipsFbFsRetry;

static inline void mips_fb_fs_retry_reset (MipsFbFsRetry *r)
{
    if (!r)
        return;
    r->retry_stage = 0;
    r->retry_next_ms = 0;
    r->debounce_pending = 0;
    r->debounce_w = 0;
    r->debounce_h = 0;
    r->debounce_start_ms = 0;
}

static inline void mips_fb_fs_retry_disarm (MipsFbFsRetry *r)
{
    if (!r)
        return;
    r->retry_stage = 0;
    r->retry_next_ms = 0;
}

static inline void mips_fb_fs_retry_arm (MipsFbFsRetry *r, t_bool fs_wanted)
{
    if (!r)
        return;
    if (fs_wanted) {
        r->retry_stage = 1u;
        r->retry_next_ms = sim_os_msec() + 500u;
    } else {
        r->retry_stage = 0u;
        r->retry_next_ms = 0u;
    }
}

static inline void mips_fb_fs_preserve_before_close (const MipsFbFsRetry *r,
                                                     t_bool *fullscreen_wanted)
{
    if (r && r->retry_stage == 0u && fullscreen_wanted)
        *fullscreen_wanted = vid_is_fullscreen() ? TRUE : FALSE;
}

static inline void mips_fb_fs_retry_tick (MipsFbFsRetry *r,
                                          t_bool vid_open,
                                          t_bool *fullscreen_wanted)
{
    if (!r || !vid_open || !fullscreen_wanted || !*fullscreen_wanted || r->retry_stage == 0u)
        return;
    if (vid_is_fullscreen()) {
        r->retry_stage = 0u;
        r->retry_next_ms = 0u;
        return;
    }
    if ((int32)(sim_os_msec() - r->retry_next_ms) >= 0) {
        (void)vid_set_fullscreen(TRUE);
        if (r->retry_stage == 1u) {
            r->retry_stage = 2u;
            r->retry_next_ms = sim_os_msec() + 500u;
        } else {
            r->retry_stage = 0u;
            r->retry_next_ms = 0u;
        }
    }
}

static inline t_bool mips_fb_mode_debounce_ready (MipsFbFsRetry *r,
                                                  uint32 cur_w, uint32 cur_h,
                                                  uint32 target_w, uint32 target_h)
{
    if (!r)
        return (target_w != cur_w || target_h != cur_h);
    if (target_w == cur_w && target_h == cur_h) {
        r->debounce_pending = 0u;
        return FALSE;
    }
    if (!r->debounce_pending || r->debounce_w != target_w || r->debounce_h != target_h) {
        r->debounce_pending = 1u;
        r->debounce_w = target_w;
        r->debounce_h = target_h;
        r->debounce_start_ms = sim_os_msec();
        return FALSE;
    }
    if ((uint32)(sim_os_msec() - r->debounce_start_ms) >= 350u) {
        r->debounce_pending = 0u;
        return TRUE;
    }
    return FALSE;
}

static inline void mips_fb_set_linear_scale_hint (void)
{
#if defined(HAVE_LIBSDL)
    if (getenv("SDL_RENDER_SCALE_QUALITY") == NULL)
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
#endif
}

static inline void mips_fb_hotkey_reset (MipsFbHotkeyState *st)
{
    if (!st)
        return;
    st->ctrl_l = FALSE;
    st->ctrl_r = FALSE;
    st->alt_l = FALSE;
    st->alt_r = FALSE;
    st->swallow_f_up = FALSE;
}

static inline t_bool mips_fb_hotkey_check_ex (MipsFbHotkeyState *st,
                                              const SIM_KEY_EVENT *ev,
                                              t_bool *fullscreen_wanted,
                                              MipsFbFsRetry *retry)
{
    if (!st || !ev)
        return FALSE;

    if (ev->state == SIM_KEYPRESS_DOWN || ev->state == SIM_KEYPRESS_UP) {
        t_bool dn = (ev->state == SIM_KEYPRESS_DOWN);
        switch (ev->key) {
        case SIM_KEY_CTRL_L: st->ctrl_l = dn; break;
        case SIM_KEY_CTRL_R: st->ctrl_r = dn; break;
        case SIM_KEY_ALT_L:  st->alt_l  = dn; break;
        case SIM_KEY_ALT_R:  st->alt_r  = dn; break;
        default: break;
        }
    }

    if (ev->key == SIM_KEY_F) {
        if (ev->state == SIM_KEYPRESS_DOWN &&
            (st->ctrl_l || st->ctrl_r) &&
            (st->alt_l || st->alt_r)) {
            t_bool next = !vid_is_fullscreen();
            if (fullscreen_wanted)
                *fullscreen_wanted = next;
            mips_fb_fs_retry_disarm(retry);
            (void)vid_set_fullscreen(next);
            st->swallow_f_up = TRUE;
            return TRUE;
        }
        if (ev->state == SIM_KEYPRESS_REPEAT && st->swallow_f_up)
            return TRUE;
        if (ev->state == SIM_KEYPRESS_UP && st->swallow_f_up) {
            st->swallow_f_up = FALSE;
            return TRUE;
        }
    }

    return FALSE;
}

static inline t_bool mips_fb_hotkey_check (MipsFbHotkeyState *st,
                                           const SIM_KEY_EVENT *ev,
                                           t_bool *fullscreen_wanted)
{
    return mips_fb_hotkey_check_ex(st, ev, fullscreen_wanted, NULL);
}

#endif /* USE_SIM_VIDEO */

#endif /* MIPS_FB_HOTKEY_H */
