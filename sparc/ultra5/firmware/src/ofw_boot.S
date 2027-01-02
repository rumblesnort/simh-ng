! ofw_boot.S: Clean-room SPARC v9 POR Banner, HostFS Loader & ELF/a.out Bootloader
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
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
    .equ BAN_SAVE_O7_2,      0xFB00
    .equ BAN_SAVE_O7_3,      0xFB08
    .equ BAN_SAVE_O7_4,      0xFB20
    .equ BAN_SAVE_TMP0,      0xFB10
    .equ BAN_SAVE_TMP1,      0xFB18
    .equ BAN_SAVE_BUS,       0xFB28
    .equ BAN_SAVE_DEV,       0xFB30
    .equ BAN_SAVE_FN,        0xFB38
    .equ BAN_IDE_MODELS,     0xFB40
    .equ BAN_GLM_CNT,        0xFC00
    .equ BAN_GLM_TBL,        0xFC08
    .equ BAN_GLM_STRIDE,     64
    .equ BAN_IDE_MDL_STRIDE, 48

! ==================== Pure-ASM POR Startup Banner (FB-021 Dynamic Probe) ====================
! ban_put_dec(%o1 = uint64): prints unsigned decimal to UART.
! Preserves %o0, %o4, %g2..%g7. Clobbers %o1, %o2, %o3, %o5, %g1.
ban_put_dec:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_2, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    brnz    %o1, 1f
    nop
    call    ofw_uart_putc
    mov     0x30, %o1                       ! '0'
    ba,a    9f
1:
    ! Build digits backwards in SRAM BOOT_NAME_BUF (+0xFA00..+0xFA1F)
    set     BOOT_NAME_BUF + 31, %g1
    add     %o5, %g1, %o3                   ! %o3 = write ptr (PA)
    mov     0, %o2                          ! %o2 = count
2:
    brz     %o1, 3f
    nop
    mov     10, %g1
    udivx   %o1, %g1, %o5                   ! q = n / 10
    mulx    %o5, %g1, %g1                   ! q * 10
    sub     %o1, %g1, %g1                   ! rem = n % 10
    add     %g1, 0x30, %g1                  ! '0'
    stba    %g1, [%o3 + %g0] 0x14
    sub     %o3, 1, %o3
    add     %o2, 1, %o2
    ba      2b
    mov     %o5, %o1
3:
    add     %o3, 1, %o3
4:
    brz     %o2, 9f
    nop
    lduba   [%o3 + %g0] 0x14, %o1
    call    ofw_uart_putc
    add     %o3, 1, %o3
    ba      4b
    sub     %o2, 1, %o2
9:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_2, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ban_put_hex16(%o1 = uint16): prints 4 lowercase hex digits (no leading zeros stripped).
ban_put_hex16:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     BAN_SAVE_TMP0, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    srlx    %o1, 8, %o1
    call    ban_put_hex_byte
    mov     1, %o2
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    call    ban_put_hex_byte
    mov     1, %o2
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ban_put_pci_prefix(%g5 = board_id, %g2 = bus): prints "  /pci@1f,0[/pci@1,{0|1}]/"
ban_put_pci_prefix:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    cmp     %g5, 3
    be      %xcc, 1f
    nop
    cmp     %g2, 2
    be      %xcc, 2f
    nop
    set     s_ban_pfx_simba_b - boot_pc_ref, %o1
    ba,a    3f
2:
    set     s_ban_pfx_simba_a - boot_pc_ref, %o1
    ba,a    3f
1:
    set     s_ban_pfx_hb - boot_pc_ref, %o1
3:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ban_put_hex_byte(%o1 = byte, %o2 = pad2): prints lowercase hex byte.
! Preserves %o0, %o4, %g2..%g7. Clobbers %o1, %o2, %o3, %o5, %g1.
ban_put_hex_byte:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_2, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    and     %o1, 0xFF, %o3
    srlx    %o3, 4, %o1
    brnz    %o2, 1f
    nop
    brz     %o1, 2f
    nop
1:
    cmp     %o1, 10
    blu     %xcc, 11f
    nop
    add     %o1, 0x57, %o1                  ! 'a' - 10
    ba,a    12f
11:
    add     %o1, 0x30, %o1                  ! '0'
12:
    call    ofw_uart_putc
    nop
2:
    and     %o3, 0x0F, %o1
    cmp     %o1, 10
    blu     %xcc, 21f
    nop
    add     %o1, 0x57, %o1                  ! 'a' - 10
    ba,a    22f
21:
    add     %o1, 0x30, %o1                  ! '0'
22:
    call    ofw_uart_putc
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_2, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ban_put_hex32(%o1 = uint32): prints 8 lowercase hex digits.
! Preserves %o0, %o4, %g2..%g7.
ban_put_hex32:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     BAN_SAVE_TMP0, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     24, %g1
1:
    setx    BOOT_SRAM_PA, %o2, %o5
    set     BAN_SAVE_TMP1, %o2
    stxa    %g1, [%o5 + %o2] 0x14
    set     BAN_SAVE_TMP0, %o2
    ldxa    [%o5 + %o2] 0x14, %o1
    srlx    %o1, %g1, %o1
    call    ban_put_hex_byte
    mov     1, %o2
    setx    BOOT_SRAM_PA, %o2, %o5
    set     BAN_SAVE_TMP1, %o2
    ldxa    [%o5 + %o2] 0x14, %g1
    brz     %g1, 2f
    nop
    ba      1b
    sub     %g1, 8, %g1
2:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ban_put_cap(%o1 = sector_count): prints "X.Y GB" (>=1024 MB) or "N MB".
ban_put_cap:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     2097152, %g1                    ! 1024 MB in 512B sectors
    cmp     %o1, %g1
    blu     %xcc, 1f
    nop
    ! tenths = (sectors * 10) >> 21
    mov     10, %g1
    mulx    %o1, %g1, %o1
    srlx    %o1, 21, %o1
    mov     10, %g1
    udivx   %o1, %g1, %o2                   ! whole GB
    mulx    %o2, %g1, %g1
    sub     %o1, %g1, %o3                   ! frac tenth
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    call    ban_put_dec
    mov     %o2, %o1
    call    ofw_uart_putc
    mov     0x2E, %o1                       ! '.'
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    call    ban_put_dec
    nop
    set     s_ban_gb - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    9f
1:
    srlx    %o1, 11, %o1                    ! MB = sectors >> 11
    brnz    %o1, 2f
    nop
    mov     1, %o1                          ! non-empty small image -> 1 MB
2:
    call    ban_put_dec
    nop
    set     s_ban_mb - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
9:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ban_put_ide_list: prints attached IDE disks/CD-ROMs from SRAM (+0x07C / +0x040).
ban_put_ide_list:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_4, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     0, %g2                          ! unit = 0..3
1:
    cmp     %g2, 4
    bgeu    %xcc, 9f
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x7C, %g1
    lduwa   [%o5 + %g1] 0x14, %g3           ! ide_types
    mov     1, %g1
    sllx    %g1, %g2, %g1
    andcc   %g3, %g1, %g0
    be      %xcc, 8f                        ! not attached -> omit
    nop
    add     %g2, 4, %g1
    mov     1, %o1
    sllx    %o1, %g1, %o1
    andcc   %g3, %o1, %g0
    bne     %xcc, 2f                        ! cdrom
    nop
    ! Disk line
    set     s_ban_ide_d0 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    call    ofw_uart_putc
    add     %g2, 0x30, %o1                  ! '0'
    set     s_ban_ide_d1 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_IDE_MODELS, %g1
    add     %o5, %g1, %o5
    mov     BAN_IDE_MDL_STRIDE, %g1
    mulx    %g2, %g1, %g1
    call    ofw_uart_puts_pa
    add     %o5, %g1, %o1
    set     s_ban_sp2 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    add     %o5, 0x40, %o5
    sllx    %g2, 3, %g1
    ldxa    [%o5 + %g1] 0x14, %o1           ! sector count
    call    ban_put_cap
    nop
    call    ofw_uart_putc
    mov     0x0A, %o1                       ! '\n'
    ba,a    8f
2:
    ! CD-ROM line
    set     s_ban_ide_c0 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    call    ofw_uart_putc
    add     %g2, 0x30, %o1                  ! '0'
    set     s_ban_ide_c1 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_IDE_MODELS, %g1
    add     %o5, %g1, %o5
    mov     BAN_IDE_MDL_STRIDE, %g1
    mulx    %g2, %g1, %g1
    call    ofw_uart_puts_pa
    add     %o5, %g1, %o1
    set     s_ban_ide_c2 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
8:
    ba      1b
    add     %g2, 1, %g2
9:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_4, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ban_put_m64_res: prints "<W>x<H>" from OF_SRAM_M64_W/H (+0x610/+0x614).
ban_put_m64_res:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     0x610, %g1
    lduwa   [%o5 + %g1] 0x14, %o1
    brnz    %o1, 1f
    nop
    mov     1152, %o1
1:
    call    ban_put_dec
    nop
    call    ofw_uart_putc
    mov     0x78, %o1                       ! 'x'
    setx    BOOT_SRAM_PA, %g1, %o5
    set     0x614, %g1
    lduwa   [%o5 + %g1] 0x14, %o1
    brnz    %o1, 2f
    nop
    mov     900, %o1
2:
    call    ban_put_dec
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_O7_3, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

prom_por_banner:
boot_pc_ref:
    rd      %pc, %o4
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14

    ! Line 1: "\nsimh-ng <board_banner> Clean-Room Open Firmware\n"
    set     s_por_prefix - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    and     %o2, 7, %o2
    set     0x618, %g1
    lduwa   [%o5 + %g1] 0x14, %o3           ! bfl2 (bit 2 = alt model: Ultra 450 / Netra t1 105)
    cmp     %o2, 6
    bne     %xcc, 11f
    nop
    andcc   %o3, 4, %g0
    be      %xcc, 1f
    nop
    set     s_ban_u450 - boot_pc_ref, %o1
    ba,a    12f
11:
    cmp     %o2, 7
    bne     %xcc, 1f
    nop
    andcc   %o3, 4, %g0
    be      %xcc, 1f
    nop
    set     s_ban_netrat1_105 - boot_pc_ref, %o1
    ba,a    12f
1:
    set     boot_banner_tbl - boot_pc_ref, %o3
    add     %o4, %o3, %o3
    sllx    %o2, 2, %o2
    lduw    [%o3 + %o2], %o1
12:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    set     s_por_line1_end - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

    ! Line 2: "Clean-Room Open Firmware 3.x (OBP-compatible)  --  [<N>x ]<MHz> MHz, <MEM> MB memory installed.\n"
    set     s_por_line2_a - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x61C, %g1                      ! OF_SRAM_NCPUS
    lduwa   [%o5 + %g1] 0x14, %o1
    cmp     %o1, 1
    bleu    %xcc, 19f
    nop
    call    ban_put_dec
    nop
    call    ofw_uart_putc
    mov     0x78, %o1                       ! 'x'
    call    ofw_uart_putc
    mov     0x20, %o1                       ! ' '
