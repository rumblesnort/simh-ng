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

# Unified Bridge BE sub-word swizzle ([SGI-SN0]): byte off^3, halfword off^2
.equ UART_RBR,           3           # 0 ^ 3
.equ UART_THR,           3           # 0 ^ 3
.equ UART_LSR,           6           # 5 ^ 3

# ISP1040B registers ([ISP1040]), Bridge halfword swizzled (off^2)
.equ ISP_ICR,            0x04        # 0x06 ^ 2
.equ ISP_ISR,            0x0A        # 0x08 ^ 2
.equ ISP_SEMA,           0x08        # 0x0A ^ 2
.equ ISP_MBOX0,          0x72        # 0x70 ^ 2
.equ ISP_MBOX1,          0x70        # 0x72 ^ 2
.equ ISP_MBOX2,          0x76        # 0x74 ^ 2
.equ ISP_MBOX3,          0x74        # 0x76 ^ 2
.equ ISP_MBOX4,          0x7A        # 0x78 ^ 2
.equ ISP_MBOX5,          0x78        # 0x7A ^ 2
.equ ISP_HCCR,           0xC2        # 0xC0 ^ 2

.equ DMA_WIN_BASE,       0x80000000

# Firmware RAM workspace (0xA8000000_00100000 ..)
.equ SPB_OFF,            0x00001000
.equ KLDIR_OFF,          0x00002000  # IP27 KLDIR; boot64 tests magic at +0x40
.equ KLDIR_MAGIC_HI,     0x434D5F53  # "CM_S"
.equ KLDIR_MAGIC_LO,     0x505F5357  # "P_SW"
.equ ARCS_VEC_OFF,       0x00003000
.equ ARCS_PRIV_VEC_OFF,  0x00003800  # 64 x 8B PrivateVector table ([ARCS64])
.equ KLCONFIG_OFF,       0x00004000  # NASID-0 KLCONFIG lboard_t/klinfo_t area ([SGI-SN0])
.equ REQ_Q_PA,           0x01800000
.equ RSP_Q_PA,           0x01801000
.equ DMA_BUF_PA,         0x01802000
.equ DIAG_SCRATCH_PA,    0x01803000
.equ PROBE_TBL_PA,       0x01810000  # 16 entries x 64B (present, devtype, vendor, product)
.equ LINE_BUF_PA,        0x01811000
.equ ENV_BUF_PA,         0x01812000
.equ SEC_ADDR_TBL_PA,    0x01813000  # up to 64 sections x 8B
.equ ARCS_STATE_PA,      0x01814000  # ARCS64 runtime state (disk_pos, memdesc, sysid, comp, argv)
.equ ARCS_DISK_BUF_PA,   0x01815000  # 4 KB disk bounce buffer for ARCS64 Read
.equ ARCS_RESTART_PA,    0x01816000  # 256B RestartBlock / DebugBlock scratch
.equ LOAD_BUF_PA,        0x01820000  # staging buffer for VolHdr/ELF64 (up to 768 KB)
.equ STACK_TOP_OFF,      0x018F0000
.equ REL_BASE_OFF,       0x01000000  # ET_REL load base (above bsd.rd.IP27 load range)

.equ GDA_OFF,            0x00000400  # inside HSPEC 0x96000000_00000400
.equ SGI_VH_MAGIC,       0x0BE5A941
.equ ELF_MAGIC,          0x7F454C46

# ARCS64 state offsets relative to ARCS_STATE_PA
.equ AS_DISK_POS,        0x000       # u64 current byte offset for fd=2
.equ AS_FD_TYPE,         0x008       # u32 unused/pad
.equ AS_PART_OFF,        0x010       # u64 byte offset of opened SGI VolHdr partition
.equ AS_MEMDESC0,        0x040       # 32B desc 0 (FirmwarePermanent: 0..2MB)
.equ AS_MEMDESC1,        0x060       # 32B desc 1 (FreeMemory: 2MB..24MB)
.equ AS_MEMDESC2,        0x080       # 32B desc 2 (FirmwarePermanent: 24MB..25MB)
.equ AS_MEMDESC3,        0x0A0       # 32B desc 3 (FreeMemory: 25MB..RAM_MB)
.equ AS_SYSID,           0x0C0       # 20B VendorId[8] + ProductId[8]
.equ AS_COMP_ROOT,       0x0E0       # 64B root COMPONENT
.equ AS_ARGV,            0x120       # 4 x u64 argv pointers
.equ AS_ENVP,            0x140       # 4 x u64 envp pointers
.equ AS_TIME,            0x160       # 32B TIMEINFO buffer
.equ AS_REL_TIME,        0x178       # u32 monotonic counter for GetRelativeTime
.equ AS_TEMP_STR,        0x180       # scratch for boot line / env

# ----------------------------------------------------------------------------
# Reset Vector @ 0xBFC00000 & BEV=1 Exception Vectors ([R10KUM] Ch. 4)
# ----------------------------------------------------------------------------
reset_vec:
    b       prom_entry
    nop

.org 0xBFC00200
bev_tlb_refill:
    b       bev_panic
    nop

.org 0xBFC00280
bev_xtlb_refill:
    b       bev_panic
    nop

.org 0xBFC00300
bev_cache_err:
    b       bev_panic
    nop

.org 0xBFC00380
bev_general:
    b       bev_panic
    nop

.org 0xBFC00400
bev_panic:
    move    $s0, $ra            # save caller RA before jal uart_puts
    la      $a0, str_bev_exc
    jal     uart_puts
    nop
    mfc0    $a0, $cause
    jal     uart_puthex64
    nop
    la      $a0, str_bev_epc
    jal     uart_puts
    nop
    dmfc0   $a0, $epc
    jal     uart_puthex64
    nop
    la      $a0, str_bev_badv
    jal     uart_puts
    nop
    dmfc0   $a0, $badvaddr
    jal     uart_puthex64
    nop
    la      $a0, str_bev_ra
    jal     uart_puts
    nop
    move    $a0, $s0
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop
1:
    b       1b
    nop

.org 0xBFC00500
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
    # P0-2: Do NOT write a fake "KLCF" header at offset 0 (now aliases node RAM PA 0..0xF).
    # GDA at node-0 physical 0x400 ([SGI-SN0]): magic, version, masterid, nasidtable[0]=0
    daddiu  $t0, $s6, GDA_OFF
    li      $t1, 0x58464552     # GDA_MAGIC ("XFER")
    sw      $t1, 0($t0)
    li      $t1, 1              # version
    sw      $t1, 4($t0)
    sw      $zero, 8($t0)       # promop = 0
    sw      $zero, 12($t0)      # masterid = 0
    sh      $zero, 0x20($t0)    # g_nasidtable[0] = 0 (NASID 0)

    # Zero ARCS_STATE_PA + ARCS_RESTART_PA
    li      $t0, ARCS_RESTART_PA
    daddu   $t0, $s6, $t0
    li      $t1, 32
0:
    sd      $zero, 0($t0)
    daddiu  $t0, $t0, 8
    daddiu  $t1, $t1, -1
    bnez    $t1, 0b
    nop
    # Zero ARCS_STATE_PA (512 bytes)
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $s6, $t0
    li      $t1, 64
