/* sparc_cpu.c: SPARC v9 / UltraSPARC-IIi CPU simulator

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
     [SPARCV9] The SPARC Architecture Manual, Version 9 (SPARC International, 1994)
     [US2I]    UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087)
*/

#include "sparc_defs.h"
#include "sparc_jit.h"
#include "simh_blkio.h"
#include <stdlib.h>
#include <string.h>
#if SPARC_HAS_PTHREAD
#include <pthread.h>
#include <time.h>
#include <unistd.h>
/*
 * Phase 3 strict lock hierarchy (outer -> inner; NEVER reverse):
 *   1. sparc_smp_ctl_mtx  (start/stop/join secondary vCPU threads)
 *   2. sparc_io_mtx       (e450 non-RAM MMIO dispatch)
 *   3. sparc_intr_mtx     (per-vCPU mondo mailbox + Psycho IMR/ICR/pending)
 *   4. jit_bitmap_lock    (sparc_jit.c: shared code bitmap + smc_ring)
 *   5. sparc_wake_mtx[i]  (per-vCPU leaf sleep/wake condvar)
 */
static pthread_mutex_t sparc_smp_ctl_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t sparc_io_mtx      = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t sparc_intr_mtx    = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t sparc_wake_mtx[SPARC_MAX_CPUS] = {
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER
};
static pthread_cond_t sparc_wake_cv[SPARC_MAX_CPUS] = {
    PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER,
    PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER
};
static pthread_t sparc_vcpu_thr[SPARC_MAX_CPUS];
static t_bool    sparc_vcpu_thr_live[SPARC_MAX_CPUS];
static t_bool    sparc_atexit_reg = FALSE;
#endif

SPARC_CPU sparc_cpus[SPARC_MAX_CPUS];
uint32 sparc_ncpus = 1u;
uint32 sparc_cpu_clock_hz = SPARC_MACH_CLOCK_HZ;
#if defined(SPARC_MACH_NETRAT1)
uint32 sparc_cpu_ecache_bytes = 2u * 1024u * 1024u;
#else
uint32 sparc_cpu_ecache_bytes = 4u * 1024u * 1024u;
#endif
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
uint32 sparc_e450_mfg_options = 49u; /* [E450SM] 49=Enterprise 450 server, 0=Ultra 450 workstation */
#endif
volatile uint32 sparc_started_cpus = 1u;
volatile uint32 sparc_smp_active = 0u;
volatile t_uint64 sparc_global_tick = 0ULL;
volatile t_bool sparc_halt_req = FALSE;
volatile t_bool sparc_idle_default = FALSE;
uint8 *sparc_mem = NULL;
t_uint64 sparc_mem_size = SPARC_INITMEMSIZE;

static t_stat cpu_ex(t_value *vptr, t_addr addr, UNIT *uptr, int32 sw);
static t_stat cpu_dep(t_value val, t_addr addr, UNIT *uptr, int32 sw);
static t_stat cpu_reset(DEVICE *dptr);
static t_stat cpu_set_size(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat cpu_set_ncpus(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
static t_stat cpu_set_speed(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern void ultra5_prom_init_tree(void);
extern void ultra5_prom_refresh_sram(void);
#elif defined(SPARC_MACH_NETRAT1)
static t_stat cpu_set_netra_speed(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern void ultra5_prom_init_tree(void);
extern void ultra5_prom_refresh_sram(void);
#endif
static t_stat mmu_reset(DEVICE *dptr);
static void sparc_vcpu_init_state(SPARC_CPU *cpu, uint32 mid);

void sparc_intr_lock(void)
{
#if SPARC_HAS_PTHREAD
    pthread_mutex_lock(&sparc_intr_mtx);
#endif
}

void sparc_intr_unlock(void)
{
#if SPARC_HAS_PTHREAD
    pthread_mutex_unlock(&sparc_intr_mtx);
#endif
}

void sparc_io_lock(void)
{
#if SPARC_HAS_PTHREAD
    pthread_mutex_lock(&sparc_io_mtx);
#endif
}

void sparc_io_unlock(void)
{
#if SPARC_HAS_PTHREAD
    pthread_mutex_unlock(&sparc_io_mtx);
#endif
}

t_bool sparc_vcpu_is_online(uint32 mid)
{
    if (mid >= sparc_ncpus || mid >= SPARC_MAX_CPUS)
        return FALSE;
    return __atomic_load_n(&sparc_cpus[mid].cpu_online, __ATOMIC_ACQUIRE) != 0u;
}

static void sparc_update_smp_active(void)
{
    uint32 n_online = 0u, i;
    uint32 prev_smp = __atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED);
    uint32 new_smp;
    for (i = 0u; i < sparc_ncpus && i < SPARC_MAX_CPUS; i++) {
        if (__atomic_load_n(&sparc_cpus[i].cpu_online, __ATOMIC_ACQUIRE) != 0u)
            n_online++;
    }
    new_smp = (sparc_ncpus > 1u && n_online > 1u) ? 1u : 0u;
    if (prev_smp && !new_smp) {
        /* Fold CPU0 tick_offset back into CPU0 tick on SMP 1->0 (P2-2). */
        t_uint64 g = __atomic_load_n(&sparc_global_tick, __ATOMIC_ACQUIRE);
        sparc_cpu.tick = sparc_cpu.tick_npt | ((g + sparc_cpu.tick_offset) & 0x7FFFFFFFFFFFFFFFULL);
        sparc_cpu.tick_offset = 0ULL;
    } else if (!prev_smp && new_smp) {
        /* Anchor global tick to CPU0 on SMP 0->1 (P2-2). */
        __atomic_store_n(&sparc_global_tick, sparc_cpu.tick & 0x7FFFFFFFFFFFFFFFULL, __ATOMIC_RELEASE);
        sparc_cpu.tick_offset = 0ULL;
    }
    __atomic_store_n(&sparc_started_cpus, n_online, __ATOMIC_RELEASE);
    __atomic_store_n(&sparc_smp_active, new_smp, __ATOMIC_RELEASE);
}

static SIM_INLINE t_uint64 sparc_get_tick(const SPARC_CPU *cpu)
{
    if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
        t_uint64 g = __atomic_load_n(&sparc_global_tick, __ATOMIC_ACQUIRE);
        return cpu->tick_npt | ((g + cpu->tick_offset) & 0x7FFFFFFFFFFFFFFFULL);
    }
    return cpu->tick;
}

static SIM_INLINE t_bool sparc_tick_crossed(t_uint64 prev_t, t_uint64 cur_t, t_uint64 cmpr)
{
    t_uint64 p63, c63, m63;
    if (cmpr & (1ULL << 63))
        return FALSE;
    p63 = prev_t & 0x7FFFFFFFFFFFFFFFULL;
    c63 = cur_t & 0x7FFFFFFFFFFFFFFFULL;
    m63 = cmpr & 0x7FFFFFFFFFFFFFFFULL;
    return (m63 != p63) &&
           ((m63 - p63) & 0x7FFFFFFFFFFFFFFFULL) <= ((c63 - p63) & 0x7FFFFFFFFFFFFFFFULL) &&
           (c63 != p63);
}

static void sparc_tick_notify_secondaries(t_uint64 prev_g, t_uint64 cur_g)
{
    uint32 i;
    for (i = 1u; i < sparc_ncpus && i < SPARC_MAX_CPUS; i++) {
        SPARC_CPU *c = &sparc_cpus[i];
        t_uint64 pt, ct;
        t_bool wake = FALSE;
        if (__atomic_load_n(&c->cpu_online, __ATOMIC_ACQUIRE) != 1u)
            continue;
        pt = (prev_g + c->tick_offset) & 0x7FFFFFFFFFFFFFFFULL;
        ct = (cur_g + c->tick_offset) & 0x7FFFFFFFFFFFFFFFULL;
        if (sparc_tick_crossed(pt, ct, c->tick_cmpr)) {
            __atomic_fetch_or(&c->softint, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&c->irq_dirty, 1u, __ATOMIC_RELEASE);
            wake = TRUE;
        }
        if (sparc_tick_crossed(pt, ct, c->stick_cmpr)) {
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
            __atomic_fetch_or(&c->softint, 1u, __ATOMIC_RELEASE);
#else
            __atomic_fetch_or(&c->softint, (1u << 16), __ATOMIC_RELEASE);
#endif
            __atomic_store_n(&c->irq_dirty, 1u, __ATOMIC_RELEASE);
            wake = TRUE;
        }
        if (wake)
            sparc_vcpu_wake(c);
    }
}

UNIT cpu_unit = { UDATA(NULL, UNIT_FIX | UNIT_BINK, SPARC_INITMEMSIZE) };

REG cpu_reg[] = {
    { HRDATAD(PC,       sparc_cpu.pc,         64, "Program counter") },
    { HRDATAD(NPC,      sparc_cpu.npc,        64, "Next program counter") },
    { HRDATAD(PSTATE,   sparc_cpu.pstate,     16, "Processor state") },
    { HRDATAD(CCR,      sparc_cpu.ccr,         8, "Condition codes") },
    { HRDATAD(ASI,      sparc_cpu.asi,         8, "Address space identifier") },
    { HRDATAD(Y,        sparc_cpu.y,          64, "Y register") },
    { HRDATAD(PIL,      sparc_cpu.pil,         4, "Processor interrupt level") },
    { HRDATAD(TL,       sparc_cpu.tl,          3, "Trap level") },
    { HRDATAD(TBA,      sparc_cpu.tba,        64, "Trap base address") },
    { HRDATAD(CWP,      sparc_cpu.cwp,         3, "Current window pointer") },
    { HRDATAD(CANSAVE,  sparc_cpu.cansave,     3, "Cansave windows") },
    { HRDATAD(CANREST,  sparc_cpu.canrestore,  3, "Canrestore windows") },
    { HRDATAD(OTHERWIN, sparc_cpu.otherwin,    3, "Other windows") },
    { HRDATAD(CLEANWIN, sparc_cpu.cleanwin,    3, "Clean windows") },
    { HRDATAD(WSTATE,   sparc_cpu.wstate,      6, "Window state") },
    { HRDATAD(FPRS,     sparc_cpu.fprs,        3, "FP registers state") },
    { HRDATAD(FSR,      sparc_cpu.fsr,        64, "FP state register") },
    { HRDATAD(TICK,     sparc_cpu.tick,       64, "Tick counter") },
    { HRDATAD(TICKCMPR, sparc_cpu.tick_cmpr,  64, "Tick compare") },
    { HRDATAD(STICKCMP, sparc_cpu.stick_cmpr, 64, "Stick compare") },
    { HRDATAD(SOFTINT,  sparc_cpu.softint,    17, "Soft interrupt") },
    { HRDATAD(LSU,      sparc_cpu.lsu_ctrl,   64, "LSU control register") },
    { HRDATAD(G1,       sparc_cpu.r_g_norm[1],64, "Global 1") },
    { HRDATAD(G2,       sparc_cpu.r_g_norm[2],64, "Global 2") },
    { HRDATAD(G3,       sparc_cpu.r_g_norm[3],64, "Global 3") },
    { HRDATAD(G4,       sparc_cpu.r_g_norm[4],64, "Global 4") },
    { HRDATAD(G5,       sparc_cpu.r_g_norm[5],64, "Global 5") },
    { HRDATAD(G6,       sparc_cpu.r_g_norm[6],64, "Global 6") },
    { HRDATAD(G7,       sparc_cpu.r_g_norm[7],64, "Global 7") },
    { DRDATAD(NCPUS,    sparc_ncpus,          32, "Configured CPU count") },
    { DRDATAD(CLKHZ,    sparc_cpu_clock_hz,   32, "Configured CPU clock Hz") },
    { DRDATAD(CPU1ACT,  sparc_cpus[1].cpu_online, 32, "CPU1 online state") },
    { DRDATAD(CPU2ACT,  sparc_cpus[2].cpu_online, 32, "CPU2 online state") },
    { DRDATAD(CPU3ACT,  sparc_cpus[3].cpu_online, 32, "CPU3 online state") },
    { HRDATAD(CPU1PC,   sparc_cpus[1].pc,     64, "CPU1 PC") },
    { HRDATAD(CPU2PC,   sparc_cpus[2].pc,     64, "CPU2 PC") },
    { HRDATAD(CPU3PC,   sparc_cpus[3].pc,     64, "CPU3 PC") },
    { NULL }
};

static void sparc_idle_reset(SPARC_CPU *cpu)
{
    cpu->idle_in_loop = 0u;
    cpu->idle_set_cnt = 0u;
    cpu->idle_match_insns = 0u;
    cpu->idle_sample_accum = 0u;
    cpu->idle_last_mmio_seq = cpu->idle_mmio_seq;
}

static t_stat cpu_set_idle(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    sparc_idle_default = (val != 0);
    sparc_cpu.idle_enabled = sparc_idle_default;
    sparc_idle_reset(&sparc_cpu);
    sparc_cpu.idle_warm_cnt = 0u;
    sparc_cpu.idle_tick_credit = 0ULL;
    sparc_cpu.idle_uart_poll = FALSE;
    return SCPE_OK;
}

static t_stat cpu_show_jit(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
#if SPARC_HAS_ARM64_JIT
    {
        t_uint64 compiled, execs, insns, invals, arena_resets;
        uint32 arena_used;
        sparc_jit_drain_smc(&sparc_cpu);
        sparc_jit_stats(&sparc_cpu, &compiled, &execs, &insns, &invals, &arena_resets, &arena_used);
        fprintf(st, "jit=on idle=%s (compiled=%llu, exec=%llu, insns=%llu, invals=%llu, arena_used=%u/%u, arena_resets=%llu, idle_waits=%llu)",
                sparc_cpu.idle_enabled ? "on" : "off",
                (unsigned long long)compiled, (unsigned long long)execs,
                (unsigned long long)insns, (unsigned long long)invals,
                arena_used, SPARC_JIT_CODE_SIZE,
                (unsigned long long)arena_resets,
                (unsigned long long)sparc_cpu.idle_waits);
    }
#else
    fprintf(st, "jit=off idle=%s (idle_waits=%llu)",
            sparc_cpu.idle_enabled ? "on" : "off",
            (unsigned long long)sparc_cpu.idle_waits);
#endif
    return SCPE_OK;
}

static t_stat cpu_set_ncpus(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 n = (uint32)val;
    (void)uptr; (void)cptr; (void)desc;
    if (n < 1u || n > SPARC_MAX_CPUS)
        return SCPE_ARG;
#if SPARC_MACH_BUS != SPARC_BUS_PSYCHO
    if (n > 1u)
        return SCPE_ARG;
    return SCPE_OK;
#else
    if (sparc_ncpus != n) {
        sparc_smp_stop_all();
        sparc_ncpus = n;
        sparc_update_smp_active();
        ultra5_prom_init_tree();
        {
            uint32 i;
            for (i = 0u; i < SPARC_MAX_CPUS; i++) {
                sparc_utlb_invalidate(&sparc_cpus[i]);
                if (sparc_cpus[i].jit)
                    sparc_jit_invalidate_all(&sparc_cpus[i]);
            }
        }
    }
    return SCPE_OK;
#endif
}

#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
static t_stat cpu_set_speed(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    /* [E450SM] Homogeneous UltraSPARC-II speed/E-cache SKUs. */
    switch (val) {
    case 250: sparc_cpu_clock_hz = 250000000u; sparc_cpu_ecache_bytes = 1u * 1024u * 1024u; break;
    case 300: sparc_cpu_clock_hz = 300000000u; sparc_cpu_ecache_bytes = 2u * 1024u * 1024u; break;
    case 400: sparc_cpu_clock_hz = 400000000u; sparc_cpu_ecache_bytes = 4u * 1024u * 1024u; break;
    case 480: sparc_cpu_clock_hz = 480000000u; sparc_cpu_ecache_bytes = 4u * 1024u * 1024u; break;
    default: return SCPE_ARG;
    }
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat cpu_set_mfg_options(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    if (val != 0 && val != 49)
        return SCPE_ARG;
    sparc_e450_mfg_options = (uint32)val;
    ultra5_prom_init_tree();
    return SCPE_OK;
}
#elif defined(SPARC_MACH_NETRAT1)
static t_stat cpu_set_netra_speed(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    /* [NETRAT1UG] UltraSPARC-IIi 360 MHz (256 KB L2) or 440 MHz (2 MB L2) */
    switch (val) {
    case 360: sparc_cpu_clock_hz = 360000000u; sparc_cpu_ecache_bytes = 256u * 1024u; break;
    case 440: sparc_cpu_clock_hz = 440000000u; sparc_cpu_ecache_bytes = 2u * 1024u * 1024u; break;
    default: return SCPE_ARG;
    }
    ultra5_prom_init_tree();
    return SCPE_OK;
}
#endif

static t_stat cpu_show_cfg(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "cpus=%u online=%u clock=%u MHz ecache=%u KB mem=%llu MB smp=%s",
            sparc_ncpus,
            (unsigned)__atomic_load_n(&sparc_started_cpus, __ATOMIC_RELAXED),
            sparc_cpu_clock_hz / 1000000u,
            sparc_cpu_ecache_bytes / 1024u,
            (unsigned long long)(sparc_mem_size >> 20),
            __atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED) ? "on" : "off");
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
    fprintf(st, " mfg-options=%u (%s)",
            sparc_e450_mfg_options,
            (sparc_e450_mfg_options == 0u) ? "Sun Ultra 450" : "Sun Enterprise 450");
#endif
    return SCPE_OK;
}

MTAB cpu_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, SPARC_MACH_CPU_DESC, NULL, NULL, NULL, NULL, "Display CPU configuration" },
    { MTAB_XTD | MTAB_VDV, 0, "CFG", NULL, NULL, &cpu_show_cfg, NULL, "Display CPU count, clock, E-cache, and memory" },
    { MTAB_XTD | MTAB_VDV, 0, "JIT", NULL, NULL, &cpu_show_jit, NULL, "Display ARM64 JIT statistics" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "1CPU", &cpu_set_ncpus, NULL, NULL, "Configure 1 CPU" },
    { MTAB_XTD | MTAB_VDV, 2, NULL, "2CPU", &cpu_set_ncpus, NULL, NULL, "Configure 2 CPUs (e450)" },
    { MTAB_XTD | MTAB_VDV, 3, NULL, "3CPU", &cpu_set_ncpus, NULL, NULL, "Configure 3 CPUs (e450)" },
    { MTAB_XTD | MTAB_VDV, 4, NULL, "4CPU", &cpu_set_ncpus, NULL, NULL, "Configure 4 CPUs (e450)" },
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
    { MTAB_XTD | MTAB_VDV, 250, NULL, "250MHZ", &cpu_set_speed, NULL, NULL, "UltraSPARC-II 250 MHz (1 MB E-cache)" },
    { MTAB_XTD | MTAB_VDV, 300, NULL, "300MHZ", &cpu_set_speed, NULL, NULL, "UltraSPARC-II 300 MHz (2 MB E-cache)" },
    { MTAB_XTD | MTAB_VDV, 400, NULL, "400MHZ", &cpu_set_speed, NULL, NULL, "UltraSPARC-II 400 MHz (4 MB E-cache)" },
    { MTAB_XTD | MTAB_VDV, 480, NULL, "480MHZ", &cpu_set_speed, NULL, NULL, "UltraSPARC-II 480 MHz (4 MB E-cache)" },
    { MTAB_XTD | MTAB_VDV, 49,  NULL, "SERVER", &cpu_set_mfg_options, NULL, NULL, "Sun Enterprise 450 mode (mfg-options=49)" },
    { MTAB_XTD | MTAB_VDV, 0,   NULL, "WORKSTATION", &cpu_set_mfg_options, NULL, NULL, "Sun Ultra 450 mode (mfg-options=0)" },
