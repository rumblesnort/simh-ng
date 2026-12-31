! ofw_inflate.S: Clean-room SPARC v9 RFC 1950 (zlib) / RFC 1951 (DEFLATE)
!                and Solaris fiocompress/DCFS ('Zcmp' v1) Decompressor
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [RFC1950]  P. Deutsch, J-L. Gailly, "ZLIB Compressed Data Format Specification
!              version 3.3", IETF RFC 1950 (May 1996)
!   [RFC1951]  P. Deutsch, "DEFLATE Compressed Data Format Specification
!              version 1.3", IETF RFC 1951 (May 1996)
!   [SPARCV9]  The SPARC Architecture Manual, Version 9 (SPARC International)
!
! Calling convention:
!   Standard SPARC v9 register-window functions (save/restore) that NEVER touch
!   %g2..%g7 (safe during live Solaris krtld OF_IH_BOOTFS CIF calls).
!   All source, destination, and workspace addresses are physical addresses
!   accessed via ASI_PHYS_USE_EC (0x14).
!
! Workspace layout relative to ws_pa (4 KB total):
!   +0x0000  INF_SRC_CUR  (u64: current input PA)
!   +0x0008  INF_SRC_END  (u64: input end PA)
!   +0x0010  INF_DST_BASE (u64: output base PA)
!   +0x0018  INF_DST_CUR  (u64: current output PA)
!   +0x0020  INF_DST_END  (u64: output capacity end PA)
!   +0x0028  INF_BITBUF   (u64: LSB-first bit accumulator)
!   +0x0030  INF_BITCNT   (u32: valid bits currently in bitbuf)
!   +0x0100  INF_LIT_TBL  (32 B count[16] u16 + 640 B sym[320] u16)
!   +0x0400  INF_DIST_TBL (32 B count[16] u16 + 64 B sym[32] u16)
!   +0x0500  INF_LENS     (320 B code-length array, u8 each)
!   +0x0700  INF_OFFS     (32 B offsets[16] u16 for canonical build)

    .equ INF_SRC_CUR,  0x0000
    .equ INF_SRC_END,  0x0008
    .equ INF_DST_BASE, 0x0010
    .equ INF_DST_CUR,  0x0018
    .equ INF_DST_END,  0x0020
    .equ INF_BITBUF,   0x0028
    .equ INF_BITCNT,   0x0030
    .equ INF_LIT_TBL,  0x0100
    .equ INF_DIST_TBL, 0x0400
    .equ INF_LENS,     0x0500
    .equ INF_OFFS,     0x0700

! ==================== Bitstream Helpers ====================

! inf_get_bits(%o0=ws_pa, %o1=nbits [0..16]) -> %o0=val, %o1=ok (1/0)
! Pure leaf: preserves %g2..%g7, %sp, %fp, %l*, %i*, %o7.
inf_get_bits:
    brz     %o1, igb_zero
    mov     INF_BITCNT, %g1
    lduwa   [%o0 + %g1] 0x14, %o2           ! bitcnt
    mov     INF_BITBUF, %g1
    ldxa    [%o0 + %g1] 0x14, %o3           ! bitbuf
    cmp     %o2, %o1
    bgeu    %xcc, igb_have
    nop
    ldxa    [%o0 + %g0] 0x14, %o4           ! src_cur
    mov     INF_SRC_END, %g1
    ldxa    [%o0 + %g1] 0x14, %o5           ! src_end
1:
    cmp     %o4, %o5
    bgeu    %xcc, igb_fail
    nop
    lduba   [%o4 + %g0] 0x14, %g1
    add     %o4, 1, %o4
    sllx    %g1, %o2, %g1
    or      %o3, %g1, %o3
    add     %o2, 8, %o2
    cmp     %o2, %o1
    blu     %xcc, 1b
    nop
    stxa    %o4, [%o0 + %g0] 0x14           ! save src_cur
