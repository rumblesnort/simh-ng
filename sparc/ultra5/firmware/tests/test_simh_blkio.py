#!/usr/bin/env python3
# test_simh_blkio.py: Standalone Layer 1 & Layer 2 Storage I/O Stress/Unit Test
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

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
SPARC_DIR = os.path.normpath(os.path.join(TESTS_DIR, "..", "..", ".."))

C_HARNESS = r"""
#include "simh_blkio.h"
#include "simh_proto_ide.h"
#include "simh_proto_scsi.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

static void blkio_test_sleep_200us(void)
{
#if defined(_WIN32)
    Sleep(1);
#else
    struct timespec ts = { 0, 200000L };
    nanosleep(&ts, NULL);
#endif
}

static void blkio_test_sleep_2ms(void)
{
#if defined(_WIN32)
    Sleep(2);
#else
    struct timespec ts = { 0, 2000000L };
    nanosleep(&ts, NULL);
#endif
}

static _Atomic uint32_t g_notify_hits = 0;

static void notify_cb(void *ctx)
{
    (void)ctx;
    atomic_fetch_add_explicit(&g_notify_hits, 1u, memory_order_release);
}

static void fill_pattern(uint8_t *buf, uint32_t len, uint32_t seed)
{
    uint32_t i;
    for (i = 0u; i < len; i++)
        buf[i] = (uint8_t)((seed * 31u + i * 17u) ^ (i >> 8));
}

static void drain_expect(uint32_t expected, int *seen_mask)
{
    uint32_t got = 0u;
    int spins = 0;
    while (got < expected) {
        SIMH_BLKIO_REQ *r = simh_blkio_poll_done();
        if (!r) {
            blkio_test_sleep_200us();
            spins++;
            assert(spins < 10000);
            continue;
        }
        assert(r->status == 0);
        if (seen_mask)
            seen_mask[r->tag] = 1;
        simh_blkio_free_req(r);
        got++;
    }
    assert(simh_blkio_pending_count() == 0u);
}

/* Custom backend verifying strict per-target FIFO ordering under artificial delay. */
typedef struct MEM_FIFO_CTX {
    uint8_t          *data;
    uint32_t          size;
    _Atomic uint32_t  active;
    _Atomic uint32_t  max_active;
    _Atomic uint32_t  flush_cnt;
    _Atomic uint32_t  seq;
} MEM_FIFO_CTX;

static int mem_read(void *ctx, uint64_t off, uint32_t len, uint8_t *buf)
{
    MEM_FIFO_CTX *m = (MEM_FIFO_CTX *)ctx;
    uint32_t cur = atomic_fetch_add(&m->active, 1u) + 1u;
    if (cur > atomic_load(&m->max_active))
        atomic_store(&m->max_active, cur);
    if (off > m->size || len > m->size - off) {
        atomic_fetch_sub(&m->active, 1u);
        return -EIO;
    }
    memcpy(buf, m->data + off, len);
    atomic_fetch_sub(&m->active, 1u);
    return 0;
}

static int mem_write(void *ctx, uint64_t off, uint32_t len, const uint8_t *buf)
{
    MEM_FIFO_CTX *m = (MEM_FIFO_CTX *)ctx;
    uint32_t cur = atomic_fetch_add(&m->active, 1u) + 1u;
    uint32_t s = atomic_fetch_add(&m->seq, 1u);
    if (cur > atomic_load(&m->max_active))
        atomic_store(&m->max_active, cur);
    /* Delay first write to catch any violation of per-target FIFO serialization. */
    if ((s & 3u) == 0u) {
        blkio_test_sleep_2ms();
    }
    if (off > m->size || len > m->size - off) {
        atomic_fetch_sub(&m->active, 1u);
        return -ENOSPC;
    }
    memcpy(m->data + off, buf, len);
    atomic_fetch_sub(&m->active, 1u);
    return 0;
}

static int mem_flush(void *ctx)
{
    MEM_FIFO_CTX *m = (MEM_FIFO_CTX *)ctx;
    atomic_fetch_add(&m->flush_cnt, 1u);
    return 0;
}

static uint64_t mem_cap(void *ctx)
{
    return ((MEM_FIFO_CTX *)ctx)->size;
}

static void mem_close(void *ctx)
{
    (void)ctx;
}

static const SIMH_BLKIO_OPS g_mem_ops = {
    mem_read, mem_write, mem_flush, mem_cap, mem_close
};

static int make_temp_disk(const char *dir, const char *name, uint32_t bytes, char *path_out, size_t path_sz)
{
    int fd;
    uint8_t *z;
    snprintf(path_out, path_sz, "%s/%s", dir, name);
    fd = open(path_out, O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0600);
    assert(fd >= 0);
    z = (uint8_t *)calloc(1u, bytes);
    assert(z != NULL);
    assert(write(fd, z, bytes) == (ssize_t)bytes);
    free(z);
    return fd;
}

static void test_parallel_4_targets(const char *dir, bool sync_mode)
{
    uint32_t ids[4];
    int fds[4];
    char paths[4][256];
    uint32_t i, j;
    const uint32_t disk_sz = 128u * 1024u;
    const uint32_t chunk = 4096u;
    uint8_t expect[4096], got[4096];
    int seen[16];

    assert(simh_blkio_init(4u) == 0);
    simh_blkio_set_sync_mode(sync_mode);
    simh_blkio_set_notify_cb(notify_cb, NULL);
    atomic_store(&g_notify_hits, 0u);

    for (i = 0u; i < 4u; i++) {
        char nm[32];
        snprintf(nm, sizeof(nm), "t%u_%d.img", i, sync_mode ? 1 : 0);
        fds[i] = make_temp_disk(dir, nm, disk_sz, paths[i], sizeof(paths[i]));
        assert(simh_blkio_open_raw(fds[i], disk_sz, false, &ids[i]) == 0);
        assert(simh_blkio_get_capacity(ids[i]) == disk_sz);
    }

    /* Submit 4 overlapping writes across 4 targets simultaneously. */
    memset(seen, 0, sizeof(seen));
    for (j = 0u; j < 4u; j++) {
        for (i = 0u; i < 4u; i++) {
            SIMH_BLKIO_REQ *r = simh_blkio_alloc_req(chunk);
            assert(r != NULL);
            r->tag = j * 4u + i;
            r->blk_id = ids[i];
            r->op = BLKIO_OP_WRITE;
            r->offset = (uint64_t)j * chunk;
            r->len = chunk;
            fill_pattern(r->buf, chunk, 100u * i + j + (sync_mode ? 7u : 0u));
            assert(simh_blkio_submit(r) == 0);
        }
    }
    drain_expect(16u, seen);
    for (i = 0u; i < 16u; i++)
        assert(seen[i] == 1);
    assert(atomic_load(&g_notify_hits) >= 16u);

    /* Explicit flush barrier across all 4 targets. */
    for (i = 0u; i < 4u; i++) {
        SIMH_BLKIO_REQ *r = simh_blkio_alloc_req(0u);
        assert(r != NULL);
        r->tag = i;
        r->blk_id = ids[i];
        r->op = BLKIO_OP_FLUSH;
        assert(simh_blkio_submit(r) == 0);
    }
    drain_expect(4u, NULL);

    /* Read back and verify every byte via synchronous Layer 1 helper. */
    for (i = 0u; i < 4u; i++) {
        for (j = 0u; j < 4u; j++) {
            fill_pattern(expect, chunk, 100u * i + j + (sync_mode ? 7u : 0u));
            assert(simh_blkio_read_sync(ids[i], (uint64_t)j * chunk, chunk, got) == 0);
            assert(memcmp(expect, got, chunk) == 0);
        }
    }

    for (i = 0u; i < 4u; i++) {
        simh_blkio_close(ids[i]);
        close(fds[i]);
    }
    simh_blkio_quiesce();
}

static void test_same_target_fifo_and_flush(void)
{
    MEM_FIFO_CTX m;
    uint32_t id = SIMH_BLKIO_INVALID_ID;
    uint32_t round;
    uint8_t expect[512];
    int spins;

    memset(&m, 0, sizeof(m));
    m.size = 64u * 1024u;
    m.data = (uint8_t *)calloc(1u, m.size);
    assert(m.data != NULL);

    assert(simh_blkio_init(4u) == 0);
    simh_blkio_set_sync_mode(false);
    assert(simh_blkio_open_custom(&g_mem_ops, &m, false, &id) == 0);

    /* Queue WRITE(v1) -> WRITE(v2) -> FLUSH -> READ to the EXACT same offset. */
    for (round = 0u; round < 6u; round++) {
        SIMH_BLKIO_REQ *w1 = simh_blkio_alloc_req(512u);
        SIMH_BLKIO_REQ *w2 = simh_blkio_alloc_req(512u);
        SIMH_BLKIO_REQ *fl = simh_blkio_alloc_req(0u);
        SIMH_BLKIO_REQ *rd = simh_blkio_alloc_req(512u);
        uint32_t got = 0u;
        assert(w1 && w2 && fl && rd);

        fill_pattern(w1->buf, 512u, 1000u + round * 2u);
        w1->tag = 1u; w1->blk_id = id; w1->op = BLKIO_OP_WRITE; w1->offset = 4096u; w1->len = 512u;

        fill_pattern(w2->buf, 512u, 1001u + round * 2u);
        w2->tag = 2u; w2->blk_id = id; w2->op = BLKIO_OP_WRITE; w2->offset = 4096u; w2->len = 512u;

        fl->tag = 3u; fl->blk_id = id; fl->op = BLKIO_OP_FLUSH;
        rd->tag = 4u; rd->blk_id = id; rd->op = BLKIO_OP_READ; rd->offset = 4096u; rd->len = 512u;

        assert(simh_blkio_submit(w1) == 0);
        assert(simh_blkio_submit(w2) == 0);
        assert(simh_blkio_submit(fl) == 0);
        assert(simh_blkio_submit(rd) == 0);

        fill_pattern(expect, 512u, 1001u + round * 2u);
        spins = 0;
        while (got < 4u) {
            SIMH_BLKIO_REQ *r = simh_blkio_poll_done();
            if (!r) {
                blkio_test_sleep_200us();
                assert(++spins < 10000);
                continue;
            }
            assert(r->status == 0);
            /* Strict FIFO completion order: 1 -> 2 -> 3 -> 4 */
            assert(r->tag == got + 1u);
            if (r->tag == 4u)
                assert(memcmp(r->buf, expect, 512u) == 0);
            simh_blkio_free_req(r);
            got++;
        }
    }

    assert(atomic_load(&m.max_active) == 1u); /* zero concurrent overlap on same target */
    assert(atomic_load(&m.flush_cnt) == 6u);
    simh_blkio_close(id);
    free(m.data);
    simh_blkio_quiesce();
}

static void test_layer2_ide_and_scsi(const char *dir)
{
    char hdd_path[256], cd_path[256], scsi_path[256];
    int hdd_fd, cd_fd, scsi_fd;
    uint32_t hdd_id, cd_id, scsi_id;
    SIMH_IDE_DRIVE drv, cd, lba48;
    uint8_t id_buf[512], buf[4096], cdb[12], ref[2048];
    uint32_t out_len = 0u;
    bool out_err = false;
    SIMH_SCSI_DEV sd;
    SIMH_SCSI_RESP resp;
    static const struct {
        SIMH_SCSI_PRESET preset;
        uint8_t dev_type;
        const char *vendor;
        const char *prod;
    } presets[] = {
        { SIMH_SCSI_DISK_UNIPACK,   0x00u, "SUN     ", "UNIPACK 9G      " },
        { SIMH_SCSI_DISK_MULTIPACK, 0x00u, "SUN     ", "MULTIPACK 18G   " },
        { SIMH_SCSI_CDROM_SUN,      0x05u, "SUN     ", "CD-ROM XM-6201TA" },
        { SIMH_SCSI_TAPE_DDS3,      0x01u, "SONY    ", "SDT-9000        " },
        { SIMH_SCSI_TAPE_DDS4,      0x01u, "SONY    ", "SDT-10000       " },
        { SIMH_SCSI_TAPE_EXB8505,   0x01u, "EXABYTE ", "EXB-8505        " },
        { SIMH_SCSI_TAPE_DLT7000,   0x01u, "QUANTUM ", "DLT7000         " },
    };
    size_t k;

    assert(simh_blkio_init(4u) == 0);
    hdd_fd = make_temp_disk(dir, "ide_hdd.img", 64u * 1024u, hdd_path, sizeof(hdd_path));
    cd_fd  = make_temp_disk(dir, "ide_cd.iso",  64u * 1024u, cd_path,  sizeof(cd_path));
    scsi_fd = make_temp_disk(dir, "scsi.img",   64u * 1024u, scsi_path, sizeof(scsi_path));
    fill_pattern(ref, 2048u, 55u);
    assert(lseek(cd_fd, 2048, SEEK_SET) == 2048);
    assert(write(cd_fd, ref, 2048u) == 2048);
    assert(simh_blkio_open_raw(hdd_fd, 64u * 1024u, false, &hdd_id) == 0);
    assert(simh_blkio_open_raw(cd_fd,  64u * 1024u, true,  &cd_id) == 0);
    assert(simh_blkio_open_raw(scsi_fd, 64u * 1024u, false, &scsi_id) == 0);

    /* IDE ATA IDENTIFY + R/W + FLUSH */
    simh_proto_ide_init_drive(&drv, hdd_id, false, false, 128u, "SUN     SIMH TEST DISK", "SN123", "1.0");
    simh_proto_ide_build_identify(&drv, id_buf);
    assert(id_buf[0] == 0x40u && id_buf[1] == 0x00u);
    assert((uint32_t)(id_buf[120] | (id_buf[121] << 8)) == 128u);
    fill_pattern(ref, 1024u, 77u);
    assert(simh_proto_ide_write_sync(&drv, 4u, 2u, ref) == 0);
    assert(simh_proto_ide_flush(&drv) == 0);
    assert(simh_proto_ide_read_sync(&drv, 4u, 2u, buf) == 0);
    assert(memcmp(ref, buf, 1024u) == 0);

    /* IDE LBA48 IDENTIFY check */
    simh_proto_ide_init_drive(&lba48, hdd_id, false, false, 0x100000000ULL, "BIG DISK", NULL, NULL);
    simh_proto_ide_build_identify(&lba48, id_buf);
    assert((id_buf[167] & 0x04u) != 0u);
    assert(id_buf[204] == 0x01u); /* bit 32 */

    /* IDE ATAPI INQUIRY / EVPD reject / READ CAPACITY / READ(10) / REQUEST SENSE */
    fill_pattern(ref, 2048u, 55u);
    simh_proto_ide_init_drive(&cd, cd_id, true, true, 128u, NULL, NULL, NULL);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x12u; cdb[4] = 36u;
    assert(simh_proto_ide_atapi_exec(&cd, cdb, buf, sizeof(buf), &out_len, &out_err) == 0);
    assert(!out_err && out_len == 36u && buf[0] == 0x05u);
    assert(memcmp(buf + 16, "CD-ROM XM-6201TA", 16u) == 0);
    cdb[1] = 0x01u; /* EVPD=1 rejected */
    assert(simh_proto_ide_atapi_exec(&cd, cdb, buf, sizeof(buf), &out_len, &out_err) != 0);
    assert(out_err && cd.sense_key == 0x05u && cd.sense_asc == 0x24u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x03u;
    assert(simh_proto_ide_atapi_exec(&cd, cdb, buf, sizeof(buf), &out_len, &out_err) == 0);
    assert(!out_err && buf[2] == 0x05u && buf[12] == 0x24u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x25u;
    assert(simh_proto_ide_atapi_exec(&cd, cdb, buf, sizeof(buf), &out_len, &out_err) == 0);
    assert(buf[3] == 31u && buf[6] == 0x08u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x28u; cdb[5] = 1u; cdb[8] = 1u;
    assert(simh_proto_ide_atapi_exec(&cd, cdb, buf, sizeof(buf), &out_len, &out_err) == 0);
    assert(!out_err && out_len == 2048u && memcmp(buf, ref, 2048u) == 0);

    /* SCSI personalities (UniPack, MultiPack, CD-ROM, DDS-3, DDS-4, EXB-8505, DLT7000) */
    for (k = 0u; k < sizeof(presets) / sizeof(presets[0]); k++) {
        simh_proto_scsi_init_dev(&sd, presets[k].preset, scsi_id, 64u * 1024u, false, "SER-0001");
        memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x12u; cdb[4] = 36u;
        assert(simh_proto_scsi_exec_cdb(&sd, cdb, 6u, buf, sizeof(buf), &resp) == 0);
        assert(resp.status == 0x00u && resp.data_len == 36u);
        assert(buf[0] == presets[k].dev_type);
        assert(memcmp(buf + 8, presets[k].vendor, 8u) == 0);
        assert(memcmp(buf + 16, presets[k].prod, 16u) == 0);
    }

    /* SCSI Disk READ CAPACITY(10), WRITE(10), READ(10), SYNCHRONIZE CACHE(10), EVPD 0x80 */
    simh_proto_scsi_init_dev(&sd, SIMH_SCSI_DISK_UNIPACK, scsi_id, 64u * 1024u, false, "UNIPACK123456789");
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x25u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 10u, buf, sizeof(buf), &resp) == 0);
    assert(buf[3] == 127u && buf[6] == 0x02u && buf[7] == 0x00u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x2Au; cdb[5] = 8u; cdb[8] = 2u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 10u, NULL, 0u, &resp) == 0);
    assert(resp.data_dir == SIMH_SCSI_DIR_OUT && resp.write_len == 1024u);
    fill_pattern(ref, 1024u, 222u);
    assert(simh_proto_scsi_commit_write(&sd, resp.write_offset, resp.write_len, ref) == 0);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x35u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 10u, NULL, 0u, &resp) == 0);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x28u; cdb[5] = 8u; cdb[8] = 2u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 10u, buf, sizeof(buf), &resp) == 0);
    assert(resp.data_len == 1024u && memcmp(buf, ref, 1024u) == 0);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x12u; cdb[1] = 0x01u; cdb[2] = 0x80u; cdb[4] = 20u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 6u, buf, sizeof(buf), &resp) == 0);
    assert(memcmp(buf + 4, "UNIPACK123456789", 16u) == 0);

    /* SCSI Tape REWIND / READ BLOCK LIMITS / WRITE / WRITE FILEMARKS / SPACE */
    simh_proto_scsi_init_dev(&sd, SIMH_SCSI_TAPE_DLT7000, scsi_id, 64u * 1024u, false, "DLT001");
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x05u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 6u, buf, sizeof(buf), &resp) == 0);
    assert(buf[1] == 0x02u && buf[5] == 0x01u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x0Au; cdb[1] = 0x01u; cdb[4] = 2u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 6u, NULL, 0u, &resp) == 0);
    assert(resp.write_offset == 0u && resp.write_len == 1024u);
    assert(simh_proto_scsi_commit_write(&sd, resp.write_offset, resp.write_len, ref) == 0);
    assert(sd.tape_pos_bytes == 1024u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x10u; cdb[4] = 1u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 6u, NULL, 0u, &resp) == 0);
    assert(sd.tape_filemarks == 1u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x01u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 6u, NULL, 0u, &resp) == 0);
    assert(sd.tape_pos_bytes == 0u);
    memset(cdb, 0, sizeof(cdb)); cdb[0] = 0x08u; cdb[1] = 0x01u; cdb[4] = 2u;
    assert(simh_proto_scsi_exec_cdb(&sd, cdb, 6u, buf, sizeof(buf), &resp) == 0);
    assert(resp.data_len == 1024u && memcmp(buf, ref, 1024u) == 0);

    simh_blkio_close(hdd_id);
    simh_blkio_close(cd_id);
    simh_blkio_close(scsi_id);
    close(hdd_fd);
    close(cd_fd);
    close(scsi_fd);
    simh_blkio_shutdown();
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";
    test_parallel_4_targets(dir, false);
    test_parallel_4_targets(dir, true);
    test_same_target_fifo_and_flush();
    test_layer2_ide_and_scsi(dir);
    printf("SIMH_BLKIO_TEST_OK\n");
    return 0;
}
"""