#elif defined(SPARC_MACH_NETRAT1)
    { MTAB_XTD | MTAB_VDV, 360, NULL, "360MHZ", &cpu_set_netra_speed, NULL, NULL, "UltraSPARC-IIi 360 MHz (256 KB L2)" },
    { MTAB_XTD | MTAB_VDV, 440, NULL, "440MHZ", &cpu_set_netra_speed, NULL, NULL, "UltraSPARC-IIi 440 MHz (2 MB L2)" },
#endif
    { MTAB_XTD | MTAB_VDV, 1, NULL, "IDLE",   &cpu_set_idle, NULL, NULL, "Enable host CPU idle yielding" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOIDLE", &cpu_set_idle, NULL, NULL, "Disable host CPU idle yielding" },
    { MTAB_XTD | MTAB_VDV, 64,   NULL, "64M",   &cpu_set_size },
    { MTAB_XTD | MTAB_VDV, 128,  NULL, "128M",  &cpu_set_size },
    { MTAB_XTD | MTAB_VDV, 256,  NULL, "256M",  &cpu_set_size },
    { MTAB_XTD | MTAB_VDV, 512,  NULL, "512M",  &cpu_set_size },
    { MTAB_XTD | MTAB_VDV, 1024, NULL, "1024M", &cpu_set_size },
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
    { MTAB_XTD | MTAB_VDV, 2048, NULL, "2048M", &cpu_set_size },
    { MTAB_XTD | MTAB_VDV, 4096, NULL, "4096M", &cpu_set_size },
#endif
    { 0 }
};

static const char *cpu_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_CPU_DESC;
}

static const char *mmu_description(DEVICE *dptr)
{
    (void)dptr;
    return "UltraSPARC 64-entry iTLB / 64-entry dTLB MMU (ASI 0x45/0x50-0x5F)";
}

DEVICE cpu_dev = {
    "CPU", &cpu_unit, cpu_reg, cpu_mod,
    1, 16, 41, 4, 16, 32,
    &cpu_ex, &cpu_dep, &cpu_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &cpu_description
};

static MTAB mmu_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "UltraSPARC 64-entry iTLB / 64-entry dTLB MMU (ASI 0x45/0x50-0x5F)", NULL, NULL, NULL, NULL, "Display MMU configuration" },
    { 0 }
};

UNIT mmu_unit = { UDATA(NULL, 0, 0) };
DEVICE mmu_dev = {
    "MMU", &mmu_unit, NULL, mmu_mod,
    1, 16, 41, 4, 16, 64,
    NULL, NULL, &mmu_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &mmu_description
};

static t_stat cpu_set_size(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    t_uint64 new_sz = (t_uint64)(uint32)val * 1024ULL * 1024ULL;
    uint8 *new_mem;
    uint32 i;
    if (new_sz < (t_uint64)SPARC_MINMEMSIZE || new_sz > (t_uint64)SPARC_MAXMEMSIZE)
        return SCPE_ARG;
    sparc_smp_stop_all();
    ultra5_io_quiesce();
    ultra5_hme_quiesce();
    new_mem = (uint8 *)calloc(1, (size_t)new_sz);
    if (!new_mem)
        return SCPE_MEM;
    free(sparc_mem);
    sparc_mem = new_mem;
    sparc_mem_size = new_sz;
    uptr->capac = (new_sz > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32)new_sz;
    for (i = 0u; i < SPARC_MAX_CPUS; i++) {
        sparc_cpus[i].ram_host_base = sparc_mem;
        sparc_cpus[i].ram_size_bytes = sparc_mem_size;
        sparc_utlb_invalidate(&sparc_cpus[i]);
        sparc_jit_invalidate_all(&sparc_cpus[i]);
    }
    return SCPE_OK;
}

static t_stat cpu_ex(t_value *vptr, t_addr addr, UNIT *uptr, int32 sw)
{
    t_uint64 val = 0;
    if (!sparc_phys_read((t_uint64)addr, 4, &val))
        return SCPE_NXM;
    *vptr = val;
    return SCPE_OK;
}

static t_stat cpu_dep(t_value val, t_addr addr, UNIT *uptr, int32 sw)
{
    if (!sparc_phys_write((t_uint64)addr, 4, (t_uint64)val))
        return SCPE_NXM;
    return SCPE_OK;
}

static t_stat mmu_reset(DEVICE *dptr)
{
    memset(&sparc_cpu.immu, 0, sizeof(sparc_cpu.immu));
    memset(&sparc_cpu.dmmu, 0, sizeof(sparc_cpu.dmmu));
    memset(sparc_cpu.itlb, 0, sizeof(sparc_cpu.itlb));
    memset(sparc_cpu.dtlb, 0, sizeof(sparc_cpu.dtlb));
    sparc_cpu.itlb_rr = 0;
    sparc_cpu.dtlb_rr = 0;
    sparc_cpu.isuper_cnt = 0;
    sparc_cpu.dsuper_cnt = 0;
    sparc_cpu.lsu_ctrl = 0;
    sparc_utlb_invalidate(&sparc_cpu);
    return SCPE_OK;
}

static uint32 trap_hist[512];

static uint32 sparc_pc_trace_interval(void)
{
    static int32 cached = -1;
    if (cached < 0) {
        const char *env = getenv("SPARC_PC_TRACE");
        if (!env || !env[0] || env[0] == '0') {
            cached = 0;
        } else {
            long v = strtol(env, NULL, 0);
            cached = (v <= 1) ? 1000000 : (int32)v;
        }
    }
    return (uint32)cached;
}

static void sparc_vcpu_init_state(SPARC_CPU *cpu, uint32 mid)
{
    struct SPARC_JIT_STATE *saved_jit = cpu->jit;
    t_bool saved_idle = sparc_idle_default;
    memset(cpu, 0, sizeof(*cpu));
    cpu->jit = saved_jit;
    cpu->idle_enabled = saved_idle;
    cpu->ram_host_base = sparc_mem;
    cpu->ram_size_bytes = sparc_mem_size;
    cpu->utlb_igen = 1u;
    cpu->utlb_dgen = 1u;
    cpu->upa_mid = mid;
    cpu->upa_config = ((t_uint64)(mid & 0x1Fu) << 17);
    cpu->gtick_ptr = &sparc_global_tick;
    cpu->pc = 0x1FFF0000020ULL;
    cpu->npc = 0x1FFF0000024ULL;
    cpu->pstate = PSTATE_PRIV | PSTATE_RED | PSTATE_PEF;
    cpu->ver = SPARC_MACH_VER;
    cpu->cleanwin = SPARC_MAXWIN;
    cpu->cansave = SPARC_MAXWIN - 1;
    cpu->tick_cmpr = (1ULL << 63); /* disabled */
    cpu->stick_cmpr = (1ULL << 63); /* disabled */
    cpu->irq_dirty = 1u;
}

static t_stat cpu_reset(DEVICE *dptr)
{
    uint32 i;
#if SPARC_HAS_PTHREAD
    if (!sparc_atexit_reg) {
        atexit(sparc_smp_stop_all);
        sparc_atexit_reg = TRUE;
    }
#endif
    sparc_smp_stop_all();
    ultra5_io_quiesce();
    ultra5_hme_quiesce();
    memset(trap_hist, 0, sizeof(trap_hist));
    if (!sparc_mem) {
        sparc_mem = (uint8 *)calloc(1, (size_t)sparc_mem_size);
        if (!sparc_mem)
            return SCPE_MEM;
    }
    __atomic_store_n(&sparc_global_tick, 0ULL, __ATOMIC_RELEASE);
    for (i = 0u; i < SPARC_MAX_CPUS; i++) {
        sparc_vcpu_init_state(&sparc_cpus[i], i);
        if (i == 0u || sparc_cpus[i].jit != NULL)
            sparc_jit_init(&sparc_cpus[i]);
    }
    sparc_cpus[0].cpu_online = 1u;
    sparc_cpus[0].was_online = 1u;
    sparc_update_smp_active();
    mmu_reset(&mmu_dev);
    sim_brk_types = sim_brk_dflt = SWMASK('E');
    return SCPE_OK;
}

static int sparc_trap_trace_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *ttr = getenv("SPARC_TRAP_TRACE");
        on = (ttr && ttr[0] && ttr[0] != '0') ? 1 : 0;
    }
    return on;
}

void sparc_trap(SPARC_CPU *cpu, uint32 tt)
{
    t_uint64 tstate;
    uint32 tl;

    /* Any trap (IRQ, syscall, page fault, window spill/fill) breaks idle quiescence.
     * Preserve warm idle cache across 100 Hz TICK_INT and its window spill/fills;
     * invalidate immediately on any I/O IRQ, syscall, fault, MMIO, or user mode. */
    cpu->idle_mmio_seq++;
    if (tt != TT_INT_LVL14 && !(tt >= TT_SPILL_0N && tt < TT_SW_TRAP))
        cpu->idle_warm_cnt = 0u;

    if (sparc_pc_trace_interval() != 0u && tt < 512u) {
        trap_hist[tt]++;
        if (tt == TT_IAEX || tt == TT_ILL_INSN || tt == TT_PRIV_OP ||
            tt == TT_DAEX || tt == TT_MEM_ALIGN || tt == TT_PRIV_ACT) {
            static uint32 ex_cnt = 0;
            if (ex_cnt < 30u) {
                ex_cnt++;
                fprintf(stderr,
                        "[TRAP] tt=0x%x pc=0x%llx insn=0x%08x pstate=0x%x tl=%u asi=0x%x dsfar=0x%llx dsfsr=0x%llx isfar=0x%llx isfsr=0x%llx pctx=0x%llx\n",
                        tt, (unsigned long long)cpu->pc, cpu->last_insn, cpu->pstate, cpu->tl, cpu->asi,
                        (unsigned long long)cpu->dmmu.sfar, (unsigned long long)cpu->dmmu.sfsr,
                        (unsigned long long)cpu->immu.sfar, (unsigned long long)cpu->immu.sfsr,
                        (unsigned long long)cpu->dmmu.primary_ctx);
                if (tt == TT_ILL_INSN && cpu->last_insn == 0u) {
                    int ti;
                    uint32 ctx = (cpu->tl > 0) ? 0u : (uint32)(cpu->immu.primary_ctx & 0x1FFFu);
                    for (ti = 0; ti < SPARC_TLB_ENTRIES; ti++) {
                        t_uint64 td = cpu->itlb[ti].data;
                        t_uint64 tg = cpu->itlb[ti].tag;
                        t_uint64 mask;
                        if (!cpu->itlb[ti].valid || !(td & (1ULL << 63))) continue;
                        if (!(td & 1ULL) && ((tg & 0x1FFFull) != ctx)) continue;
                        mask = (((td >> 61) & 3ULL) == 3ULL) ? 0x3FFFFFULL :
                               (((td >> 61) & 3ULL) == 2ULL) ? 0x7FFFFULL :
                               (((td >> 61) & 3ULL) == 1ULL) ? 0xFFFFULL : 0x1FFFULL;
                        if ((tg & ~mask) == (cpu->pc & ~mask)) {
                            t_uint64 pa = (td & 0x000001FFFFFFE000ULL & ~mask) | (cpu->pc & mask);
                            t_uint64 w0 = 0, w1 = 0, w2 = 0;
                            if (pa >= 8ULL) sparc_phys_read(pa - 8ULL, 4, &w0);
                            sparc_phys_read(pa, 4, &w1);
                            sparc_phys_read(pa + 4ULL, 4, &w2);
                            fprintf(stderr,
                                    "  ITLB[%d] tag=0x%llx data=0x%llx pa=0x%llx ram=[0x%08x,0x%08x,0x%08x] o7=0x%llx i7=0x%llx\n",
                                    ti, (unsigned long long)tg, (unsigned long long)td, (unsigned long long)pa,
                                    (uint32)w0, (uint32)w1, (uint32)w2,
                                    (unsigned long long)sparc_get_reg(cpu, 15),
                                    (unsigned long long)sparc_get_reg(cpu, 31));
                            break;
                        }
                    }
                }
            }
        }
    }

    {
        static uint32 trap_trace_cnt = 0;
        if (sparc_trap_trace_on() && (cpu->tba != 0xF0000000ULL || (cpu->pc >= 0xC0000000ULL && cpu->pc < 0xF0000000ULL)) && trap_trace_cnt < 25u) {
            trap_trace_cnt++;
            fprintf(stderr, "[TRAP] tl=%u tt=0x%x pc=0x%llx npc=0x%llx tba=0x%llx sp=0x%llx o7=0x%llx sfar=0x%llx\n",
                    cpu->tl, tt, (unsigned long long)cpu->pc, (unsigned long long)cpu->npc,
                    (unsigned long long)cpu->tba,
                    (unsigned long long)sparc_get_reg(cpu, 14),
                    (unsigned long long)sparc_get_reg(cpu, 15),
                    (unsigned long long)cpu->dmmu.sfar);
        }
    }

    if (cpu->tl >= SPARC_MAXTL) {
        /*
         * RED_state: never call trapping sparc_ifetch_fast() here because if
         * tpc[1] is unmapped in the iTLB, sparc_immu_translate() re-enters
         * sparc_trap() at tl >= SPARC_MAXTL and causes infinite host recursion.
         */
        fprintf(stderr, "[SPARC] RED_state: PC=0x%016llx NPC=0x%016llx new_tt=0x%x (tpc1=0x%llx insn=0x%08x tt1=0x%x sfar=0x%llx o7=0x%llx i7=0x%llx sp=0x%llx)\n",
                (unsigned long long)cpu->pc, (unsigned long long)cpu->npc, tt,
                (unsigned long long)cpu->tpc[1], cpu->last_insn, cpu->tt[1], (unsigned long long)cpu->dmmu.sfar,
                (unsigned long long)sparc_get_reg(cpu, 15),
                (unsigned long long)sparc_get_reg(cpu, 31),
                (unsigned long long)sparc_get_reg(cpu, 14));
        fprintf(stderr, "[SPARC]   trap stack: [1] tt=0x%x tpc=0x%llx [2] tt=0x%x tpc=0x%llx [3] tt=0x%x tpc=0x%llx [4] tt=0x%x tpc=0x%llx [5] tt=0x%x tpc=0x%llx\n",
                cpu->tt[1], (unsigned long long)cpu->tpc[1],
                cpu->tt[2], (unsigned long long)cpu->tpc[2],
                cpu->tt[3], (unsigned long long)cpu->tpc[3],
                cpu->tt[4], (unsigned long long)cpu->tpc[4],
                cpu->tt[5], (unsigned long long)cpu->tpc[5]);
        cpu->pstate |= PSTATE_RED | PSTATE_PRIV;
        cpu->pstate &= ~(PSTATE_IE | PSTATE_AM);
        cpu->tl = SPARC_MAXTL;
        cpu->pc = 0x1FFF0000000ULL + ((t_uint64)TT_RED_EX << 5);
        cpu->npc = cpu->pc + 4;
        cpu->trap_taken = TRUE;
        sparc_halt_req = TRUE;
        return;
    }

    tl = ++cpu->tl;
    tstate = ((t_uint64)(cpu->ccr & 0xFFu) << 32) |
             ((t_uint64)(cpu->asi & 0xFFu) << 24) |
             ((t_uint64)(cpu->pstate & PSTATE_MASK) << 8) |
             (t_uint64)(cpu->cwp & SPARC_MAXWIN);

    cpu->tpc[tl] = cpu->pc;
    cpu->tnpc[tl] = cpu->npc;
    cpu->tstate[tl] = tstate;
    cpu->tt[tl] = tt;

    /*
     * Per [SPARCV9] Sec. 7.5.1 (Trap Processing), taking a trap sets
     * PSTATE.PRIV = 1 and PSTATE.PEF = 1 (FPU present). Leaving PEF clear
     * breaks Linux sparc64's TT_FP_DIS trap handler, which disables user FP
     * via PSTATE.PEF = 0 and then executes VIS fzero inside the trap handler
     * after setting FPRS.FEF = 1, causing nested TT_FP_DIS traps into RED_state.
     */
    cpu->pstate &= ~(PSTATE_IE | PSTATE_AM | PSTATE_AG | PSTATE_MG | PSTATE_IG);
    cpu->pstate |= PSTATE_PRIV | PSTATE_PEF;
    if (cpu->pstate & PSTATE_TLE)
        cpu->pstate |= PSTATE_CLE;
    else
        cpu->pstate &= ~PSTATE_CLE;

    if (tt == TT_INT_VEC)
        cpu->pstate |= PSTATE_IG;
    else if (tt == TT_FAST_IMMU_MISS || tt == TT_FAST_DMMU_MISS || tt == TT_FAST_DMMU_PROT)
        cpu->pstate |= PSTATE_MG;
    else
        cpu->pstate |= PSTATE_AG;

    /* Spill/fill/clean_window traps update CWP [SPARCV9 Ch. 7] */
    if (tt >= TT_SPILL_0N && tt <= 0xBFu)
        cpu->cwp = (cpu->cwp + cpu->cansave + 2u) & SPARC_MAXWIN;
    else if (tt >= TT_FILL_0N && tt <= 0xFFu)
        cpu->cwp = (cpu->cwp - 1u) & SPARC_MAXWIN;
    else if (tt == TT_CLEAN_WIN)
        cpu->cwp = (cpu->cwp + 1u) & SPARC_MAXWIN;

    if (cpu->pstate & PSTATE_RED)
        cpu->pc = 0x1FFF0000000ULL + ((t_uint64)tt << 5);
    else
        cpu->pc = (cpu->tba & ~0x7FFFULL) | ((tl > 1 ? 0x4000ULL : 0ULL)) | ((t_uint64)(tt & 0x1FFu) << 5);
    cpu->npc = cpu->pc + 4;
    sparc_ifetch_invalidate(cpu);
    cpu->trap_taken = TRUE;
}

