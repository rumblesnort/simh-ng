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

.equ SCC_B_CTL,          0xBFBD9833
.equ SCC_A_CTL,          0xBFBD983B
.equ SCC_A_DATA,         0xBFBD983F
.equ IMC_SYSID_VA,       0xBFA0001C
.equ IMC_MEMCFG0_VA,     0xBFA000C4
.equ IMC_MEMCFG1_VA,     0xBFA000CC
.equ NG1_PROBE_VA,       0xBF0F1300
.equ INT2_BASE_VA,       0xBFBD9000
.equ INT3_BASE_VA,       0xBFBD9880
.equ IOC2_PANEL_VA,      0xBFBD987B
.equ SQ_DMA_RESET_VA,    0xBFB95014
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
.equ XFS_WS_VA,          0xA8F00000      # 15 MB mark: XFS SB/ctx/inode/blk/extents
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

    # Probe IMC_MEMCFG0/1, NG1, IMC_SYSID, CP0_PRID and zero ARCS FD slots
    jal     arcs_probe_hw
    nop

    # Build SPB, RestartBlock, FVT, PVT, SystemId, Component Tree,
    # MemoryDescriptors, and default ARCS env table in MIPS assembly.
    jal     arcs_init_tables
    nop
    jal     arcs_env_init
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
# Called with $t8 = vector index (0..71). 100% pure MIPS assembly (no host C doorbell):
#   FV 3-4, 8  Halt / PowerDown / ReturnFromMain -> fv_halt
#   FV 5-7     Restart / Reboot / EnterInteractiveMode -> fv_reboot
#   FV 9-11    GetPeer / GetChild / GetParent
#   FV 17      GetSystemId
#   FV 18      GetMemoryDescriptor
#   FV 21      GetRelativeTime
#   FV 23      Open (console, SGI VH, raw SCSI partition)
#   FV 24      Close
#   FV 25      Read (console fd 0, SCSI disk/VH FDs 2..15)
#   FV 26      GetReadStatus
#   FV 27      Write (console fd 1/2)
#   FV 28      Seek
#   FV 30      GetEnvironmentVariable
#   FV 31      SetEnvironmentVariable
#   FV 32      GetFileInformation
#   FV 34      FlushAllCaches
#   All other FVs & PVT[0..31] -> return 0 (fv_ret_zero).
arcs_fv_dispatch:
    li      $t9, 3
    beq     $t8, $t9, fv_halt
    nop
    li      $t9, 4
    beq     $t8, $t9, fv_halt
    nop
    li      $t9, 5
    beq     $t8, $t9, fv_reboot
    nop
    li      $t9, 6
    beq     $t8, $t9, fv_reboot
    nop
    li      $t9, 7
    beq     $t8, $t9, fv_reboot
    nop
    li      $t9, 8
    beq     $t8, $t9, fv_halt
    nop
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
    beq     $t8, $t9, fv_open_asm
    nop
    li      $t9, 24
    beq     $t8, $t9, fv_close_asm
    nop
    li      $t9, 25
    beq     $t8, $t9, fv_read_asm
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
    b       fv_ret_zero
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
    .asciiz "\r\nsimh-ng MIPS IP22/IP24 Clean-Room ARCS Firmware\r\n\r\n"
str_banner_ftr:
    .asciiz "Press ESC to stop autoboot, or enter the Command Monitor.\r\n"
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
#   arcs_exec_cmd_asm - Handle hinv, printenv, setenv, halt, ls host:,
#                       boot, and help in pure MIPS assembly.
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

    # boot... -> handle bare boot, host:<file>, VH, and XFS in pure MIPS ASM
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
    lw      $a0, 0x7C($t0)          # total_mb from IMC_MEMCFG0/1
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
    j       fv_halt
    nop

aec_ls_host:
    addiu   $a0, $s0, 8
    jal     arcs_hostfs_ls
    nop
    b       aec_ret0
    nop

aec_boot:
    move    $a0, $s0
    jal     arcs_boot_cmd_asm
    nop
    b       aec_ret0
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
# Handles fd 0 (serial console via Z8530 SCC A) and FDs 2..15 (SCSI disk/VH
# via polled WD33C93B + HPC3 DMA with aligned bulk fast path and unaligned
# 512-byte scratch path).
fv_read_asm:
    bnez    $a0, fra_disk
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

fra_disk:
    addiu   $sp, $sp, -56
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    sw      $s6, 28($sp)
    sw      $s7, 32($sp)
    sw      $a1, 36($sp)            # dst_va
    sw      $a2, 40($sp)            # count
    sw      $a3, 44($sp)            # cnt_out

    jal     arcs_fd_slot_open
    nop
    beqz    $v0, fra_ebadf
    nop
    move    $s0, $t0                # slot VA

    # 64-bit remaining = size - pos
    lw      $t1, 0x10($s0)          # size_hi
    lw      $t2, 0x14($s0)          # size_lo
    lw      $s4, 0x18($s0)          # pos_hi
    lw      $s5, 0x1C($s0)          # pos_lo
    sltu    $t3, $t1, $s4           # size_hi < pos_hi?
    bnez    $t3, fra_eof
    nop
    bne     $t1, $s4, fra_have_rem
    nop
    sltu    $t3, $t2, $s5           # size_lo < pos_lo?
    bnez    $t3, fra_eof
    nop
fra_have_rem:
    subu    $t4, $t2, $s5           # rem_lo = size_lo - pos_lo
    sltu    $t5, $t2, $s5           # borrow
    subu    $t6, $t1, $s4           # size_hi - pos_hi
    subu    $t6, $t6, $t5           # rem_hi
    lw      $s2, 40($sp)            # want = count
    bnez    $t6, fra_want_ok        # rem >= 4GB -> want = count
    nop
    sltu    $t3, $t4, $s2           # rem_lo < want?
    beqz    $t3, fra_want_ok
    nop
    move    $s2, $t4                # want = rem_lo
fra_want_ok:
    beqz    $s2, fra_eof
    nop

    lw      $s1, 36($sp)            # dst_va
    move    $s3, $zero              # done = 0
    lw      $t0, 0x0C($s0)          # mem_buf VA (nonzero for XFS-cached FDs)
    beqz    $t0, fra_disk_io
    nop
    # Copy directly from KSEG0 mem_buf + pos_lo into dst_va
    addu    $t0, $t0, $s5           # src = mem_buf + pos_lo
fra_mem_lp:
    sltu    $t1, $s3, $s2
    beqz    $t1, fra_finish
    nop
    lbu     $t2, 0($t0)
    sb      $t2, 0($s1)
    addiu   $t0, $t0, 1
    addiu   $s1, $s1, 1
    addiu   $s3, $s3, 1
    addiu   $s5, $s5, 1
    b       fra_mem_lp
    nop

fra_disk_io:
    lw      $s6, 0x04($s0)          # unit
    lw      $s7, 0x08($s0)          # lbn_start

fra_loop:
    sltu    $t0, $s3, $s2           # done < want?
    beqz    $t0, fra_finish
    nop
    # lba = lbn_start + ((pos_hi << 23) | (pos_lo >> 9)), in_sec = pos_lo & 511
    sll     $t0, $s4, 23
    srl     $t1, $s5, 9
    or      $t0, $t0, $t1
    addu    $t0, $s7, $t0           # $t0 = lba
    andi    $t1, $s5, 511           # $t1 = in_sec
    subu    $t2, $s2, $s3           # $t2 = left = want - done

    # Fast aligned bulk DMA path: in_sec==0 && left>=512 && dst_va>=0x80000000 && (dst_va&3)==0
    bnez    $t1, fra_unaligned
    nop
    sltiu   $t3, $t2, 512
    bnez    $t3, fra_unaligned
    nop
    bgez    $s1, fra_unaligned      # < 0x80000000 (KUSEG) -> use scratch buffer
    nop
    andi    $t3, $s1, 3
    bnez    $t3, fra_unaligned
    nop

    srl     $t3, $t2, 9             # nsects = left >> 9
    sltiu   $t4, $t3, 17
    bnez    $t4, fra_bulk_go
    nop
    li      $t3, 16                 # cap at 16 sectors (8 KB) per call
fra_bulk_go:
    sw      $t3, 48($sp)            # save nsects
    move    $a0, $s6                # unit
    move    $a1, $t0                # lba
    move    $a2, $t3                # nsects
    move    $a3, $s1                # dst_va
    jal     wdsc_read_sectors
    nop
    bnez    $v0, fra_io_err
    nop
    lw      $t3, 48($sp)
    sll     $t4, $t3, 9             # nbytes = nsects * 512
    addu    $s1, $s1, $t4
    addu    $s3, $s3, $t4
    addu    $t5, $s5, $t4           # pos_lo += nbytes
    sltu    $t6, $t5, $s5           # carry
    addu    $s4, $s4, $t6
    move    $s5, $t5
    b       fra_loop
    nop

fra_unaligned:
    sw      $t1, 48($sp)            # save in_sec
    li      $t3, 512
    subu    $t3, $t3, $t1           # 512 - in_sec
    sltu    $t4, $t2, $t3
    beqz    $t4, fra_u_chk
    nop
    move    $t3, $t2                # chunk = min(512 - in_sec, left)
fra_u_chk:
    sw      $t3, 52($sp)            # save chunk
    move    $a0, $s6                # unit
    move    $a1, $t0                # lba
    li      $a2, 1                  # 1 sector
    li      $a3, ARCS_VH_BUF_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, fra_io_err
    nop
    lw      $t1, 48($sp)            # in_sec
    lw      $t3, 52($sp)            # chunk
    li      $t4, ARCS_VH_BUF_VA
    addu    $t4, $t4, $t1           # src = ARCS_VH_BUF_VA + in_sec
    move    $t5, $t3                # rem_cp = chunk
fra_cp_lp:
    beqz    $t5, fra_cp_done
    nop
    lbu     $t6, 0($t4)
    sb      $t6, 0($s1)
    addiu   $t4, $t4, 1
    addiu   $s1, $s1, 1
    addiu   $t5, $t5, -1
    b       fra_cp_lp
    nop
fra_cp_done:
    addu    $s3, $s3, $t3
    addu    $t5, $s5, $t3
    sltu    $t6, $t5, $s5
    addu    $s4, $s4, $t6
    move    $s5, $t5
    b       fra_loop
    nop

fra_finish:
    sw      $s4, 0x18($s0)          # update pos_hi
    sw      $s5, 0x1C($s0)          # update pos_lo
    .word   0xBC010000              # invalidate host JIT/icache for loaded code
    lw      $t0, 44($sp)            # cnt_out
    beqz    $t0, fra_ret0
    nop
    sw      $s3, 0($t0)
fra_ret0:
    move    $v0, $zero              # ARCS_ESUCCESS
    b       fra_done
    nop

fra_eof:
    lw      $t0, 44($sp)
    beqz    $t0, fra_ret0
    nop
    sw      $zero, 0($t0)
    b       fra_ret0
    nop

