; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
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
        ; /* Check 'L'/'l' + 'S'/'s' for LS HOST: */
        ldbu    $1, 0($16)
        cmpeq   $1, 0x4C, $2
        cmpeq   $1, 0x6C, $3
        bis     $2, $3, $2
        beq     $2, 10f
        ldbu    $1, 1($16)
        cmpeq   $1, 0x53, $2
        cmpeq   $1, 0x73, $3
        bis     $2, $3, $2
        bne     $2, clipper_hostfs_ls
        ; /* Check 'L'/'l' + 'O'/'o' for LOAD HOST:<file> */
        cmpeq   $1, 0x4F, $2
        cmpeq   $1, 0x6F, $3
        bis     $2, $3, $2
        bne     $2, clipper_hostfs_load_only
        br      $31, 1b
10:     ; /* Check 'B' / 'b' for BOOT (HOST:<file> or DKA0..7) */
        ldbu    $1, 0($16)
        cmpeq   $1, 0x42, $2
        bne     $2, clipper_boot_dispatch
        cmpeq   $1, 0x62, $2
        bne     $2, clipper_boot_dispatch
        ; /* Check 'H' / 'h' for HALT */
        cmpeq   $1, 0x48, $2
        bne     $2, clipper_do_halt
        cmpeq   $1, 0x68, $2
        bne     $2, clipper_do_halt
        ; /* Check 'S' / 's' for SET CONSOLE GRAPHICS|SERIAL */
        cmpeq   $1, 0x53, $2
        bne     $2, clipper_set_console
        cmpeq   $1, 0x73, $2
        bne     $2, clipper_set_console
        br      $31, 1b

clipper_set_console:
        ; /* Parse "SET CONSOLE GRAPHICS" / "SET CONSOLE SERIAL" in PALmode */
        lda     $1, 0($16)
20:     ldbu    $2, 0($1)
        beq     $2, 1b
        cmpeq   $2, 0x20, $3
        bne     $3, 21f
        addq    $1, 1, $1
        br      $31, 20b
21:     ldbu    $2, 0($1)
        beq     $2, 1b
        cmpeq   $2, 0x20, $3
        beq     $3, 22f
        addq    $1, 1, $1
        br      $31, 21b
22:     and     $2, 0xDF, $2
        cmpeq   $2, 0x43, $3            ; /* 'C' of CONSOLE */
        beq     $3, 1b
23:     ldbu    $2, 0($1)
        beq     $2, 1b
        cmpeq   $2, 0x20, $3
        bne     $3, 24f
        addq    $1, 1, $1
        br      $31, 23b
24:     ldbu    $2, 0($1)
        beq     $2, 1b
        cmpeq   $2, 0x20, $3
        beq     $3, 25f
        addq    $1, 1, $1
        br      $31, 24b
25:     and     $2, 0xDF, $2
        cmpeq   $2, 0x47, $3            ; /* 'G' = graphics */
        bne     $3, 26f
        cmpeq   $2, 0x53, $3            ; /* 'S' = serial */
        beq     $3, 1b
        lda     $4, 8($31)
        sll     $4, 16, $4
        lda     $4, 0x400($4)           ; /* HWRPB_PA + 0x400 */
        lda     $5, 0x840($31)
        hw_st/pq $5, 0x28($4)
        hw_st/pq $5, 0x30($4)
        lda     $5, 2($31)
        hw_st/pq $5, 0x38($4)           ; /* CTB_PRINTERPORT */
        hw_st/pq $31, 0x40($4)
        hw_st/pq $31, 0xF0($4)
        mb
        br      $31, 1b
26:     lda     $4, 8($31)
        sll     $4, 16, $4
        lda     $4, 0x400($4)           ; /* HWRPB_PA + 0x400 */
        lda     $5, 0x810($31)
        hw_st/pq $5, 0x28($4)
        hw_st/pq $5, 0x30($4)
        lda     $5, 3($31)
        hw_st/pq $5, 0x38($4)           ; /* CTB_GRAPHICS */
        lda     $5, 2($31)
        hw_st/pq $5, 0x40($4)           ; /* PCXAL US PS/2 */
        lda     $5, 8($31)
        hw_st/pq $5, 0x78($4)
        lda     $5, 16($31)
        hw_st/pq $5, 0x80($4)
        lda     $5, 1024($31)
        hw_st/pq $5, 0x88($4)
        lda     $5, 768($31)
        hw_st/pq $5, 0x90($4)
        lda     $5, 75($31)
        hw_st/pq $5, 0x98($4)
        lda     $5, 8($31)
        hw_st/pq $5, 0xA0($4)
        lda     $5, 64($31)
        hw_st/pq $5, 0xA8($4)
        hw_st/pq $5, 0xB0($4)
        lda     $5, 1($31)
        hw_st/pq $5, 0xB8($4)
        LI      $5, 0x00030004          ; /* PCI0 slot 4 */
        hw_st/pq $5, 0xF0($4)
        mb
        br      $31, 1b

