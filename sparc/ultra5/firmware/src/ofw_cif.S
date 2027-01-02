! ofw_cif.S: Clean-room IEEE 1275 Open Firmware CIF dispatcher (SPARC v9 leaf)
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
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
    .equ OFW_IH_MEMORY,  0xE0000003
    .equ OFW_IH_MMU,     0xE0000004
    ! Wave 5 SRAM layout extensions (within 64 KB scratch SRAM 0x1FFF0070000..0x1FFF007FFFF):
    !   +0x0500 phys_next (u64), +0x0508 virt_next (u64), +0x0510 phys_limit (u64)
    !   +0x0518 align_4m (u32),  +0x051C mem_ph (u32),    +0x0520 vmem_ph (u32)
    !   +0x0524 n_phys_used (u32), +0x0528 n_virt_used (u32), +0x052C n_dyn_props (u32)
    !   +0x0538 saved_o7 (u64),  +0x0540 saved_o7_2 (u64), +0x0548 saved_pcref (u64)
    !   +0x0550..+0x05F8 tmp scratch (176 B)
    !   +0x8800 phys_used[128] (16 B each: start, end)
    !   +0x9000 virt_used[256] (16 B each: start, end)
    !   +0xA000 dyn_props[32]  (64 B each: phandle, val_off, val_len, hash, name[32])
    !   +0xA800 dyn_vals[32]   (256 B fixed buffer per dyn_prop)
    !   +0xC800 work_buf       (14 KB scratch for available/translations/finddevice)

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
    bne     cif_peer_zero
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    brnz    %o2, cif_peer_lookup
    nop
    set     OFW_PH_BASE, %o3
    srl     %o3, 0, %o3
    stx     %o3, [%o0 + 32]          ! peer(0) = root phandle
    retl
    clr     %o0
cif_peer_lookup:
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! id = phandle - 0xF0000000
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_peer_zero
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2              ! id * 32
    add     %o5, %o2, %o5
    lduw    [%o5 + 12], %o3          ! peer_phandle
    stx     %o3, [%o0 + 32]
    retl
    clr     %o0
cif_peer_zero:
    stx     %g0, [%o0 + 32]
    retl
    clr     %o0

! ==================== child(phandle) ====================
cif_do_child:
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_peer_zero
    nop
    ldx     [%o0 + 24], %o2
    srl     %o2, 0, %o2
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_peer_zero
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
    bne     cif_peer_zero
    nop
    ldx     [%o0 + 24], %o2
    srl     %o2, 0, %o2
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_peer_zero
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
! Fully native in SPARC v9 ASM: resolves aliases, exact paths, :slice suffixes,
! trailing '/', and @unit fallbacks; returns -1 when not found (zero C fallback).
cif_do_finddev:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x538, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    ldx     [%o0 + 24], %o1          ! %o1 = guest path ptr
    call    cif_finddev_core
    nop
    stx     %o3, [%o0 + 32]
    setx    OFW_SRAM_PA, %g1, %o5
    mov     0x538, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o0

! cif_finddev_core(%o1 = guest path ptr, %o4 = cif_pc_ref) -> %o3 = phandle or -1
! Pure leaf: preserves %o0 and %o7 (zero calls). Uses SRAM +0x550, +0x558, +0xC800..+0xC87F.
cif_finddev_core:
    brz     %o1, cif_fd_notfound
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o2
    set     0xC800, %g1
    add     %o2, %g1, %o2            ! %o2 = sram_work_pa (128 B scratch)
    clr     %o3                      ! %o3 = length
cif_fd_copy:
    ldub    [%o1 + %o3], %g1
    stba    %g1, [%o2 + %o3] 0x14
    brz     %g1, cif_fd_copied
    nop
    add     %o3, 1, %o3
    cmp     %o3, 127
    blu     %xcc, cif_fd_copy
    nop
    stba    %g0, [%o2 + %o3] 0x14
cif_fd_copied:
    brz     %o3, cif_fd_notfound
    nop
    ! Load tree_base into %o4
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_fd_notfound
    nop
    ! Check if path starts with '/'
    lduba   [%o2] 0x14, %o5
    cmp     %o5, 0x2F                ! '/'
    bne     cif_fd_alias_try
    nop
    ! Strip ':...' suffix from SRAM copy
    clr     %o5
cif_fd_strip_colon:
    lduba   [%o2 + %o5] 0x14, %g1
    brz     %g1, cif_fd_strip_slash
    nop
    cmp     %g1, 0x3A                ! ':'
    be      %xcc, cif_fd_cut_colon
    nop
    ba      cif_fd_strip_colon
    add     %o5, 1, %o5
cif_fd_cut_colon:
    stba    %g0, [%o2 + %o5] 0x14
    mov     %o5, %o3                 ! updated len
cif_fd_strip_slash:
    cmp     %o3, 1
    bleu    %xcc, cif_fd_scan_exact
    nop
    sub     %o3, 1, %o5
    lduba   [%o2 + %o5] 0x14, %g1
    cmp     %g1, 0x2F                ! trailing '/'
    bne     %xcc, cif_fd_scan_exact
    nop
    stba    %g0, [%o2 + %o5] 0x14
    mov     %o5, %o3
cif_fd_scan_exact:
    ! Stash pass=0 (+0x550) and len (+0x558) in SRAM (sram_pa = %o2 - 0xC800)
    set     0xC800, %g1
    sub     %o2, %g1, %o1            ! %o1 = sram_pa
    mov     0x550, %g1
    stxa    %g0, [%o1 + %g1] 0x14    ! pass = 0
    mov     0x558, %g1
    stxa    %o3, [%o1 + %g1] 0x14    ! len
cif_fd_scan_nodes:
    lduw    [%o4 + 20], %o5          ! nodes_bytes
    brz     %o5, cif_fd_notfound
    nop
    lduw    [%o4 + 8], %o2           ! nodes_off
    add     %o4, %o2, %o2            ! %o2 = current node entry
cif_fd_loop:
    sethi   %hi(0x1FFF0000), %o3
    sllx    %o3, 12, %o3
    set     0x7C800, %g1
    or      %o3, %g1, %o3            ! %o3 = sram_work_pa
    lduw    [%o2 + 20], %o5          ! path_off (relative to tree_base)
    add     %o4, %o5, %o5            ! %o5 = node->path string
cif_fd_cmp:
    lduba   [%o3] 0x14, %g1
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
    add     %o2, OFW_NODE_SZ, %o2
    lduw    [%o4 + 8], %o5           ! nodes_off
    lduw    [%o4 + 20], %g1          ! nodes_bytes
    add     %o5, %g1, %o5
    add     %o4, %o5, %o5
    cmp     %o2, %o5
    blu     %xcc, cif_fd_loop
    nop
    ! Pass 0 failed -> try stripping last '@unit' once (pass 1)
    sethi   %hi(0x1FFF0000), %o1
    sllx    %o1, 12, %o1
    set     0x70000, %g1
    or      %o1, %g1, %o1            ! %o1 = sram_pa
    mov     0x550, %g1
    ldxa    [%o1 + %g1] 0x14, %o5
    brnz    %o5, cif_fd_notfound     ! already tried pass 1
    nop
    mov     1, %o5
    stxa    %o5, [%o1 + %g1] 0x14    ! pass = 1
    mov     0x558, %g1
    ldxa    [%o1 + %g1] 0x14, %o3    ! %o3 = len
    set     0xC800, %g1
    add     %o1, %g1, %o2            ! %o2 = sram_work_pa
cif_fd_find_at:
    brz     %o3, cif_fd_notfound
    nop
    sub     %o3, 1, %o3
    lduba   [%o2 + %o3] 0x14, %g1
    cmp     %g1, 0x40                ! '@'
    bne     %xcc, cif_fd_find_at
    nop
    stba    %g0, [%o2 + %o3] 0x14    ! truncate at '@'
    ba,a    cif_fd_scan_nodes
cif_fd_found:
    retl
    lduw    [%o2 + 0], %o3           ! node->phandle

cif_fd_alias_try:
    ! Scan serialized board alias table (aliases_off, aliases_bytes, 8 B each)
    ! Try exact first, then strip ':...' if present and retry.
    set     0xC800, %g1
    sub     %o2, %g1, %o1            ! %o1 = sram_pa
    mov     0x550, %g1
    stxa    %g0, [%o1 + %g1] 0x14    ! alias pass = 0
cif_al_scan:
    lduw    [%o4 + 24], %o5          ! aliases_bytes
    brz     %o5, cif_fd_notfound
    nop
    lduw    [%o4 + 16], %o2          ! aliases_off
    add     %o4, %o2, %o2
cif_al_loop:
    sethi   %hi(0x1FFF0000), %o3
    sllx    %o3, 12, %o3
    set     0x7C800, %g1
    or      %o3, %g1, %o3            ! %o3 = sram_work_pa
    lduw    [%o2 + 0], %o5           ! alias_name_off
    add     %o4, %o5, %o5
cif_al_cmp:
    lduba   [%o3] 0x14, %g1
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
    add     %o2, 8, %o2
    lduw    [%o4 + 16], %o5          ! aliases_off
    lduw    [%o4 + 24], %g1          ! aliases_bytes
    add     %o5, %g1, %o5
    add     %o4, %o5, %o5
    cmp     %o2, %o5
    blu     %xcc, cif_al_loop
    nop
    ! Retry alias after stripping ':...' once (e.g. "disk:a")
    sethi   %hi(0x1FFF0000), %o1
    sllx    %o1, 12, %o1
    set     0x70000, %g1
    or      %o1, %g1, %o1
    mov     0x550, %g1
    ldxa    [%o1 + %g1] 0x14, %o5
    brnz    %o5, cif_fd_notfound
    nop
    mov     1, %o5
    stxa    %o5, [%o1 + %g1] 0x14
    set     0xC800, %g1
    add     %o1, %g1, %o2
    clr     %o5
cif_al_colon:
    lduba   [%o2 + %o5] 0x14, %g1
    brz     %g1, cif_fd_notfound
    nop
    cmp     %g1, 0x3A                ! ':'
    be      %xcc, cif_al_cut
    nop
    ba      cif_al_colon
    add     %o5, 1, %o5
cif_al_cut:
    stba    %g0, [%o2 + %o5] 0x14
    ba,a    cif_al_scan
cif_al_found:
    retl
    lduw    [%o2 + 4], %o3           ! target_phandle
cif_fd_notfound:
    retl
    mov     -1, %o3

! ==================== package-to-path(phandle, buf, buflen) ====================
cif_do_pkg2path:
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_p2p_err
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_p2p_err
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
cif_p2p_err:
    mov     -1, %o3
    stx     %o3, [%o0 + 48]
    retl
    clr     %o0

! ==================== getproplen(phandle, name) ====================
! Fully native in SPARC v9 ASM: handles dynamic /memory & /virtual-memory
! properties, setprop SRAM overlay, and static OFWT tree with O4 FNV-1a hash.
cif_do_getproplen:
    ldx     [%o0 + 32], %o1          ! a[1] = name ptr
    brz     %o1, cif_gpl_notfound
    nop
    ! Save cif_pc_ref & %o7 into SRAM so we can call dynamic helpers
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x538, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     0x548, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    mov     %o5, %o4                 ! %o4 = sram_pa
    ! Check dynamic /memory and /virtual-memory properties first
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    mov     0x51C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! mem_ph
    cmp     %o2, %o5
    bne     %xcc, cif_gpl_chk_vmem
    nop
    call    sram_is_avail_name
    ldx     [%o0 + 32], %o1
    brz     %o1, cif_gpl_chk_dyn
    nop
    call    sram_build_mem_avail     ! returns nr in %o1
    nop
    sllx    %o1, 4, %o1              ! nr * 16 bytes
    ba,a    cif_gpl_ret_o1
cif_gpl_chk_vmem:
    mov     0x520, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! vmem_ph
    cmp     %o2, %o5
    bne     %xcc, cif_gpl_chk_dyn
    nop
    call    sram_is_avail_name
    ldx     [%o0 + 32], %o1
    brz     %o1, cif_gpl_chk_trans
    nop
    call    sram_build_vmem_avail    ! returns nr in %o1
    nop
    sllx    %o1, 4, %o1              ! nr * 16 bytes
    ba,a    cif_gpl_ret_o1
cif_gpl_chk_trans:
    call    sram_is_trans_name
    ldx     [%o0 + 32], %o1
    brz     %o1, cif_gpl_chk_dyn
    nop
    call    sram_count_vmem_trans    ! returns n in %o1
    nop
    sllx    %o1, 4, %o2              ! n * 16
    sllx    %o1, 3, %o1              ! n * 8
    add     %o1, %o2, %o1            ! n * 24 bytes
    ba,a    cif_gpl_ret_o1
cif_gpl_chk_dyn:
    ! O4: compute 32-bit FNV-1a hash of guest property name once into %o3
    call    sram_fnv1a_guest
    ldx     [%o0 + 32], %o1          ! returns hash in %o3
    mov     0x590, %g1
    stxa    %o3, [%o4 + %g1] 0x14    ! stash hash
    ! Check setprop SRAM overlay table (fast-skip when n_dyn_props == 0)
    mov     0x52C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5
    brz     %o5, cif_gpl_static
    nop
    ldx     [%o0 + 24], %o1
    srl     %o1, 0, %o1              ! phandle
    call    sram_dynprop_find        ! (%o1=ph, %o3=hash, %o4=sram_pa) -> %o1=entry_pa or 0
    nop
    brz     %o1, cif_gpl_static
    nop
    mov     8, %g1
    lduwa   [%o1 + %g1] 0x14, %o1    ! entry.val_len
cif_gpl_ret_o1:
    stx     %o1, [%o0 + 40]
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0
cif_gpl_static:
    ! Restore %o7, hash (%o3), and cif_pc_ref (%o4) for static OFWT lookup
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    mov     0x590, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! %o3 = FNV-1a hash
    mov     0x548, %g1
    ldxa    [%o4 + %g1] 0x14, %o4    ! %o4 = cif_pc_ref
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_gpl_notfound
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_gpl_notfound
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %g1          ! nprops
    brz     %g1, cif_gpl_notfound
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    add     %o4, %o2, %o2            ! %o2 = current prop entry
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
! Fully native in SPARC v9 ASM: dynamic /memory & /virtual-memory synthesis,
! setprop SRAM overlay, and static OFWT tree with O4 FNV-1a + O5 8-byte copy.
cif_do_getprop:
    ldx     [%o0 + 32], %o1          ! a[1] = name ptr
    brz     %o1, cif_gp_notfound
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x538, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     0x548, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    mov     %o5, %o4                 ! %o4 = sram_pa
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    mov     0x51C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! mem_ph
    cmp     %o2, %o5
    bne     %xcc, cif_gp_chk_vmem
    nop
    call    sram_is_avail_name
    ldx     [%o0 + 32], %o1
    brz     %o1, cif_gp_chk_dyn
    nop
    call    sram_build_mem_avail     ! builds OF_RANGE[0..nr-1] in OF_SRAM_WORK
    nop
    ba,a    cif_gp_emit_ranges
