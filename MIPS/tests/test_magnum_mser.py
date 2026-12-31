#!/usr/bin/env python3
# test_magnum_mser.py: Headless unit test for Magnum 4-port ISA 16550A MSER + USR56K modems
#
# Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

import os
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE_EXT = ".exe" if os.name == "nt" else ""
SIMH = os.path.join(REPO_ROOT, "BIN", f"magnum{EXE_EXT}")
MSER_C = os.path.join(REPO_ROOT, "MIPS", "magnum", "magnum_mser.c")

C_HARNESS = r"""
#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal SIMH stubs so magnum_mser.c can be tested standalone in <0.1s */
typedef int t_stat;
typedef int t_bool;
typedef int32_t int32;
typedef uint32_t uint32;
typedef uint8_t uint8;
typedef uint64_t t_uint64;
typedef uint64_t t_addr;
#define SCPE_OK 0
#define SCPE_ARG 1
#define TRUE 1
#define FALSE 0
#define CONST const
#define DEV_DEBUG 0x100
#define UNIT_IDLE 0x200
#define MTAB_XTD 1
#define MTAB_VDV 2
#define MTAB_VUN 4
#define MTAB_NC  8
#define UDATA(a,b,c) (a)
#define MAGNUM_IRQ_EISA_MSER (1u << 10)

typedef struct unit { t_stat (*action)(struct unit *); } UNIT;
typedef struct mtab { int mask; int match; const char *pstring; const char *mstring; void *valid; void *disp; void *desc; const char *help; } MTAB;
typedef struct debtab { const char *name; uint32 mask; const char *desc; } DEBTAB;
typedef struct device {
    const char *name; UNIT *units; void *registers; MTAB *modifiers;
    uint32 numunits; int aradix; int awidth; int aincr; int dradix; int dwidth;
    void *examine; void *deposit; t_stat (*reset)(struct device *);
    void *boot; void *attach; void *detach; void *ctxt;
    uint32 flags; uint32 dctrl; DEBTAB *debflags;
    void *msize; void *lname; void *help; void *attach_help; void *help_ctx;
    const char *(*description)(struct device *);
} DEVICE;

static uint32 g_irq_asserted = 0;
static int g_irq_count = 0;
void magnum_irq_set(uint32 bit) { if (bit == MAGNUM_IRQ_EISA_MSER) { g_irq_asserted = 1; g_irq_count++; } }
void magnum_irq_clr(uint32 bit) { if (bit == MAGNUM_IRQ_EISA_MSER) { g_irq_asserted = 0; } }
void sim_debug(uint32 mask, DEVICE *dptr, const char *fmt, ...) { (void)mask; (void)dptr; (void)fmt; }
static void sim_cancel(UNIT *u) { (void)u; }

/* Stub out magnum_defs.h by defining its include guard before including magnum_mser.c */
#define _MAGNUM_DEFS_H_ 0
t_bool magnum_mser_handles(uint32 port);
uint32 magnum_mser_read(uint32 port);
void magnum_mser_write(uint32 port, uint32 val);
#include "MSER_C_PATH"

static void wr_str(uint32 base, const char *s) {
    while (*s) {
        magnum_mser_write(base + 0, (uint8)(*s++));
    }
}

static size_t rd_all(uint32 base, char *out, size_t cap) {
    size_t n = 0;
    while ((magnum_mser_read(base + 5) & 1u) && n + 1 < cap) {
        out[n++] = (char)magnum_mser_read(base + 0);
    }
    out[n] = '\0';
    return n;
}

int main(void) {
    char buf[1024];
    uint32 i;
    assert(mser_dev.reset(&mser_dev) == SCPE_OK);

    /* 1. Port decode & 16550A scratch / DLAB / FIFO checks */
    assert(magnum_mser_handles(0x2A0));
    assert(magnum_mser_handles(0x2BF));
    assert(!magnum_mser_handles(0x29F));
    assert(!magnum_mser_handles(0x2C0));
    for (i = 0; i < 4; i++) {
        uint32 b = 0x2A0 + i * 8;
        magnum_mser_write(b + 3, 0x80); /* DLAB=1 */
        magnum_mser_write(b + 0, 0x01); /* DLL=1 -> 115200 bps */
        magnum_mser_write(b + 1, 0x00);
        magnum_mser_write(b + 3, 0x03); /* 8N1 */
        magnum_mser_write(b + 2, 0xC7); /* Enable & clear FIFOs */
        assert((magnum_mser_read(b + 2) & 0xC0) == 0xC0);
        if (i < 3) {
            magnum_mser_write(b + 7, (uint8)(0x50 + i));
            assert(magnum_mser_read(b + 7) == (uint8)(0x50 + i));
        }
    }

    /* 2. Serial PnP 1.0a ID frame: simultaneous DTR+RTS open must NOT emit;
     * DTR held at 1 with RTS 0->1 pulse in command mode MUST emit valid frame. */
    magnum_mser_write(0x2A0 + 4, 0x00); /* DTR=0, RTS=0 */
    magnum_mser_write(0x2A0 + 4, 0x03); /* Simultaneous DTR=1, RTS=1 */
    assert(rd_all(0x2A0, buf, sizeof(buf)) == 0);
    magnum_mser_write(0x2A0 + 4, 0x01); /* DTR=1, RTS=0 */
    magnum_mser_write(0x2A0 + 4, 0x03); /* DTR=1, RTS=1 */
    rd_all(0x2A0, buf, sizeof(buf));
    assert(buf[0] == '(' && strstr(buf, "USR0100") != NULL);
    {
        size_t len = strlen(buf);
        assert(len > 5 && buf[len - 1] == ')');
        unsigned got = 0, sum = 0;
        assert(sscanf(buf + len - 3, "%02X", &got) == 1);
        for (size_t k = 0; k < len - 3; k++) sum += (uint8)buf[k];
        assert((sum & 0xFFu) == got);
    }

    /* 3. Shared GIS (0x2BF) IRQ assert/deassert across ports (gated by MCR.OUT2) */
    magnum_mser_write(0x2A0 + 4, 0x0B); /* Port 0 DTR|RTS|OUT2 */
    magnum_mser_write(0x2A8 + 4, 0x08); /* Port 1 OUT2 */
    magnum_mser_write(0x2A0 + 1, 0x01); /* Port 0 ERBFI */
    magnum_mser_write(0x2A8 + 1, 0x01); /* Port 1 ERBFI */
    assert(!g_irq_asserted && (magnum_mser_read(0x2BF) & 0x0F) == 0);
    wr_str(0x2A0, "AT\r");
    assert(g_irq_asserted && (magnum_mser_read(0x2BF) & 0x01) == 0x01);
    /* Dropping OUT2 must tri-state the shared IRQ line even with RX data pending */
    magnum_mser_write(0x2A0 + 4, 0x03);
    assert(!g_irq_asserted && (magnum_mser_read(0x2BF) & 0x0F) == 0);
    magnum_mser_write(0x2A0 + 4, 0x0B);
    assert(g_irq_asserted && (magnum_mser_read(0x2BF) & 0x01) == 0x01);
    rd_all(0x2A0, buf, sizeof(buf));
    assert(strstr(buf, "OK") != NULL);
    assert(!g_irq_asserted && (magnum_mser_read(0x2BF) & 0x0F) == 0);

    /* 4. AT&F1, ATI0..ATI7, AT+FCLASS=? */
    wr_str(0x2A0, "AT&F1E0I3I7+FCLASS=?\r");
    rd_all(0x2A0, buf, sizeof(buf));
    assert(strstr(buf, "U.S. Robotics 56K FAX EXT V5.2.1") != NULL);
    assert(strstr(buf, "DTE Speed: 115200") != NULL);
    assert(strstr(buf, "0,1,2.0") != NULL);
    assert(strstr(buf, "OK") != NULL);

    /* 5. Internal loopback: Port 0 ATDT LOOP1 -> Port 1 RING -> ATA -> data -> +++ -> ATH */
    wr_str(0x2A8, "ATE0\r");
    rd_all(0x2A8, buf, sizeof(buf));
    wr_str(0x2A0, "ATDT LOOP1\r");
    rd_all(0x2A8, buf, sizeof(buf));
    assert(strstr(buf, "RING") != NULL);
    wr_str(0x2A8, "ATA\r");
    rd_all(0x2A8, buf, sizeof(buf));
    assert(strstr(buf, "CONNECT") != NULL);
    rd_all(0x2A0, buf, sizeof(buf));
    assert(strstr(buf, "CONNECT") != NULL);
    wr_str(0x2A0, "HELLO");
    rd_all(0x2A8, buf, sizeof(buf));
    assert(strcmp(buf, "HELLO") == 0);
    wr_str(0x2A8, "WORLD");
    rd_all(0x2A0, buf, sizeof(buf));
    assert(strcmp(buf, "WORLD") == 0);
    wr_str(0x2A0, "+++");
    rd_all(0x2A0, buf, sizeof(buf));
    assert(strstr(buf, "OK") != NULL);
    wr_str(0x2A0, "ATH\r");
    rd_all(0x2A0, buf, sizeof(buf));
    assert(strstr(buf, "OK") != NULL);
    rd_all(0x2A8, buf, sizeof(buf));
    assert(strstr(buf, "NO CARRIER") != NULL);

    printf("ALL MSER UNIT TESTS PASSED\n");
    return 0;
}
"""


