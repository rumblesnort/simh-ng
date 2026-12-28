! ofw_boot.S: Clean-room SPARC v9 POR Banner, HostFS Loader & ELF/a.out Bootloader
!
! Copyright (c) 2026, Richard Fogle
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [SPARCV9]  The SPARC Architecture Manual, Version 9 (SPARC International)
!   [US2I]     UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
!   [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
!   [ELF]      System V ABI / SPARC Compliance Definition 2.4.1 (ELF32/ELF64)
!   [HOSTFS]   HOSTFS_FIRMWARE_SPEC.md (Tier 1 MMIO Doorbell)
!
! Scratch SRAM layout used by ofw_boot.S (within 0x1FFF0070000..0x1FFF007FFFF):
!   +0x0600  board_flags (u32: bits 2:0 = mach_id 0..5, bit 8 = HAS_FAS)
!   +0x0624  boot_mode   (u32: 0=none, 1=hostfs, 2=device)
!   +0x0628  boot_unit   (u32: 0=disk, 2=cdrom)
!   +0x062C  boot_go     (u32: 1=go, 0=load)
!   +0x0630  boot_path   (256 B NUL-terminated path passed by SIMH BOOT)
!   +0x0740  hostfs_req  (64 B HOSTFS_REQ struct)
!   +0xF800  boot_save_o7
!   +0xF808  boot_save_o0
!   +0xF810  boot_save_o4
!   +0xF818  boot_fd
!   +0xF820  boot_stage_pa
!   +0xF828  boot_total_len
!   +0xF830  boot_entry_pc
!   +0xF838  boot_go_flag
!   +0xF840  boot_max_stage
!   +0xF848  boot_dir_idx
!   +0xF850  boot_path_len
!   +0xF858  elf_save_o7
!   +0xF860  elf_src_pa
!   +0xF868  elf_src_len
!   +0xF870  elf_phoff
!   +0xF878  elf_phentsz
!   +0xF880  elf_phnum
!   +0xF888  elf_idx
!   +0xF890  elf_entry
!   +0xF898  elf_is64
!   +0xF900  boot_path_buf (256 B cleaned path)
!   +0xFA00  boot_name_buf (256 B readdir name buffer)

    .equ BOOT_SRAM_PA,       0x1FFF0070000
    .equ BOOT_REQ_OFF,       0x0740
    .equ BOOT_SAVE_O7,       0xF800
    .equ BOOT_SAVE_O0,       0xF808
    .equ BOOT_SAVE_O4,       0xF810
    .equ BOOT_FD,            0xF818
    .equ BOOT_STAGE_PA,      0xF820
    .equ BOOT_TOTAL_LEN,     0xF828
    .equ BOOT_ENTRY_PC,      0xF830
    .equ BOOT_GO_FLAG,       0xF838
    .equ BOOT_MAX_STAGE,     0xF840
    .equ BOOT_DIR_IDX,       0xF848
    .equ BOOT_PATH_LEN,      0xF850
    .equ ELF_SAVE_O7,        0xF858
    .equ ELF_SRC_PA,         0xF860
    .equ ELF_SRC_LEN,        0xF868
    .equ ELF_PHOFF,          0xF870
    .equ ELF_PHENTSZ,        0xF878
    .equ ELF_PHNUM,          0xF880
    .equ ELF_IDX,            0xF888
    .equ ELF_ENTRY,          0xF890
    .equ ELF_IS64,           0xF898
    .equ BOOT_PATH_BUF,      0xF900
    .equ BOOT_NAME_BUF,      0xFA00

! ==================== Pure-ASM POR Startup Banner (Replaces hcall 0) ====================
prom_por_banner:
boot_pc_ref:
    rd      %pc, %o4
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    ! Print "\nsimh-ng "
    set     s_por_prefix - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ! Look up board banner string by OF_SRAM_BOARD_FLAGS[2:0] (mach_id 0..5)
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    and     %o2, 7, %o2
    cmp     %o2, 6
    blu     %xcc, 1f
    nop
    mov     3, %o2                          ! default: Sun Ultra 5
1:
    set     boot_banner_tbl - boot_pc_ref, %o3
    add     %o4, %o3, %o3
    sllx    %o2, 2, %o2
    lduw    [%o3 + %o2], %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ! Print " Clean-Room Open Firmware\nok "
    set     s_por_suffix - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ==================== PROM Boot Entry Trampoline (PA 0x1FFF0002080) ====================
ofw_boot_entry:
    wrpr    %g0, 0x14, %pstate              ! PRIV=1, PEF=1, RED=0, AM=0, IE=0
    wrpr    %g0, 0, %tl
    wrpr    %g0, 0, %cwp
    wrpr    %g0, 6, %cansave
    wrpr    %g0, 0, %canrestore
    wrpr    %g0, 7, %cleanwin
    wrpr    %g0, 0, %otherwin
    wrpr    %g0, 0, %wstate
    sethi   %hi(0x1FFF0000), %g1
    sllx    %g1, 12, %g1
    wrpr    %g1, 0, %tba
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x624, %g1
    lduwa   [%o5 + %g1] 0x14, %o2           ! boot_mode (1=hostfs, 2=device)
    cmp     %o2, 2
    be      %xcc, 1f
    nop
    cmp     %o2, 1
    bne     %xcc, ofw_boot_halt
    nop
    mov     0x62C, %g1
    lduwa   [%o5 + %g1] 0x14, %o3           ! boot_go (0 or 1)
    add     %o5, 0x630, %o1                 ! path_pa = OF_SRAM_BOOT_PATH
    call    ofw_hostfs_boot_asm
    mov     1, %o2                          ! path_is_pa = 1
    ba,a    ofw_boot_halt
1:
    mov     0x628, %g1
    lduwa   [%o5 + %g1] 0x14, %o1           ! boot_unit (0=disk, 2=cdrom)
    ba,a    ofw_boot_device_asm
ofw_boot_halt:
    hcall   2
    ba      ofw_boot_halt
    nop

! ==================== Shared Pure-ASM ELF64 / ELF32 / a.out / Raw Loader ====================
! ofw_load_image_pa(%o1 = src_pa, %o2 = len) -> %o1 = entry_pc (0 on error)
! Copies segments into guest physical RAM via ASI 0x14 (automatically triggers
! JIT SMC invalidation via sparc_phys_write). Pure leaf, preserves %o0, %g2..%g7.
ofw_load_image_pa:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     ELF_SAVE_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     ELF_SRC_PA, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    set     ELF_SRC_LEN, %g1
    stxa    %o2, [%o5 + %g1] 0x14

    ! Check ELF magic 0x7F 'E' 'L' 'F' (0x7F454C46)
    cmp     %o2, 52
    blu     %xcc, elf_chk_aout
    nop
    lduwa   [%o1 + %g0] 0x14, %o3
    set     0x7F454C46, %g1
    cmp     %o3, %g1
    bne     %xcc, elf_chk_aout
    nop
    mov     5, %g1
    lduba   [%o1 + %g1] 0x14, %o3           ! EI_DATA
    cmp     %o3, 2                          ! ELFDATA2MSB (big-endian)
    bne     %xcc, elf_chk_aout
    nop
    mov     4, %g1
    lduba   [%o1 + %g1] 0x14, %o3           ! EI_CLASS (1=ELF32, 2=ELF64)
    cmp     %o3, 2
    be      %xcc, elf_parse_64
    nop
    cmp     %o3, 1
    be      %xcc, elf_parse_32
    nop
    ba,a    elf_chk_aout

elf_parse_64:
    cmp     %o2, 64
    blu     %xcc, elf_fail
    nop
    mov     24, %g1
    ldxa    [%o1 + %g1] 0x14, %o3           ! e_entry
    set     ELF_ENTRY, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     32, %g1
    ldxa    [%o1 + %g1] 0x14, %o3           ! e_phoff
    set     ELF_PHOFF, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     54, %g1
    lduha   [%o1 + %g1] 0x14, %o3           ! e_phentsize
    cmp     %o3, 56
    blu     %xcc, elf_fail
    nop
    set     ELF_PHENTSZ, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     56, %g1
    lduha   [%o1 + %g1] 0x14, %o3           ! e_phnum
    set     ELF_PHNUM, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    set     ELF_IS64, %g1
    mov     1, %o3
    stxa    %o3, [%o5 + %g1] 0x14
    ba,a    elf_ph_start

elf_parse_32:
    mov     24, %g1
    lduwa   [%o1 + %g1] 0x14, %o3           ! e_entry (u32)
    set     ELF_ENTRY, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     28, %g1
    lduwa   [%o1 + %g1] 0x14, %o3           ! e_phoff (u32)
    set     ELF_PHOFF, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     42, %g1
    lduha   [%o1 + %g1] 0x14, %o3           ! e_phentsize
    cmp     %o3, 32
    blu     %xcc, elf_fail
    nop
    set     ELF_PHENTSZ, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     44, %g1
    lduha   [%o1 + %g1] 0x14, %o3           ! e_phnum
    set     ELF_PHNUM, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    set     ELF_IS64, %g1
    stxa    %g0, [%o5 + %g1] 0x14

elf_ph_start:
    set     ELF_IDX, %g1
    stxa    %g0, [%o5 + %g1] 0x14
elf_ph_loop:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     ELF_IDX, %g1
    ldxa    [%o5 + %g1] 0x14, %o1           ! i
    set     ELF_PHNUM, %g1
    ldxa    [%o5 + %g1] 0x14, %o2           ! phnum
    cmp     %o1, %o2
    bgeu    %xcc, elf_done_ok
    nop
    ! Compute ph_off_end = phoff + (i+1)*phentsz <= src_len
    set     ELF_PHENTSZ, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    mulx    %o1, %o3, %o4                   ! i * phentsz
    set     ELF_PHOFF, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    add     %o2, %o4, %o2                   ! ph_rel = phoff + i*phentsz
    add     %o2, %o3, %o4                   ! ph_rel + phentsz
    set     ELF_SRC_LEN, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    cmp     %o4, %o3
    bgu     %xcc, elf_fail
    nop
    set     ELF_SRC_PA, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    add     %o1, %o2, %o1                   ! %o1 = ph PA
    lduwa   [%o1 + %g0] 0x14, %o2           ! p_type
    cmp     %o2, 1                          ! PT_LOAD
    bne     %xcc, elf_ph_next
    nop
    set     ELF_IS64, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    brz     %g1, elf_load_ph32
    nop
    ! ELF64 PT_LOAD: p_off(+8), p_va(+16), p_pa(+24), p_filesz(+32), p_memsz(+40)
    mov     8, %g1
    ldxa    [%o1 + %g1] 0x14, %o2           ! p_off
    mov     24, %g1
    ldxa    [%o1 + %g1] 0x14, %o3           ! p_pa
    brnz    %o3, 1f
    nop
    mov     16, %g1
    ldxa    [%o1 + %g1] 0x14, %o3           ! fallback p_va
1:
    mov     32, %g1
    ldxa    [%o1 + %g1] 0x14, %o4           ! p_filesz
    mov     40, %g1
    ldxa    [%o1 + %g1] 0x14, %o1           ! p_memsz
    ba,a    elf_copy_seg

elf_load_ph32:
    ! ELF32 PT_LOAD: p_off(+4), p_va(+8), p_pa(+12), p_filesz(+16), p_memsz(+20)
    mov     4, %g1
    lduwa   [%o1 + %g1] 0x14, %o2           ! p_off
    mov     12, %g1
    lduwa   [%o1 + %g1] 0x14, %o3           ! p_pa
    brnz    %o3, 1f
    nop
    mov     8, %g1
    lduwa   [%o1 + %g1] 0x14, %o3           ! fallback p_va
1:
    mov     16, %g1
    lduwa   [%o1 + %g1] 0x14, %o4           ! p_filesz
    mov     20, %g1
    lduwa   [%o1 + %g1] 0x14, %o1           ! p_memsz

elf_copy_seg:
    ! %o2 = p_off, %o3 = dst_pa, %o4 = filesz, %o1 = memsz, %o5 = BOOT_SRAM_PA
    ! Bounds check p_off + filesz <= src_len
    add     %o2, %o4, %g1
    cmp     %g1, %o2                        ! overflow check
    blu     %xcc, elf_fail
    nop
    set     ELF_SRC_LEN, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    add     %o2, %o4, %o5
    cmp     %o5, %g1
    bgu     %xcc, elf_fail
    nop
    ! Bounds check dst_pa + memsz <= of_mem_size
    setx    BOOT_SRAM_PA, %g1, %o5
    ldxa    [%o5 + %g0] 0x14, %g1           ! of_mem_size
    add     %o3, %o1, %o5
    cmp     %o5, %o3                        ! overflow check
    blu     %xcc, elf_fail
    nop
    cmp     %o5, %g1
    bgu     %xcc, elf_fail
    nop
    ! Compute src = src_pa + p_off; call ofw_pa_load_seg(src, dst, filesz, memsz)
    setx    BOOT_SRAM_PA, %g1, %o5
    set     ELF_SRC_PA, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    add     %g1, %o2, %o2                   ! %o2 = src_pa + p_off
    ! Inline copy %o4 bytes from %o2 -> %o3, then zero (%o1 - %o4) bytes at %o3 + %o4
    ! Save memsz - filesz in %o1 first (clamp if memsz < filesz)
    cmp     %o1, %o4
    bgu     %xcc, 1f
    nop
    clr     %o1
    ba,a    2f
1:
    sub     %o1, %o4, %o1                   ! %o1 = bss_len
2:
    ! 8-byte aligned copy fast path
    or      %o2, %o3, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, elf_cp_b
    clr     %o5
    andn    %o4, 7, %g1
    brz     %g1, elf_cp_b
    nop
3:
    ldxa    [%o2 + %o5] 0x14, %g1
    stxa    %g1, [%o3 + %o5] 0x14
    add     %o5, 8, %o5
    andn    %o4, 7, %g1
    cmp     %o5, %g1
    blu     %xcc, 3b
    nop
elf_cp_b:
    cmp     %o5, %o4
    bgeu    %xcc, elf_zero_bss
    nop
    lduba   [%o2 + %o5] 0x14, %g1
    stba    %g1, [%o3 + %o5] 0x14
    ba      elf_cp_b
    add     %o5, 1, %o5
elf_zero_bss:
    brz     %o1, elf_ph_next
    add     %o3, %o4, %o3                   ! %o3 = bss_pa
    clr     %o5
    andcc   %o3, 7, %g0
    bne     %xcc, elf_zb_b
    nop
    andn    %o1, 7, %g1
    brz     %g1, elf_zb_b
    nop
4:
    stxa    %g0, [%o3 + %o5] 0x14
    add     %o5, 8, %o5
    andn    %o1, 7, %g1
    cmp     %o5, %g1
    blu     %xcc, 4b
    nop
elf_zb_b:
    cmp     %o5, %o1
    bgeu    %xcc, elf_ph_next
    nop
    stba    %g0, [%o3 + %o5] 0x14
    ba      elf_zb_b
    add     %o5, 1, %o5

elf_ph_next:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     ELF_IDX, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    add     %o1, 1, %o1
    ba      elf_ph_loop
    stxa    %o1, [%o5 + %g1] 0x14

    ! Check Sun a.out header (32 bytes) -> load at PA 0x4000
elf_chk_aout:
    cmp     %o2, 32
    blu     %xcc, elf_load_raw
    nop
    lduwa   [%o1 + %g0] 0x14, %o3           ! a_magic
    set     0x01030107, %g1
    cmp     %o3, %g1
    be      %xcc, elf_load_aout
    nop
    set     0x01030108, %g1
    cmp     %o3, %g1
    be      %xcc, elf_load_aout
    nop
    set     0x0103010B, %g1
    cmp     %o3, %g1
    be      %xcc, elf_load_aout
    nop
    sllx    %o3, 48, %o4
    srlx    %o4, 48, %o4                    ! low 16 bits of a_magic
    cmp     %o4, 0x0103
    be      %xcc, elf_load_aout
    nop
    cmp     %o4, 0x0107
    bne     %xcc, elf_load_raw
    nop
elf_load_aout:
    mov     4, %g1
    lduwa   [%o1 + %g1] 0x14, %o3           ! a_text
    mov     8, %g1
    lduwa   [%o1 + %g1] 0x14, %o4           ! a_data
    add     %o3, %o4, %o4                   ! filesz = a_text + a_data
    mov     12, %g1
    lduwa   [%o1 + %g1] 0x14, %o3           ! a_bss
    mov     20, %g1
    lduwa   [%o1 + %g1] 0x14, %g1           ! a_entry
    brnz    %g1, 1f
    nop
    set     0x4000, %g1
1:
    set     ELF_ENTRY, %o2
    stxa    %g1, [%o5 + %o2] 0x14
    ! Validate 32 + filesz <= src_len
    set     ELF_SRC_LEN, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    add     %o4, 32, %g1
    cmp     %g1, %o2
    bgu     %xcc, elf_fail
    nop
    ! Set up single synthetic segment: src=src_pa+32, dst=0x4000, filesz=%o4, memsz=filesz+a_bss
    set     ELF_PHNUM, %g1
    stxa    %g0, [%o5 + %g1] 0x14           ! exit loop after 1 segment
    set     ELF_IDX, %g1
    stxa    %g0, [%o5 + %g1] 0x14
    add     %o4, %o3, %o1                   ! memsz = filesz + a_bss
    mov     32, %o2                         ! p_off = 32
    set     0x4000, %o3                     ! dst_pa = 0x4000
    ba,a    elf_copy_seg

    ! Raw binary fallback -> load entire image at PA 0x4000, entry = 0x4000
elf_load_raw:
    set     0x4000, %o3
    set     ELF_ENTRY, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    set     ELF_PHNUM, %g1
    stxa    %g0, [%o5 + %g1] 0x14
    set     ELF_IDX, %g1
    stxa    %g0, [%o5 + %g1] 0x14
    mov     %o2, %o4                        ! filesz = len
    mov     %o2, %o1                        ! memsz = len
    clr     %o2                             ! p_off = 0
    ba,a    elf_copy_seg

elf_done_ok:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     ELF_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    set     ELF_ENTRY, %g1
    retl
    ldxa    [%o5 + %g1] 0x14, %o1

elf_fail:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     ELF_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o1

! ==================== Pure-ASM HostFS Directory Listing ====================
! ofw_hostfs_dir_asm(%o1 = subpath_va)
! Called from CIF interpret("dir host:..." / "ls host:...").
! Pure leaf: preserves %o0, %g2..%g7, %sp, %fp, %l*, %i*, %o7.
ofw_hostfs_dir_asm:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     BOOT_SAVE_O0, %g1
    stxa    %o0, [%o5 + %g1] 0x14
    set     BOOT_SAVE_O4, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    ! Skip leading spaces/tabs in subpath_va (%o1)
1:
    ldub    [%o1], %g1
    cmp     %g1, 32                         ! ' '
    be      %xcc, 2f
    nop
    cmp     %g1, 9                          ! '\t'
    bne     %xcc, 3f
    nop
2:
    ba      1b
    add     %o1, 1, %o1
3:
    ! Copy subpath up to whitespace/NUL into SRAM BOOT_PATH_BUF
    set     BOOT_PATH_BUF, %g1
    add     %o5, %g1, %o2
    clr     %o3
4:
    ldub    [%o1 + %o3], %g1
    brz     %g1, 5f
    nop
    cmp     %g1, 32
    be      %xcc, 5f
    nop
    cmp     %g1, 9
    be      %xcc, 5f
    nop
    cmp     %o3, 127
    bgeu    %xcc, 5f
    nop
    stba    %g1, [%o2 + %o3] 0x14
    ba      4b
    add     %o3, 1, %o3
5:
    stba    %g0, [%o2 + %o3] 0x14
    set     BOOT_PATH_LEN, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    ! Probe HostFS doorbell
    call    hostfs_probe
    nop
    brz     %o0, hdir_fail
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_DIR_IDX, %g1
    stxa    %g0, [%o5 + %g1] 0x14
hdir_loop:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_REQ_OFF, %g1
    add     %o5, %g1, %o0                   ! req_pa
    set     BOOT_PATH_BUF, %g1
    add     %o5, %g1, %o1                   ! path_pa
    set     BOOT_PATH_LEN, %g1
    ldxa    [%o5 + %g1] 0x14, %o2           ! path_len
    set     BOOT_NAME_BUF, %g1
    add     %o5, %g1, %o3                   ! buf_pa
    mov     255, %o4                        ! buf_len
    set     BOOT_DIR_IDX, %g1
    ldxa    [%o5 + %g1] 0x14, %o5           ! idx
    call    hostfs_readdir
    nop
    brz     %o0, hdir_done                  ! 0 = end of directory
    nop
    brlz    %o0, hdir_err_chk               ! < 0 = error
    nop
    ! NUL-terminate returned entry at buf_pa + len and print + '\n'
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_NAME_BUF, %g1
    add     %o5, %g1, %o1
    cmp     %o0, 255
    blu     %xcc, 1f
    nop
    mov     255, %o0
1:
    stba    %g0, [%o1 + %o0] 0x14
    call    ofw_uart_puts_pa
    nop
    call    ofw_uart_putc
    mov     10, %o1                         ! '\n'
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_DIR_IDX, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    add     %o1, 1, %o1
    ba      hdir_loop
    stxa    %o1, [%o5 + %g1] 0x14

hdir_err_chk:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_DIR_IDX, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    brnz    %o1, hdir_done
    nop
hdir_fail:
hdir_pc_ref:
    rd      %pc, %o4
    set     s_hfs_dir_err - hdir_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
hdir_done:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O0, %g1
    ldxa    [%o5 + %g1] 0x14, %o0
    set     BOOT_SAVE_O4, %g1
    ldxa    [%o5 + %g1] 0x14, %o4
    set     BOOT_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ==================== Pure-ASM HostFS Load / Boot ====================
! ofw_hostfs_boot_asm(%o1 = rel_path_ptr, %o2 = path_is_pa [0=VA, 1=PA], %o3 = go [0|1])
!   Returns %o1 = 1 on success (if go=0), %o1 = 0 on failure.
!   If go=1 and load succeeds, transfers control directly to the loaded image!
!   Pure leaf on return (preserves %o0, %o4, %g2..%g7, %sp, %fp, %l*, %i*, %o7).
ofw_hostfs_boot_asm:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     BOOT_SAVE_O0, %g1
    stxa    %o0, [%o5 + %g1] 0x14
    set     BOOT_SAVE_O4, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    set     BOOT_GO_FLAG, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    ! Copy raw path into BOOT_NAME_BUF first (up to 255 bytes), then strip "host:" & whitespace
    set     BOOT_NAME_BUF, %g1
    add     %o5, %g1, %o4
    clr     %o3
    brnz    %o2, 2f
    nop
1:
    ldub    [%o1 + %o3], %g1
    stba    %g1, [%o4 + %o3] 0x14
    brz     %g1, 3f
    nop
    add     %o3, 1, %o3
    cmp     %o3, 255
    blu     %xcc, 1b
    nop
    stba    %g0, [%o4 + %o3] 0x14
    ba,a    3f
2:
    lduba   [%o1 + %o3] 0x14, %g1
    stba    %g1, [%o4 + %o3] 0x14
    brz     %g1, 3f
    nop
    add     %o3, 1, %o3
    cmp     %o3, 255
    blu     %xcc, 2b
    nop
    stba    %g0, [%o4 + %o3] 0x14
3:
    ! Probe HostFS doorbell
    call    hostfs_probe
    nop
    brnz    %o0, 4f
    nop
hboot_pc1:
    rd      %pc, %o4
    set     s_hfs_unatt - hboot_pc1, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    hboot_fail
4:
    ! Parse clean filename from BOOT_NAME_BUF into BOOT_PATH_BUF
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_NAME_BUF, %g1
    add     %o5, %g1, %o1                   ! cursor in SRAM
    ! Skip optional "host:" prefix
    lduba   [%o1 + %g0] 0x14, %g1
    cmp     %g1, 104                        ! 'h'
    bne     %xcc, 5f
    nop
    mov     1, %g1
    lduba   [%o1 + %g1] 0x14, %g1
    cmp     %g1, 111                        ! 'o'
    bne     %xcc, 5f
    nop
    mov     2, %g1
    lduba   [%o1 + %g1] 0x14, %g1
    cmp     %g1, 115                        ! 's'
    bne     %xcc, 5f
    nop
    mov     3, %g1
    lduba   [%o1 + %g1] 0x14, %g1
    cmp     %g1, 116                        ! 't'
    bne     %xcc, 5f
    nop
    mov     4, %g1
    lduba   [%o1 + %g1] 0x14, %g1
    cmp     %g1, 58                         ! ':'
    bne     %xcc, 5f
    nop
    add     %o1, 5, %o1
5:
    ! Skip leading spaces/tabs
    lduba   [%o1 + %g0] 0x14, %g1
    cmp     %g1, 32
    be      %xcc, 6f
    nop
    cmp     %g1, 9
    bne     %xcc, 7f
    nop
6:
    ba      5b
    add     %o1, 1, %o1
7:
    ! Copy until whitespace/NUL into BOOT_PATH_BUF
    set     BOOT_PATH_BUF, %g1
    add     %o5, %g1, %o2
    clr     %o3
8:
    lduba   [%o1 + %o3] 0x14, %g1
    brz     %g1, 9f
    nop
    cmp     %g1, 32
    be      %xcc, 9f
    nop
    cmp     %g1, 9
    be      %xcc, 9f
    nop
    cmp     %o3, 254
    bgeu    %xcc, 9f
    nop
    stba    %g1, [%o2 + %o3] 0x14
    ba      8b
    add     %o3, 1, %o3
9:
    stba    %g0, [%o2 + %o3] 0x14
    brnz    %o3, 10f
    nop
hboot_pc2:
    rd      %pc, %o4
    set     s_hfs_nofn - hboot_pc2, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    hboot_fail
10:
    set     BOOT_PATH_LEN, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    ! Open file via ofw_hostfs.S hostfs_open(req_pa, path_pa, path_len, 0)
    set     BOOT_REQ_OFF, %g1
    add     %o5, %g1, %o0
    set     BOOT_PATH_BUF, %g1
    add     %o5, %g1, %o1
    mov     %o3, %o2
    call    hostfs_open
    clr     %o3                             ! flags = O_RDONLY
    brgez   %o0, 11f
    nop
hboot_pc3:
    rd      %pc, %o4
    set     s_hfs_open_err - hboot_pc3, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_PATH_BUF, %g1
    call    ofw_uart_puts_pa
    add     %o5, %g1, %o1
    call    ofw_uart_putc
    mov     10, %o1
    ba,a    hboot_fail
11:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_FD, %g1
    stxa    %o0, [%o5 + %g1] 0x14
    ! Compute high-RAM staging area: mem_size - 32 MB (if >= 64 MB) else mem_size/2
    ldxa    [%o5 + %g0] 0x14, %o1           ! of_mem_size
    sethi   %hi(0x04000000), %o2            ! 64 MB
    cmp     %o1, %o2
    blu     %xcc, 12f
    nop
    sethi   %hi(0x02000000), %o2            ! 32 MB
    sub     %o1, %o2, %o3                   ! stage_pa = mem_size - 32 MB
    ba,a    13f
12:
    srlx    %o1, 1, %o3                     ! stage_pa = mem_size / 2
13:
    sub     %o1, %o3, %o4                   ! max_stage = mem_size - stage_pa
    set     BOOT_STAGE_PA, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    set     BOOT_MAX_STAGE, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    set     BOOT_TOTAL_LEN, %g1
    stxa    %g0, [%o5 + %g1] 0x14
    ! Read entire file in 64 KB chunks via hostfs_read
hboot_rd_loop:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_TOTAL_LEN, %g1
    ldxa    [%o5 + %g1] 0x14, %o4           ! offset = total_len
    set     BOOT_MAX_STAGE, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    sub     %o3, %o4, %o3                   ! avail = max_stage - total_len
    brz     %o3, hboot_rd_close             ! buffer full
    nop
    set     0x10000, %g1                    ! 64 KB chunk cap
    cmp     %o3, %g1
    bleu    %xcc, 14f
    nop
    mov     %g1, %o3
14:
    set     BOOT_STAGE_PA, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    add     %o2, %o4, %o2                   ! buf_pa = stage_pa + total_len
    set     BOOT_FD, %g1
    ldxa    [%o5 + %g1] 0x14, %o1           ! fd
    set     BOOT_REQ_OFF, %g1
    call    hostfs_read
    add     %o5, %g1, %o0                   ! req_pa
    brz     %o0, hboot_rd_close             ! EOF
    nop
    brlz    %o0, hboot_rd_err
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_TOTAL_LEN, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    add     %o1, %o0, %o1
    ba      hboot_rd_loop
    stxa    %o1, [%o5 + %g1] 0x14

hboot_rd_err:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_FD, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    set     BOOT_REQ_OFF, %g1
    call    hostfs_close
    add     %o5, %g1, %o0
    ba,a    hboot_fail

hboot_rd_close:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_FD, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    set     BOOT_REQ_OFF, %g1
    call    hostfs_close
    add     %o5, %g1, %o0
    ! Parse & load image (ELF64 / ELF32 / a.out / raw) from stage_pa
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_STAGE_PA, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    set     BOOT_TOTAL_LEN, %g1
    call    ofw_load_image_pa
    ldxa    [%o5 + %g1] 0x14, %o2
    brnz    %o1, 15f
    nop
hboot_pc4:
    rd      %pc, %o4
    set     s_hfs_load_err - hboot_pc4, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    hboot_fail
15:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_ENTRY_PC, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    set     BOOT_GO_FLAG, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    brz     %o2, hboot_ok_ret               ! load host: returns cleanly
    nop
    ! Print "simh-ng HostFS booting host:<path> (entry=0x<hex>)\n"
hboot_pc5:
    rd      %pc, %o4
    set     s_hfs_boot_pre - hboot_pc5, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_PATH_BUF, %g1
    call    ofw_uart_puts_pa
    add     %o5, %g1, %o1
    set     s_hfs_boot_mid - hboot_pc5, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_ENTRY_PC, %g1
    call    ofw_uart_puthex64
    ldxa    [%o5 + %g1] 0x14, %o1
    set     s_hfs_boot_end - hboot_pc5, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ! Transfer control directly to loaded guest image with MMU + locked PROM TTE
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_ENTRY_PC, %g1
    ba      ofw_enter_guest_elf
    ldxa    [%o5 + %g1] 0x14, %o1

hboot_ok_ret:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O0, %g1
    ldxa    [%o5 + %g1] 0x14, %o0
    set     BOOT_SAVE_O4, %g1
    ldxa    [%o5 + %g1] 0x14, %o4
    set     BOOT_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    mov     1, %o1

hboot_fail:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O0, %g1
    ldxa    [%o5 + %g1] 0x14, %o0
    set     BOOT_SAVE_O4, %g1
    ldxa    [%o5 + %g1] 0x14, %o4
    set     BOOT_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o1

! ==================== Pure-ASM Guest ELF Handoff (MMU + Locked PROM TTE) ====================
! ofw_enter_guest_elf(%o1 = entry_pc): does not return.
! Works cleanly whether entered at PA 0x1FFF000xxxx (MMU off) or VA 0xF000xxxx (MMU on).
ofw_enter_guest_elf:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_ENTRY_PC, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    ! Reset of_maps[]: slot 0 = identity RAM, slot 1 = PROM 0xF0000000 -> 0x1FFF0000000
    ldxa    [%o5 + %g0] 0x14, %o2           ! of_mem_size
    add     %o5, 0x800, %o3                 ! &of_maps[0]
    stxa    %g0, [%o3 + %g0] 0x14           ! va = 0
    mov     8, %g1
    stxa    %g0, [%o3 + %g1] 0x14           ! pa = 0
    mov     16, %g1
    stxa    %o2, [%o3 + %g1] 0x14           ! size = of_mem_size
    mov     24, %g1
    mov     0x06, %o4                       ! P|W
    stxa    %o4, [%o3 + %g1] 0x14
    add     %o3, 32, %o3                    ! &of_maps[1]
    set     0xF0000000, %o2
    srl     %o2, 0, %o2
    stxa    %o2, [%o3 + %g0] 0x14           ! va = 0xF0000000
    sethi   %hi(0x1FFF0000), %o2
    sllx    %o2, 12, %o2
    mov     8, %g1
    stxa    %o2, [%o3 + %g1] 0x14           ! pa = 0x1FFF0000000
    sethi   %hi(0x00080000), %o2
    mov     16, %g1
    stxa    %o2, [%o3 + %g1] 0x14           ! size = 512 KB
    mov     24, %g1
    mov     0x0E, %o4                       ! E|P|W
    stxa    %o4, [%o3 + %g1] 0x14
    mov     0x30, %g1
    mov     2, %o4
    stwa    %o4, [%o5 + %g1] 0x14           ! of_map_count = 2

    ! Set primary & secondary context = 0
    mov     8, %g1
    stxa    %g0, [%g1] 0x58
    mov     16, %g1
    stxa    %g0, [%g1] 0x58

    ! Clear iTLB[1..63] and dTLB[0..63] first
    mov     8, %o4
1:
    stxa    %g0, [%o4] 0x55
    add     %o4, 8, %o4
    cmp     %o4, 512
    blu     %xcc, 1b
    nop
    clr     %o4
2:
    stxa    %g0, [%o4] 0x5D
    add     %o4, 8, %o4
    cmp     %o4, 512
    blu     %xcc, 2b
    nop

    ! Install locked 512 KB PROM TTE (0xC00001FFF000004E) in iTLB[48] and dTLB[48]
    ! (clear of both Solaris low slots 0..15 and Linux sparc64 high slots 63..56).
    set     0xF0000000, %o2
    srl     %o2, 0, %o2
    mov     0x30, %g1
    stxa    %o2, [%g1] 0x50                 ! IMMU TAG_ACCESS = 0xF0000000
    stxa    %o2, [%g1] 0x58                 ! DMMU TAG_ACCESS = 0xF0000000
    setx    0xC00001FFF000004E, %g1, %o3    ! V=1, sz=2 (512K), PA=0x1FFF0000000, L|E|P|W
    mov     384, %o4                        ! slot 48 << 3
    stxa    %o3, [%o4] 0x55                 ! ASI_ITLB_DATA_ACCESS[48]
    stxa    %o3, [%o4] 0x5D                 ! ASI_DTLB_DATA_ACCESS[48]

    ! Install temporary identity 512 KB PROM TTE in iTLB[0] so PA->VA transition never faults
    sethi   %hi(0x1FFF0000), %o2
    sllx    %o2, 12, %o2
    mov     0x30, %g1
    stxa    %o2, [%g1] 0x50                 ! IMMU TAG_ACCESS = 0x1FFF0000000
    setx    0xC00001FFF000000E, %g1, %o3    ! unlocked 512K E|P|W
    stxa    %o3, [%g0] 0x55                 ! ASI_ITLB_DATA_ACCESS[0]

    ! Set %tba = 0xF0000000 and enable IMMU + DMMU (LSU_IM | LSU_DM = 0x0C)
    set     0xF0000000, %o2
    srl     %o2, 0, %o2
    wrpr    %o2, 0, %tba
    mov     0x0C, %g1
    stxa    %g1, [%g0] 0x45                 ! ASI_LSU_CONTROL
    membar  #Sync

    ! Compute locked VA of ofw_va_handoff and jump into VA space
    set     ofw_va_handoff - 0x1FFF0000000, %o3
    add     %o2, %o3, %o3
    jmpl    [%o3 + %g0], %g0
    nop

ofw_va_handoff:
    ! Now executing at VA 0xF000xxxx — remove temporary PA identity iTLB[0]
    stxa    %g0, [%g0] 0x55
    membar  #Sync
    ! Reset processor state & register windows per IEEE 1275 SPARC v9 client ABI
    wrpr    %g0, 0x14, %pstate              ! PRIV=1, PEF=1
    wrpr    %g0, 0, %tl
    wrpr    %g0, 0, %cwp
    wrpr    %g0, 6, %cansave
    wrpr    %g0, 0, %canrestore
    wrpr    %g0, 7, %cleanwin
    wrpr    %g0, 0, %otherwin
    wrpr    %g0, 0, %wstate
    setx    BOOT_SRAM_PA, %g1, %g2
    set     BOOT_ENTRY_PC, %g1
    ldxa    [%g2 + %g1] 0x14, %g2           ! %g2 = entry_pc
    clr     %o0
    clr     %o1
    clr     %o2
    clr     %o3
    set     0xF0002000, %o4                 ! CIF entry VA
    srl     %o4, 0, %o4
    set     0x000FE000 - 2047, %sp          ! 64-bit biased stack
    jmpl    [%g2 + %g0], %g0
    nop

! ==================== Strings & Banner Table ====================
    .align 4
boot_banner_tbl:
    .word   s_ban_u1 - boot_pc_ref
    .word   s_ban_u1e - boot_pc_ref
    .word   s_ban_u2 - boot_pc_ref
    .word   s_ban_u5 - boot_pc_ref
    .word   s_ban_b100 - boot_pc_ref
    .word   s_ban_b150 - boot_pc_ref

s_por_prefix:   .asciz "\nsimh-ng "
s_por_suffix:   .asciz " Clean-Room Open Firmware\nok "
s_ban_u1:       .asciz "Sun Ultra 1 (sun4u)"
s_ban_u1e:      .asciz "Sun Ultra 1E (sun4u)"
s_ban_u2:       .asciz "Sun Ultra 2 (sun4u)"
s_ban_u5:       .asciz "Sun Ultra 5 (sun4u)"
s_ban_b100:     .asciz "Sun Blade 100 (sun4u)"
s_ban_b150:     .asciz "Sun Blade 150 (sun4u)"

s_hfs_dir_err:  .asciz "HOSTFS: dir failed\n"
s_hfs_unatt:    .asciz "HOSTFS: not attached\n"
s_hfs_nofn:     .asciz "HOSTFS: missing filename\n"
s_hfs_open_err: .asciz "HOSTFS: cannot open host:"
s_hfs_load_err: .asciz "HOSTFS: image load failed\n"
s_hfs_boot_pre: .asciz "simh-ng HostFS booting host:"
s_hfs_boot_mid: .asciz " (entry=0x"
s_hfs_boot_end: .asciz ")\n"

    .align 4
