#!/usr/bin/env python3
# test_isis_boot.py: DECsystem 5800 Series (KN5800 / Isis) XMI/VAXBI SMP
#                    Firmware, KDM70 UQSSP, and Multi-CPU Verification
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

import os
import pty
import select
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import install_watchdog, popen_tracked, safe_close_proc

REPO_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", ".."))
SIMH = os.path.join(REPO_ROOT, "BIN", "isis")
REX = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build", "kn5800_rex.bin")


def find_image(subpath: str, filename: str) -> str:
    env_dir = os.environ.get("SIMH_IMAGES_DIR")
    candidates = []
    if env_dir:
        candidates.extend([os.path.join(env_dir, subpath, filename), os.path.join(env_dir, filename)])
    candidates.extend([
        os.path.join(REPO_ROOT, "..", "simh-images", subpath, filename),
        os.path.join(REPO_ROOT, "..", "simh-images", filename),
        os.path.join(REPO_ROOT, "3MAX+", filename),
    ])
    for c in candidates:
        if os.path.exists(c):
            return c
    return candidates[0]


ULTRIX_IMG = find_image("Ultrix", "Ultrix_RISC_4.5.img")


def close_proc(proc, master):
    safe_close_proc(proc, master)


def run_case(name: str, cpu_cmds: str, expected_xmi: str, tmp_disk: str):
    master, slave = pty.openpty()
    proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = bytearray()

    def read_until(pat: bytes, tout: float, start: int = 0) -> bool:
        t0 = time.monotonic()
        while time.monotonic() - t0 < tout:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                chunk = os.read(master, 4096)
                if not chunk:
                    return False
                buf.extend(chunk)
                if pat in buf[start:]:
                    return True
        return False

    try:
        if not read_until(b"sim>", 5.0):
            raise RuntimeError(f"[{name}] Timed out waiting for sim>")
        cmds = (
            f"{cpu_cmds}\n"
            f"SHOW DEVICES\n"
            f"SHOW KN5800\n"
            f"SET RQ0 RAUSER\n"
            f"ATTACH -R RQ0 {tmp_disk}\n"
            f"LOAD -R {REX}\n"
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">> ", 5.0):
            raise AssertionError(f"[{name}] Timed out waiting for REX >>:\n{buf.decode('latin1', 'replace')[-800:]}")
        out = buf.decode("latin1", errors="replace")
        if "DECsystem 5800 Series" not in out or "5900/260" in out:
            raise AssertionError(f"[{name}] Expected KN5800 banner (not 5900/260):\n{out[-800:]}")
        if "KN58-XNA-0008" not in out or "KN58-XMI-0001" not in out or "KN58-ROM-0100" not in out or "TQ" not in out:
            raise AssertionError(f"[{name}] Expected XNA/TQ/KN5800 serials in SHOW DEVICES:\n{out}")
        if expected_xmi not in out:
            raise AssertionError(f"[{name}] Expected {expected_xmi!r} in SHOW KN5800:\n{out}")

        mark = len(buf)
        os.write(master, b"boot 0/ra0/vmunix\r")
        # Expect KDM70 UQSSP ONLINE + READ to read sector 0 (which has no DEC bootblock magic -> ?Boot failed)
        if not read_until(b"?Boot failed", 10.0, mark):
            raise AssertionError(f"[{name}] Expected KDM70 bootblock check:\n{buf[mark:].decode('latin1', 'replace')[-800:]}")
        print(f"[{name}] REX + XMI + KDM70 UQSSP PASSED!")
    finally:
        close_proc(proc, master)


