/* simh_blkio.c: Architecture-neutral threaded block/tape host I/O core (Layer 1)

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

   Lock hierarchy (strictly non-nested on worker hot path):
     - pool_lock protects slab allocation, target FIFO queues, ready queue,
       and target pending_cnt.
     - done_lock protects the completion ring (done_ring/done_head/done_tail).
     - g_done_count is updated under done_lock and polled lock-free on the
       simulator CPU thread before touching any mutex.
     - Backend ops (pread/pwrite/fsync) ALWAYS execute with zero locks held.
*/

#include "simh_blkio.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__)
#include <stdatomic.h>
#define BLKIO_ATOMIC_U32 _Atomic uint32_t
#define BLKIO_LOAD_ACQ(p)   atomic_load_explicit((p), memory_order_acquire)
#define BLKIO_STORE_REL(p, v) atomic_store_explicit((p), (v), memory_order_release)
#define BLKIO_ADD_REL(p, v) atomic_fetch_add_explicit((p), (v), memory_order_release)
#define BLKIO_SUB_REL(p, v) atomic_fetch_sub_explicit((p), (v), memory_order_release)
#elif defined(__GNUC__) || defined(__clang__)
#define BLKIO_ATOMIC_U32 volatile uint32_t
#define BLKIO_LOAD_ACQ(p)   __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define BLKIO_STORE_REL(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define BLKIO_ADD_REL(p, v) __atomic_fetch_add((p), (v), __ATOMIC_RELEASE)
#define BLKIO_SUB_REL(p, v) __atomic_fetch_sub((p), (v), __ATOMIC_RELEASE)
#else
#define BLKIO_ATOMIC_U32 volatile uint32_t
#define BLKIO_LOAD_ACQ(p)   (*(p))
#define BLKIO_STORE_REL(p, v) (*(p) = (v))
#define BLKIO_ADD_REL(p, v) (*(p) += (v))
#define BLKIO_SUB_REL(p, v) (*(p) -= (v))
#endif

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#else
#include <io.h>
#include <windows.h>
#endif

#if SIMH_BLKIO_HAVE_PTHREAD
#include <pthread.h>
#endif

typedef struct BLKIO_RAW_CTX {
#if !defined(_WIN32)
    int      fd;
#else
    HANDLE   handle;
#endif
    uint64_t size_bytes;
    bool     read_only;
} BLKIO_RAW_CTX;

typedef struct BLKIO_TARGET {
    bool                       in_use;
    bool                       read_only;
    bool                       in_flight;
    bool                       in_ready_q;
    uint32_t                   pending_cnt;
    uint64_t                   size_bytes;
    SIMH_BLKIO_OPS             ops;
    const SIMH_BLKIO_TAPE_OPS *tape_ops;
    void                      *ctx;
    SIMH_BLKIO_REQ            *q_head;
    SIMH_BLKIO_REQ            *q_tail;
} BLKIO_TARGET;

typedef struct BLKIO_SLOT {
    SIMH_BLKIO_REQ req;
    uint8_t       *buf;
    bool           in_use;
} BLKIO_SLOT;

static BLKIO_TARGET         g_targets[SIMH_BLKIO_MAX_TARGETS];
static BLKIO_SLOT           g_slots[SIMH_BLKIO_POOL_SLOTS];
static uint8_t             *g_slab = NULL;

static uint32_t             g_ready_q[SIMH_BLKIO_MAX_TARGETS];
static uint32_t             g_ready_head = 0u;
static uint32_t             g_ready_tail = 0u;

static SIMH_BLKIO_REQ      *g_done_ring[SIMH_BLKIO_DONE_RING_SIZE];
static uint32_t             g_done_head = 0u;
static uint32_t             g_done_tail = 0u;
static BLKIO_ATOMIC_U32     g_done_count = 0u;
static BLKIO_ATOMIC_U32     g_pending_count = 0u; /* incremented on submit, decremented on poll_done */

static bool                 g_inited = false;
static bool                 g_sync_mode = false;
static bool                 g_atexit_registered = false;
static uint32_t             g_worker_cnt = 0u;
static bool                 g_stop = false;
static uint32_t             g_total_pending = 0u;

static SIMH_BLKIO_NOTIFY_CB g_notify_cb = NULL;
static void                *g_notify_ctx = NULL;

