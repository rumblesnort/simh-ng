#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Headless dynamic firmware boot banner smoke test (FB-021)."""

import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN_DIR = os.path.join(ROOT, "BIN")


def run_sim(sim_name, commands, timeout=30):
    exe = ".exe" if os.name == "nt" else ""
    sim_path = os.path.join(BIN_DIR, f"{sim_name}{exe}")
    if not os.path.exists(sim_path):
        raise unittest.SkipTest(f"missing binary: {sim_path}")
    script = "\n".join(commands) + "\nQUIT\n"
    res = subprocess.run(
        [sim_path],
        input=script,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )
    return res.stdout


def make_sparse_disk(path, size_mb):
    with open(path, "wb") as f:
        f.truncate(size_mb * 1024 * 1024)


class TestAlphaBanner(unittest.TestCase):
    def test_clipper_dynamic_ram_and_smp_and_disk(self):
        with tempfile.TemporaryDirectory(prefix="alpha_banner_") as tmp:
            disk = os.path.join(tmp, "test_dka0.dsk")
            make_sparse_disk(disk, 512)
            out1 = run_sim("clipper", [
                "SET CPU ES40",
                "SET CPU 256M",
                "SET CPU NCPUS=1",
                f"LOAD {ROOT}/alpha/clipper/firmware/build/clipper_fw.elf",
                "DEP PALMODE 1",
                "DEP PC 10000",
                'EXPECT ">>> " EXIT',
                "GO",
            ])
            self.assertIn("simh-ng OpenSRM Console V1.0", out1)
            self.assertIn("(C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)", out1)
            self.assertIn("SPDX-License-Identifier: BSD-3-Clause", out1)
            self.assertIn("/###/\\###\\", out1)
            self.assertIn("\\###\\/###/", out1)
            self.assertIn("Console: OpenSRM (VT100)", out1)
            self.assertNotIn("\x1b[38;2;", out1)
            self.assertIn("Total system memory: 256 MB", out1)
            self.assertIn("CPU 0 booting", out1)
            self.assertNotIn("CPU 1 starting secondary console", out1)
            self.assertIn("(no SCSI devices attached)", out1)
            self.assertIn("OSF/1 PALcode (HLE) installed", out1)
            self.assertIn("os_type          UNIX", out1)
            self.assertIn(">>>", out1)

            kz_disk = os.path.join(tmp, "test_kz0.dsk")
            make_sparse_disk(kz_disk, 256)
            out2 = run_sim("clipper", [
                "SET CPU ES40",
                "SET CPU 512M",
                "SET CPU NCPUS=2",
                f"ATTACH DKA0 {disk}",
                "SET KZ ENABLE",
                f"ATTACH KZ0 {kz_disk}",
                "SET MSER ENABLE",
                f"LOAD {ROOT}/alpha/clipper/firmware/build/clipper_fw.elf",
                "DEP PALMODE 1",
                "DEP PALTYPE 1",
                "DEP PC 10000",
                'EXPECT ">>> " EXIT',
                "GO",
            ])
            self.assertIn("Total system memory: 512 MB", out2)
            self.assertIn("CPU 1 starting secondary console... OK", out2)
            self.assertIn("OX16PCI954", out2)
            self.assertIn("DKA0", out2)
            self.assertIn("512 MB", out2)
            self.assertIn("KZ0", out2)
            self.assertIn("256 MB", out2)
            self.assertNotIn("KZ1", out2)
            self.assertIn("VMS   PALcode (HLE) installed", out2)
            self.assertIn("os_type          OpenVMS", out2)
            self.assertNotIn("(no SCSI devices attached)", out2)

    def test_alcor_dynamic_ram(self):
        out = run_sim("alcor", [
            "SET CPU 256M",
            f"LOAD {ROOT}/alpha/alcor/firmware/build/alcor_fw.elf",
            "DEP PALMODE 1",
            "DEP PC 10000",
            'EXPECT ">>> " EXIT',
            "GO",
        ])
        self.assertIn("simh-ng OpenSRM Console V1.0", out)
        self.assertIn("Alcor HLE", out)
        self.assertIn("Total system memory: 256 MB", out)
        self.assertIn(">>>", out)

    def test_dec3000_dynamic_ram_and_cfb(self):
        out_headless = run_sim("dec3000", [
            "SET CPU 128M",
            "SET CFB DISABLE",
            f"LOAD {ROOT}/alpha/dec3000/firmware/build/dec3000_fw.elf",
            "DEP PALMODE 1",
            "DEP PC 10000",
            'EXPECT ">>> " EXIT',
            "GO",
        ])
        self.assertIn("Sandpiper HLE", out_headless)
        self.assertIn("Total system memory: 128 MB", out_headless)
        self.assertIn("TC 4: (empty)", out_headless)
        self.assertIn("TC 5: IOASIC", out_headless)
        self.assertIn(">>>", out_headless)

        out_gfx = run_sim("dec3000", [
            "SET CPU 256M",
            "SET CFB ENABLE",
            f"LOAD {ROOT}/alpha/dec3000/firmware/build/dec3000_fw.elf",
            "DEP PALMODE 1",
            "DEP PC 10000",
            'EXPECT ">>> " EXIT',
            "GO",
        ])
        self.assertIn("Total system memory: 256 MB", out_gfx)
        self.assertIn("TC 4: PMAGB-BA", out_gfx)

    def test_miata_opensrm_and_arc_banners(self):
        out_srm = run_sim("miata", [
            "SET CPU 433AU",
            "SET CPU 256M",
            f"LOAD {ROOT}/alpha/miata/firmware/build/miata_fw.elf",
            'EXPECT ">>> " EXIT',
            "GO",
        ])
        self.assertIn("simh-ng OpenSRM Console V1.0", out_srm)
        self.assertIn("Total system memory: 256 MB", out_srm)
        self.assertIn(">>>", out_srm)

        arc_bin = os.path.join(ROOT, "alpha", "miata", "firmware", "build", "miata_arc_fw.bin")
        if os.path.exists(arc_bin):
            out_arc = run_sim("miata", [
                "SET CPU 433A",
                "SET CPU 128M",
                f"ATTACH ROM {arc_bin}",
                'EXPECT "ARC> " EXIT',
                "BOOT CPU",
            ])
            self.assertIn("simh-ng AlphaBIOS V1.0", out_arc)
            self.assertIn("/###/\\###\\", out_arc)
            self.assertIn("Console: AlphaBIOS / ARC", out_arc)
            self.assertNotIn("\x1b[38;2;", out_arc)
            self.assertIn("128 MB ECC DIMM", out_arc)


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
