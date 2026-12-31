; pal_board_dec3000.inc: DEC 3000 (KN15AA) OSF/1 I/O Interrupt Dispatch
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

; Entered from pal_osf1.S osf_intr_handler with:
;   r12 = highest pending hardware IPL (20, 21, or 23)
; Must set:
;   r16 = OSF_INT_IO
;   r17 = SCB vector (0x800, KN15AA IO_INTERRUPT)
;   r13 = OSF/1 target IPL (r12 - 17)
; and branch to osf_intr_deliver.

pal_board_osf_io_intr:
    LI      r17, 0x800
    MOV     OSF_INT_IO, r16
    SUBQ    r12, 17, r13                ; Map HW IPL 20..23 -> OSF/1 IPL 3..6
    BR      r31, osf_intr_deliver

; OpenVMS Hardware I/O Interrupt Dispatch (DEC 3000 KN15AA)
; Entered from pal_vms.S vms_intr_handler with r9 = highest pending hardware IPL.
pal_board_vms_io_intr:
    LI      r8, 0x800                   ; KN15AA IO_INTERRUPT SCB vector
    BR      r31, vms_post_scb_kernel

; OpenVMS Interval Clock Ack (DEC 3000 KN15AA / IOASIC TOY/RTC Reg C)
pal_board_vms_clock_ack:
    LI      r10, 0x00000001E0200030     ; IOASIC_DENSE_BASE + 0x200000 + (0x0C << 2)
    HW_LD/VQ r11, 0(r10)                ; Read Reg C clears PF/IRQF & int_req[2]
    MB
    LDA     r8, SCB_CLOCK(r31)
    BR      r31, vms_post_scb_kernel
