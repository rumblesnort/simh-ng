; Copyright (c) 2026 Richard Fogle
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * clipper_srm.S - Clean-Room Clipper SRM Console & ISP1020 Bootloader
;  */

        .include "../../../PALcode/include/ev6_ipr.inc"
        .include "../include/clipper_hw.inc"

        .globl  clipper_srm_main
clipper_srm_main:
        ; /* Print ">>> " prompt and read command */
1:      bsr     $26, clipper_print_prompt
        bsr     $26, clipper_readline
        ; /* Check 'B' / 'b' for BOOT */
        ldbu    $1, 0($16)
        cmpeq   $1, 0x42, $2
        bne     $2, clipper_boot_dka0
        cmpeq   $1, 0x62, $2
        bne     $2, clipper_boot_dka0
        ; /* Check 'H' / 'h' for HALT */
        cmpeq   $1, 0x48, $2
        bne     $2, clipper_do_halt
        cmpeq   $1, 0x68, $2
        bne     $2, clipper_do_halt
        br      $31, 1b

clipper_do_halt:
        call_pal 0x00

; /* Read line into 0x70000, return $16 = 0x70000 */
clipper_readline:
        lda     $30, -24($30)
        stq     $26, 0($30)
        stq     $9, 8($30)
        lda     $9, 7($31)
        sll     $9, 16, $9              ; /* $9 = 0x70000 */
        lda     $10, 0($9)
2:      bsr     $26, clipper_getc
        cmpeq   $0, 13, $1
        bne     $1, 3f
        cmpeq   $0, 10, $1
        bne     $1, 3f
        stb     $0, 0($10)
        addq    $10, 1, $10
        lda     $16, 0($0)
        bsr     $26, clipper_putc
        br      $31, 2b
3:      stb     $31, 0($10)
        lda     $16, 13($31)
        bsr     $26, clipper_putc
        lda     $16, 10($31)
        bsr     $26, clipper_putc
        lda     $16, 0($9)
        ldq     $26, 0($30)
        ldq     $9, 8($30)
        lda     $30, 24($30)
        ret     $31, ($26), 1

clipper_getc:
        lda     $1, 0x0801($31)
        sll     $1, 32, $1
        lda     $2, 0xFC($31)
        sll     $2, 24, $2
        bis     $1, $2, $1
        lda     $1, COM1_PORT($1)
4:      ldbu    $2, UART_LSR($1)
        and     $2, 1, $2
        beq     $2, 4b
        ldbu    $0, UART_RBR($1)
        ret     $31, ($26), 1

clipper_print_prompt:
        lda     $30, -16($30)
        stq     $26, 0($30)
        bsr     $9, 5f
5:      lda     $9, (prompt_str - 5b)($9)
6:      ldbu    $16, 0($9)
        beq     $16, 7f
        bsr     $26, clipper_putc
        addq    $9, 1, $9
        br      $31, 6b
7:      ldq     $26, 0($30)
        lda     $30, 16($30)
        ret     $31, ($26), 1

; /* Boot DKA0..DKA7 via QLogic ISP1020 at PCI0 I/O 0x8000 */
clipper_boot_dka0:
        ; /* Scan command line at $16 (0x70000) for digit '0'..'7' -> $14 (default 0) */
        lda     $14, 0($31)
        lda     $1, 0($16)
1:      ldbu    $2, 0($1)
        beq     $2, 2f
        cmpult  $2, 0x30, $3
        bne     $3, 3f
        cmpult  $2, 0x38, $3
        beq     $3, 3f
        subq    $2, 0x30, $14
        br      $31, 2f
3:      addq    $1, 1, $1
        br      $31, 1b
