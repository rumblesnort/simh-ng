! ofw_hostfs.S: Clean-room SPARC v9 leaf assembler driver for Tier 1 HostFS
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
! SPDX-License-Identifier: BSD-3-Clause
!
! Specification: HOSTFS_FIRMWARE_SPEC.md §2
! Big-endian 4-register MMIO doorbell at PA 0x1FFF1500000 (ASI_PHYS_USE_EC 0x14):
!   +0x00 MAGIC     (RO): 0x48463031 ("HF01") when attached, 0 when detached
!   +0x04 REQ_PA_LO (RW): low 32 bits of 64-byte HOSTFS_REQ physical address
!   +0x08 REQ_PA_HI (RW): high 32 bits of 64-byte HOSTFS_REQ physical address
!   +0x0C DOORBELL  (RW): write triggers synchronous op; read returns STATUS
!
! All routines are pure position-independent leaf functions (zero save/restore,
! zero stack traffic — safe on arbitrary bootloader stacks) preserving %g2..%g7,
! %sp, %fp, %l*, %i*, and %o7, called via the fixed vector table at PA
! 0x1FFF0002030 (VA 0xF0002030).
! Note: SPARC v9 alternate-space instructions with immediate ASI require
! register+register addressing ([%rs1 + %rs2] 0x14).

hostfs_probe:
    sethi   %hi(0x1FFF0000), %o1
    sllx    %o1, 12, %o1
    sethi   %hi(0x01500000), %o2
    or      %o1, %o2, %o1           ! %o1 = 0x1FFF1500000
    lduwa   [%o1 + %g0] 0x14, %o2   ! read MAGIC
    sethi   %hi(0x48463031), %o3
    or      %o3, 0x031, %o3         ! %o3 = 0x48463031 ("HF01")
    cmp     %o2, %o3
    be      hostfs_probe_yes
    mov     0, %o0
    retl
    nop
hostfs_probe_yes:
    retl
    mov     1, %o0

! hostfs_call(%o0 = req_pa) -> %o0 = status (int32 sign-extended)
hostfs_call:
    sethi   %hi(0x1FFF0000), %o1
    sllx    %o1, 12, %o1
    sethi   %hi(0x01500000), %o2
    or      %o1, %o2, %o1           ! %o1 = 0x1FFF1500000
    mov     4, %o2
    stwa    %o0, [%o1 + %o2] 0x14   ! REQ_PA_LO
    srlx    %o0, 32, %o3
    mov     8, %o2
    stwa    %o3, [%o1 + %o2] 0x14   ! REQ_PA_HI
    mov     12, %o2
    mov     1, %o3
    stwa    %o3, [%o1 + %o2] 0x14   ! ring DOORBELL
    retl
    ldswa   [%o1 + %o2] 0x14, %o0   ! read signed STATUS in delay slot

! hostfs_open(%o0=req_pa, %o1=path_pa, %o2=path_len, %o3=flags) -> %o0=fd|err
hostfs_open:
    stxa    %g0, [%o0 + %g0] 0x14
    mov     8, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     16, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     24, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     32, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     40, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     48, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     56, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     1, %o4                  ! HOSTFS_OP_OPEN
    stwa    %o4, [%o0 + %g0] 0x14
    mov     4, %g1
    stwa    %o3, [%o0 + %g1] 0x14   ! flags
    mov     36, %g1
    stwa    %o2, [%o0 + %g1] 0x14   ! path_len
    mov     40, %g1
    ba      hostfs_call
    stxa    %o1, [%o0 + %g1] 0x14   ! path_pa

! hostfs_read(%o0=req_pa, %o1=fd, %o2=buf_pa, %o3=buf_len, %o4=offset) -> %o0=n|err
hostfs_read:
    stxa    %g0, [%o0 + %g0] 0x14
    mov     8, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     16, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     24, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     32, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     40, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     48, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     56, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     2, %o5                  ! HOSTFS_OP_READ
    stwa    %o5, [%o0 + %g0] 0x14
    mov     8, %g1
    stwa    %o1, [%o0 + %g1] 0x14   ! fd
    mov     16, %g1
    stxa    %o4, [%o0 + %g1] 0x14   ! offset
    mov     24, %g1
    stxa    %o2, [%o0 + %g1] 0x14   ! buf_pa
    mov     32, %g1
    ba      hostfs_call
    stwa    %o3, [%o0 + %g1] 0x14   ! buf_len

! hostfs_close(%o0=req_pa, %o1=fd) -> %o0=0|err
hostfs_close:
    stxa    %g0, [%o0 + %g0] 0x14
    mov     8, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     16, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     24, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     32, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     40, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     48, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     56, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     4, %o2                  ! HOSTFS_OP_CLOSE
    stwa    %o2, [%o0 + %g0] 0x14
    mov     8, %g1
    ba      hostfs_call
    stwa    %o1, [%o0 + %g1] 0x14   ! fd

! hostfs_readdir(%o0=req_pa, %o1=path_pa, %o2=path_len, %o3=buf_pa, %o4=buf_len, %o5=idx)
hostfs_readdir:
    stxa    %g0, [%o0 + %g0] 0x14
    mov     8, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     16, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     24, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     32, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     40, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     48, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     56, %g1
    stxa    %g0, [%o0 + %g1] 0x14
    mov     16, %g1
    stxa    %o5, [%o0 + %g1] 0x14   ! offset = dir index (%o5 now free)
    mov     6, %o5                  ! HOSTFS_OP_READDIR
    stwa    %o5, [%o0 + %g0] 0x14
    mov     24, %g1
    stxa    %o3, [%o0 + %g1] 0x14   ! buf_pa
    mov     32, %g1
    stwa    %o4, [%o0 + %g1] 0x14   ! buf_len
    mov     36, %g1
    stwa    %o2, [%o0 + %g1] 0x14   ! path_len
    mov     40, %g1
    ba      hostfs_call
    stxa    %o1, [%o0 + %g1] 0x14   ! path_pa
