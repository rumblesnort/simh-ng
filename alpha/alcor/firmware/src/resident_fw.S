; resident_fw.S: Alcor Resident Low-RAM PALcode & SRM Console Image (Base PA 0x010000)
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

    .include "../../../PALcode/include/ev5_ipr.inc"
    .include "../../../PALcode/include/alpha_pal_arch.inc"
    .include "../include/alcor_hw.inc"

    .org SRM_RESIDENT_PA
    .include "../../../PALcode/src/pal_console.S"
    .include "../../../PALcode/src/pal_osf1.S"
    .include "../../../PALcode/include/pal_board_alcor.inc"
    .include "../../../PALcode/src/pal_vms.S"
    .include "entry_resident.S"
    .include "alcor_srm.S"
