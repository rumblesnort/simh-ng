; alcor_srm.S: Clean-Room Alcor SRM Console & ISP1020 Bootloader (Pure EV5)
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

    .globl  _srm_console_trap_halt
    .globl  _srm_halt_to_prompt
    .globl  _srm_cserve_dispatch
_srm_cserve_dispatch:
    lda     $0, 0($31)
    hw_rei
_srm_console_trap_halt:
    call_pal 0x00

    .globl  alcor_srm_main
_srm_halt_to_prompt:
    ; Warm reset from CALL_PAL HALT (PALmode): mask interrupts, clear OS PALcode
    ; state/vectors/PCB/ASNs, preserve PT_MEMSIZE in r17, and re-enter _srm_entry
    ; so Console PALcode, HWRPB, and page tables are restored and PALmode is
    ; exited cleanly via HW_REI before returning to the >>> prompt.
    LI      r1, 31
    HW_MTPR r1, EV5_IPL
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ITB_ASN
    HW_MTPR r31, EV5_DTB_ASN
    HW_MTPR r31, EV5_SIRR
    HW_MTPR r31, PT_PS
    HW_MTPR r31, PT_PCBB
    HW_MTPR r31, PT_ENT_INT
    HW_MTPR r31, PT_ENT_ARITH
    HW_MTPR r31, PT_ENT_MM
    HW_MTPR r31, PT_ENT_IF
    HW_MTPR r31, PT_ENT_UNA
    HW_MTPR r31, PT_ENT_SYS
    HW_MFPR r17, PT_MEMSIZE
    ; Preserve active SRM graphics console mode across warm halt/reboot
    LI      r1, HWRPB_PA + 0x438
    HW_LD/VQ r2, 0(r1)
    CMPEQ   r2, 3, r2
    SLL     r2, 8, r21
    BR      r31, _srm_entry

alcor_srm_main:
    bsr     $26, alcor_print_banner
1:  bsr     $26, alcor_print_prompt
    bsr     $26, alcor_readline
    ldq_u   $1, 0($16)
    extbl   $1, $16, $1
    cmpeq   $1, 0x42, $2
    bne     $2, alcor_boot_dka0
    cmpeq   $1, 0x62, $2
    bne     $2, alcor_boot_dka0
    cmpeq   $1, 0x48, $2
    bne     $2, alcor_do_halt
    cmpeq   $1, 0x68, $2
    bne     $2, alcor_do_halt
    cmpeq   $1, 0x53, $2
    bne     $2, alcor_set_console
    cmpeq   $1, 0x73, $2
    bne     $2, alcor_set_console
    br      $31, 1b

; Parse "SET CONSOLE GRAPHICS" / "SET CONSOLE SERIAL" (scans past spaces for 'G'/'g' or 'S'/'s' after 2nd token)
alcor_set_console:
    lda     $1, 0($16)
    ; Skip 1st token ("SET")
10: ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 1b
    cmpeq   $2, 0x20, $3
    bne     $3, 11f
    addq    $1, 1, $1
    br      $31, 10b
11: ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 1b
    cmpeq   $2, 0x20, $3
    beq     $3, 12f
    addq    $1, 1, $1
    br      $31, 11b
    ; Check 2nd token starts with 'C'/'c' ("CONSOLE")
12: and     $2, 0xDF, $2
    cmpeq   $2, 0x43, $3
    beq     $3, 1b
    ; Skip 2nd token
13: ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 1b
    cmpeq   $2, 0x20, $3
    bne     $3, 14f
    addq    $1, 1, $1
    br      $31, 13b
14: ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 1b
    cmpeq   $2, 0x20, $3
    beq     $3, 15f
    addq    $1, 1, $1
    br      $31, 14b
15: and     $2, 0xDF, $2
    cmpeq   $2, 0x47, $3                ; 'G' = graphics
    bne     $3, 16f
    cmpeq   $2, 0x53, $3                ; 'S' = serial
    beq     $3, 1b
    ; Set CTB to serial (term_type=2, turboslot=0, vectors=0x840)
    LI      $4, 0xFFFFFC0000000000 | (HWRPB_PA + 0x400)
    LI      $5, 0x840
    stq     $5, 0x28($4)
    stq     $5, 0x30($4)
    lda     $5, 2($31)
    stq     $5, 0x38($4)
    stq     $31, 0x40($4)
    stq     $31, 0xF0($4)
    mb
    br      $31, 1b
