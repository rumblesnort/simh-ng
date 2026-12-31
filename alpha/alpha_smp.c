/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_smp.c: Per-vCPU state encapsulation, lock hierarchy, and SMP helpers */

#include "alpha_defs.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint32 alpha_ncpus = 1u;
uint32 alpha_aio_enab = 1u;
_Atomic uint32 alpha_idle_mmio_seq = 0u;
ALPHA_VCPU alpha_vcpus[ALPHA_MAX_CPUS];
_Thread_local ALPHA_VCPU *alpha_cur_vcpu = NULL;

pthread_mutex_t alpha_io_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t alpha_tlb_ipi_lock = PTHREAD_MUTEX_INITIALIZER;
ALPHA_LLSC_LOCK alpha_llsc_lock = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .valid = 0u,
    .owner_cpu = 0u,
    .phys_line = 0ULL
};
pthread_mutex_t alpha_jit_bm_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32 alpha_smp_initialized = 0u;

void alpha_smp_init (void)
{
uint32 i;

if (!alpha_smp_initialized) {
    memset (alpha_vcpus, 0, sizeof (alpha_vcpus));
    for (i = 0; i < ALPHA_MAX_CPUS; i++) {
        alpha_vcpus[i].cpu_id = i;
        alpha_vcpus[i].utlb_igen = 1u;
        alpha_vcpus[i].utlb_dgen = 1u;
        alpha_vcpus[i].dmapen = 1u;
        alpha_vcpus[i].pal_mode = 1u;
        pthread_mutex_init (&alpha_vcpus[i].idle_mtx, NULL);
        pthread_cond_init (&alpha_vcpus[i].idle_cv, NULL);
        atomic_init (&alpha_vcpus[i].cpu_astop, 0u);
        atomic_init (&alpha_vcpus[i].tlb_shootdown_flags, 0u);
        atomic_init (&alpha_vcpus[i].ipi_pending, 0u);
        atomic_init (&alpha_vcpus[i].inval_count, 0u);
        atomic_init (&alpha_vcpus[i].inval_overflow, 0u);
        atomic_init (&alpha_vcpus[i].idle_sleeping, 0u);
        atomic_init (&alpha_vcpus[i].idle_wake_seq, 0u);
        atomic_init (&alpha_vcpus[i].idle_park_us, 0u);
        alpha_vcpus[i].uart_empty_polls = 0u;
        alpha_vcpus[i].idle_in_loop = 0u;
        alpha_vcpus[i].idle_set_cnt = 0u;
        alpha_vcpus[i].idle_warm_cnt = 0u;
        alpha_vcpus[i].idle_match_insns = 0u;
        alpha_vcpus[i].idle_sample_accum = 0u;
        alpha_vcpus[i].idle_last_mmio_seq = 0u;
        alpha_vcpus[i].idle_waits = 0ULL;
        }
    alpha_smp_initialized = 1u;
    }
if (alpha_cur_vcpu == NULL)
    alpha_cur_vcpu = &alpha_vcpus[0];
}

ALPHA_VCPU *alpha_smp_cur_vcpu (void)
{
if (alpha_cur_vcpu == NULL) {
    alpha_smp_init ();
    alpha_cur_vcpu = &alpha_vcpus[0];
    }
return alpha_cur_vcpu;
}

void alpha_smp_reset_all (void)
{
uint32 i;

alpha_smp_init ();
pthread_mutex_lock (&alpha_llsc_lock.lock);
atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
pthread_mutex_unlock (&alpha_llsc_lock.lock);

for (i = 0; i < ALPHA_MAX_CPUS; i++) {
    ALPHA_VCPU *v = &alpha_vcpus[i];
    v->started = (i == 0u) ? 1u : 0u;
    v->halted = 0u;
    v->lock_flag = 0u;
    atomic_store_explicit (&v->cpu_astop, 0u, memory_order_release);
    atomic_store_explicit (&v->tlb_shootdown_flags, 0u, memory_order_release);
    atomic_store_explicit (&v->ipi_pending, 0u, memory_order_release);
    atomic_store_explicit (&v->inval_count, 0u, memory_order_release);
    atomic_store_explicit (&v->inval_overflow, 0u, memory_order_release);
    v->inval_head = 0u;
    v->inval_tail = 0u;
    atomic_store_explicit (&v->idle_park_us, 0u, memory_order_release);
    v->uart_empty_polls = 0u;
    alpha_idle_invalidate_warm (v);
    v->idle_waits = 0ULL;
    }
}

