/* mips_cpu.c: MIPS-III / R4400 CPU simulator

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

   Clean-Room Sources Cited:
     [R4400UM] MIPS R4000 Microprocessor User's Manual, 2nd Ed. (Heinrich, 1994):
               - Ch. 2-3: 64-bit integer ISA, 32-bit sign-extension, delay slots,
                 branch-likely nullification, LWL/LWR/SWL/SWR, LDL/LDR, LL/SC
               - Ch. 4-5: CP0 Count/Compare, Random/Wired, exception vectors, ERET
*/

#include "mips_defs.h"
#include "mips_jit.h"
#include "mips_async_io.h"
#include "simh_blkio.h"
#if MIPS_HAS_PTHREAD
#include <errno.h>
#include <time.h>
#endif

#if defined(MIPS_BIG_ENDIAN)
#define MIPS_LANE4(va)  (3u - ((uint32)(va) & 3u))
#define MIPS_LANE8(va)  (7u - ((uint32)(va) & 7u))
#else
#define MIPS_LANE4(va)  ((uint32)(va) & 3u)
#define MIPS_LANE8(va)  ((uint32)(va) & 7u)
#endif
#include "mips_machines.h"

MIPS_CPU mips_cpu[MIPS_MAX_CPUS];
uint32 mips_ncpus = 1;
uint32 mips_cur_cpu = 0;

#if MIPS_HAS_PTHREAD
pthread_mutex_t mips_bus_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t mips_llsc_lock = PTHREAD_MUTEX_INITIALIZER;
_Atomic t_uint64 mips_ll_active_mask = 0ULL;

static pthread_mutex_t mips_idle_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mips_idle_cv = PTHREAD_COND_INITIALIZER;
static _Atomic uint32 mips_idle_seq = 0u;
static _Atomic uint32 mips_idle_waiters = 0u;

static _Thread_local uint32 mips_tls_cpu_id = 0u;
static pthread_mutex_t mips_smp_ctl_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t mips_vcpu_thread[MIPS_MAX_CPUS];
static t_bool mips_vcpu_thread_live[MIPS_MAX_CPUS];
static t_bool mips_vcpu_paused[MIPS_MAX_CPUS];
static _Atomic uint32 mips_vcpu_stop_req[MIPS_MAX_CPUS];

/* Deferred CPU-0 sim_clock_queue activation/cancel queue for secondary vCPUs.
   Lock hierarchy: mips_bus_lock -> mips_evtq_lock -> mips_idle_lock. */
#define MIPS_EVTQ_CAP 32u
typedef struct {
    UNIT *uptr;
    int32 delay;
    t_bool is_cancel;
} MIPS_DEFERRED_EVT;
static pthread_mutex_t mips_evtq_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint32 mips_evtq_pending = 0u;
static MIPS_DEFERRED_EVT mips_evtq[MIPS_EVTQ_CAP];
static uint32 mips_evtq_count = 0u;
#endif

void mips_event_activate(UNIT *uptr, int32 event_time)
{
#if MIPS_HAS_PTHREAD
    if (mips_ncpus > 1u && mips_tls_cpu_id != 0u) {
        uint32 i;
        pthread_mutex_lock(&mips_evtq_lock);
        for (i = 0; i < mips_evtq_count; i++) {
            if (mips_evtq[i].uptr == uptr) {
                mips_evtq[i].delay = event_time;
                mips_evtq[i].is_cancel = FALSE;
                atomic_store_explicit(&mips_evtq_pending, 1u, memory_order_release);
                pthread_mutex_unlock(&mips_evtq_lock);
                mips_idle_wake();
                return;
            }
        }
        if (mips_evtq_count < MIPS_EVTQ_CAP) {
            mips_evtq[mips_evtq_count].uptr = uptr;
            mips_evtq[mips_evtq_count].delay = event_time;
            mips_evtq[mips_evtq_count].is_cancel = FALSE;
            mips_evtq_count++;
            atomic_store_explicit(&mips_evtq_pending, 1u, memory_order_release);
        }
        pthread_mutex_unlock(&mips_evtq_lock);
        mips_idle_wake();
        return;
    }
#endif
    sim_activate(uptr, event_time);
}

void mips_event_cancel(UNIT *uptr)
{
#if MIPS_HAS_PTHREAD
    if (mips_ncpus > 1u && mips_tls_cpu_id != 0u) {
        uint32 i;
        pthread_mutex_lock(&mips_evtq_lock);
        for (i = 0; i < mips_evtq_count; i++) {
            if (mips_evtq[i].uptr == uptr) {
                mips_evtq[i].delay = 0;
                mips_evtq[i].is_cancel = TRUE;
                atomic_store_explicit(&mips_evtq_pending, 1u, memory_order_release);
                pthread_mutex_unlock(&mips_evtq_lock);
                mips_idle_wake();
                return;
            }
        }
        if (mips_evtq_count < MIPS_EVTQ_CAP) {
            mips_evtq[mips_evtq_count].uptr = uptr;
            mips_evtq[mips_evtq_count].delay = 0;
            mips_evtq[mips_evtq_count].is_cancel = TRUE;
            mips_evtq_count++;
            atomic_store_explicit(&mips_evtq_pending, 1u, memory_order_release);
        }
        pthread_mutex_unlock(&mips_evtq_lock);
        mips_idle_wake();
        return;
    }
#endif
    sim_cancel(uptr);
}

#if MIPS_HAS_PTHREAD
static void mips_event_drain_cpu0(t_bool bus_locked)
{
    MIPS_DEFERRED_EVT local[MIPS_EVTQ_CAP];
    uint32 n, i;
    if (atomic_load_explicit(&mips_evtq_pending, memory_order_acquire) == 0u)
        return;
    pthread_mutex_lock(&mips_evtq_lock);
    n = mips_evtq_count;
    if (n > 0u)
        memcpy(local, mips_evtq, n * sizeof(local[0]));
    mips_evtq_count = 0u;
    atomic_store_explicit(&mips_evtq_pending, 0u, memory_order_release);
    pthread_mutex_unlock(&mips_evtq_lock);
    if (n == 0u)
        return;
    if (!bus_locked && mips_ncpus > 1u)
        pthread_mutex_lock(&mips_bus_lock);
    for (i = 0; i < n; i++) {
        if (local[i].is_cancel)
            sim_cancel(local[i].uptr);
        else
            sim_activate(local[i].uptr, local[i].delay);
    }
    if (!bus_locked && mips_ncpus > 1u)
        pthread_mutex_unlock(&mips_bus_lock);
}

static void mips_event_queue_clear(void)
{
    pthread_mutex_lock(&mips_evtq_lock);
    mips_evtq_count = 0u;
    atomic_store_explicit(&mips_evtq_pending, 0u, memory_order_release);
    pthread_mutex_unlock(&mips_evtq_lock);
}
#endif

uint32 mips_current_cpu_id(void)
{
#if MIPS_HAS_PTHREAD
    return mips_tls_cpu_id;
#else
    return mips_cur_cpu;
#endif
}

static t_uint64 idle_cp0_pc[MIPS_MAX_CPUS];
static t_uint64 idle_cp0_ra[MIPS_MAX_CPUS];
static t_uint64 idle_cp0_sp[MIPS_MAX_CPUS];
static t_uint64 idle_cp0_gsig[MIPS_MAX_CPUS];
static uint32 idle_cp0_streak[MIPS_MAX_CPUS];

static inline void mips_idle_reset(MIPS_CPU *c)
{
    c->idle_in_loop = 0u;
    c->idle_set_cnt = 0u;
    c->idle_match_insns = 0u;
    c->idle_sample_accum = 0u;
    c->idle_last_mmio_seq = c->idle_mmio_seq;
}

static inline t_uint64 mips_idle_mix64(t_uint64 h, t_uint64 v)
{
    h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    return h;
}

static t_uint64 mips_idle_state_hash(const MIPS_CPU *c)
{
    t_uint64 h = 0xCBF29CE484222325ULL;
    uint32 i;
    h = mips_idle_mix64(h, c->cp0[CP0_STATUS]);
    h = mips_idle_mix64(h, (t_uint64)c->cur_ctx);
    h = mips_idle_mix64(h, c->hi);
    h = mips_idle_mix64(h, c->lo);
    for (i = 1u; i < 32u; i++)
        h = mips_idle_mix64(h, c->gpr[i]);
    return h;
}

static inline t_bool mips_idle_eligible(const MIPS_CPU *c)
{
    uint32 st, cause;
    t_bool kern_ok, ie_ok;
    if (!sim_idle_enab || stop_cpu || c->halted || c->in_delay_slot)
        return FALSE;
    st = (uint32)c->cp0[CP0_STATUS];
    kern_ok = c->is_r3000 ? ((st & ST_R3K_KUC) == 0u)
                          : ((st & ST_KSU_MASK) == 0u);
    ie_ok = c->is_r3000 ? ((st & ST_R3K_IEC) != 0u)
                        : ((st & ST_IE) && !(st & (ST_EXL | ST_ERL)));
    if (!kern_ok || !ie_ok)
        return FALSE;
    cause = (uint32)c->cp0[CP0_CAUSE];
#if MIPS_HAS_PTHREAD
    if (mips_ncpus > 1u) {
        uint32 ext = atomic_load_explicit(&c->ext_irq_mask, memory_order_acquire);
        cause = (cause & ~0x7C00u) | (ext & 0x7C00u);
    }
    if (c->cpu_id == 0u &&
        atomic_load_explicit(&mips_evtq_pending, memory_order_acquire) != 0u)
        return FALSE;
#endif
    if ((cause & st & CAUSE_IP_MASK) != 0u)
        return FALSE;
    /* [QA-042-S1] Suppress idle sleep while Layer 1 storage I/O is pending or undrained. */
    if (simh_blkio_pending_count() > 0u || simh_blkio_has_done())
        return FALSE;
    return TRUE;
}

static void mips_idle_warm_record(MIPS_CPU *c, t_uint64 pc, t_uint64 h)
{
    uint32 i;
    for (i = 0u; i < (uint32)c->idle_warm_cnt; i++) {
        if (c->idle_warm_pcs[i] == pc && c->idle_warm_hashes[i] == h)
            return;
    }
    if (c->idle_warm_cnt < MIPS_IDLE_WARM_MAX) {
        c->idle_warm_pcs[c->idle_warm_cnt] = pc;
        c->idle_warm_hashes[c->idle_warm_cnt] = h;
        c->idle_warm_cnt++;
    }
}

static t_bool mips_idle_warm_match(const MIPS_CPU *c, t_uint64 pc, t_uint64 h)
{
    uint32 i;
    for (i = 0u; i < (uint32)c->idle_warm_cnt; i++) {
        if (c->idle_warm_pcs[i] == pc && c->idle_warm_hashes[i] == h)
            return TRUE;
    }
    return FALSE;
}

void mips_idle_wake(void)
{
#if MIPS_HAS_PTHREAD
    atomic_fetch_add_explicit(&mips_idle_seq, 1u, memory_order_seq_cst);
    if (atomic_load_explicit(&mips_idle_waiters, memory_order_seq_cst) == 0u)
        return;
    pthread_mutex_lock(&mips_idle_lock);
    pthread_cond_broadcast(&mips_idle_cv);
    pthread_mutex_unlock(&mips_idle_lock);
#endif
}

#ifdef USE_SIM_VIDEO
#define MIPS_MAX_VID_CLOSE_HOOKS 4
static void (*mips_vid_close_hooks[MIPS_MAX_VID_CLOSE_HOOKS])(void);
static int mips_vid_close_hook_count = 0;

void mips_vid_register_close_hook(void (*fn)(void))
{
    int i;
    if (fn == NULL)
        return;
    for (i = 0; i < mips_vid_close_hook_count; i++) {
        if (mips_vid_close_hooks[i] == fn)
            return;
    }
    if (mips_vid_close_hook_count < MIPS_MAX_VID_CLOSE_HOOKS)
        mips_vid_close_hooks[mips_vid_close_hook_count++] = fn;
}

static void mips_vid_run_close_hooks(void)
{
    int i;
    for (i = 0; i < mips_vid_close_hook_count; i++) {
        if (mips_vid_close_hooks[i] != NULL)
            mips_vid_close_hooks[i]();
    }
}
#endif

static inline t_uint64 mips_monotonic_ns(void)
{
#if MIPS_HAS_PTHREAD
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (t_uint64)ts.tv_sec * 1000000000ULL + (t_uint64)ts.tv_nsec;
#else
    return (t_uint64)sim_os_msec() * 1000000ULL;
#endif
}

/* [R4400UM] §4.3: CP0_COUNT increments at PClock / 2 independently of host
   JIT vs interpreter execution speed or idle parking. Syncing CP0_COUNT to
   monotonic wall-clock time keeps guest timers (e.g. IRIX sleep/clock,
   NetBSD timecounters) accurate across both ARM64 JIT and portable C. */
static void mips_cp0_count_reanchor(MIPS_CPU *c)
{
    if (c->is_r3000)
        return;
    if (c->count_hz == 0u)
        c->count_hz = 50000000u;
    c->count_base_ns = mips_monotonic_ns();
    c->count_base_val = (uint32)c->cp0[CP0_COUNT];
    c->count_sync_rem = 0u;
}

static void mips_cp0_count_sync(MIPS_CPU *c)
{
    t_uint64 now_ns, elapsed_ns, ticks;
    uint32 prev, next, hz;
    if (c->is_r3000)
        return;
    hz = c->count_hz ? c->count_hz : 50000000u;
    now_ns = mips_monotonic_ns();
    if (c->count_base_ns == 0ULL || now_ns < c->count_base_ns) {
        c->count_base_ns = now_ns;
        c->count_base_val = (uint32)c->cp0[CP0_COUNT];
        return;
    }
    elapsed_ns = now_ns - c->count_base_ns;
    ticks = (elapsed_ns / 1000000000ULL) * (t_uint64)hz +
            ((elapsed_ns % 1000000000ULL) * (t_uint64)hz) / 1000000000ULL;
    prev = (uint32)c->cp0[CP0_COUNT];
    next = c->count_base_val + (uint32)ticks;
    if (elapsed_ns >= 1000000000ULL) {
        c->count_base_ns = now_ns;
        c->count_base_val = next;
    }
    if (c->compare_armed && next != prev) {
        uint32 cmp = (uint32)c->cp0[CP0_COMPARE];
        uint32 delta = next - prev;
        uint32 dist = cmp - prev;
        if (dist > 0u && dist <= delta)
            c->cp0[CP0_CAUSE] |= CAUSE_IP7;
    }
    c->cp0[CP0_COUNT] = (t_uint64)next;
}

static void mips_idle_park(MIPS_CPU *c, uint32 max_us)
{
#if MIPS_HAS_PTHREAD
    uint32 seq_before = atomic_load_explicit(&mips_idle_seq, memory_order_acquire);
    struct timespec ts, t0, t1;
    uint32 wait_us = max_us;
    t_bool did_wait = FALSE;

    if (!sim_idle_enab || stop_cpu)
        return;
    /* Do not park kernel/bootstrap loops running with interrupts masked (e.g.
       early boot delay/bzero loops); allow boot ROM polling loops. */
    {
        uint32 st = (uint32)c->cp0[CP0_STATUS];
        t_bool ie_ok = c->is_r3000 ? ((st & ST_R3K_IEC) != 0u)
                                   : ((st & ST_IE) && !(st & (ST_EXL | ST_ERL)));
        if (!ie_ok && ((uint32)c->pc < 0xBFC00000u))
            return;
    }
    if (wait_us < 50u)
        wait_us = 50u;
    if (wait_us > 8000u)
        wait_us = 8000u;

    /* Respect CP0_COMPARE deadline so guest timers fire on schedule */
    if (c->compare_armed && !c->is_r3000) {
        uint32 hz = c->count_hz ? c->count_hz : 50000000u;
        uint32 cdelta;
        t_uint64 cmp_us;
        mips_cp0_count_sync(c);
        if ((c->cp0[CP0_CAUSE] & CAUSE_IP7) != 0ULL)
            return;
        cdelta = (uint32)c->cp0[CP0_COMPARE] - (uint32)c->cp0[CP0_COUNT];
        if (cdelta == 0u)
            return;
        cmp_us = ((t_uint64)cdelta * 1000000ULL) / (t_uint64)hz;
        if (cmp_us < 50ULL)
            return;
        if (cmp_us < (t_uint64)wait_us)
            wait_us = (uint32)cmp_us;
    }

    /* Respect next SIMH clock queue event (e.g. board 100 Hz RTC / SCC / NIC) */
    if (c->cpu_id == 0u && sim_clock_queue != NULL && sim_clock_queue != QUEUE_LIST_END) {
        double next_ev_us = sim_activate_time_usecs(sim_clock_queue);
        if (next_ev_us > 0.0 && next_ev_us < (double)wait_us)
            wait_us = (next_ev_us < 100.0) ? 100u : (uint32)next_ev_us;
    }

    if (wait_us < 100u)
        wait_us = 100u;
    else if (wait_us > 8000u)
        wait_us = 8000u;

    c->idle_waits++;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)wait_us * 1000L;
    while (ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec += 1;
    }

    pthread_mutex_lock(&mips_idle_lock);
    atomic_fetch_add_explicit(&mips_idle_waiters, 1u, memory_order_seq_cst);
    {
        uint32 st = (uint32)c->cp0[CP0_STATUS];
        uint32 cause = (uint32)c->cp0[CP0_CAUSE];
        t_bool wake_now = (stop_cpu != 0);
        if (mips_ncpus > 1u) {
            uint32 ext = atomic_load_explicit(&c->ext_irq_mask, memory_order_acquire);
            cause = (cause & ~0x7C00u) | (ext & 0x7C00u);
        }
        if ((cause & st & CAUSE_IP_MASK) != 0u)
            wake_now = TRUE;
        if (c->cpu_id == 0u &&
            atomic_load_explicit(&mips_evtq_pending, memory_order_acquire) != 0u)
            wake_now = TRUE;
        if (c->cpu_id > 0u &&
            atomic_load_explicit(&mips_vcpu_stop_req[c->cpu_id], memory_order_acquire) != 0u)
            wake_now = TRUE;
        if (atomic_load_explicit(&mips_idle_seq, memory_order_acquire) != seq_before)
            wake_now = TRUE;
        if (!wake_now) {
            clock_gettime(CLOCK_MONOTONIC, &t0);
            (void)pthread_cond_timedwait(&mips_idle_cv, &mips_idle_lock, &ts);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            did_wait = TRUE;
        }
    }
    atomic_fetch_sub_explicit(&mips_idle_waiters, 1u, memory_order_release);
    pthread_mutex_unlock(&mips_idle_lock);

    /* Sync wall-clock CP0_COUNT and advance CPU-0 sim_interval proportionally
       to elapsed sleep time so both CP0_COMPARE and sim_activate_after()
       wall-clock timers (IP22 PIT, Magnum R4030, SSC 100 Hz ICCS) fire on
       schedule instead of stalling behind short-wait UART poll units. */
    if (did_wait) {
        t_int64 dns = ((t_int64)t1.tv_sec - (t_int64)t0.tv_sec) * 1000000000LL +
                      ((t_int64)t1.tv_nsec - (t_int64)t0.tv_nsec);
        if (!c->is_r3000)
            mips_cp0_count_sync(c);
        if (dns > 0) {
            if (c->cpu_id == 0u) {
                double ips = sim_timer_inst_per_sec();
                t_int64 act_cyc;
                t_int64 new_iv;
                if (ips < 1000000.0)
                    ips = 100000000.0;
                act_cyc = (t_int64)((double)dns * (ips / 1000000000.0));
                if (act_cyc < 1)
                    act_cyc = 1;
                if (act_cyc > 20000000LL)
                    act_cyc = 20000000LL;
                new_iv = (t_int64)sim_interval - act_cyc;
                if (new_iv < -50000000LL)
                    new_iv = -50000000LL;
                sim_interval = (int32)new_iv;
            }
        } else if (c->cpu_id == 0u) {
            sim_interval = 0;
        }
    } else if (c->cpu_id == 0u) {
        sim_interval = 0;
    }
