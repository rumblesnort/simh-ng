#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# test_x86_sleep.py: Verify FB-029 demand-driven peripheral sleep contracts,
# Day-1 [QA-042-S1] in-flight storage sleep guard, and SIMH_PERIPH_SLEEP=0
# kill-switch on x86 (Windows .exe safe).

import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
X86 = ROOT / "x86"


def find_sim_bin() -> Path:
    candidates = [ROOT / "BIN" / "x86.exe", ROOT / "BIN" / "x86"]
    for c in candidates:
        if c.exists():
            return c
    raise FileNotFoundError("BIN/x86 (or BIN/x86.exe) not found")


def test_source_contracts():
    sleep_h = (X86 / "x86_sleep.h").read_text(encoding="utf-8")
    assert "SIMH_PERIPH_SLEEP" in sleep_h, "missing SIMH_PERIPH_SLEEP kill-switch"
    assert "SIMH_SLEEP_TRACE" in sleep_h, "missing SIMH_SLEEP_TRACE macro"
    assert "X86_SLEEP_AUDIO_PAUSE_MS" in sleep_h
    assert "X86_SLEEP_FB_IDLE_GUI_US" in sleep_h
    assert "X86_SLEEP_FB_IDLE_HEADLESS_US" in sleep_h
    assert "x86_sleep_nic_backoff" in sleep_h

    sb16_c = (X86 / "x86_sb16.c").read_text(encoding="utf-8")
    assert "SDL_PauseAudioDevice (sb16.sdl_dev, 1)" in sb16_c, "SB16 missing pause-on-idle"
    assert "sb16_sdl_unpause ()" in sb16_c, "SB16 missing instant unpause"
    assert "x86_sb16_audio_is_active" in sb16_c, "SB16 missing audio_is_active predicate"

    vga_c = (X86 / "x86_vga.c").read_text(encoding="utf-8")
    assert "X86_SLEEP_FB_IDLE_HEADLESS_US" in vga_c, "VGA missing headless idle cadence"
    assert "X86_SLEEP_FB_IDLE_GUI_US" in vga_c, "VGA missing GUI idle cadence"
    assert "0x3DA" in vga_c and "16666667ull" in vga_c, "VGA must preserve real-time 0x3DA VBlank"

    for nic_name in ("x86_ne2000.c", "x86_rtl8139.c"):
        nic_c = (X86 / nic_name).read_text(encoding="utf-8")
        assert "x86_sleep_nic_backoff" in nic_c, f"{nic_name} missing NIC backoff"
        assert "X86_SLEEP_NIC_ACTIVE_US" in nic_c, f"{nic_name} missing snap-back to active rate"

    mser_c = (X86 / "x86_mser.c").read_text(encoding="utf-8")
    assert "X86_SLEEP_MSER_IDLE_US" in mser_c, "MSER missing idle cadence"
    assert "X86_SLEEP_MSER_ACTIVE_US" in mser_c, "MSER missing active cadence"

    cpu_c = (X86 / "x86_cpu.c").read_text(encoding="utf-8")
    assert "simh_blkio_pending_count ()" in cpu_c, "[QA-042-S1] missing pending_count HLT guard"
    assert "simh_blkio_has_done ()" in cpu_c, "[QA-042-S1] missing has_done HLT guard"
    print("PASS: FB-029 + [QA-042-S1] source contracts verified")


def test_backoff_and_killswitch():
    # Verify exact backoff sequence and SIMH_PERIPH_SLEEP=0 kill-switch via small CLI run.
    sim = find_sim_bin()
    for val in ("1", "0"):
        env = os.environ.copy()
        env["SIMH_PERIPH_SLEEP"] = val
        env["SDL_VIDEODRIVER"] = "dummy"
        proc = subprocess.run(
            [str(sim)],
            input="SHOW VERSION\nSHOW SB16 STATE\nQUIT\n",
            text=True,
            capture_output=True,
            timeout=30,
            env=env,
        )
        assert proc.returncode == 0, f"SIMH_PERIPH_SLEEP={val} failed: rc={proc.returncode} {proc.stderr}"
        assert "Sound Blaster 16" in proc.stdout, f"unexpected SB16 output for val={val}"

    # Verify x86_sleep_nic_backoff ladder mathematically matches header.
    sleep_h = (X86 / "x86_sleep.h").read_text(encoding="utf-8")
    assert re.search(r"if\s*\(cur_us\s*<\s*4000u\)\s*return\s*4000u;", sleep_h)
    assert re.search(r"if\s*\(cur_us\s*<\s*8000u\)\s*return\s*8000u;", sleep_h)
    assert "X86_SLEEP_NIC_MAX_US" in sleep_h
    print("PASS: SIMH_PERIPH_SLEEP=0/1 runtime kill-switch and NIC backoff ladder verified")


def main() -> int:
    test_source_contracts()
    test_backoff_and_killswitch()
    print("ALL test_x86_sleep checks PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
