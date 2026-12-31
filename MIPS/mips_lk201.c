/* mips_lk201.c: DEC LK201 Keyboard & VSXXX-AA Mouse Serial Protocol Engine

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   1. Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
   2. Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
   3. Neither the name of the copyright holder nor the names of its
      contributors may be used to endorse or promote products derived from
      this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [LK201]   DEC LK201 Keyboard Programmer's Reference Manual (EK-LK201-PM-001)
     [VSXXX]   DEC VSXXX-AA / VSXXX-GA Mouse Technical Specification
     [NETBSD]  NetBSD sys/dev/dec/lk201reg.h, lk201_ws.c, sys/dev/tc/vsms.c
               (factual register/mode constants cross-checked only; no code copied)
*/

#include "mips_defs.h"
#include "mips_clip.h"
#include <string.h>

#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include "mips_fb_hotkey.h"
static MipsFbHotkeyState lk_fs_hotkey;
#if defined(HAVE_LIBSDL)
#include <SDL.h>
#endif
#endif

#define LK_Q_SIZE       64u
#define LK_PASTE_MAX    4096u

#define LK_KEY_UP       0xB3u
#define LK_KEY_REPEAT   0xB4u
#define LK_KEY_SHIFT    0xAEu
#define LK_KEY_CTRL     0xAFu
#define LK_KEY_LOCK     0xB0u
#define LK_KEY_COMPOSE  0xB1u
#define LK_KEY_DEL      0xBCu
#define LK_KEY_RET      0xBDu
#define LK_KEY_TAB      0xBEu

#define LK_MODE_DOWN        0u
#define LK_MODE_AUTODOWN    1u
#define LK_MODE_UPDOWN      3u

static uint8 lk_q[LK_Q_SIZE];
static uint32 lk_head = 0, lk_tail = 0, lk_cnt = 0;

static uint8 vs_q[LK_Q_SIZE];
static uint32 vs_head = 0, vs_tail = 0, vs_cnt = 0;

static t_bool vs_stream = TRUE;

static uint8 div_mode[15];
static t_bool cmd_expect_param = FALSE;

static t_bool down_keys[256];
static t_bool lshift_down = FALSE, rshift_down = FALSE;
static t_bool lctrl_down = FALSE, rctrl_down = FALSE;
static t_bool lalt_down = FALSE, ralt_down = FALSE;
static t_bool lgui_down = FALSE, rgui_down = FALSE;
static t_bool lock_state = FALSE;
static uint8 last_down_code = 0u;

static char paste_buf[LK_PASTE_MAX];
static uint32 paste_head = 0u, paste_len = 0u;
static t_bool paste_skip_lf = FALSE;

static void lk_push(uint8 b)
{
    if (lk_cnt < LK_Q_SIZE) {
        lk_q[lk_tail] = b;
        lk_tail = (lk_tail + 1u) % LK_Q_SIZE;
        lk_cnt++;
    }
}

static void vs_push(uint8 b)
{
    if (vs_cnt < LK_Q_SIZE) {
        vs_q[vs_tail] = b;
        vs_tail = (vs_tail + 1u) % LK_Q_SIZE;
        vs_cnt++;
    }
}

static void lk_init_defaults(void)
{
    uint32 i;
    div_mode[0] = LK_MODE_DOWN;
    div_mode[1] = LK_MODE_AUTODOWN; /* Main alpha/digits/punct/space */
    div_mode[2] = LK_MODE_AUTODOWN; /* Numeric keypad */
    div_mode[3] = LK_MODE_AUTODOWN; /* Delete <X] (0xBC) */
    div_mode[4] = LK_MODE_DOWN;     /* Return (0xBD), Tab (0xBE) */
    div_mode[5] = LK_MODE_DOWN;     /* Lock (0xB0), Compose (0xB1) */
    div_mode[6] = LK_MODE_UPDOWN;   /* Shift (0xAE), Ctrl (0xAF) */
    div_mode[7] = LK_MODE_AUTODOWN; /* Arrows */
    div_mode[8] = LK_MODE_AUTODOWN;
    for (i = 9u; i <= 14u; i++)
        div_mode[i] = LK_MODE_DOWN; /* Edit cluster & function keys */
    cmd_expect_param = FALSE;
}

