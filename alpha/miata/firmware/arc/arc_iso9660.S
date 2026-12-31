; arc_iso9660.S: Clean-Room ISO-9660 Filesystem Reader (CD-ROM)
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

        .align  3
arc_fs_buf_va:  .quad (ARC_KSEG0_BASE | ARC_FS_BUF_PA)
arc_fs_buf_pa:  .quad ARC_FS_BUF_PA

; arc_iso_open(path, fd_entry) -> ESUCCESS or ENOENT
arc_iso_open:
        LDA     $30, -64($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        STQ     $11, 24($30)
        STQ     $12, 32($30)
        STQ     $13, 40($30)
        STQ     $14, 48($30)
        STQ     $15, 56($30)

        BIS     $16, $31, $9            ; $9 = path
        BIS     $17, $31, $10           ; $10 = fd_entry

        ; Find last ')' in path to locate start of '\...'
        BIS     $9, $31, $11
1:      LDBU    $12, 0($9)
        BEQ     $12, 2f
        CMPEQ   $12, 0x29, $13          ; ')'
        BEQ     $13, 3f
        ADDQ    $9, 1, $11
3:      ADDQ    $9, 1, $9
        BR      $31, 1b
2:      BIS     $11, $31, $9            ; $9 = path after ')'
        LDBU    $14, 0($9)
        BNE     $14, iso_not_raw
        ; Raw CD-ROM device open (scsi(0)cdrom(4)fdisk(0))
        LDA     $12, 0($31)             ; start LBA = 0
        LDA     $13, 0x2800($31)
        SLL     $13, 16, $13            ; 640 MB
        BR      $31, iso_found_target
iso_not_raw:

        ; Read PVD at LBA 16 (scsi_id=4, count=1, buf_pa=ARC_FS_BUF_PA, sec=2048)
        LDA     $16, 4($31)
        LDA     $17, 16($31)
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 2048($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f

        ; Root Directory Record at PVD + 156 (0x9C): LBA at +2, Size at +10
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDA     $11, 0x9C($11)
        LDWU    $12, 2($11)
        LDWU    $15, 4($11)
        SLL     $15, 16, $15
        BIS     $12, $15, $12           ; $12 = dir_lba
        LDWU    $13, 10($11)
        LDWU    $15, 12($11)
        SLL     $15, 16, $15
        BIS     $13, $15, $13           ; $13 = dir_size

        ; Walk path components separated by '\' or '/'
iso_walk_comp:
        LDBU    $14, 0($9)
        CMPEQ   $14, 0x5C, $15          ; '\'
        BNE     $15, 1f
        CMPEQ   $14, 0x2F, $15          ; '/'
        BEQ     $15, 2f
1:      ADDQ    $9, 1, $9
        BR      $31, iso_walk_comp
2:      BEQ     $14, iso_found_target   ; end of path

        ; Multi-sector directory scan: $12 = cur_lba, $13 = dir_size remaining
        ; Save $13 (remaining bytes) in $22, $23 = sector_end
        BIS     $13, $31, $22
iso_next_dir_sec:
        BLE     $22, iso_not_found
        LDA     $16, 4($31)
        BIS     $12, $31, $17
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 2048($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f

        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDA     $23, 2048($11)          ; sector end
iso_dir_loop:
        CMPULT  $11, $23, $14
        BEQ     $14, iso_adv_dir_sec
        LDBU    $14, 0($11)             ; record length
        BEQ     $14, iso_adv_dir_sec    ; 0 = padding to end of sector
        LDBU    $15, 32($11)            ; name_len
        ; Compare name at 33($11) (length $15) with component at $9
        BIS     $9, $31, $16            ; path ptr
        LDA     $17, 33($11)            ; entry name ptr
        BIS     $15, $31, $18           ; entry name len
iso_cmp_loop:
        BEQ     $18, iso_cmp_end_entry
        LDBU    $19, 0($17)
        CMPEQ   $19, 0x3B, $20          ; ';' version suffix -> end of entry name
        BNE     $20, iso_cmp_end_entry
        LDBU    $20, 0($16)
        BEQ     $20, iso_cmp_next
        CMPEQ   $20, 0x5C, $21
        BNE     $21, iso_cmp_next
        CMPEQ   $20, 0x2F, $21
        BNE     $21, iso_cmp_next
        ; Uppercase both if 'a'..'z'
        CMPULT  $19, 0x61, $21
        BNE     $21, 1f
        CMPULE  $19, 0x7A, $21
        BEQ     $21, 1f
        SUBQ    $19, 0x20, $19
1:      CMPULT  $20, 0x61, $21
        BNE     $21, 2f
        CMPULE  $20, 0x7A, $21
        BEQ     $21, 2f
        SUBQ    $20, 0x20, $20
2:      CMPEQ   $19, $20, $21
        BEQ     $21, iso_cmp_next
        ADDQ    $16, 1, $16
        ADDQ    $17, 1, $17
        SUBQ    $18, 1, $18
        BR      $31, iso_cmp_loop

iso_cmp_end_entry:
        LDBU    $20, 0($16)
        BEQ     $20, iso_cmp_match
        CMPEQ   $20, 0x5C, $21
        BNE     $21, iso_cmp_match
        CMPEQ   $20, 0x2F, $21
        BNE     $21, iso_cmp_match

iso_cmp_next:
        ADDQ    $11, $14, $11
        BR      $31, iso_dir_loop

iso_adv_dir_sec:
        ADDQ    $12, 1, $12
        LDA     $14, 2048($31)
        SUBQ    $22, $14, $22
        BR      $31, iso_next_dir_sec

iso_cmp_match:
        BIS     $16, $31, $9            ; advance path ptr
        LDWU    $12, 2($11)
        LDWU    $15, 4($11)
        SLL     $15, 16, $15
        BIS     $12, $15, $12           ; extent LBA
        LDWU    $13, 10($11)
        LDWU    $15, 12($11)
        SLL     $15, 16, $15
        BIS     $13, $15, $13           ; extent size
        BR      $31, iso_walk_comp

iso_found_target:
        LDA     $14, 3($31)
        STQ     $14, FD_IN_USE($10)     ; 3 = ISO9660
        LDA     $14, 4($31)
        STQ     $14, FD_SCSI_ID($10)
        STQ     $12, FD_START_LBA($10)
        STQ     $13, FD_FILE_SIZE($10)
        STQ     $31, FD_FILE_POS($10)
        LDA     $0, ESUCCESS($31)
        BR      $31, 9f

iso_not_found:
        LDA     $0, ENOENT($31)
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

; arc_iso_read(fd, buf, count, pcount)
arc_iso_read:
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
        BIS     $14, $31, $11           ; clamp count to remaining
1:      BIS     $11, $31, $14           ; $14 = total_to_read
        BIS     $31, $31, $15           ; $15 = bytes_done

2:      BEQ     $14, 3f
        LDQ     $17, FD_START_LBA($9)
        SRL     $13, 11, $18            ; sector offset = pos / 2048
        ADDQ    $17, $18, $17
        LDA     $16, 4($31)
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 2048($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f

        LDA     $16, 0x7FF($31)
        AND     $13, $16, $16           ; offset within 2048B sector
        LDA     $17, 2048($31)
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
