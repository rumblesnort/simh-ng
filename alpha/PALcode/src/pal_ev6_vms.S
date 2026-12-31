; /*
;  * pal_ev6_vms.S - Clean-room Alpha 21264 (EV6) OpenVMS PALcode
;  *
;  * Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
;  * SPDX-License-Identifier: BSD-3-Clause
;  *
;  * Clean-room implementation based on:
;  * - [AARM3]  Alpha Architecture Reference Manual, 3rd Ed. (EC-QD2KC-TE), Part II-A
;  * - [EV6HRM] Alpha 21264/EV67 Hardware Reference Manual (DS-0027B-TE), Ch. 2 & 5
;  */

        .include "../include/alpha_pal_arch.inc"
        .include "../include/ev6_ipr.inc"

        .equ    VMS_SCR_OFF,        0x1000
        .equ    VMS_SCR_PS,         0x00
        .equ    VMS_SCR_SCBB,       0x08
        .equ    VMS_SCR_PCBB,       0x10
        .equ    VMS_SCR_PTBR,       0x18
        .equ    VMS_SCR_KSP,        0x20
        .equ    VMS_SCR_ESP,        0x28
        .equ    VMS_SCR_SSP,        0x30
        .equ    VMS_SCR_USP,        0x38
        .equ    VMS_SCR_PRBR,       0x40
        .equ    VMS_SCR_MCES,       0x48
        .equ    VMS_SCR_WHAMI,      0x50
        .equ    VMS_SCR_UNIQUE,     0x58
        .equ    VMS_SCR_VPTB,       0x60
        .equ    VMS_SCR_VIRBND,     0x68
        .equ    VMS_SCR_SYSPTBR,    0x70
        .equ    VMS_SCR_DATFX,      0x78
        .equ    VMS_SCR_TMP0,       0x80    ; /* SCB offset */
        .equ    VMS_SCR_TMP1,       0x88    ; /* target IPL */
        .equ    VMS_SCR_TMP2,       0x90    ; /* target mode | IP(4) */
        .equ    VMS_SCR_TMP3,       0x98    ; /* caller PC */
        .equ    VMS_SCR_TMP4,       0xA0    ; /* SPA */
        .equ    VMS_SCR_TMP5,       0xA8    ; /* has_r4_r5 */
        .equ    VMS_SCR_TMP6,       0xB0    ; /* fault R4 */
        .equ    VMS_SCR_TMP7,       0xB8    ; /* fault R5 */
        .equ    VMS_SCR_TMP8,       0xC0    ; /* scratch / PA */
        .equ    VMS_SCR_TMP9,       0xC8    ; /* scratch */
        .equ    VMS_SCR_TMP10,      0xD0    ; /* scratch */
        .equ    VMS_SCR_TMP11,      0xD8    ; /* scratch */
        .equ    VMS_SCR_REI_R4,     0xE0
        .equ    VMS_SCR_REI_R5,     0xE8
        .equ    VMS_SCR_REI_R6,     0xF0
        .equ    VMS_SCR_REI_R7,     0xF8
        .equ    VMS_SCR_REI_R2,     0x100
        .equ    VMS_SCR_REI_R3,     0x108
        .equ    VMS_SCR_REI_PC,     0x110
        .equ    VMS_SCR_REI_PS,     0x118
        .equ    VMS_SCR_ALGN_VA,    0x120
        .equ    VMS_SCR_ALGN_MM,    0x128
        .equ    VMS_SCR_ALGN_SZ,    0x130
        .equ    VMS_SCR_ALGN_PALO,  0x138
        .equ    VMS_SCR_ALGN_PAHI,  0x140
        .equ    VMS_SCR_ALGN_VAL,   0x148
        .equ    VMS_SCR_ALGN_R0,    0x150
        .equ    VMS_SCR_ALGN_R1,    0x158
        .equ    VMS_SCR_ALGN_R2,    0x160
        .equ    VMS_SCR_ALGN_R3,    0x168
        .equ    VMS_SCR_ALGN_ICTL,  0x170
        .equ    VMS_SCR_AMOV_A4,    0x178
        .equ    VMS_SCR_AMOV_A5,    0x180
        .equ    VMS_SCR_VA_RW,      0x188
        .equ    VMS_SCR_VA_NOBACK,  0x190
        .equ    VMS_SCR_VA_PTE,     0x198
        .equ    VMS_SCR_OLD_SP,     0x1A0
        .equ    VMS_SCR_SCC_STATE,  0x1A8

        .equ    RTC_REG_C,          0x0C

        .text
        .org    0x0000

; /* ======================================================================
;  * Hardware Trap & Interrupt Entry Vectors (0x0000 .. 0x0600)
;  * ====================================================================== */

        .org    PALO_RESET
vms_reset:
        hw_ret_stall ($26)

        .org    PALO_IACV
vms_iacv:
        br      $31, vms_iaccv_handler

        .org    PALO_INTR
vms_intr:
        br      $31, vms_intr_handler

        .org    PALO_ITBM
vms_itbm:
        br      $31, vms_itbm_handler

        .org    PALO_DTBM_S
vms_dtbm_s:
        br      $31, vms_dtbm_handler

        .org    PALO_DTBM_D3
vms_dtbm_d3:
        br      $31, vms_dtbm_handler

        .org    PALO_DTBM_D4
vms_dtbm_d4:
        br      $31, vms_dtbm_handler

        .org    PALO_ALGN
vms_algn:
        br      $31, vms_algn_handler

        .org    PALO_DFLT
vms_dflt:
        br      $31, vms_dflt_handler

        .org    PALO_MCHK
vms_mchk:
        lda     $4, SCB_MCHK($31)
        lda     $5, 31($31)
        br      $31, vms_post_scb_kernel

        .org    PALO_RSVI
vms_rsvi:
        lda     $4, SCB_RSVI($31)
        br      $31, vms_post_scb_same_ipl

        .org    PALO_TRAP
vms_trap:
        hw_mfpr $5, EV6_EXC_SUM
        hw_mfpr $6, EV6_EXC_MASK
        hw_mtpr $31, EV6_EXC_SUM
        lda     $4, SCB_ARITH($31)
        br      $31, vms_post_scb_fault_same_ipl

        .org    PALO_FDIS
vms_fdis:
        lda     $4, SCB_FDIS($31)
        br      $31, vms_post_scb_same_ipl

; /* ======================================================================
;  * Core VMS PAL Helpers (0x0640 .. 0x0FFF)
;  * ====================================================================== */
        .org    0x0640

; /* Apply VMS IPL in $4 (0..31) to EV6_IER; clobbers $4, $5, $7; returns via $20 */
vms_apply_ipl:
        and     $4, 0x1F, $4
        cmplt   $4, 23, $5
        beq     $5, 9f                  ; /* IPL 23..31: mask all */
        ; /* EI[3:0] mask: bit 29..32 = (0x1E0000000 << max(0, ipl-19)) & 0x1E0000000 */
        lda     $5, 0x0F($31)
        sll     $5, 29, $5              ; /* EI[3:0] */
        cmplt   $4, 20, $7
        bne     $7, 1f
        subq    $4, 19, $7
        sll     $5, $7, $5
        lda     $7, 0x0F($31)
        sll     $7, 29, $7
        and     $5, $7, $5
        hw_mtpr $5, EV6_IER
        ret     $31, ($20), 1
1:      cmplt   $4, 15, $7
        beq     $7, 2f
        ; /* SI[ipl+1..15] = ((0x7FFF << ipl) & 0x7FFF) << 14 */
        lda     $7, 0x7FFF($31)
        sll     $7, $4, $7
        sll     $7, 49, $7
        srl     $7, 35, $7
        bis     $5, $7, $5
        cmplt   $4, 2, $7
        beq     $7, 2f
        ; /* Enable AST bits <3,4,9,10> = 0x0618 */
        lda     $7, 0x0618($31)
        bis     $5, $7, $5
2:      hw_mtpr $5, EV6_IER
        ret     $31, ($20), 1
9:      hw_mtpr $31, EV6_IER
        ret     $31, ($20), 1

; /* Translate VA in $20 to PA in $21 (clobbers ONLY $21, $22; preserves $4..$7); $23=ret */
vms_pal_va_to_pa:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_st/pq $31, VMS_SCR_VA_RW($21)
        hw_st/pq $31, VMS_SCR_VA_NOBACK($21)
        br      $31, vms_pal_va_to_pa_core

vms_pal_va_to_pa_w:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        lda     $22, 1($31)
        hw_st/pq $22, VMS_SCR_VA_RW($21)
        hw_st/pq $31, VMS_SCR_VA_NOBACK($21)
        br      $31, vms_pal_va_to_pa_core

vms_pal_va_to_pa_algn:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $22, VMS_SCR_ALGN_MM($21)
        and     $22, 1, $22
        hw_st/pq $22, VMS_SCR_VA_RW($21)
        lda     $22, 1($31)
        hw_st/pq $22, VMS_SCR_VA_NOBACK($21)

vms_pal_va_to_pa_core:
        srl     $20, 41, $21
        and     $21, 3, $21
        cmpeq   $21, 2, $22
        bne     $22, 8f                  ; /* 43-bit KSEG */
        sll     $20, 21, $22
        sra     $22, 21, $22
        cmpeq   $22, $20, $22
        beq     $22, vms_pal_fault_acv
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $21, VMS_SCR_PTBR($21)
        beq     $21, vms_pal_fault_acv
        srl     $20, 33, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, 5f
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 23, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, 5f
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 13, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_VA_PTE($22)
        hw_ld/pq $21, VMS_SCR_PS($22)
        srl     $21, 3, $21
        and     $21, 3, $21
        addq    $21, 8, $21             ; /* Read enable bit = 8 + mode */
        hw_ld/pq $22, VMS_SCR_VA_RW($22)
        beq     $22, 2f
        addq    $21, 4, $21             ; /* Write enable bit = 12 + mode */
2:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $22, VMS_SCR_VA_PTE($22)
        srl     $22, $21, $21
        blbc    $21, vms_pal_fault_acv
        blbc    $22, vms_pal_fault_tnv
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $21, VMS_SCR_VA_RW($21)
        bne     $21, 3f
        and     $22, 2, $21             ; /* PTE<FOR> */
        bne     $21, vms_pal_fault_for
        br      $31, 4f
3:      and     $22, 4, $21             ; /* PTE<FOW> */
        bne     $21, vms_pal_fault_fow
4:      srl     $22, 32, $21
        sll     $21, 13, $21
        lda     $22, 0x1FFF($31)
        and     $20, $22, $22
        bis     $21, $22, $21
        ret     $31, ($23), 1
5:      srl     $21, 8, $22
        blbc    $22, vms_pal_fault_acv
        br      $31, vms_pal_fault_tnv
8:      hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $21, VMS_SCR_PS($21)
        srl     $21, 3, $21
        and     $21, 3, $21
        bne     $21, vms_pal_fault_acv
        zapnot  $20, 0x1F, $21          ; /* PA<39:0> = VA<39:0> */
        srl     $20, 40, $22
        and     $22, 1, $22
        sll     $22, 43, $22            ; /* PA<43> = VA<40> (EV6 I/O bit) */
        bis     $21, $22, $21
        ret     $31, ($23), 1
vms_pal_fault_acv:
        lda     $4, SCB_ACV($31)
        br      $31, vms_pal_fault_common
vms_pal_fault_tnv:
        lda     $4, SCB_TNV($31)
        br      $31, vms_pal_fault_common
vms_pal_fault_for:
        lda     $4, SCB_FOR($31)
        br      $31, vms_pal_fault_common
vms_pal_fault_fow:
        lda     $4, SCB_FOW($31)
vms_pal_fault_common:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $22, VMS_SCR_VA_NOBACK($21)
        bne     $22, 9f
        hw_mfpr $22, EV6_EXC_ADDR
        bic     $22, 3, $22
        subq    $22, 4, $22
        hw_mtpr $22, EV6_EXC_ADDR
9:      lda     $5, 0($20)
        hw_ld/pq $6, VMS_SCR_VA_RW($21)
        br      $31, vms_post_scb_fault_same_ipl

; /* Translate kernel stack VA in $20 to PA in $21; HALT on invalid KSP ([AARM3] II-A 6.7) */
vms_pal_va_to_pa_ksp:
        srl     $20, 41, $21
        and     $21, 3, $21
        cmpeq   $21, 2, $22
        bne     $22, 8f                  ; /* 43-bit KSEG */
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $21, VMS_SCR_PTBR($21)
        beq     $21, 9f
        srl     $20, 33, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, 9f
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 23, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, 9f
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 13, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, 9f
        srl     $21, 32, $21
        sll     $21, 13, $21
        lda     $22, 0x1FFF($31)
        and     $20, $22, $22
        bis     $21, $22, $21
        ret     $31, ($23), 1
8:      zapnot  $20, 0x1F, $21          ; /* PA<39:0> = VA<39:0> */
        srl     $20, 40, $22
        and     $22, 1, $22
        sll     $22, 43, $22            ; /* PA<43> = VA<40> (EV6 I/O bit) */
        bis     $21, $22, $21
        ret     $31, ($23), 1
9:      call_pal 0x00

; /* ITLB miss handler */
vms_itbm_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $5, VMS_SCR_PTBR($4)
        beq     $5, 11f
        srl     $6, 33, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, 7f
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $6, 23, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, 7f
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $6, 13, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, 6f
        and     $5, 8, $7               ; /* PTE_FOE */
        bne     $7, 10f
        hw_mtpr $6, EV6_ITB_TAG
        hw_mtpr $5, EV6_ITB_PTE
        hw_ret_stall ($6)
