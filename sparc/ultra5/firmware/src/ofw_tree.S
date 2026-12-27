! ofw_tree.S: Clean-room IEEE 1275 Open Firmware device tree (Ultra 5 / sun4u)
!
! Copyright (c) 2026, Richard Fogle
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
!   [OBP3]     OpenBoot 3.x Command Reference Manual (Sun Part Nos. 802-3242 / 802-5837)
!   [US2I]     UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
!   [SIMBA]    Sun STP2003QFP PCIO / Simba PCI Bridge Specifications
!   [PCI0646]  CMD Technology PCI0646 Ultra DMA IDE Controller Datasheet
!   [M48T59]   STMicroelectronics M48T59 Timekeeper SRAM Datasheet
!   [SAB82532] Siemens SAB 82532 Enhanced Serial Communication Controller Datasheet
!   [ATYM64]   ATI 3D RAGE II+ / Mach64 Register Reference
!
! Node table layout (32 bytes per entry, indexed by id = phandle - 0xF0000000):
!   +0  : phandle        (uint32)
!   +4  : parent_phandle (uint32, 0 for root only)
!   +8  : child_phandle  (uint32, 0 if none)
!   +12 : peer_phandle   (uint32, 0 if none)
!   +16 : name_off       (uint32, relative to ofw_tree_base)
!   +20 : path_off       (uint32, relative to ofw_tree_base)
!   +24 : props_off      (uint32, relative to ofw_tree_base; 0 = dynamic host fallback)
!   +28 : nprops         (uint32; 0 = dynamic host fallback)
!
! Property entry layout (16 bytes per entry):
!   +0  : name_off       (uint32, relative to ofw_tree_base)
!   +4  : val_off        (uint32, relative to ofw_tree_base; 0 if val_len == 0)
!   +8  : val_len        (uint32, byte length of value)
!   +12 : reserved       (uint32, 0)
!
! Dynamic nodes (/memory, /virtual-memory, /chosen, /options) intentionally leave
! props_off=0 / nprops=0 so getprop/getproplen/nextprop fall back to host hcall 1
! for runtime RAM sizing, bootargs/bootpath, TLB translations, and setprop state.

    .equ OFW_PH_BASE,       0xF0000000
    .equ OFW_NNODES,        22
    .equ OFW_NODE_SZ,       32
    .equ OFW_NODES_BYTES,   704
    .equ OFW_PROP_SZ,       16
    .equ OFW_ALIASES_BYTES, 72

    .align 8
ofw_tree_base:
ofw_nodes_table:
    ! id 0: / (SUNW,Ultra-5_10)
    .word 0xF0000000, 0x00000000, 0xF0000001, 0x00000000
    .word s_root_name - ofw_tree_base, s_root_path - ofw_tree_base
    .word props_root - ofw_tree_base, 11
    ! id 1: /SUNW,UltraSPARC-IIi
    .word 0xF0000001, 0xF0000000, 0x00000000, 0xF0000002
    .word s_cpu_name - ofw_tree_base, s_cpu_path - ofw_tree_base
    .word props_cpu - ofw_tree_base, 18
    ! id 2: /memory (dynamic: RAM size & available ranges)
    .word 0xF0000002, 0xF0000000, 0x00000000, 0xF0000003
    .word s_mem_name - ofw_tree_base, s_mem_path - ofw_tree_base, 0, 0
    ! id 3: /virtual-memory (dynamic: available & translations)
    .word 0xF0000003, 0xF0000000, 0x00000000, 0xF0000004
    .word s_vmem_name - ofw_tree_base, s_vmem_path - ofw_tree_base, 0, 0
    ! id 4: /chosen (dynamic: bootargs, bootpath, ihandles, initrd)
    .word 0xF0000004, 0xF0000000, 0x00000000, 0xF0000005
    .word s_chosen_name - ofw_tree_base, s_chosen_path - ofw_tree_base, 0, 0
    ! id 5: /aliases
    .word 0xF0000005, 0xF0000000, 0x00000000, 0xF0000006
    .word s_aliases_name - ofw_tree_base, s_aliases_path - ofw_tree_base
    .word props_aliases - ofw_tree_base, 10
    ! id 6: /options (dynamic: setprop mutable NVRAM options)
    .word 0xF0000006, 0xF0000000, 0x00000000, 0xF0000007
    .word s_opts_name - ofw_tree_base, s_opts_path - ofw_tree_base, 0, 0
    ! id 7: /openprom
    .word 0xF0000007, 0xF0000000, 0x00000000, 0xF0000008
    .word s_oprom_name - ofw_tree_base, s_oprom_path - ofw_tree_base
    .word props_openprom - ofw_tree_base, 3
    ! id 8: /pci@1f,0 (Sabre; peer is /hostfs, patched via cif_ramdisk_ph if /ramdisk-root exists)
    .word 0xF0000008, 0xF0000000, 0xF0000009, 0xF0000013
    .word s_pci_name - ofw_tree_base, s_pci_path - ofw_tree_base
    .word props_sabre - ofw_tree_base, 16
    ! id 9: /pci@1f,0/pci@1,1 (Simba B)
    .word 0xF0000009, 0xF0000008, 0xF000000A, 0x00000000
    .word s_pci_name - ofw_tree_base, s_simba_b_path - ofw_tree_base
    .word props_simba_b - ofw_tree_base, 15
    ! id 10: /pci@1f,0/pci@1,1/ebus@1 (EBus2)
    .word 0xF000000A, 0xF0000009, 0xF000000B, 0xF000000E
    .word s_ebus_name - ofw_tree_base, s_ebus_path - ofw_tree_base
    .word props_ebus - ofw_tree_base, 14
    ! id 11: /pci@1f,0/pci@1,1/ebus@1/eeprom@14,0 (MK48T59)
    .word 0xF000000B, 0xF000000A, 0x00000000, 0xF000000C
    .word s_eeprom_name - ofw_tree_base, s_eeprom_path - ofw_tree_base
    .word props_eeprom - ofw_tree_base, 4
    ! id 12: /pci@1f,0/pci@1,1/ebus@1/se@14,400000 (SAB 82532)
    .word 0xF000000C, 0xF000000A, 0x00000000, 0xF000000D
    .word s_se_name - ofw_tree_base, s_se_path - ofw_tree_base
    .word props_se - ofw_tree_base, 7
    ! id 13: /pci@1f,0/pci@1,1/ebus@1/su@14,3062f8 (NS87317 UART, mouse)
    .word 0xF000000D, 0xF000000A, 0x00000000, 0xF0000014
    .word s_su_name - ofw_tree_base, s_su_path - ofw_tree_base
    .word props_su - ofw_tree_base, 5
    ! id 14: /pci@1f,0/pci@1,1/ide@3 (CMD PCI0646)
    .word 0xF000000E, 0xF0000009, 0xF000000F, 0xF0000011
    .word s_ide_name - ofw_tree_base, s_ide_path - ofw_tree_base
    .word props_ide - ofw_tree_base, 12
    ! id 15: /pci@1f,0/pci@1,1/ide@3/disk
    .word 0xF000000F, 0xF000000E, 0x00000000, 0xF0000010
    .word s_disk_name - ofw_tree_base, s_disk_path - ofw_tree_base
    .word props_disk - ofw_tree_base, 7
    ! id 16: /pci@1f,0/pci@1,1/ide@3/cdrom
    .word 0xF0000010, 0xF000000E, 0x00000000, 0x00000000
    .word s_cdrom_name - ofw_tree_base, s_cdrom_path - ofw_tree_base
    .word props_cdrom - ofw_tree_base, 7
    ! id 17: /pci@1f,0/pci@1,1/network@1,1 (SUNW,hme)
    .word 0xF0000011, 0xF0000009, 0x00000000, 0xF0000012
    .word s_net_name - ofw_tree_base, s_net_path - ofw_tree_base
    .word props_net - ofw_tree_base, 15
    ! id 18: /pci@1f,0/pci@1,1/SUNW,m64B@2 (ATI Mach64)
    .word 0xF0000012, 0xF0000009, 0x00000000, 0x00000000
    .word s_m64_name - ofw_tree_base, s_m64_path - ofw_tree_base
    .word props_m64 - ofw_tree_base, 16
    ! id 19: /hostfs (simh-ng Tier 1 clean-room HostFS)
    .word 0xF0000013, 0xF0000000, 0x00000000, 0x00000000
    .word s_hostfs_name - ofw_tree_base, s_hostfs_path - ofw_tree_base
    .word props_hostfs - ofw_tree_base, 4
    ! id 20: /pci@1f,0/pci@1,1/ebus@1/su@14,3083f8 (NS87317 UART, keyboard)
    .word 0xF0000014, 0xF000000A, 0x00000000, 0xF0000015
    .word s_su_name - ofw_tree_base, s_su_kbd_path - ofw_tree_base
    .word props_su_kbd - ofw_tree_base, 5
    ! id 21: /pci@1f,0/pci@1,1/ebus@1/SUNW,CS4231@14,200000 (CS4231A audio)
    .word 0xF0000015, 0xF000000A, 0x00000000, 0x00000000
    .word s_cs_name - ofw_tree_base, s_cs_path - ofw_tree_base
    .word props_cs - ofw_tree_base, 5

