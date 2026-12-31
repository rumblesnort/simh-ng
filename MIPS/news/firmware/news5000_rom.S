# news5000_rom.S: Clean-room PROM Monitor for Sony NEWS NWS-5000 (Big-Endian)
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
#   [NEWS5000] Sony NEWS NWS-5000 Hardware Architecture (R4400 Big-Endian)
#   [Z8530]    Zilog Z8530/Z85230 ESCC Technical Manual

.equ ESCC_A_CTL,    0xBE950003
.equ ESCC_A_DATA,   0xBE950007
.equ HALT_REG,      0xBFF800FC
.equ HALT_VAL,      0x48414C54
.equ WS_LINEBUF,    0xA0001100
# Clean-Room Firmware HOSTFS MMIO & workspace (PA 0x1FBF0000) [SIMH-HOSTFS]
.equ HOSTFS_BASE,   0xBFBF0000
.equ HOSTFS_MAGIC,  0x48463031
.equ WS_HFS_REQ,    0xA0002000      # 64-byte HOSTFS_REQ (PA 0x00002000)
.equ WS_HFS_NAME,   0xA0002080      # 256-byte READDIR/magic buffer (PA 0x00002080)
.equ WS_HFS_PATH,   0xA0002180      # 256-byte relative path buffer (PA 0x00002180)
.equ WS_HFS_RAW,    0x80100000      # Flat raw binary load address (PA 0x00100000)
.equ WS_HFS_STAGE,  0x80400000      # ELF32 staging buffer (PA 0x00400000)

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

    # Initialize NetBSD/newsmips bootinfo table at PA 0x00000200 (KSEG1 0xA0000200)
    # [NETBSD-NEWS] BTINFO_MAGIC(1), BTINFO_BOOTARG(3), BTINFO_SYSTYPE(5)
    jal     init_btinfo
    nop

    # Stream dynamic clean-room boot banner via BN01 MMIO (PA 0x1FBF0010) [FB-021]
    li      $s0, 0xBFBF0010
    lw      $t0, 0($s0)
    li      $t1, 0x424E3031     # "BN01"
    bne     $t0, $t1, banner_fallback
    nop
    sw      $zero, 4($s0)       # Snapshot live hardware topology & rewind cursor
banner_bn_loop:
    lw      $a0, 8($s0)
    beqz    $a0, banner_bn_done
    nop
    li      $t0, 10
    bne     $a0, $t0, banner_bn_ch
    nop
    li      $a0, 13
    jal     prom_putchar
    nop
    li      $a0, 10
banner_bn_ch:
    jal     prom_putchar
    nop
    b       banner_bn_loop
    nop
banner_bn_done:
    la      $a0, str_banner_ftr
    jal     prom_puts
    nop
    b       prompt_loop
    nop

banner_fallback:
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
    la      $a1, cmd_help
    jal     prom_strcmp
    nop
    beqz    $v0, do_help
    nop
    move    $a0, $s0
    la      $a1, cmd_info
    jal     prom_strcmp
    nop
    beqz    $v0, do_info
    nop
    move    $a0, $s0
    la      $a1, cmd_go
    li      $a2, 3
    jal     prom_strncmp
    nop
    beqz    $v0, do_go
    nop
    move    $a0, $s0
    la      $a1, cmd_ls_host
    li      $a2, 8
    jal     prom_strncmp
    nop
    beqz    $v0, do_ls_host
    nop
    move    $a0, $s0
    la      $a1, cmd_boot_host
    li      $a2, 10
    jal     prom_strncmp
    nop
    beqz    $v0, do_boot_host10
    nop
    move    $a0, $s0
    la      $a1, cmd_bo_host
    li      $a2, 8
    jal     prom_strncmp
    nop
    beqz    $v0, do_boot_host8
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

do_help:
    la      $a0, str_help
    jal     prom_puts
    nop
    b       pe_done
    nop

