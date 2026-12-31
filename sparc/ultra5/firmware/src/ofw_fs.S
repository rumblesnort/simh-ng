! ofw_fs.S: Clean-room SPARC v9 Read-Only UFS1/UFS2 & ISO-9660/Rock Ridge
!           Filesystem Drivers
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [UFS]      BSD Fast File System / Solaris UFS1 (0x011954), UFS2 (0x19540119),
!              and NetBSD FFSv2ea (0x19012038) On-Disk Layout
!   [ECMA119]  ECMA-119 / ISO-9660 Volume and File Structure of CDROM
!   [RRIP]     IEEE P1282 Rock Ridge Interchange Protocol (Rev. 1.12) & SUSP
!
! Calling convention:
!   Standard SPARC v9 register-window functions (save/restore) that NEVER touch
!   %g2..%g7 (safe during both cold boot and live Solaris krtld CIF calls).
!   All filesystem structs, buffers, and workspace addresses are physical
!   addresses accessed via ASI_PHYS_USE_EC (0x14).
!
! Struct layouts (all fields big-endian in guest physical RAM):
!   BOOT_DEV (64 bytes):
!     +0x00 dev_type      (u32: 0=block unit, 1=RAM buffer, 2=UFS-inode backed)
!     +0x04 unit          (u32: 0=HDD, 2=CD-ROM)
!     +0x08 part_off      (u64: byte offset on block unit)
!     +0x10 mem_pa        (u64: base PA for dev_type==1)
!     +0x18 mem_size      (u64: size in bytes for dev_type==1)
!     +0x20 parent_ufs_pa (u64: parent UFS_FS PA for dev_type==2)
!     +0x28 parent_ino    (u32: archive inode number for dev_type==2)
!     +0x2C pad           (u32)
!     +0x30 parent_ino_sz (u64: archive byte size for dev_type==2)
!
!   UFS_FS (128 bytes):
!     +0x00..+0x3F  BOOT_DEV
!     +0x40 bsize   (u32)
!     +0x44 fsize   (u32)
!     +0x48 iblkno  (u32)
!     +0x4C cgoff   (u32)
!     +0x50 cgmask  (u32)
!     +0x54 ipg     (u32)
!     +0x58 fpg     (u32)
!     +0x5C is_ufs2 (u32: 0=UFS1, 1=UFS2/FFSv2ea)
!
!   ISO_FS (96 bytes):
!     +0x00..+0x3F  BOOT_DEV
!     +0x40 blk_size (u32)
!     +0x44 root_lba (u32)
!     +0x48 root_len (u32)
!
! Workspace layout relative to ws_pa (4 MB total):
!   +0x010000  FS_WS_IND1     (64 KB: UFS indirect level 1 block)
!   +0x020000  FS_WS_IND2     (64 KB: UFS indirect level 2 block)
!   +0x030000  FS_WS_IND3     (64 KB: UFS indirect level 3 block)
!   +0x040000  FS_WS_TMP      (4 KB: superblock / PVD / inode scratch)
!   +0x041000  FS_WS_NORM     (512 B: normalized path)
!   +0x041200  FS_WS_CURDIR   (512 B: current directory path)
!   +0x041400  FS_WS_NEXTPATH (1024 B: symlink-expanded next path)
!   +0x041800  FS_WS_PTMP     (512 B: normalize scratch copy)
!   +0x041A00  FS_WS_PPTRS    (256 B: 32 x u64 component pointers)
!   +0x041B00  FS_WS_SLTARG   (256 B: symlink target)
!   +0x041C00  FS_WS_RRNAME   (256 B: Rock Ridge NM buffer)
!   +0x041D00  FS_WS_RAWNAME  (256 B: ISO raw filename buffer)
!   +0x041E00  FS_WS_SLBUF    (256 B: Rock Ridge SL buffer)
!   +0x041F00  FS_WS_INORAW   (256 B: UFS raw dinode buffer)
!   +0x042000  FS_WS_CEBASE   (16 KB: 4 x 4 KB SUSP CE continuation buffers)
!   +0x080000  FS_WS_DIRBUF   (2 MB: directory extent buffer)
!   +0x300000  FS_WS_PARENT   (512 KB: non-overlapping workspace for dev_type==2)

    .equ FS_WS_IND1,     0x010000
    .equ FS_WS_IND2,     0x020000
    .equ FS_WS_IND3,     0x030000
    .equ FS_WS_TMP,      0x040000
    .equ FS_WS_NORM,     0x041000
    .equ FS_WS_CURDIR,   0x041200
    .equ FS_WS_NEXTPATH, 0x041400
    .equ FS_WS_PTMP,     0x041800
    .equ FS_WS_PPTRS,    0x041A00
    .equ FS_WS_SLTARG,   0x041B00
    .equ FS_WS_RRNAME,   0x041C00
    .equ FS_WS_RAWNAME,  0x041D00
    .equ FS_WS_SLBUF,    0x041E00
    .equ FS_WS_INORAW,   0x041F00
    .equ FS_WS_CEBASE,   0x042000
    .equ FS_WS_DIRBUF,   0x080000
    .equ FS_WS_DIRMAX,   0x200000
    .equ FS_WS_PARENT,   0x300000

! ==================== Leaf Physical-Memory Utility Helpers ====================

! ofw_pa_memcpy(%o0=dst_pa, %o1=src_pa, %o2=len)
ofw_pa_memcpy:
    brz     %o2, 3f
    nop
    or      %o0, %o1, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, 2f
    clr     %o3
    andn    %o2, 7, %o4
    brz     %o4, 2f
    nop
1:
    ldxa    [%o1 + %o3] 0x14, %g1
    stxa    %g1, [%o0 + %o3] 0x14
    add     %o3, 8, %o3
    cmp     %o3, %o4
    blu     %xcc, 1b
    nop
2:
    cmp     %o3, %o2
    bgeu    %xcc, 3f
    nop
    lduba   [%o1 + %o3] 0x14, %g1
    stba    %g1, [%o0 + %o3] 0x14
    ba      2b
    add     %o3, 1, %o3
3:
    retl
    nop

! ofw_pa_memset_zero(%o0=dst_pa, %o1=len)
ofw_pa_memset_zero:
    brz     %o1, 3f
    clr     %o2
    andcc   %o0, 7, %g0
    bne     %xcc, 2f
    nop
    andn    %o1, 7, %o3
    brz     %o3, 2f
    nop
1:
    stxa    %g0, [%o0 + %o2] 0x14
    add     %o2, 8, %o2
    cmp     %o2, %o3
    blu     %xcc, 1b
    nop
2:
    cmp     %o2, %o1
    bgeu    %xcc, 3f
    nop
    stba    %g0, [%o0 + %o2] 0x14
    ba      2b
    add     %o2, 1, %o2
3:
    retl
    nop

! ofw_pa_strlen(%o0=pa) -> %o0=len
ofw_pa_strlen:
    clr     %o1
1:
    lduba   [%o0 + %o1] 0x14, %g1
    brz     %g1, 2f
    nop
    ba      1b
    add     %o1, 1, %o1
2:
    retl
    mov     %o1, %o0

! ofw_pa_strcmp(%o0=pa1, %o1=pa2) -> %o0=0 if equal, 1 if different
ofw_pa_strcmp:
1:
    lduba   [%o0 + %g0] 0x14, %o2
    lduba   [%o1 + %g0] 0x14, %o3
    cmp     %o2, %o3
    bne     %xcc, 2f
    nop
    brz     %o2, 3f
    nop
    add     %o0, 1, %o0
    ba      1b
    add     %o1, 1, %o1
2:
    retl
    mov     1, %o0
3:
    retl
    clr     %o0

! ofw_pa_memcmp_cstr(%o0=buf_pa, %o1=buf_len, %o2=cstr_pa) -> %o0=1 if equal else 0
ofw_pa_memcmp_cstr:
    clr     %o3
1:
    cmp     %o3, %o1
    bgeu    %xcc, 2f
    nop
    lduba   [%o0 + %o3] 0x14, %o4
    lduba   [%o2 + %o3] 0x14, %o5
    cmp     %o4, %o5
    bne     %xcc, 3f
    nop
    brz     %o5, 3f
    nop
    ba      1b
    add     %o3, 1, %o3
