# ip22_arcs.S: Clean-Room ARCS PROM Monitor for SGI IP22 / IP24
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
.equ ARCS_SCRATCH_VA,    0x88000400
.equ ARCS_CFG_VA,        0x88000F80
.equ ARCS_SPB_VA,        0x88001000
.equ ARCS_RB_VA,         0x88001700
.equ ARCS_DB_VA,         0x88001780
.equ ARCS_FVT_VA,        0x88001800
.equ ARCS_PVT_VA,        0x88001900
.equ ARCS_SYSID_VA,      0x88001980
.equ ARCS_MEMDESC_VA,    0x880019A0
.equ ARCS_COMP_VA,       0x88001A00
.equ ARCS_STRINGS_VA,    0x88001D00
.equ ARCS_ENV_TOP_OFF,   0x2000     # env lives at 0x88000000 + ram_size - 0x2000
.equ ARCS_ENV_CNT_OFF,   0x1400     # big-endian uint32 env entry count offset
.equ ARCS_TRAMP_BASE,    0xBFC01000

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

    # Reset host ARCS state/env and populate cfg block at ARCS_CFG_VA
    li      $t0, ARCS_DOORBELL_INIT
    li      $t1, 1
    sw      $t1, 0($t0)

    # Build SPB, RestartBlock, FVT, PVT, SystemId, Component Tree,
    # MemoryDescriptors, and default ARCS env table in MIPS assembly.
    jal     arcs_init_tables
    nop
    jal     arcs_env_init
    nop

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
    jal     arcs_exec_cmd_asm
    nop
    beqz    $v0, prompt_loop
    nop
    jr      $v0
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

# ======================================================================
# arcs_init_tables: Populate ARCS SPB, RB, FVT, PVT, SystemId,
#                   Component Tree, and MemoryDescriptors in RAM
# Reads host config block at ARCS_CFG_VA (0x88000F80):
#   +0x00: uint32 ram_size
#   +0x04: uint32 ng1_enabled (0 or 1)
#   +0x08: char arcs_sysid[] (NUL-terminated)
# ======================================================================
arcs_init_tables:
    # Zero SPB (0x88001000, 0x500 bytes — preserve stack at 0x88001500..15FF)
    li      $t0, ARCS_SPB_VA
    li      $t1, 0x500
ait_zspb:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -4
    bgtz    $t1, ait_zspb
    nop

    # Zero RB..end of strings (0x88001700, 0x900 bytes)
    li      $t0, ARCS_RB_VA
    li      $t1, 0x900
ait_zrest:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -4
    bgtz    $t1, ait_zrest
    nop

    # Populate ARCS SPB at 0x88001000
    li      $t0, ARCS_SPB_VA
    li      $t1, 0x53435241         # Signature "ARCS"
    sw      $t1, 0x00($t0)
    li      $t1, 0x00000038         # Length
    sw      $t1, 0x04($t0)
    li      $t1, 1                  # Version
    sh      $t1, 0x08($t0)
    li      $t1, 10                 # Revision
    sh      $t1, 0x0A($t0)
    li      $t1, ARCS_RB_VA         # RestartBlock
    sw      $t1, 0x0C($t0)
    li      $t1, ARCS_DB_VA         # DebugBlock
    sw      $t1, 0x10($t0)
    li      $t1, 148                # FirmwareVectorLength (37 * 4)
    sw      $t1, 0x1C($t0)
    li      $t1, ARCS_FVT_VA        # FirmwareVector
    sw      $t1, 0x20($t0)
    li      $t1, 128                # PrivateVectorLength (32 * 4)
    sw      $t1, 0x24($t0)
    li      $t1, ARCS_PVT_VA        # PrivateVector
    sw      $t1, 0x28($t0)

    # Populate RestartBlock at 0x88001700
    li      $t0, ARCS_RB_VA
    li      $t1, 0x42545352         # Signature "RSTB"
    sw      $t1, 0x00($t0)
    li      $t1, 0x00000034         # Length
    sw      $t1, 0x04($t0)
    li      $t1, 1                  # Version
    sh      $t1, 0x08($t0)
    li      $t1, 10                 # Revision
    sh      $t1, 0x0A($t0)

    # Populate 40-entry FirmwareVector table at ARCS_FVT_VA
    li      $t0, ARCS_FVT_VA
    li      $t1, ARCS_TRAMP_BASE
    li      $t2, 40