do_info:
    la      $a0, str_info_mem
    jal     prom_puts
    nop
    li      $t0, 0xBFC20028
    lw      $a0, 0($t0)
    srl     $a0, $a0, 20            # bytes -> MB
    jal     prom_put_uint
    nop
    la      $a0, str_info_mb
    jal     prom_puts
    nop
    li      $t0, 0xBFC20758
    lw      $t1, 0($t0)
    beqz    $t1, di_noxa
    nop
    la      $a0, str_info_xa_on
    b       di_xa_pr
    nop
di_noxa:
    la      $a0, str_info_xa_off
di_xa_pr:
    jal     prom_puts
    nop
    b       pe_done
    nop

init_btinfo:
    li      $t0, 0xA0000200
    li      $t1, 12
    sw      $t1, 0x00($t0)          # BTINFO_MAGIC len
    li      $t1, 1
    sw      $t1, 0x04($t0)          # BTINFO_MAGIC
    li      $t1, 0xB007BABE
    sw      $t1, 0x08($t0)
    li      $t1, 24
    sw      $t1, 0x0C($t0)          # BTINFO_BOOTARG len
    li      $t1, 3
    sw      $t1, 0x10($t0)          # BTINFO_BOOTARG
    sw      $zero, 0x14($t0)        # howto
    li      $t1, 0xBFC20420
    sw      $t1, 0x18($t0)          # bootdev ("scsi(0,0,0)")
    li      $t2, 0xBFC20028
    lw      $t1, 0($t2)
    sw      $t1, 0x1C($t0)          # memsize from _sip+0x28
    li      $t1, 0xBFC20000
    sw      $t1, 0x20($t0)          # sip
    li      $t1, 12
    sw      $t1, 0x24($t0)          # BTINFO_SYSTYPE len
    li      $t1, 5
    sw      $t1, 0x28($t0)          # BTINFO_SYSTYPE
    li      $t1, 2
    sw      $t1, 0x2C($t0)          # NEWS5000
    sw      $zero, 0x30($t0)        # terminator
    sw      $zero, 0x34($t0)
    jr      $ra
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

# ======================================================================
# Clean-Room Firmware HOSTFS: ls host:[path] & boot host:<file> [SIMH-HOSTFS]
# Big-endian 64-bit descriptor word order: high word at +0, low word at +4.
# ======================================================================
prom_put_uint:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    li      $s1, 0
    bnez    $s0, ppu_div
    nop
    li      $a0, 48
    jal     prom_putchar
    nop
    b       ppu_done
    nop
ppu_div:
    li      $t0, 10
    divu    $s0, $t0
    mflo    $s0
    mfhi    $t1
    addiu   $t1, $t1, 48
    addiu   $t2, $sp, 12
    addu    $t2, $t2, $s1
    sb      $t1, 0($t2)
    addiu   $s1, $s1, 1
    bnez    $s0, ppu_div
    nop
ppu_emit:
    addiu   $s1, $s1, -1
    addiu   $t2, $sp, 12
    addu    $t2, $t2, $s1
    lbu     $a0, 0($t2)
    jal     prom_putchar
    nop
    bnez    $s1, ppu_emit
    nop
ppu_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

hfs_copy_relpath:
    li      $t0, WS_HFS_PATH
    li      $t1, 0
nhcr_lp:
    lbu     $t2, 0($a0)
    beqz    $t2, nhcr_end
    nop
    li      $t3, 32
    beq     $t2, $t3, nhcr_end
    nop
    li      $t3, 250
    slt     $t4, $t1, $t3
    beqz    $t4, nhcr_end
    nop
    sb      $t2, 0($t0)
    addiu   $a0, $a0, 1
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    b       nhcr_lp
    nop
nhcr_end:
    sb      $zero, 0($t0)
    jr      $ra
    nop

hfs_zero_req:
    li      $t0, WS_HFS_REQ
    li      $t1, 16
nhzr_lp:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, nhzr_lp
    nop
    jr      $ra
    nop

hfs_call:
    li      $t0, HOSTFS_BASE
    li      $t1, 0x00002000
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)
    li      $t1, 1
    sw      $t1, 12($t0)
    lw      $v0, 12($t0)
    jr      $ra
    nop

