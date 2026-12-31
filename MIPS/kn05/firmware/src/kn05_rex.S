# kn05_rex.S: Clean-room DECsystem 5900/260 (KN05) REX PROM Firmware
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
#   [TCFW]     TURBOchannel Firmware Specification (EK-TCDEV-DK-004):
#              - Ch. 3-4: REX console commands, DEC pmax bootblock (0x0002757a),
#                argc/argv/DEC_REX_MAGIC (0x30464354)/callvec handoff
#              - Ch. 5: System Module Callback Routines (0x00..0xAC)
#   [R4400UM]  MIPS R4000 Microprocessor User's Manual (Ch. 4-5: BEV=1 vectors, TLB)
#   [KN05SYS]  DECsystem 5900 / KN03 / KN05 Manuals (IOASIC, SCC1, ASC)
#   [Z8530]    Zilog Z8530 SCC Technical Manual
#   [NCR53C94] NCR 53C94 Advanced SCSI Controller Data Manual
#   [NETBSD]   NetBSD 10.x/11.x pmax (dec_prom.h) - cross-referenced for REX
#              callback vector offsets and DEC_REX_MAGIC (no code copied)

.equ SLOT3_BASE,      0xBF800000
.equ SCC_CON_CTL,     0xBF980000
.equ SCC_CON_DATA,    0xBF980004
.equ IOASIC_SCSI_PTR, SLOT3_BASE + 0x040000
.equ IOASIC_CSR,      SLOT3_BASE + 0x040100
.equ IOASIC_IMSK,     SLOT3_BASE + 0x040120
.equ ASC_BASE,        SLOT3_BASE + 0x300000
.equ TC_SLOT_BASE,    0xBE000000
.equ TC_SLOT_SHIFT,   23
.equ TC_SLOT_SIZE_MB, 8
.equ SYSID_VAL,       0x82040201
.equ MAX_RAM,         0x1E000000
.equ KN05_HALT_REG,   0xBFF800FC
.equ KN05_HALT_VAL,   0x48414C54
.equ CON_MODE_DZ,     0
.equ DZ_BASE,         0xBFE00000
.equ DZ_TCR_VAL,      0x0008
.equ DMA_MODE_PMAZ,   0
.equ PMAZ_DMAR,       0xBF440000
.equ PMAZ_SRAM,       0xBF480000
.equ KN02_CSR_ADDR,   0xBFF00000
.equ DMA_MODE_SII,    0
.equ SII_BASE,        0xBA000000
.equ SII_SRAM,        0xBB000000
.equ SII_GAP4,        0
.equ CON_MODE_SSC,    0
.equ SSC_BASE,        0xB0140000
.equ DMA_MODE_UQ,     0
.equ UQ_BASE,         0xB0001468
.equ UQ_SA_OFF,       2
.equ HAS_CCA,         0
.equ UQ_RPKT_HDR,     0xA0003000
.equ UQ_CPKT_HDR,     0xA0003080
.equ UQ_RING,         0xA0003100

.equ DEC_REX_MAGIC,  0x30464354

# Low-RAM REX workspace (below 0x80030000 kernel & 0x80600000 bootblock)
.equ REX_WS,         0xA0001000
.equ WS_RAM_BYTES,   0xA0001000
.equ WS_BOOT_TGT,    0xA0001004
.equ WS_ENVP,        0xA0001010   # NULL-terminated legacy PMAX envp[]
.equ WS_PMAX_LBA,    0xA0001014   # byte offset for legacy PMAX lseek/read
.equ WS_BITMAP,      0xA0010000   # Legacy PMAX memory bitmap (up to 64 KB below 0x80030000)
.equ WS_LINEBUF,     0xA0001100
.equ WS_ARGV,        0xA0001200
.equ WS_ARG_STRS,    0xA0001240
.equ WS_ENV,         0xA0001400   # 16 entries * 64 bytes (32 key + 32 val)
.equ WS_LASTBOOT,    0xA0001800   # 128-byte last boot command line for rex('b')
.equ WS_BOUNCE,      0xA0004000   # 4 KB aligned DMA bounce buffer
.equ WS_BOOTBLK,     0x80005000   # 512B sector 0 buffer
# Clean-Room Firmware HOSTFS MMIO & workspace (PA 0x1FBF0000) [SIMH-HOSTFS]
.equ HOSTFS_BASE,    0xBFBF0000
.equ HOSTFS_MAGIC,   0x48463031
.equ WS_HFS_REQ,     0xA0005400   # 64-byte HOSTFS_REQ (PA 0x00005400)
.equ WS_HFS_NAME,    0xA0005480   # 256-byte READDIR/magic buffer (PA 0x00005480)
.equ WS_HFS_PATH,    0xA0005580   # 256-byte relative path buffer (PA 0x00005580)
.equ WS_HFS_RAW,     0x80100000   # Flat raw binary load address (PA 0x00100000)
.equ WS_HFS_STAGE,   0x80400000   # ELF32 staging buffer (PA 0x00400000)

.org 0xBFC00000
_reset:
    j       reset_entry
    nop

# Legacy DECstation 3100/5100 (PMAX/KN01/KN230) PROM jump table
# [NETBSD] dec_prom.h: DEC_PROM_FUNC_ADDR(n) = 0xBFC00000 + n * 8
.org 0xBFC00008
    j       rex_stub_neg1       # 1: EXEC
    nop
.org 0xBFC00010
    j       pmax_restart        # 2: RESTART
    nop
.org 0xBFC00018
    j       pmax_restart        # 3: REINIT
    nop
.org 0xBFC00020
    j       pmax_reboot         # 4: REBOOT
    nop
.org 0xBFC00028
    j       pmax_restart        # 5: AUTOBOOT
    nop
.org 0xBFC00030
    j       pmax_open           # 6: OPEN(name, flags)
    nop
.org 0xBFC00038
    j       pmax_read           # 7: READ(fd, buf, count)
    nop
.org 0xBFC00040
    j       rex_stub_neg1       # 8: WRITE
    nop
.org 0xBFC00048
    j       rex_stub_neg1       # 9: IOCTL
    nop
.org 0xBFC00050
    j       rex_stub_zero       # 10: CLOSE
    nop
.org 0xBFC00058
    j       pmax_lseek          # 11: LSEEK(fd, off, whence)
    nop
.org 0xBFC00060
    j       rex_getchar         # 12: GETCHAR
    nop
.org 0xBFC00068
    j       rex_putchar         # 13: PUTCHAR
    nop
.org 0xBFC00070
    j       rex_putchar         # 14: SHOWCHAR
    nop
.org 0xBFC00078
    j       rex_gets            # 15: GETS
    nop
.org 0xBFC00080
    j       rex_puts            # 16: PUTS
    nop
.org 0xBFC00088
    j       rex_printf          # 17: PRINTF
    nop
.org 0xBFC000E0
    j       rex_stub_zero       # 28: FLUSHCACHE
    nop
.org 0xBFC000E8
    j       rex_stub_zero       # 29: CLEARCACHE
    nop

.org 0xBFC00100
_vec_r3k_utlb:
    j       exc_handler
    nop

.org 0xBFC00108
    j       rex_getenv          # 33: GETENV2(name)
    nop
.org 0xBFC00110
    j       rex_setenv          # 34: SETENV2(name, val)
    nop

.org 0xBFC00180
_vec_r3k_gen:
    j       exc_handler
    nop

.org 0xBFC00200
_vec_tlb:
    j       exc_handler
    nop

.org 0xBFC00280
_vec_xtlb:
    j       exc_handler
    nop

.org 0xBFC00300
_vec_cache:
    j       exc_handler
    nop

.org 0xBFC00380
_vec_gen:
    j       exc_handler
    nop

.org 0xBFC00400
reset_entry:
    # Enable BEV, CU0, CU1; clear ERL/EXL
    li      $t0, 0x30400000
    mtc0    $t0, $status

    # Invalidate TLB: 64 entries for R2000/R3000 (PRId imp < 4), 48 for R4000/R4400
    mfc0    $t0, $prid
    srl     $t0, $t0, 8
    andi    $t0, $t0, 0xFF
    sltiu   $t1, $t0, 4
    beqz    $t1, tlb_init_r4k
    nop

    li      $t0, 0
    li      $t1, 64
    li      $t2, 0x80000000
    mtc0    $zero, $entrylo0
tlb_init_r3k_loop:
    sll     $t3, $t0, 8
    mtc0    $t3, $index
    mtc0    $t2, $entryhi
    tlbwi
    addiu   $t0, $t0, 1
    addiu   $t2, $t2, 0x1000
    bne     $t0, $t1, tlb_init_r3k_loop
    nop
    b       tlb_init_done
    nop

tlb_init_r4k:
    mtc0    $zero, $wired
    li      $t0, 0
    li      $t1, 48
    li      $t2, 0x80000000
    mtc0    $zero, $pagemask
    mtc0    $zero, $entrylo0
    mtc0    $zero, $entrylo1
tlb_init_loop:
    mtc0    $t0, $index
    mtc0    $t2, $entryhi
    tlbwi
    addiu   $t0, $t0, 1
    addiu   $t2, $t2, 0x2000
    bne     $t0, $t1, tlb_init_loop
    nop
tlb_init_done:

    # Mask interrupts (IOASIC or KN02 CSR; skip for SII and UQ)
    li      $t1, DMA_MODE_SII
    bnez    $t1, init_stack
    nop
    li      $t1, DMA_MODE_UQ
    bnez    $t1, init_stack
    nop
    li      $t1, DMA_MODE_PMAZ
    bnez    $t1, init_kn02_csr
    nop
    li      $t0, IOASIC_IMSK
    sw      $zero, 0($t0)
    b       init_stack
    nop
init_kn02_csr:
    li      $t0, KN02_CSR_ADDR
    sw      $zero, 0($t0)
init_stack:

    # Set up stack
    li      $sp, 0x8000FFF0

    # Detect RAM size in 4 MB steps up to MAX_RAM
    # Use a simple probe: read word at 0xA0000000 + off; exc_handler catches DBE
    li      $s0, 0x00400000     # 4 MB
    li      $s1, MAX_RAM        # max RAM
    li      $s2, 0              # detected bytes
    la      $s3, probe_done     # if DBE occurs, exc_handler jumps here when $k1 == 1
    li      $k1, 1
probe_loop:
    li      $t0, 0xA0000000
    addu    $t0, $t0, $s0
    addiu   $t0, $t0, -4
    lw      $zero, 0($t0)
    move    $s2, $s0
    li      $t1, 0x00400000
    addu    $s0, $s0, $t1
    ble     $s0, $s1, probe_loop
    nop
probe_done:
    li      $k1, 0
    li      $t0, WS_RAM_BYTES
    sw      $s2, 0($t0)

    # Clear env table and last-boot buffer, then set defaults
    li      $t0, WS_LASTBOOT
    sb      $zero, 0($t0)
    li      $a0, WS_ENV
    li      $a1, 0
    li      $a2, 1024
    jal     rex_memset
    nop

    la      $a0, env_boot_k
    la      $a1, env_boot_v
    jal     rex_setenv
    nop
    la      $a0, env_cons_k
    la      $a1, env_cons_v
    jal     rex_setenv
    nop
    la      $a0, env_oscons_k
    la      $a1, env_oscons_v
    jal     rex_setenv
    nop

    # ULTRIX V4.5 KN230 calls atoi(getenv("baud0")) without checking for NULL
    li      $t0, CON_MODE_DZ
    beqz    $t0, skip_baud_env
    nop
    la      $a0, env_baud0_k
    la      $a1, env_baud_v
    jal     rex_setenv
    nop
    la      $a0, env_baud1_k
    la      $a1, env_baud_v
    jal     rex_setenv
    nop
