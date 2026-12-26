! ofw_hostfs.S: Clean-room SPARC v9 assembler driver for Tier 1 HostFS
!
! Copyright (c) 2026, Richard Fogle
! SPDX-License-Identifier: BSD-3-Clause
!
! Specification: HOSTFS_FIRMWARE_SPEC.md §2
! Big-endian 4-register MMIO doorbell at PA 0x1FFF1500000 (ASI_PHYS_USE_EC 0x14):
!   +0x00 MAGIC     (RO): 0x48463031 ("HF01") when attached, 0 when detached
!   +0x04 REQ_PA_LO (RW): low 32 bits of 64-byte HOSTFS_REQ physical address
!   +0x08 REQ_PA_HI (RW): high 32 bits of 64-byte HOSTFS_REQ physical address
!   +0x0C DOORBELL  (RW): write triggers synchronous op; read returns STATUS
!
! All routines are position-independent functions preserving %g2..%g7,
! and called via the fixed vector table at PA 0x1FFF0002030 (VA 0xF0002030).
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
    ldswa   [%o1 + %o2] 0x14, %o0   ! read signed STATUS
    retl
    nop

! Zero a 64-byte HOSTFS_REQ at physical address %o0 (clobbers %o1)
hostfs_zero_req:
    mov     0, %o1
    stxa    %g0, [%o0 + %o1] 0x14
    mov     8, %o1
    stxa    %g0, [%o0 + %o1] 0x14
    mov     16, %o1
    stxa    %g0, [%o0 + %o1] 0x14
    mov     24, %o1
    stxa    %g0, [%o0 + %o1] 0x14
    mov     32, %o1
    stxa    %g0, [%o0 + %o1] 0x14
    mov     40, %o1
    stxa    %g0, [%o0 + %o1] 0x14
    mov     48, %o1
    stxa    %g0, [%o0 + %o1] 0x14
    mov     56, %o1
    retl
    stxa    %g0, [%o0 + %o1] 0x14

! hostfs_open(%o0=req_pa, %o1=path_pa, %o2=path_len, %o3=flags) -> %o0=fd|err
hostfs_open:
    save    %sp, -192, %sp
    mov     %i0, %o0
    call    hostfs_zero_req
    nop
    mov     1, %o1                  ! HOSTFS_OP_OPEN
    stwa    %o1, [%i0 + %g0] 0x14
    mov     4, %o2
    stwa    %i3, [%i0 + %o2] 0x14   ! flags
    mov     36, %o2
    stwa    %i2, [%i0 + %o2] 0x14   ! path_len
    mov     40, %o2
    stxa    %i1, [%i0 + %o2] 0x14   ! path_pa
    mov     %i0, %o0
    call    hostfs_call
    nop
    ret
    restore %o0, 0, %o0

! hostfs_read(%o0=req_pa, %o1=fd, %o2=buf_pa, %o3=buf_len, %o4=offset) -> %o0=n|err
hostfs_read:
    save    %sp, -192, %sp
    mov     %i0, %o0
    call    hostfs_zero_req
    nop
    mov     2, %o1                  ! HOSTFS_OP_READ
    stwa    %o1, [%i0 + %g0] 0x14
    mov     8, %o2
    stwa    %i1, [%i0 + %o2] 0x14   ! fd
    mov     16, %o2
    stxa    %i4, [%i0 + %o2] 0x14   ! offset
    mov     24, %o2
    stxa    %i2, [%i0 + %o2] 0x14   ! buf_pa
    mov     32, %o2
    stwa    %i3, [%i0 + %o2] 0x14   ! buf_len
    mov     %i0, %o0
    call    hostfs_call
    nop
    ret
    restore %o0, 0, %o0

! hostfs_close(%o0=req_pa, %o1=fd) -> %o0=0|err
hostfs_close:
    save    %sp, -192, %sp
    mov     %i0, %o0
    call    hostfs_zero_req
    nop
    mov     4, %o1                  ! HOSTFS_OP_CLOSE
    stwa    %o1, [%i0 + %g0] 0x14
    mov     8, %o2
    stwa    %i1, [%i0 + %o2] 0x14   ! fd
    mov     %i0, %o0
    call    hostfs_call
    nop
    ret
    restore %o0, 0, %o0

! hostfs_readdir(%o0=req_pa, %o1=path_pa, %o2=path_len, %o3=buf_pa, %o4=buf_len, %o5=idx)
hostfs_readdir:
    save    %sp, -192, %sp
    mov     %i0, %o0
    call    hostfs_zero_req
    nop
    mov     6, %o1                  ! HOSTFS_OP_READDIR
    stwa    %o1, [%i0 + %g0] 0x14
    mov     16, %o2
    stxa    %i5, [%i0 + %o2] 0x14   ! offset = dir index
    mov     24, %o2
    stxa    %i3, [%i0 + %o2] 0x14   ! buf_pa
    mov     32, %o2
    stwa    %i4, [%i0 + %o2] 0x14   ! buf_len
    mov     36, %o2
    stwa    %i2, [%i0 + %o2] 0x14   ! path_len
    mov     40, %o2
    stxa    %i1, [%i0 + %o2] 0x14   ! path_pa
    mov     %i0, %o0
    call    hostfs_call
    nop
    ret
    restore %o0, 0, %o0
