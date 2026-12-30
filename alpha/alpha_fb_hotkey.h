/* alpha_fb_hotkey.h: Shared Ctrl+Alt+F fullscreen hotkey tracker

   Copyright (c) 2026 Richard Fogle
   SPDX-License-Identifier: BSD-3-Clause

   Tracks left/right Ctrl and Alt modifiers across vid_poll_kb() events and
   intercepts Ctrl+Alt+F (Control+Option+F on macOS) on SIM_KEYPRESS_DOWN
   only, swallowing the matching SIM_KEYPRESS_UP so guest keyboard
   controllers never see an orphan break code.
*/

#ifndef ALPHA_FB_HOTKEY_H_
#define ALPHA_FB_HOTKEY_H_

#include "sim_defs.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#endif

typedef struct {
    t_bool ctrl_l;
    t_bool ctrl_r;
    t_bool alt_l;
    t_bool alt_r;
    t_bool swallow_f_up;
    } ALPHA_FB_HOTKEY;

static inline void alpha_fb_hotkey_reset (ALPHA_FB_HOTKEY *hk)
{
hk->ctrl_l = FALSE;
hk->ctrl_r = FALSE;
hk->alt_l = FALSE;
hk->alt_r = FALSE;
hk->swallow_f_up = FALSE;
}

#ifdef USE_SIM_VIDEO
/* Returns TRUE if the event was consumed by the fullscreen hotkey chord.
   Sets *toggle_out to TRUE on the initial Ctrl+Alt+F press (never repeat). */
static inline t_bool alpha_fb_hotkey_filter (ALPHA_FB_HOTKEY *hk,
                                             uint32 key,
                                             int32 state,
                                             t_bool *toggle_out)
{
t_bool down = (state == SIM_KEYPRESS_DOWN || state == SIM_KEYPRESS_REPEAT);
*toggle_out = FALSE;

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
    default:
        return FALSE;
    }
}
#endif

#endif /* ALPHA_FB_HOTKEY_H_ */
