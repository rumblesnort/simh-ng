; dec3000_hw.inc: DEC 3000 (KN15AA) Hardware & HWRPB Definitions
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

.equ FW_BASE_PA,        0x00010000
.equ SRM_RESIDENT_PA,   0x00010000
.equ PAL_CONS_BASE,     0x00010000
.equ PAL_OSF_BASE,      0x00014000
.equ PAL_VMS_BASE,      0x00018000
.equ HWRPB_PA,          0x80000
.equ L1PT_PA,           0x84000
.equ L2PT_PA,           0x86000
.equ L3_HWRPB_PA,       0x88000
.equ L3_BOOT_PA,        0x8A000
.equ BITMAP_PA,         0x90000

; KN15AA SCC0 Ch B (COMM1) at 0x1F0200000 (Sparse)
.equ DEC3000_SCC0_B,    0x00000001F0200000
.equ PYXIS_INT_BASE,    0x00000001D4800000
.equ PYXIS_INT_REQ,     0x000
.equ PYXIS_INT_MASK,    0x000
.equ PYXIS_RTC_SPARSE_BASE, 0x00000001F0400000
.equ RTC_REG_C,         0x0C