16: ; Set CTB to graphics (term_type=3, turboslot=0x00030008, vectors=0x810)
    LI      $4, 0xFFFFFC0000000000 | (HWRPB_PA + 0x400)
    LI      $5, 0x810
    stq     $5, 0x28($4)
    stq     $5, 0x30($4)
    lda     $5, 3($31)
    stq     $5, 0x38($4)
    lda     $5, 2($31)
    stq     $5, 0x40($4)
    lda     $5, 8($31)
    stq     $5, 0x78($4)
    lda     $5, 16($31)
    stq     $5, 0x80($4)
    LI      $5, 640
    stq     $5, 0x88($4)
    LI      $5, 480
    stq     $5, 0x90($4)
    lda     $5, 75($31)
    stq     $5, 0x98($4)
    lda     $5, 8($31)
    stq     $5, 0xA0($4)
    lda     $5, 64($31)
    stq     $5, 0xA8($4)
    stq     $5, 0xB0($4)
    lda     $5, 1($31)
    stq     $5, 0xB8($4)
    LI      $5, 0x00030008
    stq     $5, 0xF0($4)
    mb
    br      $31, 1b

alcor_do_halt:
    call_pal 0x00

alcor_putc:
    LI      $1, 0xFFFFFC0000000000 | CIA_SPARSE_IO_BASE + (COM1_PORT << 5)
1:  ldl     $2, (UART_LSR << 5)($1)
    extbl   $2, (UART_LSR & 3), $2
    and     $2, 0x20, $2
    beq     $2, 1b
    and     $16, 0xFF, $2
    stl     $2, (UART_THR << 5)($1)
    ret     $31, ($26), 1

alcor_getc:
    LI      $1, 0xFFFFFC0000000000 | CIA_SPARSE_IO_BASE + (COM1_PORT << 5)
1:  ldl     $2, (UART_LSR << 5)($1)
    extbl   $2, (UART_LSR & 3), $2
    and     $2, 1, $2
    beq     $2, 1b
    ldl     $0, (UART_RBR << 5)($1)
    and     $0, 0xFF, $0
    ret     $31, ($26), 1

alcor_readline:
    lda     $30, -24($30)
    stq     $26, 0($30)
    stq     $9, 8($30)
    LI      $9, 0xFFFFFC0000070000
    lda     $10, 0($9)
2:  bsr     $26, alcor_getc
    cmpeq   $0, 13, $1
    bne     $1, 3f
    cmpeq   $0, 10, $1
    bne     $1, 3f
    subq    $10, $9, $1
    cmpult  $1, 127, $1                 ; Cap at 127 chars (+ NUL < 0x700F8)
    beq     $1, 2b
    ldq_u   $1, 0($10)
    insbl   $0, $10, $2
    mskbl   $1, $10, $1
    bis     $1, $2, $1
    stq_u   $1, 0($10)
    addq    $10, 1, $10
    lda     $16, 0($0)
    bsr     $26, alcor_putc
    br      $31, 2b
3:  ldq_u   $1, 0($10)
    mskbl   $1, $10, $1
    stq_u   $1, 0($10)
    lda     $16, 13($31)
    bsr     $26, alcor_putc
    lda     $16, 10($31)
    bsr     $26, alcor_putc
    lda     $16, 0($9)
    ldq     $26, 0($30)
    ldq     $9, 8($30)
    lda     $30, 24($30)
    ret     $31, ($26), 1

alcor_print_banner:
    lda     $30, -16($30)
    stq     $26, 0($30)
    bsr     $9, 51f
51: lda     $9, (banner_str - 51b)($9)
52: ldq_u   $16, 0($9)
    extbl   $16, $9, $16
    beq     $16, 53f
    bsr     $26, alcor_putc
    addq    $9, 1, $9
    br      $31, 52b
53: ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

alcor_print_prompt:
    lda     $30, -16($30)
    stq     $26, 0($30)
    bsr     $9, 5f
