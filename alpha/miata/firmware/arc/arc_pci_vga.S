; arc_pci_vga.S: Miata PCI0/PCI1 Bridge, Device BARs & VGA Text Init
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

; arc_pci_vga_init:
;   Configures DEC 21152 P2P bridge (PCI0 slot 20), QLogic ISP1020 (PCI1 slot 8),
;   and S3/TGA VGA (PCI1 slot 12) via Pyxis BWX Config Space (0x8A_0000_0000).
;   Clobbers: $0..$5, $8..$11
arc_pci_vga_init:
        LDA     $30, -16($30)
        STQ     $26, 0($30)

        ; Pyxis BWX Type 0 Config base = 0xFFFFFC8A_0000_0000 (or KSEG 43-bit)
        ; In 32-bit KSEG0 we can't address 0x8A_0000_0000 directly without 43-bit KSEG,
        ; so we use 43-bit KSEG: 0xFFFFFC8A_0000_0000 for I/O!
        ; Note: 43-bit KSEG is always enabled in EV5 Kernel mode.
        LDA     $8, -4($31)
        SLL     $8, 40, $8              ; 0xFFFFFC00_0000_0000
        LDA     $9, 0x8A($31)
        SLL     $9, 32, $9
        BIS     $8, $9, $8              ; $8 = 0xFFFFFC8A_0000_0000 (PCI0 Cfg)

        ; PCI0 Slot 20 (DEC 21152 P2P Bridge): devfn = 20 << 11 = 0xA000
        LDA     $9, (0xA000 - 0x10000)($31)
        ZAPNOT  $9, 0x03, $9
        ADDQ    $8, $9, $9
        LDA     $10, 0x07($31)          ; Command: IO | MEM | Master
        STW     $10, 0x04($9)
        ; Bus numbers: Primary=0, Secondary=1, Subordinate=1 -> 0x00010100
        LDA     $10, 0x0101($31)
        SLL     $10, 8, $10
        STL     $10, 0x18($9)
        ; IO Base/Limit: 0x80..0x9F -> 0x9080
        LDA     $10, (0x9080 - 0x10000)($31)
        STW     $10, 0x1C($9)
        ; Mem Base/Limit: 0x0400..0x07FF -> 0x07F00400
        LDA     $10, 0x07F0($31)
        SLL     $10, 16, $10
        LDA     $11, 0x0400($31)
        BIS     $10, $11, $10
        STL     $10, 0x20($9)
        ; Bridge Control: VGA Enable (bit 3) = 0x0008
        LDA     $10, 0x08($31)
        STW     $10, 0x3E($9)

        ; PCI0 Slot 3 (DEC 21143 Tulip Ethernet): dev = 3 << 11 = 0x1800
        LDA     $9, 0x1800($31)
        ADDQ    $8, $9, $9
        LDA     $10, (0x8801 - 0x10000)($31) ; BAR0 I/O = 0x8800
        ZAPNOT  $10, 0x03, $10
        STL     $10, 0x10($9)
        LDA     $10, 0x0420($31)        ; BAR1 Mem = 0x04200000
        SLL     $10, 16, $10
        STL     $10, 0x14($9)
        LDA     $10, 0x07($31)          ; Command: IO | MEM | Master
        STW     $10, 0x04($9)
        LDA     $10, 8($31)             ; Interrupt Line = 8 (EB164 PLD bit 7)
        STB     $10, 0x3C($9)

        ; PCI0 Slot 6 (QLogic ISP1020): dev = 6 << 11 = 0x3000
        LDA     $9, 0x3000($31)
        ADDQ    $8, $9, $9
        LDA     $10, (0x8401 - 0x10000)($31) ; BAR0 I/O = 0x8400
        ZAPNOT  $10, 0x03, $10
        STL     $10, 0x10($9)
        LDA     $10, 0x0410($31)        ; BAR1 Mem = 0x04100000
        SLL     $10, 16, $10
        STL     $10, 0x14($9)
        LDA     $10, 0x07($31)          ; Command: IO | MEM | Master
        STW     $10, 0x04($9)
        LDA     $10, 16($31)            ; Interrupt Line = 16 (EB164 PLD bit 0)
        STB     $10, 0x3C($9)

        ; PCI0 Slot 7 (VGA / S3 Trio64V+ / 21030 TGA): dev = 7 << 11 = 0x3800
        ; 32 MB-aligned (0x06000000) to fit within CIA sparse PCI memory (< 0x08000000).
        LDA     $9, 0x3800($31)
        ADDQ    $8, $9, $9
        LDA     $10, 0x0600($31)        ; BAR0 Mem = 0x06000000
        SLL     $10, 16, $10
        STL     $10, 0x10($9)
        LDA     $10, 0x03($31)          ; Command: IO | MEM
        STW     $10, 0x04($9)
        LDA     $10, 17($31)            ; Interrupt Line = 17 (EB164 PLD bit 1)
        STB     $10, 0x3C($9)
        MB

        LDQ     $26, 0($30)
        LDA     $30, 16($30)
        RET     $31, ($26), 1
