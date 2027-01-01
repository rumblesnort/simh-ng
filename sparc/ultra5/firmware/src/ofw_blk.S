! ofw_blk.S: Clean-room SPARC v9 polled console, PCI0646 IDE/ATAPI,
!            SBus ESP/FAS SCSI, and Sun VTOC block drivers
!
! Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
! SPDX-License-Identifier: BSD-3-Clause
!
! Clean-Room Sources Cited:
!   [SAB82532] Siemens SAB 82532 ESCC2 User's Manual
!   [Z8530]    Zilog Z8530/Z85C30 ESCC Technical Manual
!   [CMD646]   CMD Technology PCI0646 Dual Channel PCI IDE Data Sheet
!   [ATA4]     ANSI INCITS 317-1998 AT Attachment with Packet Interface (ATA/ATAPI-4)
!   [FAS366]   QLogic FAS366 / NCR 53C9X SCSI Controller Data Sheet
!   [SPC-3]    INCITS 408-2005 SCSI Primary Commands - 3 (SPC-3)
!   [SBC-2]    INCITS 405-2005 SCSI Block Commands - 2 (SBC-2)
!   [SUNVTOC]  SunOS Disk Label / VTOC On-Disk Structure (magic 0xDABE)
!
! Register contract:
!   All routines in this file are pure leaf SPARC v9 functions (zero save/restore,
!   zero guest stack traffic). They preserve %o0, %g2..%g7, %sp, %fp, %l*, %i*,
!   and %o7 (saving nested return addresses and locals in PROM scratch SRAM
!   0x1FFF0070780..0x1FFF00707FF and sector staging buffer 0x1FFF007F000).

    .equ BLK_SRAM_PA,        0x1FFF0070000
    .equ BLK_BUF_OFF,        0xF000         ! 2048 B sector staging buffer in SRAM
    .equ BLK_SAVE_O7_A,      0x780          ! ofw_blk_read_bytes saved %o7
    .equ BLK_SAVE_O7_B,      0x788          ! leaf helper saved %o7
    .equ BLK_UNIT,           0x790
    .equ BLK_CUR_OFF,        0x798
    .equ BLK_REM,            0x7A0
    .equ BLK_DST,            0x7A8
    .equ BLK_DST_IS_PA,      0x7B0
    .equ BLK_CACHE_TAG,      0x7B8          ! 0 = invalid, (unit + 1) = valid
    .equ BLK_CACHE_LBA,      0x7C0
    .equ BLK_TMP0,           0x7C8
    .equ BLK_TMP1,           0x7D0
    .equ BLK_TMP2,           0x7D8
    .equ BLK_VTOC_O7,        0x7E0
    .equ BLK_VTOC_SLICE,     0x7E8
    .equ BLK_PUTS_O7,        0x7F0
    .equ BLK_PUTS_PTR,       0x7F8
    .equ BLK_MULTI_CNT,      0x738          ! multi-block count / byte limit

! ==================== Polled Serial Console (SAB82532 / Z8530) ====================

! ofw_uart_putc(%o1 = byte)
! Preserves %o0, %o2, %o3, %o4, %o7, %g2..%g7, %sp, %fp, %l*, %i*.
! Clobbers %o5, %g1.
ofw_uart_putc:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     0x64, %g1
    lduwa   [%o5 + %g1] 0x14, %g1           ! board_id (1=SBUS, 2=SABRE, 3=HUMMINGBIRD)
    cmp     %g1, 1
    be      %xcc, 1f
    nop
    ! [SAB82532] Ch A XFIFO at PA 0x1FFF1400000
    setx    0x1FFF1400000, %g1, %o5
    retl
    stba    %o1, [%o5 + %g0] 0x15
1:
    ! [Z8530] Ch A Data at PA 0x1FFF1100006
    setx    0x1FFF1100006, %g1, %o5
    retl
    stba    %o1, [%o5 + %g0] 0x15

! ofw_uart_getc() -> %o1 = byte (0..255) or -2 if RX FIFO empty
! Preserves %o0, %o4, %o7, %g2..%g7, %sp, %fp, %l*, %i*.
! Clobbers %o2, %o3, %o5, %g1.
ofw_uart_getc:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     0x64, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    cmp     %g1, 1
    be      %xcc, 2f
    nop
    ! [SAB82532] Ch A base PA 0x1FFF1400000: STAR=+0x20 (RFNE=0x20), RFIFO=+0x00, RFC=+0x28 (RFDF=0x10)
    setx    0x1FFF1400000, %g1, %o5
    mov     0x20, %g1
    lduba   [%o5 + %g1] 0x15, %o2           ! STAR
    andcc   %o2, 0x20, %g0
    be      %xcc, 1f
    nop
    lduba   [%o5 + %g0] 0x15, %o1           ! pop data byte
    mov     0x28, %g1
    lduba   [%o5 + %g1] 0x15, %o2           ! RFC
    andcc   %o2, 0x10, %g0                  ! RFDF=1 -> (data, status) pair mode
    be      %xcc, 3f
    nop
    lduba   [%o5 + %g0] 0x15, %g0           ! discard paired status byte
3:
    retl
    nop
2:
    ! [Z8530] Ch A base PA 0x1FFF1100000: RR0=+0x04 (RX_AVAIL=0x01), Data=+0x06
    setx    0x1FFF1100000, %g1, %o5
    mov     4, %g1
    lduba   [%o5 + %g1] 0x15, %o2           ! RR0
    andcc   %o2, 1, %g0
    be      %xcc, 1f
    nop
    mov     6, %g1
    retl
    lduba   [%o5 + %g1] 0x15, %o1
1:
    retl
    mov     -2, %o1

! ofw_uart_puts_va(%o1 = NUL-terminated string VA/ROM ptr)
! Preserves %o0, %o4, %g2..%g7, %sp, %fp, %l*, %i*. Clobbers %o1, %o2, %o5, %g1.
ofw_uart_puts_va:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_PUTS_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     %o1, %o2
1:
    ldub    [%o2], %o1
    brz     %o1, 2f
    nop
    call    ofw_uart_putc
    add     %o2, 1, %o2
    ba,a    1b
2:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_PUTS_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ofw_uart_puts_pa(%o1 = NUL-terminated string PA via ASI 0x14)
! Preserves %o0, %o4, %g2..%g7, %sp, %fp, %l*, %i*. Clobbers %o1, %o2, %o5, %g1.
ofw_uart_puts_pa:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_PUTS_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     %o1, %o2
1:
    lduba   [%o2 + %g0] 0x14, %o1
    brz     %o1, 2f
    nop
    call    ofw_uart_putc
    add     %o2, 1, %o2
    ba,a    1b
2:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_PUTS_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ofw_uart_puthex64(%o1 = uint64 value)
! Prints minimal lowercase hex (no leading zeros, "0" if zero).
! Preserves %o0, %o4, %g2..%g7, %sp, %fp, %l*, %i*. Clobbers %o1, %o2, %o3, %o5, %g1.
ofw_uart_puthex64:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_PUTS_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     BLK_PUTS_PTR, %g1
    stxa    %o1, [%o5 + %g1] 0x14           ! save value
    mov     60, %o2                         ! bit shift (60 down to 0)
    clr     %o3                             ! seen_nonzero = 0
1:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_PUTS_PTR, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    srlx    %o1, %o2, %o1
    and     %o1, 0x0F, %o1
    brnz    %o1, 2f
    nop
    brnz    %o3, 2f
    nop
    brnz    %o2, 3f                         ! skip leading zero unless last nibble
    nop
2:
    mov     1, %o3
    cmp     %o1, 10
    blu     %xcc, 4f
    nop
    ba      5f
    add     %o1, 87, %o1                    ! 'a' - 10
4:
    add     %o1, 48, %o1                    ! '0'
5:
    call    ofw_uart_putc
    nop
3:
    brz     %o2, 6f
    nop
    ba      1b
    sub     %o2, 4, %o2
6:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_PUTS_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ==================== Polled Block Sector Reader ====================
! ofw_blk_read_multi_pa(%o1 = unit [0=HDD, 2=CD], %o2 = native lba, %o3 = dst_pa,
!                       %o4 = cnt_blocks [1..128 ATA, 1..16 ATAPI/ESP])
!   Reads cnt_blocks native blocks (512 B for unit 0, 2048 B for unit 2) into
!   physical address %o3 via ASI 0x14.
!   Returns %o1 = 1 on success, 0 on failure.
!   Preserves %o0, %g2..%g7, %sp, %fp, %l*, %i*, %o7.
ofw_blk_read_sector_pa:
    mov     1, %o4
ofw_blk_read_multi_pa:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_MULTI_CNT, %g1
    stxa    %o4, [%o5 + %g1] 0x14           ! save cnt_blocks
    mov     0x64, %g1
    lduwa   [%o5 + %g1] 0x14, %o4           ! board_id (1=SBUS, 2=SABRE, 3=HUMMINGBIRD)
    cmp     %o4, 1
    be      %xcc, blk_sbus_esp_read
    nop
    mov     0x624, %g1
    lduwa   [%o5 + %g1] 0x14, %g1           ! boot_mode (3 = SYM53C875 GLM/GLMB)
    cmp     %g1, 3
    be      %xcc, blk_psycho_glm_read
    nop
    cmp     %o4, 4
    be      %xcc, blk_psycho_glm_read
    nop

    ! ---- PCI0646 IDE / ATAPI [CMD646, ATA4] ----
    cmp     %o1, 2
    be      %xcc, blk_pci_atapi_read
    nop
    brnz    %o1, blk_rd_fail
    nop

    ! Primary Master ATA PIO READ SECTORS (0x20), cnt*512 B, PCI I/O 0x1F0..0x1F7
    mov     BLK_MULTI_CNT, %g1
    ldxa    [%o5 + %g1] 0x14, %o1           ! cnt (1..128)
    setx    0x1FE020001F0, %g1, %o5
    mov     7, %g1
    lduba   [%o5 + %g1] 0x15, %o4           ! status
    cmp     %o4, 0xFF
    be      %xcc, blk_rd_fail
    nop
    brz     %o4, blk_rd_fail
    nop
    ! Mask IDE IRQ during polled PIO (devctl at 0x3F6 = base + 0x206, nIEN=0x02)
    mov     0x206, %g1
    mov     0x02, %o4
    stba    %o4, [%o5 + %g1] 0x15
    ! Program LBA28 registers
    srlx    %o2, 24, %o4
    and     %o4, 0x0F, %o4
    or      %o4, 0xE0, %o4                  ! LBA=1, DEV=0, LBA[27:24]
    mov     6, %g1
    stba    %o4, [%o5 + %g1] 0x15           ! dev
    mov     2, %g1
    stba    %o1, [%o5 + %g1] 0x15           ! nsect = cnt
    and     %o2, 0xFF, %o4
    mov     3, %g1
    stba    %o4, [%o5 + %g1] 0x15           ! lba0
    srlx    %o2, 8, %o4
    and     %o4, 0xFF, %o4
    mov     4, %g1
    stba    %o4, [%o5 + %g1] 0x15           ! lba1
    srlx    %o2, 16, %o4
    and     %o4, 0xFF, %o4
    mov     5, %g1
    stba    %o4, [%o5 + %g1] 0x15           ! lba2
    mov     0x20, %o4                       ! ATA READ SECTORS
    mov     7, %g1
    stba    %o4, [%o5 + %g1] 0x15           ! cmd
    lduba   [%o5 + %g1] 0x15, %o4           ! status
    andcc   %o4, 0x01, %g0                  ! ERR?
    bne     %xcc, blk_pci_ata_err
    nop
    andcc   %o4, 0x08, %g0                  ! DRQ?
    be      %xcc, blk_pci_ata_err
    nop
    ! Drain cnt * 512 bytes (16-bit PIO halfwords)
    sllx    %o1, 9, %o1                     ! total bytes = cnt * 512
    clr     %o4
1:
    lduha   [%o5 + %g0] 0x15, %g1
    stha    %g1, [%o3 + %o4] 0x14
    add     %o4, 2, %o4
    cmp     %o4, %o1
    blu     %xcc, 1b
    nop
    mov     7, %g1
    lduba   [%o5 + %g1] 0x15, %g0           ! clear IRQ latch
    mov     0x206, %g1
    stba    %g0, [%o5 + %g1] 0x15           ! restore nIEN=0
    retl
    mov     1, %o1

blk_pci_ata_err:
    mov     0x206, %g1
    stba    %g0, [%o5 + %g1] 0x15
    retl
    clr     %o1

    ! Secondary Master ATAPI PIO PACKET (0xA0) + SCSI READ(10) (0x28), cnt*2048 B (cnt<=16)
blk_pci_atapi_read:
    mov     BLK_MULTI_CNT, %g1
    ldxa    [%o5 + %g1] 0x14, %o1           ! cnt (1..16)
    setx    0x1FE02000170, %g1, %o5
    mov     0xA0, %o4
    mov     6, %g1
    stba    %o4, [%o5 + %g1] 0x15           ! select master
    mov     7, %g1
    lduba   [%o5 + %g1] 0x15, %o4           ! status
    cmp     %o4, 0xFF
    be      %xcc, blk_rd_fail
    nop
    mov     0x206, %g1
    mov     0x02, %o4
    stba    %o4, [%o5 + %g1] 0x15           ! devctl (0x376): nIEN=1
    mov     1, %g1
    stba    %g0, [%o5 + %g1] 0x15           ! feat = 0 (PIO)
    mov     4, %g1
    stba    %g0, [%o5 + %g1] 0x15           ! BCL lo = 0x00
    mov     5, %g1
    mov     0x80, %o4
    stba    %o4, [%o5 + %g1] 0x15           ! BCL hi = 0x80 (32 KB)
    mov     7, %g1
    mov     0xA0, %o4                       ! ATAPI PACKET
    stba    %o4, [%o5 + %g1] 0x15
    lduba   [%o5 + %g1] 0x15, %o4
    andcc   %o4, 0x01, %g0                  ! ERR?
    bne     %xcc, blk_pci_ata_err
    nop
    andcc   %o4, 0x08, %g0                  ! DRQ?
    be      %xcc, blk_pci_ata_err
    nop
    ! Write 12-byte SCSI READ(10) CDB as 6 big-endian 16-bit halfwords [SBC-2]
    set     0x2800, %o4                     ! [0]=0x28 (READ10), [1]=0x00
    stha    %o4, [%o5 + %g0] 0x15
    srlx    %o2, 16, %o4                    ! [2..3]=lba[31:16]
    stha    %o4, [%o5 + %g0] 0x15
    stha    %o2, [%o5 + %g0] 0x15           ! [4..5]=lba[15:0] (stha uses low 16 bits)
    stha    %g0, [%o5 + %g0] 0x15           ! [6]=0x00, [7]=cnt_hi (0)
    sllx    %o1, 8, %o4                     ! [8]=cnt_lo, [9]=0x00
    stha    %o4, [%o5 + %g0] 0x15
    stha    %g0, [%o5 + %g0] 0x15           ! [10..11]=0x0000
    ! Check DRQ for cnt*2048-byte data-in phase (cnt <= 16 fits in single 32 KB DRQ)
    mov     7, %g1
    lduba   [%o5 + %g1] 0x15, %o4
    andcc   %o4, 0x01, %g0                  ! ERR?
    bne     %xcc, blk_pci_ata_err
    nop
    andcc   %o4, 0x08, %g0                  ! DRQ?
    be      %xcc, blk_pci_ata_err
    nop
    ! Drain cnt * 2048 bytes (16-bit PIO halfwords)
    sllx    %o1, 11, %o1                    ! total bytes = cnt * 2048
    clr     %o4