ait_fvt:
    sw      $t1, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, 16
    addiu   $t2, $t2, -1
    bgtz    $t2, ait_fvt
    nop

    # Populate 32-entry PrivateVector table at ARCS_PVT_VA
    li      $t0, ARCS_PVT_VA
    li      $t1, ARCS_TRAMP_BASE
    addiu   $t1, $t1, 640           # +40 * 16
    li      $t2, 32
ait_pvt:
    sw      $t1, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, 16
    addiu   $t2, $t2, -1
    bgtz    $t2, ait_pvt
    nop

    # Populate SystemId at ARCS_SYSID_VA ("SGI     IP22    ")
    la      $t0, str_sysid
    li      $t1, ARCS_SYSID_VA
    li      $t2, 16
ait_sid:
    lbu     $t3, 0($t0)
    sb      $t3, 0($t1)
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    addiu   $t2, $t2, -1
    bgtz    $t2, ait_sid
    nop

    # Populate Component Tree at ARCS_COMP_VA
    # Copy model arcs_sysid string from ARCS_CFG_VA+0x08 -> ARCS_STRINGS_VA
    li      $t4, ARCS_STRINGS_VA    # destination cursor
    li      $t0, ARCS_CFG_VA
    addiu   $t0, $t0, 0x08          # source
    move    $t5, $zero              # length including NUL
ait_cp_sys:
    lbu     $t3, 0($t0)
    sb      $t3, 0($t4)
    addiu   $t0, $t0, 1
    addiu   $t4, $t4, 1
    addiu   $t5, $t5, 1
    bnez    $t3, ait_cp_sys
    nop

    li      $t0, ARCS_COMP_VA       # System node (offset 0x00)
    sw      $zero, 0x00($t0)        # SystemClass = 0
    sw      $zero, 0x04($t0)
    sw      $t5, 0x1C($t0)          # IdentifierLength
    li      $t1, ARCS_STRINGS_VA
    sw      $t1, 0x20($t0)          # Identifier

    # CPU node (offset 0x40)
    move    $t6, $t4                # cpu_id string start VA
    la      $t1, str_cpu_id
    move    $t5, $zero
ait_cp_cpu:
    lbu     $t3, 0($t1)
    sb      $t3, 0($t4)
    addiu   $t1, $t1, 1
    addiu   $t4, $t4, 1
    addiu   $t5, $t5, 1
    bnez    $t3, ait_cp_cpu
    nop

    li      $t1, 1
    sw      $t1, 0x40($t0)          # ProcessorClass = 1
    sw      $t1, 0x44($t0)          # CentralProcessor = 1
    sw      $t5, 0x5C($t0)
    sw      $t6, 0x60($t0)

    # ICache node (offset 0x80): CacheClass=2, PrimaryICache=3, Key=0x00010502
    li      $t1, 2
    sw      $t1, 0x80($t0)
    li      $t1, 3
    sw      $t1, 0x84($t0)
    li      $t1, 0x00010502
    sw      $t1, 0x90($t0)

    # DCache node (offset 0xC0): CacheClass=2, PrimaryDCache=4, Key=0x00010502
    li      $t1, 2
    sw      $t1, 0xC0($t0)
    li      $t1, 4
    sw      $t1, 0xC4($t0)
    li      $t1, 0x00010502
    sw      $t1, 0xD0($t0)

    # SCache node (offset 0x100): CacheClass=2, SecondaryCache=7, Key=0x00010508
    li      $t1, 2
    sw      $t1, 0x100($t0)
    li      $t1, 7
    sw      $t1, 0x104($t0)
    li      $t1, 0x00010508
    sw      $t1, 0x110($t0)

    # Optional NG1 + Monitor nodes (offsets 0x140, 0x180)
    li      $t1, ARCS_CFG_VA
    lw      $t2, 0x04($t1)          # ng1_enabled
    beqz    $t2, ait_memdesc
    nop

    move    $t6, $t4                # ng1_id string start VA
    la      $t1, str_ng1_id
    move    $t5, $zero