void alpha_smp_broadcast_phys_inval (t_uint64 pa, t_uint64 len, uint32 sender_cpu)
{
uint32 i;

if ((alpha_ncpus <= 1u && sender_cpu < ALPHA_MAX_CPUS) || len == 0u)
    return;

pthread_mutex_lock (&alpha_tlb_ipi_lock);
for (i = 0; i < alpha_ncpus && i < ALPHA_MAX_CPUS; i++) {
    ALPHA_VCPU *v;
    uint32 cnt;
    if (i == sender_cpu)
        continue;
    v = &alpha_vcpus[i];
    cnt = atomic_load_explicit (&v->inval_count, memory_order_relaxed);
    if (cnt >= ALPHA_PHYS_INVAL_RING) {
        atomic_store_explicit (&v->inval_overflow, 1u, memory_order_release);
        }
    else {
        v->inval_ring[v->inval_head].pa = pa;
        v->inval_ring[v->inval_head].len = len;
        v->inval_head = (v->inval_head + 1u) % ALPHA_PHYS_INVAL_RING;
        atomic_store_explicit (&v->inval_count, cnt + 1u, memory_order_release);
        }
    }
pthread_mutex_unlock (&alpha_tlb_ipi_lock);
}

void alpha_smp_broadcast_tlb_shootdown (uint32 flags, uint32 sender_cpu)
{
uint32 i;

if (alpha_ncpus <= 1u || flags == 0u)
    return;

for (i = 0; i < alpha_ncpus && i < ALPHA_MAX_CPUS; i++) {
    if (i == sender_cpu)
        continue;
    atomic_fetch_or_explicit (&alpha_vcpus[i].tlb_shootdown_flags, flags,
                              memory_order_release);
    }
}

void alpha_smp_drain_pending (ALPHA_VCPU *vcpu)
{
uint32 sd, ovf, cnt;
t_bool is_bsp;

if (vcpu == NULL)
    return;
is_bsp = (vcpu->cpu_id == 0u);

sd = atomic_load_explicit (&vcpu->tlb_shootdown_flags, memory_order_acquire);
if (sd != 0u) {
    sd = atomic_exchange_explicit (&vcpu->tlb_shootdown_flags, 0u,
                                   memory_order_acq_rel);
    if (is_bsp) {
        if (sd & ALPHA_SHOOTDOWN_I)
            alpha_utlb_flush_i ();
        if (sd & ALPHA_SHOOTDOWN_D)
            alpha_utlb_flush_d ();
        }
    else {
        /* Secondary vCPUs own their private uTLB/ifetch_page; never race on CPU 0 globals. */
        if (sd & ALPHA_SHOOTDOWN_I) {
            vcpu->utlb_igen++;
            if (vcpu->utlb_igen == 0u) {
                vcpu->utlb_igen = 1u;
                memset (vcpu->utlb_ifetch, 0, sizeof (vcpu->utlb_ifetch));
                }
            vcpu->ifetch_page.valid = 0u;
            }
        if (sd & ALPHA_SHOOTDOWN_D) {
            vcpu->utlb_dgen++;
            if (vcpu->utlb_dgen == 0u) {
                vcpu->utlb_dgen = 1u;
                memset (vcpu->utlb_read, 0, sizeof (vcpu->utlb_read));
                memset (vcpu->utlb_write, 0, sizeof (vcpu->utlb_write));
                }
            }
        }
    }

ovf = atomic_load_explicit (&vcpu->inval_overflow, memory_order_acquire);
cnt = atomic_load_explicit (&vcpu->inval_count, memory_order_acquire);
if (ovf != 0u || cnt != 0u) {
    ALPHA_PHYS_INVAL local[ALPHA_PHYS_INVAL_RING];
    uint32 n = 0u, i;

    atomic_fetch_add_explicit (&alpha_idle_mmio_seq, 1u, memory_order_relaxed);
    pthread_mutex_lock (&alpha_tlb_ipi_lock);
    ovf = atomic_exchange_explicit (&vcpu->inval_overflow, 0u,
                                    memory_order_acq_rel);
    cnt = atomic_load_explicit (&vcpu->inval_count, memory_order_relaxed);
    if (!ovf) {
        while (n < cnt && n < ALPHA_PHYS_INVAL_RING) {
            local[n++] = vcpu->inval_ring[vcpu->inval_tail];
            vcpu->inval_tail = (vcpu->inval_tail + 1u) % ALPHA_PHYS_INVAL_RING;
            }
        }
    else {
        vcpu->inval_head = 0u;
        vcpu->inval_tail = 0u;
        }
    atomic_store_explicit (&vcpu->inval_count, 0u, memory_order_release);
    pthread_mutex_unlock (&alpha_tlb_ipi_lock);

    if (ovf) {
        alpha_jit_invalidate_all ();
        if (is_bsp)
            alpha_utlb_flush ();
        else {
            vcpu->utlb_igen++;
            if (vcpu->utlb_igen == 0u) {
                vcpu->utlb_igen = 1u;
                memset (vcpu->utlb_ifetch, 0, sizeof (vcpu->utlb_ifetch));
                }
            vcpu->utlb_dgen++;
            if (vcpu->utlb_dgen == 0u) {
                vcpu->utlb_dgen = 1u;
                memset (vcpu->utlb_read, 0, sizeof (vcpu->utlb_read));
                memset (vcpu->utlb_write, 0, sizeof (vcpu->utlb_write));
                }
            vcpu->ifetch_page.valid = 0u;
            }
        }
    else {
        ALPHA_IFETCH_PAGE *ifp = is_bsp ? &alpha_ifetch_page : &vcpu->ifetch_page;
        for (i = 0; i < n; i++) {
            if (ifp->valid && local[i].len > 0u) {
                t_uint64 p0 = local[i].pa & ~ALPHA_PAGE_MASK;
                t_uint64 p1 = (local[i].pa + local[i].len - 1ULL) & ~ALPHA_PAGE_MASK;
                if (ifp->ppage_base >= p0 && ifp->ppage_base <= p1)
                    ifp->valid = 0u;
                }
            alpha_jit_invalidate_phys_local (local[i].pa, local[i].len);
            }
        }
    }
}

