; turbolaser_hw.inc: DEC AlphaServer 8200 / 8400 (TurboLaser) Hardware Map
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Cited from [TL-TM], [KN8AE-TM], [DWLPB-TM], and [ALPHA-SRM].

    .equ FW_BASE_PA,             0x00010000
    .equ SRM_RESIDENT_PA,        0x00010000
    .equ PAL_CONS_BASE,          0x00010000
    .equ PAL_OSF_BASE,           0x00014000
    .equ PAL_VMS_BASE,           0x0001C000
    .equ HWRPB_PA,               0x00080000
    .equ L1PT_PA,                0x00084000
    .equ L2PT_PA,                0x00086000
    .equ L3_HWRPB_PA,            0x00088000
    .equ L3_BOOT_PA,             0x0008A000
    .equ BITMAP_PA,              0x00090000

    ; Console scratch RAM (below HWRPB 0x80000)
    .equ SRM_CMD_PA,             0x00070000      ; 128-byte command line
    .equ SRM_BOOT_CTRL_PA,       0x000700F0      ; 0=DKA (ISP1020), 1=DKB (53C875)
    .equ SRM_BOOT_TID_PA,        0x000700F8      ; Boot SCSI target ID
    .equ SRM_BOOTBLK_PA,         0x00071000      ; 2 KB sector buffer
    .equ SRM_INQ_BUF_PA,         0x00071800      ; 256-byte SCSI INQUIRY buffer
    .equ SRM_CAP_BUF_PA,         0x00071F00      ; 16-byte READ CAPACITY buffer
    .equ SRM_IOCB_PA,            0x00072000      ; 64-byte ISP1020 IOCB / 53C875 SCRIPTS
    .equ SRM_SYM_MSG_PA,         0x00072400      ; 53C875 MSG_OUT / CDB / STATUS / MSG_IN
    .equ SRM_ENV_BASE_PA,        0x00074000      ; Mutable SRM environment variables
    .equ SRM_ENV_AUTO_PA,        0x00074000      ; auto_action (64B)
    .equ SRM_ENV_BOOTDEV_PA,     0x00074040      ; bootdef_dev (64B)
    .equ SRM_ENV_FLAGS_PA,       0x00074080      ; boot_osflags (64B)
    .equ SRM_ENV_CONS_PA,        0x000740C0      ; console (64B)
    .equ SRM_ENV_OSTYPE_PA,      0x00074100      ; os_type (64B)

    ; HOSTFS MMIO & Scratch Buffers (PA 0x76000..0x76FFF)
    .equ HOSTFS_MMIO_BASE,       0x000000FFE0000000
    .equ HOSTFS_MAGIC_VAL,       0x48463031
    .equ HOSTFS_REQ_PA,          0x00076000
    .equ HOSTFS_PATH_PA,         0x00076100
    .equ HOSTFS_NAME_PA,         0x00076300
    .equ HOSTFS_HDR_PA,          0x00076500
    .equ HOSTFS_RAW_PA,          0x00200000
    .equ HOSTFS_OP_OPEN,         1
    .equ HOSTFS_OP_READ,         2
    .equ HOSTFS_OP_CLOSE,        4
    .equ HOSTFS_OP_READDIR,      6

    ; TurboLaser 40-bit Physical I/O Bases [TL-TM] [KN8AE-TM] [DWLPB-TM]
    .equ DWLPB_H0_SPARSE_MEM,    0x000000FF80000000
    .equ DWLPB_H0_DENSE_MEM,     0x000000FF80800000
    .equ DWLPB_H0_SPARSE_IO,     0x000000FF80C00000
    .equ DWLPB_H0_SPARSE_CFG,    0x000000FF81000000
    .equ DWLPB_H0_DENSE_IO,      0x000000FF81800000
    .equ DWLPB_H0_DENSE_CFG,     0x000000FF81810000
    .equ DWLPB_H0_HPC_CSR,       0x000000FF81900000

    .equ TLSB_NODE_BASE,         0x000000FF88000000
    .equ TLSB_REG_TLDEV,         0x0000
    .equ TLSB_REG_TLINTMASK0,    0x1100
    .equ TLSB_REG_TLINTRSUM0,    0x1180
    .equ TLSB_REG_TLMEMSIZE,     0x1400

    .equ GBUS_BASE,              0x000000FF90000000
    .equ GBUS_UART0_BASE,        0x000000FF91000000
    .equ GBUS_CLOCK_BASE,        0x000000FF92000000
    .equ GBUS_WHAMI_BASE,        0x000000FF93000000
    .equ GBUS_SCM_BASE,          0x000000FF94000000

    ; GBUS UART0 64-byte strided register offsets (reg << 6)
    .equ GBUS_UART_THR,          0x0000
    .equ GBUS_UART_RBR,          0x0000
    .equ GBUS_UART_IER,          0x0040
    .equ GBUS_UART_LCR,          0x00C0
    .equ GBUS_UART_MCR,          0x0100
    .equ GBUS_UART_LSR,          0x0140

    ; DWLPB Hose 0 PCI Device BARs (offset within compact HAE=0x00100000; < 0x08000000)
    .equ ISP_MEM_OFF,            0x00000000      ; PCI MEM 0x00100000 (Slot 1)
    .equ SYM_MEM_OFF,            0x00002000      ; PCI MEM 0x00102000 (Slot 3)
    .equ ISP_HCCR,               0x00C0
    .equ ISP_MBOX0,              0x0070
    .equ ISP_MBOX2,              0x0074
    .equ ISP_MBOX3,              0x0076

    ; Symbios 53C875 register offsets (within SYM_MEM_OFF)
    .equ N8XX_DSTAT,             0x0C
    .equ N8XX_DSP,               0x2C
    .equ N8XX_DIEN,              0x39
    .equ N8XX_SIEN0,             0x40
    .equ N8XX_SIEN1,             0x41
    .equ N8XX_SIST0,             0x42
    .equ N8XX_SIST1,             0x43
