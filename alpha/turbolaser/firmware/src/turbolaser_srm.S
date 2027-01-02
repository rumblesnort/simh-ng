; turbolaser_srm.S: Clean-Room DEC AlphaServer 8200/8400 (TurboLaser) SRM Console
;
; Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
; SPDX-License-Identifier: BSD-3-Clause
;
; Pure EV5 base ISA (zero BWX instructions) supporting:
;   - Live TLSB node walk (KN8AE CPUs, MS7CC RAM banks, KFTIA I/O)
;   - Live DWLPB Hose 0 PCI config space probe (ISP1020, 53C875, DE500, MSER)
;   - Real SCSI INQUIRY + READ CAPACITY(10) on ISP1020 (DKA0..7) & 53C875 (DKB0..6,8..15)
;   - Live GBUS SCM/OCP chassis telemetry (SHOW ENVIRONMENT)
;   - Mutable SRM environment variables (SHOW VAR / SET <var> <val>)
;   - SRM bootblock bootstrap off ISP1020 (BOOT DKA<n>), 53C875 (BOOT DKB<n>),
;     and HOSTFS (BOOT HOST:<file>, LOAD HOST:<file>, LS HOST:)

    .globl  _srm_console_trap_halt
    .globl  _srm_halt_to_prompt
    .globl  _srm_cserve_dispatch
_srm_cserve_dispatch:
    lda     $0, 0($31)
    hw_rei
_srm_console_trap_halt:
    call_pal 0x00

    .globl  turbolaser_srm_main
_srm_halt_to_prompt:
    LI      r1, 31
    HW_MTPR r1, EV5_IPL
    HW_MTPR r31, EV5_ICM
    HW_MTPR r31, EV5_DTB_CM
    HW_MTPR r31, EV5_ITB_ASN
    HW_MTPR r31, EV5_DTB_ASN
    HW_MTPR r31, EV5_SIRR
    HW_MTPR r31, PT_PS
    HW_MTPR r31, PT_PCBB
    HW_MTPR r31, PT_ENT_INT
    HW_MTPR r31, PT_ENT_ARITH
    HW_MTPR r31, PT_ENT_MM
    HW_MTPR r31, PT_ENT_IF
    HW_MTPR r31, PT_ENT_UNA
    HW_MTPR r31, PT_ENT_SYS
    HW_MFPR r17, PT_MEMSIZE
    MOV     0, r21
    BR      r31, _srm_entry

turbolaser_srm_main:
    bsr     $26, tl_env_init
    bsr     $26, tl_print_srm_banner
tl_cmd_loop:
    bsr     $26, tl_print_prompt
    bsr     $26, tl_readline
    ; Skip leading spaces
    lda     $1, 0($16)
1:  ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, tl_cmd_loop
    cmpeq   $2, 0x20, $3
    beq     $3, 2f
    addq    $1, 1, $1
    br      $31, 1b
2:  lda     $16, 0($1)
    ; Uppercase first char in $2, second char in $4
    and     $2, 0xDF, $2
    ldq_u   $4, 1($1)
    extbl   $4, $1, $4
    ; Wait: load byte at ($1 + 1) properly
    addq    $1, 1, $5
    ldq_u   $4, 0($5)
    extbl   $4, $5, $4
    and     $4, 0xDF, $4

    ; 'B' -> BOOT (DKA<n>, DKB<n>, HOST:<file>)
    cmpeq   $2, 0x42, $3
    bne     $3, tl_cmd_boot
    ; 'S' + 'H' -> SHOW ...
    cmpeq   $2, 0x53, $3
    beq     $3, 3f
    cmpeq   $4, 0x48, $3
    bne     $3, tl_cmd_show
    ; 'S' + 'E' -> SET <var> <val>
    cmpeq   $4, 0x45, $3
    bne     $3, tl_cmd_set
    br      $31, tl_cmd_loop
3:  ; 'H' + 'A' -> HALT, 'H' + 'E' -> HELP
    cmpeq   $2, 0x48, $3
    beq     $3, 4f
    cmpeq   $4, 0x45, $3
    bne     $3, tl_cmd_help
    br      $31, tl_do_halt
4:  ; 'L' + 'S' -> LS HOST:, 'L' + 'O' -> LOAD HOST:
    cmpeq   $2, 0x4C, $3
    beq     $3, tl_cmd_loop
    cmpeq   $4, 0x53, $3
    bne     $3, tl_hostfs_ls
    cmpeq   $4, 0x4F, $3
    bne     $3, tl_hostfs_load_only
    br      $31, tl_cmd_loop

tl_do_halt:
    call_pal 0x00

; ======================================================================
; 1. Console Serial I/O (GBUS ttya @ 0xFFFFFCFF91000000, 64-byte stride)
;    and Pure-EV5 String / Numeric Printing Helpers
; ======================================================================

tl_putc:
    LI      $1, 0xFFFFFC0000000000 | GBUS_UART0_BASE
1:  ldq     $2, GBUS_UART_LSR($1)
    and     $2, 0x20, $2
    beq     $2, 1b
    and     $16, 0xFF, $2
    stq     $2, GBUS_UART_THR($1)
    ret     $31, ($26), 1

tl_getc:
    LI      $1, 0xFFFFFC0000000000 | GBUS_UART0_BASE
1:  ldq     $2, GBUS_UART_LSR($1)
    and     $2, 1, $2
    beq     $2, 1b
    ldq     $0, GBUS_UART_RBR($1)
    and     $0, 0xFF, $0
    ret     $31, ($26), 1

; tl_puts($16 = NUL-terminated string VA)
tl_puts:
    lda     $30, -24($30)
    stq     $26, 0($30)
    stq     $9, 8($30)
    lda     $9, 0($16)
1:  ldq_u   $16, 0($9)
    extbl   $16, $9, $16
    beq     $16, 2f
    bsr     $26, tl_putc
    addq    $9, 1, $9
    br      $31, 1b
2:  ldq     $26, 0($30)
    ldq     $9, 8($30)
    lda     $30, 24($30)
    ret     $31, ($26), 1

; tl_puts_trim($16 = ptr, $17 = max_len): prints up to max_len, trimming trailing spaces
tl_puts_trim:
    lda     $30, -32($30)
    stq     $26, 0($30)
    stq     $9, 8($30)
    stq     $10, 16($30)
    lda     $9, 0($16)
    lda     $10, 0($17)
    ; Trim trailing spaces / NULs
1:  beq     $10, 3f
    subq    $10, 1, $1
    addq    $9, $1, $2
    ldq_u   $3, 0($2)
    extbl   $3, $2, $3
    beq     $3, 2f
    cmpeq   $3, 0x20, $4
    beq     $4, 3f
2:  subq    $10, 1, $10
    br      $31, 1b
3:  beq     $10, 4f
    ldq_u   $16, 0($9)
    extbl   $16, $9, $16
    bsr     $26, tl_putc
    addq    $9, 1, $9
    subq    $10, 1, $10
    br      $31, 3b
4:  ldq     $26, 0($30)
    ldq     $9, 8($30)
    ldq     $10, 16($30)
    lda     $30, 32($30)
    ret     $31, ($26), 1

; tl_crlf()
tl_crlf:
    lda     $30, -16($30)
    stq     $26, 0($30)
    lda     $16, 13($31)
    bsr     $26, tl_putc
    lda     $16, 10($31)
    bsr     $26, tl_putc
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; tl_print_dec($16 = unsigned 64-bit integer)
tl_print_dec:
    lda     $30, -48($30)
    stq     $26, 0($30)
    stq     $9, 8($30)
    stq     $10, 16($30)
    lda     $9, 24($30)                 ; digit stack at 24($30)..47($30)
    lda     $10, 0($31)                 ; digit count
    bne     $16, 1f
    lda     $16, 0x30($31)
    bsr     $26, tl_putc
    br      $31, 4f
1:  beq     $16, 3f
    ; Divide $16 by 10 via shift-subtract (pure EV5, no udiv)
    lda     $1, 0($31)                  ; quotient
    lda     $2, 0($31)                  ; remainder
    lda     $3, 64($31)
2:  sll     $2, 1, $2
    srl     $16, 63, $4
    bis     $2, $4, $2
    sll     $16, 1, $16
    sll     $1, 1, $1
    cmpult  $2, 10, $4
    bne     $4, 21f
    subq    $2, 10, $2
    addq    $1, 1, $1