skip_baud_env:

    # Legacy PMAX (KN01/KN230) PROM env defaults for ULTRIX V4.5
    li      $t0, DMA_MODE_SII
    beqz    $t0, skip_pmax_env
    nop
    la      $a0, env_boot_k
    la      $a1, env_boot_pmax_v
    jal     rex_setenv
    nop
    li      $a0, WS_ARG_STRS
    li      $a1, SYSID_VAL
    jal     fmt_hex0x_str
    nop
    la      $a0, env_systype_k
    li      $a1, WS_ARG_STRS
    jal     rex_setenv
    nop
    # Build contiguous memory bitmap (1 byte per 4 KB page) at WS_BITMAP
    # ULTRIX V4.5 KN230 checks one entry per 4 KB page: filling only
    # ram_bytes>>15 bytes yielded real mem = ram_bytes/8 (8 MB on 64 MB).
    li      $a0, WS_BITMAP
    li      $a1, 0xFF
    li      $t0, WS_RAM_BYTES
    lw      $a2, 0($t0)
    srl     $a2, $a2, 12        # ram_bytes / 4096 entries
    jal     rex_memset
    nop
    li      $a0, WS_ARG_STRS
    li      $a1, WS_BITMAP
    jal     fmt_hex0x_str
    nop
    la      $a0, env_bitmap_k
    li      $a1, WS_ARG_STRS
    jal     rex_setenv
    nop
    li      $a0, WS_ARG_STRS
    li      $t0, WS_RAM_BYTES
    lw      $a1, 0($t0)
    srl     $a1, $a1, 12        # number of 4 KB pages
    jal     fmt_dec_str
    nop
    la      $a0, env_bitmaplen_k
    li      $a1, WS_ARG_STRS
    jal     rex_setenv
    nop
skip_pmax_env:

    li      $t0, HAS_CCA
    beqz    $t0, skip_cca_env
    nop
    la      $a0, env_cca_k
    la      $a1, env_cca_v
    jal     rex_setenv
    nop
skip_cca_env:

    # Stream dynamic clean-room boot banner via BN01 MMIO (PA 0x1FBF0010) [FB-021]
    li      $s0, 0xBFBF0010
    lw      $t0, 0($s0)
    li      $t1, 0x424E3031     # "BN01"
    bne     $t0, $t1, banner_fallback
    nop
    sw      $zero, 4($s0)       # Snapshot live hardware topology & rewind cursor
banner_bn_loop:
    lw      $a0, 8($s0)         # Read next byte from snapshot (0 at EOF)
    beqz    $a0, banner_bn_done
    nop
    jal     rex_putchar
    nop
    b       banner_bn_loop
    nop
banner_bn_done:
    # Print live firmware environment summary from WS_ENV
    la      $a0, str_env_hdr
    jal     rex_puts
    nop
    la      $a0, env_boot_k
    jal     rex_getenv
    nop
    beqz    $v0, banner_env_cons
    nop
    la      $a0, str_env_boot
    move    $a1, $v0
    jal     rex_printf
    nop
banner_env_cons:
    la      $a0, env_cons_k
    jal     rex_getenv
    nop
    beqz    $v0, banner_env_done
    nop
    la      $a0, str_env_cons
    move    $a1, $v0
    jal     rex_printf
    nop
banner_env_done:
    la      $a0, str_env_ftr
    jal     rex_puts
    nop
    b       prompt_loop
    nop

banner_fallback:
    # Print static fallback banner if BN01 MMIO is absent
    la      $a0, str_banner
    li      $t0, HAS_CCA
    beqz    $t0, banner_print
    nop
    la      $a0, str_banner_kn5800
banner_print:
    li      $t0, WS_RAM_BYTES
    lw      $a1, 0($t0)
    srl     $a1, $a1, 20
    jal     rex_printf
    nop

prompt_loop:
    la      $a0, str_prompt
    jal     rex_puts
    nop
    li      $a0, WS_LINEBUF
    jal     rex_gets
    nop
    li      $a0, WS_LINEBUF
    jal     rex_execute_cmd
    nop
    b       prompt_loop
    nop

exc_handler:
    beqz    $k1, exc_normal
    nop
    # RAM probe DBE: advance to probe_done
    mfc0    $t0, $status
    li      $t1, ~2
    and     $t0, $t0, $t1
    mtc0    $t0, $status
    jr      $s3
    nop
exc_normal:
    la      $a0, str_exc
    mfc0    $a1, $cause
    mfc0    $a2, $epc
    mfc0    $a3, $badvaddr
    jal     rex_printf
    nop
    li      $t0, 0x30400000
    mtc0    $t0, $status
    li      $sp, 0x8000FFF0
    b       prompt_loop
    nop

# ============================================================================
# REX Callback Vector Table (45 entries, 0x00..0xB0)
# [KN02-AA] / [DEC-TCFW]: 0x94 is reserved, so console_init=0x98, halt=0x9C,
# showfault=0xA0, gettcinfo=0xA4, execute_cmd=0xA8, rex=0xAC, bootinit_i=0xB0.
# ============================================================================
.align 4
rex_callvec:
    .word rex_memcpy        # 0x00
    .word rex_memset        # 0x04
    .word rex_strcat        # 0x08
    .word rex_strcmp        # 0x0C
    .word rex_strcpy        # 0x10
    .word rex_strlen        # 0x14
    .word rex_strncat       # 0x18
    .word rex_strncpy       # 0x1C
    .word rex_strncmp       # 0x20
    .word rex_getchar       # 0x24
    .word rex_gets          # 0x28
    .word rex_puts          # 0x2C
    .word rex_printf        # 0x30
    .word rex_sprintf       # 0x34
    .word rex_io_poll       # 0x38
    .word rex_strtol        # 0x3C
    .word rex_stub_zero     # 0x40 signal
    .word rex_stub_zero     # 0x44 raise
    .word rex_stub_zero     # 0x48 time
    .word rex_stub_zero     # 0x4C setjmp
    .word rex_stub_zero     # 0x50 longjmp
    .word rex_bootinit      # 0x54 bootinit
    .word rex_bootread      # 0x58 bootread
    .word rex_bootwrite     # 0x5C bootwrite
    .word rex_setenv        # 0x60
    .word rex_getenv        # 0x64
    .word rex_unsetenv      # 0x68
    .word rex_slot_address  # 0x6C
    .word rex_wbflush       # 0x70
    .word rex_msdelay       # 0x74
    .word rex_stub_zero     # 0x78 leds
    .word rex_stub_zero     # 0x7C clear_cache
    .word rex_getsysid      # 0x80
    .word rex_getbitmap     # 0x84
    .word rex_stub_zero     # 0x88 disableintr
    .word rex_stub_zero     # 0x8C enableintr
    .word rex_stub_zero     # 0x90 testintr
    .word rex_stub_zero     # 0x94 reserved
    .word rex_stub_zero     # 0x98 console_init
    .word rex_halt          # 0x9C halt
    .word rex_stub_zero     # 0xA0 showfault
    .word rex_gettcinfo     # 0xA4 gettcinfo
    .word rex_execute_cmd   # 0xA8 execute_cmd
    .word rex_rex           # 0xAC rex
    .word rex_stub_neg1     # 0xB0 bootinit_i

# ============================================================================
# Console I/O (SCC1 Ch B)
# ============================================================================
rex_putchar:
    li      $t0, CON_MODE_SSC
    bnez    $t0, ssc_putchar
    nop
    li      $t0, CON_MODE_DZ
    bnez    $t0, dz_putchar
    nop
    li      $t0, SCC_CON_CTL
pc_wait:
    lw      $t1, 0($t0)
    srl     $t1, $t1, 8
    andi    $t1, $t1, 0x04      # TxEmpty
    beqz    $t1, pc_wait
    nop
    li      $t0, SCC_CON_DATA
    sll     $t1, $a0, 8
    sw      $t1, 0($t0)
    jr      $ra
    nop

dz_putchar:
    li      $t0, DZ_BASE
    li      $t1, 0x0020         # MSE
    sh      $t1, 0x00($t0)
    li      $t1, DZ_TCR_VAL     # TCR console line
    sh      $t1, 0x10($t0)
dz_pc_wait:
    lhu     $t1, 0x00($t0)
    andi    $t1, $t1, 0x8000    # TRDY
    beqz    $t1, dz_pc_wait
    nop
    andi    $t1, $a0, 0xFF
    sh      $t1, 0x18($t0)      # TDR
    jr      $ra
    nop

ssc_putchar:
    li      $t0, SSC_BASE
ssc_pc_wait:
    lw      $t1, 0x88($t0)      # TXCS
    andi    $t1, $t1, 0x0080    # DONE
    beqz    $t1, ssc_pc_wait
    nop
    andi    $t1, $a0, 0xFF
    sw      $t1, 0x8C($t0)      # TXDB
    jr      $ra
    nop

rex_getchar:
    li      $t0, CON_MODE_SSC
    bnez    $t0, ssc_getchar
    nop
    li      $t0, CON_MODE_DZ
    bnez    $t0, dz_getchar
    nop
    li      $t0, SCC_CON_CTL
gc_wait:
    lw      $t1, 0($t0)
    srl     $t1, $t1, 8
    andi    $t1, $t1, 0x01      # RxAvail
    beqz    $t1, gc_wait
    nop
    li      $t0, SCC_CON_DATA
    lw      $v0, 0($t0)
    srl     $v0, $v0, 8
    andi    $v0, $v0, 0xFF
    jr      $ra
    nop

dz_getchar:
    li      $t0, DZ_BASE
dz_gc_wait:
    lhu     $t1, 0x00($t0)
    andi    $t1, $t1, 0x0080    # RDONE
    beqz    $t1, dz_gc_wait
    nop
    lhu     $v0, 0x08($t0)      # RBUF
    andi    $v0, $v0, 0xFF
    jr      $ra
    nop

ssc_getchar:
    li      $t0, SSC_BASE
ssc_gc_wait:
    lw      $t1, 0x80($t0)      # RXCS
    andi    $t1, $t1, 0x0080    # DONE
    beqz    $t1, ssc_gc_wait
    nop
    lw      $v0, 0x84($t0)      # RXDB
    andi    $v0, $v0, 0xFF
    jr      $ra
    nop

rex_io_poll:
    li      $t0, CON_MODE_SSC
    bnez    $t0, ssc_io_poll
    nop
    li      $t0, CON_MODE_DZ
    bnez    $t0, dz_io_poll
    nop
    li      $t0, SCC_CON_CTL
    lw      $v0, 0($t0)
    srl     $v0, $v0, 8
    andi    $v0, $v0, 0x01
    jr      $ra
    nop

dz_io_poll:
    li      $t0, DZ_BASE
    lhu     $v0, 0x00($t0)
    andi    $v0, $v0, 0x0080
    srl     $v0, $v0, 7
    jr      $ra
    nop

ssc_io_poll:
    li      $t0, SSC_BASE
    lw      $v0, 0x80($t0)
    andi    $v0, $v0, 0x0080
    srl     $v0, $v0, 7
    jr      $ra
    nop