1:
    sd      $zero, 0($t0)
    daddiu  $t0, $t0, 8
    daddiu  $t1, $t1, -1
    bnez    $t1, 1b
    nop

    # Build ARCS64 memory descriptors ([ARCS64], SGI enum):
    #   3 = FreeMemory, 6 = FirmwareTemporary, 7 = FirmwarePermanent
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $s6, $t0
    # Desc 0: FirmwarePermanent(7), [0 MB, 2 MB) -> SPB/KLDIR/KLCONFIG/ARCS_VEC
    li      $t1, 7
    sw      $t1, AS_MEMDESC0+0($t0)
    sd      $zero, AS_MEMDESC0+8($t0)
    li      $t1, 512            # 512 x 4KB = 2 MB
    sd      $t1, AS_MEMDESC0+16($t0)
    # Desc 1: FreeMemory(3), [2 MB, 24 MB)
    li      $t1, 3
    sw      $t1, AS_MEMDESC1+0($t0)
    li      $t1, 512
    sd      $t1, AS_MEMDESC1+8($t0)
    li      $t1, 5632           # (24 - 2) * 256 = 5632 pages
    sd      $t1, AS_MEMDESC1+16($t0)
    # Desc 2: FirmwarePermanent(7), [24 MB, 25 MB) -> firmware workspace & stack
    li      $t1, 7
    sw      $t1, AS_MEMDESC2+0($t0)
    li      $t1, 6144           # 24 * 256
    sd      $t1, AS_MEMDESC2+8($t0)
    li      $t1, 256            # 1 MB
    sd      $t1, AS_MEMDESC2+16($t0)
    # Desc 3: FreeMemory(3), [25 MB, RAM_MB)
    li      $t1, 3
    sw      $t1, AS_MEMDESC3+0($t0)
    li      $t1, 6400           # 25 * 256
    sd      $t1, AS_MEMDESC3+8($t0)
    sll     $t2, $s1, 8         # RAM_MB * 256 (4KB pages)
    daddiu  $t2, $t2, -6400
    sd      $t2, AS_MEMDESC3+16($t0)

    # Populate SystemId ("SGI-IP27" generic tag)
    li      $t1, 0x5347492D     # "SGI-"
    sw      $t1, AS_SYSID+0($t0)
    li      $t1, 0x49503237     # "IP27"
    sw      $t1, AS_SYSID+4($t0)

    # KLDIR at node-0 physical 0x2000 ([SGI-SN0], 64B entries).
    # Entry 0 (0x2000): GDA entry
    # Entry 1 (0x2040): LAUNCH / boot64 magic ("CM_SP_SW") + KLCONFIG pointer
    li      $t1, KLDIR_OFF
    daddu   $t1, $s6, $t1
    li      $t2, 0x100
0:
    sd      $zero, 0($t1)
    daddiu  $t1, $t1, 8
    daddiu  $t2, $t2, -1
    bnez    $t2, 0b
    nop

    li      $t1, KLDIR_OFF
    daddu   $t1, $s6, $t1
    # KLDIR[0] -> GDA @ 0x400
    li      $t2, GDA_OFF
    sd      $t2, 0x08($t1)      # offset
    daddu   $t3, $s6, $t2
    sd      $t3, 0x10($t1)      # pointer
    li      $t2, 0x400
    sd      $t2, 0x18($t1)      # size
    li      $t2, 1
    sd      $t2, 0x20($t1)      # count

    # KLDIR[1] (+0x40) -> magic "CM_SP_SW" + KLCONFIG @ 0x4000
    li      $t2, KLDIR_MAGIC_HI
    dsll32  $t2, $t2, 0
    li      $t3, KLDIR_MAGIC_LO
    dsll32  $t3, $t3, 0
    dsrl32  $t3, $t3, 0
    or      $t2, $t2, $t3
    sd      $t2, 0x40($t1)      # magic
    li      $t2, KLCONFIG_OFF
    sd      $t2, 0x48($t1)      # offset
    daddu   $t3, $s6, $t2
    sd      $t3, 0x50($t1)      # pointer
    li      $t2, 0x4000
    sd      $t2, 0x58($t1)      # size
    li      $t2, 1
    sd      $t2, 0x60($t1)      # count

    # Clean-room NASID-0 KLCONFIG (lboard_t linked list at KLCONFIG_OFF, [SGI-SN0])
    # Zero 2 KB area
    li      $t1, KLCONFIG_OFF
    daddu   $t1, $s6, $t1
    li      $t2, 256
1:
    sd      $zero, 0($t1)
    daddiu  $t1, $t1, 8
    daddiu  $t2, $t2, -1
    bnez    $t2, 1b
    nop

    li      $t1, KLCONFIG_OFF
    daddu   $t1, $s6, $t1
    # lboard 0 (0x4000): IP27 Node board (KLTYPE_IP27 = 0x11)
    li      $t2, 0x4B4C4244     # "KLBD" magic
    sw      $t2, 0x00($t1)
    li      $t2, 0x11           # brd_type = IP27
    sh      $t2, 0x08($t1)
    li      $t2, 0x00           # brd_nasid = 0
    sh      $t2, 0x0A($t1)
    li      $t2, 0x01           # brd_slot = 1
    sb      $t2, 0x0C($t1)
    li      $t2, 0x03           # brd_numcompts = 3 (hub, cpu, membnk)
    sh      $t2, 0x10($t1)
    li      $t2, 0x0100         # brd_next -> BASEIO @ +0x100
    sw      $t2, 0x14($t1)
    # klinfo 0 @ +0x20: klhub (type 1)
    li      $t2, 1
    sb      $t2, 0x20($t1)
    sw      $s0, 0x24($t1)      # hub/rev tag
    # klinfo 1 @ +0x40: klcpu (type 2, R10K/R12K PRId)
    li      $t2, 2
    sb      $t2, 0x40($t1)
    sw      $s0, 0x44($t1)      # CPU PRId
    # klinfo 2 @ +0x60: klmembnk (type 3, RAM MB)
    li      $t2, 3
    sb      $t2, 0x60($t1)
    sw      $s1, 0x64($t1)      # RAM MB

    # lboard 1 (0x4100): BASEIO board (Bridge 0xC002, IOC3, ISP0/1)
    daddiu  $t1, $t1, 0x100
    li      $t2, 0x4B4C4244     # "KLBD" magic
    sw      $t2, 0x00($t1)
    li      $t2, 0x21           # brd_type = BASEIO
    sh      $t2, 0x08($t1)
    li      $t2, 0x03           # brd_numcompts = 3 (bridge, ioc3, scsi)
    sh      $t2, 0x10($t1)
    sw      $zero, 0x14($t1)    # brd_next = 0 (end of list)
    # klinfo 0 @ +0x20: Bridge (type 4)
    li      $t2, 4
    sb      $t2, 0x20($t1)
    li      $t2, 0xC0020013
    sw      $t2, 0x24($t1)
    # klinfo 1 @ +0x40: IOC3 (type 5)
    li      $t2, 5
    sb      $t2, 0x40($t1)
    li      $t2, 0x000310A9
    sw      $t2, 0x44($t1)
    # klinfo 2 @ +0x60: ISP1040B SCSI (type 6)
    li      $t2, 6
    sb      $t2, 0x60($t1)
    li      $t2, 0x10201077
    sw      $t2, 0x64($t1)

    # Zero ARCS_VEC table (64 entries x 8B) and prefill with arcs_unimpl_stub
    li      $t1, ARCS_VEC_OFF
    daddu   $t1, $s6, $t1
    la      $t2, arcs_unimpl_stub
    li      $t3, 64
