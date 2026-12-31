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
        ; OSLOADER.EXE parses boot parameters from argv[1..] (ARC v1.2 Execute).
        BSR     $27, 99f
99:     LDQ     $8, (arc_vars_va - 99b)($27)
        LDA     $18, 0x2B0($8)          ; argv table (up to 16 entries)
        BSR     $16, 1f
1:      LDA     $16, (arc_osloader_path - 1b)($16)
        STL     $16, 0($18)             ; argv[0] = osloader path
        BSR     $10, 2f
2:      LDA     $10, (arc_arg_osloader - 2b)($10)
        STL     $10, 4($18)             ; argv[1] = OSLOADER=...
        BSR     $10, 3f
3:      LDA     $10, (arc_arg_syspart - 3b)($10)
        STL     $10, 8($18)             ; argv[2] = SYSTEMPARTITION=...
        BSR     $10, 4f
4:      LDA     $10, (arc_arg_loadpart - 4b)($10)
        STL     $10, 12($18)            ; argv[3] = OSLOADPARTITION=...
        BSR     $10, 5f
5:      LDA     $10, (arc_arg_loadfile - 5b)($10)
        STL     $10, 16($18)            ; argv[4] = OSLOADFILENAME=\WINNT
        BSR     $10, 6f
6:      LDA     $10, (arc_arg_loadopts - 6b)($10)
        STL     $10, 20($18)            ; argv[5] = OSLOADOPTIONS=
        BSR     $10, 7f
7:      LDA     $10, (arc_arg_conin - 7b)($10)
        STL     $10, 24($18)            ; argv[6] = CONSOLEIN=...
        BSR     $10, 8f
8:      LDA     $10, (arc_arg_conout - 8b)($10)
        STL     $10, 28($18)            ; argv[7] = CONSOLEOUT=...
        STL     $31, 32($18)            ; argv[8] = NULL
        LDA     $17, 8($31)             ; argc = 8
        LDA     $19, 0x300($8)          ; envp
        BSR     $26, arc_execute
        BR      $31, arc_menu_loop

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
        .ascii  "  simh-ng Alpha Miata Clean-Room ARC Firmware (v1.2)\r\n"
        .ascii  "  1) Boot OSLOADER (FAT16)   2) Boot SETUPLDR (CD)   3) Boot SETUPLDR (IDE CD)   h) Halt\r\n"
        .asciz  "============================================================\r\n"
arc_prompt_str:
        .asciz  "ARC> "
arc_osloader_path:
        .asciz  "scsi(0)disk(0)rdisk(0)partition(1)\\os\\winnt40\\osloader.exe"
arc_arg_osloader:
        .asciz  "OSLOADER=scsi(0)disk(0)rdisk(0)partition(1)\\os\\winnt40\\osloader.exe"
arc_arg_syspart:
        .asciz  "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
arc_arg_loadpart:
        .asciz  "OSLOADPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
arc_arg_loadfile:
        .asciz  "OSLOADFILENAME=\\WINNT"
arc_arg_loadopts:
        .asciz  "OSLOADOPTIONS="
arc_arg_conin:
        .asciz  "CONSOLEIN=multi(0)key(0)keyboard(0)"
arc_arg_conout:
        .asciz  "CONSOLEOUT=multi(0)video(0)monitor(0)"
arc_setupldr_path:
        .asciz  "scsi(0)cdrom(4)fdisk(0)\\alpha\\setupldr"
arc_setupldr_ide_path:
        .asciz  "scsi(0)cdrom(1)fdisk(0)\\alpha\\setupldr"
        .align  2
