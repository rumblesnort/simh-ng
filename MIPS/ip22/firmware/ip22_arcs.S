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
.equ ARCS_FD_OFF,        0x1500     # 16 x 32-byte BE ARCS FD slots
.equ ARCS_TRAMP_BASE,    0xBFC01000
.equ SCSI0_ASR,          0xBFBC0003
.equ SCSI0_REG_PTR,      0xBFBC0003
.equ SCSI0_DATA,         0xBFBC0007
.equ SCSI0_DMA_NBDP,     0xBFB90004
.equ SCSI0_DMA_CTRL,     0xBFB91004
.equ WDSC_DESC_VA,       0xA8000F40
.equ ARCS_VH_BUF_VA,     0xA8000000
.equ ARCS_STAGE_VA,      0x89000000
.equ ARCS_ARGV_VA,       0x88000800
# Clean-Room Firmware HOSTFS MMIO & workspace (PA 0x1FBF0000) [SIMH-HOSTFS]
.equ HOSTFS_BASE,        0xBFBF0000
.equ HOSTFS_MAGIC,       0x48463031
.equ HFS_REQ_VA,         0xA8000A00      # 64-byte HOSTFS_REQ (PA 0x08000A00)
.equ HFS_NAME_VA,        0xA8000A80      # 256-byte READDIR/magic buffer (PA 0x08000A80)
.equ HFS_PATH_VA,        0xA8000B80      # 256-byte relative path buffer (PA 0x08000B80)
.equ HFS_RAW_VA,         0x88100000      # Flat raw binary load address (PA 0x08100000)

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
#   FV 21 GetRelativeTime
#   FV 23 Open (serial/console fast-path)
#   FV 24 Close (non-mem_buf FDs; mem_buf falls through to fv_retry)
#   FV 25 Read (fd 0 serial console fast-path)
#   FV 26 GetReadStatus
#   FV 27 Write (fd 1/2 serial console)
#   FV 28 Seek
#   FV 30 GetEnvironmentVariable
#   FV 31 SetEnvironmentVariable
#   FV 32 GetFileInformation
#   FV 34 FlushAllCaches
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
    li      $t9, 21
    beq     $t8, $t9, fv_get_rel_time
    nop
    li      $t9, 23
    beq     $t8, $t9, fv_open_fast
    nop
    li      $t9, 24
    beq     $t8, $t9, fv_close_fast
    nop
    li      $t9, 25
    beq     $t8, $t9, fv_read_fast
    nop
    li      $t9, 26
    beq     $t8, $t9, fv_get_read_status
    nop
    li      $t9, 27
    beq     $t8, $t9, fv_write
    nop
    li      $t9, 28
    beq     $t8, $t9, fv_seek
    nop
    li      $t9, 30
    beq     $t8, $t9, fv_get_env
    nop
    li      $t9, 31
    beq     $t8, $t9, fv_set_env
    nop
    li      $t9, 32
    beq     $t8, $t9, fv_get_file_info
    nop
    li      $t9, 34
    beq     $t8, $t9, fv_flush_all_caches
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

    # ls host:[subpath] -> Clean-Room Firmware HOSTFS [SIMH-HOSTFS]
    move    $a0, $s0
    la      $a1, cmd_ls_host
    li      $a2, 8
    jal     arcs_strncmp
    nop
    beqz    $v0, aec_ls_host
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

aec_ls_host:
    addiu   $a0, $s0, 8
    jal     arcs_hostfs_ls
    nop
    b       aec_ret0
    nop

aec_boot:
    # Fast-path: for bare "boot", try loading ELF32 "ip2xboot" from SCSI0
    # target 4 (CD-ROM) or target 1 (disk) Volume Header directly in MIPS
    # assembly via polled WD33C93B + HPC3 DMA. For explicit vh_arg0_cd4 /
    # vh_arg0_dk1 commands, dispatch straight to arcs_vh_boot_asm. Fall
    # through to host doorbell for EFS/XFS (/unix), ECOFF (sashARCS), or
    # other explicit boot arguments.
    lbu     $t0, 4($s0)
    bnez    $t0, aec_boot_explicit
    nop
    li      $a0, 4
    la      $a1, vh_name_ip2xboot
    jal     arcs_vh_boot_asm
    nop
    li      $a0, 1
    la      $a1, vh_name_ip2xboot
    jal     arcs_vh_boot_asm
    nop
    b       aec_boot_host
    nop

aec_boot_explicit:
    addiu   $s1, $s0, 4
abe_skip_sp:
    lbu     $t0, 0($s1)
    li      $t1, 32                 # ' '
    bne     $t0, $t1, abe_chk
    nop
    addiu   $s1, $s1, 1
    b       abe_skip_sp
    nop
abe_chk:
    # boot host:<file> -> Clean-Room Firmware HOSTFS [SIMH-HOSTFS]
    move    $a0, $s1
    la      $a1, str_host_pfx
    li      $a2, 5
    jal     arcs_strncmp
    nop
    bnez    $v0, abe_chk_vh
    nop
    addiu   $a0, $s1, 5
    jal     arcs_hostfs_boot
    nop
    b       aec_ret0
    nop
abe_chk_vh:
    move    $a0, $s1
    la      $a1, vh_arg0_cd4
    jal     arcs_strcmp
    nop
    bnez    $v0, abe_chk_dk1
    nop
    li      $a0, 4
    la      $a1, vh_name_ip2xboot
    jal     arcs_vh_boot_asm
    nop
    b       aec_boot_host
    nop
abe_chk_dk1:
    move    $a0, $s1
    la      $a1, vh_arg0_dk1
    jal     arcs_strcmp
    nop
    bnez    $v0, aec_boot_host
    nop
    li      $a0, 1
    la      $a1, vh_name_ip2xboot
    jal     arcs_vh_boot_asm
    nop

aec_boot_host:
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
cmd_ls_host:    .asciiz "ls host:"
str_host_pfx:   .asciiz "host:"
str_hfs_unatt:  .asciiz "?HOSTFS not attached\n"
str_hfs_err:    .asciiz "?HOSTFS error\n"
str_hfs_sp2:    .asciiz "  "
str_hfs_nl:     .asciiz "\n"
str_hfs_dir:    .asciiz "/\n"
str_hinv_sys:   .asciiz "System: "
str_hinv_mem:   .asciiz "\nMemory size: "
str_hinv_mb:    .asciiz " Mbytes\n"
str_help:       .asciiz "Commands: boot [path|host:<file>], ls host:[path], hinv, printenv, setenv <k> <v>, halt\n"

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

# ======================================================================
# Phase 2b Routines (placed at 0xBFC02200)
#   wdsc_read_sectors($a0=target, $a1=lba, $a2=nsects, $a3=dst_va) -> $v0=0/-1
#   arcs_vh_find($a0=target, $a1=fname_va, $a2=lbn_out, $a3=sz_out) -> $v0=1/0
#   arcs_elf32_load($a0=buf_va, $a1=buf_sz) -> $v0=entry_va/0
#
# Clean-Room Sources Cited:
#   [WD33C93B]   Western Digital WD33C93B Data Sheet (ASR/DATA/READ(10))
#   [SGI-HPC3]   SGI HPC3 Specification (SCSI0 DMA descriptor chain)
#   [SGI-ARCS]   SGI ARCS / Volume Header (0x0BE5A941) specification
# ======================================================================
.org 0xBFC02200

# wdsc_reg_write($a0=reg_idx, $a1=val)
wdsc_reg_write:
    li      $t0, SCSI0_REG_PTR
    sb      $a0, 0($t0)
    li      $t0, SCSI0_DATA
    sb      $a1, 0($t0)
    jr      $ra
    nop

# wdsc_reg_read($a0=reg_idx) -> $v0=val
wdsc_reg_read:
    li      $t0, SCSI0_REG_PTR
    sb      $a0, 0($t0)
    li      $t0, SCSI0_DATA
    lbu     $v0, 0($t0)
    jr      $ra
    nop

# wdsc_read_sectors($a0=target, $a1=lba, $a2=nsects, $a3=dst_va) -> $v0=0/-1
# Reads 512-byte sectors using WD33C93B Select-and-Transfer (0x09) + HPC3 DMA.
# Automatically chunks transfers into <= 16 sectors (8 KB) per descriptor.
wdsc_read_sectors:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    move    $s0, $a0                # target ID (0..6)
    move    $s1, $a1                # current LBA
    move    $s2, $a2                # remaining sectors
    move    $s3, $a3                # destination VA

wrs_loop:
    beqz    $s2, wrs_ok
    nop
    # chunk = min(nsects, 16)
    li      $s4, 16
    sltu    $t0, $s2, $s4
    beqz    $t0, wrs_chunk_ok
    nop
    move    $s4, $s2
wrs_chunk_ok:
    sll     $s5, $s4, 9             # nbytes = chunk * 512

    # Build 12-byte HPC3 DMA descriptor at WDSC_DESC_VA
    li      $t0, WDSC_DESC_VA
    li      $t1, 0x1FFFFFFF
    and     $t2, $s3, $t1           # cbp = physical dst_va
    sw      $t2, 0x00($t0)
    lui     $t3, 0x8000             # EOX
    or      $t3, $t3, $s5           # EOX | nbytes
    sw      $t3, 0x04($t0)
    sw      $zero, 0x08($t0)        # nbdp = 0

    # Program HPC3 SCSI0 DMA NBDP and CTRL (ACTIVE | ENABLE | DIR_TO_MEM)
    and     $t2, $t0, $t1
    li      $t3, SCSI0_DMA_NBDP
    sw      $t2, 0($t3)
    li      $t3, SCSI0_DMA_CTRL
    li      $t2, 0x94
    sw      $t2, 0($t3)

    # Clear any stale pending WD33C93B IRQ
    li      $a0, 0x17               # WD_SCSI_STATUS
    jal     wdsc_reg_read
    nop

    # Program WD33C93B CONTROL (DMA=0x80) & TIMEOUT (0x80)
    li      $a0, 0x01
    li      $a1, 0x80
    jal     wdsc_reg_write
    nop
    li      $a0, 0x02
    li      $a1, 0x80
    jal     wdsc_reg_write
    nop

    # Build READ(10) CDB in regs 0x03..0x0C
    li      $a0, 0x03
    li      $a1, 0x28               # READ(10)
    jal     wdsc_reg_write
    nop
    li      $a0, 0x04
    li      $a1, 0
    jal     wdsc_reg_write
    nop
    li      $a0, 0x05
    srl     $a1, $s1, 24
    andi    $a1, $a1, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x06
    srl     $a1, $s1, 16
    andi    $a1, $a1, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x07
    srl     $a1, $s1, 8
    andi    $a1, $a1, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x08
    andi    $a1, $s1, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x09
    li      $a1, 0
    jal     wdsc_reg_write
    nop
    li      $a0, 0x0A
    srl     $a1, $s4, 8
    andi    $a1, $a1, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x0B
    andi    $a1, $s4, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x0C
    li      $a1, 0
    jal     wdsc_reg_write
    nop

    # TARGET_LUN=0, COMMAND_PHASE=0
    li      $a0, 0x0F
    li      $a1, 0
    jal     wdsc_reg_write
    nop
    li      $a0, 0x10
    li      $a1, 0
    jal     wdsc_reg_write
    nop

    # Transfer count (regs 0x12..0x14)
    li      $a0, 0x12
    srl     $a1, $s5, 16
    andi    $a1, $a1, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x13
    srl     $a1, $s5, 8
    andi    $a1, $a1, 0xFF
    jal     wdsc_reg_write
    nop
    li      $a0, 0x14
    andi    $a1, $s5, 0xFF
    jal     wdsc_reg_write
    nop

    # DEST_ID = target, COMMAND = WD_CMD_SEL_NO_ATN (0x09)
    li      $a0, 0x15
    move    $a1, $s0
    jal     wdsc_reg_write
    nop
    li      $a0, 0x18
    li      $a1, 0x09
    jal     wdsc_reg_write
    nop

    # Poll ASR until INT (0x80)
    li      $t0, SCSI0_ASR
    li      $t1, 0x00100000
wrs_poll:
    lbu     $t2, 0($t0)
    andi    $t2, $t2, 0x80
    bnez    $t2, wrs_got_int
    nop
    addiu   $t1, $t1, -1
    bnez    $t1, wrs_poll
    nop
    b       wrs_err
    nop

wrs_got_int:
    li      $a0, 0x17               # WD_SCSI_STATUS (clears IRQ)
    jal     wdsc_reg_read
    nop
    li      $t0, 0x16               # Select-and-transfer complete
    bne     $v0, $t0, wrs_err
    nop
    # Check SCSI status byte in TARGET_LUN (0x0F): 0 = GOOD
    li      $a0, 0x0F
    jal     wdsc_reg_read
    nop
    bnez    $v0, wrs_err
    nop

    addu    $s1, $s1, $s4           # lba += chunk
    subu    $s2, $s2, $s4           # nsects -= chunk
    addu    $s3, $s3, $s5           # dst += nbytes
    b       wrs_loop
    nop

wrs_ok:
    move    $v0, $zero
    b       wrs_done
    nop
wrs_err:
    li      $v0, -1
wrs_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    lw      $s5, 24($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

# arcs_vh_find($a0=target, $a1=fname_va, $a2=lbn_out, $a3=sz_out) -> $v0=1/0
arcs_vh_find:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a1                # fname_va
    move    $s1, $a2                # lbn_out
    move    $s2, $a3                # sz_out

    # Read sector 0 into ARCS_VH_BUF_VA
    li      $a1, 0
    li      $a2, 1
    li      $a3, ARCS_VH_BUF_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, avf_miss
    nop

    # Verify SGI Volume Header magic 0x0BE5A941
    li      $s3, ARCS_VH_BUF_VA
    lw      $t0, 0($s3)
    li      $t1, 0x0BE5A941
    bne     $t0, $t1, avf_miss
    nop

    # Scan 15 directory entries at offset 72 + i * 16
    li      $s4, 0                  # i = 0
avf_loop:
    li      $t0, 15
    beq     $s4, $t0, avf_miss
    nop
    sll     $t0, $s4, 4             # i * 16
    addiu   $t0, $t0, 72
    addu    $t0, $s3, $t0           # entry ptr
    lw      $t1, 12($t0)            # nbytes
    beqz    $t1, avf_next
    nop
    # Compare up to 8 bytes of entry name with fname_va
    move    $t2, $t0                # entry name
    move    $t3, $s0                # fname
    li      $t4, 0
avf_cmp:
    lbu     $t5, 0($t3)
    li      $t6, 8
    beq     $t4, $t6, avf_cmp_end
    nop
    lbu     $t6, 0($t2)
    bne     $t5, $t6, avf_next
    nop
    beqz    $t5, avf_match
    nop
    addiu   $t2, $t2, 1
    addiu   $t3, $t3, 1
    addiu   $t4, $t4, 1
    b       avf_cmp
    nop
avf_cmp_end:
    bnez    $t5, avf_next
    nop
avf_match:
    lw      $t2, 8($t0)             # lbn
    sw      $t2, 0($s1)
    sw      $t1, 0($s2)             # nbytes
    li      $v0, 1
    b       avf_done
    nop
avf_next:
    addiu   $s4, $s4, 1
    b       avf_loop
    nop
avf_miss:
    move    $v0, $zero
avf_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# arcs_elf32_load($a0=buf_va, $a1=buf_sz) -> $v0=entry_va or 0
# Big-endian ELF32 loader: loads PT_LOAD segments into KSEG0 and zeroes BSS.
arcs_elf32_load:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    move    $s0, $a0                # buf_va
    move    $s1, $a1                # buf_sz

    # Check sz >= 52 and magic 0x7F 'E' 'L' 'F' class=1 data=2 (BE)
    li      $t0, 52
    sltu    $t1, $s1, $t0
    bnez    $t1, ael_fail
    nop
    lbu     $t0, 0($s0)
    li      $t1, 0x7F
    bne     $t0, $t1, ael_fail
    nop
    lbu     $t0, 1($s0)
    li      $t1, 69                 # 'E'
    bne     $t0, $t1, ael_fail
    nop
    lbu     $t0, 2($s0)
    li      $t1, 76                 # 'L'
    bne     $t0, $t1, ael_fail
    nop
    lbu     $t0, 3($s0)
    li      $t1, 70                 # 'F'
    bne     $t0, $t1, ael_fail
    nop
    lbu     $t0, 4($s0)
    li      $t1, 1                  # ELFCLASS32
    bne     $t0, $t1, ael_fail
    nop
    lbu     $t0, 5($s0)
    li      $t1, 2                  # ELFDATA2MSB
    bne     $t0, $t1, ael_fail
    nop

    lw      $s2, 24($s0)            # e_entry
    lw      $s3, 28($s0)            # e_phoff
    lhu     $s4, 42($s0)            # e_phentsize
    lhu     $s5, 44($s0)            # e_phnum

    addu    $s3, $s0, $s3           # phdr cursor
ael_ph_lp:
    beqz    $s5, ael_ok
    nop
    lw      $t0, 0($s3)             # p_type
    li      $t1, 1                  # PT_LOAD
    bne     $t0, $t1, ael_ph_next
    nop
    lw      $t2, 4($s3)             # p_offset
    lw      $t3, 8($s3)             # p_vaddr
    lw      $t4, 16($s3)            # p_filesz
    lw      $t5, 20($s3)            # p_memsz
    beqz    $t5, ael_ph_next
    nop

    # dst = KSEG0 (p_vaddr & 0x1FFFFFFF) | 0x80000000
    li      $t6, 0x1FFFFFFF
    and     $t3, $t3, $t6
    lui     $t6, 0x8000
    or      $t3, $t3, $t6
    addu    $t6, $s0, $t2           # src = buf + p_offset
    move    $t7, $zero              # j = 0
ael_cp:
    beq     $t7, $t4, ael_bss
    nop
    addu    $t8, $t2, $t7
    sltu    $t9, $t8, $s1
    beqz    $t9, ael_bss
    nop
    lbu     $t8, 0($t6)
    sb      $t8, 0($t3)
    addiu   $t6, $t6, 1
    addiu   $t3, $t3, 1
    addiu   $t7, $t7, 1
    b       ael_cp
    nop
ael_bss:
    sltu    $t8, $t7, $t5
    beqz    $t8, ael_ph_next
    nop
    sb      $zero, 0($t3)
    addiu   $t3, $t3, 1
    addiu   $t7, $t7, 1
    b       ael_bss
    nop

ael_ph_next:
    addu    $s3, $s3, $s4
    addiu   $s5, $s5, -1
    b       ael_ph_lp
    nop

ael_ok:
    # Invalidate host JIT/icache directly via R4400 CACHE instruction
    .word   0xBC010000
    move    $v0, $s2
    b       ael_done
    nop
ael_fail:
    move    $v0, $zero
ael_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    lw      $s5, 24($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

# arcs_vh_boot_asm($a0=target, $a1=fname_va) -> $v0=entry_va or 0
# Reads a volume header file via polled WD33C93B SCSI into ARCS_STAGE_VA,
# loads it if it is a big-endian ELF32, sets up minimal argc/argv/envp,
# switches $sp to top_of_ram - 0x4000, and jumps straight to entry_va.
arcs_vh_boot_asm:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a0                # target
    move    $s1, $a1                # fname_va

    # Use stack frame +24 (lbn_out) and +28 (sz_out)
    addiu   $a2, $sp, 24
    addiu   $a3, $sp, 28
    jal     arcs_vh_find
    nop
    beqz    $v0, avb_fail
    nop

    lw      $s2, 24($sp)            # lbn
    lw      $s3, 28($sp)            # nbytes
    beqz    $s3, avb_fail
    nop

    # nsects = (nbytes + 511) >> 9
    addiu   $a2, $s3, 511
    srl     $a2, $a2, 9
    move    $a0, $s0
    move    $a1, $s2
    li      $a3, ARCS_STAGE_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, avb_fail
    nop

    li      $a0, ARCS_STAGE_VA
    move    $a1, $s3
    jal     arcs_elf32_load
    nop
    bnez    $v0, avb_loaded
    nop
    li      $a0, ARCS_STAGE_VA
    move    $a1, $s3
    jal     arcs_ecoff_load
    nop
    beqz    $v0, avb_fail
    nop
avb_loaded:
    move    $s4, $v0                # entry_va

    # Update OSLoadPartition / OSLoadFilename for ip2xboot
    li      $t0, 4
    beq     $s0, $t0, avb_cdrom
    nop
    la      $a1, vh_part_dk1
    b       avb_set_part
    nop
avb_cdrom:
    la      $a1, vh_part_cd4
avb_set_part:
    la      $a0, ek_osloadpart
    jal     arcs_setenv
    nop
    la      $a0, ek_osloadfile
    move    $a1, $s1
    jal     arcs_setenv
    nop

    # Build minimal argv[0] = "scsi(0)cdrom(4)rdisk(0)partition(8)ip2xboot"
    # and envp[0] = NULL at ARCS_ARGV_VA (0x88000800)
    li      $t0, ARCS_ARGV_VA
    addiu   $t1, $t0, 0x180         # str_va
    sw      $t1, 0($t0)             # argv[0]
    sw      $zero, 4($t0)           # argv[1] = NULL
    sw      $zero, 0x80($t0)        # envp[0] = NULL

    li      $t2, 4
    beq     $s0, $t2, avb_arg_cd4
    nop
    la      $a1, vh_arg0_dk1
    b       avb_cp_arg0
    nop
avb_arg_cd4:
    la      $a1, vh_arg0_cd4
avb_cp_arg0:
    move    $a0, $t1
    li      $a2, 63
    jal     arcs_strncpy_z
    nop

    # Set ARCS boot registers: $a0=1, $a1=argv, $a2=envp, $sp=ram_top-0x4000
    li      $a0, 1
    li      $a1, ARCS_ARGV_VA
    addiu   $a2, $a1, 0x80
    li      $t0, ARCS_CFG_VA
    lw      $t1, 0x00($t0)
    li      $sp, 0x88000000
    addu    $sp, $sp, $t1
    addiu   $sp, $sp, -0x4000
    move    $ra, $zero
    move    $v0, $s4
    jr      $s4
    nop

avb_fail:
    move    $v0, $zero
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

vh_name_ip2xboot: .asciiz "ip2xboot"
vh_part_cd4:      .asciiz "scsi(0)cdrom(4)rdisk(0)partition(8)"
vh_part_dk1:      .asciiz "scsi(0)disk(1)rdisk(0)partition(8)"
vh_arg0_cd4:      .asciiz "scsi(0)cdrom(4)rdisk(0)partition(8)ip2xboot"
vh_arg0_dk1:      .asciiz "scsi(0)disk(1)rdisk(0)partition(8)ip2xboot"

.align 2
# FV 25: Read($a0=fd, $a1=buf, $a2=count, $a3=cnt_out) -> $v0 = status
# Handles fd 0 (serial console) directly via Z8530 SCC A; other FDs fall
# through to host doorbell fv_retry for VH/EFS/XFS/raw disk reads.
fv_read_fast:
    bnez    $a0, fv_retry
    nop
    beqz    $a2, fr_zero
    nop
    li      $t0, SCC_A_CTL
fr_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x01
    beqz    $t1, fr_wait
    nop
    li      $t0, SCC_A_DATA
    lbu     $t1, 0($t0)
    sb      $t1, 0($a1)
    beqz    $a3, fr_ok
    nop
    li      $t2, 1
    sw      $t2, 0($a3)
fr_ok:
    move    $v0, $zero              # ARCS_ESUCCESS
    jr      $ra
    nop
fr_zero:
    beqz    $a3, fr_ok
    nop
    sw      $zero, 0($a3)
    move    $v0, $zero              # ARCS_ESUCCESS
    jr      $ra
    nop

# FV 27: Write($a0=fd, $a1=buf, $a2=count, $a3=cnt_out) -> $v0 = status
# Handles fd 1/2 (serial console) directly via Z8530 SCC A.
fv_write:
    li      $t0, 1
    beq     $a0, $t0, fw_ok_fd
    nop
    li      $t0, 2
    bne     $a0, $t0, fw_ebadf
    nop
fw_ok_fd:
    move    $t2, $a1                # buffer cursor
    move    $t3, $a2                # remaining bytes
    li      $t4, SCC_A_CTL
    li      $t5, SCC_A_DATA
fw_loop:
    beqz    $t3, fw_done
    nop
    lbu     $t0, 0($t2)
fw_txwait:
    lbu     $t1, 0($t4)
    andi    $t1, $t1, 0x04
    beqz    $t1, fw_txwait
    nop
    sb      $t0, 0($t5)
    addiu   $t2, $t2, 1
    addiu   $t3, $t3, -1
    b       fw_loop
    nop
fw_done:
    beqz    $a3, fw_ret0
    nop
    sw      $a2, 0($a3)
fw_ret0:
    move    $v0, $zero              # ARCS_ESUCCESS
    jr      $ra
    nop
fw_ebadf:
    li      $v0, 4                  # ARCS_EBADF
    jr      $ra
    nop

# FV 34: FlushAllCaches() -> $v0 = 0
# R4400 CACHE instruction (op=0x2F, base=$zero, code=1, off=0):
# triggers ifetch/JIT invalidation in mips_cpu.c.
fv_flush_all_caches:
    .word   0xBC010000
    move    $v0, $zero              # ARCS_ESUCCESS
    jr      $ra
    nop

# FV 21: GetRelativeTime() -> $v0 = seconds
# Reads BCD sec/min/hour/day from DS1286 RTC (0xBFBE0000, reg stride 4):
#   +0x04 sec, +0x08 min, +0x10 hour, +0x20 day-of-month
# Returns ((day - 1) * 86400) + (hour * 3600) + (min * 60) + sec.
fv_get_rel_time:
    li      $t0, 0xBFBE0000
    # day (1..31) -> $t2
    lbu     $t1, 0x20($t0)
    srl     $t2, $t1, 4
    andi    $t1, $t1, 0x0F
    sll     $t3, $t2, 3
    sll     $t2, $t2, 1
    addu    $t2, $t2, $t3
    addu    $t2, $t2, $t1
    addiu   $t2, $t2, -1
    li      $t3, 86400
    multu   $t2, $t3
    mflo    $v0
    # hour (0..23) -> $t2
    lbu     $t1, 0x10($t0)
    srl     $t2, $t1, 4
    andi    $t1, $t1, 0x0F
    sll     $t3, $t2, 3
    sll     $t2, $t2, 1
    addu    $t2, $t2, $t3
    addu    $t2, $t2, $t1
    li      $t3, 3600
    multu   $t2, $t3
    mflo    $t3
    addu    $v0, $v0, $t3
    # min (0..59) -> $t2
    lbu     $t1, 0x08($t0)
    srl     $t2, $t1, 4
    andi    $t1, $t1, 0x0F
    sll     $t3, $t2, 3
    sll     $t2, $t2, 1
    addu    $t2, $t2, $t3
    addu    $t2, $t2, $t1
    li      $t3, 60
    multu   $t2, $t3
    mflo    $t3
    addu    $v0, $v0, $t3
    # sec (0..59) -> $t2
    lbu     $t1, 0x04($t0)
    srl     $t2, $t1, 4
    andi    $t1, $t1, 0x0F
    sll     $t3, $t2, 3
    sll     $t2, $t2, 1
    addu    $t2, $t2, $t3
    addu    $t2, $t2, $t1
    addu    $v0, $v0, $t2
    jr      $ra
    nop

# arcs_contains($a0=haystack, $a1=needle) -> $v0=1 if found, 0 otherwise
arcs_contains:
    move    $t0, $a0
ac_outer:
    lbu     $t2, 0($t0)
    beqz    $t2, ac_no
    nop
    move    $t1, $t0
    move    $t3, $a1
ac_inner:
    lbu     $t4, 0($t3)
    beqz    $t4, ac_yes
    nop
    lbu     $t5, 0($t1)
    bne     $t5, $t4, ac_next
    nop
    addiu   $t1, $t1, 1
    addiu   $t3, $t3, 1
    b       ac_inner
    nop
ac_next:
    addiu   $t0, $t0, 1
    b       ac_outer
    nop
ac_yes:
    li      $v0, 1
    jr      $ra
    nop
ac_no:
    move    $v0, $zero
    jr      $ra
    nop

# FV 23: Open($a0=path, $a1=mode, $a2=fd_out) -> $v0 = status
# Handles "serial" and "console" paths directly in assembly (fd 0 for
# OpenReadOnly, fd 1 otherwise); all disk/VH/EFS/XFS paths fall through
# to host doorbell fv_retry.
fv_open_fast:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0                # path
    move    $s1, $a1                # mode
    move    $s2, $a2                # fd_out

    la      $a1, str_serial
    jal     arcs_contains
    nop
    bnez    $v0, fof_console
    nop

    move    $a0, $s0
    la      $a1, str_console
    jal     arcs_contains
    nop
    bnez    $v0, fof_console
    nop

    # Not a console device: restore args and delegate to host doorbell
    move    $a0, $s0
    move    $a1, $s1
    move    $a2, $s2
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    li      $t8, 23
    b       fv_retry
    nop

fof_console:
    beqz    $s2, fof_ok
    nop
    beqz    $s1, fof_fd0
    nop
    li      $t0, 1
    b       fof_store
    nop
fof_fd0:
    move    $t0, $zero
fof_store:
    sw      $t0, 0($s2)
fof_ok:
    move    $v0, $zero              # ARCS_ESUCCESS
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

str_serial:  .asciiz "serial"
str_console: .asciiz "console"

.align 2
# ======================================================================
# arcs_ecoff_load($a0=buf_va, $a1=buf_sz) -> $v0=entry_va or 0
# Clean-room big-endian MIPS ECOFF loader (magic 0x0160 / 0x0163) with:
#   - R_MIPS_32, R_MIPS_26, R_MIPS_HI16, R_MIPS_LO16 relocations
#   - R4400 CACHE invalidation (.word 0xBC010000)
#   - Wired 4 MB KUSEG TLB entries 0..2 when loading un-relocated <2GB VAs
# Sources: SGI/MIPS ECOFF Object File Format Specification, MIPS R4000
#          Microprocessor User's Manual (CP0 TLB / CACHE instructions).
# ======================================================================
arcs_ecoff_load:
    addiu   $sp, $sp, -336
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    sw      $s6, 28($sp)
    sw      $s7, 32($sp)

    move    $s0, $a0                # buf_va
    move    $s1, $a1                # buf_sz

    # Require sz >= 76 and magic == 0x0160 or 0x0163
    li      $t0, 76
    sltu    $t1, $s1, $t0
    bnez    $t1, eco_fail
    nop
    lhu     $t0, 0($s0)
    li      $t1, 0x0160
    beq     $t0, $t1, eco_magic_ok
    nop
    li      $t1, 0x0163
    bne     $t0, $t1, eco_fail
    nop

eco_magic_ok:
    lhu     $s2, 2($s0)             # nscns
    sw      $s2, 60($sp)
    lw      $t0, 8($s0)             # f_symptr
    sw      $t0, 48($sp)
    lhu     $t1, 16($s0)            # opthdr
    addiu   $s3, $s0, 20
    addu    $s3, $s3, $t1           # scn_base = buf + 20 + opthdr
    sw      $s3, 64($sp)
    lw      $s4, 36($s0)            # entry
    lw      $s5, 40($s0)            # text_start

    # Pass 1: check if any section has relocations (snreloc > 0)
    move    $s6, $zero              # has_relocs = 0
    move    $t0, $s3
    move    $t1, $s2
eco_chk_rel:
    beqz    $t1, eco_chk_rel_done
    nop
    lhu     $t2, 32($t0)            # snreloc
    bnez    $t2, eco_has_rel
    nop
    addiu   $t0, $t0, 40
    addiu   $t1, $t1, -1
    b       eco_chk_rel
    nop
eco_has_rel:
    li      $s6, 1
eco_chk_rel_done:

    # delta = (has_relocs && text_start < 0x80000000) ? (0x88800000 - text_start) : 0
    move    $s7, $zero              # delta = 0
    beqz    $s6, eco_no_delta
    nop
    bgez    $s5, eco_calc_delta     # < 0x80000000 as unsigned == >= 0 as signed
    nop
    b       eco_no_delta
    nop
eco_calc_delta:
    li      $t0, 0x88800000
    subu    $s7, $t0, $s5
eco_no_delta:
    sw      $s7, 36($sp)
    addu    $s4, $s4, $s7           # entry += delta
    sw      $s4, 44($sp)
    sw      $zero, 40($sp)          # need_kuseg_tlb = 0

    # Pass 2: load each section
    move    $t0, $s3                # shdr cursor
    move    $t1, $s2                # remaining sections
eco_ld_lp:
    beqz    $t1, eco_ld_done
    nop
    lw      $t2, 12($t0)            # s_vaddr
    lw      $t3, 16($t0)            # s_size
    lw      $t4, 20($t0)            # s_scnptr
    beqz    $t3, eco_ld_next
    nop

    # Compute destination KSEG0 VA
    beqz    $s7, eco_ld_nodelta
    nop
    addu    $t5, $t2, $s7
    li      $t6, 0x1FFFFFFF
    and     $t5, $t5, $t6
    lui     $t6, 0x8000
    or      $t5, $t5, $t6
    b       eco_ld_copy
    nop
eco_ld_nodelta:
    bltz    $t2, eco_ld_kseg        # >= 0x80000000 signed negative
    nop
    li      $t6, 1
    sw      $t6, 40($sp)            # need_kuseg_tlb = 1
    li      $t6, 0x00FFFFFF
    and     $t5, $t2, $t6
    li      $t6, 0x88800000
    addu    $t5, $t5, $t6
    b       eco_ld_copy
    nop
eco_ld_kseg:
    li      $t6, 0x1FFFFFFF
    and     $t5, $t2, $t6
    lui     $t6, 0x8000
    or      $t5, $t5, $t6

eco_ld_copy:
    move    $t7, $zero              # j = 0
    addu    $t8, $s0, $t4           # src = buf + s_scnptr
eco_cp_lp:
    beq     $t7, $t3, eco_ld_next
    nop
    beqz    $t4, eco_cp_zero
    nop
    addu    $t9, $t4, $t7
    sltu    $t9, $t9, $s1
    beqz    $t9, eco_cp_zero
    nop
    lbu     $t9, 0($t8)
    sb      $t9, 0($t5)
    addiu   $t8, $t8, 1
    addiu   $t5, $t5, 1
    addiu   $t7, $t7, 1
    b       eco_cp_lp
    nop
eco_cp_zero:
    sb      $zero, 0($t5)
    addiu   $t5, $t5, 1
    addiu   $t7, $t7, 1
    b       eco_cp_lp
    nop

eco_ld_next:
    addiu   $t0, $t0, 40
    addiu   $t1, $t1, -1
    b       eco_ld_lp
    nop

eco_ld_done:
    # Pass 3: apply ECOFF relocations if present and symbolic header magic == 0x7009
    beqz    $s6, eco_post
    nop
    lw      $t0, 48($sp)            # f_symptr
    addiu   $t1, $t0, 96
    sltu    $t2, $s1, $t1
    bnez    $t2, eco_post
    nop
    addu    $t0, $s0, $t0
    lhu     $t1, 0($t0)
    li      $t2, 0x7009
    bne     $t1, $t2, eco_post
    nop
    lw      $t1, 88($t0)            # iextMax
    sw      $t1, 52($sp)
    lw      $t1, 92($t0)            # cbExtOffset
    sw      $t1, 56($sp)

    move    $s2, $zero              # section index i = 0
eco_rel_scn:
    lw      $t0, 60($sp)            # nscns
    beq     $s2, $t0, eco_post
    nop
    lw      $t1, 64($sp)            # scn_base
    li      $t2, 40
    multu   $s2, $t2
    mflo    $t2
    addu    $t1, $t1, $t2
    lw      $s3, 24($t1)            # srelptr
    lhu     $s4, 32($t1)            # snreloc
    sw      $zero, 68($sp)          # hi_cnt = 0
    beqz    $s4, eco_rel_scn_next
    nop
    beqz    $s3, eco_rel_scn_next
    nop

    move    $s5, $zero              # r = 0
eco_rel_lp:
    beq     $s5, $s4, eco_rel_scn_next
    nop
    sll     $t0, $s5, 3
    addu    $t0, $s3, $t0           # roff = srelptr + r*8
    addiu   $t1, $t0, 8
    sltu    $t2, $s1, $t1
    bnez    $t2, eco_rel_scn_next
    nop
    addu    $t0, $s0, $t0
    lw      $t6, 0($t0)             # rvaddr
    lw      $t7, 4($t0)             # rinfo
    srl     $t8, $t7, 8
    li      $t9, 0x00FFFFFF
    and     $t8, $t8, $t9           # r_symndx
    srl     $t9, $t7, 1
    andi    $t9, $t9, 0x0F          # r_type
    andi    $t7, $t7, 1             # r_extern

    # dst_va = KSEG0((rvaddr + delta) & 0x1FFFFFFF)
    addu    $t0, $t6, $s7
    li      $t1, 0x1FFFFFFF
    and     $t0, $t0, $t1
    lui     $t1, 0x8000
    or      $t0, $t0, $t1           # $t0 = dst_va

    # S = delta (or sym_val + delta if r_extern)
    move    $t5, $s7
    beqz    $t7, eco_rel_have_s
    nop
    lw      $t1, 52($sp)            # iextMax
    sltu    $t2, $t8, $t1
    beqz    $t2, eco_rel_have_s
    nop
    lw      $t1, 56($sp)            # cbExtOffset
    sll     $t2, $t8, 4
    addu    $t1, $t1, $t2
    addiu   $t2, $t1, 16
    sltu    $t3, $s1, $t2
    bnez    $t3, eco_rel_have_s
    nop
    addu    $t1, $s0, $t1
    lw      $t2, 8($t1)             # sym_val
    addu    $t5, $t2, $s7           # S = sym_val + delta

eco_rel_have_s:
    lw      $t3, 0($t0)             # w
    li      $t1, 2
    beq     $t9, $t1, eco_r_32
    nop
    li      $t1, 3
    beq     $t9, $t1, eco_r_26
    nop
    li      $t1, 4
    beq     $t9, $t1, eco_r_hi16
    nop
    li      $t1, 5
    beq     $t9, $t1, eco_r_lo16
    nop
    b       eco_rel_next
    nop

eco_r_32:
    addu    $t3, $t3, $t5
    sw      $t3, 0($t0)
    b       eco_rel_next
    nop

eco_r_26:
    li      $t1, 0x03FFFFFF
    and     $t2, $t3, $t1
    sll     $t2, $t2, 2
    beqz    $t7, eco_r_26_loc
    nop
    addu    $t2, $t2, $t5
    b       eco_r_26_wr
    nop
eco_r_26_loc:
    lui     $t4, 0xF000
    and     $t4, $t6, $t4
    or      $t2, $t2, $t4
    addu    $t2, $t2, $s7
eco_r_26_wr:
    srl     $t2, $t2, 2
    and     $t2, $t2, $t1
    li      $t1, 0xFC000000
    and     $t3, $t3, $t1
    or      $t3, $t3, $t2
    sw      $t3, 0($t0)
    b       eco_rel_next
    nop

eco_r_hi16:
    lw      $t1, 68($sp)            # hi_cnt
    li      $t2, 32
    sltu    $t3, $t1, $t2
    beqz    $t3, eco_rel_next
    nop
    sll     $t2, $t1, 3
    addiu   $t3, $sp, 72
    addu    $t3, $t3, $t2
    sw      $t0, 0($t3)             # hi_pend[hi_cnt].dst_va
    sw      $t5, 4($t3)             # hi_pend[hi_cnt].s_val
    addiu   $t1, $t1, 1
    sw      $t1, 68($sp)
    b       eco_rel_next
    nop

eco_r_lo16:
    sll     $t4, $t3, 16
    sra     $t4, $t4, 16            # a_lo = (int32)(int16)(w & 0xFFFF)
    lw      $t1, 68($sp)            # hi_cnt
    addiu   $t2, $sp, 72            # hi_pend cursor
eco_lo_lp:
    beqz    $t1, eco_lo_done
    nop
    lw      $t6, 0($t2)             # hi_va
    lw      $t7, 4($t2)             # hi_s
    lw      $t8, 0($t6)             # hw
    andi    $t9, $t8, 0xFFFF
    sll     $t9, $t9, 16
    addu    $t9, $t9, $t4           # + a_lo
    addu    $t9, $t9, $t7           # + hi_s
    li      $t7, 0x8000
    addu    $t9, $t9, $t7
    srl     $t9, $t9, 16
    andi    $t9, $t9, 0xFFFF
    li      $t7, 0xFFFF0000
    and     $t8, $t8, $t7
    or      $t8, $t8, $t9
    sw      $t8, 0($t6)
    addiu   $t2, $t2, 8
    addiu   $t1, $t1, -1
    b       eco_lo_lp
    nop
eco_lo_done:
    sw      $zero, 68($sp)          # hi_cnt = 0
    addu    $t4, $t4, $t5
    andi    $t4, $t4, 0xFFFF
    li      $t7, 0xFFFF0000
    and     $t3, $t3, $t7
    or      $t3, $t3, $t4
    sw      $t3, 0($t0)

eco_rel_next:
    addiu   $s5, $s5, 1
    b       eco_rel_lp
    nop

eco_rel_scn_next:
    addiu   $s2, $s2, 1
    b       eco_rel_scn
    nop

eco_post:
    # Flush caches via R4400 CACHE instruction
    .word   0xBC010000

    lw      $t0, 40($sp)            # need_kuseg_tlb
    beqz    $t0, eco_ok
    nop

    # Program wired 4 MB R4400 TLB entries 0..2:
    #   entry 0: VA 0x10000000 -> PA 0x08800000 / 0x08C00000
    #   entry 1: VA 0x10800000 -> PA 0x09000000 / 0x09400000
    #   entry 2: VA 0x00000000 -> PA 0x08000000 / 0x08400000
    li      $t1, 0x007FE000
    mtc0    $t1, $pagemask

    mtc0    $zero, $index
    li      $t2, 0x10000000
    mtc0    $t2, $entryhi
    li      $t3, 0x0022001F
    mtc0    $t3, $entrylo0
    li      $t3, 0x0023001F
    mtc0    $t3, $entrylo1
    tlbwi

    li      $t1, 1
    mtc0    $t1, $index
    li      $t2, 0x10800000
    mtc0    $t2, $entryhi
    li      $t3, 0x0024001F
    mtc0    $t3, $entrylo0
    li      $t3, 0x0025001F
    mtc0    $t3, $entrylo1
    tlbwi

    li      $t1, 2
    mtc0    $t1, $index
    mtc0    $zero, $entryhi
    li      $t3, 0x0020001F
    mtc0    $t3, $entrylo0
    li      $t3, 0x0021001F
    mtc0    $t3, $entrylo1
    tlbwi

    li      $t1, 3
    mtc0    $t1, $wired

eco_ok:
    lw      $v0, 44($sp)            # entry
    b       eco_done
    nop
eco_fail:
    move    $v0, $zero
eco_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    lw      $s5, 24($sp)
    lw      $s6, 28($sp)
    lw      $s7, 32($sp)
    addiu   $sp, $sp, 336
    jr      $ra
    nop

# ======================================================================
# Shared Guest-RAM ARCS FD Table Handlers
# Slot layout at (0x88000000 + ram_size - 0x2000 + 0x1500 + fd * 0x20):
#   +0x00 uint32 open        +0x10 uint64 size (BE: hi=+0x10, lo=+0x14)
#   +0x04 uint32 unit        +0x18 uint64 pos  (BE: hi=+0x18, lo=+0x1C)
#   +0x08 uint32 lbn_start
#   +0x0C uint32 has_mem_buf
# ======================================================================

# Helper: compute FD slot VA in $t0 for $a0=fd (returns $v0=0 if invalid/closed)
# Preserves $a0..$a3 and $ra.
arcs_fd_slot_open:
    sltiu   $t0, $a0, 2
    bnez    $t0, afs_bad
    nop
    sltiu   $t0, $a0, 16
    beqz    $t0, afs_bad
    nop
    li      $t0, ARCS_CFG_VA
    lw      $t0, 0x00($t0)          # ram_size
    li      $t1, 0x88000000
    addu    $t0, $t0, $t1
    addiu   $t0, $t0, -ARCS_ENV_TOP_OFF
    addiu   $t0, $t0, ARCS_FD_OFF
    sll     $t1, $a0, 5             # fd * 32
    addu    $t0, $t0, $t1
    lw      $t1, 0x00($t0)          # open
    beqz    $t1, afs_bad
    nop
    li      $v0, 1
    jr      $ra
    nop
afs_bad:
    move    $v0, $zero
    jr      $ra
    nop

# FV 24: Close($a0=fd) -> $v0 = 0
# Closes non-mem_buf FDs directly in guest RAM; mem_buf FDs fall through
# to host doorbell fv_retry to free host heap buffer.
fv_close_fast:
    move    $t7, $ra
    jal     arcs_fd_slot_open
    nop
    beqz    $v0, fcf_ok
    nop
    lw      $t1, 0x0C($t0)          # has_mem_buf
    beqz    $t1, fcf_clear
    nop
    move    $ra, $t7
    li      $t8, 24
    b       fv_retry
    nop
fcf_clear:
    sw      $zero, 0x00($t0)
fcf_ok:
    move    $ra, $t7
    move    $v0, $zero              # ARCS_ESUCCESS
    jr      $ra
    nop

# FV 28: Seek($a0=fd, $a1=&large_int_offset, $a2=mode) -> $v0 = status
fv_seek:
    move    $t7, $ra
    jal     arcs_fd_slot_open
    nop
    beqz    $v0, fsk_ebadf
    nop
    lw      $t1, 0x00($a1)          # off_hi
    lw      $t2, 0x04($a1)          # off_lo
    beqz    $a2, fsk_store          # mode 0: SeekAbsolute
    nop
    li      $t3, 1
    beq     $a2, $t3, fsk_rel       # mode 1: SeekRelative
    nop
    li      $t3, 2
    beq     $a2, $t3, fsk_end       # mode 2: from end (size + off)
    nop
    b       fsk_ok
    nop
fsk_rel:
    lw      $t3, 0x18($t0)          # pos_hi
    lw      $t4, 0x1C($t0)          # pos_lo
    b       fsk_add64
    nop
fsk_end:
    lw      $t3, 0x10($t0)          # size_hi
    lw      $t4, 0x14($t0)          # size_lo
fsk_add64:
    addu    $t5, $t4, $t2           # new_lo
    sltu    $t6, $t5, $t4           # carry
    addu    $t1, $t3, $t1           # new_hi = base_hi + off_hi
    addu    $t1, $t1, $t6           # + carry
    move    $t2, $t5
fsk_store:
    sw      $t1, 0x18($t0)
    sw      $t2, 0x1C($t0)
fsk_ok:
    move    $ra, $t7
    move    $v0, $zero              # ARCS_ESUCCESS
    jr      $ra
    nop
fsk_ebadf:
    move    $ra, $t7
    li      $v0, 4                  # ARCS_EBADF
    jr      $ra
    nop

# FV 32: GetFileInformation($a0=fd, $a1=&info) -> $v0 = status
fv_get_file_info:
    move    $t7, $ra
    jal     arcs_fd_slot_open
    nop
    beqz    $v0, fgfi_ebadf
    nop
    sw      $zero, 0x00($a1)
    sw      $zero, 0x04($a1)
    lw      $t1, 0x10($t0)          # size_hi
    lw      $t2, 0x14($t0)          # size_lo
    sw      $t1, 0x08($a1)
    sw      $t2, 0x0C($a1)
    lw      $t1, 0x18($t0)          # pos_hi
    lw      $t2, 0x1C($t0)          # pos_lo
    sw      $t1, 0x10($a1)
    sw      $t2, 0x14($a1)
    move    $ra, $t7
    move    $v0, $zero              # ARCS_ESUCCESS
    jr      $ra
    nop
fgfi_ebadf:
    move    $ra, $t7
    li      $v0, 4                  # ARCS_EBADF
    jr      $ra
    nop

# ======================================================================
# Clean-Room Firmware HOSTFS: ls host:[path] & boot host:<file> [SIMH-HOSTFS]
# Big-endian 64-bit descriptor word order: high word at +0, low word at +4.
# ======================================================================
arcs_hfs_copy_relpath:
    li      $t0, HFS_PATH_VA
    li      $t1, 0
ahcr_lp:
    lbu     $t2, 0($a0)
    beqz    $t2, ahcr_end
    nop
    li      $t3, 32
    beq     $t2, $t3, ahcr_end
    nop
    li      $t3, 250
    slt     $t4, $t1, $t3
    beqz    $t4, ahcr_end
    nop
    sb      $t2, 0($t0)
    addiu   $a0, $a0, 1
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    b       ahcr_lp
    nop
ahcr_end:
    sb      $zero, 0($t0)
    jr      $ra
    nop

arcs_hfs_zero_req:
    li      $t0, HFS_REQ_VA
    li      $t1, 16
ahzr_lp:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, ahzr_lp
    nop
    jr      $ra
    nop

arcs_hfs_call:
    li      $t0, HOSTFS_BASE
    li      $t1, 0x08000A00         # PA(HFS_REQ_VA)
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)
    li      $t1, 1
    sw      $t1, 12($t0)
    lw      $v0, 12($t0)
    jr      $ra
    nop

arcs_hostfs_ls:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0
    li      $t0, HOSTFS_BASE
    lw      $t1, 0($t0)
    li      $t2, HOSTFS_MAGIC
    bne     $t1, $t2, ahl_nohost
    nop
    move    $a0, $s0
    jal     arcs_hfs_copy_relpath
    nop
    li      $s1, 0
ahl_lp:
    jal     arcs_hfs_zero_req
    nop
    li      $t0, HFS_REQ_VA
    li      $t1, 6                  # HOSTFS_OP_READDIR
    sw      $t1, 0x00($t0)
    sw      $s1, 0x14($t0)          # BE offset.lo
    li      $t1, 0x08000A80         # PA(HFS_NAME_VA)
    sw      $t1, 0x1C($t0)          # BE buf_pa.lo
    li      $t1, 255
    sw      $t1, 0x20($t0)
    li      $t1, 0x08000B80         # PA(HFS_PATH_VA)
    sw      $t1, 0x2C($t0)          # BE path_pa.lo
    jal     arcs_hfs_call
    nop
    bltz    $v0, ahl_err
    nop
    beqz    $v0, ahl_done
    nop
    li      $a0, HFS_NAME_VA
    jal     arcs_puts_crlf
    nop
    li      $t0, HFS_REQ_VA
    lw      $t1, 0x38($t0)          # mode
    lw      $s2, 0x34($t0)          # BE file_size.lo
    li      $t2, 2
    beq     $t1, $t2, ahl_dir
    nop
    la      $a0, str_hfs_sp2
    jal     arcs_puts_crlf
    nop
    move    $a0, $s2
    jal     arcs_put_uint
    nop
    la      $a0, str_hfs_nl
    jal     arcs_puts_crlf
    nop
    b       ahl_next
    nop
ahl_dir:
    la      $a0, str_hfs_dir
    jal     arcs_puts_crlf
    nop
ahl_next:
    addiu   $s1, $s1, 1
    b       ahl_lp
    nop
ahl_nohost:
    la      $a0, str_hfs_unatt
    jal     arcs_puts_crlf
    nop
    b       ahl_done
    nop
ahl_err:
    la      $a0, str_hfs_err
    jal     arcs_puts_crlf
    nop
ahl_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

arcs_hostfs_boot:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    sw      $s6, 28($sp)
    move    $s0, $a0
    li      $t0, HOSTFS_BASE
    lw      $t1, 0($t0)
    li      $t2, HOSTFS_MAGIC
    bne     $t1, $t2, ahb_nohost
    nop
    move    $a0, $s0
    jal     arcs_hfs_copy_relpath
    nop
    jal     arcs_hfs_zero_req
    nop
    li      $t0, HFS_REQ_VA
    li      $t1, 1                  # HOSTFS_OP_OPEN
    sw      $t1, 0x00($t0)
    li      $t1, 0x08000B80         # PA(HFS_PATH_VA)
    sw      $t1, 0x2C($t0)          # BE path_pa.lo
    jal     arcs_hfs_call
    nop
    bltz    $v0, ahb_err
    nop
    move    $s1, $v0                # fd
    li      $t0, HFS_REQ_VA
    lw      $s2, 0x34($t0)          # BE file_size.lo
    blez    $s2, ahb_close_err
    nop
    # Peek first 4 bytes to detect ELF32 BE (0x7F454C46) vs raw binary
    jal     arcs_hfs_zero_req
    nop
    li      $t0, HFS_REQ_VA
    li      $t1, 2                  # HOSTFS_OP_READ
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    li      $t1, 0x08000A80         # PA(HFS_NAME_VA)
    sw      $t1, 0x1C($t0)          # BE buf_pa.lo
    li      $t1, 4
    sw      $t1, 0x20($t0)
    jal     arcs_hfs_call
    nop
    bltz    $v0, ahb_close_err
    nop
    li      $t0, HFS_NAME_VA
    lw      $t1, 0($t0)
    li      $t2, 0x7F454C46
    beq     $t1, $t2, ahb_use_stage
    nop
    li      $s3, HFS_RAW_VA         # Direct raw load VA (0x88100000)
    li      $s6, 0
    b       ahb_rd_init
    nop
ahb_use_stage:
    li      $s3, ARCS_STAGE_VA      # ELF32 staging VA (0x89000000)
    li      $s6, 1
ahb_rd_init:
    li      $s4, 0
    li      $t0, 0x1FFFFFFF
    and     $s5, $s3, $t0
ahb_rd_lp:
    sltu    $t0, $s4, $s2
    beqz    $t0, ahb_rd_done
    nop
    jal     arcs_hfs_zero_req
    nop
    subu    $t1, $s2, $s4
    li      $t2, 32768
    sltu    $t3, $t2, $t1
    beqz    $t3, ahb_rd_go
    nop
    move    $t1, $t2
ahb_rd_go:
    li      $t0, HFS_REQ_VA
    li      $t2, 2
    sw      $t2, 0x00($t0)
    sw      $s1, 0x08($t0)
    sw      $s4, 0x14($t0)          # BE offset.lo
    sw      $s5, 0x1C($t0)          # BE buf_pa.lo
    sw      $t1, 0x20($t0)
    jal     arcs_hfs_call
    nop
    blez    $v0, ahb_close_err
    nop
    addu    $s4, $s4, $v0
    addu    $s5, $s5, $v0
    b       ahb_rd_lp
    nop
ahb_rd_done:
    jal     arcs_hfs_zero_req
    nop
    li      $t0, HFS_REQ_VA
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     arcs_hfs_call
    nop
    beqz    $s6, ahb_jump_raw
    nop
    move    $a0, $s3
    move    $a1, $s2
    jal     arcs_elf32_load
    nop
    beqz    $v0, ahb_err
    nop
    move    $s1, $v0
    b       ahb_jump_entry
    nop
ahb_jump_raw:
    move    $s1, $s3
ahb_jump_entry:
    jalr    $s1
    nop
    b       ahb_done
    nop
ahb_close_err:
    jal     arcs_hfs_zero_req
    nop
    li      $t0, HFS_REQ_VA
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     arcs_hfs_call
    nop
ahb_err:
    la      $a0, str_hfs_err
    jal     arcs_puts_crlf
    nop
    b       ahb_done
    nop
ahb_nohost:
    la      $a0, str_hfs_unatt
    jal     arcs_puts_crlf
    nop
ahb_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    lw      $s5, 24($sp)
    lw      $s6, 28($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop
