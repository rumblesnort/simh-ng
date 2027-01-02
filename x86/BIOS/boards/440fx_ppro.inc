; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Board Profile: Intel 440FX / PIIX3 (PR440FX Socket 8 Dual Pentium Pro)
; Clean-room configuration constants for FB-017 modular x86 BIOS.

%define BOARD_ID_NAME           "440FX / PIIX3"
%define BOARD_VENDOR_ID         0x8086
%define BOARD_DEVICE_ID         0x1237
%define BOARD_ISA_BRIDGE_VID    0x8086
%define BOARD_ISA_BRIDGE_DID    0x7000

%define BOARD_CPU_SINGLE_STR    "Pentium Pro 200 (P6)"
%define BOARD_CPU_DUAL_STR      "Dual Pentium Pro 200 (P6)"

; Feature flags
%define BOARD_HAS_OPTROM_SCAN   1
%define BOARD_HAS_CMOS_SETUP    1
%define BOARD_HAS_ACPI2         0
%define BOARD_HAS_E820_GT4G     0

; Option ROM scan window (2 KB-aligned paragraphs, PCI Firmware Spec 2.1)
%define BOARD_OPTROM_START_SEG  0xC000
%define BOARD_OPTROM_END_SEG    0xF000

; MC146818 CMOS NVRAM addresses for Setup Utility
%define BOARD_CMOS_SETUP_SIG    0x3C    ; Magic byte 0xA5 = user Setup valid
%define BOARD_CMOS_BOOT_ORDER   0x3D    ; 0=HDD>CD>FD, 1=CD>HDD>FD, 2=FD>HDD>CD
%define BOARD_CMOS_FLAGS        0x3E    ; bit 0: FASTBOOT (1=enabled, 0=disabled)
%define BOARD_CMOS_SETUP_CKSUM  0x3F    ; 8-bit additive checksum of 0x3C..0x3E
%define BOARD_CMOS_SIG_MAGIC    0xA5
