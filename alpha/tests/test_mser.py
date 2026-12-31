#!/usr/bin/env python3
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause
"""Headless verification suite for OX16PCI954 4-port 16550A + USR56K modem (FB-003)."""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
MSER_C = REPO_ROOT / "alpha" / "alpha_mser.c"
MSER_H = REPO_ROOT / "alpha" / "alpha_mser.h"

HARNESS_C = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "alpha_mser.h"

/* Minimal SIMH stubs so alpha_mser.c runs standalone in <1s */
static t_bool g_irq_state = FALSE;
static int g_irq_edges = 0;

static void test_irq_cb (t_bool asserted)
{
    g_irq_state = asserted;
    g_irq_edges++;
}

static void drain_rx (uint32 port, char *out, size_t max_len)
{
    size_t n = 0;
    while (n + 1 < max_len && (alpha_mser_port_rd (port, 5) & 0x01u))
        out[n++] = (char) alpha_mser_port_rd (port, 0);
    out[n] = '\0';
}

static void send_str (uint32 port, const char *s)
{
    while (*s)
        alpha_mser_port_wr (port, 0, (uint8) *s++);
}

int main (void)
{
    t_bool hit = FALSE;
    char buf[512];
    uint32 v;

    /* 1. Reset + PCI config verification (1415:9501, class 07:00:02, BAR0/BAR1) */
    alpha_mser_set_irq_cb (test_irq_cb);
    mser_dev.reset (&mser_dev);

    v = alpha_mser_cfg_rd (0x00, L_LONG);
    assert (v == 0x95011415u);
    v = alpha_mser_cfg_rd (0x08, L_LONG);
    assert ((v >> 8) == 0x070002u);
    assert (alpha_mser_cfg_rd (0x3D, L_BYTE) == 0x01u);

    /* BAR sizing */
    alpha_mser_cfg_wr (0x10, 0xFFFFFFFFu, L_LONG);
    assert (alpha_mser_cfg_rd (0x10, L_LONG) == 0xFFFFFFE1u);
    alpha_mser_cfg_wr (0x10, 0x8800u, L_LONG);
    alpha_mser_cfg_wr (0x14, 0xFFFFFFFFu, L_LONG);
    assert (alpha_mser_cfg_rd (0x14, L_LONG) == 0xFFFFFFE1u);
    alpha_mser_cfg_wr (0x14, 0x8820u, L_LONG);

    /* 2. Enable FIFO + RDA IRQ on ports 0 and 1, test MCR.OUT2 gating + shared INTA#/GIS */
    alpha_mser_port_wr (0, 2, 0x07u);
    alpha_mser_port_wr (1, 2, 0x07u);
    alpha_mser_port_wr (0, 1, 0x01u);
    alpha_mser_port_wr (1, 1, 0x01u);
    assert (g_irq_state == FALSE);
    assert (alpha_mser_gis () == 0x00u);

    /* With MCR.OUT2=0 (port closed), pending RDA must NOT assert GIS or INTA# */
    send_str (0, "AT\r");
    assert (alpha_mser_gis () == 0x00u);
    assert (g_irq_state == FALSE);
    /* Setting MCR.OUT2=1 gates the pending interrupt through immediately */
    alpha_mser_port_wr (0, 4, 0x08u);
    assert ((alpha_mser_gis () & 0x01u) != 0u);
    assert (g_irq_state == TRUE);
    /* Clearing MCR.OUT2=0 tri-states INTA# without clearing IER */
    alpha_mser_port_wr (0, 4, 0x00u);
    assert (alpha_mser_gis () == 0x00u);
    assert (g_irq_state == FALSE);
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "OK") != NULL);
    /* Keep MCR.OUT2=1 enabled on ports 0 and 1 for subsequent shared-IRQ checks */
    alpha_mser_port_wr (0, 4, 0x08u);
    alpha_mser_port_wr (1, 4, 0x08u);
    assert (g_irq_state == FALSE);
    assert (alpha_mser_gis () == 0x00u);

    /* 3. AT / ATI0..ATI7 / AT+FCLASS=? / AT&F1 */
    send_str (0, "AT\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "OK") != NULL);

    send_str (0, "AT&F1E0Q0V1&C1&D2S0=0\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "OK") != NULL);

    send_str (0, "ATI3\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "U.S. Robotics 56K FAX EXT V5.2.1") != NULL);

    send_str (0, "ATI0\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "5601") != NULL);

    send_str (0, "ATI7\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "115200") != NULL);

    send_str (0, "AT+FCLASS=?\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "0,1,2.0") != NULL);

    /* 4. PnP 1.0a ID frame: simultaneous DTR+RTS (0->0x03) stays silent; DTR=1 then RTS 0->1 emits PnP */
    alpha_mser_port_wr (2, 4, 0x03u);
    drain_rx (2, buf, sizeof (buf));
    assert (buf[0] == '\0');
    alpha_mser_port_wr (2, 4, 0x01u);
    alpha_mser_port_wr (2, 4, 0x03u);
    drain_rx (2, buf, sizeof (buf));
    assert (strstr (buf, "($USR3070") != NULL);
    assert (strstr (buf, "U.S. Robotics 56K FAX EXT") != NULL);

    /* 5. Internal loopback dial: Port 0 -> ATDT LOOP1 -> Port 1 RING -> ATA -> data -> +++ -> ATH */
    send_str (0, "ATDT LOOP1\r");
    drain_rx (1, buf, sizeof (buf));
    assert (strstr (buf, "RING") != NULL);

    send_str (1, "ATA\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "CONNECT 57600") != NULL);
    drain_rx (1, buf, sizeof (buf));
    assert (strstr (buf, "CONNECT 57600") != NULL);

    /* Shared GIS IRQ test: send on port 0 while both port 0 & 1 have IER_ERBFI=1 */
    send_str (0, "HELLO");
    assert (g_irq_state == TRUE);
    assert ((alpha_mser_io_rd (0x8820u, L_BYTE, &hit) & 0x02u) != 0u && hit);
    drain_rx (1, buf, sizeof (buf));
    assert (strcmp (buf, "HELLO") == 0);
    assert (g_irq_state == FALSE);

    send_str (1, "WORLD");
    drain_rx (0, buf, sizeof (buf));
    assert (strcmp (buf, "WORLD") == 0);

    /* Escape + hangup */
    send_str (0, "+++");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "OK") != NULL);

    send_str (0, "ATH\r");
    drain_rx (0, buf, sizeof (buf));
    assert (strstr (buf, "OK") != NULL);
    drain_rx (1, buf, sizeof (buf));
    assert (strstr (buf, "NO CARRIER") != NULL);

    /* Verify BAR0 byte I/O path */
    hit = FALSE;
    assert (alpha_mser_io_rd (0x8800u + 7u, L_BYTE, &hit) == 0u && hit);
    hit = FALSE;
    alpha_mser_io_wr (0x8800u + 7u, 0x5Au, L_BYTE, &hit);
    assert (hit);
    hit = FALSE;
    assert (alpha_mser_io_rd (0x8800u + 7u, L_BYTE, &hit) == 0x5Au && hit);

    printf ("MSER_UNIT_PASS irq_edges=%d\n", g_irq_edges);
    return 0;
}
'''


def test_simh_cli() -> None:
    for sim in ("clipper", "alcor", "miata"):
        b = REPO_ROOT / "BIN" / sim
        if not b.exists():
            continue
        p = subprocess.run(
            [str(b)],
            input="SHOW MSER STATE\nSET MSER DISABLE\nSET MSER ENABLE\nSET MSER0 DIRECT\nSET MSER0 MODEM\nSHOW MSER STATE\nQUIT\n",
            capture_output=True,
            text=True,
            timeout=15,
        )
        out = p.stdout + p.stderr
        assert p.returncode == 0, f"{sim} failed rc={p.returncode}\n{out}"
        assert "OX16PCI954 (1415:9501)" in out, f"{sim} missing OX16PCI954:\n{out}"
        assert "%SIM-ERROR" not in out, f"{sim} CLI error:\n{out}"
        print(f"PASS [{sim} CLI SHOW/SET MSER]")


def test_mser_unit() -> None:
    with tempfile.TemporaryDirectory(prefix="alpha_mser_test_") as td:
        tdir = Path(td)
        cpath = tdir / "test_mser.c"
        cpath.write_text(HARNESS_C, encoding="utf-8")
        exe = tdir / "test_mser"
        # Use repo headers directly + link only our minimal stubs via a single TU
        stub_c = tdir / "stubs.c"
        stub_c.write_text(
            '#include "sim_defs.h"\n'
            '#include "sim_tmxr.h"\n'
            't_stat sim_activate_after(UNIT *u, uint32 us){(void)u;(void)us;return SCPE_OK;}\n'
            't_stat sim_cancel(UNIT *u){(void)u;return SCPE_OK;}\n'
            'uint32 sim_os_msec(void){return 0;}\n'
            't_stat tmxr_attach_ex(TMXR *mp, UNIT *up, CONST char *cp, t_bool f){(void)mp;(void)up;(void)cp;(void)f;return SCPE_OK;}\n'
            't_stat tmxr_detach(TMXR *mp, UNIT *up){(void)mp;(void)up;return SCPE_OK;}\n'
            'int32 tmxr_poll_conn(TMXR *mp){(void)mp;return -1;}\n'
            'void tmxr_poll_rx(TMXR *mp){(void)mp;}\n'
            'int32 tmxr_getc_ln(TMLN *lp){(void)lp;return 0;}\n'
            't_stat tmxr_putc_ln(TMLN *lp, int32 c){(void)lp;(void)c;return SCPE_OK;}\n'
            'void _sim_debug(uint32 dbits, DEVICE *dptr, const char *fmt, ...){(void)dbits;(void)dptr;(void)fmt;}\n'
            'void _sim_debug_device(uint32 dbits, DEVICE *dptr, const char *fmt, ...){(void)dbits;(void)dptr;(void)fmt;}\n'
            'int Fprintf(FILE *f, const char *fmt, ...){(void)f;(void)fmt;return 0;}\n'
            'int sim_isdigit(int c){return (c >= \'0\' && c <= \'9\');}\n'
            'int sim_toupper(int c){return (c >= \'a\' && c <= \'z\') ? (c - 32) : c;}\n'
            'FILE *sim_deb = NULL;\n',
            encoding="utf-8",
        )
        cc = os.environ.get("CC", "cc")
        p = subprocess.run(
            [
                cc, "-std=c99", "-Werror", "-O2",
                "-D_GNU_SOURCE",
                "-include", "time.h",
                f"-I{REPO_ROOT}",
                f"-I{REPO_ROOT / 'alpha'}",
                f"-I{REPO_ROOT / 'alpha' / 'clipper'}",
                "-DUSE_ADDR64", "-DUSE_INT64", "-DALPHA_EV6", "-DALPHA_CLIPPER",
                str(MSER_C), str(cpath), str(stub_c),
                "-o", str(exe),
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )
        if p.returncode != 0:
            print("FAIL: standalone C stub compile failed:", p.stderr.strip()[-800:])
            raise SystemExit(1)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15)
        assert r.returncode == 0, f"unit test failed:\n{r.stdout}\n{r.stderr}"
        print(r.stdout.strip())


def main() -> int:
    test_simh_cli()
    test_mser_unit()
    print("ALL MSER TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
