/* mips_async_io.c: Dedicated async disk I/O worker thread for MIPS controllers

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

#include "mips_async_io.h"

#if MIPS_ASYNC_DISK_IO && MIPS_HAS_PTHREAD

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
static ssize_t aio_win32_pread(int fd, void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nread = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((t_uint64)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((t_uint64)off >> 32) & 0xFFFFFFFFu);
    if (!ReadFile(h, buf, (DWORD)count, &nread, &ov)) {
        if (GetLastError() == ERROR_HANDLE_EOF)
            return 0;
        errno = EIO;
        return -1;
    }
    return (ssize_t)nread;
}
static ssize_t aio_win32_pwrite(int fd, const void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nwritten = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((t_uint64)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((t_uint64)off >> 32) & 0xFFFFFFFFu);
    if (!WriteFile(h, buf, (DWORD)count, &nwritten, &ov)) {
        errno = EIO;
        return -1;
    }
    return (ssize_t)nwritten;
}
#define pread(fd, buf, len, off)  aio_win32_pread((fd), (buf), (len), (off))
#define pwrite(fd, buf, len, off) aio_win32_pwrite((fd), (buf), (len), (off))
#endif

#define MIPS_AIO_RING_SIZE 64u

typedef enum {
    MIPS_AIO_WORK = 0,
    MIPS_AIO_PREAD,
    MIPS_AIO_PWRITE
} MIPS_AIO_OP;

typedef struct {
    MIPS_AIO_OP op;
    int fd;
    void *buf;
    size_t len;
    off_t offset;
    ssize_t *res_out;
    mips_aio_cb work_fn;
    mips_aio_cb done_cb;
    void *ctx;
} MIPS_AIO_REQ;

static pthread_mutex_t aio_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t aio_req_cv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t aio_done_cv = PTHREAD_COND_INITIALIZER;
static pthread_t aio_thread;
static t_bool aio_started = FALSE;
static t_bool aio_stop = FALSE;
static uint32 aio_inflight = 0u;
static t_uint64 aio_total_ops = 0ULL;

static MIPS_AIO_REQ aio_req_q[MIPS_AIO_RING_SIZE];
static uint32 aio_req_head = 0u;
static uint32 aio_req_tail = 0u;

static MIPS_AIO_REQ aio_done_q[MIPS_AIO_RING_SIZE];
static uint32 aio_done_head = 0u;
static uint32 aio_done_tail = 0u;

static ssize_t do_pread_all(int fd, void *buf, size_t len, off_t offset)
{
    uint8 *p = (uint8 *)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, offset + (off_t)done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            break;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

static ssize_t do_pwrite_all(int fd, const void *buf, size_t len, off_t offset)
{
    const uint8 *p = (const uint8 *)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t n = pwrite(fd, p + done, len - done, offset + (off_t)done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        done += (size_t)n;
    }
    return (ssize_t)done;
}

/*
 * Dedicated async disk worker thread.
 * Contract: never touches MIPS_CPU state directly and never holds sim_io_lock
 * or mips_bus_lock while performing host pread()/pwrite().
 */
