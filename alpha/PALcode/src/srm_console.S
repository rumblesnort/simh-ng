; srm_console.S: Clean-Room Miata 433au SRM Console, UART, CRB, & ISP1020 Loader
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Redistribution and use in source and binary forms, with or without
; modification, are permitted provided that the following conditions are met:
;
; 1. Redistributions of source code must retain the above copyright notice,
;    this list of conditions and the following disclaimer.
; 2. Redistributions in binary form must reproduce the above copyright notice,
;    this list of conditions and the following disclaimer in the documentation
;    and/or other materials provided with the distribution.
; 3. Neither the name of the copyright holder nor the names of its
;    contributors may be used to endorse or promote products derived from
;    this software without specific prior written permission.
;
; THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
; AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
; IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
; ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
; LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
; CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
; SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
; INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
; CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
; ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
; POSSIBILITY OF SUCH DAMAGE.
;
; =============================================================================
; Clean-Room Sources Cited:
;   [AARM3] Alpha Architecture Reference Manual, 3rd Ed. (EY-T132E-DP):
;           - Part III, Ch. 26, Sec. 26.1.6: CRB Dispatch & Virtual Fixup
;           - Part III, Ch. 26, Sec. 26.2: Console Callbacks (GETC, PUTS, OPEN,
;             CLOSE, READ, WRITE, GET_ENV, SET_ENV)
;           - Part III, Ch. 26, Sec. 26.3: Bootblock Format (count/start/checksum)
;   [PYXIS] 21174 Core Logic Technical Reference & PWS 433au Technical Summary:
;           - BWX Linear ISA I/O Space (0x89_0000_0000 + port) for NS16550A COM1
;           - BWX PCI Config Type 1 Space (0x8B_0000_0000) & QLogic ISP1020 BAR0
; =============================================================================

    .align 8
SRM_CONSOLE_BASE:

; -----------------------------------------------------------------------------
; NS16550A Serial Console Drivers (COM1 = 0x3F8 via KSEG BWX I/O)
; Source: NS16550A UART Specification; [PYXIS] Ch. 2 BWX IO Map
; -----------------------------------------------------------------------------
srm_uart_init:
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + COM1_BASE_PORT
    STB     r31, UART_IER(r1)           ; Disable UART interrupts (polled SRM)
    MOV     0x80, r2
    STB     r2, UART_LCR(r1)            ; DLAB = 1
    MOV     12, r2                      ; 115200 / 12 = 9600 bps
    STB     r2, UART_DLL(r1)
    STB     r31, UART_DLM(r1)
    MOV     0x03, r2                    ; 8N1, DLAB = 0
    STB     r2, UART_LCR(r1)
    MOV     0x07, r2                    ; Enable + clear FIFOs
    STB     r2, UART_FCR(r1)
    MOV     0x03, r2                    ; DTR | RTS
    STB     r2, UART_MCR(r1)
    MB
    RET     (ra)

; srm_putc: a0 (r16) = byte to transmit
srm_putc:
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + COM1_BASE_PORT
1:
    LDBU    r2, UART_LSR(r1)
    AND     r2, 0x20, r2                ; Wait for THRE (bit 5)
    BEQ     r2, 1b
    STB     a0, UART_THR(r1)
    MB
    RET     (ra)

; srm_getc: polls COM1 until character arrives -> v0 (r0)
srm_getc:
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + COM1_BASE_PORT
1:
    LDBU    r2, UART_LSR(r1)
    AND     r2, 0x01, r2                ; Data Ready (bit 0)
    BEQ     r2, 1b
    LDBU    v0, UART_RBR(r1)
    RET     (ra)

; srm_puts: a0 (r16) = pointer to NUL-terminated ASCII string
srm_puts:
    LDA     sp, -16(sp)
    STQ     ra, 0(sp)
    STQ     s0, 8(sp)
    MOV     a0, s0
1:
    LDBU    a0, 0(s0)
    BEQ     a0, 2f
    BSR     ra, srm_putc
    ADDQ    s0, 1, s0
    BR      r31, 1b
2:
    LDQ     ra, 0(sp)
    LDQ     s0, 8(sp)
    LDA     sp, 16(sp)
    RET     (ra)

; srm_puthex64: prints a0 (r16) as 16 uppercase hex digits
srm_puthex64:
    LDA     sp, -24(sp)
    STQ     ra, 0(sp)
    STQ     s0, 8(sp)
    STQ     s1, 16(sp)
    MOV     a0, s0
    MOV     60, s1
1:
    SRL     s0, s1, r1
    AND     r1, 0xF, r1
    CMPLT   r1, 10, r2
    BEQ     r2, 2f
    ADDQ    r1, '0', a0
    BR      r31, 3f
2:
    ADDQ    r1, ('A' - 10), a0
3:
    BSR     ra, srm_putc
    SUBQ    s1, 4, s1
    BGE     s1, 1b
    LDQ     ra, 0(sp)
    LDQ     s0, 8(sp)
    LDQ     s1, 16(sp)
    LDA     sp, 24(sp)
    RET     (ra)

; srm_readline: reads line into buffer a0 (max a1-1 bytes) with echo/CR/BS -> length in v0
srm_readline:
    LDA     sp, -32(sp)
    STQ     ra, 0(sp)
    STQ     s0, 8(sp)
    STQ     s1, 16(sp)
    STQ     s2, 24(sp)
    MOV     a0, s0                      ; buf base
    MOV     a1, s1                      ; buf cap
    MOV     0, s2                       ; count
1:
    BSR     ra, srm_getc
    CMPEQ   v0, '\r', r1
    BNE     r1, 9f
    CMPEQ   v0, '\n', r1
    BNE     r1, 9f
    ; Backspace (0x08) or DEL (0x7F)
    CMPEQ   v0, 0x08, r1
    BNE     r1, 2f
    CMPEQ   v0, 0x7F, r1
    BNE     r1, 2f
    ; Regular char if room (s2 + 1 < s1)
    ADDQ    s2, 1, r1
    CMPULT  r1, s1, r2
    BEQ     r2, 1b
    ADDQ    s0, s2, r3
    STB     v0, 0(r3)
    ADDQ    s2, 1, s2
    MOV     v0, a0
    BSR     ra, srm_putc
    BR      r31, 1b
2:
    BEQ     s2, 1b
    SUBQ    s2, 1, s2
    LI      a0, 0xFFFFFC0000000000 | str_bs
    BSR     ra, srm_puts
    BR      r31, 1b
9:
    ADDQ    s0, s2, r3
    STB     r31, 0(r3)
    LI      a0, 0xFFFFFC0000000000 | str_crlf
    BSR     ra, srm_puts
    MOV     s2, v0
    LDQ     ra, 0(sp)
    LDQ     s0, 8(sp)
    LDQ     s1, 16(sp)
    LDQ     s2, 24(sp)
    LDA     sp, 32(sp)
    RET     (ra)

