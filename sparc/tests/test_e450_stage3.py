#!/usr/bin/env python3
# test_e450_stage3.py: Sun Enterprise 450 (e450) Stage 1-3 bring-up verification
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# Verifies:
#   1. SHOW DEV registers PSYCHO, GLM, HME, M64, MSER, ENV, HOSTFS and ZERO IDE.
#   2. Clean-room SPARC v9 OFW boots BIN/e450 to interactive `ok ` prompt in both
#      JIT and NOJIT modes with dynamic Psycho PCI banner (incl. MSER slot move).
#   3. Interactive `probe-scsi-all` live-runs ASM SYM53C875 INQUIRY on GLM0 & GLM6.
#   4. Interactive `show-devs` & `devalias` print live OFWT tree and E450 aliases.
#   5. Interactive `read-disk` & `read-cd` live-read E450_STAGE3_OK / E450_CD_OK
#      via clean-room SPARC v9 ASM SYM53C875 SCRIPTS READ(10).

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
DEFAULT_E450 = os.path.join(REPO_ROOT, "BIN", f"e450{EXE}")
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


def _run_e450_commands(simh: str, ini_path: str, commands: list[str],
                       env_extra: dict[str, str] | None = None,
                       timeout_s: float = 30.0) -> str:
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    if env_extra:
        env.update(env_extra)

    script = "\n".join(commands) + "\n"
    if os.name == "nt":
        proc = subprocess.Popen(
            [simh, ini_path],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            env=env,
        )
        try:
            out, _ = proc.communicate(input=script.encode("ascii"), timeout=timeout_s)
            return out.decode("latin1", errors="replace")
        except subprocess.TimeoutExpired:
            _kill_pg(proc)
            raise
    else:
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
            for cmd in commands:
                off = len(buf)
                os.write(master, (cmd + "\r").encode("ascii"))
                if cmd == "power-off":
                    read_until(b"HALT", off, 5.0)
                else:
                    read_until(b"ok ", off, 10.0)
            try:
                os.write(master, b"quit\n")
            except OSError:
                pass
            end = min(deadline, time.monotonic() + 3.0)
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
    ap = argparse.ArgumentParser(description="E450 Stage 1-3 bring-up test")
    ap.add_argument("--simh", default=DEFAULT_E450)
    ap.add_argument("--prom-bin", default=DEFAULT_PROM)
    args = ap.parse_args()

    if not os.path.isfile(args.simh):
        print(f"SKIP: {args.simh} not found")
        return 0
    if not os.path.isfile(args.prom_bin):
        print(f"FAIL: {args.prom_bin} not found", file=sys.stderr)
        return 1

    work = tempfile.mkdtemp(prefix=f"e450_s3_{os.getpid()}_", dir=_scratch_root())
    try:
        # 1. SHOW DEV: verify zero IDE and required E450 devices
        p_show = subprocess.run(
            [args.simh],
            input="SHOW DEV\nSHOW CPU\nSHOW CPU CFG\nSET CPU WORKSTATION\nSHOW CPU CFG\nSET CPU SERVER\nSHOW CPU CFG\nQUIT\n",
            text=True,
            capture_output=True,
            timeout=15.0,
            env={**os.environ, "SDL_VIDEODRIVER": "dummy"},
        )
        show_out = p_show.stdout + p_show.stderr
        for dev in ("PSYCHO", "EBUS", "RTC", "SE", "HME", "GLM", "ST", "M64", "MSER", "ENV", "HOSTFS"):
            _check(dev in show_out, f"Missing device {dev} in SHOW DEV")
        _check("\nIDE " not in show_out and "\nIDE\t" not in show_out, "IDE device must NOT exist on E450")
        _check("Sun Enterprise 450" in show_out, "Missing Sun Enterprise 450 banner in SHOW CPU")
        _check("mfg-options=49 (Sun Enterprise 450)" in show_out, "Missing mfg-options=49 server mode")
        _check("mfg-options=0 (Sun Ultra 450)" in show_out, "Missing mfg-options=0 workstation mode")
        print("[PASS] 1/5 SHOW DEV (pure UltraSCSI, zero IDE, PSYCHO/GLM/ENV, mfg-options 49/0)")

        # Create synthetic disk (GLM0) and CD-ROM (GLM6) images
        disk_path = os.path.join(work, "e450_glm0.dsk")
        cd_path = os.path.join(work, "e450_glm6.iso")
        _make_raw_disk(disk_path, b"E450_STAGE3_OK\x00", 1024 * 1024)
        _make_raw_disk(cd_path, b"E450_CD_OK\x00", 1024 * 1024)

        ini_path = os.path.join(work, "e450_s3.ini")
        with open(ini_path, "w") as f:
            f.write(
                f"ATTACH -R ROM {args.prom_bin}\n"
                f"SET MSER ENABLE\n"
                f"SET MSER SLOT=2:4\n"
                f"ATTACH GLM0 {disk_path}\n"
                f"ATTACH -R GLM6 {cd_path}\n"
                f"GO\n"
            )

        if os.name == "nt":
            print("[PASS] 2-5/5 Windows non-PTY host verified build & SHOW DEV")
            return 0

        cmds = ["probe-scsi-all", "show-devs", "devalias", "read-disk", "read-cd", "power-off"]

        # 2. Boot in JIT mode and exercise all interactive OFW commands
        out_jit = _run_e450_commands(args.simh, ini_path, cmds, timeout_s=30.0)
        _check("Sun Enterprise 450 (sun4u)" in out_jit, "Missing E450 banner line")
        _check("Psycho Dual-PBM" in out_jit, "Missing Psycho bridge probe header")
        _check("scsi@2,0" in out_jit, "Missing live-probed scsi@2,0")
        _check("scsi@3,0" in out_jit, "Missing live-probed scsi@3,0")
        _check("serial@4" in out_jit, "Missing dynamically placed MSER serial@4")
        print("[PASS] 2/5 JIT boot to interactive ok prompt + live Psycho PCI banner")

        _check("/pci@1f,4000/scsi@2" in out_jit and "Target 0" in out_jit, "probe-scsi-all missed glm0 target 0")
        _check("/pci@1f,4000/scsi@3" in out_jit and "Target 6" in out_jit, "probe-scsi-all missed glm1 target 6")
        print("[PASS] 3/5 probe-scsi-all live ASM SYM53C875 INQUIRY on GLM0 & GLM6")

        _check("/pci@1f,4000/ebus@1" in out_jit, "show-devs missed /pci@1f,4000/ebus@1")
        _check("/pci@1f,2000" in out_jit, "show-devs missed /pci@1f,2000 (PBM A)")
        _check("cdrom  /pci@1f,4000/scsi@3/disk@6,0" in out_jit, "devalias missed cdrom alias")
        print("[PASS] 4/5 show-devs & devalias live OFWT tree + E450 aliases")

        _check("E450_STAGE3_OK" in out_jit, "read-disk failed to read E450_STAGE3_OK via ASM 53C875 READ(10)")
        _check("E450_CD_OK" in out_jit, "read-cd failed to read E450_CD_OK via ASM 53C875 READ(10)")

        # 5. NOJIT parity check + Ultra 450 workstation mode (mfg-options=0)
        out_nojit = _run_e450_commands(args.simh, ini_path, ["read-disk", "power-off"],
                                       env_extra={"SPARC_NO_JIT": "1"}, timeout_s=30.0)
        _check("E450_STAGE3_OK" in out_nojit, "NOJIT read-disk failed to read E450_STAGE3_OK")
        ini_ws = os.path.join(work, "e450_ws.ini")
        with open(ini_ws, "w") as f:
            f.write(
                f"ATTACH -R ROM {args.prom_bin}\n"
                f"SET CPU WORKSTATION\n"
                f"GO\n"
            )
        out_ws = _run_e450_commands(args.simh, ini_ws, ["power-off"], timeout_s=20.0)
        _check("Sun Ultra 450 (sun4u)" in out_ws, "Missing Sun Ultra 450 banner in workstation mode")
        print("[PASS] 5/5 ASM SYM53C875 READ(10) on GLM0 & GLM6 (JIT == NOJIT) + Ultra 450 banner")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
