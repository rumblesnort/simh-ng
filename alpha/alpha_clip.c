/* alpha_clip.c: Clean-room SIMHCLIP v1 UDP 10.0.2.2:19520 clipboard service

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   1. Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
   2. Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
   3. Neither the name of the copyright holder nor the names of its
      contributors may be used to endorse or promote products derived from
      this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.
*/

#include "alpha_clip.h"
#include "alpha_macos_menu.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL) && !defined(__APPLE__)
#include <SDL.h>
#endif

static struct {
#if !defined(_WIN32)
    pthread_mutex_t lock;
#endif
    uint8_t  buf[SIMHCLIP_MAX_BYTES + 1u];
    uint32_t len;
    uint32_t host_seq;
    uint32_t last_seen_hash;
    uint8_t  stage[SIMHCLIP_MAX_BYTES + 1u];
    uint32_t stage_len;
    uint32_t stage_tx_id;
    int      stage_active;
    uint64_t last_poll_ms;
} g_clip = {
#if !defined(_WIN32)
    PTHREAD_MUTEX_INITIALIZER,
#endif
    { 0 }, 0u, 0u, 2166136261u,
    { 0 }, 0u, 0u, 0,
    0u
};

static inline void clip_lock (void)
{
#if !defined(_WIN32)
    pthread_mutex_lock (&g_clip.lock);
#endif
}

static inline void clip_unlock (void)
{
#if !defined(_WIN32)
    pthread_mutex_unlock (&g_clip.lock);
#endif
}

static uint64_t clip_now_ms (void)
{
#if defined(_WIN32)
    return (uint64_t) GetTickCount64 ();
#else
    struct timespec ts;
    if (clock_gettime (CLOCK_MONOTONIC, &ts) == 0)
        return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
    return 0u;
#endif
}

static uint32_t clip_fnv1a (const uint8_t *data, uint32_t len)
{
    uint32_t h = 2166136261u;
    uint32_t i;
    for (i = 0; i < len; i++) {
        h ^= (uint32_t)data[i];
        h *= 16777619u;
    }
    return h;
}