rex_puts:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    move    $s0, $a0
puts_lp:
    lbu     $a0, 0($s0)
    beqz    $a0, puts_done
    nop
    li      $t0, 10             # '\n' -> '\r\n'
    bne     $a0, $t0, puts_ch
    nop
    li      $a0, 13
    jal     rex_putchar
    nop
    li      $a0, 10
puts_ch:
    jal     rex_putchar
    nop
    addiu   $s0, $s0, 1
    b       puts_lp
    nop
puts_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# [TCFW] Ch. 5: char *rex_gets(char *buf) -- 1-arg REX ABI (fixed 128-byte cap)
rex_gets:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0            # buf
    li      $s1, 127            # max chars (127 + NUL)
    li      $s2, 0              # len
gets_lp:
    jal     rex_getchar
    nop
    li      $t0, 13
    beq     $v0, $t0, gets_cr
    li      $t0, 10
    beq     $v0, $t0, gets_cr
    li      $t0, 8
    beq     $v0, $t0, gets_bs
    li      $t0, 127
    beq     $v0, $t0, gets_bs
    nop
    bge     $s2, $s1, gets_lp
    nop
    addu    $t0, $s0, $s2
    sb      $v0, 0($t0)
    addiu   $s2, $s2, 1
    move    $a0, $v0
    jal     rex_putchar
    nop
    b       gets_lp
    nop
gets_bs:
    beqz    $s2, gets_lp
    nop
    addiu   $s2, $s2, -1
    li      $a0, 8
    jal     rex_putchar
    nop
    li      $a0, 32
    jal     rex_putchar
    nop
    li      $a0, 8
    jal     rex_putchar
    nop
    b       gets_lp
    nop
gets_cr:
    addu    $t0, $s0, $s2
    sb      $zero, 0($t0)
    li      $a0, 13
    jal     rex_putchar
    nop
    li      $a0, 10
    jal     rex_putchar
    nop
    move    $v0, $s0
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# Simple printf supporting %s, %d, %u, %x, %%
rex_printf:
    addiu   $sp, $sp, -48
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $a1, 20($sp)
    sw      $a2, 24($sp)
    sw      $a3, 28($sp)
    move    $s0, $a0
    addiu   $s1, $sp, 20        # arg ptr
pf_lp:
    lbu     $a0, 0($s0)
    beqz    $a0, pf_done
    nop
    li      $t0, 37             # '%'
    beq     $a0, $t0, pf_fmt
    nop
    li      $t0, 10
    bne     $a0, $t0, pf_ch
    nop
    li      $a0, 13
    jal     rex_putchar
    nop
    li      $a0, 10
pf_ch:
    jal     rex_putchar
    nop
    addiu   $s0, $s0, 1
    b       pf_lp
    nop
pf_fmt:
    addiu   $s0, $s0, 1
    lbu     $t0, 0($s0)
    beqz    $t0, pf_done
    nop
    li      $t1, 37             # '%%'
    beq     $t0, $t1, pf_ch
    nop
    lw      $s2, 0($s1)
    addiu   $s1, $s1, 4
    addiu   $t1, $sp, 32        # after saved $a1/$a2/$a3 (20..28), switch to O32 stack args
    bne     $s1, $t1, pf_arg_ok
    nop
    addiu   $s1, $sp, 64        # 4th+ format args live at caller_sp + 16 = $sp + 48 + 16
pf_arg_ok:
    li      $t1, 115            # 's'
    beq     $t0, $t1, pf_s
    li      $t1, 120            # 'x'
    beq     $t0, $t1, pf_x
    li      $t1, 100            # 'd'
    beq     $t0, $t1, pf_d
    li      $t1, 117            # 'u'
    beq     $t0, $t1, pf_u
    li      $t1, 99             # 'c'
    beq     $t0, $t1, pf_c
    nop
    addiu   $s0, $s0, 1
    b       pf_lp
    nop
pf_s:
    move    $a0, $s2
    jal     rex_puts
    nop
    addiu   $s0, $s0, 1
    b       pf_lp
    nop
pf_c:
    andi    $a0, $s2, 0xFF
    li      $t0, 10
    bne     $a0, $t0, pf_c_out
    nop
    li      $a0, 13
    jal     rex_putchar
    nop
    li      $a0, 10
pf_c_out:
    jal     rex_putchar
    nop
    addiu   $s0, $s0, 1
    b       pf_lp
    nop
pf_x:
    move    $a0, $s2
    li      $a1, 16
    jal     print_num
    nop
    addiu   $s0, $s0, 1
    b       pf_lp
    nop
pf_d:
    bgez    $s2, pf_u
    nop
    li      $a0, 45             # '-'
    jal     rex_putchar
    nop
    subu    $s2, $zero, $s2
pf_u:
    move    $a0, $s2
    li      $a1, 10
    jal     print_num
    nop
    addiu   $s0, $s0, 1
    b       pf_lp
    nop
pf_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 48
    jr      $ra
    nop

print_num:
    addiu   $sp, $sp, -48
    sw      $ra, 0($sp)
    addiu   $t0, $sp, 47
    sb      $zero, 0($t0)
    move    $t1, $a0
pn_lp:
    divu    $t1, $a1
    mfhi    $t2
    mflo    $t1
    li      $t3, 10
    blt     $t2, $t3, pn_dig
    nop
    addiu   $t2, $t2, 39
pn_dig:
    addiu   $t2, $t2, 48
    addiu   $t0, $t0, -1
    sb      $t2, 0($t0)
    bnez    $t1, pn_lp
    nop
    move    $a0, $t0
    jal     rex_puts
    nop
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 48
    jr      $ra
    nop

rex_sprintf:
    move    $v0, $a0
    jr      $ra
    nop

# ============================================================================
# String / Memory Utilities
# ============================================================================
rex_memcpy:
    move    $v0, $a0
    beqz    $a2, mc_done
    nop
mc_lp:
    lbu     $t0, 0($a1)
    sb      $t0, 0($a0)
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $a2, $a2, -1
    bnez    $a2, mc_lp
    nop
mc_done:
    jr      $ra
    nop

rex_memset:
    move    $v0, $a0
    beqz    $a2, ms_done
    nop
ms_lp:
    sb      $a1, 0($a0)
    addiu   $a0, $a0, 1
    addiu   $a2, $a2, -1
    bnez    $a2, ms_lp
    nop
ms_done:
    jr      $ra
    nop

rex_strlen:
    li      $v0, 0
sl_lp:
    addu    $t0, $a0, $v0
    lbu     $t1, 0($t0)
    beqz    $t1, sl_done
    nop
    addiu   $v0, $v0, 1
    b       sl_lp
    nop
sl_done:
    jr      $ra
    nop

rex_strcmp:
sc_lp:
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, sc_diff
    nop
    beqz    $t0, sc_eq
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    b       sc_lp
    nop
sc_eq:
    li      $v0, 0
    jr      $ra
    nop
sc_diff:
    subu    $v0, $t0, $t1
    jr      $ra
    nop

rex_strncmp:
    beqz    $a2, snc_eq
    nop
snc_lp:
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, sc_diff
    nop
    beqz    $t0, snc_eq
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $a2, $a2, -1
    bnez    $a2, snc_lp
    nop
snc_eq:
    li      $v0, 0
    jr      $ra
    nop

rex_strcpy:
    move    $v0, $a0
scp_lp:
    lbu     $t0, 0($a1)
    sb      $t0, 0($a0)
    beqz    $t0, scp_done
    nop
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    b       scp_lp
    nop
scp_done:
    jr      $ra
    nop

rex_strncpy:
    move    $v0, $a0
    beqz    $a2, sncp_done
    nop
sncp_lp:
    lbu     $t0, 0($a1)
    sb      $t0, 0($a0)
    addiu   $a0, $a0, 1
    addiu   $a2, $a2, -1
    beqz    $t0, sncp_pad
    nop
    addiu   $a1, $a1, 1
    bnez    $a2, sncp_lp
    nop
sncp_done:
    jr      $ra
    nop
sncp_pad:
    beqz    $a2, sncp_done
    nop
    sb      $zero, 0($a0)
    addiu   $a0, $a0, 1
    addiu   $a2, $a2, -1
    b       sncp_pad
    nop

rex_strcat:
    move    $v0, $a0
sct_find:
    lbu     $t0, 0($a0)
    beqz    $t0, scp_lp
    nop
    addiu   $a0, $a0, 1
    b       sct_find
    nop

rex_strncat:
    move    $v0, $a0
snct_find:
    lbu     $t0, 0($a0)
    beqz    $t0, snct_cp
    nop
    addiu   $a0, $a0, 1
    b       snct_find
    nop
snct_cp:
    beqz    $a2, snct_end
    nop
    lbu     $t0, 0($a1)
    beqz    $t0, snct_end
    nop
    sb      $t0, 0($a0)
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $a2, $a2, -1
    b       snct_cp
    nop
snct_end:
    sb      $zero, 0($a0)
    jr      $ra
    nop

rex_strtol:
    li      $v0, 0
    jr      $ra
    nop

# ============================================================================
# Environment & System Info Callbacks
# ============================================================================
rex_setenv:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    move    $s0, $a0
    move    $s1, $a1
    li      $s2, WS_ENV
    li      $t4, 16
    li      $t5, 0              # first free slot
se_lp:
    lbu     $t0, 0($s2)
    bnez    $t0, se_chk
    nop
    bnez    $t5, se_next
    nop
    move    $t5, $s2
    b       se_next
    nop
se_chk:
    move    $a0, $s2
    move    $a1, $s0
    jal     rex_strcmp
    nop
    beqz    $v0, se_found
    nop
se_next:
    addiu   $s2, $s2, 64
    addiu   $t4, $t4, -1
    bnez    $t4, se_lp
    nop
    beqz    $t5, se_done
    nop
    move    $s2, $t5
se_found:
    move    $a0, $s2
    move    $a1, $s0
    li      $a2, 31
    jal     rex_strncpy
    nop
    addiu   $a0, $s2, 32
    move    $a1, $s1
    li      $a2, 31
    jal     rex_strncpy
    nop
se_done:
    li      $v0, 0
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

rex_getenv:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    li      $s1, WS_ENV
    li      $t4, 16
ge_lp:
    lbu     $t0, 0($s1)
    beqz    $t0, ge_next
    nop
    move    $a0, $s1
    move    $a1, $s0
    jal     rex_strcmp
    nop
    beqz    $v0, ge_hit
    nop
ge_next:
    addiu   $s1, $s1, 64
    addiu   $t4, $t4, -1
    bnez    $t4, ge_lp
    nop
    li      $v0, 0
    b       ge_done
    nop
ge_hit:
    addiu   $v0, $s1, 32
ge_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

rex_unsetenv:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    li      $s1, WS_ENV
    li      $t4, 16
ue_lp:
    lbu     $t0, 0($s1)
    beqz    $t0, ue_next
    nop
    move    $a0, $s1
    move    $a1, $s0
    jal     rex_strcmp
    nop
    beqz    $v0, ue_hit
    nop
ue_next:
    addiu   $s1, $s1, 64
    addiu   $t4, $t4, -1
    bnez    $t4, ue_lp
    nop
    b       ue_done
    nop
ue_hit:
    sb      $zero, 0($s1)
ue_done:
    li      $v0, 0
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

rex_slot_address:
    li      $t0, TC_SLOT_BASE
    sll     $t1, $a0, TC_SLOT_SHIFT
    addu    $v0, $t0, $t1
    jr      $ra
    nop