! ==================== Per-Node Static Property Tables ====================
    .align 4

! id 0: / (11 properties)
props_root:
    .word pn_name - ofw_tree_base,            s_root_name - ofw_tree_base,       s_root_name_end - s_root_name, 0
    .word pn_compatible - ofw_tree_base,      s_root_name - ofw_tree_base,       s_root_name_end - s_root_name, 0
    .word pn_model - ofw_tree_base,           v_root_model - ofw_tree_base,      v_root_model_end - v_root_model, 0
    .word pn_device_type - ofw_tree_base,     v_upa - ofw_tree_base,             v_upa_end - v_upa, 0
    .word pn_addr_cells - ofw_tree_base,      v_u32_2 - ofw_tree_base,           4, 0
    .word pn_size_cells - ofw_tree_base,      v_u32_2 - ofw_tree_base,           4, 0
    .word pn_clock_freq - ofw_tree_base,      v_clk_333m - ofw_tree_base,        4, 0
    .word pn_upa_portid - ofw_tree_base,      v_u32_0 - ofw_tree_base,           4, 0
    .word pn_banner_name - ofw_tree_base,     v_banner - ofw_tree_base,          v_banner_end - v_banner, 0
    ! OS QUIRK (Solaris 11 sun4u): mlsetup() checks boot-s11-unsupported on US-IIi
    .word pn_boot_s11_unsup - ofw_tree_base,  0,                                 0, 0
    .word pn_idprom - ofw_tree_base,          v_idprom - ofw_tree_base,          32, 0
    .word 0

! id 1: /SUNW,UltraSPARC-IIi (18 properties)
props_cpu:
    .word pn_name - ofw_tree_base,            s_cpu_name - ofw_tree_base,        s_cpu_name_end - s_cpu_name, 0
    .word pn_device_type - ofw_tree_base,     v_cpu - ofw_tree_base,             v_cpu_end - v_cpu, 0
    .word pn_upa_portid - ofw_tree_base,      v_u32_0 - ofw_tree_base,           4, 0
    .word pn_clock_freq - ofw_tree_base,      v_clk_333m - ofw_tree_base,        4, 0
    .word pn_dc_size - ofw_tree_base,         v_u32_16k - ofw_tree_base,         4, 0
    .word pn_dc_line - ofw_tree_base,         v_u32_32 - ofw_tree_base,          4, 0
    .word pn_dc_assoc - ofw_tree_base,        v_u32_1 - ofw_tree_base,           4, 0
    .word pn_ic_size - ofw_tree_base,         v_u32_16k - ofw_tree_base,         4, 0
    .word pn_ic_line - ofw_tree_base,         v_u32_32 - ofw_tree_base,          4, 0
    .word pn_ic_assoc - ofw_tree_base,        v_u32_2 - ofw_tree_base,           4, 0
    .word pn_ec_size - ofw_tree_base,         v_u32_256k - ofw_tree_base,        4, 0
    .word pn_ec_line - ofw_tree_base,         v_u32_64 - ofw_tree_base,          4, 0
    .word pn_ec_assoc - ofw_tree_base,        v_u32_1 - ofw_tree_base,           4, 0
    .word pn_itlb_ent - ofw_tree_base,        v_u32_64 - ofw_tree_base,          4, 0
    .word pn_dtlb_ent - ofw_tree_base,        v_u32_64 - ofw_tree_base,          4, 0
    .word pn_sparc_ver - ofw_tree_base,       v_u32_9 - ofw_tree_base,           4, 0
    .word pn_impl_num - ofw_tree_base,        v_u32_0x12 - ofw_tree_base,        4, 0
    .word pn_mask_num - ofw_tree_base,        v_u32_0x13 - ofw_tree_base,        4, 0
    .word 0

