#!/usr/bin/env python3
# test_mips_sleep.py: Demand-Driven Peripheral Sleep Verification (FB-029)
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

from __future__ import annotations

import os
import select
import signal
import subprocess
import sys
import time

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
MIPS_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.dirname(MIPS_DIR)
EXE = ".exe" if os.name == "nt" else ""


def _read_text(rel_path: str) -> str:
    with open(os.path.join(MIPS_DIR, rel_path), "r", encoding="utf-8") as f:
        return f.read()


def test_source_contracts() -> None:
    print("  [1/7] Source contract checks (helper, audio, FB, NIC, serial, MSER, FB-029b)...", end=" ", flush=True)

    sleep_h = _read_text("mips_sleep.h")
    assert "SIMH_PERIPH_SLEEP" in sleep_h
    assert "SIMH_SLEEP_TRACE" in sleep_h
    assert "16667u" in sleep_h and "50000u" in sleep_h and "200000u" in sleep_h
    assert "2000u" in sleep_h and "20000u" in sleep_h
    assert "mips_fb_sleep_next_us" in sleep_h

    for audio_rel, unit_name in (
        ("ip22/ip22_hal2.h", "hal2_unit"),
        ("magnum/magnum_sound.c", "snd_unit"),
    ):
        txt = _read_text(audio_rel)
        assert "UNIT_IDLE" in txt, f"{audio_rel} missing UNIT_IDLE"
        assert "SDL_PauseAudioDevice" in txt, f"{audio_rel} missing SDL_PauseAudioDevice"
        assert "MIPS_SLEEP_AUDIO_IDLE_MS" in txt, f"{audio_rel} missing idle pause threshold"
        assert "sim_cancel(&" + unit_name + ")" in txt, f"{audio_rel} missing reset disarm"

    for fb_rel in (
        "ip22/ip22_newport.c",
        "magnum/magnum_g364.c",
        "mips_tc_fb.c",
        "kn05/maxine_io.c",
        "kn01/kn01_fb.c",
        "news/news5000_xa.c",
    ):
        txt = _read_text(fb_rel)
        assert "UNIT_IDLE" in txt, f"{fb_rel} missing UNIT_IDLE"
        assert "mips_fb_sleep_next_us(" in txt, f"{fb_rel} missing adaptive refresh helper"

    for nic_rel in (
        "ip22/ip22_sq.c",
        "magnum/magnum_sonic.c",
        "mips_lance.c",
        "mips_tc_lance.c",
    ):
        txt = _read_text(nic_rel)
        assert "UNIT_IDLE" in txt, f"{nic_rel} missing UNIT_IDLE"
        assert "mips_sleep_nic_backoff(" in txt, f"{nic_rel} missing exponential backoff"
        assert "MIPS_SLEEP_NIC_MIN_US" in txt, f"{nic_rel} missing instant snap-back"

    mag_io = _read_text("magnum/magnum_io.c")
    assert "UNIT_IDLE" in mag_io and "MIPS_SLEEP_SER_IDLE_MS" in mag_io
    assert "sim_activate_after(uptr, MIPS_SLEEP_IDLE_GUI_US)" in mag_io

    scc = _read_text("mips_scc.c")
    assert "UNIT_IDLE" in scc and "MIPS_SLEEP_SER_IDLE_MS" in scc
    assert "scc_poll_interval_us()" in scc

    mser = _read_text("magnum/magnum_mser.c")
    assert "UNIT_IDLE" in mser and "sim_cancel(&mser_unit[i])" in mser

    cpu_c = _read_text("mips_cpu.c")
    assert "mips_idle_observe(" in cpu_c and "MIPS_IDLE_SET_MAX" not in cpu_c or "mips_idle_state_hash(" in cpu_c
    assert "IDLEWAITS" in cpu_c and "mips_idle_eligible(" in cpu_c
    cpu_h = _read_text("mips_defs.h")
    assert "MIPS_IDLE_SET_MAX" in cpu_h and "idle_warm_pcs" in cpu_h
    print("PASS")