static uint16_t rd_be16 (const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_be32 (const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static void wr_be16 (uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void wr_be32 (uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* Strip NUL bytes and normalize CRLF -> LF into dst (cap >= 1). */
static uint32_t clip_normalize (uint8_t *dst, uint32_t cap,
                                const uint8_t *src, uint32_t slen)
{
    uint32_t i, out = 0u;
    uint32_t limit = (cap > 0u) ? (cap - 1u) : 0u;
    for (i = 0; i < slen && out < limit; i++) {
        uint8_t c = src[i];
        if (c == 0u)
            continue;
        if (c == '\r') {
            if (i + 1u < slen && src[i + 1u] == '\n')
                i++;
            dst[out++] = (uint8_t)'\n';
        } else {
            dst[out++] = c;
        }
    }
    if (cap > 0u)
        dst[out] = 0u;
    return out;
}

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
static int clip_is_dummy_video (void)
{
    const char *drv = getenv ("SDL_VIDEODRIVER");
    return (drv && strcmp (drv, "dummy") == 0);
}
#endif

static char *clip_os_get (void)
{
#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    if (clip_is_dummy_video ())
        return NULL;
    return alpha_macos_clip_get ();
#elif defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    char *s;
    size_t n;
    char *copy;
    if (clip_is_dummy_video ())
        return NULL;
    s = SDL_GetClipboardText ();
    if (!s)
        return NULL;
    n = strlen (s);
    copy = (char *)malloc (n + 1u);
    if (copy)
        memcpy (copy, s, n + 1u);
    SDL_free (s);
    return copy;
#else
    return NULL;
#endif
}

static void clip_os_set (const char *utf8)
{
#if defined(__APPLE__) && defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    if (clip_is_dummy_video ())
        return;
    alpha_macos_clip_set (utf8 ? utf8 : "");
#elif defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
    if (clip_is_dummy_video ())
        return;
    (void)SDL_SetClipboardText (utf8 ? utf8 : "");
#else
    (void)utf8;
#endif
}

char *alpha_clip_get_host_utf8 (void)
{
    char *os = clip_os_get ();
    char *copy = NULL;
    if (os)
        return os;
    clip_lock ();
    if (g_clip.len > 0u) {
        copy = (char *)malloc (g_clip.len + 1u);
        if (copy) {
            memcpy (copy, g_clip.buf, g_clip.len);
            copy[g_clip.len] = '\0';
        }
    }
    clip_unlock ();
    return copy;
}

static void clip_refresh_from_host_locked (uint64_t now_ms)
{
    char *os;
    uint8_t norm[SIMHCLIP_MAX_BYTES + 1u];
    uint32_t nlen, h;
    if (g_clip.last_poll_ms != 0u && now_ms >= g_clip.last_poll_ms &&
        (now_ms - g_clip.last_poll_ms) < SIMHCLIP_POLL_MS)
        return;
    g_clip.last_poll_ms = now_ms;
    clip_unlock ();
    os = clip_os_get ();
    clip_lock ();
    if (!os)
        return;
    nlen = clip_normalize (norm, sizeof (norm), (const uint8_t *)os, (uint32_t)strlen (os));
    free (os);
    h = clip_fnv1a (norm, nlen);
    if (h != g_clip.last_seen_hash) {
        memcpy (g_clip.buf, norm, nlen + 1u);
        g_clip.len = nlen;
        g_clip.last_seen_hash = h;
        g_clip.host_seq++;
    }
}

void alpha_clip_reset (void)
{
    clip_lock ();
    g_clip.buf[0] = 0u;
    g_clip.len = 0u;
    g_clip.host_seq = 0u;
    g_clip.last_seen_hash = clip_fnv1a (g_clip.buf, 0u);
    g_clip.stage_len = 0u;
    g_clip.stage_tx_id = 0u;
    g_clip.stage_active = 0;
    g_clip.last_poll_ms = 0u;
    clip_unlock ();
}

void alpha_clip_set_local (const char *utf8)
{
    uint32_t slen = utf8 ? (uint32_t)strlen (utf8) : 0u;
    uint32_t h;
    clip_lock ();
    g_clip.len = clip_normalize (g_clip.buf, sizeof (g_clip.buf),
                                 (const uint8_t *)(utf8 ? utf8 : ""), slen);
    h = clip_fnv1a (g_clip.buf, g_clip.len);
    if (h != g_clip.last_seen_hash) {
        g_clip.last_seen_hash = h;
        g_clip.host_seq++;
    }
    clip_unlock ();
}

static uint32_t write_ack (uint8_t *resp, uint32_t resp_cap,
                           uint16_t flags, uint32_t seq,
                           uint16_t offset, uint16_t length,
                           const uint8_t *payload)
{
    uint32_t total = SIMHCLIP_HDR_LEN + (uint32_t)(payload ? length : 0u);
    if (!resp || resp_cap < total)
        return 0u;
    wr_be32 (resp + 0, SIMHCLIP_MAGIC);
    resp[4] = (uint8_t)SIMHCLIP_VER;
    resp[5] = (uint8_t)SIMHCLIP_OP_ACK;
    wr_be16 (resp + 6, flags);
    wr_be32 (resp + 8, seq);
    wr_be16 (resp + 12, offset);
    wr_be16 (resp + 14, length);
    if (payload && length > 0u)
        memcpy (resp + SIMHCLIP_HDR_LEN, payload, length);
    return total;
}

uint32_t alpha_clip_handle_packet (const uint8_t *req, uint32_t req_len,
                                   uint8_t *resp, uint32_t resp_cap)
{
    uint8_t ver, op;
    uint16_t flags, offset, length;
    uint32_t seq, rlen = 0u;
    uint64_t now;

    if (!req || req_len < SIMHCLIP_HDR_LEN || !resp || resp_cap < SIMHCLIP_HDR_LEN)
        return 0u;
    if (rd_be32 (req) != SIMHCLIP_MAGIC)
        return 0u;
    ver = req[4];
    op = req[5];
    if (ver != SIMHCLIP_VER)
        return 0u;
    flags = rd_be16 (req + 6);
    seq = rd_be32 (req + 8);
    offset = rd_be16 (req + 12);
    length = rd_be16 (req + 14);
    now = clip_now_ms ();

    clip_lock ();
    switch (op) {
    case SIMHCLIP_OP_POLL:
        clip_refresh_from_host_locked (now);
        rlen = write_ack (resp, resp_cap, 0u, g_clip.host_seq, 0u,
                          (uint16_t)g_clip.len, NULL);
        break;

    case SIMHCLIP_OP_GET: {
        uint32_t off = (offset <= g_clip.len) ? (uint32_t)offset : g_clip.len;
        uint32_t want = (length > SIMHCLIP_MAX_CHUNK) ? SIMHCLIP_MAX_CHUNK : (uint32_t)length;
        uint32_t avail = g_clip.len - off;
        uint32_t chunk = (want < avail) ? want : avail;
        uint16_t aflags = (off + chunk >= g_clip.len) ? SIMHCLIP_FLAG_FINAL : 0u;
        rlen = write_ack (resp, resp_cap, aflags, g_clip.host_seq,
                          (uint16_t)off, (uint16_t)chunk, g_clip.buf + off);
        break;
    }

    case SIMHCLIP_OP_SET: {
        uint32_t off = (uint32_t)offset;
        uint32_t clen = (uint32_t)length;
        if (clen > SIMHCLIP_MAX_CHUNK || (uint32_t)SIMHCLIP_HDR_LEN + clen > req_len) {
            rlen = write_ack (resp, resp_cap, 0u, g_clip.host_seq, 0u, 0u, NULL);
            break;
        }
        if (off + clen > SIMHCLIP_MAX_BYTES) {
            rlen = write_ack (resp, resp_cap, 0u, g_clip.host_seq, 0u, 0u, NULL);
            break;
        }
        if (off == 0u || !g_clip.stage_active || g_clip.stage_tx_id != seq) {
            g_clip.stage_len = 0u;
            g_clip.stage_tx_id = seq;
            g_clip.stage_active = 1;
        }
        if (clen > 0u)
            memcpy (g_clip.stage + off, req + SIMHCLIP_HDR_LEN, clen);
        if (off + clen > g_clip.stage_len)
            g_clip.stage_len = off + clen;

        if (flags & SIMHCLIP_FLAG_FINAL) {
            uint32_t nlen = clip_normalize (g_clip.buf, sizeof (g_clip.buf),
                                            g_clip.stage, g_clip.stage_len);
            uint32_t h = clip_fnv1a (g_clip.buf, nlen);
            char *push_copy = NULL;
            g_clip.len = nlen;
            g_clip.stage_active = 0;
            g_clip.stage_len = 0u;
            /* Echo suppression: remember guest hash without bumping host_seq. */
            if (h != g_clip.last_seen_hash) {
                g_clip.last_seen_hash = h;
                push_copy = (char *)malloc (nlen + 1u);
                if (push_copy)
                    memcpy (push_copy, g_clip.buf, nlen + 1u);
            }
            rlen = write_ack (resp, resp_cap, SIMHCLIP_FLAG_FINAL,
                              g_clip.host_seq, 0u, (uint16_t)nlen, NULL);
            clip_unlock ();
            if (push_copy) {
                clip_os_set (push_copy);
                free (push_copy);
            }
            return rlen;
        }
        rlen = write_ack (resp, resp_cap, 0u, g_clip.host_seq,
                          (uint16_t)off, (uint16_t)clen, NULL);
        break;
    }

    default:
        rlen = 0u;
        break;
    }
    clip_unlock ();
    return rlen;
}

static uint16_t ip_checksum (const uint8_t *hdr, uint32_t len)
{
    uint32_t sum = 0u;
    uint32_t i;
    for (i = 0; i + 1u < len; i += 2u)
        sum += (uint32_t)rd_be16 (hdr + i);
    if (len & 1u)
        sum += (uint32_t)hdr[len - 1u] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum & 0xFFFFu);
}

int alpha_clip_handle_tx (const uint8_t *pkt, uint32_t pkt_len,
                          void (*deliver_rx)(void *ctx, const uint8_t *frame, uint32_t flen),
                          void *ctx)
{
    const uint8_t *ip, *udp, *payload;
    uint32_t ihl, ip_total, udp_len, plen;
    uint32_t dst_ip, src_ip;
    uint16_t dst_port, src_port;
    uint8_t reply_payload[SIMHCLIP_HDR_LEN + SIMHCLIP_MAX_CHUNK];
    uint32_t rplen;
    uint8_t frame[14u + 20u + 8u + SIMHCLIP_HDR_LEN + SIMHCLIP_MAX_CHUNK];
    uint32_t total_len;

    if (!pkt || !deliver_rx || pkt_len < 14u + 20u + 8u + SIMHCLIP_HDR_LEN)
        return 0;
    if (rd_be16 (pkt + 12u) != 0x0800u)
        return 0;
    ip = pkt + 14u;
    if ((ip[0] >> 4) != 4u)
        return 0;
    ihl = (uint32_t)(ip[0] & 0x0Fu) * 4u;
    if (ihl < 20u || 14u + ihl + 8u + SIMHCLIP_HDR_LEN > pkt_len)
        return 0;
    if (ip[9] != 17u) /* UDP */
        return 0;
    ip_total = (uint32_t)rd_be16 (ip + 2u);
    if (ip_total < ihl + 8u + SIMHCLIP_HDR_LEN || 14u + ip_total > pkt_len)
        return 0;
    dst_ip = rd_be32 (ip + 16u);
    if (dst_ip != SIMHCLIP_HOST_IP)
        return 0;
    udp = ip + ihl;
    dst_port = rd_be16 (udp + 2u);
    if (dst_port != SIMHCLIP_PORT)
        return 0;
    udp_len = (uint32_t)rd_be16 (udp + 4u);
    if (udp_len < 8u + SIMHCLIP_HDR_LEN || ihl + udp_len > ip_total)
        return 0;
    payload = udp + 8u;
    plen = udp_len - 8u;
    if (rd_be32 (payload) != SIMHCLIP_MAGIC)
        return 0;

    rplen = alpha_clip_handle_packet (payload, plen, reply_payload, sizeof (reply_payload));
    if (rplen == 0u)
        return 0;

    src_ip = rd_be32 (ip + 12u);
    src_port = rd_be16 (udp + 0u);
    total_len = 14u + 20u + 8u + rplen;

    /* Ethernet header */
    memcpy (frame + 0u, pkt + 6u, 6u);
    memcpy (frame + 6u, pkt + 0u, 6u);
    wr_be16 (frame + 12u, 0x0800u);

    /* IPv4 header */
    memset (frame + 14u, 0, 20u);
    frame[14u] = 0x45u;
    wr_be16 (frame + 16u, (uint16_t)(20u + 8u + rplen));
    frame[22u] = 64u;
    frame[23u] = 17u;
    wr_be32 (frame + 26u, dst_ip);
    wr_be32 (frame + 30u, src_ip);
    wr_be16 (frame + 24u, ip_checksum (frame + 14u, 20u));

    /* UDP header (checksum 0 permitted for IPv4 per [RFC768]) */
    wr_be16 (frame + 34u, dst_port);
    wr_be16 (frame + 36u, src_port);
    wr_be16 (frame + 38u, (uint16_t)(8u + rplen));
    wr_be16 (frame + 40u, 0u);

    memcpy (frame + 42u, reply_payload, rplen);
    deliver_rx (ctx, frame, total_len);
    return 1;
}
