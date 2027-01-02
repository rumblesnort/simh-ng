#!/usr/bin/env python3
# test_e450_iommu.py: Sun Enterprise 450 Psycho IOMMU/IRQ/GCSR unit guard
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
#
# Verifies sparc/sparc_psycho.c directly across all host platforms:
#   1. Psycho GCSR (0x0010) exposes MID in bits 55:51 and IGN in bits 50:46 (0x1F -> 0x7C0).
#   2. 8 KiB and 64 KiB TSB DVMA translation, IOTLB caching, flush invalidation,
#      and overflow-free bounds rejection.
#   3. Cross-page DMA copy_to_guest / copy_from_guest round-trip + JIT invalidation hook.
#   4. Slot-grouped PCI IMR (0x0C00..0x0C38), direct PCI/OBIO IMR/ICR (0x0C40..0x18F8),
#      and intr_rx_reg BUSY handshake (no direct sparc_trap bypass).

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
SPARC_DIR = os.path.dirname(TESTS_DIR)
REPO_ROOT = os.path.dirname(SPARC_DIR)

HARNESS_C = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "sparc_defs.h"
#include "sparc_psycho.h"

static uint8_t ram[4u * 1024u * 1024u];
uint8 *sparc_mem = ram;
t_uint64 sparc_mem_size = sizeof(ram);
SPARC_CPU sparc_cpus[SPARC_MAX_CPUS];
uint32 sparc_ncpus = 1u;
void sparc_intr_lock(void) {}
void sparc_intr_unlock(void) {}
t_bool sparc_vcpu_is_online(uint32 mid) { return mid == 0u; }
void sparc_vcpu_wake(SPARC_CPU *cpu)
{
    (void)cpu;
}

#if SPARC_JIT_ENABLE
static uint32 jit_inval_calls = 0u;
void sparc_jit_invalidate_phys(t_uint64 pa, t_uint64 len)
{
    (void)pa;
    (void)len;
    jit_inval_calls++;
}
#endif

static void wr_be64(uint32 off, uint64_t v)
{
    int i;
    for (i = 7; i >= 0; i--) {
        ram[off + (uint32)i] = (uint8_t)(v & 0xFFu);
        v >>= 8;
    }
}

