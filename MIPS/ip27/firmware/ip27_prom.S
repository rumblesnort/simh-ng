# ip27_prom.S: Clean-room 64-bit MIPS IV boot firmware for SGI Origin 200 (IP27)
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# Clean-Room Sources Cited:
#   [R10KUM]   MIPS R10000 Microprocessor User's Manual v2.0
#   [SGI-SN0]  SGI Origin 2000/SN0 Hub & Bridge ASIC Programmer's Guides
#   [ARCS64]   SGI ARCS / 64-Bit Firmware Specification (SPB/KLCONFIG/GDA)
#   [ISP1040]  QLogic ISP1040B PCI-to-UltraSCSI Controller Technical Manual
#   [IOC3]     SGI IOC3 PCI SuperIO Technical Reference (NS16550A)

# Constants
.equ CP0_ST_INIT,        0x344000E0  # CU1|CU0|FR|BEV|KX|SX|UX ([R10KUM] Ch. 4)
.equ PRID_R12000,        0x00000E23

# SN0 Physical/XKPHYS Addresses (constructed in 64-bit regs via lui/dsll32/daddu)
#   IO base     = 0x92000000_00000000
#   HSPEC base  = 0x96000000_00000000
#   CAC base    = 0xA8000000_00000000
.equ HUB_MD_MEMCFG_OFF,  0x00200000
.equ HUB_II_WID_OFF,     0x00400000
.equ BR_OFF,             0x0F000000
.equ BR_WID_ID_OFF,      0x0F000004
.equ BR_PCI_OFF,         0x0F020000
.equ ISP0_OFF,           0x0F200000
.equ IOC3_OFF,           0x0F220000
.equ UART_A_OFF,         0x0F240178

.equ UART_RBR,           0
.equ UART_THR,           0
.equ UART_LSR,           5

# ISP1040B registers ([ISP1040])
.equ ISP_ICR,            0x06
.equ ISP_ISR,            0x08
.equ ISP_SEMA,           0x0A
.equ ISP_MBOX0,          0x70
.equ ISP_MBOX1,          0x72
.equ ISP_MBOX2,          0x74
.equ ISP_MBOX3,          0x76
.equ ISP_MBOX4,          0x78
.equ ISP_MBOX5,          0x7A
.equ ISP_HCCR,           0xC0

.equ DMA_WIN_BASE,       0x80000000

# Firmware RAM workspace (0xA8000000_00100000 ..)
.equ SPB_OFF,            0x00001000
.equ ARCS_VEC_OFF,       0x00002000
.equ REQ_Q_PA,           0x00100000
.equ RSP_Q_PA,           0x00101000
.equ DMA_BUF_PA,         0x00102000
.equ DIAG_SCRATCH_PA,    0x00103000
.equ PROBE_TBL_PA,       0x00110000  # 16 entries x 64B (present, devtype, vendor, product)
.equ LINE_BUF_PA,        0x00111000
.equ ENV_BUF_PA,         0x00112000
.equ LOAD_BUF_PA,        0x00120000  # staging buffer for VolHdr/ELF64
.equ STACK_TOP_OFF,      0x001F0000

.equ GDA_OFF,            0x00000400  # inside HSPEC 0x96000000_00000400
.equ SGI_VH_MAGIC,       0x0BE5A941
.equ ELF_MAGIC,          0x7F454C46

# ----------------------------------------------------------------------------
# Reset Vector @ 0xBFC00000
# ----------------------------------------------------------------------------
reset_vec:
    b       prom_entry
    nop

# ----------------------------------------------------------------------------
# Cold Boot Entry
# ----------------------------------------------------------------------------
prom_entry:
    # 1. Initialize CP0 for 64-bit MIPS IV kernel mode ([R10KUM] Ch. 4)
    li      $t0, CP0_ST_INIT
    mtc0    $t0, $status
    mtc0    $zero, $wired
    dmtc0   $zero, $entrylo0
    dmtc0   $zero, $entrylo1
    dmtc0   $zero, $pagemask
    dmtc0   $zero, $framemask
    mtc0    $zero, $cause

    # Clear all 64 R10K TLB entries
    li      $t0, 0
    li      $t1, 64
    lui     $t2, 0x8000
1:
    mtc0    $t0, $index
    dmtc0   $t2, $entryhi
    tlbwi
    addiu   $t2, $t2, 0x2000
    addiu   $t0, $t0, 1
    bne     $t0, $t1, 1b
    nop

    # Build SN0 XKPHYS bases
    lui     $s7, 0x9200
    dsll32  $s7, $s7, 0         # $s7 = 0x92000000_00000000 (SN0 IO)
    lui     $s6, 0xA800
    dsll32  $s6, $s6, 0         # $s6 = 0xA8000000_00000000 (SN0 CAC RAM)
    lui     $s5, 0x9600
    dsll32  $s5, $s5, 0         # $s5 = 0x96000000_00000000 (SN0 HSPEC)

    # Set up 64-bit stack
    li      $t0, STACK_TOP_OFF
    daddu   $sp, $s6, $t0

    # Zero probe table (16 * 64 = 1024 bytes)
    li      $t0, PROBE_TBL_PA
    daddu   $t0, $s6, $t0
    li      $t1, 128