igb_have:
    mov     1, %o4
    sllx    %o4, %o1, %o4
    sub     %o4, 1, %o4                     ! mask = (1 << nbits) - 1
    and     %o3, %o4, %o4                   ! val
    srlx    %o3, %o1, %o3                   ! bitbuf >>= nbits
    sub     %o2, %o1, %o2                   ! bitcnt -= nbits
    mov     INF_BITBUF, %g1
    stxa    %o3, [%o0 + %g1] 0x14
    mov     INF_BITCNT, %g1
    stwa    %o2, [%o0 + %g1] 0x14
    mov     %o4, %o0
    retl
    mov     1, %o1
igb_zero:
    clr     %o0
    retl
    mov     1, %o1
igb_fail:
    clr     %o0
    retl
    clr     %o1

! inf_align_byte(%o0=ws_pa): discards remaining bits in current partial byte
inf_align_byte:
    mov     INF_BITCNT, %g1
    lduwa   [%o0 + %g1] 0x14, %o1
    and     %o1, 7, %o2                     ! drop = bitcnt & 7
    brz     %o2, 1f
    nop
    sub     %o1, %o2, %o1
    stwa    %o1, [%o0 + %g1] 0x14
    mov     INF_BITBUF, %g1
    ldxa    [%o0 + %g1] 0x14, %o3
    srlx    %o3, %o2, %o3
    stxa    %o3, [%o0 + %g1] 0x14
1:
    retl
    nop

! inf_read_u8(%o0=ws_pa) -> %o0=byte, %o1=ok (byte-aligned read via bitbuf/src)
inf_read_u8:
    ba      inf_get_bits
    mov     8, %o1

! ==================== Canonical Huffman Table Build & Decode [RFC1951 §3.2.2] ====================

! inf_build_huff(%o0=lens_pa, %o1=nsyms, %o2=tbl_pa, %o3=ws_pa) -> %o0=1/0
! Builds canonical count[16] (u16 at tbl_pa+0) and sym[] (u16 at tbl_pa+32).
inf_build_huff:
    save    %sp, -192, %sp
    ! Zero count[0..15] (32 B) at %i2
    clr     %l0
1:
    stha    %g0, [%i2 + %l0] 0x14
    add     %l0, 2, %l0
    cmp     %l0, 32
    blu     %xcc, 1b
    nop
    ! Tally code-length histogram
    clr     %l0                             ! i = 0
2:
    cmp     %l0, %i1
    bgeu    %xcc, 3f
    nop
    lduba   [%i0 + %l0] 0x14, %l1           ! len
    cmp     %l1, 15
    bgu     %xcc, ibh_fail
    nop
    sllx    %l1, 1, %g1
    lduha   [%i2 + %g1] 0x14, %l2
    add     %l2, 1, %l2
    stha    %l2, [%i2 + %g1] 0x14
    ba      2b
    add     %l0, 1, %l0
3:
    ! Clear count[0] so zero-length codes are ignored
    stha    %g0, [%i2 + %g0] 0x14
    ! Compute prefix offsets offs[1..15] in ws_pa + INF_OFFS
    set     INF_OFFS, %l3
    add     %i3, %l3, %l3
    stha    %g0, [%l3 + %g0] 0x14           ! offs[0] = 0
    mov     2, %g1
    stha    %g0, [%l3 + %g1] 0x14           ! offs[1] = 0
    mov     1, %l0                          ! b = 1..14
4:
    sllx    %l0, 1, %g1
    lduha   [%l3 + %g1] 0x14, %l1           ! offs[b]
    lduha   [%i2 + %g1] 0x14, %l2           ! count[b]
    add     %l1, %l2, %l1
    add     %g1, 2, %g1
    stha    %l1, [%l3 + %g1] 0x14           ! offs[b+1]
    add     %l0, 1, %l0
    cmp     %l0, 15
    blu     %xcc, 4b
    nop
    ! Populate sym[] sorted by (code_len, symbol)
    add     %i2, 32, %l4                    ! sym_pa = tbl_pa + 32
    clr     %l0                             ! i = 0
5:
    cmp     %l0, %i1
    bgeu    %xcc, 6f
    nop
    lduba   [%i0 + %l0] 0x14, %l1           ! len
    brz     %l1, 51f
    nop
    sllx    %l1, 1, %g1
    lduha   [%l3 + %g1] 0x14, %l2           ! pos = offs[len]
    add     %l2, 1, %l5
    stha    %l5, [%l3 + %g1] 0x14           ! offs[len]++
    sllx    %l2, 1, %l2
    stha    %l0, [%l4 + %l2] 0x14           ! sym[pos] = i
