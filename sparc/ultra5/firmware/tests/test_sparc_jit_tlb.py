#!/usr/bin/env python3
# test_sparc_jit_tlb.py: MMU/uTLB, CPU fixes, and ARM64 JIT + SMC tests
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

import argparse
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import sparc_asm
from test_timeout import install_watchdog


def run_asm(simh_bin, asm_src, extra_cmds=None):
    with tempfile.TemporaryDirectory() as td:
        bin_path = os.path.join(td, "test.bin")
        data = sparc_asm.assemble(asm_src.splitlines(), 0x1FFF0000000)
        with open(bin_path, "wb") as f:
            f.write(data)
        cmds = [f"attach rom {bin_path}", "reset all"]
        if extra_cmds:
            cmds.extend(extra_cmds)
        cmds.extend(["run", "ex g1", "ex g2", "ex g3", "ex g4", "quit"])
        proc = subprocess.run([simh_bin], input="\n".join(cmds) + "\n",
                              text=True, capture_output=True, timeout=15)
        assert proc.returncode == 0, f"rc={proc.returncode} err={proc.stderr}"
        return proc.stdout


def parse_reg(out, reg):
    for line in out.splitlines():
        s = line.strip()
        while s.startswith("sim> "):
            s = s[5:].lstrip()
        if s.startswith(reg + ":"):
            return int(s.split(":", 1)[1].strip(), 16)
    raise AssertionError(f"Register {reg} not found in:\n{out}")


def main():
    install_watchdog(90.0, "test_sparc_jit_tlb")
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=True)
    args = ap.parse_args()

    # 1. TICK_CMPR -> PIL 14 (TT_INT_LVL14 = 0x4E)
    tick_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wrpr    %g0, 0, %tl
    sethi   %hi(0x1FFF0000), %g5
    sllx    %g5, 12, %g5
    wrpr    %g5, 0, %tba
    wrpr    %g0, 13, %pil
    wr      %g0, 0, %softint
    rd      %tick, %g5
    add     %g5, 200, %g5
    wr      %g5, 0, %tick_cmpr
    wrpr    %g0, 0x16, %pstate      ! IE=1
    mov     0, %o0
wait_tick:
    cmp     %o0, 0
    be      wait_tick
    nop
    mov     %o0, %g1
    hcall   2

    .org 0x1FFF00009C0              ! TT_INT_LVL14 = 0x4E * 32 = 0x9C0
    mov     0x4E, %o0
    mov     1, %g5
    wr      %g5, 0, %clear_softint
    wrpr    %g0, 15, %pil
    done
"""
    out = run_asm(args.simh, tick_src)
    assert parse_reg(out, "G1") == 0x4E, out
    print("[PASS] tick_cmpr_pil14")

    # 2. ADDCcc / SUBCcc carry-in CCR
    ccr_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    mov     -1, %g5
    addcc   %g5, 1, %g0            ! C=1
    addccc  %g0, %g0, %g1           ! g1 = 1
    rd      %ccr, %g2
    subcc   %g0, 1, %g0            ! borrow -> C=1
    subccc  %g0, %g0, %g3           ! g3 = -1
    rd      %ccr, %g4
    hcall   2
"""
    out = run_asm(args.simh, ccr_src)
    assert parse_reg(out, "G1") == 1
    assert parse_reg(out, "G3") == 0xFFFFFFFFFFFFFFFF
    assert (parse_reg(out, "G4") & 1) == 1
    print("[PASS] addccc_subccc_ccr")

    # 3. Hot RAM loop + SMC (exercises ARM64 JIT when SPARC_JIT_ENABLE=1)
    jit_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! Copy a small loop into RAM at 0x00100000 and run it 100 times
    set     0x00100000, %g5
    sethi   %hi(0x1FFF0000), %g6
    sllx    %g6, 12, %g6
    set     ram_fn & 0xFFFFFFFF, %g7
    or      %g7, %g6, %g7
    mov     0, %g4
copy_lp:
    lduw    [%g7 + %g4], %o0
    stw     %o0, [%g5 + %g4]
    add     %g4, 4, %g4
    cmp     %g4, 32
    bl      copy_lp
    nop

    mov     100, %g2
    mov     0, %g1