/* SMP-safe LL/SC helpers serialized by the 64-byte-line llsc_lock.
   Translation and post-store SMC/ifetch invalidation always happen OUTSIDE
   llsc_lock to preserve strict lock order: io -> tlb_ipi -> llsc -> jit_bm. */
extern t_uint64 trans_d (t_uint64 va, uint32 acc);
extern uint32 cm_racc, cm_wacc, dmapen;

static inline t_uint64 smp_translate_d (t_uint64 va, uint32 acc)
{
return dmapen ? trans_d (va, acc) : va;
}

t_uint64 alpha_smp_ldl_l (t_uint64 va, uint32 cpu_id)
{
t_uint64 pa, res;
if (va & 3ULL)
    return SEXT_L_Q (ReadL (va));
pa = smp_translate_d (va, cm_racc);
if (!ADDR_IS_MEM (pa))
    return SEXT_L_Q (ReadPL (pa));
{
    uint32 v;
    pthread_mutex_lock (&alpha_llsc_lock.lock);
    alpha_llsc_lock.owner_cpu = cpu_id;
    alpha_llsc_lock.phys_line = pa & ~63ULL;
    /* Publish valid=1 with seq_cst BEFORE loading RAM so a concurrent JIT store
       (STR + DMB ISH + LDR valid) cannot miss this reservation. */
    atomic_store_explicit (&alpha_llsc_lock.valid, 1u, memory_order_seq_cst);
    memcpy (&v, (const uint8 *) M + pa, 4u);
    pthread_mutex_unlock (&alpha_llsc_lock.lock);
    res = (t_uint64) v;
}
return SEXT_L_Q (res);
}

t_uint64 alpha_smp_ldq_l (t_uint64 va, uint32 cpu_id)
{
t_uint64 pa, res;
if (va & 7ULL)
    return ReadQ (va);
pa = smp_translate_d (va, cm_racc);
if (!ADDR_IS_MEM (pa))
    return ReadPQ (pa);
pthread_mutex_lock (&alpha_llsc_lock.lock);
alpha_llsc_lock.owner_cpu = cpu_id;
alpha_llsc_lock.phys_line = pa & ~63ULL;
atomic_store_explicit (&alpha_llsc_lock.valid, 1u, memory_order_seq_cst);
res = M[pa >> 3];
pthread_mutex_unlock (&alpha_llsc_lock.lock);
return res;
}

