/* mips_async_io.h: Dedicated async disk I/O worker thread for MIPS controllers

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

#ifndef MIPS_ASYNC_IO_H
#define MIPS_ASYNC_IO_H

#include "mips_defs.h"

typedef void (*mips_aio_cb)(void *ctx);

/*
 * Submit a real host pread/pwrite on the dedicated async disk worker thread.
 * The worker thread never touches MIPS_CPU fields directly. On completion,
 * the caller invokes mips_async_io_wait_all() or mips_async_io_poll() on the
 * device/service thread before scanning jit_code_bitmap and raising IRQ.
 */
t_bool mips_async_io_submit_rw(t_bool is_write, int fd, void *buf,
                               size_t len, t_uint64 offset,
                               ssize_t *res_out, mips_aio_cb done_cb,
                               void *ctx);

/* Submit a generic offloaded I/O operation to the worker thread. */
t_bool mips_async_io_submit_work(mips_aio_cb work_fn, mips_aio_cb done_cb,
                                 void *ctx);

/* Drain any completed requests (invoking done_cb on the calling thread). */
uint32 mips_async_io_poll(void);

/* Block until all in-flight requests complete and run their done_cb. */
void mips_async_io_wait_all(void);

/* Cleanly stop and pthread_join the worker thread (idempotent). */
void mips_async_io_shutdown(void);

/* Telemetry: total requests processed by the worker thread. */
t_uint64 mips_async_io_count(void);

/* Wake any vCPU parked in cond_timedwait (defined in mips_cpu.c). */
void mips_idle_wake(void);

#ifdef USE_SIM_VIDEO
/* Register a simulator-thread video close hook invoked before sim_instr()
 * returns so closing the SDL2 window closes it immediately even when stop_cpu
 * breaks out of the execution loop before the next FB service tick. */
void mips_vid_register_close_hook(void (*fn)(void));
#endif

#endif /* MIPS_ASYNC_IO_H */
