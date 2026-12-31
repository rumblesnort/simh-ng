; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
; /*
;  * clipper_hw.inc - DEC AlphaServer ES40 / DS20 / DP264 (Clipper / 21272 Tsunami)
;  * Clean-room hardware constants (44-bit physical address map)
;  */

        ; /* 21272 Tsunami / Typhoon CSR & PCI0 spaces */
        .equ    TSUNAMI_PCHIP0_HI,  0x0801          ; /* 0x00000801.8000.0000 */
        .equ    TSUNAMI_CCHIP_HI,   0x0801          ; /* 0x00000801.A000.0000 */
        .equ    TSUNAMI_IO_HI,      0x0801          ; /* 0x00000801.FC00.0000 */
        .equ    TSUNAMI_CFG_HI,     0x0801          ; /* 0x00000801.FE00.0000 */

        ; /* COM1 (16550A) on ISA/PCI0 I/O at 0x801FC0003F8 */
        .equ    COM1_PORT,          0x3F8
        .equ    UART_THR,           0
        .equ    UART_RBR,           0
        .equ    UART_DLL,           0
        .equ    UART_IER,           1
        .equ    UART_DLM,           1
        .equ    UART_IIR,           2
        .equ    UART_FCR,           2
        .equ    UART_LCR,           3
        .equ    UART_MCR,           4
        .equ    UART_LSR,           5
        .equ    LSR_THRE,           0x20

        ; /* Firmware & HWRPB physical addresses */
        .equ    FW_BASE_PA,         0x00010000
        .equ    PAL_BASE_PA,        0x00020000
        .equ    HWRPB_PA,           0x00080000
        .equ    PCB_PA,             0x00082000
        .equ    L1PT_PA,            0x00084000
        .equ    KERNEL_ENTRY_PA,    0x00400000

        ; /* HWRPB constants ([AARM3] / Linux/Tru64/BSD) */
        .equ    HWRPB_SYS_TYPE,     34              ; /* ST_DEC_TSUNAMI */
        .equ    HWRPB_CPU_TYPE,     8               ; /* EV6 (21264) */

        ; /* Clean-room HOSTFS doorbell [HOSTFS_FIRMWARE_SPEC] §2 */
        .equ    HOSTFS_REG_MAGIC,   0x00
        .equ    HOSTFS_REG_REQ_LO,  0x04
        .equ    HOSTFS_REG_REQ_HI,  0x08
        .equ    HOSTFS_REG_DOOR,    0x0C
        .equ    HOSTFS_OP_OPEN,     1
        .equ    HOSTFS_OP_READ,     2
        .equ    HOSTFS_OP_WRITE,    3
        .equ    HOSTFS_OP_CLOSE,    4
        .equ    HOSTFS_OP_STAT,     5
        .equ    HOSTFS_OP_READDIR,  6
        .equ    HOSTFS_REQ_PA,      0x73000
        .equ    HOSTFS_NAME_PA,     0x73100
        .equ    HOSTFS_PATH_PA,     0x73200
        .equ    HOSTFS_HDR_PA,      0x74000
        .equ    HOSTFS_RAW_PA,      0x200000
