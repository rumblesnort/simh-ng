#!/usr/bin/env python3
# run_mips_tests.py: End-to-End Phase 1 & Phase 2 Verification Runner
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
import pty
import select
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_timeout import install_watchdog, popen_tracked, safe_close_proc

def run_session(simh_bin: str, rex_bin: str, verify_bin: str, mem_arg: str, run_verify: bool):
    master, slave = pty.openpty()
    proc = popen_tracked(
        [simh_bin],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        close_fds=True,
    )
    os.close(slave)
    buf = bytearray()

    def read_until(pat: bytes, tout: float = 5.0) -> bool:
        t0 = time.monotonic()
        while time.monotonic() - t0 < tout:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                chunk = os.read(master, 4096)
                if not chunk:
                    return False
                buf.extend(chunk)
                if pat in buf:
                    return True
        return False

    try:
        if not read_until(b"sim>"):
            raise RuntimeError("Timed out waiting for sim> prompt")

        cmds = f"SET CPU {mem_arg}\nLOAD -R {rex_bin}\n"
        if run_verify:
            cmds += f"LOAD -O {verify_bin} 00100000\nEXAMINE -M BFC00000\n"
        cmds += "GO\n"
        os.write(master, cmds.encode("ascii"))

        if not read_until(b">> ", 5.0):
            raise RuntimeError(f"Timed out waiting for REX >> prompt\n{buf.decode('latin1', errors='replace')}")

        if run_verify:
            os.write(master, b"cnfg\r")
            read_until(b">> ", 3.0)
            os.write(master, b"setenv testvar ok\r")
            read_until(b">> ", 3.0)
            os.write(master, b"printenv\r")
            read_until(b">> ", 3.0)
            os.write(master, b"go 80100000\r")
            ok = read_until(b"HALT", 10.0)
            out = buf.decode("latin1", errors="replace")
            if not ok or "ALL PHASE 1 & PHASE 2 MIPS/KN05 TESTS PASSED" not in out:
                raise AssertionError(f"Verification failed!\n{out}")
            if "testvar=ok" not in out or "128 MB" not in out:
                raise AssertionError(f"Monitor command check failed!\n{out}")
            proc.kill()
            proc.wait(timeout=3)
            return out
        else:
            os.write(master, b"cnfg\r")
            read_until(b">> ", 3.0)
            os.write(master, b"halt\r")
            read_until(b"HALT", 3.0)
            out = buf.decode("latin1", errors="replace")
            if "480 MB" not in out:
                raise AssertionError(f"480M RAM check failed!\n{out}")
            proc.kill()
            proc.wait(timeout=3)
            return out
    finally:
        safe_close_proc(proc, master)

def main():
    install_watchdog(60.0, os.path.basename(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=True)
    ap.add_argument("--rex-bin", required=True)
    args = ap.parse_args()

    fw_dir = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    asm = os.path.join(fw_dir, "tools", "mips_asm.py")
    verify_src = os.path.join(fw_dir, "tests", "mips_verify.S")
    verify_bin = os.path.join(fw_dir, "build", "mips_verify.bin")

    subprocess.check_call([sys.executable, asm, verify_src, "-o", verify_bin, "--base", "0x80100000"], timeout=30)
    print("Running 128M Phase 1 & Phase 2 verification...")
    run_session(args.simh, args.rex_bin, verify_bin, "128M", True)
    print("128M verification PASSED!")
    print("Running 480M max-RAM verification...")
    run_session(args.simh, args.rex_bin, verify_bin, "480M", False)
    print("480M verification PASSED!")

if __name__ == "__main__":
    main()
