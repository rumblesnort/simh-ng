; Copyright (c) 2026 Richard Fogle
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * entry_resident.S - Clipper Resident Firmware, Tsunami Init & HWRPB Setup
;  */

        .include "../../../PALcode/include/ev6_ipr.inc"
        .include "../../../PALcode/include/alpha_pal_arch.inc"
        .include "../include/clipper_hw.inc"

        .globl  _resident_entry
_resident_entry:
        ; /* Capture SROM $18: bits 7:0 = cpu_model (0..5), bit 8 = SRM graphics CTB */
        srl     $18, 8, $15
        and     $15, 1, $15             ; /* $15 = 1 if SET VGA GRAPHICS */
        and     $18, 0xFF, $18
        cmpult  $18, 6, $1
        bne     $1, 0f
        lda     $18, 0($31)
0:      lda     $13, 0($18)

        ; /* Initialize physical stack pointer $30 = 0x7FF00 */
        lda     $30, 8($31)
        sll     $30, 16, $30
        lda     $30, -256($30)

        ; /* Initialize COM1 (8N1, FIFO enabled) at 0x801FC0003F8 */
        bsr     $26, clipper_uart_init
        lda     $16, 0($13)
        bsr     $26, clipper_print_banner

        ; /* Initialize Pchip0 DMA Windows (0x80180000000) */
        lda     $8, 0x0801($31)
        sll     $8, 32, $8
        lda     $9, 0x80($31)
        sll     $9, 24, $9
        bis     $8, $9, $8              ; /* $8 = Pchip0 base */
        hw_st/pq $31, 0x000($8)         ; /* WSBA0 = 0 (disabled) */
        hw_st/pq $31, 0x100($8)         ; /* WSM0 = 0 */
        hw_st/pq $31, 0x200($8)         ; /* TBA0 = 0 */
        ; /* OS QUIRK (Digital UNIX / Tru64): Real ES40/Tsunami SRM places the 1GB direct
        ;  * DMA window at 2GB (0x80000001..0xBFFFFFFF), unlike Miata's 1GB (0x40000001). */
        lda     $9, 1($31)
        sll     $9, 31, $9
        bis     $9, 1, $9
        hw_st/pq $9, 0x040($8)          ; /* WSBA1 = 0x80000001 (1GB direct @ 2GB) */
        lda     $9, 0x3FF0($31)
        sll     $9, 16, $9
        hw_st/pq $9, 0x140($8)          ; /* WSM1 = 0x3FF00000 */
        hw_st/pq $31, 0x240($8)         ; /* TBA1 = 0 */

        ; /* Unmask Tsunami Cchip DIM0 bit 55 (ISA PIC cascade) */
        lda     $8, 0x0801($31)
        sll     $8, 32, $8
        lda     $9, 0xA0($31)
        sll     $9, 24, $9
        bis     $8, $9, $8              ; /* $8 = Cchip base */
        lda     $9, 1($31)
        sll     $9, 55, $9
        hw_st/pq $9, 0x200($8)          ; /* DIM0 = (1 << 55) */

        ; /* Enable RTC 1024 Hz periodic IRQ (reg 0x0B = 0x46: PIE|DM|24h) */
        lda     $8, 0x0801($31)
        sll     $8, 32, $8
        lda     $9, 0xFC($31)
        sll     $9, 24, $9
        bis     $8, $9, $8              ; /* $8 = PCI0 I/O base */
        lda     $9, 0x0B($31)
        stb     $9, 0x70($8)
        lda     $9, 0x46($31)
        stb     $9, 0x71($8)

        ; /* Initialize HWRPB at HWRPB_PA (0x80000) */
        lda     $10, 8($31)
        sll     $10, 16, $10            ; /* $10 = 0x80000 */
        ; /* Zero 8KB at 0x80000..0x81FFF (full 8KB HWRPB page; ISACFG lives at +0x1000) */
        lda     $1, 0($10)
        lda     $2, 1024($31)
