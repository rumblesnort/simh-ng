; entry_resident.S: TurboLaser EV5/EV56 Bringup, Live TLSB Probe & HWRPB (ST_DEC_21000)
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Pure EV5 base instruction set (no BWX) so all TurboLaser SKUs (EV5 5/300,
; EV5 5/350, EV56 5/440, EV56 5/625) execute identically.

    .globl  _srm_entry
    .globl  _resident_srom_entry
_srm_entry:
_resident_srom_entry:
    ; Capture SROM a5 (r21): bits 7:0 = cpu_model (0..5)
    AND     r21, 0xFF, r21
    CMPULT  r21, 6, r9
    CMOVEQ  r9, r31, r21
    MOV     r21, r15

    ; Live-probe TLSB MS7CC memory nodes 4..7 to compute total RAM dynamically
    LI      r1, TLSB_NODE_BASE + (4 << 22)
    LI      r2, 4                       ; 4 memory slots (nodes 4..7)
    MOV     0, r3                       ; r3 = accumulated RAM bytes
    LI      r4, (1 << 22)               ; 4 MB TLSB node stride
    LI      r5, 0x5000                  ; TLDEV_DTYPE_MS7CC
70: HW_LD/VQ r6, TLSB_REG_TLDEV(r1)
    ZAPNOT  r6, 0x03, r6                ; DTYPE = TLDEV<15:0>
    CMPEQ   r6, r5, r7
    BEQ     r7, 71f
    LDA     r7, TLSB_REG_TLMEMSIZE(r1)
    HW_LD/VQ r6, 0(r7)
    ADDQ    r3, r6, r3
71: ADDQ    r1, r4, r1
    SUBQ    r2, 1, r2
    BNE     r2, 70b

    ; Use live-probed MS7CC RAM size if >= 16 MB, else fall back to SROM a1 (r17)
    LI      r8, 0x1000000
    CMPULT  r3, r8, r9
    BNE     r9, 72f
    MOV     r3, r17
    BR      r31, 0f
72: CMPULT  r17, r8, r9
    BEQ     r9, 0f
    LI      r17, 0x20000000             ; Default 512 MB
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

    ; Initialize DWLPB Hose 0 HPC CSRs: compact HAE_MEM=0x00100000 (BARs < 0x08000000),
    ; Window 1 = 1GB direct DMA at PCI 0x40000000 (real W_EN = 0x2 [DWLPB-TM])
    LI      r1, DWLPB_H0_HPC_CSR
    LI      r2, 0x00100000
    HW_ST/VQ r2, 0x0180(r1)             ; PCIA_HAE_MEM (compact aperture only)
    LI      r2, 0x00001110              ; Unmask HPC0 ISP(4), DE500(8), SYM(12)
    HW_ST/VQ r2, 0x00C0(r1)             ; PCIA_IMASK
    LDA     r3, 0x0400(r1)
    HW_ST/VQ r31, 0x0000(r3)            ; W0_BASE = 0 (disabled)
    LI      r2, 0x40000002
    HW_ST/VQ r2, 0x0100(r3)             ; W1_BASE = 0x40000000 | W_EN (0x2)
    LI      r2, 0x3FF00000
    HW_ST/VQ r2, 0x0140(r3)             ; W1_MASK = 1 GB
    HW_ST/VQ r31, 0x0180(r3)            ; T1_BASE = PA 0

    ; Unmask TLSB Node 0 TLINTMASK0: Hose 0 (bit 0) | GBUS UART (bit 8)
    LI      r1, TLSB_NODE_BASE + TLSB_REG_TLINTMASK0
    LI      r2, 0x00000101
    HW_ST/VQ r2, 0(r1)

    ; Initialize GBUS ttya UART (8N1, MCR OUT2)
    LI      r1, GBUS_UART0_BASE
    LI      r2, 0x80
    HW_ST/VQ r2, GBUS_UART_LCR(r1)
    LI      r2, 0x01
    HW_ST/VQ r2, GBUS_UART_THR(r1)      ; DLL = 1
    HW_ST/VQ r31, GBUS_UART_IER(r1)     ; DLM = 0
    LI      r2, 0x03
    HW_ST/VQ r2, GBUS_UART_LCR(r1)      ; 8N1
    LI      r2, 0x08
    HW_ST/VQ r2, GBUS_UART_MCR(r1)      ; OUT2

    ; Enable GBUS MC146818 RTC 1024 Hz periodic IRQ (Reg B = 0x46: PIE|DM|24h)
    LI      r1, GBUS_CLOCK_BASE + (0x0B << 6)
    LI      r2, 0x46
    HW_ST/VQ r2, 0(r1)

    ; Zero HWRPB area (0x80000 .. 0x81FFF)
    LI      r1, HWRPB_PA
    LI      r2, 0x2000