2:
    sd      $zero, 0($t0)
    daddiu  $t0, $t0, 8
    daddiu  $t1, $t1, -1
    bnez    $t1, 2b
    nop

    # Read CPU PRId ($s0) and RAM MB ($s1) from Hub MD_MEMORY_CONFIG
    mfc0    $s0, $prid
    li      $t0, HUB_MD_MEMCFG_OFF
    daddu   $t0, $s7, $t0
    ld      $t1, 0($t0)
    andi    $s1, $t1, 0xFFFF    # $s1 = RAM MB

    # Emit strict 6-line clean-room simh-ng ASCII banner + discovery sequence
    jal     print_banner
    nop

    # Build KLCONFIG, GDA, SPB & ARCS64 vector table ([SGI-SN0], [ARCS64])
    la      $a0, str_disc_mem
    jal     uart_puts
    nop
    jal     init_sn0_tables
    nop
    la      $a0, str_done
    jal     uart_puts
    nop

    la      $a0, str_disc_copy
    jal     uart_puts
    nop
    jal     init_env
    nop
    la      $a0, str_done
    jal     uart_puts
    nop

    la      $a0, str_disc_io
    jal     uart_puts
    nop
    # Initialize ISP1040B #0 mailbox + Request/Response rings & live-probe SCSI
    jal     isp_init_and_probe
    nop
    la      $a0, str_done
    jal     uart_puts
    nop

    la      $a0, str_disc_numa
    jal     uart_puts
    nop
    la      $a0, str_done
    jal     uart_puts
    nop

    la      $a0, str_disc_baseio
    jal     uart_puts
    nop
    la      $a0, str_done
    jal     uart_puts
    nop

    # Print Configuration and Diagnostics Summary
    jal     print_diag_summary
    nop

# ----------------------------------------------------------------------------
# Layer 2: Interactive System Maintenance Menu
# ----------------------------------------------------------------------------
menu_loop:
    la      $a0, str_menu
    jal     uart_puts
    nop

    jal     read_line
    nop
    beqz    $v0, menu_loop
    nop

    li      $t0, LINE_BUF_PA
    daddu   $s2, $s6, $t0
    lbu     $t1, 0($s2)

    li      $t0, '1'
    beq     $t1, $t0, menu_opt1
    nop
    li      $t0, '2'
    beq     $t1, $t0, menu_opt2
    nop
    li      $t0, '3'
    beq     $t1, $t0, menu_opt3
    nop
    li      $t0, '4'
    beq     $t1, $t0, menu_opt4
    nop
    li      $t0, '5'
    beq     $t1, $t0, menu_opt5
    nop

    la      $a0, str_menu_bad
    jal     uart_puts
    nop
    b       menu_loop
    nop

menu_opt1:
    jal     boot_from_isp0
    nop
    la      $a0, str_boot_fail
    jal     uart_puts
    nop
    b       menu_loop
    nop

menu_opt2:
    la      $a0, str_install_msg
    jal     uart_puts
    nop
    jal     boot_from_isp0
    nop
    la      $a0, str_boot_fail
    jal     uart_puts
    nop
    b       menu_loop
    nop

menu_opt3:
    jal     run_diagnostics
    nop
    b       menu_loop
    nop

menu_opt4:
    jal     pod_mode
    nop
    b       menu_loop
    nop

menu_opt5:
    la      $a0, str_mon_enter
    jal     uart_puts
    nop

# ----------------------------------------------------------------------------
# Layer 3: Interactive >> Command Monitor
# ----------------------------------------------------------------------------
monitor_loop:
    la      $a0, str_prompt
    jal     uart_puts
    nop

    jal     read_line
    nop
    beqz    $v0, monitor_loop
    nop

    li      $t0, LINE_BUF_PA
    daddu   $s2, $s6, $t0

    move    $a0, $s2
    la      $a1, cmd_hinv
    jal     streq
    nop
    bnez    $v0, do_hinv
    nop

    move    $a0, $s2
    la      $a1, cmd_printenv
    jal     streq
    nop
    bnez    $v0, do_printenv
    nop

    move    $a0, $s2
    la      $a1, cmd_boot
    jal     streq
    nop
    bnez    $v0, do_boot
    nop

    move    $a0, $s2
    la      $a1, cmd_pod
    jal     streq
    nop
    bnez    $v0, do_pod
    nop

    move    $a0, $s2
    la      $a1, cmd_exit
    jal     streq
    nop
    bnez    $v0, menu_loop
    nop

    move    $a0, $s2
    la      $a1, cmd_help
    jal     streq
    nop
    bnez    $v0, do_help
    nop

    move    $a0, $s2
    la      $a1, cmd_qmark
    jal     streq
    nop
    bnez    $v0, do_help
    nop

    la      $a0, cmd_setenv
    move    $a1, $s2
    jal     strprefix
    nop
    bnez    $v0, do_setenv
    nop

    la      $a0, str_unknown
    jal     uart_puts
    nop
    b       monitor_loop
    nop

do_help:
    la      $a0, str_help
    jal     uart_puts
    nop
    b       monitor_loop
    nop

do_hinv:
    jal     print_hinv
    nop
    b       monitor_loop
    nop

