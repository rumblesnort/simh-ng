#!/usr/bin/env python3
# test_e450_smp.py: Sun Enterprise 450 4-way UltraSPARC-II SMP & TSO torture suite
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# Verifies:
#   1. SET CPU 1CPU..4CPU and 250MHZ|300MHZ|400MHZ|480MHZ CLI on BIN/e450
#      (and clean rejection of SET CPU 2CPU on 1-CPU BIN/ultra5).
#   2. Dynamic OFW SUNW,UltraSPARC-II@0,0..@N-1,0 nodes, upa-portid,
#      clock-frequency, ecache-size (1M/2M/4M), and dynamic multi-CPU banner.
#   3. Live 4-CPU bare-metal SPARC v9 SMP test via real OFW CIF (both NOJIT and JIT):
#        - SUNW,start-cpu (by OFW phandle & raw cpuid) + SUNW,start-cpu-by-cpuid
#        - ASI_UPA_CONFIG_REG (0x4A) MID bits [21:17] == 0..3
#        - Cross-CPU ASI_INTR_W (0x77) -> TT_INT_VEC (0x60) -> ASI_INTR_R (0x7F)
#        - 4-CPU concurrent CASA (4 * 50,000 = 200,000, 0 lost)
#        - 4-CPU concurrent CASXA (4 * 50,000 = 200,000, 0 lost)
#        - 4-CPU concurrent LDSTUB spinlock (4 * 10,000 = 40,000, 0 lost)
#        - 4-CPU concurrent SWAP spinlock (4 * 10,000 = 40,000, 0 lost)
#        - Synchronized cross-CPU %tick monotonicity & SUNW,stop-self teardown

from __future__ import annotations

import argparse
import os
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time

EXE = ".exe" if os.name == "nt" else ""
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
SPARC_DIR = os.path.normpath(os.path.join(FW_DIR, "..", ".."))
REPO_ROOT = os.path.dirname(SPARC_DIR)
DEFAULT_E450 = os.path.join(REPO_ROOT, "BIN", f"e450{EXE}")
DEFAULT_ULTRA5 = os.path.join(REPO_ROOT, "BIN", f"ultra5{EXE}")
DEFAULT_PROM = os.path.join(FW_DIR, "build", "ultra5_prom.bin")

sys.path.insert(0, os.path.join(FW_DIR, "tools"))
sys.path.insert(0, TESTS_DIR)
import sparc_asm
from test_timeout import install_watchdog


def _scratch_root() -> str:
    img_dir = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    if os.path.isdir(img_dir):
        d = os.path.join(img_dir, "sparc")
        os.makedirs(d, exist_ok=True)
        return d
    return tempfile.gettempdir()


def _kill_pg(proc: subprocess.Popen) -> None:
    if proc.poll() is not None:
        return
    if hasattr(os, "killpg") and hasattr(signal, "SIGKILL"):
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError, OSError):
            pass
    try:
        proc.kill()
    except OSError:
        pass


def _run_simh_batch(simh: str, commands: list[str], env_extra: dict[str, str] | None = None,
                    timeout_s: float = 30.0) -> str:
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    if env_extra:
        env.update(env_extra)
    proc = subprocess.Popen(
        [simh],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=env,
        start_new_session=True,
    )
    try:
        out, _ = proc.communicate(input=("\n".join(commands) + "\n").encode("ascii"), timeout=timeout_s)
        return out.decode("latin1", errors="replace")
    except subprocess.TimeoutExpired:
        _kill_pg(proc)
        raise