#else
    (void)c;
    (void)max_us;
#endif
}

static void mips_idle_note_cp0_poll(MIPS_CPU *c)
{
    uint32 id, st;
    t_bool ie_ok;
    t_uint64 csig;
    if (!sim_idle_enab || c->cpu_id >= MIPS_MAX_CPUS)
        return;
    st = (uint32)c->cp0[CP0_STATUS];
    ie_ok = c->is_r3000 ? ((st & ST_R3K_IEC) != 0u)
                        : ((st & ST_IE) && !(st & (ST_EXL | ST_ERL)));
    if (!ie_ok)
        return;
    id = c->cpu_id;
    /* Hash callee-saved registers ($s0-$s7, $fp): volatile $t0-$t9 and $v0-$v1
       may hold timestamps or counters in OS idle helpers like IRIX idle_wait. */
    csig = c->gpr[16] ^ (c->gpr[17] << 1) ^ (c->gpr[18] << 2) ^ (c->gpr[19] << 3) ^
           (c->gpr[20] << 4) ^ (c->gpr[21] << 5) ^ (c->gpr[22] << 6) ^ (c->gpr[23] << 7) ^
           (c->gpr[30] << 8);
    if (c->pc == idle_cp0_pc[id] &&
        c->gpr[31] == idle_cp0_ra[id] &&
        c->gpr[29] == idle_cp0_sp[id] &&
        csig == idle_cp0_gsig[id]) {
        if (++idle_cp0_streak[id] >= 16u) {
            idle_cp0_streak[id] = 0u;
            mips_idle_park(c, 2000u);
        }
    } else {
        idle_cp0_pc[id] = c->pc;
        idle_cp0_ra[id] = c->gpr[31];
        idle_cp0_sp[id] = c->gpr[29];
        idle_cp0_gsig[id] = csig;
        idle_cp0_streak[id] = 0u;
    }
}

static void mips_idle_observe(MIPS_CPU *c, uint32 span_insns)
{
    t_uint64 pc, h;
    uint32 i, pc_seen = 0u;

    if (!mips_idle_eligible(c)) {
        uint32 st = (uint32)c->cp0[CP0_STATUS];
        t_bool in_user = c->is_r3000 ? ((st & ST_R3K_KUC) != 0u)
                                     : ((st & ST_KSU_MASK) != 0u);
        if (in_user)
            c->idle_warm_cnt = 0u;
        mips_idle_reset(c);
        return;
    }
    if (c->idle_mmio_seq != c->idle_last_mmio_seq)
        mips_idle_reset(c);

    pc = c->is_r3000 ? (c->pc & 0xFFFFFFFFULL) : c->pc;
    h = mips_idle_state_hash(c);

    /* Fast re-entry after a no-op timer IRQ using the warm idle cache. */
    if (c->idle_warm_cnt > 0u && mips_idle_warm_match(c, pc, h)) {
        c->idle_match_insns += span_insns;
        if (c->idle_in_loop || c->idle_match_insns >= MIPS_IDLE_WARM_INSNS) {
            c->idle_in_loop = 1u;
            mips_idle_park(c, 8000u);
            return;
        }
    }

    /* Bounded (pc, architectural_state_hash) orbit handles both period-1 and
       multi-block periodic idle loops (e.g. NetBSD cpu_idle jalr/beq orbits)
       while rejecting progressing compute, user-mode, and MMIO loops. */
    for (i = 0u; i < (uint32)c->idle_set_cnt; i++) {
        if (c->idle_pcs[i] == pc) {
            if (c->idle_hashes[i] == h) {
                c->idle_match_insns += span_insns;
                if (c->idle_in_loop || c->idle_match_insns >= MIPS_IDLE_ENTER_INSNS) {
                    uint32 k;
                    c->idle_in_loop = 1u;
                    for (k = 0u; k < (uint32)c->idle_set_cnt && c->idle_warm_cnt < MIPS_IDLE_WARM_MAX; k++)
                        mips_idle_warm_record(c, c->idle_pcs[k], c->idle_hashes[k]);
                    mips_idle_park(c, 8000u);
                }
                return;
            }
            pc_seen++;
        }
    }

    if (pc_seen >= MIPS_IDLE_PC_HASH_MAX || c->idle_set_cnt >= MIPS_IDLE_SET_MAX) {
        mips_idle_reset(c);
        c->idle_warm_cnt = 0u;
        c->idle_pcs[0] = pc;
        c->idle_hashes[0] = h;
        c->idle_set_cnt = 1u;
    } else {
        c->idle_pcs[c->idle_set_cnt] = pc;
        c->idle_hashes[c->idle_set_cnt] = h;
        c->idle_set_cnt++;
    }
}

void mips_llsc_clear_pa(t_uint64 pa)
{
    uint32 i;
    t_uint64 line = pa & ~7ULL;
#if MIPS_HAS_PTHREAD
    if (atomic_load_explicit(&mips_ll_active_mask, memory_order_acquire) == 0ULL)
        return;
    pthread_mutex_lock(&mips_llsc_lock);
#endif
    for (i = 0; i < mips_ncpus && i < MIPS_MAX_CPUS; i++) {
        MIPS_CPU *tc = &mips_cpu[i];
        if (tc->ll_bit && (tc->ll_addr & ~7ULL) == line) {
            tc->ll_bit = FALSE;
#if MIPS_HAS_PTHREAD
            atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << i), memory_order_release);
#endif
        }
    }
#if MIPS_HAS_PTHREAD
    pthread_mutex_unlock(&mips_llsc_lock);
#endif
}

static t_bool mips_cfg_r3000 = MIPS_MACH_IS_R3000;
static t_bool mips_cfg_r10k  = MIPS_MACH_IS_R10K;
static t_bool mips_cfg_mips4 = MIPS_MACH_IS_MIPS4;
static uint32 mips_cfg_prid  = MIPS_MACH_PRID;
static uint32 mips_cfg_fir   = MIPS_MACH_FIR;

static t_stat cpu_ex(t_value *vptr, t_addr ea, UNIT *uptr, int32 sw);
static t_stat cpu_dep(t_value val, t_addr ea, UNIT *uptr, int32 sw);
static t_stat cpu_reset(DEVICE *dptr);
static t_stat cpu_set_size(UNIT *uptr, int32 val, CONST char *cptr, void *desc);

UNIT cpu_unit = { UDATA(NULL, UNIT_FIX + UNIT_BINK + UNIT_IDLE, MIPS_MACH_INITMEM) };

REG cpu_reg[] = {
    { HRDATAD(PC,       mips_cpu[0].pc,            64, "Program Counter") },
    { HRDATAD(R1,       mips_cpu[0].gpr[1],        64, "at") },
    { HRDATAD(R2,       mips_cpu[0].gpr[2],        64, "v0") },
    { HRDATAD(R3,       mips_cpu[0].gpr[3],        64, "v1") },
    { HRDATAD(R4,       mips_cpu[0].gpr[4],        64, "a0") },
    { HRDATAD(R5,       mips_cpu[0].gpr[5],        64, "a1") },
    { HRDATAD(R6,       mips_cpu[0].gpr[6],        64, "a2") },
    { HRDATAD(R7,       mips_cpu[0].gpr[7],        64, "a3") },
    { HRDATAD(R8,       mips_cpu[0].gpr[8],        64, "t0") },
    { HRDATAD(R9,       mips_cpu[0].gpr[9],        64, "t1") },
    { HRDATAD(R10,      mips_cpu[0].gpr[10],       64, "t2") },
    { HRDATAD(R11,      mips_cpu[0].gpr[11],       64, "t3") },
    { HRDATAD(R12,      mips_cpu[0].gpr[12],       64, "t4") },
    { HRDATAD(R13,      mips_cpu[0].gpr[13],       64, "t5") },
    { HRDATAD(R14,      mips_cpu[0].gpr[14],       64, "t6") },
    { HRDATAD(R15,      mips_cpu[0].gpr[15],       64, "t7") },
    { HRDATAD(R16,      mips_cpu[0].gpr[16],       64, "s0") },
    { HRDATAD(R17,      mips_cpu[0].gpr[17],       64, "s1") },
    { HRDATAD(R18,      mips_cpu[0].gpr[18],       64, "s2") },
    { HRDATAD(R19,      mips_cpu[0].gpr[19],       64, "s3") },
    { HRDATAD(R20,      mips_cpu[0].gpr[20],       64, "s4") },
    { HRDATAD(R21,      mips_cpu[0].gpr[21],       64, "s5") },
    { HRDATAD(R22,      mips_cpu[0].gpr[22],       64, "s6") },
    { HRDATAD(R23,      mips_cpu[0].gpr[23],       64, "s7") },
    { HRDATAD(R24,      mips_cpu[0].gpr[24],       64, "t8") },
    { HRDATAD(R25,      mips_cpu[0].gpr[25],       64, "t9") },
    { HRDATAD(R26,      mips_cpu[0].gpr[26],       64, "k0") },
    { HRDATAD(R27,      mips_cpu[0].gpr[27],       64, "k1") },
    { HRDATAD(R28,      mips_cpu[0].gpr[28],       64, "gp") },
    { HRDATAD(R29,      mips_cpu[0].gpr[29],       64, "sp") },
    { HRDATAD(R30,      mips_cpu[0].gpr[30],       64, "fp") },
    { HRDATAD(R31,      mips_cpu[0].gpr[31],       64, "ra") },
    { HRDATAD(HI,       mips_cpu[0].hi,            64, "Multiply/Divide High") },
    { HRDATAD(LO,       mips_cpu[0].lo,            64, "Multiply/Divide Low") },
    { HRDATAD(STATUS,   mips_cpu[0].cp0[CP0_STATUS],   64, "CP0 Status") },
    { HRDATAD(CAUSE,    mips_cpu[0].cp0[CP0_CAUSE],    64, "CP0 Cause") },
    { HRDATAD(EPC,      mips_cpu[0].cp0[CP0_EPC],      64, "CP0 EPC") },
    { HRDATAD(BADVADDR, mips_cpu[0].cp0[CP0_BADVADDR], 64, "CP0 BadVAddr") },
    { HRDATAD(COUNT,    mips_cpu[0].cp0[CP0_COUNT],    64, "CP0 Count") },
    { HRDATAD(COMPARE,  mips_cpu[0].cp0[CP0_COMPARE],  64, "CP0 Compare") },
    { HRDATAD(INDEX,    mips_cpu[0].cp0[CP0_INDEX],    64, "CP0 Index") },
    { HRDATAD(RANDOM,   mips_cpu[0].cp0[CP0_RANDOM],   64, "CP0 Random") },
    { HRDATAD(ENTRYHI,  mips_cpu[0].cp0[CP0_ENTRYHI],  64, "CP0 EntryHi") },
    { HRDATAD(ENTRYLO0, mips_cpu[0].cp0[CP0_ENTRYLO0], 64, "CP0 EntryLo0") },
    { HRDATAD(ENTRYLO1, mips_cpu[0].cp0[CP0_ENTRYLO1], 64, "CP0 EntryLo1") },
    { HRDATAD(PAGEMASK, mips_cpu[0].cp0[CP0_PAGEMASK], 64, "CP0 PageMask") },
    { HRDATAD(WIRED,    mips_cpu[0].cp0[CP0_WIRED],    64, "CP0 Wired") },
    { HRDATAD(CONFIG,   mips_cpu[0].cp0[CP0_CONFIG],   64, "CP0 Config") },
    { HRDATAD(PRID,     mips_cpu[0].cp0[CP0_PRID],     64, "CP0 PRId") },
    { HRDATAD(ERROREPC, mips_cpu[0].cp0[CP0_ERROREPC], 64, "CP0 ErrorEPC") },
    { HRDATAD(FCSR,     mips_cpu[0].fcsr,          32, "FPU Control/Status") },
    { DRDATAD(IDLEWAITS, mips_cpu[0].idle_waits,   64, "CPU idle wait count") },
    { DRDATAD(NCPUS,    mips_ncpus,                32, "Number of CPUs") },
    { DRDATAD(CURCPU,   mips_cur_cpu,              32, "Current active CPU") },
    { HRDATAD(CPU1_PC,  mips_cpu[1].pc,            64, "CPU1 Program Counter") },
    { HRDATAD(CPU2_PC,  mips_cpu[2].pc,            64, "CPU2 Program Counter") },
    { HRDATAD(CPU3_PC,  mips_cpu[3].pc,            64, "CPU3 Program Counter") },
    { FLDATAD(CPU1_ACT, mips_cpu[1].cpu_active,    0,  "CPU1 Active") },
    { FLDATAD(CPU2_ACT, mips_cpu[2].cpu_active,    0,  "CPU2 Active") },
    { FLDATAD(CPU3_ACT, mips_cpu[3].cpu_active,    0,  "CPU3 Active") },
    { NULL }
};

#if defined(MIPS_MACH_ISIS)
extern void kn5800_sync_cca(void);
#endif

static t_stat cpu_set_ncpus(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    if (val >= 1 && val <= MIPS_MAX_CPUS) {
        if (mips_ncpus != (uint32)val) {
            mips_smp_join_all();
            mips_ncpus = (uint32)val;
            mips_jit_invalidate_all();
        }
#if defined(MIPS_MACH_ISIS)
        kn5800_sync_cca();
#endif
    }
    return SCPE_OK;
}

#if defined(MIPS_MACH_IP22)
extern t_stat ip22_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat ip22_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
extern void ip22_cpu_config_init(MIPS_CPU *c);
#endif
#if defined(MIPS_MACH_IP27)
extern void ip27_cpu_config_init(MIPS_CPU *c);
#endif

static t_stat cpu_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    switch (val) {
    case 2000:
        mips_cfg_r3000 = TRUE;  mips_cfg_r10k = FALSE; mips_cfg_mips4 = FALSE;
        mips_cfg_prid = MIPS_PRID_R2000; mips_cfg_fir = MIPS_FIR_R2010; break;
    case 3000:
        mips_cfg_r3000 = TRUE;  mips_cfg_r10k = FALSE; mips_cfg_mips4 = FALSE;
        mips_cfg_prid = MIPS_PRID_R3000; mips_cfg_fir = MIPS_FIR_R3010; break;
    case 4000:
        mips_cfg_r3000 = FALSE; mips_cfg_r10k = FALSE; mips_cfg_mips4 = FALSE;
        mips_cfg_prid = MIPS_PRID_R4000; mips_cfg_fir = MIPS_FIR_R4400; break;
    case 4600:
        mips_cfg_r3000 = FALSE; mips_cfg_r10k = FALSE; mips_cfg_mips4 = FALSE;
        mips_cfg_prid = MIPS_PRID_R4600; mips_cfg_fir = MIPS_FIR_R4600; break;
    case 5000:
        mips_cfg_r3000 = FALSE; mips_cfg_r10k = FALSE; mips_cfg_mips4 = FALSE;
        mips_cfg_prid = MIPS_PRID_R5000; mips_cfg_fir = MIPS_FIR_R5000; break;
    case 10000:
        mips_cfg_r3000 = FALSE; mips_cfg_r10k = TRUE;  mips_cfg_mips4 = TRUE;
        mips_cfg_prid = MIPS_PRID_R10000; mips_cfg_fir = MIPS_FIR_R10000; break;
    case 12000:
        mips_cfg_r3000 = FALSE; mips_cfg_r10k = TRUE;  mips_cfg_mips4 = TRUE;
        mips_cfg_prid = MIPS_PRID_R12000; mips_cfg_fir = MIPS_FIR_R12000; break;
    case 4400:
    default:
        mips_cfg_r3000 = FALSE; mips_cfg_r10k = FALSE; mips_cfg_mips4 = FALSE;
        mips_cfg_prid = MIPS_PRID_R4400; mips_cfg_fir = MIPS_FIR_R4400; break;
    }
    return cpu_reset(&cpu_dev);
}

#if MIPS_HAS_ARM64_JIT
static t_bool mips_jit_runtime_en = TRUE;
#endif

static t_stat cpu_set_jit(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
#if MIPS_HAS_ARM64_JIT
    mips_jit_runtime_en = (val != 0);
    if (!mips_jit_runtime_en)
        mips_jit_invalidate_all();
    return SCPE_OK;
#else
    return (val == 0) ? SCPE_OK : SCPE_NOFNC;
#endif
}

static t_stat cpu_show_jit(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
#if MIPS_HAS_ARM64_JIT
    fprintf(st, "%s", mips_jit_runtime_en ? "JIT" : "NOJIT");
#else
    fprintf(st, "NOJIT (disabled at build)");
#endif
    return SCPE_OK;
}

static t_stat cpu_show_cfg(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "ncpus=%u, %uMB RAM, %s (PRId=0x%08X)",
            mips_ncpus, (uint32)(cpu_unit.capac >> 20),
            mips_cfg_r3000 ? "MIPS-I" : (mips_cfg_mips4 ? "MIPS-IV" : "MIPS-III"), mips_cfg_prid);
#if MIPS_HAS_ARM64_JIT
    {
        t_uint64 bc, be, ie, inv, used, resets;
        mips_jit_stats(&bc, &be, &ie, &inv, &used, &resets);
        fprintf(st, ", ARM64-JIT(%s, compiled=%llu, exec=%llu, insns=%llu, inval=%llu, arena_used=%llu, arena_resets=%llu)",
                mips_jit_runtime_en ? "ON" : "OFF",
                (unsigned long long)bc, (unsigned long long)be,
                (unsigned long long)ie, (unsigned long long)inv,
                (unsigned long long)used, (unsigned long long)resets);
    }
#endif
    return SCPE_OK;
}

static const char *cpu_description(DEVICE *dptr)
{
    (void)dptr;
    return MIPS_MACH_CPU_DESC;
}

static MTAB cpu_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, MIPS_MACH_BANNER, NULL, NULL, NULL, NULL, "Display system model" },
    { MTAB_XTD|MTAB_VDV, 0, MIPS_MACH_CPU_BANNER, NULL, NULL, NULL, NULL, "Display CPU/FPU model" },
    { MTAB_XTD|MTAB_VDV, 0, "CFG", NULL, NULL, &cpu_show_cfg, NULL, "Display CPU count and RAM size" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "1CPU", &cpu_set_ncpus, NULL, NULL, "Configure 1 CPU" },
    { MTAB_XTD|MTAB_VDV, 2, NULL, "2CPU", &cpu_set_ncpus, NULL, NULL, "Configure 2 CPUs" },
    { MTAB_XTD|MTAB_VDV, 3, NULL, "3CPU", &cpu_set_ncpus, NULL, NULL, "Configure 3 CPUs" },
    { MTAB_XTD|MTAB_VDV, 4, NULL, "4CPU", &cpu_set_ncpus, NULL, NULL, "Configure 4 CPUs" },
    { MTAB_XTD|MTAB_VDV, 2000, NULL, "R2000", &cpu_set_model, NULL, NULL, "Select MIPS-I R2000 CPU" },
    { MTAB_XTD|MTAB_VDV, 3000, NULL, "R3000", &cpu_set_model, NULL, NULL, "Select MIPS-I R3000 CPU" },
    { MTAB_XTD|MTAB_VDV, 4000, NULL, "R4000", &cpu_set_model, NULL, NULL, "Select MIPS-III R4000 CPU" },
    { MTAB_XTD|MTAB_VDV, 4400, NULL, "R4400", &cpu_set_model, NULL, NULL, "Select MIPS-III R4400 CPU" },
    { MTAB_XTD|MTAB_VDV, 4600, NULL, "R4600", &cpu_set_model, NULL, NULL, "Select MIPS-III R4600 CPU" },
    { MTAB_XTD|MTAB_VDV, 5000, NULL, "R5000", &cpu_set_model, NULL, NULL, "Select MIPS-III R5000 CPU" },
    { MTAB_XTD|MTAB_VDV, 10000, NULL, "R10000", &cpu_set_model, NULL, NULL, "Select MIPS-IV R10000 CPU" },
    { MTAB_XTD|MTAB_VDV, 12000, NULL, "R12000", &cpu_set_model, NULL, NULL, "Select MIPS-IV R12000 CPU" },
#if defined(MIPS_MACH_IP22)
    { MTAB_XTD|MTAB_VDV, 0, "MODEL", NULL, NULL, &ip22_show_model, NULL, "Display SGI IP22/IP24 model" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "INDY-R4400",       &ip22_set_model, NULL, NULL, "SGI Indy R4400SC 200MHz (IP24)" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "INDY-R4600",       &ip22_set_model, NULL, NULL, "SGI Indy R4600SC 133MHz (IP24)" },
    { MTAB_XTD|MTAB_VDV, 2, NULL, "INDY-R5000",       &ip22_set_model, NULL, NULL, "SGI Indy R5000SC 180MHz (IP24)" },
    { MTAB_XTD|MTAB_VDV, 3, NULL, "INDY-R4000",       &ip22_set_model, NULL, NULL, "SGI Indy R4000SC 100MHz (IP24)" },
    { MTAB_XTD|MTAB_VDV, 4, NULL, "INDIGO2-R4400",    &ip22_set_model, NULL, NULL, "SGI Indigo2 R4400SC 250MHz (IP22)" },
    { MTAB_XTD|MTAB_VDV, 5, NULL, "INDIGO2-R4000",    &ip22_set_model, NULL, NULL, "SGI Indigo2 R4000SC 100MHz (IP22)" },
    { MTAB_XTD|MTAB_VDV, 6, NULL, "CHALLENGES-R4400", &ip22_set_model, NULL, NULL, "SGI Challenge S R4400SC 200MHz (IP24)" },
    { MTAB_XTD|MTAB_VDV, 7, NULL, "CHALLENGES-R4600", &ip22_set_model, NULL, NULL, "SGI Challenge S R4600SC 133MHz (IP24)" },
    { MTAB_XTD|MTAB_VDV, 8, NULL, "CHALLENGES-R5000", &ip22_set_model, NULL, NULL, "SGI Challenge S R5000SC 180MHz (IP24)" },
#endif
    { MTAB_XTD|MTAB_VDV, 0, "IDLE", "IDLE", &sim_set_idle, &sim_show_idle },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOIDLE", &sim_clr_idle, NULL },
    { MTAB_XTD|MTAB_VDV, 1, "JIT", "JIT", &cpu_set_jit, &cpu_show_jit, NULL, "Enable ARM64 JIT" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOJIT", &cpu_set_jit, NULL, NULL, "Disable ARM64 JIT (interpreter only)" },
    { MTAB_XTD|MTAB_VDV, 16u*1024u*1024u,  NULL, "16M",  &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 24u*1024u*1024u,  NULL, "24M",  &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 32u*1024u*1024u,  NULL, "32M",  &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 40u*1024u*1024u,  NULL, "40M",  &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 64u*1024u*1024u,  NULL, "64M",  &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 128u*1024u*1024u, NULL, "128M", &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 256u*1024u*1024u, NULL, "256M", &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 384u*1024u*1024u, NULL, "384M", &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 480u*1024u*1024u, NULL, "480M", &cpu_set_size, NULL },
    { MTAB_XTD|MTAB_VDV, 512u*1024u*1024u, NULL, "512M", &cpu_set_size, NULL },
    { 0 }
};

static DEBTAB cpu_deb[] = {
    { "CPU", DBG_CPU, "CPU instruction trace" },
    { "EXC", DBG_EXC, "Exceptions and traps" },
    { "TLB", DBG_TLB, "TLB refills and writes" },
    { "FPU", DBG_FPU, "Floating-point operations" },
    { "IO",  DBG_IO,  "Physical I/O accesses" },
    { "IRQ", DBG_IRQ, "Interrupt delivery" },
    { NULL, 0 }
};

DEVICE cpu_dev = {
    "CPU", &cpu_unit, cpu_reg, cpu_mod,
    1, 16, 32, 4, 16, 32,
    &cpu_ex, &cpu_dep, &cpu_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, cpu_deb,
    NULL, NULL, NULL, NULL, NULL, &cpu_description
};

static t_stat cpu_set_size(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    if ((uint32)val > MIPS_MACH_MAXMEM)
        return SCPE_ARG;
    uptr->capac = (t_addr)val;
    return SCPE_OK;
}

void mips_irq_set(uint32 cpu_id, uint32 ip_bit)
{
    if (cpu_id < MIPS_MAX_CPUS) {
        uint32 masked = ip_bit & CAUSE_IP_MASK;
        t_bool newly_set = FALSE;
#if MIPS_HAS_PTHREAD
        if (mips_ncpus > 1u) {
            uint32 prev = atomic_fetch_or_explicit(&mips_cpu[cpu_id].ext_irq_mask, masked, memory_order_release);
            newly_set = ((prev & masked) != masked);
        } else
#endif
        {
            uint32 prev = mips_cpu[cpu_id].hw_irq;
            mips_cpu[cpu_id].hw_irq |= ip_bit;
            mips_cpu[cpu_id].cp0[CP0_CAUSE] |= masked;
            newly_set = ((prev & ip_bit) != ip_bit);
        }
        if (newly_set)
            mips_idle_wake();
    }
}

void mips_irq_clr(uint32 cpu_id, uint32 ip_bit)
{
    if (cpu_id < MIPS_MAX_CPUS) {
        uint32 masked = ip_bit & CAUSE_IP_MASK;
#if MIPS_HAS_PTHREAD
        if (mips_ncpus > 1u) {
            atomic_fetch_and_explicit(&mips_cpu[cpu_id].ext_irq_mask, ~masked, memory_order_release);
        } else
#endif
        {
            mips_cpu[cpu_id].hw_irq &= ~ip_bit;
            mips_cpu[cpu_id].cp0[CP0_CAUSE] &= ~masked;
        }
    }
}

static t_stat mips_cpu_run_loop(MIPS_CPU *c, t_bool is_secondary);

#if MIPS_HAS_PTHREAD
static void *mips_vcpu_thread_main(void *arg)
{
    uint32 cpu_id = (uint32)(uintptr_t)arg;
    MIPS_CPU *c = &mips_cpu[cpu_id];
    t_stat st;
    mips_tls_cpu_id = cpu_id;
    st = mips_cpu_run_loop(c, TRUE);
    if (st == STOP_HALT)
        c->cpu_active = FALSE;
    return NULL;
}

static void mips_smp_pause_all(void)
{
    uint32 i;
    pthread_t to_join[MIPS_MAX_CPUS];
    t_bool have_join[MIPS_MAX_CPUS];
    memset(have_join, 0, sizeof(have_join));

    pthread_mutex_lock(&mips_smp_ctl_lock);
    for (i = 1; i < MIPS_MAX_CPUS; i++) {
        if (mips_vcpu_thread_live[i]) {
            atomic_store_explicit(&mips_vcpu_stop_req[i], 1u, memory_order_release);
            to_join[i] = mips_vcpu_thread[i];
            mips_vcpu_thread_live[i] = FALSE;
            have_join[i] = TRUE;
        }
    }
    pthread_mutex_unlock(&mips_smp_ctl_lock);

    mips_idle_wake();

    for (i = 1; i < MIPS_MAX_CPUS; i++) {
        if (have_join[i]) {
            pthread_join(to_join[i], NULL);
            if (mips_cpu[i].cpu_active)
                mips_vcpu_paused[i] = TRUE;
        }
    }
    mips_event_drain_cpu0(FALSE);
}

static void mips_smp_resume_all(void)
{
    uint32 i;
    pthread_mutex_lock(&mips_smp_ctl_lock);
    for (i = 1; i < mips_ncpus && i < MIPS_MAX_CPUS; i++) {
        if (mips_vcpu_paused[i] && mips_cpu[i].cpu_active && !mips_vcpu_thread_live[i]) {
            mips_vcpu_paused[i] = FALSE;
            atomic_store_explicit(&mips_vcpu_stop_req[i], 0u, memory_order_release);
            if (pthread_create(&mips_vcpu_thread[i], NULL,
                               mips_vcpu_thread_main, (void *)(uintptr_t)i) == 0) {
                mips_vcpu_thread_live[i] = TRUE;
            }
        }
    }
    pthread_mutex_unlock(&mips_smp_ctl_lock);
}
#endif

void mips_smp_join_all(void)
{
#if MIPS_HAS_PTHREAD
    uint32 i;
    pthread_t to_join[MIPS_MAX_CPUS];
    t_bool have_join[MIPS_MAX_CPUS];
    memset(have_join, 0, sizeof(have_join));

    pthread_mutex_lock(&mips_smp_ctl_lock);
    for (i = 1; i < MIPS_MAX_CPUS; i++) {
        mips_vcpu_paused[i] = FALSE;
        if (mips_vcpu_thread_live[i]) {
            atomic_store_explicit(&mips_vcpu_stop_req[i], 1u, memory_order_release);
            mips_cpu[i].cpu_active = FALSE;
            to_join[i] = mips_vcpu_thread[i];
            mips_vcpu_thread_live[i] = FALSE;
            have_join[i] = TRUE;
        } else {
            mips_cpu[i].cpu_active = FALSE;
        }
    }
    pthread_mutex_unlock(&mips_smp_ctl_lock);

    mips_idle_wake();

    for (i = 1; i < MIPS_MAX_CPUS; i++) {
        if (have_join[i])
            pthread_join(to_join[i], NULL);
    }
#endif
}

void mips_smp_start_cpu(uint32 cpu_id, t_uint64 start_pc)
{
    MIPS_CPU *c;
    uint8 *ram_base;
    t_uint64 ram_phys;
    t_addr ram_sz;
    t_bool is_r3k;
    t_uint64 prid, cfg;
    uint32 fir;
    struct MIPS_JIT_STATE *saved_jit;

    if (cpu_id == 0 || cpu_id >= mips_ncpus || cpu_id >= MIPS_MAX_CPUS)
        return;

#if MIPS_HAS_PTHREAD
    /* Join any prior thread for this vCPU before resetting its state */
    {
        pthread_t old_th;
        t_bool need_join = FALSE;
        pthread_mutex_lock(&mips_smp_ctl_lock);
        if (mips_vcpu_thread_live[cpu_id]) {
            atomic_store_explicit(&mips_vcpu_stop_req[cpu_id], 1u, memory_order_release);
            mips_cpu[cpu_id].cpu_active = FALSE;
            old_th = mips_vcpu_thread[cpu_id];
            mips_vcpu_thread_live[cpu_id] = FALSE;
            need_join = TRUE;
        }
        pthread_mutex_unlock(&mips_smp_ctl_lock);
        if (need_join) {
            mips_idle_wake();
            pthread_join(old_th, NULL);
        }
    }
#endif

    c = &mips_cpu[cpu_id];
    ram_base = c->ram_host_base;
    ram_phys = c->ram_phys_base;
    ram_sz = c->ram_size_bytes;
    is_r3k = c->is_r3000;
    prid = c->cp0[CP0_PRID];
    cfg = c->cp0[CP0_CONFIG];
    fir = c->fir;
    saved_jit = c->jit;

    {
        t_bool is_r10k_saved = c->is_r10k;
        t_bool is_mips4_saved = c->is_mips4;
        memset(c, 0, sizeof(*c));
        c->cpu_id = cpu_id;
        c->jit = saved_jit;
        c->ram_host_base = ram_base;
        c->ram_phys_base = ram_phys;
        c->ram_size_bytes = ram_sz;
        c->is_r3000 = is_r3k;
        c->is_r10k = is_r10k_saved;
        c->is_mips4 = is_mips4_saved;
        c->pc = start_pc;
        c->cp0[CP0_STATUS] = 0;
        c->cp0[CP0_PRID] = prid;
        c->cp0[CP0_CONFIG] = cfg;
        c->cp0[CP0_RANDOM] = is_r3k ? (63ULL << 8)
                           : ((is_r10k_saved ? MIPS_R10K_TLB_ENTRIES : MIPS_R4400_TLB_ENTRIES) - 1);
    }
    c->fir = fir;
    c->cpu_active = TRUE;
    mips_tlb_reset(c);

#if MIPS_HAS_PTHREAD
    pthread_mutex_lock(&mips_smp_ctl_lock);
    mips_vcpu_paused[cpu_id] = FALSE;
    atomic_store_explicit(&mips_vcpu_stop_req[cpu_id], 0u, memory_order_release);
    if (pthread_create(&mips_vcpu_thread[cpu_id], NULL,
                       mips_vcpu_thread_main, (void *)(uintptr_t)cpu_id) == 0) {
        mips_vcpu_thread_live[cpu_id] = TRUE;
    }
    pthread_mutex_unlock(&mips_smp_ctl_lock);
#endif
}

void mips_smp_stop_cpu(uint32 cpu_id)
{
    if (cpu_id < MIPS_MAX_CPUS) {
#if MIPS_HAS_PTHREAD
        pthread_t old_th;
        t_bool need_join = FALSE;
        pthread_mutex_lock(&mips_smp_ctl_lock);
        mips_vcpu_paused[cpu_id] = FALSE;
        atomic_store_explicit(&mips_vcpu_stop_req[cpu_id], 1u, memory_order_release);
        mips_cpu[cpu_id].cpu_active = FALSE;
        mips_cpu[cpu_id].halted = FALSE;
        if (cpu_id > 0 && mips_vcpu_thread_live[cpu_id]) {
            old_th = mips_vcpu_thread[cpu_id];
            mips_vcpu_thread_live[cpu_id] = FALSE;
            need_join = TRUE;
        }
        pthread_mutex_unlock(&mips_smp_ctl_lock);
        mips_idle_wake();
        if (need_join)
            pthread_join(old_th, NULL);
        atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << cpu_id), memory_order_release);
