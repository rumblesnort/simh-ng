! ofw_tree.S: Clean-room IEEE 1275 Open Firmware device tree (Ultra 5 / sun4u)
!
! Copyright (c) 2026, Richard Fogle
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
!   [OBP3]     OpenBoot 3.x Command Reference Manual (Sun Part Nos. 802-3242 / 802-5837)
!   [US2I]     UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
!
! Node table layout (32 bytes per entry, indexed by id = phandle - 0xF0000000):
!   +0  : phandle        (uint32)
!   +4  : parent_phandle (uint32, 0 for root only)
!   +8  : child_phandle  (uint32, 0 if none)
!   +12 : peer_phandle   (uint32, 0 if none)
!   +16 : name_off       (uint32, relative to ofw_tree_base)
!   +20 : path_off       (uint32, relative to ofw_tree_base)
!   +24 : props_off      (uint32, relative to ofw_tree_base)
!   +28 : nprops         (uint32)
!
! Node IDs match sparc/ultra5/ultra5_prom.c so dynamic hcall fallback
! services share identical phandle values.

    .equ OFW_PH_BASE,   0xF0000000
    .equ OFW_NNODES,    19
    .equ OFW_NODE_SZ,   32
    .equ OFW_PROP_SZ,   16

    .align 8
ofw_tree_base:
ofw_nodes_table:
    ! id 0: / (SUNW,Ultra-5_10)
    .word 0xF0000000, 0x00000000, 0xF0000001, 0x00000000
    .word s_root_name - ofw_tree_base, s_root_path - ofw_tree_base, 0, 0
    ! id 1: /SUNW,UltraSPARC-IIi
    .word 0xF0000001, 0xF0000000, 0x00000000, 0xF0000002
    .word s_cpu_name - ofw_tree_base, s_cpu_path - ofw_tree_base, 0, 0
    ! id 2: /memory
    .word 0xF0000002, 0xF0000000, 0x00000000, 0xF0000003
    .word s_mem_name - ofw_tree_base, s_mem_path - ofw_tree_base, 0, 0
    ! id 3: /virtual-memory
    .word 0xF0000003, 0xF0000000, 0x00000000, 0xF0000004
    .word s_vmem_name - ofw_tree_base, s_vmem_path - ofw_tree_base, 0, 0
    ! id 4: /chosen
    .word 0xF0000004, 0xF0000000, 0x00000000, 0xF0000005
    .word s_chosen_name - ofw_tree_base, s_chosen_path - ofw_tree_base, 0, 0
    ! id 5: /aliases
    .word 0xF0000005, 0xF0000000, 0x00000000, 0xF0000006
    .word s_aliases_name - ofw_tree_base, s_aliases_path - ofw_tree_base, 0, 0
    ! id 6: /options
    .word 0xF0000006, 0xF0000000, 0x00000000, 0xF0000007
    .word s_opts_name - ofw_tree_base, s_opts_path - ofw_tree_base, 0, 0
    ! id 7: /openprom
    .word 0xF0000007, 0xF0000000, 0x00000000, 0xF0000008
    .word s_oprom_name - ofw_tree_base, s_oprom_path - ofw_tree_base, 0, 0
    ! id 8: /pci@1f,0 (Sabre)
    .word 0xF0000008, 0xF0000000, 0xF0000009, 0x00000000
    .word s_pci_name - ofw_tree_base, s_pci_path - ofw_tree_base, 0, 0
    ! id 9: /pci@1f,0/pci@1,1 (Simba B)
    .word 0xF0000009, 0xF0000008, 0xF000000A, 0x00000000
    .word s_pci_name - ofw_tree_base, s_simba_b_path - ofw_tree_base, 0, 0
    ! id 10: /pci@1f,0/pci@1,1/ebus@1
    .word 0xF000000A, 0xF0000009, 0xF000000B, 0xF000000E
    .word s_ebus_name - ofw_tree_base, s_ebus_path - ofw_tree_base, 0, 0
    ! id 11: /pci@1f,0/pci@1,1/ebus@1/eeprom@14,0
    .word 0xF000000B, 0xF000000A, 0x00000000, 0xF000000C
    .word s_eeprom_name - ofw_tree_base, s_eeprom_path - ofw_tree_base, 0, 0
    ! id 12: /pci@1f,0/pci@1,1/ebus@1/se@14,400000
    .word 0xF000000C, 0xF000000A, 0x00000000, 0xF000000D
    .word s_se_name - ofw_tree_base, s_se_path - ofw_tree_base, 0, 0
    ! id 13: /pci@1f,0/pci@1,1/ebus@1/su@14,3062f8
    .word 0xF000000D, 0xF000000A, 0x00000000, 0x00000000
    .word s_su_name - ofw_tree_base, s_su_path - ofw_tree_base, 0, 0
    ! id 14: /pci@1f,0/pci@1,1/ide@3
    .word 0xF000000E, 0xF0000009, 0xF000000F, 0xF0000011
    .word s_ide_name - ofw_tree_base, s_ide_path - ofw_tree_base, 0, 0
    ! id 15: /pci@1f,0/pci@1,1/ide@3/disk
    .word 0xF000000F, 0xF000000E, 0x00000000, 0xF0000010
    .word s_disk_name - ofw_tree_base, s_disk_path - ofw_tree_base, 0, 0
    ! id 16: /pci@1f,0/pci@1,1/ide@3/cdrom
    .word 0xF0000010, 0xF000000E, 0x00000000, 0x00000000
    .word s_cdrom_name - ofw_tree_base, s_cdrom_path - ofw_tree_base, 0, 0
    ! id 17: /pci@1f,0/pci@1,1/network@1,1
    .word 0xF0000011, 0xF0000009, 0x00000000, 0xF0000012
    .word s_net_name - ofw_tree_base, s_net_path - ofw_tree_base, 0, 0
    ! id 18: /pci@1f,0/pci@1,1/SUNW,m64B@2
    .word 0xF0000012, 0xF0000009, 0x00000000, 0x00000000
    .word s_m64_name - ofw_tree_base, s_m64_path - ofw_tree_base, 0, 0

    ! Node name and full path strings
