; dec3000_srm.S: DEC 3000 Clean-Room SRM Console & Bootloader
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

_srm_cserve_dispatch:
    MOV     0, r0
    HW_REI

.align 3
_srm_console_trap_halt:
    CALL_PAL 0x00
_srm_halt_to_prompt:
    ; Warm reset from CALL_PAL HALT (PALmode): mask interrupts, clear OS PALcode
    ; state/vectors/PCB/ASNs, preserve PT_MEMSIZE in r17, and re-enter _srm_entry
    ; to restore Console PALcode, HWRPB, CRB, and bootstrap page tables before
    ; returning to the >>> prompt so subsequent `boot` commands run cleanly.
    LI      r1, 31
    HW_MTPR r1, EV5_IPL
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ITB_ASN
    HW_MTPR r31, EV5_DTB_ASN
    HW_MTPR r31, EV5_SIRR
    HW_MTPR r31, PT_PS
    HW_MTPR r31, PT_PCBB
    HW_MTPR r31, PT_ENT_INT
    HW_MTPR r31, PT_ENT_ARITH
    HW_MTPR r31, PT_ENT_MM
    HW_MTPR r31, PT_ENT_IF
    HW_MTPR r31, PT_ENT_UNA
    HW_MTPR r31, PT_ENT_SYS
    HW_MFPR r17, PT_MEMSIZE
    BR      r31, _srm_entry

dec3000_srm_main:
    ; Reset IOASIC DMA/IRQ masks, stop LANCE, and mask KN15AA slots on warm reboot
    ; so stale OS device state does not disrupt SRM console I/O or the next boot.
    LI      r1, 0xFFFFFC01E0040000
    STL     r31, 0x020(r1)              ; LANCE_DMAPTR = 0
    STL     r31, 0x030(r1)              ; COMM1_XDMA_PTR = 0
    STL     r31, 0x040(r1)              ; COMM1_RDMA_PTR = 0
    STL     r31, 0x050(r1)              ; COMM2_XDMA_PTR = 0
    STL     r31, 0x060(r1)              ; COMM2_RDMA_PTR = 0
    STL     r31, 0x100(r1)              ; IOASIC_SSR = 0
    STL     r31, 0x120(r1)              ; IOASIC_SIMR = 0
    LI      r1, 0xFFFFFC01E00C0000
    STL     r31, 4(r1)                  ; LANCE RAP = 0 (CSR0)
    LI      r2, 4
    STL     r2, 0(r1)                   ; LANCE CSR0 = STOP
    LI      r1, 0xFFFFFC01C2000000
    STL     r31, 0(r1)                  ; KN15AA_IOSLOT = 0
    LI      r1, 0xFFFFFC01C281FFFC
    LI      r2, 0x3F
    STL     r2, 0(r1)                   ; KN15AA_IMR = 0x3F (all slots masked)
    LI      r16, dec3000_banner
    BSR     r26, srm_puts
1:  LI      r16, srm_prompt
    BSR     r26, srm_puts
    LI      r16, 0xFFFFFC000007E000
    BSR     r26, srm_gets
    LI      r17, 0xFFFFFC000007E000
    LDQ_U   r1, 0(r17)
    EXTBL   r1, r17, r1
    BEQ     r1, 1b
    ; Check 'B' / 'b' for BOOT
    AND     r1, 0xDF, r1
    CMPEQ   r1, 0x42, r1
    BEQ     r1, 1b
    ; Scan command line for "4" (DKA400), "1" (DKA100), default DKA0, and "-s"/"-S"
    MOV     0, r9
    MOV     0, r11
2:  LDQ_U   r2, 0(r17)
    EXTBL   r2, r17, r2
    BEQ     r2, 3f
    CMPEQ   r2, 0x34, r3
    BNE     r3, 4f
    CMPEQ   r2, 0x31, r3
    BNE     r3, 5f
    CMPEQ   r2, 0x2D, r3                ; '-'
    BEQ     r3, 22f
    LDQ_U   r3, 1(r17)
    LDA     r4, 1(r17)
    EXTBL   r3, r4, r3
    AND     r3, 0xDF, r3
    CMPEQ   r3, 0x53, r3                ; 'S' / 's'
    BEQ     r3, 22f
    MOV     1, r11
    BR      r31, 22f
4:  MOV     4, r9                       ; unit 4 (CD-ROM)
    BR      r31, 22f
5:  MOV     1, r9                       ; unit 1 (DKA100)
22: ADDQ    r17, 1, r17
    BR      r31, 2b
3:  ; Open boot device via CCB_OPEN (0x10)
    MOV     0x10, r16
    LI      r17, dev_dka0
    CMPEQ   r9, 1, r3
    LI      r18, dev_dka100
    CMOVNE  r3, r18, r17
    CMPEQ   r9, 4, r3
    LI      r18, dev_dka400
    CMOVNE  r3, r18, r17
    LI      r18, dev_dka0_s
    CMOVNE  r11, r18, r17
    LI      r1, 0xFFFFFC0000000000
    BIS     r17, r1, r17
    MOV     6, r18
    BSR     r26, srm_ccb_call
    MOV     r0, r10                     ; channel
    ; Read sector 0 (512 bytes) to 0x20000000
    MOV     0x13, r16
    MOV     r10, r17
    LI      r18, 512
    LI      r19, 0x20000000
    MOV     0, r20
    BSR     r26, srm_ccb_call
    ; Bootblock: +0x1E0=cnt_sectors, +0x1E8=start_lba
    LI      r1, 0x20000000
    LDQ     r18, 0x1E0(r1)
    SLL     r18, 9, r18
    LDQ     r20, 0x1E8(r1)
    MOV     0x13, r16
    MOV     r10, r17
    LI      r19, 0x20000000
    BSR     r26, srm_ccb_call
    ; Jump to 0x20000000 with PALcode active
    CALL_PAL 0x86                       ; IMB
    LI      r30, 0x200FFF00             ; mapped console stack
    LI      r27, 0x20000000
    JMP     r31, (r27)

srm_puts:
    MOV     r26, r15
    LI      r1, 0xFFFFFC0000000000
    BIS     r16, r1, r16
1:  LDQ_U   r17, 0(r16)
    EXTBL   r17, r16, r17
    BEQ     r17, 2f
    LI      r1, 0xFFFFFC0000000000 | DEC3000_SCC0_B
    SLL     r17, 8, r2
    STQ     r2, 0x08(r1)
    ADDQ    r16, 1, r16
    BR      r31, 1b
2:  RET     r31, (r15)

srm_gets:
    MOV     r26, r15
    MOV     r16, r13                    ; Save buffer base for 127-byte length cap
    MOV     r16, r14
1:  MOV     0x01, r16                   ; CCB_GETC
    BSR     r26, srm_ccb_call
    BLT     r0, 1b
    AND     r0, 0x7F, r0
    CMPEQ   r0, 0x0D, r1
    BNE     r1, 2f
    CMPEQ   r0, 0x0A, r1
    BNE     r1, 2f
    SUBQ    r14, r13, r1
    CMPULT  r1, 127, r1                 ; Cap at 127 chars (+ NUL)
    BEQ     r1, 1b
    LDQ_U   r3, 0(r14)
    INSBL   r0, r14, r4
    MSKBL   r3, r14, r3
    BIS     r3, r4, r3
    STQ_U   r3, 0(r14)
    ADDQ    r14, 1, r14
    LI      r1, 0xFFFFFC0000000000 | DEC3000_SCC0_B
    SLL     r0, 8, r2
    STQ     r2, 0x08(r1)
    BR      r31, 1b
2:  LDQ_U   r3, 0(r14)
    MSKBL   r3, r14, r3
    STQ_U   r3, 0(r14)
    LI      r1, 0xFFFFFC0000000000 | DEC3000_SCC0_B
    LI      r2, 0x0D00
    STQ     r2, 0x08(r1)
    LI      r2, 0x0A00
    STQ     r2, 0x08(r1)
    RET     r31, (r15)

srm_ccb_call:
dec3000_crb_dispatch:
    LI      r25, 0x43434200
    CALL_PAL 0x09
    RET     r31, (r26)

    .align  3
dec3000_crb_dispatch_pd:
    .quad   0
    .quad   0
dec3000_crb_fixup_pd:
    .quad   0
    .quad   0

dec3000_crb_fixup:
    BEQ     r16, 1f
    LI      r24, 0xFFFFFC0000000000 | (HWRPB_PA + 0x580)
    STQ     r16, 0x30(r24)
    LI      r1, (dec3000_crb_dispatch_pd - FW_BASE_PA)
    ADDQ    r16, r1, r1
    LI      r22, (dec3000_crb_dispatch - FW_BASE_PA)
    ADDQ    r16, r22, r22
    LI      r23, 0xFFFFFC0000000000 | dec3000_crb_dispatch_pd
    STQ     r22, 8(r23)
    STQ     r1, 0x00(r24)
    LI      r1, (dec3000_crb_fixup_pd - FW_BASE_PA)
    ADDQ    r16, r1, r1
    LI      r22, (dec3000_crb_fixup - FW_BASE_PA)
    ADDQ    r16, r22, r22
    LI      r23, 0xFFFFFC0000000000 | dec3000_crb_fixup_pd
    STQ     r22, 8(r23)
    STQ     r1, 0x10(r24)
    MB
1:  MOV     0, r0
    RET     r31, (r26)

dec3000_banner:
    .asciz  "\r\nsimh-ng Alpha 3000 Clean-Room SRM Firmware\r\n"
srm_prompt:
    .asciz  ">>> "
dev_dka400:
    .asciz  "DKA400"
dev_dka100:
    .asciz  "DKA100"
dev_dka0:
    .asciz  "DKA0  "
dev_dka0_s:
    .asciz  "DKA0 S"
    .align  3