51:
    ba      5b
    add     %l0, 1, %l0
6:
    ret
    restore %g0, 1, %o0
ibh_fail:
    ret
    restore %g0, 0, %o0

! inf_decode_sym(%o0=ws_pa, %o1=tbl_pa) -> %o0=sym (0..319) or -1 on error
! Decodes one canonical Huffman symbol from the bitstream.
inf_decode_sym:
    save    %sp, -192, %sp
    ! Keep bitbuf (%l0), bitcnt (%l1), src_cur (%l2), src_end (%l3) in window locals
    mov     INF_BITBUF, %g1
    ldxa    [%i0 + %g1] 0x14, %l0
    mov     INF_BITCNT, %g1
    lduwa   [%i0 + %g1] 0x14, %l1
    ldxa    [%i0 + %g0] 0x14, %l2
    mov     INF_SRC_END, %g1
    ldxa    [%i0 + %g1] 0x14, %l3
    clr     %l4                             ! code = 0
    clr     %l5                             ! first = 0
    clr     %l6                             ! index = 0
    mov     1, %l7                          ! len = 1..15
ids_loop:
    brnz    %l1, 1f
    nop
    cmp     %l2, %l3
    bgeu    %xcc, ids_fail
    nop
    lduba   [%l2 + %g0] 0x14, %l0
    add     %l2, 1, %l2
    mov     8, %l1
1:
    and     %l0, 1, %g1                     ! next bit
    srlx    %l0, 1, %l0
    sub     %l1, 1, %l1
    sllx    %l4, 1, %l4
    or      %l4, %g1, %l4                   ! code = (code << 1) | bit
    sllx    %l7, 1, %g1
    lduha   [%i1 + %g1] 0x14, %o0           ! cnt = count[len]
    sub     %l4, %l5, %o1                   ! delta = code - first
    cmp     %o1, %o0                        ! unsigned: delta < cnt?
    blu     %xcc, ids_hit
    nop
    add     %l6, %o0, %l6                   ! index += cnt
    add     %l5, %o0, %l5
    sllx    %l5, 1, %l5                     ! first = (first + cnt) << 1
    add     %l7, 1, %l7
    cmp     %l7, 16
    blu     %xcc, ids_loop
    nop
ids_fail:
    mov     INF_BITBUF, %g1
    stxa    %l0, [%i0 + %g1] 0x14
    mov     INF_BITCNT, %g1
    stwa    %l1, [%i0 + %g1] 0x14
    stxa    %l2, [%i0 + %g0] 0x14
    ret
    restore %g0, -1, %o0

ids_hit:
    ! Commit bitstream state
    mov     INF_BITBUF, %g1
    stxa    %l0, [%i0 + %g1] 0x14
    mov     INF_BITCNT, %g1
    stwa    %l1, [%i0 + %g1] 0x14
    stxa    %l2, [%i0 + %g0] 0x14
    ! sym = tbl.sym[index + delta]
    add     %l6, %o1, %o1
    sllx    %o1, 1, %o1
    add     %i1, 32, %o2
    lduha   [%o2 + %o1] 0x14, %o0
    ret
    restore %g0, %o0, %o0

! ==================== Huffman Block LZ77 Decoder [RFC1951 §3.2.5] ====================

! inf_decode_huff_block(%o0=ws_pa, %o1=inf_pc_ref) -> %o0=1/0
inf_decode_huff_block:
    save    %sp, -192, %sp
    set     INF_LIT_TBL, %l0
    add     %i0, %l0, %l0                   ! lit_tbl_pa
    set     INF_DIST_TBL, %l1
    add     %i0, %l1, %l1                   ! dist_tbl_pa
    mov     INF_DST_BASE, %g1
    ldxa    [%i0 + %g1] 0x14, %l2           ! dst_base
    mov     INF_DST_CUR, %g1
    ldxa    [%i0 + %g1] 0x14, %l3           ! dst_cur
    mov     INF_DST_END, %g1
    ldxa    [%i0 + %g1] 0x14, %l4           ! dst_end

