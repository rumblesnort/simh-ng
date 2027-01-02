! ofw_devboot.S: Clean-room SPARC v9 Device Bootloader (Sun a.out, UFS1/UFS2,
!                ISO-9660/Rock Ridge, ELF64, Linux HdrS, Solaris Newboot)
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [SPARCV9]  The SPARC Architecture Manual, Version 9 (SPARC International)
!   [US2I]     UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
!   [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
!   [ELF]      System V ABI / SPARC Compliance Definition 2.4.1 (ELF32/ELF64)
!   [UFS]      BSD FFS / Solaris UFS1/UFS2 / NetBSD FFSv2ea On-Disk Structure
!   [ECMA119]  ECMA-119 / ISO-9660 Volume and File Structure of CDROM
!   [RRIP]     IEEE P1282 Rock Ridge Interchange Protocol (Rev. 1.12)
!   [SUNVTOC]  SunOS Disk Label / VTOC (magic 0xDABE)
!
! Scratch SRAM BootFS handoff descriptor (+0x700..+0x727):
!   +0x700  bootfs_mode    (u32: 0=none, 1=UFS in RAM, 2=ISO in RAM, 3=UFS-ino on disk)
!   +0x704  bootfs_unit    (u32: disk unit 0 or 2)
!   +0x708  bootfs_pa      (u64: RAM archive PA [mode 1/2] or disk part_off [mode 3])
!   +0x710  bootfs_size    (u64: archive byte size [mode 1/2] or archive ino [mode 3])
!   +0x718  bootfs_fb_off  (u64: fallback filesystem disk part_off)
!   +0x720  bootfs_fb_type (u32: 0=none, 1=UFS, 2=ISO)

    .equ DB_SRAM_PA,         0x1FFF0070000
    .equ DB_BOOTFS_MODE,     0x700
    .equ DB_BOOTFS_UNIT,     0x704
    .equ DB_BOOTFS_PA,       0x708
    .equ DB_BOOTFS_SIZE,     0x710
    .equ DB_BOOTFS_FB_OFF,   0x718
    .equ DB_BOOTFS_FB_TYPE,  0x720
    .equ DB_BOOTFS_POOL,     0x728          ! 24 MB reserved physical pool for ofw_bootfs.S

    ! Cold-boot workspace sub-offsets (relative to ws_pa, 8 MB total)
    .equ DB_WS_UFS0,         0x046000       ! 128 B primary UFS_FS
    .equ DB_WS_ISO0,         0x046100       ! 96 B  primary ISO_FS
    .equ DB_WS_RDUFS,        0x046200       ! 128 B boot_archive UFS_FS
    .equ DB_WS_RDISO,        0x046300       ! 96 B  boot_archive ISO_FS
    .equ DB_WS_PATH,         0x046400       ! 256 B temp path string
    .equ DB_WS_PROPVAL,      0x046500       ! 256 B temp prop value
    .equ DB_WS_AOUT,         0x047000       ! 8 KB  a.out bootblock buffer (sectors 1..15)
    .equ DB_WS_REDIR,        0x049000       ! 256 B .SUNW-boot-redirect buffer

! ==================== SRAM Dynamic Property Helpers ====================

! ofw_sram_setprop_pa(%o0=phandle, %o1=name_rom_ptr, %o2=val_pa, %o3=val_len)
! Updates or inserts a dynamic property in OF_SRAM_DYN_PROPS (+0xA000) / DYN_VALS (+0xA800).
ofw_sram_setprop_pa:
    save    %sp, -192, %sp
    setx    DB_SRAM_PA, %g1, %l0
    ! Compute 32-bit FNV-1a hash of name_rom_ptr (%i1)
    set     0x811c9dc5, %l1
    srl     %l1, 0, %l1
    set     0x01000193, %l2
    srl     %l2, 0, %l2
    mov     %i1, %l3
1:
    ldub    [%l3], %g1
    brz     %g1, 2f
    add     %l3, 1, %l3
    xor     %l1, %g1, %l1
    mulx    %l1, %l2, %l1
    ba      1b
    srl     %l1, 0, %l1
2:
    ! %l1 = hash; scan existing dyn_props[0..n_dyn_props-1] for (phandle, hash, name)
    mov     0x52C, %g1
    lduwa   [%l0 + %g1] 0x14, %l2           ! n_dyn_props
    clr     %l3                             ! idx = 0
3:
    cmp     %l3, %l2
    bgeu    %xcc, 6f                        ! not found -> allocate new slot
    nop
    set     0xA000, %l4
    add     %l0, %l4, %l4
    sllx    %l3, 6, %g1
    add     %l4, %g1, %l4                   ! entry_pa
    lduwa   [%l4 + %g0] 0x14, %g1           ! entry.phandle
    cmp     %g1, %i0
    bne     %xcc, 5f
    nop
    mov     12, %g1
    lduwa   [%l4 + %g1] 0x14, %g1           ! entry.hash
    cmp     %g1, %l1
    bne     %xcc, 5f
    nop
    ! Compare entry.name (+16) vs %i1
    add     %l4, 16, %l5
    mov     %i1, %l6
4:
    lduba   [%l5 + %g0] 0x14, %g1
    ldub    [%l6], %o0
    cmp     %g1, %o0
    bne     %xcc, 5f
    nop
    brz     %g1, 8f                         ! hit -> update entry_pa (%l4)
    nop
    add     %l5, 1, %l5
    ba      4b
    add     %l6, 1, %l6
5:
    ba      3b
    add     %l3, 1, %l3

6:
    ! Allocate new slot if n_dyn_props < 32
    cmp     %l2, 32
    bgeu    %xcc, 9f
    nop
    add     %l2, 1, %g1
    mov     0x52C, %o0
    stwa    %g1, [%l0 + %o0] 0x14
    set     0xA000, %l4
    add     %l0, %l4, %l4
    sllx    %l2, 6, %g1
    add     %l4, %g1, %l4                   ! entry_pa
    stwa    %i0, [%l4 + %g0] 0x14           ! +0: phandle
    sllx    %l2, 8, %g1                     ! val_off = idx * 256
    mov     4, %o0
    stwa    %g1, [%l4 + %o0] 0x14           ! +4: val_off
    mov     12, %o0
    stwa    %l1, [%l4 + %o0] 0x14           ! +12: hash
    ! Copy name (max 31 B + NUL) into entry + 16
    add     %l4, 16, %l5
    clr     %l6
7:
    ldub    [%i1 + %l6], %g1
    stba    %g1, [%l5 + %l6] 0x14
    brz     %g1, 8f
    nop
    add     %l6, 1, %l6
    cmp     %l6, 31
    blu     %xcc, 7b
    nop
    stba    %g0, [%l5 + %l6] 0x14

8:
    ! Write value bytes into DYN_VALS + val_off (clamp <= 256)
    mov     %i3, %l5
    cmp     %l5, 256
    bleu    %xcc, 81f
    nop
    mov     256, %l5
81:
    mov     8, %g1
    stwa    %l5, [%l4 + %g1] 0x14           ! +8: val_len
    mov     4, %g1
    lduwa   [%l4 + %g1] 0x14, %l6           ! val_off
    set     0xA800, %g1
    add     %l0, %g1, %o0
    add     %o0, %l6, %o0                   ! dst_pa
    mov     %i2, %o1                        ! src_pa
    call    ofw_pa_memcpy
    mov     %l5, %o2
9:
    ret
    restore

! ofw_sram_setprop_str_rom(%o0=phandle, %o1=name_rom, %o2=val_rom, %o3=ws_pa)
ofw_sram_setprop_str_rom:
    save    %sp, -192, %sp
    set     DB_WS_PROPVAL, %l0
    add     %i3, %l0, %l0
    clr     %l1
1:
    ldub    [%i2 + %l1], %g1
    stba    %g1, [%l0 + %l1] 0x14
    add     %l1, 1, %l1
    brz     %g1, 2f
    nop
    cmp     %l1, 255
    blu     %xcc, 1b
    nop
    stba    %g0, [%l0 + %l1] 0x14
    add     %l1, 1, %l1
2:
    mov     %i0, %o0
    mov     %i1, %o1
    mov     %l0, %o2
    call    ofw_sram_setprop_pa
    mov     %l1, %o3                        ! len incl. NUL
    ret
    restore

! ofw_sram_setprop_str_pa(%o0=phandle, %o1=name_rom, %o2=val_pa)
ofw_sram_setprop_str_pa:
    save    %sp, -192, %sp
    call    ofw_pa_strlen
    mov     %i2, %o0
    add     %o0, 1, %o3                     ! len incl. NUL
    mov     %i0, %o0
    mov     %i1, %o1
    call    ofw_sram_setprop_pa
    mov     %i2, %o2
    ret
    restore

! ofw_sram_setprop_u32(%o0=phandle, %o1=name_rom, %o2=val_u32, %o3=ws_pa)
ofw_sram_setprop_u32:
    save    %sp, -192, %sp
    set     DB_WS_PROPVAL, %l0
    add     %i3, %l0, %l0
    stwa    %i2, [%l0 + %g0] 0x14
    mov     %i0, %o0
    mov     %i1, %o1
    mov     %l0, %o2
    call    ofw_sram_setprop_pa
    mov     4, %o3
    ret
    restore

! db_copy_rom_to_pa(%o0=dst_pa, %o1=rom_str) -> %o0=dst_pa
db_copy_rom_to_pa:
    clr     %o2
1:
    ldub    [%o1 + %o2], %g1
    stba    %g1, [%o0 + %o2] 0x14
    brz     %g1, 2f
    nop
    ba      1b
    add     %o2, 1, %o2
2:
    retl
    nop

! db_map_append(%o0=va, %o1=pa, %o2=size, %o3=mode)
! Appends an entry to OF_SRAM_MAPS (+0x800, 32 B stride) and updates of_map_count.
db_map_append:
    setx    DB_SRAM_PA, %g1, %o5
    mov     0x30, %g1
    lduwa   [%o5 + %g1] 0x14, %o4           ! count
    cmp     %o4, 1024
    bgeu    %xcc, 1f
    nop
    sllx    %o4, 5, %g1
    add     %g1, 0x800, %g1
    add     %o5, %g1, %g1                   ! entry_pa
    stxa    %o0, [%g1 + %g0] 0x14           ! va
    add     %g1, 8, %g1
    stxa    %o1, [%g1 + %g0] 0x14           ! pa
    add     %g1, 8, %g1
    stxa    %o2, [%g1 + %g0] 0x14           ! size
    add     %g1, 8, %g1
    stxa    %o3, [%g1 + %g0] 0x14           ! mode
    add     %o4, 1, %o4
    mov     0x30, %g1
    stwa    %o4, [%o5 + %g1] 0x14
1:
    retl
    nop

! db_map_has_va(%o0=va) -> %o0=1 if already covered in OF_SRAM_MAPS else 0
db_map_has_va:
    setx    DB_SRAM_PA, %g1, %o5
    mov     0x30, %g1
    lduwa   [%o5 + %g1] 0x14, %o4
    clr     %o3
1:
    cmp     %o3, %o4
    bgeu    %xcc, 3f
    nop
    sllx    %o3, 5, %o2
    add     %o2, 0x800, %o2
    add     %o5, %o2, %o2
    mov     16, %g1
    ldxa    [%o2 + %g1] 0x14, %o1           ! size
    brz     %o1, 2f
    nop
    ldxa    [%o2 + %g0] 0x14, %g1           ! entry.va
    cmp     %o0, %g1
    blu     %xcc, 2f
    nop
    sub     %o0, %g1, %g1
    cmp     %g1, %o1
    blu     %xcc, 4f
    nop
2:
    ba      1b
    add     %o3, 1, %o3
3:
    retl
    clr     %o0
4:
    retl
    mov     1, %o0

! db_install_board_locked_ttes():
! Adds of_maps entries AND installs locked dTLB TTEs for board EEPROM / SBus
! I/O regions (slots 62..58, safely away from PROM slot 63 and kernel slots 0..15).
db_install_board_locked_ttes:
    save    %sp, -192, %sp
    setx    DB_SRAM_PA, %g1, %l0
    mov     0x64, %g1
    lduwa   [%l0 + %g1] 0x14, %l1           ! board_id (1=SBUS, 2=SABRE, 3=HUMMINGBIRD)
    cmp     %l1, 1
    be      %xcc, db_tte_sbus
    nop
    ! Sabre / Hummingbird: VA 0xF0800000 -> PA 0x1FFF1000000 (8 KB, E|P|W, locked dTLB[47])
    ! Slots 43..48 stay clear of both Solaris (low slots 0..15) and Linux sparc64 (high slots 63..56).
    set     0xF0800000, %o0
    srl     %o0, 0, %o0
    setx    0x1FFF1000000, %g1, %o1
    set     0x2000, %o2
    call    db_map_append
    mov     0x0E, %o3
    set     0xF0800000, %l2
    srl     %l2, 0, %l2
    mov     0x30, %g1
    stxa    %l2, [%g1] 0x58                 ! DMMU TAG_ACCESS
    setx    0x800001FFF100004E, %g1, %l3    ! V=1, sz=0 (8K), PA=0x1FFF1000000, L|E|P|W
    mov     376, %l4                        ! slot 47 << 3
    stxa    %l3, [%l4] 0x5D
    membar  #Sync
    ret
    restore

db_tte_sbus:
    ! SBus:
    !   1. VA 0xF0800000 -> PA 0x1FFF1200000 (8 KB M48T59)    -> dTLB[47]
    !   2. VA 0xF0802000 -> PA 0x1FFF1900000 (8 KB AuxIO)     -> dTLB[46]
    !   3. VA 0xF0804000 -> PA 0x1FE00000000 (24 KB SysIO)    -> dTLB[45..43]
    set     0xF0800000, %o0
    srl     %o0, 0, %o0
    setx    0x1FFF1200000, %g1, %o1
    set     0x2000, %o2
    call    db_map_append
    mov     0x0E, %o3

    set     0xF0802000, %o0
    srl     %o0, 0, %o0
    setx    0x1FFF1900000, %g1, %o1
    set     0x2000, %o2
    call    db_map_append
    mov     0x0E, %o3

    set     0xF0804000, %o0
    srl     %o0, 0, %o0
    setx    0x1FE00000000, %g1, %o1
    set     0x6000, %o2
    call    db_map_append
    mov     0x0E, %o3

    ! Lock 5 x 8 KB dTLB entries in slots 47..43
    set     0xF0800000, %l2
    srl     %l2, 0, %l2
    mov     0x30, %g1
    stxa    %l2, [%g1] 0x58
    setx    0x800001FFF120004E, %g1, %l3
    mov     376, %l4                        ! slot 47
    stxa    %l3, [%l4] 0x5D

    set     0xF0802000, %l2
    srl     %l2, 0, %l2
    mov     0x30, %g1
    stxa    %l2, [%g1] 0x58
    setx    0x800001FFF190004E, %g1, %l3
    mov     368, %l4                        ! slot 46
    stxa    %l3, [%l4] 0x5D

    set     0xF0804000, %l2
    srl     %l2, 0, %l2
    setx    0x800001FE0000004E, %g1, %l3
    mov     360, %l4                        ! slot 45
    mov     3, %l5
1:
    mov     0x30, %g1
    stxa    %l2, [%g1] 0x58
    stxa    %l3, [%l4] 0x5D
    set     0x2000, %g1
    add     %l2, %g1, %l2
    add     %l3, %g1, %l3
    sub     %l4, 8, %l4
    subcc   %l5, 1, %l5
    bne     %xcc, 1b
    nop
    membar  #Sync
    ret
    restore

! db_enter_guest(%o0=entry_pc, %o1=init_sp, %o2=boot_msg_rom)
! Final MMU enable + locked PROM TTE + VA handoff + jump to loaded kernel/loader.
! Assumes of_maps[] and board locked dTLB slots (58..62) are ALREADY populated!
db_enter_guest:
    setx    DB_SRAM_PA, %g1, %o5
    set     BOOT_ENTRY_PC, %g1
    stxa    %o0, [%o5 + %g1] 0x14
    set     BOOT_STAGE_PA, %g1
    stxa    %o1, [%o5 + %g1] 0x14           ! stash init_sp
    ! Print boot message before jumping
    brz     %o2, 1f
    nop
    call    ofw_uart_puts_va
    mov     %o2, %o1
1:
    ! Set primary & secondary context = 0
    mov     8, %g1
    stxa    %g0, [%g1] 0x58
    mov     16, %g1
    stxa    %g0, [%g1] 0x58
    ! Clear unlocked iTLB[1..63], dTLB[0..42], and dTLB[49..63] (preserve board locked dTLB[43..47])
    mov     8, %o4
2:
    stxa    %g0, [%o4] 0x55
    add     %o4, 8, %o4
    cmp     %o4, 512
    blu     %xcc, 2b
    nop
    clr     %o4
3:
    stxa    %g0, [%o4] 0x5D
    add     %o4, 8, %o4
    cmp     %o4, 344                        ! 43 * 8 = 344
    blu     %xcc, 3b
    nop
    mov     392, %o4                        ! 49 * 8 = 392
4:
    stxa    %g0, [%o4] 0x5D
    add     %o4, 8, %o4
    cmp     %o4, 512
    blu     %xcc, 4b
    nop
    ! Install locked 512 KB PROM TTE in iTLB[48] and dTLB[48] (slot 48 << 3 = 384)
    ! Clear of Solaris low slots (0..15) AND Linux sparc64 high slots (63..56).
    set     0xF0000000, %o2
    srl     %o2, 0, %o2
    mov     0x30, %g1
    stxa    %o2, [%g1] 0x50
    stxa    %o2, [%g1] 0x58
    setx    0xC00001FFF000004E, %g1, %o3
    mov     384, %o4
    stxa    %o3, [%o4] 0x55
    stxa    %o3, [%o4] 0x5D
    ! Temporary identity 512 KB PROM TTE in iTLB[0] for seamless PA->VA transition
    sethi   %hi(0x1FFF0000), %o2
    sllx    %o2, 12, %o2
    mov     0x30, %g1
    stxa    %o2, [%g1] 0x50
    setx    0xC00001FFF000000E, %g1, %o3
    stxa    %o3, [%g0] 0x55
    ! Set %tba = 0xF0000000, enable IMMU + DMMU
    set     0xF0000000, %o2
    srl     %o2, 0, %o2
    wrpr    %o2, 0, %tba
    mov     0x0C, %g1
    stxa    %g1, [%g0] 0x45
    membar  #Sync
    set     db_va_handoff - 0x1FFF0000000, %o3
    add     %o2, %o3, %o3
    jmpl    [%o3 + %g0], %g0
    nop

db_va_handoff:
    stxa    %g0, [%g0] 0x55                 ! remove temp identity iTLB[0]
    membar  #Sync
    wrpr    %g0, 0x14, %pstate              ! PRIV=1, PEF=1
    wrpr    %g0, 0, %tl
    wrpr    %g0, 0, %cwp
    wrpr    %g0, 6, %cansave
    wrpr    %g0, 0, %canrestore
    wrpr    %g0, 7, %cleanwin
    wrpr    %g0, 0, %otherwin
    wrpr    %g0, 0, %wstate
    setx    DB_SRAM_PA, %g1, %g3
    set     BOOT_ENTRY_PC, %g1
    ldxa    [%g3 + %g1] 0x14, %g2           ! %g2 = entry_pc
    set     BOOT_STAGE_PA, %g1
    ldxa    [%g3 + %g1] 0x14, %sp           ! %sp = init_sp (64-bit biased)
    clr     %o0
    clr     %o1
    clr     %o2
    clr     %o3
    set     0xF0002000, %o4                 ! CIF entry VA
    srl     %o4, 0, %o4
    jmpl    [%g2 + %g0], %g0
    nop

! ==================== Standard ELF64 Loader + Setup ====================
! db_finish_std_elf(%o0=elf_pa, %o1=elf_sz, %o2=align_4m, %o3=msg_rom, %o4=is_linux_iso)
! Loads ELF64 PT_LOAD segments, sets up 0..8MB identity map + PROM + board locked TTEs.
! If is_linux_iso == 0, jumps directly to guest! If is_linux_iso == 1, returns entry_pc in %o0.
db_finish_std_elf:
    save    %sp, -192, %sp
    ! Validate ELF64 big-endian header
    cmp     %i1, 64
    blu     %xcc, dse_fail
    nop
    call    ofw_be32_pa
    mov     %i0, %o0
    set     0x7F454C46, %g1
    cmp     %o0, %g1
    bne     %xcc, dse_fail
    nop
    mov     4, %g1
    lduba   [%i0 + %g1] 0x14, %g1
    cmp     %g1, 2                          ! ELFCLASS64
    bne     %xcc, dse_fail
    nop
    ! Load all PT_LOAD segments via shared ofw_load_image_pa
    mov     %i0, %o1
    call    ofw_load_image_pa
    mov     %i1, %o2
    brz     %o1, dse_fail
    mov     %o1, %l0                        ! %l0 = entry_pc
    ! Reset runtime SRAM maps/allocators (preserve dyn_props and board header!)
    setx    DB_SRAM_PA, %g1, %l1
    mov     0x30, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! of_map_count = 0
    mov     0x500, %g1
    set     0x00800000, %l2
    stxa    %l2, [%l1 + %g1] 0x14           ! phys_next = 8 MB
    mov     0x508, %g1
    stxa    %l2, [%l1 + %g1] 0x14           ! virt_next = 8 MB
    mov     0x510, %g1
    stxa    %g0, [%l1 + %g1] 0x14           ! phys_limit = 0
    mov     0x518, %g1
    stwa    %i2, [%l1 + %g1] 0x14           ! align_4m
    mov     0x524, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! n_phys_used = 0
    mov     0x528, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! n_virt_used = 0
    ! Clear dynamic ihandles (slots 6..31)
    mov     6, %l3
1:
    sllx    %l3, 5, %g1
    add     %g1, 0x100, %g1
    stwa    %g0, [%l1 + %g1] 0x14
    add     %l3, 1, %l3
    cmp     %l3, 32
    blu     %xcc, 1b
    nop
    ! of_maps[0] = (0, 0, 8 MB, 0x36)
    clr     %o0
    clr     %o1
    set     0x00800000, %o2
    call    db_map_append
    mov     0x36, %o3
    ! of_maps[1] = PROM (0xF0000000, 0x1FFF0000000, 512 KB, 0x0E)
    set     0xF0000000, %o0
    srl     %o0, 0, %o0
    sethi   %hi(0x1FFF0000), %o1
    sllx    %o1, 12, %o1
    set     0x00080000, %o2
    call    db_map_append
    mov     0x0E, %o3
    ! Install board locked EEPROM/SBus dTLB TTEs + maps
    call    db_install_board_locked_ttes
    nop
    brnz    %i4, dse_ret_linux
    nop
    ! Enter guest directly (sp = 0x000FE000 - 2047)
    mov     %l0, %o0
    set     0x000FE000 - 2047, %o1
    ba      db_enter_guest
    mov     %i3, %o2

dse_ret_linux:
    ret
    restore %g0, %l0, %o0
dse_fail:
    ret
    restore %g0, 0, %o0

! ==================== Solaris 10/11 Newboot ELF64 + BootFS Setup ====================
! db_finish_newboot(%o0=elf_pa, %o1=elf_sz, %o2=is_ramdisk_root, %o3=rd_pa,
!                   %o4=rd_sz_aligned, %o5=ws_pa)
! Also reads SRAM +0x700 (bootfs_mode: 1=UFS, 2=ISO, 3=UFS-disk) and +0x720 (fb_type)
! to set /chosen fstype/archive-fstype/bootarchive/bootfs/whoami/elfheader-*.
db_finish_newboot:
    save    %sp, -192, %sp
    cmp     %i1, 64
    blu     %xcc, dnb_fail
    nop
    call    ofw_be32_pa
    mov     %i0, %o0
    set     0x7F454C46, %g1
    cmp     %o0, %g1
    bne     %xcc, dnb_fail
    nop
    mov     4, %g1
    lduba   [%i0 + %g1] 0x14, %g1
    cmp     %g1, 2
    bne     %xcc, dnb_fail
    nop
    ! Load PT_LOAD segments & compute max_va across all PT_LOAD segments
    mov     %i0, %o1
    call    ofw_load_image_pa
    mov     %i1, %o2
    brz     %o1, dnb_fail
    mov     %o1, %l0                        ! %l0 = entry_pc

    ! Reset runtime maps/allocators
    setx    DB_SRAM_PA, %g1, %l1
    mov     0x30, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! of_map_count = 0
    mov     0x518, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! align_4m = 0
    mov     0x524, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! n_phys_used = 0
    mov     0x528, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! n_virt_used = 0
    ! Clear dynamic ihandles (slots 6..31)
    mov     6, %l3
1:
    sllx    %l3, 5, %g1
    add     %g1, 0x100, %g1
    stwa    %g0, [%l1 + %g1] 0x14
    add     %l3, 1, %l3
    cmp     %l3, 32
    blu     %xcc, 1b
    nop

    ! Reserve 24 MB dedicated BootFS pool (below rd_pa on CD, or at top of RAM on HDD)
    ! so ofw_bootfs.S has zero collision with Solaris /memory 'available' or phys_next.
    ldxa    [%l1 + %g0] 0x14, %l2           ! %l2 = mem_size
    brz     %i2, 20f
    mov     %l2, %l3                        ! top_pa = mem_size (HDD)
    mov     %i3, %l3                        ! top_pa = rd_pa (CD ramdisk-root)
20:
    set     0x05800000, %g1                 ! require top_pa >= 88 MB
    cmp     %l3, %g1
    blu     %xcc, 21f
    nop
    set     0x01800000, %g1                 ! 24 MB pool
    sub     %l3, %g1, %l4
    set     0x3FFFFF, %g1
    andn    %l4, %g1, %l4                   ! %l4 = pool_pa (4 MB aligned)
    mov     DB_BOOTFS_POOL, %g1
    stxa    %l4, [%l1 + %g1] 0x14
    mov     0x510, %g1
    stxa    %l4, [%l1 + %g1] 0x14           ! phys_limit = pool_pa
    ! Zero 4 KB BootFS pool header (BF_INITED..BF_PATH_BUF)
    mov     %l4, %o0
    set     4096, %o1
    call    ofw_pa_memset_zero
    nop
    ba,a    22f
21:
    mov     DB_BOOTFS_POOL, %g1
    stxa    %g0, [%l1 + %g1] 0x14
    clr     %g1
    brz     %i2, 211f
    nop
    mov     %i3, %g1
211:
    mov     0x510, %o0
    stxa    %g1, [%l1 + %o0] 0x14
22:

    ! Map initial boot stack: 0xF00E0000 -> 0xE0000 (128 KB, mode 0x36)
    set     0xF00E0000, %o0
    srl     %o0, 0, %o0
    set     0x000E0000, %o1
    set     0x00020000, %o2
    call    db_map_append
    mov     0x36, %o3

    ! Scan ELF64 phdrs to compute max_va and map each PT_LOAD segment cleanly
    call    ofw_be64_pa
    add     %i0, 32, %o0                    ! phoff
    mov     %o0, %l2
    call    ofw_be16_pa
    add     %i0, 54, %o0                    ! phentsz
    mov     %o0, %l3
    call    ofw_be16_pa
    add     %i0, 56, %o0                    ! phnum
    mov     %o0, %l4
    set     0x00800000, %l5                 ! max_va = 8 MB
    clr     %l6                             ! i = 0
dnb_ph_loop:
    cmp     %l6, %l4
    bgeu    %xcc, dnb_ph_done
    nop
    mulx    %l6, %l3, %l7
    add     %l7, %l2, %l7
    add     %i0, %l7, %l7                   ! ph_pa
    call    ofw_be32_pa
    mov     %l7, %o0                        ! p_type
    cmp     %o0, 1                          ! PT_LOAD
    bne     %xcc, dnb_ph_next
    nop
    call    ofw_be64_pa
    add     %l7, 16, %o0                    ! va
    mov     %o0, %o4                        ! save va in %o4 (wait: next call clobbers %o4? ofw_be64_pa only touches %o0..%o2,%g1!)
    mov     %o0, %o5                        ! save va in %o5 (preserved by ofw_be64_pa)
    call    ofw_be64_pa
    add     %l7, 40, %o0                    ! msz
    mov     %o0, %o4                        ! %o4 = msz, %o5 = va
    add     %o5, %o4, %g1                   ! va + msz
    cmp     %g1, %l5
    bleu    %xcc, 3f
    nop
    mov     %g1, %l5                        ! max_va = va + msz
3:
    ! If (va & 0x3FFFFF) == 0 && msz <= 0x400000 -> map 4 MB nucleus (deduplicated)
    set     0x3FFFFF, %g1
    andcc   %o5, %g1, %g0
    bne     %xcc, 4f
    nop
    set     0x400000, %g1
    cmp     %o4, %g1
    bgu     %xcc, 4f
    nop
    mov     %o5, %l7                        ! save va in %l7
    call    db_map_has_va
    mov     %l7, %o0
    brnz    %o0, dnb_ph_next
    nop
    mov     %l7, %o0
    mov     %l7, %o1
    set     0x400000, %o2
    call    db_map_append
    mov     0x36, %o3
    ba,a    dnb_ph_next
4:
    ! Exact 8 KB page-aligned range (e.g. krtld)
    set     0x1FFF, %g1
    andn    %o5, %g1, %o0                   ! seg_s
    add     %o5, %o4, %o2
    add     %o2, %g1, %o2
    andn    %o2, %g1, %o2                   ! seg_e
    sub     %o2, %o0, %o2                   ! seg_e - seg_s
    mov     %o0, %o1
    call    db_map_append
    mov     0x36, %o3

dnb_ph_next:
    ba      dnb_ph_loop
    add     %l6, 1, %l6

dnb_ph_done:
    ! next_free = max(0x02000000, align_up_4m(max_va))
    set     0x3FFFFF, %g1
    add     %l5, %g1, %l5
    andn    %l5, %g1, %l5
    set     0x02000000, %g1
    cmp     %l5, %g1
    bgeu    %xcc, 5f
    nop
    mov     %g1, %l5
5:
    mov     0x500, %g1
    stxa    %l5, [%l1 + %g1] 0x14           ! phys_next = next_free
    mov     0x508, %g1
    stxa    %l5, [%l1 + %g1] 0x14           ! virt_next = next_free

    ! Map PROM + board locked dTLB TTEs
    set     0xF0000000, %o0
    srl     %o0, 0, %o0
    sethi   %hi(0x1FFF0000), %o1
    sllx    %o1, 12, %o1
    set     0x00080000, %o2
    call    db_map_append
    mov     0x0E, %o3
    call    db_install_board_locked_ttes
    nop

    ! Record BootFS pool (+ ramdisk-root if CD) in OF_SRAM_PHYS_USED (+0x8800)
    mov     DB_BOOTFS_POOL, %g1
    ldxa    [%l1 + %g1] 0x14, %l3           ! pool_pa
    brnz    %l3, 60f
    nop
    brz     %i2, 6f
    nop
    set     0x8800, %g1
    add     %l1, %g1, %l2
    stxa    %i3, [%l2 + %g0] 0x14           ! start = rd_pa
    add     %i3, %i4, %g1
    mov     8, %o0
    stxa    %g1, [%l2 + %o0] 0x14           ! end = rd_pa + rd_sz_aligned
    mov     0x524, %g1
    mov     1, %o0
    ba      6f
    stwa    %o0, [%l1 + %g1] 0x14           ! n_phys_used = 1
60:
    set     0x8800, %g1
    add     %l1, %g1, %l2
    stxa    %l3, [%l2 + %g0] 0x14           ! start = pool_pa
    ldxa    [%l1 + %g0] 0x14, %g1           ! end = mem_size (covers pool + ramdisk)
    brz     %i2, 61f
    nop
    add     %i3, %i4, %g1                   ! end = rd_pa + rd_sz_aligned
61:
    mov     8, %o0
    stxa    %g1, [%l2 + %o0] 0x14
    mov     0x524, %g1
    mov     1, %o0
    stwa    %o0, [%l1 + %g1] 0x14           ! n_phys_used = 1
6:
    ! Copy full ELF64 image for krtld/unix (/chosen elfheader-address & elfheader-length)
    set     0x1FFF, %g1
    add     %i1, %g1, %l2
    andn    %l2, %g1, %l2                   ! eh_sz = align_up_8k(elf_sz)
    mov     %l5, %l3                        ! eh_addr = next_free
    add     %l3, %l2, %l4                   ! eh_end
    mov     0x500, %g1
    stxa    %l4, [%l1 + %g1] 0x14           ! phys_next = eh_end
    mov     0x508, %g1
    stxa    %l4, [%l1 + %g1] 0x14           ! virt_next = eh_end
    ! Zero tail & copy elf_sz bytes to eh_addr
    mov     %l3, %o0
    call    ofw_pa_memset_zero
    mov     %l2, %o1
    mov     %l3, %o0
    mov     %i0, %o1
    call    ofw_pa_memcpy
    mov     %i1, %o2
    mov     %l3, %o0
    mov     %l3, %o1
    mov     %l2, %o2
    call    db_map_append
    mov     0x36, %o3

    ! Set /chosen Newboot properties in SRAM dyn_props
dnb_pc_ref:
    rd      %pc, %l6
    mov     0x620, %g1
    lduwa   [%l1 + %g1] 0x14, %l7           ! chosen_ph

    mov     %l7, %o0
    set     s_pr_eh_addr - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    mov     %l3, %o2                        ! (u32)eh_addr
    call    ofw_sram_setprop_u32
    mov     %i5, %o3

    mov     %l7, %o0
    set     s_pr_eh_len - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    mov     %l2, %o2                        ! (u32)eh_sz
    call    ofw_sram_setprop_u32
    mov     %i5, %o3

    mov     %l7, %o0
    set     s_pr_whoami - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    set     s_path_unix - dnb_pc_ref, %o2
    add     %l6, %o2, %o2
    call    ofw_sram_setprop_str_rom
    mov     %i5, %o3

    mov     %l7, %o0
    set     s_pr_implarch - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    set     s_val_sun4u - dnb_pc_ref, %o2
    add     %l6, %o2, %o2
    call    ofw_sram_setprop_str_rom
    mov     %i5, %o3

    ! fstype: "hsfs" if fb_type==2 else "ufs"
    mov     DB_BOOTFS_FB_TYPE, %g1
    lduwa   [%l1 + %g1] 0x14, %g1
    cmp     %g1, 2
    bne     %xcc, 71f
    nop
    set     s_val_hsfs - dnb_pc_ref, %o2
    ba,a    7f
71:
    set     s_val_ufs - dnb_pc_ref, %o2
7:
    mov     %l7, %o0
    set     s_pr_fstype - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    add     %l6, %o2, %o2
    call    ofw_sram_setprop_str_rom
    mov     %i5, %o3

    ! archive-fstype: "hsfs" if bootfs_mode==2 else "ufs"
    mov     DB_BOOTFS_MODE, %g1
    lduwa   [%l1 + %g1] 0x14, %g1
    cmp     %g1, 2
    bne     %xcc, 81f
    nop
    set     s_val_hsfs - dnb_pc_ref, %o2
    ba,a    8f
81:
    set     s_val_ufs - dnb_pc_ref, %o2
8:
    mov     %l7, %o0
    set     s_pr_archfs - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    add     %l6, %o2, %o2
    call    ofw_sram_setprop_str_rom
    mov     %i5, %o3

    ! bootfs = OF_IH_BOOTFS (0xE0000005)
    mov     %l7, %o0
    set     s_pr_bootfs - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    set     0xE0000005, %o2
    call    ofw_sram_setprop_u32
    mov     %i5, %o3

    ! Configure OF_SRAM_IHANDLES[5] (OF_IH_BOOTFS) and /ramdisk-root if is_ramdisk_root
    mov     0x1A0, %l2                      ! 0x100 + 5*32
    add     %l1, %l2, %l2                   ! &of_ihandles[5]
    mov     1, %g1
    stwa    %g1, [%l2 + %g0] 0x14           ! used = 1
    mov     -1, %g1
    mov     8, %o0
    stwa    %g1, [%l2 + %o0] 0x14           ! ide_unit = -1
    mov     16, %o0
    stxa    %g0, [%l2 + %o0] 0x14           ! seek_pos = 0
    mov     24, %o0
    stxa    %g0, [%l2 + %o0] 0x14           ! part_off = 0

    brz     %i2, dnb_disk_ih5
    nop
    ! Ramdisk-root: set /ramdisk-root existing, /chosen bootarchive, SRAM rd_pa/rd_size
    mov     0x60C, %g1
    lduwa   [%l1 + %g1] 0x14, %l3           ! rd_ph (pre-created by of_build_tree on CD)
    mov     4, %g1
    stwa    %l3, [%l2 + %g1] 0x14           ! ih[5].phandle = rd_ph
    mov     12, %g1
    mov     1, %o0
    stwa    %o0, [%l2 + %g1] 0x14           ! ih[5].is_ramdisk = 1
    set     0xFEE0, %g1
    stxa    %i3, [%l1 + %g1] 0x14           ! OF_SRAM_RD_PA = rd_pa (free SRAM, avoids M64_W/H & BOARD_FL2)
    set     0xFEE8, %g1
    stxa    %i4, [%l1 + %g1] 0x14           ! OF_SRAM_RD_SIZE = rd_sz_aligned
    ! Set /ramdisk-root "existing" = {rd_pa_hi, rd_pa_lo, rd_sz_hi, rd_sz_lo}
    set     DB_WS_PROPVAL, %l4
    add     %i5, %l4, %l4
    srlx    %i3, 32, %g1
    stwa    %g1, [%l4 + %g0] 0x14
    mov     4, %g1
    stwa    %i3, [%l4 + %g1] 0x14
    srlx    %i4, 32, %g1
    mov     8, %o0
    stwa    %g1, [%l4 + %o0] 0x14
    mov     12, %o0
    stwa    %i4, [%l4 + %o0] 0x14
    mov     %l3, %o0
    set     s_pr_existing - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    mov     %l4, %o2
    call    ofw_sram_setprop_pa
    mov     16, %o3
    ! Set /chosen "bootarchive" = "/ramdisk-root"
    mov     %l7, %o0
    set     s_pr_bootarch - dnb_pc_ref, %o1
    add     %l6, %o1, %o1
    set     s_val_rdroot - dnb_pc_ref, %o2
    add     %l6, %o2, %o2
    call    ofw_sram_setprop_str_rom
    mov     %i5, %o3
    set     s_msg_nb_rd - dnb_pc_ref, %o2
    ba      dnb_jump
    add     %l6, %o2, %o2

dnb_disk_ih5:
    mov     0x604, %g1
    lduwa   [%l1 + %g1] 0x14, %l3           ! disk_ph
    mov     4, %g1
    stwa    %l3, [%l2 + %g1] 0x14           ! ih[5].phandle = disk_ph
    mov     12, %g1
    stwa    %g0, [%l2 + %g1] 0x14           ! ih[5].is_ramdisk = 0
    mov     0x60C, %g1
    stwa    %g0, [%l1 + %g1] 0x14           ! rd_ph = 0
    set     0xFEE0, %g1
    stxa    %g0, [%l1 + %g1] 0x14
    set     0xFEE8, %g1
    stxa    %g0, [%l1 + %g1] 0x14
    set     s_msg_nb_ufs - dnb_pc_ref, %o2
    add     %l6, %o2, %o2

dnb_jump:
    ! Enter Solaris Newboot unix with boot stack 0xF00FE000 - 2047
    mov     %l0, %o0
    set     0xF00FE000 - 2047, %o1
    ba,a    db_enter_guest

dnb_fail:
    ret
    restore %g0, 0, %o0

! ==================== Main Pure-ASM Device Boot Entry ====================
! ofw_boot_device_asm(%o1 = unit [0=HDD, 2=CD])
! Called from ofw_boot_entry (PA 0x1FFF0002080) with MMU OFF and fresh CPU state.
ofw_boot_device_asm:
    ! Set up dedicated 64-bit physical stack & workspace in guest RAM
    setx    DB_SRAM_PA, %g1, %l0
    ldxa    [%l0 + %g0] 0x14, %l1           ! %l1 = of_mem_size
    set     0x08000000, %g1                 ! 128 MB
    cmp     %l1, %g1
    blu     %xcc, 1f
    nop
    set     0x03800000, %l2                 ! ws_pa = 56 MB (8 MB workspace: 56..64 MB)
    ba,a    2f
1:
    set     0x02400000, %g1                 ! fallback for 64 MB RAM
    sub     %l1, %g1, %l2
2:
    ! Set %sp = ws_pa + 0xF800 - 2047 (62 KB physical stack)
    set     0xF800 - 2047, %g1
    add     %l2, %g1, %sp
    ! Stash boot_unit in %l3, ws_pa in %l2, stage_pa = ws_pa + 8 MB in %l4, max_stage in %l5
    mov     %o1, %l3                        ! %l3 = unit (0 or 2)
    set     0x00800000, %g1
    add     %l2, %g1, %l4                   ! %l4 = stage_pa (64 MB on >=128 MB RAM)
    sub     %l1, %l4, %l5                   ! avail = mem_size - stage_pa
    set     0x04000000, %g1                 ! cap at 64 MB
    cmp     %l5, %g1
    bleu    %xcc, 3f
    nop
    mov     %g1, %l5                        ! %l5 = max_stage (<= 64 MB)
3:
    ! Invalidate 2 KB block sector cache & clear bootfs SRAM state
    call    ofw_blk_cache_invalidate
    nop
    mov     DB_BOOTFS_MODE, %g1
    stwa    %g0, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_FB_TYPE, %g1
    stwa    %g0, [%l0 + %g1] 0x14
    mov     0x518, %g1
    stwa    %g0, [%l0 + %g1] 0x14           ! align_4m = 0

db_pc_ref:
    rd      %pc, %l6                        ! %l6 = db_pc_ref (all ROM strings relative to %l6)

    ! ---- Set /chosen "bootpath" based on board_id, board_flags, boot_mode & unit ----
    mov     0x64, %g1
    lduwa   [%l0 + %g1] 0x14, %o0           ! board_id (1=SBUS, 2=SABRE, 3=HUMMINGBIRD, 4=PSYCHO)
    mov     0x600, %g1
    lduwa   [%l0 + %g1] 0x14, %o1           ! board_flags
    mov     0x624, %g1
    lduwa   [%l0 + %g1] 0x14, %o3           ! boot_mode (3=SYM53C875 GLM/GLMB)
    cmp     %l3, 2
    be      %xcc, db_bp_cd
    nop
    ! HDD bootpath (:a)
    cmp     %o0, 1
    be      %xcc, 10f
    nop
    cmp     %o0, 3
    be      %xcc, 11f
    nop
    cmp     %o0, 4
    be      %xcc, 16f
    nop
    and     %o1, 7, %g1
    cmp     %g1, 7                          ! Netra t1 (mach_id == 7): /pci@1f,4000/scsi@2
    be      %xcc, 16f
    nop
    cmp     %o3, 3
    be      %xcc, 18f
    nop
    set     s_bp_u5_disk - db_pc_ref, %o2
    ba,a    db_bp_set
18:
    set     s_bp_u5_glm_disk - db_pc_ref, %o2
    ba,a    db_bp_set
16:
    set     s_bp_psy_disk - db_pc_ref, %o2
    ba,a    db_bp_set
11:
    set     s_bp_hb_disk - db_pc_ref, %o2
    ba,a    db_bp_set
10:
    andcc   %o1, 0x100, %g0                 ! HAS_FAS?
    bne     %xcc, 12f
    nop
    set     s_bp_esp_disk - db_pc_ref, %o2
    ba,a    db_bp_set
12:
    set     s_bp_fas_disk - db_pc_ref, %o2
    ba,a    db_bp_set

db_bp_cd:
    ! CD-ROM default bootpath (:f)
    cmp     %o0, 1
    be      %xcc, 13f
    nop
    cmp     %o0, 3
    be      %xcc, 14f
    nop
    cmp     %o0, 4
    be      %xcc, 17f
    nop
    and     %o1, 7, %g1
    cmp     %g1, 7                          ! Netra t1 (mach_id == 7): /pci@1f,4000/scsi@3
    be      %xcc, 17f
    nop
    cmp     %o3, 3
    be      %xcc, 19f
    nop
    set     s_bp_u5_cd - db_pc_ref, %o2
    ba,a    db_bp_set
19:
    set     s_bp_u5_glm_cd - db_pc_ref, %o2
    ba,a    db_bp_set
17:
    set     s_bp_psy_cd - db_pc_ref, %o2
    ba,a    db_bp_set
14:
    set     s_bp_hb_cd - db_pc_ref, %o2
    ba,a    db_bp_set
13:
    andcc   %o1, 0x100, %g0
    bne     %xcc, 15f
    nop
    set     s_bp_esp_cd - db_pc_ref, %o2
    ba,a    db_bp_set
15:
    set     s_bp_fas_cd - db_pc_ref, %o2

db_bp_set:
    mov     0x620, %g1
    lduwa   [%l0 + %g1] 0x14, %o0           ! chosen_ph
    set     s_pr_bootpath - db_pc_ref, %o1
    add     %l6, %o1, %o1
    add     %l6, %o2, %o2
    call    ofw_sram_setprop_str_rom
    mov     %l2, %o3
    ! If OF_SRAM_BOOT_PATH (+0x630) is non-empty, set /chosen "bootargs"
    mov     0x630, %g1
    lduba   [%l0 + %g1] 0x14, %g1
    brz     %g1, db_try_ufs
    nop
    mov     0x620, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    set     s_pr_bootargs - db_pc_ref, %o1
    add     %l6, %o1, %o1
    call    ofw_sram_setprop_str_pa
    add     %l0, 0x630, %o2

! ==================== PATH 1: UFS1 / UFS2 Slice ====================
db_try_ufs:
    cmp     %l3, 2
    be      %xcc, 20f
    mov     5, %o2                          ! slice 5 (:f) for CD-ROM
    clr     %o2                             ! slice 0 (:a) for HDD
20:
    call    ofw_vtoc_slice_offset
    mov     %l3, %o1
    brz     %o1, db_try_iso
    mov     %o2, %l7                        ! %l7 = part_off
    ! Populate UFS_FS BOOT_DEV at ws_pa + DB_WS_UFS0
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_pa_memset_zero
    mov     128, %o1
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     4, %g1
    stwa    %l3, [%o0 + %g1] 0x14           ! unit
    mov     8, %g1
    stxa    %l7, [%o0 + %g1] 0x14           ! part_off
    call    ofw_ufs_mount
    mov     %l2, %o1
    brz     %o0, db_try_iso
    nop

    ! Check /.SUNW-boot-redirect on CD-ROM (:f -> :b)
    cmp     %l3, 2
    bne     %xcc, db_ufs_loaders
    nop
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_redir - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1                        ! path_pa
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_ufs_loaders
    nop
    ! Read /.SUNW-boot-redirect into DB_WS_REDIR (max 64 B)
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    ! %o1 already has ino!
    set     DB_WS_REDIR, %o2
    add     %l2, %o2, %o2
    mov     64, %o3
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brz     %o0, db_ufs_loaders
    nop
    brz     %o1, db_ufs_loaders
    nop
    set     DB_WS_REDIR, %g1
    add     %l2, %g1, %g1
    lduba   [%g1 + %g0] 0x14, %o2           ! first char ('0'..'7')
    cmp     %o2, 0x30                       ! '0'
    blu     %xcc, db_ufs_loaders
    nop
    cmp     %o2, 0x37                       ! '7'
    bgu     %xcc, db_ufs_loaders
    nop
    sub     %o2, 0x30, %o2                  ! new_slice (0..7)
    mov     %o2, %i0                        ! save new_slice in %i0
    call    ofw_vtoc_slice_offset
    mov     %l3, %o1
    brz     %o1, db_ufs_loaders
    nop
    mov     %o2, %l7                        ! updated part_off
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     8, %g1
    stxa    %l7, [%o0 + %g1] 0x14
    call    ofw_ufs_mount
    mov     %l2, %o1
    brz     %o0, db_try_iso
    nop
    ! Update /chosen bootpath trailing slice letter to ('a' + new_slice)
    ! Copy current CD bootpath string into DB_WS_PROPVAL and patch last char
    set     DB_WS_PROPVAL, %o0
    add     %l2, %o0, %o0
    mov     0x64, %g1
    lduwa   [%l0 + %g1] 0x14, %o2
    mov     0x600, %g1
    lduwa   [%l0 + %g1] 0x14, %o3
    cmp     %o2, 1
    be      %xcc, 21f
    nop
    cmp     %o2, 3
    be      %xcc, 22f
    nop
    cmp     %o2, 4
    be      %xcc, 25f
    nop
    set     s_bp_u5_cd - db_pc_ref, %o1
    ba,a    24f
25:
    set     s_bp_psy_cd - db_pc_ref, %o1
    ba,a    24f
22:
    set     s_bp_hb_cd - db_pc_ref, %o1
    ba,a    24f
21:
    andcc   %o3, 0x100, %g0
    bne     %xcc, 23f
    nop
    set     s_bp_esp_cd - db_pc_ref, %o1
    ba,a    24f
23:
    set     s_bp_fas_cd - db_pc_ref, %o1
24:
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    call    ofw_pa_strlen
    nop
    sub     %o0, 1, %o3                     ! index of 'f'
    add     %i0, 0x61, %g1                  ! 'a' + new_slice
    set     DB_WS_PROPVAL, %o2
    add     %l2, %o2, %o2
    stba    %g1, [%o2 + %o3] 0x14
    mov     0x620, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    set     s_pr_bootpath - db_pc_ref, %o1
    call    ofw_sram_setprop_str_pa
    add     %l6, %o1, %o1

db_ufs_loaders:
    ! 1a. Try /platform/sun4u/ufsboot (Solaris 8/9)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_ufsboot - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_ufs_ofwboot
    nop
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o2                        ! stage_pa
    mov     %l5, %o3                        ! max_stage
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brz     %o0, db_ufs_ofwboot
    nop
    mov     %l4, %o0
    ! %o1 = elf_sz
    clr     %o2                             ! align_4m = 0
    set     s_msg_ufsboot - db_pc_ref, %o3
    add     %l6, %o3, %o3
    call    db_finish_std_elf
    clr     %o4                             ! is_linux_iso = 0

db_ufs_ofwboot:
    ! 1b. Try /ofwboot (NetBSD / OpenBSD)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_ofwboot - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_ufs_fbsd
    nop
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o2
    mov     %l5, %o3
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brz     %o0, db_ufs_fbsd
    nop
    mov     %l4, %o0
    clr     %o2                             ! align_4m = 0
    set     s_msg_ofwboot - db_pc_ref, %o3
    add     %l6, %o3, %o3
    call    db_finish_std_elf
    clr     %o4

db_ufs_fbsd:
    ! 1c. Try /boot/loader (FreeBSD, requires align_4m = 1)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_fbsd - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_ufs_newboot
    nop
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o2
    mov     %l5, %o3
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brz     %o0, db_ufs_newboot
    nop
    mov     %l4, %o0
    mov     1, %o2                          ! align_4m = 1 (FreeBSD)
    set     s_msg_fbsd - db_pc_ref, %o3
    add     %l6, %o3, %o3
    call    db_finish_std_elf
    clr     %o4

db_ufs_newboot:
    ! 1d. Try /platform/sun4u/boot_archive (Solaris 10 UFS installed disk or CD UFS slice)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_archive - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_try_iso
    nop
    mov     %o1, %i1                        ! %i1 = archive_ino
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_inode_info
    mov     %l2, %o2
    brz     %o0, db_try_iso
    nop
    brz     %o2, db_try_iso
    mov     %o2, %i2                        ! %i2 = arch_sz

    ! Distinguish CD-ROM (load archive into top of RAM) vs installed HDD (on-demand dev_type=2!)
    cmp     %l3, 2
    bne     %xcc, db_ufs_nb_disk
    nop
    ! CD-ROM UFS boot_archive -> load into top of guest RAM
    set     0x1FFF, %g1
    add     %i2, %g1, %i3
    andn    %i3, %g1, %i3                   ! %i3 = rd_sz_aligned
    set     0x04000000, %g1
    add     %i3, %g1, %g1
    cmp     %g1, %l1                        ! rd_sz_aligned + 64 MB > mem_size?
    bgu     %xcc, db_oom_arch
    nop
    sub     %l1, %i3, %i4
    set     0x3FFFFF, %g1
    andn    %i4, %g1, %i4                   ! %i4 = rd_pa (4 MB aligned)
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     %i1, %o1                        ! archive_ino
    mov     %i4, %o2                        ! dst_pa = rd_pa
    mov     %i3, %o3
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brz     %o0, db_try_iso
    nop
    ! Mount archive from RAM (dev_type=1) & boot unix (fb_type=1 UFS)
    mov     %i4, %o0                        ! rd_pa
    mov     %i2, %o1                        ! arch_sz
    mov     %i3, %o2                        ! rd_sz_aligned
    mov     1, %o3                          ! is_ramdisk_root = 1
    mov     1, %o4                          ! fb_type = 1 (UFS at DB_WS_UFS0)
    ba,a    db_boot_nb_ram

db_ufs_nb_disk:
    ! Installed UFS disk Newboot (e.g. Solaris 10 U8): ZERO 83 MB copy!
    ! Mount boot_archive on-demand via dev_type = 2 (parent_ufs=DB_WS_UFS0, parent_ino=%i1)
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    call    ofw_pa_memset_zero
    mov     128, %o1
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    mov     2, %g1
    stwa    %g1, [%o0 + %g0] 0x14           ! dev_type = 2 (UFS inode backed)
    set     DB_WS_UFS0, %g1
    add     %l2, %g1, %g1
    mov     0x20, %o1
    stxa    %g1, [%o0 + %o1] 0x14           ! parent_ufs_pa
    mov     0x28, %o1
    stwa    %i1, [%o0 + %o1] 0x14           ! parent_ino = archive_ino
    mov     0x30, %o1
    stxa    %i2, [%o0 + %o1] 0x14           ! parent_ino_sz = arch_sz
    ! Record SRAM BootFS info (mode 3 = on-demand UFS archive on disk)
    mov     DB_BOOTFS_MODE, %g1
    mov     3, %o1
    stwa    %o1, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_UNIT, %g1
    stwa    %l3, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_PA, %g1
    stxa    %l7, [%l0 + %g1] 0x14           ! root slice part_off
    mov     DB_BOOTFS_SIZE, %g1
    stxa    %i1, [%l0 + %g1] 0x14           ! archive_ino
    mov     DB_BOOTFS_FB_OFF, %g1
    stxa    %l7, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_FB_TYPE, %g1
    mov     1, %o1
    stwa    %o1, [%l0 + %g1] 0x14
    ! Try reading /platform/sun4u/kernel/sparcv9/unix from boot_archive UFS first
    call    ofw_ufs_mount
    mov     %l2, %o1
    brz     %o0, db_ufs_nb_disk_fb
    nop
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_unix - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_ufs_nb_disk_fb
    nop
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o2                        ! stage_pa
    mov     %l5, %o3                        ! max_stage
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brnz    %o0, db_ufs_nb_disk_go
    nop
db_ufs_nb_disk_fb:
    ! Fallback: read /platform/sun4u/kernel/sparcv9/unix directly from root UFS
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_unix - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_try_iso
    nop
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o2
    mov     %l5, %o3
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brz     %o0, db_try_iso
    nop
db_ufs_nb_disk_go:
    mov     %l4, %o0                        ! elf_pa
    ! %o1 = elf_sz
    clr     %o2                             ! is_ramdisk_root = 0
    clr     %o3                             ! rd_pa = 0
    clr     %o4                             ! rd_sz_aligned = 0
    call    db_finish_newboot
    mov     %l2, %o5                        ! ws_pa

! ==================== PATH 2: ISO-9660 + Rock Ridge ====================
db_try_iso:
    ! Slice 0 offset (or 0 if no VTOC)
    mov     %l3, %o1
    call    ofw_vtoc_slice_offset
    clr     %o2
    brnz    %o1, 30f
    mov     %o2, %l7
    clr     %l7
30:
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    call    ofw_pa_memset_zero
    mov     96, %o1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    mov     4, %g1
    stwa    %l3, [%o0 + %g1] 0x14           ! unit
    mov     8, %g1
    stxa    %l7, [%o0 + %g1] 0x14           ! part_off
    call    ofw_iso_mount
    mov     %l2, %o1
    brz     %o0, db_try_aout
    nop

    ! 2a. Try /platform/sun4u/boot_archive (Solaris 10/11 ISO Newboot)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_archive - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    call    ofw_iso_lookup
    mov     %l2, %o2
    brz     %o0, db_iso_fbsd
    nop
    brnz    %o3, db_iso_fbsd                ! is_dir?
    nop
    brz     %o2, db_iso_fbsd                ! arch_sz == 0?
    nop
    mov     %o1, %i1                        ! arch_off
    mov     %o2, %i2                        ! arch_sz
    set     0x1FFF, %g1
    add     %i2, %g1, %i3
    andn    %i3, %g1, %i3                   ! rd_sz_aligned
    set     0x04000000, %g1
    add     %i3, %g1, %g1
    cmp     %g1, %l1
    bgu     %xcc, db_oom_arch
    nop
    sub     %l1, %i3, %i4
    set     0x3FFFFF, %g1
    andn    %i4, %g1, %i4                   ! rd_pa
    ! Read boot_archive from ISO into rd_pa
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    mov     %i1, %o1                        ! arch_off
    mov     %i2, %o2                        ! arch_sz
    mov     %i4, %o3                        ! rd_pa
    call    ofw_dev_read
    mov     %l2, %o4
    brz     %o0, db_iso_fbsd
    nop
    mov     %i4, %o0                        ! rd_pa
    mov     %i2, %o1                        ! arch_sz
    mov     %i3, %o2                        ! rd_sz_aligned
    mov     1, %o3                          ! is_ramdisk_root = 1
    mov     2, %o4                          ! fb_type = 2 (ISO at DB_WS_ISO0)
    ba,a    db_boot_nb_ram

db_iso_fbsd:
    ! 2b. Try /boot/loader (FreeBSD ISO, align_4m = 1)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_fbsd - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    call    ofw_iso_lookup
    mov     %l2, %o2
    brz     %o0, db_iso_ofwboot
    nop
    brnz    %o3, db_iso_ofwboot
    nop
    brz     %o2, db_iso_ofwboot
    nop
    cmp     %o2, %l5
    bgu     %xcc, db_iso_ofwboot
    nop
    mov     %o2, %i1                        ! elf_sz
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    ! %o1 = off, %o2 = len
    mov     %l4, %o3                        ! stage_pa
    call    ofw_dev_read
    mov     %l2, %o4
    brz     %o0, db_iso_ofwboot
    nop
    mov     %l4, %o0
    mov     %i1, %o1
    mov     1, %o2                          ! align_4m = 1
    set     s_msg_bsd_iso - db_pc_ref, %o3
    add     %l6, %o3, %o3
    call    db_finish_std_elf
    clr     %o4

db_iso_ofwboot:
    ! 2c. Try /ofwboot (NetBSD / OpenBSD ISO)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_ofwboot - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    call    ofw_iso_lookup
    mov     %l2, %o2
    brz     %o0, db_iso_linux
    nop
    brnz    %o3, db_iso_linux
    nop
    brz     %o2, db_iso_linux
    nop
    cmp     %o2, %l5
    bgu     %xcc, db_iso_linux
    nop
    mov     %o2, %i1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o3
    call    ofw_dev_read
    mov     %l2, %o4
    brz     %o0, db_iso_linux
    nop
    mov     %l4, %o0
    mov     %i1, %o1
    clr     %o2
    set     s_msg_bsd_iso - db_pc_ref, %o3
    add     %l6, %o3, %o3
    call    db_finish_std_elf
    clr     %o4

db_iso_linux:
    ! 2d. Try /install/vmlinux (+ optional /install/initrd.gz, Linux HdrS)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_vmlinux - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    call    ofw_iso_lookup
    mov     %l2, %o2
    brz     %o0, db_try_aout
    nop
    brnz    %o3, db_try_aout
    nop
    brz     %o2, db_try_aout
    nop
    cmp     %o2, %l5
    bgu     %xcc, db_try_aout
    nop
    mov     %o2, %i1                        ! elf_sz
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o3                        ! stage_pa
    call    ofw_dev_read
    mov     %l2, %o4
    brz     %o0, db_try_aout
    nop
    ! Load vmlinux segments & base maps (is_linux_iso = 1 -> returns entry_pc)
    mov     %l4, %o0
    mov     %i1, %o1
    clr     %o2
    clr     %o3
    call    db_finish_std_elf
    mov     1, %o4
    brz     %o0, db_try_aout
    mov     %o0, %i1                        ! %i1 = entry_pc
    ! Extend identity map past 8 MB to kmap_end = min(mem_size, 40 MB)
    set     0x00800000, %o0
    cmp     %l1, %o0
    bleu    %xcc, db_lin_initrd
    nop
    set     0x02800000, %i2                 ! 40 MB
    cmp     %l1, %i2
    bgeu    %xcc, 31f
    nop
    mov     %l1, %i2
31:
    set     0x00800000, %o0
    mov     %o0, %o1
    sub     %i2, %o0, %o2
    call    db_map_append
    mov     0x36, %o3
    mov     0x500, %g1
    stxa    %i2, [%l0 + %g1] 0x14           ! phys_next = kmap_end
    mov     0x508, %g1
    stxa    %i2, [%l0 + %g1] 0x14           ! virt_next = kmap_end

db_lin_initrd:
    ! Look up /install/initrd.gz and load at PA 0x10000000 (256 MB)
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_initrd - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    call    ofw_iso_lookup
    mov     %l2, %o2
    brz     %o0, db_lin_bootargs
    nop
    brnz    %o3, db_lin_bootargs
    nop
    brz     %o2, db_lin_bootargs
    nop
    mov     %o1, %i2                        ! rd_off
    mov     %o2, %i3                        ! rd_sz
    set     0x1FFF, %g1
    add     %i3, %g1, %i4
    andn    %i4, %g1, %i4                   ! rd_sz_aligned
    set     0x10000000, %i5                 ! rd_pa = 256 MB
    add     %i5, %i4, %g1
    cmp     %g1, %l1                        ! rd_pa + rd_sz_aligned <= mem_size?
    bgu     %xcc, db_lin_bootargs
    nop
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    mov     %i2, %o1
    mov     %i3, %o2
    mov     %i5, %o3                        ! dst_pa = rd_pa
    call    ofw_dev_read
    mov     %l2, %o4
    brz     %o0, db_lin_bootargs
    nop
    ! Map initrd in of_maps[]
    mov     %i5, %o0
    mov     %i5, %o1
    mov     %i4, %o2
    call    db_map_append
    mov     0x36, %o3
    ! Patch Linux HdrS header at PA 0x404008 if magic == "HdrS" (0x48647253)
    set     0x404038, %g1
    cmp     %g1, %l1
    bgu     %xcc, db_lin_chosen_rd
    nop
    set     0x404008, %o0
    call    ofw_be32_pa
    nop
    set     0x48647253, %g1                 ! "HdrS"
    cmp     %o0, %g1
    bne     %xcc, db_lin_chosen_rd
    nop
    ! hdr_img = rd_pa - OF_SRAM_PHYS_NEXT + 0x00400000
    mov     0x500, %g1
    ldxa    [%l0 + %g1] 0x14, %o1           ! phys_next
    sub     %i5, %o1, %o1
    set     0x00400000, %g1
    add     %o1, %g1, %o1                   ! hdr_img
    set     0x404008, %o2
    mov     0x10, %g1
    stwa    %o1, [%o2 + %g1] 0x14           ! +0x10 sparc_ramdisk_image (u32)
    mov     0x14, %g1
    stwa    %i3, [%o2 + %g1] 0x14           ! +0x14 sparc_ramdisk_size (u32)
    mov     0x28, %g1
    stxa    %o1, [%o2 + %g1] 0x14           ! +0x28 sparc_ramdisk_image64 (u64)

db_lin_chosen_rd:
    ! Set /chosen linux,initrd-start and linux,initrd-end (u32[2] = {0, addr})
    set     DB_WS_PROPVAL, %o2
    add     %l2, %o2, %o2
    stwa    %g0, [%o2 + %g0] 0x14
    mov     4, %g1
    stwa    %i5, [%o2 + %g1] 0x14
    mov     0x620, %g1
    lduwa   [%l0 + %g1] 0x14, %o0           ! chosen_ph
    set     s_pr_ird_start - db_pc_ref, %o1
    add     %l6, %o1, %o1
    call    ofw_sram_setprop_pa
    mov     8, %o3

    set     DB_WS_PROPVAL, %o2
    add     %l2, %o2, %o2
    stwa    %g0, [%o2 + %g0] 0x14
    add     %i5, %i3, %o4                   ! rd_pa + rd_sz
    mov     4, %g1
    stwa    %o4, [%o2 + %g1] 0x14
    mov     0x620, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    set     s_pr_ird_end - db_pc_ref, %o1
    add     %l6, %o1, %o1
    call    ofw_sram_setprop_pa
    mov     8, %o3

db_lin_bootargs:
    ! Set /chosen bootargs (if OF_SRAM_BOOT_PATH empty, default console=ttyS0/ttyS1,9600 ---)
    mov     0x630, %g1
    lduba   [%l0 + %g1] 0x14, %g1
    brnz    %g1, db_lin_go
    nop
    mov     0x64, %g1
    lduwa   [%l0 + %g1] 0x14, %g1           ! board_id
    cmp     %g1, 1                          ! SBus -> ttyS0, Sabre/Hummingbird -> ttyS1
    bne     %xcc, 321f
    nop
    set     s_lin_ba_sbus - db_pc_ref, %o2
    ba,a    32f
321:
    set     s_lin_ba_sabre - db_pc_ref, %o2
32:
    mov     0x620, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    set     s_pr_bootargs - db_pc_ref, %o1
    add     %l6, %o1, %o1
    add     %l6, %o2, %o2
    call    ofw_sram_setprop_str_rom
    mov     %l2, %o3

db_lin_go:
    mov     %i1, %o0                        ! entry_pc
    set     0x000FE000 - 2047, %o1
    set     s_msg_linux - db_pc_ref, %o2
    ba      db_enter_guest
    add     %l6, %o2, %o2

! ==================== Shared RAM boot_archive Newboot Helper ====================
! Entered with: %o0=rd_pa, %o1=arch_sz, %o2=rd_sz_aligned, %o3=is_ramdisk_root, %o4=fb_type
! Preserves %l0=DB_SRAM_PA, %l1=mem_size, %l2=ws_pa, %l3=unit, %l4=stage_pa, %l5=max_stage, %l6=db_pc_ref, %l7=part_off
db_boot_nb_ram:
    mov     %o0, %i0                        ! rd_pa
    mov     %o1, %i1                        ! arch_sz
    mov     %o2, %i2                        ! rd_sz_aligned
    mov     %o3, %i3                        ! is_ramdisk_root
    mov     %o4, %i4                        ! fb_type (1=UFS, 2=ISO)
    ! Try mounting RAM archive as UFS first
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    call    ofw_pa_memset_zero
    mov     128, %o1
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    mov     1, %g1
    stwa    %g1, [%o0 + %g0] 0x14           ! dev_type = 1 (RAM buffer)
    mov     0x10, %g1
    stxa    %i0, [%o0 + %g1] 0x14           ! mem_pa = rd_pa
    mov     0x18, %g1
    stxa    %i1, [%o0 + %g1] 0x14           ! mem_size = arch_sz
    call    ofw_ufs_mount
    mov     %l2, %o1
    brz     %o0, db_nb_ram_try_iso
    nop
    ! Archive is UFS in RAM (bootfs_mode = 1)
    mov     DB_BOOTFS_MODE, %g1
    mov     1, %o1
    stwa    %o1, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_UNIT, %g1
    stwa    %l3, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_PA, %g1
    stxa    %i0, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_SIZE, %g1
    stxa    %i1, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_FB_OFF, %g1
    stxa    %l7, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_FB_TYPE, %g1
    stwa    %i4, [%l0 + %g1] 0x14
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_unix - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_nb_ram_fb
    nop
    set     DB_WS_RDUFS, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o2
    mov     %l5, %o3
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brnz    %o0, db_nb_ram_go
    nop
    ba,a    db_nb_ram_fb

db_nb_ram_try_iso:
    set     DB_WS_RDISO, %o0
    add     %l2, %o0, %o0
    call    ofw_pa_memset_zero
    mov     96, %o1
    set     DB_WS_RDISO, %o0
    add     %l2, %o0, %o0
    mov     1, %g1
    stwa    %g1, [%o0 + %g0] 0x14           ! dev_type = 1 (RAM buffer)
    mov     0x10, %g1
    stxa    %i0, [%o0 + %g1] 0x14
    mov     0x18, %g1
    stxa    %i1, [%o0 + %g1] 0x14
    call    ofw_iso_mount
    mov     %l2, %o1
    brz     %o0, db_nb_ram_fb
    nop
    ! Archive is ISO/HSFS in RAM (bootfs_mode = 2)
    mov     DB_BOOTFS_MODE, %g1
    mov     2, %o1
    stwa    %o1, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_UNIT, %g1
    stwa    %l3, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_PA, %g1
    stxa    %i0, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_SIZE, %g1
    stxa    %i1, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_FB_OFF, %g1
    stxa    %l7, [%l0 + %g1] 0x14
    mov     DB_BOOTFS_FB_TYPE, %g1
    stwa    %i4, [%l0 + %g1] 0x14
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_unix - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_RDISO, %o0
    add     %l2, %o0, %o0
    call    ofw_iso_lookup
    mov     %l2, %o2
    brz     %o0, db_nb_ram_fb
    nop
    brnz    %o3, db_nb_ram_fb
    nop
    brz     %o2, db_nb_ram_fb
    nop
    mov     %o2, %i5                        ! elf_sz
    set     DB_WS_RDISO, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o3
    call    ofw_dev_read
    mov     %l2, %o4
    brz     %o0, db_nb_ram_fb
    nop
    ba      db_nb_ram_go
    mov     %i5, %o1

db_nb_ram_fb:
    ! Fallback to outer filesystem (fb_type: 1=DB_WS_UFS0, 2=DB_WS_ISO0)
    cmp     %i4, 1
    bne     %xcc, 40f
    nop
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_unix - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    call    ofw_ufs_lookup
    mov     %l2, %o2
    brz     %o0, db_boot_fail
    nop
    set     DB_WS_UFS0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o2
    mov     %l5, %o3
    call    ofw_ufs_read_inode
    mov     %l2, %o4
    brnz    %o0, db_nb_ram_go
    nop
    ba,a    db_boot_fail
40:
    set     DB_WS_PATH, %o0
    add     %l2, %o0, %o0
    set     s_path_unix - db_pc_ref, %o1
    call    db_copy_rom_to_pa
    add     %l6, %o1, %o1
    mov     %o0, %o1
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    call    ofw_iso_lookup
    mov     %l2, %o2
    brz     %o0, db_boot_fail
    nop
    brnz    %o3, db_boot_fail
    nop
    mov     %o2, %i5
    set     DB_WS_ISO0, %o0
    add     %l2, %o0, %o0
    mov     %l4, %o3
    call    ofw_dev_read
    mov     %l2, %o4
    brz     %o0, db_boot_fail
    nop
    mov     %i5, %o1

db_nb_ram_go:
    mov     %l4, %o0                        ! elf_pa
    ! %o1 = elf_sz
    mov     %i3, %o2                        ! is_ramdisk_root
    mov     %i0, %o3                        ! rd_pa
    mov     %i2, %o4                        ! rd_sz_aligned
    call    db_finish_newboot
    mov     %l2, %o5
    ba,a    db_boot_fail

! ==================== PATH 4: Sun SPARC a.out Bootblock (sectors 1..15) ====================
db_try_aout:
    set     DB_WS_AOUT, %o4
    add     %l2, %o4, %o4                   ! buf_pa
    mov     %l3, %o1                        ! unit
    mov     512, %o2                        ! sector 1 (offset 0x200)
    set     7680, %o3                       ! 15 * 512 bytes
    call    ofw_blk_read_bytes
    mov     1, %o5                          ! dst_is_pa = 1
    brz     %o1, db_boot_fail
    nop
    set     DB_WS_AOUT, %i0
    add     %l2, %i0, %i0
    call    ofw_be32_pa
    mov     %i0, %o0                        ! magic
    set     0x01030107, %g1
    cmp     %o0, %g1
    bne     %xcc, db_boot_fail
    nop
    call    ofw_be32_pa
    add     %i0, 4, %o0                     ! a_text
    brz     %o0, db_boot_fail
    mov     %o0, %i1
    call    ofw_be32_pa
    add     %i0, 8, %o0                     ! a_data
    add     %i1, %o0, %i1                   ! filesz = a_text + a_data
    set     7648, %g1                       ! 7680 - 32
    cmp     %i1, %g1
    bgu     %xcc, db_boot_fail
    nop
    call    ofw_be32_pa
    add     %i0, 12, %o0                    ! a_bss
    mov     %o0, %i2
    call    ofw_be32_pa
    add     %i0, 20, %o0                    ! a_entry
    set     0x4000, %g1
    cmp     %o0, %g1
    blu     %xcc, db_boot_fail
    mov     %o0, %i3                        ! %i3 = a_entry
    add     %i3, %i1, %g1
    add     %g1, %i2, %g1
    cmp     %g1, %l1                        ! entry + filesz + bss <= mem_size
    bgu     %xcc, db_boot_fail
    nop
    ! Copy a_text + a_data to PA a_entry, zero a_bss
    mov     %i3, %o0
    add     %i0, 32, %o1
    call    ofw_pa_memcpy
    mov     %i1, %o2
    add     %i3, %i1, %o0
    call    ofw_pa_memset_zero
    mov     %i2, %o1
    ! Standard OBP maps + board locked TTEs (0..8MB, PROM, EEPROM/SBus)
    mov     0x30, %g1
    stwa    %g0, [%l0 + %g1] 0x14
    mov     0x500, %g1
    set     0x00800000, %o0
    stxa    %o0, [%l0 + %g1] 0x14
    mov     0x508, %g1
    stxa    %o0, [%l0 + %g1] 0x14
    mov     0x510, %g1
    stxa    %g0, [%l0 + %g1] 0x14
    mov     0x518, %g1
    stwa    %g0, [%l0 + %g1] 0x14
    mov     0x524, %g1
    stwa    %g0, [%l0 + %g1] 0x14
    mov     0x528, %g1
    stwa    %g0, [%l0 + %g1] 0x14
    ! Clear dynamic ihandles (6..31)
    mov     6, %o0
50:
    sllx    %o0, 5, %g1
    add     %g1, 0x100, %g1
    stwa    %g0, [%l0 + %g1] 0x14
    add     %o0, 1, %o0
    cmp     %o0, 32
    blu     %xcc, 50b
    nop
    clr     %o0
    clr     %o1
    set     0x00800000, %o2
    call    db_map_append
    mov     0x36, %o3
    set     0xF0000000, %o0
    srl     %o0, 0, %o0
    sethi   %hi(0x1FFF0000), %o1
    sllx    %o1, 12, %o1
    set     0x00080000, %o2
    call    db_map_append
    mov     0x0E, %o3
    call    db_install_board_locked_ttes
    nop
    mov     %i3, %o0                        ! entry = a_entry
    set     0x000FE000 - 2047, %o1
    set     s_msg_aout - db_pc_ref, %o2
    ba      db_enter_guest
    add     %l6, %o2, %o2

db_oom_arch:
    set     s_msg_oom_arch - db_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %l6, %o1, %o1
db_boot_fail:
    set     s_msg_boot_fail - db_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %l6, %o1, %o1
    hcall   2
    ba      db_boot_fail
    nop

! ==================== Read-Only Strings ====================
s_pr_bootpath:   .asciz "bootpath"
s_pr_bootargs:   .asciz "bootargs"
s_pr_eh_addr:    .asciz "elfheader-address"
s_pr_eh_len:     .asciz "elfheader-length"
s_pr_whoami:     .asciz "whoami"
s_pr_implarch:   .asciz "impl-arch-name"
s_pr_fstype:     .asciz "fstype"
s_pr_archfs:     .asciz "archive-fstype"
s_pr_bootfs:     .asciz "bootfs"
s_pr_existing:   .asciz "existing"
s_pr_bootarch:   .asciz "bootarchive"
s_pr_ird_start:  .asciz "linux,initrd-start"
s_pr_ird_end:    .asciz "linux,initrd-end"

s_val_sun4u:     .asciz "sun4u"
s_val_ufs:       .asciz "ufs"
s_val_hsfs:      .asciz "hsfs"
s_val_rdroot:    .asciz "/ramdisk-root"

s_bp_u5_disk:    .asciz "/pci@1f,0/pci@1,1/ide@3/disk@0,0:a"
s_bp_u5_cd:      .asciz "/pci@1f,0/pci@1,1/ide@3/cdrom@2,0:f"
s_bp_u5_glm_disk: .asciz "/pci@1f,0/pci@1,0/scsi@1,0/disk@0,0:a"
s_bp_u5_glm_cd:   .asciz "/pci@1f,0/pci@1,0/scsi@1,1/disk@6,0:f"
s_bp_hb_disk:    .asciz "/pci@1f,0/ide@d/disk@0,0:a"
s_bp_hb_cd:      .asciz "/pci@1f,0/ide@d/cdrom@2,0:f"
s_bp_esp_disk:   .asciz "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd@0,0:a"
s_bp_esp_cd:     .asciz "/sbus@1f,0/espdma@e,8400000/esp@e,8800000/sd@6,0:f"
s_bp_fas_disk:   .asciz "/sbus@1f,0/SUNW,fas@e,8800000/sd@0,0:a"
s_bp_fas_cd:     .asciz "/sbus@1f,0/SUNW,fas@e,8800000/sd@6,0:f"
s_bp_psy_disk:   .asciz "/pci@1f,4000/scsi@2/disk@0,0:a"
s_bp_psy_cd:     .asciz "/pci@1f,4000/scsi@3/disk@6,0:f"

s_path_redir:    .asciz "/.SUNW-boot-redirect"
s_path_ufsboot:  .asciz "/platform/sun4u/ufsboot"
s_path_ofwboot:  .asciz "/ofwboot"
s_path_fbsd:     .asciz "/boot/loader"
s_path_archive:  .asciz "/platform/sun4u/boot_archive"
s_path_unix:     .asciz "/platform/sun4u/kernel/sparcv9/unix"
s_path_vmlinux:  .asciz "/install/vmlinux"
s_path_initrd:   .asciz "/install/initrd.gz"

s_lin_ba_sbus:   .asciz "console=ttyS0,9600 ---"
s_lin_ba_sabre:  .asciz "console=ttyS0,9600 ---"

s_msg_ufsboot:   .asciz "Booting /platform/sun4u/ufsboot...\r\n"
s_msg_ofwboot:   .asciz "Booting /ofwboot...\r\n"
s_msg_fbsd:      .asciz "Booting /boot/loader...\r\n"
s_msg_bsd_iso:   .asciz "Booting BSD ISO loader...\r\n"
s_msg_linux:     .asciz "Booting Linux /install/vmlinux...\r\n"
s_msg_aout:      .asciz "Booting Sun a.out bootblock...\r\n"
s_msg_nb_rd:     .asciz "Booting /platform/sun4u/kernel/sparcv9/unix (ramdisk-root)...\r\n"
s_msg_nb_ufs:    .asciz "Booting /platform/sun4u/kernel/sparcv9/unix (ufs-newboot)...\r\n"
s_msg_oom_arch:  .asciz "[OFW] Not enough RAM for boot_archive; increase CPU RAM\r\n"
s_msg_boot_fail: .asciz "[OFW] Boot device failed: no bootable image found\r\n"

    .align 4
