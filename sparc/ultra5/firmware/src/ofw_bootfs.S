! ofw_bootfs.S: Clean-room SPARC v9 Solaris 10/11 Newboot OF_IH_BOOTFS
!               CIF call-method Package (open-file, close-file, size-file,
!               cinfo-file, seek-file, read-file)
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
!   [OBP3]     OpenBoot 3.x Command Reference Manual (Sun Part Nos. 802-3242 / 802-5837)
!   [UFS]      BSD FFS / Solaris UFS1/UFS2 On-Disk Structure
!   [ECMA119]  ECMA-119 / ISO-9660 Volume and File Structure of CDROM
!   [RRIP]     IEEE P1282 Rock Ridge Interchange Protocol (Rev. 1.12)
!   [RFC1950]  ZLIB Compressed Data Format Specification v3.3 (for Solaris Zcmp)
!   [RFC1951]  DEFLATE Compressed Data Format Specification v1.3 (for Solaris Zcmp)
!
! Dedicated 24 MB physical pool (OF_SRAM_BOOTFS_POOL at SRAM +0x728, reserved
! in OF_SRAM_PHYS_USED & below OF_SRAM_PHYS_LIMIT during db_finish_newboot so
! Solaris /memory 'available' never allocates inside it):
!   +0x000000  BF_INITED    (u32)
!   +0x000004  BF_TYPE      (u32: 0=none, 1=UFS, 2=ISO)
!   +0x000008  BF_HAS_FB    (u32: 0/1)
!   +0x00000C  BF_FB_TYPE   (u32: 1=UFS, 2=ISO)
!   +0x000010  BF_N_OPEN    (u32: active open FD count)
!   +0x000018  BF_BUMP      (u64: arena allocation offset; reset when BF_N_OPEN==0)
!   +0x000080  BF_FDS[32]   (32 B each: +0 used [u32], +8 data_pa [u64],
!                            +16 size [u64], +24 pos [u64])
!   +0x000500  BF_UFS       (128 B primary boot_archive UFS_FS)
!   +0x000580  BF_ISO       (96 B  primary boot_archive ISO_FS)
!   +0x000600  BF_FB_UFS    (128 B fallback root UFS_FS)
!   +0x000680  BF_FB_ISO    (96 B  fallback root ISO_FS)
!   +0x000700  BF_PATH_BUF  (256 B guest path copy)
!   +0x001000  BF_INF_WS    (4 KB  ofw_inflate.S workspace)
!   +0x010000  BF_FS_WS     (4 MB  ofw_fs.S workspace)
!   +0x410000  BF_ZCMP_TMP  (4 MB  compressed Zcmp source staging buffer)
!   +0x800000  BF_ARENA     (16 MB open-file data buffer arena)

    .equ BF_SRAM_PA,       0x1FFF0070000
    .equ BF_SRAM_POOL,     0x728
    .equ BF_INITED,        0x000000
    .equ BF_TYPE,          0x000004
    .equ BF_HAS_FB,        0x000008
    .equ BF_FB_TYPE,       0x00000C
    .equ BF_N_OPEN,        0x000010
    .equ BF_BUMP,          0x000018
    .equ BF_FDS,           0x000080
    .equ BF_UFS,           0x000500
    .equ BF_ISO,           0x000580
    .equ BF_FB_UFS,        0x000600
    .equ BF_FB_ISO,        0x000680
    .equ BF_PATH_BUF,      0x000700
    .equ BF_INF_WS,        0x001000
    .equ BF_FS_WS,         0x010000
    .equ BF_ZCMP_TMP,      0x410000
    .equ BF_ZCMP_MAX,      0x3F0000
    .equ BF_ARENA,         0x800000
    .equ BF_ARENA_SZ,      0x1000000        ! 16 MB
    .equ BF_IH_BOOTFS,     0xE0000005

! ==================== Lazy BootFS Mount Initializer ====================