; -----------------------------------------------------------------------------
; QLogic ISP1020 SCSI Disk Read Routine (Physical BAR0 / MBOX 0x0012 EXEC_IOCB)
; Source: QLogic ISP1020 Programmer's Ref; [PYXIS] PCI1 Slot 8 Topology
; Inputs:
;   a0 (r16) = SCSI Target ID (e.g. 4 = DKA0 CD-ROM, 0 = DKA1 HD)
;   a1 (r17) = LBN (logical block number)
;   a2 (r18) = Block count (sectors; 2048B CD / 512B disk auto-detected via blk_sz)
;   a3 (r19) = Destination physical RAM address
;   a4 (r20) = Block size in bytes (512 or 2048)
; Returns:
;   v0 (r0)  = 0 on success, -1 on error
; -----------------------------------------------------------------------------
isp_init_ctrl:
    ; Read ISP1020 PCI Config BAR0 at Bus 1, Slot 8, Func 0 via BWX_CFG1
    ; Type 1 config address: (bus<<16)|(slot<<11)|(func<<8)|reg
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_CFG1_BASE + (1 << 16) + (8 << 11)
    LDL     r2, 0x10(r1)                ; Read BAR0
    BIC     r2, 3, r2                   ; Strip I/O space bit
    BNE     r2, 1f
    LI      r2, 0x9000                  ; Assign BAR0 = 0x9000 I/O port if unassigned
    STL     r2, 0x10(r1)
    MOV     0x07, r3
    STW     r3, 0x04(r1)                ; PCI Command: IO + Mem + BusMaster
1:
    ; Save ISP1020 BAR0 base in SRM variable srm_isp_bar0 (via KSEG)
    LI      r4, 0xFFFFFC0000000000 | srm_isp_bar0
    STQ     r2, 0(r4)
    ; Soft reset ICR if not ready: write 1 to ICR, release RISC
    LI      r1, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE
    ADDQ    r1, r2, r1
    MOV     1, r3
    STW     r3, ISP_REG_ICR(r1)
    LI      r3, 0x3000                  ; Release RISC
    STW     r3, ISP_REG_HCCR(r1)
    MB
    RET     (ra)

isp_scsi_read:
    ; Uses 64-byte IOCB staging buffer at srm_isp_iocb (32-bit PA < 1GB DMA window!)
    LDA     sp, -48(sp)
    STQ     ra, 0(sp)
    STQ     s0, 8(sp)
    STQ     s1, 16(sp)
    STQ     s2, 24(sp)
    STQ     s3, 32(sp)
    STQ     s4, 40(sp)
    MOV     a0, s0                      ; target ID
    MOV     a1, s1                      ; LBN
    MOV     a2, s2                      ; nblocks
    MOV     a3, s3                      ; dst PA
    MOV     a4, s4                      ; blk_sz

    LI      r1, 0xFFFFFC0000000000 | srm_isp_bar0
    LDQ     r2, 0(r1)
    BNE     r2, 1f
    BSR     ra, isp_init_ctrl
    LI      r1, 0xFFFFFC0000000000 | srm_isp_bar0
    LDQ     r2, 0(r1)
1:
    ; Clear 64-byte IOCB buffer (via KSEG; low 32b PA used for DMA)
    LI      r4, 0xFFFFFC0000000000 | srm_isp_iocb
    MOV     8, r5
    MOV     r4, r6
