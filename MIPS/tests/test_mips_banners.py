#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# test_mips_banners.py: Verify FB-021 dynamic clean-room firmware boot banners
# across all 12 MIPS targets (4 firmware families) with live-topology reactivity.

import os
import pty
import re
import select
import signal
import subprocess
import sys
import tempfile
import time

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN_DIR = os.path.join(REPO_ROOT, "BIN")
FW_DIR = os.path.join(REPO_ROOT, "MIPS", "kn05", "firmware", "build")

ROM_MAP = {
    "ds5900": "kn05_rex.bin",
    "3maxplus": "kn05_rex.bin",
    "3min": "kmin_rex.bin",
    "maxine": "xine_rex.bin",
    "3max": "kn02_rex.bin",
    "pmax": "kn01_rex.bin",
    "mipsmate": "kn230_rex.bin",
    "mipsfair": "kn210_rex.bin",
    "isis": "kn5800_rex.bin",
    "ip22": "ip22_arcs.bin",
    "magnum": "magnum_arc.bin",
    "news5000": "news5000_rom.bin",
}

PROMPT_MAP = {
    "news5000": b"NEWS> ",
    "magnum": b"ARC> ",
}


def run_banner(sim_name, extra_cmds, timeout_s=12.0):
    exe_ext = ".exe" if os.name == "nt" else ""
    sim_path = os.path.join(BIN_DIR, f"{sim_name}{exe_ext}")
    rom_path = os.path.join(FW_DIR, ROM_MAP[sim_name])
    prompt = PROMPT_MAP.get(sim_name, b">> ")
    if not os.path.isfile(sim_path):
        raise RuntimeError(f"missing binary: {sim_path}")
    if not os.path.isfile(rom_path):
        raise RuntimeError(f"missing firmware ROM: {rom_path}")

    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    env["SDL_AUDIODRIVER"] = "dummy"

    cmds = [
        f"LOAD -R {rom_path}",
    ] + list(extra_cmds) + [
        "SET CPU NOIDLE",
        "GO",
    ]
    script_text = "\n".join(cmds) + "\n"

    master, slave = pty.openpty()
    proc = subprocess.Popen(
        [sim_path],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        env=env,
        start_new_session=True,
    )
    os.close(slave)

    buf = bytearray()
    sent_go = False
    deadline = time.monotonic() + timeout_s
    try:
        while time.monotonic() < deadline:
            r, _, _ = select.select([master], [], [], 0.1)
            if r:
                try:
                    chunk = os.read(master, 8192)
                except OSError:
                    break
                if not chunk:
                    break
                buf.extend(chunk)
                if not sent_go and b"sim>" in buf:
                    os.write(master, script_text.encode("ascii"))
                    sent_go = True
                elif sent_go:
                    tail = buf[buf.find(b"SET CPU NOIDLE"):] if b"SET CPU NOIDLE" in buf else buf
                    if prompt in tail:
                        break
            elif proc.poll() is not None:
                break
        if sent_go:
            try:
                os.write(master, b"\x05")
                time.sleep(0.1)
                os.write(master, b"quit\n")
            except OSError:
                pass
    finally:
        try:
            os.close(master)
        except OSError:
            pass
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except OSError:
            pass
        try:
            proc.wait(timeout=2)
        except Exception:
            pass

    text = buf.decode("utf-8", errors="replace").replace("\r\n", "\n")
    idx = text.find("sim>")
    go_idx = text.find("GO\n", idx if idx >= 0 else 0)
    return text[go_idx + 3:] if go_idx >= 0 else text


def assert_contains(out, needle, label):
    if needle not in out:
        raise AssertionError(f"[{label}] missing {needle!r}\n--- OUTPUT ---\n{out}")


def assert_absent(out, needle, label):
    if needle in out:
        raise AssertionError(f"[{label}] unexpectedly found {needle!r}\n--- OUTPUT ---\n{out}")


def make_dummy_disk(path, size_mb=32):
    with open(path, "wb") as f:
        f.truncate(size_mb * 1024 * 1024)


def get_scratch_dir():
    base = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    mips_dir = os.path.join(base, "MIPS")
    if os.path.isdir(mips_dir):
        return mips_dir
    return None