2:      lda     $1, 0xF8($16)
        hw_st/pq $14, 0($1)             ; /* Save boot target ID at PA 0x700F8 for CCB */
        ; /* Probe sector size via READ CAPACITY(10) -> $19 = 11 (2048B) or 9 (512B) */
        bsr     $26, isp_read_capacity

        ; /* Read LBN 0 (2048 bytes max) to PA 0x71000 */
        lda     $16, 0($31)             ; /* lbn = 0 */
        lda     $17, 1($31)             ; /* count = 1 sector */
        lda     $18, 7($31)
        sll     $18, 16, $18
        lda     $1, 0x1000($31)
        addq    $18, $1, $18           ; /* buf = 0x71000 */
        bsr     $26, isp_read_sectors

        ; /* Parse SRM bootblock at 0x71000: count at +480, start_lbn at +488 */
        lda     $10, 7($31)
        sll     $10, 16, $10
        lda     $1, 0x1000($31)
        addq    $10, $1, $10
        hw_ld/pq $17, 480($10)          ; /* count (512B sectors) */
        hw_ld/pq $16, 488($10)          ; /* start_lbn (512B sectors) */
        lda     $12, 0($31)             ; /* sub-sector byte offset */
        lda     $13, 0($17)             ; /* original 512B sector count */
        cmpeq   $19, 11, $1
        beq     $1, 8f
        and     $16, 3, $12             ; /* sub_lbn = start_lbn & 3 */
        addq    $17, $12, $17           ; /* span = count + sub_lbn */
        sll     $12, 9, $12             ; /* sub_off = sub_lbn * 512 */
        srl     $16, 2, $16             ; /* 2048B LBA = start_lbn >> 2 */
        addq    $17, 3, $17
        srl     $17, 2, $17             ; /* 2048B cnt = (count + sub_lbn + 3) >> 2 */
8:      lda     $18, 0x10($31)
        sll     $18, 16, $18            ; /* dest = 0x100000 */
        bsr     $26, isp_read_sectors
        beq     $12, 9f                 ; /* already 2048B-aligned? */
        lda     $1, 0x10($31)
        sll     $1, 16, $1              ; /* dst = 0x100000 */
        addq    $1, $12, $2             ; /* src = 0x200000 + sub_off */
        sll     $13, 6, $3              ; /* qwords = count * 64 */
81:     hw_ld/pq $4, 0($2)
        hw_st/pq $4, 0($1)
        addq    $1, 8, $1
        addq    $2, 8, $2
        subq    $3, 1, $3
        bne     $3, 81b
9:

        ; /* Build 3-level boot page tables at L1=0x84000, L2=0x86000, L3_HWRPB=0x88000, L3_BOOT=0x8A000 */
        bsr     $26, clipper_build_boot_pt

        ; /* Set PCB_PTBR = L1PT_PA >> 13, VPTPTR ($21) = 0x200000000, flush TLBs */
        lda     $1, (L1PT_PA >> 13)($31)
        hw_st/pq $1, 0x10($23)
        lda     $21, 2($31)
        sll     $21, 32, $21
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA

        ; /* OS QUIRK (OpenVMS APB.EXE): when HWRPB_FRU_OFF != 0, APB maps HWRPB/FRU
        ;  * read-only at 0x200FC000; place SP near top of the 8KB stack page (0x200FFF00). */
        lda     $30, 0x2010($31)
        sll     $30, 16, $30
        lda     $30, -256($30)          ; /* 0x200FFF00 */

        lda     $1, 0x2000($31)
        sll     $1, 16, $1
        hw_ret_stall ($1)

        .align  4
        .globl  clipper_crb_dispatch_pd
clipper_crb_dispatch_pd:
        .quad   0
        .quad   0
        .globl  clipper_crb_fixup_pd
clipper_crb_fixup_pd:
        .quad   0
        .quad   0

        .globl  clipper_crb_dispatch
clipper_crb_dispatch:
        lda     $25, 0x4343($31)
        sll     $25, 16, $25
        lda     $25, 0x4200($25)
        call_pal 0x09
        ret     $31, ($26), 1

        .globl  clipper_crb_fixup
clipper_crb_fixup:
        ; /*
        ;  * CRB FIXUP($16 = new_map0_va, $17 = new_hwrpb_va).
        ;  * Alpha SRM/OpenVMS Calling Standard requires preserving R2..R15
        ;  * (use caller-saved $1, $22, $23, $24 only).
        ;  * OS QUIRK (Digital UNIX / Tru64): OS updates CRB->map[0].va BEFORE
        ;  * calling CRB->fixup, so compute offsets from compile-time FW_BASE_PA
        ;  * (matching Miata srm_console.S) rather than reading CRB->map[0].va.
        ;  */
        beq     $16, 1f
        LI      $24, 0xFFFFFC0000000000 | (HWRPB_PA + 0x580)
        stq     $16, 0x30($24)          ; /* CRB->map[0].va = new_map0_va */

        LI      $1, (clipper_crb_dispatch_pd - FW_BASE_PA)
        addq    $16, $1, $1             ; /* new dispatch_pd VA */
        LI      $22, (clipper_crb_dispatch - FW_BASE_PA)
        addq    $16, $22, $22           ; /* new dispatch code VA */
        LI      $23, 0xFFFFFC0000000000 | clipper_crb_dispatch_pd
        stq     $22, 8($23)             ; /* dispatch_pd[1] = new code VA */
        stq     $1, 0x00($24)           ; /* CRB->dispatch_va */

        LI      $1, (clipper_crb_fixup_pd - FW_BASE_PA)
        addq    $16, $1, $1             ; /* new fixup_pd VA */
        LI      $22, (clipper_crb_fixup - FW_BASE_PA)
        addq    $16, $22, $22           ; /* new fixup code VA */
        LI      $23, 0xFFFFFC0000000000 | clipper_crb_fixup_pd
        stq     $22, 8($23)             ; /* fixup_pd[1] = new code VA */
        stq     $1, 0x10($24)           ; /* CRB->fixup_va */
        mb