cif_gp_chk_vmem:
    mov     0x520, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! vmem_ph
    cmp     %o2, %o5
    bne     %xcc, cif_gp_chk_dyn
    nop
    call    sram_is_avail_name
    ldx     [%o0 + 32], %o1
    brz     %o1, cif_gp_chk_trans
    nop
    call    sram_build_vmem_avail
    nop
cif_gp_emit_ranges:
    ! %o1 = nr; sort ranges & convert end -> size in-place in OF_SRAM_WORK
    call    sram_sort_and_size_ranges
    nop
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! nr
    sllx    %o5, 4, %o5              ! val_len = nr * 16
    set     0xC800, %g1
    add     %o4, %g1, %o1            ! src_pa = sram_work_pa
    ba,a    cif_gp_copy_sram_ret
cif_gp_chk_trans:
    call    sram_is_trans_name
    ldx     [%o0 + 32], %o1
    brz     %o1, cif_gp_chk_dyn
    nop
    call    sram_emit_vmem_trans     ! writes ret[0] and copies sorted entries to guest buf
    nop
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0
cif_gp_chk_dyn:
    call    sram_fnv1a_guest
    ldx     [%o0 + 32], %o1          ! returns hash in %o3
    mov     0x590, %g1
    stxa    %o3, [%o4 + %g1] 0x14
    mov     0x52C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5
    brz     %o5, cif_gp_static
    nop
    ldx     [%o0 + 24], %o1
    srl     %o1, 0, %o1
    call    sram_dynprop_find
    nop
    brz     %o1, cif_gp_static
    nop
    mov     8, %g1
    lduwa   [%o1 + %g1] 0x14, %o5    ! val_len
    mov     4, %g1
    lduwa   [%o1 + %g1] 0x14, %o2    ! val_off
    set     0xA800, %g1
    add     %o4, %g1, %o1
    add     %o1, %o2, %o1            ! src_pa = OF_SRAM_DYN_VALS + val_off
cif_gp_copy_sram_ret:
    ! %o1 = src_pa, %o5 = val_len, %o4 = sram_pa (guard ret[0] against nrets == 0)
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, 8f
    nop
    stx     %o5, [%o0 + 56]          ! ret[0] = full val_len
8:
    brz     %o5, cif_gp_sram_done
    nop
    ldx     [%o0 + 48], %o3          ! buflen
    srlx    %o3, 32, %g1
    brnz    %g1, 1f
    nop
    cmp     %o3, %o5
    bgeu    %xcc, 1f
    nop
    mov     %o3, %o5                 ! cpy = min(val_len, buflen)
1:
    brz     %o5, cif_gp_sram_done
    nop
    ldx     [%o0 + 40], %o2          ! dst_va
    call    sram_copy_to_guest       ! (%o1=src_pa, %o2=dst_va, %o3=len)
    mov     %o5, %o3
cif_gp_sram_done:
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0
cif_gp_static:
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    mov     0x590, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! hash
    mov     0x548, %g1
    ldxa    [%o4 + %g1] 0x14, %o4    ! cif_pc_ref
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_gp_notfound
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_gp_notfound
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 28], %g1          ! nprops
    brz     %g1, cif_gp_notfound
    nop
    lduw    [%o5 + 24], %o2          ! props_off
    add     %o4, %o2, %o2            ! %o2 = current prop entry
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
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, 9f
    nop
    stx     %o5, [%o0 + 56]          ! ret[0] = full val_len
9:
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
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, 9f
    nop
    mov     -1, %o3
    stx     %o3, [%o0 + 56]
9:
    retl
    clr     %o0

! ==================== nextprop(phandle, prev, buf) ====================
! [IEEE1275] returns 1 (next written), 0 (end of list), or -1 (prev not found).
! Enumerates static OFWT properties followed by any brand-new setprop entries.
cif_do_nextprop:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x538, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     0x548, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o4            ! %o4 = tree_base
    lduw    [%o4 + 0], %o5
    set     OFW_TREE_MAGIC, %g1
    cmp     %o5, %g1
    bne     cif_np_bad
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_np_bad
    nop
    lduw    [%o4 + 8], %o5           ! nodes_off
    add     %o4, %o5, %o5
    sllx    %o2, 5, %o2
    add     %o5, %o2, %o5
    lduw    [%o5 + 24], %o2          ! props_off (0 if nprops == 0)
    lduw    [%o5 + 28], %o3          ! nprops
    brnz    %o3, cif_np_has_static
    nop
    ! Node has 0 static props: check setprop overlay directly
    clr     %o2                      ! props_base = 0
    ba,a    cif_np_no_static
cif_np_has_static:
    add     %o4, %o2, %o2            ! %o2 = props[0]
cif_np_no_static:
    ! Stash props[0] ptr (0 if none) and tree_base in SRAM for dyn continuation
    sethi   %hi(0x1FFF0000), %o5
    sllx    %o5, 12, %o5
    set     0x70000, %g1
    or      %o5, %g1, %o5            ! %o5 = sram_pa
    mov     0x5A0, %g1
    stxa    %o2, [%o5 + %g1] 0x14    ! static props_ptr
    mov     0x5A8, %g1
    stxa    %o4, [%o5 + %g1] 0x14    ! tree_base
    ldx     [%o0 + 32], %o1          ! a[1] = prev ptr
    brz     %o1, cif_np_first        ! prev == NULL -> return first property
    nop
    ldub    [%o1], %g1
    brz     %g1, cif_np_first        ! prev == "" -> return first property
    nop
    brz     %o2, cif_np_prev_in_dyn  ! no static props -> look for prev in dyn table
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
    lduw    [%o2 + 0], %o5           ! prop->name_off (0 = end sentinel -> check dyn)
    brz     %o5, cif_np_prev_in_dyn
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
    add     %o2, OFW_PROP_SZ, %o2    ! advance to next static property entry
cif_np_first:
    brz     %o2, cif_np_dyn_from0
    nop
    lduw    [%o2 + 0], %o5           ! next->name_off (0 = end of static -> check dyn)
    brz     %o5, cif_np_dyn_from0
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
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, cif_np_ret
    nop
    mov     1, %o3
    stx     %o3, [%o0 + 48]          ! ret[0] = 1 (next property written)
    ba,a    cif_np_ret
cif_np_prev_in_dyn:
    ! prev was not in static props: search setprop SRAM overlay for prev
    sethi   %hi(0x1FFF0000), %o4
    sllx    %o4, 12, %o4
    set     0x70000, %g1
    or      %o4, %g1, %o4            ! %o4 = sram_pa
    mov     0x52C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5
    brz     %o5, cif_np_bad
    nop
    call    sram_fnv1a_guest
    ldx     [%o0 + 32], %o1          ! %o3 = hash
    ldx     [%o0 + 24], %o1
    srl     %o1, 0, %o1              ! phandle
    call    sram_dynprop_find        ! %o1 = entry_pa or 0
    nop
    brz     %o1, cif_np_bad
    nop
    ! Compute start index = ((entry_pa - (sram_pa + 0xA000)) >> 6) + 1
    set     0xA000, %g1
    add     %o4, %g1, %o2
    sub     %o1, %o2, %o1
    srlx    %o1, 6, %o1
    ba      cif_np_dyn_scan
    add     %o1, 1, %o1
cif_np_dyn_from0:
    sethi   %hi(0x1FFF0000), %o4
    sllx    %o4, 12, %o4
    set     0x70000, %g1
    or      %o4, %g1, %o4            ! %o4 = sram_pa
    clr     %o1                      ! start index = 0
cif_np_dyn_scan:
    ! Scan OF_SRAM_DYN_PROPS[%o1 .. n_dyn_props-1] for matching phandle not in static list
    mov     0x52C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! n_dyn_props
cif_np_dyn_loop:
    cmp     %o1, %o5
    bgeu    %xcc, cif_np_end
    nop
    set     0xA000, %g1
    add     %o4, %g1, %o2
    sllx    %o1, 6, %g1
    add     %o2, %g1, %o2            ! %o2 = &dyn_props[idx]
    lduwa   [%o2] 0x14, %g1          ! entry.phandle
    ldx     [%o0 + 24], %o3
    srl     %o3, 0, %o3
    cmp     %g1, %o3
    bne     %xcc, cif_np_dyn_next
    nop
    ! Check if entry.name already exists in static props (if so, already enumerated)
    mov     0x5B0, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! save idx
    mov     0x5B8, %g1
    stxa    %o2, [%o4 + %g1] 0x14    ! save entry_pa
    call    sram_dyn_in_static       ! returns %o1 = 1 if duplicate, 0 if brand-new
    nop
    mov     %o1, %o3
    mov     0x5B0, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! restore idx
    mov     0x5B8, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! restore entry_pa
    mov     0x52C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! reload n_dyn_props
    brnz    %o3, cif_np_dyn_next
    nop
    ! Emit entry.name (+16) from SRAM to guest dst buf (a[2])
    add     %o2, 16, %o1
    ldx     [%o0 + 40], %o2
    clr     %o3
cif_np_dyn_copy:
    lduba   [%o1 + %o3] 0x14, %g1
    stb     %g1, [%o2 + %o3]
    brz     %g1, cif_np_copied
    nop
    ba      cif_np_dyn_copy
    add     %o3, 1, %o3
cif_np_dyn_next:
    ba      cif_np_dyn_loop
    add     %o1, 1, %o1
cif_np_end:
    ldx     [%o0 + 40], %o2          ! buf
    brz     %o2, 8f
    nop
    stb     %g0, [%o2]               ! write "" for callers using nrets=0 (Solaris)
8:
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, cif_np_ret
    nop
    stx     %g0, [%o0 + 48]          ! ret[0] = 0 (end of property list)
    ba,a    cif_np_ret
cif_np_bad:
    ldx     [%o0 + 40], %o2          ! buf
    brz     %o2, 9f
    nop
    stb     %g0, [%o2]
9:
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, cif_np_ret
    nop
    mov     -1, %o3
    stx     %o3, [%o0 + 48]          ! ret[0] = -1 (prev not found)
cif_np_ret:
    sethi   %hi(0x1FFF0000), %o4
    sllx    %o4, 12, %o4
    set     0x70000, %g1
    or      %o4, %g1, %o4
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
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
    bne     cif_p2p_err
    nop
    set     OFW_PH_BASE, %o5
    srl     %o5, 0, %o5
    sub     %o2, %o5, %o2            ! id = phandle - OFW_PH_BASE
    lduw    [%o4 + 4], %o5           ! nnodes
    cmp     %o2, %o5
    bgeu    %xcc, cif_p2p_err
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
    brz     %o5, cif_in_host_check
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

! Pure-ASM interpret handler for HostFS commands ("dir host:", "ls host:",
! "load host:", "boot host:") and unrecognized Forth strings (returns catch=0).
cif_in_host_check:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x538, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    ! Check "dir host:" (9 chars)
    ldx     [%o0 + 24], %o1
    set     s_fw_dir_host - cif_pc_ref, %o2
    add     %o4, %o2, %o2
    call    cif_prefix_match
    mov     9, %o3
    brnz    %o1, cif_in_do_dir9
    nop
    ! Check "ls host:" (8 chars)
    ldx     [%o0 + 24], %o1
    set     s_fw_ls_host - cif_pc_ref, %o2
    add     %o4, %o2, %o2
    call    cif_prefix_match
    mov     8, %o3
    brnz    %o1, cif_in_do_dir8
    nop
    ! Check "boot host:" (10 chars)
    ldx     [%o0 + 24], %o1
    set     s_fw_boot_host - cif_pc_ref, %o2
    add     %o4, %o2, %o2
    call    cif_prefix_match
    mov     10, %o3
    brnz    %o1, cif_in_do_boot
    nop
    ! Check "load host:" (10 chars)
    ldx     [%o0 + 24], %o1
    set     s_fw_load_host - cif_pc_ref, %o2
    add     %o4, %o2, %o2
    call    cif_prefix_match
    mov     10, %o3
    brnz    %o1, cif_in_do_load
    nop
    ! Unknown interpret string -> return catch = 0 (if nrets >= 1)
    clr     %o1
    ba,a    cif_in_host_ret

cif_in_do_dir9:
    ldx     [%o0 + 24], %o1
    call    ofw_hostfs_dir_asm
    add     %o1, 9, %o1
    ba      cif_in_host_ret
    clr     %o1

cif_in_do_dir8:
    ldx     [%o0 + 24], %o1
    call    ofw_hostfs_dir_asm
    add     %o1, 8, %o1
    ba      cif_in_host_ret
    clr     %o1

cif_in_do_boot:
    ldx     [%o0 + 24], %o1
    add     %o1, 10, %o1
    clr     %o2                      ! path_is_pa = 0 (guest VA)
    call    ofw_hostfs_boot_asm
    mov     1, %o3                   ! go = 1 (transfers control on success)
    ! Only reached on error -> catch = -1
    ba      cif_in_host_ret
    mov     -1, %o1

cif_in_do_load:
    ldx     [%o0 + 24], %o1
    add     %o1, 10, %o1
    clr     %o2                      ! path_is_pa = 0 (guest VA)
    call    ofw_hostfs_boot_asm
    clr     %o3                      ! go = 0 (load only)
    brnz    %o1, 1f
    nop
    ba      cif_in_host_ret
    mov     -1, %o1
1:
    clr     %o1

cif_in_host_ret:
    ! %o1 = catch value (0 or -1)
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, 2f
    nop
    ldx     [%o0 + 8], %o2           ! nargs
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o1, [%o0 + %o2]
2:
    setx    OFW_SRAM_PA, %g1, %o5
    mov     0x538, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o0

! cif_prefix_match(%o1=guest_va, %o2=rom_str, %o3=len) -> %o1=1 if match else 0
! Pure leaf: preserves %o0, %o4, %o7.
cif_prefix_match:
1:
    brz     %o3, 2f
    nop
    ldub    [%o1], %g1
    ldub    [%o2], %o5
    cmp     %g1, %o5
    bne     %xcc, cif_prefix_match_bad
    nop
    add     %o1, 1, %o1
    add     %o2, 1, %o2
    ba      1b
    sub     %o3, 1, %o3