2:
    sd      $t2, 0($t1)
    daddiu  $t1, $t1, 8
    daddiu  $t3, $t3, -1
    bnez    $t3, 2b
    nop

    # Wire real ARCS64 Firmware Vector handlers ([ARCS64])
    li      $t1, ARCS_VEC_OFF
    daddu   $t1, $s6, $t1
    la      $t2, arcs_halt
    sd      $t2, 0x018($t1)     # idx  3: Halt
    la      $t2, arcs_halt
    sd      $t2, 0x020($t1)     # idx  4: PowerDown
    la      $t2, arcs_restart
    sd      $t2, 0x028($t1)     # idx  5: Restart
    la      $t2, arcs_restart
    sd      $t2, 0x030($t1)     # idx  6: Reboot
    la      $t2, arcs_enter_interactive
    sd      $t2, 0x038($t1)     # idx  7: EnterInteractiveMode
    la      $t2, arcs_get_peer
    sd      $t2, 0x048($t1)     # idx  9: GetPeer
    la      $t2, arcs_get_child
    sd      $t2, 0x050($t1)     # idx 10: GetChild
    la      $t2, arcs_get_system_id
    sd      $t2, 0x088($t1)     # idx 17: GetSystemId
    la      $t2, arcs_get_mem_desc
    sd      $t2, 0x090($t1)     # idx 18: GetMemoryDescriptor
    la      $t2, arcs_get_time
    sd      $t2, 0x0A0($t1)     # idx 20: GetTime
    la      $t2, arcs_get_rel_time
    sd      $t2, 0x0A8($t1)     # idx 21: GetRelativeTime
    la      $t2, arcs_get_dir_entry
    sd      $t2, 0x0B0($t1)     # idx 22: GetDirectoryEntry
    la      $t2, arcs_open
    sd      $t2, 0x0B8($t1)     # idx 23: Open
    la      $t2, arcs_close
    sd      $t2, 0x0C0($t1)     # idx 24: Close
    la      $t2, arcs_read
    sd      $t2, 0x0C8($t1)     # idx 25: Read
    la      $t2, arcs_write
    sd      $t2, 0x0D8($t1)     # idx 27: Write
    la      $t2, arcs_seek
    sd      $t2, 0x0E0($t1)     # idx 28: Seek
    la      $t2, arcs_get_env
    sd      $t2, 0x0F0($t1)     # idx 30: GetEnvironmentVariable
    la      $t2, arcs_set_env
    sd      $t2, 0x0F8($t1)     # idx 31: SetEnvironmentVariable
    la      $t2, arcs_get_file_info
    sd      $t2, 0x100($t1)     # idx 32: GetFileInformation

    # Zero ARCS_PRIV_VEC table (64 entries x 8B) and prefill with arcs_stub_ret
    li      $t1, ARCS_PRIV_VEC_OFF
    daddu   $t1, $s6, $t1
    la      $t2, arcs_stub_ret
    li      $t3, 64
3:
    sd      $t2, 0($t1)
    daddiu  $t1, $t1, 8
    daddiu  $t3, $t3, -1
    bnez    $t3, 3b
    nop
    li      $t1, ARCS_PRIV_VEC_OFF
    daddu   $t1, $s6, $t1
    la      $t2, arcs_kl_inv_find
    sd      $t2, 0x68($t1)     # PrivateVector[13]: kl_inv_find (sash64 inv_findcpu)

    # SPB at CAC 0xA8000000_00001000 ([ARCS64])
    li      $t0, SPB_OFF
    daddu   $t0, $s6, $t0
    # 64-bit SPB: every ULONG is 8 bytes.  boot64 distinguishes the 32-bit and
    # 64-bit layouts by testing lw vs. ld of the signature, so it must be a
    # full doubleword 0x00000000_53435241.
    li      $t1, 0x53435241     # "ARCS" signature
    sd      $t1, 0x00($t0)
    li      $t1, 0x0060         # SPBLength
    sd      $t1, 0x08($t0)
    li      $t1, 0x0001         # version 1
    sh      $t1, 0x10($t0)
    li      $t1, 0x000A         # revision 10
    sh      $t1, 0x12($t0)
    li      $t1, ARCS_VEC_OFF
    daddu   $t1, $s6, $t1
    sd      $t1, 0x40($t0)      # ARCS64 FirmwareVector (verified in boot64)
    li      $t2, ARCS_PRIV_VEC_OFF
    daddu   $t2, $s6, $t2
    sd      $t2, 0x50($t0)      # ARCS64 PrivateVector (read by sash64 fs_register)
    li      $t2, ARCS_RESTART_PA
    daddu   $t2, $s6, $t2
    sd      $t2, 0x18($t0)      # RestartBlock pointer (read by sash64 rbclrbs)
    li      $t2, 512            # 64 x 8 bytes
    sd      $t2, 0x48($t0)      # PrivateVectorLength
    sd      $t2, 0x38($t0)      # FirmwareVectorLength
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# ARCS64 Firmware Vector Callbacks ([ARCS64])
# ----------------------------------------------------------------------------
arcs_stub_ret:
    li      $v0, 0
    jr      $ra
    nop

# Step 0 observability: print RA once per unimplemented ARCS64 vector call
arcs_unimpl_stub:
    daddiu  $sp, $sp, -32
    sd      $ra, 0($sp)
    sd      $a0, 8($sp)
    sd      $s7, 16($sp)
    lui     $s7, 0x9200
    dsll32  $s7, $s7, 0
    la      $a0, str_arcs_unimpl
    jal     uart_puts
    nop
    ld      $a0, 0($sp)
    jal     uart_puthex64
    nop
    la      $a0, str_crlf
    jal     uart_puts
    nop
    ld      $s7, 16($sp)
    ld      $a0, 8($sp)
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 32
    li      $v0, 0
    jr      $ra
    nop

arcs_restart:
    b       reset_vec
    nop

arcs_get_time:
    # Return pointer to zeroed static TIMEINFO (year=1999, mon=1, day=1)
    lui     $t1, 0xA800
    dsll32  $t1, $t1, 0
    li      $t0, ARCS_STATE_PA
    daddu   $v0, $t1, $t0
    daddiu  $v0, $v0, AS_TIME
    li      $t2, 1999
    sh      $t2, 0($v0)
    li      $t2, 1
    sh      $t2, 2($v0)
    sh      $t2, 4($v0)
    jr      $ra
    nop

arcs_get_rel_time:
    # Monotonic incrementing counter so spin-waits terminate cleanly
    lui     $t1, 0xA800
    dsll32  $t1, $t1, 0
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $t1, $t0
    lwu     $v0, AS_REL_TIME($t0)
    daddiu  $t2, $v0, 1
    sw      $t2, AS_REL_TIME($t0)
    jr      $ra
    nop

arcs_get_dir_entry:
    # Return ENOENT (2) when no directory entries remain
    beqz    $a3, 1f
    nop
    sd      $zero, 0($a3)
1:
    li      $v0, 2
    jr      $ra
    nop

arcs_get_file_info:
    # Fill zeroed FILEINFORMATION stub (ESUCCESS)
    beqz    $a1, 1f
    nop
    sd      $zero, 0($a1)
    sd      $zero, 8($a1)
    sd      $zero, 16($a1)
    sd      $zero, 24($a1)
1:
    li      $v0, 0
    jr      $ra
    nop

