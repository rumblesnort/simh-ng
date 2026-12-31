; entry_resident.S: Alcor EV5/EV56 Bringup, Console Page Tables & HWRPB Setup
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

    .globl  _srm_entry
    .globl  _resident_srom_entry
_srm_entry:
_resident_srom_entry:
    ; Capture SROM a5 (r21): bits 7:0 = cpu_model (0..4), bit 8 = SRM graphics CTB
    SRL     r21, 8, r14
    AND     r14, 1, r14                 ; r14 = 1 if SET VGA GRAPHICS
    AND     r21, 0xFF, r21
    CMPULT  r21, 5, r9
    CMOVEQ  r9, r31, r21
    MOV     r21, r15

    ; Capture SROM a1 (r17) = MEMSIZE, default 256MB if < 16MB
    LI      r8, 0x1000000
    CMPULT  r17, r8, r9
    BEQ     r9, 0f
    LI      r17, 0x10000000
0:
    HW_MTPR r17, PT_MEMSIZE
    HW_MTPR r31, PT_WHAMI
    HW_MTPR r31, PT_SYSVAL
    HW_MTPR r31, PT_UNIQUE
    HW_MTPR r31, PT_MCES
    HW_MTPR r31, PT_KGP
    HW_MTPR r31, PT_PS

    ; Set PAL_BASE = 0x010000 (Console PALcode)
    LI      r1, PAL_CONS_BASE
    HW_MTPR r1, EV5_PAL_BASE

    ; Enable 40-bit superpage in ICSR & MCSR, shadow regs
    LI      r1, ICSR_INIT_VAL
    HW_MTPR r1, EV5_ICSR
    LI      r1, MCSR_INIT_VAL
    HW_MTPR r1, EV5_MCSR
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ALT_MODE
    HW_MTPR r31, EV5_ITB_ASN
    HW_MTPR r31, EV5_DTB_ASN
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    MOV     31, r1
    HW_MTPR r1, EV5_IPL
    LI      r1, (1 << 32)
    HW_MTPR r1, EV5_CC_CTL

    ; Initialize CIA Window 0 (disabled) and Window 1: 1GB direct DMA at PCI 0x40000000 -> PA 0
    LI      r1, CIA_WIN_BASE + 0x0400
    HW_ST/VQ r31, 0x0000(r1)             ; W0_BASE = 0
    LI      r1, CIA_WIN_BASE + 0x0500
    LI      r2, 0x40000001
    HW_ST/VQ r2, 0x0000(r1)              ; W1_BASE
    LI      r2, 0x3FF00000
    HW_ST/VQ r2, 0x0040(r1)              ; W1_MASK
    HW_ST/VQ r31, 0x0080(r1)             ; T1_BASE = 0

    ; Configure PCI0 Slot 9 (ISP1020) via CIA Sparse Config (binary slot 9 << 16, size 0x18 = L_LONG)
    LI      r1, CIA_CFG_BASE + (9 << 16) + 0x18
    LI      r2, 0x00000007
    HW_ST/VQ r2, (0x04 << 5)(r1)         ; CMD = I/O + Mem + BusMaster
    LI      r1, CIA_CFG_BASE + (9 << 16) + (0x10 << 5) + 0x18
    LI      r2, 0x00008001
    HW_ST/VQ r2, 0(r1)                   ; BAR0 = 0x8000 (I/O)
    LI      r2, 0x04100000
    HW_ST/VQ r2, (0x04 << 5)(r1)         ; BAR1 = 0x04100000 (Mem)
    LI      r1, CIA_CFG_BASE + (9 << 16) + (0x3C << 5) + 0x18
    LI      r2, 0x0000010C
    HW_ST/VQ r2, 0(r1)                   ; INT_PIN=1, INT_LINE=12

    ; Initialize COM1 (0x3F8) via CIA Sparse I/O
    LI      r1, CIA_SPARSE_IO_BASE + (COM1_PORT << 5)
    LI      r2, 0x80
    HW_ST/VQ r2, (UART_LCR << 5)(r1)
    LI      r2, 0x01
    HW_ST/VQ r2, (UART_DLL << 5)(r1)
    HW_ST/VQ r31, (UART_DLM << 5)(r1)
    LI      r2, 0x03
    HW_ST/VQ r2, (UART_LCR << 5)(r1)
    LI      r2, 0x08
    HW_ST/VQ r2, (UART_MCR << 5)(r1)

    ; Initialize 8259A Master & Slave PICs (sparse I/O lane 0 for 0x20/0xA0, lane 1 << 8 for 0x21/0xA1)
    LI      r1, CIA_SPARSE_IO_BASE + (0x20 << 5)
    LI      r2, 0x11
    HW_ST/VQ r2, 0(r1)
    LI      r2, (0x08 << 8)
    HW_ST/VQ r2, (1 << 5)(r1)
    LI      r2, (0x04 << 8)
    HW_ST/VQ r2, (1 << 5)(r1)
    LI      r2, (0x01 << 8)
    HW_ST/VQ r2, (1 << 5)(r1)
    LI      r2, (0xFB << 8)
    HW_ST/VQ r2, (1 << 5)(r1)

    LI      r1, CIA_SPARSE_IO_BASE + (0xA0 << 5)
    LI      r2, 0x11
    HW_ST/VQ r2, 0(r1)
    LI      r2, (0x70 << 8)
    HW_ST/VQ r2, (1 << 5)(r1)
    LI      r2, (0x02 << 8)
    HW_ST/VQ r2, (1 << 5)(r1)
    LI      r2, (0x01 << 8)
    HW_ST/VQ r2, (1 << 5)(r1)
    LI      r2, (0xFF << 8)
    HW_ST/VQ r2, (1 << 5)(r1)

    ; Enable RTC 1024 Hz periodic IRQ (reg 0x0B = 0x46: PIE|DM|24h)
    ; Port 0x70 is lane 0; port 0x71 is lane 1 (<< 8).
    LI      r1, CIA_SPARSE_IO_BASE + (0x70 << 5)
    LI      r2, 0x0B
    HW_ST/VQ r2, 0(r1)
    LI      r2, (0x46 << 8)
    HW_ST/VQ r2, (1 << 5)(r1)

    ; Unmask GRU_INT_MASK: bit 31 (ISA/PCEB) | bit 12 (ISP1020)
    LI      r1, GRU_INT_BASE
    LI      r2, 0x80001000
    HW_ST/VQ r2, GRU_INT_MASK(r1)

    ; Zero HWRPB area (0x80000 .. 0x81FFF)
    LI      r1, HWRPB_PA
    LI      r2, 0x2000
