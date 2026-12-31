; arc_tree.S: ARC v1.2 Hardware Component Tree for Miata (433a/500a/600a)
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Component node layout (32 bytes):
;   +0x00: Class (4B)
;   +0x04: Type (4B)
;   +0x08: Flags (4B)
;   +0x0C: Version (2B), Revision (2B)
;   +0x10: Key (4B)
;   +0x14: AffinityMask (4B)
;   +0x18: ConfigurationDataSize (4B)
;   +0x1C: IdentifierLength (4B)
;   +0x20: Identifier (4B KSEG0 ptr)
;   +0x24: Parent (4B KSEG0 ptr)
;   +0x28: Child (4B KSEG0 ptr)
;   +0x2C: Peer (4B KSEG0 ptr)

.equ COMP_ID_PTR,       0x20
.equ COMP_PARENT,       0x24
.equ COMP_CHILD,        0x28
.equ COMP_PEER,         0x2C

arc_tree_init:
        RET     $31, ($26), 1

arc_get_peer:
        BEQ     $16, 1f
        LDL     $0, COMP_PEER($16)
        RET     $31, ($26), 1
1:      BIS     $31, $31, $0
        RET     $31, ($26), 1

arc_get_child:
        BEQ     $16, 1f
        LDL     $0, COMP_CHILD($16)
        RET     $31, ($26), 1
1:      BSR     $27, 99f
99:     LDQ     $0, (arc_comp_root_va - 99b)($27)
        RET     $31, ($26), 1

arc_get_parent:
        BEQ     $16, 1f
        LDL     $0, COMP_PARENT($16)
        RET     $31, ($26), 1
1:      BIS     $31, $31, $0
        RET     $31, ($26), 1

arc_get_cfg_data:
        BEQ     $16, 2f
        BEQ     $17, 2f
        LDL     $1, 0x18($17)
        CMPEQ   $1, 28, $2
        BEQ     $2, 2f
        BSR     $27, 99f
99:     LDA     $3, (arc_pci_cfg_data - 99b)($27)
        BIS     $16, $31, $4
        LDA     $5, 7($31)
1:      LDL     $1, 0($3)
        STL     $1, 0($4)
        ADDQ    $3, 4, $3
        ADDQ    $4, 4, $4
        SUBQ    $5, 1, $5
        BNE     $5, 1b
        BIS     $31, $31, $0
        RET     $31, ($26), 1
2:      LDA     $0, EINVAL($31)
        RET     $31, ($26), 1

; arc_get_component(CHAR *path) -> PCONFIGURATION_COMPONENT
arc_get_component:
        BEQ     $16, 1f
        BIS     $16, $31, $8
2:      LDBU    $1, 0($8)
        BEQ     $1, 1f
        ; Match "cd" for cdrom
        CMPEQ   $1, 0x63, $2
        BNE     $2, 3f
        CMPEQ   $1, 0x43, $2
        BNE     $2, 3f
        ; Match "di" for disk
        CMPEQ   $1, 0x64, $2
        BNE     $2, 4f
        CMPEQ   $1, 0x44, $2
        BNE     $2, 4f
5:      ADDQ    $8, 1, $8
        BR      $31, 2b
3:      LDBU    $1, 1($8)
        CMPEQ   $1, 0x64, $2
        BNE     $2, 6f
        CMPEQ   $1, 0x44, $2
        BEQ     $2, 5b
6:      BSR     $27, 99f
99:     LDQ     $0, (arc_comp_cdrom_va - 99b)($27)
        RET     $31, ($26), 1
4:      LDBU    $1, 1($8)
        CMPEQ   $1, 0x69, $2
        BNE     $2, 7f
        CMPEQ   $1, 0x49, $2
        BEQ     $2, 5b
7:      BSR     $27, 99f
99:     LDQ     $0, (arc_comp_disk_va - 99b)($27)
        RET     $31, ($26), 1
1:      BSR     $27, 99f
99:     LDQ     $0, (arc_comp_root_va - 99b)($27)
        RET     $31, ($26), 1

        .align  3
arc_comp_root_va:
        .quad   (arc_comp_root | 0xFFFFFFFF80000000)
arc_comp_disk_va:
        .quad   (arc_comp_disk | 0xFFFFFFFF80000000)
arc_comp_cdrom_va:
        .quad   (arc_comp_cdrom | 0xFFFFFFFF80000000)

        .align  2