! bf_ensure_mounted(%o0=pool_pa)
! Reads SRAM DB_BOOTFS_* (+0x700..+0x720) and mounts primary boot_archive
! (RAM UFS, RAM ISO, or on-demand disk UFS inode dev_type=2) + optional fallback.
bf_ensure_mounted:
    save    %sp, -192, %sp
    lduwa   [%i0 + %g0] 0x14, %l0           ! BF_INITED
    brnz    %l0, bfem_done
    nop
    mov     1, %g1
    stwa    %g1, [%i0 + %g0] 0x14           ! mark initialized
    setx    BF_SRAM_PA, %g1, %l1
    mov     DB_BOOTFS_MODE, %g1
    lduwa   [%l1 + %g1] 0x14, %l2           ! mode (0=none, 1=UFS RAM, 2=ISO RAM, 3=UFS disk ino)
    brz     %l2, bfem_done
    nop
    mov     DB_BOOTFS_UNIT, %g1
    lduwa   [%l1 + %g1] 0x14, %l3           ! unit
    mov     DB_BOOTFS_PA, %g1
    ldxa    [%l1 + %g1] 0x14, %l4           ! rd_pa or root part_off
    mov     DB_BOOTFS_SIZE, %g1
    ldxa    [%l1 + %g1] 0x14, %l5           ! rd_sz or archive_ino
    set     BF_FS_WS, %l6
    add     %i0, %l6, %l6                   ! %l6 = fs_ws_pa

    ! 1. Mount optional fallback filesystem (fb_type: 1=UFS, 2=ISO)
    mov     DB_BOOTFS_FB_TYPE, %g1
    lduwa   [%l1 + %g1] 0x14, %l7           ! fb_type
    mov     DB_BOOTFS_FB_OFF, %g1
    ldxa    [%l1 + %g1] 0x14, %o5           ! fb_off
    cmp     %l7, 1
    bne     %xcc, bfem_chk_fb_iso
    nop
    set     BF_FB_UFS, %o0
    add     %i0, %o0, %o0
    call    ofw_pa_memset_zero
    mov     128, %o1
    set     BF_FB_UFS, %o0
    add     %i0, %o0, %o0
    mov     4, %g1
    stwa    %l3, [%o0 + %g1] 0x14           ! unit
    mov     8, %g1
    stxa    %o5, [%o0 + %g1] 0x14           ! part_off = fb_off
    call    ofw_ufs_mount
    mov     %l6, %o1
    brz     %o0, bfem_primary
    nop
    mov     1, %g1
    mov     BF_HAS_FB, %o1
    stwa    %g1, [%i0 + %o1] 0x14
    mov     BF_FB_TYPE, %o1
    stwa    %g1, [%i0 + %o1] 0x14           ! fb_type = 1 (UFS)
    ba,a    bfem_primary

bfem_chk_fb_iso:
    cmp     %l7, 2
    bne     %xcc, bfem_primary
    nop
    set     BF_FB_ISO, %o0
    add     %i0, %o0, %o0
    call    ofw_pa_memset_zero
    mov     96, %o1
    set     BF_FB_ISO, %o0
    add     %i0, %o0, %o0
    mov     4, %g1
    stwa    %l3, [%o0 + %g1] 0x14
    mov     8, %g1
    stxa    %o5, [%o0 + %g1] 0x14
    call    ofw_iso_mount
    mov     %l6, %o1
    brz     %o0, bfem_primary
    nop
    mov     1, %g1
    mov     BF_HAS_FB, %o1
    stwa    %g1, [%i0 + %o1] 0x14
    mov     2, %g1
    mov     BF_FB_TYPE, %o1
    stwa    %g1, [%i0 + %o1] 0x14           ! fb_type = 2 (ISO)

bfem_primary:
    ! 2. Mount primary boot_archive according to mode (1, 2, or 3)
    cmp     %l2, 1
    bne     %xcc, bfem_mode2
    nop
    set     BF_UFS, %o0
    add     %i0, %o0, %o0
    call    ofw_pa_memset_zero
    mov     128, %o1
    set     BF_UFS, %o0
    add     %i0, %o0, %o0
    mov     1, %g1
    stwa    %g1, [%o0 + %g0] 0x14           ! dev_type = 1 (RAM)
    mov     0x10, %g1
    stxa    %l4, [%o0 + %g1] 0x14           ! mem_pa = rd_pa
    mov     0x18, %g1
    stxa    %l5, [%o0 + %g1] 0x14           ! mem_size = rd_sz
    call    ofw_ufs_mount
    mov     %l6, %o1
    brz     %o0, bfem_done
    nop
    mov     1, %g1
    mov     BF_TYPE, %o1
    ba      bfem_done
    stwa    %g1, [%i0 + %o1] 0x14           ! BF_TYPE = 1 (UFS)

