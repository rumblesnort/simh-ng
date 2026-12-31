#!/usr/bin/env python3
# test_x86_clip.py: SIMHCLIP v1 bidirectional clipboard protocol tests
#
# Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
# SPDX-License-Identifier: BSD-3-Clause

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
X86_DIR = os.path.normpath(os.path.join(TESTS_DIR, ".."))

C_HARNESS = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x86_clip.h"

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static uint32_t rd32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}
static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static void mk_hdr(uint8_t *b, uint8_t op, uint16_t flags, uint32_t seq, uint16_t off, uint16_t len) {
    wr32(b + 0, SIMHCLIP_MAGIC);
    b[4] = SIMHCLIP_VER;
    b[5] = op;
    wr16(b + 6, flags);
    wr32(b + 8, seq);
    wr16(b + 12, off);
    wr16(b + 14, len);
}

static uint16_t ip_csum(const uint8_t *h, uint32_t n) {
    uint32_t s = 0, i;
    for (i = 0; i + 1 < n; i += 2) s += rd16(h + i);
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)(~s & 0xFFFFu);
}

static int g_rx_called = 0;
static void *g_rx_ctx = NULL;
static uint8_t g_rx_buf[2048];
static uint32_t g_rx_len = 0;

static void capture_rx(void *ctx, const uint8_t *frame, uint32_t flen) {
    g_rx_called++;
    g_rx_ctx = ctx;
    assert(flen <= sizeof(g_rx_buf));
    memcpy(g_rx_buf, frame, flen);
    g_rx_len = flen;
}