1:      hw_st/pq $31, 0($1)
        addq    $1, 8, $1
        subq    $2, 1, $2
        bne     $2, 1b

        ; /* Magic "HWRPB\0\0\0" at HWRPB_IDENT (0x008) */
        hw_st/pq $10, HWRPB_PHYS($10)   ; /* phys_addr = 0x80000 */
        lda     $1, 0x48($31)
        stb     $1, 0x08($10)
        lda     $1, 0x57($31)
        stb     $1, 0x09($10)
        lda     $1, 0x52($31)
        stb     $1, 0x0A($10)
        lda     $1, 0x50($31)
        stb     $1, 0x0B($10)
        lda     $1, 0x42($31)
        stb     $1, 0x0C($10)
        lda     $1, 7($31)
        hw_st/pq $1, HWRPB_REVISION($10)
        lda     $1, 0x10($31)
        sll     $1, 8, $1               ; /* 0x1000 = 4096 */
        hw_st/pq $1, HWRPB_SIZE($10)
        hw_st/pq $31, HWRPB_CPUID($10)
        lda     $1, 1($31)
        sll     $1, 13, $1
        hw_st/pq $1, HWRPB_PAGESIZE($10)
        lda     $1, 44($31)
        hw_st/pq $1, HWRPB_PA_BITS($10)
        lda     $1, 255($31)
        hw_st/pq $1, HWRPB_MAX_ASN($10)
        ; /* Compute $14 = &clipper_model_tab[$13] (128 bytes/entry) */
        bsr     $14, 10f
10:     lda     $14, (clipper_model_tab - 10b)($14)
        sll     $13, 7, $1
        addq    $14, $1, $14

        hw_ld/pq $1, 0x00($14)          ; /* sys_type */
        hw_st/pq $1, HWRPB_SYSTYPE($10)
        hw_ld/pq $1, 0x08($14)          ; /* sys_var */
        hw_st/pq $1, HWRPB_SYSVAR($10)
        lda     $1, 1($31)
        hw_st/pq $1, HWRPB_SYSREV($10)
        lda     $1, 1($31)
        sll     $1, 22, $1              ; /* 4194304 = 1024 * 4096 */
        hw_st/pq $1, HWRPB_INTR_FREQ($10)
        hw_ld/pq $1, 0x10($14)          ; /* cycle_freq */
        hw_st/pq $1, HWRPB_CYCLE_FREQ($10)
        lda     $1, 2($31)
        sll     $1, 32, $1
        hw_st/pq $1, HWRPB_VPTB($10)
        lda     $1, 1($31)
        hw_st/pq $1, HWRPB_NUM_CPU($10)
        lda     $1, 640($31)
        hw_st/pq $1, HWRPB_CPU_SZ($10)
        lda     $1, 0x180($31)
        hw_st/pq $1, HWRPB_CPU_OFF($10)
        lda     $1, 1($31)
        hw_st/pq $1, HWRPB_N_CTB($10)
        lda     $1, 320($31)
        hw_st/pq $1, HWRPB_CTB_SZ($10)
        lda     $1, 0x400($31)
        hw_st/pq $1, HWRPB_CTB_OFF($10)
        lda     $1, 0x580($31)
        hw_st/pq $1, HWRPB_CRB_OFF($10)
        lda     $1, 0x700($31)
        hw_st/pq $1, HWRPB_MDT_OFF($10)
        ; /* OS QUIRK (Digital UNIX / Tru64): rpb_config_off is read as PA */
        lda     $1, 0x1000($10)
        hw_st/pq $1, HWRPB_CONFIG_OFF($10)
        ; /* OS QUIRK (OpenVMS ES40 SYS$CPU_ROUTINES_2208.EXE): ES40 reads EXE$GL_GCT
        ;  * (from HWRPB_FRU_OFF) and walks the GCT root node; NULL causes BUGCHK 0x1CC. */
        lda     $1, 0x0E00($31)
        hw_st/pq $1, HWRPB_FRU_OFF($10)
        lda     $1, 0x0900($31)
        hw_st/pq $1, HWRPB_DSRDB_OFF($10)

        ; /* PCS at +0x180: cpu_type = 8 (EV6) */
        lda     $11, 0x180($10)
        lda     $1, 0x1EC($31)
        hw_st/pq $1, 0x080($11)         ; /* flags */
        lda     $1, 0x40($31)
        sll     $1, 8, $1
        hw_st/pq $1, 0x088($11)         ; /* pal_mem_size = 0x4000 */
        lda     $1, 0x10($31)
        sll     $1, 8, $1
        hw_st/pq $1, 0x090($11)         ; /* pal_scratch_size = 0x1000 */
        lda     $1, 2($31)
        sll     $1, 16, $1
        hw_st/pq $1, 0x098($11)         ; /* pal_mem_pa = 0x20000 */
        lda     $1, 0x1000($1)
        hw_st/pq $1, 0x0A0($11)         ; /* pal_scratch_pa = 0x21000 */
        hw_ld/pq $1, 0x18($14)          ; /* cpu_type (8=EV6, 11=EV67, 12=EV68CB) */
        hw_st/pq $1, 0x0B0($11)
        LI      $1, 0x0001000200020702
        hw_st/pq $1, 0x0A8($11)         ; /* pal_revision */
        hw_st/pq $1, 0x1D0($11)         ; /* palcode_avail[0] */
        hw_st/pq $1, 0x1D8($11)         ; /* palcode_avail[1] */
        hw_st/pq $1, 0x1E0($11)         ; /* palcode_avail[2] */

        ; /* CTB at +0x400: Format 4 serial (default) or graphics ([AARM3] Ch. 26 Sec. 26.1.3) */
        lda     $11, 0x400($10)
        lda     $1, 4($31)
        hw_st/pq $1, 0x00($11)          ; /* ctb_type = 4 (CTB_TYPE4) */
        lda     $1, 288($31)
        hw_st/pq $1, 0x18($11)          ; /* ctb_len = 288 (320 - 32) */
        lda     $1, 21($31)
        hw_st/pq $1, 0x20($11)          ; /* ctb_ipl = 21 */
        bne     $15, 20f
        ; /* Serial console (CTB_PRINTERPORT = 2, COM1 IRQ 4 -> SCB 0x840) */
        lda     $1, 0x840($31)
        hw_st/pq $1, 0x28($11)          ; /* ctb_tintr_vec */
        hw_st/pq $1, 0x30($11)          ; /* ctb_rintr_vec */
        lda     $1, 2($31)
        hw_st/pq $1, 0x38($11)          ; /* ctb_term_type = 2 (CTB_PRINTERPORT) */
        br      $31, 21f
20:     ; /* Graphics console (CTB_GRAPHICS = 3, PCI0 slot 4 PBXGA + ISA KBD IRQ 1 -> 0x810) */
        lda     $1, 0x810($31)
        hw_st/pq $1, 0x28($11)          ; /* ctb_tintr_vec */
        hw_st/pq $1, 0x30($11)          ; /* ctb_rintr_vec */
        lda     $1, 3($31)
        hw_st/pq $1, 0x38($11)          ; /* ctb_term_type = 3 (CTB_GRAPHICS) */
        lda     $1, 2($31)
        hw_st/pq $1, 0x40($11)          ; /* ctb_keybd_type = 2 (PCXAL US PS/2) */
        lda     $1, 8($31)
        hw_st/pq $1, 0x78($11)          ; /* ctb_font_width = 8 */
        lda     $1, 16($31)
        hw_st/pq $1, 0x80($11)          ; /* ctb_font_height = 16 */
        lda     $1, 1024($31)
        hw_st/pq $1, 0x88($11)          ; /* ctb_mon_width = 1024 */
        lda     $1, 768($31)
        hw_st/pq $1, 0x90($11)          ; /* ctb_mon_height = 768 */
        lda     $1, 75($31)
        hw_st/pq $1, 0x98($11)          ; /* ctb_dpi = 75 */
        lda     $1, 8($31)
        hw_st/pq $1, 0xA0($11)          ; /* ctb_planes = 8 */
        lda     $1, 64($31)
        hw_st/pq $1, 0xA8($11)          ; /* ctb_cur_width = 64 */
        hw_st/pq $1, 0xB0($11)          ; /* ctb_cur_height = 64 */
        lda     $1, 1($31)
        hw_st/pq $1, 0xB8($11)          ; /* ctb_head_cnt = 1 */
        LI      $1, 0x00030004          ; /* ctb_turboslot: type=3(PCI), bus=0, slot=4 */
        hw_st/pq $1, 0xF0($11)
