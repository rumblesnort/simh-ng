! ofw_cif.S: Clean-room IEEE 1275 Open Firmware CIF dispatcher (SPARC v9 leaf)
!
! Copyright (c) 2026, Richard Fogle
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [IEEE1275] IEEE Std 1275-1994 Standard for Boot Firmware
!   [OBP3]     OpenBoot 3.x Command Reference Manual (Sun Part Nos. 802-3242 / 802-5837)
!   [US2I]     UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
!
! Calling convention (IEEE 1275 SPARC v9 64-bit Client Interface):
!   %o0 : guest virtual address of CIF argument array (uint64 cells)
!         [0] = service name C string pointer
!         [1] = nargs
!         [2] = nrets
!         [3..] = arg[0..nargs-1], followed by ret[0..nrets-1]
!   Return %o0 = 0 on success.
!
! Position-independent leaf implementation across all 6 sun4u boards
! (ultra1, ultra1e, ultra2, ultra5, blade100, blade150):
!   - Uses only %o1..%o5 and %g1 (preserves %g2..%g7, %sp, %fp, %l*, %i*, %o7).
!   - Safe regardless of guest stack state, 32/64-bit stack bias, or %g4-%g7
!     kernel/bootloader globals (NetBSD/Solaris/OpenBSD/FreeBSD reserve %g4-%g7).
!   - Resolves ROM base dynamically via `rd %pc, %o4` (works at PA 0x1FFF0000000
!     or locked VA 0xF0000000).
!   - Reads the board's runtime-serialized OFW device tree at PROM +0x50000
!     (magic "OFWT", populated directly from of_build_tree() for all 6 boards).
!   - Reads/writes OBP runtime state directly in writable scratch SRAM at
!     PA 0x1FFF0070000 (single source of truth for ihandles [32 B stride],
!     of_maps [+0x800], myself, callback, kmem64, board clock kHz).

    .equ OFW_PH_BASE,    0xF0000000
    .equ OFW_IH_BASE,    0xE0000000
    .equ OFW_NODE_SZ,    32
    .equ OFW_PROP_SZ,    16
    .equ OFW_TREE_MAGIC, 0x4F465754     ! "OFWT"
    .equ OFW_TREE_PA,    0x1FFF0050000
    .equ OFW_SRAM_PA,    0x1FFF0070000

    .align 8
cif_dispatch:
cif_pc_ref:
    rd      %pc, %o4
    ba,a    cif_disp_body
    .align 8
cif_sram_pa:
    .xword  OFW_SRAM_PA                 ! [%o4 + 8]  = 0x1FFF0070000
cif_tree_rel:
    .xword  OFW_TREE_PA - cif_pc_ref    ! [%o4 + 16] = tree_base - cif_pc_ref

cif_disp_body:
    ! Activate native ASM CIF when enabled (0x2020, set by rom_reset on all 6 boards).
    ! Sign-extend the negative 32-bit offset in 64-bit mode (AM=0).
    set     cif_asm_enable - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    lduw    [%o4 + %o5], %o5
    cmp     %o5, 1
    bne     cif_fallback
    nop

    ! Load service name pointer from args[0] (8-byte cell, 64-bit NULL check)
    ldx     [%o0 + 0], %o1
    brz     %o1, cif_fallback
    nop

    ! Table-driven CIF service lookup (16-byte entries:
    !   +0: svc_name_off (rel to cif_pc_ref; 0 = end)
    !   +4: handler_off  (rel to cif_pc_ref)
    !   +8: min_nargs
    !  +12: min_nrets)
    set     cif_svc_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2            ! %o2 = current table entry
cif_svc_loop:
    lduw    [%o2 + 0], %o5           ! svc_name_off (0 = end of table)
    brz     %o5, cif_fallback
    nop
    add     %o4, %o5, %o5            ! %o5 = ROM service name string
    mov     %o1, %o3                 ! %o3 = guest service name cursor
cif_svc_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_svc_next
    nop
    brz     %g1, cif_svc_hit
    nop
    add     %o3, 1, %o3
    ba      cif_svc_cmp
    add     %o5, 1, %o5
cif_svc_next:
    ldx     [%o0 + 0], %o1           ! restore guest svc name ptr
    ba      cif_svc_loop
    add     %o2, 16, %o2
cif_svc_hit:
    ! Centralized min_nargs / min_nrets enforcement
    ldx     [%o0 + 8], %o5           ! nargs
    lduw    [%o2 + 8], %g1           ! min_nargs
    cmp     %o5, %g1
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets
    lduw    [%o2 + 12], %g1          ! min_nrets
    cmp     %o5, %g1
    bl      %xcc, cif_fallback
    nop
    lduw    [%o2 + 4], %o5           ! handler_off (positive, rel to cif_pc_ref)
    jmpl    [%o4 + %o5], %g0
    nop

! ==================== peer(phandle) ====================
cif_do_peer:
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5           ! magic
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    brnz    %o2, cif_peer_lookup
    nop
    set     OFW_PH_BASE, %o3
    stx     %o3, [%o0 + 32]          ! peer(0) = root phandle
    retl
    clr     %o0
cif_peer_lookup:
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2            ! id = phandle - 0xF0000000
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2              ! id * 32
    add     %o5, %o2, %o5
    lduw    [%o5 + 12], %o3          ! peer_phandle
    stx     %o3, [%o0 + 32]
    retl
    clr     %o0

! ==================== child(phandle) ====================
cif_do_child:
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    ldx     [%o0 + 24], %o2
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 8], %o3           ! child_phandle
    stx     %o3, [%o0 + 32]
    retl
    clr     %o0

! ==================== parent(phandle) ====================
cif_do_parent:
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    ldx     [%o0 + 24], %o2
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 4], %o3           ! parent_phandle
    stx     %o3, [%o0 + 32]
    retl
    clr     %o0

! ==================== finddevice(path) ====================
cif_do_finddev:
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    ldx     [%o0 + 24], %o1          ! %o1 = path ptr
    brz     %o1, cif_fallback
    nop
    ldub    [%o1], %o5
    cmp     %o5, 0x2F                ! '/'
    bne     cif_find_alias
    nop
    ! Scan serialized board node table (nodes_off, nodes_bytes)
    lduw    [%o4 + 20], %o5          ! nodes_bytes
    brz     %o5, cif_fallback
    nop
    lduw    [%o4 + 8], %o2           ! nodes_off
    add     %o4, %o2, %o2            ! %o2 = current node entry
cif_fd_loop:
    lduw    [%o2 + 20], %o5          ! path_off (relative to tree_base)
    add     %o4, %o5, %o5            ! %o5 = node->path string
    mov     %o1, %o3                 ! %o3 = guest path cursor
cif_fd_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_fd_next
    nop
    brz     %g1, cif_fd_found
    nop
    add     %o3, 1, %o3
    ba      cif_fd_cmp
    add     %o5, 1, %o5
cif_fd_next:
    ldx     [%o0 + 24], %o1          ! restore guest path ptr
    add     %o2, OFW_NODE_SZ, %o2
    lduw    [%o4 + 8], %o5           ! nodes_off
    lduw    [%o4 + 20], %g1          ! nodes_bytes
    add     %o5, %g1, %o5
    add     %o4, %o5, %o5
    cmp     %o2, %o5
    blu     %xcc, cif_fd_loop
    nop
    ! Not an exact static match (e.g. :slice or @unit suffix) -> host fallback
    ba,a    cif_fallback
cif_fd_found:
    lduw    [%o2 + 0], %o3           ! node->phandle
    stx     %o3, [%o0 + 32]
    retl
    clr     %o0

cif_find_alias:
    ! Scan serialized board alias table (aliases_off, aliases_bytes, 8 B each)
    lduw    [%o4 + 24], %o5          ! aliases_bytes
    brz     %o5, cif_fallback
    nop
    lduw    [%o4 + 16], %o2          ! aliases_off
    add     %o4, %o2, %o2
cif_al_loop:
    lduw    [%o2 + 0], %o5           ! alias_name_off
    add     %o4, %o5, %o5
    mov     %o1, %o3
cif_al_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_al_next
    nop
    brz     %g1, cif_al_found
    nop
    add     %o3, 1, %o3
    ba      cif_al_cmp
    add     %o5, 1, %o5
cif_al_next:
    ldx     [%o0 + 24], %o1
    add     %o2, 8, %o2
    lduw    [%o4 + 16], %o5          ! aliases_off
    lduw    [%o4 + 24], %g1          ! aliases_bytes
    add     %o5, %g1, %o5
    add     %o4, %o5, %o5
    cmp     %o2, %o5
    blu     %xcc, cif_al_loop
    nop
    ba,a    cif_fallback
cif_al_found:
    lduw    [%o2 + 4], %o3           ! target_phandle
    stx     %o3, [%o0 + 32]
    retl
    clr     %o0

! ==================== package-to-path(phandle, buf, buflen) ====================
cif_do_pkg2path:
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 20], %o2          ! path_off
    add     %o4, %o2, %o2            ! %o2 = src path ptr
    ldx     [%o0 + 32], %o1          ! %o1 = dst buf
    ldx     [%o0 + 40], %o3          ! %o3 = buflen
    clr     %o5                      ! %o5 = index/length