1:  HW_ST/VQ r31, 0(r1)
    ADDQ    r1, 8, r1
    SUBQ    r2, 8, r2
    BNE     r2, 1b

    ; Populate HWRPB at 0x80000 (ST_DEC_KN20AA = 15, PCS_PROC_EV5 = 5)
    LI      r10, HWRPB_PA
    HW_ST/VQ r10, HWRPB_PHYS(r10)       ; phys_addr
    LI      r2, 0x0000004250525748      ; "HWRPB\0\0\0"
    HW_ST/VQ r2, HWRPB_IDENT(r10)
    LI      r2, 7
    HW_ST/VQ r2, HWRPB_REVISION(r10)    ; revision = 7
    LI      r2, 0x1000
    HW_ST/VQ r2, HWRPB_SIZE(r10)        ; size = 4096
    HW_ST/VQ r31, HWRPB_CPUID(r10)      ; cpuid = 0
    LI      r2, 0x2000
    HW_ST/VQ r2, HWRPB_PAGESIZE(r10)    ; pagesize = 8192
    LI      r2, 40
    HW_ST/VQ r2, HWRPB_PA_BITS(r10)     ; pa_bits = 40
    LI      r2, 127
    HW_ST/VQ r2, HWRPB_MAX_ASN(r10)     ; max_asn = 127
    LI      r2, 15
    HW_ST/VQ r2, HWRPB_SYSTYPE(r10)     ; sys_type = 15 (ST_DEC_KN20AA)
    LI      r2, 0x00000005
    HW_ST/VQ r2, HWRPB_SYSVAR(r10)      ; sys_variation
    LI      r2, 0x00000005
    HW_ST/VQ r2, HWRPB_SYSREV(r10)      ; sys_revision
    LI      r2, 1024 * 4096
    HW_ST/VQ r2, HWRPB_INTR_FREQ(r10)   ; intr_freq
    ; Look up alcor_model_tab[cpu_model] (64 bytes/entry) -> r12
    SLL     r15, 6, r12
    LI      r1, alcor_model_tab
    ADDQ    r12, r1, r12
    HW_LD/VQ r2, 0x00(r12)              ; cycle_freq
    HW_ST/VQ r2, HWRPB_CYCLE_FREQ(r10)  ; cycle_freq
    LI      r2, 0x0000000200000000
    HW_ST/VQ r2, HWRPB_VPTB(r10)        ; vptb
    LI      r2, 1
    HW_ST/VQ r2, HWRPB_NUM_CPU(r10)     ; nr_processors = 1
    LI      r2, 640
    HW_ST/VQ r2, HWRPB_CPU_SZ(r10)      ; processor_size
    LI      r2, 0x0180
    HW_ST/VQ r2, HWRPB_CPU_OFF(r10)     ; processor_offset -> 0x80180
    LI      r2, 1
    HW_ST/VQ r2, HWRPB_N_CTB(r10)       ; num_ctb = 1
    LI      r2, 320
    HW_ST/VQ r2, HWRPB_CTB_SZ(r10)      ; ctb_size
    LI      r2, 0x0400
    HW_ST/VQ r2, HWRPB_CTB_OFF(r10)     ; ctb_offset -> 0x80400
    LI      r2, 0x0580
    HW_ST/VQ r2, HWRPB_CRB_OFF(r10)     ; crb_offset -> 0x80580
    LI      r2, 0x0700
    HW_ST/VQ r2, HWRPB_MDT_OFF(r10)     ; mddt_offset -> 0x80700
    LI      r2, HWRPB_PA + 0x0A00
    HW_ST/VQ r2, HWRPB_CONFIG_OFF(r10)
    LI      r2, 0x0900
    HW_ST/VQ r2, HWRPB_DSRDB_OFF(r10)   ; dsrdb_offset -> 0x80900

    ; PCS at +0x180: cpu_type = 5 (EV5)
    LDA     r11, 0x180(r10)
    LI      r2, 0x1EC
    HW_ST/VQ r2, 0x080(r11)             ; flags
    LI      r2, 0x4000
    HW_ST/VQ r2, 0x088(r11)             ; pal_mem_size
    LI      r2, 0x1000
    HW_ST/VQ r2, 0x090(r11)             ; pal_scratch_size
    LI      r2, 0x10000
    HW_ST/VQ r2, 0x098(r11)             ; pal_mem_pa
    LI      r2, 0x11000
    HW_ST/VQ r2, 0x0A0(r11)             ; pal_scratch_pa
    LI      r2, 0x0001000100010702
    HW_ST/VQ r2, 0x0A8(r11)             ; pal_revision (Console/VMS 7.2-1)
    HW_LD/VQ r2, 0x08(r12)              ; cpu_type (5=EV5, 7=EV56)
    HW_ST/VQ r2, 0x0B0(r11)             ; cpu_type
    LI      r2, 0x0001000100010702
    HW_ST/VQ r2, 0x1D0(r11)             ; palcode_avail[0] (Console 7.2-1)
    HW_ST/VQ r2, 0x1D8(r11)             ; palcode_avail[1] (OpenVMS 7.2-1)
    LI      r2, 0x0001000200020702
    HW_ST/VQ r2, 0x1E0(r11)             ; palcode_avail[2] (OSF/1 7.2-2)

    ; CTB at +0x400: Format 4 serial (default) or graphics ([AARM3] Ch. 26 Sec. 26.1.3)
    LDA     r11, 0x400(r10)
    LI      r2, 4
    HW_ST/VQ r2, 0x00(r11)              ; ctb_type = 4 (CTB_TYPE4)
    LI      r2, 288
    HW_ST/VQ r2, 0x18(r11)              ; ctb_len = 288 (320 - 32)
    LI      r2, 21
    HW_ST/VQ r2, 0x20(r11)              ; ctb_ipl = 21
    BNE     r14, 20f
    ; Serial console (CTB_PRINTERPORT = 2, COM1 IRQ 4 -> SCB 0x840)
    LI      r2, 0x840
    HW_ST/VQ r2, 0x28(r11)              ; ctb_tintr_vec
    HW_ST/VQ r2, 0x30(r11)              ; ctb_rintr_vec
    LI      r2, 2
    HW_ST/VQ r2, 0x38(r11)              ; ctb_term_type = 2 (CTB_PRINTERPORT)
    BR      r31, 21f