bfem_mode2:
    cmp     %l2, 2
    bne     %xcc, bfem_mode3
    nop
    set     BF_ISO, %o0
    add     %i0, %o0, %o0
    call    ofw_pa_memset_zero
    mov     96, %o1
    set     BF_ISO, %o0
    add     %i0, %o0, %o0
    mov     1, %g1
    stwa    %g1, [%o0 + %g0] 0x14           ! dev_type = 1 (RAM)
    mov     0x10, %g1
    stxa    %l4, [%o0 + %g1] 0x14           ! mem_pa
    mov     0x18, %g1
    stxa    %l5, [%o0 + %g1] 0x14           ! mem_size
    call    ofw_iso_mount
    mov     %l6, %o1
    brz     %o0, bfem_done
    nop
    mov     2, %g1
    mov     BF_TYPE, %o1
    ba      bfem_done
    stwa    %g1, [%i0 + %o1] 0x14           ! BF_TYPE = 2 (ISO)

bfem_mode3:
    ! On-demand UFS boot_archive inside BF_FB_UFS (dev_type = 2, ZERO 83 MB copy!)
    cmp     %l2, 3
    bne     %xcc, bfem_done
    nop
    mov     BF_HAS_FB, %g1
    lduwa   [%i0 + %g1] 0x14, %g1
    brz     %g1, bfem_done
    nop
    ! Look up archive_ino size from BF_FB_UFS
    set     BF_FB_UFS, %o0
    add     %i0, %o0, %o0
    mov     %l5, %o1                        ! archive_ino
    call    ofw_ufs_inode_info
    mov     %l6, %o2
    brz     %o0, bfem_done
    mov     %o2, %l7                        ! arch_sz
    ! Try mounting dev_type=2 as UFS first
    set     BF_UFS, %o0
    add     %i0, %o0, %o0
    call    ofw_pa_memset_zero
    mov     128, %o1
    set     BF_UFS, %o0
    add     %i0, %o0, %o0
    mov     2, %g1
    stwa    %g1, [%o0 + %g0] 0x14           ! dev_type = 2
    set     BF_FB_UFS, %g1
    add     %i0, %g1, %g1
    mov     0x20, %o1
    stxa    %g1, [%o0 + %o1] 0x14           ! parent_ufs_pa
    mov     0x28, %o1
    stwa    %l5, [%o0 + %o1] 0x14           ! parent_ino = archive_ino
    mov     0x30, %o1
    stxa    %l7, [%o0 + %o1] 0x14           ! parent_ino_sz
    call    ofw_ufs_mount
    mov     %l6, %o1
    brz     %o0, bfem_m3_iso
    nop
    mov     1, %g1
    mov     BF_TYPE, %o1
    ba      bfem_done
    stwa    %g1, [%i0 + %o1] 0x14

bfem_m3_iso:
    set     BF_ISO, %o0
    add     %i0, %o0, %o0
    call    ofw_pa_memset_zero
    mov     96, %o1
    set     BF_ISO, %o0
    add     %i0, %o0, %o0
    mov     2, %g1
    stwa    %g1, [%o0 + %g0] 0x14
    set     BF_FB_UFS, %g1
    add     %i0, %g1, %g1
    mov     0x20, %o1
    stxa    %g1, [%o0 + %o1] 0x14
    mov     0x28, %o1
    stwa    %l5, [%o0 + %o1] 0x14
    mov     0x30, %o1
    stxa    %l7, [%o0 + %o1] 0x14
    call    ofw_iso_mount
    mov     %l6, %o1
    brz     %o0, bfem_done
    nop
    mov     2, %g1
    mov     BF_TYPE, %o1
    stwa    %g1, [%i0 + %o1] 0x14

bfem_done:
    ret
    restore

! ==================== CIF call-method Handlers for OF_IH_BOOTFS ====================
! Entered directly via jmpl from cif_do_call_method with %o0 = args_va.
! All 6 methods return directly to guest with %o0 = 0 (ret; restore %g0, 0, %o0)
! and preserve %g2..%g7, %sp, %fp, %l*, %i*.

