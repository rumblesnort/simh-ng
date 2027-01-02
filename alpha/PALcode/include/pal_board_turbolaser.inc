; pal_board_turbolaser.inc: DEC AlphaServer 8200 / 8400 (TurboLaser) PALcode Hooks
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Clean-room EV5/EV56 PALcode board hooks cited from:
;   [TL-TM]    AlphaServer 8200/8400 System Technical Manual (EK-T8030-TM)
;   [KN8AE-TM] KN8AE CPU Module Technical Reference (EK-KN8AE-TM)
;   [DWLPB-TM] DWLPA / DWLPB PCI Bus Adapter Technical Manual (EK-DWLPB-TM)
;
; All TurboLaser board-specific constants live strictly in this include file;
; zero TurboLaser constants appear in shared pal_osf1.S or pal_vms.S.

; -----------------------------------------------------------------------------
; OSF/1 Hardware I/O Interrupt Dispatch (TLSB -> DWLPB -> SCB 0x800 + vec<<4)
; Entered from pal_osf1.S osf_intr_handler with:
;   r12 = highest pending hardware IPL (20, 21, or 23)
; Must set:
;   r16 = OSF_INT_IO (or OSF_INT_IPIR)
;   r17 = SCB vector (0x800 + (pci_irq << 4))
;   r13 = OSF/1 target IPL (r12 - 17)
; and branch to osf_intr_deliver (or osf_rti_handler if spurious).
; -----------------------------------------------------------------------------
pal_board_osf_io_intr:
    ; Read TLSB Node 0 TLINTRSUM0 (0xFF_8800_1180) & TLINTMASK0 (0xFF_8800_1100)
    LI      r10, 0x000000FF88001100
    HW_LD/VQ r9, 0x0000(r10)            ; TLINTMASK0
    HW_LD/VQ r8, 0x0080(r10)            ; TLINTRSUM0
    ZAPNOT  r8, 0x0F, r8
    ZAPNOT  r9, 0x0F, r9
    AND     r8, r9, r8
    BEQ     r8, osf_rti_handler

    ; Check TLSB_IRQ_IPI (bit 12) first for future Stage 5 SMP
    SRL     r8, 12, r9
    BLBS    r9, 18f

    ; Check TLSB_IRQ_HOSE0 (bit 0) -> DWLPB Hose 0 PCIA_IRR & PCIA_IMASK
    BLBC    r8, 17f
    LI      r10, 0x000000FF81900000
    HW_LD/VQ r8, 0x0100(r10)            ; PCIA_IRR
    HW_LD/VQ r9, 0x00C0(r10)            ; PCIA_IMASK
    ZAPNOT  r8, 0x0F, r8
    ZAPNOT  r9, 0x0F, r9
    AND     r8, r9, r8
    BEQ     r8, 17f
    ; Find lowest pending DWLPB PCI IRQ bit (0..31) in r10
    MOV     0, r10
15: BLBS    r8, 16f
    SRL     r8, 1, r8
    ADDQ    r10, 1, r10
    BNE     r8, 15b
    BR      r31, osf_rti_handler
16: ; DWLPB PCI IRQ bit -> SCB vector 0x800 + (bit << 4)
    SLL     r10, 4, r11
    LDA     r17, 0x800(r11)
    BR      r31, 19f

17: ; Check TLSB_IRQ_GBUS_UART (bit 8) -> SCB vector 0x800
    LI      r10, 0x000000FF88001100
    HW_LD/VQ r8, 0x0080(r10)
    SRL     r8, 8, r8
    BLBC    r8, osf_rti_handler
    LDA     r17, 0x800(r31)
19:
    MOV     OSF_INT_IO, r16
    SUBQ    r12, 17, r13                ; Map HW IPL 20..23 -> OSF/1 IPL 3..6
    BR      r31, osf_intr_deliver

18: ; TLSB Inter-Processor Interrupt
    MOV     OSF_INT_IPIR, r16
    LDA     r17, SCB_IPIR(r31)
    MOV     5, r13
    BR      r31, osf_intr_deliver

; -----------------------------------------------------------------------------
; OpenVMS Hardware I/O Interrupt Dispatch (TLSB -> DWLPB -> SCB 0x800 + vec<<4)
; Entered from pal_vms.S vms_intr_handler with r9 = highest pending hardware IPL.
; -----------------------------------------------------------------------------
pal_board_vms_io_intr:
    LI      r10, 0x000000FF88001100
    HW_LD/VQ r11, 0x0000(r10)           ; TLINTMASK0
    HW_LD/VQ r8, 0x0080(r10)            ; TLINTRSUM0
    ZAPNOT  r8, 0x0F, r8
    ZAPNOT  r11, 0x0F, r11
    AND     r8, r11, r8
    BEQ     r8, 29f

    BLBC    r8, 27f                     ; Bit 0 = DWLPB Hose 0
    LI      r10, 0x000000FF81900000
    HW_LD/VQ r8, 0x0100(r10)            ; PCIA_IRR
    HW_LD/VQ r11, 0x00C0(r10)           ; PCIA_IMASK
    ZAPNOT  r8, 0x0F, r8
    ZAPNOT  r11, 0x0F, r11
    AND     r8, r11, r8
    BEQ     r8, 27f
    MOV     0, r10
25: BLBS    r8, 26f
    SRL     r8, 1, r8
    ADDQ    r10, 1, r10
    BNE     r8, 25b
29: HW_REI
26:
    SLL     r10, 4, r11
    LDA     r8, 0x800(r11)
    BR      r31, vms_post_scb_kernel
27: ; GBUS Console UART (bit 8) -> SCB 0x800
    LI      r10, 0x000000FF88001100
    HW_LD/VQ r8, 0x0080(r10)
    SRL     r8, 8, r8
    BLBC    r8, 29b
    LDA     r8, 0x800(r31)
    BR      r31, vms_post_scb_kernel

; -----------------------------------------------------------------------------
; OpenVMS Interval Clock Ack (KN8AE GBUS MC146818 RTC Reg C at 0xFF_9200_0300)
; -----------------------------------------------------------------------------
pal_board_vms_clock_ack:
    LI      r10, 0x000000FF92000000 + (0x0C << 6)
    HW_LD/VQ r11, 0(r10)                ; Reading GBUS RTC Reg C clears PF/IRQF & int_req[2]
    MB
    LDA     r8, SCB_CLOCK(r31)
    BR      r31, vms_post_scb_kernel