clipper_boot_dispatch:
        ; /* Save command line pointer $16; check for "HOST:" anywhere after space */
        lda     $2, 0($16)
        bsr     $26, hostfs_find_arg
        bne     $0, clipper_hostfs_boot
        lda     $16, 0($2)
        br      $31, clipper_boot_dka0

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
        subq    $10, $9, $1
        cmpult  $1, 127, $1             ; /* Cap at 127 chars (+ NUL < 0x700F8) */
        beq     $1, 2b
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
hostfs_err_detached:
        .asciz  "HOSTFS not attached\r\n"
hostfs_err_open:
        .asciz  "HOSTFS open failed\r\n"
hostfs_err_rd:
        .asciz  "HOSTFS read error\r\n"
hostfs_dir_tag:
        .asciz  "<DIR> "
hostfs_crlf:
        .asciz  "\r\n"
hostfs_loaded_msg:
        .asciz  "HOSTFS loaded OK\r\n"

        .align  2
; /* hostfs_puts($16=str_va): prints NUL-terminated string */
hostfs_puts:
        lda     $30, -16($30)
        stq     $26, 0($30)
        stq     $9, 8($30)
        lda     $9, 0($16)
1:      ldbu    $16, 0($9)
        beq     $16, 2f
        bsr     $26, clipper_putc
        addq    $9, 1, $9
        br      $31, 1b
2:      ldq     $26, 0($30)
        ldq     $9, 8($30)
        lda     $30, 16($30)
        ret     $31, ($26), 1

; /* hostfs_print_dec($16=unsigned value): prints decimal integer */
hostfs_print_dec:
        lda     $30, -48($30)
        stq     $26, 0($30)
        stq     $9, 8($30)
        lda     $9, 47($30)
        stb     $31, 0($9)
        bne     $16, 1f
        subq    $9, 1, $9
        lda     $1, 0x30($31)
        stb     $1, 0($9)
        br      $31, 3f
1:      beq     $16, 3f
        ; /* unsigned divmod 10 via repeated subtraction/shift fallback (small loop for <=10 digits? Use shift-mul) */
        lda     $2, 0($31)
        lda     $3, 0($16)
        lda     $4, 64($31)
2:      addq    $2, $2, $2
        srl     $3, 63, $5
        bis     $2, $5, $2
        addq    $3, $3, $3
        cmpult  $2, 10, $5
        bne     $5, 21f
        subq    $2, 10, $2
        bis     $3, 1, $3
21:     subq    $4, 1, $4
        bne     $4, 2b
        addq    $2, 0x30, $2
        subq    $9, 1, $9
        stb     $2, 0($9)
        lda     $16, 0($3)
        br      $31, 1b
3:      lda     $16, 0($9)
        bsr     $26, hostfs_puts
        ldq     $26, 0($30)
        ldq     $9, 8($30)
        lda     $30, 48($30)
        ret     $31, ($26), 1

; /* hostfs_find_arg($16=cmd): skips first token + spaces, checks "HOST:" (case-insensitive).
;  * Returns $0=1 and $17=ptr to path after "HOST:" if matched, else $0=0. */
hostfs_find_arg:
        lda     $1, 0($16)
1:      ldbu    $3, 0($1)
        beq     $3, 9f
        cmpeq   $3, 0x20, $4
        bne     $4, 2f
        addq    $1, 1, $1
        br      $31, 1b
2:      ldbu    $3, 0($1)
        beq     $3, 9f
        cmpeq   $3, 0x20, $4
        beq     $4, 3f
        addq    $1, 1, $1
        br      $31, 2b