static void lk_clear_keys(void)
{
    memset(down_keys, 0, sizeof(down_keys));
    lshift_down = rshift_down = FALSE;
    lctrl_down = rctrl_down = FALSE;
    lalt_down = ralt_down = FALSE;
    lgui_down = rgui_down = FALSE;
    lock_state = FALSE;
    last_down_code = 0u;
}

static uint8 lk201_key_div(uint8 code)
{
    if (code == LK_KEY_SHIFT || code == LK_KEY_CTRL)
        return 6u;
    if (code == LK_KEY_LOCK || code == LK_KEY_COMPOSE)
        return 5u;
    if (code == LK_KEY_DEL)
        return 3u;
    if (code == LK_KEY_RET || code == LK_KEY_TAB)
        return 4u;
    if (code >= 0xA7u && code <= 0xAAu)
        return 7u;
    if (code >= 0x92u && code <= 0x9Fu)
        return 2u;
    if (code >= 0x8Au && code <= 0x8Fu)
        return 9u;
    if (code >= 0x56u && code <= 0x89u)
        return 10u;
    return 1u;
}

#ifdef USE_SIM_VIDEO
static t_bool lk_any_nonmod_down(void)
{
    uint32 c;
    for (c = 0x56u; c <= 0xFBu; c++) {
        if (!down_keys[c])
            continue;
        if (c == LK_KEY_SHIFT || c == LK_KEY_CTRL || c == LK_KEY_COMPOSE || c == LK_KEY_LOCK)
            continue;
        return TRUE;
    }
    return FALSE;
}

static void lk_reassert_updown_keys(void)
{
    /* Workaround: NetBSD/pmax lkkbd sets division 1 (alphanumeric keys) to
       LK_MODE_UPDOWN and treats every scancode following LK_KEY_UP (0xB3) as
       a fresh key-down event. Re-asserting still-held alphanumeric keys during
       fast typing rollover causes doubled characters (e.g. "cd" -> "cdd").
       Only emit LK_KEY_UP once no non-modifier key remains down, and only
       re-assert held modifiers (Shift/Ctrl/Compose). */
    if (lk_any_nonmod_down())
        return;
    lk_push(LK_KEY_UP);
    if (down_keys[LK_KEY_SHIFT] && div_mode[lk201_key_div(LK_KEY_SHIFT)] == LK_MODE_UPDOWN)
        lk_push(LK_KEY_SHIFT);
    if (down_keys[LK_KEY_CTRL] && div_mode[lk201_key_div(LK_KEY_CTRL)] == LK_MODE_UPDOWN)
        lk_push(LK_KEY_CTRL);
    if (down_keys[LK_KEY_COMPOSE] && div_mode[lk201_key_div(LK_KEY_COMPOSE)] == LK_MODE_UPDOWN)
        lk_push(LK_KEY_COMPOSE);
}
#endif

void mips_lk201_hotkey_reset(void)
{
#ifdef USE_SIM_VIDEO
    mips_fb_hotkey_reset(&lk_fs_hotkey);
#endif
}

void mips_lk201_reset(void)
{
    lk_head = lk_tail = lk_cnt = 0u;
    vs_head = vs_tail = vs_cnt = 0u;
    vs_stream = TRUE;
    paste_head = paste_len = 0u;
    paste_skip_lf = FALSE;
    mips_lk201_hotkey_reset();
    lk_init_defaults();
    lk_clear_keys();
}

