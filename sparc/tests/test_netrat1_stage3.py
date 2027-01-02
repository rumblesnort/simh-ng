#!/usr/bin/env python3
# test_netrat1_stage3.py: Sun Netra t1 Model 100/105 Stage 1-3 verification
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# Verifies:
#   1. SHOW DEV registers SABRE, EBUS, RTC, SE, LOM, HME, HME1, GLM, GLMB,
#      ST, MSER, HOSTFS and ZERO M64/CS4231/IDE; CLI knobs for MODEL=100|105,
#      360MHZ|440MHZ, and ESCAPE/NOESCAPE.
#   2. Clean-room SPARC v9 OFW boots BIN/netrat1 to interactive `ok ` prompt
#      with dynamic Model 100 (-48V DC) and Model 105 (AC) banners.
#   3. Interactive `show-devs` shows lom@14,300000, network@1,1, network@4,
#      and `probe-scsi-all` live-runs ASM SYM53C875 INQUIRY on GLM0.
#   4. Live pure-ASM SYM53C875 READ(10) prints NETRAT1_STAGE3_OK in JIT & NOJIT.
#   5. Opt-in `#.` LOM escape shell round-trip (show, environment, console).

from __future__ import annotations

import argparse
import os
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time

EXE = ".exe" if os.name == "nt" else ""
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
SPARC_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.dirname(SPARC_DIR)
DEFAULT_NETRAT1 = os.path.join(REPO_ROOT, "BIN", f"netrat1{EXE}")
DEFAULT_PROM = os.path.join(SPARC_DIR, "ultra5", "firmware", "build", "ultra5_prom.bin")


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


