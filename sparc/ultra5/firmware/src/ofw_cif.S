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
!       * instance-to-package(ihandle)
!       * instance-to-path(ihandle, buf, len)
!       * interpret(cmd, ...) [my-self, to my-self, depth, my-unit depth]
!       * call-method(method, ih, ...) [nrets==0 guard, block-size, #blocks, #blocks64,
!                                       SUNW,itlb-load, SUNW,dtlb-load, translate]
!   - Dynamic nodes (/memory, /virtual-memory, /chosen, /options) and stateful
!     device/storage services (open/close/read/write/seek/claim/release/
!     setprop/boot/exit) and unimplemented methods fall through cleanly to `hcall 1`.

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

! ==================== instance-to-package(ihandle) ====================
cif_do_inst2pkg:
    ldx     [%o0 + 8], %o5           ! nargs >= 1
    cmp     %o5, 1
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = ihandle
    set     0xE0000000, %o5
    sub     %o2, %o5, %o2            ! idx = ih - OF_IH_BASE
    cmp     %o2, 32
    bgeu    %xcc, cif_i2p_err
    nop
    sethi   %hi(0x1FFF0000), %o5
    sllx    %o5, 12, %o5
    sethi   %hi(0x70000), %o3
    or      %o5, %o3, %o5
    add     %o5, 0x100, %o5          ! OBP scratch SRAM ihandle table PA
    sllx    %o2, 4, %o2              ! idx * 16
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
    clr     %o0
    retl
    nop
cif_i2p_err:
    mov     -1, %o3
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o3, [%o0 + %o2]
    clr     %o0
    retl
    nop

! ==================== instance-to-path(ihandle, buf, buflen) ====================
cif_do_inst2path:
    ldx     [%o0 + 8], %o5           ! nargs >= 3
    cmp     %o5, 3
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o5          ! nrets >= 1
    cmp     %o5, 1
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = ihandle
    srl     %o2, 0, %o2
    set     0xE0000000, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! idx = ih - OF_IH_BASE
    cmp     %o2, 32
    bgeu    %xcc, cif_i2p_err
    nop
    sethi   %hi(0x1FFF0000), %o5
    sllx    %o5, 12, %o5
    sethi   %hi(0x70000), %o3
    or      %o5, %o3, %o5
    add     %o5, 0x100, %o5          ! OBP scratch SRAM ihandle table PA
    sllx    %o2, 4, %o2              ! idx * 16
    add     %o5, %o2, %o5
    lduwa   [%o5] 0x14, %o3          ! used
    brz     %o3, cif_i2p_err
    nop
    mov     4, %g1
    lduwa   [%o5 + %g1] 0x14, %o2    ! phandle
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! id = phandle - OFW_PH_BASE
    srlx    %o2, 32, %g1
    cmp     %g1, 0
    bne     cif_fallback
    nop
    cmp     %o2, OFW_NNODES
    bgeu    cif_fallback
    nop
    set     ofw_nodes_table - cif_pc_ref, %o5
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2              ! id * 32
    add     %o5, %o2, %o5
    lduw    [%o5 + 20], %o2          ! path_off
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o2, %o2            ! %o2 = src path ptr
    ldx     [%o0 + 32], %o1          ! %o1 = dst buf
    ldx     [%o0 + 40], %o3          ! %o3 = buflen
    ba      cif_p2p_loop
    clr     %o5                      ! %o5 = index/length

! ==================== interpret(cmd_str, ...) ====================
! Natively handles IEEE 1275 Forth words used by NetBSD/sparc64 ofwboot:
!   "my-self", "to my-self", "depth", "my-unit depth"
! Always guards ret[0] (catch) against nrets == 0.
cif_do_interpret:
    ldx     [%o0 + 8], %o5           ! nargs >= 1
    cmp     %o5, 1
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 24], %o1          ! a[0] = cmd_str ptr
    brz     %o1, cif_fallback
    nop
    set     cif_interp_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2
cif_in_loop:
    lduw    [%o2 + 0], %o5           ! cmd_name_off (0 = end -> fallback)
    cmp     %o5, 0
    be      cif_fallback
    nop
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5
    mov     %o1, %o3
cif_in_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_in_next
    nop
    cmp     %g1, 0
    be      cif_in_hit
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
    sethi   %hi(0x1FFF0000), %o5
    sllx    %o5, 12, %o5
    sethi   %hi(0x70000), %g1
    or      %o5, %g1, %o5
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! of_myself
    stx     %o1, [%o2 + 8]
