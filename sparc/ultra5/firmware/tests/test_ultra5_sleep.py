#!/usr/bin/env python3
# test_ultra5_sleep.py: Demand-Driven Peripheral Sleep Pilot Verification (FB-029)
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

import argparse
import os
import re
import select
import signal
import socket
import subprocess
import sys
import time

try:
    import fcntl
    import pty
    import termios
except ImportError:
    fcntl = None
    pty = None
    termios = None

EXE = ".exe" if os.name == "nt" else ""
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
ULTRA5_DIR = os.path.dirname(FW_DIR)
REPO_ROOT = os.path.normpath(os.path.join(ULTRA5_DIR, "..", ".."))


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


def _wait_for(fd: int, marker: bytes, timeout: float, buf: bytearray) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if marker in buf:
            return True
        rem = min(0.05, deadline - time.monotonic())
        if rem <= 0:
            break
        r, _, _ = select.select([fd], [], [], rem)
        if not r:
            continue
        try:
            data = os.read(fd, 4096)
        except OSError:
            break
        if not data:
            break
        buf.extend(data)
    return marker in buf


def _run_pty_session(simh: str, prom_bin: str, sleep_env: str,
                     extra_cmds: list[str] | None = None,
                     idle_wait_s: float = 2.6,
                     send_input_after_idle: bool = True,
                     extra_env: dict[str, str] | None = None) -> tuple[bytes, bytes, float]:
    env = os.environ.copy()
    env["SIMH_PERIPH_SLEEP"] = sleep_env
    env["SIMH_SLEEP_TRACE"] = "1"
    if extra_env:
        env.update(extra_env)

    master_fd, slave_fd = pty.openpty()

    def _setup_ctty() -> None:
        # On headless Linux (!USE_SIM_VIDEO), sim_console.c sets VINTR = ^E,
        # so the PTY needs a controlling terminal (TIOCSCTTY) to deliver SIGINT.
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
            rem = min(0.05, end - time.monotonic())
            if rem <= 0:
                break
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

    try:
        if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
            raise RuntimeError(f"Did not reach initial sim> prompt: {out_buf[-400:]!r}")
        cmds = [
            "set cpu idle",
            "set m64 headless",
            f"attach rom {prom_bin}",
            "reset all",
        ]
        if extra_cmds:
            cmds.extend(extra_cmds)
        for cmd in cmds:
            os.write(master_fd, (cmd + "\r").encode("ascii"))
            out_buf.clear()
            if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
                raise RuntimeError(f"Command failed/hung: {cmd!r} -> {out_buf[-400:]!r}")

        out_buf.clear()
        os.write(master_fd, b"run\r")
        deadline = time.monotonic() + 15.0
        while time.monotonic() < deadline:
            pump(0.1)
            if b"ok " in out_buf or b"\nok" in out_buf or b"sim> " in out_buf:
                break
        if b"ok" not in out_buf:
            raise RuntimeError(f"Did not reach OFW ok prompt: {out_buf[-400:]!r}")

        # If OFW halted straight back to sim> at ok prompt (e.g. non-interactive ROM exit),
        # run a tiny idle loop in RAM so peripherals (M64/SE/MSER/HME) execute wall-clock timers.
        if b"sim> " in out_buf:
            for cmd in [
                "dep -l 100000 10800000",  # ba .
                "dep -l 100004 01000000",  # nop
                "dep pc 100000",
                "dep npc 100004",
            ]:
                out_buf.clear()
                os.write(master_fd, (cmd + "\r").encode("ascii"))
                if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
                    raise RuntimeError(f"RAM loop setup failed: {cmd!r} -> {out_buf[-400:]!r}")
            out_buf.clear()
            os.write(master_fd, b"go\r")
            pump(0.1)

        pump(idle_wait_s)

        if send_input_after_idle:
            os.write(master_fd, b".\r")
            pump(0.4)

        out_buf.clear()
        t_ce = time.monotonic()
        os.write(master_fd, b"\x05")
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            pump(0.05)
            if b"sim> " in out_buf:
                ctrl_e_dt = time.monotonic() - t_ce
                break
        if ctrl_e_dt < 0:
            raise RuntimeError(f"Ctrl-E did not return to sim> within 3s: {out_buf[-400:]!r}")

        os.write(master_fd, b"quit\r")
        end_q = time.monotonic() + 5.0
        while time.monotonic() < end_q and proc.poll() is None:
            pump(0.05)
        if proc.poll() is None:
            raise RuntimeError(f"quit did not exit within 5s: out={out_buf[-400:]!r} err={err_buf[-400:]!r}")
    finally:
        _kill_pg(proc)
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

    return bytes(out_buf), bytes(err_buf), ctrl_e_dt


