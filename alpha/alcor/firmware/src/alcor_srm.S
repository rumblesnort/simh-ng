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
alcor_srm_main:
_srm_halt_to_prompt:
1:  bsr     $26, alcor_print_prompt
    bsr     $26, alcor_readline
    ldbu    $1, 0($16)
    cmpeq   $1, 0x42, $2
    bne     $2, alcor_boot_dka0
    cmpeq   $1, 0x62, $2
    bne     $2, alcor_boot_dka0
    cmpeq   $1, 0x48, $2
    bne     $2, alcor_do_halt
    cmpeq   $1, 0x68, $2
    bne     $2, alcor_do_halt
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
    stb     $0, 0($10)
    addq    $10, 1, $10
    lda     $16, 0($0)
    bsr     $26, alcor_putc
    br      $31, 2b
3:  stb     $31, 0($10)
    lda     $16, 13($31)
    bsr     $26, alcor_putc
    lda     $16, 10($31)
    bsr     $26, alcor_putc
    lda     $16, 0($9)
    ldq     $26, 0($30)
    ldq     $9, 8($30)
    lda     $30, 24($30)
    ret     $31, ($26), 1

alcor_print_prompt:
    lda     $30, -16($30)
    stq     $26, 0($30)
    bsr     $9, 5f
5:  lda     $9, (prompt_str - 5b)($9)
6:  ldbu    $16, 0($9)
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
1:  ldbu    $2, 0($1)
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
    lda     $1, 1($31)
    stb     $1, 0($10)                  ; type = 0x01 COMMAND
    stb     $1, 1($10)                  ; entry_count = 1
    stb     $14, 9($10)                 ; target ID
    stb     $1, 18($10)                 ; seg_cnt = 1
    lda     $1, 0x28($31)
    stb     $1, 20($10)                 ; READ(10)
    srl     $16, 24, $1
    stb     $1, 22($10)
    srl     $16, 16, $1
    stb     $1, 23($10)
    srl     $16, 8, $1
    stb     $1, 24($10)
    stb     $16, 25($10)
    srl     $17, 8, $1
    stb     $1, 27($10)
    stb     $17, 28($10)
    LI      $1, 0x40000000
    bis     $18, $1, $1
    stl     $1, 32($10)                 ; DSD0 addr (PCI)
    sll     $17, $19, $1
    stl     $1, 36($10)                 ; DSD0 len

    LI      $8, 0xFFFFFC0000000000 | CIA_DENSE_MEM_BASE + ISP_MEM_BASE
    lda     $1, 0x12($31)
    stw     $1, ISP_MBOX0($8)
    LI      $1, 0x4007
    stw     $1, ISP_MBOX2($8)
    LI      $1, 0x2000
    stw     $1, ISP_MBOX3($8)
    LI      $1, 0x5000
    stw     $1, ISP_HCCR($8)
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
    lda     $1, 1($31)
    stb     $1, 0($10)
    stb     $1, 1($10)
    stb     $14, 9($10)
    stb     $1, 14($10)
    lda     $1, 0x25($31)               ; READ CAPACITY(10)
    stb     $1, 20($10)
    LI      $1, 0x40071F00
    stl     $1, 32($10)
    lda     $1, 8($31)
    stl     $1, 36($10)

    LI      $8, 0xFFFFFC0000000000 | CIA_DENSE_MEM_BASE + ISP_MEM_BASE
    lda     $1, 0x12($31)
    stw     $1, ISP_MBOX0($8)
    LI      $1, 0x4007
    stw     $1, ISP_MBOX2($8)
    LI      $1, 0x2000
    stw     $1, ISP_MBOX3($8)
    LI      $1, 0x5000
    stw     $1, ISP_HCCR($8)

    LI      $18, 0xFFFFFC0000071F00
    ldbu    $1, 6($18)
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
prompt_str:
    .asciz  ">>> "