! ---- open-file(mname, ih=OF_IH_BOOTFS, plen=a[2], path_va=a[3]) ----
cif_cm_bf_open:
    save    %sp, -192, %sp
    ! Compute ret_va = args_va + 24 + nargs*8 -> %l7
    ldx     [%i0 + 8], %l1                  ! nargs
    sllx    %l1, 3, %l7
    add     %l7, 24, %l7
    add     %i0, %l7, %l7                   ! %l7 = ret_va
    ldx     [%i0 + 16], %l6                 ! %l6 = nrets
    cmp     %l6, 1
    bl      %xcc, bfo_ret
    nop
    stx     %g0, [%l7 + 0]                  ! catch = 0
    ! Verify a[1] == OF_IH_BOOTFS and pool_pa != 0
    ldx     [%i0 + 32], %g1                 ! a[1] = ih
    srl     %g1, 0, %g1
    set     BF_IH_BOOTFS, %o0
    srl     %o0, 0, %o0
    cmp     %g1, %o0
    bne     %xcc, bfo_fail
    nop
    setx    BF_SRAM_PA, %g1, %o0
    mov     BF_SRAM_POOL, %g1
    ldxa    [%o0 + %g1] 0x14, %l0           ! %l0 = pool_pa
    brz     %l0, bfo_fail
    nop
    call    bf_ensure_mounted
    mov     %l0, %o0

    ! Copy guest path (a[2]=plen, a[3]=path_va) into pool_pa + BF_PATH_BUF
    ldx     [%i0 + 40], %l1                 ! plen
    srl     %l1, 0, %l1
    cmp     %l1, 255
    bleu    %xcc, 1f
    nop
    mov     255, %l1
1:
    ldx     [%i0 + 48], %l2                 ! path_va
    set     BF_PATH_BUF, %l3
    add     %l0, %l3, %l3                   ! path_pa
    clr     %o0
2:
    cmp     %o0, %l1
    bgeu    %xcc, 3f
    nop
    ldub    [%l2 + %o0], %g1
    stba    %g1, [%l3 + %o0] 0x14
    ba      2b
    add     %o0, 1, %o0
3:
    stba    %g0, [%l3 + %l1] 0x14           ! NUL-terminate

    ! Find a free FD slot (0..31) first
    set     BF_FDS, %l4
    add     %l0, %l4, %l4
    clr     %l5                             ! slot = 0..31
4:
    sllx    %l5, 5, %g1
    lduwa   [%l4 + %g1] 0x14, %o0           ! used
    brz     %o0, 5f
    nop
    add     %l5, 1, %l5
    cmp     %l5, 32
    blu     %xcc, 4b
    nop
    ba,a    bfo_fail
5:
    ! %l5 = free slot (0..31). Compute arena destination & remaining capacity.
    mov     BF_BUMP, %g1
    ldxa    [%l0 + %g1] 0x14, %l1           ! cur_bump
    set     BF_ARENA_SZ, %g1
    cmp     %l1, %g1
    bgeu    %xcc, bfo_fail
    nop
    sub     %g1, %l1, %l2                   ! %l2 = arena_avail
    set     BF_ARENA, %g1
    add     %l0, %g1, %l4
    add     %l4, %l1, %l4                   ! %l4 = dst_pa
    set     BF_FS_WS, %i1
    add     %l0, %i1, %i1                   ! %i1 = fs_ws_pa

    ! Try primary boot_archive filesystem (BF_TYPE: 1=UFS, 2=ISO)
    mov     BF_TYPE, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    cmp     %o0, 1
    bne     %xcc, bfo_try_pri_iso
    nop
    set     BF_UFS, %o0
    add     %l0, %o0, %o0
    mov     %l3, %o1                        ! path_pa
    call    ofw_ufs_lookup
    mov     %i1, %o2
    brz     %o0, bfo_try_fb
    nop
    set     BF_UFS, %o0
    add     %l0, %o0, %o0
    mov     %l4, %o2                        ! dst_pa
    mov     %l2, %o3                        ! max_sz
    call    ofw_ufs_read_inode
    mov     %i1, %o4
    brnz    %o0, bfo_have_data
    mov     %o1, %i2                        ! %i2 = file_sz
    ba,a    bfo_try_fb

bfo_try_pri_iso:
    cmp     %o0, 2
    bne     %xcc, bfo_try_fb
    nop
    set     BF_ISO, %o0
    add     %l0, %o0, %o0
    mov     %l3, %o1
    call    ofw_iso_lookup
    mov     %i1, %o2
    brz     %o0, bfo_try_fb
    nop
    brnz    %o3, bfo_try_fb                 ! is_dir
    nop
    brz     %o2, bfo_try_fb
    nop
    cmp     %o2, %l2
    bgu     %xcc, bfo_try_fb
    nop
    mov     %o2, %i2                        ! file_sz
    set     BF_ISO, %o0
    add     %l0, %o0, %o0
    mov     %l4, %o3                        ! dst_pa
    call    ofw_dev_read
    mov     %i1, %o4
    brnz    %o0, bfo_have_data
    nop