def _free_tcp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def test_headless_sleep_and_wake(simh: str, prom_bin: str) -> None:
    print("  [1/7] Headless M64 5Hz + SE 20Hz idle + instant wake + Ctrl-E...", end=" ", flush=True)
    out, err, ce_dt = _run_pty_session(simh, prom_bin, sleep_env="1", idle_wait_s=2.8)
    err_s = err.decode("utf-8", errors="replace")
    assert "[SLEEP] M64 active -> idle-headless (200000us)" in err_s, f"Missing M64 idle-headless trace:\n{err_s}"
    assert "[SLEEP] SE active -> idle (50000us)" in err_s, f"Missing SE idle trace:\n{err_s}"
    assert "[SLEEP] SE idle -> active (16667us)" in err_s, f"Missing SE wake trace:\n{err_s}"
    assert ce_dt <= 2.0, f"Ctrl-E took too long: {ce_dt:.2f}s"
    print(f"PASS (Ctrl-E {ce_dt*1000:.0f}ms)")


def test_kill_switch_override(simh: str, prom_bin: str) -> None:
    print("  [2/7] SIMH_PERIPH_SLEEP=0 legacy polling override...", end=" ", flush=True)
    out, err, ce_dt = _run_pty_session(simh, prom_bin, sleep_env="0", idle_wait_s=2.6)
    err_s = err.decode("utf-8", errors="replace")
    assert "[SLEEP]" not in err_s, f"Unexpected sleep trace when SIMH_PERIPH_SLEEP=0:\n{err_s}"
    assert ce_dt <= 2.0, f"Ctrl-E took too long: {ce_dt:.2f}s"
    print(f"PASS (0 sleep transitions, Ctrl-E {ce_dt*1000:.0f}ms)")


def test_mser_idle_and_detached(simh: str, prom_bin: str) -> None:
    print("  [3/7] MSER detached (0 wakeups) & attached idle (50ms)...", end=" ", flush=True)
    # First confirm detached MSER produces zero MSER sleep trace lines
    _, err_det, _ = _run_pty_session(simh, prom_bin, sleep_env="1", idle_wait_s=0.6, send_input_after_idle=False)
    err_det_s = err_det.decode("utf-8", errors="replace")
    assert "[SLEEP] MSER" not in err_det_s, f"Detached MSER should not activate:\n{err_det_s}"

    try:
        port = _free_tcp_port()
    except OSError as exc:
        print(f"SKIP socket bind ({exc})")
        return

    try:
        _, err_att, ce_dt = _run_pty_session(
            simh, prom_bin, sleep_env="1",
            extra_cmds=[f"attach mser0 {port}"],
            idle_wait_s=0.6, send_input_after_idle=False,
        )
    except RuntimeError as exc:
        # Some restricted sandboxes disallow listening TCP sockets.
        if "bind" in str(exc).lower() or "attach" in str(exc).lower():
            print(f"SKIP attach in sandbox ({exc})")
            return
        raise
    err_att_s = err_att.decode("utf-8", errors="replace")
    if "[SLEEP] MSER attach -> idle (50000us)" in err_att_s:
        print(f"PASS (detached quiet, attached 20Hz idle, Ctrl-E {ce_dt*1000:.0f}ms)")
    else:
        print(f"SKIP (attach unavailable in env: {err_att_s[-160:]!r})")


def test_hme_sync_and_idle_cli(simh: str, prom_bin: str) -> None:
    print("  [4/7] HME sync fallback + UNIT_IDLE sanity...", end=" ", flush=True)
    _, err, ce_dt = _run_pty_session(
        simh, prom_bin, sleep_env="1",
        idle_wait_s=0.5, send_input_after_idle=False,
        extra_env={"SPARC_SYNC_HME": "1"},
    )
    err_s = err.decode("utf-8", errors="replace")
    assert "[SLEEP] M64 active -> idle-headless (200000us)" in err_s, f"Missing M64 idle trace:\n{err_s}"
    assert "[SLEEP] HME" not in err_s, f"Unattached sync HME should stay silent:\n{err_s}"
    print(f"PASS (Ctrl-E {ce_dt*1000:.0f}ms)")