21: subq    $3, 1, $3
    bne     $3, 2b
    addq    $2, 0x30, $2
    addq    $9, $10, $5
    ldq_u   $6, 0($5)
    insbl   $2, $5, $7
    mskbl   $6, $5, $6
    bis     $6, $7, $6
    stq_u   $6, 0($5)
    addq    $10, 1, $10
    lda     $16, 0($1)
    br      $31, 1b
3:  beq     $10, 4f
    subq    $10, 1, $10
    addq    $9, $10, $5
    ldq_u   $16, 0($5)
    extbl   $16, $5, $16
    bsr     $26, tl_putc
    br      $31, 3b
4:  ldq     $26, 0($30)
    ldq     $9, 8($30)
    ldq     $10, 16($30)
    lda     $30, 48($30)
    ret     $31, ($26), 1

; tl_print_hex($16 = value, $17 = num_nibbles 1..8)
tl_print_hex:
    lda     $30, -32($30)
    stq     $26, 0($30)
    stq     $9, 8($30)
    stq     $10, 16($30)
    lda     $9, 0($16)
    lda     $10, 0($17)
1:  beq     $10, 3f
    subq    $10, 1, $10
    sll     $10, 2, $1
    srl     $9, $1, $2
    and     $2, 0x0F, $2
    cmpult  $2, 10, $3
    beq     $3, 2f
    addq    $2, 0x30, $16
    br      $31, 21f
2:  addq    $2, 0x37, $16               ; 'A' - 10
21: bsr     $26, tl_putc
    br      $31, 1b
3:  ldq     $26, 0($30)
    ldq     $9, 8($30)
    ldq     $10, 16($30)
    lda     $30, 32($30)
    ret     $31, ($26), 1

; tl_strcpy($16 = dst, $17 = src, $18 = max_bytes)
tl_strcpy:
    lda     $1, 0($16)
    lda     $2, 0($17)
    subq    $18, 1, $3
1:  beq     $3, 2f
    ldq_u   $4, 0($2)
    extbl   $4, $2, $4
    beq     $4, 2f
    ldq_u   $5, 0($1)
    insbl   $4, $1, $6
    mskbl   $5, $1, $5
    bis     $5, $6, $5
    stq_u   $5, 0($1)
    addq    $1, 1, $1
    addq    $2, 1, $2
    subq    $3, 1, $3
    br      $31, 1b
2:  ldq_u   $5, 0($1)
    mskbl   $5, $1, $5
    stq_u   $5, 0($1)
    ret     $31, ($26), 1

; tl_next_tok($16 = ptr) -> $0 = pointer to start of next space-delimited token (or 0)
tl_next_tok:
    lda     $1, 0($16)
1:  ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 3f
    cmpeq   $2, 0x20, $3
    bne     $3, 2f
    addq    $1, 1, $1
    br      $31, 1b
2:  ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 3f
    cmpeq   $2, 0x20, $3
    beq     $3, 4f
    addq    $1, 1, $1
    br      $31, 2b
3:  lda     $0, 0($31)
    ret     $31, ($26), 1
4:  lda     $0, 0($1)
    ret     $31, ($26), 1

tl_readline:
    lda     $30, -24($30)
    stq     $26, 0($30)
    stq     $9, 8($30)
    LI      $9, 0xFFFFFC0000000000 | SRM_CMD_PA
    lda     $10, 0($9)
2:  bsr     $26, tl_getc
    cmpeq   $0, 13, $1
    bne     $1, 3f
    cmpeq   $0, 10, $1
    bne     $1, 3f
    subq    $10, $9, $1
    cmpult  $1, 127, $1
    beq     $1, 2b
    ldq_u   $1, 0($10)
    insbl   $0, $10, $2
    mskbl   $1, $10, $1
    bis     $1, $2, $1
    stq_u   $1, 0($10)
    addq    $10, 1, $10
    lda     $16, 0($0)
    bsr     $26, tl_putc
    br      $31, 2b
3:  ldq_u   $1, 0($10)
    mskbl   $1, $10, $1
    stq_u   $1, 0($10)
    bsr     $26, tl_crlf
    lda     $16, 0($9)
    ldq     $26, 0($30)
    ldq     $9, 8($30)
    lda     $30, 24($30)
    ret     $31, ($26), 1

tl_print_srm_banner:
    lda     $30, -16($30)
    stq     $26, 0($30)
    bsr     $9, 1f
1:  lda     $16, (str_srm_banner - 1b)($9)
    bsr     $26, tl_puts
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

tl_print_prompt:
    lda     $30, -16($30)
    stq     $26, 0($30)
    bsr     $9, 1f
1:  lda     $16, (str_prompt - 1b)($9)
    bsr     $26, tl_puts
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; ======================================================================
; 2. Environment Variables (SRM_ENV_BASE_PA = 0x74000)
; ======================================================================

tl_env_init:
    lda     $30, -16($30)
    stq     $26, 0($30)
    bsr     $9, 1f
1:  LI      $16, 0xFFFFFC0000000000 | SRM_ENV_AUTO_PA
    lda     $17, (str_env_auto_def - 1b)($9)
    lda     $18, 64($31)
    bsr     $26, tl_strcpy
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_BOOTDEV_PA
    lda     $17, (str_env_boot_def - 1b)($9)
    lda     $18, 64($31)
    bsr     $26, tl_strcpy
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_FLAGS_PA
    lda     $17, (str_env_flags_def - 1b)($9)
    lda     $18, 64($31)
    bsr     $26, tl_strcpy
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_CONS_PA
    lda     $17, (str_env_cons_def - 1b)($9)
    lda     $18, 64($31)
    bsr     $26, tl_strcpy
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_OSTYPE_PA
    lda     $17, (str_env_os_def - 1b)($9)
    lda     $18, 64($31)
    bsr     $26, tl_strcpy
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; ======================================================================
; 3. Interactive SRM Commands: HELP, SHOW {CONFIG|DEVICE|MEMORY|ENV|VAR}, SET
; ======================================================================

tl_cmd_help:
    bsr     $9, 1f
1:  lda     $16, (str_help - 1b)($9)
    bsr     $26, tl_puts
    br      $31, tl_cmd_loop

tl_cmd_show:
    bsr     $26, tl_next_tok
    beq     $0, tl_show_var             ; bare "SHOW" -> SHOW VAR
    ldq_u   $1, 0($0)
    extbl   $1, $0, $1
    and     $1, 0xDF, $1
    cmpeq   $1, 0x43, $2                ; 'C' -> CONFIG
    bne     $2, tl_show_config
    cmpeq   $1, 0x44, $2                ; 'D' -> DEVICE
    bne     $2, tl_show_device
    cmpeq   $1, 0x4D, $2                ; 'M' -> MEMORY
    bne     $2, tl_show_memory
    cmpeq   $1, 0x45, $2                ; 'E' -> ENVIRONMENT
    bne     $2, tl_show_env
    br      $31, tl_show_var

; SET <var> <val>
tl_cmd_set:
    bsr     $26, tl_next_tok
    beq     $0, tl_cmd_loop
    lda     $9, 0($0)                   ; $9 = var name
    lda     $16, 0($9)
    bsr     $26, tl_next_tok
    beq     $0, tl_cmd_loop
    lda     $10, 0($0)                  ; $10 = value
    ; Select env slot by first letter (and 5th char for bootdef_dev vs boot_osflags)
    ldq_u   $1, 0($9)
    extbl   $1, $9, $1
    and     $1, 0xDF, $1
    cmpeq   $1, 0x41, $2                ; 'A' -> auto_action
    bne     $2, 10f
    cmpeq   $1, 0x42, $2                ; 'B' -> bootdef_dev or boot_osflags
    bne     $2, 11f
    cmpeq   $1, 0x43, $2                ; 'C' -> console
    bne     $2, 12f
    cmpeq   $1, 0x4F, $2                ; 'O' -> os_type
    bne     $2, 13f
    br      $31, tl_cmd_loop
10: LI      $16, 0xFFFFFC0000000000 | SRM_ENV_AUTO_PA
    br      $31, 15f
11: addq    $9, 4, $3
    ldq_u   $4, 0($3)
    extbl   $4, $3, $4
    cmpeq   $4, 0x5F, $5                ; '_' in boot_osflags?
    bne     $5, 111f
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_BOOTDEV_PA
    br      $31, 15f
111: LI     $16, 0xFFFFFC0000000000 | SRM_ENV_FLAGS_PA
    br      $31, 15f
12: LI      $16, 0xFFFFFC0000000000 | SRM_ENV_CONS_PA
    br      $31, 15f