20: ; Graphics console (CTB_GRAPHICS = 3, PCI0 slot 8 PBXGA + ISA KBD IRQ 1 -> 0x810)
    LI      r2, 0x810
    HW_ST/VQ r2, 0x28(r11)              ; ctb_tintr_vec
    HW_ST/VQ r2, 0x30(r11)              ; ctb_rintr_vec
    LI      r2, 3
    HW_ST/VQ r2, 0x38(r11)              ; ctb_term_type = 3 (CTB_GRAPHICS)
    LI      r2, 2
    HW_ST/VQ r2, 0x40(r11)              ; ctb_keybd_type = 2 (PCXAL US PS/2)
    LI      r2, 8
    HW_ST/VQ r2, 0x78(r11)              ; ctb_font_width = 8
    LI      r2, 16
    HW_ST/VQ r2, 0x80(r11)              ; ctb_font_height = 16
    LI      r2, 640
    HW_ST/VQ r2, 0x88(r11)              ; ctb_mon_width = 640
    LI      r2, 480
    HW_ST/VQ r2, 0x90(r11)              ; ctb_mon_height = 480
    LI      r2, 75
    HW_ST/VQ r2, 0x98(r11)              ; ctb_dpi = 75
    LI      r2, 8
    HW_ST/VQ r2, 0xA0(r11)              ; ctb_planes = 8
    LI      r2, 64
    HW_ST/VQ r2, 0xA8(r11)              ; ctb_cur_width = 64
    HW_ST/VQ r2, 0xB0(r11)              ; ctb_cur_height = 64
    LI      r2, 1
    HW_ST/VQ r2, 0xB8(r11)              ; ctb_head_cnt = 1
    LI      r2, 0x00030008              ; ctb_turboslot: type=3(PCI), bus=0, slot=8
    HW_ST/VQ r2, 0xF0(r11)