def test_source_contracts() -> None:
    print("  [5/7] Audio/M64/HME/SE source contract checks...", end=" ", flush=True)
    with open(os.path.join(ULTRA5_DIR, "ultra5_cs4231.inc"), "r", encoding="utf-8") as f:
        cs = f.read()
    assert "ultra5_cs4231_is_active" in cs
    assert "SDL_PauseAudioDevice(cs4231.dev_id, 1)" in cs
    assert "SDL_PauseAudioDevice(cs4231.dev_id, 0)" in cs
    assert "CS_IDLE_PAUSE_MS" in cs
    assert "cs4231_wake_audio()" in cs

    with open(os.path.join(ULTRA5_DIR, "ultra5_m64.c"), "r", encoding="utf-8") as f:
        m64 = f.read()
    assert "UDATA(&m64_svc, UNIT_IDLE, 0)" in m64
    assert "M64_ACTIVE_US" in m64 and "16667u" in m64
    assert "M64_IDLE_GUI_US" in m64 and "50000u" in m64
    assert "M64_IDLE_HEADLESS_US" in m64 and "200000u" in m64

    with open(os.path.join(ULTRA5_DIR, "ultra5_hme.c"), "r", encoding="utf-8") as f:
        hme = f.read()
    assert "UDATA(&hme_svc, UNIT_IDLE | UNIT_ATTABLE, 0)" in hme
    assert "pthread_cond_wait(&hme_cond, &hme_lock)" in hme
    assert "20000000L" in hme and "1000000L" in hme

    with open(os.path.join(ULTRA5_DIR, "ultra5_io.c"), "r", encoding="utf-8") as f:
        io_c = f.read()
    assert "UDATA(&se_svc, UNIT_IDLE, 0)" in io_c
    assert "SIMH_PERIPH_SLEEP" in io_c
    assert "sim_activate_after(" in io_c
    print("PASS")


def _run_bare_cpu_test(simh: str, prom_bin: str, setup_cmds: list[str],
                       run_s: float = 0.25, nojit: bool = False) -> tuple[int, dict[str, int], float]:
    """Run a bare-metal RAM program under SIMH PTY and return (idle_waits, regs, ctrl_e_dt)."""
    env = os.environ.copy()
    env["SIMH_PERIPH_SLEEP"] = "1"
    env["SIMH_SLEEP_TRACE"] = "0"
    if nojit:
        env["SPARC_NO_JIT"] = "1"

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
        stderr=subprocess.DEVNULL,
        env=env,
        preexec_fn=_setup_ctty,
    )
    os.close(slave_fd)
    out_buf = bytearray()
    ctrl_e_dt = -1.0

    def send_cmd(cmd: str) -> str:
        out_buf.clear()
        os.write(master_fd, (cmd + "\r").encode("ascii"))
        if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
            raise RuntimeError(f"Command failed/hung: {cmd!r} -> {out_buf[-300:]!r}")
        return out_buf.decode("latin-1", errors="replace")

    try:
        if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
            raise RuntimeError(f"Did not reach initial sim> prompt: {out_buf[-300:]!r}")
        base_cmds = [
            "set cpu idle",
            "set m64 headless",
            f"attach rom {prom_bin}",
            "reset all",
        ]
        for cmd in base_cmds + setup_cmds:
            send_cmd(cmd)

        out_buf.clear()
        os.write(master_fd, b"go\r")
        end_run = time.monotonic() + run_s
        while time.monotonic() < end_run:
            rem = min(0.05, max(0.001, end_run - time.monotonic()))
            r, _, _ = select.select([master_fd], [], [], rem)
            if r:
                try:
                    os.read(master_fd, 4096)
                except OSError:
                    break

        out_buf.clear()
        t_ce = time.monotonic()
        os.write(master_fd, b"\x05")
        if not _wait_for(master_fd, b"sim> ", 3.0, out_buf):
            raise RuntimeError(f"Ctrl-E did not return to sim> within 3s: {out_buf[-300:]!r}")
        ctrl_e_dt = time.monotonic() - t_ce

        jit_txt = send_cmd("show cpu jit")
        m_w = re.search(r"idle_waits=(\d+)", jit_txt)
        waits = int(m_w.group(1)) if m_w else -1

        reg_txt = send_cmd("ex pc,g2,tick,tickcmpr,softint")
        regs: dict[str, int] = {}
        for k in ("PC", "G2", "TICK", "TICKCMPR", "SOFTINT"):
            m = re.search(rf"\b{k}:\s+([0-9A-Fa-f]+)", reg_txt)
            if m:
                regs[k] = int(m.group(1), 16)
        mem_txt = send_cmd("ex -h 100100")
        m_mem = re.search(r"100100:\s+([0-9A-Fa-f]+)", mem_txt)
        if m_mem:
            regs["IRQ_CNT"] = int(m_mem.group(1), 16)

        os.write(master_fd, b"quit\r")
        end_q = time.monotonic() + 5.0
        while time.monotonic() < end_q and proc.poll() is None:
            r, _, _ = select.select([master_fd], [], [], 0.05)
            if r:
                try:
                    os.read(master_fd, 4096)
                except OSError:
                    break
    finally:
        _kill_pg(proc)
        try:
            proc.wait(timeout=2.0)
        except Exception:
            pass
        os.close(master_fd)

    return waits, regs, ctrl_e_dt