arc_comp_root:
        .long   0                       ; SystemClass
        .long   0                       ; ARC
        .long   0                       ; Flags
        .long   0x00030001              ; Ver 1, Rev 3
        .long   0                       ; Key
        .long   1                       ; Affinity
        .long   0                       ; CfgDataSize
        .long   11                      ; IdentifierLength
        .long   (str_root_id | 0x80000000)
        .long   0                       ; Parent
        .long   (arc_comp_cpu | 0x80000000)
        .long   0                       ; Peer

arc_comp_cpu:
        .long   1                       ; ProcessorClass
        .long   1                       ; CentralProcessor
        .long   0
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   10
        .long   (str_cpu_id | 0x80000000)
        .long   (arc_comp_root | 0x80000000)
        .long   (arc_comp_fpu | 0x80000000)
        .long   (arc_comp_scsi | 0x80000000)

arc_comp_fpu:
        .long   1                       ; ProcessorClass
        .long   2                       ; FloatingPointProcessor
        .long   0
        .long   0x00030001
        .long   0
        .long   1
        .long   0
        .long   10
        .long   (str_cpu_id | 0x80000000)
        .long   (arc_comp_cpu | 0x80000000)
        .long   0
        .long   (arc_comp_icache | 0x80000000)

arc_comp_icache:
        .long   2                       ; CacheClass
        .long   3                       ; PrimaryIcache
        .long   0
        .long   0x00030001
        .long   0x01050001              ; 8KB, 32B line, 1-line refill
        .long   1
        .long   0
        .long   0
        .long   0
        .long   (arc_comp_cpu | 0x80000000)
        .long   0
        .long   (arc_comp_dcache | 0x80000000)

arc_comp_dcache:
        .long   2                       ; CacheClass
        .long   4                       ; PrimaryDcache
        .long   0
        .long   0x00030001
        .long   0x01050001              ; 8KB, 32B line, 1-line refill
        .long   1
        .long   0
        .long   0
        .long   0
        .long   (arc_comp_cpu | 0x80000000)
        .long   0
        .long   (arc_comp_scache | 0x80000000)

arc_comp_scache:
        .long   2                       ; CacheClass
        .long   7                       ; SecondaryCache
        .long   0
        .long   0x00030001
        .long   0x01060005              ; 128KB, 64B line, 1-line refill
        .long   1
        .long   0
        .long   0
        .long   0
        .long   (arc_comp_cpu | 0x80000000)
        .long   0
        .long   0

arc_comp_scsi:
        .long   3                       ; AdapterClass
        .long   10                      ; ScsiAdapter
        .long   0
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   9
        .long   (str_scsi_id | 0x80000000)
        .long   (arc_comp_root | 0x80000000)
        .long   (arc_comp_disk | 0x80000000)
        .long   (arc_comp_multi | 0x80000000)

arc_comp_disk:
        .long   4                       ; ControllerClass
        .long   13                      ; DiskController
        .long   0x14                    ; Input | Output
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   10
        .long   (str_scsi_disk | 0x80000000)
        .long   (arc_comp_scsi | 0x80000000)
        .long   (arc_comp_diskp | 0x80000000)
        .long   (arc_comp_cdrom | 0x80000000)

arc_comp_diskp:
        .long   5                       ; PeripheralClass
        .long   25                      ; DiskPeripheral
        .long   0x14
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   10
        .long   (str_scsi_disk | 0x80000000)
        .long   (arc_comp_disk | 0x80000000)
        .long   0
        .long   0

arc_comp_cdrom:
        .long   4                       ; ControllerClass
        .long   15                      ; CdromController
        .long   0x04                    ; ReadOnly | Input
        .long   0x00020001
        .long   4
        .long   1
        .long   0
        .long   11
        .long   (str_scsi_cd | 0x80000000)
        .long   (arc_comp_scsi | 0x80000000)
        .long   (arc_comp_cdromp | 0x80000000)
        .long   0

arc_comp_cdromp:
        .long   5                       ; PeripheralClass
        .long   26                      ; FloppyDiskPeripheral
        .long   0x04
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   11
        .long   (str_scsi_cd | 0x80000000)
        .long   (arc_comp_cdrom | 0x80000000)
        .long   0
        .long   0

arc_comp_multi:
        .long   3                       ; AdapterClass
        .long   12                      ; MultiFunctionAdapter
        .long   0
        .long   0x00020001
        .long   0                       ; Key = 0 (multi(0) ISA console/video/kbd)
        .long   1
        .long   0
        .long   3
        .long   (str_isa_id | 0x80000000)
        .long   (arc_comp_root | 0x80000000)
        .long   (arc_comp_vga | 0x80000000)
        .long   (arc_comp_pcibios | 0x80000000)