21:

        ; /* CRB at +0x580 using Procedure Descriptors in firmware map[0] */
        lda     $11, 0x580($10)
        lda     $2, 0x1000($31)
        sll     $2, 16, $2              ; /* 0x10000000 */
        bsr     $3, 3f
3:      lda     $1, (clipper_crb_dispatch_pd - 3b)($3)
        hw_st/pq $1, 0x08($11)          ; /* dispatch_pa */
        addq    $1, $2, $4
        hw_st/pq $4, 0x00($11)          ; /* dispatch_va */
        hw_st/pq $31, 0x00($1)          ; /* dispatch_pd[0] = 0 */
        lda     $4, (clipper_crb_dispatch - 3b)($3)
        addq    $4, $2, $4
        hw_st/pq $4, 0x08($1)           ; /* dispatch_pd[1] = code VA */

        lda     $1, (clipper_crb_fixup_pd - 3b)($3)
        hw_st/pq $1, 0x18($11)          ; /* fixup_pa */
        addq    $1, $2, $4
        hw_st/pq $4, 0x10($11)          ; /* fixup_va */
        hw_st/pq $31, 0x00($1)          ; /* fixup_pd[0] = 0 */
        lda     $4, (clipper_crb_fixup - 3b)($3)
        addq    $4, $2, $4
        hw_st/pq $4, 0x08($1)           ; /* fixup_pd[1] = code VA */

        lda     $1, 1($31)
        hw_st/pq $1, 0x20($11)          ; /* map_entries = 1 */
        lda     $1, 32($31)
        hw_st/pq $1, 0x28($11)          ; /* map_pages = 32 */
        lda     $2, 0x1001($31)
        sll     $2, 16, $2              ; /* 0x10010000 */
        hw_st/pq $2, 0x30($11)          ; /* map[0].va */
        lda     $1, 1($31)
        sll     $1, 16, $1              ; /* 0x10000 */
        hw_st/pq $1, 0x38($11)          ; /* map[0].pa */
        lda     $1, 32($31)
        hw_st/pq $1, 0x40($11)          ; /* map[0].count = 32 */

        ; /* MEMDSC at +0x700: 3 clusters (0..0x80 reserved, 0x80..total-0x40 free, total-0x40..total reserved) */
        LI      $5, 0x801A0000100       ; /* Tsunami Cchip AAR0 */
        hw_ld/pq $5, 0($5)
        srl     $5, 12, $5
        and     $5, 0xF, $5             ; /* size code: MEMSIZE = 8MB << code */
        cmoveq  $5, 5, $5               ; /* fallback 256MB (code=5) */
        lda     $6, 0x400($31)          ; /* 1024 pages (8MB) */
        sll     $6, $5, $6              ; /* $6 = total_pages (0x8000=256M, 0x10000=512M, 0x20000=1024M) */

        lda     $11, 0x700($10)
        lda     $1, 3($31)
        hw_st/pq $1, 0x010($11)         ; /* numclusters = 3 */
        hw_st/pq $31, 0x018($11)        ; /* c0 start_pfn = 0 */
        lda     $1, 0x80($31)
        hw_st/pq $1, 0x020($11)         ; /* c0 numpages = 128 */
        lda     $2, 1($31)
        hw_st/pq $2, 0x048($11)         ; /* c0 usage = 1 */
        hw_st/pq $1, 0x050($11)         ; /* c1 start_pfn = 0x80 */
        subq    $6, 0xC0, $1            ; /* total_pages - 0xC0 */
        hw_st/pq $1, 0x058($11)         ; /* c1 numpages */
        hw_st/pq $1, 0x060($11)         ; /* c1 tested_pages */
        lda     $2, 0x1005($31)
        sll     $2, 16, $2
        hw_st/pq $2, 0x068($11)         ; /* c1 bitmap_va = 0x10050000 */
        lda     $2, 9($31)
        sll     $2, 16, $2
        hw_st/pq $2, 0x070($11)         ; /* c1 bitmap_pa = 0x90000 */
        hw_st/pq $31, 0x080($11)        ; /* c1 usage = 0 */
        ; /* c2: 64 reserved pages at top of RAM (total_pages - 0x40 .. total_pages - 1) */
        subq    $6, 0x40, $1
        hw_st/pq $1, 0x088($11)         ; /* c2 start_pfn */
        lda     $1, 0x40($31)
        hw_st/pq $1, 0x090($11)         ; /* c2 numpages = 64 */
        lda     $1, 1($31)
        hw_st/pq $1, 0x0B8($11)         ; /* c2 usage = 1 */

        ; /* Fill ((total_pages - 0xC0) >> 6) qwords of Cluster 1 bitmap at 0x90000 with -1 and compute csum */
        lda     $1, -1($31)
        subq    $6, 0xC0, $3
        srl     $3, 6, $3               ; /* qwords = c1_numpages / 64 */
        lda     $4, 0($31)