#if SIMH_BLKIO_HAVE_PTHREAD
static pthread_mutex_t      g_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t      g_done_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t       g_work_cond = PTHREAD_COND_INITIALIZER;
static pthread_cond_t       g_drain_cond = PTHREAD_COND_INITIALIZER;
static pthread_t            g_workers[SIMH_BLKIO_MAX_WORKERS];
#define POOL_LOCK()         pthread_mutex_lock(&g_pool_lock)
#define POOL_UNLOCK()       pthread_mutex_unlock(&g_pool_lock)
#define DONE_LOCK()         pthread_mutex_lock(&g_done_lock)
#define DONE_UNLOCK()       pthread_mutex_unlock(&g_done_lock)
#else
#define POOL_LOCK()         do { } while (0)
#define POOL_UNLOCK()       do { } while (0)
#define DONE_LOCK()         do { } while (0)
#define DONE_UNLOCK()       do { } while (0)
#endif

/* ==================== Raw OS Backend ==================== */

#if !defined(_WIN32)
static int raw_read(void *ctx, uint64_t offset, uint32_t len, uint8_t *buf)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    uint32_t done = 0u;
    if (!rc || rc->fd < 0)
        return -EBADF;
    if (rc->size_bytes > 0u && (offset > rc->size_bytes || (uint64_t)len > rc->size_bytes - offset))
        return -EIO;
    while (done < len) {
        ssize_t n = pread(rc->fd, buf + done, (size_t)(len - done), (off_t)(offset + done));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (uint32_t)n;
    }
    return 0;
}

static int raw_write(void *ctx, uint64_t offset, uint32_t len, const uint8_t *buf)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    uint32_t done = 0u;
    if (!rc || rc->fd < 0)
        return -EBADF;
    if (rc->read_only)
        return -EROFS;
    if (rc->size_bytes > 0u && (offset > rc->size_bytes || (uint64_t)len > rc->size_bytes - offset))
        return -ENOSPC;
    while (done < len) {
        ssize_t n = pwrite(rc->fd, buf + done, (size_t)(len - done), (off_t)(offset + done));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (uint32_t)n;
    }
    return 0;
}

static int raw_flush(void *ctx)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    if (!rc || rc->fd < 0)
        return -EBADF;
    if (rc->read_only)
        return 0;
#ifdef __linux__
    if (fdatasync(rc->fd) != 0)
        return -errno;
#else
    if (fsync(rc->fd) != 0)
        return -errno;
#endif
    return 0;
}

static uint64_t raw_capacity(void *ctx)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    if (!rc)
        return 0u;
    return rc->size_bytes;
}

static void raw_close(void *ctx)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    if (!rc)
        return;
    if (rc->fd >= 0) {
        if (!rc->read_only)
            (void)fsync(rc->fd);
        (void)close(rc->fd);
        rc->fd = -1;
    }
    free(rc);
}
#else
/* Windows OVERLAPPED backend (FB-016) */
static int raw_read(void *ctx, uint64_t offset, uint32_t len, uint8_t *buf)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    uint32_t done = 0u;
    if (!rc || rc->handle == INVALID_HANDLE_VALUE)
        return -EBADF;
    if (rc->size_bytes > 0u && (offset > rc->size_bytes || (uint64_t)len > rc->size_bytes - offset))
        return -EIO;
    while (done < len) {
        OVERLAPPED ov;
        DWORD got = 0;
        uint64_t cur = offset + done;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)(cur & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)(cur >> 32);
        if (!ReadFile(rc->handle, buf + done, (DWORD)(len - done), &got, &ov) || got == 0u)
            return -EIO;
        done += (uint32_t)got;
    }
    return 0;
}

static int raw_write(void *ctx, uint64_t offset, uint32_t len, const uint8_t *buf)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    uint32_t done = 0u;
    if (!rc || rc->handle == INVALID_HANDLE_VALUE)
        return -EBADF;
    if (rc->read_only)
        return -EROFS;
    if (rc->size_bytes > 0u && (offset > rc->size_bytes || (uint64_t)len > rc->size_bytes - offset))
        return -ENOSPC;
    while (done < len) {
        OVERLAPPED ov;
        DWORD put = 0;
        uint64_t cur = offset + done;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)(cur & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)(cur >> 32);
        if (!WriteFile(rc->handle, buf + done, (DWORD)(len - done), &put, &ov) || put == 0u)
            return -EIO;
        done += (uint32_t)put;
    }
    return 0;
}

static int raw_flush(void *ctx)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    if (!rc || rc->handle == INVALID_HANDLE_VALUE)
        return -EBADF;
    if (rc->read_only)
        return 0;
    return FlushFileBuffers(rc->handle) ? 0 : -EIO;
}

static uint64_t raw_capacity(void *ctx)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    return rc ? rc->size_bytes : 0u;
}