2:
    retl
    mov     1, %o1
cif_prefix_match_bad:
    retl
    clr     %o1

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
    bleu    %xcc, cif_cmt_dtlb
    nop
    cmp     %o1, %o2
    blu     %xcc, cif_cmt_dtlb
    nop
    cmp     %o1, %o3
    bgeu    %xcc, cif_cmt_dtlb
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
    ba      cif_cmt_ret_ok
    or      %o1, %o2, %o1            ! %o1 = pa

cif_cmt_dtlb:
    ! Scan 64-entry DTLB (ASI 0x5D data, 0x5E tag) for live mapping of %o1 (va)
    mov     0x08, %g1
    ldxa    [%g1] 0x58, %o4          ! %o4 = DMMU primary_ctx & 0x1FFF
    set     0x1FFF, %g1
    and     %o4, %g1, %o4
    clr     %o3                      ! slot << 3
cif_cmt_dtlb_loop:
    ldxa    [%o3] 0x5D, %o5          ! DTLB data (TTE)
    brgez   %o5, cif_cmt_dtlb_next   ! V=0
    nop
    ldxa    [%o3] 0x5E, %o2          ! DTLB tag (VA[63:13] | ctx[12:0])
    andcc   %o5, 1, %g0              ! Global bit (bit 0)
    bne     %xcc, 1f
    nop
    set     0x1FFF, %g1
    and     %o2, %g1, %g1            ! entry ctx
    cmp     %g1, %o4
    bne     %xcc, cif_cmt_dtlb_next
    nop
1:
    mov     13, %g1
    srlx    %o5, 61, %o2
    and     %o2, 3, %o2
    add     %g1, %o2, %g1
    add     %g1, %o2, %g1
    add     %g1, %o2, %g1            ! 13 + 3*sz_bits
    mov     1, %o2
    sllx    %o2, %g1, %o2
    sub     %o2, 1, %g1              ! %g1 = page_mask
    ldxa    [%o3] 0x5E, %o2          ! reload DTLB tag
    andn    %o2, %g1, %o2            ! tag & ~mask
    andn    %o1, %g1, %o4
    cmp     %o2, %o4
    be      %xcc, cif_cmt_dtlb_hit
    nop
    mov     0x08, %g1
    ldxa    [%g1] 0x58, %o4
    set     0x1FFF, %g1
    and     %o4, %g1, %o4
cif_cmt_dtlb_next:
    add     %o3, 8, %o3
    cmp     %o3, 512
    blu     %xcc, cif_cmt_dtlb_loop
    nop
    ! Not mapped -> return catch=0, ok=0, tte_mode=(1<<63)|0x36, pa_hi=0, pa_lo=0
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2
    stx     %g0, [%o2 + 0]           ! catch = 0
    stx     %g0, [%o2 + 8]           ! ok = 0
    mov     1, %g1
    sllx    %g1, 63, %g1
    or      %g1, 0x36, %g1
    stx     %g1, [%o2 + 16]          ! tte_mode
    stx     %g0, [%o2 + 24]          ! pa_hi = 0
    stx     %g0, [%o2 + 32]          ! pa_lo = 0
    retl
    clr     %o0
cif_cmt_dtlb_hit:
    ! %o5 = TTE, %g1 = page_mask, %o1 = va
    sllx    %o5, 23, %o2
    srlx    %o2, 36, %o2
    sllx    %o2, 13, %o2             ! tte_pa = TTE & 0x000001FFFFFFE000
    andn    %o2, %g1, %o2
    and     %o1, %g1, %o1
    or      %o2, %o1, %o1            ! %o1 = pa
    mov     %o5, %o3                 ! %o3 = tte_mode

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
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14    ! save guest %o7
    mov     0x80, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! va
    mov     0x88, %g1
    stxa    %o2, [%o4 + %g1] 0x14    ! pa
    mov     0x90, %g1
    stxa    %o3, [%o4 + %g1] 0x14    ! sz
    ldx     [%o0 + 40], %o5          ! a[2] = mode
    call    cif_map_core
    nop
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0

! Internal subroutine: inserts/updates (va=+0x80, pa=+0x88, sz=+0x90, mode=%o5)
! into SRAM of_maps[] and demaps overlapping ITLB/DTLB entries.
! Preserves %o0, %o4 (sram_pa), %o7.
cif_map_core:
    ! Default mode if 0 or -1: (pa >= mem_size) ? 0x0E : 0x36
    brz     %o5, cif_map_def_mode
    nop
    cmp     %o5, -1
    bne     %xcc, cif_map_mode_ok
    nop
cif_map_def_mode:
    mov     0x88, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! pa
    ldxa    [%o4] 0x14, %g1          ! OF_SRAM_MEM_SIZE
    cmp     %o2, %g1
    bgeu    %xcc, 2f
    mov     0x0E, %o5
    mov     0x36, %o5
2:
cif_map_mode_ok:
    mov     0x98, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! stash mode
    mov     0x80, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! reload va
    mov     0x90, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! reload sz
cif_map_pass1:
    ! Pass 1: update existing entry matching (va, sz) or preserve identical-PA superset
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
    retl                             ! table full (1024)
    nop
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
    nop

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
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    ldx     [%o0 + 48], %o1          ! a[3] = virt
    ldx     [%o0 + 40], %o2          ! a[2] = size
    call    cif_unmap_core
    nop
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0

! Internal subroutine: removes [va=%o1, va+sz=%o2) from SRAM of_maps[] and demaps TLB.
! Preserves %o0, %o4 (sram_pa), %o7.
cif_unmap_core:
    set     0x1FFF, %g1
    add     %o2, %g1, %o2
    andn    %o2, %g1, %o2            ! sz = page-aligned
    brz     %o2, 4f
    nop
    andn    %o1, %g1, %o1            ! va
    add     %o1, %o2, %o2            ! end = va + sz
    cmp     %o2, %o1
    bgeu    %xcc, 2f
    nop
    mov     -1, %o2
    andn    %o2, %g1, %o2            ! saturate on wrap
2:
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
4:
    retl
    nop

! ==================== claim(va, size, align) ====================
! [IEEE1275] Allocates virtual + physical memory and maps into SRAM of_maps[].
cif_do_claim:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    ldx     [%o0 + 24], %o1          ! va
    ldx     [%o0 + 32], %o2          ! sz
    ldx     [%o0 + 40], %o3          ! align
    brnz    %o3, cif_cl_alloc_va
    nop
    brz     %o1, cif_cl_alloc_va
    nop
    ! Fixed VA (align == 0 && va != 0): al = 4M if sz >= 4M && (va & 0x3FFFFF) == 0 else 8K
    mov     0x5D8, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! stash va
    set     0x400000, %o5
    cmp     %o2, %o5
    blu     %xcc, 1f
    nop
    sub     %o5, 1, %g1
    andcc   %o1, %g1, %g0
    be      %xcc, 2f
    nop
1:
    set     0x2000, %o5
2:
    mov     %o2, %o1                 ! sz
    call    sram_phys_alloc          ! (%o1=sz, %o2=al) -> %o1=pa
    mov     %o5, %o2
    ba,a    cif_cl_have_pa
cif_cl_alloc_va:
    ! align != 0 || va == 0: al = max(align, 8192)
    set     0x2000, %o5
    cmp     %o3, %o5
    bgeu    %xcc, 3f
    nop
    mov     %o5, %o3
3:
    mov     0x508, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! virt_next
    sub     %o3, 1, %g1
    add     %o1, %g1, %o1
    andn    %o1, %g1, %o1            ! aligned va
    mov     0x5D8, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! stash va
    set     0x1FFF, %g1
    add     %o2, %g1, %o5
    andn    %o5, %g1, %o5            ! aligned sz
    add     %o1, %o5, %o1            ! new virt_next
    mov     0x508, %g1
    stxa    %o1, [%o4 + %g1] 0x14
    mov     %o2, %o1                 ! sz
    call    sram_phys_alloc          ! (%o1=sz, %o2=al) -> %o1=pa
    mov     %o3, %o2
cif_cl_have_pa:
    brz     %o1, cif_cl_fail
    nop
    ! Map (va, pa, sz, 0x36) via cif_map_core
    set     0x1FFF, %g1
    andn    %o1, %g1, %o2            ! aligned pa
    mov     0x88, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    mov     0x5D8, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! va
    set     0x1FFF, %g1
    andn    %o1, %g1, %o2
    mov     0x80, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    ldx     [%o0 + 32], %o3          ! sz
    set     0x1FFF, %g1
    add     %o3, %g1, %o3
    andn    %o3, %g1, %o3
    brz     %o3, 4f
    nop
    mov     0x90, %g1
    stxa    %o3, [%o4 + %g1] 0x14
    call    cif_map_core
    mov     0x36, %o5
4:
    mov     0x5D8, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! return va
    ba,a    cif_cl_ret
cif_cl_fail:
    mov     -1, %o1
cif_cl_ret:
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o1, [%o0 + %o2]
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0

! ==================== release(va, size) ====================
cif_do_release:
    ldx     [%o0 + 32], %o2          ! a[1] = size
    brz     %o2, cif_rel_noop
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    ldx     [%o0 + 24], %o1          ! a[0] = va
    call    cif_unmap_core
    nop
    ldx     [%o0 + 24], %o1
    call    sram_virt_release
    ldx     [%o0 + 32], %o2
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
cif_rel_noop:
    retl
    clr     %o0

! ==================== call-method("claim", ih, ...) ====================
cif_cm_claim:
    ldx     [%o0 + 8], %o5           ! nargs
    cmp     %o5, 4
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    sllx    %o5, 3, %o2
    add     %o2, 24, %o2
    stx     %g0, [%o0 + %o2]         ! catch = 0
1:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    ldx     [%o0 + 32], %o1          ! a[1] = ih
    srl     %o1, 0, %o1
    set     OFW_IH_MEMORY, %o2
    srl     %o2, 0, %o2
    cmp     %o1, %o2
    bne     %xcc, cif_cmc_mmu
    nop
    ! Memory claim: a[2] = align
    ldx     [%o0 + 40], %o2          ! align
    brz     %o2, cif_cmc_mem_fixed
    nop
    ! align != 0: sz = (nargs >= 5) ? ((a[3]<<32)|(a[4]&0xFFFFFFFF)) : a[3]
    ldx     [%o0 + 48], %o1          ! a[3]
    cmp     %o5, 5
    bl      %xcc, 2f
    nop
    sllx    %o1, 32, %o1
    ldx     [%o0 + 56], %o3          ! a[4]
    srl     %o3, 0, %o3
    or      %o1, %o3, %o1
2:
    call    sram_phys_alloc          ! (%o1=sz, %o2=align) -> %o1=pa
    nop
    ba,a    cif_cmc_mem_ret
cif_cmc_mem_fixed:
    ! align == 0:
    !   sz = (nargs >= 7) ? ((a[3]<<32)|a[4]) : a[3]
    !   pa = (nargs >= 7) ? ((a[5]<<32)|a[6]) : (nargs >= 6) ? ((a[4]<<32)|a[5]) : a[4]
    ldx     [%o0 + 48], %o2          ! sz = a[3]
    cmp     %o5, 7
    bl      %xcc, 3f
    nop
    sllx    %o2, 32, %o2
    ldx     [%o0 + 56], %o3
    srl     %o3, 0, %o3
    or      %o2, %o3, %o2            ! 64-bit sz
    ldx     [%o0 + 64], %o1          ! a[5]
    sllx    %o1, 32, %o1
    ldx     [%o0 + 72], %o3          ! a[6]
    srl     %o3, 0, %o3
    ba      4f
    or      %o1, %o3, %o1            ! 64-bit pa
3:
    ldx     [%o0 + 56], %o1          ! a[4]
    cmp     %o5, 6
    bl      %xcc, 4f
    nop
    sllx    %o1, 32, %o1
    ldx     [%o0 + 64], %o3          ! a[5]
    srl     %o3, 0, %o3
    or      %o1, %o3, %o1
4:
    mov     0x5D8, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! preserve pa across record_used
    call    sram_phys_record_used    ! (%o1=pa, %o2=sz)
    nop
    mov     0x5D8, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! reload pa
cif_cmc_mem_ret:
    ! Store pa_hi, pa_lo into ret[1], ret[2]
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2            ! %o2 = ret_va
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 2
    bl      %xcc, cif_cmc_done
    nop
    srlx    %o1, 32, %o5
    stx     %o5, [%o2 + 8]           ! ret[1] = pa_hi
    cmp     %o3, 3
    bl      %xcc, cif_cmc_done
    nop
    srl     %o1, 0, %o5
    stx     %o5, [%o2 + 16]          ! ret[2] = pa_lo
    ba,a    cif_cmc_done
cif_cmc_mmu:
    ! MMU claim: a[2] = align, a[3] = sz, a[4] = va (if nargs >= 5)
    ldx     [%o0 + 40], %o2          ! align
    ldx     [%o0 + 48], %o3          ! sz
    clr     %o1                      ! va = 0
    cmp     %o5, 5
    bl      %xcc, 5f
    nop
    ldx     [%o0 + 56], %o1          ! a[4] = va
5:
    brz     %o2, 6f
    nop
    ! align != 0: va = align_up(virt_next, align); virt_next = va + page_align(sz)
    mov     0x508, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! virt_next
    sub     %o2, 1, %g1
    add     %o1, %g1, %o1
    andn    %o1, %g1, %o1            ! aligned va
    set     0x1FFF, %g1
    add     %o3, %g1, %o5
    andn    %o5, %g1, %o5            ! page-aligned sz
    add     %o1, %o5, %o5
    mov     0x508, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! update virt_next
6:
    mov     0x5D8, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! stash va
    call    sram_virt_record_used    ! (%o1=va, %o2=sz)
    mov     %o3, %o2
    mov     0x5D8, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! reload va
    ldx     [%o0 + 16], %o3
    cmp     %o3, 2
    bl      %xcc, cif_cmc_done
    nop
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    add     %o0, %o2, %o2
    stx     %o1, [%o2 + 8]           ! ret[1] = va
cif_cmc_done:
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0

! ==================== call-method("SUNW,retain", ih, align, sz, ...) ====================
cif_cm_retain:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 4
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o3
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    sllx    %o5, 3, %o2
    add     %o2, 24, %o2
    stx     %g0, [%o0 + %o2]         ! catch = 0
1:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    ldx     [%o0 + 48], %o1          ! a[3] = sz
    call    sram_phys_alloc          ! (%o1=sz, %o2=align) -> %o1=pa
    ldx     [%o0 + 40], %o2          ! a[2] = align
    ba,a    cif_cmc_mem_ret

! ==================== call-method("release", ih, sz, va) ====================
cif_cm_release:
    ldx     [%o0 + 8], %o5
    cmp     %o5, 2
    bl      %xcc, cif_fallback
    nop
    ldx     [%o0 + 16], %o3
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    sllx    %o5, 3, %o2
    add     %o2, 24, %o2
    stx     %g0, [%o0 + %o2]         ! catch = 0
1:
    cmp     %o5, 4
    bl      %xcc, cif_cm_done
    nop
    ldx     [%o0 + 32], %o1          ! a[1] = ih
    srl     %o1, 0, %o1
    set     OFW_IH_MMU, %o2
    srl     %o2, 0, %o2
    cmp     %o1, %o2
    bne     %xcc, cif_cm_done
    nop
    ldx     [%o0 + 40], %o2          ! a[2] = sz
    brz     %o2, cif_cm_done
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    ldx     [%o0 + 48], %o1          ! a[3] = va
    call    cif_unmap_core
    nop
    ldx     [%o0 + 48], %o1
    call    sram_virt_release
    ldx     [%o0 + 40], %o2
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0

! ==================== setprop(phandle, name, buf, len) ====================
! Stores/updates mutated property in SRAM overlay table (OF_SRAM_DYN_PROPS / VALS).
cif_do_setprop:
    ldx     [%o0 + 32], %o1          ! a[1] = name ptr
    brz     %o1, cif_sp_err_direct
    nop
    ! Validate phandle against OFWT tree nnodes
    ldx     [%o4 + (cif_tree_rel - cif_pc_ref)], %g1
    add     %o4, %g1, %o5            ! tree_base
    lduw    [%o5 + 0], %o3
    set     OFW_TREE_MAGIC, %g1
    cmp     %o3, %g1
    bne     cif_sp_err_direct
    nop
    ldx     [%o0 + 24], %o2          ! a[0] = phandle
    srl     %o2, 0, %o2
    set     OFW_PH_BASE, %o3
    srl     %o3, 0, %o3
    sub     %o2, %o3, %o2
    lduw    [%o5 + 4], %o3           ! nnodes
    cmp     %o2, %o3
    bgeu    %xcc, cif_sp_err_direct
    nop
    ! Valid phandle -> switch to SRAM and save %o7
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o4
    mov     0x538, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    call    sram_fnv1a_guest         ! (%o1=name) -> %o3=hash
    nop
    mov     0x590, %g1
    stxa    %o3, [%o4 + %g1] 0x14    ! stash hash
    ldx     [%o0 + 24], %o1
    srl     %o1, 0, %o1              ! phandle
    call    sram_dynprop_find        ! (%o1=ph, %o3=hash, %o4=sram_pa) -> %o1=entry_pa or 0
    nop
    brnz    %o1, cif_sp_have_slot
    nop
    ! Allocate new overlay slot (max 32)
    mov     0x52C, %g1
    lduwa   [%o4 + %g1] 0x14, %o2    ! idx = n_dyn_props
    cmp     %o2, 32
    bgeu    %xcc, cif_sp_err
    nop
    add     %o2, 1, %o3
    stwa    %o3, [%o4 + %g1] 0x14    ! n_dyn_props++
    set     0xA000, %g1
    add     %o4, %g1, %o1
    sllx    %o2, 6, %g1              ! idx * 64
    add     %o1, %g1, %o1            ! %o1 = entry_pa
    ldx     [%o0 + 24], %o3
    srl     %o3, 0, %o3
    stwa    %o3, [%o1] 0x14          ! +0: phandle
    sllx    %o2, 8, %o3              ! val_off = idx * 256
    mov     4, %g1
    stwa    %o3, [%o1 + %g1] 0x14    ! +4: val_off
    mov     0x590, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! hash
    mov     12, %g1
    stwa    %o3, [%o1 + %g1] 0x14    ! +12: name_hash
    ! Copy property name (max 31 bytes + NUL) to entry + 16
    ldx     [%o0 + 32], %o2          ! guest name ptr
    add     %o1, 16, %o5             ! dst = entry.name
    clr     %o3
cif_sp_copy_name:
    ldub    [%o2 + %o3], %g1
    stba    %g1, [%o5 + %o3] 0x14
    brz     %g1, cif_sp_have_slot
    nop
    add     %o3, 1, %o3
    cmp     %o3, 31
    blu     %xcc, cif_sp_copy_name
    nop
    stba    %g0, [%o5 + %o3] 0x14
cif_sp_have_slot:
    ! %o1 = entry_pa; clamp plen = (uint32)a[3] to <= 256
    ldx     [%o0 + 48], %o2          ! a[3] = len
    srl     %o2, 0, %o2
    cmp     %o2, 256
    bleu    %xcc, 1f
    nop
    mov     256, %o2
1:
    mov     8, %g1
    stwa    %o2, [%o1 + %g1] 0x14    ! +8: val_len = plen
    mov     4, %g1
    lduwa   [%o1 + %g1] 0x14, %o3    ! val_off
    set     0xA800, %g1
    add     %o4, %g1, %o5
    add     %o5, %o3, %o5            ! dst_pa = OF_SRAM_DYN_VALS + val_off
    ldx     [%o0 + 40], %o1          ! a[2] = guest src buf
    clr     %o3
cif_sp_copy_val:
    cmp     %o3, %o2
    bgeu    %xcc, cif_sp_done
    nop
    ldub    [%o1 + %o3], %g1
    stba    %g1, [%o5 + %o3] 0x14
    ba      cif_sp_copy_val
    add     %o3, 1, %o3
cif_sp_done:
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, 9f
    nop
    stx     %o2, [%o0 + 56]          ! ret[0] = plen
9:
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    clr     %o0
cif_sp_err:
    mov     0x538, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
cif_sp_err_direct:
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, 9f
    nop
    mov     -1, %o3
    stx     %o3, [%o0 + 56]
9:
    retl
    clr     %o0

! ==================== Wave 5 SRAM Allocator & Dynamic Property Helpers ====================
! All helpers preserve %o0 (CIF args_va) and %o4 (sram_pa = 0x1FFF0070000).

! sram_phys_alloc(%o1=sz, %o2=align, %o4=sram_pa) -> %o1=pa (0 on failure)
sram_phys_alloc:
    set     0x2000, %o5
    cmp     %o2, %o5
    bgeu    %xcc, 1f
    nop
    mov     %o5, %o2                 ! al = max(align, 8192)
1:
    set     0x1FFF, %g1
    add     %o1, %g1, %o1
    andn    %o1, %g1, %o1            ! rsz = page-aligned sz
    brnz    %o1, 2f
    nop
    mov     %o5, %o1                 ! rsz == 0 -> 8192
2:
    ldxa    [%o4] 0x14, %o5          ! mem_size
    mov     0x510, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! phys_limit
    brz     %o3, 3f
    nop
    cmp     %o3, %o5
    bgu     %xcc, 3f
    nop
    mov     %o3, %o5                 ! lim = phys_limit
3:
    mov     0x500, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! phys_next
    sub     %o2, 1, %g1
    add     %o3, %g1, %o3
    andn    %o3, %g1, %o3            ! aligned pa
    add     %o3, %o1, %o2            ! end = pa + rsz
    cmp     %o2, %o3
    blu     %xcc, 4f                 ! wrap overflow
    nop
    cmp     %o2, %o5
    bgu     %xcc, 4f                 ! end > lim
    nop
    mov     0x500, %g1
    stxa    %o2, [%o4 + %g1] 0x14    ! phys_next = end
    retl
    mov     %o3, %o1
4:
    retl
    clr     %o1

! sram_phys_record_used(%o1=start, %o2=sz, %o4=sram_pa)
sram_phys_record_used:
    set     0x1FFF, %g1
    add     %o2, %g1, %o2
    andn    %o2, %g1, %o2
    brnz    %o2, 1f
    nop
    set     0x2000, %o2
1:
    andn    %o1, %g1, %o1
    add     %o1, %o2, %o2            ! end = start + rsz
    cmp     %o2, %o1
    bleu    %xcc, 2f
    nop
    mov     0x524, %g1
    lduwa   [%o4 + %g1] 0x14, %o3    ! n_phys_used
    cmp     %o3, 128
    bgeu    %xcc, 2f
    nop
    set     0x8800, %o5
    add     %o4, %o5, %o5
    sllx    %o3, 4, %g1
    add     %o5, %g1, %o5
    stxa    %o1, [%o5] 0x14
    mov     8, %g1
    stxa    %o2, [%o5 + %g1] 0x14
    add     %o3, 1, %o3
    mov     0x524, %g1
    stwa    %o3, [%o4 + %g1] 0x14
2:
    retl
    nop

! sram_virt_record_used(%o1=start, %o2=sz, %o4=sram_pa)
sram_virt_record_used:
    set     0x1FFF, %g1
    add     %o2, %g1, %o2
    andn    %o2, %g1, %o2
    brnz    %o2, 1f
    nop
    set     0x2000, %o2
1:
    andn    %o1, %g1, %o1
    add     %o1, %o2, %o2
    cmp     %o2, %o1
    bgeu    %xcc, 2f
    nop
    mov     -1, %o2
    andn    %o2, %g1, %o2            ! saturate 0xFFFFFFFFFFFFE000
2:
    cmp     %o2, %o1
    bleu    %xcc, 6f
    nop
    mov     0x528, %g1
    lduwa   [%o4 + %g1] 0x14, %o3    ! n_virt_used
    set     0x9000, %o5
    add     %o4, %o5, %o5
    brz     %o3, 5f
    nop
    sllx    %o3, 4, %g1
    add     %o5, %g1, %g1
    mov     0x550, %o3
    stxa    %g1, [%o4 + %o3] 0x14    ! loop_end
3:
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o3    ! cur.end
    cmp     %o3, %o1
    blu     %xcc, 4f
    nop
    ldxa    [%o5] 0x14, %g1          ! cur.start
    cmp     %g1, %o2
    bgu     %xcc, 4f
    nop
    ! Coalesce overlapping/adjacent range
    cmp     %o1, %g1
    bgeu    %xcc, 7f
    nop
    stxa    %o1, [%o5] 0x14
7:
    cmp     %o2, %o3
    bleu    %xcc, 6f
    nop
    mov     8, %g1
    stxa    %o2, [%o5 + %g1] 0x14
    retl
    nop
4:
    add     %o5, 16, %o5
    mov     0x550, %g1
    ldxa    [%o4 + %g1] 0x14, %o3
    cmp     %o5, %o3
    blu     %xcc, 3b
    nop
5:
    mov     0x528, %g1
    lduwa   [%o4 + %g1] 0x14, %o3
    cmp     %o3, 256
    bgeu    %xcc, 6f
    nop
    set     0x9000, %o5
    add     %o4, %o5, %o5
    sllx    %o3, 4, %g1
    add     %o5, %g1, %o5
    stxa    %o1, [%o5] 0x14
    mov     8, %g1
    stxa    %o2, [%o5 + %g1] 0x14
    add     %o3, 1, %o3
    mov     0x528, %g1
    stwa    %o3, [%o4 + %g1] 0x14
6:
    retl
    nop

! sram_virt_release(%o1=start, %o2=sz, %o4=sram_pa)
! Uses level-2 saved %o7 at +0x540 to call sram_range_subtract.
sram_virt_release:
    set     0x1FFF, %g1
    add     %o2, %g1, %o2
    andn    %o2, %g1, %o2
    brz     %o2, 2f
    nop
    andn    %o1, %g1, %o1
    add     %o1, %o2, %o2
    cmp     %o2, %o1
    bgeu    %xcc, 1f
    nop
    mov     -1, %o2
    andn    %o2, %g1, %o2
1:
    mov     0x540, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    set     0x9000, %o5
    add     %o4, %o5, %o5
    mov     0x550, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! arr_pa = OF_SRAM_VIRT_USED
    mov     0x528, %g1
    lduwa   [%o4 + %g1] 0x14, %o5
    mov     0x558, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! nr
    mov     256, %o5
    mov     0x560, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! max_r = 256
    mov     0x568, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! s
    mov     0x570, %g1
    stxa    %o2, [%o4 + %g1] 0x14    ! e
    call    sram_range_subtract
    nop
    mov     0x528, %g1
    stwa    %o1, [%o4 + %g1] 0x14    ! store updated n_virt_used
    mov     0x540, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
2:
    retl
    nop

! sram_range_subtract: subtracts [s=+0x568, e=+0x570) from OF_RANGE array at
! [arr_pa=+0x550, nr=+0x558, max_r=+0x560]. Returns updated nr in %o1 & +0x558.
sram_range_subtract:
    mov     0x568, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! s
    mov     0x570, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! e
    cmp     %o2, %o1
    bleu    %xcc, srs_done
    nop
    clr     %o3                      ! i = 0
srs_loop:
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! nr
    cmp     %o3, %o5
    bgeu    %xcc, srs_done
    nop
    mov     0x550, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! arr_pa
    sllx    %o3, 4, %g1
    add     %o5, %g1, %o5            ! elem_pa = &arr[i]
    ldxa    [%o5] 0x14, %o1          ! rs
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o2    ! re
    mov     0x568, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! s
    cmp     %o2, %g1
    bleu    %xcc, srs_inc            ! re <= s
    nop
    mov     0x570, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! e
    cmp     %o1, %g1
    bgeu    %xcc, srs_inc            ! rs >= e
    nop
    ! Overlap! Check rs >= s
    mov     0x568, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! s
    cmp     %o1, %g1
    blu     %xcc, srs_rs_lt_s
    nop
    ! rs >= s: check re <= e
    mov     0x570, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! e
    cmp     %o2, %g1
    bgu     %xcc, srs_trim_start
    nop
    ! Fully covered: arr[i] = arr[--nr] (do NOT increment i)
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! nr
    sub     %o1, 1, %o1
    stxa    %o1, [%o4 + %g1] 0x14    ! nr--
    mov     0x550, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! arr_pa
    sllx    %o1, 4, %g1
    add     %o2, %g1, %o2            ! last_pa = &arr[nr]
    ldxa    [%o2] 0x14, %g1
    stxa    %g1, [%o5] 0x14
    mov     8, %o1
    ldxa    [%o2 + %o1] 0x14, %g1
    ba      srs_loop
    stxa    %g1, [%o5 + %o1] 0x14
srs_trim_start:
    ! rs >= s && re > e -> arr[i].start = e
    stxa    %g1, [%o5] 0x14
    ba,a    srs_inc