bfo_try_fb:
    ! Fallback filesystem (BF_HAS_FB / BF_FB_TYPE: 1=UFS, 2=ISO)
    mov     BF_HAS_FB, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    brz     %o0, bfo_fail
    nop
    mov     BF_FB_TYPE, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    cmp     %o0, 1
    bne     %xcc, bfo_try_fb_iso
    nop
    set     BF_FB_UFS, %o0
    add     %l0, %o0, %o0
    mov     %l3, %o1
    call    ofw_ufs_lookup
    mov     %i1, %o2
    brz     %o0, bfo_fail
    nop
    set     BF_FB_UFS, %o0
    add     %l0, %o0, %o0
    mov     %l4, %o2
    mov     %l2, %o3
    call    ofw_ufs_read_inode
    mov     %i1, %o4
    brz     %o0, bfo_fail
    ba      bfo_have_data
    mov     %o1, %i2

bfo_try_fb_iso:
    cmp     %o0, 2
    bne     %xcc, bfo_fail
    nop
    set     BF_FB_ISO, %o0
    add     %l0, %o0, %o0
    mov     %l3, %o1
    call    ofw_iso_lookup
    mov     %i1, %o2
    brz     %o0, bfo_fail
    nop
    brnz    %o3, bfo_fail
    nop
    brz     %o2, bfo_fail
    nop
    cmp     %o2, %l2
    bgu     %xcc, bfo_fail
    nop
    mov     %o2, %i2
    set     BF_FB_ISO, %o0
    add     %l0, %o0, %o0
    mov     %l4, %o3
    call    ofw_dev_read
    mov     %i1, %o4
    brz     %o0, bfo_fail
    nop

bfo_have_data:
    ! Transparent Solaris 'Zcmp' v1 decompression (if magic == 0x000000005A636D70)
    cmp     %i2, 48
    blu     %xcc, bfo_commit
    nop
    call    ofw_be64_pa
    mov     %l4, %o0
    set     0x5A636D70, %g1
    cmp     %o0, %g1
    bne     %xcc, bfo_commit
    nop
    ! Copy compressed source into BF_ZCMP_TMP (if <= BF_ZCMP_MAX) and inflate into %l4
    set     BF_ZCMP_MAX, %g1
    cmp     %i2, %g1
    bgu     %xcc, bfo_commit
    nop
    set     BF_ZCMP_TMP, %i3
    add     %l0, %i3, %i3                   ! tmp_pa
    mov     %i3, %o0
    mov     %l4, %o1
    call    ofw_pa_memcpy
    mov     %i2, %o2
    mov     %i3, %o0                        ! src_pa = tmp_pa
    mov     %i2, %o1                        ! src_len
    mov     %l4, %o2                        ! dst_pa = arena slot
    mov     %l2, %o3                        ! dst_cap = arena_avail
    set     BF_INF_WS, %o4
    call    ofw_zcmp_decompress
    add     %l0, %o4, %o4
    brnz    %o0, 6f
    nop
    ! Inflation failed -> restore original raw bytes from tmp_pa
    mov     %l4, %o0
    mov     %i3, %o1
    call    ofw_pa_memcpy
    mov     %i2, %o2
    ba,a    bfo_commit
6:
    mov     %o1, %i2                        ! updated uncompressed file_sz

bfo_commit:
    ! Advance BF_BUMP by align16(file_sz) and record FD entry
    add     %i2, 15, %o0
    andn    %o0, 15, %o0
    add     %l1, %o0, %l1                   ! new_bump
    mov     BF_BUMP, %g1
    stxa    %l1, [%l0 + %g1] 0x14
    mov     BF_N_OPEN, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    add     %o0, 1, %o0
    stwa    %o0, [%l0 + %g1] 0x14
    set     BF_FDS, %o1
    add     %l0, %o1, %o1
    sllx    %l5, 5, %g1
    add     %o1, %g1, %o1                   ! &bf_fds[slot]
    mov     1, %g1
    stwa    %g1, [%o1 + %g0] 0x14           ! used = 1
    mov     8, %g1
    stxa    %l4, [%o1 + %g1] 0x14           ! data_pa
    mov     16, %g1
    stxa    %i2, [%o1 + %g1] 0x14           ! size
    mov     24, %g1
    stxa    %g0, [%o1 + %g1] 0x14           ! pos = 0
    ! Return ret[1] = -1 (true), ret[2] = fd (slot + 1)
    cmp     %l6, 2
    bl      %xcc, bfo_ret
    nop
    mov     -1, %g1
    stx     %g1, [%l7 + 8]
    cmp     %l6, 3
    bl      %xcc, bfo_ret
    nop
    add     %l5, 1, %g1
    stx     %g1, [%l7 + 16]
    ba,a    bfo_ret

bfo_fail:
    cmp     %l6, 2
    bl      %xcc, bfo_ret
    nop
    stx     %g0, [%l7 + 8]                  ! ok = 0
    cmp     %l6, 3
    bl      %xcc, bfo_ret
    nop
    stx     %g0, [%l7 + 16]                 ! fd = 0
bfo_ret:
    ret
    restore %g0, 0, %o0

! ---- close-file(mname, ih=OF_IH_BOOTFS, fd=a[2]) ----
cif_cm_bf_close:
    save    %sp, -192, %sp
    ldx     [%i0 + 8], %l1
    sllx    %l1, 3, %l7
    add     %l7, 24, %l7
    add     %i0, %l7, %l7
    ldx     [%i0 + 16], %l6
    cmp     %l6, 1
    bl      %xcc, 1f
    nop
    stx     %g0, [%l7 + 0]                  ! catch = 0
1:
    ldx     [%i0 + 32], %g1                 ! ih
    srl     %g1, 0, %g1
    set     BF_IH_BOOTFS, %o0
    srl     %o0, 0, %o0
    cmp     %g1, %o0
    bne     %xcc, 9f
    nop
    setx    BF_SRAM_PA, %g1, %o0
    mov     BF_SRAM_POOL, %g1
    ldxa    [%o0 + %g1] 0x14, %l0           ! pool_pa
    brz     %l0, 9f
    nop
    ldx     [%i0 + 40], %l1                 ! fd (1..32)
    sub     %l1, 1, %l1
    cmp     %l1, 32
    bgeu    %xcc, 9f
    nop
    set     BF_FDS, %l2
    add     %l0, %l2, %l2
    sllx    %l1, 5, %g1
    add     %l2, %g1, %l2
    lduwa   [%l2 + %g0] 0x14, %g1           ! used?
    brz     %g1, 9f
    nop
    stwa    %g0, [%l2 + %g0] 0x14           ! used = 0
    mov     8, %g1
    stxa    %g0, [%l2 + %g1] 0x14
    mov     16, %g1
    stxa    %g0, [%l2 + %g1] 0x14
    mov     24, %g1
    stxa    %g0, [%l2 + %g1] 0x14
    mov     BF_N_OPEN, %g1
    lduwa   [%l0 + %g1] 0x14, %o0
    brz     %o0, 9f
    sub     %o0, 1, %o0
    stwa    %o0, [%l0 + %g1] 0x14
    brnz    %o0, 9f
    nop
    ! All FDs closed -> reclaim full 16 MB arena immediately!
    mov     BF_BUMP, %g1
    stxa    %g0, [%l0 + %g1] 0x14
9:
    ret
    restore %g0, 0, %o0

! ---- size-file(mname, ih=OF_IH_BOOTFS, fd=a[2]) ----
cif_cm_bf_size:
    save    %sp, -192, %sp
    ldx     [%i0 + 8], %l1
    sllx    %l1, 3, %l7
    add     %l7, 24, %l7
    add     %i0, %l7, %l7
    ldx     [%i0 + 16], %l6
    cmp     %l6, 1
    bl      %xcc, 9f
    nop
    stx     %g0, [%l7 + 0]                  ! catch = 0
    mov     -1, %l3                         ! default size = -1
    ldx     [%i0 + 32], %g1
    srl     %g1, 0, %g1
    set     BF_IH_BOOTFS, %o0
    srl     %o0, 0, %o0
    cmp     %g1, %o0
    bne     %xcc, 2f
    nop
    setx    BF_SRAM_PA, %g1, %o0
    mov     BF_SRAM_POOL, %g1
    ldxa    [%o0 + %g1] 0x14, %l0
    brz     %l0, 2f
    nop
    ldx     [%i0 + 40], %l1
    sub     %l1, 1, %l1
    cmp     %l1, 32
    bgeu    %xcc, 2f
    nop
    set     BF_FDS, %l2
    add     %l0, %l2, %l2
    sllx    %l1, 5, %g1
    add     %l2, %g1, %l2
    lduwa   [%l2 + %g0] 0x14, %g1
    brz     %g1, 2f
    nop
    mov     16, %g1
    ldxa    [%l2 + %g1] 0x14, %l3           ! size