ait_cp_ng1:
    lbu     $t3, 0($t1)
    sb      $t3, 0($t4)
    addiu   $t1, $t1, 1
    addiu   $t4, $t4, 1
    addiu   $t5, $t5, 1
    bnez    $t3, ait_cp_ng1
    nop

    li      $t1, 4                  # ControllerClass
    sw      $t1, 0x140($t0)
    li      $t1, 19                 # DisplayController
    sw      $t1, 0x144($t0)
    li      $t1, 0x06               # Output | ConsoleOut
    sw      $t1, 0x148($t0)
    li      $t1, 1
    sw      $t1, 0x14C($t0)
    sw      $t5, 0x15C($t0)
    sw      $t6, 0x160($t0)

    li      $t1, 5                  # PeripheralClass
    sw      $t1, 0x180($t0)
    li      $t1, 29                 # MonitorPeripheral
    sw      $t1, 0x184($t0)
    li      $t1, 0x06
    sw      $t1, 0x188($t0)

ait_memdesc:
    # Populate MemoryDescriptors at ARCS_MEMDESC_VA
    li      $t0, ARCS_MEMDESC_VA
    li      $t1, 7                  # FirmwarePermanent
    sw      $t1, 0x00($t0)
    li      $t1, 0x08000
    sw      $t1, 0x04($t0)
    li      $t1, 0x00004            # 16 KB
    sw      $t1, 0x08($t0)

    li      $t1, 3                  # FreeMemory
    sw      $t1, 0x10($t0)
    li      $t1, 0x08004
    sw      $t1, 0x14($t0)
    li      $t1, ARCS_CFG_VA
    lw      $t2, 0x00($t1)          # ram_size
    srl     $t2, $t2, 12            # pages
    addiu   $t2, $t2, -6            # reserve bottom 16KB + top 8KB (ARCS env)
    sw      $t2, 0x18($t0)

    jr      $ra
    nop

# Common ARCS Firmware Vector Trampoline Dispatcher
# Called with $t8 = vector index (0..71)
# Fast-path pure-MIPS handlers for non-disk/non-host vectors:
#   FV 9  GetPeer
#   FV 10 GetChild
#   FV 11 GetParent
#   FV 17 GetSystemId
#   FV 18 GetMemoryDescriptor
#   FV 26 GetReadStatus
arcs_fv_dispatch:
    li      $t9, 9
    beq     $t8, $t9, fv_get_peer
    nop
    li      $t9, 10
    beq     $t8, $t9, fv_get_child
    nop
    li      $t9, 11
    beq     $t8, $t9, fv_get_parent
    nop
    li      $t9, 17
    beq     $t8, $t9, fv_get_sysid
    nop
    li      $t9, 18
    beq     $t8, $t9, fv_get_memdesc
    nop
    li      $t9, 26
    beq     $t8, $t9, fv_get_read_status
    nop
    li      $t9, 30
    beq     $t8, $t9, fv_get_env
    nop
    li      $t9, 31
    beq     $t8, $t9, fv_set_env
    nop

fv_retry:
    li      $t9, ARCS_DOORBELL_CALL
    sw      $t8, 0($t9)
    li      $t9, ARCS_DOORBELL_POLL
    lw      $t9, 0($t9)
    bnez    $t9, fv_retry
    nop
    jr      $ra
    nop

fv_get_peer:
    addu    $t8, $a0, $zero         # sign-extend 32->64
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x40          # CPU
    sll     $t9, $t9, 0
    bne     $t8, $t9, fgp_chk_ic
    nop
    li      $t9, ARCS_CFG_VA
    lw      $t9, 0x04($t9)          # ng1_enabled
    beqz    $t9, fv_ret_zero
    nop
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0x140         # CPU -> NG1
    jr      $ra
    nop
fgp_chk_ic:
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x80          # ICache
    sll     $t9, $t9, 0
    bne     $t8, $t9, fgp_chk_dc
    nop
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0xC0          # ICache -> DCache
    jr      $ra
    nop