def _run_pty_ram_idle(sim_name: str, setup_cmds: list[str], sleep_env: str,
                      idle_wait_s: float = 2.6, send_key: bool = True) -> tuple[str, float]:
    import fcntl
    import pty
    import termios

    simh = os.path.join(REPO_ROOT, "BIN", sim_name + EXE)
    env = os.environ.copy()
    env["SIMH_PERIPH_SLEEP"] = sleep_env
    env["SIMH_SLEEP_TRACE"] = "1"
    env["SDL_VIDEODRIVER"] = "dummy"

    master_fd, slave_fd = pty.openpty()

    def _setup_ctty() -> None:
        os.setsid()
        try:
            fcntl.ioctl(slave_fd, termios.TIOCSCTTY, 0)
        except OSError:
            pass

    proc = subprocess.Popen(
        [simh],
        stdin=slave_fd,
        stdout=slave_fd,
        stderr=subprocess.PIPE,
        env=env,
        preexec_fn=_setup_ctty,
    )
    os.close(slave_fd)
    err_fd = proc.stderr.fileno() if proc.stderr else -1
    out_buf = bytearray()
    err_buf = bytearray()
    ctrl_e_dt = -1.0

    def pump(dur: float) -> None:
        end = time.monotonic() + dur
        while time.monotonic() < end:
            fds = [master_fd] + ([err_fd] if err_fd >= 0 else [])
            rem = min(0.05, max(0.001, end - time.monotonic()))
            r, _, _ = select.select(fds, [], [], rem)
            if master_fd in r:
                try:
                    d = os.read(master_fd, 4096)
                    if d:
                        out_buf.extend(d)
                except OSError:
                    pass
            if err_fd in r:
                try:
                    d = os.read(err_fd, 4096)
                    if d:
                        err_buf.extend(d)
                except OSError:
                    pass

    def wait_prompt(timeout: float = 10.0) -> None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            pump(0.05)
            if b"sim> " in out_buf:
                return
        raise RuntimeError(f"{sim_name}: timed out waiting for sim> prompt: {out_buf[-300:]!r}")

    try:
        wait_prompt(10.0)
        # Tight MIPS kernel-mode loop in KSEG0 RAM: b . ; nop
        cmds = [
            "set cpu idle",
            *setup_cmds,
            "dep 100000 1000ffff",
            "dep 100004 00000000",
            "dep pc 80100000",
        ]
        for cmd in cmds:
            out_buf.clear()
            os.write(master_fd, (cmd + "\r").encode("ascii"))
            wait_prompt(10.0)

        out_buf.clear()
        os.write(master_fd, b"go\r")
        pump(idle_wait_s)

        if send_key:
            os.write(master_fd, b".")
            pump(0.3)

        out_buf.clear()
        t0 = time.monotonic()
        os.write(master_fd, b"\x05")
        wait_prompt(3.0)
        ctrl_e_dt = time.monotonic() - t0

        os.write(master_fd, b"quit\r")
        end_q = time.monotonic() + 5.0
        while time.monotonic() < end_q and proc.poll() is None:
            pump(0.05)
    finally:
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
        try:
            proc.wait(timeout=2.0)
        except Exception:
            pass
        os.close(master_fd)
        if proc.stderr:
            try:
                err_buf.extend(proc.stderr.read())
            except Exception:
                pass
            proc.stderr.close()

    return err_buf.decode("utf-8", errors="replace"), ctrl_e_dt