rex_wbflush:
    nop
    jr      $ra
    nop

rex_msdelay:
    beqz    $a0, md_done
    nop
md_lp:
    addiu   $a0, $a0, -1
    bnez    $a0, md_lp
    nop
md_done:
    jr      $ra
    nop

rex_getsysid:
    li      $v0, SYSID_VAL
    jr      $ra
    nop

rex_getbitmap:
    # a0 = memmap ptr: memmap[0] = 4096, memmap[1..] = 0xFFFFFFFF words
    li      $t0, 4096
    sw      $t0, 0($a0)
    li      $t1, WS_RAM_BYTES
    lw      $t1, 0($t1)
    # ULTRIX V4.5 scales VAX-heritage UQ systems (DS_5800/5400/5500) by
    # (pages << 9) >> 12 (1 bit per 512-byte page instead of 4 KB page).
    # Without this, real mem is reported as RAM / 8.
    li      $t2, DMA_MODE_UQ
    bnez    $t2, gb_vax_units
    nop
    srl     $t1, $t1, 17        # num 32-page (128KB) words = ram_bytes / (4096*32)
    b       gb_fill
    nop
gb_vax_units:
    srl     $t1, $t1, 14        # num 32-page (16KB) words = ram_bytes / (512*32)
gb_fill:
    addiu   $t2, $a0, 4
    li      $t3, -1
    sll     $v0, $t1, 2         # return bitmap bytes
gb_lp:
    beqz    $t1, gb_done
    nop
    sw      $t3, 0($t2)
    addiu   $t2, $t2, 4
    addiu   $t1, $t1, -1
    b       gb_lp
    nop
gb_done:
    jr      $ra
    nop

rex_gettcinfo:
    la      $v0, tcinfo_data
    jr      $ra
    nop

rex_halt:
    li      $t0, KN05_HALT_REG
    li      $t1, KN05_HALT_VAL
    sw      $t1, 0($t0)
    nop
    b       rex_halt
    nop

# ============================================================================
# NCR 53C94 + IOASIC DMA Boot Driver
# ============================================================================
# Wait for 53C94 STS_INT (0x80), return INT reg in $v0
asc_wait_int:
    li      $t0, ASC_BASE
awi_lp:
    lw      $t1, 0x10($t0)      # STAT
    andi    $t1, $t1, 0x80
    beqz    $t1, awi_lp
    nop
    lw      $v0, 0x14($t0)      # INT (clears STS_INT)
    jr      $ra
    nop

# rex_bootinit(fname): parse rzN -> WS_BOOT_TGT, reset 53C94, TEST UNIT READY
rex_bootinit:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    li      $t1, WS_BOOT_TGT
    lw      $t0, 0($t1)         # default: preserve current WS_BOOT_TGT
    beqz    $a0, bi_got_tgt
    nop
    bgez    $a0, bi_got_tgt     # guard non-KSEG0 pointer
    nop
bi_scan:
    lbu     $t1, 0($a0)
    beqz    $t1, bi_got_tgt
    nop
    li      $t2, 114            # 'r'
    bne     $t1, $t2, bi_next
    nop
    lbu     $t1, 1($a0)
    li      $t2, 122            # 'z'
    bne     $t1, $t2, bi_next
    nop
    lbu     $t1, 2($a0)
    li      $t2, 40             # '(' for rz(c,u,p)
    bne     $t1, $t2, bi_chk_digit
    nop
    addiu   $t3, $a0, 3
bi_paren_lp:
    lbu     $t1, 0($t3)
    beqz    $t1, bi_got_tgt
    nop
    li      $t2, 44             # ','
    beq     $t1, $t2, bi_paren_comma
    nop
    addiu   $t3, $t3, 1
    b       bi_paren_lp
    nop
bi_paren_comma:
    lbu     $t1, 1($t3)
bi_chk_digit:
    li      $t2, 48             # '0'
    blt     $t1, $t2, bi_got_tgt
    nop
    li      $t2, 54             # '6'
    bgt     $t1, $t2, bi_got_tgt
    nop
    addiu   $t0, $t1, -48
    b       bi_got_tgt
    nop
bi_next:
    addiu   $a0, $a0, 1
    b       bi_scan
    nop
bi_got_tgt:
    li      $t1, WS_BOOT_TGT
    sw      $t0, 0($t1)

    li      $t1, DMA_MODE_SII
    bnez    $t1, sii_bootinit
    nop
    li      $t1, DMA_MODE_UQ
    bnez    $t1, uq_bootinit
    nop

    li      $t2, ASC_BASE
    li      $t3, 2              # Reset chip
    sw      $t3, 0x0C($t2)
    li      $t3, 7              # CFG1: initiator ID 7
    sw      $t3, 0x20($t2)
    sw      $t0, 0x10($t2)      # DST = target
    li      $t3, 1              # Flush FIFO
    sw      $t3, 0x0C($t2)
    # 6-byte TEST UNIT READY in FIFO
    sw      $zero, 0x08($t2)
    sw      $zero, 0x08($t2)
    sw      $zero, 0x08($t2)
    sw      $zero, 0x08($t2)
    sw      $zero, 0x08($t2)
    sw      $zero, 0x08($t2)
    li      $t3, 0x41           # Select without ATN
    sw      $t3, 0x0C($t2)
    jal     asc_wait_int
    nop
    andi    $t0, $v0, 0x20      # INT_DIS?
    bnez    $t0, bi_fail
    nop
    li      $t2, ASC_BASE
    li      $t3, 0x11           # Initiator Cmd Complete
    sw      $t3, 0x0C($t2)
    jal     asc_wait_int
    nop
    li      $t2, ASC_BASE
    lw      $t4, 0x08($t2)      # status byte
    lw      $zero, 0x08($t2)    # msg byte
    li      $t3, 0x12           # Message Accepted
    sw      $t3, 0x0C($t2)
    jal     asc_wait_int
    nop
    li      $v0, 0
    b       bi_done
    nop
bi_fail:
    li      $v0, -1
bi_done:
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

sii_bootinit:
    li      $t2, SII_BASE
    li      $t3, 0x0100         # CHIP_RST
    sh      $t3, 0x50($t2)
    li      $t3, 7              # ID = 7
    sh      $t3, 0x10($t2)
    li      $t3, 4              # DICTRL PRE
    sh      $t3, 0x54($t2)
    sh      $zero, 0x0C($t2)    # CSR = 0
    sh      $t0, 0x14($t2)      # SLCSR = target
    li      $t3, 0x0440         # SELECT
    sh      $t3, 0x50($t2)
    lhu     $t3, 0x48($t2)      # CSTAT
    andi    $t3, $t3, 0x0040    # CON?
    beqz    $t3, bi_fail
    nop
    # Zero 6-byte TEST UNIT READY CDB in SII_SRAM (16 bytes)
    li      $t4, SII_SRAM
    sw      $zero, 0($t4)
    sw      $zero, 4($t4)
    sw      $zero, 8($t4)
    sw      $zero, 12($t4)
    sh      $zero, 0x2C($t2)    # DMADDRL = 0
    sh      $zero, 0x30($t2)    # DMADDRH = 0
    li      $t3, 6
    sh      $t3, 0x28($t2)      # DMLOTC = 6
    li      $t3, 0x8842         # DMA | XFER | CON | CMD(2)
    sh      $t3, 0x50($t2)
    li      $t3, 0x0843         # XFER | CON | STS(3)
    sh      $t3, 0x50($t2)
    li      $t3, 0x0847         # XFER | CON | MSGI(7)
    sh      $t3, 0x50($t2)
    li      $t3, 0x0200         # DISCON
    sh      $t3, 0x50($t2)
    li      $v0, 0
    b       bi_done
    nop

uq_bootinit:
    # UQSSP 4-step initialization + MSCP ONLINE on Q-bus RQ (PA 0x10001468)
    li      $t2, UQ_BASE
    sh      $zero, 0($t2)       # Write IP -> reset controller to Step 1
uq_s1:
    lhu     $t3, UQ_SA_OFF($t2)
    andi    $t4, $t3, 0x0800    # SA_S1
    beqz    $t4, uq_s1
    nop
    li      $t3, 0x8000         # Ring 1x1, no interrupts
    sh      $t3, UQ_SA_OFF($t2)
uq_s2:
    lhu     $t3, UQ_SA_OFF($t2)
    andi    $t4, $t3, 0x1000    # SA_S2
    beqz    $t4, uq_s2
    nop
    li      $t3, 0x3100         # UQ_RING PA low 16
    sh      $t3, UQ_SA_OFF($t2)
uq_s3:
    lhu     $t3, UQ_SA_OFF($t2)
    andi    $t4, $t3, 0x2000    # SA_S3
    beqz    $t4, uq_s3
    nop
    sh      $zero, UQ_SA_OFF($t2)       # UQ_RING PA high 16
uq_s4:
    lhu     $t3, UQ_SA_OFF($t2)
    andi    $t4, $t3, 0x4000    # SA_S4
    beqz    $t4, uq_s4
    nop
    li      $t3, 0x0001         # GO
    sh      $t3, UQ_SA_OFF($t2)

    # Zero UQ_RPKT_HDR..UQ_CPKT_HDR+0x7F
    li      $t4, UQ_RPKT_HDR
    li      $t5, 64
uq_bi_clr:
    sw      $zero, 0($t4)
    addiu   $t4, $t4, 4
    addiu   $t5, $t5, -1
    bnez    $t5, uq_bi_clr
    nop

    # Build MSCP ONLINE command in UQ_CPKT_HDR
    li      $t4, UQ_CPKT_HDR
    li      $t3, 0x0010         # UQ_HLNT = 16
    sh      $t3, 0($t4)
    sh      $t0, 8($t4)         # CMD_UN = unit
    li      $t3, 0x0009         # OP_ONL
    sh      $t3, 12($t4)

    li      $t5, UQ_RING
    li      $t3, 0x80003004     # rpkt | OWN
    sw      $t3, 0($t5)
    li      $t3, 0x80003084     # cpkt | OWN
    sw      $t3, 4($t5)
    lhu     $zero, 0($t2)       # Wake controller (read IP)
uq_bi_wait:
    lw      $t3, 0($t5)
    bltz    $t3, uq_bi_wait
    nop
    li      $v0, 0
    b       bi_done
    nop

# rex_bootread(lbn, buf, nbytes)
rex_bootread:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    sw      $s4, 20($sp)
    move    $s0, $a0            # lbn
    move    $s1, $a1            # dst buf
    move    $s2, $a2            # remaining bytes
    move    $s3, $a2            # total bytes to return

    li      $t1, DMA_MODE_SII
    bnez    $t1, sii_br_loop
    nop
    li      $t1, DMA_MODE_UQ
    bnez    $t1, uq_br_loop
    nop

br_loop:
    blez    $s2, br_ok
    nop
    # Read up to 4096 bytes (8 sectors) per chunk via WS_BOUNCE
    li      $s4, 4096
    blt     $s2, $s4, br_chk_len
    nop
    b       br_have_len
    nop
br_chk_len:
    move    $s4, $s2