2:
    lduba   [%o2 + %o3] 0x14, %o5
    brnz    %o5, 3f
    nop
    retl
    mov     1, %o0
3:
    retl
    clr     %o0

! Unaligned-safe endian loaders from physical memory (ASI 0x14)
ofw_le16_pa:
    lduba   [%o0 + %g0] 0x14, %o1
    mov     1, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 8, %o2
    retl
    or      %o1, %o2, %o0

ofw_le32_pa:
    lduba   [%o0 + %g0] 0x14, %o1
    mov     1, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 8, %o2
    or      %o1, %o2, %o1
    mov     2, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 16, %o2
    or      %o1, %o2, %o1
    mov     3, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 24, %o2
    retl
    or      %o1, %o2, %o0

ofw_be16_pa:
    lduba   [%o0 + %g0] 0x14, %o1
    sllx    %o1, 8, %o1
    mov     1, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    retl
    or      %o1, %o2, %o0

ofw_be32_pa:
    lduba   [%o0 + %g0] 0x14, %o1
    sllx    %o1, 24, %o1
    mov     1, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 16, %o2
    or      %o1, %o2, %o1
    mov     2, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 8, %o2
    or      %o1, %o2, %o1
    mov     3, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    retl
    or      %o1, %o2, %o0

ofw_be64_pa:
    lduba   [%o0 + %g0] 0x14, %o1
    sllx    %o1, 56, %o1
    mov     1, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 48, %o2
    or      %o1, %o2, %o1
    mov     2, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 40, %o2
    or      %o1, %o2, %o1
    mov     3, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 32, %o2
    or      %o1, %o2, %o1
    mov     4, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 24, %o2
    or      %o1, %o2, %o1
    mov     5, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 16, %o2
    or      %o1, %o2, %o1
    mov     6, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    sllx    %o2, 8, %o2
    or      %o1, %o2, %o1
    mov     7, %g1
    lduba   [%o0 + %g1] 0x14, %o2
    retl
    or      %o1, %o2, %o0

! ofw_pa_append_seg(%o0=dir_pa, %o1=dir_max, %o2=seg_pa)
! Appends "/seg" (or "seg" if dir == "/") to NUL-terminated dir_pa.
ofw_pa_append_seg:
    save    %sp, -192, %sp
    mov     %i0, %o0
    call    ofw_pa_strlen
    nop
    mov     %o0, %l0                        ! cl
    mov     %i2, %o0
    call    ofw_pa_strlen
    nop
    mov     %o0, %l1                        ! sl
    ! slash = (cl == 1 && dir[0] == '/') ? 0 : 1
    mov     1, %l2
    cmp     %l0, 1
    bne     %xcc, 1f
    nop
    lduba   [%i0 + %g0] 0x14, %g1
    cmp     %g1, 0x2F
    bne     %xcc, 1f
    nop
    clr     %l2
1:
    add     %l0, %l2, %l3
    add     %l3, %l1, %l3
    cmp     %l3, %i1
    bgeu    %xcc, 3f
    nop
    brz     %l2, 2f
    nop
    mov     0x2F, %g1
    stba    %g1, [%i0 + %l0] 0x14
    add     %l0, 1, %l0
2:
    add     %i0, %l0, %o0
    mov     %i2, %o1
    call    ofw_pa_memcpy
    add     %l1, 1, %o2                     ! copy incl. NUL
3:
    ret
    restore

! ofw_boot_normalize_path(%o0=in_pa, %o1=out_pa, %o2=ws_pa)
! Resolves '.', '..', and duplicate '/' into canonical out_pa (max 512 B).
ofw_boot_normalize_path:
    save    %sp, -192, %sp
    ! Copy in_pa (up to 511 B) into ws_pa + FS_WS_PTMP
    set     FS_WS_PTMP, %l0
    add     %i2, %l0, %l0                   ! %l0 = ptmp_pa
    clr     %l1
1:
    lduba   [%i0 + %l1] 0x14, %g1
    stba    %g1, [%l0 + %l1] 0x14
    brz     %g1, 2f
    nop
    add     %l1, 1, %l1
    cmp     %l1, 511
    blu     %xcc, 1b
    nop
    stba    %g0, [%l0 + %l1] 0x14
2:
    set     FS_WS_PPTRS, %l2
    add     %i2, %l2, %l2                   ! %l2 = parts_ptrs[32] (u64 each)
    clr     %l3                             ! nparts = 0
    mov     %l0, %l4                        ! p = ptmp_pa
3:
    ! Skip '/'
    lduba   [%l4 + %g0] 0x14, %g1
    cmp     %g1, 0x2F
    bne     %xcc, 4f
    nop
    ba      3b
    add     %l4, 1, %l4
4:
    brz     %g1, 8f                         ! end of string
    nop
    mov     %l4, %l5                        ! tok = p
5:
    lduba   [%l4 + %g0] 0x14, %g1
    brz     %g1, 6f
    nop
    cmp     %g1, 0x2F
    be      %xcc, 6f
    nop
    ba      5b
    add     %l4, 1, %l4
6:
    cmp     %g1, 0x2F
    bne     %xcc, 7f
    nop
    stba    %g0, [%l4 + %g0] 0x14
    add     %l4, 1, %l4
7:
    ! Check "." or ".."
    lduba   [%l5 + %g0] 0x14, %g1
    cmp     %g1, 0x2E                       ! '.'
    bne     %xcc, 10f
    nop
    mov     1, %g1
    lduba   [%l5 + %g1] 0x14, %o0
    brz     %o0, 3b                         ! "." -> skip
    nop
    cmp     %o0, 0x2E                       ! ".."
    bne     %xcc, 10f
    nop
    mov     2, %g1
    lduba   [%l5 + %g1] 0x14, %o0
    brnz    %o0, 10f
    nop
    brz     %l3, 3b                         ! ".." at root -> ignore
    nop
    ba      3b
    sub     %l3, 1, %l3
10:
    cmp     %l3, 32
    bgeu    %xcc, 3b
    nop
    sllx    %l3, 3, %g1
    stxa    %l5, [%l2 + %g1] 0x14           ! parts[nparts++] = tok
    ba      3b
    add     %l3, 1, %l3
8:
    ! Emit "/" + each part into %i1 (out_pa)
    mov     0x2F, %g1
    stba    %g1, [%i1 + %g0] 0x14
    mov     1, %g1
    stba    %g0, [%i1 + %g1] 0x14
    clr     %l4
9:
    cmp     %l4, %l3
    bgeu    %xcc, 11f
    nop
    sllx    %l4, 3, %g1
    ldxa    [%l2 + %g1] 0x14, %o2           ! parts[i]
    mov     %i1, %o0
    call    ofw_pa_append_seg
    mov     512, %o1
    ba      9b
    add     %l4, 1, %l4
11:
    ret
    restore

! ==================== Unified BOOT_DEV Reader ====================
! ofw_dev_read(%o0=dev_pa, %o1=off, %o2=len, %o3=dst_pa, %o4=ws_pa) -> %o0=1/0
ofw_dev_read:
    save    %sp, -192, %sp
    brz     %i2, devr_ok
    nop
    lduwa   [%i0 + %g0] 0x14, %l0           ! dev_type
    brz     %l0, devr_blk
    nop
    cmp     %l0, 1
    be      %xcc, devr_mem
    nop
    cmp     %l0, 2
    be      %xcc, devr_ufs_ino
    nop
    ba,a    devr_fail

devr_blk:
    mov     4, %g1
    lduwa   [%i0 + %g1] 0x14, %o1           ! unit
    mov     8, %g1
    ldxa    [%i0 + %g1] 0x14, %l1           ! part_off
    add     %l1, %i1, %o2                   ! abs_off = part_off + off
    mov     %i2, %o3                        ! len
    mov     %i3, %o4                        ! dst_pa
    call    ofw_blk_read_bytes
    mov     1, %o5                          ! dst_is_pa = 1
    ret
    restore %g0, %o1, %o0

