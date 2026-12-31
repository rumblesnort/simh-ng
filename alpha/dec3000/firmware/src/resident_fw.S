; resident_fw.S: DEC 3000 (KN15AA) Resident SRM & PALcode Image
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

.include "../../../PALcode/include/ev5_ipr.inc"
.include "../../../PALcode/include/alpha_pal_arch.inc"
.include "../include/dec3000_hw.inc"

.org SRM_RESIDENT_PA
_fw_base:
.include "../../../PALcode/src/pal_console.S"

.align 13
_osf1_pal_base:
.include "../../../PALcode/src/pal_osf1.S"
.include "../../../PALcode/include/pal_board_dec3000.inc"

.align 13
_vms_pal_base:
.include "../../../PALcode/src/pal_vms.S"

.align 12
.include "entry_resident.S"
.include "dec3000_srm.S"
