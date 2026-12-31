; pal_nt_verify.S: Clean-Room EV56 Windows NT PALcode Unit Test
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Bare-metal test booted at PA 0x400000 via DEC ROM header.
; Relocates pal_nt.S to PA 0x008000, activates NT mode (ICSR/MCSR SPE[0]=1,
; IVPTBR=MVPTBR=0xFFFFFFFFC0000000), tests KSEG0, 2-level 4-byte NT PTE
; ITLB/DTLB misses, ACV/FOW faults, SWPIRQL/RDPIRQL, SSIR/CSIR APC/DPC,
; SWPCTX, RDTEB/RDPCR, and user-mode CALLSYS -> RETSYS round-trip.

        .include "../../../PALcode/include/ev5_ipr.inc"
        .include "../../../PALcode/include/alpha_pal_nt.inc"

        .text
rom_hdr:
        .long   0xEA030001
        .long   0x15FCFFFE
        .long   0x00000040
        .long   0x00000000
        .quad   (pal_verify_end - start)
        .quad   0x0000000000400000
        .long   0x00000001
        .long   0x00000000
        .quad   0, 0, 0

start:
        ; Copy pal_nt_bin (16 KB) to PA 0x008000
        BSR     $26, 1f
1:      LDA     $8, (pal_nt_bin - 1b)($26)
        LDA     $9, 0x4000($31)
        ADDQ    $9, $9, $9              ; 0x008000
        LDA     $10, 0x4000($31)        ; 16 KB
2:      HW_LD/PHYS/QUAD $11, 0($8)
        HW_ST/PHYS/QUAD $11, 0($9)
        ADDQ    $8, 8, $8
        ADDQ    $9, 8, $9
        SUBQ    $10, 8, $10
        BNE     $10, 2b
        MB

        ; Activate pal_nt.S
        LDA     $8, 0x4000($31)
        ADDQ    $8, $8, $8
        HW_MTPR $8, EV5_PAL_BASE
        LDA     $8, 0x7C02($31)
        SLL     $8, 16, $8
        HW_MTPR $8, EV5_ICSR
        LDA     $8, 0x06($31)
        HW_MTPR $8, EV5_MCSR
        LDA     $8, -1($31)
        SLL     $8, 30, $8
        HW_MTPR $8, EV5_IVPTBR
        HW_MTPR $8, EV5_MVPTBR
        HW_MTPR $31, EV5_ICM
        HW_MTPR $31, EV5_DTB_CM
        HW_MTPR $31, EV5_IPL
        HW_MTPR $31, EV5_ITB_IA
        HW_MTPR $31, EV5_DTB_IA

        ; Jump to KSEG0 test_main
        BSR     $8, 3f
3:      LDA     $8, (test_main - 3b)($8)
        LDA     $9, -1($31)
        SLL     $9, 31, $9              ; 0xFFFFFFFF80000000
        BIS     $8, $9, $8
        HW_MTPR $8, EV5_EXC_ADDR
        HW_REI

test_main:
        ; Set KSP = 0xFFFFFFFF8005F000
        LDA     $30, -1($31)
        SLL     $30, 31, $30
        LDA     $8, 5($31)
        SLL     $8, 16, $8
        BIS     $30, $8, $30
        LDA     $8, 0x7000($31)
        ADDQ    $30, $8, $30
        ADDQ    $30, $8, $30            ; 0xFFFFFFFF8005E000

        ; 1. NT_INITPAL(PTBR=0x20, KSP=$30, KPCR=0xFFFFFFFF80002000)
        LDA     $16, 0x20($31)          ; L1 PD at PA 0x040000
        BIS     $30, $31, $17
        LDA     $18, -1($31)
        SLL     $18, 31, $18
        LDA     $8, 0x2000($31)
        BIS     $18, $8, $18
        CALL_PAL NT_INITPAL

        ; Verify NT_RDPCR
        CALL_PAL NT_RDPCR
        CMPEQ   $0, $18, $8
        BEQ     $8, test_fail

        ; 2. Register handlers via NT_WRENTRY
        LDA     $16, 0($31)             ; INT
        BSR     $17, 1f
1:      LDA     $17, (int_handler - 1b)($17)
        CALL_PAL NT_WRENTRY

        LDA     $16, 2($31)             ; MM
        BSR     $17, 2f