do_ls_host:
    addiu   $sp, $sp, -24
    sw      $s1, 0($sp)
    sw      $s2, 4($sp)
    li      $t0, HOSTFS_BASE
    lw      $t1, 0($t0)
    li      $t2, HOSTFS_MAGIC
    bne     $t1, $t2, ndlh_nohost
    nop
    addiu   $a0, $s0, 8
    jal     hfs_copy_relpath
    nop
    li      $s1, 0
ndlh_lp:
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 6                  # HOSTFS_OP_READDIR
    sw      $t1, 0x00($t0)
    sw      $s1, 0x14($t0)          # BE offset.lo
    li      $t1, 0x00002080         # PA(WS_HFS_NAME)
    sw      $t1, 0x1C($t0)          # BE buf_pa.lo
    li      $t1, 255
    sw      $t1, 0x20($t0)
    li      $t1, 0x00002180         # PA(WS_HFS_PATH)
    sw      $t1, 0x2C($t0)          # BE path_pa.lo
    jal     hfs_call
    nop
    bltz    $v0, ndlh_err
    nop
    beqz    $v0, ndlh_done
    nop
    li      $a0, WS_HFS_NAME
    jal     prom_puts
    nop
    li      $t0, WS_HFS_REQ
    lw      $t1, 0x38($t0)          # mode
    lw      $s2, 0x34($t0)          # BE file_size.lo
    li      $t2, 2
    beq     $t1, $t2, ndlh_dir
    nop
    la      $a0, str_hfs_sp2
    jal     prom_puts
    nop
    move    $a0, $s2
    jal     prom_put_uint
    nop
    la      $a0, str_nl
    jal     prom_puts
    nop
    b       ndlh_next
    nop
ndlh_dir:
    la      $a0, str_hfs_slash_nl
    jal     prom_puts
    nop
ndlh_next:
    addiu   $s1, $s1, 1
    b       ndlh_lp
    nop
ndlh_nohost:
    la      $a0, str_hfs_unatt
    jal     prom_puts
    nop
    b       ndlh_done
    nop
ndlh_err:
    la      $a0, str_hfs_err
    jal     prom_puts
    nop
ndlh_done:
    lw      $s1, 0($sp)
    lw      $s2, 4($sp)
    addiu   $sp, $sp, 24
    b       pe_done
    nop

do_boot_host10:
    addiu   $a0, $s0, 10
    b       do_boot_host_go
    nop
do_boot_host8:
    addiu   $a0, $s0, 8
do_boot_host_go:
    addiu   $sp, $sp, -40
    sw      $s1, 0($sp)
    sw      $s2, 4($sp)
    sw      $s3, 8($sp)
    sw      $s4, 12($sp)
    sw      $s5, 16($sp)
    sw      $s6, 20($sp)
    move    $s1, $a0
    li      $t0, HOSTFS_BASE
    lw      $t1, 0($t0)
    li      $t2, HOSTFS_MAGIC
    bne     $t1, $t2, ndbh_nohost
    nop
    move    $a0, $s1
    jal     hfs_copy_relpath
    nop
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 1                  # HOSTFS_OP_OPEN
    sw      $t1, 0x00($t0)
    li      $t1, 0x00002180         # PA(WS_HFS_PATH)
    sw      $t1, 0x2C($t0)          # BE path_pa.lo
    jal     hfs_call
    nop
    bltz    $v0, ndbh_err
    nop
    move    $s1, $v0                # fd
    li      $t0, WS_HFS_REQ
    lw      $s2, 0x34($t0)          # BE file_size.lo
    blez    $s2, ndbh_close_err
    nop
    # Peek first 4 bytes for ELF32 BE magic (0x7F454C46)
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 2                  # HOSTFS_OP_READ
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    li      $t1, 0x00002080
    sw      $t1, 0x1C($t0)          # BE buf_pa.lo
    li      $t1, 4
    sw      $t1, 0x20($t0)
    jal     hfs_call
    nop
    bltz    $v0, ndbh_close_err
    nop
    li      $t0, WS_HFS_NAME
    lw      $t1, 0($t0)
    li      $t2, 0x7F454C46
    beq     $t1, $t2, ndbh_use_stage
    nop
    li      $s3, WS_HFS_RAW
    li      $s6, 0
    b       ndbh_rd_init
    nop
ndbh_use_stage:
    li      $s3, WS_HFS_STAGE
    li      $s6, 1
ndbh_rd_init:
    li      $s4, 0
    li      $t0, 0x1FFFFFFF
    and     $s5, $s3, $t0
ndbh_rd_lp:
    sltu    $t0, $s4, $s2
    beqz    $t0, ndbh_rd_done
    nop
    jal     hfs_zero_req
    nop
    subu    $t1, $s2, $s4
    li      $t2, 32768
    sltu    $t3, $t2, $t1
    beqz    $t3, ndbh_rd_go
    nop
    move    $t1, $t2
ndbh_rd_go:
    li      $t0, WS_HFS_REQ
    li      $t2, 2
    sw      $t2, 0x00($t0)
    sw      $s1, 0x08($t0)
    sw      $s4, 0x14($t0)          # BE offset.lo
    sw      $s5, 0x1C($t0)          # BE buf_pa.lo
    sw      $t1, 0x20($t0)
    jal     hfs_call
    nop
    blez    $v0, ndbh_close_err
    nop
    addu    $s4, $s4, $v0
    addu    $s5, $s5, $v0
    b       ndbh_rd_lp
    nop
ndbh_rd_done:
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     hfs_call
    nop
    beqz    $s6, ndbh_jump_raw
    nop
    # Parse ELF32 BE at WS_HFS_STAGE ($s3)
    lw      $s1, 0x18($s3)          # e_entry
    lw      $t0, 0x1C($s3)          # e_phoff
    lhu     $t1, 0x2A($s3)          # e_phentsize
    lhu     $t2, 0x2C($s3)          # e_phnum
    addu    $t0, $s3, $t0
ndbh_ph_lp:
    beqz    $t2, ndbh_jump_entry
    nop
    lw      $t3, 0x00($t0)
    li      $t4, 1
    bne     $t3, $t4, ndbh_ph_next
    nop
    lw      $t4, 0x04($t0)
    lw      $t5, 0x08($t0)
    lw      $t6, 0x10($t0)
    lw      $t7, 0x14($t0)
    addu    $t4, $s3, $t4
    move    $t8, $t5
    move    $t9, $t6
ndbh_cp_lp:
    beqz    $t9, ndbh_bss_chk
    nop
    lbu     $a0, 0($t4)
    sb      $a0, 0($t8)
    addiu   $t4, $t4, 1
    addiu   $t8, $t8, 1
    addiu   $t9, $t9, -1
    b       ndbh_cp_lp
    nop
ndbh_bss_chk:
    subu    $t9, $t7, $t6
ndbh_bss_lp:
    blez    $t9, ndbh_ph_next
    nop
    sb      $zero, 0($t8)
    addiu   $t8, $t8, 1
    addiu   $t9, $t9, -1
    b       ndbh_bss_lp
    nop
ndbh_ph_next:
    addu    $t0, $t0, $t1
    addiu   $t2, $t2, -1
    b       ndbh_ph_lp
    nop
ndbh_jump_raw:
    move    $s1, $s3
ndbh_jump_entry:
    jalr    $s1
    nop
    b       ndbh_done
    nop
ndbh_close_err:
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     hfs_call
    nop
ndbh_err:
    la      $a0, str_hfs_err
    jal     prom_puts
    nop
    b       ndbh_done
    nop
ndbh_nohost:
    la      $a0, str_hfs_unatt
    jal     prom_puts
    nop
ndbh_done:
    lw      $s1, 0($sp)
    lw      $s2, 4($sp)
    lw      $s3, 8($sp)
    lw      $s4, 12($sp)
    lw      $s5, 16($sp)
    lw      $s6, 20($sp)
    addiu   $sp, $sp, 40
    b       pe_done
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

