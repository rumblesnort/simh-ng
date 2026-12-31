#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# test_x86_zblk.py: Verify Layer 1 simh_blkio + simh_zblk (SMHZBLK1 v1),
# compression ratio, RMW/CoW/RAW/pending_count, framed tape + filemarks across
# reopen, SIMH_SYNC_IO=1 parity, and live BIN/x86 IDE SMHZBLK1 auto-detect +
# FB-030 SET IDE0 MODEL=pc_ata_8g preset (Windows .exe safe).

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
X86 = ROOT / "x86"

C_HARNESS = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "simh_blkio.h"
#include "simh_zblk.h"

static uint64_t file_size_bytes(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (uint64_t)st.st_size;
}

static void run_disk_and_tape_tests(const char *disk_path, const char *tape_path, bool sync_mode) {
    uint32_t bid = SIMH_BLKIO_INVALID_ID;
    uint32_t tid = SIMH_BLKIO_INVALID_ID;
    uint8_t *buf = (uint8_t *)malloc(131072u);
    uint8_t *chk = (uint8_t *)malloc(131072u);
    assert(buf && chk);

    simh_blkio_set_sync_mode(sync_mode);
    assert(simh_blkio_init(2u) == 0);

    /* 1. Create 100 MB virtual sparse disk, write 1 MB compressible payload -> < 200 KB */
    assert(simh_zblk_create_disk(disk_path, 100ULL * 1024ULL * 1024ULL) == 0);
    assert(simh_zblk_open_disk(disk_path, false, &bid) == 0);
    memset(buf, 0x41, 131072u);
    for (uint32_t i = 0; i < 8u; i++) {
        assert(simh_blkio_write_sync(bid, (uint64_t)i * 131072ULL, 131072u, buf) == 0);
    }
    assert(simh_blkio_flush_sync(bid) == 0);
    simh_blkio_close(bid);
    uint64_t dsz = file_size_bytes(disk_path);
    assert(dsz > 0 && dsz < 200ULL * 1024ULL);

    /* 2. Reopen, verify RMW + 128 KiB span + incompressible RAW cluster + async pending_count */
    assert(simh_zblk_open_disk(disk_path, false, &bid) == 0);
    assert(simh_blkio_read_sync(bid, 0ULL, 131072u, chk) == 0);
    assert(memcmp(buf, chk, 131072u) == 0);

    /* Partial RMW inside cluster 0 */
    uint8_t patch[512];
    for (int i = 0; i < 512; i++) patch[i] = (uint8_t)(i ^ 0x5A);
    assert(simh_blkio_write_sync(bid, 4096ULL, 512u, patch) == 0);

    /* Incompressible pseudo-random 64 KiB cluster at 2 MiB (ZBLK_FLAG_RAW path) */
    uint32_t rng = 0x12345678u;
    for (uint32_t i = 0; i < 65536u; i++) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        buf[i] = (uint8_t)(rng & 0xFFu);
    }
    assert(simh_blkio_write_sync(bid, 2ULL * 1024ULL * 1024ULL, 65536u, buf) == 0);
    assert(simh_blkio_flush_sync(bid) == 0);

    /* Async submit/poll pending_count sanity */
    SIMH_BLKIO_REQ *req = simh_blkio_alloc_req(512u);
    assert(req != NULL);
    req->blk_id = bid;
    req->op = BLKIO_OP_READ;
    req->offset = 4096ULL;
    assert(simh_blkio_submit(req) == 0);
    while (!simh_blkio_has_done()) { }
    assert(simh_blkio_pending_count() >= 1u);
    SIMH_BLKIO_REQ *done = simh_blkio_poll_done();
    assert(done == req && done->status == 0);
    assert(memcmp(done->buf, patch, 512u) == 0);
    assert(simh_blkio_pending_count() == 0u);
    simh_blkio_free_req(done);

    /* Read back incompressible RAW cluster */
    assert(simh_blkio_read_sync(bid, 2ULL * 1024ULL * 1024ULL, 65536u, chk) == 0);
    assert(memcmp(buf, chk, 65536u) == 0);
    simh_blkio_close(bid);

    /* 3. Framed tape + filemarks across reopen */
    assert(simh_zblk_create_tape(tape_path, 0x42u) == 0);
    assert(simh_zblk_open_tape(tape_path, false, &tid) == 0);
    const char *rec1 = "SIMH-ZBLK-TAPE-RECORD-ONE";
    const char *rec2 = "SIMH-ZBLK-TAPE-RECORD-TWO-AFTER-FM";
    assert(simh_zblk_tape_write_record(tid, (const uint8_t *)rec1, (uint32_t)strlen(rec1)) == 0);
    assert(simh_zblk_tape_write_filemarks(tid, 1u) == 0);
    assert(simh_zblk_tape_write_record(tid, (const uint8_t *)rec2, (uint32_t)strlen(rec2)) == 0);
    assert(simh_zblk_tape_write_eom(tid) == 0);
    simh_blkio_close(tid);

    assert(simh_zblk_open_tape(tape_path, true, &tid) == 0);
    uint32_t rlen = 0;
    bool fm = false, eod = false;
    assert(simh_zblk_tape_read_record(tid, chk, 1024u, &rlen, &fm, &eod) == 0);
    assert(!fm && !eod && rlen == strlen(rec1) && memcmp(chk, rec1, rlen) == 0);
    assert(simh_zblk_tape_read_record(tid, chk, 1024u, &rlen, &fm, &eod) == 0);
    assert(fm && !eod);
    assert(simh_zblk_tape_read_record(tid, chk, 1024u, &rlen, &fm, &eod) == 0);
    assert(!fm && !eod && rlen == strlen(rec2) && memcmp(chk, rec2, rlen) == 0);
    assert(simh_zblk_tape_read_record(tid, chk, 1024u, &rlen, &fm, &eod) == 0);
    assert(eod);
    simh_blkio_close(tid);

    simh_blkio_shutdown();
    free(buf);
    free(chk);
    printf("PASS: zblk disk/tape/pending_count (sync=%d, disk_bytes=%llu)\n",
           sync_mode ? 1 : 0, (unsigned long long)dsz);
}

