/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_clip.h: Clean-room SIMHCLIP v1 bidirectional clipboard bridge
 * (UDP 10.0.2.2:19520 intercepted in NE2000 & RTL8139 TX paths).
 */

#ifndef X86_CLIP_H_
#define X86_CLIP_H_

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
uint32_t x86_clip_handle_packet (const uint8_t *req, uint32_t req_len,
                                 uint8_t *resp, uint32_t resp_cap);

/* Intercept Ethernet/IPv4/UDP frames to 10.0.2.2:19520 with "SCLP" magic.
 * Invokes deliver_rx with the complete Ethernet/IPv4/UDP reply frame.
 * Returns 1 if consumed, 0 otherwise. */
int x86_clip_handle_tx (const uint8_t *pkt, uint32_t pkt_len,
                        void (*deliver_rx)(void *ctx, const uint8_t *frame, uint32_t flen),
                        void *ctx);

/* Fetch current host OS clipboard as a malloc()'d UTF-8 NUL-terminated string
 * (or NULL if empty/unavailable). Caller must free(). */
char *x86_clip_get_host_utf8 (void);

/* Reset internal clipboard state (used by unit tests). */
void x86_clip_reset (void);

/* Directly seed the in-memory clipboard buffer (headless tests / fallback). */
void x86_clip_set_local (const char *utf8);

#endif /* X86_CLIP_H_ */
