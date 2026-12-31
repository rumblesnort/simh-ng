; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * pal_ev6_verify.S - Clean-room EV6 PALcode & Clipper 21272 verification suite
;  * Loaded at PA 0x400000, entered via KSEG 0xFFFFFC0000400000 in kernel mode.
;  */

        .include "../include/clipper_hw.inc"

        .text
        .globl  _start
_start:
        ; /* 1. Verify HWRPB at KSEG 0xFFFFFC0000080000 */
        lda     $10, -4($31)
        sll     $10, 40, $10            ; /* 0xFFFFFC0000000000 */
        lda     $1, 8($31)
        sll     $1, 16, $1
        bis     $10, $1, $11            ; /* $11 = HWRPB KSEG */
        ldq     $1, 0x50($11)           ; /* sys_type (HWRPB_SYSTYPE = 0x50) */
        cmpeq   $1, HWRPB_SYS_TYPE, $2
        beq     $2, test_fail

        ; /* 2. Test whami, rdps, swpipl */
        call_pal 0x3C                   ; /* whami */
        bne     $0, test_fail
        call_pal 0x36                   ; /* rdps */
        bne     $0, test_fail
        lda     $16, 7($31)
        call_pal 0x35                   ; /* swpipl(7) */
        lda     $16, 5($31)
        call_pal 0x35                   ; /* swpipl(5) */
        lda     $16, 7($31)
        call_pal 0x35                   ; /* swpipl(7) */

        ; /* 3. Test wrusp / rdusp */
        lda     $16, 0x1234($31)
        call_pal 0x38                   ; /* wrusp */
        call_pal 0x3A                   ; /* rdusp */
        lda     $1, 0x1234($31)
        cmpeq   $0, $1, $1
        beq     $1, test_fail

        ; /* 4. Test wrval / rdval */
        lda     $16, 0x5678($31)
        call_pal 0x31                   ; /* wrval */
        call_pal 0x32                   ; /* rdval */
        lda     $1, 0x5678($31)
        cmpeq   $0, $1, $1
        beq     $1, test_fail

        ; /* 5. Test wrunique / rdunique */
        lda     $16, 0x4242($31)
        call_pal 0x9F                   ; /* wrunique */
        call_pal 0x9E                   ; /* rdunique */
        lda     $1, 0x4242($31)
        cmpeq   $0, $1, $1
        beq     $1, test_fail

        ; /* 6. Test wrfen, imb, draina, tbi */
        lda     $16, 1($31)
        call_pal 0x2B                   ; /* wrfen(1) */
        call_pal 0x86                   ; /* imb */
        call_pal 0x02                   ; /* draina */
        lda     $16, -2($31)
        call_pal 0x33                   ; /* tbi(-2) */

        ; /* 7. Test wrent(entSys, 5) + callsys + retsys */
        bsr     $16, 1f
1:      lda     $16, (sys_handler - 1b)($16)
        lda     $17, 5($31)             ; /* OSF_WRENT_SYS = 5 -> 0x28 */
        call_pal 0x34                   ; /* wrent */
        lda     $0, 0($31)
        call_pal 0x83                   ; /* callsys */
        cmpeq   $0, 0x77, $1
        beq     $1, test_fail

        ; /* 8. Test Tsunami Cchip CSR read (0xFFFFFD01A0000000) */
        lda     $1, -3($31)
        sll     $1, 40, $1              ; /* 0xFFFFFD0000000000 */
        lda     $2, 1($31)
        sll     $2, 32, $2
        bis     $1, $2, $1
        lda     $2, 0xA0($31)
        sll     $2, 24, $2
        bis     $1, $2, $1              ; /* KSEG Cchip base */
        ldq     $2, 0($1)               ; /* Read CSC */

        ; /* 9. Switch to OpenVMS EV6 PALcode via SWPPAL(1, vms_entry, vms_pcb, vptb) */
        lda     $10, -4($31)
        sll     $10, 40, $10            ; /* 0xFFFFFC0000000000 (KSEG) */
        lda     $18, 0x20($31)
        sll     $18, 12, $18            ; /* 0x20000 */
        lda     $18, 0x2000($18)        ; /* $18 = 0x22000? no, use 0x92000 for VMS PCB */
        lda     $18, 9($31)
        sll     $18, 16, $18
        lda     $18, 0x2000($18)        ; /* $18 = 0x92000 (PA) */
        bis     $10, $18, $1
        lda     $2, 0x200F($31)
        sll     $2, 16, $2
        lda     $3, 0x0E($31)
        sll     $3, 12, $3
        bis     $2, $3, $2              ; /* $2 = 0x200FE000 (KSP) */
        stq     $2, 0x00($1)            ; /* VMS_PCB_KSP */
        lda     $2, 0x42($31)           ; /* L1PT_PA >> 13 = 0x42 */
        stq     $2, 0x20($1)            ; /* VMS_PCB_PTBR */
        stq     $31, 0x28($1)           ; /* VMS_PCB_ASN */
        stq     $31, 0x30($1)           ; /* VMS_PCB_ASTSR_EN */
        stq     $31, 0x38($1)           ; /* VMS_PCB_FEN */
        lda     $16, 1($31)             ; /* a0 = 1 (OpenVMS) */
        bsr     $17, 7f