srs_rs_lt_s:
    ! rs < s -> arr[i].end = s (%g1 already holds s)
    mov     8, %o1
    stxa    %g1, [%o5 + %o1] 0x14
    mov     0x570, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! e
    cmp     %o2, %g1
    bleu    %xcc, srs_inc            ! re <= e
    nop
    ! Split (rs < s && re > e): append {e, re} if nr < max_r
    mov     0x558, %o1
    ldxa    [%o4 + %o1] 0x14, %o1    ! nr
    mov     0x560, %o5
    ldxa    [%o4 + %o5] 0x14, %o5    ! max_r
    cmp     %o1, %o5
    bgeu    %xcc, srs_inc
    nop
    mov     0x550, %o5
    ldxa    [%o4 + %o5] 0x14, %o5    ! arr_pa
    sllx    %o1, 4, %o1
    add     %o5, %o1, %o5            ! &arr[nr]
    stxa    %g1, [%o5] 0x14          ! start = e
    mov     8, %g1
    stxa    %o2, [%o5 + %g1] 0x14    ! end = re
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    add     %o1, 1, %o1
    stxa    %o1, [%o4 + %g1] 0x14    ! nr++
srs_inc:
    ba      srs_loop
    add     %o3, 1, %o3
srs_done:
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    retl
    nop

! sram_build_mem_avail(%o4=sram_pa) -> builds OF_RANGE[0..nr-1] in OF_SRAM_WORK, returns nr in %o1
sram_build_mem_avail:
    mov     0x540, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    set     0xC800, %o5
    add     %o4, %o5, %o5            ! work_pa
    mov     0x550, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! arr_pa
    stxa    %g0, [%o5] 0x14          ! r[0].start = 0
    ldxa    [%o4] 0x14, %o1          ! mem_size
    mov     8, %g1
    stxa    %o1, [%o5 + %g1] 0x14    ! r[0].end = mem_size
    mov     1, %o1
    mov     0x558, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! nr = 1
    mov     128, %o1
    mov     0x560, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! max_r = 128
    ! Subtract [0, phys_lo_end)
    mov     0x500, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! phys_next
    mov     0x518, %g1
    lduwa   [%o4 + %g1] 0x14, %o2    ! align_4m
    brz     %o2, 1f
    nop
    set     0x3FFFFF, %g1
    add     %o1, %g1, %o1
    andn    %o1, %g1, %o1
1:
    mov     0x568, %g1
    stxa    %g0, [%o4 + %g1] 0x14    ! s = 0
    mov     0x570, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! e = phys_lo_end
    call    sram_range_subtract
    nop
    ! Subtract each entry in OF_SRAM_PHYS_USED[0..n_phys_used-1]
    clr     %o1
    mov     0x578, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! loop idx = 0
2:
    mov     0x578, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    mov     0x524, %g1
    lduwa   [%o4 + %g1] 0x14, %o2    ! n_phys_used
    cmp     %o1, %o2
    bgeu    %xcc, 3f
    nop
    set     0x8800, %o5
    add     %o4, %o5, %o5
    sllx    %o1, 4, %g1
    add     %o5, %g1, %o5
    ldxa    [%o5] 0x14, %o2          ! start
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o3    ! end
    mov     0x568, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    mov     0x570, %g1
    stxa    %o3, [%o4 + %g1] 0x14
    add     %o1, 1, %o1
    mov     0x578, %g1
    stxa    %o1, [%o4 + %g1] 0x14
    call    sram_range_subtract
    nop
    ba,a    2b
3:
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! return nr
    mov     0x540, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    nop

! sram_build_vmem_avail(%o4=sram_pa) -> builds OF_RANGE[0..nr-1] in OF_SRAM_WORK, returns nr in %o1
sram_build_vmem_avail:
    mov     0x540, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    set     0xC800, %o5
    add     %o4, %o5, %o5            ! work_pa
    mov     0x550, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! arr_pa
    ! r[0] = { 0x0, 0x0000080000000000 }
    stxa    %g0, [%o5] 0x14
    mov     1, %o1
    sllx    %o1, 43, %o1             ! 0x0000080000000000
    mov     8, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    ! r[1] = { 0xFFFFF80000000000, 0xFFFFFFFFFFFFE000 }
    sub     %g0, %o1, %o1            ! 0xFFFFF80000000000
    mov     16, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    set     0x1FFF, %g1
    mov     -1, %o1
    andn    %o1, %g1, %o1            ! 0xFFFFFFFFFFFFE000
    mov     24, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     2, %o1
    mov     0x558, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! nr = 2
    mov     256, %o1
    mov     0x560, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! max_r = 256
    ! Subtract each active entry in OF_SRAM_MAPS[0..of_map_count-1]
    mov     0x578, %g1
    stxa    %g0, [%o4 + %g1] 0x14    ! loop idx = 0
1:
    mov     0x578, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o2    ! of_map_count
    cmp     %o1, %o2
    bgeu    %xcc, 3f
    nop
    add     %o1, 1, %o3
    mov     0x578, %g1
    stxa    %o3, [%o4 + %g1] 0x14
    add     %o4, 0x800, %o5
    sllx    %o1, 5, %g1
    add     %o5, %g1, %o5
    mov     16, %g1
    ldxa    [%o5 + %g1] 0x14, %o3    ! msz
    brz     %o3, 1b
    nop
    ldxa    [%o5] 0x14, %o2          ! mva
    add     %o2, %o3, %o3            ! mend
    cmp     %o3, %o2
    bgeu    %xcc, 2f
    nop
    set     0x1FFF, %g1
    mov     -1, %o3
    andn    %o3, %g1, %o3
2:
    mov     0x568, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    mov     0x570, %g1
    stxa    %o3, [%o4 + %g1] 0x14
    call    sram_range_subtract
    nop
    ba,a    1b
3:
    ! Subtract each entry in OF_SRAM_VIRT_USED[0..n_virt_used-1]
    mov     0x578, %g1
    stxa    %g0, [%o4 + %g1] 0x14
4:
    mov     0x578, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    mov     0x528, %g1
    lduwa   [%o4 + %g1] 0x14, %o2    ! n_virt_used
    cmp     %o1, %o2
    bgeu    %xcc, 5f
    nop
    set     0x9000, %o5
    add     %o4, %o5, %o5
    sllx    %o1, 4, %g1
    add     %o5, %g1, %o5
    ldxa    [%o5] 0x14, %o2
    mov     8, %g1
    ldxa    [%o5 + %g1] 0x14, %o3
    mov     0x568, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    mov     0x570, %g1
    stxa    %o3, [%o4 + %g1] 0x14
    add     %o1, 1, %o1
    mov     0x578, %g1
    stxa    %o1, [%o4 + %g1] 0x14
    call    sram_range_subtract
    nop
    ba,a    4b
5:
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o1
    mov     0x540, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    nop

! sram_sort_and_size_ranges(%o4=sram_pa): sorts OF_RANGE[0..nr-1] in OF_SRAM_WORK
! by unsigned start, then converts end -> size = end - start in-place.
sram_sort_and_size_ranges:
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! nr
    cmp     %o5, 2
    blu     %xcc, ssr_to_size
    nop
    mov     1, %o3                   ! i = 1
ssr_outer:
    cmp     %o3, %o5
    bgeu    %xcc, ssr_to_size
    nop
    set     0xC800, %o1
    add     %o4, %o1, %o1            ! base = work_pa
    sllx    %o3, 4, %g1
    add     %o1, %g1, %o2            ! &r[i]
    ldxa    [%o2] 0x14, %g1          ! key.start
    mov     0x580, %o1
    stxa    %g1, [%o4 + %o1] 0x14
    mov     8, %o1
    ldxa    [%o2 + %o1] 0x14, %g1    ! key.end
    mov     0x588, %o1
    stxa    %g1, [%o4 + %o1] 0x14
    mov     %o3, %o2                 ! j = i
ssr_inner:
    brz     %o2, ssr_place
    nop
    sub     %o2, 1, %o1              ! j - 1
    set     0xC800, %g1
    add     %o4, %g1, %g1
    sllx    %o1, 4, %o1
    add     %g1, %o1, %o1            ! &r[j - 1]
    ldxa    [%o1] 0x14, %o5          ! r[j-1].start
    mov     0x580, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! key.start
    cmp     %o5, %g1
    bleu    %xcc, ssr_place
    nop
    ! r[j] = r[j - 1]
    mov     16, %g1
    stxa    %o5, [%o1 + %g1] 0x14    ! r[j].start = r[j-1].start
    mov     8, %g1
    ldxa    [%o1 + %g1] 0x14, %o5    ! r[j-1].end
    mov     24, %g1
    stxa    %o5, [%o1 + %g1] 0x14    ! r[j].end = r[j-1].end
    ba      ssr_inner
    sub     %o2, 1, %o2
ssr_place:
    set     0xC800, %o1
    add     %o4, %o1, %o1
    sllx    %o2, 4, %g1
    add     %o1, %g1, %o1            ! &r[j]
    mov     0x580, %g1
    ldxa    [%o4 + %g1] 0x14, %o2
    stxa    %o2, [%o1] 0x14
    mov     0x588, %g1
    ldxa    [%o4 + %g1] 0x14, %o2
    mov     8, %g1
    stxa    %o2, [%o1 + %g1] 0x14
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! reload nr
    ba      ssr_outer
    add     %o3, 1, %o3
ssr_to_size:
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! nr
    set     0xC800, %o1
    add     %o4, %o1, %o1
    clr     %o2
ssr_sz_loop:
    cmp     %o2, %o5
    bgeu    %xcc, 1f
    nop
    ldxa    [%o1] 0x14, %o3          ! start
    mov     8, %g1
    ldxa    [%o1 + %g1] 0x14, %g1    ! end
    sub     %g1, %o3, %g1            ! size = end - start
    mov     8, %o3
    stxa    %g1, [%o1 + %o3] 0x14
    add     %o1, 16, %o1
    ba      ssr_sz_loop
    add     %o2, 1, %o2
1:
    retl
    nop

! sram_count_vmem_trans(%o4=sram_pa) -> returns active of_maps[] count in %o1
sram_count_vmem_trans:
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o2    ! of_map_count
    add     %o4, 0x800, %o3
    clr     %o1                      ! active count
    clr     %o5                      ! idx
1:
    cmp     %o5, %o2
    bgeu    %xcc, 2f
    nop
    mov     16, %g1
    ldxa    [%o3 + %g1] 0x14, %g1
    brz     %g1, 3f
    nop
    add     %o1, 1, %o1
3:
    add     %o3, 32, %o3
    ba      1b
    add     %o5, 1, %o5
2:
    retl
    nop

! sram_emit_vmem_trans(%o0=args_va, %o4=sram_pa): collects active of_maps[]
! indices into OF_SRAM_WORK, sorts by VA, writes ret[0]=n*24, copies min(n*24,buflen).
sram_emit_vmem_trans:
    mov     0x540, %g1
    stxa    %o7, [%o4 + %g1] 0x14
    ! 1. Collect active slot indices as uint32 into OF_SRAM_WORK (+0xC800)
    mov     0x30, %g1
    lduwa   [%o4 + %g1] 0x14, %o2    ! of_map_count
    add     %o4, 0x800, %o3          ! map_cur
    set     0xC800, %o1
    add     %o4, %o1, %o1            ! work_cur
    clr     %o5                      ! slot idx
    clr     %g1
    mov     0x558, %g1
    stxa    %g0, [%o4 + %g1] 0x14    ! n = 0
svt_collect:
    cmp     %o5, %o2
    bgeu    %xcc, svt_sort
    nop
    mov     16, %g1
    ldxa    [%o3 + %g1] 0x14, %g1
    brz     %g1, svt_cnext
    nop
    stwa    %o5, [%o1] 0x14          ! work[n] = slot idx
    add     %o1, 4, %o1
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %g1
    add     %g1, 1, %g1
    mov     0x558, %o1
    stxa    %g1, [%o4 + %o1] 0x14
    ! Recompute work_cur = sram_pa + 0xC800 + n * 4
    set     0xC800, %o1
    add     %o4, %o1, %o1
    sllx    %g1, 2, %g1
    add     %o1, %g1, %o1
svt_cnext:
    add     %o3, 32, %o3
    ba      svt_collect
    add     %o5, 1, %o5
svt_sort:
    ! 2. Insertion-sort n uint32 indices in OF_SRAM_WORK by of_maps[idx].va
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! n
    cmp     %o5, 2
    blu     %xcc, svt_emit
    nop
    mov     1, %o3                   ! i = 1
svt_souter:
    cmp     %o3, %o5
    bgeu    %xcc, svt_emit
    nop
    set     0xC800, %o1
    add     %o4, %o1, %o1
    sllx    %o3, 2, %g1
    lduwa   [%o1 + %g1] 0x14, %o2    ! key_idx = work[i]
    mov     0x578, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    add     %o4, 0x800, %o1
    sllx    %o2, 5, %g1
    ldxa    [%o1 + %g1] 0x14, %o2    ! key_va = of_maps[key_idx].va
    mov     0x580, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    mov     %o3, %o2                 ! j = i
svt_sinner:
    brz     %o2, svt_splace
    nop
    sub     %o2, 1, %o1              ! j - 1
    set     0xC800, %g1
    add     %o4, %g1, %g1
    sllx    %o1, 2, %o1
    add     %g1, %o1, %o1            ! &work[j - 1]
    lduwa   [%o1] 0x14, %o5          ! prev_idx
    add     %o4, 0x800, %g1
    sllx    %o5, 5, %o5
    ldxa    [%g1 + %o5] 0x14, %o5    ! prev_va
    mov     0x580, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! key_va
    cmp     %o5, %g1
    bleu    %xcc, svt_splace
    nop
    lduwa   [%o1] 0x14, %o5          ! reload prev_idx
    mov     4, %g1
    stwa    %o5, [%o1 + %g1] 0x14    ! work[j] = prev_idx
    ba      svt_sinner
    sub     %o2, 1, %o2
svt_splace:
    set     0xC800, %o1
    add     %o4, %o1, %o1
    sllx    %o2, 2, %g1
    mov     0x578, %o2
    ldxa    [%o4 + %o2] 0x14, %o2    ! key_idx
    stwa    %o2, [%o1 + %g1] 0x14
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! reload n
    ba      svt_souter
    add     %o3, 1, %o3