t_bool sparc_eval_icc_xcc(uint32 ccr, uint32 cond, t_bool use_xcc)
{
    uint32 sh = use_xcc ? 4u : 0u;
    uint32 c = (ccr >> (sh + 0)) & 1u;
    uint32 v = (ccr >> (sh + 1)) & 1u;
    uint32 z = (ccr >> (sh + 2)) & 1u;
    uint32 n = (ccr >> (sh + 3)) & 1u;
    t_bool res = FALSE;

    switch (cond & 7u) {
    case 0: res = FALSE; break;                /* N */
    case 1: res = (z != 0); break;             /* E / Z */
    case 2: res = (z || (n ^ v)); break;       /* LE */
    case 3: res = ((n ^ v) != 0); break;       /* L */
    case 4: res = (c || z); break;             /* LEU */
    case 5: res = (c != 0); break;             /* CS / LU */
    case 6: res = (n != 0); break;             /* NEG */
    case 7: res = (v != 0); break;             /* VS */
    }
    return (cond & 8u) ? !res : res;
}

t_bool sparc_eval_fcc(t_uint64 fsr, uint32 cc, uint32 cond)
{
    static const uint32 shifts[4] = {
        FSR_FCC0_SHIFT, FSR_FCC1_SHIFT, FSR_FCC2_SHIFT, FSR_FCC3_SHIFT
    };
    uint32 fcc = (uint32)((fsr >> shifts[cc & 3u]) & 3u);
    t_bool eq = (fcc == 0), lt = (fcc == 1), gt = (fcc == 2), uo = (fcc == 3);
    t_bool res = FALSE;

    switch (cond & 7u) {
    case 0: res = FALSE; break;              /* FBN  (0) / FBA   (8) */
    case 1: res = lt || gt || uo; break;     /* FBNE (1) / FBE   (9) */
    case 2: res = lt || gt; break;           /* FBLG (2) / FBUE (10) */
    case 3: res = lt || uo; break;           /* FBUL (3) / FBGE (11) */
    case 4: res = lt; break;                 /* FBL  (4) / FBUGE(12) */
    case 5: res = gt || uo; break;           /* FBUG (5) / FBLE (13) */
    case 6: res = gt; break;                 /* FBG  (6) / FBULE(14) */
    case 7: res = uo; break;                 /* FBU  (7) / FBO  (15) */
    }
    return (cond & 8u) ? !res : res;
}

static uint32 compute_add_ccr(t_uint64 a, t_uint64 b, t_uint64 c_in, t_uint64 res)
{
    uint32 ccr = 0;
    uint32 a32 = (uint32)a, b32 = (uint32)b, r32 = (uint32)res;
    t_uint64 s32 = (t_uint64)a32 + (t_uint64)b32 + (c_in & 1ULL);
    uint32 c32 = (uint32)(s32 >> 32) & 1u;
    uint32 v32 = (((a32 ^ r32) & (b32 ^ r32)) >> 31) & 1u;
    t_uint64 sum_ab = a + b;
    uint32 c64 = (sum_ab < a) || ((c_in & 1ULL) && (sum_ab == 0xFFFFFFFFFFFFFFFFULL));
    uint32 v64 = (uint32)((((a ^ res) & (b ^ res)) >> 63) & 1ULL);

    if (r32 >> 31) ccr |= CCR_ICC_N;
    if (r32 == 0)  ccr |= CCR_ICC_Z;
    if (v32)       ccr |= CCR_ICC_V;
    if (c32)       ccr |= CCR_ICC_C;
    if (res >> 63) ccr |= CCR_XCC_N;
    if (res == 0)  ccr |= CCR_XCC_Z;
    if (v64)       ccr |= CCR_XCC_V;
    if (c64)       ccr |= CCR_XCC_C;
    return ccr;
}

static uint32 compute_sub_ccr(t_uint64 a, t_uint64 b, t_uint64 c_in, t_uint64 res)
{
    uint32 ccr = 0;
    uint32 a32 = (uint32)a, b32 = (uint32)b, r32 = (uint32)res;
    uint32 c32 = ((t_uint64)a32 < (t_uint64)b32 + (c_in & 1ULL)) ? 1u : 0u;
    uint32 v32 = (((a32 ^ b32) & (a32 ^ r32)) >> 31) & 1u;
    uint32 c64 = (a < b) || ((c_in & 1ULL) && (a == b));
    uint32 v64 = (uint32)((((a ^ b) & (a ^ res)) >> 63) & 1ULL);

    if (r32 >> 31) ccr |= CCR_ICC_N;
    if (r32 == 0)  ccr |= CCR_ICC_Z;
    if (v32)       ccr |= CCR_ICC_V;
    if (c32)       ccr |= CCR_ICC_C;
    if (res >> 63) ccr |= CCR_XCC_N;
    if (res == 0)  ccr |= CCR_XCC_Z;
    if (v64)       ccr |= CCR_XCC_V;
    if (c64)       ccr |= CCR_XCC_C;
    return ccr;
}

static uint32 compute_logic_ccr(t_uint64 res)
{
    uint32 ccr = 0;
    uint32 r32 = (uint32)res;
    if (r32 >> 31) ccr |= CCR_ICC_N;
    if (r32 == 0)  ccr |= CCR_ICC_Z;
    if (res >> 63) ccr |= CCR_XCC_N;
    if (res == 0)  ccr |= CCR_XCC_Z;
    return ccr;
}

static void exec_branch(SPARC_CPU *cpu, t_bool take, t_bool annul, t_uint64 target)
{
    if (cpu->pstate & PSTATE_AM)
        target &= 0xFFFFFFFFULL;
    if (take) {
        cpu->ctrl_transfer = TRUE;
        cpu->next_pc_val = cpu->npc;
        cpu->next_npc_val = target;
    } else if (annul) {
        cpu->ctrl_transfer = TRUE;
        cpu->next_pc_val = cpu->npc + 4;
        if (cpu->pstate & PSTATE_AM)
            cpu->next_pc_val &= 0xFFFFFFFFULL;
        cpu->next_npc_val = cpu->next_pc_val + 4;
        if (cpu->pstate & PSTATE_AM)
            cpu->next_npc_val &= 0xFFFFFFFFULL;
    }
}

static void exec_format2(SPARC_CPU *cpu, uint32 insn)
{
    uint32 op2 = SPARC_OP2(insn);
    uint32 rd  = SPARC_RD(insn);

    switch (op2) {
    case 0: /* ILLTRAP */
        sparc_trap(cpu, TT_ILL_INSN);
        break;
    case 1: { /* BPcc */
        uint32 cond = SPARC_COND(insn);
        t_bool take = sparc_eval_icc_xcc(cpu->ccr, cond, SPARC_BP_CC1(insn) != 0);
        t_uint64 target = cpu->pc + (SEXT19(insn) << 2);
        if (cond == 8 && SPARC_A(insn)) {
            cpu->ctrl_transfer = TRUE;
            cpu->next_pc_val = (cpu->pstate & PSTATE_AM) ? (target & 0xFFFFFFFFULL) : target;
            cpu->next_npc_val = cpu->next_pc_val + 4;
            if (cpu->pstate & PSTATE_AM)
                cpu->next_npc_val &= 0xFFFFFFFFULL;
        } else {
            exec_branch(cpu, take, SPARC_A(insn) != 0, target);
        }
        break;
    }
    case 2: { /* Bicc */
        uint32 cond = SPARC_COND(insn);
        t_bool take = sparc_eval_icc_xcc(cpu->ccr, cond, FALSE);
        t_uint64 target = cpu->pc + (SEXT22(insn) << 2);
        if (cond == 8 && SPARC_A(insn)) { /* BA,a annuls delay slot */
            cpu->ctrl_transfer = TRUE;
            cpu->next_pc_val = (cpu->pstate & PSTATE_AM) ? (target & 0xFFFFFFFFULL) : target;
            cpu->next_npc_val = cpu->next_pc_val + 4;
            if (cpu->pstate & PSTATE_AM)
                cpu->next_npc_val &= 0xFFFFFFFFULL;
        } else {
            exec_branch(cpu, take, SPARC_A(insn) != 0, target);
        }
        break;
    }
    case 3: { /* BPr */
        t_int64 v = (t_int64)sparc_get_reg(cpu, SPARC_RS1(insn));
        uint32 rcond = (insn >> 25) & 0x7u;
        t_bool take = FALSE;
        t_int64 disp16 = (t_int64)SEXT16((((insn >> 20) & 3u) << 14) | (insn & 0x3FFFu));
        switch (rcond) {
        case 1: take = (v == 0); break;
        case 2: take = (v <= 0); break;
        case 3: take = (v < 0);  break;
        case 5: take = (v != 0); break;
        case 6: take = (v > 0);  break;
        case 7: take = (v >= 0); break;
        default: sparc_trap(cpu, TT_ILL_INSN); return;
        }
        exec_branch(cpu, take, SPARC_A(insn) != 0, cpu->pc + ((t_uint64)disp16 << 2));
        break;
    }
    case 4: /* SETHI / NOP */
        if (rd != 0)
            sparc_set_reg(cpu, rd, (t_uint64)(insn & 0x3FFFFFu) << 10);
        break;
    case 5: { /* FBPfcc */
        uint32 cond = SPARC_COND(insn);
        uint32 cc = (insn >> 20) & 3u;
        t_bool take;
        t_uint64 target;
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        take = sparc_eval_fcc(cpu->fsr, cc, cond);
        target = cpu->pc + (SEXT19(insn) << 2);
        if (cond == 8 && SPARC_A(insn)) {
            cpu->ctrl_transfer = TRUE;
            cpu->next_pc_val = (cpu->pstate & PSTATE_AM) ? (target & 0xFFFFFFFFULL) : target;
            cpu->next_npc_val = cpu->next_pc_val + 4;
            if (cpu->pstate & PSTATE_AM)
                cpu->next_npc_val &= 0xFFFFFFFFULL;
        } else {
            exec_branch(cpu, take, SPARC_A(insn) != 0, target);
        }
        break;
    }
    case 6: { /* FBfcc */
        uint32 cond = SPARC_COND(insn);
        t_bool take;
        t_uint64 target;
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        take = sparc_eval_fcc(cpu->fsr, 0, cond);
        target = cpu->pc + (SEXT22(insn) << 2);
        if (cond == 8 && SPARC_A(insn)) {
            cpu->ctrl_transfer = TRUE;
            cpu->next_pc_val = (cpu->pstate & PSTATE_AM) ? (target & 0xFFFFFFFFULL) : target;
            cpu->next_npc_val = cpu->next_pc_val + 4;
            if (cpu->pstate & PSTATE_AM)
                cpu->next_npc_val &= 0xFFFFFFFFULL;
        } else {
            exec_branch(cpu, take, SPARC_A(insn) != 0, target);
        }
        break;
    }
    default:
        sparc_trap(cpu, TT_ILL_INSN);
        break;
    }
}

static t_uint64 read_pr(SPARC_CPU *cpu, uint32 pr)
{
    switch (pr) {
    case 0:  return cpu->tpc[cpu->tl];
    case 1:  return cpu->tnpc[cpu->tl];
    case 2:  return cpu->tstate[cpu->tl];
    case 3:  return cpu->tt[cpu->tl];
    case 4:  return sparc_get_tick(cpu);
    case 5:  return cpu->tba;
    case 6:  return cpu->pstate;
    case 7:  return cpu->tl;
    case 8:  return cpu->pil;
    case 9:  return cpu->cwp;
    case 10: return cpu->cansave;
    case 11: return cpu->canrestore;
    case 12: return cpu->cleanwin;
    case 13: return cpu->otherwin;
    case 14: return cpu->wstate;
    case 31: return cpu->ver;
    default: return 0;
    }
}

static void write_pr(SPARC_CPU *cpu, uint32 pr, t_uint64 val)
{
    switch (pr) {
    case 0:  cpu->tpc[cpu->tl] = val; break;
    case 1:  cpu->tnpc[cpu->tl] = val; break;
    case 2:  cpu->tstate[cpu->tl] = val; break;
    case 3:  cpu->tt[cpu->tl] = (uint32)(val & 0x1FFu); break;
    case 4:
        if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
            t_uint64 g = __atomic_load_n(&sparc_global_tick, __ATOMIC_ACQUIRE);
            cpu->tick_npt = val & (1ULL << 63);
            cpu->tick_offset = (val & 0x7FFFFFFFFFFFFFFFULL) - (g & 0x7FFFFFFFFFFFFFFFULL);
            /* Never rewind CPU 0's monotonic sparc_global_tick base. */
            if (cpu->upa_mid != 0u)
                cpu->tick = val;
        } else {
            cpu->tick = val;
        }
        break;
    case 5:  cpu->tba = val & ~0x7FFFULL; break;
    case 6:  cpu->pstate = (uint32)(val & PSTATE_MASK); sparc_ifetch_invalidate(cpu); __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE); break;
    case 7:
        if (sparc_trap_trace_on() && cpu->pc >= 0xC0000000ULL && cpu->pc < 0xF0000000ULL)
            (void)val;
        cpu->tl = (uint32)(val & 7u); if (cpu->tl > SPARC_MAXTL) cpu->tl = SPARC_MAXTL; sparc_ifetch_invalidate(cpu); __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE); break;
    case 8:  cpu->pil = (uint32)(val & 0xFu); __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE); break;
    case 9:  cpu->cwp = (uint32)(val & SPARC_MAXWIN); break;
    case 10: cpu->cansave = (uint32)(val & SPARC_MAXWIN); break;
    case 11: cpu->canrestore = (uint32)(val & SPARC_MAXWIN); break;
    case 12: cpu->cleanwin = (uint32)(val & SPARC_MAXWIN); break;
    case 13: cpu->otherwin = (uint32)(val & SPARC_MAXWIN); break;
    case 14: cpu->wstate = (uint32)(val & 0x3Fu); break;
    default: break;
    }
}

