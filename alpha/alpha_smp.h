/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_smp.h: Per-vCPU state encapsulation, lock hierarchy, and SMP helpers

   Strict global lock ordering (never acquire in reverse order):
     1. alpha_io_lock       (non-RAM MMIO / DMA / IRQ routing)
     2. alpha_tlb_ipi_lock  (TLB shootdown / cross-CPU IPI & inval rings)
     3. alpha_llsc_lock     (ncpus > 1 LL/SC reservations only; 64B-aligned)
     4. alpha_jit_bm_lock   (cold 0->1 jit_code_bitmap transitions only)

   Invariants:
     - Never hold alpha_io_lock while compiling JIT code or waiting on a vCPU.
     - Never acquire alpha_io_lock while holding JIT/bitmap/llsc locks.
     - Each vCPU owns its own disjoint uTLB, ifetch_page, and JIT code arena.
*/

#ifndef ALPHA_SMP_H_
#define ALPHA_SMP_H_ 0

#include <pthread.h>
#include <stdatomic.h>

#define ALPHA_MAX_CPUS          4u
#define ALPHA_PHYS_INVAL_RING   32u

/* Multi-block fixed-point CPU idle detector bounds (FB-029b) */
#define ALPHA_IDLE_SET_MAX       64u
#define ALPHA_IDLE_PC_HASH_MAX   8u
#define ALPHA_IDLE_WARM_MAX      8u
#define ALPHA_IDLE_SAMPLE_INSNS  4096u
#define ALPHA_IDLE_RECHECK_INSNS 512u
#define ALPHA_IDLE_ENTER_INSNS   32768u
#define ALPHA_IDLE_WARM_INSNS    4096u

#define ALPHA_SHOOTDOWN_I       (1u << 0)
#define ALPHA_SHOOTDOWN_D       (1u << 1)

typedef struct {
    t_uint64 pa;
    t_uint64 len;
} ALPHA_PHYS_INVAL;

typedef struct ALPHA_VCPU {
    uint32   cpu_id;
    uint32   started;
    uint32   halted;

    /* Architectural register & execution state */
    t_uint64 R[32];
    t_uint64 FR[32];
    t_uint64 PC;
    uint32   pc_align;
    t_uint64 trap_mask;
    uint32   trap_summ;
    uint32   fpcr;
    uint32   pcc_l;
    uint32   pcc_h;
    uint32   pcc_enb;
    uint32   lock_flag;
    uint32   vax_flag;
    uint32   intr_summ;
    uint32   pal_mode;
    uint32   dmapen;
    uint32   fpen;
    uint32   itlb_asn;
    uint32   dtlb_asn;
    uint32   itlb_cm;
    uint32   dtlb_cm;
    uint32   dtlb_spage;

    /* Per-vCPU micro-TLB and 8 KB instruction-fetch page cache */
    uint32            utlb_igen;
    uint32            utlb_dgen;
    ALPHA_UTLB_ENTRY  utlb_ifetch[ALPHA_UTLB_SIZE];
    ALPHA_UTLB_ENTRY  utlb_read[ALPHA_UTLB_SIZE];
    ALPHA_UTLB_ENTRY  utlb_write[ALPHA_UTLB_SIZE];
    ALPHA_IFETCH_PAGE ifetch_page;

    /* Private ARM64 JIT state (disjoint arena/cache/chain table per vCPU) */
    void    *jit_state;

    /* Atomic stop / shootdown / IPI / deferred SMC invalidation */
    _Atomic uint32   cpu_astop;
    _Atomic uint32   tlb_shootdown_flags;
    _Atomic uint32   ipi_pending;
    _Atomic uint32   inval_count;
    _Atomic uint32   inval_overflow;
    uint32           inval_head;
    uint32           inval_tail;
    ALPHA_PHYS_INVAL inval_ring[ALPHA_PHYS_INVAL_RING];

    /* Idle parking primitives (used by Phase 3B cond_timedwait) */
    pthread_mutex_t  idle_mtx;
    pthread_cond_t   idle_cv;
    _Atomic uint32   idle_sleeping;
    _Atomic uint32   idle_wake_seq;
    _Atomic uint32   idle_park_us;
    uint32           uart_empty_polls;

    /* Multi-block fixed-point CPU idle detector state (FB-029b) */
    uint8            idle_in_loop;
    uint8            idle_set_cnt;
    uint8            idle_warm_cnt;
    uint32           idle_match_insns;
    uint32           idle_sample_accum;
    uint32           idle_last_mmio_seq;
    t_uint64         idle_pcs[ALPHA_IDLE_SET_MAX];
    t_uint64         idle_hashes[ALPHA_IDLE_SET_MAX];
    t_uint64         idle_warm_pcs[ALPHA_IDLE_WARM_MAX];
    t_uint64         idle_warm_hashes[ALPHA_IDLE_WARM_MAX];
    t_uint64         idle_waits;

    /* Host thread handle (Phase 3B) */
    pthread_t        thread;
    uint32           thread_alive;
} ALPHA_VCPU;