static void raw_close(void *ctx)
{
    BLKIO_RAW_CTX *rc = (BLKIO_RAW_CTX *)ctx;
    if (!rc)
        return;
    if (rc->handle != INVALID_HANDLE_VALUE) {
        if (!rc->read_only)
            (void)FlushFileBuffers(rc->handle);
        CloseHandle(rc->handle);
        rc->handle = INVALID_HANDLE_VALUE;
    }
    free(rc);
}
#endif

static const SIMH_BLKIO_OPS g_raw_ops = {
    raw_read, raw_write, raw_flush, raw_capacity, raw_close
};

/* ==================== Slab & Completion Ring Helpers ==================== */

static int ensure_slab_locked(void)
{
    uint32_t i;
    if (g_slab)
        return 0;
    g_slab = (uint8_t *)calloc(SIMH_BLKIO_POOL_SLOTS, SIMH_BLKIO_BUF_SIZE);
    if (!g_slab)
        return -ENOMEM;
    for (i = 0u; i < SIMH_BLKIO_POOL_SLOTS; i++) {
        g_slots[i].buf = g_slab + (size_t)i * SIMH_BLKIO_BUF_SIZE;
        g_slots[i].in_use = false;
        memset(&g_slots[i].req, 0, sizeof(g_slots[i].req));
        g_slots[i].req._slot = i;
        g_slots[i].req.buf = g_slots[i].buf;
    }
    return 0;
}

static int done_push(SIMH_BLKIO_REQ *req)
{
    SIMH_BLKIO_NOTIFY_CB cb = NULL;
    void *cb_ctx = NULL;
    uint32_t next_cnt;

    DONE_LOCK();
    if ((uint32_t)(g_done_head - g_done_tail) >= SIMH_BLKIO_DONE_RING_SIZE) {
        DONE_UNLOCK();
        return -ENOSPC;
    }
    g_done_ring[g_done_head & (SIMH_BLKIO_DONE_RING_SIZE - 1u)] = req;
    g_done_head++;
    next_cnt = (uint32_t)(g_done_head - g_done_tail);
    BLKIO_STORE_REL(&g_done_count, next_cnt);
    cb = g_notify_cb;
    cb_ctx = g_notify_ctx;
    DONE_UNLOCK();

    if (cb)
        cb(cb_ctx);
    return 0;
}

static int exec_req_unlocked(const SIMH_BLKIO_OPS *ops, void *ctx, bool read_only, SIMH_BLKIO_REQ *req)
{
    if (!ops)
        return -EINVAL;
    switch (req->op) {
    case BLKIO_OP_READ:
        if (!ops->read)
            return -ENOTSUP;
        return ops->read(ctx, req->offset, req->len, req->buf);
    case BLKIO_OP_WRITE:
        if (read_only)
            return -EROFS;
        if (!ops->write)
            return -ENOTSUP;
        return ops->write(ctx, req->offset, req->len, req->buf);
    case BLKIO_OP_FLUSH:
        if (!ops->flush)
            return 0;
        return ops->flush(ctx);
    default:
        return -EINVAL;
    }
}

#if SIMH_BLKIO_HAVE_PTHREAD
static void ready_push_locked(uint32_t tid)
{
    if (tid >= SIMH_BLKIO_MAX_TARGETS || g_targets[tid].in_ready_q)
        return;
    if ((uint32_t)(g_ready_head - g_ready_tail) >= SIMH_BLKIO_MAX_TARGETS)
        return;
    g_ready_q[g_ready_head % SIMH_BLKIO_MAX_TARGETS] = tid;
    g_ready_head++;
    g_targets[tid].in_ready_q = true;
}

