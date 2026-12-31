/* mips_sleep.h: Shared demand-driven peripheral sleep helpers (FB-029)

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
*/

#ifndef MIPS_SLEEP_H
#define MIPS_SLEEP_H

#include <stdio.h>
#include <stdlib.h>

/* [FB-029] Demand-driven peripheral sleep cadences */
#define MIPS_SLEEP_ACTIVE_US          16667u   /* ~60 Hz active refresh / serial */
#define MIPS_SLEEP_IDLE_GUI_US        50000u   /* ~20 Hz idle GUI / serial */
#define MIPS_SLEEP_IDLE_HEADLESS_US   200000u  /* ~5 Hz idle headless framebuffer */
#define MIPS_SLEEP_AUDIO_IDLE_MS      2000u    /* Pause SDL2 audio after 2s silence */
#define MIPS_SLEEP_FB_IDLE_MS         1500u    /* Drop FB rate after 1.5s quiet */
#define MIPS_SLEEP_SER_IDLE_MS        2000u    /* Drop serial rate after 2s quiet */
#define MIPS_SLEEP_NIC_MIN_US         2000u    /* 2 ms active NIC poll */
#define MIPS_SLEEP_NIC_MAX_US         20000u   /* 20 ms idle NIC poll cap */

static inline int mips_periph_sleep_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SIMH_PERIPH_SLEEP");
        cached = (env != NULL && env[0] == '0') ? 0 : 1;
    }
    return cached;
}

static inline int mips_sleep_trace_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SIMH_SLEEP_TRACE");
        cached = (env != NULL && env[0] == '1') ? 1 : 0;
    }
    return cached;
}

static inline void mips_sleep_trace(const char *msg)
{
    if (mips_sleep_trace_enabled()) {
        fprintf(stderr, "[SLEEP] %s\n", msg);
        fflush(stderr);
    }
}

/* Exponential NIC poll backoff: 2ms -> 4ms -> 8ms -> 16ms -> 20ms cap */
static inline uint32 mips_sleep_nic_backoff(uint32 cur_us)
{
    if (cur_us < MIPS_SLEEP_NIC_MIN_US)
        return MIPS_SLEEP_NIC_MIN_US;
    if (cur_us >= MIPS_SLEEP_NIC_MAX_US)
        return MIPS_SLEEP_NIC_MAX_US;
    {
        uint32 next = cur_us * 2u;
        return (next > MIPS_SLEEP_NIC_MAX_US) ? MIPS_SLEEP_NIC_MAX_US : next;
    }
}

/* Shared framebuffer adaptive refresh state machine (FB-029 §2.2) */
typedef struct {
    uint32 last_act_ms;
    int    state; /* 0 = active (60Hz), 1 = idle-gui (20Hz), 2 = idle-headless (5Hz) */
} MipsFbSleep;

static inline void mips_fb_sleep_reset(MipsFbSleep *s)
{
    s->last_act_ms = sim_os_msec();
    s->state = 0;
}

static inline uint32 mips_fb_sleep_next_us(MipsFbSleep *s, const char *tag,
                                           t_bool vid_open, t_bool active_now)
{
    uint32 now_ms, us;
    int next_state;
    char msg[96];

    if (!mips_periph_sleep_enabled())
        return MIPS_SLEEP_ACTIVE_US;

    now_ms = sim_os_msec();
    if (active_now || s->last_act_ms == 0u)
        s->last_act_ms = now_ms;

    if (active_now || (now_ms - s->last_act_ms < MIPS_SLEEP_FB_IDLE_MS)) {
        next_state = 0;
        us = MIPS_SLEEP_ACTIVE_US;
    } else if (vid_open) {
        next_state = 1;
        us = MIPS_SLEEP_IDLE_GUI_US;
    } else {
        next_state = 2;
        us = MIPS_SLEEP_IDLE_HEADLESS_US;
    }

    if (next_state != s->state) {
        static const char *const names[3] = { "active", "idle-gui", "idle-headless" };
        snprintf(msg, sizeof(msg), "%s %s -> %s (%uus)",
                 tag, names[s->state], names[next_state], us);
        mips_sleep_trace(msg);
        s->state = next_state;
    }
    return us;
}

#endif /* MIPS_SLEEP_H */