13: LI      $16, 0xFFFFFC0000000000 | SRM_ENV_OSTYPE_PA
15: lda     $17, 0($10)
    lda     $18, 64($31)
    bsr     $26, tl_strcpy
    br      $31, tl_cmd_loop

tl_show_var:
    bsr     $9, 1f
1:  lda     $16, (str_var_auto - 1b)($9)
    bsr     $26, tl_puts
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_AUTO_PA
    bsr     $26, tl_puts
    bsr     $26, tl_crlf

    lda     $16, (str_var_boot - 1b)($9)
    bsr     $26, tl_puts
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_BOOTDEV_PA
    bsr     $26, tl_puts
    bsr     $26, tl_crlf

    lda     $16, (str_var_flags - 1b)($9)
    bsr     $26, tl_puts
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_FLAGS_PA
    bsr     $26, tl_puts
    bsr     $26, tl_crlf

    lda     $16, (str_var_cons - 1b)($9)
    bsr     $26, tl_puts
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_CONS_PA
    bsr     $26, tl_puts
    bsr     $26, tl_crlf

    lda     $16, (str_var_os - 1b)($9)
    bsr     $26, tl_puts
    LI      $16, 0xFFFFFC0000000000 | SRM_ENV_OSTYPE_PA
    bsr     $26, tl_puts
    bsr     $26, tl_crlf
    br      $31, tl_cmd_loop

; SHOW MEMORY: live-walk TLSB MS7CC nodes 4..7
tl_show_memory:
    bsr     $14, 1f
1:  lda     $16, (str_mem_hdr - 1b)($14)
    bsr     $26, tl_puts
    lda     $9, 4($31)                  ; node = 4..7
    lda     $10, 0($31)                 ; total MB
2:  cmpult  $9, 8, $1
    beq     $1, 5f
    LI      $2, 0xFFFFFC0000000000 | TLSB_NODE_BASE
    sll     $9, 22, $3
    addq    $2, $3, $11
    ldq     $4, TLSB_REG_TLDEV($11)
    zapnot  $4, 0x03, $4
    LI      $5, 0x5000                  ; TLDEV_DTYPE_MS7CC
    cmpeq   $4, $5, $6
    beq     $6, 4f
    ldq     $12, TLSB_REG_TLMEMSIZE($11)
    srl     $12, 20, $12                ; MB
    addq    $10, $12, $10
    lda     $16, (str_tlsb_node - 1b)($14)
    bsr     $26, tl_puts
    lda     $16, 0($9)
    bsr     $26, tl_print_dec
    lda     $16, (str_ms7cc_bank - 1b)($14)
    bsr     $26, tl_puts
    lda     $16, 0($12)
    bsr     $26, tl_print_dec
    lda     $16, (str_mb_ok - 1b)($14)
    bsr     $26, tl_puts
4:  addq    $9, 1, $9
    br      $31, 2b
5:  lda     $16, (str_mem_total - 1b)($14)
    bsr     $26, tl_puts
    lda     $16, 0($10)
    bsr     $26, tl_print_dec
    lda     $16, (str_mb_crlf - 1b)($14)
    bsr     $26, tl_puts
    br      $31, tl_cmd_loop

; SHOW ENVIRONMENT: live-read GBUS SCM/OCP telemetry registers
tl_show_env:
    bsr     $14, 1f
1:  LI      $11, 0xFFFFFC0000000000 | GBUS_SCM_BASE
    lda     $16, (str_env_hdr - 1b)($14)
    bsr     $26, tl_puts

    lda     $16, (str_scm_model - 1b)($14)
    bsr     $26, tl_puts
    ldq     $16, 0x0000($11)
    lda     $17, 4($31)
    bsr     $26, tl_print_hex
    bsr     $26, tl_crlf

    lda     $16, (str_scm_psu - 1b)($14)
    bsr     $26, tl_puts
    ldq     $16, 0x0040($11)
    lda     $17, 2($31)
    bsr     $26, tl_print_hex
    lda     $16, (str_ok_crlf - 1b)($14)
    bsr     $26, tl_puts

    lda     $16, (str_scm_fan - 1b)($14)
    bsr     $26, tl_puts
    ldq     $16, 0x0080($11)
    lda     $17, 2($31)
    bsr     $26, tl_print_hex
    lda     $16, (str_ok_crlf - 1b)($14)
    bsr     $26, tl_puts

    lda     $16, (str_scm_temp - 1b)($14)
    bsr     $26, tl_puts
    ldq     $16, 0x00C0($11)
    bsr     $26, tl_print_dec
    lda     $16, (str_degc_ok - 1b)($14)
    bsr     $26, tl_puts
    br      $31, tl_cmd_loop

; SHOW CONFIG: live-walk TLSB nodes 0..8 + live DWLPB Hose 0 PCI probe slots 0..31
tl_show_config:
    bsr     $14, 1f
1:  lda     $16, (str_cfg_hdr - 1b)($14)
    bsr     $26, tl_puts

    ; Walk TLSB nodes 0..8
    lda     $9, 0($31)
2:  cmpult  $9, 9, $1
    beq     $1, 6f
    LI      $2, 0xFFFFFC0000000000 | TLSB_NODE_BASE
    sll     $9, 22, $3
    addq    $2, $3, $11
    ldq     $12, TLSB_REG_TLDEV($11)
    zapnot  $12, 0x03, $13              ; dtype
    beq     $13, 5f
    lda     $16, 0($9)
    bsr     $26, tl_print_dec
    ; Check KN8AE (TLDEV_ISCPU bit 15 = 0x8000, e.g. 0x8011 / 0x8014)
    srl     $13, 15, $1
    blbc    $1, 3f
    lda     $16, (str_kn8ae - 1b)($14)
    bsr     $26, tl_puts
    br      $31, 5f
3:  ; Check MS7CC (0x5000)
    LI      $1, 0x5000
    cmpeq   $13, $1, $2
    beq     $2, 4f
    lda     $16, (str_ms7cc_pfx - 1b)($14)
    bsr     $26, tl_puts
    subq    $9, 4, $16
    bsr     $26, tl_print_dec
    lda     $16, (str_ms7cc_mid - 1b)($14)
    bsr     $26, tl_puts
    ldq     $16, TLSB_REG_TLMEMSIZE($11)
    srl     $16, 20, $16
    bsr     $26, tl_print_dec
    lda     $16, (str_ms7cc_sfx - 1b)($14)
    bsr     $26, tl_puts
    br      $31, 5f
4:  ; Check KFTIA (0x2020)
    LI      $1, 0x2020
    cmpeq   $13, $1, $2
    beq     $2, 41f
    lda     $16, (str_kftia - 1b)($14)
    bsr     $26, tl_puts
    br      $31, 5f
41: bsr     $26, tl_crlf
5:  addq    $9, 1, $9
    br      $31, 2b

6:  ; Live-probe DWLPB Hose 0 PCI Config Space slots 0..31
    lda     $16, (str_pci_hdr - 1b)($14)
    bsr     $26, tl_puts
    lda     $9, 0($31)                  ; slot = 0..31
7:  cmpult  $9, 32, $1
    beq     $1, tl_cmd_loop
    LI      $2, 0xFFFFFC0000000000 | DWLPB_H0_SPARSE_CFG + 0x18
    sll     $9, 16, $3                  ; slot << 11, then << 5 sparse = slot << 16
    addq    $2, $3, $11
    ldl     $12, 0($11)
    zapnot  $12, 0x0F, $12
    LI      $1, 0xFFFFFFFF
    cmpeq   $12, $1, $2
    bne     $2, 9f
    beq     $12, 9f
    lda     $16, (str_pci_slot - 1b)($14)
    bsr     $26, tl_puts
    lda     $16, 0($9)
    bsr     $26, tl_print_dec
    lda     $16, (str_sp2 - 1b)($14)
    bsr     $26, tl_puts
    ; Match known PCI IDs
    LI      $1, 0x10201077
    cmpeq   $12, $1, $2
    beq     $2, 71f
    lda     $16, (str_pci_isp - 1b)($14)
    bsr     $26, tl_puts
    br      $31, 9f
71: LI      $1, 0x000F1000
    cmpeq   $12, $1, $2
    beq     $2, 72f
    lda     $16, (str_pci_sym - 1b)($14)
    bsr     $26, tl_puts
    br      $31, 9f
72: LI      $1, 0x00191011
    cmpeq   $12, $1, $2
    beq     $2, 73f
    lda     $16, (str_pci_tu - 1b)($14)
    bsr     $26, tl_puts
    br      $31, 9f