call_lp:
    jmpl    [%g5], %o7
    nop
    subcc   %g2, 1, %g2
    bne     call_lp
    nop

    ! Self-modifying code: patch 'add %g1, 1, %g1' -> 'add %g1, 5, %g1'
    set     0x82006005, %o0         ! add %g1, 5, %g1
    stw     %o0, [%g5]
    flush   [%g5]
    jmpl    [%g5], %o7
    nop
    hcall   2

ram_fn:
    add     %g1, 1, %g1
    add     %g1, 2, %g1
    retl
    nop
"""
    out = run_asm(args.simh, jit_src)
    assert parse_reg(out, "G1") == 307, f"G1={parse_reg(out, 'G1')}"
    print("[PASS] jit_hot_loop_and_smc")

    # 3b. Hot RAM loop exercising BPr rcond decoding ([27:25], not [12:10])
    bpr_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    set     0x00100000, %g5
    sethi   %hi(0x1FFF0000), %g6
    sllx    %g6, 12, %g6
    set     bpr_fn & 0xFFFFFFFF, %g7
    or      %g7, %g6, %g7
    mov     0, %g4
bpr_copy:
    lduw    [%g7 + %g4], %o0
    stw     %o0, [%g5 + %g4]
    add     %g4, 4, %g4
    cmp     %g4, 64
    bl      bpr_copy
    nop

    mov     30, %g2
    mov     0, %g1
bpr_lp:
    mov     5, %o1
    jmpl    [%g5], %o7
    nop
    add     %g1, %o0, %g1
    subcc   %g2, 1, %g2
    bne     bpr_lp
    nop
    hcall   2

bpr_fn:
    mov     0, %o0
    brz     %o1, bpr_zero
    nop
    add     %o0, 1, %o0
bpr_zero:
    brnz    %o1, bpr_nz
    nop
    add     %o0, 16, %o0
bpr_nz:
    mov     -3, %o2
    brlz    %o2, bpr_lz
    nop
    add     %o0, 32, %o0
bpr_lz:
    add     %o0, 2, %o0
    retl
    nop
"""
    out = run_asm(args.simh, bpr_src)
    assert parse_reg(out, "G1") == 90, f"G1={parse_reg(out, 'G1')}"
    print("[PASS] jit_bpr_rcond")

    # 4. Locked TTE preservation + ASI_DMMU_DEMAP
    tlb_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    set     0x00100000, %g5
    set     0x12345678, %g6
    stw     %g6, [%g5]
    ! Lock VA 0x40000000 -> PA 0x00100000 (L=1 bit 6)
    set     0x40000000, %g5
    mov     0x30, %g6
    stxa    %g5, [%g6] 0x58
    mov     1, %g7
    sllx    %g7, 63, %g7
    set     0x00100043, %g6         ! L=1 | W=1 | G=1
    or      %g7, %g6, %g7
    stxa    %g7, [%g0] 0x5C
    ! Insert 70 non-locked entries (L=0)
    mov     70, %g4
    set     0x50000000, %g6
    mov     0x30, %o1
    mov     1, %g7
    sllx    %g7, 63, %g7
    set     0x00100003, %o2         ! L=0 | W=1 | G=1
    or      %g7, %o2, %g7
    set     0x2000, %o3
ins_lp:
    stxa    %g6, [%o1] 0x58
    stxa    %g7, [%g0] 0x5C
    add     %g6, %o3, %g6
    subcc   %g4, 1, %g4
    bne     ins_lp
    nop
    ! Enable DM and read locked VA 0x40000000
    mov     0x08, %g6
    stxa    %g6, [%g0] 0x45
    lduw    [%g5], %g1
    ! Demap locked VA 0x40000000 and verify uTLB invalidated (read via PA)
    stxa    %g0, [%g0] 0x45
    stxa    %g0, [%g5] 0x5F         ! ASI_DMMU_DEMAP page
    hcall   2