def test_cli():
    if not os.path.exists(SIMH):
        print(f"[SKIP] {SIMH} not built")
        return
    p = subprocess.run(
        [SIMH],
        input="SHOW MSER STATE\nSET MSER0 DIRECT\nSHOW MSER STATE\nSET MSER DISABLE\nSHOW MSER STATE\nQUIT\n",
        text=True, capture_output=True, timeout=15, check=True,
    )
    out = p.stdout
    assert "MSER ISA 4-port 16550A (0x2A0-0x2BF" in out
    assert "mode=USR56K" in out
    assert "mode=DIRECT" in out
    assert "DISABLED" in out
    print("[PASS] magnum MSER CLI enumeration")


def test_c_unit():
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "harness.c")
        exe = os.path.join(td, "harness")
        with open(src, "w", encoding="utf-8") as f:
            f.write(C_HARNESS.replace("MSER_C_PATH", MSER_C))
        subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", src, "-o", exe], check=True)
        res = subprocess.run([exe], text=True, capture_output=True)
        if res.returncode != 0:
            sys.stderr.write(res.stdout + res.stderr)
            raise RuntimeError(f"MSER C unit failed (rc={res.returncode})")
        print("[PASS]", res.stdout.strip())


if __name__ == "__main__":
    test_cli()
    test_c_unit()
