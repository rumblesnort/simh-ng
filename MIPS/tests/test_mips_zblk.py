#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Unit & integration test for MIPS Layer 1 simh_blkio + SIMH-ZBLK + FB-030."""

import os
import shutil
import subprocess
import sys
import tempfile
import zlib
import struct

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
MIPS_DIR = os.path.join(REPO_ROOT, "MIPS")
BIN_DIR = os.path.join(REPO_ROOT, "BIN")
EXE = ".exe" if os.name == "nt" else ""

C_HARNESS = r"""
#include "simh_blkio.h"
#include "simh_zblk.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <io.h>
#define t_open  _open
#define t_close _close
#define T_O_BIN _O_BINARY
#else
#include <unistd.h>
#define t_open  open
#define t_close close
#define T_O_BIN 0
#endif

static uint64_t file_size(const char *path)
{
    struct stat st;
    assert(stat(path, &st) == 0);
    return (uint64_t)st.st_size;
}

static void fill_incompressible(uint8_t *buf, size_t len, uint32_t seed)
{
    uint32_t x = seed;
    size_t i;
    for (i = 0; i < len; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        buf[i] = (uint8_t)(x & 0xFFu);
    }
}

static void run_suite(const char *dir, bool sync_mode)
{
    char disk_path[512], tape_path[512], raw_path[512];
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    uint8_t *buf = NULL, *rbuf = NULL;
    const uint64_t virt_sz = 100ULL * 1024ULL * 1024ULL; /* 100 MB */
    const uint32_t one_mb = 1024u * 1024u;
    int fd;
    bool is_zblk = false;
    uint16_t kind = 0;
    uint64_t psize = 0;
    uint32_t i;

    snprintf(disk_path, sizeof(disk_path), "%s/test_%s.zblk", dir, sync_mode ? "sync" : "async");
    snprintf(tape_path, sizeof(tape_path), "%s/tape_%s.zblk", dir, sync_mode ? "sync" : "async");
    snprintf(raw_path, sizeof(raw_path), "%s/raw_%s.img", dir, sync_mode ? "sync" : "async");

    simh_blkio_set_sync_mode(sync_mode);

    /* 1. Raw image must NOT be detected as ZBLK */
    fd = t_open(raw_path, O_RDWR | O_CREAT | O_TRUNC | T_O_BIN, 0644);
    assert(fd >= 0);
    {
        uint8_t zeros[4096];
        memset(zeros, 0x5A, sizeof(zeros));
        assert(write(fd, zeros, sizeof(zeros)) == (ssize_t)sizeof(zeros));
    }
    assert(!simh_zblk_is_zblk_fd(fd));
    assert(simh_zblk_open_auto_fd(fd, 4096u, false, false, &blk_id, &is_zblk) == 0);
    assert(!is_zblk);
    simh_blkio_close(blk_id);
    t_close(fd);

    /* 2. 100 MB virtual sparse disk with 1 MB compressible payload -> < 200 KB on disk */
    assert(simh_zblk_create_disk(disk_path, virt_sz) == 0);
    assert(simh_zblk_is_zblk_path(disk_path));
    fd = t_open(disk_path, O_RDWR | T_O_BIN);
    assert(fd >= 0);
    assert(simh_zblk_is_zblk_fd(fd));
    assert(simh_zblk_peek_fd(fd, &kind, &psize) == 0);
    assert(kind == SIMH_ZBLK_KIND_DISK);
    assert(psize == virt_sz);
    assert(simh_zblk_open_auto_fd(fd, 0u, false, false, &blk_id, &is_zblk) == 0);
    assert(is_zblk);
    t_close(fd);

    buf = (uint8_t *)malloc(one_mb);
    rbuf = (uint8_t *)malloc(one_mb);
    assert(buf && rbuf);
    for (i = 0; i < one_mb; i++)
        buf[i] = (uint8_t)((i >> 4) & 0x0Fu); /* highly compressible 1 MB */

    assert(simh_blkio_write_sync(blk_id, 0ULL, one_mb, buf) == 0);
    assert(simh_blkio_flush_sync(blk_id) == 0);
    simh_blkio_close(blk_id);
    assert(file_size(disk_path) < 200ULL * 1024ULL);

    /* Reopen R/W: verify 1 MB payload + sub-cluster RMW + 128 KiB RAW + CoW */
    assert(simh_zblk_open_disk(disk_path, false, &blk_id) == 0);
    memset(rbuf, 0, one_mb);
    assert(simh_blkio_read_sync(blk_id, 0ULL, one_mb, rbuf) == 0);
    assert(memcmp(buf, rbuf, one_mb) == 0);

    /* Unwritten sparse tail must read zero */
    memset(rbuf, 0xFF, 65536u);
    assert(simh_blkio_read_sync(blk_id, 50ULL * 1024ULL * 1024ULL, 65536u, rbuf) == 0);
    for (i = 0; i < 65536u; i++)
        assert(rbuf[i] == 0u);

    /* Sub-cluster RMW across 64 KiB boundary */
    fill_incompressible(buf, 4096u, 0x12345678u);
    assert(simh_blkio_write_sync(blk_id, 65536ULL - 2048ULL, 4096u, buf) == 0);

    /* Incompressible 128 KiB write (exercises ZBLK_FLAG_RAW fast path) */
    fill_incompressible(buf + 4096u, 131072u, 0xCAFEBABEu);
    assert(simh_blkio_write_sync(blk_id, 16ULL * 1024ULL * 1024ULL, 131072u, buf + 4096u) == 0);

    /* Async submit/poll & pending_count contract */
    {
        SIMH_BLKIO_REQ *req = simh_blkio_alloc_req(4096u);
        SIMH_BLKIO_REQ *done = NULL;
        assert(req != NULL);
        req->blk_id = blk_id;
        req->op = BLKIO_OP_READ;
        req->offset = 65536ULL - 2048ULL;
        req->len = 4096u;
        assert(simh_blkio_submit(req) == 0);
        assert(simh_blkio_drain_target(blk_id) == 0);
        while (!done)
            done = simh_blkio_poll_done();
        assert(done == req && done->status == 0);
        assert(memcmp(done->buf, buf, 4096u) == 0);
        simh_blkio_free_req(done);
        assert(simh_blkio_pending_count() == 0u);
        assert(!simh_blkio_has_done());
    }

    assert(simh_blkio_flush_sync(blk_id) == 0);
    simh_blkio_close(blk_id);

    /* Reopen RO: verify persistence and -EROFS write rejection */
    assert(simh_zblk_open_disk(disk_path, true, &blk_id) == 0);
    assert(simh_blkio_read_sync(blk_id, 16ULL * 1024ULL * 1024ULL, 131072u, rbuf) == 0);
    assert(memcmp(rbuf, buf + 4096u, 131072u) == 0);
    assert(simh_blkio_write_sync(blk_id, 0ULL, 512u, buf) == -EROFS);
    simh_blkio_close(blk_id);

    /* 3. Framed tape mode across close & reopen */
    assert(simh_zblk_create_tape(tape_path, 0x1Bu) == 0);
    assert(simh_zblk_open_tape(tape_path, false, &blk_id) == 0);
    fill_incompressible(buf, 8192u, 0x0BADF00Du);
    assert(simh_zblk_tape_write_record(blk_id, buf, 8192u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 1u) == 0);
    assert(simh_zblk_tape_write_record(blk_id, buf + 1024u, 4096u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 2u) == 0);
    assert(simh_zblk_tape_write_eom(blk_id) == 0);
    simh_blkio_close(blk_id);

    assert(simh_zblk_open_tape(tape_path, true, &blk_id) == 0);
    {
        uint64_t nrec = 0, crec = 0;
        uint32_t fms = 0, got = 0;
        uint8_t dens = 0;
        bool fm = false, eod = false;
        int32_t moved = 0;

        assert(simh_zblk_tape_get_stats(blk_id, &nrec, &crec, &fms, &dens) == 0);
        assert(dens == 0x1Bu && fms == 3u && nrec >= 6u);

        assert(simh_zblk_tape_rewind(blk_id) == 0);
        assert(simh_zblk_tape_read_record(blk_id, rbuf, 16384u, &got, &fm, &eod) == 0);
        assert(!fm && !eod && got == 8192u && memcmp(rbuf, buf, 8192u) == 0);

        /* Hit filemark 1 */
        assert(simh_zblk_tape_read_record(blk_id, rbuf, 16384u, &got, &fm, &eod) == 0);
        assert(fm && !eod);

        /* Read record 2 */
        assert(simh_zblk_tape_read_record(blk_id, rbuf, 16384u, &got, &fm, &eod) == 0);
        assert(!fm && !eod && got == 4096u && memcmp(rbuf, buf + 1024u, 4096u) == 0);

        /* Rewind and SPACE forward 1 filemark */
        assert(simh_zblk_tape_rewind(blk_id) == 0);
        assert(simh_zblk_tape_space(blk_id, 1u, 1, &moved, &fm, &eod) == 0);
        assert(moved == 1);
        assert(simh_zblk_tape_read_record(blk_id, rbuf, 16384u, &got, &fm, &eod) == 0);
        assert(!fm && !eod && got == 4096u && memcmp(rbuf, buf + 1024u, 4096u) == 0);

        /* SPACE to EOD */
        assert(simh_zblk_tape_space(blk_id, 3u, 0, &moved, &fm, &eod) == 0);
        assert(simh_zblk_tape_read_record(blk_id, rbuf, 16384u, &got, &fm, &eod) == 0);
        assert(eod);
    }
    simh_blkio_close(blk_id);

    free(buf);
    free(rbuf);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(simh_blkio_init(2u) == 0);
    run_suite(argv[1], false);
    run_suite(argv[1], true);
    simh_blkio_shutdown();
    printf("ZBLK_C_SUITE: PASS (async + SIMH_SYNC_IO=1 parity)\n");
    return 0;
}
"""


