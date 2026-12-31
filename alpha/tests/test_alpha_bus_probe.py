#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""FB-025 Dynamic PCI bus probe and MSER/SYM slot-move tests on Clipper."""

import os
import subprocess
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN_DIR = os.path.join(ROOT, "BIN")
FW_ELF = os.path.join(ROOT, "alpha", "clipper", "firmware", "build", "clipper_fw.elf")


def run_clipper(commands, timeout=30):
    exe = ".exe" if os.name == "nt" else ""
    sim_path = os.path.join(BIN_DIR, f"clipper{exe}")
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


class TestAlphaBusProbe(unittest.TestCase):
    def test_mser_default_and_disabled_silence(self):
        out_def = run_clipper([
            "SET CPU ES40",
            "SET IDE ENABLE",
            "SHOW MSER SLOT",
            f"LOAD {FW_ELF}",
            "DEP PALMODE 1",
            "DEP PC 10000",
            'EXPECT ">>> " EXIT',
            "GO",
        ])
        self.assertIn("slot=0:1", out_def)
        self.assertIn("bus 0, slot 1 - Oxford OX16PCI954 4-Port Serial (mser0)", out_def)
        self.assertIn("bus 0, slot 2 - QLogic ISP1020 Fast-Wide SCSI", out_def)
        self.assertIn("bus 0, slot 3 - DECchip 21143 Ethernet", out_def)
        self.assertIn("bus 0, slot 6 - CMD646 PCI-IDE Controller", out_def)
        self.assertIn("bus 0, slot 7 - Cypress CY82C693 PCI-ISA Bridge", out_def)

        out_dis = run_clipper([
            "SET CPU ES40",
            "SET MSER DISABLE",
            f"LOAD {FW_ELF}",
            "DEP PALMODE 1",
            "DEP PC 10000",
            'EXPECT ">>> " EXIT',
            "GO",
        ])
        self.assertNotIn("OX16PCI954", out_dis)
        self.assertNotIn("bus 0, slot 1 -", out_dis)

    def test_mser_slot_move_and_collision_guards(self):
        out_move = run_clipper([
            "SET CPU ES40",
            "SET MSER SLOT=0:8",
            "SHOW MSER SLOT",
            f"LOAD {FW_ELF}",
            "DEP PALMODE 1",
            "DEP PC 10000",
            'EXPECT ">>> " EXIT',
            "GO",
        ])
        self.assertIn("slot=0:8", out_move)
        self.assertIn("bus 0, slot 8 - Oxford OX16PCI954 4-Port Serial (mser0)", out_move)
        self.assertNotIn("bus 0, slot 1 - Oxford OX16PCI954", out_move)

        out_coll = run_clipper([
            "SET CPU ES40",
            "SET MSER SLOT=0:2",
            "SET MSER SLOT=0:3",
            "SET SYM ENABLE",
            "SET MSER SLOT=0:9",
            "SHOW MSER SLOT",
        ])
        self.assertIn("slot=0:1", out_coll)


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