! id 5: /aliases (10 properties)
props_aliases:
    .word pn_name - ofw_tree_base,            s_aliases_name - ofw_tree_base,    s_aliases_name_end - s_aliases_name, 0
    .word s_al_ttya - ofw_tree_base,          v_al_ttya - ofw_tree_base,         v_al_ttya_end - v_al_ttya, 0
    .word s_al_ttyb - ofw_tree_base,          v_al_ttyb - ofw_tree_base,         v_al_ttyb_end - v_al_ttyb, 0
    .word s_al_disk - ofw_tree_base,          v_al_disk - ofw_tree_base,         v_al_disk_end - v_al_disk, 0
    .word s_al_cdrom - ofw_tree_base,         v_al_cdrom - ofw_tree_base,        v_al_cdrom_end - v_al_cdrom, 0
    .word s_al_net - ofw_tree_base,           s_net_path - ofw_tree_base,        s_net_path_end - s_net_path, 0
    .word s_al_screen - ofw_tree_base,        s_m64_path - ofw_tree_base,        s_m64_path_end - s_m64_path, 0
    .word s_al_host - ofw_tree_base,          s_hostfs_path - ofw_tree_base,     s_hostfs_path_end - s_hostfs_path, 0
    .word s_al_kbd - ofw_tree_base,           s_su_kbd_path - ofw_tree_base,     s_su_kbd_path_end - s_su_kbd_path, 0
    .word s_al_mouse - ofw_tree_base,         s_su_path - ofw_tree_base,         s_su_path_end - s_su_path, 0
    .word 0

! id 19: /hostfs (4 properties)
props_hostfs:
    .word pn_name - ofw_tree_base,            s_hostfs_name - ofw_tree_base,     s_hostfs_name_end - s_hostfs_name, 0
    .word pn_device_type - ofw_tree_base,     s_hostfs_name - ofw_tree_base,     s_hostfs_name_end - s_hostfs_name, 0
    .word pn_compatible - ofw_tree_base,      v_hostfs_compat - ofw_tree_base,   v_hostfs_compat_end - v_hostfs_compat, 0
    .word pn_reg - ofw_tree_base,             v_hostfs_reg - ofw_tree_base,      12, 0
    .word 0

! id 7: /openprom (3 properties)
props_openprom:
    .word pn_name - ofw_tree_base,            s_oprom_name - ofw_tree_base,      s_oprom_name_end - s_oprom_name, 0
    .word pn_model - ofw_tree_base,           v_oprom_model - ofw_tree_base,     v_oprom_model_end - v_oprom_model, 0
    .word pn_aligned_alloc - ofw_tree_base,   0,                                 0, 0
    .word 0

! id 8: /pci@1f,0 Sabre (16 properties)
props_sabre:
    .word pn_name - ofw_tree_base,            s_pci_name - ofw_tree_base,        s_pci_name_end - s_pci_name, 0
    .word pn_device_type - ofw_tree_base,     s_pci_name - ofw_tree_base,        s_pci_name_end - s_pci_name, 0
    .word pn_compatible - ofw_tree_base,      v_sabre_compat - ofw_tree_base,    v_sabre_compat_end - v_sabre_compat, 0
    .word pn_model - ofw_tree_base,           v_sabre_model - ofw_tree_base,     v_sabre_model_end - v_sabre_model, 0
    .word pn_addr_cells - ofw_tree_base,      v_u32_3 - ofw_tree_base,           4, 0
    .word pn_size_cells - ofw_tree_base,      v_u32_2 - ofw_tree_base,           4, 0
    .word pn_intr_cells - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word pn_upa_portid - ofw_tree_base,      v_u32_0x1f - ofw_tree_base,        4, 0
    .word pn_clock_freq - ofw_tree_base,      v_clk_33m - ofw_tree_base,         4, 0
    .word pn_no_stream - ofw_tree_base,       0,                                 0, 0
    .word pn_bus_range - ofw_tree_base,       v_sabre_busr - ofw_tree_base,      8, 0
    .word pn_virtual_dma - ofw_tree_base,     v_sabre_vdma - ofw_tree_base,      8, 0
    .word pn_reg - ofw_tree_base,             v_sabre_reg - ofw_tree_base,       48, 0
    .word pn_ranges - ofw_tree_base,          v_sabre_ranges - ofw_tree_base,    84, 0
    .word pn_available - ofw_tree_base,       v_sabre_avail - ofw_tree_base,     40, 0
    .word pn_interrupts - ofw_tree_base,      v_sabre_ints - ofw_tree_base,      16, 0
    .word 0

! id 9: /pci@1f,0/pci@1,1 Simba B (15 properties)
props_simba_b:
    .word pn_name - ofw_tree_base,            s_pci_name - ofw_tree_base,        s_pci_name_end - s_pci_name, 0
    .word pn_device_type - ofw_tree_base,     s_pci_name - ofw_tree_base,        s_pci_name_end - s_pci_name, 0
    .word pn_compatible - ofw_tree_base,      v_simba_compat - ofw_tree_base,    v_simba_compat_end - v_simba_compat, 0
    .word pn_vendor_id - ofw_tree_base,       v_vid_sun - ofw_tree_base,         4, 0
    .word pn_device_id - ofw_tree_base,       v_did_simba - ofw_tree_base,       4, 0
    .word pn_rev_id - ofw_tree_base,          v_u32_0x13 - ofw_tree_base,        4, 0
    .word pn_class_code - ofw_tree_base,      v_cls_simba - ofw_tree_base,       4, 0
    .word pn_addr_cells - ofw_tree_base,      v_u32_3 - ofw_tree_base,           4, 0
    .word pn_size_cells - ofw_tree_base,      v_u32_2 - ofw_tree_base,           4, 0
    .word pn_intr_cells - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word pn_reg - ofw_tree_base,             v_simba_reg - ofw_tree_base,       20, 0
    .word pn_bus_range - ofw_tree_base,       v_simba_busr - ofw_tree_base,      8, 0
    .word pn_ranges - ofw_tree_base,          v_simba_ranges - ofw_tree_base,    64, 0
    .word pn_imap_mask - ofw_tree_base,       v_simba_imask - ofw_tree_base,     16, 0
    .word pn_imap - ofw_tree_base,            v_simba_imap - ofw_tree_base,      72, 0
    .word 0