def run_ultrix_boot():
    if not os.path.exists(ULTRIX_IMG):
        raise FileNotFoundError(f"ULTRIX image not found: {ULTRIX_IMG}")
    master, slave = pty.openpty()
    proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    buf = bytearray()

    def read_until(pat: bytes, tout: float, start: int = 0) -> bool:
        t0 = time.monotonic()
        while time.monotonic() - t0 < tout:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                chunk = os.read(master, 4096)
                if not chunk:
                    return False
                buf.extend(chunk)
                if pat in buf[start:]:
                    return True
        return False

    try:
        if not read_until(b"sim>", 5.0):
            raise RuntimeError("[isis-ultrix-4.5] Timed out waiting for sim>")
        cmds = (
            f"SET CPU 64M\n"
            f"SET CPU 4CPU\n"
            f"SET RQ0 RAUSER\n"
            f"ATTACH -R RQ0 {ULTRIX_IMG}\n"
            f"LOAD -R {REX}\n"
            f"GO\n"
        )
        os.write(master, cmds.encode("ascii"))
        if not read_until(b">> ", 5.0):
            raise RuntimeError("[isis-ultrix-4.5] Timed out waiting for REX >>")
        os.write(master, b"boot 0/ra0/vmunix\r")
        if not read_until(b"Enter your choice: ", 45.0):
            raise AssertionError(
                f"[isis-ultrix-4.5] Timed out waiting for ULTRIX menu:\n{buf.decode('latin1', 'replace')[-1500:]}"
            )
        out = buf.decode("latin1", errors="replace")
        for expected in (
            "real mem = 67108864",
            "KN5800 processor",
            "DECsystem 5840 server",
            "xmi 0 at address 0x11800000",
            "kdm0 at xmi0 node 5",
            "uq24 at kdm0",
            "vaxbi11 at xmi0 node 11",
            "xbib at vaxbi11 node 0",
            "xna0 at vaxbi11 node 1",
            "xna0: DEC DEBNI Ethernet Interface",
            "ra0 at uq24 slave 0",
            "ULTRIX V4.5",
        ):
            if expected not in out:
                raise AssertionError(f"[isis-ultrix-4.5] Expected {expected!r} in boot output:\n{out[-1500:]}")

        mark = len(buf)
        time.sleep(0.2)
        os.write(master, b"3\r")
        if not read_until(b"# ", 15.0, mark):
            raise AssertionError(
                f"[isis-ultrix-4.5] Timed out waiting for ULTRIX shell # :\n{buf[mark:].decode('latin1', 'replace')[-800:]}"
            )
        mark = len(buf)
        time.sleep(0.1)
        os.write(master, b"cd /dev && sh MAKEDEV ra0 && dd if=/dev/rra0a of=/dev/null bs=512 count=16\r")
        if not read_until(b"16+0 records out", 20.0, mark):
            raise AssertionError(
                f"[isis-ultrix-4.5] Expected KDM70 mapped DMA read on /dev/rra0a:\n{buf[mark:].decode('latin1', 'replace')[-1000:]}"
            )
        mark = len(buf)
        time.sleep(0.1)
        os.write(master, b"/etc/ifconfig xna0 10.0.2.15 netmask 255.255.255.0 up && /etc/ifconfig xna0\r")
        if not read_until(b"RUNNING", 15.0, mark):
            raise AssertionError(
                f"[isis-ultrix-4.5] Expected xna0 UP/RUNNING via XNA CMD ring + IPL 15 IRQ:\n{buf[mark:].decode('latin1', 'replace')[-1000:]}"
            )
        print("[isis-ultrix-4.5] ULTRIX V4.5 boot + KDM70 DMA read + xna0 UP + shell PASSED!")
    finally:
        close_proc(proc, master)