static void *blkio_worker_main(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t tid;
        SIMH_BLKIO_REQ *req;
        SIMH_BLKIO_OPS ops;
        void *ctx;
        bool read_only;
        int st;

        POOL_LOCK();
        while (g_ready_head == g_ready_tail && !g_stop)
            pthread_cond_wait(&g_work_cond, &g_pool_lock);
        if (g_stop && g_ready_head == g_ready_tail) {
            POOL_UNLOCK();
            break;
        }
        tid = g_ready_q[g_ready_tail % SIMH_BLKIO_MAX_TARGETS];
        g_ready_tail++;
        g_targets[tid].in_ready_q = false;
        req = g_targets[tid].q_head;
        if (!req) {
            POOL_UNLOCK();
            continue;
        }
        g_targets[tid].q_head = req->_next;
        if (!g_targets[tid].q_head)
            g_targets[tid].q_tail = NULL;
        req->_next = NULL;
        g_targets[tid].in_flight = true;
        ops = g_targets[tid].ops;
        ctx = g_targets[tid].ctx;
        read_only = g_targets[tid].read_only;
        POOL_UNLOCK();

        /* Host backend syscall executes strictly unlocked on owned bounce buffer. */
        st = exec_req_unlocked(&ops, ctx, read_only, req);
        req->status = st;

        /* Publish completion BEFORE decrementing pending_cnt so drain() sees all done items. */
        (void)done_push(req);

        POOL_LOCK();
        g_targets[tid].in_flight = false;
        if (g_targets[tid].pending_cnt > 0u)
            g_targets[tid].pending_cnt--;
        if (g_total_pending > 0u)
            g_total_pending--;
        if (g_targets[tid].q_head) {
            ready_push_locked(tid);
            pthread_cond_signal(&g_work_cond);
        }
        if (g_targets[tid].pending_cnt == 0u || g_total_pending == 0u)
            pthread_cond_broadcast(&g_drain_cond);
        POOL_UNLOCK();
    }
    return NULL;
}
#endif

/* ==================== Public Lifecycle & Config API ==================== */

static bool env_sync_requested(void)
{
    const char *env = getenv("SIMH_SYNC_IO");
    return (env && env[0] && env[0] != '0');
}

int simh_blkio_init(uint32_t max_workers)
{
    int rc = 0;
    uint32_t i;

    POOL_LOCK();
    if (g_inited) {
        POOL_UNLOCK();
        return 0;
    }
    if (max_workers == 0u)
        max_workers = SIMH_BLKIO_MAX_WORKERS;
    if (max_workers > SIMH_BLKIO_MAX_WORKERS)
        max_workers = SIMH_BLKIO_MAX_WORKERS;

    rc = ensure_slab_locked();
    if (rc != 0) {
        POOL_UNLOCK();
        return rc;
    }
    g_ready_head = 0u;
    g_ready_tail = 0u;
    g_stop = false;
    g_sync_mode = env_sync_requested();
#if !SIMH_BLKIO_HAVE_PTHREAD
    g_sync_mode = true;
#endif
    g_worker_cnt = 0u;
#if SIMH_BLKIO_HAVE_PTHREAD
    if (!g_sync_mode) {
        for (i = 0u; i < max_workers; i++) {
            if (pthread_create(&g_workers[i], NULL, blkio_worker_main, NULL) != 0)
                break;
            g_worker_cnt++;
        }
        if (g_worker_cnt == 0u)
            g_sync_mode = true;
    }
#else
    (void)i;
#endif
    g_inited = true;
    if (!g_atexit_registered) {
        atexit(simh_blkio_shutdown);
        g_atexit_registered = true;
    }
    POOL_UNLOCK();
    return 0;
}

void simh_blkio_set_sync_mode(bool sync)
{
    (void)simh_blkio_drain_all();
    POOL_LOCK();
#if !SIMH_BLKIO_HAVE_PTHREAD
    (void)sync;
    g_sync_mode = true;
#else
    g_sync_mode = sync;
    if (!g_sync_mode && g_inited && g_worker_cnt == 0u) {
        uint32_t i;
        g_stop = false;
        for (i = 0u; i < SIMH_BLKIO_MAX_WORKERS; i++) {
            if (pthread_create(&g_workers[i], NULL, blkio_worker_main, NULL) != 0)
                break;
            g_worker_cnt++;
        }
        if (g_worker_cnt == 0u)
            g_sync_mode = true;
    }
#endif
    POOL_UNLOCK();
}

bool simh_blkio_get_sync_mode(void)
{
    bool v;
    POOL_LOCK();
    v = g_sync_mode;
    POOL_UNLOCK();
    return v;
}

void simh_blkio_set_notify_cb(SIMH_BLKIO_NOTIFY_CB cb, void *ctx)
{
    DONE_LOCK();
    g_notify_cb = cb;
    g_notify_ctx = ctx;
    DONE_UNLOCK();
}