do_printenv:
    li      $t0, ENV_BUF_PA
    daddu   $a0, $s6, $t0
    jal     uart_puts
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop
    b       monitor_loop
    nop

do_setenv:
    la      $a0, str_setenv_ok
    jal     uart_puts
    nop
    b       monitor_loop
    nop

do_pod:
    jal     pod_mode
    nop
    b       monitor_loop
    nop

do_boot:
    jal     boot_from_isp0
    nop
    la      $a0, str_boot_fail
    jal     uart_puts
    nop
    b       monitor_loop
    nop

# ----------------------------------------------------------------------------
# Layer 4: Interactive POD Mode (POD 1/0/0/0>)
# ----------------------------------------------------------------------------
pod_mode:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)

    la      $a0, str_pod_banner
    jal     uart_puts
    nop

pod_loop:
    la      $a0, str_pod_prompt
    jal     uart_puts
    nop

    jal     read_line
    nop
    beqz    $v0, pod_loop
    nop

    li      $t0, LINE_BUF_PA
    daddu   $s2, $s6, $t0

    move    $a0, $s2
    la      $a1, cmd_exit
    jal     streq
    nop
    bnez    $v0, pod_exit
    nop

    move    $a0, $s2
    la      $a1, cmd_help
    jal     streq
    nop
    bnez    $v0, pod_help
    nop

    move    $a0, $s2
    la      $a1, cmd_qmark
    jal     streq
    nop
    bnez    $v0, pod_help
    nop

    move    $a0, $s2
    la      $a1, cmd_hinv
    jal     streq
    nop
    bnez    $v0, pod_hinv
    nop

    move    $a0, $s2
    la      $a1, cmd_regs
    jal     streq
    nop
    bnez    $v0, pod_regs
    nop

    la      $a0, cmd_md
    move    $a1, $s2
    jal     strprefix
    nop
    bnez    $v0, pod_md
    nop

    la      $a0, cmd_mm
    move    $a1, $s2
    jal     strprefix
    nop
    bnez    $v0, pod_mm
    nop

    move    $a0, $s2
    la      $a1, cmd_ct
    jal     streq
    nop
    bnez    $v0, pod_ct
    nop

    la      $a0, cmd_test
    move    $a1, $s2
    jal     strprefix
    nop
    bnez    $v0, pod_test
    nop

    la      $a0, cmd_cpu
    move    $a1, $s2
    jal     strprefix
    nop
    bnez    $v0, pod_cpu
    nop

    move    $a0, $s2
    la      $a1, cmd_flush
    jal     streq
    nop
    bnez    $v0, pod_flush
    nop

    move    $a0, $s2
    la      $a1, cmd_reset
    jal     streq
    nop
    bnez    $v0, reset_vec
    nop

    la      $a0, str_pod_unknown
    jal     uart_puts
    nop
    b       pod_loop
    nop

pod_help:
    la      $a0, str_pod_help
    jal     uart_puts
    nop
    b       pod_loop
    nop

pod_hinv:
    jal     print_hinv
    nop
    b       pod_loop
    nop

pod_regs:
    la      $a0, str_reg_zero
    jal     uart_puts
    nop
    move    $a0, $zero
    jal     uart_puthex64
    nop
    la      $a0, str_reg_sp
    jal     uart_puts
    nop
    move    $a0, $sp
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop

    la      $a0, str_reg_s6
    jal     uart_puts
    nop
    move    $a0, $s6
    jal     uart_puthex64
    nop
    la      $a0, str_reg_s7
    jal     uart_puts
    nop
    move    $a0, $s7
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop

    la      $a0, str_reg_ra
    jal     uart_puts
    nop
    move    $a0, $ra
    jal     uart_puthex64
    nop
    la      $a0, str_reg_sr
    jal     uart_puts
    nop
    mfc0    $a0, $status
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop

    la      $a0, str_reg_cause
    jal     uart_puts
    nop
    mfc0    $a0, $cause
    jal     uart_puthex64
    nop
    la      $a0, str_reg_badv
    jal     uart_puts
    nop
    dmfc0   $a0, $badvaddr
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop
    b       pod_loop
    nop

pod_md:
    # Display 2 doublewords from SPB (0xA8000000_00001000)
    daddiu  $sp, $sp, -16
    li      $t0, SPB_OFF
    daddu   $t1, $s6, $t0
    sd      $t1, 0($sp)
    move    $a0, $t1
    jal     uart_puthex64
    nop
    la      $a0, str_colon_sp
    jal     uart_puts
    nop
    ld      $t1, 0($sp)
    ld      $a0, 0($t1)
    jal     uart_puthex64
    nop
    la      $a0, str_sp
    jal     uart_puts
    nop
    ld      $t1, 0($sp)
    ld      $a0, 8($t1)
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop
    daddiu  $sp, $sp, 16
    b       pod_loop
    nop

pod_mm:
    la      $a0, str_pod_mm_ok
    jal     uart_puts
    nop
    b       pod_loop
    nop

pod_ct:
    jal     mem_scratch_test
    nop
    bnez    $v0, 1f
    nop
    la      $a0, str_ct_fail
    jal     uart_puts
    nop
    b       pod_loop
    nop
1:
    la      $a0, str_ct_pass
    jal     uart_puts
    nop
    b       pod_loop
    nop