3:      ; /* Match H/h, O/o, S/s, T/t, : */
        ldbu    $3, 0($1)
        cmpeq   $3, 0x48, $4
        cmpeq   $3, 0x68, $5
        bis     $4, $5, $4
        beq     $4, 9f
        ldbu    $3, 1($1)
        cmpeq   $3, 0x4F, $4
        cmpeq   $3, 0x6F, $5
        bis     $4, $5, $4
        beq     $4, 9f
        ldbu    $3, 2($1)
        cmpeq   $3, 0x53, $4
        cmpeq   $3, 0x73, $5
        bis     $4, $5, $4
        beq     $4, 9f
        ldbu    $3, 3($1)
        cmpeq   $3, 0x54, $4
        cmpeq   $3, 0x74, $5
        bis     $4, $5, $4
        beq     $4, 9f
        ldbu    $3, 4($1)
        cmpeq   $3, 0x3A, $4
        beq     $4, 9f
        lda     $17, 5($1)
        lda     $0, 1($31)
        ret     $31, ($26), 1
9:      lda     $0, 0($31)
        ret     $31, ($26), 1

; /* hostfs_copy_path($17=src): copies relative path to HOSTFS_PATH_PA, returns $0=len */
hostfs_copy_path:
        LI      $1, HOSTFS_PATH_PA
        lda     $0, 0($31)
1:      ldbu    $3, 0($17)
        beq     $3, 2f
        cmpeq   $3, 0x20, $4
        bne     $4, 2f
        cmpeq   $3, 13, $4
        bne     $4, 2f
        cmpeq   $3, 10, $4
        bne     $4, 2f
        stb     $3, 0($1)
        addq    $17, 1, $17
        addq    $1, 1, $1
        addq    $0, 1, $0
        cmpult  $0, 250, $4
        bne     $4, 1b
2:      stb     $31, 0($1)
        ret     $31, ($26), 1

; /* hostfs_call(): triggers HOSTFS doorbell with REQ at HOSTFS_REQ_PA, returns $0=status */
hostfs_call:
        LI      $8, 0x000000FFE0000000
        LI      $1, HOSTFS_REQ_PA
        stl     $1, HOSTFS_REG_REQ_LO($8)
        srl     $1, 32, $1
        stl     $1, HOSTFS_REG_REQ_HI($8)
        stl     $31, HOSTFS_REG_DOOR($8)
        ldl     $0, HOSTFS_REG_DOOR($8)
        ret     $31, ($26), 1

; /* hostfs_check_magic(): returns $0=1 if attached ("HF01"), else 0 */
hostfs_check_magic:
        LI      $8, 0x000000FFE0000000
        ldl     $1, HOSTFS_REG_MAGIC($8)
        LI      $2, 0x48463031
        cmpeq   $1, $2, $0
        ret     $31, ($26), 1

; /* hostfs_zero_req(): zeros 64-byte HOSTFS_REQ at HOSTFS_REQ_PA */
hostfs_zero_req:
        LI      $1, HOSTFS_REQ_PA
        stq     $31, 0($1)
        stq     $31, 8($1)
        stq     $31, 16($1)
        stq     $31, 24($1)
        stq     $31, 32($1)
        stq     $31, 40($1)
        stq     $31, 48($1)
        stq     $31, 56($1)
        ret     $31, ($26), 1

; /* LS HOST:[subdir] */
clipper_hostfs_ls:
        bsr     $26, hostfs_find_arg
        bne     $0, 1f
        lda     $11, 0($31)             ; /* empty subdir = root */
        br      $31, 2f
1:      bsr     $26, hostfs_copy_path
        lda     $11, 0($0)              ; /* $11 = path_len */
2:      bsr     $26, hostfs_check_magic
        bne     $0, 3f
        bsr     $9, 21f
21:     lda     $16, (hostfs_err_detached - 21b)($9)
        bsr     $26, hostfs_puts
        br      $31, clipper_srm_main
3:      lda     $12, 0($31)             ; /* $12 = dir entry index */
4:      bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $2, HOSTFS_OP_READDIR($31)
        stl     $2, 0($1)               ; /* op = READDIR */
        stq     $12, 16($1)             ; /* offset = index */
        LI      $2, HOSTFS_NAME_PA
        stq     $2, 24($1)              ; /* buf_pa */
        lda     $2, 256($31)
        stl     $2, 32($1)              ; /* buf_len */
        stl     $11, 36($1)             ; /* path_len */
        LI      $2, HOSTFS_PATH_PA
        stq     $2, 40($1)              ; /* path_pa */
        bsr     $26, hostfs_call
        blt     $0, 5f
        beq     $0, clipper_srm_main
        LI      $1, HOSTFS_REQ_PA
        ldl     $2, 56($1)              ; /* mode */
        cmpeq   $2, 2, $3
        beq     $3, 41f
        bsr     $9, 40f