! id 10: /pci@1f,0/pci@1,1/ebus@1 (14 properties)
props_ebus:
    .word pn_name - ofw_tree_base,            s_ebus_name - ofw_tree_base,       s_ebus_name_end - s_ebus_name, 0
    .word pn_compatible - ofw_tree_base,      v_ebus_compat - ofw_tree_base,     v_ebus_compat_end - v_ebus_compat, 0
    .word pn_vendor_id - ofw_tree_base,       v_vid_sun - ofw_tree_base,         4, 0
    .word pn_device_id - ofw_tree_base,       v_did_ebus - ofw_tree_base,        4, 0
    .word pn_rev_id - ofw_tree_base,          v_u32_1 - ofw_tree_base,           4, 0
    .word pn_class_code - ofw_tree_base,      v_cls_ebus - ofw_tree_base,        4, 0
    .word pn_addr_cells - ofw_tree_base,      v_u32_2 - ofw_tree_base,           4, 0
    .word pn_size_cells - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word pn_intr_cells - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word pn_reg - ofw_tree_base,             v_ebus_reg - ofw_tree_base,        60, 0
    .word pn_assigned_addr - ofw_tree_base,   v_ebus_aa - ofw_tree_base,         40, 0
    .word pn_ranges - ofw_tree_base,          v_ebus_ranges - ofw_tree_base,     48, 0
    .word pn_imap_mask - ofw_tree_base,       v_ebus_imask - ofw_tree_base,      12, 0
    .word pn_imap - ofw_tree_base,            v_ebus_imap - ofw_tree_base,       100, 0
    .word 0

! id 11: /pci@1f,0/pci@1,1/ebus@1/eeprom@14,0 (4 properties)
props_eeprom:
    .word pn_name - ofw_tree_base,            s_eeprom_name - ofw_tree_base,     s_eeprom_name_end - s_eeprom_name, 0
    .word pn_model - ofw_tree_base,           v_eep_model - ofw_tree_base,       v_eep_model_end - v_eep_model, 0
    .word pn_address - ofw_tree_base,         v_eep_va - ofw_tree_base,          4, 0
    .word pn_reg - ofw_tree_base,             v_eep_reg - ofw_tree_base,         12, 0
    .word 0

! id 12: /pci@1f,0/pci@1,1/ebus@1/se@14,400000 (7 properties)
props_se:
    .word pn_name - ofw_tree_base,            s_se_name - ofw_tree_base,         s_se_name_end - s_se_name, 0
    .word pn_device_type - ofw_tree_base,     v_serial - ofw_tree_base,          v_serial_end - v_serial, 0
    .word pn_compatible - ofw_tree_base,      v_se_compat - ofw_tree_base,       v_se_compat_end - v_se_compat, 0
    .word pn_reg - ofw_tree_base,             v_se_reg - ofw_tree_base,          12, 0
    .word pn_interrupts - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word pn_porta_ign_cd - ofw_tree_base,    0,                                 0, 0
    .word pn_portb_ign_cd - ofw_tree_base,    0,                                 0, 0
    .word 0

! id 13: /pci@1f,0/pci@1,1/ebus@1/su@14,3062f8 (5 properties, mouse)
props_su:
    .word pn_name - ofw_tree_base,            s_su_name - ofw_tree_base,         s_su_name_end - s_su_name, 0
    .word pn_device_type - ofw_tree_base,     v_serial - ofw_tree_base,          v_serial_end - v_serial, 0
    .word pn_reg - ofw_tree_base,             v_su_reg - ofw_tree_base,          12, 0
    .word pn_interrupts - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word s_al_mouse - ofw_tree_base,         0,                                 0, 0
    .word 0

! id 20: /pci@1f,0/pci@1,1/ebus@1/su@14,3083f8 (5 properties, keyboard)
props_su_kbd:
    .word pn_name - ofw_tree_base,            s_su_name - ofw_tree_base,         s_su_name_end - s_su_name, 0
    .word pn_device_type - ofw_tree_base,     v_serial - ofw_tree_base,          v_serial_end - v_serial, 0
    .word pn_reg - ofw_tree_base,             v_su_kbd_reg - ofw_tree_base,      12, 0
    .word pn_interrupts - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word s_al_kbd - ofw_tree_base,           0,                                 0, 0
    .word 0

! id 21: /pci@1f,0/pci@1,1/ebus@1/SUNW,CS4231@14,200000 (5 properties, audio)
props_cs:
    .word pn_name - ofw_tree_base,            s_cs_name - ofw_tree_base,         s_cs_name_end - s_cs_name, 0
    .word pn_compatible - ofw_tree_base,      s_cs_name - ofw_tree_base,         s_cs_name_end - s_cs_name, 0
    .word pn_dma_model - ofw_tree_base,       s_eb2 - ofw_tree_base,             s_eb2_end - s_eb2, 0
    .word pn_reg - ofw_tree_base,             v_cs_reg - ofw_tree_base,          48, 0
    .word pn_interrupts - ofw_tree_base,      v_cs_irq - ofw_tree_base,          8, 0
    .word 0

! id 14: /pci@1f,0/pci@1,1/ide@3 (12 properties)
props_ide:
    .word pn_name - ofw_tree_base,            s_ide_name - ofw_tree_base,        s_ide_name_end - s_ide_name, 0
    .word pn_device_type - ofw_tree_base,     s_ide_name - ofw_tree_base,        s_ide_name_end - s_ide_name, 0
    .word pn_compatible - ofw_tree_base,      v_ide_compat - ofw_tree_base,      v_ide_compat_end - v_ide_compat, 0
    .word pn_vendor_id - ofw_tree_base,       v_vid_cmd - ofw_tree_base,         4, 0
    .word pn_device_id - ofw_tree_base,       v_did_cmd646 - ofw_tree_base,      4, 0
    .word pn_rev_id - ofw_tree_base,          v_u32_3 - ofw_tree_base,           4, 0
    .word pn_class_code - ofw_tree_base,      v_cls_ide - ofw_tree_base,         4, 0
    .word pn_addr_cells - ofw_tree_base,      v_u32_2 - ofw_tree_base,           4, 0
    .word pn_size_cells - ofw_tree_base,      v_u32_0 - ofw_tree_base,           4, 0
    .word pn_reg - ofw_tree_base,             v_ide_reg - ofw_tree_base,         120, 0
    .word pn_assigned_addr - ofw_tree_base,   v_ide_aa - ofw_tree_base,          100, 0
    .word pn_interrupts - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word 0