cif_p2p_loop:
    ldub    [%o2 + %o5], %g1
    cmp     %o5, %o3
    bgeu    %xcc, cif_p2p_skip_store
    nop
    stb     %g1, [%o1 + %o5]
cif_p2p_skip_store:
    brz     %g1, cif_p2p_done
    nop
    ba      cif_p2p_loop
    add     %o5, 1, %o5
cif_p2p_done:
    stx     %o5, [%o0 + 48]          ! ret[0] = length excluding NUL
    retl
    clr     %o0

! ==================== getproplen(phandle, name) ====================
cif_do_getproplen:
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    cmp     %o2, 64
    bgeu    %xcc, cif_fallback
    nop
    ! Fall back if node was mutated via setprop (64-bit dirty mask)
    set     cif_dirty_mask - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    ldx     [%o4 + %o5], %o5
    mov     1, %g1
    sllx    %g1, %o2, %g1
    andcc   %o5, %g1, %g0
    bne     %xcc, cif_fallback
    nop
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %o3          ! nprops (0 = dynamic host fallback)
    brz     %o3, cif_fallback
    nop
    ldx     [%o0 + 32], %o1          ! a[1] = name ptr
    brz     %o1, cif_gpl_notfound
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    add     %o4, %o2, %o2            ! %o2 = current prop entry
    ! O4: compute 32-bit FNV-1a hash of guest property name once into %o3
    set     0x811c9dc5, %o3
    srl     %o3, 0, %o3
    set     0x01000193, %o5
    srl     %o5, 0, %o5
1:
    ldub    [%o1], %g1
    brz     %g1, cif_gpl_loop
    add     %o1, 1, %o1
    xor     %o3, %g1, %o3
    mulx    %o3, %o5, %o3
    ba      1b
    srl     %o3, 0, %o3
cif_gpl_loop:
    lduw    [%o2 + 0], %o5           ! prop->name_off (0 = end sentinel)
    brz     %o5, cif_gpl_notfound
    nop
    lduw    [%o2 + 12], %g1          ! O4: precomputed FNV-1a hash
    cmp     %g1, %o3
    bne     %xcc, cif_gpl_next
    nop
    add     %o4, %o5, %o5            ! %o5 = ROM prop name string
    ldx     [%o0 + 32], %o1          ! %o1 = guest prop name cursor
cif_gpl_cmp:
    ldub    [%o1], %g1
    ldub    [%o5], %o3
    cmp     %g1, %o3
    bne     cif_gpl_collision
    nop
    brz     %g1, cif_gpl_found
    nop
    add     %o1, 1, %o1
    ba      cif_gpl_cmp
    add     %o5, 1, %o5
cif_gpl_collision:
    lduw    [%o2 + 12], %o3          ! restore target hash on rare collision
cif_gpl_next:
    ba      cif_gpl_loop
    add     %o2, OFW_PROP_SZ, %o2
cif_gpl_found:
    lduw    [%o2 + 8], %o3           ! val_len
    stx     %o3, [%o0 + 40]          ! ret[0]
    retl
    clr     %o0
cif_gpl_notfound:
    mov     -1, %o3
    stx     %o3, [%o0 + 40]
    retl
    clr     %o0

! ==================== getprop(phandle, name, buf, buflen) ====================
cif_do_getprop:
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    cmp     %o2, 64
    bgeu    %xcc, cif_fallback
    nop
    set     cif_dirty_mask - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    ldx     [%o4 + %o5], %o5
    mov     1, %g1
    sllx    %g1, %o2, %g1
    andcc   %o5, %g1, %g0
    bne     %xcc, cif_fallback
    nop
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %o3          ! nprops
    brz     %o3, cif_fallback
    nop
    ldx     [%o0 + 32], %o1          ! a[1] = name ptr
    brz     %o1, cif_gp_notfound
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    add     %o4, %o2, %o2            ! %o2 = current prop entry
    ! O4: compute 32-bit FNV-1a hash of guest property name once into %o3
    set     0x811c9dc5, %o3
    srl     %o3, 0, %o3
    set     0x01000193, %o5
    srl     %o5, 0, %o5
1:
    ldub    [%o1], %g1
    brz     %g1, cif_gp_loop
    add     %o1, 1, %o1
    xor     %o3, %g1, %o3
    mulx    %o3, %o5, %o3
    ba      1b
    srl     %o3, 0, %o3
cif_gp_loop:
    lduw    [%o2 + 0], %o5           ! prop->name_off (0 = end sentinel)
    brz     %o5, cif_gp_notfound
    nop
    lduw    [%o2 + 12], %g1          ! O4: precomputed FNV-1a hash
    cmp     %g1, %o3
    bne     %xcc, cif_gp_next
    nop
    add     %o4, %o5, %o5
    ldx     [%o0 + 32], %o1
cif_gp_cmp:
    ldub    [%o1], %g1
    ldub    [%o5], %o3
    cmp     %g1, %o3
    bne     cif_gp_collision
    nop
    brz     %g1, cif_gp_found
    nop
    add     %o1, 1, %o1
    ba      cif_gp_cmp
    add     %o5, 1, %o5
cif_gp_collision:
    lduw    [%o2 + 12], %o3          ! restore target hash on rare collision
cif_gp_next:
    ba      cif_gp_loop
    add     %o2, OFW_PROP_SZ, %o2
cif_gp_found:
    lduw    [%o2 + 8], %o5           ! %o5 = val_len
    stx     %o5, [%o0 + 56]          ! ret[0] = full val_len
    brz     %o5, cif_gp_done
    nop
    ldx     [%o0 + 48], %o3          ! %o3 = buflen (uint32-clamped per IEEE 1275)
    srlx    %o3, 32, %g1
    brnz    %g1, cif_gp_have_len     ! buflen >= 4 GiB -> copy full val_len
    nop
    cmp     %o3, %o5
    bgeu    %xcc, cif_gp_have_len
    nop
    mov     %o3, %o5                 ! cpy = min(val_len, buflen)
cif_gp_have_len:
    brz     %o5, cif_gp_done
    nop
    lduw    [%o2 + 4], %o1           ! val_off
    add     %o4, %o1, %o1            ! %o1 = src value ptr
    ldx     [%o0 + 40], %o2          ! %o2 = dst buf
    clr     %o3                      ! %o3 = byte index
    ! O5: 8-byte aligned ldx/stx fast-path when cpy >= 8 and ((src|dst)&7) == 0
    or      %o1, %o2, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, cif_gp_copy
    nop
    andn    %o5, 7, %o4              ! %o4 = cpy & ~7
    brz     %o4, cif_gp_copy
    nop
cif_gp_copy8:
    ldx     [%o1 + %o3], %g1
    stx     %g1, [%o2 + %o3]
    add     %o3, 8, %o3
    cmp     %o3, %o4
    blu     %xcc, cif_gp_copy8
    nop
    cmp     %o3, %o5
    bgeu    %xcc, cif_gp_done
    nop
cif_gp_copy:
    ldub    [%o1 + %o3], %g1
    stb     %g1, [%o2 + %o3]
    add     %o3, 1, %o3
    cmp     %o3, %o5
    blu     %xcc, cif_gp_copy
    nop
cif_gp_done:
    retl
    clr     %o0
cif_gp_notfound:
    mov     -1, %o3
    stx     %o3, [%o0 + 56]
    retl
    clr     %o0

! ==================== nextprop(phandle, prev, buf) ====================
! [IEEE1275] returns 1 (next written), 0 (end of list), or -1 (prev not found).
cif_do_nextprop:
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    cmp     %o2, 64
    bgeu    %xcc, cif_fallback
    nop
    set     cif_dirty_mask - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    ldx     [%o4 + %o5], %o5
    mov     1, %g1
    sllx    %g1, %o2, %g1
    andcc   %o5, %g1, %g0
    bne     %xcc, cif_fallback
    nop
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %o3          ! nprops
    brz     %o3, cif_fallback
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    add     %o4, %o2, %o2            ! %o2 = props[0]
    ldx     [%o0 + 32], %o1          ! a[1] = prev ptr
    brz     %o1, cif_np_emit         ! prev == NULL -> return first property
    nop
    ldub    [%o1], %g1
    brz     %g1, cif_np_emit         ! prev == "" -> return first property
    nop
    ! O4: compute 32-bit FNV-1a hash of prev name once into %o3
    set     0x811c9dc5, %o3
    srl     %o3, 0, %o3
    set     0x01000193, %o5
    srl     %o5, 0, %o5
1:
    ldub    [%o1], %g1
    brz     %g1, cif_np_loop
    add     %o1, 1, %o1
    xor     %o3, %g1, %o3
    mulx    %o3, %o5, %o3
    ba      1b
    srl     %o3, 0, %o3
cif_np_loop:
    lduw    [%o2 + 0], %o5           ! prop->name_off (0 = end sentinel -> prev not found)
    brz     %o5, cif_np_bad
    nop
    lduw    [%o2 + 12], %g1          ! O4: precomputed FNV-1a hash
    cmp     %g1, %o3
    bne     %xcc, cif_np_next
    nop
    add     %o4, %o5, %o5
    ldx     [%o0 + 32], %o1
cif_np_cmp:
    ldub    [%o1], %g1
    ldub    [%o5], %o3
    cmp     %g1, %o3
    bne     cif_np_collision
    nop
    brz     %g1, cif_np_matched
    nop
    add     %o1, 1, %o1
    ba      cif_np_cmp
    add     %o5, 1, %o5