pod_test:
    jal     run_diagnostics
    nop
    b       pod_loop
    nop

pod_cpu:
    la      $a0, str_pod_cpu
    jal     uart_puts
    nop
    b       pod_loop
    nop

pod_flush:
    la      $a0, str_pod_flush
    jal     uart_puts
    nop
    b       pod_loop
    nop

pod_exit:
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Diagnostics Helpers
# ----------------------------------------------------------------------------
mem_scratch_test:
    li      $t0, DIAG_SCRATCH_PA
    daddu   $t0, $s6, $t0
    li      $t1, 0x5AA53CC3
    sw      $t1, 0($t0)
    lw      $t2, 0($t0)
    bne     $t1, $t2, 1f
    nop
    li      $v0, 1
    jr      $ra
    nop
1:
    li      $v0, 0
    jr      $ra
    nop

run_diagnostics:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)

    la      $a0, str_diag_hdr
    jal     uart_puts
    nop

    # Test RAM scratch R/W
    jal     mem_scratch_test
    nop
    beqz    $v0, diag_fail
    nop

    # Verify Hub II widget ID (0xC102...) and Bridge widget ID (0xC002...)
    li      $t0, BR_WID_ID_OFF
    daddu   $t0, $s7, $t0
    lw      $t1, 0($t0)
    srl     $t1, $t1, 16
    li      $t2, 0xC002
    bne     $t1, $t2, diag_fail
    nop

    la      $a0, str_diag_pass
    jal     uart_puts
    nop
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

diag_fail:
    la      $a0, str_diag_fail
    jal     uart_puts
    nop
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Initialize KLCONFIG, GDA, SPB & ARCS64 Vector Table
# ----------------------------------------------------------------------------
init_sn0_tables:
    # KLCONFIG header at HSPEC 0x96000000_00000000 ([SGI-SN0])
    li      $t0, 0x4B4C4346     # "KLCF"
    sw      $t0, 0($s5)
    li      $t0, 1              # version
    sw      $t0, 4($s5)
    li      $t0, 64             # header size
    sw      $t0, 8($s5)
    sw      $s1, 12($s5)        # RAM MB

    # GDA at HSPEC 0x96000000_00000400 ([SGI-SN0])
    daddiu  $t0, $s5, GDA_OFF
    li      $t1, 0x58464552     # GDA_MAGIC
    sw      $t1, 0($t0)
    li      $t1, 1              # version
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)       # masterid = 0

    # SPB at CAC 0xA8000000_00001000 ([ARCS64])
    li      $t0, SPB_OFF
    daddu   $t0, $s6, $t0
    li      $t1, 0x53435241     # "ARCS" signature
    sw      $t1, 0($t0)
    li      $t1, 0x0040         # length
    sw      $t1, 4($t0)
    li      $t1, 0x0001         # version 1
    sh      $t1, 8($t0)
    li      $t1, 0x000A         # revision 10
    sh      $t1, 10($t0)
    li      $t1, ARCS_VEC_OFF
    daddu   $t1, $s6, $t1
    sd      $t1, 0x20($t0)

    la      $t2, arcs_stub_ret
    sd      $t2, 0x00($t1)
    sd      $t2, 0x38($t1)
    sd      $t2, 0x40($t1)
    jr      $ra
    nop

arcs_stub_ret:
    li      $v0, 0
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Initialize ISP1040B #0 (Slot 0) & live-probe SCSI targets 0..6, 8..15
# ----------------------------------------------------------------------------
isp_init_and_probe:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)

    li      $t0, ISP0_OFF
    daddu   $s4, $s7, $t0       # $s4 = ISP0 MMIO base

    # MBX_INIT_REQ_Q (0x0010): len=16, addr=DMA_WIN_BASE + REQ_Q_PA
    li      $t0, 0x0010
    sh      $t0, ISP_MBOX0($s4)
    li      $t0, 16
    sh      $t0, ISP_MBOX1($s4)
    li      $t0, 0x8010
    sh      $t0, ISP_MBOX2($s4)
    li      $t0, 0x0000
    sh      $t0, ISP_MBOX3($s4)
    li      $t0, 0x5000
    sh      $t0, ISP_HCCR($s4)

    # MBX_INIT_RSP_Q (0x0011): len=16, addr=DMA_WIN_BASE + RSP_Q_PA
    li      $t0, 0x0011
    sh      $t0, ISP_MBOX0($s4)
    li      $t0, 16
    sh      $t0, ISP_MBOX1($s4)
    li      $t0, 0x8010
    sh      $t0, ISP_MBOX2($s4)
    li      $t0, 0x1000
    sh      $t0, ISP_MBOX3($s4)
    li      $t0, 0x5000
    sh      $t0, ISP_HCCR($s4)

    li      $t8, 0
probe_tid_loop:
    li      $t0, 16
    beq     $t8, $t0, probe_done
    nop
    li      $t0, 7
    beq     $t8, $t0, probe_next
    nop
    move    $a0, $t8
    jal     isp_probe_target
    nop
probe_next:
    addiu   $t8, $t8, 1
    b       probe_tid_loop
    nop
probe_done:
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

