; arc_console.S: ARC Console I/O (fd 0 stdin, fd 1 stdout: COM1 + 80x25 VGA)
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

arc_console_init:
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        STQ     $31, VARS_VGA_ROW($8)
        STQ     $31, VARS_VGA_COL($8)
        LDA     $1, 0x07($31)
        STQ     $1, VARS_VGA_ATTR($8)
        RET     $31, ($26), 1

; arc_console_putc($16 = byte)
arc_console_putc:
        LDA     $8, -4($31)
        SLL     $8, 40, $8
        LDA     $1, 0x89($31)
        SLL     $1, 32, $1
        BIS     $8, $1, $8
        LDA     $8, 0x3F8($8)           ; COM1 43-bit KSEG
        CMPEQ   $16, 0x9B, $1           ; 8-bit CSI -> ESC '['
        BEQ     $1, 1f
        LDA     $1, 0x1B($31)
        STB     $1, 0($8)
        MB
        LDA     $16, 0x5B($31)
1:      LDBU    $1, 5($8)               ; LSR
        AND     $1, 0x20, $1            ; THRE
        BEQ     $1, 1b
        STB     $16, 0($8)              ; THR
        MB
        RET     $31, ($26), 1

; arc_console_getc() -> $0 = byte
arc_console_getc:
        LDA     $8, -4($31)
        SLL     $8, 40, $8
        LDA     $1, 0x89($31)
        SLL     $1, 32, $1
        BIS     $8, $1, $8
        LDA     $8, 0x3F8($8)
1:      LDBU    $1, 5($8)               ; LSR
        AND     $1, 0x01, $1            ; DR
        BEQ     $1, 1b
        LDBU    $0, 0($8)
        RET     $31, ($26), 1

; arc_puts($16 = KSEG0 NUL-terminated string)
arc_puts:
        LDA     $30, -16($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        BIS     $16, $31, $9
1:      LDBU    $16, 0($9)
        BEQ     $16, 2f
        BSR     $26, arc_console_putc
        ADDQ    $9, 1, $9
        BR      $31, 1b
2:      LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDA     $30, 16($30)
        RET     $31, ($26), 1

; arc_get_read_status(fd) -> ESUCCESS if data ready, else EAGAIN
arc_get_read_status:
        BNE     $16, 1f
        LDA     $8, -4($31)
        SLL     $8, 40, $8
        LDA     $1, 0x89($31)
        SLL     $1, 32, $1
        BIS     $8, $1, $8
        LDA     $8, 0x3F8($8)
        LDBU    $1, 5($8)
        AND     $1, 0x01, $1
        BEQ     $1, 1f
        LDA     $0, ESUCCESS($31)
        RET     $31, ($26), 1
1:      LDA     $0, EAGAIN($31)
        RET     $31, ($26), 1

; arc_console_write(fd, buf, count, pcount)
arc_console_write:
        LDA     $30, -32($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        STQ     $11, 24($30)
        BIS     $17, $31, $9            ; buf
        ZAPNOT  $18, 0x0F, $10          ; count
        BIS     $10, $31, $11           ; saved count
1:      BEQ     $10, 2f
        LDBU    $16, 0($9)
        BSR     $26, arc_console_putc
        ADDQ    $9, 1, $9
        SUBQ    $10, 1, $10
        BR      $31, 1b
2:      BEQ     $19, 3f
        STL     $11, 0($19)             ; *pcount = count
3:      LDA     $0, ESUCCESS($31)
        LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDQ     $10, 16($30)
        LDQ     $11, 24($30)
        LDA     $30, 32($30)
        RET     $31, ($26), 1

; arc_console_read(fd, buf, count, pcount)
arc_console_read:
        LDA     $30, -32($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        STQ     $11, 24($30)
        BIS     $17, $31, $9
        ZAPNOT  $18, 0x0F, $10
        BIS     $10, $31, $11
1:      BEQ     $10, 2f
        BSR     $26, arc_console_getc
        STB     $0, 0($9)
        ADDQ    $9, 1, $9
        SUBQ    $10, 1, $10
        BR      $31, 1b
2:      BEQ     $19, 3f
        STL     $11, 0($19)
3:      LDA     $0, ESUCCESS($31)
        LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDQ     $10, 16($30)
        LDQ     $11, 24($30)
        LDA     $30, 32($30)
        RET     $31, ($26), 1