7:      lda     $17, (vms_entry - 7b)($17)
        lda     $19, 2($31)
        sll     $19, 32, $19            ; /* a3 = VPTB */
        call_pal 0x0A                   ; /* SWPPAL */
        br      $31, test_fail

vms_entry:
        bne     $0, test_fail
        ; /* Test MTPR_PRBR / MFPR_PRBR (0x14 / 0x13) */
        lda     $16, 0x1357($31)
        call_pal 0x14
        call_pal 0x13
        lda     $1, 0x1357($31)
        cmpeq   $0, $1, $1
        beq     $1, test_fail

        ; /* Test MTPR_SCBB / MFPR_SCBB (0x17 / 0x16) at PA 0x94000 (PFN 0x4A) */
        lda     $16, 0x4A($31)
        call_pal 0x17
        call_pal 0x16
        cmpeq   $0, 0x4A, $1
        beq     $1, test_fail

        ; /* Test RD_PS (0x91), MTPR_IPL(22), MFPR_IPL */
        lda     $16, 22($31)
        call_pal 0x0F                   ; /* MTPR_IPL(22) */
        call_pal 0x0E                   ; /* MFPR_IPL */
        cmpeq   $0, 22, $1
        beq     $1, test_fail
        call_pal 0x91                   ; /* RD_PS */
        srl     $0, 8, $0
        cmpeq   $0, 22, $1
        beq     $1, test_fail

        ; /* Test CHMK (0x83) + REI (0x92) preserving $4..$7 */
        lda     $10, -4($31)
        sll     $10, 40, $10
        lda     $1, 9($31)
        sll     $1, 16, $1
        lda     $1, 0x4000($1)
        bis     $10, $1, $1             ; /* SCB KSEG = 0xFFFFFC0000094000 */
        bsr     $2, 8f
8:      lda     $2, (vms_chmk_handler - 8b)($2)
        stq     $2, 0x480($1)           ; /* SCB_CHMK PC */
        stq     $31, 0x488($1)          ; /* SCB_CHMK param */
        lda     $4, 0x44($31)
        lda     $5, 0x55($31)
        lda     $6, 0x66($31)
        lda     $7, 0x77($31)
        call_pal 0x83                   ; /* CHMK */
        cmpeq   $4, 0x44, $1
        beq     $1, test_fail
        cmpeq   $5, 0x55, $1
        beq     $1, test_fail
        cmpeq   $6, 0x66, $1
        beq     $1, test_fail
        cmpeq   $7, 0x77, $1
        beq     $1, test_fail

        ; /* Print PASS message to COM1 */
        bsr     $9, 2f
2:      lda     $9, (pass_str - 2b)($9)
        bsr     $26, print_kseg
        call_pal 0x00                   ; /* halt */

vms_chmk_handler:
        call_pal 0x92                   ; /* REI */

test_fail:
        bsr     $9, 3f
3:      lda     $9, (fail_str - 3b)($9)
        bsr     $26, print_kseg
        call_pal 0x00                   ; /* halt */

sys_handler:
        lda     $0, 0x77($31)
        call_pal 0x3F                   ; /* rti (stays in kernel mode) */

; /* Print NUL-terminated string in $9 to COM1 via KSEG 0xFFFFFC801FC003F8 */
print_kseg:
        lda     $1, -3($31)
        sll     $1, 40, $1              ; /* 0xFFFFFD0000000000 */
        lda     $2, 1($31)
        sll     $2, 32, $2
        bis     $1, $2, $1
        lda     $2, 0xFC($31)
        sll     $2, 24, $2
        bis     $1, $2, $1
        lda     $1, COM1_PORT($1)
4:      ldbu    $16, 0($9)
        beq     $16, 6f
5:      ldbu    $2, UART_LSR($1)
        and     $2, LSR_THRE, $2
        beq     $2, 5b
        stb     $16, UART_THR($1)
        wmb
        addq    $9, 1, $9
        br      $31, 4b
6:      ret     $31, ($26), 1

        .align  3
pass_str:
        .asciz  "ALL CLEAN-ROOM EV6 CLIPPER TESTS PASSED\r\n"
fail_str:
        .asciz  "EV6 CLIPPER TEST FAILED\r\n"
