#!/usr/bin/env python3
# test_simh_zblk.py: Standalone Layer 1 SIMH-ZBLK Disk & Tape Durability Suite
#
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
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
FW_DIR = os.path.dirname(TESTS_DIR)
SPARC_DIR = os.path.normpath(os.path.join(FW_DIR, "..", ".."))
REPO_ROOT = os.path.normpath(os.path.join(SPARC_DIR, ".."))

C_HARNESS = r"""
#include "simh_zblk.h"
#include "simh_proto_scsi.h"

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
        /* Structured repeating pattern (compresses >10:1 under zlib-1, non-zero) */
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
        buf[i] = (uint8_t)(x & 0x3Fu); /* 6-bit alphabet -> expands compressed size vs 3-bit */
    }
}

static void fill_incompressible(uint8_t *buf, uint32_t len, uint32_t seed)
{
    /* Full-entropy SplitMix64 PRNG -> zlib output exceeds 65536 B, triggering ZBLK_FLAG_RAW */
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
}

/* 1. Sparse + compression proof (100 MB virtual disk + 1 MB compressible < 200 KB on disk) */
static void test_sparse_and_autodetect(const char *dir)
{
    char zpath[512], rawpath[512];
    const uint64_t virt_sz = 100ULL * 1024ULL * 1024ULL; /* 100 MiB */
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    uint8_t *wbuf, *rbuf;
    uint64_t on_disk;
    int fd, rfd;
    uint16_t kind = 0u;
    uint64_t peek_sz = 0ULL;

    snprintf(zpath, sizeof(zpath), "%s/sparse100m.zblk", dir);
    snprintf(rawpath, sizeof(rawpath), "%s/plain.dsk", dir);

    /* Raw non-ZBLK auto-detect negative check (must not disturb FD offset) */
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

    /* Write 16 x 64 KB = 1 MiB scattered across all 4 32-MiB L1 regions of the 100 MB disk */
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

    /* Reopen read-only, verify all 16 written clusters AND unwritten sparse zero clusters */
    assert(simh_zblk_open_disk(zpath, true, &blk_id) == 0);
    for (uint32_t i = 0u; i < 16u; i++) {
        uint64_t off = ((uint64_t)i * 6ULL * 1024ULL * 1024ULL);
        fill_compressible(wbuf, SIMH_ZBLK_CLUSTER_SIZE, 100u + i);
        assert(simh_blkio_read_sync(blk_id, off, SIMH_ZBLK_CLUSTER_SIZE, rbuf) == 0);
        assert(memcmp(wbuf, rbuf, SIMH_ZBLK_CLUSTER_SIZE) == 0);

        /* Unwritten neighbor cluster must read back all-zeros */
        assert(simh_blkio_read_sync(blk_id, off + SIMH_ZBLK_CLUSTER_SIZE,
                                    SIMH_ZBLK_CLUSTER_SIZE, rbuf) == 0);
        for (uint32_t k = 0u; k < SIMH_ZBLK_CLUSTER_SIZE; k++)
            assert(rbuf[k] == 0u);
    }
    /* Read-only enforcement */
    assert(simh_blkio_write_sync(blk_id, 0ULL, 512u, wbuf) == -EROFS);
    simh_blkio_close(blk_id);

    free(wbuf);
    free(rbuf);
}

/* 2. Sub-cluster RMW, cross-128KB multi-cluster R/W, overwrite-expansion relocation,
      incompressible ZBLK_FLAG_RAW fallback, and flush + close + reopen verification */
static void test_disk_rmw_multicluster_cow_and_raw(const char *dir)
{
    char zpath[512];
    const uint64_t virt_sz = 4ULL * 1024ULL * 1024ULL; /* 4 MiB = 64 clusters */
    uint8_t *oracle = (uint8_t *)calloc(1u, (size_t)virt_sz);
    uint8_t *tmp = (uint8_t *)malloc(256u * 1024u);
    uint8_t *got = (uint8_t *)malloc(256u * 1024u);
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;

    assert(oracle && tmp && got);
    snprintf(zpath, sizeof(zpath), "%s/durability4m.zblk", dir);
    assert(simh_zblk_create_disk(zpath, virt_sz) == 0);
    assert(simh_zblk_open_disk(zpath, false, &blk_id) == 0);

    /* A. Initial compressible writes to clusters 1, 2, 3 */
    fill_compressible(tmp, 3u * SIMH_ZBLK_CLUSTER_SIZE, 11u);
    memcpy(oracle + SIMH_ZBLK_CLUSTER_SIZE, tmp, 3u * SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, SIMH_ZBLK_CLUSTER_SIZE,
                                 3u * SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);
    assert(simh_blkio_flush_sync(blk_id) == 0);

    /* B. Sub-cluster unaligned RMW inside cluster 1 and straddling cluster 1->2 boundary */
    fill_incompressible(tmp, 5333u, 22u);
    memcpy(oracle + SIMH_ZBLK_CLUSTER_SIZE + 63000u, tmp, 5333u);
    assert(simh_blkio_write_sync(blk_id, SIMH_ZBLK_CLUSTER_SIZE + 63000u, 5333u, tmp) == 0);

    /* C. Async 128 KiB SIMH_BLKIO_BUF_SIZE bounce-buffer write spanning 3 clusters:
          [32 KiB .. 160 KiB) touches cluster 0, cluster 1, and cluster 2! */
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

        freq = simh_blkio_alloc_req(0u);
        assert(freq != NULL);
        freq->blk_id = blk_id;
        freq->op = BLKIO_OP_FLUSH;
        assert(simh_blkio_submit(freq) == 0);
        drain_all_reqs(2u);
    }

    /* D. Overwrite-expansion relocation on cluster 3:
          small compressible -> medium semi-compressible -> full 64 KB incompressible RAW! */
    fill_compressible(tmp, SIMH_ZBLK_CLUSTER_SIZE, 44u);
    assert(simh_blkio_write_sync(blk_id, 3ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);
    /* Expand in-generation before flush (triggers slot_cap expansion relocation) */
    fill_semi_compressible(tmp, SIMH_ZBLK_CLUSTER_SIZE, 45u);
    assert(simh_blkio_write_sync(blk_id, 3ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);
    assert(simh_blkio_flush_sync(blk_id) == 0);
    /* Overwrite committed cluster with full-entropy incompressible bytes (ZBLK_FLAG_RAW) */
    fill_incompressible(tmp, SIMH_ZBLK_CLUSTER_SIZE, 99u);
    memcpy(oracle + 3ULL * SIMH_ZBLK_CLUSTER_SIZE, tmp, SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, 3ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);

    /* Verify ZBLK_FLAG_RAW does not expand cluster 5 beyond 64 KiB payload:
       write 4 raw incompressible clusters at clusters 10..13 */
    fill_incompressible(tmp, 4u * SIMH_ZBLK_CLUSTER_SIZE, 777u);
    memcpy(oracle + 10ULL * SIMH_ZBLK_CLUSTER_SIZE, tmp, 4u * SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, 10ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 4u * SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);

    /* E. Cross-128KB multi-cluster synchronous write & read (192 KiB at unaligned 17,777 B) */
    fill_semi_compressible(tmp, 192u * 1024u, 888u);
    memcpy(oracle + 20ULL * SIMH_ZBLK_CLUSTER_SIZE + 17777u, tmp, 192u * 1024u);
    assert(simh_blkio_write_sync(blk_id, 20ULL * SIMH_ZBLK_CLUSTER_SIZE + 17777ULL,
                                 192u * 1024u, tmp) == 0);

    /* F. Overwrite cluster 12 back to all-zeros (sparse zero deallocation path) */
    memset(tmp, 0, SIMH_ZBLK_CLUSTER_SIZE);
    memset(oracle + 12ULL * SIMH_ZBLK_CLUSTER_SIZE, 0, SIMH_ZBLK_CLUSTER_SIZE);
    assert(simh_blkio_write_sync(blk_id, 12ULL * SIMH_ZBLK_CLUSTER_SIZE,
                                 SIMH_ZBLK_CLUSTER_SIZE, tmp) == 0);

    /* Flush, close, reopen, and verify EVERY single byte of the 4 MiB virtual disk! */
    assert(simh_blkio_flush_sync(blk_id) == 0);
    simh_blkio_close(blk_id);

    assert(simh_zblk_open_disk(zpath, false, &blk_id) == 0);
    /* Async 128 KiB cross-cluster readback check first */
    {
        SIMH_BLKIO_REQ *rreq = simh_blkio_alloc_req(SIMH_BLKIO_BUF_SIZE);
        SIMH_BLKIO_REQ *done = NULL;
        int spins = 0;
        assert(rreq != NULL);
        rreq->blk_id = blk_id;
        rreq->op = BLKIO_OP_READ;
        rreq->offset = 32768ULL;
        rreq->len = SIMH_BLKIO_BUF_SIZE;
        assert(simh_blkio_submit(rreq) == 0);
        while (!(done = simh_blkio_poll_done())) {
            tiny_sleep();
            assert(++spins < 20000);
        }
        assert(done->status == 0);
        assert(memcmp(done->buf, oracle + 32768u, SIMH_BLKIO_BUF_SIZE) == 0);
        simh_blkio_free_req(done);
    }

    /* Full 4 MiB byte-for-byte verification across variable read sizes */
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

/* 3. Tape Mode: variable-record write + FILEMARK + REWIND + SPACE (records & filemarks)
      + unbounded EOF readback across close + reopen (direct C API + Layer 2 SCSI CDBs) */
static void test_tape_framed_records_and_scsi(const char *dir)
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
    fill_incompressible(rec3, 65536u, 3u); /* raw incompressible tape record */
    fill_semi_compressible(rec4, 8192u, 4u);

    snprintf(tpath, sizeof(tpath), "%s/archive.ztap", dir);
    assert(simh_zblk_create_tape(tpath, 0x25u) == 0); /* DDS-3 density 0x25 */
    assert(simh_zblk_open_tape(tpath, false, &blk_id) == 0);

    /* File 0: rec1 (333 B) + rec2 (48000 B) + FILEMARK */
    assert(simh_zblk_tape_write_record(blk_id, rec1, 333u) == 0);
    assert(simh_zblk_tape_write_record(blk_id, rec2, 48000u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 1u) == 0);
    /* File 1: rec3 (65536 B raw) + FILEMARK */
    assert(simh_zblk_tape_write_record(blk_id, rec3, 65536u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 1u) == 0);
    /* File 2: rec4 (8192 B) + FILEMARK */
    assert(simh_zblk_tape_write_record(blk_id, rec4, 8192u) == 0);
    assert(simh_zblk_tape_write_filemarks(blk_id, 1u) == 0);

    assert(simh_zblk_tape_get_stats(blk_id, &nrecs, &cur, &fms, &dens) == 0);
    assert(nrecs == 7ULL && cur == 7ULL && fms == 3u && dens == 0x25u);

    /* Close and reopen to prove index + filemarks + density persist across restarts! */
    simh_blkio_close(blk_id);
    blk_id = SIMH_BLKIO_INVALID_ID;

    assert(simh_zblk_open_tape(tpath, false, &blk_id) == 0);
    assert(simh_zblk_tape_get_stats(blk_id, &nrecs, &cur, &fms, &dens) == 0);
    assert(nrecs == 7ULL && cur == 0ULL && fms == 3u && dens == 0x25u);

    /* Unbounded sequential read of File 0 -> hits exact FILEMARK (0-byte EOF) after rec1+rec2 */
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 333u && !fm && !eod && memcmp(rbuf, rec1, 333u) == 0);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 48000u && !fm && !eod && memcmp(rbuf, rec2, 48000u) == 0);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 0u && fm && !eod);

    /* SPACE forward 1 filemark (skipping File 1 directly to start of File 2) */
    assert(simh_zblk_tape_space(blk_id, 1u, 1, &moved, &fm, &eod) == 0);
    assert(moved == 1 && !eod);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 8192u && !fm && !eod && memcmp(rbuf, rec4, 8192u) == 0);
    /* Next read hits File 2's trailing FILEMARK; read after that hits exact EOD! */
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 0u && fm && !eod);
    assert(simh_zblk_tape_read_record(blk_id, rbuf, 131072u, &got_len, &fm, &eod) == 0);
    assert(got_len == 0u && !fm && eod);

    /* Now exercise through Layer 2 SCSI-2 SSC-2 CDBs (REWIND, SPACE filemark, READ(6), REQUEST SENSE) */
    {
        SIMH_SCSI_DEV sdev;
        SIMH_SCSI_RESP resp;
        uint8_t cdb[6], sense[18];

        simh_proto_scsi_init_dev(&sdev, SIMH_SCSI_TAPE_DLT7000, blk_id, 0ULL, false, "ZTAPE001");
        /* Container's persisted DDS-3 density 0x25 overrides default preset density */
        assert(sdev.density_code == 0x25u && sdev.tape_filemarks == 3u);

        /* REWIND (0x01) */
        memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x01u;
        assert(simh_proto_scsi_exec_cdb(&sdev, cdb, 6u, NULL, 0u, &resp) == 0);
        assert(resp.status == 0x00u);

        /* SPACE +1 filemark (0x11, code=1) -> lands at File 1 (rec3, 65536 B) */
        memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x11u; cdb[1] = 0x01u; cdb[4] = 1u;
        assert(simh_proto_scsi_exec_cdb(&sdev, cdb, 6u, NULL, 0u, &resp) == 0);
        assert(resp.status == 0x00u && sdev.tape_file_no == 1u);

        /* Variable-block READ(6) (fixed=0, xfer=65536) -> returns exact 65536 B rec3 */
        memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x08u; cdb[2] = 0x01u; cdb[3] = 0x00u; cdb[4] = 0x00u;
        assert(simh_proto_scsi_exec_cdb(&sdev, cdb, 6u, rbuf, 131072u, &resp) == 0);
        assert(resp.status == 0x00u && resp.data_len == 65536u);
        assert(memcmp(rbuf, rec3, 65536u) == 0);

        /* Unbounded second READ(6) hits FILEMARK -> CHECK CONDITION + Sense FILEMARK bit 0x80 */
        assert(simh_proto_scsi_exec_cdb(&sdev, cdb, 6u, rbuf, 131072u, &resp) == 0);
        assert(resp.status == 0x02u && resp.data_len == 0u);
        memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x03u; cdb[4] = 18u;
        assert(simh_proto_scsi_exec_cdb(&sdev, cdb, 6u, sense, sizeof(sense), &resp) == 0);
        assert((sense[0] & 0x80u) != 0u); /* VALID residual */
        assert((sense[2] & 0x80u) != 0u); /* FILEMARK bit */
        assert(sense[12] == 0x00u && sense[13] == 0x01u); /* FILEMARK DETECTED */
    }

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
    test_tape_framed_records_and_scsi(dir);
    simh_blkio_quiesce();
    simh_blkio_shutdown();
    printf("SIMH_ZBLK_TEST_OK\n");
    return 0;
}
"""


