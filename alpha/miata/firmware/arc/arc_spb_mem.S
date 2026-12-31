; arc_spb_mem.S: ARC v1.2 SPB, 43-Entry FirmwareVector, 32-Entry VendorVector, Memory, Time & Env
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

arc_spb_init:
        LDA     $30, -16($30)
        STQ     $26, 0($30)

        ; Zero SPB + FirmwareVector + VendorVector + RestartBlock (0x80001000..0x800015FF)
        BSR     $27, 99f
99:     LDQ     $8, (arc_spb_va - 99b)($27)
        LDA     $9, 192($31)
1:      STQ     $31, 0($8)
        ADDQ    $8, 8, $8
        SUBQ    $9, 1, $9
        BNE     $9, 1b

        ; Zero initial KPCR page (0xFFFFFFFF80004000..0x80004FFF) & set Minor/MajorVersion=1
        BSR     $27, 99f
99:     LDQ     $8, (arc_spb_va - 99b)($27)
        LDA     $8, 0x3000($8)          ; 0xFFFFFFFF80004000
        LDA     $9, 512($31)
1:      STQ     $31, 0($8)
        ADDQ    $8, 8, $8
        SUBQ    $9, 1, $9
        BNE     $9, 1b
        BSR     $27, 99f
99:     LDQ     $8, (arc_spb_va - 99b)($27)
        LDA     $8, 0x3000($8)
        LDA     $9, 1($31)
        STW     $9, 0($8)               ; KPCR MinorVersion = 1
        STW     $9, 2($8)               ; KPCR MajorVersion = 1

        ; Populate SPB at 0xFFFFFFFF80001000
        BSR     $27, 99f
99:     LDQ     $8, (arc_spb_va - 99b)($27)
        BSR     $27, 99f
99:     LDQ     $9, (arc_spb_sig_val - 99b)($27)
        STL     $9, SPB_OFF_SIG($8)     ; "ARCS"
        LDA     $9, 0x40($31)
        STL     $9, SPB_OFF_LEN($8)
        LDA     $9, 1($31)
        STW     $9, SPB_OFF_VER($8)
        LDA     $9, 3($31)
        STW     $9, SPB_OFF_REV($8)
        LDA     $9, 0x400($8)           ; RestartBlock = 0x80001400
        STL     $9, SPB_OFF_RESTART($8)
        LDA     $9, 172($31)            ; 43 * 4
        STL     $9, SPB_OFF_FWVECLEN($8)
        BSR     $27, 99f
99:     LDQ     $9, (arc_vec_va - 99b)($27)
        STL     $9, SPB_OFF_FWVEC($8)
        LDA     $10, 128($31)           ; 32 * 4
        STL     $10, SPB_OFF_PVECLEN($8)
        LDA     $10, 0x200($9)          ; VendorVector = 0x80001300
        STL     $10, SPB_OFF_PVEC($8)

        ; Populate RestartBlock at 0xFFFFFFFF80001400
        LDA     $10, 0x400($8)
        BSR     $27, 99f
99:     LDQ     $11, (arc_rstb_sig_val - 99b)($27)
        STL     $11, 0x00($10)          ; "RSTB"
        LDA     $11, 0x100($31)
        STL     $11, 0x04($10)          ; Length
        LDA     $11, 1($31)
        STW     $11, 0x08($10)          ; Version
        LDA     $11, 3($31)
        STW     $11, 0x0A($10)          ; Revision
        STL     $11, 0x1C($10)          ; BootStatus = 1
        LDA     $11, 0xD8($31)
        STL     $11, 0x24($10)          ; SaveAreaLength

        ; Copy 43-entry FirmwareVector table to 0xFFFFFFFF80001100
        BSR     $10, 2f
2:      LDA     $10, (arc_fwvec_table - 2b)($10)
        LDA     $11, 43($31)
3:      LDL     $12, 0($10)
        STL     $12, 0($9)
        ADDQ    $10, 4, $10
        ADDQ    $9, 4, $9
        SUBQ    $11, 1, $11
        BNE     $11, 3b

        ; Copy 32-entry VendorVector table to 0xFFFFFFFF80001300
        BSR     $27, 99f
