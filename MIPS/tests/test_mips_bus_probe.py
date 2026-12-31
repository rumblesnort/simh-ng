#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""FB-025 dynamic bus/slot/device & FB-030 live storage preset probe test."""

import os
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
MIPS_DIR = os.path.join(REPO_ROOT, "MIPS")
BIN_DIR = os.path.join(REPO_ROOT, "BIN")
EXE = ".exe" if os.name == "nt" else ""


def check_banner_source_contract() -> None:
    banner_c = os.path.join(MIPS_DIR, "mips_banner.c")
    with open(banner_c, "r", encoding="utf-8") as f:
        src = f.read()
    for banned in ("SIMH-NG VIRTUAL DISK", "SIMH-NG VIRTUAL CDROM", "SIMH-NG VIRTUAL TAPE"):
        # Allow MSCP legacy lines only if present outside bn_probe_rz; check SCSI lines are clean.
        assert f"5/rz%u/   {banned}" not in src, f"Hardcoded SCSI string {banned} left in mips_banner.c"
        assert f"3/rz%u/   {banned}" not in src, f"Hardcoded SCSI string {banned} left in mips_banner.c"
        assert f"scsi(0)disk(%u)rdisk(0)   {banned}" not in src, f"Hardcoded SCSI string {banned} left in mips_banner.c"
    assert "mips_storage_get_inquiry_info" in src, "mips_banner.c must query live storage identity"
    assert "mips_storage_unit_bytes" in src, "mips_banner.c must query live storage capacity"
    print("BANNER_SOURCE_CONTRACT: PASS")


def run_sim(sim_name: str, cmds: str) -> str:
    exe = os.path.join(BIN_DIR, sim_name + EXE)
    if not os.path.isfile(exe):
        return ""
    res = subprocess.run([exe], input=cmds, text=True, capture_output=True, timeout=30)
    out = (res.stdout or "") + (res.stderr or "")
    assert res.returncode == 0, f"{sim_name} exited {res.returncode}:\n{out}"
    return out


def main() -> int:
    check_banner_source_contract()

    tmpdir = tempfile.mkdtemp(prefix="mips_probe_")
    try:
        img = os.path.join(tmpdir, "dummy.dsk")
        with open(img, "wb") as f:
            f.write(b"\x00" * (2 * 1024 * 1024))

        # 1. ds5900: live MODEL= reflection on RZ0 & RZ1
        out = run_sim("ds5900", (
            "SET RZ0 MODEL=RZ29B\n"
            f"ATTACH RZ0 {img}\n"
            "SHOW RZ0\n"
            "SET RZ4 MODEL=TZ88\n"
            "SHOW RZ4\n"
            "QUIT\n"
        ))
        if out:
            assert "DEC RZ29B" in out and "SNMP-" in out, f"ds5900 RZ29B failed:\n{out}"
            assert "DEC TZ88" in out, f"ds5900 TZ88 failed:\n{out}"
            print("PROBE_DS5900: PASS")

        # 2. ip22: SGI Indy presets
        out = run_sim("ip22", (
            "SET RZ0 MODEL=sgi_4g\n"
            f"ATTACH RZ0 {img}\n"
            "SHOW RZ0\n"
            "SET RZ1 MODEL=sgi_cd\n"
            "SHOW RZ1\n"
            "QUIT\n"
        ))
        if out:
            assert "IBM DCAS-34330" in out and "SNMP-" in out, f"ip22 sgi_4g failed:\n{out}"
            assert "TOSHIBA XM-5701TA" in out, f"ip22 sgi_cd failed:\n{out}"
            print("PROBE_IP22: PASS")

        # 3. magnum: MSER enable/disable + magnum_2g preset
        out = run_sim("magnum", (
            "SET RZ0 MODEL=magnum_2g\n"
            f"ATTACH RZ0 {img}\n"
            "SHOW RZ0\n"
            "SET MSER ENABLE\n"
            "SHOW MSER\n"
            "SET MSER DISABLE\n"
            "SHOW MSER\n"
            "QUIT\n"
        ))
        if out:
            assert "QUANTUM FIREBALL_TM2110S" in out, f"magnum_2g failed:\n{out}"
            assert "disabled" in out.lower(), f"magnum MSER disable failed:\n{out}"
            print("PROBE_MAGNUM: PASS")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