#else
        mips_cpu[cpu_id].cpu_active = FALSE;
        mips_cpu[cpu_id].halted = FALSE;
        mips_idle_wake();
#endif
    }
}

void mips_exception(MIPS_CPU *c, uint32 exc_code, t_uint64 badva,
                    t_bool tlb_refill, t_bool xtlb, uint32 ce)
{
    c->idle_mmio_seq++;
    if (exc_code != EXC_INT)
        c->idle_warm_cnt = 0u;
    if (c->cpu_id < MIPS_MAX_CPUS)
        idle_cp0_streak[c->cpu_id] = 0u;
    if (c->is_r3000) {
        uint32 st = (uint32)c->cp0[CP0_STATUS];
        t_uint64 vec_base = (st & ST_BEV) ? 0xFFFFFFFFBFC00100ULL : 0xFFFFFFFF80000000ULL;
        t_uint64 offset = tlb_refill ? 0x00ULL : 0x80ULL;
        if (c->in_delay_slot) {
            c->cp0[CP0_EPC] = c->pc - 4;
            c->cp0[CP0_CAUSE] |= CAUSE_BD;
        } else {
            c->cp0[CP0_EPC] = c->pc;
            c->cp0[CP0_CAUSE] &= ~CAUSE_BD;
        }
        c->in_delay_slot = FALSE;
        c->nullify_delay = FALSE;
        c->cp0[CP0_CAUSE] = (c->cp0[CP0_CAUSE] & ~(CAUSE_EXC_MASK | CAUSE_CE_MASK)) |
                            ((exc_code & 0x1Fu) << CAUSE_EXC_SHIFT) |
                            ((ce & 3u) << CAUSE_CE_SHIFT);
        c->cp0[CP0_STATUS] = (st & ~0x3Fu) | ((st & 0x0Fu) << 2);
        c->ifetch_page.valid = FALSE;
        if (exc_code == EXC_MOD || exc_code == EXC_TLBL || exc_code == EXC_TLBS ||
            exc_code == EXC_ADEL || exc_code == EXC_ADES) {
            c->cp0[CP0_BADVADDR] = badva;
            if (exc_code == EXC_MOD || exc_code == EXC_TLBL || exc_code == EXC_TLBS) {
                c->cp0[CP0_ENTRYHI] = (badva & 0xFFFFF000ULL) | (c->cp0[CP0_ENTRYHI] & 0xFC0ULL);
                c->cp0[CP0_CONTEXT] = (c->cp0[CP0_CONTEXT] & 0xFFE00000ULL) |
                                      ((badva >> 10) & 0x001FFFFCULL);
            }
        }
        c->pc = vec_base + offset;
        return;
    }
    t_bool prev_exl = (c->cp0[CP0_STATUS] & ST_EXL) != 0;
    t_uint64 vec_base = (c->cp0[CP0_STATUS] & ST_BEV) ?
                        0xFFFFFFFFBFC00200ULL : 0xFFFFFFFF80000000ULL;
    t_uint64 offset = 0x180ULL;

    if ((cpu_dev.dctrl & DBG_EXC) &&
        ((exc_code != EXC_INT && exc_code != EXC_TLBL &&
          exc_code != EXC_TLBS && exc_code != EXC_MOD) ||
         (cpu_dev.dctrl & DBG_TLB))) {
        sim_debug(DBG_EXC, &cpu_dev,
                  "EXC code=%u pc=0x%08X badva=0x%08X st=0x%08X exl=%u\n",
                  exc_code, (uint32)c->pc, (uint32)badva,
                  (uint32)c->cp0[CP0_STATUS], (uint32)prev_exl);
    }

    if (!prev_exl) {
        if (c->in_delay_slot) {
            c->cp0[CP0_EPC] = c->pc - 4;
            c->cp0[CP0_CAUSE] |= CAUSE_BD;
        } else {
            c->cp0[CP0_EPC] = c->pc;
            c->cp0[CP0_CAUSE] &= ~CAUSE_BD;
        }
    }

    c->in_delay_slot = FALSE;
    c->nullify_delay = FALSE;

    c->cp0[CP0_CAUSE] = (c->cp0[CP0_CAUSE] & ~(CAUSE_EXC_MASK | CAUSE_CE_MASK)) |
                        ((exc_code & 0x1Fu) << CAUSE_EXC_SHIFT) |
                        ((ce & 3u) << CAUSE_CE_SHIFT);
    c->cp0[CP0_STATUS] |= ST_EXL;
    c->ifetch_page.valid = FALSE;

    if (exc_code == EXC_MOD || exc_code == EXC_TLBL || exc_code == EXC_TLBS ||
        exc_code == EXC_ADEL || exc_code == EXC_ADES) {
        c->cp0[CP0_BADVADDR] = badva;
        if (exc_code == EXC_MOD || exc_code == EXC_TLBL || exc_code == EXC_TLBS) {
            c->cp0[CP0_ENTRYHI] = (badva & 0xC00000FFFFFFE000ULL) |
                                  (c->cp0[CP0_ENTRYHI] & 0xFFULL);
            c->cp0[CP0_CONTEXT] = (c->cp0[CP0_CONTEXT] & 0xFFFFFFFFFF800000ULL) |
                                  ((badva >> 9) & 0x007FFFF0ULL);
            c->cp0[CP0_XCONTEXT] = (c->cp0[CP0_XCONTEXT] & 0xFFFFFFFE00000000ULL) |
                                   ((badva >> 31) & 0x180000000ULL) |
                                   ((badva >> 9) & 0x7FFFFFF0ULL);
        }
    }

    if (tlb_refill && !prev_exl)
        offset = xtlb ? 0x080ULL : 0x000ULL;

    c->pc = vec_base + offset;
}

static t_bool cp0_priv_ok(MIPS_CPU *c)
{
    uint32 st = (uint32)c->cp0[CP0_STATUS];
    if (c->is_r3000) {
        if (!(st & ST_R3K_KUC) || (st & ST_CU0))
            return TRUE;
        mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 0);
        return FALSE;
    }
    if ((st & (ST_EXL | ST_ERL)) || ((st & ST_KSU_MASK) == 0) || (st & ST_CU0))
        return TRUE;
    mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 0);
    return FALSE;
}

void mips_ifetch_invalidate_all(void)
{
    uint32 i;
    for (i = 0; i < MIPS_MAX_CPUS; i++)
        mips_cpu[i].ifetch_page.valid = FALSE;
    mips_jit_invalidate_all();
}

void mips_ifetch_invalidate_phys(t_uint64 pa, t_uint64 len)
{
    uint32 i;
    t_uint64 first_page, last_page;
    if (len == 0)
        return;
    first_page = pa & ~0xFFFULL;
    last_page = (pa + len - 1ULL) & ~0xFFFULL;
    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_IFETCH_PAGE *ip = &mips_cpu[i].ifetch_page;
        if (ip->valid && ip->ppage_base >= first_page && ip->ppage_base <= last_page)
            ip->valid = FALSE;
        mips_cpu[i].idle_mmio_seq++;
    }
    mips_jit_invalidate_phys(pa, len);
}

static inline void ifetch_check_store_pa(MIPS_CPU *c, t_uint64 pa, uint32 width)
{
    t_uint64 p0 = pa & ~0xFFFULL;
    t_uint64 p1 = (pa + width - 1u) & ~0xFFFULL;
    if (c->ifetch_page.valid &&
        (c->ifetch_page.ppage_base == p0 || c->ifetch_page.ppage_base == p1))
        c->ifetch_page.valid = FALSE;
    if (mips_ncpus > 1u)
        mips_ifetch_invalidate_phys(pa, width);
    else
        mips_jit_invalidate_phys(pa, width);
}

void mips_board_ram_set(uint8 *host_base, t_uint64 phys_base, t_addr size_bytes)
{
    uint32 i;
    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_CPU *c = &mips_cpu[i];
        if (c->ram_host_base != host_base ||
            c->ram_phys_base != phys_base ||
            c->ram_size_bytes != size_bytes) {
            c->ram_host_base = host_base;
            c->ram_phys_base = phys_base;
            c->ram_size_bytes = size_bytes;
            mips_utlb_invalidate(c);
        }
    }
}

static inline t_bool pa_in_ram(const MIPS_CPU *c, t_uint64 pa, uint32 width, uint8 **host_out)
{
    if (c->ram_host_base != NULL && pa >= c->ram_phys_base) {
        t_uint64 off = pa - c->ram_phys_base;
        if (off + width <= (t_uint64)c->ram_size_bytes) {
            *host_out = c->ram_host_base + off;
            return TRUE;
        }
    }
    return FALSE;
}

static inline uint16 utlb_ctx(const MIPS_CPU *c)
{
    uint32 st = (uint32)c->cp0[CP0_STATUS];
    if (c->is_r3000) {
        uint32 kuc = (st & ST_R3K_KUC) ? 0x100u : 0u;
        uint32 pid = ((uint32)c->cp0[CP0_ENTRYHI] >> 6) & 0x3Fu;
        return (uint16)(kuc | pid);
    } else {
        uint32 ksu = (st & (ST_EXL | ST_ERL)) ? KSU_K : ((st >> ST_KSU_SHIFT) & 3u);
        uint32 asid = (uint32)(c->cp0[CP0_ENTRYHI] & 0xFFu);
        uint32 erl = (st & ST_ERL) ? 0x400u : 0u;
        uint32 x64 = (st & (ST_KX | ST_SX | ST_UX)) << 6; /* bits 11..13 */
        return (uint16)(x64 | erl | (ksu << 8) | asid);
    }
}

/* Mode-only JIT context (excludes ASID/PID so KSEG & shared libs share slots). */
static inline uint16 jit_mode_ctx(const MIPS_CPU *c)
{
    uint32 st = (uint32)c->cp0[CP0_STATUS];
    if (c->is_r3000) {
        return (uint16)(0x8000u | ((st & ST_R3K_KUC) ? 0x100u : 0u));
    } else {
        uint32 ksu = (st & (ST_EXL | ST_ERL)) ? KSU_K : ((st >> ST_KSU_SHIFT) & 3u);
        uint32 erl = (st & ST_ERL) ? 0x400u : 0u;
        uint32 x64 = (st & (ST_KX | ST_SX | ST_UX)) << 6; /* bits 11..13 */
        return (uint16)(x64 | erl | (ksu << 8));
    }
}

static inline void ifetch_page_populate(MIPS_CPU *c, t_uint64 pc, t_uint64 pa)
{
    t_uint64 ppage = pa & ~0xFFFULL;
    uint8 *hpage = NULL;
    if (pa_in_ram(c, ppage, 0x1000u, &hpage)) {
        c->ifetch_page.vpage_base = c->is_r3000
            ? (t_uint64)((uint32)pc & 0xFFFFF000u)
            : (pc & ~0xFFFULL);
        c->ifetch_page.ppage_base = ppage;
        c->ifetch_page.host_page = hpage;
        c->ifetch_page.gen = c->utlb_igen;
        c->ifetch_page.asid_ctx = utlb_ctx(c);
        c->ifetch_page.valid = TRUE;
    } else {
        c->ifetch_page.valid = FALSE;
    }
}

static inline uint32 ram_read32(const uint8 *p)
{
#if defined(MIPS_BIG_ENDIAN)
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
           ((uint32)p[2] << 8) | (uint32)p[3];
#else
    uint32 v;
    memcpy(&v, p, 4);
    return v;
#endif
}

static inline t_uint64 ram_read_w(const uint8 *p, uint32 width)
{
#if defined(MIPS_BIG_ENDIAN)
    t_uint64 v = 0;
    uint32 i;
    for (i = 0; i < width; i++)
        v = (v << 8) | p[i];
    return v;
#else
    t_uint64 v = 0;
    memcpy(&v, p, width);
    return v;
#endif
}

static inline void ram_write_w(uint8 *p, uint32 width, t_uint64 val)
{
#if defined(MIPS_BIG_ENDIAN)
    uint32 i;
    for (i = 0; i < width; i++)
        p[i] = (uint8)(val >> ((width - 1u - i) * 8u));
#else
    memcpy(p, &val, width);
#endif
}

static inline t_bool va_is_kseg01_kernel(const MIPS_CPU *c, t_uint64 va, t_uint64 *pa_out)
{
    uint32 st = (uint32)c->cp0[CP0_STATUS];
    if (c->is_r3000) {
        uint32 va32 = (uint32)va;
        if ((st & ST_R3K_KUC) == 0 && va32 >= 0x80000000u && va32 < 0xC0000000u) {
            *pa_out = (t_uint64)(va32 & 0x1FFFFFFFu);
            return TRUE;
        }
        return FALSE;
    }
    if (((st & (ST_EXL | ST_ERL)) || ((st & ST_KSU_MASK) == 0)) &&
        ((va >> 30) == 0x3FFFFFFFEULL)) {
        *pa_out = va & 0x1FFFFFFFULL;
        return TRUE;
    }
    return FALSE;
}

/* utlb_ctx() and jit_mode_ctx() defined above */

static t_bool mem_read_v(MIPS_CPU *c, t_uint64 va, uint32 width, t_uint64 *val)
{
    t_uint64 pa;
    uint32 exc;
    t_bool refill, xtlb;
    if (width > 1 && (va & (width - 1))) {
        mips_exception(c, EXC_ADEL, va, FALSE, FALSE, 0);
        return FALSE;
    }
    if (va_is_kseg01_kernel(c, va, &pa)) {
        uint8 *hp = NULL;
        if (!(c->is_r3000 && (c->cp0[CP0_STATUS] & ST_R3K_ISC)) &&
            pa_in_ram(c, pa, width, &hp)) {
            *val = ram_read_w(hp, width);
            return TRUE;
        }
    } else {
        t_uint64 va_page = c->is_r3000 ? (t_uint64)((uint32)va & 0xFFFFF000u) : (va & ~0xFFFULL);
        uint32 uidx = (uint32)((va_page >> 12) & MIPS_UTLB_MASK);
        uint16 ctx = utlb_ctx(c);
        MIPS_UTLB_ENTRY *e = &c->utlb_read[uidx];
        if (e->gen == c->utlb_dgen && e->vpn_tag == va_page &&
            e->asid_ctx == ctx && e->host_page != NULL) {
            *val = ram_read_w(e->host_page + (va & 0xFFFu), width);
            return TRUE;
        }
    }
    if (!mips_vtop(c, va, ACC_LOAD, &pa, &exc, &refill, &xtlb)) {
        mips_exception(c, exc, va, refill, xtlb, 0);
        return FALSE;
    }
    if (c->is_r3000 && (c->cp0[CP0_STATUS] & ST_R3K_ISC) &&
        (uint32)va >= 0x80000000u && (uint32)va < 0xA0000000u) {
        t_bool swc = (c->cp0[CP0_STATUS] & ST_R3K_SWC) != 0;
        const uint8 *cache = swc ? c->r3k_icache : c->r3k_dcache;
        const uint32 *tags = swc ? c->r3k_itag : c->r3k_dtag;
        uint32 off = (uint32)(pa & 0xFFFFu);
        uint32 want = ((uint32)pa & 0xFFFF0000u) | 1u;
        t_uint64 v = 0;
#if defined(MIPS_BIG_ENDIAN)
        for (uint32 b = 0; b < width; b++)
            v = (v << 8) | cache[off + b];
#else
        memcpy(&v, cache + off, width);
#endif
        *val = v;
        if (tags[off >> 2] == want)
            c->cp0[CP0_STATUS] &= ~(t_uint64)ST_R3K_CM;
        else
            c->cp0[CP0_STATUS] |= ST_R3K_CM;
        return TRUE;
    }
    {
        uint8 *hp = NULL;
        if (pa_in_ram(c, pa, width, &hp)) {
            t_uint64 phys_page = pa & ~0xFFFULL;
            uint8 *hpage = NULL;
            if (pa_in_ram(c, phys_page, 0x1000u, &hpage) &&
                !(!c->is_r3000 && (c->cp0[CP0_STATUS] & ST_ERL)) &&
                !mips_jit_page_has_code(c, phys_page)) {
                t_uint64 va_page = c->is_r3000 ? (t_uint64)((uint32)va & 0xFFFFF000u) : (va & ~0xFFFULL);
                MIPS_UTLB_ENTRY *e = &c->utlb_read[(uint32)((va_page >> 12) & MIPS_UTLB_MASK)];
                e->vpn_tag = va_page;
                e->phys_page = phys_page;
                e->host_page = hpage;
                e->asid_ctx = utlb_ctx(c);
                e->gen = c->utlb_dgen;
            }
            *val = ram_read_w(hp, width);
            return TRUE;
        }
    }
    c->idle_mmio_seq++;
    c->idle_warm_cnt = 0u;
    if (!mips_phys_read(pa, width, val)) {
        mips_exception(c, EXC_DBE, va, FALSE, FALSE, 0);
        return FALSE;
    }
    return TRUE;
}

static inline void llsc_note_store_pa(MIPS_CPU *c, t_uint64 pa)
{
    if (mips_ncpus > 1u) {
#if MIPS_HAS_PTHREAD
        /* Full StoreLoad barrier: pair with LL/LLD seq_cst mask set before load */
        atomic_thread_fence(memory_order_seq_cst);
#endif
        mips_llsc_clear_pa(pa);
    } else if (c->ll_bit && (pa & ~7ULL) == (c->ll_addr & ~7ULL)) {
        c->ll_bit = FALSE;
    }
}

