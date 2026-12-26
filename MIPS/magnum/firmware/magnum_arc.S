# magnum_arc.S: Clean-room ARC 1.2 Firmware for MIPS Magnum R4000 (Little-Endian)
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
.equ ARC_COMP_BASE,   0x80001500     # ConfigurationTree nodes (0x40 bytes each)
.equ ARC_TIME_BASE,   0x80001800     # TIME_FIELDS (16 bytes)
.equ ARC_FILEINFO_VA, 0x80001820     # FILE_INFORMATION
.equ ARC_DISPLAY_VA,  0x80001880     # ARC_DISPLAY_STATUS (16 bytes)
.equ ARC_FD_TABLE,    0x80001900     # 8 x 24-byte FD slots
.equ ARC_ISO_STATE,   0x80001A00     # +0: root_lba, +4: root_len, +8: mounted
.equ ARC_RAW_CD_OFF,  0x80001A20     # +0: current byte offset on raw CD fd 2
.equ CD_RAW_SIZE,     0x26340000     # 312960 * 2048 bytes (NT 4.0 ISO)
.equ ARC_LINEBUF,     0x80002000
.equ ARC_PATHBUF,     0x80002100
.equ ARC_ARGV_BASE,   0x80002200
.equ ARC_ENVP_BASE,   0x80002300
.equ ARC_RELTIME_VA,  0x80002400
.equ WS_HFS_REQ,      0xA0002500     # 64-byte HOSTFS_REQ (PA 0x00002500)
.equ WS_HFS_NAME,     0xA0002580     # 256-byte READDIR/magic buffer (PA 0x00002580)
.equ WS_HFS_PATH,     0xA0002680     # 256-byte relative path buffer (PA 0x00002680)
.equ WS_HFS_RAW,      0x80100000     # Flat raw binary load address (PA 0x00100000)
.equ ARC_STACK_TOP,   0x8000FFF0
.equ ARC_STAGE_BUF,   0xA3F00000     # Uncached DMA scratch buffer (top 1 MB of 64 MB RAM)
.equ ARC_LDR_BUF,     0x83E00000     # Staging buffer for raw COFF SETUPLDR (1 MB)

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

    # Banner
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
# ISO-9660 reader helpers (uses CD_SCSI_ID, 2048B sectors = 4 x 512B blocks)
# ----------------------------------------------------------------------------
iso_mount:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    # Read PVD at ISO sector 16 => lba512 = 64, count = 4
    li      $a0, CD_SCSI_ID
    li      $a1, 64
    li      $a2, 4
    li      $a3, ARC_STAGE_BUF
    jal     scsi_read_blocks
    nop
    bnez    $v0, im_fail
    nop
    # Verify "CD001" at +1..+5
    li      $t0, ARC_STAGE_BUF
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
    li      $a3, ARC_STAGE_BUF
    jal     scsi_read_blocks
    nop
    bnez    $v0, ifd_notfound
    nop
    li      $s3, ARC_STAGE_BUF      # ptr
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

    # Read entire SETUPLDR into ARC_LDR_BUF (sectors512 = (len + 511) >> 9)
    li      $a0, CD_SCSI_ID
    sll     $a1, $s0, 2
    addiu   $a2, $s1, 511
    srl     $a2, $a2, 9
    li      $a3, ARC_LDR_BUF
    jal     scsi_read_blocks
    nop
    bnez    $v0, bnt_ioerr
    nop

    # Parse COFF header at ARC_LDR_BUF
    li      $s2, ARC_LDR_BUF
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
# Populate ARC 1.2 SPB, FirmwareVector, MemoryDescriptors, SystemId, CompTree
# ----------------------------------------------------------------------------
arc_init_spb:
    # Clear 0x1000 bytes at ARC_SPB_BASE (0x80001000..0x80001FFF)
    li      $t0, ARC_SPB_BASE
    li      $t1, 1024