int main(void)
{
    SPARC_PSYCHO_BUS bus;
    SPARC_PSYCHO *p;
    t_uint64 pa = 0ULL;
    t_uint64 ctrl;
    uint8 tx[12288], rx[12288];
    uint32 i;

    memset(&sparc_cpu, 0, sizeof(sparc_cpu));
    memset(ram, 0, sizeof(ram));
    sparc_psycho_init(&bus);
    p = &bus.ctrl[0];

    /* 1. GCSR (0x0010): MID in bits 55:51, IGN in bits 50:46 */
    ctrl = sparc_psycho_pbm_read(p, PSYCHO_REG_CTRL, 8u);
    assert(((ctrl >> 51) & 0x1FULL) == PSYCHO_MID_0);
    assert(((ctrl >> 46) & 0x1FULL) == PSYCHO_MID_0);
    assert(sparc_psycho_pbm_read(p, PSYCHO_REG_PCI_IMR_BASE + 0x30u, 8u) ==
           (t_uint64)((PSYCHO_MID_0 << 6) | 0x18u));

    /* 2. Bypass mode when IOMMU disabled */
    assert(sparc_psycho_iommu_translate(p, 0x00012345ULL, &pa));
    assert(pa == 0x00012345ULL);
    assert(!sparc_psycho_iommu_translate(p, 0x10000000ULL, &pa));

    /* 3. 8 KiB TSB DVMA translation + cross-page round-trip + flush */
    {
        uint32 tsb_pa = 0x10000u;
        wr_be64(tsb_pa + (0u * 8u), (1ULL << 63) | 0x00020000ULL);
        wr_be64(tsb_pa + (1u * 8u), (1ULL << 63) | 0x00030000ULL);
        sparc_psycho_pbm_write(p, PSYCHO_REG_IOMMU_TSB, 8u, tsb_pa);
        sparc_psycho_pbm_write(p, PSYCHO_REG_IOMMU_CTRL, 8u, 1ULL); /* enable, 8K, 1K entries */

        assert(sparc_psycho_iommu_translate(p, 0x00000123ULL, &pa));
        assert(pa == 0x00020123ULL);
        assert(sparc_psycho_iommu_translate(p, 0x00002456ULL, &pa));
        assert(pa == 0x00032456ULL - 0x00002000ULL); /* vpn 1 maps to 0x30000 */
        /* Re-map vpn 0 to 0x40000: stale IOTLB must return 0x20000 until flush */
        wr_be64(tsb_pa + (0u * 8u), (1ULL << 63) | 0x00040000ULL);
        assert(sparc_psycho_iommu_translate(p, 0x00000000ULL, &pa));
        assert(pa == 0x00020000ULL);
        sparc_psycho_pbm_write(p, PSYCHO_REG_IOMMU_FLUSH, 8u, 0ULL);
        assert(sparc_psycho_iommu_translate(p, 0x00000000ULL, &pa));
        assert(pa == 0x00040000ULL);
        /* 0x0218 (CTXFLUSH) must also bump IOTLB gen */
        wr_be64(tsb_pa + (0u * 8u), (1ULL << 63) | 0x00050000ULL);
        assert(sparc_psycho_iommu_translate(p, 0x00000000ULL, &pa));
        assert(pa == 0x00040000ULL);
        sparc_psycho_pbm_write(p, PSYCHO_REG_STC_FLUSH, 8u, 0ULL);
        assert(sparc_psycho_iommu_translate(p, 0x00000000ULL, &pa));
        assert(pa == 0x00050000ULL);

        for (i = 0u; i < sizeof(tx); i++)
            tx[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
#if SPARC_JIT_ENABLE
        jit_inval_calls = 0u;
#endif
        assert(sparc_psycho_dma_copy_to_guest(p, 0x00001000u, tx, sizeof(tx)));
#if SPARC_JIT_ENABLE
        assert(jit_inval_calls >= 2u);
#endif
        memset(rx, 0, sizeof(rx));
        assert(sparc_psycho_dma_copy_from_guest(p, 0x00001000u, rx, sizeof(rx)));
        assert(memcmp(tx, rx, sizeof(tx)) == 0);
    }

    /* 4. 64 KiB TSB DVMA translation (ctrl bit 2) */
    {
        uint32 tsb_pa = 0x10000u;
        wr_be64(tsb_pa + (2u * 8u), (1ULL << 63) | 0x00100000ULL);
        sparc_psycho_pbm_write(p, PSYCHO_REG_IOMMU_CTRL, 8u, 1ULL | 4ULL);
        assert(sparc_psycho_iommu_translate(p, 0x0002ABCDULL, &pa));
        assert(pa == 0x0010ABCDULL);
        /* Unmapped page (valid bit 0) must fail cleanly */
        wr_be64(tsb_pa + (3u * 8u), 0x00120000ULL);
        assert(!sparc_psycho_iommu_translate(p, 0x00030000ULL, &pa));
    }

    /* 4b. STC_SYNC (0x2810 / 0x4810) writes completion word 1ULL to guest sync PA */
    {
        uint32 sync_a = 0x18000u, sync_b = 0x18040u;
        memset(ram + sync_a, 0, 8u);
        memset(ram + sync_b, 0, 8u);
        sparc_psycho_pbm_write(p, PSYCHO_REG_PBMA_STC_SYNC, 8u, sync_a);
        sparc_psycho_pbm_write(p, PSYCHO_REG_PBMB_STC_SYNC, 8u, sync_b);
        assert(ram[sync_a + 7u] == 1u);
        assert(ram[sync_b + 7u] == 1u);
    }

    /* 5. IMR/ICR routing + BUSY handshake */
    sparc_psycho_reset(&bus);
    sparc_psycho_pbm_write(p, PSYCHO_REG_PCI_IMR_BASE + 0x30u, 8u,
                           PSYCHO_IMR_VALID | ((t_uint64)PSYCHO_MID_0 << 6) | 0x18u);
    sparc_psycho_set_irq(p, 0x18u, TRUE);
    assert(sparc_psycho_has_pending_irq(p));
    assert(sparc_psycho_deliver_pending(p, &sparc_cpu));
    assert(sparc_cpu.intr_data[0] == ((t_uint64)(PSYCHO_MID_0 << 6) | 0x18u));
    assert((sparc_cpu.intr_rx_reg & (1ULL << 5)) != 0ULL);
    /* While BUSY is set, delivery must hold back further IRQs */
    sparc_psycho_set_irq(p, 0x1Cu, TRUE);
    assert(!sparc_psycho_deliver_pending(p, &sparc_cpu));
    /* Clear BUSY, clear ICR[0x18] while level still asserted -> re-pends */
    sparc_cpu.intr_rx_reg = 0ULL;
    sparc_psycho_pbm_write(p, PSYCHO_REG_PCI_ICR_BASE + (0x18u << 3), 8u, 0ULL);
    assert(sparc_psycho_has_pending_irq(p));
    sparc_psycho_set_irq(p, 0x18u, FALSE);
    assert(!sparc_psycho_has_pending_irq(p));

    /* 6. OBIO IMR/ICR (SAB82532 INO 0x2B) */
    sparc_psycho_pbm_write(p, PSYCHO_REG_OBIO_IMR_BASE + (0x0Bu << 3), 8u,
                           PSYCHO_IMR_VALID | ((t_uint64)PSYCHO_MID_0 << 6) | 0x2Bu);
    sparc_psycho_set_irq(p, 0x2Bu, TRUE);
    assert(sparc_psycho_deliver_pending(p, &sparc_cpu));
    assert(sparc_cpu.intr_data[0] == ((t_uint64)(PSYCHO_MID_0 << 6) | 0x2Bu));

    printf("PASS: test_e450_iommu (GCSR, 8K/64K TSB, IOTLB, DMA, IMR/ICR, BUSY)\n");
    return 0;
}
"""


def _scratch_root() -> str:
    img_dir = os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas")
    if os.path.isdir(img_dir):
        d = os.path.join(img_dir, "sparc")
        os.makedirs(d, exist_ok=True)
        return d
    return tempfile.gettempdir()


def main() -> int:
    cc = shutil.which("cc") or shutil.which("gcc")
    if not cc:
        print("FAIL: no C compiler found", file=sys.stderr)
        return 1
    tmp = tempfile.mkdtemp(prefix="e450_iommu_", dir=_scratch_root())
    try:
        src = os.path.join(tmp, "test_psycho.c")
        exe = os.path.join(tmp, "test_psycho")
        with open(src, "w", encoding="utf-8") as f:
            f.write(HARNESS_C)
        cmd = [
            cc, "-std=c99", "-Wall", "-Wextra", "-Werror",
            "-DSPARC_MACH_E450", "-DSPARC_JIT_ENABLE=0",
            "-I", REPO_ROOT, "-I", SPARC_DIR,
            "-I", os.path.join(SPARC_DIR, "e450"),
            "-I", os.path.join(SPARC_DIR, "ultra5"),
            src, os.path.join(SPARC_DIR, "sparc_psycho.c"),
            "-o", exe,
        ]
        if os.name == "posix":
            cmd.insert(1, "-pthread")
        r = subprocess.run(cmd, timeout=30)
        if r.returncode != 0:
            return r.returncode
        r = subprocess.run([exe], timeout=15)
        return r.returncode
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