99:     LDQ     $9, (arc_vec_va - 99b)($27)
        LDA     $9, 0x200($9)
        BSR     $10, 7f
7:      LDA     $10, (arc_vendor_table - 7b)($10)
        LDA     $11, 32($31)
8:      LDL     $12, 0($10)
        STL     $12, 0($9)
        ADDQ    $10, 4, $10
        ADDQ    $9, 4, $9
        SUBQ    $11, 1, $11
        BNE     $11, 8b

        ; Mirror 64-byte SPB to Alpha 8KB page candidates
        BSR     $27, 99f
99:     LDQ     $8, (arc_spb_va - 99b)($27)
        LDA     $16, 0x1000($8)         ; 0xFFFFFFFF80002000
        BSR     $26, arc_copy_spb
        LDAH    $16, 0x08($8)
        LDA     $16, -0x1000($16)       ; 0xFFFFFFFF80080000
        BSR     $26, arc_copy_spb
        LDAH    $16, 0x70($8)
        LDA     $16, -0x3000($16)       ; 0xFFFFFFFF806FE000
        BSR     $26, arc_copy_spb
        LDAH    $16, 0x70($8)
        LDA     $16, -0x2000($16)       ; 0xFFFFFFFF806FF000
        BSR     $26, arc_copy_spb

        ; Initialize MEMORY_DESCRIPTOR table at 0xFFFFFFFF80055000
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDQ     $9, VARS_MEMSIZE($8)    ; memsize in bytes
        SRL     $9, 13, $9              ; total 8KB Alpha pages
        BSR     $27, 99f
99:     LDQ     $10, (arc_memdesc_va - 99b)($27)

        ; Entry 0: ExceptionBlock (0, 1)
        STL     $31, MD_TYPE($10)
        STL     $31, MD_BASE_PAGE($10)
        LDA     $11, 1($31)
        STL     $11, MD_PAGE_COUNT($10)
        ADDQ    $10, MD_SIZE, $10

        ; Entry 1: SystemParameterBlock (1, 1)
        LDA     $11, MEM_SPB($31)
        STL     $11, MD_TYPE($10)
        LDA     $11, 1($31)
        STL     $11, MD_BASE_PAGE($10)
        STL     $11, MD_PAGE_COUNT($10)
        ADDQ    $10, MD_SIZE, $10

        ; Entry 2: FirmwarePermanent (2, 0x2D -> 0x04000..0x5DFFF)
        LDA     $11, MEM_FW_PERM($31)
        STL     $11, MD_TYPE($10)
        LDA     $11, 2($31)
        STL     $11, MD_BASE_PAGE($10)
        LDA     $11, 0x2D($31)
        STL     $11, MD_PAGE_COUNT($10)
        ADDQ    $10, MD_SIZE, $10

        ; Entry 3: FirmwareTemporary (0x2F, 0x01 -> 0x5E000..0x5FFFF)
        LDA     $11, MEM_FW_TEMP($31)
        STL     $11, MD_TYPE($10)
        LDA     $11, 0x2F($31)
        STL     $11, MD_BASE_PAGE($10)
        LDA     $11, 0x01($31)
        STL     $11, MD_PAGE_COUNT($10)
        ADDQ    $10, MD_SIZE, $10

        ; Entry 4: FreeMemory (0x30, total_pages - 0x30)
        LDA     $11, MEM_FREE($31)
        STL     $11, MD_TYPE($10)
        LDA     $11, 0x30($31)
        STL     $11, MD_BASE_PAGE($10)
        SUBQ    $9, 0x30, $11
        STL     $11, MD_PAGE_COUNT($10)
        LDA     $11, 5($31)
        STQ     $11, VARS_MEMDESC_CNT($8)

        ; Initialize default environment variables at 0xFFFFFFFF80056000
        BSR     $27, 99f
99:     LDQ     $9, (arc_env_va - 99b)($27)
        BSR     $10, 4f
