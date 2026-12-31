; alcor_hw.inc: Alcor (AlphaStation 500/600, KN20AA) Physical Hardware Map
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

    .equ FW_BASE_PA,         0x00010000
    .equ SRM_RESIDENT_PA,    0x00010000
    .equ PAL_CONS_BASE,      0x00010000
    .equ PAL_OSF_BASE,       0x00014000
    .equ PAL_VMS_BASE,       0x0001C000
    .equ HWRPB_PA,           0x00080000
    .equ L1PT_PA,            0x00084000
    .equ L2PT_PA,            0x00086000
    .equ L3_HWRPB_PA,        0x00088000
    .equ L3_BOOT_PA,         0x0008A000
    .equ BITMAP_PA,          0x00090000

    .equ CIA_SPARSE_MEM_BASE, 0x0000008000000000
    .equ CIA_SPARSE_IO_BASE, 0x0000008580000000
    .equ CIA_DENSE_MEM_BASE, 0x0000008600000000
    .equ CIA_CFG_BASE,       0x0000008700000000
    .equ CIA_CSR_BASE,       0x0000008740000000
    .equ CIA_WIN_BASE,       0x0000008760000000
    .equ GRU_INT_BASE,       0x0000008780000000

    .equ GRU_INT_REQ,        0x0000
    .equ GRU_INT_MASK,       0x0040
    .equ GRU_INT_EDGE,       0x0080
    .equ GRU_INT_HILO,       0x00C0
    .equ GRU_INT_CLEAR,      0x0100
    .equ PYXIS_INT_BASE,     0x00000087A0000000
    .equ PYXIS_INT_REQ,      0x0000
    .equ PYXIS_INT_MASK,     0x0040
    .equ PYXIS_RTC_SPARSE_BASE, 0x0000008580000E00
    .equ RTC_REG_C,          0x0C

    .equ COM1_PORT,          0x03F8
    .equ UART_THR,           0
    .equ UART_RBR,           0
    .equ UART_IER,           1
    .equ UART_IIR,           2
    .equ UART_FCR,           2
    .equ UART_LCR,           3
    .equ UART_MCR,           4
    .equ UART_LSR,           5
    .equ UART_DLL,           0
    .equ UART_DLM,           1

    .equ ISP_IO_BASE,        0x8000
    .equ ISP_MEM_BASE,       0x04100000
    .equ ISP_HCCR,           0xC0
    .equ ISP_MBOX0,          0x70
    .equ ISP_MBOX1,          0x72
    .equ ISP_MBOX2,          0x74
    .equ ISP_MBOX3,          0x76
    .equ ISP_MBOX4,          0x78
    .equ ISP_MBOX5,          0x7A
    .equ ISP_ICR,            0x08
    .equ ISP_ISR,            0x0A