void mips_lk201_kbd_tx(uint8 byte)
{
    if (cmd_expect_param) {
        if ((byte & 0x80u) != 0u)
            cmd_expect_param = FALSE;
        return;
    }

    if (byte == 0xFDu) {
        /* Power-up / self-test: 4-byte ID/status */
        lk_init_defaults();
        lk_clear_keys();
        lk_push(0x01u);
        lk_push(0x00u);
        lk_push(0x00u);
        lk_push(0x00u);
    } else if (byte == 0xABu) {
        /* LK_CMD_REQ_ID: 2-byte keyboard ID */
        lk_push(0x01u);
        lk_push(0x00u);
    } else if (byte == 0xD3u || byte == 0x8Bu || byte == 0x89u) {
        /* Resume / inhibit / transmit all-keys-up */
        lk_clear_keys();
        lk_push(LK_KEY_UP);
    } else if ((byte & 0x01u) == 0u) {
        /* Division mode command: bits[6:3]=div (1..14), bits[2:1]=mode */
        uint8 div = (uint8)((byte >> 3) & 0x0Fu);
        uint8 mode = (uint8)((byte >> 1) & 0x03u);
        if (div >= 1u && div <= 14u &&
            (mode == LK_MODE_DOWN || mode == LK_MODE_AUTODOWN || mode == LK_MODE_UPDOWN)) {
            div_mode[div] = mode;
        }
        if ((byte & 0x80u) == 0u)
            cmd_expect_param = TRUE;
    } else if ((byte & 0x80u) == 0u) {
        /* Other multi-byte host command (LEDs, keyclick, bell, etc.) */
        cmd_expect_param = TRUE;
    }
}

void mips_lk201_mouse_tx(uint8 byte)
{
    if (byte == 'T') {
        /* Self-test response: 4 bytes */
        vs_push(0xA0u);
        vs_push(0x02u);
        vs_push(0x00u);
        vs_push(0x00u);
    } else if (byte == 'R') {
        vs_stream = TRUE;
    } else if (byte == 'P') {
        vs_stream = FALSE;
    }
}

t_bool mips_lk201_kbd_pop(uint8 *out)
{
    if (lk_cnt == 0u)
        return FALSE;
    *out = lk_q[lk_head];
    lk_head = (lk_head + 1u) % LK_Q_SIZE;
    lk_cnt--;
    return TRUE;
}

t_bool mips_lk201_mouse_pop(uint8 *out)
{
    if (vs_cnt == 0u)
        return FALSE;
    *out = vs_q[vs_head];
    vs_head = (vs_head + 1u) % LK_Q_SIZE;
    vs_cnt--;
    return TRUE;
}