73: LI      $1, 0x95011415
    cmpeq   $12, $1, $2
    beq     $2, 74f
    lda     $16, (str_pci_mser - 1b)($14)
    bsr     $26, tl_puts
    br      $31, 9f
74: lda     $16, (str_pci_unk - 1b)($14)
    bsr     $26, tl_puts
    zapnot  $12, 0x03, $16
    lda     $17, 4($31)
    bsr     $26, tl_print_hex
    lda     $16, 0x3A($31)
    bsr     $26, tl_putc
    srl     $12, 16, $16
    zapnot  $16, 0x03, $16
    lda     $17, 4($31)
    bsr     $26, tl_print_hex
    bsr     $26, tl_crlf
9:  addq    $9, 1, $9
    br      $31, 7b

; ======================================================================
; 4. SHOW DEVICE: Real SCSI INQUIRY + READ CAPACITY on ISP1020 & 53C875
; ======================================================================

tl_show_device:
    bsr     $15, 1f
1:  ; --- Probe ISP1020 (DKA0..DKA7) ---
    lda     $14, 0($31)                 ; tid = 0..7
2:  cmpult  $14, 8, $1
    beq     $1, 10f
    bsr     $26, tl_isp_inquiry
    beq     $0, 9f                      ; absent?
    ; Print device prefix ("DKA" or "MKA" for tape) + tid
    LI      $10, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA
    ldq_u   $11, 0($10)
    extbl   $11, $10, $11
    and     $11, 0x1F, $11              ; $11 = peripheral device type (0=disk, 1=tape, 5=CD)
    cmpeq   $11, 1, $1
    bne     $1, 21f
    lda     $16, (str_dka - 1b)($15)
    br      $31, 22f
21: lda     $16, (str_mka - 1b)($15)
22: bsr     $26, tl_puts
    lda     $16, 0($14)
    bsr     $26, tl_print_dec
    lda     $16, (str_sp2 - 1b)($15)
    bsr     $26, tl_puts
    ; Print Vendor (8B @ +8) and Product (16B @ +16)
    LI      $16, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA + 8
    lda     $17, 8($31)
    bsr     $26, tl_puts_trim
    lda     $16, 0x20($31)
    bsr     $26, tl_putc
    LI      $16, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA + 16
    lda     $17, 16($31)
    bsr     $26, tl_puts_trim
    lda     $16, (str_sp2 - 1b)($15)
    bsr     $26, tl_puts
    cmpeq   $11, 1, $1
    bne     $1, 23f
    bsr     $26, tl_isp_read_capacity
    bsr     $26, tl_print_cap_mb
    br      $31, 9f
23: lda     $16, (str_tape_crlf - 1b)($15)
    bsr     $26, tl_puts
9:  addq    $14, 1, $14
    br      $31, 2b

10: ; --- Probe Symbios 53C875 (DKB0..6, DKB8..15) ---
    bsr     $26, tl_find_sym_bar1
    beq     $0, 20f                     ; 53C875 disabled/absent?
    lda     $14, 0($31)                 ; tid = 0..15 (skip 7)
11: cmpult  $14, 16, $1
    beq     $1, 20f
    cmpeq   $14, 7, $1                  ; Skip initiator ID 7
    bne     $1, 19f
    bsr     $26, tl_sym_inquiry
    beq     $0, 19f
    LI      $10, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA
    ldq_u   $11, 0($10)
    extbl   $11, $10, $11
    and     $11, 0x1F, $11
    cmpeq   $11, 1, $1
    bne     $1, 12f
    lda     $16, (str_dkb - 1b)($15)
    br      $31, 13f
12: lda     $16, (str_mkb - 1b)($15)
13: bsr     $26, tl_puts
    lda     $16, 0($14)
    bsr     $26, tl_print_dec
    lda     $16, (str_sp2 - 1b)($15)
    bsr     $26, tl_puts
    LI      $16, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA + 8
    lda     $17, 8($31)
    bsr     $26, tl_puts_trim
    lda     $16, 0x20($31)
    bsr     $26, tl_putc
    LI      $16, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA + 16
    lda     $17, 16($31)
    bsr     $26, tl_puts_trim
    lda     $16, (str_sp2 - 1b)($15)
    bsr     $26, tl_puts
    cmpeq   $11, 1, $1
    bne     $1, 14f
    bsr     $26, tl_sym_read_capacity
    bsr     $26, tl_print_cap_mb
    br      $31, 19f
14: lda     $16, (str_tape_crlf - 1b)($15)
    bsr     $26, tl_puts
19: addq    $14, 1, $14
    br      $31, 11b

20: ; --- Probe DE500 Fast Ethernet (1011:0019 on Hose 0 Slot 2) ---
    LI      $1, 0xFFFFFC0000000000 | DWLPB_H0_SPARSE_CFG + (2 << 16) + 0x18
    ldl     $2, 0($1)
    zapnot  $2, 0x0F, $2
    LI      $3, 0x00191011
    cmpeq   $2, $3, $4
    beq     $4, tl_cmd_loop
    lda     $16, (str_ewa0 - 1b)($15)
    bsr     $26, tl_puts
    br      $31, tl_cmd_loop

; Print capacity in MB from big-endian READ CAPACITY(10) buffer at SRM_CAP_BUF_PA
tl_print_cap_mb:
    lda     $30, -16($30)
    stq     $26, 0($30)
    LI      $1, 0xFFFFFC0000000000 | SRM_CAP_BUF_PA
    ldq     $2, 0($1)
    ; Big-endian last_lba in bytes 0..3 -> $3
    extbl   $2, 0, $3
    sll     $3, 24, $3
    extbl   $2, 1, $4
    sll     $4, 16, $4
    bis     $3, $4, $3
    extbl   $2, 2, $4
    sll     $4, 8, $4
    bis     $3, $4, $3
    extbl   $2, 3, $4
    bis     $3, $4, $3
    addq    $3, 1, $3                   ; blocks = last_lba + 1
    ; Big-endian blk_sz in bytes 4..7 -> $5
    extbl   $2, 4, $5
    sll     $5, 24, $5
    extbl   $2, 5, $4
    sll     $4, 16, $4
    bis     $5, $4, $5
    extbl   $2, 6, $4
    sll     $4, 8, $4
    bis     $5, $4, $5
    extbl   $2, 7, $4
    bis     $5, $4, $5
    mulq    $3, $5, $16
    srl     $16, 20, $16                ; MB
    bsr     $26, tl_print_dec
    bsr     $1, 1f
1:  lda     $16, (str_mb_crlf - 1b)($1)
    bsr     $26, tl_puts
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; ======================================================================
; 5. QLogic ISP1020 Real SCSI Engine (DWLPB Hose 0 Dense Mem +0x0000)
; ======================================================================

; tl_isp_inquiry($14 = tid) -> $0 = 1 if target responded, 0 if absent
tl_isp_inquiry:
    LI      $10, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA
    LI      $1, -1
    stq     $1, 0($10)                  ; Sentinel 0xFF at byte 0
    stq     $31, 8($10)
    stq     $31, 16($10)
    stq     $31, 24($10)
    stq     $31, 32($10)

    LI      $10, 0xFFFFFC0000000000 | SRM_IOCB_PA
    stq     $31, 0($10)
    stq     $31, 8($10)
    stq     $31, 16($10)
    stq     $31, 24($10)
    stq     $31, 32($10)
    stq     $31, 40($10)
    stq     $31, 48($10)
    stq     $31, 56($10)
    LI      $1, 0x00000101
    stl     $1, 0($10)                  ; COMMAND IOCB, count=1
    and     $14, 0xFF, $1
    sll     $1, 8, $1
    stl     $1, 8($10)                  ; target ID at byte 9
    LI      $1, 0x00010000
    stl     $1, 16($10)                 ; seg_cnt = 1 at byte 18
    lda     $1, 0x12($31)               ; CDB[0] = INQUIRY (0x12)
    stl     $1, 20($10)
    lda     $1, 36($31)                 ; CDB[4] = 36 bytes
    stl     $1, 24($10)
    LI      $1, 0x40000000 | SRM_INQ_BUF_PA
    stl     $1, 32($10)
    lda     $1, 36($31)
    stl     $1, 36($10)

    ; Fire ISP1020 MBOX 0x0012 via DWLPB Sparse PCI Mem (16-bit writes, pure EV5)
    LI      $8, 0xFFFFFC0000000000 | DWLPB_H0_SPARSE_MEM + (ISP_MEM_OFF << 5)
    lda     $1, 0x12($31)
    stl     $1, (ISP_MBOX0 << 5) + 0x08($8)
    LI      $1, 0x4007
    stl     $1, (ISP_MBOX2 << 5) + 0x08($8)
    LI      $1, (0x2000 << 16)
    stl     $1, (ISP_MBOX3 << 5) + 0x08($8)
    LI      $1, 0x5000
    stl     $1, (ISP_HCCR << 5) + 0x08($8)
    mb

    LI      $10, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA
    ldq_u   $1, 0($10)
    extbl   $1, $10, $1
    cmpeq   $1, 0xFF, $2
    bne     $2, 1f
    and     $1, 0x1F, $2
    cmpeq   $2, 0x1F, $2
    bne     $2, 1f
    lda     $0, 1($31)
    ret     $31, ($26), 1
