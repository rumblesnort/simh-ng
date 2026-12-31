/* dec3000_syslist.c: DEC 3000 (KN15AA) device list

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_defs.h"

char sim_name[] = "DEC3000";

extern DEVICE cpu_dev;
extern DEVICE ev5pal_dev;
extern DEVICE dec3000_dev;
extern DEVICE rtc_dev;
extern DEVICE tti_dev;
extern DEVICE dka_dev;
extern DEVICE ln_dev;
extern DEVICE cfb_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &ev5pal_dev,
    &dec3000_dev,
    &rtc_dev,
    &tti_dev,
    &dka_dev,
    &ln_dev,
    &cfb_dev,
    &hostfs_dev,
    NULL
    };