fra_io_err:
    sw      $s4, 0x18($s0)
    sw      $s5, 0x1C($s0)
    lw      $t0, 44($sp)
    beqz    $t0, fra_ret_eio
    nop
    sw      $s3, 0($t0)
fra_ret_eio:
    li      $v0, 8                  # ARCS_EIO
    b       fra_done
    nop

fra_ebadf:
    li      $v0, 4                  # ARCS_EBADF
fra_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    lw      $s5, 24($sp)
    lw      $s6, 28($sp)
    lw      $s7, 32($sp)
    addiu   $sp, $sp, 56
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

# arcs_strstr($a0=haystack, $a1=needle) -> $v0=ptr to match or 0
arcs_strstr:
    move    $t0, $a0
ass_outer:
    lbu     $t2, 0($t0)
    beqz    $t2, ass_no
    nop
    move    $t1, $t0
    move    $t3, $a1
ass_inner:
    lbu     $t4, 0($t3)
    beqz    $t4, ass_yes
    nop
    lbu     $t5, 0($t1)
    bne     $t5, $t4, ass_next
    nop
    addiu   $t1, $t1, 1
    addiu   $t3, $t3, 1
    b       ass_inner
    nop
ass_next:
    addiu   $t0, $t0, 1
    b       ass_outer
    nop
ass_yes:
    move    $v0, $t0
    jr      $ra
    nop
ass_no:
    move    $v0, $zero
    jr      $ra
    nop

# arcs_parse_uint($a0=str) -> $v0=value, $v1=end_ptr
arcs_parse_uint:
    move    $v0, $zero
    move    $v1, $a0
apu_dec_lp:
    lbu     $t0, 0($v1)
    addiu   $t1, $t0, -48           # '0'
    sltiu   $t2, $t1, 10
    beqz    $t2, apu_dec_done
    nop
    sll     $t2, $v0, 3
    sll     $t3, $v0, 1
    addu    $v0, $t2, $t3           # val * 10
    addu    $v0, $v0, $t1
    addiu   $v1, $v1, 1
    b       apu_dec_lp
    nop
apu_dec_done:
    jr      $ra
    nop

# arcs_parse_path($a0=path, $a1=&unit, $a2=&part, $a3=&fname_va)
# Parses ARCS scsi()cdrom(U)|disk(U)rdisk()partition(P)[fname] and dksc(C,U,P)[fname].
arcs_parse_path:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    move    $s0, $a0                # path
    move    $s1, $a1                # &unit
    move    $s2, $a2                # &part
    move    $s3, $a3                # &fname

    li      $t0, 4
    sw      $t0, 0($s1)             # default unit = 4
    sw      $zero, 0($s2)           # default part = 0
    sw      $zero, 0($s3)           # default fname = NULL

    # Check "cdrom("
    move    $a0, $s0
    la      $a1, str_cdrom_p
    jal     arcs_strstr
    nop
    beqz    $v0, app_chk_disk
    nop
    addiu   $a0, $v0, 6
    jal     arcs_parse_uint
    nop
    sw      $v0, 0($s1)
    b       app_chk_part
    nop

app_chk_disk:
    move    $a0, $s0
    la      $a1, str_disk_p
    jal     arcs_strstr
    nop
    beqz    $v0, app_chk_part
    nop
    addiu   $a0, $v0, 5
    jal     arcs_parse_uint
    nop
    sw      $v0, 0($s1)

app_chk_part:
    move    $a0, $s0
    la      $a1, str_part_p
    jal     arcs_strstr
    nop
    beqz    $v0, app_chk_dksc
    nop
    addiu   $a0, $v0, 10
    jal     arcs_parse_uint
    nop
    sw      $v0, 0($s2)
    # Find ')' after partition(N
app_find_rp1:
    lbu     $t0, 0($v1)
    beqz    $t0, app_done
    nop
    li      $t1, 41                 # ')'
    beq     $t0, $t1, app_after_rp
    nop
    addiu   $v1, $v1, 1
    b       app_find_rp1
    nop

app_chk_dksc:
    move    $a0, $s0
    la      $a1, str_dksc_p
    jal     arcs_strstr
    nop
    beqz    $v0, app_done
    nop
    addiu   $a0, $v0, 5             # after "dksc("
    jal     arcs_parse_uint         # ctlr (ignored)
    nop
    lbu     $t0, 0($v1)
    li      $t1, 44                 # ','
    bne     $t0, $t1, app_done
    nop
    addiu   $a0, $v1, 1
    jal     arcs_parse_uint         # unit
    nop
    sw      $v0, 0($s1)
    lbu     $t0, 0($v1)
    li      $t1, 44                 # ','
    bne     $t0, $t1, app_find_rp2
    nop
    addiu   $a0, $v1, 1
    jal     arcs_parse_uint         # part
    nop
    sw      $v0, 0($s2)
app_find_rp2:
    lbu     $t0, 0($v1)
    beqz    $t0, app_done
    nop
    li      $t1, 41                 # ')'
    beq     $t0, $t1, app_after_rp
    nop
    addiu   $v1, $v1, 1
    b       app_find_rp2
    nop

app_after_rp:
    addiu   $v1, $v1, 1
    lbu     $t0, 0($v1)
    beqz    $t0, app_done
    nop
    sw      $v1, 0($s3)

app_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# FV 23: Open($a0=path, $a1=mode, $a2=fd_out) -> $v0 = status
# Handles console/serial, SGI Volume Header entries, and raw SCSI partitions
# directly in pure MIPS assembly via polled WD33C93B + HPC3 DMA.
fv_open_asm:
    addiu   $sp, $sp, -48
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a0                # path
    move    $s1, $a1                # mode
    move    $s2, $a2                # fd_out

    la      $a1, str_serial
    jal     arcs_strstr
    nop
    bnez    $v0, foa_console
    nop

    move    $a0, $s0
    la      $a1, str_console
    jal     arcs_strstr
    nop
    bnez    $v0, foa_console
    nop

    # Parse (unit, part, fname) into stack slots +24, +28, +32
    move    $a0, $s0
    addiu   $a1, $sp, 24            # unit
    addiu   $a2, $sp, 28            # part
    addiu   $a3, $sp, 32            # fname
    jal     arcs_parse_path
    nop

    lw      $s3, 24($sp)            # unit
    sltiu   $t0, $s3, 7
    beqz    $t0, foa_enoent
    nop
    lw      $s4, 32($sp)            # fname
    beqz    $s4, foa_raw_part
    nop
    lbu     $t0, 0($s4)
    beqz    $t0, foa_raw_part
    nop

    # Skip leading '/' for SGI Volume Header lookup
    li      $t1, 47                 # '/'
    bne     $t0, $t1, foa_vh_try
    nop
    addiu   $s4, $s4, 1
    lbu     $t0, 0($s4)
    beqz    $t0, foa_raw_part
    nop

foa_vh_try:
    move    $a0, $s3                # unit
    move    $a1, $s4                # vh_name
    addiu   $a2, $sp, 36            # lbn_out
    addiu   $a3, $sp, 40            # sz_out
    jal     arcs_vh_find
    nop
    beqz    $v0, foa_xfs_try
    nop
    lw      $t2, 36($sp)            # lbn_start
    move    $t3, $zero              # size_hi = 0
    lw      $t4, 40($sp)            # size_lo = nbytes
    sw      $zero, 44($sp)          # mem_buf = 0
    b       foa_alloc_fd
    nop

foa_xfs_try:
    move    $a0, $s3                # unit
    lw      $a1, 28($sp)            # part
    move    $a2, $s4                # path (relative to root)
    li      $a3, ARCS_STAGE_VA      # read file into staging buffer
    jal     arcs_xfs_read_file
    nop
    beqz    $v0, foa_enoent
    nop
    move    $t2, $zero              # lbn_start = 0
    move    $t3, $zero              # size_hi = 0
    move    $t4, $v0                # size_lo = file_size
    li      $t0, ARCS_STAGE_VA
    sw      $t0, 44($sp)            # mem_buf = ARCS_STAGE_VA
    b       foa_alloc_fd
    nop

foa_raw_part:
    lw      $t5, 28($sp)            # part
    sltiu   $t0, $t5, 16
    beqz    $t0, foa_enoent
    nop
    # Read sector 0 to verify unit is attached and check SGI Volume Header
    move    $a0, $s3                # unit
    move    $a1, $zero              # lba = 0
    li      $a2, 1                  # 1 sector
    li      $a3, ARCS_VH_BUF_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, foa_enoent
    nop

    move    $t2, $zero              # lbn_start = 0
    move    $t4, $zero              # nblocks = 0
    li      $t6, ARCS_VH_BUF_VA
    lw      $t0, 0($t6)
    li      $t1, 0x0BE5A941
    bne     $t0, $t1, foa_use_cap
    nop
    # Read partition table entry at 312 + part * 12
    lw      $t5, 28($sp)
    sll     $t0, $t5, 3             # part * 8
    sll     $t1, $t5, 2             # part * 4
    addu    $t0, $t0, $t1           # part * 12
    addiu   $t0, $t0, 312
    addu    $t0, $t6, $t0
    lw      $t4, 0($t0)             # nblocks
    lw      $t2, 4($t0)             # first_lbn
    bnez    $t4, foa_have_blks
    nop

foa_use_cap:
    move    $a0, $s3
    jal     wdsc_read_capacity
    nop
    beqz    $v0, foa_enoent
    nop
    move    $t4, $v0                # nblocks
    move    $t2, $zero              # lbn_start = 0

foa_have_blks:
    # 64-bit byte size = nblocks << 9
    srl     $t3, $t4, 23            # size_hi
    sll     $t4, $t4, 9             # size_lo
    sw      $zero, 44($sp)          # mem_buf = 0

foa_alloc_fd:
    # Find free FD slot in 2..15 ($s3=unit, $t2=lbn_start, $t3=size_hi, $t4=size_lo)
    li      $t5, ARCS_CFG_VA
    lw      $t5, 0x00($t5)          # ram_size
    li      $t6, 0x88000000
    addu    $t5, $t5, $t6
    addiu   $t5, $t5, -ARCS_ENV_TOP_OFF
    addiu   $t5, $t5, ARCS_FD_OFF   # base of FD[0]
    li      $t6, 2                  # fd = 2
foa_fd_lp:
    li      $t7, 16
    beq     $t6, $t7, foa_enoent
    nop
    sll     $t8, $t6, 5             # fd * 32
    addu    $t8, $t5, $t8           # slot VA
    lw      $t9, 0x00($t8)          # open
    beqz    $t9, foa_fd_found
    nop
    addiu   $t6, $t6, 1
    b       foa_fd_lp
    nop