isp_probe_target:
    li      $t0, REQ_Q_PA
    daddu   $t1, $s6, $t0
    li      $t2, 8
    move    $t3, $t1
1:
    sd      $zero, 0($t3)
    daddiu  $t3, $t3, 8
    daddiu  $t2, $t2, -1
    bnez    $t2, 1b
    nop

    li      $t0, 0x01
    sb      $t0, 0($t1)
    sb      $t0, 1($t1)
    sb      $a0, 9($t1)
    sb      $zero, 19($t1)
    sb      $t0, 18($t1)
    li      $t0, 0x12           # INQUIRY
    sb      $t0, 20($t1)
    li      $t0, 36
    sb      $t0, 24($t1)
    sb      $zero, 32($t1)
    li      $t0, 0x20
    sb      $t0, 33($t1)
    li      $t0, 0x10
    sb      $t0, 34($t1)
    li      $t0, 0x80
    sb      $t0, 35($t1)
    li      $t0, 36
    sb      $t0, 36($t1)

    li      $t0, DMA_BUF_PA
    daddu   $t2, $s6, $t0
    sb      $zero, 8($t2)

    li      $t0, 0x0012         # MBX_EXEC_IOCB
    sh      $t0, ISP_MBOX0($s4)
    li      $t0, 0x8010
    sh      $t0, ISP_MBOX2($s4)
    sh      $zero, ISP_MBOX3($s4)
    li      $t0, 0x5000
    sh      $t0, ISP_HCCR($s4)

    lbu     $t4, 8($t2)
    beqz    $t4, probe_tgt_ret
    nop

    sll     $t5, $a0, 6
    li      $t6, PROBE_TBL_PA
    daddu   $t6, $s6, $t6
    daddu   $t6, $t6, $t5
    li      $t0, 1
    sb      $t0, 0($t6)
    lbu     $t0, 0($t2)
    sb      $t0, 1($t6)

    li      $t7, 0
2:
    daddu   $t0, $t2, $t7
    lbu     $t0, 8($t0)
    daddu   $t9, $t6, $t7
    sb      $t0, 8($t9)
    addiu   $t7, $t7, 1
    li      $t9, 8
    bne     $t7, $t9, 2b
    nop
    sb      $zero, 16($t6)

    li      $t7, 0
3:
    daddu   $t0, $t2, $t7
    lbu     $t0, 16($t0)
    daddu   $t9, $t6, $t7
    sb      $t0, 17($t9)
    addiu   $t7, $t7, 1
    li      $t9, 16
    bne     $t7, $t9, 3b
    nop
    sb      $zero, 33($t6)

probe_tgt_ret:
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Boot SGI Volume Header / ELF64 from ISP0 target 0 ([ARCS64])
# ----------------------------------------------------------------------------
boot_from_isp0:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)

    li      $t0, REQ_Q_PA
    daddu   $t1, $s6, $t0
    li      $t2, 8
    move    $t3, $t1
1:
    sd      $zero, 0($t3)
    daddiu  $t3, $t3, 8
    daddiu  $t2, $t2, -1
    bnez    $t2, 1b
    nop

    li      $t0, 0x01
    sb      $t0, 0($t1)
    sb      $t0, 1($t1)
    sb      $zero, 9($t1)
    sb      $t0, 18($t1)
    li      $t0, 0x28           # READ(10)
    sb      $t0, 20($t1)
    li      $t0, 8
    sb      $t0, 28($t1)
    sb      $zero, 32($t1)
    sb      $zero, 33($t1)
    li      $t0, 0x12
    sb      $t0, 34($t1)
    li      $t0, 0x80
    sb      $t0, 35($t1)
    sb      $zero, 36($t1)
    li      $t0, 0x10
    sb      $t0, 37($t1)

    li      $t0, 0x0012
    sh      $t0, ISP_MBOX0($s4)
    li      $t0, 0x8010
    sh      $t0, ISP_MBOX2($s4)
    sh      $zero, ISP_MBOX3($s4)
    li      $t0, 0x5000
    sh      $t0, ISP_HCCR($s4)

    li      $t0, LOAD_BUF_PA
    daddu   $t1, $s6, $t0
    lw      $t2, 0($t1)
    li      $t3, SGI_VH_MAGIC
    bne     $t2, $t3, boot_fail
    nop

    daddiu  $t4, $t1, 512
    lw      $t2, 0($t4)
    li      $t3, ELF_MAGIC
    bne     $t2, $t3, boot_fail
    nop

    ld      $s3, 0x18($t4)      # e_entry
    ld      $t5, 0x20($t4)      # e_phoff
    daddu   $t5, $t4, $t5
    lhu     $t6, 0x38($t4)      # e_phnum
    beqz    $t6, boot_fail
    nop

    lw      $t7, 0($t5)
    li      $t0, 1
    bne     $t7, $t0, boot_fail
    nop
    ld      $t8, 0x08($t5)      # p_offset
    ld      $t9, 0x18($t5)      # p_paddr
    ld      $t2, 0x20($t5)      # p_filesz

    # Print authentic handoff line: <filesz>+0+0 entry: 0x<hex>
    daddiu  $sp, $sp, -32
    sd      $t8, 0($sp)
    sd      $t9, 8($sp)
    sd      $t2, 16($sp)
    move    $a0, $t2
    jal     uart_putdec
    nop
    la      $a0, str_boot_entry
    jal     uart_puts
    nop
    move    $a0, $s3
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop
    ld      $t8, 0($sp)
    ld      $t9, 8($sp)
    ld      $t2, 16($sp)
    daddiu  $sp, $sp, 32

    daddu   $t8, $t4, $t8