1:
    lduha   [%o5 + %g0] 0x15, %g1
    stha    %g1, [%o3 + %o4] 0x14
    add     %o4, 2, %o4
    cmp     %o4, %o1
    blu     %xcc, 1b
    nop
    mov     7, %g1
    lduba   [%o5 + %g1] 0x15, %g0           ! clear completion IRQ
    mov     0x206, %g1
    stba    %g0, [%o5 + %g1] 0x15           ! restore nIEN=0
    retl
    mov     1, %o1

    ! ---- SBus NCR 53C9X ESP / QLogic FAS366 Polled PIO SCSI [FAS366, SBC-2] ----
    ! %o1 = unit (0 -> target 0 / 512 B, 2 -> target 6 / 2048 B)
    ! %o2 = native lba, %o3 = dst_pa, %o5 = BLK_SRAM_PA, BLK_MULTI_CNT = cnt (1..16)
blk_sbus_esp_read:
    mov     BLK_MULTI_CNT, %g1
    ldxa    [%o5 + %g1] 0x14, %g1           ! cnt
    ! Save expected byte count in BLK_TMP1 and target ID in BLK_TMP2
    cmp     %o1, 2
    be      %xcc, 1f
    nop
    brnz    %o1, blk_rd_fail
    nop
    sllx    %g1, 9, %g1                     ! cnt * 512
    mov     BLK_TMP1, %o1
    stxa    %g1, [%o5 + %o1] 0x14           ! expected = cnt * 512
    mov     BLK_TMP2, %o1
    stxa    %g0, [%o5 + %o1] 0x14           ! target = 0
    ba,a    2f
1:
    sllx    %g1, 11, %g1                    ! cnt * 2048
    mov     BLK_TMP1, %o1
    stxa    %g1, [%o5 + %o1] 0x14           ! expected = cnt * 2048
    mov     6, %g1
    mov     BLK_TMP2, %o1
    stxa    %g1, [%o5 + %o1] 0x14           ! target = 6
2:
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %o4           ! board_flags
    ! Select ESP (0x1FFE8800000) vs FAS366 (0x1FFE8810000) via board_flags bit 8
    andcc   %o4, 0x100, %g0
    bne     %xcc, 3f
    nop
    setx    0x1FFE8800000, %g1, %o5
    ba,a    4f
3:
    setx    0x1FFE8810000, %g1, %o5
4:
    ! Flush FIFO (CMD=0x01) and clear any stale INTR (+0x14)
    mov     0x0C, %g1
    mov     0x01, %o4
    stba    %o4, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    ! Write BUSID (+0x10) = target
    setx    BLK_SRAM_PA, %g1, %o4
    mov     BLK_TMP2, %g1
    ldxa    [%o4 + %g1] 0x14, %o1           ! target (0 or 6)
    mov     0x10, %g1
    stba    %o1, [%o5 + %g1] 0x15           ! BUSID
    mov     BLK_MULTI_CNT, %g1
    ldxa    [%o4 + %g1] 0x14, %o1           ! cnt (1..16)
    ! Push 10-byte SCSI READ(10) CDB into FIFO (+0x08)
    mov     0x08, %g1
    mov     0x28, %o4
    stba    %o4, [%o5 + %g1] 0x15           ! [0] READ(10)
    stba    %g0, [%o5 + %g1] 0x15           ! [1] flags=0
    srlx    %o2, 24, %o4
    stba    %o4, [%o5 + %g1] 0x15           ! [2] lba[31:24]
    srlx    %o2, 16, %o4
    stba    %o4, [%o5 + %g1] 0x15           ! [3] lba[23:16]
    srlx    %o2, 8, %o4
    stba    %o4, [%o5 + %g1] 0x15           ! [4] lba[15:8]
    stba    %o2, [%o5 + %g1] 0x15           ! [5] lba[7:0]
    stba    %g0, [%o5 + %g1] 0x15           ! [6] group=0
    srlx    %o1, 8, %o4
    stba    %o4, [%o5 + %g1] 0x15           ! [7] cnt_hi
    stba    %o1, [%o5 + %g1] 0x15           ! [8] cnt_lo
    stba    %g0, [%o5 + %g1] 0x15           ! [9] control=0
    ! Issue SELECT WITHOUT ATN (0x41, non-DMA)
    mov     0x0C, %g1
    mov     0x41, %o4
    stba    %o4, [%o5 + %g1] 0x15
    ! Read STAT (+0x10) and INTR (+0x14)
    mov     0x10, %g1
    lduba   [%o5 + %g1] 0x15, %o1           ! STAT
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %o2           ! INTR
    andcc   %o2, 0x20, %g0                  ! DISCON (target absent)?
    bne     %xcc, blk_rd_fail
    nop
    and     %o1, 0x07, %o1                  ! phase
    cmp     %o1, 0x01                       ! ESP_PHASE_DATA_IN?
    bne     %xcc, blk_esp_finish_err
    nop
    ! Drain DATA_IN in 16-byte PIO chunks via CMD=0x10 (TRANSFER INFORMATION)
    clr     %o4                             ! %o4 = bytes stored into dst_pa
blk_esp_xfer_loop:
    mov     16, %o1
    stba    %o1, [%o5 + %g0] 0x15           ! TCOUNT_LO = 16
    mov     0x04, %g1
    stba    %g0, [%o5 + %g1] 0x15           ! TCOUNT_MID = 0
    mov     0x38, %g1
    stba    %g0, [%o5 + %g1] 0x15           ! TCOUNT_HI = 0
    mov     0x0C, %g1
    mov     0x10, %o1                       ! TRANSFER INFORMATION (PIO)
    stba    %o1, [%o5 + %g1] 0x15
    ! Drain FIFO before checking STAT (last chunk transitions phase to STAT)
    mov     0x1C, %g1
    lduba   [%o5 + %g1] 0x15, %o2           ! FIFO_CNT
    and     %o2, 0x1F, %o2
    brz     %o2, blk_esp_chk_phase
    nop
    ! Load expected byte limit into %o1
    setx    BLK_SRAM_PA, %g1, %o1
    mov     BLK_TMP1, %g1
    ldxa    [%o1 + %g1] 0x14, %o1           ! expected_bytes
blk_esp_pop_loop:
    mov     0x08, %g1
    lduba   [%o5 + %g1] 0x15, %g1           ! pop byte from FIFO
    cmp     %o4, %o1
    bgeu    %xcc, 1f
    nop
    stba    %g1, [%o3 + %o4] 0x14
    add     %o4, 1, %o4
1:
    subcc   %o2, 1, %o2
    bne     %xcc, blk_esp_pop_loop
    nop
blk_esp_chk_phase:
    mov     0x10, %g1
    lduba   [%o5 + %g1] 0x15, %o1           ! STAT
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0           ! clear INTR
    and     %o1, 0x07, %o1
    cmp     %o1, 0x01                       ! still ESP_PHASE_DATA_IN?
    be      %xcc, blk_esp_xfer_loop
    nop
    ! Complete STATUS / MSG_IN phase (CMD=0x11, pop status+msg, CMD=0x12)
    mov     0x0C, %g1
    mov     0x11, %o1                       ! INITIATOR COMMAND COMPLETE
    stba    %o1, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    mov     0x08, %g1
    lduba   [%o5 + %g1] 0x15, %o2           ! status byte (0 = GOOD)
    lduba   [%o5 + %g1] 0x15, %g0           ! msg byte (0 = COMMAND COMPLETE)
    mov     0x0C, %g1
    mov     0x12, %o1                       ! MESSAGE ACCEPTED
    stba    %o1, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    brnz    %o2, blk_rd_fail                ! non-zero SCSI status
    nop
    setx    BLK_SRAM_PA, %g1, %o1
    mov     BLK_TMP1, %g1
    ldxa    [%o1 + %g1] 0x14, %o1
    cmp     %o4, %o1
    bne     %xcc, blk_rd_fail
    nop
    retl
    mov     1, %o1