! id 15: /pci@1f,0/pci@1,1/ide@3/disk (7 properties)
props_disk:
    .word pn_name - ofw_tree_base,            s_disk_name - ofw_tree_base,       s_disk_name_end - s_disk_name, 0
    .word pn_device_type - ofw_tree_base,     v_block - ofw_tree_base,           v_block_end - v_block, 0
    ! OS QUIRK (Solaris 8): Solaris DDI binds Ultra 5 uata disk OBP node to dad
    .word pn_compatible - ofw_tree_base,      v_dad - ofw_tree_base,             v_dad_end - v_dad, 0
    .word pn_class_prop - ofw_tree_base,      v_dada - ofw_tree_base,            v_dada_end - v_dada, 0
    .word pn_target - ofw_tree_base,          v_u32_0 - ofw_tree_base,           4, 0
    .word pn_lun - ofw_tree_base,             v_u32_0 - ofw_tree_base,           4, 0
    .word pn_reg - ofw_tree_base,             v_disk_reg - ofw_tree_base,        8, 0
    .word 0

! id 16: /pci@1f,0/pci@1,1/ide@3/cdrom (7 properties)
props_cdrom:
    .word pn_name - ofw_tree_base,            s_cdrom_name - ofw_tree_base,      s_cdrom_name_end - s_cdrom_name, 0
    .word pn_device_type - ofw_tree_base,     v_block - ofw_tree_base,           v_block_end - v_block, 0
    .word pn_compatible - ofw_tree_base,      v_sd - ofw_tree_base,              v_sd_end - v_sd, 0
    .word pn_class_prop - ofw_tree_base,      v_atapi - ofw_tree_base,           v_atapi_end - v_atapi, 0
    .word pn_target - ofw_tree_base,          v_u32_2 - ofw_tree_base,           4, 0
    .word pn_lun - ofw_tree_base,             v_u32_0 - ofw_tree_base,           4, 0
    .word pn_reg - ofw_tree_base,             v_cd_reg - ofw_tree_base,          8, 0
    .word 0

! id 17: /pci@1f,0/pci@1,1/network@1,1 (15 properties)
props_net:
    .word pn_name - ofw_tree_base,            s_net_name - ofw_tree_base,        s_net_name_end - s_net_name, 0
    .word pn_device_type - ofw_tree_base,     s_net_name - ofw_tree_base,        s_net_name_end - s_net_name, 0
    .word pn_compatible - ofw_tree_base,      v_hme_compat - ofw_tree_base,      v_hme_compat_end - v_hme_compat, 0
    .word pn_model - ofw_tree_base,           v_hme_model - ofw_tree_base,       v_hme_model_end - v_hme_model, 0
    .word pn_vendor_id - ofw_tree_base,       v_vid_sun - ofw_tree_base,         4, 0
    .word pn_device_id - ofw_tree_base,       v_did_hme - ofw_tree_base,         4, 0
    .word pn_rev_id - ofw_tree_base,          v_u32_1 - ofw_tree_base,           4, 0
    .word pn_hm_rev - ofw_tree_base,          v_u32_0xc1 - ofw_tree_base,        4, 0
    .word pn_addr_bits - ofw_tree_base,       v_u32_48 - ofw_tree_base,          4, 0
    .word pn_max_frame - ofw_tree_base,       v_u32_16k - ofw_tree_base,         4, 0
    .word pn_class_code - ofw_tree_base,      v_cls_net - ofw_tree_base,         4, 0
    .word pn_reg - ofw_tree_base,             v_net_reg - ofw_tree_base,         40, 0
    .word pn_assigned_addr - ofw_tree_base,   v_net_aa - ofw_tree_base,          20, 0
    .word pn_interrupts - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word pn_local_mac - ofw_tree_base,       v_mac - ofw_tree_base,             6, 0
    .word 0

! id 18: /pci@1f,0/pci@1,1/SUNW,m64B@2 (16 properties)
props_m64:
    .word pn_name - ofw_tree_base,            s_m64_name - ofw_tree_base,        s_m64_name_end - s_m64_name, 0
    .word pn_device_type - ofw_tree_base,     v_display - ofw_tree_base,         v_display_end - v_display, 0
    .word pn_compatible - ofw_tree_base,      s_m64_name - ofw_tree_base,        s_m64_name_end - s_m64_name, 0
    .word pn_model - ofw_tree_base,           v_m64_model - ofw_tree_base,       v_m64_model_end - v_m64_model, 0
    .word pn_vendor_id - ofw_tree_base,       v_vid_ati - ofw_tree_base,         4, 0
    .word pn_device_id - ofw_tree_base,       v_did_m64 - ofw_tree_base,         4, 0
    .word pn_rev_id - ofw_tree_base,          v_u32_0x9a - ofw_tree_base,        4, 0
    .word pn_class_code - ofw_tree_base,      v_cls_m64 - ofw_tree_base,         4, 0
    .word pn_width - ofw_tree_base,           v_u32_1152 - ofw_tree_base,        4, 0
    .word pn_height - ofw_tree_base,          v_u32_900 - ofw_tree_base,         4, 0
    .word pn_depth - ofw_tree_base,           v_u32_8 - ofw_tree_base,           4, 0
    .word pn_linebytes - ofw_tree_base,       v_u32_1152 - ofw_tree_base,        4, 0
    .word pn_charset - ofw_tree_base,         v_charset - ofw_tree_base,         v_charset_end - v_charset, 0
    .word pn_interrupts - ofw_tree_base,      v_u32_1 - ofw_tree_base,           4, 0
    .word pn_reg - ofw_tree_base,             v_m64_reg - ofw_tree_base,         40, 0
    .word pn_assigned_addr - ofw_tree_base,   v_m64_aa - ofw_tree_base,          20, 0
    .word 0

! ==================== Binary Property Values (Big-Endian) ====================
    .align 4