def run_smp_4cpu_test():
    asm_tool = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "tools", "mips_asm.py")
    smp_src = """
.org 0xBFC00000
    j       cpu0_entry
    nop

.org 0xBFC00400
cpu0_entry:
    li      $t0, 0x00400000
    mtc0    $t0, $status
    # Clear shared mailbox at 0xA0010000..0xA0010010
    li      $t0, 0xA0010000
    sw      $zero, 0($t0)
    sw      $zero, 4($t0)
    sw      $zero, 8($t0)
    sw      $zero, 12($t0)

    # Write secondary CPU start PC (0xBFC00500) to CCA + 0x204/0x208/0x20C
    li      $t1, 0xBFC00500
    li      $t2, 0xB0180204
    sw      $t1, 0($t2)
    sw      $t1, 4($t2)
    sw      $t1, 8($t2)

    # Send IPI to CPUs 1, 2, 3 (mask 0x0E) via PA 0x1101000E
    li      $t3, 0xB101000E
    sb      $zero, 0($t3)

    # Wait for all 3 secondary CPUs to write (cpu_id | 0x8000)
wait_smp:
    lw      $t4, 4($t0)
    li      $t5, 0x8001
    bne     $t4, $t5, wait_smp
    nop
    lw      $t4, 8($t0)
    li      $t5, 0x8002
    bne     $t4, $t5, wait_smp
    nop
    lw      $t4, 12($t0)
    li      $t5, 0x8003
    bne     $t4, $t5, wait_smp
    nop

    # Print SMP_4CPU_OK on SSC console (0xB0140088 TXCS / 0xB014008C TXDB)
    la      $s0, str_ok
putc_lp:
    lbu     $t0, 0($s0)
    beqz    $t0, halt_cpu0
    nop
    li      $t1, 0xB0140088
wait_tx:
    lw      $t2, 0($t1)
    andi    $t2, $t2, 0x80
    beqz    $t2, wait_tx
    nop
    li      $t1, 0xB014008C
    sw      $t0, 0($t1)
    addiu   $s0, $s0, 1
    b       putc_lp
    nop

halt_cpu0:
    li      $t0, 0xBFF800FC
    li      $t1, 0x48414C54
    sw      $t1, 0($t0)
    b       halt_cpu0
    nop

.org 0xBFC00500
sec_entry:
    # Read v5800csr (0xB0000000) -> low bits = cpu_id, bit 28 = IPI_PEND (0x10000000)
    li      $t0, 0xB0000000
    lw      $t1, 0($t0)
    lui     $t6, 0x1000
    and     $t6, $t1, $t6
    beqz    $t6, sec_park
    nop
    andi    $t2, $t1, 3
    # Mark mailbox[cpu_id] = 0x8000 | cpu_id
    sll     $t3, $t2, 2
    li      $t4, 0xA0010000
    addu    $t4, $t4, $t3
    ori     $t5, $t2, 0x8000
    sw      $t5, 0($t4)
sec_park:
    # Park secondary CPU
    li      $t0, 0xBFF800FC
    li      $t1, 0x48414C54
    sw      $t1, 0($t0)
sec_spin:
    b       sec_spin
    nop

str_ok:
    .asciiz "SMP_4CPU_OK\\n"
"""
    s_fd, s_path = tempfile.mkstemp(prefix="isis_smp_", suffix=".S")
    os.close(s_fd)
    b_fd, b_path = tempfile.mkstemp(prefix="isis_smp_", suffix=".bin")
    os.close(b_fd)
    try:
        with open(s_path, "w") as f:
            f.write(smp_src)
        subprocess.run([sys.executable, asm_tool, s_path, "-o", b_path, "--base", "0xBFC00000"], check=True)
        master, slave = pty.openpty()
        proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
        os.close(slave)
        buf = bytearray()
        def read_until(pat: bytes, tout: float) -> bool:
            t0 = time.monotonic()
            while time.monotonic() - t0 < tout:
                r, _, _ = select.select([master], [], [], 0.05)
                if r:
                    chunk = os.read(master, 4096)
                    if not chunk:
                        return False
                    buf.extend(chunk)
                    if pat in buf:
                        return True
            return False
        try:
            if not read_until(b"sim>", 5.0):
                raise RuntimeError("[isis-smp-4cpu] Timed out waiting for sim>")
            os.write(master, f"SET CPU 64M\nSET CPU 4CPU\nLOAD -R {b_path}\nGO\n".encode("ascii"))
            if not read_until(b"SMP_4CPU_OK", 10.0):
                raise AssertionError(f"[isis-smp-4cpu] Timed out waiting for SMP_4CPU_OK:\n{buf.decode('latin1', 'replace')[-800:]}")
            print("[isis-smp-4cpu] 4-CPU SMP execution & IPI wakeup PASSED!")
        finally:
            close_proc(proc, master)
    finally:
        for p in (s_path, b_path):
            if os.path.exists(p):
                os.unlink(p)


