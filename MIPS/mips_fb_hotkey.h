/* mips_fb_hotkey.h: Shared Ctrl+Alt+F Hotkey & Display Polish Helpers

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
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
#include "mips_clip.h"
#include <stdlib.h>
#include <string.h>
#if defined(HAVE_LIBSDL)
#include <SDL.h>
#endif

#define MIPS_FB_PASTE_MAX 4096u

typedef struct {
    t_bool ctrl_l;
    t_bool ctrl_r;
    t_bool alt_l;
    t_bool alt_r;
    t_bool shift_l;
    t_bool shift_r;
    t_bool swallow_f_up;
    t_bool swallow_v_up;
} MipsFbHotkeyState;

typedef struct {
    char   buf[MIPS_FB_PASTE_MAX];
    uint32 head;
    uint32 len;
    t_bool skip_lf;
} MipsFbPasteQueue;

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
    st->shift_l = FALSE;
    st->shift_r = FALSE;
    st->swallow_f_up = FALSE;
    st->swallow_v_up = FALSE;
}

static inline void mips_fb_paste_reset (MipsFbPasteQueue *pq)
{
    if (!pq)
        return;
    pq->head = 0u;
    pq->len = 0u;
    pq->skip_lf = FALSE;
}

static inline void mips_fb_paste_enqueue (MipsFbPasteQueue *pq, const char *text)
{
    size_t n;
    if (!pq || !text || text[0] == '\0')
        return;
    n = strlen(text);
    if (n > MIPS_FB_PASTE_MAX)
        n = MIPS_FB_PASTE_MAX;
    memcpy(pq->buf, text, n);
    pq->head = 0u;
    pq->len = (uint32)n;
    pq->skip_lf = FALSE;
}

static inline void mips_fb_paste_from_host (MipsFbPasteQueue *pq)
{
    char *text;
    if (!pq)
        return;
    text = mips_clip_get_host_utf8();
    if (text != NULL) {
        if (text[0] != '\0')
            mips_fb_paste_enqueue(pq, text);
        free(text);
    }
}

static inline t_bool mips_fb_ascii_to_sim_key (unsigned char ch, uint32 *sim_key, t_bool *need_shift)
{
    *need_shift = FALSE;
    if (ch >= 'a' && ch <= 'z') {
        *sim_key = (uint32)(SIM_KEY_A + (ch - 'a'));
        return TRUE;
    }
    if (ch >= 'A' && ch <= 'Z') {
        *sim_key = (uint32)(SIM_KEY_A + (ch - 'A'));
        *need_shift = TRUE;
        return TRUE;
    }
    switch (ch) {
    case '0': *sim_key = SIM_KEY_0; return TRUE;
    case '1': *sim_key = SIM_KEY_1; return TRUE;
    case '2': *sim_key = SIM_KEY_2; return TRUE;
    case '3': *sim_key = SIM_KEY_3; return TRUE;
    case '4': *sim_key = SIM_KEY_4; return TRUE;
    case '5': *sim_key = SIM_KEY_5; return TRUE;
    case '6': *sim_key = SIM_KEY_6; return TRUE;
    case '7': *sim_key = SIM_KEY_7; return TRUE;
    case '8': *sim_key = SIM_KEY_8; return TRUE;
    case '9': *sim_key = SIM_KEY_9; return TRUE;
    case ')': *sim_key = SIM_KEY_0; *need_shift = TRUE; return TRUE;
    case '!': *sim_key = SIM_KEY_1; *need_shift = TRUE; return TRUE;
    case '@': *sim_key = SIM_KEY_2; *need_shift = TRUE; return TRUE;
    case '#': *sim_key = SIM_KEY_3; *need_shift = TRUE; return TRUE;
    case '$': *sim_key = SIM_KEY_4; *need_shift = TRUE; return TRUE;
    case '%': *sim_key = SIM_KEY_5; *need_shift = TRUE; return TRUE;
    case '^': *sim_key = SIM_KEY_6; *need_shift = TRUE; return TRUE;
    case '&': *sim_key = SIM_KEY_7; *need_shift = TRUE; return TRUE;
    case '*': *sim_key = SIM_KEY_8; *need_shift = TRUE; return TRUE;
    case '(': *sim_key = SIM_KEY_9; *need_shift = TRUE; return TRUE;
    case '-': *sim_key = SIM_KEY_MINUS; return TRUE;
    case '_': *sim_key = SIM_KEY_MINUS; *need_shift = TRUE; return TRUE;
    case '=': *sim_key = SIM_KEY_EQUALS; return TRUE;
    case '+': *sim_key = SIM_KEY_EQUALS; *need_shift = TRUE; return TRUE;
    case '[': *sim_key = SIM_KEY_LEFT_BRACKET; return TRUE;
    case '{': *sim_key = SIM_KEY_LEFT_BRACKET; *need_shift = TRUE; return TRUE;
    case ']': *sim_key = SIM_KEY_RIGHT_BRACKET; return TRUE;
    case '}': *sim_key = SIM_KEY_RIGHT_BRACKET; *need_shift = TRUE; return TRUE;
    case ';': *sim_key = SIM_KEY_SEMICOLON; return TRUE;
    case ':': *sim_key = SIM_KEY_SEMICOLON; *need_shift = TRUE; return TRUE;
    case '\'': *sim_key = SIM_KEY_SINGLE_QUOTE; return TRUE;
    case '"': *sim_key = SIM_KEY_SINGLE_QUOTE; *need_shift = TRUE; return TRUE;
    case ',': *sim_key = SIM_KEY_COMMA; return TRUE;
    case '<': *sim_key = SIM_KEY_COMMA; *need_shift = TRUE; return TRUE;
    case '.': *sim_key = SIM_KEY_PERIOD; return TRUE;
    case '>': *sim_key = SIM_KEY_PERIOD; *need_shift = TRUE; return TRUE;
    case '/': *sim_key = SIM_KEY_SLASH; return TRUE;
    case '?': *sim_key = SIM_KEY_SLASH; *need_shift = TRUE; return TRUE;
    case '\\': *sim_key = SIM_KEY_BACKSLASH; return TRUE;
    case '|': *sim_key = SIM_KEY_BACKSLASH; *need_shift = TRUE; return TRUE;
    case '`': *sim_key = SIM_KEY_BACKQUOTE; return TRUE;
    case '~': *sim_key = SIM_KEY_BACKQUOTE; *need_shift = TRUE; return TRUE;
    case ' ': *sim_key = SIM_KEY_SPACE; return TRUE;
    case '\t': *sim_key = SIM_KEY_TAB; return TRUE;
    case '\r':
    case '\n': *sim_key = SIM_KEY_ENTER; return TRUE;
    default: return FALSE;
    }
}

static inline void mips_fb_paste_tick (MipsFbPasteQueue *pq,
                                       void (*emit_key)(uint32 key, uint32 state))
{
    if (!pq || !emit_key)
        return;
    while (pq->head < pq->len) {
        unsigned char ch = (unsigned char)pq->buf[pq->head++];
        uint32 sk = 0u;
        t_bool need_shift = FALSE;
        if (pq->skip_lf) {
            pq->skip_lf = FALSE;
            if (ch == '\n')
                continue;
        }
        if (ch == '\r')
            pq->skip_lf = TRUE;
        if (!mips_fb_ascii_to_sim_key(ch, &sk, &need_shift))
            continue;
        if (need_shift)
            emit_key(SIM_KEY_SHIFT_L, SIM_KEYPRESS_DOWN);
        emit_key(sk, SIM_KEYPRESS_DOWN);
        emit_key(sk, SIM_KEYPRESS_UP);
        if (need_shift)
            emit_key(SIM_KEY_SHIFT_L, SIM_KEYPRESS_UP);
        return;
    }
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
        case SIM_KEY_CTRL_L:  st->ctrl_l  = dn; break;
        case SIM_KEY_CTRL_R:  st->ctrl_r  = dn; break;
        case SIM_KEY_ALT_L:   st->alt_l   = dn; break;
        case SIM_KEY_ALT_R:   st->alt_r   = dn; break;
        case SIM_KEY_SHIFT_L: st->shift_l = dn; break;
        case SIM_KEY_SHIFT_R: st->shift_r = dn; break;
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

/* Returns TRUE when Ctrl+Shift+V paste hotkey matched (or repeat/up swallowed).
 * Call after mips_fb_hotkey_check_ex() so modifier state is already updated. */