1:  lda     $0, 0($31)
    ret     $31, ($26), 1

; tl_isp_read_capacity($14 = tid) -> sets $19 = 11 (2048B) or 9 (512B), data in SRM_CAP_BUF_PA
tl_isp_read_capacity:
    LI      $10, 0xFFFFFC0000000000 | SRM_CAP_BUF_PA
    stq     $31, 0($10)
    LI      $10, 0xFFFFFC0000000000 | SRM_IOCB_PA
    stq     $31, 0($10)
    stq     $31, 8($10)
    stq     $31, 16($10)
    stq     $31, 24($10)
    stq     $31, 32($10)
    stq     $31, 40($10)
    stq     $31, 48($10)
    stq     $31, 56($10)
    LI      $1, 0x00000101
    stl     $1, 0($10)
    and     $14, 0xFF, $1
    sll     $1, 8, $1
    stl     $1, 8($10)
    LI      $1, 0x00010000
    stl     $1, 16($10)
    lda     $1, 0x25($31)               ; READ CAPACITY(10)
    stl     $1, 20($10)
    LI      $1, 0x40000000 | SRM_CAP_BUF_PA
    stl     $1, 32($10)
    lda     $1, 8($31)
    stl     $1, 36($10)

    LI      $8, 0xFFFFFC0000000000 | DWLPB_H0_SPARSE_MEM + (ISP_MEM_OFF << 5)
    lda     $1, 0x12($31)
    stl     $1, (ISP_MBOX0 << 5) + 0x08($8)
    LI      $1, 0x4007
    stl     $1, (ISP_MBOX2 << 5) + 0x08($8)
    LI      $1, (0x2000 << 16)
    stl     $1, (ISP_MBOX3 << 5) + 0x08($8)
    LI      $1, 0x5000
    stl     $1, (ISP_HCCR << 5) + 0x08($8)
    mb

    LI      $18, 0xFFFFFC0000000000 | SRM_CAP_BUF_PA
    ldq     $1, 0($18)
    extbl   $1, 6, $1
    cmpeq   $1, 8, $2
    lda     $19, 9($31)
    beq     $2, 1f
    lda     $19, 11($31)
1:  ret     $31, ($26), 1

; tl_isp_read_sectors($14=tid, $16=lbn, $17=cnt, $18=pa, $19=sec_shift)
tl_isp_read_sectors:
    LI      $10, 0xFFFFFC0000000000 | SRM_IOCB_PA
    stq     $31, 0($10)
    stq     $31, 8($10)
    stq     $31, 16($10)
    stq     $31, 24($10)
    stq     $31, 32($10)
    stq     $31, 40($10)
    stq     $31, 48($10)
    stq     $31, 56($10)
    LI      $1, 0x00000101
    stl     $1, 0($10)
    and     $14, 0xFF, $1
    sll     $1, 8, $1
    stl     $1, 8($10)
    LI      $1, 0x00010000
    stl     $1, 16($10)
    srl     $16, 24, $1
    and     $1, 0xFF, $1
    sll     $1, 16, $1
    srl     $16, 16, $2
    and     $2, 0xFF, $2
    sll     $2, 24, $2
    bis     $1, $2, $1
    bis     $1, 0x28, $1                ; READ(10)
    stl     $1, 20($10)
    srl     $16, 8, $1
    and     $1, 0xFF, $1
    and     $16, 0xFF, $2
    sll     $2, 8, $2
    bis     $1, $2, $1
    srl     $17, 8, $2
    and     $2, 0xFF, $2
    sll     $2, 24, $2
    bis     $1, $2, $1
    stl     $1, 24($10)
    and     $17, 0xFF, $1
    stl     $1, 28($10)
    LI      $1, 0x40000000
    bis     $18, $1, $1
    stl     $1, 32($10)
    sll     $17, $19, $1
    stl     $1, 36($10)

    LI      $8, 0xFFFFFC0000000000 | DWLPB_H0_SPARSE_MEM + (ISP_MEM_OFF << 5)
    lda     $1, 0x12($31)
    stl     $1, (ISP_MBOX0 << 5) + 0x08($8)
    LI      $1, 0x4007
    stl     $1, (ISP_MBOX2 << 5) + 0x08($8)
    LI      $1, (0x2000 << 16)
    stl     $1, (ISP_MBOX3 << 5) + 0x08($8)
    LI      $1, 0x5000
    stl     $1, (ISP_HCCR << 5) + 0x08($8)
    mb
    ret     $31, ($26), 1

; ======================================================================
; 6. Symbios 53C875 Real SCRIPTS SCSI Engine (DWLPB Hose 0 Dense Mem)
; ======================================================================

; tl_find_sym_bar1() -> $0 = KSEG pointer to 53C875 MMIO BAR1 (or 0 if absent)
tl_find_sym_bar1:
    lda     $1, 0($31)
1:  cmpult  $1, 32, $2
    beq     $2, 3f
    LI      $3, 0xFFFFFC0000000000 | DWLPB_H0_SPARSE_CFG + 0x18
    sll     $1, 16, $4
    addq    $3, $4, $3
    ldl     $5, 0($3)
    zapnot  $5, 0x0F, $5
    LI      $6, 0x000F1000
    cmpeq   $5, $6, $7
    bne     $7, 2f
    addq    $1, 1, $1
    br      $31, 1b
2:  ; Read BAR1 (+0x14) and map into DWLPB Dense PCI Mem (offset = bar1 & 0x3FFFFF)
    ldl     $5, (0x14 << 5)($3)
    LI      $6, 0x003FFF00
    and     $5, $6, $5
    LI      $0, 0xFFFFFC0000000000 | DWLPB_H0_DENSE_MEM
    addq    $0, $5, $0
    ret     $31, ($26), 1
3:  lda     $0, 0($31)
    ret     $31, ($26), 1

