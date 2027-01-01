#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""FB-025 Dynamic PCI slot-move & collision-rejection test for Intel PR440FX."""

import os
import subprocess
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN_DIR = os.path.join(ROOT, "BIN")


def run_x86(commands, timeout=30):
    exe = ".exe" if os.name == "nt" else ""
    sim_path = os.path.join(BIN_DIR, f"x86{exe}")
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


class TestX86BusProbe(unittest.TestCase):
    def test_mser_default_slot_and_relocation(self):
        out_def = run_x86([
            "SHOW MSER SLOT",
            "SHOW MSER STATE",
        ])
        self.assertIn("enabled slot=0:4", out_def)
        self.assertIn("PCI 00:04.0", out_def)

        out_mv = run_x86([
            "SET MSER SLOT=0:6",
            "SHOW MSER SLOT",
            "SHOW MSER STATE",
        ])
        self.assertIn("enabled slot=0:6", out_mv)
        self.assertIn("PCI 00:06.0", out_mv)
        self.assertNotIn("0:4", out_mv)
        self.assertNotIn("00:04.0", out_mv)

    def test_collision_rejection_against_core_and_sym(self):
        for fixed_slot in ("0:0", "0:1", "0:2"):
            out = run_x86([
                f"SET MSER SLOT={fixed_slot}",
                "SHOW MSER SLOT",
            ])
            self.assertIn("Invalid argument", out, f"expected reject for MSER {fixed_slot}: {out}")
            self.assertIn("enabled slot=0:4", out)

        out_sym_col = run_x86([
            "SET SYM ENABLE",
            "SHOW SYM SLOT",
            "SET MSER SLOT=0:5",
            "SHOW MSER SLOT",
            "SET SYM SLOT=0:4",
            "SHOW SYM SLOT",
        ])
        self.assertIn("enabled slot=0:5", out_sym_col)
        self.assertIn("enabled slot=0:4", out_sym_col)
        self.assertGreaterEqual(out_sym_col.count("Invalid argument"), 2, out_sym_col)

    def test_sym_disabled_default_and_slot_move(self):
        out_dis = run_x86(["SHOW SYM SLOT"])
        self.assertIn("disabled slot=0:5", out_dis)

        out_mv = run_x86([
            "SET SYM ENABLE",
            "SET SYM SLOT=0:7",
            "SHOW SYM SLOT",
            "SET MSER SLOT=0:5",
            "SHOW MSER SLOT",
        ])
        self.assertIn("enabled slot=0:7", out_mv)
        self.assertIn("enabled slot=0:5", out_mv)


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