cif_in_done:
    clr     %o0
    retl
    nop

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
    sethi   %hi(0x1FFF0000), %o5
    sllx    %o5, 12, %o5
    sethi   %hi(0x70000), %g1
    or      %o5, %g1, %o5
    mov     8, %g1
    stxa    %o1, [%o5 + %g1] 0x14    ! store of_myself
    clr     %o0
    retl
    nop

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
    clr     %o0
    retl
    nop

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
    sethi   %hi(0x1FFF0000), %o5
    sllx    %o5, 12, %o5
    sethi   %hi(0x70000), %g1
    or      %o5, %g1, %o5            ! %o5 = OBP scratch SRAM PA
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! %o1 = of_myself
    set     0xE0000000, %g1
    sub     %o1, %g1, %o1            ! idx = of_myself - OF_IH_BASE
    cmp     %o1, 32
    bgeu    %xcc, cif_mud_zero
    nop
    add     %o5, 0x100, %o5          ! &of_ihandles[0]
    sllx    %o1, 4, %o1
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
    clr     %o0
    retl
    nop

! ==================== call-method(method, ih, ...) ====================
! Guards catch result (ret[0]) against nrets == 0 (OpenBSD 8.0 stack canary).
! Natively handles: block-size, SUNW,itlb-load, SUNW,dtlb-load, translate.
cif_do_call_method:
    ldx     [%o0 + 8], %o5           ! nargs >= 2
    cmp     %o5, 2
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 24], %o1          ! a[0] = method name ptr
    brz     %o1, cif_fallback
    nop
    set     cif_cm_table - cif_pc_ref, %o5
    add     %o4, %o5, %o2
cif_cm_loop:
    lduw    [%o2 + 0], %o5
    cmp     %o5, 0
    be      cif_fallback
    nop
    set     ofw_tree_base - cif_pc_ref, %g1
    add     %o4, %g1, %g1
    add     %g1, %o5, %o5
    mov     %o1, %o3
cif_cm_cmp:
    ldub    [%o3], %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     cif_cm_next
    nop
    cmp     %g1, 0
    be      cif_cm_hit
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
    clr     %o0
    retl
    nop

! [IEEE1275] block device #blocks / #blocks64: returns 512-byte sector count for ih.
! Reads OF_SRAM_IHANDLES (+0x100) and OF_SRAM_IDE_SECTS (+0x040) via ASI_PHYS_USE_EC.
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
    set     0xE0000000, %o5
    srl     %o5, 0, %o5
    sub     %o1, %o5, %o1            ! idx = ih - OF_IH_BASE
    cmp     %o1, 32
    bgeu    %xcc, cif_cm_nb_zero
    nop
    sethi   %hi(0x1FFF0000), %o5
    sllx    %o5, 12, %o5
    sethi   %hi(0x70000), %g1
    or      %o5, %g1, %o5            ! %o5 = scratch SRAM PA (0x1FFF0070000)
    sllx    %o1, 4, %o1              ! idx * 16
    add     %o1, 0x100, %o1          ! OF_SRAM_IHANDLES + idx * 16
    lduwa   [%o5 + %o1] 0x14, %g1    ! used
    brz     %g1, cif_cm_nb_zero
    nop
    add     %o1, 8, %o1
    ldswa   [%o5 + %o1] 0x14, %o1    ! ide_unit (signed int32)
    cmp     %o1, 0
    bl      %xcc, cif_cm_nb_zero
    nop
    cmp     %o1, 4
    bge     %xcc, cif_cm_nb_zero
    nop
    sllx    %o1, 3, %o1              ! unit * 8
    add     %o1, 0x040, %o1          ! OF_SRAM_IDE_SECTS + unit * 8
    ldxa    [%o5 + %o1] 0x14, %g1    ! sector count (uint64)
    stx     %g1, [%o2 + 8]
    clr     %o0
    retl
    nop
cif_cm_nb_zero:
    stx     %g0, [%o2 + 8]
    clr     %o0
    retl
    nop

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
    ! Demap overlapping iTLB entries (slots 0..63, skipping target slot)
    clr     %o3                      ! %o3 = i << 3
cif_cmi_scan:
    ldx     [%o0 + 56], %o5          ! a[4] = target slot
    and     %o5, 0x3F, %o5
    sllx    %o5, 3, %o5
    cmp     %o3, %o5
    be      %xcc, cif_cmi_next
    nop
    ldxa    [%o3] 0x55, %o4          ! ASI_ITLB_DATA_ACCESS
    brgez   %o4, cif_cmi_next        ! skip if V=0 (bit 63 clear)
    nop
    srlx    %o4, 61, %g1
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
    ! Load target iTLB slot
    ldx     [%o0 + 40], %o1          ! va
    srlx    %o1, 13, %o1
    sllx    %o1, 13, %o1
    mov     0x30, %o5
    stxa    %o1, [%o5] 0x50          ! ASI_IMMU TAG_ACCESS
    ldx     [%o0 + 48], %o2          ! tte
    ldx     [%o0 + 56], %o3          ! slot
    and     %o3, 0x3F, %o3
    sllx    %o3, 3, %o3
    stxa    %o2, [%o3] 0x55          ! ASI_ITLB_DATA_ACCESS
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
    ! Demap overlapping dTLB entries (slots 0..63, skipping target slot)
    clr     %o3
