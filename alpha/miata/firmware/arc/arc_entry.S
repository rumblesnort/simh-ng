; arc_entry.S: Miata SROM-to-NT-PALcode & KSEG0 Entry Initialization
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

arc_srom_entry:
        ; Save SROM handoff registers to ARC_VARS_PA (0x054000) using physical HW_ST
        LDA     $8, 5($31)
        SLL     $8, 16, $8              ; 0x050000
        LDA     $9, 0x4000($31)
        ADDQ    $8, $9, $8              ; 0x054000 (ARC_VARS_PA)
        HW_ST/PHYS/QUAD $17, VARS_MEMSIZE($8)   ; memsize
        HW_ST/PHYS/QUAD $18, VARS_CYCLE_PS($8)  ; cycle_ps
        HW_ST/PHYS/QUAD $21, VARS_CPU_MODEL($8) ; cpu_model

        ; Activate EV5 Windows NT PALcode at PA 0x008000
        LDA     $8, 0x4000($31)
        ADDQ    $8, $8, $8              ; 0x008000
        HW_MTPR $8, EV5_PAL_BASE

        ; ICSR = SDE (bit 30) | SPE (bits 29:28 = 3) | HWE (bit 27) | FPE (bit 26) | BSE (bit 17)
        ; = 0x7C020000
        LDA     $8, 0x7C02($31)
        SLL     $8, 16, $8
        HW_MTPR $8, EV5_ICSR

        ; MCSR = SPE (bits 2:1 = 3) -> 0x06 (sets pal_type = PAL_NT + 43-bit KSEG)
        LDA     $8, 0x06($31)
        HW_MTPR $8, EV5_MCSR

        ; IVPTBR = MVPTBR = 0xFFFFFFFFC0000000
        LDA     $8, -1($31)
        SLL     $8, 30, $8
        HW_MTPR $8, EV5_IVPTBR
        HW_MTPR $8, EV5_MVPTBR

        HW_MTPR $31, EV5_ICM            ; Kernel mode
        HW_MTPR $31, EV5_DTB_CM
        LDA     $8, 31($31)
        HW_MTPR $8, EV5_IPL             ; IPL = 31 (polled ARC firmware)
        HW_MTPR $31, EV5_ITB_IA
        HW_MTPR $31, EV5_DTB_IA
        LDA     $8, 1($31)
        SLL     $8, 32, $8
        HW_MTPR $8, EV5_CC_CTL

        ; Initialize PT_NT_PCR = 0xFFFFFFFF80004000 and PT_NT_KSP = 0xFFFFFFFF8005F000
        LDA     $8, -1($31)
        SLL     $8, 31, $8
        LDA     $8, 0x4000($8)
        HW_MTPR $8, PT_NT_PCR
        LDA     $8, -1($31)
        SLL     $8, 31, $8
        LDA     $9, 5($31)
        SLL     $9, 16, $9
        BIS     $8, $9, $8
        LDA     $9, 0x7800($31)
        ADDQ    $8, $9, $8
        ADDQ    $8, $9, $8
        HW_MTPR $8, PT_NT_KSP

        ; Jump to arc_kseg0_main in KSEG0 (0xFFFFFFFF80000000 | PA)
        BSR     $8, 1f
1:      LDA     $8, (arc_kseg0_main - 1b)($8)
        LDA     $9, -1($31)
        SLL     $9, 31, $9              ; 0xFFFFFFFF80000000
        BIS     $8, $9, $8
        HW_MTPR $8, EV5_EXC_ADDR
        HW_REI

arc_kseg0_main:
        BSR     $27, 99f
99:     LDQ     $30, (arc_init_stack - 99b)($27)

        ; Initialize Pyxis Window 1 (43-bit KSEG 0xFFFFFC87_6000_0000)
        LDA     $10, -4($31)
        SLL     $10, 40, $10            ; 0xFFFFFC00_0000_0000
        LDA     $11, 0x87($31)
        SLL     $11, 32, $11
        BIS     $10, $11, $10
        LDA     $11, 0x60($31)
        SLL     $11, 24, $11
        BIS     $10, $11, $10           ; $10 = 0xFFFFFC87_6000_0000
        LDA     $11, 0x4000($31)
        SLL     $11, 16, $11
        BIS     $11, 1, $11             ; W1_BASE = 0x40000001
        STQ     $11, 0x500($10)
        LDA     $11, 0x3FF0($31)
        SLL     $11, 16, $11            ; W1_MASK = 0x3FF00000
        STQ     $11, 0x540($10)
        STQ     $31, 0x580($10)         ; T1_BASE = 0
        MB

        ; Unmask ISA PIC (bit 7) and PCI IRQs (bits 8..31) in PYXIS_INT_MASK (0xFFFFFC87_A000_0040)
        LDA     $10, -4($31)
        SLL     $10, 40, $10
        LDA     $11, 0x87($31)
        SLL     $11, 32, $11
        BIS     $10, $11, $10
        LDA     $11, 0xA0($31)
        SLL     $11, 24, $11
        BIS     $10, $11, $10           ; $10 = 0xFFFFFC87_A000_0000
        LDA     $11, -0x80($31)         ; 0xFFFFFFFFFFFFFF80
        ZAPNOT  $11, 0x0F, $11          ; 0x00000000FFFFFF80
        STQ     $11, 0x40($10)          ; PYXIS_INT_MASK
        MB

        ; Initialize COM1 (0xFFFFFC89_0000_03F8)
        LDA     $10, -4($31)
        SLL     $10, 40, $10
        LDA     $11, 0x89($31)
        SLL     $11, 32, $11
        BIS     $10, $11, $10
        LDA     $10, 0x3F8($10)
        LDA     $11, 0x80($31)
        STB     $11, 3($10)             ; LCR = DLAB
        LDA     $11, 12($31)
        STB     $11, 0($10)             ; DLL = 12
        STB     $31, 1($10)             ; DLM = 0
        LDA     $11, 0x03($31)
        STB     $11, 3($10)             ; LCR = 8N1
        LDA     $11, 0x07($31)
        STB     $11, 2($10)             ; FCR = FIFO

        ; Initialize RTC Reg B = 0x06 (binary, 24-hour)
        LDA     $10, -4($31)
        SLL     $10, 40, $10
        LDA     $11, 0x89($31)
        SLL     $11, 32, $11
        BIS     $10, $11, $10
        LDA     $10, 0x70($10)
        LDA     $11, 0x0B($31)
        STB     $11, 0($10)
        LDA     $11, 0x06($31)
        STB     $11, 1($10)
        MB

        BSR     $26, arc_pci_vga_init
        BSR     $26, arc_spb_init
        BSR     $26, arc_tree_init
        BSR     $26, arc_console_init
        BR      $31, arc_menu_main

        .align  3
arc_init_stack:
        .quad   ARC_STACK_VA