br_have_len:
    addiu   $t0, $s4, 511
    srl     $t0, $t0, 9         # nsec = (chunk + 511) >> 9

    li      $t2, ASC_BASE
    li      $t1, WS_BOOT_TGT
    lw      $t1, 0($t1)
    sw      $t1, 0x10($t2)      # DST
    li      $t3, 1              # Flush FIFO
    sw      $t3, 0x0C($t2)

    # CDB: READ(10) = 0x28, 0, lbn[3..0], 0, nsec[1..0], 0
    li      $t3, 0x28
    sw      $t3, 0x08($t2)
    sw      $zero, 0x08($t2)
    srl     $t3, $s0, 24
    sw      $t3, 0x08($t2)
    srl     $t3, $s0, 16
    andi    $t3, $t3, 0xFF
    sw      $t3, 0x08($t2)
    srl     $t3, $s0, 8
    andi    $t3, $t3, 0xFF
    sw      $t3, 0x08($t2)
    andi    $t3, $s0, 0xFF
    sw      $t3, 0x08($t2)
    sw      $zero, 0x08($t2)
    srl     $t3, $t0, 8
    andi    $t3, $t3, 0xFF
    sw      $t3, 0x08($t2)
    andi    $t3, $t0, 0xFF
    sw      $t3, 0x08($t2)
    sw      $zero, 0x08($t2)

    li      $t3, 0x41           # Select without ATN
    sw      $t3, 0x0C($t2)
    jal     asc_wait_int
    nop
    andi    $t1, $v0, 0x20
    bnez    $t1, br_err
    nop

    # Setup SCSI DMA (IOASIC WS_BOUNCE or PMAZ-AA SRAM)
    addiu   $t4, $s4, 511
    srl     $t4, $t4, 9
    sll     $t4, $t4, 9         # dma_bytes = nsec * 512 (recomputed after asc_wait_int)
    li      $t5, DMA_MODE_PMAZ
    bnez    $t5, br_pmaz_setup
    nop
    li      $t5, IOASIC_SCSI_PTR
    li      $t6, 0x00004000
    sll     $t6, $t6, 3
    sw      $t6, 0($t5)
    li      $t5, IOASIC_CSR
    lw      $t6, 0($t5)
    li      $t7, 0x00060000     # DMA_DIR (read) | DMA_EN
    or      $t6, $t6, $t7
    sw      $t6, 0($t5)
    b       br_asc_go
    nop
br_pmaz_setup:
    li      $t5, PMAZ_DMAR
    sw      $zero, 0($t5)
br_asc_go:

    li      $t2, ASC_BASE
    andi    $t3, $t4, 0xFF
    sw      $t3, 0x00($t2)      # TX L
    srl     $t3, $t4, 8
    andi    $t3, $t3, 0xFF
    sw      $t3, 0x04($t2)      # TX H
    li      $t3, 0x90           # Transfer Info + DMA
    sw      $t3, 0x0C($t2)
    jal     asc_wait_int
    nop

    # Disable IOASIC SCSI DMA (no-op for PMAZ)
    li      $t5, DMA_MODE_PMAZ
    bnez    $t5, br_skip_ioasic_dis
    nop
    li      $t5, IOASIC_CSR
    lw      $t6, 0($t5)
    li      $t7, ~0x00020000
    and     $t6, $t6, $t7
    sw      $t6, 0($t5)
br_skip_ioasic_dis:

    # Status + Message
    li      $t2, ASC_BASE
    li      $t3, 0x11
    sw      $t3, 0x0C($t2)
    jal     asc_wait_int
    nop
    li      $t2, ASC_BASE
    lw      $zero, 0x08($t2)
    lw      $zero, 0x08($t2)
    li      $t3, 0x12
    sw      $t3, 0x0C($t2)
    jal     asc_wait_int
    nop

    # Copy chunk from WS_BOUNCE or PMAZ_SRAM to $s1
    move    $a0, $s1
    li      $t5, DMA_MODE_PMAZ
    bnez    $t5, br_copy_pmaz
    nop
    li      $a1, WS_BOUNCE
    b       br_do_copy
    nop
br_copy_pmaz:
    li      $a1, PMAZ_SRAM
br_do_copy:
    move    $a2, $s4
    jal     rex_memcpy
    nop

    addu    $s1, $s1, $s4
    subu    $s2, $s2, $s4
    addiu   $s0, $s0, 8
    b       br_loop
    nop

br_ok:
    move    $v0, $s3
    b       br_done
    nop
br_err:
    li      $v0, -1