static t_bool mem_write_v(MIPS_CPU *c, t_uint64 va, uint32 width, t_uint64 val)
{
    t_uint64 pa;
    uint32 exc;
    t_bool refill, xtlb;
    if (width > 1 && (va & (width - 1))) {
        mips_exception(c, EXC_ADES, va, FALSE, FALSE, 0);
        return FALSE;
    }
    if (va_is_kseg01_kernel(c, va, &pa)) {
        uint8 *hp = NULL;
        if (!(c->is_r3000 && (c->cp0[CP0_STATUS] & ST_R3K_ISC)) &&
            pa_in_ram(c, pa, width, &hp)) {
            ram_write_w(hp, width, val);
            ifetch_check_store_pa(c, pa, width);
            llsc_note_store_pa(c, pa);
            return TRUE;
        }
    } else {
        t_uint64 va_page = c->is_r3000 ? (t_uint64)((uint32)va & 0xFFFFF000u) : (va & ~0xFFFULL);
        uint32 uidx = (uint32)((va_page >> 12) & MIPS_UTLB_MASK);
        uint16 ctx = utlb_ctx(c);
        MIPS_UTLB_ENTRY *e = &c->utlb_write[uidx];
        if (e->gen == c->utlb_dgen && e->vpn_tag == va_page &&
            e->asid_ctx == ctx && e->host_page != NULL) {
            uint32 off = (uint32)(va & 0xFFFu);
            ram_write_w(e->host_page + off, width, val);
            ifetch_check_store_pa(c, e->phys_page + off, width);
            llsc_note_store_pa(c, e->phys_page + off);
            return TRUE;
        }
    }
    if (!mips_vtop(c, va, ACC_STORE, &pa, &exc, &refill, &xtlb)) {
        mips_exception(c, exc, va, refill, xtlb, 0);
        return FALSE;
    }
    if (c->is_r3000 && (c->cp0[CP0_STATUS] & ST_R3K_ISC) &&
        (uint32)va >= 0x80000000u && (uint32)va < 0xA0000000u) {
        t_bool swc = (c->cp0[CP0_STATUS] & ST_R3K_SWC) != 0;
        uint8 *cache = swc ? c->r3k_icache : c->r3k_dcache;
        uint32 *tags = swc ? c->r3k_itag : c->r3k_dtag;
        uint32 off = (uint32)(pa & 0xFFFFu);
#if defined(MIPS_BIG_ENDIAN)
        for (uint32 b = 0; b < width; b++)
            cache[off + b] = (uint8)(val >> ((width - 1u - b) * 8u));
#else
        memcpy(cache + off, &val, width);
#endif
        tags[off >> 2] = ((uint32)pa & 0xFFFF0000u) | 1u;
        return TRUE;
    }
    {
        uint8 *hp = NULL;
        if (pa_in_ram(c, pa, width, &hp)) {
            t_uint64 phys_page = pa & ~0xFFFULL;
            uint8 *hpage = NULL;
            if (pa_in_ram(c, phys_page, 0x1000u, &hpage) &&
                !(!c->is_r3000 && (c->cp0[CP0_STATUS] & ST_ERL)) &&
                !mips_jit_page_has_code(c, phys_page)) {
                t_uint64 va_page = c->is_r3000 ? (t_uint64)((uint32)va & 0xFFFFF000u) : (va & ~0xFFFULL);
                MIPS_UTLB_ENTRY *e = &c->utlb_write[(uint32)((va_page >> 12) & MIPS_UTLB_MASK)];
                e->vpn_tag = va_page;
                e->phys_page = phys_page;
                e->host_page = hpage;
                e->asid_ctx = utlb_ctx(c);
                e->gen = c->utlb_dgen;
            }
            ram_write_w(hp, width, val);
            ifetch_check_store_pa(c, pa, width);
            llsc_note_store_pa(c, pa);
            return TRUE;
        }
    }
    c->idle_mmio_seq++;
    c->idle_warm_cnt = 0u;
    if (!mips_phys_write(pa, width, val)) {
        mips_exception(c, EXC_DBE, va, FALSE, FALSE, 0);
        return FALSE;
    }
    ifetch_check_store_pa(c, pa, width);
    llsc_note_store_pa(c, pa);
    return TRUE;
}

/* [R4400UM] Unaligned load/store helpers (LWL/LWR/LDL/LDR/SWL/SWR/SDL/SDR).
 * Hardware faults on these instructions MUST report the exact unaligned
 * effective address (rs + simm) in CP0_BADVADDR rather than the word/dword-
 * aligned address, and stores must fault with EXC_TLBS/EXC_MOD (never EXC_TLBL).
 * Windows NT 4.0 MIPS KiDataReferenceException compares CP0_BADVADDR against
 * rs + simm on TLB faults to filter an R4000 erratum; reporting the aligned
 * address causes an infinite retry loop when crossing a page boundary. */
static t_bool mem_read_v_unaligned(MIPS_CPU *c, t_uint64 va, uint32 width, t_uint64 *val)
{
    t_uint64 aligned = va & ~((t_uint64)width - 1ULL);
    if (!mem_read_v(c, aligned, width, val)) {
        c->cp0[CP0_BADVADDR] = va;
        return FALSE;
    }
    return TRUE;
}

static t_bool mem_rmw_v_unaligned(MIPS_CPU *c, t_uint64 va, uint32 width,
                                  t_uint64 mask, t_uint64 ins_val)
{
    t_uint64 aligned = va & ~((t_uint64)width - 1ULL);
    t_uint64 pa;
    uint32 exc;
    t_bool refill, xtlb;
    uint8 *hp = NULL;
    t_uint64 old64 = 0;

    /* Check store translation first so faults report EXC_TLBS/EXC_MOD/EXC_ADES
     * with the exact unaligned BadVAddr. */
    if (!va_is_kseg01_kernel(c, aligned, &pa)) {
        if (!mips_vtop(c, aligned, ACC_STORE, &pa, &exc, &refill, &xtlb)) {
            mips_exception(c, exc, va, refill, xtlb, 0);
            return FALSE;
        }
    }
    if (pa_in_ram(c, pa, width, &hp)) {
        old64 = ram_read_w(hp, width);
        ram_write_w(hp, width, (old64 & ~mask) | ins_val);
        ifetch_check_store_pa(c, pa, width);
        llsc_note_store_pa(c, pa);
        return TRUE;
    }
    if (!mips_phys_read(pa, width, &old64) ||
        !mips_phys_write(pa, width, (old64 & ~mask) | ins_val)) {
        mips_exception(c, EXC_DBE, va, FALSE, FALSE, 0);
        return FALSE;
    }
    ifetch_check_store_pa(c, pa, width);
    llsc_note_store_pa(c, pa);
    return TRUE;
}

