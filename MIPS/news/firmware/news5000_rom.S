# news5000_rom.S: Clean-room PROM Monitor for Sony NEWS NWS-5000 (Big-Endian)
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
#   [NEWS5000] Sony NEWS NWS-5000 Hardware Architecture (R4400 Big-Endian)
#   [Z8530]    Zilog Z8530/Z85230 ESCC Technical Manual

.equ ESCC_A_CTL,    0xBE950003
.equ ESCC_A_DATA,   0xBE950007
.equ HALT_REG,      0xBFF800FC
.equ HALT_VAL,      0x48414C54
.equ WS_LINEBUF,    0xA0001100

.org 0xBFC00000
_reset:
    j       reset_entry
    nop

.org 0xBFC00200
_vec_tlb:
    j       exc_halt
    nop

.org 0xBFC00280
_vec_xtlb:
    j       exc_halt
    nop

.org 0xBFC00380
_vec_gen:
    j       exc_halt
    nop

reset_entry:
    li      $t0, 0x30400000
    mtc0    $t0, $status
    mtc0    $zero, $cause
    li      $sp, 0x8000FFF0

    la      $a0, str_banner
    jal     prom_puts
    nop

prompt_loop:
    la      $a0, str_prompt
    jal     prom_puts
    nop
    li      $a0, WS_LINEBUF
    li      $a1, 128
    jal     prom_gets
    nop
    li      $a0, WS_LINEBUF
    jal     prom_exec
    nop
    b       prompt_loop
    nop

exc_halt:
    li      $t0, HALT_REG
    li      $t1, HALT_VAL
    sw      $t1, 0($t0)
    b       exc_halt
    nop

prom_putchar:
    li      $t0, ESCC_A_CTL
pc_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x04
    beqz    $t1, pc_wait
    nop
    li      $t0, ESCC_A_DATA
    sb      $a0, 0($t0)
    jr      $ra
    nop

prom_getchar:
    li      $t0, ESCC_A_CTL
gc_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x01
    beqz    $t1, gc_wait
    nop
    li      $t0, ESCC_A_DATA
    lbu     $v0, 0($t0)
    jr      $ra
    nop

prom_puts:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0
ps_lp:
    lbu     $a0, 0($s0)
    beqz    $a0, ps_done
    nop
    li      $t0, 10
    bne     $a0, $t0, ps_ch
    nop
    li      $a0, 13
    jal     prom_putchar
    nop
    li      $a0, 10
ps_ch:
    jal     prom_putchar
    nop
    addiu   $s0, $s0, 1
    b       ps_lp
    nop
ps_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

prom_gets:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0
    move    $s1, $a1
    li      $s2, 0
gs_lp:
    jal     prom_getchar
    nop
    li      $t0, 13
    beq     $v0, $t0, gs_eol
    li      $t0, 10
    beq     $v0, $t0, gs_eol
    nop
    addiu   $t0, $s1, -1
    bge     $s2, $t0, gs_lp
    nop
    addu    $t0, $s0, $s2
    sb      $v0, 0($t0)
    addiu   $s2, $s2, 1
    move    $a0, $v0
    jal     prom_putchar
    nop
    b       gs_lp
    nop
gs_eol:
    addu    $t0, $s0, $s2
    sb      $zero, 0($t0)
    li      $a0, 13
    jal     prom_putchar
    nop
    li      $a0, 10
    jal     prom_putchar
    nop
    move    $v0, $s2
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

prom_exec:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0
    lbu     $t0, 0($s0)
    beqz    $t0, pe_done
    nop
    la      $a1, cmd_halt
    jal     prom_strcmp
    nop
    beqz    $v0, do_halt
    nop
    move    $a0, $s0
    la      $a1, cmd_go
    li      $a2, 3
    jal     prom_strncmp
    nop
    beqz    $v0, do_go
    nop
    la      $a0, str_unknown
    jal     prom_puts
    nop
    b       pe_done
    nop

do_halt:
    li      $t0, HALT_REG
    li      $t1, HALT_VAL
    sw      $t1, 0($t0)
    b       pe_done
    nop

do_go:
    addiu   $t0, $s0, 3
    li      $t1, 0
go_lp:
    lbu     $t2, 0($t0)
    beqz    $t2, go_jmp
    nop
    li      $t3, 48
    blt     $t2, $t3, go_jmp
    li      $t3, 57
    ble     $t2, $t3, go_dig
    nop
    ori     $t2, $t2, 0x20
    addiu   $t2, $t2, -87
    b       go_acc
    nop
go_dig:
    addiu   $t2, $t2, -48
go_acc:
    sll     $t1, $t1, 4
    or      $t1, $t1, $t2
    addiu   $t0, $t0, 1
    b       go_lp
    nop
go_jmp:
    jalr    $t1
    nop

pe_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

prom_strcmp:
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, sc_diff
    nop
    beqz    $t0, sc_eq
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    b       prom_strcmp
    nop
sc_diff:
    subu    $v0, $t0, $t1
    jr      $ra
    nop
sc_eq:
    li      $v0, 0
    jr      $ra
    nop

prom_strncmp:
    beqz    $a2, sn_eq
    nop
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, sn_diff
    nop
    beqz    $t0, sn_eq
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $a2, $a2, -1
    b       prom_strncmp
    nop
sn_diff:
    subu    $v0, $t0, $t1
    jr      $ra
    nop
