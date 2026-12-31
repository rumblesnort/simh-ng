; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * entry_srom.S - Clipper SROM entry point (runs in PALmode at PA 0x10000)
;  */

        .include "../../../PALcode/include/ev6_ipr.inc"
        .include "../include/clipper_hw.inc"

        .text
        .globl  _srom_entry
_srom_entry:
        ; /* Set PAL_BASE = PAL_BASE_PA (0x20000) */
        lda     $1, 2($31)
        sll     $1, 16, $1
        hw_mtpr $1, EV6_PAL_BASE

        ; /* Enable 43-bit KSEG superpage in M_CTL (SPE_43 = 0x04) */
        lda     $1, MCTL_SPE_43($31)
        hw_mtpr $1, EV6_M_CTL

        ; /* Enable SDE (bit 20) + FEN (bit 2) in I_CTL */
        lda     $1, 0x10($31)
        sll     $1, 16, $1
        bis     $1, 0x04, $1
        hw_mtpr $1, EV6_I_CTL

        ; /* Clear VA_CTL and set Kernel Mode */
        hw_mtpr $31, EV6_VA_CTL
        hw_mtpr $31, EV6_CM

        ; /* Jump to resident firmware */
        br      $31, _resident_entry
