; arc_fat16.S: Clean-Room MBR + FAT16 Filesystem Reader (SCSI Disk)
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

; Cached FAT16 geometry at ARC_FS_BUF_VA + 0x3F00
.equ FAT_GEO_PART_LBA,  0x3F00
.equ FAT_GEO_FAT_LBA,   0x3F08
.equ FAT_GEO_ROOT_LBA,  0x3F10
.equ FAT_GEO_DATA_LBA,  0x3F18
.equ FAT_GEO_SPC,       0x3F20
.equ FAT_GEO_ROOT_ENT,  0x3F28

; arc_fat_open(path, fd_entry) -> ESUCCESS or ENOENT
arc_fat_open:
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

        ; Find last ')' in path
        BIS     $9, $31, $11
1:      LDBU    $12, 0($9)
        BEQ     $12, 2f
        CMPEQ   $12, 0x29, $13
        BEQ     $13, 3f
        ADDQ    $9, 1, $11
3:      ADDQ    $9, 1, $9
        BR      $31, 1b
2:      BIS     $11, $31, $9
        LDBU    $14, 0($9)
        BNE     $14, fat_not_raw
        ; Raw SCSI disk / partition open:
        ;   partition(0) -> whole disk (LBA 0)
        ;   partition(1..4) -> MBR partition entry 0..3 start LBA & byte size
        ;   (OSLOADER.EXE opens scsi(0)disk(0)rdisk(0)partition(1) raw to mount FAT16.)
        LDA     $14, 2($31)
        STQ     $14, FD_IN_USE($10)     ; 2 = raw SCSI disk
        STQ     $31, FD_SCSI_ID($10)
        STQ     $31, FD_START_LBA($10)
        LDA     $14, 0x2000($31)
        SLL     $14, 16, $14            ; default 512 MB
        STQ     $14, FD_FILE_SIZE($10)
        STQ     $31, FD_FILE_POS($10)
        LDBU    $14, -2($9)             ; digit right before ')'
        SUBQ    $14, 0x31, $14          ; '1'..'4' -> 0..3
        CMPULT  $14, 4, $15
        BEQ     $15, fat_raw_done
        ; Read MBR at LBA 0 and extract partition ($14) start LBA and sector count
        BIS     $14, $31, $12           ; save part_idx (0..3)
        BIS     $31, $31, $16
        BIS     $31, $31, $17
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        SLL     $12, 4, $12             ; part_idx * 16
        ADDQ    $11, $12, $11
        LDA     $13, 0x1C6($11)         ; Start LBA (unaligned 32-bit LE)
        LDWU    $14, 0($13)
        LDWU    $15, 2($13)
        SLL     $15, 16, $15
        BIS     $14, $15, $14
        STQ     $14, FD_START_LBA($10)
        LDA     $13, 0x1CA($11)         ; Sector count (unaligned 32-bit LE)
        LDWU    $14, 0($13)
        LDWU    $15, 2($13)
        SLL     $15, 16, $15
        BIS     $14, $15, $14
        SLL     $14, 9, $14             ; bytes = sectors * 512
        STQ     $14, FD_FILE_SIZE($10)
fat_raw_done:
        LDA     $0, ESUCCESS($31)
        BR      $31, 9f