19:
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x34, %g1
    lduwa   [%o5 + %g1] 0x14, %o1           ! clock_khz
    mov     1000, %g1
    udivx   %o1, %g1, %o1                   ! MHz
    call    ban_put_dec
    nop
    set     s_por_line2_b - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    ldxa    [%o5 + %g0] 0x14, %o1           ! mem_size bytes
    srlx    %o1, 20, %o1                    ! mem_size MB
    mov     %o1, %g6                        ! save total MB in %g6
    call    ban_put_dec
    nop
    set     s_por_line2_c - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

    ! Line 3: "Ethernet address <mac>, Host ID: <hostid>.\n\n"
    set     s_por_mac_pre - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    mov     0, %g2
2:
    cmp     %g2, 6
    bgeu    %xcc, 3f
    nop
    brz     %g2, 21f
    nop
    call    ofw_uart_putc
    mov     0x3A, %o1                       ! ':'
21:
    setx    BOOT_SRAM_PA, %g1, %o5
    add     %o5, 0x70, %o5
    lduba   [%o5 + %g2] 0x14, %o1
    call    ban_put_hex_byte
    mov     0, %o2
    ba      2b
    add     %g2, 1, %g2
3:
    set     s_por_hostid - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x78, %g1
    lduwa   [%o5 + %g1] 0x14, %o1
    call    ban_put_hex32
    nop
    set     s_por_dot_nl2 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

    ! BSD-3-Clause Clean-Room Box
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    and     %g1, 7, %g1
    cmp     %g1, 7
    bne     %xcc, 39f
    nop
    set     s_por_box_netra - boot_pc_ref, %o1
    ba,a    391f
39:
    set     s_por_box - boot_pc_ref, %o1
391:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

    ! Probing memory (split live MEMSIZE MB into DIMM Bank 0 / Bank 1)
    set     s_por_mem_hdr - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    add     %g6, 1, %g7
    srlx    %g7, 1, %g7                     ! bank0 = (mb + 1) / 2
    sub     %g6, %g7, %g6                   ! bank1 = mb - bank0
    set     s_por_bank0 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    call    ban_put_dec
    mov     %g7, %o1
    set     s_por_bank_ok0 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    brz     %g6, 4f
    nop
    set     s_por_bank1 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    call    ban_put_dec
    mov     %g6, %o1
    set     s_por_bank_ok1 - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
4:
    ! Live Bus Probe by board_id (1=SBUS, 2=SABRE, 3=HUMMINGBIRD, 4=PSYCHO)
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x64, %g1
    lduwa   [%o5 + %g1] 0x14, %g5           ! %g5 = board_id
    cmp     %g5, 1
    be      %xcc, ban_probe_sbus
    nop
    cmp     %g5, 3
    be      %xcc, 41f
    nop
    cmp     %g5, 4
    be      %xcc, 415f
    nop
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    and     %g1, 7, %g1
    cmp     %g1, 7
    be      %xcc, 417f
    nop
    set     s_por_sabre_hdr - boot_pc_ref, %o1
    ba,a    42f
41:
    set     s_por_hb_hdr - boot_pc_ref, %o1
    ba,a    42f
415:
    set     s_por_psycho_hdr - boot_pc_ref, %o1
    ba,a    42f
417:
    set     s_por_netra_hdr - boot_pc_ref, %o1
42:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ! Walk live PCI config space (0x1FE01000000ULL): bus 0..2, dev 0..31, fn 0..7
    mov     0, %g2                          ! bus
5:
    cmp     %g2, 3
    bgeu    %xcc, ban_after_probe
    nop
    mov     0, %g3                          ! dev
51:
    cmp     %g3, 32
    bgeu    %xcc, 59f
    nop
    mov     0, %g4                          ! fn
52:
    cmp     %g4, 8
    bgeu    %xcc, 58f
    nop
    setx    0x1FE01000000, %g1, %o5
    sllx    %g2, 16, %g1
    or      %o5, %g1, %o5
    sllx    %g3, 11, %g1
    or      %o5, %g1, %o5
    sllx    %g4, 8, %g1
    or      %o5, %g1, %o5
    lduwa   [%o5 + %g0] 0x14, %o3           ! raw PCI VID/DID bytes (BE-packed)
    set     0xFFFFFFFF, %g1
    cmp     %o3, %g1
    be      %xcc, 57f
    nop
    brz     %o3, 57f
    nop
    ! Skip host/PCI/ISA bridges: 108e:a000, 108e:a001, 108e:5000, 108e:8000, 10b9:1533
    set     0x8E1000A0, %g1
    cmp     %o3, %g1
    be      %xcc, 57f
    nop
    set     0x8E1001A0, %g1
    cmp     %o3, %g1
    be      %xcc, 57f
    nop
    set     0x8E100050, %g1
    cmp     %o3, %g1
    be      %xcc, 57f
    nop
    set     0x8E100080, %g1
    cmp     %o3, %g1
    be      %xcc, 57f
    nop
    set     0xB9103315, %g1
    cmp     %o3, %g1
    be      %xcc, 57f
    nop
    ! Check EBus2 (108e:1000 -> 0x8E100010)
    set     0x8E100010, %g1
    cmp     %o3, %g1
    bne     %xcc, 53f
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    and     %g1, 7, %g1
    cmp     %g1, 7
    bne     %xcc, 525f
    nop
    set     s_ban_ebus_netra - boot_pc_ref, %o1
    ba,a    526f