cif_np_collision:
    lduw    [%o2 + 12], %o3          ! restore target hash on rare collision
cif_np_next:
    ba      cif_np_loop
    add     %o2, OFW_PROP_SZ, %o2
cif_np_matched:
    add     %o2, OFW_PROP_SZ, %o2    ! advance to next property entry
cif_np_emit:
    lduw    [%o2 + 0], %o5           ! next->name_off (0 = no more properties)
    brz     %o5, cif_np_end
    nop
    add     %o4, %o5, %o1            ! %o1 = src name string
    ldx     [%o0 + 40], %o2          ! %o2 = dst buf
    clr     %o3
cif_np_copy:
    ldub    [%o1 + %o3], %g1
    stb     %g1, [%o2 + %o3]
    brz     %g1, cif_np_copied
    nop
    ba      cif_np_copy
    add     %o3, 1, %o3
cif_np_copied:
    mov     1, %o3
    stx     %o3, [%o0 + 48]          ! ret[0] = 1 (next property written)
    retl
    clr     %o0
cif_np_end:
    stx     %g0, [%o0 + 48]          ! ret[0] = 0 (end of property list)
    retl
    clr     %o0
cif_np_bad:
    mov     -1, %o3
    stx     %o3, [%o0 + 48]          ! ret[0] = -1 (prev not found)
    retl
    clr     %o0

! ==================== test(name) / test-method(ph, method) / set-symbol-lookup ====================
cif_do_test:
    stx     %g0, [%o0 + 32]          ! ret[0] = 0 (service supported)
    retl
    clr     %o0

cif_do_test_method:
    stx     %g0, [%o0 + 40]          ! ret[0] = 0 (method supported)
    retl
    clr     %o0

cif_do_noop:
    retl
    clr     %o0

! ==================== canon(dev, buf, buflen) ====================
cif_do_canon:
    ldx     [%o0 + 24], %o2          ! %o2 = dev path src
    brz     %o2, cif_canon_err
    nop
    ldx     [%o0 + 32], %o1          ! %o1 = dst buf
    ldx     [%o0 + 40], %o3          ! %o3 = buflen
    clr     %o5
cif_canon_loop:
    ldub    [%o2 + %o5], %g1
    cmp     %o5, %o3
    bgeu    %xcc, cif_canon_skip
    nop
    stb     %g1, [%o1 + %o5]
cif_canon_skip:
    brz     %g1, cif_canon_done
    nop
    ba      cif_canon_loop
    add     %o5, 1, %o5
cif_canon_done:
    stx     %o5, [%o0 + 48]          ! ret[0] = length excluding NUL
    retl
    clr     %o0
cif_canon_err:
    mov     -1, %o3
    stx     %o3, [%o0 + 48]
    retl
    clr     %o0

! ==================== milliseconds() ====================
! Reads board clock kHz from SRAM header (+0x34) and masks TICK.NPT (bit 63).
cif_do_millis:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x34, %g1
    lduwa   [%o5 + %g1] 0x14, %o3    ! OF_SRAM_CLOCK_KHZ
    brnz    %o3, 1f
    nop
    set     333000, %o3
1:
    rd      %tick, %o2
    sllx    %o2, 1, %o2              ! clear TICK.NPT (bit 63)
    srlx    %o2, 1, %o2
    udivx   %o2, %o3, %o2
    stx     %o2, [%o0 + 24]          ! ret[0] (nargs == 0)
    retl
    clr     %o0

! ==================== SUNW,set-trap-table(tba) ====================
cif_do_set_tt:
    ldx     [%o0 + 24], %o2          ! a[0] = tba (wrpr masks [14:0])
    wrpr    %o2, 0, %tba
    retl
    clr     %o0

! ==================== SUNW,itlb-load(idx, tte, va) ====================
cif_do_itlb_load:
    ldx     [%o0 + 24], %o1          ! a[0] = idx
    ldx     [%o0 + 32], %o2          ! a[1] = tte
    ldx     [%o0 + 40], %o3          ! a[2] = va
    srlx    %o3, 13, %o3             ! va & ~0x1FFF (ctx=0)
    sllx    %o3, 13, %o3
    mov     0x30, %o5                ! IMMU TLB_TAG_ACCESS reg
    stxa    %o3, [%o5] 0x50          ! ASI_IMMU
    sllx    %o1, 3, %o1              ! idx << 3
    stxa    %o2, [%o1] 0x55          ! ASI_ITLB_DATA_ACCESS
    membar  #Sync                    ! [US2I] synchronize MMU write
    retl
    clr     %o0

! ==================== SUNW,dtlb-load(idx, tte, va) ====================
cif_do_dtlb_load:
    ldx     [%o0 + 24], %o1          ! a[0] = idx
    ldx     [%o0 + 32], %o2          ! a[1] = tte
    ldx     [%o0 + 40], %o3          ! a[2] = va
    srlx    %o3, 13, %o3             ! va & ~0x1FFF (ctx=0)
    sllx    %o3, 13, %o3
    mov     0x30, %o5                ! DMMU TLB_TAG_ACCESS reg
    stxa    %o3, [%o5] 0x58          ! ASI_DMMU
    sllx    %o1, 3, %o1              ! idx << 3
    stxa    %o2, [%o1] 0x5D          ! ASI_DTLB_DATA_ACCESS
    membar  #Sync                    ! [US2I] synchronize MMU write
    retl
    clr     %o0

! ==================== instance-to-package(ihandle) ====================
cif_do_inst2pkg:
    ldx     [%o0 + 24], %o2          ! a[0] = ihandle
    srl     %o2, 0, %o2              ! zero-extend 32-bit cell
    set     OFW_IH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! idx = ih - OF_IH_BASE
    cmp     %o2, 32
    bgeu    %xcc, cif_i2p_err
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    add     %o5, 0x100, %o5          ! OF_SRAM_IHANDLES (32 B stride)
    sllx    %o2, 5, %o2              ! idx * 32
    add     %o5, %o2, %o5
    lduwa   [%o5] 0x14, %o3          ! used
    brz     %o3, cif_i2p_err
    nop
    mov     4, %g1
    lduwa   [%o5 + %g1] 0x14, %o3    ! phandle
    ldx     [%o0 + 8], %o2           ! ret_va = args + 24 + nargs*8
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o3, [%o0 + %o2]
    retl
    clr     %o0
cif_i2p_err:
    mov     -1, %o3
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o3, [%o0 + %o2]
    retl
    clr     %o0

! ==================== instance-to-path(ihandle, buf, buflen) ====================
cif_do_inst2path:
    ldx     [%o0 + 24], %o2          ! a[0] = ihandle
    srl     %o2, 0, %o2
    set     OFW_IH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! idx = ih - OF_IH_BASE
    cmp     %o2, 32
    bgeu    %xcc, cif_i2p_err
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    add     %o5, 0x100, %o5          ! OF_SRAM_IHANDLES (32 B stride)
    sllx    %o2, 5, %o2              ! idx * 32
    add     %o5, %o2, %o5
    lduwa   [%o5] 0x14, %o3          ! used
    brz     %o3, cif_i2p_err
    nop
    mov     4, %g1
    lduwa   [%o5 + %g1] 0x14, %o2    ! phandle
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fallback
    nop
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! id = phandle - OFW_PH_BASE
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_fallback
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2              ! id * 32
    add     %o5, %o2, %o5
    lduw    [%o5 + 16], %o2          ! inst_path_off (includes :a on SBus zs stdout)
    add     %o4, %o2, %o2            ! %o2 = src path ptr
    ldx     [%o0 + 32], %o1          ! %o1 = dst buf
    ldx     [%o0 + 40], %o3          ! %o3 = buflen
    ba      cif_p2p_loop
    clr     %o5                      ! %o5 = index/length

! ==================== interpret(cmd_str, ...) ====================
! Natively handles IEEE 1275 Forth words used by NetBSD/sparc64 ofwboot:
!   "my-self", "to my-self", "depth", "my-unit depth"
! And Solaris 10/11 kmem64 va>tte-data constant installation:
!   "h# <hex> constant kmem64-base h# <hex> constant kmem64-end
!    h# <hex> constant kmem64-pagemask h# <hex> constant kmem64-template"
! Always guards ret[0] (catch) against nrets == 0.
cif_do_interpret:
    ldx     [%o0 + 24], %o1          ! a[0] = cmd_str ptr
    brz     %o1, cif_fallback
    nop
    ! Fast check: scan for "h# " and try kmem64 Forth constant parser
cif_k64_scan:
    ldub    [%o1], %g1
    brz     %g1, cif_in_tbl_start    ! no "h# " -> check normal Forth words
    nop
    cmp     %g1, 0x68                ! 'h'
    bne     %xcc, cif_k64_scan_next
    nop
    ldub    [%o1 + 1], %g1
    cmp     %g1, 0x23                ! '#'
    bne     %xcc, cif_k64_scan_next
    nop
    ldub    [%o1 + 2], %g1
    cmp     %g1, 0x20                ! ' '
    be      %xcc, cif_k64_try
    nop
cif_k64_scan_next:
    ba      cif_k64_scan
    add     %o1, 1, %o1