21:

    ; CRB at +0x580 using Procedure Descriptors in firmware map[0]
    LDA     r11, 0x580(r10)
    LI      r2, 0x10000000
    LI      r1, alcor_crb_dispatch_pd
    HW_ST/VQ r1, 0x08(r11)              ; dispatch_pa
    ADDQ    r1, r2, r4
    HW_ST/VQ r4, 0x00(r11)              ; dispatch_va
    HW_ST/VQ r31, 0x00(r1)              ; dispatch_pd[0] = 0
    LI      r4, alcor_crb_dispatch
    ADDQ    r4, r2, r4
    HW_ST/VQ r4, 0x08(r1)               ; dispatch_pd[1] = code VA

    LI      r1, alcor_crb_fixup_pd
    HW_ST/VQ r1, 0x18(r11)              ; fixup_pa
    ADDQ    r1, r2, r4
    HW_ST/VQ r4, 0x10(r11)              ; fixup_va
    HW_ST/VQ r31, 0x00(r1)              ; fixup_pd[0] = 0
    LI      r4, alcor_crb_fixup
    ADDQ    r4, r2, r4
    HW_ST/VQ r4, 0x08(r1)               ; fixup_pd[1] = code VA

    LI      r1, 1
    HW_ST/VQ r1, 0x20(r11)              ; map_entries = 1
    LI      r1, 32
    HW_ST/VQ r1, 0x28(r11)              ; map_pages = 32
    LI      r2, 0x10010000
    HW_ST/VQ r2, 0x30(r11)              ; map[0].va
    LI      r1, 0x10000
    HW_ST/VQ r1, 0x38(r11)              ; map[0].pa
    LI      r1, 32
    HW_ST/VQ r1, 0x40(r11)              ; map[0].count = 32

    ; MEMDSC at +0x700: 3 clusters
    HW_MFPR r6, PT_MEMSIZE
    SRL     r6, 13, r6                  ; total_pages
    LDA     r11, 0x700(r10)
    LI      r1, 3
    HW_ST/VQ r1, 0x010(r11)             ; numclusters = 3
    HW_ST/VQ r31, 0x018(r11)            ; c0 start_pfn = 0
    LI      r1, 0x80
    HW_ST/VQ r1, 0x020(r11)             ; c0 numpages = 128
    LI      r2, 1
    HW_ST/VQ r2, 0x048(r11)             ; c0 usage = 1
    HW_ST/VQ r1, 0x050(r11)             ; c1 start_pfn = 0x80
    SUBQ    r6, 0xC0, r1                ; total_pages - 0xC0
    HW_ST/VQ r1, 0x058(r11)             ; c1 numpages
    HW_ST/VQ r1, 0x060(r11)             ; c1 tested_pages
    LI      r2, 0x10050000
    HW_ST/VQ r2, 0x068(r11)             ; c1 bitmap_va
    LI      r2, BITMAP_PA
    HW_ST/VQ r2, 0x070(r11)             ; c1 bitmap_pa = 0x90000
    HW_ST/VQ r31, 0x080(r11)            ; c1 usage = 0
    SUBQ    r6, 0x40, r1
    HW_ST/VQ r1, 0x088(r11)             ; c2 start_pfn
    LI      r1, 0x40
    HW_ST/VQ r1, 0x090(r11)             ; c2 numpages = 64
    LI      r1, 1
    HW_ST/VQ r1, 0x0B8(r11)             ; c2 usage = 1

    ; Fill Cluster 1 bitmap ((total_pages - 0xC0) >> 6 qwords) at 0x90000 with -1 and compute csum
    LI      r1, -1
    SUBQ    r6, 0xC0, r3
    SRL     r3, 6, r3
    MOV     0, r4