fgp_chk_dc:
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0xC0          # DCache
    sll     $t9, $t9, 0
    bne     $t8, $t9, fv_ret_zero
    nop
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0x100         # DCache -> SCache
    jr      $ra
    nop

fv_get_child:
    addu    $t8, $a0, $zero         # sign-extend 32->64
    beqz    $t8, fgc_root
    nop
    li      $t9, ARCS_COMP_VA
    sll     $t9, $t9, 0
    bne     $t8, $t9, fgc_chk_cpu
    nop
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0x40          # System -> CPU
    jr      $ra
    nop
fgc_chk_cpu:
    addiu   $t9, $t9, 0x40          # CPU
    sll     $t9, $t9, 0
    bne     $t8, $t9, fgc_chk_ng1
    nop
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0x80          # CPU -> ICache
    jr      $ra
    nop
fgc_chk_ng1:
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x140         # NG1
    sll     $t9, $t9, 0
    bne     $t8, $t9, fv_ret_zero
    nop
    li      $t9, ARCS_CFG_VA
    lw      $t9, 0x04($t9)          # ng1_enabled
    beqz    $t9, fv_ret_zero
    nop
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0x180         # NG1 -> Monitor
    jr      $ra
    nop
fgc_root:
    li      $v0, ARCS_COMP_VA
    jr      $ra
    nop

fv_get_parent:
    addu    $t8, $a0, $zero         # sign-extend 32->64
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x40          # CPU
    sll     $t9, $t9, 0
    beq     $t8, $t9, fgp_ret_sys
    nop
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x140         # NG1
    sll     $t9, $t9, 0
    beq     $t8, $t9, fgp_ret_sys
    nop
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x180         # Monitor
    sll     $t9, $t9, 0
    beq     $t8, $t9, fgp_ret_ng1
    nop
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x80          # ICache
    sll     $t9, $t9, 0
    beq     $t8, $t9, fgp_ret_cpu
    nop
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0xC0          # DCache
    sll     $t9, $t9, 0
    beq     $t8, $t9, fgp_ret_cpu
    nop
    li      $t9, ARCS_COMP_VA
    addiu   $t9, $t9, 0x100         # SCache
    sll     $t9, $t9, 0
    beq     $t8, $t9, fgp_ret_cpu
    nop
    b       fv_ret_zero
    nop
fgp_ret_sys:
    li      $v0, ARCS_COMP_VA
    jr      $ra
    nop
fgp_ret_ng1:
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0x140
    jr      $ra
    nop
fgp_ret_cpu:
    li      $v0, ARCS_COMP_VA
    addiu   $v0, $v0, 0x40
    jr      $ra
    nop

fv_get_sysid:
    li      $v0, ARCS_SYSID_VA
    jr      $ra
    nop

fv_get_memdesc:
    addu    $t8, $a0, $zero         # sign-extend 32->64
    beqz    $t8, fgm_first
    nop
    li      $t9, ARCS_MEMDESC_VA
    sll     $t9, $t9, 0
    bne     $t8, $t9, fv_ret_zero
    nop
    li      $v0, ARCS_MEMDESC_VA
    addiu   $v0, $v0, 0x10
    jr      $ra
    nop
fgm_first:
    li      $v0, ARCS_MEMDESC_VA
    jr      $ra
    nop

fv_get_read_status:
    bnez    $a0, fv_ret_zero
    nop
    li      $t9, SCC_A_CTL
    lbu     $t9, 0($t9)
    andi    $t9, $t9, 0x01
    bnez    $t9, fv_ret_zero
    nop
    li      $v0, 3                  # ARCS_EAGAIN
    jr      $ra
    nop

fv_ret_zero:
    move    $v0, $zero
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
    .asciiz "\r\nSGI IP22/IP24 Clean-Room ARCS PROM\r\nCopyright (c) 2026 Richard Fogle (BSD-3-Clause)\r\n\r\n"
str_prompt:
    .asciiz ">> "
str_sysid:
    .ascii  "SGI     IP22    "
str_cpu_id:
    .asciiz "MIPS-R4400"
str_ng1_id:
    .asciiz "SGI-NG1"

