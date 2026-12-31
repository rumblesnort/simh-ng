/* clipper_syslist.c: Alpha device list for Clipper (AlphaServer ES40/DS20/DP264)

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_defs.h"

extern DEVICE cpu_dev;
extern DEVICE tlb_dev;
extern DEVICE ev6pal_dev;
extern DEVICE tsunami_dev;
extern DEVICE isa_dev;
extern DEVICE rtc_dev;
extern DEVICE tti_dev;
extern DEVICE com2_dev;
extern DEVICE rom_dev;
extern DEVICE dka_dev;
extern DEVICE tu_dev;
extern DEVICE tz_dev;
extern DEVICE fd_dev;
extern DEVICE ide_dev;
extern DEVICE sb_dev;
extern DEVICE kbd_dev;
extern DEVICE vga_dev;
extern DEVICE kz_dev;
extern DEVICE hsz_dev;
extern DEVICE hostfs_dev;
extern DEVICE mser_dev;
extern DEVICE sym_dev;
extern DEVICE symt_dev;

char sim_name[] = "Clipper";

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &ev6pal_dev,
    &tsunami_dev,
    &isa_dev,
    &rtc_dev,
    &tti_dev,
    &com2_dev,
    &rom_dev,
    &dka_dev,
    &tu_dev,
    &tz_dev,
    &fd_dev,
    &ide_dev,
    &sb_dev,
    &kbd_dev,
    &vga_dev,
    &kz_dev,
    &hsz_dev,
    &hostfs_dev,
    &mser_dev,
    &sym_dev,
    &symt_dev,
    NULL
    };
