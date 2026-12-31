#!/usr/bin/env python3
# test_timeout.py: Hard Wall-Clock Watchdog & Process-Group Cleanup Helper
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

import atexit
import os
import signal
import subprocess
import sys
import threading
import time
from typing import Optional

_procs_lock = threading.Lock()
_active_procs: set[subprocess.Popen] = set()


def kill_proc_tree(proc: subprocess.Popen) -> None:
    """Forcefully terminate a tracked child process and its process group."""
    if proc.poll() is not None:
        return
    try:
        os.killpg(proc.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError, OSError):
        pass
    try:
        proc.kill()
    except OSError:
        pass


def popen_tracked(cmd, **kwargs) -> subprocess.Popen:
    """Launch a subprocess in its own session and register it for watchdog cleanup."""
    kwargs.setdefault("start_new_session", True)
    proc = subprocess.Popen(cmd, **kwargs)
    with _procs_lock:
        _active_procs.add(proc)
    return proc


def is_pid_alive(pid: int) -> bool:
    """Return True if a process with this PID still exists."""
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def assert_pid_dead(pid: int, timeout: float = 5.0) -> None:
    """Poll until PID (and its process group) is dead, or raise AssertionError."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        pg_alive = True
        try:
            os.killpg(pid, 0)
        except (ProcessLookupError, PermissionError, OSError):
            pg_alive = False
        if not is_pid_alive(pid) and not pg_alive:
            return
        time.sleep(0.05)
    raise AssertionError(f"Simulator process PID {pid} is still alive after test cleanup!")


def safe_close_proc(proc: subprocess.Popen, master: Optional[int] = None, verify_dead: bool = True) -> None:
    """Close PTY master (if any) and terminate/reap a tracked subprocess without hanging."""
    with _procs_lock:
        _active_procs.discard(proc)
    if master is not None:
        try:
            os.close(master)
        except OSError:
            pass
    pid = proc.pid
    if proc.poll() is None:
        try:
            proc.terminate()
        except OSError:
            pass
        try:
            proc.wait(timeout=1.5)
        except subprocess.TimeoutExpired:
            kill_proc_tree(proc)
            try:
                proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                pass
    try:
        os.killpg(pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError, OSError):
        pass
    if verify_dead:
        assert proc.poll() is not None, f"Simulator process PID {pid} was not reaped (zombie)!"
        assert_pid_dead(pid, timeout=5.0)


def break_to_sim(proc: subprocess.Popen, master: int, wait_fn, timeout: float = 10.0, mark: int = 0) -> bool:
    """Break a running SIMH simulator back to the sim> prompt.

    Sends Ctrl-E (0x05) over the PTY first. On Linux builds without SDL2,
    sim_console.c sets termios VINTR=0x05; when popen_tracked() uses
    start_new_session=True without a controlling TTY, the PTY line discipline
    swallows 0x05 instead of raising SIGINT. Fall back to sending SIGINT
    directly so scp.c's int_handler sets stop_cpu = TRUE.
    """
    if wait_fn(b"sim>", 0.05, mark):
        return True
    os.write(master, b"\x05")
    if wait_fn(b"sim>", min(1.5, timeout), mark):
        return True
    if proc.poll() is None:
        try:
            proc.send_signal(signal.SIGINT)
        except OSError:
            pass
    return wait_fn(b"sim>", max(1.0, timeout - 1.5), mark)


def _cleanup_remaining_procs() -> None:
    with _procs_lock:
        procs = list(_active_procs)
    for p in procs:
        safe_close_proc(p, verify_dead=False)


atexit.register(_cleanup_remaining_procs)


def install_watchdog(default_seconds: float, label: str = "") -> threading.Timer:
    """Start a daemon wall-clock timer that kills all tracked children and exits 124."""
    timeout_s = default_seconds
    env_val = os.environ.get("MIPS_TEST_TIMEOUT", "").strip()
    if env_val:
        try:
            parsed = float(env_val)
            if parsed > 0:
                timeout_s = parsed
        except ValueError:
            pass

    tag = label or "test"

    def _on_timeout() -> None:
        try:
            sys.stdout.flush()
        except Exception:
            pass
        try:
            sys.stderr.write(
                f"\n[TIMEOUT] {tag}: exceeded {timeout_s:.1f}s hard wall-clock limit; killing child processes\n"
            )
            sys.stderr.flush()
        except Exception:
            pass
        with _procs_lock:
            procs = list(_active_procs)
        for p in procs:
            kill_proc_tree(p)
            try:
                p.wait(timeout=1.0)
            except (subprocess.TimeoutExpired, OSError):
                pass
        os._exit(124)

    timer = threading.Timer(timeout_s, _on_timeout)
    timer.daemon = True
    timer.start()
    return timer