def _run_e450_pty(simh: str, ini_path: str, commands: list[str],
                  env_extra: dict[str, str] | None = None,
                  timeout_s: float = 40.0) -> str:
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    if env_extra:
        env.update(env_extra)
    if os.name == "nt":
        return _run_simh_batch(simh, [f"do {ini_path}", *commands], env_extra=env_extra, timeout_s=timeout_s)

    import pty
    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [simh, ini_path],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        env=env,
        start_new_session=True,
        close_fds=True,
    )
    os.close(slave)
    buf = bytearray()
    deadline = time.monotonic() + timeout_s
    try:
        def read_until(marker: bytes, start_off: int, local_timeout: float = 15.0) -> None:
            end = min(deadline, time.monotonic() + local_timeout)
            while time.monotonic() < end:
                if marker in buf[start_off:]:
                    return
                r, _, _ = select.select([master], [], [], 0.05)
                if r:
                    try:
                        chunk = os.read(master, 4096)
                    except OSError:
                        return
                    if not chunk:
                        return
                    buf.extend(chunk)
                elif proc.poll() is not None:
                    return

        read_until(b"ok ", 0, 12.0)
        for cmd in commands:
            off = len(buf)
            os.write(master, (cmd + "\r").encode("ascii"))
            if cmd == "power-off":
                read_until(b"HALT", off, 5.0)
            elif cmd == "quit":
                read_until(b"Goodbye", off, 5.0)
            else:
                read_until(b"ok ", off, 12.0)
        os.write(master, b"quit\r")
        read_until(b"Goodbye", len(buf), 5.0)
        proc.wait(timeout=5.0)
    except Exception:
        _kill_pg(proc)
        raise
    finally:
        try:
            os.close(master)
        except OSError:
            pass
    return buf.decode("latin1", errors="replace")


# Shared RAM layout (PA = VA, MMU off in bare-metal torture kernel):
#   0x00004000 : code entry (ELF64 PT_LOAD)
#   0x00020000 : secondary trap table (32 KB aligned, TT_INT_VEC at +0x0C00)
#   0x00030000 : shared SMP state block:
#     +0x00 : counter32 (u32, CASA target -> 200000)
#     +0x08 : counter64 (u64, CASXA target -> 200000)
#     +0x10 : ldstub_lock (u8)
#     +0x14 : ldstub_cnt (u32 -> 40000)
#     +0x18 : swap_lock (u32)
#     +0x1C : swap_cnt (u32 -> 40000)
#     +0x20 : ready[4] (u32 each: +0x20, +0x24, +0x28, +0x2C)
#     +0x30 : arg_ok[4] (u32 each: +0x30..+0x3C)
#     +0x40 : xcall_d0[4] (u64 each: +0x40..+0x58)
#     +0x60 : xcall_d1[4] (u64 each: +0x60..+0x78)
#     +0x80 : xcall_d2[4] (u64 each: +0x80..+0x98)
#     +0xA0 : xcall_ack[4] (u32 each: +0xA0..+0xAC)
#     +0xB0 : done[4] (u32 each: +0xB0..+0xBC)
#     +0xC0 : mid_seen[4] (u32 each: +0xC0..+0xCC)
#     +0xD0 : tick_seen[4] (u64 each: +0xD0..+0xE8)
#     +0xF0 : go_torture (u32 release barrier)
#   0x00031000 : CIF call arg buffer (128 B)
#   0x00032000 : CPU 0 stack (grows down)
#   0x00034000..0x00038000 : scratch prop buffers