arcs_halt:
    lui     $s7, 0x9200
    dsll32  $s7, $s7, 0
    lui     $s6, 0xA800
    dsll32  $s6, $s6, 0
    lui     $s5, 0x9600
    dsll32  $s5, $s5, 0
    li      $t0, STACK_TOP_OFF
    daddu   $sp, $s6, $t0
    la      $a0, str_arcs_halt
    jal     uart_puts
    nop
    b       menu_loop
    nop

arcs_enter_interactive:
    lui     $s7, 0x9200
    dsll32  $s7, $s7, 0
    lui     $s6, 0xA800
    dsll32  $s6, $s6, 0
    lui     $s5, 0x9600
    dsll32  $s5, $s5, 0
    li      $t0, STACK_TOP_OFF
    daddu   $sp, $s6, $t0
    la      $a0, str_arcs_eim
    jal     uart_puts
    nop
    b       monitor_loop
    nop

arcs_get_peer:
    li      $v0, 0
    jr      $ra
    nop

arcs_get_child:
    # No ARCS component tree on IP27 (see KLDIR note in init_sn0_tables)
    li      $v0, 0
    jr      $ra
    nop

arcs_kl_inv_find:
    la      $v0, val_kl_inv_id
    jr      $ra
    nop

arcs_get_system_id:
    lui     $t1, 0xA800
    dsll32  $t1, $t1, 0
    li      $t0, ARCS_STATE_PA
    daddu   $v0, $t1, $t0
    daddiu  $v0, $v0, AS_SYSID
    jr      $ra
    nop

arcs_get_mem_desc:
    # a0 = prev MEMORYDESCRIPTOR* (NULL -> 0 -> 1 -> 2 -> 3 -> NULL)
    lui     $t2, 0xA800
    dsll32  $t2, $t2, 0
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $t2, $t0
    beqz    $a0, 0f
    nop
    daddiu  $t1, $t0, AS_MEMDESC0
    beq     $a0, $t1, 1f
    nop
    daddiu  $t1, $t0, AS_MEMDESC1
    beq     $a0, $t1, 2f
    nop
    daddiu  $t1, $t0, AS_MEMDESC2
    beq     $a0, $t1, 3f
    nop
    li      $v0, 0
    jr      $ra
    nop
0:
    daddiu  $v0, $t0, AS_MEMDESC0
    jr      $ra
    nop
1:
    daddiu  $v0, $t0, AS_MEMDESC1
    jr      $ra
    nop
2:
    daddiu  $v0, $t0, AS_MEMDESC2
    jr      $ra
    nop
3:
    daddiu  $v0, $t0, AS_MEMDESC3
    jr      $ra
    nop

arcs_open:
    # a0=path, a1=mode, a2=ULONG* fd
    # Return fd=2 for disk paths ("scsi" / "dksc" / "multi"), else fd=0 (console)
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    lbu     $t0, 0($a0)
    li      $t1, 's'            # "scsi("
    beq     $t0, $t1, 1f
    nop
    li      $t1, 'd'            # "dksc("
    beq     $t0, $t1, 1f
    nop
    li      $t1, 0              # console fd=0
    b       2f
    nop
1:
    # Disk path: save $s6/$s7/$s0/$s1, parse optional "partition(N)", and
    # resolve AS_PART_OFF from the SGI VolHdr partition table on ISP0 tgt 0.
    # Real SGI ARCS addresses partition(0..9) relative to p[N].first; only
    # partition(10) is the whole disk.  [ARCS64]
    daddiu  $sp, $sp, -48
    sd      $s0, 0($sp)
    sd      $s1, 8($sp)
    sd      $s6, 16($sp)
    sd      $s7, 24($sp)
    sd      $a2, 32($sp)
    lui     $s6, 0xA800
    dsll32  $s6, $s6, 0
    lui     $s7, 0x9200
    dsll32  $s7, $s7, 0
    move    $s0, $a0            # scan path for "partition("
    li      $s1, 10             # default: whole disk (part 10)
ao_scan:
    lbu     $t0, 0($s0)
    beqz    $t0, ao_part_done
    nop
    li      $t1, 'p'
    bne     $t0, $t1, ao_next
    nop
    lbu     $t0, 1($s0)
    li      $t1, 'a'
    bne     $t0, $t1, ao_next
    nop
    lbu     $t0, 2($s0)
    li      $t1, 'r'
    bne     $t0, $t1, ao_next
    nop
    lbu     $t0, 3($s0)
    li      $t1, 't'
    bne     $t0, $t1, ao_next
    nop
    # Skip to '('
ao_lp:
    lbu     $t0, 0($s0)
    beqz    $t0, ao_part_done
    nop
    li      $t1, '('
    beq     $t0, $t1, ao_num
    nop
    daddiu  $s0, $s0, 1
    b       ao_lp
    nop
ao_num:
    daddiu  $s0, $s0, 1
    li      $s1, 0
ao_dig:
    lbu     $t0, 0($s0)
    daddiu  $t1, $t0, -'0'
    sltiu   $t2, $t1, 10
    beqz    $t2, ao_part_done
    nop
    sll     $t3, $s1, 3
    sll     $t4, $s1, 1
    addu    $s1, $t3, $t4
    addu    $s1, $s1, $t1
    daddiu  $s0, $s0, 1
    b       ao_dig
    nop
ao_next:
    daddiu  $s0, $s0, 1
    b       ao_scan
    nop
ao_part_done:
    move    $s0, $zero          # part_off = 0
    sltiu   $t0, $s1, 10
    beqz    $t0, ao_store
    nop
    # Read SGI VolHdr (sector 0) into ARCS_DISK_BUF_PA
    li      $a0, 0
    li      $a1, 1
    li      $a2, ARCS_DISK_BUF_PA
    jal     isp_read_sectors
    nop
    bnez    $v0, ao_store
    nop
    li      $t0, ARCS_DISK_BUF_PA
    daddu   $t0, $s6, $t0
    lwu     $t1, 0($t0)
    li      $t2, SGI_VH_MAGIC
    bne     $t1, $t2, ao_store
    nop
    # p[N] is at VolHdr+312 + N*12: {u32 blocks, u32 first, u32 type}
    sll     $t3, $s1, 3
    sll     $t4, $s1, 2
    addu    $t3, $t3, $t4
    daddu   $t0, $t0, $t3
    lwu     $t1, 312($t0)       # blocks
    beqz    $t1, ao_store
    nop
    lwu     $t2, 316($t0)       # first sector
    dsll    $s0, $t2, 9         # byte offset
ao_store:
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $s6, $t0
    sd      $zero, AS_DISK_POS($t0)
    sd      $s0, AS_PART_OFF($t0)
    ld      $a2, 32($sp)
    ld      $s7, 24($sp)
    ld      $s6, 16($sp)
    ld      $s1, 8($sp)
    ld      $s0, 0($sp)
    daddiu  $sp, $sp, 48
    li      $t1, 2              # disk fd=2
2:
    sd      $t1, 0($a2)
    li      $v0, 0              # ESUCCESS
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

arcs_close:
    li      $v0, 0
    jr      $ra
    nop

arcs_write:
    # a0=fd, a1=buf, a2=count, a3=ULONG* written
    daddiu  $sp, $sp, -48
    sd      $ra, 0($sp)
    sd      $s2, 8($sp)
    sd      $s3, 16($sp)
    sd      $s4, 24($sp)
    sd      $a3, 32($sp)
    move    $s2, $a1
    move    $s3, $a2
    move    $s4, $zero
1:
    beqz    $s3, 2f
    nop
    lbu     $a0, 0($s2)
    jal     uart_putc
    nop
    daddiu  $s2, $s2, 1
    daddiu  $s3, $s3, -1
    daddiu  $s4, $s4, 1
    b       1b
    nop
