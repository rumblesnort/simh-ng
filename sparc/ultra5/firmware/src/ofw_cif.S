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
! Position-independent leaf implementation:
!   - Uses only %o1..%o5 and %g1 (preserves %g2..%g7, %sp, %fp, %l*, %i*, %o7).
!   - Safe regardless of guest stack state, 32/64-bit stack bias, or %g4-%g7
!     kernel/bootloader globals (NetBSD/Solaris/OpenBSD/FreeBSD reserve %g4-%g7).
!   - Resolves ROM base dynamically via `rd %pc, %o4`.
!   - Checks `cif_sabre_flag` (0x2020, set by ultra5_io.c rom_reset on Ultra 5)
!     so shared PROM binaries on ultra1/ultra2/blade100/blade150 fall back
!     cleanly to host `hcall 1`.
!   - Respects `cif_ramdisk_ph` (0x2024, dynamic /ramdisk-root peer of /pci@1f,0)
!     and `cif_dirty_mask` (0x2028, nodes mutated by setprop).
!   - Services handled natively in SPARC v9 assembler:
!       * peer(phandle)
!       * child(phandle)
!       * parent(phandle)
!       * finddevice(path)
!       * package-to-path(phandle, buf, len)
!       * getproplen(phandle, name)
!       * getprop(phandle, name, buf, len)
!       * nextprop(phandle, prev, buf)
!       * test(name)
!       * test-method(phandle, method)
!       * set-symbol-lookup(sym2val, val2sym)
!       * canon(dev, buf, len)
!       * milliseconds()
!       * SUNW,set-trap-table(tba)
!       * SUNW,itlb-load(idx, tte, va)
!       * SUNW,dtlb-load(idx, tte, va)
!   - Dynamic nodes (/memory, /virtual-memory, /chosen, /options) and stateful
!     device/MMU/storage services (open/close/read/write/seek/claim/release/
!     setprop/call-method/interpret/boot/exit) fall through cleanly to `hcall 1`.

cif_dispatch:
cif_pc_ref:
    rd      %pc, %o4
    ! Only activate the Sabre static device tree when enabled (Ultra 5).
    ! Sign-extend the negative 32-bit offset in 64-bit mode (AM=0).
    set     cif_sabre_flag - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    lduw    [%o4 + %o5], %o5
    cmp     %o5, 1
    bne     cif_fallback
    nop

    ! Load service name pointer from args[0] (8-byte cell, 64-bit NULL check)
    ldx     [%o0 + 0], %o1
    srlx    %o1, 32, %g1
    orcc    %o1, %g1, %g0
    be      cif_fallback
    nop

    ! Table-driven CIF service lookup (8-byte entries: svc_name_off, handler_off)
    set     cif_svc_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2            ! %o2 = current table entry
cif_svc_loop:
    lduw    [%o2 + 0], %o5           ! svc_name_off (0 = end of table)
    cmp     %o5, 0
    be      cif_fallback
    nop
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5            ! %o5 = ROM service name string
    mov     %o1, %o3                 ! %o3 = guest service name cursor
cif_svc_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_svc_next
    nop
    cmp     %g1, 0
    be      cif_svc_hit
    nop
    add     %o3, 1, %o3
    ba      cif_svc_cmp
    add     %o5, 1, %o5
cif_svc_next:
    ldx     [%o0 + 0], %o1           ! restore guest svc name ptr
    ba      cif_svc_loop
    add     %o2, 8, %o2
cif_svc_hit:
    lduw    [%o2 + 4], %o5           ! handler_off (positive, rel to cif_pc_ref)
    jmpl    [%o4 + %o5], %g0
    nop

! ==================== peer(phandle) ====================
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
    srlx    %o2, 32, %g1
    orcc    %o2, %g1, %g0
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
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    ! If id == 8 (/pci@1f,0), check dynamic /ramdisk-root peer (Solaris 10/11)
    cmp     %o2, 8
    bne     cif_peer_static
    nop
    set     cif_ramdisk_ph - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    lduw    [%o4 + %o5], %o3
    cmp     %o3, 0
    be      cif_peer_static
    nop
    stx     %o3, [%o0 + 32]
    clr     %o0
    retl
    nop
cif_peer_static:
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2              ! id * 32
    add     %o5, %o2, %o5
    lduw    [%o5 + 12], %o3          ! peer_phandle
    stx     %o3, [%o0 + 32]
    clr     %o0
    retl
    nop