ihb_loop:
    mov     %i0, %o0
    call    inf_decode_sym
    mov     %l0, %o1                        ! lit_tbl
    brlz    %o0, ihb_fail
    nop
    cmp     %o0, 256
    be      %xcc, ihb_eob
    nop
    bgu     %xcc, ihb_len
    nop
    ! Literal byte (0..255)
    cmp     %l3, %l4
    bgeu    %xcc, ihb_fail
    nop
    stba    %o0, [%l3 + %g0] 0x14
    ba      ihb_loop
    add     %l3, 1, %l3

ihb_len:
    ! Length symbol 257..285 -> idx = sym - 257 (0..28)
    sub     %o0, 257, %l5
    cmp     %l5, 29
    bgeu    %xcc, ihb_fail
    nop
    set     inf_len_base - inf_pc_ref, %g1
    add     %i1, %g1, %o2
    sllx    %l5, 1, %o3
    lduh    [%o2 + %o3], %l6                ! base length
    set     inf_len_extra - inf_pc_ref, %g1
    add     %i1, %g1, %o2
    ldub    [%o2 + %l5], %o1                ! extra bits
    brz     %o1, 1f
    nop
    call    inf_get_bits
    mov     %i0, %o0
    brz     %o1, ihb_fail
    nop
    add     %l6, %o0, %l6                   ! %l6 = match_len
1:
    ! Decode distance symbol 0..29
    mov     %i0, %o0
    call    inf_decode_sym
    mov     %l1, %o1                        ! dist_tbl
    brlz    %o0, ihb_fail
    nop
    cmp     %o0, 30
    bgeu    %xcc, ihb_fail
    nop
    mov     %o0, %l5
    set     inf_dist_base - inf_pc_ref, %g1
    add     %i1, %g1, %o2
    sllx    %l5, 1, %o3
    lduh    [%o2 + %o3], %l7                ! base dist
    set     inf_dist_extra - inf_pc_ref, %g1
    add     %i1, %g1, %o2
    ldub    [%o2 + %l5], %o1                ! extra bits
    brz     %o1, 2f
    nop
    call    inf_get_bits
    mov     %i0, %o0
    brz     %o1, ihb_fail
    nop
    add     %l7, %o0, %l7                   ! %l7 = dist
2:
    ! Bounds check: dist > 0, dst_cur - dist >= dst_base, dst_cur + len <= dst_end
    brz     %l7, ihb_fail
    nop
    sub     %l3, %l2, %g1                   ! produced so far
    cmp     %l7, %g1
    bgu     %xcc, ihb_fail
    nop
    sub     %l4, %l3, %g1                   ! remaining capacity
    cmp     %l6, %g1
    bgu     %xcc, ihb_fail
    nop
    ! Byte-by-byte LZ77 back-reference copy (handles overlapping dist < len)
    sub     %l3, %l7, %o2                   ! src = dst_cur - dist
3:
    lduba   [%o2 + %g0] 0x14, %g1
    stba    %g1, [%l3 + %g0] 0x14
    add     %o2, 1, %o2
    add     %l3, 1, %l3
    subcc   %l6, 1, %l6
    bne     %xcc, 3b
    nop
    ba,a    ihb_loop

ihb_eob:
    mov     INF_DST_CUR, %g1
    stxa    %l3, [%i0 + %g1] 0x14
    ret
    restore %g0, 1, %o0
ihb_fail:
    ret
    restore %g0, 0, %o0

! ==================== Public zlib (RFC 1950) Uncompressor ====================

