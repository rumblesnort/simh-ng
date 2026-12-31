; entry_resident.S: DEC 3000 (KN15AA) SROM Handoff, HWRPB & Console Page Tables
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

.align 3
_resident_srom_entry:
_srm_entry:
    ; Enable shadow registers and initialize ICSR/MCSR/PAL_BASE
    LI      r1, (ICSR_INIT_VAL & ~(1 << ICSR_BSE_V))
    HW_MTPR r1, EV5_ICSR
    LI      r1, MCSR_INIT_VAL
    HW_MTPR r1, EV5_MCSR
    LI      r1, PAL_CONS_BASE
    HW_MTPR r1, EV5_PAL_BASE

    ; Enable the process cycle counter. The ELF/SROM handoff enters at
    ; _srm_entry and bypasses pal_console.S con_reset_cont (which normally
    ; does this). Digital UNIX 4.0E DELAY() on KN15AA spins on RPCC deltas
    ; (cycles/usec from HWRPB cycle_freq); with the counter stopped the kernel
    ; hangs forever right after "No B-cache detected". [AARM3] Sec. 4.11.8 RPCC.
    LI      r1, (1 << CC_CTL_ENB_BIT)
    HW_MTPR r1, EV5_CC_CTL

    ; Save memory size from SROM handoff (r17) or default 256 MB
    LI      r1, 0x10000000
    BEQ     r17, 1f
    MOV     r17, r1
1:  HW_MTPR r1, PT_MEMSIZE

    ; Clear HWRPB + Page Tables (0x80000..0x8FFFF)
    LI      r10, HWRPB_PA
    LI      r2, 8192