1:      lda     $0, 0($31)
        ret     $31, ($26), 1

clipper_build_boot_pt:
        ; /* Zero 32KB at 0x84000..0x8BFFF */
        lda     $1, 8($31)
        sll     $1, 16, $1
        lda     $2, 0x4000($31)
        addq    $1, $2, $1              ; /* $1 = 0x84000 */
        lda     $2, 4096($31)
10:     hw_st/pq $31, 0($1)
        addq    $1, 8, $1
        subq    $2, 1, $2
        bne     $2, 10b

        lda     $4, 0x1111($31)         ; /* PTE = KRE|KWE|ASM|V */
        lda     $1, 8($31)
        sll     $1, 16, $1
        lda     $2, 0x4000($31)
        addq    $1, $2, $1              ; /* L1PT = 0x84000 */

        ; /* L1[0] -> L2PT (0x86000), L1[1] -> L1PT (0x84000) */
        lda     $2, 0x43($31)           ; /* 0x86000 >> 13 = 0x43 */
        sll     $2, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 0($1)
        lda     $2, 0x42($31)           ; /* 0x84000 >> 13 = 0x42 */
        sll     $2, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 8($1)

        ; /* L2[32] -> L3_HWRPB (0x88000), L2[64] -> L3_BOOT (0x8A000) */
        lda     $1, 8($31)
        sll     $1, 16, $1
        lda     $2, 0x6000($31)
        addq    $1, $2, $1              ; /* L2PT = 0x86000 */
        lda     $2, 0x44($31)           ; /* 0x88000 >> 13 = 0x44 */
        sll     $2, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 256($1)            ; /* 32 * 8 = 256 */
        lda     $2, 0x45($31)           ; /* 0x8A000 >> 13 = 0x45 */
        sll     $2, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 512($1)            ; /* 64 * 8 = 512 */
        lda     $2, 0x43($31)           ; /* 0x86000 >> 13 = 0x43 */
        sll     $2, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 1024($1)           ; /* L2[128] -> L2PT (32-bit VPTB) */

        ; /* L3_HWRPB (0x88000): [0]=HWRPB(0x80000), [8..39]=FW(0x10000..0x4E000), [40..47]=bitmap(0x90000) */
        lda     $1, 0x88($31)
        sll     $1, 12, $1
        lda     $2, 0x40($31)           ; /* 0x80000 >> 13 = 0x40 */
        sll     $2, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 0($1)

        lda     $5, 8($31)              ; /* PFN = 8 (0x10000) */
        lda     $6, 32($31)             ; /* 32 pages */
        lda     $7, 64($1)              ; /* L3[8] */
11:     sll     $5, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 0($7)
        addq    $5, 1, $5
        addq    $7, 8, $7
        subq    $6, 1, $6
        bne     $6, 11b

        lda     $5, 0x48($31)           ; /* PFN = 0x48 (0x90000) */
        lda     $6, 8($31)
12:     sll     $5, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 0($7)
        addq    $5, 1, $5
        addq    $7, 8, $7
        subq    $6, 1, $6
        bne     $6, 12b

        ; /* L3_BOOT (0x8A000): 128 pages starting at PA 0x100000 (PFN 0x80) */
        lda     $1, 0x8A($31)
        sll     $1, 12, $1              ; /* L3_BOOT = 0x8A000 */
        lda     $5, 0x80($31)           ; /* PFN 0x80 = 0x100000 */
        lda     $6, 128($31)
13:     sll     $5, 32, $2
        bis     $2, $4, $2
        hw_st/pq $2, 0($1)
        addq    $5, 1, $5
        addq    $1, 8, $1
        subq    $6, 1, $6
        bne     $6, 13b
        ret     $31, ($26), 1

