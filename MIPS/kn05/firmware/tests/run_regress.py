#!/usr/bin/env python3
# run_regress.py: Timed MIPS Regression Suite Runner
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
import signal
import subprocess
import sys
import time

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.normpath(os.path.join(FW_DIR, "..", "..", ".."))


def _kill_pg(proc: subprocess.Popen) -> None:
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


def main() -> int:
    ap = argparse.ArgumentParser(description="Run MIPS regression tests with hard wall-clock timeouts.")
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", "ds5900"))
    ap.add_argument("--rex-bin", default=os.path.join(FW_DIR, "build", "kn05_rex.bin"))
    ap.add_argument("--per-test-timeout", type=float, default=None)
    ap.add_argument("--total-timeout", type=float, default=None)
    ap.add_argument("--keep-going", action="store_true")
    ap.add_argument("--only", nargs="*", default=None, help="Run only tests matching these substrings")
    args = ap.parse_args()

    per_test_override = args.per_test_timeout
    if per_test_override is None:
        env_t = os.environ.get("MIPS_TEST_TIMEOUT", "").strip()
        if env_t:
            per_test_override = float(env_t)

    total_timeout = args.total_timeout
    if total_timeout is None:
        env_tot = os.environ.get("MIPS_REGRESS_TIMEOUT", "").strip()
        total_timeout = float(env_tot) if env_tot else 900.0

    suite = [
        ("test_mips_asm", "test_mips_asm.py", [], 30.0),
        ("run_mips_tests", "run_mips_tests.py", ["--simh", args.simh, "--rex-bin", args.rex_bin], 60.0),
        ("test_mips_fb", "test_mips_fb.py", [], 180.0),
        ("test_netbsd_boot", "test_netbsd_boot.py", [], 180.0),
        ("test_ultrix_boot", "test_ultrix_boot.py", [], 180.0),
        ("test_3max_boot", "test_3max_boot.py", [], 120.0),
        ("test_ioasic_family", "test_ioasic_family.py", [], 240.0),
        ("test_pmax_mipsmate_boot", "test_pmax_mipsmate_boot.py", [], 120.0),
        ("test_mipsfair_boot", "test_mipsfair_boot.py", [], 120.0),
        ("test_isis_boot", "test_isis_boot.py", [], 180.0),
        ("test_news5000_boot", "test_news5000_boot.py", [], 180.0),
        ("test_ip22_boot", "test_ip22_boot.py", [], 480.0),
        ("test_hostfs", "test_hostfs.py", [], 120.0),
    ]

    if args.only:
        suite = [t for t in suite if any(sub in t[0] or sub in t[1] for sub in args.only)]
        if not suite:
            print("No tests matched --only filter.", file=sys.stderr)
            return 2

    suite_start = time.monotonic()
    suite_deadline = suite_start + total_timeout
    results: list[tuple[str, str, float, int]] = []
    active_proc: subprocess.Popen | None = None

    try:
        for idx, (name, script, extra_args, default_t) in enumerate(suite):
            remaining = suite_deadline - time.monotonic()
            if remaining <= 0:
                print(f"\n[TIMEOUT] Suite exceeded total limit ({total_timeout:.0f}s)", file=sys.stderr, flush=True)
                for rem_name, _, _, _ in suite[idx:]:
                    results.append((rem_name, "TIMEOUT", 0.0, 124))
                break

            test_timeout = per_test_override if per_test_override is not None else default_t
            eff_timeout = min(test_timeout, remaining)
            script_path = os.path.join(TESTS_DIR, script)
            env = os.environ.copy()
            env["MIPS_TEST_TIMEOUT"] = f"{eff_timeout:.3f}"

            print(f"\n=== [{idx + 1}/{len(suite)}] {name} (timeout={eff_timeout:.1f}s) ===", flush=True)
            t0 = time.monotonic()
            active_proc = subprocess.Popen(
                [sys.executable, script_path, *extra_args],
                start_new_session=True,
                env=env,
            )
            try:
                rc = active_proc.wait(timeout=eff_timeout)
                elapsed = time.monotonic() - t0
                status = "PASS" if rc == 0 else ("TIMEOUT" if rc == 124 else "FAIL")
                results.append((name, status, elapsed, rc))
            except subprocess.TimeoutExpired:
                elapsed = time.monotonic() - t0
                print(f"[TIMEOUT] {name} exceeded {eff_timeout:.1f}s; killing process group", file=sys.stderr, flush=True)
                _kill_pg(active_proc)
                try:
                    active_proc.wait(timeout=5.0)
                except subprocess.TimeoutExpired:
                    pass
                results.append((name, "TIMEOUT", elapsed, 124))
            finally:
                pid = active_proc.pid
                try:
                    os.killpg(pid, signal.SIGKILL)
                except (ProcessLookupError, PermissionError, OSError):
                    pass
                if active_proc.poll() is None:
                    try:
                        active_proc.wait(timeout=3.0)
                    except subprocess.TimeoutExpired:
                        pass
                try:
                    os.kill(pid, 0)
                    print(f"[ERROR] {name}: child PID {pid} still alive after cleanup!", file=sys.stderr, flush=True)
                    if results and results[-1][0] == name:
                        results[-1] = (name, "FAIL", results[-1][2], 1)
                except ProcessLookupError:
                    pass
                active_proc = None

            if results[-1][1] != "PASS" and not args.keep_going:
                break
    except KeyboardInterrupt:
        if active_proc is not None:
            _kill_pg(active_proc)
            try:
                active_proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                pass
        print("\nInterrupted.", file=sys.stderr)
        return 130

    total_elapsed = time.monotonic() - suite_start
    print("\n=== MIPS Regression Summary ===", flush=True)
    for name, status, elapsed, rc in results:
        print(f"  [{status:7s}] {name:24s} {elapsed:6.1f}s (rc={rc})")
    print(f"Total elapsed: {total_elapsed:.1f}s", flush=True)

    if any(status == "FAIL" for _, status, _, _ in results):
        for _, status, _, rc in results:
            if status == "FAIL":
                return rc if rc != 0 else 1
    if any(status == "TIMEOUT" for _, status, _, _ in results):
        return 124
    return 0


if __name__ == "__main__":
    sys.exit(main())