2:  HW_ST/VQ r31, 0(r10)
    ADDQ    r10, 8, r10
    SUBQ    r2, 1, r2
    BNE     r2, 2b

    ; Populate HWRPB at 0x80000
    LI      r10, HWRPB_PA
    HW_ST/VQ r10, HWRPB_PHYS(r10)
    LI      r2, 0x0000004250525748      ; "HWRPB\0\0\0"
    HW_ST/VQ r2, HWRPB_IDENT(r10)
    LI      r2, 7
    HW_ST/VQ r2, HWRPB_REVISION(r10)
    LI      r2, 4096
    HW_ST/VQ r2, HWRPB_SIZE(r10)
    LI      r2, 8192
    HW_ST/VQ r2, HWRPB_PAGESIZE(r10)
    LI      r2, 40
    HW_ST/VQ r2, HWRPB_PA_BITS(r10)
    LI      r2, 127
    HW_ST/VQ r2, HWRPB_MAX_ASN(r10)
    LI      r2, 4                       ; ST_DEC_3000_500 = 4
    HW_ST/VQ r2, HWRPB_SYSTYPE(r10)
    LI      r2, 0x0400                  ; Serial console
    HW_ST/VQ r2, HWRPB_SYSVAR(r10)
    LI      r2, 4194304
    HW_ST/VQ r2, HWRPB_INTR_FREQ(r10)
    LI      r2, 150000000               ; 150 MHz EV4
    HW_ST/VQ r2, HWRPB_CYCLE_FREQ(r10)
    LI      r2, 0x0000000200000000
    HW_ST/VQ r2, HWRPB_VPTB(r10)
    LI      r2, 1
    HW_ST/VQ r2, HWRPB_NUM_CPU(r10)
    LI      r2, 640
    HW_ST/VQ r2, HWRPB_CPU_SZ(r10)
    LI      r2, 0x0180
    HW_ST/VQ r2, HWRPB_CPU_OFF(r10)
    LI      r2, 1
    HW_ST/VQ r2, HWRPB_N_CTB(r10)
    LI      r2, 256
    HW_ST/VQ r2, HWRPB_CTB_SZ(r10)
    LI      r2, 0x0480
    HW_ST/VQ r2, HWRPB_CTB_OFF(r10)
    LI      r2, 0x0580
    HW_ST/VQ r2, HWRPB_CRB_OFF(r10)
    LI      r2, 0x0700
    HW_ST/VQ r2, HWRPB_MDT_OFF(r10)
    LI      r2, 0x0900
    HW_ST/VQ r2, HWRPB_DSRDB_OFF(r10)

    ; PCS at +0x180: cpu_type = 2 (EV4)
    LDA     r11, 0x180(r10)
    LI      r2, 0x1EC
    HW_ST/VQ r2, 0x080(r11)
    LI      r2, 0x4000
    HW_ST/VQ r2, 0x088(r11)
    LI      r2, 0x1000
    HW_ST/VQ r2, 0x090(r11)
    LI      r2, 0x10000
    HW_ST/VQ r2, 0x098(r11)
    LI      r2, 0x11000
    HW_ST/VQ r2, 0x0A0(r11)
    LI      r2, 0x0001000100010702      ; Active Console pal_revision (variant 1, not OSF/1)
    HW_ST/VQ r2, 0x0A8(r11)
    LI      r2, 2                       ; cpu_type = EV4
    HW_ST/VQ r2, 0x0B0(r11)
    LI      r2, 0x0001000100010702
    HW_ST/VQ r2, 0x1D0(r11)             ; palcode_avail[0] (Console)
    HW_ST/VQ r2, 0x1D8(r11)             ; palcode_avail[1] (OpenVMS)
    LI      r2, 0x0001000200020702
    HW_ST/VQ r2, 0x1E0(r11)             ; palcode_avail[2] (OSF/1)

    ; CTB at +0x480: format 4 serial
    LDA     r11, 0x480(r10)
    LI      r2, 4
    HW_ST/VQ r2, 0x00(r11)
    LI      r2, 224
    HW_ST/VQ r2, 0x18(r11)
    LI      r2, 21
    HW_ST/VQ r2, 0x20(r11)
    LI      r2, 0x800
    HW_ST/VQ r2, 0x28(r11)
    HW_ST/VQ r2, 0x30(r11)
    LI      r2, 2
    HW_ST/VQ r2, 0x38(r11)
    LI      r2, 24
    HW_ST/VQ r2, 0x48(r11)
    LI      r2, 80
    HW_ST/VQ r2, 0x50(r11)

    ; CRB at +0x580
    LDA     r11, 0x580(r10)
    LI      r2, 0x10000000
    LI      r1, dec3000_crb_dispatch_pd
    HW_ST/VQ r1, 0x08(r11)
    ADDQ    r1, r2, r4
    HW_ST/VQ r4, 0x00(r11)
    HW_ST/VQ r31, 0x00(r1)
    LI      r4, dec3000_crb_dispatch
    ADDQ    r4, r2, r4
    HW_ST/VQ r4, 0x08(r1)

    LI      r1, dec3000_crb_fixup_pd
    HW_ST/VQ r1, 0x18(r11)
    ADDQ    r1, r2, r4
    HW_ST/VQ r4, 0x10(r11)
    HW_ST/VQ r31, 0x00(r1)
    LI      r4, dec3000_crb_fixup
    ADDQ    r4, r2, r4
    HW_ST/VQ r4, 0x08(r1)

    LI      r1, 1
    HW_ST/VQ r1, 0x20(r11)
    LI      r1, 32
    HW_ST/VQ r1, 0x28(r11)
    LI      r2, 0x10010000
    HW_ST/VQ r2, 0x30(r11)
    LI      r1, 0x10000
    HW_ST/VQ r1, 0x38(r11)
    LI      r1, 32
    HW_ST/VQ r1, 0x40(r11)

    ; MEMDSC at +0x700: 3 clusters
    HW_MFPR r6, PT_MEMSIZE
    SRL     r6, 13, r6
    LDA     r11, 0x700(r10)
    LI      r1, 3
    HW_ST/VQ r1, 0x010(r11)
    HW_ST/VQ r31, 0x018(r11)
    LI      r1, 0x80
    HW_ST/VQ r1, 0x020(r11)
    LI      r2, 1
    HW_ST/VQ r2, 0x048(r11)
    HW_ST/VQ r1, 0x050(r11)
    SUBQ    r6, 0xC0, r1
    HW_ST/VQ r1, 0x058(r11)
    HW_ST/VQ r1, 0x060(r11)
    LI      r2, 0x10050000
    HW_ST/VQ r2, 0x068(r11)
    LI      r2, BITMAP_PA
    HW_ST/VQ r2, 0x070(r11)
    HW_ST/VQ r31, 0x080(r11)
    SUBQ    r6, 0x40, r1
    HW_ST/VQ r1, 0x088(r11)
    LI      r1, 0x40
    HW_ST/VQ r1, 0x090(r11)
    LI      r1, 1
    HW_ST/VQ r1, 0x0B8(r11)

    LI      r1, -1
    SUBQ    r6, 0xC0, r3
    SRL     r3, 6, r3
    MOV     0, r4