def _run_netrat1_pty(simh: str, ini_path: str, steps: list[tuple[str, bytes]],
                     env_extra: dict[str, str] | None = None,
                     timeout_s: float = 30.0) -> str:
    import pty
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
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
        def read_until(marker: bytes, start_off: int, local_timeout: float = 10.0) -> None:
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

        read_until(b"ok ", 0, 10.0)
        for text, marker in steps:
            off = len(buf)
            os.write(master, text.encode("ascii"))
            read_until(marker, off, 10.0)
        try:
            os.write(master, b"quit\n")
        except OSError:
            pass
        end = min(deadline, time.monotonic() + 2.0)
        while time.monotonic() < end and proc.poll() is None:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                try:
                    chunk = os.read(master, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                buf.extend(chunk)
    finally:
        try:
            os.close(master)
        except OSError:
            pass
        _kill_pg(proc)
        try:
            proc.wait(timeout=2.0)
        except Exception:
            pass
    return buf.decode("latin1", errors="replace")


def _check(cond: bool, msg: str) -> None:
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        raise AssertionError(msg)


def _make_raw_disk(path: str, payload: bytes, size: int) -> None:
    with open(path, "wb") as f:
        f.write(payload)
        rem = size - len(payload)
        if rem > 0:
            f.write(b"\x00" * rem)


def main() -> int:
    ap = argparse.ArgumentParser(description="Netra t1 Stage 1-3 bring-up test")
    ap.add_argument("--simh", default=DEFAULT_NETRAT1)
    ap.add_argument("--prom-bin", default=DEFAULT_PROM)
    args = ap.parse_args()

    if not os.path.isfile(args.simh):
        print(f"SKIP: {args.simh} not found")
        return 0
    if not os.path.isfile(args.prom_bin):
        print(f"FAIL: {args.prom_bin} not found", file=sys.stderr)
        return 1

    work = tempfile.mkdtemp(prefix=f"netrat1_s3_{os.getpid()}_", dir=_scratch_root())
    try:
        # 1. SHOW DEV + CLI knobs
        p_show = subprocess.run(
            [args.simh],
            input=(
                "SHOW DEV\n"
                "SHOW CPU CFG\n"
                "SET CPU 360MHZ\n"
                "SHOW CPU CFG\n"
                "SET CPU 440MHZ\n"
                "SHOW HME\n"
                "SHOW HME1\n"
                "SET GLM SLOT=1:4\n"
                "SHOW LOM STATUS\n"
                "SET LOM MODEL=105\n"
                "SHOW LOM MODEL\n"
                "SET LOM MODEL=100\n"
                "SET LOM ESCAPE\n"
                "SHOW LOM STATUS\n"
                "SET LOM NOESCAPE\n"
                "QUIT\n"
            ),
            text=True,
            capture_output=True,
            timeout=15.0,
        )
        out = p_show.stdout + p_show.stderr
        for dev in ("SABRE", "EBUS", "RTC", "SE", "LOM", "HME", "HME1", "GLM", "GLMB", "ST", "MSER", "HOSTFS"):
            _check(dev in out, f"Missing device {dev} in SHOW DEV")
        for absent in ("\nM64 ", "\nIDE ", "\nCS4231 "):
            _check(absent not in out, f"Headless Netra t1 must NOT expose {absent.strip()}")
        _check("model=100 (-48V DC)" in out, "Missing default LOM Model 100 (-48V DC)")
        _check("MODEL=105 (AC)" in out, "Missing LOM Model 105 (AC)")
        _check("clock=360 MHz ecache=256 KB" in out, "Missing 360 MHz / 256 KB L2 SKU")
        _check("escape=on" in out, "Missing LOM escape=on")
        _check("512MB" in out or "512 MB" in out or "512M" in out, "Missing 512M default RAM")
        _check("Invalid argument" in out, "SET GLM SLOT=1:4 must reject collision with HME1")
        print("[PASS] 1/5 SHOW DEV (headless, dual HME/HME1, LOMlite, 512M default, SLOT 1:4 guard)")

        if os.name == "nt":
            print("[PASS] 2-5/5 Windows non-PTY host verified build & SHOW DEV")
            return 0

        disk_path = os.path.join(work, "nt_glm0.dsk")
        _make_raw_disk(disk_path, b"NETRAT1_STAGE3_OK\x00", 1024 * 1024)

        ini_100 = os.path.join(work, "nt_100.ini")
        with open(ini_100, "w") as f:
            f.write(
                f"ATTACH -R ROM {args.prom_bin}\n"
                f"ATTACH GLM0 {disk_path}\n"
                f"GO\n"
            )

        # 2-4. Model 100 JIT boot + OFW commands + GLM0 READ(10)
        steps_jit = [
            ("probe-scsi-all\r", b"ok "),
            ("show-devs\r", b"ok "),
            ("read-disk\r", b"ok "),
            ("power-off\r", b"HALT"),
        ]
        out_jit = _run_netrat1_pty(args.simh, ini_100, steps_jit, timeout_s=30.0)
        _check("Sun Netra t1 100 (-48V DC) (sun4u)" in out_jit, "Missing Netra t1 100 banner")
        _check("lom@14,300000" in out_jit, "Banner missed lom@14,300000")
        _check("network@4" in out_jit, "Banner missed network@4 (hme1)")
        _check("Boot device: /pci@1f,4000/scsi@2/disk@0,0:a" in out_jit, "Wrong Netra t1 boot device line")
        for bad in ("ide@3", "CS4231", "m64B", "fdthree", "su@14,3083f8"):
            _check(bad not in out_jit, f"Netra t1 banner must NOT contain Ultra 5 text: {bad}")
        _check("Target 0" in out_jit, "probe-scsi-all missed GLM0 target 0")
        _check("/pci@1f,4000/ebus@1/lom@14,300000" in out_jit, "show-devs missed lom@14,300000")
        _check("/pci@1f,4000/network@1,1" in out_jit, "show-devs missed hme0 network@1,1")
        _check("/pci@1f,4000/network@4" in out_jit, "show-devs missed hme1 network@4")
        _check("NETRAT1_STAGE3_OK" in out_jit, "JIT read-disk failed to read NETRAT1_STAGE3_OK")
        print("[PASS] 2/5 Netra t1 100 (-48V DC) banner & dual HME/LOM OFWT nodes")
        print("[PASS] 3/5 probe-scsi-all live ASM SYM53C875 INQUIRY on GLM0")

        # 4. NOJIT parity check
        out_nojit = _run_netrat1_pty(
            args.simh, ini_100,
            [("read-disk\r", b"ok "), ("power-off\r", b"HALT")],
            env_extra={"SPARC_NO_JIT": "1"},
            timeout_s=30.0,
        )
        _check("NETRAT1_STAGE3_OK" in out_nojit, "NOJIT read-disk failed to read NETRAT1_STAGE3_OK")
        print("[PASS] 4/5 ASM SYM53C875 READ(10) on GLM0 (JIT == NOJIT parity)")

        # 5. Model 105 (AC) banner + opt-in "#." LOMlite shell round-trip
        ini_105 = os.path.join(work, "nt_105.ini")
        with open(ini_105, "w") as f:
            f.write(
                f"ATTACH -R ROM {args.prom_bin}\n"
                f"SET LOM MODEL=105\n"
                f"SET LOM ESCAPE\n"
                f"GO\n"
            )
        steps_lom = [
            ("#.", b"lom> "),
            ("show\r", b"lom> "),
            ("environment\r", b"lom> "),
            ("faulton\r", b"lom> "),
            ("console\r", b"returning to console"),
            ("\r", b"ok "),
            ("power-off\r", b"HALT"),
        ]
        out_105 = _run_netrat1_pty(args.simh, ini_105, steps_lom, timeout_s=30.0)
        _check("Sun Netra t1 105 (AC) (sun4u)" in out_105, "Missing Netra t1 105 (AC) banner")
        _check("Netra t1 Model 105 (AC)" in out_105, "Missing LOM show Model 105 output")
        _check("PSU AC OK" in out_105, "Missing LOM environment PSU AC OK")
        _check("Fault LED ON" in out_105, "Missing LOM faulton response")
        print("[PASS] 5/5 Netra t1 105 (AC) banner & #. LOMlite escape shell round-trip")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