void simh_blkio_quiesce(void)
{
    uint32_t i, njoin = 0u;
#if SIMH_BLKIO_HAVE_PTHREAD
    pthread_t to_join[SIMH_BLKIO_MAX_WORKERS];
#endif
    SIMH_BLKIO_OPS flush_ops[SIMH_BLKIO_MAX_TARGETS];
    void *flush_ctx[SIMH_BLKIO_MAX_TARGETS];
    bool flush_need[SIMH_BLKIO_MAX_TARGETS];

    memset(flush_need, 0, sizeof(flush_need));

    POOL_LOCK();
#if SIMH_BLKIO_HAVE_PTHREAD
    while (g_total_pending > 0u)
        pthread_cond_wait(&g_drain_cond, &g_pool_lock);
    if (g_worker_cnt > 0u) {
        g_stop = true;
        pthread_cond_broadcast(&g_work_cond);
        njoin = g_worker_cnt;
        for (i = 0u; i < njoin; i++)
            to_join[i] = g_workers[i];
        g_worker_cnt = 0u;
    }
#endif
    for (i = 0u; i < SIMH_BLKIO_MAX_TARGETS; i++) {
        if (g_targets[i].in_use && !g_targets[i].read_only && g_targets[i].ops.flush) {
            flush_ops[i] = g_targets[i].ops;
            flush_ctx[i] = g_targets[i].ctx;
            flush_need[i] = true;
        }
    }
    g_inited = false;
    POOL_UNLOCK();

#if SIMH_BLKIO_HAVE_PTHREAD
    for (i = 0u; i < njoin; i++)
        pthread_join(to_join[i], NULL);
#else
    (void)njoin;
#endif

    /* Flush open writable targets strictly unlocked. */
    for (i = 0u; i < SIMH_BLKIO_MAX_TARGETS; i++) {
        if (flush_need[i])
            (void)flush_ops[i].flush(flush_ctx[i]);
    }

    /* Release slab only if no un-polled completions remain. */
    DONE_LOCK();
    if (g_done_head == g_done_tail) {
        POOL_LOCK();
        if (g_total_pending == 0u && g_slab) {
            free(g_slab);
            g_slab = NULL;
            for (i = 0u; i < SIMH_BLKIO_POOL_SLOTS; i++) {
                g_slots[i].buf = NULL;
                g_slots[i].in_use = false;
            }
        }
        POOL_UNLOCK();
    }
    DONE_UNLOCK();
}

void simh_blkio_shutdown(void)
{
    uint32_t i;
    simh_blkio_quiesce();
    for (i = 0u; i < SIMH_BLKIO_MAX_TARGETS; i++)
        simh_blkio_close(i);
    DONE_LOCK();
    g_done_head = 0u;
    g_done_tail = 0u;
    BLKIO_STORE_REL(&g_done_count, 0u);
    BLKIO_STORE_REL(&g_pending_count, 0u);
    DONE_UNLOCK();
    POOL_LOCK();
    if (g_slab) {
        free(g_slab);
        g_slab = NULL;
        for (i = 0u; i < SIMH_BLKIO_POOL_SLOTS; i++) {
            g_slots[i].buf = NULL;
            g_slots[i].in_use = false;
        }
    }
    POOL_UNLOCK();
}

/* ==================== Backend Registration API ==================== */

int simh_blkio_open_custom(const SIMH_BLKIO_OPS *ops, void *ctx, bool read_only, uint32_t *out_id)
{
    uint32_t i;
    if (!ops || !out_id)
        return -EINVAL;
    POOL_LOCK();
    for (i = 0u; i < SIMH_BLKIO_MAX_TARGETS; i++) {
        if (!g_targets[i].in_use) {
            memset(&g_targets[i], 0, sizeof(g_targets[i]));
            g_targets[i].in_use = true;
            g_targets[i].read_only = read_only;
            g_targets[i].ops = *ops;
            g_targets[i].ctx = ctx;
            g_targets[i].size_bytes = ops->capacity ? ops->capacity(ctx) : 0u;
            *out_id = i;
            POOL_UNLOCK();
            return 0;
        }
    }
    POOL_UNLOCK();
    return -EMFILE;
}

int simh_blkio_open_raw(int fd, uint64_t size_bytes, bool read_only, uint32_t *out_id)
{
    BLKIO_RAW_CTX *rc;
    int st;
#if !defined(_WIN32)
    int dfd;
    if (fd < 0 || !out_id)
        return -EINVAL;
    dfd = dup(fd);
    if (dfd < 0)
        return -errno;
#ifdef FD_CLOEXEC
    (void)fcntl(dfd, F_SETFD, FD_CLOEXEC);
#endif
    rc = (BLKIO_RAW_CTX *)calloc(1u, sizeof(*rc));
    if (!rc) {
        (void)close(dfd);
        return -ENOMEM;
    }
    rc->fd = dfd;
    rc->size_bytes = size_bytes;
    rc->read_only = read_only;
#else
    HANDLE src_h, dup_h = INVALID_HANDLE_VALUE;
    if (fd < 0 || !out_id)
        return -EINVAL;
    src_h = (HANDLE)_get_osfhandle(fd);
    if (src_h == INVALID_HANDLE_VALUE)
        return -EBADF;
    if (!DuplicateHandle(GetCurrentProcess(), src_h,
                         GetCurrentProcess(), &dup_h,
                         0, FALSE, DUPLICATE_SAME_ACCESS))
        return -EBADF;
    rc = (BLKIO_RAW_CTX *)calloc(1u, sizeof(*rc));
    if (!rc) {
        CloseHandle(dup_h);
        return -ENOMEM;
    }
    rc->handle = dup_h;
    rc->size_bytes = size_bytes;
    rc->read_only = read_only;
#endif
    st = simh_blkio_open_custom(&g_raw_ops, rc, read_only, out_id);
    if (st != 0)
        raw_close(rc);
    return st;
}