def _pick_temp_base() -> str | None:
    img_dir = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    cand = os.path.join(img_dir, "sparc")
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


def _run_live_simh_attach_check(simh: str, prom_bin: str, td: str) -> None:
    z_ide = os.path.join(td, "sparse100m.zblk").replace("\\", "/")
    z_tap = os.path.join(td, "archive.ztap").replace("\\", "/")
    prom_p = prom_bin.replace("\\", "/")
    cmds = "\n".join([
        f"attach ide0 {z_ide}",
        "set glm enable",
        "set glm0 model=SUN9.0G",
        f"attach glm0 {z_ide}",
        "set st0 model=DDS3",
        f"attach st0 {z_tap}",
        f"attach rom {prom_p}",
        "reset all",
        "run",
        "quit",
    ]) + "\n"
    env = os.environ.copy()
    env["SPARC_NO_JIT"] = "1"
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
    assert proc.returncode == 0, f"ultra5 ZBLK attach failed rc={proc.returncode}:\n{out}\n{err}"
    assert "SUN     SIMH ULTRA5 DISK  100 MB" in out, f"Expected 100 MB virtual ZBLK capacity on IDE0:\n{out}"
    assert "SEAGATE ST39102LCSUN9.0G (100 MB)" in out, f"Expected 100 MB virtual ZBLK capacity on GLM0:\n{out}"
    assert "SONY SDT-9000 (tape)" in out, f"Expected ZBLK tape attached on ST0:\n{out}"