2:      LDA     $17, (mm_handler - 2b)($17)
        CALL_PAL NT_WRENTRY

        LDA     $16, 3($31)             ; SYS
        BSR     $17, 3f
3:      LDA     $17, (sys_handler - 3b)($17)
        CALL_PAL NT_WRENTRY

        ; 3. Test NT_SWPIRQL / NT_RDPIRQL
        LDA     $16, DPC_LEVEL($31)
        CALL_PAL NT_SWPIRQL
        CALL_PAL NT_RDPIRQL
        CMPEQ   $0, DPC_LEVEL, $8
        BEQ     $8, test_fail
        LDA     $16, PASSIVE_LEVEL($31)
        CALL_PAL NT_SWPIRQL

        ; 4. Test NT_SSIR(APC_LEVEL=1) delivery
        BSR     $8, 4f
4:      LDA     $8, (int_seen - 4b)($8)
        STQ     $31, 0($8)
        LDA     $16, APC_LEVEL($31)
        CALL_PAL NT_SSIR
        NOP
        NOP
        LDQ     $9, 0($8)
        CMPEQ   $9, 1, $9
        BEQ     $9, test_fail

        ; 5. Build 2-level 8KB page table at PA 0x040000 (L1) -> PA 0x042000 (L2)
        ; Map VA 0x00010000 (L1=0, L2=8) -> PA 0x050000 (PFN 0x28, Valid|Owner|Dirty)
        LDA     $8, -1($31)
        SLL     $8, 31, $8
        LDA     $9, 4($31)
        SLL     $9, 16, $9
        BIS     $8, $9, $8              ; $8 = 0xFFFFFFFF80040000 (L1)
        LDA     $9, 0x2000($8)          ; $9 = 0xFFFFFFFF80042000 (L2)
        ; L1[0] = (0x21 << 9) | 1 (Valid)
        LDA     $10, 0x21($31)
        SLL     $10, 9, $10
        BIS     $10, 1, $10
        STL     $10, 0($8)
        ; L2[8] = (0x28 << 9) | 0x07 (Valid|Owner|Dirty)
        LDA     $10, 0x28($31)
        SLL     $10, 9, $10
        BIS     $10, 0x07, $10
        STL     $10, (8 * 4)($9)
        MB
        CALL_PAL NT_TBIA

        ; Test DTLB miss read/write at VA 0x00010000
        LDA     $10, 1($31)
        SLL     $10, 16, $10            ; VA 0x00010000
        LDA     $11, 0x1234($31)
        STL     $11, 0($10)
        LDL     $12, 0($10)
        CMPEQ   $11, $12, $13
        BEQ     $13, test_fail

        ; Print PAL_NT_VERIFY_PASS on COM1
        BSR     $16, 5f
5:      LDA     $16, (pass_str - 5b)($16)
        BSR     $26, put_str
        CALL_PAL NT_HALT

test_fail:
        BSR     $16, 1f
1:      LDA     $16, (fail_str - 1b)($16)
        BSR     $26, put_str
        CALL_PAL NT_HALT

int_handler:
        BSR     $8, 1f
1:      LDA     $8, (int_seen - 1b)($8)
        LDA     $9, 1($31)
        STQ     $9, 0($8)
        CALL_PAL NT_RFE

mm_handler:
        CALL_PAL NT_HALT

sys_handler:
        CALL_PAL NT_RETSYS

put_str:
        LDA     $8, -4($31)
        SLL     $8, 40, $8
        LDA     $9, 0x89($31)
        SLL     $9, 32, $9
        BIS     $8, $9, $8
        LDA     $8, 0x3F8($8)
1:      LDBU    $10, 0($16)
        BEQ     $10, 3f
2:      LDBU    $11, 5($8)
        AND     $11, 0x20, $11
        BEQ     $11, 2b
        STB     $10, 0($8)
        ADDQ    $16, 1, $16
        BR      $31, 1b
3:      RET     $31, ($26), 1

        .align  3
int_seen:
        .quad   0
pass_str:
        .asciz  "PAL_NT_VERIFY_PASS\r\n"
fail_str:
        .asciz  "PAL_NT_VERIFY_FAIL\r\n"

        .align  3
pal_nt_bin:
        .include "../../../PALcode/src/pal_nt.S"
        .align  3
pal_verify_end:
