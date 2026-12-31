# ip22_arcs.S: Clean-Room ARCS PROM Monitor for SGI IP22 / IP24
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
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
#   [SGI-ARCS]   Silicon Graphics, Inc., ARCS Firmware Specification
#   [Z8530]      Zilog Z8530 SCC Technical Manual
#   [NETBSD-SGI] NetBSD 11.1/sgimips (arcbios.h) - factual SPB/FV ABI

.equ SCC_A_CTL,         0xBFBD983B
.equ SCC_A_DATA,        0xBFBD983F
.equ ARCS_DOORBELL_INIT, 0xBFBF8000
.equ ARCS_DOORBELL_CALL, 0xBFBF8004
.equ ARCS_DOORBELL_CMD,  0xBFBF8008
.equ ARCS_DOORBELL_POLL, 0xBFBF800C
.equ ARCS_LINEBUF,       0xA8001600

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
    li      $sp, 0x880015F0

    # Initialize clean-room ARCS SPB, FirmwareVector, Component Tree, NVRAM
    li      $t0, ARCS_DOORBELL_INIT
    li      $t1, 1
    sw      $t1, 0($t0)

    la      $a0, str_banner
    jal     prom_puts
    nop

prompt_loop:
    la      $a0, str_prompt
    jal     prom_puts
    nop
    li      $a0, ARCS_LINEBUF
    li      $a1, 128
    jal     prom_gets
    nop
    li      $a0, ARCS_LINEBUF
    li      $t0, ARCS_DOORBELL_CMD
    sw      $a0, 0($t0)
    lw      $t1, 0($t0)
    beqz    $t1, prompt_loop
    nop
    jr      $t1
    nop

exc_halt:
    b       exc_halt
    nop

prom_putchar:
    li      $t0, SCC_A_CTL
pc_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x04
    beqz    $t1, pc_wait
    nop
    li      $t0, SCC_A_DATA
    sb      $a0, 0($t0)
    jr      $ra
    nop

prom_getchar:
    li      $t0, SCC_A_CTL
pg_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x01
    beqz    $t1, pg_wait
    nop
    li      $t0, SCC_A_DATA
    lbu     $v0, 0($t0)
    jr      $ra
    nop

prom_puts:
    move    $t2, $a0
    move    $t3, $ra
ps_loop:
    lbu     $a0, 0($t2)
    beqz    $a0, ps_done
    nop
    jal     prom_putchar
    nop
    addiu   $t2, $t2, 1
    b       ps_loop
    nop
ps_done:
    move    $ra, $t3
    jr      $ra
    nop

prom_gets:
    move    $t4, $a0
    move    $t5, $a1
    move    $t6, $zero
    move    $t7, $ra
pgs_loop:
    jal     prom_getchar
    nop
    li      $t0, 0x0D
    beq     $v0, $t0, pgs_cr
    nop
    li      $t0, 0x0A
    beq     $v0, $t0, pgs_cr
    nop
    li      $t0, 0x08
    beq     $v0, $t0, pgs_bs
    nop
    li      $t0, 0x7F
    beq     $v0, $t0, pgs_bs
    nop
    addiu   $t0, $t5, -1
    bge     $t6, $t0, pgs_loop
    nop
    addu    $t0, $t4, $t6
    sb      $v0, 0($t0)
    addiu   $t6, $t6, 1
    move    $a0, $v0
    jal     prom_putchar
    nop
    b       pgs_loop
    nop
pgs_bs:
    beqz    $t6, pgs_loop
    nop
    addiu   $t6, $t6, -1
    li      $a0, 0x08
    jal     prom_putchar
    nop
    li      $a0, 0x20
    jal     prom_putchar
    nop
    li      $a0, 0x08
    jal     prom_putchar
    nop
    b       pgs_loop
    nop
pgs_cr:
    addu    $t0, $t4, $t6
    sb      $zero, 0($t0)
    li      $a0, 0x0D
    jal     prom_putchar
    nop
    li      $a0, 0x0A
    jal     prom_putchar
    nop
    move    $ra, $t7
    jr      $ra
    nop

# Common ARCS Firmware Vector Trampoline Dispatcher
# Called with $t8 = vector index (0..38)
arcs_fv_dispatch:
fv_retry:
    li      $t9, ARCS_DOORBELL_CALL
    sw      $t8, 0($t9)
    li      $t9, ARCS_DOORBELL_POLL
    lw      $t9, 0($t9)
    bnez    $t9, fv_retry
    nop
    jr      $ra
    nop

.org 0xBFC01000
# 40 Firmware Vector Trampoline Slots (16 bytes each: 0xBFC01000 + i*16)
    li $t8, 0
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 1
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 2
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 3
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 4
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 5
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 6
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 7
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 8
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 9
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 10
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 11
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 12
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 13
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 14
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 15
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 16
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 17
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 18
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 19
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 20
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 21
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 22
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 23
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 24
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 25
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 26
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 27
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 28
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 29
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 30
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 31
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 32
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 33
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 34
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 35
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 36
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 37
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 38
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 39
    j arcs_fv_dispatch
    nop
    nop
# 32 Private Vector Trampoline Slots (indices 40..71, 0xBFC01280 + (i-40)*16)
    li $t8, 40
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 41
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 42
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 43
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 44
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 45
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 46
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 47
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 48
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 49
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 50
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 51
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 52
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 53
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 54
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 55
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 56
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 57
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 58
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 59
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 60
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 61
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 62
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 63
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 64
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 65
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 66
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 67
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 68
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 69
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 70
    j arcs_fv_dispatch
    nop
    nop
    li $t8, 71
    j arcs_fv_dispatch
    nop
    nop

str_banner:
    .asciiz "\r\nSGI IP22/IP24 Clean-Room ARCS PROM\r\nCopyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng) (BSD-3-Clause)\r\n\r\n"
str_prompt:
    .asciiz ">> "