devr_mem:
    mov     0x18, %g1
    ldxa    [%i0 + %g1] 0x14, %l1           ! mem_size
    cmp     %i1, %l1
    bgu     %xcc, devr_fail
    nop
    sub     %l1, %i1, %l2
    cmp     %i2, %l2
    bgu     %xcc, devr_fail
    nop
    mov     0x10, %g1
    ldxa    [%i0 + %g1] 0x14, %l1           ! mem_pa
    mov     %i3, %o0                        ! dst_pa
    add     %l1, %i1, %o1                   ! src_pa
    call    ofw_pa_memcpy
    mov     %i2, %o2                        ! len
    ba,a    devr_ok

devr_ufs_ino:
    ! On-demand read from parent UFS inode (e.g. Solaris 10 disk boot_archive)
    ! Uses disjoint parent workspace (ws_pa + FS_WS_PARENT) to avoid re-entrancy!
    mov     0x20, %g1
    ldxa    [%i0 + %g1] 0x14, %o0           ! parent_ufs_pa
    mov     0x28, %g1
    lduwa   [%i0 + %g1] 0x14, %o1           ! parent_ino
    mov     %i1, %o2                        ! file_off
    mov     %i2, %o3                        ! len
    mov     %i3, %o4                        ! dst_pa
    set     FS_WS_PARENT, %g1
    call    ofw_ufs_read_inode_range
    add     %i4, %g1, %o5                   ! parent_ws_pa
    ret
    restore %g0, %o0, %o0

devr_ok:
    ret
    restore %g0, 1, %o0
devr_fail:
    ret
    restore %g0, 0, %o0

! ==================== Clean-Room UFS1 / UFS2 / FFSv2ea Reader [UFS] ====================

! ofw_ufs_mount(%o0=fs_pa [BOOT_DEV pre-filled], %o1=ws_pa) -> %o0=1/0
ofw_ufs_mount:
    save    %sp, -192, %sp
    set     FS_WS_TMP, %l0
    add     %i1, %l0, %l0                   ! %l0 = sb_pa (1536 B)
    clr     %l1                             ! k = 0..2
1:
    cmp     %l1, 0
    bne     %xcc, 21f
    nop
    set     8192, %o1
    ba,a    2f
21:
    cmp     %l1, 1
    bne     %xcc, 22f
    nop
    set     65536, %o1
    ba,a    2f
22:
    set     262144, %o1
2:
    mov     %i0, %o0                        ! dev_pa
    mov     1536, %o2
    mov     %l0, %o3                        ! dst_pa = sb_pa
    call    ofw_dev_read
    mov     %i1, %o4                        ! ws_pa
    brz     %o0, 4f
    nop
    ! Check magic at sb + 1372: UFS1 (0x011954), UFS2 (0x19540119), FFSv2ea (0x19012038)
    add     %l0, 1372, %o0
    call    ofw_be32_pa
    nop
    set     0x00011954, %g1
    cmp     %o0, %g1
    be      %xcc, 3f
    clr     %l2                             ! is_ufs2 = 0
    set     0x19540119, %g1
    cmp     %o0, %g1
    be      %xcc, 3f
    mov     1, %l2                          ! is_ufs2 = 1
    set     0x19012038, %g1
    cmp     %o0, %g1
    bne     %xcc, 4f
    mov     1, %l2
3:
    ! Extract UFS superblock geometry into fs_pa + 0x40..0x5F
    add     %l0, 48, %o0
    call    ofw_be32_pa                     ! bsize
    nop
    mov     %o0, %l3
    add     %l0, 52, %o0
    call    ofw_be32_pa                     ! fsize
    nop
    mov     %o0, %l4
    add     %l0, 184, %o0
    call    ofw_be32_pa                     ! ipg
    nop
    mov     %o0, %l5
    set     4096, %g1
    cmp     %l3, %g1
    blu     %xcc, 4f
    nop
    cmp     %l4, 512
    blu     %xcc, 4f
    nop
    brz     %l5, 4f
    nop
    mov     0x40, %g1
    stwa    %l3, [%i0 + %g1] 0x14           ! bsize
    mov     0x44, %g1
    stwa    %l4, [%i0 + %g1] 0x14           ! fsize
    mov     0x54, %g1
    stwa    %l5, [%i0 + %g1] 0x14           ! ipg
    mov     0x5C, %g1
    stwa    %l2, [%i0 + %g1] 0x14           ! is_ufs2
    add     %l0, 16, %o0
    call    ofw_be32_pa
    nop
    mov     0x48, %g1
    stwa    %o0, [%i0 + %g1] 0x14           ! iblkno
    add     %l0, 24, %o0
    call    ofw_be32_pa
    nop
    mov     0x4C, %g1
    stwa    %o0, [%i0 + %g1] 0x14           ! cgoffset
    add     %l0, 28, %o0
    call    ofw_be32_pa
    nop
    mov     0x50, %g1
    stwa    %o0, [%i0 + %g1] 0x14           ! cgmask
    add     %l0, 188, %o0
    call    ofw_be32_pa
    nop
    mov     0x58, %g1
    stwa    %o0, [%i0 + %g1] 0x14           ! fpg
    ret
    restore %g0, 1, %o0
4:
    add     %l1, 1, %l1
    cmp     %l1, 3
    blu     %xcc, 1b
    nop
    ret
    restore %g0, 0, %o0

! ufs_load_dinode(%o0=fs_pa, %o1=ino, %o2=ws_pa) -> %o0=1/0, %o1=raw_pa
! Loads raw 128-byte (UFS1) or 256-byte (UFS2) dinode into ws_pa + FS_WS_INORAW.
ufs_load_dinode:
    save    %sp, -192, %sp
    mov     0x54, %g1
    lduwa   [%i0 + %g1] 0x14, %l0           ! ipg
    udivx   %i1, %l0, %l1                   ! cg = ino / ipg
    mulx    %l1, %l0, %l2
    sub     %i1, %l2, %l2                   ! idx = ino % ipg
    mov     0x58, %g1
    lduwa   [%i0 + %g1] 0x14, %l3           ! fpg
    mulx    %l3, %l1, %l3                   ! fpg * cg
    mov     0x50, %g1
    lduwa   [%i0 + %g1] 0x14, %l4           ! cgmask
    andn    %l1, %l4, %l4                   ! cg & ~cgmask
    mov     0x4C, %g1
    lduwa   [%i0 + %g1] 0x14, %l5           ! cgoffset
    mulx    %l5, %l4, %l4
    add     %l3, %l4, %l3                   ! cgstart
    mov     0x48, %g1
    lduwa   [%i0 + %g1] 0x14, %l4           ! iblkno
    add     %l3, %l4, %l3                   ! cgstart + iblkno
    mov     0x44, %g1
    lduwa   [%i0 + %g1] 0x14, %l4           ! fsize
    mulx    %l3, %l4, %l3                   ! (cgstart + iblkno) * fsize
    mov     0x5C, %g1
    lduwa   [%i0 + %g1] 0x14, %l5           ! is_ufs2
    brnz    %l5, 1f
    mov     256, %l4
    mov     128, %l4
1:
    mulx    %l2, %l4, %l2                   ! idx * ino_sz
    add     %l3, %l2, %o1                   ! ioff
    set     FS_WS_INORAW, %l6
    add     %i2, %l6, %l6                   ! raw_pa
    mov     %i0, %o0                        ! dev_pa
    mov     %l4, %o2                        ! ino_sz
    mov     %l6, %o3                        ! dst_pa
    call    ofw_dev_read
    mov     %i2, %o4                        ! ws_pa
    mov     %l6, %i1                        ! return raw_pa in %o1
    ret
    restore %g0, %o0, %o0

! ofw_ufs_inode_info(%o0=fs_pa, %o1=ino, %o2=ws_pa) -> %o0=1/0, %o1=mode, %o2=size
ofw_ufs_inode_info:
    save    %sp, -192, %sp
    mov     %i0, %o0
    mov     %i1, %o1
    call    ufs_load_dinode
    mov     %i2, %o2
    brz     %o0, 2f
    mov     %o1, %l0                        ! raw_pa
    mov     %l0, %o0
    call    ofw_be16_pa
    nop
    mov     %o0, %i1                        ! mode
    mov     0x5C, %g1
    lduwa   [%i0 + %g1] 0x14, %l1           ! is_ufs2
    brnz    %l1, 1f
    mov     16, %g1
    mov     8, %g1
1:
    call    ofw_be64_pa
    add     %l0, %g1, %o0
    mov     %o0, %i2                        ! size
    ret
    restore %g0, 1, %o0