7:      srl     $5, 8, $7
        and     $7, 1, $7
        beq     $7, 11f
        br      $31, 9f
6:      hw_ld/pq $7, VMS_SCR_PS($4)
        srl     $7, 3, $7
        and     $7, 3, $7
        addq    $7, 8, $7
        srl     $5, $7, $7
        and     $7, 1, $7
        beq     $7, 11f
9:      lda     $5, 0($6)
        lda     $6, -1($31)
        lda     $4, SCB_TNV($31)
        br      $31, vms_post_scb_fault_same_ipl
11:     lda     $5, 0($6)
        lda     $6, -1($31)
        lda     $4, SCB_ACV($31)
        br      $31, vms_post_scb_fault_same_ipl
10:     lda     $5, 0($6)
        lda     $6, -1($31)
        lda     $4, SCB_FOE($31)
        br      $31, vms_post_scb_fault_same_ipl

; /* DTLB miss handler */
vms_dtbm_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $20, EV6_VA
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $5, VMS_SCR_PTBR($4)
        beq     $5, 11f
        srl     $20, 33, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, 7f
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $20, 23, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, 7f
        srl     $5, 32, $5
        sll     $5, 13, $5
        srl     $20, 13, $7
        sll     $7, 54, $7
        srl     $7, 54, $7
        s8addq  $7, $5, $5
        hw_ld/pq $5, 0($5)
        blbc    $5, 6f
        hw_mtpr $20, EV6_DTB_TAG0
        hw_mtpr $5, EV6_DTB_PTE0
        hw_ret_stall ($6)
7:      srl     $5, 8, $7
        and     $7, 1, $7
        beq     $7, 11f
        br      $31, 9f
6:      hw_ld/pq $7, VMS_SCR_PS($4)
        srl     $7, 3, $7
        and     $7, 3, $7
        addq    $7, 8, $7
        hw_mfpr $21, EV6_MM_STAT
        and     $21, 1, $21
        sll     $21, 2, $21
        addq    $7, $21, $7
        srl     $5, $7, $7
        and     $7, 1, $7
        beq     $7, 11f
9:      lda     $5, 0($20)
        hw_mfpr $6, EV6_MM_STAT
        and     $6, 1, $6
        lda     $4, SCB_TNV($31)
        br      $31, vms_post_scb_fault_same_ipl
11:     lda     $5, 0($20)
        hw_mfpr $6, EV6_MM_STAT
        and     $6, 1, $6
        lda     $4, SCB_ACV($31)
        br      $31, vms_post_scb_fault_same_ipl

vms_iaccv_handler:
        hw_mfpr $5, EV6_EXC_ADDR
        hw_mtpr $5, EV6_ITB_IS
        lda     $6, -1($31)
        lda     $4, SCB_ACV($31)
        br      $31, vms_post_scb_fault_same_ipl

vms_dflt_handler:
        hw_mfpr $5, EV6_VA
        hw_mtpr $5, EV6_ITB_IS
        hw_mtpr $5, EV6_DTB_IS0
        hw_mfpr $7, EV6_MM_STAT
        and     $7, 1, $6
        and     $7, 2, $4
        bne     $4, 1f
        and     $7, 4, $4
        bne     $4, 2f
        and     $7, 8, $4
        bne     $4, 3f
        lda     $4, SCB_TNV($31)
        br      $31, vms_post_scb_fault_same_ipl
1:      lda     $4, SCB_ACV($31)
        br      $31, vms_post_scb_fault_same_ipl
2:      lda     $4, SCB_FOR($31)
        br      $31, vms_post_scb_fault_same_ipl
3:      lda     $4, SCB_FOW($31)
        br      $31, vms_post_scb_fault_same_ipl

; /* Interrupt handler (EV6_ISUM -> SCB) */
vms_intr_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_ISUM
        srl     $4, 31, $5
        blbs    $5, vms_intr_clk        ; /* EI[2] = RTC clock (IPL 22) */
        srl     $4, 29, $5
        blbs    $5, vms_intr_dev        ; /* EI[0] = Tsunami device (IPL 20) */
        ; /* Check SI[15:2] (bits 28..15) */
        lda     $5, 15($31)
1:      sll     $5, 0, $5
        addq    $5, 13, $7
        srl     $4, $7, $7
        blbs    $7, vms_intr_sw
        subq    $5, 1, $5
        cmplt   $5, 2, $7
        beq     $7, 1b
        ; /* Check AST bits <3,4,9,10> */
        lda     $7, 0x0618($31)
        and     $4, $7, $5
        bne     $5, vms_intr_ast
        ; /* Check SI[1] (bit 14) */
        srl     $4, 14, $7
        blbs    $7, vms_intr_sw1
        hw_ret  ($6)

vms_intr_clk:
        lda     $4, 1($31)
        sll     $4, 31, $4
        hw_mtpr $4, EV6_HW_INT_CLR
        ; /* Ack DS1287 RTC Reg C at 0x801FC000070/71 */
        lda     $4, 0x0801($31)
        sll     $4, 32, $4
        lda     $5, 0xFC($31)
        sll     $5, 24, $5
        bis     $4, $5, $4
        lda     $5, RTC_REG_C($31)
        stb     $5, 0x70($4)
        ldbu    $5, 0x71($4)
        mb
        ; /* Track 32-bit PCCL wraps on every 1024 Hz tick for 64-bit RSCC */
        rpcc    $4
        zapnot  $4, 0x0F, $4
        hw_mfpr $5, EV6_PAL_BASE
        lda     $5, VMS_SCR_OFF($5)
        hw_ld/pq $7, VMS_SCR_SCC_STATE($5)
        zapnot  $7, 0x0F, $20
        srl     $7, 32, $21
        cmpult  $4, $20, $22
        addq    $21, $22, $21
        sll     $21, 32, $21
        bis     $21, $4, $21
        hw_st/pq $21, VMS_SCR_SCC_STATE($5)
        lda     $4, SCB_CLOCK($31)
        lda     $5, 22($31)
        br      $31, vms_post_scb_kernel

vms_intr_dev:
        lda     $4, 0x0801($31)
        sll     $4, 32, $4
        lda     $5, 0xA0($31)
        sll     $5, 24, $5
        bis     $4, $5, $4
        hw_ld/pq $4, 0x280($4)          ; /* Tsunami DIR0 */
        beq     $4, 9f
        srl     $4, 55, $5
        blbs    $5, vms_intr_isa
        lda     $5, 0($31)
1:      blbs    $4, 2f
        srl     $4, 1, $4
        addq    $5, 1, $5
        cmplt   $5, 48, $7
        bne     $7, 1b
9:      hw_ret  ($6)
2:      sll     $5, 4, $5
        lda     $4, 0x900($5)           ; /* SCB 0x900 + (b << 4) */
        lda     $5, 20($31)
        br      $31, vms_post_scb_kernel

vms_intr_isa:
        lda     $4, 0x0801($31)
        sll     $4, 32, $4
        lda     $5, 0xF8($31)
        sll     $5, 24, $5
        bis     $4, $5, $4
        hw_ld/pl $4, 0($4)
        and     $4, 0x0F, $4
        sll     $4, 4, $4
        lda     $4, 0x800($4)
        lda     $5, 20($31)
        br      $31, vms_post_scb_kernel

vms_intr_sw1:
        lda     $5, 1($31)
vms_intr_sw:
        ; /* $5 = level 1..15 */
        lda     $7, 1($31)
        subq    $5, 1, $4
        sll     $7, $4, $7
        sll     $7, 14, $7
        hw_mfpr $4, EV6_SIRR
        bic     $4, $7, $4
        hw_mtpr $4, EV6_SIRR
        sll     $5, 4, $4
        lda     $4, SCB_SISR0($4)
        br      $31, vms_post_scb_kernel

vms_intr_ast:
        ; /* Clear highest enabled pending AST in EV6_PCTX<12:9> */
        hw_mfpr $7, EV6_PCTX
        and     $4, 8, $5
        bne     $5, 1f
        and     $4, 16, $5
        bne     $5, 2f
        srl     $4, 9, $5
        blbs    $5, 3f
        lda     $5, 1($31)
        sll     $5, 12, $5
        bic     $7, $5, $7
        hw_mtpr $7, EV6_PCTX
        lda     $4, SCB_UAST($31)
        lda     $5, 2($31)
        br      $31, vms_post_scb_kernel
1:      lda     $5, 1($31)
        sll     $5, 9, $5
        bic     $7, $5, $7
        hw_mtpr $7, EV6_PCTX
        lda     $4, SCB_KAST($31)
        lda     $5, 2($31)
        br      $31, vms_post_scb_kernel
2:      lda     $5, 1($31)
        sll     $5, 10, $5
        bic     $7, $5, $7
        hw_mtpr $7, EV6_PCTX
        lda     $4, SCB_EAST($31)
        lda     $5, 2($31)
        br      $31, vms_post_scb_kernel
3:      lda     $5, 1($31)
        sll     $5, 11, $5
        bic     $7, $5, $7
        hw_mtpr $7, EV6_PCTX
        lda     $4, SCB_SAST($31)
        lda     $5, 2($31)
        br      $31, vms_post_scb_kernel

; /* ======================================================================
;  * VMS PAL Scratch Area (0x1000 .. 0x1FFF)
;  * ====================================================================== */
        .org    0x1000
vms_scratch_area:
        .space  0x200

; /* ======================================================================
;  * OpenVMS Privileged CALL_PAL Vectors (0x2000 .. 0x2FFF)
;  * ====================================================================== */

        .org    PALO_CALLPR + (0x00 << 6)   ; /* 0x00 HALT */
        call_pal 0x00

        .org    PALO_CALLPR + (0x01 << 6)   ; /* 0x01 CFLUSH */
        hw_mfpr $6, EV6_EXC_ADDR
        mb
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x02 << 6)   ; /* 0x02 DRAINA */
        hw_mfpr $6, EV6_EXC_ADDR
        mb
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x03 << 6)   ; /* 0x03 LDQP */
        hw_mfpr $6, EV6_EXC_ADDR
        bic     $16, 7, $4
        hw_ld/pq $0, 0($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x04 << 6)   ; /* 0x04 STQP */
        hw_mfpr $6, EV6_EXC_ADDR
        bic     $16, 7, $4
        hw_st/pq $17, 0($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x05 << 6)   ; /* 0x05 SWPCTX */
        br      $31, vms_swpctx_handler

        .org    PALO_CALLPR + (0x06 << 6)   ; /* 0x06 MFPR_ASN */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $0, EV6_DTB_ASN0
        srl     $0, 39, $0
        and     $0, 0xFF, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x07 << 6)   ; /* 0x07 MTPR_ASTEN */
        br      $31, vms_mtpr_asten_handler

        .org    PALO_CALLPR + (0x08 << 6)   ; /* 0x08 MTPR_ASTSR */
        br      $31, vms_mtpr_astsr_handler

        .org    PALO_CALLPR + (0x09 << 6)   ; /* 0x09 CSERVE */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x0A << 6)   ; /* 0x0A SWPPAL */
        br      $31, vms_swppal_handler

        .org    PALO_CALLPR + (0x0B << 6)   ; /* 0x0B MFPR_FEN */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $0, EV6_I_CTL
        srl     $0, 2, $0
        and     $0, 1, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x0C << 6)   ; /* 0x0C MTPR_FEN */
        br      $31, vms_mtpr_fen_handler

        .org    PALO_CALLPR + (0x0D << 6)   ; /* 0x0D MTPR_IPIR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x0E << 6)   ; /* 0x0E MFPR_IPL */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_PS($4)
        srl     $0, 8, $0
        and     $0, 0x1F, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x0F << 6)   ; /* 0x0F MTPR_IPL */
        br      $31, vms_mtpr_ipl_handler

        .org    PALO_CALLPR + (0x10 << 6)   ; /* 0x10 MFPR_MCES */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_MCES($4)
        and     $0, 0x1F, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x11 << 6)   ; /* 0x11 MTPR_MCES */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $5, VMS_SCR_MCES($4)
        and     $16, 7, $7
        bic     $5, $7, $5
        and     $16, 0x18, $7
        bis     $5, $7, $5
        hw_st/pq $5, VMS_SCR_MCES($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x12 << 6)   ; /* 0x12 MFPR_PCBB */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_PCBB($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x13 << 6)   ; /* 0x13 MFPR_PRBR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_PRBR($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x14 << 6)   ; /* 0x14 MTPR_PRBR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_PRBR($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x15 << 6)   ; /* 0x15 MFPR_PTBR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_PTBR($4)
        srl     $0, 13, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x16 << 6)   ; /* 0x16 MFPR_SCBB */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_SCBB($4)
        srl     $0, 13, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x17 << 6)   ; /* 0x17 MTPR_SCBB */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        sll     $16, 13, $5
        hw_st/pq $5, VMS_SCR_SCBB($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x18 << 6)   ; /* 0x18 MTPR_SIRR */
        hw_mfpr $6, EV6_EXC_ADDR
        and     $16, 0x0F, $4
        beq     $4, 1f
        subq    $4, 1, $4
        lda     $5, 1($31)
        sll     $5, $4, $5
        sll     $5, 14, $5
        hw_mfpr $7, EV6_SIRR
        bis     $7, $5, $7
        hw_mtpr $7, EV6_SIRR