! ==================== child(phandle) ====================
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
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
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

! ==================== parent(phandle) ====================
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
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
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

! ==================== finddevice(path) ====================
cif_do_finddev:
    ldx     [%o0 + 8], %o5           ! nargs >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o1          ! %o1 = path ptr
    srlx    %o1, 32, %g1
    orcc    %o1, %g1, %g0
    be      cif_fallback
    nop
    ldub    [%o1], %o5
    cmp     %o5, 0x2F                ! '/'
    bne     cif_find_alias
    nop
    ! Scan static node table (ofw_nodes_table, OFW_NNODES entries, 32 B each)
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2            ! %o2 = current node entry
cif_fd_loop:
    lduw    [%o2 + 20], %o5          ! path_off (relative to ofw_tree_base)
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5            ! %o5 = node->path string
    mov     %o1, %o3                 ! %o3 = guest path cursor
cif_fd_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_fd_next
    nop
    cmp     %g1, 0
    be      cif_fd_found
    nop
    add     %o3, 1, %o3
    ba      cif_fd_cmp
    add     %o5, 1, %o5
cif_fd_next:
    ldx     [%o0 + 24], %o1          ! restore guest path ptr
    add     %o2, OFW_NODE_SZ, %o2
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    add     %o5, OFW_NODES_BYTES, %o5
    cmp     %o2, %o5
    blu     cif_fd_loop
    nop
    ! Not in static table -> fall back to host (e.g. dynamic /ramdisk-root or partition suffix)
    ba,a    cif_fallback
cif_fd_found:
    lduw    [%o2 + 0], %o3           ! node->phandle
    stx     %o3, [%o0 + 32]
    clr     %o0
    retl
    nop

cif_find_alias:
    ! Scan static alias table (ofw_aliases_table, OFW_NALIASES entries, 8 B each)
    set     ofw_aliases_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2
cif_al_loop:
    lduw    [%o2 + 0], %o5           ! alias_name_off
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5
    mov     %o1, %o3
cif_al_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_al_next
    nop
    cmp     %g1, 0
    be      cif_al_found
    nop
    add     %o3, 1, %o3
    ba      cif_al_cmp
    add     %o5, 1, %o5
cif_al_next:
    ldx     [%o0 + 24], %o1
    add     %o2, 8, %o2
    set     ofw_aliases_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    add     %o5, OFW_ALIASES_BYTES, %o5
    cmp     %o2, %o5
    blu     cif_al_loop
    nop
    ba,a    cif_fallback
cif_al_found:
    lduw    [%o2 + 4], %o3           ! target_phandle
    stx     %o3, [%o0 + 32]
    clr     %o0
    retl
    nop

! ==================== package-to-path(phandle, buf, buflen) ====================
cif_do_pkg2path:
    ldx     [%o0 + 8], %o5           ! nargs >= 3
    cmp     %o5, 3
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 20], %o2          ! path_off
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o2, %o2            ! %o2 = src path ptr
    ldx     [%o0 + 32], %o1          ! %o1 = dst buf
    ldx     [%o0 + 40], %o3          ! %o3 = buflen
    clr     %o5                      ! %o5 = index/length
cif_p2p_loop:
    ldub    [%o2 + %o5], %g1
    cmp     %o5, %o3
    bgeu    cif_p2p_skip_store
    nop
    stb     %g1, [%o1 + %o5]
cif_p2p_skip_store:
    cmp     %g1, 0
    be      cif_p2p_done
    nop
    ba      cif_p2p_loop
    add     %o5, 1, %o5
cif_p2p_done:
    stx     %o5, [%o0 + 48]          ! ret[0] = length excluding NUL
    clr     %o0
    retl
    nop