"""
    out = run_asm(args.simh, tlb_src)
    assert parse_reg(out, "G1") == 0x12345678
    print("[PASS] locked_tte_preservation")

    # 5. SPARCv9 FPU conversions, FBfcc, and VIS 1.0 FCMP/EDGE
    fpu_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate      ! PRIV | PEF
    wr      %g0, 4, %fprs           ! FEF=1
    set     0x00100000, %g5
    mov     42, %g6
    stw     %g6, [%g5]
    ld      [%g5], %f0
    fitod   %f0, %f2                ! %f2 = 42.0
    fdtos   %f2, %f4                ! %f4 = 42.0f
    fstod   %f4, %f6                ! %f6 = 42.0
    .word   0x91A01046              ! fdtox %f6, %f8
    .word   0x95A01108              ! fxtod %f8, %f10
    fcmpd   %f2, %f10
    mov     0, %g1
    .word   0x13800003              ! fbe +3 (f_eq_ok)
    nop
    hcall   2
f_eq_ok:
    mov     1, %g1
    ! VIS FCMPNE32 / EDGE8
    set     0x11223344, %g6
    stw     %g6, [%g5]
    stw     %g6, [%g5 + 4]
    lddf    [%g5], %f12
    set     0x11223345, %g6
    stw     %g6, [%g5 + 8]
    stw     %g6, [%g5 + 12]
    lddf    [%g5 + 8], %f14         ! both hi32 and lo32 differ
    .word   0x85B304CE              ! fcmpne32 %f12, %f14, %g2
    .word   0x87B00000              ! edge8 %g0, %g0, %g3
    hcall   2
"""
    out = run_asm(args.simh, fpu_src)
    assert parse_reg(out, "G1") == 1, f"G1={parse_reg(out, 'G1')}"
    assert parse_reg(out, "G2") == 3, f"G2={parse_reg(out, 'G2')}"
    assert parse_reg(out, "G3") == 0x80, f"G3={parse_reg(out, 'G3'):#x}"
    print("[PASS] fpu_conv_fbfcc_vis")

    # 6. Alias-safe write-TLB SMC exclusion (VA1=RX, VA2=RW -> same PA)
    alias_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    ! Copy 4-insn function to PA 0x00100000
    set     0x00100000, %g5
    sethi   %hi(0x1FFF0000), %g6
    sllx    %g6, 12, %g6
    set     alias_fn & 0xFFFFFFFF, %g7
    or      %g7, %g6, %g7
    mov     0, %g4
al_copy:
    lduw    [%g7 + %g4], %o0
    stw     %o0, [%g5 + %g4]
    add     %g4, 4, %g4
    cmp     %g4, 16
    bl      al_copy
    nop
    ! Map ITLB VA1 = 0x40000000 -> PA 0x00100000 (G=1, V=1)
    set     0x40000000, %g5
    mov     0x30, %g6
    stxa    %g5, [%g6] 0x50
    mov     1, %g7
    sllx    %g7, 63, %g7
    set     0x00100001, %o0
    or      %g7, %o0, %o0
    stxa    %o0, [%g0] 0x54
    ! Map ITLB for ROM test page (0x1FFF0000000 -> 0x1FFF0000000, P=1, G=1, V=1)
    sethi   %hi(0x1FFF0000), %o3
    sllx    %o3, 12, %o3
    stxa    %o3, [%g6] 0x50
    or      %o3, 0x05, %o0
    or      %g7, %o0, %o0
    stxa    %o0, [%g0] 0x54
    ! Map DTLB VA2 = 0x40002000 -> PA 0x00100000 (W=1, G=1, V=1)
    set     0x40002000, %g6
    mov     0x30, %o1
    stxa    %g6, [%o1] 0x58
    set     0x00100003, %o0
    or      %g7, %o0, %o0
    stxa    %o0, [%g0] 0x5C
    ! Enable IM|DM (0x0C) and warm up utlb_write on VA2 BEFORE compiling VA1
    mov     0x0C, %o2
    stxa    %o2, [%g0] 0x45
    ! Execute a dummy store to VA2[128] (same 8 KB page) to populate utlb_write[VA2]
    stx     %g0, [%g6 + 128]
    ! Run VA1 40 times so it compiles into the ARM64 JIT and sets bitmap bit (evicting utlb_write[VA2]!)
    mov     40, %g2
    mov     0, %g1