str_banner:  .asciiz "\nsimh-ng MIPS NEWS-5000 Clean-Room ROM Firmware V1.0\n"
str_banner_ftr: .asciiz "Type 'help' for a list of commands.\n"
str_prompt:  .asciiz "NEWS> "
str_unknown: .asciiz "?Unknown command\n"
cmd_halt:    .asciiz "halt"
cmd_help:    .asciiz "help"
cmd_info:    .asciiz "info"
cmd_go:      .asciiz "go "
cmd_ls_host: .asciiz "ls host:"
cmd_boot_host: .asciiz "boot host:"
cmd_bo_host: .asciiz "bo host:"
str_help:    .asciiz "Commands: help, info, halt, go <hex>, ls host:[path], boot host:<file>\n"
str_info_mem: .asciiz "NEWS-5000 RAM: "
str_info_mb:  .asciiz " MB\n"
str_info_xa_on:  .asciiz "Console/FB: XA enabled\n"
str_info_xa_off: .asciiz "Console/FB: serial (XA disabled)\n"
str_hfs_unatt: .asciiz "?HOSTFS not attached\n"
str_hfs_err:   .asciiz "?HOSTFS error\n"
str_hfs_sp2:   .asciiz "  "
str_nl:        .asciiz "\n"
str_hfs_slash_nl: .asciiz "/\n"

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
.org 0xBFC20470
    .asciiz "xa"
.org 0xBFC20480
    .asciiz "kb"
.org 0xBFC20490
    .asciiz "ms"
.org 0xBFC204A0
    .asciiz "bitmap"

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
    .word   0xBFC20800          # +0x58: next -> xa
.org 0xBFC20780
    .word   0x00000000          # +0x00
.org 0xBFC20794
    .word   0xBE000000          # +0x14: base address

# apdev[5]: xa -> apctl[5] (0xB4900000; xafb adds +0x3000 -> 0xB4903000)
.org 0xBFC20800
    .word   0xBFC20470          # +0x00: name -> "xa"
.org 0xBFC20854
    .word   0xBFC20880          # +0x54: ctl
    .word   0xBFC20900          # +0x58: next -> kb
.org 0xBFC20880
    .word   0x00000000          # +0x00
.org 0xBFC20894
    .word   0xB4900000          # +0x14: base address

# apdev[6]: kb -> apctl[6] (0xBF900000)
.org 0xBFC20900
    .word   0xBFC20480          # +0x00: name -> "kb"
.org 0xBFC20954
    .word   0xBFC20980          # +0x54: ctl
    .word   0xBFC20A00          # +0x58: next -> ms
.org 0xBFC20980
    .word   0x00000000          # +0x00
.org 0xBFC20994
    .word   0xBF900000          # +0x14: base address

# apdev[7]: ms -> apctl[7] (0xBF900100)
.org 0xBFC20A00
    .word   0xBFC20490          # +0x00: name -> "ms"
.org 0xBFC20A54
    .word   0xBFC20A80          # +0x54: ctl
    .word   0xBFC20B00          # +0x58: next -> bitmap
.org 0xBFC20A80
    .word   0x00000000          # +0x00
.org 0xBFC20A94
    .word   0xBF900100          # +0x14: base address

# apdev[8]: bitmap -> apctl[8] (0xB4900000) for NEWS-OS 4.2.1R fb_register()
# [NEWSOS421] fb_register searches apdev for "bitmap" and reads
#   ctl->devspec (+0x28): unit (+0x00) and drvname_ptr (+0x1C -> "xa")
# so slot 0 is matched to xa0 instead of leaving slot 0 NULL in fbprobe().
.org 0xBFC20B00
    .word   0xBFC204A0          # +0x00: name -> "bitmap"
.org 0xBFC20B54
    .word   0xBFC20B80          # +0x54: ctl
    .word   0x00000000          # +0x58: next (end of list)
.org 0xBFC20B80
    .word   0x00000000          # +0x00
.org 0xBFC20B94
    .word   0xB4900000          # +0x14: base address
.org 0xBFC20BA8
    .word   0xBFC20BC0          # +0x28: devspec
.org 0xBFC20BC0
    .word   0x00000000          # +0x00: unit 0
.org 0xBFC20BDC
    .word   0xBFC20BE0          # +0x1C: pointer to driver name string pointer
.org 0xBFC20BE0
    .word   0xBFC20470          # -> "xa"