2:
    clr     %i1
    clr     %i2
    ret
    restore %g0, 0, %o0

! ufs_resolve_lbn(%o0=fs_pa, %o1=raw_pa, %o2=lbn, %o3=ws_pa) -> %o0=disk_blk (0=hole)
! Resolves logical block number lbn (0..N) via direct + 1/2/3 indirect blocks.
ufs_resolve_lbn:
    save    %sp, -192, %sp
    mov     0x5C, %g1
    lduwa   [%i0 + %g1] 0x14, %l0           ! is_ufs2
    mov     0x40, %g1
    lduwa   [%i0 + %g1] 0x14, %l1           ! bsize
    mov     0x44, %g1
    lduwa   [%i0 + %g1] 0x14, %l2           ! fsize
    brnz    %l0, 1f
    mov     3, %l3                          ! ptr_shift = 3 (8 B) for UFS2
    mov     2, %l3                          ! ptr_shift = 2 (4 B) for UFS1
1:
    srlx    %l1, %l3, %l4                   ! nptrs = bsize / ptr_sz
    ! Direct blocks 0..11
    cmp     %i2, 12
    bgeu    %xcc, ur_ind1
    nop
    brnz    %l0, 2f
    nop
    sllx    %i2, 2, %g1
    add     %i1, 40, %o0
    call    ofw_be32_pa
    add     %o0, %g1, %o0
    ret
    restore %g0, %o0, %o0
2:
    sllx    %i2, 3, %g1
    add     %i1, 112, %o0
    call    ofw_be64_pa
    add     %o0, %g1, %o0
    ret
    restore %g0, %o0, %o0

ur_ind1:
    sub     %i2, 12, %l5                    ! idx1 = lbn - 12
    cmp     %l5, %l4
    bgeu    %xcc, ur_ind2
    nop
    ! Single indirect block (iblk[0])
    brnz    %l0, 3f
    nop
    call    ofw_be32_pa
    add     %i1, 88, %o0
    ba,a    4f
3:
    call    ofw_be64_pa
    add     %i1, 208, %o0
4:
    brz     %o0, ur_hole
    nop
    set     FS_WS_IND1, %l6
    add     %i3, %l6, %l6                   ! ind1_pa
    mulx    %o0, %l2, %o1                   ! blk * fsize
    mov     %i0, %o0
    mov     %l1, %o2                        ! bsize
    mov     %l6, %o3
    call    ofw_dev_read
    mov     %i3, %o4
    brz     %o0, ur_hole
    nop
    sllx    %l5, %l3, %g1
    add     %l6, %g1, %o0
    brnz    %l0, 5f
    nop
    call    ofw_be32_pa
    nop
    ret
    restore %g0, %o0, %o0
5:
    call    ofw_be64_pa
    nop
    ret
    restore %g0, %o0, %o0

ur_ind2:
    sub     %l5, %l4, %l5                   ! rem = lbn - 12 - nptrs
    mulx    %l4, %l4, %l6                   ! nptrs^2
    cmp     %l5, %l6
    bgeu    %xcc, ur_ind3
    nop
    ! Double indirect block (iblk[1])
    brnz    %l0, 6f
    nop
    call    ofw_be32_pa
    add     %i1, 92, %o0
    ba,a    7f
6:
    call    ofw_be64_pa
    add     %i1, 216, %o0
7:
    brz     %o0, ur_hole
    nop
    set     FS_WS_IND2, %l6
    add     %i3, %l6, %l6
    mulx    %o0, %l2, %o1
    mov     %i0, %o0
    mov     %l1, %o2
    mov     %l6, %o3
    call    ofw_dev_read
    mov     %i3, %o4
    brz     %o0, ur_hole
    nop
    udivx   %l5, %l4, %l7                   ! i2 = rem / nptrs
    mulx    %l7, %l4, %g1
    sub     %l5, %g1, %l5                   ! i1 = rem % nptrs
    sllx    %l7, %l3, %g1
    add     %l6, %g1, %o0
    brnz    %l0, 8f
    nop
    call    ofw_be32_pa
    nop
    ba,a    9f
8:
    call    ofw_be64_pa
    nop
9:
    brz     %o0, ur_hole
    nop
    set     FS_WS_IND1, %l6
    add     %i3, %l6, %l6
    mulx    %o0, %l2, %o1
    mov     %i0, %o0
    mov     %l1, %o2
    mov     %l6, %o3
    call    ofw_dev_read
    mov     %i3, %o4
    brz     %o0, ur_hole
    nop
    sllx    %l5, %l3, %g1
    add     %l6, %g1, %o0
    brnz    %l0, 10f
    nop
    call    ofw_be32_pa
    nop
    ret
    restore %g0, %o0, %o0
10:
    call    ofw_be64_pa
    nop
    ret
    restore %g0, %o0, %o0

ur_ind3:
    sub     %l5, %l6, %l5                   ! rem = lbn - 12 - nptrs - nptrs^2
    ! Triple indirect block (iblk[2])
    brnz    %l0, 11f
    nop
    call    ofw_be32_pa
    add     %i1, 96, %o0
    ba,a    12f
11:
    call    ofw_be64_pa
    add     %i1, 224, %o0
12:
    brz     %o0, ur_hole
    nop
    set     FS_WS_IND3, %l7
    add     %i3, %l7, %l7
    mulx    %o0, %l2, %o1
    mov     %i0, %o0
    mov     %l1, %o2
    mov     %l7, %o3
    call    ofw_dev_read
    mov     %i3, %o4
    brz     %o0, ur_hole
    nop
    udivx   %l5, %l6, %o1                   ! i3 = rem / nptrs^2
    mulx    %o1, %l6, %g1
    sub     %l5, %g1, %l5                   ! rem %= nptrs^2
    sllx    %o1, %l3, %g1
    add     %l7, %g1, %o0
    brnz    %l0, 13f
    nop
    call    ofw_be32_pa
    nop
    ba,a    14f
13:
    call    ofw_be64_pa
    nop
14:
    brz     %o0, ur_hole
    nop
    set     FS_WS_IND2, %l6
    add     %i3, %l6, %l6
    mulx    %o0, %l2, %o1
    mov     %i0, %o0
    mov     %l1, %o2
    mov     %l6, %o3
    call    ofw_dev_read
    mov     %i3, %o4
    brz     %o0, ur_hole
    nop
    udivx   %l5, %l4, %l7
    mulx    %l7, %l4, %g1
    sub     %l5, %g1, %l5
    sllx    %l7, %l3, %g1
    add     %l6, %g1, %o0
    brnz    %l0, 15f
    nop
    call    ofw_be32_pa
    nop
    ba,a    16f
15:
    call    ofw_be64_pa
    nop
16:
    brz     %o0, ur_hole
    nop
    set     FS_WS_IND1, %l6
    add     %i3, %l6, %l6
    mulx    %o0, %l2, %o1
    mov     %i0, %o0
    mov     %l1, %o2
    mov     %l6, %o3
    call    ofw_dev_read
    mov     %i3, %o4
    brz     %o0, ur_hole
    nop
    sllx    %l5, %l3, %g1
    add     %l6, %g1, %o0
    brnz    %l0, 17f
    nop
    call    ofw_be32_pa
    nop
    ret
    restore %g0, %o0, %o0
17:
    call    ofw_be64_pa
    nop
    ret
    restore %g0, %o0, %o0

ur_hole:
    ret
    restore %g0, 0, %o0

! ofw_ufs_read_inode_range(%o0=fs_pa, %o1=ino, %o2=file_off, %o3=len,
!                          %o4=dst_pa, %o5=ws_pa) -> %o0=1/0
! Reads [file_off, file_off+len) from UFS inode into dst_pa (handles fast symlinks,
! sparse holes, direct, and single/double/triple indirect blocks).
ofw_ufs_read_inode_range:
    save    %sp, -192, %sp
    brz     %i3, urir_ok
    nop
    mov     %i0, %o0
    mov     %i1, %o1
    call    ufs_load_dinode
    mov     %i5, %o2
    brz     %o0, urir_fail
    mov     %o1, %l0                        ! %l0 = raw_pa
    ! Check fast inline symlink
    mov     %l0, %o0
    call    ofw_be16_pa
    nop
    set     0xF000, %g1
    and     %o0, %g1, %o0
    set     0xA000, %g1                     ! S_IFLNK (0120000)
    cmp     %o0, %g1
    bne     %xcc, urir_blocks
    nop
    mov     0x5C, %g1
    lduwa   [%i0 + %g1] 0x14, %l1           ! is_ufs2
    brnz    %l1, 1f
    nop
    ! UFS1 fast symlink: sz <= 60 && be32(+40) != 0 && be32(+104) == 0
    call    ofw_be64_pa
    add     %l0, 8, %o0
    cmp     %o0, 60
    bgu     %xcc, urir_blocks
    nop
    call    ofw_be32_pa
    add     %l0, 40, %o0
    brz     %o0, urir_blocks
    nop
    call    ofw_be32_pa
    add     %l0, 104, %o0
    brnz    %o0, urir_blocks
    nop
    add     %l0, 40, %o1
    ba,a    2f
1:
    ! UFS2 fast symlink: sz <= 120 && be64(+24) == 0 (di_blocks == 0)
    call    ofw_be64_pa
    add     %l0, 16, %o0
    cmp     %o0, 120
    bgu     %xcc, urir_blocks
    nop
    call    ofw_be64_pa
    add     %l0, 24, %o0
    brnz    %o0, urir_blocks
    nop
    add     %l0, 112, %o1
2:
    mov     %i4, %o0                        ! dst_pa
    add     %o1, %i2, %o1                   ! src_pa = inline + file_off
    call    ofw_pa_memcpy
    mov     %i3, %o2
    ba,a    urir_ok

urir_blocks:
    mov     0x40, %g1
    lduwa   [%i0 + %g1] 0x14, %l1           ! bsize
    mov     0x44, %g1
    lduwa   [%i0 + %g1] 0x14, %l2           ! fsize
    mov     %i2, %l3                        ! cur_off
    mov     %i3, %l4                        ! rem
    mov     %i4, %l5                        ! cur_dst
3:
    brz     %l4, urir_ok
    nop
    udivx   %l3, %l1, %l6                   ! lbn = cur_off / bsize
    mulx    %l6, %l1, %g1
    sub     %l3, %g1, %l7                   ! boff = cur_off % bsize
    sub     %l1, %l7, %o2                   ! avail = bsize - boff
    cmp     %l4, %o2
    bgu     %xcc, 4f
    nop
    mov     %l4, %o2                        ! chunk = min(rem, avail)
4:
    mov     %o2, %i2                        ! save chunk in %i2
    mov     %i0, %o0                        ! fs_pa
    mov     %l0, %o1                        ! raw_pa
    mov     %l6, %o2                        ! lbn
    call    ufs_resolve_lbn
    mov     %i5, %o3                        ! ws_pa
    brz     %o0, 5f                         ! sparse hole -> zero
    nop
    mulx    %o0, %l2, %o1                   ! blk * fsize
    add     %o1, %l7, %o1                   ! + boff
    mov     %i0, %o0                        ! dev_pa
    mov     %i2, %o2                        ! chunk
    mov     %l5, %o3                        ! dst_pa
    call    ofw_dev_read
    mov     %i5, %o4                        ! ws_pa
    brz     %o0, urir_fail
    nop
    ba,a    6f
5:
    mov     %l5, %o0
    call    ofw_pa_memset_zero
    mov     %i2, %o1
6:
    add     %l3, %i2, %l3
    add     %l5, %i2, %l5
    ba      3b
    sub     %l4, %i2, %l4

urir_ok:
    ret
    restore %g0, 1, %o0
urir_fail:
    ret
    restore %g0, 0, %o0

! ofw_ufs_read_inode(%o0=fs_pa, %o1=ino, %o2=dst_pa, %o3=max_sz, %o4=ws_pa)
!   -> %o0=1/0, %o1=file_size
ofw_ufs_read_inode:
    save    %sp, -192, %sp
    mov     %i0, %o0
    mov     %i1, %o1
    call    ofw_ufs_inode_info
    mov     %i4, %o2
    brz     %o0, 1f
    nop
    cmp     %o2, %i3                        ! size > max_sz?
    bgu     %xcc, 1f
    nop
    mov     %o2, %l0                        ! save size
    mov     %i0, %o0                        ! fs_pa
    mov     %i1, %o1                        ! ino
    clr     %o2                             ! file_off = 0
    mov     %l0, %o3                        ! len = size
    mov     %i2, %o4                        ! dst_pa
    call    ofw_ufs_read_inode_range
    mov     %i4, %o5                        ! ws_pa
    brz     %o0, 1f
    nop
    mov     %l0, %i1
    ret
    restore %g0, 1, %o0
1:
    clr     %i1
    ret
    restore %g0, 0, %o0

! ofw_ufs_lookup(%o0=fs_pa, %o1=path_pa, %o2=ws_pa) -> %o0=1/0, %o1=ino
! Tail-iterative UFS path lookup with symlink resolution (max depth 8).
ofw_ufs_lookup:
    save    %sp, -192, %sp
    clr     %l7                             ! depth = 0
    mov     %i1, %l6                        ! cur_in_path_pa
ul_restart:
    cmp     %l7, 8
    bgu     %xcc, ul_fail
    nop
    set     FS_WS_NORM, %l0
    add     %i2, %l0, %l0                   ! %l0 = norm_pa
    mov     %l6, %o0
    mov     %l0, %o1
    call    ofw_boot_normalize_path
    mov     %i2, %o2
    ! cur_dir = "/"
    set     FS_WS_CURDIR, %l1
    add     %i2, %l1, %l1
    mov     0x2F, %g1
    stba    %g1, [%l1 + %g0] 0x14
    mov     1, %g1
    stba    %g0, [%l1 + %g1] 0x14
    mov     2, %l2                          ! ino = 2 (root)
    mov     %l0, %l3                        ! p = norm_pa
ul_skip_lead:
    lduba   [%l3 + %g0] 0x14, %g1
    cmp     %g1, 0x2F
    bne     %xcc, ul_comp_loop
    nop
    ba      ul_skip_lead
    add     %l3, 1, %l3

ul_comp_loop:
    lduba   [%l3 + %g0] 0x14, %g1
    brz     %g1, ul_ok                      ! reached end -> return %l2
    nop
    mov     %l3, %l4                        ! tok = p
1:
    lduba   [%l3 + %g0] 0x14, %g1
    brz     %g1, 2f
    nop
    cmp     %g1, 0x2F
    be      %xcc, 2f
    nop
    ba      1b
    add     %l3, 1, %l3
2:
    cmp     %g1, 0x2F
    bne     %xcc, 3f
    nop
    stba    %g0, [%l3 + %g0] 0x14
    add     %l3, 1, %l3
4:
    lduba   [%l3 + %g0] 0x14, %g1
    cmp     %g1, 0x2F
    bne     %xcc, 3f
    nop
    ba      4b
    add     %l3, 1, %l3
3:
    ! %l4 = tok (NUL-terminated), %l3 = rest
    ! Read directory inode %l2 into ws_pa + FS_WS_DIRBUF
    mov     %i0, %o0
    mov     %l2, %o1
    set     FS_WS_DIRBUF, %o2
    add     %i2, %o2, %o2
    set     FS_WS_DIRMAX, %o3
    call    ofw_ufs_read_inode
    mov     %i2, %o4
    brz     %o0, ul_fail
    nop
    mov     %o1, %l5                        ! dsz
    set     FS_WS_DIRBUF, %i4
    add     %i2, %i4, %i4                   ! dir_pa (window-preserved)
    clr     %i3                             ! pos = 0 (window-preserved)
ul_dir_scan:
    add     %i3, 8, %g1
    cmp     %g1, %l5
    bgu     %xcc, ul_fail
    nop
    add     %i4, %i3, %o0
    call    ofw_be32_pa                     ! d_ino
    nop
    mov     %o0, %i1                        ! stash d_ino in %i1
    add     %i4, %i3, %o0
    call    ofw_be16_pa                     ! reclen
    add     %o0, 4, %o0
    brz     %o0, ul_fail                    ! reclen == 0
    mov     %o0, %l6                        ! stash reclen
    brz     %i1, ul_dir_next                ! d_ino == 0
    nop
    add     %i3, 7, %g1
    lduba   [%i4 + %g1] 0x14, %o1           ! namlen = dir[pos + 7]
    add     %i3, 8, %g1
    add     %i4, %g1, %o0                   ! dir + pos + 8
    call    ofw_pa_memcmp_cstr
    mov     %l4, %o2                        ! tok
    brnz    %o0, ul_dir_hit
    nop