SMP_ASM = r"""
smp_entry:
    ! Save CIF entry pointer (%o4) passed by ofw_boot.S
    mov     %o4, %l7
    ! Verify CPU 0 UPA_MID == 0
    ldxa    [%g0] 0x4A, %l0
    srlx    %l0, 17, %l0
    and     %l0, 0x1F, %l0
    set     0x30000, %l6
    stw     %l0, [%l6 + 0xC0]       ! mid_seen[0]

    ! Zero shared SMP block (0x30000..0x30100)
    clr     %l1
1:
    cmp     %l1, 0x100
    bgeu    %xcc, 2f
    nop
    stx     %g0, [%l6 + %l1]
    ba      1b
    add     %l1, 8, %l1
2:
    ! Install secondary trap table at 0x20000 (TT_INT_VEC 0x60 -> +0xC00)
    set     0x20C00, %l1
    set     int_vec_tramp, %l2
    lduw    [%l2 + 0], %l4
    stw     %l4, [%l1 + 0]
    lduw    [%l2 + 4], %l4
    stw     %l4, [%l1 + 4]
    lduw    [%l2 + 8], %l4
    stw     %l4, [%l1 + 8]
    lduw    [%l2 + 12], %l4
    stw     %l4, [%l1 + 12]
    ! Query OFW phandle for /SUNW,UltraSPARC-II@1,0 and @3,0
    set     0x31000, %l5
    ! finddevice("/SUNW,UltraSPARC-II@1,0") -> %l0
    set     s_finddev, %o1
    stx     %o1, [%l5 + 0]
    mov     1, %o1
    stx     %o1, [%l5 + 8]
    stx     %o1, [%l5 + 16]
    set     s_cpu1, %o1
    stx     %o1, [%l5 + 24]
    stx     %g0, [%l5 + 32]
    jmpl    [%l7], %o7
    mov     %l5, %o0
    ldx     [%l5 + 32], %s1_dummy
    ! %l0 = phandle of CPU1
    mov     %s1_dummy, %l0

    ! Read clock-frequency & ecache-size of CPU1 into 0x30100/0x30108
    set     s_getprop, %o1
    stx     %o1, [%l5 + 0]
    mov     4, %o1
    stx     %o1, [%l5 + 8]
    mov     1, %o1
    stx     %o1, [%l5 + 16]
    stx     %l0, [%l5 + 24]
    set     s_clkfreq, %o1
    stx     %o1, [%l5 + 32]
    set     0x34000, %o1
    stx     %o1, [%l5 + 40]
    mov     4, %o1
    stx     %o1, [%l5 + 48]
    jmpl    [%l7], %o7
    mov     %l5, %o0
    set     0x34000, %o2
    lduw    [%o2], %g1
    stw     %g1, [%l6 + 0x100]

    set     s_ecache, %o1
    stx     %o1, [%l5 + 32]
    jmpl    [%l7], %o7
    mov     %l5, %o0
    set     0x34000, %o2
    lduw    [%o2], %g1
    stw     %g1, [%l6 + 0x104]

    ! Start CPU 1 via SUNW,start-cpu(phandle, secondary_entry, 0xA111)
    set     s_start_cpu, %o1
    stx     %o1, [%l5 + 0]
    mov     3, %o1
    stx     %o1, [%l5 + 8]
    mov     1, %o1
    stx     %o1, [%l5 + 16]
    stx     %l0, [%l5 + 24]
    set     secondary_entry, %o1
    stx     %o1, [%l5 + 32]
    set     0xA111, %o1
    stx     %o1, [%l5 + 40]
    jmpl    [%l7], %o7
    mov     %l5, %o0

    ! Start CPU 2 via SUNW,start-cpu(raw cpuid=2, secondary_entry, 0xA222)
    mov     2, %o1
    stx     %o1, [%l5 + 24]
    set     0xA222, %o1
    stx     %o1, [%l5 + 40]
    jmpl    [%l7], %o7
    mov     %l5, %o0

    ! Start CPU 3 via SUNW,start-cpu-by-cpuid(3, secondary_entry, 0xA333)
    set     s_start_cpu_id, %o1
    stx     %o1, [%l5 + 0]
    mov     3, %o1
    stx     %o1, [%l5 + 24]
    set     0xA333, %o1
    stx     %o1, [%l5 + 40]
    jmpl    [%l7], %o7
    mov     %l5, %o0

    ! Wait until CPUs 1, 2, 3 set ready[mid] == 1
wait_ready:
    lduw    [%l6 + 0x24], %o1
    lduw    [%l6 + 0x28], %o2
    lduw    [%l6 + 0x2C], %o3
    and     %o1, %o2, %o1
    and     %o1, %o3, %o1
    brz     %o1, wait_ready
    nop

    ! Send cross-call mondos via ASI_INTR_W (0x77) to CPUs 1, 2, 3
    mov     1, %l1
xc_loop:
    cmp     %l1, 4
    bgeu    %xcc, xc_wait
    nop
    set     0xCAFE0000, %o1
    or      %o1, %l1, %o1
    mov     0x40, %o2
    stxa    %o1, [%o2] 0x77
    set     0x11110000, %o1
    or      %o1, %l1, %o1
    mov     0x50, %o2
    stxa    %o1, [%o2] 0x77
    set     0x22220000, %o1
    or      %o1, %l1, %o1
    mov     0x60, %o2
    stxa    %o1, [%o2] 0x77
xc_retry:
    sllx    %l1, 14, %o2
    or      %o2, 0x70, %o2
    stxa    %g0, [%o2] 0x77
    ldxa    [%g0] 0x48, %o3         ! ASI_INTR_DISPATCH_STATUS
    andcc   %o3, 0x03, %g0          ! BUSY | NACK
    bne     %xcc, xc_retry
    nop
    ba      xc_loop
    add     %l1, 1, %l1

xc_wait:
    lduw    [%l6 + 0xA4], %o1
    lduw    [%l6 + 0xA8], %o2
    lduw    [%l6 + 0xAC], %o3
    and     %o1, %o2, %o1
    and     %o1, %o3, %o1
    brz     %o1, xc_wait
    nop

    ! Record CPU 0 tick and release all 4 CPUs into atomic torture simultaneously
    rd      %tick, %o1
    stx     %o1, [%l6 + 0xD0]
    mov     1, %o1
    stw     %o1, [%l6 + 0xF0]       ! go_torture = 1
    membar  #StoreLoad

    ! Run torture body on CPU 0 too
    clr     %l0                     ! mid = 0
    call    torture_body
    nop

    ! Wait for CPUs 1, 2, 3 done[mid] == 1
wait_done:
    lduw    [%l6 + 0xB4], %o1
    lduw    [%l6 + 0xB8], %o2
    lduw    [%l6 + 0xBC], %o3
    and     %o1, %o2, %o1
    and     %o1, %o3, %o1
    brz     %o1, wait_done
    nop
    membar  #LoadLoad

    ! Verify results and print PASS or FAIL
    ! Check mid_seen[1..3]
    lduw    [%l6 + 0xC4], %o1
    cmp     %o1, 1
    bne     %xcc, fail_mid
    nop
    lduw    [%l6 + 0xC8], %o1
    cmp     %o1, 2
    bne     %xcc, fail_mid
    nop
    lduw    [%l6 + 0xCC], %o1
    cmp     %o1, 3
    bne     %xcc, fail_mid
    nop

    ! Check arg_ok[1..3] == 1
    lduw    [%l6 + 0x34], %o1
    lduw    [%l6 + 0x38], %o2
    lduw    [%l6 + 0x3C], %o3
    and     %o1, %o2, %o1
    and     %o1, %o3, %o1
    brz     %o1, fail_arg
    nop

    ! Check xcall payloads for CPUs 1..3
    mov     1, %l1
chk_xc:
    cmp     %l1, 4
    bgeu    %xcc, chk_cnt
    nop
    sllx    %l1, 3, %l2
    add     %l6, %l2, %l3
    ldx     [%l3 + 0x40], %o1
    set     0xCAFE0000, %o2
    or      %o2, %l1, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_xc
    nop
    ldx     [%l3 + 0x60], %o1
    set     0x11110000, %o2
    or      %o2, %l1, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_xc
    nop
    ldx     [%l3 + 0x80], %o1
    set     0x22220000, %o2
    or      %o2, %l1, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_xc
    nop
    ba      chk_xc
    add     %l1, 1, %l1

chk_cnt:
    ! counter32 == 200000
    lduw    [%l6 + 0x00], %o1
    set     200000, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_cas32
    nop
    ! counter64 == 200000
    ldx     [%l6 + 0x08], %o1
    set     200000, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_cas64
    nop
    ! ldstub_cnt == 40000
    lduw    [%l6 + 0x14], %o1
    set     40000, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_ldstub
    nop
    ! swap_cnt == 40000
    lduw    [%l6 + 0x1C], %o1
    set     40000, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_swap
    nop

    ! Check clock-frequency == 400000000 and ecache-size == 4194304
    lduw    [%l6 + 0x100], %o1
    set     400000000, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_prop
    nop
    lduw    [%l6 + 0x104], %o1
    set     4194304, %o2
    cmp     %o1, %o2
    bne     %xcc, fail_prop
    nop

    ! Check synchronized %tick (secondaries recorded after CPU 0 ready, non-zero & monotonic)
    ldx     [%l6 + 0xD0], %o1
    ldx     [%l6 + 0xD8], %o2
    cmp     %o2, %o1
    blu     %xcc, fail_tick
    nop
    ldx     [%l6 + 0xE0], %o2
    cmp     %o2, %o1
    blu     %xcc, fail_tick
    nop
    ldx     [%l6 + 0xE8], %o2
    cmp     %o2, %o1
    blu     %xcc, fail_tick
    nop

    set     s_pass, %o1
    call    puts_uart
    nop
    ba,a    do_halt

fail_mid:
    set     s_f_mid, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_arg:
    set     s_f_arg, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_xc:
    set     s_f_xc, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_cas32:
    set     s_f_cas32, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_cas64:
    set     s_f_cas64, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_ldstub:
    set     s_f_ldstub, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_swap:
    set     s_f_swap, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_prop:
    set     s_f_prop, %o1
    call    puts_uart
    nop
    ba,a    do_halt
fail_tick:
    set     s_f_tick, %o1
    call    puts_uart
    nop
    ba,a    do_halt

do_halt:
    hcall   2
    ba,a    do_halt

! Secondary vCPU entry (%o0 = arg)
secondary_entry:
    set     0x30000, %l6
    ldxa    [%g0] 0x4A, %l0
    srlx    %l0, 17, %l0
    and     %l0, 0x1F, %l0          ! %l0 = my upa_mid (1..3)
    sllx    %l0, 2, %l1
    add     %l6, %l1, %l2
    stw     %l0, [%l2 + 0xC0]       ! mid_seen[mid] = mid

    ! Verify %o0 matches expected 0xA111 / 0xA222 / 0xA333
    sllx    %l0, 8, %l3
    sllx    %l0, 4, %l4
    or      %l3, %l4, %l3
    or      %l3, %l0, %l3
    set     0xA000, %l4
    or      %l3, %l4, %l3
    cmp     %o0, %l3
    bne     %xcc, 1f
    nop
    mov     1, %l3
    stw     %l3, [%l2 + 0x30]       ! arg_ok[mid] = 1
1:
    ! Set TBA = 0x20000 and enable PSTATE.IE (PRIV | PEF | IE = 0x16)
    set     0x20000, %l1
    wrpr    %l1, 0, %tba
    mov     0x16, %l1
    wrpr    %l1, 0, %pstate

    ! Signal ready[mid] = 1
    mov     1, %l1
    stw     %l1, [%l2 + 0x20]
    membar  #StoreLoad

    ! Wait for go_torture == 1 (while catching TT_INT_VEC)
2:
    lduw    [%l6 + 0xF0], %l1
    brz     %l1, 2b
    nop
    membar  #LoadLoad

    ! Record synchronized %tick
    rd      %tick, %l1
    sllx    %l0, 3, %l3
    add     %l6, %l3, %l4
    stx     %l1, [%l4 + 0xD0]

    call    torture_body
    nop

    ! Signal done[mid] = 1 and call SUNW,stop-self (hcall 11)
    sllx    %l0, 2, %l1
    add     %l6, %l1, %l2
    mov     1, %l3
    membar  #StoreStore
    stw     %l3, [%l2 + 0xB0]
    hcall   11
3:
    ba,a    3b

! Torture body (runs on all 4 CPUs concurrently; preserves %l0, %l6)
torture_body:
    mov     %o7, %l5
    ! 1) 50,000 x CASA (32-bit)
    set     50000, %o1
    add     %l6, 0x00, %o2
t_cas32:
    lduw    [%o2], %o3
    add     %o3, 1, %o4
    casa    [%o2] 0x80, %o3, %o4
    cmp     %o4, %o3
    bne     %xcc, t_cas32
    nop
    subcc   %o1, 1, %o1
    bne     %xcc, t_cas32
    nop

    ! 2) 50,000 x CASXA (64-bit)
    set     50000, %o1
    add     %l6, 0x08, %o2
t_cas64:
    ldx     [%o2], %o3
    add     %o3, 1, %o4
    casxa   [%o2] 0x80, %o3, %o4
    cmp     %o4, %o3
    bne     %xcc, t_cas64
    nop
    subcc   %o1, 1, %o1
    bne     %xcc, t_cas64
    nop

    ! 3) 10,000 x LDSTUB spinlock
    set     10000, %o1
    add     %l6, 0x10, %o2
t_ldstub_loop:
t_ldstub_acq:
    ldstub  [%o2], %o3
    brnz    %o3, t_ldstub_acq
    nop
    lduw    [%l6 + 0x14], %o4
    add     %o4, 1, %o4
    stw     %o4, [%l6 + 0x14]
    membar  #StoreStore
    stb     %g0, [%o2]
    subcc   %o1, 1, %o1
    bne     %xcc, t_ldstub_loop
    nop

    ! 4) 10,000 x SWAP spinlock
    set     10000, %o1
    add     %l6, 0x18, %o2
t_swap_loop:
t_swap_acq:
    mov     1, %o3
    swap    [%o2], %o3
    brnz    %o3, t_swap_acq
    nop
    lduw    [%l6 + 0x1C], %o4
    add     %o4, 1, %o4
    stw     %o4, [%l6 + 0x1C]
    membar  #StoreStore
    stw     %g0, [%o2]
    subcc   %o1, 1, %o1
    bne     %xcc, t_swap_loop
    nop

    jmpl    [%l5 + 8], %g0
    nop

! Copied to 0x20C00 (TT_INT_VEC = 0x60, 32-byte slot). Jumps to int_vec_body.
    .align 4
int_vec_tramp:
    set     int_vec_body, %g1
    jmpl    [%g1], %g0
    nop

int_vec_body:
    set     0x30000, %g1
    ldxa    [%g0] 0x4A, %g2         ! mid
    srlx    %g2, 17, %g2
    and     %g2, 0x1F, %g2
    sllx    %g2, 3, %g3
    add     %g1, %g3, %g3
    mov     0x40, %g4
    ldxa    [%g4] 0x7F, %g5
    stx     %g5, [%g3 + 0x40]
    mov     0x50, %g4
    ldxa    [%g4] 0x7F, %g5
    stx     %g5, [%g3 + 0x60]
    mov     0x60, %g4
    ldxa    [%g4] 0x7F, %g5
    stx     %g5, [%g3 + 0x80]
    stxa    %g0, [%g0] 0x49         ! clear ASI_INTR_RECEIVE.BUSY
    sllx    %g2, 2, %g2
    add     %g1, %g2, %g2
    mov     1, %g5
    stw     %g5, [%g2 + 0xA0]       ! xcall_ack[mid] = 1
    retry

! Polled SAB82532 UART output (0x1FFF1400000)
puts_uart:
    setx    0x1FFF1400000, %o3, %o2
1:
    ldub    [%o1], %o3
    brz     %o3, 2f
    nop
    stba    %o3, [%o2] 0x14
    ba      1b
    add     %o1, 1, %o1
2:
    retl
    nop

    .align 4
s_finddev:      .asciz "finddevice"
s_getprop:      .asciz "getprop"
s_start_cpu:    .asciz "SUNW,start-cpu"
s_start_cpu_id: .asciz "SUNW,start-cpu-by-cpuid"
s_cpu1:         .asciz "/SUNW,UltraSPARC-II@1,0"
s_clkfreq:      .asciz "clock-frequency"
s_ecache:       .asciz "ecache-size"
s_pass:         .asciz "\nSMP_TORTURE_PASS\n"
s_f_mid:        .asciz "\nSMP_FAIL_MID\n"
s_f_arg:        .asciz "\nSMP_FAIL_ARG\n"
s_f_xc:         .asciz "\nSMP_FAIL_XCALL\n"
s_f_cas32:      .asciz "\nSMP_FAIL_CAS32\n"
s_f_cas64:      .asciz "\nSMP_FAIL_CAS64\n"
s_f_ldstub:     .asciz "\nSMP_FAIL_LDSTUB\n"
s_f_swap:       .asciz "\nSMP_FAIL_SWAP\n"
s_f_prop:       .asciz "\nSMP_FAIL_PROP\n"
s_f_tick:       .asciz "\nSMP_FAIL_TICK\n"
"""