fat_not_raw:

        ; Read MBR at LBA 0 (scsi_id=0, sec_size=512)
        BIS     $31, $31, $16
        BIS     $31, $31, $17
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f

        ; Partition 1 start LBA at MBR + 0x1BE + 8 = 0x1C6 (unaligned 32-bit LE)
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDA     $12, 0x1C6($11)
        LDWU    $13, 0($12)
        LDWU    $12, 2($12)
        SLL     $12, 16, $12
        BIS     $12, $13, $12           ; $12 = part_lba
        LDA     $13, 0x3F00($11)
        STQ     $12, 0($13)             ; FAT_GEO_PART_LBA

        ; Read BPB at part_lba
        BIS     $31, $31, $16
        BIS     $12, $31, $17
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f

        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDBU    $14, 13($11)            ; sec_per_clus
        LDWU    $15, 14($11)            ; rsvd_sec
        LDBU    $16, 16($11)            ; num_fats
        LDBU    $17, 17($11)
        LDBU    $22, 18($11)
        SLL     $22, 8, $22
        BIS     $17, $22, $17           ; root_ent_cnt (unaligned 16-bit LE)
        LDWU    $18, 22($11)            ; fat_sz_16
        ADDQ    $12, $15, $19           ; fat_lba
        MULQ    $16, $18, $20
        ADDQ    $19, $20, $20           ; root_lba
        MULQ    $17, 32, $21
        LDA     $22, 511($31)
        ADDQ    $21, $22, $21
        SRL     $21, 9, $21
        ADDQ    $20, $21, $21           ; data_lba

        LDA     $13, 0x3F00($11)
        STQ     $19, 0x08($13)          ; FAT_GEO_FAT_LBA
        STQ     $20, 0x10($13)          ; FAT_GEO_ROOT_LBA
        STQ     $21, 0x18($13)          ; FAT_GEO_DATA_LBA
        STQ     $14, 0x20($13)          ; FAT_GEO_SPC
        STQ     $17, 0x28($13)          ; FAT_GEO_ROOT_ENT

        ; Start at Root Directory ($20 = root_lba, cluster=0)
        BIS     $31, $31, $12           ; current cluster (0 = root)

fat_walk_comp:
        LDBU    $14, 0($9)
        CMPEQ   $14, 0x5C, $15          ; '\'
        BNE     $15, 1f
        CMPEQ   $14, 0x2F, $15          ; '/'
        BEQ     $15, 2f
1:      ADDQ    $9, 1, $9
        BR      $31, fat_walk_comp
2:      BEQ     $14, fat_found_target

        ; Format component at $9 into 11-byte 8.3 uppercase name on stack
        ; Bounds-checked (<= 8 name chars, <= 3 ext chars) to prevent stack overflow.
        LDA     $30, -16($30)
        LDA     $14, 0x20($31)          ; ' '
        LDA     $15, 11($31)
        BIS     $30, $31, $16
5:      STB     $14, 0($16)
        ADDQ    $16, 1, $16
        SUBQ    $15, 1, $15
        BNE     $15, 5b

        BIS     $30, $31, $16           ; 8-char name ptr
        LDA     $17, 0($31)             ; idx
        LDA     $22, 8($31)             ; max length (8 for name, 3 for ext)
6:      LDBU    $18, 0($9)
        BEQ     $18, 7f
        CMPEQ   $18, 0x5C, $19
        BNE     $19, 7f
        CMPEQ   $18, 0x2F, $19
        BNE     $19, 7f
        CMPEQ   $18, 0x2E, $19          ; '.'
        BEQ     $19, 8f
        ADDQ    $9, 1, $9
        LDA     $16, 8($30)             ; switch to 3-char ext
        LDA     $17, 0($31)
        LDA     $22, 3($31)
        BR      $31, 6b
8:      CMPULT  $17, $22, $19           ; ignore excess chars beyond 8.3 limit
        BEQ     $19, 101f
        CMPULT  $18, 0x61, $19
        BNE     $19, 10f
        CMPULE  $18, 0x7A, $19
        BEQ     $19, 10f
        SUBQ    $18, 0x20, $18
10:     ADDQ    $16, $17, $19
        STB     $18, 0($19)
        ADDQ    $17, 1, $17
101:    ADDQ    $9, 1, $9
        BR      $31, 6b

7:      ; Scan all sectors of current directory (root dir or cluster chain)
        ; Save $9 (remaining path) and $10 (fd_entry) across multi-sector scan;
        ; use $21 = cur_clus (0 = root), $22 = sec_in_dir/clus, $23 = max_secs
        BIS     $12, $31, $21
        BIS     $31, $31, $22           ; sector index = 0
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDA     $13, 0x3F00($11)
        BNE     $21, fat_dir_sub_init
        LDQ     $23, 0x28($13)          ; root_ent_cnt
        MULQ    $23, 32, $23
        LDA     $14, 511($31)
        ADDQ    $23, $14, $23
        SRL     $23, 9, $23             ; root_dir_sectors
        BR      $31, fat_dir_sec_loop