ul_dir_next:
    ba      ul_dir_scan
    add     %i3, %l6, %i3

ul_dir_hit:
    mov     %i1, %l2                        ! ino = d_ino
    ! Check if matched inode is a symlink
    mov     %i0, %o0
    mov     %l2, %o1
    call    ofw_ufs_inode_info
    mov     %i2, %o2
    brz     %o0, ul_append_cur
    nop
    set     0xF000, %g1
    and     %o1, %g1, %o1
    set     0xA000, %g1                     ! S_IFLNK
    cmp     %o1, %g1
    bne     %xcc, ul_append_cur
    nop
    ! Read symlink target into ws_pa + FS_WS_SLTARG (max 255 B)
    mov     %i0, %o0
    mov     %l2, %o1
    set     FS_WS_SLTARG, %l5
    add     %i2, %l5, %l5
    mov     %l5, %o2
    mov     255, %o3
    call    ofw_ufs_read_inode
    mov     %i2, %o4
    brz     %o0, ul_fail
    nop
    stba    %g0, [%l5 + %o1] 0x14           ! NUL-terminate target
    ! Compose next_path at ws_pa + FS_WS_NEXTPATH
    set     FS_WS_NEXTPATH, %l6
    add     %i2, %l6, %l6
    lduba   [%l5 + %g0] 0x14, %g1
    cmp     %g1, 0x2F                       ! absolute target?
    bne     %xcc, 5f
    nop
    ! next_path = target (%o1 = target len from ofw_ufs_read_inode)
    add     %o1, 1, %o2
    mov     %l6, %o0
    call    ofw_pa_memcpy
    mov     %l5, %o1
    ba,a    6f
5:
    ! next_path = cur_dir + "/" + target
    call    ofw_pa_strlen
    mov     %l1, %o0
    add     %o0, 1, %o2
    mov     %l6, %o0
    call    ofw_pa_memcpy
    mov     %l1, %o1
    mov     %l6, %o0
    mov     1024, %o1
    call    ofw_pa_append_seg
    mov     %l5, %o2
6:
    ! If *rest != 0, append "/" + rest
    lduba   [%l3 + %g0] 0x14, %g1
    brz     %g1, 7f
    nop
    mov     %l6, %o0
    mov     1024, %o1
    call    ofw_pa_append_seg
    mov     %l3, %o2
7:
    ba      ul_restart
    add     %l7, 1, %l7

ul_append_cur:
    mov     %l1, %o0
    mov     512, %o1
    call    ofw_pa_append_seg
    mov     %l4, %o2
    ba,a    ul_comp_loop

ul_ok:
    mov     %l2, %i1
    ret
    restore %g0, 1, %o0
ul_fail:
    clr     %i1
    ret
    restore %g0, 0, %o0

! ==================== Clean-Room ISO-9660 + Rock Ridge Reader [ECMA119, RRIP] ====================

! ofw_iso_mount(%o0=fs_pa [BOOT_DEV pre-filled], %o1=ws_pa) -> %o0=1/0
ofw_iso_mount:
    save    %sp, -192, %sp
    set     FS_WS_TMP, %l0
    add     %i1, %l0, %l0                   ! pvd_pa
    mov     %i0, %o0
    set     32768, %o1                      ! 16 * 2048
    mov     2048, %o2
    mov     %l0, %o3
    call    ofw_dev_read
    mov     %i1, %o4
    brz     %o0, iso_mnt_fail
    nop
    ! Check pvd[0]==1 && pvd[1..5]=="CD001"
    lduba   [%l0 + %g0] 0x14, %g1
    cmp     %g1, 1
    bne     %xcc, iso_mnt_fail
    nop
    mov     1, %g1
    lduba   [%l0 + %g1] 0x14, %g1
    cmp     %g1, 0x43                       ! 'C'
    bne     %xcc, iso_mnt_fail
    nop
    mov     2, %g1
    lduba   [%l0 + %g1] 0x14, %g1
    cmp     %g1, 0x44                       ! 'D'
    bne     %xcc, iso_mnt_fail
    nop
    mov     3, %g1
    lduba   [%l0 + %g1] 0x14, %g1
    cmp     %g1, 0x30                       ! '0'
    bne     %xcc, iso_mnt_fail
    nop
    mov     4, %g1
    lduba   [%l0 + %g1] 0x14, %g1
    cmp     %g1, 0x30                       ! '0'
    bne     %xcc, iso_mnt_fail
    nop
    mov     5, %g1
    lduba   [%l0 + %g1] 0x14, %g1
    cmp     %g1, 0x31                       ! '1'
    bne     %xcc, iso_mnt_fail
    nop
    call    ofw_le16_pa
    add     %l0, 128, %o0
    brnz    %o0, 1f
    nop
    mov     2048, %o0
1:
    mov     0x40, %g1
    stwa    %o0, [%i0 + %g1] 0x14           ! blk_size
    call    ofw_le32_pa
    add     %l0, 158, %o0                   ! root_lba (156 + 2)
    brz     %o0, iso_mnt_fail
    mov     0x44, %g1
    stwa    %o0, [%i0 + %g1] 0x14
    call    ofw_le32_pa
    add     %l0, 166, %o0                   ! root_len (156 + 10)
    brz     %o0, iso_mnt_fail
    mov     0x48, %g1
    stwa    %o0, [%i0 + %g1] 0x14
    ret
    restore %g0, 1, %o0
iso_mnt_fail:
    ret
    restore %g0, 0, %o0

! iso_parse_susp(%o0=fs_pa, %o1=su_pa, %o2=su_len, %o3=ws_pa, %o4=flags_in, %o5=depth)
!   flags bitmask: bit 0 = has_nm, bit 1 = has_sl, bit 2 = sl_cont
!   Appends NM into ws_pa+FS_WS_RRNAME and SL into ws_pa+FS_WS_SLBUF.
!   Returns updated flags in %o0.
iso_parse_susp:
    save    %sp, -192, %sp
    mov     %i4, %l7                        ! flags
    cmp     %i5, 4
    bgu     %xcc, susp_done
    clr     %l0                             ! pos = 0
susp_loop:
    add     %l0, 4, %g1
    cmp     %g1, %i2
    bgu     %xcc, susp_done
    nop
    add     %i1, %l0, %l1                   ! entry = su_pa + pos
    lduba   [%l1 + %g0] 0x14, %l2           ! s0
    mov     1, %g1
    lduba   [%l1 + %g1] 0x14, %l3           ! s1
    mov     2, %g1
    lduba   [%l1 + %g1] 0x14, %l4           ! slen
    cmp     %l4, 4
    blu     %xcc, susp_done
    nop
    add     %l0, %l4, %g1
    cmp     %g1, %i2
    bgu     %xcc, susp_done
    nop
    ! Check "NM" (0x4E, 0x4D)
    cmp     %l2, 0x4E
    bne     %xcc, susp_chk_sl
    nop
    cmp     %l3, 0x4D
    bne     %xcc, susp_chk_sl
    nop
    cmp     %l4, 5
    blu     %xcc, susp_next
    nop
    or      %l7, 1, %l7                     ! has_nm = 1
    set     FS_WS_RRNAME, %l5
    add     %i3, %l5, %l5
    call    ofw_pa_strlen
    mov     %l5, %o0
    sub     %l4, 5, %l6                     ! nlen = slen - 5
    mov     255, %g1
    sub     %g1, %o0, %g1                   ! rem = 255 - cur
    cmp     %l6, %g1
    bleu    %xcc, 1f
    nop
    mov     %g1, %l6
1:
    brz     %l6, susp_next
    add     %l5, %o0, %o0                   ! dst = rr_name + cur
    add     %l1, 5, %o1                     ! src = entry + 5
    call    ofw_pa_memcpy
    mov     %l6, %o2
    add     %o0, %l6, %g1                   ! Wait: %o0 was clobbered? ofw_pa_memcpy preserves %o0!
    ba      susp_next
    stba    %g0, [%g1 + %g0] 0x14