cif_cmd_scan:
    ldx     [%o0 + 56], %o5
    and     %o5, 0x3F, %o5
    sllx    %o5, 3, %o5
    cmp     %o3, %o5
    be      %xcc, cif_cmd_next
    nop
    ldxa    [%o3] 0x5D, %o4          ! ASI_DTLB_DATA_ACCESS
    brgez   %o4, cif_cmd_next
    nop
    srlx    %o4, 61, %g1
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
    ! Load target dTLB slot
    ldx     [%o0 + 40], %o1
    srlx    %o1, 13, %o1
    sllx    %o1, 13, %o1
    mov     0x30, %o5
    stxa    %o1, [%o5] 0x58          ! ASI_DMMU TAG_ACCESS
    ldx     [%o0 + 48], %o2
    ldx     [%o0 + 56], %o3
    and     %o3, 0x3F, %o3
    sllx    %o3, 3, %o3
    stxa    %o2, [%o3] 0x5D          ! ASI_DTLB_DATA_ACCESS
cif_cm_store_catch0:
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, cif_cm_done
    nop
    ldx     [%o0 + 8], %o2           ! ret_va = args + 24 + nargs*8
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %g0, [%o0 + %o2]         ! catch = 0 (only when nrets >= 1)
    clr     %o0
    retl
    nop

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
    sethi   %hi(0x1FFF0000), %o4
    sllx    %o4, 12, %o4
    sethi   %hi(0x70000), %g1
    or      %o4, %g1, %o4            ! %o4 = OBP scratch SRAM PA
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o3    ! %o3 = of_map_count
    brz     %o3, cif_cmt_kmem64
    nop
    sllx    %o3, 5, %o3
    add     %o4, 0x400, %o2          ! %o2 = &of_maps[0]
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
    clr     %o0
    retl
    nop

cif_do_set_callback:
    ! [IEEE1275] set-callback(new-func) -> old-func (stored at OF_SRAM_CALLBACK +0x038)
    ldx     [%o0 + 8], %o5           ! nargs
    cmp     %o5, 1
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 24], %o1          ! a[0] = new callback
    sethi   %hi(0x1FFF0000), %o4
    sllx    %o4, 12, %o4
    sethi   %hi(0x70000), %g1
    or      %o4, %g1, %o4            ! %o4 = OBP scratch SRAM PA (0x1FFF0070000)
    mov     0x38, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! %o3 = old_cb
    stxa    %o1, [%o4 + %g1] 0x14    ! store new_cb
    ldx     [%o0 + 16], %o4          ! nrets
    cmp     %o4, 1
    bl      %xcc, cif_scb_done
    nop
    sllx    %o5, 3, %o5
    add     %o5, 24, %o5
    stx     %o3, [%o0 + %o5]         ! ret[0] = old_cb
cif_scb_done:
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
    .word s_svc_inst2pkg - ofw_tree_base,    cif_do_inst2pkg - cif_pc_ref
    .word s_svc_inst2path - ofw_tree_base,   cif_do_inst2path - cif_pc_ref
    .word s_svc_interpret - ofw_tree_base,   cif_do_interpret - cif_pc_ref
    .word s_svc_call_method - ofw_tree_base, cif_do_call_method - cif_pc_ref
    .word s_svc_set_cb - ofw_tree_base,      cif_do_set_callback - cif_pc_ref
    .word 0, 0

cif_interp_table:
    .word s_fw_myself - ofw_tree_base,       cif_interp_myself - cif_pc_ref
    .word s_fw_to_myself - ofw_tree_base,    cif_interp_to_myself - cif_pc_ref
    .word s_fw_depth - ofw_tree_base,        cif_interp_depth - cif_pc_ref
    .word s_fw_my_unit_dep - ofw_tree_base,  cif_interp_my_unit_depth - cif_pc_ref
    .word 0, 0

cif_cm_table:
    .word s_cm_block_size - ofw_tree_base,   cif_cm_block_size - cif_pc_ref
    .word s_cm_nblocks - ofw_tree_base,      cif_cm_nblocks - cif_pc_ref
    .word s_cm_nblocks64 - ofw_tree_base,    cif_cm_nblocks - cif_pc_ref
    .word s_svc_itlb_load - ofw_tree_base,   cif_cm_itlb_load - cif_pc_ref
    .word s_svc_dtlb_load - ofw_tree_base,   cif_cm_dtlb_load - cif_pc_ref
    .word s_cm_translate - ofw_tree_base,    cif_cm_translate - cif_pc_ref
    .word 0, 0