fat_dir_sub_init:
        LDQ     $23, 0x20($13)          ; spc (sectors per cluster)

fat_dir_sec_loop:
        CMPULT  $22, $23, $14
        BNE     $14, fat_dir_read_sec
        BEQ     $21, fat_not_found_pop  ; end of fixed FAT16 root directory
        ; Follow FAT16 cluster chain for subdirectory
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDA     $13, 0x3F00($11)
        SRL     $21, 8, $17             ; FAT sector = clus / 256
        LDQ     $14, 0x08($13)          ; fat_lba
        ADDQ    $17, $14, $17
        BIS     $31, $31, $16
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, fat_not_found_pop
        AND     $21, 0xFF, $17
        SLL     $17, 1, $17
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        ADDQ    $11, $17, $11
        LDWU    $21, 0($11)             ; next cluster
        LDA     $14, 2($31)
        CMPULT  $21, $14, $15
        BNE     $15, fat_not_found_pop
        LI      $14, 0xFFF8
        CMPULT  $21, $14, $15
        BEQ     $15, fat_not_found_pop  ; EOC
        BIS     $31, $31, $22           ; sec_in_clus = 0

fat_dir_read_sec:
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDA     $13, 0x3F00($11)
        BNE     $21, 30f
        LDQ     $17, 0x10($13)          ; root_lba
        ADDQ    $17, $22, $17
        BR      $31, 40f
30:     SUBQ    $21, 2, $14
        LDQ     $15, 0x20($13)          ; spc
        MULQ    $14, $15, $14
        LDQ     $17, 0x18($13)          ; data_lba
        ADDQ    $17, $14, $17
        ADDQ    $17, $22, $17
40:     BIS     $31, $31, $16
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, fat_not_found_pop

        ; Scan 16 directory entries in 512B sector
        BSR     $27, 99f
99:     LDQ     $11, (arc_fs_buf_va - 99b)($27)
        LDA     $14, 16($31)
fat_dir_loop:
        LDBU    $15, 0($11)
        BEQ     $15, fat_not_found_pop
        CMPEQ   $15, 0xE5, $16
        BNE     $16, fat_dir_next
        ; Compare 11 bytes
        LDA     $16, 0($31)
11:     ADDQ    $11, $16, $17
        LDBU    $17, 0($17)
        ADDQ    $30, $16, $18
        LDBU    $18, 0($18)
        CMPEQ   $17, $18, $19
        BEQ     $19, fat_dir_next
        ADDQ    $16, 1, $16
        CMPLT   $16, 11, $19
        BNE     $19, 11b

        ; Match!
        LDWU    $12, 26($11)            ; DIR_FstClusLO
        LDL     $13, 28($11)
        ZAPNOT  $13, 0x0F, $13          ; DIR_FileSize
        LDA     $30, 16($30)
        BR      $31, fat_walk_comp

fat_dir_next:
        ADDQ    $11, 32, $11
        SUBQ    $14, 1, $14
        BNE     $14, fat_dir_loop
        ADDQ    $22, 1, $22             ; advance to next directory sector
        BR      $31, fat_dir_sec_loop

fat_not_found_pop:
        LDA     $30, 16($30)
        LDA     $0, ENOENT($31)
        BR      $31, 9f

fat_found_target:
        LDA     $14, 4($31)
        STQ     $14, FD_IN_USE($10)     ; 4 = FAT16
        STQ     $31, FD_SCSI_ID($10)
        STQ     $12, FD_START_LBA($10)
        STQ     $13, FD_FILE_SIZE($10)
        STQ     $31, FD_FILE_POS($10)
        LDA     $0, ESUCCESS($31)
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