susp_chk_sl:
    ! Check "SL" (0x53, 0x4C)
    cmp     %l2, 0x53
    bne     %xcc, susp_chk_ce
    nop
    cmp     %l3, 0x4C
    bne     %xcc, susp_chk_ce
    nop
    cmp     %l4, 5
    blu     %xcc, susp_next
    nop
    or      %l7, 2, %l7                     ! has_sl = 1
    mov     5, %l5                          ! cp = 5 (relative to entry)
susp_sl_loop:
    add     %l5, 2, %g1
    cmp     %g1, %l4
    bgu     %xcc, susp_next
    nop
    lduba   [%l1 + %l5] 0x14, %l6           ! cflags
    add     %l5, 1, %g1
    lduba   [%l1 + %g1] 0x14, %o5           ! clen
    add     %l5, 2, %g1
    add     %g1, %o5, %g1
    cmp     %g1, %l4
    bgu     %xcc, susp_next
    nop
    set     FS_WS_SLBUF, %o4
    add     %i3, %o4, %o4                   ! sl_buf
    call    ofw_pa_strlen
    mov     %o4, %o0
    mov     %o0, %o3                        ! cur len
    ! If cur > 0 && !sl_cont && sl_buf[cur-1] != '/', append '/'
    brz     %o3, 2f
    nop
    andcc   %l7, 4, %g0                     ! sl_cont?
    bne     %xcc, 2f
    nop
    sub     %o3, 1, %g1
    lduba   [%o4 + %g1] 0x14, %g1
    cmp     %g1, 0x2F
    be      %xcc, 2f
    nop
    cmp     %o3, 254
    bgeu    %xcc, 2f
    nop
    mov     0x2F, %g1
    stba    %g1, [%o4 + %o3] 0x14
    add     %o3, 1, %o3
    stba    %g0, [%o4 + %o3] 0x14
2:
    andcc   %l6, 0x08, %g0                  ! ROOT
    be      %xcc, 3f
    nop
    cmp     %o3, 254
    bgeu    %xcc, 6f
    nop
    mov     0x2F, %g1
    stba    %g1, [%o4 + %o3] 0x14
    add     %o3, 1, %o3
    ba      6f
    stba    %g0, [%o4 + %o3] 0x14
3:
    andcc   %l6, 0x02, %g0                  ! CURRENT (".")
    be      %xcc, 4f
    nop
    cmp     %o3, 254
    bgeu    %xcc, 6f
    nop
    mov     0x2E, %g1
    stba    %g1, [%o4 + %o3] 0x14
    add     %o3, 1, %o3
    ba      6f
    stba    %g0, [%o4 + %o3] 0x14
4:
    andcc   %l6, 0x04, %g0                  ! PARENT ("..")
    be      %xcc, 5f
    nop
    cmp     %o3, 253
    bgeu    %xcc, 6f
    nop
    mov     0x2E, %g1
    stba    %g1, [%o4 + %o3] 0x14
    add     %o3, 1, %o3
    stba    %g1, [%o4 + %o3] 0x14
    add     %o3, 1, %o3
    ba      6f
    stba    %g0, [%o4 + %o3] 0x14
5:
    brz     %o5, 6f
    nop
    mov     255, %g1
    sub     %g1, %o3, %g1
    cmp     %o5, %g1
    bleu    %xcc, 7f
    nop
    mov     %g1, %o5
7:
    brz     %o5, 6f
    add     %o4, %o3, %o0                   ! dst
    add     %l1, %l5, %o1
    add     %o1, 2, %o1                     ! src = entry + cp + 2
    call    ofw_pa_memcpy
    mov     %o5, %o2
    add     %o0, %o5, %g1
    stba    %g0, [%g1 + %g0] 0x14
6:
    ! Update sl_cont (bit 2 of %l7) = (cflags & 1)
    andn    %l7, 4, %l7
    andcc   %l6, 1, %g0
    be      %xcc, 8f
    nop
    or      %l7, 4, %l7
8:
    add     %l5, 1, %g1
    lduba   [%l1 + %g1] 0x14, %o5           ! original clen
    add     %l5, 2, %l5
    ba      susp_sl_loop
    add     %l5, %o5, %l5

susp_chk_ce:
    ! Check "CE" (0x43, 0x45), slen >= 28
    cmp     %l2, 0x43
    bne     %xcc, susp_next
    nop
    cmp     %l3, 0x45
    bne     %xcc, susp_next
    nop
    cmp     %l4, 28
    blu     %xcc, susp_next
    nop
    call    ofw_le32_pa
    add     %l1, 4, %o0                     ! ce_lba
    mov     %o0, %l5
    call    ofw_le32_pa
    add     %l1, 12, %o0                    ! ce_off
    mov     %o0, %l6
    call    ofw_le32_pa
    add     %l1, 20, %o0                    ! ce_len
    brz     %o0, susp_next
    nop
    set     4096, %g1
    cmp     %o0, %g1
    bgu     %xcc, susp_next
    nop
    mov     %o0, %o2                        ! ce_len
    ! CE buffer for this depth: ws_pa + FS_WS_CEBASE + depth*4096
    sllx    %i5, 12, %o3
    set     FS_WS_CEBASE, %g1
    add     %o3, %g1, %o3
    add     %i3, %o3, %o3                   ! ce_buf_pa
    mov     0x40, %g1
    lduwa   [%i0 + %g1] 0x14, %g1           ! blk_size
    mulx    %l5, %g1, %o1
    add     %o1, %l6, %o1                   ! ce_lba * blk_size + ce_off
    mov     %o2, %l5                        ! save ce_len
    mov     %o3, %l6                        ! save ce_buf_pa
    mov     %i0, %o0                        ! dev_pa
    call    ofw_dev_read
    mov     %i3, %o4
    brz     %o0, susp_next
    nop
    mov     %i0, %o0                        ! fs_pa
    mov     %l6, %o1                        ! ce_buf_pa
    mov     %l5, %o2                        ! ce_len
    mov     %i3, %o3                        ! ws_pa
    mov     %l7, %o4                        ! flags
    call    iso_parse_susp
    add     %i5, 1, %o5                     ! depth + 1
    mov     %o0, %l7

susp_next:
    ba      susp_loop
    add     %l0, %l4, %l0

susp_done:
    ret
    restore %g0, %l7, %o0

! ofw_iso_lookup(%o0=fs_pa, %o1=path_pa, %o2=ws_pa)
!   -> %o0=1/0, %o1=byte_off, %o2=file_len, %o3=is_dir
ofw_iso_lookup:
    save    %sp, -192, %sp
    clr     %l7                             ! depth = 0
    mov     %i1, %l6                        ! cur_in_path_pa
il_restart:
    cmp     %l7, 8
    bgu     %xcc, il_fail
    nop
    set     FS_WS_NORM, %l0
    add     %i2, %l0, %l0
    mov     %l6, %o0
    mov     %l0, %o1
    call    ofw_boot_normalize_path
    mov     %i2, %o2
    ! cur_dir = "/"
    set     FS_WS_CURDIR, %l1
    add     %i2, %l1, %l1
    mov     0x2F, %g1
    stba    %g1, [%l1 + %g0] 0x14
    mov     1, %g1
    stba    %g0, [%l1 + %g1] 0x14
    mov     0x44, %g1
    lduwa   [%i0 + %g1] 0x14, %l2           ! cur_lba = root_lba
    mov     0x48, %g1
    lduwa   [%i0 + %g1] 0x14, %l5           ! cur_len = root_len
    mov     1, %i3                          ! cur_is_dir = 1
    mov     %l0, %l3                        ! p = norm_pa
il_skip_lead:
    lduba   [%l3 + %g0] 0x14, %g1
    cmp     %g1, 0x2F
    bne     %xcc, il_comp_loop
    nop
    ba      il_skip_lead
    add     %l3, 1, %l3

il_comp_loop:
    lduba   [%l3 + %g0] 0x14, %g1
    brz     %g1, il_ok
    nop
    brz     %i3, il_fail                    ! not a directory
    nop
    mov     %l3, %l4                        ! tok = p