static t_bool ascii_to_lk201(unsigned char ch, uint8 *code, t_bool *need_shift)
{
    *need_shift = FALSE;
    if (ch >= 'a' && ch <= 'z') {
        static const uint8 alpha_codes[26] = {
            0xC2u, 0xD9u, 0xCEu, 0xCDu, 0xCCu, 0xD2u, 0xD8u, 0xDDu, 0xE6u,
            0xE2u, 0xE7u, 0xECu, 0xE3u, 0xDEu, 0xEBu, 0xF0u, 0xC1u, 0xD1u,
            0xC7u, 0xD7u, 0xE1u, 0xD3u, 0xC6u, 0xC8u, 0xDCu, 0xC3u
        };
        *code = alpha_codes[ch - 'a'];
        return TRUE;
    }
    if (ch >= 'A' && ch <= 'Z') {
        *need_shift = TRUE;
        return ascii_to_lk201((unsigned char)(ch - 'A' + 'a'), code, need_shift) && (*need_shift = TRUE, TRUE);
    }
    switch (ch) {
    case '1': *code = 0xC0u; return TRUE;
    case '2': *code = 0xC5u; return TRUE;
    case '3': *code = 0xCBu; return TRUE;
    case '4': *code = 0xD0u; return TRUE;
    case '5': *code = 0xD6u; return TRUE;
    case '6': *code = 0xDBu; return TRUE;
    case '7': *code = 0xE0u; return TRUE;
    case '8': *code = 0xE5u; return TRUE;
    case '9': *code = 0xEAu; return TRUE;
    case '0': *code = 0xEFu; return TRUE;
    case '!': *code = 0xC0u; *need_shift = TRUE; return TRUE;
    case '@': *code = 0xC5u; *need_shift = TRUE; return TRUE;
    case '#': *code = 0xCBu; *need_shift = TRUE; return TRUE;
    case '$': *code = 0xD0u; *need_shift = TRUE; return TRUE;
    case '%': *code = 0xD6u; *need_shift = TRUE; return TRUE;
    case '^': *code = 0xDBu; *need_shift = TRUE; return TRUE;
    case '&': *code = 0xE0u; *need_shift = TRUE; return TRUE;
    case '*': *code = 0xE5u; *need_shift = TRUE; return TRUE;
    case '(': *code = 0xEAu; *need_shift = TRUE; return TRUE;
    case ')': *code = 0xEFu; *need_shift = TRUE; return TRUE;
    case '-': *code = 0xF9u; return TRUE;
    case '_': *code = 0xF9u; *need_shift = TRUE; return TRUE;
    case '=': *code = 0xF5u; return TRUE;
    case '+': *code = 0xF5u; *need_shift = TRUE; return TRUE;
    case '[': *code = 0xFAu; return TRUE;
    case '{': *code = 0xFAu; *need_shift = TRUE; return TRUE;
    case ']': *code = 0xF6u; return TRUE;
    case '}': *code = 0xF6u; *need_shift = TRUE; return TRUE;
    case ';': *code = 0xF2u; return TRUE;
    case ':': *code = 0xF2u; *need_shift = TRUE; return TRUE;
    case '\'': *code = 0xFBu; return TRUE;
    case '"': *code = 0xFBu; *need_shift = TRUE; return TRUE;
    case ',': *code = 0xE8u; return TRUE;
    case '<': *code = 0xE8u; *need_shift = TRUE; return TRUE;
    case '.': *code = 0xEDu; return TRUE;
    case '>': *code = 0xEDu; *need_shift = TRUE; return TRUE;
    case '/': *code = 0xF3u; return TRUE;
    case '?': *code = 0xF3u; *need_shift = TRUE; return TRUE;
    case '\\': *code = 0xF7u; return TRUE;
    case '|': *code = 0xF7u; *need_shift = TRUE; return TRUE;
    case '`': *code = 0xBFu; return TRUE;
    case '~': *code = 0xBFu; *need_shift = TRUE; return TRUE;
    case ' ': *code = 0xD4u; return TRUE;
    case '\t': *code = LK_KEY_TAB; return TRUE;
    case '\r':
    case '\n': *code = LK_KEY_RET; return TRUE;
    default: return FALSE;
    }
}

void mips_lk201_paste_text(const char *text)
{
    size_t n;
    if (text == NULL || text[0] == '\0')
        return;
    n = strlen(text);
    if (n > LK_PASTE_MAX)
        n = LK_PASTE_MAX;
    memcpy(paste_buf, text, n);
    paste_head = 0u;
    paste_len = (uint32)n;
    paste_skip_lf = FALSE;
}

void mips_lk201_paste_tick(void)
{
    while (paste_head < paste_len) {
        unsigned char ch;
        uint8 code = 0u;
        t_bool need_shift = FALSE;

        if (lk_cnt + 4u > LK_Q_SIZE)
            return;

        ch = (unsigned char)paste_buf[paste_head++];
        if (paste_skip_lf) {
            paste_skip_lf = FALSE;
            if (ch == '\n')
                continue;
        }
        if (ch == '\r')
            paste_skip_lf = TRUE;

        if (!ascii_to_lk201(ch, &code, &need_shift))
            continue;

        if (need_shift) {
            lk_push(LK_KEY_SHIFT);
            lk_push(code);
            lk_push(LK_KEY_UP);
        } else {
            lk_push(code);
            if (div_mode[lk201_key_div(code)] == LK_MODE_UPDOWN)
                lk_push(LK_KEY_UP);
        }
        return;
    }
}

void mips_lk201_paste_from_host(void)
{
    char *text = mips_clip_get_host_utf8();
    if (text != NULL) {
        if (text[0] != '\0')
            mips_lk201_paste_text(text);
        free(text);
    }
}

#ifdef USE_SIM_VIDEO
static void mips_lk201_paste_from_clipboard(void)
{
    mips_lk201_paste_from_host();
}