static void exec_format3_alu(SPARC_CPU *cpu, uint32 insn)
{
    uint32 op3 = SPARC_OP3(insn);
    uint32 rd  = SPARC_RD(insn);
    uint32 rs1 = SPARC_RS1(insn);
    t_uint64 a = sparc_get_reg(cpu, rs1);
    t_uint64 b = SPARC_I(insn) ? SEXT13(insn) : sparc_get_reg(cpu, SPARC_RS2(insn));
    t_uint64 res = 0;

    switch (op3) {
    case 0x00: res = a + b; sparc_set_reg(cpu, rd, res); break; /* ADD */
    case 0x01: res = a & b; sparc_set_reg(cpu, rd, res); break; /* AND */
    case 0x02: res = a | b; sparc_set_reg(cpu, rd, res); break; /* OR */
    case 0x03: res = a ^ b; sparc_set_reg(cpu, rd, res); break; /* XOR */
    case 0x04: res = a - b; sparc_set_reg(cpu, rd, res); break; /* SUB */
    case 0x05: res = a & ~b; sparc_set_reg(cpu, rd, res); break; /* ANDN */
    case 0x06: res = a | ~b; sparc_set_reg(cpu, rd, res); break; /* ORN */
    case 0x07: res = ~(a ^ b); sparc_set_reg(cpu, rd, res); break; /* XNOR */
    case 0x08: res = a + b + (cpu->ccr & 1u); sparc_set_reg(cpu, rd, res); break; /* ADDC */
    case 0x09: { /* MULX */
        res = a * b;
        sparc_set_reg(cpu, rd, res);
        break;
    }
    case 0x0A: case 0x1A: { /* UMUL / UMULcc */
        t_uint64 p = (t_uint64)(uint32)a * (t_uint64)(uint32)b;
        cpu->y = (uint32)(p >> 32);
        if (op3 == 0x1A) cpu->ccr = compute_logic_ccr(p);
        sparc_set_reg(cpu, rd, p);
        break;
    }
    case 0x0B: case 0x1B: { /* SMUL / SMULcc */
        t_int64 p = (t_int64)(int32)a * (t_int64)(int32)b;
        cpu->y = (uint32)((t_uint64)p >> 32);
        if (op3 == 0x1B) cpu->ccr = compute_logic_ccr((t_uint64)p);
        sparc_set_reg(cpu, rd, (t_uint64)p);
        break;
    }
    case 0x0C: res = a - b - (cpu->ccr & 1u); sparc_set_reg(cpu, rd, res); break; /* SUBC */
    case 0x0D: /* UDIVX */
        if (b == 0) { sparc_trap(cpu, TT_DIV_ZERO); return; }
        sparc_set_reg(cpu, rd, a / b);
        break;
    case 0x0E: case 0x1E: { /* UDIV / UDIVcc */
        t_uint64 num = ((t_uint64)(uint32)cpu->y << 32) | (uint32)a;
        uint32 den = (uint32)b;
        t_bool ovf = FALSE;
        if (den == 0) { sparc_trap(cpu, TT_DIV_ZERO); return; }
        t_uint64 q = num / den;
        if (q > 0xFFFFFFFFULL) { q = 0xFFFFFFFFULL; ovf = TRUE; }
        if (op3 == 0x1E) {
            cpu->ccr = compute_logic_ccr(q);
            if (ovf) cpu->ccr |= CCR_ICC_V;
        }
        sparc_set_reg(cpu, rd, q);
        break;
    }
    case 0x0F: case 0x1F: { /* SDIV / SDIVcc [SPARCV9] A.48 */
        t_int64 num = (t_int64)(((t_uint64)(uint32)cpu->y << 32) | (uint32)a);
        int32 den = (int32)b;
        t_bool ovf = FALSE;
        t_int64 q;
        if (den == 0) { sparc_trap(cpu, TT_DIV_ZERO); return; }
        if (num == (-0x7FFFFFFFFFFFFFFFLL - 1LL) && den == -1) {
            q = 0x7FFFFFFFLL;
            ovf = TRUE;
        } else {
            q = num / den;
            if (q > 0x7FFFFFFFLL) { q = 0x7FFFFFFFLL; ovf = TRUE; }
            if (q < -0x80000000LL) { q = -0x80000000LL; ovf = TRUE; }
        }
        if (op3 == 0x1F) {
            cpu->ccr = compute_logic_ccr((t_uint64)q);
            if (ovf) cpu->ccr |= CCR_ICC_V;
        }
        sparc_set_reg(cpu, rd, (t_uint64)q);
        break;
    }
    case 0x10: res = a + b; cpu->ccr = compute_add_ccr(a, b, 0, res); sparc_set_reg(cpu, rd, res); break; /* ADDcc */
    case 0x11: res = a & b; cpu->ccr = compute_logic_ccr(res); sparc_set_reg(cpu, rd, res); break; /* ANDcc */
    case 0x12: res = a | b; cpu->ccr = compute_logic_ccr(res); sparc_set_reg(cpu, rd, res); break; /* ORcc */
    case 0x13: res = a ^ b; cpu->ccr = compute_logic_ccr(res); sparc_set_reg(cpu, rd, res); break; /* XORcc */
    case 0x14: res = a - b; cpu->ccr = compute_sub_ccr(a, b, 0, res); sparc_set_reg(cpu, rd, res); break; /* SUBcc */
    case 0x15: res = a & ~b; cpu->ccr = compute_logic_ccr(res); sparc_set_reg(cpu, rd, res); break; /* ANDNcc */
    case 0x16: res = a | ~b; cpu->ccr = compute_logic_ccr(res); sparc_set_reg(cpu, rd, res); break; /* ORNcc */
    case 0x17: res = ~(a ^ b); cpu->ccr = compute_logic_ccr(res); sparc_set_reg(cpu, rd, res); break; /* XNORcc */
    case 0x18: { t_uint64 c = cpu->ccr & 1u; res = a + b + c; cpu->ccr = compute_add_ccr(a, b, c, res); sparc_set_reg(cpu, rd, res); break; } /* ADDCcc */
    case 0x1C: { t_uint64 c = cpu->ccr & 1u; res = a - b - c; cpu->ccr = compute_sub_ccr(a, b, c, res); sparc_set_reg(cpu, rd, res); break; } /* SUBCcc */
    case 0x20: case 0x22: { /* TADDcc / TADDccTV [SPARCV9 A.54] */
        uint32 ccr;
        t_bool tag_ovf;
        res = a + b;
        ccr = compute_add_ccr(a, b, 0, res);
        tag_ovf = (((a | b) & 3ULL) != 0ULL) || ((ccr & CCR_ICC_V) != 0u);
        if (op3 == 0x22u && tag_ovf) {
            sparc_trap(cpu, TT_TAG_OVF);
            return;
        }
        cpu->ccr = ccr | (tag_ovf ? CCR_ICC_V : 0u);
        sparc_set_reg(cpu, rd, res);
        break;
    }
    case 0x21: case 0x23: { /* TSUBcc / TSUBccTV [SPARCV9 A.59] */
        uint32 ccr;
        t_bool tag_ovf;
        res = a - b;
        ccr = compute_sub_ccr(a, b, 0, res);
        tag_ovf = (((a | b) & 3ULL) != 0ULL) || ((ccr & CCR_ICC_V) != 0u);
        if (op3 == 0x23u && tag_ovf) {
            sparc_trap(cpu, TT_TAG_OVF);
            return;
        }
        cpu->ccr = ccr | (tag_ovf ? CCR_ICC_V : 0u);
        sparc_set_reg(cpu, rd, res);
        break;
    }
    case 0x24: { /* MULScc [SPARCV9 A.36] */
        uint32 n_xor_v = (((cpu->ccr & CCR_ICC_N) != 0u) ^ ((cpu->ccr & CCR_ICC_V) != 0u)) ? 1u : 0u;
        uint32 op1 = (n_xor_v << 31) | ((uint32)a >> 1);
        uint32 op2 = (cpu->y & 1ULL) ? (uint32)b : 0u;
        t_uint64 sum = (t_uint64)op1 + (t_uint64)op2;
        cpu->y = (t_uint64)((((uint32)a & 1u) << 31) | (((uint32)cpu->y) >> 1));
        cpu->ccr = compute_add_ccr((t_uint64)op1, (t_uint64)op2, 0, sum);
        sparc_set_reg(cpu, rd, (t_uint64)(uint32)sum);
        break;
    }
    case 0x2D: /* SDIVX [SPARCV9 Table 32] */
        if (b == 0) { sparc_trap(cpu, TT_DIV_ZERO); return; }
        if ((t_int64)a == (-0x7FFFFFFFFFFFFFFFLL - 1LL) && (t_int64)b == -1LL)
            sparc_set_reg(cpu, rd, (t_uint64)(-0x7FFFFFFFFFFFFFFFLL - 1LL));
        else
            sparc_set_reg(cpu, rd, (t_uint64)((t_int64)a / (t_int64)b));
        break;
    case 0x25: /* SLL / SLLX */
        if ((insn >> 12) & 1u)
            sparc_set_reg(cpu, rd, a << (b & 0x3Fu));
        else
            sparc_set_reg(cpu, rd, a << (b & 0x1Fu));
        break;
    case 0x26: /* SRL / SRLX */
        if ((insn >> 12) & 1u)
            sparc_set_reg(cpu, rd, a >> (b & 0x3Fu));
        else
            sparc_set_reg(cpu, rd, (t_uint64)((uint32)a >> (b & 0x1Fu)));
        break;
    case 0x27: /* SRA / SRAX */
        if ((insn >> 12) & 1u)
            sparc_set_reg(cpu, rd, (t_uint64)((t_int64)a >> (b & 0x3Fu)));
        else
            sparc_set_reg(cpu, rd, (t_uint64)(t_int64)((int32)a >> (b & 0x1Fu)));
        break;
    case 0x28: /* RD [SPARCV9 A.43, US2I Sec. 11.1] */
        switch (rs1) {
        case 0:  sparc_set_reg(cpu, rd, cpu->y); break;
        case 2:  sparc_set_reg(cpu, rd, cpu->ccr); break;
        case 3:  sparc_set_reg(cpu, rd, cpu->asi); break;
        case 4: {
            t_uint64 tv = sparc_get_tick(cpu);
            if (!(cpu->pstate & PSTATE_PRIV) && (tv & (1ULL << 63))) {
                sparc_trap(cpu, TT_PRIV_OP);
                return;
            }
            sparc_set_reg(cpu, rd, tv);
            break;
        }
        case 5:  sparc_set_reg(cpu, rd, cpu->pc); break;
        case 6:  sparc_set_reg(cpu, rd, cpu->fprs); break;
        case 15: /* MEMBAR / STBAR: full host fence for SPARC TSO ordering [SPARCV9 A.31] */
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            break;
        case 19: sparc_set_reg(cpu, rd, cpu->gsr); break;
        case 20:
        case 21:
            if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
            sparc_set_reg(cpu, rd, 0);
            break;
        case 22:
            if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
            sparc_set_reg(cpu, rd, __atomic_load_n(&cpu->softint, __ATOMIC_ACQUIRE));
            break;
        case 23:
            if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
            sparc_set_reg(cpu, rd, cpu->tick_cmpr);
            break;
        case 24:
            if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
            sparc_set_reg(cpu, rd, sparc_get_tick(cpu));       /* [US2E] STICK */
            break;
        case 25:
            if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
            sparc_set_reg(cpu, rd, cpu->stick_cmpr); /* [US2E] STICK_CMPR */
            break;
        default: sparc_set_reg(cpu, rd, 0); break;
        }
        break;
    case 0x2A: /* RDPR */
        if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
        sparc_set_reg(cpu, rd, read_pr(cpu, rs1));
        break;
    case 0x2B: /* FLUSHW */
        if (cpu->cansave < SPARC_MAXWIN - 1) {
            sparc_trap(cpu, cpu->otherwin ? (TT_SPILL_0O + (((cpu->wstate >> 3) & 7u) << 2))
                                           : (TT_SPILL_0N + ((cpu->wstate & 7u) << 2)));
            return;
        }
        break;
    case 0x2C: { /* MOVcc */
        uint32 cc2 = SPARC_CC2(insn), cc1 = SPARC_CC1(insn), cc0 = SPARC_CC0(insn);
        uint32 cond = SPARC_MCOND(insn);
        t_bool take = FALSE;
        t_uint64 mv = SPARC_I(insn) ? SEXT11(insn) : sparc_get_reg(cpu, SPARC_RS2(insn));
        if (cc2) {
            if (cc1 == 1 && cc0 == 0) take = sparc_eval_icc_xcc(cpu->ccr, cond, TRUE);
            else if (cc1 == 0 && cc0 == 0) take = sparc_eval_icc_xcc(cpu->ccr, cond, FALSE);
        } else {
            if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) {
                sparc_trap(cpu, TT_FP_DIS);
                return;
            }
            take = sparc_eval_fcc(cpu->fsr, (cc1 << 1) | cc0, cond);
        }
        if (take) sparc_set_reg(cpu, rd, mv);
        break;
    }
    case 0x2E: { /* POPC */
        t_uint64 v = SPARC_I(insn) ? SEXT13(insn) : sparc_get_reg(cpu, SPARC_RS2(insn));
#if SPARC_HAS_BIT_BUILTINS
        uint32 cnt = (uint32)__builtin_popcountll(v);
#else
        uint32 cnt = 0;
        while (v) { cnt += (uint32)(v & 1ULL); v >>= 1; }
#endif
        sparc_set_reg(cpu, rd, cnt);
        break;
    }
    case 0x2F: { /* MOVr */
        t_int64 v = (t_int64)a;
        uint32 rcond = SPARC_RCOND(insn);
        t_uint64 mv = SPARC_I(insn) ? SEXT10(insn) : sparc_get_reg(cpu, SPARC_RS2(insn));
        t_bool take = FALSE;
        switch (rcond) {
        case 1: take = (v == 0); break;
        case 2: take = (v <= 0); break;
        case 3: take = (v < 0);  break;
        case 5: take = (v != 0); break;
        case 6: take = (v > 0);  break;
        case 7: take = (v >= 0); break;
        default: break;
        }
        if (take) sparc_set_reg(cpu, rd, mv);
        break;
    }
    case 0x30: { /* WR [SPARCV9 A.61, US2I Sec. 11.1] */
        t_uint64 v = a ^ b;
        if (rd >= 20u && rd <= 25u && !(cpu->pstate & PSTATE_PRIV)) {
            sparc_trap(cpu, TT_PRIV_OP);
            return;
        }
        switch (rd) {
        case 0:  cpu->y = v; break;
        case 2:  cpu->ccr = (uint32)(v & 0xFFu); break;
        case 3:  cpu->asi = (uint32)(v & 0xFFu); break;
        case 6:  cpu->fprs = (uint32)(v & 7u); break;
        case 19: cpu->gsr = v; break;
        case 20: __atomic_fetch_or(&cpu->softint, (uint32)(v & 0x1FFFFu), __ATOMIC_RELEASE); __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE); break;
        case 21: __atomic_fetch_and(&cpu->softint, ~(uint32)(v & 0x1FFFFu), __ATOMIC_RELEASE); __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE); break;
        case 22: __atomic_store_n(&cpu->softint, (uint32)(v & 0x1FFFFu), __ATOMIC_RELEASE); __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE); break;
        case 23: cpu->tick_cmpr = v; break;
        case 24:
            if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
                t_uint64 g = __atomic_load_n(&sparc_global_tick, __ATOMIC_ACQUIRE);
                cpu->tick_npt = v & (1ULL << 63);
                cpu->tick_offset = (v & 0x7FFFFFFFFFFFFFFFULL) - (g & 0x7FFFFFFFFFFFFFFFULL);
                if (cpu->upa_mid != 0u)
                    cpu->tick = v;
            } else {
                cpu->tick = v;
            }
            break;       /* [US2E] STICK */
        case 25: cpu->stick_cmpr = v; break; /* [US2E] STICK_CMPR */
        default: break;
        }
        break;
    }
    case 0x31: /* SAVED / RESTORED [SPARCV9 A.45] */
        if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
        if (rd == 0) { /* SAVED */
            cpu->cansave++;
            if (cpu->otherwin == 0) cpu->canrestore--;
            else cpu->otherwin--;
        } else if (rd == 1) { /* RESTORED */
            cpu->canrestore++;
            if (cpu->otherwin == 0) cpu->cansave--;
            else cpu->otherwin--;
            if (cpu->cleanwin < SPARC_MAXWIN)
                cpu->cleanwin++;
        }
        break;
    case 0x32: /* WRPR */
        if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
        write_pr(cpu, rd, a ^ b);
        break;
    case 0x34: sparc_exec_fpop1(cpu, insn); break;
    case 0x35: sparc_exec_fpop2(cpu, insn); break;
    case 0x36: sparc_exec_vis(cpu, insn); break;
    case 0x37: { /* IMPDEP2: clean-room PROM hypercall */
        t_uint64 pre_pc = cpu->pc;
        sparc_prom_hypercall(cpu, insn & 0x1FFFu);
        if (cpu->pc != pre_pc) {
            sparc_ifetch_invalidate(cpu);
            cpu->trap_taken = TRUE;
        }
        break;
    }
    case 0x38: { /* JMPL */
        t_uint64 target = a + b;
        if (cpu->pstate & PSTATE_AM) target &= 0xFFFFFFFFULL;
        if (target & 3ULL) { sparc_trap(cpu, TT_MEM_ALIGN); return; }
        sparc_set_reg(cpu, rd, cpu->pc);
        cpu->ctrl_transfer = TRUE;
        cpu->next_pc_val = cpu->npc;
        cpu->next_npc_val = target;
        break;
    }
    case 0x39: { /* RETURN */
        t_uint64 target = a + b;
        if (cpu->canrestore == 0) {
            sparc_trap(cpu, cpu->otherwin ? (TT_FILL_0O + (((cpu->wstate >> 3) & 7u) << 2))
                                          : (TT_FILL_0N + ((cpu->wstate & 7u) << 2)));
            return;
        }
        if (cpu->pstate & PSTATE_AM) target &= 0xFFFFFFFFULL;
        if (target & 3ULL) { sparc_trap(cpu, TT_MEM_ALIGN); return; }
        cpu->cwp = (cpu->cwp - 1u) & SPARC_MAXWIN;
        cpu->canrestore--;
        cpu->cansave++;
        cpu->ctrl_transfer = TRUE;
        cpu->next_pc_val = cpu->npc;
        cpu->next_npc_val = target;
        break;
    }
    case 0x3A: { /* Tcc */
        t_bool take = sparc_eval_icc_xcc(cpu->ccr, SPARC_COND(insn), SPARC_CC1(insn) != 0);
        if (take) {
            uint32 sw_tt = (uint32)((a + b) & 0x7Fu);
            sparc_trap(cpu, TT_SW_TRAP + sw_tt);
        }
        break;
    }
    case 0x3B: /* FLUSH: drain queued cross-vCPU SMC invalidations [SPARCV9 A.18] */
        sparc_ifetch_invalidate(cpu);
        sparc_jit_drain_smc(cpu);
        break;
    case 0x3C: { /* SAVE */
        t_uint64 sum = a + b;
        if (cpu->cansave == 0) {
            sparc_trap(cpu, cpu->otherwin ? (TT_SPILL_0O + (((cpu->wstate >> 3) & 7u) << 2))
                                          : (TT_SPILL_0N + ((cpu->wstate & 7u) << 2)));
            return;
        }
        if (cpu->cleanwin - cpu->canrestore == 0) {
            sparc_trap(cpu, TT_CLEAN_WIN);
            return;
        }
        cpu->cwp = (cpu->cwp + 1u) & SPARC_MAXWIN;
        cpu->cansave--;
        cpu->canrestore++;
        sparc_set_reg(cpu, rd, sum);
        break;
    }
    case 0x3D: { /* RESTORE */
        t_uint64 sum = a + b;
        if (cpu->canrestore == 0) {
            sparc_trap(cpu, cpu->otherwin ? (TT_FILL_0O + (((cpu->wstate >> 3) & 7u) << 2))
                                          : (TT_FILL_0N + ((cpu->wstate & 7u) << 2)));
            return;
        }
        cpu->cwp = (cpu->cwp - 1u) & SPARC_MAXWIN;
        cpu->canrestore--;
        cpu->cansave++;
        sparc_set_reg(cpu, rd, sum);
        break;
    }
    case 0x3E: { /* DONE / RETRY */
        uint32 tl = cpu->tl;
        t_uint64 ts;
        if (!(cpu->pstate & PSTATE_PRIV)) { sparc_trap(cpu, TT_PRIV_OP); return; }
        if (tl == 0) { sparc_trap(cpu, TT_ILL_INSN); return; }
        ts = cpu->tstate[tl];
        cpu->ccr = (uint32)((ts >> 32) & 0xFFu);
        cpu->asi = (uint32)((ts >> 24) & 0xFFu);
        cpu->pstate = (uint32)((ts >> 8) & PSTATE_MASK);
        cpu->cwp = (uint32)(ts & SPARC_MAXWIN);
        cpu->ctrl_transfer = TRUE;
        if (SPARC_RD(insn) == 0) { /* DONE */
            cpu->next_pc_val = cpu->tnpc[tl];
            cpu->next_npc_val = cpu->tnpc[tl] + 4;
        } else { /* RETRY */
            cpu->next_pc_val = cpu->tpc[tl];
            cpu->next_npc_val = cpu->tnpc[tl];
        }
        if (cpu->pstate & PSTATE_AM) {
            cpu->next_pc_val &= 0xFFFFFFFFULL;
            cpu->next_npc_val &= 0xFFFFFFFFULL;
        }
        cpu->tl = tl - 1u;
        sparc_ifetch_invalidate(cpu);
        __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
        break;
    }
    default:
        sparc_trap(cpu, TT_ILL_INSN);
        break;
    }
}