4:      LDA     $10, (arc_default_env - 4b)($10)
        LDA     $11, (arc_default_env_end - arc_default_env)($31)
        STQ     $11, VARS_ENV_END($8)
5:      BEQ     $11, 6f
        LDBU    $12, 0($10)
        STB     $12, 0($9)
        ADDQ    $10, 1, $10
        ADDQ    $9, 1, $9
        SUBQ    $11, 1, $11
        BR      $31, 5b
6:      STB     $31, 0($9)

        ; Build NULL-terminated 32-bit envp array at ARC_VARS_PA + 0x300
        BSR     $27, 99f
99:     LDQ     $9, (arc_env_va - 99b)($27)
        LDA     $10, 0x300($8)
        LDA     $11, 0x3F($31)
envp_loop:
        LDBU    $12, 0($9)
        BEQ     $12, envp_done
        STL     $9, 0($10)
        ADDQ    $10, 4, $10
1:      LDBU    $12, 0($9)
        ADDQ    $9, 1, $9
        BNE     $12, 1b
        SUBQ    $11, 1, $11
        BNE     $11, envp_loop
envp_done:
        STL     $31, 0($10)

        LDQ     $26, 0($30)
        LDA     $30, 16($30)
        RET     $31, ($26), 1

        .align  3
arc_spb_va:      .quad ARC_SPB_VA
arc_vec_va:      .quad ARC_VEC_VA
arc_vars_va:     .quad (ARC_KSEG0_BASE | ARC_VARS_PA)
arc_memdesc_va:  .quad (ARC_KSEG0_BASE | ARC_MEMDESC_PA)
arc_env_va:      .quad (ARC_KSEG0_BASE | ARC_ENV_PA)
arc_spb_sig_val: .quad SPB_SIGNATURE
arc_rstb_sig_val:.quad 0x42545352
arc_pool_ptr:    .quad 0xFFFFFFFF80500000

arc_fwvec_table:
        .long   (arc_load | 0x80000000)                 ; 0: Load
        .long   (arc_invoke | 0x80000000)               ; 1: Invoke
        .long   (arc_execute | 0x80000000)              ; 2: Execute
        .long   (arc_halt | 0x80000000)                 ; 3: Halt
        .long   (arc_halt | 0x80000000)                 ; 4: PowerDown
        .long   (arc_halt | 0x80000000)                 ; 5: Restart
        .long   (arc_halt | 0x80000000)                 ; 6: Reboot
        .long   (arc_enter_interactive | 0x80000000)    ; 7: EnterInteractiveMode
        .long   (arc_stub_einval | 0x80000000)          ; 8: Reserved
        .long   (arc_get_peer | 0x80000000)             ; 9: GetPeer
        .long   (arc_get_child | 0x80000000)            ; 10: GetChild
        .long   (arc_get_parent | 0x80000000)           ; 11: GetParent
        .long   (arc_get_cfg_data | 0x80000000)         ; 12: GetConfigurationData
        .long   (arc_stub_einval | 0x80000000)          ; 13: AddChild
        .long   (arc_stub_einval | 0x80000000)          ; 14: DeleteComponent
        .long   (arc_get_component | 0x80000000)        ; 15: GetComponent
        .long   (arc_stub_einval | 0x80000000)          ; 16: SaveConfiguration
        .long   (arc_get_sys_id | 0x80000000)           ; 17: GetSystemId
        .long   (arc_get_mem_desc | 0x80000000)         ; 18: GetMemoryDescriptor
        .long   (arc_stub_einval | 0x80000000)          ; 19: Reserved
        .long   (arc_get_time | 0x80000000)             ; 20: GetTime
        .long   (arc_get_rel_time | 0x80000000)         ; 21: GetRelativeTime
        .long   (arc_get_dir_entry | 0x80000000)        ; 22: GetDirectoryEntry
        .long   (arc_open | 0x80000000)                 ; 23: Open
        .long   (arc_close | 0x80000000)                ; 24: Close
        .long   (arc_read | 0x80000000)                 ; 25: Read
        .long   (arc_get_read_status | 0x80000000)      ; 26: GetReadStatus
        .long   (arc_write | 0x80000000)                ; 27: Write
        .long   (arc_seek | 0x80000000)                 ; 28: Seek
        .long   (arc_stub_esuccess | 0x80000000)        ; 29: Mount
        .long   (arc_get_env | 0x80000000)              ; 30: GetEnvironmentVariable
        .long   (arc_set_env | 0x80000000)              ; 31: SetEnvironmentVariable
        .long   (arc_get_file_info | 0x80000000)        ; 32: GetFileInformation
        .long   (arc_stub_esuccess | 0x80000000)        ; 33: SetFileInformation
        .long   (arc_stub_esuccess | 0x80000000)        ; 34: FlushAllCaches
        .long   (arc_stub_einval | 0x80000000)          ; 35: TestUnicodeCharacter
        .long   (arc_get_display_status | 0x80000000)   ; 36: GetDisplayStatus
        .long   (arc_stub_einval | 0x80000000)          ; 37: Reserved
        .long   (arc_stub_einval | 0x80000000)          ; 38: Reserved
        .long   (arc_stub_einval | 0x80000000)          ; 39: Reserved
        .long   (arc_stub_einval | 0x80000000)          ; 40: Reserved
        .long   (arc_stub_einval | 0x80000000)          ; 41: Reserved
        .long   (arc_stub_einval | 0x80000000)          ; 42: Reserved