int main(void) {
    uint8_t req[2048], resp[2048];
    uint32_t rlen;

    x86_clip_reset();

    /* 1. Invalid magic / short packet / bad version rejected */
    memset(req, 0, 16);
    assert(x86_clip_handle_packet(req, 8, resp, sizeof(resp)) == 0);
    assert(x86_clip_handle_packet(req, 16, resp, sizeof(resp)) == 0);
    mk_hdr(req, SIMHCLIP_OP_POLL, 0, 0, 0, 0);
    req[4] = 99;
    assert(x86_clip_handle_packet(req, 16, resp, sizeof(resp)) == 0);
    puts("  [PASS] 1. Invalid magic / short / bad version rejected");

    /* 2. Initial OP_POLL */
    mk_hdr(req, SIMHCLIP_OP_POLL, 0, 0, 0, 0);
    rlen = x86_clip_handle_packet(req, 16, resp, sizeof(resp));
    assert(rlen == 16);
    assert(rd32(resp) == SIMHCLIP_MAGIC && resp[5] == SIMHCLIP_OP_ACK);
    assert(rd32(resp + 8) == 0 && rd16(resp + 14) == 0);
    puts("  [PASS] 2. Initial OP_POLL returns seq=0 len=0");

    /* 3. Host seed + CRLF normalization + multi-chunk OP_GET */
    char big[2501];
    for (int i = 0; i < 2500; i++)
        big[i] = (char)('A' + (i % 26));
    big[2500] = '\0';
    x86_clip_set_local("hi\r\nthere");
    mk_hdr(req, SIMHCLIP_OP_POLL, 0, 0, 0, 0);
    rlen = x86_clip_handle_packet(req, 16, resp, sizeof(resp));
    assert(rlen == 16 && rd32(resp + 8) == 1 && rd16(resp + 14) == 8);
    mk_hdr(req, SIMHCLIP_OP_GET, 0, 1, 0, 1024);
    rlen = x86_clip_handle_packet(req, 16, resp, sizeof(resp));
    assert(rlen == 24 && (rd16(resp + 6) & SIMHCLIP_FLAG_FINAL));
    assert(memcmp(resp + 16, "hi\nthere", 8) == 0);

    x86_clip_set_local(big);
    uint8_t got[2600];
    uint32_t off = 0, seq_before = 0;
    mk_hdr(req, SIMHCLIP_OP_POLL, 0, 0, 0, 0);
    rlen = x86_clip_handle_packet(req, 16, resp, sizeof(resp));
    seq_before = rd32(resp + 8);
    assert(seq_before == 2 && rd16(resp + 14) == 2500);
    for (;;) {
        mk_hdr(req, SIMHCLIP_OP_GET, 0, seq_before, (uint16_t)off, 1024);
        rlen = x86_clip_handle_packet(req, 16, resp, sizeof(resp));
        assert(rlen >= 16);
        uint16_t clen = rd16(resp + 14);
        assert(clen <= 1024 && off + clen <= sizeof(got));
        memcpy(got + off, resp + 16, clen);
        off += clen;
        if (rd16(resp + 6) & SIMHCLIP_FLAG_FINAL)
            break;
    }
    assert(off == 2500 && memcmp(got, big, 2500) == 0);
    puts("  [PASS] 3. Host CRLF normalization & multi-chunk OP_GET (2500 B)");

    /* 4. Echo suppression: OP_SET with same text must not bump host_seq */
    for (uint32_t pos = 0; pos < 2500; ) {
        uint16_t chunk = (2500 - pos > 1024) ? 1024 : (uint16_t)(2500 - pos);
        uint16_t fl = (pos + chunk >= 2500) ? SIMHCLIP_FLAG_FINAL : 0;
        mk_hdr(req, SIMHCLIP_OP_SET, fl, 42, (uint16_t)pos, chunk);
        memcpy(req + 16, big + pos, chunk);
        rlen = x86_clip_handle_packet(req, 16u + chunk, resp, sizeof(resp));
        assert(rlen == 16 && rd32(resp + 8) == seq_before);
        pos += chunk;
    }
    puts("  [PASS] 4. Multi-chunk OP_SET (2500 B) echo suppression preserves host_seq");

    /* 5. Multi-chunk OP_SET with new data (3000 B) + OP_GET round-trip */
    char big2[3000];
    for (int i = 0; i < 3000; i++)
        big2[i] = (char)('0' + (i % 10));
    for (uint32_t pos = 0; pos < 3000; ) {
        uint16_t chunk = (3000 - pos > 1024) ? 1024 : (uint16_t)(3000 - pos);
        uint16_t fl = (pos + chunk >= 3000) ? SIMHCLIP_FLAG_FINAL : 0;
        mk_hdr(req, SIMHCLIP_OP_SET, fl, 77, (uint16_t)pos, chunk);
        memcpy(req + 16, big2 + pos, chunk);
        rlen = x86_clip_handle_packet(req, 16u + chunk, resp, sizeof(resp));
        assert(rlen == 16);
        if (fl)
            assert((rd16(resp + 6) & SIMHCLIP_FLAG_FINAL) && rd16(resp + 14) == 3000);
        pos += chunk;
    }
    char *host_copy = x86_clip_get_host_utf8();
    assert(host_copy && strlen(host_copy) == 3000 && memcmp(host_copy, big2, 3000) == 0);
    free(host_copy);
    puts("  [PASS] 5. Multi-chunk OP_SET (3000 B) round-trip matches host buffer");

    /* 6. Bounds guard: oversized offset+len and chunk > 1024 rejected safely */
    mk_hdr(req, SIMHCLIP_OP_SET, SIMHCLIP_FLAG_FINAL, 99, 65500, 100);
    rlen = x86_clip_handle_packet(req, 16 + 100, resp, sizeof(resp));
    assert(rlen == 16 && rd16(resp + 14) == 0);
    mk_hdr(req, SIMHCLIP_OP_SET, SIMHCLIP_FLAG_FINAL, 99, 0, 1025);
    rlen = x86_clip_handle_packet(req, 16 + 1025, resp, sizeof(resp));
    assert(rlen == 16 && rd16(resp + 14) == 0);
    puts("  [PASS] 6. 64 KB & 1024 B chunk bounds enforced");

    /* 7. Full Ethernet/IPv4/UDP TX frame interception */
    uint8_t tx[14 + 20 + 8 + 16];
    int dummy_ctx = 123;
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x52; tx[1] = 0x54; tx[2] = 0x00; tx[3] = 0x12; tx[4] = 0x34; tx[5] = 0x56;
    tx[6] = 0x52; tx[7] = 0x54; tx[8] = 0x00; tx[9] = 0xAA; tx[10] = 0xBB; tx[11] = 0xCC;
    wr16(tx + 12, 0x0800u);
    tx[14] = 0x45;
    wr16(tx + 16, 20 + 8 + 16);
    tx[22] = 64; tx[23] = 17;
    wr32(tx + 26, 0x0A00020Fu); /* 10.0.2.15 */
    wr32(tx + 30, SIMHCLIP_HOST_IP);
    wr16(tx + 24, ip_csum(tx + 14, 20));
    wr16(tx + 34, 44444u);
    wr16(tx + 36, SIMHCLIP_PORT);
    wr16(tx + 38, 8 + 16);
    mk_hdr(tx + 42, SIMHCLIP_OP_POLL, 0, 0, 0, 0);

    g_rx_called = 0;
    g_rx_ctx = NULL;
    assert(x86_clip_handle_tx(tx, sizeof(tx), capture_rx, &dummy_ctx) == 1);
    assert(g_rx_called == 1 && g_rx_ctx == &dummy_ctx && g_rx_len == sizeof(tx));
    assert(memcmp(g_rx_buf + 0, tx + 6, 6) == 0);
    assert(memcmp(g_rx_buf + 6, tx + 0, 6) == 0);
    assert(ip_csum(g_rx_buf + 14, 20) == 0);
    assert(rd32(g_rx_buf + 26) == SIMHCLIP_HOST_IP);
    assert(rd32(g_rx_buf + 30) == 0x0A00020Fu);
    assert(rd16(g_rx_buf + 34) == SIMHCLIP_PORT);
    assert(rd16(g_rx_buf + 36) == 44444u);
    assert(rd16(g_rx_buf + 42 + 14) == 3000u);

    /* Non-matching port must pass through (return 0) */
    wr16(tx + 36, 12345u);
    g_rx_called = 0;
    assert(x86_clip_handle_tx(tx, sizeof(tx), capture_rx, &dummy_ctx) == 0 && g_rx_called == 0);
    puts("  [PASS] 7. Ethernet/IPv4/UDP TX interception & non-match pass-through");

    puts("ALL 7 SIMHCLIP V1 TESTS PASSED");
    return 0;
}
"""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--simh", required=False, default=None)
    ap.parse_args()

    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("FAIL: no C compiler found", file=sys.stderr)
        return 1

    scratch_base = os.path.join(
        os.environ.get("SIMH_IMG_DIR", "/Volumes/Games/Atlas"), "x86"
    )
    use_base = (
        scratch_base
        if os.path.isdir(scratch_base) and os.access(scratch_base, os.W_OK)
        else None
    )
    with tempfile.TemporaryDirectory(prefix="x86_clip_test_", dir=use_base) as td:
        harness_c = os.path.join(td, "clip_test.c")
        exe = os.path.join(td, "clip_test" + (".exe" if os.name == "nt" else ""))
        with open(harness_c, "w", encoding="utf-8") as f:
            f.write(C_HARNESS)
        cmd = [
            cc, "-std=c99", "-D_POSIX_C_SOURCE=200809L", "-O2", "-Werror", "-Wall",
            f"-I{X86_DIR}",
            os.path.join(X86_DIR, "x86_clip.c"),
            harness_c,
        ]
        if os.name != "nt":
            cmd.append("-lpthread")
        cmd.extend(["-o", exe])
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=20)
        if res.returncode != 0:
            print(res.stdout, res.stderr, file=sys.stderr)
            return res.returncode
        run = subprocess.run([exe], capture_output=True, text=True, timeout=15)
        print(run.stdout, end="")
        if run.returncode != 0:
            print(run.stderr, file=sys.stderr)
        return run.returncode


if __name__ == "__main__":
    raise SystemExit(main())