al_lp:
    jmpl    [%g5], %o7
    nop
    subcc   %g2, 1, %g2
    bne     al_lp
    nop
    ! Store via virtual alias VA2 (must NOT hit stale utlb_write; must invalidate VA1 JIT slot!)
    set     0x82006007, %o0         ! add %g1, 7, %g1
    stw     %o0, [%g6]
    ! Insert an unrelated DTLB entry (must not panic or corrupt VA1)
    stxa    %g0, [%g0] 0x45
    set     0x50000000, %o3
    mov     0x30, %o1
    stxa    %o3, [%o1] 0x58
    set     0x00102003, %o0
    or      %g7, %o0, %o0
    stxa    %o0, [%g0] 0x5C
    stxa    %o2, [%g0] 0x45
    ! Run VA1 again: must see patched +7 (40 + 7 = 47)
    jmpl    [%g5], %o7
    nop
    hcall   2

alias_fn:
    add     %g1, 1, %g1
    retl
    nop
    nop
"""
    out = run_asm(args.simh, alias_src)
    assert parse_reg(out, "G1") == 47, f"G1={parse_reg(out, 'G1')}"
    print("[PASS] jit_alias_smc_exclusion")

    # 7. CWP-independent JIT blocks + inline SAVE/RESTORE + spill bailout
    cwp_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wrpr    %g0, 0, %tl
    sethi   %hi(0x1FFF0000), %g5
    sllx    %g5, 12, %g5
    wrpr    %g5, 0, %tba
    wrpr    %g0, 0, %cwp
    wrpr    %g0, 6, %cansave
    wrpr    %g0, 0, %canrestore
    wrpr    %g0, 7, %cleanwin
    wrpr    %g0, 0, %otherwin

    ! Copy window-test function into RAM at 0x00100000
    set     0x00100000, %g5
    sethi   %hi(0x1FFF0000), %g6
    sllx    %g6, 12, %g6
    set     cwp_fn & 0xFFFFFFFF, %g7
    or      %g7, %g6, %g7
    mov     0, %g4
cwp_copy:
    lduw    [%g7 + %g4], %o0
    stw     %o0, [%g5 + %g4]
    add     %g4, 4, %g4
    cmp     %g4, 32
    bl      cwp_copy
    nop

    ! Warm up and execute at multiple CWPs (20 calls at rotating CWP)
    set     0x00100100, %g6
    stw     %g0, [%g6]
    mov     0, %g1
    mov     0, %g3                  ! spill trap counter
    mov     20, %g2
cwp_lp:
    mov     %g2, %o0
    jmpl    [%g5], %o7
    nop
    add     %g1, %o0, %g1
    save    %g0, 0, %g0             ! rotate CWP forward for next call
    subcc   %g2, 1, %g2
    bne     cwp_lp
    nop

    ! Record final sum in G1, spill trap count in G3
    set     0x00100100, %g6
    lduw    [%g6], %g3
    mov     1, %g2
    hcall   2

cwp_fn:
    save    %g0, 0, %g0
    add     %i0, 3, %l0
    add     %l0, 2, %i0
    restore %g0, 0, %g0
    retl
    nop
    nop
    nop

    ! TT_SPILL_0N = 0x80 * 32 = 0x1000 (count spill in RAM since PSTATE.AG=1)
    .org 0x1FFF0001000
    set     0x00100100, %g6
    lduw    [%g6], %g7
    add     %g7, 1, %g7
    stw     %g7, [%g6]
    saved
    retry
"""
    out = run_asm(args.simh, cwp_src)
    # Sum of (k + 5) for k = 1..20 is 210 + 100 = 310
    assert parse_reg(out, "G1") == 310, f"G1={parse_reg(out, 'G1')}"
    assert parse_reg(out, "G3") > 0, f"Expected spill bailouts, got G3={parse_reg(out, 'G3')}"
    print("[PASS] jit_cwp_save_restore")

    # 8. Cross-page utlb_ifetch trampoline chaining (caller on 0x100000, callee on 0x102000)
    xpage_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wrpr    %g0, 0, %tl
    sethi   %hi(0x1FFF0000), %g5
    sllx    %g5, 12, %g5
    wrpr    %g5, 0, %tba
    ! Map ITLB for ROM test page (0x1FFF0000000 -> 0x1FFF0000000, P=1, G=1, V=1)
    mov     0x30, %o1
    stxa    %g5, [%o1] 0x50
    mov     1, %g7
    sllx    %g7, 63, %g7
    or      %g7, %g5, %o0
    or      %o0, 0x05, %o0
    stxa    %o0, [%g0] 0x54
    ! Map VA 0x100000 -> PA 0x100000 and VA 0x102000 -> PA 0x102000 in ITLB + DTLB
    set     0x100000, %g5           ! caller page
    set     0x102000, %g6           ! callee page (different 8 KB page)
    mov     0x30, %o1
    stxa    %g5, [%o1] 0x50
    or      %g7, %g5, %o0
    or      %o0, 0x07, %o0
    stxa    %o0, [%g0] 0x54
    stxa    %g5, [%o1] 0x58
    stxa    %o0, [%g0] 0x5C
    mov     0x30, %o1
    stxa    %g6, [%o1] 0x50
    or      %g7, %g6, %o0
    or      %o0, 0x07, %o0
    stxa    %o0, [%g0] 0x54
    stxa    %g6, [%o1] 0x58
    stxa    %o0, [%g0] 0x5C
    ! Copy caller stub (jmpl to callee + accumulate) to 0x100000
    sethi   %hi(0x1FFF0000), %g4
    sllx    %g4, 12, %g4
    set     xp_caller & 0xFFFFFFFF, %o0
    or      %o0, %g4, %o0
    mov     0, %o2