foa_fd_found:
    li      $t9, 1
    sw      $t9, 0x00($t8)          # open = 1
    sw      $s3, 0x04($t8)          # unit
    sw      $t2, 0x08($t8)          # lbn_start
    lw      $t9, 44($sp)
    sw      $t9, 0x0C($t8)          # mem_buf VA (0 for direct SCSI)
    sw      $t3, 0x10($t8)          # size_hi
    sw      $t4, 0x14($t8)          # size_lo
    sw      $zero, 0x18($t8)        # pos_hi = 0
    sw      $zero, 0x1C($t8)        # pos_lo = 0
    beqz    $s2, foa_ok
    nop
    sw      $t6, 0($s2)             # *fd_out = fd
    b       foa_ok
    nop

foa_console:
    beqz    $s2, foa_ok
    nop
    beqz    $s1, foa_fd0
    nop
    li      $t0, 1
    b       foa_store
    nop
foa_fd0:
    move    $t0, $zero
foa_store:
    sw      $t0, 0($s2)
foa_ok:
    move    $v0, $zero              # ARCS_ESUCCESS
    b       foa_done
    nop
foa_enoent:
    li      $v0, 14                 # ARCS_ENOENT
foa_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    addiu   $sp, $sp, 48
    jr      $ra
    nop

str_serial:  .asciiz "serial"
str_console: .asciiz "console"
str_cdrom_p: .asciiz "cdrom("
str_disk_p:  .asciiz "disk("
str_part_p:  .asciiz "partition("
str_dksc_p:  .asciiz "dksc("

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
fv_close_asm:
    move    $t7, $ra
    jal     arcs_fd_slot_open
    nop
    beqz    $v0, fca_ok
    nop
    sw      $zero, 0x00($t0)
fca_ok:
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

# ======================================================================
# Wave 5 Pure-ASM Hardware Probe, Halt/Reboot, SCSI Capacity & Boot
# Eliminates all host-side C ARCS doorbell dependencies.
# ======================================================================

# Helper: accumulate valid RAM bank halfword ($a0=hw) into $s0=low_mb, $s1=tot_mb
arcs_acc_bank:
    andi    $t0, $a0, 0x2000        # IMC_MEMCFG valid bit
    beqz    $t0, aab_done
    nop
    srl     $t1, $a0, 8
    andi    $t1, $t1, 0x1F
    addiu   $t1, $t1, 1
    sll     $t1, $t1, 2             # bank_mb = (sz_code + 1) * 4
    addu    $s1, $s1, $t1           # total_mb += bank_mb
    andi    $t2, $a0, 0xFF          # base in 4 MB units
    sltiu   $t3, $t2, 0x7C          # below 0x1F000000 I/O hole?
    beqz    $t3, aab_done
    nop
    addu    $s0, $s0, $t1           # low_mb += bank_mb
aab_done:
    jr      $ra
    nop

# arcs_probe_hw: Populate ARCS_CFG_VA (0x88000F80) from IMC/NG1/CP0 hardware
# registers and initialize the 16 guest-RAM ARCS FD slots.
arcs_probe_hw:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)

    # Zero 128-byte config block at ARCS_CFG_VA
    li      $t0, ARCS_CFG_VA
    li      $t1, 128
aph_z:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -4
    bgtz    $t1, aph_z
    nop

    # Decode IMC_MEMCFG0 & IMC_MEMCFG1 (4 banks)
    move    $s0, $zero              # low_mb
    move    $s1, $zero              # total_mb
    li      $t0, IMC_MEMCFG0_VA
    lw      $s2, 0($t0)
    andi    $a0, $s2, 0xFFFF
    jal     arcs_acc_bank
    nop
    srl     $a0, $s2, 16
    jal     arcs_acc_bank
    nop
    li      $t0, IMC_MEMCFG1_VA
    lw      $s2, 0($t0)
    andi    $a0, $s2, 0xFFFF
    jal     arcs_acc_bank
    nop
    srl     $a0, $s2, 16
    jal     arcs_acc_bank
    nop

    # Fallback to 64 MB if MEMCFG read zero
    bnez    $s0, aph_ram_ok
    nop
    li      $s0, 64
    li      $s1, 64
aph_ram_ok:
    li      $t0, ARCS_CFG_VA
    sll     $t1, $s0, 20            # low_ram_bytes
    sw      $t1, 0x00($t0)
    sw      $s1, 0x7C($t0)          # total_mb (for hinv)

    # Probe Newport NG1 at REX3 smask_x[0] (0xBF0F1300)
    li      $t1, NG1_PROBE_VA
    lw      $t2, 0($t1)             # save old value
    li      $t3, 0x12345678
    sw      $t3, 0($t1)
    lw      $t4, 0($t1)
    sw      $t2, 0($t1)             # restore
    move    $t5, $zero
    bne     $t4, $t3, aph_ng1_st
    nop
    li      $t5, 1
aph_ng1_st:
    sw      $t5, 0x04($t0)          # ng1_enabled

    # Copy "SGI-IP22" -> ARCS_CFG_VA + 0x08
    addiu   $a0, $t0, 0x08
    la      $a1, str_arcs_sysid_hw
    li      $a2, 47
    jal     arcs_strncpy_z
    nop

    # Choose human-readable board description from IMC_SYSID bit 4 (Fullhouse)
    li      $t1, IMC_SYSID_VA
    lw      $t2, 0($t1)
    andi    $t2, $t2, 0x10
    bnez    $t2, aph_desc_i2
    nop
    la      $a1, str_desc_indy
    b       aph_cp_desc
    nop
aph_desc_i2:
    la      $a1, str_desc_indigo2
aph_cp_desc:
    li      $t0, ARCS_CFG_VA
    addiu   $a0, $t0, 0x38
    li      $a2, 63
    jal     arcs_strncpy_z
    nop

    # Zero all 16 ARCS FD slots in guest RAM and mark FD 0/1 open
    li      $t0, ARCS_CFG_VA
    lw      $t0, 0x00($t0)
    li      $t1, 0x88000000
    addu    $t0, $t0, $t1
    addiu   $t0, $t0, -ARCS_ENV_TOP_OFF
    addiu   $t0, $t0, ARCS_FD_OFF
    move    $t2, $t0
    li      $t1, 512                # 16 * 32 bytes
aph_zfd:
    sw      $zero, 0($t2)
    addiu   $t2, $t2, 4
    addiu   $t1, $t1, -4
    bgtz    $t1, aph_zfd
    nop
    li      $t1, 1
    sw      $t1, 0x00($t0)          # FD 0 open (stdin)
    sw      $t1, 0x20($t0)          # FD 1 open (stdout)

    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# FV 3 (Halt), FV 4 (PowerDown), FV 8 (ReturnFromMain)
fv_halt:
    li      $t0, IOC2_PANEL_VA
    sb      $zero, 0($t0)
fvh_spin:
    b       fvh_spin
    nop

# FV 5 (Restart), FV 6 (Reboot), FV 7 (EnterInteractiveMode)
# Resets INT2/INT3, WDSC0, SQ, SCC0, clears all 48 R4400 TLB entries,
# invalidates host JIT/icache, and jumps cleanly to reset_entry.
fv_reboot:
    li      $t0, 0x30400000         # CU0|CU1|BEV=1, IE=0
    mtc0    $t0, $status
    mtc0    $zero, $cause
    mtc0    $zero, $wired
    mtc0    $zero, $compare

    # Mask INT2 (Fullhouse) & INT3 (Guinness) and clear timers
    li      $t0, INT2_BASE_VA
    sb      $zero, 0x07($t0)
    sb      $zero, 0x0F($t0)
    sb      $zero, 0x17($t0)
    sb      $zero, 0x1B($t0)
    li      $t1, 3
    sb      $t1, 0x23($t0)

    li      $t0, INT3_BASE_VA
    sb      $zero, 0x07($t0)
    sb      $zero, 0x0F($t0)
    sb      $zero, 0x17($t0)
    sb      $zero, 0x1B($t0)
    sb      $t1, 0x23($t0)

    # Reset HPC3 SCSI0 DMA & clear WD33C93B status IRQ
    li      $t0, SCSI0_DMA_CTRL
    li      $t1, 0x40               # HPC3_DMACTRL_RESET
    sw      $t1, 0($t0)
    li      $t0, SCSI0_REG_PTR
    li      $t1, 0x17
    sb      $t1, 0($t0)
    li      $t0, SCSI0_DATA
    lbu     $zero, 0($t0)

    # Reset HPC3 Ethernet DMA & clear SQ IRQs
    li      $t0, SQ_DMA_RESET_VA
    li      $t1, 3                  # SQ_RESET_BIT | SQ_CLR_INT
    sw      $t1, 0($t0)

    # Disable SCC0 interrupts (sync reg_ptr via RR0 read, WR9=0, WR1=0)
    # and drain any stale RX FIFO bytes so post-reboot console input is clean.
    li      $t0, SCC_A_CTL
    lbu     $zero, 0($t0)           # reset reg_ptr = 0
    li      $t1, 9
    sb      $t1, 0($t0)
    sb      $zero, 0($t0)
    li      $t1, 1
    sb      $t1, 0($t0)
    sb      $zero, 0($t0)
    li      $t2, SCC_A_DATA
fvr_scc_drain:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x01
    beqz    $t1, fvr_scc_b
    nop
    lbu     $zero, 0($t2)
    b       fvr_scc_drain
    nop
fvr_scc_b:
    li      $t0, SCC_B_CTL
    lbu     $zero, 0($t0)
    li      $t1, 1
    sb      $t1, 0($t0)
    sb      $zero, 0($t0)
    li      $t1, 3                  # Disable Ch B RX (WR3=0) so console routes back to Ch A
    sb      $t1, 0($t0)
    sb      $zero, 0($t0)

    # Clear all 48 R4400 TLB entries with unique invalid KSEG0 EntryHi tags
    mtc0    $zero, $pagemask
    mtc0    $zero, $entrylo0
    mtc0    $zero, $entrylo1
    li      $t0, 0                  # i = 0
    li      $t1, 48
    lui     $t2, 0x8000             # 0x80000000
fvr_tlb:
    mtc0    $t0, $index
    mtc0    $t2, $entryhi
    tlbwi
    addiu   $t0, $t0, 1
    addiu   $t2, $t2, 0x2000
    bne     $t0, $t1, fvr_tlb
    nop
    mtc0    $zero, $entryhi

    .word   0xBC010000
    j       reset_entry
    nop

# wdsc_read_capacity($a0=target) -> $v0 = nblocks (or 0 on error)
# Issues SCSI-2 READ CAPACITY(10) (0x25) via WD33C93B + HPC3 DMA into ARCS_VH_BUF_VA.
wdsc_read_capacity:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0

    # 8-byte DMA descriptor -> ARCS_VH_BUF_VA
    li      $t0, WDSC_DESC_VA
    li      $t1, 0x1FFFFFFF
    li      $t2, ARCS_VH_BUF_VA
    and     $t2, $t2, $t1
    sw      $t2, 0x00($t0)
    lui     $t3, 0x8000
    ori     $t3, $t3, 8
    sw      $t3, 0x04($t0)
    sw      $zero, 0x08($t0)

    and     $t2, $t0, $t1
    li      $t3, SCSI0_DMA_NBDP
    sw      $t2, 0($t3)
    li      $t3, SCSI0_DMA_CTRL
    li      $t2, 0x94
    sw      $t2, 0($t3)

    li      $a0, 0x17
    jal     wdsc_reg_read
    nop
    li      $a0, 0x01
    li      $a1, 0x80
    jal     wdsc_reg_write
    nop
    li      $a0, 0x02
    li      $a1, 0x80
    jal     wdsc_reg_write
    nop

    # 10-byte CDB: 0x25, 0,0,0,0,0,0,0,0,0
    li      $a0, 0x03
    li      $a1, 0x25               # READ CAPACITY(10)
    jal     wdsc_reg_write
    nop
    li      $t4, 0x04
wrc_zcdb:
    move    $a0, $t4
    move    $a1, $zero
    jal     wdsc_reg_write
    nop
    addiu   $t4, $t4, 1
    li      $t5, 0x0D
    bne     $t4, $t5, wrc_zcdb
    nop

    li      $a0, 0x0F
    move    $a1, $zero
    jal     wdsc_reg_write
    nop
    li      $a0, 0x10
    move    $a1, $zero
    jal     wdsc_reg_write
    nop
    li      $a0, 0x12
    move    $a1, $zero
    jal     wdsc_reg_write
    nop
    li      $a0, 0x13
    move    $a1, $zero
    jal     wdsc_reg_write
    nop
    li      $a0, 0x14
    li      $a1, 8
    jal     wdsc_reg_write
    nop
    li      $a0, 0x15
    move    $a1, $s0
    jal     wdsc_reg_write
    nop
    li      $a0, 0x18
    li      $a1, 0x09               # WD_CMD_SEL_NO_ATN
    jal     wdsc_reg_write
    nop

    li      $t0, SCSI0_ASR
    li      $t1, 0x00100000
wrc_poll:
    lbu     $t2, 0($t0)
    andi    $t2, $t2, 0x80
    bnez    $t2, wrc_int
    nop
    addiu   $t1, $t1, -1
    bnez    $t1, wrc_poll
    nop
    b       wrc_fail
    nop
wrc_int:
    li      $a0, 0x17
    jal     wdsc_reg_read
    nop
    li      $t0, 0x16
    bne     $v0, $t0, wrc_fail
    nop
    li      $a0, 0x0F
    jal     wdsc_reg_read
    nop
    bnez    $v0, wrc_fail
    nop
    li      $t0, ARCS_VH_BUF_VA
    lw      $v0, 0($t0)             # last_lba (BE)
    addiu   $v0, $v0, 1             # nblocks = last_lba + 1
    b       wrc_done
    nop
wrc_fail:
    move    $v0, $zero
wrc_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# arcs_strchr($a0=str, $a1=ch) -> $v0 = ptr or 0
arcs_strchr:
    move    $t0, $a0
ach_lp:
    lbu     $t1, 0($t0)
    beq     $t1, $a1, ach_hit
    nop
    beqz    $t1, ach_no
    nop
    addiu   $t0, $t0, 1
    b       ach_lp
    nop
ach_hit:
    move    $v0, $t0
    jr      $ra
    nop
ach_no:
    move    $v0, $zero
    jr      $ra
    nop

# arcs_copy_adv($a0=dst, $a1=src, $a2=end_limit) -> $v0 = new_dst (after NUL) or 0 if full
arcs_copy_adv:
    move    $t0, $a0
    move    $t1, $a1
aca_lp:
    sltu    $t2, $t0, $a2
    beqz    $t2, aca_full
    nop
    lbu     $t3, 0($t1)
    sb      $t3, 0($t0)
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    bnez    $t3, aca_lp
    nop
    move    $v0, $t0
    jr      $ra
    nop
aca_full:
    move    $v0, $zero
    jr      $ra
    nop

# arcs_boot_vh_ex($a0=unit, $a1=vh_name, $a2=argc, $a3=argv_ptrs) -> never returns on success, 0 on fail
# Loads an ELF32 or ECOFF binary from SGI Volume Header via polled WD33C93B,
# updates ARCS env vars (including ip2xboot disk workaround & sash /unix defaults),
# applies any key=val tokens from argv[1..], builds full argv[] & envp[] at
# ARCS_ARGV_VA (0x88000800), sets $sp = ram_top - 0x4000, and jumps to entry.
arcs_boot_vh_ex:
    addiu   $sp, $sp, -96
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    sw      $s6, 28($sp)
    sw      $s7, 32($sp)
    move    $s0, $a0                # unit
    move    $s1, $a1                # vh_name
    move    $s2, $a2                # in_argc
    move    $s3, $a3                # in_argv

    # Find vh_name in SGI Volume Header
    move    $a0, $s0
    move    $a1, $s1
    addiu   $a2, $sp, 36            # lbn_out
    addiu   $a3, $sp, 40            # sz_out
    jal     arcs_vh_find
    nop
    beqz    $v0, abve_fail
    nop

    lw      $t0, 36($sp)            # lbn
    lw      $s4, 40($sp)            # nbytes
    beqz    $s4, abve_fail
    nop
    addiu   $a2, $s4, 511
    srl     $a2, $a2, 9             # nsects
    move    $a0, $s0
    move    $a1, $t0
    li      $a3, ARCS_STAGE_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, abve_fail
    nop

    # Load ELF32 or ECOFF
    li      $a0, ARCS_STAGE_VA
    move    $a1, $s4
    jal     arcs_elf32_load
    nop
    bnez    $v0, abve_loaded
    nop
    li      $a0, ARCS_STAGE_VA
    move    $a1, $s4
    jal     arcs_ecoff_load
    nop
    beqz    $v0, abve_fail
    nop
abve_loaded:
    move    $s4, $v0                # entry_va

    # Determine default OSLoadPartition & OSLoadFilename:
    #   - sash / sashARCS on disk -> partition(0), /unix
    #   - ip2xboot on disk (!=4, !=6) -> partition(0), /netbsd (NetBSD/sgimips workaround)
    #   - cdrom(4) -> cdrom(4) partition(8), vh_name (or /unix for sashARCS)
    move    $a0, $s1
    la      $a1, vh_name_sash
    jal     arcs_strcmp
    nop
    beqz    $v0, abve_is_sash
    nop
    move    $a0, $s1
    la      $a1, vh_name_sasharcs
    jal     arcs_strcmp
    nop
    beqz    $v0, abve_is_sash
    nop

    # Non-sash (e.g. ip2xboot)
    li      $t0, 4
    beq     $s0, $t0, abve_cd_part
    nop
    li      $t0, 6
    beq     $s0, $t0, abve_cd_part
    nop
    # Disk ip2xboot: OSLoadPartition=disk(1)partition(0), OSLoadFilename=/netbsd
    la      $a0, ek_osloadpart
    la      $a1, ev_part
    jal     arcs_setenv
    nop
    la      $a0, ek_osloadfile
    la      $a1, ev_osloadfile
    jal     arcs_setenv
    nop
    b       abve_apply_kv
    nop

abve_cd_part:
    la      $a0, ek_osloadpart
    la      $a1, vh_part_cd4
    jal     arcs_setenv
    nop
    la      $a0, ek_osloadfile
    move    $a1, $s1
    jal     arcs_setenv
    nop
    b       abve_apply_kv
    nop

abve_is_sash:
    li      $t0, 4
    beq     $s0, $t0, abve_sash_cd
    nop
    la      $a0, ek_osloadpart
    la      $a1, ev_part            # scsi(0)disk(1)rdisk(0)partition(0)
    jal     arcs_setenv
    nop
    la      $a0, ek_syspart
    la      $a1, vh_part_dk1        # scsi(0)disk(1)rdisk(0)partition(8)
    jal     arcs_setenv
    nop
    b       abve_sash_fn
    nop
abve_sash_cd:
    la      $a0, ek_osloadpart
    la      $a1, vh_part_cd4
    jal     arcs_setenv
    nop
abve_sash_fn:
    la      $a0, ek_osloadfile
    la      $a1, str_unix_fn
    jal     arcs_setenv
    nop

abve_apply_kv:
    # Apply any key=val overrides in argv[1..in_argc-1] via arcs_setenv
    li      $s5, 1
abve_kv_lp:
    slt     $t0, $s5, $s2
    beqz    $t0, abve_build_av
    nop
    sll     $t0, $s5, 2
    addu    $t0, $s3, $t0
    lw      $s6, 0($t0)             # tok = argv[i]
    move    $a0, $s6
    li      $a1, 61                 # '='
    jal     arcs_strchr
    nop
    beqz    $v0, abve_kv_next
    nop
    beq     $v0, $s6, abve_kv_next
    nop
    # Copy key (up to 31 chars) to stack +44..+75
    subu    $t1, $v0, $s6           # klen
    sltiu   $t2, $t1, 32
    bnez    $t2, abve_kl_ok
    nop
    li      $t1, 31
abve_kl_ok:
    addiu   $a0, $sp, 44
    move    $a1, $s6
    move    $a2, $t1
    sw      $v0, 80($sp)            # save eq ptr
    jal     arcs_strncpy_z
    nop
    addiu   $t2, $sp, 44
    addu    $t2, $t2, $t1
    sb      $zero, 0($t2)           # ensure NUL
    addiu   $a0, $sp, 44            # key
    lw      $a1, 80($sp)
    addiu   $a1, $a1, 1             # val = eq + 1
    jal     arcs_setenv
    nop
abve_kv_next:
    addiu   $s5, $s5, 1
    b       abve_kv_lp
    nop

abve_build_av:
    # Build argv[] at ARCS_ARGV_VA (0x88000800), envp[] at +0x80, strings at +0x100..+0x700
    li      $s5, ARCS_ARGV_VA
    addiu   $s6, $s5, 0x100         # str_va cursor (0x88000900)
    addiu   $s7, $s5, 0x700         # str_end (0x88000F00, below WDSC_DESC_VA 0x0F40)
    move    $t9, $zero              # out_argc = 0
    sw      $zero, 84($sp)          # out_argc

    bgtz    $s2, abve_cp_av
    nop
    # Default single argv[0]
    li      $t0, 4
    beq     $s0, $t0, abve_def_cd4
    nop
    la      $a1, vh_arg0_dk1
    b       abve_def_go
    nop
abve_def_cd4:
    la      $a1, vh_arg0_cd4
abve_def_go:
    sw      $s6, 0($s5)
    move    $a0, $s6
    move    $a2, $s7
    jal     arcs_copy_adv
    nop
    beqz    $v0, abve_av_term
    nop
    move    $s6, $v0
    li      $t0, 1
    sw      $t0, 84($sp)
    b       abve_av_term
    nop

