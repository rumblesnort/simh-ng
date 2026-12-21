! ofw_cif.S: Clean-room IEEE 1275 Open Firmware CIF dispatcher (SPARC v9 leaf)
!
! Copyright (c) 2026, Richard Fogle
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
!   [OBP3]     OpenBoot 3.x Command Reference Manual (Sun Part Nos. 802-3242 / 802-5837)
!
! Calling convention (IEEE 1275 SPARC v9 64-bit Client Interface):
!   %o0 : guest virtual address of CIF argument array (uint64 cells)
!         [0] = service name C string pointer
!         [1] = nargs
!         [2] = nrets
!         [3..] = arg[0..nargs-1], followed by ret[0..nrets-1]
!   Return %o0 = 0 on success.
!
! Position-independent leaf implementation:
!   - Uses only %o1..%o5 and %g1 (preserves %g2..%g7, %sp, %fp, %l*, %i*, %o7).
!   - Safe regardless of guest stack state, 32/64-bit stack bias, or %g4-%g7
!     kernel/bootloader globals (NetBSD/Solaris/OpenBSD reserve %g4-%g7).
!   - Resolves the ROM base dynamically using `rd %pc, %o4`.
!   - Checks `cif_sabre_flag` (set by ultra5_io.c rom_reset when running on
!     SPARC_BUS_SABRE) so shared PROM binaries on ultra1/blade100 fall back
!     cleanly to host `hcall 1`.
!   - Services handled natively in SPARC v9 assembler:
!       * peer(phandle)   -> next sibling phandle (or root phandle for 0)
!       * child(phandle)  -> first child phandle (or 0)
!       * parent(phandle) -> parent phandle (or 0 for root)
!   - All other services fall through to `hcall 1`.

cif_dispatch:
cif_pc_ref:
    rd      %pc, %o4
    ! Only activate the Sabre static device tree when enabled (Ultra 5).
    ! Use sra to sign-extend the negative 32-bit offset in 64-bit mode (AM=0).
    set     cif_sabre_flag - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    lduw    [%o4 + %o5], %o5
    cmp     %o5, 1
    bne     cif_fallback
    nop

    ! Load service name pointer from args[0] (8-byte cell)
    ldx     [%o0 + 0], %o1
    cmp     %o1, 0
    be      cif_fallback
    nop

    ! --- Try "peer" ---
    set     s_svc_peer - cif_pc_ref, %o5
    add     %o4, %o5, %o2
    mov     %o1, %o3
cif_cmp_peer:
    ldub    [%o3], %o5
    ldub    [%o2], %g1
    cmp     %o5, %g1
    bne     cif_try_child
    nop
    cmp     %o5, 0
    be      cif_do_peer
    nop
    add     %o3, 1, %o3
    ba      cif_cmp_peer
    add     %o2, 1, %o2

cif_do_peer:
    ldx     [%o0 + 8], %o5           ! nargs >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    cmp     %o2, 0
    bne     cif_peer_lookup
    nop
    set     OFW_PH_BASE, %o3
    stx     %o3, [%o0 + 32]          ! peer(0) = root phandle
    clr     %o0
    retl
    nop
cif_peer_lookup:
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2            ! id = phandle - 0xF0000000
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2              ! id * 32
    add     %o5, %o2, %o5
    lduw    [%o5 + 12], %o3          ! peer_phandle
    stx     %o3, [%o0 + 32]
    clr     %o0
    retl
    nop

cif_try_child:
    ! --- Try "child" ---
    set     s_svc_child - cif_pc_ref, %o5
    add     %o4, %o5, %o2
    mov     %o1, %o3
cif_cmp_child:
    ldub    [%o3], %o5
    ldub    [%o2], %g1
    cmp     %o5, %g1
    bne     cif_try_parent
    nop
    cmp     %o5, 0
    be      cif_do_child
    nop
    add     %o3, 1, %o3
    ba      cif_cmp_child
    add     %o2, 1, %o2

cif_do_child:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 8], %o3           ! child_phandle
    stx     %o3, [%o0 + 32]
    clr     %o0
    retl
    nop

cif_try_parent:
    ! --- Try "parent" ---
    set     s_svc_parent - cif_pc_ref, %o5
    add     %o4, %o5, %o2
    mov     %o1, %o3
cif_cmp_parent:
    ldub    [%o3], %o5
    ldub    [%o2], %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    cmp     %o5, 0
    be      cif_do_parent
    nop
    add     %o3, 1, %o3
    ba      cif_cmp_parent
    add     %o2, 1, %o2

cif_do_parent:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 4], %o3           ! parent_phandle
    stx     %o3, [%o0 + 32]
    clr     %o0
    retl
    nop

cif_fallback:
    hcall   1
    retl
    nop