static uint8 sim_key_to_lk201(uint32 k)
{
    switch (k) {
    case SIM_KEY_A: return 0xC2u;
    case SIM_KEY_B: return 0xD9u;
    case SIM_KEY_C: return 0xCEu;
    case SIM_KEY_D: return 0xCDu;
    case SIM_KEY_E: return 0xCCu;
    case SIM_KEY_F: return 0xD2u;
    case SIM_KEY_G: return 0xD8u;
    case SIM_KEY_H: return 0xDDu;
    case SIM_KEY_I: return 0xE6u;
    case SIM_KEY_J: return 0xE2u;
    case SIM_KEY_K: return 0xE7u;
    case SIM_KEY_L: return 0xECu;
    case SIM_KEY_M: return 0xE3u;
    case SIM_KEY_N: return 0xDEu;
    case SIM_KEY_O: return 0xEBu;
    case SIM_KEY_P: return 0xF0u;
    case SIM_KEY_Q: return 0xC1u;
    case SIM_KEY_R: return 0xD1u;
    case SIM_KEY_S: return 0xC7u;
    case SIM_KEY_T: return 0xD7u;
    case SIM_KEY_U: return 0xE1u;
    case SIM_KEY_V: return 0xD3u;
    case SIM_KEY_W: return 0xC6u;
    case SIM_KEY_X: return 0xC8u;
    case SIM_KEY_Y: return 0xDCu;
    case SIM_KEY_Z: return 0xC3u;
    case SIM_KEY_1: return 0xC0u;
    case SIM_KEY_2: return 0xC5u;
    case SIM_KEY_3: return 0xCBu;
    case SIM_KEY_4: return 0xD0u;
    case SIM_KEY_5: return 0xD6u;
    case SIM_KEY_6: return 0xDBu;
    case SIM_KEY_7: return 0xE0u;
    case SIM_KEY_8: return 0xE5u;
    case SIM_KEY_9: return 0xEAu;
    case SIM_KEY_0: return 0xEFu;
    case SIM_KEY_MINUS: return 0xF9u;
    case SIM_KEY_EQUALS: return 0xF5u;
    case SIM_KEY_LEFT_BRACKET: return 0xFAu;
    case SIM_KEY_RIGHT_BRACKET: return 0xF6u;
    case SIM_KEY_SEMICOLON: return 0xF2u;
    case SIM_KEY_SINGLE_QUOTE: return 0xFBu;
    case SIM_KEY_COMMA: return 0xE8u;
    case SIM_KEY_PERIOD: return 0xEDu;
    case SIM_KEY_SLASH: return 0xF3u;
    case SIM_KEY_BACKSLASH: return 0xF7u;
    case SIM_KEY_BACKQUOTE: return 0xBFu;
    case SIM_KEY_ENTER: return LK_KEY_RET;
    case SIM_KEY_SPACE: return 0xD4u;
    case SIM_KEY_TAB: return LK_KEY_TAB;
    case SIM_KEY_BACKSPACE: return LK_KEY_DEL;
    case SIM_KEY_DELETE: return LK_KEY_DEL;
    case SIM_KEY_ESC: return 0x71u;
    case SIM_KEY_F1: return 0x56u;
    case SIM_KEY_F2: return 0x57u;
    case SIM_KEY_F3: return 0x58u;
    case SIM_KEY_F4: return 0x59u;
    case SIM_KEY_F5: return 0x5Au;
    case SIM_KEY_F6: return 0x64u;
    case SIM_KEY_F7: return 0x65u;
    case SIM_KEY_F8: return 0x66u;
    case SIM_KEY_F9: return 0x67u;
    case SIM_KEY_F10: return 0x68u;
    case SIM_KEY_F11: return 0x71u;
    case SIM_KEY_F12: return 0x72u;
    case SIM_KEY_INSERT: return 0x8Au;
    case SIM_KEY_HOME: return 0x8Bu;
    case SIM_KEY_PAGE_UP: return 0x8Cu;
    case SIM_KEY_END: return 0x8Eu;
    case SIM_KEY_PAGE_DOWN: return 0x8Fu;
    case SIM_KEY_CAPS_LOCK: return LK_KEY_LOCK;
    case SIM_KEY_UP: return 0xAAu;
    case SIM_KEY_DOWN: return 0xA9u;
    case SIM_KEY_LEFT: return 0xA7u;
    case SIM_KEY_RIGHT: return 0xA8u;
    case SIM_KEY_KP_INSERT: return 0x92u;
    case SIM_KEY_KP_END: return 0x96u;
    case SIM_KEY_KP_DOWN: return 0x97u;
    case SIM_KEY_KP_PAGE_DOWN: return 0x98u;
    case SIM_KEY_KP_LEFT: return 0x99u;
    case SIM_KEY_KP_5: return 0x9Au;
    case SIM_KEY_KP_RIGHT: return 0x9Bu;
    case SIM_KEY_KP_HOME: return 0x9Du;
    case SIM_KEY_KP_UP: return 0x9Eu;
    case SIM_KEY_KP_PAGE_UP: return 0x9Fu;
    case SIM_KEY_KP_ENTER: return 0x95u;
    case SIM_KEY_SHIFT_L:
    case SIM_KEY_SHIFT_R: return LK_KEY_SHIFT;
    case SIM_KEY_CTRL_L:
    case SIM_KEY_CTRL_R: return LK_KEY_CTRL;
    case SIM_KEY_ALT_L:
    case SIM_KEY_ALT_R: return LK_KEY_COMPOSE;
    default: return 0u;
    }
}

