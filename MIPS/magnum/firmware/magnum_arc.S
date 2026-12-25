# magnum_arc.S: Clean-room ARC Firmware for MIPS Magnum R4000 (Little-Endian)
#
# Copyright (c) 2026, Richard Fogle
# SPDX-License-Identifier: BSD-3-Clause
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions are met:
#
# 1. Redistributions of source code must retain the above copyright notice,
#    this list of conditions and the following disclaimer.
# 2. Redistributions in binary form must reproduce the above copyright notice,
#    this list of conditions and the following disclaimer in the documentation
#    and/or other materials provided with the distribution.
# 3. Neither the name of the copyright holder nor the names of its
#    contributors may be used to endorse or promote products derived from
#    this software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
# AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
# IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
# LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
# CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
# SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
# INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
# CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
# ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
# POSSIBILITY OF SUCH DAMAGE.
#
# Clean-Room Sources Cited:
#   [ARC]        Advanced RISC Computing Specification, Version 1.2 (1992)
#                - §4.2 SystemParameterBlock (SPB) at 0x80001000
#                - §4.3 Firmware Vector table entries
#   [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) Architecture
#   [R4400UM]    MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich)
#   [NS16550A]   National Semiconductor PC16550D UART Datasheet

# Virtual addresses mapped by wired TLB entry 0 (VA 0xE0000000 -> PA 0x80000000)
.equ IO_VA_BASE,     0xE0000000
.equ R4030_REV_VA,   0xE0000008
.equ COM1_BASE,      0xE0006000
.equ COM1_RBR,       0xE0006000
.equ COM1_THR,       0xE0006000
.equ COM1_IER,       0xE0006001
.equ COM1_FCR,       0xE0006002
.equ COM1_LCR,       0xE0006003
.equ COM1_MCR,       0xE0006004
.equ COM1_LSR,       0xE0006005
.equ LED_VA,         0xE000F000

# ARC SystemParameterBlock & Firmware Vector table in KSEG0 [ARC] §4.2
.equ ARC_SPB_BASE,   0x80001000
.equ ARC_SPB_SIG,    0x53435241     # "ARCS" in little-endian
.equ ARC_FV_BASE,    0x80001100
.equ ARC_FV_COUNT,   37
.equ ARC_STACK_TOP,  0x8000FFF0
.equ ARC_LINEBUF,    0x80002000

# ARC status codes [ARC] §4.1
.equ ESUCCESS,       0
.equ EINVAL,         7
.equ EIO,            8

.org 0xBFC00000
_reset:
    j       reset_entry
    nop

.org 0xBFC00200
_vec_tlb:
    j       exc_trap
    nop

.org 0xBFC00280
_vec_xtlb:
    j       exc_trap
    nop

.org 0xBFC00380
_vec_gen:
    j       exc_trap
    nop

reset_entry:
    # Initialize CP0: kernel mode, BEV=1, ERL=0, EXL=0, CU0|CU1=1 [R4400UM]
    li      $t0, 0x30400000
    mtc0    $t0, $status
    mtc0    $zero, $cause
    mtc0    $zero, $count
    mtc0    $zero, $compare

    # Program wired TLB entry 0: VA 0xE0000000 -> PA 0x80000000 (128KB pair, uncached)
    li      $t0, 0x0001E000         # PageMask: 64KB per half-page
    mtc0    $t0, $pagemask
    li      $t0, 0xE0000000         # EntryHi: VPN2 for 0xE0000000, ASID 0
    mtc0    $t0, $entryhi
    li      $t0, 0x02000017         # EntryLo0: PFN 0x80000, C=2 (UC), D=1, V=1, G=1
    mtc0    $t0, $entrylo0
    li      $t0, 0x02000417         # EntryLo1: PFN 0x80010, C=2 (UC), D=1, V=1, G=1
    mtc0    $t0, $entrylo1
    mtc0    $zero, $index
    li      $t0, 1
    mtc0    $t0, $wired
    nop
    tlbwi
    nop
    nop

    # Set up initial stack in KSEG0 RAM
    li      $sp, ARC_STACK_TOP

    # Light diagnostic LED = 0xA1
    li      $t0, LED_VA
    li      $t1, 0xA1
    sw      $t1, 0($t0)

    # Initialize NS16550A COM1 (8N1, 115200 baud, FIFO enabled) [NS16550A]
    jal     uart_init
    nop

    # Install ARC SystemParameterBlock & FirmwareVector [ARC] §4.2-4.3
    jal     arc_init_spb
    nop

    # Print startup banner
    la      $a0, str_banner
    jal     arc_puts
    nop

    # Print R4030 revision
    la      $a0, str_rev
    jal     arc_puts
    nop
    li      $t0, R4030_REV_VA
    lw      $a0, 0($t0)
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop

    la      $a0, str_spb_ok
    jal     arc_puts
    nop

    # Diagnostic LED = 0x00 (ready at prompt)
    li      $t0, LED_VA
    sw      $zero, 0($t0)

prompt_loop:
    la      $a0, str_prompt
    jal     arc_puts
    nop
    li      $a0, ARC_LINEBUF
    li      $a1, 120
    jal     arc_gets
    nop
    li      $a0, ARC_LINEBUF
    jal     arc_exec_cmd
    nop
    b       prompt_loop
    nop

exc_trap:
    # Print simple exception tag and spin
    la      $a0, str_exc
    jal     arc_puts
    nop
    mfc0    $a0, $cause
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop
exc_spin:
    b       exc_spin
    nop

# ----------------------------------------------------------------------------
# Initialize NS16550A COM1 at 0xE0006000
# ----------------------------------------------------------------------------
uart_init:
    li      $t0, COM1_BASE
    sb      $zero, 1($t0)           # IER = 0 (polled mode)
    li      $t1, 0x80
    sb      $t1, 3($t0)             # LCR = DLAB
    li      $t1, 0x01
    sb      $t1, 0($t0)             # DLL = 1 (115200 baud)
    sb      $zero, 1($t0)           # DLH = 0
    li      $t1, 0x03
    sb      $t1, 3($t0)             # LCR = 8N1
    li      $t1, 0x07
    sb      $t1, 2($t0)             # FCR = FIFO enable + clear
    li      $t1, 0x03
    sb      $t1, 4($t0)             # MCR = DTR | RTS
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Populate ARC SystemParameterBlock at 0x80001000 & FirmwareVector at 0x80001100
# ----------------------------------------------------------------------------
arc_init_spb:
    li      $t0, ARC_SPB_BASE
    # Clear 0x200 bytes covering SPB + FirmwareVector
    li      $t1, 128
ais_clr:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, ais_clr
    nop

    # Fill FirmwareVector with default stub returning EINVAL
    li      $t0, ARC_FV_BASE
    la      $t2, fv_stub_einval
    li      $t1, ARC_FV_COUNT
ais_fv:
    sw      $t2, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, ais_fv
    nop

    # Install implemented ARC vectors [ARC] §4.3 (byte offsets = index * 4)
    li      $t0, ARC_FV_BASE
    la      $t1, fv_halt
    sw      $t1, 12($t0)            # [3]  Halt
    sw      $t1, 16($t0)            # [4]  PowerDown
    la      $t1, fv_restart
    sw      $t1, 20($t0)            # [5]  Restart
    sw      $t1, 24($t0)            # [6]  Reboot
    la      $t1, fv_interactive
    sw      $t1, 28($t0)            # [7]  EnterInteractiveMode
    la      $t1, fv_read
    sw      $t1, 88($t0)            # [22] Read
    la      $t1, fv_get_read_status
    sw      $t1, 92($t0)            # [23] GetReadStatus
    la      $t1, fv_write
    sw      $t1, 96($t0)            # [24] Write
    la      $t1, fv_flush_caches
    sw      $t1, 144($t0)           # [36] FlushAllCaches

    # Populate SystemParameterBlock [ARC] §4.2
    li      $t0, ARC_SPB_BASE
    li      $t1, ARC_SPB_SIG
    sw      $t1, 0($t0)             # +0x00 Signature ("ARCS")
    li      $t1, 0x38
    sw      $t1, 4($t0)             # +0x04 Length
    li      $t1, 1
    sh      $t1, 8($t0)             # +0x08 Version = 1
    li      $t1, 2
    sh      $t1, 10($t0)            # +0x0A Revision = 2
    li      $t1, ARC_FV_BASE
    sw      $t1, 32($t0)            # +0x20 FirmwareVector
    li      $t1, 148
    sw      $t1, 36($t0)            # +0x24 FirmwareVectorLength (37 * 4)

    jr      $ra
    nop