svt_emit:
    ! 3. Compute val_len = n * 24, store ret[0] (if nrets >= 1), clamp cpy to buflen
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! n
    sllx    %o1, 4, %o2              ! n * 16
    sllx    %o1, 3, %o5              ! n * 8
    add     %o2, %o5, %o5            ! val_len = n * 24
    ldx     [%o0 + 16], %g1
    cmp     %g1, 1
    bl      %xcc, 8f
    nop
    stx     %o5, [%o0 + 56]          ! ret[0] = val_len
8:
    brz     %o5, svt_done
    nop
    ldx     [%o0 + 48], %o3          ! buflen
    srlx    %o3, 32, %g1
    brnz    %g1, 1f
    nop
    cmp     %o3, %o5
    bgeu    %xcc, 1f
    nop
    mov     %o3, %o5                 ! rem = min(val_len, buflen)
1:
    brz     %o5, svt_done
    nop
    mov     0x568, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! rem
    ldx     [%o0 + 40], %o2          ! guest dst_va
    mov     0x560, %g1
    stxa    %o2, [%o4 + %g1] 0x14    ! dst_va
    mov     0x570, %g1
    stxa    %g0, [%o4 + %g1] 0x14    ! k = 0
svt_eloop:
    mov     0x568, %g1
    ldxa    [%o4 + %g1] 0x14, %o5    ! rem
    brz     %o5, svt_done
    nop
    mov     0x570, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! k
    mov     0x558, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! n
    cmp     %o1, %o2
    bgeu    %xcc, svt_done
    nop
    set     0xC800, %o2
    add     %o4, %o2, %o2
    sllx    %o1, 2, %g1
    lduwa   [%o2 + %g1] 0x14, %o2    ! idx = work[k]
    add     %o1, 1, %o1
    mov     0x570, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! k++
    add     %o4, 0x800, %o1
    sllx    %o2, 5, %g1
    add     %o1, %g1, %o2            ! %o2 = &of_maps[idx]
    ldxa    [%o2] 0x14, %o1          ! va
    mov     0x5C0, %g1
    stxa    %o1, [%o4 + %g1] 0x14    ! tmp[0] = va
    mov     8, %g1
    ldxa    [%o2 + %g1] 0x14, %o3    ! pa
    or      %o1, %o3, %o1            ! %o1 = va | pa
    mov     16, %g1
    ldxa    [%o2 + %g1] 0x14, %o5    ! size
    mov     0x5C8, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! tmp[1] = size
    ! Compute sz_bits (0=8K, 1=64K, 2=512K, 3=4M)
    clr     %g1                      ! sb = 0 (use temp %o2? preserve &of_maps[idx] in +0x578)
    mov     0x578, %g1
    stxa    %o2, [%o4 + %g1] 0x14
    clr     %o2                      ! sb = 0
    sethi   %hi(0x400000), %g1
    cmp     %o5, %g1
    blu     %xcc, svt_sb2
    nop
    sub     %g1, 1, %g1
    andcc   %o1, %g1, %g0
    bne     %xcc, svt_sb2
    nop
    ba      svt_sb_done
    mov     3, %o2
svt_sb2:
    sethi   %hi(0x80000), %g1
    cmp     %o5, %g1
    blu     %xcc, svt_sb1
    nop
    sub     %g1, 1, %g1
    andcc   %o1, %g1, %g0
    bne     %xcc, svt_sb1
    nop
    ba      svt_sb_done
    mov     2, %o2
svt_sb1:
    sethi   %hi(0x10000), %g1
    cmp     %o5, %g1
    blu     %xcc, svt_sb_done
    nop
    sub     %g1, 1, %g1
    andcc   %o1, %g1, %g0
    bne     %xcc, svt_sb_done
    nop
    mov     1, %o2
svt_sb_done:
    ! Build tte = (1<<63) | (sb<<61) | (pa & 0x000001FFFFFFE000) | (mode & 0x3FF)
    mov     0x578, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! &of_maps[idx]
    mov     24, %g1
    ldxa    [%o1 + %g1] 0x14, %o5    ! mode
    and     %o5, 0x3FF, %o5
    sllx    %o3, 23, %o3
    srlx    %o3, 36, %o3
    sllx    %o3, 13, %o3             ! pa & 0x000001FFFFFFE000
    or      %o3, %o5, %o3
    sllx    %o2, 61, %o2
    or      %o3, %o2, %o3
    mov     1, %g1
    sllx    %g1, 63, %g1
    or      %o3, %g1, %o3
    mov     0x5D0, %g1
    stxa    %o3, [%o4 + %g1] 0x14    ! tmp[2] = tte
    ! Copy chunk = min(rem, 24) bytes from +0x5C0 to dst_va
    mov     0x568, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! rem
    cmp     %o3, 24
    bleu    %xcc, 2f
    nop
    mov     24, %o3
2:
    mov     0x560, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! dst_va
    add     %o4, 0x5C0, %o1          ! src_pa
    ! Update dst_va & rem before copy
    add     %o2, %o3, %o5
    stxa    %o5, [%o4 + %g1] 0x14
    mov     0x568, %g1
    ldxa    [%o4 + %g1] 0x14, %o5
    sub     %o5, %o3, %o5
    stxa    %o5, [%o4 + %g1] 0x14
    call    sram_copy_to_guest       ! (%o1=src_pa, %o2=dst_va, %o3=chunk)
    nop
    ba,a    svt_eloop
svt_done:
    mov     0x540, %g1
    ldxa    [%o4 + %g1] 0x14, %o7
    retl
    nop

! sram_copy_to_guest(%o1=src_pa, %o2=dst_va, %o3=len): preserves %o0, %o4.
sram_copy_to_guest:
    clr     %o5
    or      %o1, %o2, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, 2f
    nop
    andn    %o3, 7, %g1
    brz     %g1, 2f
    nop
1:
    ldxa    [%o1 + %o5] 0x14, %g1
    stx     %g1, [%o2 + %o5]
    add     %o5, 8, %o5
    andn    %o3, 7, %g1
    cmp     %o5, %g1
    blu     %xcc, 1b
    nop
2:
    cmp     %o5, %o3
    bgeu    %xcc, 3f
    nop
    lduba   [%o1 + %o5] 0x14, %g1
    stb     %g1, [%o2 + %o5]
    ba      2b
    add     %o5, 1, %o5
3:
    retl
    nop

! sram_fnv1a_guest(%o1=guest_str) -> %o3=32-bit FNV-1a hash (preserves %o0, %o4)
sram_fnv1a_guest:
    set     0x811c9dc5, %o3
    srl     %o3, 0, %o3
    set     0x01000193, %o5
    srl     %o5, 0, %o5
1:
    ldub    [%o1], %g1
    brz     %g1, 2f
    add     %o1, 1, %o1
    xor     %o3, %g1, %o3
    mulx    %o3, %o5, %o3
    ba      1b
    srl     %o3, 0, %o3
2:
    retl
    nop

! sram_is_avail_name(%o1=guest_str, %o4=sram_pa) -> %o1=1 if "available", else 0
sram_is_avail_name:
    mov     0x548, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! cif_pc_ref
    set     s_prop_avail - cif_pc_ref, %o5
    ba      sram_cmp_rom_str
    add     %o2, %o5, %o2

! sram_is_trans_name(%o1=guest_str, %o4=sram_pa) -> %o1=1 if "translations", else 0
sram_is_trans_name:
    mov     0x548, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! cif_pc_ref
    set     s_prop_trans - cif_pc_ref, %o5
    add     %o2, %o5, %o2
sram_cmp_rom_str:
    ldub    [%o1], %g1
    ldub    [%o2], %o5
    cmp     %g1, %o5
    bne     %xcc, 1f
    nop
    brz     %g1, 2f
    nop
    add     %o1, 1, %o1
    ba      sram_cmp_rom_str
    add     %o2, 1, %o2
1:
    retl
    clr     %o1
2:
    retl
    mov     1, %o1

! sram_dynprop_find(%o1=phandle, %o3=hash, %o4=sram_pa, a[1]=guest name)
! -> %o1=entry_pa or 0 (preserves %o0, %o4)
sram_dynprop_find:
    mov     0x52C, %g1
    lduwa   [%o4 + %g1] 0x14, %o5    ! n_dyn_props
    brz     %o5, sdf_none
    nop
    set     0xA000, %o2
    add     %o4, %o2, %o2            ! cur = &dyn_props[0]
    sllx    %o5, 6, %o5
    add     %o2, %o5, %o5            ! end
    mov     0x598, %g1
    stxa    %o5, [%o4 + %g1] 0x14    ! stash end
sdf_loop:
    lduwa   [%o2] 0x14, %g1          ! entry.phandle
    cmp     %g1, %o1
    bne     %xcc, sdf_next
    nop
    mov     12, %g1
    lduwa   [%o2 + %g1] 0x14, %g1    ! entry.name_hash
    cmp     %g1, %o3
    bne     %xcc, sdf_next
    nop
    ! Compare entry.name (+16) vs guest a[1]
    ldx     [%o0 + 32], %o5
    add     %o2, 16, %o3
sdf_cmp:
    lduba   [%o3] 0x14, %g1
    ldub    [%o5], %o1
    cmp     %g1, %o1
    bne     %xcc, sdf_mismatch
    nop
    brz     %g1, sdf_hit
    nop
    add     %o3, 1, %o3
    ba      sdf_cmp
    add     %o5, 1, %o5
sdf_mismatch:
    ldx     [%o0 + 24], %o1
    srl     %o1, 0, %o1              ! restore phandle
    mov     0x590, %g1
    ldxa    [%o4 + %g1] 0x14, %o3    ! restore hash
sdf_next:
    add     %o2, 64, %o2
    mov     0x598, %g1
    ldxa    [%o4 + %g1] 0x14, %o5
    cmp     %o2, %o5
    blu     %xcc, sdf_loop
    nop
sdf_none:
    retl
    clr     %o1
sdf_hit:
    retl
    mov     %o2, %o1

! sram_dyn_in_static(%o2=dyn_entry_pa, %o4=sram_pa; +0x5A0=static_props, +0x5A8=tree_base)
! -> %o1 = 1 if dyn_entry.name exists in static props, else 0.
sram_dyn_in_static:
    mov     0x5A0, %g1
    ldxa    [%o4 + %g1] 0x14, %o1    ! static props[0] ptr
    brz     %o1, sdis_no
    nop
    mov     12, %g1
    lduwa   [%o2 + %g1] 0x14, %o3    ! target hash
sdis_loop:
    lduw    [%o1 + 0], %o5           ! prop->name_off
    brz     %o5, sdis_no
    nop
    lduw    [%o1 + 12], %g1          ! prop->hash
    cmp     %g1, %o3
    bne     %xcc, sdis_next
    nop
    mov     0x5A8, %g1
    ldxa    [%o4 + %g1] 0x14, %g1    ! tree_base
    add     %g1, %o5, %o5            ! ROM name str
    add     %o2, 16, %o3             ! SRAM dyn name str
sdis_cmp:
    lduba   [%o3] 0x14, %g1
    ldub    [%o5], %o2
    cmp     %g1, %o2
    bne     %xcc, sdis_col
    nop
    brz     %g1, sdis_yes
    nop
    add     %o3, 1, %o3
    ba      sdis_cmp
    add     %o5, 1, %o5
sdis_col:
    mov     0x5B8, %g1
    ldxa    [%o4 + %g1] 0x14, %o2    ! restore dyn_entry_pa
    mov     12, %g1
    lduwa   [%o2 + %g1] 0x14, %o3    ! restore target hash
sdis_next:
    ba      sdis_loop
    add     %o1, OFW_PROP_SZ, %o1
sdis_no:
    retl
    clr     %o1
sdis_yes:
    retl
    mov     1, %o1

! ==================== Pure-ASM CIF write / read / open ====================

! write(ih, addr, len) -> actual
! Drives board UART directly via physical bypass ASI 0x15 (SAB82532 Ch A XFIFO
! on Sabre/Hummingbird; Z8530 Ch A Data on SBus). Pure leaf, zero stack traffic.
cif_do_write:
    ldx     [%o0 + 32], %o1          ! a[1] = buf VA
    ldx     [%o0 + 40], %o2          ! a[2] = len
    srl     %o2, 0, %o2
    brz     %o2, cif_wr_store
    nop
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x64, %g1
    lduwa   [%o5 + %g1] 0x14, %g1    ! board_id
    cmp     %g1, 1
    be      %xcc, 1f
    nop
    setx    0x1FFF1400000, %g1, %o5  ! SAB82532 Ch A XFIFO
    ba,a    2f
1:
    setx    0x1FFF1100006, %g1, %o5  ! Z8530 Ch A Data
2:
    clr     %o3
3:
    ldub    [%o1 + %o3], %g1
    stba    %g1, [%o5 + %g0] 0x15
    add     %o3, 1, %o3
    cmp     %o3, %o2
    blu     %xcc, 3b
    nop
cif_wr_store:
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, 4f
    nop
    ldx     [%o0 + 8], %o2           ! nargs
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    ldx     [%o0 + 40], %o1          ! a[2] = len
    stx     %o1, [%o0 + %o2]
4:
    retl
    clr     %o0

! read(ih, addr, len) -> actual (-2 for stdin empty, -1 on error)
! Handles OF_IH_STDIN (polled UART), guest-RAM ramdisk, and polled block devices
! via ofw_blk_read_bytes (PCI0646 IDE/ATAPI & SBus ESP/FAS).
cif_do_read:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x538, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    ldx     [%o0 + 24], %o1          ! a[0] = ih
    srl     %o1, 0, %o1
    set     0xE0000001, %g1          ! OF_IH_STDIN
    srl     %g1, 0, %g1
    cmp     %o1, %g1
    bne     %xcc, cif_rd_ih
    nop
    call    ofw_uart_getc
    nop
    brlz    %o1, cif_rd_ret          ! -2 = no char available
    nop
    ldx     [%o0 + 32], %o2          ! a[1] = dst VA
    stb     %o1, [%o2]
    ba      cif_rd_ret
    mov     1, %o1

