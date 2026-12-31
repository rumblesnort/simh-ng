; arc_menu.S: Clean-Room AlphaBIOS / ARC v1.2 Boot Menu
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause

arc_menu_main:
        BSR     $16, 1f
1:      LDA     $16, (arc_banner_str - 1b)($16)
        BSR     $26, arc_puts

arc_menu_loop:
        BSR     $16, 2f
2:      LDA     $16, (arc_prompt_str - 2b)($16)
        BSR     $26, arc_puts

        BSR     $26, arc_console_getc
        BIS     $0, $31, $9
        BIS     $0, $31, $16
        BSR     $26, arc_console_putc
        LDA     $16, 0x0D($31)
        BSR     $26, arc_console_putc
        LDA     $16, 0x0A($31)
        BSR     $26, arc_console_putc

        CMPEQ   $9, 0x31, $10           ; '1' -> Boot OSLOADER (FAT16)
        BNE     $10, arc_boot_osloader
        CMPEQ   $9, 0x32, $10           ; '2' -> Boot SETUPLDR (ISO-9660)
        BNE     $10, arc_boot_setupldr
        CMPEQ   $9, 0x33, $10           ; '3' -> Boot SETUPLDR (IDE CD)
        BNE     $10, arc_boot_setupldr_ide
        CMPEQ   $9, 0x68, $10           ; 'h' -> Halt
        BNE     $10, arc_halt
        BR      $31, arc_menu_loop

arc_boot_osloader:
        BSR     $16, 1f
1:      LDA     $16, (arc_osloader_path - 1b)($16)
        BR      $31, arc_boot_exec

arc_boot_setupldr:
        BSR     $16, 1f
1:      LDA     $16, (arc_cd_env - 1b)($16)
        LDA     $17, (arc_cd_env_end - arc_cd_env)($31)
        BSR     $26, arc_load_env
        BSR     $16, 2f
2:      LDA     $16, (arc_setupldr_path - 2b)($16)
        BR      $31, arc_boot_exec

arc_boot_setupldr_ide:
        BSR     $16, 1f
1:      LDA     $16, (arc_ide_cd_env - 1b)($16)
        LDA     $17, (arc_ide_cd_env_end - arc_ide_cd_env)($31)
        BSR     $26, arc_load_env
        BSR     $16, 2f
2:      LDA     $16, (arc_setupldr_ide_path - 2b)($16)

arc_boot_exec:
        ; Build argv[0] = path, argv[1] = 0 at ARC_VARS_PA + 0x2F0
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDA     $18, 0x2F0($8)          ; argv
        STL     $16, 0($18)             ; argv[0] = (uint32)path
        STL     $31, 4($18)             ; argv[1] = NULL
        LDA     $17, 1($31)             ; argc = 1
        LDA     $19, 0x300($8)          ; envp
        BSR     $26, arc_execute
        BR      $31, arc_menu_loop

arc_banner_str:
        .ascii  "\r\n============================================================\r\n"
        .ascii  "  Digital PWS Miata ARC v1.2 / AlphaBIOS (Clean-Room)\r\n"
        .ascii  "  1) Boot OSLOADER (FAT16)   2) Boot SETUPLDR (CD)   3) Boot SETUPLDR (IDE CD)   h) Halt\r\n"
        .asciz  "============================================================\r\n"
arc_prompt_str:
        .asciz  "ARC> "
arc_osloader_path:
        .asciz  "scsi(0)disk(0)rdisk(0)partition(1)\\os\\nt40\\osloader.exe"
arc_setupldr_path:
        .asciz  "scsi(0)cdrom(4)fdisk(0)\\alpha\\setupldr"
arc_setupldr_ide_path:
        .asciz  "scsi(0)cdrom(1)fdisk(0)\\alpha\\setupldr"
        .align  2