def run_smp_pause_resume_test():
    """Verify Ctrl-E -> CONT pauses and resumes all 3 active secondary vCPUs."""
    asm_tool = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "tools", "mips_asm.py")
    smp_src = """
.org 0xBFC00000
    j       cpu0_entry
    nop

.org 0xBFC00400
cpu0_entry:
    li      $t0, 0x00400000
    mtc0    $t0, $status
    li      $t0, 0xA0010000
    sw      $zero, 0($t0)
    sw      $zero, 4($t0)
    sw      $zero, 8($t0)
    sw      $zero, 12($t0)
    sw      $zero, 20($t0)
    sw      $zero, 24($t0)
    sw      $zero, 28($t0)

    li      $t1, 0xBFC00600
    li      $t2, 0xB0180204
    sw      $t1, 0($t2)
    sw      $t1, 4($t2)
    sw      $t1, 8($t2)

    li      $t3, 0xB101000E
    sb      $zero, 0($t3)

wait_started:
    lw      $t4, 4($t0)
    beqz    $t4, wait_started
    nop
    lw      $t4, 8($t0)
    beqz    $t4, wait_started
    nop
    lw      $t4, 12($t0)
    beqz    $t4, wait_started
    nop

    la      $s0, str_ready
putc_rdy:
    lbu     $t0, 0($s0)
    beqz    $t0, wait_release
    nop
    li      $t1, 0xB0140088
wtx_rdy:
    lw      $t2, 0($t1)
    andi    $t2, $t2, 0x80
    beqz    $t2, wtx_rdy
    nop
    li      $t1, 0xB014008C
    sw      $t0, 0($t1)
    addiu   $s0, $s0, 1
    b       putc_rdy
    nop

wait_release:
    li      $t0, 0xA0010000
wait_done:
    lw      $t4, 20($t0)
    li      $t5, 0x9001
    bne     $t4, $t5, wait_done
    nop
    lw      $t4, 24($t0)
    li      $t5, 0x9002
    bne     $t4, $t5, wait_done
    nop
    lw      $t4, 28($t0)
    li      $t5, 0x9003
    bne     $t4, $t5, wait_done
    nop

    la      $s0, str_done
putc_done:
    lbu     $t0, 0($s0)
    beqz    $t0, halt_c0
    nop
    li      $t1, 0xB0140088
wtx_done:
    lw      $t2, 0($t1)
    andi    $t2, $t2, 0x80
    beqz    $t2, wtx_done
    nop
    li      $t1, 0xB014008C
    sw      $t0, 0($t1)
    addiu   $s0, $s0, 1
    b       putc_done
    nop

halt_c0:
    li      $t0, 0xBFF800FC
    li      $t1, 0x48414C54
    sw      $t1, 0($t0)
    b       halt_c0
    nop

.org 0xBFC00600
sec_entry:
    li      $t0, 0xB0000000
    lw      $t1, 0($t0)
    andi    $t2, $t1, 3
    sll     $t3, $t2, 2
    li      $t4, 0xA0010000
    addu    $t5, $t4, $t3
sec_loop:
    lw      $t6, 0($t5)
    addiu   $t6, $t6, 1
    sw      $t6, 0($t5)
    lw      $t7, 0($t4)
    beqz    $t7, sec_loop
    nop
    addiu   $t5, $t5, 16
    ori     $t6, $t2, 0x9000
    sw      $t6, 0($t5)
    li      $t0, 0xBFF800FC
    li      $t1, 0x48414C54
    sw      $t1, 0($t0)
sec_spin:
    b       sec_spin
    nop

str_ready:
    .asciiz "SMP_READY\\n"
str_done:
    .asciiz "SMP_RESUME_OK\\n"
"""
    s_fd, s_path = tempfile.mkstemp(prefix="isis_smp_pr_", suffix=".S")
    os.close(s_fd)
    b_fd, b_path = tempfile.mkstemp(prefix="isis_smp_pr_", suffix=".bin")
    os.close(b_fd)
    try:
        with open(s_path, "w") as f:
            f.write(smp_src)
        subprocess.run([sys.executable, asm_tool, s_path, "-o", b_path, "--base", "0xBFC00000"], check=True)
        master, slave = pty.openpty()
        proc = popen_tracked([SIMH], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
        os.close(slave)
        buf = bytearray()

        def read_until(pat: bytes, tout: float, start: int = 0) -> bool:
            t0 = time.monotonic()
            while time.monotonic() - t0 < tout:
                r, _, _ = select.select([master], [], [], 0.05)
                if r:
                    chunk = os.read(master, 4096)
                    if not chunk:
                        return False
                    buf.extend(chunk)
                    if pat in buf[start:]:
                        return True
            return False

        def parse_counters(text: str):
            vals = {}
            for line in text.splitlines():
                line = line.strip()
                for addr in ("10004:", "10008:", "1000C:"):
                    if line.startswith(addr):
                        vals[addr[:-1]] = int(line.split()[1], 16)
            return vals

        try:
            if not read_until(b"sim>", 5.0):
                raise RuntimeError("[isis-smp-pause-resume] Timed out waiting for sim>")
            os.write(master, f"SET CPU 64M\nSET CPU 4CPU\nSET CPU NOIDLE\nLOAD -R {b_path}\nGO\n".encode("ascii"))
            if not read_until(b"SMP_READY", 10.0):
                raise AssertionError(f"[isis-smp-pause-resume] No SMP_READY:\n{buf.decode('latin1', 'replace')[-800:]}")
            # Break with Ctrl-E while CPUs 1..3 are actively spinning
            mark = len(buf)
            os.write(master, b"\x05")
            if not read_until(b"sim>", 8.0, mark):
                raise AssertionError("[isis-smp-pause-resume] Ctrl-E did not return to sim>")
            mark = len(buf)
            os.write(master, b"EX CPU1_ACT\nEX CPU2_ACT\nEX CPU3_ACT\nEX 10004\nEX 10008\nEX 1000C\n")
            if not read_until(b"1000C:", 5.0, mark):
                raise AssertionError(f"[isis-smp-pause-resume] EX failed:\n{buf[mark:].decode('latin1', 'replace')}")
            time.sleep(0.1)
            read_until(b"sim>", 2.0, mark)
            ex1 = buf[mark:].decode("latin1", errors="replace")
            for tag in ("CPU1_ACT:\t1", "CPU2_ACT:\t1", "CPU3_ACT:\t1"):
                if tag not in ex1:
                    raise AssertionError(f"[isis-smp-pause-resume] Missing {tag!r}:\n{ex1}")
            c1 = parse_counters(ex1)
            if len(c1) != 3 or any(v == 0 for v in c1.values()):
                raise AssertionError(f"[isis-smp-pause-resume] Bad initial counters {c1}:\n{ex1}")

            # CONT and verify all 3 secondary vCPUs resume incrementing
            mark = len(buf)
            os.write(master, b"CONT\n")
            if not read_until(b"CONT", 5.0, mark):
                raise AssertionError("[isis-smp-pause-resume] CONT echo missing")
            time.sleep(0.4)
            mark = len(buf)
            os.write(master, b"\x05")
            if not read_until(b"sim>", 8.0, mark):
                raise AssertionError(
                    f"[isis-smp-pause-resume] Second Ctrl-E failed:\n{buf.decode('latin1', 'replace')[-1200:]}"
                )
            mark = len(buf)
            os.write(master, b"EX 10004\nEX 10008\nEX 1000C\n")
            if not read_until(b"1000C:", 5.0, mark):
                raise AssertionError("[isis-smp-pause-resume] Second EX failed")
            time.sleep(0.1)
            read_until(b"sim>", 2.0, mark)
            ex2 = buf[mark:].decode("latin1", errors="replace")
            c2 = parse_counters(ex2)
            for k in ("10004", "10008", "1000C"):
                if c2.get(k, 0) <= c1[k]:
                    raise AssertionError(f"[isis-smp-pause-resume] CPU counter {k} did not advance after CONT: {c1} -> {c2}")

            # Signal secondary CPUs to finish cleanly and CONT to SMP_RESUME_OK
            mark = len(buf)
            os.write(master, b"DEP 10000 1\nCONT\n")
            if not read_until(b"SMP_RESUME_OK", 10.0, mark):
                raise AssertionError(f"[isis-smp-pause-resume] No SMP_RESUME_OK:\n{buf[mark:].decode('latin1', 'replace')[-800:]}")
            print(f"[isis-smp-pause-resume] 4-CPU Ctrl-E -> CONT resume PASSED! ({c1} -> {c2})")
        finally:
            close_proc(proc, master)
    finally:
        for p in (s_path, b_path):
            if os.path.exists(p):
                os.unlink(p)


def main():
    install_watchdog(180.0, os.path.basename(__file__))
    tmp_fd, tmp_disk = tempfile.mkstemp(prefix="isis_kdm70_", suffix=".dsk")
    os.close(tmp_fd)
    with open(tmp_disk, "wb") as f:
        f.truncate(1024 * 1024)
    try:
        run_case("isis-1cpu-64m", "SET CPU 64M\nSET CPU 1CPU", "Node0=XMP Node4=XMA Node5=KDM70(MSCP) Node7=KDM70(TMSCP) Node8=DEMNA(XNA) Node11=XBI(VAXBI11)", tmp_disk)
        run_case("isis-4cpu-256m", "SET CPU 256M\nSET CPU 4CPU", "Node0=XMP Node1=XMP Node2=XMP Node3=XMP Node4=XMA Node5=KDM70(MSCP) Node7=KDM70(TMSCP) Node8=DEMNA(XNA) Node11=XBI(VAXBI11)", tmp_disk)
        run_smp_4cpu_test()
        run_smp_pause_resume_test()
        run_ultrix_boot()
        print("All Isis (KN5800 DECsystem 5800) XMI/SMP/KDM70 + ULTRIX V4.5 checks PASSED!")
    finally:
        if os.path.exists(tmp_disk):
            os.unlink(tmp_disk)


if __name__ == "__main__":
    main()