int simh_blkio_set_tape_ops(uint32_t blk_id, const SIMH_BLKIO_TAPE_OPS *tape_ops)
{
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return -EINVAL;
    POOL_LOCK();
    if (!g_targets[blk_id].in_use) {
        POOL_UNLOCK();
        return -EBADF;
    }
    g_targets[blk_id].tape_ops = tape_ops;
    POOL_UNLOCK();
    return 0;
}

const SIMH_BLKIO_TAPE_OPS *simh_blkio_get_tape_ops(uint32_t blk_id, void **out_ctx)
{
    const SIMH_BLKIO_TAPE_OPS *tops = NULL;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return NULL;
    POOL_LOCK();
    if (g_targets[blk_id].in_use && g_targets[blk_id].tape_ops) {
        tops = g_targets[blk_id].tape_ops;
        if (out_ctx)
            *out_ctx = g_targets[blk_id].ctx;
    }
    POOL_UNLOCK();
    return tops;
}

void *simh_blkio_get_custom_ctx(uint32_t blk_id, const SIMH_BLKIO_OPS *expected_ops)
{
    void *ctx = NULL;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS || !expected_ops)
        return NULL;
    POOL_LOCK();
    if (g_targets[blk_id].in_use &&
        g_targets[blk_id].ops.read == expected_ops->read &&
        g_targets[blk_id].ops.close == expected_ops->close) {
        ctx = g_targets[blk_id].ctx;
    }
    POOL_UNLOCK();
    return ctx;
}

void simh_blkio_close(uint32_t blk_id)
{
    SIMH_BLKIO_OPS ops;
    void *ctx;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return;
    (void)simh_blkio_drain_target(blk_id);
    POOL_LOCK();
    if (!g_targets[blk_id].in_use) {
        POOL_UNLOCK();
        return;
    }
    ops = g_targets[blk_id].ops;
    ctx = g_targets[blk_id].ctx;
    memset(&g_targets[blk_id], 0, sizeof(g_targets[blk_id]));
    POOL_UNLOCK();
    if (ops.close)
        ops.close(ctx);
}

bool simh_blkio_is_open(uint32_t blk_id)
{
    bool open;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return false;
    POOL_LOCK();
    open = g_targets[blk_id].in_use;
    POOL_UNLOCK();
    return open;
}

bool simh_blkio_is_ro(uint32_t blk_id)
{
    bool ro;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return true;
    POOL_LOCK();
    ro = g_targets[blk_id].in_use ? g_targets[blk_id].read_only : true;
    POOL_UNLOCK();
    return ro;
}

uint64_t simh_blkio_get_capacity(uint32_t blk_id)
{
    uint64_t sz;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return 0u;
    POOL_LOCK();
    sz = g_targets[blk_id].in_use ? g_targets[blk_id].size_bytes : 0u;
    POOL_UNLOCK();
    return sz;
}

int simh_blkio_set_capacity(uint32_t blk_id, uint64_t size_bytes)
{
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return -EINVAL;
    POOL_LOCK();
    if (!g_targets[blk_id].in_use) {
        POOL_UNLOCK();
        return -EBADF;
    }
    g_targets[blk_id].size_bytes = size_bytes;
    if (g_targets[blk_id].ops.read == raw_read && g_targets[blk_id].ctx)
        ((BLKIO_RAW_CTX *)g_targets[blk_id].ctx)->size_bytes = size_bytes;
    POOL_UNLOCK();
    return 0;
}

/* ==================== Hot Path API ==================== */

bool simh_blkio_has_done(void)
{
    return BLKIO_LOAD_ACQ(&g_done_count) != 0u;
}

uint32_t simh_blkio_pending_count(void)
{
    return BLKIO_LOAD_ACQ(&g_pending_count);
}