40:     lda     $16, (hostfs_dir_tag - 40b)($9)
        bsr     $26, hostfs_puts
        br      $31, 42f
41:     ldq     $16, 48($1)             ; /* file_size */
        bsr     $26, hostfs_print_dec
        lda     $16, 0x20($31)
        bsr     $26, clipper_putc
42:     LI      $16, HOSTFS_NAME_PA
        bsr     $26, hostfs_puts
        bsr     $9, 43f
43:     lda     $16, (hostfs_crlf - 43b)($9)
        bsr     $26, hostfs_puts
        addq    $12, 1, $12
        br      $31, 4b
5:      bsr     $9, 51f
51:     lda     $16, (hostfs_err_open - 51b)($9)
        bsr     $26, hostfs_puts
        br      $31, clipper_srm_main

; /* LOAD HOST:<file> (load only, stay at >>> prompt) */
clipper_hostfs_load_only:
        bsr     $26, hostfs_find_arg
        beq     $0, clipper_srm_main
        lda     $15, 0($31)             ; /* $15 = 0 (load only) */
        br      $31, clipper_hostfs_load_common

; /* BOOT HOST:<file> (load & jump) */
clipper_hostfs_boot:
        lda     $15, 1($31)             ; /* $15 = 1 (boot) */

clipper_hostfs_load_common:
        bsr     $26, hostfs_copy_path
        lda     $11, 0($0)              ; /* $11 = path_len */
        bsr     $26, hostfs_check_magic
        bne     $0, 1f
        bsr     $9, 10f
10:     lda     $16, (hostfs_err_detached - 10b)($9)
        bsr     $26, hostfs_puts
        br      $31, clipper_srm_main
1:      ; /* OPEN(path, O_RDONLY) */
        bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $2, HOSTFS_OP_OPEN($31)
        stl     $2, 0($1)
        stl     $31, 4($1)              ; /* O_RDONLY */
        stl     $11, 36($1)
        LI      $2, HOSTFS_PATH_PA
        stq     $2, 40($1)
        bsr     $26, hostfs_call
        blt     $0, 90f
        lda     $12, 0($0)              ; /* $12 = fd */
        LI      $1, HOSTFS_REQ_PA
        ldq     $13, 48($1)             ; /* $13 = file_size */

        ; /* Read first 64 bytes to HOSTFS_HDR_PA to probe ELF64 magic */
        bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $2, HOSTFS_OP_READ($31)
        stl     $2, 0($1)
        stl     $12, 8($1)              ; /* fd */
        stq     $31, 16($1)             ; /* offset = 0 */
        LI      $2, HOSTFS_HDR_PA
        stq     $2, 24($1)
        lda     $2, 64($31)
        stl     $2, 32($1)
        bsr     $26, hostfs_call
        blt     $0, 91f

        ; /* Check ELF64 LE Alpha header: 0x464C457F at +0, EI_CLASS=2 at +4, e_machine=0x9026 at +18 */
        LI      $1, HOSTFS_HDR_PA
        ldl     $2, 0($1)
        LI      $3, 0x464C457F
        cmpeq   $2, $3, $4
        beq     $4, hostfs_load_raw
        ldbu    $2, 4($1)
        cmpeq   $2, 2, $4
        beq     $4, hostfs_load_raw
        ldwu    $2, 18($1)
        LI      $3, 0x9026
        cmpeq   $2, $3, $4
        beq     $4, hostfs_load_raw

        ; /* ELF64 loader: $14 = entry, $20 = phoff, $22 = phentsize, $24 = phnum */
        ldq     $14, 24($1)             ; /* e_entry */
        ldq     $20, 32($1)             ; /* e_phoff */
        ldwu    $22, 54($1)             ; /* e_phentsize */
        ldwu    $24, 56($1)             ; /* e_phnum */