1:      hw_ret  ($6)

        .org    PALO_CALLPR + (0x19 << 6)   ; /* 0x19 MFPR_SISR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $0, EV6_SIRR
        srl     $0, 13, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x1A << 6)   ; /* 0x1A MFPR_TBCHK */
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 1($31)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x1B << 6)   ; /* 0x1B MTPR_TBIA */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x1C << 6)   ; /* 0x1C MTPR_TBIAP */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $31, EV6_ITB_IAP
        hw_mtpr $31, EV6_DTB_IAP
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x1D << 6)   ; /* 0x1D MTPR_TBIS */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $16, EV6_ITB_IS
        hw_mtpr $16, EV6_DTB_IS0
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x1E << 6)   ; /* 0x1E MFPR_ESP */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_ESP($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x1F << 6)   ; /* 0x1F MTPR_ESP */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_ESP($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x20 << 6)   ; /* 0x20 MFPR_SSP */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_SSP($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x21 << 6)   ; /* 0x21 MTPR_SSP */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_SSP($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x22 << 6)   ; /* 0x22 MFPR_USP */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_USP($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x23 << 6)   ; /* 0x23 MTPR_USP */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_USP($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x24 << 6)   ; /* 0x24 MTPR_TBISD */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $16, EV6_DTB_IS0
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x25 << 6)   ; /* 0x25 MTPR_TBISI */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mtpr $16, EV6_ITB_IS
        hw_ret_stall ($6)

        .org    PALO_CALLPR + (0x26 << 6)   ; /* 0x26 MFPR_ASTEN */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $0, EV6_PCTX
        srl     $0, 5, $0
        and     $0, 0x0F, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x27 << 6)   ; /* 0x27 MFPR_ASTSR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $0, EV6_PCTX
        srl     $0, 9, $0
        and     $0, 0x0F, $0
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x29 << 6)   ; /* 0x29 MFPR_VPTB */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_VPTB($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x2A << 6)   ; /* 0x2A MTPR_VPTB */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_VPTB($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x2B << 6)   ; /* 0x2B MTPR_PERFMON */
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($31)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x2E << 6)   ; /* 0x2E MTPR_DATFX */
        br      $31, vms_mtpr_datfx_handler

        .org    PALO_CALLPR + (0x30 << 6)   ; /* 0x30 MFPR_VIRBND */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_VIRBND($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x31 << 6)   ; /* 0x31 MTPR_VIRBND */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_VIRBND($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x32 << 6)   ; /* 0x32 MFPR_SYSPTBR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_SYSPTBR($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x33 << 6)   ; /* 0x33 MTPR_SYSPTBR */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_SYSPTBR($4)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x3E << 6)   ; /* 0x3E WTINT */
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $0, 0($31)
        hw_ret  ($6)

        .org    PALO_CALLPR + (0x3F << 6)   ; /* 0x3F MFPR_WHAMI */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_WHAMI($4)
        hw_ret  ($6)

; /* ======================================================================
;  * OpenVMS Unprivileged CALL_PAL Vectors (0x3000 .. 0x3FFF)
;  * ====================================================================== */

        .org    PALO_CALLUNPR + (0x00 << 6) ; /* 0x80 BPT */
        lda     $4, SCB_BPT($31)
        br      $31, vms_post_scb_same_ipl

        .org    PALO_CALLUNPR + (0x01 << 6) ; /* 0x81 BUGCHK */
        lda     $4, SCB_BUG($31)
        br      $31, vms_post_scb_same_ipl

        .org    PALO_CALLUNPR + (0x02 << 6) ; /* 0x82 CHME */
        lda     $4, SCB_CHME($31)
        lda     $6, 1($31)
        br      $31, vms_chm_dispatch

        .org    PALO_CALLUNPR + (0x03 << 6) ; /* 0x83 CHMK */
        lda     $4, SCB_CHMK($31)
        lda     $6, 0($31)
        br      $31, vms_chm_dispatch

        .org    PALO_CALLUNPR + (0x04 << 6) ; /* 0x84 CHMS */
        lda     $4, SCB_CHMS($31)
        lda     $6, 2($31)
        br      $31, vms_chm_dispatch

        .org    PALO_CALLUNPR + (0x05 << 6) ; /* 0x85 CHMU */
        lda     $4, SCB_CHMU($31)
        lda     $6, 3($31)
        br      $31, vms_chm_dispatch

        .org    PALO_CALLUNPR + (0x06 << 6) ; /* 0x86 IMB */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_ret_stall ($6)

        .org    PALO_CALLUNPR + (0x07 << 6) ; /* 0x87 INSQHIL */
        br      $31, vms_insqhil_handler

        .org    PALO_CALLUNPR + (0x08 << 6) ; /* 0x88 INSQTIL */
        br      $31, vms_insqtil_handler

        .org    PALO_CALLUNPR + (0x09 << 6) ; /* 0x89 INSQHIQ */
        br      $31, vms_insqhiq_handler

        .org    PALO_CALLUNPR + (0x0A << 6) ; /* 0x8A INSQTIQ */
        br      $31, vms_insqtiq_handler

        .org    PALO_CALLUNPR + (0x0B << 6) ; /* 0x8B INSQUEL */
        br      $31, vms_insquel_handler

        .org    PALO_CALLUNPR + (0x0C << 6) ; /* 0x8C INSQUEQ */
        br      $31, vms_insqueq_handler

        .org    PALO_CALLUNPR + (0x0D << 6) ; /* 0x8D INSQUELD */
        br      $31, vms_insqueld_handler

        .org    PALO_CALLUNPR + (0x0E << 6) ; /* 0x8E INSQUEQD */
        br      $31, vms_insqueqd_handler

        .org    PALO_CALLUNPR + (0x0F << 6) ; /* 0x8F PROBER */
        lda     $4, 0($31)
        br      $31, vms_probe_handler

        .org    PALO_CALLUNPR + (0x10 << 6) ; /* 0x90 PROBEW */
        lda     $4, 1($31)
        br      $31, vms_probe_handler

        .org    PALO_CALLUNPR + (0x11 << 6) ; /* 0x91 RD_PS */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_PS($4)
        lda     $5, 0x1FFF($31)
        and     $0, $5, $0
        hw_ret  ($6)

        .org    PALO_CALLUNPR + (0x12 << 6) ; /* 0x92 REI */
        br      $31, vms_rei_handler

        .org    PALO_CALLUNPR + (0x13 << 6) ; /* 0x93 REMQHIL */
        br      $31, vms_remqhil_handler

        .org    PALO_CALLUNPR + (0x14 << 6) ; /* 0x94 REMQTIL */
        br      $31, vms_remqtil_handler

        .org    PALO_CALLUNPR + (0x15 << 6) ; /* 0x95 REMQHIQ */
        br      $31, vms_remqhiq_handler

        .org    PALO_CALLUNPR + (0x16 << 6) ; /* 0x96 REMQTIQ */
        br      $31, vms_remqtiq_handler

        .org    PALO_CALLUNPR + (0x17 << 6) ; /* 0x97 REMQUEL */
        br      $31, vms_remquel_handler

        .org    PALO_CALLUNPR + (0x18 << 6) ; /* 0x98 REMQUEQ */
        br      $31, vms_remqueq_handler

        .org    PALO_CALLUNPR + (0x19 << 6) ; /* 0x99 REMQUELD */
        br      $31, vms_remqueld_handler

        .org    PALO_CALLUNPR + (0x1A << 6) ; /* 0x9A REMQUEQD */
        br      $31, vms_remqueqd_handler

        .org    PALO_CALLUNPR + (0x1B << 6) ; /* 0x9B SWASTEN */
        br      $31, vms_swasten_handler

        .org    PALO_CALLUNPR + (0x1C << 6) ; /* 0x9C WR_PS_SW */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $5, VMS_SCR_PS($4)
        lda     $7, -4($31)
        and     $5, $7, $5
        and     $16, 3, $7
        bis     $5, $7, $5
        hw_st/pq $5, VMS_SCR_PS($4)
        hw_ret  ($6)

        .org    PALO_CALLUNPR + (0x1D << 6) ; /* 0x9D RSCC */
        br      $31, vms_rscc_handler

        .org    PALO_CALLUNPR + (0x1E << 6) ; /* 0x9E RD_UNQ */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_ld/pq $0, VMS_SCR_UNIQUE($4)
        hw_ret  ($6)

        .org    PALO_CALLUNPR + (0x1F << 6) ; /* 0x9F WR_UNQ */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PAL_BASE
        lda     $4, VMS_SCR_OFF($4)
        hw_st/pq $16, VMS_SCR_UNIQUE($4)
        hw_ret  ($6)

        .org    PALO_CALLUNPR + (0x20 << 6) ; /* 0xA0 AMOVRR */
        br      $31, vms_amovrr_handler

        .org    PALO_CALLUNPR + (0x21 << 6) ; /* 0xA1 AMOVRM */
        br      $31, vms_amovrm_handler

        .org    PALO_CALLUNPR + (0x22 << 6) ; /* 0xA2 INSQHILR */
        br      $31, vms_insqhil_handler

        .org    PALO_CALLUNPR + (0x23 << 6) ; /* 0xA3 INSQTILR */
        br      $31, vms_insqtil_handler

        .org    PALO_CALLUNPR + (0x24 << 6) ; /* 0xA4 INSQHIQR */
        br      $31, vms_insqhiq_handler

        .org    PALO_CALLUNPR + (0x25 << 6) ; /* 0xA5 INSQTIQR */
        br      $31, vms_insqtiq_handler

        .org    PALO_CALLUNPR + (0x26 << 6) ; /* 0xA6 REMQHILR */
        br      $31, vms_remqhil_handler

        .org    PALO_CALLUNPR + (0x27 << 6) ; /* 0xA7 REMQTILR */
        br      $31, vms_remqtil_handler

        .org    PALO_CALLUNPR + (0x28 << 6) ; /* 0xA8 REMQHIQR */
        br      $31, vms_remqhiq_handler

        .org    PALO_CALLUNPR + (0x29 << 6) ; /* 0xA9 REMQTIQR */
        br      $31, vms_remqtiq_handler

        .org    PALO_CALLUNPR + (0x2A << 6) ; /* 0xAA GENTRAP */
        lda     $4, SCB_GENTRAP($31)
        br      $31, vms_post_scb_same_ipl

        .org    PALO_CALLUNPR + (0x2E << 6) ; /* 0xAE CLRFEN */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_I_CTL
        lda     $5, -5($31)
        and     $4, $5, $4
        hw_mtpr $4, EV6_I_CTL
        hw_mfpr $4, EV6_PCTX
        and     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_ret_stall ($6)

; /* ======================================================================
;  * Extended OpenVMS PAL Subroutines (0x4000 .. 0x7FFF)
;  * ====================================================================== */
        .org    0x4000

; /* Push 64-byte OpenVMS Exception Stack Frame (R2..R7, PC, PS) & vector to SCB
;  * Inputs: $4 = SCB offset, $5 = target IPL, $6 = target mode (0..3) | IP(4)
;  */
vms_post_scb_full:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $31, VMS_SCR_TMP5($7)  ; /* has_r4_r5 = 0 */
vms_post_scb_common:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $4, VMS_SCR_TMP0($7)   ; /* SCB offset */
        hw_st/pq $5, VMS_SCR_TMP1($7)   ; /* target IPL */
        hw_st/pq $6, VMS_SCR_TMP2($7)   ; /* target mode | IP */
        hw_st/pq $30, VMS_SCR_OLD_SP($7) ; /* save caller SP for non-K stack fault rollback */
        and     $6, 3, $6               ; /* target mode (0..3) */
        hw_mfpr $20, EV6_EXC_ADDR
        lda     $21, -4($31)
        and     $20, $21, $20
        hw_st/pq $20, VMS_SCR_TMP3($7)  ; /* caller PC */

        hw_ld/pq $21, VMS_SCR_PS($7)
        srl     $21, 3, $22
        and     $22, 3, $22             ; /* old mode */
        cmpeq   $22, $6, $23
        bne     $23, 5f
        cmpeq   $22, 0, $23
        bne     $23, 1f
        cmpeq   $22, 1, $23
        bne     $23, 2f
        cmpeq   $22, 2, $23
        bne     $23, 3f
        hw_st/pq $30, VMS_SCR_USP($7)
        br      $31, 4f
1:      hw_st/pq $30, VMS_SCR_KSP($7)
        br      $31, 4f
2:      hw_st/pq $30, VMS_SCR_ESP($7)
        br      $31, 4f
3:      hw_st/pq $30, VMS_SCR_SSP($7)
4:      cmpeq   $6, 0, $23
        bne     $23, 11f
        cmpeq   $6, 1, $23
        bne     $23, 12f
        cmpeq   $6, 2, $23
        bne     $23, 13f
        hw_ld/pq $30, VMS_SCR_USP($7)
        br      $31, 5f
11:     hw_ld/pq $30, VMS_SCR_KSP($7)
        br      $31, 5f
12:     hw_ld/pq $30, VMS_SCR_ESP($7)
        br      $31, 5f
13:     hw_ld/pq $30, VMS_SCR_SSP($7)
5:
        sll     $6, 3, $23
        hw_mtpr $23, EV6_CM
        and     $30, 0x3F, $22          ; /* SPA */
        hw_st/pq $22, VMS_SCR_TMP4($7)
        lda     $23, -64($31)
        and     $30, $23, $30
        lda     $30, -VMS_FRAME_SIZE($30)

        ; /* Translate aligned $30 to PA in $21 (64B-aligned never crosses 8KB page) */
        lda     $20, 0($30)
        beq     $6, 15f
        bsr     $23, vms_pal_va_to_pa_nonk_stack
        br      $31, 16f