v_u32_0:      .word 0
v_u32_1:      .word 1
v_u32_2:      .word 2
v_u32_3:      .word 3
v_u32_8:      .word 8
v_u32_9:      .word 9
v_u32_0x12:   .word 0x00000012
v_u32_0x13:   .word 0x00000013
v_u32_0x1f:   .word 0x0000001F
v_u32_32:     .word 32
v_u32_48:     .word 48
v_u32_64:     .word 64
v_u32_0x9a:   .word 0x0000009A
v_u32_0xc1:   .word 0x000000C1
v_u32_900:    .word 900
v_u32_1152:   .word 1152
v_u32_16k:    .word 16384
v_u32_256k:   .word 262144
v_clk_333m:   .word 333000000
v_clk_33m:    .word 33000000

v_vid_sun:    .word 0x0000108E
v_did_simba:  .word 0x00005000
v_did_ebus:   .word 0x00001000
v_did_hme:    .word 0x00001001
v_vid_cmd:    .word 0x00001095
v_did_cmd646: .word 0x00000646
v_vid_ati:    .word 0x00001002
v_did_m64:    .word 0x00004754

v_cls_simba:  .word 0x00060400
v_cls_ebus:   .word 0x00068000
v_cls_ide:    .word 0x0001018F
v_cls_net:    .word 0x00020000
v_cls_m64:    .word 0x00030000

v_eep_va:     .word 0xF0800000

! IDPROM (32 bytes): format 0x01, machtype 0x80, MAC 08:00:20:AA:55:05,
! HostID 80AA5505, XOR checksum 0x2C
v_idprom:
    .byte 0x01, 0x80, 0x08, 0x00, 0x20, 0xAA, 0x55, 0x05
    .byte 0x00, 0x00, 0x00, 0x00, 0x80, 0xAA, 0x55, 0x2C
    .byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    .byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

v_mac:
    .byte 0x08, 0x00, 0x20, 0xAA, 0x55, 0x05

    .align 4
v_sabre_busr:
    .word 0, 2

! Sabre DVMA window: 0xC0000000..0xDFFFFFFF (512 MB), disjoint from Simba B
! memory window (0xE0000000..0xFFFFFFFF) so Linux 7.0 IOMMU claims cleanly.
v_sabre_vdma:
    .word 0xC0000000, 0x20000000

v_sabre_reg:
    .word 0x000001FE, 0x00000000, 0, 0x00010000
    .word 0x000001FE, 0x01000000, 0, 0x01000000
    .word 0x000001FE, 0x00000000, 0, 0x00010000

v_sabre_ranges:
    .word 0x00000000, 0, 0,  0x000001FE, 0x01000000,  0, 0x01000000
    .word 0x01000000, 0, 0,  0x000001FE, 0x02000000,  0, 0x01000000
    .word 0x02000000, 0, 0,  0x000001FF, 0x00000000,  1, 0x00000000

v_sabre_avail:
    .word 0x01000000, 0, 0x00010000,  0, 0x00FF0000
    .word 0x02000000, 0, 0x00000000,  0, 0xDF000000

v_sabre_ints:
    .word 0x000007F0, 0x000007EE, 0x000007EF, 0x000007E5

v_simba_reg:
    .word 0x00000900, 0, 0, 0, 0

v_simba_busr:
    .word 1, 1

v_simba_ranges:
    .word 0x01000000, 0, 0x00000000,  0x01000000, 0, 0x00000000,  0, 0x01000000
    .word 0x02000000, 0, 0xE0000000,  0x02000000, 0, 0xE0000000,  0, 0x20000000

v_simba_imask:
    .word 0x0000FF00, 0, 0, 0x00000007

v_simba_imap:
    .word 0x00001800, 0, 0, 1, 0xF0000008, 0x0000001C
    .word 0x00000900, 0, 0, 1, 0xF0000008, 0x00000021
    .word 0x00001000, 0, 0, 1, 0xF0000008, 0x00000022

v_ebus_reg:
    .word 0x00010800, 0, 0, 0, 0
    .word 0x02010810, 0, 0, 0, 0x01000000
    .word 0x02010814, 0, 0, 0, 0x01000000

v_ebus_aa:
    .word 0x82010810, 0, 0xF0000000, 0, 0x01000000
    .word 0x82010814, 0, 0xF1000000, 0, 0x01000000

! Expose both EBus2 BAR0 (0xF0000000) and BAR1 (0xF1000000) for FreeBSD ebus(4).
v_ebus_ranges:
    .word 0x00000010, 0x00000000, 0x82010810, 0, 0xF0000000, 0x01000000
    .word 0x00000014, 0x00000000, 0x82010814, 0, 0xF1000000, 0x01000000

v_ebus_imask:
    .word 0x0000001F, 0x00FFFFFF, 0x00000007

v_ebus_imap:
    .word 0x00000014, 0x00400000, 1, 0xF0000008, 0x0000002B
    .word 0x00000014, 0x003062F8, 1, 0xF0000008, 0x0000002A
    .word 0x00000014, 0x003083F8, 1, 0xF0000008, 0x00000029
    .word 0x00000014, 0x00200000, 1, 0xF0000008, 0x00000023
    .word 0x00000014, 0x00200000, 2, 0xF0000008, 0x00000024

v_eep_reg:
    .word 0x00000014, 0x00000000, 0x00002000

v_se_reg:
    .word 0x00000014, 0x00400000, 0x00000080

v_su_reg:
    .word 0x00000014, 0x003062F8, 0x00000008

v_su_kbd_reg:
    .word 0x00000014, 0x003083F8, 0x00000008

v_cs_reg:
    .word 0x00000014, 0x00200000, 0x00000010
    .word 0x00000014, 0x00702000, 0x00000010
    .word 0x00000014, 0x00704000, 0x00000010
    .word 0x00000014, 0x00722000, 0x00000004

v_cs_irq:
    .word 1, 2

v_ide_reg:
    .word 0x00011800, 0, 0, 0, 0
    .word 0x01011810, 0, 0, 0, 8
    .word 0x01011814, 0, 0, 0, 4
    .word 0x01011818, 0, 0, 0, 8
    .word 0x0101181C, 0, 0, 0, 4
    .word 0x01011820, 0, 0, 0, 16