1:
    lduba   [%l3 + %g0] 0x14, %g1
    brz     %g1, 2f
    nop
    cmp     %g1, 0x2F
    be      %xcc, 2f
    nop
    ba      1b
    add     %l3, 1, %l3
2:
    cmp     %g1, 0x2F
    bne     %xcc, 3f
    nop
    stba    %g0, [%l3 + %g0] 0x14
    add     %l3, 1, %l3
4:
    lduba   [%l3 + %g0] 0x14, %g1
    cmp     %g1, 0x2F
    bne     %xcc, 3f
    nop
    ba      4b
    add     %l3, 1, %l3
3:
    ! Read directory extent (cur_lba * blk_size, cur_len) into FS_WS_DIRBUF
    brz     %l5, il_fail
    nop
    set     FS_WS_DIRMAX, %g1
    cmp     %l5, %g1
    bgu     %xcc, il_fail
    nop
    mov     0x40, %g1
    lduwa   [%i0 + %g1] 0x14, %o1           ! blk_size
    mulx    %l2, %o1, %o1                   ! off
    mov     %i0, %o0
    mov     %l5, %o2                        ! cur_len
    set     FS_WS_DIRBUF, %o3
    add     %i2, %o3, %o3
    call    ofw_dev_read
    mov     %i2, %o4
    brz     %o0, il_fail
    nop
    ! Scan ISO directory records
    clr     %l0                             ! pos = 0
il_rec_loop:
    cmp     %l0, %l5
    bgeu    %xcc, il_fail
    nop
    set     FS_WS_DIRBUF, %o5
    add     %i2, %o5, %o5
    add     %o5, %l0, %o5                   ! rec_pa
    lduba   [%o5 + %g0] 0x14, %l6           ! rlen
    brnz    %l6, 5f
    nop
    ! rlen == 0 -> advance pos to next blk_size boundary
    mov     0x40, %g1
    lduwa   [%i0 + %g1] 0x14, %o1
    udivx   %l0, %o1, %o2
    add     %o2, 1, %o2
    ba      il_rec_loop
    mulx    %o2, %o1, %l0
5:
    add     %l0, 33, %g1
    cmp     %g1, %l5
    bgu     %xcc, il_fail
    nop
    add     %l0, %l6, %g1
    cmp     %g1, %l5
    bgu     %xcc, il_fail
    nop
    mov     32, %g1
    lduba   [%o5 + %g1] 0x14, %o2           ! nlen
    add     %o2, 33, %o3                    ! 33 + nlen
    cmp     %o3, %l6
    bgu     %xcc, il_rec_next
    nop
    ! Clear rr_name and sl_buf
    set     FS_WS_RRNAME, %g1
    stba    %g0, [%i2 + %g1] 0x14
    set     FS_WS_SLBUF, %g1
    stba    %g0, [%i2 + %g1] 0x14
    ! su_off = 33 + nlen + ((nlen & 1) == 0 ? 1 : 0)
    andcc   %o2, 1, %g0
    bne     %xcc, 6f
    nop
    add     %o3, 1, %o3
6:
    clr     %i1                             ! susp_flags = 0
    cmp     %o3, %l6
    bgeu    %xcc, 7f
    nop
    mov     %i0, %o0                        ! fs_pa
    add     %o5, %o3, %o1                   ! su_pa
    sub     %l6, %o3, %o2                   ! su_len
    mov     %i2, %o3                        ! ws_pa
    clr     %o4                             ! flags = 0
    call    iso_parse_susp
    clr     %o5                             ! depth = 0
    mov     %o0, %i1                        ! susp_flags
7:
    ! Select ename: rr_name if has_nm (bit 0), else raw ISO name (strip ';...' & trailing '.')
    andcc   %i1, 1, %g0
    be      %xcc, 8f
    nop
    set     FS_WS_RRNAME, %o0
    ba      9f
    add     %i2, %o0, %o0
8:
    ! Copy raw name from rec_pa + 33
    set     FS_WS_DIRBUF, %o5
    add     %i2, %o5, %o5
    add     %o5, %l0, %o5                   ! rec_pa
    mov     32, %g1
    lduba   [%o5 + %g1] 0x14, %o2           ! nlen
    cmp     %o2, 127
    bleu    %xcc, 81f
    nop
    mov     127, %o2
81:
    set     FS_WS_RAWNAME, %o0
    add     %i2, %o0, %o0
    add     %o5, 33, %o1
    call    ofw_pa_memcpy
    nop
    stba    %g0, [%o0 + %o2] 0x14
    ! Strip ';...'
    clr     %o3
82:
    lduba   [%o0 + %o3] 0x14, %g1
    brz     %g1, 83f
    nop
    cmp     %g1, 0x3B                       ! ';'
    be      %xcc, 84f
    nop
    ba      82b
    add     %o3, 1, %o3
84:
    stba    %g0, [%o0 + %o3] 0x14
83:
    ! Strip trailing '.'
    brz     %o3, 9f
    nop
    sub     %o3, 1, %g1
    lduba   [%o0 + %g1] 0x14, %o4
    cmp     %o4, 0x2E                       ! '.'
    bne     %xcc, 9f
    nop
    stba    %g0, [%o0 + %g1] 0x14
9:
    ! Compare ename (%o0) against tok (%l4)
    call    ofw_pa_strcmp
    mov     %l4, %o1
    brz     %o0, il_rec_hit
    nop
il_rec_next:
    ba      il_rec_loop
    add     %l0, %l6, %l0

il_rec_hit:
    ! Recompute rec_pa = ws_pa + FS_WS_DIRBUF + pos
    set     FS_WS_DIRBUF, %o5
    add     %i2, %o5, %o5
    add     %o5, %l0, %o5
    call    ofw_le32_pa
    add     %o5, 2, %o0                     ! elba
    mov     %o0, %l2
    call    ofw_le32_pa
    add     %o5, 10, %o0                    ! elen
    mov     %o0, %l5
    mov     25, %g1
    lduba   [%o5 + %g1] 0x14, %g1           ! flags
    srlx    %g1, 1, %g1
    and     %g1, 1, %i3                     ! cur_is_dir = (flags & 2) != 0
    ! Check Rock Ridge symlink (has_sl && sl_buf[0] != 0)
    andcc   %i1, 2, %g0
    be      %xcc, il_append_cur
    nop
    set     FS_WS_SLBUF, %o4
    add     %i2, %o4, %o4
    lduba   [%o4 + %g0] 0x14, %g1
    brz     %g1, il_append_cur
    nop
    ! Follow symlink -> compose next_path at ws_pa + FS_WS_NEXTPATH
    set     FS_WS_NEXTPATH, %l6
    add     %i2, %l6, %l6
    cmp     %g1, 0x2F                       ! absolute?
    bne     %xcc, 10f
    nop
    call    ofw_pa_strlen
    mov     %o4, %o0
    add     %o0, 1, %o2
    mov     %l6, %o0
    call    ofw_pa_memcpy
    mov     %o4, %o1
    ba,a    11f
10:
    call    ofw_pa_strlen
    mov     %l1, %o0
    add     %o0, 1, %o2
    mov     %l6, %o0
    call    ofw_pa_memcpy
    mov     %l1, %o1
    mov     %l6, %o0
    mov     1024, %o1
    set     FS_WS_SLBUF, %o2
    call    ofw_pa_append_seg
    add     %i2, %o2, %o2
11:
    lduba   [%l3 + %g0] 0x14, %g1
    brz     %g1, 12f
    nop
    mov     %l6, %o0
    mov     1024, %o1
    call    ofw_pa_append_seg
    mov     %l3, %o2
12:
    ba      il_restart
    add     %l7, 1, %l7

il_append_cur:
    mov     %l1, %o0
    mov     512, %o1
    call    ofw_pa_append_seg
    mov     %l4, %o2
    ba,a    il_comp_loop

il_ok:
    mov     0x40, %g1
    lduwa   [%i0 + %g1] 0x14, %o1           ! blk_size
    mulx    %l2, %o1, %i1                   ! byte_off = cur_lba * blk_size
    mov     %l5, %i2                        ! file_len = cur_len
    ret
    restore %g0, 1, %o0

il_fail:
    clr     %i1
    clr     %i2
    clr     %i3
    ret
    restore %g0, 0, %o0
