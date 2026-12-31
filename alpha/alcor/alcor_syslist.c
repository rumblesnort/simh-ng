/* alcor_syslist.c: Alpha device list for Alcor (AlphaStation 500/600 KN20AA)

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_defs.h"

extern DEVICE cpu_dev;
extern DEVICE tlb_dev;
extern DEVICE ev5pal_dev;
extern DEVICE bcache_dev;
extern DEVICE cia_dev;
extern DEVICE isa_dev;
extern DEVICE rtc_dev;
extern DEVICE tti_dev;
extern DEVICE com2_dev;
extern DEVICE rom_dev;
extern DEVICE dka_dev;
extern DEVICE tu_dev;
extern DEVICE tz_dev;
extern DEVICE fd_dev;
extern DEVICE kbd_dev;
extern DEVICE vga_dev;
extern DEVICE hostfs_dev;
extern DEVICE mser_dev;

char sim_name[] = "Alcor";

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &ev5pal_dev,
    &bcache_dev,
    &cia_dev,
    &isa_dev,
    &rtc_dev,
    &tti_dev,
    &com2_dev,
    &rom_dev,
    &dka_dev,
    &tu_dev,
    &tz_dev,
    &fd_dev,
    &kbd_dev,
    &vga_dev,
    &hostfs_dev,
    &mser_dev,
    NULL
    };