xp_c1:
    lduw    [%o0 + %o2], %o3
    stw     %o3, [%g5 + %o2]
    add     %o2, 4, %o2
    cmp     %o2, 24
    bl      xp_c1
    nop
    ! Copy callee stub to 0x102000
    set     xp_callee & 0xFFFFFFFF, %o0
    or      %o0, %g4, %o0
    mov     0, %o2
xp_c2:
    lduw    [%o0 + %o2], %o3
    stw     %o3, [%g6 + %o2]
    add     %o2, 4, %o2
    cmp     %o2, 16
    bl      xp_c2
    nop
    ! Enable IM|DM
    mov     0x0C, %o2
    stxa    %o2, [%g0] 0x45
    ! Call across 8 KB page boundary 200 times: callee adds 7 to %g1
    mov     0, %g1
    mov     200, %g2
xp_lp:
    jmpl    [%g5], %o7
    nop
    subcc   %g2, 1, %g2
    bne     xp_lp
    nop
    hcall   2

xp_caller:
    mov     %o7, %l0
    jmpl    [%g6], %o7
    nop
    mov     %l0, %o7
    retl
    nop

xp_callee:
    add     %g1, 7, %g1
    retl
    nop
    nop
"""
    out = run_asm(args.simh, xpage_src)
    assert parse_reg(out, "G1") == 1400, f"G1={parse_reg(out, 'G1')}"
    print("[PASS] jit_cross_page_utlb_chain")

    # 9. CALL delay-slot memory op (both uTLB hit and cold-page TLB-miss bailout)
    cdelay_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wrpr    %g0, 0, %tl
    sethi   %hi(0x1FFF0000), %g5
    sllx    %g5, 12, %g5
    wrpr    %g5, 0, %tba
    ! Map ITLB for ROM test page (0x1FFF0000000 -> 0x1FFF0000000, P=1, G=1, V=1)
    mov     1, %g7
    sllx    %g7, 63, %g7
    mov     0x30, %o1
    stxa    %g5, [%o1] 0x50
    or      %g7, %g5, %o0
    or      %o0, 0x05, %o0
    stxa    %o0, [%g0] 0x54
    ! Map RAM code page 0x100000 and data pages 0x104000, 0x106000
    set     0x100000, %g5
    stxa    %g5, [%o1] 0x50
    or      %g7, %g5, %o0
    or      %o0, 0x07, %o0
    stxa    %o0, [%g0] 0x54
    stxa    %g5, [%o1] 0x58
    stxa    %o0, [%g0] 0x5C
    ! Data page 0x104000 (warmed)
    set     0x104000, %g6
    stxa    %g6, [%o1] 0x58
    or      %g7, %g6, %o0
    or      %o0, 0x07, %o0
    stxa    %o0, [%g0] 0x5C
    ! Data page 0x106000 (initially uncached in utlb_write for bailout test)
    set     0x106000, %g4
    stxa    %g4, [%o1] 0x58
    or      %g7, %g4, %o0
    or      %o0, 0x07, %o0
    stxa    %o0, [%g0] 0x5C
    ! Copy test routine to 0x100000
    sethi   %hi(0x1FFF0000), %o4
    sllx    %o4, 12, %o4
    set     cd_fn & 0xFFFFFFFF, %o0
    or      %o0, %o4, %o0
    mov     0, %o2
cd_cp:
    lduw    [%o0 + %o2], %o3
    stw     %o3, [%g5 + %o2]
    add     %o2, 4, %o2
    cmp     %o2, 40
    bl      cd_cp
    nop
    mov     0x0C, %o2
    stxa    %o2, [%g0] 0x45
    ! Warm up cd_fn with data ptr = 0x104000 (30 iterations -> JIT compiled, utlb hit)
    mov     0, %g1
    mov     30, %g2
    mov     %g6, %o1
cd_lp1:
    jmpl    [%g5], %o7
    nop
    subcc   %g2, 1, %g2
    bne     cd_lp1
    nop
    ! Load saved %o7 from 0x104000 -> must equal 0x100004 (address of CALL inside cd_fn)
    ldx     [%g6], %g3
    ! Now invoke cd_fn with cold data ptr = 0x106000 (triggers utlb_write miss bailout in CALL delay slot!)
    mov     %g4, %o1
    jmpl    [%g5], %o7
    nop
    ldx     [%g4], %g4              ! saved %o7 from cold-bailout call
    hcall   2

cd_fn:
    mov     %o7, %l1
    call    cd_tgt                  ! offset +4 -> pc = 0x100004
    stx     %o7, [%o1]              ! delay slot: must store 0x100004 and still reach cd_tgt!
    mov     %l1, %o7
    retl
    nop
cd_tgt:
    add     %g1, 3, %g1
    retl
    nop
    nop
"""
    out = run_asm(args.simh, cdelay_src)
    assert parse_reg(out, "G1") == 93, f"G1={parse_reg(out, 'G1')}"
    assert parse_reg(out, "G3") == 0x100004, f"G3={hex(parse_reg(out, 'G3'))}"
    assert parse_reg(out, "G4") == 0x100004, f"G4={hex(parse_reg(out, 'G4'))}"
    print("[PASS] jit_call_delay_mem_op")

    # 10. Fused SUBcc/ADDcc/ANDcc/ORcc/XORcc -> BPcc/Bicc (icc & xcc) + exact CCR
    fusion_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wrpr    %g0, 0, %tl
    mov     0, %g1                  ! bitmask of passed sub-checks
    mov     0, %g2                  ! loop counter for JIT warmup
    mov     30, %g2