blk_esp_finish_err:
    ! Drain STATUS/MSG_IN if target returned CHECK CONDITION
    cmp     %o1, 0x03
    bne     %xcc, blk_rd_fail
    nop
    mov     0x0C, %g1
    mov     0x11, %o1
    stba    %o1, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    mov     0x08, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    lduba   [%o5 + %g1] 0x15, %g0
    mov     0x0C, %g1
    mov     0x12, %o1
    stba    %o1, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
blk_rd_fail:
    retl
    clr     %o1

! ofw_esp_read_capacity(%o1 = unit [0=HDD, 2=CD])
!   SBus ESP/FAS polled PIO SCSI READ CAPACITY(10) [SBC-2 §5.10].
!   Returns %o1 = total 512-byte sectors (0 on error/absent).
!   Preserves %o0, %g2..%g7, %sp, %fp, %l*, %i*, %o7.
ofw_esp_read_capacity:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     0x64, %g1
    lduwa   [%o5 + %g1] 0x14, %o4
    cmp     %o4, 1
    bne     %xcc, blk_rd_fail
    nop
    cmp     %o1, 2
    be      %xcc, 1f
    nop
    brnz    %o1, blk_rd_fail
    nop
    clr     %o2                             ! target = 0 (HDD)
    ba,a    2f
1:
    mov     6, %o2                          ! target = 6 (CD-ROM)
2:
    mov     0x600, %g1
    lduwa   [%o5 + %g1] 0x14, %o4           ! board_flags
    andcc   %o4, 0x100, %g0
    bne     %xcc, 3f
    nop
    setx    0x1FFE8800000, %g1, %o5
    ba,a    4f
3:
    setx    0x1FFE8810000, %g1, %o5
4:
    ! Flush FIFO & clear INTR
    mov     0x0C, %g1
    mov     0x01, %o4
    stba    %o4, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    ! BUSID = target (%o2)
    mov     0x10, %g1
    stba    %o2, [%o5 + %g1] 0x15
    ! Push 10-byte READ CAPACITY(10) CDB (opcode 0x25) into FIFO (+0x08)
    mov     0x08, %g1
    mov     0x25, %o4
    stba    %o4, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    stba    %g0, [%o5 + %g1] 0x15
    ! SELECT WITHOUT ATN (0x41)
    mov     0x0C, %g1
    mov     0x41, %o4
    stba    %o4, [%o5 + %g1] 0x15
    mov     0x10, %g1
    lduba   [%o5 + %g1] 0x15, %o1           ! STAT
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %o4           ! INTR
    andcc   %o4, 0x20, %g0
    bne     %xcc, blk_rd_fail
    nop
    and     %o1, 0x07, %o1
    cmp     %o1, 0x01                       ! DATA_IN?
    bne     %xcc, blk_esp_finish_err
    nop
    ! Transfer 8-byte response via PIO (CMD=0x10)
    mov     8, %o4
    stba    %o4, [%o5 + %g0] 0x15
    mov     0x04, %g1
    stba    %g0, [%o5 + %g1] 0x15
    mov     0x38, %g1
    stba    %g0, [%o5 + %g1] 0x15
    mov     0x0C, %g1
    mov     0x10, %o4
    stba    %o4, [%o5 + %g1] 0x15
    ! Pop 8 bytes: last_lba (BE32) into %o3, blk_sz (BE32) into %o4
    mov     0x08, %g1
    lduba   [%o5 + %g1] 0x15, %o3
    sllx    %o3, 8, %o3
    lduba   [%o5 + %g1] 0x15, %o1
    or      %o3, %o1, %o3
    sllx    %o3, 8, %o3
    lduba   [%o5 + %g1] 0x15, %o1
    or      %o3, %o1, %o3
    sllx    %o3, 8, %o3
    lduba   [%o5 + %g1] 0x15, %o1
    or      %o3, %o1, %o3                   ! %o3 = last_lba
    lduba   [%o5 + %g1] 0x15, %o4
    sllx    %o4, 8, %o4
    lduba   [%o5 + %g1] 0x15, %o1
    or      %o4, %o1, %o4
    sllx    %o4, 8, %o4
    lduba   [%o5 + %g1] 0x15, %o1
    or      %o4, %o1, %o4
    sllx    %o4, 8, %o4
    lduba   [%o5 + %g1] 0x15, %o1
    or      %o4, %o1, %o4                   ! %o4 = blk_sz (512 or 2048)
    ! Drain STATUS / MSG_IN
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    mov     0x0C, %g1
    mov     0x11, %o1
    stba    %o1, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    mov     0x08, %g1
    lduba   [%o5 + %g1] 0x15, %o2           ! status byte
    lduba   [%o5 + %g1] 0x15, %g0           ! msg byte
    mov     0x0C, %g1
    mov     0x12, %o1
    stba    %o1, [%o5 + %g1] 0x15
    mov     0x14, %g1
    lduba   [%o5 + %g1] 0x15, %g0
    brnz    %o2, blk_rd_fail
    nop
    ! Convert (last_lba + 1) * (blk_sz / 512) -> 512-byte sectors
    add     %o3, 1, %o3
    srlx    %o4, 9, %o4                     ! blk_sz / 512 (1 or 4)
    retl
    mulx    %o3, %o4, %o1

! ==================== Byte-Granular Cached Block Reader ====================
! ofw_blk_cache_invalidate(): clears the 2 KB SRAM sector cache tag.
! Preserves %o0, %o1..%o4, %o7, %g2..%g7, %sp, %fp, %l*, %i*.
ofw_blk_cache_invalidate:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_CACHE_TAG, %g1
    retl
    stxa    %g0, [%o5 + %g1] 0x14

! ofw_blk_read_bytes(%o1 = unit [0|2], %o2 = abs_byte_off, %o3 = len,
!                    %o4 = dst_addr, %o5 = dst_is_pa [0=VA, 1=PA])
!   Returns %o1 = 1 on success, 0 on I/O error.
!   Preserves %o0, %g2..%g7, %sp, %fp, %l*, %i*, %o7.
ofw_blk_read_bytes:
    brz     %o3, brb_ok_fast
    nop
    ! Materialize BLK_SRAM_PA (0x1FFF0070000) in %g1 without clobbering %o1..%o5
    sethi   %hi(0x1FFF0070), %g1
    or      %g1, 0x070, %g1
    sllx    %g1, 12, %g1
    ! Save %o5 (dst_is_pa) first so %o5 can hold BLK_SRAM_PA
    add     %g1, BLK_DST_IS_PA, %g1
    stxa    %o5, [%g1 + %g0] 0x14
    sub     %g1, BLK_DST_IS_PA, %o5         ! %o5 = BLK_SRAM_PA
    mov     BLK_SAVE_O7_A, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     BLK_UNIT, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     BLK_CUR_OFF, %g1
    stxa    %o2, [%o5 + %g1] 0x14
    mov     BLK_REM, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    mov     BLK_DST, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    ba,a    brb_loop
brb_ok_fast:
    retl
    mov     1, %o1

brb_loop:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_REM, %g1
    ldxa    [%o5 + %g1] 0x14, %o3           ! rem
    brz     %o3, brb_done_ok
    nop
    mov     BLK_UNIT, %g1
    ldxa    [%o5 + %g1] 0x14, %o1           ! unit (0 or 2)
    mov     BLK_CUR_OFF, %g1
    ldxa    [%o5 + %g1] 0x14, %o2           ! cur_off
    ! Native block size: 512 (shift 9) for unit 0, 2048 (shift 11) for unit 2
    cmp     %o1, 2
    be      %xcc, 1f
    nop
    srlx    %o2, 9, %o4                     ! lba = cur_off >> 9
    and     %o2, 0x1FF, %o2                 ! boff = cur_off & 0x1FF
    mov     512, %g1
    ! Bulk aligned PA fast path: boff == 0 && rem >= 1024 && dst_is_pa == 1 && (dst & 1) == 0
    brnz    %o2, 20f
    nop
    cmp     %o3, 1024
    blu     %xcc, 20f
    nop
    mov     BLK_DST_IS_PA, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    brz     %g1, 20f
    nop
    mov     BLK_DST, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    andcc   %g1, 1, %g0
    bne     %xcc, 20f
    nop
    ! Direct multi-sector read (up to 16 blocks on SBus, 128 on PCI ATA)
    srlx    %o3, 9, %o2                     ! nblks = rem >> 9
    mov     0x64, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    cmp     %g1, 1
    be      %xcc, 10f
    mov     16, %g1
    mov     128, %g1