! ofw_zlib_uncompress(%o0=src_pa, %o1=src_len, %o2=dst_pa, %o3=dst_cap, %o4=ws_pa)
!   -> %o0=1/0, %o1=out_len
ofw_zlib_uncompress:
    save    %sp, -192, %sp
    cmp     %i1, 6                          ! 2 B zlib hdr + >=0 B deflate + 4 B adler32
    blu     %xcc, uz_fail
    nop
    ! Validate [RFC1950] §2.2 zlib header
    lduba   [%i0 + %g0] 0x14, %l0           ! CMF
    mov     1, %g1
    lduba   [%i0 + %g1] 0x14, %l1           ! FLG
    and     %l0, 0x0F, %g1
    cmp     %g1, 8                          ! CM == 8 (DEFLATE)
    bne     %xcc, uz_fail
    nop
    andcc   %l1, 0x20, %g0                  ! FDICT must be 0
    bne     %xcc, uz_fail
    nop
    sllx    %l0, 8, %g1
    or      %g1, %l1, %g1                   ! (CMF << 8) | FLG
    mov     31, %o0
    udivx   %g1, %o0, %o1
    mulx    %o1, %o0, %o1
    cmp     %g1, %o1                        ! FCHECK: divisible by 31
    bne     %xcc, uz_fail
    nop

    ! Initialize bitstream & output cursors in ws_pa (%i4)
    add     %i0, 2, %g1                     ! skip 2-byte zlib header
    stxa    %g1, [%i4 + %g0] 0x14           ! INF_SRC_CUR
    add     %i0, %i1, %g1
    mov     INF_SRC_END, %o0
    stxa    %g1, [%i4 + %o0] 0x14           ! INF_SRC_END
    mov     INF_DST_BASE, %o0
    stxa    %i2, [%i4 + %o0] 0x14
    mov     INF_DST_CUR, %o0
    stxa    %i2, [%i4 + %o0] 0x14
    add     %i2, %i3, %g1
    mov     INF_DST_END, %o0
    stxa    %g1, [%i4 + %o0] 0x14
    mov     INF_BITBUF, %o0
    stxa    %g0, [%i4 + %o0] 0x14
    mov     INF_BITCNT, %o0
    stwa    %g0, [%i4 + %o0] 0x14

inf_pc_ref:
    rd      %pc, %l7                        ! %l7 = inf_pc_ref

uz_blk_loop:
    ! Read BFINAL (1 bit) and BTYPE (2 bits)
    mov     %i4, %o0
    call    inf_get_bits
    mov     1, %o1
    brz     %o1, uz_fail
    mov     %o0, %l0                        ! %l0 = bfinal
    mov     %i4, %o0
    call    inf_get_bits
    mov     2, %o1
    brz     %o1, uz_fail
    nop
    brz     %o0, uz_stored
    nop
    cmp     %o0, 1
    be      %xcc, uz_fixed
    nop
    cmp     %o0, 2
    be      %xcc, uz_dynamic
    nop
    ba,a    uz_fail

! ---- BTYPE == 0: Stored uncompressed block [RFC1951 §3.2.4] ----
uz_stored:
    call    inf_align_byte
    mov     %i4, %o0
    mov     %i4, %o0
    call    inf_get_bits
    mov     16, %o1
    brz     %o1, uz_fail
    mov     %o0, %l1                        ! LEN
    mov     %i4, %o0
    call    inf_get_bits
    mov     16, %o1
    brz     %o1, uz_fail
    nop
    xor     %l1, %o0, %g1
    set     0xFFFF, %o2
    cmp     %g1, %o2                        ! LEN == ~NLEN
    bne     %xcc, uz_fail
    nop
    mov     INF_DST_CUR, %g1
    ldxa    [%i4 + %g1] 0x14, %l2
    mov     INF_DST_END, %g1
    ldxa    [%i4 + %g1] 0x14, %l3
    sub     %l3, %l2, %g1
    cmp     %l1, %g1
    bgu     %xcc, uz_fail
    nop
1:
    brz     %l1, 2f
    nop
    call    inf_read_u8
    mov     %i4, %o0
    brz     %o1, uz_fail
    nop
    stba    %o0, [%l2 + %g0] 0x14
    add     %l2, 1, %l2
    ba      1b
    sub     %l1, 1, %l1
2:
    mov     INF_DST_CUR, %g1
    stxa    %l2, [%i4 + %g1] 0x14
    ba,a    uz_blk_next

! ---- BTYPE == 1: Fixed Huffman codes [RFC1951 §3.2.6] ----
uz_fixed:
    set     INF_LENS, %l1
    add     %i4, %l1, %l1
    clr     %l2
    mov     8, %g1