15:     bsr     $23, vms_pal_va_to_pa_ksp
16:

        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $2, VMS_FRM_R2($21)
        hw_st/pq $3, VMS_FRM_R3($21)
        hw_ld/pq $20, VMS_SCR_TMP3($7)  ; /* caller PC */
        hw_st/pq $20, VMS_FRM_PC($21)
        hw_ld/pq $20, VMS_SCR_PS($7)
        hw_ld/pq $22, VMS_SCR_TMP4($7)
        sll     $22, 56, $22
        bis     $20, $22, $20
        hw_st/pq $20, VMS_FRM_PS($21)   ; /* old PS | (SPA << 56) */

        ; /* Save architectural R4..R7 by temporarily clearing EV6_I_CTL.SDE */
        addq    $21, VMS_FRM_R4, $2     ; /* $2 = PA(frame + 0x10) */
        hw_ld/pq $22, VMS_SCR_TMP5($7)  ; /* has_r4_r5 */
        hw_ld/pq $20, VMS_SCR_TMP6($7)  ; /* fault R4 */
        hw_ld/pq $21, VMS_SCR_TMP7($7)  ; /* fault R5 */
        hw_st/pq $22, VMS_SCR_TMP8($7)  ; /* keep in scratch */
        hw_mfpr $3, EV6_I_CTL
        lda     $23, 1($31)
        sll     $23, 20, $23
        bic     $3, $23, $23
        hw_mtpr $23, EV6_I_CTL          ; /* SDE = 0: $4..$7 are now architectural */
        hw_st/pq $4, 0($2)
        hw_st/pq $5, 8($2)
        hw_st/pq $6, 16($2)
        hw_st/pq $7, 24($2)
        hw_mtpr $3, EV6_I_CTL           ; /* SDE = 1 */

        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_SCR_TMP0($7)   ; /* SCB offset */
        hw_ld/pq $5, VMS_SCR_TMP1($7)   ; /* target IPL */
        hw_ld/pq $6, VMS_SCR_TMP2($7)   ; /* target mode | IP */
        sll     $5, 8, $20
        and     $6, 3, $21
        sll     $21, 3, $21
        bis     $20, $21, $20
        and     $6, 4, $21
        bis     $20, $21, $20
        hw_st/pq $20, VMS_SCR_PS($7)
        hw_st/pq $4, VMS_SCR_TMP8($7)   ; /* save SCB offset across vms_apply_ipl */
        lda     $4, 0($5)
        bsr     $20, vms_apply_ipl

        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $22, VMS_SCR_TMP5($7)
        beq     $22, 6f
        lda     $2, 0($7)               ; /* non-shadow: PA(VMS_SCR_OFF) */
        hw_mfpr $3, EV6_I_CTL           ; /* non-shadow: saved EV6_I_CTL */
        lda     $23, 1($31)
        sll     $23, 20, $23
        bic     $3, $23, $23
        hw_mtpr $23, EV6_I_CTL          ; /* SDE = 0: $4/$5 are architectural */
        hw_ld/pq $4, VMS_SCR_TMP6($2)   ; /* architectural R4 = fault arg0 */
        hw_ld/pq $5, VMS_SCR_TMP7($2)   ; /* architectural R5 = fault arg1 */
        hw_mtpr $3, EV6_I_CTL           ; /* SDE = 1 */
6:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_SCR_TMP8($7)
        hw_ld/pq $5, VMS_SCR_SCBB($7)
        addq    $5, $4, $5
        hw_ld/pq $2, 0($5)              ; /* Vector PC -> R2 */
        hw_ld/pq $3, 8($5)              ; /* Vector param -> R3 */
        lda     $20, -4($31)
        and     $2, $20, $20
        hw_ret  ($20)

vms_post_scb_fault_same_ipl:
        ; /* $4 = SCB offset, $5 = fault R4, $6 = fault R5 */
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $5, VMS_SCR_TMP6($7)
        hw_st/pq $6, VMS_SCR_TMP7($7)
        lda     $5, 1($31)
        hw_st/pq $5, VMS_SCR_TMP5($7)
        hw_ld/pq $5, VMS_SCR_PS($7)
        srl     $5, 8, $5
        and     $5, 0x1F, $5
        lda     $6, 0($31)
        br      $31, vms_post_scb_common

vms_post_scb_kernel:
        lda     $6, 4($31)              ; /* Kernel mode (0) + PS<IP> (4) */
        br      $31, vms_post_scb_full

vms_post_scb_same_ipl:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $5, VMS_SCR_PS($7)
        srl     $5, 8, $5
        and     $5, 0x1F, $5
        lda     $6, 0($31)
        br      $31, vms_post_scb_full

; /* Translate non-kernel target stack VA ($20) for target mode ($6 = 1..3) to PA in $21.
;  * On fault (TNV/ACV/FOW), roll back SP & EV6_CM and post fault in Kernel mode ([AARM3] II-A 6.7). */
vms_pal_va_to_pa_nonk_stack:
        srl     $20, 41, $21
        and     $21, 3, $21
        cmpeq   $21, 2, $22
        bne     $22, nonk_stk_acv       ; /* 43-bit KSEG not writable from non-kernel */
        sll     $20, 21, $22
        sra     $22, 21, $22
        cmpeq   $22, $20, $22
        beq     $22, nonk_stk_acv
        hw_ld/pq $21, VMS_SCR_PTBR($7)
        beq     $21, nonk_stk_acv
        srl     $20, 33, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, nonk_stk_l12_inv
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 23, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, nonk_stk_l12_inv
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 13, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        addq    $6, 12, $22             ; /* Write enable bit = 12 + target_mode */
        srl     $21, $22, $22
        blbc    $22, nonk_stk_acv
        blbc    $21, nonk_stk_tnv
        and     $21, 4, $22             ; /* PTE<FOW> */
        bne     $22, nonk_stk_fow
        srl     $21, 32, $21
        sll     $21, 13, $21
        lda     $22, 0x1FFF($31)
        and     $20, $22, $22
        bis     $21, $22, $21
        ret     $31, ($23), 1
nonk_stk_l12_inv:
        srl     $21, 8, $22             ; /* PTE<KRE> */
        blbc    $22, nonk_stk_acv
nonk_stk_tnv:
        lda     $4, SCB_TNV($31)
        br      $31, nonk_stk_fault
nonk_stk_acv:
        lda     $4, SCB_ACV($31)
        br      $31, nonk_stk_fault
nonk_stk_fow:
        lda     $4, SCB_FOW($31)
nonk_stk_fault:
        hw_ld/pq $30, VMS_SCR_OLD_SP($7)
        hw_ld/pq $21, VMS_SCR_PS($7)
        and     $21, 0x18, $21
        hw_mtpr $21, EV6_CM
        hw_ld/pq $21, VMS_SCR_TMP0($7)  ; /* Original SCB offset */
        lda     $22, SCB_CHMK($31)
        cmpult  $21, $22, $22
        bne     $22, 1f
        lda     $22, (SCB_CHMU + 1)($31)
        cmpult  $21, $22, $22
        beq     $22, 1f
        hw_ld/pq $22, VMS_SCR_TMP3($7)  ; /* CHM* PC -> back up by 4 so REI retries */
        subq    $22, 4, $22
        hw_mtpr $22, EV6_EXC_ADDR
        br      $31, 2f
1:      lda     $22, SCB_KAST($31)
        cmpult  $21, $22, $22
        bne     $22, 2f
        lda     $22, (SCB_UAST + 1)($31)
        cmpult  $21, $22, $22
        beq     $22, 2f
        lda     $22, 1($31)
        addq    $6, 9, $21
        sll     $22, $21, $22
        hw_mfpr $21, EV6_PCTX
        bis     $21, $22, $21
        hw_mtpr $21, EV6_PCTX
2:      lda     $5, 0($20)
        lda     $6, 1($31)
        br      $31, vms_post_scb_fault_same_ipl

; /* OpenVMS REI (0x92) */
vms_rei_handler:
        lda     $20, 0($30)
        bsr     $23, vms_pal_va_to_pa
        lda     $4, 0x1FFF($31)
        and     $30, $4, $4
        lda     $5, 0x1FC0($31)
        cmpule  $4, $5, $4
        beq     $4, 20f
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_FRM_R2($21)
        hw_st/pq $4, VMS_SCR_REI_R2($7)
        hw_ld/pq $4, VMS_FRM_R3($21)
        hw_st/pq $4, VMS_SCR_REI_R3($7)
        hw_ld/pq $4, VMS_FRM_R4($21)
        hw_st/pq $4, VMS_SCR_REI_R4($7)
        hw_ld/pq $4, VMS_FRM_R5($21)
        hw_st/pq $4, VMS_SCR_REI_R5($7)
        hw_ld/pq $4, VMS_FRM_R6($21)
        hw_st/pq $4, VMS_SCR_REI_R6($7)
        hw_ld/pq $4, VMS_FRM_R7($21)
        hw_st/pq $4, VMS_SCR_REI_R7($7)
        hw_ld/pq $4, VMS_FRM_PC($21)
        hw_st/pq $4, VMS_SCR_REI_PC($7)
        hw_ld/pq $4, VMS_FRM_PS($21)
        hw_st/pq $4, VMS_SCR_REI_PS($7)
        br      $31, 21f
20:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        addq    $30, VMS_FRM_PS, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_PS($7)
        addq    $30, VMS_FRM_PC, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_PC($7)
        lda     $20, 0($30)
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_R2($7)
        addq    $30, VMS_FRM_R3, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_R3($7)
        addq    $30, VMS_FRM_R4, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_R4($7)
        addq    $30, VMS_FRM_R5, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_R5($7)
        addq    $30, VMS_FRM_R6, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_R6($7)
        addq    $30, VMS_FRM_R7, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $4, 0($21)
        hw_st/pq $4, VMS_SCR_REI_R7($7)
21:
        ; /* Validate target PS before modifying SP/mode/R2..R7 ([AARM3] Part II-A Sec. 5.5) */
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $6, VMS_SCR_REI_PS($7)
        LI      $20, 0xC0FFFFFFFFFFE0E0 ; /* MBZ bits <63:62>, <55:13>, <7:5> */
        and     $6, $20, $20
        bne     $20, vms_rei_rsvo
        hw_ld/pq $4, VMS_SCR_PS($7)
        srl     $4, 3, $4
        and     $4, 3, $4               ; /* cur_mode */
        srl     $6, 3, $5
        and     $5, 3, $5               ; /* new_mode */
        cmpult  $5, $4, $20             ; /* new_mode < cur_mode (privilege escalation)? */
        bne     $20, vms_rei_rsvo
        beq     $5, 22f                 ; /* Kernel target may have IPL != 0 / IP != 0 */
        lda     $20, 0x1F04($31)        ; /* Non-kernel requires IPL == 0 and IP == 0 */
        and     $6, $20, $20
        bne     $20, vms_rei_rsvo
22:
        lda     $30, VMS_FRAME_SIZE($30)
        srl     $6, 56, $4
        and     $4, 0x3F, $4
        addq    $30, $4, $30
        hw_ld/pq $4, VMS_SCR_PS($7)
        srl     $4, 3, $4
        and     $4, 3, $4               ; /* cur_mode */
        srl     $6, 3, $5
        and     $5, 3, $5               ; /* new_mode */
        cmpeq   $4, $5, $20
        bne     $20, 5f
        cmpeq   $4, 0, $20
        bne     $20, 1f
        cmpeq   $4, 1, $20
        bne     $20, 2f
        cmpeq   $4, 2, $20
        bne     $20, 3f
        hw_st/pq $30, VMS_SCR_USP($7)
        br      $31, 4f
1:      hw_st/pq $30, VMS_SCR_KSP($7)
        br      $31, 4f
2:      hw_st/pq $30, VMS_SCR_ESP($7)
        br      $31, 4f
3:      hw_st/pq $30, VMS_SCR_SSP($7)
4:      cmpeq   $5, 0, $20
        bne     $20, 11f
        cmpeq   $5, 1, $20
        bne     $20, 12f
        cmpeq   $5, 2, $20
        bne     $20, 13f
        hw_ld/pq $30, VMS_SCR_USP($7)
        br      $31, 5f
11:     hw_ld/pq $30, VMS_SCR_KSP($7)
        br      $31, 5f
12:     hw_ld/pq $30, VMS_SCR_ESP($7)
        br      $31, 5f
13:     hw_ld/pq $30, VMS_SCR_SSP($7)
5:
        lda     $4, 0x3F($31)
        sll     $4, 56, $4
        bic     $6, $4, $6
        hw_st/pq $6, VMS_SCR_PS($7)
        sll     $5, 3, $20
        hw_mtpr $20, EV6_CM
        srl     $6, 8, $4
        bsr     $20, vms_apply_ipl

        ; /* Restore architectural R4..R7 using SDE=0, then R2, R3, PC */
        hw_mfpr $2, EV6_PAL_BASE
        lda     $2, VMS_SCR_OFF($2)
        hw_ld/pq $20, VMS_SCR_REI_PC($2)
        lda     $21, -4($31)
        and     $20, $21, $20
        hw_st/pq $20, VMS_SCR_TMP8($2)  ; /* aligned target PC */
        hw_mfpr $3, EV6_I_CTL
        lda     $21, 1($31)
        sll     $21, 20, $21
        bic     $3, $21, $21
        hw_mtpr $21, EV6_I_CTL          ; /* SDE = 0 */
        hw_ld/pq $4, VMS_SCR_REI_R4($2)
        hw_ld/pq $5, VMS_SCR_REI_R5($2)
        hw_ld/pq $6, VMS_SCR_REI_R6($2)
        hw_ld/pq $7, VMS_SCR_REI_R7($2)
        hw_mtpr $3, EV6_I_CTL           ; /* SDE = 1 */
        hw_ld/pq $20, VMS_SCR_TMP8($2)
        hw_ld/pq $3, VMS_SCR_REI_R3($2)
        hw_ld/pq $2, VMS_SCR_REI_R2($2)
        hw_ret  ($20)