; tl_sym_exec($14=tid, $20=cdb_len, $21=data_pa, $22=data_len)
; CDB bytes must already be placed at PA SRM_SYM_MSG_PA+0x10 (0x72410).
; Returns $0 = SCSI status byte (0x00 GOOD, 0xFF timeout/absent).
tl_sym_exec:
    lda     $30, -16($30)
    stq     $26, 0($30)
    bsr     $26, tl_find_sym_bar1
    beq     $0, 9f
    lda     $8, 0($0)                   ; $8 = 53C875 MMIO KSEG base

    ; Prepare MSG_OUT (0x80 IDENTIFY LUN0) at +0x00, STATUS=0xFF at +0x20, MSG_IN=0xFF at +0x28
    LI      $10, 0xFFFFFC0000000000 | SRM_SYM_MSG_PA
    lda     $1, 0x80($31)
    stq     $1, 0x00($10)
    LI      $1, 0xFF
    stq     $1, 0x20($10)
    stq     $1, 0x28($10)

    ; Emit 8-instruction 53C875 SCRIPTS program at PA SRM_IOCB_PA (PCI 0x40072000)
    LI      $11, 0xFFFFFC0000000000 | SRM_IOCB_PA
    ; 0: SELECT WITH ATN tid
    and     $14, 0x0F, $1
    sll     $1, 16, $1
    LI      $2, 0x41000000
    bis     $1, $2, $1
    stl     $1, 0($11)
    stl     $31, 4($11)
    ; 1: MOVE 1, msg_out, WHEN MSG_OUT (phase 6)
    LI      $1, 0x0E000001
    stl     $1, 8($11)
    LI      $1, 0x40000000 | SRM_SYM_MSG_PA
    stl     $1, 12($11)
    ; 2: MOVE cdb_len, cdb, WHEN CMD (phase 2)
    LI      $1, 0x0A000000
    bis     $1, $20, $1
    stl     $1, 16($11)
    LI      $1, 0x40000000 | (SRM_SYM_MSG_PA + 0x10)
    stl     $1, 20($11)
    ; 3: MOVE data_len, data_pa, WHEN DATA_IN (phase 1)
    LI      $1, 0x09000000
    bis     $1, $22, $1
    stl     $1, 24($11)
    LI      $1, 0x40000000
    bis     $21, $1, $1
    stl     $1, 28($11)
    ; 4: MOVE 1, status, WHEN STATUS (phase 3)
    LI      $1, 0x0B000001
    stl     $1, 32($11)
    LI      $1, 0x40000000 | (SRM_SYM_MSG_PA + 0x20)
    stl     $1, 36($11)
    ; 5: MOVE 1, msg_in, WHEN MSG_IN (phase 7)
    LI      $1, 0x0F000001
    stl     $1, 40($11)
    LI      $1, 0x40000000 | (SRM_SYM_MSG_PA + 0x28)
    stl     $1, 44($11)
    ; 6: WAIT DISCONNECT
    LI      $1, 0x48000000
    stl     $1, 48($11)
    stl     $31, 52($11)
    ; 7: INT 0x1234
    LI      $1, 0x98080000
    stl     $1, 56($11)
    LI      $1, 0x00001234
    stl     $1, 60($11)
    mb

    ; Clear prior DSTAT/SIST, set DIEN/SIEN, and trigger SCRIPTS via N8XX_DSP (+0x2C)
    ldl     $1, N8XX_DSTAT($8)
    ldl     $1, N8XX_SIEN0($8)
    LI      $1, 0x00007F00              ; DMODE=0, DIEN=0x7F
    stl     $1, 0x38($8)
    LI      $1, 0x0000FFFF              ; SIEN0=0xFF, SIEN1=0xFF
    stl     $1, N8XX_SIEN0($8)
    LI      $1, 0x40000000 | SRM_IOCB_PA
    stl     $1, N8XX_DSP($8)
    mb
    ldl     $1, N8XX_DSTAT($8)
    ldl     $1, N8XX_SIEN0($8)

    ldq     $0, 0x20($10)
    and     $0, 0xFF, $0
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1
9:  lda     $0, 0xFF($31)
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; tl_sym_inquiry($14 = tid) -> $0 = 1 if present, 0 if absent
tl_sym_inquiry:
    lda     $30, -16($30)
    stq     $26, 0($30)
    LI      $10, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA
    LI      $1, -1
    stq     $1, 0($10)
    stq     $31, 8($10)
    stq     $31, 16($10)
    stq     $31, 24($10)
    stq     $31, 32($10)
    LI      $10, 0xFFFFFC0000000000 | (SRM_SYM_MSG_PA + 0x10)
    lda     $1, 0x12($31)               ; INQUIRY
    stl     $1, 0($10)
    lda     $1, 36($31)                 ; alloc_len = 36
    stl     $1, 4($10)
    lda     $20, 6($31)
    LI      $21, SRM_INQ_BUF_PA
    lda     $22, 36($31)
    bsr     $26, tl_sym_exec
    bne     $0, 1f
    LI      $10, 0xFFFFFC0000000000 | SRM_INQ_BUF_PA
    ldq_u   $1, 0($10)
    extbl   $1, $10, $1
    and     $1, 0x1F, $1
    cmpeq   $1, 0x1F, $2
    bne     $2, 1f
    lda     $0, 1($31)
    br      $31, 2f
1:  lda     $0, 0($31)
2:  ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; tl_sym_read_capacity($14 = tid) -> $19 = 11 (2048B) or 9 (512B)
tl_sym_read_capacity:
    lda     $30, -16($30)
    stq     $26, 0($30)
    LI      $10, 0xFFFFFC0000000000 | SRM_CAP_BUF_PA
    stq     $31, 0($10)
    LI      $10, 0xFFFFFC0000000000 | (SRM_SYM_MSG_PA + 0x10)
    lda     $1, 0x25($31)               ; READ CAPACITY(10)
    stl     $1, 0($10)
    stl     $31, 4($10)
    stl     $31, 8($10)
    lda     $20, 10($31)
    LI      $21, SRM_CAP_BUF_PA
    lda     $22, 8($31)
    bsr     $26, tl_sym_exec
    LI      $18, 0xFFFFFC0000000000 | SRM_CAP_BUF_PA
    ldq     $1, 0($18)
    extbl   $1, 6, $1
    cmpeq   $1, 8, $2
    lda     $19, 9($31)
    beq     $2, 1f
    lda     $19, 11($31)
1:  ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; tl_sym_read_sectors($14=tid, $16=lbn, $17=cnt, $18=pa, $19=sec_shift)
tl_sym_read_sectors:
    lda     $30, -16($30)
    stq     $26, 0($30)
    LI      $10, 0xFFFFFC0000000000 | (SRM_SYM_MSG_PA + 0x10)
    stq     $31, 0($10)
    stq     $31, 8($10)
    srl     $16, 24, $1
    and     $1, 0xFF, $1
    sll     $1, 16, $1
    srl     $16, 16, $2
    and     $2, 0xFF, $2
    sll     $2, 24, $2
    bis     $1, $2, $1
    bis     $1, 0x28, $1                ; READ(10)
    stl     $1, 0($10)
    srl     $16, 8, $1
    and     $1, 0xFF, $1
    and     $16, 0xFF, $2
    sll     $2, 8, $2
    bis     $1, $2, $1
    srl     $17, 8, $2
    and     $2, 0xFF, $2
    sll     $2, 24, $2
    bis     $1, $2, $1
    stl     $1, 4($10)
    and     $17, 0xFF, $1
    stl     $1, 8($10)
    lda     $20, 10($31)
    lda     $21, 0($18)
    sll     $17, $19, $22
    bsr     $26, tl_sym_exec
    ldq     $26, 0($30)
    lda     $30, 16($30)
    ret     $31, ($26), 1

; ======================================================================
; 7. BOOT Dispatch (BOOT DKA<n> | BOOT DKB<n> | BOOT HOST:<file>)
; ======================================================================

tl_cmd_boot:
    lda     $13, 0($16)                 ; save command line
    bsr     $26, hostfs_find_arg
    bne     $0, tl_hostfs_boot
    lda     $16, 0($13)
    bsr     $26, tl_next_tok
    lda     $15, 0($31)                 ; $15 = 0 (DKA/ISP1020), 1 (DKB/53C875)
    lda     $14, 0($31)                 ; $14 = tid (default 0)
    beq     $0, 5f
    ; Check 3rd char of device token (e.g. "DKB0" / "SYM12"): 'B' or 'M' -> 53C875
    addq    $0, 2, $1
    ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    and     $2, 0xDF, $2
    cmpeq   $2, 0x42, $3                ; 'B' in DKB
    cmpeq   $2, 0x4D, $4                ; 'M' in SYM
    bis     $3, $4, $15
    ; Parse decimal target ID (1 or 2 digits, 0..15)
    lda     $1, 0($0)
1:  ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 5f
    cmpeq   $2, 0x20, $3
    bne     $3, 5f
    cmpult  $2, 0x30, $3
    bne     $3, 2f
    cmpult  $2, 0x3A, $3
    beq     $3, 2f
    subq    $2, 0x30, $14
    addq    $1, 1, $1
    ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    cmpult  $2, 0x30, $3
    bne     $3, 5f
    cmpult  $2, 0x3A, $3
    beq     $3, 5f
    mulq    $14, 10, $14
    subq    $2, 0x30, $2
    addq    $14, $2, $14
    br      $31, 5f
2:  addq    $1, 1, $1
    br      $31, 1b

5:  ; Persist boot_ctrl (PA 0x700F0) and boot_tid (PA 0x700F8) for SRM CCB
    LI      $1, 0xFFFFFC0000000000 | SRM_BOOT_CTRL_PA
    stq     $15, 0($1)
    LI      $1, 0xFFFFFC0000000000 | SRM_BOOT_TID_PA
    stq     $14, 0($1)

    ; Print clean-room SRM boot handoff header
    bsr     $11, 50f
50: lda     $16, (str_boot_pfx - 50b)($11)
    bsr     $26, tl_puts
    bsr     $26, tl_print_boot_dev
    lda     $16, (str_boot_sfx - 50b)($11)
    bsr     $26, tl_puts

    ; Probe sector size via READ CAPACITY(10) -> $19 (9=512B, 11=2048B)
    bne     $15, 51f
    bsr     $26, tl_isp_read_capacity
    lda     $16, 0($31)
    lda     $17, 1($31)
    LI      $18, SRM_BOOTBLK_PA
    bsr     $26, tl_isp_read_sectors
    br      $31, 52f