static void sparc_exec_atomic_rmw(SPARC_CPU *cpu, uint32 op_kind, t_uint64 addr,
                                  uint32 asi, uint32 size, t_uint64 cmp_val,
                                  t_uint64 swp_val, uint32 rd)
{
    /* op_kind: 0=LDSTUB(1B), 1=SWAP(4B), 2=CASA(4B), 3=CASXA(8B) */
    t_uint64 pa = 0ULL;
    t_bool le = FALSE, nofault = FALSE;
    if (size > 1u && (addr & (t_uint64)(size - 1u)) != 0ULL) {
        sparc_mem_align_trap(cpu, addr, asi, TRUE, TT_MEM_ALIGN);
        return;
    }
    if (!sparc_dmmu_translate(cpu, addr, asi, TRUE, &le, &nofault, &pa))
        return;
    if (sparc_mem && pa <= sparc_mem_size && (t_uint64)size <= sparc_mem_size - pa) {
        t_uint64 old_val = 0ULL;
        t_bool wrote = TRUE;
        switch (op_kind) {
        case 0u: { /* LDSTUB / LDSTUBA (1 B) */
            uint8 old8 = __atomic_exchange_n((uint8 *)(sparc_mem + pa), 0xFFu, __ATOMIC_SEQ_CST);
            old_val = old8;
            break;
        }
        case 1u: { /* SWAP / SWAPA (4 B) */
            uint32 des = (uint32)swp_val;
            uint32 des_m = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap32(des) : des;
            uint32 old_m = __atomic_exchange_n((uint32 *)(sparc_mem + pa), des_m, __ATOMIC_SEQ_CST);
            old_val = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap32(old_m) : old_m;
            break;
        }
        case 2u: { /* CASA (4 B) */
            uint32 exp = (uint32)cmp_val;
            uint32 des = (uint32)swp_val;
            uint32 exp_m = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap32(exp) : exp;
            uint32 des_m = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap32(des) : des;
            wrote = __atomic_compare_exchange_n((uint32 *)(sparc_mem + pa), &exp_m, des_m,
                                                0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            old_val = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap32(exp_m) : exp_m;
            break;
        }
        case 3u: { /* CASXA (8 B) */
            t_uint64 exp_m = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap64(cmp_val) : cmp_val;
            t_uint64 des_m = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap64(swp_val) : swp_val;
            wrote = __atomic_compare_exchange_n((t_uint64 *)(sparc_mem + pa), &exp_m, des_m,
                                                0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            old_val = (SPARC_HOST_LITTLE_ENDIAN && !le) ? __builtin_bswap64(exp_m) : exp_m;
            break;
        }
        }
        if (wrote)
            sparc_jit_invalidate_phys(pa, size);
        sparc_set_reg(cpu, rd, old_val);
        return;
    }
    /* Non-RAM fallback (MMIO is serialized under sparc_io_mtx when SMP active). */
    {
        t_uint64 val = 0ULL;
        if (sparc_asi_load(cpu, addr, asi, size, &val)) {
            if (op_kind == 0u) {
                if (sparc_asi_store(cpu, addr, asi, 1u, 0xFFu))
                    sparc_set_reg(cpu, rd, (uint8)val);
            } else if (op_kind == 1u) {
                if (sparc_asi_store(cpu, addr, asi, 4u, (uint32)swp_val))
                    sparc_set_reg(cpu, rd, (uint32)val);
            } else if (op_kind == 2u) {
                if ((uint32)val == (uint32)cmp_val && !sparc_asi_store(cpu, addr, asi, 4u, (uint32)swp_val))
                    return;
                sparc_set_reg(cpu, rd, (uint32)val);
            } else {
                if (val == cmp_val && !sparc_asi_store(cpu, addr, asi, 8u, swp_val))
                    return;
                sparc_set_reg(cpu, rd, val);
            }
        }
    }
}

static void exec_format3_mem(SPARC_CPU *cpu, uint32 insn)
{
    uint32 op3 = SPARC_OP3(insn);
    uint32 rd  = SPARC_RD(insn);
    t_uint64 addr = sparc_get_reg(cpu, SPARC_RS1(insn));
    if (op3 != 0x3Cu && op3 != 0x3Eu) /* CASA/CASXA use [rs1] only; rs2 is compare value [SPARCV9 A.9] */
        addr += (SPARC_I(insn) ? SEXT13(insn) : sparc_get_reg(cpu, SPARC_RS2(insn)));
    t_bool use_asi = (op3 & 0x10u) != 0;
    uint32 asi = use_asi ? (SPARC_I(insn) ? cpu->asi : SPARC_ASI(insn)) : ((cpu->tl > 0) ? ASI_N : ASI_P);
    t_uint64 val = 0;

    if (cpu->pstate & PSTATE_AM)
        addr &= 0xFFFFFFFFULL;

    switch (op3) {
    case 0x00: case 0x10: /* LDUW / LDUWA */
        if (sparc_asi_load(cpu, addr, asi, 4, &val)) sparc_set_reg(cpu, rd, (uint32)val);
        break;
    case 0x01: case 0x11: /* LDUB / LDUBA */
        if (sparc_asi_load(cpu, addr, asi, 1, &val)) sparc_set_reg(cpu, rd, (uint8)val);
        break;
    case 0x02: case 0x12: /* LDUH / LDUHA */
        if (sparc_asi_load(cpu, addr, asi, 2, &val)) sparc_set_reg(cpu, rd, (uint16)val);
        break;
    case 0x03: case 0x13: /* LDD / LDDA */
        if (op3 == 0x13 && (asi == ASI_NUCLEUS_QUAD_LDD || asi == ASI_NUCLEUS_QUAD_LDD_L ||
                            asi == ASI_QUAD_LDD_PHYS || asi == ASI_QUAD_LDD_PHYS_L)) {
            /* UltraSPARC 128-bit atomic quad load (used by Solaris 10+ sun4u TSB miss handlers) [US2I] */
            uint32 eff_asi = (asi == ASI_NUCLEUS_QUAD_LDD) ? ASI_N :
                             (asi == ASI_NUCLEUS_QUAD_LDD_L) ? ASI_NL :
                             (asi == ASI_QUAD_LDD_PHYS) ? ASI_PHYS_USE_EC : ASI_PHYS_USE_EC_L;
            t_uint64 v0 = 0, v1 = 0;
            if (!(cpu->pstate & PSTATE_PRIV)) {
                sparc_trap(cpu, TT_PRIV_ACT);
                break;
            }
            if ((rd & 1u) != 0u) {
                sparc_trap(cpu, TT_ILL_INSN);
                break;
            }
            if ((addr & 0xFULL) != 0ULL) {
                sparc_mem_align_trap(cpu, addr, eff_asi, FALSE, TT_MEM_ALIGN);
                break;
            }
            if (sparc_asi_load(cpu, addr, eff_asi, 8, &v0) &&
                sparc_asi_load(cpu, addr + 8ULL, eff_asi, 8, &v1)) {
                sparc_set_reg(cpu, rd, v0);
                sparc_set_reg(cpu, rd + 1u, v1);
            }
            break;
        }
        if (sparc_asi_load(cpu, addr, asi, 8, &val)) {
            sparc_set_reg(cpu, rd & ~1u, val >> 32);
            sparc_set_reg(cpu, rd | 1u, (uint32)val);
        }
        break;
    case 0x04: case 0x14: /* STW / STWA */
        sparc_asi_store(cpu, addr, asi, 4, (uint32)sparc_get_reg(cpu, rd));
        break;
    case 0x05: case 0x15: /* STB / STBA */
        sparc_asi_store(cpu, addr, asi, 1, (uint8)sparc_get_reg(cpu, rd));
        break;
    case 0x06: case 0x16: /* STH / STHA */
        sparc_asi_store(cpu, addr, asi, 2, (uint16)sparc_get_reg(cpu, rd));
        break;
    case 0x07: case 0x17: /* STD / STDA */
        val = ((t_uint64)(uint32)sparc_get_reg(cpu, rd & ~1u) << 32) | (uint32)sparc_get_reg(cpu, rd | 1u);
        sparc_asi_store(cpu, addr, asi, 8, val);
        break;
    case 0x08: case 0x18: /* LDSW / LDSWA */
        if (sparc_asi_load(cpu, addr, asi, 4, &val)) sparc_set_reg(cpu, rd, SEXT32(val));
        break;
    case 0x09: case 0x19: /* LDSB / LDSBA */
        if (sparc_asi_load(cpu, addr, asi, 1, &val)) sparc_set_reg(cpu, rd, (t_uint64)(t_int64)(int8)val);
        break;
    case 0x0A: case 0x1A: /* LDSH / LDSHA */
        if (sparc_asi_load(cpu, addr, asi, 2, &val)) sparc_set_reg(cpu, rd, (t_uint64)(t_int64)(int16)val);
        break;
    case 0x0B: case 0x1B: /* LDX / LDXA */
        if (sparc_asi_load(cpu, addr, asi, 8, &val)) sparc_set_reg(cpu, rd, val);
        break;
    case 0x0D: case 0x1D: /* LDSTUB / LDSTUBA (host-atomic) */
        sparc_exec_atomic_rmw(cpu, 0u, addr, asi, 1u, 0ULL, 0xFFULL, rd);
        break;
    case 0x0E: case 0x1E: /* STX / STXA */
        sparc_asi_store(cpu, addr, asi, 8, sparc_get_reg(cpu, rd));
        break;
    case 0x0F: case 0x1F: /* SWAP / SWAPA (host-atomic) */
        sparc_exec_atomic_rmw(cpu, 1u, addr, asi, 4u, 0ULL, (uint32)sparc_get_reg(cpu, rd), rd);
        break;
    case 0x20: case 0x30: /* LDF / LDFA */
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        if (sparc_asi_load(cpu, addr, asi, 4, &val)) {
            cpu->f[rd & 0x1Fu] = (uint32)val;
            cpu->fprs |= FPRS_DL;
        }
        break;
    case 0x21: /* LDFSR / LDXFSR */
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        if (rd == 0) {
            if (sparc_asi_load(cpu, addr, asi, 4, &val))
                cpu->fsr = (cpu->fsr & ~0xFFFFFFFFULL) | (uint32)val;
        } else if (rd == 1) {
            if (sparc_asi_load(cpu, addr, asi, 8, &val))
                cpu->fsr = val;
        }
        break;
    case 0x23: case 0x33: { /* LDDF / LDDFA (including 64-byte VIS block load) [SPARCV9 A.26] */
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        if (use_asi && (asi == ASI_BLK_P || asi == ASI_BLK_S || asi == ASI_BLK_AIUP || asi == ASI_BLK_AIUS ||
                        asi == ASI_BLK_PL || asi == ASI_BLK_SL || asi == ASI_BLK_AIUP_L || asi == ASI_BLK_AIUS_L)) {
            uint32 base_idx = SPARC_DFREG(rd);
            if (sparc_asi_blk_load(cpu, addr, asi, base_idx))
                cpu->fprs |= (base_idx < 32) ? FPRS_DL : FPRS_DU;
        } else {
            if (asi < 0x80u && !(cpu->pstate & PSTATE_PRIV)) {
                sparc_trap(cpu, TT_PRIV_ACT);
                break;
            }
            if ((addr & 3ULL) != 0ULL) {
                sparc_mem_align_trap(cpu, addr, asi, FALSE, TT_MEM_ALIGN);
                break;
            }
            if ((addr & 7ULL) != 0ULL) {
                sparc_mem_align_trap(cpu, addr, asi, FALSE, TT_LDDF_ALIGN);
                break;
            }
            if (sparc_asi_load(cpu, addr, asi, 8, &val)) {
                uint32 idx = SPARC_DFREG(rd);
                cpu->f[idx] = (uint32)(val >> 32);
                cpu->f[idx + 1] = (uint32)val;
                cpu->fprs |= (idx < 32) ? FPRS_DL : FPRS_DU;
            }
        }
        break;
    }
    case 0x24: case 0x34: /* STF / STFA */
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        sparc_asi_store(cpu, addr, asi, 4, cpu->f[rd & 0x1Fu]);
        break;
    case 0x25: /* STFSR / STXFSR */
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        if (rd == 0)
            sparc_asi_store(cpu, addr, asi, 4, (uint32)cpu->fsr);
        else if (rd == 1)
            sparc_asi_store(cpu, addr, asi, 8, cpu->fsr);
        break;
    case 0x27: case 0x37: { /* STDF / STDFA (including 64-byte VIS block store and PST8/16/32) */
        if (!(cpu->pstate & PSTATE_PEF) || !(cpu->fprs & FPRS_FEF)) { sparc_trap(cpu, TT_FP_DIS); return; }
        if (use_asi && ((asi >= 0xC0u && asi <= 0xC5u) || (asi >= 0xC8u && asi <= 0xCDu))) {
            t_uint64 base = sparc_get_reg(cpu, SPARC_RS1(insn));
            uint32 mask = (uint32)sparc_get_reg(cpu, SPARC_RS2(insn));
            uint32 idx = SPARC_DFREG(rd);
            t_bool le = (asi >= 0xC8u);
            t_bool sec = (asi & 1u) != 0;
            uint32 st_asi = le ? (sec ? 0x89u : 0x88u) : (sec ? ASI_S : ASI_P);
            uint32 kind = (asi >> 1) & 3u;
            uint32 i;
            if (cpu->pstate & PSTATE_AM) base &= 0xFFFFFFFFULL;
            val = ((t_uint64)cpu->f[idx] << 32) | (t_uint64)cpu->f[idx + 1];
            if (kind == 0) {
                for (i = 0; i < 8; i++) {
                    uint32 bit = le ? i : (7u - i);
                    if ((mask & (1u << bit)) && !sparc_asi_store(cpu, base + i, st_asi, 1, (val >> (bit * 8u)) & 0xFFu))
                        break;
                }
            } else if (kind == 1) {
                for (i = 0; i < 4; i++) {
                    uint32 bit = le ? i : (3u - i);
                    if ((mask & (1u << bit)) && !sparc_asi_store(cpu, base + i * 2u, st_asi, 2, (val >> (bit * 16u)) & 0xFFFFu))
                        break;
                }
            } else if (kind == 2) {
                for (i = 0; i < 2; i++) {
                    uint32 bit = le ? i : (1u - i);
                    if ((mask & (1u << bit)) && !sparc_asi_store(cpu, base + i * 4u, st_asi, 4, (val >> (bit * 32u)) & 0xFFFFFFFFu))
                        break;
                }
            }
        } else if (use_asi && (asi == ASI_BLK_P || asi == ASI_BLK_S || asi == ASI_BLK_AIUP || asi == ASI_BLK_AIUS ||
                        asi == ASI_BLK_PL || asi == ASI_BLK_SL || asi == ASI_BLK_AIUP_L || asi == ASI_BLK_AIUS_L ||
                        asi == ASI_BLK_COMMIT_P || asi == ASI_BLK_COMMIT_S)) {
            uint32 base_idx = SPARC_DFREG(rd);
            sparc_asi_blk_store(cpu, addr, asi, base_idx);
        } else {
            uint32 idx = SPARC_DFREG(rd);
            if (asi < 0x80u && !(cpu->pstate & PSTATE_PRIV)) {
                sparc_trap(cpu, TT_PRIV_ACT);
                break;
            }
            if ((addr & 3ULL) != 0ULL) {
                sparc_mem_align_trap(cpu, addr, asi, TRUE, TT_MEM_ALIGN);
                break;
            }
            if ((addr & 7ULL) != 0ULL) {
                sparc_mem_align_trap(cpu, addr, asi, TRUE, TT_STDF_ALIGN);
                break;
            }
            val = ((t_uint64)cpu->f[idx] << 32) | (t_uint64)cpu->f[idx + 1];
            sparc_asi_store(cpu, addr, asi, 8, val);
        }
        break;
    }
    case 0x2D: /* PREFETCH / PREFETCHA */
    case 0x3D:
        break;
    case 0x3C: { /* CASA (host-atomic) */
        t_uint64 cmp = (uint32)sparc_get_reg(cpu, SPARC_RS2(insn));
        t_uint64 swp = (uint32)sparc_get_reg(cpu, rd);
        sparc_exec_atomic_rmw(cpu, 2u, addr, asi, 4u, cmp, swp, rd);
        break;
    }
    case 0x3E: { /* CASXA (host-atomic) */
        t_uint64 cmp = sparc_get_reg(cpu, SPARC_RS2(insn));
        t_uint64 swp = sparc_get_reg(cpu, rd);
        sparc_exec_atomic_rmw(cpu, 3u, addr, asi, 8u, cmp, swp, rd);
        break;
    }
    default:
        sparc_trap(cpu, TT_ILL_INSN);
        break;
    }
}

void sparc_vcpu_wake(SPARC_CPU *cpu)
{
    uint32 id = (cpu != NULL && cpu->upa_mid < SPARC_MAX_CPUS) ? cpu->upa_mid : 0u;
    __atomic_store_n(&sparc_cpus[id].irq_dirty, 1u, __ATOMIC_RELEASE);
#if SPARC_HAS_PTHREAD
    pthread_mutex_lock(&sparc_wake_mtx[id]);
    pthread_cond_signal(&sparc_wake_cv[id]);
    pthread_mutex_unlock(&sparc_wake_mtx[id]);
#endif
}

void sparc_notify_all_vcpus(void)
{
    uint32 i;
    for (i = 0u; i < sparc_ncpus && i < SPARC_MAX_CPUS; i++)
        sparc_vcpu_wake(&sparc_cpus[i]);
}

/* [US12] Ch. 7: Cross-call mondo delivery under target IRQ mutex + wake. */
void sparc_xcall_send(SPARC_CPU *target, t_uint64 d0, t_uint64 d1, t_uint64 d2)
{
    if (target == NULL)
        return;
    sparc_intr_lock();
    target->intr_data[0] = d0;
    target->intr_data[1] = d1;
    target->intr_data[2] = d2;
    target->intr_rx_reg |= (1ULL << 5);
    __atomic_store_n(&target->irq_dirty, 1u, __ATOMIC_RELEASE);
    sparc_intr_unlock();
    sparc_vcpu_wake(target);
}

static SIM_INLINE t_uint64 sparc_idle_mix64(t_uint64 h, t_uint64 v)
{
    h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    return h;
}

static t_uint64 sparc_idle_state_hash(const SPARC_CPU *cpu)
{
    const t_uint64 *g = (cpu->pstate & PSTATE_IG) ? cpu->r_g_intr :
                        (cpu->pstate & PSTATE_MG) ? cpu->r_g_mmu :
                        (cpu->pstate & PSTATE_AG) ? cpu->r_g_alt :
                                                    cpu->r_g_norm;
    const t_uint64 *ow = cpu->regwin[(cpu->cwp + 1u) & SPARC_MAXWIN];
    const t_uint64 *lw = cpu->regwin[cpu->cwp & SPARC_MAXWIN];
    t_uint64 h = 0xCBF29CE484222325ULL;
    uint32 i;

    h = sparc_idle_mix64(h, ((t_uint64)cpu->cwp) |
                            ((t_uint64)cpu->cansave << 8) |
                            ((t_uint64)cpu->canrestore << 16) |
                            ((t_uint64)cpu->ccr << 24) |
                            ((t_uint64)cpu->pstate << 32));
    h = sparc_idle_mix64(h, cpu->dmmu.primary_ctx);
    for (i = 1u; i < 8u; i++)
        h = sparc_idle_mix64(h, g[i]);
    for (i = 0u; i < 8u; i++)
        h = sparc_idle_mix64(h, ow[i]);
    for (i = 0u; i < 16u; i++)
        h = sparc_idle_mix64(h, lw[i]);
    return h;
}

static SIM_INLINE t_bool sparc_idle_eligible(const SPARC_CPU *cpu)
{
    return (cpu->idle_enabled &&
            (cpu->pstate & PSTATE_PRIV) &&
            (cpu->pstate & PSTATE_IE) &&
            cpu->pil == 0u &&
            cpu->tl == 0u &&
            (__atomic_load_n(&cpu->softint, __ATOMIC_RELAXED) & 0x1FFFFu) == 0u &&
            (cpu->intr_rx_reg & (1ULL << 5)) == 0ULL &&
            !__atomic_load_n(&cpu->irq_dirty, __ATOMIC_RELAXED) &&
            !simh_blkio_has_done() &&
            simh_blkio_pending_count() == 0u &&
            !ultra5_io_has_active_cmd() &&
            !(cpu->tick_cmpr & (1ULL << 63)));
}

static void sparc_cpu_idle_wait(SPARC_CPU *cpu, t_bool from_uart_poll)
{
    t_uint64 cur_tick = sparc_get_tick(cpu);
    t_bool have_tick = ((cpu->tick_cmpr & (1ULL << 63)) == 0ULL);
    t_bool have_stick = ((cpu->stick_cmpr & (1ULL << 63)) == 0ULL);
    t_uint64 tick_delta = have_tick ? ((cpu->tick_cmpr - cur_tick) & 0x7FFFFFFFFFFFFFFFULL) : 0ULL;
    t_uint64 stick_delta = have_stick ? ((cpu->stick_cmpr - cur_tick) & 0x7FFFFFFFFFFFFFFFULL) : 0ULL;
    t_uint64 min_delta = 0ULL;
    t_uint64 sleep_us = from_uart_poll ? 1000ULL : 8000ULL;
    uint32 id = (cpu->upa_mid < SPARC_MAX_CPUS) ? cpu->upa_mid : 0u;

    if (sim_interval <= 0 || sparc_halt_req || stop_cpu)
        return;

    if (have_tick || have_stick) {
        if (have_tick && have_stick)
            min_delta = (tick_delta < stick_delta) ? tick_delta : stick_delta;
        else
            min_delta = have_tick ? tick_delta : stick_delta;

        if (!from_uart_poll) {
            t_uint64 max_8ms_ticks = ((t_uint64)sparc_cpu_clock_hz * 8ULL) / 1000ULL;
            t_uint64 need_ticks;
            /*
             * If wall-clock overshoot credit from the prior coalesced sleep already
             * covers min_delta, advance tick strictly to tick_cmpr and raise TICK_INT
             * immediately without sleeping again (preserves 1.0x guest clock rate).
             */
            if (min_delta == 0ULL || cpu->idle_tick_credit >= min_delta) {
                if (min_delta > 0ULL) {
                    if (id == 0u) {
                        t_uint64 prev_g = cpu->tick;
                        cpu->tick += min_delta;
                        if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
                            __atomic_store_n(&sparc_global_tick, cpu->tick & 0x7FFFFFFFFFFFFFFFULL, __ATOMIC_RELEASE);
                            sparc_tick_notify_secondaries(prev_g, cpu->tick);
                        }
                    }
                    cpu->idle_tick_credit -= min_delta;
                }
                if (have_tick && tick_delta <= min_delta)
                    __atomic_fetch_or(&cpu->softint, 1u, __ATOMIC_RELEASE);
                if (have_stick && stick_delta <= min_delta) {
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
                    __atomic_fetch_or(&cpu->softint, 1u, __ATOMIC_RELEASE);
#else
                    __atomic_fetch_or(&cpu->softint, (1u << 16), __ATOMIC_RELEASE);
#endif
                }
                __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                sparc_idle_reset(cpu);
                return;
            }
            need_ticks = min_delta - cpu->idle_tick_credit;
            if (need_ticks < max_8ms_ticks) {
                t_uint64 rem_us = (need_ticks * 1000000ULL) / (t_uint64)sparc_cpu_clock_hz;
                if (rem_us < sleep_us)
                    sleep_us = rem_us;
            }
        }
    }

    if (id == 0u && !from_uart_poll && sim_clock_queue != NULL && sim_clock_queue != QUEUE_LIST_END) {
        double next_ev_us = sim_activate_time_usecs(sim_clock_queue);
        if (next_ev_us > 0.0 && next_ev_us < (double)sleep_us)
            sleep_us = (t_uint64)next_ev_us;
    }

    if (id == 0u && __atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
        /* Cap CPU0 sleep to 1 ms while any secondary is online & running (P1-3). */
        uint32 si;
        for (si = 1u; si < sparc_ncpus && si < SPARC_MAX_CPUS; si++) {
            if (__atomic_load_n(&sparc_cpus[si].cpu_online, __ATOMIC_ACQUIRE) == 1u) {
                if (sleep_us > 1000ULL)
                    sleep_us = 1000ULL;
                break;
            }
        }
    }

    if (sleep_us < 1000ULL)
        sleep_us = 1000ULL;
    else if (sleep_us > 8000ULL)
        sleep_us = 8000ULL;

    cpu->idle_waits++;
#if SPARC_HAS_PTHREAD
    {
        struct timespec ts_start, ts_end;
        t_uint64 elapsed_ns = 0ULL;

        clock_gettime(CLOCK_MONOTONIC, &ts_start);

        pthread_mutex_lock(&sparc_wake_mtx[id]);
        if (!__atomic_load_n(&cpu->irq_dirty, __ATOMIC_ACQUIRE) &&
            !sparc_halt_req && !stop_cpu &&
            !__atomic_load_n(&cpu->vcpu_stop, __ATOMIC_ACQUIRE) &&
            (id != 0u || (!simh_blkio_has_done() &&
                          simh_blkio_pending_count() == 0u &&
                          !ultra5_io_has_active_cmd())) &&
            __atomic_load_n(&cpu->smc_head, __ATOMIC_ACQUIRE) ==
            __atomic_load_n(&cpu->smc_tail, __ATOMIC_RELAXED)) {
#if defined(__APPLE__)
            struct timespec ts_rel;
            ts_rel.tv_sec = (time_t)(sleep_us / 1000000ULL);
            ts_rel.tv_nsec = (long)((sleep_us % 1000000ULL) * 1000ULL);
            pthread_cond_timedwait_relative_np(&sparc_wake_cv[id], &sparc_wake_mtx[id], &ts_rel);
#else
            struct timespec ts_dead;
            clock_gettime(CLOCK_REALTIME, &ts_dead);
            ts_dead.tv_nsec += (long)(sleep_us * 1000ULL);
            while (ts_dead.tv_nsec >= 1000000000L) {
                ts_dead.tv_sec += 1;
                ts_dead.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&sparc_wake_cv[id], &sparc_wake_mtx[id], &ts_dead);
#endif
        }
        pthread_mutex_unlock(&sparc_wake_mtx[id]);

        clock_gettime(CLOCK_MONOTONIC, &ts_end);
        if (ts_end.tv_sec > ts_start.tv_sec ||
            (ts_end.tv_sec == ts_start.tv_sec && ts_end.tv_nsec > ts_start.tv_nsec)) {
            t_uint64 dsec = (t_uint64)(ts_end.tv_sec - ts_start.tv_sec);
            if (dsec > 0ULL) {
                t_int64 dnsec = (t_int64)ts_end.tv_nsec - (t_int64)ts_start.tv_nsec;
                elapsed_ns = dsec * 1000000000ULL + (t_uint64)dnsec;
            } else {
                elapsed_ns = (t_uint64)(ts_end.tv_nsec - ts_start.tv_nsec);
            }
            if (elapsed_ns > 50000000ULL)
                elapsed_ns = 50000000ULL;
        }

        if (id == 0u && elapsed_ns > 0ULL) {
            double ips = sim_timer_inst_per_sec();
            if (ips > 0.0 && sim_interval > 0) {
                double dec_d = ips * ((double)elapsed_ns / 1000000000.0);
                int32 dec = (dec_d >= (double)sim_interval) ? sim_interval : (int32)dec_d;
                if (dec > 0)
                    sim_interval -= dec;
            }

            if (have_tick || have_stick) {
                t_uint64 prev_g = cpu->tick;
                t_uint64 add_ticks = (elapsed_ns * (t_uint64)sparc_cpu_clock_hz) / 1000000000ULL;
                t_uint64 total_ticks = add_ticks + (from_uart_poll ? 0ULL : cpu->idle_tick_credit);
                t_uint64 max_credit = ((t_uint64)sparc_cpu_clock_hz * 20ULL) / 1000ULL;
                if (total_ticks >= min_delta) {
                    cpu->tick += min_delta;
                    if (!from_uart_poll) {
                        t_uint64 rem_credit = total_ticks - min_delta;
                        cpu->idle_tick_credit = (rem_credit > max_credit) ? max_credit : rem_credit;
                    }
                    if (have_tick && tick_delta <= min_delta) {
                        __atomic_fetch_or(&cpu->softint, 1u, __ATOMIC_RELEASE); /* TICK_INT */
                        __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                    }
                    if (have_stick && stick_delta <= min_delta) {
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
                        /* [US2E] Hummingbird STICK_CMPR signals SOFTINT[0] (TICK_INT). */
                        __atomic_fetch_or(&cpu->softint, 1u, __ATOMIC_RELEASE);
#else
                        __atomic_fetch_or(&cpu->softint, (1u << 16), __ATOMIC_RELEASE); /* [US2E] STICK_INT */
#endif
                        __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                    }
                    sparc_idle_reset(cpu);
                } else if (total_ticks > 0ULL) {
                    cpu->tick += total_ticks;
                    if (!from_uart_poll)
                        cpu->idle_tick_credit = 0ULL;
                }
                if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED) && cpu->tick != prev_g) {
                    __atomic_store_n(&sparc_global_tick, cpu->tick & 0x7FFFFFFFFFFFFFFFULL, __ATOMIC_RELEASE);
                    sparc_tick_notify_secondaries(prev_g, cpu->tick);
                }
            }
        }
    }