t_uint64 alpha_smp_stl_c (t_uint64 va, t_uint64 val, uint32 cpu_id)
{
t_uint64 pa, line;
t_bool ok = FALSE;

if (va & 3ULL)
    return 0ULL;
pa = smp_translate_d (va, cm_wacc);
line = pa & ~63ULL;
if (!ADDR_IS_MEM (pa)) {
    pthread_mutex_lock (&alpha_llsc_lock.lock);
    if (alpha_llsc_lock.owner_cpu == cpu_id)
        atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
    pthread_mutex_unlock (&alpha_llsc_lock.lock);
    return 0ULL;
    }

pthread_mutex_lock (&alpha_llsc_lock.lock);
if (atomic_load_explicit (&alpha_llsc_lock.valid, memory_order_acquire) &&
    alpha_llsc_lock.owner_cpu == cpu_id &&
    alpha_llsc_lock.phys_line == line) {
    uint32 v = (uint32) (val & M32);
    memcpy ((uint8 *) M + pa, &v, 4u);
    atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
    ok = TRUE;
    }
else if (atomic_load_explicit (&alpha_llsc_lock.valid, memory_order_relaxed) &&
         alpha_llsc_lock.owner_cpu == cpu_id) {
    atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
    }
pthread_mutex_unlock (&alpha_llsc_lock.lock);
if (ok)
    alpha_ifetch_check_store_pa (pa, 4u);
return ok ? 1ULL : 0ULL;
}

t_uint64 alpha_smp_stq_c (t_uint64 va, t_uint64 val, uint32 cpu_id)
{
t_uint64 pa, line;
t_bool ok = FALSE;

if (va & 7ULL)
    return 0ULL;
pa = smp_translate_d (va, cm_wacc);
line = pa & ~63ULL;
if (!ADDR_IS_MEM (pa)) {
    pthread_mutex_lock (&alpha_llsc_lock.lock);
    if (alpha_llsc_lock.owner_cpu == cpu_id)
        atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
    pthread_mutex_unlock (&alpha_llsc_lock.lock);
    return 0ULL;
    }

pthread_mutex_lock (&alpha_llsc_lock.lock);
if (atomic_load_explicit (&alpha_llsc_lock.valid, memory_order_acquire) &&
    alpha_llsc_lock.owner_cpu == cpu_id &&
    alpha_llsc_lock.phys_line == line) {
    M[pa >> 3] = val;
    atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
    ok = TRUE;
    }
else if (atomic_load_explicit (&alpha_llsc_lock.valid, memory_order_relaxed) &&
         alpha_llsc_lock.owner_cpu == cpu_id) {
    atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
    }
pthread_mutex_unlock (&alpha_llsc_lock.lock);
if (ok)
    alpha_ifetch_check_store_pa (pa, 8u);
return ok ? 1ULL : 0ULL;
}

/* =========================================================================
   Phase 3B: cond_timedwait idle parking, secondary vCPU threads, async I/O
   ========================================================================= */

static void alpha_add_timespec_us (struct timespec *ts, uint32 us)
{
ts->tv_nsec += (long) us * 1000L;
while (ts->tv_nsec >= 1000000000L) {
    ts->tv_sec += 1;
    ts->tv_nsec -= 1000000000L;
    }
}

void alpha_idle_reset (ALPHA_VCPU *vcpu)
{
if (vcpu == NULL)
    return;
vcpu->idle_in_loop = 0u;
vcpu->idle_set_cnt = 0u;
vcpu->idle_match_insns = 0u;
vcpu->idle_sample_accum = 0u;
vcpu->idle_last_mmio_seq = atomic_load_explicit (&alpha_idle_mmio_seq, memory_order_relaxed);
}

void alpha_idle_invalidate_warm (ALPHA_VCPU *vcpu)
{
if (vcpu == NULL)
    return;
alpha_idle_reset (vcpu);
vcpu->idle_warm_cnt = 0u;
}

