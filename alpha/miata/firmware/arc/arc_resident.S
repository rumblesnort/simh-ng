; arc_resident.S: Top-Level Resident Image for Miata ARC Firmware
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Combines 16 KB clean-room Windows NT PALcode (PA 0x008000..0x00BFFF) and
; modular ARC v1.2 firmware (PA 0x020000..0x047FFF) into arc_resident.bin.

        .include "../../../PALcode/include/ev5_ipr.inc"
        .include "../../../PALcode/include/alpha_pal_nt.inc"
        .include "../include/miata_hw.inc"
        .include "arc_defs.inc"

        .text
        .org    0x008000

        ; 0x008000..0x00BFFF: 16 KB Clean-Room EV56 Windows NT PALcode
        .include "../../../PALcode/src/pal_nt.S"

        ; 0x00C000..0x01FFFF: FirmwarePermanent stubs (unused space)
        .org    0x00C000
arc_perm_stub:
        RET     $31, ($26), 1

        ; 0x020000..0x047FFF: FirmwareTemporary ARC v1.2 Firmware
        .org    0x020000
        .include "arc_entry.S"
        .include "arc_pci_vga.S"
        .include "arc_spb_mem.S"
        .include "arc_tree.S"
        .include "arc_console.S"
        .include "arc_block.S"
        .include "arc_iso9660.S"
        .include "arc_fat16.S"
        .include "arc_pecoff.S"
        .include "arc_menu.S"
        .align  3
arc_resident_end:
