#!/usr/bin/env python3
# test_ultra5_banner.py: Verify dynamic OFW boot banner and Mach64 splash (FB-021)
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
import re
import signal
import subprocess
import sys
import tempfile
import time

EXE = ".exe" if os.name == "nt" else ""
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.normpath(os.path.join(FW_DIR, "..", "..", ".."))
SCRATCH_ROOT = os.path.join(os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas"), "sparc")


def _run_simh(simh: str, commands: list[str], timeout: float = 20.0) -> tuple[int, str, str]:
    script = "\n".join(commands) + "\n"
    proc = subprocess.Popen(
        [simh],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    try:
        out, err = proc.communicate(script, timeout=timeout)
        return proc.returncode, out, err
    except subprocess.TimeoutExpired:
        if hasattr(os, "killpg") and hasattr(signal, "SIGKILL"):
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
        proc.kill()
        raise


def main() -> int:
    ap = argparse.ArgumentParser(description="Test dynamic Ultra 5 OFW banner & M64 splash.")
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", f"ultra5{EXE}"))
    ap.add_argument("--prom-bin", default=os.path.join(FW_DIR, "build", "ultra5_prom.bin"))
    args = ap.parse_args()

    work_dir = SCRATCH_ROOT if os.path.isdir(SCRATCH_ROOT) else None
    with tempfile.TemporaryDirectory(prefix="u5_ban_", dir=work_dir) as td:
        dummy_disk = os.path.join(td, "dummy_ide0.img")
        snap_ppm = os.path.join(td, "m64_splash.ppm")
        # 16 MB dummy disk image (32768 sectors -> "16 MB")
        with open(dummy_disk, "wb") as f:
            f.seek(16 * 1024 * 1024 - 1)
            f.write(b"\x00")

        # 1. Default 256M, MSER disabled, no IDE attached, check M64 splash snapshot
        rc, out_a, err_a = _run_simh(args.simh, [
            "set cpu 256M",
            "set mser disable",
            f"attach rom {args.prom_bin}",
            "reset all",
            f"set m64 snapshot={snap_ppm}",
            "run",
            "quit",
        ])
        assert rc == 0, f"run A failed rc={rc} err={err_a}"
        assert "simh-ng Sun Ultra 5 (sun4u) Clean-Room Open Firmware" in out_a, out_a
        assert "BSD 3-Clause License" in out_a, out_a
        assert "256 MB memory installed." in out_a, out_a
        assert "Bank 0: 128 MB" in out_a and "Bank 1: 128 MB" in out_a, out_a
        assert "pci1415,9501" not in out_a, f"MSER should be omitted when disabled:\n{out_a}"
        assert "SIMH-NG VIRTUAL DISK" not in out_a, f"Unattached IDE disk should be omitted:\n{out_a}"
        assert "SIMH-NG VIRTUAL CDROM" not in out_a, f"Unattached IDE cdrom should be omitted:\n{out_a}"
        assert "ok " in out_a, f"Missing ok prompt:\n{out_a}"
        assert "M64 SNAPSHOT:" in out_a, f"Missing M64 snapshot line:\n{out_a}"
        m = re.search(r"nz_pixels=(\d+)", out_a)
        assert m and int(m.group(1)) > 5000, f"Expected non-zero M64 splash pixels, got: {out_a}"
        assert os.path.isfile(snap_ppm) and os.path.getsize(snap_ppm) > 100000
        print(f"[PASS] banner_256m_nomser_splash (nz_pixels={m.group(1)})")

        # 2. 512M, MSER enabled, 16 MB IDE0 attached, SCREENCONS
        rc, out_b, err_b = _run_simh(args.simh, [
            "set cpu 512M",
            "set mser enable",
            "set m64 screencons",
            f"attach ide0 {dummy_disk}",
            f"attach rom {args.prom_bin}",
            "reset all",
            "run",
            "quit",
        ])
        assert rc == 0, f"run B failed rc={rc} err={err_b}"
        assert "512 MB memory installed." in out_b, out_b
        assert "Bank 0: 256 MB" in out_b and "Bank 1: 256 MB" in out_b, out_b
        assert "pci1415,9501" in out_b, f"MSER missing when enabled:\n{out_b}"
        assert "/disk@0,0" in out_b and "16 MB" in out_b, f"Attached IDE0 missing:\n{out_b}"
        assert "output-device    screen" in out_b, f"SCREENCONS not reflected:\n{out_b}"
        assert "Console: /pci@1f,0/pci@1,1/SUNW,m64B@2 (1152x900)" in out_b, out_b
        assert "ok " in out_b, out_b
        print("[PASS] banner_512m_mser_ide0_screencons")

        # Print sample of the actual rendered dynamic banner for inspection
        idx = out_b.find("simh-ng Sun Ultra 5")
        if idx >= 0:
            sample = out_b[idx:]
            end = sample.find("ok ")
            if end >= 0:
                sample = sample[:end + 3]
            print("\n--- SAMPLE DYNAMIC OFW BANNER (512M + MSER + IDE0 + SCREENCONS) ---")
            print(sample)
            print("--- END SAMPLE ---")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