int main(int argc, char **argv) {
    assert(argc == 4);
    run_disk_and_tape_tests(argv[1], argv[2], false);
    run_disk_and_tape_tests(argv[3], argv[2], true);
    return 0;
}
"""


def find_cc() -> str:
    for cand in ("cc", "gcc", "clang"):
        p = shutil.which(cand)
        if p:
            return p
    raise FileNotFoundError("No C compiler found")


def find_sim_bin() -> Path:
    for c in (ROOT / "BIN" / "x86.exe", ROOT / "BIN" / "x86"):
        if c.exists():
            return c
    raise FileNotFoundError("BIN/x86 (or BIN/x86.exe) not found")


def main() -> int:
    cc = find_cc()
    sim = find_sim_bin()
    scratch_base = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    base_dir = Path(scratch_base) / "x86" if (os.name != "nt" and Path(scratch_base).exists()) else None
    tmp = Path(tempfile.mkdtemp(prefix="x86_zblk_test_", dir=str(base_dir) if base_dir else None))
    try:
        src = tmp / "harness.c"
        exe = tmp / ("harness.exe" if os.name == "nt" else "harness")
        disk_a = tmp / "disk_async.zblk"
        disk_s = tmp / "disk_sync.zblk"
        tape = tmp / "tape.zblk"
        src.write_text(C_HARNESS, encoding="utf-8")

        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE",
            "-I", str(X86),
            str(src), str(X86 / "simh_blkio.c"), str(X86 / "simh_zblk.c"),
            "-lz", "-pthread",
            "-o", str(exe),
        ]
        comp = subprocess.run(cmd, text=True, capture_output=True, timeout=60)
        assert comp.returncode == 0, f"harness compile failed:\n{comp.stderr}"

        run = subprocess.run(
            [str(exe), str(disk_a), str(tape), str(disk_s)],
            text=True, capture_output=True, timeout=60,
        )
        assert run.returncode == 0, f"harness failed:\n{run.stdout}\n{run.stderr}"
        print(run.stdout.strip())

        # Live BIN/x86 IDE0 SMHZBLK1 auto-detect + FB-030 SET IDE0 MODEL=pc_ata_8g
        sim_script = (
            f"SET IDE0 MODEL=pc_ata_8g\n"
            f"ATTACH IDE0 {disk_a}\n"
            f"SHOW IDE0\n"
            f"DETACH IDE0\n"
            f"SET IDE0 MODEL=default\n"
            f"SHOW IDE0\n"
            f"QUIT\n"
        )
        sp = subprocess.run(
            [str(sim)],
            input=sim_script,
            text=True,
            capture_output=True,
            timeout=30,
            env={**os.environ, "SDL_VIDEODRIVER": "dummy"},
        )
        assert sp.returncode == 0, f"BIN/x86 failed: {sp.stdout}\n{sp.stderr}"
        assert "SMHZBLK1" in sp.stdout, f"IDE0 failed to auto-detect SMHZBLK1:\n{sp.stdout}"
        assert "MAXTOR 90845D4" in sp.stdout, f"IDE0 MODEL=pc_ata_8g missing:\n{sp.stdout}"
        assert "MODEL=default" in sp.stdout, f"IDE0 MODEL=default reset missing:\n{sp.stdout}"
        print("PASS: live BIN/x86 IDE0 SMHZBLK1 auto-detect + FB-030 pc_ata_8g preset verified")
        print("ALL test_x86_zblk checks PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