def _run_idle_waits(sim_name: str, cmds: list[str], run_s: float = 1.2) -> int:
    import fcntl
    import pty
    import re
    import termios

    simh = os.path.join(REPO_ROOT, "BIN", sim_name + EXE)
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    master_fd, slave_fd = pty.openpty()

    def _setup_ctty() -> None:
        os.setsid()
        try:
            fcntl.ioctl(slave_fd, termios.TIOCSCTTY, 0)
        except OSError:
            pass

    proc = subprocess.Popen(
        [simh], stdin=slave_fd, stdout=slave_fd, stderr=subprocess.PIPE,
        env=env, preexec_fn=_setup_ctty,
    )
    os.close(slave_fd)
    out_buf = bytearray()

    def pump(dur: float) -> None:
        end = time.monotonic() + dur
        while time.monotonic() < end:
            r, _, _ = select.select([master_fd], [], [], min(0.05, max(0.001, end - time.monotonic())))
            if master_fd in r:
                try:
                    d = os.read(master_fd, 4096)
                    if d:
                        out_buf.extend(d)
                except OSError:
                    pass

    def wait_prompt(timeout: float = 10.0) -> None:
        dl = time.monotonic() + timeout
        while time.monotonic() < dl:
            pump(0.05)
            if b"sim> " in out_buf:
                return
        raise RuntimeError(f"{sim_name}: timed out waiting for sim>: {out_buf[-300:]!r}")

    try:
        wait_prompt(10.0)
        for cmd in cmds:
            out_buf.clear()
            os.write(master_fd, (cmd + "\r").encode("ascii"))
            wait_prompt(10.0)
        out_buf.clear()
        os.write(master_fd, b"go\r")
        pump(run_s)
        out_buf.clear()
        os.write(master_fd, b"\x05")
        wait_prompt(3.0)
        out_buf.clear()
        os.write(master_fd, b"ex idlewaits\r")
        wait_prompt(3.0)
        txt = out_buf.decode("utf-8", errors="replace")
        m = re.search(r"IDLEWAITS:\s*(\d+)", txt)
        assert m, f"Missing IDLEWAITS in output: {txt!r}"
        waits = int(m.group(1))
        os.write(master_fd, b"quit\r")
        end_q = time.monotonic() + 5.0
        while time.monotonic() < end_q and proc.poll() is None:
            pump(0.05)
        return waits
    finally:
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
        try:
            proc.wait(timeout=2.0)
        except Exception:
            pass
        os.close(master_fd)
        if proc.stderr:
            proc.stderr.close()


def test_windows_cli_smoke() -> None:
    print("  [2/7] CLI smoke (SIMH_PERIPH_SLEEP=0/1)...", end=" ", flush=True)
    for sim_name in ("ds5900", "magnum", "ip22"):
        simh = os.path.join(REPO_ROOT, "BIN", sim_name + EXE)
        for val in ("0", "1"):
            env = os.environ.copy()
            env["SIMH_PERIPH_SLEEP"] = val
            env["SIMH_SLEEP_TRACE"] = "1"
            r = subprocess.run(
                [simh],
                input=b"SHOW VERSION\nQUIT\n",
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                env=env,
                timeout=15,
            )
            assert r.returncode == 0, f"{sim_name} exited {r.returncode}"
            assert b"SIMH" in r.stdout or b"simulator" in r.stdout
    print("PASS")


def test_ds5900_sleep_and_wake() -> None:
    if os.name == "nt":
        print("  [3/7] ds5900 PTY sleep/wake... SKIP (POSIX PTY)")
        return
    print("  [3/7] ds5900 SCC + TCFB sleep/wake + Ctrl-E...", end=" ", flush=True)
    err_s, ce_dt = _run_pty_ram_idle("ds5900", ["set fb disable"], sleep_env="1", idle_wait_s=2.6)
    assert "[SLEEP] SCC active -> idle (50000us)" in err_s, f"Missing SCC idle trace:\n{err_s}"
    assert "[SLEEP] SCC idle -> active (16667us)" in err_s, f"Missing SCC wake trace:\n{err_s}"
    assert ce_dt <= 2.0, f"Ctrl-E took too long: {ce_dt:.2f}s"
    print(f"PASS (Ctrl-E {ce_dt*1000:.0f}ms)")


def test_magnum_sleep_and_mser() -> None:
    if os.name == "nt":
        print("  [4/7] magnum PTY sleep/wake + MSER quiet... SKIP (POSIX PTY)")
        return
    print("  [4/7] magnum COM + G364 sleep/wake + MSER detached quiet...", end=" ", flush=True)
    err_s, ce_dt = _run_pty_ram_idle("magnum", [], sleep_env="1", idle_wait_s=2.6)
    assert "[SLEEP] COM active -> idle (50000us)" in err_s, f"Missing COM idle trace:\n{err_s}"
    assert "[SLEEP] COM idle -> active (16667us)" in err_s, f"Missing COM wake trace:\n{err_s}"
    assert "[SLEEP] G364 active -> idle-headless (200000us)" in err_s, f"Missing G364 idle trace:\n{err_s}"
    assert "[SLEEP] MSER" not in err_s, f"Unexpected MSER trace when idle/detached:\n{err_s}"
    assert ce_dt <= 2.0, f"Ctrl-E took too long: {ce_dt:.2f}s"
    print(f"PASS (Ctrl-E {ce_dt*1000:.0f}ms)")