525:
    set     s_ban_ebus - boot_pc_ref, %o1
526:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    57f
53:
    ! Check HME (108e:1001 -> 0x8E100110)
    set     0x8E100110, %g1
    cmp     %o3, %g1
    bne     %xcc, 54f
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    and     %g1, 7, %g1
    cmp     %g1, 7
    bne     %xcc, 535f
    nop
    cmp     %g3, 4
    be      %xcc, 537f
    nop
    set     s_ban_hme0_netra - boot_pc_ref, %o1
    ba,a    538f
537:
    set     s_ban_hme1_netra - boot_pc_ref, %o1
    ba,a    538f
535:
    set     s_ban_hme - boot_pc_ref, %o1
538:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    57f
54:
    ! Check CMD646 IDE (1095:0646 -> 0x95104606)
    set     0x95104606, %g1
    cmp     %o3, %g1
    bne     %xcc, 55f
    nop
    set     s_ban_ide - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_BUS, %g1
    stxa    %g2, [%o5 + %g1] 0x14
    set     BAN_SAVE_DEV, %g1
    stxa    %g3, [%o5 + %g1] 0x14
    set     BAN_SAVE_FN, %g1
    stxa    %g4, [%o5 + %g1] 0x14
    call    ban_put_ide_list
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_BUS, %g1
    ldxa    [%o5 + %g1] 0x14, %g2
    set     BAN_SAVE_DEV, %g1
    ldxa    [%o5 + %g1] 0x14, %g3
    set     BAN_SAVE_FN, %g1
    ldxa    [%o5 + %g1] 0x14, %g4
    ba,a    57f
55:
    ! Check Mach64 m64B (1002:4754 -> 0x02105447)
    set     0x02105447, %g1
    cmp     %o3, %g1
    bne     %xcc, 56f
    nop
    set     s_ban_m64_a - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    call    ban_put_m64_res
    nop
    set     s_ban_m64_b - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    57f
56:
    ! Check Oxford OX16PCI954 MSER (1415:9501 -> 0x15140195)
    set     0x15140195, %g1
    cmp     %o3, %g1
    bne     %xcc, 565f
    nop
    call    ban_put_pci_prefix
    nop
    set     s_ban_mser_name - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    mov     %g3, %o1
    call    ban_put_hex_byte
    mov     0, %o2
    set     s_ban_mser_desc - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    57f
565:
    ! Check Sun X6540A Symbios 53C875 UltraSCSI (1000:000F -> 0x00100F00)
    set     0x00100F00, %g1
    cmp     %o3, %g1
    bne     %xcc, 568f
    nop
    call    ban_put_pci_prefix
    nop
    set     s_ban_glm_name - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    mov     %g3, %o1
    call    ban_put_hex_byte
    mov     0, %o2
    call    ofw_uart_putc
    mov     0x2C, %o1                       ! ','
    mov     %g4, %o1
    call    ban_put_hex_byte
    mov     0, %o2
    set     s_ban_glm_desc - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ! Print any live probed SCSI INQUIRY targets matching channel %g4
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_GLM_CNT, %g1
    lduwa   [%o5 + %g1] 0x14, %o2           ! %o2 = glm_cnt
    mov     0, %o3                          ! %o3 = idx
566:
    cmp     %o3, %o2
    bgeu    %xcc, 57f
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_GLM_TBL, %g1
    add     %o5, %g1, %o5
    mulx    %o3, BAN_GLM_STRIDE, %g1
    add     %o5, %g1, %o5                   ! %o5 = entry PA
    lduba   [%o5 + 0] 0x14, %g1             ! entry.fn
    cmp     %g1, %g4
    bne     %xcc, 567f
    nop
    set     BAN_SAVE_TMP0, %g1
    setx    BOOT_SRAM_PA, %o1, %o5
    stxa    %o2, [%o5 + %g1] 0x14
    set     BAN_SAVE_TMP1, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    set     s_ban_glm_tgt - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP1, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    set     BAN_GLM_TBL, %g1
    add     %o5, %g1, %o5
    mulx    %o3, BAN_GLM_STRIDE, %g1
    add     %o5, %g1, %o5
    add     %o5, 1, %o5
    lduba   [%o5 + %g0] 0x14, %o1           ! entry.tid
    call    ban_put_hex_byte
    mov     0, %o2
    set     s_ban_glm_col - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP1, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    set     BAN_GLM_TBL, %g1
    add     %o5, %g1, %o5
    mulx    %o3, BAN_GLM_STRIDE, %g1
    add     %o5, %g1, %o5
    add     %o5, 8, %o0                     ! line PA ptr (%o0 preserved by ofw_uart_putc)
5665:
    lduba   [%o0 + %g0] 0x14, %o1
    brz     %o1, 5666f
    nop
    call    ofw_uart_putc
    add     %o0, 1, %o0
    ba,a    5665b
5666:
    call    ofw_uart_putc
    mov     0x0A, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    set     BAN_SAVE_TMP1, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
567:
    ba      566b
    add     %o3, 1, %o3
