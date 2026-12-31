#!/usr/bin/env python3
# test_solaris8_boot.py: Solaris 8 Single-User Boot Smoke Test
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

import os
import subprocess
import sys


def main():
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))
    simh = os.path.join(repo_root, "BIN", "ultra5")
    iso = os.environ.get("SPARC_SOL8_ISO") or os.path.join(repo_root, "sol-8-hw4-sparc-v1.iso")
    if not os.path.exists(iso):
        print(f"[SKIP] {iso} not present")
        return 0
    if not os.path.exists(simh):
        print(f"[FAIL] {simh} not found", file=sys.stderr)
        return 1

    env = os.environ.copy()
    env["SPARC_BOOTARGS"] = "-v -s"
    p = subprocess.Popen(
        [simh],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        cwd=repo_root,
    )
    try:
        out, _ = p.communicate(
            f"set cpu 256m\nattach ide2 {iso}\nboot ide2\n".encode("utf-8"),
            timeout=120,
        )
    except subprocess.TimeoutExpired:
        p.kill()
        out, _ = p.communicate()
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()

    text = out.decode("latin1", errors="replace")
    for marker in (
        "SunOS Release 5.8",
        "root on /pci@1f,0/pci@1,1/ide@3/cdrom@2,0:b fstype ufs",
        "cpu0: UltraSPARC-IIi",
        "\n# ",
    ):
        assert marker in text, f"Missing marker {marker!r} in Solaris 8 boot output:\n{text}"
    print("[PASS] solaris8_single_user_boot")
    return 0


if __name__ == "__main__":
    sys.exit(main())
