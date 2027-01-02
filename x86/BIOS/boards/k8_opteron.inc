; Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Board Profile: AMD Opteron K8 / AMD-8111 (FB-018 clean-room scaffold)
; Prepares modular BIOS hooks for ACPI 2.0 (RSDP/XSDT/MADT/SRAT) and >4 GB
; INT 15h E820 memory map entries without altering the 440FX default ROM.

%define BOARD_ID_NAME           "K8 Opteron / AMD-8111"
%define BOARD_VENDOR_ID         0x1022
%define BOARD_DEVICE_ID         0x7460
%define BOARD_ISA_BRIDGE_VID    0x1022
%define BOARD_ISA_BRIDGE_DID    0x7468

%define BOARD_CPU_SINGLE_STR    "Opteron (K8 x86-64)"
%define BOARD_CPU_DUAL_STR      "Dual Opteron (K8 x86-64)"

; Feature flags
%define BOARD_HAS_OPTROM_SCAN   1
%define BOARD_HAS_CMOS_SETUP    1
%define BOARD_HAS_ACPI2         1
%define BOARD_HAS_E820_GT4G     1

; Option ROM scan window (2 KB-aligned paragraphs, PCI Firmware Spec 2.1)
%define BOARD_OPTROM_START_SEG  0xC000
%define BOARD_OPTROM_END_SEG    0xF000

; MC146818 CMOS NVRAM addresses for Setup Utility
%define BOARD_CMOS_SETUP_SIG    0x3C
%define BOARD_CMOS_BOOT_ORDER   0x3D
%define BOARD_CMOS_FLAGS        0x3E
%define BOARD_CMOS_SETUP_CKSUM  0x3F
%define BOARD_CMOS_SIG_MAGIC    0xA5

; ACPI 2.0 table hook constants (populated in FB-018 bring-up)
%define BOARD_ACPI_RSDP_REV     2
%define BOARD_ACPI_OEM_ID       "SIMHNG"
%define BOARD_ACPI_HAS_XSDT     1
%define BOARD_ACPI_HAS_MADT     1
%define BOARD_ACPI_HAS_SRAT     1
%define BOARD_ACPI_LAPIC_BASE   0xFEE00000
%define BOARD_ACPI_IOAPIC_BASE  0xFEC00000

; >4 GB INT 15h E820 memory map scaffold constants
%define BOARD_E820_GT4G_BASE_HI 0x00000001
%define BOARD_E820_GT4G_TYPE    1