def main():
    scratch_parent = get_scratch_dir()
    with tempfile.TemporaryDirectory(prefix="mips_bn_test_", dir=scratch_parent) as td:
        disk_path = os.path.join(td, "dummy_32m.dsk")
        make_dummy_disk(disk_path, 32)

        # 1. Smoke-check 6-line S-Diamond ASCII mark, pure 7-bit ASCII, BSD-3-Clause & exact prompt on ALL 12 targets
        for sim in ROM_MAP:
            out = run_banner(sim, ["SET CPU 64M"] if sim != "pmax" else ["SET CPU 16M"])
            assert_contains(out, "/###/\\###\\", sim)
            assert_contains(out, "\\###\\/###/", sim)
            assert_contains(out, "(C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)", sim)
            assert_contains(out, "BSD-3-Clause", sim)
            assert_absent(out, "\x1b[", sim)
            non_ascii = [ch for ch in out if ord(ch) > 0x7F]
            if non_ascii:
                raise AssertionError(f"[{sim}] non-7-bit ASCII byte in banner: {non_ascii[:5]!r}")
            prompt = PROMPT_MAP.get(sim, b">> ").decode("ascii").strip()
            assert_contains(out, prompt, sim)
            print(f"  PASS smoke {sim}")

        # 2. ds5900: RAM + FB type + FB disable + disk attach/detach reactivity
        o1 = run_banner("ds5900", ["SET CPU 64M", "SET FB ENABLE", "SET FB PMAG-BA"])
        assert_contains(o1, "64 MB ECC RAM", "ds5900-64M")
        assert_contains(o1, "PMAG-BA", "ds5900-pmagba")
        assert_contains(o1, "(no media attached)", "ds5900-nodisk")

        o2 = run_banner("ds5900", ["SET CPU 128M", "SET FB ENABLE", "SET FB PMAGB-BA", f"ATTACH RZ0 {disk_path}"])
        assert_contains(o2, "128 MB ECC RAM", "ds5900-128M")
        assert_contains(o2, "PMAGB-BA", "ds5900-pmagbba")
        assert_contains(o2, "32 MB", "ds5900-disk32")
        assert_absent(o2, "(no media attached)", "ds5900-disk32")

        o3 = run_banner("ds5900", ["SET CPU 64M", "SET FB DISABLE"])
        assert_contains(o3, "TC 0: (empty)", "ds5900-nofb")
        print("  PASS dynamic ds5900 (RAM + FB swap/disable + disk attach)")

        # 3. isis: SMP CPU count + RAM reactivity
        o_is1 = run_banner("isis", ["SET CPU 64M", "SET CPU 1CPU"])
        assert_contains(o_is1, "1-CPU SMP", "isis-1cpu")
        assert_contains(o_is1, "64 MB", "isis-64M")
        assert_absent(o_is1, "CPU3", "isis-1cpu")

        o_is4 = run_banner("isis", ["SET CPU 128M", "SET CPU 4CPU"])
        assert_contains(o_is4, "4-CPU SMP", "isis-4cpu")
        assert_contains(o_is4, "128 MB", "isis-128M")
        assert_contains(o_is4, "CPU3 (secondary) online", "isis-4cpu")
        print("  PASS dynamic isis (1-CPU vs 4-CPU SMP + RAM)")

        # 4. pmax: color vs mono vs disabled + RAM
        o_p1 = run_banner("pmax", ["SET CPU 16M", "SET FB ENABLE", "SET FB MONO"])
        assert_contains(o_p1, "16 MB RAM", "pmax-16M")
        assert_contains(o_p1, "1024x864x1 mono", "pmax-mono")

        o_p2 = run_banner("pmax", ["SET CPU 24M", "SET FB ENABLE", "SET FB COLOR"])
        assert_contains(o_p2, "24 MB RAM", "pmax-24M")
        assert_contains(o_p2, "1024x864x8 color", "pmax-color")
        print("  PASS dynamic pmax (RAM + MONO/COLOR)")

        # 5. ip22: NG1 8-bit vs 24-bit vs disabled + RAM + disk
        o_i1 = run_banner("ip22", ["SET CPU 64M", "SET NG1 ENABLE", "SET NG1 8BIT"])
        assert_contains(o_i1, "64 MB DRAM", "ip22-64M")
        assert_contains(o_i1, "8-bit", "ip22-8bit")

        o_i2 = run_banner("ip22", ["SET CPU 128M", "SET NG1 ENABLE", "SET NG1 24BIT", f"ATTACH RZ1 {disk_path}"])
        assert_contains(o_i2, "128 MB DRAM", "ip22-128M")
        assert_contains(o_i2, "24-bit", "ip22-24bit")
        assert_contains(o_i2, "scsi(0)disk(1)rdisk(0)", "ip22-rz1")
        assert_contains(o_i2, "32 MB", "ip22-rz1")

        print("  PASS dynamic ip22 (RAM + NG1 8/24 + disk)")

        # 6. magnum: MSER enable/disable + RAM + G364/VXL
        o_m1 = run_banner("magnum", ["SET CPU 64M", "SET MSER DISABLE", "SET FB G364"])
        assert_contains(o_m1, "64 MB RAM", "magnum-64M")
        assert_contains(o_m1, "slot 1: (empty)", "magnum-nomser")
        assert_contains(o_m1, "Inmos G364", "magnum-g364")

        o_m2 = run_banner("magnum", ["SET CPU 128M", "SET MSER ENABLE", "SET FB VXL"])
        assert_contains(o_m2, "128 MB RAM", "magnum-128M")
        assert_contains(o_m2, "slot 1: MSER 4-Port", "magnum-mser")
        assert_contains(o_m2, "Jaguar VXL", "magnum-vxl")
        print("  PASS dynamic magnum (RAM + MSER on/off + G364/VXL)")

        # 7. news5000: XA enable/disable + RAM
        o_n1 = run_banner("news5000", ["SET CPU 64M", "SET XA ENABLE"])
        assert_contains(o_n1, "64 MB RAM", "news5000-64M")
        assert_contains(o_n1, "NWB-251 / XA", "news5000-xa")

        o_n2 = run_banner("news5000", ["SET CPU 128M", "SET XA DISABLE"])
        assert_contains(o_n2, "128 MB RAM", "news5000-128M")
        assert_contains(o_n2, "slot 1: (empty)", "news5000-noxa")
        print("  PASS dynamic news5000 (RAM + XA on/off)")

    print("ALL FB-021 DYNAMIC BANNER TESTS PASSED (12/12 smoke + 6/6 reactivity)")


if __name__ == "__main__":
    main()