static void *aio_worker_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&aio_lock);
    for (;;) {
        while (aio_req_head == aio_req_tail && !aio_stop)
            pthread_cond_wait(&aio_req_cv, &aio_lock);
        if (aio_stop && aio_req_head == aio_req_tail)
            break;
        MIPS_AIO_REQ req = aio_req_q[aio_req_tail];
        aio_req_tail = (aio_req_tail + 1u) & (MIPS_AIO_RING_SIZE - 1u);
        pthread_mutex_unlock(&aio_lock);

        if (req.op == MIPS_AIO_PREAD) {
            ssize_t r = do_pread_all(req.fd, req.buf, req.len, req.offset);
            if (req.res_out != NULL)
                *req.res_out = r;
        } else if (req.op == MIPS_AIO_PWRITE) {
            ssize_t r = do_pwrite_all(req.fd, req.buf, req.len, req.offset);
            if (req.res_out != NULL)
                *req.res_out = r;
        } else if (req.work_fn != NULL) {
            req.work_fn(req.ctx);
        }

        pthread_mutex_lock(&aio_lock);
        aio_total_ops++;
        if (req.done_cb != NULL) {
            uint32 next_head = (aio_done_head + 1u) & (MIPS_AIO_RING_SIZE - 1u);
            if (next_head == aio_done_tail) {
                pthread_mutex_unlock(&aio_lock);
                req.done_cb(req.ctx);
                pthread_mutex_lock(&aio_lock);
            } else {
                aio_done_q[aio_done_head] = req;
                aio_done_head = next_head;
            }
        }
        if (aio_inflight > 0u)
            aio_inflight--;
        pthread_cond_broadcast(&aio_done_cv);
        pthread_mutex_unlock(&aio_lock);

        if (req.done_cb != NULL)
            mips_idle_wake();

        pthread_mutex_lock(&aio_lock);
    }
    pthread_mutex_unlock(&aio_lock);
    return NULL;
}

static void aio_ensure_started_locked(void)
{
    if (!aio_started) {
        aio_stop = FALSE;
        if (pthread_create(&aio_thread, NULL, aio_worker_main, NULL) == 0) {
            aio_started = TRUE;
            atexit(mips_async_io_shutdown);
        }
    }
}

static t_bool aio_enqueue(const MIPS_AIO_REQ *req)
{
    uint32 next_head;
    pthread_mutex_lock(&aio_lock);
    aio_ensure_started_locked();
    if (!aio_started) {
        pthread_mutex_unlock(&aio_lock);
        return FALSE;
    }
    next_head = (aio_req_head + 1u) & (MIPS_AIO_RING_SIZE - 1u);
    while (next_head == aio_req_tail) {
        pthread_cond_wait(&aio_done_cv, &aio_lock);
        next_head = (aio_req_head + 1u) & (MIPS_AIO_RING_SIZE - 1u);
    }
    aio_req_q[aio_req_head] = *req;
    aio_req_head = next_head;
    aio_inflight++;
    pthread_cond_signal(&aio_req_cv);
    pthread_mutex_unlock(&aio_lock);
    return TRUE;
}

t_bool mips_async_io_submit_rw(t_bool is_write, int fd, void *buf,
                               size_t len, t_uint64 offset,
                               ssize_t *res_out, mips_aio_cb done_cb,
                               void *ctx)
{
    MIPS_AIO_REQ req;
    req.op = is_write ? MIPS_AIO_PWRITE : MIPS_AIO_PREAD;
    req.fd = fd;
    req.buf = buf;
    req.len = len;
    req.offset = (off_t)offset;
    req.res_out = res_out;
    req.work_fn = NULL;
    req.done_cb = done_cb;
    req.ctx = ctx;
    if (aio_enqueue(&req))
        return TRUE;
    /* Fallback if thread creation failed */
    if (res_out != NULL) {
        *res_out = is_write ? do_pwrite_all(fd, buf, len, (off_t)offset)
                            : do_pread_all(fd, buf, len, (off_t)offset);
    }
    if (done_cb != NULL)
        done_cb(ctx);
    return TRUE;
}

t_bool mips_async_io_submit_work(mips_aio_cb work_fn, mips_aio_cb done_cb,
                                 void *ctx)
{
    MIPS_AIO_REQ req;
    req.op = MIPS_AIO_WORK;
    req.fd = -1;
    req.buf = NULL;
    req.len = 0u;
    req.offset = 0;
    req.res_out = NULL;
    req.work_fn = work_fn;
    req.done_cb = done_cb;
    req.ctx = ctx;
    if (aio_enqueue(&req))
        return TRUE;
    if (work_fn != NULL)
        work_fn(ctx);
    if (done_cb != NULL)
        done_cb(ctx);
    return TRUE;
}