5:  HW_ST/VQ r1, 0(r2)
    ADDQ    r4, r1, r4
    ADDQ    r2, 8, r2
    SUBQ    r3, 1, r3
    BNE     r3, 5b
    HW_ST/VQ r4, 0x078(r11)

    ADDQ    r11, 8, r1
    LI      r2, 23
    MOV     0, r3
51: HW_LD/VQ r4, 0(r1)
    ADDQ    r3, r4, r3
    ADDQ    r1, 8, r1
    SUBQ    r2, 1, r2
    BNE     r2, 51b
    HW_ST/VQ r3, 0x000(r11)

    ; DSRDB at +0x900
    LDA     r11, 0x900(r10)
    HW_ST/VQ r31, 0x000(r11)
    LI      r1, 0x18
    HW_ST/VQ r1, 0x008(r11)
    LI      r1, 0x28
    HW_ST/VQ r1, 0x010(r11)
    LI      r1, 15
    HW_ST/VQ r1, 0x028(r11)
    LI      r1, dec3000_sysname_str
    ADDQ    r11, 0x030, r2
    LI      r3, 2
52: HW_LD/VQ r4, 0(r1)
    HW_ST/VQ r4, 0(r2)
    ADDQ    r1, 8, r1
    ADDQ    r2, 8, r2
    SUBQ    r3, 1, r3
    BNE     r3, 52b

    ; HWRPB checksum
    MOV     r10, r1
    LI      r2, 36
    MOV     0, r3
53: HW_LD/VQ r4, 0(r1)
    ADDQ    r3, r4, r3
    ADDQ    r1, 8, r1
    SUBQ    r2, 1, r2
    BNE     r2, 53b
    HW_ST/VQ r3, HWRPB_CHKSUM(r10)

    ; Console Page Tables
    LI      r1, L1PT_PA
    LI      r2, 4096
10: HW_ST/VQ r31, 0(r1)
    ADDQ    r1, 8, r1
    SUBQ    r2, 1, r2
    BNE     r2, 10b

    LI      r4, 0x1111
    LI      r1, L1PT_PA
    LI      r2, (L2PT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)
    LI      r2, (L1PT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 8(r1)

    LI      r1, L2PT_PA + 256
    LI      r2, (L3_HWRPB_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)
    LI      r1, L2PT_PA + 512
    LI      r2, (L3_BOOT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)
    LI      r1, L2PT_PA + 1024
    LI      r2, (L2PT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)

    LI      r1, L3_HWRPB_PA
    LI      r2, (HWRPB_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)

    LI      r5, 8
    LI      r6, 32
    ADDQ    r1, 64, r7
11: SLL     r5, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r7)
    ADDQ    r5, 1, r5
    ADDQ    r7, 8, r7
    SUBQ    r6, 1, r6
    BNE     r6, 11b

    LI      r5, (BITMAP_PA >> 13)
    LI      r6, 8
12: SLL     r5, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r7)
    ADDQ    r5, 1, r5
    ADDQ    r7, 8, r7
    SUBQ    r6, 1, r6
    BNE     r6, 12b

    LI      r1, L3_BOOT_PA
    LI      r5, 0x80
    LI      r6, 128
13: SLL     r5, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)
    ADDQ    r5, 1, r5
    ADDQ    r1, 8, r1
    SUBQ    r6, 1, r6
    BNE     r6, 13b

    LI      r1, L1PT_PA
    HW_MTPR r1, PT_VMS_PTBR
    SRL     r1, 13, r2
    HW_MTPR r2, PT_PTBR
    LI      r2, 0x0000000200000000
    HW_MTPR r2, EV5_IVPTBR
    HW_MTPR r2, EV5_MVPTBR
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA

    LI      r1, 0xFFFFFC0000000000
    LI      r2, dec3000_srm_main
    BIS     r1, r2, r2
    HW_MTPR r2, EV5_EXC_ADDR
    LI      r30, 0xFFFFFC000007FF00
    HW_REI

    .align  3
dec3000_sysname_str:
    .asciz  "DEC 3000 - M500"
    .align  3