br_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    lw      $s4, 20($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# SII SRAM byte write: $a0 = logical offset, $a1 = byte
sii_sram_put:
    li      $t0, SII_GAP4
    bnez    $t0, ssp_g4
    nop
    andi    $t1, $a0, 1
    andi    $t2, $a0, 0xFFFE
    sll     $t2, $t2, 1
    or      $t2, $t2, $t1
    b       ssp_wr
    nop
ssp_g4:
    andi    $t1, $a0, 3
    andi    $t2, $a0, 0xFFFC
    sll     $t2, $t2, 1
    or      $t2, $t2, $t1
ssp_wr:
    li      $t3, SII_SRAM
    addu    $t3, $t3, $t2
    sb      $a1, 0($t3)
    jr      $ra
    nop

# SII SRAM byte read: $a0 = logical offset -> $v0 = byte
sii_sram_get:
    li      $t0, SII_GAP4
    bnez    $t0, ssg_g4
    nop
    andi    $t1, $a0, 1
    andi    $t2, $a0, 0xFFFE
    sll     $t2, $t2, 1
    or      $t2, $t2, $t1
    b       ssg_rd
    nop
ssg_g4:
    andi    $t1, $a0, 3
    andi    $t2, $a0, 0xFFFC
    sll     $t2, $t2, 1
    or      $t2, $t2, $t1
ssg_rd:
    li      $t3, SII_SRAM
    addu    $t3, $t3, $t2
    lbu     $v0, 0($t3)
    jr      $ra
    nop

sii_br_loop:
    blez    $s2, br_ok
    nop
    li      $s4, 4096
    blt     $s2, $s4, sii_chk_len
    nop
    b       sii_have_len
    nop
sii_chk_len:
    move    $s4, $s2
sii_have_len:
    li      $t2, SII_BASE
    li      $t1, WS_BOOT_TGT
    lw      $t1, 0($t1)
    sh      $t1, 0x14($t2)      # SLCSR
    li      $t3, 0x0440         # SELECT
    sh      $t3, 0x50($t2)
    lhu     $t3, 0x48($t2)
    andi    $t3, $t3, 0x0040
    beqz    $t3, br_err
    nop

    # Write 10-byte READ(10) CDB to SII_SRAM
    li      $a0, 0
    li      $a1, 0x28
    jal     sii_sram_put
    nop
    li      $a0, 1
    li      $a1, 0
    jal     sii_sram_put
    nop
    li      $a0, 2
    srl     $a1, $s0, 24
    jal     sii_sram_put
    nop
    li      $a0, 3
    srl     $a1, $s0, 16
    andi    $a1, $a1, 0xFF
    jal     sii_sram_put
    nop
    li      $a0, 4
    srl     $a1, $s0, 8
    andi    $a1, $a1, 0xFF
    jal     sii_sram_put
    nop
    li      $a0, 5
    andi    $a1, $s0, 0xFF
    jal     sii_sram_put
    nop
    li      $a0, 6
    li      $a1, 0
    jal     sii_sram_put
    nop
    addiu   $t4, $s4, 511
    srl     $t4, $t4, 9         # nsec
    li      $a0, 7
    srl     $a1, $t4, 8
    andi    $a1, $a1, 0xFF
    jal     sii_sram_put
    nop
    li      $a0, 8
    andi    $a1, $t4, 0xFF
    jal     sii_sram_put
    nop
    li      $a0, 9
    li      $a1, 0
    jal     sii_sram_put
    nop

    li      $t2, SII_BASE
    sh      $zero, 0x2C($t2)
    sh      $zero, 0x30($t2)
    li      $t3, 10
    sh      $t3, 0x28($t2)
    li      $t3, 0x8842         # DMA | XFER | CON | CMD(2)
    sh      $t3, 0x50($t2)

    addiu   $t4, $s4, 511
    srl     $t4, $t4, 9
    sll     $t4, $t4, 9         # dma_bytes = nsec * 512
    sh      $zero, 0x2C($t2)
    sh      $zero, 0x30($t2)
    sh      $t4, 0x28($t2)
    li      $t3, 0x8841         # DMA | XFER | CON | DATI(1)
    sh      $t3, 0x50($t2)

    li      $t3, 0x0843         # XFER | CON | STS(3)
    sh      $t3, 0x50($t2)
    li      $t3, 0x0847         # XFER | CON | MSGI(7)
    sh      $t3, 0x50($t2)
    li      $t3, 0x0200         # DISCON
    sh      $t3, 0x50($t2)

    # Copy $s4 bytes from SII_SRAM to $s1
    li      $t5, 0
sii_cp_lp:
    beq     $t5, $s4, sii_cp_done
    nop
    move    $a0, $t5
    jal     sii_sram_get
    nop
    addu    $t6, $s1, $t5
    sb      $v0, 0($t6)
    addiu   $t5, $t5, 1
    b       sii_cp_lp
    nop
sii_cp_done:
    addu    $s1, $s1, $s4
    subu    $s2, $s2, $s4
    addiu   $s0, $s0, 8
    b       sii_br_loop
    nop

uq_br_loop:
    blez    $s2, br_ok
    nop
    li      $s4, 4096
    blt     $s2, $s4, uq_chk_len
    nop
    b       uq_have_len
    nop
uq_chk_len:
    move    $s4, $s2
uq_have_len:
    addiu   $t7, $s4, 511
    srl     $t7, $t7, 9         # nsec
    sll     $t6, $t7, 9         # bc = nsec * 512

    # Zero UQ_RPKT_HDR..UQ_CPKT_HDR+0x7F
    li      $t4, UQ_RPKT_HDR
    li      $t5, 64
uq_br_clr:
    sw      $zero, 0($t4)
    addiu   $t4, $t4, 4
    addiu   $t5, $t5, -1
    bnez    $t5, uq_br_clr
    nop

    # Build MSCP READ command
    li      $t4, UQ_CPKT_HDR
    li      $t3, 0x0024         # UQ_HLNT = 36
    sh      $t3, 0($t4)
    li      $t1, WS_BOOT_TGT
    lw      $t1, 0($t1)
    sh      $t1, 8($t4)         # CMD_UN
    li      $t3, 0x0021         # OP_RD
    sh      $t3, 12($t4)
    sw      $t6, 16($t4)        # RW_BC
    li      $t3, 0x00004000     # WS_BOUNCE PA
    sw      $t3, 20($t4)        # RW_BA
    sw      $s0, 32($t4)        # RW_LBN

    li      $t2, UQ_BASE
    li      $t5, UQ_RING
    li      $t3, 0x80003004
    sw      $t3, 0($t5)
    li      $t3, 0x80003084
    sw      $t3, 4($t5)
    lhu     $zero, 0($t2)       # Wake controller (read IP)
uq_br_wait:
    lw      $t3, 0($t5)
    bltz    $t3, uq_br_wait
    nop

    # Copy $s4 bytes from WS_BOUNCE to $s1
    li      $t4, WS_BOUNCE
    li      $t5, 0
uq_cp_lp:
    beq     $t5, $s4, uq_cp_done
    nop
    addu    $t3, $t4, $t5
    lbu     $t1, 0($t3)
    addu    $t3, $s1, $t5
    sb      $t1, 0($t3)
    addiu   $t5, $t5, 1
    b       uq_cp_lp
    nop
uq_cp_done:
    addu    $s1, $s1, $s4
    subu    $s2, $s2, $s4
    addu    $s0, $s0, $t7
    b       uq_br_loop
    nop

rex_bootwrite:
    li      $v0, -1
    jr      $ra
    nop

# Bounded NUL-terminated copy: db_strncpy_z($a0=dst, $a1=src, $a2=cap_bytes)
db_strncpy_z:
    blez    $a2, db_sc_ret
    nop
    addiu   $t0, $a2, -1        # max payload bytes
db_sc_lp:
    beqz    $t0, db_sc_end
    nop
    lbu     $t1, 0($a1)
    beqz    $t1, db_sc_end
    nop
    sb      $t1, 0($a0)
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $t0, $t0, -1
    b       db_sc_lp
    nop
db_sc_end:
    sb      $zero, 0($a0)
db_sc_ret:
    jr      $ra
    nop

# Bounded NUL-terminated append: db_strncat_z($a0=dst, $a1=src, $a2=cap_bytes)
db_strncat_z:
    blez    $a2, db_sa_ret
    nop
    addiu   $t0, $a2, -1
db_sa_seek:
    beqz    $t0, db_sa_end
    nop
    lbu     $t1, 0($a0)
    beqz    $t1, db_sa_lp
    nop
    addiu   $a0, $a0, 1
    addiu   $t0, $t0, -1
    b       db_sa_seek
    nop
db_sa_lp:
    beqz    $t0, db_sa_end
    nop
    lbu     $t1, 0($a1)
    beqz    $t1, db_sa_end
    nop
    sb      $t1, 0($a0)
    addiu   $a0, $a0, 1
    addiu   $a1, $a1, 1
    addiu   $t0, $t0, -1
    b       db_sa_lp
    nop
db_sa_end:
    sb      $zero, 0($a0)
db_sa_ret:
    jr      $ra
    nop

do_boot:
    # Build full command line starting with "boot " in KSEG1 WS_ARG_STRS (bounded to 128 B)
    addiu   $t0, $s0, 4
    lbu     $t1, 0($t0)
    li      $t2, 32
    beq     $t1, $t2, db_have_arg
    nop
    li      $a0, WS_ARG_STRS
    la      $a1, cmd_boot_sp
    li      $a2, 128
    jal     db_strncpy_z
    nop
    la      $a0, env_boot_k
    jal     rex_getenv
    nop
    beqz    $v0, db_save_last
    nop
    move    $a1, $v0
    li      $a0, WS_ARG_STRS
    li      $a2, 128
    jal     db_strncat_z
    nop
    b       db_save_last
    nop
db_have_arg:
    li      $a0, WS_ARG_STRS
    move    $a1, $s0
    li      $a2, 128
    jal     db_strncpy_z
    nop
db_save_last:
    li      $a0, WS_LASTBOOT
    li      $a1, WS_ARG_STRS
    li      $a2, 128
    jal     db_strncpy_z
    nop
db_tok:
    li      $t0, WS_ARG_STRS
    li      $t1, WS_ARGV        # KSEG1 argv[] (16 slots = 64 B before WS_ARG_STRS)
    li      $t2, 0              # argc (capped at 15 + NULL)
db_tok_lp:
    lbu     $t3, 0($t0)
    beqz    $t3, db_tok_done
    nop
    li      $t4, 32
    bne     $t3, $t4, db_arg_start
    nop
    sb      $zero, 0($t0)
    addiu   $t0, $t0, 1
    b       db_tok_lp
    nop
db_arg_start:
    sltiu   $t4, $t2, 15
    beqz    $t4, db_tok_done
    nop
    sw      $t0, 0($t1)
    addiu   $t1, $t1, 4
    addiu   $t2, $t2, 1
db_skip_ch:
    lbu     $t3, 0($t0)
    beqz    $t3, db_tok_done
    nop
    li      $t4, 32
    beq     $t3, $t4, db_tok_lp
    nop
    addiu   $t0, $t0, 1
    b       db_skip_ch
    nop
db_tok_done:
    sw      $zero, 0($t1)
    li      $t3, 0xA0001008
    sw      $t2, 0($t3)     # save argc

    li      $t1, WS_ARGV
    lw      $a0, 4($t1)         # argv[1] = "3/rz0/vmunix" or "host:<file>"
    beqz    $a0, db_fail        # NULL-guard empty "boot" command
    nop
    la      $a1, str_host_pfx
    li      $a2, 5
    jal     rex_strncmp
    nop
    beqz    $v0, do_boot_host
    nop

    li      $t1, WS_ARGV
    lw      $a0, 4($t1)
    jal     rex_bootinit
    nop
    bltz    $v0, db_fail
    nop

    # Read sector 0 to WS_BOOTBLK (0x80005000)
    li      $a0, 0
    li      $a1, WS_BOOTBLK
    li      $a2, 512
    jal     rex_bootread
    nop
    bltz    $v0, db_fail
    nop

    li      $t0, WS_BOOTBLK
    lw      $t1, 8($t0)         # magic == 0x0002757a
    li      $t2, 0x0002757a
    bne     $t1, $t2, db_fail
    nop

    lw      $a1, 16($t0)        # load_addr
    lw      $s1, 20($t0)        # entry_addr
    lw      $a2, 24($t0)        # count (sectors)
    lw      $a0, 28($t0)        # start (lbn)
    sll     $a2, $a2, 9
    jal     rex_bootread
    nop
    bltz    $v0, db_fail
    nop

    li      $t3, 0xA0001008
    lw      $a0, 0($t3)     # argc
    li      $a1, WS_ARGV        # KSEG1 argv
    li      $t0, DMA_MODE_SII
    beqz    $t0, db_handoff_rex
    nop
    lw      $t1, 4($a1)         # argv[1]
    beqz    $t1, db_handoff_rex
    nop
    lbu     $t2, 0($t1)         # 'r'
    li      $t3, 114
    bne     $t2, $t3, db_handoff_rex
    nop
    lbu     $t2, 1($t1)         # 'z'
    li      $t3, 122
    bne     $t2, $t3, db_handoff_rex
    nop
    lbu     $t2, 2($t1)         # '('
    li      $t3, 40
    bne     $t2, $t3, db_handoff_rex
    nop
    # Legacy PMAX PROM handoff for rz(c,u,p) on KN01/KN230 (no DEC_REX_MAGIC)
    li      $a2, WS_ENVP
    sw      $zero, 0($a2)
    li      $a3, 0
    jalr    $s1
    nop
    b       cmd_done
    nop
db_handoff_rex:
    li      $a2, DEC_REX_MAGIC
    la      $a3, rex_callvec
    jalr    $s1
    nop
    b       cmd_done
    nop
db_fail:
    la      $a0, str_booterr
    jal     rex_puts
    nop
    b       cmd_done
    nop

rex_stub_zero:
    li      $v0, 0
    jr      $ra
    nop

rex_stub_neg1:
    li      $v0, -1
    jr      $ra
    nop

# ============================================================================
# Legacy PMAX (KN01/KN230) PROM jump-table handlers (0xBFC00000 + n * 8)
# ============================================================================
fmt_hex0x_str:
    li      $t0, 48             # '0'
    sb      $t0, 0($a0)
    li      $t0, 120            # 'x'
    sb      $t0, 1($a0)
    addiu   $t0, $a0, 2
    li      $t1, 28
fh_lp:
    srlv    $t2, $a1, $t1
    andi    $t2, $t2, 0x0F
    sltiu   $t3, $t2, 10
    bnez    $t3, fh_dig
    nop
    addiu   $t2, $t2, 87        # 'a' - 10
    b       fh_st
    nop
fh_dig:
    addiu   $t2, $t2, 48        # '0'
fh_st:
    sb      $t2, 0($t0)
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, -4
    bgez    $t1, fh_lp
    nop
    sb      $zero, 0($t0)
    jr      $ra
    nop

fmt_dec_str:
    addiu   $sp, $sp, -32
    addiu   $t0, $sp, 31
    sb      $zero, 0($t0)
    li      $t1, 10
    move    $t2, $a1
fd_lp:
    divu    $t2, $t1
    mflo    $t2
    mfhi    $t3
    addiu   $t3, $t3, 48
    addiu   $t0, $t0, -1
    sb      $t3, 0($t0)
    bnez    $t2, fd_lp
    nop
fd_cp:
    lbu     $t3, 0($t0)
    sb      $t3, 0($a0)
    addiu   $t0, $t0, 1
    addiu   $a0, $a0, 1
    bnez    $t3, fd_cp
    nop
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# pmax_restart
pmax_restart:
    li      $t0, 0x30400000
    mtc0    $t0, $status
    li      $sp, 0x8000FFF0
    b       prompt_loop
    nop

pmax_reboot:
    li      $a0, 0x62           # 'b'
    b       rex_rex
    nop

# pmax_open(devstr, flags) -> fd (1) or -1
pmax_open:
    addiu   $sp, $sp, -16
    sw      $ra, 0($sp)
    jal     rex_bootinit
    nop
    bltz    $v0, pm_open_fail
    nop
    li      $t0, WS_PMAX_LBA
    sw      $zero, 0($t0)
    li      $v0, 1
    b       pm_open_done
    nop
pm_open_fail:
    li      $v0, -1
pm_open_done:
    lw      $ra, 0($sp)
    addiu   $sp, $sp, 16
    jr      $ra
    nop

# pmax_lseek(fd, offset, whence) -> new byte offset
pmax_lseek:
    li      $t0, WS_PMAX_LBA
    lw      $t1, 0($t0)
    beqz    $a2, pm_lseek_set   # SEEK_SET = 0
    nop
    li      $t2, 1
    beq     $a2, $t2, pm_lseek_cur
    nop
    move    $v0, $t1
    jr      $ra
    nop
pm_lseek_cur:
    addu    $a1, $t1, $a1
pm_lseek_set:
    sw      $a1, 0($t0)
    move    $v0, $a1
    jr      $ra
    nop

# pmax_read(fd, buf, count) -> bytes read or -1
pmax_read:
    addiu   $sp, $sp, -32
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)
    move    $s1, $a1            # dst buf
    move    $s2, $a2            # remaining
    li      $s3, 0              # total read
    li      $t0, WS_PMAX_LBA
    lw      $s0, 0($t0)         # byte offset
pm_rd_lp:
    blez    $s2, pm_rd_done
    nop
    andi    $t1, $s0, 511
    beqz    $t1, pm_rd_aligned
    nop
    # Unaligned start: read 1 sector into WS_BOOTBLK and copy tail
    srl     $a0, $s0, 9
    li      $a1, WS_BOOTBLK
    li      $a2, 512
    jal     rex_bootread
    nop
    bltz    $v0, pm_rd_err
    nop
    andi    $t1, $s0, 511
    li      $t2, 512
    subu    $t2, $t2, $t1       # bytes left in sector
    ble     $t2, $s2, pm_rd_hc
    nop
    move    $t2, $s2
pm_rd_hc:
    li      $t3, WS_BOOTBLK
    addu    $t3, $t3, $t1
    li      $t4, 0
pm_rd_cp:
    beq     $t4, $t2, pm_rd_cpd
    nop
    addu    $t5, $t3, $t4
    lbu     $t6, 0($t5)
    addu    $t5, $s1, $t4
    sb      $t6, 0($t5)
    addiu   $t4, $t4, 1
    b       pm_rd_cp
    nop
pm_rd_cpd:
    addu    $s0, $s0, $t2
    addu    $s1, $s1, $t2
    subu    $s2, $s2, $t2
    addu    $s3, $s3, $t2
    b       pm_rd_lp
    nop