1:
    stba    %g1, [%l1 + %l2] 0x14
    add     %l2, 1, %l2
    cmp     %l2, 144
    blu     %xcc, 1b
    nop
    mov     9, %g1
2:
    stba    %g1, [%l1 + %l2] 0x14
    add     %l2, 1, %l2
    cmp     %l2, 256
    blu     %xcc, 2b
    nop
    mov     7, %g1
3:
    stba    %g1, [%l1 + %l2] 0x14
    add     %l2, 1, %l2
    cmp     %l2, 280
    blu     %xcc, 3b
    nop
    mov     8, %g1
4:
    stba    %g1, [%l1 + %l2] 0x14
    add     %l2, 1, %l2
    cmp     %l2, 288
    blu     %xcc, 4b
    nop
    mov     %l1, %o0
    mov     288, %o1
    set     INF_LIT_TBL, %o2
    add     %i4, %o2, %o2
    call    inf_build_huff
    mov     %i4, %o3
    brz     %o0, uz_fail
    nop
    ! 32 fixed distance codes of length 5
    clr     %l2
    mov     5, %g1
5:
    stba    %g1, [%l1 + %l2] 0x14
    add     %l2, 1, %l2
    cmp     %l2, 32
    blu     %xcc, 5b
    nop
    mov     %l1, %o0
    mov     32, %o1
    set     INF_DIST_TBL, %o2
    add     %i4, %o2, %o2
    call    inf_build_huff
    mov     %i4, %o3
    brz     %o0, uz_fail
    nop
    mov     %i4, %o0
    call    inf_decode_huff_block
    mov     %l7, %o1
    brz     %o0, uz_fail
    nop
    ba,a    uz_blk_next

! ---- BTYPE == 2: Dynamic Huffman codes [RFC1951 §3.2.7] ----
uz_dynamic:
    mov     %i4, %o0
    call    inf_get_bits
    mov     5, %o1
    brz     %o1, uz_fail
    add     %o0, 257, %l1                   ! %l1 = HLIT (257..286)
    mov     %i4, %o0
    call    inf_get_bits
    mov     5, %o1
    brz     %o1, uz_fail
    add     %o0, 1, %l2                     ! %l2 = HDIST (1..32)
    mov     %i4, %o0
    call    inf_get_bits
    mov     4, %o1
    brz     %o1, uz_fail
    add     %o0, 4, %l3                     ! %l3 = HCLEN (4..19)
    cmp     %l1, 286
    bgu     %xcc, uz_fail
    nop
    cmp     %l2, 30
    bgu     %xcc, uz_fail
    nop
    ! Zero lens[0..18] and read HCLEN 3-bit code-length code lengths
    set     INF_LENS, %l4
    add     %i4, %l4, %l4
    clr     %l5
1:
    stba    %g0, [%l4 + %l5] 0x14
    add     %l5, 1, %l5
    cmp     %l5, 19
    blu     %xcc, 1b
    nop
    clr     %l5                             ! i = 0..HCLEN-1
2:
    cmp     %l5, %l3
    bgeu    %xcc, 3f
    nop
    mov     %i4, %o0
    call    inf_get_bits
    mov     3, %o1
    brz     %o1, uz_fail
    nop
    set     inf_cl_order - inf_pc_ref, %g1
    add     %l7, %g1, %o2
    ldub    [%o2 + %l5], %o3                ! target slot
    stba    %o0, [%l4 + %o3] 0x14
    ba      2b
    add     %l5, 1, %l5
3:
    ! Build code-length Huffman table temporarily in INF_LIT_TBL
    mov     %l4, %o0
    mov     19, %o1
    set     INF_LIT_TBL, %o2
    add     %i4, %o2, %o2
    call    inf_build_huff
    mov     %i4, %o3
    brz     %o0, uz_fail
    nop
    ! Decode HLIT + HDIST code lengths into INF_LENS (%l4)
    add     %l1, %l2, %l3                   ! total = HLIT + HDIST
    clr     %l5                             ! idx = 0