arc_comp_vga:
        .long   4                       ; ControllerClass
        .long   19                      ; DisplayController
        .long   0x10                    ; Output
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   3
        .long   (str_vga_id | 0x80000000)
        .long   (arc_comp_multi | 0x80000000)
        .long   (arc_comp_mon | 0x80000000)
        .long   (arc_comp_kbd | 0x80000000)

arc_comp_mon:
        .long   5                       ; PeripheralClass
        .long   29                      ; MonitorPeripheral
        .long   0x10
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   3
        .long   (str_vga_id | 0x80000000)
        .long   (arc_comp_vga | 0x80000000)
        .long   0
        .long   0

arc_comp_kbd:
        .long   4                       ; ControllerClass
        .long   22                      ; KeyboardController
        .long   0x04                    ; Input
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   7
        .long   (str_kbd_id | 0x80000000)
        .long   (arc_comp_multi | 0x80000000)
        .long   (arc_comp_kbdp | 0x80000000)
        .long   (arc_comp_ptr | 0x80000000)

arc_comp_kbdp:
        .long   5                       ; PeripheralClass
        .long   32                      ; KeyboardPeripheral
        .long   0x04
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   7
        .long   (str_kbd_id | 0x80000000)
        .long   (arc_comp_kbd | 0x80000000)
        .long   0
        .long   0

arc_comp_ptr:
        .long   4                       ; ControllerClass
        .long   21                      ; PointerController
        .long   0x04                    ; Input
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   9
        .long   (str_ptr_id | 0x80000000)
        .long   (arc_comp_multi | 0x80000000)
        .long   (arc_comp_ptrp | 0x80000000)
        .long   0

arc_comp_ptrp:
        .long   5                       ; PeripheralClass
        .long   31                      ; PointerPeripheral
        .long   0x04
        .long   0x00020001
        .long   0
        .long   1
        .long   0
        .long   9
        .long   (str_ptr_id | 0x80000000)
        .long   (arc_comp_ptr | 0x80000000)
        .long   0
        .long   0

; Windows NT 4.0 Alpha HAL (HALEB164.DLL) discovers PCI buses by calling
; KeFindConfigurationEntry(AdapterClass, MultiFunctionAdapter, &Key) for
; Key = 0, 1, ... and matching Identifier == "PCI". Key must therefore be
; unique across MultiFunctionAdapter peers (Key = 1 here, distinct from
; ISA Key = 0). Leaving ConfigurationDataSize = 0 instructs the Alpha HAL
; to assign PCI Bus 0 and probe all 32 slots directly (a non-zero length is
; interpreted as a 48-byte Alpha PCI bus descriptor, not an x86
; CM_PARTIAL_RESOURCE_LIST / PCI_REGISTRY_INFO block).
arc_comp_pcibios:
        .long   3                       ; AdapterClass
        .long   12                      ; MultiFunctionAdapter
        .long   0
        .long   0x00030001              ; Ver 1, Rev 3
        .long   1                       ; Key = 1 (unique MultiFunctionAdapter peer key)
        .long   1
        .long   0                       ; CfgDataSize = 0 (probe PCI Bus 0 directly)
        .long   3
        .long   (str_pci_id | 0x80000000)
        .long   (arc_comp_root | 0x80000000)
        .long   0
        .long   0

arc_pci_cfg_data:
        .long   0x00000000              ; CM_PARTIAL_RESOURCE_LIST: Version=0, Revision=0
        .long   1                       ; Count = 1
        .long   0x00000005              ; Type=5 (CmResourceTypeDeviceSpecific)
        .long   4                       ; DataSize = sizeof(PCI_REGISTRY_INFO) = 4
        .long   0                       ; Reserved1
        .long   0                       ; Reserved2
        .long   0x01010102              ; PCI_REGISTRY_INFO: Major=2, Minor=1, NoBuses=1, Mech=1

str_root_id:    .asciz "DEC-10EB164"
                .align  2
str_cpu_id:     .asciz "DEC-221164"
                .align  2
str_scsi_id:    .asciz "QLISP1020"
                .align  2
str_scsi_disk:  .asciz "SCSI Disk0"
                .align  2
str_scsi_cd:    .asciz "SCSI CDROM4"
                .align  2
str_isa_id:     .asciz "ISA"
                .align  2
str_vga_id:     .asciz "VGA"
                .align  2
str_kbd_id:     .asciz "101-KEY"
                .align  2
str_ptr_id:     .asciz "PS2 MOUSE"
                .align  2
str_pci_id:     .asciz "PCI"
                .align  2
str_pcibios_id: .asciz "PCI BIOS"
                .align  2