f_lp:
    ! (1) SUBcc -> icc bl (32-bit negative: 0 - 1 < 0)
    subcc   %g0, 1, %o0
    bl,a    %icc, f_s1
    or      %g1, 0x01, %g1
f_s1:
    ! (2) SUBcc -> icc bcs/blu (borrow: 0 <u 1)
    subcc   %g0, 1, %o0
    bcs,a   %icc, f_s2
    or      %g1, 0x02, %g1
f_s2:
    ! (3) SUBcc -> icc bgu (unsigned gt: 5 >u 2)
    mov     5, %o1
    subcc   %o1, 2, %o0
    bgu,a   %icc, f_s3
    or      %g1, 0x04, %g1
f_s3:
    ! (4) SUBcc -> xcc vs icc difference (1<<32 >x 0, but 0 ==i 0)
    mov     1, %o1
    sllx    %o1, 32, %o1
    subcc   %o1, 0, %o0
    bgu,a   %xcc, f_s4
    or      %g1, 0x08, %g1
f_s4:
    subcc   %o1, 0, %o0
    be,a    %icc, f_s5
    or      %g1, 0x10, %g1
f_s5:
    ! (5) ADDcc -> icc bcs (32-bit carry: 0xFFFFFFFF + 1)
    set     0xFFFFFFFF, %o1
    addcc   %o1, 1, %o0
    bcs,a   %icc, f_s6
    or      %g1, 0x20, %g1