; /* isp_read_sectors($16=lbn, $17=cnt, $18=pa): builds IOCB at 0x72000 and fires MBOX 0x0012 */
isp_read_sectors:
        lda     $10, 7($31)
        sll     $10, 16, $10
        lda     $1, 0x2000($31)
        addq    $10, $1, $10           ; /* IOCB PA = 0x72000 */
        ; /* Zero 64 bytes */
        hw_st/pq $31, 0($10)
        hw_st/pq $31, 8($10)
        hw_st/pq $31, 16($10)
        hw_st/pq $31, 24($10)
        hw_st/pq $31, 32($10)
        hw_st/pq $31, 40($10)
        hw_st/pq $31, 48($10)
        hw_st/pq $31, 56($10)
        lda     $1, 1($31)
        stb     $1, 0($10)              ; /* type = 0x01 COMMAND */
        stb     $1, 1($10)              ; /* entry_count = 1 */
        stb     $14, 9($10)             ; /* target ID */
        stb     $1, 18($10)             ; /* seg_cnt = 1 */
        lda     $1, 0x28($31)
        stb     $1, 20($10)             ; /* CDB[0] = READ(10) */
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
        stl     $18, 32($10)            ; /* DSD0 addr */
        sll     $17, $19, $1            ; /* len = cnt << $19 (512 or 2048) */
        stl     $1, 36($10)             ; /* DSD0 len */

        ; /* Fire ISP1020 MBOX 0x0012 at PCI0 I/O 0x8000 */
        lda     $8, 0x0801($31)
        sll     $8, 32, $8
        lda     $9, 0xFC($31)
        sll     $9, 24, $9
        bis     $8, $9, $8
        lda     $9, 0x80($31)
        sll     $9, 8, $9
        bis     $8, $9, $8              ; /* $8 = 0x801FC008000 */
        lda     $1, 0x12($31)
        stw     $1, 0x70($8)            ; /* MBOX0 = 0x0012 */
        srl     $10, 16, $1
        stw     $1, 0x74($8)            ; /* MBOX2 = hi16(IOCB) */
        stw     $10, 0x76($8)           ; /* MBOX3 = lo16(IOCB) */
        lda     $1, 0x50($31)
        sll     $1, 8, $1               ; /* 0x5000 = HCCR Set Host Int */
        stw     $1, 0xC0($8)
        ret     $31, ($26), 1

; /* isp_read_capacity: sets $19 = 11 if sec_sz == 2048, else 9 */
isp_read_capacity:
        lda     $10, 7($31)
        sll     $10, 16, $10
        lda     $1, 0x2000($31)
        addq    $10, $1, $10           ; /* IOCB PA = 0x72000 */
        hw_st/pq $31, 0($10)
        hw_st/pq $31, 8($10)
        hw_st/pq $31, 16($10)
        hw_st/pq $31, 24($10)
        hw_st/pq $31, 32($10)
        hw_st/pq $31, 40($10)
        hw_st/pq $31, 48($10)
        hw_st/pq $31, 56($10)
        lda     $1, 1($31)
        stb     $1, 0($10)
        stb     $1, 1($10)
        stb     $14, 9($10)             ; /* target ID */
        stb     $1, 14($10)
        lda     $1, 0x25($31)           ; /* READ CAPACITY(10) */
        stb     $1, 20($10)
        lda     $18, 7($31)
        sll     $18, 16, $18
        lda     $1, 0x1F00($31)
        addq    $18, $1, $18           ; /* buf = 0x71F00 */
        stl     $18, 32($10)
        lda     $1, 8($31)
        stl     $1, 36($10)
        lda     $8, 0x0801($31)
        sll     $8, 32, $8
        lda     $9, 0xFC($31)
        sll     $9, 24, $9
        bis     $8, $9, $8
        lda     $9, 0x80($31)
        sll     $9, 8, $9
        bis     $8, $9, $8
        lda     $1, 0x12($31)
        stw     $1, 0x70($8)
        srl     $10, 16, $1
        stw     $1, 0x74($8)
        stw     $10, 0x76($8)
        lda     $1, 0x50($31)
        sll     $1, 8, $1
        stw     $1, 0xC0($8)
        ldbu    $1, 6($18)              ; /* sec_sz byte[2] == 0x08 for 2048 */
        cmpeq   $1, 8, $2
        lda     $19, 9($31)
        beq     $2, 1f
        lda     $19, 11($31)
1:      ret     $31, ($26), 1

        .align  3
prompt_str:
        .asciz  ">>> "