void alpha_smp_idle_wait (ALPHA_VCPU *vcpu, uint32 max_us)
{
uint32 snap_seq;
struct timespec ts;

if (vcpu == NULL)
    return;
if (max_us == 0u)
    max_us = 1000u;

snap_seq = atomic_load_explicit (&vcpu->idle_wake_seq, memory_order_acquire);
pthread_mutex_lock (&vcpu->idle_mtx);
if (!atomic_load_explicit (&vcpu->cpu_astop, memory_order_acquire) &&
    !atomic_load_explicit (&vcpu->ipi_pending, memory_order_acquire) &&
    atomic_load_explicit (&vcpu->idle_wake_seq, memory_order_acquire) == snap_seq) {
    vcpu->idle_waits++;
    atomic_store_explicit (&vcpu->idle_sleeping, 1u, memory_order_release);
    clock_gettime (CLOCK_REALTIME, &ts);
    alpha_add_timespec_us (&ts, max_us);
    pthread_cond_timedwait (&vcpu->idle_cv, &vcpu->idle_mtx, &ts);
    atomic_store_explicit (&vcpu->idle_sleeping, 0u, memory_order_release);
    }
pthread_mutex_unlock (&vcpu->idle_mtx);
}

void alpha_smp_note_uart_poll (uint32 is_empty)
{
ALPHA_VCPU *v;
if (!sim_idle_enab)
    return;
v = alpha_smp_cur_vcpu ();
if (!is_empty) {
    v->uart_empty_polls = 0u;
    atomic_store_explicit (&v->idle_park_us, 0u, memory_order_release);
    return;
    }
if (v->uart_empty_polls < 8192u)
    v->uart_empty_polls++;
if (v->uart_empty_polls >= 4096u)
    atomic_store_explicit (&v->idle_park_us, 1000u, memory_order_release);
}

void alpha_smp_note_uart_activity (void)
{
ALPHA_VCPU *v = alpha_smp_cur_vcpu ();
v->uart_empty_polls = 0u;
atomic_store_explicit (&v->idle_park_us, 0u, memory_order_release);
alpha_smp_wake_cpu (0u);
}

void alpha_smp_check_idle_park (void)
{
ALPHA_VCPU *v;
uint32 us;
if (!sim_idle_enab)
    return;
v = alpha_smp_cur_vcpu ();
us = atomic_exchange_explicit (&v->idle_park_us, 0u, memory_order_acq_rel);
if (us != 0u) {
    alpha_smp_idle_wait (v, us);
    sim_interval = 0;
    }
}

void alpha_smp_wake_cpu (uint32 cpu_id)
{
ALPHA_VCPU *v;
if (cpu_id >= ALPHA_MAX_CPUS)
    return;
v = &alpha_vcpus[cpu_id];
atomic_fetch_add_explicit (&v->idle_wake_seq, 1u, memory_order_release);
if (atomic_load_explicit (&v->idle_sleeping, memory_order_acquire)) {
    pthread_mutex_lock (&v->idle_mtx);
    pthread_cond_signal (&v->idle_cv);
    pthread_mutex_unlock (&v->idle_mtx);
    }
}

void alpha_smp_wake_all_idle (void)
{
uint32 i;
for (i = 0; i < alpha_ncpus && i < ALPHA_MAX_CPUS; i++)
    alpha_smp_wake_cpu (i);
}

static void *alpha_smp_secondary_entry (void *arg)
{
ALPHA_VCPU *v = (ALPHA_VCPU *) arg;
alpha_cur_vcpu = v;

while (!atomic_load_explicit (&v->cpu_astop, memory_order_acquire)) {
    alpha_smp_drain_pending (v);
    if (atomic_exchange_explicit (&v->ipi_pending, 0u, memory_order_acq_rel)) {
        /* Handle cross-CPU IPI wakeup on secondary vCPU */
        v->started = 1u;
        }
    alpha_smp_idle_wait (v, 5000u);
    }
alpha_smp_drain_pending (v);
return NULL;
}

void alpha_smp_start_secondaries (void)
{
uint32 i;
alpha_smp_init ();
for (i = 1u; i < alpha_ncpus && i < ALPHA_MAX_CPUS; i++) {
    ALPHA_VCPU *v = &alpha_vcpus[i];
    if (v->thread_alive)
        continue;
    atomic_store_explicit (&v->cpu_astop, 0u, memory_order_release);
    if (pthread_create (&v->thread, NULL, alpha_smp_secondary_entry, v) == 0)
        v->thread_alive = 1u;
    }
}

void alpha_smp_stop_secondaries (void)
{
uint32 i;
for (i = 1u; i < ALPHA_MAX_CPUS; i++) {
    ALPHA_VCPU *v = &alpha_vcpus[i];
    if (!v->thread_alive)
        continue;
    atomic_store_explicit (&v->cpu_astop, 1u, memory_order_release);
    pthread_mutex_lock (&v->idle_mtx);
    pthread_cond_broadcast (&v->idle_cv);
    pthread_mutex_unlock (&v->idle_mtx);
    pthread_join (v->thread, NULL);
    v->thread_alive = 0u;
    atomic_store_explicit (&v->cpu_astop, 0u, memory_order_release);
    }
}

