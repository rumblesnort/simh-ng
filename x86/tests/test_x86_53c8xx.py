#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Standalone C unit test + live x86 CLI test for Symbios 53C875 (FB-028)."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
X86_DIR = os.path.join(ROOT, "x86")
BIN_DIR = os.path.join(ROOT, "BIN")

C_HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#if !defined(_WIN32)
#include <unistd.h>
#else
#include <io.h>
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif
#include "simh_blkio.h"
#include "simh_zblk.h"
#include "simh_proto_scsi.h"
#include "simh_hba_53c8xx.h"

/* Minimal 1 MiB fake guest DMA RAM */
static uint8_t g_ram[1024u * 1024u];
static int g_irq_edges = 0;
static bool g_irq_state = false;

static bool cb_dma_rd(void *ctx, uint32_t addr, uint8_t *dst, uint32_t len) {
    (void)ctx;
    if ((uint64_t)addr + len > sizeof(g_ram)) return false;
    memcpy(dst, g_ram + addr, len);
    return true;
}

static bool cb_dma_wr(void *ctx, uint32_t addr, const uint8_t *src, uint32_t len) {
    (void)ctx;
    if ((uint64_t)addr + len > sizeof(g_ram)) return false;
    memcpy(g_ram + addr, src, len);
    return true;
}

static void cb_irq(void *ctx, bool level) {
    (void)ctx;
    if (level != g_irq_state) {
        g_irq_state = level;
        if (level) g_irq_edges++;
    }
}

static void wr32(uint32_t addr, uint32_t v) {
    g_ram[addr + 0] = (uint8_t)(v & 0xFFu);
    g_ram[addr + 1] = (uint8_t)((v >> 8) & 0xFFu);
    g_ram[addr + 2] = (uint8_t)((v >> 16) & 0xFFu);
    g_ram[addr + 3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void emit(uint32_t *pc, uint32_t dcmd, uint32_t addr) {
    wr32(*pc, dcmd);
    wr32(*pc + 4u, addr);
    *pc += 8u;
}

static uint32_t run_cmd(SIMH_53C8XX *hba, uint32_t tid,
                        const uint8_t *cdb, uint32_t cdb_len,
                        uint32_t data_addr, uint32_t data_len,
                        bool is_write, uint8_t *status_out) {
    const uint32_t script_pa = 0x1000u;
    const uint32_t msg_out_pa = 0x2000u;
    const uint32_t cdb_pa = 0x2100u;
    const uint32_t status_pa = 0x2200u;
    const uint32_t msg_in_pa = 0x2300u;
    uint32_t pc = script_pa;

    g_ram[msg_out_pa] = 0x80u; /* IDENTIFY LUN 0 */
    memcpy(g_ram + cdb_pa, cdb, cdb_len);
    g_ram[status_pa] = 0xFFu;
    g_ram[msg_in_pa] = 0xFFu;

    /* SELECT WITH ATN tid */
    emit(&pc, 0x41000000u | ((tid & 0xFu) << 16), 0u);
    /* MOVE 1, msg_out, WHEN MSG_OUT (phase 6) */
    emit(&pc, 0x0E000001u, msg_out_pa);
    /* MOVE cdb_len, cdb, WHEN CMD (phase 2) */
    emit(&pc, 0x0A000000u | cdb_len, cdb_pa);
    if (data_len > 0u) {
        if (is_write)
            emit(&pc, 0x08000000u | data_len, data_addr); /* DATA_OUT (phase 0) */
        else
            emit(&pc, 0x09000000u | data_len, data_addr); /* DATA_IN (phase 1) */
    }
    /* MOVE 1, status, WHEN STATUS (phase 3) */
    emit(&pc, 0x0B000001u, status_pa);
    /* MOVE 1, msg_in, WHEN MSG_IN (phase 7) */
    emit(&pc, 0x0F000001u, msg_in_pa);
    /* WAIT DISCONNECT */
    emit(&pc, 0x48000000u, 0u);
    /* INT 0x1234 */
    emit(&pc, 0x98080000u, 0x1234u);

    (void)simh_53c8xx_read_byte(hba, N8XX_DSTAT);
    (void)simh_53c8xx_read_byte(hba, N8XX_SIST0);
    (void)simh_53c8xx_read_byte(hba, N8XX_SIST1);
    simh_53c8xx_write_byte(hba, N8XX_DIEN, 0x7Fu);
    simh_53c8xx_write_byte(hba, N8XX_SIEN0, 0xFFu);
    simh_53c8xx_write_byte(hba, N8XX_SIEN1, 0xFFu);
    simh_53c8xx_write_le(hba, N8XX_DSP, 4u, script_pa);

    *status_out = g_ram[status_pa];
    return simh_53c8xx_read_byte(hba, N8XX_DSTAT);
}

int main(int argc, char **argv) {
    assert(argc == 5);
    const char *disk_path = argv[1];
    const char *tape_path = argv[2];
    const char *disk_high_path = argv[3];
    const char *tape_low_path = argv[4];
    const uint32_t data_pa = 0x10000u;
    SIMH_SCSI_DEV disk, tape, disk_high, tape_low;
    SIMH_53C8XX hba;
    SIMH_53C8XX_BUS bus;
    uint32_t disk_id = SIMH_BLKIO_INVALID_ID;
    uint32_t tape_id = SIMH_BLKIO_INVALID_ID;
    uint32_t disk_high_id = SIMH_BLKIO_INVALID_ID;
    uint32_t tape_low_id = SIMH_BLKIO_INVALID_ID;
    bool is_zblk = false;
    char serial[17];
    uint8_t cdb[10];
    uint8_t st = 0xFFu;
    uint8_t dstat;
    uint32_t i;

    assert(simh_blkio_init(4u) == 0);
    assert(simh_zblk_create_disk(disk_path, 4u * 1024u * 1024u) == 0);
    assert(simh_zblk_create_tape(tape_path, 0x1Bu) == 0);
    assert(simh_zblk_create_disk(disk_high_path, 4u * 1024u * 1024u) == 0);
    assert(simh_zblk_create_tape(tape_low_path, 0x1Bu) == 0);

    int dfd = open(disk_path, O_RDWR | O_BINARY);
    assert(dfd >= 0);
    assert(simh_zblk_open_auto_fd(dfd, 0u, false, false, &disk_id, &is_zblk) == 0);
    assert(is_zblk);

    int tfd = open(tape_path, O_RDWR | O_BINARY);
    assert(tfd >= 0);
    is_zblk = false;
    assert(simh_zblk_open_auto_fd(tfd, 0u, true, false, &tape_id, &is_zblk) == 0);
    assert(is_zblk);

    int dhfd = open(disk_high_path, O_RDWR | O_BINARY);
    assert(dhfd >= 0);
    is_zblk = false;
    assert(simh_zblk_open_auto_fd(dhfd, 0u, false, false, &disk_high_id, &is_zblk) == 0);
    assert(is_zblk);

    int tlfd = open(tape_low_path, O_RDWR | O_BINARY);
    assert(tlfd >= 0);
    is_zblk = false;
    assert(simh_zblk_open_auto_fd(tlfd, 0u, true, false, &tape_low_id, &is_zblk) == 0);
    assert(is_zblk);

    simh_proto_scsi_format_serial(serial, sizeof(serial), "PC", 5u, 0u, (uint32_t)SIMH_SCSI_PC_9G);
    assert(strncmp(serial, "SNPC-0500-", 10) == 0);
    simh_proto_scsi_init_dev(&disk, SIMH_SCSI_PC_9G, disk_id, simh_blkio_get_capacity(disk_id), false, serial);
    assert(strstr(disk.product, "DDRS-39130W") != NULL);

    simh_proto_scsi_format_serial(serial, sizeof(serial), "PC", 5u, 8u, (uint32_t)SIMH_SCSI_PC_DLT7000);
    simh_proto_scsi_init_dev(&tape, SIMH_SCSI_PC_DLT7000, tape_id, 0u, false, serial);
    assert(strstr(tape.product, "DLT7000") != NULL);

    /* High Wide target 12: disk (pc_scsi_9g) */
    simh_proto_scsi_format_serial(serial, sizeof(serial), "PC", 5u, 12u, (uint32_t)SIMH_SCSI_PC_9G);
    simh_proto_scsi_init_dev(&disk_high, SIMH_SCSI_PC_9G, disk_high_id, simh_blkio_get_capacity(disk_high_id), false, serial);
    assert(strstr(disk_high.product, "DDRS-39130W") != NULL);

    /* Low narrow target 3: tape (DLT7000) */
    simh_proto_scsi_format_serial(serial, sizeof(serial), "PC", 5u, 3u, (uint32_t)SIMH_SCSI_PC_DLT7000);
    simh_proto_scsi_init_dev(&tape_low, SIMH_SCSI_PC_DLT7000, tape_low_id, 0u, false, serial);
    assert(strstr(tape_low.product, "DLT7000") != NULL);

    memset(&bus, 0, sizeof(bus));
    bus.dma_read = cb_dma_rd;
    bus.dma_write = cb_dma_wr;
    bus.set_irq = cb_irq;
    bus.targets[0] = &disk;
    bus.targets[3] = &tape_low;
    bus.targets[8] = &tape;
    bus.targets[12] = &disk_high;
    assert(simh_53c8xx_init(&hba, &bus, 0) == 0);

    /* INQUIRY disk target 0 */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x12u; cdb[4] = 36u;
    memset(g_ram + data_pa, 0, 64u);
    dstat = run_cmd(&hba, 0u, cdb, 6u, data_pa, 36u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);
    assert(g_ram[data_pa] == 0x00u);
    assert(memcmp(g_ram + data_pa + 16, "DDRS-39130W", 11) == 0);

    /* WRITE(10) 4 KiB pattern on disk */
    for (i = 0u; i < 4096u; i++) g_ram[data_pa + i] = (uint8_t)(i ^ 0x5Au);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2Au; cdb[5] = 4u; cdb[8] = 8u;
    dstat = run_cmd(&hba, 0u, cdb, 10u, data_pa, 4096u, true, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    /* Tape WRITE(6) + WRITE FILEMARKS(6) */
    for (i = 0u; i < 512u; i++) g_ram[data_pa + i] = (uint8_t)(0xC3u ^ i);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x0Au; cdb[1] = 0x01u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 8u, cdb, 6u, data_pa, 512u, true, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x10u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 8u, cdb, 6u, 0u, 0u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    /* INQUIRY + WRITE(10) on high Wide target 12 disk */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x12u; cdb[4] = 36u;
    memset(g_ram + data_pa, 0, 64u);
    dstat = run_cmd(&hba, 12u, cdb, 6u, data_pa, 36u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);
    assert(g_ram[data_pa] == 0x00u);
    assert(memcmp(g_ram + data_pa + 16, "DDRS-39130W", 11) == 0);

    for (i = 0u; i < 4096u; i++) g_ram[data_pa + i] = (uint8_t)((i * 3u) ^ 0xA5u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2Au; cdb[5] = 12u; cdb[8] = 8u;
    dstat = run_cmd(&hba, 12u, cdb, 10u, data_pa, 4096u, true, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    /* INQUIRY + WRITE(6) + WRITE FILEMARKS(6) on low narrow target 3 tape */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x12u; cdb[4] = 36u;
    memset(g_ram + data_pa, 0, 64u);
    dstat = run_cmd(&hba, 3u, cdb, 6u, data_pa, 36u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);
    assert(g_ram[data_pa] == 0x01u);

    for (i = 0u; i < 512u; i++) g_ram[data_pa + i] = (uint8_t)(0x3Cu ^ (i * 5u));
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x0Au; cdb[1] = 0x01u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 3u, cdb, 6u, data_pa, 512u, true, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x10u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 3u, cdb, 6u, 0u, 0u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    /* Drain, close, reopen all disks & tapes to verify persistence */
    assert(simh_blkio_drain_target(disk_id) == 0);
    assert(simh_blkio_drain_target(tape_id) == 0);
    assert(simh_blkio_drain_target(disk_high_id) == 0);
    assert(simh_blkio_drain_target(tape_low_id) == 0);
    simh_blkio_close(disk_id);
    simh_blkio_close(tape_id);
    simh_blkio_close(disk_high_id);
    simh_blkio_close(tape_low_id);
    close(dfd);
    close(tfd);
    close(dhfd);
    close(tlfd);

    dfd = open(disk_path, O_RDWR | O_BINARY);
    assert(dfd >= 0);
    is_zblk = false;
    assert(simh_zblk_open_auto_fd(dfd, 0u, false, false, &disk_id, &is_zblk) == 0);
    assert(is_zblk);
    disk.blk_id = disk_id;

    tfd = open(tape_path, O_RDWR | O_BINARY);
    assert(tfd >= 0);
    is_zblk = false;
    assert(simh_zblk_open_auto_fd(tfd, 0u, true, false, &tape_id, &is_zblk) == 0);
    assert(is_zblk);
    tape.blk_id = tape_id;

    dhfd = open(disk_high_path, O_RDWR | O_BINARY);
    assert(dhfd >= 0);
    is_zblk = false;
    assert(simh_zblk_open_auto_fd(dhfd, 0u, false, false, &disk_high_id, &is_zblk) == 0);
    assert(is_zblk);
    disk_high.blk_id = disk_high_id;

    tlfd = open(tape_low_path, O_RDWR | O_BINARY);
    assert(tlfd >= 0);
    is_zblk = false;
    assert(simh_zblk_open_auto_fd(tlfd, 0u, true, false, &tape_low_id, &is_zblk) == 0);
    assert(is_zblk);
    tape_low.blk_id = tape_low_id;

    /* READ(10) verify disk after reopen */
    memset(g_ram + data_pa, 0, 4096u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u; cdb[5] = 4u; cdb[8] = 8u;
    dstat = run_cmd(&hba, 0u, cdb, 10u, data_pa, 4096u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);
    for (i = 0u; i < 4096u; i++) assert(g_ram[data_pa + i] == (uint8_t)(i ^ 0x5Au));

    /* Tape REWIND + READ(6) + FILEMARK verify after reopen */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x01u;
    dstat = run_cmd(&hba, 8u, cdb, 6u, 0u, 0u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    memset(g_ram + data_pa, 0, 512u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x08u; cdb[1] = 0x01u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 8u, cdb, 6u, data_pa, 512u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);
    for (i = 0u; i < 512u; i++) assert(g_ram[data_pa + i] == (uint8_t)(0xC3u ^ i));

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x08u; cdb[1] = 0x01u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 8u, cdb, 6u, data_pa, 0u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x02u);

    /* Verify high Wide target 12 disk after reopen */
    memset(g_ram + data_pa, 0, 4096u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28u; cdb[5] = 12u; cdb[8] = 8u;
    dstat = run_cmd(&hba, 12u, cdb, 10u, data_pa, 4096u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);
    for (i = 0u; i < 4096u; i++) assert(g_ram[data_pa + i] == (uint8_t)((i * 3u) ^ 0xA5u));

    /* Verify low narrow target 3 tape after reopen */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x01u;
    dstat = run_cmd(&hba, 3u, cdb, 6u, 0u, 0u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);

    memset(g_ram + data_pa, 0, 512u);
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x08u; cdb[1] = 0x01u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 3u, cdb, 6u, data_pa, 512u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x00u);
    for (i = 0u; i < 512u; i++) assert(g_ram[data_pa + i] == (uint8_t)(0x3Cu ^ (i * 5u)));

    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x08u; cdb[1] = 0x01u; cdb[4] = 1u;
    dstat = run_cmd(&hba, 3u, cdb, 6u, data_pa, 0u, false, &st);
    assert((dstat & N8XX_DSTAT_SIR) != 0u && st == 0x02u);

    assert(g_irq_edges > 0);
    simh_53c8xx_destroy(&hba);
    simh_blkio_close(disk_id);
    simh_blkio_close(tape_id);
    simh_blkio_close(disk_high_id);
    simh_blkio_close(tape_low_id);
    close(dfd);
    close(tfd);
    close(dhfd);
    close(tlfd);
    simh_blkio_shutdown();
    printf("X86_53C875_UNIT_PASS irq_edges=%d\n", g_irq_edges);
    return 0;
}
"""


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


class TestX8653C875(unittest.TestCase):
    def test_standalone_c_async_and_sync_parity(self):
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        if not cc:
            self.skipTest("no host C compiler available")
        scratch_base = os.environ.get("SIMH_IMG_DIR", "")
        if scratch_base and os.path.isdir(os.path.join(scratch_base, "x86")):
            td_parent = os.path.join(scratch_base, "x86")
        else:
            td_parent = None
        with tempfile.TemporaryDirectory(prefix="x86_53c875_", dir=td_parent) as td:
            cpath = os.path.join(td, "test_53c875.c")
            exe = os.path.join(td, "test_53c875.exe" if os.name == "nt" else "test_53c875")
            with open(cpath, "w", encoding="utf-8") as f:
                f.write(C_HARNESS)
            cmd = [
                cc, "-std=c11", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror", "-pthread",
                "-DHAVE_ZLIB",
                f"-I{X86_DIR}",
                os.path.join(X86_DIR, "simh_blkio.c"),
                os.path.join(X86_DIR, "simh_zblk.c"),
                os.path.join(X86_DIR, "simh_proto_scsi.c"),
                os.path.join(X86_DIR, "simh_hba_53c8xx.c"),
                cpath,
                "-lz", "-o", exe,
            ]
            res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
            self.assertEqual(res.returncode, 0, msg=f"compile failed:\n{res.stdout}")
            for sync_mode in ("0", "1"):
                env = os.environ.copy()
                env["SIMH_SYNC_IO"] = sync_mode
                disk = os.path.join(td, f"disk_{sync_mode}.zblk")
                tape = os.path.join(td, f"tape_{sync_mode}.zblk")
                disk_high = os.path.join(td, f"disk_high_{sync_mode}.zblk")
                tape_low = os.path.join(td, f"tape_low_{sync_mode}.zblk")
                run = subprocess.run(
                    [exe, disk, tape, disk_high, tape_low],
                    env=env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    timeout=30,
                )
                self.assertEqual(run.returncode, 0, msg=f"sync={sync_mode} failed:\n{run.stdout}")
                self.assertIn("X86_53C875_UNIT_PASS", run.stdout)

    def test_x86_cli_sym_presets_and_slot(self):
        out_dis = run_x86(["SHOW SYM SLOT"])
        self.assertIn("disabled slot=0:5", out_dis)

        scratch_base = os.environ.get("SIMH_IMG_DIR", "")
        if scratch_base and os.path.isdir(os.path.join(scratch_base, "x86")):
            td_parent = os.path.join(scratch_base, "x86")
        else:
            td_parent = None
        with tempfile.TemporaryDirectory(prefix="x86_sym_cli_", dir=td_parent) as td:
            tape3 = os.path.join(td, "sym3_tape.dsk")
            disk12 = os.path.join(td, "sym12_disk.dsk")
            disk8 = os.path.join(td, "sym8_disk.dsk")
            tape8 = os.path.join(td, "symt0_tape.dsk")
            for p in (tape3, tape8):
                open(p, "wb").close()
            for p in (disk12, disk8):
                with open(p, "wb") as f:
                    f.write(b"\x00" * 65536)

            out_en = run_x86([
                "SET SYM ENABLE",
                "SET SYM0 MODEL=pc_scsi_9g",
                "SET SYM1 MODEL=pc_scsi_4g",
                "SET SYM2 MODEL=pc_scsi_18g",
                "SET SYM3 MODEL=DLT7000",
                "SET SYM6 MODEL=XM6201",
                "SET SYM12 MODEL=pc_scsi_9g",
                "SET SYMT0 MODEL=DLT7000",
                "SET SYMT1 MODEL=DDS4",
                f"ATTACH SYM3 {tape3}",
                f"ATTACH SYM12 {disk12}",
                "SHOW SYM SLOT",
                "SHOW SYM0 MODEL",
                "SHOW SYM1 MODEL",
                "SHOW SYM2 MODEL",
                "SHOW SYM3 MODEL",
                "SHOW SYM6 MODEL",
                "SHOW SYM7 MODEL",
                "SHOW SYM12 MODEL",
                "SHOW SYMT0 MODEL",
                "SHOW SYMT1 MODEL",
                "SHOW SYM3",
                "SHOW SYM12",
                "SET SYM SLOT=0:8",
                "SHOW SYM SLOT",
            ])
            self.assertIn("enabled slot=0:5", out_en)
            self.assertIn("model=pc_scsi_9g", out_en)
            self.assertIn("model=pc_scsi_4g", out_en)
            self.assertIn("model=pc_scsi_18g", out_en)
            self.assertIn("model=XM6201", out_en)
            self.assertIn("model=DLT7000", out_en)
            self.assertIn("model=DDS4", out_en)
            self.assertIn("initiator (ID 7 - reserved)", out_en)
            self.assertIn("SYM3", out_en)
            self.assertIn("SYM12", out_en)
            self.assertIn("enabled slot=0:8", out_en)

            out_id7_att = run_x86([
                "SET SYM ENABLE",
                f"ATTACH SYM7 {disk8}",
            ])
            self.assertIn("SYM7 is reserved for the SCSI initiator ID 7", out_id7_att)

            out_id7_mod = run_x86([
                "SET SYM ENABLE",
                "SET SYM7 MODEL=pc_scsi_9g",
            ])
            self.assertIn("SYM7 is reserved for the SCSI initiator ID 7", out_id7_mod)

            out_conflict1 = run_x86([
                "SET SYM ENABLE",
                f"ATTACH SYM8 {disk8}",
                f"ATTACH SYMT0 {tape8}",
            ])
            self.assertIn("SYMT0 conflicts with attached SYM8", out_conflict1)

            out_conflict2 = run_x86([
                "SET SYM ENABLE",
                f"ATTACH SYMT0 {tape8}",
                f"ATTACH SYM8 {disk8}",
            ])
            self.assertIn("SYM8 conflicts with attached SYMT0", out_conflict2)


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