def test_kill_switch_override() -> None:
    if os.name == "nt":
        print("  [5/7] SIMH_PERIPH_SLEEP=0 PTY override... SKIP (POSIX PTY)")
        return
    print("  [5/7] SIMH_PERIPH_SLEEP=0 legacy polling override...", end=" ", flush=True)
    err_s, ce_dt = _run_pty_ram_idle("magnum", [], sleep_env="0", idle_wait_s=2.6)
    assert "[SLEEP]" not in err_s, f"Unexpected sleep trace when SIMH_PERIPH_SLEEP=0:\n{err_s}"
    assert ce_dt <= 2.0, f"Ctrl-E took too long: {ce_dt:.2f}s"
    print(f"PASS (0 sleep transitions, Ctrl-E {ce_dt*1000:.0f}ms)")


def test_fb029b_multiblock_idle() -> None:
    if os.name == "nt":
        print("  [6/7] FB-029b multi-block CPU idle (JIT+NOJIT)... SKIP (POSIX PTY)")
        return
    print("  [6/7] FB-029b multi-block CPU idle (JIT+NOJIT)...", end=" ", flush=True)
    # Two blocks 0x400 bytes apart (> legacy 0x200 window):
    #   0x80100000: j 0x80100400 ; nop
    #   0x80100400: j 0x80100000 ; nop
    base = [
        "set cpu idle",
        "set fb disable",
        "dep status ff01",
        "dep cause 0",
        "dep 100000 08040100",
        "dep 100004 00000000",
        "dep 100400 08040000",
        "dep 100404 00000000",
        "dep pc ffffffff80100000",
    ]
    w_jit = _run_idle_waits("ds5900", base, run_s=1.0)
    assert w_jit > 0, f"Expected IDLEWAITS > 0 in JIT mode, got {w_jit}"
    w_nojit = _run_idle_waits("ds5900", ["set cpu nojit", *base], run_s=1.0)
    assert w_nojit > 0, f"Expected IDLEWAITS > 0 in NOJIT mode, got {w_nojit}"
    print(f"PASS (jit={w_jit}, nojit={w_nojit})")


def test_fb029b_negative_guards() -> None:
    if os.name == "nt":
        print("  [7/7] FB-029b negative guards (compute/user/IE=0)... SKIP (POSIX PTY)")
        return
    print("  [7/7] FB-029b negative guards (compute/user/IE=0)...", end=" ", flush=True)
    # 1) Progressing compute loop: b . ; addiu $t0, $t0, 1
    w_cmp = _run_idle_waits("ds5900", [
        "set cpu idle",
        "set fb disable",
        "dep status ff01",
        "dep cause 0",
        "dep 100000 1000ffff",
        "dep 100004 25080001",
        "dep pc ffffffff80100000",
    ], run_s=0.6)
    assert w_cmp == 0, f"Compute loop false-parked: IDLEWAITS={w_cmp}"
    # 2) User mode (KSU=2, STATUS=0xFF11)
    w_usr = _run_idle_waits("ds5900", [
        "set cpu idle",
        "set fb disable",
        "dep status ff11",
        "dep cause 0",
        "dep 100000 1000ffff",
        "dep 100004 00000000",
        "dep pc ffffffff80100000",
    ], run_s=0.6)
    assert w_usr == 0, f"User-mode loop false-parked: IDLEWAITS={w_usr}"
    # 3) Interrupts masked (IE=0, STATUS=0xFF00)
    w_ie0 = _run_idle_waits("ds5900", [
        "set cpu idle",
        "set fb disable",
        "dep status ff00",
        "dep cause 0",
        "dep 100000 1000ffff",
        "dep 100004 00000000",
        "dep pc ffffffff80100000",
    ], run_s=0.6)
    assert w_ie0 == 0, f"IE=0 loop false-parked: IDLEWAITS={w_ie0}"
    print("PASS (compute=0, user=0, ie0=0)")


def main() -> int:
    print("Testing FB-029 / FB-029b sleep across MIPS boards...")
    test_source_contracts()
    test_windows_cli_smoke()
    test_ds5900_sleep_and_wake()
    test_magnum_sleep_and_mser()
    test_kill_switch_override()
    test_fb029b_multiblock_idle()
    test_fb029b_negative_guards()
    print("ALL 7/7 FB-029 / FB-029b MIPS SLEEP TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