# ======================================================================
# Phase 2 Routines (placed at 0xBFC01600, well clear of 0xBFC01000 table)
#   arcs_env_init     - Populate default ARCS env table at ARCS_ENV_VA
#   arcs_setenv       - Set/update env key ($a0) = val ($a1)
#   fv_get_env        - ARCS FV 30: GetEnvironmentVariable($a0)
#   fv_set_env        - ARCS FV 31: SetEnvironmentVariable($a0, $a1)
#   arcs_exec_cmd_asm - Handle hinv, printenv, setenv, halt, help;
#                       delegate boot commands to ARCS_DOORBELL_CMD.
# ======================================================================
.org 0xBFC01600

# arcs_strcmp($a0, $a1) -> $v0 = 0 if equal, nonzero otherwise
arcs_strcmp:
asc_lp:
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, asc_ne
    nop
    beqz    $t0, asc_eq
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    b       asc_lp
    nop
asc_eq:
    move    $v0, $zero
    jr      $ra
    nop
asc_ne:
    subu    $v0, $t0, $t1
    jr      $ra
    nop

# arcs_strncmp($a0, $a1, $a2) -> $v0 = 0 if first $a2 bytes match
arcs_strncmp:
asn_lp:
    beqz    $a2, asn_eq
    nop
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, asn_ne
    nop
    beqz    $t0, asn_eq
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $a2, $a2, -1
    b       asn_lp
    nop
asn_eq:
    move    $v0, $zero
    jr      $ra
    nop
asn_ne:
    subu    $v0, $t0, $t1
    jr      $ra
    nop

# arcs_strncpy_z($a0=dst, $a1=src, $a2=max_chars_excl_nul)
arcs_strncpy_z:
ascz_lp:
    beqz    $a2, ascz_done
    nop
    lbu     $t0, 0($a1)
    sb      $t0, 0($a0)
    beqz    $t0, ascz_ret
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $a2, $a2, -1
    b       ascz_lp
    nop
ascz_done:
    sb      $zero, 0($a0)
ascz_ret:
    jr      $ra
    nop

# arcs_env_base() -> $v0 = 0x88000000 + ram_size - ARCS_ENV_TOP_OFF
# Placed in top 8 KB of RAM (above stack at ram_size - 0x4000, excluded from
# FreeMemory) to avoid 0x88002000 where NetBSD/sgimips ip2xboot loads.
arcs_env_base:
    li      $t0, ARCS_CFG_VA
    lw      $t1, 0x00($t0)          # ram_size
    li      $v0, 0x88000000
    addu    $v0, $v0, $t1
    addiu   $v0, $v0, -ARCS_ENV_TOP_OFF
    jr      $ra
    nop

# arcs_env_entry_addr($a0=index) -> $v0 = env_base + index * 160
arcs_env_entry_addr:
    li      $t0, ARCS_CFG_VA
    lw      $t1, 0x00($t0)          # ram_size
    li      $v0, 0x88000000
    addu    $v0, $v0, $t1
    addiu   $v0, $v0, -ARCS_ENV_TOP_OFF
    sll     $t0, $a0, 7             # idx * 128
    sll     $t1, $a0, 5             # idx * 32
    addu    $t0, $t0, $t1           # idx * 160
    addu    $v0, $v0, $t0
    jr      $ra
    nop

# arcs_puts_crlf($a0=str) - like prom_puts, expands '\n' to '\r\n'
arcs_puts_crlf:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0
apcl_lp:
    lbu     $a0, 0($s0)
    beqz    $a0, apcl_done
    nop
    li      $t0, 10
    bne     $a0, $t0, apcl_ch
    nop
    li      $a0, 13
    jal     prom_putchar
    nop
    li      $a0, 10
apcl_ch:
    jal     prom_putchar
    nop
    addiu   $s0, $s0, 1
    b       apcl_lp
    nop
apcl_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# arcs_put_uint($a0=value) - print unsigned decimal (0..9999)
arcs_put_uint:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    move    $s1, $zero              # printed-any flag

    # Thousands
    li      $t0, 1000
    move    $t1, $zero
apu_1000:
    sltu    $t2, $s0, $t0
    bnez    $t2, apu_1000_d
    nop
    subu    $s0, $s0, $t0
    addiu   $t1, $t1, 1
    b       apu_1000
    nop
apu_1000_d:
    beqz    $t1, apu_100_init
    nop
    addiu   $a0, $t1, 48
    jal     prom_putchar
    nop
    li      $s1, 1

apu_100_init:
    li      $t0, 100
    move    $t1, $zero
apu_100:
    sltu    $t2, $s0, $t0
    bnez    $t2, apu_100_d
    nop
    subu    $s0, $s0, $t0
    addiu   $t1, $t1, 1
    b       apu_100
    nop
apu_100_d:
    or      $t2, $t1, $s1
    beqz    $t2, apu_10_init
    nop
    addiu   $a0, $t1, 48
    jal     prom_putchar
    nop
    li      $s1, 1

apu_10_init:
    li      $t0, 10
    move    $t1, $zero
apu_10:
    sltu    $t2, $s0, $t0
    bnez    $t2, apu_10_d
    nop
    subu    $s0, $s0, $t0
    addiu   $t1, $t1, 1
    b       apu_10
    nop
apu_10_d:
    or      $t2, $t1, $s1
    beqz    $t2, apu_1
    nop
    addiu   $a0, $t1, 48
    jal     prom_putchar
    nop
apu_1:
    addiu   $a0, $s0, 48
    jal     prom_putchar
    nop

    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# arcs_setenv($a0=key, $a1=val)
arcs_setenv:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    move    $s0, $a0                # key
    move    $s1, $a1                # val
    jal     arcs_env_base
    nop
    lw      $s3, ARCS_ENV_CNT_OFF($v0) # count
    move    $s2, $zero              # i
aset_lp:
    beq     $s2, $s3, aset_new
    nop
    move    $a0, $s2
    jal     arcs_env_entry_addr
    nop
    move    $a0, $v0
    move    $a1, $s0
    jal     arcs_strcmp
    nop
    bnez    $v0, aset_next
    nop
    # Found existing entry at index $s2: overwrite val
    move    $a0, $s2
    jal     arcs_env_entry_addr
    nop
    addiu   $a0, $v0, 32
    move    $a1, $s1
    li      $a2, 127
    jal     arcs_strncpy_z
    nop
    b       aset_done
    nop
aset_next:
    addiu   $s2, $s2, 1
    b       aset_lp
    nop
aset_new:
    li      $t0, 32
    sltu    $t1, $s3, $t0
    beqz    $t1, aset_done
    nop
    move    $a0, $s3
    jal     arcs_env_entry_addr
    nop
    move    $s2, $v0                # entry ptr
    move    $a0, $s2
    move    $a1, $s0
    li      $a2, 31
    jal     arcs_strncpy_z
    nop
    addiu   $a0, $s2, 32
    move    $a1, $s1
    li      $a2, 127
    jal     arcs_strncpy_z
    nop
    addiu   $s3, $s3, 1
    jal     arcs_env_base
    nop
    sw      $s3, ARCS_ENV_CNT_OFF($v0)
aset_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# arcs_env_init: Zero env_base..env_base+0x1404 and load 14 default vars
arcs_env_init:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)

    jal     arcs_env_base
    nop
    move    $t0, $v0
    li      $t1, 0x1404             # 32*160 + 4 bytes