def _pick_temp_base() -> str | None:
    img_dir = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    cand = os.path.join(img_dir, "sparc")
    if os.path.isdir(cand) and os.access(cand, os.W_OK):
        return cand
    return None


def main() -> int:
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("FAIL: no C compiler found", file=sys.stderr)
        return 1

    exe_ext = ".exe" if os.name == "nt" else ""
    with tempfile.TemporaryDirectory(prefix="blkio_test_", dir=_pick_temp_base()) as td:
        src = os.path.join(td, "test_harness.c")
        exe = os.path.join(td, f"test_harness{exe_ext}")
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
            "-pthread",
            f"-I{SPARC_DIR}",
            src,
            os.path.join(SPARC_DIR, "simh_blkio.c"),
            os.path.join(SPARC_DIR, "simh_proto_ide.c"),
            os.path.join(SPARC_DIR, "simh_proto_scsi.c"),
            "-o",
            exe,
        ]
        comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        if comp.returncode != 0:
            print(f"FAIL: compile failed (rc={comp.returncode}):\n{comp.stderr[-800:]}", file=sys.stderr)
            return 1

        # 1. Threaded mode (default)
        env_thr = os.environ.copy()
        env_thr.pop("SIMH_SYNC_IO", None)
        r1 = subprocess.run([exe, td], env=env_thr, capture_output=True, text=True, timeout=60)
        if r1.returncode != 0 or "SIMH_BLKIO_TEST_OK" not in r1.stdout:
            print(f"FAIL: threaded run failed (rc={r1.returncode})\nstdout={r1.stdout}\nstderr={r1.stderr[-800:]}", file=sys.stderr)
            return 1

        # 2. SIMH_SYNC_IO=1 parity mode
        env_sync = os.environ.copy()
        env_sync["SIMH_SYNC_IO"] = "1"
        r2 = subprocess.run([exe, td], env=env_sync, capture_output=True, text=True, timeout=60)
        if r2.returncode != 0 or "SIMH_BLKIO_TEST_OK" not in r2.stdout:
            print(f"FAIL: SIMH_SYNC_IO=1 run failed (rc={r2.returncode})\nstdout={r2.stdout}\nstderr={r2.stderr[-800:]}", file=sys.stderr)
            return 1

    print("PASS: test_simh_blkio (4-target parallel, FIFO+flush, SIMH_SYNC_IO=1 parity, IDE+ATAPI+SCSI+tape)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
