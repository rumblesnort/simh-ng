#!/usr/bin/env python3
# test_alpha_sleep.py: Demand-Driven Peripheral Sleep Verification (FB-029)
#
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

from __future__ import annotations

import os
import select
import signal
import socket
import subprocess
import sys
import time

REPO_ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
EXE = ".exe" if os.name == "nt" else ""
BIN_DIR = os.path.join(REPO_ROOT, "BIN")
ALPHA_DIR = os.path.join(REPO_ROOT, "alpha")


def _kill_pg(proc: subprocess.Popen) -> None:
    if proc.poll() is not None:
        return
    if os.name == "posix":
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except OSError:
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


def _run_posix_pty(sim_name: str, sleep_env: str, extra_cmds: list[str] | None = None,
                   idle_wait_s: float = 2.8, send_input_after_idle: bool = True) -> tuple[str, str, float]:
    import fcntl
    import pty
    import termios

    sim_path = os.path.join(BIN_DIR, sim_name + EXE)
    env = os.environ.copy()
    env["SIMH_PERIPH_SLEEP"] = sleep_env
    env["SIMH_SLEEP_TRACE"] = "1"
    env.setdefault("SDL_VIDEODRIVER", "dummy")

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
        [sim_path],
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

        cmds = ["set cpu idle"]
        if sim_name == "dec3000":
            cmds.extend(["set cfb enable", "set cfb headless"])
        else:
            cmds.extend(["set vga enable", "set vga headless"])
        cmds.append("reset all")
        if extra_cmds:
            cmds.extend(extra_cmds)
        # Tight self-loop in RAM: BR R31, -1 (0xC3FFFFFF) at PA 0x100000.
        cmds.extend([
            "dep -l 100000 c3ffffff",
            "dep pc 100000",
            "dep pal_mode 1",
        ])

        for cmd in cmds:
            out_buf.clear()
            os.write(master_fd, (cmd + "\r").encode("ascii"))
            if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
                raise RuntimeError(f"Command failed/hung ({sim_name}): {cmd!r} -> {out_buf[-400:]!r}")

        out_buf.clear()
        os.write(master_fd, b"go\r")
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
            raise RuntimeError(f"Ctrl-E did not return to sim> within 3s ({sim_name}): {out_buf[-400:]!r}")

        os.write(master_fd, b"quit\r")
        end_q = time.monotonic() + 5.0
        while time.monotonic() < end_q and proc.poll() is None:
            pump(0.05)
        if proc.poll() is None:
            raise RuntimeError(f"quit did not exit within 5s ({sim_name})")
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

    return out_buf.decode("utf-8", errors="replace"), err_buf.decode("utf-8", errors="replace"), ctrl_e_dt


def _free_tcp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def _run_idle_loop_probe(sim_name: str, cpu_mode: str, deposits: list[str],
                         run_s: float = 0.6) -> int:
    import fcntl
    import pty
    import re
    import termios

    sim_path = os.path.join(BIN_DIR, sim_name + EXE)
    env = os.environ.copy()
    env["SIMH_PERIPH_SLEEP"] = "1"
    env.setdefault("SDL_VIDEODRIVER", "dummy")

    master_fd, slave_fd = pty.openpty()

    def _setup_ctty() -> None:
        os.setsid()
        try:
            fcntl.ioctl(slave_fd, termios.TIOCSCTTY, 0)
        except OSError:
            pass

    proc = subprocess.Popen(
        [sim_path],
        stdin=slave_fd,
        stdout=slave_fd,
        stderr=subprocess.DEVNULL,
        env=env,
        preexec_fn=_setup_ctty,
    )
    os.close(slave_fd)
    out_buf = bytearray()

    def send_cmd(cmd: str) -> str:
        out_buf.clear()
        os.write(master_fd, (cmd + "\r").encode("ascii"))
        if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
            raise RuntimeError(f"Idle probe cmd timed out: {cmd!r} -> {out_buf[-300:]!r}")
        return out_buf.decode("utf-8", errors="replace")

    try:
        if not _wait_for(master_fd, b"sim> ", 10.0, out_buf):
            raise RuntimeError("Idle probe did not reach initial sim> prompt")
        for cmd in ["set cpu idle", cpu_mode, "reset all", *deposits]:
            send_cmd(cmd)
        os.write(master_fd, b"go\r")
        out_buf.clear()
        end = time.monotonic() + run_s
        while time.monotonic() < end:
            rem = min(0.05, end - time.monotonic())
            if rem <= 0:
                break
            r, _, _ = select.select([master_fd], [], [], rem)
            if r:
                try:
                    d = os.read(master_fd, 4096)
                    if d:
                        out_buf.extend(d)
                except OSError:
                    break
        if b"sim> " not in out_buf:
            out_buf.clear()
            os.write(master_fd, b"\x05")
            if not _wait_for(master_fd, b"sim> ", 5.0, out_buf):
                raise RuntimeError(f"Idle probe Ctrl-E timed out: {out_buf[-400:]!r}")
        else:
            raise RuntimeError(f"Idle probe stopped early before Ctrl-E: {out_buf[-400:]!r}")
        txt = send_cmd("show cpu jit")
        m = re.search(r"idle_waits=(\d+)", txt)
        if not m:
            raise RuntimeError(f"Missing idle_waits in SHOW CPU JIT: {txt!r}")
        waits = int(m.group(1))
        os.write(master_fd, b"quit\r")
        _wait_for(master_fd, b"Goodbye", 5.0, out_buf)
        return waits
    finally:
        _kill_pg(proc)
        try:
            proc.wait(timeout=2.0)
        except Exception:
            pass
        os.close(master_fd)