s_root_name:    .asciz "SUNW,Ultra-5_10"
s_root_path:    .asciz "/"
s_cpu_name:     .asciz "SUNW,UltraSPARC-IIi"
s_cpu_path:     .asciz "/SUNW,UltraSPARC-IIi"
s_mem_name:     .asciz "memory"
s_mem_path:     .asciz "/memory"
s_vmem_name:    .asciz "virtual-memory"
s_vmem_path:    .asciz "/virtual-memory"
s_chosen_name:  .asciz "chosen"
s_chosen_path:  .asciz "/chosen"
s_aliases_name: .asciz "aliases"
s_aliases_path: .asciz "/aliases"
s_opts_name:    .asciz "options"
s_opts_path:    .asciz "/options"
s_oprom_name:   .asciz "openprom"
s_oprom_path:   .asciz "/openprom"
s_pci_name:     .asciz "pci"
s_pci_path:     .asciz "/pci@1f,0"
s_simba_b_path: .asciz "/pci@1f,0/pci@1,1"
s_ebus_name:    .asciz "ebus"
s_ebus_path:    .asciz "/pci@1f,0/pci@1,1/ebus@1"
s_eeprom_name:  .asciz "eeprom"
s_eeprom_path:  .asciz "/pci@1f,0/pci@1,1/ebus@1/eeprom@14,0"
s_se_name:      .asciz "se"
s_se_path:      .asciz "/pci@1f,0/pci@1,1/ebus@1/se@14,400000"
s_su_name:      .asciz "su"
s_su_path:      .asciz "/pci@1f,0/pci@1,1/ebus@1/su@14,3062f8"
s_ide_name:     .asciz "ide"
s_ide_path:     .asciz "/pci@1f,0/pci@1,1/ide@3"
s_disk_name:    .asciz "disk"
s_disk_path:    .asciz "/pci@1f,0/pci@1,1/ide@3/disk"
s_cdrom_name:   .asciz "cdrom"
s_cdrom_path:   .asciz "/pci@1f,0/pci@1,1/ide@3/cdrom"
s_net_name:     .asciz "network"
s_net_path:     .asciz "/pci@1f,0/pci@1,1/network@1,1"
s_m64_name:     .asciz "SUNW,m64B"
s_m64_path:     .asciz "/pci@1f,0/pci@1,1/SUNW,m64B@2"

    ! CIF service names handled natively in ofw_cif.S
    .align 4
s_svc_peer:     .asciz "peer"
s_svc_child:    .asciz "child"
s_svc_parent:   .asciz "parent"
s_svc_test:     .asciz "test"

    .align 4