5:  lda     $9, (prompt_str - 5b)($9)
6:  ldq_u   $16, 0($9)
    extbl   $16, $9, $16
    beq     $16, 7f
    bsr     $26, alcor_putc
    addq    $9, 1, $9
    br      $31, 6b
7:  ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

alcor_boot_dka0:
    lda     $14, 0($31)
    lda     $1, 0($16)
1:  ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 2f
    cmpult  $2, 0x30, $3
    bne     $3, 3f
    cmpult  $2, 0x38, $3
    beq     $3, 3f
    subq    $2, 0x30, $14
    br      $31, 2f
3:  addq    $1, 1, $1
    br      $31, 1b
2:  LI      $1, 0xFFFFFC00000700F8
    stq     $14, 0($1)

    ; Probe sector size via READ CAPACITY(10) -> $19 = 11 (2048B) or 9 (512B)
    bsr     $26, alcor_isp_read_capacity

    ; Read LBN 0 into PA 0x71000
    lda     $16, 0($31)
    lda     $17, 1($31)
    LI      $18, 0x00071000
    bsr     $26, alcor_isp_read_sectors

    ; Parse SRM bootblock at 0x71000: count at +480, start_lbn at +488
    LI      $10, 0xFFFFFC0000071000
    ldq     $17, 480($10)
    ldq     $16, 488($10)
    lda     $12, 0($31)
    lda     $13, 0($17)
    cmpeq   $19, 11, $1
    beq     $1, 8f
    and     $16, 3, $12
    addq    $17, $12, $17
    sll     $12, 9, $12
    srl     $16, 2, $16
    addq    $17, 3, $17
    srl     $17, 2, $17
8:  LI      $18, 0x00100000
    bsr     $26, alcor_isp_read_sectors
    beq     $12, 9f
    LI      $1, 0xFFFFFC0000100000
    addq    $1, $12, $2
    sll     $13, 6, $3
81: ldq     $4, 0($2)
    stq     $4, 0($1)
    addq    $1, 8, $1
    addq    $2, 8, $2
    subq    $3, 1, $3
    bne     $3, 81b
9:
    call_pal 0x86                       ; IMB
    LI      $30, 0x200FFF00
    LI      $1, 0x20000000
    jmp     $31, ($1), 0

; alcor_isp_read_sectors($16=lbn, $17=cnt, $18=pa): IOCB at 0x72000, PCI Window 1 at 0x40000000
alcor_isp_read_sectors:
    LI      $10, 0xFFFFFC0000072000
    stq     $31, 0($10)
    stq     $31, 8($10)
    stq     $31, 16($10)
    stq     $31, 24($10)
    stq     $31, 32($10)
    stq     $31, 40($10)
    stq     $31, 48($10)
    stq     $31, 56($10)
    LI      $1, 0x00000101
    stl     $1, 0($10)                  ; type = 0x01 COMMAND, entry_count = 1
    and     $14, 0xFF, $1
    sll     $1, 8, $1
    stl     $1, 8($10)                  ; target ID at byte 9
    LI      $1, 0x00010000
    stl     $1, 16($10)                 ; seg_cnt = 1 at byte 18
    srl     $16, 24, $1
    and     $1, 0xFF, $1
    sll     $1, 16, $1
    srl     $16, 16, $2
    and     $2, 0xFF, $2
    sll     $2, 24, $2
    bis     $1, $2, $1
    bis     $1, 0x28, $1                ; READ(10) at byte 20
    stl     $1, 20($10)
    srl     $16, 8, $1
    and     $1, 0xFF, $1
    and     $16, 0xFF, $2
    sll     $2, 8, $2
    bis     $1, $2, $1
    srl     $17, 8, $2
    and     $2, 0xFF, $2
    sll     $2, 24, $2
    bis     $1, $2, $1
    stl     $1, 24($10)
    and     $17, 0xFF, $1
    stl     $1, 28($10)
    LI      $1, 0x40000000
    bis     $18, $1, $1
    stl     $1, 32($10)                 ; DSD0 addr (PCI)
    sll     $17, $19, $1
    stl     $1, 36($10)                 ; DSD0 len

    ; Pure EV5 16-bit writes via CIA Sparse Memory (size_code=1 -> +0x08, lane = (reg & 2) * 8)
    LI      $8, 0xFFFFFC0000000000 | CIA_SPARSE_MEM_BASE + (ISP_MEM_BASE << 5)
    lda     $1, 0x12($31)
    stl     $1, (ISP_MBOX0 << 5) + 0x08($8)
    LI      $1, 0x4007
    stl     $1, (ISP_MBOX2 << 5) + 0x08($8)
    LI      $1, (0x2000 << 16)
    stl     $1, (ISP_MBOX3 << 5) + 0x08($8)
    LI      $1, 0x5000
    stl     $1, (ISP_HCCR << 5) + 0x08($8)
    ret     $31, ($26), 1