#else
    (void)sleep_us;
#endif
}

static void sparc_idle_warm_record(SPARC_CPU *cpu, t_uint64 pc, t_uint64 h)
{
    uint32 i;
    for (i = 0u; i < (uint32)cpu->idle_warm_cnt; i++) {
        if (cpu->idle_warm_pcs[i] == pc && cpu->idle_warm_hashes[i] == h)
            return;
    }
    if (cpu->idle_warm_cnt < SPARC_IDLE_WARM_MAX) {
        cpu->idle_warm_pcs[cpu->idle_warm_cnt] = pc;
        cpu->idle_warm_hashes[cpu->idle_warm_cnt] = h;
        cpu->idle_warm_cnt++;
    }
}

static t_bool sparc_idle_warm_match(const SPARC_CPU *cpu, t_uint64 pc, t_uint64 h)
{
    uint32 i;
    for (i = 0u; i < (uint32)cpu->idle_warm_cnt; i++) {
        if (cpu->idle_warm_pcs[i] == pc && cpu->idle_warm_hashes[i] == h)
            return TRUE;
    }
    return FALSE;
}

static void sparc_idle_observe(SPARC_CPU *cpu, uint32 span_insns)
{
    t_uint64 pc, h;
    uint32 i, pc_seen = 0u;

    if (!sparc_idle_eligible(cpu)) {
        if (!(cpu->pstate & PSTATE_PRIV)) {
            cpu->idle_tick_credit = 0ULL;
            cpu->idle_warm_cnt = 0u;
        }
        sparc_idle_reset(cpu);
        return;
    }
    if (cpu->idle_mmio_seq != cpu->idle_last_mmio_seq) {
        /* Reset prior candidate orbit, then fall through to record this eligible sample. */
        sparc_idle_reset(cpu);
    }

    pc = cpu->pc;
    if (cpu->pstate & PSTATE_AM)
        pc &= 0xFFFFFFFFULL;
    h = sparc_idle_state_hash(cpu);

    /*
     * Fast re-entry after a no-op 100 Hz TICK_INT: if this exact (pc, state_hash)
     * was already confirmed in the warm idle cache with zero MMIO/non-timer traps
     * in between, re-enter idle after SPARC_IDLE_WARM_INSNS (4K) instead of
     * burning 32K+ instructions re-learning the exact same orbit 100x/sec.
     */
    if (cpu->idle_warm_cnt > 0u && sparc_idle_warm_match(cpu, pc, h)) {
        cpu->idle_match_insns += span_insns;
        if (cpu->idle_in_loop || cpu->idle_match_insns >= SPARC_IDLE_WARM_INSNS) {
            cpu->idle_in_loop = 1u;
            sparc_cpu_idle_wait(cpu, FALSE);
            return;
        }
    }

    /*
     * Track a bounded orbit of (pc, architectural_state_hash) pairs.
     * Supports both period-1 idle loops (Solaris 9 idle()->disp_getwork())
     * and small periodic multi-state idle loops (NetBSD 11.1 idle_loop()
     * period-3 orbit), while rejecting any progressing compute/DELAY() loop
     * once a single PC produces > SPARC_IDLE_PC_HASH_MAX distinct hashes.
     */
    for (i = 0u; i < (uint32)cpu->idle_set_cnt; i++) {
        if (cpu->idle_pcs[i] == pc) {
            if (cpu->idle_hashes[i] == h) {
                cpu->idle_match_insns += span_insns;
                if (cpu->idle_in_loop || cpu->idle_match_insns >= SPARC_IDLE_ENTER_INSNS) {
                    uint32 k;
                    cpu->idle_in_loop = 1u;
                    for (k = 0u; k < (uint32)cpu->idle_set_cnt && cpu->idle_warm_cnt < SPARC_IDLE_WARM_MAX; k++)
                        sparc_idle_warm_record(cpu, cpu->idle_pcs[k], cpu->idle_hashes[k]);
                    sparc_cpu_idle_wait(cpu, FALSE);
                }
                return;
            }
            pc_seen++;
        }
    }

    if (pc_seen >= SPARC_IDLE_PC_HASH_MAX || cpu->idle_set_cnt >= SPARC_IDLE_SET_MAX) {
        /* Progressing register state at same PC or >64-state working set: not idle. */
        sparc_idle_reset(cpu);
        cpu->idle_warm_cnt = 0u;
        cpu->idle_pcs[0] = pc;
        cpu->idle_hashes[0] = h;
        cpu->idle_set_cnt = 1u;
    } else {
        cpu->idle_pcs[cpu->idle_set_cnt] = pc;
        cpu->idle_hashes[cpu->idle_set_cnt] = h;
        cpu->idle_set_cnt++;
    }
}