! ==================== getproplen(phandle, name) ====================
cif_do_getproplen:
    ldx     [%o0 + 8], %o5           ! nargs >= 2
    cmp     %o5, 2
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    ! Fall back if node was mutated via setprop
    set     cif_dirty_mask - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    lduw    [%o4 + %o5], %o5
    mov     1, %g1
    sllx    %g1, %o2, %g1
    andcc   %o5, %g1, %g0
    bne     cif_fallback
    nop
    ! Look up static property table for node (nprops == 0 -> dynamic host fallback)
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %o3          ! nprops
    cmp     %o3, 0
    be      cif_fallback
    nop
    ldx     [%o0 + 32], %o1          ! a[1] = name ptr
    srlx    %o1, 32, %g1
    orcc    %o1, %g1, %g0
    be      cif_gpl_notfound
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o2, %o2            ! %o2 = current prop entry
cif_gpl_loop:
    lduw    [%o2 + 0], %o5           ! prop->name_off (0 = end sentinel)
    cmp     %o5, 0
    be      cif_gpl_notfound
    nop
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5            ! %o5 = ROM prop name string
    ldx     [%o0 + 32], %o1          ! %o1 = guest prop name cursor
cif_gpl_cmp:
    ldub    [%o1], %g1
    ldub    [%o5], %o3
    cmp     %g1, %o3
    bne     cif_gpl_next
    nop
    cmp     %g1, 0
    be      cif_gpl_found
    nop
    add     %o1, 1, %o1
    ba      cif_gpl_cmp
    add     %o5, 1, %o5
cif_gpl_next:
    ba      cif_gpl_loop
    add     %o2, OFW_PROP_SZ, %o2
cif_gpl_found:
    lduw    [%o2 + 8], %o3           ! val_len
    stx     %o3, [%o0 + 40]          ! ret[0]
    clr     %o0
    retl
    nop
cif_gpl_notfound:
    mov     -1, %o3
    stx     %o3, [%o0 + 40]
    clr     %o0
    retl
    nop

! ==================== getprop(phandle, name, buf, buflen) ====================
cif_do_getprop:
    ldx     [%o0 + 8], %o5           ! nargs >= 4
    cmp     %o5, 4
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    set     cif_dirty_mask - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    lduw    [%o4 + %o5], %o5
    mov     1, %g1
    sllx    %g1, %o2, %g1
    andcc   %o5, %g1, %g0
    bne     cif_fallback
    nop
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %o3          ! nprops
    cmp     %o3, 0
    be      cif_fallback
    nop
    ldx     [%o0 + 32], %o1          ! a[1] = name ptr
    srlx    %o1, 32, %g1
    orcc    %o1, %g1, %g0
    be      cif_gp_notfound
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o2, %o2            ! %o2 = current prop entry
cif_gp_loop:
    lduw    [%o2 + 0], %o5           ! prop->name_off (0 = end sentinel)
    cmp     %o5, 0
    be      cif_gp_notfound
    nop
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5
    ldx     [%o0 + 32], %o1
cif_gp_cmp:
    ldub    [%o1], %g1
    ldub    [%o5], %o3
    cmp     %g1, %o3
    bne     cif_gp_next
    nop
    cmp     %g1, 0
    be      cif_gp_found
    nop
    add     %o1, 1, %o1
    ba      cif_gp_cmp
    add     %o5, 1, %o5
cif_gp_next:
    ba      cif_gp_loop
    add     %o2, OFW_PROP_SZ, %o2
cif_gp_found:
    lduw    [%o2 + 8], %o5           ! %o5 = val_len
    stx     %o5, [%o0 + 56]          ! ret[0] = full val_len
    cmp     %o5, 0
    be      cif_gp_done
    nop
    ldx     [%o0 + 48], %o3          ! %o3 = buflen (uint32-clamped per IEEE 1275)
    srlx    %o3, 32, %g1
    cmp     %g1, 0
    bne     cif_gp_have_len          ! buflen >= 4 GiB -> copy full val_len
    nop
    cmp     %o3, %o5
    bgeu    cif_gp_have_len
    nop
    mov     %o3, %o5                 ! cpy = min(val_len, buflen)
cif_gp_have_len:
    cmp     %o5, 0
    be      cif_gp_done
    nop
    lduw    [%o2 + 4], %o1           ! val_off
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o1, %o1            ! %o1 = src value ptr
    ldx     [%o0 + 40], %o2          ! %o2 = dst buf
    clr     %o3                      ! %o3 = byte index
cif_gp_copy:
    ldub    [%o1 + %o3], %g1
    stb     %g1, [%o2 + %o3]
    add     %o3, 1, %o3
    cmp     %o3, %o5
    blu     cif_gp_copy
    nop
cif_gp_done:
    clr     %o0
    retl
    nop
cif_gp_notfound:
    mov     -1, %o3
    stx     %o3, [%o0 + 56]
    clr     %o0
    retl
    nop