def main() -> int:
    ap = argparse.ArgumentParser(description="Standalone SIMH-ZBLK unit & durability suite.")
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", f"ultra5{EXE}"))
    ap.add_argument("--prom-bin", default=os.path.join(FW_DIR, "build", "ultra5_prom.bin"))
    args = ap.parse_args()

    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("FAIL: no C compiler found", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="zblk_test_", dir=_pick_temp_base()) as td:
        src = os.path.join(td, "test_zblk.c")
        exe = os.path.join(td, f"test_zblk{EXE}")
        with open(src, "w", encoding="utf-8") as f:
            f.write(C_HARNESS)

        cmd = [
            cc,
            "-std=c11",
            "-D_GNU_SOURCE",
            "-include",
            "time.h",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O2",
            "-pthread",
            f"-I{SPARC_DIR}",
            src,
            os.path.join(SPARC_DIR, "simh_zblk.c"),
            os.path.join(SPARC_DIR, "simh_blkio.c"),
            os.path.join(SPARC_DIR, "simh_proto_scsi.c"),
            "-lz",
            "-o",
            exe,
        ]
        comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        if comp.returncode != 0:
            print(f"FAIL: compile failed (rc={comp.returncode}):\n{comp.stderr[-1200:]}", file=sys.stderr)
            return 1

        # 1. Default multi-threaded Layer 1 mode
        env_thr = os.environ.copy()
        env_thr.pop("SIMH_SYNC_IO", None)
        r1 = subprocess.run([exe, td], env=env_thr, capture_output=True, text=True, timeout=60)
        if r1.returncode != 0 or "SIMH_ZBLK_TEST_OK" not in r1.stdout:
            print(f"FAIL: threaded ZBLK run failed (rc={r1.returncode})\nstdout={r1.stdout}\nstderr={r1.stderr[-800:]}",
                  file=sys.stderr)
            return 1
        print(r1.stdout.strip())

        # 2. SIMH_SYNC_IO=1 parity mode
        env_sync = os.environ.copy()
        env_sync["SIMH_SYNC_IO"] = "1"
        r2 = subprocess.run([exe, td], env=env_sync, capture_output=True, text=True, timeout=60)
        if r2.returncode != 0 or "SIMH_ZBLK_TEST_OK" not in r2.stdout:
            print(f"FAIL: SIMH_SYNC_IO=1 ZBLK run failed (rc={r2.returncode})\nstdout={r2.stdout}\nstderr={r2.stderr[-800:]}",
                  file=sys.stderr)
            return 1

        # 3. Live BIN/ultra5 auto-detect attach check (IDE0 + GLM0 + ST0)
        if os.path.isfile(args.simh) and os.path.isfile(args.prom_bin):
            _run_live_simh_attach_check(args.simh, args.prom_bin, td)
            print("  [PASS] ultra5 live IDE0/GLM0/ST0 SIMH-ZBLK auto-detect (100 MB virtual capacity)")

    print("PASS: test_simh_zblk (100MB sparse<200KB, RMW/128KB/CoW/RAW, framed tape+filemarks, SIMH_SYNC_IO=1)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