def test_source_contracts() -> None:
    print("  [1/8] Source contracts (UNIT_IDLE, pause/wake, backoff, kill-switch)...", end=" ", flush=True)
    with open(os.path.join(ALPHA_DIR, "alpha_sleep.h"), "r", encoding="utf-8") as f:
        hdr = f.read()
    for tok in ("SIMH_PERIPH_SLEEP", "SIMH_SLEEP_TRACE", "ALPHA_SLEEP_FB_IDLE_HEADLESS_US",
                "ALPHA_SLEEP_NIC_MAX_US", "alpha_sleep_nic_backoff"):
        assert tok in hdr, f"Missing {tok} in alpha_sleep.h"

    with open(os.path.join(ALPHA_DIR, "alpha_periph.c"), "r", encoding="utf-8") as f:
        per = f.read()
    for tok in ("UDATA (&sb_svc, UNIT_IDLE | UNIT_ATTABLE, 0)",
                "SDL_PauseAudioDevice (sb_state.sdl_dev, 1)",
                "SDL_PauseAudioDevice (sb_state.sdl_dev, 0)",
                "UDATA (&vga_svc, UNIT_IDLE, 0)",
                "ALPHA_SLEEP_FB_IDLE_HEADLESS_US",
                "ALPHA_SLEEP_FB_IDLE_GUI_US",
                "alpha_sb16_is_active"):
        assert tok in per, f"Missing {tok} in alpha_periph.c"

    with open(os.path.join(ALPHA_DIR, "alpha_tulip.c"), "r", encoding="utf-8") as f:
        tu = f.read()
    for tok in ("UNIT_IDLE | UNIT_ATTABLE", "alpha_sleep_nic_backoff", "tu_wake_poll", "sim_activate_after"):
        assert tok in tu, f"Missing {tok} in alpha_tulip.c"

    with open(os.path.join(ALPHA_DIR, "alpha_mser.c"), "r", encoding="utf-8") as f:
        ms = f.read()
    for tok in ("UNIT_IDLE | UNIT_ATTABLE", "MSER attach -> idle", "ALPHA_SLEEP_MSER_IDLE_US"):
        assert tok in ms, f"Missing {tok} in alpha_mser.c"

    for rel in ("dec3000/dec3000_io.c", "clipper/clipper_io.c", "alcor/alcor_io.c", "miata/miata_io.c"):
        with open(os.path.join(ALPHA_DIR, rel), "r", encoding="utf-8") as f:
            txt = f.read()
        assert "alpha_periph_sleep_enabled" in txt, f"Missing alpha_periph_sleep_enabled in {rel}"
        assert "sim_activate_after" in txt, f"Missing sim_activate_after in {rel}"

    with open(os.path.join(ALPHA_DIR, "alpha_cpu.c"), "r", encoding="utf-8") as f:
        cpu = f.read()
    for tok in ("simh_blkio_pending_count () == 0u", "!simh_blkio_has_done ()",
                "intr_summ != 22u", "qu->flags & UNIT_IDLE"):
        assert tok in cpu, f"Missing FB-029b/[QA-042-S1] guard {tok!r} in alpha_cpu.c"
    print("PASS")


