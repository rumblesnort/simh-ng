! ultra5_prom.S: Clean-room Sun Ultra 5 (sun4u) Reset & Open Firmware PROM stub
! Copyright (c) 2026, Richard Fogle
! SPDX-License-Identifier: BSD-3-Clause

    .org 0x1FFF0000000
    ! Vector 0x00: reserved
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop

    .org 0x1FFF0000020
    ! Vector 0x01: Power-On Reset (POR)
por_entry:
    wrpr    %g0, 0x14, %pstate      ! PRIV=1, PEF=1, RED=0, AM=0, IE=0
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
    hcall   0                       ! PROM init + banner + "ok "
halt_loop:
    hcall   2                       ! Request SIMH stop
    ba      halt_loop
    nop

    ! Vector 0x24: clean_window (0x24 * 32 = 0x480)
    .org 0x1FFF0000480
clean_win_vec:
    clr     %l0
    clr     %l1
    clr     %l2
    clr     %l3
    clr     %l4
    clr     %l5
    clr     %l6
    clr     %l7
    rdpr    %cleanwin, %o0
    add     %o0, 1, %o0
    wrpr    %o0, 0, %cleanwin
    retry

    ! Vector 0x64: fast_instruction_access_MMU_miss (0x64 * 32 = 0xC80)
    .org 0x1FFF0000C80
    ba,a    immu_miss_common

    ! Vector 0x68: fast_data_access_MMU_miss (0x68 * 32 = 0xD00)
    .org 0x1FFF0000D00
    ba,a    dmmu_miss_common

    ! Vectors 0x80..0x9F: spill_0_normal .. spill_7_normal (0x1000..0x13E0)
    .org 0x1FFF0001000
    ba,a    spill_common
    .org 0x1FFF0001080
    ba,a    spill_common
    .org 0x1FFF0001100
    ba,a    spill_common
    .org 0x1FFF0001180
    ba,a    spill_common
    .org 0x1FFF0001200
    ba,a    spill_common
    .org 0x1FFF0001280
    ba,a    spill_common
    .org 0x1FFF0001300
    ba,a    spill_common
    .org 0x1FFF0001380
    ba,a    spill_common

    ! Vectors 0xC0..0xDF: fill_0_normal .. fill_7_normal (0x1800..0x1BE0)
    .org 0x1FFF0001800
    ba,a    fill_common
    .org 0x1FFF0001880
    ba,a    fill_common
    .org 0x1FFF0001900
    ba,a    fill_common
    .org 0x1FFF0001980
    ba,a    fill_common
    .org 0x1FFF0001A00
    ba,a    fill_common
    .org 0x1FFF0001A80
    ba,a    fill_common
    .org 0x1FFF0001B00
    ba,a    fill_common
    .org 0x1FFF0001B80
    ba,a    fill_common

    ! CIF entry trampoline at fixed offset 0x2000 (PA 0x1FFF0002000 / VA 0xF0002000)
    .org 0x1FFF0002000
cif_entry:
    ba,a    cif_dispatch

    ! Machine runtime flags at fixed offsets 0x2020..0x202B
    !   0x2020 cif_sabre_flag : set to 1 by rom_reset on Ultra 5 Sabre
    !   0x2024 cif_ramdisk_ph : dynamic /ramdisk-root phandle (peer of /pci@1f,0)
    !   0x2028 cif_dirty_mask : bitmask of node IDs mutated by setprop
    .org 0x1FFF0002020
cif_sabre_flag:
    .word   0
cif_ramdisk_ph:
    .word   0
cif_dirty_mask:
    .word   0

    ! Fixed Tier 1 HostFS SPARC v9 vector table (PA 0x1FFF0002030 / VA 0xF0002030)
    .org 0x1FFF0002030
    ba,a    hostfs_probe
    nop
    ba,a    hostfs_call
    nop
    ba,a    hostfs_open
    nop
    ba,a    hostfs_read
    nop
    ba,a    hostfs_close
    nop
    ba,a    hostfs_readdir
    nop

    ! ==================== Native SPARC v9 IMMU / DMMU TLB Miss Handlers ====================
    ! Runs with PSTATE.MG = 1 (dedicated MMU globals %g1..%g7) and PRIV = 1.
    ! Reads OBP runtime scratch SRAM at PA 0x1FFF0070000 via ASI_PHYS_USE_EC (0x14):
    !   +0x000 : of_mem_size        (uint64)
    !   +0x010 : of_kmem64_base     (uint64)
    !   +0x018 : of_kmem64_end      (uint64)
    !   +0x020 : of_kmem64_pagemask (uint64)
    !   +0x028 : of_kmem64_template (uint64)
    !   +0x030 : of_map_count       (uint32)
    !   +0x400 : of_maps[1024]      (32 B each: va, pa, size [0=free], mode)
    ! Falls through to hcall 3/4 only on a truly unmapped fatal miss.
    .org 0x1FFF0002100