1:  HW_ST/VQ r31, 0(r1)
    ADDQ    r1, 8, r1
    SUBQ    r2, 8, r2
    BNE     r2, 1b

    ; Populate HWRPB at 0x80000 (ST_DEC_21000 = 12) [ALPHA-SRM] [TL-TM]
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
    LI      r2, 12
    HW_ST/VQ r2, HWRPB_SYSTYPE(r10)     ; sys_type = 12 (ST_DEC_21000 / TurboLaser)
    ; Look up tl_model_tab[cpu_model] (80 bytes/entry = r15*64 + r15*16) -> r12
    SLL     r15, 6, r12
    SLL     r15, 4, r1
    ADDQ    r12, r1, r12
    LI      r1, tl_model_tab
    ADDQ    r12, r1, r12
    HW_LD/VQ r2, 0x10(r12)              ; sys_variation (1=8400, 2=8200)
    HW_ST/VQ r2, HWRPB_SYSVAR(r10)
    LI      r2, 0x00000001
    HW_ST/VQ r2, HWRPB_SYSREV(r10)      ; sys_revision
    LI      r2, 1024 * 4096
    HW_ST/VQ r2, HWRPB_INTR_FREQ(r10)   ; intr_freq
    HW_LD/VQ r2, 0x00(r12)              ; cycle_freq
    HW_ST/VQ r2, HWRPB_CYCLE_FREQ(r10)
    LI      r2, 0x0000000200000000
    HW_ST/VQ r2, HWRPB_VPTB(r10)
    LI      r2, 1
    HW_ST/VQ r2, HWRPB_NUM_CPU(r10)     ; nr_processors = 1 (Stages 1-4)
    LI      r2, 640
    HW_ST/VQ r2, HWRPB_CPU_SZ(r10)
    LI      r2, 0x0180
    HW_ST/VQ r2, HWRPB_CPU_OFF(r10)     ; processor_offset -> 0x80180
    LI      r2, 1
    HW_ST/VQ r2, HWRPB_N_CTB(r10)
    LI      r2, 320
    HW_ST/VQ r2, HWRPB_CTB_SZ(r10)
    LI      r2, 0x0400
    HW_ST/VQ r2, HWRPB_CTB_OFF(r10)     ; ctb_offset -> 0x80400
    LI      r2, 0x0580
    HW_ST/VQ r2, HWRPB_CRB_OFF(r10)     ; crb_offset -> 0x80580
    LI      r2, 0x0700
    HW_ST/VQ r2, HWRPB_MDT_OFF(r10)     ; mddt_offset -> 0x80700
    LI      r2, 0x0900
    HW_ST/VQ r2, HWRPB_DSRDB_OFF(r10)   ; dsrdb_offset -> 0x80900

    ; PCS at +0x180 (KN8AE EV5 / EV56)
    LDA     r11, 0x180(r10)
    LI      r2, 0x1EF                   ; PL|PMV|PV|CV|PP|PA|RC|BIP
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
    CMPEQ   r2, 7, r3
    MOV     5, r4
    CMOVNE  r3, r4, r2                  ; INTENTIONAL QUIRK: Report EV5 major type 5 (not EV56=7) for OpenVMS 0C05; Unix/Linux use AMASK for BWX
    HW_ST/VQ r2, 0x0B0(r11)
    LI      r2, 0x0001
    HW_ST/VQ r2, 0x0B8(r11)             ; proc_variation (IEEE/VAX FP)
    HW_LD/VQ r2, 0x08(r12)
    HW_ST/VQ r2, 0x0C0(r11)             ; proc_revision (actual EV5/EV56 rev)
    LI      r2, 0x00000000544C3834      ; deterministic proc_serial ("TL84")
    HW_ST/VQ r2, 0x0C8(r11)
    LI      r2, 0x6000
    HW_ST/VQ r2, 0x0D8(r11)             ; logout_area_pa
    LI      r2, 0x400
    HW_ST/VQ r2, 0x0E0(r11)             ; logout_area_len
    LI      r2, 0x0001000100010702
    HW_ST/VQ r2, 0x1D0(r11)             ; palcode_avail[0] (Console)
    HW_ST/VQ r2, 0x1D8(r11)             ; palcode_avail[1] (OpenVMS)
    LI      r2, 0x0001000200020702
    HW_ST/VQ r2, 0x1E0(r11)             ; palcode_avail[2] (OSF/1)

    ; CTB at +0x400: Format 4 Serial Console (GBUS ttya, SCB vector 0x800)
    LDA     r11, 0x400(r10)
    LI      r2, 4
    HW_ST/VQ r2, 0x00(r11)              ; ctb_type = 4 (CTB_TYPE4)
    LI      r2, 288
    HW_ST/VQ r2, 0x18(r11)              ; ctb_len = 288
    LI      r2, 21
    HW_ST/VQ r2, 0x20(r11)              ; ctb_ipl = 21 (IPL_IO)
    LI      r2, 0x800
    HW_ST/VQ r2, 0x28(r11)              ; ctb_tintr_vec = 0x800
    HW_ST/VQ r2, 0x30(r11)              ; ctb_rintr_vec = 0x800
    LI      r2, 2
    HW_ST/VQ r2, 0x38(r11)              ; ctb_term_type = 2 (CTB_PRINTERPORT)

    ; CRB at +0x580 using Procedure Descriptors in firmware map[0]
    LDA     r11, 0x580(r10)
    LI      r2, 0x10000000
    LI      r1, tl_crb_dispatch_pd
    HW_ST/VQ r1, 0x08(r11)              ; dispatch_pa
    ADDQ    r1, r2, r4
    HW_ST/VQ r4, 0x00(r11)              ; dispatch_va
    HW_ST/VQ r31, 0x00(r1)
    LI      r4, tl_crb_dispatch
    ADDQ    r4, r2, r4
    HW_ST/VQ r4, 0x08(r1)

    LI      r1, tl_crb_fixup_pd
    HW_ST/VQ r1, 0x18(r11)              ; fixup_pa
    ADDQ    r1, r2, r4
    HW_ST/VQ r4, 0x10(r11)              ; fixup_va
    HW_ST/VQ r31, 0x00(r1)
    LI      r4, tl_crb_fixup
    ADDQ    r4, r2, r4
    HW_ST/VQ r4, 0x08(r1)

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

    ; MEMDSC at +0x700: 3 clusters computed dynamically from live MS7CC PT_MEMSIZE
    HW_MFPR r6, PT_MEMSIZE
    SRL     r6, 13, r6                  ; total_pages
    LDA     r11, 0x700(r10)
    LI      r1, 3
    HW_ST/VQ r1, 0x010(r11)             ; numclusters = 3
    HW_ST/VQ r31, 0x018(r11)            ; c0 start_pfn = 0
    LI      r1, 0x80
    HW_ST/VQ r1, 0x020(r11)             ; c0 numpages = 128 (console low 1 MB)
    LI      r2, 1
    HW_ST/VQ r2, 0x048(r11)             ; c0 usage = 1 (console)
    HW_ST/VQ r1, 0x050(r11)             ; c1 start_pfn = 0x80
    SUBQ    r6, 0xC0, r1                ; total_pages - 0xC0
    HW_ST/VQ r1, 0x058(r11)             ; c1 numpages
    HW_ST/VQ r1, 0x060(r11)             ; c1 tested_pages
    LI      r2, 0x10050000
    HW_ST/VQ r2, 0x068(r11)             ; c1 bitmap_va
    LI      r2, BITMAP_PA
    HW_ST/VQ r2, 0x070(r11)             ; c1 bitmap_pa = 0x90000
    HW_ST/VQ r31, 0x080(r11)            ; c1 usage = 0 (OS usable)
    SUBQ    r6, 0x40, r1
    HW_ST/VQ r1, 0x088(r11)             ; c2 start_pfn
    LI      r1, 0x40
    HW_ST/VQ r1, 0x090(r11)             ; c2 numpages = 64
    LI      r1, 1
    HW_ST/VQ r1, 0x0B8(r11)             ; c2 usage = 1 (console top)

    ; Fill Cluster 1 bitmap at 0x90000 (capped at 64 KB = 8192 qwords -> 4 GB RAM)
    LI      r1, -1
    SUBQ    r6, 0xC0, r3
    SRL     r3, 6, r3
    LI      r5, 8192
    CMPULT  r5, r3, r7
    CMOVNE  r7, r5, r3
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

    ; DSRDB at +0x900: "Digital Equipment Corporation AlphaServer 8400 5/440" (52 chars)
    LDA     r11, 0x900(r10)
    HW_ST/VQ r31, 0x000(r11)            ; smm = 0
    LI      r1, 0x18
    HW_ST/VQ r1, 0x008(r11)             ; lurt_off
    LI      r1, 0x28
    HW_ST/VQ r1, 0x010(r11)             ; sysname_off
    LI      r1, 52
    HW_ST/VQ r1, 0x028(r11)             ; sysname_len = 52
    ADDQ    r12, 0x18, r1               ; &tl_model_tab[cpu_model].sysname (56B = 7 qwords)
    ADDQ    r11, 0x030, r2
    LI      r3, 7