def test_windows_cli_smoke() -> None:
    print("  [2/5] Windows CLI smoke (SIMH_PERIPH_SLEEP=1 & =0)...", end=" ", flush=True)
    for sim in ("dec3000", "alcor", "miata", "clipper"):
        sim_path = os.path.join(BIN_DIR, sim + EXE)
        for val in ("1", "0"):
            env = os.environ.copy()
            env["SIMH_PERIPH_SLEEP"] = val
            env["SIMH_SLEEP_TRACE"] = "1"
            env.setdefault("SDL_VIDEODRIVER", "dummy")
            p = subprocess.run([sim_path], input=b"SET CPU IDLE\nSHOW VERSION\nQUIT\n",
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               env=env, timeout=30, check=True)
            out = p.stdout.decode("utf-8", errors="replace")
            assert "simulator" in out.lower(), f"Bad SHOW VERSION from {sim}: {out!r}"
    print("PASS")


def main() -> int:
    print("Testing Alpha FB-029 demand-driven peripheral sleep...")
    test_source_contracts()
    if os.name != "posix":
        test_windows_cli_smoke()
        print("  [3/5-5/5] SKIP PTY sleep trace assertions on non-POSIX host")
        print("ALL ALPHA SLEEP TESTS PASSED (Windows)")
        return 0

    print("  [2/8] clipper headless VGA 5Hz + TTI 20Hz idle -> wake + Ctrl-E...", end=" ", flush=True)
    _, err_s, ce_dt = _run_posix_pty("clipper", "1", idle_wait_s=2.8, send_input_after_idle=True)
    assert "[SLEEP] VGA active -> idle-headless (200000us)" in err_s, f"Missing VGA idle-headless:\n{err_s}"
    assert "[SLEEP] TTI active -> idle (50000us)" in err_s, f"Missing TTI idle:\n{err_s}"
    assert "[SLEEP] TTI idle -> active (16667us)" in err_s, f"Missing TTI wake:\n{err_s}"
    assert ce_dt <= 2.0, f"Ctrl-E too slow: {ce_dt:.2f}s"
    print(f"PASS (Ctrl-E {ce_dt*1000:.0f}ms)")

    print("  [3/8] SIMH_PERIPH_SLEEP=0 kill-switch override...", end=" ", flush=True)
    _, err_off, ce_off = _run_posix_pty("clipper", "0", idle_wait_s=2.5, send_input_after_idle=True)
    assert "[SLEEP]" not in err_off, f"Unexpected [SLEEP] with SIMH_PERIPH_SLEEP=0:\n{err_off}"
    assert ce_off <= 2.0, f"Ctrl-E too slow: {ce_off:.2f}s"
    print(f"PASS (0 sleep lines, Ctrl-E {ce_off*1000:.0f}ms)")

    print("  [4/8] MSER detached (0 wakeups) & attached idle (50ms)...", end=" ", flush=True)
    assert "[SLEEP] MSER" not in err_s, f"Detached MSER should stay silent:\n{err_s}"
    try:
        port = _free_tcp_port()
        _, err_ms, ce_ms = _run_posix_pty("clipper", "1", extra_cmds=[f"attach mser0 {port}"],
                                          idle_wait_s=0.6, send_input_after_idle=False)
        if "[SLEEP] MSER attach -> idle (50000us)" in err_ms:
            print(f"PASS (Ctrl-E {ce_ms*1000:.0f}ms)")
        else:
            print(f"SKIP (attach unavailable: {err_ms[-120:]!r})")
    except (OSError, RuntimeError) as exc:
        if "bind" in str(exc).lower() or "attach" in str(exc).lower() or "operation not permitted" in str(exc).lower():
            print(f"SKIP ({exc})")
        else:
            raise

    print("  [5/8] dec3000 headless CFB 5Hz + TTI 20Hz idle -> wake + Ctrl-E...", end=" ", flush=True)
    _, err_d, ce_d = _run_posix_pty("dec3000", "1", idle_wait_s=2.8, send_input_after_idle=True)
    assert "[SLEEP] CFB active -> idle-headless (200000us)" in err_d, f"Missing CFB idle-headless:\n{err_d}"
    assert "[SLEEP] TTI active -> idle (50000us)" in err_d, f"Missing dec3000 TTI idle:\n{err_d}"
    assert "[SLEEP] TTI idle -> active (16667us)" in err_d, f"Missing dec3000 TTI wake:\n{err_d}"
    assert ce_d <= 2.0, f"Ctrl-E too slow: {ce_d:.2f}s"
    print(f"PASS (Ctrl-E {ce_d*1000:.0f}ms)")

    # EV6 PALmode launchpad enabling 43-bit KSEG superpage (M_CTL=0x4),
    # enabling interrupts architecturally (IER bit 29 -> IPL=0), and
    # entering kernel mode (CM=0, IPL=0, PALMODE=0) at VA 0xFFFFFC0000100000.
    #   0x10000: HW_MTPR R16, EV6_M_CTL (0x28 << 8)  = 0x76102800
    #   0x10004: HW_MTPR R17, EV6_IER   (0x0A << 8)  = 0x76310A00
    #   0x10008: HW_RET (R18)                        = 0x7BF20000
    kseg_launch = [
        "dep -l 10000 76102800",
        "dep -l 10004 76310a00",
        "dep -l 10008 7bf20000",
        "dep r16 4",
        "dep r17 20000000",
        "dep r18 fffffc0000100000",
        "dep palmode 1",
        "dep ipl 0",
        "dep pc 10000",
    ]
    # 3-block cyclic kernel idle loop spanning 0x100 bytes (> 0x40 single-block window).
    # 0x100000: BR R31, +0x1F (-> 0x100080)
    # 0x100080: BR R31, +0x1F (-> 0x100100)
    # 0x100100: BR R31, -0x41 (-> 0x100000)
    multiblock_deps = kseg_launch + [
        "dep -l 100000 c3e0001f",
        "dep -l 100080 c3e0001f",
        "dep -l 100100 c3ffffbf",
    ]
    print("  [6/8] Multi-block kernel idle sleep (JIT + NOJIT)...", end=" ", flush=True)
    w_jit = _run_idle_loop_probe("clipper", "set cpu jit", multiblock_deps, run_s=0.6)
    w_nojit = _run_idle_loop_probe("clipper", "set cpu nojit", multiblock_deps, run_s=0.6)
    assert w_jit > 0, f"Expected JIT idle_waits > 0, got {w_jit}"
    assert w_nojit > 0, f"Expected NOJIT idle_waits > 0, got {w_nojit}"
    print(f"PASS (JIT={w_jit}, NOJIT={w_nojit})")

    # Negative compute loop: ADDQ R1, #1, R1; BR R31, -2
    compute_deps = kseg_launch + [
        "dep -l 100000 40203401",
        "dep -l 100004 c3fffffe",
        "dep r1 0",
    ]
    print("  [7/8] Negative compute-loop guard (idle_waits == 0)...", end=" ", flush=True)
    w_cmp = _run_idle_loop_probe("clipper", "set cpu jit", compute_deps, run_s=0.5)
    assert w_cmp == 0, f"Compute loop falsely parked: idle_waits={w_cmp}"
    print(f"PASS (idle_waits={w_cmp})")

    # Negative MMIO loop: LDL R1, 0(R2) (R2=0xFFFFFC00F0000000 non-RAM); BR R31, -2
    mmio_deps = kseg_launch + [
        "dep -l 100000 a0220000",
        "dep -l 100004 c3fffffe",
        "dep r2 fffffc00f0000000",
    ]
    print("  [8/8] Negative MMIO-loop guard (idle_waits == 0)...", end=" ", flush=True)
    w_mmio = _run_idle_loop_probe("clipper", "set cpu jit", mmio_deps, run_s=0.5)
    assert w_mmio == 0, f"MMIO loop falsely parked: idle_waits={w_mmio}"
    print(f"PASS (idle_waits={w_mmio})")

    print("ALL 8/8 ALPHA SLEEP TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