/* Dedicated async storage/network I/O worker thread */
typedef struct {
    alpha_aio_fn fn;
    void        *arg;
} ALPHA_AIO_ITEM;

static pthread_mutex_t alpha_aio_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  alpha_aio_cv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  alpha_aio_done_cv = PTHREAD_COND_INITIALIZER;
static pthread_t       alpha_aio_thread;
static uint32          alpha_aio_started = 0u;
static uint32          alpha_aio_stop = 0u;
static uint32          alpha_aio_busy = 0u;
static uint32          alpha_aio_head = 0u;
static uint32          alpha_aio_tail = 0u;
static uint32          alpha_aio_count = 0u;
static ALPHA_AIO_ITEM  alpha_aio_q[ALPHA_AIO_QUEUE_MAX];

static void *alpha_aio_worker (void *unused)
{
(void) unused;
for (;;) {
    ALPHA_AIO_ITEM item;
    pthread_mutex_lock (&alpha_aio_mtx);
    while (alpha_aio_count == 0u && !alpha_aio_stop)
        pthread_cond_wait (&alpha_aio_cv, &alpha_aio_mtx);
    if (alpha_aio_count == 0u && alpha_aio_stop) {
        pthread_mutex_unlock (&alpha_aio_mtx);
        break;
        }
    item = alpha_aio_q[alpha_aio_tail];
    alpha_aio_tail = (alpha_aio_tail + 1u) % ALPHA_AIO_QUEUE_MAX;
    alpha_aio_count--;
    alpha_aio_busy = 1u;
    pthread_mutex_unlock (&alpha_aio_mtx);

    if (item.fn != NULL)
        item.fn (item.arg);

    pthread_mutex_lock (&alpha_aio_mtx);
    alpha_aio_busy = 0u;
    if (alpha_aio_count == 0u)
        pthread_cond_broadcast (&alpha_aio_done_cv);
    pthread_mutex_unlock (&alpha_aio_mtx);
    }
return NULL;
}

static void alpha_aio_ensure_started (void)
{
if (!alpha_aio_started) {
    alpha_aio_stop = 0u;
    if (pthread_create (&alpha_aio_thread, NULL, alpha_aio_worker, NULL) == 0) {
        alpha_aio_started = 1u;
        atexit (alpha_aio_shutdown);
        }
    }
}

t_bool alpha_aio_submit (alpha_aio_fn fn, void *arg)
{
if (!alpha_aio_enab || fn == NULL)
    return FALSE;
pthread_mutex_lock (&alpha_aio_mtx);
alpha_aio_ensure_started ();
if (!alpha_aio_started || alpha_aio_count >= ALPHA_AIO_QUEUE_MAX) {
    pthread_mutex_unlock (&alpha_aio_mtx);
    /* Caller handles synchronous fallback while preserving its own lock discipline
       (avoids re-locking non-recursive alpha_io_lock when queue is full). */
    return FALSE;
    }
alpha_aio_q[alpha_aio_head].fn = fn;
alpha_aio_q[alpha_aio_head].arg = arg;
alpha_aio_head = (alpha_aio_head + 1u) % ALPHA_AIO_QUEUE_MAX;
alpha_aio_count++;
pthread_cond_signal (&alpha_aio_cv);
pthread_mutex_unlock (&alpha_aio_mtx);
return TRUE;
}

void alpha_aio_drain (void)
{
pthread_mutex_lock (&alpha_aio_mtx);
while (alpha_aio_count > 0u || alpha_aio_busy)
    pthread_cond_wait (&alpha_aio_done_cv, &alpha_aio_mtx);
pthread_mutex_unlock (&alpha_aio_mtx);
}

void alpha_aio_shutdown (void)
{
pthread_t tid;
uint32 joined = 0u;
pthread_mutex_lock (&alpha_aio_mtx);
if (alpha_aio_started) {
    alpha_aio_stop = 1u;
    tid = alpha_aio_thread;
    alpha_aio_started = 0u;
    pthread_cond_broadcast (&alpha_aio_cv);
    joined = 1u;
    }
pthread_mutex_unlock (&alpha_aio_mtx);
if (joined)
    pthread_join (tid, NULL);
}