static t_stat mips_cpu_run_loop(MIPS_CPU *c, t_bool is_secondary)
{
    t_stat reason;
    int32 local_interval = 4096;
    int32 *interval_ptr = is_secondary ? &local_interval : &sim_interval;

    for (;;) {
        if (!is_secondary) {
#if MIPS_HAS_PTHREAD
            if (atomic_load_explicit(&mips_evtq_pending, memory_order_acquire) != 0u)
                mips_event_drain_cpu0(FALSE);
#endif
            AIO_CHECK_EVENT;
            if (*interval_ptr <= 0 || stop_cpu) {
#if MIPS_HAS_PTHREAD
                if (mips_ncpus > 1u) {
                    pthread_mutex_lock(&mips_bus_lock);
                    mips_event_drain_cpu0(TRUE);
                    reason = sim_process_event();
                    pthread_mutex_unlock(&mips_bus_lock);
                } else
#endif
                {
                    reason = sim_process_event();
                }
                if (reason != SCPE_OK)
                    return reason;
                if (stop_cpu) {
                    stop_cpu = 0;
                    return SCPE_STOP;
                }
            }
        } else {
#if MIPS_HAS_PTHREAD
            if (atomic_load_explicit(&mips_vcpu_stop_req[c->cpu_id], memory_order_acquire) ||
                !c->cpu_active)
                return SCPE_OK;
#else
            if (!c->cpu_active)
                return SCPE_OK;
#endif
            if (*interval_ptr <= 0)
                *interval_ptr = 4096;
        }
#if MIPS_HAS_PTHREAD
        if (mips_ncpus > 1u) {
            uint32 ext = atomic_load_explicit(&c->ext_irq_mask, memory_order_acquire);
            c->cp0[CP0_CAUSE] = (c->cp0[CP0_CAUSE] & ~0x7C00ULL) | (ext & 0x7C00ULL);
        }
#endif
        if (c->halted) {
            c->halted = FALSE;
            if (is_secondary)
                c->cpu_active = FALSE;
            return STOP_HALT;
        }

        /* Tick CP0 Random & Count */
        if (c->is_r3000) {
            uint32 rnd = (uint32)((c->cp0[CP0_RANDOM] >> 8) & 0x3Fu);
            rnd = (rnd <= 8u) ? 63u : (rnd - 1u);
            c->cp0[CP0_RANDOM] = (t_uint64)(rnd << 8);
        } else {
            uint32 nent = c->is_r10k ? MIPS_R10K_TLB_ENTRIES : MIPS_R4400_TLB_ENTRIES;
            uint32 wired = (uint32)(c->cp0[CP0_WIRED] & 0x3Fu);
            uint32 rnd = (uint32)c->cp0[CP0_RANDOM];
            if (rnd <= wired || rnd >= nent)
                c->cp0[CP0_RANDOM] = nent - 1;
            else
                c->cp0[CP0_RANDOM] = rnd - 1;

            if (c->count_sync_rem == 0u) {
                mips_cp0_count_sync(c);
                if (c->compare_armed &&
                    ((uint32)c->cp0[CP0_COMPARE] - (uint32)c->cp0[CP0_COUNT]) < 4096u)
                    c->count_sync_rem = 32u;
                else
                    c->count_sync_rem = 256u;
            } else {
                c->count_sync_rem--;
            }
        }

        /* Deliver pending interrupts if not in delay slot */
        if (!c->in_delay_slot) {
            uint32 st = (uint32)c->cp0[CP0_STATUS];
            t_bool ie_ok = c->is_r3000 ? ((st & ST_R3K_IEC) != 0)
                                       : ((st & ST_IE) && !(st & (ST_EXL | ST_ERL)));
            if (ie_ok) {
                uint32 pend = (uint32)(c->cp0[CP0_CAUSE] & st) & CAUSE_IP_MASK;
                if (pend) {
                    mips_exception(c, EXC_INT, 0, FALSE, FALSE, 0);
                    continue;
                }
            }
        }

        if (!is_secondary && sim_brk_summ && sim_brk_test(c->pc & 0xFFFFFFFFULL, SWMASK('E')))
            return STOP_IBKPT;

        if (c->in_delay_slot && c->nullify_delay) {
            c->pc = c->delay_pc;
            c->in_delay_slot = FALSE;
            c->nullify_delay = FALSE;
            (*interval_ptr)--;
            continue;
        }

        c->cur_ctx = utlb_ctx(c);
#if MIPS_HAS_ARM64_JIT
        if (mips_jit_runtime_en && (is_secondary || !sim_brk_summ) && !c->in_delay_slot && *interval_ptr >= (int32)MIPS_JIT_MAX_INSNS &&
            !(c->is_r3000 && (c->cp0[CP0_STATUS] & ST_R3K_ISC)) &&
            !(!c->is_r3000 && (c->cp0[CP0_STATUS] & ST_ERL))) {
            uint32 jit_budget = (uint32)*interval_ptr;
            if (jit_budget > 4096u)
                jit_budget = 4096u;
            if (c->compare_armed && !c->is_r3000) {
                uint32 cdelta = (uint32)c->cp0[CP0_COMPARE] - (uint32)c->cp0[CP0_COUNT];
                if (cdelta < 4096u && jit_budget > 256u)
                    jit_budget = 256u;
            }
            if (jit_budget >= MIPS_JIT_MAX_INSNS) {
                uint32 jn = mips_jit_exec(c, jit_mode_ctx(c), jit_budget);
                if (jn > 0u) {
                    if (!c->is_r3000) {
                        mips_cp0_count_sync(c);
                        c->count_sync_rem = 256u;
                    }
                    if (sim_idle_enab) {
                        if (c->idle_dirty != 0u)
                            c->idle_dirty = 0u;
                        mips_idle_observe(c, jn);
                    }
                    uint32 adv = jn - 1u;
                    if (adv > 0u)
                        (*interval_ptr) -= (int32)adv;
                    (*interval_ptr)--;
                    continue;
                }
            }
        }
#endif

        /* Fetch */
        uint32 inst = 0;
        {
            t_uint64 pa, val64 = 0;
            uint32 exc;
            t_bool refill, xtlb;
            t_uint64 pc = c->pc;
            if (pc & 3ULL) {
                mips_exception(c, EXC_ADEL, pc, FALSE, FALSE, 0);
                continue;
            }
            {
                t_uint64 vpage = c->is_r3000 ? (t_uint64)((uint32)pc & 0xFFFFF000u) : (pc & ~0xFFFULL);
                uint32 off = (uint32)(pc & 0xFFFu);
                if (c->ifetch_page.valid &&
                    c->ifetch_page.gen == c->utlb_igen &&
                    c->ifetch_page.asid_ctx == c->cur_ctx &&
                    c->ifetch_page.vpage_base == vpage &&
                    off <= 0xFFCu) {
                    inst = ram_read32(c->ifetch_page.host_page + off);
                    goto fetch_done;
                }
            }
            if (va_is_kseg01_kernel(c, pc, &pa)) {
                uint8 *hp = NULL;
                if (pa_in_ram(c, pa, 4u, &hp)) {
                    ifetch_page_populate(c, pc, pa);
                    inst = ram_read32(hp);
                    goto fetch_done;
                }
            } else {
                t_uint64 va_page = c->is_r3000 ? (t_uint64)((uint32)pc & 0xFFFFF000u) : (pc & ~0xFFFULL);
                uint32 uidx = (uint32)((va_page >> 12) & MIPS_UTLB_MASK);
                uint16 ctx = utlb_ctx(c);
                MIPS_UTLB_ENTRY *e = &c->utlb_ifetch[uidx];
                if (e->gen == c->utlb_igen && e->vpn_tag == va_page &&
                    e->asid_ctx == ctx && e->host_page != NULL) {
                    c->ifetch_page.vpage_base = va_page;
                    c->ifetch_page.ppage_base = e->phys_page;
                    c->ifetch_page.host_page = e->host_page;
                    c->ifetch_page.gen = c->utlb_igen;
                    c->ifetch_page.asid_ctx = ctx;
                    c->ifetch_page.valid = TRUE;
                    inst = ram_read32(e->host_page + (pc & 0xFFFu));
                    goto fetch_done;
                }
            }
            if (!mips_vtop(c, pc, ACC_IFETCH, &pa, &exc, &refill, &xtlb)) {
                mips_exception(c, exc, pc, refill, xtlb, 0);
                continue;
            }
            {
                uint8 *hp = NULL;
                if (pa_in_ram(c, pa, 4u, &hp)) {
                    t_uint64 phys_page = pa & ~0xFFFULL;
                    uint8 *hpage = NULL;
                    if (pa_in_ram(c, phys_page, 0x1000u, &hpage) &&
                        !(!c->is_r3000 && (c->cp0[CP0_STATUS] & ST_ERL))) {
                        t_uint64 va_page = c->is_r3000 ? (t_uint64)((uint32)pc & 0xFFFFF000u) : (pc & ~0xFFFULL);
                        MIPS_UTLB_ENTRY *e = &c->utlb_ifetch[(uint32)((va_page >> 12) & MIPS_UTLB_MASK)];
                        e->vpn_tag = va_page;
                        e->phys_page = phys_page;
                        e->host_page = hpage;
                        e->asid_ctx = utlb_ctx(c);
                        e->gen = c->utlb_igen;
                        ifetch_page_populate(c, pc, pa);
                    } else {
                        c->ifetch_page.valid = FALSE;
                    }
                    inst = ram_read32(hp);
                    goto fetch_done;
                }
            }
            c->ifetch_page.valid = FALSE;
            if (!mips_phys_read(pa, 4, &val64)) {
                mips_exception(c, EXC_IBE, pc, FALSE, FALSE, 0);
                continue;
            }
            inst = (uint32)val64;
        }
fetch_done:;

        t_bool was_delay = c->in_delay_slot;
        t_uint64 next_pc = was_delay ? c->delay_pc : (c->pc + 4);
        t_bool set_delay = FALSE;
        t_bool exc_raised = FALSE;

        uint32 op = MIPS_OP(inst);
        uint32 rs = MIPS_RS(inst);
        uint32 rt = MIPS_RT(inst);
        uint32 rd = MIPS_RD(inst);
        uint32 sa = MIPS_SA(inst);
        uint32 fn = MIPS_FN(inst);
        t_int64 simm = (t_int64)MIPS_SIMM(inst);
        t_uint64 uimm = (t_uint64)MIPS_IMM(inst);

        switch (op) {
        case 0x00: /* SPECIAL */
            switch (fn) {
            case 0x00: /* SLL */
                c->gpr[rd] = SEXT32((uint32)c->gpr[rt] << sa);
                break;
            case 0x02: /* SRL */
                c->gpr[rd] = SEXT32((uint32)c->gpr[rt] >> sa);
                break;
            case 0x03: /* SRA */
                c->gpr[rd] = SEXT32((int32)(uint32)c->gpr[rt] >> sa);
                break;
            case 0x04: /* SLLV */
                c->gpr[rd] = SEXT32((uint32)c->gpr[rt] << (c->gpr[rs] & 31u));
                break;
            case 0x06: /* SRLV */
                c->gpr[rd] = SEXT32((uint32)c->gpr[rt] >> (c->gpr[rs] & 31u));
                break;
            case 0x07: /* SRAV */
                c->gpr[rd] = SEXT32((int32)(uint32)c->gpr[rt] >> (c->gpr[rs] & 31u));
                break;
            case 0x08: /* JR */
                c->delay_pc = c->gpr[rs];
                set_delay = TRUE;
                break;
            case 0x09: /* JALR */
                c->gpr[rd] = c->pc + 8;
                c->delay_pc = c->gpr[rs];
                set_delay = TRUE;
                break;
            case 0x01: /* MOVCI (MOVF / MOVT) [R10KUM] §6.4 */
                if (c->is_mips4) {
                    t_bool cond = mips_fpu_get_fcc(c, (rt >> 2) & 7u);
                    if (cond == ((rt & 1u) != 0u))
                        c->gpr[rd] = c->gpr[rs];
                } else {
                    mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                }
                break;
            case 0x0A: /* MOVZ [R10KUM] §6.4 */
                if (c->is_mips4) {
                    if (c->gpr[rt] == 0u)
                        c->gpr[rd] = c->gpr[rs];
                } else {
                    mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                }
                break;
            case 0x0B: /* MOVN [R10KUM] §6.4 */
                if (c->is_mips4) {
                    if (c->gpr[rt] != 0u)
                        c->gpr[rd] = c->gpr[rs];
                } else {
                    mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                }
                break;
            case 0x0C: /* SYSCALL */
                mips_exception(c, EXC_SYS, 0, FALSE, FALSE, 0);
                exc_raised = TRUE;
                break;
            case 0x0D: /* BREAK */
                if (((inst >> 6) & 0xFFFFFu) == 0xFFFFFu) {
                    c->pc = next_pc;
                    c->in_delay_slot = FALSE;
                    if (is_secondary)
                        c->cpu_active = FALSE;
                    return STOP_HALT;
                }
                mips_exception(c, EXC_BP, 0, FALSE, FALSE, 0);
                exc_raised = TRUE;
                break;
            case 0x0F: /* SYNC */
                break;
            case 0x10: /* MFHI */
                c->gpr[rd] = c->hi;
                break;
            case 0x11: /* MTHI */
                c->hi = c->gpr[rs];
                break;
            case 0x12: /* MFLO */
                c->gpr[rd] = c->lo;
                break;
            case 0x13: /* MTLO */
                c->lo = c->gpr[rs];
                break;
            case 0x14: /* DSLLV */
                c->gpr[rd] = c->gpr[rt] << (c->gpr[rs] & 63u);
                break;
            case 0x16: /* DSRLV */
                c->gpr[rd] = c->gpr[rt] >> (c->gpr[rs] & 63u);
                break;
            case 0x17: /* DSRAV */
                c->gpr[rd] = (t_uint64)((t_int64)c->gpr[rt] >> (c->gpr[rs] & 63u));
                break;
            case 0x18: { /* MULT */
                t_int64 prod = (t_int64)(int32)(uint32)c->gpr[rs] *
                               (t_int64)(int32)(uint32)c->gpr[rt];
                c->lo = SEXT32((uint32)prod);
                c->hi = SEXT32((uint32)((t_uint64)prod >> 32));
                break;
            }
            case 0x19: { /* MULTU */
                t_uint64 prod = (t_uint64)(uint32)c->gpr[rs] *
                                (t_uint64)(uint32)c->gpr[rt];
                c->lo = SEXT32((uint32)prod);
                c->hi = SEXT32((uint32)(prod >> 32));
                break;
            }
            case 0x1A: { /* DIV */
                int32 a = (int32)(uint32)c->gpr[rs];
                int32 b = (int32)(uint32)c->gpr[rt];
                if (b != 0) {
                    if (a == INT32_MIN && b == -1) {
                        c->lo = SEXT32((uint32)INT32_MIN);
                        c->hi = 0;
                    } else {
                        c->lo = SEXT32((uint32)(a / b));
                        c->hi = SEXT32((uint32)(a % b));
                    }
                }
                break;
            }
            case 0x1B: { /* DIVU */
                uint32 a = (uint32)c->gpr[rs];
                uint32 b = (uint32)c->gpr[rt];
                if (b != 0) {
                    c->lo = SEXT32(a / b);
                    c->hi = SEXT32(a % b);
                }
                break;
            }
            case 0x1C: { /* DMULT */
                __int128 prod = (__int128)(t_int64)c->gpr[rs] *
                                (__int128)(t_int64)c->gpr[rt];
                c->lo = (t_uint64)prod;
                c->hi = (t_uint64)(prod >> 64);
                break;
            }
            case 0x1D: { /* DMULTU */
                unsigned __int128 prod = (unsigned __int128)c->gpr[rs] *
                                         (unsigned __int128)c->gpr[rt];
                c->lo = (t_uint64)prod;
                c->hi = (t_uint64)(prod >> 64);
                break;
            }
            case 0x1E: { /* DDIV */
                t_int64 a = (t_int64)c->gpr[rs];
                t_int64 b = (t_int64)c->gpr[rt];
                if (b != 0) {
                    if (a == INT64_MIN && b == -1) {
                        c->lo = (t_uint64)INT64_MIN;
                        c->hi = 0;
                    } else {
                        c->lo = (t_uint64)(a / b);
                        c->hi = (t_uint64)(a % b);
                    }
                }
                break;
            }
            case 0x1F: { /* DDIVU */
                t_uint64 a = c->gpr[rs];
                t_uint64 b = c->gpr[rt];
                if (b != 0) {
                    c->lo = a / b;
                    c->hi = a % b;
                }
                break;
            }
            case 0x20: { /* ADD */
                int32 a = (int32)(uint32)c->gpr[rs];
                int32 b = (int32)(uint32)c->gpr[rt];
                int32 res = (int32)((uint32)a + (uint32)b);
                if (((a ^ res) & (b ^ res)) < 0) {
                    mips_exception(c, EXC_OV, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                } else {
                    c->gpr[rd] = SEXT32((uint32)res);
                }
                break;
            }
            case 0x21: /* ADDU */
                c->gpr[rd] = SEXT32((uint32)c->gpr[rs] + (uint32)c->gpr[rt]);
                break;
            case 0x22: { /* SUB */
                int32 a = (int32)(uint32)c->gpr[rs];
                int32 b = (int32)(uint32)c->gpr[rt];
                int32 res = (int32)((uint32)a - (uint32)b);
                if (((a ^ b) & (a ^ res)) < 0) {
                    mips_exception(c, EXC_OV, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                } else {
                    c->gpr[rd] = SEXT32((uint32)res);
                }
                break;
            }
            case 0x23: /* SUBU */
                c->gpr[rd] = SEXT32((uint32)c->gpr[rs] - (uint32)c->gpr[rt]);
                break;
            case 0x24: /* AND */
                c->gpr[rd] = c->gpr[rs] & c->gpr[rt];
                break;
            case 0x25: /* OR */
                c->gpr[rd] = c->gpr[rs] | c->gpr[rt];
                break;
            case 0x26: /* XOR */
                c->gpr[rd] = c->gpr[rs] ^ c->gpr[rt];
                break;
            case 0x27: /* NOR */
                c->gpr[rd] = ~(c->gpr[rs] | c->gpr[rt]);
                break;
            case 0x2A: /* SLT */
                c->gpr[rd] = ((t_int64)c->gpr[rs] < (t_int64)c->gpr[rt]) ? 1ULL : 0ULL;
                break;
            case 0x2B: /* SLTU */
                c->gpr[rd] = (c->gpr[rs] < c->gpr[rt]) ? 1ULL : 0ULL;
                break;
            case 0x2C: { /* DADD */
                t_int64 a = (t_int64)c->gpr[rs];
                t_int64 b = (t_int64)c->gpr[rt];
                t_int64 res = (t_int64)((t_uint64)a + (t_uint64)b);
                if (((a ^ res) & (b ^ res)) < 0) {
                    mips_exception(c, EXC_OV, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                } else {
                    c->gpr[rd] = (t_uint64)res;
                }
                break;
            }
            case 0x2D: /* DADDU */
                c->gpr[rd] = c->gpr[rs] + c->gpr[rt];
                break;
            case 0x2E: { /* DSUB */
                t_int64 a = (t_int64)c->gpr[rs];
                t_int64 b = (t_int64)c->gpr[rt];
                t_int64 res = (t_int64)((t_uint64)a - (t_uint64)b);
                if (((a ^ b) & (a ^ res)) < 0) {
                    mips_exception(c, EXC_OV, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                } else {
                    c->gpr[rd] = (t_uint64)res;
                }
                break;
            }
            case 0x2F: /* DSUBU */
                c->gpr[rd] = c->gpr[rs] - c->gpr[rt];
                break;
            case 0x30: /* TGE */
                if ((t_int64)c->gpr[rs] >= (t_int64)c->gpr[rt]) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; }
                break;
            case 0x31: /* TGEU */
                if (c->gpr[rs] >= c->gpr[rt]) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; }
                break;
            case 0x32: /* TLT */
                if ((t_int64)c->gpr[rs] < (t_int64)c->gpr[rt]) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; }
                break;
            case 0x33: /* TLTU */
                if (c->gpr[rs] < c->gpr[rt]) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; }
                break;
            case 0x34: /* TEQ */
                if (c->gpr[rs] == c->gpr[rt]) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; }
                break;
            case 0x36: /* TNE */
                if (c->gpr[rs] != c->gpr[rt]) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; }
                break;
            case 0x38: /* DSLL */
                c->gpr[rd] = c->gpr[rt] << sa;
                break;
            case 0x3A: /* DSRL */
                c->gpr[rd] = c->gpr[rt] >> sa;
                break;
            case 0x3B: /* DSRA */
                c->gpr[rd] = (t_uint64)((t_int64)c->gpr[rt] >> sa);
                break;
            case 0x3C: /* DSLL32 */
                c->gpr[rd] = c->gpr[rt] << (sa + 32u);
                break;
            case 0x3E: /* DSRL32 */
                c->gpr[rd] = c->gpr[rt] >> (sa + 32u);
                break;
            case 0x3F: /* DSRA32 */
                c->gpr[rd] = (t_uint64)((t_int64)c->gpr[rt] >> (sa + 32u));
                break;
            default:
                mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                exc_raised = TRUE;
                break;
            }
            break;

        case 0x01: { /* REGIMM */
            t_uint64 target = c->pc + 4 + (simm << 2);
            t_int64 s = (t_int64)c->gpr[rs];
            switch (rt) {
            case 0x00: /* BLTZ */ if (s < 0) { c->delay_pc = target; set_delay = TRUE; } break;
            case 0x01: /* BGEZ */ if (s >= 0) { c->delay_pc = target; set_delay = TRUE; } break;
            case 0x02: /* BLTZL */
                set_delay = TRUE;
                if (s < 0) { c->delay_pc = target; c->nullify_delay = FALSE; }
                else       { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
                break;
            case 0x03: /* BGEZL */
                set_delay = TRUE;
                if (s >= 0) { c->delay_pc = target; c->nullify_delay = FALSE; }
                else        { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
                break;
            case 0x08: /* TGEI */  if (s >= simm) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; } break;
            case 0x09: /* TGEIU */ if (c->gpr[rs] >= (t_uint64)simm) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; } break;
            case 0x0A: /* TLTI */  if (s < simm) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; } break;
            case 0x0B: /* TLTIU */ if (c->gpr[rs] < (t_uint64)simm) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; } break;
            case 0x0C: /* TEQI */  if (s == simm) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; } break;
            case 0x0E: /* TNEI */  if (s != simm) { mips_exception(c, EXC_TR, 0, FALSE, FALSE, 0); exc_raised = TRUE; } break;
            case 0x10: /* BLTZAL */
                c->gpr[31] = c->pc + 8;
                if (s < 0) { c->delay_pc = target; set_delay = TRUE; }
                break;
            case 0x11: /* BGEZAL */
                c->gpr[31] = c->pc + 8;
                if (s >= 0) { c->delay_pc = target; set_delay = TRUE; }
                break;
            case 0x12: /* BLTZALL */
                c->gpr[31] = c->pc + 8;
                set_delay = TRUE;
                if (s < 0) { c->delay_pc = target; c->nullify_delay = FALSE; }
                else       { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
                break;
            case 0x13: /* BGEZALL */
                c->gpr[31] = c->pc + 8;
                set_delay = TRUE;
                if (s >= 0) { c->delay_pc = target; c->nullify_delay = FALSE; }
                else        { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
                break;
            default:
                mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                exc_raised = TRUE;
                break;
            }
            break;
        }

        case 0x02: /* J */
            c->delay_pc = ((c->pc + 4) & 0xFFFFFFFFF0000000ULL) | ((t_uint64)MIPS_TARGET(inst) << 2);
            set_delay = TRUE;
            break;
        case 0x03: /* JAL */
            c->gpr[31] = c->pc + 8;
            c->delay_pc = ((c->pc + 4) & 0xFFFFFFFFF0000000ULL) | ((t_uint64)MIPS_TARGET(inst) << 2);
            set_delay = TRUE;
            break;
        case 0x04: /* BEQ */
            if (c->gpr[rs] == c->gpr[rt]) { c->delay_pc = c->pc + 4 + (simm << 2); set_delay = TRUE; }
            break;
        case 0x05: /* BNE */
            if (c->gpr[rs] != c->gpr[rt]) { c->delay_pc = c->pc + 4 + (simm << 2); set_delay = TRUE; }
            break;
        case 0x06: /* BLEZ */
            if ((t_int64)c->gpr[rs] <= 0) { c->delay_pc = c->pc + 4 + (simm << 2); set_delay = TRUE; }
            break;
        case 0x07: /* BGTZ */
            if ((t_int64)c->gpr[rs] > 0) { c->delay_pc = c->pc + 4 + (simm << 2); set_delay = TRUE; }
            break;

        case 0x08: { /* ADDI */
            int32 a = (int32)(uint32)c->gpr[rs];
            int32 b = (int32)simm;
            int32 res = (int32)((uint32)a + (uint32)b);
            if (((a ^ res) & (b ^ res)) < 0) {
                mips_exception(c, EXC_OV, 0, FALSE, FALSE, 0);
                exc_raised = TRUE;
            } else {
                c->gpr[rt] = SEXT32((uint32)res);
            }
            break;
        }
        case 0x09: /* ADDIU */
            c->gpr[rt] = SEXT32((uint32)c->gpr[rs] + (uint32)simm);
            break;
        case 0x0A: /* SLTI */
            c->gpr[rt] = ((t_int64)c->gpr[rs] < simm) ? 1ULL : 0ULL;
            break;
        case 0x0B: /* SLTIU */
            c->gpr[rt] = (c->gpr[rs] < (t_uint64)simm) ? 1ULL : 0ULL;
            break;
        case 0x0C: /* ANDI */
            c->gpr[rt] = c->gpr[rs] & uimm;
            break;
        case 0x0D: /* ORI */
            c->gpr[rt] = c->gpr[rs] | uimm;
            break;
        case 0x0E: /* XORI */
            c->gpr[rt] = c->gpr[rs] ^ uimm;
            break;
        case 0x0F: /* LUI */
            c->gpr[rt] = SEXT32((uint32)(uimm << 16));
            break;

        case 0x10: /* COP0 */
            if (!cp0_priv_ok(c)) {
                exc_raised = TRUE;
                break;
            }
            if (rs < 0x10) {
                switch (rs) {
                case 0x00: /* MFC0 */
                    if (rd == CP0_COUNT && !c->is_r3000)
                        mips_cp0_count_sync(c);
                    else if (rd == CP0_PRID && !c->is_r3000)
                        mips_idle_note_cp0_poll(c);
#if MIPS_HAS_PTHREAD
                    if (rd == CP0_CAUSE && mips_ncpus > 1u) {
                        uint32 ext = atomic_load_explicit(&c->ext_irq_mask, memory_order_acquire);
                        c->cp0[CP0_CAUSE] = (c->cp0[CP0_CAUSE] & ~0x7C00ULL) | (ext & 0x7C00ULL);
                    }
#endif
                    c->gpr[rt] = SEXT32((uint32)c->cp0[rd]);
                    break;
                case 0x01: /* DMFC0 */
                    if (rd == CP0_COUNT && !c->is_r3000)
                        mips_cp0_count_sync(c);
#if MIPS_HAS_PTHREAD
                    if (rd == CP0_CAUSE && mips_ncpus > 1u) {
                        uint32 ext = atomic_load_explicit(&c->ext_irq_mask, memory_order_acquire);
                        c->cp0[CP0_CAUSE] = (c->cp0[CP0_CAUSE] & ~0x7C00ULL) | (ext & 0x7C00ULL);
                    }
#endif
                    c->gpr[rt] = c->cp0[rd];
                    break;
                case 0x04: /* MTC0 */
                    if (rd == CP0_COMPARE) {
                        if (!c->is_r3000)
                            mips_cp0_count_sync(c);
                        c->cp0[CP0_COMPARE] = c->gpr[rt] & 0xFFFFFFFFULL;
                        c->cp0[CP0_CAUSE] &= ~CAUSE_IP7;
                        c->compare_armed = TRUE;
                    } else if (rd == CP0_COUNT) {
                        c->cp0[CP0_COUNT] = c->gpr[rt] & 0xFFFFFFFFULL;
                        mips_cp0_count_reanchor(c);
                    } else if (rd == CP0_CAUSE) {
                        c->cp0[CP0_CAUSE] = (c->cp0[CP0_CAUSE] & ~(CAUSE_IP0 | CAUSE_IP1)) |
                                            (c->gpr[rt] & (CAUSE_IP0 | CAUSE_IP1));
                    } else if (rd == CP0_PRID || rd == CP0_RANDOM) {
                        /* read-only */
                    } else if (rd == CP0_CONFIG && !c->is_r3000) {
                        /* [R4400UM] §4.3: Config hardware fields (IC/DC/IB/DB/SC/BE/etc.)
                           are read-only; software may only update CU (bit 3) and K0 (bits 2:0). */
                        c->cp0[CP0_CONFIG] = (c->cp0[CP0_CONFIG] & ~0x0FULL) |
                                             (c->gpr[rt] & 0x0FULL);
                    } else {
                        t_uint64 old_val = c->cp0[rd];
                        c->cp0[rd] = c->gpr[rt];
                        if (rd == CP0_WIRED && !c->is_r3000)
                            c->cp0[CP0_RANDOM] = (c->is_r10k ? MIPS_R10K_TLB_ENTRIES : MIPS_R4400_TLB_ENTRIES) - 1;
                        if (rd == CP0_ENTRYHI || rd == CP0_STATUS) {
                            /* asid_ctx tags all uTLB & ifetch_page entries; only flush if R3K IsC/SwC flips. */
                            c->cur_ctx = utlb_ctx(c);
                            if (rd == CP0_STATUS && c->is_r3000 &&
                                ((old_val ^ c->cp0[rd]) & (ST_R3K_ISC | ST_R3K_SWC)))
                                mips_utlb_invalidate_d(c);
                            if (rd == CP0_STATUS && !c->is_r3000 &&
                                ((old_val ^ c->cp0[rd]) & ST_ERL))
                                mips_utlb_invalidate(c);
                            if (rd == CP0_STATUS) {
                                /* Keep CP0_STATUS transitions separate from CP0_PRID poll detection */
                            }
                        }
                    }
                    break;
                case 0x05: /* DMTC0 */
                    if (rd == CP0_COMPARE) {
                        if (!c->is_r3000)
                            mips_cp0_count_sync(c);
                        c->cp0[CP0_COMPARE] = c->gpr[rt] & 0xFFFFFFFFULL;
                        c->cp0[CP0_CAUSE] &= ~CAUSE_IP7;
                        c->compare_armed = TRUE;
                    } else if (rd == CP0_COUNT) {
                        c->cp0[CP0_COUNT] = c->gpr[rt] & 0xFFFFFFFFULL;
                        mips_cp0_count_reanchor(c);
                    } else if (rd == CP0_CAUSE) {
                        c->cp0[CP0_CAUSE] = (c->cp0[CP0_CAUSE] & ~(CAUSE_IP0 | CAUSE_IP1)) |
                                            (c->gpr[rt] & (CAUSE_IP0 | CAUSE_IP1));
                    } else if (rd == CP0_PRID || rd == CP0_RANDOM) {
                        /* read-only */
                    } else if (rd == CP0_CONFIG && !c->is_r3000) {
                        /* [R4400UM] §4.3: preserve read-only Config hardware bits */
                        c->cp0[CP0_CONFIG] = (c->cp0[CP0_CONFIG] & ~0x0FULL) |
                                             (c->gpr[rt] & 0x0FULL);
                    } else {
                        t_uint64 old_val = c->cp0[rd];
                        c->cp0[rd] = c->gpr[rt];
                        if (rd == CP0_WIRED && !c->is_r3000)
                            c->cp0[CP0_RANDOM] = (c->is_r10k ? MIPS_R10K_TLB_ENTRIES : MIPS_R4400_TLB_ENTRIES) - 1;
                        if (rd == CP0_ENTRYHI || rd == CP0_STATUS) {
                            c->cur_ctx = utlb_ctx(c);
                            if (rd == CP0_STATUS && c->is_r3000 &&
                                ((old_val ^ c->cp0[rd]) & (ST_R3K_ISC | ST_R3K_SWC)))
                                mips_utlb_invalidate_d(c);
                            if (rd == CP0_STATUS && !c->is_r3000 &&
                                ((old_val ^ c->cp0[rd]) & ST_ERL))
                                mips_utlb_invalidate(c);
                            if (rd == CP0_STATUS) {
                                /* Keep CP0_STATUS transitions separate from CP0_PRID poll detection */
                            }
                        }
                    }
                    break;
                case 0x08: /* BC0F/BC0T/BC0FL/BC0TL (CpCond0=1: write buffer always empty) */
                    switch (rt & 3u) {
                    case 0: /* BC0F: not taken */
                        break;
                    case 1: /* BC0T: taken */
                        c->delay_pc = c->pc + 4 + (simm << 2);
                        set_delay = TRUE;
                        break;
                    case 2: /* BC0FL: not taken, nullify delay */
                        c->delay_pc = c->pc + 8;
                        c->nullify_delay = TRUE;
                        set_delay = TRUE;
                        break;
                    case 3: /* BC0TL: taken */
                        c->delay_pc = c->pc + 4 + (simm << 2);
                        c->nullify_delay = FALSE;
                        set_delay = TRUE;
                        break;
                    }
                    break;
                default:
                    mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                    break;
                }
            } else {
                switch (fn) {
                case 0x01: mips_tlbr(c); break;
                case 0x02: mips_tlbwi(c); break;
                case 0x06: mips_tlbwr(c); break;
                case 0x08: mips_tlbp(c); break;
                case 0x10: { /* RFE */
                    uint32 st = (uint32)c->cp0[CP0_STATUS];
                    c->cp0[CP0_STATUS] = (st & ~0x0Fu) | ((st >> 2) & 0x0Fu);
                    c->ifetch_page.valid = FALSE;
                    break;
                }
                case 0x18: /* ERET */
                    if (c->cp0[CP0_STATUS] & ST_ERL) {
                        c->pc = c->cp0[CP0_ERROREPC];
                        c->cp0[CP0_STATUS] &= ~ST_ERL;
                    } else {
                        c->pc = c->cp0[CP0_EPC];
                        c->cp0[CP0_STATUS] &= ~ST_EXL;
                    }
#if MIPS_HAS_PTHREAD
                    if (mips_ncpus > 1u) {
                        if (c->ll_bit) {
                            pthread_mutex_lock(&mips_llsc_lock);
                            c->ll_bit = FALSE;
                            atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << c->cpu_id), memory_order_release);
                            pthread_mutex_unlock(&mips_llsc_lock);
                        }
                    } else
