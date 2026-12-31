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

import atexit
import os
import signal
import subprocess
import sys
import threading

_procs_lock = threading.Lock()
_active_procs: set[subprocess.Popen] = set()


def kill_proc_tree(proc: subprocess.Popen) -> None:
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


def popen_tracked(cmd, **kwargs) -> subprocess.Popen:
    kwargs.setdefault("start_new_session", True)
    proc = subprocess.Popen(cmd, **kwargs)
    with _procs_lock:
        _active_procs.add(proc)
    return proc


def safe_close_proc(proc: subprocess.Popen) -> None:
    with _procs_lock:
        _active_procs.discard(proc)
    kill_proc_tree(proc)
    try:
        proc.wait(timeout=2.0)
    except Exception:
        pass


def _cleanup_all() -> None:
    with _procs_lock:
        procs = list(_active_procs)
        _active_procs.clear()
    for p in procs:
        kill_proc_tree(p)


def install_watchdog(timeout_s: float, label: str = "test") -> threading.Timer:
    atexit.register(_cleanup_all)

    def _on_timeout() -> None:
        sys.stderr.write(f"\n[TIMEOUT] {label} exceeded {timeout_s:.0f}s\n")
        sys.stderr.flush()
        _cleanup_all()
        os._exit(124)

    t = threading.Timer(timeout_s, _on_timeout)
    t.daemon = True
    t.start()
    return t