abve_cp_av:
    move    $t8, $zero              # i = 0
    sw      $zero, 80($sp)
abve_av_lp:
    lw      $t8, 80($sp)
    slt     $t0, $t8, $s2
    beqz    $t0, abve_av_term
    nop
    sltiu   $t0, $t8, 30
    beqz    $t0, abve_av_term
    nop
    sll     $t0, $t8, 2
    addu    $t1, $s3, $t0
    lw      $a1, 0($t1)             # src = in_argv[i]
    move    $a0, $s6                # dst = str_va
    move    $a2, $s7                # end
    jal     arcs_copy_adv
    nop
    beqz    $v0, abve_av_term
    nop
    lw      $t8, 80($sp)
    lw      $t9, 84($sp)
    sll     $t0, $t9, 2
    addu    $t0, $s5, $t0
    sw      $s6, 0($t0)             # argv[out_argc] = old str_va
    move    $s6, $v0
    addiu   $t9, $t9, 1
    sw      $t9, 84($sp)
    addiu   $t8, $t8, 1
    sw      $t8, 80($sp)
    b       abve_av_lp
    nop

abve_av_term:
    lw      $t9, 84($sp)
    sll     $t0, $t9, 2
    addu    $t0, $s5, $t0
    sw      $zero, 0($t0)           # argv[out_argc] = NULL

    # Build envp[] at ARCS_ARGV_VA + 0x80 from guest-RAM ARCS env table
    jal     arcs_env_base
    nop
    lw      $s2, ARCS_ENV_CNT_OFF($v0) # env_cnt
    move    $s3, $zero              # ei = 0
    sw      $zero, 88($sp)          # out_envc = 0
abve_ev_lp:
    beq     $s3, $s2, abve_ev_term
    nop
    lw      $t0, 88($sp)
    sltiu   $t1, $t0, 30
    beqz    $t1, abve_ev_term
    nop
    move    $a0, $s3
    jal     arcs_env_entry_addr
    nop
    move    $t4, $v0                # entry ptr (name=+0, val=+32)
    move    $t5, $s6                # start of "KEY=VAL"
    # Copy key (without trailing NUL)
    move    $t6, $t4
abve_ek:
    sltu    $t0, $s6, $s7
    beqz    $t0, abve_ev_term
    nop
    lbu     $t1, 0($t6)
    beqz    $t1, abve_eq
    nop
    sb      $t1, 0($s6)
    addiu   $s6, $s6, 1
    addiu   $t6, $t6, 1
    b       abve_ek
    nop
abve_eq:
    sltu    $t0, $s6, $s7
    beqz    $t0, abve_ev_term
    nop
    li      $t1, 61                 # '='
    sb      $t1, 0($s6)
    addiu   $s6, $s6, 1
    # Copy val + NUL
    move    $a0, $s6
    addiu   $a1, $t4, 32
    move    $a2, $s7
    jal     arcs_copy_adv
    nop
    beqz    $v0, abve_ev_term
    nop
    move    $s6, $v0
    lw      $t0, 88($sp)            # out_envc
    sll     $t1, $t0, 2
    addiu   $t2, $s5, 0x80
    addu    $t2, $t2, $t1
    sw      $t5, 0($t2)             # envp[out_envc] = start
    addiu   $t0, $t0, 1
    sw      $t0, 88($sp)
    addiu   $s3, $s3, 1
    b       abve_ev_lp
    nop

abve_ev_term:
    lw      $t0, 88($sp)
    sll     $t1, $t0, 2
    addiu   $t2, $s5, 0x80
    addu    $t2, $t2, $t1
    sw      $zero, 0($t2)           # envp[out_envc] = NULL

    # Transfer control with ARCS boot ABI: $a0=argc, $a1=argv, $a2=envp, $sp=ram_top-0x4000
    lw      $a0, 84($sp)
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

abve_fail:
    move    $v0, $zero
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    lw      $s5, 24($sp)
    lw      $s6, 28($sp)
    lw      $s7, 32($sp)
    addiu   $sp, $sp, 96
    jr      $ra
    nop

# arcs_boot_cmd_asm($a0=line_va)
# Handles bare "boot", "boot host:<file>", and explicit "boot [-f] <path> [args...]".
arcs_boot_cmd_asm:
    addiu   $sp, $sp, -240
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    # Stack layout: +24..+151 copy of arg line (128B), +152..+215 toks[16] (64B), +216..+227 parse out
    addiu   $s0, $a0, 4             # after "boot"
abc_skip:
    lbu     $t0, 0($s0)
    li      $t1, 32
    beq     $t0, $t1, abc_sp_n
    nop
    li      $t1, 9
    bne     $t0, $t1, abc_chk_bare
    nop
abc_sp_n:
    addiu   $s0, $s0, 1
    b       abc_skip
    nop

abc_chk_bare:
    bnez    $t0, abc_explicit
    nop

    # Bare "boot": try XFS /unix on disk(1) part(0) first (IRIX), then
    # cd4:ip2xboot, dk1:ip2xboot, dk1:sash, cd4:sashARCS.
    addiu   $s1, $sp, 152           # toks[]
    la      $t0, str_irix_arg0
    sw      $t0, 0($s1)
    la      $t0, str_irix_arg1
    sw      $t0, 4($s1)
    li      $a0, 1
    move    $a1, $zero              # part 0
    la      $a2, str_unix_fn
    li      $a3, 2
    move    $t9, $s1
    jal     arcs_boot_xfs_ex
    nop

    li      $a0, 4
    la      $a1, vh_name_ip2xboot
    move    $a2, $zero
    move    $a3, $zero
    jal     arcs_boot_vh_ex
    nop

    li      $a0, 1
    la      $a1, vh_name_ip2xboot
    move    $a2, $zero
    move    $a3, $zero
    jal     arcs_boot_vh_ex
    nop

    li      $a0, 4
    la      $a1, vh_name_sasharcs
    move    $a2, $zero
    move    $a3, $zero
    jal     arcs_boot_vh_ex
    nop

    la      $a0, str_boot_fail
    jal     arcs_puts_crlf
    nop
    b       abc_done
    nop

abc_explicit:
    # boot host:<file> -> Clean-Room Firmware HOSTFS [SIMH-HOSTFS]
    move    $a0, $s0
    la      $a1, str_host_pfx
    li      $a2, 5
    jal     arcs_strncmp
    nop
    bnez    $v0, abc_tok
    nop
    addiu   $a0, $s0, 5
    jal     arcs_hostfs_boot
    nop
    b       abc_done
    nop

abc_tok:
    # Copy arg string to stack +24 and tokenize into toks[] at +152
    addiu   $a0, $sp, 24
    move    $a1, $s0
    li      $a2, 127
    jal     arcs_strncpy_z
    nop

    addiu   $t0, $sp, 24            # cursor
    addiu   $s1, $sp, 152           # toks[]
    move    $s2, $zero              # ntok = 0
abc_tlp:
    sltiu   $t1, $s2, 16
    beqz    $t1, abc_tdone
    nop
abc_tsp:
    lbu     $t1, 0($t0)
    beqz    $t1, abc_tdone
    nop
    li      $t2, 32
    beq     $t1, $t2, abc_tspn
    nop
    li      $t2, 9
    bne     $t1, $t2, abc_tgot
    nop
abc_tspn:
    addiu   $t0, $t0, 1
    b       abc_tsp
    nop
abc_tgot:
    sll     $t2, $s2, 2
    addu    $t2, $s1, $t2
    sw      $t0, 0($t2)
    addiu   $s2, $s2, 1
abc_tend:
    lbu     $t1, 0($t0)
    beqz    $t1, abc_tdone
    nop
    li      $t2, 32
    beq     $t1, $t2, abc_tcut
    nop
    li      $t2, 9
    beq     $t1, $t2, abc_tcut
    nop
    addiu   $t0, $t0, 1
    b       abc_tend
    nop
abc_tcut:
    sb      $zero, 0($t0)
    addiu   $t0, $t0, 1
    b       abc_tlp
    nop

abc_tdone:
    beqz    $s2, abc_err
    nop
    # Skip leading "-f" if followed by another token
    li      $t0, 2
    slt     $t1, $s2, $t0
    bnez    $t1, abc_parse
    nop
    lw      $a0, 0($s1)
    la      $a1, str_dash_f
    jal     arcs_strcmp
    nop
    bnez    $v0, abc_parse
    nop
    addiu   $s1, $s1, 4
    addiu   $s2, $s2, -1

abc_parse:
    lw      $a0, 0($s1)             # path_tok = toks[0]
    addiu   $a1, $sp, 216           # &unit
    addiu   $a2, $sp, 220           # &part
    addiu   $a3, $sp, 224           # &fname
    jal     arcs_parse_path
    nop
    lw      $s3, 216($sp)           # unit
    lw      $t0, 224($sp)           # fname
    bnez    $t0, abc_have_fn
    nop
    lw      $t0, 0($s1)             # bare filename token
abc_have_fn:
    lbu     $t1, 0($t0)
    li      $t2, 47                 # skip leading '/'
    bne     $t1, $t2, abc_go_vh
    nop
    addiu   $t0, $t0, 1
abc_go_vh:
    lw      $t1, 220($sp)           # part
    li      $t2, 8
    bne     $t1, $t2, abc_try_xfs
    nop
    move    $a0, $s3                # unit
    move    $a1, $t0                # vh_name
    move    $a2, $s2                # argc
    move    $a3, $s1                # argv
    jal     arcs_boot_vh_ex
    nop
abc_try_xfs:
    lw      $a0, 216($sp)           # unit
    lw      $a1, 220($sp)           # part
    lw      $a2, 224($sp)           # fname
    bnez    $a2, abc_xfs_go
    nop
    lw      $a2, 0($s1)
abc_xfs_go:
    move    $a3, $s2                # argc
    sw      $s1, 228($sp)           # argv ptr passed via caller frame 228($sp) -> pass in $t9
    move    $t9, $s1
    jal     arcs_boot_xfs_ex
    nop
    # Final fallback: try VH on any partition if XFS missed
    lw      $a0, 216($sp)
    lw      $t0, 224($sp)
    bnez    $t0, abc_vh_fb
    nop
    lw      $t0, 0($s1)
abc_vh_fb:
    lbu     $t1, 0($t0)
    li      $t2, 47
    bne     $t1, $t2, abc_vh_fb2
    nop
    addiu   $t0, $t0, 1
abc_vh_fb2:
    move    $a1, $t0
    move    $a2, $s2
    move    $a3, $s1
    jal     arcs_boot_vh_ex
    nop

abc_err:
    la      $a0, str_boot_fail
    jal     arcs_puts_crlf
    nop
abc_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    addiu   $sp, $sp, 240
    jr      $ra
    nop