#endif
                    {
                        c->ll_bit = FALSE;
                    }
                    c->in_delay_slot = FALSE;
                    c->nullify_delay = FALSE;
                    c->ifetch_page.valid = FALSE;
                    exc_raised = TRUE; /* skip normal PC advance */
                    break;
                case 0x20: /* WAIT (R4600/R4700/R5000 idle wait) */
                    if (!c->is_r3000) {
                        if (sim_idle_enab)
                            mips_idle_park(c, 2000u);
                    } else {
                        mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                        exc_raised = TRUE;
                    }
                    break;
                default:
                    mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                    exc_raised = TRUE;
                    break;
                }
            }
            break;

        case 0x11: /* COP1 */
            if (!mips_fpu_exec(c, inst))
                exc_raised = TRUE;
            else
                set_delay = c->in_delay_slot && !was_delay;
            break;

        case 0x13: /* COP1X (MIPS IV) or COP3 (R3000 BC3* for KN230 wbflush) */
            if (c->is_mips4) {
                uint32 fnx = MIPS_FN(inst);
                if (fnx == 0x00u || fnx == 0x01u || fnx == 0x08u || fnx == 0x09u) {
                    /* [R10KUM] §7.4: LWXC1 / LDXC1 / SWXC1 / SDXC1 */
                    uint32 fd = MIPS_SA(inst);
                    uint32 fs = MIPS_RD(inst);
                    t_uint64 va = c->gpr[rs] + c->gpr[rt];
                    t_uint64 v = 0;
                    if (!(c->cp0[CP0_STATUS] & ST_CU1)) {
                        mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 1);
                        exc_raised = TRUE;
                        break;
                    }
                    if (fnx == 0x00u) { /* LWXC1 */
                        if (!mem_read_v(c, va, 4, &v)) { exc_raised = TRUE; break; }
                        c->fpr[fd] = (c->cp0[CP0_STATUS] & ST_FR) ? (v & 0xFFFFFFFFULL) :
                                     ((c->fpr[fd] & 0xFFFFFFFF00000000ULL) | (v & 0xFFFFFFFFULL));
                    } else if (fnx == 0x01u) { /* LDXC1 */
                        if (!mem_read_v(c, va, 8, &v)) { exc_raised = TRUE; break; }
                        if (c->cp0[CP0_STATUS] & ST_FR) {
                            c->fpr[fd] = v;
                        } else {
                            uint32 r = fd & ~1u;
                            c->fpr[r] = v & 0xFFFFFFFFULL;
                            c->fpr[r + 1u] = (v >> 32) & 0xFFFFFFFFULL;
                        }
                    } else if (fnx == 0x08u) { /* SWXC1 */
                        v = c->fpr[fs] & 0xFFFFFFFFULL;
                        if (!mem_write_v(c, va, 4, v)) { exc_raised = TRUE; break; }
                    } else { /* SDXC1 */
                        if (c->cp0[CP0_STATUS] & ST_FR) {
                            v = c->fpr[fs];
                        } else {
                            uint32 r = fs & ~1u;
                            v = (c->fpr[r] & 0xFFFFFFFFULL) |
                                ((c->fpr[r + 1u] & 0xFFFFFFFFULL) << 32);
                        }
                        if (!mem_write_v(c, va, 8, v)) { exc_raised = TRUE; break; }
                    }
                } else {
                    if (!mips_cop1x_fp_exec(c, inst))
                        exc_raised = TRUE;
                }
            } else if (c->is_r3000 && rs == 0x08u) {
                t_bool cp3_cond = TRUE;
                t_bool cond = (rt & 1u) ? cp3_cond : !cp3_cond;
                t_bool likely = (rt & 2u) != 0;
                if (cond) {
                    c->delay_pc = c->pc + 4 + ((t_uint64)simm << 2);
                    c->nullify_delay = FALSE;
                    set_delay = TRUE;
                } else if (likely) {
                    c->delay_pc = c->pc + 8;
                    c->nullify_delay = TRUE;
                    set_delay = TRUE;
                }
            } else {
                mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 3);
                exc_raised = TRUE;
            }
            break;

        case 0x14: /* BEQL */
            set_delay = TRUE;
            if (c->gpr[rs] == c->gpr[rt]) { c->delay_pc = c->pc + 4 + (simm << 2); c->nullify_delay = FALSE; }
            else                          { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
            break;
        case 0x15: /* BNEL */
            set_delay = TRUE;
            if (c->gpr[rs] != c->gpr[rt]) { c->delay_pc = c->pc + 4 + (simm << 2); c->nullify_delay = FALSE; }
            else                          { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
            break;
        case 0x16: /* BLEZL */
            set_delay = TRUE;
            if ((t_int64)c->gpr[rs] <= 0) { c->delay_pc = c->pc + 4 + (simm << 2); c->nullify_delay = FALSE; }
            else                          { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
            break;
        case 0x17: /* BGTZL */
            set_delay = TRUE;
            if ((t_int64)c->gpr[rs] > 0) { c->delay_pc = c->pc + 4 + (simm << 2); c->nullify_delay = FALSE; }
            else                         { c->delay_pc = c->pc + 8; c->nullify_delay = TRUE; }
            break;

        case 0x18: { /* DADDI */
            t_int64 a = (t_int64)c->gpr[rs];
            t_int64 b = simm;
            t_int64 res = (t_int64)((t_uint64)a + (t_uint64)b);
            if (((a ^ res) & (b ^ res)) < 0) {
                mips_exception(c, EXC_OV, 0, FALSE, FALSE, 0);
                exc_raised = TRUE;
            } else {
                c->gpr[rt] = (t_uint64)res;
            }
            break;
        }
        case 0x19: /* DADDIU */
            c->gpr[rt] = c->gpr[rs] + (t_uint64)simm;
            break;

        case 0x1A: { /* LDL */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            t_uint64 mem = 0;
            uint32 sh = MIPS_LANE8(va) * 8u;
            if (!mem_read_v_unaligned(c, va, 8, &mem)) { exc_raised = TRUE; break; }
            if (sh == 56) c->gpr[rt] = mem;
            else          c->gpr[rt] = (mem << (56 - sh)) | (c->gpr[rt] & ((1ULL << (56 - sh)) - 1ULL));
            break;
        }
        case 0x1B: { /* LDR */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            t_uint64 mem = 0;
            uint32 sh = MIPS_LANE8(va) * 8u;
            if (!mem_read_v_unaligned(c, va, 8, &mem)) { exc_raised = TRUE; break; }
            if (sh == 0) c->gpr[rt] = mem;
            else         c->gpr[rt] = (mem >> sh) | (c->gpr[rt] & (~0ULL << (64 - sh)));
            break;
        }

        case 0x20: { /* LB */
            t_uint64 v = 0;
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 1, &v)) { exc_raised = TRUE; break; }
            c->gpr[rt] = (t_uint64)(t_int64)(int8)(uint8)v;
            break;
        }
        case 0x21: { /* LH */
            t_uint64 v = 0;
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 2, &v)) { exc_raised = TRUE; break; }
            c->gpr[rt] = (t_uint64)(t_int64)(int16)(uint16)v;
            break;
        }
        case 0x22: { /* LWL */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            t_uint64 mem64 = 0;
            uint32 sh = MIPS_LANE4(va) * 8u;
            uint32 cur = (uint32)c->gpr[rt];
            uint32 res;
            if (!mem_read_v_unaligned(c, va, 4, &mem64)) { exc_raised = TRUE; break; }
            if (sh == 24) res = (uint32)mem64;
            else          res = ((uint32)mem64 << (24 - sh)) | (cur & ((1u << (24 - sh)) - 1u));
            c->gpr[rt] = SEXT32(res);
            break;
        }
        case 0x23: { /* LW */
            t_uint64 v = 0;
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 4, &v)) { exc_raised = TRUE; break; }
            c->gpr[rt] = SEXT32((uint32)v);
            break;
        }
        case 0x24: { /* LBU */
            t_uint64 v = 0;
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 1, &v)) { exc_raised = TRUE; break; }
            c->gpr[rt] = v & 0xFFULL;
            break;
        }
        case 0x25: { /* LHU */
            t_uint64 v = 0;
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 2, &v)) { exc_raised = TRUE; break; }
            c->gpr[rt] = v & 0xFFFFULL;
            break;
        }
        case 0x26: { /* LWR */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            t_uint64 mem64 = 0;
            uint32 sh = MIPS_LANE4(va) * 8u;
            uint32 cur = (uint32)c->gpr[rt];
            uint32 res;
            if (!mem_read_v_unaligned(c, va, 4, &mem64)) { exc_raised = TRUE; break; }
            if (sh == 0) res = (uint32)mem64;
            else         res = ((uint32)mem64 >> sh) | (cur & (~0u << (32 - sh)));
            c->gpr[rt] = SEXT32(res);
            break;
        }
        case 0x27: { /* LWU */
            t_uint64 v = 0;
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 4, &v)) { exc_raised = TRUE; break; }
            c->gpr[rt] = v & 0xFFFFFFFFULL;
            break;
        }

        case 0x28: /* SB */
            if (!mem_write_v(c, c->gpr[rs] + (t_uint64)simm, 1, c->gpr[rt] & 0xFFULL)) exc_raised = TRUE;
            break;
        case 0x29: /* SH */
            if (!mem_write_v(c, c->gpr[rs] + (t_uint64)simm, 2, c->gpr[rt] & 0xFFFFULL)) exc_raised = TRUE;
            break;
        case 0x2A: { /* SWL */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            uint32 sh = MIPS_LANE4(va) * 8u;
            uint32 mask = (sh == 24) ? 0xFFFFFFFFu : ((1u << (sh + 8u)) - 1u);
            if (!mem_rmw_v_unaligned(c, va, 4, (t_uint64)mask,
                                     (t_uint64)((uint32)c->gpr[rt] >> (24 - sh))))
                exc_raised = TRUE;
            break;
        }
        case 0x2B: /* SW */
            if (!mem_write_v(c, c->gpr[rs] + (t_uint64)simm, 4, c->gpr[rt] & 0xFFFFFFFFULL)) exc_raised = TRUE;
            break;
        case 0x2C: { /* SDL */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            uint32 sh = MIPS_LANE8(va) * 8u;
            t_uint64 mask = (sh == 56) ? 0xFFFFFFFFFFFFFFFFULL : ((1ULL << (sh + 8u)) - 1ULL);
            if (!mem_rmw_v_unaligned(c, va, 8, mask, c->gpr[rt] >> (56 - sh)))
                exc_raised = TRUE;
            break;
        }
        case 0x2D: { /* SDR */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            uint32 sh = MIPS_LANE8(va) * 8u;
            t_uint64 mask = ~0ULL << sh;
            if (!mem_rmw_v_unaligned(c, va, 8, mask, c->gpr[rt] << sh))
                exc_raised = TRUE;
            break;
        }
        case 0x2E: { /* SWR */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            uint32 sh = MIPS_LANE4(va) * 8u;
            uint32 mask = ~0u << sh;
            if (!mem_rmw_v_unaligned(c, va, 4, (t_uint64)mask,
                                     (t_uint64)((uint32)c->gpr[rt] << sh)))
                exc_raised = TRUE;
            break;
        }

        case 0x2F: { /* CACHE [R4400UM] §4.5: decode target cache & op */
            uint32 cache_sel = rt & 3u;   /* 0=I, 1=D, 2=SI, 3=SD */
            uint32 cop = (rt >> 2) & 7u;
            if (cache_sel == 1u) {
                /* Primary D-cache: RAM is coherent, JIT/ifetch unaffected */
                break;
            }
            if (cache_sel == 0u) {
                if (cop == 4u || cop == 5u) { /* Hit_Invalidate_I / Fill_I */
                    t_uint64 va = c->gpr[rs] + (t_uint64)simm;
                    t_uint64 pa = 0;
                    uint32 exc = 0;
                    t_bool rf = FALSE, xt = FALSE;
                    if (mips_vtop(c, va, ACC_IFETCH, &pa, &exc, &rf, &xt))
                        mips_ifetch_invalidate_phys(pa & ~31ULL, 32u);
                } else if (cop == 0u) { /* Index_Invalidate_I */
                    /* Store/DMA paths already invalidate modified RAM pages */
                    c->ifetch_page.valid = FALSE;
                }
            } else if (cache_sel == 3u) {
                if (c->is_r10k) {
                    /* [R10KUM] §4.3: R10000 secondary cache encodings differ from
                       R4400 SD; RAM is coherent so tag/index ops are safe no-ops. */
                    break;
                }
                /* [R4400UM] §4.5: Secondary cache (1 MB, line size 16..128B via Config.SB) */
                uint32 sb_shift = 4u + (uint32)((c->cp0[CP0_CONFIG] >> 22) & 3u);
                uint32 scache_lines = (1u << 20) >> sb_shift;
                t_uint64 va = c->gpr[rs] + (t_uint64)simm;
                uint32 idx = ((uint32)va >> sb_shift) & (scache_lines - 1u);
                if (cop == 1u) { /* Index_Load_Tag_SD */
                    c->cp0[CP0_TAGLO] = (t_uint64)c->scache_tags[idx];
                } else if (cop == 2u) { /* Index_Store_Tag_SD */
                    c->scache_tags[idx] = (uint32)c->cp0[CP0_TAGLO];
                } else if (cop == 4u) { /* Hit_Invalidate_SD */
                    t_uint64 pa = 0;
                    uint32 exc = 0;
                    t_bool rf = FALSE, xt = FALSE;
                    if (mips_vtop(c, va, ACC_IFETCH, &pa, &exc, &rf, &xt))
                        mips_ifetch_invalidate_phys(pa & ~127ULL, 128u);
                }
            }
            break;
        }

        case 0x30: { /* LL */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            t_uint64 pa, v = 0;
            uint32 exc;
            t_bool refill, xtlb;
            uint8 *hp = NULL;
            if (va & 3ULL) { mips_exception(c, EXC_ADEL, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
            if (!mips_vtop(c, va, ACC_LOAD, &pa, &exc, &refill, &xtlb)) { mips_exception(c, exc, va, refill, xtlb, 0); exc_raised = TRUE; break; }
#if MIPS_HAS_PTHREAD
            if (mips_ncpus > 1u) {
                if (pa_in_ram(c, pa, 4u, &hp)) {
                    pthread_mutex_lock(&mips_llsc_lock);
                    c->ll_bit = TRUE;
                    c->ll_addr = pa;
                    atomic_fetch_or_explicit(&mips_ll_active_mask, 1ULL << c->cpu_id, memory_order_seq_cst);
                    v = ram_read_w(hp, 4u);
                    pthread_mutex_unlock(&mips_llsc_lock);
                } else {
                    pthread_mutex_lock(&mips_llsc_lock);
                    c->ll_bit = TRUE;
                    c->ll_addr = pa;
                    atomic_fetch_or_explicit(&mips_ll_active_mask, 1ULL << c->cpu_id, memory_order_seq_cst);
                    pthread_mutex_unlock(&mips_llsc_lock);
                    if (!mips_phys_read(pa, 4, &v)) { mips_exception(c, EXC_DBE, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
                }
            } else
#endif
            {
                if (!mips_phys_read(pa, 4, &v)) { mips_exception(c, EXC_DBE, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
                c->ll_bit = TRUE;
                c->ll_addr = pa;
            }
            c->gpr[rt] = SEXT32((uint32)v);
            break;
        }
        case 0x31: { /* LWC1 */
            t_uint64 v = 0;
            if (!(c->cp0[CP0_STATUS] & ST_CU1)) { mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 1); exc_raised = TRUE; break; }
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 4, &v)) { exc_raised = TRUE; break; }
            c->fpr[rt] = (c->cp0[CP0_STATUS] & ST_FR) ? (v & 0xFFFFFFFFULL) :
                         ((c->fpr[rt] & 0xFFFFFFFF00000000ULL) | (v & 0xFFFFFFFFULL));
            break;
        }
        case 0x33: /* PREF [R10KUM] §6.5: architectural NOP */
            if (!c->is_mips4) {
                mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
                exc_raised = TRUE;
            }
            break;

        case 0x34: { /* LLD */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
            t_uint64 pa, v = 0;
            uint32 exc;
            t_bool refill, xtlb;
            uint8 *hp = NULL;
            if (va & 7ULL) { mips_exception(c, EXC_ADEL, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
            if (!mips_vtop(c, va, ACC_LOAD, &pa, &exc, &refill, &xtlb)) { mips_exception(c, exc, va, refill, xtlb, 0); exc_raised = TRUE; break; }
#if MIPS_HAS_PTHREAD
            if (mips_ncpus > 1u) {
                if (pa_in_ram(c, pa, 8u, &hp)) {
                    pthread_mutex_lock(&mips_llsc_lock);
                    c->ll_bit = TRUE;
                    c->ll_addr = pa;
                    atomic_fetch_or_explicit(&mips_ll_active_mask, 1ULL << c->cpu_id, memory_order_seq_cst);
                    v = ram_read_w(hp, 8u);
                    pthread_mutex_unlock(&mips_llsc_lock);
                } else {
                    pthread_mutex_lock(&mips_llsc_lock);
                    c->ll_bit = TRUE;
                    c->ll_addr = pa;
                    atomic_fetch_or_explicit(&mips_ll_active_mask, 1ULL << c->cpu_id, memory_order_seq_cst);
                    pthread_mutex_unlock(&mips_llsc_lock);
                    if (!mips_phys_read(pa, 8, &v)) { mips_exception(c, EXC_DBE, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
                }
            } else
#endif
            {
                if (!mips_phys_read(pa, 8, &v)) { mips_exception(c, EXC_DBE, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
                c->ll_bit = TRUE;
                c->ll_addr = pa;
            }
            c->gpr[rt] = v;
            break;
        }
        case 0x35: { /* LDC1 */
            t_uint64 v = 0;
            if (!(c->cp0[CP0_STATUS] & ST_CU1)) { mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 1); exc_raised = TRUE; break; }
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 8, &v)) { exc_raised = TRUE; break; }
            if (c->cp0[CP0_STATUS] & ST_FR) {
                c->fpr[rt] = v;
            } else {
                uint32 r = rt & ~1u;
                c->fpr[r] = v & 0xFFFFFFFFULL;
                c->fpr[r + 1u] = (v >> 32) & 0xFFFFFFFFULL;
            }
            break;
        }
        case 0x37: { /* LD */
            t_uint64 v = 0;
            if (!mem_read_v(c, c->gpr[rs] + (t_uint64)simm, 8, &v)) { exc_raised = TRUE; break; }
            c->gpr[rt] = v;
            break;
        }

        case 0x38: { /* SC */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
#if MIPS_HAS_PTHREAD
            if (mips_ncpus > 1u) {
                t_uint64 pa;
                uint32 exc;
                t_bool refill, xtlb;
                uint8 *hp = NULL;
                if (va & 3ULL) { mips_exception(c, EXC_ADES, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
                if (!mips_vtop(c, va, ACC_STORE, &pa, &exc, &refill, &xtlb)) { mips_exception(c, exc, va, refill, xtlb, 0); exc_raised = TRUE; break; }
                if (pa_in_ram(c, pa, 4u, &hp)) {
                    t_bool ok = FALSE;
                    pthread_mutex_lock(&mips_llsc_lock);
                    if (c->ll_bit && (pa & ~7ULL) == (c->ll_addr & ~7ULL)) {
                        uint32 j;
                        ram_write_w(hp, 4u, c->gpr[rt] & 0xFFFFFFFFULL);
                        for (j = 0; j < mips_ncpus && j < MIPS_MAX_CPUS; j++) {
                            if (mips_cpu[j].ll_bit && (mips_cpu[j].ll_addr & ~7ULL) == (pa & ~7ULL)) {
                                mips_cpu[j].ll_bit = FALSE;
                                atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << j), memory_order_release);
                            }
                        }
                        ok = TRUE;
                    } else {
                        c->ll_bit = FALSE;
                        atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << c->cpu_id), memory_order_release);
                    }
                    pthread_mutex_unlock(&mips_llsc_lock);
                    if (ok) {
                        ifetch_check_store_pa(c, pa, 4u);
                        c->gpr[rt] = 1ULL;
                    } else {
                        c->gpr[rt] = 0ULL;
                    }
                    break;
                }
            }
#endif
            if (c->ll_bit) {
                if (!mem_write_v(c, va, 4, c->gpr[rt] & 0xFFFFFFFFULL)) { exc_raised = TRUE; break; }
                c->gpr[rt] = 1ULL;
                c->ll_bit = FALSE;
#if MIPS_HAS_PTHREAD
                if (mips_ncpus > 1u)
                    atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << c->cpu_id), memory_order_release);
#endif
            } else {
                c->gpr[rt] = 0ULL;
            }
            break;
        }
        case 0x39: { /* SWC1 */
            if (!(c->cp0[CP0_STATUS] & ST_CU1)) { mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 1); exc_raised = TRUE; break; }
            if (!mem_write_v(c, c->gpr[rs] + (t_uint64)simm, 4, c->fpr[rt] & 0xFFFFFFFFULL)) exc_raised = TRUE;
            break;
        }
        case 0x3C: { /* SCD */
            t_uint64 va = c->gpr[rs] + (t_uint64)simm;
#if MIPS_HAS_PTHREAD
            if (mips_ncpus > 1u) {
                t_uint64 pa;
                uint32 exc;
                t_bool refill, xtlb;
                uint8 *hp = NULL;
                if (va & 7ULL) { mips_exception(c, EXC_ADES, va, FALSE, FALSE, 0); exc_raised = TRUE; break; }
                if (!mips_vtop(c, va, ACC_STORE, &pa, &exc, &refill, &xtlb)) { mips_exception(c, exc, va, refill, xtlb, 0); exc_raised = TRUE; break; }
                if (pa_in_ram(c, pa, 8u, &hp)) {
                    t_bool ok = FALSE;
                    pthread_mutex_lock(&mips_llsc_lock);
                    if (c->ll_bit && (pa & ~7ULL) == (c->ll_addr & ~7ULL)) {
                        uint32 j;
                        ram_write_w(hp, 8u, c->gpr[rt]);
                        for (j = 0; j < mips_ncpus && j < MIPS_MAX_CPUS; j++) {
                            if (mips_cpu[j].ll_bit && (mips_cpu[j].ll_addr & ~7ULL) == (pa & ~7ULL)) {
                                mips_cpu[j].ll_bit = FALSE;
                                atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << j), memory_order_release);
                            }
                        }
                        ok = TRUE;
                    } else {
                        c->ll_bit = FALSE;
                        atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << c->cpu_id), memory_order_release);
                    }
                    pthread_mutex_unlock(&mips_llsc_lock);
                    if (ok) {
                        ifetch_check_store_pa(c, pa, 8u);
                        c->gpr[rt] = 1ULL;
                    } else {
                        c->gpr[rt] = 0ULL;
                    }
                    break;
                }
            }
