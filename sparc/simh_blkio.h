/* simh_blkio.h: Architecture-neutral threaded block/tape host I/O core (Layer 1)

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

   Thread-ownership contract:
     - Worker threads perform ONLY host backend I/O on each request's owned
       bounce buffer (req->buf). Workers NEVER touch SIMH UNIT/DEVICE state,
       guest RAM, IOMMU tables, JIT SMC bitmaps, sim_activate(), or IRQs.
     - The simulator CPU thread owns all submission, completion polling,
       guest-RAM DMA copy, atomic *_jit_invalidate_phys(), and IRQ assertion.
*/

#ifndef _SIMH_BLKIO_H_
#define _SIMH_BLKIO_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIMH_BLKIO_INVALID_ID     0xFFFFFFFFu
#define SIMH_BLKIO_MAX_TARGETS    32u
#define SIMH_BLKIO_POOL_SLOTS     32u
#define SIMH_BLKIO_BUF_SIZE       131072u /* 128 KiB per bounce buffer */
#define SIMH_BLKIO_MAX_WORKERS    4u
#define SIMH_BLKIO_DONE_RING_SIZE 64u     /* power of 2, >= POOL_SLOTS */

#ifndef SIMH_BLKIO_HAVE_PTHREAD
#if !defined(_WIN32) || defined(__MINGW32__)
#define SIMH_BLKIO_HAVE_PTHREAD   1
#else
#define SIMH_BLKIO_HAVE_PTHREAD   0
#endif
#endif

typedef enum SIMH_BLKIO_OP {
    BLKIO_OP_READ  = 0,
    BLKIO_OP_WRITE = 1,
    BLKIO_OP_FLUSH = 2
} SIMH_BLKIO_OP;

typedef struct SIMH_BLKIO_REQ {
    uint32_t       tag;       /* caller opaque ID (HBA slot/channel/SCB) */
    uint32_t       blk_id;    /* target handle index */
    SIMH_BLKIO_OP  op;
    uint64_t       offset;    /* byte offset on backend */
    uint32_t       len;       /* byte length (<= SIMH_BLKIO_BUF_SIZE) */
    uint8_t       *buf;       /* owned bounce buffer from slab pool */
    int            status;    /* 0 = OK, negative errno on error */
    void          *user_ctx;  /* HBA-private completion context */
    /* Internal pool/queue linkage (do not modify) */
    uint32_t       _slot;
    struct SIMH_BLKIO_REQ *_next;
} SIMH_BLKIO_REQ;

/* Pluggable backend operations vtable (raw FD, container/.tap, future iSCSI). */
typedef struct SIMH_BLKIO_OPS {
    int      (*read)(void *ctx, uint64_t offset, uint32_t len, uint8_t *buf);
    int      (*write)(void *ctx, uint64_t offset, uint32_t len, const uint8_t *buf);
    int      (*flush)(void *ctx);
    uint64_t (*capacity)(void *ctx);
    void     (*close)(void *ctx);
} SIMH_BLKIO_OPS;

/* Optional sequential framed-tape vtable (SIMH-ZBLK kind=2, decouples Layer 2 SCSI). */
typedef struct SIMH_BLKIO_TAPE_OPS {
    int (*write_record)(void *ctx, const uint8_t *buf, uint32_t len);
    int (*read_stream)(void *ctx, bool fixed_mode, uint32_t req_bytes,
                       uint8_t *buf, uint32_t *out_bytes,
                       bool *out_filemark, bool *out_eod, bool *out_ili);
    int (*write_filemarks)(void *ctx, uint32_t count);
    int (*write_eom)(void *ctx);
    int (*rewind)(void *ctx);
    int (*space)(void *ctx, uint8_t code, int32_t count,
                 int32_t *out_moved, bool *out_filemark, bool *out_eod);
    int (*get_stats)(void *ctx, uint64_t *out_num_records, uint64_t *out_cur_rec,
                     uint32_t *out_filemarks, uint8_t *out_density);
} SIMH_BLKIO_TAPE_OPS;

typedef void (*SIMH_BLKIO_NOTIFY_CB)(void *ctx);

/* Lifecycle & configuration */
int  simh_blkio_init(uint32_t max_workers);
void simh_blkio_set_sync_mode(bool sync);
bool simh_blkio_get_sync_mode(void);
void simh_blkio_set_notify_cb(SIMH_BLKIO_NOTIFY_CB cb, void *ctx);
void simh_blkio_quiesce(void);  /* drain all, flush open targets, join workers, free slab */
void simh_blkio_shutdown(void); /* quiesce + close all open targets */

/* Backend registration (caller retains ownership of raw fd; Layer 1 dup()s it) */
int      simh_blkio_open_raw(int fd, uint64_t size_bytes, bool read_only, uint32_t *out_id);
int      simh_blkio_open_custom(const SIMH_BLKIO_OPS *ops, void *ctx, bool read_only, uint32_t *out_id);
int      simh_blkio_set_tape_ops(uint32_t blk_id, const SIMH_BLKIO_TAPE_OPS *tape_ops);
const SIMH_BLKIO_TAPE_OPS *simh_blkio_get_tape_ops(uint32_t blk_id, void **out_ctx);
void    *simh_blkio_get_custom_ctx(uint32_t blk_id, const SIMH_BLKIO_OPS *expected_ops);
void     simh_blkio_close(uint32_t blk_id);
bool     simh_blkio_is_open(uint32_t blk_id);
bool     simh_blkio_is_ro(uint32_t blk_id);
uint64_t simh_blkio_get_capacity(uint32_t blk_id);
int      simh_blkio_set_capacity(uint32_t blk_id, uint64_t size_bytes);

/* Hot path (called strictly on simulator CPU thread) */
bool            simh_blkio_has_done(void); /* lock-free single atomic load */
uint32_t        simh_blkio_pending_count(void); /* lock-free in-flight + undrained count */
SIMH_BLKIO_REQ *simh_blkio_alloc_req(uint32_t len);
int             simh_blkio_submit(SIMH_BLKIO_REQ *req);
SIMH_BLKIO_REQ *simh_blkio_poll_done(void);
void            simh_blkio_free_req(SIMH_BLKIO_REQ *req);

/* Ordering barriers (called strictly on simulator CPU thread) */
int simh_blkio_drain_target(uint32_t blk_id);
int simh_blkio_drain_all(void);

/* Convenience synchronous helpers over Layer 1 (preserves per-target FIFO ordering) */
int simh_blkio_read_sync(uint32_t blk_id, uint64_t offset, uint32_t len, uint8_t *dst);
int simh_blkio_write_sync(uint32_t blk_id, uint64_t offset, uint32_t len, const uint8_t *src);
int simh_blkio_flush_sync(uint32_t blk_id);

#ifdef __cplusplus
}
#endif

#endif /* _SIMH_BLKIO_H_ */