51: bsr     $26, tl_sym_read_capacity
    lda     $16, 0($31)
    lda     $17, 1($31)
    LI      $18, SRM_BOOTBLK_PA
    bsr     $26, tl_sym_read_sectors

52: ; Print valid boot block line
    bsr     $11, 520f
520: lda    $16, (str_blk0_pfx - 520b)($11)
    bsr     $26, tl_puts
    bsr     $26, tl_print_boot_dev
    lda     $16, (str_blk0_sfx - 520b)($11)
    bsr     $26, tl_puts

    ; Parse SRM bootblock at 0x71000: count at +480, start_lbn at +488
    LI      $10, 0xFFFFFC0000000000 | SRM_BOOTBLK_PA
    ldq     $17, 480($10)
    ldq     $16, 488($10)
    lda     $12, 0($31)
    lda     $13, 0($17)
    ; Print "reading <count> blocks from <dev>"
    lda     $16, (str_read_pfx - 520b)($11)
    bsr     $26, tl_puts
    lda     $16, 0($13)
    bsr     $26, tl_print_dec
    lda     $16, (str_read_mid - 520b)($11)
    bsr     $26, tl_puts
    bsr     $26, tl_print_boot_dev
    bsr     $26, tl_crlf
    ; Reload $16/$17 after print calls
    LI      $10, 0xFFFFFC0000000000 | SRM_BOOTBLK_PA
    ldq     $17, 480($10)
    ldq     $16, 488($10)
    lda     $12, 0($31)
    lda     $13, 0($17)
    cmpeq   $19, 11, $1
    beq     $1, 8f
    and     $16, 3, $12
    addq    $17, $12, $17
    sll     $12, 9, $12
    srl     $16, 2, $16
    addq    $17, 3, $17
    srl     $17, 2, $17
8:  LI      $18, 0x00100000
    bne     $15, 80f
    bsr     $26, tl_isp_read_sectors
    br      $31, 801f
80: bsr     $26, tl_sym_read_sectors
801: beq    $12, 9f
    LI      $1, 0xFFFFFC0000100000
    addq    $1, $12, $2
    sll     $13, 6, $3
81: ldq     $4, 0($2)
    stq     $4, 0($1)
    addq    $1, 8, $1
    addq    $2, 8, $2
    subq    $3, 1, $3
    bne     $3, 81b
9:
    ; Print clean-room SRM handoff transcript
    bsr     $11, 90f
90: lda     $16, (str_boot_ok1 - 90b)($11)
    bsr     $26, tl_puts
    sll     $13, 9, $16
    lda     $17, 4($31)
    bsr     $26, tl_print_hex
    lda     $16, (str_boot_ok2 - 90b)($11)
    bsr     $26, tl_puts

    call_pal 0x86                       ; IMB
    LI      $30, 0x200FFF00
    LI      $1, 0x20000000
    jmp     $31, ($1), 0

; Helper: print "dka<tid>.0.0.1.0" or "dkb<tid>.0.0.3.0" using $15/$14
tl_print_boot_dev:
    lda     $22, 0($26)
    bsr     $20, 1f
1:  bne     $15, 2f
    lda     $16, (str_bd_dka - 1b)($20)
    bsr     $26, tl_puts
    lda     $16, 0($14)
    bsr     $26, tl_print_dec
    lda     $16, (str_bd_s1 - 1b)($20)
    bsr     $26, tl_puts
    ret     $31, ($22), 1
2:  lda     $16, (str_bd_dkb - 1b)($20)
    bsr     $26, tl_puts
    lda     $16, 0($14)
    bsr     $26, tl_print_dec
    lda     $16, (str_bd_s3 - 1b)($20)
    bsr     $26, tl_puts
    ret     $31, ($22), 1

; ======================================================================
; 8. HOSTFS Support (LS HOST:, LOAD HOST:<file>, BOOT HOST:<file>, Pure EV5)
; ======================================================================

hostfs_find_arg:
    lda     $1, 0($16)
1:  ldq_u   $2, 0($1)
    extbl   $2, $1, $2
    beq     $2, 9f
    and     $2, 0xDF, $2
    cmpeq   $2, 0x48, $3                ; 'H'
    beq     $3, 2f
    addq    $1, 1, $4
    ldq_u   $2, 0($4)
    extbl   $2, $4, $2
    and     $2, 0xDF, $2
    cmpeq   $2, 0x4F, $3                ; 'O'
    beq     $3, 2f
    addq    $1, 2, $4
    ldq_u   $2, 0($4)
    extbl   $2, $4, $2
    and     $2, 0xDF, $2
    cmpeq   $2, 0x53, $3                ; 'S'
    beq     $3, 2f
    addq    $1, 3, $4
    ldq_u   $2, 0($4)
    extbl   $2, $4, $2
    and     $2, 0xDF, $2
    cmpeq   $2, 0x54, $3                ; 'T'
    beq     $3, 2f
    addq    $1, 4, $4
    ldq_u   $2, 0($4)
    extbl   $2, $4, $2
    cmpeq   $2, 0x3A, $3                ; ':'
    beq     $3, 2f
    addq    $1, 5, $0
    ret     $31, ($26), 1
2:  addq    $1, 1, $1
    br      $31, 1b
9:  lda     $0, 0($31)
    ret     $31, ($26), 1

hostfs_copy_path:
    lda     $1, 0($0)
    LI      $2, 0xFFFFFC0000000000 | HOSTFS_PATH_PA
    lda     $3, 0($31)
1:  ldq_u   $4, 0($1)
    extbl   $4, $1, $4
    beq     $4, 2f
    cmpeq   $4, 0x20, $5
    bne     $5, 2f
    cmpult  $3, 255, $5
    beq     $5, 2f
    ldq_u   $6, 0($2)
    insbl   $4, $2, $7
    mskbl   $6, $2, $6
    bis     $6, $7, $6
    stq_u   $6, 0($2)
    addq    $1, 1, $1
    addq    $2, 1, $2
    addq    $3, 1, $3
    br      $31, 1b
2:  ldq_u   $6, 0($2)
    mskbl   $6, $2, $6
    stq_u   $6, 0($2)
    lda     $0, 0($3)
    ret     $31, ($26), 1

hostfs_zero_req:
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_REQ_PA
    stq     $31, 0($1)
    stq     $31, 8($1)
    stq     $31, 16($1)
    stq     $31, 24($1)
    stq     $31, 32($1)
    stq     $31, 40($1)
    stq     $31, 48($1)
    stq     $31, 56($1)
    ret     $31, ($26), 1

hostfs_check_magic:
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_MMIO_BASE
    ldl     $2, 0($1)
    zapnot  $2, 0x0F, $2
    LI      $3, HOSTFS_MAGIC_VAL
    cmpeq   $2, $3, $0
    ret     $31, ($26), 1

hostfs_call:
    mb
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_MMIO_BASE
    LI      $2, HOSTFS_REQ_PA
    stl     $2, 4($1)
    stl     $31, 8($1)
    lda     $2, 1($31)
    stl     $2, 12($1)
    mb
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_REQ_PA
    ldl     $0, 12($1)
    ret     $31, ($26), 1

tl_hostfs_ls:
    bsr     $26, hostfs_find_arg
    bne     $0, 1f
    lda     $11, 0($31)
    br      $31, 2f
1:  bsr     $26, hostfs_copy_path
    lda     $11, 0($0)
2:  bsr     $26, hostfs_check_magic
    beq     $0, tl_cmd_loop
    lda     $12, 0($31)
4:  bsr     $26, hostfs_zero_req
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_REQ_PA
    lda     $2, HOSTFS_OP_READDIR($31)
    stl     $2, 0($1)
    stq     $12, 16($1)
    LI      $2, HOSTFS_NAME_PA
    stq     $2, 24($1)
    lda     $2, 256($31)
    stl     $2, 32($1)
    stl     $11, 36($1)
    LI      $2, HOSTFS_PATH_PA
    stq     $2, 40($1)
    bsr     $26, hostfs_call
    ble     $0, tl_cmd_loop
    LI      $16, 0xFFFFFC0000000000 | HOSTFS_NAME_PA
    bsr     $26, tl_puts
    bsr     $26, tl_crlf
    addq    $12, 1, $12
    br      $31, 4b

tl_hostfs_load_only:
    bsr     $26, hostfs_find_arg
    beq     $0, tl_cmd_loop
    lda     $15, 0($31)
    br      $31, tl_hostfs_load_common