static void sparc_exec_step(SPARC_CPU *cpu)
{
    uint32 insn = 0;

    if (!sparc_ifetch_fast(cpu, cpu->pc, &insn)) {
        cpu->trap_taken = FALSE;
        return;
    }
    cpu->last_insn = insn;
    cpu->trap_taken = FALSE;
    cpu->ctrl_transfer = FALSE;

    switch (SPARC_OP(insn)) {
    case 0: exec_format2(cpu, insn); break;
    case 1: { /* CALL */
        t_int64 disp30 = (t_int64)(int32)(insn << 2);
        t_uint64 target = cpu->pc + (t_uint64)disp30;
        if (cpu->pstate & PSTATE_AM) target &= 0xFFFFFFFFULL;
        sparc_set_reg(cpu, 15, cpu->pc);
        cpu->ctrl_transfer = TRUE;
        cpu->next_pc_val = cpu->npc;
        cpu->next_npc_val = target;
        break;
    }
    case 2: exec_format3_alu(cpu, insn); break;
    case 3: exec_format3_mem(cpu, insn); break;
    }

    if (!cpu->trap_taken) {
        if (cpu->ctrl_transfer) {
            cpu->pc = cpu->next_pc_val;
            cpu->npc = cpu->next_npc_val;
        } else {
            cpu->pc = cpu->npc;
            cpu->npc = cpu->npc + 4;
            if (cpu->pstate & PSTATE_AM)
                cpu->npc &= 0xFFFFFFFFULL;
        }
    }
    cpu->trap_taken = FALSE;
}

static t_bool sparc_deliver_cpu_irqs(SPARC_CPU *cpu)
{
    if (!(cpu->pstate & PSTATE_IE) || cpu->tl >= SPARC_MAXTL)
        return FALSE;
    if (!__atomic_exchange_n(&cpu->irq_dirty, 0u, __ATOMIC_ACQ_REL))
        return FALSE;
    {
        t_uint64 rx;
        sparc_check_irqs(cpu);
        rx = __atomic_load_n(&cpu->intr_rx_reg, __ATOMIC_ACQUIRE);
        if (rx & (1ULL << 5)) {
            sparc_trap(cpu, TT_INT_VEC);
            cpu->trap_taken = FALSE;
            __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
            return TRUE;
        }
        {
            uint32 s = __atomic_load_n(&cpu->softint, __ATOMIC_ACQUIRE);
            uint32 pending = (s & 0xFFFEu) | ((s & ((1u << 16) | 1u)) ? (1u << 14) : 0u);
            if (pending) {
                int lvl;
                for (lvl = 15; lvl > (int)cpu->pil; lvl--) {
                    if (pending & (1u << lvl)) {
                        sparc_trap(cpu, TT_INT_LVL1 + (uint32)(lvl - 1));
                        cpu->trap_taken = FALSE;
                        __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                        return TRUE;
                    }
                }
            }
        }
    }
    return FALSE;
}

#if SPARC_HAS_PTHREAD
static void *sparc_vcpu_thread(void *arg)
{
    SPARC_CPU *cpu = (SPARC_CPU *)arg;
    uint32 id = cpu->upa_mid;
    t_uint64 prev_tick = sparc_get_tick(cpu);

    while (!__atomic_load_n(&cpu->vcpu_stop, __ATOMIC_ACQUIRE) &&
           !sparc_halt_req && !stop_cpu) {
        uint32 st = __atomic_load_n(&cpu->cpu_online, __ATOMIC_ACQUIRE);
        if (st == 0u)
            break;
        if (st == 2u) { /* SUNW,idle-self */
            pthread_mutex_lock(&sparc_wake_mtx[id]);
            if (__atomic_load_n(&cpu->cpu_online, __ATOMIC_ACQUIRE) == 2u &&
                !__atomic_load_n(&cpu->vcpu_stop, __ATOMIC_ACQUIRE) &&
                !sparc_halt_req && !stop_cpu) {
#if defined(__APPLE__)
                struct timespec ts_rel = { 0, 5000000L };
                pthread_cond_timedwait_relative_np(&sparc_wake_cv[id], &sparc_wake_mtx[id], &ts_rel);
#else
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 5000000L;
                if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
                pthread_cond_timedwait(&sparc_wake_cv[id], &sparc_wake_mtx[id], &ts);
#endif
            }
            pthread_mutex_unlock(&sparc_wake_mtx[id]);
            prev_tick = sparc_get_tick(cpu);
            continue;
        }

        if (sparc_deliver_cpu_irqs(cpu))
            continue;

        if (cpu->idle_enabled && cpu->idle_in_loop && sparc_idle_eligible(cpu)) {
            sparc_cpu_idle_wait(cpu, FALSE);
            prev_tick = sparc_get_tick(cpu);
            continue;
        }

        {
            t_uint64 cur_t = sparc_get_tick(cpu);
            if (cur_t != prev_tick) {
                if (sparc_tick_crossed(prev_tick, cur_t, cpu->tick_cmpr)) {
                    __atomic_fetch_or(&cpu->softint, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                }
                if (sparc_tick_crossed(prev_tick, cur_t, cpu->stick_cmpr)) {
                    __atomic_fetch_or(&cpu->softint, (1u << 16), __ATOMIC_RELEASE);
                    __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                }
                prev_tick = cur_t;
                cpu->tick = cur_t;
            }
        }

#if SPARC_HAS_ARM64_JIT
        if (cpu->jit != NULL && cpu->npc == cpu->pc + 4 &&
            !(cpu->pstate & (PSTATE_RED | PSTATE_CLE)) &&
            (((cpu->lsu_ctrl & LSU_IM) != 0) == ((cpu->lsu_ctrl & LSU_DM) != 0))) {
            int32 max_budget = 4096;
            t_uint64 cur_b = sparc_get_tick(cpu);
            if (!(cpu->tick_cmpr & (1ULL << 63))) {
                t_uint64 rem = (cpu->tick_cmpr - cur_b) & 0x7FFFFFFFFFFFFFFFULL;
                if (rem > 0ULL && rem < (t_uint64)max_budget)
                    max_budget = (int32)rem;
            }
            {
                uint32 n = sparc_jit_exec(cpu, max_budget);
                if (n > 0u) {
                    if (cpu->idle_enabled)
                        sparc_idle_observe(cpu, n);
                    {
                        t_uint64 cur_t = sparc_get_tick(cpu);
                        if (cur_t != prev_tick) {
                            if (sparc_tick_crossed(prev_tick, cur_t, cpu->tick_cmpr)) {
                                __atomic_fetch_or(&cpu->softint, 1u, __ATOMIC_RELEASE);
                                __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                            }
                            if (sparc_tick_crossed(prev_tick, cur_t, cpu->stick_cmpr)) {
                                __atomic_fetch_or(&cpu->softint, (1u << 16), __ATOMIC_RELEASE);
                                __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                            }
                            prev_tick = cur_t;
                            cpu->tick = cur_t;
                        }
                    }
                    continue;
                }
            }
        }
#endif
        sparc_exec_step(cpu);
        if (cpu->idle_enabled)
            sparc_idle_observe(cpu, 1u);
        {
            t_uint64 cur_t = sparc_get_tick(cpu);
            if (cur_t != prev_tick) {
                if (sparc_tick_crossed(prev_tick, cur_t, cpu->tick_cmpr)) {
                    __atomic_fetch_or(&cpu->softint, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                }
                if (sparc_tick_crossed(prev_tick, cur_t, cpu->stick_cmpr)) {
                    __atomic_fetch_or(&cpu->softint, (1u << 16), __ATOMIC_RELEASE);
                    __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
                }
                prev_tick = cur_t;
                cpu->tick = cur_t;
            }
        }
    }
    return NULL;
}

static t_stat sparc_smp_spawn_one(uint32 id)
{
    SPARC_CPU *c = &sparc_cpus[id];
    if (sparc_vcpu_thr_live[id]) {
        __atomic_store_n(&c->vcpu_stop, 1u, __ATOMIC_RELEASE);
        sparc_vcpu_wake(c);
        pthread_join(sparc_vcpu_thr[id], NULL);
        sparc_vcpu_thr_live[id] = FALSE;
    }
    __atomic_store_n(&c->vcpu_stop, 0u, __ATOMIC_RELEASE);
    if (pthread_create(&sparc_vcpu_thr[id], NULL, sparc_vcpu_thread, c) != 0) {
        __atomic_store_n(&c->cpu_online, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&c->was_online, 0u, __ATOMIC_RELEASE);
        sparc_update_smp_active();
        return SCPE_IOERR;
    }
    sparc_vcpu_thr_live[id] = TRUE;
    return SCPE_OK;
}
#endif

t_stat sparc_smp_start_cpu(uint32 cpuid, t_uint64 pc, t_uint64 arg)
{
    SPARC_CPU *c;
    t_uint64 g;
    if (cpuid == 0u || cpuid >= sparc_ncpus || cpuid >= SPARC_MAX_CPUS)
        return SCPE_ARG;
#if SPARC_HAS_PTHREAD
    pthread_mutex_lock(&sparc_smp_ctl_mtx);
    c = &sparc_cpus[cpuid];
    if (sparc_vcpu_thr_live[cpuid]) {
        __atomic_store_n(&c->vcpu_stop, 1u, __ATOMIC_RELEASE);
        sparc_vcpu_wake(c);
        pthread_join(sparc_vcpu_thr[cpuid], NULL);
        sparc_vcpu_thr_live[cpuid] = FALSE;
    }
    /* Sync global tick base from CPU 0 before enabling SMP mode. */
    g = sparc_cpus[0].tick & 0x7FFFFFFFFFFFFFFFULL;
    if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED) == 0u)
        __atomic_store_n(&sparc_global_tick, g, __ATOMIC_RELEASE);
    else
        g = __atomic_load_n(&sparc_global_tick, __ATOMIC_ACQUIRE);

    sparc_vcpu_init_state(c, cpuid);
    /*
     * [OBP3] / [E450SM] SUNW,start-cpu(nodeid, va, arg): Solaris 9 and NetBSD 11.1
     * pass a virtual entry address and expect the secondary CPU to inherit CPU 0's
     * active MMU / locked TLB mappings (when MMU is off, bare-metal stays off).
     */
    c->pc = pc;
    c->npc = pc + 4ULL;
    c->pstate = PSTATE_PRIV | PSTATE_PEF;
    c->tba = (sparc_cpus[0].lsu_ctrl != 0ULL) ? sparc_cpus[0].tba : 0x1FFF0000000ULL;
    c->lsu_ctrl = sparc_cpus[0].lsu_ctrl;
    c->immu = sparc_cpus[0].immu;
    c->dmmu = sparc_cpus[0].dmmu;
    memcpy(c->itlb, sparc_cpus[0].itlb, sizeof(c->itlb));
    memcpy(c->dtlb, sparc_cpus[0].dtlb, sizeof(c->dtlb));
    c->isuper_cnt = sparc_cpus[0].isuper_cnt;
    c->dsuper_cnt = sparc_cpus[0].dsuper_cnt;
    memcpy(c->isuper_idx, sparc_cpus[0].isuper_idx, sizeof(c->isuper_idx));
    memcpy(c->dsuper_idx, sparc_cpus[0].dsuper_idx, sizeof(c->dsuper_idx));
    c->tick = g;
    c->tick_offset = sparc_cpus[0].tick_offset;
    c->tick_npt = sparc_cpus[0].tick_npt;
    c->regwin[1][0] = arg; /* %o0 (cwp == 0 -> out window is regwin[1]) */
    sparc_jit_init(c);
    sparc_utlb_invalidate(c);
    __atomic_store_n(&c->cpu_online, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&c->was_online, 1u, __ATOMIC_RELEASE);
    sparc_update_smp_active();
    {
        t_stat rc = sparc_smp_spawn_one(cpuid);
        pthread_mutex_unlock(&sparc_smp_ctl_mtx);
        return rc;
    }
#else
    (void)c; (void)g; (void)pc; (void)arg;
    return SCPE_ARG;
#endif
}