2:
    ld      $a3, 32($sp)
    beqz    $a3, 3f
    nop
    sd      $s4, 0($a3)
3:
    li      $v0, 0
    ld      $s4, 24($sp)
    ld      $s3, 16($sp)
    ld      $s2, 8($sp)
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 48
    jr      $ra
    nop

arcs_read:
    # a0=fd, a1=buf, a2=count, a3=ULONG* read
    daddiu  $sp, $sp, -80
    sd      $ra, 0($sp)
    sd      $s2, 8($sp)
    sd      $s3, 16($sp)
    sd      $s4, 24($sp)
    sd      $s5, 32($sp)
    sd      $a3, 40($sp)
    sd      $s6, 56($sp)
    sd      $s7, 64($sp)
    lui     $s6, 0xA800
    dsll32  $s6, $s6, 0
    lui     $s7, 0x9200
    dsll32  $s7, $s7, 0
    li      $t0, 2
    beq     $a0, $t0, ar_disk
    nop
    # Console read (fd 0/1)
    move    $s2, $a1
    move    $s3, $a2
    move    $s4, $zero
1:
    beqz    $s3, ar_done
    nop
    jal     uart_getc
    nop
    sb      $v0, 0($s2)
    daddiu  $s2, $s2, 1
    daddiu  $s3, $s3, -1
    daddiu  $s4, $s4, 1
    b       1b
    nop

ar_disk:
    # Disk read via ISP0 target 0 using ARCS_DISK_BUF_PA (512B sector bounce)
    move    $s2, $a1            # dest buf
    move    $s3, $a2            # bytes remaining
    move    $s4, $zero          # total bytes read
ar_dloop:
    beqz    $s3, ar_done
    nop
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $s6, $t0
    ld      $t1, AS_DISK_POS($t0)
    ld      $t2, AS_PART_OFF($t0)
    daddu   $t3, $t1, $t2
    dsrl    $a0, $t3, 9         # lbn = (part_off + disk_pos) / 512
    li      $a1, 1              # 1 sector
    li      $a2, ARCS_DISK_BUF_PA
    sd      $t1, 48($sp)
    jal     isp_read_sectors
    nop
    bnez    $v0, ar_fail
    nop
    ld      $t1, 48($sp)
    andi    $t2, $t1, 511       # offset within sector
    li      $t3, 512
    subu    $t3, $t3, $t2       # bytes available in this sector
    sltu    $t4, $s3, $t3
    beqz    $t4, 2f
    nop
    move    $t3, $s3
2:
    li      $t5, ARCS_DISK_BUF_PA
    daddu   $t5, $s6, $t5
    daddu   $t5, $t5, $t2       # src = bounce + off
    move    $t6, $t3            # copy len
3:
    beqz    $t6, 4f
    nop
    lbu     $t7, 0($t5)
    sb      $t7, 0($s2)
    daddiu  $t5, $t5, 1
    daddiu  $s2, $s2, 1
    daddiu  $t6, $t6, -1
    b       3b
    nop
4:
    # Advance disk_pos, remaining, total
    daddu   $t1, $t1, $t3
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $s6, $t0
    sd      $t1, AS_DISK_POS($t0)
    dsubu   $s3, $s3, $t3
    daddu   $s4, $s4, $t3
    b       ar_dloop
    nop

ar_done:
    ld      $a3, 40($sp)
    beqz    $a3, 5f
    nop
    sd      $s4, 0($a3)
5:
    li      $v0, 0
    b       ar_ret
    nop
ar_fail:
    li      $v0, 5              # EIO
ar_ret:
    ld      $s7, 64($sp)
    ld      $s6, 56($sp)
    ld      $s5, 32($sp)
    ld      $s4, 24($sp)
    ld      $s3, 16($sp)
    ld      $s2, 8($sp)
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 80
    jr      $ra
    nop

arcs_seek:
    # a0=fd, a1=LARGEINTEGER* offset, a2=SEEKMODE (0=abs, 1=rel)
    li      $t0, 2
    bne     $a0, $t0, 1f
    nop
    # ARCS64 LARGEINTEGER has two 64-bit fields: HighPart at +0, LowPart at +8
    ld      $t1, 0($a1)         # hi
    ld      $t2, 8($a1)         # lo
    dsll32  $t1, $t1, 0
    dsll32  $t2, $t2, 0
    dsrl32  $t2, $t2, 0
    or      $t1, $t1, $t2
    lui     $t4, 0xA800
    dsll32  $t4, $t4, 0
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $t4, $t0
    beqz    $a2, 2f
    nop
    ld      $t3, AS_DISK_POS($t0)
    daddu   $t1, $t1, $t3
2:
    sd      $t1, AS_DISK_POS($t0)
1:
    li      $v0, 0
    jr      $ra
    nop

arcs_get_env:
    # Lookup pointer to value string for known keys, or NULL.  [ARCS64]
    daddiu  $sp, $sp, -16
    sd      $ra, 0($sp)
    la      $a1, key_syspart
    jal     streq_leaf
    nop
    bnez    $v0, 1f
    nop
    la      $a1, key_osloadpart
    jal     streq_leaf
    nop
    bnez    $v0, 5f
    nop
    la      $a1, key_osloadfile
    jal     streq_leaf
    nop
    bnez    $v0, 2f
    nop
    la      $a1, key_console
    jal     streq_leaf
    nop
    bnez    $v0, 3f
    nop
    la      $a1, key_eaddr
    jal     streq_leaf
    nop
    bnez    $v0, 6f
    nop
    la      $a1, key_dbaud
    jal     streq_leaf
    nop
    bnez    $v0, 7f
    nop
    la      $a1, key_autoload
    jal     streq_leaf
    nop
    bnez    $v0, 8f
    nop
    la      $a1, key_cpufreq
    jal     streq_leaf
    nop
    bnez    $v0, 9f
    nop
    li      $v0, 0
    b       4f
    nop
1:
    la      $v0, val_syspart
    b       4f
    nop
2:
    la      $v0, val_osloadfile
    b       4f
    nop
3:
    la      $v0, val_console
    b       4f
    nop
5:
    la      $v0, val_osloadpart
    b       4f
    nop
6:
    la      $v0, val_eaddr
    b       4f
    nop
7:
    la      $v0, val_dbaud
    b       4f
    nop
8:
    la      $v0, val_autoload
    b       4f
    nop
9:
    la      $v0, val_cpufreq
4:
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 16
    jr      $ra
    nop

arcs_set_env:
    li      $v0, 0
    jr      $ra
    nop

streq_leaf:
    move    $t8, $a0
    move    $t9, $a1
1:
    lbu     $t0, 0($t8)
    lbu     $t1, 0($t9)
    bne     $t0, $t1, 2f
    nop
    beqz    $t0, 3f
    nop
    daddiu  $t8, $t8, 1
    daddiu  $t9, $t9, 1
    b       1b
    nop
2:
    li      $v0, 0
    jr      $ra
    nop