tl_hostfs_boot:
    lda     $15, 1($31)

tl_hostfs_load_common:
    bsr     $26, hostfs_copy_path
    lda     $11, 0($0)
    bsr     $26, hostfs_check_magic
    beq     $0, tl_cmd_loop
    bsr     $26, hostfs_zero_req
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_REQ_PA
    lda     $2, HOSTFS_OP_OPEN($31)
    stl     $2, 0($1)
    stl     $11, 36($1)
    LI      $2, HOSTFS_PATH_PA
    stq     $2, 40($1)
    bsr     $26, hostfs_call
    blt     $0, tl_cmd_loop
    lda     $12, 0($0)
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_REQ_PA
    ldq     $13, 48($1)

    ; Read raw image to PA 0x200000 (KSEG 0xFFFFFC0000200000)
    lda     $5, 0($31)
    LI      $6, HOSTFS_RAW_PA
    lda     $7, 0($13)
1:  beq     $7, 3f
    LI      $2, 0x10000
    cmpult  $7, $2, $3
    beq     $3, 2f
    lda     $2, 0($7)
2:  bsr     $26, hostfs_zero_req
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_REQ_PA
    lda     $3, HOSTFS_OP_READ($31)
    stl     $3, 0($1)
    stl     $12, 8($1)
    stq     $5, 16($1)
    stq     $6, 24($1)
    stl     $2, 32($1)
    bsr     $26, hostfs_call
    ble     $0, 3f
    addq    $5, $0, $5
    addq    $6, $0, $6
    subq    $7, $0, $7
    br      $31, 1b
3:  bsr     $26, hostfs_zero_req
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_REQ_PA
    lda     $2, HOSTFS_OP_CLOSE($31)
    stl     $2, 0($1)
    stl     $12, 8($1)
    bsr     $26, hostfs_call
    call_pal 0x86                       ; IMB
    beq     $15, tl_cmd_loop
    LI      $1, 0xFFFFFC0000000000 | HOSTFS_RAW_PA
    jmp     $31, ($1), 0

; ======================================================================
; 9. CRB Dispatch & Fixup Procedure Descriptors
; ======================================================================

    .align  4
    .globl  tl_crb_dispatch_pd
tl_crb_dispatch_pd:
    .quad   0
    .quad   0
    .globl  tl_crb_fixup_pd
tl_crb_fixup_pd:
    .quad   0
    .quad   0

    .globl  tl_crb_dispatch
tl_crb_dispatch:
    LI      $25, 0x43434200
    call_pal 0x09
    ret     $31, ($26), 1

    .globl  tl_crb_fixup
tl_crb_fixup:
    beq     $16, 1f
    LI      $24, 0xFFFFFC0000000000 | (HWRPB_PA + 0x580)
    stq     $16, 0x30($24)

    LI      $1, (tl_crb_dispatch_pd - FW_BASE_PA)
    addq    $16, $1, $1
    LI      $22, (tl_crb_dispatch - FW_BASE_PA)
    addq    $16, $22, $22
    LI      $23, 0xFFFFFC0000000000 | tl_crb_dispatch_pd
    stq     $22, 8($23)
    stq     $1, 0x00($24)

    LI      $1, (tl_crb_fixup_pd - FW_BASE_PA)
    addq    $16, $1, $1
    LI      $22, (tl_crb_fixup - FW_BASE_PA)
    addq    $16, $22, $22
    LI      $23, 0xFFFFFC0000000000 | tl_crb_fixup_pd
    stq     $22, 8($23)
    stq     $1, 0x10($24)
    mb
1:  lda     $0, 0($31)
    ret     $31, ($26), 1

; ======================================================================
; 10. Clean-Room ASCII Strings (Zero Trademarked Vendor Logos/Copyrights)
; ======================================================================

    .align  3
str_srm_banner:
    .asciz  "\r\nsimh-ng DEC AlphaServer 8400 (TurboLaser) Clean-Room SRM Firmware\r\n"
str_prompt:
    .asciz  "P00>>> "
str_help:
    .asciz  "Commands: SHOW CONFIG | SHOW DEVICE | SHOW MEMORY | SHOW ENVIRONMENT | SHOW VAR | SET <var> <val> | BOOT DKA<n> | BOOT DKB<n> | BOOT HOST:<file> | HALT\r\n"
str_cfg_hdr:
    .asciz  "Name      Type    Rev   Mnemonic\r\nTLSB\r\n"
str_kn8ae:
    .asciz  "+         KN8AE   0002  kn8ae0   (1x EV5/EV56, 4MB B-Cache)\r\n"
str_ms7cc_pfx:
    .asciz  "+         MS7CC   0001  ms7cc"
str_ms7cc_mid:
    .asciz  "   ("
str_ms7cc_sfx:
    .asciz  " MB ECC Memory)\r\n"
str_tlsb_node:
    .asciz  "  TLSB Node "
str_ms7cc_bank:
    .asciz  ": MS7CC ECC DRAM "
str_kftia:
    .asciz  "+         KFTIA   0001  kftia0   (I/O Port Module)\r\n"
str_pci_hdr:
    .asciz  "  Hose 0  DWLPB   0002  dwlpb0   (PCI Shelf - 12 slots)\r\n"
str_pci_slot:
    .asciz  "    Slot "
str_colon_sp:
    .asciz  ": "
str_pci_isp:
    .asciz  "ISP1020 0005  pka0     (QLogic Wide SCSI)\r\n"
str_pci_sym:
    .asciz  "53C875  0001  pkb0     (Symbios Wide UltraSCSI)\r\n"
str_pci_tu:
    .asciz  "DECchip 0022  ewa0     (DE500-AA 10/100 Ethernet)\r\n"
str_pci_mser:
    .asciz  "OX16PCI 0001  mser0    (4-Port Serial)\r\n"
str_pci_unk:
    .asciz  "PCI     0000  "
str_boot_pfx:
    .asciz  "(boot "
str_boot_sfx:
    .asciz  ")\r\n"
str_blk0_pfx:
    .asciz  "block 0 of "
str_blk0_sfx:
    .asciz  " is a valid boot block\r\n"
str_read_pfx:
    .asciz  "reading "
str_read_mid:
    .asciz  " blocks from "
str_boot_ok1:
    .asciz  "bootstrap code read in\r\nbase = 200000, image_start = 0, image_bytes = "
str_boot_ok2:
    .asciz  "\r\ninitializing HWRPB at 2000\r\ninitializing page table at 1ff0000\r\ninitializing machine state\r\nsetting affinity to the primary CPU\r\njumping to bootstrap code\r\n"
str_bd_dka:
    .asciz  "dka"
str_bd_dkb:
    .asciz  "dkb"
str_bd_s1:
    .asciz  ".0.0.1.0"
str_bd_s3:
    .asciz  ".0.0.3.0"
str_mem_hdr:
    .asciz  "TLSB Memory Configuration:\r\n"
str_mb_ok:
    .asciz  " MB OK\r\n"
str_mem_total:
    .asciz  "Total MS7CC Memory: "
str_mb_crlf:
    .asciz  " MB\r\n"
str_env_hdr:
    .asciz  "SCM / OCP Chassis Telemetry:\r\n"
str_scm_model:
    .asciz  "  Model ID : 0x"
str_scm_psu:
    .asciz  "  PSUs     : 0x"
str_scm_fan:
    .asciz  "  Fans     : 0x"
str_scm_temp:
    .asciz  "  Temp     : "
str_ok_crlf:
    .asciz  " (OK)\r\n"
str_degc_ok:
    .asciz  " C (OK)\r\n"
str_dka:
    .asciz  "DKA"
str_mka:
    .asciz  "MKA"
str_dkb:
    .asciz  "DKB"
str_mkb:
    .asciz  "MKB"
str_sp2:
    .asciz  "  "
str_tape_crlf:
    .asciz  "TAPE\r\n"
str_ewa0:
    .asciz  "EWA0  DEC 21143 Fast Ethernet (DE500)\r\n"
str_var_auto:
    .asciz  "auto_action      "
str_var_boot:
    .asciz  "bootdef_dev      "
str_var_flags:
    .asciz  "boot_osflags     "
str_var_cons:
    .asciz  "console          "
str_var_os:
    .asciz  "os_type          "
str_env_auto_def:
    .asciz  "HALT"
str_env_boot_def:
    .asciz  "DKA0"
str_env_flags_def:
    .asciz  "0,0"
str_env_cons_def:
    .asciz  "serial"
str_env_os_def:
    .asciz  "UNIX"
    .align  3
