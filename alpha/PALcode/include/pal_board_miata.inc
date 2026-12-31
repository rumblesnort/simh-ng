; pal_board_miata.inc: Miata (21174 Pyxis) OSF/1 I/O Interrupt Dispatch
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

; Entered from pal_osf1.S osf_intr_handler with:
;   r12 = highest pending hardware IPL (20, 21, or 23)
; Must set:
;   r16 = OSF_INT_IO
;   r17 = SCB vector (0x800 + (irq << 4) or 0x900 + ((bit - 8) << 4))
;   r13 = OSF/1 target IPL (r12 - 17)
; and branch to osf_intr_deliver (or osf_rti_handler if spurious).

pal_board_osf_io_intr:
    ; Read PYXIS_INT_REQ (0x87_A000_0000) & PYXIS_INT_MASK (0x87_A000_0040)
    LI      r10, PYXIS_INT_BASE
    HW_LD/VQ r8, PYXIS_INT_REQ(r10)
    HW_LD/VQ r9, PYXIS_INT_MASK(r10)
    AND     r8, r9, r8
    CMPEQ   r12, 20, r9
    BNE     r9, 13f
    BIC     r8, 1, r8                   ; IPL 21 serves Pyxis bits 1..63
    BR      r31, 14f
13: AND     r8, 1, r8                   ; IPL 20 serves Pyxis bit 0
14: BEQ     r8, osf_rti_handler         ; Spurious if cleared before PAL read
    ; Find lowest pending Pyxis IRQ bit (0..63) in r10
    MOV     0, r10
15: BLBS    r8, 16f
    SRL     r8, 1, r8
    ADDQ    r10, 1, r10
    BNE     r8, 15b
    BR      r31, osf_rti_handler
16:
    CMPEQ   r10, 7, r9                  ; Bit 7 = Intel 82378ZB SIO Dual 8259A PIC cascade?
    BNE     r9, 17f
    CMPULT  r10, 8, r9
    BNE     r9, 18f
    ; INTENTIONAL QUIRK: Pyxis PCI IRQ bit (8..63) -> Miata SCB vector 0x900 + ((bit - 8) << 4).
    SUBQ    r10, 8, r11
    SLL     r11, 4, r11
    LDA     r17, 0x900(r11)
    BR      r31, 19f
17: ; SIO ISA PIC IACK cycle via 21174 PCI_IACK (0x87_2000_0000) -> 0x800 + (irq << 4)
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
    BR      r31, 19f
18: ; Direct Miata system bit (< 7) -> 0x800 + (bit << 4)
    SLL     r10, 4, r11
    LDA     r17, 0x800(r11)
19:
    MOV     OSF_INT_IO, r16
    SUBQ    r12, 17, r13                ; Map HW IPL 20..23 -> OSF/1 IPL 3..6
    BR      r31, osf_intr_deliver

; OpenVMS Hardware I/O Interrupt Dispatch (21174 Pyxis)
; Entered from pal_vms.S vms_intr_handler with r9 = highest pending hardware IPL.
pal_board_vms_io_intr:
    LI      r10, PYXIS_INT_BASE
    HW_LD/VQ r8, PYXIS_INT_REQ(r10)
    HW_LD/VQ r11, PYXIS_INT_MASK(r10)
    AND     r8, r11, r8
    CMPEQ   r9, 20, r11
    BNE     r11, 23f
    BIC     r8, 1, r8
    BR      r31, 24f
23: AND     r8, 1, r8
24: BEQ     r8, 29f
    MOV     0, r10
25: BLBS    r8, 26f
    SRL     r8, 1, r8
    ADDQ    r10, 1, r10
    BNE     r8, 25b
29: HW_REI
26:
    CMPEQ   r10, 7, r11
    BNE     r11, 27f
    CMPULT  r10, 8, r11
    BNE     r11, 28f
    ; INTENTIONAL QUIRK: Pyxis PCI IRQ bit (8..63) -> Miata SCB vector 0x900 + ((bit - 8) << 4).
    ; Matches real Miata SRM V7.2-1 shifted PCI SCB vectoring expected by OpenVMS.
    SUBQ    r10, 8, r11
    SLL     r11, 4, r11
    LDA     r8, 0x900(r11)
    BR      r31, vms_post_scb_kernel
27:
    LI      r11, 0x0000008720000000
    HW_LD/V r8, 0(r11)
    AND     r8, 0xFF, r8
    AND     r8, 7, r12
    AND     r8, 0xF8, r11
    CMPEQ   r11, 0x70, r11
    SLL     r11, 3, r11
    ADDQ    r12, r11, r12
    SLL     r12, 4, r12
    LDA     r8, 0x800(r12)
    BR      r31, vms_post_scb_kernel
28:
    SLL     r10, 4, r11
    LDA     r8, 0x800(r11)
    BR      r31, vms_post_scb_kernel

; OpenVMS Interval Clock Ack (21174 Pyxis / DS1287 RTC Reg C)
pal_board_vms_clock_ack:
    LI      r10, PYXIS_RTC_SPARSE_BASE
    MOV     RTC_REG_C, r11
    HW_ST/V r11, 0(r10)                 ; ISA port 0x70 <- 0x0C (Reg C)
    HW_LD/V r11, 0x20(r10)              ; ISA port 0x71 read clears PF/IRQF & IRQ_H<2>
    MB
    LDA     r8, SCB_CLOCK(r31)
    BR      r31, vms_post_scb_kernel