4:
    cmp     %l5, %l3
    bgeu    %xcc, 9f
    nop
    mov     %i4, %o0
    set     INF_LIT_TBL, %o1
    call    inf_decode_sym
    add     %i4, %o1, %o1
    brlz    %o0, uz_fail
    nop
    cmp     %o0, 16
    bgeu    %xcc, 5f
    nop
    stba    %o0, [%l4 + %l5] 0x14
    ba      4b
    add     %l5, 1, %l5
5:
    cmp     %o0, 16
    bne     %xcc, 6f
    nop
    ! Symbol 16: repeat previous length 3..6 times
    brz     %l5, uz_fail
    sub     %l5, 1, %g1
    lduba   [%l4 + %g1] 0x14, %l6           ! repeat val
    mov     %i4, %o0
    call    inf_get_bits
    mov     2, %o1
    brz     %o1, uz_fail
    add     %o0, 3, %o2                     ! repeat count
    ba,a    8f
6:
    cmp     %o0, 17
    bne     %xcc, 7f
    nop
    ! Symbol 17: zero 3..10 times
    clr     %l6
    mov     %i4, %o0
    call    inf_get_bits
    mov     3, %o1
    brz     %o1, uz_fail
    add     %o0, 3, %o2
    ba,a    8f
7:
    cmp     %o0, 18
    bne     %xcc, uz_fail
    nop
    ! Symbol 18: zero 11..138 times
    clr     %l6
    mov     %i4, %o0
    call    inf_get_bits
    mov     7, %o1
    brz     %o1, uz_fail
    add     %o0, 11, %o2
8:
    add     %l5, %o2, %g1
    cmp     %g1, %l3
    bgu     %xcc, uz_fail
    nop
81:
    stba    %l6, [%l4 + %l5] 0x14
    add     %l5, 1, %l5
    subcc   %o2, 1, %o2
    bne     %xcc, 81b
    nop
    ba,a    4b
9:
    ! Build literal/length table (HLIT) and distance table (HDIST)
    mov     %l4, %o0
    mov     %l1, %o1
    set     INF_LIT_TBL, %o2
    add     %i4, %o2, %o2
    call    inf_build_huff
    mov     %i4, %o3
    brz     %o0, uz_fail
    nop
    add     %l4, %l1, %o0
    mov     %l2, %o1
    set     INF_DIST_TBL, %o2
    add     %i4, %o2, %o2
    call    inf_build_huff
    mov     %i4, %o3
    brz     %o0, uz_fail
    nop
    mov     %i4, %o0
    call    inf_decode_huff_block
    mov     %l7, %o1
    brz     %o0, uz_fail
    nop

uz_blk_next:
    brz     %l0, uz_blk_loop                ! loop until BFINAL == 1
    nop
    mov     INF_DST_CUR, %g1
    ldxa    [%i4 + %g1] 0x14, %o0
    sub     %o0, %i2, %i1                   ! out_len = dst_cur - dst_base
    ret
    restore %g0, 1, %o0

uz_fail:
    clr     %i1
    ret
    restore %g0, 0, %o0

! ==================== Solaris fiocompress/DCFS ('Zcmp' v1) Decompressor ====================