cif_k64_try:
    ! %o1 points at "h# <kbase> constant kmem64-base ..."
    ! Parse 4 clauses sequentially, stashing values in SRAM tmp +0x80..+0x98.
    ! %o2 = clause index (0..3), %o3 = parsed uint64, %o5 = temp / table ptr
    clr     %o2                      ! clause = 0
cif_k64_clause:
    ! Skip whitespace
1:
    ldub    [%o1], %g1
    cmp     %g1, 0x20
    be      %xcc, 2f
    nop
    cmp     %g1, 0x09
    be      %xcc, 2f
    nop
    cmp     %g1, 0x0A
    be      %xcc, 2f
    nop
    cmp     %g1, 0x0D
    bne     %xcc, 3f
    nop
2:
    ba      1b
    add     %o1, 1, %o1
3:
    ! Expect "h# "
    ldub    [%o1], %g1
    cmp     %g1, 0x68                ! 'h'
    bne     %xcc, cif_in_tbl_start
    nop
    ldub    [%o1 + 1], %g1
    cmp     %g1, 0x23                ! '#'
    bne     %xcc, cif_in_tbl_start
    nop
    ldub    [%o1 + 2], %g1
    cmp     %g1, 0x20                ! ' '
    bne     %xcc, cif_in_tbl_start
    nop
    add     %o1, 3, %o1
    ! Parse hex digits -> %o3 (at least 1 digit required)
    clr     %o3
    clr     %o5                      ! digit count
4:
    ldub    [%o1], %g1
    cmp     %g1, 0x30                ! '0'
    blu     %xcc, 7f
    nop
    cmp     %g1, 0x39                ! '9'
    bgu     %xcc, 5f
    nop
    sub     %g1, 0x30, %g1
    ba      6f
    nop
5:
    or      %g1, 0x20, %g1           ! tolower
    cmp     %g1, 0x61                ! 'a'
    blu     %xcc, 7f
    nop
    cmp     %g1, 0x66                ! 'f'
    bgu     %xcc, 7f
    nop
    sub     %g1, 0x57, %g1           ! 'a' -> 10
6:
    sllx    %o3, 4, %o3
    or      %o3, %g1, %o3
    add     %o5, 1, %o5
    ba      4b
    add     %o1, 1, %o1
7:
    brz     %o5, cif_in_tbl_start    ! zero hex digits -> mismatch
    nop
    ! Stash %o3 in SRAM tmp: +0x80 + clause * 8
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    sllx    %o2, 3, %g1
    add     %g1, 0x80, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    ! Skip whitespace before "constant kmem64-..."
8:
    ldub    [%o1], %g1
    cmp     %g1, 0x20
    be      %xcc, 9f
    nop
    cmp     %g1, 0x09
    be      %xcc, 9f
    nop
    cmp     %g1, 0x0A
    be      %xcc, 9f
    nop
    cmp     %g1, 0x0D
    bne     %xcc, cif_k64_expect
    nop
9:
    ba      8b
    add     %o1, 1, %o1
cif_k64_expect:
    ! Look up expected clause keyword string in cif_k64_kw_table[clause]
    set     cif_k64_kw_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 2, %g1
    lduw    [%o5 + %g1], %o5
    add     %o4, %o5, %o5            ! %o5 = expected keyword string
cif_k64_kw_cmp:
    ldub    [%o5], %g1
    brz     %g1, cif_k64_kw_ok
    nop
    ldub    [%o1], %o3
    cmp     %o3, %g1
    bne     %xcc, cif_in_tbl_start
    nop
    add     %o1, 1, %o1
    ba      cif_k64_kw_cmp
    add     %o5, 1, %o5
cif_k64_kw_ok:
    add     %o2, 1, %o2
    cmp     %o2, 4
    blu     %xcc, cif_k64_clause
    nop
    ! All 4 clauses matched! Commit SRAM +0x80..+0x98 -> OF_SRAM_KMEM64_* (+0x10..+0x28)
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x80, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    mov     0x10, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     0x88, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    mov     0x18, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     0x90, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    mov     0x20, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     0x98, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    mov     0x28, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    ! Return catch = 0 if nrets >= 1
    ldx     [%o0 + 16], %o3
    cmp     %o3, 1
    bl      %xcc, cif_k64_done
    nop
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %g0, [%o0 + %o2]
cif_k64_done:
    retl
    clr     %o0

cif_in_tbl_start:
    ldx     [%o0 + 24], %o1          ! restore a[0] = cmd_str ptr
    set     cif_interp_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2
cif_in_loop:
    lduw    [%o2 + 0], %o5           ! cmd_name_off (rel to cif_pc_ref; 0 = end)
    brz     %o5, cif_fallback
    nop
    add     %o4, %o5, %o5
    mov     %o1, %o3
cif_in_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_in_next
    nop
    brz     %g1, cif_in_hit
    nop
    add     %o3, 1, %o3
    ba      cif_in_cmp
    add     %o5, 1, %o5
cif_in_next:
    ldx     [%o0 + 24], %o1
    ba      cif_in_loop
    add     %o2, 8, %o2
cif_in_hit:
    lduw    [%o2 + 4], %o5           ! handler_off (rel to cif_pc_ref)
    jmpl    [%o4 + %o5], %g0
    nop

cif_interp_myself:
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    ldx     [%o0 + 16], %o3          ! %o3 = nrets
    cmp     %o3, 1
    bl      %xcc, cif_in_done
    nop
    stx     %g0, [%o2 + 0]           ! catch = 0
    cmp     %o3, 2
    bl      %xcc, cif_in_done
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! of_myself
    stx     %o1, [%o2 + 8]
cif_in_done:
    retl
    clr     %o0

cif_interp_to_myself:
    ldx     [%o0 + 8], %o1           ! %o1 = nargs
    sllx    %o1, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    ldx     [%o0 + 16], %o3          ! %o3 = nrets
    cmp     %o3, 1
    bl      %xcc, cif_in_tm_store
    nop
    stx     %g0, [%o2 + 0]           ! catch = 0
cif_in_tm_store:
    cmp     %o1, 2
    bl      %xcc, cif_in_done
    nop
    ldx     [%o0 + 32], %o1          ! a[1] = new my-self ihandle
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     8, %g1
    stxa    %o1, [%o5 + %g1] 0x14    ! store of_myself
    retl
    clr     %o0

cif_interp_depth:
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    ldx     [%o0 + 16], %o3          ! %o3 = nrets
    cmp     %o3, 1
    bl      %xcc, cif_in_done
    nop
    stx     %g0, [%o2 + 0]           ! catch = 0
    cmp     %o3, 2
    bl      %xcc, cif_in_done
    nop
    stx     %g0, [%o2 + 8]           ! depth = 0
    retl
    clr     %o0

cif_interp_my_unit_depth:
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    ldx     [%o0 + 16], %o3          ! %o3 = nrets
    cmp     %o3, 1
    bl      %xcc, cif_in_done
    nop
    stx     %g0, [%o2 + 0]           ! catch = 0
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! %o1 = of_myself
    srl     %o1, 0, %o1
    set     OFW_IH_BASE, %g1
    srl     %g1, 0, %g1
    sub     %o1, %g1, %o1            ! idx = of_myself - OF_IH_BASE
    cmp     %o1, 32
    bgeu    %xcc, cif_mud_zero
    nop
    add     %o5, 0x100, %o5          ! OF_SRAM_IHANDLES (32 B stride)
    sllx    %o1, 5, %o1              ! idx * 32
    add     %o5, %o1, %o5
    lduwa   [%o5] 0x14, %g1          ! used
    brz     %g1, cif_mud_zero
    nop
    mov     8, %g1
    ldswa   [%o5 + %g1] 0x14, %o1    ! ide_unit (signed int32)
    brlz    %o1, cif_mud_zero
    nop
    ba,a    cif_mud_store
cif_mud_zero:
    clr     %o1                      ! target = 0
cif_mud_store:
    cmp     %o3, 2
    bl      %xcc, cif_in_done
    nop
    mov     2, %g1
    stx     %g1, [%o2 + 8]           ! depth = 2 (target, lun)
    cmp     %o3, 3
    bl      %xcc, cif_in_done
    nop
    stx     %o1, [%o2 + 16]          ! target = ide_unit
    cmp     %o3, 4
    bl      %xcc, cif_in_done
    nop
    stx     %g0, [%o2 + 24]          ! lun = 0
    retl
    clr     %o0

! ==================== call-method(method, ih, ...) ====================
! Guards catch result (ret[0]) against nrets == 0 (OpenBSD 8.0 stack canary).
! Natively handles: block-size, #blocks, #blocks64, SUNW,itlb-load,
!                   SUNW,dtlb-load, translate.
cif_do_call_method:
    ldx     [%o0 + 24], %o1          ! a[0] = method name ptr
    brz     %o1, cif_fallback
    nop
    set     cif_cm_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2
cif_cm_loop:
    lduw    [%o2 + 0], %o5
    brz     %o5, cif_fallback
    nop
    add     %o4, %o5, %o5
    mov     %o1, %o3
cif_cm_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_cm_next
    nop
    brz     %g1, cif_cm_hit
    nop
    add     %o3, 1, %o3
    ba      cif_cm_cmp
    add     %o5, 1, %o5