uint32 mips_async_io_poll(void)
{
    uint32 ran = 0u;
    for (;;) {
        MIPS_AIO_REQ req;
        pthread_mutex_lock(&aio_lock);
        if (aio_done_head == aio_done_tail) {
            pthread_mutex_unlock(&aio_lock);
            break;
        }
        req = aio_done_q[aio_done_tail];
        aio_done_tail = (aio_done_tail + 1u) & (MIPS_AIO_RING_SIZE - 1u);
        pthread_mutex_unlock(&aio_lock);
        if (req.done_cb != NULL)
            req.done_cb(req.ctx);
        ran++;
    }
    return ran;
}

void mips_async_io_wait_all(void)
{
    pthread_mutex_lock(&aio_lock);
    while (aio_inflight > 0u)
        pthread_cond_wait(&aio_done_cv, &aio_lock);
    pthread_mutex_unlock(&aio_lock);
    mips_async_io_poll();
}

void mips_async_io_shutdown(void)
{
    pthread_t th;
    t_bool need_join = FALSE;
    pthread_mutex_lock(&aio_lock);
    if (aio_started) {
        aio_stop = TRUE;
        pthread_cond_broadcast(&aio_req_cv);
        th = aio_thread;
        aio_started = FALSE;
        need_join = TRUE;
    }
    pthread_mutex_unlock(&aio_lock);
    if (need_join)
        pthread_join(th, NULL);
    mips_async_io_poll();
}

t_uint64 mips_async_io_count(void)
{
    t_uint64 cnt;
    pthread_mutex_lock(&aio_lock);
    cnt = aio_total_ops;
    pthread_mutex_unlock(&aio_lock);
    return cnt;
}

#else /* !MIPS_ASYNC_DISK_IO || !MIPS_HAS_PTHREAD */

#include <errno.h>
#include <unistd.h>
#if defined(_WIN32)
#include <io.h>
#include <windows.h>
static ssize_t aio_win32_pread(int fd, void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nread = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((t_uint64)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((t_uint64)off >> 32) & 0xFFFFFFFFu);
    if (!ReadFile(h, buf, (DWORD)count, &nread, &ov)) {
        if (GetLastError() == ERROR_HANDLE_EOF)
            return 0;
        errno = EIO;
        return -1;
    }
    return (ssize_t)nread;
}
static ssize_t aio_win32_pwrite(int fd, const void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nwritten = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((t_uint64)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((t_uint64)off >> 32) & 0xFFFFFFFFu);
    if (!WriteFile(h, buf, (DWORD)count, &nwritten, &ov)) {
        errno = EIO;
        return -1;
    }
    return (ssize_t)nwritten;
}
#define pread(fd, buf, len, off)  aio_win32_pread((fd), (buf), (len), (off))
#define pwrite(fd, buf, len, off) aio_win32_pwrite((fd), (buf), (len), (off))
#endif

t_bool mips_async_io_submit_rw(t_bool is_write, int fd, void *buf,
                               size_t len, t_uint64 offset,
                               ssize_t *res_out, mips_aio_cb done_cb,
                               void *ctx)
{
    ssize_t r = is_write ? pwrite(fd, buf, len, (off_t)offset)
                         : pread(fd, buf, len, (off_t)offset);
    if (res_out != NULL)
        *res_out = r;
    if (done_cb != NULL)
        done_cb(ctx);
    return TRUE;
}

t_bool mips_async_io_submit_work(mips_aio_cb work_fn, mips_aio_cb done_cb,
                                 void *ctx)
{
    if (work_fn != NULL)
        work_fn(ctx);
    if (done_cb != NULL)
        done_cb(ctx);
    return TRUE;
}

uint32 mips_async_io_poll(void) { return 0u; }
void mips_async_io_wait_all(void) {}
void mips_async_io_shutdown(void) {}
t_uint64 mips_async_io_count(void) { return 0ULL; }

#endif /* MIPS_ASYNC_DISK_IO && MIPS_HAS_PTHREAD */