sn_eq:
    li      $v0, 0
    jr      $ra
    nop

str_banner:  .asciiz "\nNEWS-5000 Clean-Room PROM V1.0\n"
str_prompt:  .asciiz "NEWS> "
str_unknown: .asciiz "?Unknown command\n"
cmd_halt:    .asciiz "halt"
cmd_go:      .asciiz "go "

# ======================================================================
# APbus ROM Device Table (PA 0x1FC20000 / KSEG1 0xBFC20000)
# Moved from C news5000_build_tables() in MIPS/news/news5000_io.c.
# Reference: NetBSD/newsmips apbus.h / apdev layout.
# ======================================================================

.org 0xBFC20000
_sip:
    .word   0x00000000          # +0x00
    .word   0xBFC20500          # +0x04: apcall vector
    .word   0x00000000          # +0x08
    .word   0x00000000          # +0x0C
    .word   0x00000000          # +0x10
    .word   0xBFC20100          # +0x14: apdev_head
    .word   0x00000000          # +0x18
    .word   0x00000000          # +0x1C
    .word   0x00000000          # +0x20
    .word   0x00000000          # +0x24
    .word   0x04000000          # +0x28: default memsize (64MB, patched by C for host SET CPU)
    .word   0x00010000          # +0x2C: reserved top-of-RAM (64KB)
    .word   0x03FF0000          # +0x30: avail memsize (memsize - reserved)

# apdev[0]: esccf -> apctl[0] (0xBE900000)
.org 0xBFC20100
    .word   0xBFC20400          # +0x00: name -> "esccf"
.org 0xBFC20154
    .word   0xBFC20180          # +0x54: ctl
    .word   0xBFC20200          # +0x58: next
.org 0xBFC20180
    .word   0x00000000          # +0x00
.org 0xBFC20194
    .word   0xBE900000          # +0x14: base address

# apdev[1]: clock -> apctl[1] (0xBF201FE0)
.org 0xBFC20200
    .word   0xBFC20410          # +0x00: name -> "clock"
.org 0xBFC20254
    .word   0xBFC20280          # +0x54: ctl
    .word   0xBFC20300          # +0x58: next
.org 0xBFC20280
    .word   0x00000000          # +0x00
.org 0xBFC20294
    .word   0xBF201FE0          # +0x14: base address

# apdev[2]: dmac3 -> apctl[2] (0xBE400000)
.org 0xBFC20300
    .word   0xBFC20430          # +0x00: name -> "dmac3"
.org 0xBFC20354
    .word   0xBFC20380          # +0x54: ctl
    .word   0xBFC20600          # +0x58: next
.org 0xBFC20380
    .word   0x00000000          # +0x00
.org 0xBFC20394
    .word   0xBE400000          # +0x14: base address

# APbus device name strings
.org 0xBFC20400
    .asciiz "esccf"
.org 0xBFC20410
    .asciiz "clock"
.org 0xBFC20420
    .asciiz "scsi(0,0,0)"
.org 0xBFC20430
    .asciiz "dmac3"
.org 0xBFC20440
    .asciiz "spifi"
.org 0xBFC20450
    .asciiz "sonic"
.org 0xBFC20460
    .asciiz "scsi(0,6,0)"

# APcall entry at 0xBFC20500
# ABI: $a0 = cmd, $a1 = fd, $a2 = buf, $a3 = count
#   cmd 3 (APCALL_READ):  read count bytes from ESCC into buf
#   cmd 4 (APCALL_WRITE): write count bytes from buf to ESCC
.org 0xBFC20500
apcall_stub:
    li      $t0, 4
    beq     $a0, $t0, apcall_write
    nop
    li      $t0, 3
    beq     $a0, $t0, apcall_read
    nop
    jr      $ra
    addu    $v0, $zero, $zero

apcall_write:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a2
    move    $s1, $a3
    li      $s2, 0
apw_lp:
    beq     $s2, $s1, apw_done
    nop
    addu    $t0, $s0, $s2
    lbu     $a0, 0($t0)
    jal     prom_putchar
    nop
    addiu   $s2, $s2, 1
    b       apw_lp
    nop
apw_done:
    move    $v0, $s2
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

apcall_read:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a2
    move    $s1, $a3
    li      $s2, 0
apr_lp:
    beq     $s2, $s1, apr_done
    nop
    jal     prom_getchar
    nop
    addu    $t0, $s0, $s2
    sb      $v0, 0($t0)
    addiu   $s2, $s2, 1
    b       apr_lp
    nop
apr_done:
    move    $v0, $s2
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# apdev[3]: spifi -> apctl[3] (0xBE800000)
.org 0xBFC20600
    .word   0xBFC20440          # +0x00: name -> "spifi"
.org 0xBFC20654
    .word   0xBFC20680          # +0x54: ctl
    .word   0xBFC20700          # +0x58: next
.org 0xBFC20680
    .word   0x00000000          # +0x00
.org 0xBFC20694
    .word   0xBE800000          # +0x14: base address

# apdev[4]: sonic -> apctl[4] (0xBE000000)
.org 0xBFC20700
    .word   0xBFC20450          # +0x00: name -> "sonic"
.org 0xBFC20754
    .word   0xBFC20780          # +0x54: ctl
    .word   0x00000000          # +0x58: next (end of list)
.org 0xBFC20780
    .word   0x00000000          # +0x00
.org 0xBFC20794
    .word   0xBE000000          # +0x14: base address