static inline t_bool mips_fb_hotkey_check_paste (MipsFbHotkeyState *st,
                                                 const SIM_KEY_EVENT *ev,
                                                 MipsFbPasteQueue *pq,
                                                 void (*emit_key)(uint32 key, uint32 state))
{
    if (!st || !ev || ev->key != SIM_KEY_V)
        return FALSE;
    if (ev->state == SIM_KEYPRESS_DOWN &&
        (st->ctrl_l || st->ctrl_r) &&
        (st->shift_l || st->shift_r)) {
        if (emit_key) {
            if (st->shift_l) emit_key(SIM_KEY_SHIFT_L, SIM_KEYPRESS_UP);
            if (st->shift_r) emit_key(SIM_KEY_SHIFT_R, SIM_KEYPRESS_UP);
            if (st->ctrl_l)  emit_key(SIM_KEY_CTRL_L, SIM_KEYPRESS_UP);
            if (st->ctrl_r)  emit_key(SIM_KEY_CTRL_R, SIM_KEYPRESS_UP);
        }
        mips_fb_paste_from_host(pq);
        st->swallow_v_up = TRUE;
        return TRUE;
    }
    if (ev->state == SIM_KEYPRESS_REPEAT && st->swallow_v_up)
        return TRUE;
    if (ev->state == SIM_KEYPRESS_UP && st->swallow_v_up) {
        st->swallow_v_up = FALSE;
        return TRUE;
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