! ==================== nextprop(phandle, prev, buf) ====================
cif_do_nextprop:
    ldx     [%o0 + 8], %o5           ! nargs >= 3
    cmp     %o5, 3
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    set     OFW_PH_BASE, %o5
    sub     %o2, %o5, %o2
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    set     cif_dirty_mask - cif_pc_ref, %o5
    sra     %o5, 0, %o5
    lduw    [%o4 + %o5], %o5
    mov     1, %g1
    sllx    %g1, %o2, %g1
    andcc   %o5, %g1, %g0
    bne     cif_fallback
    nop
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %o3          ! nprops
    cmp     %o3, 0
    be      cif_fallback
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o2, %o2            ! %o2 = props[0]
    ldx     [%o0 + 32], %o1          ! a[1] = prev ptr
    srlx    %o1, 32, %g1
    orcc    %o1, %g1, %g0
    be      cif_np_emit              ! prev == NULL -> return first property
    nop
    ldub    [%o1], %g1
    cmp     %g1, 0
    be      cif_np_emit              ! prev == "" -> return first property
    nop
cif_np_loop:
    lduw    [%o2 + 0], %o5           ! prop->name_off (0 = end sentinel)
    cmp     %o5, 0
    be      cif_np_end
    nop
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5
    ldx     [%o0 + 32], %o1
cif_np_cmp:
    ldub    [%o1], %g1
    ldub    [%o5], %o3
    cmp     %g1, %o3
    bne     cif_np_next
    nop
    cmp     %g1, 0
    be      cif_np_matched
    nop
    add     %o1, 1, %o1
    ba      cif_np_cmp
    add     %o5, 1, %o5
cif_np_next:
    ba      cif_np_loop
    add     %o2, OFW_PROP_SZ, %o2
cif_np_matched:
    add     %o2, OFW_PROP_SZ, %o2    ! advance to next property entry
cif_np_emit:
    lduw    [%o2 + 0], %o5           ! next->name_off (0 = no more properties)
    cmp     %o5, 0
    be      cif_np_end
    nop
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o1            ! %o1 = src name string
    ldx     [%o0 + 40], %o2          ! %o2 = dst buf
    clr     %o3
cif_np_copy:
    ldub    [%o1 + %o3], %g1
    stb     %g1, [%o2 + %o3]
    cmp     %g1, 0
    be      cif_np_copied
    nop
    ba      cif_np_copy
    add     %o3, 1, %o3
cif_np_copied:
    mov     1, %o3
    stx     %o3, [%o0 + 48]          ! ret[0] = 1 (next property written)
    clr     %o0
    retl
    nop
cif_np_end:
    stx     %g0, [%o0 + 48]          ! ret[0] = 0 (end of property list)
    clr     %o0
    retl
    nop

! ==================== test(name) / test-method(ph, method) / set-symbol-lookup ====================
cif_do_test:
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    stx     %g0, [%o0 + 32]          ! ret[0] = 0 (service supported)
    clr     %o0
    retl
    nop

cif_do_test_method:
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    stx     %g0, [%o0 + 40]          ! ret[0] = 0 (method supported)
    clr     %o0
    retl
    nop

cif_do_noop:
    clr     %o0
    retl
    nop

! ==================== canon(dev, buf, buflen) ====================
cif_do_canon:
    ldx     [%o0 + 8], %o5           ! nargs >= 3
    cmp     %o5, 3
    bl      cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! %o2 = dev path src
    srlx    %o2, 32, %g1
    orcc    %o2, %g1, %g0
    be      cif_canon_err
    nop
    ldx     [%o0 + 32], %o1          ! %o1 = dst buf
    ldx     [%o0 + 40], %o3          ! %o3 = buflen
    clr     %o5
cif_canon_loop:
    ldub    [%o2 + %o5], %g1
    cmp     %o5, %o3
    bgeu    cif_canon_skip
    nop
    stb     %g1, [%o1 + %o5]
cif_canon_skip:
    cmp     %g1, 0
    be      cif_canon_done
    nop
    ba      cif_canon_loop
    add     %o5, 1, %o5
cif_canon_done:
    stx     %o5, [%o0 + 48]          ! ret[0] = length excluding NUL
    clr     %o0
    retl
    nop
