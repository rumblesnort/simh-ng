; pal_board_alcor.inc: Alcor (AlphaStation 500/600, KN20AA) OSF/1 I/O Interrupt Dispatch
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

; Entered from pal_osf1.S osf_intr_handler with:
;   r12 = highest pending hardware IPL (20, 21, or 23)
; Must set:
;   r16 = OSF_INT_IO
;   r17 = SCB vector (0x800 + (isa_irq << 4) or 0x900 + (gru_bit << 4))
;   r13 = OSF/1 target IPL (r12 - 17)
; and branch to osf_intr_deliver (or osf_rti_handler if spurious).

pal_board_osf_io_intr:
    ; Read GRU_INT_REQ (0x87_8000_0000) & GRU_INT_MASK (0x87_8000_0040)
    LI      r10, 0x0000008780000000
    HW_LD/V r8, 0x0000(r10)
    HW_LD/V r9, 0x0040(r10)
    ZAPNOT  r8, 0x0F, r8
    ZAPNOT  r9, 0x0F, r9
    AND     r8, r9, r8
    BEQ     r8, osf_rti_handler
    ; Find lowest pending GRU IRQ bit (0..31) in r10
    MOV     0, r10
15: BLBS    r8, 16f
    SRL     r8, 1, r8
    ADDQ    r10, 1, r10
    BNE     r8, 15b
    BR      r31, osf_rti_handler
16:
    CMPEQ   r10, 31, r9                 ; Bit 31 = KN20AA_PCEB_IRQ (EISA/ISA PIC cascade)
    BNE     r9, 17f
    ; Alcor PCI IRQ bit (0..30) -> SCB vector 0x900 + (bit << 4)
    SLL     r10, 4, r11
    LDA     r17, 0x900(r11)
    BR      r31, 19f
17: ; EISA/ISA PIC IACK cycle via CIA PCI_IACK (0x87_2000_0000) -> 0x800 + (irq << 4)
    LI      r9, 0x0000008720000000
    HW_LD/V r8, 0(r9)
    AND     r8, 0xFF, r8
    AND     r8, 7, r11
    AND     r8, 0xF8, r9
    CMPEQ   r9, 0x70, r9                ; Slave PIC base 0x70..0x77 -> IRQ 8..15
    SLL     r9, 3, r9
    ADDQ    r11, r9, r11
    SLL     r11, 4, r11
    LDA     r17, 0x800(r11)
19:
    MOV     OSF_INT_IO, r16
    SUBQ    r12, 17, r13                ; Map HW IPL 20..23 -> OSF/1 IPL 3..6
    BR      r31, osf_intr_deliver

; OpenVMS Hardware I/O Interrupt Dispatch (Alcor KN20AA GRU)
; Entered from pal_vms.S vms_intr_handler with r9 = highest pending hardware IPL.
pal_board_vms_io_intr:
    LI      r10, 0x0000008780000000     ; GRU_INT_BASE
    HW_LD/V r8, 0x0000(r10)             ; GRU_INT_REQ
    HW_LD/V r11, 0x0040(r10)            ; GRU_INT_MASK
    ZAPNOT  r8, 0x0F, r8
    ZAPNOT  r11, 0x0F, r11
    AND     r8, r11, r8
    BEQ     r8, 29f
    MOV     0, r10
25: BLBS    r8, 26f
    SRL     r8, 1, r8
    ADDQ    r10, 1, r10
    BNE     r8, 25b
29: HW_REI
26:
    CMPEQ   r10, 31, r11                ; Bit 31 = KN20AA_PCEB_IRQ (EISA/ISA PIC cascade)
    BNE     r11, 27f
    ; Alcor PCI IRQ bit (0..30) -> SCB vector 0x900 + (bit << 4)
    SLL     r10, 4, r11
    LDA     r8, 0x900(r11)
    BR      r31, vms_post_scb_kernel
27: ; EISA/ISA PIC IACK cycle via CIA PCI_IACK (0x87_2000_0000) -> 0x800 + (irq << 4)
    LI      r11, 0x0000008720000000
    HW_LD/V r8, 0(r11)
    AND     r8, 0xFF, r8
    AND     r8, 7, r12
    AND     r8, 0xF8, r11
    CMPEQ   r11, 0x70, r11              ; Slave PIC base 0x70..0x77 -> IRQ 8..15
    SLL     r11, 3, r11
    ADDQ    r12, r11, r12
    SLL     r12, 4, r12
    LDA     r8, 0x800(r12)
    BR      r31, vms_post_scb_kernel

; OpenVMS Interval Clock Ack (Alcor KN20AA / CIA Sparse I/O MC146818 RTC Reg C)
pal_board_vms_clock_ack:
    LI      r10, 0x0000008580000000 + (0x70 << 5)
    LI      r11, 0x0C                   ; Port 0x70 (addr & 3 == 0) uses byte lane 0
    HW_ST/VQ r11, 0(r10)                ; ISA port 0x70 <- 0x0C (Reg C)
    HW_LD/VQ r11, (1 << 5)(r10)         ; ISA port 0x71 read clears PF/IRQF & int_req[2]
    MB
    LDA     r8, SCB_CLOCK(r31)
    BR      r31, vms_post_scb_kernel