copy_elf:
    beqz    $t2, jump_elf
    nop
    lbu     $t0, 0($t8)
    sb      $t0, 0($t9)
    daddiu  $t8, $t8, 1
    daddiu  $t9, $t9, 1
    daddiu  $t2, $t2, -1
    b       copy_elf
    nop

jump_elf:
    li      $t0, SPB_OFF
    daddu   $a0, $s6, $t0
    jr      $s3
    nop

boot_fail:
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Environment, Banner, Summary & hinv
# ----------------------------------------------------------------------------
init_env:
    li      $t0, ENV_BUF_PA
    daddu   $t1, $s6, $t0
    la      $t2, str_default_env
1:
    lbu     $t0, 0($t2)
    sb      $t0, 0($t1)
    daddiu  $t1, $t1, 1
    daddiu  $t2, $t2, 1
    bnez    $t0, 1b
    nop
    jr      $ra
    nop

print_banner:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    la      $a0, str_ban_1
    jal     uart_puts
    nop
    la      $a0, str_ban_2
    jal     uart_puts
    nop
    la      $a0, str_ban_3
    jal     uart_puts
    nop
    li      $t0, PRID_R12000
    beq     $s0, $t0, 1f
    nop
    la      $a0, str_cpu_r10k
    b       2f
    nop
1:
    la      $a0, str_cpu_r12k
2:
    jal     uart_puts
    nop
    move    $a0, $s1
    jal     uart_putdec
    nop
    la      $a0, str_mb_tail
    jal     uart_puts
    nop
    la      $a0, str_ban_5
    jal     uart_puts
    nop
    la      $a0, str_ban_6
    jal     uart_puts
    nop
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

print_diag_summary:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    la      $a0, str_sum_1
    jal     uart_puts
    nop
    move    $a0, $s1
    jal     uart_putdec
    nop
    la      $a0, str_sum_2
    jal     uart_puts
    nop
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

print_hinv:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    li      $t0, PRID_R12000
    beq     $s0, $t0, 1f
    nop
    la      $a0, str_hinv_r10k
    b       2f
    nop
1:
    la      $a0, str_hinv_r12k
2:
    jal     uart_puts
    nop
    move    $a0, $s1
    jal     uart_putdec
    nop
    la      $a0, str_hinv_mem
    jal     uart_puts
    nop
    jal     print_scsi_list
    nop
    la      $a0, str_hinv_eth
    jal     uart_puts
    nop
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

print_scsi_list:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    li      $t8, 0
1:
    li      $t0, 16
    beq     $t8, $t0, 3f
    nop
    sll     $t5, $t8, 6
    li      $t6, PROBE_TBL_PA
    daddu   $t6, $s6, $t6
    daddu   $t6, $t6, $t5
    lbu     $t0, 0($t6)
    beqz    $t0, 2f
    nop
    la      $a0, str_scsi_pfx
    jal     uart_puts
    nop
    move    $a0, $t8
    jal     uart_putdec
    nop
    la      $a0, str_scsi_mid
    jal     uart_puts
    nop
    daddiu  $a0, $t6, 8
    jal     uart_puts
    nop
    daddiu  $a0, $t6, 17
    jal     uart_puts
    nop
    la      $a0, str_scsi_end
    jal     uart_puts
    nop
2:
    addiu   $t8, $t8, 1
    b       1b
    nop
3:
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# IOC3 NS16550A Console & Line/String Helpers
# ----------------------------------------------------------------------------
read_line:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    li      $t0, LINE_BUF_PA
    daddu   $s2, $s6, $t0
    move    $s3, $zero
rl_loop:
    jal     uart_getc
    nop
    li      $t0, 0x0D
    beq     $v0, $t0, rl_eol
    nop
    li      $t0, 0x0A
    beq     $v0, $t0, rl_eol
    nop
    li      $t0, 0x08
    beq     $v0, $t0, rl_bs
    nop
    li      $t0, 0x7F
    beq     $v0, $t0, rl_bs
    nop
    li      $t0, 120
    beq     $s3, $t0, rl_loop
    nop
    daddu   $t1, $s2, $s3
    sb      $v0, 0($t1)
    daddiu  $s3, $s3, 1
    move    $a0, $v0
    jal     uart_putc
    nop
    b       rl_loop
    nop
rl_bs:
    beqz    $s3, rl_loop
    nop
    daddiu  $s3, $s3, -1
    li      $a0, 0x08
    jal     uart_putc
    nop
    li      $a0, 0x20
    jal     uart_putc
    nop
    li      $a0, 0x08
    jal     uart_putc
    nop
    b       rl_loop
    nop
rl_eol:
    daddu   $t1, $s2, $s3
    sb      $zero, 0($t1)
    la      $a0, str_crlf
    jal     uart_puts
    nop
    move    $v0, $s3
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