#endif
            if (c->ll_bit) {
                if (!mem_write_v(c, va, 8, c->gpr[rt])) { exc_raised = TRUE; break; }
                c->gpr[rt] = 1ULL;
                c->ll_bit = FALSE;
#if MIPS_HAS_PTHREAD
                if (mips_ncpus > 1u)
                    atomic_fetch_and_explicit(&mips_ll_active_mask, ~(1ULL << c->cpu_id), memory_order_release);
#endif
            } else {
                c->gpr[rt] = 0ULL;
            }
            break;
        }
        case 0x3D: { /* SDC1 */
            t_uint64 v;
            if (!(c->cp0[CP0_STATUS] & ST_CU1)) { mips_exception(c, EXC_CPU, 0, FALSE, FALSE, 1); exc_raised = TRUE; break; }
            if (c->cp0[CP0_STATUS] & ST_FR) {
                v = c->fpr[rt];
            } else {
                uint32 r = rt & ~1u;
                v = (c->fpr[r] & 0xFFFFFFFFULL) | ((c->fpr[r + 1u] & 0xFFFFFFFFULL) << 32);
            }
            if (!mem_write_v(c, c->gpr[rs] + (t_uint64)simm, 8, v)) exc_raised = TRUE;
            break;
        }
        case 0x3F: /* SD */
            if (!mem_write_v(c, c->gpr[rs] + (t_uint64)simm, 8, c->gpr[rt])) exc_raised = TRUE;
            break;

        default:
            mips_exception(c, EXC_RI, 0, FALSE, FALSE, 0);
            exc_raised = TRUE;
            break;
        }

        c->gpr[0] = 0;

        if (!exc_raised) {
            if (set_delay) {
                c->in_delay_slot = TRUE;
                c->pc += 4;
            } else {
                c->in_delay_slot = FALSE;
                c->nullify_delay = FALSE;
                c->pc = next_pc;
            }
        }

        (*interval_ptr)--;
        if (sim_idle_enab) {
            uint32 thresh = c->idle_in_loop ?
                            MIPS_IDLE_RECHECK_INSNS : MIPS_IDLE_SAMPLE_INSNS;
            if (++c->idle_sample_accum >= thresh) {
                uint32 span = c->idle_sample_accum;
                c->idle_sample_accum = 0u;
                mips_idle_observe(c, span);
            }
        }
        if (!is_secondary && sim_step != 0 && --sim_step == 0)
            return SCPE_STEP;
    }
}

t_stat sim_instr(void)
{
    t_stat reason;
    MIPS_CPU *c = &mips_cpu[0];

#if MIPS_HAS_PTHREAD
    mips_tls_cpu_id = 0u;
#endif
    mips_cur_cpu = 0u;
    if (c->ram_host_base == NULL) {
        t_addr sz = 0;
        uint8 *ram = mips_ram_ptr(&sz);
        if (ram != NULL && sz > 0)
            mips_board_ram_set(ram, MIPS_MACH_RAM_BASE, sz);
    }

#if MIPS_HAS_PTHREAD
    mips_smp_resume_all();
#endif
    mips_cp0_count_reanchor(c);
    reason = mips_cpu_run_loop(c, FALSE);
#if MIPS_HAS_PTHREAD
    mips_smp_pause_all();
#endif
    mips_async_io_wait_all();
#ifdef USE_SIM_VIDEO
    mips_vid_run_close_hooks();
#endif
    return reason;
}

static t_stat cpu_ex(t_value *vptr, t_addr ea, UNIT *uptr, int32 sw)
{
    t_uint64 pa = (t_uint64)(ea & 0x1FFFFFFFULL);
    t_uint64 val = 0;
    if (vptr == NULL)
        return SCPE_ARG;
    mips_phys_read_debug(pa, 4, &val);
    *vptr = (t_value)(val & 0xFFFFFFFFULL);
    return SCPE_OK;
}

static t_stat cpu_dep(t_value val, t_addr ea, UNIT *uptr, int32 sw)
{
    t_uint64 pa = (t_uint64)(ea & 0x1FFFFFFFULL);
    mips_phys_write_debug(pa, 4, (t_uint64)(val & 0xFFFFFFFFULL));
    return SCPE_OK;
}

static t_stat cpu_reset(DEVICE *dptr)
{
    uint32 i;
    mips_smp_join_all();
#if MIPS_HAS_PTHREAD
    mips_event_queue_clear();
    atomic_store_explicit(&mips_ll_active_mask, 0ULL, memory_order_release);
#endif
    for (i = 0; i < MIPS_MAX_CPUS; i++) {
        MIPS_CPU *c = &mips_cpu[i];
        struct MIPS_JIT_STATE *saved_jit = c->jit;
        memset(c, 0, sizeof(*c));
        c->cpu_id = i;
        c->jit = saved_jit;
        c->is_r3000 = mips_cfg_r3000;
        c->is_r10k = mips_cfg_r10k;
        c->is_mips4 = mips_cfg_mips4;
        c->pc = 0xFFFFFFFFBFC00000ULL;
        c->cp0[CP0_STATUS] = c->is_r3000 ? ST_BEV : (ST_BEV | ST_ERL);
        c->cp0[CP0_PRID] = mips_cfg_prid;
#if defined(MIPS_BIG_ENDIAN)
        c->cp0[CP0_CONFIG] = 0x0004E463ULL; /* BE=1 (bit 15) */
#else
        c->cp0[CP0_CONFIG] = 0x00046463ULL;
#endif
        c->cp0[CP0_RANDOM] = c->is_r3000 ? (63ULL << 8)
                           : ((c->is_r10k ? MIPS_R10K_TLB_ENTRIES : MIPS_R4400_TLB_ENTRIES) - 1);
        c->fir = mips_cfg_fir;
        c->count_hz = 50000000u;
#if defined(MIPS_MACH_IP22)
        ip22_cpu_config_init(c);
#endif
#if defined(MIPS_MACH_IP27)
        ip27_cpu_config_init(c);
#endif
        mips_cp0_count_reanchor(c);
        c->ifetch_page.valid = FALSE;
        c->cpu_active = (i == 0);
        idle_cp0_streak[i] = 0u;
        mips_tlb_reset(c);
    }
    mips_cur_cpu = 0;
    {
        t_addr sz = 0;
        uint8 *ram = mips_ram_ptr(&sz);
        if (ram != NULL && sz > 0)
            mips_board_ram_set(ram, MIPS_MACH_RAM_BASE, sz);
    }
    mips_jit_init();
    mips_jit_invalidate_all();
    sim_brk_types = SWMASK('E');
    sim_brk_dflt = SWMASK('E');
    return SCPE_OK;
}
