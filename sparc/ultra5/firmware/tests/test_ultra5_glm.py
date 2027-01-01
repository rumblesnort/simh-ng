#!/usr/bin/env python3
# test_ultra5_glm.py: Symbios 53C875 SCRIPTS unit suite + Ultra 5 X6540A OFW probe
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
SCRATCH_ROOT = os.path.join(os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas"), "sparc")

sys.path.insert(0, os.path.join(FW_DIR, "tools"))
import sparc_asm

C_HARNESS = r"""
#include "simh_hba_53c8xx.h"
#include "simh_zblk.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(_WIN32)
#include <io.h>
#define ftruncate(fd, sz) _chsize_s((fd), (__int64)(sz))
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define MEM_SIZE (1024u * 1024u)

typedef struct TEST_CTX {
    uint8_t *mem;
    bool     irq_level;
    uint32_t irq_rises;
} TEST_CTX;

static bool test_dma_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t len)
{
    TEST_CTX *t = (TEST_CTX *)ctx;
    if (addr > MEM_SIZE || len > MEM_SIZE - addr)
        return false;
    memcpy(dst, t->mem + addr, len);
    return true;
}

static bool test_dma_write(void *ctx, uint32_t addr, const uint8_t *src, uint32_t len)
{
    TEST_CTX *t = (TEST_CTX *)ctx;
    if (addr > MEM_SIZE || len > MEM_SIZE - addr)
        return false;
    memcpy(t->mem + addr, src, len);
    return true;
}

static void test_set_irq(void *ctx, bool level)
{
    TEST_CTX *t = (TEST_CTX *)ctx;
    if (level && !t->irq_level)
        t->irq_rises++;
    t->irq_level = level;
}

static void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t emit_inst(uint8_t *mem, uint32_t pc, uint32_t w0, uint32_t w1)
{
    wr32_le(mem + pc, w0);
    wr32_le(mem + pc + 4u, w1);
    return pc + 8u;
}

static void run_script_cmd(SIMH_53C8XX *s, TEST_CTX *t,
                           uint32_t tid, const uint8_t *msg_out, uint32_t msg_out_len,
                           const uint8_t *cdb, uint32_t cdb_len,
                           uint32_t data_phase, uint32_t data_addr, uint32_t data_len)
{
    const uint32_t sc_base   = 0x1000u;
    const uint32_t msg_addr  = 0x2000u;
    const uint32_t cdb_addr  = 0x2100u;
    const uint32_t st_addr   = 0x2200u;
    const uint32_t msgi_addr = 0x2300u;
    uint32_t pc = sc_base;

    if (msg_out_len > 0u)
        memcpy(t->mem + msg_addr, msg_out, msg_out_len);
    memcpy(t->mem + cdb_addr, cdb, cdb_len);
    t->mem[st_addr] = 0xEEu;
    t->mem[msgi_addr] = 0xEEu;

    if (msg_out_len > 0u) {
        pc = emit_inst(t->mem, pc, 0x41000000u | (tid << 16), 0u); /* SELECT WITH ATN */
        pc = emit_inst(t->mem, pc, 0x06000000u | msg_out_len, msg_addr); /* MOVE MSG_OUT */
    } else {
        pc = emit_inst(t->mem, pc, 0x40000000u | (tid << 16), 0u); /* SELECT */
    }
    pc = emit_inst(t->mem, pc, 0x02000000u | cdb_len, cdb_addr); /* MOVE CMD */
    if (data_len > 0u) {
        pc = emit_inst(t->mem, pc, ((data_phase & 7u) << 24) | data_len, data_addr);
    }
    pc = emit_inst(t->mem, pc, 0x03000001u, st_addr);            /* MOVE STATUS */
    pc = emit_inst(t->mem, pc, 0x07000001u, msgi_addr);          /* MOVE MSG_IN */
    pc = emit_inst(t->mem, pc, 0x48000000u, 0u);                 /* WAIT DISCONNECT */
    pc = emit_inst(t->mem, pc, 0x98080000u, 0xCAFE0001u);        /* INT 0xCAFE0001 */
    (void)pc;

    simh_53c8xx_write_le(s, N8XX_DSP, 4u, sc_base);
    assert(simh_53c8xx_read_byte(s, N8XX_DSTAT) & N8XX_DSTAT_SIR);
    assert(simh_53c8xx_read_le(s, N8XX_DSPS, 4u) == 0xCAFE0001u);
}

static void run_suite(const char *dir, bool sync_mode)
{
    TEST_CTX t;
    SIMH_53C8XX hba;
    SIMH_53C8XX_BUS bus;
    SIMH_SCSI_DEV disk, cd, tape;
    char disk_path[512], tape_path[512];
    int dfd, tfd;
    uint32_t dblk = SIMH_BLKIO_INVALID_ID, tblk = SIMH_BLKIO_INVALID_ID;
    uint8_t zero[4096];
    uint8_t buf[4096];

    memset(&t, 0, sizeof(t));
    memset(zero, 0, sizeof(zero));
    t.mem = (uint8_t *)calloc(1u, MEM_SIZE);
    assert(t.mem != NULL);

    assert(simh_blkio_init(2u) == 0);
    simh_blkio_set_sync_mode(sync_mode);

    snprintf(disk_path, sizeof(disk_path), "%s/glm_disk_%d.img", dir, sync_mode ? 1 : 0);
    snprintf(tape_path, sizeof(tape_path), "%s/glm_tape_%d.img", dir, sync_mode ? 1 : 0);
    dfd = open(disk_path, O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0600);
    tfd = open(tape_path, O_RDWR | O_CREAT | O_TRUNC | O_BINARY, 0600);
    assert(dfd >= 0 && tfd >= 0);
    assert(ftruncate(dfd, 64 * 1024) == 0);
    assert(ftruncate(tfd, 64 * 1024) == 0);
    assert(simh_blkio_open_raw(dfd, 64u * 1024u, false, &dblk) == 0);
    assert(simh_blkio_open_raw(tfd, 64u * 1024u, false, &tblk) == 0);

    /* Verify all FB-030 Sun SCSI presets */
    {
        static const struct {
            const char *name;
            uint8_t dtype;
            const char *ven;
            const char *prod;
            const char *rev;
        } exp[] = {
            { "SUN4.2G", 0x00u, "SEAGATE ", "ST34371W SUN4.2G", "7462" },
            { "SUN9.0G", 0x00u, "SEAGATE ", "ST39102LCSUN9.0G", "6244" },
            { "SUN18G",  0x00u, "SEAGATE ", "ST318203LSUN18G ", "034A" },
            { "XM6201",  0x05u, "TOSHIBA ", "XM6201TASUN32XCD", "1103" },
            { "DDS3",    0x01u, "SONY    ", "SDT-9000        ", "0100" },
            { "DDS4",    0x01u, "SONY    ", "SDT-10000       ", "0100" },
            { "EXB8505", 0x01u, "EXABYTE ", "EXB-8505        ", "0793" },
            { "DLT7000", 0x01u, "QUANTUM ", "DLT7000         ", "245F" }
        };
        for (size_t i = 0; i < sizeof(exp) / sizeof(exp[0]); i++) {
            SIMH_SCSI_PRESET pr;
            SIMH_SCSI_DEV tmp;
            SIMH_SCSI_RESP resp;
            uint8_t cdb[6] = { 0x12u, 0, 0, 0, 36u, 0 };
            char serial[17];
            assert(simh_proto_scsi_preset_by_name(exp[i].name, &pr));
            simh_proto_scsi_format_serial(serial, sizeof(serial), "SP", 0u, (uint32_t)i, (uint32_t)pr);
            simh_proto_scsi_init_dev(&tmp, pr, dblk, 64u * 1024u, false, serial);
            assert(simh_proto_scsi_exec_cdb(&tmp, cdb, 6u, buf, sizeof(buf), &resp) == 0);
            assert(resp.status == 0x00u && resp.data_len == 36u);
            assert(buf[0] == exp[i].dtype);
            assert(memcmp(buf + 8,  exp[i].ven,  8u) == 0);
            assert(memcmp(buf + 16, exp[i].prod, 16u) == 0);
            assert(memcmp(buf + 32, exp[i].rev,  4u) == 0);
        }
    }

    simh_proto_scsi_init_dev(&disk, SIMH_SCSI_SUN_9_0G, dblk, 64u * 1024u, false, "SNSP-0000-1001");
    simh_proto_scsi_init_dev(&cd,   SIMH_SCSI_SUN_XM6201, dblk, 64u * 1024u, true, "SNSP-0002-1002");
    simh_proto_scsi_init_dev(&tape, SIMH_SCSI_TAPE_DDS3, tblk, 64u * 1024u, false, "SNSP-0104-1003");

    memset(&bus, 0, sizeof(bus));
    bus.ctx = &t;
    bus.dma_read = test_dma_read;
    bus.dma_write = test_dma_write;
    bus.set_irq = test_set_irq;
    bus.targets[0] = &disk;
    bus.targets[2] = &cd;
    bus.targets[4] = &tape;

    assert(simh_53c8xx_init(&hba, &bus, 0) == 0);
    simh_53c8xx_set_ram_bar(&hba, 0xA0001000u, true);
    simh_53c8xx_write_byte(&hba, N8XX_DIEN, 0x7Fu);
    simh_53c8xx_write_byte(&hba, N8XX_SIEN0, 0xFFu);
    simh_53c8xx_write_byte(&hba, N8XX_SIEN1, 0xFFu);

    /* 1. Absent target -> Selection Timeout (SIST1.STO) */
    emit_inst(t.mem, 0x1000u, 0x40030000u, 0u); /* SELECT target 3 (absent) */
    simh_53c8xx_write_le(&hba, N8XX_DSP, 4u, 0x1000u);
    assert(simh_53c8xx_read_byte(&hba, N8XX_SIST1) & N8XX_SIST1_STO);
    assert(!t.irq_level);

    /* 2. INQUIRY on target 0 (LUN 0) */
    {
        uint8_t msg[1] = { 0x80u };
        uint8_t cdb[6] = { 0x12u, 0, 0, 0, 36u, 0 };
        memset(t.mem + 0x4000u, 0xAA, 36u);
        run_script_cmd(&hba, &t, 0u, msg, 1u, cdb, 6u, N8XX_PHASE_DATA_IN, 0x4000u, 36u);
        assert(t.mem[0x2200u] == 0x00u);
        assert(t.mem[0x2300u] == 0x00u);
        assert(memcmp(t.mem + 0x4008u, "SEAGATE ", 8u) == 0);
        assert(memcmp(t.mem + 0x4010u, "ST39102LCSUN9.0G", 16u) == 0);
    }

    /* 3. Unsupported LUN 1 -> PQ=0x7F */
    {
        uint8_t msg[1] = { 0x81u };
        uint8_t cdb[6] = { 0x12u, 0, 0, 0, 36u, 0 };
        run_script_cmd(&hba, &t, 0u, msg, 1u, cdb, 6u, N8XX_PHASE_DATA_IN, 0x4000u, 36u);
        assert(t.mem[0x4000u] == 0x7Fu);
    }

    /* 4. READ CAPACITY(10) on target 0 */
    {
        uint8_t cdb[10] = { 0x25u, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        run_script_cmd(&hba, &t, 0u, NULL, 0u, cdb, 10u, N8XX_PHASE_DATA_IN, 0x4100u, 8u);
        assert(t.mem[0x2200u] == 0x00u);
        uint32_t last_lba = ((uint32_t)t.mem[0x4100u] << 24) | ((uint32_t)t.mem[0x4101u] << 16) |
                            ((uint32_t)t.mem[0x4102u] << 8) | t.mem[0x4103u];
        uint32_t bsz = ((uint32_t)t.mem[0x4104u] << 24) | ((uint32_t)t.mem[0x4105u] << 16) |
                       ((uint32_t)t.mem[0x4106u] << 8) | t.mem[0x4107u];
        assert(last_lba == 127u && bsz == 512u);
    }

    /* 5. WRITE(10) -> SYNCHRONIZE CACHE(10) -> READ(10) round-trip */
    {
        uint8_t wcdb[10] = { 0x2Au, 0, 0, 0, 0, 2u, 0, 0, 2u, 0 };
        uint8_t scdb[10] = { 0x35u, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t rcdb[10] = { 0x28u, 0, 0, 0, 0, 2u, 0, 0, 2u, 0 };
        for (uint32_t i = 0; i < 1024u; i++)
            t.mem[0x5000u + i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
        memset(t.mem + 0x6000u, 0, 1024u);
        run_script_cmd(&hba, &t, 0u, NULL, 0u, wcdb, 10u, N8XX_PHASE_DATA_OUT, 0x5000u, 1024u);
        assert(t.mem[0x2200u] == 0x00u);
        run_script_cmd(&hba, &t, 0u, NULL, 0u, scdb, 10u, 0u, 0u, 0u);
        assert(t.mem[0x2200u] == 0x00u);
        run_script_cmd(&hba, &t, 0u, NULL, 0u, rcdb, 10u, N8XX_PHASE_DATA_IN, 0x6000u, 1024u);
        assert(t.mem[0x2200u] == 0x00u);
        assert(memcmp(t.mem + 0x5000u, t.mem + 0x6000u, 1024u) == 0);
    }

    /* 6. Tape WRITE(6) -> WRITE FILEMARKS -> REWIND -> READ(6) -> SPACE -> MODE SENSE(6) */
    {
        uint8_t tw[6] = { 0x0Au, 0x01u, 0, 0, 2u, 0 }; /* 2 x 512 B fixed */
        uint8_t fm[6] = { 0x10u, 0, 0, 0, 1u, 0 };
        uint8_t rw[6] = { 0x01u, 0, 0, 0, 0, 0 };
        uint8_t tr[6] = { 0x08u, 0x01u, 0, 0, 2u, 0 };
        uint8_t sp[6] = { 0x11u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0 }; /* -1 block */
        uint8_t ms[6] = { 0x1Au, 0, 0, 0, 12u, 0 };
        for (uint32_t i = 0; i < 1024u; i++)
            t.mem[0x7000u + i] = (uint8_t)(0xA5u ^ (i & 0xFFu));
        memset(t.mem + 0x8000u, 0, 1024u);
        run_script_cmd(&hba, &t, 4u, NULL, 0u, tw, 6u, N8XX_PHASE_DATA_OUT, 0x7000u, 1024u);
        run_script_cmd(&hba, &t, 4u, NULL, 0u, fm, 6u, 0u, 0u, 0u);
        assert(tape.tape_filemarks == 1u && tape.tape_file_no == 1u);
        run_script_cmd(&hba, &t, 4u, NULL, 0u, rw, 6u, 0u, 0u, 0u);
        assert(tape.tape_pos_bytes == 0u);
        run_script_cmd(&hba, &t, 4u, NULL, 0u, tr, 6u, N8XX_PHASE_DATA_IN, 0x8000u, 1024u);
        assert(memcmp(t.mem + 0x7000u, t.mem + 0x8000u, 1024u) == 0);
        assert(tape.tape_pos_bytes == 1024u);
        run_script_cmd(&hba, &t, 4u, NULL, 0u, sp, 6u, 0u, 0u, 0u);
        assert(tape.tape_pos_bytes == 512u);
        run_script_cmd(&hba, &t, 4u, NULL, 0u, ms, 6u, N8XX_PHASE_DATA_IN, 0x8800u, 12u);
        assert(t.mem[0x8802u] == 0x10u); /* buffered mode */
        assert(t.mem[0x8804u] == 0x25u); /* DDS-3 density code */
    }

    /* 7. Phase mismatch (SIST0.MA) */
    {
        uint32_t pc = 0x1000u;
        pc = emit_inst(t.mem, pc, 0x40000000u, 0u); /* SELECT target 0 -> CMD phase */
        pc = emit_inst(t.mem, pc, 0x01000004u, 0x4000u); /* Wrong phase: expect DATA_IN */
        (void)pc;
        simh_53c8xx_write_le(&hba, N8XX_DSP, 4u, 0x1000u);
        assert(simh_53c8xx_read_byte(&hba, N8XX_SIST0) & N8XX_SIST0_MA);
    }

    /* 8. INTFLY + RMW + MEMORY MOVE + LOAD/STORE DSA-rel + BAR2 SCRIPTS RAM */
    {
        uint32_t dsa = 0x9000u;
        uint32_t ram_base = 0xA0001000u;
        uint8_t prog[128];
        uint32_t p = 0u;
        memset(prog, 0, sizeof(prog));
        wr32_le(t.mem + dsa + 0x10u, 0x12345678u);
        memset(t.mem + 0x9200u, 0, 16u);
        /* MOVE 0x5A -> SCRATCHA0 */
        p = emit_inst(prog, p, 0x78345A00u, 0u);
        /* MOVE SCRATCHA0 -> SFBR (0x72, OR 0) */
        p = emit_inst(prog, p, 0x72340000u, 0u);
        /* MOVE SFBR -> SCRATCHA1 (0x6A, OR 0) */
        p = emit_inst(prog, p, 0x6A350000u, 0u);
        /* INTFLY 0x11112222 (must NOT halt SCRIPTS!) */
        p = emit_inst(prog, p, 0x98180000u, 0x11112222u);
        /* LOAD SCRATCHB (0x5C), 4 bytes from DSA+0x10 ([SYM53C875] §4.6: 0xF1 = LOAD DSA-rel) */
        p = emit_inst(prog, p, 0xF15C0004u, 0x10u);
        /* STORE SCRATCHB (0x5C), 4 bytes to DSA+0x20 ([SYM53C875] §4.6: 0xF2 = STORE DSA-rel) */
        p = emit_inst(prog, p, 0xF25C0004u, 0x20u);
        /* MEMORY MOVE 4 bytes from DSA+0x20 to 0x9200 */
        wr32_le(prog + p, 0xC0000004u);
        wr32_le(prog + p + 4u, dsa + 0x20u);
        wr32_le(prog + p + 8u, 0x9200u);
        p += 12u;
        /* INT 0xDEAD0002 */
        p = emit_inst(prog, p, 0x98080000u, 0xDEAD0002u);
        for (uint32_t i = 0; i < p; i++)
            simh_53c8xx_ram_write_byte(&hba, i, prog[i]);

        simh_53c8xx_write_le(&hba, N8XX_DSA, 4u, dsa);
        simh_53c8xx_write_le(&hba, N8XX_DSP, 4u, ram_base);
        assert(simh_53c8xx_read_byte(&hba, N8XX_ISTAT) & N8XX_ISTAT_INTF);
        assert(simh_53c8xx_read_byte(&hba, N8XX_DSTAT) & N8XX_DSTAT_SIR);
        assert(simh_53c8xx_read_le(&hba, N8XX_DSPS, 4u) == 0xDEAD0002u);
        assert(simh_53c8xx_read_byte(&hba, N8XX_SCRATCHA) == 0x5Au);
        assert(simh_53c8xx_read_byte(&hba, N8XX_SCRATCHA + 1u) == 0x5Au);
        assert(rd32_le(t.mem + dsa + 0x20u) == 0x12345678u);
        assert(rd32_le(t.mem + 0x9200u) == 0x12345678u);
        /* Clear INTF with W1C */
        simh_53c8xx_write_byte(&hba, N8XX_ISTAT, N8XX_ISTAT_INTF);
        assert(!(simh_53c8xx_read_byte(&hba, N8XX_ISTAT) & N8XX_ISTAT_INTF));
    }

    simh_53c8xx_destroy(&hba);
    simh_blkio_close(dblk);
    simh_blkio_close(tblk);
    simh_blkio_shutdown();
    close(dfd);
    close(tfd);
    unlink(disk_path);
    unlink(tape_path);
    free(t.mem);
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--mkzblk") == 0) {
        FILE *fp = fopen(argv[2], "rb");
        uint8_t *buf;
        long sz;
        uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
        uint64_t vsz;
        assert(fp != NULL);
        fseek(fp, 0, SEEK_END);
        sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        assert(sz > 0);
        buf = (uint8_t *)malloc((size_t)sz);
        assert(buf != NULL);
        assert(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
        fclose(fp);
        vsz = ((uint64_t)sz + 65535ULL) & ~65535ULL;
        if (vsz < 1024ULL * 1024ULL) vsz = 1024ULL * 1024ULL;
        assert(simh_blkio_init(2u) == 0);
        assert(simh_zblk_create_disk(argv[3], vsz) == 0);
        assert(simh_zblk_open_disk(argv[3], false, &blk_id) == 0);
        assert(simh_blkio_write_sync(blk_id, 0ULL, (uint32_t)sz, buf) == 0);
        assert(simh_blkio_flush_sync(blk_id) == 0);
        simh_blkio_close(blk_id);
        free(buf);
        return 0;
    }
    assert(argc == 2);
    run_suite(argv[1], false);
    run_suite(argv[1], true);
    printf("PASS: 53C875 SCRIPTS + FB-030 presets (async + sync parity)\n");
    return 0;
}
"""


def _run_simh(simh: str, commands: list[str], timeout: float = 25.0) -> tuple[int, str, str]:
    script = "\n".join(commands) + "\n"
    proc = subprocess.Popen(
        [simh],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    try:
        out, err = proc.communicate(script, timeout=timeout)
        return proc.returncode, out, err
    except subprocess.TimeoutExpired:
        if hasattr(os, "killpg") and hasattr(signal, "SIGKILL"):
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
        proc.kill()
        raise


def _parse_reg(out: str, reg: str) -> int:
    for line in out.splitlines():
        s = line.strip()
        while s.startswith("sim> "):
            s = s[5:].lstrip()
        if s.startswith(reg + ":"):
            return int(s.split(":", 1)[1].strip(), 16)
    raise AssertionError(f"Register {reg} not found in:\n{out}")


def _build_ofw_glm_probe(out_path: str, node_path: str, bridge_path: str) -> None:
    src = f"""
    setx    0x1FFF0002000, %o1, %l0
    set     0x500000, %sp
    set     0x510000, %l1
    set     0x520000, %l2
p_base:
    rd      %pc, %l3
    set     s_finddev - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    set     s_target - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 24]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 32], %g1
    cmp     %g1, -1
    be      %xcc, done_miss
    nop
    ! Save phandle in %g4
    mov     %g1, %g4
    ! getprop(phandle, "compatible", buf, 64) -> %g2 = len
    set     s_getprop - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %g4, [%l1 + 24]
    set     s_compat - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 32]
    stx     %l2, [%l1 + 40]
    mov     64, %o1
    stx     %o1, [%l1 + 48]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 56], %g2
    ! getprop(phandle, "device_type", buf+64, 32) -> %g3 = len
    add     %l2, 64, %o2
    stx     %o2, [%l1 + 40]
    set     s_dtype - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 32]
    mov     32, %o1
    stx     %o1, [%l1 + 48]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 56], %g3
    ! getprop(phandle, "assigned-addresses", buf+96, 80) -> %g5 = len
    add     %l2, 96, %o2
    stx     %o2, [%l1 + 40]
    set     s_aa - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 32]
    mov     80, %o1
    stx     %o1, [%l1 + 48]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 56], %g5
    ! finddevice(bridge_path) -> check interrupt-map len into %g6
    set     s_finddev - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     1, %o1
    stx     %o1, [%l1 + 8]
    stx     %o1, [%l1 + 16]
    set     s_bridge - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 24]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 32], %o2
    set     s_getprop - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 0]
    mov     4, %o1
    stx     %o1, [%l1 + 8]
    mov     1, %o1
    stx     %o1, [%l1 + 16]
    stx     %o2, [%l1 + 24]
    set     s_imap - p_base, %o1
    add     %l3, %o1, %o1
    stx     %o1, [%l1 + 32]
    add     %l2, 192, %o2
    stx     %o2, [%l1 + 40]
    mov     256, %o1
    stx     %o1, [%l1 + 48]
    jmpl    [%l0 + %g0], %o7
    mov     %l1, %o0
    ldx     [%l1 + 56], %g6
    ba,a    done
done_miss:
    mov     0, %g2
    mov     0, %g3
    mov     0, %g5
    mov     0, %g6
done:
    hcall   2
    .align 8
s_finddev: .asciz "finddevice"
s_getprop: .asciz "getprop"
s_compat:  .asciz "compatible"
s_dtype:   .asciz "device_type"
s_aa:      .asciz "assigned-addresses"
s_imap:    .asciz "interrupt-map"
s_target:  .asciz "{node_path}"
s_bridge:  .asciz "{bridge_path}"
"""
    blob = sparc_asm.assemble(src.splitlines(), base_addr=0x400000)
    with open(out_path, "wb") as f:
        f.write(blob)


def _probe_node(simh: str, prom_bin: str, work: str, extra_cmds: list[str],
                node_path: str, bridge_path: str) -> tuple[int, int, int, int, int, str]:
    probe_bin = os.path.join(work, "probe_glm.bin")
    _build_ofw_glm_probe(probe_bin, node_path, bridge_path)
    cmds = [
        "set cpu nojit",
        *extra_cmds,
        f"attach rom {prom_bin}",
        "reset all",
        "run",
        f"load {probe_bin} 400000",
        "dep pc 400000",
        "dep npc 400004",
        "cont",
        "ex g1",
        "ex g2",
        "ex g3",
        "ex g5",
        "ex g6",
        "quit",
    ]
    rc, out, err = _run_simh(simh, cmds, timeout=25.0)
    if rc != 0:
        raise AssertionError(f"SIMH failed rc={rc}:\n{out}\n{err}")
    g1 = _parse_reg(out, "G1")
    g2 = _parse_reg(out, "G2")
    g3 = _parse_reg(out, "G3")
    g5 = _parse_reg(out, "G5")
    g6 = _parse_reg(out, "G6")
    return g1, g2, g3, g5, g6, out


def _run_banner(simh: str, prom_bin: str, extra_cmds: list[str]) -> str:
    cmds = [
        "set cpu nojit",
        *extra_cmds,
        f"attach rom {prom_bin}",
        "reset all",
        "run",
        "quit",
    ]
    rc, out, err = _run_simh(simh, cmds, timeout=25.0)
    if rc != 0:
        raise AssertionError(f"Banner probe failed rc={rc}:\n{out}\n{err}")
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", default=os.path.join(REPO_ROOT, "BIN", f"ultra5{EXE}"))
    ap.add_argument("--prom-bin", default=os.path.join(FW_DIR, "build", "ultra5_prom.bin"))
    args = ap.parse_args()

    use_parent = SCRATCH_ROOT if os.path.isdir(SCRATCH_ROOT) else None
    work = tempfile.mkdtemp(prefix="glm_test_", dir=use_parent)
    try:
        # 1. Standalone C unit test (-Wall -Wextra -Werror)
        c_src = os.path.join(work, "test_53c8xx.c")
        c_bin = os.path.join(work, f"test_53c8xx{EXE}")
        with open(c_src, "w", encoding="utf-8") as f:
            f.write(C_HARNESS)
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        assert cc, "C compiler not found"
        cmd = [
            cc, "-std=c11", "-D_GNU_SOURCE", "-include", "time.h",
            "-Wall", "-Wextra", "-Werror", "-O2", "-pthread",
            f"-I{SPARC_DIR}",
            c_src,
            os.path.join(SPARC_DIR, "simh_hba_53c8xx.c"),
            os.path.join(SPARC_DIR, "simh_proto_scsi.c"),
            os.path.join(SPARC_DIR, "simh_blkio.c"),
            os.path.join(SPARC_DIR, "simh_zblk.c"),
            "-lz",
            "-o", c_bin,
        ]
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=60.0)
        if res.returncode != 0:
            sys.stderr.write(f"C compile failed:\n{res.stderr[-1200:]}\n")
            return 1
        run = subprocess.run([c_bin, work], capture_output=True, text=True, timeout=60.0)
        if run.returncode != 0:
            sys.stderr.write(f"C test failed:\n{run.stdout}\n{run.stderr}\n")
            return 1
        print(run.stdout.strip())

        # Create scratch 16 MB disk + 1 MB tape for live OFW banner test
        dsk = os.path.join(work, "glm0.dsk")
        tap = os.path.join(work, "st0.tap")
        with open(dsk, "wb") as f:
            f.truncate(16 * 1024 * 1024)
        with open(tap, "wb") as f:
            f.truncate(1024 * 1024)

        # 2. GLM disabled (default): zero scsi@ nodes, zero pci1000,000f banner
        g1, _, _, _, _, _ = _probe_node(
            args.simh, args.prom_bin, work, [],
            "/pci@1f,0/pci@1,0/scsi@1", "/pci@1f,0/pci@1,0"
        )
        assert g1 == 0xFFFFFFFFFFFFFFFF, f"Expected scsi@1 absent when disabled, got {g1:#x}"
        ban_off = _run_banner(args.simh, args.prom_bin, [])
        assert "pci1000,000f" not in ban_off, f"Unexpected GLM in disabled banner:\n{ban_off}"
        print("PASS: OFW GLM disabled (zero scsi@ nodes, clean banner)")

        # 3. GLM enabled at default 2:1 (fn 0 & fn 1 + BARs + imap + live INQUIRY banner)
        en_cmds = [
            "set glm enable",
            "set glm0 model=SUN9.0G",
            f"attach glm0 {dsk}",
            "set st0 model=DDS3",
            f"attach st0 {tap}",
        ]
        g1_a, g2_a, g3_a, g5_a, g6_a, _ = _probe_node(
            args.simh, args.prom_bin, work, en_cmds,
            "/pci@1f,0/pci@1,0/scsi@1", "/pci@1f,0/pci@1,0"
        )
        assert g1_a != 0xFFFFFFFFFFFFFFFF, "Expected scsi@1 present"
        assert g2_a >= 20, f"Expected SUNW,glm compatible len >= 20, got {g2_a}"
        assert g3_a >= 7, f"Expected scsi-2 device_type len >= 7, got {g3_a}"
        assert g5_a == 60, f"Expected 3 BAR assigned-addresses (60 B), got {g5_a}"
        assert g6_a >= 48, f"Expected >=2 interrupt-map entries (48 B), got {g6_a}"

        g1_b, _, _, g5_b, _, _ = _probe_node(
            args.simh, args.prom_bin, work, en_cmds,
            "/pci@1f,0/pci@1,0/scsi@1,1", "/pci@1f,0/pci@1,0"
        )
        assert g1_b != 0xFFFFFFFFFFFFFFFF, "Expected scsi@1,1 present"
        assert g5_b == 60, f"Expected 3 BAR assigned-addresses on fn1 (60 B), got {g5_b}"

        ban_on = _run_banner(args.simh, args.prom_bin, en_cmds)
        assert "pci1000,000f" in ban_on, f"Missing GLM banner:\n{ban_on}"
        assert "scsi@1,0" in ban_on and "scsi@1,1" in ban_on, f"Missing scsi@1,0/1,1:\n{ban_on}"
        assert "ST39102LCSUN9.0G" in ban_on, f"Missing live disk INQUIRY in banner:\n{ban_on}"
        assert "SDT-9000" in ban_on, f"Missing live tape INQUIRY in banner:\n{ban_on}"
        print("PASS: OFW GLM enabled @ 2:1 (fn0+fn1, BARs, imap, live INQUIRY banner)")

        # 4. Slot move SET GLM SLOT=2:2
        mv_cmds = ["set glm enable", "set glm slot=2:2"]
        g1_old, _, _, _, _, _ = _probe_node(
            args.simh, args.prom_bin, work, mv_cmds,
            "/pci@1f,0/pci@1,0/scsi@1", "/pci@1f,0/pci@1,0"
        )
        assert g1_old == 0xFFFFFFFFFFFFFFFF, "Old scsi@1 should be gone after SLOT=2:2"
        g1_new0, _, _, g5_n0, g6_n, _ = _probe_node(
            args.simh, args.prom_bin, work, mv_cmds,
            "/pci@1f,0/pci@1,0/scsi@2", "/pci@1f,0/pci@1,0"
        )
        g1_new1, _, _, g5_n1, _, _ = _probe_node(
            args.simh, args.prom_bin, work, mv_cmds,
            "/pci@1f,0/pci@1,0/scsi@2,1", "/pci@1f,0/pci@1,0"
        )
        assert g1_new0 != 0xFFFFFFFFFFFFFFFF and g1_new1 != 0xFFFFFFFFFFFFFFFF
        assert g5_n0 == 60 and g5_n1 == 60 and g6_n >= 48
        ban_mv = _run_banner(args.simh, args.prom_bin, mv_cmds)
        assert "scsi@2,0" in ban_mv and "scsi@2,1" in ban_mv and "scsi@1,0" not in ban_mv
        print("PASS: OFW GLM slot-move @ 2:2 (relocated nodes, zero trace of 2:1)")

        # 5. Stage 4b: 15-target Wide SCSI, ID 7 reserved, any-device-any-ID, SUN36G, ST/GLMB conflict guard
        rc_id7, out_id7, err_id7 = _run_simh(args.simh, [
            "set glm enable",
            "show glm7 model",
            "show glmb7 model",
            f"attach glm7 {dsk}",
            f"attach glmb7 {dsk}",
            "set glm7 model=SUN9.0G",
            "set glmb7 model=SUN9.0G",
            "quit",
        ], timeout=15.0)
        comb_id7 = out_id7 + err_id7
        assert comb_id7.count("initiator (ID 7)") >= 2, f"Missing ID 7 initiator show:\n{comb_id7}"
        assert "GLM7 is reserved as SCSI initiator ID 7" in comb_id7, f"GLM7 not rejected:\n{comb_id7}"
        assert "GLMB7 is reserved as SCSI initiator ID 7" in comb_id7, f"GLMB7 not rejected:\n{comb_id7}"

        dsk2 = os.path.join(work, "glm12.dsk")
        dsk3 = os.path.join(work, "glm15.dsk")
        dsk4 = os.path.join(work, "glmb2.dsk")
        tap2 = os.path.join(work, "glmb4.tap")
        for pth in (dsk2, dsk3, dsk4):
            with open(pth, "wb") as f:
                f.truncate(16 * 1024 * 1024)
        with open(tap2, "wb") as f:
            f.truncate(1024 * 1024)

        rc_cf, out_cf, err_cf = _run_simh(args.simh, [
            "set glm enable",
            f"attach st0 {tap}",
            f"attach glmb4 {tap2}",
            f"attach glmb5 {tap2}",
            f"attach st1 {tap}",
            "quit",
        ], timeout=15.0)
        comb_cf = out_cf + err_cf
        assert "GLMB4 conflict" in comb_cf, f"Expected ST0->GLMB4 conflict:\n{comb_cf}"
        assert "ST1 conflict" in comb_cf, f"Expected GLMB5->ST1 conflict:\n{comb_cf}"

        wide_cmds = [
            "set glm enable",
            "set glm3 model=DDS3",
            f"attach glm3 {tap}",
            "set glm12 model=SUN18G",
            f"attach glm12 {dsk2}",
            "set glm15 model=SUN36G",
            f"attach glm15 {dsk3}",
            "set glmb2 model=SUN9.0G",
            f"attach glmb2 {dsk4}",
        ]
        ban_wide = _run_banner(args.simh, args.prom_bin, wide_cmds)
        for needle in ("SDT-9000", "ST318203LSUN18G", "ST336704LSUN36G", "ST39102LCSUN9.0G"):
            assert needle in ban_wide, f"Missing {needle} in wide SCSI banner:\n{ban_wide}"
        print("PASS: Dual-channel 15-target Wide SCSI (ID 7 reserved, tape/SUN18G/SUN36G any-ID, ST/GLMB conflict guard)")

        # 6. Stage 4b: Bootable X6540A on ultra5 (zero IDE disks, SIMH-ZBLK via pure-ASM 53C875, JIT == NOJIT)
        import struct as _st
        aout_src = """
    setx    0x1FFF1400000, %g1, %o5
p_ref:
    rd      %pc, %o0
    set     s_ok - p_ref, %o1
    add     %o0, %o1, %o1
loop:
    ldub    [%o1], %o2
    brz     %o2, done
    add     %o1, 1, %o1
    stba    %o2, [%o5 + %g0] 0x15
    ba,a    loop
done:
    hcall   2
    .align 4
s_ok:
    .asciz "ULTRA5_GLM_BOOT_OK"
"""
        code = sparc_asm.assemble(aout_src.splitlines(), base_addr=0x4000)
        hdr = _st.pack(">IIIIIIII", 0x01030107, len(code), 0, 0, 0, 0x4000, 0, 0)
        raw_boot = os.path.join(work, "glm_boot.raw")
        zblk_boot = os.path.join(work, "glm_boot.zblk")
        with open(raw_boot, "wb") as f:
            f.write(b"\x00" * 512)
            f.write(hdr + code)
            pad = (512 - ((len(hdr) + len(code)) % 512)) % 512
            f.write(b"\x00" * pad)
            f.write(b"\x00" * (16 * 512))
        mkz = subprocess.run([c_bin, "--mkzblk", raw_boot, zblk_boot],
                             capture_output=True, text=True, timeout=30.0)
        assert mkz.returncode == 0, f"mkzblk failed: {mkz.stderr}"

        for mode_label, mode_cmd in (("JIT", "set cpu jit"), ("NOJIT", "set cpu nojit")):
            rc_b, out_b, err_b = _run_simh(args.simh, [
                mode_cmd,
                f"attach -r rom {args.prom_bin}",
                "set glm enable",
                f"attach glm0 {zblk_boot}",
                "boot glm0",
                "quit",
            ], timeout=25.0)
            comb_b = out_b + err_b
            assert rc_b == 0 and "ULTRA5_GLM_BOOT_OK" in comb_b, (
                f"ultra5 BOOT GLM0 ({mode_label}) failed rc={rc_b}:\n{comb_b[-1200:]}"
            )
        print("PASS: ultra5 bootable X6540A (zero IDE disks, SIMH-ZBLK, pure-ASM 53C875, JIT == NOJIT)")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
