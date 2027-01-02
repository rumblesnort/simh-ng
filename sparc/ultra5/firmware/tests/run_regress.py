#!/usr/bin/env python3
# run_regress.py: Timed SPARC Regression Suite Runner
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

import argparse
import os
import signal
import subprocess
import sys
import time

EXE = ".exe" if os.name == "nt" else ""
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.normpath(os.path.join(FW_DIR, "..", "..", ".."))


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


def main() -> int:
    ap = argparse.ArgumentParser(description="Run SPARC regression tests with hard wall-clock timeouts.")
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", f"ultra5{EXE}"))
    ap.add_argument("--prom-bin", default=os.path.join(FW_DIR, "build", "ultra5_prom.bin"))
    ap.add_argument("--per-test-timeout", type=float, default=None)
    ap.add_argument("--total-timeout", type=float, default=300.0)
    ap.add_argument("--keep-going", action="store_true")
    args = ap.parse_args()

    suite = [
        ("test_sparc_asm", "test_sparc_asm.py", [], 30.0),
        ("run_sparc_tests", "run_sparc_tests.py", ["--simh", args.simh, "--prom-bin", args.prom_bin], 180.0),
        ("test_sparc_jit_tlb", "test_sparc_jit_tlb.py", ["--simh", args.simh], 60.0),
        ("test_ultra5_hw", "test_ultra5_hw.py", ["--simh", args.simh], 60.0),
        ("test_ultra5_mser", "test_ultra5_mser.py", ["--simh", args.simh], 60.0),
        ("test_ultra5_clip", "test_ultra5_clip.py", ["--simh", args.simh], 60.0),
        ("test_ultra5_banner", "test_ultra5_banner.py", ["--simh", args.simh, "--prom-bin", args.prom_bin], 60.0),
        ("test_ultra5_bus_probe", "test_ultra5_bus_probe.py", ["--simh", args.simh, "--prom-bin", args.prom_bin], 60.0),
        ("test_simh_blkio", "test_simh_blkio.py", [], 60.0),
        ("test_ultra5_sleep", "test_ultra5_sleep.py", ["--simh", args.simh, "--prom-bin", args.prom_bin], 60.0),
        ("test_ultra5_glm", "test_ultra5_glm.py", ["--simh", args.simh, "--prom-bin", args.prom_bin], 90.0),
        ("test_simh_zblk", "test_simh_zblk.py", ["--simh", args.simh, "--prom-bin", args.prom_bin], 90.0),
        ("test_e450_stage3", os.path.join(REPO_ROOT, "sparc", "tests", "test_e450_stage3.py"),
         ["--simh", os.path.join(REPO_ROOT, "BIN", f"e450{EXE}"), "--prom-bin", args.prom_bin], 90.0),
        ("test_e450_iommu", os.path.join(REPO_ROOT, "sparc", "tests", "test_e450_iommu.py"),
         [], 60.0),
        ("test_e450_smp", "test_e450_smp.py",
         ["--simh", os.path.join(REPO_ROOT, "BIN", f"e450{EXE}"),
          "--ultra5", args.simh, "--prom-bin", args.prom_bin], 120.0),
        ("test_netrat1_stage3", os.path.join(REPO_ROOT, "sparc", "tests", "test_netrat1_stage3.py"),
         ["--simh", os.path.join(REPO_ROOT, "BIN", f"netrat1{EXE}"), "--prom-bin", args.prom_bin], 90.0),
    ]

    suite_start = time.monotonic()
    suite_deadline = suite_start + args.total_timeout
    results: list[tuple[str, str, float, int]] = []

    for name, script, extra_args, default_t in suite:
        remaining = suite_deadline - time.monotonic()
        if remaining <= 0:
            results.append((name, "TIMEOUT", 0.0, 124))
            break
        t_lim = args.per_test_timeout if args.per_test_timeout is not None else default_t
        t_lim = min(t_lim, remaining)
        cmd = [sys.executable, os.path.join(TESTS_DIR, script), *extra_args]
        print(f"=== [{name}] (timeout {t_lim:.0f}s) ===", flush=True)
        t0 = time.monotonic()
        proc = subprocess.Popen(cmd, start_new_session=True)
        try:
            rc = proc.wait(timeout=t_lim)
            dt = time.monotonic() - t0
            status = "PASS" if rc == 0 else "FAIL"
            results.append((name, status, dt, rc))
            if rc != 0 and not args.keep_going:
                break
        except subprocess.TimeoutExpired:
            _kill_pg(proc)
            dt = time.monotonic() - t0
            results.append((name, "TIMEOUT", dt, 124))
            if not args.keep_going:
                break

    print("\n=== SPARC Regression Summary ===")
    failed = 0
    for name, status, dt, rc in results:
        print(f"  {name:24s} {status:8s} ({dt:.2f}s, rc={rc})")
        if status != "PASS":
            failed += 1
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
