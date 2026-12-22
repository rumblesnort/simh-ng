; Copyright (c) 2026 Richard Fogle
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * resident_fw.S - Clipper COM1 UART driver & SRM boot banner
;  */

        .include "../include/clipper_hw.inc"

; /* Build 44-bit physical address for COM1: 0x00000801FC0003F8 */
clipper_com1_base:
        lda     $1, 0x0801($31)
        sll     $1, 32, $1
        lda     $2, 0xFC($31)
        sll     $2, 24, $2
        bis     $1, $2, $1
        lda     $1, COM1_PORT($1)
        ret     $31, ($26), 1

        .globl  clipper_uart_init
clipper_uart_init:
        lda     $30, -16($30)
        stq     $26, 0($30)
        bsr     $26, clipper_com1_base
        lda     $2, 0x03($31)            ; /* 8N1 */
        stb     $2, UART_LCR($1)
        lda     $2, 0x07($31)            ; /* FIFO enable + clear */
        stb     $2, UART_FCR($1)
        ldq     $26, 0($30)
        lda     $30, 16($30)
        ret     $31, ($26), 1

        .globl  clipper_putc
clipper_putc:
        ; /* $16 = char, clobbers $1, $2, $3 */
        lda     $30, -16($30)
        stq     $26, 0($30)
        bsr     $26, clipper_com1_base
1:      ldbu    $2, UART_LSR($1)
        and     $2, LSR_THRE, $2
        beq     $2, 1b
        stb     $16, UART_THR($1)
        wmb
        ldq     $26, 0($30)
        lda     $30, 16($30)
        ret     $31, ($26), 1

        .globl  clipper_print_banner
clipper_print_banner:
        ; /* $16 = cpu_model (0..5) */
        lda     $30, -24($30)
        stq     $26, 0($30)
        stq     $9, 8($30)
        cmpult  $16, 6, $1
        bne     $1, 1f
        lda     $16, 0($31)
1:      bsr     $9, 2f
2:      lda     $9, (clipper_banner_tab - 2b)($9)
        sll     $16, 7, $1
        addq    $9, $1, $9
3:      ldbu    $16, 0($9)
        beq     $16, 4f
        bsr     $26, clipper_putc
        addq    $9, 1, $9
        br      $31, 3b
4:      ldq     $26, 0($30)
        ldq     $9, 8($30)
        lda     $30, 24($30)
        ret     $31, ($26), 1

        .align  3
clipper_banner_tab:
        .org    clipper_banner_tab + (0 * 128)
        .asciz  "\r\nDEC AlphaServer ES40 (Clipper / EV6 21264 / 21272 Tsunami)\r\nSRM Console Clean-Room EV6 Firmware\r\n"
        .org    clipper_banner_tab + (1 * 128)
        .asciz  "\r\nCompaq AlphaServer ES45 (Privateer / EV68CB 21264C / Titan)\r\nSRM Console Clean-Room EV6 Firmware\r\n"
        .org    clipper_banner_tab + (2 * 128)
        .asciz  "\r\nCompaq AlphaServer DS20 (Goldrush / EV6 21264 / 21272 Tsunami)\r\nSRM Console Clean-Room EV6 Firmware\r\n"
        .org    clipper_banner_tab + (3 * 128)
        .asciz  "\r\nCompaq AlphaServer DS20E (Goldrush / EV67 21264A / 21272 Tsunami)\r\nSRM Console Clean-Room EV6 Firmware\r\n"
        .org    clipper_banner_tab + (4 * 128)
        .asciz  "\r\nCompaq AlphaServer DS10 (Webbrick / EV6 21264 / 21272 Tsunami)\r\nSRM Console Clean-Room EV6 Firmware\r\n"
        .org    clipper_banner_tab + (5 * 128)
        .asciz  "\r\nDEC AlphaPC 264DP (DP264 / EV6 21264 / 21272 Tsunami)\r\nSRM Console Clean-Room EV6 Firmware\r\n"
        .org    clipper_banner_tab + (6 * 128)
