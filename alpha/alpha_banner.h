/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_banner.h: Dynamic Clean-Room Firmware Boot Banner (FB-021) */

#ifndef ALPHA_BANNER_H_
#define ALPHA_BANNER_H_ 0

#include "sim_defs.h"

/* Reset one-shot guard so the next boot emits a fresh banner. */
void alpha_banner_reset (void);

/* Emit the dynamic clean-room boot banner once per boot from live state. */
void alpha_banner_maybe_print (void);

/* Force immediate emission (used by diagnostics/smoke tests if needed). */
void alpha_banner_print (void);

/* Read-only state getters implemented in peripheral/board modules. */
t_bool alpha_vga_enabled (void);
const char *alpha_vga_model_desc (void);
t_bool alpha_vga_is_graphics_console (void);
t_bool alpha_tulip_get_mac (uint8 out[6]);
#ifdef ALPHA_DEC3000
t_bool alpha_dec3000_get_ln_mac (uint8 out[6]);
t_bool alpha_dec3000_cfb_enabled (void);
#endif
#if !defined(ALPHA_CLIPPER) && !defined(ALPHA_ALCOR) && !defined(ALPHA_DEC3000) && !defined(ALPHA_TURBOLASER)
t_bool alpha_miata_is_arc (void);
#endif

#endif