SIMH_BLKIO_REQ *simh_blkio_alloc_req(uint32_t len)
{
    uint32_t i;
    if (len > SIMH_BLKIO_BUF_SIZE)
        return NULL;
    if (!g_inited) {
        if (simh_blkio_init(SIMH_BLKIO_MAX_WORKERS) != 0)
            return NULL;
    }
    POOL_LOCK();
    if (ensure_slab_locked() != 0) {
        POOL_UNLOCK();
        return NULL;
    }
    for (i = 0u; i < SIMH_BLKIO_POOL_SLOTS; i++) {
        if (!g_slots[i].in_use) {
            g_slots[i].in_use = true;
            g_slots[i].req.tag = 0u;
            g_slots[i].req.blk_id = SIMH_BLKIO_INVALID_ID;
            g_slots[i].req.op = BLKIO_OP_READ;
            g_slots[i].req.offset = 0u;
            g_slots[i].req.len = len;
            g_slots[i].req.buf = g_slots[i].buf;
            g_slots[i].req.status = 0;
            g_slots[i].req.user_ctx = NULL;
            g_slots[i].req._slot = i;
            g_slots[i].req._next = NULL;
            POOL_UNLOCK();
            return &g_slots[i].req;
        }
    }
    POOL_UNLOCK();
    return NULL;
}

void simh_blkio_free_req(SIMH_BLKIO_REQ *req)
{
    if (!req || req->_slot >= SIMH_BLKIO_POOL_SLOTS)
        return;
    POOL_LOCK();
    g_slots[req->_slot].in_use = false;
    POOL_UNLOCK();
}

int simh_blkio_submit(SIMH_BLKIO_REQ *req)
{
    uint32_t tid;
    bool run_sync = false;
    SIMH_BLKIO_OPS ops;
    void *ctx;
    bool read_only;

    if (!req || req->blk_id >= SIMH_BLKIO_MAX_TARGETS || req->len > SIMH_BLKIO_BUF_SIZE)
        return -EINVAL;
    tid = req->blk_id;

    if (!g_inited) {
        int rc = simh_blkio_init(SIMH_BLKIO_MAX_WORKERS);
        if (rc != 0)
            return rc;
    }

    POOL_LOCK();
    if (!g_targets[tid].in_use) {
        POOL_UNLOCK();
        return -EBADF;
    }
    if (req->op == BLKIO_OP_WRITE && g_targets[tid].read_only) {
        POOL_UNLOCK();
        return -EROFS;
    }
    run_sync = g_sync_mode || (g_worker_cnt == 0u);
    if (run_sync) {
        int rc;
        ops = g_targets[tid].ops;
        ctx = g_targets[tid].ctx;
        read_only = g_targets[tid].read_only;
        POOL_UNLOCK();

        BLKIO_ADD_REL(&g_pending_count, 1u);
        req->status = exec_req_unlocked(&ops, ctx, read_only, req);
        rc = done_push(req);
        if (rc != 0)
            BLKIO_SUB_REL(&g_pending_count, 1u);
        return rc;
    }
    req->_next = NULL;
    if (g_targets[tid].q_tail)
        g_targets[tid].q_tail->_next = req;
    else
        g_targets[tid].q_head = req;
    g_targets[tid].q_tail = req;
    g_targets[tid].pending_cnt++;
    g_total_pending++;
    BLKIO_ADD_REL(&g_pending_count, 1u);
#if SIMH_BLKIO_HAVE_PTHREAD
    if (!g_targets[tid].in_flight && !g_targets[tid].in_ready_q) {
        ready_push_locked(tid);
        pthread_cond_signal(&g_work_cond);
    }
#endif
    POOL_UNLOCK();
    return 0;
}

SIMH_BLKIO_REQ *simh_blkio_poll_done(void)
{
    SIMH_BLKIO_REQ *req = NULL;
    uint32_t next_cnt;

    /* Fast-path empty check: zero mutex lock when nothing is completed. */
    if (BLKIO_LOAD_ACQ(&g_done_count) == 0u)
        return NULL;

    DONE_LOCK();
    if (g_done_head != g_done_tail) {
        req = g_done_ring[g_done_tail & (SIMH_BLKIO_DONE_RING_SIZE - 1u)];
        g_done_tail++;
        next_cnt = (uint32_t)(g_done_head - g_done_tail);
        BLKIO_STORE_REL(&g_done_count, next_cnt);
        if (BLKIO_LOAD_ACQ(&g_pending_count) > 0u)
            BLKIO_SUB_REL(&g_pending_count, 1u);
    }
    DONE_UNLOCK();
    return req;
}

/* ==================== Barriers & Synchronous Helpers ==================== */