52: HW_LD/VQ r4, 0(r1)
    HW_ST/VQ r4, 0(r2)
    ADDQ    r1, 8, r1
    ADDQ    r2, 8, r2
    SUBQ    r3, 1, r3
    BNE     r3, 52b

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

    ; L3_HWRPB: [0]=HWRPB(0x80000), [8..39]=FW(0x10000..0x4E000), [40..47]=bitmap(0x90000..0x9E000)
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

    ; Enter turbolaser_srm_main in Kernel mode with Console PALcode active
    LI      r1, 0xFFFFFC0000000000
    LI      r2, turbolaser_srm_main
    BIS     r1, r2, r2
    HW_MTPR r2, EV5_EXC_ADDR
    LI      r30, 0xFFFFFC000007FF00
    HW_REI

    .align  3
tl_model_tab:
    ; 80 bytes per entry: cycle_freq(8), cpu_type(8), sys_var(8), sysname(56)
    ; Entry 0: 8400 5/440 (default EV56 440 MHz)
    .quad   440000000, 7, 1
    .ascii  "Digital Equipment Corporation AlphaServer 8400 5/440"
    .byte   0, 0, 0, 0
    ; Entry 1: 8400 5/300 (EV5 300 MHz)
    .quad   300000000, 5, 1
    .ascii  "Digital Equipment Corporation AlphaServer 8400 5/300"
    .byte   0, 0, 0, 0
    ; Entry 2: 8400 5/350 (EV5 350 MHz)
    .quad   350000000, 5, 1
    .ascii  "Digital Equipment Corporation AlphaServer 8400 5/350"
    .byte   0, 0, 0, 0
    ; Entry 3: 8400 5/625 (EV56 625 MHz)
    .quad   625000000, 7, 1
    .ascii  "Digital Equipment Corporation AlphaServer 8400 5/625"
    .byte   0, 0, 0, 0
    ; Entry 4: 8200 5/440 (EV56 440 MHz)
    .quad   440000000, 7, 2
    .ascii  "Digital Equipment Corporation AlphaServer 8200 5/440"
    .byte   0, 0, 0, 0
    ; Entry 5: 8200 5/625 (EV56 625 MHz)
    .quad   625000000, 7, 2
    .ascii  "Digital Equipment Corporation AlphaServer 8200 5/625"
    .byte   0, 0, 0, 0
    .align  3