cif_rd_ih:
    set     OFW_IH_BASE, %g1
    srl     %g1, 0, %g1
    sub     %o1, %g1, %o1            ! idx = ih - OF_IH_BASE
    cmp     %o1, 32
    bgeu    %xcc, cif_rd_err
    nop
    sllx    %o1, 5, %o1              ! idx * 32
    add     %o1, 0x100, %o1
    add     %o5, %o1, %o3            ! %o3 = &of_ihandles[idx] PA
    lduwa   [%o3 + %g0] 0x14, %g1    ! used
    brz     %g1, cif_rd_err
    nop
    ! Check flags (+12) bit 0 = is_ramdisk
    mov     12, %g1
    lduwa   [%o3 + %g1] 0x14, %g1
    andcc   %g1, 1, %g0
    bne     %xcc, cif_rd_ramdisk
    nop
    ! Check ide_unit (+8, signed int32)
    mov     8, %g1
    ldswa   [%o3 + %g1] 0x14, %o1    ! ide_unit (0 or 2)
    brlz    %o1, cif_rd_err
    nop
    ! Save ih_entry_pa (+0x560), seek_pos (+0x568), len (+0x570)
    mov     0x560, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     16, %g1
    ldxa    [%o3 + %g1] 0x14, %o2    ! seek_pos
    mov     0x568, %g1
    stxa    %o2, [%o5 + %g1] 0x14
    mov     24, %g1
    ldxa    [%o3 + %g1] 0x14, %o4    ! part_offset
    add     %o2, %o4, %o2            ! abs_off = part_offset + seek_pos
    ldx     [%o0 + 40], %o3          ! a[2] = len
    srl     %o3, 0, %o3
    mov     0x570, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    ldx     [%o0 + 32], %o4          ! a[1] = dst VA
    call    ofw_blk_read_bytes
    clr     %o5                      ! dst_is_pa = 0 (guest VA)
    brz     %o1, cif_rd_err
    nop
    setx    OFW_SRAM_PA, %g1, %o5
    mov     0x560, %g1
    ldxa    [%o5 + %g1] 0x14, %o3    ! ih_entry_pa
    mov     0x568, %g1
    ldxa    [%o5 + %g1] 0x14, %o2    ! old seek_pos
    mov     0x570, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! len
    add     %o2, %o1, %o2
    mov     16, %g1
    ba      cif_rd_ret
    stxa    %o2, [%o3 + %g1] 0x14    ! seek_pos += len

cif_rd_ramdisk:
    ! %o3 = ih_entry_pa, %o5 = OFW_SRAM_PA
    set     0xFEE8, %g1
    ldxa    [%o5 + %g1] 0x14, %o4    ! rd_size (relocated out of 0x618/BOARD_FL2)
    mov     16, %g1
    ldxa    [%o3 + %g1] 0x14, %o2    ! seek_pos
    cmp     %o2, %o4
    bgeu    %xcc, cif_rd_zero
    nop
    sub     %o4, %o2, %o4            ! avail = rd_size - seek_pos
    ldx     [%o0 + 40], %o1          ! req len
    srl     %o1, 0, %o1
    cmp     %o1, %o4
    bleu    %xcc, 1f
    nop
    mov     %o4, %o1                 ! actual = min(len, avail)
1:
    ! Advance seek_pos before copying
    add     %o2, %o1, %o4
    mov     16, %g1
    stxa    %o4, [%o3 + %g1] 0x14
    ! Save actual (%o1) in SRAM +0x570; compute src_pa = rd_pa + old_seek_pos
    mov     0x570, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    set     0xFEE0, %g1
    ldxa    [%o5 + %g1] 0x14, %o4    ! rd_pa (relocated out of 0x610/M64_W)
    add     %o4, %o2, %o4            ! %o4 = src_pa
    ldx     [%o0 + 32], %o2          ! %o2 = dst VA
    clr     %o3                      ! offset = 0
    ! 8-byte aligned fast copy from PA (ASI 0x14) to guest VA
    or      %o4, %o2, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, 3f
    nop
    andn    %o1, 7, %o5
    brz     %o5, 3f
    nop
2:
    ldxa    [%o4 + %o3] 0x14, %g1
    stx     %g1, [%o2 + %o3]
    add     %o3, 8, %o3
    cmp     %o3, %o5
    blu     %xcc, 2b
    nop
3:
    cmp     %o3, %o1
    bgeu    %xcc, cif_rd_ret
    nop
    lduba   [%o4 + %o3] 0x14, %g1
    stb     %g1, [%o2 + %o3]
    ba      3b
    add     %o3, 1, %o3

cif_rd_zero:
    ba      cif_rd_ret
    clr     %o1

cif_rd_err:
    mov     -1, %o1

cif_rd_ret:
    ! %o1 = result (int64)
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    ldx     [%o0 + 8], %o2           ! nargs
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o1, [%o0 + %o2]
1:
    setx    OFW_SRAM_PA, %g1, %o5
    mov     0x538, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o0

! open(path) -> ihandle (0 on failure)
! Reuses cif_finddev_core, parses ':a'..':h' slice + VTOC offset via
! ofw_vtoc_slice_offset, and allocates a dynamic slot (6..31) in OF_SRAM_IHANDLES.
cif_do_open:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    mov     0x538, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     0x548, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    ldx     [%o0 + 24], %o1          ! a[0] = guest path ptr
    brz     %o1, cif_open_zero
    nop
    ! 1. Scan original guest path for ':a'..':h' slice (default 0) and "cdrom"/"@6,0" hint
    mov     0x560, %g1
    stxa    %g0, [%o5 + %g1] 0x14    ! slice = 0
    mov     0x568, %g1
    stxa    %g0, [%o5 + %g1] 0x14    ! is_cd_hint = 0
    mov     %o1, %o2
cif_open_scan:
    ldub    [%o2], %g1
    brz     %g1, cif_open_lookup
    nop
    ! Check ':' for slice ':a'..':h'
    cmp     %g1, 0x3A                ! ':'
    bne     %xcc, 1f
    nop
    ldub    [%o2 + 1], %o3
    cmp     %o3, 0x61                ! 'a'
    blu     %xcc, 1f
    nop
    cmp     %o3, 0x68                ! 'h'
    bgu     %xcc, 1f
    nop
    sub     %o3, 0x61, %o3
    mov     0x560, %g1
    stxa    %o3, [%o5 + %g1] 0x14    ! slice = ch - 'a'
    ba      cif_open_scan_next
    nop
1:
    ! Check "cdrom"
    cmp     %g1, 0x63                ! 'c'
    bne     %xcc, 2f
    nop
    ldub    [%o2 + 1], %o3
    cmp     %o3, 0x64                ! 'd'
    bne     %xcc, 2f
    nop
    ldub    [%o2 + 2], %o3
    cmp     %o3, 0x72                ! 'r'
    bne     %xcc, 2f
    nop
    ldub    [%o2 + 3], %o3
    cmp     %o3, 0x6F                ! 'o'
    bne     %xcc, 2f
    nop
    ldub    [%o2 + 4], %o3
    cmp     %o3, 0x6D                ! 'm'
    bne     %xcc, 2f
    nop
    mov     1, %o3
    mov     0x568, %g1
    stxa    %o3, [%o5 + %g1] 0x14    ! is_cd_hint = 1
    ba      cif_open_scan_next
    nop
2:
    ! Check "@6,0"
    cmp     %g1, 0x40                ! '@'
    bne     %xcc, cif_open_scan_next
    nop
    ldub    [%o2 + 1], %o3
    cmp     %o3, 0x36                ! '6'
    bne     %xcc, cif_open_scan_next
    nop
    ldub    [%o2 + 2], %o3
    cmp     %o3, 0x2C                ! ','
    bne     %xcc, cif_open_scan_next
    nop
    ldub    [%o2 + 3], %o3
    cmp     %o3, 0x30                ! '0'
    bne     %xcc, cif_open_scan_next
    nop
    mov     1, %o3
    mov     0x568, %g1
    stxa    %o3, [%o5 + %g1] 0x14    ! is_cd_hint = 1
cif_open_scan_next:
    ba      cif_open_scan
    add     %o2, 1, %o2

cif_open_lookup:
    ! 2. Resolve path to phandle via cif_finddev_core
    call    cif_finddev_core
    nop
    cmp     %o3, -1
    be      %xcc, cif_open_zero
    nop
    ! 3. Allocate free dynamic slot i in 6..31 of OF_SRAM_IHANDLES
    setx    OFW_SRAM_PA, %g1, %o5
    mov     0x578, %g1
    stxa    %o3, [%o5 + %g1] 0x14    ! save phandle
    mov     6, %o2                   ! i = OF_IH_DYN_START
cif_open_slot_loop:
    sllx    %o2, 5, %o4
    add     %o4, 0x100, %o4
    lduwa   [%o5 + %o4] 0x14, %g1    ! used
    brz     %g1, cif_open_slot_found
    nop
    add     %o2, 1, %o2
    cmp     %o2, 32
    blu     %xcc, cif_open_slot_loop
    nop
    ba,a    cif_open_zero

cif_open_slot_found:
    mov     0x570, %g1
    stxa    %o2, [%o5 + %g1] 0x14    ! save slot idx (6..31)
    ! 4. Classify phandle: ramdisk vs cdrom (unit 2) vs disk (unit 0) vs non-block (-1)
    mov     0x60C, %g1
    lduwa   [%o5 + %g1] 0x14, %o1    ! rd_ph
    brz     %o1, cif_open_chk_cd
    nop
    cmp     %o3, %o1
    bne     %xcc, cif_open_chk_cd
    nop
    mov     1, %o1                   ! is_rd = 1
    mov     -1, %o4                  ! ide_unit = -1
    ba,a    cif_open_have_dev

cif_open_chk_cd:
    clr     %o1                      ! is_rd = 0
    mov     0x608, %g1
    lduwa   [%o5 + %g1] 0x14, %o2    ! cd_ph
    cmp     %o3, %o2
    bne     %xcc, cif_open_chk_disk
    nop
    mov     0x604, %g1
    lduwa   [%o5 + %g1] 0x14, %g1    ! disk_ph
    cmp     %o2, %g1
    bne     %xcc, cif_open_is_cd     ! distinct cd_ph (Sabre/Hummingbird)
    nop
    mov     0x568, %g1
    ldxa    [%o5 + %g1] 0x14, %g1    ! is_cd_hint (SBus shared sd node)
    brz     %g1, cif_open_chk_disk
    nop
cif_open_is_cd:
    ba      cif_open_have_dev
    mov     2, %o4                   ! ide_unit = 2 (CD-ROM)

cif_open_chk_disk:
    mov     0x604, %g1
    lduwa   [%o5 + %g1] 0x14, %o2    ! disk_ph
    cmp     %o3, %o2
    bne     %xcc, cif_open_nonblk
    nop
    ba      cif_open_have_dev
    clr     %o4                      ! ide_unit = 0 (HDD)

cif_open_nonblk:
    mov     -1, %o4                  ! ide_unit = -1

cif_open_have_dev:
    mov     0x580, %g1
    stxa    %o1, [%o5 + %g1] 0x14    ! save is_rd
    mov     0x588, %g1
    stxa    %o4, [%o5 + %g1] 0x14    ! save ide_unit
    clr     %o2                      ! default part_off = 0
    brlz    %o4, cif_open_commit
    nop
    ! 5. Parse Sun VTOC slice offset via polled ASM block driver
    mov     %o4, %o1                 ! unit (0 or 2)
    mov     0x560, %g1
    call    ofw_vtoc_slice_offset
    ldxa    [%o5 + %g1] 0x14, %o2    ! slice (0..7)
    ! If ofw_vtoc_slice_offset failed (%o1 == 0), %o2 is already 0

cif_open_commit:
    ! %o2 = part_off
    setx    OFW_SRAM_PA, %g1, %o5
    mov     0x570, %g1
    ldxa    [%o5 + %g1] 0x14, %o4    ! slot idx
    sllx    %o4, 5, %o3
    add     %o3, 0x100, %o3
    add     %o5, %o3, %o3            ! %o3 = &of_ihandles[slot] PA
    mov     1, %g1
    stwa    %g1, [%o3 + %g0] 0x14    ! used = 1
    mov     0x578, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! phandle
    mov     4, %g1
    stwa    %o1, [%o3 + %g1] 0x14
    mov     0x588, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! ide_unit
    mov     8, %g1
    stwa    %o1, [%o3 + %g1] 0x14
    mov     0x580, %g1
    ldxa    [%o5 + %g1] 0x14, %o1    ! is_rd
    mov     12, %g1
    stwa    %o1, [%o3 + %g1] 0x14
    mov     16, %g1
    stxa    %g0, [%o3 + %g1] 0x14    ! seek_pos = 0
    mov     24, %g1
    stxa    %o2, [%o3 + %g1] 0x14    ! part_off
    ! Return OF_IH_BASE + slot
    set     OFW_IH_BASE, %o1
    srl     %o1, 0, %o1
    ba      cif_open_ret
    add     %o1, %o4, %o1

cif_open_zero:
    clr     %o1
cif_open_ret:
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    ldx     [%o0 + 8], %o2
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o1, [%o0 + %o2]
1:
    setx    OFW_SRAM_PA, %g1, %o5
    mov     0x538, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o0

cif_do_halt:
    hcall   2
    retl
    clr     %o0

! ==================== [OBP3] Multi-CPU SMP CIF Services ====================
! SUNW,start-cpu(nodeid_or_cpuid, pc, arg) / SUNW,start-cpu-by-cpuid(cpuid, pc, arg)
cif_do_start_cpu:
    ldx     [%o0 + 24], %o1          ! a[0] = nodeid or upa_mid
    ldx     [%o0 + 32], %o2          ! a[1] = entry pc
    ldx     [%o0 + 40], %o3          ! a[2] = arg (%o0 for secondary)
    hcall   10                       ! writes status (0 / -1) to %o1
    ldx     [%o0 + 16], %o5          ! nrets
    cmp     %o5, 1
    bl      %xcc, 1f
    nop
    ldx     [%o0 + 8], %o2           ! nargs
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o1, [%o0 + %o2]         ! ret[0] = status
1:
    retl
    clr     %o0

cif_do_stop_self:
    hcall   11
    retl
    clr     %o0

cif_do_idle_self:
    hcall   12
    retl
    clr     %o0

cif_do_resume_cpu:
    ldx     [%o0 + 24], %o1          ! a[0] = nodeid or upa_mid
    hcall   13                       ! writes status (0 / -1) to %o1
    ldx     [%o0 + 16], %o5          ! nrets
    cmp     %o5, 1
    bl      %xcc, 1f
    nop
    ldx     [%o0 + 8], %o2           ! nargs
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %o1, [%o0 + %o2]         ! ret[0] = status
1:
    retl
    clr     %o0

