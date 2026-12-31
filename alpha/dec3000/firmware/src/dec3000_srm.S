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
dec3000_srm_main:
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
    ; Scan for "400" or "4" in command line to distinguish DKA400 vs DKA0
    MOV     0, r9
2:  LDQ_U   r2, 0(r17)
    EXTBL   r2, r17, r2
    BEQ     r2, 3f
    CMPEQ   r2, 0x34, r3
    BNE     r3, 4f
    ADDQ    r17, 1, r17
    BR      r31, 2b
4:  MOV     1, r9                       ; unit 4 (CD-ROM)
3:  ; Open boot device via CCB_OPEN (0x10)
    MOV     0x10, r16
    LI      r17, dev_dka400
    LI      r18, dev_dka0
    CMOVEQ  r9, r18, r17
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
    MOV     r16, r14
1:  MOV     0x01, r16                   ; CCB_GETC
    BSR     r26, srm_ccb_call
    BLT     r0, 1b
    AND     r0, 0x7F, r0
    CMPEQ   r0, 0x0D, r1
    BNE     r1, 2f
    CMPEQ   r0, 0x0A, r1
    BNE     r1, 2f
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
    .asciz  "\r\nDEC 3000 Clean-Room SRM Console\r\n"
srm_prompt:
    .asciz  ">>> "
dev_dka400:
    .asciz  "DKA400"
dev_dka0:
    .asciz  "DKA0  "
    .align  3
