/* x86_sleep.h: Demand-driven peripheral sleep helpers (FB-029)

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#ifndef X86_SLEEP_H_
#define X86_SLEEP_H_

#include <stdio.h>
#include <stdlib.h>
#include "sim_defs.h"

#define X86_SLEEP_AUDIO_PAUSE_MS      2000u
#define X86_SLEEP_AUDIO_CHECK_US      250000u  /* 4 Hz drain check while unpaused & DMA stopped */

#define X86_SLEEP_FB_ACTIVE_MS        1500u
#define X86_SLEEP_FB_ACTIVE_US        16667u   /* ~60 Hz */
#define X86_SLEEP_FB_IDLE_GUI_US      50000u   /* ~20 Hz */
#define X86_SLEEP_FB_IDLE_HEADLESS_US 200000u  /* ~5 Hz */

#define X86_SLEEP_NIC_ACTIVE_US       2000u    /* 2 ms */
#define X86_SLEEP_NIC_MAX_US          20000u   /* 20 ms cap */

#define X86_SLEEP_SER_ACTIVE_MS       2000u
#define X86_SLEEP_SER_ACTIVE_US       16667u   /* ~60 Hz */
#define X86_SLEEP_SER_IDLE_US         50000u   /* ~20 Hz */
#define X86_SLEEP_MSER_ACTIVE_US      16667u   /* ~60 Hz */
#define X86_SLEEP_MSER_IDLE_US        50000u   /* ~20 Hz */

static inline t_bool x86_periph_sleep_enabled (void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *e = getenv ("SIMH_PERIPH_SLEEP");
        cached = (e != NULL && e[0] == '0' && e[1] == '\0') ? 0 : 1;
    }
    return cached != 0;
}

static inline t_bool x86_sleep_trace_enabled (void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *e = getenv ("SIMH_SLEEP_TRACE");
        cached = (e != NULL && e[0] == '1' && e[1] == '\0') ? 1 : 0;
    }
    return cached != 0;
}

#define X86_SLEEP_TRACE(fmt, ...) do { \
    if (x86_sleep_trace_enabled ()) { \
        fprintf (stderr, "[SLEEP] " fmt "\n", ##__VA_ARGS__); \
        fflush (stderr); \
    } \
} while (0)

static inline uint32 x86_sleep_nic_backoff (uint32 cur_us)
{
    if (cur_us < 2000u)
        return 2000u;
    if (cur_us < 4000u)
        return 4000u;
    if (cur_us < 8000u)
        return 8000u;
    return X86_SLEEP_NIC_MAX_US;
}

#endif /* X86_SLEEP_H_ */
