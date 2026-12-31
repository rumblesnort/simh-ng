#!/usr/bin/env python3
# test_alpha_zblk.py: Standalone Layer 1 SIMH-ZBLK Disk/Tape & FB-030 Preset Suite
#
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

from __future__ import annotations

import argparse
import os
import shutil
import signal
import subprocess
import sys
import tempfile

EXE = ".exe" if os.name == "nt" else ""
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
ALPHA_DIR = os.path.normpath(os.path.join(TESTS_DIR, ".."))
REPO_ROOT = os.path.normpath(os.path.join(ALPHA_DIR, ".."))

C_HARNESS = r"""
#include "simh_zblk.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <time.h>
#include <unistd.h>
#else
#include <io.h>
#include <windows.h>
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

static void tiny_sleep(void)
{
#if defined(_WIN32)
    Sleep(1);
#else
    struct timespec ts = { 0, 200000L };
    nanosleep(&ts, NULL);
#endif
}

static uint64_t host_file_size(const char *path)
{
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA fad;
    assert(GetFileAttributesExA(path, GetFileExInfoStandard, &fad));
    return ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
#else
    struct stat st;
    assert(stat(path, &st) == 0);
    return (st.st_size > 0) ? (uint64_t)st.st_size : 0ULL;
#endif
}

static void fill_compressible(uint8_t *buf, uint32_t len, uint32_t seed)
{
    uint32_t i;
    for (i = 0u; i < len; i++) {
        buf[i] = (uint8_t)(0x40u + (((i >> 5) + seed) & 0x07u));
    }
}

static void fill_semi_compressible(uint8_t *buf, uint32_t len, uint32_t seed)
{
    uint32_t i;
    uint32_t x = 0x12345678u ^ seed;
    for (i = 0u; i < len; i++) {
        if ((i & 3u) == 0u) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
        }
        buf[i] = (uint8_t)(x & 0x3Fu);
    }
}

static void fill_incompressible(uint8_t *buf, uint32_t len, uint32_t seed)
{
    uint64_t s = 0x9E3779B97F4A7C15ULL ^ ((uint64_t)seed * 0xBF58476D1CE4E5B9ULL);
    uint32_t i = 0u;
    while (i < len) {
        uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z = z ^ (z >> 31);
        for (int b = 0; b < 8 && i < len; b++, i++)
            buf[i] = (uint8_t)(z >> (b * 8));
    }
}

static void drain_all_reqs(uint32_t count)
{
    uint32_t got = 0u;
    int spins = 0;
    while (got < count) {
        SIMH_BLKIO_REQ *r = simh_blkio_poll_done();
        if (!r) {
            tiny_sleep();
            assert(++spins < 20000);
            continue;
        }
        assert(r->status == 0);
        simh_blkio_free_req(r);
        got++;
    }
    assert(simh_blkio_pending_count() == 0u);
}

/* 1. Sparse + compression proof (100 MB virtual disk + 1 MB compressible < 200 KB on disk) */
static void test_sparse_and_autodetect(const char *dir)
{
    char zpath[512], rawpath[512];
    const uint64_t virt_sz = 100ULL * 1024ULL * 1024ULL;
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    uint8_t *wbuf, *rbuf;
    uint64_t on_disk;
    int fd, rfd;
    uint16_t kind = 0u;
    uint64_t peek_sz = 0ULL;

    snprintf(zpath, sizeof(zpath), "%s/sparse100m.zblk", dir);
    snprintf(rawpath, sizeof(rawpath), "%s/plain.dsk", dir);

    rfd = open(rawpath, O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0600);
    assert(rfd >= 0);
    assert(write(rfd, "RAW_DISK_HEADER!", 16u) == 16);
    assert(lseek(rfd, 7, SEEK_SET) == 7);
    assert(!simh_zblk_is_zblk_fd(rfd));
    assert(lseek(rfd, 0, SEEK_CUR) == 7);
    assert(!simh_zblk_is_zblk_path(rawpath));
    close(rfd);

    assert(simh_zblk_create_disk(zpath, virt_sz) == 0);
    assert(simh_zblk_is_zblk_path(zpath));
    fd = open(zpath, O_RDONLY | O_BINARY);
    assert(fd >= 0);
    assert(simh_zblk_is_zblk_fd(fd));
    assert(simh_zblk_peek_fd(fd, &kind, &peek_sz) == 0);
    assert(kind == SIMH_ZBLK_KIND_DISK && peek_sz == virt_sz);
    close(fd);

    assert(simh_zblk_open_disk(zpath, false, &blk_id) == 0);
    assert(simh_blkio_get_capacity(blk_id) == virt_sz);

    wbuf = (uint8_t *)malloc(SIMH_ZBLK_CLUSTER_SIZE);
    rbuf = (uint8_t *)malloc(SIMH_ZBLK_CLUSTER_SIZE);
    assert(wbuf && rbuf);

    for (uint32_t i = 0u; i < 16u; i++) {
        uint64_t off = ((uint64_t)i * 6ULL * 1024ULL * 1024ULL);
        fill_compressible(wbuf, SIMH_ZBLK_CLUSTER_SIZE, 100u + i);
        assert(simh_blkio_write_sync(blk_id, off, SIMH_ZBLK_CLUSTER_SIZE, wbuf) == 0);
    }
    assert(simh_blkio_flush_sync(blk_id) == 0);
    simh_blkio_close(blk_id);

    on_disk = host_file_size(zpath);
    printf("  [INFO] 100 MB virtual disk w/ 1 MB compressible payload -> %llu bytes on disk\n",
           (unsigned long long)on_disk);
    assert(on_disk < 200ULL * 1024ULL);

    assert(simh_zblk_open_disk(zpath, true, &blk_id) == 0);
    for (uint32_t i = 0u; i < 16u; i++) {
        uint64_t off = ((uint64_t)i * 6ULL * 1024ULL * 1024ULL);
        fill_compressible(wbuf, SIMH_ZBLK_CLUSTER_SIZE, 100u + i);
        assert(simh_blkio_read_sync(blk_id, off, SIMH_ZBLK_CLUSTER_SIZE, rbuf) == 0);
        assert(memcmp(wbuf, rbuf, SIMH_ZBLK_CLUSTER_SIZE) == 0);
        assert(simh_blkio_read_sync(blk_id, off + SIMH_ZBLK_CLUSTER_SIZE,
                                    SIMH_ZBLK_CLUSTER_SIZE, rbuf) == 0);
        for (uint32_t k = 0u; k < SIMH_ZBLK_CLUSTER_SIZE; k++)
            assert(rbuf[k] == 0u);
    }
    assert(simh_blkio_write_sync(blk_id, 0ULL, 512u, wbuf) == -EROFS);
    simh_blkio_close(blk_id);

    free(wbuf);
    free(rbuf);
}

/* 2. Sub-cluster RMW, cross-128KB multi-cluster R/W, CoW relocation,
      RAW incompressible fast-path, pending_count guard, close + reopen */
static void test_disk_rmw_multicluster_cow_and_raw(const char *dir)
{
    char zpath[512];
    const uint64_t virt_sz = 4ULL * 1024ULL * 1024ULL;
    uint8_t *oracle = (uint8_t *)calloc(1u, (size_t)virt_sz);
    uint8_t *tmp = (uint8_t *)malloc(256u * 1024u);
    uint8_t *got = (uint8_t *)malloc(256u * 1024u);
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;

    assert(oracle && tmp && got);
    snprintf(zpath, sizeof(zpath), "%s/durability4m.zblk", dir);
    assert(simh_zblk_create_disk(zpath, virt_sz) == 0);
    assert(simh_zblk_open_disk(zpath, false, &blk_id) == 0);

    fill_compressible(tmp, 3u * SIMH_ZBLK_CLUSTER_SIZE, 11u);
    memcpy(oracle + SIMH_ZBLK_CLUSTER_SIZE, tmp, 3u * SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, SIMH_ZBLK_CLUSTER_SIZE,
                                 3u * SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);
    assert(simh_blkio_flush_sync(blk_id) == 0);

    fill_incompressible(tmp, 5333u, 22u);
    memcpy(oracle + SIMH_ZBLK_CLUSTER_SIZE + 63000u, tmp, 5333u);
    assert(simh_blkio_write_sync(blk_id, SIMH_ZBLK_CLUSTER_SIZE + 63000u, 5333u, tmp) == 0);

    {
        SIMH_BLKIO_REQ *wreq = simh_blkio_alloc_req(SIMH_BLKIO_BUF_SIZE);
        SIMH_BLKIO_REQ *freq;
        assert(wreq != NULL);
        fill_semi_compressible(wreq->buf, SIMH_BLKIO_BUF_SIZE, 33u);
        memcpy(oracle + 32768u, wreq->buf, SIMH_BLKIO_BUF_SIZE);
        wreq->blk_id = blk_id;
        wreq->op = BLKIO_OP_WRITE;
        wreq->offset = 32768ULL;
        wreq->len = SIMH_BLKIO_BUF_SIZE;
        assert(simh_blkio_submit(wreq) == 0);
        assert(simh_blkio_pending_count() >= 1u);

        freq = simh_blkio_alloc_req(0u);
        assert(freq != NULL);
        freq->blk_id = blk_id;
        freq->op = BLKIO_OP_FLUSH;
        assert(simh_blkio_submit(freq) == 0);
        assert(simh_blkio_pending_count() >= 2u);
        drain_all_reqs(2u);
    }

    fill_compressible(tmp, SIMH_ZBLK_CLUSTER_SIZE, 44u);
    assert(simh_blkio_write_sync(blk_id, 3ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);
    fill_semi_compressible(tmp, SIMH_ZBLK_CLUSTER_SIZE, 45u);
    assert(simh_blkio_write_sync(blk_id, 3ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);
    assert(simh_blkio_flush_sync(blk_id) == 0);

    fill_incompressible(tmp, SIMH_ZBLK_CLUSTER_SIZE, 99u);
    memcpy(oracle + 3ULL * SIMH_ZBLK_CLUSTER_SIZE, tmp, SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, 3ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);

    fill_incompressible(tmp, 4u * SIMH_ZBLK_CLUSTER_SIZE, 777u);
    memcpy(oracle + 10ULL * SIMH_ZBLK_CLUSTER_SIZE, tmp, 4u * SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, 10ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 4u * SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);

    fill_semi_compressible(tmp, 192u * 1024u, 888u);
    memcpy(oracle + 20ULL * SIMH_ZBLK_CLUSTER_SIZE + 17777u, tmp, 192u * 1024u);
    assert(simh_blkio_write_sync(blk_id, 20ULL * SIMH_ZBLK_CLUSTER_SIZE + 17777ULL,
                                 192u * 1024u, tmp) == 0);

    memset(tmp, 0, SIMH_ZBLK_CLUSTER_SIZE);
    memset(oracle + 12ULL * SIMH_ZBLK_CLUSTER_SIZE, 0, SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, 12ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);

    assert(simh_blkio_flush_sync(blk_id) == 0);
    simh_blkio_close(blk_id);

    assert(simh_zblk_open_disk(zpath, false, &blk_id) == 0);
    for (uint64_t off = 0ULL; off < virt_sz; ) {
        uint32_t step = (uint32_t)(((off / 4096ULL) % 2 == 0ULL) ? 196608u : 13579u);
        if (off + step > virt_sz)
            step = (uint32_t)(virt_sz - off);
        assert(simh_blkio_read_sync(blk_id, off, step, got) == 0);
        assert(memcmp(got, oracle + off, step) == 0);
        off += step;
    }

    simh_blkio_close(blk_id);
    free(oracle);
    free(tmp);
    free(got);
}

/* 3. Tape Mode: variable-record framed stream + FILEMARK + EOM + REWIND + SPACE across reopen */
static void test_tape_framed_records(const char *dir)
{
    char tpath[512];
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    uint8_t *rec1 = (uint8_t *)malloc(333u);
    uint8_t *rec2 = (uint8_t *)malloc(48000u);
    uint8_t *rec3 = (uint8_t *)malloc(65536u);
    uint8_t *rec4 = (uint8_t *)malloc(8192u);
    uint8_t *rbuf = (uint8_t *)malloc(131072u);
    uint32_t got_len = 0u, fms = 0u;
    uint64_t nrecs = 0ULL, cur = 0ULL;
    uint8_t dens = 0u;
    bool fm = false, eod = false;
    int32_t moved = 0;

    assert(rec1 && rec2 && rec3 && rec4 && rbuf);
    fill_compressible(rec1, 333u, 1u);
    fill_compressible(rec2, 48000u, 2u);
    fill_incompressible(rec3, 65536u, 3u);
    fill_semi_compressible(rec4, 8192u, 4u);

    snprintf(tpath, sizeof(tpath), "%s/archive.ztap", dir);
    assert(simh_zblk_create_tape(tpath, 0x1Au) == 0);
    assert(simh_zblk_open_tape(tpath, false, &blk_id) == 0);

    assert(simh_zblk_tape_write_record(blk_id, rec1, 333u) == 0);
    assert(simh_zblk_tape_write_record(blk_id, rec2, 48000u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 1u) == 0);
    assert(simh_zblk_tape_write_record(blk_id, rec3, 65536u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 1u) == 0);
    assert(simh_zblk_tape_write_record(blk_id, rec4, 8192u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 1u) == 0);
    assert(simh_zblk_tape_write_eom(blk_id) == 0);

    assert(simh_zblk_tape_get_stats(blk_id, &nrecs, &cur, &fms, &dens) == 0);
    assert(nrecs >= 7ULL && fms == 3u && dens == 0x1Au);
    simh_blkio_close(blk_id);

    assert(simh_zblk_open_tape(tpath, false, &blk_id) == 0);
    assert(simh_zblk_tape_get_stats(blk_id, &nrecs, &cur, &fms, &dens) == 0);
    assert(nrecs >= 7ULL && cur == 0ULL && fms == 3u && dens == 0x1Au);

    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 333u && !fm && !eod && memcmp(rbuf, rec1, 333u) == 0);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 48000u && !fm && !eod && memcmp(rbuf, rec2, 48000u) == 0);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 0u && fm && !eod);

    assert(simh_zblk_tape_space(blk_id, 1u, 1, &moved, &fm, &eod) == 0);
    assert(moved == 1 && !eod);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 8192u && !fm && !eod && memcmp(rbuf, rec4, 8192u) == 0);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 0u && fm && !eod);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 0u && !fm && eod);

    assert(simh_zblk_tape_rewind(blk_id) == 0);
    assert(simh_zblk_tape_space(blk_id, 0u, 1, &moved, &fm, &eod) == 0);
    assert(moved == 1 && !fm && !eod);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 48000u && !fm && !eod && memcmp(rbuf, rec2, 48000u) == 0);

    simh_blkio_close(blk_id);
    free(rec1);
    free(rec2);
    free(rec3);
    free(rec4);
    free(rbuf);
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";
    assert(simh_blkio_init(4u) == 0);
    test_sparse_and_autodetect(dir);
    test_disk_rmw_multicluster_cow_and_raw(dir);
    test_tape_framed_records(dir);
    simh_blkio_quiesce();
    simh_blkio_shutdown();
    printf("ALPHA_ZBLK_TEST_OK\n");
    return 0;
}
"""