immu_miss_common:
    mov     0x30, %g1
    ldxa    [%g1] 0x50, %g2             ! %g2 = IMMU TAG_ACCESS
    ba      tlb_miss_lookup
    mov     1, %g7                      ! %g7 = 1 (IMMU)

dmmu_miss_common:
    mov     0x30, %g1
    ldxa    [%g1] 0x58, %g2             ! %g2 = DMMU TAG_ACCESS
    clr     %g7                         ! %g7 = 0 (DMMU)

tlb_miss_lookup:
    srlx    %g2, 13, %g2
    sllx    %g2, 13, %g2                ! %g2 = page-aligned VA
    sethi   %hi(0x1FFF0000), %g1
    sllx    %g1, 12, %g1
    sethi   %hi(0x70000), %g3
    or      %g1, %g3, %g1               ! %g1 = 0x1FFF0070000 (OBP scratch SRAM PA)

    ! 1. Solaris 10/11 kmem64 va>tte-data hook
    mov     0x10, %g3
    ldxa    [%g1 + %g3] 0x14, %g4       ! %g4 = kmem64_base
    mov     0x18, %g3
    ldxa    [%g1 + %g3] 0x14, %g5       ! %g5 = kmem64_end
    cmp     %g5, %g4
    bleu    %xcc, tlb_chk_maps
    nop
    cmp     %g2, %g4
    blu     %xcc, tlb_chk_maps
    nop
    cmp     %g2, %g5
    bgeu    %xcc, tlb_chk_maps
    nop
    mov     0x20, %g3
    ldxa    [%g1 + %g3] 0x14, %g5       ! %g5 = kmem64_pagemask
    and     %g2, %g5, %g6
    sub     %g6, %g4, %g6
    mov     0x28, %g3
    ldxa    [%g1 + %g3] 0x14, %g5       ! %g5 = kmem64_template
    ba      tlb_install_tte
    add     %g6, %g5, %g6               ! %g6 = TTE

    ! 2. Walk OBP translation map table (of_maps[0..of_map_count-1])
tlb_chk_maps:
    mov     0x30, %g3
    lduwa   [%g1 + %g3] 0x14, %g4       ! %g4 = of_map_count
    brz     %g4, tlb_chk_ram
    nop
    sllx    %g4, 5, %g4                 ! count * 32
    add     %g1, 0x400, %g3             ! %g3 = &of_maps[0] PA
    add     %g3, %g4, %g4               ! %g4 = end PA
tlb_map_loop:
    mov     16, %g5
    ldxa    [%g3 + %g5] 0x14, %g6       ! %g6 = entry.size (0 = unused)
    brz     %g6, tlb_map_next
    nop
    ldxa    [%g3] 0x14, %g5             ! %g5 = entry.va
    cmp     %g2, %g5
    blu     %xcc, tlb_map_next
    nop
    sub     %g2, %g5, %g5               ! %g5 = va - entry.va
    cmp     %g5, %g6
    bgeu    %xcc, tlb_map_next
    nop
    mov     8, %g6
    ldxa    [%g3 + %g6] 0x14, %g6       ! %g6 = entry.pa
    ba      tlb_build_tte
    add     %g6, %g5, %g5               ! %g5 = pa = entry.pa + (va - entry.va)
tlb_map_next:
    add     %g3, 32, %g3
    cmp     %g3, %g4
    blu     %xcc, tlb_map_loop
    nop

    ! 3. Identity RAM fallback (va < of_mem_size)
tlb_chk_ram:
    ldxa    [%g1] 0x14, %g4             ! %g4 = of_mem_size
    cmp     %g2, %g4
    bgeu    %xcc, tlb_unmapped
    mov     %g2, %g5                    ! %g5 = pa = va

    ! Build 8 KB TTE: V=1 (bit 63) | (pa & 0x000001FFFFFFE000) | P|W (0x06)
tlb_build_tte:
    sllx    %g5, 23, %g6                ! clear bits [63:41]
    srlx    %g6, 36, %g6                ! clear bits [12:0]
    sllx    %g6, 13, %g6
    mov     1, %g4
    sllx    %g4, 63, %g4
    or      %g6, %g4, %g6
    or      %g6, 0x06, %g6