10:
    cmp     %o2, %g1
    bleu    %xcc, 11f
    nop
    mov     %g1, %o2
11:
    sllx    %o2, 9, %g1                     ! bytes = nblks * 512
    mov     BLK_TMP0, %o3
    stxa    %g1, [%o5 + %o3] 0x14           ! save bytes
    mov     BLK_DST, %g1
    ldxa    [%o5 + %g1] 0x14, %o3           ! dst_pa
    mov     %o2, %o4                        ! cnt_blocks
    mov     BLK_CUR_OFF, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    call    ofw_blk_read_multi_pa
    srlx    %o2, 9, %o2                     ! lba
    brz     %o1, brb_done_err
    nop
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_TMP0, %g1
    ba      brb_advance
    ldxa    [%o5 + %g1] 0x14, %o3           ! %o3 = bytes read
20:
    mov     512, %g1
    sub     %g1, %o2, %g1                   ! avail = 512 - boff
    ba,a    2f
1:
    srlx    %o2, 11, %o4                    ! lba = cur_off >> 11
    and     %o2, 0x7FF, %o2                 ! boff = cur_off & 0x7FF
    ! Bulk aligned PA fast path for CD-ROM: boff == 0 && rem >= 4096 && dst_is_pa == 1 && (dst & 1) == 0
    brnz    %o2, 21f
    nop
    set     4096, %g1
    cmp     %o3, %g1
    blu     %xcc, 21f
    nop
    mov     BLK_DST_IS_PA, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    brz     %g1, 21f
    nop
    mov     BLK_DST, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    andcc   %g1, 1, %g0
    bne     %xcc, 21f
    nop
    srlx    %o3, 11, %o2                    ! nblks = rem >> 11
    cmp     %o2, 16                         ! cap at 16 blocks (32 KB)
    bleu    %xcc, 12f
    nop
    mov     16, %o2
12:
    sllx    %o2, 11, %g1                    ! bytes = nblks * 2048
    mov     BLK_TMP0, %o3
    stxa    %g1, [%o5 + %o3] 0x14
    mov     BLK_DST, %g1
    ldxa    [%o5 + %g1] 0x14, %o3           ! dst_pa
    mov     %o2, %o4                        ! cnt_blocks
    mov     BLK_CUR_OFF, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    call    ofw_blk_read_multi_pa
    srlx    %o2, 11, %o2                    ! lba
    brz     %o1, brb_done_err
    nop
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_TMP0, %g1
    ba      brb_advance
    ldxa    [%o5 + %g1] 0x14, %o3
21:
    mov     2048, %g1
    sub     %g1, %o2, %g1                   ! avail = 2048 - boff
2:
    ! chunk = min(rem, avail) -> store boff in BLK_TMP0, chunk in BLK_TMP1 (temporarily in %o3)
    cmp     %o3, %g1
    bgu     %xcc, 3f
    nop
    mov     %o3, %g1                        ! chunk = rem
3:
    mov     %g1, %o3                        ! %o3 = chunk
    ! Check 2 KB SRAM sector cache: tag == unit + 1 && lba == %o4
    mov     BLK_CACHE_TAG, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    sub     %g1, 1, %g1
    cmp     %g1, %o1
    bne     %xcc, brb_cache_miss
    nop
    mov     BLK_CACHE_LBA, %g1
    ldxa    [%o5 + %g1] 0x14, %g1
    cmp     %g1, %o4
    be      %xcc, brb_copy_chunk
    nop

brb_cache_miss:
    ! Save boff (%o2), chunk (%o3), lba (%o4) in BLK_SAVE_O7_B/BLK_TMP0/BLK_TMP2?
    ! Remember ofw_blk_read_sector_pa uses BLK_TMP1 and BLK_TMP2 on SBus!
    ! Keep boff and chunk in BLK_SAVE_O7_B (+0x788) and BLK_TMP0 (+0x7C8), which
    ! ofw_blk_read_sector_pa NEVER touches!
    mov     BLK_SAVE_O7_B, %g1
    stxa    %o2, [%o5 + %g1] 0x14           ! save boff
    mov     BLK_TMP0, %g1
    stxa    %o3, [%o5 + %g1] 0x14           ! save chunk
    ! Invalidate cache tag before read; record target lba in BLK_CACHE_LBA
    mov     BLK_CACHE_TAG, %g1
    stxa    %g0, [%o5 + %g1] 0x14
    mov     BLK_CACHE_LBA, %g1
    stxa    %o4, [%o5 + %g1] 0x14
    ! Call ofw_blk_read_sector_pa(unit=%o1, lba=%o4, dst_pa=SRAM+BLK_BUF_OFF)
    mov     %o4, %o2                        ! lba
    set     BLK_BUF_OFF, %g1
    call    ofw_blk_read_sector_pa
    add     %o5, %g1, %o3                   ! dst_pa = BLK_SRAM_PA + 0xF000
    brz     %o1, brb_done_err
    nop
    ! Mark cache valid: tag = unit + 1
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_UNIT, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    add     %o1, 1, %o1
    mov     BLK_CACHE_TAG, %g1
    stxa    %o1, [%o5 + %g1] 0x14
    ! Restore boff (%o2) and chunk (%o3)
    mov     BLK_SAVE_O7_B, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    mov     BLK_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o3

brb_copy_chunk:
    ! Copy %o3 bytes from (BLK_SRAM_PA + BLK_BUF_OFF + %o2) to BLK_DST
    set     BLK_BUF_OFF, %g1
    add     %o5, %g1, %o1
    add     %o1, %o2, %o1                   ! %o1 = src_pa
    mov     BLK_DST, %g1
    ldxa    [%o5 + %g1] 0x14, %o2           ! %o2 = dst
    mov     BLK_DST_IS_PA, %g1
    ldxa    [%o5 + %g1] 0x14, %o4           ! %o4 = dst_is_pa
    brnz    %o4, brb_copy_pa
    nop
    ! Copy to guest VA (primary ASI) — 8-byte fast path when both aligned
    or      %o1, %o2, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, brb_copy_va_b
    clr     %o4
    andn    %o3, 7, %o5                     ! %o5 = aligned len
    brz     %o5, brb_copy_va_b
    nop
1:
    ldxa    [%o1 + %o4] 0x14, %g1
    stx     %g1, [%o2 + %o4]
    add     %o4, 8, %o4
    cmp     %o4, %o5
    blu     %xcc, 1b
    nop
brb_copy_va_b:
    cmp     %o4, %o3
    bgeu    %xcc, brb_advance
    nop
    lduba   [%o1 + %o4] 0x14, %g1
    stb     %g1, [%o2 + %o4]
    ba      brb_copy_va_b
    add     %o4, 1, %o4

brb_copy_pa:
    ! Copy to physical address (ASI 0x14) — 8-byte fast path when both aligned
    or      %o1, %o2, %g1
    andcc   %g1, 7, %g0
    bne     %xcc, brb_copy_pa_b
    clr     %o4
    andn    %o3, 7, %o5
    brz     %o5, brb_copy_pa_b
    nop
1:
    ldxa    [%o1 + %o4] 0x14, %g1
    stxa    %g1, [%o2 + %o4] 0x14
    add     %o4, 8, %o4
    cmp     %o4, %o5
    blu     %xcc, 1b
    nop
brb_copy_pa_b:
    cmp     %o4, %o3
    bgeu    %xcc, brb_advance
    nop
    lduba   [%o1 + %o4] 0x14, %g1
    stba    %g1, [%o2 + %o4] 0x14
    ba      brb_copy_pa_b
    add     %o4, 1, %o4

brb_advance:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_CUR_OFF, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    add     %o1, %o3, %o1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     BLK_DST, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    add     %o1, %o3, %o1
    stxa    %o1, [%o5 + %g1] 0x14
    mov     BLK_REM, %g1
    ldxa    [%o5 + %g1] 0x14, %o1
    sub     %o1, %o3, %o1
    stxa    %o1, [%o5 + %g1] 0x14
    ba,a    brb_loop

brb_done_ok:
    mov     BLK_SAVE_O7_A, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    mov     1, %o1

brb_done_err:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_SAVE_O7_A, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o1

! ==================== Sun Disk Label / VTOC Parser [SUNVTOC] ====================
! ofw_vtoc_slice_offset(%o1 = unit [0|2], %o2 = slice [0..7])
!   Returns %o1 = 1 on success (with %o2 = partition byte offset),
!           %o1 = 0 on failure (with %o2 = 0).
!   Preserves %o0, %g2..%g7, %sp, %fp, %l*, %i*, %o7.
ofw_vtoc_slice_offset:
    cmp     %o2, 8
    bgeu    %xcc, vtoc_fail_fast
    nop
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_VTOC_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     BLK_VTOC_SLICE, %g1
    stxa    %o2, [%o5 + %g1] 0x14
    ! Invalidate sector cache so VTOC always reflects current attached disk
    mov     BLK_CACHE_TAG, %g1
    stxa    %g0, [%o5 + %g1] 0x14
    ! Read 512 bytes from offset 0 into BLK_SRAM_PA + BLK_BUF_OFF (dst_is_pa=1)
    clr     %o2                             ! abs_off = 0
    mov     512, %o3                        ! len = 512
    set     BLK_BUF_OFF, %g1
    add     %o5, %g1, %o4                   ! dst_pa = BLK_SRAM_PA + 0xF000
    call    ofw_blk_read_bytes
    mov     1, %o5                          ! dst_is_pa = 1
    brz     %o1, vtoc_fail
    nop
    setx    BLK_SRAM_PA, %g1, %o5
    set     BLK_BUF_OFF, %g1
    add     %o5, %g1, %o3                   ! %o3 = sector 0 PA
    ! Check Sun disk label magic 0xDABE at offset +508
    mov     508, %g1
    lduha   [%o3 + %g1] 0x14, %o4
    set     0xDABE, %g1
    cmp     %o4, %g1
    bne     %xcc, vtoc_no_label
    nop
    ! Load nhead (+436, u16), nsect (+438, u16), slice entry (+444 + slice*8)
    mov     436, %g1
    lduha   [%o3 + %g1] 0x14, %o1           ! nhead
    mov     438, %g1
    lduha   [%o3 + %g1] 0x14, %o2           ! nsect
    mulx    %o1, %o2, %o1                   ! sectors_per_cyl = nhead * nsect
    mov     BLK_VTOC_SLICE, %g1
    ldxa    [%o5 + %g1] 0x14, %o2           ! slice (0..7)
    sllx    %o2, 3, %o2                     ! slice * 8
    add     %o2, 444, %o2
    lduwa   [%o3 + %o2] 0x14, %o4           ! cyl (u32)
    add     %o2, 4, %o2
    lduwa   [%o3 + %o2] 0x14, %g1           ! nblk (u32)
    brz     %g1, vtoc_fail
    nop
    mulx    %o4, %o1, %o2                   ! start_sec = cyl * nhead * nsect
    sllx    %o2, 9, %o2                     ! byte_off = start_sec * 512
    mov     BLK_VTOC_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    mov     1, %o1

vtoc_no_label:
    clr     %o2                             ! byte_off = 0 when no VTOC
    mov     BLK_VTOC_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    mov     1, %o1

vtoc_fail:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_VTOC_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
vtoc_fail_fast:
    clr     %o2
    retl
    clr     %o1

! ==================== Clean-Room SYM53C875 Polled SCRIPTS SCSI Driver ====================
! [SYM53C875] Ch. 4 SCRIPTS & Ch. 5 Register Set (used on Sun E450 / Psycho).
! Low-RAM DMA workspace (free during OFW probe/boot, well below 4 MB kernel load):
!   0x00010000 : CDB (16 B)
!   0x00010020 : STATUS byte (1 B)
!   0x00010024 : MSG_IN byte (1 B)
!   0x00010200 : DATA_IN buffer (up to 4096 B)
    .equ GLM_DMA_BASE,      0x00010000
    .equ GLM_DMA_STAT,      0x00010020
    .equ GLM_DMA_MSG,       0x00010024
    .equ GLM_DMA_DATA,      0x00010200
    .equ GLM_BAR1_0_OFF,    0xFE90
    .equ GLM_BAR2_0_OFF,    0xFE94
    .equ GLM_BAR1_1_OFF,    0xFE98
    .equ GLM_BAR2_1_OFF,    0xFE9C
    .equ GLM_SAVE_O7,       0xFE80
    .equ GLM_SAVE_CH,       0xFE88
    .equ GLM_SAVE_TID,      0xFE8C
    .equ GLM_SAVE_BAR1,     0xFEA0
    .equ GLM_SAVE_BAR2,     0xFEA8
    .equ GLM_SAVE_LEN,      0xFEB0
    .equ GLM_SAVE_CDBLEN,   0xFEB4
    .equ GLM_BOOT_CH_OFF,   0xFEF0
    .equ GLM_BOOT_TID_OFF,  0xFEF4

! glm_put_le32_pa(%o1 = addr_pa, %o2 = uint32_val)
! Writes a 32-bit little-endian word byte-by-byte via ASI 0x15 (PCI MMIO safe).
! Clobbers %g1, %o3.
glm_put_le32_pa:
    and     %o2, 0xFF, %o3
    stba    %o3, [%o1 + %g0] 0x15
    srlx    %o2, 8, %o3
    and     %o3, 0xFF, %o3
    mov     1, %g1
    stba    %o3, [%o1 + %g1] 0x15
    srlx    %o2, 16, %o3
    and     %o3, 0xFF, %o3
    mov     2, %g1
    stba    %o3, [%o1 + %g1] 0x15
    srlx    %o2, 24, %o3
    and     %o3, 0xFF, %o3
    mov     3, %g1
    retl
    stba    %o3, [%o1 + %g1] 0x15

! glm_get_le32_pa(%o1 = addr_pa) -> %o2 = uint32_val
! Clobbers %g1, %o3.
glm_get_le32_pa:
    lduba   [%o1 + %g0] 0x15, %o2
    mov     1, %g1
    lduba   [%o1 + %g1] 0x15, %o3
    sllx    %o3, 8, %o3
    or      %o2, %o3, %o2
    mov     2, %g1
    lduba   [%o1 + %g1] 0x15, %o3
    sllx    %o3, 16, %o3
    or      %o2, %o3, %o2
    mov     3, %g1
    lduba   [%o1 + %g1] 0x15, %o3
    sllx    %o3, 24, %o3
    retl
    or      %o2, %o3, %o2

! ofw_glm_exec_cdb(%o1 = ch [0..1], %o2 = tid [0..15], %o3 = cdb_len, %o4 = data_len)
! Assumes CDB bytes are already stored at PA GLM_DMA_BASE (0x00010000).
! Builds a 7-instruction [SYM53C875] SCRIPTS program in BAR2 RAM, writes DSP
! byte-by-byte (firing synchronously), and checks DSTAT.SIR / DSPS==0xAA / STAT==0.
! Returns %o1 = 1 on success, 0 on failure.
! Preserves %o0, %g2..%g7, %sp, %fp, %l*, %i*.
ofw_glm_exec_cdb:
    setx    BLK_SRAM_PA, %g1, %o5
    set     GLM_SAVE_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    set     GLM_SAVE_CH, %g1
    stwa    %o1, [%o5 + %g1] 0x14
    set     GLM_SAVE_TID, %g1
    stwa    %o2, [%o5 + %g1] 0x14
    set     GLM_SAVE_CDBLEN, %g1
    stwa    %o3, [%o5 + %g1] 0x14
    set     GLM_SAVE_LEN, %g1
    stwa    %o4, [%o5 + %g1] 0x14

    ! Load BAR1 (MMIO) and BAR2 (SCRIPTS RAM) from SRAM
    brz     %o1, 1f
    nop
    set     GLM_BAR1_1_OFF, %g1
    lduwa   [%o5 + %g1] 0x14, %o2           ! bar1_32 (ch 1)
    set     GLM_BAR2_1_OFF, %g1
    ba      2f
    lduwa   [%o5 + %g1] 0x14, %o3           ! bar2_32 (ch 1)
1:
    set     GLM_BAR1_0_OFF, %g1
    lduwa   [%o5 + %g1] 0x14, %o2           ! bar1_32 (ch 0)
    set     GLM_BAR2_0_OFF, %g1
    lduwa   [%o5 + %g1] 0x14, %o3           ! bar2_32 (ch 0)
2:
    brz     %o2, glm_fail
    nop
    brz     %o3, glm_fail
    nop
    set     GLM_SAVE_BAR1, %g1
    stwa    %o2, [%o5 + %g1] 0x14
    set     GLM_SAVE_BAR2, %g1
    stwa    %o3, [%o5 + %g1] 0x14

    ! Clear status & msg bytes in low RAM
    setx    GLM_DMA_STAT, %g1, %o1
    stba    %g0, [%o1 + %g0] 0x14
    setx    GLM_DMA_MSG, %g1, %o1
    stba    %g0, [%o1 + %g0] 0x14

    ! Build 7 SCRIPTS instructions (56 B) in BAR2 on-chip RAM (PA 0x1FF00000000 | bar2)
    setx    0x1FF00000000, %g1, %o1
    or      %o1, %o3, %o1                   ! %o1 = BAR2 PA

    ! [0] SELECT tid, 0 -> 0x40000000 | (tid << 16), 0
    set     GLM_SAVE_TID, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    sllx    %o2, 16, %o2
    set     0x40000000, %g1
    call    glm_put_le32_pa
    or      %o2, %g1, %o2
    add     %o1, 4, %o1
    call    glm_put_le32_pa
    clr     %o2
    add     %o1, 4, %o1

    ! [1] MOVE cdb_len, GLM_DMA_BASE, WHEN CMD (0x02000000 | cdb_len)
    set     GLM_SAVE_CDBLEN, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    set     0x02000000, %g1
    call    glm_put_le32_pa
    or      %o2, %g1, %o2
    add     %o1, 4, %o1
    set     GLM_DMA_BASE, %o2
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1

    ! [2] MOVE data_len, GLM_DMA_DATA, WHEN DATA_IN (or JUMP +0 if data_len==0)
    set     GLM_SAVE_LEN, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    brz     %o2, 3f
    nop
    set     0x01000000, %g1
    call    glm_put_le32_pa
    or      %o2, %g1, %o2
    add     %o1, 4, %o1
    set     GLM_DMA_DATA, %o2
    call    glm_put_le32_pa
    nop
    ba      4f
    add     %o1, 4, %o1
3:
    set     0x80880000, %o2                 ! JUMP REL(0) -> nop to [3]
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1
    call    glm_put_le32_pa
    clr     %o2
    add     %o1, 4, %o1
4:
    ! [3] MOVE 1, GLM_DMA_STAT, WHEN STATUS (0x03000001)
    set     0x03000001, %o2
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1
    set     GLM_DMA_STAT, %o2
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1

    ! [4] MOVE 1, GLM_DMA_MSG, WHEN MSG_IN (0x07000001)
    set     0x07000001, %o2
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1
    set     GLM_DMA_MSG, %o2
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1

    ! [5] WAIT DISCONNECT (0x48000000, 0)
    set     0x48000000, %o2
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1
    call    glm_put_le32_pa
    clr     %o2
    add     %o1, 4, %o1

    ! [6] INT 0x000000AA (0x98080000, 0xAA)
    set     0x98080000, %o2
    call    glm_put_le32_pa
    nop
    add     %o1, 4, %o1
    call    glm_put_le32_pa
    mov     0xAA, %o2

    ! Prepare 53C875 registers: soft-reset, set initiator ID 7, clear DMODE.MAN
    set     GLM_SAVE_BAR1, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    setx    0x1FF00000000, %g1, %o1
    or      %o1, %o2, %o1                   ! %o1 = BAR1 PA
    mov     0x14, %g1                       ! N8XX_ISTAT
    mov     0x40, %o3                       ! SRST
    stba    %o3, [%o1 + %g1] 0x15
    stba    %g0, [%o1 + %g1] 0x15
    mov     0x04, %g1                       ! N8XX_SCID
    mov     0x07, %o3                       ! Initiator ID 7
    stba    %o3, [%o1 + %g1] 0x15
    mov     0x38, %g1                       ! N8XX_DMODE
    stba    %g0, [%o1 + %g1] 0x15

    ! Write DSP = BAR2_32 byte-by-byte LE (writing +0x2F fires SCRIPTS!)
    set     GLM_SAVE_BAR2, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    add     %o1, 0x2C, %o1                  ! %o1 = BAR1 + N8XX_DSP
    call    glm_put_le32_pa
    nop

    ! Read DSTAT (+0x0C) and verify SIR (bit 2 = 0x04)
    set     GLM_SAVE_BAR1, %g1
    lduwa   [%o5 + %g1] 0x14, %o2
    setx    0x1FF00000000, %g1, %o1
    or      %o1, %o2, %o1                   ! %o1 = BAR1 PA
    mov     0x0C, %g1
    lduba   [%o1 + %g1] 0x15, %o3           ! DSTAT
    andcc   %o3, 0x04, %g0                  ! SIR?
    be      %xcc, glm_fail
    nop
    ! Check DSPS (+0x30) == 0x000000AA
    add     %o1, 0x30, %o1
    call    glm_get_le32_pa
    nop
    cmp     %o2, 0xAA
    bne     %xcc, glm_fail
    nop
    ! Check SCSI STATUS == 0x00 (GOOD)
    setx    GLM_DMA_STAT, %g1, %o1
    lduba   [%o1 + %g0] 0x14, %o3
    brnz    %o3, glm_fail
    nop

    setx    BLK_SRAM_PA, %g1, %o5
    set     GLM_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    mov     1, %o1

glm_fail:
    setx    BLK_SRAM_PA, %g1, %o5
    set     GLM_SAVE_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    clr     %o1

