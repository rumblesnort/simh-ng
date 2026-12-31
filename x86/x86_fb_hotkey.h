/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_fb_hotkey.h: Shared Ctrl+Alt+F fullscreen & Ctrl+Shift+V paste hotkey
 * tracker for SIMH x86 SDL2 input polling.
 *
 * Tracks left/right Ctrl, Alt, and Shift modifiers across vid_poll_kb() events
 * and intercepts Ctrl+Alt+F (fullscreen toggle) and Ctrl+Shift+V (Tier 1 paste)
 * on SIM_KEYPRESS_DOWN only, swallowing REPEAT and the matching SIM_KEYPRESS_UP
 * so the i8042 keyboard controller never sees orphan break codes.
 */

#ifndef X86_FB_HOTKEY_H_
#define X86_FB_HOTKEY_H_

#include "sim_defs.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#endif

typedef struct {
    t_bool ctrl_l;
    t_bool ctrl_r;
    t_bool alt_l;
    t_bool alt_r;
    t_bool shift_l;
    t_bool shift_r;
    t_bool swallow_f_up;
    t_bool swallow_v_up;
} X86_FB_HOTKEY;

static inline void x86_fb_hotkey_reset (X86_FB_HOTKEY *hk)
{
    hk->ctrl_l = FALSE;
    hk->ctrl_r = FALSE;
    hk->alt_l = FALSE;
    hk->alt_r = FALSE;
    hk->shift_l = FALSE;
    hk->shift_r = FALSE;
    hk->swallow_f_up = FALSE;
    hk->swallow_v_up = FALSE;
}

#ifdef USE_SIM_VIDEO
/* Returns TRUE if the event was consumed by a host hotkey chord:
 *   - Ctrl+Alt+F   (Control+Option+F on macOS): sets *toggle_out on DOWN
 *   - Ctrl+Shift+V: sets *paste_out on DOWN (if non-NULL)
 * Swallows matching REPEAT and UP so the guest never sees orphan break codes. */
static inline t_bool x86_fb_hotkey_filter_ex (X86_FB_HOTKEY *hk,
                                              uint32 key,
                                              int32 state,
                                              t_bool *toggle_out,
                                              t_bool *paste_out)
{
    t_bool down = (state == SIM_KEYPRESS_DOWN || state == SIM_KEYPRESS_REPEAT);
    *toggle_out = FALSE;
    if (paste_out)
        *paste_out = FALSE;

    switch (key) {
    case SIM_KEY_CTRL_L:
        hk->ctrl_l = down;
        return FALSE;
    case SIM_KEY_CTRL_R:
        hk->ctrl_r = down;
        return FALSE;
    case SIM_KEY_ALT_L:
        hk->alt_l = down;
        return FALSE;
    case SIM_KEY_ALT_R:
        hk->alt_r = down;
        return FALSE;
    case SIM_KEY_SHIFT_L:
        hk->shift_l = down;
        return FALSE;
    case SIM_KEY_SHIFT_R:
        hk->shift_r = down;
        return FALSE;
    case SIM_KEY_F:
        if (state == SIM_KEYPRESS_UP && hk->swallow_f_up) {
            hk->swallow_f_up = FALSE;
            return TRUE;
        }
        if ((hk->ctrl_l || hk->ctrl_r) && (hk->alt_l || hk->alt_r)) {
            if (state == SIM_KEYPRESS_DOWN) {
                hk->swallow_f_up = TRUE;
                *toggle_out = TRUE;
                return TRUE;
            }
            if (state == SIM_KEYPRESS_REPEAT)
                return TRUE;
        }
        return FALSE;
    case SIM_KEY_V:
        if (state == SIM_KEYPRESS_UP && hk->swallow_v_up) {
            hk->swallow_v_up = FALSE;
            return TRUE;
        }
        if (paste_out && (hk->ctrl_l || hk->ctrl_r) && (hk->shift_l || hk->shift_r)) {
            if (state == SIM_KEYPRESS_DOWN) {
                hk->swallow_v_up = TRUE;
                *paste_out = TRUE;
                return TRUE;
            }
            if (state == SIM_KEYPRESS_REPEAT)
                return TRUE;
        }
        return FALSE;
    default:
        return FALSE;
    }
}

static inline t_bool x86_fb_hotkey_filter (X86_FB_HOTKEY *hk,
                                           uint32 key,
                                           int32 state,
                                           t_bool *toggle_out)
{
    return x86_fb_hotkey_filter_ex (hk, key, state, toggle_out, NULL);
}
#endif

#endif /* X86_FB_HOTKEY_H_ */
