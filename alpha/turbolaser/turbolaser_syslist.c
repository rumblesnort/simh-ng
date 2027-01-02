/* turbolaser_syslist.c: Device list for DEC AlphaServer 8200 / 8400 (TurboLaser)

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "turbolaser_defs.h"

extern DEVICE cpu_dev;
extern DEVICE tlb_dev;
extern DEVICE ev5pal_dev;
extern DEVICE bcache_dev;
extern DEVICE tlsb_dev;
extern DEVICE dwlpb_dev;
extern DEVICE gbus_dev;
extern DEVICE rtc_dev;
extern DEVICE tti_dev;
extern DEVICE rom_dev;
extern DEVICE dka_dev;
extern DEVICE tz_dev;
extern DEVICE sym_dev;
extern DEVICE symt_dev;
extern DEVICE tu_dev;
extern DEVICE hostfs_dev;
extern DEVICE mser_dev;

char sim_name[] = "TurboLaser";

/* Headless datacenter server (AlphaServer 8200 / 8400): no TGA/VGA required. */
DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &ev5pal_dev,
    &bcache_dev,
    &tlsb_dev,
    &dwlpb_dev,
    &gbus_dev,
    &rtc_dev,
    &tti_dev,
    &rom_dev,
    &dka_dev,
    &tz_dev,
    &sym_dev,
    &symt_dev,
    &tu_dev,
    &hostfs_dev,
    &mser_dev,
    NULL
    };