void sparc_smp_stop_self(SPARC_CPU *cpu)
{
    if (!cpu || cpu->upa_mid == 0u)
        return;
    __atomic_store_n(&cpu->cpu_online, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cpu->was_online, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cpu->vcpu_stop, 1u, __ATOMIC_RELEASE);
    sparc_update_smp_active();
    sparc_vcpu_wake(cpu);
}

void sparc_smp_idle_self(SPARC_CPU *cpu)
{
    if (!cpu || cpu->upa_mid == 0u)
        return;
    __atomic_store_n(&cpu->cpu_online, 2u, __ATOMIC_RELEASE);
    sparc_vcpu_wake(cpu);
}

t_stat sparc_smp_resume_cpu(uint32 cpuid)
{
    if (cpuid == 0u || cpuid >= sparc_ncpus || cpuid >= SPARC_MAX_CPUS)
        return SCPE_ARG;
    if (__atomic_load_n(&sparc_cpus[cpuid].cpu_online, __ATOMIC_ACQUIRE) == 2u) {
        __atomic_store_n(&sparc_cpus[cpuid].cpu_online, 1u, __ATOMIC_RELEASE);
        sparc_vcpu_wake(&sparc_cpus[cpuid]);
    }
    return SCPE_OK;
}

void sparc_smp_pause_all(void)
{
#if SPARC_HAS_PTHREAD
    uint32 i;
    pthread_mutex_lock(&sparc_smp_ctl_mtx);
    for (i = 1u; i < SPARC_MAX_CPUS; i++) {
        if (sparc_vcpu_thr_live[i]) {
            __atomic_store_n(&sparc_cpus[i].vcpu_stop, 1u, __ATOMIC_RELEASE);
            sparc_vcpu_wake(&sparc_cpus[i]);
        }
    }
    for (i = 1u; i < SPARC_MAX_CPUS; i++) {
        if (sparc_vcpu_thr_live[i]) {
            pthread_join(sparc_vcpu_thr[i], NULL);
            sparc_vcpu_thr_live[i] = FALSE;
        }
    }
    if (getenv("SPARC_SMP_TRACE")) {
        for (i = 0u; i < sparc_ncpus && i < SPARC_MAX_CPUS; i++) {
            SPARC_CPU *c = &sparc_cpus[i];
            fprintf(stderr, "[SMP] cpu%u act=%u pc=0x%llx npc=0x%llx pstate=0x%x tl=%u pil=%u tba=0x%llx lsu=0x%llx soft=0x%x irx=0x%llx o0=0x%llx o1=0x%llx o2=0x%llx o3=0x%llx o7=0x%llx g1=0x%llx g4=0x%llx tick=0x%llx\n",
                    i, c->cpu_online, (unsigned long long)c->pc, (unsigned long long)c->npc,
                    c->pstate, c->tl, c->pil, (unsigned long long)c->tba,
                    (unsigned long long)c->lsu_ctrl, c->softint, (unsigned long long)c->intr_rx_reg,
                    (unsigned long long)sparc_get_reg(c, 8),
                    (unsigned long long)sparc_get_reg(c, 9),
                    (unsigned long long)sparc_get_reg(c, 10),
                    (unsigned long long)sparc_get_reg(c, 11),
                    (unsigned long long)sparc_get_reg(c, 15),
                    (unsigned long long)sparc_get_reg(c, 1),
                    (unsigned long long)sparc_get_reg(c, 4),
                    (unsigned long long)sparc_get_tick(c));
            if (i <= 1u && sparc_mem) {
                t_uint64 base = c->pc & ~0xFULL;
                uint32 ti;
                for (ti = 0u; ti < SPARC_TLB_ENTRIES; ti++) {
                    t_uint64 td = c->itlb[ti].data, tg = c->itlb[ti].tag;
                    t_uint64 mask;
                    if (!c->itlb[ti].valid || !(td & (1ULL << 63))) continue;
                    mask = (((td >> 61) & 3ULL) == 3ULL) ? 0x3FFFFFULL :
                           (((td >> 61) & 3ULL) == 2ULL) ? 0x7FFFFULL :
                           (((td >> 61) & 3ULL) == 1ULL) ? 0xFFFFULL : 0x1FFFULL;
                    if ((tg & ~mask) == (base & ~mask)) {
                        t_uint64 pa = (td & 0x000001FFFFFFE000ULL & ~mask) | (base & mask);
                        if (pa + 32ULL <= sparc_mem_size) {
                            uint32 wi;
                            fprintf(stderr, "  code@va=0x%llx(pa=0x%llx):", (unsigned long long)base, (unsigned long long)pa);
                            for (wi = 0u; wi < 8u; wi++) {
                                t_uint64 w = 0ULL;
                                sparc_phys_read(pa + wi * 4u, 4u, &w);
                                fprintf(stderr, " %08x", (uint32)w);
                            }
                            fprintf(stderr, "\n");
                        }
                        break;
                    }
                }
            }
        }
        fflush(stderr);
    }
    pthread_mutex_unlock(&sparc_smp_ctl_mtx);
#endif
}

void sparc_smp_stop_all(void)
{
    uint32 i;
    sparc_smp_pause_all();
    for (i = 1u; i < SPARC_MAX_CPUS; i++) {
        __atomic_store_n(&sparc_cpus[i].cpu_online, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&sparc_cpus[i].was_online, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&sparc_cpus[i].vcpu_stop, 0u, __ATOMIC_RELEASE);
    }
    sparc_update_smp_active();
}

void sparc_smp_resume_all(void)
{
#if SPARC_HAS_PTHREAD
    uint32 i;
    pthread_mutex_lock(&sparc_smp_ctl_mtx);
    for (i = 1u; i < sparc_ncpus && i < SPARC_MAX_CPUS; i++) {
        if (__atomic_load_n(&sparc_cpus[i].was_online, __ATOMIC_ACQUIRE) &&
            !sparc_vcpu_thr_live[i]) {
            if (__atomic_load_n(&sparc_cpus[i].cpu_online, __ATOMIC_ACQUIRE) == 0u)
                __atomic_store_n(&sparc_cpus[i].cpu_online, 1u, __ATOMIC_RELEASE);
            sparc_update_smp_active();
            (void)sparc_smp_spawn_one(i);
        }
    }
    pthread_mutex_unlock(&sparc_smp_ctl_mtx);
#endif
}

t_stat sim_instr(void)
{
    t_stat reason = SCPE_OK;
    uint32 trace_iv = sparc_pc_trace_interval();
    uint32 trace_cnt = 0;
    uint32 smp_tick_poll = 0u;
    sparc_halt_req = FALSE;
    sparc_smp_resume_all();

    while (reason == SCPE_OK) {
        if (sim_interval <= 0) {
            reason = sim_process_event();
            if (reason != SCPE_OK)
                break;
        }

        if (simh_blkio_has_done())
            ultra5_io_poll_done();

        if (sim_brk_summ && sim_brk_test(sparc_cpu.pc, SWMASK('E'))) {
            reason = STOP_IBKPT;
            break;
        }

        if (sparc_deliver_cpu_irqs(&sparc_cpu))
            continue;

#if SPARC_HAS_ARM64_JIT
        if (sparc_cpu.npc == sparc_cpu.pc + 4 && !sim_brk_summ &&
            !(sparc_cpu.pstate & (PSTATE_RED | PSTATE_CLE)) &&
            (((sparc_cpu.lsu_ctrl & LSU_IM) != 0) == ((sparc_cpu.lsu_ctrl & LSU_DM) != 0)) &&
            sim_interval >= (int32)SPARC_JIT_MAX_INSNS) {
            int32 max_budget = sim_interval;
            if (max_budget > 16384)
                max_budget = 16384;
            if (sparc_cpu.idle_enabled) {
                if (sparc_cpu.idle_in_loop &&
                    max_budget > (int32)SPARC_IDLE_RECHECK_BUDGET)
                    max_budget = (int32)SPARC_IDLE_RECHECK_BUDGET;
                else if ((sparc_cpu.idle_set_cnt > 0u || sparc_cpu.idle_warm_cnt > 0u) &&
                         max_budget > (int32)SPARC_IDLE_PROBE_BUDGET)
                    max_budget = (int32)SPARC_IDLE_PROBE_BUDGET;
            }
            if (!(sparc_cpu.tick_cmpr & (1ULL << 63))) {
                t_uint64 ct = sparc_get_tick(&sparc_cpu);
                t_uint64 delta = (sparc_cpu.tick_cmpr - ct) & 0x7FFFFFFFFFFFFFFFULL;
                if (delta <= (t_uint64)SPARC_JIT_MAX_INSNS)
                    max_budget = 0;
                else if (delta < (t_uint64)max_budget)
                    max_budget = (int32)delta;
            }
            if (!(sparc_cpu.stick_cmpr & (1ULL << 63))) {
                t_uint64 ct = sparc_get_tick(&sparc_cpu);
                t_uint64 sdelta = (sparc_cpu.stick_cmpr - ct) & 0x7FFFFFFFFFFFFFFFULL;
                if (sdelta <= (t_uint64)SPARC_JIT_MAX_INSNS)
                    max_budget = 0;
                else if (sdelta < (t_uint64)max_budget)
                    max_budget = (int32)sdelta;
            }
            if (max_budget >= (int32)SPARC_JIT_MAX_INSNS) {
                t_uint64 prev_g = sparc_cpu.tick;
                t_uint64 ct0 = sparc_get_tick(&sparc_cpu);
                t_uint64 pre_delta = (sparc_cpu.tick_cmpr - ct0) & 0x7FFFFFFFFFFFFFFFULL;
                t_uint64 pre_sdelta = (sparc_cpu.stick_cmpr - ct0) & 0x7FFFFFFFFFFFFFFFULL;
                uint32 n = sparc_jit_exec(&sparc_cpu, max_budget);
                if (n > 0u) {
                    sparc_cpu.tick += n;
                    if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
                        __atomic_store_n(&sparc_global_tick, sparc_cpu.tick & 0x7FFFFFFFFFFFFFFFULL, __ATOMIC_RELEASE);
                        sparc_tick_notify_secondaries(prev_g, sparc_cpu.tick);
                    }
                    if (!(sparc_cpu.tick_cmpr & (1ULL << 63)) && pre_delta <= (t_uint64)n) {
                        __atomic_fetch_or(&sparc_cpu.softint, 1u, __ATOMIC_RELEASE); /* TICK_INT */
                        __atomic_store_n(&sparc_cpu.irq_dirty, 1u, __ATOMIC_RELEASE);
                    }
                    if (!(sparc_cpu.stick_cmpr & (1ULL << 63)) && pre_sdelta <= (t_uint64)n) {
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
                        __atomic_fetch_or(&sparc_cpu.softint, 1u, __ATOMIC_RELEASE);
#else
                        __atomic_fetch_or(&sparc_cpu.softint, (1u << 16), __ATOMIC_RELEASE); /* [US2E] STICK_INT */
#endif
                        __atomic_store_n(&sparc_cpu.irq_dirty, 1u, __ATOMIC_RELEASE);
                    }
                    sim_interval -= (int32)n;
                    if (stop_cpu) {
                        extern void ultra5_m64_handle_close(void);
                        ultra5_m64_handle_close();
                        reason = SCPE_STOP;
                        break;
                    }
                    if (sparc_halt_req) {
                        reason = STOP_HALT;
                        break;
                    }
                    if (sparc_cpu.idle_enabled) {
                        if (sparc_cpu.idle_uart_poll) {
                            sparc_cpu.idle_uart_poll = FALSE;
                            sparc_cpu_idle_wait(&sparc_cpu, TRUE);
                        } else {
                            uint32 thresh = sparc_cpu.idle_in_loop ?
                                            SPARC_IDLE_RECHECK_INSNS : SPARC_IDLE_SAMPLE_INSNS;
                            sparc_cpu.idle_sample_accum += n;
                            if (sparc_cpu.idle_sample_accum >= thresh) {
                                uint32 span = sparc_cpu.idle_sample_accum;
                                sparc_cpu.idle_sample_accum = 0u;
                                sparc_idle_observe(&sparc_cpu, span);
                            }
                        }
                    }
                    continue;
                }
            }
        }
#endif

        if (sparc_cpu.idle_enabled && sparc_cpu.idle_uart_poll) {
            sparc_cpu.idle_uart_poll = FALSE;
            sparc_cpu_idle_wait(&sparc_cpu, TRUE);
        }

        sparc_exec_step(&sparc_cpu);

        sparc_cpu.tick++;
        if (__atomic_load_n(&sparc_smp_active, __ATOMIC_RELAXED)) {
            t_uint64 g = sparc_cpu.tick & 0x7FFFFFFFFFFFFFFFULL;
            __atomic_store_n(&sparc_global_tick, g, __ATOMIC_RELEASE);
            if ((++smp_tick_poll & 255u) == 0u)
                sparc_tick_notify_secondaries(g - 256ULL, g);
        }
        if (!(sparc_cpu.tick_cmpr & (1ULL << 63)) &&
            ((sparc_get_tick(&sparc_cpu) & 0x7FFFFFFFFFFFFFFFULL) == (sparc_cpu.tick_cmpr & 0x7FFFFFFFFFFFFFFFULL))) {
            __atomic_fetch_or(&sparc_cpu.softint, 1u, __ATOMIC_RELEASE); /* TICK_INT */
            __atomic_store_n(&sparc_cpu.irq_dirty, 1u, __ATOMIC_RELEASE);
        }
        if (!(sparc_cpu.stick_cmpr & (1ULL << 63)) &&
            ((sparc_get_tick(&sparc_cpu) & 0x7FFFFFFFFFFFFFFFULL) == (sparc_cpu.stick_cmpr & 0x7FFFFFFFFFFFFFFFULL))) {
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
            __atomic_fetch_or(&sparc_cpu.softint, 1u, __ATOMIC_RELEASE);
#else
            __atomic_fetch_or(&sparc_cpu.softint, (1u << 16), __ATOMIC_RELEASE); /* [US2E] STICK_INT */
#endif
            __atomic_store_n(&sparc_cpu.irq_dirty, 1u, __ATOMIC_RELEASE);
        }
        sim_interval--;
        if (sparc_cpu.idle_enabled) {
            uint32 thresh = sparc_cpu.idle_in_loop ?
                            SPARC_IDLE_RECHECK_INSNS : SPARC_IDLE_SAMPLE_INSNS;
            if (++sparc_cpu.idle_sample_accum >= thresh) {
                uint32 span = sparc_cpu.idle_sample_accum;
                sparc_cpu.idle_sample_accum = 0u;
                sparc_idle_observe(&sparc_cpu, span);
            }
        }
        if (trace_iv != 0u && ++trace_cnt >= trace_iv) {
            uint32 ti;
            trace_cnt = 0;
            fprintf(stderr,
                    "[PC] pc=0x%llx npc=0x%llx tba=0x%llx tl=%u pstate=0x%x pil=%u tick=0x%llx cmpr=0x%llx scmpr=0x%llx softint=0x%x irx=0x%llx lsu=0x%llx traps=[",
                    (unsigned long long)sparc_cpu.pc, (unsigned long long)sparc_cpu.npc,
                    (unsigned long long)sparc_cpu.tba, sparc_cpu.tl, sparc_cpu.pstate, sparc_cpu.pil,
                    (unsigned long long)sparc_cpu.tick, (unsigned long long)sparc_cpu.tick_cmpr,
                    (unsigned long long)sparc_cpu.stick_cmpr,
                    sparc_cpu.softint, (unsigned long long)sparc_cpu.intr_rx_reg,
                    (unsigned long long)sparc_cpu.lsu_ctrl);
            for (ti = 0; ti < 512u; ti++) {
                if (trap_hist[ti] != 0u) {
                    fprintf(stderr, "0x%x:%u ", ti, trap_hist[ti]);
                    trap_hist[ti] = 0u;
                }
            }
            fprintf(stderr, "]\n");
            fprintf(stderr,
                    "[REG] insn=0x%08x ccr=0x%x asi=0x%x g=[0x%llx,0x%llx,0x%llx,0x%llx] o=[0x%llx,0x%llx,0x%llx,0x%llx] l=[0x%llx,0x%llx]\n",
                    sparc_cpu.last_insn, sparc_cpu.ccr, sparc_cpu.asi,
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 1),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 2),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 3),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 4),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 8),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 9),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 10),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 11),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 16),
                    (unsigned long long)sparc_get_reg(&sparc_cpu, 17));
            fflush(stderr);
        }
        if (sparc_halt_req) {
            reason = STOP_HALT;
            break;
        }
        if (stop_cpu) {
            extern void ultra5_m64_handle_close(void);
            ultra5_m64_handle_close();
            reason = SCPE_STOP;
            break;
        }
    }

    sparc_smp_pause_all();
    return reason;
}