cif_cm_next:
    ldx     [%o0 + 24], %o1
    ba      cif_cm_loop
    add     %o2, 8, %o2
cif_cm_hit:
    lduw    [%o2 + 4], %o5
    jmpl    [%o4 + %o5], %g0
    nop

cif_cm_block_size:
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    ldx     [%o0 + 16], %o3          ! %o3 = nrets
    cmp     %o3, 1
    bl      %xcc, cif_cm_done
    nop
    stx     %g0, [%o2 + 0]           ! catch = 0
    cmp     %o3, 2
    bl      %xcc, cif_cm_done
    nop
    mov     512, %g1
    stx     %g1, [%o2 + 8]           ! block-size = 512
cif_cm_done:
    retl
    clr     %o0

! [IEEE1275] block device #blocks / #blocks64: returns 512-byte sector count for ih.
! Reads OF_SRAM_IHANDLES (+0x100, 32 B stride) and OF_SRAM_IDE_SECTS (+0x040).
cif_cm_nblocks:
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    ldx     [%o0 + 16], %o3          ! %o3 = nrets
    cmp     %o3, 1
    bl      %xcc, cif_cm_done
    nop
    stx     %g0, [%o2 + 0]           ! catch = 0
    cmp     %o3, 2
    bl      %xcc, cif_cm_done
    nop
    ldx     [%o0 + 32], %o1          ! a[1] = ihandle
    srl     %o1, 0, %o1
    set     OFW_IH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o1, %o5, %o1            ! idx = ih - OF_IH_BASE
    cmp     %o1, 32
    bgeu    %xcc, cif_cm_nb_zero
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    sllx    %o1, 5, %o1              ! idx * 32
    add     %o1, 0x100, %o1          ! OF_SRAM_IHANDLES + idx * 32
    lduwa   [%o5 + %o1] 0x14, %g1    ! used
    brz     %g1, cif_cm_nb_zero
    nop
    add     %o1, 8, %o1
    ldswa   [%o5 + %o1] 0x14, %o1    ! ide_unit (signed int32)
    brlz    %o1, cif_cm_nb_zero
    nop
    cmp     %o1, 4
    bge     %xcc, cif_cm_nb_zero
    nop
    sllx    %o1, 3, %o1              ! unit * 8
    add     %o1, 0x040, %o1          ! OF_SRAM_IDE_SECTS + unit * 8
    ldxa    [%o5 + %o1] 0x14, %g1    ! sector count (uint64)
    stx     %g1, [%o2 + 8]
    retl
    clr     %o0
cif_cm_nb_zero:
    stx     %g0, [%o2 + 8]
    retl
    clr     %o0

! call-method("SUNW,itlb-load", mmu_ih, va=a[2], tte=a[3], slot=a[4])
cif_cm_itlb_load:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 5
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 40], %o1          ! a[2] = va
    ldx     [%o0 + 48], %o3          ! a[3] = tte
    srlx    %o3, 61, %g1
    and     %g1, 3, %g1              ! sz_bits
    sllx    %g1, 1, %o5
    add     %g1, %o5, %g1
    add     %g1, 13, %g1             ! 13 + 3*sz_bits
    mov     1, %o5
    sllx    %o5, %g1, %o5
    sub     %o5, 1, %o5              ! mask = (1 << (13 + 3*sz_bits)) - 1
    andn    %o1, %o5, %o1            ! %o1 = base
    add     %o1, %o5, %o2            ! %o2 = end
    ! Hoist target slot offset (%o4 = (slot & 0x3F) << 3) outside the 64-slot scan
    ldx     [%o0 + 56], %o4
    and     %o4, 0x3F, %o4
    sllx    %o4, 3, %o4
    clr     %o3                      ! %o3 = i << 3
cif_cmi_scan:
    cmp     %o3, %o4
    be      %xcc, cif_cmi_next
    nop
    ldxa    [%o3] 0x55, %g1          ! ASI_ITLB_DATA_ACCESS
    brgez   %g1, cif_cmi_next        ! skip if V=0 (bit 63 clear)
    nop
    srlx    %g1, 61, %g1
    and     %g1, 3, %g1
    sllx    %g1, 1, %o5
    add     %g1, %o5, %g1
    add     %g1, 13, %g1
    mov     1, %o5
    sllx    %o5, %g1, %o5
    sub     %o5, 1, %g1              ! %g1 = emask
    ldxa    [%o3] 0x56, %o5          ! ASI_ITLB_TAG_READ
    andn    %o5, %g1, %o5            ! %o5 = ebase
    add     %o5, %g1, %g1            ! %g1 = eend
    cmp     %g1, %o1
    blu     %xcc, cif_cmi_next       ! eend < base
    nop
    cmp     %o5, %o2
    bgu     %xcc, cif_cmi_next       ! ebase > end
    nop
    stxa    %g0, [%o3] 0x55          ! invalidate overlapping iTLB entry
cif_cmi_next:
    add     %o3, 8, %o3
    cmp     %o3, 512
    blu     %xcc, cif_cmi_scan
    nop
    ! Load target iTLB slot (%o4 already holds (slot & 0x3F) << 3)
    ldx     [%o0 + 40], %o1          ! va
    srlx    %o1, 13, %o1
    sllx    %o1, 13, %o1
    mov     0x30, %o5
    stxa    %o1, [%o5] 0x50          ! ASI_IMMU TAG_ACCESS
    ldx     [%o0 + 48], %o2          ! tte
    stxa    %o2, [%o4] 0x55          ! ASI_ITLB_DATA_ACCESS
    membar  #Sync                    ! [US2I] synchronize MMU write
    ba,a    cif_cm_store_catch0

! call-method("SUNW,dtlb-load", mmu_ih, va=a[2], tte=a[3], slot=a[4])
cif_cm_dtlb_load:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 5
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 40], %o1          ! a[2] = va
    ldx     [%o0 + 48], %o3          ! a[3] = tte
    srlx    %o3, 61, %g1
    and     %g1, 3, %g1
    sllx    %g1, 1, %o5
    add     %g1, %o5, %g1
    add     %g1, 13, %g1
    mov     1, %o5
    sllx    %o5, %g1, %o5
    sub     %o5, 1, %o5
    andn    %o1, %o5, %o1            ! %o1 = base
    add     %o1, %o5, %o2            ! %o2 = end
    ! Hoist target slot offset (%o4 = (slot & 0x3F) << 3) outside the 64-slot scan
    ldx     [%o0 + 56], %o4
    and     %o4, 0x3F, %o4
    sllx    %o4, 3, %o4
    clr     %o3
cif_cmd_scan:
    cmp     %o3, %o4
    be      %xcc, cif_cmd_next
    nop
    ldxa    [%o3] 0x5D, %g1          ! ASI_DTLB_DATA_ACCESS
    brgez   %g1, cif_cmd_next
    nop
    srlx    %g1, 61, %g1
    and     %g1, 3, %g1
    sllx    %g1, 1, %o5
    add     %g1, %o5, %g1
    add     %g1, 13, %g1
    mov     1, %o5
    sllx    %o5, %g1, %o5
    sub     %o5, 1, %g1
    ldxa    [%o3] 0x5E, %o5          ! ASI_DTLB_TAG_READ
    andn    %o5, %g1, %o5
    add     %o5, %g1, %g1
    cmp     %g1, %o1
    blu     %xcc, cif_cmd_next
    nop
    cmp     %o5, %o2
    bgu     %xcc, cif_cmd_next
    nop
    stxa    %g0, [%o3] 0x5D          ! invalidate overlapping dTLB entry
cif_cmd_next:
    add     %o3, 8, %o3
    cmp     %o3, 512
    blu     %xcc, cif_cmd_scan
    nop
    ! Load target dTLB slot (%o4 already holds (slot & 0x3F) << 3)
    ldx     [%o0 + 40], %o1
    srlx    %o1, 13, %o1
    sllx    %o1, 13, %o1
    mov     0x30, %o5
    stxa    %o1, [%o5] 0x58          ! ASI_DMMU TAG_ACCESS
    ldx     [%o0 + 48], %o2
    stxa    %o2, [%o4] 0x5D          ! ASI_DTLB_DATA_ACCESS
    membar  #Sync                    ! [US2I] synchronize MMU write
cif_cm_store_catch0:
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, cif_cm_done
    nop
    ldx     [%o0 + 8], %o2           ! ret_va = args + 24 + nargs*8
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %g0, [%o0 + %o2]         ! catch = 0 (only when nrets >= 1)
    retl
    clr     %o0

! call-method("translate", mmu_ih, va=a[2]) -> catch, ok, tte_mode, pa_hi, pa_lo
cif_cm_translate:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 3
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o5
    cmp     %o5, 5
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 40], %o1          ! %o1 = va
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o3    ! %o3 = of_map_count
    brz     %o3, cif_cmt_kmem64
    nop
    sllx    %o3, 5, %o3
    add     %o4, 0x800, %o2          ! %o2 = &of_maps[0] (OF_SRAM_MAPS)
    add     %o2, %o3, %o3            ! %o3 = end