arc_vendor_table:
        .long   (arc_vendor_alloc_pool | 0x80000000)    ; 0: AllocatePool
        .long   (arc_vendor_stall | 0x80000000)         ; 1: StallExecution
        .long   (arc_puts | 0x80000000)                 ; 2: Print
        .long   (arc_vendor_ext_sysinfo | 0x80000000)   ; 3: ReturnExtendedSystemInfo
        .long   (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000)
        .long   (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000)
        .long   (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000)
        .long   (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000)
        .long   (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000)
        .long   (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000)
        .long   (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000), (arc_stub_esuccess | 0x80000000)

arc_vendor_alloc_pool:
        BSR     $27, 99f
99:     LDQ     $0, (arc_pool_ptr - 99b)($27)
        ZAPNOT  $16, 0x0F, $1
        ADDQ    $1, 15, $1
        BIC     $1, 15, $1
        ADDQ    $0, $1, $2
        LDA     $3, (arc_pool_ptr - 99b)($27)
        STQ     $2, 0($3)
        RET     $31, ($26), 1

arc_vendor_stall:
        BIS     $31, $31, $0
        RET     $31, ($26), 1

arc_vendor_ext_sysinfo:
        LDA     $1, 21164($31)
        STL     $1, 0x00($16)
        LDA     $1, 2($31)
        STL     $1, 0x04($16)
        LDA     $1, 0x2000($31)
        STL     $1, 0x08($16)
        BSR     $27, 99f
99:     LDQ     $2, (arc_vars_va - 99b)($27)
        LDQ     $3, VARS_MEMSIZE($2)
        SRL     $3, 13, $3
        STL     $3, 0x0C($16)
        LDA     $1, 127($31)
        STL     $1, 0x10($16)
        LDQ     $3, VARS_CYCLE_PS($2)
        STL     $3, 0x14($16)
        STL     $31, 0x18($16)
        STL     $31, 0x1C($16)
        STL     $31, 0x20($16)
        STL     $31, 0x24($16)
        STL     $31, 0x28($16)
        STL     $31, 0x2C($16)
        STL     $31, 0x30($16)
        STL     $31, 0x34($16)
        STL     $31, 0x38($16)
        STL     $31, 0x3C($16)
        STL     $31, 0x40($16)
        STL     $31, 0x44($16)
        LDA     $0, ESUCCESS($31)
        RET     $31, ($26), 1

arc_copy_spb:
        BSR     $27, 99f
99:     LDQ     $1, (arc_spb_va - 99b)($27)
        LDA     $2, 8($31)