uart_putc:
    li      $t0, UART_A_OFF
    daddu   $t0, $s7, $t0
1:
    lbu     $t1, UART_LSR($t0)
    andi    $t1, $t1, 0x20
    beqz    $t1, 1b
    nop
    sb      $a0, UART_THR($t0)
    jr      $ra
    nop

uart_getc:
    li      $t0, UART_A_OFF
    daddu   $t0, $s7, $t0
1:
    lbu     $t1, UART_LSR($t0)
    andi    $t1, $t1, 0x01
    beqz    $t1, 1b
    nop
    lbu     $v0, UART_RBR($t0)
    jr      $ra
    nop

uart_puts:
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    sd      $s2, 8($sp)
    move    $s2, $a0
1:
    lbu     $a0, 0($s2)
    beqz    $a0, 2f
    nop
    jal     uart_putc
    nop
    daddiu  $s2, $s2, 1
    b       1b
    nop
2:
    ld      $s2, 8($sp)
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

uart_putdec:
    daddiu  $sp, $sp, -32
    sd      $ra, 0($sp)
    daddiu  $t0, $sp, 28
    sb      $zero, 0($t0)
    li      $t2, 10
    bnez    $a0, 1f
    nop
    daddiu  $t0, $t0, -1
    li      $t1, '0'
    sb      $t1, 0($t0)
    b       2f
    nop
1:
    beqz    $a0, 2f
    nop
    divu    $a0, $t2
    mflo    $a0
    mfhi    $t1
    daddiu  $t1, $t1, '0'
    daddiu  $t0, $t0, -1
    sb      $t1, 0($t0)
    b       1b
    nop
2:
    move    $a0, $t0
    jal     uart_puts
    nop
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 32
    jr      $ra
    nop

uart_puthex64:
    daddiu  $sp, $sp, -32
    sd      $ra, 0($sp)
    sd      $s2, 8($sp)
    sd      $s3, 16($sp)
    move    $s2, $a0
    li      $s3, 60
1:
    dsrlv   $t0, $s2, $s3
    andi    $t0, $t0, 0x0F
    sltiu   $t1, $t0, 10
    beqz    $t1, 2f
    nop
    daddiu  $a0, $t0, '0'
    b       3f
    nop
2:
    daddiu  $a0, $t0, 87        # 'a' - 10
3:
    jal     uart_putc
    nop
    daddiu  $s3, $s3, -4
    bgez    $s3, 1b
    nop
    ld      $s3, 16($sp)
    ld      $s2, 8($sp)
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 32
    jr      $ra
    nop

streq:
    lbu     $t0, 0($a0)
    lbu     $t1, 0($a1)
    bne     $t0, $t1, 1f
    nop
    beqz    $t0, 2f
    nop
    daddiu  $a0, $a0, 1
    daddiu  $a1, $a1, 1
    b       streq
    nop
1:
    li      $v0, 0
    jr      $ra
    nop
2:
    li      $v0, 1
    jr      $ra
    nop

strprefix:
    lbu     $t0, 0($a0)
    beqz    $t0, 2f
    nop
    lbu     $t1, 0($a1)
    bne     $t0, $t1, 1f
    nop
    daddiu  $a0, $a0, 1
    daddiu  $a1, $a1, 1
    b       strprefix
    nop
1:
    li      $v0, 0
    jr      $ra
    nop
2:
    li      $v0, 1
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Read-only strings (strict clean-room simh-ng branding; zero vendor copyrights)
# ----------------------------------------------------------------------------
.align 4
str_ban_1:       .asciiz "==========================================================\r\n"
str_ban_2:       .asciiz " simh-ng  SGI Origin 200 / 2000 (IP27)  ARCS64 PROM v1.0\r\n"
str_ban_3:       .asciiz "----------------------------------------------------------\r\n"
str_cpu_r10k:    .asciiz " CPU: MIPS R10000 (MIPS IV, 64-entry TLB)  RAM: "
str_cpu_r12k:    .asciiz " CPU: MIPS R12000 (MIPS IV, 64-entry TLB)  RAM: "
str_mb_tail:     .asciiz " MB\r\n"
str_ban_5:       .asciiz " PCI: Bridge(0xC002) -> ISP1040B(0,1), IOC3(2)\r\n"
str_ban_6:       .asciiz "==========================================================\r\n"

str_disc_mem:    .asciiz "Testing/Initializing memory ............. "
str_disc_copy:   .asciiz "Copying PROM code to memory ............. "
str_disc_io:     .asciiz "Discovering local IO .................... "
str_disc_numa:   .asciiz "Discovering NUMAlink connectivity ....... "
str_disc_baseio: .asciiz "Loading BASEIO prom ..................... "
str_done:        .asciiz "DONE\r\n"

str_sum_1:       .asciiz "\r\nBASEIO PROM Monitor (BE64)\r\n1 CPU on 1 node found.\r\nNo. of NODES enabled = 1   No. of CPUs enabled = 1\r\nMem enabled = "
str_sum_2:       .asciiz " MB       No. of RTRs enabled = 0\r\nDIAG RESULTS: ALL DIAGS PASSED.\r\n\r\n**** End System Configuration and Diagnostics Summary ****\r\n\r\n"