cif_cmt_loop:
    mov     16, %g1
    ldxa    [%o2 + %g1] 0x14, %o5    ! %o5 = entry.size
    brz     %o5, cif_cmt_next
    nop
    ldxa    [%o2] 0x14, %g1          ! %g1 = entry.va
    cmp     %o1, %g1
    blu     %xcc, cif_cmt_next
    nop
    sub     %o1, %g1, %g1            ! %g1 = va - entry.va
    cmp     %g1, %o5
    bgeu    %xcc, cif_cmt_next
    nop
    ! Matched of_maps entry at %o2! Compute pa, sz_bits, tte_mode.
    mov     8, %o3
    ldxa    [%o2 + %o3] 0x14, %o3    ! %o3 = entry.pa
    add     %o3, %g1, %o1            ! %o1 = pa = entry.pa + (va - entry.va)
    ! Determine sz_bits (0=8K, 1=64K, 2=512K, 3=4M) from entry.size (%o5) & (entry.va | entry.pa)
    ldxa    [%o2] 0x14, %g1          ! entry.va
    or      %g1, %o3, %o3            ! %o3 = entry.va | entry.pa
    clr     %o4                      ! %o4 = sz_bits = 0
    sethi   %hi(0x400000), %g1
    cmp     %o5, %g1
    blu     %xcc, cif_cmt_sz2
    nop
    sub     %g1, 1, %g1
    andcc   %o3, %g1, %g0
    bne     %xcc, cif_cmt_sz2
    nop
    ba      cif_cmt_sz_done
    mov     3, %o4
cif_cmt_sz2:
    sethi   %hi(0x80000), %g1
    cmp     %o5, %g1
    blu     %xcc, cif_cmt_sz1
    nop
    sub     %g1, 1, %g1
    andcc   %o3, %g1, %g0
    bne     %xcc, cif_cmt_sz1
    nop
    ba      cif_cmt_sz_done
    mov     2, %o4
cif_cmt_sz1:
    sethi   %hi(0x10000), %g1
    cmp     %o5, %g1
    blu     %xcc, cif_cmt_sz_done
    nop
    sub     %g1, 1, %g1
    andcc   %o3, %g1, %g0
    bne     %xcc, cif_cmt_sz_done
    nop
    mov     1, %o4
cif_cmt_sz_done:
    mov     24, %g1
    ldxa    [%o2 + %g1] 0x14, %o5    ! %o5 = entry.mode
    and     %o5, 0x3FF, %o5
    ! tte_mode = (1<<63) | (sz_bits<<61) | (pa & 0x000001FFFFFFE000) | (mode & 0x3FF)
    sllx    %o1, 23, %o3
    srlx    %o3, 36, %o3
    sllx    %o3, 13, %o3             ! pa & 0x000001FFFFFFE000
    or      %o3, %o5, %o3
    sllx    %o4, 61, %o4
    or      %o3, %o4, %o3
    mov     1, %g1
    sllx    %g1, 63, %g1
    ba      cif_cmt_ret_ok
    or      %o3, %g1, %o3            ! %o3 = tte_mode
cif_cmt_next:
    add     %o2, 32, %o2
    cmp     %o2, %o3
    blu     %xcc, cif_cmt_loop
    nop

cif_cmt_kmem64:
    ! Check Solaris kmem64 hook in scratch SRAM (%o4 = 0x1FFF0070000, %o1 = va)
    mov     0x10, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! %o2 = kmem64_base
    mov     0x18, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! %o3 = kmem64_end
    cmp     %o3, %o2
    bleu    %xcc, cif_fallback
    nop
    cmp     %o1, %o2
    blu     %xcc, cif_fallback
    nop
    cmp     %o1, %o3
    bgeu    %xcc, cif_fallback
    nop
    mov     0x20, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! %o5 = kmem64_pagemask
    and     %o1, %o5, %o3
    sub     %o3, %o2, %o3
    mov     0x28, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! %o2 = kmem64_template
    add     %o3, %o2, %o3            ! %o3 = tte (also valid tte_mode!)
    andn    %o1, %o5, %o2            ! %o2 = va & ~pagemask
    sllx    %o3, 23, %o1
    srlx    %o1, 36, %o1
    sllx    %o1, 13, %o1
    or      %o1, %o2, %o1            ! %o1 = pa

cif_cmt_ret_ok:
    ! %o1 = pa, %o3 = tte_mode; store catch=0, ok=-1, tte_mode, pa_hi, pa_lo
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    stx     %g0, [%o2 + 0]           ! catch = 0
    mov     -1, %g1
    stx     %g1, [%o2 + 8]           ! ok = -1 (true)
    stx     %o3, [%o2 + 16]          ! tte_mode
    srlx    %o1, 32, %o5
    stx     %o5, [%o2 + 24]          ! pa_hi
    srl     %o1, 0, %o5              ! zero-extend low 32 bits
    stx     %o5, [%o2 + 32]          ! pa_lo
    retl
    clr     %o0

cif_do_set_callback:
    ! [IEEE1275] set-callback(new-func) -> old-func (stored at OF_SRAM_CALLBACK +0x038)
    ldx     [%o0 + 24], %o1          ! a[0] = new callback
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x38, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! %o3 = old_cb
    stxa    %o1, [%o4 + %g1] 0x14    ! store new_cb
    ldx     [%o0 + 16], %o4          ! nrets
    cmp     %o4, 1
    bl      %xcc, cif_scb_done
    nop
    ldx     [%o0 + 8], %o5           ! nargs
    sllx    %o5, 3, %o5
    add     %o5, 24, %o5
    stx     %o3, [%o0 + %o5]         ! ret[0] = old_cb
cif_scb_done:
    retl
    clr     %o0

! ==================== close(ihandle) ====================
cif_do_close:
    ldx     [%o0 + 24], %o2          ! a[0] = ihandle
    srl     %o2, 0, %o2
    set     OFW_IH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! idx = ih - OF_IH_BASE
    cmp     %o2, 6                   ! OF_IH_DYN_START = 6
    blu     %xcc, cif_close_done
    nop
    cmp     %o2, 32                  ! OF_MAX_IHANDLES = 32
    bgeu    %xcc, cif_close_done
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    sllx    %o2, 5, %o2              ! idx * 32
    add     %o2, 0x100, %o2          ! OF_SRAM_IHANDLES + idx * 32
    stwa    %g0, [%o5 + %o2] 0x14    ! used = 0
cif_close_done:
    retl
    clr     %o0

! ==================== seek(ihandle, pos_hi, pos_lo) ====================
cif_do_seek:
    ldx     [%o0 + 24], %o2          ! a[0] = ihandle
    srl     %o2, 0, %o2
    set     OFW_IH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! idx = ih - OF_IH_BASE
    cmp     %o2, 32
    bgeu    %xcc, cif_seek_err
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    sllx    %o2, 5, %o2
    add     %o2, 0x100, %o2
    lduwa   [%o5 + %o2] 0x14, %g1    ! used
    brz     %g1, cif_seek_err
    nop
    ldx     [%o0 + 32], %o1          ! pos_hi
    ldx     [%o0 + 40], %o3          ! pos_lo
    sllx    %o1, 32, %o1
    srl     %o3, 0, %o3
    or      %o1, %o3, %o1
    add     %o2, 16, %o2             ! seek_pos offset (+16)
    stxa    %o1, [%o5 + %o2] 0x14
    stx     %g0, [%o0 + 48]          ! ret[0] = 0
    retl
    clr     %o0
cif_seek_err:
    mov     -1, %o3
    stx     %o3, [%o0 + 48]          ! ret[0] = -1
    retl
    clr     %o0

! ==================== call-method("map", ih, mode, size, virt, phys_hi, phys_lo) ====================
cif_cm_map:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 7
    bl      %xcc, cif_fallback
    nop
    ! Guard catch = 0 write against nrets == 0 (OpenBSD 8.0 stack canary)
    ldx     [%o0 + 16], %o3
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    sllx    %o5, 3, %o5
    add     %o5, 24, %o5
    stx     %g0, [%o0 + %o5]
1:
    ldx     [%o0 + 48], %o3          ! a[3] = size
    set     0x1FFF, %g1
    add     %o3, %g1, %o3
    andn    %o3, %g1, %o3            ! sz = page-aligned size
    brz     %o3, cif_cm_done
    nop
    ldx     [%o0 + 56], %o1          ! a[4] = virt
    andn    %o1, %g1, %o1            ! va = page-aligned va
    ldx     [%o0 + 64], %o2          ! a[5] = phys_hi
    ldx     [%o0 + 72], %o5          ! a[6] = phys_lo
    sllx    %o2, 32, %o2
    srl     %o5, 0, %o5
    or      %o2, %o5, %o2
    andn    %o2, %g1, %o2            ! pa = page-aligned pa
    ! Stash va (+0x80), pa (+0x88), sz (+0x90) in SRAM scratch
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x80, %g1
    stxa    %o1, [%o4 + %g1] 0x14
    mov     0x88, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    mov     0x90, %g1
    stxa    %o3, [%o4 + %g1] 0x14
    ! Default mode if 0 or -1: (pa >= mem_size) ? 0x0E : 0x36
    ldx     [%o0 + 40], %o5          ! a[2] = mode
    brz     %o5, cif_map_def_mode
    nop
    cmp     %o5, -1
    bne     %xcc, cif_map_mode_ok
    nop
cif_map_def_mode:
    ldxa    [%o4] 0x14, %g1          ! OF_SRAM_MEM_SIZE
    cmp     %o2, %g1
    bgeu    %xcc, 2f
    mov     0x0E, %o5
    mov     0x36, %o5