5:      hw_st/pq $1, 0($2)
        addq    $4, $1, $4
        addq    $2, 8, $2
        subq    $3, 1, $3
        bne     $3, 5b
        hw_st/pq $4, 0x078($11)         ; /* c1 bitmap_csum */

        ; /* Compute 23-qword MEMDSC checksum (+0x008..+0x0B8 -> +0x000) */
        addq    $11, 8, $1
        lda     $2, 23($31)
        lda     $3, 0($31)
51:     hw_ld/pq $4, 0($1)
        addq    $3, $4, $3
        addq    $1, 8, $1
        subq    $2, 1, $2
        bne     $2, 51b
        hw_st/pq $3, 0x000($11)

        ; /* DSRDB at +0x900: populated from clipper_model_tab[$13] ($14) */
        lda     $11, 0x900($10)
        hw_ld/pq $1, 0x20($14)          ; /* smm */
        hw_st/pq $1, 0x000($11)         ; /* smm */
        lda     $1, 0x18($31)
        hw_st/pq $1, 0x008($11)         ; /* lurt_off */
        lda     $1, 0x28($31)
        hw_st/pq $1, 0x010($11)         ; /* sysname_off */
        hw_ld/pq $1, 0x28($14)          ; /* sysname_len */
        hw_st/pq $1, 0x028($11)         ; /* sysname_len */
        addq    $14, 0x30, $1           ; /* src = sysname[0..39] */
        addq    $11, 0x030, $2          ; /* dst = DSRDB + 0x030 */
        lda     $3, 5($31)
52:     hw_ld/pq $4, 0($1)
        hw_st/pq $4, 0($2)
        addq    $1, 8, $1
        addq    $2, 8, $2
        subq    $3, 1, $3
        bne     $3, 52b

        ; /* ISACFG at +0x1000 (COM1, COM2, LPT1, FLOPPY, plus MOUSE & KBD when graphics console active) */
        lda     $11, 0x1000($10)
        lda     $1, 4($31)
        beq     $15, 70f
        lda     $1, 6($31)
70:     hw_st/pl $1, 0x010($11)         ; /* num_entries = 4 (serial) or 6 (graphics) */
        lda     $1, 1($31)
        sll     $1, 63, $5              ; /* ISA_NOT_USED (64-bit) */
        lda     $1, 1($31)
        sll     $1, 31, $6              ; /* ISA_NOT_USED (32-bit) */
        addq    $11, 0x20, $4
        lda     $7, 6($31)
7:      lda     $8, 13($31)
        addq    $4, 0x28, $9
