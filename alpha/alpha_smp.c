/*
 * Copyright (c) 2026 Richard Fogle
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_smp.c: Per-vCPU state encapsulation, lock hierarchy, and SMP helpers */

#include "alpha_defs.h"
#include <string.h>

uint32 alpha_ncpus = 1u;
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
alpha_llsc_lock.valid = 0u;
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
    }
}

void alpha_smp_broadcast_phys_inval (t_uint64 pa, t_uint64 len, uint32 sender_cpu)
{
uint32 i;

if (alpha_ncpus <= 1u || len == 0u)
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

if (vcpu == NULL)
    return;

sd = atomic_load_explicit (&vcpu->tlb_shootdown_flags, memory_order_acquire);
if (sd != 0u) {
    sd = atomic_exchange_explicit (&vcpu->tlb_shootdown_flags, 0u,
                                   memory_order_acq_rel);
    if (sd & ALPHA_SHOOTDOWN_I)
        alpha_utlb_flush_i ();
    if (sd & ALPHA_SHOOTDOWN_D)
        alpha_utlb_flush_d ();
    }

ovf = atomic_load_explicit (&vcpu->inval_overflow, memory_order_acquire);
cnt = atomic_load_explicit (&vcpu->inval_count, memory_order_acquire);
if (ovf != 0u || cnt != 0u) {
    ALPHA_PHYS_INVAL local[ALPHA_PHYS_INVAL_RING];
    uint32 n = 0u, i;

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
        alpha_utlb_flush ();
        }
    else {
        for (i = 0; i < n; i++)
            alpha_jit_invalidate_phys_local (local[i].pa, local[i].len);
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
    memcpy (&v, (const uint8 *) M + pa, 4u);
    alpha_llsc_lock.valid = 1u;
    alpha_llsc_lock.owner_cpu = cpu_id;
    alpha_llsc_lock.phys_line = pa & ~63ULL;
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
res = M[pa >> 3];
alpha_llsc_lock.valid = 1u;
alpha_llsc_lock.owner_cpu = cpu_id;
alpha_llsc_lock.phys_line = pa & ~63ULL;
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
        alpha_llsc_lock.valid = 0u;
    pthread_mutex_unlock (&alpha_llsc_lock.lock);
    return 0ULL;
    }

pthread_mutex_lock (&alpha_llsc_lock.lock);
if (alpha_llsc_lock.valid &&
    alpha_llsc_lock.owner_cpu == cpu_id &&
    alpha_llsc_lock.phys_line == line) {
    uint32 v = (uint32) (val & M32);
    memcpy ((uint8 *) M + pa, &v, 4u);
    alpha_llsc_lock.valid = 0u;
    ok = TRUE;
    }
else if (alpha_llsc_lock.valid && alpha_llsc_lock.owner_cpu == cpu_id) {
    alpha_llsc_lock.valid = 0u;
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
        alpha_llsc_lock.valid = 0u;
    pthread_mutex_unlock (&alpha_llsc_lock.lock);
    return 0ULL;
    }

pthread_mutex_lock (&alpha_llsc_lock.lock);
if (alpha_llsc_lock.valid &&
    alpha_llsc_lock.owner_cpu == cpu_id &&
    alpha_llsc_lock.phys_line == line) {
    M[pa >> 3] = val;
    alpha_llsc_lock.valid = 0u;
    ok = TRUE;
    }
else if (alpha_llsc_lock.valid && alpha_llsc_lock.owner_cpu == cpu_id) {
    alpha_llsc_lock.valid = 0u;
    }
pthread_mutex_unlock (&alpha_llsc_lock.lock);
if (ok)
    alpha_ifetch_check_store_pa (pa, 8u);
return ok ? 1ULL : 0ULL;
}