int simh_blkio_drain_target(uint32_t blk_id)
{
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return -EINVAL;
#if SIMH_BLKIO_HAVE_PTHREAD
    POOL_LOCK();
    while (g_targets[blk_id].in_use && g_targets[blk_id].pending_cnt > 0u)
        pthread_cond_wait(&g_drain_cond, &g_pool_lock);
    POOL_UNLOCK();
#endif
    return 0;
}

int simh_blkio_drain_all(void)
{
#if SIMH_BLKIO_HAVE_PTHREAD
    POOL_LOCK();
    while (g_total_pending > 0u)
        pthread_cond_wait(&g_drain_cond, &g_pool_lock);
    POOL_UNLOCK();
#endif
    return 0;
}

int simh_blkio_read_sync(uint32_t blk_id, uint64_t offset, uint32_t len, uint8_t *dst)
{
    uint32_t done = 0u;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS || (len > 0u && !dst))
        return -EINVAL;
    while (done < len) {
        uint32_t chunk = len - done;
        SIMH_BLKIO_REQ *req;
        SIMH_BLKIO_REQ *r;
        int st;
        if (chunk > SIMH_BLKIO_BUF_SIZE)
            chunk = SIMH_BLKIO_BUF_SIZE;
        req = simh_blkio_alloc_req(chunk);
        if (!req)
            return -ENOMEM;
        /* Drain target first so synchronous reads respect FIFO order with async writes. */
        (void)simh_blkio_drain_target(blk_id);
        req->blk_id = blk_id;
        req->op = BLKIO_OP_READ;
        req->offset = offset + done;
        req->len = chunk;
        /* Execute via backend ops directly if done_ring holds unrelated async completions. */
        POOL_LOCK();
        if (!g_targets[blk_id].in_use) {
            POOL_UNLOCK();
            simh_blkio_free_req(req);
            return -EBADF;
        }
        {
            SIMH_BLKIO_OPS ops = g_targets[blk_id].ops;
            void *ctx = g_targets[blk_id].ctx;
            bool ro = g_targets[blk_id].read_only;
            POOL_UNLOCK();
            st = exec_req_unlocked(&ops, ctx, ro, req);
        }
        r = req;
        if (st == 0)
            memcpy(dst + done, r->buf, chunk);
        simh_blkio_free_req(r);
        if (st != 0)
            return st;
        done += chunk;
    }
    return 0;
}

int simh_blkio_write_sync(uint32_t blk_id, uint64_t offset, uint32_t len, const uint8_t *src)
{
    uint32_t done = 0u;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS || (len > 0u && !src))
        return -EINVAL;
    while (done < len) {
        uint32_t chunk = len - done;
        SIMH_BLKIO_REQ *req;
        int st;
        if (chunk > SIMH_BLKIO_BUF_SIZE)
            chunk = SIMH_BLKIO_BUF_SIZE;
        req = simh_blkio_alloc_req(chunk);
        if (!req)
            return -ENOMEM;
        memcpy(req->buf, src + done, chunk);
        (void)simh_blkio_drain_target(blk_id);
        req->blk_id = blk_id;
        req->op = BLKIO_OP_WRITE;
        req->offset = offset + done;
        req->len = chunk;
        POOL_LOCK();
        if (!g_targets[blk_id].in_use) {
            POOL_UNLOCK();
            simh_blkio_free_req(req);
            return -EBADF;
        }
        if (g_targets[blk_id].read_only) {
            POOL_UNLOCK();
            simh_blkio_free_req(req);
            return -EROFS;
        }
        {
            SIMH_BLKIO_OPS ops = g_targets[blk_id].ops;
            void *ctx = g_targets[blk_id].ctx;
            bool ro = g_targets[blk_id].read_only;
            POOL_UNLOCK();
            st = exec_req_unlocked(&ops, ctx, ro, req);
        }
        simh_blkio_free_req(req);
        if (st != 0)
            return st;
        done += chunk;
    }
    return 0;
}

int simh_blkio_flush_sync(uint32_t blk_id)
{
    SIMH_BLKIO_OPS ops;
    void *ctx;
    bool ro;
    if (blk_id >= SIMH_BLKIO_MAX_TARGETS)
        return -EINVAL;
    (void)simh_blkio_drain_target(blk_id);
    POOL_LOCK();
    if (!g_targets[blk_id].in_use) {
        POOL_UNLOCK();
        return -EBADF;
    }
    ops = g_targets[blk_id].ops;
    ctx = g_targets[blk_id].ctx;
    ro = g_targets[blk_id].read_only;
    POOL_UNLOCK();
    if (ro || !ops.flush)
        return 0;
    return ops.flush(ctx);
}