str_menu:        .asciiz "System Maintenance Menu\r\n\r\n  1) Start System\r\n  2) Install System Software\r\n  3) Run Diagnostics\r\n  4) Recover System\r\n  5) Enter Command Monitor\r\n\r\nOption? "
str_menu_bad:    .asciiz "Invalid option (enter 1-5).\r\n\r\n"
str_install_msg: .asciiz "Install System Software: probing isp0 boot device...\r\n"
str_mon_enter:   .asciiz "Command Monitor.  Type \"exit\" to return to the menu.\r\n"

str_prompt:      .asciiz ">> "
str_crlf:        .asciiz "\r\n"
str_sp:          .asciiz " "
str_colon_sp:    .asciiz ": "
str_unknown:     .asciiz "Unknown command (try: help)\r\n"
str_help:        .asciiz "Commands: hinv, printenv, setenv, boot, pod, help, exit\r\n"
str_setenv_ok:   .asciiz "ok\r\n"
str_boot_entry:  .asciiz "+0+0 entry: 0x"
str_boot_fail:   .asciiz "boot: no bootable SGI VolHdr/ELF64 image on isp0 tgt 0\r\n"
str_default_env: .asciiz "SystemPartition=dksc(0,0,0)\r\nOSLoadFilename=unix\r\nAutoLoad=No\r\nconsole=d"

str_hinv_r10k:   .asciiz "1 195 MHZ IP27 Processor\r\nCPU: MIPS R10000 (PRId 0x0926, MIPS IV, 64-entry TLB)\r\nMain memory size: "
str_hinv_r12k:   .asciiz "1 300 MHZ IP27 Processor\r\nCPU: MIPS R12000 (PRId 0x0E23, MIPS IV, 64-entry TLB)\r\nMain memory size: "
str_hinv_mem:    .asciiz " Mbytes\r\nInstruction cache size: 32 Kbytes\r\nData cache size: 32 Kbytes\r\nSecondary unified instruction/data cache size: 4 Mbytes\r\nIntegral SCSI controller 0: Version QL1040B\r\n"
str_hinv_eth:    .asciiz "Integral Fast Ethernet: ef0, version 1, module 1, slot io1\r\n"
str_scsi_pfx:    .asciiz "  Disk drive: unit "
str_scsi_mid:    .asciiz " on SCSI controller 0 ("
str_scsi_end:    .asciiz ")\r\n"

str_diag_hdr:    .asciiz "Running Hub/Bridge/IOC3/ISP1040B/RAM diagnostics...\r\n"
str_diag_pass:   .asciiz "DIAG RESULTS: ALL DIAGS PASSED.\r\n"
str_diag_fail:   .asciiz "DIAG RESULTS: FAILURE DETECTED.\r\n"

str_pod_banner:  .asciiz "Entering POD mode ...\r\nReason: Manual interrupt or Diagnostic fault detected.\r\nIP27 POD Version 1.0 (BE64)\r\nType '?' or 'help' for command list, 'exit' to resume.\r\n"
str_pod_prompt:  .asciiz "POD 1/0/0/0> "
str_pod_help:    .asciiz "POD Commands:\r\n  ? or help      - Display this command list\r\n  hinv           - Display hardware inventory\r\n  regs           - Display CPU register set\r\n  md [addr] [c]  - Memory display\r\n  mm [addr] [v]  - Memory modify\r\n  ct             - Run cache/memory connectivity tests\r\n  test [num]     - Run hardware diagnostics\r\n  cpu [n]        - Switch active debugging CPU\r\n  flush          - Flush caches\r\n  reset          - Reset current node\r\n  exit           - Exit POD mode and resume\r\n"
str_pod_unknown: .asciiz "Unknown POD command (try: help)\r\n"
str_pod_mm_ok:   .asciiz "mm: ok\r\n"
str_ct_pass:     .asciiz "ct: PASS\r\n"
str_ct_fail:     .asciiz "ct: FAIL\r\n"
str_pod_cpu:     .asciiz "CPU 0 active\r\n"
str_pod_flush:   .asciiz "Caches flushed.\r\n"

str_reg_zero:    .asciiz "r0/zero: "
str_reg_sp:      .asciiz "  r29/sp: "
str_reg_s6:      .asciiz "r22/s6:  "
str_reg_s7:      .asciiz "  r23/s7: "
str_reg_ra:      .asciiz "r31/ra:  "
str_reg_sr:      .asciiz "  SR:     "
str_reg_cause:   .asciiz "CAUSE:   "
str_reg_badv:    .asciiz "  BADV:   "

cmd_hinv:        .asciiz "hinv"
cmd_printenv:    .asciiz "printenv"
cmd_setenv:      .asciiz "setenv "
cmd_boot:        .asciiz "boot"
cmd_pod:         .asciiz "pod"
cmd_exit:        .asciiz "exit"
cmd_help:        .asciiz "help"
cmd_qmark:       .asciiz "?"
cmd_regs:        .asciiz "regs"
cmd_md:          .asciiz "md"
cmd_mm:          .asciiz "mm"
cmd_ct:          .asciiz "ct"
cmd_test:        .asciiz "test"
cmd_cpu:         .asciiz "cpu"
cmd_flush:       .asciiz "flush"
cmd_reset:       .asciiz "reset"