; arc_fat_read(fd, buf, count, pcount)
arc_fat_read:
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
        ADDQ    $9, $10, $9
        BIS     $17, $31, $10           ; buf
        ZAPNOT  $18, 0x0F, $11          ; count
        BIS     $19, $31, $12           ; pcount

        BIS     $31, $31, $15           ; bytes_done = 0 (must precede EOF branch)
        LDQ     $13, FD_FILE_POS($9)
        LDQ     $14, FD_FILE_SIZE($9)
        SUBQ    $14, $13, $14
        BLE     $14, 4f
        CMPULT  $11, $14, $15
        BNE     $15, 1f
        BIS     $14, $31, $11
1:      BIS     $11, $31, $14           ; remaining to read
        BIS     $31, $31, $15           ; bytes_done = 0

        ; Walk cluster chain from FD_START_LBA to cluster containing $13
        LDQ     $21, FD_START_LBA($9)
        BSR     $27, 99f
99:     LDQ     $22, (arc_fs_buf_va - 99b)($27)
        LDA     $22, 0x3F00($22)
        LDQ     $23, 0x20($22)          ; spc
        SLL     $23, 9, $24             ; bytes_per_clus
        DIVQ_POS:
        ; Simple cluster advance: clus_idx = pos / bytes_per_clus
        BIS     $13, $31, $25
2:      CMPULT  $25, $24, $27
        BNE     $27, 3f
        SUBQ    $25, $24, $25
        ; Next cluster from FAT16
        SRL     $21, 8, $17             ; FAT sector = clus / 256
        LDQ     $18, 0x08($22)          ; fat_lba
        ADDQ    $17, $18, $17
        BIS     $31, $31, $16
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        AND     $21, 0xFF, $17
        SLL     $17, 1, $17
        BSR     $27, 99f
99:     LDQ     $18, (arc_fs_buf_va - 99b)($27)
        ADDQ    $18, $17, $18
        LDWU    $21, 0($18)
        BR      $31, 2b

3:      ; Read sector at data_lba + (clus-2)*spc + (off_in_clus / 512)
        BEQ     $14, 4f
        SUBQ    $21, 2, $17
        MULQ    $17, $23, $17
        LDQ     $18, 0x18($22)          ; data_lba
        ADDQ    $17, $18, $17
        SRL     $25, 9, $18
        ADDQ    $17, $18, $17
        BIS     $31, $31, $16
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        BNE     $0, 9f

        LDA     $16, 0x1FF($31)
        AND     $13, $16, $16
        LDA     $17, 512($31)
        SUBQ    $17, $16, $17
        CMPULT  $14, $17, $18
        BEQ     $18, 5f
        BIS     $14, $31, $17
5:      BSR     $27, 99f
99:     LDQ     $18, (arc_fs_buf_va - 99b)($27)
        ADDQ    $18, $16, $18
        BIS     $17, $31, $19
6:      LDBU    $20, 0($18)
        STB     $20, 0($10)
        ADDQ    $18, 1, $18
        ADDQ    $10, 1, $10
        SUBQ    $19, 1, $19
        BNE     $19, 6b

        ADDQ    $13, $17, $13
        ADDQ    $15, $17, $15
        SUBQ    $14, $17, $14
        ADDQ    $25, $17, $25
        CMPULT  $25, $24, $27
        BNE     $27, 3b
        ; Advance to next cluster
        BIS     $31, $31, $25
        SRL     $21, 8, $17
        LDQ     $18, 0x08($22)
        ADDQ    $17, $18, $17
        BIS     $31, $31, $16
        LDA     $18, 1($31)
        BSR     $27, 99f
99:     LDQ     $19, (arc_fs_buf_pa - 99b)($27)
        LDA     $20, 512($31)
        BSR     $26, arc_isp_read_sectors
        AND     $21, 0xFF, $17
        SLL     $17, 1, $17
        BSR     $27, 99f
99:     LDQ     $18, (arc_fs_buf_va - 99b)($27)
        ADDQ    $18, $17, $18
        LDWU    $21, 0($18)
        BR      $31, 3b

4:      STQ     $13, FD_FILE_POS($9)
        BEQ     $12, 8f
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