8:      hw_st/pq $5, 0($9)
        addq    $9, 8, $9
        subq    $8, 1, $8
        bne     $8, 8b
        lda     $8, 8($31)
        addq    $4, 0x98, $9
9:      hw_st/pl $6, 0($9)
        addq    $9, 4, $9
        subq    $8, 1, $8
        bne     $8, 9b
        addq    $4, 0xC8, $4
        subq    $7, 1, $7
        bne     $7, 7b
        ; /* Entry 0: COM1 */
        addq    $11, 0x20, $4
        lda     $1, 1($31)
        hw_st/pl $1, 0x000($4)
        hw_st/pl $1, 0x090($4)
        lda     $1, 0x3F8($31)
        hw_st/pq $1, 0x020($4)
        lda     $1, 4($31)
        hw_st/pl $1, 0x0A8($4)
        LI      $1, 0x00000000314D4F43  ; /* "COM1" */
        hw_st/pq $1, 0x0B8($4)
        ; /* Entry 1: COM2 */
        addq    $4, 0xC8, $4
        lda     $1, 1($31)
        hw_st/pl $1, 0x000($4)
        hw_st/pl $1, 0x008($4)
        hw_st/pl $1, 0x090($4)
        lda     $1, 0x2F8($31)
        hw_st/pq $1, 0x020($4)
        lda     $1, 3($31)
        hw_st/pl $1, 0x0A8($4)
        LI      $1, 0x00000000324D4F43  ; /* "COM2" */
        hw_st/pq $1, 0x0B8($4)
        ; /* Entry 2: LPT1 */
        addq    $4, 0xC8, $4
        lda     $1, 1($31)
        hw_st/pl $1, 0x000($4)
        lda     $1, 2($31)
        hw_st/pl $1, 0x008($4)
        lda     $1, 1($31)
        hw_st/pl $1, 0x090($4)
        lda     $1, 0x378($31)
        hw_st/pq $1, 0x020($4)
        lda     $1, 7($31)
        hw_st/pl $1, 0x0A8($4)
        LI      $1, 0x000000003154504C  ; /* "LPT1" */
        hw_st/pq $1, 0x0B8($4)
        ; /* Entry 3: FLOPPY */
        addq    $4, 0xC8, $4
        lda     $1, 1($31)
        hw_st/pl $1, 0x000($4)
        lda     $1, 3($31)
        hw_st/pl $1, 0x008($4)
        lda     $1, 1($31)
        hw_st/pl $1, 0x090($4)
        lda     $1, 0x3F0($31)
        hw_st/pq $1, 0x020($4)
        lda     $1, 2($31)
        hw_st/pl $1, 0x098($4)
        lda     $1, 6($31)
        hw_st/pl $1, 0x0A8($4)
        LI      $1, 0x00005950504F4C46  ; /* "FLOPPY" */
        hw_st/pq $1, 0x0B8($4)
        beq     $15, 71f
        ; /* Entry 4: MOUSE (i8042 PS/2 keyboard & mouse, iobase=0x60, irq0=12, irq1=1) */
        addq    $4, 0xC8, $4
        lda     $1, 1($31)
        hw_st/pl $1, 0x000($4)
        lda     $1, 4($31)
        hw_st/pl $1, 0x008($4)
        lda     $1, 1($31)
        hw_st/pl $1, 0x090($4)
        lda     $1, 0x60($31)
        hw_st/pq $1, 0x020($4)
        lda     $1, 12($31)
        hw_st/pl $1, 0x0A8($4)
        lda     $1, 1($31)
        hw_st/pl $1, 0x0AC($4)
        LI      $1, 0x0000004553554F4D  ; /* "MOUSE" */
        hw_st/pq $1, 0x0B8($4)
        ; /* Entry 5: KBD (i8042 PS/2 keyboard, iobase=0x60, irq0=1) */
        addq    $4, 0xC8, $4
        lda     $1, 1($31)
        hw_st/pl $1, 0x000($4)
        lda     $1, 5($31)
        hw_st/pl $1, 0x008($4)
        lda     $1, 1($31)
        hw_st/pl $1, 0x090($4)
        lda     $1, 0x60($31)
        hw_st/pq $1, 0x020($4)
        lda     $1, 1($31)
        hw_st/pl $1, 0x0A8($4)
        LI      $1, 0x000000000044424B  ; /* "KBD" */
        hw_st/pq $1, 0x0B8($4)