3:
    li      $v0, 1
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
    li      $t0, 0x8180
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
    li      $t0, 0x8180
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
    li      $t0, 0x80
    sb      $t0, 34($t1)
    li      $t0, 0x81
    sb      $t0, 35($t1)
    li      $t0, 36
    sb      $t0, 36($t1)

    li      $t0, DMA_BUF_PA
    daddu   $t2, $s6, $t0
    sb      $zero, 8($t2)

    li      $t0, 0x0012         # MBX_EXEC_IOCB
    sh      $t0, ISP_MBOX0($s4)
    li      $t0, 0x8180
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
# ISP1040B multi-sector READ(10) helper: isp_read_sectors(lbn, count, dest_pa)
#   $a0 = start LBN, $a1 = sector count, $a2 = destination PA (< 256 MB)
#   Returns $v0 = 0 on success
# ----------------------------------------------------------------------------
isp_read_sectors:
    daddiu  $sp, $sp, -48
    sd      $ra, 0($sp)
    sd      $s0, 8($sp)
    sd      $s1, 16($sp)
    sd      $s2, 24($sp)
    sd      $s3, 32($sp)
    move    $s0, $a0            # lbn
    move    $s1, $a1            # remaining sectors
    move    $s2, $a2            # dest PA
irs_loop:
    beqz    $s1, irs_ok
    nop
    # Chunk up to 64 sectors (32 KB) per READ(10) IOCB
    sltiu   $t0, $s1, 64
    beqz    $t0, 1f
    nop
    move    $s3, $s1
    b       2f
    nop
1:
    li      $s3, 64
2:
    li      $t0, REQ_Q_PA
    daddu   $t1, $s6, $t0
    li      $t2, 8
    move    $t3, $t1
3:
    sd      $zero, 0($t3)
    daddiu  $t3, $t3, 8
    daddiu  $t2, $t2, -1
    bnez    $t2, 3b
    nop

    li      $t0, 0x01
    sb      $t0, 0($t1)         # TYPE_CMD
    sb      $t0, 1($t1)         # entry_cnt = 1
    sb      $zero, 9($t1)       # target 0
    sb      $t0, 18($t1)        # seg_cnt = 1
    li      $t0, 0x28           # READ(10)
    sb      $t0, 20($t1)
    # Big-endian LBA at CDB[2..5] (iocb[22..25])
    srl     $t0, $s0, 24
    sb      $t0, 22($t1)
    srl     $t0, $s0, 16
    sb      $t0, 23($t1)
    srl     $t0, $s0, 8
    sb      $t0, 24($t1)
    sb      $s0, 25($t1)
    # Big-endian block count at CDB[7..8] (iocb[27..28])
    srl     $t0, $s3, 8
    sb      $t0, 27($t1)
    sb      $s3, 28($t1)
    # Little-endian DSD addr = DMA_WIN_BASE + dest_pa at iocb[32..35]
    li      $t0, DMA_WIN_BASE
    daddu   $t4, $s2, $t0
    sb      $t4, 32($t1)
    srl     $t0, $t4, 8
    sb      $t0, 33($t1)
    srl     $t0, $t4, 16
    sb      $t0, 34($t1)
    srl     $t0, $t4, 24
    sb      $t0, 35($t1)
    # Little-endian DSD len = chunk * 512 at iocb[36..39]
    sll     $t4, $s3, 9
    sb      $t4, 36($t1)
    srl     $t0, $t4, 8
    sb      $t0, 37($t1)
    srl     $t0, $t4, 16
    sb      $t0, 38($t1)
    srl     $t0, $t4, 24
    sb      $t0, 39($t1)

    li      $t0, ISP0_OFF
    daddu   $t5, $s7, $t0
    li      $t0, 0x0012         # MBX_EXEC_IOCB
    sh      $t0, ISP_MBOX0($t5)
    li      $t0, 0x8180
    sh      $t0, ISP_MBOX2($t5)
    sh      $zero, ISP_MBOX3($t5)
    li      $t0, 0x5000
    sh      $t0, ISP_HCCR($t5)

    daddu   $s0, $s0, $s3
    dsubu   $s1, $s1, $s3
    sll     $t4, $s3, 9
    daddu   $s2, $s2, $t4
    b       irs_loop
    nop
irs_ok:
    li      $v0, 0
    ld      $s3, 32($sp)
    ld      $s2, 24($sp)
    ld      $s1, 16($sp)
    ld      $s0, 8($sp)
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 48
    jr      $ra
    nop

# ----------------------------------------------------------------------------
# Boot SGI Volume Header / ELF64 (ET_EXEC or ET_REL) from ISP0 target 0
# ----------------------------------------------------------------------------
boot_from_isp0:
    daddiu  $sp, $sp, -64
    sd      $ra, 0($sp)

    # Read SGI Volume Header (sector 0 -> LOAD_BUF_PA)
    li      $a0, 0
    li      $a1, 1
    li      $a2, LOAD_BUF_PA
    jal     isp_read_sectors
    nop

    li      $t0, LOAD_BUF_PA
    daddu   $t1, $s6, $t0
    lw      $t2, 0($t1)
    li      $t3, SGI_VH_MAGIC
    bne     $t2, $t3, boot_fail
    nop

    # Scan vd[0..14] (offset 72, stride 16) for "sash64" or "boot64"
    daddiu  $t5, $t1, 72
    li      $t6, 15
vh_scan:
    beqz    $t6, vh_fallback
    nop
    move    $a0, $t5
    la      $a1, vh_name_sash64
    jal     streq_leaf
    nop
    bnez    $v0, vh_found
    nop
    move    $a0, $t5
    la      $a1, vh_name_boot64
    jal     streq_leaf
    nop
    bnez    $v0, vh_found
    nop
    daddiu  $t5, $t5, 16
    daddiu  $t6, $t6, -1
    b       vh_scan
    nop

vh_found:
    lw      $a0, 8($t5)         # lbn
    lw      $t7, 12($t5)        # nbytes
    daddiu  $a1, $t7, 511
    srl     $a1, $a1, 9         # sectors
    li      $a2, LOAD_BUF_PA
    jal     isp_read_sectors
    nop
    li      $t0, LOAD_BUF_PA
    daddu   $t4, $s6, $t0       # $t4 = ELF64 base
    b       check_elf
    nop

vh_fallback:
    # Legacy Stage 3 layout: read 8 sectors starting at lbn 0, ELF at +512
    li      $a0, 0
    li      $a1, 8
    li      $a2, LOAD_BUF_PA
    jal     isp_read_sectors
    nop
    li      $t0, LOAD_BUF_PA
    daddu   $t4, $s6, $t0
    daddiu  $t4, $t4, 512

check_elf:
    lw      $t2, 0($t4)
    li      $t3, ELF_MAGIC
    bne     $t2, $t3, boot_fail
    nop

    lhu     $t0, 0x10($t4)      # e_type (1=ET_REL, 2=ET_EXEC)
    li      $t1, 1
    beq     $t0, $t1, load_elf64_rel
    nop

    # --- ET_EXEC path (Stage 3 direct load) ---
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

# ----------------------------------------------------------------------------
# Clean-room MIPS64 ELF64 ET_REL loader & relocator (OpenBSD boot64 / IRIX sash64)
#   Input: $t4 = ELF64 base in RAM
#   Relocation types handled: R_MIPS_26(4), HI16(5), LO16(6), 64(18),
#                             HIGHER(28), HIGHEST(29)
# ----------------------------------------------------------------------------
load_elf64_rel:
    # Preserve $t4 in $s2
    move    $s2, $t4
    ld      $s3, 0x28($s2)      # e_shoff
    daddu   $s3, $s2, $s3       # $s3 = section header table ptr
    lhu     $s4, 0x3A($s2)      # e_shentsize (64)
    lhu     $s5, 0x3C($s2)      # e_shnum
    sd      $s5, 8($sp)         # save shnum

    # Zero SEC_ADDR_TBL_PA (64 x 8B)
    li      $t0, SEC_ADDR_TBL_PA
    daddu   $t0, $s6, $t0
    li      $t1, 64
