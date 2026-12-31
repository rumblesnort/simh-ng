; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * clipper_fw.S - Top-level Clipper Firmware Image (SROM + Resident + EV6 PALcode)
;  */

        .text
        .include "entry_srom.S"
        .include "entry_resident.S"
        .include "resident_fw.S"
        .include "clipper_srm.S"

        ; /* Pad to offset 0x10000 (PA 0x20000 = PAL_BASE_PA) and embed OSF/1 PALcode */
        .org    0x20000
        .incbin "../build/pal_ev6_osf1.bin"

        ; /* Embed OpenVMS EV6 PALcode at PA 0x28000 (32 KB aligned) */
        .org    0x28000
        .incbin "../build/pal_ev6_vms.bin"