2:
    cmp     %l6, 2
    bl      %xcc, 9f
    nop
    stx     %l3, [%l7 + 8]
9:
    ret
    restore %g0, 0, %o0

! ---- cinfo-file(mname, ih=OF_IH_BOOTFS, fd=a[2]) ----
cif_cm_bf_cinfo:
    save    %sp, -192, %sp
    ldx     [%i0 + 8], %l1
    sllx    %l1, 3, %l7
    add     %l7, 24, %l7
    add     %i0, %l7, %l7
    ldx     [%i0 + 16], %l6
    cmp     %l6, 1
    bl      %xcc, 9f
    nop
    stx     %g0, [%l7 + 0]                  ! catch = 0
    clr     %l3                             ! default fsz = 0
    ldx     [%i0 + 32], %g1
    srl     %g1, 0, %g1
    set     BF_IH_BOOTFS, %o0
    srl     %o0, 0, %o0
    cmp     %g1, %o0
    bne     %xcc, 2f
    nop
    setx    BF_SRAM_PA, %g1, %o0
    mov     BF_SRAM_POOL, %g1
    ldxa    [%o0 + %g1] 0x14, %l0
    brz     %l0, 2f
    nop
    ldx     [%i0 + 40], %l1
    sub     %l1, 1, %l1
    cmp     %l1, 32
    bgeu    %xcc, 2f
    nop
    set     BF_FDS, %l2
    add     %l0, %l2, %l2
    sllx    %l1, 5, %g1
    add     %l2, %g1, %l2
    lduwa   [%l2 + %g0] 0x14, %g1
    brz     %g1, 2f
    nop
    mov     16, %g1
    ldxa    [%l2 + %g1] 0x14, %l3
2:
    cmp     %l6, 2
    bl      %xcc, 9f
    nop
    stx     %g0, [%l7 + 8]                  ! 0 (uncompressed to krtld)
    cmp     %l6, 3
    bl      %xcc, 9f
    nop
    stx     %l3, [%l7 + 16]                 ! fsz
    cmp     %l6, 4
    bl      %xcc, 9f
    nop
    set     8192, %g1
    stx     %g1, [%l7 + 24]                 ! block size = 8192
9:
    ret
    restore %g0, 0, %o0

! ---- seek-file(mname, ih=OF_IH_BOOTFS, fd=a[2], off_hi/off=a[3], [off_lo=a[4]]) ----
cif_cm_bf_seek:
    save    %sp, -192, %sp
    ldx     [%i0 + 8], %l5                  ! nargs
    sllx    %l5, 3, %l7
    add     %l7, 24, %l7
    add     %i0, %l7, %l7
    ldx     [%i0 + 16], %l6                 ! nrets
    cmp     %l6, 1
    bl      %xcc, 9f
    nop
    stx     %g0, [%l7 + 0]                  ! catch = 0
    ldx     [%i0 + 32], %g1
    srl     %g1, 0, %g1
    set     BF_IH_BOOTFS, %o0
    srl     %o0, 0, %o0
    cmp     %g1, %o0
    bne     %xcc, bfs_fail
    nop
    setx    BF_SRAM_PA, %g1, %o0
    mov     BF_SRAM_POOL, %g1
    ldxa    [%o0 + %g1] 0x14, %l0
    brz     %l0, bfs_fail
    nop
    ldx     [%i0 + 40], %l1                 ! fd
    sub     %l1, 1, %l1
    cmp     %l1, 32
    bgeu    %xcc, bfs_fail
    nop
    set     BF_FDS, %l2
    add     %l0, %l2, %l2
    sllx    %l1, 5, %g1
    add     %l2, %g1, %l2
    lduwa   [%l2 + %g0] 0x14, %g1
    brz     %g1, bfs_fail
    nop
    ! off = (nargs >= 5) ? ((a[3] << 32) | (a[4] & 0xFFFFFFFF)) : a[3]
    ldx     [%i0 + 48], %l3                 ! a[3]
    cmp     %l5, 5
    blu     %xcc, 1f
    nop
    sllx    %l3, 32, %l3
    ldx     [%i0 + 56], %o0                 ! a[4]
    srl     %o0, 0, %o0
    or      %l3, %o0, %l3