def make_empty_zblk_disk(path: str, virtual_size: int) -> None:
    """Create a valid SMHZBLK1 v1 sparse disk container in pure Python."""
    magic = b"SMHZBLK1"
    cluster_size = 65536
    num_clusters = (virtual_size + cluster_size - 1) // cluster_size
    l1_entries = max(1, (num_clusters + 511) // 512)
    l1_bytes = ((l1_entries * 8) + 4095) & ~4095
    data_eof = 4096 + l1_bytes
    hdr = bytearray(4096)
    hdr[0:8] = magic
    struct.pack_into("<IHHIIQQQQQII", hdr, 8,
                     1, 1, 1, cluster_size, 1,
                     virtual_size, 1, 4096, l1_entries, data_eof,
                     0, 0)
    crc = zlib.crc32(hdr[0:0x7C]) & 0xFFFFFFFF
    struct.pack_into("<I", hdr, 0x7C, crc)
    with open(path, "wb") as f:
        f.write(hdr)
        f.write(b"\x00" * l1_bytes)


def check_sleep_guard_contract() -> None:
    cpu_c = os.path.join(MIPS_DIR, "mips_cpu.c")
    with open(cpu_c, "r", encoding="utf-8") as f:
        src = f.read()
    assert "simh_blkio_pending_count() > 0u" in src, "Missing simh_blkio_pending_count() guard in mips_cpu.c"
    assert "simh_blkio_has_done()" in src, "Missing simh_blkio_has_done() guard in mips_cpu.c"
    print("SLEEP_GUARD_CONTRACT: PASS")


def check_live_sim(sim_name: str, preset: str, expect_substr: str, zblk_path: str) -> None:
    exe = os.path.join(BIN_DIR, sim_name + EXE)
    if not os.path.isfile(exe):
        print(f"LIVE_{sim_name.upper()}: SKIP (not built)")
        return
    script = (
        f"SET RZ0 MODEL={preset}\n"
        f"ATTACH RZ0 {zblk_path}\n"
        f"SHOW RZ0\n"
        f"QUIT\n"
    )
    res = subprocess.run([exe], input=script, text=True, capture_output=True, timeout=30)
    out = (res.stdout or "") + (res.stderr or "")
    assert res.returncode == 0, f"{sim_name} exited {res.returncode}: {out}"
    assert expect_substr in out, f"{sim_name} missing {expect_substr!r} in output:\n{out}"
    assert "SNMP-" in out, f"{sim_name} missing synthetic SNMP- serial in output:\n{out}"
    assert "ZBLK" in out, f"{sim_name} did not auto-detect ZBLK container in output:\n{out}"
    assert "(C) DEC" not in out, f"{sim_name} leaked (C) DEC in MODEL={preset} output:\n{out}"
    print(f"LIVE_{sim_name.upper()}_{preset}: PASS")


def main() -> int:
    check_sleep_guard_contract()

    tmpdir = tempfile.mkdtemp(prefix="mips_zblk_")
    try:
        src_path = os.path.join(tmpdir, "test_zblk.c")
        exe_path = os.path.join(tmpdir, "test_zblk" + EXE)
        with open(src_path, "w", encoding="utf-8") as f:
            f.write(C_HARNESS)

        cc = os.environ.get("CC") or shutil.which("gcc") or shutil.which("cc") or shutil.which("clang")
        assert cc, "No C compiler found"
        cmd = [
            cc, "-D_GNU_SOURCE", "-std=c11", "-Wall", "-Wextra", "-Werror",
            f"-I{MIPS_DIR}",
            src_path,
            os.path.join(MIPS_DIR, "simh_blkio.c"),
            os.path.join(MIPS_DIR, "simh_zblk.c"),
            "-lz",
        ]
        if os.name != "nt":
            cmd.append("-pthread")
        elif "cl.exe" not in os.path.basename(cc).lower():
            cmd.append("-pthread")
        cmd.extend(["-o", exe_path])
        subprocess.run(cmd, check=True, timeout=60)
        subprocess.run([exe_path, tmpdir], check=True, timeout=60)

        zblk_path = os.path.join(tmpdir, "attach_test.zblk")
        make_empty_zblk_disk(zblk_path, 4 * 1024 * 1024)
        check_live_sim("ds5900", "RZ29B", "RZ29B", zblk_path)
        check_live_sim("ip22", "sgi_2g", "DORS-32160", zblk_path)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