pm_rd_aligned:
    srl     $a0, $s0, 9
    move    $a1, $s1
    move    $a2, $s2
    jal     rex_bootread
    nop
    bltz    $v0, pm_rd_err
    nop
    addu    $s0, $s0, $v0
    addu    $s1, $s1, $v0
    subu    $s2, $s2, $v0
    addu    $s3, $s3, $v0
pm_rd_done:
    li      $t0, WS_PMAX_LBA
    sw      $s0, 0($t0)
    move    $v0, $s3
    b       pm_rd_ret
    nop
pm_rd_err:
    li      $v0, -1
pm_rd_ret:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    lw      $s2, 12($sp)
    lw      $s3, 16($sp)
    addiu   $sp, $sp, 32
    jr      $ra
    nop

# rex(int c) callback (0xAC): 'b' (0x62) = warm reboot, anything else = halt
rex_rex:
    li      $t0, 0x62           # 'b'
    bne     $a0, $t0, rex_halt
    nop

    # Disable interrupts, enable BEV=1, CU0|CU1
    li      $t0, 0x30400000
    mtc0    $t0, $status

    # Flush all TLB entries (64 for R2000/R3000, 48 for R4000/R4400)
    mfc0    $t0, $prid
    srl     $t0, $t0, 8
    andi    $t0, $t0, 0xFF
    sltiu   $t1, $t0, 4
    beqz    $t1, rr_tlb_r4k
    nop
    li      $t0, 0
    li      $t1, 64
    li      $t2, 0x80000000
    mtc0    $zero, $entrylo0
rr_tlb_r3k_lp:
    sll     $t3, $t0, 8
    mtc0    $t3, $index
    mtc0    $t2, $entryhi
    tlbwi
    addiu   $t0, $t0, 1
    addiu   $t2, $t2, 0x1000
    bne     $t0, $t1, rr_tlb_r3k_lp
    nop
    b       rr_tlb_done
    nop
rr_tlb_r4k:
    mtc0    $zero, $wired
    li      $t0, 0
    li      $t1, 48
    li      $t2, 0x80000000
    mtc0    $zero, $pagemask
    mtc0    $zero, $entrylo0
    mtc0    $zero, $entrylo1
rr_tlb_r4k_lp:
    mtc0    $t0, $index
    mtc0    $t2, $entryhi
    tlbwi
    addiu   $t0, $t0, 1
    addiu   $t2, $t2, 0x2000
    bne     $t0, $t1, rr_tlb_r4k_lp
    nop
rr_tlb_done:

    # Mask interrupts and stop active IOASIC DMA
    li      $t1, DMA_MODE_SII
    bnez    $t1, rr_io_done
    nop
    li      $t1, DMA_MODE_UQ
    bnez    $t1, rr_uq_reset
    nop
    li      $t1, DMA_MODE_PMAZ
    bnez    $t1, rr_kn02_csr
    nop
    li      $t0, IOASIC_IMSK
    sw      $zero, 0($t0)
    li      $t0, IOASIC_CSR
    sw      $zero, 0($t0)
    b       rr_io_done
    nop
rr_uq_reset:
    # [KN5800SYS] [XMI]: On KN5800 warm reboot, disable CPU clock IRQ and
    # assert XBER_NRST on XMI Node 8 (DEMNA) & Node 11 (XBI -> VAXBI11 DEBNI)
    # so adapters return to UNINIT before the rebooted kernel probes them.
    li      $t1, HAS_CCA
    beqz    $t1, rr_io_done
    nop
    li      $t0, 0xB0000000
    sw      $zero, 0($t0)
    li      $t2, 0x00000002     # [XMI]: XBER_NRST (bit 1)
    li      $t0, 0xB1C00004     # XMI Node 8 (DEMNA) XBER
    sw      $t2, 0($t0)
    li      $t0, 0xB1D80004     # XMI Node 11 (XBI) XBER
    sw      $t2, 0($t0)
    b       rr_io_done
    nop
rr_kn02_csr:
    li      $t0, KN02_CSR_ADDR
    sw      $zero, 0($t0)
rr_io_done:

    li      $sp, 0x8000FFF0
    li      $k1, 0

    la      $a0, str_reboot
    jal     rex_puts
    nop

    li      $t0, WS_LASTBOOT
    lbu     $t1, 0($t0)
    bnez    $t1, rr_exec_last
    nop
    la      $a0, cmd_boot
    b       rr_exec
    nop
rr_exec_last:
    move    $a0, $t0
rr_exec:
    jal     rex_execute_cmd
    nop
    b       prompt_loop
    nop

# ============================================================================
# Interactive Monitor Commands
# ============================================================================
rex_execute_cmd:
    addiu   $sp, $sp, -24
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    move    $s0, $a0
    lbu     $t0, 0($s0)
    beqz    $t0, cmd_done
    nop

    la      $a1, cmd_cnfg
    jal     rex_strcmp
    nop
    beqz    $v0, do_cnfg
    nop

    move    $a0, $s0
    la      $a1, cmd_printenv
    jal     rex_strcmp
    nop
    beqz    $v0, do_printenv
    nop

    move    $a0, $s0
    la      $a1, cmd_halt
    jal     rex_strcmp
    nop
    beqz    $v0, rex_halt
    nop

    move    $a0, $s0
    la      $a1, cmd_setenv
    li      $a2, 7
    jal     rex_strncmp
    nop
    beqz    $v0, do_setenv
    nop

    move    $a0, $s0
    la      $a1, cmd_go
    li      $a2, 3
    jal     rex_strncmp
    nop
    beqz    $v0, do_go
    nop

    move    $a0, $s0
    la      $a1, cmd_ls_host
    li      $a2, 8
    jal     rex_strncmp
    nop
    beqz    $v0, do_ls_host
    nop

    move    $a0, $s0
    la      $a1, cmd_boot
    li      $a2, 4
    jal     rex_strncmp
    nop
    beqz    $v0, do_boot
    nop

    la      $a0, str_unknown
    jal     rex_puts
    nop
    b       cmd_done
    nop

do_cnfg:
    la      $a0, str_cnfg
    li      $t0, HAS_CCA
    beqz    $t0, cnfg_print
    nop
    la      $a0, str_cnfg_kn5800
cnfg_print:
    li      $t0, WS_RAM_BYTES
    lw      $a1, 0($t0)
    srl     $a1, $a1, 20
    jal     rex_printf
    nop
    li      $s0, 0
    li      $s1, 0xBE000000
cnfg_tc_lp:
    li      $k1, 1
    la      $s3, cnfg_tc_next
    lw      $t0, 0x3E0($s1)
    li      $t1, 1
    bne     $t0, $t1, cnfg_tc_next
    nop
    lw      $t0, 0x3E4($s1)
    li      $t1, 4
    bne     $t0, $t1, cnfg_tc_next
    nop
    move    $k1, $zero
    la      $a0, str_tc_slot
    move    $a1, $s0
    jal     rex_printf
    nop
cnfg_tc_next:
    move    $k1, $zero
    addiu   $s0, $s0, 1
    li      $t0, 0x00800000
    addu    $s1, $s1, $t0
    li      $t0, 3
    blt     $s0, $t0, cnfg_tc_lp
    nop
    b       cmd_done
    nop

do_printenv:
    li      $s0, WS_ENV
    li      $t4, 16
pe_lp:
    lbu     $t0, 0($s0)
    beqz    $t0, pe_next
    nop
    la      $a0, str_envfmt
    move    $a1, $s0
    addiu   $a2, $s0, 32
    sw      $t4, 16($sp)
    jal     rex_printf
    nop
    lw      $t4, 16($sp)
pe_next:
    addiu   $s0, $s0, 64
    addiu   $t4, $t4, -1
    bnez    $t4, pe_lp
    nop
    b       cmd_done
    nop

do_setenv:
    addiu   $t0, $s0, 7
    move    $t1, $t0
se_find_sp:
    lbu     $t2, 0($t1)
    beqz    $t2, cmd_done
    nop
    li      $t3, 32
    beq     $t2, $t3, se_split
    nop
    addiu   $t1, $t1, 1
    b       se_find_sp
    nop
se_split:
    sb      $zero, 0($t1)
    addiu   $a1, $t1, 1
    move    $a0, $t0
    jal     rex_setenv
    nop
    b       cmd_done
    nop

do_go:
    addiu   $t0, $s0, 3
    li      $t1, 0              # parsed hex addr
go_hex:
    lbu     $t2, 0($t0)
    beqz    $t2, go_jump
    nop
    li      $t3, 48
    blt     $t2, $t3, go_jump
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
    b       go_hex
    nop
go_jump:
    li      $a0, 1
    li      $a1, WS_ARGV
    la      $t0, cmd_go
    sw      $t0, 0($a1)
    li      $a2, DEC_REX_MAGIC
    la      $a3, rex_callvec
    jalr    $t1
    nop
    b       cmd_done
    nop

cmd_done:
    lw      $ra, 0($sp)
    lw      $s0, 4($sp)
    lw      $s1, 8($sp)
    addiu   $sp, $sp, 24
    jr      $ra
    nop

# ============================================================================
# Clean-Room Firmware HOSTFS: ls host:[path] & boot host:<file> [SIMH-HOSTFS]
# Little-endian 64-bit descriptor word order: low word at +0, high word at +4.
# ============================================================================
hfs_copy_relpath:
    # Copy string $a0 into WS_HFS_PATH, stripping trailing spaces
    li      $t0, WS_HFS_PATH
    li      $t1, 0
hcr_lp:
    lbu     $t2, 0($a0)
    beqz    $t2, hcr_end
    nop
    li      $t3, 32
    beq     $t2, $t3, hcr_end
    nop
    li      $t3, 250
    slt     $t4, $t1, $t3
    beqz    $t4, hcr_end
    nop
    sb      $t2, 0($t0)
    addiu   $a0, $a0, 1
    addiu   $t0, $t0, 1
    addiu   $t1, $t1, 1
    b       hcr_lp
    nop
hcr_end:
    sb      $zero, 0($t0)
    jr      $ra
    nop

hfs_call:
    # Execute HOSTFS_REQ at WS_HFS_REQ (PA 0x00005400); returns status in $v0
    li      $t0, HOSTFS_BASE
    li      $t1, 0x00005400
    sw      $t1, 4($t0)             # REQ_PA_LO
    sw      $zero, 8($t0)           # REQ_PA_HI
    li      $t1, 1
    sw      $t1, 12($t0)            # DOORBELL
    lw      $v0, 12($t0)            # STATUS
    jr      $ra
    nop

hfs_zero_req:
    li      $t0, WS_HFS_REQ
    li      $t1, 16
hzr_lp:
    sw      $zero, 0($t0)
    addiu   $t0, $t0, 4
    addiu   $t1, $t1, -1
    bnez    $t1, hzr_lp
    nop
    jr      $ra
    nop

do_ls_host:
    addiu   $sp, $sp, -24
    sw      $s1, 0($sp)
    sw      $s2, 4($sp)
    li      $t0, HOSTFS_BASE
    lw      $t1, 0($t0)
    li      $t2, HOSTFS_MAGIC
    bne     $t1, $t2, dlh_nohost
    nop
    addiu   $a0, $s0, 8             # skip "ls host:"
    jal     hfs_copy_relpath
    nop
    li      $s1, 0                  # dir index