1:      LDQ     $3, 0($1)
        STQ     $3, 0($16)
        ADDQ    $1, 8, $1
        ADDQ    $16, 8, $16
        SUBQ    $2, 1, $2
        BNE     $2, 1b
        RET     $31, ($26), 1

arc_stub_einval:
        LDA     $0, EINVAL($31)
        RET     $31, ($26), 1

arc_stub_esuccess:
        LDA     $0, ESUCCESS($31)
        RET     $31, ($26), 1

arc_get_sys_id:
        BSR     $27, 99f
99:     LDA     $0, (arc_sys_id_buf - 99b)($27)
        RET     $31, ($26), 1

arc_get_display_status:
        BSR     $27, 99f
99:     LDA     $0, (arc_disp_stat_buf - 99b)($27)
        RET     $31, ($26), 1

arc_sys_id_buf:
        .ascii  "DIGITAL "
        .ascii  "MIATA   "
arc_disp_stat_buf:
        .word   0, 0, 80, 25
        .byte   7, 0, 0, 0, 0, 0, 0, 0
        .align  2

arc_halt:
        CALL_PAL NT_HALT
        BR      $31, arc_halt

arc_enter_interactive:
        BR      $31, arc_menu_main

; arc_get_mem_desc(PMEMORY_DESCRIPTOR prev)
arc_get_mem_desc:
        BSR     $27, 99f
99:     LDQ     $8, (arc_memdesc_va - 99b)($27)
        BSR     $27, 99f
99:     LDQ     $1, (arc_vars_va - 99b)($27)
        LDQ     $1, VARS_MEMDESC_CNT($1)
        BEQ     $16, 1f
        ADDQ    $16, MD_SIZE, $0
        MULQ    $1, MD_SIZE, $2
        ADDQ    $8, $2, $2
        CMPULT  $0, $2, $3
        BNE     $3, 2f
        BIS     $31, $31, $0
        RET     $31, ($26), 1
1:      BIS     $8, $31, $0
2:      RET     $31, ($26), 1

; arc_mem_mark_loaded(base_pa, size_bytes)
arc_mem_mark_loaded:
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        BSR     $27, 99f
99:     LDQ     $11, (arc_memdesc_va - 99b)($27)
        LDA     $11, (4 * MD_SIZE)($11)
        LDL     $12, MD_BASE_PAGE($11)
        LDL     $13, MD_PAGE_COUNT($11)
        ADDQ    $12, $13, $14
        SRL     $16, 13, $15
        LDA     $1, 0x1FFF($31)
        ADDQ    $17, $1, $1
        SRL     $1, 13, $1
        ADDQ    $15, $1, $2
        LDA     $3, 4($31)

        CMPULT  $12, $15, $4
        BEQ     $4, 1f
        LDA     $4, MEM_FREE($31)
        STL     $4, MD_TYPE($11)
        STL     $12, MD_BASE_PAGE($11)
        SUBQ    $15, $12, $4
        STL     $4, MD_PAGE_COUNT($11)
        ADDQ    $11, MD_SIZE, $11
        ADDQ    $3, 1, $3

1:      LDA     $4, MEM_LOADED($31)
        STL     $4, MD_TYPE($11)
        STL     $15, MD_BASE_PAGE($11)
        STL     $1, MD_PAGE_COUNT($11)
        ADDQ    $11, MD_SIZE, $11
        ADDQ    $3, 1, $3

        CMPULT  $2, $14, $4
        BEQ     $4, 2f
        LDA     $4, MEM_FREE($31)
        STL     $4, MD_TYPE($11)
        STL     $2, MD_BASE_PAGE($11)
        SUBQ    $14, $2, $4
        STL     $4, MD_PAGE_COUNT($11)
        ADDQ    $3, 1, $3

2:      STQ     $3, VARS_MEMDESC_CNT($8)
        RET     $31, ($26), 1