str_arcs_sysid_hw:  .asciiz "SGI-IP22"
str_desc_indy:      .asciiz "SGI Indy / Challenge S (IP24 Guinness)"
str_desc_indigo2:   .asciiz "SGI Indigo2 (IP22 Fullhouse)"
vh_name_sash:       .asciiz "sash"
vh_name_sasharcs:   .asciiz "sashARCS"
str_unix_fn:        .asciiz "/unix"
ev_yes:             .asciiz "Yes"
str_dash_f:         .asciiz "-f"
str_sash_arg0:      .asciiz "scsi(0)disk(1)rdisk(0)partition(8)sash"
str_sasharcs_arg0:  .asciiz "scsi(0)disk(1)rdisk(0)partition(8)sashARCS"
str_sash_arg1:      .asciiz "OSLoadPartition=scsi(0)disk(1)rdisk(0)partition(0)"
str_sash_arg2:      .asciiz "OSLoadFilename=/unix"
str_sash_arg3:      .asciiz "OSLoadOptions=auto"
str_boot_fail:      .asciiz "Boot failed: unable to load boot image from volume header\n"
str_irix_arg0:      .asciiz "dksc(0,1,0)/unix"
str_irix_arg1:      .asciiz "root=dks0d1s0"
ek_kernname:        .asciiz "Kernname"

.align 2
# ======================================================================
# Clean-Room Read-Only SGI XFS File Reader in Pure MIPS Assembly
# Source: [SGI-XFS] XFS Filesystem Structure Specification (superblock
#         magic 0x58465342 "XFSB", dinode "IN", dir2 shortform/block/leaf
#         "XD2B"/"XD2D", BMBT inline & B+tree "BMAP" extents).
# Workspace at XFS_WS_VA (0xA8F00000):
#   +0x00000: 512B superblock          +0x00200: parsed context struct
#   +0x00400: 2KB dinode buffer        +0x00C00: 256B path component
#   +0x01000: 64KB block buffer        +0x11000: 32KB extent array (2048 x 16B)
# Context struct (XFS_WS_VA + 0x200):
#   +0x00 unit         +0x04 part_lbn      +0x08 blksize    +0x0C blks_per_fsb
#   +0x10 agblocks     +0x14 inodesize     +0x18 inopblog   +0x1C agblklog
#   +0x20 cur_ino      +0x24 ext_cnt
# Extent entry (16B): +0x00 startoff_hi, +0x04 startoff_lo, +0x08 startblk, +0x0C blkcnt
# ======================================================================

# xfs_fsb_to_lba($a0=fsb_lo) -> $v0=disk_lba
xfs_fsb_to_lba:
    li      $t0, XFS_WS_VA
    addiu   $t0, $t0, 0x200         # ctx
    lw      $t1, 0x1C($t0)          # agblklog
    srlv    $t2, $a0, $t1           # ag = fsb >> agblklog
    li      $t3, 1
    sllv    $t3, $t3, $t1
    addiu   $t3, $t3, -1            # (1 << agblklog) - 1
    and     $t4, $a0, $t3           # agb
    lw      $t5, 0x10($t0)          # agblocks
    multu   $t2, $t5
    mflo    $t2
    addu    $t2, $t2, $t4           # total_fsb = ag * agblocks + agb
    lw      $t5, 0x0C($t0)          # blks_per_fsb
    multu   $t2, $t5
    mflo    $t2
    lw      $t5, 0x04($t0)          # part_lbn
    addu    $v0, $t5, $t2
    jr      $ra
    nop

# xfs_read_inode($a0=ino_lo) -> $v0=1 on valid "IN" v1/v2 inode, else 0
xfs_read_inode:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)

    li      $s0, XFS_WS_VA
    addiu   $s0, $s0, 0x200         # ctx
    lw      $t0, 0x1C($s0)          # agblklog
    lw      $t1, 0x18($s0)          # inopblog
    addu    $t2, $t0, $t1           # shift = agblklog + inopblog
    srlv    $t3, $a0, $t2           # ag = ino >> shift
    li      $t4, 1
    sllv    $t4, $t4, $t2
    addiu   $t4, $t4, -1
    and     $t5, $a0, $t4           # rel
    srlv    $t6, $t5, $t1           # agb = rel >> inopblog
    li      $t4, 1
    sllv    $t4, $t4, $t1
    addiu   $t4, $t4, -1
    and     $t7, $t5, $t4           # idx = rel & ((1 << inopblog) - 1)

    lw      $t8, 0x10($s0)          # agblocks
    multu   $t3, $t8
    mflo    $t3
    addu    $t3, $t3, $t6           # total_fsb = ag * agblocks + agb
    lw      $t8, 0x0C($s0)          # blks_per_fsb
    multu   $t3, $t8
    mflo    $t3
    lw      $t8, 0x04($s0)          # part_lbn
    addu    $s1, $t8, $t3           # blk_lba

    lw      $t8, 0x14($s0)          # inodesize
    multu   $t7, $t8
    mflo    $t7                     # byte_off = idx * inodesize
    srl     $t9, $t7, 9
    addu    $s1, $s1, $t9           # sector LBA
    andi    $s2, $t7, 511           # in-sector offset

    # Read nsects = ((in_sec + inodesize + 511) >> 9) into XFS_BLK_VA
    addu    $a2, $s2, $t8
    addiu   $a2, $a2, 511
    srl     $a2, $a2, 9
    lw      $a0, 0x00($s0)          # unit
    move    $a1, $s1                # lba
    li      $a3, XFS_WS_VA
    addiu   $a3, $a3, 0x1000        # XFS_BLK_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, xri_fail
    nop

    # Copy inodesize bytes from XFS_BLK_VA + in_sec -> XFS_INO_VA
    li      $t0, XFS_WS_VA
    addiu   $t1, $t0, 0x1000
    addu    $t1, $t1, $s2           # src
    addiu   $t2, $t0, 0x400         # dst = XFS_INO_VA
    lw      $t3, 0x14($s0)          # inodesize
xri_cp:
    beqz    $t3, xri_chk
    nop
    lbu     $t4, 0($t1)
    sb      $t4, 0($t2)
    addiu   $t1, $t1, 1
    addiu   $t2, $t2, 1
    addiu   $t3, $t3, -1
    b       xri_cp
    nop

xri_chk:
    li      $t0, XFS_WS_VA
    addiu   $t0, $t0, 0x400         # XFS_INO_VA
    lhu     $t1, 0($t0)             # di_magic
    li      $t2, 0x494E             # "IN"
    bne     $t1, $t2, xri_fail
    nop
    lbu     $t1, 4($t0)             # di_version
    li      $t2, 1
    beq     $t1, $t2, xri_ok
    nop
    li      $t2, 2
    bne     $t1, $t2, xri_fail
    nop
xri_ok:
    li      $v0, 1
    b       xri_done
    nop
xri_fail:
    move    $v0, $zero
xri_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# xfs_append_rec($a0=rec_ptr): decode 16B BMBT record and append to XFS_EXTS_VA
xfs_append_rec:
    li      $t0, XFS_WS_VA
    addiu   $t1, $t0, 0x200         # ctx
    lw      $t2, 0x24($t1)          # ext_cnt
    sltiu   $t3, $t2, 2048
    beqz    $t3, xar_done
    nop
    lw      $t4, 0($a0)             # w0
    lw      $t5, 4($a0)             # w1
    lw      $t6, 8($a0)             # w2
    lw      $t7, 12($a0)            # w3

    # startoff_hi = (w0 >> 9) & 0x003FFFFF
    srl     $t8, $t4, 9
    li      $t9, 0x003FFFFF
    and     $t8, $t8, $t9
    # startoff_lo = ((w0 & 0x1FF) << 23) | (w1 >> 9)
    andi    $t4, $t4, 0x01FF
    sll     $t4, $t4, 23
    srl     $t5, $t5, 9
    or      $t4, $t4, $t5
    # startblk_lo = (w2 << 11) | (w3 >> 21)
    sll     $t6, $t6, 11
    srl     $t5, $t7, 21
    or      $t6, $t6, $t5
    # blkcnt = w3 & 0x001FFFFF
    li      $t9, 0x001FFFFF
    and     $t7, $t7, $t9

    # dst = XFS_WS_VA + 0x11000 + ext_cnt * 16
    li      $t9, XFS_WS_VA
    lui     $t3, 0x0001
    ori     $t3, $t3, 0x1000
    addu    $t9, $t9, $t3
    sll     $t3, $t2, 4
    addu    $t9, $t9, $t3
    sw      $t8, 0($t9)             # startoff_hi
    sw      $t4, 4($t9)             # startoff_lo
    sw      $t6, 8($t9)             # startblk
    sw      $t7, 12($t9)            # blkcnt
    addiu   $t2, $t2, 1
    sw      $t2, 0x24($t1)
xar_done:
    jr      $ra
    nop

# xfs_collect_bmap_blk($a0=fsb_lo, $a1=depth) -> $v0=1/0
# Walks B+tree "BMAP" block (bounded depth <= 4; leaf blocks placed at
# XFS_BLK_VA + depth*4096 or single XFS_BLK_VA for level 0; supports up to
# 8 KB blocks at depth 0..3 within the 64 KB XFS_BLK_VA window).
xfs_collect_bmap_blk:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a1                # depth
    sltiu   $t0, $s0, 4
    beqz    $t0, xcb_fail
    nop

    jal     xfs_fsb_to_lba
    nop
    move    $a1, $v0                # lba
    li      $t0, XFS_WS_VA
    addiu   $t1, $t0, 0x200         # ctx
    lw      $a0, 0x00($t1)          # unit
    lw      $a2, 0x0C($t1)          # blks_per_fsb
    # Buffer = XFS_BLK_VA + depth * 16384
    sll     $t2, $s0, 14
    addiu   $s1, $t0, 0x1000
    addu    $s1, $s1, $t2           # blk_va
    move    $a3, $s1
    jal     wdsc_read_sectors
    nop
    bnez    $v0, xcb_fail
    nop

    lw      $t0, 0($s1)             # magic
    li      $t1, 0x424D4150         # "BMAP"
    bne     $t0, $t1, xcb_fail
    nop
    lhu     $s2, 4($s1)             # level
    lhu     $s3, 6($s1)             # numrecs
    move    $s4, $zero              # i = 0
    bnez    $s2, xcb_internal
    nop

xcb_leaf_lp:
    beq     $s4, $s3, xcb_ok
    nop
    sll     $t0, $s4, 4
    addiu   $a0, $s1, 24
    addu    $a0, $a0, $t0
    jal     xfs_append_rec
    nop
    addiu   $s4, $s4, 1
    b       xcb_leaf_lp
    nop

xcb_internal:
    # maxr = (blksize - 24) >> 4, ptr_off = 24 + maxr * 8
    li      $t0, XFS_WS_VA
    addiu   $t0, $t0, 0x200
    lw      $t1, 0x08($t0)          # blksize
    addiu   $t1, $t1, -24
    srl     $t1, $t1, 4             # maxr
    sll     $t1, $t1, 3             # maxr * 8
    addiu   $s2, $t1, 24            # ptr_off
xcb_int_lp:
    beq     $s4, $s3, xcb_ok
    nop
    sll     $t0, $s4, 3
    addu    $t0, $s2, $t0
    addu    $t0, $s1, $t0
    lw      $a0, 4($t0)             # child fsb_lo (BE 64-bit)
    addiu   $a1, $s0, 1
    jal     xfs_collect_bmap_blk
    nop
    beqz    $v0, xcb_fail
    nop
    addiu   $s4, $s4, 1
    b       xcb_int_lp
    nop

xcb_ok:
    li      $v0, 1
    b       xcb_done
    nop
xcb_fail:
    move    $v0, $zero
xcb_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

# xfs_collect_extents: decode fmt=2 (inline) or fmt=3 (B+tree) of XFS_INO_VA
xfs_collect_extents:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)

    li      $t0, XFS_WS_VA
    addiu   $t1, $t0, 0x200         # ctx
    sw      $zero, 0x24($t1)        # ext_cnt = 0
    addiu   $s0, $t0, 0x400         # XFS_INO_VA
    lbu     $t2, 5($s0)             # di_format
    li      $t3, 2
    beq     $t2, $t3, xce_inline
    nop
    li      $t3, 3
    beq     $t2, $t3, xce_btree
    nop
    b       xce_fail
    nop

xce_inline:
    lw      $s1, 76($s0)            # di_nextents
    move    $s2, $zero
xce_in_lp:
    beq     $s2, $s1, xce_ok
    nop
    sll     $t0, $s2, 4
    addiu   $a0, $s0, 100
    addu    $a0, $a0, $t0
    jal     xfs_append_rec
    nop
    addiu   $s2, $s2, 1
    b       xce_in_lp
    nop

xce_btree:
    lhu     $t0, 100($s0)           # level
    lhu     $s1, 102($s0)           # numrecs
    move    $s2, $zero
    bnez    $t0, xce_bt_int
    nop
xce_bt_leaf:
    beq     $s2, $s1, xce_ok
    nop
    sll     $t0, $s2, 4
    addiu   $a0, $s0, 104
    addu    $a0, $a0, $t0
    jal     xfs_append_rec
    nop
    addiu   $s2, $s2, 1
    b       xce_bt_leaf
    nop
xce_bt_int:
    li      $t0, XFS_WS_VA
    addiu   $t0, $t0, 0x200
    lw      $t1, 0x14($t0)          # inodesize
    addiu   $t1, $t1, -104
    srl     $t1, $t1, 4             # maxrecs
    sll     $t1, $t1, 3             # maxrecs * 8
    addiu   $s3, $t1, 104           # ptr_off
xce_bt_ilp:
    beq     $s2, $s1, xce_ok
    nop
    sll     $t0, $s2, 3
    addu    $t0, $s3, $t0
    addu    $t0, $s0, $t0
    lw      $a0, 4($t0)             # child fsb_lo
    move    $a1, $zero              # depth = 0
    jal     xfs_collect_bmap_blk
    nop
    beqz    $v0, xce_fail
    nop
    addiu   $s2, $s2, 1
    b       xce_bt_ilp
    nop

xce_ok:
    li      $v0, 1
    b       xce_done
    nop
xce_fail:
    move    $v0, $zero
xce_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# arcs_xfs_read_file($a0=unit, $a1=part, $a2=path, $a3=dst_va) -> $v0 = file_size or 0
arcs_xfs_read_file:
    addiu   $sp, $sp, -64
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    sw      $s6, 28($sp)
    sw      $s7, 32($sp)
    sw      $a0, 36($sp)            # unit
    sw      $a1, 40($sp)            # part
    sw      $a2, 44($sp)            # path
    sw      $a3, 48($sp)            # dst_va

    sltiu   $t0, $a0, 7
    beqz    $t0, axr_fail
    nop
    sltiu   $t0, $a1, 16
    beqz    $t0, axr_fail
    nop

    # Read SGI Volume Header sector 0 -> ARCS_VH_BUF_VA to find partition LBA
    move    $a1, $zero
    li      $a2, 1
    li      $a3, ARCS_VH_BUF_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, axr_fail
    nop
    li      $t0, ARCS_VH_BUF_VA
    lw      $t1, 0($t0)
    li      $t2, 0x0BE5A941
    bne     $t1, $t2, axr_fail
    nop
    lw      $t3, 40($sp)            # part
    sll     $t4, $t3, 3
    sll     $t5, $t3, 2
    addu    $t4, $t4, $t5           # part * 12
    addiu   $t4, $t4, 312
    addu    $t4, $t0, $t4
    lw      $t5, 0($t4)             # part_nblks
    lw      $s1, 4($t4)             # part_lbn
    beqz    $t5, axr_fail
    nop

    # Read XFS superblock at part_lbn -> XFS_WS_VA
    lw      $a0, 36($sp)            # unit
    move    $a1, $s1                # part_lbn
    li      $a2, 1
    li      $a3, XFS_WS_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, axr_fail
    nop

    li      $s0, XFS_WS_VA
    lw      $t0, 0($s0)             # sb_magicnum
    li      $t1, 0x58465342         # "XFSB"
    bne     $t0, $t1, axr_fail
    nop

    # Populate XFS_CTX_VA at XFS_WS_VA + 0x200
    addiu   $s2, $s0, 0x200
    lw      $t0, 36($sp)            # unit
    sw      $t0, 0x00($s2)
    sw      $s1, 0x04($s2)          # part_lbn
    lw      $t0, 4($s0)             # blksize
    sltiu   $t1, $t0, 512
    bnez    $t1, axr_fail
    nop
    li      $t1, 16385
    sltu    $t1, $t0, $t1
    beqz    $t1, axr_fail
    nop
    sw      $t0, 0x08($s2)          # blksize
    srl     $t0, $t0, 9
    sw      $t0, 0x0C($s2)          # blks_per_fsb
    lw      $t0, 84($s0)            # agblocks
    beqz    $t0, axr_fail
    nop
    sw      $t0, 0x10($s2)
    lhu     $t0, 104($s0)           # inodesize
    sltiu   $t1, $t0, 256
    bnez    $t1, axr_fail
    nop
    sltiu   $t1, $t0, 2049
    beqz    $t1, axr_fail
    nop
    sw      $t0, 0x14($s2)
    lbu     $t0, 123($s0)           # inopblog
    sw      $t0, 0x18($s2)
    lbu     $t0, 124($s0)           # agblklog
    sw      $t0, 0x1C($s2)
    lw      $t0, 60($s0)            # rootino lo (BE 64-bit at +56)
    sw      $t0, 0x20($s2)          # cur_ino

    # Walk path components from 44($sp)
    lw      $s3, 44($sp)            # p = path
axr_skip_sl:
    lbu     $t0, 0($s3)
    li      $t1, 47                 # '/'
    bne     $t0, $t1, axr_comp_lp
    nop
    addiu   $s3, $s3, 1
    b       axr_skip_sl
    nop

axr_comp_lp:
    lbu     $t0, 0($s3)
    beqz    $t0, axr_read_target
    nop
    # Copy next path component into XFS_COMP_VA (XFS_WS_VA + 0xC00), $s4 = clen
    li      $t1, XFS_WS_VA
    addiu   $t1, $t1, 0xC00
    move    $s4, $zero
axr_cp_comp:
    lbu     $t0, 0($s3)
    beqz    $t0, axr_comp_end
    nop
    li      $t2, 47                 # '/'
    beq     $t0, $t2, axr_comp_end
    nop
    sltiu   $t2, $s4, 250
    beqz    $t2, axr_comp_sk
    nop
    sb      $t0, 0($t1)
    addiu   $t1, $t1, 1
    addiu   $s4, $s4, 1
axr_comp_sk:
    addiu   $s3, $s3, 1
    b       axr_cp_comp
    nop
axr_comp_end:
    sb      $zero, 0($t1)
axr_skip_sl2:
    lbu     $t0, 0($s3)
    li      $t1, 47
    bne     $t0, $t1, axr_dir_lk
    nop
    addiu   $s3, $s3, 1
    b       axr_skip_sl2
    nop

axr_dir_lk:
    beqz    $s4, axr_comp_lp
    nop
    lw      $a0, 0x20($s2)          # cur_ino
    jal     xfs_read_inode
    nop
    beqz    $v0, axr_fail
    nop
    li      $t0, XFS_WS_VA
    addiu   $t0, $t0, 0x400         # XFS_INO_VA
    lhu     $t1, 2($t0)             # di_mode
    andi    $t1, $t1, 0xF000
    li      $t2, 0x4000             # S_IFDIR
    bne     $t1, $t2, axr_fail
    nop

    lbu     $t1, 5($t0)             # di_format
    li      $t2, 1
    beq     $t1, $t2, axr_dir_sf
    nop
    li      $t2, 2
    beq     $t1, $t2, axr_dir_ext
    nop
    li      $t2, 3
    beq     $t1, $t2, axr_dir_ext
    nop
    b       axr_fail
    nop

# Shortform directory (fmt == 1)
axr_dir_sf:
    lbu     $t2, 100($t0)           # cnt
    lbu     $t3, 101($t0)           # i8
    li      $t4, 106                # 102 + 4
    beqz    $t3, axr_sf_go
    nop
    li      $t4, 110                # 102 + 8
axr_sf_go:
    move    $t5, $zero              # i = 0
axr_sf_lp:
    beq     $t5, $t2, axr_fail
    nop
    addu    $t6, $t0, $t4           # entry ptr
    lbu     $t7, 0($t6)             # nlen
    bne     $t7, $s4, axr_sf_next
    nop
    # Compare name at $t6+3 with XFS_COMP_VA (len $s4)
    addiu   $a0, $t6, 3
    li      $a1, XFS_WS_VA
    addiu   $a1, $a1, 0xC00
    move    $a2, $s4
    sw      $t0, 52($sp)
    sw      $t2, 56($sp)
    sw      $t3, 60($sp)
    jal     arcs_strncmp
    nop
    lw      $t0, 52($sp)
    lw      $t2, 56($sp)
    lw      $t3, 60($sp)
    beqz    $v0, axr_sf_hit
    nop
axr_sf_next:
    addu    $t6, $t0, $t4
    lbu     $t7, 0($t6)
    addiu   $t4, $t4, 3
    addu    $t4, $t4, $t7
    addiu   $t4, $t4, 4
    beqz    $t3, axr_sf_n2
    nop
    addiu   $t4, $t4, 4
axr_sf_n2:
    addiu   $t5, $t5, 1
    b       axr_sf_lp
    nop
axr_sf_hit:
    addu    $t6, $t0, $t4
    lbu     $t7, 0($t6)
    addiu   $t6, $t6, 3
    addu    $t6, $t6, $t7           # ino bytes (may be unaligned!)
    beqz    $t3, axr_sf_r4
    nop
    addiu   $t6, $t6, 4             # skip high 4 bytes of 8B ino
axr_sf_r4:
    lbu     $t8, 0($t6)
    sll     $t8, $t8, 24
    lbu     $t9, 1($t6)
    sll     $t9, $t9, 16
    or      $t8, $t8, $t9
    lbu     $t9, 2($t6)
    sll     $t9, $t9, 8
    or      $t8, $t8, $t9
    lbu     $t9, 3($t6)
    or      $t8, $t8, $t9
    sw      $t8, 0x20($s2)          # cur_ino = matched ino
    b       axr_comp_lp
    nop

# Block / Leaf / Node directory (fmt == 2 or 3)
axr_dir_ext:
    jal     xfs_collect_extents
    nop
    beqz    $v0, axr_fail
    nop
    lw      $s5, 0x24($s2)          # ext_cnt
    move    $s6, $zero              # ei = 0
axr_de_lp:
    beq     $s6, $s5, axr_fail
    nop
    li      $t0, XFS_WS_VA
    lui     $t1, 0x0001
    ori     $t1, $t1, 0x1000
    addu    $t0, $t0, $t1
    sll     $t1, $s6, 4
    addu    $t0, $t0, $t1           # ext ptr
    lw      $t2, 0($t0)             # startoff_hi
    bnez    $t2, axr_de_next        # skip leaf/free blocks >= 32 GB
    nop
    lw      $t2, 4($t0)             # startoff_lo
    li      $t3, 0x00400000
    sltu    $t3, $t2, $t3
    beqz    $t3, axr_de_next
    nop
    lw      $t4, 8($t0)             # startblk
    lw      $t5, 12($t0)            # blkcnt
    sw      $t4, 52($sp)            # cur_fsb
    sw      $t5, 56($sp)            # rem_blks
axr_db_lp:
    lw      $t5, 56($sp)
    beqz    $t5, axr_de_next
    nop
    lw      $a0, 52($sp)
    jal     xfs_fsb_to_lba
    nop
    move    $a1, $v0                # lba
    lw      $a0, 0x00($s2)          # unit
    lw      $a2, 0x0C($s2)          # blks_per_fsb
    li      $a3, XFS_WS_VA
    addiu   $a3, $a3, 0x1000        # XFS_BLK_VA
    jal     wdsc_read_sectors
    nop
    bnez    $v0, axr_db_next
    nop

    li      $s7, XFS_WS_VA
    addiu   $s7, $s7, 0x1000        # blk
    lw      $t0, 0($s7)             # magic
    lw      $t2, 0x08($s2)          # blksize
    li      $t1, 0x58443242         # "XD2B"
    beq     $t0, $t1, axr_xd2b
    nop
    li      $t1, 0x58443244         # "XD2D"
    beq     $t0, $t1, axr_xd2d
    nop
    b       axr_db_next
    nop
axr_xd2b:
    addiu   $t3, $t2, -8
    addu    $t4, $s7, $t3
    lw      $t4, 0($t4)             # tcnt
    sll     $t4, $t4, 3
    subu    $t2, $t3, $t4           # end = blksize - 8 - tcnt * 8
axr_xd2d:
    sw      $t2, 60($sp)            # save end
    li      $t6, 16                 # pos = 16
axr_ent_lp:
    lw      $t2, 60($sp)
    addiu   $t3, $t6, 10
    sltu    $t4, $t2, $t3           # end < pos + 10?
    bnez    $t4, axr_db_next
    nop
    addu    $t5, $s7, $t6           # entry ptr
    lhu     $t7, 0($t5)             # freetag?
    li      $t8, 0xFFFF
    bne     $t7, $t8, axr_ent_data
    nop
    lhu     $t7, 2($t5)             # flen
    beqz    $t7, axr_db_next
    nop
    addu    $t6, $t6, $t7
    b       axr_ent_lp
    nop
axr_ent_data:
    lbu     $t7, 8($t5)             # nlen
    bne     $t7, $s4, axr_ent_next
    nop
    addiu   $a0, $t5, 9
    li      $a1, XFS_WS_VA
    addiu   $a1, $a1, 0xC00
    move    $a2, $s4
    move    $t9, $t6                # preserve pos across arcs_strncmp? arcs_strncmp uses $t0-$t1 only!
    jal     arcs_strncmp
    nop
    move    $t6, $t9
    addu    $t5, $s7, $t6
    lbu     $t7, 8($t5)
    bnez    $v0, axr_ent_next
    nop
    # Match! eino_lo = lw 4($t5)
    lw      $t8, 4($t5)
    sw      $t8, 0x20($s2)          # cur_ino = eino_lo
    b       axr_comp_lp
    nop
axr_ent_next:
    # rlen = (8 + 1 + nlen + 2 + 7) & ~7 = (nlen + 18) & 0xFFF8
    addiu   $t7, $t7, 18
    andi    $t7, $t7, 0xFFF8
    addu    $t6, $t6, $t7
    b       axr_ent_lp
    nop

axr_db_next:
    lw      $t4, 52($sp)
    addiu   $t4, $t4, 1
    sw      $t4, 52($sp)
    lw      $t5, 56($sp)
    addiu   $t5, $t5, -1
    sw      $t5, 56($sp)
    b       axr_db_lp
    nop
axr_de_next:
    addiu   $s6, $s6, 1
    b       axr_de_lp
    nop

# Read target regular file into dst_va (48($sp))
axr_read_target:
    lw      $a0, 0x20($s2)
    jal     xfs_read_inode
    nop
    beqz    $v0, axr_fail
    nop
    li      $t0, XFS_WS_VA
    addiu   $t0, $t0, 0x400         # XFS_INO_VA
    lhu     $t1, 2($t0)
    andi    $t1, $t1, 0xF000
    li      $t2, 0x8000             # S_IFREG
    bne     $t1, $t2, axr_fail
    nop
    lw      $t1, 56($t0)            # size_hi
    bnez    $t1, axr_fail
    nop
    lw      $s3, 60($t0)            # fsz = size_lo
    beqz    $s3, axr_fail
    nop
    li      $t1, 0x02000000         # cap at 32 MB
    sltu    $t2, $t1, $s3
    bnez    $t2, axr_fail
    nop

    jal     xfs_collect_extents
    nop
    beqz    $v0, axr_fail
    nop

    # Read each extent directly into dst_va + foff
    lw      $s4, 48($sp)            # dst_va
    lw      $s5, 0x24($s2)          # ext_cnt
    move    $s6, $zero              # ei = 0
axr_rd_lp:
    beq     $s6, $s5, axr_ok
    nop
    li      $t0, XFS_WS_VA
    lui     $t1, 0x0001
    ori     $t1, $t1, 0x1000
    addu    $t0, $t0, $t1
    sll     $t1, $s6, 4
    addu    $t0, $t0, $t1
    lw      $t2, 0($t0)             # startoff_hi
    bnez    $t2, axr_rd_next
    nop
    lw      $t2, 4($t0)             # startoff_lo
    lw      $t3, 0x08($s2)          # blksize
    multu   $t2, $t3
    mflo    $t4                     # foff = startoff_lo * blksize
    sltu    $t5, $t4, $s3           # foff < fsz?
    beqz    $t5, axr_rd_next
    nop
    lw      $t6, 12($t0)            # blkcnt
    multu   $t6, $t3
    mflo    $t6                     # bytes = blkcnt * blksize
    subu    $t7, $s3, $t4           # rem = fsz - foff
    sltu    $t8, $t7, $t6
    beqz    $t8, axr_rd_szok
    nop
    move    $t6, $t7                # bytes = min(bytes, fsz - foff)
axr_rd_szok:
    sw      $t4, 52($sp)            # foff
    sw      $t6, 56($sp)            # bytes
    lw      $a0, 8($t0)             # startblk
    jal     xfs_fsb_to_lba
    nop
    move    $a1, $v0                # lba
    lw      $t4, 52($sp)            # foff
    lw      $t6, 56($sp)            # bytes
    addiu   $a2, $t6, 511
    srl     $a2, $a2, 9             # nsects (whole sectors; stage buffer has headroom)
    lw      $a0, 0x00($s2)          # unit
    addu    $a3, $s4, $t4           # dst_va + foff
    jal     wdsc_read_sectors
    nop
    bnez    $v0, axr_fail
    nop
axr_rd_next:
    addiu   $s6, $s6, 1
    b       axr_rd_lp
    nop

axr_ok:
    move    $v0, $s3                # return fsz
    b       axr_done
    nop
axr_fail:
    move    $v0, $zero
axr_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    lw      $s5, 24($sp)
    lw      $s6, 28($sp)
    lw      $s7, 32($sp)
    addiu   $sp, $sp, 64
    jr      $ra
    nop

# arcs_boot_xfs_ex($a0=unit, $a1=part, $a2=fname, $a3=argc, $t9=argv_ptrs)
# Reads an XFS binary (e.g. IRIX /unix) into ARCS_STAGE_VA via polled WD33C93B,
# loads it via arcs_elf32_load / arcs_ecoff_load, sets OSLoadPartition /
# OSLoadFilename / Kernname, builds argv[] & envp[], and jumps to entry.
arcs_boot_xfs_ex:
    addiu   $sp, $sp, -48
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a0                # unit
    move    $s1, $a2                # fname
    move    $s2, $a3                # argc
    move    $s3, $t9                # argv_ptrs

    li      $a3, ARCS_STAGE_VA
    jal     arcs_xfs_read_file
    nop
    beqz    $v0, abxe_fail
    nop
    move    $s4, $v0                # fsz

    li      $a0, ARCS_STAGE_VA
    move    $a1, $s4
    jal     arcs_elf32_load
    nop
    bnez    $v0, abxe_loaded
    nop
    li      $a0, ARCS_STAGE_VA
    move    $a1, $s4
    jal     arcs_ecoff_load
    nop
    beqz    $v0, abxe_fail
    nop
abxe_loaded:
    move    $s4, $v0                # entry_va
    la      $a0, ek_osloadpart
    la      $a1, ev_part
    jal     arcs_setenv
    nop
    la      $a0, ek_osloadfile
    move    $a1, $s1
    jal     arcs_setenv
    nop
    la      $a0, ek_kernname
    move    $a1, $s1
    jal     arcs_setenv
    nop
    # Jump into shared argv/envp builder & launcher inside arcs_boot_vh_ex
    # (expects $s0=unit, $s1=fname, $s2=argc, $s3=argv_ptrs, $s4=entry_va,
    #  and a 96-byte stack frame — adjust frame cleanly by branching to helper).
    addiu   $sp, $sp, -48           # expand to 96B frame expected by abve_apply_kv
    b       abve_apply_kv
    nop

abxe_fail:
    move    $v0, $zero
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    addiu   $sp, $sp, 48
    jr      $ra
    nop