ais_clr:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, ais_clr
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
    li      $t1, 0x20202020         # "    "
    sw      $t1, 0x04($t0)
    li      $t1, 0x4E47414D         # "MAGN"
    sw      $t1, 0x08($t0)
    li      $t1, 0x20204D55         # "UM  "
    sw      $t1, 0x0C($t0)

    # Populate MemoryDescriptors (64 MB RAM = 16384 x 4KB pages)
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
    # Entry 4: Free (0x00700000..0x03E00000, 14080 pages, type=2)
    li      $t1, 2                  # MemoryFree
    sw      $t1, 48($t0)
    li      $t1, 0x700
    sw      $t1, 52($t0)
    li      $t1, 14080
    sw      $t1, 56($t0)
    # Entry 5: FirmwareTemporary (0x03E00000..0x04000000, 512 pages, type=5)
    # Covers ARC_LDR_BUF (0x83E00000) and ARC_STAGE_BUF (0xA3F00000)
    li      $t1, 5                  # MemoryFirmwareTemporary
    sw      $t1, 60($t0)
    li      $t1, 0x3E00
    sw      $t1, 64($t0)
    li      $t1, 512
    sw      $t1, 68($t0)

    # Minimal ConfigurationTree: SystemClass root -> CentralProcessor child
    # CONFIGURATION_COMPONENT offsets [ARC] §4.3.2:
    #   +0x00 Class, +0x04 Type, +0x08 Flags, +0x0C Version/Rev,
    #   +0x10 Key, +0x14 AffinityMask, +0x18 ConfigurationDataLength,
    #   +0x1C IdentifierLength, +0x20 Identifier
    # Node 0 at ARC_COMP_BASE (SystemClass=0, Type=ArcSystem=0)
    li      $t0, ARC_COMP_BASE
    sw      $zero, 0x00($t0)        # Class = SystemClass (0)
    sw      $zero, 0x04($t0)        # Type = ArcSystem (0)
    sw      $zero, 0x18($t0)        # ConfigurationDataLength = 0
    li      $t1, 15
    sw      $t1, 0x1C($t0)          # IdentifierLength (incl. NUL)
    la      $t1, str_sys_ident
    sw      $t1, 0x20($t0)          # Identifier
    # Node 1 at ARC_COMP_BASE + 0x40 (ProcessorClass=1, CentralProcessor=1)
    addiu   $t0, $t0, 0x40
    li      $t1, 1
    sw      $t1, 0x00($t0)          # Class = ProcessorClass (1)
    sw      $t1, 0x04($t0)          # Type = CentralProcessor (1)
    sw      $zero, 0x18($t0)        # ConfigurationDataLength = 0
    li      $t1, 10
    sw      $t1, 0x1C($t0)          # IdentifierLength (incl. NUL)
    la      $t1, str_cpu_ident
    sw      $t1, 0x20($t0)          # Identifier
    # Node 2 at ARC_COMP_BASE + 0x80 (CacheClass=2, PrimaryIcache=3) [ARC] §4.3.2
    # Key: [15:0]=size_exp (2 => 1<<(2+12)=16KB), [23:16]=line_exp (5 => 32B), [31:24]=fill (1)
    addiu   $t0, $t0, 0x40
    li      $t1, 2
    sw      $t1, 0x00($t0)          # Class = CacheClass (2)
    li      $t1, 3
    sw      $t1, 0x04($t0)          # Type = PrimaryIcache (3)
    li      $t1, 0x01050002
    sw      $t1, 0x10($t0)          # Key (16KB, 32B line, fill=1)
    sw      $zero, 0x18($t0)        # ConfigurationDataLength = 0
    sw      $zero, 0x1C($t0)        # IdentifierLength = 0
    # Node 3 at ARC_COMP_BASE + 0xC0 (CacheClass=2, PrimaryDcache=4) [ARC] §4.3.2
    addiu   $t0, $t0, 0x40
    li      $t1, 2
    sw      $t1, 0x00($t0)          # Class = CacheClass (2)
    li      $t1, 4
    sw      $t1, 0x04($t0)          # Type = PrimaryDcache (4)
    li      $t1, 0x01050002
    sw      $t1, 0x10($t0)          # Key (16KB, 32B line, fill=1)
    sw      $zero, 0x18($t0)        # ConfigurationDataLength = 0
    sw      $zero, 0x1C($t0)        # IdentifierLength = 0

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
    li      $t0, ARC_COMP_BASE
    addiu   $t1, $t0, 0x80          # PrimaryIcache -> PrimaryDcache
    beq     $a0, $t1, fgp_dcache
    nop
    li      $v0, 0
    jr      $ra
    nop
fgp_dcache:
    li      $v0, ARC_COMP_BASE
    addiu   $v0, $v0, 0xC0
    jr      $ra
    nop

fv_get_child:
    beqz    $a0, fgc_root
    nop
    li      $t0, ARC_COMP_BASE
    beq     $a0, $t0, fgc_cpu
    nop
    addiu   $t1, $t0, 0x40          # CentralProcessor -> PrimaryIcache
    beq     $a0, $t1, fgc_icache
    nop
    li      $v0, 0
    jr      $ra
    nop
fgc_root:
    li      $v0, ARC_COMP_BASE
    jr      $ra
    nop
fgc_cpu:
    li      $v0, ARC_COMP_BASE
    addiu   $v0, $v0, 0x40
    jr      $ra
    nop
fgc_icache:
    li      $v0, ARC_COMP_BASE
    addiu   $v0, $v0, 0x80
    jr      $ra
    nop

fv_get_parent:
    li      $t0, ARC_COMP_BASE
    addiu   $t1, $t0, 0x40
    beq     $a0, $t1, fgp_root
    nop
    addiu   $t1, $t0, 0x80
    beq     $a0, $t1, fgp_cpu
    nop
    addiu   $t1, $t0, 0xC0
    beq     $a0, $t1, fgp_cpu
    nop
    li      $v0, 0
    jr      $ra
    nop
fgp_root:
    li      $v0, ARC_COMP_BASE
    jr      $ra
    nop