def _pick_temp_base() -> str | None:
    img_dir = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    cand = os.path.join(img_dir, "alpha")
    if os.path.isdir(cand) and os.access(cand, os.W_OK):
        return cand
    return None


def _kill_pg(proc: subprocess.Popen) -> None:
    if proc.poll() is not None:
        return
    if hasattr(os, "killpg") and hasattr(signal, "SIGKILL"):
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except OSError:
            pass
    try:
        proc.kill()
    except OSError:
        pass


def _run_live_clipper_check(simh: str, td: str) -> None:
    z_disk = os.path.join(td, "sparse100m.zblk").replace("\\", "/")
    cmds = "\n".join([
        "set dka0 model=RZ1DB",
        f"attach dka0 {z_disk}",
        "show dka0",
        "detach dka0",
        "quit",
    ]) + "\n"
    env = os.environ.copy()
    env.setdefault("SDL_VIDEODRIVER", "dummy")
    proc = subprocess.Popen(
        [simh],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        env=env,
        start_new_session=True,
    )
    try:
        out, err = proc.communicate(cmds, timeout=25.0)
    except subprocess.TimeoutExpired:
        _kill_pg(proc)
        raise
    assert proc.returncode == 0, f"clipper ZBLK/preset check failed rc={proc.returncode}:\n{out}\n{err}"
    assert "SIMH-ZBLK v1 container (104857600 bytes)" in out, f"Expected 100 MB ZBLK attach on DKA0:\n{out}"
    assert "RZ1DB-CS" in out, f"Expected FB-030 RZ1DB preset on DKA0:\n{out}"
    assert "SNG-" in out, f"Expected synthetic SNG- serial on DKA0:\n{out}"
    assert "(C) DEC" not in out, f"Forbidden copyright marker in DKA0 preset:\n{out}"