elf_ph_loop:
        beq     $24, hostfs_load_done
        bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $2, HOSTFS_OP_READ($31)
        stl     $2, 0($1)
        stl     $12, 8($1)              ; /* fd */
        stq     $20, 16($1)             ; /* offset = phoff */
        LI      $2, HOSTFS_HDR_PA
        stq     $2, 24($1)
        stl     $22, 32($1)             ; /* buf_len = phentsize */
        bsr     $26, hostfs_call
        blt     $0, 91f
        LI      $1, HOSTFS_HDR_PA
        ldl     $2, 0($1)               ; /* p_type */
        cmpeq   $2, 1, $3               ; /* PT_LOAD = 1 */
        beq     $3, elf_ph_next
        ldq     $5, 8($1)               ; /* p_offset */
        ldq     $6, 24($1)              ; /* p_paddr */
        bne     $6, 1f
        ldq     $6, 16($1)              ; /* fallback to p_vaddr */
1:      LI      $7, 0x00000003FFFFFFFF
        and     $6, $7, $6              ; /* strip KSEG prefix if present */
        ldq     $7, 32($1)              ; /* p_filesz */
        ldq     $19, 40($1)             ; /* p_memsz */
        ; /* Copy p_filesz bytes in <= 0x10000 chunks */
elf_rd_chunk:
        beq     $7, elf_bss
        LI      $2, 0x10000
        cmpult  $7, $2, $3
        beq     $3, 2f
        lda     $2, 0($7)
2:      bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $3, HOSTFS_OP_READ($31)
        stl     $3, 0($1)
        stl     $12, 8($1)
        stq     $5, 16($1)
        stq     $6, 24($1)
        stl     $2, 32($1)
        bsr     $26, hostfs_call
        ble     $0, 91f
        addq    $5, $0, $5
        addq    $6, $0, $6
        subq    $7, $0, $7
        subq    $19, $0, $19
        br      $31, elf_rd_chunk
elf_bss:
        ble     $19, elf_ph_next
        stb     $31, 0($6)
        addq    $6, 1, $6
        subq    $19, 1, $19
        br      $31, elf_bss
elf_ph_next:
        addq    $20, $22, $20
        subq    $24, 1, $24
        br      $31, elf_ph_loop

hostfs_load_raw:
        LI      $14, HOSTFS_RAW_PA      ; /* entry = 0x200000 */
        lda     $5, 0($31)              ; /* offset */
        LI      $6, HOSTFS_RAW_PA       ; /* dest */
        lda     $7, 0($13)              ; /* remaining */
raw_rd_chunk:
        beq     $7, hostfs_load_done
        LI      $2, 0x10000
        cmpult  $7, $2, $3
        beq     $3, 1f
        lda     $2, 0($7)
1:      bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $3, HOSTFS_OP_READ($31)
        stl     $3, 0($1)
        stl     $12, 8($1)
        stq     $5, 16($1)
        stq     $6, 24($1)
        stl     $2, 32($1)
        bsr     $26, hostfs_call
        ble     $0, 91f
        addq    $5, $0, $5
        addq    $6, $0, $6
        subq    $7, $0, $7
        br      $31, raw_rd_chunk

hostfs_load_done:
        ; /* CLOSE(fd) */
        bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $2, HOSTFS_OP_CLOSE($31)
        stl     $2, 0($1)
        stl     $12, 8($1)
        bsr     $26, hostfs_call
        mb
        hw_mtpr $31, EV6_ITB_IA
        hw_mtpr $31, EV6_DTB_IA
        bne     $15, hostfs_jump
        bsr     $9, 1f
1:      lda     $16, (hostfs_loaded_msg - 1b)($9)
        bsr     $26, hostfs_puts
        br      $31, clipper_srm_main

hostfs_jump:
        ; /* Physical bare-metal entry (< 2 GB): keep PALmode=1 (bit 0) so
        ;  * physical addresses execute directly without requiring caller PTBR. */
        LI      $1, 0x00000003FFFFFFFF
        and     $14, $1, $14
        bis     $14, 1, $14
        LI      $30, 0x0007F000         ; /* safe physical stack below HWRPB */
        hw_ret_stall ($14)

90:     bsr     $9, 901f
901:    lda     $16, (hostfs_err_open - 901b)($9)
        bsr     $26, hostfs_puts
        br      $31, clipper_srm_main

91:     bsr     $26, hostfs_zero_req
        LI      $1, HOSTFS_REQ_PA
        lda     $2, HOSTFS_OP_CLOSE($31)
        stl     $2, 0($1)
        stl     $12, 8($1)
        bsr     $26, hostfs_call
        bsr     $9, 911f
911:    lda     $16, (hostfs_err_rd - 911b)($9)
        bsr     $26, hostfs_puts
        br      $31, clipper_srm_main