v_ide_aa:
    .word 0x81011810, 0, 0x01F0, 0, 8
    .word 0x81011814, 0, 0x03F4, 0, 4
    .word 0x81011818, 0, 0x0170, 0, 8
    .word 0x8101181C, 0, 0x0374, 0, 4
    .word 0x81011820, 0, 0xC000, 0, 16

v_disk_reg:
    .word 0, 0

v_cd_reg:
    .word 2, 0

v_net_reg:
    .word 0x00010900, 0, 0, 0, 0
    .word 0x02010910, 0, 0, 0, 0x8000

v_net_aa:
    .word 0x82010910, 0, 0xF2000000, 0, 0x8000

v_m64_reg:
    .word 0x00011000, 0, 0, 0, 0
    .word 0x02011010, 0, 0, 0, 0x01000000

v_m64_aa:
    .word 0x82011010, 0, 0xE0000000, 0, 0x01000000

! ==================== Node Name, Path & Property Strings ====================
s_root_name:    .asciz "SUNW,Ultra-5_10"
s_root_name_end:
s_root_path:    .asciz "/"
s_cpu_name:     .asciz "SUNW,UltraSPARC-IIi"
s_cpu_name_end:
s_cpu_path:     .asciz "/SUNW,UltraSPARC-IIi"
s_mem_name:     .asciz "memory"
s_mem_path:     .asciz "/memory"
s_vmem_name:    .asciz "virtual-memory"
s_vmem_path:    .asciz "/virtual-memory"
s_chosen_name:  .asciz "chosen"
s_chosen_path:  .asciz "/chosen"
s_aliases_name: .asciz "aliases"
s_aliases_name_end:
s_aliases_path: .asciz "/aliases"
s_opts_name:    .asciz "options"
s_opts_path:    .asciz "/options"
s_oprom_name:   .asciz "openprom"
s_oprom_name_end:
s_oprom_path:   .asciz "/openprom"
s_pci_name:     .asciz "pci"
s_pci_name_end:
s_pci_path:     .asciz "/pci@1f,0"
s_simba_b_path: .asciz "/pci@1f,0/pci@1,1"
s_ebus_name:    .asciz "ebus"
s_ebus_name_end:
s_ebus_path:    .asciz "/pci@1f,0/pci@1,1/ebus@1"
s_eeprom_name:  .asciz "eeprom"
s_eeprom_name_end:
s_eeprom_path:  .asciz "/pci@1f,0/pci@1,1/ebus@1/eeprom@14,0"
s_se_name:      .asciz "se"
s_se_name_end:
s_se_path:      .asciz "/pci@1f,0/pci@1,1/ebus@1/se@14,400000"
s_su_name:      .asciz "su"
s_su_name_end:
s_su_path:      .asciz "/pci@1f,0/pci@1,1/ebus@1/su@14,3062f8"
s_su_path_end:
s_su_kbd_path:  .asciz "/pci@1f,0/pci@1,1/ebus@1/su@14,3083f8"
s_su_kbd_path_end:
s_cs_name:      .asciz "SUNW,CS4231"
s_cs_name_end:
s_cs_path:      .asciz "/pci@1f,0/pci@1,1/ebus@1/SUNW,CS4231@14,200000"
s_ide_name:     .asciz "ide"
s_ide_name_end:
s_ide_path:     .asciz "/pci@1f,0/pci@1,1/ide@3"
s_disk_name:    .asciz "disk"
s_disk_name_end:
s_disk_path:    .asciz "/pci@1f,0/pci@1,1/ide@3/disk"
s_cdrom_name:   .asciz "cdrom"
s_cdrom_name_end:
s_cdrom_path:   .asciz "/pci@1f,0/pci@1,1/ide@3/cdrom"
s_net_name:     .asciz "network"
s_net_name_end:
s_net_path:     .asciz "/pci@1f,0/pci@1,1/network@1,1"
s_net_path_end:
s_m64_name:     .asciz "SUNW,m64B"
s_m64_name_end:
s_m64_path:     .asciz "/pci@1f,0/pci@1,1/SUNW,m64B@2"
s_m64_path_end:

! String property values
v_root_model:   .asciz "SUNW,375-0066"
v_root_model_end:
v_upa:          .asciz "upa"
v_upa_end:
v_banner:       .asciz "Sun Ultra 5 (sun4u)"
v_banner_end:
v_cpu:          .asciz "cpu"
v_cpu_end:
v_al_ttya:      .asciz "/pci@1f,0/pci@1,1/ebus@1/se@14,400000:a"
v_al_ttya_end:
v_al_ttyb:      .asciz "/pci@1f,0/pci@1,1/ebus@1/se@14,400000:b"
v_al_ttyb_end:
v_al_disk:      .asciz "/pci@1f,0/pci@1,1/ide@3/disk@0,0"
v_al_disk_end:
v_al_cdrom:     .asciz "/pci@1f,0/pci@1,1/ide@3/cdrom@2,0:f"
v_al_cdrom_end:
v_oprom_model:  .asciz "SUNW,3.11"
v_oprom_model_end:
v_sabre_compat: .asciz "pci108e,a000"
v_sabre_compat_end:
v_sabre_model:  .asciz "SUNW,sabre"
v_sabre_model_end:
v_simba_compat: .asciz "pci108e,5000"
v_simba_compat_end:
v_ebus_compat:  .asciz "pci108e,1000"
v_ebus_compat_end:
v_eep_model:    .asciz "mk48t59"
v_eep_model_end:
v_serial:       .asciz "serial"
v_serial_end:
v_se_compat:    .asciz "sab82532"
v_se_compat_end:
v_ide_compat:   .asciz "pci1095,646"
v_ide_compat_end:
v_block:        .asciz "block"
v_block_end:
v_dad:          .asciz "dad"
v_dad_end:
v_dada:         .asciz "dada"
v_dada_end:
v_sd:           .asciz "sd"
v_sd_end:
v_atapi:        .asciz "atapi"
v_atapi_end:
v_hme_compat:   .asciz "SUNW,hme"
v_hme_compat_end:
v_hme_model:    .asciz "SUNW,cheerio"
v_hme_model_end:
v_display:      .asciz "display"
v_display_end:
v_m64_model:    .asciz "ATY,GT-B"
v_m64_model_end:
v_charset:      .asciz "ISO8859-1"
v_charset_end:

! Deduplicated property name strings
pn_name:            .asciz "name"
pn_compatible:      .asciz "compatible"
pn_model:           .asciz "model"
pn_device_type:     .asciz "device_type"
pn_addr_cells:      .asciz "#address-cells"
pn_size_cells:      .asciz "#size-cells"
pn_intr_cells:      .asciz "#interrupt-cells"
pn_clock_freq:      .asciz "clock-frequency"
pn_upa_portid:      .asciz "upa-portid"
pn_banner_name:     .asciz "banner-name"
pn_boot_s11_unsup:  .asciz "boot-s11-unsupported"
pn_idprom:          .asciz "idprom"
pn_dc_size:         .asciz "dcache-size"
pn_dc_line:         .asciz "dcache-line-size"
pn_dc_assoc:        .asciz "dcache-associativity"
pn_ic_size:         .asciz "icache-size"
pn_ic_line:         .asciz "icache-line-size"
pn_ic_assoc:        .asciz "icache-associativity"
pn_ec_size:         .asciz "ecache-size"
pn_ec_line:         .asciz "ecache-line-size"
pn_ec_assoc:        .asciz "ecache-associativity"
pn_itlb_ent:        .asciz "#itlb-entries"
pn_dtlb_ent:        .asciz "#dtlb-entries"
pn_sparc_ver:       .asciz "sparc-version"
pn_impl_num:        .asciz "implementation#"
pn_mask_num:        .asciz "mask#"
pn_aligned_alloc:   .asciz "aligned-allocator"
pn_no_stream:       .asciz "no-streaming-cache"
pn_bus_range:       .asciz "bus-range"
pn_virtual_dma:     .asciz "virtual-dma"
pn_reg:             .asciz "reg"
pn_ranges:          .asciz "ranges"
pn_available:       .asciz "available"
pn_interrupts:      .asciz "interrupts"
pn_vendor_id:       .asciz "vendor-id"
pn_device_id:       .asciz "device-id"
pn_rev_id:          .asciz "revision-id"
pn_class_code:      .asciz "class-code"
pn_imap_mask:       .asciz "interrupt-map-mask"
pn_imap:            .asciz "interrupt-map"
pn_assigned_addr:   .asciz "assigned-addresses"
pn_address:         .asciz "address"
pn_porta_ign_cd:    .asciz "port-a-ignore-cd"
pn_portb_ign_cd:    .asciz "port-b-ignore-cd"
pn_class_prop:      .asciz "class_prop"
pn_target:          .asciz "target"
pn_lun:             .asciz "lun"
pn_hm_rev:          .asciz "hm-rev"
pn_addr_bits:       .asciz "address-bits"
pn_max_frame:       .asciz "max-frame-size"
pn_local_mac:       .asciz "local-mac-address"
pn_width:           .asciz "width"
pn_height:          .asciz "height"
pn_depth:           .asciz "depth"
pn_linebytes:       .asciz "linebytes"
pn_charset:         .asciz "character-set"
pn_dma_model:       .asciz "dma-model"
s_eb2:              .asciz "eb2dma"
s_eb2_end:

    ! Alias table (8 bytes per entry):
    !   +0 : alias_name_off (uint32, relative to ofw_tree_base)
    !   +4 : target_phandle (uint32)
    .equ OFW_NALIASES,  9
    .align 4
ofw_aliases_table:
    .word s_al_ttya - ofw_tree_base,   0xF000000C
    .word s_al_ttyb - ofw_tree_base,   0xF000000C
    .word s_al_disk - ofw_tree_base,   0xF000000F
    .word s_al_cdrom - ofw_tree_base,  0xF0000010
    .word s_al_net - ofw_tree_base,    0xF0000011
    .word s_al_screen - ofw_tree_base, 0xF0000012
    .word s_al_host - ofw_tree_base,   0xF0000013
    .word s_al_kbd - ofw_tree_base,    0xF0000014
    .word s_al_mouse - ofw_tree_base,  0xF000000D

s_al_ttya:      .asciz "ttya"
s_al_ttyb:      .asciz "ttyb"
s_al_disk:      .asciz "disk"
s_al_cdrom:     .asciz "cdrom"
s_al_net:       .asciz "net"
s_al_screen:    .asciz "screen"
s_al_host:      .asciz "host"
s_al_kbd:       .asciz "keyboard"
s_al_mouse:     .asciz "mouse"
s_hostfs_name:  .asciz "hostfs"
s_hostfs_name_end:
s_hostfs_path:  .asciz "/hostfs"
s_hostfs_path_end:
v_hostfs_compat: .asciz "simh-ng,hostfs-v1"
v_hostfs_compat_end:
    .align 4
v_hostfs_reg:
    .word 0x000001FF, 0xF1500000, 0x00000010

    ! CIF service names handled natively in ofw_cif.S
    .align 4
s_svc_peer:        .asciz "peer"
s_svc_child:       .asciz "child"
s_svc_parent:      .asciz "parent"
s_svc_finddevice:  .asciz "finddevice"
s_svc_pkg2path:    .asciz "package-to-path"
s_svc_getproplen:  .asciz "getproplen"
s_svc_getprop:     .asciz "getprop"
s_svc_nextprop:    .asciz "nextprop"
s_svc_test:        .asciz "test"
s_svc_test_method: .asciz "test-method"
s_svc_set_symlook: .asciz "set-symbol-lookup"
s_svc_canon:       .asciz "canon"
s_svc_millis:      .asciz "milliseconds"
s_svc_set_tt:      .asciz "SUNW,set-trap-table"
s_svc_itlb_load:   .asciz "SUNW,itlb-load"
s_svc_dtlb_load:   .asciz "SUNW,dtlb-load"
s_svc_inst2pkg:    .asciz "instance-to-package"
s_svc_inst2path:   .asciz "instance-to-path"
s_svc_interpret:   .asciz "interpret"
s_svc_call_method: .asciz "call-method"
s_svc_set_cb:      .asciz "set-callback"

    ! Native interpret Forth words & call-method names handled in ofw_cif.S
s_fw_myself:       .asciz "my-self"
s_fw_to_myself:    .asciz "to my-self"
s_fw_depth:        .asciz "depth"
s_fw_my_unit_dep:  .asciz "my-unit depth"
s_cm_block_size:   .asciz "block-size"
s_cm_nblocks:      .asciz "#blocks"
s_cm_nblocks64:    .asciz "#blocks64"
s_cm_translate:    .asciz "translate"

    .align 4