vms_rei_rsvo:
        hw_mfpr $20, EV6_EXC_ADDR
        bic     $20, 3, $20
        subq    $20, 4, $20             ; /* Fault PC = CALL_PAL REI */
        hw_mtpr $20, EV6_EXC_ADDR
        lda     $4, SCB_RSVO($31)
        br      $31, vms_post_scb_same_ipl

vms_chm_dispatch:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $5, VMS_SCR_PS($7)
        srl     $5, 3, $20
        and     $20, 3, $20
        cmpult  $20, $6, $21
        cmovne  $21, $20, $6
        srl     $5, 8, $5
        and     $5, 0x1F, $5
        br      $31, vms_post_scb_full

vms_mtpr_ipl_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_SCR_PS($7)
        srl     $4, 8, $0
        and     $0, 0x1F, $0
        lda     $5, 0x1F($31)
        sll     $5, 8, $5
        bic     $4, $5, $4
        and     $16, 0x1F, $5
        sll     $5, 8, $5
        bis     $4, $5, $4
        hw_st/pq $4, VMS_SCR_PS($7)
        lda     $4, 0($16)
        bsr     $20, vms_apply_ipl
        hw_ret  ($6)

vms_mtpr_asten_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PCTX
        srl     $4, 5, $0
        and     $0, 0x0F, $0
        and     $16, 0x0F, $5
        and     $0, $5, $5
        srl     $16, 4, $7
        and     $7, 0x0F, $7
        bis     $5, $7, $5
        lda     $7, 0x0F($31)
        sll     $7, 5, $7
        bic     $4, $7, $4
        sll     $5, 5, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_ret  ($6)

vms_mtpr_astsr_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $4, EV6_PCTX
        srl     $4, 9, $0
        and     $0, 0x0F, $0
        and     $16, 0x0F, $5
        and     $0, $5, $5
        srl     $16, 4, $7
        and     $7, 0x0F, $7
        bis     $5, $7, $5
        lda     $7, 0x0F($31)
        sll     $7, 9, $7
        bic     $4, $7, $4
        sll     $5, 9, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_ret  ($6)

vms_mtpr_fen_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        and     $16, 1, $4
        sll     $4, 2, $4
        hw_mfpr $5, EV6_I_CTL
        lda     $7, -5($31)
        and     $5, $7, $5
        bis     $5, $4, $5
        hw_mtpr $5, EV6_I_CTL
        hw_mfpr $5, EV6_PCTX
        and     $5, $7, $5
        bis     $5, $4, $5
        hw_mtpr $5, EV6_PCTX
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $5, VMS_SCR_PCBB($7)
        beq     $5, 1f
        hw_ld/pq $7, VMS_PCB_FEN($5)
        lda     $20, -2($31)
        and     $7, $20, $7
        and     $16, 1, $20
        bis     $7, $20, $7
        hw_st/pq $7, VMS_PCB_FEN($5)
1:      hw_ret_stall ($6)

vms_mtpr_datfx_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        and     $16, 1, $4
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $4, VMS_SCR_DATFX($7)
        hw_ld/pq $5, VMS_SCR_PCBB($7)
        beq     $5, 1f
        hw_ld/pq $7, VMS_PCB_FEN($5)
        lda     $20, 1($31)
        sll     $20, 63, $20
        bic     $7, $20, $7
        sll     $4, 63, $4
        bis     $7, $4, $7
        hw_st/pq $7, VMS_PCB_FEN($5)
1:      hw_ret  ($6)

vms_swasten_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_SCR_PS($7)
        srl     $4, 3, $4
        and     $4, 3, $4               ; /* cur_mode */
        hw_mfpr $5, EV6_PCTX
        srl     $5, 5, $7
        srl     $7, $4, $0
        and     $0, 1, $0
        lda     $20, 1($31)
        addq    $4, 5, $4
        sll     $20, $4, $20
        bic     $5, $20, $5
        and     $16, 1, $20
        sll     $20, $4, $20
        bis     $5, $20, $5
        hw_mtpr $5, EV6_PCTX
        hw_ret  ($6)

vms_swpctx_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_SCR_PCBB($7)
        beq     $4, 1f
        hw_st/pq $30, VMS_PCB_KSP($4)
        hw_ld/pq $5, VMS_SCR_ESP($7)
        hw_st/pq $5, VMS_PCB_ESP($4)
        hw_ld/pq $5, VMS_SCR_SSP($7)
        hw_st/pq $5, VMS_PCB_SSP($4)
        hw_ld/pq $5, VMS_SCR_USP($7)
        hw_st/pq $5, VMS_PCB_USP($4)
        hw_mfpr $5, EV6_PCTX
        srl     $5, 5, $5
        and     $5, 0xFF, $5
        hw_st/pq $5, VMS_PCB_ASTSR_EN($4)
        hw_ld/pq $5, VMS_SCR_UNIQUE($7)
        hw_st/pq $5, VMS_PCB_UNQ($4)
        rpcc    $5
        hw_st/pq $5, VMS_PCB_CC($4)
1:      hw_st/pq $16, VMS_SCR_PCBB($7)
        hw_ld/pq $30, VMS_PCB_KSP($16)
        hw_st/pq $30, VMS_SCR_KSP($7)
        hw_ld/pq $5, VMS_PCB_ESP($16)
        hw_st/pq $5, VMS_SCR_ESP($7)
        hw_ld/pq $5, VMS_PCB_SSP($16)
        hw_st/pq $5, VMS_SCR_SSP($7)
        hw_ld/pq $5, VMS_PCB_USP($16)
        hw_st/pq $5, VMS_SCR_USP($7)
        hw_ld/pq $5, VMS_PCB_PTBR($16)
        sll     $5, 13, $5
        hw_ld/pq $4, VMS_SCR_PTBR($7)
        cmpeq   $5, $4, $4
        bne     $4, 2f
        hw_mtpr $31, EV6_ITB_IAP
        hw_mtpr $31, EV6_DTB_IAP
2:      hw_st/pq $5, VMS_SCR_PTBR($7)
        hw_ld/pq $4, VMS_PCB_ASN($16)
        and     $4, 0xFF, $4
        sll     $4, 39, $4
        hw_ld/pq $5, VMS_PCB_ASTSR_EN($16)
        and     $5, 0xFF, $5
        sll     $5, 5, $5
        bis     $4, $5, $4
        hw_ld/pq $5, VMS_PCB_FEN($16)
        srl     $5, 63, $20
        hw_st/pq $20, VMS_SCR_DATFX($7)
        and     $5, 1, $5
        sll     $5, 2, $5
        bis     $4, $5, $4
        hw_mtpr $4, EV6_PCTX
        hw_mfpr $4, EV6_I_CTL
        lda     $20, -5($31)
        and     $4, $20, $4
        bis     $4, $5, $4
        hw_mtpr $4, EV6_I_CTL
        hw_ld/pq $5, VMS_PCB_UNQ($16)
        hw_st/pq $5, VMS_SCR_UNIQUE($7)
        hw_ld/pq $5, VMS_PCB_CC($16)
        rpcc    $4
        subl    $5, $4, $5
        sll     $5, 32, $5
        hw_mtpr $5, EV6_CC
        hw_ret_stall ($6)

vms_swppal_handler:
        ; /* a0=$16 (1=VMS, 2=OSF/1), a1=$17 (entry), a2=$18 (PCBB), a3=$19 (VPTB) */
        cmpeq   $16, 2, $4
        bne     $4, 1f
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $18, VMS_SCR_PCBB($7)
        hw_st/pq $19, VMS_SCR_VPTB($7)
        hw_ld/pq $30, VMS_PCB_KSP($18)
        hw_st/pq $30, VMS_SCR_KSP($7)
        hw_ld/pq $5, VMS_PCB_PTBR($18)
        sll     $5, 13, $5
        hw_st/pq $5, VMS_SCR_PTBR($7)
        lda     $4, 31($31)
        sll     $4, 8, $4
        hw_st/pq $4, VMS_SCR_PS($7)
        hw_mtpr $31, EV6_CM
        hw_mtpr $31, EV6_IER
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        lda     $0, 0($31)
        hw_ret_stall ($17)
1:      lda     $4, 2($31)
        sll     $4, 16, $4              ; /* 0x20000 = OSF/1 PAL_BASE */
        hw_mtpr $4, EV6_PAL_BASE
        lda     $23, 0($18)
        lda     $21, 0($19)
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        lda     $0, 0($31)
        hw_ret_stall ($17)

vms_probe_handler:
        ; /* $4 = 0 (PROBER) / 1 (PROBEW), $16=base, $17=offset, $18=mode */
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $5, VMS_SCR_PS($7)
        srl     $5, 3, $5
        and     $5, 3, $5
        and     $18, 3, $22
        cmplt   $5, $22, $21
        cmovne  $21, $22, $5            ; /* eff_mode = max(cur_mode, access_mode) */
        lda     $20, 0($16)
        bsr     $23, vms_probe_single_va
        beq     $0, 9f
        addq    $16, $17, $20
        bsr     $23, vms_probe_single_va
        hw_ret  ($6)
9:      lda     $0, 0($31)
        hw_ret  ($6)

; /* Probe single VA in $20; $5=eff_mode, $4=write(1)/read(0), $7=PA(VMS_SCR_OFF).
;  * Preserves $4, $5, $6, $7, $16, $17; clobbers $21, $22; returns $0 = 1/0 via $23. */
vms_probe_single_va:
        srl     $20, 41, $21
        and     $21, 3, $21
        cmpeq   $21, 2, $21             ; /* KSEG? */
        beq     $21, 1f
        beq     $5, 7f                  ; /* KSEG accessible in Kernel mode only */
        lda     $0, 0($31)
        ret     $31, ($23), 1
1:      sll     $20, 21, $21
        sra     $21, 21, $21
        cmpeq   $21, $20, $21           ; /* Canonical 43-bit sign-extension? */
        beq     $21, 8f
        hw_ld/pq $21, VMS_SCR_PTBR($7)
        beq     $21, 8f
        srl     $20, 33, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, 4f
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 23, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)
        blbc    $21, 5f
        srl     $21, 32, $21
        sll     $21, 13, $21
        srl     $20, 13, $22
        sll     $22, 54, $22
        srl     $22, 54, $22
        s8addq  $22, $21, $21
        hw_ld/pq $21, 0($21)            ; /* L3 PTE */
        ; /* [AARM3] Part II-A Sec. 3.4: PROBER/PROBEW checks ONLY mode protection bits
        ;  * on the L3 PTE (NOT PTE<V>, so demand-zero / paged-out pages pass probe). */
        addq    $5, 8, $22
        sll     $4, 2, $0
        addq    $22, $0, $22
        srl     $21, $22, $0
        and     $0, 1, $0
        ret     $31, ($23), 1
4:      ; /* L1 PTE invalid: if KRE=0 -> return 0; if KRE=1 -> TNV on L2 PTE VA */
        srl     $21, 8, $22
        and     $22, 1, $22
        beq     $22, 8f
        hw_ld/pq $21, VMS_SCR_VPTB($7)
        sll     $20, 21, $22
        srl     $22, 34, $22
        sll     $22, 3, $22
        bis     $21, $22, $20
        sll     $20, 21, $22
        srl     $22, 34, $22
        sll     $22, 3, $22
        bis     $21, $22, $20
        br      $31, 6f
5:      ; /* L2 PTE invalid: if KRE=0 -> return 0; if KRE=1 -> TNV on L3 PTE VA */
        srl     $21, 8, $22
        and     $22, 1, $22
        beq     $22, 8f
        hw_ld/pq $21, VMS_SCR_VPTB($7)
        sll     $20, 21, $22
        srl     $22, 34, $22
        sll     $22, 3, $22
        bis     $21, $22, $20
6:      subq    $6, 4, $6
        hw_mtpr $6, EV6_EXC_ADDR
        lda     $5, 0($20)
        lda     $6, 0($31)
        lda     $4, SCB_TNV($31)
        br      $31, vms_post_scb_fault_same_ipl
7:      lda     $0, 1($31)
        ret     $31, ($23), 1
8:      lda     $0, 0($31)
        ret     $31, ($23), 1

; /* Unaligned-safe Virtual Memory Helpers for Non-Interlocked Queues
;  * ([AARM3] Part II-A Sec. 2.5: INSQUE{L,Q}{,/D} and REMQUE{L,Q}{,/D} permit
;  * arbitrary byte alignment, including 8KB page crossings.)
;  * All helpers preserve $4..$7; $20=VA, $21=result(ld), $22=val(st), $23=ret.
;  */
vms_pal_probe_w4:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_st/pq $23, VMS_SCR_TMP8($21)
        hw_st/pq $20, VMS_SCR_TMP9($21)
        bsr     $23, vms_pal_va_to_pa_w
        and     $20, 3, $22
        beq     $22, 1f
        addq    $20, 3, $20
        bsr     $23, vms_pal_va_to_pa_w
1:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $20, VMS_SCR_TMP9($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1

vms_pal_probe_w8:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_st/pq $23, VMS_SCR_TMP8($21)
        hw_st/pq $20, VMS_SCR_TMP9($21)
        bsr     $23, vms_pal_va_to_pa_w
        and     $20, 7, $22
        beq     $22, 1f
        addq    $20, 7, $20
        bsr     $23, vms_pal_va_to_pa_w
1:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $20, VMS_SCR_TMP9($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1

vms_pal_ld_lu:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_st/pq $23, VMS_SCR_TMP8($21)
        hw_st/pq $20, VMS_SCR_TMP9($21)
        bsr     $23, vms_pal_va_to_pa
        and     $20, 3, $22
        bne     $22, 1f
        hw_ld/pl $21, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1
1:      hw_ld/pq $22, 0($21)
        extll   $22, $20, $21
        and     $20, 7, $22
        cmplt   $22, 5, $22
        bne     $22, 2f
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP10($22)
        addq    $20, 3, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $22, 0($21)
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $20, VMS_SCR_TMP9($21)
        extlh   $22, $20, $22
        hw_ld/pq $21, VMS_SCR_TMP10($21)
        bis     $21, $22, $21
2:      addl    $21, 0, $21
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $20, VMS_SCR_TMP9($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1

vms_pal_st_lu:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_st/pq $23, VMS_SCR_TMP8($21)
        hw_st/pq $20, VMS_SCR_TMP9($21)
        hw_st/pq $22, VMS_SCR_TMP10($21)
        bsr     $23, vms_pal_va_to_pa_w
        and     $20, 3, $22
        bne     $22, 1f
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        hw_ld/pq $22, VMS_SCR_TMP10($22)
        hw_st/pl $22, 0($21)
        ret     $31, ($23), 1
1:      hw_ld/pq $22, 0($21)
        mskll   $22, $20, $22
        hw_mfpr $23, EV6_PAL_BASE
        lda     $23, VMS_SCR_OFF($23)
        hw_st/pq $21, VMS_SCR_TMP11($23)
        hw_ld/pq $21, VMS_SCR_TMP10($23)
        insll   $21, $20, $21
        bis     $22, $21, $22
        hw_ld/pq $21, VMS_SCR_TMP11($23)
        hw_st/pq $22, 0($21)
        and     $20, 7, $22
        cmplt   $22, 5, $22
        bne     $22, 2f
        addq    $20, 3, $20
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pq $22, 0($21)
        hw_mfpr $23, EV6_PAL_BASE
        lda     $23, VMS_SCR_OFF($23)
        hw_ld/pq $20, VMS_SCR_TMP9($23)
        msklh   $22, $20, $22
        hw_st/pq $21, VMS_SCR_TMP11($23)
        hw_ld/pq $21, VMS_SCR_TMP10($23)
        inslh   $21, $20, $21
        bis     $22, $21, $22
        hw_ld/pq $21, VMS_SCR_TMP11($23)
        hw_st/pq $22, 0($21)
2:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $20, VMS_SCR_TMP9($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1

vms_pal_ld_qu:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_st/pq $23, VMS_SCR_TMP8($21)
        hw_st/pq $20, VMS_SCR_TMP9($21)
        bsr     $23, vms_pal_va_to_pa
        and     $20, 7, $22
        bne     $22, 1f
        hw_ld/pq $21, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1
1:      hw_ld/pq $22, 0($21)
        extql   $22, $20, $21
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP10($22)
        addq    $20, 7, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $22, 0($21)
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_ld/pq $20, VMS_SCR_TMP9($21)
        extqh   $22, $20, $22
        hw_ld/pq $21, VMS_SCR_TMP10($21)
        bis     $21, $22, $21
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1

vms_pal_st_qu:
        hw_mfpr $21, EV6_PAL_BASE
        lda     $21, VMS_SCR_OFF($21)
        hw_st/pq $23, VMS_SCR_TMP8($21)
        hw_st/pq $20, VMS_SCR_TMP9($21)
        hw_st/pq $22, VMS_SCR_TMP10($21)
        bsr     $23, vms_pal_va_to_pa_w
        and     $20, 7, $22
        bne     $22, 1f
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        hw_ld/pq $22, VMS_SCR_TMP10($22)
        hw_st/pq $22, 0($21)
        ret     $31, ($23), 1
1:      hw_ld/pq $22, 0($21)
        mskql   $22, $20, $22
        hw_mfpr $23, EV6_PAL_BASE
        lda     $23, VMS_SCR_OFF($23)
        hw_st/pq $21, VMS_SCR_TMP11($23)
        hw_ld/pq $21, VMS_SCR_TMP10($23)
        insql   $21, $20, $21
        bis     $22, $21, $22
        hw_ld/pq $21, VMS_SCR_TMP11($23)
        hw_st/pq $22, 0($21)
        addq    $20, 7, $20
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pq $22, 0($21)
        hw_mfpr $23, EV6_PAL_BASE
        lda     $23, VMS_SCR_OFF($23)
        hw_ld/pq $20, VMS_SCR_TMP9($23)
        mskqh   $22, $20, $22
        hw_st/pq $21, VMS_SCR_TMP11($23)
        hw_ld/pq $21, VMS_SCR_TMP10($23)
        insqh   $21, $20, $21
        bis     $22, $21, $22
        hw_ld/pq $21, VMS_SCR_TMP11($23)
        hw_st/pq $22, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $20, VMS_SCR_TMP9($22)
        hw_ld/pq $23, VMS_SCR_TMP8($22)
        ret     $31, ($23), 1

; /* Absolute & Deferred Queue instructions ([AARM3] Part II-A Sec. 2.5)
;  *   INSQUEL/D (a0=pred/ptr, a1=entry): v0 = 1 if queue was empty, else 0
;  *   INSQUEQ/D (a0=pred/ptr, a1=entry): v0 = 1 if queue was empty, else 0
;  *   REMQUEL/D (a0=entry/ptr): r1 = entry, v0 = -1 already empty, 0 now empty, 1 else
;  *   REMQUEQ/D (a0=entry/ptr): r1 = entry, v0 = -1 already empty, 0 now empty, 1 else
;  */
vms_insqueld_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        addl    $16, 0, $20
        bsr     $23, vms_pal_ld_lu
        lda     $7, 0($21)              ; /* pred = *(int32*)a0 */
        br      $31, vms_insquel_body
vms_insquel_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        addl    $16, 0, $7              ; /* pred = sext32(a0) */
vms_insquel_body:
        addl    $17, 0, $5              ; /* entry = sext32(a1) */
        lda     $20, 0($7)
        bsr     $23, vms_pal_ld_lu
        lda     $4, 0($21)              ; /* next = pred->flink */
        ; /* Validate all 4 write targets before modifying memory */
        lda     $20, 0($7)
        bsr     $23, vms_pal_probe_w4   ; /* pred+0 */
        lda     $20, 0($5)
        bsr     $23, vms_pal_probe_w4   ; /* entry+0 */
        addq    $5, 4, $20
        bsr     $23, vms_pal_probe_w4   ; /* entry+4 */
        addq    $4, 4, $20
        bsr     $23, vms_pal_probe_w4   ; /* next+4 */
        ; /* Commit queue pointer updates */
        addq    $4, 4, $20
        lda     $22, 0($5)
        bsr     $23, vms_pal_st_lu      ; /* next->blink = entry */
        lda     $20, 0($5)
        lda     $22, 0($4)
        bsr     $23, vms_pal_st_lu      ; /* entry->flink = next */
        addq    $5, 4, $20
        lda     $22, 0($7)
        bsr     $23, vms_pal_st_lu      ; /* entry->blink = pred */
        lda     $20, 0($7)
        lda     $22, 0($5)
        bsr     $23, vms_pal_st_lu      ; /* pred->flink = entry */
        cmpeq   $4, $7, $0              ; /* v0 = 1 if queue was empty */
        hw_ret  ($6)

vms_insqueqd_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_ld_qu
        lda     $7, 0($21)              ; /* pred = *(uint64*)a0 */
        br      $31, vms_insqueq_body
vms_insqueq_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $7, 0($16)              ; /* pred = a0 */
vms_insqueq_body:
        lda     $5, 0($17)              ; /* entry = a1 */
        lda     $20, 0($7)
        bsr     $23, vms_pal_ld_qu
        lda     $4, 0($21)              ; /* next = pred->flink */
        ; /* Validate all 4 write targets before modifying memory */
        lda     $20, 0($7)
        bsr     $23, vms_pal_probe_w8   ; /* pred+0 */
        lda     $20, 0($5)
        bsr     $23, vms_pal_probe_w8   ; /* entry+0 */
        addq    $5, 8, $20
        bsr     $23, vms_pal_probe_w8   ; /* entry+8 */
        addq    $4, 8, $20
        bsr     $23, vms_pal_probe_w8   ; /* next+8 */
        ; /* Commit queue pointer updates */
        addq    $4, 8, $20
        lda     $22, 0($5)
        bsr     $23, vms_pal_st_qu      ; /* next->blink = entry */
        lda     $20, 0($5)
        lda     $22, 0($4)
        bsr     $23, vms_pal_st_qu      ; /* entry->flink = next */
        addq    $5, 8, $20
        lda     $22, 0($7)
        bsr     $23, vms_pal_st_qu      ; /* entry->blink = pred */
        lda     $20, 0($7)
        lda     $22, 0($5)
        bsr     $23, vms_pal_st_qu      ; /* pred->flink = entry */
        cmpeq   $4, $7, $0              ; /* v0 = 1 if queue was empty */
        hw_ret  ($6)

vms_remqueld_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        addl    $16, 0, $20
        bsr     $23, vms_pal_ld_lu
        lda     $7, 0($21)              ; /* entry = *(int32*)a0 */
        br      $31, vms_remquel_body
vms_remquel_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        addl    $16, 0, $7              ; /* entry = sext32(a0) */
vms_remquel_body:
        lda     $20, 0($7)
        bsr     $23, vms_pal_ld_lu
        lda     $4, 0($21)              ; /* s = entry->flink */
        addq    $7, 4, $20
        bsr     $23, vms_pal_ld_lu
        lda     $5, 0($21)              ; /* p = entry->blink */
        cmpeq   $7, $5, $21
        bne     $21, 1f                 ; /* already empty */
        lda     $20, 0($5)
        bsr     $23, vms_pal_probe_w4   ; /* p+0 */
        addq    $4, 4, $20
        bsr     $23, vms_pal_probe_w4   ; /* s+4 */
        addq    $4, 4, $20
        lda     $22, 0($5)
        bsr     $23, vms_pal_st_lu      ; /* s->blink = p */
        lda     $20, 0($5)
        lda     $22, 0($4)
        bsr     $23, vms_pal_st_lu      ; /* p->flink = s */
        lda     $1, 0($7)
        cmpeq   $4, $5, $0
        xor     $0, 1, $0               ; /* 0 if now empty, 1 if entries remain */
        hw_ret  ($6)
1:      lda     $0, -1($31)
        lda     $1, 0($7)
        hw_ret  ($6)

vms_remqueqd_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_ld_qu
        lda     $7, 0($21)              ; /* entry = *(uint64*)a0 */
        br      $31, vms_remqueq_body
vms_remqueq_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $7, 0($16)              ; /* entry = a0 */
vms_remqueq_body:
        lda     $20, 0($7)
        bsr     $23, vms_pal_ld_qu
        lda     $4, 0($21)              ; /* s = entry->flink */
        addq    $7, 8, $20
        bsr     $23, vms_pal_ld_qu
        lda     $5, 0($21)              ; /* p = entry->blink */
        cmpeq   $7, $5, $21
        bne     $21, 1f                 ; /* already empty */
        lda     $20, 0($5)
        bsr     $23, vms_pal_probe_w8   ; /* p+0 */
        addq    $4, 8, $20
        bsr     $23, vms_pal_probe_w8   ; /* s+8 */
        addq    $4, 8, $20
        lda     $22, 0($5)
        bsr     $23, vms_pal_st_qu      ; /* s->blink = p */
        lda     $20, 0($5)
        lda     $22, 0($4)
        bsr     $23, vms_pal_st_qu      ; /* p->flink = s */
        lda     $1, 0($7)
        cmpeq   $4, $5, $0
        xor     $0, 1, $0               ; /* 0 if now empty, 1 if entries remain */
        hw_ret  ($6)
1:      lda     $0, -1($31)
        lda     $1, 0($7)
        hw_ret  ($6)

; /* Interlocked queues (INSQHI/TI/Q/L, REMQHI/TI/Q/L) - fault-atomic */
vms_insqhil_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pl $4, 0($21)
        blbs    $4, 9f
        beq     $4, 1f
        addq    $16, $4, $4             ; /* $4 = old_head */
        ; /* Translate all write targets before modifying memory */
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP9($22) ; /* PA(entry) */
        addq    $4, 4, $20
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(old_head+4) */
        subl    $17, $4, $5
        hw_st/pl $5, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP9($22)
        subl    $4, $17, $5
        hw_st/pl $5, 0($21)
        subl    $16, $17, $5
        hw_st/pl $5, 4($21)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subl    $17, $16, $5
        hw_st/pl $5, 0($21)
        lda     $0, 0($31)
        hw_ret  ($6)
1:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        subl    $16, $17, $5
        hw_st/pl $5, 0($21)
        hw_st/pl $5, 4($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subl    $17, $16, $5
        hw_st/pl $5, 0($21)
        hw_st/pl $5, 4($21)
        lda     $0, 1($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

vms_insqtil_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pl $4, 0($21)
        blbs    $4, 9f
        beq     $4, 1f
        hw_ld/pl $4, 4($21)
        addq    $16, $4, $4             ; /* $4 = old_tail */
        ; /* Translate all write targets before modifying memory */
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP9($22) ; /* PA(entry) */
        lda     $20, 0($4)
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(old_tail) */
        subl    $17, $4, $5
        hw_st/pl $5, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP9($22)
        subl    $16, $17, $5
        hw_st/pl $5, 0($21)
        subl    $4, $17, $5
        hw_st/pl $5, 4($21)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subl    $17, $16, $5
        hw_st/pl $5, 4($21)
        lda     $0, 0($31)
        hw_ret  ($6)
1:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        subl    $16, $17, $5
        hw_st/pl $5, 0($21)
        hw_st/pl $5, 4($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subl    $17, $16, $5
        hw_st/pl $5, 0($21)
        hw_st/pl $5, 4($21)
        lda     $0, 1($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

vms_insqhiq_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pq $4, 0($21)
        blbs    $4, 9f
        beq     $4, 1f
        addq    $16, $4, $4             ; /* $4 = old_head */
        ; /* Translate all write targets before modifying memory */
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP9($22) ; /* PA(entry) */
        addq    $4, 8, $20
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(old_head+8) */
        subq    $17, $4, $5
        hw_st/pq $5, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP9($22)
        subq    $4, $17, $5
        hw_st/pq $5, 0($21)
        subq    $16, $17, $5
        hw_st/pq $5, 8($21)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subq    $17, $16, $5
        hw_st/pq $5, 0($21)
        lda     $0, 0($31)
        hw_ret  ($6)
1:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        subq    $16, $17, $5
        hw_st/pq $5, 0($21)
        hw_st/pq $5, 8($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subq    $17, $16, $5
        hw_st/pq $5, 0($21)
        hw_st/pq $5, 8($21)
        lda     $0, 1($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

vms_insqtiq_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pq $4, 0($21)
        blbs    $4, 9f
        beq     $4, 1f
        hw_ld/pq $4, 8($21)
        addq    $16, $4, $4             ; /* $4 = old_tail */
        ; /* Translate all write targets before modifying memory */
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP9($22) ; /* PA(entry) */
        lda     $20, 0($4)
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(old_tail) */
        subq    $17, $4, $5
        hw_st/pq $5, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP9($22)
        subq    $16, $17, $5
        hw_st/pq $5, 0($21)
        subq    $4, $17, $5
        hw_st/pq $5, 8($21)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subq    $17, $16, $5
        hw_st/pq $5, 8($21)
        lda     $0, 0($31)
        hw_ret  ($6)
1:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        lda     $20, 0($17)
        bsr     $23, vms_pal_va_to_pa_w
        subq    $16, $17, $5
        hw_st/pq $5, 0($21)
        hw_st/pq $5, 8($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subq    $17, $16, $5
        hw_st/pq $5, 0($21)
        hw_st/pq $5, 8($21)
        lda     $0, 1($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

vms_remqhil_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pl $4, 0($21)
        blbs    $4, 9f
        beq     $4, 8f
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        addq    $16, $4, $4             ; /* $4 = removed entry a */
        lda     $20, 0($4)
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pl $5, 0($21)
        addq    $4, $5, $5              ; /* $5 = next entry b */
        cmpeq   $5, $16, $7
        bne     $7, 2f
        addq    $5, 4, $20
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(b+4) */
        subl    $16, $5, $7
        hw_st/pl $7, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subl    $5, $16, $7
        hw_st/pl $7, 0($21)
        lda     $1, 0($4)
        lda     $0, 1($31)
        hw_ret  ($6)
2:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        hw_st/pl $31, 0($21)
        hw_st/pl $31, 4($21)
        lda     $1, 0($4)
        lda     $0, 2($31)
        hw_ret  ($6)
8:      lda     $0, 0($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

vms_remqtil_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pl $4, 0($21)
        blbs    $4, 9f
        beq     $4, 8f
        hw_ld/pl $5, 4($21)
        cmpeq   $4, $5, $7
        bne     $7, vms_remqhil_handler
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        addq    $16, $5, $4             ; /* $4 = removed tail c */
        addq    $4, 4, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pl $5, 0($21)
        addq    $4, $5, $5              ; /* $5 = prev b */
        lda     $20, 0($5)
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(b) */
        subl    $16, $5, $7
        hw_st/pl $7, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subl    $5, $16, $7
        hw_st/pl $7, 4($21)
        lda     $1, 0($4)
        lda     $0, 1($31)
        hw_ret  ($6)
8:      lda     $0, 0($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

vms_remqhiq_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pq $4, 0($21)
        blbs    $4, 9f
        beq     $4, 8f
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        addq    $16, $4, $4             ; /* $4 = removed entry a */
        lda     $20, 0($4)
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $5, 0($21)
        addq    $4, $5, $5              ; /* $5 = next b */
        cmpeq   $5, $16, $7
        bne     $7, 2f
        addq    $5, 8, $20
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(b+8) */
        subq    $16, $5, $7
        hw_st/pq $7, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subq    $5, $16, $7
        hw_st/pq $7, 0($21)
        lda     $1, 0($4)
        lda     $0, 1($31)
        hw_ret  ($6)
2:      hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        hw_st/pq $31, 0($21)
        hw_st/pq $31, 8($21)
        lda     $1, 0($4)
        lda     $0, 2($31)
        hw_ret  ($6)
8:      lda     $0, 0($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

vms_remqtiq_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        lda     $20, 0($16)
        bsr     $23, vms_pal_va_to_pa_w
        hw_ld/pq $4, 0($21)
        blbs    $4, 9f
        beq     $4, 8f
        hw_ld/pq $5, 8($21)
        cmpeq   $4, $5, $7
        bne     $7, vms_remqhiq_handler
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $21, VMS_SCR_TMP8($22) ; /* PA(header) */
        addq    $16, $5, $4             ; /* $4 = removed tail c */
        addq    $4, 8, $20
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pq $5, 0($21)
        addq    $4, $5, $5              ; /* $5 = prev b */
        lda     $20, 0($5)
        bsr     $23, vms_pal_va_to_pa_w ; /* $21 = PA(b) */
        subq    $16, $5, $7
        hw_st/pq $7, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $21, VMS_SCR_TMP8($22)
        subq    $5, $16, $7
        hw_st/pq $7, 8($21)
        lda     $1, 0($4)
        lda     $0, 1($31)
        hw_ret  ($6)
8:      lda     $0, 0($31)
        hw_ret  ($6)
9:      lda     $0, -1($31)
        hw_ret  ($6)

; /* AMOVRR (0xA0) & AMOVRM (0xA1) */
vms_amov_write_sized:
        ; /* $4=val, $20=dst_va, $5=len(0=B,1=W,2=L,3=Q), $22=ret */
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $4, VMS_SCR_TMP8($7)
        hw_st/pq $5, VMS_SCR_TMP9($7)
        hw_st/pq $22, VMS_SCR_TMP10($7)
        bsr     $23, vms_pal_va_to_pa_w
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_SCR_TMP8($7)
        hw_ld/pq $5, VMS_SCR_TMP9($7)
        hw_ld/pq $22, VMS_SCR_TMP10($7)
        and     $5, 3, $5
        beq     $5, 1f
        cmpeq   $5, 1, $7
        bne     $7, 2f
        cmpeq   $5, 2, $7
        bne     $7, 3f
        hw_st/pq $4, 0($21)
        ret     $31, ($22), 1
1:      bic     $21, 7, $7
        hw_ld/pq $5, 0($7)
        mskbl   $5, $21, $5
        insbl   $4, $21, $4
        bis     $5, $4, $5
        hw_st/pq $5, 0($7)
        ret     $31, ($22), 1
2:      bic     $21, 7, $7
        hw_ld/pq $5, 0($7)
        mskwl   $5, $21, $5
        inswl   $4, $21, $4
        bis     $5, $4, $5
        hw_st/pq $5, 0($7)
        ret     $31, ($22), 1
3:      hw_st/pl $4, 0($21)
        ret     $31, ($22), 1

; /* Save architectural R20 (a4) and R21 (a5) by briefly clearing EV6_I_CTL.SDE */
vms_amov_fetch_a4_a5:
        hw_st/pq $2, VMS_SCR_ALGN_R2($7)
        hw_st/pq $3, VMS_SCR_ALGN_R3($7)
        lda     $2, 0($7)               ; /* non-shadow PA(VMS_SCR_OFF) */
        hw_mfpr $3, EV6_I_CTL           ; /* non-shadow saved EV6_I_CTL */
        lda     $4, 1($31)
        sll     $4, 20, $4
        bic     $3, $4, $4
        hw_mtpr $4, EV6_I_CTL           ; /* SDE = 0: $20/$21 are architectural */
        hw_st/pq $20, VMS_SCR_AMOV_A4($2)
        hw_st/pq $21, VMS_SCR_AMOV_A5($2)
        hw_mtpr $3, EV6_I_CTL           ; /* SDE = 1 */
        hw_ld/pq $2, VMS_SCR_ALGN_R2($7)
        hw_ld/pq $3, VMS_SCR_ALGN_R3($7)
        ret     $31, ($23), 1

vms_amovrr_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $6, VMS_SCR_TMP11($7)
        bsr     $23, vms_amov_fetch_a4_a5
        lda     $4, 0($16)
        lda     $20, 0($17)
        lda     $5, 0($18)
        bsr     $22, vms_amov_write_sized
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        lda     $4, 0($19)
        hw_ld/pq $20, VMS_SCR_AMOV_A4($7)
        hw_ld/pq $5, VMS_SCR_AMOV_A5($7)
        bsr     $22, vms_amov_write_sized
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $6, VMS_SCR_TMP11($7)
        lda     $18, 1($31)
        hw_ret  ($6)

vms_amovrm_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_st/pq $6, VMS_SCR_TMP11($7)
        bsr     $23, vms_amov_fetch_a4_a5
        lda     $4, 0($16)
        lda     $20, 0($17)
        lda     $5, 0($18)
        bsr     $22, vms_amov_write_sized
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $4, VMS_SCR_AMOV_A5($7)
        and     $4, 0x3F, $4
        lda     $5, 0($19)              ; /* src */
        hw_ld/pq $6, VMS_SCR_AMOV_A4($7) ; /* dst */
1:      beq     $4, 2f
        lda     $20, 0($5)
        bsr     $23, vms_pal_va_to_pa
        hw_ld/pl $7, 0($21)
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_st/pq $7, VMS_SCR_TMP8($22)
        lda     $20, 0($6)
        bsr     $23, vms_pal_va_to_pa_w
        hw_mfpr $22, EV6_PAL_BASE
        lda     $22, VMS_SCR_OFF($22)
        hw_ld/pq $7, VMS_SCR_TMP8($22)
        hw_st/pl $7, 0($21)
        addq    $5, 4, $5
        addq    $6, 4, $6
        subq    $4, 1, $4
        br      $31, 1b
2:      hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_ld/pq $6, VMS_SCR_TMP11($7)
        lda     $18, 1($31)
        hw_ret  ($6)

; /* Unaligned access fixup ([AARM3] Part II-A Sec. 6.3.1) */
vms_algn_handler:
        hw_mfpr $7, EV6_PAL_BASE
        lda     $7, VMS_SCR_OFF($7)
        hw_mfpr $4, EV6_VA
        hw_mfpr $5, EV6_MM_STAT
        hw_st/pq $4, VMS_SCR_ALGN_VA($7)
        hw_st/pq $5, VMS_SCR_ALGN_MM($7)
        srl     $5, 11, $6
        and     $6, 0x3F, $6
        cmpeq   $6, 0x0C, $21           ; /* LDWU */
        bne     $21, 1f
        cmpeq   $6, 0x0D, $21           ; /* STW */
        bne     $21, 1f
        cmpeq   $6, 0x28, $21           ; /* LDL */
        bne     $21, 2f
        cmpeq   $6, 0x2C, $21           ; /* STL */
        bne     $21, 2f
        cmpeq   $6, 0x29, $21           ; /* LDQ */
        bne     $21, 3f
        cmpeq   $6, 0x2D, $21           ; /* STQ */
        bne     $21, 3f
        lda     $4, SCB_RSVI($31)
        br      $31, vms_post_scb_same_ipl
1:      lda     $5, 2($31)
        br      $31, 4f
2:      lda     $5, 4($31)
        br      $31, 4f
3:      lda     $5, 8($31)
4:      hw_st/pq $5, VMS_SCR_ALGN_SZ($7)
        bic     $4, 7, $20
        bsr     $23, vms_pal_va_to_pa_algn
        hw_st/pq $21, VMS_SCR_ALGN_PALO($7)
        hw_ld/pq $4, VMS_SCR_ALGN_VA($7)
        hw_ld/pq $5, VMS_SCR_ALGN_SZ($7)
        addq    $4, $5, $20
        subq    $20, 1, $20
        bic     $20, 7, $20
        bic     $4, 7, $4
        cmpeq   $4, $20, $22
        bne     $22, 5f
        bsr     $23, vms_pal_va_to_pa_algn
5:      hw_st/pq $21, VMS_SCR_ALGN_PAHI($7)

        hw_ld/pq $4, VMS_SCR_ALGN_VA($7)
        hw_ld/pq $5, VMS_SCR_ALGN_MM($7)
        hw_ld/pq $6, VMS_SCR_ALGN_PALO($7)
        hw_ld/pq $20, VMS_SCR_ALGN_PAHI($7)
        srl     $5, 11, $21
        and     $21, 0x3F, $21
        cmpeq   $21, 0x0C, $22          ; /* LDWU */
        bne     $22, vms_algn_ldwu
        cmpeq   $21, 0x28, $22          ; /* LDL */
        bne     $22, vms_algn_ldl
        cmpeq   $21, 0x29, $22          ; /* LDQ */
        bne     $22, vms_algn_ldq

        ; /* Store (STW=0x0D, STL=0x2C, STQ=0x2D): fetch Ra */
        srl     $5, 6, $4
        and     $4, 0x1F, $4
        bsr     $23, vms_algn_get_reg     ; /* $5 = R[Ra] */
        hw_ld/pq $4, VMS_SCR_ALGN_VA($7)
        hw_ld/pq $6, VMS_SCR_ALGN_PALO($7)
        hw_ld/pq $20, VMS_SCR_ALGN_PAHI($7)
        hw_ld/pq $21, VMS_SCR_ALGN_MM($7)
        srl     $21, 11, $21
        and     $21, 0x3F, $21
        cmpeq   $21, 0x0D, $22
        bne     $22, vms_algn_stw
        cmpeq   $21, 0x2C, $22
        bne     $22, vms_algn_stl

        ; /* STQ */
        hw_ld/pq $21, 0($6)
        mskql   $21, $4, $21
        insql   $5, $4, $22
        bis     $21, $22, $21
        hw_st/pq $21, 0($6)
        cmpeq   $6, $20, $22
        bne     $22, vms_algn_finish
        hw_ld/pq $21, 0($20)
        mskqh   $21, $4, $21
        insqh   $5, $4, $22
        bis     $21, $22, $21
        hw_st/pq $21, 0($20)
        br      $31, vms_algn_finish

vms_algn_stw:
        hw_ld/pq $21, 0($6)
        mskwl   $21, $4, $21
        inswl   $5, $4, $22
        bis     $21, $22, $21
        hw_st/pq $21, 0($6)
        cmpeq   $6, $20, $22
        bne     $22, vms_algn_finish
        hw_ld/pq $21, 0($20)
        mskwh   $21, $4, $21
        inswh   $5, $4, $22
        bis     $21, $22, $21
        hw_st/pq $21, 0($20)
        br      $31, vms_algn_finish

vms_algn_stl:
        hw_ld/pq $21, 0($6)
        mskll   $21, $4, $21
        insll   $5, $4, $22
        bis     $21, $22, $21
        hw_st/pq $21, 0($6)
        cmpeq   $6, $20, $22
        bne     $22, vms_algn_finish
        hw_ld/pq $21, 0($20)
        msklh   $21, $4, $21
        inslh   $5, $4, $22
        bis     $21, $22, $21
        hw_st/pq $21, 0($20)
        br      $31, vms_algn_finish

vms_algn_ldwu:
        hw_ld/pq $21, 0($6)
        hw_ld/pq $22, 0($20)
        extwl   $21, $4, $5
        extwh   $22, $4, $22
        bis     $5, $22, $5
        br      $31, vms_algn_ld_wb

vms_algn_ldl:
        hw_ld/pq $21, 0($6)
        hw_ld/pq $22, 0($20)
        extll   $21, $4, $5
        extlh   $22, $4, $22
        bis     $5, $22, $5
        addl    $31, $5, $5
        br      $31, vms_algn_ld_wb

vms_algn_ldq:
        hw_ld/pq $21, 0($6)
        hw_ld/pq $22, 0($20)
        extql   $21, $4, $5
        extqh   $22, $4, $22
        bis     $5, $22, $5

vms_algn_ld_wb:
        hw_ld/pq $4, VMS_SCR_ALGN_MM($7)
        srl     $4, 6, $4
        and     $4, 0x1F, $4
        bsr     $23, vms_algn_set_reg

vms_algn_finish:
        hw_mfpr $6, EV6_EXC_ADDR
        bic     $6, 3, $6
        addq    $6, 4, $6
        hw_mtpr $6, EV6_EXC_ADDR
        hw_ld/pq $4, VMS_SCR_DATFX($7)
        and     $4, 1, $4
        bne     $4, 1f
        hw_ld/pq $5, VMS_SCR_ALGN_VA($7)
        hw_ld/pq $6, VMS_SCR_ALGN_MM($7)
        and     $6, 1, $6
        lda     $4, SCB_ALIGN($31)
        br      $31, vms_post_scb_fault_same_ipl
1:      hw_ret  ($6)

; /* $4 = reg (0..31), returns $5 = R[reg]; $7 = PA(VMS_SCR_OFF), $23 = ret */
vms_algn_get_reg:
        hw_st/pq $0, VMS_SCR_ALGN_R0($7)
        hw_st/pq $1, VMS_SCR_ALGN_R1($7)
        hw_st/pq $2, VMS_SCR_ALGN_R2($7)
        hw_st/pq $3, VMS_SCR_ALGN_R3($7)
        hw_mfpr $1, EV6_I_CTL
        hw_st/pq $1, VMS_SCR_ALGN_ICTL($7)
        lda     $0, 0($4)
        lda     $3, 0($7)
        lda     $2, 1($31)
        sll     $2, 20, $2
        bic     $1, $2, $1
        hw_mtpr $1, EV6_I_CTL           ; /* SDE = 0 */
        bsr     $2, 1f
1:      lda     $2, (vms_algn_rd_tbl - 1b)($2)
        s8addq  $0, $2, $2
        jmp     $31, ($2)
vms_algn_rd_done:
        hw_ld/pq $2, VMS_SCR_ALGN_ICTL($3)
        hw_mtpr $2, EV6_I_CTL           ; /* SDE = 1 */
        lda     $5, 0($1)
        hw_ld/pq $0, VMS_SCR_ALGN_R0($7)
        hw_ld/pq $1, VMS_SCR_ALGN_R1($7)
        hw_ld/pq $2, VMS_SCR_ALGN_R2($7)
        hw_ld/pq $3, VMS_SCR_ALGN_R3($7)
        ret     $31, ($23), 1

; /* $4 = reg (0..31), $5 = val; $7 = PA(VMS_SCR_OFF), $23 = ret */
vms_algn_set_reg:
        hw_st/pq $0, VMS_SCR_ALGN_R0($7)
        hw_st/pq $1, VMS_SCR_ALGN_R1($7)
        hw_st/pq $2, VMS_SCR_ALGN_R2($7)
        hw_st/pq $3, VMS_SCR_ALGN_R3($7)
        hw_st/pq $5, VMS_SCR_ALGN_VAL($7)
        hw_mfpr $1, EV6_I_CTL
        hw_st/pq $1, VMS_SCR_ALGN_ICTL($7)
        lda     $0, 0($4)
        lda     $3, 0($7)
        lda     $2, 1($31)
        sll     $2, 20, $2
        bic     $1, $2, $1
        hw_mtpr $1, EV6_I_CTL           ; /* SDE = 0 */
        hw_ld/pq $1, VMS_SCR_ALGN_VAL($3)
        bsr     $2, 1f
1:      lda     $2, (vms_algn_wr_tbl - 1b)($2)
        s8addq  $0, $2, $2
        jmp     $31, ($2)
vms_algn_wr_done:
        hw_ld/pq $2, VMS_SCR_ALGN_ICTL($3)
        hw_mtpr $2, EV6_I_CTL           ; /* SDE = 1 */
        hw_ld/pq $0, VMS_SCR_ALGN_R0($7)
        hw_ld/pq $1, VMS_SCR_ALGN_R1($7)
        hw_ld/pq $2, VMS_SCR_ALGN_R2($7)
        hw_ld/pq $3, VMS_SCR_ALGN_R3($7)
        ret     $31, ($23), 1

        .align  3
vms_algn_rd_tbl:
        hw_ld/pq $1, VMS_SCR_ALGN_R0($3)
        br      $31, vms_algn_rd_done
        hw_ld/pq $1, VMS_SCR_ALGN_R1($3)
        br      $31, vms_algn_rd_done
        hw_ld/pq $1, VMS_SCR_ALGN_R2($3)
        br      $31, vms_algn_rd_done
        hw_ld/pq $1, VMS_SCR_ALGN_R3($3)
        br      $31, vms_algn_rd_done
        lda     $1, 0($4)
        br      $31, vms_algn_rd_done
        lda     $1, 0($5)
        br      $31, vms_algn_rd_done
        lda     $1, 0($6)
        br      $31, vms_algn_rd_done
        lda     $1, 0($7)
        br      $31, vms_algn_rd_done
        lda     $1, 0($8)
        br      $31, vms_algn_rd_done
        lda     $1, 0($9)
        br      $31, vms_algn_rd_done
        lda     $1, 0($10)
        br      $31, vms_algn_rd_done
        lda     $1, 0($11)
        br      $31, vms_algn_rd_done
        lda     $1, 0($12)
        br      $31, vms_algn_rd_done
        lda     $1, 0($13)
        br      $31, vms_algn_rd_done
        lda     $1, 0($14)
        br      $31, vms_algn_rd_done
        lda     $1, 0($15)
        br      $31, vms_algn_rd_done
        lda     $1, 0($16)
        br      $31, vms_algn_rd_done
        lda     $1, 0($17)
        br      $31, vms_algn_rd_done
        lda     $1, 0($18)
        br      $31, vms_algn_rd_done
        lda     $1, 0($19)
        br      $31, vms_algn_rd_done
        lda     $1, 0($20)
        br      $31, vms_algn_rd_done
        lda     $1, 0($21)
        br      $31, vms_algn_rd_done
        lda     $1, 0($22)
        br      $31, vms_algn_rd_done
        lda     $1, 0($23)
        br      $31, vms_algn_rd_done
        lda     $1, 0($24)
        br      $31, vms_algn_rd_done
        lda     $1, 0($25)
        br      $31, vms_algn_rd_done
        lda     $1, 0($26)
        br      $31, vms_algn_rd_done
        lda     $1, 0($27)
        br      $31, vms_algn_rd_done
        lda     $1, 0($28)
        br      $31, vms_algn_rd_done
        lda     $1, 0($29)
        br      $31, vms_algn_rd_done
        lda     $1, 0($30)
        br      $31, vms_algn_rd_done
        lda     $1, 0($31)
        br      $31, vms_algn_rd_done

        .align  3
vms_algn_wr_tbl:
        hw_st/pq $1, VMS_SCR_ALGN_R0($3)
        br      $31, vms_algn_wr_done
        hw_st/pq $1, VMS_SCR_ALGN_R1($3)
        br      $31, vms_algn_wr_done
        hw_st/pq $1, VMS_SCR_ALGN_R2($3)
        br      $31, vms_algn_wr_done
        hw_st/pq $1, VMS_SCR_ALGN_R3($3)
        br      $31, vms_algn_wr_done
        lda     $4, 0($1)
        br      $31, vms_algn_wr_done
        lda     $5, 0($1)
        br      $31, vms_algn_wr_done
        lda     $6, 0($1)
        br      $31, vms_algn_wr_done
        lda     $7, 0($1)
        br      $31, vms_algn_wr_done
        lda     $8, 0($1)
        br      $31, vms_algn_wr_done
        lda     $9, 0($1)
        br      $31, vms_algn_wr_done
        lda     $10, 0($1)
        br      $31, vms_algn_wr_done
        lda     $11, 0($1)
        br      $31, vms_algn_wr_done
        lda     $12, 0($1)
        br      $31, vms_algn_wr_done
        lda     $13, 0($1)
        br      $31, vms_algn_wr_done
        lda     $14, 0($1)
        br      $31, vms_algn_wr_done
        lda     $15, 0($1)
        br      $31, vms_algn_wr_done
        lda     $16, 0($1)
        br      $31, vms_algn_wr_done
        lda     $17, 0($1)
        br      $31, vms_algn_wr_done
        lda     $18, 0($1)
        br      $31, vms_algn_wr_done
        lda     $19, 0($1)
        br      $31, vms_algn_wr_done
        lda     $20, 0($1)
        br      $31, vms_algn_wr_done
        lda     $21, 0($1)
        br      $31, vms_algn_wr_done
        lda     $22, 0($1)
        br      $31, vms_algn_wr_done
        lda     $23, 0($1)
        br      $31, vms_algn_wr_done
        lda     $24, 0($1)
        br      $31, vms_algn_wr_done
        lda     $25, 0($1)
        br      $31, vms_algn_wr_done
        lda     $26, 0($1)
        br      $31, vms_algn_wr_done
        lda     $27, 0($1)
        br      $31, vms_algn_wr_done
        lda     $28, 0($1)
        br      $31, vms_algn_wr_done
        lda     $29, 0($1)
        br      $31, vms_algn_wr_done
        lda     $30, 0($1)
        br      $31, vms_algn_wr_done
        bis     $31, $31, $31
        br      $31, vms_algn_wr_done

; /* CALL_PAL RSCC (0x9D): Read 64-bit System Cycle Counter ([AARM3] Part II-A Sec. 2.18)
;  * Workaround/contract for OpenVMS Alpha EXE$WAIT_US: EXE$WAIT_US computes a 64-bit
;  * target (start + delta) and spins with CMPULE until RSCC > target. Raw 32-bit RPCC
;  * leaves bits <63:32> zero, hanging forever whenever start + delta wraps past 2^32.
;  * Maintain a 64-bit monotonic counter in VMS_SCR_SCC_STATE (<63:32>=wraps, <31:0>=last_pcc). */
vms_rscc_handler:
        hw_mfpr $6, EV6_EXC_ADDR
        rpcc    $4
        zapnot  $4, 0x0F, $4
        hw_mfpr $5, EV6_PAL_BASE
        lda     $5, VMS_SCR_OFF($5)
        hw_ld/pq $7, VMS_SCR_SCC_STATE($5)
        zapnot  $7, 0x0F, $20
        srl     $7, 32, $21
        cmpult  $4, $20, $22
        addq    $21, $22, $21
        sll     $21, 32, $21
        bis     $21, $4, $0
        hw_st/pq $0, VMS_SCR_SCC_STATE($5)
        hw_ret  ($6)

        .org    0x8000
pal_ev6_vms_end:
