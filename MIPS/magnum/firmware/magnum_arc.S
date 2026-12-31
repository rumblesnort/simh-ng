# magnum_arc.S: Clean-room ARC 1.2 Firmware for MIPS Magnum R4000 (Little-Endian)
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
#   [ARC]        Advanced RISC Computing Specification, Version 1.2 (1992)
#                - §4.2 SystemParameterBlock (SPB) at 0x80001000
#                - §4.3 Firmware Vector table (37 entries, indices 0..36)
#   [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) Architecture
#   [NCR53C94]   NCR 53C94 / 53C95 / 53C96 Advanced SCSI Controller Data Manual
#   [R4400UM]    MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich)
#   [NS16550A]   National Semiconductor PC16550D UART Datasheet
#   [MC146818]   Motorola MC146818A / Dallas DS1287 RTC Datasheet

# Virtual addresses mapped by wired TLB entry 0 (VA 0xE0000000 -> PA 0x80000000)
.equ R4030_REV_VA,    0xE0000008
.equ DMA0_MODE,       0xE0000100
.equ DMA0_ENABLE,     0xE0000108
.equ DMA0_COUNT,      0xE0000110
.equ DMA0_ADDR,       0xE0000118
.equ ASC_BASE,        0xE0002000
.equ RTC_INDEX,       0xE0004000
.equ RTC_DATA,        0xE0004001
.equ COM1_BASE,       0xE0006000
.equ COM1_RBR,        0xE0006000
.equ COM1_THR,        0xE0006000
.equ COM1_LSR,        0xE0006005
.equ HOSTFS_BASE,     0xE000E000     # Clean-room Firmware HOSTFS doorbell [SIMH-HOSTFS]
.equ HOSTFS_MAGIC,    0x48463031
.equ LED_VA,          0xE000F000

# NCR 53C94 register offsets (1-byte stride) [NCR53C94]
.equ ASC_TCLO,        0x00
.equ ASC_TCMD,        0x01
.equ ASC_FIFO,        0x02
.equ ASC_CMD,         0x03
.equ ASC_STAT,        0x04
.equ ASC_INTR,        0x05
.equ ASC_CFG1,        0x08
.equ ASC_TCHI,        0x0E

# ARC RAM layout (KSEG0 cached)
.equ ARC_SPB_BASE,    0x80001000
.equ ARC_SPB_SIG,     0x53435241     # "ARCS" little-endian
.equ ARC_FV_BASE,     0x80001100     # 37 * 4 = 148 bytes
.equ ARC_PV_BASE,     0x80001200     # 32 * 4 = 128 bytes
.equ ARC_RB_BASE,     0x80001300     # RestartBlock
.equ ARC_SYSID_BASE,  0x80001380     # 20 bytes (VendorId[8] + ProductId[8])
.equ ARC_MEMDESC_VA,  0x80001400     # 4 x 12-byte MEMORY_DESCRIPTOR
.equ ARC_COMP_BASE,   0x80003000     # ConfigurationTree nodes (0x40 bytes each, up to 64)
.equ ARC_TIME_BASE,   0x80001800     # TIME_FIELDS (16 bytes)
.equ ARC_FILEINFO_VA, 0x80001820     # FILE_INFORMATION
.equ ARC_DISPLAY_VA,  0x80001880     # ARC_DISPLAY_STATUS (16 bytes)
.equ ARC_FD_TABLE,    0x80001900     # 8 x 24-byte FD slots
.equ ARC_ISO_STATE,   0x80001A00     # +0: root_lba, +4: root_len, +8: mounted
.equ ARC_RAW_CD_OFF,  0x80001A20     # +0: current byte offset on raw CD fd 2
.equ ARC_RAM_BYTES,   0x80001A28     # Dynamically probed guest RAM size (bytes)
.equ ARC_STAGE_VA,    0x80001A2C     # Dynamic top-1MB uncached DMA scratch VA
.equ ARC_LDR_VA,      0x80001A30     # Dynamic 1MB COFF/PE staging VA (top - 2MB)
.equ ARC_LDR_MAX,     0x00100000     # 1 MB staging window for SETUPLDR/OSLOADER
.equ HFS_STAGE_MIN,   0x00800000     # 8 MB floor for dynamic HOSTFS staging
.equ ARC_LINEBUF,     0x80002000
.equ ARC_PATHBUF,     0x80002100
.equ ARC_ARGV_BASE,   0x80002200
.equ ARC_ENVP_BASE,   0x80002300
.equ ARC_RELTIME_VA,  0x80002400
.equ WS_HFS_REQ,      0xA0002500     # 64-byte HOSTFS_REQ (PA 0x00002500)
.equ WS_HFS_NAME,     0xA0002580     # 256-byte READDIR/magic buffer (PA 0x00002580)
.equ WS_HFS_PATH,     0xA0002680     # 256-byte relative path buffer (PA 0x00002680)
.equ WS_ENV_OSPART,   0xA0002780     # 64-byte dynamic OSLOADPARTITION buffer
.equ WS_ENV_OSFILE,   0xA00027C0     # 64-byte dynamic OSLOADFILENAME buffer
.equ WS_HFS_RAW,      0x80100000     # Flat raw binary load address (PA 0x00100000)
.equ ARC_STACK_TOP,   0x8000FFF0

# ARC status codes [ARC] §4.1
.equ ESUCCESS,        0
.equ EBADF,           2
.equ EINVAL,          7
.equ EIO,             8
.equ ENOENT,          12
.equ ENODEV,          14

# Default CD-ROM SCSI target ID
.equ CD_SCSI_ID,      4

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
    li      $t0, 0x0001E000
    mtc0    $t0, $pagemask
    li      $t0, 0xE0000000
    mtc0    $t0, $entryhi
    li      $t0, 0x02000017         # PFN 0x80000, C=2 (UC), D=1, V=1, G=1
    mtc0    $t0, $entrylo0
    li      $t0, 0x02000417         # PFN 0x80010, C=2 (UC), D=1, V=1, G=1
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

    # Initialize COM1, NCR 53C94 SCSI, and ARC 1.2 tables
    jal     uart_init
    nop
    jal     asc_init
    nop
    jal     arc_init_spb
    nop

    # Stream dynamic clean-room boot banner via BN01 MMIO (VA 0xE000E010) [FB-021]
    li      $s0, 0xE000E010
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
    jal     arc_putchar
    nop
    li      $a0, 10
banner_bn_ch:
    jal     arc_putchar
    nop
    b       banner_bn_loop
    nop
banner_bn_done:
    la      $a0, str_banner_ftr
    jal     arc_puts
    nop
    b       banner_done
    nop

banner_fallback:
    # Banner fallback
    la      $a0, str_banner
    jal     arc_puts
    nop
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
banner_done:

    # Diagnostic LED = 0x00 (ready)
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
    beqz    $k1, exc_normal
    nop
    # RAM probe Data Bus Error: clear EXL and return to probe_ram_size via $s3
    move    $k1, $zero
    mfc0    $k0, $status
    li      $t8, ~2
    and     $k0, $k0, $t8
    mtc0    $k0, $status
    jr      $s3
    nop
exc_normal:
    move    $k0, $ra
    move    $k1, $v0
    la      $a0, str_exc
    jal     arc_puts
    nop
    mfc0    $a0, $cause
    jal     arc_puthex32
    nop
    la      $a0, str_epc
    jal     arc_puts
    nop
    mfc0    $a0, $epc
    jal     arc_puthex32
    nop
    la      $a0, str_bv
    jal     arc_puts
    nop
    mfc0    $a0, $badvaddr
    jal     arc_puthex32
    nop
    la      $a0, str_ra_dbg
    jal     arc_puts
    nop
    move    $a0, $k0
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
    sb      $zero, 1($t0)           # IER = 0 (polled)
    li      $t1, 0x80
    sb      $t1, 3($t0)             # LCR = DLAB
    li      $t1, 0x01
    sb      $t1, 0($t0)             # DLL = 1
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
# Initialize NCR 53C94 SCSI controller at 0xE0002000 [NCR53C94]
# ----------------------------------------------------------------------------
asc_init:
    li      $t0, ASC_BASE
    li      $t1, 0x02               # Reset Chip
    sb      $t1, ASC_CMD($t0)
    li      $t1, 0x47               # SRD=1 | MYID=7
    sb      $t1, ASC_CFG1($t0)
    li      $t1, 0x01               # Flush FIFO
    sb      $t1, ASC_CMD($t0)
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# scsi_read_blocks($a0=target, $a1=lba512, $a2=count512, $a3=dst_va) -> $v0
# Returns 0 on success, non-zero on error. Uses R4030 DMA ch 0 + NCR 53C94.
# ----------------------------------------------------------------------------
scsi_read_blocks:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a0                # target
    move    $s1, $a1                # lba512
    move    $s2, $a2                # count512
    move    $s3, $a3                # dst_va

srb_next:
    blez    $s2, srb_ok
    nop
    # Clamp single transfer to 64 blocks (32 KB)
    li      $s4, 64
    slt     $t0, $s4, $s2
    bnez    $t0, srb_go
    nop
    move    $s4, $s2
srb_go:
    # Flush FIFO and clear pending IRQ
    li      $t0, ASC_BASE
    li      $t1, 0x01
    sb      $t1, ASC_CMD($t0)
    lbu     $t1, ASC_INTR($t0)

    # Set target ID
    sb      $s0, ASC_STAT($t0)      # Write offset 4 = dest ID

    # Put READ(10) CDB into FIFO
    li      $t1, 0x28               # READ(10)
    sb      $t1, ASC_FIFO($t0)
    sb      $zero, ASC_FIFO($t0)    # LUN/flags
    srl     $t1, $s1, 24
    sb      $t1, ASC_FIFO($t0)      # LBA[31:24]
    srl     $t1, $s1, 16
    sb      $t1, ASC_FIFO($t0)      # LBA[23:16]
    srl     $t1, $s1, 8
    sb      $t1, ASC_FIFO($t0)      # LBA[15:8]
    sb      $s1, ASC_FIFO($t0)      # LBA[7:0]
    sb      $zero, ASC_FIFO($t0)    # reserved
    srl     $t1, $s4, 8
    sb      $t1, ASC_FIFO($t0)      # len[15:8]
    sb      $s4, ASC_FIFO($t0)      # len[7:0]
    sb      $zero, ASC_FIFO($t0)    # control

    # Select without ATN (0x41)
    li      $t1, 0x41
    sb      $t1, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)
    andi    $t3, $t2, 0x20          # INT_DIS => target missing
    bnez    $t3, srb_err
    nop

    # Compute byte count = s4 * 512
    sll     $t4, $s4, 9

    # Program R4030 DMA ch 0 (dev -> mem)
    li      $t5, 0x1FFFFFFF
    and     $t5, $s3, $t5           # physical address
    li      $t6, DMA0_ADDR
    sw      $t5, 0($t6)
    li      $t6, DMA0_COUNT
    sw      $t4, 0($t6)
    li      $t6, DMA0_ENABLE
    li      $t7, 0x03               # ENABLE | DEV_TO_MEM
    sw      $t7, 0($t6)

    # Program NCR 53C94 transfer count & issue DMA Transfer Information (0x90)
    sb      $t4, ASC_TCLO($t0)
    srl     $t7, $t4, 8
    sb      $t7, ASC_TCMD($t0)
    srl     $t7, $t4, 16
    sb      $t7, ASC_TCHI($t0)
    li      $t7, 0x90               # DMA | TI
    sb      $t7, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)

    # Complete command: Initiator Command Complete (0x11)
    li      $t7, 0x11
    sb      $t7, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)
    li      $t7, 0x01               # Flush status/msg FIFO
    sb      $t7, ASC_CMD($t0)

    # Message Accepted (0x12) to disconnect cleanly
    li      $t7, 0x12
    sb      $t7, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)

    # Advance
    addu    $s1, $s1, $s4
    subu    $s2, $s2, $s4
    addu    $s3, $s3, $t4
    b       srb_next
    nop

srb_ok:
    li      $v0, 0
    b       srb_ret
    nop
srb_err:
    li      $v0, 1
srb_ret:
    lw      $s4, 20($sp)
    lw      $s3, 16($sp)
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# probe_ram_size(): Dynamically probe RAM via KSEG1 DBE (16 MB .. 256 MB)
# Stores ARC_RAM_BYTES, ARC_STAGE_VA (top 1 MB UC), ARC_LDR_VA (top - 2 MB).
# ----------------------------------------------------------------------------
probe_ram_size:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s3, 4($sp)

    li      $t0, 0x01000000         # Start probing at 16 MB
    li      $t3, 0x10000000         # Max 256 MB (below 0x1FC00000 ROM)
    la      $s3, prs_done
prs_loop:
    beq     $t0, $t3, prs_done
    nop
    li      $t1, 0xA0000000
    or      $t1, $t1, $t0
    li      $k1, 1                  # Arm DBE probe handler
    lw      $t2, 0($t1)
    move    $k1, $zero
    li      $t2, 0x00100000         # +1 MB
    addu    $t0, $t0, $t2
    b       prs_loop
    nop
prs_done:
    move    $k1, $zero
    li      $t1, ARC_RAM_BYTES
    sw      $t0, 0($t1)
    # ARC_STAGE_VA = 0xA0000000 + (ram_bytes - 0x00100000)
    li      $t2, 0x00100000
    subu    $t3, $t0, $t2
    li      $t4, 0xA0000000
    or      $t4, $t4, $t3
    li      $t1, ARC_STAGE_VA
    sw      $t4, 0($t1)
    # ARC_LDR_VA = 0x80000000 + (ram_bytes - 0x00200000)
    li      $t2, 0x00200000
    subu    $t3, $t0, $t2
    li      $t4, 0x80000000
    or      $t4, $t4, $t3
    li      $t1, ARC_LDR_VA
    sw      $t4, 0($t1)

    lw      $s3, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# scsi_read_capacity($a0=target) -> $v0=size_bytes (clamped to 0xFFFFFE00; 0=err)
# Uses SCSI-2 READ CAPACITY(10) (opcode 0x25) via NCR 53C94 + R4030 DMA ch 0.
# ----------------------------------------------------------------------------
scsi_read_capacity:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0

    li      $t0, ASC_BASE
    li      $t1, 0x01               # Flush FIFO
    sb      $t1, ASC_CMD($t0)
    lbu     $t1, ASC_INTR($t0)
    sb      $s0, ASC_STAT($t0)      # Dest ID

    # 10-byte READ CAPACITY(10) CDB: 0x25, 0..0
    li      $t1, 0x25
    sb      $t1, ASC_FIFO($t0)
    li      $t2, 9
src_cdb:
    sb      $zero, ASC_FIFO($t0)
    addiu   $t2, $t2, -1
    bnez    $t2, src_cdb
    nop

    li      $t1, 0x41               # Select without ATN
    sb      $t1, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)
    andi    $t3, $t2, 0x20          # INT_DIS => target missing
    bnez    $t3, src_err
    nop

    # Program R4030 DMA ch 0 (8 bytes into ARC_STAGE_VA)
    li      $t4, ARC_STAGE_VA
    lw      $t4, 0($t4)
    li      $t5, 0x1FFFFFFF
    and     $t5, $t4, $t5
    li      $t6, DMA0_ADDR
    sw      $t5, 0($t6)
    li      $t6, DMA0_COUNT
    li      $t7, 8
    sw      $t7, 0($t6)
    li      $t6, DMA0_ENABLE
    li      $t7, 0x03               # ENABLE | DEV_TO_MEM
    sw      $t7, 0($t6)

    li      $t7, 8
    sb      $t7, ASC_TCLO($t0)
    sb      $zero, ASC_TCMD($t0)
    sb      $zero, ASC_TCHI($t0)
    li      $t7, 0x90               # DMA | Transfer Information
    sb      $t7, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)

    li      $t7, 0x11               # Initiator Command Complete
    sb      $t7, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)
    li      $t7, 0x01               # Flush FIFO
    sb      $t7, ASC_CMD($t0)
    li      $t7, 0x12               # Message Accepted
    sb      $t7, ASC_CMD($t0)
    lbu     $t2, ASC_INTR($t0)

    # Parse big-endian last_lba[0..3] and block_size[4..7]
    lbu     $t1, 0($t4)
    sll     $t1, $t1, 24
    lbu     $t2, 1($t4)
    sll     $t2, $t2, 16
    or      $t1, $t1, $t2
    lbu     $t2, 2($t4)
    sll     $t2, $t2, 8
    or      $t1, $t1, $t2
    lbu     $t2, 3($t4)
    or      $t1, $t1, $t2
    addiu   $t1, $t1, 1             # total blocks = last_lba + 1
    beqz    $t1, src_err
    nop

    lbu     $t3, 4($t4)
    sll     $t3, $t3, 24
    lbu     $t2, 5($t4)
    sll     $t2, $t2, 16
    or      $t3, $t3, $t2
    lbu     $t2, 6($t4)
    sll     $t2, $t2, 8
    or      $t3, $t3, $t2
    lbu     $t2, 7($t4)
    or      $t3, $t3, $t2
    beqz    $t3, src_err
    nop

    multu   $t1, $t3
    mfhi    $t5
    bnez    $t5, src_clamp
    nop
    mflo    $v0
    b       src_ret
    nop
src_clamp:
    li      $v0, 0xFFFFFE00         # Clamp >= 4 GB capacity to u32 sector-aligned max
    b       src_ret
    nop
src_err:
    li      $v0, 0
src_ret:
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# ISO-9660 reader helpers (uses CD_SCSI_ID, 2048B sectors = 4 x 512B blocks)
# ----------------------------------------------------------------------------
iso_mount:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    # Read PVD at ISO sector 16 => lba512 = 64, count = 4
    li      $a0, CD_SCSI_ID
    li      $a1, 64
    li      $a2, 4
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, im_fail
    nop
    # Verify "CD001" at +1..+5
    li      $t0, ARC_STAGE_VA
    lw      $t0, 0($t0)
    lbu     $t1, 1($t0)
    li      $t2, 0x43               # 'C'
    bne     $t1, $t2, im_fail
    nop
    lbu     $t1, 2($t0)
    li      $t2, 0x44               # 'D'
    bne     $t1, $t2, im_fail
    nop
    # Root dir record is at +156; LBA LE at +158, len LE at +166
    lbu     $t1, 158($t0)
    lbu     $t2, 159($t0)
    sll     $t2, $t2, 8
    or      $t1, $t1, $t2
    lbu     $t2, 160($t0)
    sll     $t2, $t2, 16
    or      $t1, $t1, $t2
    lbu     $t2, 161($t0)
    sll     $t2, $t2, 24
    or      $t1, $t1, $t2
    lbu     $t3, 166($t0)
    lbu     $t2, 167($t0)
    sll     $t2, $t2, 8
    or      $t3, $t3, $t2
    lbu     $t2, 168($t0)
    sll     $t2, $t2, 16
    or      $t3, $t3, $t2
    lbu     $t2, 169($t0)
    sll     $t2, $t2, 24
    or      $t3, $t3, $t2

    li      $t4, ARC_ISO_STATE
    sw      $t1, 0($t4)             # root_lba (2048B)
    sw      $t3, 4($t4)             # root_len
    li      $t5, 1
    sw      $t5, 8($t4)             # mounted = 1
    li      $v0, 0
    b       im_ret
    nop
im_fail:
    li      $v0, 1
im_ret:
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# iso_name_match($a0=iso_name, $a1=iso_len, $a2=query_cstr) -> $v0 (1=match)
# Case-insensitive, stops ISO name at ';' and query at '\0', '\\', or '/'
iso_name_match:
inm_loop:
    lbu     $t1, 0($a2)
    beqz    $t1, inm_qend
    nop
    li      $t2, 0x5C               # '\\'
    beq     $t1, $t2, inm_qend
    nop
    li      $t2, 0x2F               # '/'
    beq     $t1, $t2, inm_qend
    nop
    beqz    $a1, inm_no
    nop
    lbu     $t0, 0($a0)
    li      $t2, 0x3B               # ';'
    beq     $t0, $t2, inm_no
    nop
    # uppercase $t0
    li      $t2, 0x61               # 'a'
    sltu    $t3, $t0, $t2
    bnez    $t3, inm_u1
    nop
    li      $t2, 0x7A               # 'z'
    sltu    $t3, $t2, $t0
    bnez    $t3, inm_u1
    nop
    addiu   $t0, $t0, -32
inm_u1:
    # uppercase $t1
    li      $t2, 0x61
    sltu    $t3, $t1, $t2
    bnez    $t3, inm_u2
    nop
    li      $t2, 0x7A
    sltu    $t3, $t2, $t1
    bnez    $t3, inm_u2
    nop
    addiu   $t1, $t1, -32
inm_u2:
    bne     $t0, $t1, inm_no
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, -1
    addiu   $a2, $a2, 1
    b       inm_loop
    nop
inm_qend:
    beqz    $a1, inm_yes
    nop
    lbu     $t0, 0($a0)
    li      $t2, 0x3B               # ';'
    beq     $t0, $t2, inm_yes
    nop
    b       inm_no
    nop
inm_yes:
    li      $v0, 1
    jr      $ra
    nop
inm_no:
    li      $v0, 0
    jr      $ra
    nop

# iso_find_in_dir($a0=dir_lba2k, $a1=dir_len, $a2=name_cstr) -> $v0=file_lba2k (0=not found), $v1=file_len
iso_find_in_dir:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    move    $s0, $a0                # cur dir_lba2k
    move    $s1, $a1                # remaining dir bytes
    move    $s2, $a2                # name_cstr

ifd_sec:
    blez    $s1, ifd_notfound
    nop
    li      $a0, CD_SCSI_ID
    sll     $a1, $s0, 2             # lba2k * 4 => lba512
    li      $a2, 4                  # 2048 bytes
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, ifd_notfound
    nop
    li      $t0, ARC_STAGE_VA
    lw      $s3, 0($t0)             # ptr
    li      $s4, 0                  # off in sector
ifd_rec:
    li      $t0, 2048
    slt     $t1, $s4, $t0
    beqz    $t1, ifd_nextsec
    nop
    addu    $s5, $s3, $s4
    lbu     $t1, 0($s5)             # record length
    beqz    $t1, ifd_nextsec
    nop
    lbu     $a1, 32($s5)            # name len
    addiu   $a0, $s5, 33            # name ptr
    move    $a2, $s2
    jal     iso_name_match
    nop
    bnez    $v0, ifd_found
    nop
    lbu     $t1, 0($s5)
    addu    $s4, $s4, $t1
    b       ifd_rec
    nop
ifd_nextsec:
    addiu   $s0, $s0, 1
    addiu   $s1, $s1, -2048
    b       ifd_sec
    nop
ifd_found:
    lbu     $v0, 2($s5)
    lbu     $t2, 3($s5)
    sll     $t2, $t2, 8
    or      $v0, $v0, $t2
    lbu     $t2, 4($s5)
    sll     $t2, $t2, 16
    or      $v0, $v0, $t2
    lbu     $t2, 5($s5)
    sll     $t2, $t2, 24
    or      $v0, $v0, $t2
    lbu     $v1, 10($s5)
    lbu     $t2, 11($s5)
    sll     $t2, $t2, 8
    or      $v1, $v1, $t2
    lbu     $t2, 12($s5)
    sll     $t2, $t2, 16
    or      $v1, $v1, $t2
    lbu     $t2, 13($s5)
    sll     $t2, $t2, 24
    or      $v1, $v1, $t2
    b       ifd_ret
    nop
ifd_notfound:
    li      $v0, 0
    li      $v1, 0
ifd_ret:
    lw      $s5, 24($sp)
    lw      $s4, 20($sp)
    lw      $s3, 16($sp)
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

# iso_open_path($a0=path_after_device) -> $v0=lba2k (0=fail), $v1=file_len
iso_open_path:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0

    li      $t0, ARC_ISO_STATE
    lw      $t1, 8($t0)
    bnez    $t1, iop_ready
    nop
    jal     iso_mount
    nop
    bnez    $v0, iop_fail
    nop
iop_ready:
    li      $t0, ARC_ISO_STATE
    lw      $s1, 0($t0)             # cur lba
    lw      $s2, 4($t0)             # cur len
iop_skip:
    lbu     $t1, 0($s0)
    li      $t2, 0x5C               # '\\'
    beq     $t1, $t2, iop_skip1
    nop
    li      $t2, 0x2F               # '/'
    beq     $t1, $t2, iop_skip1
    nop
    b       iop_comp
    nop
iop_skip1:
    addiu   $s0, $s0, 1
    b       iop_skip
    nop
iop_comp:
    lbu     $t1, 0($s0)
    beqz    $t1, iop_fail
    nop
    move    $a0, $s1
    move    $a1, $s2
    move    $a2, $s0
    jal     iso_find_in_dir
    nop
    beqz    $v0, iop_fail
    nop
    move    $s1, $v0
    move    $s2, $v1
    # advance $s0 past this component
iop_adv:
    lbu     $t1, 0($s0)
    beqz    $t1, iop_done
    nop
    li      $t2, 0x5C
    beq     $t1, $t2, iop_skip
    nop
    li      $t2, 0x2F
    beq     $t1, $t2, iop_skip
    nop
    addiu   $s0, $s0, 1
    b       iop_adv
    nop
iop_done:
    move    $v0, $s1
    move    $v1, $s2
    b       iop_ret
    nop
iop_fail:
    li      $v0, 0
    li      $v1, 0
iop_ret:
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Boot Windows NT 4.0 MIPS SETUPLDR (COFF 0x0166) from CD-ROM
# ----------------------------------------------------------------------------
cmd_boot_nt:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    sw      $s6, 28($sp)

    la      $a0, str_booting
    jal     arc_puts
    nop

    la      $a0, str_setupldr_path
    jal     iso_open_path
    nop
    beqz    $v0, bnt_notfound
    nop
    move    $s0, $v0                # file_lba2k
    move    $s1, $v1                # file_len

    la      $a0, str_ldr_found
    jal     arc_puts
    nop
    move    $a0, $s1
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop

    # Bounds-check SETUPLDR against 1 MB ARC_LDR_VA staging window
    li      $t0, ARC_LDR_MAX
    sltu    $t1, $t0, $s1
    bnez    $t1, bnt_ioerr
    nop

    # Read entire SETUPLDR into ARC_LDR_VA (sectors512 = (len + 511) >> 9)
    li      $a0, CD_SCSI_ID
    sll     $a1, $s0, 2
    addiu   $a2, $s1, 511
    srl     $a2, $a2, 9
    li      $t0, ARC_LDR_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, bnt_ioerr
    nop

    # Parse COFF header at ARC_LDR_VA
    li      $t0, ARC_LDR_VA
    lw      $s2, 0($t0)
    lhu     $t0, 0($s2)             # machine
    li      $t1, 0x0166             # IMAGE_FILE_MACHINE_R4000
    bne     $t0, $t1, bnt_badcoff
    nop
    lhu     $s3, 2($s2)             # number of sections
    lhu     $t2, 16($s2)            # SizeOfOptionalHeader
    lw      $s4, 36($s2)            # EntryPoint (opt + 16 = 20 + 16 = 36)
    addiu   $s5, $s2, 20
    addu    $s5, $s5, $t2           # First section header

bnt_sec_loop:
    beqz    $s3, bnt_launch
    nop
    lw      $t0, 12($s5)            # VirtualAddress
    lw      $t1, 16($s5)            # SizeOfRawData
    lw      $t2, 20($s5)            # PointerToRawData
    beqz    $t1, bnt_sec_next
    nop
    beqz    $t2, bnt_sec_next
    nop
    addu    $t3, $s2, $t2           # src
    move    $t4, $t0                # dst
    move    $t5, $t1                # len
bnt_cpy:
    beqz    $t5, bnt_sec_next
    nop
    lbu     $t6, 0($t3)
    sb      $t6, 0($t4)
    addiu   $t3, $t3, 1
    addiu   $t4, $t4, 1
    addiu   $t5, $t5, -1
    b       bnt_cpy
    nop
bnt_sec_next:
    addiu   $s5, $s5, 40
    addiu   $s3, $s3, -1
    b       bnt_sec_loop
    nop

bnt_launch:
    la      $a0, str_ldr_jump
    jal     arc_puts
    nop
    move    $a0, $s4
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop

    # Build argv & envp for SETUPLDR
    li      $t0, ARC_ARGV_BASE
    la      $t1, str_arg0
    sw      $t1, 0($t0)
    la      $t1, str_arg1
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)

    li      $t0, ARC_ENVP_BASE
    la      $t1, str_env0
    sw      $t1, 0($t0)
    la      $t1, str_env1
    sw      $t1, 4($t0)
    la      $t1, str_env2
    sw      $t1, 8($t0)
    sw      $zero, 12($t0)

    # Call SETUPLDR(argc=2, argv, envp)
    li      $a0, 2
    li      $a1, ARC_ARGV_BASE
    li      $a2, ARC_ENVP_BASE
    jalr    $s4
    nop
    b       bnt_ret
    nop

bnt_notfound:
    la      $a0, str_no_ldr
    jal     arc_puts
    nop
    b       bnt_ret
    nop
bnt_ioerr:
    la      $a0, str_io_err
    jal     arc_puts
    nop
    b       bnt_ret
    nop
bnt_badcoff:
    la      $a0, str_bad_coff
    jal     arc_puts
    nop
bnt_ret:
    lw      $s6, 28($sp)
    lw      $s5, 24($sp)
    lw      $s4, 20($sp)
    lw      $s3, 16($sp)
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# FAT16 boot from RZ0 Partition 1: \OS\WINNT40\OSLOADER.EXE (COFF 0x0166)
# [ARC] §4.4 OS Loader invocation
# ----------------------------------------------------------------------------
# fat16_find_entry($a0=start_lba, $a1=nsecs, $a2=name11) -> $v0=cluster (0=none), $v1=size
fat16_find_entry:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a0                # cur lba
    move    $s1, $a1                # remaining secs
    move    $s2, $a2                # name11 ptr
ffe_sec:
    blez    $s1, ffe_none
    nop
    li      $a0, 0                  # SCSI ID 0 (RZ0)
    move    $a1, $s0
    li      $a2, 1
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, ffe_none
    nop
    li      $t0, ARC_STAGE_VA
    lw      $s3, 0($t0)
    li      $s4, 16                 # 16 dir entries per 512B sector
ffe_ent:
    beqz    $s4, ffe_nextsec
    nop
    lbu     $t0, 0($s3)
    beqz    $t0, ffe_none           # end of directory
    nop
    li      $t1, 0xE5
    beq     $t0, $t1, ffe_nextent
    nop
    lbu     $t0, 11($s3)
    li      $t1, 0x0F               # LFN entry
    beq     $t0, $t1, ffe_nextent
    nop
    # Compare 11 bytes case-insensitively
    li      $t2, 0
ffe_cmp:
    li      $t3, 11
    beq     $t2, $t3, ffe_match
    nop
    addu    $t4, $s3, $t2
    lbu     $t5, 0($t4)
    addu    $t6, $s2, $t2
    lbu     $t7, 0($t6)
    li      $t8, 0x61
    sltu    $t9, $t5, $t8
    bnez    $t9, ffe_u1
    nop
    li      $t8, 0x7A
    sltu    $t9, $t8, $t5
    bnez    $t9, ffe_u1
    nop
    addiu   $t5, $t5, -32
ffe_u1:
    bne     $t5, $t7, ffe_nextent
    nop
    addiu   $t2, $t2, 1
    b       ffe_cmp
    nop
ffe_nextent:
    addiu   $s3, $s3, 32
    addiu   $s4, $s4, -1
    b       ffe_ent
    nop
ffe_nextsec:
    addiu   $s0, $s0, 1
    addiu   $s1, $s1, -1
    b       ffe_sec
    nop
ffe_match:
    lbu     $v0, 26($s3)
    lbu     $t1, 27($s3)
    sll     $t1, $t1, 8
    or      $v0, $v0, $t1
    lbu     $v1, 28($s3)
    lbu     $t1, 29($s3)
    sll     $t1, $t1, 8
    or      $v1, $v1, $t1
    lbu     $t1, 30($s3)
    sll     $t1, $t1, 16
    or      $v1, $v1, $t1
    lbu     $t1, 31($s3)
    sll     $t1, $t1, 24
    or      $v1, $v1, $t1
    b       ffe_ret
    nop
ffe_none:
    li      $v0, 0
    li      $v1, 0
ffe_ret:
    lw      $s4, 20($sp)
    lw      $s3, 16($sp)
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

# cmd_boot_disk() -> $v0 = 0 on boot (or non-zero if OSLOADER.EXE not found on RZ0)
cmd_boot_disk:
    addiu   $sp, $sp, -48
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    sw      $s6, 28($sp)
    sw      $s7, 32($sp)

    # Read MBR from RZ0
    li      $a0, 0
    li      $a1, 0
    li      $a2, 1
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, bdk_fail
    nop
    li      $t0, ARC_STAGE_VA
    lw      $t0, 0($t0)
    lbu     $t1, 0x1FE($t0)
    li      $t2, 0x55
    bne     $t1, $t2, bdk_fail
    nop
    lbu     $t1, 0x1FF($t0)
    li      $t2, 0xAA
    bne     $t1, $t2, bdk_fail
    nop
    # Partition 1 start_lba at +0x1C6
    lbu     $s0, 0x1C6($t0)
    lbu     $t1, 0x1C7($t0)
    sll     $t1, $t1, 8
    or      $s0, $s0, $t1
    lbu     $t1, 0x1C8($t0)
    sll     $t1, $t1, 16
    or      $s0, $s0, $t1
    lbu     $t1, 0x1C9($t0)
    sll     $t1, $t1, 24
    or      $s0, $s0, $t1
    beqz    $s0, bdk_fail
    nop

    # Read FAT16 BPB at start_lba
    li      $a0, 0
    move    $a1, $s0
    li      $a2, 1
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, bdk_fail
    nop
    li      $t0, ARC_STAGE_VA
    lw      $t0, 0($t0)
    lbu     $t1, 0x1FE($t0)
    li      $t2, 0x55
    bne     $t1, $t2, bdk_fail
    nop
    lbu     $t1, 0x1FF($t0)
    li      $t2, 0xAA
    bne     $t1, $t2, bdk_fail
    nop

    lbu     $s1, 13($t0)            # spc
    beqz    $s1, bdk_fail
    nop
    lbu     $t2, 14($t0)            # rsvd
    lbu     $t3, 15($t0)
    sll     $t3, $t3, 8
    or      $t2, $t2, $t3
    lbu     $t4, 16($t0)            # nfats
    lbu     $t5, 17($t0)            # rootent
    lbu     $t3, 18($t0)
    sll     $t3, $t3, 8
    or      $t5, $t5, $t3
    lbu     $s2, 22($t0)            # spf
    lbu     $t3, 23($t0)
    sll     $t3, $t3, 8
    or      $s2, $s2, $t3
    beqz    $s2, bdk_fail
    nop

    addu    $s3, $s0, $t2           # fat_lba = start_lba + rsvd
    multu   $t4, $s2
    mflo    $t6
    addu    $s4, $s3, $t6           # root_lba = fat_lba + nfats * spf
    srl     $s5, $t5, 4             # root_secs = rootent / 16
    addu    $s6, $s4, $s5           # data_lba = root_lba + root_secs

    # Load FAT1 into ARC_STAGE_BUF + 0x10000 (max 64 sectors = 32 KB)
    li      $a0, 0
    move    $a1, $s3
    move    $a2, $s2
    li      $t0, 64
    slt     $t1, $t0, $a2
    beqz    $t1, bdk_rdfat
    nop
    move    $a2, $t0
bdk_rdfat:
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    lui     $t0, 1                  # +0x10000
    addu    $a3, $a3, $t0
    jal     scsi_read_blocks
    nop
    bnez    $v0, bdk_fail
    nop

    # Find OS -> WINNT40 -> OSLOADER.EXE
    move    $a0, $s4
    move    $a1, $s5
    la      $a2, str_fat_os
    jal     fat16_find_entry
    nop
    beqz    $v0, bdk_fail
    nop

    addiu   $t0, $v0, -2
    multu   $t0, $s1
    mflo    $a0
    addu    $a0, $a0, $s6
    move    $a1, $s1
    la      $a2, str_fat_winnt40
    jal     fat16_find_entry
    nop
    beqz    $v0, bdk_fail
    nop

    addiu   $t0, $v0, -2
    multu   $t0, $s1
    mflo    $a0
    addu    $a0, $a0, $s6
    move    $a1, $s1
    la      $a2, str_fat_osloader
    jal     fat16_find_entry
    nop
    beqz    $v0, bdk_fail
    nop

    move    $s7, $v0                # current cluster of OSLOADER.EXE
    move    $s3, $v1                # file_len

    la      $a0, str_boot_disk
    jal     arc_puts
    nop
    move    $a0, $s3
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop

    # Bounds-check OSLOADER.EXE against 1 MB ARC_LDR_VA staging window
    li      $t0, ARC_LDR_MAX
    sltu    $t1, $t0, $s3
    bnez    $t1, bdk_fail
    nop

    # Follow FAT16 cluster chain into ARC_LDR_VA (bounded to ARC_LDR_MAX)
    li      $t0, ARC_LDR_VA
    lw      $s4, 0($t0)
    li      $t0, ARC_LDR_MAX
    addu    $s5, $s4, $t0           # staging end limit ($s5 no longer needed)
bdk_cl_lp:
    li      $t0, 2
    sltu    $t1, $s7, $t0
    bnez    $t1, bdk_cl_done
    nop
    li      $t0, 0xFFF8
    sltu    $t1, $s7, $t0
    beqz    $t1, bdk_cl_done
    nop
    sll     $t0, $s1, 9             # bytes per cluster
    addu    $t1, $s4, $t0
    sltu    $t2, $s5, $t1           # would exceed ARC_LDR_VA + ARC_LDR_MAX?
    bnez    $t2, bdk_fail
    nop
    addiu   $t0, $s7, -2
    multu   $t0, $s1
    mflo    $a1
    addu    $a1, $a1, $s6
    li      $a0, 0
    move    $a2, $s1
    move    $a3, $s4
    jal     scsi_read_blocks
    nop
    bnez    $v0, bdk_fail
    nop
    sll     $t0, $s1, 9
    addu    $s4, $s4, $t0
    # Next cluster from FAT1 at ARC_STAGE_VA + 0x10000
    li      $t1, ARC_STAGE_VA
    lw      $t1, 0($t1)
    lui     $t2, 1
    addu    $t1, $t1, $t2
    sll     $t3, $s7, 1
    addu    $t1, $t1, $t3
    lhu     $s7, 0($t1)
    b       bdk_cl_lp
    nop

bdk_cl_done:
    # Load COFF 0x0166 sections from ARC_LDR_VA
    li      $t0, ARC_LDR_VA
    lw      $s2, 0($t0)
    lhu     $t0, 0($s2)
    li      $t1, 0x0166
    bne     $t0, $t1, bdk_fail
    nop
    lhu     $s3, 2($s2)             # nsec
    lhu     $t2, 16($s2)            # SizeOfOptionalHeader
    lw      $s4, 36($s2)            # EntryPoint
    addiu   $s5, $s2, 20
    addu    $s5, $s5, $t2
bdk_sec_lp:
    beqz    $s3, bdk_launch
    nop
    lw      $t0, 12($s5)            # VirtualAddress
    lw      $t1, 16($s5)            # SizeOfRawData
    lw      $t2, 20($s5)            # PointerToRawData
    beqz    $t1, bdk_sec_nx
    nop
    beqz    $t2, bdk_sec_nx
    nop
    addu    $t3, $s2, $t2
    move    $t4, $t0
    move    $t5, $t1
bdk_cp:
    beqz    $t5, bdk_sec_nx
    nop
    lbu     $t6, 0($t3)
    sb      $t6, 0($t4)
    addiu   $t3, $t3, 1
    addiu   $t4, $t4, 1
    addiu   $t5, $t5, -1
    b       bdk_cp
    nop
bdk_sec_nx:
    addiu   $s5, $s5, 40
    addiu   $s3, $s3, -1
    b       bdk_sec_lp
    nop

bdk_launch:
    la      $a0, str_ldr_jump
    jal     arc_puts
    nop
    move    $a0, $s4
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop

    # Build ARC 1.2 argv[] for OSLOADER.EXE [ARC] §4.4
    li      $t0, ARC_ARGV_BASE
    la      $t1, str_darg0
    sw      $t1, 0($t0)
    la      $t1, str_darg1
    sw      $t1, 4($t0)
    la      $t1, str_darg2
    sw      $t1, 8($t0)
    la      $t1, str_darg3
    sw      $t1, 12($t0)
    la      $t1, str_darg4
    sw      $t1, 16($t0)
    la      $t1, str_arg1
    sw      $t1, 20($t0)
    la      $t1, str_env0
    sw      $t1, 24($t0)
    la      $t1, str_env1
    sw      $t1, 28($t0)
    sw      $zero, 32($t0)

    li      $t0, ARC_ENVP_BASE
    la      $t1, str_env0
    sw      $t1, 0($t0)
    la      $t1, str_env1
    sw      $t1, 4($t0)
    la      $t1, str_env2
    sw      $t1, 8($t0)
    la      $t1, str_darg2
    sw      $t1, 12($t0)
    la      $t1, str_darg3
    sw      $t1, 16($t0)
    la      $t1, str_darg4
    sw      $t1, 20($t0)
    sw      $zero, 24($t0)

    li      $a0, 8
    li      $a1, ARC_ARGV_BASE
    li      $a2, ARC_ENVP_BASE
    jalr    $s4
    nop
    li      $v0, 0
    b       bdk_ret
    nop
bdk_fail:
    li      $v0, 1
bdk_ret:
    lw      $s7, 32($sp)
    lw      $s6, 28($sp)
    lw      $s5, 24($sp)
    lw      $s4, 20($sp)
    lw      $s3, 16($sp)
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 48
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Populate ARC 1.2 SPB, FirmwareVector, MemoryDescriptors, SystemId, CompTree
# ----------------------------------------------------------------------------
arc_init_spb:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)

    # Clear 0x1000 bytes at ARC_SPB_BASE (0x80001000..0x80001FFF)
    li      $t0, ARC_SPB_BASE
    li      $t1, 1024
ais_clr:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, ais_clr
    nop

    # Dynamically probe installed RAM and derive ARC_STAGE_VA / ARC_LDR_VA
    jal     probe_ram_size
    nop

    # Fill FirmwareVector (37 entries) with logging stub returning EINVAL
    li      $t0, ARC_FV_BASE
    la      $t2, fv_stub_einval
    li      $t1, 37
ais_fv:
    sw      $t2, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, ais_fv
    nop

    # Install ARC 1.2 FirmwareVector callbacks [ARC] §4.3
    li      $t0, ARC_FV_BASE
    la      $t1, fv_halt
    sw      $t1, 0x0C($t0)          # [3]  Halt
    sw      $t1, 0x10($t0)          # [4]  PowerDown
    la      $t1, fv_restart
    sw      $t1, 0x14($t0)          # [5]  Restart
    sw      $t1, 0x18($t0)          # [6]  Reboot
    la      $t1, fv_interactive
    sw      $t1, 0x1C($t0)          # [7]  EnterInteractiveMode
    la      $t1, fv_get_peer
    sw      $t1, 0x24($t0)          # [9]  GetPeer
    la      $t1, fv_get_child
    sw      $t1, 0x28($t0)          # [10] GetChild
    la      $t1, fv_get_parent
    sw      $t1, 0x2C($t0)          # [11] GetParent
    la      $t1, fv_get_cfgdata
    sw      $t1, 0x30($t0)          # [12] GetConfigurationData
    la      $t1, fv_get_sysid
    sw      $t1, 0x44($t0)          # [17] GetSystemId
    la      $t1, fv_get_memdesc
    sw      $t1, 0x48($t0)          # [18] GetMemoryDescriptor
    la      $t1, fv_get_time
    sw      $t1, 0x50($t0)          # [20] GetTime
    la      $t1, fv_get_reltime
    sw      $t1, 0x54($t0)          # [21] GetRelativeTime
    la      $t1, fv_open
    sw      $t1, 0x5C($t0)          # [23] Open
    la      $t1, fv_close
    sw      $t1, 0x60($t0)          # [24] Close
    la      $t1, fv_read
    sw      $t1, 0x64($t0)          # [25] Read
    la      $t1, fv_get_read_status
    sw      $t1, 0x68($t0)          # [26] GetReadStatus
    la      $t1, fv_write
    sw      $t1, 0x6C($t0)          # [27] Write
    la      $t1, fv_seek
    sw      $t1, 0x70($t0)          # [28] Seek
    la      $t1, fv_get_env
    sw      $t1, 0x78($t0)          # [30] GetEnvironmentVariable
    la      $t1, fv_set_env
    sw      $t1, 0x7C($t0)          # [31] SetEnvironmentVariable
    la      $t1, fv_get_fileinfo
    sw      $t1, 0x80($t0)          # [32] GetFileInformation
    la      $t1, fv_flush_caches
    sw      $t1, 0x88($t0)          # [34] FlushAllCaches
    la      $t1, fv_get_display_status
    sw      $t1, 0x90($t0)          # [36] GetDisplayStatus

    # Populate SystemParameterBlock at 0x80001000 [ARC] §4.2
    li      $t0, ARC_SPB_BASE
    li      $t1, ARC_SPB_SIG
    sw      $t1, 0x00($t0)          # Signature "ARCS"
    li      $t1, 0x38
    sw      $t1, 0x04($t0)          # Length
    li      $t1, 1
    sh      $t1, 0x08($t0)          # Version = 1
    li      $t1, 2
    sh      $t1, 0x0A($t0)          # Revision = 2
    li      $t1, ARC_RB_BASE
    sw      $t1, 0x0C($t0)          # RestartBlock
    li      $t1, 148
    sw      $t1, 0x1C($t0)          # FirmwareVectorLength (37 * 4)
    li      $t1, ARC_FV_BASE
    sw      $t1, 0x20($t0)          # FirmwareVector
    li      $t1, 128
    sw      $t1, 0x24($t0)          # PrivateVectorLength (32 * 4)
    li      $t1, ARC_PV_BASE
    sw      $t1, 0x28($t0)          # PrivateVector

    # Populate RestartBlock
    li      $t0, ARC_RB_BASE
    li      $t1, 0x42545352         # "RSTB"
    sw      $t1, 0x00($t0)
    li      $t1, 0x34
    sw      $t1, 0x04($t0)
    li      $t1, 1
    sh      $t1, 0x08($t0)
    li      $t1, 2
    sh      $t1, 0x0A($t0)

    # Populate SystemId ("MIPS    " / "MAGNUM  ")
    li      $t0, ARC_SYSID_BASE
    li      $t1, 0x5350494D         # "MIPS"
    sw      $t1, 0x00($t0)
    li      $t1, 0x47414D20         # " MAG" ([NETBSD-ARC] platform_microsoft_jazz vendor_id="MIPS MAG")
    sw      $t1, 0x04($t0)
    li      $t1, 0x4D2B0008         # ProductId[0..3] = MAC 08:00:2B:4D (matches magnum_sonic.c sn_mac)
    sw      $t1, 0x08($t0)
    li      $t1, 0x00004741         # ProductId[4..7] = MAC 41:47:00:00
    sw      $t1, 0x0C($t0)

    # Populate MemoryDescriptors dynamically from probed ARC_RAM_BYTES
    # Entry 0: SystemBlock (0x00000000..0x00001000, 1 page, type=1)
    li      $t0, ARC_MEMDESC_VA
    li      $t1, 1                  # MemorySystemBlock
    sw      $t1, 0($t0)
    sw      $zero, 4($t0)           # BasePage = 0
    li      $t1, 1
    sw      $t1, 8($t0)             # PageCount = 1
    # Entry 1: FirmwareTemporary (0x00001000..0x00010000, 15 pages, type=5)
    li      $t1, 5                  # MemoryFirmwareTemporary
    sw      $t1, 12($t0)
    li      $t1, 1
    sw      $t1, 16($t0)
    li      $t1, 15
    sw      $t1, 20($t0)
    # Entry 2: Free (0x00010000..0x00600000, 1520 pages, type=2)
    li      $t1, 2                  # MemoryFree
    sw      $t1, 24($t0)
    li      $t1, 16
    sw      $t1, 28($t0)
    li      $t1, 1520
    sw      $t1, 32($t0)
    # Entry 3: LoadedProgram (0x00600000..0x00700000, 256 pages, type=4)
    # Covers SETUPLDR (0x80600000..0x80643000)
    li      $t1, 4                  # MemoryLoadedProgram
    sw      $t1, 36($t0)
    li      $t1, 0x600
    sw      $t1, 40($t0)
    li      $t1, 256
    sw      $t1, 44($t0)
    # Compute top-of-RAM page bounds from ARC_RAM_BYTES:
    #   total_pages = ram_bytes >> 12
    #   fw_top_base = total_pages - 512 (top 2 MB for ARC_LDR_VA + ARC_STAGE_VA)
    #   free_pages  = fw_top_base - 0x700
    li      $t2, ARC_RAM_BYTES
    lw      $t2, 0($t2)
    srl     $t2, $t2, 12            # total_pages
    addiu   $t3, $t2, -512          # fw_top_base
    addiu   $t4, $t3, -0x700        # entry 4 PageCount
    # Entry 4: Free (0x00700000 .. ram_bytes - 2 MB, type=2)
    li      $t1, 2                  # MemoryFree
    sw      $t1, 48($t0)
    li      $t1, 0x700
    sw      $t1, 52($t0)
    sw      $t4, 56($t0)
    # Entry 5: FirmwareTemporary (top 2 MB: ARC_LDR_VA + ARC_STAGE_VA, 512 pages, type=5)
    li      $t1, 5                  # MemoryFirmwareTemporary
    sw      $t1, 60($t0)
    sw      $t3, 64($t0)
    li      $t1, 512
    sw      $t1, 68($t0)

    # ConfigurationTree: table-driven ARC 1.2 tree at ARC_COMP_BASE (11 nodes x 0x40)
    # CONFIGURATION_COMPONENT offsets [ARC] §4.3.2:
    #   +0x00 Class, +0x04 Type, +0x08 Flags, +0x0C Version/Rev,
    #   +0x10 Key, +0x14 AffinityMask, +0x18 ConfigurationDataLength,
    #   +0x1C IdentifierLength, +0x20 Identifier
    # Private firmware tree links (beyond sizeof(CONFIGURATION_COMPONENT)=0x24):
    #   +0x28 Parent, +0x2C Child, +0x30 Peer, +0x34 CfgDataPtr

    # Zero ARC_COMP_BASE (4 KB = 64 nodes)
    li      $t0, ARC_COMP_BASE
    addiu   $t1, $t0, 0x1000
zcomp_lp:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    bne     $t0, $t1, zcomp_lp
    nop

    # Node 0 (+0x000): SystemClass(0), ArcSystem(0) "Microsoft-Jazz"
    li      $t0, ARC_COMP_BASE
    sw      $zero, 0x00($t0)        # Class = SystemClass (0)
    sw      $zero, 0x04($t0)        # Type = ArcSystem (0)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t0)          # AffinityMask
    li      $t1, 14
    sw      $t1, 0x1C($t0)          # IdentifierLength (excl. NUL) [ARC] §4.3.2
    la      $t1, str_sys_ident
    sw      $t1, 0x20($t0)
    addiu   $t1, $t0, 0x040         # Child = Node 1 (CentralProcessor)
    sw      $t1, 0x2C($t0)

    # Node 1 (+0x040): ProcessorClass(1), CentralProcessor(1) "R4000-100"
    addiu   $t2, $t0, 0x040
    li      $t1, 1
    sw      $t1, 0x00($t2)
    sw      $t1, 0x04($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 9
    sw      $t1, 0x1C($t2)
    la      $t1, str_cpu_ident
    sw      $t1, 0x20($t2)
    sw      $t0, 0x28($t2)          # Parent = Node 0
    addiu   $t1, $t0, 0x080
    sw      $t1, 0x2C($t2)          # Child = Node 2 (PrimaryIcache)
    addiu   $t1, $t0, 0x100
    sw      $t1, 0x30($t2)          # Peer = Node 4 (MultiFunctionAdapter)

    # Node 2 (+0x080): CacheClass(2), PrimaryIcache(3) [ARC] §4.3.2
    addiu   $t2, $t0, 0x080
    li      $t1, 2
    sw      $t1, 0x00($t2)
    li      $t1, 3
    sw      $t1, 0x04($t2)
    li      $t1, 0x01050002         # 16KB, 32B line, fill=1
    sw      $t1, 0x10($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    addiu   $t1, $t0, 0x040
    sw      $t1, 0x28($t2)          # Parent = Node 1
    addiu   $t1, $t0, 0x0C0
    sw      $t1, 0x30($t2)          # Peer = Node 3 (PrimaryDcache)

    # Node 3 (+0x0C0): CacheClass(2), PrimaryDcache(4) [ARC] §4.3.2
    addiu   $t2, $t0, 0x0C0
    li      $t1, 2
    sw      $t1, 0x00($t2)
    li      $t1, 4
    sw      $t1, 0x04($t2)
    li      $t1, 0x01050002
    sw      $t1, 0x10($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    addiu   $t1, $t0, 0x040
    sw      $t1, 0x28($t2)          # Parent = Node 1

    # Node 4 (+0x100): AdapterClass(3), MultiFunctionAdapter(12) "Jazz-Internal Bus"
    addiu   $t2, $t0, 0x100
    li      $t1, 3
    sw      $t1, 0x00($t2)          # Class = AdapterClass (3)
    li      $t1, 12
    sw      $t1, 0x04($t2)          # Type = MultiFunctionAdapter (12)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 17
    sw      $t1, 0x1C($t2)
    la      $t1, str_mfa_ident
    sw      $t1, 0x20($t2)
    sw      $t0, 0x28($t2)          # Parent = Node 0
    addiu   $t1, $t0, 0x140
    sw      $t1, 0x2C($t2)          # Child = Node 5 (DisplayController)
    addiu   $t1, $t0, 0x1C0
    sw      $t1, 0x30($t2)          # Peer = Node 7 (ScsiAdapter)

    # Node 5 (+0x140): ControllerClass(4), DisplayController(19) "Jazz G364" or "VXL"
    addiu   $t2, $t0, 0x140
    li      $t1, 4
    sw      $t1, 0x00($t2)          # Class = ControllerClass (4)
    li      $t1, 19
    sw      $t1, 0x04($t2)          # Type = DisplayController (19)
    li      $t1, 0x28               # Flags = Output | ConsoleOut
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 32                 # sizeof(cfg_g364/cfg_vxl) (JAZZ_VIDEO_CONFIGURATION_DATA)
    sw      $t1, 0x18($t2)
    li      $t3, 0xE000F004         # Read board FB mode (0=G364, 1=VXL484)
    lw      $t3, 0($t3)
    beqz    $t3, node5_g364
    nop
    li      $t1, 3
    sw      $t1, 0x1C($t2)          # len("VXL") [ARC] §4.3.2
    la      $t1, str_vxl_ident
    sw      $t1, 0x20($t2)
    la      $t1, cfg_vxl
    beq     $zero, $zero, node5_done
    nop
node5_g364:
    li      $t1, 9
    sw      $t1, 0x1C($t2)          # len("Jazz G364") [ARC] §4.3.2
    la      $t1, str_g364_ident
    sw      $t1, 0x20($t2)
    la      $t1, cfg_g364
node5_done:
    sw      $t1, 0x34($t2)          # CfgDataPtr
    addiu   $t1, $t0, 0x100
    sw      $t1, 0x28($t2)          # Parent = Node 4
    addiu   $t1, $t0, 0x180
    sw      $t1, 0x2C($t2)          # Child = Node 6 (MonitorPeripheral)
    addiu   $t1, $t0, 0x200
    sw      $t1, 0x30($t2)          # Peer = Node 8 (KeyboardController)

    # Node 6 (+0x180): PeripheralClass(5), MonitorPeripheral(29) "MAGNUM-MONITOR"
    addiu   $t2, $t0, 0x180
    li      $t1, 5
    sw      $t1, 0x00($t2)          # Class = PeripheralClass (5)
    li      $t1, 29
    sw      $t1, 0x04($t2)          # Type = MonitorPeripheral (29)
    li      $t1, 0x28               # Flags = Output | ConsoleOut
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 26                 # sizeof(MONITOR_CONFIGURATION_DATA)
    sw      $t1, 0x18($t2)
    li      $t1, 14
    sw      $t1, 0x1C($t2)
    la      $t1, str_mon_ident
    sw      $t1, 0x20($t2)
    addiu   $t1, $t0, 0x140
    sw      $t1, 0x28($t2)          # Parent = Node 5
    la      $t1, cfg_monitor_640x480
    sw      $t1, 0x34($t2)          # CfgDataPtr

    # Node 7 (+0x1C0): AdapterClass(3), ScsiAdapter(10) "Emulex ESP216"
    # Direct child of SystemClass so NT SCSIPORT finds it at
    # \Hardware\Description\System\ScsiAdapter\0 [ARC]
    addiu   $t2, $t0, 0x1C0
    li      $t1, 3
    sw      $t1, 0x00($t2)          # Class = AdapterClass (3)
    li      $t1, 10
    sw      $t1, 0x04($t2)          # Type = ScsiAdapter (10)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 80                 # sizeof(cfg_scsi)
    sw      $t1, 0x18($t2)
    li      $t1, 13
    sw      $t1, 0x1C($t2)
    la      $t1, str_scsi_ident
    sw      $t1, 0x20($t2)
    sw      $t0, 0x28($t2)          # Parent = Node 0 (SystemClass)
    la      $t1, cfg_scsi
    sw      $t1, 0x34($t2)          # CfgDataPtr

    # Node 8 (+0x200): ControllerClass(4), KeyboardController(22)
    addiu   $t2, $t0, 0x200
    li      $t1, 4
    sw      $t1, 0x00($t2)          # Class = ControllerClass (4)
    li      $t1, 22
    sw      $t1, 0x04($t2)          # Type = KeyboardController (22)
    li      $t1, 0x14               # Flags = Input | ConsoleIn
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 56                 # sizeof(cfg_kbd)
    sw      $t1, 0x18($t2)
    addiu   $t1, $t0, 0x100
    sw      $t1, 0x28($t2)          # Parent = Node 4
    addiu   $t1, $t0, 0x240
    sw      $t1, 0x2C($t2)          # Child = Node 9 (KeyboardPeripheral)
    addiu   $t1, $t0, 0x280
    sw      $t1, 0x30($t2)          # Peer = Node 10 (SerialController)
    la      $t1, cfg_kbd
    sw      $t1, 0x34($t2)          # CfgDataPtr

    # Node 9 (+0x240): PeripheralClass(5), KeyboardPeripheral(32) "PCAT_ENHANCED"
    addiu   $t2, $t0, 0x240
    li      $t1, 5
    sw      $t1, 0x00($t2)          # Class = PeripheralClass (5)
    li      $t1, 32
    sw      $t1, 0x04($t2)          # Type = KeyboardPeripheral (32)
    li      $t1, 0x14               # Flags = Input | ConsoleIn
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 13
    sw      $t1, 0x1C($t2)
    la      $t1, str_kbd_ident
    sw      $t1, 0x20($t2)
    addiu   $t1, $t0, 0x200
    sw      $t1, 0x28($t2)          # Parent = Node 8

    # Node 10 (+0x280): ControllerClass(4), SerialController(17) "COM1"
    addiu   $t2, $t0, 0x280
    li      $t1, 4
    sw      $t1, 0x00($t2)          # Class = ControllerClass (4)
    li      $t1, 17
    sw      $t1, 0x04($t2)          # Type = SerialController (17)
    li      $t1, 0x0C               # Flags = Input | Output
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 68                 # sizeof(cfg_com1)
    sw      $t1, 0x18($t2)
    li      $t1, 4
    sw      $t1, 0x1C($t2)
    la      $t1, str_com1_ident
    sw      $t1, 0x20($t2)
    addiu   $t1, $t0, 0x100
    sw      $t1, 0x28($t2)          # Parent = Node 4
    addiu   $t1, $t0, 0x2C0
    sw      $t1, 0x30($t2)          # Peer = Node 11 (PointerController)
    la      $t1, cfg_com1
    sw      $t1, 0x34($t2)          # CfgDataPtr

    # Node 11 (+0x2C0): ControllerClass(4), PointerController(21) [ARC] §4.3.2
    addiu   $t2, $t0, 0x2C0
    li      $t1, 4
    sw      $t1, 0x00($t2)          # Class = ControllerClass (4)
    li      $t1, 21
    sw      $t1, 0x04($t2)          # Type = PointerController (21)
    li      $t1, 0x04               # Flags = Input
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 56                 # sizeof(cfg_mouse)
    sw      $t1, 0x18($t2)
    addiu   $t1, $t0, 0x100
    sw      $t1, 0x28($t2)          # Parent = Node 4
    addiu   $t1, $t0, 0x300
    sw      $t1, 0x2C($t2)          # Child = Node 12 (PointerPeripheral)
    addiu   $t1, $t0, 0x340
    sw      $t1, 0x30($t2)          # Peer = Node 13 (NetworkController)
    la      $t1, cfg_mouse
    sw      $t1, 0x34($t2)          # CfgDataPtr

    # Node 12 (+0x300): PeripheralClass(5), PointerPeripheral(31) "PS2 MOUSE"
    addiu   $t2, $t0, 0x300
    li      $t1, 5
    sw      $t1, 0x00($t2)          # Class = PeripheralClass (5)
    li      $t1, 31
    sw      $t1, 0x04($t2)          # Type = PointerPeripheral (31)
    li      $t1, 0x04               # Flags = Input
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 9
    sw      $t1, 0x1C($t2)          # len("PS2 MOUSE") [ARC]
    la      $t1, str_mouse_ident
    sw      $t1, 0x20($t2)
    addiu   $t1, $t0, 0x2C0
    sw      $t1, 0x28($t2)          # Parent = Node 11

    # Node 13 (+0x340): ControllerClass(4), NetworkController(18) "SONIC" [ARC] [DP83932]
    addiu   $t2, $t0, 0x340
    li      $t1, 4
    sw      $t1, 0x00($t2)          # Class = ControllerClass (4)
    li      $t1, 18
    sw      $t1, 0x04($t2)          # Type = NetworkController (18)
    li      $t1, 0x0C               # Flags = Input | Output
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 72                 # sizeof(cfg_sonic) incl. CM_SONIC_DEVICE_DATA
    sw      $t1, 0x18($t2)
    li      $t1, 5
    sw      $t1, 0x1C($t2)          # len("SONIC")
    la      $t1, str_sonic_ident
    sw      $t1, 0x20($t2)
    addiu   $t1, $t0, 0x100
    sw      $t1, 0x28($t2)          # Parent = Node 4
    addiu   $t1, $t0, 0x380
    sw      $t1, 0x2C($t2)          # Child = Node 14 (NetworkPeripheral)
    la      $t1, cfg_sonic
    sw      $t1, 0x34($t2)          # CfgDataPtr

    # Node 14 (+0x380): PeripheralClass(5), NetworkPeripheral(36) "08002B4D4147"
    addiu   $t2, $t0, 0x380
    li      $t1, 5
    sw      $t1, 0x00($t2)          # Class = PeripheralClass (5)
    li      $t1, 36
    sw      $t1, 0x04($t2)          # Type = NetworkPeripheral (36)
    li      $t1, 0x0C               # Flags = Input | Output
    sw      $t1, 0x08($t2)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    li      $t1, 13
    sw      $t1, 0x1C($t2)          # len("08002B4D4147") + NUL
    la      $t1, str_mac_ident
    sw      $t1, 0x20($t2)
    addiu   $t1, $t0, 0x340
    sw      $t1, 0x28($t2)          # Parent = Node 13

    # Node 15 (+0x3C0): ControllerClass(4), CdromController(15), Key=4 (RZ4) [ARC] §4.3.2
    addiu   $t2, $t0, 0x3C0
    li      $t1, 4
    sw      $t1, 0x00($t2)          # Class = ControllerClass (4)
    li      $t1, 15
    sw      $t1, 0x04($t2)          # Type = CdromController (15)
    li      $t1, 0x26               # Flags = ReadOnly | Removable | Input
    sw      $t1, 0x08($t2)
    li      $t1, CD_SCSI_ID
    sw      $t1, 0x10($t2)          # Key = 4 -> cdrom(4)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    addiu   $t1, $t0, 0x1C0
    sw      $t1, 0x28($t2)          # Parent = Node 7 (ScsiAdapter)
    addiu   $t1, $t0, 0x400
    sw      $t1, 0x2C($t2)          # Child = Node 16 (FloppyDiskPeripheral)

    # Node 16 (+0x400): PeripheralClass(5), FloppyDiskPeripheral(26), Key=0 -> fdisk(0)
    addiu   $t2, $t0, 0x400
    li      $t1, 5
    sw      $t1, 0x00($t2)          # Class = PeripheralClass (5)
    li      $t1, 26
    sw      $t1, 0x04($t2)          # Type = FloppyDiskPeripheral (26)
    li      $t1, 0x26               # Flags = ReadOnly | Removable | Input
    sw      $t1, 0x08($t2)
    sw      $zero, 0x10($t2)        # Key = 0 -> fdisk(0)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    addiu   $t1, $t0, 0x3C0
    sw      $t1, 0x28($t2)          # Parent = Node 15 (CdromController)

    # Link Node 7 (ScsiAdapter) Child -> Node 15 (CdromController) by default
    addiu   $t2, $t0, 0x1C0
    addiu   $t1, $t0, 0x3C0
    sw      $t1, 0x2C($t2)

    # Probe SCSI target 0 (RZ0); if present, expose scsi(0)disk(0)rdisk(0)
    # so NT SETUPLDR BlGetArcDiskInformation records its MBR signature/checksum
    # and NTOSKRNL IopCreateArcNames does not confuse Harddisk0 with the CD-ROM.
    move    $s0, $t0
    li      $a0, 0                  # SCSI ID 0
    li      $a1, 0                  # LBA 0
    li      $a2, 1                  # 1 sector
    li      $t1, ARC_STAGE_VA
    lw      $a3, 0($t1)
    jal     scsi_read_blocks
    nop
    bnez    $v0, ais_no_rz0
    nop

    # Node 17 (+0x440): ControllerClass(4), DiskController(13), Key=0 -> disk(0)
    addiu   $t2, $s0, 0x440
    li      $t1, 4
    sw      $t1, 0x00($t2)          # Class = ControllerClass (4)
    li      $t1, 13
    sw      $t1, 0x04($t2)          # Type = DiskController (13)
    li      $t1, 0x60               # Flags = Input | Output
    sw      $t1, 0x08($t2)
    sw      $zero, 0x10($t2)        # Key = 0 -> disk(0)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    addiu   $t1, $s0, 0x1C0
    sw      $t1, 0x28($t2)          # Parent = Node 7 (ScsiAdapter)
    addiu   $t1, $s0, 0x480
    sw      $t1, 0x2C($t2)          # Child = Node 18 (DiskPeripheral)
    addiu   $t1, $s0, 0x3C0
    sw      $t1, 0x30($t2)          # Peer = Node 15 (CdromController)

    # Node 18 (+0x480): PeripheralClass(5), DiskPeripheral(25), Key=0 -> rdisk(0)
    addiu   $t2, $s0, 0x480
    li      $t1, 5
    sw      $t1, 0x00($t2)          # Class = PeripheralClass (5)
    li      $t1, 25
    sw      $t1, 0x04($t2)          # Type = DiskPeripheral (25)
    li      $t1, 0x60               # Flags = Input | Output
    sw      $t1, 0x08($t2)
    sw      $zero, 0x10($t2)        # Key = 0 -> rdisk(0)
    li      $t1, 0xFFFFFFFF
    sw      $t1, 0x14($t2)
    addiu   $t1, $s0, 0x440
    sw      $t1, 0x28($t2)          # Parent = Node 17 (DiskController)

    # Link Node 7 (ScsiAdapter) Child -> Node 17 (DiskController)
    addiu   $t2, $s0, 0x1C0
    addiu   $t1, $s0, 0x440
    sw      $t1, 0x2C($t2)

ais_no_rz0:
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# ARC 1.2 FirmwareVector implementations
# ----------------------------------------------------------------------------
fv_stub_einval:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    move    $t9, $ra
    sw      $t9, 4($sp)
    la      $a0, str_unimp_fv
    jal     arc_puts
    nop
    lw      $a0, 4($sp)
    jal     arc_puthex32
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop
    li      $v0, EINVAL
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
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

fv_get_display_status:
    # Return pointer to static 80x25 ARC_DISPLAY_STATUS [ARC] §4.3.7
    li      $t0, ARC_DISPLAY_VA
    li      $t1, 1
    sh      $t1, 0($t0)             # CursorXPosition = 1
    sh      $t1, 2($t0)             # CursorYPosition = 1
    li      $t1, 80
    sh      $t1, 4($t0)             # CursorMaxXPosition = 80
    li      $t1, 25
    sh      $t1, 6($t0)             # CursorMaxYPosition = 25
    li      $t1, 7
    sb      $t1, 8($t0)             # ForegroundColor = white
    li      $t1, 4
    sb      $t1, 9($t0)             # BackgroundColor = blue
    sb      $zero, 10($t0)          # HighIntensity = 0
    sb      $zero, 11($t0)          # Underscored = 0
    sb      $zero, 12($t0)          # ReverseVideo = 0
    move    $v0, $t0
    jr      $ra
    nop

fv_get_sysid:
    li      $v0, ARC_SYSID_BASE
    jr      $ra
    nop

fv_get_memdesc:
    # $a0 = current descriptor pointer (NULL => first)
    beqz    $a0, fgm_first
    nop
    li      $t0, ARC_MEMDESC_VA
    subu    $t1, $a0, $t0
    li      $t2, 60                 # last valid entry offset (entry 5)
    sltu    $t3, $t1, $t2
    beqz    $t3, fgm_none
    nop
    addiu   $v0, $a0, 12
    jr      $ra
    nop
fgm_first:
    li      $v0, ARC_MEMDESC_VA
    jr      $ra
    nop
fgm_none:
    li      $v0, 0
    jr      $ra
    nop

fv_get_peer:
    beqz    $a0, fgp_none
    nop
    lw      $v0, 0x30($a0)          # Private Peer pointer
    jr      $ra
    nop
fgp_none:
    li      $v0, 0
    jr      $ra
    nop

fv_get_child:
    beqz    $a0, fgc_root
    nop
    lw      $v0, 0x2C($a0)          # Private Child pointer
    jr      $ra
    nop
fgc_root:
    li      $v0, ARC_COMP_BASE
    jr      $ra
    nop

fv_get_parent:
    beqz    $a0, fgpar_none
    nop
    lw      $v0, 0x28($a0)          # Private Parent pointer
    jr      $ra
    nop
fgpar_none:
    li      $v0, 0
    jr      $ra
    nop

fv_get_cfgdata:
    # GetConfigurationData($a0=ConfigurationDataBuf, $a1=Component) [ARC] §4.3.2
    beqz    $a1, fgcd_err
    nop
    lw      $t0, 0x18($a1)          # ConfigurationDataLength
    beqz    $t0, fgcd_err
    nop
    lw      $t1, 0x34($a1)          # Private CfgDataPtr
    beqz    $t1, fgcd_err
    nop
    move    $t2, $a0
fgcd_cp:
    beqz    $t0, fgcd_ok
    nop
    lbu     $t3, 0($t1)
    sb      $t3, 0($t2)
    addiu   $t1, $t1, 1
    addiu   $t2, $t2, 1
    addiu   $t0, $t0, -1
    b       fgcd_cp
    nop
fgcd_ok:
    li      $v0, ESUCCESS
    jr      $ra
    nop
fgcd_err:
    li      $v0, EINVAL
    jr      $ra
    nop

fv_get_time:
    # Minimal TIME_FIELDS from DS1287 RTC (UTC) [MC146818]
    li      $t0, ARC_TIME_BASE
    li      $t1, 1996
    sh      $t1, 0($t0)             # Year
    li      $t1, 12
    sh      $t1, 2($t0)             # Month
    li      $t1, 25
    sh      $t1, 4($t0)             # Day
    li      $t1, 12
    sh      $t1, 6($t0)             # Hour
    sw      $zero, 8($t0)           # Minute/Second
    sw      $zero, 12($t0)          # Milliseconds/Weekday
    move    $v0, $t0
    jr      $ra
    nop

fv_get_reltime:
    li      $t0, ARC_RELTIME_VA
    lw      $v0, 0($t0)
    addiu   $v0, $v0, 1
    sw      $v0, 0($t0)
    jr      $ra
    nop

# Helper: case-insensitive equality ($a0, $a1) -> $v0 (1=eq)
arc_streq_ci:
asci_lp:
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    # uppercase $t0
    li      $t2, 0x61
    sltu    $t3, $t0, $t2
    bnez    $t3, asci_u1
    nop
    li      $t2, 0x7A
    sltu    $t3, $t2, $t0
    bnez    $t3, asci_u1
    nop
    addiu   $t0, $t0, -32
asci_u1:
    # uppercase $t1
    li      $t2, 0x61
    sltu    $t3, $t1, $t2
    bnez    $t3, asci_u2
    nop
    li      $t2, 0x7A
    sltu    $t3, $t2, $t1
    bnez    $t3, asci_u2
    nop
    addiu   $t1, $t1, -32
asci_u2:
    bne     $t0, $t1, asci_no
    nop
    beqz    $t0, asci_yes
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    b       asci_lp
    nop
asci_yes:
    li      $v0, 1
    jr      $ra
    nop
asci_no:
    li      $v0, 0
    jr      $ra
    nop

fv_get_env:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0
    la      $a1, str_envk_conin
    jal     arc_streq_ci
    nop
    bnez    $v0, fge_conin
    nop
    move    $a0, $s0
    la      $a1, str_envk_conout
    jal     arc_streq_ci
    nop
    bnez    $v0, fge_conout
    nop
    move    $a0, $s0
    la      $a1, str_envk_syspart
    jal     arc_streq_ci
    nop
    bnez    $v0, fge_syspart
    nop
    move    $a0, $s0
    la      $a1, str_envk_osloadpart
    jal     arc_streq_ci
    nop
    bnez    $v0, fge_osloadpart
    nop
    move    $a0, $s0
    la      $a1, str_envk_osloadfile
    jal     arc_streq_ci
    nop
    bnez    $v0, fge_osloadfile
    nop
    li      $v0, 0
    b       fge_ret
    nop
fge_conin:
    la      $v0, str_envv_conin
    b       fge_ret
    nop
fge_conout:
    la      $v0, str_envv_conout
    b       fge_ret
    nop
fge_syspart:
    la      $v0, str_envv_syspart
    b       fge_ret
    nop
fge_osloadpart:
    li      $t0, WS_ENV_OSPART
    lbu     $t1, 0($t0)
    bnez    $t1, fge_dyn_part
    nop
    la      $v0, str_envv_osloadpart
    b       fge_ret
    nop
fge_dyn_part:
    move    $v0, $t0
    b       fge_ret
    nop
fge_osloadfile:
    li      $t0, WS_ENV_OSFILE
    lbu     $t1, 0($t0)
    bnez    $t1, fge_dyn_file
    nop
    la      $v0, str_envv_osloadfile
    b       fge_ret
    nop
fge_dyn_file:
    move    $v0, $t0
fge_ret:
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# SetEnvironmentVariable(Name, Value) -> ARC_STATUS
fv_set_env:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    move    $s1, $a1
    la      $a1, str_envk_osloadpart
    jal     arc_streq_ci
    nop
    bnez    $v0, fse_part
    nop
    move    $a0, $s0
    la      $a1, str_envk_osloadfile
    jal     arc_streq_ci
    nop
    bnez    $v0, fse_file
    nop
    b       fse_ok
    nop
fse_part:
    li      $t0, WS_ENV_OSPART
    b       fse_copy
    nop
fse_file:
    li      $t0, WS_ENV_OSFILE
fse_copy:
    li      $t1, 62
fse_lp:
    beqz    $t1, fse_end
    nop
    lbu     $t2, 0($s1)
    beqz    $t2, fse_end
    nop
    sb      $t2, 0($t0)
    addiu   $s1, $s1, 1
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, -1
    b       fse_lp
    nop
fse_end:
    sb      $zero, 0($t0)
fse_ok:
    li      $v0, ESUCCESS
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# Helper: parse ARC SCSI path ($a0=Path) -> $v0=scsi_id (0..6, default 4), $v1=part_num (0=whole, 1..4)
arc_parse_scsi_path:
    li      $v0, CD_SCSI_ID         # default target = 4
    li      $v1, 0                  # default partition = 0 (whole device)
    move    $t0, $a0
apsp_lp:
    lbu     $t1, 0($t0)
    beqz    $t1, apsp_done
    nop
    li      $t2, 0x5C               # '\\' stops device prefix
    beq     $t1, $t2, apsp_done
    nop
    # Match "disk(" (preceded by ')') -> scsi_id = digit inside disk(N)
    li      $t2, 0x29               # ')'
    bne     $t1, $t2, apsp_next
    nop
    lbu     $t3, 1($t0)
    ori     $t3, $t3, 0x20          # tolower
    li      $t2, 0x64               # 'd' -> "disk("
    beq     $t3, $t2, apsp_chk_disk
    nop
    li      $t2, 0x63               # 'c' -> "cdrom("
    beq     $t3, $t2, apsp_chk_cd
    nop
    li      $t2, 0x70               # 'p' -> "partition("
    beq     $t3, $t2, apsp_chk_part
    nop
    b       apsp_next
    nop
apsp_chk_disk:
    lbu     $t3, 2($t0)
    ori     $t3, $t3, 0x20
    li      $t2, 0x69               # 'i'
    bne     $t3, $t2, apsp_next
    nop
    lbu     $t3, 5($t0)             # '('
    li      $t2, 0x28
    bne     $t3, $t2, apsp_next
    nop
    lbu     $t3, 6($t0)             # digit '0'..'6'
    addiu   $v0, $t3, -48
    b       apsp_next
    nop
apsp_chk_cd:
    lbu     $t3, 2($t0)
    ori     $t3, $t3, 0x20
    li      $t2, 0x64               # 'd'
    bne     $t3, $t2, apsp_next
    nop
    lbu     $t3, 6($t0)             # '('
    li      $t2, 0x28
    bne     $t3, $t2, apsp_next
    nop
    lbu     $t3, 7($t0)             # digit '0'..'6'
    addiu   $v0, $t3, -48
    b       apsp_next
    nop
apsp_chk_part:
    lbu     $t3, 2($t0)
    ori     $t3, $t3, 0x20
    li      $t2, 0x61               # 'a'
    bne     $t3, $t2, apsp_next
    nop
    lbu     $t3, 10($t0)            # '('
    li      $t2, 0x28
    bne     $t3, $t2, apsp_next
    nop
    lbu     $t3, 11($t0)            # digit '0'..'4'
    addiu   $v1, $t3, -48
apsp_next:
    addiu   $t0, $t0, 1
    b       apsp_lp
    nop
apsp_done:
    jr      $ra
    nop

# Open(Path, OpenMode, *FileId) -> ARC_STATUS
fv_open:
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    move    $s0, $a0                # Path
    move    $s1, $a2                # *FileId
    move    $s2, $a1                # OpenMode

    # Find first backslash in path (if any) => ISO file path
    move    $t0, $s0
fo_scan:
    lbu     $t1, 0($t0)
    beqz    $t1, fo_nodev
    nop
    li      $t2, 0x5C               # '\\'
    beq     $t1, $t2, fo_iso
    nop
    addiu   $t0, $t0, 1
    b       fo_scan
    nop
fo_iso:
    move    $a0, $t0
    jal     iso_open_path
    nop
    beqz    $v0, fo_noent
    nop
    # Allocate FD 3..7
    li      $t3, ARC_FD_TABLE
    li      $t4, 3
fo_slot:
    li      $t5, 8
    slt     $t6, $t4, $t5
    beqz    $t6, fo_ioerr
    nop
    addiu   $t6, $t4, -2
    sll     $t7, $t6, 4
    sll     $t6, $t6, 3
    addu    $t6, $t6, $t7           # (fd - 2) * 24
    addu    $t6, $t3, $t6
    lw      $t7, 0($t6)             # active?
    beqz    $t7, fo_alloc
    nop
    addiu   $t4, $t4, 1
    b       fo_slot
    nop
fo_alloc:
    li      $t7, 1
    sw      $t7, 0($t6)             # active = 1
    sll     $t7, $v0, 2             # base_lba512 = lba2k * 4
    sw      $t7, 4($t6)
    sw      $v1, 8($t6)             # file_len
    sw      $zero, 12($t6)          # offset = 0
    li      $t7, CD_SCSI_ID
    sw      $t7, 16($t6)            # scsi_id = 4
    sw      $zero, 20($t6)          # is_disk = 0
    sw      $t4, 0($s1)             # *FileId
    li      $v0, ESUCCESS
    b       fo_ret
    nop
fo_noent:
    li      $v0, ENOENT
    b       fo_ret
    nop
fo_nodev:
    # Console devices (multi(...)) -> FD 0 (read) or FD 1 (write)
    lbu     $t0, 0($s0)
    li      $t1, 0x6D               # 'm'
    beq     $t0, $t1, fo_console
    nop
    li      $t1, 0x4D               # 'M'
    beq     $t0, $t1, fo_console
    nop

    # Parse SCSI target ID and optional partition(N)
    move    $a0, $s0
    jal     arc_parse_scsi_path
    nop
    move    $s3, $v0                # scsi_id
    move    $s4, $v1                # part_num (0 = whole device, 1..4 = MBR partition)

    # Probe sector 0 to verify target exists (and read MBR if partition > 0)
    move    $a0, $s3
    li      $a1, 0
    li      $a2, 1
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, fo_nodev_err
    nop

    li      $s5, 0                  # base_lba512 = 0
    bnez    $s4, fo_mbr_part
    nop
    # Whole raw device: for CD-ROM try ISO-9660 PVD Volume Space Size first,
    # otherwise query exact SCSI capacity via READ CAPACITY(10).
    li      $t9, CD_SCSI_ID
    bne     $s3, $t9, fo_rdcap
    nop
    move    $a0, $s3
    li      $a1, 64                 # ISO sector 16 => lba512 = 64
    li      $a2, 4
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, fo_rdcap
    nop
    li      $t0, ARC_STAGE_VA
    lw      $t0, 0($t0)
    lbu     $t1, 1($t0)
    li      $t2, 0x43               # 'C'
    bne     $t1, $t2, fo_rdcap
    nop
    lbu     $t1, 2($t0)
    li      $t2, 0x44               # 'D'
    bne     $t1, $t2, fo_rdcap
    nop
    # ISO-9660 PVD +80..+83: Volume Space Size (LE u32, 2048-byte blocks)
    lbu     $t8, 80($t0)
    lbu     $t2, 81($t0)
    sll     $t2, $t2, 8
    or      $t8, $t8, $t2
    lbu     $t2, 82($t0)
    sll     $t2, $t2, 16
    or      $t8, $t8, $t2
    lbu     $t2, 83($t0)
    sll     $t2, $t2, 24
    or      $t8, $t8, $t2
    beqz    $t8, fo_rdcap
    nop
    li      $t2, 0x00200000         # >= 4 GB in 2 KB blocks?
    sltu    $t3, $t8, $t2
    beqz    $t3, fo_rdcap
    nop
    sll     $t8, $t8, 11            # vol_blocks * 2048 bytes
    b       fo_raw_sz_ok
    nop
fo_rdcap:
    move    $a0, $s3
    jal     scsi_read_capacity
    nop
    beqz    $v0, fo_nodev_err
    nop
    move    $t8, $v0
    b       fo_raw_sz_ok
    nop
fo_mbr_part:
    # Look up MBR partition $s4 (1..4) at ARC_STAGE_VA + 0x1BE + ($s4-1)*16
    li      $t0, ARC_STAGE_VA
    lw      $t0, 0($t0)
    lbu     $t1, 0x1FE($t0)
    li      $t2, 0x55
    bne     $t1, $t2, fo_noent
    nop
    lbu     $t1, 0x1FF($t0)
    li      $t2, 0xAA
    bne     $t1, $t2, fo_noent
    nop
    addiu   $t1, $s4, -1
    sltiu   $t2, $t1, 4
    beqz    $t2, fo_noent
    nop
    sll     $t1, $t1, 4
    addiu   $t1, $t1, 0x1BE
    addu    $t0, $t0, $t1
    # Read unaligned LE u32 start_lba (+8) and num_sectors (+12)
    lbu     $s5, 8($t0)
    lbu     $t2, 9($t0)
    sll     $t2, $t2, 8
    or      $s5, $s5, $t2
    lbu     $t2, 10($t0)
    sll     $t2, $t2, 16
    or      $s5, $s5, $t2
    lbu     $t2, 11($t0)
    sll     $t2, $t2, 24
    or      $s5, $s5, $t2
    lbu     $t8, 12($t0)
    lbu     $t2, 13($t0)
    sll     $t2, $t2, 8
    or      $t8, $t8, $t2
    lbu     $t2, 14($t0)
    sll     $t2, $t2, 16
    or      $t8, $t8, $t2
    lbu     $t2, 15($t0)
    sll     $t2, $t2, 24
    or      $t8, $t8, $t2
    beqz    $t8, fo_noent
    nop
    sll     $t8, $t8, 9             # partition size in bytes

fo_raw_sz_ok:
    # Raw block device (no backslash path) => allocate FD 2..7 (slot = fd - 2)
    li      $t3, ARC_FD_TABLE
    li      $t4, 2
fo_raw_slot:
    li      $t5, 8
    slt     $t6, $t4, $t5
    beqz    $t6, fo_ioerr
    nop
    addiu   $t6, $t4, -2
    sll     $t7, $t6, 4
    sll     $t6, $t6, 3
    addu    $t6, $t6, $t7           # (fd - 2) * 24
    addu    $t6, $t3, $t6
    lw      $t7, 0($t6)             # active? (0=free, 1=file, 2=raw)
    beqz    $t7, fo_raw_alloc
    nop
    addiu   $t4, $t4, 1
    b       fo_raw_slot
    nop
fo_raw_alloc:
    li      $t7, 2                  # active = 2 (raw block device)
    sw      $t7, 0($t6)
    sw      $s5, 4($t6)             # base_lba512
    sw      $t8, 8($t6)             # size in bytes
    sw      $zero, 12($t6)          # offset = 0
    sw      $s3, 16($t6)            # scsi_id
    sw      $zero, 20($t6)
    sw      $t4, 0($s1)             # *FileId
    li      $v0, ESUCCESS
    b       fo_ret
    nop
fo_nodev_err:
    li      $v0, ENODEV
    b       fo_ret
    nop
fo_console:
    # OpenMode 0 (OpenReadOnly) -> FD 0; otherwise -> FD 1
    beqz    $s2, fo_con_in
    nop
    li      $t4, 1
    sw      $t4, 0($s1)
    li      $v0, ESUCCESS
    b       fo_ret
    nop
fo_con_in:
    sw      $zero, 0($s1)
    li      $v0, ESUCCESS
    b       fo_ret
    nop
fo_ioerr:
    li      $v0, EIO
fo_ret:
    lw      $s5, 24($sp)
    lw      $s4, 20($sp)
    lw      $s3, 16($sp)
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

fv_close:
    li      $t0, 2
    sltu    $t1, $a0, $t0
    bnez    $t1, fcl_ok
    nop
    li      $t0, 8
    sltu    $t1, $a0, $t0
    beqz    $t1, fcl_ok
    nop
    addiu   $t1, $a0, -2
    sll     $t2, $t1, 4
    sll     $t1, $t1, 3
    addu    $t1, $t1, $t2
    li      $t3, ARC_FD_TABLE
    addu    $t3, $t3, $t1
    sw      $zero, 0($t3)
fcl_ok:
    li      $v0, ESUCCESS
    jr      $ra
    nop

fv_seek:
    # Seek(FileId, *LARGE_INTEGER Offset, SeekMode)
    li      $t0, 2
    sltu    $t1, $a0, $t0
    bnez    $t1, fsk_err
    nop
    li      $t0, 8
    sltu    $t1, $a0, $t0
    beqz    $t1, fsk_err
    nop
    addiu   $t1, $a0, -2
    sll     $t2, $t1, 4
    sll     $t1, $t1, 3
    addu    $t1, $t1, $t2
    li      $t3, ARC_FD_TABLE
    addu    $t3, $t3, $t1
    lw      $t4, 0($t3)
    beqz    $t4, fsk_err
    nop
    lw      $t5, 0($a1)             # low 32 bits of offset
    beqz    $a2, fsk_abs            # SeekAbsolute=0
    nop
    lw      $t6, 12($t3)
    addu    $t5, $t6, $t5
fsk_abs:
    sw      $t5, 12($t3)
    li      $v0, ESUCCESS
    jr      $ra
    nop
fsk_err:
    li      $v0, EBADF
    jr      $ra
    nop

fv_get_fileinfo:
    li      $t0, 2
    sltu    $t1, $a0, $t0
    bnez    $t1, fgf_err
    nop
    li      $t0, 8
    sltu    $t1, $a0, $t0
    beqz    $t1, fgf_err
    nop
    addiu   $t1, $a0, -2
    sll     $t2, $t1, 4
    sll     $t1, $t1, 3
    addu    $t1, $t1, $t2
    li      $t3, ARC_FD_TABLE
    addu    $t3, $t3, $t1
    lw      $t4, 0($t3)
    beqz    $t4, fgf_err
    nop
    # FILE_INFORMATION: +0x00 StartingAddress(8), +0x08 EndingAddress(8), +0x10 CurrentPosition(8)
    sw      $zero, 0($a1)
    sw      $zero, 4($a1)
    lw      $t5, 8($t3)             # file_len or CD_RAW_SIZE
    sw      $t5, 8($a1)
    sw      $zero, 12($a1)
    lw      $t5, 12($t3)            # offset
    sw      $t5, 16($a1)
    sw      $zero, 20($a1)
    sw      $zero, 24($a1)          # Type / FileNameLength
    li      $v0, ESUCCESS
    jr      $ra
    nop
fgf_err:
    li      $v0, EBADF
    jr      $ra
    nop

fv_get_read_status:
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
    addiu   $sp, $sp, -40
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    sw      $s5, 24($sp)
    move    $s0, $a1                # Buffer
    move    $s1, $a2                # Length
    move    $s2, $a3                # *Count

    # Console FD 0..1?
    li      $t0, 2
    sltu    $t1, $a0, $t0
    bnez    $t1, fr_console
    nop

    # FD 2..7 (slot = fd - 2; active: 1=ISO file, 2=raw CD-ROM)
    li      $t0, 8
    sltu    $t1, $a0, $t0
    beqz    $t1, fr_badf
    nop
    addiu   $t1, $a0, -2
    sll     $t2, $t1, 4
    sll     $t1, $t1, 3
    addu    $t1, $t1, $t2
    li      $s3, ARC_FD_TABLE
    addu    $s3, $s3, $t1
    lw      $t4, 0($s3)
    beqz    $t4, fr_badf
    nop

    # Clamp length to remaining bytes
    lw      $t5, 8($s3)             # file_len or CD_RAW_SIZE
    lw      $t6, 12($s3)            # offset
    subu    $t7, $t5, $t6
    blez    $t7, fr_zero
    nop
    sltu    $t8, $t7, $s1
    beqz    $t8, fr_file_go
    nop
    move    $s1, $t7
fr_file_go:
    li      $s4, 0                  # bytes copied
fr_file_loop:
    beq     $s4, $s1, fr_file_done
    nop
    # Current byte offset = offset + $s4
    lw      $t6, 12($s3)
    addu    $t6, $t6, $s4
    srl     $t8, $t6, 9             # block offset (512B)
    andi    $s5, $t6, 0x1FF         # offset within block
    lw      $t9, 4($s3)             # base_lba512
    addu    $a1, $t9, $t8
    lw      $a0, 16($s3)            # scsi_id
    li      $a2, 1                  # 1 sector (512B)
    li      $t0, ARC_STAGE_VA
    lw      $a3, 0($t0)
    jal     scsi_read_blocks
    nop
    bnez    $v0, fr_ioerr
    nop
    li      $t0, ARC_STAGE_VA
    lw      $t0, 0($t0)
    addu    $t0, $t0, $s5
fr_copy_blk:
    beq     $s4, $s1, fr_file_done
    nop
    li      $t1, 512
    slt     $t2, $s5, $t1
    beqz    $t2, fr_file_loop
    nop
    lbu     $t2, 0($t0)
    sb      $t2, 0($s0)
    addiu   $t0, $t0, 1
    addiu   $s0, $s0, 1
    addiu   $s4, $s4, 1
    addiu   $s5, $s5, 1
    b       fr_copy_blk
    nop
fr_file_done:
    lw      $t6, 12($s3)
    addu    $t6, $t6, $s4
    sw      $t6, 12($s3)
    beqz    $s2, fr_ok
    nop
    sw      $s4, 0($s2)
    b       fr_ok
    nop
fr_zero:
    beqz    $s2, fr_ok
    nop
    sw      $zero, 0($s2)
fr_ok:
    li      $v0, ESUCCESS
    b       fr_ret
    nop

fr_console:
    li      $t4, 0
fr_cloop:
    beq     $t4, $s1, fr_cdone
    nop
    jal     arc_getchar
    nop
    sb      $v0, 0($s0)
    addiu   $s0, $s0, 1
    addiu   $t4, $t4, 1
    b       fr_cloop
    nop
fr_cdone:
    beqz    $s2, fr_ok
    nop
    sw      $t4, 0($s2)
    b       fr_ok
    nop
fr_badf:
    li      $v0, EBADF
    b       fr_ret
    nop
fr_ioerr:
    li      $v0, EIO
fr_ret:
    lw      $s5, 24($sp)
    lw      $s4, 20($sp)
    lw      $s3, 16($sp)
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 40
    jr      $ra
    nop

# Write(FileId, Buffer, Length, *Count) -> ARC_STATUS
fv_write:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a1
    move    $s1, $a2
    move    $s2, $a3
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
# Serial console helpers
# ----------------------------------------------------------------------------
arc_putchar:
    li      $t0, COM1_LSR
ap_wait:
    lbu     $t1, 0($t0)
    andi    $t1, $t1, 0x20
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
    andi    $t1, $t1, 0x01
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
    addiu   $t0, $t0, 55
    b       aph_emit
    nop
aph_digit:
    addiu   $t0, $t0, 48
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
    move    $s0, $a0
    addiu   $s1, $a1, -1
    li      $s2, 0
ags_loop:
    jal     arc_getchar
    nop
    li      $t0, 0x0D
    beq     $v0, $t0, ags_done
    nop
    li      $t0, 0x0A
    beq     $v0, $t0, ags_done
    nop
    li      $t0, 0x08
    beq     $v0, $t0, ags_bs
    nop
    li      $t0, 0x7F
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
# Command dispatcher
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
    la      $a1, cmd_boot
    jal     arc_streq
    nop
    bnez    $v0, aec_boot
    nop

    move    $a0, $s0
    la      $a1, cmd_boot_disk_s
    jal     arc_streq
    nop
    bnez    $v0, aec_boot_disk
    nop

    move    $a0, $s0
    la      $a1, cmd_boot_cd_s
    jal     arc_streq
    nop
    bnez    $v0, aec_boot_cd
    nop

    move    $a0, $s0
    la      $a1, cmd_ls_host
    li      $a2, 8
    jal     arc_strneq
    nop
    bnez    $v0, aec_ls_host
    nop

    move    $a0, $s0
    la      $a1, cmd_boot_host
    li      $a2, 10
    jal     arc_strneq
    nop
    bnez    $v0, aec_boot_host
    nop

    move    $a0, $s0
    la      $a1, cmd_setenv
    li      $a2, 7
    jal     arc_strneq
    nop
    bnez    $v0, aec_setenv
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
    b       aec_done
    nop

aec_boot:
    # Auto-boot installed NT 4.0 from RZ0 if OSLOADER.EXE exists, else CD-ROM
    jal     cmd_boot_disk
    nop
    beqz    $v0, aec_done
    nop
aec_boot_cd:
    jal     cmd_boot_nt
    nop
    b       aec_done
    nop

aec_boot_disk:
    jal     cmd_boot_disk
    nop
    beqz    $v0, aec_done
    nop
    la      $a0, str_no_osldr
    jal     arc_puts
    nop
    b       aec_done
    nop

aec_ls_host:
    addiu   $a0, $s0, 8
    jal     cmd_ls_host_fn
    nop
    b       aec_done
    nop

aec_setenv:
    # setenv KEY=VALUE (splits on first '=')
    addiu   $a0, $s0, 7
    move    $t0, $a0
ase_find:
    lbu     $t1, 0($t0)
    beqz    $t1, aec_done
    nop
    li      $t2, 61                 # '='
    beq     $t1, $t2, ase_eq
    nop
    addiu   $t0, $t0, 1
    b       ase_find
    nop
ase_eq:
    sb      $zero, 0($t0)
    addiu   $a1, $t0, 1
    jal     fv_set_env
    nop
    b       aec_done
    nop

aec_boot_host:
    addiu   $a0, $s0, 10
    jal     cmd_boot_host_fn
    nop

aec_done:
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# arc_strneq($a0, $a1, $a2=len) -> $v0 = 1 if first $a2 bytes equal, 0 otherwise
arc_strneq:
asne_lp:
    beqz    $a2, asne_yes
    nop
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, asne_no
    nop
    beqz    $t0, asne_yes
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $a2, $a2, -1
    b       asne_lp
    nop
asne_yes:
    li      $v0, 1
    jr      $ra
    nop
asne_no:
    li      $v0, 0
    jr      $ra
    nop

# arc_put_uint($a0=u32) -> print unsigned decimal
arc_put_uint:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    li      $s1, 0
    bnez    $s0, apu_div
    nop
    li      $a0, 48
    jal     arc_putchar
    nop
    b       apu_done
    nop
apu_div:
    li      $t0, 10
    divu    $s0, $t0
    mflo    $s0
    mfhi    $t1
    addiu   $t1, $t1, 48
    addiu   $t2, $sp, 12
    addu    $t2, $t2, $s1
    sb      $t1, 0($t2)
    addiu   $s1, $s1, 1
    bnez    $s0, apu_div
    nop
apu_emit:
    addiu   $s1, $s1, -1
    addiu   $t2, $sp, 12
    addu    $t2, $t2, $s1
    lbu     $a0, 0($t2)
    jal     arc_putchar
    nop
    bnez    $s1, apu_emit
    nop
apu_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# ============================================================================
# Clean-Room Firmware HOSTFS: ls host:[path] & boot host:<file> [SIMH-HOSTFS]
# Supports ELF32, COFF 0x0166 (NT SETUPLDR), PE/COFF MZ (OSLOADER.EXE), & raw.
# Little-endian 64-bit descriptor word order: low word at +0, high word at +4.
# ============================================================================
mhfs_copy_relpath:
    li      $t0, WS_HFS_PATH
    li      $t1, 0
mhcr_lp:
    lbu     $t2, 0($a0)
    beqz    $t2, mhcr_end
    nop
    li      $t3, 32
    beq     $t2, $t3, mhcr_end
    nop
    li      $t3, 250
    slt     $t4, $t1, $t3
    beqz    $t4, mhcr_end
    nop
    sb      $t2, 0($t0)
    addiu   $a0, $a0, 1
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    b       mhcr_lp
    nop
mhcr_end:
    sb      $zero, 0($t0)
    jr      $ra
    nop

mhfs_zero_req:
    li      $t0, WS_HFS_REQ
    li      $t1, 16
mhzr_lp:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, mhzr_lp
    nop
    jr      $ra
    nop

mhfs_call:
    li      $t0, HOSTFS_BASE
    li      $t1, 0x00002500         # PA(WS_HFS_REQ)
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)
    li      $t1, 1
    sw      $t1, 12($t0)
    lw      $v0, 12($t0)
    jr      $ra
    nop

cmd_ls_host_fn:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0
    li      $t0, HOSTFS_BASE
    lw      $t1, 0($t0)
    li      $t2, HOSTFS_MAGIC
    bne     $t1, $t2, mlh_nohost
    nop
    move    $a0, $s0
    jal     mhfs_copy_relpath
    nop
    li      $s1, 0
mlh_lp:
    jal     mhfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 6                  # HOSTFS_OP_READDIR
    sw      $t1, 0x00($t0)
    sw      $s1, 0x10($t0)          # LE offset.lo
    li      $t1, 0x00002580         # PA(WS_HFS_NAME)
    sw      $t1, 0x18($t0)
    li      $t1, 255
    sw      $t1, 0x20($t0)
    li      $t1, 0x00002680         # PA(WS_HFS_PATH)
    sw      $t1, 0x28($t0)
    jal     mhfs_call
    nop
    bltz    $v0, mlh_err
    nop
    beqz    $v0, mlh_done
    nop
    li      $a0, WS_HFS_NAME
    jal     arc_puts
    nop
    li      $t0, WS_HFS_REQ
    lw      $t1, 0x38($t0)          # mode
    lw      $s2, 0x30($t0)          # LE file_size.lo
    li      $t2, 2
    beq     $t1, $t2, mlh_dir
    nop
    la      $a0, str_hfs_sp2
    jal     arc_puts
    nop
    move    $a0, $s2
    jal     arc_put_uint
    nop
    la      $a0, str_crlf
    jal     arc_puts
    nop
    b       mlh_next
    nop
mlh_dir:
    la      $a0, str_hfs_dir
    jal     arc_puts
    nop
mlh_next:
    addiu   $s1, $s1, 1
    b       mlh_lp
    nop
mlh_nohost:
    la      $a0, str_hfs_unatt
    jal     arc_puts
    nop
    b       mlh_done
    nop
mlh_err:
    la      $a0, str_hfs_err
    jal     arc_puts
    nop
mlh_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

cmd_boot_host_fn:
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
    bne     $t1, $t2, mbh_nohost
    nop
    move    $a0, $s0
    jal     mhfs_copy_relpath
    nop
    jal     mhfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 1                  # HOSTFS_OP_OPEN
    sw      $t1, 0x00($t0)
    li      $t1, 0x00002680         # PA(WS_HFS_PATH)
    sw      $t1, 0x28($t0)
    jal     mhfs_call
    nop
    bltz    $v0, mbh_err
    nop
    move    $s1, $v0                # fd
    li      $t0, WS_HFS_REQ
    lw      $t1, 0x34($t0)          # LE file_size.hi
    bnez    $t1, mbh_toobig
    nop
    lw      $s2, 0x30($t0)          # LE file_size.lo
    blez    $s2, mbh_close_err
    nop
    # Peek first 4 bytes to detect ELF32 / COFF 0x0166 / PE MZ / raw binary
    jal     mhfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 2
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    li      $t1, 0x00002580         # PA(WS_HFS_NAME)
    sw      $t1, 0x18($t0)
    li      $t1, 4
    sw      $t1, 0x20($t0)
    jal     mhfs_call
    nop
    bltz    $v0, mbh_close_err
    nop
    li      $t0, WS_HFS_NAME
    lw      $t1, 0($t0)
    li      $t2, 0x464C457F         # ELF32 LE
    beq     $t1, $t2, mbh_kind_elf
    nop
    andi    $t3, $t1, 0xFFFF
    li      $t2, 0x0166             # Raw COFF R4000 (NT SETUPLDR)
    beq     $t3, $t2, mbh_kind_coff
    nop
    li      $t2, 0x5A4D             # PE/COFF MZ (NT OSLOADER.EXE)
    beq     $t3, $t2, mbh_kind_pe
    nop
    # Raw binary: load at WS_HFS_RAW (PA 0x00100000), bounded below top 2 MB
    li      $t0, ARC_RAM_BYTES
    lw      $t0, 0($t0)
    li      $t1, 0x00300000         # 0x00100000 load base + 0x00200000 top reserve
    sltu    $t2, $t0, $t1
    bnez    $t2, mbh_toobig
    nop
    subu    $t0, $t0, $t1           # max raw bytes
    sltu    $t2, $t0, $s2
    bnez    $t2, mbh_toobig
    nop
    li      $s3, WS_HFS_RAW         # Direct raw load VA (0x80100000)
    li      $s6, 0                  # kind=0 (raw)
    b       mbh_rd_init
    nop
mbh_kind_elf:
    li      $s6, 1                  # kind=1 (ELF32)
    b       mbh_dyn_stage
    nop
mbh_kind_coff:
    li      $s6, 2                  # kind=2 (COFF 0x0166)
    b       mbh_dyn_stage
    nop
mbh_kind_pe:
    li      $s6, 3                  # kind=3 (PE MZ)
mbh_dyn_stage:
    # Dynamic staging below top-1MB ARC_STAGE_VA down to HFS_STAGE_MIN (8 MB):
    #   aligned_sz = (file_size + 0xFFF) & ~0xFFF
    #   avail = (ram_bytes - 0x00100000) - HFS_STAGE_MIN
    #   stage_pa = (ram_bytes - 0x00100000) - aligned_sz
    li      $t0, ARC_RAM_BYTES
    lw      $t0, 0($t0)
    li      $t1, 0x00100000         # preserve top 1 MB ARC_STAGE_VA
    subu    $t0, $t0, $t1           # top = ram_bytes - 1 MB
    li      $t1, HFS_STAGE_MIN
    sltu    $t2, $t0, $t1
    bnez    $t2, mbh_toobig
    nop
    subu    $t3, $t0, $t1           # avail = top - HFS_STAGE_MIN
    addiu   $t4, $s2, 4095
    li      $t5, 0xFFFFF000
    and     $t4, $t4, $t5           # aligned_sz (4 KB)
    sltu    $t2, $t3, $t4           # aligned_sz > avail?
    bnez    $t2, mbh_toobig
    nop
    subu    $t5, $t0, $t4           # stage_pa = top - aligned_sz
    li      $t6, 0x80000000
    or      $s3, $t5, $t6           # KSEG0 stage VA
mbh_rd_init:
    li      $s4, 0
    li      $t0, 0x1FFFFFFF
    and     $s5, $s3, $t0
mbh_rd_lp:
    sltu    $t0, $s4, $s2
    beqz    $t0, mbh_rd_done
    nop
    jal     mhfs_zero_req
    nop
    subu    $t1, $s2, $s4
    li      $t2, 32768
    sltu    $t3, $t2, $t1
    beqz    $t3, mbh_rd_go
    nop
    move    $t1, $t2
mbh_rd_go:
    li      $t0, WS_HFS_REQ
    li      $t2, 2
    sw      $t2, 0x00($t0)
    sw      $s1, 0x08($t0)
    sw      $s4, 0x10($t0)
    sw      $s5, 0x18($t0)
    sw      $t1, 0x20($t0)
    jal     mhfs_call
    nop
    blez    $v0, mbh_close_err
    nop
    addu    $s4, $s4, $v0
    addu    $s5, $s5, $v0
    b       mbh_rd_lp
    nop
mbh_rd_done:
    jal     mhfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     mhfs_call
    nop
    beqz    $s6, mbh_jump_raw
    nop
    li      $t0, 1
    beq     $s6, $t0, mbh_load_elf
    nop
    li      $t0, 2
    beq     $s6, $t0, mbh_load_coff
    nop
    # PE/COFF MZ loader (e.g. OSLOADER.EXE): e_lfanew at +0x3C
    lw      $t0, 0x3C($s3)
    addu    $t0, $s3, $t0           # PE sig ptr
    lw      $t1, 0($t0)
    li      $t2, 0x00004550         # "PE\0\0"
    bne     $t1, $t2, mbh_err
    nop
    addiu   $t0, $t0, 4             # COFF FileHeader
    lhu     $t2, 2($t0)             # NumberOfSections
    lhu     $t3, 16($t0)            # SizeOfOptionalHeader
    lw      $t4, 36($t0)            # AddressOfEntryPoint (opt + 16 = 20 + 16)
    lw      $t5, 48($t0)            # ImageBase (opt + 28 = 20 + 28)
    addu    $s1, $t5, $t4           # Entry VA
    addiu   $t6, $t0, 20
    addu    $t6, $t6, $t3           # First section header
mbh_pe_lp:
    beqz    $t2, mbh_jump_arc
    nop
    lw      $t7, 12($t6)            # VirtualAddress (RVA)
    lw      $t8, 16($t6)            # SizeOfRawData
    lw      $t9, 20($t6)            # PointerToRawData
    beqz    $t8, mbh_pe_next
    nop
    beqz    $t9, mbh_pe_next
    nop
    addu    $a0, $s3, $t9           # src
    addu    $a1, $t5, $t7           # dst = ImageBase + RVA
mbh_pe_cp:
    beqz    $t8, mbh_pe_next
    nop
    lbu     $a2, 0($a0)
    sb      $a2, 0($a1)
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $t8, $t8, -1
    b       mbh_pe_cp
    nop
mbh_pe_next:
    addiu   $t6, $t6, 40
    addiu   $t2, $t2, -1
    b       mbh_pe_lp
    nop

mbh_load_coff:
    lhu     $t2, 2($s3)             # NumberOfSections
    lhu     $t3, 16($s3)            # SizeOfOptionalHeader
    lw      $s1, 36($s3)            # EntryPoint
    addiu   $t6, $s3, 20
    addu    $t6, $t6, $t3
mbh_cf_lp:
    beqz    $t2, mbh_jump_arc
    nop
    lw      $t7, 12($t6)            # VirtualAddress
    lw      $t8, 16($t6)            # SizeOfRawData
    lw      $t9, 20($t6)            # PointerToRawData
    beqz    $t7, mbh_cf_next        # Skip non-allocated sections (e.g. .gnu.attributes)
    nop
    beqz    $t8, mbh_cf_next
    nop
    beqz    $t9, mbh_cf_next
    nop
    addu    $a0, $s3, $t9
    move    $a1, $t7
mbh_cf_cp:
    beqz    $t8, mbh_cf_next
    nop
    lbu     $a2, 0($a0)
    sb      $a2, 0($a1)
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $t8, $t8, -1
    b       mbh_cf_cp
    nop
mbh_cf_next:
    addiu   $t6, $t6, 40
    addiu   $t2, $t2, -1
    b       mbh_cf_lp
    nop

mbh_load_elf:
    lw      $s1, 0x18($s3)          # e_entry
    lw      $t0, 0x1C($s3)          # e_phoff
    lhu     $t1, 0x2A($s3)          # e_phentsize
    lhu     $t2, 0x2C($s3)          # e_phnum
    addu    $t0, $s3, $t0
mbh_ph_lp:
    beqz    $t2, mbh_jump_entry
    nop
    lw      $t3, 0x00($t0)
    li      $t4, 1
    bne     $t3, $t4, mbh_ph_next
    nop
    lw      $t4, 0x04($t0)
    lw      $t5, 0x08($t0)
    lw      $t6, 0x10($t0)
    lw      $t7, 0x14($t0)
    addu    $t4, $s3, $t4
    move    $t8, $t5
    move    $t9, $t6
mbh_cp_lp:
    beqz    $t9, mbh_bss_chk
    nop
    lbu     $a0, 0($t4)
    sb      $a0, 0($t8)
    addiu   $t4, $t4, 1
    addiu   $t8, $t8, 1
    addiu   $t9, $t9, -1
    b       mbh_cp_lp
    nop
mbh_bss_chk:
    subu    $t9, $t7, $t6
mbh_bss_lp:
    blez    $t9, mbh_ph_next
    nop
    sb      $zero, 0($t8)
    addiu   $t8, $t8, 1
    addiu   $t9, $t9, -1
    b       mbh_bss_lp
    nop
mbh_ph_next:
    addu    $t0, $t0, $t1
    addiu   $t2, $t2, -1
    b       mbh_ph_lp
    nop

mbh_jump_arc:
    li      $t0, ARC_ARGV_BASE
    la      $t1, str_arg0
    sw      $t1, 0($t0)
    la      $t1, str_arg1
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)
    li      $t0, ARC_ENVP_BASE
    la      $t1, str_env0
    sw      $t1, 0($t0)
    la      $t1, str_env1
    sw      $t1, 4($t0)
    la      $t1, str_env2
    sw      $t1, 8($t0)
    sw      $zero, 12($t0)
    li      $a0, 2
    li      $a1, ARC_ARGV_BASE
    li      $a2, ARC_ENVP_BASE
    jalr    $s1
    nop
    b       mbh_done
    nop

mbh_jump_raw:
    move    $s1, $s3
mbh_jump_entry:
    jalr    $s1
    nop
    b       mbh_done
    nop
mbh_toobig:
    jal     mhfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     mhfs_call
    nop
    la      $a0, str_hfs_toobig
    jal     arc_puts
    nop
    b       mbh_done
    nop
mbh_close_err:
    jal     mhfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     mhfs_call
    nop
mbh_err:
    la      $a0, str_hfs_err
    jal     arc_puts
    nop
    b       mbh_done
    nop
mbh_nohost:
    la      $a0, str_hfs_unatt
    jal     arc_puts
    nop
mbh_done:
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

# ----------------------------------------------------------------------------
# Read-only strings
# ----------------------------------------------------------------------------
str_banner:
    .asciiz "\r\nsimh-ng MIPS Magnum R4000 Clean-Room ARC 1.2 Firmware v0.2 (Little-Endian)\r\n"
str_banner_ftr:
    .asciiz "Press ESC to stop autoboot, or enter the ARC Command Monitor.\r\n"
str_rev:
    .asciiz "R4030 Revision: 0x"
str_spb_ok:
    .asciiz "ARC SPB @ 0x80001000 | FV @ 0x80001100 | NCR 53C94 SCSI + R4030 DMA\r\n"
str_prompt:
    .asciiz "ARC> "
str_crlf:
    .asciiz "\r\n"
str_exc:
    .asciiz "\r\nARC TRAP Cause=0x"
str_epc:
    .asciiz " EPC=0x"
str_bv:
    .asciiz " BadVAddr=0x"
str_ra_dbg:
    .asciiz " RA=0x"
str_halting:
    .asciiz "System halted.\r\n"
str_unknown:
    .asciiz "Unknown command. Type 'help'.\r\n"
str_help:
    .asciiz "Commands: help, info, spb, boot [disk|cd|host:<file>], ls host:[path], halt, reset\r\n"
str_info:
    .asciiz "MIPS Magnum R4000 (R4030/Jazz, LE) | COM1: 0xE0006000 | SCSI: 0xE0002000\r\n"
str_spb_sig:
    .asciiz "SPB Sig=0x"
str_spb_fv:
    .asciiz " FirmwareVector=0x"
str_booting:
    .asciiz "Booting \\MIPS\\SETUPLDR from CD-ROM (rz4)...\r\n"
str_boot_disk:
    .asciiz "Booting \\OS\\WINNT40\\OSLOADER.EXE from RZ0 Partition 1, size=0x"
str_no_osldr:
    .asciiz "ERROR: \\OS\\WINNT40\\OSLOADER.EXE not found on RZ0 Partition 1.\r\n"
str_fat_os:
    .asciiz "OS         "
str_fat_winnt40:
    .asciiz "WINNT40    "
str_fat_osloader:
    .asciiz "OSLOADEREXE"
str_darg0:
    .asciiz "scsi(0)disk(0)rdisk(0)partition(1)\\os\\winnt40\\osloader.exe"
str_darg1:
    .asciiz "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
str_darg2:
    .asciiz "OSLOADER=scsi(0)disk(0)rdisk(0)partition(1)\\os\\winnt40\\osloader.exe"
str_darg3:
    .asciiz "OSLOADPARTITION=scsi(0)disk(0)rdisk(0)partition(2)"
str_darg4:
    .asciiz "OSLOADFILENAME=\\WINNT"
str_setupldr_path:
    .asciiz "\\MIPS\\SETUPLDR"
str_ldr_found:
    .asciiz "Found SETUPLDR, size=0x"
str_ldr_jump:
    .asciiz "Jumping to SETUPLDR entry=0x"
str_no_ldr:
    .asciiz "ERROR: \\MIPS\\SETUPLDR not found on CD-ROM.\r\n"
str_io_err:
    .asciiz "ERROR: SCSI read failure.\r\n"
str_bad_coff:
    .asciiz "ERROR: Invalid COFF machine type (expected 0x0166).\r\n"
str_unimp_fv:
    .asciiz "[ARC] Unimplemented FV caller ra=0x"

str_sys_ident:
    .asciiz "Microsoft-Jazz"
str_cpu_ident:
    .asciiz "R4000-100"
str_mfa_ident:
    .asciiz "Jazz-Internal Bus"
str_g364_ident:
    .asciiz "Jazz G364"
str_vxl_ident:
    .asciiz "VXL"
str_mon_ident:
    .asciiz "MAGNUM-MONITOR"
str_scsi_ident:
    .asciiz "Emulex ESP216"
str_kbd_ident:
    .asciiz "PCAT_ENHANCED"
str_mouse_ident:
    .asciiz "PS2 MOUSE"
str_sonic_ident:
    .asciiz "SONIC"
str_mac_ident:
    .asciiz "08002B4D4147"
str_com1_ident:
    .asciiz "COM1"
    .align 2
# MONITOR_CONFIGURATION_DATA (26 bytes, 640x480 @ 60Hz) [ARC] §4.3.2.5
cfg_monitor_640x480:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x63380280              # HorizRes=640, HorizDisplayTime=25400
    .word   0x027B076C              # HorizBackPorch=1900, HorizFrontPorch=635
    .word   0x01E00EE2              # HorizSync=3810, VertRes=480
    .word   0x000A0021              # VertBackPorch=33, VertFrontPorch=10
    .word   0x00000002              # VertSync=2, HorizScreenSize=0
    .word   0x00000000              # VertScreenSize=0, pad

# Jazz DisplayController ConfigurationData (32 bytes) [ARC] [R4030] [G364]
# Matches Jazz ARC VIDEO_HARDWARE_CONFIGURATION_DATA layout:
#   +0x00 Version(u16), +0x02 Revision(u16), +0x04 Irql(u16), +0x06 Vector(u16),
#   +0x08 ControlBase, +0x0C ControlSize, +0x10 CursorBase, +0x14 CursorSize,
#   +0x18 FrameBase, +0x1C FrameSize
cfg_g364:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x00140004              # Irql=4 (DEVICE_LEVEL), Vector=20 (0x14, Video IRQ 3)
    .word   0x60080000              # ControlBase
    .word   0x00002000              # ControlSize
    .word   0x60180000              # CursorBase / Reset
    .word   0x00001000              # CursorSize
    .word   0x40000000              # FrameBase (VRAM)
    .word   0x00200000              # FrameSize (2 MB)

# Jazz VXL484 DisplayController ConfigurationData (32 bytes) [ARC] [R4030] [BT484]
cfg_vxl:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x00140004              # Irql=4 (DEVICE_LEVEL), Vector=20 (0x14, Video IRQ 3)
    .word   0x60000000              # ControlBase (4 MB VXL/Jaguar window)
    .word   0x00400000              # ControlSize
    .word   0x60300000              # CursorBase / Board registers
    .word   0x00000148              # CursorSize
    .word   0x40000000              # FrameBase (4 MB VRAM)
    .word   0x00400000              # FrameSize (4 MB)

# CM_PARTIAL_RESOURCE_LIST + CM_SCSI_DEVICE_DATA for NCR 53C94 SCSI (80 bytes) [ARC] [R4030]
cfg_scsi:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x00000004              # Count=4
    # [0] Memory: NCR 53C94 PA 0x80002000, len 0x00001000
    .word   0x00000103
    .word   0x80002000
    .word   0x00000000
    .word   0x00001000
    # [1] Interrupt: Jazz local IRQ 5 (SCSI -> DEVICE_LEVEL=4, Vector=17+5=22)
    .word   0x00000102
    .word   0x00000004              # Level=DEVICE_LEVEL(4)
    .word   0x00000016              # Vector=22 (0x16)
    .word   0xFFFFFFFF
    # [2] DMA: R4030 DMA channel 0
    .word   0x00000104              # Type=Dma(4)
    .word   0x00000000              # Channel=0
    .word   0x00000000              # Port=0
    .word   0x00000000              # Reserved
    # [3] DeviceSpecific: CM_SCSI_DEVICE_DATA (8 bytes)
    .word   0x00000105              # Type=DeviceSpecific(5)
    .word   0x00000008              # DataSize=8
    .word   0x00000000
    .word   0x00000000
    # CM_SCSI_DEVICE_DATA: Version=0, Revision=0, HostIdentifier=7
    .word   0x00000000
    .word   0x00000007

# CM_PARTIAL_RESOURCE_LIST for i8042 KeyboardController (56 bytes) [ARC] [R4030]
# NT i8042prt.sys expects CmResourceTypePort (1) with Flags=CM_RESOURCE_PORT_MEMORY (0)
# for Data (+0) and Status/Command (+1) ports on Jazz.
cfg_kbd:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x00000003              # Count=3
    # [0] Port (Memory-mapped): i8042 Data PA 0x80005000, len 1
    .word   0x00000101              # Type=Port(1), Share=DeviceExclusive(1), Flags=PORT_MEMORY(0)
    .word   0x80005000
    .word   0x00000000
    .word   0x00000001
    # [1] Port (Memory-mapped): i8042 Status/Cmd PA 0x80005001, len 1
    .word   0x00000101
    .word   0x80005001
    .word   0x00000000
    .word   0x00000001
    # [2] Interrupt: Jazz local IRQ 6 (Keyboard -> DEVICE_LEVEL=4, Vector=17+6=23)
    .word   0x00000102
    .word   0x00000004              # Level=DEVICE_LEVEL(4)
    .word   0x00000017              # Vector=23 (0x17)
    .word   0xFFFFFFFF

# CM_PARTIAL_RESOURCE_LIST for i8042 PointerController (56 bytes) [ARC] [R4030]
cfg_mouse:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x00000003              # Count=3
    # [0] Port (Memory-mapped): i8042 Data PA 0x80005000, len 1
    .word   0x00000101
    .word   0x80005000
    .word   0x00000000
    .word   0x00000001
    # [1] Port (Memory-mapped): i8042 Status/Cmd PA 0x80005001, len 1
    .word   0x00000101
    .word   0x80005001
    .word   0x00000000
    .word   0x00000001
    # [2] Interrupt: Jazz local IRQ 7 (Mouse -> DEVICE_LEVEL=4, Vector=17+7=24)
    .word   0x00000102
    .word   0x00000004              # Level=DEVICE_LEVEL(4)
    .word   0x00000018              # Vector=24 (0x18)
    .word   0xFFFFFFFF

# CM_PARTIAL_RESOURCE_LIST + CM_SONIC_DEVICE_DATA for DP83932 SONIC (72 bytes)
# [ARC] [R4030] [DP83932]
cfg_sonic:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x00000003              # Count=3
    # [0] Port (Memory-mapped): DP83932 SONIC PA 0x80001000, len 0x00001000
    # NT SONIC.SYS calls NdisMRegisterIoPortRange, expecting CmResourceTypePort (1)
    # with Flags=CM_RESOURCE_PORT_MEMORY (0) on Jazz [ARC] [R4030] [DP83932].
    .word   0x00000101
    .word   0x80001000
    .word   0x00000000
    .word   0x00001000
    # [1] Interrupt: Jazz local IRQ 4 (SONIC -> DEVICE_LEVEL=4, Vector=17+4=21)
    .word   0x00000102
    .word   0x00000004              # Level=DEVICE_LEVEL(4)
    .word   0x00000015              # Vector=21 (0x15)
    .word   0xFFFFFFFF
    # [2] DeviceSpecific: CM_SONIC_DEVICE_DATA (14 bytes, padded to 16)
    .word   0x00000105              # Type=DeviceSpecific(5)
    .word   0x0000000E              # DataSize=14
    .word   0x00000000
    .word   0x00000000
    .word   0x00000000              # Version=0, Revision=0
    .word   0x00080020              # DCR=0x0020 (DW=32-bit), MAC[0..1]=08:00
    .word   0x47414D2B              # MAC[2..5]=2B:4D:41:47
    # Jazz EthernetAddress checksum: MAC[6]=0x00, MAC[7]=0xFF - ones_comp_sum(MAC[0..5])
    # For 08:00:2B:4D:41:47, sum=0x108 -> 0x09, so MAC[7]=0xF6 (else NT SONIC logs 0xC0001390).
    .word   0x0000F600              # MAC[6..7]=00:F6 (checksum)

# CM_PARTIAL_RESOURCE_LIST + CM_SERIAL_DEVICE_DATA for COM1 (68 bytes) [ARC] [NS16550A]
cfg_com1:
    .word   0x00000001              # Version=1, Revision=0
    .word   0x00000003              # Count=3
    # [0] Port (Memory-mapped): NS16550A COM1 PA 0x80006000, len 8
    .word   0x00000101
    .word   0x80006000
    .word   0x00000000
    .word   0x00000008
    # [1] Interrupt: Jazz local IRQ 8 (COM1 -> DEVICE_LEVEL=4, Vector=17+8=25)
    .word   0x00000102
    .word   0x00000004              # Level=DEVICE_LEVEL(4)
    .word   0x00000019              # Vector=25 (0x19)
    .word   0xFFFFFFFF
    # [2] DeviceSpecific: CM_SERIAL_DEVICE_DATA (12 bytes)
    .word   0x00000105              # Type=DeviceSpecific(5)
    .word   0x0000000C              # DataSize=12
    .word   0x00000000              # Reserved1
    .word   0x00000000              # Reserved2
    # CM_SERIAL_DEVICE_DATA (+0x38..+0x43)
    .word   0x00000000              # Version=0, Revision=0
    .word   0x001C2000              # BaudClock = 1,843,200 Hz
    .word   0x00000000              # Reserved
str_arg0:
    .asciiz "scsi(0)cdrom(4)fdisk(0)\\MIPS\\SETUPLDR"
str_arg1:
    .asciiz "OSLOADOPTIONS="
str_env0:
    .asciiz "CONSOLEIN=multi(0)key(0)keyboard(0)"
str_env1:
    .asciiz "CONSOLEOUT=multi(0)video(0)monitor(0)"
str_env2:
    .asciiz "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)"
str_envk_conin:
    .asciiz "CONSOLEIN"
str_envk_conout:
    .asciiz "CONSOLEOUT"
str_envk_syspart:
    .asciiz "SYSTEMPARTITION"
str_envk_osloadpart:
    .asciiz "OSLOADPARTITION"
str_envk_osloadfile:
    .asciiz "OSLOADFILENAME"
str_envv_conin:
    .asciiz "multi(0)key(0)keyboard(0)"
str_envv_conout:
    .asciiz "multi(0)video(0)monitor(0)"
str_envv_syspart:
    .asciiz "scsi(0)disk(0)rdisk(0)partition(1)"
str_envv_osloadpart:
    .asciiz "scsi(0)cdrom(4)fdisk(0)"
str_envv_osloadfile:
    .asciiz "netbsd"

cmd_help:
    .asciiz "help"
cmd_info:
    .asciiz "info"
cmd_spb:
    .asciiz "spb"
cmd_boot:
    .asciiz "boot"
cmd_boot_disk_s:
    .asciiz "boot disk"
cmd_boot_cd_s:
    .asciiz "boot cd"
cmd_ls_host:
    .asciiz "ls host:"
cmd_boot_host:
    .asciiz "boot host:"
cmd_setenv:
    .asciiz "setenv "
str_hfs_unatt:
    .asciiz "?HOSTFS not attached\r\n"
str_hfs_err:
    .asciiz "?HOSTFS error\r\n"
str_hfs_toobig:
    .asciiz "?HOSTFS file too large for RAM\r\n"
str_hfs_sp2:
    .asciiz "  "
str_hfs_dir:
    .asciiz "/\r\n"
cmd_halt:
    .asciiz "halt"
cmd_reset:
    .asciiz "reset"
