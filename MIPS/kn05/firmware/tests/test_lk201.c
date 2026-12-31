/* test_lk201.c: Standalone unit test for DEC LK201 protocol & paste queue
 *
 * Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define USE_SIM_VIDEO 1
#include "sim_video.h"

t_stat vid_poll_kb(SIM_KEY_EVENT *ev)
{
    (void)ev;
    return SCPE_EOF;
}

t_stat vid_poll_mouse(SIM_MOUSE_EVENT *ev)
{
    (void)ev;
    return SCPE_EOF;
}

#include "mips_lk201.c"
#undef fprintf

static size_t drain_kbd(uint8 *out, size_t max_len)
{
    size_t n = 0;
    uint8 b = 0;
    while (n < max_len && mips_lk201_kbd_pop(&b))
        out[n++] = b;
    return n;
}

static void assert_seq(const char *label, const uint8 *got, size_t got_n,
                       const uint8 *exp, size_t exp_n)
{
    if (got_n != exp_n || memcmp(got, exp, exp_n) != 0) {
        size_t i;
        fprintf(stderr, "[FAIL] %s: got %zu bytes [", label, got_n);
        for (i = 0; i < got_n; i++)
            fprintf(stderr, "%s0x%02X", i ? ", " : "", got[i]);
        fprintf(stderr, "], expected %zu bytes [", exp_n);
        for (i = 0; i < exp_n; i++)
            fprintf(stderr, "%s0x%02X", i ? ", " : "", exp[i]);
        fprintf(stderr, "]\n");
        assert(0);
    }
}

static void test_held_shift_autodown(void)
{
    uint8 got[32];
    size_t n;
    const uint8 exp[] = { 0xAE, 0xC2, 0xD9, 0xCE, 0xC0, 0xC5, 0xCB, 0xB3 };

    mips_lk201_reset();
    mips_lk201_key_event(SIM_KEY_SHIFT_L, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_A, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_A, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_B, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_B, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_C, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_C, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_1, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_1, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_2, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_2, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_3, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_3, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_SHIFT_L, SIM_KEYPRESS_UP);

    n = drain_kbd(got, sizeof(got));
    assert_seq("held_shift_autodown", got, n, exp, sizeof(exp));
}

static void test_updown_and_dual_shift_ctrl(void)
{
    uint8 got[32];
    size_t n;
    /* LK_CMD_MODE(LK_UPDOWN=3, div=1) => (1 << 3) | (3 << 1) | 0x80 = 0x8E */
    const uint8 exp_updown[] = { 0xAE, 0xC2, 0xB3, 0xAE, 0xD9, 0xB3, 0xAE, 0xB3 };
    const uint8 exp_dual[]   = { 0xAE, 0xC2, 0xB3 };
    const uint8 exp_ctrl[]   = { 0xAF, 0xDD, 0xB3 };

    mips_lk201_reset();
    mips_lk201_kbd_tx(0x8Eu);
    mips_lk201_key_event(SIM_KEY_SHIFT_L, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_A, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_A, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_B, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_B, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_SHIFT_L, SIM_KEYPRESS_UP);
    n = drain_kbd(got, sizeof(got));
    assert_seq("updown_reassert_shift", got, n, exp_updown, sizeof(exp_updown));

    mips_lk201_reset();
    mips_lk201_key_event(SIM_KEY_SHIFT_L, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_SHIFT_R, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_A, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_A, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_SHIFT_L, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_SHIFT_R, SIM_KEYPRESS_UP);
    n = drain_kbd(got, sizeof(got));
    assert_seq("dual_shift", got, n, exp_dual, sizeof(exp_dual));

    mips_lk201_reset();
    mips_lk201_key_event(SIM_KEY_CTRL_L, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_H, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_H, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_CTRL_L, SIM_KEYPRESS_UP);
    n = drain_kbd(got, sizeof(got));
    assert_seq("ctrl_h", got, n, exp_ctrl, sizeof(exp_ctrl));
}

static void test_capslock_and_delete(void)
{
    uint8 got[16];
    size_t n;
#if defined(__APPLE__)
    const uint8 exp_caps[] = { 0xB0, 0xB0 };
#else
    const uint8 exp_caps[] = { 0xB0 };
#endif
    const uint8 exp_del[]  = { 0xBC, 0xBC };

    mips_lk201_reset();
    mips_lk201_key_event(SIM_KEY_CAPS_LOCK, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_CAPS_LOCK, SIM_KEYPRESS_UP);
    n = drain_kbd(got, sizeof(got));
    assert_seq("caps_lock", got, n, exp_caps, sizeof(exp_caps));

    mips_lk201_reset();
    mips_lk201_key_event(SIM_KEY_BACKSPACE, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_BACKSPACE, SIM_KEYPRESS_UP);
    mips_lk201_key_event(SIM_KEY_DELETE, SIM_KEYPRESS_DOWN);
    mips_lk201_key_event(SIM_KEY_DELETE, SIM_KEYPRESS_UP);
    n = drain_kbd(got, sizeof(got));
    assert_seq("backspace_delete", got, n, exp_del, sizeof(exp_del));
}

static void test_paste_queue(void)
{
    uint8 got[64];
    size_t n = 0;
    int i;
    const uint8 exp[] = {
        0xAE, 0xC2, 0xB3, /* 'A' */
        0xD9,             /* 'b' */
        0xCE,             /* 'c' */
        0xD4,             /* ' ' */
        0xC0,             /* '1' */
        0xC5,             /* '2' */
        0xCB,             /* '3' */
        0xAE, 0xC0, 0xB3, /* '!' */
        0xBD              /* '\n' */
    };
    char long_paste[201];
    size_t total_popped = 0;

    mips_lk201_reset();
    mips_lk201_paste_text("Abc 123!\n");
    for (i = 0; i < 16; i++) {
        mips_lk201_paste_tick();
        n += drain_kbd(got + n, sizeof(got) - n);
    }
    assert_seq("paste_abc_123", got, n, exp, sizeof(exp));

    /* Backpressure / FIFO overflow test: 200 'a' chars, draining only 2 bytes/tick */
    mips_lk201_reset();
    memset(long_paste, 'a', 200);
    long_paste[200] = '\0';
    mips_lk201_paste_text(long_paste);
    for (i = 0; i < 300; i++) {
        uint8 b;
        int j;
        mips_lk201_paste_tick();
        assert(lk_cnt <= LK_Q_SIZE);
        for (j = 0; j < 2 && mips_lk201_kbd_pop(&b); j++) {
            assert(b == 0xC2u);
            total_popped++;
        }
    }
    assert(total_popped == 200u);
}

int main(void)
{
    test_held_shift_autodown();
    test_updown_and_dual_shift_ctrl();
    test_capslock_and_delete();
    test_paste_queue();
    printf("[PASS] All LK201 protocol, Delete/Backspace, and paste tests PASSED!\n");
    return 0;
}