71:

        ; /* Minimal clean-room GCT/FRU table at HWRPB + 0x0E00 (PA 0x80E00..0x80E7F) */
        lda     $11, 0xE00($10)
        LI      $1, 0x0000000000800000  ; /* GCT header: type=0, subtype=0, size=0x0080 */
        hw_st/pq $1, 0x00($11)
        LI      $1, 0x59584C4700000000  ; /* checksum=0, magic='GLXY' */
        hw_st/pq $1, 0x38($11)
        LI      $1, 0x0000000000400001  ; /* GCT_TYPE_ROOT(1), subtype=0, size=0x0040 */
        hw_st/pq $1, 0x40($11)
        LI      $1, 0x59584C4700000000  ; /* checksum=0, magic='GLXY' */
        hw_st/pq $1, 0x78($11)

        ; /* Compute 64-bit HWRPB checksum of first 36 quadwords (0x000..0x118) -> HWRPB_CHKSUM (0x120) */
        lda     $1, 0($10)
        lda     $2, 36($31)
        lda     $3, 0($31)
6:      hw_ld/pq $4, 0($1)
        addq    $3, $4, $3
        addq    $1, 8, $1
        subq    $2, 1, $2
        bne     $2, 6b
        hw_st/pq $3, HWRPB_CHKSUM($10)

        ; /* Zero PALcode scratch at 0x21000..0x210F8 */
        lda     $1, 2($31)
        sll     $1, 16, $1
        lda     $1, 0x1000($1)
        lda     $2, 32($31)
2:      hw_st/pq $31, 0($1)
        addq    $1, 8, $1
        subq    $2, 1, $2
        bne     $2, 2b

        ; /* Initialize PCB at 0x82000 */
        lda     $23, 8($31)
        sll     $23, 16, $23
        lda     $1, 0x2000($31)
        addq    $23, $1, $23
        lda     $1, (L1PT_PA >> 13)($31)
        hw_st/pq $1, 0x10($23)

        ; /* Enter interactive Clipper SRM console */
        br      $31, clipper_srm_main

        ; /* 6-entry 128-byte-strided Clipper model table:
        ;  * +0x00 sys_type, +0x08 sys_var, +0x10 cycle_freq, +0x18 cpu_type,
        ;  * +0x20 smm, +0x28 sysname_len, +0x30..+0x57 sysname (40B), +0x58..+0x7F pad */
        .align  3
clipper_model_tab:
        ; /* 0: ES40 */
        .quad   34, 0x1401, 500000000, 8, 2016, 16
        .ascii  "AlphaServer ES40"
        .byte   0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0
        .quad   0, 0, 0, 0, 0
        ; /* 1: ES45 */
        .quad   38, 0x0401, 1000000000, 12, 2026, 16
        .ascii  "AlphaServer ES45"
        .byte   0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0
        .quad   0, 0, 0, 0, 0
        ; /* 2: DS20 */
        .quad   34, 0x1801, 500000000, 8, 2009, 16
        .ascii  "AlphaServer DS20"
        .byte   0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0
        .quad   0, 0, 0, 0, 0
        ; /* 3: DS20E */
        .quad   34, 0x1801, 667000000, 11, 2019, 17
        .ascii  "AlphaServer DS20E"
        .byte   0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0
        .quad   0, 0, 0, 0, 0
        ; /* 4: DS10 */
        .quad   34, 0x1C01, 466000000, 8, 2017, 16
        .ascii  "AlphaServer DS10"
        .byte   0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0
        .quad   0, 0, 0, 0, 0
        ; /* 5: DP264 */
        .quad   34, 0x0401, 500000000, 8, 2002, 13
        .ascii  "AlphaPC 264DP"
        .byte   0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0
        .quad   0, 0, 0, 0, 0