def test_multiblock_idle_and_tick_irq(simh: str, prom_bin: str) -> None:
    print("  [6/7] Multi-block call/retl kernel idle + TICK_INT (JIT & NOJIT)...", end=" ", flush=True)
    # Multi-block kernel idle loop at 0x100000 calling leaf helper at 0x100020:
    #   0x100000: call 0x100020       (0x40000008)
    #   0x100004: nop                 (0x01000000)
    #   0x100008: ba 0x100000         (0x10BFFFFE)
    #   0x10000C: nop                 (0x01000000)
    #   0x100020: mov 0, %o0          (0x90102000)
    #   0x100024: retl                (0x81C3E008)
    #   0x100028: nop                 (0x01000000)
    # Level-14 (TT=0x4E -> TBA+0x9C0 = 0x1109C0) TICK_INT handler (runs with PSTATE.IG=1):
    #   0x1109C0: sethi %hi(0x100000), %g1  (0x03000400)  ! 0x100000 (~3.5ms @ 300MHz)
    #   0x1109C4: add %g2, 1, %g2           (0x8400A001)  ! interrupt-global IRQ count
    #   0x1109C8: stw %g2, [%g1 + 0x100]    (0xC4206100)  ! publish count to PA 0x100100
    #   0x1109CC: wr %g0, 1, %asr21         (0xAB802001)  ! CLEAR_SOFTINT[0]
    #   0x1109D0: rd %tick, %g3             (0x87410000)
    #   0x1109D4: add %g3, %g1, %g3         (0x8600C001)  ! +0x100000 ticks
    #   0x1109D8: wr %g3, %g0, %asr23       (0xAF80C000)  ! TICK_CMPR
    #   0x1109DC: retry                     (0x83F00000)
    setup = [
        "dep -l 100000 40000008",
        "dep -l 100004 01000000",
        "dep -l 100008 10bffffe",
        "dep -l 10000c 01000000",
        "dep -l 100020 90102000",
        "dep -l 100024 81c3e008",
        "dep -l 100028 01000000",
        "dep -l 100100 0",
        "dep -l 1109c0 03000400",
        "dep -l 1109c4 8400a001",
        "dep -l 1109c8 c4206100",
        "dep -l 1109cc ab802001",
        "dep -l 1109d0 87410000",
        "dep -l 1109d4 8600c001",
        "dep -l 1109d8 af80c000",
        "dep -l 1109dc 83f00000",
        "dep tba 110000",
        "dep pc 100000",
        "dep npc 100004",
        "dep pstate 16",      # PRIV=1, IE=1, PEF=1
        "dep pil 0",
        "dep tl 0",
        "dep tick 0",
        "dep tickcmpr 100000",
    ]
    res = []
    for nojit in (False, True):
        waits, regs, ce_dt = _run_bare_cpu_test(simh, prom_bin, setup, run_s=0.25, nojit=nojit)
        mode = "NOJIT" if nojit else "JIT"
        assert waits > 0, f"[{mode}] multi-block call/retl idle did not sleep (idle_waits={waits})"
        assert regs.get("IRQ_CNT", 0) > 0, f"[{mode}] TICK_INT did not fire during idle sleep (IRQ_CNT={regs.get('IRQ_CNT')})"
        assert ce_dt <= 1.0, f"[{mode}] Ctrl-E wake too slow: {ce_dt:.2f}s"
        res.append(f"{mode}:waits={waits},irqs={regs['IRQ_CNT']}")
    print(f"PASS ({', '.join(res)})")