1:
    mov     16, %g1
    ldxa    [%l2 + %g1] 0x14, %l4           ! size
    cmp     %l3, %l4
    bgu     %xcc, bfs_fail
    nop
    mov     24, %g1
    stxa    %l3, [%l2 + %g1] 0x14           ! pos = off
    cmp     %l6, 2
    bl      %xcc, 9f
    nop
    mov     -1, %g1
    stx     %g1, [%l7 + 8]
    cmp     %l6, 3
    bl      %xcc, 9f
    nop
    ba      9f
    stx     %l3, [%l7 + 16]

bfs_fail:
    cmp     %l6, 2
    bl      %xcc, 9f
    nop
    stx     %g0, [%l7 + 8]
    cmp     %l6, 3
    bl      %xcc, 9f
    nop
    mov     -1, %g1
    stx     %g1, [%l7 + 16]
9:
    ret
    restore %g0, 0, %o0

! ---- read-file(mname, ih=OF_IH_BOOTFS, fd=a[2], len=a[3], dst_va=a[4]) ----
cif_cm_bf_read:
    save    %sp, -192, %sp
    ldx     [%i0 + 8], %l5
    sllx    %l5, 3, %l7
    add     %l7, 24, %l7
    add     %i0, %l7, %l7
    ldx     [%i0 + 16], %l6
    cmp     %l6, 1
    bl      %xcc, 9f
    nop
    stx     %g0, [%l7 + 0]                  ! catch = 0
    mov     -1, %l3                         ! default res = -1
    ldx     [%i0 + 32], %g1
    srl     %g1, 0, %g1
    set     BF_IH_BOOTFS, %o0
    srl     %o0, 0, %o0
    cmp     %g1, %o0
    bne     %xcc, bfr_ret
    nop
    setx    BF_SRAM_PA, %g1, %o0
    mov     BF_SRAM_POOL, %g1
    ldxa    [%o0 + %g1] 0x14, %l0
    brz     %l0, bfr_ret
    nop
    ldx     [%i0 + 40], %l1                 ! fd
    sub     %l1, 1, %l1
    cmp     %l1, 32
    bgeu    %xcc, bfr_ret
    nop
    set     BF_FDS, %l2
    add     %l0, %l2, %l2
    sllx    %l1, 5, %g1
    add     %l2, %g1, %l2
    lduwa   [%l2 + %g0] 0x14, %g1
    brz     %g1, bfr_ret
    nop
    mov     16, %g1
    ldxa    [%l2 + %g1] 0x14, %l4           ! size
    mov     24, %g1
    ldxa    [%l2 + %g1] 0x14, %l5           ! pos
    cmp     %l5, %l4
    bgeu    %xcc, bfr_zero
    nop
    sub     %l4, %l5, %o1                   ! avail = size - pos
    ldx     [%i0 + 48], %l3                 ! req len (u32)
    srl     %l3, 0, %l3
    cmp     %l3, %o1
    bleu    %xcc, 1f
    nop
    mov     %o1, %l3                        ! actual = min(len, avail)
1:
    mov     8, %g1
    ldxa    [%l2 + %g1] 0x14, %o0           ! data_pa
    add     %o0, %l5, %o0                   ! %o0 = src_pa = data_pa + pos
    ldx     [%i0 + 56], %o1                 ! %o1 = dst_va
    ! Copy %l3 bytes from physical %o0 (ASI 0x14) to guest virtual %o1
    clr     %o2
    or      %o0, %o1, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, 3f
    nop
    andn    %l3, 7, %o3
    brz     %o3, 3f
    nop
2:
    ldxa    [%o0 + %o2] 0x14, %g1
    stx     %g1, [%o1 + %o2]
    add     %o2, 8, %o2
    cmp     %o2, %o3
    blu     %xcc, 2b
    nop
3:
    cmp     %o2, %l3
    bgeu    %xcc, 4f
    nop
    lduba   [%o0 + %o2] 0x14, %g1
    stb     %g1, [%o1 + %o2]
    ba      3b
    add     %o2, 1, %o2
4:
    add     %l5, %l3, %l5
    mov     24, %g1
    stxa    %l5, [%l2 + %g1] 0x14           ! pos += actual
    ba,a    bfr_ret

bfr_zero:
    clr     %l3
bfr_ret:
    cmp     %l6, 2
    bl      %xcc, 9f
    nop
    stx     %l3, [%l7 + 8]
9:
    ret
    restore %g0, 0, %o0

    .align 4