cif_canon_err:
    mov     -1, %o3
    stx     %o3, [%o0 + 48]
    clr     %o0
    retl
    nop

! ==================== milliseconds() ====================
cif_do_millis:
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    rd      %tick, %o2               ! 333 MHz Ultra 5 tick counter
    set     333000, %o3
    udivx   %o2, %o3, %o2
    stx     %o2, [%o0 + 24]          ! ret[0] (nargs == 0)
    clr     %o0
    retl
    nop

! ==================== SUNW,set-trap-table(tba) ====================
cif_do_set_tt:
    ldx     [%o0 + 8], %o5           ! nargs >= 1
    cmp     %o5, 1
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = tba (wrpr masks [14:0])
    wrpr    %o2, 0, %tba
    clr     %o0
    retl
    nop

! ==================== SUNW,itlb-load(idx, tte, va) ====================
cif_do_itlb_load:
    ldx     [%o0 + 8], %o5           ! nargs >= 3
    cmp     %o5, 3
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o1          ! a[0] = idx
    ldx     [%o0 + 32], %o2          ! a[1] = tte
    ldx     [%o0 + 40], %o3          ! a[2] = va
    srlx    %o3, 13, %o3             ! va & ~0x1FFF (ctx=0)
    sllx    %o3, 13, %o3
    mov     0x30, %o5                ! IMMU TLB_TAG_ACCESS reg
    stxa    %o3, [%o5] 0x50          ! ASI_IMMU
    sllx    %o1, 3, %o1              ! idx << 3
    stxa    %o2, [%o1] 0x55          ! ASI_ITLB_DATA_ACCESS
    clr     %o0
    retl
    nop

! ==================== SUNW,dtlb-load(idx, tte, va) ====================
cif_do_dtlb_load:
    ldx     [%o0 + 8], %o5           ! nargs >= 3
    cmp     %o5, 3
    bl      cif_fallback
    nop
    ldx     [%o0 + 24], %o1          ! a[0] = idx
    ldx     [%o0 + 32], %o2          ! a[1] = tte
    ldx     [%o0 + 40], %o3          ! a[2] = va
    srlx    %o3, 13, %o3             ! va & ~0x1FFF (ctx=0)
    sllx    %o3, 13, %o3
    mov     0x30, %o5                ! DMMU TLB_TAG_ACCESS reg
    stxa    %o3, [%o5] 0x58          ! ASI_DMMU
    sllx    %o1, 3, %o1              ! idx << 3
    stxa    %o2, [%o1] 0x5D          ! ASI_DTLB_DATA_ACCESS
    clr     %o0
    retl
    nop

cif_fallback:
    hcall   1
    retl
    nop

! ==================== Native CIF Service Dispatch Table ====================
    .align 4
cif_svc_table:
    .word s_svc_peer - ofw_tree_base,        cif_do_peer - cif_pc_ref
    .word s_svc_child - ofw_tree_base,       cif_do_child - cif_pc_ref
    .word s_svc_parent - ofw_tree_base,      cif_do_parent - cif_pc_ref
    .word s_svc_finddevice - ofw_tree_base,  cif_do_finddev - cif_pc_ref
    .word s_svc_pkg2path - ofw_tree_base,    cif_do_pkg2path - cif_pc_ref
    .word s_svc_getproplen - ofw_tree_base,  cif_do_getproplen - cif_pc_ref
    .word s_svc_getprop - ofw_tree_base,     cif_do_getprop - cif_pc_ref
    .word s_svc_nextprop - ofw_tree_base,    cif_do_nextprop - cif_pc_ref
    .word s_svc_test - ofw_tree_base,        cif_do_test - cif_pc_ref
    .word s_svc_test_method - ofw_tree_base, cif_do_test_method - cif_pc_ref
    .word s_svc_set_symlook - ofw_tree_base, cif_do_noop - cif_pc_ref
    .word s_svc_canon - ofw_tree_base,       cif_do_canon - cif_pc_ref
    .word s_svc_millis - ofw_tree_base,      cif_do_millis - cif_pc_ref
    .word s_svc_set_tt - ofw_tree_base,      cif_do_set_tt - cif_pc_ref
    .word s_svc_itlb_load - ofw_tree_base,   cif_do_itlb_load - cif_pc_ref
    .word s_svc_dtlb_load - ofw_tree_base,   cif_do_dtlb_load - cif_pc_ref
    .word 0, 0