! ofw_zcmp_decompress(%o0=src_pa, %o1=src_len, %o2=dst_pa, %o3=dst_cap, %o4=ws_pa)
!   -> %o0=1/0, %o1=uncompressed_len
! Decompresses Solaris 'Zcmp' v1 (alg=1 zlib) multi-block files cleanly in guest RAM.
ofw_zcmp_decompress:
    save    %sp, -192, %sp
    cmp     %i1, 48
    blu     %xcc, zc_fail
    nop
    call    ofw_be64_pa
    mov     %i0, %o0                        ! magic
    set     0x5A636D70, %g1                 ! 0x000000005A636D70 ("Zcmp")
    cmp     %o0, %g1
    bne     %xcc, zc_fail
    nop
    call    ofw_be64_pa
    add     %i0, 8, %o0                     ! ver == 1
    cmp     %o0, 1
    bne     %xcc, zc_fail
    nop
    call    ofw_be64_pa
    add     %i0, 16, %o0                    ! alg == 1 (zlib)
    cmp     %o0, 1
    bne     %xcc, zc_fail
    nop
    call    ofw_be64_pa
    add     %i0, 24, %o0                    ! usize
    mov     %o0, %l0
    cmp     %l0, %i3                        ! usize > dst_cap?
    bgu     %xcc, zc_fail
    nop
    call    ofw_be64_pa
    add     %i0, 32, %o0                    ! bsize
    brz     %o0, zc_fail
    mov     %o0, %l1
    ! nblks = (usize + bsize - 1) / bsize
    add     %l0, %l1, %l2
    sub     %l2, 1, %l2
    udivx   %l2, %l1, %l2                   ! %l2 = nblks
    sllx    %l2, 3, %g1
    add     %g1, 40, %g1
    cmp     %g1, %i1                        ! 40 + nblks*8 > src_len?
    bgu     %xcc, zc_fail
    nop
    ! Decompress each block b = 0..nblks-1
    clr     %l3                             ! b = 0
zc_blk_loop:
    cmp     %l3, %l2
    bgeu    %xcc, zc_ok
    nop
    sllx    %l3, 3, %g1
    add     %g1, 40, %g1
    call    ofw_be64_pa
    add     %i0, %g1, %o0                   ! soff
    mov     %o0, %l4
    add     %l3, 1, %g1
    cmp     %g1, %l2
    bgeu    %xcc, 1f
    nop
    sllx    %g1, 3, %g1
    add     %g1, 40, %g1
    call    ofw_be64_pa
    add     %i0, %g1, %o0                   ! eoff
    ba,a    2f
1:
    mov     %i1, %o0                        ! last block ends at src_len
2:
    mov     %o0, %l5                        ! %l5 = eoff
    cmp     %l4, %i1
    bgeu    %xcc, zc_fail
    nop
    cmp     %l5, %i1
    bgu     %xcc, zc_fail
    nop
    cmp     %l5, %l4
    bleu    %xcc, zc_fail
    nop
    ! expected = min(bsize, usize - b * bsize)
    mulx    %l3, %l1, %l6                   ! out_off = b * bsize
    sub     %l0, %l6, %o3
    cmp     %o3, %l1
    bleu    %xcc, 3f
    nop
    mov     %l1, %o3
3:
    add     %i0, %l4, %o0                   ! src + soff
    sub     %l5, %l4, %o1                   ! eoff - soff
    add     %i2, %l6, %o2                   ! dst + b * bsize
    call    ofw_zlib_uncompress
    mov     %i4, %o4                        ! ws_pa
    brz     %o0, zc_fail
    nop
    ba      zc_blk_loop
    add     %l3, 1, %l3

zc_ok:
    mov     %l0, %i1
    ret
    restore %g0, 1, %o0
zc_fail:
    clr     %i1
    ret
    restore %g0, 0, %o0

! ==================== RFC 1951 Static Tables ====================
    .align 2
inf_len_base:
    .half 3, 4, 5, 6, 7, 8, 9, 10
    .half 11, 13, 15, 17, 19, 23, 27, 31
    .half 35, 43, 51, 59, 67, 83, 99, 115
    .half 131, 163, 195, 227, 258

inf_dist_base:
    .half 1, 2, 3, 4, 5, 7, 9, 13
    .half 17, 25, 33, 49, 65, 97, 129, 193
    .half 257, 385, 513, 769, 1025, 1537, 2049, 3073
    .half 4097, 6145, 8193, 12289, 16385, 24577

inf_len_extra:
    .byte 0, 0, 0, 0, 0, 0, 0, 0
    .byte 1, 1, 1, 1, 2, 2, 2, 2
    .byte 3, 3, 3, 3, 4, 4, 4, 4
    .byte 5, 5, 5, 5, 0

inf_dist_extra:
    .byte 0, 0, 0, 0, 1, 1, 2, 2
    .byte 3, 3, 4, 4, 5, 5, 6, 6
    .byte 7, 7, 8, 8, 9, 9, 10, 10
    .byte 11, 11, 12, 12, 13, 13

inf_cl_order:
    .byte 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15

    .align 4