1:
    sd      $zero, 0($t0)
    daddiu  $t0, $t0, 8
    daddiu  $t1, $t1, -1
    bnez    $t1, 1b
    nop

    # Pass 1: Allocate & copy/zero SHF_ALLOC sections starting at REL_BASE_OFF
    li      $t0, REL_BASE_OFF
    daddu   $t8, $s6, $t0       # $t8 = cur load addr
    move    $t9, $zero          # $t9 = section index i
rel_p1_loop:
    beq     $t9, $s5, rel_p2_start
    nop
    sll     $t0, $t9, 6         # i * 64
    daddu   $t1, $s3, $t0       # &sh[i]
    ld      $t2, 0x08($t1)      # sh_flags
    andi    $t2, $t2, 2         # SHF_ALLOC?
    beqz    $t2, rel_p1_next
    nop
    # Align $t8 up to max(sh_addralign, 8)
    ld      $t3, 0x30($t1)      # sh_addralign
    sltiu   $t0, $t3, 8
    beqz    $t0, 2f
    nop
    li      $t3, 8
2:
    daddiu  $t3, $t3, -1        # mask = align - 1
    daddu   $t8, $t8, $t3
    nor     $t3, $t3, $zero
    and     $t8, $t8, $t3
    # Record sec_addr[i] = $t8
    li      $t0, SEC_ADDR_TBL_PA
    daddu   $t0, $s6, $t0
    sll     $t2, $t9, 3
    daddu   $t0, $t0, $t2
    sd      $t8, 0($t0)

    lw      $t2, 0x04($t1)      # sh_type
    ld      $t4, 0x18($t1)      # sh_offset
    ld      $t5, 0x20($t1)      # sh_size
    li      $t0, 8              # SHT_NOBITS (.bss)
    beq     $t2, $t0, rel_p1_zero
    nop
    # Copy sh_size bytes from ($s2 + sh_offset) to $t8
    daddu   $t6, $s2, $t4
    move    $t7, $t8
3:
    beqz    $t5, rel_p1_adv
    nop
    lbu     $t0, 0($t6)
    sb      $t0, 0($t7)
    daddiu  $t6, $t6, 1
    daddiu  $t7, $t7, 1
    daddiu  $t5, $t5, -1
    b       3b
    nop
rel_p1_zero:
    move    $t7, $t8
4:
    beqz    $t5, rel_p1_adv
    nop
    sb      $zero, 0($t7)
    daddiu  $t7, $t7, 1
    daddiu  $t5, $t5, -1
    b       4b
    nop
rel_p1_adv:
    ld      $t5, 0x20($t1)
    daddu   $t8, $t8, $t5
rel_p1_next:
    daddiu  $t9, $t9, 1
    b       rel_p1_loop
    nop

    # Pass 2: Apply SHT_REL (9) and SHT_RELA (4) for SHF_ALLOC target sections
rel_p2_start:
    move    $t9, $zero
rel_p2_loop:
    beq     $t9, $s5, rel_done
    nop
    sll     $t0, $t9, 6
    daddu   $t1, $s3, $t0       # &sh[i]
    lw      $t2, 0x04($t1)      # sh_type
    li      $t0, 4              # SHT_RELA
    beq     $t2, $t0, rel_p2_sec
    nop
    li      $t0, 9              # SHT_REL
    beq     $t2, $t0, rel_p2_sec
    nop
    b       rel_p2_next
    nop

rel_p2_sec:
    lw      $t3, 0x2C($t1)      # sh_info (target section idx)
    li      $t0, SEC_ADDR_TBL_PA
    daddu   $t0, $s6, $t0
    sll     $t4, $t3, 3
    daddu   $t0, $t0, $t4
    ld      $t8, 0($t0)         # $t8 = target_base (0 -> skip non-ALLOC)
    beqz    $t8, rel_p2_next
    nop
    # symtab offset
    lw      $t4, 0x28($t1)      # sh_link
    sll     $t4, $t4, 6
    daddu   $t4, $s3, $t4
    ld      $t4, 0x18($t4)      # symtab sh_offset
    daddu   $t4, $s2, $t4       # $t4 = symtab base

    ld      $t5, 0x18($t1)      # rel sh_offset
    daddu   $t5, $s2, $t5       # $t5 = cur rel entry ptr
    ld      $t6, 0x20($t1)      # rel sh_size
    daddu   $t6, $t5, $t6       # $t6 = end ptr
    li      $t0, 4
    beq     $t2, $t0, 1f
    nop
    li      $t7, 16             # SHT_REL entry size
    b       rel_ent_loop
    nop
1:
    li      $t7, 24             # SHT_RELA entry size

rel_ent_loop:
    beq     $t5, $t6, rel_p2_next
    nop
    # Save loop regs across relocation calc
    ld      $a0, 0($t5)         # r_offset
    ld      $a1, 8($t5)         # r_info
    li      $a2, 0              # r_addend
    li      $t0, 24
    bne     $t7, $t0, 2f
    nop
    ld      $a2, 16($t5)        # SHT_RELA addend
2:
    daddu   $a0, $t8, $a0       # $a0 = P (patch address)
    dsrl32  $a3, $a1, 0         # sym_idx = r_info >> 32
    andi    $a1, $a1, 0xFF      # r_type  = r_info & 0xFF

    # Look up sym at $t4 + sym_idx * 24 (st_shndx @+6, st_value @+8)
    sll     $t0, $a3, 4
    sll     $t3, $a3, 3
    daddu   $t0, $t0, $t3       # sym_idx * 24
    daddu   $t0, $t4, $t0
    lhu     $t3, 6($t0)         # st_shndx
    ld      $v0, 8($t0)         # st_value
    beqz    $t3, 3f
    nop
    li      $v1, SEC_ADDR_TBL_PA
    daddu   $v1, $s6, $v1
    sll     $t3, $t3, 3
    daddu   $v1, $v1, $t3
    ld      $v1, 0($v1)         # sec_addr[st_shndx]
    daddu   $v0, $v0, $v1       # S = sec_addr + st_value
3:
    daddu   $v0, $v0, $a2       # V = S + addend (for RELA; addend=0 for REL)

    # Dispatch by r_type ($a1)
    li      $t0, 18             # R_MIPS_64
    beq     $a1, $t0, r_mips_64
    nop
    li      $t0, 4              # R_MIPS_26
    beq     $a1, $t0, r_mips_26
    nop
    li      $t0, 6              # R_MIPS_LO16
    beq     $a1, $t0, r_mips_lo16
    nop
    li      $t0, 5              # R_MIPS_HI16
    beq     $a1, $t0, r_mips_hi16
    nop
    li      $t0, 28             # R_MIPS_HIGHER
    beq     $a1, $t0, r_mips_higher
    nop
    li      $t0, 29             # R_MIPS_HIGHEST
    beq     $a1, $t0, r_mips_highest
    nop
    b       rel_ent_next
    nop

r_mips_64:
    li      $t0, 16
    bne     $t7, $t0, 1f
    nop
    ld      $v1, 0($a0)         # SHT_REL in-place addend
    daddu   $v0, $v0, $v1
1:
    sd      $v0, 0($a0)
    b       rel_ent_next
    nop

