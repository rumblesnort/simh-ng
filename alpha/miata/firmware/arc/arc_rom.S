; arc_rom.S: DEC ROM Header & SROM Relocator for Miata ARC Firmware
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Clean-room DEC Alpha ROM header (EBSDK romhead.h magic 0xEA030001/0x15FCFFFE)
; + SROM copy stub that relocates arc_resident.bin to PA 0x008000 and enters
; arc_srom_entry while preserving SROM handoff registers a0..a5 ($16..$21).

        .text

; 64-byte DEC Alpha Firmware ROM Header
rom_hdr:
        .long   0xEA030001              ; +0x00: ALPHA_ROM_MAGIC0
        .long   0x15FCFFFE              ; +0x04: ALPHA_ROM_MAGIC1
        .long   0x00000040              ; +0x08: Header size (64 bytes)
        .long   0x00000000              ; +0x0C: Checksum (unused by loader)
        .quad   (arc_payload_end - arc_stub_start) ; +0x10: Image size
        .quad   0x0000000000400000      ; +0x18: Destination PA (0x400000)
        .long   0x00000001              ; +0x20: Firmware ID (ARC/AlphaBIOS)
        .long   0x00000000              ; +0x24: Reserved
        .quad   0x0000000000000000      ; +0x28..0x3F
        .quad   0x0000000000000000
        .quad   0x0000000000000000

arc_stub_start:
        ; Running at PA 0x400000 in PALmode with a0..a5 ($16..$21) live.
        BSR     $26, 1f
1:      LDA     $8, (arc_payload_start - 1b)($26)
        HW_LD/PHYS/QUAD $9, (arc_copy_len - 1b)($26)
        ; Destination PA = 0x008000
        LDA     $10, 0x4000($31)
        ADDQ    $10, $10, $10           ; $10 = 0x008000
        BIS     $10, $31, $11           ; save entry PA = 0x008000 + 0x4000 (arc_srom_entry)
2:      BLE     $9, 3f
        HW_LD/PHYS/QUAD $12, 0($8)
        HW_ST/PHYS/QUAD $12, 0($10)
        ADDQ    $8, 8, $8
        ADDQ    $10, 8, $10
        SUBQ    $9, 8, $9
        BR      $31, 2b
3:      MB
        ; arc_srom_entry is at PA 0x020000 (0x008000 + 0x18000)
        LDA     $11, 0x4000($31)
        SLL     $11, 3, $11             ; 0x020000
        JMP     $31, ($11), 0

        .align  3
arc_copy_len:
        .quad   (arc_payload_end - arc_payload_start)
arc_payload_start:
        .incbin "../build/arc_resident.bin"
        .align  3
arc_payload_end:
