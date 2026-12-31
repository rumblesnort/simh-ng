; arc_block.S: ISP1020 Polled SCSI Block I/O, MBR Partitions & ARC File Table
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

; arc_isp_read_sectors(scsi_id, lba, count, buf_pa, sec_size) -> 0=OK, else EIO
;   Uses ISP1020 at PCI I/O 0x8400 (0xFFFFFC89_0000_8400) and Pyxis Window 1
;   (0x40000000 | pa) with Request IOCB at 0x048000.
arc_isp_read_sectors:
        LDA     $30, -48($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        STQ     $11, 24($30)
        STQ     $12, 32($30)

        ; Build IOCB at KSEG0 0xFFFFFFFF80048000 (64 bytes, zeroed)
        BSR     $27, 99f
99:     LDQ     $9, (arc_dma_buf_va - 99b)($27)
        LDA     $10, 8($31)
1:      STQ     $31, 0($9)
        ADDQ    $9, 8, $9
        SUBQ    $10, 1, $10
        BNE     $10, 1b

        BSR     $27, 99f
99:     LDQ     $9, (arc_dma_buf_va - 99b)($27)
        ; IOCB Command Type 0x01 (COMMAND), Entry Count 1
        LDA     $10, 0x0101($31)
        STW     $10, 0x00($9)
        LDA     $10, 0x1234($31)
        STL     $10, 0x04($9)
        ; Target ID ($16) at +0x09 (byte), LUN=0 at +0x08
        STB     $16, 0x09($9)
        ; CDB len = 10 at +0x0A, Control flags = 0x0020 (DATA_IN) at +0x0C
        LDA     $10, 10($31)
        STW     $10, 0x0A($9)
        LDA     $10, 0x20($31)
        STW     $10, 0x0C($9)
        ; Data segment count = 1 at +0x12
        LDA     $10, 1($31)
        STW     $10, 0x12($9)
        ; CDB[0] = 0x28 (READ(10)) at +0x14
        LDA     $10, 0x28($31)
        STB     $10, 0x14($9)
        ; CDB[2..5] = big-endian LBA ($17)
        SRL     $17, 24, $10
        STB     $10, 0x16($9)
        SRL     $17, 16, $10
        STB     $10, 0x17($9)
        SRL     $17, 8, $10
        STB     $10, 0x18($9)
        STB     $17, 0x19($9)
        ; CDB[7..8] = big-endian block count ($18)
        SRL     $18, 8, $10
        STB     $10, 0x1B($9)
        STB     $18, 0x1C($9)
        ; Data segment 0 at +0x20: PCI addr (0x40000000 | buf_pa), +0x24: byte len
        LDA     $10, 0x4000($31)
        SLL     $10, 16, $10
        BIS     $19, $10, $11
        STL     $11, 0x20($9)
        MULQ    $18, $20, $11           ; count * sec_size
        STL     $11, 0x24($9)
        MB

        ; Issue MBOX_CMD_EXEC_IOCB (0x0012) to ISP1020 (0xFFFFFC89_0000_8400)
        LDA     $8, -4($31)
        SLL     $8, 40, $8
        LDA     $9, 0x89($31)
        SLL     $9, 32, $9
        BIS     $8, $9, $8
        LDA     $9, (0x8400 - 0x10000)($31)
        ZAPNOT  $9, 0x03, $9
        ADDQ    $8, $9, $8              ; ISP1020 I/O base

        ; MBOX0 = 0x0012 (EXEC_IOCB), MBOX2 = high 16 bits, MBOX3 = low 16 bits
        LDA     $10, 0x0012($31)
        STW     $10, 0x70($8)
        LDA     $10, 0x4004($31)        ; MBOX2 = high 16 bits of 0x40048000
        STW     $10, 0x74($8)
        LDA     $10, (0x8000 - 0x10000)($31) ; MBOX3 = low 16 bits of 0x40048000
        STW     $10, 0x76($8)
        LDA     $11, 0x5000($31)        ; HCCR_CMD_SET_HOST_INT
        STW     $11, 0xC0($8)           ; HCCR
        MB

        ; Poll MBOX0 for completion (0x4000 = success)
        LDA     $11, 30000($31)
2:      LDWU    $10, 0x70($8)
        SRL     $10, 12, $12
        CMPEQ   $12, 4, $12             ; 0x4xxx = MBOX completion
        BNE     $12, 3f
        SUBQ    $11, 1, $11
        BNE     $11, 2b
        LDA     $0, EIO($31)
        BR      $31, 4f
3:      ; Clear RISC interrupt
        LDA     $11, 0x6000($31)        ; HCCR_CMD_CLR_RISC_INT
        STW     $11, 0xC0($8)
        MB
        LDA     $0, ESUCCESS($31)
4:      LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDQ     $10, 16($30)
        LDQ     $11, 24($30)
        LDQ     $12, 32($30)
        LDA     $30, 48($30)
        RET     $31, ($26), 1

        .align  3
arc_dma_buf_va: .quad (ARC_KSEG0_BASE | ARC_DMA_BUF_PA)
arc_fd_va:      .quad (ARC_KSEG0_BASE | ARC_FD_PA)

; -----------------------------------------------------------------------------
; ARC Open / Close / Read / Write / Seek / GetFileInformation / GetDirectoryEntry
; -----------------------------------------------------------------------------
; arc_open(CHAR *path, ULONG mode, PULONG fd_out)
arc_open:
        LDA     $30, -64($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        STQ     $11, 24($30)
        STQ     $12, 32($30)
        STQ     $13, 40($30)
        STQ     $14, 48($30)

        ; Find end of ARC device prefix (last ')') so file paths such as
        ; \WINNT\SYSTEM32\kernel32.dll, video.sys, or cdfs.sys are never matched
        ; as ARC device tokens.
        BIS     $16, $31, $12
        BIS     $16, $31, $14           ; $14 = dev_end (one past last ')')
00:     LDBU    $13, 0($12)
        BEQ     $13, 01f
        CMPEQ   $13, 0x29, $11          ; ')'
        BEQ     $11, 02f
        ADDQ    $12, 1, $14
02:     ADDQ    $12, 1, $12
        BR      $31, 00b
01:
        ; Check ARC device tokens ONLY within [$16, $14) at start or after ')':
        ;   "key(" -> fd 0 (stdin)
        ;   "video(" / "monitor(" -> fd 1 (stdout)
        BIS     $16, $31, $12
0:      CMPULT  $12, $14, $11
        BEQ     $11, 10f
        ; Match "key(" (case-insensitive)
        LDBU    $13, 0($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4B, $11          ; 'K'
        BEQ     $11, 11f
        LDBU    $13, 1($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x45, $11          ; 'E'
        BEQ     $11, 11f
        LDBU    $13, 2($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x59, $11          ; 'Y'
        BEQ     $11, 11f
        LDBU    $13, 3($12)
        CMPEQ   $13, 0x28, $11          ; '('
        BEQ     $11, 11f
        STL     $31, 0($18)             ; *fd_out = 0 (stdin)
        LDA     $0, ESUCCESS($31)
        BR      $31, 9f
11:     ; Match "video(" (case-insensitive)
        LDBU    $13, 0($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x56, $11          ; 'V'
        BEQ     $11, 12f
        LDBU    $13, 1($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x49, $11          ; 'I'
        BEQ     $11, 12f
        LDBU    $13, 2($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x44, $11          ; 'D'
        BEQ     $11, 12f
        LDBU    $13, 3($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x45, $11          ; 'E'
        BEQ     $11, 12f
        LDBU    $13, 4($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4F, $11          ; 'O'
        BEQ     $11, 12f
        LDBU    $13, 5($12)
        CMPEQ   $13, 0x28, $11          ; '('
        BEQ     $11, 12f
        LDA     $11, 1($31)
        STL     $11, 0($18)             ; *fd_out = 1 (stdout)
        LDA     $0, ESUCCESS($31)
        BR      $31, 9f
12:     ; Match "monitor(" (case-insensitive)
        LDBU    $13, 0($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4D, $11          ; 'M'
        BEQ     $11, 13f
        LDBU    $13, 1($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4F, $11          ; 'O'
        BEQ     $11, 13f
        LDBU    $13, 2($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4E, $11          ; 'N'
        BEQ     $11, 13f
        LDBU    $13, 3($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x49, $11          ; 'I'
        BEQ     $11, 13f
        LDBU    $13, 4($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x54, $11          ; 'T'
        BEQ     $11, 13f
        LDBU    $13, 5($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4F, $11          ; 'O'
        BEQ     $11, 13f
        LDBU    $13, 6($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x52, $11          ; 'R'
        BEQ     $11, 13f
        LDBU    $13, 7($12)
        CMPEQ   $13, 0x28, $11          ; '('
        BEQ     $11, 13f
        LDA     $11, 1($31)
        STL     $11, 0($18)             ; *fd_out = 1 (stdout)
        LDA     $0, ESUCCESS($31)
        BR      $31, 9f
13:     ; Advance past next ')' to start of next ARC device token
        LDBU    $13, 0($12)
        ADDQ    $12, 1, $12
        CMPEQ   $13, 0x29, $11          ; ')'
        BEQ     $11, 14f
        BR      $31, 0b
14:     CMPULT  $12, $14, $11
        BNE     $11, 13b

10:     ; Allocate fd >= 2
        BSR     $27, 99f
99:     LDQ     $9, (arc_fd_va - 99b)($27)
        LDA     $10, 2($31)
1:      MULQ    $10, FD_ENTRY_SIZE, $11
        ADDQ    $9, $11, $11
        LDQ     $12, FD_IN_USE($11)
        BEQ     $12, 2f
        ADDQ    $10, 1, $10
        CMPLT   $10, 16, $12
        BNE     $12, 1b
        LDA     $0, EMFILE($31)
        BR      $31, 9f

2:      ; $10 = fd, $11 = fd_entry ptr, $14 = dev_end
        ; Check if ARC device prefix [$16, $14) contains token "cdrom(" -> ISO-9660 SCSI ID 4
        ; else -> MBR + FAT16 on SCSI ID 0
        BIS     $16, $31, $12
3:      CMPULT  $12, $14, $13
        BEQ     $13, 4f                 ; default: disk
        LDBU    $13, 0($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x43, $13          ; 'C'
        BEQ     $13, 5f
        LDBU    $13, 1($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x44, $13          ; 'D'
        BEQ     $13, 5f
        LDBU    $13, 2($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x52, $13          ; 'R'
        BEQ     $13, 5f
        LDBU    $13, 3($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4F, $13          ; 'O'
        BEQ     $13, 5f
        LDBU    $13, 4($12)
        AND     $13, 0xDF, $13
        CMPEQ   $13, 0x4D, $13          ; 'M'
        BEQ     $13, 5f
        LDBU    $13, 5($12)
        CMPEQ   $13, 0x28, $13          ; '('
        BNE     $13, 6f
5:      ; Advance to next ARC token after ')'
        LDBU    $13, 0($12)
        ADDQ    $12, 1, $12
        CMPEQ   $13, 0x29, $13          ; ')'
        BNE     $13, 3b
        CMPULT  $12, $14, $13
        BNE     $13, 5b
        BR      $31, 4f

6:      ; ISO-9660 on SCSI ID 4
        STL     $10, 0($18)             ; *fd_out = fd
        BIS     $16, $31, $16           ; path
        BIS     $11, $31, $17           ; fd_entry
        BSR     $26, arc_iso_open
        BR      $31, 9f

4:      ; FAT16 on SCSI ID 0 (partition 1)
        STL     $10, 0($18)             ; *fd_out = fd
        BIS     $16, $31, $16           ; path
        BIS     $11, $31, $17           ; fd_entry
        BSR     $26, arc_fat_open

9:      LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDQ     $10, 16($30)
        LDQ     $11, 24($30)
        LDQ     $12, 32($30)
        LDQ     $13, 40($30)
        LDQ     $14, 48($30)
        LDA     $30, 64($30)
        RET     $31, ($26), 1

arc_close:
        ZAPNOT  $16, 0x0F, $16
        CMPULT  $16, 2, $8
        BNE     $8, 1f
        CMPULT  $16, 16, $8
        BEQ     $8, 2f
        BSR     $27, 99f
99:     LDQ     $1, (arc_fd_va - 99b)($27)
        MULQ    $16, FD_ENTRY_SIZE, $2
        ADDQ    $1, $2, $1
        STQ     $31, FD_IN_USE($1)
1:      LDA     $0, ESUCCESS($31)
        RET     $31, ($26), 1
2:      LDA     $0, EBADF($31)
        RET     $31, ($26), 1

; arc_read(fd, buf, count, pcount)
arc_read:
        ZAPNOT  $16, 0x0F, $16
        CMPEQ   $16, 0, $8
        BNE     $8, arc_console_read
        CMPULT  $16, 2, $8
        BNE     $8, 1f
        CMPULT  $16, 16, $8
        BEQ     $8, 1f
        BSR     $27, 99f
99:     LDQ     $1, (arc_fd_va - 99b)($27)
        MULQ    $16, FD_ENTRY_SIZE, $2
        ADDQ    $1, $2, $1
        LDQ     $2, FD_IN_USE($1)
        BEQ     $2, 1f
        CMPEQ   $2, 2, $3              ; 2 = raw SCSI disk
        BNE     $3, arc_raw_disk_read
        CMPEQ   $2, 3, $3              ; 3 = ISO9660
        BNE     $3, arc_iso_read
        CMPEQ   $2, 4, $3              ; 4 = FAT16
        BNE     $3, arc_fat_read
1:      LDA     $0, EBADF($31)
        RET     $31, ($26), 1

; arc_write(fd, buf, count, pcount)
arc_write:
        CMPEQ   $16, 1, $8
        BNE     $8, arc_console_write
        LDA     $0, EBADF($31)
        RET     $31, ($26), 1

; arc_seek(fd, PLARGE_INTEGER offset, seek_mode)
arc_seek:
        ZAPNOT  $16, 0x0F, $16
        CMPULT  $16, 2, $8
        BNE     $8, 1f
        CMPULT  $16, 16, $8
        BEQ     $8, 1f
        BSR     $27, 99f
99:     LDQ     $1, (arc_fd_va - 99b)($27)
        MULQ    $16, FD_ENTRY_SIZE, $2
        ADDQ    $1, $2, $1
        LDL     $2, 0($17)              ; *offset low 32
        ZAPNOT  $2, 0x0F, $2
        LDL     $4, 4($17)              ; *offset high 32
        SLL     $4, 32, $4
        BIS     $2, $4, $2
        CMPEQ   $18, 1, $3              ; SeekRelative?
        BEQ     $3, 3f
        LDQ     $3, FD_FILE_POS($1)
        ADDQ    $3, $2, $2
        BR      $31, 2f
3:      CMPEQ   $18, 2, $3              ; SeekEnd?
        BEQ     $3, 2f
        LDQ     $3, FD_FILE_SIZE($1)
        ADDQ    $3, $2, $2
2:      STQ     $2, FD_FILE_POS($1)
        LDA     $0, ESUCCESS($31)
        RET     $31, ($26), 1
1:      LDA     $0, EBADF($31)
        RET     $31, ($26), 1

arc_get_file_info:
        ZAPNOT  $16, 0x0F, $16
        CMPULT  $16, 2, $8
        BNE     $8, 1f
        CMPULT  $16, 16, $8
        BEQ     $8, 2f
        BSR     $27, 99f
99:     LDQ     $1, (arc_fd_va - 99b)($27)
        MULQ    $16, FD_ENTRY_SIZE, $2
        ADDQ    $1, $2, $1
        LDQ     $2, FD_IN_USE($1)
        BEQ     $2, 2f
        STQ     $31, 0x00($17)          ; StartingAddress = 0
        LDQ     $2, FD_FILE_SIZE($1)
        STQ     $2, 0x08($17)           ; EndingAddress = file_size
        LDQ     $2, FD_FILE_POS($1)
        STQ     $2, 0x10($17)           ; CurrentPosition = file_pos
        STL     $31, 0x18($17)          ; Type = DiskPeripheral
        STL     $31, 0x1C($17)          ; FileNameLength = 0
        STL     $31, 0x20($17)          ; Attributes = 0
1:      LDA     $0, ESUCCESS($31)
        RET     $31, ($26), 1
2:      LDA     $0, EBADF($31)
        RET     $31, ($26), 1

arc_get_dir_entry:
        LDA     $0, ENOENT($31)
        RET     $31, ($26), 1

; arc_raw_disk_read(fd, buf, count, pcount) - 512B sectors from SCSI ID 0
arc_raw_disk_read:
        LDA     $30, -64($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        STQ     $11, 24($30)
        STQ     $12, 32($30)
        STQ     $13, 40($30)
        STQ     $14, 48($30)
        STQ     $15, 56($30)

        BSR     $27, 99f
99:     LDQ     $9, (arc_fd_va - 99b)($27)
        MULQ    $16, FD_ENTRY_SIZE, $10
        ADDQ    $9, $10, $9             ; $9 = fd_entry
        BIS     $17, $31, $10           ; $10 = buf
        ZAPNOT  $18, 0x0F, $11          ; $11 = count
        BIS     $19, $31, $12           ; $12 = pcount
        BIS     $31, $31, $15           ; $15 = bytes_done

        LDQ     $13, FD_FILE_POS($9)
        LDQ     $14, FD_FILE_SIZE($9)
        SUBQ    $14, $13, $14           ; remaining
        BLE     $14, 4f
        CMPULT  $11, $14, $15
        BNE     $15, 1f
        BIS     $14, $31, $11
1:      BIS     $11, $31, $14           ; $14 = total_to_read
        BIS     $31, $31, $15           ; $15 = bytes_done

2:      BEQ     $14, 3f
        LDQ     $17, FD_START_LBA($9)
        SRL     $13, 9, $18             ; sector offset = pos / 512
        ADDQ    $17, $18, $17
        BIS     $31, $31, $16           ; scsi_id = 0
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f

        LDA     $16, 0x1FF($31)
        AND     $13, $16, $16           ; offset within 512B sector
        LDA     $17, 512($31)
        SUBQ    $17, $16, $17           ; avail in sector
        CMPULT  $14, $17, $18
        BEQ     $18, 5f
        BIS     $14, $31, $17
5:      BSR     $27, 99f
99:     LDQ     $18, (arc_fs_buf_va - 99b)($27)
        ADDQ    $18, $16, $18
        BIS     $17, $31, $19           ; chunk
6:      LDBU    $20, 0($18)
        STB     $20, 0($10)
        ADDQ    $18, 1, $18
        ADDQ    $10, 1, $10
        SUBQ    $19, 1, $19
        BNE     $19, 6b

        ADDQ    $13, $17, $13
        ADDQ    $15, $17, $15
        SUBQ    $14, $17, $14
        BR      $31, 2b

3:      STQ     $13, FD_FILE_POS($9)
4:      BEQ     $12, 8f
        STL     $15, 0($12)
8:      LDA     $0, ESUCCESS($31)
9:      LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDQ     $10, 16($30)
        LDQ     $11, 24($30)
        LDQ     $12, 32($30)
        LDQ     $13, 40($30)
        LDQ     $14, 48($30)
        LDQ     $15, 56($30)
        LDA     $30, 64($30)
        RET     $31, ($26), 1