# ----------------------------------------------------------------------------
# ARC FirmwareVector callback implementations
# ----------------------------------------------------------------------------
fv_stub_einval:
    li      $v0, EINVAL
    jr      $ra
    nop

fv_halt:
    la      $a0, str_halting
    jal     arc_puts
    nop
fv_halt_spin:
    b       fv_halt_spin
    nop

fv_restart:
    j       reset_entry
    nop

fv_interactive:
    li      $sp, ARC_STACK_TOP
    b       prompt_loop
    nop

fv_flush_caches:
    li      $v0, ESUCCESS
    jr      $ra
    nop

fv_get_read_status:
    # Check COM1 LSR DR bit (0x01)
    li      $t0, COM1_LSR
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x01
    bnez    $t1, fgrs_ready
    nop
    li      $v0, EIO
    jr      $ra
    nop
fgrs_ready:
    li      $v0, ESUCCESS
    jr      $ra
    nop

# Read(FileId, Buffer, Length, *Count) -> ARC_STATUS
fv_read:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a1                # Buffer
    move    $s1, $a2                # Length
    move    $s2, $a3                # *Count
    li      $t4, 0
fr_loop:
    beq     $t4, $s1, fr_done
    nop
    jal     arc_getchar
    nop
    sb      $v0, 0($s0)
    addiu   $s0, $s0, 1
    addiu   $t4, $t4, 1
    b       fr_loop
    nop
fr_done:
    beqz    $s2, fr_ret
    nop
    sw      $t4, 0($s2)
fr_ret:
    li      $v0, ESUCCESS
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# Write(FileId, Buffer, Length, *Count) -> ARC_STATUS
fv_write:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a1                # Buffer
    move    $s1, $a2                # Length
    move    $s2, $a3                # *Count
    li      $t4, 0
fw_loop:
    beq     $t4, $s1, fw_done
    nop
    lbu     $a0, 0($s0)
    jal     arc_putchar
    nop
    addiu   $s0, $s0, 1
    addiu   $t4, $t4, 1
    b       fw_loop
    nop
fw_done:
    beqz    $s2, fw_ret
    nop
    sw      $t4, 0($s2)
fw_ret:
    li      $v0, ESUCCESS
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Serial console helpers (polled NS16550A COM1)
# ----------------------------------------------------------------------------
arc_putchar:
    li      $t0, COM1_LSR
ap_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x20          # THRE
    beqz    $t1, ap_wait
    nop
    li      $t0, COM1_THR
    sb      $a0, 0($t0)
    jr      $ra
    nop

arc_getchar:
    li      $t0, COM1_LSR
ag_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x01          # DR
    beqz    $t1, ag_wait
    nop
    li      $t0, COM1_RBR
    lbu     $v0, 0($t0)
    jr      $ra
    nop

arc_puts:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0
aps_loop:
    lbu     $a0, 0($s0)
    beqz    $a0, aps_done
    nop
    jal     arc_putchar
    nop
    addiu   $s0, $s0, 1
    b       aps_loop
    nop
aps_done:
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

arc_puthex32:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    li      $s1, 28
aph_loop:
    srlv    $t0, $s0, $s1
    andi    $t0, $t0, 0x0F
    sltiu   $t1, $t0, 10
    bnez    $t1, aph_digit
    nop
    addiu   $t0, $t0, 55            # 'A' - 10
    b       aph_emit
    nop
aph_digit:
    addiu   $t0, $t0, 48            # '0'
aph_emit:
    move    $a0, $t0
    jal     arc_putchar
    nop
    addiu   $s1, $s1, -4
    bgez    $s1, aph_loop
    nop
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

arc_gets:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0                # buf
    addiu   $s1, $a1, -1            # max len
    li      $s2, 0                  # count
ags_loop:
    jal     arc_getchar
    nop
    li      $t0, 0x0D               # CR
    beq     $v0, $t0, ags_done
    nop
    li      $t0, 0x0A               # LF
    beq     $v0, $t0, ags_done
    nop
    li      $t0, 0x08               # BS
    beq     $v0, $t0, ags_bs
    nop
    li      $t0, 0x7F               # DEL
    beq     $v0, $t0, ags_bs
    nop
    beq     $s2, $s1, ags_loop
    nop
    addu    $t0, $s0, $s2
    sb      $v0, 0($t0)
    addiu   $s2, $s2, 1
    move    $a0, $v0
    jal     arc_putchar
    nop
    b       ags_loop
    nop
ags_bs:
    beqz    $s2, ags_loop
    nop
    addiu   $s2, $s2, -1
    li      $a0, 0x08
    jal     arc_putchar
    nop
    li      $a0, 0x20
    jal     arc_putchar
    nop
    li      $a0, 0x08
    jal     arc_putchar
    nop
    b       ags_loop
    nop
ags_done:
    addu    $t0, $s0, $s2
    sb      $zero, 0($t0)
    la      $a0, str_crlf
    jal     arc_puts
    nop
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Simple string compare & ARC> command dispatcher
# ----------------------------------------------------------------------------
arc_streq:
ase_loop:
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, ase_no
    nop
    beqz    $t0, ase_yes
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    b       ase_loop
    nop
ase_yes:
    li      $v0, 1
    jr      $ra
    nop
ase_no:
    li      $v0, 0
    jr      $ra
    nop

arc_exec_cmd:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0

    lbu     $t0, 0($s0)
    beqz    $t0, aec_done
    nop

    move    $a0, $s0
    la      $a1, cmd_help
    jal     arc_streq
    nop
    bnez    $v0, aec_help
    nop

    move    $a0, $s0
    la      $a1, cmd_info
    jal     arc_streq
    nop
    bnez    $v0, aec_info
    nop

    move    $a0, $s0
    la      $a1, cmd_spb
    jal     arc_streq
    nop
    bnez    $v0, aec_spb
    nop

    move    $a0, $s0
    la      $a1, cmd_halt
    jal     arc_streq
    nop
    bnez    $v0, fv_halt
    nop

    move    $a0, $s0
    la      $a1, cmd_reset
    jal     arc_streq
    nop
    bnez    $v0, fv_restart
    nop

    la      $a0, str_unknown
    jal     arc_puts
    nop
    b       aec_done
    nop

aec_help:
    la      $a0, str_help
    jal     arc_puts
    nop
    b       aec_done
    nop

aec_info:
    la      $a0, str_info
    jal     arc_puts
    nop
    b       aec_done
    nop

aec_spb:
    la      $a0, str_spb_sig
    jal     arc_puts
    nop
    li      $t0, ARC_SPB_BASE
    lw      $a0, 0($t0)
    jal     arc_puthex32
    nop
    la      $a0, str_spb_fv
    jal     arc_puts
    nop
    li      $t0, ARC_SPB_BASE
    lw      $a0, 32($t0)
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop

aec_done:
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Read-only strings
# ----------------------------------------------------------------------------
str_banner:
    .asciiz "\r\nClean-Room MIPS Magnum R4000 ARC Firmware v0.1 (Little-Endian)\r\n"
str_rev:
    .asciiz "R4030 Revision: 0x"
str_spb_ok:
    .asciiz "ARC SystemParameterBlock installed at 0x80001000\r\n"
str_prompt:
    .asciiz "ARC> "
str_crlf:
    .asciiz "\r\n"
str_exc:
    .asciiz "\r\nARC TRAP Cause=0x"
str_halting:
    .asciiz "System halted.\r\n"
str_unknown:
    .asciiz "Unknown command. Type 'help'.\r\n"
str_help:
    .asciiz "Commands: help, info, spb, halt, reset\r\n"
str_info:
    .asciiz "Board: MIPS Magnum R4000 (R4030/Jazz, LE) | COM1: NS16550A @ 0xE0006000\r\n"
str_spb_sig:
    .asciiz "SPB Sig=0x"
str_spb_fv:
    .asciiz " FirmwareVector=0x"

cmd_help:
    .asciiz "help"
cmd_info:
    .asciiz "info"
cmd_spb:
    .asciiz "spb"
cmd_halt:
    .asciiz "halt"
cmd_reset:
    .asciiz "reset"