alcor_isp_read_capacity:
    LI      $10, 0xFFFFFC0000072000
    stq     $31, 0($10)
    stq     $31, 8($10)
    stq     $31, 16($10)
    stq     $31, 24($10)
    stq     $31, 32($10)
    stq     $31, 40($10)
    stq     $31, 48($10)
    stq     $31, 56($10)
    LI      $1, 0x00000101
    stl     $1, 0($10)
    and     $14, 0xFF, $1
    sll     $1, 8, $1
    stl     $1, 8($10)
    LI      $1, 0x00010000
    stl     $1, 12($10)                 ; byte 14 = 1
    lda     $1, 0x25($31)               ; READ CAPACITY(10) at byte 20
    stl     $1, 20($10)
    LI      $1, 0x40071F00
    stl     $1, 32($10)
    lda     $1, 8($31)
    stl     $1, 36($10)

    LI      $8, 0xFFFFFC0000000000 | CIA_SPARSE_MEM_BASE + (ISP_MEM_BASE << 5)
    lda     $1, 0x12($31)
    stl     $1, (ISP_MBOX0 << 5) + 0x08($8)
    LI      $1, 0x4007
    stl     $1, (ISP_MBOX2 << 5) + 0x08($8)
    LI      $1, (0x2000 << 16)
    stl     $1, (ISP_MBOX3 << 5) + 0x08($8)
    LI      $1, 0x5000
    stl     $1, (ISP_HCCR << 5) + 0x08($8)

    LI      $18, 0xFFFFFC0000071F00
    ldq     $1, 0($18)
    extbl   $1, 6, $1
    cmpeq   $1, 8, $2
    lda     $19, 9($31)
    beq     $2, 1f
    lda     $19, 11($31)
1:  ret     $31, ($26), 1

    .align  4
    .globl  alcor_crb_dispatch_pd
alcor_crb_dispatch_pd:
    .quad   0
    .quad   0
    .globl  alcor_crb_fixup_pd
alcor_crb_fixup_pd:
    .quad   0
    .quad   0

    .globl  alcor_crb_dispatch
alcor_crb_dispatch:
    LI      $25, 0x43434200
    call_pal 0x09
    ret     $31, ($26), 1

    .globl  alcor_crb_fixup
alcor_crb_fixup:
    beq     $16, 1f
    LI      $24, 0xFFFFFC0000000000 | (HWRPB_PA + 0x580)
    stq     $16, 0x30($24)

    LI      $1, (alcor_crb_dispatch_pd - FW_BASE_PA)
    addq    $16, $1, $1
    LI      $22, (alcor_crb_dispatch - FW_BASE_PA)
    addq    $16, $22, $22
    LI      $23, 0xFFFFFC0000000000 | alcor_crb_dispatch_pd
    stq     $22, 8($23)
    stq     $1, 0x00($24)

    LI      $1, (alcor_crb_fixup_pd - FW_BASE_PA)
    addq    $16, $1, $1
    LI      $22, (alcor_crb_fixup - FW_BASE_PA)
    addq    $16, $22, $22
    LI      $23, 0xFFFFFC0000000000 | alcor_crb_fixup_pd
    stq     $22, 8($23)
    stq     $1, 0x10($24)
    mb
1:  lda     $0, 0($31)
    ret     $31, ($26), 1

    .align  3
banner_str:
    .asciz  "\r\nsimh-ng Alpha Alcor Clean-Room SRM Firmware\r\n"
prompt_str:
    .asciz  ">>> "