def main() -> int:
    ap = argparse.ArgumentParser(description="Standalone Alpha SIMH-ZBLK & FB-030 preset suite.")
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", f"clipper{EXE}"))
    args = ap.parse_args()

    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("FAIL: no C compiler found", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="alpha_zblk_", dir=_pick_temp_base()) as td:
        src = os.path.join(td, "test_alpha_zblk.c")
        exe = os.path.join(td, f"test_alpha_zblk{EXE}")
        with open(src, "w", encoding="utf-8") as f:
            f.write(C_HARNESS)

        cmd = [
            cc,
            "-std=c11",
            "-D_GNU_SOURCE",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O2",
            "-pthread",
            f"-I{ALPHA_DIR}",
            src,
            os.path.join(ALPHA_DIR, "simh_zblk.c"),
            os.path.join(ALPHA_DIR, "simh_blkio.c"),
            "-lz",
            "-o",
            exe,
        ]
        comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        if comp.returncode != 0:
            print(f"FAIL: compile failed (rc={comp.returncode}):\n{comp.stderr[-1200:]}", file=sys.stderr)
            return 1

        env_thr = os.environ.copy()
        env_thr.pop("SIMH_SYNC_IO", None)
        r1 = subprocess.run([exe, td], env=env_thr, capture_output=True, text=True, timeout=60)
        if r1.returncode != 0 or "ALPHA_ZBLK_TEST_OK" not in r1.stdout:
            print(f"FAIL: threaded ZBLK run failed (rc={r1.returncode})\nstdout={r1.stdout}\nstderr={r1.stderr[-800:]}",
                  file=sys.stderr)
            return 1
        print(r1.stdout.strip())

        env_sync = os.environ.copy()
        env_sync["SIMH_SYNC_IO"] = "1"
        r2 = subprocess.run([exe, td], env=env_sync, capture_output=True, text=True, timeout=60)
        if r2.returncode != 0 or "ALPHA_ZBLK_TEST_OK" not in r2.stdout:
            print(f"FAIL: SIMH_SYNC_IO=1 ZBLK run failed (rc={r2.returncode})\nstdout={r2.stdout}\nstderr={r2.stderr[-800:]}",
                  file=sys.stderr)
            return 1

        if os.path.isfile(args.simh):
            _run_live_clipper_check(args.simh, td)
            print("  [PASS] clipper live DKA0 SIMH-ZBLK auto-detect + FB-030 RZ1DB preset")

    print("PASS: test_alpha_zblk (100MB sparse<200KB, RMW/128KB/CoW/RAW, pending_count, tape, SIMH_SYNC_IO=1, clipper)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