def _build_elf64(entry_va: int, code: bytes) -> bytes:
    # Minimal big-endian ELF64 with 1 PT_LOAD segment at offset 0x100
    ehdr = struct.pack(
        ">16sHHIQQQIHHHHHH",
        b"\x7fELF\x02\x02\x01" + b"\x00" * 9,
        2,          # ET_EXEC
        43,         # EM_SPARCV9
        1,          # EV_CURRENT
        entry_va,   # e_entry
        64,         # e_phoff
        0,          # e_shoff
        0,          # e_flags
        64,         # e_ehsize
        56,         # e_phentsize
        1,          # e_phnum
        0, 0, 0,
    )
    phdr = struct.pack(
        ">IIQQQQQQ",
        1,          # PT_LOAD
        7,          # PF_R | PF_W | PF_X
        0x100,      # p_offset
        entry_va,   # p_vaddr
        entry_va,   # p_paddr
        len(code),  # p_filesz
        len(code),  # p_memsz
        0x100,      # p_align
    )
    return ehdr + phdr + b"\x00" * (0x100 - len(ehdr) - len(phdr)) + code


def main() -> int:
    install_watchdog(120.0, "test_e450_smp")
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", default=DEFAULT_E450)
    ap.add_argument("--ultra5", default=DEFAULT_ULTRA5)
    ap.add_argument("--prom-bin", default=DEFAULT_PROM)
    args = ap.parse_args()

    if not os.path.isfile(args.simh):
        print(f"SKIP: {args.simh} not found")
        return 0
    if not os.path.isfile(args.prom_bin):
        print(f"FAIL: {args.prom_bin} not found")
        return 1

    # Replace %s1_dummy placeholder with valid register %l0
    asm_src = SMP_ASM.replace("%s1_dummy", "%l0")
    code = sparc_asm.assemble(asm_src.splitlines(), 0x4000)
    elf = _build_elf64(0x4000, code)

    scratch = tempfile.mkdtemp(prefix="e450_smp_", dir=_scratch_root())
    try:
        # 1. Verify CLI SET CPU 1..4CPU and 250..480MHZ on BIN/e450
        cli_out = _run_simh_batch(args.simh, [
            "set cpu 1cpu", "show cpu cfg",
            "set cpu 2cpu", "set cpu 250mhz", "show cpu cfg",
            "set cpu 3cpu", "set cpu 300mhz", "show cpu cfg",
            "set cpu 4cpu", "set cpu 480mhz", "show cpu cfg",
            "set cpu 400mhz", "show cpu cfg",
            "quit",
        ])
        for needle in [
            "cpus=1 online=1 clock=400 MHz ecache=4096 KB",
            "cpus=2 online=1 clock=250 MHz ecache=1024 KB",
            "cpus=3 online=1 clock=300 MHz ecache=2048 KB",
            "cpus=4 online=1 clock=480 MHz ecache=4096 KB",
            "cpus=4 online=1 clock=400 MHz ecache=4096 KB",
        ]:
            assert needle in cli_out, f"Missing CLI cfg '{needle}' in:\n{cli_out}"
        print("PASS [1/4]: SET CPU 1..4CPU & 250..480MHZ CLI")

        # 2. Verify SET CPU 2CPU rejected cleanly on 1-CPU ultra5
        if os.path.isfile(args.ultra5):
            u5_out = _run_simh_batch(args.ultra5, ["set cpu 2cpu", "show cpu cfg", "quit"])
            assert "cpus=1 " in u5_out, f"ultra5 unexpectedly allowed >1 CPU:\n{u5_out}"
            assert ("Invalid argument" in u5_out or "Command not allowed" in u5_out or
                    "Non-existent" in u5_out), f"ultra5 did not reject SET CPU 2CPU:\n{u5_out}"
            print("PASS [2/4]: ultra5 rejects SET CPU 2CPU cleanly")
        else:
            print("SKIP [2/4]: BIN/ultra5 not present")

        # 3 & 4. Interactive OFW tree/banner and 4-CPU SMP torture require POSIX PTY + pthreads
        if os.name == "nt":
            print("SKIP [3/4]: Windows non-PTY host (interactive OFW prompt covered on Linux/macOS)")
            print("SKIP [4/4]: Windows build uses SPARC_HAS_PTHREAD=0 (4-CPU SMP torture covered on Linux/macOS)")
            return 0
        else:
            ini_tree = os.path.join(scratch, "tree.ini")
            with open(ini_tree, "w") as f:
                f.write(
                    f"set cpu 64m\n"
                    f"set cpu 4cpu\n"
                    f"set cpu 480mhz\n"
                    f"attach -r rom {args.prom_bin}\n"
                    f"go\n"
                )
            tree_out = _run_e450_pty(args.simh, ini_tree, ["show-devs", "power-off"])
            for needle in [
                "4x 480 MHz",
                "/SUNW,UltraSPARC-II@0,0",
                "/SUNW,UltraSPARC-II@1,0",
                "/SUNW,UltraSPARC-II@2,0",
                "/SUNW,UltraSPARC-II@3,0",
            ]:
                assert needle in tree_out, f"Missing OFW tree/banner '{needle}' in:\n{tree_out}"
            print("PASS [3/4]: Dynamic OFW 4-CPU tree & 4x 480 MHz banner")

        # 4. Run 4-CPU SMP atomic torture test via real OFW in BOTH NOJIT and JIT
        host_dir = os.path.join(scratch, "host")
        os.makedirs(host_dir, exist_ok=True)
        with open(os.path.join(host_dir, "smp_torture.elf"), "wb") as f:
            f.write(elf)
        prom_ini = args.prom_bin.replace("\\", "/")
        host_ini = host_dir.replace("\\", "/")
        ini_smp = os.path.join(scratch, "smp.ini")
        with open(ini_smp, "w") as f:
            f.write(
                f"set cpu 64m\n"
                f"set cpu 4cpu\n"
                f"set cpu 400mhz\n"
                f"attach -r rom {prom_ini}\n"
                f"attach -r hostfs {host_ini}\n"
                f"set hostfs bootfile=smp_torture.elf\n"
                f"boot hostfs\n"
                f"quit\n"
            )
        for mode, env_extra in [("NOJIT", {"SPARC_NO_JIT": "1"}), ("JIT", {})]:
            t0 = time.monotonic()
            env = os.environ.copy()
            env["SDL_VIDEODRIVER"] = "dummy"
            env.update(env_extra)
            proc = subprocess.Popen(
                [args.simh, ini_smp],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                env=env,
                start_new_session=(os.name != "nt"),
            )
            try:
                raw, _ = proc.communicate(timeout=45.0)
                out = raw.decode("latin1", errors="replace")
            except subprocess.TimeoutExpired:
                _kill_pg(proc)
                raise AssertionError(f"{mode}: 4-CPU SMP torture timed out")
            dt = time.monotonic() - t0
            assert "SMP_TORTURE_PASS" in out, f"{mode}: SMP torture failed ({dt:.2f}s):\n{out[-1500:]}"
            print(f"PASS [4/4 {mode}]: 4-CPU start-cpu + xcall + CASA/CASXA/LDSTUB/SWAP torture ({dt:.2f}s)")
    finally:
        shutil.rmtree(scratch, ignore_errors=True)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