; arc_rtc_read(idx -> $0, decodes BCD if Reg B bit 2 == 0)
arc_rtc_read:
        LDA     $8, -4($31)
        SLL     $8, 40, $8
        LDA     $1, 0x89($31)
        SLL     $1, 32, $1
        BIS     $8, $1, $8
        LDA     $8, 0x70($8)
        LDA     $1, 0x0B($31)
        STB     $1, 0($8)
        MB
        LDBU    $1, 1($8)
        STB     $16, 0($8)
        MB
        LDBU    $0, 1($8)
        AND     $1, 0x04, $1
        BNE     $1, 1f
        SRL     $0, 4, $1
        MULQ    $1, 10, $1
        AND     $0, 0x0F, $0
        ADDQ    $1, $0, $0
1:      RET     $31, ($26), 1

; arc_get_time() -> PTIME_FIELDS at 0xFFFFFFFF80054100
arc_get_time:
        LDA     $30, -32($30)
        STQ     $26, 0($30)
        STQ     $9,  8($30)
        STQ     $10, 16($30)
        BSR     $27, 99f
99:     LDQ     $9, (arc_vars_va - 99b)($27)
        LDA     $9, 0x100($9)

        LDA     $16, 0x09($31)
        BSR     $26, arc_rtc_read
        BIS     $0, $31, $10
        LDA     $16, 0x32($31)
        BSR     $26, arc_rtc_read
        MULQ    $0, 100, $0
        ADDQ    $0, $10, $0
        STW     $0, TF_YEAR($9)

        LDA     $16, 0x08($31)
        BSR     $26, arc_rtc_read
        STW     $0, TF_MONTH($9)

        LDA     $16, 0x07($31)
        BSR     $26, arc_rtc_read
        STW     $0, TF_DAY($9)

        LDA     $16, 0x04($31)
        BSR     $26, arc_rtc_read
        STW     $0, TF_HOUR($9)

        LDA     $16, 0x02($31)
        BSR     $26, arc_rtc_read
        STW     $0, TF_MINUTE($9)

        LDA     $16, 0x00($31)
        BSR     $26, arc_rtc_read
        STW     $0, TF_SECOND($9)

        STW     $31, TF_MILLISECOND($9)
        LDA     $16, 0x06($31)
        BSR     $26, arc_rtc_read
        STW     $0, TF_WEEKDAY($9)

        BIS     $9, $31, $0
        LDQ     $26, 0($30)
        LDQ     $9,  8($30)
        LDQ     $10, 16($30)
        LDA     $30, 32($30)
        RET     $31, ($26), 1

arc_get_rel_time:
        LDA     $30, -32($30)
        STQ     $26, 0($30)
        STQ     $9, 8($30)
        STQ     $10, 16($30)
        LDA     $16, 4($31)             ; RTC hour
        BSR     $26, arc_rtc_read
        MULQ    $0, 60, $9              ; hour * 60
        LDA     $16, 2($31)             ; RTC minute
        BSR     $26, arc_rtc_read
        ADDQ    $9, $0, $9              ; hour*60 + min
        MULQ    $9, 60, $9              ; (hour*60 + min) * 60
        LDA     $16, 0($31)             ; RTC second
        BSR     $26, arc_rtc_read
        ADDQ    $9, $0, $0              ; total seconds
        ZAPNOT  $0, 0x0F, $0
        LDQ     $26, 0($30)
        LDQ     $9, 8($30)
        LDQ     $10, 16($30)
        LDA     $30, 32($30)
        RET     $31, ($26), 1

; arc_get_env(CHAR *name) -> CHAR *val or NULL (case-insensitive)
arc_get_env:
        BSR     $27, 99f
99:     LDQ     $8, (arc_env_va - 99b)($27)
1:      LDBU    $1, 0($8)
        BEQ     $1, 5f
        BIS     $16, $31, $2
        BIS     $8, $31, $3
2:      LDBU    $4, 0($2)
        LDBU    $5, 0($3)
        BEQ     $4, 3f
        ; Uppercase both
        CMPULT  $4, 0x61, $6
        BNE     $6, 10f
        CMPULE  $4, 0x7A, $6
        BEQ     $6, 10f
        SUBQ    $4, 0x20, $4
10:     CMPULT  $5, 0x61, $6
        BNE     $6, 11f
        CMPULE  $5, 0x7A, $6
        BEQ     $6, 11f
        SUBQ    $5, 0x20, $5