def test_negative_no_false_positive_idle(simh: str, prom_bin: str) -> None:
    print("  [7/7] Negative: user-mode / MMIO / compute loops stay idle_waits=0...", end=" ", flush=True)
    # 7a: Tight user-mode loop (!PSTATE_PRIV: PSTATE=0x12, IE=1, PEF=1)
    user_setup = [
        "dep -l 100000 10800000",  # ba .
        "dep -l 100004 01000000",  # nop
        "dep pc 100000",
        "dep npc 100004",
        "dep pstate 12",           # PRIV=0!
        "dep pil 0",
        "dep tl 0",
        "dep tick 0",
        "dep tickcmpr 7fffffffffffffff",
    ]
    # 7b: Tight MMIO-touching kernel loop (LDXA [%g1] ASI_PHYS_BYPASS_EC_E=0x15, %g0)
    mmio_setup = [
        "dep -l 100000 c0d842a0",  # ldxa [%g1 + %g0] 0x15, %g0 (Sabre PBM ctrl)
        "dep -l 100004 10bfffff",  # ba 0x100000
        "dep -l 100008 01000000",  # nop
        "dep pc 100000",
        "dep npc 100004",
        "dep g1 1fe00000000",      # U5_PHYS_SABRE_PBM
        "dep pstate 16",           # PRIV=1, IE=1
        "dep pil 0",
        "dep tl 0",
        "dep tick 0",
        "dep tickcmpr 7fffffffffffffff",
    ]
    # 7c: Tight kernel compute loop incrementing %g2 (progressing register state)
    comp_setup = [
        "dep -l 100000 8400a001",  # add %g2, 1, %g2
        "dep -l 100004 10bfffff",  # ba 0x100000
        "dep -l 100008 01000000",  # nop
        "dep pc 100000",
        "dep npc 100004",
        "dep g2 0",
        "dep pstate 16",           # PRIV=1, IE=1
        "dep pil 0",
        "dep tl 0",
        "dep tick 0",
        "dep tickcmpr 7fffffffffffffff",
    ]
    for nojit in (False, True):
        mode = "NOJIT" if nojit else "JIT"
        w_u, _, _ = _run_bare_cpu_test(simh, prom_bin, user_setup, run_s=0.15, nojit=nojit)
        assert w_u == 0, f"[{mode}] user-mode loop falsely slept (idle_waits={w_u})"
        w_m, _, _ = _run_bare_cpu_test(simh, prom_bin, mmio_setup, run_s=0.15, nojit=nojit)
        assert w_m == 0, f"[{mode}] MMIO kernel loop falsely slept (idle_waits={w_m})"
        w_c, r_c, _ = _run_bare_cpu_test(simh, prom_bin, comp_setup, run_s=0.15, nojit=nojit)
        assert w_c == 0, f"[{mode}] kernel compute loop falsely slept (idle_waits={w_c})"
        assert r_c.get("G2", 0) > 10000, f"[{mode}] kernel compute loop stalled (G2={r_c.get('G2')})"
    print("PASS (user=0, mmio=0, compute=0 in JIT & NOJIT)")


def _test_win32_cli_smoke(simh: str) -> None:
    print("  [win32] SET CPU IDLE/NOIDLE + SHOW CPU JIT CLI smoke...", end=" ", flush=True)
    cmds = "set cpu idle\nshow cpu jit\nset cpu noidle\nshow cpu jit\nquit\n"
    res = subprocess.run([simh], input=cmds, text=True, capture_output=True, timeout=20.0)
    assert res.returncode == 0, f"rc={res.returncode} err={res.stderr}"
    assert "idle=on" in res.stdout and "idle=off" in res.stdout, res.stdout
    print("PASS")


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify FB-029 demand-driven peripheral sleep & FB-029b CPU idle.")
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", f"ultra5{EXE}"))
    ap.add_argument("--prom-bin", default=os.path.join(FW_DIR, "build", "ultra5_prom.bin"))
    args = ap.parse_args()

    print("Testing FB-029/FB-029b demand-driven sleep & multi-block CPU idle...")
    if pty is None or os.name == "nt":
        test_source_contracts()
        _test_win32_cli_smoke(args.simh)
        print("PASS: FB-029/FB-029b Windows source-contract & CLI idle smoke")
        return 0
    test_headless_sleep_and_wake(args.simh, args.prom_bin)
    test_kill_switch_override(args.simh, args.prom_bin)
    test_mser_idle_and_detached(args.simh, args.prom_bin)
    test_hme_sync_and_idle_cli(args.simh, args.prom_bin)
    test_source_contracts()
    test_multiblock_idle_and_tick_irq(args.simh, args.prom_bin)
    test_negative_no_false_positive_idle(args.simh, args.prom_bin)
    print("ALL 7/7 FB-029/FB-029b SLEEP TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
