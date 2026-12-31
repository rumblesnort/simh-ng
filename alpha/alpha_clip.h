/* alpha_clip.h: Clean-room SIMHCLIP v1 bidirectional clipboard bridge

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

#ifndef ALPHA_CLIP_H
#define ALPHA_CLIP_H

#include <stddef.h>
#include <stdint.h>

#define SIMHCLIP_HOST_IP      0x0A000202u /* 10.0.2.2 */
#define SIMHCLIP_PORT         19520u
#define SIMHCLIP_MAGIC        0x53434C50u /* "SCLP" */
#define SIMHCLIP_VER          1u

#define SIMHCLIP_OP_POLL      1u
#define SIMHCLIP_OP_GET       2u
#define SIMHCLIP_OP_SET       3u
#define SIMHCLIP_OP_ACK       4u

#define SIMHCLIP_FLAG_FINAL   0x0001u

#define SIMHCLIP_HDR_LEN      16u
#define SIMHCLIP_MAX_CHUNK    1024u
/* Effective cap is 65535 so length fits cleanly in the uint16 wire field. */
#define SIMHCLIP_MAX_BYTES    65535u
#define SIMHCLIP_POLL_MS      250u

/* Process a raw SIMHCLIP v1 UDP payload. Returns reply length (>0) or 0. */
uint32_t alpha_clip_handle_packet (const uint8_t *req, uint32_t req_len,
                                   uint8_t *resp, uint32_t resp_cap);

/* Intercept Ethernet/IPv4/UDP frames to 10.0.2.2:19520 with "SCLP" magic.
   Signature matches alpha_nfsd_handle_tx() so Tulip and LANCE share their
   existing RX delivery callbacks. Returns 1 if consumed, 0 otherwise. */
int alpha_clip_handle_tx (const uint8_t *pkt, uint32_t pkt_len,
                          void (*deliver_rx)(void *ctx, const uint8_t *frame, uint32_t flen),
                          void *ctx);

/* Fetch current host OS clipboard as a malloc()'d UTF-8 NUL-terminated string
   (or NULL if empty/unavailable). Caller must free(). */
char *alpha_clip_get_host_utf8 (void);

/* Reset internal clipboard state (used by unit tests). */
void alpha_clip_reset (void);

/* Directly seed the in-memory clipboard buffer (headless tests / fallback). */
void alpha_clip_set_local (const char *utf8);

#endif /* ALPHA_CLIP_H */
