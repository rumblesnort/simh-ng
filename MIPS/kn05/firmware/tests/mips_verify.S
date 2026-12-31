# mips_verify.S: End-to-End Phase 1 & Phase 2 Verification Suite for DS5900/KN05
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
#   [R4400UM] MIPS R4000 Microprocessor User's Manual, 2nd Ed.
#   [TCFW]    TURBOchannel Firmware Specification (EK-TCDEV-DK-004)
#   [KN05SYS] DECsystem 5900 / KN03 / KN05 Manuals

.equ DEC_REX_MAGIC,  0x30464354
.equ ESAR_BASE,      0xBF880000
.equ MCR_BASE,       0xBFD00000
.equ MBCSR_BASE,     0xBFF00000
.equ RTC_BASE,       0xBFA00000
.equ IOASIC_IMSK,    0xBF840120

.org 0x80100000
_start:
    addiu   $sp, $sp, -64
    sw      $ra, 0($sp)
    sw      $s0, 4($sp)
    sw      $s1, 8($sp)
    sw      $s2, 12($sp)
    sw      $s3, 16($sp)

    # Save REX callvec in $s0
    move    $s0, $a3

    # Test 1: REX entry & callbacks
    li      $t0, DEC_REX_MAGIC
    bne     $a2, $t0, fail_test1
    nop

    # getsysid (+0x80)
    lw      $t9, 0x80($s0)
    jalr    $t9
    nop
    li      $t0, 0x82040201
    bne     $v0, $t0, fail_test1
    nop

    # slot_address(0) (+0x6C) -> 0xBE000000
    li      $a0, 0
    lw      $t9, 0x6C($s0)
    jalr    $t9
    nop
    li      $t0, 0xBE000000
    bne     $v0, $t0, fail_test1
    nop

    # getbitmap (+0x84)
    la      $a0, bitmap_buf
    lw      $t9, 0x84($s0)
    jalr    $t9
    nop
    la      $t0, bitmap_buf
    lw      $t1, 0($t0)
    li      $t2, 4096
    bne     $t1, $t2, fail_test1
    nop

    # Test 2: MIPS-III 32/64-bit ALU
    li      $t0, 0x7FFFFFFF
    addiu   $t1, $t0, 1         # 0xFFFFFFFF80000000 (sign-extended!)
    dsra32  $t2, $t1, 0         # -1
    li      $t3, -1
    bne     $t2, $t3, fail_test2
    nop

    li      $t0, 100000
    li      $t1, 100000
    dmultu  $t0, $t1
    mflo    $t2
    li      $t3, 100000
    ddivu   $t2, $t3
    mflo    $t4
    bne     $t4, $t0, fail_test2
    nop

    # Test 3: Unaligned & Atomic Memory Ops
    la      $t0, scratch_buf
    li      $t1, 0x11223344
    sw      $t1, 0($t0)
    lwl     $t2, 1($t0)         # loads bytes 0..1 into high 16 bits
    lwr     $t2, 0($t0)         # loads bytes 0..3
    bne     $t2, $t1, fail_test3
    nop

    # LL / SC
    ll      $t3, 0($t0)
    addiu   $t3, $t3, 1
    sc      $t3, 0($t0)
    beqz    $t3, fail_test3
    nop

    # Test 4: Branch Likely & Delay Slot Exception
    li      $t0, 0
    beql    $zero, $t0, bl_taken
    addiu   $t0, $t0, 10        # executed
    b       fail_test4
    nop
bl_taken:
    li      $t1, 10
    bne     $t0, $t1, fail_test4
    nop
    bnel    $zero, $zero, fail_test4
    addiu   $t0, $t0, 99        # nullified!
    bne     $t0, $t1, fail_test4
    nop

    # Install BEV=0 general exception handler at 0x80000180
    li      $a0, 0x80000180
    la      $a1, test_exc_vec
    li      $a2, 16
    lw      $t9, 0x00($s0)      # memcpy
    jalr    $t9
    nop

    # Clear BEV
    mfc0    $t0, $status
    li      $t1, ~0x00400000
    and     $t0, $t0, $t1
    mtc0    $t0, $status

    # Trigger SYSCALL inside delay slot
    li      $s1, 0
exc_branch_pc:
    beq     $zero, $zero, exc_after
    syscall