5:  HW_ST/VQ r1, 0(r2)
    ADDQ    r4, r1, r4
    ADDQ    r2, 8, r2
    SUBQ    r3, 1, r3
    BNE     r3, 5b
    HW_ST/VQ r4, 0x078(r11)             ; c1 bitmap_csum

    ; Compute 23-qword MEMDSC checksum (+0x008..+0x0B8 -> +0x000)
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
    HW_ST/VQ r31, 0x000(r11)            ; smm = 0
    LI      r1, 0x18
    HW_ST/VQ r1, 0x008(r11)             ; lurt_off
    LI      r1, 0x28
    HW_ST/VQ r1, 0x010(r11)             ; sysname_off
    LI      r1, 22
    HW_ST/VQ r1, 0x028(r11)             ; sysname_len = 22
    ADDQ    r12, 0x10, r1               ; &alcor_model_tab[cpu_model].sysname
    ADDQ    r11, 0x030, r2
    LI      r3, 3
52: HW_LD/VQ r4, 0(r1)
    HW_ST/VQ r4, 0(r2)
    ADDQ    r1, 8, r1
    ADDQ    r2, 8, r2
    SUBQ    r3, 1, r3
    BNE     r3, 52b

    ; EISA ECU Slot 0 directory entry at +0xA00 (0x80A00):
    ; 12-byte CONF_HDR_WIDTH entry: manuf_id[8]="DEC5301\0", sbb_offset=0x100 -> 0x80B00
    LDA     r11, 0xA00(r10)
    LI      r1, 0x0031303335434544      ; "DEC5301\0"
    HW_ST/VQ r1, 0x000(r11)
    LI      r1, HWRPB_PA + 0x0B00       ; sbb_offset = PA 0x80B00 (eisa_config_base is 0 on kn20aa)
    HW_ST/V r1, 0x008(r11)
    ; Copy 96-byte (12 qword) zero-RLE compressed Slot 0 ECU stream to 0x80B00
    LI      r1, alcor_ecu_slot0_data
    LDA     r2, 0x100(r11)
    LI      r3, 12
521: HW_LD/VQ r4, 0(r1)
    HW_ST/VQ r4, 0(r2)
    ADDQ    r1, 8, r1
    ADDQ    r2, 8, r2
    SUBQ    r3, 1, r3
    BNE     r3, 521b

    ; Compute HWRPB checksum over qwords 0..35 (0x000..0x118 -> HWRPB_CHKSUM 0x120)
    MOV     r10, r1
    LI      r2, 36
    MOV     0, r3
53: HW_LD/VQ r4, 0(r1)
    ADDQ    r3, r4, r3
    ADDQ    r1, 8, r1
    SUBQ    r2, 1, r2
    BNE     r2, 53b
    HW_ST/VQ r3, HWRPB_CHKSUM(r10)

    ; Build 3-level console page tables (L1=0x84000, L2=0x86000, L3_HWRPB=0x88000, L3_BOOT=0x8A000)
    LI      r1, L1PT_PA
    LI      r2, 4096