11:     CMPEQ   $4, $5, $6
        BEQ     $6, 4f
        ADDQ    $2, 1, $2
        ADDQ    $3, 1, $3
        BR      $31, 2b
3:      CMPEQ   $5, 0x3D, $6
        BEQ     $6, 4f
        ADDQ    $3, 1, $0
        RET     $31, ($26), 1
4:      LDBU    $1, 0($8)
        ADDQ    $8, 1, $8
        BNE     $1, 4b
        BR      $31, 1b
5:      BIS     $31, $31, $0
        RET     $31, ($26), 1

arc_set_env:
        LDA     $0, ESUCCESS($31)
        RET     $31, ($26), 1

arc_default_env:
        .asciz  "CONSOLEIN=multi(0)key(0)keyboard(0)"
        .asciz  "CONSOLEOUT=multi(0)video(0)monitor(0)"
        .asciz  "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
        .asciz  "OSLOADER=scsi(0)disk(0)rdisk(0)partition(1)\\os\\winnt40\\osloader.exe"
        .asciz  "OSLOADPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
        .asciz  "OSLOADFILENAME=\\WINNT"
        .asciz  "OSLOADOPTIONS="
        .asciz  "AUTOLOAD=NO"
        .asciz  "COUNTDOWN=5"
        .asciz  "TIMEZONE=UTC0"
arc_default_env_end:
arc_cd_env:
        .asciz  "CONSOLEIN=multi(0)key(0)keyboard(0)"
        .asciz  "CONSOLEOUT=multi(0)video(0)monitor(0)"
        .asciz  "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
        .asciz  "OSLOADER=scsi(0)cdrom(4)fdisk(0)\\alpha\\setupldr"
        .asciz  "OSLOADPARTITION=scsi(0)cdrom(4)fdisk(0)"
        .asciz  "OSLOADFILENAME=\\alpha"
        .asciz  "OSLOADOPTIONS="
        .asciz  "AUTOLOAD=NO"
        .asciz  "COUNTDOWN=5"
        .asciz  "TIMEZONE=UTC0"
arc_cd_env_end:
        .align  2

arc_ide_cd_env:
        .asciz  "CONSOLEIN=multi(0)key(0)keyboard(0)"
        .asciz  "CONSOLEOUT=multi(0)video(0)monitor(0)"
        .asciz  "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
        .asciz  "OSLOADER=scsi(0)cdrom(1)fdisk(0)\\alpha\\setupldr"
        .asciz  "OSLOADPARTITION=scsi(0)cdrom(1)fdisk(0)"
        .asciz  "OSLOADFILENAME=\\alpha"
        .asciz  "OSLOADOPTIONS="
        .asciz  "AUTOLOAD=NO"
        .asciz  "COUNTDOWN=5"
        .asciz  "TIMEZONE=UTC0"
arc_ide_cd_env_end:
        .align  2

; arc_load_env($16 = src_env, $17 = len)
arc_load_env:
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        BSR     $27, 99f
99:     LDQ     $1, (arc_env_va - 99b)($27)
        STQ     $17, VARS_ENV_END($8)
1:      BEQ     $17, 2f
        LDBU    $2, 0($16)
        STB     $2, 0($1)
        ADDQ    $16, 1, $16
        ADDQ    $1, 1, $1
        SUBQ    $17, 1, $17
        BR      $31, 1b
2:      STB     $31, 0($1)
        BSR     $27, 99f
99:     LDQ     $1, (arc_env_va - 99b)($27)
        LDA     $2, 0x300($8)
        LDA     $3, 0x3F($31)
3:      LDBU    $4, 0($1)
        BEQ     $4, 4f
        STL     $1, 0($2)
        ADDQ    $2, 4, $2
5:      LDBU    $4, 0($1)
        ADDQ    $1, 1, $1
        BNE     $4, 5b
        SUBQ    $3, 1, $3
        BNE     $3, 3b
4:      STL     $31, 0($2)
        RET     $31, ($26), 1