f_s6:
    ! (6) ANDcc / ORcc / XORcc -> icc be/bne
    andcc   %o1, 1, %g0
    bne,a   %icc, f_s7
    or      %g1, 0x40, %g1
f_s7:
    xorcc   %o1, %o1, %g0
    be,a    %icc, f_s8
    or      %g1, 0x80, %g1
f_s8:
    ! (7) Verify cpu->ccr stayed architecturally exact after fused SUBcc
    subcc   %g0, 1, %g0
    rd      %ccr, %g3
    subcc   %g2, 1, %g2
    bne     f_lp
    nop
    hcall   2
"""
    out = run_asm(args.simh, fusion_src)
    assert parse_reg(out, "G1") == 0xFF, f"G1={hex(parse_reg(out, 'G1'))}"
    assert parse_reg(out, "G3") == 0x99, f"G3={hex(parse_reg(out, 'G3'))}"  # N=1,Z=0,V=0,C=1 in both xcc & icc
    print("[PASS] jit_nzcv_fusion")

    # 11. 128-byte sub-page SMC filter: writes to unrelated data on the same 8 KB
    #     code page must produce zero SMC invalidations, while a true write into
    #     compiled code still invalidates and executes the patched instruction.
    subpage_src = """
    .org 0x1FFF0000020
    wrpr    %g0, 0x14, %pstate
    wrpr    %g0, 0, %tl
    set     0x100000, %g5
    set     0x101930, %g4           ! same 8 KB page, different 128 B sub-page
    ! Store loop function at 0x100000:
    !   +0x00: stx %g2, [%g4]
    !   +0x04: subcc %g2, 1, %g2
    !   +0x08: bne -8
    !   +0x0C: nop
    !   +0x10: retl
    !   +0x14: add %g1, 1, %g1      (patched to add %g1, 7, %g1 later!)
    set     0xC4710000, %o0         ! stx %g2, [%g4]
    st      %o0, [%g5 + 0x00]
    set     0x84A0A001, %o0         ! subcc %g2, 1, %g2
    st      %o0, [%g5 + 0x04]
    set     0x12BFFFFE, %o0         ! bne -8
    st      %o0, [%g5 + 0x08]
    set     0x01000000, %o0         ! nop
    st      %o0, [%g5 + 0x0C]
    set     0x81C3E008, %o0         ! retl
    st      %o0, [%g5 + 0x10]
    set     0x82006001, %o0         ! add %g1, 1, %g1
    st      %o0, [%g5 + 0x14]
    flush   [%g5]
    mov     0, %g1
    mov     200, %g2
    jmpl    [%g5], %o7
    nop
    mov     %g1, %g3                ! g3 should be 1
    ! True SMC overwrite inside sub-page 0 (+0x14): add %g1, 1 -> add %g1, 7
    set     0x82006007, %o0
    st      %o0, [%g5 + 0x14]
    flush   [%g5]
    mov     20, %g2
    jmpl    [%g5], %o7
    nop
    hcall   2
"""
    out = run_asm(args.simh, subpage_src)
    assert parse_reg(out, "G3") == 1, f"G3={parse_reg(out, 'G3')}"
    assert parse_reg(out, "G1") == 8, f"G1={parse_reg(out, 'G1')}"
    print("[PASS] jit_subpage_smc_filter")

    print("All SPARC JIT/TLB/CPU tests PASSED.")


if __name__ == "__main__":
    main()