568:
    ! Generic fallback: "<prefix>pci<vid>,<did>@<dev>\n" for any future PCI expansion card
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP1, %g1
    stxa    %o3, [%o5 + %g1] 0x14           ! save raw VID:DID
    call    ban_put_pci_prefix
    nop
    set     s_ban_pci_gen - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP1, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    srlx    %o3, 24, %o1                    ! VID_lo
    srlx    %o3, 16, %g1
    and     %g1, 0xFF, %g1                  ! VID_hi
    sllx    %g1, 8, %g1
    call    ban_put_hex16
    or      %o1, %g1, %o1                   ! VID
    call    ofw_uart_putc
    mov     0x2C, %o1                       ! ','
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP1, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    srlx    %o3, 8, %o1
    and     %o1, 0xFF, %o1                  ! DID_lo
    and     %o3, 0xFF, %g1                  ! DID_hi
    sllx    %g1, 8, %g1
    call    ban_put_hex16
    or      %o1, %g1, %o1                   ! DID
    call    ofw_uart_putc
    mov     0x40, %o1                       ! '@'
    mov     %g3, %o1                        ! dev
    call    ban_put_hex_byte
    mov     0, %o2
    call    ofw_uart_putc
    mov     0x0A, %o1                       ! '\n'
57:
    ba      52b
    add     %g4, 1, %g4
58:
    ba      51b
    add     %g3, 1, %g3
59:
    ba      5b
    add     %g2, 1, %g2

ban_probe_sbus:
    set     s_por_sbus_hdr - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %g2           ! board_flags
    andcc   %g2, 0x100, %g0                 ! HAS_FAS
    be      %xcc, 61f
    nop
    set     s_ban_fas - boot_pc_ref, %o1
    ba,a    62f
61:
    set     s_ban_esp - boot_pc_ref, %o1
62:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    andcc   %g2, 0x200, %g0                 ! HAS_HME
    be      %xcc, 63f
    nop
    set     s_ban_sbus_hme - boot_pc_ref, %o1
    ba,a    64f
63:
    set     s_ban_sbus_le - boot_pc_ref, %o1
64:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

ban_after_probe:
    ! Console line
    set     s_ban_cons_pre - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    setx    BOOT_SRAM_PA, %g1, %o5
    set     0x618, %g1
    lduwa   [%o5 + %g1] 0x14, %g2           ! bfl2 (bit 0 = screen)
    andcc   %g2, 1, %g0
    be      %xcc, 71f
    nop
    set     s_ban_cons_scr - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    call    ban_put_m64_res
    nop
    set     s_ban_cons_scr_end - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    72f
71:
    set     s_ban_cons_ser - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
72:
    ! Boot device line
    cmp     %g5, 1
    be      %xcc, 73f
    nop
    cmp     %g5, 3
    be      %xcc, 74f
    nop
    cmp     %g5, 4
    be      %xcc, 745f
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    and     %g1, 7, %g1
    cmp     %g1, 7
    be      %xcc, 745f
    nop
    set     s_ban_boot_sabre - boot_pc_ref, %o1
    ba,a    75f
73:
    set     s_ban_boot_sbus - boot_pc_ref, %o1
    ba,a    75f
74:
    set     s_ban_boot_hb - boot_pc_ref, %o1
    ba,a    75f
745:
    set     s_ban_boot_psycho - boot_pc_ref, %o1
75:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

    ! Open Firmware Environment summary + "ok "
    set     s_ban_env_hdr - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    andcc   %g2, 1, %g0
    be      %xcc, 76f
    nop
    set     s_ban_out_scr - boot_pc_ref, %o1
    ba,a    77f
76:
    set     s_ban_out_ttya - boot_pc_ref, %o1
77:
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

    ! On Enterprise 450 (SPARC_BUS_PSYCHO == 4) or Netra t1 (mach_id == 7),
    ! enter clean-room interactive ok prompt.
    cmp     %g5, 4
    be      %xcc, e450_ok_loop
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    and     %g1, 7, %g1
    cmp     %g1, 7
    be      %xcc, e450_ok_loop
    nop

    setx    BOOT_SRAM_PA, %g1, %o5
    set     BOOT_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ==================== Clean-Room E450 Interactive ok Prompt ====================
! Supports: probe-scsi-all, show-devs, devalias, read-disk, read-cd, power-off
! Line buffer at PA 0x00011000 (256 B) in low RAM.
    .equ E450_LINE_PA, 0x00011000

e450_ok_loop:
    setx    E450_LINE_PA, %g1, %g6          ! %g6 = buf cursor
    clr     %g7                             ! %g7 = buf len
1:
    call    ofw_uart_getc
    nop
    cmp     %o1, -2
    be      %xcc, 1b
    nop
    cmp     %o1, 0x0D                       ! CR
    be      %xcc, e450_cmd_exec
    nop
    cmp     %o1, 0x0A                       ! LF
    be      %xcc, e450_cmd_exec
    nop
    cmp     %o1, 0x08                       ! BS
    be      %xcc, 2f
    nop
    cmp     %o1, 0x7F                       ! DEL
    be      %xcc, 2f
    nop
    cmp     %g7, 120
    bgeu    %xcc, 1b
    nop
    stba    %o1, [%g6 + %g7] 0x14
    add     %g7, 1, %g7
    call    ofw_uart_putc
    nop
    ba,a    1b
2:
    brz     %g7, 1b
    nop
    sub     %g7, 1, %g7
    call    ofw_uart_putc
    mov     0x08, %o1
    ba,a    1b