void mips_lk201_key_event(uint32 key, uint32 state)
{
    uint8 code, div, mode;

    if (key == SIM_KEY_WIN_L) {
        lgui_down = (state != SIM_KEYPRESS_UP);
        return;
    }
    if (key == SIM_KEY_WIN_R) {
        rgui_down = (state != SIM_KEYPRESS_UP);
        return;
    }

    /* Host-to-guest paste: Cmd+V (macOS) or Ctrl+Shift+V (Linux/X11) */
    if (key == SIM_KEY_V) {
        t_bool gui = (lgui_down || rgui_down);
        t_bool ctrl_shift = ((lctrl_down || rctrl_down) && (lshift_down || rshift_down));
        if (state == SIM_KEYPRESS_DOWN && (gui || ctrl_shift)) {
            if (down_keys[LK_KEY_SHIFT] || down_keys[LK_KEY_CTRL]) {
                down_keys[LK_KEY_SHIFT] = FALSE;
                down_keys[LK_KEY_CTRL] = FALSE;
                lk_push(LK_KEY_UP);
            }
            mips_lk201_paste_from_clipboard();
            return;
        }
        if (state == SIM_KEYPRESS_REPEAT && gui)
            return;
    }

    if (key == SIM_KEY_CAPS_LOCK) {
        if (state == SIM_KEYPRESS_REPEAT)
            return;
#if defined(__APPLE__)
        if (state == SIM_KEYPRESS_DOWN) {
            lock_state = TRUE;
            lk_push(LK_KEY_LOCK);
        } else if (state == SIM_KEYPRESS_UP) {
            lock_state = FALSE;
            lk_push(LK_KEY_LOCK);
        }
#else
        if (state == SIM_KEYPRESS_DOWN) {
            lock_state = !lock_state;
            lk_push(LK_KEY_LOCK);
        }
#endif
        return;
    }

    if (key == SIM_KEY_SHIFT_L || key == SIM_KEY_SHIFT_R) {
        t_bool was_down;
        if (state == SIM_KEYPRESS_REPEAT)
            return;
        was_down = (lshift_down || rshift_down);
        if (key == SIM_KEY_SHIFT_L)
            lshift_down = (state == SIM_KEYPRESS_DOWN);
        else
            rshift_down = (state == SIM_KEYPRESS_DOWN);
        if (state == SIM_KEYPRESS_DOWN) {
            if (!was_down) {
                down_keys[LK_KEY_SHIFT] = TRUE;
                last_down_code = LK_KEY_SHIFT;
                lk_push(LK_KEY_SHIFT);
            }
        } else if (state == SIM_KEYPRESS_UP) {
            if (!(lshift_down || rshift_down) && down_keys[LK_KEY_SHIFT]) {
                down_keys[LK_KEY_SHIFT] = FALSE;
                if (div_mode[6] == LK_MODE_UPDOWN)
                    lk_reassert_updown_keys();
            }
        }
        return;
    }

    if (key == SIM_KEY_CTRL_L || key == SIM_KEY_CTRL_R) {
        t_bool was_down;
        if (state == SIM_KEYPRESS_REPEAT)
            return;
        was_down = (lctrl_down || rctrl_down);
        if (key == SIM_KEY_CTRL_L)
            lctrl_down = (state == SIM_KEYPRESS_DOWN);
        else
            rctrl_down = (state == SIM_KEYPRESS_DOWN);
        if (state == SIM_KEYPRESS_DOWN) {
            if (!was_down) {
                down_keys[LK_KEY_CTRL] = TRUE;
                last_down_code = LK_KEY_CTRL;
                lk_push(LK_KEY_CTRL);
            }
        } else if (state == SIM_KEYPRESS_UP) {
            if (!(lctrl_down || rctrl_down) && down_keys[LK_KEY_CTRL]) {
                down_keys[LK_KEY_CTRL] = FALSE;
                if (div_mode[6] == LK_MODE_UPDOWN)
                    lk_reassert_updown_keys();
            }
        }
        return;
    }

    if (key == SIM_KEY_ALT_L || key == SIM_KEY_ALT_R) {
        t_bool was_down;
        if (state == SIM_KEYPRESS_REPEAT)
            return;
        was_down = (lalt_down || ralt_down);
        if (key == SIM_KEY_ALT_L)
            lalt_down = (state == SIM_KEYPRESS_DOWN);
        else
            ralt_down = (state == SIM_KEYPRESS_DOWN);
        if (state == SIM_KEYPRESS_DOWN) {
            if (!was_down) {
                down_keys[LK_KEY_COMPOSE] = TRUE;
                last_down_code = LK_KEY_COMPOSE;
                lk_push(LK_KEY_COMPOSE);
            }
        } else if (state == SIM_KEYPRESS_UP) {
            if (!(lalt_down || ralt_down) && down_keys[LK_KEY_COMPOSE]) {
                down_keys[LK_KEY_COMPOSE] = FALSE;
                if (div_mode[5] == LK_MODE_UPDOWN)
                    lk_reassert_updown_keys();
            }
        }
        return;
    }

    code = sim_key_to_lk201(key);
    if (code == 0u)
        return;

    div = lk201_key_div(code);
    mode = div_mode[div];

    if (state == SIM_KEYPRESS_DOWN) {
        down_keys[code] = TRUE;
        last_down_code = code;
        lk_push(code);
    } else if (state == SIM_KEYPRESS_REPEAT) {
        if (mode == LK_MODE_AUTODOWN) {
            if (last_down_code == code)
                lk_push(LK_KEY_REPEAT);
            else {
                last_down_code = code;
                lk_push(code);
            }
        }
    } else if (state == SIM_KEYPRESS_UP) {
        down_keys[code] = FALSE;
        if (mode == LK_MODE_UPDOWN)
            lk_reassert_updown_keys();
    }
}
#endif

void mips_lk201_poll_video(t_bool *fullscreen_wanted)
{
#ifdef USE_SIM_VIDEO
    SIM_KEY_EVENT kev;
    SIM_MOUSE_EVENT mev;

    while (vid_poll_kb(&kev) == SCPE_OK) {
        if (mips_fb_hotkey_check(&lk_fs_hotkey, &kev, fullscreen_wanted))
            continue;
        mips_lk201_key_event(kev.key, kev.state);
    }

    mips_lk201_paste_tick();

    while (vid_poll_mouse(&mev) == SCPE_OK) {
        if (vs_stream) {
            int32 dx = mev.x_rel;
            int32 dy = mev.y_rel;
            uint8 b0 = 0x80u;
            if (dx >= 0) b0 |= 0x10u;
            if (dy <= 0) b0 |= 0x08u;
            if (mev.b1_state) b0 |= 0x04u;
            if (mev.b2_state) b0 |= 0x02u;
            if (mev.b3_state) b0 |= 0x01u;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            if (dx > 127) dx = 127;
            if (dy > 127) dy = 127;
            vs_push(b0);
            vs_push((uint8)dx);
            vs_push((uint8)dy);
        }
    }
#endif
}