! ==================== Pure-ASM CIF boot / reset-all ====================
! Parses optional guest bspec ("host:..." vs "cdrom"/"ide2" vs disk + bootargs),
! writes SRAM boot descriptor, clears dynamic properties & sector cache, switches
! safely from VA 0xF000xxxx to PA 0x1FFF000xxxx via temporary iTLB[0] identity
! TTE, disables MMU, flushes TLBs, and transfers to ofw_boot_entry (0x1FFF0002080).
cif_do_boot:
    ldx     [%o4 + (cif_sram_pa - cif_pc_ref)], %o5
    set     0xC800, %g1
    add     %o5, %g1, %o2            ! %o2 = sram_work_pa (128 B bspec copy)
    stba    %g0, [%o2 + %g0] 0x14    ! default empty bspec
    ldx     [%o0 + 8], %g1           ! nargs
    brz     %g1, cif_boot_parse
    nop
    ldx     [%o0 + 24], %o1          ! a[0] = bspec guest VA
    brz     %o1, cif_boot_parse
    nop
    clr     %o3
1:
    ldub    [%o1 + %o3], %g1
    stba    %g1, [%o2 + %o3] 0x14
    brz     %g1, cif_boot_parse
    nop
    add     %o3, 1, %o3
    cmp     %o3, 127
    blu     %xcc, 1b
    nop
    stba    %g0, [%o2 + %o3] 0x14

cif_boot_parse:
    ! Check "host:" prefix at sram_work_pa (%o2)
    lduba   [%o2 + %g0] 0x14, %g1
    cmp     %g1, 0x68                ! 'h'
    bne     %xcc, cif_boot_dev
    nop
    mov     1, %g1
    lduba   [%o2 + %g1] 0x14, %g1
    cmp     %g1, 0x6F                ! 'o'
    bne     %xcc, cif_boot_dev
    nop
    mov     2, %g1
    lduba   [%o2 + %g1] 0x14, %g1
    cmp     %g1, 0x73                ! 's'
    bne     %xcc, cif_boot_dev
    nop
    mov     3, %g1
    lduba   [%o2 + %g1] 0x14, %g1
    cmp     %g1, 0x74                ! 't'
    bne     %xcc, cif_boot_dev
    nop
    mov     4, %g1
    lduba   [%o2 + %g1] 0x14, %g1
    cmp     %g1, 0x3A                ! ':'
    bne     %xcc, cif_boot_dev
    nop
    ! Copy bspec + 5 into OF_SRAM_BOOT_PATH (+0x630, max 207 B)
    add     %o5, 0x630, %o1
    add     %o2, 5, %o2
    clr     %o3
2:
    lduba   [%o2 + %o3] 0x14, %g1
    brz     %g1, 3f
    nop
    cmp     %g1, 0x20                ! stop at space
    be      %xcc, 3f
    nop
    stba    %g1, [%o1 + %o3] 0x14
    add     %o3, 1, %o3
    cmp     %o3, 207
    blu     %xcc, 2b
    nop
3:
    stba    %g0, [%o1 + %o3] 0x14
    mov     1, %o3
    mov     0x624, %g1
    stwa    %o3, [%o5 + %g1] 0x14    ! boot_mode = 1 (hostfs)
    mov     0x62C, %g1
    ba      cif_boot_exec
    stwa    %o3, [%o5 + %g1] 0x14    ! boot_go = 1

cif_boot_dev:
    ! Default unit: 0 if IDE_SECTS[0] != 0 else 2
    mov     0x40, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    brnz    %g1, 4f
    clr     %o1                      ! unit = 0
    mov     2, %o1                   ! unit = 2
4:
    ! Scan bspec (%o2) for "cdrom" or "ide2" (selects unit 2) and first ' ' (bootargs)
    clr     %o3                      ! cursor
    clr     %o4                      ! space_ptr (0 if none)
5:
    lduba   [%o2 + %o3] 0x14, %g1
    brz     %g1, 9f
    nop
    cmp     %g1, 0x20                ! ' '
    bne     %xcc, 6f
    nop
    brnz    %o4, 6f
    nop
    add     %o2, %o3, %o4
    add     %o4, 1, %o4              ! bootargs start
6:
    ! Check "cdrom"
    cmp     %g1, 0x63                ! 'c'
    bne     %xcc, 7f
    nop
    add     %o2, %o3, %g1
    mov     1, %o0
    lduba   [%g1 + %o0] 0x14, %o0
    cmp     %o0, 0x64                ! 'd'
    bne     %xcc, 7f
    nop
    mov     2, %o0
    lduba   [%g1 + %o0] 0x14, %o0
    cmp     %o0, 0x72                ! 'r'
    bne     %xcc, 7f
    nop
    mov     3, %o0
    lduba   [%g1 + %o0] 0x14, %o0
    cmp     %o0, 0x6F                ! 'o'
    bne     %xcc, 7f
    nop
    mov     4, %o0
    lduba   [%g1 + %o0] 0x14, %o0
    cmp     %o0, 0x6D                ! 'm'
    bne     %xcc, 7f
    nop
    mov     2, %o1
7:
    ! Check "ide2"
    lduba   [%o2 + %o3] 0x14, %g1
    cmp     %g1, 0x69                ! 'i'
    bne     %xcc, 8f
    nop
    add     %o2, %o3, %g1
    mov     1, %o0
    lduba   [%g1 + %o0] 0x14, %o0
    cmp     %o0, 0x64                ! 'd'
    bne     %xcc, 8f
    nop
    mov     2, %o0
    lduba   [%g1 + %o0] 0x14, %o0
    cmp     %o0, 0x65                ! 'e'
    bne     %xcc, 8f
    nop
    mov     3, %o0
    lduba   [%g1 + %o0] 0x14, %o0
    cmp     %o0, 0x32                ! '2'
    bne     %xcc, 8f
    nop
    mov     2, %o1
8:
    ba      5b
    add     %o3, 1, %o3
9:
    ! Write OF_SRAM_BOOT_PATH (+0x630) with optional bootargs (%o4)
    add     %o5, 0x630, %o2
    stba    %g0, [%o2 + %g0] 0x14
    brz     %o4, 11f
    clr     %o3
10:
    lduba   [%o4 + %o3] 0x14, %g1
    stba    %g1, [%o2 + %o3] 0x14
    brz     %g1, 11f
    nop
    add     %o3, 1, %o3
    cmp     %o3, 207
    blu     %xcc, 10b
    nop
    stba    %g0, [%o2 + %o3] 0x14
11:
    mov     2, %o3
    mov     0x624, %g1
    stwa    %o3, [%o5 + %g1] 0x14    ! boot_mode = 2 (device)
    mov     0x628, %g1
    stwa    %o1, [%o5 + %g1] 0x14    ! boot_unit
    mov     1, %o3
    mov     0x62C, %g1
    stwa    %o3, [%o5 + %g1] 0x14    ! boot_go = 1

cif_boot_exec:
    ! Reset dynamic properties & block sector cache, mask interrupts, jump VA -> PA
    mov     0x52C, %g1
    stwa    %g0, [%o5 + %g1] 0x14    ! n_dyn_props = 0
    mov     0x7B8, %g1
    stxa    %g0, [%o5 + %g1] 0x14    ! BLK_CACHE_TAG = 0
    wrpr    %g0, 0x14, %pstate       ! PRIV=1, PEF=1, IE=0
    ! Temporary identity 512 KB PROM TTE in iTLB[0] for VA -> PA transition
    sethi   %hi(0x1FFF0000), %o2
    sllx    %o2, 12, %o2             ! PA 0x1FFF0000000
    mov     0x30, %g1
    stxa    %o2, [%g1] 0x50          ! IMMU TAG_ACCESS
    setx    0xC00001FFF000000E, %g1, %o3
    stxa    %o3, [%g0] 0x55          ! iTLB[0]
    membar  #Sync
    set     cif_reboot_pa - 0x1FFF0000000, %o3
    add     %o2, %o3, %o3
    jmpl    [%o3 + %g0], %g0
    nop

cif_reboot_pa:
    ! Now executing at physical address 0x1FFF000xxxx -> disable IMMU/DMMU & flush TLBs
    stxa    %g0, [%g0] 0x45
    membar  #Sync
    clr     %o4
1:
    stxa    %g0, [%o4] 0x55
    stxa    %g0, [%o4] 0x5D
    add     %o4, 8, %o4
    cmp     %o4, 512
    blu     %xcc, 1b
    nop
    ba,a    ofw_boot_entry

! Pure-ASM fallback for unrecognized CIF services / methods (zero hcall 1):
! sets ret[0] = 0 when nrets >= 1 and returns 0.
cif_fallback:
    ldx     [%o0 + 16], %o3          ! nrets
    cmp     %o3, 1
    bl      %xcc, 1f
    nop
    ldx     [%o0 + 8], %o2           ! nargs
    sllx    %o2, 3, %o2
    add     %o2, 24, %o2
    stx     %g0, [%o0 + %o2]
1:
    retl
    clr     %o0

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
    .word s_svc_getprop - cif_pc_ref,     cif_do_getprop - cif_pc_ref,      4, 0
    .word s_svc_nextprop - cif_pc_ref,    cif_do_nextprop - cif_pc_ref,     3, 0
    .word s_svc_setprop - cif_pc_ref,     cif_do_setprop - cif_pc_ref,      4, 0
    .word s_svc_claim - cif_pc_ref,       cif_do_claim - cif_pc_ref,        3, 1
    .word s_svc_release - cif_pc_ref,     cif_do_release - cif_pc_ref,      2, 0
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
    .word s_svc_open - cif_pc_ref,        cif_do_open - cif_pc_ref,         1, 0
    .word s_svc_close - cif_pc_ref,       cif_do_close - cif_pc_ref,        1, 0
    .word s_svc_read - cif_pc_ref,        cif_do_read - cif_pc_ref,         3, 0
    .word s_svc_write - cif_pc_ref,       cif_do_write - cif_pc_ref,        3, 0
    .word s_svc_seek - cif_pc_ref,        cif_do_seek - cif_pc_ref,         3, 1
    .word s_svc_poweroff - cif_pc_ref,    cif_do_halt - cif_pc_ref,         0, 0
    .word s_svc_start_cpu - cif_pc_ref,   cif_do_start_cpu - cif_pc_ref,    3, 0
    .word s_svc_start_cpu_id - cif_pc_ref, cif_do_start_cpu - cif_pc_ref,   3, 0
    .word s_svc_stop_self - cif_pc_ref,   cif_do_stop_self - cif_pc_ref,    0, 0
    .word s_svc_idle_self - cif_pc_ref,   cif_do_idle_self - cif_pc_ref,    0, 0
    .word s_svc_resume_cpu - cif_pc_ref,  cif_do_resume_cpu - cif_pc_ref,   1, 0
    .word s_svc_exit - cif_pc_ref,        cif_do_halt - cif_pc_ref,         0, 0
    .word s_svc_enter - cif_pc_ref,       cif_do_halt - cif_pc_ref,         0, 0
    .word s_svc_boot - cif_pc_ref,        cif_do_boot - cif_pc_ref,         0, 0
    .word s_svc_reset_all - cif_pc_ref,   cif_do_boot - cif_pc_ref,         0, 0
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
    .word s_svc_claim - cif_pc_ref,       cif_cm_claim - cif_pc_ref
    .word s_svc_release - cif_pc_ref,     cif_cm_release - cif_pc_ref
    .word s_cm_retain - cif_pc_ref,       cif_cm_retain - cif_pc_ref
    .word s_cm_bf_open - cif_pc_ref,      cif_cm_bf_open - cif_pc_ref
    .word s_cm_bf_close - cif_pc_ref,     cif_cm_bf_close - cif_pc_ref
    .word s_cm_bf_size - cif_pc_ref,      cif_cm_bf_size - cif_pc_ref
    .word s_cm_bf_cinfo - cif_pc_ref,     cif_cm_bf_cinfo - cif_pc_ref
    .word s_cm_bf_seek - cif_pc_ref,      cif_cm_bf_seek - cif_pc_ref
    .word s_cm_bf_read - cif_pc_ref,      cif_cm_bf_read - cif_pc_ref
    .word 0, 0

s_svc_peer:        .asciz "peer"
s_svc_child:       .asciz "child"
s_svc_parent:      .asciz "parent"
s_svc_finddevice:  .asciz "finddevice"
s_svc_pkg2path:    .asciz "package-to-path"
s_svc_getproplen:  .asciz "getproplen"
s_svc_getprop:     .asciz "getprop"
s_svc_nextprop:    .asciz "nextprop"
s_svc_setprop:     .asciz "setprop"
s_svc_claim:       .asciz "claim"
s_svc_release:     .asciz "release"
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
s_svc_open:        .asciz "open"
s_svc_close:       .asciz "close"
s_svc_read:        .asciz "read"
s_svc_write:       .asciz "write"
s_svc_seek:        .asciz "seek"
s_svc_poweroff:    .asciz "SUNW,power-off"
s_svc_start_cpu:   .asciz "SUNW,start-cpu"
s_svc_start_cpu_id:.asciz "SUNW,start-cpu-by-cpuid"
s_svc_stop_self:   .asciz "SUNW,stop-self"
s_svc_idle_self:   .asciz "SUNW,idle-self"
s_svc_resume_cpu:  .asciz "SUNW,resume-cpu"
s_svc_exit:        .asciz "exit"
s_svc_enter:       .asciz "enter"
s_svc_boot:        .asciz "boot"
s_svc_reset_all:   .asciz "reset-all"

s_k64_kw0:         .asciz "constant kmem64-base"
s_k64_kw1:         .asciz "constant kmem64-end"
s_k64_kw2:         .asciz "constant kmem64-pagemask"
s_k64_kw3:         .asciz "constant kmem64-template"

s_fw_myself:       .asciz "my-self"
s_fw_to_myself:    .asciz "to my-self"
s_fw_depth:        .asciz "depth"
s_fw_my_unit_dep:  .asciz "my-unit depth"
s_fw_dir_host:     .asciz "dir host:"
s_fw_ls_host:      .asciz "ls host:"
s_fw_boot_host:    .asciz "boot host:"
s_fw_load_host:    .asciz "load host:"
s_cm_block_size:   .asciz "block-size"
s_cm_nblocks:      .asciz "#blocks"
s_cm_nblocks64:    .asciz "#blocks64"
s_cm_translate:    .asciz "translate"
s_cm_map:          .asciz "map"
s_cm_unmap:        .asciz "unmap"
s_cm_retain:       .asciz "SUNW,retain"
s_cm_bf_open:      .asciz "open-file"
s_cm_bf_close:     .asciz "close-file"
s_cm_bf_size:      .asciz "size-file"
s_cm_bf_cinfo:     .asciz "cinfo-file"
s_cm_bf_seek:      .asciz "seek-file"
s_cm_bf_read:      .asciz "read-file"
s_prop_avail:      .asciz "available"
s_prop_trans:      .asciz "translations"

    .align 4