aei_z:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -4
    bgtz    $t1, aei_z
    nop

    la $a0, ek_syspart
    la $a1, ev_part
    jal arcs_setenv
    nop
    la $a0, ek_osloadpart
    la $a1, ev_part
    jal arcs_setenv
    nop
    la $a0, ek_osloader
    la $a1, ev_osloader
    jal arcs_setenv
    nop
    la $a0, ek_osloadfile
    la $a1, ev_osloadfile
    jal arcs_setenv
    nop
    la $a0, ek_conin
    la $a1, ev_serial0
    jal arcs_setenv
    nop
    la $a0, ek_conout
    la $a1, ev_serial0
    jal arcs_setenv
    nop
    la $a0, ek_console
    la $a1, ev_d
    jal arcs_setenv
    nop
    la $a0, ek_dbaud
    la $a1, ev_9600
    jal arcs_setenv
    nop
    la $a0, ek_rbaud
    la $a1, ev_19200
    jal arcs_setenv
    nop
    la $a0, ek_autoload
    la $a1, ev_no
    jal arcs_setenv
    nop
    la $a0, ek_netaddr
    la $a1, ev_netaddr
    jal arcs_setenv
    nop
    la $a0, ek_nogfxkbd
    la $a1, ev_1
    jal arcs_setenv
    nop
    la $a0, ek_eaddr
    la $a1, ev_eaddr
    jal arcs_setenv
    nop
    la $a0, ek_cpufreq
    la $a1, ev_200
    jal arcs_setenv
    nop

    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# FV 30: GetEnvironmentVariable($a0=key) -> $v0 = scratch VA or 0
fv_get_env:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    move    $s0, $a0                # key ptr
    jal     arcs_env_base
    nop
    lw      $s3, ARCS_ENV_CNT_OFF($v0)
    move    $s2, $zero
fge_lp:
    beq     $s2, $s3, fge_miss
    nop
    move    $a0, $s2
    jal     arcs_env_entry_addr
    nop
    move    $s1, $v0                # entry ptr
    move    $a0, $s1
    move    $a1, $s0
    jal     arcs_strcmp
    nop
    bnez    $v0, fge_next
    nop
    # Copy val to ARCS_SCRATCH_VA + (i & 15) * 64
    andi    $t0, $s2, 15
    sll     $t0, $t0, 6
    li      $t1, ARCS_SCRATCH_VA
    addu    $s0, $t1, $t0           # dest VA
    move    $a0, $s0
    addiu   $a1, $s1, 32
    li      $a2, 62
    jal     arcs_strncpy_z
    nop
    move    $v0, $s0
    b       fge_done
    nop
fge_next:
    addiu   $s2, $s2, 1
    b       fge_lp
    nop
fge_miss:
    move    $v0, $zero
fge_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# FV 31: SetEnvironmentVariable($a0=key, $a1=val) -> $v0 = 0
fv_set_env:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    jal     arcs_setenv
    nop
    move    $v0, $zero
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# arcs_exec_cmd_asm($a0=line_va) -> $v0 = boot entry address or 0
arcs_exec_cmd_asm:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0
    lbu     $t0, 0($s0)
    beqz    $t0, aec_ret0
    nop

    # hinv
    move    $a0, $s0
    la      $a1, cmd_hinv
    jal     arcs_strcmp
    nop
    beqz    $v0, aec_hinv
    nop

    # printenv
    move    $a0, $s0
    la      $a1, cmd_printenv
    jal     arcs_strcmp
    nop
    beqz    $v0, aec_printenv
    nop

    # setenv <k> <v>
    move    $a0, $s0
    la      $a1, cmd_setenv
    li      $a2, 7
    jal     arcs_strncmp
    nop
    beqz    $v0, aec_setenv
    nop

    # halt
    move    $a0, $s0
    la      $a1, cmd_halt
    jal     arcs_strcmp
    nop
    beqz    $v0, aec_halt
    nop

    # boot... -> delegate to host ARCS_DOORBELL_CMD (until Phase 2b SCSI/loader)
    move    $a0, $s0
    la      $a1, cmd_boot
    li      $a2, 4
    jal     arcs_strncmp
    nop
    beqz    $v0, aec_boot
    nop

    la      $a0, str_help
    jal     arcs_puts_crlf
    nop
    b       aec_ret0
    nop

aec_hinv:
    la      $a0, str_hinv_sys
    jal     arcs_puts_crlf
    nop
    li      $a0, ARCS_CFG_VA
    addiu   $a0, $a0, 0x38          # model desc
    jal     arcs_puts_crlf
    nop
    la      $a0, str_hinv_mem
    jal     arcs_puts_crlf
    nop
    li      $t0, ARCS_CFG_VA
    lw      $a0, 0x00($t0)          # ram_size
    srl     $a0, $a0, 20            # MB
    jal     arcs_put_uint
    nop
    la      $a0, str_hinv_mb
    jal     arcs_puts_crlf
    nop
    b       aec_ret0
    nop

aec_printenv:
    jal     arcs_env_base
    nop
    lw      $s2, ARCS_ENV_CNT_OFF($v0)
    move    $s1, $zero
apre_lp:
    beq     $s1, $s2, aec_ret0
    nop
    move    $a0, $s1
    jal     arcs_env_entry_addr
    nop
    move    $s0, $v0
    move    $a0, $s0
    jal     arcs_puts_crlf
    nop
    li      $a0, 61                 # '='
    jal     prom_putchar
    nop
    addiu   $a0, $s0, 32
    jal     arcs_puts_crlf
    nop
    li      $a0, 13
    jal     prom_putchar
    nop
    li      $a0, 10
    jal     prom_putchar
    nop
    addiu   $s1, $s1, 1
    b       apre_lp
    nop

aec_setenv:
    addiu   $s1, $s0, 7             # key start
    move    $t0, $s1
ase_find:
    lbu     $t1, 0($t0)
    beqz    $t1, aec_ret0
    nop
    li      $t2, 32                 # ' '
    beq     $t1, $t2, ase_found
    nop
    addiu   $t0, $t0, 1
    b       ase_find
    nop
ase_found:
    sb      $zero, 0($t0)
    move    $a0, $s1
    addiu   $a1, $t0, 1
    jal     arcs_setenv
    nop
    b       aec_ret0
    nop

aec_halt:
    # Delegate halt via doorbell cmd ("halt" would be ignored) -> use FV 3
    li      $t8, 3
    li      $t9, ARCS_DOORBELL_CALL
    sw      $t8, 0($t9)
    b       aec_ret0
    nop

aec_boot:
    li      $t0, ARCS_DOORBELL_CMD
    sw      $s0, 0($t0)
    lw      $v0, 0($t0)
    beqz    $v0, aec_ret0
    nop
    # arcs_boot_buf() switches $sp/$a0/$a1/$a2 and clears $ra for the loaded
    # image, so jump straight to the entry point instead of popping $ra from
    # the new stack.
    jr      $v0
    nop

aec_ret0:
    move    $v0, $zero
aec_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

cmd_hinv:       .asciiz "hinv"
cmd_printenv:   .asciiz "printenv"
cmd_setenv:     .asciiz "setenv "
cmd_halt:       .asciiz "halt"
cmd_boot:       .asciiz "boot"
str_hinv_sys:   .asciiz "System: "
str_hinv_mem:   .asciiz "\nMemory size: "
str_hinv_mb:    .asciiz " Mbytes\n"
str_help:       .asciiz "Commands: boot [path], hinv, printenv, setenv <k> <v>, halt\n"

ek_syspart:     .asciiz "SystemPartition"
ek_osloadpart:  .asciiz "OSLoadPartition"
ek_osloader:    .asciiz "OSLoader"
ek_osloadfile:  .asciiz "OSLoadFilename"
ek_conin:       .asciiz "ConsoleIn"
ek_conout:      .asciiz "ConsoleOut"
ek_console:     .asciiz "console"
ek_dbaud:       .asciiz "dbaud"
ek_rbaud:       .asciiz "rbaud"
ek_autoload:    .asciiz "AutoLoad"
ek_netaddr:     .asciiz "netaddr"
ek_nogfxkbd:    .asciiz "nogfxkbd"
ek_eaddr:       .asciiz "eaddr"
ek_cpufreq:     .asciiz "cpufreq"

ev_part:        .asciiz "scsi(0)disk(1)rdisk(0)partition(0)"
ev_osloader:    .asciiz "netbsd"
ev_osloadfile:  .asciiz "/netbsd"
ev_serial0:     .asciiz "serial(0)"
ev_d:           .asciiz "d"
ev_9600:        .asciiz "9600"
ev_19200:       .asciiz "19200"
ev_no:          .asciiz "No"
ev_netaddr:     .asciiz "10.0.2.15"
ev_1:           .asciiz "1"
ev_eaddr:       .asciiz "08:00:69:12:34:56"
ev_200:         .asciiz "200"