dlh_lp:
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 6                  # HOSTFS_OP_READDIR
    sw      $t1, 0x00($t0)
    sw      $s1, 0x10($t0)          # offset.lo = idx
    li      $t1, 0x00005480         # PA of WS_HFS_NAME
    sw      $t1, 0x18($t0)          # buf_pa.lo
    li      $t1, 255
    sw      $t1, 0x20($t0)          # buf_len
    li      $t1, 0x00005580         # PA of WS_HFS_PATH
    sw      $t1, 0x28($t0)          # path_pa.lo
    jal     hfs_call
    nop
    bltz    $v0, dlh_err
    nop
    beqz    $v0, dlh_done
    nop
    li      $t0, WS_HFS_REQ
    lw      $t1, 0x38($t0)          # mode (1=file, 2=dir)
    lw      $s2, 0x30($t0)          # file_size.lo
    li      $t2, 2
    beq     $t1, $t2, dlh_dir
    nop
    la      $a0, str_hfs_file
    li      $a1, WS_HFS_NAME
    move    $a2, $s2
    jal     rex_printf
    nop
    b       dlh_next
    nop
dlh_dir:
    la      $a0, str_hfs_dir
    li      $a1, WS_HFS_NAME
    jal     rex_printf
    nop
dlh_next:
    addiu   $s1, $s1, 1
    b       dlh_lp
    nop
dlh_nohost:
    la      $a0, str_hfs_unatt
    jal     rex_puts
    nop
    b       dlh_done
    nop
dlh_err:
    la      $a0, str_hfs_err
    move    $a1, $v0
    jal     rex_printf
    nop
dlh_done:
    lw      $s1, 0($sp)
    lw      $s2, 4($sp)
    addiu   $sp, $sp, 24
    b       cmd_done
    nop

do_boot_host:
    addiu   $sp, $sp, -40
    sw      $s1, 0($sp)
    sw      $s2, 4($sp)
    sw      $s3, 8($sp)
    sw      $s4, 12($sp)
    sw      $s5, 16($sp)
    sw      $s6, 20($sp)
    li      $t0, HOSTFS_BASE
    lw      $t1, 0($t0)
    li      $t2, HOSTFS_MAGIC
    bne     $t1, $t2, dbh_nohost
    nop
    li      $t1, WS_ARGV
    lw      $a0, 4($t1)             # argv[1] = "host:<file>"
    addiu   $a0, $a0, 5             # skip "host:"
    jal     hfs_copy_relpath
    nop
    # OPEN(relpath, O_RDONLY)
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 1                  # HOSTFS_OP_OPEN
    sw      $t1, 0x00($t0)
    li      $t1, 0x00005580         # path_pa.lo
    sw      $t1, 0x28($t0)
    jal     hfs_call
    nop
    bltz    $v0, dbh_err
    nop
    move    $s1, $v0                # hostfs fd
    li      $t0, WS_HFS_REQ
    lw      $s2, 0x30($t0)          # file_size.lo
    blez    $s2, dbh_close_err
    nop
    # Peek first 4 bytes into WS_HFS_NAME to detect ELF32 vs raw binary
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 2                  # HOSTFS_OP_READ
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)          # fd
    li      $t1, 0x00005480         # buf_pa = PA(WS_HFS_NAME)
    sw      $t1, 0x18($t0)
    li      $t1, 4
    sw      $t1, 0x20($t0)
    jal     hfs_call
    nop
    bltz    $v0, dbh_close_err
    nop
    li      $t0, WS_HFS_NAME
    lw      $t1, 0($t0)
    li      $t2, 0x464C457F         # "\x7fELF" little-endian
    beq     $t1, $t2, dbh_use_stage
    nop
    li      $s3, WS_HFS_RAW         # Direct raw load VA (0x80100000)
    li      $s6, 0                  # is_elf = 0
    b       dbh_read_all
    nop
dbh_use_stage:
    li      $s3, WS_HFS_STAGE       # ELF staging VA (0x80400000)
    li      $s6, 1                  # is_elf = 1
dbh_read_all:
    li      $s4, 0                  # bytes read / file offset
    li      $t0, 0x1FFFFFFF
    and     $s5, $s3, $t0           # current dest PA
dbh_rd_lp:
    sltu    $t0, $s4, $s2
    beqz    $t0, dbh_rd_done
    nop
    jal     hfs_zero_req
    nop
    subu    $t1, $s2, $s4
    li      $t2, 32768
    sltu    $t3, $t2, $t1
    beqz    $t3, dbh_rd_go
    nop
    move    $t1, $t2
dbh_rd_go:
    li      $t0, WS_HFS_REQ
    li      $t2, 2                  # HOSTFS_OP_READ
    sw      $t2, 0x00($t0)
    sw      $s1, 0x08($t0)
    sw      $s4, 0x10($t0)          # offset.lo
    sw      $s5, 0x18($t0)          # buf_pa.lo
    sw      $t1, 0x20($t0)          # buf_len
    jal     hfs_call
    nop
    blez    $v0, dbh_close_err
    nop
    addu    $s4, $s4, $v0
    addu    $s5, $s5, $v0
    b       dbh_rd_lp
    nop
dbh_rd_done:
    # Close HOSTFS fd
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 4                  # HOSTFS_OP_CLOSE
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     hfs_call
    nop
    beqz    $s6, dbh_jump_raw
    nop
    # Parse ELF32 LE headers at WS_HFS_STAGE ($s3)
    lw      $s1, 0x18($s3)          # e_entry
    lw      $t0, 0x1C($s3)          # e_phoff
    lhu     $t1, 0x2A($s3)          # e_phentsize
    lhu     $t2, 0x2C($s3)          # e_phnum
    addu    $t0, $s3, $t0           # cur phdr ptr
dbh_ph_lp:
    beqz    $t2, dbh_jump_entry
    nop
    lw      $t3, 0x00($t0)          # p_type
    li      $t4, 1                  # PT_LOAD
    bne     $t3, $t4, dbh_ph_next
    nop
    lw      $t4, 0x04($t0)          # p_offset
    lw      $t5, 0x08($t0)          # p_vaddr
    lw      $t6, 0x10($t0)          # p_filesz
    lw      $t7, 0x14($t0)          # p_memsz
    addu    $t4, $s3, $t4           # src ptr
    move    $t8, $t5                # dst ptr
    move    $t9, $t6                # copy count
dbh_cp_lp:
    beqz    $t9, dbh_bss_chk
    nop
    lbu     $a0, 0($t4)
    sb      $a0, 0($t8)
    addiu   $t4, $t4, 1
    addiu   $t8, $t8, 1
    addiu   $t9, $t9, -1
    b       dbh_cp_lp
    nop
dbh_bss_chk:
    subu    $t9, $t7, $t6
dbh_bss_lp:
    blez    $t9, dbh_ph_next
    nop
    sb      $zero, 0($t8)
    addiu   $t8, $t8, 1
    addiu   $t9, $t9, -1
    b       dbh_bss_lp
    nop
dbh_ph_next:
    addu    $t0, $t0, $t1
    addiu   $t2, $t2, -1
    b       dbh_ph_lp
    nop
dbh_jump_raw:
    move    $s1, $s3                # entry = WS_HFS_RAW (0x80100000)
dbh_jump_entry:
    li      $t3, 0xA0001008
    lw      $a0, 0($t3)             # argc
    li      $a1, WS_ARGV            # argv
    li      $a2, DEC_REX_MAGIC
    la      $a3, rex_callvec
    jalr    $s1
    nop
    b       dbh_done
    nop
dbh_close_err:
    move    $s3, $v0
    jal     hfs_zero_req
    nop
    li      $t0, WS_HFS_REQ
    li      $t1, 4
    sw      $t1, 0x00($t0)
    sw      $s1, 0x08($t0)
    jal     hfs_call
    nop
    move    $v0, $s3
dbh_err:
    la      $a0, str_hfs_err
    move    $a1, $v0
    jal     rex_printf
    nop
    b       dbh_done
    nop
dbh_nohost:
    la      $a0, str_hfs_unatt
    jal     rex_puts
    nop
dbh_done:
    lw      $s1, 0($sp)
    lw      $s2, 4($sp)
    lw      $s3, 8($sp)
    lw      $s4, 12($sp)
    lw      $s5, 16($sp)
    lw      $s6, 20($sp)
    addiu   $sp, $sp, 40
    b       cmd_done
    nop

# ============================================================================
# Strings & Static Data
# ============================================================================
.align 4
tcinfo_data:
    .word 1     # revision
    .word 40    # clk_period (25 MHz)
    .word TC_SLOT_SIZE_MB # slot_size (MB)
    .word 10    # io_timeout
    .word 64    # dma_range
    .word 64    # max_dma_burst
    .word 1     # parity
    .word 0     # reserved

str_banner:   .asciiz "\nsimh-ng MIPS KN05 Clean-Room REX Firmware V1.0\nDECsystem 5900/260 (R4400SC, %d MB RAM)\n"
str_banner_kn5800: .asciiz "\nsimh-ng MIPS KN5800 Clean-Room REX Firmware V1.0\nDECsystem 5800 Series (KN58A R3000, %d MB RAM)\n"
str_env_hdr:  .asciiz "Environment:\n"
str_env_boot: .asciiz "  boot       %s\n"
str_env_cons: .asciiz "  console    %s\n"
str_env_ftr:  .asciiz "\nType '?' for a list of commands.\n"
str_prompt:   .asciiz ">> "
str_exc:      .asciiz "\n?EXC cause=0x%x epc=0x%x badva=0x%x\n"
str_cnfg:     .asciiz "KN05-AA  DECsystem 5900/260  R4400SC  %d MB\n"
str_cnfg_kn5800: .asciiz "KN5800   DECsystem 5800 Series  R3000    %d MB\n"
str_tc_slot:  .asciiz "TC%d: option present\n"
str_envfmt:   .asciiz "%s=%s\n"
str_unknown:  .asciiz "?Unknown command\n"
cmd_cnfg:     .asciiz "cnfg"
cmd_printenv: .asciiz "printenv"
cmd_setenv:   .asciiz "setenv "
cmd_go:       .asciiz "go "
cmd_boot:     .asciiz "boot"
cmd_boot_sp:  .asciiz "boot "
cmd_ls_host:  .asciiz "ls host:"
str_host_pfx: .asciiz "host:"
str_hfs_unatt: .asciiz "?HOSTFS not attached\n"
str_hfs_err:  .asciiz "?HOSTFS error %d\n"
str_hfs_file: .asciiz "%s  %d\n"
str_hfs_dir:  .asciiz "%s/\n"
cmd_halt:     .asciiz "halt"
str_booterr:  .asciiz "?Boot failed\n"
str_reboot:   .asciiz "\nRebooting...\n"
env_boot_k:   .asciiz "boot"
env_boot_v:   .asciiz "3/rz0/vmunix -a"
env_boot_pmax_v: .asciiz "rz(0,0,0)vmunix"
env_systype_k:   .asciiz "systype"
env_bitmap_k:    .asciiz "bitmap"
env_bitmaplen_k: .asciiz "bitmaplen"
env_cons_k:   .asciiz "console"
env_cons_v:   .asciiz "s"
env_oscons_k: .asciiz "osconsole"
env_oscons_v: .asciiz "3"
env_baud0_k:  .asciiz "baud0"
env_baud1_k:  .asciiz "baud1"
env_baud_v:   .asciiz "9600"
env_cca_k:    .asciiz "cca"
env_cca_v:    .asciiz "b0180000"