10: HW_ST/VQ r31, 0(r1)
    ADDQ    r1, 8, r1
    SUBQ    r2, 1, r2
    BNE     r2, 10b

    LI      r4, 0x1111                  ; PTE = KRE|KWE|ASM|V
    LI      r1, L1PT_PA
    LI      r2, (L2PT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)                  ; L1[0] -> L2PT
    LI      r2, (L1PT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 8(r1)                  ; L1[1] -> L1PT

    LI      r1, L2PT_PA + 256
    LI      r2, (L3_HWRPB_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)                  ; L2[32] -> L3_HWRPB
    LI      r1, L2PT_PA + 512
    LI      r2, (L3_BOOT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)                  ; L2[64] -> L3_BOOT
    LI      r1, L2PT_PA + 1024
    LI      r2, (L2PT_PA >> 13)
    SLL     r2, 32, r2
    BIS     r2, r4, r2
    HW_ST/VQ r2, 0(r1)                  ; L2[128] -> L2PT

    ; L3_HWRPB (0x88000): [0]=HWRPB(0x80000), [8..39]=FW(0x10000..0x4E000), [40..47]=bitmap(0x90000)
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

    ; L3_BOOT (0x8A000): 128 pages starting at PA 0x100000 (PFN 0x80)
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

    ; Record PTBR in PT_VMS_PTBR & PT_PTBR, set VPTB = 0x200000000, flush TLBs
    LI      r1, L1PT_PA
    HW_MTPR r1, PT_VMS_PTBR
    SRL     r1, 13, r2
    HW_MTPR r2, PT_PTBR
    LI      r2, 0x0000000200000000
    HW_MTPR r2, EV5_IVPTBR
    HW_MTPR r2, EV5_MVPTBR
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA

    ; Enter alcor_srm_main in Kernel mode with Console PALcode active
    LI      r1, 0xFFFFFC0000000000
    LI      r2, alcor_srm_main
    BIS     r1, r2, r2
    HW_MTPR r2, EV5_EXC_ADDR
    LI      r30, 0xFFFFFC000007FF00
    HW_REI

    .align  3
alcor_model_tab:
    ; Entry 0: 600_5_333 (64 bytes: cycle_freq, cpu_type, 24-byte sysname, 24-byte pad)
    .quad   333333333, 5
    .ascii  "AlphaStation 600 5/333"
    .byte   0, 0
    .quad   0, 0, 0
    ; Entry 1: 600_5_266
    .quad   266666667, 5
    .ascii  "AlphaStation 600 5/266"
    .byte   0, 0
    .quad   0, 0, 0
    ; Entry 2: 500_5_333
    .quad   333333333, 5
    .ascii  "AlphaStation 500 5/333"
    .byte   0, 0
    .quad   0, 0, 0
    ; Entry 3: 500_5_400
    .quad   400000000, 7
    .ascii  "AlphaStation 500 5/400"
    .byte   0, 0
    .quad   0, 0, 0
    ; Entry 4: 500_5_500
    .quad   500000000, 7
    .ascii  "AlphaStation 500 5/500"
    .byte   0, 0
    .quad   0, 0, 0
    .align  3

alcor_ecu_slot0_data:
    .byte   0x00, 0x14, 0x01, 0x01, 0x00, 0x03, 0x03, 0x15
    .byte   0x10, 0xA3, 0x53, 0x01, 0x10, 0xA3, 0x53, 0x01
    .byte   0x01, 0x00, 0x01, 0x01, 0x00, 0x1B, 0x01, 0x53
    .byte   0x59, 0x53, 0x4D, 0x45, 0x4D, 0x00, 0xFF, 0x00
    .byte   0x18, 0x10, 0xA3, 0x53, 0x01, 0x01, 0x00, 0x01
    .byte   0x01, 0x00, 0x1B, 0x15, 0x41, 0x43, 0x45, 0x43
    .byte   0x4F, 0x4D, 0x2C, 0x31, 0x00, 0x87, 0x04, 0x00
    .byte   0x15, 0x07, 0xF8, 0x03, 0x00, 0x75, 0x10, 0xA3
    .byte   0x53, 0x01, 0x01, 0x00, 0x01, 0x01, 0x00, 0x1B
    .byte   0x15, 0x41, 0x43, 0x45, 0x43, 0x4F, 0x4D, 0x2C
    .byte   0x32, 0x00, 0x87, 0x03, 0x00, 0x15, 0x07, 0xF8
    .byte   0x02, 0x00, 0x75, 0x00, 0x00, 0x00, 0x00, 0x00
    .align  3