fgp_cpu:
    li      $v0, ARC_COMP_BASE
    addiu   $v0, $v0, 0x40
    jr      $ra
    nop

fv_get_cfgdata:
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

fv_get_env:
    li      $v0, 0
    jr      $ra
    nop

fv_set_env:
    li      $v0, ESUCCESS
    jr      $ra
    nop

# Open(Path, OpenMode, *FileId) -> ARC_STATUS
fv_open:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0                # Path
    move    $s1, $a2                # *FileId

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
    sw      $v0, 4($t6)             # lba2k
    sw      $v1, 8($t6)             # file_len
    sw      $zero, 12($t6)          # offset = 0
    sw      $t4, 0($s1)             # *FileId
    li      $v0, ESUCCESS
    b       fo_ret
    nop
fo_noent:
    li      $v0, ENOENT
    b       fo_ret
    nop
fo_nodev:
    # Raw CD-ROM device (no backslash path) => allocate FD 2..7 (slot = fd - 2)
    # Using independent per-FD offsets prevents a second Open() from resetting
    # the read pointer of an already-open raw device handle.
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
    li      $t7, 2                  # active = 2 (raw CD-ROM)
    sw      $t7, 0($t6)
    sw      $zero, 4($t6)           # unused
    li      $t7, CD_RAW_SIZE
    sw      $t7, 8($t6)             # raw size
    sw      $zero, 12($t6)          # offset = 0
    sw      $t4, 0($s1)             # *FileId
    li      $v0, ESUCCESS
    b       fo_ret
    nop
fo_ioerr:
    li      $v0, EIO
fo_ret:
    lw      $s2, 12($sp)
    lw      $s1, 8($sp)
    lw      $s0, 4($sp)
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 32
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
    lw      $t9, 4($s3)             # file lba2k (0 for raw CD-ROM)
    sll     $t9, $t9, 2             # file lba512
    addu    $a1, $t9, $t8
    li      $a0, CD_SCSI_ID
    li      $a2, 1                  # 1 sector (512B)
    li      $a3, ARC_STAGE_BUF
    jal     scsi_read_blocks
    nop
    bnez    $v0, fr_ioerr
    nop
    li      $t0, ARC_STAGE_BUF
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
    jal     cmd_boot_nt
    nop
    b       aec_done
    nop

aec_ls_host:
    addiu   $a0, $s0, 8
    jal     cmd_ls_host_fn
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
    li      $s3, WS_HFS_RAW         # Direct raw load VA (0x80100000)
    li      $s6, 0                  # kind=0 (raw)
    b       mbh_rd_init
    nop
mbh_kind_elf:
    li      $s3, ARC_LDR_BUF
    li      $s6, 1                  # kind=1 (ELF32)
    b       mbh_rd_init
    nop
mbh_kind_coff:
    li      $s3, ARC_LDR_BUF
    li      $s6, 2                  # kind=2 (COFF 0x0166)
    b       mbh_rd_init
    nop
mbh_kind_pe:
    li      $s3, ARC_LDR_BUF
    li      $s6, 3                  # kind=3 (PE MZ)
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
    .asciiz "\r\nsimh-ng Clean-Room Magnum R4000 ARC 1.2 Firmware v0.2 (Little-Endian)\r\n"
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
    .asciiz "Commands: help, info, spb, boot [host:<file>], ls host:[path], halt, reset\r\n"
str_info:
    .asciiz "MIPS Magnum R4000 (R4030/Jazz, LE) | COM1: 0xE0006000 | SCSI: 0xE0002000\r\n"
str_spb_sig:
    .asciiz "SPB Sig=0x"
str_spb_fv:
    .asciiz " FirmwareVector=0x"
str_booting:
    .asciiz "Booting \\MIPS\\SETUPLDR from CD-ROM (rz4)...\r\n"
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
str_arg0:
    .asciiz "scsi(0)cdrom(0)fdisk(0)\\MIPS\\SETUPLDR"
str_arg1:
    .asciiz "OSLOADOPTIONS="
str_env0:
    .asciiz "CONSOLEIN=multi(0)serial(0)"
str_env1:
    .asciiz "CONSOLEOUT=multi(0)serial(0)"
str_env2:
    .asciiz "SYSTEMPARTITION=scsi(0)cdrom(0)fdisk(0)"

cmd_help:
    .asciiz "help"
cmd_info:
    .asciiz "info"
cmd_spb:
    .asciiz "spb"
cmd_boot:
    .asciiz "boot"
cmd_ls_host:
    .asciiz "ls host:"
cmd_boot_host:
    .asciiz "boot host:"
str_hfs_unatt:
    .asciiz "?HOSTFS not attached\r\n"
str_hfs_err:
    .asciiz "?HOSTFS error\r\n"
str_hfs_sp2:
    .asciiz "  "
str_hfs_dir:
    .asciiz "/\r\n"
cmd_halt:
    .asciiz "halt"
cmd_reset:
    .asciiz "reset"