2:
    STQ     r31, 0(r6)
    ADDQ    r6, 8, r6
    SUBQ    r5, 1, r5
    BNE     r5, 2b

    ; Construct ISP1020 Command IOCB (Type 0x01 = COMMAND):
    ; Verified layout ([QLogic ISP1020 Programmer's Reference]):
    ;   +0x00: type=0x01, cnt=1
    ;   +0x04: handle=0x1234
    ;   +0x08: lun=0, +0x09: target (s0)
    ;   +0x0A: cdb_len=10, +0x0C: control flags = 0x20 (DATA_IN)
    ;   +0x12: seg_cnt = 1 (2-byte LE)
    ;   +0x14..+0x1D: CDB READ(10) [0x28, 0, LBA3..0, 0, cnt1..0, 0]
    ;   +0x20: seg0_addr (PCI DMA Window 0 addr = s3 | 0x40000000)
    ;   +0x24: seg0_len  (byte_cnt = s2 * s4)
    MOV     0x01, r5
    STB     r5, 0x00(r4)
    STB     r5, 0x01(r4)
    LI      r5, 0x1234
    STL     r5, 0x04(r4)
    STB     s0, 0x09(r4)                ; ISP target byte
    MOV     10, r5
    STW     r5, 0x0A(r4)
    MOV     0x20, r5                    ; DATA_IN
    STW     r5, 0x0C(r4)
    MOV     1, r5
    STW     r5, 0x12(r4)                ; data_seg_count = 1
    ; CDB READ(10) big-endian fields at IOCB +0x14
    MOV     0x28, r5
    STB     r5, 0x14(r4)
    SRL     s1, 24, r5
    STB     r5, 0x16(r4)
    SRL     s1, 16, r5
    STB     r5, 0x17(r4)
    SRL     s1, 8, r5
    STB     r5, 0x18(r4)
    STB     s1, 0x19(r4)
    SRL     s2, 8, r5
    STB     r5, 0x1B(r4)
    STB     s2, 0x1C(r4)
    ; 32-bit PCI DMA data segment descriptor at IOCB +0x20
    LI      r6, 0x40000000              ; PCI Window 0 base -> PA 0
    BIS     s3, r6, r6
    STL     r6, 0x20(r4)                ; seg0_addr
    MULQ    s2, s4, r5                  ; byte_cnt
    STL     r5, 0x24(r4)                ; seg0_len
    MB

    ; Fire ISP_MBOX_CMD_EXEC_IOCB (0x0012) with PCI Window 0 addr of srm_isp_iocb
    LI      r7, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE
    ADDQ    r7, r2, r7
    MOV     ISP_MBOX_CMD_EXEC_IOCB, r5
    STW     r5, ISP_REG_MBOX0(r7)
    ZAPNOT  r4, 0x0F, r5                ; 32-bit PA of IOCB (under 8MB)
    LI      r6, 0x40000000              ; Pyxis DMA Window 0 base
    BIS     r5, r6, r5
    SRL     r5, 16, r6
    STW     r6, ISP_REG_MBOX2(r7)
    STW     r5, ISP_REG_MBOX3(r7)
    LI      r5, 0x5000                  ; Set Host Interrupt -> trigger ISP RISC
    STW     r5, ISP_REG_HCCR(r7)
    MB
    LDWU    r5, ISP_REG_MBOX0(r7)
    LI      r6, 0x4000
    CMPEQ   r5, r6, r5
    BEQ     r5, 9f
    MOV     0, v0
    BR      r31, 10f
9:
    LI      v0, -1
10:
    LDQ     ra, 0(sp)
    LDQ     s0, 8(sp)
    LDQ     s1, 16(sp)
    LDQ     s2, 24(sp)
    LDQ     s3, 32(sp)
    LDQ     s4, 40(sp)
    LDA     sp, 48(sp)
    RET     (ra)

; -----------------------------------------------------------------------------
; Alpha SRM Bootblock Loader & Primary Console Entry ([AARM3] Ch. 26 Sec. 26.3)
; -----------------------------------------------------------------------------
srm_console_main:
    LI      a0, 0xFFFFFC0000000000 | str_banner_top
    BSR     ra, srm_puts
    ; Print MHz (433/500/600) and a/au suffix from HWRPB DSRDB (+0x900)
    LI      r1, 0xFFFFFC0000000000 | (HWRPB_PA + 0x0900)
    LDQ     a0, 0x000(r1)               ; smm = 433, 500, or 600
    BSR     ra, srm_putdec
    LI      r1, 0xFFFFFC0000000000 | (HWRPB_PA + 0x0900)
    LDQ     r2, 0x028(r1)               ; sysname_len = 34 (*au) or 33 (*a)
    CMPEQ   r2, 34, r2
    BEQ     r2, 1f
    LI      a0, 0xFFFFFC0000000000 | str_banner_au
    BR      r31, 2f
1:
    LI      a0, 0xFFFFFC0000000000 | str_banner_a
2:
    BSR     ra, srm_puts
    LI      a0, 0xFFFFFC0000000000 | str_banner_mid1
    BSR     ra, srm_puts
    LI      r1, 0xFFFFFC0000000000 | (HWRPB_PA + 0x0900)
    LDQ     a0, 0x000(r1)               ; smm = 433, 500, or 600
    BSR     ra, srm_putdec
    LI      a0, 0xFFFFFC0000000000 | str_banner_mid2
    BSR     ra, srm_puts
    ; Print detected memory in decimal MB
    HW_MFPR a0, PT_MEMSIZE
    SRL     a0, 20, a0
    BSR     ra, srm_putdec
    LI      a0, 0xFFFFFC0000000000 | str_banner_tail
    BSR     ra, srm_puts

srm_prompt_loop:
    LI      a0, 0xFFFFFC0000000000 | str_prompt
    BSR     ra, srm_puts
    LI      a0, 0xFFFFFC0000000000 | srm_cmd_buf
    MOV     128, a1
    BSR     ra, srm_readline
    BEQ     v0, srm_prompt_loop

    ; Minimal built-in command dispatch:
    ;   'H'/'?' -> HELP, 'S' -> SHOW, 'B' -> BOOT, 'E' -> EXAMINE, 'P' -> PALINFO
    LI      r1, 0xFFFFFC0000000000 | srm_cmd_buf
    LDBU    r2, 0(r1)
    ; Uppercase ASCII
    CMPLT   r2, 'a', r3
    BNE     r3, 1f
    CMPULE  r2, 'z', r3
    BEQ     r3, 1f
    SUBQ    r2, 32, r2
1:
    CMPEQ   r2, '?', r3
    BNE     r3, cmd_help
    CMPEQ   r2, 'H', r3
    BNE     r3, cmd_help
    CMPEQ   r2, 'S', r3
    BNE     r3, cmd_s_dispatch
    CMPEQ   r2, 'B', r3
    BNE     r3, cmd_boot
    CMPEQ   r2, 'P', r3
    BNE     r3, cmd_pal_info
    LI      a0, 0xFFFFFC0000000000 | str_unknown
    BSR     ra, srm_puts
    BR      r31, srm_prompt_loop

cmd_s_dispatch:
    ; Distinguish "SET CONSOLE GRAPHICS|SERIAL" from "SHOW"
    LDBU    r2, 1(r1)
    AND     r2, 0xDF, r2
    CMPEQ   r2, 'E', r3
    BEQ     r3, cmd_show
    ; Skip 1st token ("SET")
10: LDBU    r2, 0(r1)
    BEQ     r2, srm_prompt_loop
    CMPEQ   r2, ' ', r3
    BNE     r3, 11f
    ADDQ    r1, 1, r1
    BR      r31, 10b
11: LDBU    r2, 0(r1)
    BEQ     r2, srm_prompt_loop
    CMPEQ   r2, ' ', r3
    BEQ     r3, 12f
    ADDQ    r1, 1, r1
    BR      r31, 11b
12: AND     r2, 0xDF, r2
    CMPEQ   r2, 'C', r3                 ; "CONSOLE"
    BEQ     r3, srm_prompt_loop
13: LDBU    r2, 0(r1)
    BEQ     r2, srm_prompt_loop
    CMPEQ   r2, ' ', r3
    BNE     r3, 14f
    ADDQ    r1, 1, r1
    BR      r31, 13b
14: LDBU    r2, 0(r1)
    BEQ     r2, srm_prompt_loop
    CMPEQ   r2, ' ', r3
    BEQ     r3, 15f
    ADDQ    r1, 1, r1
    BR      r31, 14b
15: AND     r2, 0xDF, r2
    CMPEQ   r2, 'G', r3
    BNE     r3, 16f
    CMPEQ   r2, 'S', r3
    BEQ     r3, srm_prompt_loop
    LI      r4, 0xFFFFFC0000000000 | (HWRPB_PA + 0x0400)
    LI      r5, 0x840
    STQ     r5, 0x028(r4)
    STQ     r5, 0x030(r4)
    MOV     2, r5
    STQ     r5, 0x038(r4)
    STQ     r31, 0x040(r4)
    STQ     r31, 0x0F0(r4)
    MB
    BR      r31, srm_prompt_loop
16: LI      r4, 0xFFFFFC0000000000 | (HWRPB_PA + 0x0400)
    LI      r5, 0x810
    STQ     r5, 0x028(r4)
    STQ     r5, 0x030(r4)
    MOV     3, r5
    STQ     r5, 0x038(r4)
    MOV     2, r5
    STQ     r5, 0x040(r4)
    MOV     8, r5
    STQ     r5, 0x078(r4)
    MOV     16, r5
    STQ     r5, 0x080(r4)
    LI      r5, 640
    STQ     r5, 0x088(r4)
    LI      r5, 480
    STQ     r5, 0x090(r4)
    LI      r5, 75
    STQ     r5, 0x098(r4)
    MOV     8, r5
    STQ     r5, 0x0A0(r4)
    LI      r5, 64
    STQ     r5, 0x0A8(r4)
    STQ     r5, 0x0B0(r4)
    MOV     1, r5
    STQ     r5, 0x0B8(r4)
    LI      r5, 0x0003010C              ; PCI1 slot 12
    STQ     r5, 0x0F0(r4)
    MB
    BR      r31, srm_prompt_loop

cmd_help:
    LI      a0, 0xFFFFFC0000000000 | str_help
    BSR     ra, srm_puts
    BR      r31, srm_prompt_loop

cmd_show:
cmd_pal_info:
    LI      a0, 0xFFFFFC0000000000 | str_show_pal
    BSR     ra, srm_puts
    HW_MFPR a0, EV5_PAL_BASE
    BSR     ra, srm_puthex64
    LI      a0, 0xFFFFFC0000000000 | str_osf_base
    BSR     ra, srm_puts
    LI      a0, PAL_OSF1_BASE
    BSR     ra, srm_puthex64
    LI      a0, 0xFFFFFC0000000000 | str_vms_base
    BSR     ra, srm_puts
    LI      a0, PAL_VMS_BASE
    BSR     ra, srm_puthex64
    LI      a0, 0xFFFFFC0000000000 | str_hwrpb_base
    BSR     ra, srm_puts
    LI      a0, HWRPB_PA
    BSR     ra, srm_puthex64
    LI      a0, 0xFFFFFC0000000000 | str_crlf
    BSR     ra, srm_puts
    BR      r31, srm_prompt_loop

cmd_boot:
    ; Reset srm_boot_flags to default "A\0"
    LI      r1, 0xFFFFFC0000000000 | srm_boot_flags
    MOV     'A', r2
    STB     r2, 0(r1)
    STB     r31, 1(r1)
    ; Parse srm_cmd_buf for optional DKA4/DKA400 and -FL <flags>
    LI      r1, 0xFFFFFC0000000000 | srm_cmd_buf
    MOV     0, s3                       ; s3 = 1 if DKA4* requested
    ; Skip command word ("BOOT")
1:
    LDBU    r2, 0(r1)
    BEQ     r2, _boot_parse_done
    CMPEQ   r2, ' ', r3
    BNE     r3, _boot_parse_ws
    ADDQ    r1, 1, r1
    BR      r31, 1b
_boot_parse_ws:
    LDBU    r2, 0(r1)
    BEQ     r2, _boot_parse_done
    CMPEQ   r2, ' ', r3
    BEQ     r3, _boot_parse_tok
    ADDQ    r1, 1, r1
    BR      r31, _boot_parse_ws
_boot_parse_tok:
    ; Check for -FL (case-insensitive)
    LDBU    r2, 0(r1)
    CMPEQ   r2, '-', r3
    BEQ     r3, _boot_chk_dka4
    LDBU    r2, 1(r1)
    AND     r2, 0xDF, r2
    CMPEQ   r2, 'F', r3
    BEQ     r3, _boot_skip_tok
    LDBU    r2, 2(r1)
    AND     r2, 0xDF, r2
    CMPEQ   r2, 'L', r3
    BEQ     r3, _boot_skip_tok
    ADDQ    r1, 3, r1
_boot_fl_ws:
    LDBU    r2, 0(r1)
    BEQ     r2, _boot_parse_done
    CMPEQ   r2, ' ', r3
    BEQ     r3, _boot_fl_copy
    ADDQ    r1, 1, r1
    BR      r31, _boot_fl_ws
_boot_fl_copy:
    LI      r4, 0xFFFFFC0000000000 | srm_boot_flags
    MOV     15, r5
1:
    LDBU    r2, 0(r1)
    BEQ     r2, 2f
    CMPEQ   r2, ' ', r3
    BNE     r3, 2f
    BEQ     r5, 3f
    STB     r2, 0(r4)
    ADDQ    r4, 1, r4
    SUBQ    r5, 1, r5
3:
    ADDQ    r1, 1, r1
    BR      r31, 1b
2:
    STB     r31, 0(r4)
    BR      r31, _boot_parse_ws
_boot_chk_dka4:
    ; Check if token starts with DKA4 (case-insensitive)
    AND     r2, 0xDF, r2
    CMPEQ   r2, 'D', r3
    BEQ     r3, _boot_skip_tok
    LDBU    r2, 1(r1)
    AND     r2, 0xDF, r2
    CMPEQ   r2, 'K', r3
    BEQ     r3, _boot_skip_tok
    LDBU    r2, 2(r1)
    AND     r2, 0xDF, r2
    CMPEQ   r2, 'A', r3
    BEQ     r3, _boot_skip_tok
    LDBU    r2, 3(r1)
    CMPEQ   r2, '4', r3
    BEQ     r3, _boot_skip_tok
    MOV     1, s3
_boot_skip_tok:
    LDBU    r2, 0(r1)
    BEQ     r2, _boot_parse_done
    CMPEQ   r2, ' ', r3
    BNE     r3, _boot_parse_ws
    ADDQ    r1, 1, r1
    BR      r31, _boot_skip_tok
_boot_parse_done:
    BNE     s3, _boot_try_cd

    ; Default: print "Booting DKA0 via QLogic ISP1020...", probe Target 0 (512B) first,
    ; then fall back to Target 4 (2048B CD-ROM) if Target 0 has no valid bootblock.
    LI      a0, 0xFFFFFC0000000000 | str_booting
    BSR     ra, srm_puts
    BSR     ra, _srm_zero_bb512
    MOV     0, a0                       ; SCSI target 0 (SIMH DKA1, 512B HD)
    MOV     0, a1                       ; LBN 0
    MOV     1, a2                       ; 1 x 512B block
    LI      a3, srm_bb_buf
    LI      a4, 512
    BSR     ra, isp_scsi_read
    BNE     v0, _boot_fallback_cd
    BSR     ra, _srm_check_bb
    BNE     v0, _boot_fallback_cd
    LI      r1, 0xFFFFFC0000000000 | srm_boot_tgt
    STQ     r31, 0(r1)                  ; tgt = 0
    LI      r2, 512
    STQ     r2, 8(r1)                   ; blksz = 512
    BR      r31, _boot_bb_ok

_boot_try_cd:
    LI      a0, 0xFFFFFC0000000000 | str_booting_cd
    BSR     ra, srm_puts
_boot_fallback_cd:
    LI      r1, 0xFFFFFC0000000000 | srm_boot_tgt
    MOV     4, r2
    STQ     r2, 0(r1)                   ; tgt = 4
    LI      r2, 2048
    STQ     r2, 8(r1)                   ; blksz = 2048
    BSR     ra, _srm_zero_bb512
    MOV     4, a0                       ; SCSI target 4 (SIMH DKA0, 2048B CD-ROM)
    MOV     0, a1                       ; CD LBN 0
    MOV     1, a2                       ; 1 x 2048B block
    LI      a3, srm_bb_buf              ; Physical PA for ISP1020 DMA
    LI      a4, 2048
    BSR     ra, isp_scsi_read
    BNE     v0, cmd_boot_fail
    BSR     ra, _srm_check_bb
    BNE     v0, cmd_boot_badbb

_boot_bb_ok:
    LI      r1, 0xFFFFFC0000000000 | srm_bb_buf
    LDQ     s0, 480(r1)                 ; count (512B sectors)
    LDQ     s1, 488(r1)                 ; start LBN (512B LBN)
    ; Remap L3_BOOT (VA 0x20000000) -> PA 0x100000.. (safe across all >=32MB configs)
    BSR     ra, srm_map_boot_va_180000
    LI      r1, 0xFFFFFC0000000000 | srm_boot_tgt
    LDQ     a0, 0(r1)
    LDQ     a4, 8(r1)
    LI      r2, 512
    CMPEQ   a4, r2, r2
    BEQ     r2, _boot_load_cd
    ; 512B hard disk: direct LBN/count read, no lead-in slide
    MOV     s1, a1
    MOV     s0, a2
    LI      a3, SRM_BOOTBLOCK_PA
    BSR     ra, isp_scsi_read
    BNE     v0, cmd_boot_fail
    BR      r31, 2f

_boot_load_cd:
    ; Convert 512B start_lbn (s1) & count (s0) to 2048B RRD46 CD blocks
    AND     s1, 3, s2                   ; lead-in 512B sectors inside first CD block
    SRL     s1, 2, a1                   ; cd_lbn = start_lbn >> 2
    ADDQ    s2, s0, a2
    ADDQ    a2, 3, a2
    SRL     a2, 2, a2                   ; cd_blocks = (lead + count + 3) >> 2
    MOV     4, a0
    LI      a3, SRM_BOOTBLOCK_PA        ; Physical PA for ISP1020 DMA
    LI      a4, 2048
    BSR     ra, isp_scsi_read
    BNE     v0, cmd_boot_fail
    ; If start_lbn was not 2048B aligned (lead != 0), slide payload down by lead*512 bytes
    BEQ     s2, 2f
    SLL     s2, 9, r1
    LI      r2, 0xFFFFFC0000000000 | SRM_BOOTBLOCK_PA
    ADDQ    r2, r1, r1                  ; src = KSEG(PA) + lead * 512
    SLL     s0, 9, r3                   ; total bytes = count * 512
1:
    LDQ     r4, 0(r1)
    STQ     r4, 0(r2)
    ADDQ    r1, 8, r1
    ADDQ    r2, 8, r2
    SUBQ    r3, 8, r3
    BGT     r3, 1b
2:
    ; Flush ITB/DTB via Console PAL MTPR_TBIA (0x1B)
    CALL_PAL MTPR_TBIA
    LI      pv, SRM_BOOT_TARGET
    JMP     r31, (pv)

_srm_zero_bb512:
    LI      r1, 0xFFFFFC0000000000 | srm_bb_buf
    MOV     64, r2
1:
    STQ     r31, 0(r1)
    ADDQ    r1, 8, r1
    SUBQ    r2, 1, r2
    BNE     r2, 1b
    RET     (ra)

_srm_check_bb:
    ; Validate Alpha SRM bootblock checksum & non-zero sector count -> v0=0 if valid, -1 if invalid
    LI      r1, 0xFFFFFC0000000000 | srm_bb_buf
    MOV     63, r2
    MOV     0, r3
1:
    LDQ     r4, 0(r1)
    ADDQ    r3, r4, r3
    ADDQ    r1, 8, r1
    SUBQ    r2, 1, r2
    BNE     r2, 1b
    LDQ     r4, 0(r1)                   ; q[63]
    CMPEQ   r3, r4, r5
    BEQ     r5, 2f
    LI      r1, 0xFFFFFC0000000000 | srm_bb_buf
    LDQ     r2, 480(r1)                 ; count (512B sectors)
    BEQ     r2, 2f
    MOV     0, v0
    RET     (ra)
2:
    LI      v0, -1
    RET     (ra)

cmd_boot_badbb:
    LI      a0, 0xFFFFFC0000000000 | str_badbb
    BSR     ra, srm_puts
    BR      r31, srm_prompt_loop

cmd_boot_fail:
    LI      a0, 0xFFFFFC0000000000 | str_bootfail
    BSR     ra, srm_puts
    BR      r31, srm_prompt_loop

srm_map_boot_va_180000:
    ; Map VA 0x20000000..0x200FFFFF -> PA 0x100000..0x1FFFFF in SRM_L3_BOOT_PA (0x048000)
    ; Runs in Kernel Mode via KSEG STQ + MB + TBI
    LI      r1, 0xFFFFFC0000000000 | SRM_L3_BOOT_PA
    LI      r2, (SRM_BOOTBLOCK_PA >> 13)
    MOV     128, r3                     ; 1 MB secondary bootstrap region
    LI      r4, 0x1111                  ; KRE|KWE|ASM|V
1:
    SLL     r2, 32, r5
    BIS     r5, r4, r5
    STQ     r5, 0(r1)
    ADDQ    r1, 8, r1
    ADDQ    r2, 1, r2
    SUBQ    r3, 1, r3
    BNE     r3, 1b
    MB
    CALL_PAL MTPR_TBIA
    RET     (ra)

; -----------------------------------------------------------------------------
; PALcode Entry Hooks for Console/OSF1/VMS PAL Tables
; -----------------------------------------------------------------------------
_srm_halt_to_prompt:
    LI      r8, PAL_CONSOLE_BASE
    HW_MTPR r8, EV5_PAL_BASE
    LI      r8, SRM_BOOTPT_PA
    HW_MTPR r8, PT_VMS_PTBR
    SRL     r8, 13, r8
    HW_MTPR r8, PT_PTBR
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    MOV     31, r8
    HW_MTPR r8, EV5_IPL
    LI      sp, SRM_STACK_PA + SRM_VA_OFFSET
    LI      r8, _srm_halt_kernel_entry + SRM_VA_OFFSET
    HW_MTPR r8, EV5_EXC_ADDR
    HW_REI

_srm_halt_kernel_entry:
    LI      a0, 0xFFFFFC0000000000 | str_halted
    BSR     ra, srm_puts
    BR      r31, srm_prompt_loop

_srm_console_trap_halt:
    LI      r8, PAL_CONSOLE_BASE
    HW_MTPR r8, EV5_PAL_BASE
    LI      r8, SRM_BOOTPT_PA
    HW_MTPR r8, PT_VMS_PTBR
    SRL     r8, 13, r8
    HW_MTPR r8, PT_PTBR
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ITB_IA
    HW_MTPR r31, EV5_DTB_IA
    MOV     31, r8
    HW_MTPR r8, EV5_IPL
    LI      sp, SRM_STACK_PA + SRM_VA_OFFSET
    LI      r8, _srm_trap_kernel_entry + SRM_VA_OFFSET
    HW_MTPR r8, EV5_EXC_ADDR
    HW_REI

_srm_trap_kernel_entry:
    LI      a0, 0xFFFFFC0000000000 | str_trap_halt
    BSR     ra, srm_puts
    BR      r31, srm_prompt_loop

_srm_cserve_dispatch:
    ; Handle CSERVE sub-functions in a0 (r16) cleanly:
    ; 0x01 = serial putchar(a1), 0x02 = serial getchar, 0x43 = CRB callback
    CMPEQ   a0, 0x01, r8
    BNE     r8, 1f
    CMPEQ   a0, 0x02, r8
    BNE     r8, 2f
    CMPEQ   a0, 0x43, r8
    BNE     r8, 3f
    MOV     0, v0
    HW_REI
1:
    MOV     a1, a0
    BSR     ra, srm_putc
    MOV     1, v0
    HW_REI
2:
    BSR     ra, srm_getc
    HW_REI
3:
    ; Route CRB opcode in r1 (a1..a4 args) and return via HW_REI
    BSR     ra, _srm_crb_dispatch_inner
    HW_REI

; -----------------------------------------------------------------------------
; CRB Console Callback Dispatcher & Fixup ([AARM3] Ch. 26, Sec. 26.1.6 & 26.2)
; Called by OS secondary bootloaders via CRB procdesc_struct:
;   procdesc[0] = descriptor flags / VMS env ptr
;   procdesc[1] = actual Alpha instruction entry VA
; -----------------------------------------------------------------------------
    .align 3
_srm_crb_dispatch_pd:
    .quad 0
    .quad _srm_crb_dispatch + SRM_VA_OFFSET
_srm_crb_fixup_pd:
    .quad 0
    .quad _srm_crb_fixup + SRM_VA_OFFSET

_srm_crb_fixup:
    ; CRB FIXUP(a0 = new_map0_va, a1 = new_hwrpb_va) ([AARM3] Ch. 26 Sec. 26.1.6)
    ; OpenVMS Calling Standard: preserve R2..R15 (use caller-saved r1, r22..r24 only).
    BEQ     a0, 1f
    LI      r24, 0xFFFFFC0000000000 | (HWRPB_PA + 0x0580)
    STQ     a0, 0x30(r24)               ; update CRB->map[0].va = new_map0_va
    LI      r1, (_srm_crb_dispatch_pd - SRM_RESIDENT_PA)
    ADDQ    a0, r1, r1                  ; new dispatch_pd VA
    LI      r22, (_srm_crb_dispatch - SRM_RESIDENT_PA)
    ADDQ    a0, r22, r22                ; new dispatch code VA
    LI      r23, 0xFFFFFC0000000000 | _srm_crb_dispatch_pd
    STQ     r22, 8(r23)                 ; update _srm_crb_dispatch_pd[1]
    STQ     r1, 0x00(r24)               ; update CRB->dispatch_va
    LI      r1, (_srm_crb_fixup_pd - SRM_RESIDENT_PA)
    ADDQ    a0, r1, r1                  ; new fixup_pd VA
    LI      r22, (_srm_crb_fixup - SRM_RESIDENT_PA)
    ADDQ    a0, r22, r22                ; new fixup code VA
    LI      r23, 0xFFFFFC0000000000 | _srm_crb_fixup_pd
    STQ     r22, 8(r23)                 ; update _srm_crb_fixup_pd[1]
    STQ     r1, 0x10(r24)               ; update CRB->fixup_va
    MB
1:
    MOV     0, v0
    RET     (ra)

_srm_crb_dispatch:
    ; Standard OS calling convention passes callback opcode in a0 (r16), args r17..r20.
    ; OpenVMS Alpha Calling Standard (and CRB callbacks) require callee-saving R2..R15.
    ; Source: [AARM3] Ch. 26, Sec. 26.2; OpenVMS Calling Standard Sec. 3.1.2
    LDA     sp, -128(sp)
    STQ     r2,   0(sp)
    STQ     r3,   8(sp)
    STQ     r4,  16(sp)
    STQ     r5,  24(sp)
    STQ     r6,  32(sp)
    STQ     r7,  40(sp)
    STQ     r8,  48(sp)
    STQ     r9,  56(sp)
    STQ     r10, 64(sp)
    STQ     r11, 72(sp)
    STQ     r12, 80(sp)
    STQ     r13, 88(sp)
    STQ     r14, 96(sp)
    STQ     r15, 104(sp)
    STQ     ra,  112(sp)
    MOV     r16, r1
    BSR     ra, _srm_crb_dispatch_inner
    LDQ     r2,   0(sp)
    LDQ     r3,   8(sp)
    LDQ     r4,  16(sp)
    LDQ     r5,  24(sp)
    LDQ     r6,  32(sp)
    LDQ     r7,  40(sp)
    LDQ     r8,  48(sp)
    LDQ     r9,  56(sp)
    LDQ     r10, 64(sp)
    LDQ     r11, 72(sp)
    LDQ     r12, 80(sp)
    LDQ     r13, 88(sp)
    LDQ     r14, 96(sp)
    LDQ     r15, 104(sp)
    LDQ     ra,  112(sp)
    LDA     sp, 128(sp)
    RET     (ra)

_srm_crb_dispatch_inner:
    ; Opcode in r1, args in r17..r20
    LDA     sp, -32(sp)
    STQ     ra, 0(sp)
    STQ     s0, 8(sp)
    STQ     s1, 16(sp)
    STQ     s2, 24(sp)

    CMPEQ   r1, CCB_PUTS, r2
    BNE     r2, 10f
    CMPEQ   r1, CCB_GETC, r2
    BNE     r2, 20f
    CMPEQ   r1, CCB_RESET_TERM, r2
    BNE     r2, 40f
    CMPEQ   r1, CCB_SET_TERM_INT, r2
    BNE     r2, 46f
    CMPEQ   r1, CCB_SET_TERM_CTL, r2
    BNE     r2, 40f
    CMPEQ   r1, CCB_PROCESS_KEY, r2
    BNE     r2, 40f
    CMPEQ   r1, CCB_OPEN, r2
    BNE     r2, 30f
    CMPEQ   r1, CCB_CLOSE, r2
    BNE     r2, 40f
    CMPEQ   r1, CCB_IOCTL, r2
    BNE     r2, 40f
    CMPEQ   r1, CCB_READ, r2
    BNE     r2, 50f
    CMPEQ   r1, CCB_GET_ENV, r2
    BNE     r2, 60f
    CMPEQ   r1, CCB_SET_ENV, r2
    BNE     r2, 40f
    CMPEQ   r1, CCB_RESET_ENV, r2
    BNE     r2, 40f
    CMPEQ   r1, CCB_SAVE_ENV, r2
    BNE     r2, 40f
    LI      v0, 0x8000000000000000
    BR      r31, 99f

10: ; CCB_PUTS(a1=unit, a2=str_va, a3=len)
    MOV     r18, s0
    MOV     r19, s1
    MOV     r19, s2
11:
    BEQ     s1, 12f
    LDBU    a0, 0(s0)
    BSR     ra, srm_putc
    ADDQ    s0, 1, s0
    SUBQ    s1, 1, s1
    BR      r31, 11b
12:
    MOV     s2, v0
    BR      r31, 99f

20: ; CCB_GETC: poll COM1 non-blocking -> char or error bit 63
    LI      r2, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + COM1_BASE_PORT
    LDBU    r3, UART_LSR(r2)
    AND     r3, 1, r3
    BEQ     r3, 21f
    LDBU    v0, UART_RBR(r2)
    BR      r31, 99f
21:
    LI      v0, 0x8000000000000000
    BR      r31, 99f

30: ; CCB_OPEN -> channel 1 (target 4 CD-ROM)
    MOV     1, v0
    BR      r31, 99f

40: ; CCB_CLOSE / ENV mutators -> 0
    MOV     0, v0
    BR      r31, 99f

46: ; CCB_SET_TERM_INT(r17=unit, r18=mask): [AARM3] Part III Sec. 26.2.1
    ; Bits <1:0> = TX interrupt control (00=disable, 01/10=enable, 11=no-change) -> UART_IER bit 1 (ETBEI)
    ; Bits <9:8> = RX interrupt control (00=disable, 01/10=enable, 11=no-change) -> UART_IER bit 0 (ERBFI)
    ; APB.EXE calls with mask=0x0000 (disable); OpenVMS OPDRIVER calls with mask=0x0202 (enable TX+RX)
    ; and expects real COM1 ISA IRQ 4 -> Pyxis bit 7 -> SCB 0x840.
    LI      r2, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + COM1_BASE_PORT
    LDBU    r3, UART_IER(r2)
    ; Decode TX mode (r18<1:0>)
    AND     r18, 3, r4
    BEQ     r4, 461f                    ; 00 -> disable TX
    CMPEQ   r4, 3, r5
    BNE     r5, 462f                    ; 11 -> no change
    BIS     r3, 2, r3                   ; 01/10 -> enable TX (ETBEI)
    BR      r31, 462f
461:
    BIC     r3, 2, r3
462:
    ; Decode RX mode (r18<9:8>)
    SRL     r18, 8, r4
    AND     r4, 3, r4
    BEQ     r4, 463f                    ; 00 -> disable RX
    CMPEQ   r4, 3, r5
    BNE     r5, 464f                    ; 11 -> no change
    BIS     r3, 1, r3                   ; 01/10 -> enable RX (ERBFI)
    BR      r31, 464f
463:
    BIC     r3, 1, r3
464:
    STB     r3, UART_IER(r2)
    ; Update 8259A Master PIC IMR (port 0x21, IRQ 4 = bit 4 = 0x10)
    LI      r4, 0xFFFFFC0000000000 | PYXIS_BWX_IO_BASE + 0x21
    LDBU    r5, 0(r4)
    BEQ     r3, 465f
    BIC     r5, 0x10, r5                ; Unmask ISA IRQ 4 (COM1)
    STB     r5, 0(r4)
    ; Ensure Pyxis ISA PIC interrupt bit 7 (0x80) is unmasked in PYXIS_INT_MASK
    LI      r4, 0xFFFFFC0000000000 | PYXIS_INT_BASE
    LDQ     r5, PYXIS_INT_MASK(r4)
    BIS     r5, 0x80, r5
    STQ     r5, PYXIS_INT_MASK(r4)
    BR      r31, 466f
465:
    BIS     r5, 0x10, r5                ; Mask ISA IRQ 4 (COM1)
    STB     r5, 0(r4)
466:
    MB
    MOV     0, v0
    BR      r31, 99f

50: ; CCB_READ(r17=chan, r18=byte_count, r19=buf_va, r20=lbn512)
    ; Handles arbitrary 512B LBN & byte count on 2048B RRD46 DKA0 media (up to 32KB/call)
    LDA     sp, -32(sp)
    STQ     s3, 0(sp)
    STQ     s4, 8(sp)
    STQ     s5, 16(sp)
    MOV     r18, s0                     ; requested byte count (return value)
    MOV     r18, s1                     ; remaining bytes
    MOV     r19, s2                     ; dst VA
    SLL     r20, 9, s3                  ; byte offset on SCSI media
    BEQ     s1, 53f
51:
    LI      r6, 0xFFFFFC0000000000 | srm_boot_tgt
    LDQ     a0, 0(r6)                   ; active boot SCSI target (0 or 4)
    LDQ     a4, 8(r6)                   ; active block size (512 or 2048)
    LI      r6, 512
    CMPEQ   a4, r6, r6
    BEQ     r6, 57f
    ; 512B hard-disk path (up to 64 x 512B = 32KB srm_bb_buf)
    LI      r1, 511
    AND     s3, r1, s4                  ; offset within first 512B block (0)
    ADDQ    s4, s1, r2
    LDA     r2, 511(r2)
    SRL     r2, 9, a2                   ; 512B blocks needed
    CMPULT  a2, 65, r3
    CMOVEQ  r3, 64, a2                  ; cap at 64 blocks (32KB)
    SLL     a2, 9, s5                   ; total bytes read into srm_bb_buf
    SRL     s3, 9, a1                   ; starting 512B LBN
    BR      r31, 58f
57:
    ; 2048B CD-ROM path (up to 16 x 2048B = 32KB srm_bb_buf)
    LI      r1, 2047
    AND     s3, r1, s4                  ; s4 = offset within first 2048B CD block
    ADDQ    s4, s1, r2                  ; total bytes needed from start of first CD block
    LDA     r2, 2047(r2)
    SRL     r2, 11, a2                  ; CD blocks needed
    CMPULT  a2, 17, r3
    CMOVEQ  r3, 16, a2                  ; cap at 16 CD blocks (32KB srm_bb_buf)
    SLL     a2, 11, s5                  ; s5 = total bytes read into srm_bb_buf
    SRL     s3, 11, a1                  ; starting 2048B CD LBN
58:
    LI      a3, srm_bb_buf
    BSR     ra, isp_scsi_read
    BNE     v0, 52f
    SUBQ    s5, s4, r3                  ; available bytes in srm_bb_buf from offset s4
    CMPULT  s1, r3, r4
    CMOVNE  r4, s1, r3                  ; chunk = min(rem, avail)
    LI      r1, 0xFFFFFC0000000000 | srm_bb_buf
    ADDQ    r1, s4, r1                  ; src = KSEG(srm_bb_buf) + s4
    MOV     r3, r4                      ; loop counter
    BIS     r1, s2, r5
    BIS     r5, r4, r5
    AND     r5, 7, r5
    BNE     r5, 54f
55:
    LDQ     r5, 0(r1)
    STQ     r5, 0(s2)
    ADDQ    r1, 8, r1
    ADDQ    s2, 8, s2
    SUBQ    r4, 8, r4
    BNE     r4, 55b
    BR      r31, 56f
54:
    LDBU    r5, 0(r1)
    STB     r5, 0(s2)
    ADDQ    r1, 1, r1
    ADDQ    s2, 1, s2
    SUBQ    r4, 1, r4
    BNE     r4, 54b
56:
    ADDQ    s3, r3, s3
    SUBQ    s1, r3, s1
    BNE     s1, 51b
53:
    MOV     s0, v0
    LDQ     s3, 0(sp)
    LDQ     s4, 8(sp)
    LDQ     s5, 16(sp)
    LDA     sp, 32(sp)
    BR      r31, 99f
52:
    LI      v0, 0x8000000000000000
    LDQ     s3, 0(sp)
    LDQ     s4, 8(sp)
    LDQ     s5, 16(sp)
    LDA     sp, 32(sp)
    BR      r31, 99f

60: ; CCB_GET_ENV(r17=env_id, r18=buf_va, r19=maxlen)
    MOV     r17, r2
    LI      r4, 0xFFFFFC0000000000 | srm_boot_tgt
    LDQ     r4, 0(r4)
    LI      s0, 0xFFFFFC0000000000 | env_str_bootdev_name
    LI      r5, 0xFFFFFC0000000000 | env_str_bootdev_hd
    CMOVEQ  r4, r5, s0
    CMPEQ   r2, ENV_BOOT_DEV, r3
    BNE     r3, 61f
    CMPEQ   r2, ENV_BOOTDEF_DEV, r3
    BNE     r3, 61f
    LI      s0, 0xFFFFFC0000000000 | env_str_booted_dev
    LI      r5, 0xFFFFFC0000000000 | env_str_booted_hd
    CMOVEQ  r4, r5, s0
    CMPEQ   r2, ENV_BOOTED_DEV, r3
    BNE     r3, 61f
    LI      s0, 0xFFFFFC0000000000 | env_str_console
    CMPEQ   r2, ENV_CONSOLE, r3
    BNE     r3, 61f
    LI      r5, 0xFFFFFC0000000000 | (HWRPB_PA + 0x0438)
    LDQ     r5, 0(r5)
    LI      s0, 0xFFFFFC0000000000 | env_str_serial
    LI      r6, 0xFFFFFC0000000000 | env_str_graphics
    CMPEQ   r5, 3, r5
    CMOVNE  r5, r6, s0
    CMPEQ   r2, ENV_CONSOLE_MODE, r3
    BNE     r3, 61f
    LI      s0, 0xFFFFFC0000000000 | srm_boot_flags
    CMPEQ   r2, ENV_BOOT_OSFLAGS, r3
    BNE     r3, 61f
    CMPEQ   r2, ENV_BOOTED_OSFLAGS, r3
    BNE     r3, 61f
    LI      s0, 0xFFFFFC0000000000 | env_str_empty
    CMPEQ   r2, ENV_BOOT_FILE, r3
    BNE     r3, 61f
    CMPEQ   r2, ENV_BOOTED_FILE, r3
    BNE     r3, 61f
    LI      v0, 0x8000000000000000      ; Unknown env_id -> error
    BR      r31, 99f
61:
    MOV     r18, s1                     ; dst
    MOV     r19, s2                     ; maxlen
    MOV     0, r4                       ; copied count
62:
    BEQ     s2, 63f
    LDBU    r5, 0(s0)
    STB     r5, 0(s1)
    BEQ     r5, 63f
    ADDQ    s0, 1, s0
    ADDQ    s1, 1, s1
    ADDQ    r4, 1, r4
    SUBQ    s2, 1, s2
    BR      r31, 62b
63:
    MOV     r4, v0

99:
    LDQ     ra, 0(sp)
    LDQ     s0, 8(sp)
    LDQ     s1, 16(sp)
    LDQ     s2, 24(sp)
    LDA     sp, 32(sp)
    RET     (ra)

; -----------------------------------------------------------------------------
; Read-Only Strings & Writable BSS Buffers
; -----------------------------------------------------------------------------
    .align 3
; srm_putdec: print unsigned integer a0 (1..65535+) in decimal
srm_putdec:
    LDA     sp, -48(sp)
    STQ     ra, 0(sp)
    STQ     s0, 8(sp)
    STQ     s1, 16(sp)
    STQ     s2, 24(sp)
    STQ     s3, 32(sp)
    MOV     a0, s0                      ; remaining value
    LI      s1, 0xFFFFFC0000000000 | srm_dec_divs
    MOV     0, s2                       ; started printing flag
1:
    LDQ     s3, 0(s1)                   ; divisor (0 = end)
    BEQ     s3, 5f
    MOV     0, r1                       ; digit count
2:
    CMPULT  s0, s3, r2
    BNE     r2, 3f
    SUBQ    s0, s3, s0
    ADDQ    r1, 1, r1
    BR      r31, 2b
3:
    BNE     r1, 4f
    BNE     s2, 4f
    CMPEQ   s3, 1, r2                   ; always print final units digit
    BEQ     r2, 45f
4:
    MOV     1, s2
    ADDQ    r1, '0', a0
    BSR     ra, srm_putc
45:
    ADDQ    s1, 8, s1
    BR      r31, 1b
5:
    LDQ     ra, 0(sp)
    LDQ     s0, 8(sp)
    LDQ     s1, 16(sp)
    LDQ     s2, 24(sp)
    LDQ     s3, 32(sp)
    LDA     sp, 48(sp)
    RET     (ra)

    .align 3
srm_dec_divs:
    .quad 10000, 1000, 100, 10, 1, 0

str_banner_top:
    .ascii "========================================================================\r\n"
    .asciz "  simh-ng Alpha Miata "
str_banner_au:
    .asciz "au Clean-Room SRM Firmware"
str_banner_a:
    .asciz "a Clean-Room SRM Firmware"
str_banner_mid1:
    .asciz "\r\n  EV56 21164A "
str_banner_mid2:
    .ascii " MHz  |  21174 Pyxis Core\r\n"
    .ascii "========================================================================\r\n"
    .asciz "  Memory: "
str_banner_tail:
    .asciz " MB  |  PALcode: OSF/1 & VMS\r\n\r\n"
str_prompt:
    .asciz ">>> "
str_bs:
    .asciz "\b \b"
str_crlf:
    .asciz "\r\n"
str_unknown:
    .asciz "?Unknown command (type HELP)\r\n"
str_help:
    .asciz "Commands: SHOW | PAL | BOOT | HELP\r\n"
str_show_pal:
    .asciz "Active PAL_BASE:   0x"
str_osf_base:
    .asciz "\r\nOSF/1 PAL_BASE:    0x"
str_vms_base:
    .asciz "\r\nOpenVMS PAL_BASE:  0x"
str_hwrpb_base:
    .asciz "\r\nHWRPB PA:          0x"
str_halted:
    .asciz "\r\nhalted CPU 0\r\n"
str_trap_halt:
    .asciz "\r\nConsole machine trap halt\r\n"
str_booting:
    .asciz "Booting DKA0 via QLogic ISP1020...\r\n"
str_booting_cd:
    .asciz "Booting DKA400 via QLogic ISP1020...\r\n"
str_badbb:
    .asciz "Invalid SRM bootblock checksum\r\n"
str_bootfail:
    .asciz "SCSI boot read error\r\n"
env_str_bootdev_name:
    .asciz "DKA400"
env_str_bootdev_hd:
    .asciz "DKA0"
env_str_booted_dev:
    .asciz "SCSI 0 1008 0 4 400 0 0"
env_str_booted_hd:
    .asciz "SCSI 0 1008 0 0 0 0 0"
env_str_console:
    .asciz "0"
env_str_serial:
    .asciz "serial"
env_str_graphics:
    .asciz "graphics"
env_str_empty:
    .asciz ""

    .align 6                            ; 64-byte alignment for DMA IOCB
srm_isp_iocb:
    .space 64
srm_isp_bar0:
    .quad 0
srm_boot_tgt:
    .quad 4
srm_boot_blksz:
    .quad 2048
srm_boot_flags:
    .ascii "A"
    .space 15
srm_bb_buf:
    .space 32768
srm_cmd_buf:
    .space 128