e450_cmd_exec:
    stba    %g0, [%g6 + %g7] 0x14
    call    ofw_uart_putc
    mov     0x0A, %o1
    brz     %g7, e450_ok_prompt
    nop
    ! Check first character dispatch (compact & deterministic)
    lduba   [%g6 + %g0] 0x14, %o2
    cmp     %o2, 0x70                       ! 'p' -> probe-scsi-all or power-off
    be      %xcc, e450_cmd_p
    nop
    cmp     %o2, 0x73                       ! 's' -> show-devs
    be      %xcc, e450_cmd_show_devs
    nop
    cmp     %o2, 0x64                       ! 'd' -> devalias
    be      %xcc, e450_cmd_devalias
    nop
    cmp     %o2, 0x72                       ! 'r' -> read-disk / read-cd
    be      %xcc, e450_cmd_read
    nop
    set     s_e450_unk - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    e450_ok_prompt

e450_cmd_p:
    mov     1, %g1
    lduba   [%g6 + %g1] 0x14, %o2
    cmp     %o2, 0x6F                       ! 'o' -> power-off
    bne     %xcc, e450_cmd_probe_scsi
    nop
    hcall   2
    ba,a    e450_ok_prompt

e450_cmd_probe_scsi:
    ! Live-probe glm0 targets 0..5 and glm1 targets 0, 6 via ASM SYM53C875 INQUIRY!
    ! Save boot_pc_ref (%o4) in SRAM across ofw_glm_inquiry calls (which clobber %o4)
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    mov     0, %g2                          ! ch = 0
10:
    cmp     %g2, 2
    bgeu    %xcc, e450_ok_prompt
    nop
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o4
    set     s_e450_ps_ch - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    mov     %g2, %o1
    add     %o1, 0x32, %o1                  ! '2' or '3' (scsi@2 / scsi@3)
    call    ofw_uart_putc
    nop
    call    ofw_uart_putc
    mov     0x0A, %o1
    mov     0, %g3                          ! tid = 0..6, 8..15
11:
    cmp     %g3, 16
    bgeu    %xcc, 14f
    nop
    cmp     %g3, 7
    be      %xcc, 13f
    nop
    mov     %g2, %o1
    call    ofw_glm_inquiry
    mov     %g3, %o2
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o4
    brz     %o1, 13f
    nop
    set     s_e450_ps_tid - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    mov     %g3, %o1
    call    ban_put_dec
    nop
    call    ofw_uart_putc
    mov     0x20, %o1
    ! Print INQUIRY vendor+product bytes 8..31 from GLM_DMA_DATA (0x00010200)
    setx    0x00010208, %g1, %o0
    mov     24, %g4
12:
    brz     %g4, 125f
    nop
    lduba   [%o0 + %g0] 0x14, %o1
    cmp     %o1, 0x20
    blu     %xcc, 122f
    nop
    call    ofw_uart_putc
    nop
122:
    add     %o0, 1, %o0
    ba      12b
    sub     %g4, 1, %g4
125:
    call    ofw_uart_putc
    mov     0x0A, %o1
13:
    ba      11b
    add     %g3, 1, %g3
14:
    ba      10b
    add     %g2, 1, %g2

e450_cmd_show_devs:
    ! Walk live OFWT nodes at 0x1FFF0050000 and print every path
    setx    0x1FFF0050000, %g1, %g2         ! tree base
    lduwa   [%g2 + %g0] 0x14, %o1
    set     0x4F465754, %g1                 ! "OFWT"
    cmp     %o1, %g1
    bne     %xcc, e450_ok_prompt
    nop
    mov     4, %g1
    lduwa   [%g2 + %g1] 0x14, %g3           ! nnodes
    mov     8, %g1
    lduwa   [%g2 + %g1] 0x14, %g4           ! nodes_off
    add     %g2, %g4, %g4                   ! cur node ptr
20:
    brz     %g3, e450_ok_prompt
    nop
    mov     16, %g1
    lduwa   [%g4 + %g1] 0x14, %o1           ! path_off
    call    ofw_uart_puts_pa
    add     %g2, %o1, %o1
    call    ofw_uart_putc
    mov     0x0A, %o1
    add     %g4, 32, %g4
    ba      20b
    sub     %g3, 1, %g3

e450_cmd_devalias:
    set     s_e450_aliases - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    e450_ok_prompt

e450_cmd_read:
    ! Save boot_pc_ref (%o4) across ofw_glm_read10 (which clobbers %o4)
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    ! "read-disk" -> glm0 tid 0 lba 0; "read-cd" -> try glm0 tid 6 then glm1 tid 6
    mov     5, %g1
    lduba   [%g6 + %g1] 0x14, %o2
    cmp     %o2, 0x63                       ! 'c' -> read-cd
    be      %xcc, 30f
    nop
    mov     0, %o1
    mov     0, %o2
    mov     0, %o3
    call    ofw_glm_read10
    mov     512, %o4
    ba,a    31f
30:
    mov     0, %o1
    mov     6, %o2
    mov     0, %o3
    call    ofw_glm_read10
    mov     2048, %o4
    brnz    %o1, 31f
    nop
    mov     1, %o1
    mov     6, %o2
    mov     0, %o3
    call    ofw_glm_read10
    mov     2048, %o4
31:
    setx    BOOT_SRAM_PA, %g1, %o5
    set     BAN_SAVE_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o4
    brz     %o1, 33f
    nop
    setx    0x00010200, %g1, %o0            ! GLM_DMA_DATA
    mov     64, %g4
32:
    brz     %g4, 325f
    nop
    lduba   [%o0 + %g0] 0x14, %o1
    brz     %o1, 325f
    nop
    cmp     %o1, 0x20
    blu     %xcc, 322f
    nop
    cmp     %o1, 0x7F
    bgeu    %xcc, 322f
    nop
    call    ofw_uart_putc
    nop
322:
    add     %o0, 1, %o0
    ba      32b
    sub     %g4, 1, %g4
325:
    call    ofw_uart_putc
    mov     0x0A, %o1
    ba,a    e450_ok_prompt
33:
    set     s_e450_rd_err - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1

e450_ok_prompt:
    set     s_e450_ok - boot_pc_ref, %o1
    call    ofw_uart_puts_va
    add     %o4, %o1, %o1
    ba,a    e450_ok_loop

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
    lduwa   [%o5 + %g1] 0x14, %o2           ! boot_mode (1=hostfs, 2=device, 3=scsi-glm)
    cmp     %o2, 2
    be      %xcc, 1f
    nop
    cmp     %o2, 3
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
    .word   s_ban_e450 - boot_pc_ref
    .word   s_ban_netrat1_100 - boot_pc_ref

s_por_prefix:   .asciz "\nsimh-ng "
s_por_line1_end:.asciz " Clean-Room Open Firmware\n"
s_por_line2_a:  .asciz "Clean-Room Open Firmware 3.x (OBP-compatible)  --  "
s_por_line2_b:  .asciz " MHz, "
s_por_line2_c:  .asciz " MB memory installed.\n"
s_por_mac_pre:  .asciz "Ethernet address "
s_por_hostid:   .asciz ", Host ID: "
s_por_dot_nl2:  .asciz ".\n\n"
s_por_box:
    .ascii "     ______     simh-ng Clean-Room Open Firmware V1.0 (Sun Ultra 5 / sun4u)\n"
    .ascii "   /###/\\###\\   (C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)\n"
    .ascii "  |###|\\_ \\##|  Licensed under the BSD 3-Clause License\n"
    .ascii "  |###\\ _\\/##|  SPDX-License-Identifier: BSD-3-Clause\n"
    .ascii "   \\###\\/###/   Upstream SIMH components MIT licensed.\n"
    .asciz "     ------     Console: ttya (9600 8N1, VT100) / m64B\n\n"
s_por_box_netra:
    .ascii "     ______     simh-ng Clean-Room Open Firmware V1.0 (Sun Netra t1 / sun4u)\n"
    .ascii "   /###/\\###\\   (C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)\n"
    .ascii "  |###|\\_ \\##|  Licensed under the BSD 3-Clause License\n"
    .ascii "  |###\\ _\\/##|  SPDX-License-Identifier: BSD-3-Clause\n"
    .ascii "   \\###\\/###/   Upstream SIMH components MIT licensed.\n"
    .asciz "     ------     Console: ttya (9600 8N1, VT100, LOM A)\n\n"
s_por_mem_hdr:  .asciz "Probing memory...\n"
s_por_bank0:    .asciz "  Bank 0: "
s_por_bank_ok0: .asciz " MB (DIMM 0/1)  OK\n"
s_por_bank1:    .asciz "  Bank 1: "
s_por_bank_ok1: .asciz " MB (DIMM 2/3)  OK\n"
s_por_sabre_hdr:.asciz "\nProbing /pci@1f,0 (Sabre PCI Host Bridge)...\n"
s_por_hb_hdr:   .asciz "\nProbing /pci@1f,0 (Hummingbird PCI Host Bridge)...\n"
s_por_psycho_hdr:.asciz "\nProbing /pci@1f,4000 & /pci@1f,2000 (Psycho Dual-PBM PCI Host Bridge)...\n"
s_por_netra_hdr: .asciz "\nProbing /pci@1f,4000 (Netra t1 PCI Host Bridge)...\n"
s_ban_ebus_netra:
    .asciz "  /pci@1f,4000/ebus@1                (PCIO / EBus2)\n    /eeprom@14,0                     (M48T59 NVRAM / TOD)\n    /se@14,400000                    (SAB82532 Dual Serial, LOM A/B)\n    /lom@14,300000                   (SUNW,lom LOMlite)\n"
s_ban_hme0_netra:.asciz "  /pci@1f,4000/network@1,1           (hme0 - Happy Meal 10/100 Ethernet)\n"
s_ban_hme1_netra:.asciz "  /pci@1f,4000/network@4             (hme1 - Happy Meal 10/100 Ethernet)\n"
s_por_sbus_hdr: .asciz "\nProbing /sbus@1f,0 (SysIO SBus Host Bridge)...\n"
s_ban_ebus:
    .ascii "  /pci@1f,0/pci@1,1/ebus@1           (Cheerio EBus / SuperIO)\n"
    .ascii "  /pci@1f,0/pci@1,1/ebus@1/se@14,400000      (Serial A/B)\n"
    .ascii "  /pci@1f,0/pci@1,1/ebus@1/su@14,3083f8      (Keyboard/Mouse)\n"
    .ascii "  /pci@1f,0/pci@1,1/ebus@1/fdthree@14,3023f0 (Floppy Controller)\n"
    .asciz "  /pci@1f,0/pci@1,1/ebus@1/SUNW,CS4231@14,200000 (Audio)\n"