typedef struct {
    _Alignas(64) pthread_mutex_t lock;
    _Atomic uint32 valid;
    uint32   owner_cpu;
    t_uint64 phys_line;
} ALPHA_LLSC_LOCK;

extern uint32 alpha_ncpus;
extern _Atomic uint32 alpha_idle_mmio_seq;
extern ALPHA_VCPU alpha_vcpus[ALPHA_MAX_CPUS];
extern _Thread_local ALPHA_VCPU *alpha_cur_vcpu;

extern pthread_mutex_t alpha_io_lock;
extern pthread_mutex_t alpha_tlb_ipi_lock;
extern ALPHA_LLSC_LOCK alpha_llsc_lock;
extern pthread_mutex_t alpha_jit_bm_lock;

void alpha_smp_init (void);
void alpha_smp_reset_all (void);
ALPHA_VCPU *alpha_smp_cur_vcpu (void);

/* Cross-vCPU SMC & TLB shootdown publication */
void alpha_smp_broadcast_phys_inval (t_uint64 pa, t_uint64 len, uint32 sender_cpu);
void alpha_smp_broadcast_tlb_shootdown (uint32 flags, uint32 sender_cpu);
void alpha_smp_drain_pending (ALPHA_VCPU *vcpu);

/* SMP-safe LL/SC helpers (used when alpha_ncpus > 1) */
t_uint64 alpha_smp_ldl_l (t_uint64 va, uint32 cpu_id);
t_uint64 alpha_smp_ldq_l (t_uint64 va, uint32 cpu_id);
t_uint64 alpha_smp_stl_c (t_uint64 va, t_uint64 val, uint32 cpu_id);
t_uint64 alpha_smp_stq_c (t_uint64 va, t_uint64 val, uint32 cpu_id);

/* Invalidate any pending reservation matching PA range (for DMA/MMIO/stores) */
static inline void alpha_smp_clear_llsc_pa (t_uint64 pa, t_uint64 len)
{
    if (alpha_ncpus <= 1u || len == 0u ||
        atomic_load_explicit (&alpha_llsc_lock.valid, memory_order_acquire) == 0u)
        return;
    pthread_mutex_lock (&alpha_llsc_lock.lock);
    if (atomic_load_explicit (&alpha_llsc_lock.valid, memory_order_relaxed)) {
        t_uint64 p0 = pa & ~63ULL;
        t_uint64 p1 = (pa + len - 1ULL) & ~63ULL;
        if (alpha_llsc_lock.phys_line >= p0 && alpha_llsc_lock.phys_line <= p1)
            atomic_store_explicit (&alpha_llsc_lock.valid, 0u, memory_order_release);
    }
    pthread_mutex_unlock (&alpha_llsc_lock.lock);
}

/* Phase 3B: Secondary vCPU lifecycle, cond_timedwait idle parking, async I/O */
#define ALPHA_AIO_QUEUE_MAX     64u
typedef void (*alpha_aio_fn)(void *arg);

extern uint32 alpha_aio_enab;

void alpha_smp_start_secondaries (void);
void alpha_smp_stop_secondaries (void);
void alpha_smp_idle_wait (ALPHA_VCPU *vcpu, uint32 max_us);
void alpha_idle_reset (ALPHA_VCPU *vcpu);
void alpha_idle_invalidate_warm (ALPHA_VCPU *vcpu);
void alpha_smp_note_uart_poll (uint32 is_empty);
void alpha_smp_note_uart_activity (void);
void alpha_smp_check_idle_park (void);
void alpha_smp_wake_cpu (uint32 cpu_id);
void alpha_smp_wake_all_idle (void);

t_bool alpha_aio_submit (alpha_aio_fn fn, void *arg);
void   alpha_aio_drain (void);
void   alpha_aio_shutdown (void);

#endif /* ALPHA_SMP_H_ */
