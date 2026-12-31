#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Synthetic KSEG writable-alias SMC regression test for Alpha ARM64 JIT.

Verifies that when a guest:
  1. Primes utlb_write with a writable KSEG alias store to a code page,
  2. Executes a hot function on that page past ALPHA_JIT_HOT_THRESH (64) so
     the ARM64 JIT compiles it (cold 0->1 bitmap transition flushes dgen),
  3. Overwrites an instruction in that compiled function via a writable KSEG
     store (without issuing IMB),
  4. Calls the function again,
the updated instruction executes rather than stale JIT code.

Works on both ARM64 (JIT enabled and runtime NOJIT) and portable C hosts
(e.g., x86_64) with zero external disk images.
"""

import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))


def lda(ra: int, rb: int, disp: int) -> int:
    return (0x08 << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)


def stl(ra: int, rb: int, disp: int) -> int:
    return (0x2C << 26) | (ra << 21) | (rb << 16) | (disp & 0xFFFF)


def addq_imm(ra: int, lit: int, rc: int) -> int:
    return (0x10 << 26) | (ra << 21) | ((lit & 0xFF) << 13) | (1 << 12) | (0x20 << 5) | rc


def subq_imm(ra: int, lit: int, rc: int) -> int:
    return (0x10 << 26) | (ra << 21) | ((lit & 0xFF) << 13) | (1 << 12) | (0x29 << 5) | rc


def bne(ra: int, disp: int) -> int:
    return (0x3D << 26) | (ra << 21) | (disp & 0x1FFFFF)


def bsr(ra: int, disp: int) -> int:
    return (0x34 << 26) | (ra << 21) | (disp & 0x1FFFFF)


def ret(ra: int, rb: int) -> int:
    return (0x1A << 26) | (ra << 21) | (rb << 16) | (2 << 14) | 1


def hw_mtpr(ra: int, rb: int, ipr: int) -> int:
    return (0x1D << 26) | (ra << 21) | (rb << 16) | (ipr & 0xFFFF)


def run_case(sim_path: str, fw_elf: str, nojit: bool, arch: str) -> bool:
    # Physical page 0x200000, accessed via KSEG 0xFFFFFC0000200000 (writable alias).
    # Layout:
    #   0x100000: PAL-mode superpage setup (2 insns, stepped once before switching)
    #   0x200000: driver (runs in kernel mode with KSEG SPEN_43 enabled)
    #   0x200040: target function (compiled after >64 calls)
    #   0x200080: scratch word (for priming utlb_write on the same 8 KB page)
    setup_pa = 0x00100000
    kseg_base = 0xFFFFFC0000200000
    driver_pa = 0x00200000
    target_pa = 0x00200040
    scratch_off = 0x80

    # Target function initially returns R0 = 0x11
    old_insn = addq_imm(31, 0x11, 0)
    new_insn = addq_imm(31, 0x22, 0)

    # Driver (R1 = kseg_base, passed via dep r1):
    #   0: stl r31, 0x80(r1)       ; prime utlb_write for page 0x200000
    #   1: lda r2, 100(r31)        ; loop 100 times (> ALPHA_JIT_HOT_THRESH=64)
    #   2: bsr r26, target (+13)   ; call 0x200040 (pc=0x20000C -> target=0x200040 => disp=13)
    #   3: subq r2, 1, r2
    #   4: bne r2, -3              ; loop back to insn 2
    #   5: stl r3, 0x40(r1)        ; overwrite target[0] via KSEG alias (NO IMB!)
    #   6: bsr r26, target (+9)    ; call patched 0x200040 (pc=0x20001C -> target=0x200040 => disp=9)
    #   7: call_pal halt (0)       ; stops cleanly with sim_brk_summ == 0
    driver = [
        stl(31, 1, scratch_off),
        lda(2, 31, 100),
        bsr(26, 13),
        subq_imm(2, 1, 2),
        bne(2, -3),
        stl(3, 1, 0x40),
        bsr(26, 9),
        0x00000000,
    ]
    # Target (3 insns so ARM64 JIT compiles it unambiguously):
    #   0: addq r31, 0x11, r0   (patched to 0x22 by driver)
    #   1: bis  r31, r31, r31   (nop)
    #   2: ret  r31, (r26), 1
    target = [
        old_insn,
        0x47FF041F,
        ret(31, 26),
    ]

    # Enable SPEN_43 (43-bit KSEG superpage) via architectural HW_MTPR in PALmode.
    # EV5: ICSR=0x118 (SPE at bit 28 -> 2<<28), MCSR=0x20F (SPE at bit 1 -> 2<<1)
    # EV6: M_CTL=0x28 (SPE at bit 1 -> 2<<1). Use LDA inside PALmode so EV6 SDE=1
    # shadow registers don't mask the value written by sim>.
    if arch == "ev6":
        setup = [
            lda(4, 31, 0x4),
            hw_mtpr(4, 4, 0x28 << 8),  # EV6_M_CTL = 0x4 (SPEN_43), ipr in ir[15:8]
        ]
        setup_r4 = 0
        setup_r5 = 0
    else:
        setup = [
            hw_mtpr(4, 4, 0x118),  # ICSR = 2<<28 (SPEN_43)
            hw_mtpr(5, 5, 0x20F),  # MCSR = 2<<1  (SPEN_43)
        ]
        setup_r4 = 2 << 28
        setup_r5 = 2 << 1

    cmds = [
        "set cpu 64m",
        "set cpu nojit" if nojit else "set cpu jit",
        "dep palmode 1",
        f"dep r4 {setup_r4:X}",
        f"dep r5 {setup_r5:X}",
        f"dep pc {setup_pa:X}",
    ]
    for i, w in enumerate(setup):
        cmds.append(f"dep -l {setup_pa + i * 4:X} {w:X}")
    for i, w in enumerate(driver):
        cmds.append(f"dep -l {driver_pa + i * 4:X} {w:X}")
    for i, w in enumerate(target):
        cmds.append(f"dep -l {target_pa + i * 4:X} {w:X}")
    cmds.extend([
        f"step {len(setup)}",
        "dep palmode 0",
        "dep dmapen 1",
        f"dep r1 {kseg_base:X}",
        f"dep r3 {new_insn:X}",
        f"dep pc {kseg_base:X}",
        "go",
        "ex r0",
        "show cpu jit",
        "quit",
    ])
    script = "\n".join(c for c in cmds if c) + "\n"

    proc = subprocess.run(
        [sim_path],
        input=script,
        text=True,
        capture_output=True,
        timeout=15,
    )
    out = proc.stdout + proc.stderr
    mode = "NOJIT" if nojit else "JIT"
    m = re.search(r"R0:\s*([0-9A-Fa-f]+)", out)
    if not m:
        print(f"FAIL [{os.path.basename(sim_path)} {mode}]: could not parse R0\n{out}", file=sys.stderr)
        return False
    r0_val = int(m.group(1), 16)
    if r0_val != 0x22:
        print(f"FAIL [{os.path.basename(sim_path)} {mode}]: expected R0=0x22 after KSEG SMC, got 0x{r0_val:X}\n{out}", file=sys.stderr)
        return False
    jit_line = ""
    for line in out.splitlines():
        if "jit=" in line:
            jit_line = line.strip()
            break
    if not nojit and "jit=on" in jit_line:
        cm = re.search(r"compiled=(\d+)", jit_line)
        im = re.search(r"invals=(\d+)", jit_line)
        compiled = int(cm.group(1)) if cm else 0
        invals = int(im.group(1)) if im else 0
        if compiled < 1 or invals < 2:
            print(
                f"FAIL [{os.path.basename(sim_path)} {mode}]: expected compiled>=1 and invals>=2 on KSEG SMC, got {jit_line}",
                file=sys.stderr,
            )
            return False
    print(f"PASS [{os.path.basename(sim_path)} {mode}]: R0=0x{r0_val:02X} | {jit_line}")
    return True


def main() -> int:
    exe = ".exe" if os.name == "nt" else ""
    targets = [
        ("alcor", "ev5", os.path.join(REPO_ROOT, "BIN", f"alcor{exe}"), os.path.join(REPO_ROOT, "alpha", "alcor", "firmware", "build", "alcor_fw.elf")),
        ("miata", "ev5", os.path.join(REPO_ROOT, "BIN", f"miata{exe}"), os.path.join(REPO_ROOT, "alpha", "miata", "firmware", "build", "miata_fw.elf")),
        ("clipper", "ev6", os.path.join(REPO_ROOT, "BIN", f"clipper{exe}"), os.path.join(REPO_ROOT, "alpha", "clipper", "firmware", "build", "clipper_fw.elf")),
    ]
    checked = 0
    ok = True
    for name, arch, sim_path, fw_elf in targets:
        if not os.path.exists(sim_path):
            print(f"SKIP [{name}]: {sim_path} not built")
            continue
        checked += 1
        ok = run_case(sim_path, fw_elf, nojit=False, arch=arch) and ok
        ok = run_case(sim_path, fw_elf, nojit=True, arch=arch) and ok
    if checked == 0:
        print("ERROR: no Alpha binaries found in BIN/", file=sys.stderr)
        return 1
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