tlb_install_tte:
    brz     %g7, tlb_install_dmmu
    nop
    stxa    %g6, [%g0] 0x54             ! ASI_ITLB_DATA_IN
    retry
tlb_install_dmmu:
    stxa    %g6, [%g0] 0x5C             ! ASI_DTLB_DATA_IN
    retry

tlb_unmapped:
    brz     %g7, tlb_unmapped_d
    nop
    hcall   3
    retry
tlb_unmapped_d:
    hcall   4
    retry

    ! TL>1 Vector 0x64: fast_instruction_access_MMU_miss (0x4000 + 0xC80 = 0x4C80)
    .org 0x1FFF0004C80
    ba,a    immu_miss_common

    ! TL>1 Vector 0x68: fast_data_access_MMU_miss (0x4000 + 0xD00 = 0x4D00)
    .org 0x1FFF0004D00
    ba,a    dmmu_miss_common

spill_common:
    andcc   %sp, 1, %g0
    be      spill_32
    nop
    add     %sp, 2047, %g1
    stx     %l0, [%g1 + 0]
    stx     %l1, [%g1 + 8]
    stx     %l2, [%g1 + 16]
    stx     %l3, [%g1 + 24]
    stx     %l4, [%g1 + 32]
    stx     %l5, [%g1 + 40]
    stx     %l6, [%g1 + 48]
    stx     %l7, [%g1 + 56]
    stx     %i0, [%g1 + 64]
    stx     %i1, [%g1 + 72]
    stx     %i2, [%g1 + 80]
    stx     %i3, [%g1 + 88]
    stx     %i4, [%g1 + 96]
    stx     %i5, [%g1 + 104]
    stx     %fp, [%g1 + 112]
    stx     %i7, [%g1 + 120]
    saved
    retry
spill_32:
    stw     %l0, [%sp + 0]
    stw     %l1, [%sp + 4]
    stw     %l2, [%sp + 8]
    stw     %l3, [%sp + 12]
    stw     %l4, [%sp + 16]
    stw     %l5, [%sp + 20]
    stw     %l6, [%sp + 24]
    stw     %l7, [%sp + 28]
    stw     %i0, [%sp + 32]
    stw     %i1, [%sp + 36]
    stw     %i2, [%sp + 40]
    stw     %i3, [%sp + 44]
    stw     %i4, [%sp + 48]
    stw     %i5, [%sp + 52]
    stw     %fp, [%sp + 56]
    stw     %i7, [%sp + 60]
    saved
    retry

fill_common:
    andcc   %sp, 1, %g0
    be      fill_32
    nop
    add     %sp, 2047, %g1
    ldx     [%g1 + 0], %l0
    ldx     [%g1 + 8], %l1
    ldx     [%g1 + 16], %l2
    ldx     [%g1 + 24], %l3
    ldx     [%g1 + 32], %l4
    ldx     [%g1 + 40], %l5
    ldx     [%g1 + 48], %l6
    ldx     [%g1 + 56], %l7
    ldx     [%g1 + 64], %i0
    ldx     [%g1 + 72], %i1
    ldx     [%g1 + 80], %i2
    ldx     [%g1 + 88], %i3
    ldx     [%g1 + 96], %i4
    ldx     [%g1 + 104], %i5
    ldx     [%g1 + 112], %fp
    ldx     [%g1 + 120], %i7
    restored
    retry
fill_32:
    lduw    [%sp + 0], %l0
    lduw    [%sp + 4], %l1
    lduw    [%sp + 8], %l2
    lduw    [%sp + 12], %l3
    lduw    [%sp + 16], %l4
    lduw    [%sp + 20], %l5
    lduw    [%sp + 24], %l6
    lduw    [%sp + 28], %l7
    lduw    [%sp + 32], %i0
    lduw    [%sp + 36], %i1
    lduw    [%sp + 40], %i2
    lduw    [%sp + 44], %i3
    lduw    [%sp + 48], %i4
    lduw    [%sp + 52], %i5
    lduw    [%sp + 56], %fp
    lduw    [%sp + 60], %i7
    restored
    retry

    ! Clean-room IEEE 1275 Open Firmware code & static device tree (past trap table)
    .org 0x1FFF0005000
    .include "ofw_cif.S"
    .include "ofw_tree.S"
    .include "ofw_hostfs.S"