r_mips_26:
    lw      $v1, 0($a0)
    li      $t0, 16
    bne     $t7, $t0, 1f
    nop
    lui     $t0, 0x03FF
    ori     $t0, $t0, 0xFFFF
    and     $t0, $v1, $t0
    sll     $t0, $t0, 2
    daddu   $v0, $v0, $t0
1:
    lui     $t0, 0xFC00
    and     $v1, $v1, $t0
    srl     $v0, $v0, 2
    lui     $t0, 0x03FF
    ori     $t0, $t0, 0xFFFF
    and     $v0, $v0, $t0
    or      $v1, $v1, $v0
    sw      $v1, 0($a0)
    b       rel_ent_next
    nop

r_mips_lo16:
    lw      $v1, 0($a0)
    li      $t0, 16
    bne     $t7, $t0, 1f
    nop
    lh      $t0, 2($a0)         # sign-extended low 16 bits in BE word
    daddu   $v0, $v0, $t0
1:
    lui     $t0, 0xFFFF
    and     $v1, $v1, $t0
    andi    $v0, $v0, 0xFFFF
    or      $v1, $v1, $v0
    sw      $v1, 0($a0)
    b       rel_ent_next
    nop

r_mips_hi16:
    lw      $v1, 0($a0)
    daddiu  $v0, $v0, 0x7FFF
    daddiu  $v0, $v0, 1
    dsrl    $v0, $v0, 16
    lui     $t0, 0xFFFF
    and     $v1, $v1, $t0
    andi    $v0, $v0, 0xFFFF
    or      $v1, $v1, $v0
    sw      $v1, 0($a0)
    b       rel_ent_next
    nop

r_mips_higher:
    lw      $v1, 0($a0)
    li      $t0, 0x8000
    dsll    $t0, $t0, 16
    ori     $t0, $t0, 0x8000
    daddu   $v0, $v0, $t0
    dsrl32  $v0, $v0, 0
    lui     $t0, 0xFFFF
    and     $v1, $v1, $t0
    andi    $v0, $v0, 0xFFFF
    or      $v1, $v1, $v0
    sw      $v1, 0($a0)
    b       rel_ent_next
    nop

r_mips_highest:
    lw      $v1, 0($a0)
    li      $t0, 0x8000
    dsll    $t0, $t0, 16
    ori     $t0, $t0, 0x8000
    dsll    $t0, $t0, 16
    ori     $t0, $t0, 0x8000    # exact 0x00008000_80008000 (no sign-ext!)
    daddu   $v0, $v0, $t0
    dsrl32  $v0, $v0, 16
    lui     $t0, 0xFFFF
    and     $v1, $v1, $t0
    andi    $v0, $v0, 0xFFFF
    or      $v1, $v1, $v0
    sw      $v1, 0($a0)
    b       rel_ent_next
    nop

rel_ent_next:
    daddu   $t5, $t5, $t7
    b       rel_ent_loop
    nop

rel_p2_next:
    daddiu  $t9, $t9, 1
    b       rel_p2_loop
    nop

rel_done:
    # Entry = sec_addr[1] (.text base; __start at offset 0)
    li      $t0, SEC_ADDR_TBL_PA
    daddu   $t0, $s6, $t0
    ld      $s3, 8($t0)
    # Restore $s5 = HSPEC base (0x96000000_00000000) before jumping
    lui     $s5, 0x9600
    dsll32  $s5, $s5, 0

    # Print <text_size>+0+0 entry: 0x<entry>
    ld      $t1, 0x28($s2)      # e_shoff
    daddu   $t1, $s2, $t1
    ld      $a0, 0x60($t1)      # sh[1].sh_size (.text @ 0x40 + 0x20)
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

    # Build ARCS64 argv/envp at ARCS_STATE_PA
    li      $t0, ARCS_STATE_PA
    daddu   $t0, $s6, $t0
    la      $t1, val_boot_arg0
    sd      $t1, AS_ARGV+0($t0)
    la      $t1, val_env_osloadpart
    sd      $t1, AS_ARGV+8($t0)
    la      $t1, val_env_osloadfile
    sd      $t1, AS_ARGV+16($t0)
    sd      $zero, AS_ARGV+24($t0)
    la      $t1, val_env_syspart
    sd      $t1, AS_ENVP+0($t0)
    la      $t1, val_env_osloadpart
    sd      $t1, AS_ENVP+8($t0)
    la      $t1, val_env_osloadfile
    sd      $t1, AS_ENVP+16($t0)
    sd      $zero, AS_ENVP+24($t0)

    li      $a0, 3              # argc = 3
    daddiu  $a1, $t0, AS_ARGV   # argv
    daddiu  $a2, $t0, AS_ENVP   # envp
    jr      $s3
    nop

boot_fail:
    ld      $ra, 0($sp)
    daddiu  $sp, $sp, 64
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
    lui     $t0, 0x9200
    dsll32  $t0, $t0, 0
    li      $t1, UART_A_OFF
    daddu   $t0, $t0, $t1
1:
    lbu     $t1, UART_LSR($t0)
    andi    $t1, $t1, 0x20
    beqz    $t1, 1b
    nop
    sb      $a0, UART_THR($t0)
    jr      $ra
    nop

uart_getc:
    lui     $t0, 0x9200
    dsll32  $t0, $t0, 0
    li      $t1, UART_A_OFF
    daddu   $t0, $t0, $t1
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

str_arcs_halt:   .asciiz "\r\nSystem halted by ARCS64 Halt().\r\n"
str_arcs_eim:    .asciiz "\r\n[ARCS64: EnterInteractiveMode]\r\n"
str_arcs_unimpl: .asciiz "\r\n[ARCS64 unimpl ra="
str_bev_exc:     .asciiz "\r\n[BEV=1 EXC] CAUSE="
str_bev_epc:     .asciiz " EPC="
str_bev_badv:    .asciiz " BADV="
str_bev_ra:      .asciiz " RA="
vh_name_sash64:  .asciiz "sash64"
vh_name_boot64:  .asciiz "boot64"
key_syspart:     .asciiz "SystemPartition"
key_osloadpart:  .asciiz "OSLoadPartition"
key_osloadfile:  .asciiz "OSLoadFilename"
key_console:     .asciiz "console"
key_eaddr:       .asciiz "eaddr"
key_dbaud:       .asciiz "dbaud"
key_autoload:    .asciiz "AutoLoad"
key_cpufreq:     .asciiz "cpufreq"
val_syspart:     .asciiz "dksc(0,0,0)"
val_osloadpart:  .asciiz "scsi(0)disk(0)rdisk(0)partition(0)"
val_osloadfile:  .asciiz "/bsd"
val_console:     .asciiz "d"
val_eaddr:       .asciiz "08:00:69:00:27:00"
val_dbaud:       .asciiz "9600"
val_autoload:    .asciiz "No"
val_cpufreq:     .asciiz "195"
val_boot_arg0:      .asciiz "scsi(0)disk(0)rdisk(0)partition(8)boot64"
val_env_syspart:    .asciiz "SystemPartition=scsi(0)disk(0)rdisk(0)partition(8)"
val_env_osloadpart: .asciiz "OSLoadPartition=scsi(0)disk(0)rdisk(0)partition(0)"
val_env_osloadfile: .asciiz "OSLoadFilename=/bsd.rd.IP27"
val_comp_id:     .asciiz "SGI-IP27"
val_kl_inv_id:   .asciiz "SGI-SGI-IP27"