2:
    mov     0x98, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! stash mode
    ba      cif_map_pass1
    nop
cif_map_mode_ok:
    mov     0x98, %g1
    stxa    %o5, [%o4 + %g1] 0x14
cif_map_pass1:
    ! Pass 1: update existing entry matching (va, sz)
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! cnt = of_map_count
    brz     %o5, cif_map_pass2
    nop
    sllx    %o5, 5, %o5
    add     %o4, 0x800, %o2          ! cur = &of_maps[0]
    add     %o2, %o5, %o5            ! end
cif_map_p1_loop:
    mov     16, %g1
    ldxa    [%o2 + %g1] 0x14, %g1    ! entry.size
    brz     %g1, cif_map_p1_next
    nop
    cmp     %g1, %o3
    bne     %xcc, cif_map_p1_sup
    nop
    ldxa    [%o2] 0x14, %g1          ! entry.va
    cmp     %g1, %o1
    bne     %xcc, cif_map_p1_next
    nop
    ! Found exact (va, sz): update pa & mode
    mov     0x88, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    mov     8, %g1
    stxa    %o1, [%o2 + %g1] 0x14
    mov     0x98, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    mov     24, %g1
    stxa    %o1, [%o2 + %g1] 0x14
    ba,a    cif_map_demap
cif_map_p1_sup:
    ! Identical-PA superset (e.g. 4 MB nucleus): keep large mapping intact
    cmp     %g1, %o3                 ! entry.size >= sz?
    blu     %xcc, cif_map_p1_next
    nop
    ldxa    [%o2] 0x14, %g1          ! %g1 = mva
    cmp     %o1, %g1                 ! va >= mva?
    blu     %xcc, cif_map_p1_next
    nop
    sub     %o1, %g1, %g1            ! %g1 = va - mva
    add     %g1, %o3, %g1            ! %g1 = (va - mva) + sz
    mov     16, %o1
    ldxa    [%o2 + %o1] 0x14, %o1    ! %o1 = msz
    cmp     %g1, %o1                 ! (va - mva) + sz <= msz?
    bgu     %xcc, cif_map_p1_restore
    nop
    ! Check mpa + (va - mva) == pa
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! reload va
    ldxa    [%o2] 0x14, %g1          ! mva
    sub     %o1, %g1, %o1            ! va - mva
    mov     8, %g1
    ldxa    [%o2 + %g1] 0x14, %g1    ! mpa
    add     %g1, %o1, %o1            ! mpa + (va - mva)
    mov     0x88, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! pa
    cmp     %o1, %g1
    be      %xcc, cif_map_demap
    nop
cif_map_p1_restore:
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! restore %o1 = va
cif_map_p1_next:
    add     %o2, 32, %o2
    cmp     %o2, %o5
    blu     %xcc, cif_map_p1_loop
    nop
    ! Trim/split/clear any overlapping old mappings covering [va, va + sz)
    ! so of_maps[] never holds conflicting translations for the same VA.
    add     %o1, %o3, %o2            ! end = va + sz
    cmp     %o2, %o1
    bgeu    %xcc, 3f
    nop
    set     0x1FFF, %g1
    mov     -1, %o2
    andn    %o2, %g1, %o2
3:
    mov     0xB8, %g1
    stxa    %o2, [%o4 + %g1] 0x14    ! stash um_end
    mov     1, %o5
    mov     0xC8, %g1
    ba      cif_um_start
    stxa    %o5, [%o4 + %g1] 0x14    ! um_mode_flag = 1 (return to cif_map_pass2)
cif_map_pass2:
    mov     0x90, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! reload sz
    ! Pass 2: find first free slot in 0..1023
    add     %o4, 0x800, %o2          ! cur = &of_maps[0]
    clr     %o5                      ! idx = 0
cif_map_p2_loop:
    mov     16, %g1
    ldxa    [%o2 + %g1] 0x14, %g1    ! entry.size
    brz     %g1, cif_map_write_slot
    nop
    add     %o2, 32, %o2
    add     %o5, 1, %o5
    cmp     %o5, 1024
    blu     %xcc, cif_map_p2_loop
    nop
    ba,a    cif_cm_done              ! table full (1024)
cif_map_write_slot:
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! va
    stxa    %o1, [%o2] 0x14
    mov     0x88, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! pa
    mov     8, %g1
    stxa    %o1, [%o2 + %g1] 0x14
    mov     16, %g1
    stxa    %o3, [%o2 + %g1] 0x14
    mov     0x98, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! mode
    mov     24, %g1
    stxa    %o1, [%o2 + %g1] 0x14
    ! Bump of_map_count if idx + 1 > of_map_count
    add     %o5, 1, %o5
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o3
    cmp     %o5, %o3
    bleu    %xcc, cif_map_demap
    nop
    stwa    %o5, [%o4 + %g1] 0x14
cif_map_demap:
    ! Demap any overlapping ITLB/DTLB entries covering [va, va + sz)
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! %o1 = start
    mov     0x90, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! %o2 = sz
    add     %o1, %o2, %o2            ! %o2 = end
    sub     %o2, 1, %o2              ! inclusive end
    clr     %o3
cif_md_tlb_loop:
    ldxa    [%o3] 0x55, %g1          ! ITLB data
    brgez   %g1, cif_md_dtlb
    nop
    srlx    %g1, 61, %g1
    and     %g1, 3, %g1
    sllx    %g1, 1, %o5
    add     %g1, %o5, %g1
    add     %g1, 13, %g1
    mov     1, %o5
    sllx    %o5, %g1, %o5
    sub     %o5, 1, %g1
    ldxa    [%o3] 0x56, %o5          ! ITLB tag
    andn    %o5, %g1, %o5
    add     %o5, %g1, %g1
    cmp     %g1, %o1
    blu     %xcc, cif_md_dtlb
    nop
    cmp     %o5, %o2
    bgu     %xcc, cif_md_dtlb
    nop
    stxa    %g0, [%o3] 0x55
cif_md_dtlb:
    ldxa    [%o3] 0x5D, %g1          ! DTLB data
    brgez   %g1, cif_md_next
    nop
    srlx    %g1, 61, %g1
    and     %g1, 3, %g1
    sllx    %g1, 1, %o5
    add     %g1, %o5, %g1
    add     %g1, 13, %g1
    mov     1, %o5
    sllx    %o5, %g1, %o5
    sub     %o5, 1, %g1
    ldxa    [%o3] 0x5E, %o5          ! DTLB tag
    andn    %o5, %g1, %o5
    add     %o5, %g1, %g1
    cmp     %g1, %o1
    blu     %xcc, cif_md_next
    nop
    cmp     %o5, %o2
    bgu     %xcc, cif_md_next
    nop
    stxa    %g0, [%o3] 0x5D
cif_md_next:
    add     %o3, 8, %o3
    cmp     %o3, 512
    blu     %xcc, cif_md_tlb_loop
    nop
    membar  #Sync
    retl
    clr     %o0

! ==================== call-method("unmap", ih, size, virt) ====================
cif_cm_unmap:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 4
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o3
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    sllx    %o5, 3, %o5
    add     %o5, 24, %o5
    stx     %g0, [%o0 + %o5]
1:
    set     0x1FFF, %g1
    ldx     [%o0 + 40], %o2          ! a[2] = size
    add     %o2, %g1, %o2
    andn    %o2, %g1, %o2            ! sz = page-aligned
    brz     %o2, cif_cm_done
    nop
    ldx     [%o0 + 48], %o1          ! a[3] = virt
    andn    %o1, %g1, %o1            ! va
    add     %o1, %o2, %o2            ! end = va + sz
    cmp     %o2, %o1
    bgeu    %xcc, 2f
    nop
    mov     -1, %o2
    andn    %o2, %g1, %o2            ! saturate on wrap
2:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x80, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! stash va
    mov     0xB8, %g1
    stxa    %o2, [%o4 + %g1] 0x14    ! stash um_end
    mov     0xC8, %g1
    stxa    %g0, [%o4 + %g1] 0x14    ! um_mode_flag = 0 (unmap)
cif_um_start:
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! cnt = of_map_count
    brz     %o5, cif_um_finish
    nop
    sllx    %o5, 5, %o5
    add     %o4, 0x800, %o3          ! cur = &of_maps[0]
    add     %o3, %o5, %o5            ! loop_end
    mov     0xC0, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! stash um_loop_end
cif_um_loop:
    mov     16, %g1
    ldxa    [%o3 + %g1] 0x14, %o5    ! msz
    brz     %o5, cif_um_next
    nop
    ldxa    [%o3] 0x14, %o1          ! mva
    add     %o1, %o5, %o2            ! mend = mva + msz
    cmp     %o2, %o1
    bgeu    %xcc, 3f
    nop
    set     0x1FFF, %g1
    mov     -1, %o2
    andn    %o2, %g1, %o2
3:
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! va
    cmp     %o2, %o5
    bleu    %xcc, cif_um_next        ! mend <= va
    nop
    mov     0xB8, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! um_end
    cmp     %o1, %o5
    bgeu    %xcc, cif_um_next        ! mva >= end
    nop
    ! Overlap! Reload va
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! %o5 = va
    cmp     %o1, %o5
    blu     %xcc, cif_um_left_part
    nop
    ! mva >= va
    mov     0xB8, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! %o5 = end
    cmp     %o2, %o5
    bgu     %xcc, cif_um_trim_left
    nop
    ! Fully covered: clear size
    mov     16, %g1
    ba      cif_um_next
    stxa    %g0, [%o3 + %g1] 0x14