! ofw_glm_inquiry(%o1 = ch, %o2 = tid) -> %o1 = 1 ok (36 B at GLM_DMA_DATA), 0 fail
ofw_glm_inquiry:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_SAVE_O7_B, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    setx    GLM_DMA_BASE, %g1, %o5
    mov     0x12, %o3                       ! [SPC-3] INQUIRY
    stba    %o3, [%o5 + %g0] 0x14
    mov     1, %g1
    stba    %g0, [%o5 + %g1] 0x14
    mov     2, %g1
    stba    %g0, [%o5 + %g1] 0x14
    mov     3, %g1
    stba    %g0, [%o5 + %g1] 0x14
    mov     4, %g1
    mov     36, %o3
    stba    %o3, [%o5 + %g1] 0x14
    mov     5, %g1
    stba    %g0, [%o5 + %g1] 0x14
    mov     6, %o3                          ! cdb_len = 6
    call    ofw_glm_exec_cdb
    mov     36, %o4                         ! data_len = 36
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_SAVE_O7_B, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! ofw_glm_read10(%o1 = ch, %o2 = tid, %o3 = lba, %o4 = blk_sz)
! Reads 1 block of blk_sz (512 or 2048) to GLM_DMA_DATA (0x00010200).
! Returns %o1 = 1 ok, 0 fail.
ofw_glm_read10:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_SAVE_O7_B, %g1
    stxa    %o7, [%o5 + %g1] 0x14
    mov     BLK_TMP0, %g1
    stxa    %o3, [%o5 + %g1] 0x14           ! save LBA
    mov     BLK_TMP1, %g1
    stxa    %o4, [%o5 + %g1] 0x14           ! save blk_sz
    setx    GLM_DMA_BASE, %g1, %o3
    mov     0x28, %g1                       ! [SBC-2] READ(10)
    stba    %g1, [%o3 + %g0] 0x14
    mov     1, %g1
    stba    %g0, [%o3 + %g1] 0x14
    mov     BLK_TMP0, %g1
    ldxa    [%o5 + %g1] 0x14, %o5           ! %o5 = lba
    srlx    %o5, 24, %g1
    mov     2, %o4
    stba    %g1, [%o3 + %o4] 0x14
    srlx    %o5, 16, %g1
    mov     3, %o4
    stba    %g1, [%o3 + %o4] 0x14
    srlx    %o5, 8, %g1
    mov     4, %o4
    stba    %g1, [%o3 + %o4] 0x14
    mov     5, %o4
    stba    %o5, [%o3 + %o4] 0x14
    mov     6, %o4
    stba    %g0, [%o3 + %o4] 0x14
    mov     7, %o4
    stba    %g0, [%o3 + %o4] 0x14
    mov     8, %o4
    mov     1, %g1
    stba    %g1, [%o3 + %o4] 0x14
    mov     9, %o4
    stba    %g0, [%o3 + %o4] 0x14
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_TMP1, %g1
    ldxa    [%o5 + %g1] 0x14, %o4           ! restore blk_sz
    brnz    %o4, 3f
    nop
    mov     512, %o4
3:
    mov     10, %o3                         ! cdb_len = 10
    call    ofw_glm_exec_cdb
    nop
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_SAVE_O7_B, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    nop

! blk_psycho_glm_read(%o1 = unit [0=glm0:0, 2=glm1:6], %o2 = lba, %o3 = dst_pa)
! Reads BLK_MULTI_CNT blocks via clean-room SYM53C875 SCRIPTS and copies into dst_pa.
! Uses dedicated GLM_RD_* SRAM slots (0xFEB8..0xFEDF) so BLK_SAVE_O7_B / BLK_TMP0 stay
! intact for caller ofw_blk_read_bytes.
    .equ GLM_RD_DST,        0xFEB8
    .equ GLM_RD_LBA,        0xFEC0
    .equ GLM_RD_BLKSZ,      0xFEC8
    .equ GLM_RD_CH,         0xFED0
    .equ GLM_RD_TID,        0xFED8
    .equ GLM_RD_O7,         0xFEE0

blk_psycho_glm_read:
    setx    BLK_SRAM_PA, %g1, %o5
    set     GLM_RD_O7, %g1
    stxa    %o7, [%o5 + %g1] 0x14           ! preserve caller return address
    set     GLM_RD_DST, %g1
    stxa    %o3, [%o5 + %g1] 0x14
    set     GLM_RD_LBA, %g1
    stxa    %o2, [%o5 + %g1] 0x14           ! save current LBA
    cmp     %o1, 2
    be      %xcc, 1f
    nop
    mov     512, %o4                        ! blk_sz = 512 (disk)
    ba,a    2f
1:
    mov     2048, %o4                       ! blk_sz = 2048 (cdrom)
2:
    ! Use explicit SRAM boot SCSI (ch, tid) when boot_mode == 3; else legacy (0,0)/(1,6)
    mov     0x624, %g1
    lduwa   [%o5 + %g1] 0x14, %g1
    cmp     %g1, 3
    bne     %xcc, 21f
    nop
    set     GLM_BOOT_CH_OFF, %g1
    lduwa   [%o5 + %g1] 0x14, %o1
    set     GLM_BOOT_TID_OFF, %g1
    ba      22f
    lduwa   [%o5 + %g1] 0x14, %o2
21:
    cmp     %o4, 2048
    be      %xcc, 211f
    mov     0, %o1
    ba      22f
    mov     0, %o2
211:
    mov     1, %o1
    mov     6, %o2
22:
    set     GLM_RD_BLKSZ, %g1
    stxa    %o4, [%o5 + %g1] 0x14           ! save blk_sz
    set     GLM_RD_CH, %g1
    stxa    %o1, [%o5 + %g1] 0x14           ! save ch
    set     GLM_RD_TID, %g1
    stxa    %o2, [%o5 + %g1] 0x14           ! save tid
blk_psycho_glm_loop:
    setx    BLK_SRAM_PA, %g1, %o5
    mov     BLK_MULTI_CNT, %g1
    ldxa    [%o5 + %g1] 0x14, %o4           ! remaining blocks
    brz     %o4, 4f
    nop
    ! Write READ(10) CDB cleanly using saved LBA
    setx    GLM_DMA_BASE, %g1, %o3
    mov     0x28, %g1
    stba    %g1, [%o3 + %g0] 0x14
    mov     1, %g1
    stba    %g0, [%o3 + %g1] 0x14
    set     GLM_RD_LBA, %g1
    ldxa    [%o5 + %g1] 0x14, %o4           ! %o4 = lba
    srlx    %o4, 24, %g1
    mov     2, %o1
    stba    %g1, [%o3 + %o1] 0x14
    srlx    %o4, 16, %g1
    mov     3, %o1
    stba    %g1, [%o3 + %o1] 0x14
    srlx    %o4, 8, %g1
    mov     4, %o1
    stba    %g1, [%o3 + %o1] 0x14
    mov     5, %o1
    stba    %o4, [%o3 + %o1] 0x14
    mov     6, %o1
    stba    %g0, [%o3 + %o1] 0x14
    mov     7, %o1
    stba    %g0, [%o3 + %o1] 0x14
    mov     8, %o1
    mov     1, %g1
    stba    %g1, [%o3 + %o1] 0x14
    mov     9, %o1
    stba    %g0, [%o3 + %o1] 0x14
    set     GLM_RD_CH, %g1
    ldxa    [%o5 + %g1] 0x14, %o1           ! ch
    set     GLM_RD_TID, %g1
    ldxa    [%o5 + %g1] 0x14, %o2           ! tid
    set     GLM_RD_BLKSZ, %g1
    ldxa    [%o5 + %g1] 0x14, %o4           ! %o4 = blk_sz
    mov     10, %o3                         ! cdb_len = 10
    call    ofw_glm_exec_cdb
    nop
    brz     %o1, blk_rd_fail
    nop
    ! Copy blk_sz bytes from GLM_DMA_DATA -> saved GLM_RD_DST
    setx    BLK_SRAM_PA, %g1, %o5
    set     GLM_RD_DST, %g1
    ldxa    [%o5 + %g1] 0x14, %o3           ! dst_pa
    set     GLM_RD_BLKSZ, %g1
    ldxa    [%o5 + %g1] 0x14, %o4           ! blk_sz
    setx    GLM_DMA_DATA, %g1, %o2          ! src_pa
3:
    brz     %o4, 5f
    nop
    lduba   [%o2 + %g0] 0x14, %g1
    stba    %g1, [%o3 + %g0] 0x14
    add     %o2, 1, %o2
    add     %o3, 1, %o3
    ba      3b
    sub     %o4, 1, %o4
5:
    set     GLM_RD_DST, %g1
    stxa    %o3, [%o5 + %g1] 0x14           ! advance dst_pa
    set     GLM_RD_LBA, %g1
    ldxa    [%o5 + %g1] 0x14, %o2
    add     %o2, 1, %o2
    stxa    %o2, [%o5 + %g1] 0x14           ! lba++
    mov     BLK_MULTI_CNT, %g1
    ldxa    [%o5 + %g1] 0x14, %o4
    sub     %o4, 1, %o4
    ba      blk_psycho_glm_loop
    stxa    %o4, [%o5 + %g1] 0x14
4:
    setx    BLK_SRAM_PA, %g1, %o5
    set     GLM_RD_O7, %g1
    ldxa    [%o5 + %g1] 0x14, %o7
    retl
    mov     1, %o1
