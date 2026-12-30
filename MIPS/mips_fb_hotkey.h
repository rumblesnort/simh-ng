/* mips_fb_hotkey.h: Shared Ctrl+Alt+F Fullscreen Toggle Hotkey Helper

   Copyright (c) 2026 Richard Fogle
   SPDX-License-Identifier: BSD-3-Clause

   Tracks left/right Ctrl and Alt modifier state across vid_poll_kb() events.
   On SIM_KEY_F SIM_KEYPRESS_DOWN (ignoring SIM_KEYPRESS_REPEAT) while both
   Ctrl and Alt are held, toggles fullscreen via vid_set_fullscreen() and
   swallows the down event, any repeats, and the matching release so the
   guest never sees a stray 'f' press or orphan break code.
*/

#ifndef MIPS_FB_HOTKEY_H
#define MIPS_FB_HOTKEY_H

#ifdef USE_SIM_VIDEO
#include "sim_video.h"

typedef struct {
    t_bool ctrl_l;
    t_bool ctrl_r;
    t_bool alt_l;
    t_bool alt_r;
    t_bool swallow_f_up;
} MipsFbHotkeyState;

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

static inline t_bool mips_fb_hotkey_check (MipsFbHotkeyState *st,
                                           const SIM_KEY_EVENT *ev,
                                           t_bool *fullscreen_wanted)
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

#endif /* USE_SIM_VIDEO */

#endif /* MIPS_FB_HOTKEY_H */