cif_um_trim_left:
    ! Left-trim: new_va=end, new_pa=mpa+(end-mva), new_sz=mend-end
    sub     %o5, %o1, %o1            ! end - mva
    mov     8, %g1
    ldxa    [%o3 + %g1] 0x14, %g1    ! mpa
    add     %g1, %o1, %g1            ! new_pa
    stxa    %o5, [%o3] 0x14          ! entry.va = end
    mov     8, %o1
    stxa    %g1, [%o3 + %o1] 0x14    ! entry.pa = new_pa
    sub     %o2, %o5, %o2            ! new_sz = mend - end
    mov     16, %g1
    ba      cif_um_next
    stxa    %o2, [%o3 + %g1] 0x14
cif_um_left_part:
    ! mva < va: trim left entry to size = va - mva
    sub     %o5, %o1, %g1            ! left_sz = va - mva
    mov     16, %o5
    stxa    %g1, [%o3 + %o5] 0x14
    ! Check if mend > end (split needed!)
    mov     0xB8, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! %o5 = end
    cmp     %o2, %o5
    bleu    %xcc, cif_um_next
    nop
    ! Split: stash right_pa (+0xA0), right_sz (+0xA8), mode (+0xB0)
    sub     %o2, %o5, %o2            ! right_sz = mend - end
    mov     0xA8, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    sub     %o5, %o1, %o1            ! end - mva
    mov     8, %g1
    ldxa    [%o3 + %g1] 0x14, %g1    ! mpa
    add     %g1, %o1, %g1            ! right_pa
    mov     0xA0, %o1
    stxa    %g1, [%o4 + %o1] 0x14
    mov     24, %g1
    ldxa    [%o3 + %g1] 0x14, %g1    ! mmode
    mov     0xB0, %o1
    stxa    %g1, [%o4 + %o1] 0x14
    ! Find a free slot in 0..1023 (using %o1, %o2, %o5; preserve %o3)
    add     %o4, 0x800, %o1
    clr     %o2
cif_um_free_loop:
    mov     16, %g1
    ldxa    [%o1 + %g1] 0x14, %g1
    brz     %g1, cif_um_free_found
    nop
    add     %o1, 32, %o1
    add     %o2, 1, %o2
    cmp     %o2, 1024
    blu     %xcc, cif_um_free_loop
    nop
    ba,a    cif_um_next
cif_um_free_found:
    mov     0xB8, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! right_va = end
    stxa    %o5, [%o1] 0x14
    mov     0xA0, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! right_pa
    mov     8, %g1
    stxa    %o5, [%o1 + %g1] 0x14
    mov     0xA8, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! right_sz
    mov     16, %g1
    stxa    %o5, [%o1 + %g1] 0x14
    mov     0xB0, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! mmode
    mov     24, %g1
    stxa    %o5, [%o1 + %g1] 0x14
    add     %o2, 1, %o2
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o5
    cmp     %o2, %o5
    bleu    %xcc, cif_um_next
    nop
    stwa    %o2, [%o4 + %g1] 0x14
cif_um_next:
    add     %o3, 32, %o3
    mov     0xC0, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! um_loop_end
    cmp     %o3, %o5
    blu     %xcc, cif_um_loop
    nop
cif_um_finish:
    mov     0xC8, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! um_mode_flag
    brnz    %o5, cif_map_pass2
    nop
cif_unmap_demap:
    ! Demap overlapping ITLB/DTLB entries for [va, end)
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! start
    mov     0xB8, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! end
    sub     %o2, 1, %o2              ! inclusive end
    clr     %o3
    ba,a    cif_md_tlb_loop

cif_fallback:
    hcall   1
    retl
    nop

! ==================== Native CIF Service Dispatch Tables ====================
! All string & handler offsets are relative to cif_pc_ref (O1).
    .align 4
cif_svc_table:
    ! name_off, handler_off, min_nargs, min_nrets
    .word s_svc_peer - cif_pc_ref,        cif_do_peer - cif_pc_ref,         1, 1
    .word s_svc_child - cif_pc_ref,       cif_do_child - cif_pc_ref,        1, 1
    .word s_svc_parent - cif_pc_ref,      cif_do_parent - cif_pc_ref,       1, 1
    .word s_svc_finddevice - cif_pc_ref,  cif_do_finddev - cif_pc_ref,      1, 1
    .word s_svc_pkg2path - cif_pc_ref,    cif_do_pkg2path - cif_pc_ref,     3, 1
    .word s_svc_getproplen - cif_pc_ref,  cif_do_getproplen - cif_pc_ref,   2, 1
    .word s_svc_getprop - cif_pc_ref,     cif_do_getprop - cif_pc_ref,      4, 1
    .word s_svc_nextprop - cif_pc_ref,    cif_do_nextprop - cif_pc_ref,     3, 1
    .word s_svc_test - cif_pc_ref,        cif_do_test - cif_pc_ref,         1, 1
    .word s_svc_test_method - cif_pc_ref, cif_do_test_method - cif_pc_ref,  2, 1
    .word s_svc_set_symlook - cif_pc_ref, cif_do_noop - cif_pc_ref,         0, 0
    .word s_svc_canon - cif_pc_ref,       cif_do_canon - cif_pc_ref,        3, 1
    .word s_svc_millis - cif_pc_ref,      cif_do_millis - cif_pc_ref,       0, 1
    .word s_svc_set_tt - cif_pc_ref,      cif_do_set_tt - cif_pc_ref,       1, 0
    .word s_svc_itlb_load - cif_pc_ref,   cif_do_itlb_load - cif_pc_ref,    3, 0
    .word s_svc_dtlb_load - cif_pc_ref,   cif_do_dtlb_load - cif_pc_ref,    3, 0
    .word s_svc_inst2pkg - cif_pc_ref,    cif_do_inst2pkg - cif_pc_ref,     1, 1
    .word s_svc_inst2path - cif_pc_ref,   cif_do_inst2path - cif_pc_ref,    3, 1
    .word s_svc_interpret - cif_pc_ref,   cif_do_interpret - cif_pc_ref,    1, 0
    .word s_svc_call_method - cif_pc_ref, cif_do_call_method - cif_pc_ref,  2, 0
    .word s_svc_set_cb - cif_pc_ref,      cif_do_set_callback - cif_pc_ref, 1, 0
    .word s_svc_close - cif_pc_ref,       cif_do_close - cif_pc_ref,        1, 0
    .word s_svc_seek - cif_pc_ref,        cif_do_seek - cif_pc_ref,         3, 1
    .word 0, 0, 0, 0

cif_k64_kw_table:
    .word s_k64_kw0 - cif_pc_ref
    .word s_k64_kw1 - cif_pc_ref
    .word s_k64_kw2 - cif_pc_ref
    .word s_k64_kw3 - cif_pc_ref

cif_interp_table:
    .word s_fw_myself - cif_pc_ref,       cif_interp_myself - cif_pc_ref
    .word s_fw_to_myself - cif_pc_ref,    cif_interp_to_myself - cif_pc_ref
    .word s_fw_depth - cif_pc_ref,        cif_interp_depth - cif_pc_ref
    .word s_fw_my_unit_dep - cif_pc_ref,  cif_interp_my_unit_depth - cif_pc_ref
    .word 0, 0

cif_cm_table:
    .word s_cm_block_size - cif_pc_ref,   cif_cm_block_size - cif_pc_ref
    .word s_cm_nblocks - cif_pc_ref,      cif_cm_nblocks - cif_pc_ref
    .word s_cm_nblocks64 - cif_pc_ref,    cif_cm_nblocks - cif_pc_ref
    .word s_svc_itlb_load - cif_pc_ref,   cif_cm_itlb_load - cif_pc_ref
    .word s_svc_dtlb_load - cif_pc_ref,   cif_cm_dtlb_load - cif_pc_ref
    .word s_cm_translate - cif_pc_ref,    cif_cm_translate - cif_pc_ref
    .word s_cm_map - cif_pc_ref,          cif_cm_map - cif_pc_ref
    .word s_cm_unmap - cif_pc_ref,        cif_cm_unmap - cif_pc_ref
    .word 0, 0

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
s_svc_close:       .asciz "close"
s_svc_seek:        .asciz "seek"

s_k64_kw0:         .asciz "constant kmem64-base"
s_k64_kw1:         .asciz "constant kmem64-end"
s_k64_kw2:         .asciz "constant kmem64-pagemask"
s_k64_kw3:         .asciz "constant kmem64-template"

s_fw_myself:       .asciz "my-self"
s_fw_to_myself:    .asciz "to my-self"
s_fw_depth:        .asciz "depth"
s_fw_my_unit_dep:  .asciz "my-unit depth"
s_cm_block_size:   .asciz "block-size"
s_cm_nblocks:      .asciz "#blocks"
s_cm_nblocks64:    .asciz "#blocks64"
s_cm_translate:    .asciz "translate"
s_cm_map:          .asciz "map"
s_cm_unmap:        .asciz "unmap"

    .align 4
