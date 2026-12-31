; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * ev6_ipr.inc - Alpha 21264 (EV6) Internal Processor Registers and PAL vectors
;  *
;  * Clean-room definitions based on:
;  * - Alpha 21264/EV67 Hardware Reference Manual (DS-0027B-TE), Table 5-1 & 5-2
;  */

        ; /* EV6 IPR indices (8-bit, encoded in bits [15:8] of HW_MFPR/HW_MTPR) */
        .equ    EV6_ITB_TAG,        0x00
        .equ    EV6_ITB_PTE,        0x01
        .equ    EV6_ITB_IAP,        0x02
        .equ    EV6_ITB_IA,         0x03
        .equ    EV6_ITB_IS,         0x04
        .equ    EV6_EXC_ADDR,       0x06
        .equ    EV6_IVA_FORM,       0x07
        .equ    EV6_CM,             0x09
        .equ    EV6_IER,            0x0A
        .equ    EV6_IER_CM,         0x0B
        .equ    EV6_SIRR,           0x0C
        .equ    EV6_ISUM,           0x0D
        .equ    EV6_HW_INT_CLR,     0x0E
        .equ    EV6_EXC_SUM,        0x0F
        .equ    EV6_PAL_BASE,       0x10
        .equ    EV6_I_CTL,          0x11
        .equ    EV6_IC_FLUSH_ASM,   0x12
        .equ    EV6_IC_FLUSH,       0x13
        .equ    EV6_PCTR_CTL,       0x14
        .equ    EV6_CLR_MAP,        0x15
        .equ    EV6_I_STAT,         0x16
        .equ    EV6_SLEEP,          0x17
        .equ    EV6_EXC_MASK,       0x18
        .equ    EV6_DTB_TAG0,       0x20
        .equ    EV6_DTB_PTE0,       0x21
        .equ    EV6_DTB_IS0,        0x24
        .equ    EV6_DTB_ASN0,       0x25
        .equ    EV6_DTB_ALTMODE,    0x26
        .equ    EV6_MM_STAT,        0x27
        .equ    EV6_M_CTL,          0x28
        .equ    EV6_DC_CTL,         0x29
        .equ    EV6_DC_STAT,        0x2A
        .equ    EV6_C_DATA,         0x2B
        .equ    EV6_C_SHFT,         0x2C
        .equ    EV6_PCTX,           0x5F    ; /* All fields: ASN|ASTER|ASTRR|PPCE|FPE */
        .equ    EV6_DTB_TAG1,       0xA0
        .equ    EV6_DTB_PTE1,       0xA1
        .equ    EV6_DTB_IAP,        0xA2
        .equ    EV6_DTB_IA,         0xA3
        .equ    EV6_DTB_IS1,        0xA4
        .equ    EV6_DTB_ASN1,       0xA5
        .equ    EV6_CC,             0xC0
        .equ    EV6_CC_CTL,         0xC1
        .equ    EV6_VA,             0xC2
        .equ    EV6_VA_FORM,        0xC3
        .equ    EV6_VA_CTL,         0xC4

        ; /* EV6 PAL entry offsets ([EV6HRM] Table 5-2) */
        .equ    PALO_RESET,         0x0000
        .equ    PALO_IACV,          0x0080
        .equ    PALO_INTR,          0x0100
        .equ    PALO_ITBM,          0x0180
        .equ    PALO_DTBM_S,        0x0200
        .equ    PALO_DTBM_D3,       0x0280
        .equ    PALO_DTBM_D4,       0x0300
        .equ    PALO_ALGN,          0x0380
        .equ    PALO_DFLT,          0x0400
        .equ    PALO_MCHK,          0x0480
        .equ    PALO_RSVI,          0x0500
        .equ    PALO_TRAP,          0x0580
        .equ    PALO_FDIS,          0x0600
        .equ    PALO_CALLPR,        0x2000
        .equ    PALO_CALLUNPR,      0x3000

        ; /* I_CTL bits */
        .equ    ICTL_SPCE,          0x00000010
        .equ    ICTL_IC_EN,         0x00000006
        .equ    ICTL_SDE,           0x00100000
        .equ    ICTL_VA_48,         0x40000000

        ; /* M_CTL bits */
        .equ    MCTL_SPE_32,        0x00000002
        .equ    MCTL_SPE_43,        0x00000004
        .equ    MCTL_SPE_48,        0x00000006