s_ban_hme:      .asciz "  /pci@1f,0/pci@1,1/network@1,1      (hme0 - Happy Meal 10/100 Ethernet)\n"
s_ban_ide:      .asciz "  /pci@1f,0/pci@1,1/ide@3            (CMD646 PCI-EIDE Controller)\n"
s_ban_ide_d0:   .asciz "    /disk@"
s_ban_ide_d1:   .asciz ",0                        "
s_ban_sp2:      .asciz "  "
s_ban_ide_c0:   .asciz "    /cdrom@"
s_ban_ide_c1:   .asciz ",0                       "
s_ban_ide_c2:   .asciz "  CD-ROM\n"
s_ban_m64_a:    .asciz "  /pci@1f,0/pci@1,1/SUNW,m64B@2      (ATI Rage II+ / Mach64, "
s_ban_m64_b:    .asciz ")\n"
s_ban_pfx_simba_b: .asciz "  /pci@1f,0/pci@1,1/"
s_ban_pfx_simba_a: .asciz "  /pci@1f,0/pci@1,0/"
s_ban_pfx_hb:      .asciz "  /pci@1f,0/"
s_ban_mser_name: .asciz "serial@"
s_ban_mser_desc: .asciz "         (pci1415,9501 - OX16PCI954 Quad 16550A)\n"
s_ban_glm_name:  .asciz "scsi@"
s_ban_glm_desc:  .asciz "         (pci1000,000f - Symbios 53C875 UltraSCSI)\n"
s_ban_glm_tgt:   .asciz "      target "
s_ban_glm_col:   .asciz ": "
s_ban_pci_gen:   .asciz "pci"
s_ban_fas:      .asciz "  /sbus@1f,0/SUNW,fas                (Fast-Wide SCSI)\n"
s_ban_esp:      .asciz "  /sbus@1f,0/esp                     (SCSI-2)\n"
s_ban_sbus_hme: .asciz "  /sbus@1f,0/SUNW,hme                (Happy Meal 10/100 Ethernet)\n"
s_ban_sbus_le:  .asciz "  /sbus@1f,0/le                      (Am7990 LANCE Ethernet)\n"
s_ban_gb:       .asciz " GB"
s_ban_mb:       .asciz " MB"
s_ban_cons_pre: .asciz "\nConsole: "
s_ban_cons_scr: .asciz "/pci@1f,0/pci@1,1/SUNW,m64B@2 ("
s_ban_cons_scr_end: .asciz ")\n"
s_ban_cons_ser: .asciz "ttya (9600,8,n,1)\n"
s_ban_boot_sabre: .asciz "Boot device: /pci@1f,0/pci@1,1/ide@3/disk@0,0:a  File and args:\n"
s_ban_boot_hb:    .asciz "Boot device: /pci@1f,0/ide@d/disk@0,0:a  File and args:\n"
s_ban_boot_psycho:.asciz "Boot device: /pci@1f,4000/scsi@2/disk@0,0:a  File and args:\n"
s_ban_boot_sbus:  .asciz "Boot device: /sbus@1f,0/SUNW,fas/sd@0,0:a  File and args:\n"
s_ban_env_hdr:
    .ascii "\nOpen Firmware Environment:\n"
    .ascii "  auto-boot?       false\n"
    .ascii "  boot-device      disk net\n"
    .ascii "  diag-switch?     false\n"
    .ascii "  input-device     ttya\n"
    .asciz "  output-device    "
s_ban_out_scr:  .asciz "screen\nok "
s_ban_out_ttya: .asciz "ttya\nok "
s_ban_u1:       .asciz "Sun Ultra 1 (sun4u)"
s_ban_u1e:      .asciz "Sun Ultra 1E (sun4u)"
s_ban_u2:       .asciz "Sun Ultra 2 (sun4u)"
s_ban_u5:       .asciz "Sun Ultra 5 (sun4u)"
s_ban_b100:     .asciz "Sun Blade 100 (sun4u)"
s_ban_b150:     .asciz "Sun Blade 150 (sun4u)"
s_ban_e450:        .asciz "Sun Enterprise 450 (sun4u)"
s_ban_u450:        .asciz "Sun Ultra 450 (sun4u)"
s_ban_netrat1_100: .asciz "Sun Netra t1 100 (-48V DC) (sun4u)"
s_ban_netrat1_105: .asciz "Sun Netra t1 105 (AC) (sun4u)"
s_e450_ok:      .asciz "ok "
s_e450_unk:     .asciz "?\n"
s_e450_rd_err:  .asciz "SCSI READ(10) failed\n"
s_e450_ps_ch:   .asciz "/pci@1f,4000/scsi@"
s_e450_ps_tid:  .asciz "  Target "
s_e450_aliases:
    .ascii "disk   /pci@1f,4000/scsi@2/disk@0,0\n"
    .ascii "disk0  /pci@1f,4000/scsi@2/disk@0,0\n"
    .ascii "cdrom  /pci@1f,4000/scsi@3/disk@6,0\n"
    .ascii "net    /pci@1f,4000/network@1,1\n"
    .ascii "ttya   /pci@1f,4000/ebus@1/se@14,400000:a\n"
    .asciz "ttyb   /pci@1f,4000/ebus@1/se@14,400000:b\n"

s_hfs_dir_err:  .asciz "HOSTFS: dir failed\n"
s_hfs_unatt:    .asciz "HOSTFS: not attached\n"
s_hfs_nofn:     .asciz "HOSTFS: missing filename\n"
s_hfs_open_err: .asciz "HOSTFS: cannot open host:"
s_hfs_load_err: .asciz "HOSTFS: image load failed\n"
s_hfs_boot_pre: .asciz "simh-ng HostFS booting host:"
s_hfs_boot_mid: .asciz " (entry=0x"
s_hfs_boot_end: .asciz ")\n"

    .align 4