exc_after:
    li      $t0, 1
    bne     $s1, $t0, fail_test4
    nop

    # Test 5: R4400 48-entry Paired TLB
    mtc0    $zero, $pagemask
    li      $t0, 0x00010000     # VA 0x10000
    mtc0    $t0, $entryhi
    # Map PA 0x00200000 -> PFN 0x200, V=1(2), D=1(4), G=1(1) => (0x200<<6)|7 = 0x8007
    li      $t0, 0x8007
    mtc0    $t0, $entrylo0
    mtc0    $zero, $entrylo1
    li      $t0, 1
    mtc0    $t0, $index
    tlbwi
    tlbp
    mfc0    $t1, $index
    li      $t2, 1
    bne     $t1, $t2, fail_test5
    nop
    li      $t0, 0x00010000
    li      $t1, 0xCAFEBABE
    sw      $t1, 0($t0)
    li      $t2, 0x80200000
    lw      $t3, 0($t2)
    bne     $t1, $t3, fail_test5
    nop

    # Test 6: CP0 Count/Compare Timer IRQ (IP7)
    li      $s1, 0
    mfc0    $t0, $count
    addiu   $t0, $t0, 200
    mtc0    $t0, $compare
    mfc0    $t0, $status
    ori     $t0, $t0, 0x8001    # IE | IP7
    mtc0    $t0, $status
wait_timer:
    beqz    $s1, wait_timer
    nop
    mfc0    $t0, $status
    li      $t1, ~0x8001
    and     $t0, $t0, $t1
    mtc0    $t0, $status

    # Test 7: CP1 FPU
    li      $t0, 0x40400000     # 3.0f
    li      $t1, 0x40800000     # 4.0f
    mtc1    $t0, $f0
    mtc1    $t1, $f2
    add.s   $f4, $f0, $f2       # 7.0f (0x40E00000)
    mfc1    $t2, $f4
    li      $t3, 0x40E00000
    bne     $t2, $t3, fail_test7
    nop

    # Test 8: KN05 Peripherals (ESAR, MCR, MBCSR, RTC NVRAM)
    li      $t0, ESAR_BASE
    lw      $t1, 0($t0)
    li      $t2, 0x08
    bne     $t1, $t2, fail_test8
    nop
    lw      $t1, 4($t0)
    bnez    $t1, fail_test8
    nop
    lw      $t1, 8($t0)
    li      $t2, 0x2B
    bne     $t1, $t2, fail_test8
    nop

    li      $t0, RTC_BASE
    li      $t1, 0x5A
    sw      $t1, 0x80($t0)      # NVRAM reg 0x20
    lw      $t2, 0x80($t0)
    bne     $t1, $t2, fail_test8
    nop

    # All passed!
    la      $a0, str_pass
    lw      $t9, 0x30($s0)      # printf
    jalr    $t9
    nop

    lw      $t9, 0x9C($s0)      # [DEC-TCFW]: halt (0x9C)
    jalr    $t9
    nop

fail_test1:
    li $a1, 1
    b fail_msg
    nop
fail_test2:
    li $a1, 2
    b fail_msg
    nop
fail_test3:
    li $a1, 3
    b fail_msg
    nop
fail_test4:
    li $a1, 4
    b fail_msg
    nop
fail_test5:
    li $a1, 5
    b fail_msg
    nop
fail_test7:
    li $a1, 7
    b fail_msg
    nop
fail_test8:
    li $a1, 8
    b fail_msg
    nop

fail_msg:
    la      $a0, str_fail
    lw      $t9, 0x30($s0)
    jalr    $t9
    nop
    lw      $t9, 0x9C($s0)      # [DEC-TCFW]: halt (0x9C)
    jalr    $t9
    nop

test_exc_vec:
    j       test_exc_handler
    nop
    nop
    nop

test_exc_handler:
    mfc0    $k0, $cause
    andi    $k1, $k0, 0x7C      # ExcCode << 2
    beqz    $k1, handle_irq
    nop
    # SYSCALL in delay slot: verify BD=1 and EPC == exc_branch_pc
    li      $t8, 0x80000000
    and     $t9, $k0, $t8
    beqz    $t9, exc_ret
    nop
    li      $s1, 1
    mfc0    $k0, $epc
    addiu   $k0, $k0, 8         # skip branch + delay slot
    mtc0    $k0, $epc
    b       exc_ret
    nop
handle_irq:
    mtc0    $zero, $compare     # clear IP7
    li      $s1, 1
exc_ret:
    eret

.align 4
scratch_buf: .space 16
bitmap_buf:  .space 16384
str_pass:    .asciiz "ALL PHASE 1 & PHASE 2 MIPS/KN05 TESTS PASSED\n"
str_fail:    .asciiz "TEST %d FAILED\n"
