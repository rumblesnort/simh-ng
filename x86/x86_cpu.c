/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_cpu.c: Clean-room Dual Intel Pentium Pro 200 (P6 06/01/09) CPU core
 * for SIMH.
 *
 * Phase 1 scope:
 *   - 2 CPU contexts (BSP APIC ID 0 active, AP APIC ID 1 awaiting INIT/SIPI)
 *   - 32-bit registers (EAX-EDI, EIP, EFLAGS, CR0/CR2/CR3/CR4, GDTR/IDTR/LDTR/TR)
 *   - 0x66/0x67 operand/address-size overrides, FS:/GS: segment overrides
 *   - Full real-mode 8086/186 core (keeps rumblesnort/BIOS POST working)
 *   - P6 0x0F opcodes: CPUID (06/01/09 "GenuineIntel", 1 MB L2 leaf 2), RDTSC,
 *     RDMSR/WRMSR, MOV CRn, CMOVcc, SETcc, Jcc near, MOVZX/MOVSX, BSWAP,
 *     LGDT/LIDT/SGDT/SIDT/SMSW/LMSW, UD2.
 *
 * Implemented strictly from the Intel 64 and IA-32 Architectures Software
 * Developer's Manual (Vol. 1, 2 & 3) and Pentium Pro Family Developer's Manual.
 * Portable C targeting macOS ARM64, Linux ARM64, and Linux x86_64.
 */

#include "x86_defs.h"
#include "x86_acpi.h"
#include "simh_blkio.h"
#include <pthread.h>
#include <setjmp.h>
#include <string.h>
#include <time.h>

static struct {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    _Atomic uint32  seq;
} x86_wake[X86_MAX_CPUS] = {
    { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0u },
    { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0u }
};

static _Atomic t_bool x86_smp_stop = FALSE;
static _Atomic int32  x86_ap_stop_reason = SCPE_OK;
static _Atomic t_bool x86_ap_online = FALSE;
static _Atomic t_bool x86_ap_parked = TRUE;

void x86_cpu_wake (uint32 cpu_id)
{
    if (cpu_id >= X86_MAX_CPUS)
        return;
    atomic_fetch_add_explicit (&x86_wake[cpu_id].seq, 1u, memory_order_acq_rel);
    pthread_mutex_lock (&x86_wake[cpu_id].mu);
    pthread_cond_signal (&x86_wake[cpu_id].cv);
    pthread_mutex_unlock (&x86_wake[cpu_id].mu);
}

static void x86_cpu_wait_hlt (X86_CPU_CTX *ctx, t_uint64 max_wait_ns)
{
    uint32 cpu = ctx->apic_id;
    uint32 seq = atomic_load_explicit (&x86_wake[cpu].seq, memory_order_acquire);
    /* [QA-042-S1] Suppress CPU HLT host sleep while async storage I/O is pending. */
    if (simh_blkio_pending_count () > 0u || simh_blkio_has_done ())
        return;
    if (x86_pic_has_irq (ctx) ||
        x86_io_poll_stop_reason () != SCPE_OK ||
        atomic_load_explicit (&x86_smp_stop, memory_order_acquire))
        return;
    pthread_mutex_lock (&x86_wake[cpu].mu);
    if (atomic_load_explicit (&x86_wake[cpu].seq, memory_order_acquire) == seq &&
        !atomic_load_explicit (&x86_smp_stop, memory_order_acquire)) {
        struct timespec ts;
        clock_gettime (CLOCK_REALTIME, &ts);
        t_uint64 abs_ns = (t_uint64)ts.tv_sec * 1000000000ull + (t_uint64)ts.tv_nsec + max_wait_ns;
        ts.tv_sec  = (time_t)(abs_ns / 1000000000ull);
        ts.tv_nsec = (long)(abs_ns % 1000000000ull);
        pthread_cond_timedwait (&x86_wake[cpu].cv, &x86_wake[cpu].mu, &ts);
    }
    pthread_mutex_unlock (&x86_wake[cpu].mu);
}

X86_SYS x86_sys;
X86_CPU_CTX x86_cpus[X86_MAX_CPUS];
static _Atomic t_bool x86_reset_pending = FALSE; /* i8042 0xFE / port 0x92 bit 0 warm CPU reset */

/* Per-CPU 4096-entry direct-mapped Software TLB (read + write tables) */
static struct {
    X86_TLB_ENTRY rd[X86_TLB_ENTRIES];
    X86_TLB_ENTRY wr[X86_TLB_ENTRIES];
    t_uint64      nonglob_rd[X86_TLB_ENTRIES / 64u]; /* 512 B dirty bitmap for CR4.PGE */
    t_uint64      nonglob_wr[X86_TLB_ENTRIES / 64u];
} x86_tlbs[X86_MAX_CPUS];

void x86_tlb_flush_all (X86_CPU_CTX *ctx)
{
    uint32 c = ctx ? ctx->apic_id : 0u;
    if (c < X86_MAX_CPUS)
        memset (&x86_tlbs[c], 0, sizeof (x86_tlbs[c]));
}

void x86_tlb_flush_all_cpus (void)
{
    for (uint32 c = 0; c < X86_MAX_CPUS; c++)
        atomic_store_explicit (&x86_cpus[c].tlb_flush_all_req, 1u, memory_order_release);
}

/* [INTEL-SDM] Vol. 3 §4.10.2.4: MOV CR3 preserves PTE.G=1 entries when CR4.PGE=1 */
void x86_tlb_flush_nonglobal (X86_CPU_CTX *ctx)
{
    uint32 c = ctx ? ctx->apic_id : 0u;
    if (c >= X86_MAX_CPUS)
        return;
    for (uint32 w = 0; w < (X86_TLB_ENTRIES / 64u); w++) {
        t_uint64 mr = x86_tlbs[c].nonglob_rd[w];
        if (mr) {
            uint32 base = w << 6;
            while (mr) {
                uint32 b = (uint32)__builtin_ctzll (mr);
                x86_tlbs[c].rd[base + b].tag = 0u;
                mr &= mr - 1ull;
            }
            x86_tlbs[c].nonglob_rd[w] = 0ull;
        }
        t_uint64 mw = x86_tlbs[c].nonglob_wr[w];
        if (mw) {
            uint32 base = w << 6;
            while (mw) {
                uint32 b = (uint32)__builtin_ctzll (mw);
                x86_tlbs[c].wr[base + b].tag = 0u;
                mw &= mw - 1ull;
            }
            x86_tlbs[c].nonglob_wr[w] = 0ull;
        }
    }
}

void x86_tlb_flush_wr (X86_CPU_CTX *ctx)
{
    uint32 c = ctx ? ctx->apic_id : 0u;
    if (c < X86_MAX_CPUS) {
        memset (x86_tlbs[c].wr, 0, sizeof (x86_tlbs[c].wr));
        memset (x86_tlbs[c].nonglob_wr, 0, sizeof (x86_tlbs[c].nonglob_wr));
    }
}

void x86_tlb_request_wr_flush_all (void)
{
    for (uint32 c = 0; c < X86_MAX_CPUS; c++)
        atomic_store_explicit (&x86_cpus[c].tlb_flush_wr_req, 1u, memory_order_release);
}

static inline void x86_tlb_invlpg (X86_CPU_CTX *ctx, uint32 lin)
{
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    x86_tlbs[ctx->apic_id].rd[idx].tag = 0u;
    x86_tlbs[ctx->apic_id].wr[idx].tag = 0u;
}

#define DBG_CPU_EXC  0x0001u    /* CPL3 protected-mode faults other than #PF */
#define DBG_CPU_PF   0x0002u    /* CPL3 protected-mode page faults (#PF) */
#define DBG_CPU_KEXC 0x0004u    /* CPL0 exceptions, #DF, and triple-fault resets */

void x86_request_reset (void)
{
    if (cpu_dev.dctrl & DBG_CPU_KEXC)
        sim_debug (DBG_CPU_KEXC, &cpu_dev,
                   "CPU RESET requested cs:eip=%04X:%08X cr0=%08X cr2=%08X esp=%08X\n",
                   x86_cpus[0].seg[SEG_CS], x86_cpus[0].eip, x86_cpus[0].cr0,
                   x86_cpus[0].cr2, x86_cpus[0].er[REG_SP]);
    x86_reset_pending = TRUE;
}

static inline t_bool is_v86 (X86_CPU_CTX *ctx)
{
    return ((ctx->cr0 & CR0_PE) != 0) && ((ctx->eflags & FL_VM) != 0);
}

static inline uint8 x86_cpl (X86_CPU_CTX *ctx)
{
    if (!(ctx->cr0 & CR0_PE))
        return 0u;
    if (ctx->eflags & FL_VM)
        return 3u;
    /* Immediately after MOV CR0, EAX sets PE=1 from Real Mode, CS still holds
     * its real-mode cache (access=0x93, bit 3=0) and CPL remains 0 until the
     * far jump loads a protected-mode code descriptor (bit 3=1). */
    if (!(ctx->segc[SEG_CS].access & 0x08u))
        return 0u;
    return (uint8)(ctx->seg[SEG_CS] & 3u);
}

/* 8/16/32-bit register helpers */
static inline uint8 get_r8 (X86_CPU_CTX *ctx, int idx)
{
    if (idx < 4)
        return (uint8)(ctx->er[idx] & 0xFFu);
    return (uint8)((ctx->er[idx - 4] >> 8) & 0xFFu);
}

static inline void set_r8 (X86_CPU_CTX *ctx, int idx, uint8 val)
{
    if (idx < 4)
        ctx->er[idx] = (ctx->er[idx] & 0xFFFFFF00u) | val;
    else
        ctx->er[idx - 4] = (ctx->er[idx - 4] & 0xFFFF00FFu) | ((uint32)val << 8);
}

static inline uint16 get_r16 (X86_CPU_CTX *ctx, int idx)
{
    return (uint16)(ctx->er[idx] & 0xFFFFu);
}

static inline void set_r16 (X86_CPU_CTX *ctx, int idx, uint16 val)
{
    ctx->er[idx] = (ctx->er[idx] & 0xFFFF0000u) | val;
}

/* Forward declarations for protected-mode helpers */
static t_bool seg_load (X86_CPU_CTX *ctx, int idx, uint16 sel);
static void   seg_load_raw (X86_CPU_CTX *ctx, int idx, uint16 sel);
static void   x86_intr_ex (X86_CPU_CTX *ctx, uint8 vec, uint32 err_code, t_bool has_err, t_bool is_sw);
static void   x86_exception (X86_CPU_CTX *ctx, uint8 vec, uint32 err_code, t_bool has_err);
static t_bool lin_to_phys (X86_CPU_CTX *ctx, uint32 lin, t_bool is_write, uint32 *out_pa);
static uint32 parity8 (uint8 v);
static uint32 ea_calc (X86_CPU_CTX *ctx, uint8 modrm, uint16 *out_seg, uint32 *out_off);

static inline uint32 seg_addr (X86_CPU_CTX *ctx, int seg_idx, uint32 off)
{
    /* Intel SDM Vol. 3 §3.4.3 / §9.9: address calculation always uses the
     * hidden descriptor cache base in both Real Mode and Protected Mode.
     * Setting or clearing CR0.PE does not change segc[].base until the next
     * segment load (e.g. JMP FAR flushing CS after MOV CR0, EAX), and 0x67
     * (addr32) in Unreal Mode uses full 32-bit offsets without 16-bit masking. */
    return ctx->segc[seg_idx].base + off;
}

/*
 * Protected-mode segment null-selector and limit check (Intel SDM Vol. 3 §3.4.5).
 * Enforces both expand-up (0 <= off <= limit) and expand-down data segments
 * (limit < off <= max_off). Required by Windows 95 KRNL386.EXE, which uses an
 * expand-down 4 GB flat FS selector (013F, access=0xF6, limit=0xFFFF) so that
 * offsets 0x00000000..0x0000FFFF raise #GP(0) instead of reading low DOS RAM.
 */
static inline uint32 seg_addr_chk (X86_CPU_CTX *ctx, int seg_idx, uint32 off, uint32 size)
{
    if ((ctx->cr0 & CR0_PE) && !is_v86 (ctx) && ctx->in_step && !ctx->sup_access &&
        (ctx->segc[SEG_CS].access & 0x08u)) {
        /* [SDM3] §3.4.3 / §9.9.1: Check hidden descriptor cache Present bit
         * (zeroed by seg_load on PM NULL-selector load) rather than seg[i]==0,
         * so real-mode descriptors inherited across CR0.PE=1 (e.g. FreeBSD BTX
         * accessing DS=0000 after entering PM) stay valid until reloaded. */
        if (seg_idx != SEG_CS && seg_idx != SEG_SS &&
            !(ctx->segc[seg_idx].access & 0x80u)) {
            x86_exception (ctx, 13, 0u, TRUE);
            return 0u;
        }
        uint8 acc = ctx->segc[seg_idx].access;
        uint32 lim = ctx->segc[seg_idx].limit;
        t_bool expand_down = ((acc & 0x1Cu) == 0x14u);
        if (expand_down) {
            uint32 max_off = ctx->segc[seg_idx].db32 ? 0xFFFFFFFFu : 0xFFFFu;
            if (off <= lim || (t_uint64)off + (size - 1u) > (t_uint64)max_off) {
                x86_exception (ctx, (seg_idx == SEG_SS) ? 12u : 13u, 0u, TRUE);
                return 0u;
            }
        }
        /*
         * Workaround (Windows 95 OSR 2.5 VGA.DRV / FRAMEBUF.DRV SaveBits):
         * Compiled 16-bit BitBlt loops in Win95's display drivers occasionally
         * read/write slightly past the byte-granular limit of huge (>64 KB)
         * SaveBits tile selectors (e.g. ES=0C77 limit=0x595F at off=0x596E).
         * Enforcing expand-up upper limits here triggers fatal RUNDLL32 /
         * KERNEL32!RaiseException (0137:BFF9A3C0) crashes in NETCPL.CPL, so
         * only null-selector and expand-down checks are enforced for now.
         */
    }
    return ctx->segc[seg_idx].base + off;
}

static inline uint32 tlb_make_tag (X86_CPU_CTX *ctx, uint32 lin)
{
    uint32 uflag = (!ctx->sup_access && x86_cpl (ctx) == 3u) ? 2u : 0u;
    return (lin & 0xFFFFF000u) | uflag | 1u;
}

static inline t_bool tlb_is_direct_ram_page (uint32 pa_base)
{
    return (pa_base < 0x000A0000u) ||
           (pa_base >= 0x00100000u && x86_sys.mem_size >= 0x1000u &&
            pa_base <= (x86_sys.mem_size - 0x1000u));
}


static uint8 *x86_tlb_lookup_slow (X86_CPU_CTX *ctx, uint32 lin, t_bool is_write, uint32 *out_pa, t_bool *out_ok)
{
    uint32 pa = lin;
    ctx->tlb_last_global = FALSE;
    if (!lin_to_phys (ctx, lin, is_write, &pa)) {
        if (out_ok) *out_ok = FALSE;
        return NULL;
    }
    if (out_ok) *out_ok = TRUE;
    pa &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    *out_pa = pa;
    uint32 pa_base = pa & 0xFFFFF000u;
    if (!tlb_is_direct_ram_page (pa_base))
        return NULL;
    if (is_write && x86_jit_page_is_code (pa_base))
        return NULL;
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    uint32 w = idx >> 6;
    t_uint64 bit = 1ull << (idx & 63u);
    t_bool is_global = ctx->tlb_last_global;
    X86_TLB_ENTRY *e = is_write ? &ctx->tlb_wr[idx] : &ctx->tlb_rd[idx];
    e->paddr_base = pa_base | (is_global ? 1u : 0u);
    e->host_base  = x86_sys.mem + pa_base;
    e->tag        = tlb_make_tag (ctx, lin);
    if (is_write) {
        if (is_global) x86_tlbs[ctx->apic_id].nonglob_wr[w] &= ~bit;
        else           x86_tlbs[ctx->apic_id].nonglob_wr[w] |= bit;
    } else {
        if (is_global) x86_tlbs[ctx->apic_id].nonglob_rd[w] &= ~bit;
        else           x86_tlbs[ctx->apic_id].nonglob_rd[w] |= bit;
    }
    return e->host_base;
}

/* [B6] Fast inline predicate: TRUE only when Dual-P6 AP is online (zero barriers on UP) */
t_bool x86_smp_is_active (void)
{
    return (x86_sys.ncpus > 1u) &&
           atomic_load_explicit (&x86_ap_online, memory_order_relaxed);
}

static inline uint8 x86_lin_rd8 (X86_CPU_CTX *ctx, uint32 lin)
{
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    X86_TLB_ENTRY *e = &ctx->tlb_rd[idx];
    uint8 *hp = (e->tag == tlb_make_tag (ctx, lin)) ? e->host_base : NULL;
    uint32 pa = 0;
    if (!hp) {
        t_bool ok = FALSE;
        hp = x86_tlb_lookup_slow (ctx, lin, FALSE, &pa, &ok);
        if (!ok)
            return 0u;
    }
    if (hp) {
#if defined(__aarch64__)
        if (x86_smp_is_active ())
            return __atomic_load_n (hp + (lin & 0xFFFu), __ATOMIC_ACQUIRE);
#endif
        return hp[lin & 0xFFFu];
    }
    return x86_cpu_phys_rd8 (ctx, pa);
}

static inline uint16 x86_lin_rd16 (X86_CPU_CTX *ctx, uint32 lin)
{
    if ((lin & 0xFFFu) <= 0xFFEu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &ctx->tlb_rd[idx];
        uint8 *hp = (e->tag == tlb_make_tag (ctx, lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp) {
            t_bool ok = FALSE;
            hp = x86_tlb_lookup_slow (ctx, lin, FALSE, &pa, &ok);
            if (!ok)
                return 0u;
        }
        if (hp) {
#if defined(__aarch64__)
            if (x86_smp_is_active () && ((lin & 1u) == 0u))
                return __atomic_load_n ((const uint16 *)(const void *)(hp + (lin & 0xFFFu)), __ATOMIC_ACQUIRE);
#endif
#if X86_HOST_LITTLE_ENDIAN
            uint16 v;
            memcpy (&v, hp + (lin & 0xFFFu), 2u);
#if defined(__aarch64__)
            if (x86_smp_is_active ())
                __asm__ volatile ("dmb ish" ::: "memory");
#endif
            return v;
#else
            uint32 o = lin & 0xFFFu;
            return (uint16)hp[o] | ((uint16)hp[o + 1u] << 8);
#endif
        }
        return x86_cpu_phys_rd16 (ctx, pa);
    }
    uint8 lo = x86_lin_rd8 (ctx, lin);
    uint8 hi = x86_lin_rd8 (ctx, lin + 1u);
    return (uint16)lo | ((uint16)hi << 8);
}

static t_bool v86_check_io (X86_CPU_CTX *ctx, uint16 port, uint32 size)
{
    if (!(ctx->cr0 & CR0_PE))
        return TRUE;
    uint8 iopl = (uint8)((ctx->eflags >> 12) & 3u);
    if (!is_v86 (ctx) && x86_cpl (ctx) <= iopl)
        return TRUE;
    /* Check 32-bit TSS I/O Permission Bitmap (Intel SDM Vol. 1 §19.5.2).
     * TSS accesses are implicit supervisor reads (Intel SDM Vol. 3 §4.6). */
    if (ctx->tr_c.limit >= 103u && ((ctx->tr_c.access & 0x0Fu) >= 9u)) {
        t_bool prev_sup = ctx->sup_access;
        ctx->sup_access = TRUE;
        uint16 iopb = x86_lin_rd16 (ctx, ctx->tr_c.base + 102u);
        for (uint32 k = 0; k < size; k++) {
            uint32 p = (uint32)port + k;
            uint32 boff = (uint32)iopb + (p >> 3);
            if (boff > ctx->tr_c.limit) {
                ctx->sup_access = prev_sup;
                x86_exception (ctx, 13, 0u, TRUE);
                return FALSE;
            }
            if (x86_lin_rd8 (ctx, ctx->tr_c.base + boff) & (1u << (p & 7u))) {
                ctx->sup_access = prev_sup;
                x86_exception (ctx, 13, 0u, TRUE);
                return FALSE;
            }
        }
        ctx->sup_access = prev_sup;
        return TRUE;
    }
    x86_exception (ctx, 13, 0u, TRUE);
    return FALSE;
}

static inline uint32 x86_lin_rd32 (X86_CPU_CTX *ctx, uint32 lin)
{
    if ((lin & 0xFFFu) <= 0xFFCu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &ctx->tlb_rd[idx];
        uint8 *hp = (e->tag == tlb_make_tag (ctx, lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp) {
            t_bool ok = FALSE;
            hp = x86_tlb_lookup_slow (ctx, lin, FALSE, &pa, &ok);
            if (!ok)
                return 0u;
        }
        if (hp) {
#if defined(__aarch64__)
            if (x86_smp_is_active () && ((lin & 3u) == 0u))
                return __atomic_load_n ((const uint32 *)(const void *)(hp + (lin & 0xFFFu)), __ATOMIC_ACQUIRE);
#endif
#if X86_HOST_LITTLE_ENDIAN
            uint32 v;
            memcpy (&v, hp + (lin & 0xFFFu), 4u);
#if defined(__aarch64__)
            if (x86_smp_is_active ())
                __asm__ volatile ("dmb ish" ::: "memory");
#endif
            return v;
#else
            uint32 o = lin & 0xFFFu;
            return (uint32)hp[o] | ((uint32)hp[o + 1u] << 8) |
                   ((uint32)hp[o + 2u] << 16) | ((uint32)hp[o + 3u] << 24);
#endif
        }
        return x86_cpu_phys_rd32 (ctx, pa);
    }
    uint16 lo = x86_lin_rd16 (ctx, lin);
    uint16 hi = x86_lin_rd16 (ctx, lin + 2u);
    return (uint32)lo | ((uint32)hi << 16);
}

static inline void x86_lin_wr8 (X86_CPU_CTX *ctx, uint32 lin, uint8 val)
{
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    X86_TLB_ENTRY *e = &ctx->tlb_wr[idx];
    uint8 *hp = (e->tag == tlb_make_tag (ctx, lin)) ? e->host_base : NULL;
    uint32 pa = 0;
    if (!hp) {
        t_bool ok = FALSE;
        hp = x86_tlb_lookup_slow (ctx, lin, TRUE, &pa, &ok);
        if (!ok)
            return;
    }
    if (hp) {
#if defined(__aarch64__)
        if (x86_smp_is_active ()) {
            __atomic_store_n (hp + (lin & 0xFFFu), val, __ATOMIC_RELEASE);
            return;
        }
#endif
        hp[lin & 0xFFFu] = val;
        return;
    }
    x86_cpu_phys_wr8 (ctx, pa, val);
}

/* Validate both pages of a cross-page linear write before mutating page 0.
 * On x86 [INTEL-SDM Vol. 3A §6.15], an instruction that faults on the second
 * page of a split write must not leave partial writes on the first page;
 * otherwise restarted RMW instructions (e.g., Windows PE LdrRelocateImage
 * ADD [mem], delta across a 4 KB boundary in gklayout.dll) apply the delta
 * twice to the low bytes. */
static inline t_bool x86_lin_wr_probe_span (X86_CPU_CTX *ctx, uint32 lin, uint32 len)
{
    uint32 pa0 = 0, pa1 = 0;
    t_bool ok0 = FALSE, ok1 = FALSE;
    (void)x86_tlb_lookup_slow (ctx, lin, TRUE, &pa0, &ok0);
    if (!ok0)
        return FALSE;
    (void)x86_tlb_lookup_slow (ctx, (lin + len - 1u) & ~0xFFFu, TRUE, &pa1, &ok1);
    return ok1;
}

static inline void x86_lin_wr16 (X86_CPU_CTX *ctx, uint32 lin, uint16 val)
{
    if ((lin & 0xFFFu) <= 0xFFEu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &ctx->tlb_wr[idx];
        uint8 *hp = (e->tag == tlb_make_tag (ctx, lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp) {
            t_bool ok = FALSE;
            hp = x86_tlb_lookup_slow (ctx, lin, TRUE, &pa, &ok);
            if (!ok)
                return;
        }
        if (hp) {
#if defined(__aarch64__)
            if (x86_smp_is_active () && ((lin & 1u) == 0u)) {
                __atomic_store_n ((uint16 *)(void *)(hp + (lin & 0xFFFu)), val, __ATOMIC_RELEASE);
                return;
            }
#endif
#if X86_HOST_LITTLE_ENDIAN
            memcpy (hp + (lin & 0xFFFu), &val, 2u);
#if defined(__aarch64__)
            if (x86_smp_is_active ())
                __asm__ volatile ("dmb ish" ::: "memory");
#endif
#else
            uint32 o = lin & 0xFFFu;
            hp[o]      = (uint8)(val & 0xFFu);
            hp[o + 1u] = (uint8)(val >> 8);
#endif
            return;
        }
        x86_cpu_phys_wr16 (ctx, pa, val);
        return;
    }
    if (!x86_lin_wr_probe_span (ctx, lin, 2u))
        return;
    x86_lin_wr8 (ctx, lin, (uint8)(val & 0xFFu));
    x86_lin_wr8 (ctx, lin + 1u, (uint8)(val >> 8));
}

static inline void x86_lin_wr32 (X86_CPU_CTX *ctx, uint32 lin, uint32 val)
{
    if ((lin & 0xFFFu) <= 0xFFCu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &ctx->tlb_wr[idx];
        uint8 *hp = (e->tag == tlb_make_tag (ctx, lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp) {
            t_bool ok = FALSE;
            hp = x86_tlb_lookup_slow (ctx, lin, TRUE, &pa, &ok);
            if (!ok)
                return;
        }
        if (hp) {
#if defined(__aarch64__)
            if (x86_smp_is_active () && ((lin & 3u) == 0u)) {
                __atomic_store_n ((uint32 *)(void *)(hp + (lin & 0xFFFu)), val, __ATOMIC_RELEASE);
                return;
            }
#endif
#if X86_HOST_LITTLE_ENDIAN
            memcpy (hp + (lin & 0xFFFu), &val, 4u);
#if defined(__aarch64__)
            if (x86_smp_is_active ())
                __asm__ volatile ("dmb ish" ::: "memory");
#endif
#else
            uint32 o = lin & 0xFFFu;
            hp[o]      = (uint8)(val & 0xFFu);
            hp[o + 1u] = (uint8)((val >> 8) & 0xFFu);
            hp[o + 2u] = (uint8)((val >> 16) & 0xFFu);
            hp[o + 3u] = (uint8)(val >> 24);
#endif
            return;
        }
        x86_cpu_phys_wr32 (ctx, pa, val);
        return;
    }
    if (!x86_lin_wr_probe_span (ctx, lin, 4u))
        return;
    x86_lin_wr8 (ctx, lin, (uint8)(val & 0xFFu));
    x86_lin_wr8 (ctx, lin + 1u, (uint8)((val >> 8) & 0xFFu));
    x86_lin_wr8 (ctx, lin + 2u, (uint8)((val >> 16) & 0xFFu));
    x86_lin_wr8 (ctx, lin + 3u, (uint8)(val >> 24));
}

/* Slow-path linear memory helpers callable from ARM64 JIT blocks on TLB miss */
uint8  x86_jit_mem_rd8  (X86_CPU_CTX *ctx, uint32 lin) { return x86_lin_rd8  (ctx, lin); }
uint16 x86_jit_mem_rd16 (X86_CPU_CTX *ctx, uint32 lin) { return x86_lin_rd16 (ctx, lin); }
uint32 x86_jit_mem_rd32 (X86_CPU_CTX *ctx, uint32 lin) { return x86_lin_rd32 (ctx, lin); }
void   x86_jit_mem_wr8  (X86_CPU_CTX *ctx, uint32 lin, uint8  val) { x86_lin_wr8  (ctx, lin, val); }
void   x86_jit_mem_wr16 (X86_CPU_CTX *ctx, uint32 lin, uint16 val) { x86_lin_wr16 (ctx, lin, val); }
void   x86_jit_mem_wr32 (X86_CPU_CTX *ctx, uint32 lin, uint32 val) { x86_lin_wr32 (ctx, lin, val); }

static pthread_mutex_t x86_atomic_fallback_lock = PTHREAD_MUTEX_INITIALIZER;

/* [B6] AArch64 TSO memory ordering barrier helper: no-op on UP or when AP is parked */
static inline void x86_smp_tso_mb (void)
{
#if defined(__aarch64__)
    if (x86_sys.ncpus > 1u && atomic_load_explicit (&x86_ap_online, memory_order_relaxed))
        __asm__ volatile ("dmb ish" ::: "memory");
#endif
}

static uint32 x86_lock_apply_val (uint32 cur, uint32 lock_op, uint32 src, uint32 exp, t_bool *do_write)
{
    *do_write = TRUE;
    switch (lock_op) {
    case X86_LOCK_ADD:  return cur + src;
    case X86_LOCK_OR:   return cur | src;
    case X86_LOCK_ADC:  return cur + src + (exp & 1u);
    case X86_LOCK_SBB:  return cur - src - (exp & 1u);
    case X86_LOCK_AND:  return cur & src;
    case X86_LOCK_SUB:  return cur - src;
    case X86_LOCK_XOR:  return cur ^ src;
    case X86_LOCK_XCHG: return src;
    case X86_LOCK_XADD: return cur + src;
    case X86_LOCK_CMPXCHG:
        if (cur == exp) return src;
        *do_write = FALSE;
        return cur;
    case X86_LOCK_BTS:  return cur | (1u << (src & 31u));
    case X86_LOCK_BTR:  return cur & ~(1u << (src & 31u));
    case X86_LOCK_BTC:  return cur ^ (1u << (src & 31u));
    case X86_LOCK_INC:  return cur + 1u;
    case X86_LOCK_DEC:  return cur - 1u;
    case X86_LOCK_NEG:  return 0u - cur;
    case X86_LOCK_NOT:  return ~cur;
    default:            *do_write = FALSE; return cur;
    }
}

static uint32 x86_atomic_rmw32 (X86_CPU_CTX *ctx, uint32 lin, uint32 lock_op, uint32 src_val)
{
    uint32 pa = lin;
    if (!lin_to_phys (ctx, lin, TRUE, &pa))
        return 0u;
    pa &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if ((pa & 3u) == 0u && tlb_is_direct_ram_page (pa & 0xFFFFF000u)) {
        uint32 *ptr = (uint32 *)(void *)(x86_sys.mem + pa);
        uint32 old = 0u;
        uint32 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
        switch (lock_op) {
        case X86_LOCK_ADD:
        case X86_LOCK_XADD: old = __atomic_fetch_add (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_ADC: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, old + src_val + cf_in, 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_SBB: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, old - src_val - cf_in, 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_SUB:  old = __atomic_fetch_sub (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_OR:   old = __atomic_fetch_or  (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_AND:  old = __atomic_fetch_and (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_XOR:  old = __atomic_fetch_xor (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_XCHG: old = __atomic_exchange_n (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_CMPXCHG: {
            uint32 exp = ctx->er[REG_AX];
            __atomic_compare_exchange_n (ptr, &exp, src_val, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            old = exp;
            break;
        }
        case X86_LOCK_BTS:  old = __atomic_fetch_or  (ptr,  (1u << (src_val & 31u)), __ATOMIC_SEQ_CST); break;
        case X86_LOCK_BTR:  old = __atomic_fetch_and (ptr, ~(1u << (src_val & 31u)), __ATOMIC_SEQ_CST); break;
        case X86_LOCK_BTC:  old = __atomic_fetch_xor (ptr,  (1u << (src_val & 31u)), __ATOMIC_SEQ_CST); break;
        case X86_LOCK_INC:  old = __atomic_fetch_add (ptr, 1u, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_DEC:  old = __atomic_fetch_sub (ptr, 1u, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_NEG: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, 0u - old, 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_NOT:  old = __atomic_fetch_xor (ptr, 0xFFFFFFFFu, __ATOMIC_SEQ_CST); break;
        default:            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST); break;
        }
        x86_smp_tso_mb ();
        x86_jit_invalidate_phys (pa);
        return old;
    }
    pthread_mutex_lock (&x86_atomic_fallback_lock);
    uint32 old = x86_lin_rd32 (ctx, lin);
    t_bool do_wr = FALSE;
    uint32 exp = (lock_op == X86_LOCK_ADC || lock_op == X86_LOCK_SBB)
                 ? ((ctx->eflags & FL_CF) ? 1u : 0u) : ctx->er[REG_AX];
    uint32 nv = x86_lock_apply_val (old, lock_op, src_val, exp, &do_wr);
    if (do_wr)
        x86_lin_wr32 (ctx, lin, nv);
    pthread_mutex_unlock (&x86_atomic_fallback_lock);
    return old;
}

static uint16 x86_atomic_rmw16 (X86_CPU_CTX *ctx, uint32 lin, uint32 lock_op, uint16 src_val)
{
    uint32 pa = lin;
    if (!lin_to_phys (ctx, lin, TRUE, &pa))
        return 0u;
    pa &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if ((pa & 1u) == 0u && tlb_is_direct_ram_page (pa & 0xFFFFF000u)) {
        uint16 *ptr = (uint16 *)(void *)(x86_sys.mem + pa);
        uint16 old = 0u;
        uint16 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
        switch (lock_op) {
        case X86_LOCK_ADD:
        case X86_LOCK_XADD: old = __atomic_fetch_add (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_ADC: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, (uint16)(old + src_val + cf_in), 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_SBB: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, (uint16)(old - src_val - cf_in), 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_SUB:  old = __atomic_fetch_sub (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_OR:   old = __atomic_fetch_or  (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_AND:  old = __atomic_fetch_and (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_XOR:  old = __atomic_fetch_xor (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_XCHG: old = __atomic_exchange_n (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_CMPXCHG: {
            uint16 exp = (uint16)ctx->er[REG_AX];
            __atomic_compare_exchange_n (ptr, &exp, src_val, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            old = exp;
            break;
        }
        case X86_LOCK_BTS:  old = __atomic_fetch_or  (ptr, (uint16)(1u << (src_val & 15u)), __ATOMIC_SEQ_CST); break;
        case X86_LOCK_BTR:  old = __atomic_fetch_and (ptr, (uint16)~(1u << (src_val & 15u)), __ATOMIC_SEQ_CST); break;
        case X86_LOCK_BTC:  old = __atomic_fetch_xor (ptr, (uint16)(1u << (src_val & 15u)), __ATOMIC_SEQ_CST); break;
        case X86_LOCK_INC:  old = __atomic_fetch_add (ptr, 1u, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_DEC:  old = __atomic_fetch_sub (ptr, 1u, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_NEG: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, (uint16)(0u - old), 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_NOT:  old = __atomic_fetch_xor (ptr, (uint16)0xFFFFu, __ATOMIC_SEQ_CST); break;
        default:            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST); break;
        }
        x86_smp_tso_mb ();
        x86_jit_invalidate_phys (pa);
        return old;
    }
    pthread_mutex_lock (&x86_atomic_fallback_lock);
    uint16 old = x86_lin_rd16 (ctx, lin);
    t_bool do_wr = FALSE;
    uint32 exp = (lock_op == X86_LOCK_ADC || lock_op == X86_LOCK_SBB)
                 ? ((ctx->eflags & FL_CF) ? 1u : 0u) : (uint16)ctx->er[REG_AX];
    uint16 nv = (uint16)x86_lock_apply_val (old, lock_op, src_val, exp, &do_wr);
    if (do_wr)
        x86_lin_wr16 (ctx, lin, nv);
    pthread_mutex_unlock (&x86_atomic_fallback_lock);
    return old;
}

static uint8 x86_atomic_rmw8 (X86_CPU_CTX *ctx, uint32 lin, uint32 lock_op, uint8 src_val)
{
    uint32 pa = lin;
    if (!lin_to_phys (ctx, lin, TRUE, &pa))
        return 0u;
    pa &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if (tlb_is_direct_ram_page (pa & 0xFFFFF000u)) {
        uint8 *ptr = x86_sys.mem + pa;
        uint8 old = 0u;
        uint8 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
        switch (lock_op) {
        case X86_LOCK_ADD:
        case X86_LOCK_XADD: old = __atomic_fetch_add (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_ADC: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, (uint8)(old + src_val + cf_in), 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_SBB: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, (uint8)(old - src_val - cf_in), 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_SUB:  old = __atomic_fetch_sub (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_OR:   old = __atomic_fetch_or  (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_AND:  old = __atomic_fetch_and (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_XOR:  old = __atomic_fetch_xor (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_XCHG: old = __atomic_exchange_n (ptr, src_val, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_CMPXCHG: {
            uint8 exp = (uint8)ctx->er[REG_AX];
            __atomic_compare_exchange_n (ptr, &exp, src_val, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            old = exp;
            break;
        }
        case X86_LOCK_INC:  old = __atomic_fetch_add (ptr, 1u, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_DEC:  old = __atomic_fetch_sub (ptr, 1u, __ATOMIC_SEQ_CST); break;
        case X86_LOCK_NEG: {
            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST);
            while (!__atomic_compare_exchange_n (ptr, &old, (uint8)(0u - old), 1,
                                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                ;
            break;
        }
        case X86_LOCK_NOT:  old = __atomic_fetch_xor (ptr, (uint8)0xFFu, __ATOMIC_SEQ_CST); break;
        default:            old = __atomic_load_n (ptr, __ATOMIC_SEQ_CST); break;
        }
        x86_smp_tso_mb ();
        x86_jit_invalidate_phys (pa);
        return old;
    }
    pthread_mutex_lock (&x86_atomic_fallback_lock);
    uint8 old = x86_lin_rd8 (ctx, lin);
    t_bool do_wr = FALSE;
    uint32 exp = (lock_op == X86_LOCK_ADC || lock_op == X86_LOCK_SBB)
                 ? ((ctx->eflags & FL_CF) ? 1u : 0u) : (uint8)ctx->er[REG_AX];
    uint8 nv = (uint8)x86_lock_apply_val (old, lock_op, src_val, exp, &do_wr);
    if (do_wr)
        x86_lin_wr8 (ctx, lin, nv);
    pthread_mutex_unlock (&x86_atomic_fallback_lock);
    return old;
}

uint32 x86_jit_lock_rmw32 (X86_CPU_CTX *ctx, uint32 lin, uint32 lock_op, uint32 src_val)
{
    return x86_atomic_rmw32 (ctx, lin, lock_op, src_val);
}

/* [B8] Atomic PDE/PTE A/D bit update: re-checks P so a concurrent vCPU unmap is never resurrected. */
static inline t_bool x86_pte_set_bits_atomic (uint32 pa, uint32 bits, uint32 *out_val)
{
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    uint32 apa = pa & a20;
    if ((apa & 3u) == 0u && tlb_is_direct_ram_page (apa & 0xFFFFF000u)) {
        uint32 *ptr = (uint32 *)(void *)(x86_sys.mem + apa);
        uint32 cur = __atomic_load_n (ptr, __ATOMIC_ACQUIRE);
        for (;;) {
            if (!(cur & 1u))
                return FALSE;
            if ((cur & bits) == bits) {
                *out_val = cur;
                return TRUE;
            }
            uint32 next = cur | bits;
            if (__atomic_compare_exchange_n (ptr, &cur, next, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                *out_val = next;
                return TRUE;
            }
        }
    }
    uint32 cur = x86_phys_rd32 (pa);
    if (!(cur & 1u))
        return FALSE;
    if ((cur & bits) != bits) {
        cur |= bits;
        x86_phys_wr32 (pa, cur);
    }
    *out_val = cur;
    return TRUE;
}

/* Non-faulting linear->physical translation probe for JIT code fetch */
t_bool x86_jit_translate_code (X86_CPU_CTX *ctx, uint32 lin, uint32 *out_pa)
{
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if (!(ctx->cr0 & CR0_PG)) {
        *out_pa = lin & a20;
        return TRUE;
    }
    uint8 cpl = ((ctx->cr0 & CR0_PE) && !(ctx->eflags & FL_VM) &&
                 (ctx->segc[SEG_CS].access & 0x08u)) ? (uint8)(ctx->seg[SEG_CS] & 3u) : 0u;
    uint32 pd_base = ctx->cr3 & 0xFFFFF000u;
    uint32 pdi = (lin >> 22) & 0x3FFu;
    uint32 pde_pa = pd_base + pdi * 4u;
    uint32 pde = x86_phys_rd32 (pde_pa);
    if (!(pde & 1u))
        return FALSE;
    if ((ctx->cr4 & CR4_PSE) && (pde & (1u << 7))) {
        if (cpl == 3u && !(pde & 4u))
            return FALSE;
        /* [C16] Set Accessed bit atomically on JIT code fetch */
        if (!x86_pte_set_bits_atomic (pde_pa, (1u << 5), &pde))
            return FALSE;
        *out_pa = ((pde & 0xFFC00000u) | (lin & 0x003FFFFFu)) & a20;
        return TRUE;
    }
    if (!(pde & (1u << 5)) && !x86_pte_set_bits_atomic (pde_pa, (1u << 5), &pde))
        return FALSE;
    uint32 pt_base = pde & 0xFFFFF000u;
    uint32 pti = (lin >> 12) & 0x3FFu;
    uint32 pte_pa = pt_base + pti * 4u;
    uint32 pte = x86_phys_rd32 (pte_pa);
    if (!(pte & 1u))
        return FALSE;
    if (cpl == 3u && (!(pde & 4u) || !(pte & 4u)))
        return FALSE;
    if (!x86_pte_set_bits_atomic (pte_pa, (1u << 5), &pte))
        return FALSE;
    *out_pa = ((pte & 0xFFFFF000u) | (lin & 0x00000FFFu)) & a20;
    return TRUE;
}

/*
 * Non-faulting linear-address page walk & bulk RAM copy for paravirtual
 * devices (e.g., HostFS). Works identically in Real Mode (CR0.PG=0),
 * Windows 95 V86 VMs (CR0.PG=1), and flat 32-bit Protected Mode, while
 * invalidating ARM64 JIT SMC tracking on every written physical RAM page.
 */
t_bool x86_lin_translate_nofault (const X86_CPU_CTX *ctx, uint32 lin, uint32 *out_pa)
{
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if (!(ctx->cr0 & CR0_PG)) {
        *out_pa = lin & a20;
        return TRUE;
    }
    uint32 pd_base = ctx->cr3 & 0xFFFFF000u;
    uint32 pdi = (lin >> 22) & 0x3FFu;
    uint32 pde = x86_phys_rd32 (pd_base + pdi * 4u);
    if (!(pde & 1u))
        return FALSE;
    if ((ctx->cr4 & CR4_PSE) && (pde & (1u << 7))) {
        *out_pa = ((pde & 0xFFC00000u) | (lin & 0x003FFFFFu)) & a20;
        return TRUE;
    }
    uint32 pt_base = pde & 0xFFFFF000u;
    uint32 pti = (lin >> 12) & 0x3FFu;
    uint32 pte = x86_phys_rd32 (pt_base + pti * 4u);
    if (!(pte & 1u))
        return FALSE;
    *out_pa = ((pte & 0xFFFFF000u) | (lin & 0x00000FFFu)) & a20;
    return TRUE;
}

t_bool x86_lin_rd_buf (X86_CPU_CTX *ctx, uint32 lin, uint8 *dst, uint32 len)
{
    while (len > 0u) {
        uint32 pa = 0;
        if (!x86_lin_translate_nofault (ctx, lin, &pa))
            return FALSE;
        uint32 page_rem = 0x1000u - (lin & 0xFFFu);
        uint32 chunk = (len < page_rem) ? len : page_rem;
        if (x86_sys.mem && pa < x86_sys.mem_size && chunk <= x86_sys.mem_size - pa &&
            (pa + chunk <= 0xA0000u || pa >= 0x100000u)) {
            memcpy (dst, x86_sys.mem + pa, chunk);
        } else {
            for (uint32 i = 0; i < chunk; i++)
                dst[i] = x86_cpu_phys_rd8 (ctx, pa + i);
        }
        lin += chunk;
        dst += chunk;
        len -= chunk;
    }
    return TRUE;
}

t_bool x86_lin_wr_buf (X86_CPU_CTX *ctx, uint32 lin, const uint8 *src, uint32 len)
{
    while (len > 0u) {
        uint32 pa = 0;
        if (!x86_lin_translate_nofault (ctx, lin, &pa))
            return FALSE;
        uint32 page_rem = 0x1000u - (lin & 0xFFFu);
        uint32 chunk = (len < page_rem) ? len : page_rem;
        if (x86_sys.mem && pa < x86_sys.mem_size && chunk <= x86_sys.mem_size - pa &&
            (pa + chunk <= 0xA0000u || pa >= 0x100000u)) {
            memcpy (x86_sys.mem + pa, src, chunk);
            x86_jit_invalidate_phys_range (pa, chunk);
        } else {
            for (uint32 i = 0; i < chunk; i++)
                x86_cpu_phys_wr8 (ctx, pa + i, src[i]);
        }
        lin += chunk;
        src += chunk;
        len -= chunk;
    }
    return TRUE;
}

static inline uint8 fetch_u8 (X86_CPU_CTX *ctx)
{
    uint8 v = x86_lin_rd8 (ctx, seg_addr (ctx, SEG_CS, ctx->eip));
    if (ctx->segc[SEG_CS].db32)
        ctx->eip += 1u;
    else
        ctx->eip = (ctx->eip + 1u) & 0xFFFFu;
    return v;
}

static inline uint16 fetch_u16 (X86_CPU_CTX *ctx)
{
    uint16 lo = fetch_u8 (ctx);
    uint16 hi = fetch_u8 (ctx);
    return (uint16)(lo | (hi << 8));
}

static inline uint32 fetch_u32 (X86_CPU_CTX *ctx)
{
    uint32 lo = fetch_u16 (ctx);
    uint32 hi = fetch_u16 (ctx);
    return lo | (hi << 16);
}

static inline int8 fetch_s8 (X86_CPU_CTX *ctx)   { return (int8)fetch_u8 (ctx); }
static inline int16 fetch_s16 (X86_CPU_CTX *ctx) { return (int16)fetch_u16 (ctx); }
static inline int32 fetch_s32 (X86_CPU_CTX *ctx) { return (int32)fetch_u32 (ctx); }

static inline void push16 (X86_CPU_CTX *ctx, uint16 val)
{
    if (ctx->segc[SEG_SS].db32)
        ctx->er[REG_SP] -= 2u;
    else
        set_r16 (ctx, REG_SP, (uint16)(get_r16 (ctx, REG_SP) - 2u));
    uint32 sp = ctx->segc[SEG_SS].db32 ? ctx->er[REG_SP] : get_r16 (ctx, REG_SP);
    x86_lin_wr16 (ctx, seg_addr (ctx, SEG_SS, sp), val);
}

static inline uint16 pop16 (X86_CPU_CTX *ctx)
{
    uint32 sp = ctx->segc[SEG_SS].db32 ? ctx->er[REG_SP] : get_r16 (ctx, REG_SP);
    uint16 v = x86_lin_rd16 (ctx, seg_addr (ctx, SEG_SS, sp));
    if (ctx->segc[SEG_SS].db32)
        ctx->er[REG_SP] += 2u;
    else
        set_r16 (ctx, REG_SP, (uint16)(get_r16 (ctx, REG_SP) + 2u));
    return v;
}

static inline void push32 (X86_CPU_CTX *ctx, uint32 val)
{
    if (ctx->segc[SEG_SS].db32)
        ctx->er[REG_SP] -= 4u;
    else
        set_r16 (ctx, REG_SP, (uint16)(get_r16 (ctx, REG_SP) - 4u));
    uint32 sp = ctx->segc[SEG_SS].db32 ? ctx->er[REG_SP] : get_r16 (ctx, REG_SP);
    x86_lin_wr32 (ctx, seg_addr (ctx, SEG_SS, sp), val);
}

static inline uint32 pop32 (X86_CPU_CTX *ctx)
{
    uint32 sp = ctx->segc[SEG_SS].db32 ? ctx->er[REG_SP] : get_r16 (ctx, REG_SP);
    uint32 v = x86_lin_rd32 (ctx, seg_addr (ctx, SEG_SS, sp));
    if (ctx->segc[SEG_SS].db32)
        ctx->er[REG_SP] += 4u;
    else
        set_r16 (ctx, REG_SP, (uint16)(get_r16 (ctx, REG_SP) + 4u));
    return v;
}

/* =========================================================================
 * Protected-mode segmentation & 32-bit paging (with 4 MB PSE support)
 * ========================================================================= */
static t_bool desc_read (X86_CPU_CTX *ctx, uint16 sel, uint32 *out_lo, uint32 *out_hi)
{
    uint16 ti  = (sel >> 2) & 1u;
    uint32 off = (uint32)(sel & 0xFFF8u);
    uint32 base  = ti ? ctx->ldtr_c.base  : ctx->gdtr.base;
    uint32 limit = ti ? ctx->ldtr_c.limit : (uint32)ctx->gdtr.limit;
    if (off == 0 && ti == 0)
        return FALSE;
    if (off + 7u > limit)
        return FALSE;
    uint32 daddr = base + off;
    /* Intel SDM Vol. 3 §4.6: GDT/LDT reads are implicit supervisor accesses */
    t_bool prev_sup = ctx->sup_access;
    ctx->sup_access = TRUE;
    *out_lo = x86_lin_rd32 (ctx, daddr);
    *out_hi = x86_lin_rd32 (ctx, daddr + 4u);
    ctx->sup_access = prev_sup;
    return TRUE;
}

static void desc_parse (X86_CPU_CTX *ctx, uint32 lo, uint32 hi, X86_SEG_CACHE *c)
{
    uint32 limit = (lo & 0xFFFFu) | (hi & 0x000F0000u);
    uint32 base  = ((lo >> 16) & 0xFFFFu) | ((hi & 0xFFu) << 16) | (hi & 0xFF000000u);
    t_bool gran  = (hi & (1u << 23)) != 0;
    if (gran)
        limit = (limit << 12) | 0xFFFu;
    c->base   = base;
    c->limit  = limit;
    c->access = (uint8)((hi >> 8) & 0xFFu);
    c->db32   = (hi & (1u << 22)) != 0;
    c->gran   = gran;
    c->l      = (hi & (1u << 21)) != 0;
}

static void seg_load_raw (X86_CPU_CTX *ctx, int idx, uint16 sel)
{
    if (idx < 0 || idx >= 6)
        return;
    ctx->seg[idx] = sel;
    if (!(ctx->cr0 & CR0_PE) || is_v86 (ctx)) {
        ctx->segc[idx].base   = (uint32)sel << 4;
        ctx->segc[idx].limit  = 0xFFFFu;
        ctx->segc[idx].access = 0x93u;
        ctx->segc[idx].db32   = FALSE;
        ctx->segc[idx].gran   = FALSE;
        return;
    }
    uint16 ti  = (sel >> 2) & 1u;
    uint16 off = sel & 0xFFF8u;
    if (off == 0 && ti == 0) {
        memset (&ctx->segc[idx], 0, sizeof (X86_SEG_CACHE));
        return;
    }
    uint32 lo = 0, hi = 0;
    if (desc_read (ctx, sel, &lo, &hi))
        desc_parse (ctx, lo, hi, &ctx->segc[idx]);
}

/*
 * Protected-mode segment load with architectural Present-bit (#NP / #SS) and
 * descriptor-bounds (#GP) checks (Intel SDM Vol. 3 §6.15).
 * Required by Windows 95 mini-Windows (KRNL386.EXE), which marks unloaded NE
 * EXE/DLL segments P=0 in the LDT and relies on Exception 11 (#NP) to demand-
 * load segments on first far call or data selector load.
 */
static t_bool seg_load (X86_CPU_CTX *ctx, int idx, uint16 sel)
{
    if (idx < 0 || idx >= 6)
        return TRUE;
    if (!(ctx->cr0 & CR0_PE) || is_v86 (ctx)) {
        seg_load_raw (ctx, idx, sel);
        return TRUE;
    }
    uint16 ti  = (sel >> 2) & 1u;
    uint16 off = sel & 0xFFF8u;
    if (off == 0 && ti == 0) {
        if (idx == SEG_CS || idx == SEG_SS) {
            x86_exception (ctx, 13, 0u, TRUE); /* #GP(0) */
            return FALSE;
        }
        ctx->seg[idx] = sel;
        memset (&ctx->segc[idx], 0, sizeof (X86_SEG_CACHE));
        return TRUE;
    }
    uint32 lo = 0, hi = 0;
    if (!desc_read (ctx, sel, &lo, &hi)) {
        x86_exception (ctx, 13, (uint32)(sel & 0xFFFCu), TRUE); /* #GP(sel) */
        return FALSE;
    }
    uint8 acc = (uint8)((hi >> 8) & 0xFFu);
    if (!(acc & 0x80u)) {
        /* Segment Not Present: #SS (12) for SS, #NP (11) for CS/DS/ES/FS/GS */
        x86_exception (ctx, (idx == SEG_SS) ? 12u : 11u, (uint32)(sel & 0xFFFCu), TRUE);
        return FALSE;
    }
    ctx->seg[idx] = sel;
    desc_parse (ctx, lo, hi, &ctx->segc[idx]);
    return TRUE;
}

static void x86_call_far (X86_CPU_CTX *ctx, uint16 sel, uint32 off)
{
    if ((ctx->cr0 & CR0_PE) && !is_v86 (ctx)) {
        if ((sel & 0xFFFCu) == 0) {
            x86_exception (ctx, 13, 0u, TRUE);
            return;
        }
        uint32 lo = 0, hi = 0;
        if (!desc_read (ctx, sel, &lo, &hi)) {
            x86_exception (ctx, 13, (uint32)(sel & 0xFFFCu), TRUE);
            return;
        }
        uint8 acc = (uint8)((hi >> 8) & 0xFFu);
        if (!(acc & 0x80u)) {
            x86_exception (ctx, 11, (uint32)(sel & 0xFFFCu), TRUE); /* #NP(sel) */
            return;
        }
        uint8 type = acc & 0x0Fu;
        if (!(acc & 0x10u) && (type == 0x04u || type == 0x0Cu)) {
            /* 16-bit (0x04) or 32-bit (0x0C) Call Gate */
            t_bool is32 = (type == 0x0Cu);
            uint16 tsel = (uint16)(lo >> 16);
            uint32 toff = is32 ? ((lo & 0xFFFFu) | (hi & 0xFFFF0000u)) : (lo & 0xFFFFu);
            uint8 pcnt = (uint8)(hi & 0x1Fu);
            uint8 cpl = x86_cpl (ctx);
            uint16 old_cs = ctx->seg[SEG_CS];
            uint32 old_eip = ctx->eip;
            uint32 tlo = 0, thi = 0;
            if (!desc_read (ctx, tsel, &tlo, &thi)) {
                x86_exception (ctx, 13, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            uint8 tacc = (uint8)((thi >> 8) & 0xFFu);
            if (!(tacc & 0x80u)) {
                x86_exception (ctx, 11, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            uint8 dpl = cpl;
            uint8 tdpl = (uint8)((tacc >> 5) & 3u);
            if (!(tacc & 0x04u)) /* non-conforming code segment */
                dpl = tdpl;
            if (dpl < cpl) {
                /* Inter-privilege call gate: copy params and switch to TSS ring stack */
                uint16 old_ss = ctx->seg[SEG_SS];
                uint32 old_sp = ctx->er[REG_SP];
                uint32 old_ss_base = ctx->segc[SEG_SS].base;
                uint32 sp_off = ctx->segc[SEG_SS].db32 ? old_sp : (old_sp & 0xFFFFu);
                uint32 params[32];
                for (uint8 k = 0; k < pcnt; k++) {
                    if (is32) params[k] = x86_lin_rd32 (ctx, old_ss_base + sp_off + (uint32)k * 4u);
                    else      params[k] = x86_lin_rd16 (ctx, old_ss_base + ((sp_off + (uint32)k * 2u) & 0xFFFFu));
                }
                t_bool prev_sup = ctx->sup_access;
                ctx->sup_access = TRUE;
                t_bool tss32 = ((ctx->tr_c.access & 0x0Fu) >= 9u);
                uint32 new_sp;
                uint16 new_ss;
                if (tss32) {
                    new_sp = x86_lin_rd32 (ctx, ctx->tr_c.base + 4u + (uint32)dpl * 8u);
                    new_ss = x86_lin_rd16 (ctx, ctx->tr_c.base + 8u + (uint32)dpl * 8u);
                } else {
                    new_sp = x86_lin_rd16 (ctx, ctx->tr_c.base + 2u + (uint32)dpl * 4u);
                    new_ss = x86_lin_rd16 (ctx, ctx->tr_c.base + 4u + (uint32)dpl * 4u);
                }
                seg_load_raw (ctx, SEG_SS, new_ss);
                if (ctx->segc[SEG_SS].db32) ctx->er[REG_SP] = new_sp;
                else set_r16 (ctx, REG_SP, (uint16)new_sp);
                ctx->sup_access = (dpl == 0u);
                if (is32) { push32 (ctx, (uint32)old_ss); push32 (ctx, old_sp); }
                else      { push16 (ctx, old_ss);         push16 (ctx, (uint16)old_sp); }
                for (int k = (int)pcnt - 1; k >= 0; k--) {
                    if (is32) push32 (ctx, params[k]);
                    else      push16 (ctx, (uint16)params[k]);
                }
                if (is32) { push32 (ctx, (uint32)old_cs); push32 (ctx, old_eip); }
                else      { push16 (ctx, old_cs);         push16 (ctx, (uint16)old_eip); }
                ctx->sup_access = prev_sup;
                seg_load_raw (ctx, SEG_CS, (uint16)((tsel & ~3u) | dpl));
                ctx->eip = toff;
                return;
            }
            if (is32) { push32 (ctx, (uint32)old_cs); push32 (ctx, old_eip); }
            else      { push16 (ctx, old_cs);         push16 (ctx, (uint16)old_eip); }
            seg_load_raw (ctx, SEG_CS, (uint16)((tsel & ~3u) | dpl));
            ctx->eip = toff;
            return;
        }
        /* Same-privilege PM far call: keep CPL in CS.RPL */
        uint8 cpl = x86_cpl (ctx);
        if (ctx->op32) { push32 (ctx, (uint32)ctx->seg[SEG_CS]); push32 (ctx, ctx->eip); }
        else          { push16 (ctx, ctx->seg[SEG_CS]);         push16 (ctx, (uint16)ctx->eip); }
        seg_load_raw (ctx, SEG_CS, (uint16)((sel & ~3u) | cpl));
        ctx->eip = off;
        return;
    }
    if (ctx->op32) { push32 (ctx, (uint32)ctx->seg[SEG_CS]); push32 (ctx, ctx->eip); }
    else          { push16 (ctx, ctx->seg[SEG_CS]);         push16 (ctx, (uint16)ctx->eip); }
    seg_load_raw (ctx, SEG_CS, sel);
    ctx->eip = off;
}

static void x86_jmp_far (X86_CPU_CTX *ctx, uint16 sel, uint32 off)
{
    if ((ctx->cr0 & CR0_PE) && !is_v86 (ctx)) {
        if ((sel & 0xFFFCu) == 0) {
            x86_exception (ctx, 13, 0u, TRUE);
            return;
        }
        uint32 lo = 0, hi = 0;
        if (!desc_read (ctx, sel, &lo, &hi)) {
            x86_exception (ctx, 13, (uint32)(sel & 0xFFFCu), TRUE);
            return;
        }
        uint8 acc = (uint8)((hi >> 8) & 0xFFu);
        if (!(acc & 0x80u)) {
            x86_exception (ctx, 11, (uint32)(sel & 0xFFFCu), TRUE);
            return;
        }
        uint8 type = acc & 0x0Fu;
        if (!(acc & 0x10u) && (type == 0x04u || type == 0x0Cu)) {
            t_bool is32 = (type == 0x0Cu);
            uint16 tsel = (uint16)(lo >> 16);
            uint32 toff = is32 ? ((lo & 0xFFFFu) | (hi & 0xFFFF0000u)) : (lo & 0xFFFFu);
            uint32 tlo = 0, thi = 0;
            if (!desc_read (ctx, tsel, &tlo, &thi)) {
                x86_exception (ctx, 13, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            if (!(((thi >> 8) & 0x80u))) {
                x86_exception (ctx, 11, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            uint8 cpl = x86_cpl (ctx);
            seg_load_raw (ctx, SEG_CS, (uint16)((tsel & ~3u) | cpl));
            ctx->eip = toff;
            return;
        }
        uint8 cpl = x86_cpl (ctx);
        seg_load_raw (ctx, SEG_CS, (uint16)((sel & ~3u) | cpl));
        ctx->eip = off;
        if ((ctx->efer & EFER_LMA) && ctx->segc[SEG_CS].l)
            x86_lm_sync_from_32 (ctx);
        return;
    }
    seg_load_raw (ctx, SEG_CS, sel);
    ctx->eip = off;
}

static void x86_ret_far (X86_CPU_CTX *ctx, uint16 pop_n)
{
    uint8 old_cpl = x86_cpl (ctx);
    uint32 new_eip = ctx->op32 ? pop32 (ctx) : pop16 (ctx);
    uint16 new_cs  = (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx));
    if ((ctx->cr0 & CR0_PE) && !is_v86 (ctx)) {
        if ((new_cs & 0xFFFCu) == 0) {
            x86_exception (ctx, 13, 0u, TRUE);
            return;
        }
        uint32 lo = 0, hi = 0;
        if (!desc_read (ctx, new_cs, &lo, &hi)) {
            x86_exception (ctx, 13, (uint32)(new_cs & 0xFFFCu), TRUE);
            return;
        }
        if (!(((hi >> 8) & 0x80u))) {
            x86_exception (ctx, 11, (uint32)(new_cs & 0xFFFCu), TRUE);
            return;
        }
    }
    if (pop_n) {
        if (ctx->segc[SEG_SS].db32) ctx->er[REG_SP] += pop_n;
        else set_r16 (ctx, REG_SP, (uint16)(get_r16 (ctx, REG_SP) + pop_n));
    }
    if ((ctx->cr0 & CR0_PE) && !is_v86 (ctx) && ((new_cs & 3u) > old_cpl)) {
        uint8 new_cpl = (uint8)(new_cs & 3u);
        uint32 new_sp = ctx->op32 ? pop32 (ctx) : pop16 (ctx);
        uint16 new_ss = (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx));
        if (!seg_load (ctx, SEG_SS, new_ss))
            return;
        if (ctx->op32 || ctx->segc[SEG_SS].db32) ctx->er[REG_SP] = new_sp + pop_n;
        else set_r16 (ctx, REG_SP, (uint16)(new_sp + pop_n));
        /* Intel SDM Vol. 2B RET: clear data segments with DPL < new_cpl */
        static const int dregs[4] = { SEG_ES, SEG_DS, SEG_FS, SEG_GS };
        for (int k = 0; k < 4; k++) {
            int s = dregs[k];
            uint8 acc = ctx->segc[s].access;
            t_bool conforming = (acc & 0x0Cu) == 0x0Cu;
            if ((ctx->seg[s] & 0xFFFCu) != 0 && !conforming && (((acc >> 5) & 3u) < new_cpl))
                seg_load_raw (ctx, s, 0);
        }
    }
    seg_load_raw (ctx, SEG_CS, new_cs);
    ctx->eip = new_eip;
}

static t_bool lin_to_phys (X86_CPU_CTX *ctx, uint32 lin, t_bool is_write, uint32 *out_pa)
{
    if (!(ctx->cr0 & CR0_PG)) {
        *out_pa = lin;
        return TRUE;
    }
    if (ctx->efer & EFER_LMA) {
        t_uint64 pa64 = 0;
        t_bool is_user = !ctx->sup_access && (x86_cpl (ctx) == 3u);
        ctx->lm_faulted = FALSE;
        if (!x86_lm_translate (ctx, (t_uint64)lin, is_write, FALSE, is_user, &pa64)) {
            ctx->cr2 = (uint32)ctx->cr2_64;
            x86_exception (ctx, ctx->lm_fault_vec, ctx->lm_fault_err, TRUE);
            return FALSE;
        }
        *out_pa = (uint32)pa64;
        return TRUE;
    }
    uint8  cpl = ctx->sup_access ? 0u : x86_cpl (ctx);
    uint32 ubit = (cpl == 3u) ? 4u : 0u;
    uint32 wbit = is_write ? 2u : 0u;
    uint32 pd_base = ctx->cr3 & 0xFFFFF000u;
    uint32 pdi = (lin >> 22) & 0x3FFu;
    uint32 pde_pa = pd_base + pdi * 4u;
    uint32 pde = x86_phys_rd32 (pde_pa);
    if (!(pde & 1u)) {
        /* Not present -> #PF (vector 14) with error code [W/R | U/S] */
        ctx->cr2 = lin;
        x86_exception (ctx, 14, wbit | ubit, TRUE);
        return FALSE;
    }
    /* 4 MB PSE page when CR4.PSE=1 and PDE.PS=1 */
    if ((ctx->cr4 & CR4_PSE) && (pde & (1u << 7))) {
        if ((cpl == 3u && !(pde & 4u)) ||
            (is_write && (cpl == 3u || (ctx->cr0 & CR0_WP)) && !(pde & 2u))) {
            ctx->cr2 = lin;
            x86_exception (ctx, 14, 1u | wbit | ubit, TRUE);
            return FALSE;
        }
        uint32 ad_bits = (1u << 5) | (is_write ? (1u << 6) : 0u);
        if ((pde & ad_bits) != ad_bits && !x86_pte_set_bits_atomic (pde_pa, ad_bits, &pde)) {
            ctx->cr2 = lin;
            x86_exception (ctx, 14, wbit | ubit, TRUE);
            return FALSE;
        }
        *out_pa = (pde & 0xFFC00000u) | (lin & 0x003FFFFFu);
        ctx->tlb_last_global = ((ctx->cr4 & CR4_PGE) != 0) && ((pde & (1u << 8)) != 0);
        return TRUE;
    }
    if (!(pde & (1u << 5)) && !x86_pte_set_bits_atomic (pde_pa, (1u << 5), &pde)) {
        ctx->cr2 = lin;
        x86_exception (ctx, 14, wbit | ubit, TRUE);
        return FALSE;
    }
    uint32 pt_base = pde & 0xFFFFF000u;
    uint32 pti = (lin >> 12) & 0x3FFu;
    uint32 pte_pa = pt_base + pti * 4u;
    uint32 pte = x86_phys_rd32 (pte_pa);
    if (!(pte & 1u)) {
        ctx->cr2 = lin;
        x86_exception (ctx, 14, wbit | ubit, TRUE);
        return FALSE;
    }
    if ((cpl == 3u && (!(pde & 4u) || !(pte & 4u))) ||
        (is_write && (cpl == 3u || (ctx->cr0 & CR0_WP)) && (!(pde & 2u) || !(pte & 2u)))) {
        ctx->cr2 = lin;
        x86_exception (ctx, 14, 1u | wbit | ubit, TRUE);
        return FALSE;
    }
    uint32 ad_bits = (1u << 5) | (is_write ? (1u << 6) : 0u);
    if ((pte & ad_bits) != ad_bits && !x86_pte_set_bits_atomic (pte_pa, ad_bits, &pte)) {
        ctx->cr2 = lin;
        x86_exception (ctx, 14, wbit | ubit, TRUE);
        return FALSE;
    }
    *out_pa = (pte & 0xFFFFF000u) | (lin & 0x00000FFFu);
    ctx->tlb_last_global = ((ctx->cr4 & CR4_PGE) != 0) && ((pte & (1u << 8)) != 0);
    return TRUE;
}

static void set_szp32 (X86_CPU_CTX *ctx, uint32 r)
{
    ctx->eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r == 0)          ctx->eflags |= FL_ZF;
    if (r & 0x80000000u) ctx->eflags |= FL_SF;
    ctx->eflags |= parity8 ((uint8)r);
}

static uint32 alu32 (X86_CPU_CTX *ctx, int op, uint32 a, uint32 b)
{
    t_uint64 res = 0;
    t_uint64 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0:
        res = (t_uint64)a + b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFFFFFu) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp32 (ctx, (uint32)res);
        return (uint32)res;
    case 1:
        res = (t_uint64)(a | b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp32 (ctx, (uint32)res);
        return (uint32)res;
    case 2:
        res = (t_uint64)a + b + cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFFFFFu) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp32 (ctx, (uint32)res);
        return (uint32)res;
    case 3:
        res = (t_uint64)a - b - cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp32 (ctx, (uint32)res);
        return (uint32)res;
    case 4:
        res = (t_uint64)(a & b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp32 (ctx, (uint32)res);
        return (uint32)res;
    case 5:
    case 7:
        res = (t_uint64)a - b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ (uint32)res)) & 0x80000000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp32 (ctx, (uint32)res);
        return (op == 7) ? a : (uint32)res;
    case 6:
        res = (t_uint64)(a ^ b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp32 (ctx, (uint32)res);
        return (uint32)res;
    default:
        return a;
    }
}

/* =========================================================================
 * Minimal x87 FPU (P6 integrated IEEE-754 FPU, 0xD8-0xDF)
 * ========================================================================= */
static void fpu_reset (X86_CPU_CTX *ctx)
{
    memset (&ctx->fpu, 0, sizeof (ctx->fpu));
    ctx->fpu.fcw = 0x037Fu;
    ctx->fpu.ftw = 0xFFFFu;
}

static inline int fpu_idx (X86_CPU_CTX *ctx, int i)
{
    return (ctx->fpu.top + i) & 7;
}

static void fpu_push (X86_CPU_CTX *ctx, double v)
{
    ctx->fpu.top = (ctx->fpu.top - 1) & 7;
    ctx->fpu.st[ctx->fpu.top] = v;
    ctx->fpu.fsw = (uint16)((ctx->fpu.fsw & ~0x3800u) | ((uint16)ctx->fpu.top << 11));
    ctx->fpu.ftw &= (uint16)~(3u << (ctx->fpu.top * 2));
}

static double fpu_pop (X86_CPU_CTX *ctx)
{
    double v = ctx->fpu.st[ctx->fpu.top];
    ctx->fpu.ftw |= (uint16)(3u << (ctx->fpu.top * 2));
    ctx->fpu.top = (ctx->fpu.top + 1) & 7;
    ctx->fpu.fsw = (uint16)((ctx->fpu.fsw & ~0x3800u) | ((uint16)ctx->fpu.top << 11));
    return v;
}

static float fpu_rd_f32 (X86_CPU_CTX *ctx, uint32 ea)
{
    uint32 u = x86_lin_rd32 (ctx, ea);
    float f;
    memcpy (&f, &u, sizeof (f));
    return f;
}

static void fpu_wr_f32 (X86_CPU_CTX *ctx, uint32 ea, float f)
{
    uint32 u;
    memcpy (&u, &f, sizeof (u));
    x86_lin_wr32 (ctx, ea, u);
}

static double fpu_rd_f64 (X86_CPU_CTX *ctx, uint32 ea)
{
    t_uint64 lo = x86_lin_rd32 (ctx, ea);
    t_uint64 hi = x86_lin_rd32 (ctx, ea + 4u);
    t_uint64 u = lo | (hi << 32);
    double d;
    memcpy (&d, &u, sizeof (d));
    return d;
}

static void fpu_wr_f64 (X86_CPU_CTX *ctx, uint32 ea, double d)
{
    t_uint64 u;
    memcpy (&u, &d, sizeof (u));
    if ((ea & 0xFFFu) > 0xFF8u && !x86_lin_wr_probe_span (ctx, ea, 8u))
        return;
    x86_lin_wr32 (ctx, ea, (uint32)(u & 0xFFFFFFFFu));
    x86_lin_wr32 (ctx, ea + 4u, (uint32)(u >> 32));
}

static double fpu_rd_f80 (X86_CPU_CTX *ctx, uint32 ea)
{
    t_uint64 sig = (t_uint64)x86_lin_rd32 (ctx, ea) | ((t_uint64)x86_lin_rd32 (ctx, ea + 4u) << 32);
    uint16 se = x86_lin_rd16 (ctx, ea + 8u);
    int sign = (se >> 15) & 1;
    int exp80 = (se & 0x7FFFu);
    t_uint64 u = ((t_uint64)sign << 63);
    if (exp80 == 0 && sig == 0) {
        /* zero */
    } else if (exp80 == 0x7FFF) {
        u |= (0x7FFull << 52) | ((sig & 0x7FFFFFFFFFFFFFFFull) >> 11);
    } else {
        int exp64 = exp80 - 16383 + 1023;
        if (exp64 >= 0x7FF) {
            u |= (0x7FFull << 52);
        } else if (exp64 > 0) {
            u |= ((t_uint64)exp64 << 52) | ((sig >> 11) & 0x000FFFFFFFFFFFFFull);
        }
    }
    double d;
    memcpy (&d, &u, sizeof (d));
    return d;
}

static void fpu_wr_f80 (X86_CPU_CTX *ctx, uint32 ea, double d)
{
    t_uint64 u;
    memcpy (&u, &d, sizeof (u));
    uint16 sign = (uint16)((u >> 63) & 1u);
    int exp64 = (int)((u >> 52) & 0x7FFu);
    t_uint64 frac = u & 0x000FFFFFFFFFFFFFull;
    t_uint64 sig = 0;
    uint16 se = (uint16)(sign << 15);
    if (exp64 == 0 && frac == 0) {
        /* zero */
    } else if (exp64 == 0x7FF) {
        se |= 0x7FFFu;
        sig = 0x8000000000000000ull | (frac << 11);
    } else {
        se |= (uint16)((exp64 - 1023 + 16383) & 0x7FFFu);
        sig = 0x8000000000000000ull | (frac << 11);
    }
    if ((ea & 0xFFFu) > 0xFF6u && !x86_lin_wr_probe_span (ctx, ea, 10u))
        return;
    x86_lin_wr32 (ctx, ea, (uint32)(sig & 0xFFFFFFFFu));
    x86_lin_wr32 (ctx, ea + 4u, (uint32)(sig >> 32));
    x86_lin_wr16 (ctx, ea + 8u, se);
}

static t_int64 fpu_round_int (X86_CPU_CTX *ctx, double v)
{
    /* [D19] True IEEE-754 round-to-nearest-even without C UB on out-of-range values */
    int rc = (ctx->fpu.fcw >> 10) & 3;
    if (v != v)
        return 0;
    if (v >= 9223372036854775808.0 || v < -9223372036854775808.0)
        return (t_int64)0x8000000000000000ull;
    if (rc == 1) { /* floor */
        t_int64 t = (t_int64)v;
        return (v < (double)t) ? (t - 1) : t;
    } else if (rc == 2) { /* ceil */
        t_int64 t = (t_int64)v;
        return (v > (double)t) ? (t + 1) : t;
    } else if (rc == 3) { /* truncate */
        return (t_int64)v;
    }
    /* round to nearest even */
    double av = (v < 0.0) ? -v : v;
    t_int64 t = (t_int64)av;
    double frac = av - (double)t;
    if (frac > 0.5 || (frac == 0.5 && (t & 1)))
        t++;
    return (v < 0.0) ? -t : t;
}

static int16 fpu_to_i16 (X86_CPU_CTX *ctx, double v)
{
    if (v != v || v >= 32768.0 || v < -32769.0) {
        ctx->fpu.fsw |= 0x0001u; /* IE */
        return (int16)0x8000;
    }
    t_int64 r = fpu_round_int (ctx, v);
    if (r < -32768 || r > 32767) {
        ctx->fpu.fsw |= 0x0001u;
        return (int16)0x8000;
    }
    return (int16)r;
}

static int32 fpu_to_i32 (X86_CPU_CTX *ctx, double v)
{
    if (v != v || v >= 2147483648.0 || v < -2147483649.0) {
        ctx->fpu.fsw |= 0x0001u; /* IE */
        return (int32)0x80000000u;
    }
    t_int64 r = fpu_round_int (ctx, v);
    if (r < -(t_int64)0x80000000ll || r > (t_int64)0x7FFFFFFFll) {
        ctx->fpu.fsw |= 0x0001u;
        return (int32)0x80000000u;
    }
    return (int32)r;
}

static t_uint64 fpu_to_i64 (X86_CPU_CTX *ctx, double v)
{
    if (v != v || v >= 9223372036854775808.0 || v < -9223372036854775808.0) {
        ctx->fpu.fsw |= 0x0001u; /* IE */
        return 0x8000000000000000ull;
    }
    return (t_uint64)fpu_round_int (ctx, v);
}

static void fpu_cmpi (X86_CPU_CTX *ctx, double a, double b)
{
    /* [D19] FCOMI/FCOMIP/FUCOMI/FUCOMIP: update EFLAGS ZF/PF/CF, clear OF/AF/SF */
    ctx->eflags &= ~(FL_OF | FL_SF | FL_ZF | FL_AF | FL_PF | FL_CF);
    if (a != a || b != b)
        ctx->eflags |= (FL_ZF | FL_PF | FL_CF);
    else if (a < b)
        ctx->eflags |= FL_CF;
    else if (a == b)
        ctx->eflags |= FL_ZF;
}

static void fpu_fprem (X86_CPU_CTX *ctx, t_bool ieee)
{
    /* [INTEL-SDM Vol. 2A] FPREM (D9 F8) / FPREM1 (D9 F5): partial remainder
     * ST(0) rem ST(1) without requiring -lm.  Sets C2=0 when |exp(x)-exp(y)|<64
     * and encodes the low 3 bits of the quotient in C0(Q2), C3(Q1), C1(Q0). */
    double x = ctx->fpu.st[fpu_idx (ctx, 0)];
    double y = ctx->fpu.st[fpu_idx (ctx, 1)];
    t_uint64 bx, by;
    int ex, ey, diff;

    memcpy (&bx, &x, 8);
    memcpy (&by, &y, 8);
    ex = (int)((bx >> 52) & 0x7FFu);
    ey = (int)((by >> 52) & 0x7FFu);

    ctx->fpu.fsw &= (uint16)~0x4700u; /* clear C3, C2, C1, C0 */
    if (x != x || y != y || ex == 0x7FF || y == 0.0) {
        ctx->fpu.fsw |= 0x0001u; /* IE */
        ctx->fpu.st[fpu_idx (ctx, 0)] = (x != x) ? x : (y != y) ? y : 0.0 / 0.0;
        return;
    }
    if (x == 0.0 || ey == 0x7FF)
        return;

    /* Normalize subnormals into unbiased binary exponents */
    if (ex == 0) {
        t_uint64 mx = bx & 0x000FFFFFFFFFFFFFull;
        ex = -1022;
        while (mx && (mx & (1ull << 52)) == 0) { mx <<= 1; ex--; }
    } else {
        ex -= 1023;
    }
    if (ey == 0) {
        t_uint64 my = by & 0x000FFFFFFFFFFFFFull;
        ey = -1022;
        while (my && (my & (1ull << 52)) == 0) { my <<= 1; ey--; }
    } else {
        ey -= 1023;
    }

    diff = ex - ey;
    if (diff < 64) {
        double qd = x / y;
        t_int64 q;
        if (ieee) {
            /* Round to nearest even */
            double aq = (qd < 0.0) ? -qd : qd;
            t_int64 t = (t_int64)aq;
            double frac = aq - (double)t;
            if (frac > 0.5 || (frac == 0.5 && (t & 1)))
                t++;
            q = (qd < 0.0) ? -t : t;
        } else {
            /* Truncate toward zero */
            q = (t_int64)qd;
        }
        double rem = x - (double)q * y;
        if (rem == 0.0 && (bx >> 63))
            rem = -0.0;
        ctx->fpu.st[fpu_idx (ctx, 0)] = rem;
        t_uint64 uq = (t_uint64)(q < 0 ? -q : q);
        if (uq & 4u) ctx->fpu.fsw |= 0x0100u; /* C0 = Q2 */
        if (uq & 2u) ctx->fpu.fsw |= 0x4000u; /* C3 = Q1 */
        if (uq & 1u) ctx->fpu.fsw |= 0x0200u; /* C1 = Q0 */
    } else {
        /* Partial reduction step (keep C2=1 so caller loops) */
        int sh = diff - 32;
        double scale = 1.0;
        int k = sh;
        double p2 = 2.0;
        while (k > 0) {
            if (k & 1) scale *= p2;
            k >>= 1;
            if (k) p2 *= p2;
        }
        double ys = y * scale;
        t_int64 q = (t_int64)(x / ys);
        ctx->fpu.st[fpu_idx (ctx, 0)] = x - (double)q * ys;
        ctx->fpu.fsw |= 0x0400u; /* C2 = 1 (incomplete) */
    }
}

static void fpu_cmp (X86_CPU_CTX *ctx, double a, double b)
{
    ctx->fpu.fsw &= (uint16)~0x4500u; /* clear C3, C2, C0 */
    if (a != a || b != b)       ctx->fpu.fsw |= 0x4500u; /* unordered */
    else if (a > b)             ;                           /* C3=0 C2=0 C0=0 */
    else if (a < b)             ctx->fpu.fsw |= 0x0100u; /* C0=1 */
    else                        ctx->fpu.fsw |= 0x4000u; /* C3=1 */
}

static void fpu_arith (X86_CPU_CTX *ctx, int sub, double *dst, double a, double b)
{
    switch (sub) {
    case 0: *dst = a + b; break;
    case 1: *dst = a * b; break;
    case 2: fpu_cmp (ctx, a, b); break;
    case 3: fpu_cmp (ctx, a, b); (void)fpu_pop (ctx); break;
    case 4: *dst = a - b; break;
    case 5: *dst = b - a; break;
    case 6: *dst = a / b; break;
    case 7: *dst = b / a; break;
    }
}

static void x86_exec_fpu (X86_CPU_CTX *ctx, uint8 op)
{
    /* Intel SDM Vol. 3 §2.5: CR0.EM or CR0.TS raises #NM (vector 7) on x87 opcodes */
    if (ctx->cr0 & (CR0_EM | CR0_TS)) {
        x86_exception (ctx, 7, 0u, FALSE);
        return;
    }
    uint8 modrm = fetch_u8 (ctx);
    int mod = (modrm >> 6) & 3;
    int sub = (modrm >> 3) & 7;
    int rm  = modrm & 7;
    uint32 ea = (mod != 3) ? ea_calc (ctx, modrm, NULL, NULL) : 0u;

    switch (op) {
    case 0xD8:
        if (mod != 3) {
            double b = (double)fpu_rd_f32 (ctx, ea);
            fpu_arith (ctx, sub, &ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, 0)], b);
        } else {
            double b = ctx->fpu.st[fpu_idx (ctx, rm)];
            fpu_arith (ctx, sub, &ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, 0)], b);
        }
        break;

    case 0xD9:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push (ctx, (double)fpu_rd_f32 (ctx, ea)); break;
            case 2: fpu_wr_f32 (ctx, ea, (float)ctx->fpu.st[fpu_idx (ctx, 0)]); break;
            /* Write before fpu_pop so a #PF on ea restarts with TOP intact (Win98 SE MMUTILSE.DLL OTrig). */
            case 3: fpu_wr_f32 (ctx, ea, (float)ctx->fpu.st[fpu_idx (ctx, 0)]); (void)fpu_pop (ctx); break;
            case 4: /* FLDENV */
                ctx->fpu.fcw = x86_lin_rd16 (ctx, ea);
                ctx->fpu.fsw = x86_lin_rd16 (ctx, ea + (ctx->op32 ? 4u : 2u));
                ctx->fpu.ftw = x86_lin_rd16 (ctx, ea + (ctx->op32 ? 8u : 4u));
                ctx->fpu.top = (ctx->fpu.fsw >> 11) & 7;
                break;
            case 5: ctx->fpu.fcw = x86_lin_rd16 (ctx, ea); break;
            case 6: /* FNSTENV */
                x86_lin_wr16 (ctx, ea, ctx->fpu.fcw);
                x86_lin_wr16 (ctx, ea + (ctx->op32 ? 4u : 2u), ctx->fpu.fsw);
                x86_lin_wr16 (ctx, ea + (ctx->op32 ? 8u : 4u), ctx->fpu.ftw);
                break;
            case 7: x86_lin_wr16 (ctx, ea, ctx->fpu.fcw); break;
            default: break;
            }
        } else if (sub == 0) {
            fpu_push (ctx, ctx->fpu.st[fpu_idx (ctx, rm)]);
        } else if (sub == 1) {
            double tmp = ctx->fpu.st[fpu_idx (ctx, 0)];
            ctx->fpu.st[fpu_idx (ctx, 0)] = ctx->fpu.st[fpu_idx (ctx, rm)];
            ctx->fpu.st[fpu_idx (ctx, rm)] = tmp;
        } else {
            switch (modrm) {
            case 0xD0: break; /* FNOP */
            case 0xE0: ctx->fpu.st[fpu_idx (ctx, 0)] = -ctx->fpu.st[fpu_idx (ctx, 0)]; break;
            case 0xE1: if (ctx->fpu.st[fpu_idx (ctx, 0)] < 0.0) ctx->fpu.st[fpu_idx (ctx, 0)] = -ctx->fpu.st[fpu_idx (ctx, 0)]; break;
            case 0xE4: fpu_cmp (ctx, ctx->fpu.st[fpu_idx (ctx, 0)], 0.0); break;
            case 0xE5: { /* FXAM */
                double v = ctx->fpu.st[fpu_idx (ctx, 0)];
                ctx->fpu.fsw &= (uint16)~0x4700u;
                if (v < 0.0) ctx->fpu.fsw |= 0x0200u;
                if (v == 0.0) ctx->fpu.fsw |= 0x4000u;
                else if (v != v) ctx->fpu.fsw |= 0x0100u;
                else ctx->fpu.fsw |= 0x0400u;
                break;
            }
            case 0xE8: fpu_push (ctx, 1.0); break;
            case 0xE9: fpu_push (ctx, 3.32192809488736234787); break; /* log2(10) */
            case 0xEA: fpu_push (ctx, 1.44269504088896340736); break; /* log2(e) */
            case 0xEB: fpu_push (ctx, 3.14159265358979323846); break; /* pi */
            case 0xEC: fpu_push (ctx, 0.30102999566398119521); break; /* log10(2) */
            case 0xED: fpu_push (ctx, 0.69314718055994530942); break; /* ln(2) */
            case 0xEE: fpu_push (ctx, 0.0); break;
            case 0xF5: fpu_fprem (ctx, TRUE); break;  /* FPREM1 */
            case 0xF8: fpu_fprem (ctx, FALSE); break; /* FPREM */
            case 0xFC: ctx->fpu.st[fpu_idx (ctx, 0)] = (double)fpu_round_int (ctx, ctx->fpu.st[fpu_idx (ctx, 0)]); break;
            case 0xF6: ctx->fpu.top = (ctx->fpu.top - 1) & 7; ctx->fpu.fsw = (uint16)((ctx->fpu.fsw & ~0x3800u) | (ctx->fpu.top << 11)); break; /* FDECSTP */
            case 0xF7: ctx->fpu.top = (ctx->fpu.top + 1) & 7; ctx->fpu.fsw = (uint16)((ctx->fpu.fsw & ~0x3800u) | (ctx->fpu.top << 11)); break; /* FINCSTP */
            case 0xFA: { /* FSQRT [D19] accurate IEEE sqrt without Newton domain limits */
                double x = ctx->fpu.st[fpu_idx (ctx, 0)];
                if (x < 0.0) {
                    ctx->fpu.fsw |= 0x0001u; /* IE */
                    ctx->fpu.st[fpu_idx (ctx, 0)] = 0.0 / 0.0;
                } else {
                    ctx->fpu.st[fpu_idx (ctx, 0)] = __builtin_sqrt (x);
                }
                break;
            }
            case 0xFB: /* FSINCOS [INTEL-SDM Vol. 2A] */
            case 0xFE: /* FSIN    [INTEL-SDM Vol. 2A] */
            case 0xFF: { /* FCOS  [INTEL-SDM Vol. 2A] */
                /* Portable range-reduced Taylor series (no -lm required). */
                const double pi     = 3.1415926535897932384626433832795;
                const double two_pi = 6.2831853071795864769252867665590;
                const double half_pi = 1.5707963267948966192313216916398;
                double x = ctx->fpu.st[fpu_idx (ctx, 0)];
                if (x != x || x > 1e18 || x < -1e18) {
                    ctx->fpu.fsw |= 0x0400u; /* C2 = 1 (out of range) */
                    break;
                }
                ctx->fpu.fsw &= (uint16)~0x0400u; /* C2 = 0 (in range) */
                /* Reduce modulo 2*pi into [-pi, pi] */
                double q = (double)(t_int64)(x / two_pi);
                double r = x - q * two_pi;
                if (r > pi)  r -= two_pi;
                if (r < -pi) r += two_pi;
                /* Compute sin(r) and cos(r) via folding into [-pi/2, pi/2] */
                double sr = r;
                double cos_sign = 1.0;
                if (sr > half_pi)       { sr = pi - sr;  cos_sign = -1.0; }
                else if (sr < -half_pi) { sr = -pi - sr; cos_sign = -1.0; }
                double s2 = sr * sr;
                double s_term = sr, s_sum = sr;
                double c_term = 1.0, c_sum = 1.0;
                for (int k = 1; k <= 12; k++) {
                    s_term *= -s2 / (double)((2 * k) * (2 * k + 1));
                    s_sum  += s_term;
                    c_term *= -s2 / (double)((2 * k - 1) * (2 * k));
                    c_sum  += c_term;
                }
                c_sum *= cos_sign;
                if (modrm == 0xFE) {
                    ctx->fpu.st[fpu_idx (ctx, 0)] = s_sum;
                } else if (modrm == 0xFF) {
                    ctx->fpu.st[fpu_idx (ctx, 0)] = c_sum;
                } else {
                    ctx->fpu.st[fpu_idx (ctx, 0)] = s_sum;
                    fpu_push (ctx, c_sum);
                }
                break;
            }
            default: break;
            }
        }
        break;

    case 0xDA:
        if (mod != 3) {
            double b = (double)(int32)x86_lin_rd32 (ctx, ea);
            fpu_arith (ctx, sub, &ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, 0)], b);
        } else if (modrm == 0xE9) { /* FUCOMPP */
            fpu_cmp (ctx, ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, 1)]);
            (void)fpu_pop (ctx);
            (void)fpu_pop (ctx);
        } else if (modrm >= 0xC0u && modrm <= 0xDFu) { /* FCMOVB/E/BE/U */
            t_bool take = FALSE;
            switch (sub) {
            case 0: take = (ctx->eflags & FL_CF) != 0; break;              /* FCMOVB */
            case 1: take = (ctx->eflags & FL_ZF) != 0; break;              /* FCMOVE */
            case 2: take = (ctx->eflags & (FL_CF | FL_ZF)) != 0; break;    /* FCMOVBE */
            case 3: take = (ctx->eflags & FL_PF) != 0; break;              /* FCMOVU */
            default: break;
            }
            if (take)
                ctx->fpu.st[fpu_idx (ctx, 0)] = ctx->fpu.st[fpu_idx (ctx, rm)];
        }
        break;

    case 0xDB:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push (ctx, (double)(int32)x86_lin_rd32 (ctx, ea)); break;
            case 2: x86_lin_wr32 (ctx, ea, (uint32)fpu_to_i32 (ctx, ctx->fpu.st[fpu_idx (ctx, 0)])); break;
            case 3: x86_lin_wr32 (ctx, ea, (uint32)fpu_to_i32 (ctx, ctx->fpu.st[fpu_idx (ctx, 0)])); (void)fpu_pop (ctx); break;
            case 5: fpu_push (ctx, fpu_rd_f80 (ctx, ea)); break;
            case 7: fpu_wr_f80 (ctx, ea, ctx->fpu.st[fpu_idx (ctx, 0)]); (void)fpu_pop (ctx); break;
            default: break;
            }
        } else if (modrm == 0xE2) {
            ctx->fpu.fsw &= (uint16)~0x80FFu; /* FNCLEX */
        } else if (modrm == 0xE3) {
            fpu_reset (ctx);
        } else if (modrm >= 0xC0u && modrm <= 0xDFu) { /* FCMOVNB/NE/NBE/NU */
            t_bool take = FALSE;
            switch (sub) {
            case 0: take = (ctx->eflags & FL_CF) == 0; break;              /* FCMOVNB */
            case 1: take = (ctx->eflags & FL_ZF) == 0; break;              /* FCMOVNE */
            case 2: take = (ctx->eflags & (FL_CF | FL_ZF)) == 0; break;    /* FCMOVNBE */
            case 3: take = (ctx->eflags & FL_PF) == 0; break;              /* FCMOVNU */
            default: break;
            }
            if (take)
                ctx->fpu.st[fpu_idx (ctx, 0)] = ctx->fpu.st[fpu_idx (ctx, rm)];
        } else if (modrm >= 0xE8u && modrm <= 0xF7u) { /* FUCOMI / FCOMI */
            fpu_cmpi (ctx, ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, rm)]);
        }
        break;

    case 0xDC:
        if (mod != 3) {
            double b = fpu_rd_f64 (ctx, ea);
            fpu_arith (ctx, sub, &ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, 0)], b);
        } else {
            double a = ctx->fpu.st[fpu_idx (ctx, rm)];
            double b = ctx->fpu.st[fpu_idx (ctx, 0)];
            switch (sub) {
            case 0: ctx->fpu.st[fpu_idx (ctx, rm)] = a + b; break;
            case 1: ctx->fpu.st[fpu_idx (ctx, rm)] = a * b; break;
            case 4: ctx->fpu.st[fpu_idx (ctx, rm)] = b - a; break; /* FSUBR ST(i), ST(0) */
            case 5: ctx->fpu.st[fpu_idx (ctx, rm)] = a - b; break; /* FSUB  ST(i), ST(0) */
            case 6: ctx->fpu.st[fpu_idx (ctx, rm)] = b / a; break; /* FDIVR ST(i), ST(0) */
            case 7: ctx->fpu.st[fpu_idx (ctx, rm)] = a / b; break; /* FDIV  ST(i), ST(0) */
            default: break;
            }
        }
        break;

    case 0xDD:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push (ctx, fpu_rd_f64 (ctx, ea)); break;
            case 2: fpu_wr_f64 (ctx, ea, ctx->fpu.st[fpu_idx (ctx, 0)]); break;
            case 3: fpu_wr_f64 (ctx, ea, ctx->fpu.st[fpu_idx (ctx, 0)]); (void)fpu_pop (ctx); break;
            case 4: { /* FRSTOR */
                uint32 env_sz = ctx->op32 ? 28u : 14u;
                ctx->fpu.fcw = x86_lin_rd16 (ctx, ea);
                ctx->fpu.fsw = x86_lin_rd16 (ctx, ea + (ctx->op32 ? 4u : 2u));
                ctx->fpu.ftw = x86_lin_rd16 (ctx, ea + (ctx->op32 ? 8u : 4u));
                ctx->fpu.top = (ctx->fpu.fsw >> 11) & 7;
                for (int k = 0; k < 8; k++)
                    ctx->fpu.st[fpu_idx (ctx, k)] = fpu_rd_f80 (ctx, ea + env_sz + (uint32)k * 10u);
                break;
            }
            case 6: { /* FNSAVE */
                uint32 env_sz = ctx->op32 ? 28u : 14u;
                x86_lin_wr16 (ctx, ea, ctx->fpu.fcw);
                x86_lin_wr16 (ctx, ea + (ctx->op32 ? 4u : 2u), ctx->fpu.fsw);
                x86_lin_wr16 (ctx, ea + (ctx->op32 ? 8u : 4u), ctx->fpu.ftw);
                for (int k = 0; k < 8; k++)
                    fpu_wr_f80 (ctx, ea + env_sz + (uint32)k * 10u, ctx->fpu.st[fpu_idx (ctx, k)]);
                fpu_reset (ctx);
                break;
            }
            case 7: x86_lin_wr16 (ctx, ea, ctx->fpu.fsw); break;
            default: break;
            }
        } else {
            switch (sub) {
            case 0: ctx->fpu.ftw |= (uint16)(3u << (fpu_idx (ctx, rm) * 2)); break; /* FFREE */
            case 2: ctx->fpu.st[fpu_idx (ctx, rm)] = ctx->fpu.st[fpu_idx (ctx, 0)]; break;
            case 3: /* FSTP ST(i): copy ST(0) to ST(i) *before* popping top [INTEL-SDM Vol. 2A] */
                ctx->fpu.st[fpu_idx (ctx, rm)] = ctx->fpu.st[fpu_idx (ctx, 0)];
                (void)fpu_pop (ctx);
                break;
            case 4: fpu_cmp (ctx, ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, rm)]); break;
            case 5: fpu_cmp (ctx, ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, rm)]); (void)fpu_pop (ctx); break;
            default: break;
            }
        }
        break;

    case 0xDE:
        if (mod != 3) {
            double b = (double)(int16)x86_lin_rd16 (ctx, ea);
            fpu_arith (ctx, sub, &ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, 0)], b);
        } else if (modrm == 0xD9) { /* FCOMPP */
            fpu_cmp (ctx, ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, 1)]);
            (void)fpu_pop (ctx);
            (void)fpu_pop (ctx);
        } else {
            double a = ctx->fpu.st[fpu_idx (ctx, rm)];
            double b = ctx->fpu.st[fpu_idx (ctx, 0)];
            switch (sub) {
            case 0: ctx->fpu.st[fpu_idx (ctx, rm)] = a + b; (void)fpu_pop (ctx); break;
            case 1: ctx->fpu.st[fpu_idx (ctx, rm)] = a * b; (void)fpu_pop (ctx); break;
            case 4: ctx->fpu.st[fpu_idx (ctx, rm)] = b - a; (void)fpu_pop (ctx); break;
            case 5: ctx->fpu.st[fpu_idx (ctx, rm)] = a - b; (void)fpu_pop (ctx); break;
            case 6: ctx->fpu.st[fpu_idx (ctx, rm)] = b / a; (void)fpu_pop (ctx); break;
            case 7: ctx->fpu.st[fpu_idx (ctx, rm)] = a / b; (void)fpu_pop (ctx); break;
            default: break;
            }
        }
        break;

    case 0xDF:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push (ctx, (double)(int16)x86_lin_rd16 (ctx, ea)); break;
            case 2: x86_lin_wr16 (ctx, ea, (uint16)fpu_to_i16 (ctx, ctx->fpu.st[fpu_idx (ctx, 0)])); break;
            case 3: x86_lin_wr16 (ctx, ea, (uint16)fpu_to_i16 (ctx, ctx->fpu.st[fpu_idx (ctx, 0)])); (void)fpu_pop (ctx); break;
            case 5: { /* FILD m64int */
                t_uint64 u = (t_uint64)x86_lin_rd32 (ctx, ea) | ((t_uint64)x86_lin_rd32 (ctx, ea + 4u) << 32);
                fpu_push (ctx, (double)(t_int64)u);
                break;
            }
            case 7: { /* FISTP m64int */
                t_uint64 u = fpu_to_i64 (ctx, ctx->fpu.st[fpu_idx (ctx, 0)]);
                if ((ea & 0xFFFu) > 0xFF8u && !x86_lin_wr_probe_span (ctx, ea, 8u))
                    break;
                x86_lin_wr32 (ctx, ea, (uint32)(u & 0xFFFFFFFFu));
                x86_lin_wr32 (ctx, ea + 4u, (uint32)(u >> 32));
                (void)fpu_pop (ctx);
                break;
            }
            default: break;
            }
        } else if (modrm == 0xE0) {
            set_r16 (ctx, REG_AX, ctx->fpu.fsw);
        } else if (modrm >= 0xC0u && modrm <= 0xC7u) { /* FFREEP ST(i) */
            ctx->fpu.ftw |= (uint16)(3u << (fpu_idx (ctx, rm) * 2));
            (void)fpu_pop (ctx);
        } else if (modrm >= 0xE8u && modrm <= 0xF7u) { /* FUCOMIP / FCOMIP */
            fpu_cmpi (ctx, ctx->fpu.st[fpu_idx (ctx, 0)], ctx->fpu.st[fpu_idx (ctx, rm)]);
            (void)fpu_pop (ctx);
        }
        break;
    }
}

static uint32 parity8 (uint8 v)
{
    v ^= (uint8)(v >> 4);
    v ^= (uint8)(v >> 2);
    v ^= (uint8)(v >> 1);
    return (v & 1u) ? 0u : FL_PF;
}

static void set_szp8 (X86_CPU_CTX *ctx, uint8 r)
{
    ctx->eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r == 0)    ctx->eflags |= FL_ZF;
    if (r & 0x80u) ctx->eflags |= FL_SF;
    ctx->eflags |= parity8 (r);
}

static void set_szp16 (X86_CPU_CTX *ctx, uint16 r)
{
    ctx->eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r == 0)      ctx->eflags |= FL_ZF;
    if (r & 0x8000u) ctx->eflags |= FL_SF;
    ctx->eflags |= parity8 ((uint8)r);
}

static uint8 alu8 (X86_CPU_CTX *ctx, int op, uint8 a, uint8 b)
{
    uint32 res = 0;
    uint32 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0: /* ADD */
        res = (uint32)a + b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFu) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp8 (ctx, (uint8)res);
        return (uint8)res;
    case 1: /* OR */
        res = (uint32)(a | b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 (ctx, (uint8)res);
        return (uint8)res;
    case 2: /* ADC */
        res = (uint32)a + b + cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFu) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp8 (ctx, (uint8)res);
        return (uint8)res;
    case 3: /* SBB */
        res = (uint32)a - b - cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp8 (ctx, (uint8)res);
        return (uint8)res;
    case 4: /* AND */
        res = (uint32)(a & b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 (ctx, (uint8)res);
        return (uint8)res;
    case 5: /* SUB */
    case 7: /* CMP */
        res = (uint32)a - b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x80u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp8 (ctx, (uint8)res);
        return (op == 7) ? a : (uint8)res;
    case 6: /* XOR */
        res = (uint32)(a ^ b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 (ctx, (uint8)res);
        return (uint8)res;
    default:
        return a;
    }
}

static uint16 alu16 (X86_CPU_CTX *ctx, int op, uint16 a, uint16 b)
{
    uint32 res = 0;
    uint32 cf_in = (ctx->eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0:
        res = (uint32)a + b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp16 (ctx, (uint16)res);
        return (uint16)res;
    case 1:
        res = (uint32)(a | b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp16 (ctx, (uint16)res);
        return (uint16)res;
    case 2:
        res = (uint32)a + b + cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp16 (ctx, (uint16)res);
        return (uint16)res;
    case 3:
        res = (uint32)a - b - cf_in;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp16 (ctx, (uint16)res);
        return (uint16)res;
    case 4:
        res = (uint32)(a & b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp16 (ctx, (uint16)res);
        return (uint16)res;
    case 5:
    case 7:
        res = (uint32)a - b;
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) ctx->eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) ctx->eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) ctx->eflags |= FL_AF;
        set_szp16 (ctx, (uint16)res);
        return (op == 7) ? a : (uint16)res;
    case 6:
        res = (uint32)(a ^ b);
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp16 (ctx, (uint16)res);
        return (uint16)res;
    default:
        return a;
    }
}

static uint32 ea_calc (X86_CPU_CTX *ctx, uint8 modrm, uint16 *out_seg, uint32 *out_off)
{
    uint8 mod = (uint8)(modrm >> 6);
    uint8 rm  = (uint8)(modrm & 7u);
    int def_seg = SEG_DS;
    uint32 off = 0;

    if (!ctx->addr32) {
        uint16 o16 = 0;
        if (mod == 0 && rm == 6) {
            o16 = fetch_u16 (ctx);
        } else {
            switch (rm) {
            case 0: o16 = (uint16)(get_r16 (ctx, REG_BX) + get_r16 (ctx, REG_SI)); break;
            case 1: o16 = (uint16)(get_r16 (ctx, REG_BX) + get_r16 (ctx, REG_DI)); break;
            case 2: o16 = (uint16)(get_r16 (ctx, REG_BP) + get_r16 (ctx, REG_SI)); def_seg = SEG_SS; break;
            case 3: o16 = (uint16)(get_r16 (ctx, REG_BP) + get_r16 (ctx, REG_DI)); def_seg = SEG_SS; break;
            case 4: o16 = get_r16 (ctx, REG_SI); break;
            case 5: o16 = get_r16 (ctx, REG_DI); break;
            case 6: o16 = get_r16 (ctx, REG_BP); def_seg = SEG_SS; break;
            case 7: o16 = get_r16 (ctx, REG_BX); break;
            }
            if (mod == 1)      o16 = (uint16)(o16 + (uint16)fetch_s8 (ctx));
            else if (mod == 2) o16 = (uint16)(o16 + fetch_u16 (ctx));
        }
        off = o16;
    } else {
        /* 32-bit addressing mode with SIB support */
        if (rm == 4) {
            uint8 sib = fetch_u8 (ctx);
            uint8 scale = (uint8)(sib >> 6);
            uint8 idx   = (uint8)((sib >> 3) & 7u);
            uint8 base  = (uint8)(sib & 7u);
            uint32 base_val = (mod == 0 && base == 5) ? fetch_u32 (ctx) : ctx->er[base];
            if (base == 4 || (mod != 0 && base == 5))
                def_seg = SEG_SS;
            uint32 idx_val = (idx == 4) ? 0u : (ctx->er[idx] << scale);
            off = base_val + idx_val;
        } else if (mod == 0 && rm == 5) {
            off = fetch_u32 (ctx);
        } else {
            off = ctx->er[rm];
            if (rm == 4 || rm == 5)
                def_seg = SEG_SS;
        }
        if (mod == 1)      off += (uint32)(int32)fetch_s8 (ctx);
        else if (mod == 2) off += fetch_u32 (ctx);
    }

    int seg_i = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : def_seg;
    uint16 seg = ctx->seg[seg_i];
    if (out_seg) *out_seg = seg;
    if (out_off) {
        *out_off = off;
        return seg_addr (ctx, seg_i, off);
    }
    return seg_addr_chk (ctx, seg_i, off, 1u);
}

static uint8 rd_rm8 (X86_CPU_CTX *ctx, uint8 modrm, uint32 *ea_cache)
{
    if ((modrm >> 6) == 3)
        return get_r8 (ctx, modrm & 7);
    uint32 ea = ea_calc (ctx, modrm, NULL, NULL);
    if (ea_cache) *ea_cache = ea;
    return x86_lin_rd8 (ctx, ea);
}

static void wr_rm8 (X86_CPU_CTX *ctx, uint8 modrm, uint8 val, uint32 ea_cache, t_bool have_ea)
{
    if ((modrm >> 6) == 3) {
        set_r8 (ctx, modrm & 7, val);
        return;
    }
    uint32 ea = have_ea ? ea_cache : ea_calc (ctx, modrm, NULL, NULL);
    x86_lin_wr8 (ctx, ea, val);
}

static uint16 rd_rm16 (X86_CPU_CTX *ctx, uint8 modrm, uint32 *ea_cache)
{
    if ((modrm >> 6) == 3)
        return get_r16 (ctx, modrm & 7);
    uint32 ea = ea_calc (ctx, modrm, NULL, NULL);
    if (ea_cache) *ea_cache = ea;
    return x86_lin_rd16 (ctx, ea);
}

static void wr_rm16 (X86_CPU_CTX *ctx, uint8 modrm, uint16 val, uint32 ea_cache, t_bool have_ea)
{
    if ((modrm >> 6) == 3) {
        set_r16 (ctx, modrm & 7, val);
        return;
    }
    uint32 ea = have_ea ? ea_cache : ea_calc (ctx, modrm, NULL, NULL);
    x86_lin_wr16 (ctx, ea, val);
}

static uint32 rd_rm32 (X86_CPU_CTX *ctx, uint8 modrm, uint32 *ea_cache)
{
    if ((modrm >> 6) == 3)
        return ctx->er[modrm & 7];
    uint32 ea = ea_calc (ctx, modrm, NULL, NULL);
    if (ea_cache) *ea_cache = ea;
    return x86_lin_rd32 (ctx, ea);
}

static void wr_rm32 (X86_CPU_CTX *ctx, uint8 modrm, uint32 val, uint32 ea_cache, t_bool have_ea)
{
    if ((modrm >> 6) == 3) {
        ctx->er[modrm & 7] = val;
        return;
    }
    uint32 ea = have_ea ? ea_cache : ea_calc (ctx, modrm, NULL, NULL);
    x86_lin_wr32 (ctx, ea, val);
}

static t_bool eval_cc (X86_CPU_CTX *ctx, uint8 cc)
{
    t_bool cf = (ctx->eflags & FL_CF) != 0;
    t_bool pf = (ctx->eflags & FL_PF) != 0;
    t_bool zf = (ctx->eflags & FL_ZF) != 0;
    t_bool sf = (ctx->eflags & FL_SF) != 0;
    t_bool of = (ctx->eflags & FL_OF) != 0;
    switch (cc & 0x0Fu) {
    case 0x0: return of;
    case 0x1: return !of;
    case 0x2: return cf;
    case 0x3: return !cf;
    case 0x4: return zf;
    case 0x5: return !zf;
    case 0x6: return cf || zf;
    case 0x7: return !cf && !zf;
    case 0x8: return sf;
    case 0x9: return !sf;
    case 0xA: return pf;
    case 0xB: return !pf;
    case 0xC: return sf != of;
    case 0xD: return sf == of;
    case 0xE: return zf || (sf != of);
    case 0xF: return !zf && (sf == of);
    }
    return FALSE;
}

static uint8 shift8 (X86_CPU_CTX *ctx, int op, uint8 v, uint8 cnt)
{
    cnt &= 0x1Fu;
    if (cnt == 0)
        return v;
    uint8 orig = v;
    uint8 cf = (ctx->eflags & FL_CF) ? 1u : 0u;
    for (uint8 i = 0; i < cnt; i++) {
        switch (op) {
        case 0: cf = (v >> 7) & 1u; v = (uint8)((v << 1) | cf); break;
        case 1: cf = v & 1u; v = (uint8)((v >> 1) | (cf << 7)); break;
        case 2: { uint8 ncf = (v >> 7) & 1u; v = (uint8)((v << 1) | cf); cf = ncf; break; }
        case 3: { uint8 ncf = v & 1u; v = (uint8)((v >> 1) | (cf << 7)); cf = ncf; break; }
        case 4:
        case 6: cf = (v >> 7) & 1u; v = (uint8)(v << 1); break;
        case 5: cf = v & 1u; v = (uint8)(v >> 1); break;
        case 7: cf = v & 1u; v = (uint8)((int8)v >> 1); break;
        }
    }
    if (cf) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
    if (cnt == 1) {
        t_bool of = FALSE;
        if (op == 0 || op == 2 || op == 4 || op == 6) of = (((v >> 7) & 1u) ^ cf) != 0;
        else if (op == 1 || op == 3)                  of = (((v >> 7) ^ (v >> 6)) & 1u) != 0;
        else if (op == 5)                             of = (orig & 0x80u) != 0;
        if (of) ctx->eflags |= FL_OF; else ctx->eflags &= ~FL_OF;
    }
    if (op >= 4)
        set_szp8 (ctx, v);
    return v;
}

static uint32 shift32 (X86_CPU_CTX *ctx, int op, uint32 v, uint8 cnt)
{
    cnt &= 0x1Fu;
    if (cnt == 0)
        return v;
    uint32 orig = v;
    uint32 cf = (ctx->eflags & FL_CF) ? 1u : 0u;
    for (uint8 i = 0; i < cnt; i++) {
        switch (op) {
        case 0: cf = (v >> 31) & 1u; v = (v << 1) | cf; break;
        case 1: cf = v & 1u; v = (v >> 1) | (cf << 31); break;
        case 2: { uint32 ncf = (v >> 31) & 1u; v = (v << 1) | cf; cf = ncf; break; }
        case 3: { uint32 ncf = v & 1u; v = (v >> 1) | (cf << 31); cf = ncf; break; }
        case 4:
        case 6: cf = (v >> 31) & 1u; v = v << 1; break;
        case 5: cf = v & 1u; v = v >> 1; break;
        case 7: cf = v & 1u; v = (uint32)((int32)v >> 1); break;
        }
    }
    if (cf) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
    if (cnt == 1) {
        t_bool of = FALSE;
        if (op == 0 || op == 2 || op == 4 || op == 6) of = (((v >> 31) & 1u) ^ cf) != 0;
        else if (op == 1 || op == 3)                  of = (((v >> 31) ^ (v >> 30)) & 1u) != 0;
        else if (op == 5)                             of = (orig & 0x80000000u) != 0;
        if (of) ctx->eflags |= FL_OF; else ctx->eflags &= ~FL_OF;
    }
    if (op >= 4)
        set_szp32 (ctx, v);
    return v;
}

static uint16 shift16 (X86_CPU_CTX *ctx, int op, uint16 v, uint8 cnt)
{
    cnt &= 0x1Fu;
    if (cnt == 0)
        return v;
    uint16 orig = v;
    uint16 cf = (ctx->eflags & FL_CF) ? 1u : 0u;
    for (uint8 i = 0; i < cnt; i++) {
        switch (op) {
        case 0: cf = (v >> 15) & 1u; v = (uint16)((v << 1) | cf); break;
        case 1: cf = v & 1u; v = (uint16)((v >> 1) | (cf << 15)); break;
        case 2: { uint16 ncf = (v >> 15) & 1u; v = (uint16)((v << 1) | cf); cf = ncf; break; }
        case 3: { uint16 ncf = v & 1u; v = (uint16)((v >> 1) | (cf << 15)); cf = ncf; break; }
        case 4:
        case 6: cf = (v >> 15) & 1u; v = (uint16)(v << 1); break;
        case 5: cf = v & 1u; v = (uint16)(v >> 1); break;
        case 7: cf = v & 1u; v = (uint16)((int16)v >> 1); break;
        }
    }
    if (cf) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
    if (cnt == 1) {
        t_bool of = FALSE;
        if (op == 0 || op == 2 || op == 4 || op == 6) of = (((v >> 15) & 1u) ^ cf) != 0;
        else if (op == 1 || op == 3)                  of = (((v >> 15) ^ (v >> 14)) & 1u) != 0;
        else if (op == 5)                             of = (orig & 0x8000u) != 0;
        if (of) ctx->eflags |= FL_OF; else ctx->eflags &= ~FL_OF;
    }
    if (op >= 4)
        set_szp16 (ctx, v);
    return v;
}

static void x86_intr_ex (X86_CPU_CTX *ctx, uint8 vec, uint32 err_code, t_bool has_err, t_bool is_sw)
{
    ctx->halted = FALSE;
    if (ctx->cr0 & CR0_PE) {
        /* Protected-mode IDT interrupt/trap gate (8-byte descriptor) */
        uint32 off = (uint32)vec * 8u;
        uint8  cpl = x86_cpl (ctx);
        t_bool from_v86 = is_v86 (ctx);
        if (off + 7u > (uint32)ctx->idtr.limit) {
            x86_exception (ctx, 13, ((uint32)vec << 3) | 2u | (is_sw ? 0u : 1u), TRUE);
            return;
        }
        /* Intel SDM Vol. 3 §4.6: IDT/GDT/TSS reads are implicit supervisor accesses */
        t_bool prev_sup = ctx->sup_access;
        ctx->sup_access = TRUE;
        uint32 daddr = ctx->idtr.base + off;
        uint32 lo = x86_lin_rd32 (ctx, daddr);
        uint32 hi = x86_lin_rd32 (ctx, daddr + 4u);
        uint8  gate_dpl = (uint8)((hi >> 13) & 3u);
        if (is_sw && !from_v86 && gate_dpl < cpl) {
            ctx->sup_access = prev_sup;
            x86_exception (ctx, 13, ((uint32)vec << 3) | 2u, TRUE);
            return;
        }
        if (!(hi & (1u << 15))) {
            ctx->sup_access = prev_sup;
            x86_exception (ctx, 11, ((uint32)vec << 3) | 2u | (is_sw ? 0u : 1u), TRUE);
            return;
        }
        uint32 old_eflags = ctx->eflags;
        uint16 old_cs = ctx->seg[SEG_CS];
        uint32 old_eip = ctx->eip;
        uint16 old_ss = ctx->seg[SEG_SS];
        uint32 old_sp = ctx->er[REG_SP];
        uint16 old_es = ctx->seg[SEG_ES];
        uint16 old_ds = ctx->seg[SEG_DS];
        uint16 old_fs = ctx->seg[SEG_FS];
        uint16 old_gs = ctx->seg[SEG_GS];
        /* Clear VM before loading PM descriptors */
        ctx->eflags &= ~(FL_VM | FL_RF | FL_NT);
        uint16 sel = (uint16)(lo >> 16);
        uint32 target = (lo & 0xFFFFu) | (hi & 0xFFFF0000u);
        uint8  type = (uint8)((hi >> 8) & 0x0Fu);
        t_bool is32 = (type == 0x0Eu || type == 0x0Fu);
        uint32 tlo = 0, thi = 0;
        uint8 dpl = cpl;
        if (desc_read (ctx, sel, &tlo, &thi))
            dpl = (uint8)((thi >> 13) & 3u);
        if (from_v86 || dpl < cpl) {
            /* Privilege level change via TSS ring stack (Intel SDM Vol. 3 §6.12.1 / §20.2.6) */
            t_bool tss32 = ((ctx->tr_c.access & 0x0Fu) >= 9u);
            uint32 new_sp;
            uint16 new_ss;
            if (tss32) {
                new_sp = x86_lin_rd32 (ctx, ctx->tr_c.base + 4u + (uint32)dpl * 8u);
                new_ss = x86_lin_rd16 (ctx, ctx->tr_c.base + 8u + (uint32)dpl * 8u);
            } else {
                new_sp = x86_lin_rd16 (ctx, ctx->tr_c.base + 2u + (uint32)dpl * 4u);
                new_ss = x86_lin_rd16 (ctx, ctx->tr_c.base + 4u + (uint32)dpl * 4u);
            }
            seg_load_raw (ctx, SEG_SS, new_ss);
            if (ctx->segc[SEG_SS].db32) ctx->er[REG_SP] = new_sp;
            else set_r16 (ctx, REG_SP, (uint16)new_sp);
            ctx->sup_access = (dpl == 0u);
            if (from_v86) {
                /* V86 -> Ring 0 pushes GS, FS, DS, ES before SS, ESP */
                if (is32) {
                    push32 (ctx, (uint32)old_gs); push32 (ctx, (uint32)old_fs);
                    push32 (ctx, (uint32)old_ds); push32 (ctx, (uint32)old_es);
                } else {
                    push16 (ctx, old_gs); push16 (ctx, old_fs);
                    push16 (ctx, old_ds); push16 (ctx, old_es);
                }
                seg_load_raw (ctx, SEG_DS, 0); seg_load_raw (ctx, SEG_ES, 0);
                seg_load_raw (ctx, SEG_FS, 0); seg_load_raw (ctx, SEG_GS, 0);
            }
            if (is32) { push32 (ctx, (uint32)old_ss); push32 (ctx, old_sp); }
            else      { push16 (ctx, old_ss);         push16 (ctx, (uint16)old_sp); }
        } else {
            ctx->sup_access = (dpl == 0u);
        }
        if (is32) {
            push32 (ctx, old_eflags | 0x02u);
            push32 (ctx, (uint32)old_cs);
            push32 (ctx, old_eip);
            if (has_err) push32 (ctx, err_code);
        } else {
            push16 (ctx, (uint16)((old_eflags & 0x7FD5u) | 0x0002u));
            push16 (ctx, old_cs);
            push16 (ctx, (uint16)(old_eip & 0xFFFFu));
            if (has_err) push16 (ctx, (uint16)err_code);
            target &= 0xFFFFu;
        }
        ctx->sup_access = prev_sup;
        if (type == 0x0Eu || type == 0x06u) /* Interrupt gate clears IF */
            ctx->eflags &= ~(FL_IF | FL_TF);
        else
            ctx->eflags &= ~FL_TF;
        seg_load_raw (ctx, SEG_CS, (uint16)((sel & ~3u) | dpl));
        ctx->eip = target;
        return;
    }
    push16 (ctx, (uint16)((ctx->eflags & 0x7FD5u) | 0x0002u));
    push16 (ctx, ctx->seg[SEG_CS]);
    push16 (ctx, (uint16)(ctx->eip & 0xFFFFu));
    ctx->eflags &= ~(FL_IF | FL_TF);
    uint32 ivt = (uint32)vec * 4u;
    ctx->eip = x86_cpu_phys_rd16 (ctx, ivt);
    seg_load_raw (ctx, SEG_CS, x86_cpu_phys_rd16 (ctx, ivt + 2u));
}

void x86_intr (X86_CPU_CTX *ctx, uint8 vec)
{
    ctx->intr_depth = 1u;
    x86_intr_ex (ctx, vec, 0u, FALSE, FALSE);
    ctx->intr_depth = 0u;
}

/* CPU DEV_DEBUG flags: user-mode (CPL 3, non-V86) and kernel exception tracing. */

static DEBTAB cpu_deb[] = {
    { "EXC",  DBG_CPU_EXC,  "CPL3 protected-mode exceptions (excluding #PF)" },
    { "PF",   DBG_CPU_PF,   "CPL3 protected-mode page faults" },
    { "KEXC", DBG_CPU_KEXC, "CPL0 exceptions, #DF, and triple-fault resets" },
    { NULL, 0 }
};

static void x86_exception (X86_CPU_CTX *ctx, uint8 vec, uint32 err_code, t_bool has_err)
{
    t_bool was_in_step = ctx->in_step;
    /* [A4] Escalate faults occurring during exception/IRQ delivery to #DF,
     * and escalate a fault during #DF delivery to a triple-fault reset. */
    if (ctx->intr_depth >= 2u) {
        if (cpu_dev.dctrl & DBG_CPU_KEXC)
            sim_debug (DBG_CPU_KEXC, &cpu_dev,
                       "TRIPLE-FAULT vec=%02X err=%08X cs:eip=%04X:%08X cr2=%08X ss:esp=%04X:%08X\n",
                       vec, has_err ? err_code : 0u, ctx->seg[SEG_CS], ctx->eip, ctx->cr2,
                       ctx->seg[SEG_SS], ctx->er[REG_SP]);
        ctx->intr_depth = 0u;
        ctx->in_step = FALSE;
        ctx->sup_access = FALSE;
        x86_request_reset ();
        longjmp (ctx->fault_jb, 1);
    }
    if (ctx->intr_depth == 1u && vec != 8u) {
        if (cpu_dev.dctrl & DBG_CPU_KEXC)
            sim_debug (DBG_CPU_KEXC, &cpu_dev,
                       "DOUBLE-FAULT from vec=%02X err=%08X cs:eip=%04X:%08X cr2=%08X ss:esp=%04X:%08X\n",
                       vec, has_err ? err_code : 0u, ctx->seg[SEG_CS], ctx->eip, ctx->cr2,
                       ctx->seg[SEG_SS], ctx->er[REG_SP]);
        ctx->intr_depth = 2u;
        ctx->sup_access = FALSE;
        x86_intr_ex (ctx, 8u, 0u, TRUE, FALSE);
        ctx->intr_depth = 0u;
        longjmp (ctx->fault_jb, 1);
    }
    ctx->in_step = FALSE;
    ctx->sup_access = FALSE;
    if (was_in_step) {
        ctx->eip = ctx->step_eip;
        ctx->er[REG_SP] = ctx->step_esp;
        /* Only restore step_eflags for interpreted instructions; JIT blocks execute
         * multiple instructions and update EFLAGS (e.g. STI) before a #PF. */
        if (ctx->step_eflags_valid)
            ctx->eflags = ctx->step_eflags;
    }
    ctx->step_eflags_valid = FALSE;
    if (cpu_dev.dctrl && !is_v86 (ctx)) {
        uint32 m = (x86_cpl (ctx) == 3u)
            ? ((vec == 14u) ? DBG_CPU_PF : DBG_CPU_EXC)
            : DBG_CPU_KEXC;
        if (cpu_dev.dctrl & m)
            sim_debug (m, &cpu_dev,
                       "cpl=%u vec=%02X err=%08X cs:eip=%04X:%08X cr2=%08X eax=%08X ebx=%08X "
                       "ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X\n",
                       x86_cpl (ctx), vec, has_err ? err_code : 0u, ctx->seg[SEG_CS], ctx->eip, ctx->cr2,
                       ctx->er[REG_AX], ctx->er[REG_BX], ctx->er[REG_CX], ctx->er[REG_DX],
                       ctx->er[REG_SI], ctx->er[REG_DI], ctx->er[REG_BP], ctx->er[REG_SP]);
    }
    ctx->intr_depth++;
    x86_intr_ex (ctx, vec, err_code, has_err, FALSE);
    ctx->intr_depth--;
    longjmp (ctx->fault_jb, 1);
}

/* =========================================================================
 * P6 CPUID (Intel Pentium Pro 200, 1 MB L2, Family 6 / Model 1 / Stepping 9)
 * ========================================================================= */
static void exec_cpuid (X86_CPU_CTX *ctx)
{
    uint32 leaf = ctx->er[REG_AX];
    if (x86_sys.machine == X86_MACH_K8) {
        switch (leaf) {
        case 0:
            ctx->er[REG_AX] = 1u;
            ctx->er[REG_BX] = 0x68747541u; /* "Auth" */
            ctx->er[REG_DX] = 0x69746E65u; /* "enti" */
            ctx->er[REG_CX] = 0x444D4163u; /* "cAMD" */
            return;
        case 1:
            ctx->er[REG_AX] = 0x00000F58u; /* AMD Opteron K8 */
            ctx->er[REG_BX] = (ctx->apic_id << 24) | 0x00000800u;
            ctx->er[REG_CX] = 0u;
            ctx->er[REG_DX] = PPRO_CPUID_EDX | PPRO_FEAT_PAE |
                              (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
            return;
        case 0x80000000u:
            ctx->er[REG_AX] = 0x80000008u;
            ctx->er[REG_BX] = 0x68747541u;
            ctx->er[REG_DX] = 0x69746E65u;
            ctx->er[REG_CX] = 0x444D4163u;
            return;
        case 0x80000001u:
            ctx->er[REG_AX] = 0x00000F58u;
            ctx->er[REG_BX] = 0u;
            ctx->er[REG_CX] = 1u; /* LAHF/SAHF */
            ctx->er[REG_DX] = (1u << 11) | (1u << 20) | (1u << 23) | (1u << 24) | (1u << 29);
            return;
        case 0x80000002u:
            memcpy (&ctx->er[REG_AX], "AMD ", 4);
            memcpy (&ctx->er[REG_BX], "Opte", 4);
            memcpy (&ctx->er[REG_CX], "ron(", 4);
            memcpy (&ctx->er[REG_DX], "tm) ", 4);
            return;
        case 0x80000003u:
            memcpy (&ctx->er[REG_AX], "Proc", 4);
            memcpy (&ctx->er[REG_BX], "esso", 4);
            memcpy (&ctx->er[REG_CX], "r 24", 4);
            memcpy (&ctx->er[REG_DX], "6   ", 4);
            return;
        case 0x80000004u:
            memcpy (&ctx->er[REG_AX], "    ", 4);
            memcpy (&ctx->er[REG_BX], "    ", 4);
            memcpy (&ctx->er[REG_CX], "    ", 4);
            memcpy (&ctx->er[REG_DX], "    ", 4);
            return;
        case 0x80000008u:
            ctx->er[REG_AX] = 0x00003028u; /* 48-bit VA, 40-bit PA */
            ctx->er[REG_BX] = 0u;
            ctx->er[REG_CX] = 0u;
            ctx->er[REG_DX] = 0u;
            return;
        default:
            ctx->er[REG_AX] = ctx->er[REG_BX] = ctx->er[REG_CX] = ctx->er[REG_DX] = 0u;
            return;
        }
    }
    switch (leaf) {
    case 0:
        ctx->er[REG_AX] = PPRO_CPUID_MAX_LEAF;
        ctx->er[REG_BX] = 0x756E6547u;   /* "Genu" */
        ctx->er[REG_DX] = 0x49656E69u;   /* "ineI" */
        ctx->er[REG_CX] = 0x6C65746Eu;   /* "ntel" */
        break;
    case 1:
        ctx->er[REG_AX] = PPRO_CPUID_SIG;
        ctx->er[REG_BX] = (ctx->apic_id << 24);
        ctx->er[REG_CX] = 0u;
        ctx->er[REG_DX] = PPRO_CPUID_EDX;
        break;
    case 2:
        /* Pentium Pro 1 MB L2 cache/TLB descriptor bytes (Intel SDM Table 3-12) */
        ctx->er[REG_AX] = 0x03020101u;
        ctx->er[REG_BX] = 0x00000000u;
        ctx->er[REG_CX] = 0x00000000u;
        ctx->er[REG_DX] = 0x0C040844u;   /* 44h = 1 MB unified L2 cache */
        break;
    default:
        ctx->er[REG_AX] = 0u;
        ctx->er[REG_BX] = 0u;
        ctx->er[REG_CX] = 0u;
        ctx->er[REG_DX] = 0u;
        break;
    }
}

/* =========================================================================
 * 0x0F two-byte opcode handler (Pentium Pro / P6)
 * ========================================================================= */
static t_stat x86_exec_0f (X86_CPU_CTX *ctx)
{
    uint8 op2 = fetch_u8 (ctx);
    uint8 modrm;

    /* Jcc rel16/rel32 (0x0F 0x80..0x8F) */
    if (op2 >= 0x80 && op2 <= 0x8F) {
        if (ctx->op32) {
            int32 d = fetch_s32 (ctx);
            if (eval_cc (ctx, op2))
                ctx->eip = (uint32)((int32)ctx->eip + d);
        } else {
            int16 d = fetch_s16 (ctx);
            if (eval_cc (ctx, op2))
                ctx->eip = (uint16)(ctx->eip + d);
        }
        return SCPE_OK;
    }

    /* CMOVcc r, r/m (0x0F 0x40..0x4F) */
    if (op2 >= 0x40 && op2 <= 0x4F) {
        modrm = fetch_u8 (ctx);
        int reg = (modrm >> 3) & 7;
        if (ctx->op32) {
            uint32 s = rd_rm32 (ctx, modrm, NULL);
            if (eval_cc (ctx, op2)) ctx->er[reg] = s;
        } else {
            uint16 s = rd_rm16 (ctx, modrm, NULL);
            if (eval_cc (ctx, op2)) set_r16 (ctx, reg, s);
        }
        return SCPE_OK;
    }

    /* SETcc r/m8 (0x0F 0x90..0x9F) */
    if (op2 >= 0x90 && op2 <= 0x9F) {
        modrm = fetch_u8 (ctx);
        wr_rm8 (ctx, modrm, eval_cc (ctx, op2) ? 1u : 0u, 0, FALSE);
        return SCPE_OK;
    }

    /* BSWAP r32 (0x0F 0xC8..0xCF) */
    if (op2 >= 0xC8 && op2 <= 0xCF) {
        uint32 v = ctx->er[op2 & 7];
        ctx->er[op2 & 7] = ((v >> 24) & 0x000000FFu) |
                              ((v >> 8)  & 0x0000FF00u) |
                              ((v << 8)  & 0x00FF0000u) |
                              ((v << 24) & 0xFF000000u);
        return SCPE_OK;
    }

    switch (op2) {
    case 0x00: { /* Group 6: SLDT/STR/LLDT/LTR/VERR/VERW */
        if (!(ctx->cr0 & CR0_PE) || is_v86 (ctx)) {
            x86_exception (ctx, 6, 0u, FALSE);
            return SCPE_OK;
        }
        modrm = fetch_u8 (ctx);
        int sub = (modrm >> 3) & 7;
        switch (sub) {
        case 0: /* SLDT: zero-extends into r32 on P6 when mod==3 && op32 */
            if ((modrm >> 6) == 3 && ctx->op32) ctx->er[modrm & 7] = ctx->ldtr;
            else wr_rm16 (ctx, modrm, ctx->ldtr, 0, FALSE);
            break;
        case 1: /* STR: zero-extends into r32 on P6 when mod==3 && op32 */
            if ((modrm >> 6) == 3 && ctx->op32) ctx->er[modrm & 7] = ctx->tr;
            else wr_rm16 (ctx, modrm, ctx->tr, 0, FALSE);
            break;
        case 2: { /* LLDT */
            if (x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
            uint16 sel = rd_rm16 (ctx, modrm, NULL);
            ctx->ldtr = sel;
            uint32 lo = 0, hi = 0;
            if ((sel & 0xFFFCu) == 0)
                memset (&ctx->ldtr_c, 0, sizeof (X86_SEG_CACHE));
            else if (desc_read (ctx, sel, &lo, &hi))
                desc_parse (ctx, lo, hi, &ctx->ldtr_c);
            break;
        }
        case 3: { /* LTR */
            if (x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
            uint16 sel = rd_rm16 (ctx, modrm, NULL);
            ctx->tr = sel;
            uint32 lo = 0, hi = 0;
            if (desc_read (ctx, sel, &lo, &hi))
                desc_parse (ctx, lo, hi, &ctx->tr_c);
            break;
        }
        case 4: case 5: { /* VERR / VERW */
            uint16 sel = rd_rm16 (ctx, modrm, NULL);
            uint32 lo = 0, hi = 0;
            t_bool ok = FALSE;
            if (desc_read (ctx, sel, &lo, &hi)) {
                uint8 acc = (uint8)((hi >> 8) & 0xFFu);
                uint8 dpl = (uint8)((acc >> 5) & 3u);
                uint8 rpl = (uint8)(sel & 3u);
                uint8 cpl = x86_cpl (ctx);
                t_bool conforming = (acc & 0x0Cu) == 0x0Cu;
                if ((acc & 0x90u) == 0x90u && (conforming || (dpl >= cpl && dpl >= rpl))) {
                    if (sub == 4) ok = !(acc & 0x08u) || ((acc & 0x02u) != 0); /* data or readable code */
                    else          ok = !(acc & 0x08u) && ((acc & 0x02u) != 0); /* writable data */
                }
            }
            if (ok) ctx->eflags |= FL_ZF; else ctx->eflags &= ~FL_ZF;
            break;
        }
        default:
            x86_exception (ctx, 6, 0u, FALSE);
            break;
        }
        return SCPE_OK;
    }

    case 0x01: { /* SGDT/SIDT/LGDT/LIDT/SMSW/LMSW/INVLPG */
        modrm = fetch_u8 (ctx);
        int sub = (modrm >> 3) & 7;
        uint32 ea = 0;
        if ((sub == 2 || sub == 3 || sub == 6 || sub == 7) &&
            (ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) {
            x86_exception (ctx, 13, 0u, TRUE);
            return SCPE_OK;
        }
        switch (sub) {
        case 0: /* SGDT */
            ea = ea_calc (ctx, modrm, NULL, NULL);
            if ((ea & 0xFFFu) > 0xFFAu && !x86_lin_wr_probe_span (ctx, ea, 6u))
                break;
            x86_lin_wr16 (ctx, ea, ctx->gdtr.limit);
            x86_lin_wr32 (ctx, ea + 2u, ctx->gdtr.base);
            break;
        case 1: /* SIDT */
            ea = ea_calc (ctx, modrm, NULL, NULL);
            if ((ea & 0xFFFu) > 0xFFAu && !x86_lin_wr_probe_span (ctx, ea, 6u))
                break;
            x86_lin_wr16 (ctx, ea, ctx->idtr.limit);
            x86_lin_wr32 (ctx, ea + 2u, ctx->idtr.base);
            break;
        case 2: /* LGDT */
            ea = ea_calc (ctx, modrm, NULL, NULL);
            ctx->gdtr.limit = x86_lin_rd16 (ctx, ea);
            ctx->gdtr.base  = x86_lin_rd32 (ctx, ea + 2u);
            if (!ctx->op32) ctx->gdtr.base &= 0x00FFFFFFu;
            break;
        case 3: /* LIDT */
            ea = ea_calc (ctx, modrm, NULL, NULL);
            ctx->idtr.limit = x86_lin_rd16 (ctx, ea);
            ctx->idtr.base  = x86_lin_rd32 (ctx, ea + 2u);
            if (!ctx->op32) ctx->idtr.base &= 0x00FFFFFFu;
            break;
        case 4: /* SMSW: zero-extends into r32 on P6 when mod==3 && op32 */
            if ((modrm >> 6) == 3 && ctx->op32) ctx->er[modrm & 7] = ctx->cr0 & 0xFFFFu;
            else wr_rm16 (ctx, modrm, (uint16)(ctx->cr0 & 0xFFFFu), 0, FALSE);
            break;
        case 6: { /* LMSW (cannot clear CR0.PE once set) */
            uint16 msw = rd_rm16 (ctx, modrm, NULL);
            ctx->cr0 = (ctx->cr0 & 0xFFFF0000u) | msw | (ctx->cr0 & CR0_PE);
            x86_tlb_flush_all (ctx);
            break;
        }
        case 7: { /* INVLPG (does not fault on segment limit) */
            uint16 s = 0;
            uint32 off = 0;
            uint32 lin = ea_calc (ctx, modrm, &s, &off);
            x86_tlb_invlpg (ctx, lin);
            break;
        }
        default:
            x86_exception (ctx, 6, 0u, FALSE);
            break;
        }
        return SCPE_OK;
    }

    case 0x02: { /* LAR r16/32, r/m16 */
        if (!(ctx->cr0 & CR0_PE) || is_v86 (ctx)) {
            x86_exception (ctx, 6, 0u, FALSE);
            return SCPE_OK;
        }
        modrm = fetch_u8 (ctx);
        uint16 sel = rd_rm16 (ctx, modrm, NULL);
        uint32 lo = 0, hi = 0;
        t_bool ok = FALSE;
        if (desc_read (ctx, sel, &lo, &hi)) {
            uint8 acc = (uint8)((hi >> 8) & 0xFFu);
            uint8 dpl = (uint8)((acc >> 5) & 3u);
            uint8 rpl = (uint8)(sel & 3u);
            uint8 cpl = x86_cpl (ctx);
            t_bool conforming = (acc & 0x1Cu) == 0x1Cu;
            if (conforming || (dpl >= cpl && dpl >= rpl)) {
                ok = TRUE;
                uint32 ar = hi & 0x00F0FF00u;
                if (ctx->op32) ctx->er[(modrm >> 3) & 7] = ar;
                else set_r16 (ctx, (modrm >> 3) & 7, (uint16)ar);
            }
        }
        if (ok) ctx->eflags |= FL_ZF; else ctx->eflags &= ~FL_ZF;
        return SCPE_OK;
    }

    case 0x03: { /* LSL r16/32, r/m16 */
        if (!(ctx->cr0 & CR0_PE) || is_v86 (ctx)) {
            x86_exception (ctx, 6, 0u, FALSE);
            return SCPE_OK;
        }
        modrm = fetch_u8 (ctx);
        uint16 sel = rd_rm16 (ctx, modrm, NULL);
        uint32 lo = 0, hi = 0;
        t_bool ok = FALSE;
        if (desc_read (ctx, sel, &lo, &hi)) {
            uint8 acc = (uint8)((hi >> 8) & 0xFFu);
            uint8 dpl = (uint8)((acc >> 5) & 3u);
            uint8 rpl = (uint8)(sel & 3u);
            uint8 cpl = x86_cpl (ctx);
            t_bool conforming = (acc & 0x1Cu) == 0x1Cu;
            if (conforming || (dpl >= cpl && dpl >= rpl)) {
                X86_SEG_CACHE c;
                desc_parse (ctx, lo, hi, &c);
                if (ctx->op32) ctx->er[(modrm >> 3) & 7] = c.limit;
                else set_r16 (ctx, (modrm >> 3) & 7, (uint16)c.limit);
                ok = TRUE;
            }
        }
        if (ok) ctx->eflags |= FL_ZF; else ctx->eflags &= ~FL_ZF;
        return SCPE_OK;
    }

    case 0x06: /* CLTS */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) {
            x86_exception (ctx, 13, 0u, TRUE);
            return SCPE_OK;
        }
        ctx->cr0 &= ~CR0_TS;
        return SCPE_OK;

    case 0x08: /* INVD */
    case 0x09: /* WBINVD */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) {
            x86_exception (ctx, 13, 0u, TRUE);
            return SCPE_OK;
        }
        return SCPE_OK;

    case 0x0B: /* UD2 - architectural #UD (vector 6) */
    case 0xFF: /* UD0 (0F FF) - architectural #UD (vector 6), used by Win95 KRNL386/DOSX */
        x86_exception (ctx, 6, 0u, FALSE);
        return SCPE_OK;

    case 0x0D: /* PREFETCH / PREFETCHW (NOP on PPro) */
    case 0x18: /* Hint NOP / prefetch group (0F 18 /r) */
    case 0x1F: /* Multi-byte NOP (0F 1F /r) [INTEL-SDM] Vol. 2B */
        (void)ea_calc (ctx, fetch_u8 (ctx), NULL, NULL);
        return SCPE_OK;

    case 0x20: { /* MOV r32, CRn */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 (ctx);
        int reg = modrm & 7;
        int cr  = (modrm >> 3) & 7;
        switch (cr) {
        case 0: ctx->er[reg] = ctx->cr0; break;
        case 2: ctx->er[reg] = ctx->cr2; break;
        case 3: ctx->er[reg] = ctx->cr3; break;
        case 4: ctx->er[reg] = ctx->cr4; break;
        default: ctx->er[reg] = 0u; break;
        }
        return SCPE_OK;
    }
    case 0x21: { /* MOV r32, DRn */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 (ctx);
        int reg = modrm & 7;
        int dr  = (modrm >> 3) & 7;
        ctx->er[reg] = ctx->dr[dr];
        return SCPE_OK;
    }
    case 0x22: { /* MOV CRn, r32 */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 (ctx);
        int reg = modrm & 7;
        int cr  = (modrm >> 3) & 7;
        switch (cr) {
        case 0:
            ctx->cr0 = ctx->er[reg];
            if (x86_sys.machine == X86_MACH_K8)
                x86_lm_update_lma (ctx);
            x86_tlb_flush_all (ctx);
            break;
        case 2: ctx->cr2 = ctx->er[reg]; ctx->cr2_64 = ctx->er[reg]; break;
        case 3:
            ctx->cr3 = ctx->er[reg];
            ctx->cr3_64 = (t_uint64)ctx->er[reg];
            if (ctx->cr4 & CR4_PGE)
                x86_tlb_flush_nonglobal (ctx);
            else
                x86_tlb_flush_all (ctx);
            break;
        case 4:
            ctx->cr4 = ctx->er[reg];
            if (x86_sys.machine == X86_MACH_K8)
                x86_lm_update_lma (ctx);
            x86_tlb_flush_all (ctx);
            break;
        default: break;
        }
        return SCPE_OK;
    }
    case 0x23: { /* MOV DRn, r32 */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 (ctx);
        int reg = modrm & 7;
        int dr  = (modrm >> 3) & 7;
        ctx->dr[dr] = ctx->er[reg];
        return SCPE_OK;
    }
    case 0x24: { /* MOV r32, TRn (legacy 386/486 probe -> 0) */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 (ctx);
        ctx->er[modrm & 7] = 0u;
        return SCPE_OK;
    }
    case 0x26: { /* MOV TRn, r32 (legacy 386/486 probe -> no-op) */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        (void)fetch_u8 (ctx);
        return SCPE_OK;
    }

    case 0x30: { /* WRMSR */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        uint32 msr = ctx->er[REG_CX];
        t_uint64 val = ((t_uint64)ctx->er[REG_DX] << 32) | ctx->er[REG_AX];
        switch (msr) {
        case MSR_IA32_TSC:       ctx->tsc = val - (x86_monotonic_ns () / 5ull); break;
        case MSR_IA32_APIC_BASE: ctx->msr_apic_base = val; break;
        case MSR_IA32_MTRR_DEF:  ctx->msr_mtrr_def = val; break;
        case MSR_IA32_PAT:       if (x86_sys.machine == X86_MACH_K8) ctx->msr_pat = val; break;
        case MSR_IA32_EFER:
            if (x86_sys.machine == X86_MACH_K8) {
                ctx->efer = (ctx->efer & EFER_LMA) | (val & (EFER_SCE | EFER_LME | EFER_NXE));
                x86_lm_update_lma (ctx);
            }
            break;
        case MSR_IA32_STAR:      if (x86_sys.machine == X86_MACH_K8) ctx->msr_star = val; break;
        case MSR_IA32_LSTAR:     if (x86_sys.machine == X86_MACH_K8) ctx->msr_lstar = val; break;
        case MSR_IA32_CSTAR:     if (x86_sys.machine == X86_MACH_K8) ctx->msr_cstar = val; break;
        case MSR_IA32_SFMASK:    if (x86_sys.machine == X86_MACH_K8) ctx->msr_sfmask = val; break;
        case MSR_IA32_FS_BASE:   if (x86_sys.machine == X86_MACH_K8) ctx->msr_fs_base = val; break;
        case MSR_IA32_GS_BASE:   if (x86_sys.machine == X86_MACH_K8) ctx->msr_gs_base = val; break;
        case MSR_IA32_KGS_BASE:  if (x86_sys.machine == X86_MACH_K8) ctx->msr_kgs_base = val; break;
        default: break;
        }
        return SCPE_OK;
    }
    case 0x31: { /* RDTSC: 200 MHz monotonic Pentium Pro TSC (5 ns/tick) */
        t_uint64 tsc_now = (x86_monotonic_ns () / 5ull) + ctx->tsc;
        ctx->er[REG_AX] = (uint32)(tsc_now & 0xFFFFFFFFu);
        ctx->er[REG_DX] = (uint32)(tsc_now >> 32);
        return SCPE_OK;
    }
    case 0x32: { /* RDMSR */
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) { x86_exception (ctx, 13, 0u, TRUE); return SCPE_OK; }
        uint32 msr = ctx->er[REG_CX];
        t_uint64 val = 0;
        switch (msr) {
        case MSR_IA32_TSC:       val = (x86_monotonic_ns () / 5ull) + ctx->tsc; break;
        case MSR_IA32_APIC_BASE: val = ctx->msr_apic_base; break;
        case MSR_IA32_MTRRCAP:   val = 0x00000508u; break; /* 8 var MTRRs + fixed + WC */
        case MSR_IA32_MTRR_DEF:  val = ctx->msr_mtrr_def; break;
        case MSR_IA32_PAT:       val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_pat : 0ULL; break;
        case MSR_IA32_EFER:      val = (x86_sys.machine == X86_MACH_K8) ? ctx->efer : 0ULL; break;
        case MSR_IA32_STAR:      val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_star : 0ULL; break;
        case MSR_IA32_LSTAR:     val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_lstar : 0ULL; break;
        case MSR_IA32_CSTAR:     val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_cstar : 0ULL; break;
        case MSR_IA32_SFMASK:    val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_sfmask : 0ULL; break;
        case MSR_IA32_FS_BASE:   val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_fs_base : 0ULL; break;
        case MSR_IA32_GS_BASE:   val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_gs_base : 0ULL; break;
        case MSR_IA32_KGS_BASE:  val = (x86_sys.machine == X86_MACH_K8) ? ctx->msr_kgs_base : 0ULL; break;
        default: val = 0; break;
        }
        ctx->er[REG_AX] = (uint32)(val & 0xFFFFFFFFu);
        ctx->er[REG_DX] = (uint32)(val >> 32);
        return SCPE_OK;
    }

    case 0x77: /* EMMS (MMX not supported on Pentium Pro) -> architectural #UD [INTEL-SDM Vol. 2A] */
        x86_exception (ctx, 6, 0u, FALSE);
        return SCPE_OK;

    case 0xAF: { /* IMUL r16/32, r/m16/32 */
        modrm = fetch_u8 (ctx);
        int reg = (modrm >> 3) & 7;
        if (ctx->op32) {
            t_int64 p = (t_int64)(int32)ctx->er[reg] * (t_int64)(int32)rd_rm32 (ctx, modrm, NULL);
            ctx->er[reg] = (uint32)(t_uint64)p;
            if ((t_int64)(int32)ctx->er[reg] != p) ctx->eflags |= (FL_CF | FL_OF);
            else ctx->eflags &= ~(FL_CF | FL_OF);
        } else {
            int32 p = (int32)(int16)get_r16 (ctx, reg) * (int32)(int16)rd_rm16 (ctx, modrm, NULL);
            set_r16 (ctx, reg, (uint16)(uint32)p);
            if ((int32)(int16)(p & 0xFFFF) != p) ctx->eflags |= (FL_CF | FL_OF);
            else ctx->eflags &= ~(FL_CF | FL_OF);
        }
        return SCPE_OK;
    }

    case 0xA0: /* PUSH FS */
        if (ctx->op32) push32 (ctx, (uint32)ctx->seg[SEG_FS]);
        else          push16 (ctx, ctx->seg[SEG_FS]);
        return SCPE_OK;
    case 0xA1: /* POP FS */
        seg_load (ctx, SEG_FS, (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx)));
        return SCPE_OK;
    case 0xA8: /* PUSH GS */
        if (ctx->op32) push32 (ctx, (uint32)ctx->seg[SEG_GS]);
        else          push16 (ctx, ctx->seg[SEG_GS]);
        return SCPE_OK;
    case 0xA9: /* POP GS */
        seg_load (ctx, SEG_GS, (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx)));
        return SCPE_OK;

    case 0xB0: { /* CMPXCHG r/m8, r8 */
        modrm = fetch_u8 (ctx);
        uint32 ea = 0;
        uint8 src = get_r8 (ctx, (modrm >> 3) & 7);
        uint8 al  = get_r8 (ctx, REG_AX);
        uint8 dst = (ctx->lock_pfx && (modrm >> 6) != 3)
            ? x86_atomic_rmw8 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_CMPXCHG, src)
            : rd_rm8 (ctx, modrm, &ea);
        (void)alu8 (ctx, 7, al, dst);
        if (ctx->lock_pfx && (modrm >> 6) != 3) {
            if (al != dst) set_r8 (ctx, REG_AX, dst);
        } else {
            if (al == dst) wr_rm8 (ctx, modrm, src, ea, TRUE);
            else           set_r8 (ctx, REG_AX, dst);
        }
        return SCPE_OK;
    }
    case 0xB1: { /* CMPXCHG r/m16/32, r16/32 */
        modrm = fetch_u8 (ctx);
        uint32 ea = 0;
        if (ctx->op32) {
            uint32 src = ctx->er[(modrm >> 3) & 7];
            uint32 ax  = ctx->er[REG_AX];
            uint32 dst = (ctx->lock_pfx && (modrm >> 6) != 3)
                ? x86_atomic_rmw32 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_CMPXCHG, src)
                : rd_rm32 (ctx, modrm, &ea);
            (void)alu32 (ctx, 7, ax, dst);
            if (ctx->lock_pfx && (modrm >> 6) != 3) {
                if (ax != dst) ctx->er[REG_AX] = dst;
            } else {
                if (ax == dst) wr_rm32 (ctx, modrm, src, ea, TRUE);
                else           ctx->er[REG_AX] = dst;
            }
        } else {
            uint16 src = get_r16 (ctx, (modrm >> 3) & 7);
            uint16 ax  = get_r16 (ctx, REG_AX);
            uint16 dst = (ctx->lock_pfx && (modrm >> 6) != 3)
                ? x86_atomic_rmw16 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_CMPXCHG, src)
                : rd_rm16 (ctx, modrm, &ea);
            (void)alu16 (ctx, 7, ax, dst);
            if (ctx->lock_pfx && (modrm >> 6) != 3) {
                if (ax != dst) set_r16 (ctx, REG_AX, dst);
            } else {
                if (ax == dst) wr_rm16 (ctx, modrm, src, ea, TRUE);
                else           set_r16 (ctx, REG_AX, dst);
            }
        }
        return SCPE_OK;
    }
    case 0xC0: { /* XADD r/m8, r8 */
        modrm = fetch_u8 (ctx);
        uint32 ea = 0;
        int reg = (modrm >> 3) & 7;
        uint8 src = get_r8 (ctx, reg);
        if (ctx->lock_pfx && (modrm >> 6) != 3) {
            uint8 dst = x86_atomic_rmw8 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_XADD, src);
            (void)alu8 (ctx, 0, dst, src);
            set_r8 (ctx, reg, dst);
        } else {
            uint8 dst = rd_rm8 (ctx, modrm, &ea);
            uint8 sum = alu8 (ctx, 0, dst, src);
            set_r8 (ctx, reg, dst);
            wr_rm8 (ctx, modrm, sum, ea, TRUE);
        }
        return SCPE_OK;
    }
    case 0xC1: { /* XADD r/m16/32, r16/32 */
        modrm = fetch_u8 (ctx);
        uint32 ea = 0;
        int reg = (modrm >> 3) & 7;
        if (ctx->op32) {
            uint32 src = ctx->er[reg];
            if (ctx->lock_pfx && (modrm >> 6) != 3) {
                uint32 dst = x86_atomic_rmw32 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_XADD, src);
                (void)alu32 (ctx, 0, dst, src);
                ctx->er[reg] = dst;
            } else {
                uint32 dst = rd_rm32 (ctx, modrm, &ea);
                uint32 sum = alu32 (ctx, 0, dst, src);
                ctx->er[reg] = dst;
                wr_rm32 (ctx, modrm, sum, ea, TRUE);
            }
        } else {
            uint16 src = get_r16 (ctx, reg);
            if (ctx->lock_pfx && (modrm >> 6) != 3) {
                uint16 dst = x86_atomic_rmw16 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_XADD, src);
                (void)alu16 (ctx, 0, dst, src);
                set_r16 (ctx, reg, dst);
            } else {
                uint16 dst = rd_rm16 (ctx, modrm, &ea);
                uint16 sum = alu16 (ctx, 0, dst, src);
                set_r16 (ctx, reg, dst);
                wr_rm16 (ctx, modrm, sum, ea, TRUE);
            }
        }
        return SCPE_OK;
    }
    case 0xC7: { /* CMPXCHG8B m64 (/1) [INTEL-SDM] Vol. 2A */
        modrm = fetch_u8 (ctx);
        if (((modrm >> 3) & 7) != 1) {
            x86_exception (ctx, 6, 0u, FALSE);
            return SCPE_OK;
        }
        uint32 ea = ea_calc (ctx, modrm, NULL, NULL);
        t_uint64 exp = (t_uint64)ctx->er[REG_AX] | ((t_uint64)ctx->er[REG_DX] << 32);
        t_uint64 des = (t_uint64)ctx->er[REG_BX] | ((t_uint64)ctx->er[REG_CX] << 32);
        uint32 pa = ea;
        if ((ea & 7u) == 0u && lin_to_phys (ctx, ea, TRUE, &pa)) {
            pa &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
            if ((pa & 7u) == 0u && tlb_is_direct_ram_page (pa & 0xFFFFF000u)) {
                /* Atomic 64-bit CAS so Windows 2000/NT4 SMP SLIST lookaside and pool
                 * operations (ExInterlockedPop/PushEntrySList) cannot tear or race. */
                t_uint64 *ptr = (t_uint64 *)(void *)(x86_sys.mem + pa);
                t_bool ok = __atomic_compare_exchange_n (ptr, &exp, des, 0,
                                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                if (ok) {
                    ctx->eflags |= FL_ZF;
                    x86_jit_invalidate_phys_range (pa, 8u);
                } else {
                    ctx->eflags &= ~FL_ZF;
                    ctx->er[REG_AX] = (uint32)(exp & 0xFFFFFFFFu);
                    ctx->er[REG_DX] = (uint32)(exp >> 32);
                }
                return SCPE_OK;
            }
        }
        pthread_mutex_lock (&x86_atomic_fallback_lock);
        uint32 mlo = x86_lin_rd32 (ctx, ea);
        uint32 mhi = x86_lin_rd32 (ctx, ea + 4u);
        if (mlo == ctx->er[REG_AX] && mhi == ctx->er[REG_DX]) {
            ctx->eflags |= FL_ZF;
            x86_lin_wr32 (ctx, ea, ctx->er[REG_BX]);
            x86_lin_wr32 (ctx, ea + 4u, ctx->er[REG_CX]);
        } else {
            ctx->eflags &= ~FL_ZF;
            ctx->er[REG_AX] = mlo;
            ctx->er[REG_DX] = mhi;
        }
        pthread_mutex_unlock (&x86_atomic_fallback_lock);
        return SCPE_OK;
    }

    case 0xA2: /* CPUID */
        exec_cpuid (ctx);
        return SCPE_OK;

    case 0xA3: /* BT r/m, r */
    case 0xAB: /* BTS r/m, r */
    case 0xB3: /* BTR r/m, r */
    case 0xBB: { /* BTC r/m, r */
        modrm = fetch_u8 (ctx);
        int b_op = (op2 == 0xA3) ? 4 : (op2 == 0xAB) ? 5 : (op2 == 0xB3) ? 6 : 7;
        t_bool is_mem = ((modrm >> 6) != 3);
        if (ctx->op32) {
            int32 bidx = (int32)ctx->er[(modrm >> 3) & 7];
            uint32 bit = (uint32)(bidx & 31);
            if (!is_mem) {
                uint32 v = ctx->er[modrm & 7];
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                if (b_op == 5) ctx->er[modrm & 7] = v | (1u << bit);
                else if (b_op == 6) ctx->er[modrm & 7] = v & ~(1u << bit);
                else if (b_op == 7) ctx->er[modrm & 7] = v ^ (1u << bit);
            } else {
                /* Intel SDM Vol. 2A: memory-operand BT/BTS/BTR/BTC with a register
                 * bit offset indexes across memory at EA + floor(bidx/32)*4.
                 * Required by Windows 95 Setup's FAT cluster crosslink bitmap. */
                uint32 ea = ea_calc (ctx, modrm, NULL, NULL);
                int32 dwords = (bidx - (int32)bit) / 32;
                ea += (uint32)(dwords * 4);
                uint32 v;
                if (ctx->lock_pfx && b_op != 4) {
                    uint32 lop = (b_op == 5) ? X86_LOCK_BTS : (b_op == 6) ? X86_LOCK_BTR : X86_LOCK_BTC;
                    v = x86_atomic_rmw32 (ctx, ea, lop, bit);
                } else {
                    v = x86_lin_rd32 (ctx, ea);
                    if (b_op == 5) x86_lin_wr32 (ctx, ea, v | (1u << bit));
                    else if (b_op == 6) x86_lin_wr32 (ctx, ea, v & ~(1u << bit));
                    else if (b_op == 7) x86_lin_wr32 (ctx, ea, v ^ (1u << bit));
                }
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
            }
        } else {
            int32 bidx = (int32)(int16)get_r16 (ctx, (modrm >> 3) & 7);
            uint32 bit = (uint32)(bidx & 15);
            if (!is_mem) {
                uint16 v = get_r16 (ctx, modrm & 7);
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                if (b_op == 5) set_r16 (ctx, modrm & 7, (uint16)(v | (1u << bit)));
                else if (b_op == 6) set_r16 (ctx, modrm & 7, (uint16)(v & ~(1u << bit)));
                else if (b_op == 7) set_r16 (ctx, modrm & 7, (uint16)(v ^ (1u << bit)));
            } else {
                uint32 ea = ea_calc (ctx, modrm, NULL, NULL);
                int32 words = (bidx - (int32)bit) / 16;
                ea += (uint32)(words * 2);
                uint16 v;
                if (ctx->lock_pfx && b_op != 4) {
                    uint32 lop = (b_op == 5) ? X86_LOCK_BTS : (b_op == 6) ? X86_LOCK_BTR : X86_LOCK_BTC;
                    v = x86_atomic_rmw16 (ctx, ea, lop, (uint16)bit);
                } else {
                    v = x86_lin_rd16 (ctx, ea);
                    if (b_op == 5) x86_lin_wr16 (ctx, ea, (uint16)(v | (1u << bit)));
                    else if (b_op == 6) x86_lin_wr16 (ctx, ea, (uint16)(v & ~(1u << bit)));
                    else if (b_op == 7) x86_lin_wr16 (ctx, ea, (uint16)(v ^ (1u << bit)));
                }
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
            }
        }
        return SCPE_OK;
    }

    case 0xBA: { /* Group 8: BT/BTS/BTR/BTC r/m, imm8 */
        modrm = fetch_u8 (ctx);
        int b_op = (modrm >> 3) & 7;
        uint32 ea = 0;
        if (ctx->op32) {
            if (ctx->lock_pfx && (modrm >> 6) != 3 && b_op >= 5) {
                uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
                uint32 bit = fetch_u8 (ctx) & 31u;
                uint32 lop = (b_op == 5) ? X86_LOCK_BTS : (b_op == 6) ? X86_LOCK_BTR : X86_LOCK_BTC;
                uint32 v = x86_atomic_rmw32 (ctx, addr, lop, bit);
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
            } else {
                uint32 v = rd_rm32 (ctx, modrm, &ea);
                uint32 bit = fetch_u8 (ctx) & 31u;
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                if (b_op == 5) wr_rm32 (ctx, modrm, v | (1u << bit), ea, TRUE);
                else if (b_op == 6) wr_rm32 (ctx, modrm, v & ~(1u << bit), ea, TRUE);
                else if (b_op == 7) wr_rm32 (ctx, modrm, v ^ (1u << bit), ea, TRUE);
            }
        } else {
            if (ctx->lock_pfx && (modrm >> 6) != 3 && b_op >= 5) {
                uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
                uint16 bit = fetch_u8 (ctx) & 15u;
                uint32 lop = (b_op == 5) ? X86_LOCK_BTS : (b_op == 6) ? X86_LOCK_BTR : X86_LOCK_BTC;
                uint16 v = x86_atomic_rmw16 (ctx, addr, lop, bit);
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
            } else {
                uint16 v = rd_rm16 (ctx, modrm, &ea);
                uint16 bit = fetch_u8 (ctx) & 15u;
                if ((v >> bit) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                if (b_op == 5) wr_rm16 (ctx, modrm, (uint16)(v | (1u << bit)), ea, TRUE);
                else if (b_op == 6) wr_rm16 (ctx, modrm, (uint16)(v & ~(1u << bit)), ea, TRUE);
                else if (b_op == 7) wr_rm16 (ctx, modrm, (uint16)(v ^ (1u << bit)), ea, TRUE);
            }
        }
        return SCPE_OK;
    }

    case 0xA4: case 0xA5: { /* SHLD r/m, r, imm8/CL */
        modrm = fetch_u8 (ctx);
        uint32 ea = 0;
        if (ctx->op32) {
            uint32 dst = rd_rm32 (ctx, modrm, &ea);
            uint32 src = ctx->er[(modrm >> 3) & 7];
            uint8 cnt = (op2 == 0xA4) ? fetch_u8 (ctx) : get_r8 (ctx, REG_CX);
            cnt &= 31u;
            if (cnt) {
                uint32 res = (dst << cnt) | (src >> (32u - cnt));
                if ((dst >> (32u - cnt)) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                set_szp32 (ctx, res);
                wr_rm32 (ctx, modrm, res, ea, TRUE);
            }
        } else {
            uint16 dst = rd_rm16 (ctx, modrm, &ea);
            uint16 src = get_r16 (ctx, (modrm >> 3) & 7);
            uint8 cnt = (op2 == 0xA4) ? fetch_u8 (ctx) : get_r8 (ctx, REG_CX);
            cnt &= 31u;
            if (cnt && cnt < 16u) {
                uint16 res = (uint16)((dst << cnt) | (src >> (16u - cnt)));
                if ((dst >> (16u - cnt)) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                set_szp16 (ctx, res);
                wr_rm16 (ctx, modrm, res, ea, TRUE);
            }
        }
        return SCPE_OK;
    }
    case 0xAC: case 0xAD: { /* SHRD r/m, r, imm8/CL */
        modrm = fetch_u8 (ctx);
        uint32 ea = 0;
        if (ctx->op32) {
            uint32 dst = rd_rm32 (ctx, modrm, &ea);
            uint32 src = ctx->er[(modrm >> 3) & 7];
            uint8 cnt = (op2 == 0xAC) ? fetch_u8 (ctx) : get_r8 (ctx, REG_CX);
            cnt &= 31u;
            if (cnt) {
                uint32 res = (dst >> cnt) | (src << (32u - cnt));
                if ((dst >> (cnt - 1u)) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                set_szp32 (ctx, res);
                wr_rm32 (ctx, modrm, res, ea, TRUE);
            }
        } else {
            uint16 dst = rd_rm16 (ctx, modrm, &ea);
            uint16 src = get_r16 (ctx, (modrm >> 3) & 7);
            uint8 cnt = (op2 == 0xAC) ? fetch_u8 (ctx) : get_r8 (ctx, REG_CX);
            cnt &= 31u;
            if (cnt && cnt < 16u) {
                uint16 res = (uint16)((dst >> cnt) | (src << (16u - cnt)));
                if ((dst >> (cnt - 1u)) & 1u) ctx->eflags |= FL_CF; else ctx->eflags &= ~FL_CF;
                set_szp16 (ctx, res);
                wr_rm16 (ctx, modrm, res, ea, TRUE);
            }
        }
        return SCPE_OK;
    }

    case 0xB2: /* LSS */
    case 0xB4: /* LFS */
    case 0xB5: { /* LGS */
        modrm = fetch_u8 (ctx);
        /* [INTEL-SDM] Vol. 2: LSS/LFS/LGS require a memory operand; mod==3 raises #UD. */
        if ((modrm & 0xC0u) == 0xC0u) {
            x86_exception (ctx, 6, 0u, FALSE);
            return SCPE_OK;
        }
        int sidx = (op2 == 0xB2) ? SEG_SS : (op2 == 0xB4) ? SEG_FS : SEG_GS;
        uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
        if (ctx->op32) {
            uint32 off = x86_lin_rd32 (ctx, addr);
            uint16 sel = x86_lin_rd16 (ctx, addr + 4u);
            if (seg_load (ctx, sidx, sel))
                ctx->er[(modrm >> 3) & 7] = off;
        } else {
            uint16 off = x86_lin_rd16 (ctx, addr);
            uint16 sel = x86_lin_rd16 (ctx, addr + 2u);
            if (seg_load (ctx, sidx, sel))
                set_r16 (ctx, (modrm >> 3) & 7, off);
        }
        return SCPE_OK;
    }

    case 0xB6: { /* MOVZX r16/32, r/m8 */
        modrm = fetch_u8 (ctx);
        uint8 s = rd_rm8 (ctx, modrm, NULL);
        if (ctx->op32) ctx->er[(modrm >> 3) & 7] = s;
        else set_r16 (ctx, (modrm >> 3) & 7, s);
        return SCPE_OK;
    }
    case 0xB7: { /* MOVZX r16/32, r/m16 */
        modrm = fetch_u8 (ctx);
        uint16 s = rd_rm16 (ctx, modrm, NULL);
        if (ctx->op32) ctx->er[(modrm >> 3) & 7] = s;
        else set_r16 (ctx, (modrm >> 3) & 7, s);
        return SCPE_OK;
    }
    case 0xBC: { /* BSF r, r/m */
        modrm = fetch_u8 (ctx);
        int reg = (modrm >> 3) & 7;
        if (ctx->op32) {
            uint32 s = rd_rm32 (ctx, modrm, NULL);
            if (s == 0) { ctx->eflags |= FL_ZF; }
            else {
                ctx->eflags &= ~FL_ZF;
                uint32 idx = 0;
                while (!(s & (1u << idx))) idx++;
                ctx->er[reg] = idx;
            }
        } else {
            uint16 s = rd_rm16 (ctx, modrm, NULL);
            if (s == 0) { ctx->eflags |= FL_ZF; }
            else {
                ctx->eflags &= ~FL_ZF;
                uint16 idx = 0;
                while (!(s & (1u << idx))) idx++;
                set_r16 (ctx, reg, idx);
            }
        }
        return SCPE_OK;
    }
    case 0xBD: { /* BSR r, r/m */
        modrm = fetch_u8 (ctx);
        int reg = (modrm >> 3) & 7;
        if (ctx->op32) {
            uint32 s = rd_rm32 (ctx, modrm, NULL);
            if (s == 0) { ctx->eflags |= FL_ZF; }
            else {
                ctx->eflags &= ~FL_ZF;
                uint32 idx = 31;
                while (!(s & (1u << idx))) idx--;
                ctx->er[reg] = idx;
            }
        } else {
            uint16 s = rd_rm16 (ctx, modrm, NULL);
            if (s == 0) { ctx->eflags |= FL_ZF; }
            else {
                ctx->eflags &= ~FL_ZF;
                uint16 idx = 15;
                while (!(s & (1u << idx))) idx--;
                set_r16 (ctx, reg, idx);
            }
        }
        return SCPE_OK;
    }
    case 0xBE: { /* MOVSX r16/32, r/m8 */
        modrm = fetch_u8 (ctx);
        int8 s = (int8)rd_rm8 (ctx, modrm, NULL);
        if (ctx->op32) ctx->er[(modrm >> 3) & 7] = (uint32)(int32)s;
        else set_r16 (ctx, (modrm >> 3) & 7, (uint16)(int16)s);
        return SCPE_OK;
    }
    case 0xBF: { /* MOVSX r16/32, r/m16 */
        modrm = fetch_u8 (ctx);
        int16 s = (int16)rd_rm16 (ctx, modrm, NULL);
        if (ctx->op32) ctx->er[(modrm >> 3) & 7] = (uint32)(int32)s;
        else set_r16 (ctx, (modrm >> 3) & 7, (uint16)s);
        return SCPE_OK;
    }

    default:
        x86_exception (ctx, 6, 0u, FALSE);
        return SCPE_OK;
    }
}

static t_stat x86_step (X86_CPU_CTX *ctx)
{
    ctx->step_eip = ctx->eip;
    ctx->step_esp = ctx->er[REG_SP];
    ctx->step_eflags = ctx->eflags;
    ctx->step_eflags_valid = TRUE;
    ctx->seg_ovr = -1;
    ctx->rep = 0;
    ctx->op32 = ctx->segc[SEG_CS].db32;
    ctx->addr32 = ctx->segc[SEG_CS].db32;
    ctx->lock_pfx = FALSE;

    uint8 op;
    for (;;) {
        op = fetch_u8 (ctx);
        if (op == 0x26) { ctx->seg_ovr = SEG_ES; continue; }
        if (op == 0x2E) { ctx->seg_ovr = SEG_CS; continue; }
        if (op == 0x36) { ctx->seg_ovr = SEG_SS; continue; }
        if (op == 0x3E) { ctx->seg_ovr = SEG_DS; continue; }
        if (op == 0x64) { ctx->seg_ovr = SEG_FS; continue; }
        if (op == 0x65) { ctx->seg_ovr = SEG_GS; continue; }
        /* Intel SDM Vol. 2A §2.1.1: repeated 0x66 / 0x67 prefixes are idempotent
         * (override default CS.D once rather than toggling). Windows 95 VGA.DRV
         * emits double 0x67 prefixes (67 67 2E FF ...) in its jump tables; toggling
         * caused a misdecoded 16-bit indirect jump and #GP in WINSETUP. */
        if (op == 0x66) { ctx->op32 = !ctx->segc[SEG_CS].db32; continue; }
        if (op == 0x67) { ctx->addr32 = !ctx->segc[SEG_CS].db32; continue; }
        if (op == 0xF0) { ctx->lock_pfx = TRUE; continue; } /* LOCK */
        if (op == 0xF2) { ctx->rep = 2; continue; }
        if (op == 0xF3) { ctx->rep = 1; continue; }
        break;
    }

    if (op == 0x0F)
        return x86_exec_0f (ctx);

    uint32 ea = 0;
    uint8 modrm;

    /* ALU r/m, r and r, r/m and AL/AX, imm (0x00..0x3F) */
    if ((op & 0xC0u) == 0 && (op & 0x07u) < 6) {
        int aop = (op >> 3) & 7;
        int mode = op & 7;
        if (mode == 0) {
            modrm = fetch_u8 (ctx);
            uint8 s = get_r8 (ctx, (modrm >> 3) & 7);
            if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
                uint8 d = x86_atomic_rmw8 (ctx, ea_calc (ctx, modrm, NULL, NULL), (uint32)aop, s);
                (void)alu8 (ctx, aop, d, s);
            } else {
                uint8 d = rd_rm8 (ctx, modrm, &ea);
                uint8 r = alu8 (ctx, aop, d, s);
                if (aop != 7) wr_rm8 (ctx, modrm, r, ea, TRUE);
            }
        } else if (mode == 1) {
            modrm = fetch_u8 (ctx);
            if (ctx->op32) {
                uint32 s = ctx->er[(modrm >> 3) & 7];
                if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
                    uint32 d = x86_atomic_rmw32 (ctx, ea_calc (ctx, modrm, NULL, NULL), (uint32)aop, s);
                    (void)alu32 (ctx, aop, d, s);
                } else {
                    uint32 d = rd_rm32 (ctx, modrm, &ea);
                    uint32 r = alu32 (ctx, aop, d, s);
                    if (aop != 7) wr_rm32 (ctx, modrm, r, ea, TRUE);
                }
            } else {
                uint16 s = get_r16 (ctx, (modrm >> 3) & 7);
                if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
                    uint16 d = x86_atomic_rmw16 (ctx, ea_calc (ctx, modrm, NULL, NULL), (uint32)aop, s);
                    (void)alu16 (ctx, aop, d, s);
                } else {
                    uint16 d = rd_rm16 (ctx, modrm, &ea);
                    uint16 r = alu16 (ctx, aop, d, s);
                    if (aop != 7) wr_rm16 (ctx, modrm, r, ea, TRUE);
                }
            }
        } else if (mode == 2) {
            modrm = fetch_u8 (ctx);
            int reg = (modrm >> 3) & 7;
            set_r8 (ctx, reg, alu8 (ctx, aop, get_r8 (ctx, reg), rd_rm8 (ctx, modrm, NULL)));
        } else if (mode == 3) {
            modrm = fetch_u8 (ctx);
            int reg = (modrm >> 3) & 7;
            if (ctx->op32)
                ctx->er[reg] = alu32 (ctx, aop, ctx->er[reg], rd_rm32 (ctx, modrm, NULL));
            else
                set_r16 (ctx, reg, alu16 (ctx, aop, get_r16 (ctx, reg), rd_rm16 (ctx, modrm, NULL)));
        } else if (mode == 4) {
            set_r8 (ctx, REG_AX, alu8 (ctx, aop, get_r8 (ctx, REG_AX), fetch_u8 (ctx)));
        } else {
            if (ctx->op32)
                ctx->er[REG_AX] = alu32 (ctx, aop, ctx->er[REG_AX], fetch_u32 (ctx));
            else
                set_r16 (ctx, REG_AX, alu16 (ctx, aop, get_r16 (ctx, REG_AX), fetch_u16 (ctx)));
        }
        return SCPE_OK;
    }

    switch (op) {
    /* Segment PUSH/POP */
    case 0x06: if (ctx->op32) push32 (ctx, (uint32)ctx->seg[SEG_ES]); else push16 (ctx, ctx->seg[SEG_ES]); break;
    case 0x07: seg_load (ctx, SEG_ES, (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx))); break;
    case 0x0E: if (ctx->op32) push32 (ctx, (uint32)ctx->seg[SEG_CS]); else push16 (ctx, ctx->seg[SEG_CS]); break;
    case 0x16: if (ctx->op32) push32 (ctx, (uint32)ctx->seg[SEG_SS]); else push16 (ctx, ctx->seg[SEG_SS]); break;
    case 0x17:
        if (seg_load (ctx, SEG_SS, (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx))))
            ctx->irq_shadow = TRUE;
        break;
    case 0x1E: if (ctx->op32) push32 (ctx, (uint32)ctx->seg[SEG_DS]); else push16 (ctx, ctx->seg[SEG_DS]); break;
    case 0x1F: seg_load (ctx, SEG_DS, (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx))); break;

    /* INC/DEC r16/r32 */
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47: {
        uint32 cf = ctx->eflags & FL_CF;
        if (ctx->op32) ctx->er[op & 7] = alu32 (ctx, 0, ctx->er[op & 7], 1u);
        else set_r16 (ctx, op & 7, alu16 (ctx, 0, get_r16 (ctx, op & 7), 1u));
        ctx->eflags = (ctx->eflags & ~FL_CF) | cf;
        break;
    }
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
        uint32 cf = ctx->eflags & FL_CF;
        if (ctx->op32) ctx->er[op & 7] = alu32 (ctx, 5, ctx->er[op & 7], 1u);
        else set_r16 (ctx, op & 7, alu16 (ctx, 5, get_r16 (ctx, op & 7), 1u));
        ctx->eflags = (ctx->eflags & ~FL_CF) | cf;
        break;
    }

    /* PUSH/POP r16/r32 */
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57:
        if (ctx->op32) push32 (ctx, ctx->er[op & 7]);
        else push16 (ctx, get_r16 (ctx, op & 7));
        break;
    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        if (ctx->op32) ctx->er[op & 7] = pop32 (ctx);
        else set_r16 (ctx, op & 7, pop16 (ctx));
        break;
    case 0x8F: { /* POP r/m16/32 */
        modrm = fetch_u8 (ctx);
        if (ctx->op32) wr_rm32 (ctx, modrm, pop32 (ctx), 0, FALSE);
        else wr_rm16 (ctx, modrm, pop16 (ctx), 0, FALSE);
        break;
    }

    /* 80186+ PUSHA/PUSHAD / POPA/POPAD / PUSH imm */
    case 0x60: {
        if (ctx->op32) {
            uint32 esp = ctx->er[REG_SP];
            push32 (ctx, ctx->er[REG_AX]); push32 (ctx, ctx->er[REG_CX]);
            push32 (ctx, ctx->er[REG_DX]); push32 (ctx, ctx->er[REG_BX]);
            push32 (ctx, esp);                push32 (ctx, ctx->er[REG_BP]);
            push32 (ctx, ctx->er[REG_SI]); push32 (ctx, ctx->er[REG_DI]);
        } else {
            uint16 sp = get_r16 (ctx, REG_SP);
            push16 (ctx, get_r16 (ctx, REG_AX)); push16 (ctx, get_r16 (ctx, REG_CX));
            push16 (ctx, get_r16 (ctx, REG_DX)); push16 (ctx, get_r16 (ctx, REG_BX));
            push16 (ctx, sp);               push16 (ctx, get_r16 (ctx, REG_BP));
            push16 (ctx, get_r16 (ctx, REG_SI)); push16 (ctx, get_r16 (ctx, REG_DI));
        }
        break;
    }
    case 0x61:
        if (ctx->op32) {
            ctx->er[REG_DI] = pop32 (ctx); ctx->er[REG_SI] = pop32 (ctx);
            ctx->er[REG_BP] = pop32 (ctx); (void)pop32 (ctx);
            ctx->er[REG_BX] = pop32 (ctx); ctx->er[REG_DX] = pop32 (ctx);
            ctx->er[REG_CX] = pop32 (ctx); ctx->er[REG_AX] = pop32 (ctx);
        } else {
            set_r16 (ctx, REG_DI, pop16 (ctx)); set_r16 (ctx, REG_SI, pop16 (ctx));
            set_r16 (ctx, REG_BP, pop16 (ctx)); (void)pop16 (ctx);
            set_r16 (ctx, REG_BX, pop16 (ctx)); set_r16 (ctx, REG_DX, pop16 (ctx));
            set_r16 (ctx, REG_CX, pop16 (ctx)); set_r16 (ctx, REG_AX, pop16 (ctx));
        }
        break;
    case 0x62: { /* BOUND r16/32, m16&16/m32&32 */
        modrm = fetch_u8 (ctx);
        uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
        if (ctx->op32) {
            int32 v  = (int32)ctx->er[(modrm >> 3) & 7];
            int32 lo = (int32)x86_lin_rd32 (ctx, addr);
            int32 hi = (int32)x86_lin_rd32 (ctx, addr + 4u);
            if (v < lo || v > hi) x86_exception (ctx, 5, 0u, FALSE);
        } else {
            int16 v  = (int16)get_r16 (ctx, (modrm >> 3) & 7);
            int16 lo = (int16)x86_lin_rd16 (ctx, addr);
            int16 hi = (int16)x86_lin_rd16 (ctx, addr + 2u);
            if (v < lo || v > hi) x86_exception (ctx, 5, 0u, FALSE);
        }
        break;
    }
    case 0x63: { /* ARPL r/m16, r16 (#UD in Real Mode and V86 Mode; Win95 VMM32 V86 hook) */
        if (!(ctx->cr0 & CR0_PE) || is_v86 (ctx)) {
            x86_exception (ctx, 6, 0u, FALSE);
            break;
        }
        modrm = fetch_u8 (ctx);
        uint16 dst = rd_rm16 (ctx, modrm, &ea);
        uint16 src = get_r16 (ctx, (modrm >> 3) & 7);
        if ((dst & 3u) < (src & 3u)) {
            ctx->eflags |= FL_ZF;
            wr_rm16 (ctx, modrm, (uint16)((dst & ~3u) | (src & 3u)), ea, TRUE);
        } else {
            ctx->eflags &= ~FL_ZF;
        }
        break;
    }
    case 0x68:
        if (ctx->op32) push32 (ctx, fetch_u32 (ctx));
        else push16 (ctx, fetch_u16 (ctx));
        break;
    case 0x69: /* IMUL r16/32, r/m16/32, imm16/32 */
    case 0x6B: { /* IMUL r16/32, r/m16/32, imm8 */
        modrm = fetch_u8 (ctx);
        int reg = (modrm >> 3) & 7;
        if (ctx->op32) {
            int32 a = (int32)rd_rm32 (ctx, modrm, NULL);
            int32 b = (op == 0x6B) ? (int32)fetch_s8 (ctx) : fetch_s32 (ctx);
            t_int64 p = (t_int64)a * (t_int64)b;
            ctx->er[reg] = (uint32)(t_uint64)p;
            if ((t_int64)(int32)ctx->er[reg] != p) ctx->eflags |= (FL_CF | FL_OF);
            else ctx->eflags &= ~(FL_CF | FL_OF);
        } else {
            int16 a = (int16)rd_rm16 (ctx, modrm, NULL);
            int16 b = (op == 0x6B) ? (int16)fetch_s8 (ctx) : fetch_s16 (ctx);
            int32 p = (int32)a * (int32)b;
            set_r16 (ctx, reg, (uint16)(uint32)p);
            if ((int32)(int16)(p & 0xFFFF) != p) ctx->eflags |= (FL_CF | FL_OF);
            else ctx->eflags &= ~(FL_CF | FL_OF);
        }
        break;
    }
    case 0x6A:
        if (ctx->op32) push32 (ctx, (uint32)(int32)fetch_s8 (ctx));
        else push16 (ctx, (uint16)fetch_s8 (ctx));
        break;
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: { /* INSB/INSW/INSD/OUTSB/OUTSW/OUTSD */
        int delta = (ctx->eflags & FL_DF) ? -1 : 1;
        int src_si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        uint16 port = get_r16 (ctx, REG_DX);
        uint32 iosz = (op == 0x6C || op == 0x6E) ? 1u : (ctx->op32 ? 4u : 2u);
        if (!v86_check_io (ctx, port, iosz))
            break;
        /* [P8] Batched IDE PIO fast path for forward REP INSW/INSD & REP OUTSW/OUTSD */
        if (ctx->rep && delta > 0 && (op == 0x6Du || op == 0x6Fu) &&
            (port == 0x1F0u || port == 0x170u)) {
            int ide_ch_i = (port == 0x1F0u) ? 0 : 1;
            uint32 cnt = ctx->addr32 ? ctx->er[REG_CX] : get_r16 (ctx, REG_CX);
            while (cnt > 0u) {
                uint32 off_reg = (op == 0x6Du)
                    ? (ctx->addr32 ? ctx->er[REG_DI] : get_r16 (ctx, REG_DI))
                    : (ctx->addr32 ? ctx->er[REG_SI] : get_r16 (ctx, REG_SI));
                /* In 16-bit addressing, stay below 64 KB segment wrap */
                uint32 seg_rem = ctx->addr32 ? 0x1000u : (0x10000u - off_reg);
                uint32 lin = seg_addr (ctx, (op == 0x6Du) ? SEG_ES : src_si, off_reg);
                uint32 page_rem = 0x1000u - (lin & 0xFFFu);
                if (seg_rem < page_rem)
                    page_rem = seg_rem;
                uint32 max_words = page_rem / iosz;
                if (max_words == 0u)
                    break;
                if (max_words > cnt)
                    max_words = cnt;
                uint32 idx = (lin >> 12) & X86_TLB_MASK;
                X86_TLB_ENTRY *te = (op == 0x6Du) ? &ctx->tlb_wr[idx] : &ctx->tlb_rd[idx];
                uint8 *hp = (te->tag == tlb_make_tag (ctx, lin)) ? te->host_base : NULL;
                if (!hp) {
                    uint32 pa = 0;
                    t_bool ok = FALSE;
                    hp = x86_tlb_lookup_slow (ctx, lin, (op == 0x6Du), &pa, &ok);
                    if (!ok)
                        goto ins_outs_done;
                    if (!hp)
                        break;
                }
                uint32 bytes_done = (op == 0x6Du)
                    ? x86_ide_pio_rd_batch (ide_ch_i, hp + (lin & 0xFFFu), max_words * iosz, iosz)
                    : x86_ide_pio_wr_batch (ide_ch_i, hp + (lin & 0xFFFu), max_words * iosz, iosz);
                if (bytes_done == 0u)
                    break;
                if (op == 0x6Du)
                    x86_smp_tso_mb ();
                uint32 words_done = bytes_done / iosz;
                off_reg += bytes_done;
                cnt -= words_done;
                if (op == 0x6Du) {
                    if (ctx->addr32) ctx->er[REG_DI] = off_reg; else set_r16 (ctx, REG_DI, (uint16)off_reg);
                } else {
                    if (ctx->addr32) ctx->er[REG_SI] = off_reg; else set_r16 (ctx, REG_SI, (uint16)off_reg);
                }
                if (ctx->addr32) ctx->er[REG_CX] = cnt; else set_r16 (ctx, REG_CX, (uint16)cnt);
            }
            if (cnt == 0u)
                break;
        }
        do {
            uint32 cnt = ctx->addr32 ? ctx->er[REG_CX] : get_r16 (ctx, REG_CX);
            if (ctx->rep && cnt == 0)
                break;
            uint32 si = ctx->addr32 ? ctx->er[REG_SI] : get_r16 (ctx, REG_SI);
            uint32 di = ctx->addr32 ? ctx->er[REG_DI] : get_r16 (ctx, REG_DI);
            if (op == 0x6C) {
                x86_lin_wr8 (ctx, seg_addr (ctx, SEG_ES, di), x86_io_rd8 (port));
                di += (uint32)delta;
            } else if (op == 0x6D) {
                if (ctx->op32) { x86_lin_wr32 (ctx, seg_addr (ctx, SEG_ES, di), x86_io_rd32 (port)); di += (uint32)(delta * 4); }
                else          { x86_lin_wr16 (ctx, seg_addr (ctx, SEG_ES, di), x86_io_rd16 (port)); di += (uint32)(delta * 2); }
            } else if (op == 0x6E) {
                x86_io_wr8 (port, x86_lin_rd8 (ctx, seg_addr (ctx, src_si, si)));
                si += (uint32)delta;
            } else {
                if (ctx->op32) { x86_io_wr32 (port, x86_lin_rd32 (ctx, seg_addr (ctx, src_si, si))); si += (uint32)(delta * 4); }
                else          { x86_io_wr16 (port, x86_lin_rd16 (ctx, seg_addr (ctx, src_si, si))); si += (uint32)(delta * 2); }
            }
            if (op == 0x6C || op == 0x6D) {
                if (ctx->addr32) ctx->er[REG_DI] = di; else set_r16 (ctx, REG_DI, (uint16)di);
            } else {
                if (ctx->addr32) ctx->er[REG_SI] = si; else set_r16 (ctx, REG_SI, (uint16)si);
            }
            if (ctx->rep) {
                cnt -= 1u;
                if (ctx->addr32) ctx->er[REG_CX] = cnt; else set_r16 (ctx, REG_CX, (uint16)cnt);
                if (cnt == 0) break;
            }
        } while (ctx->rep);
    ins_outs_done:
        break;
    }
    case 0xD7: { /* XLATB */
        int si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        uint32 off = ctx->addr32 ? (ctx->er[REG_BX] + get_r8 (ctx, REG_AX))
                                : (uint32)(uint16)(get_r16 (ctx, REG_BX) + get_r8 (ctx, REG_AX));
        set_r8 (ctx, REG_AX, x86_lin_rd8 (ctx, seg_addr (ctx, si, off)));
        break;
    }
    case 0xD4: { /* AAM */
        uint8 base = fetch_u8 (ctx);
        if (base == 0) { x86_intr (ctx, 0); break; }
        uint8 al = get_r8 (ctx, REG_AX);
        set_r8 (ctx, 4, (uint8)(al / base));
        set_r8 (ctx, REG_AX, (uint8)(al % base));
        set_szp8 (ctx, get_r8 (ctx, REG_AX));
        break;
    }
    case 0xD5: { /* AAD */
        uint8 base = fetch_u8 (ctx);
        uint8 res = (uint8)(get_r8 (ctx, 4) * base + get_r8 (ctx, REG_AX));
        set_r8 (ctx, REG_AX, res);
        set_r8 (ctx, 4, 0);
        set_szp8 (ctx, res);
        break;
    }
    case 0xD6: /* SALC (undocumented Set AL from Carry) */
        set_r8 (ctx, REG_AX, (ctx->eflags & FL_CF) ? 0xFFu : 0x00u);
        break;
    case 0x27: { /* DAA [INTEL-SDM] Vol. 2A */
        uint8 old_al = get_r8 (ctx, REG_AX);
        uint32 old_cf = ctx->eflags & FL_CF;
        uint8 al = old_al;
        ctx->eflags &= ~FL_CF;
        if ((old_al & 0x0Fu) > 9u || (ctx->eflags & FL_AF)) {
            al = (uint8)(old_al + 6u);
            if (old_cf || (uint32)old_al + 6u > 0xFFu)
                ctx->eflags |= FL_CF;
            ctx->eflags |= FL_AF;
        } else {
            ctx->eflags &= ~FL_AF;
        }
        if (old_al > 0x99u || old_cf) {
            al = (uint8)(al + 0x60u);
            ctx->eflags |= FL_CF;
        }
        set_r8 (ctx, REG_AX, al);
        set_szp8 (ctx, al);
        break;
    }
    case 0x2F: { /* DAS [INTEL-SDM] Vol. 2A */
        uint8 old_al = get_r8 (ctx, REG_AX);
        uint32 old_cf = ctx->eflags & FL_CF;
        uint8 al = old_al;
        ctx->eflags &= ~FL_CF;
        if ((old_al & 0x0Fu) > 9u || (ctx->eflags & FL_AF)) {
            al = (uint8)(old_al - 6u);
            if (old_cf || old_al < 6u)
                ctx->eflags |= FL_CF;
            ctx->eflags |= FL_AF;
        } else {
            ctx->eflags &= ~FL_AF;
        }
        if (old_al > 0x99u || old_cf) {
            al = (uint8)(al - 0x60u);
            ctx->eflags |= FL_CF;
        }
        set_r8 (ctx, REG_AX, al);
        set_szp8 (ctx, al);
        break;
    }
    case 0x37: { /* AAA [INTEL-SDM] Vol. 2A */
        uint8 al = get_r8 (ctx, REG_AX);
        uint8 ah = get_r8 (ctx, 4);
        if ((al & 0x0Fu) > 9u || (ctx->eflags & FL_AF)) {
            set_r8 (ctx, REG_AX, (uint8)((al + 6u) & 0x0Fu));
            set_r8 (ctx, 4, (uint8)(ah + 1u));
            ctx->eflags |= (FL_AF | FL_CF);
        } else {
            set_r8 (ctx, REG_AX, (uint8)(al & 0x0Fu));
            ctx->eflags &= ~(FL_AF | FL_CF);
        }
        break;
    }
    case 0x3F: { /* AAS [INTEL-SDM] Vol. 2A */
        uint8 al = get_r8 (ctx, REG_AX);
        uint8 ah = get_r8 (ctx, 4);
        if ((al & 0x0Fu) > 9u || (ctx->eflags & FL_AF)) {
            set_r8 (ctx, REG_AX, (uint8)((al - 6u) & 0x0Fu));
            set_r8 (ctx, 4, (uint8)(ah - 1u));
            ctx->eflags |= (FL_AF | FL_CF);
        } else {
            set_r8 (ctx, REG_AX, (uint8)(al & 0x0Fu));
            ctx->eflags &= ~(FL_AF | FL_CF);
        }
        break;
    }

    /* Jcc rel8 */
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B:
    case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        int8 disp = fetch_s8 (ctx);
        if (eval_cc (ctx, op))
            ctx->eip = ctx->op32 ? (uint32)((int32)ctx->eip + disp)
                                   : (uint16)(ctx->eip + disp);
        break;
    }

    /* Group 1 ALU r/m, imm (CMP /7 must not write back to read-only memory) */
    case 0x80:
    case 0x82: {
        modrm = fetch_u8 (ctx);
        int aop = (modrm >> 3) & 7;
        if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
            uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
            uint8 imm = fetch_u8 (ctx);
            uint8 d = x86_atomic_rmw8 (ctx, addr, (uint32)aop, imm);
            (void)alu8 (ctx, aop, d, imm);
        } else {
            uint8 d = rd_rm8 (ctx, modrm, &ea);
            uint8 imm = fetch_u8 (ctx);
            uint8 r = alu8 (ctx, aop, d, imm);
            if (aop != 7) wr_rm8 (ctx, modrm, r, ea, TRUE);
        }
        break;
    }
    case 0x81: {
        modrm = fetch_u8 (ctx);
        int aop = (modrm >> 3) & 7;
        if (ctx->op32) {
            if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
                uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
                uint32 imm = fetch_u32 (ctx);
                uint32 d = x86_atomic_rmw32 (ctx, addr, (uint32)aop, imm);
                (void)alu32 (ctx, aop, d, imm);
            } else {
                uint32 d = rd_rm32 (ctx, modrm, &ea);
                uint32 imm = fetch_u32 (ctx);
                uint32 r = alu32 (ctx, aop, d, imm);
                if (aop != 7) wr_rm32 (ctx, modrm, r, ea, TRUE);
            }
        } else {
            if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
                uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
                uint16 imm = fetch_u16 (ctx);
                uint16 d = x86_atomic_rmw16 (ctx, addr, (uint32)aop, imm);
                (void)alu16 (ctx, aop, d, imm);
            } else {
                uint16 d = rd_rm16 (ctx, modrm, &ea);
                uint16 imm = fetch_u16 (ctx);
                uint16 r = alu16 (ctx, aop, d, imm);
                if (aop != 7) wr_rm16 (ctx, modrm, r, ea, TRUE);
            }
        }
        break;
    }
    case 0x83: {
        modrm = fetch_u8 (ctx);
        int aop = (modrm >> 3) & 7;
        if (ctx->op32) {
            if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
                uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
                uint32 imm = (uint32)(int32)fetch_s8 (ctx);
                uint32 d = x86_atomic_rmw32 (ctx, addr, (uint32)aop, imm);
                (void)alu32 (ctx, aop, d, imm);
            } else {
                uint32 d = rd_rm32 (ctx, modrm, &ea);
                uint32 imm = (uint32)(int32)fetch_s8 (ctx);
                uint32 r = alu32 (ctx, aop, d, imm);
                if (aop != 7) wr_rm32 (ctx, modrm, r, ea, TRUE);
            }
        } else {
            if (ctx->lock_pfx && (modrm >> 6) != 3 && aop != 7) {
                uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
                uint16 imm = (uint16)fetch_s8 (ctx);
                uint16 d = x86_atomic_rmw16 (ctx, addr, (uint32)aop, imm);
                (void)alu16 (ctx, aop, d, imm);
            } else {
                uint16 d = rd_rm16 (ctx, modrm, &ea);
                uint16 imm = (uint16)fetch_s8 (ctx);
                uint16 r = alu16 (ctx, aop, d, imm);
                if (aop != 7) wr_rm16 (ctx, modrm, r, ea, TRUE);
            }
        }
        break;
    }

    /* TEST */
    case 0x84: {
        modrm = fetch_u8 (ctx);
        uint8 r = (uint8)(rd_rm8 (ctx, modrm, NULL) & get_r8 (ctx, (modrm >> 3) & 7));
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 (ctx, r);
        break;
    }
    case 0x85: {
        modrm = fetch_u8 (ctx);
        if (ctx->op32) {
            uint32 r = rd_rm32 (ctx, modrm, NULL) & ctx->er[(modrm >> 3) & 7];
            ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp32 (ctx, r);
        } else {
            uint16 r = (uint16)(rd_rm16 (ctx, modrm, NULL) & get_r16 (ctx, (modrm >> 3) & 7));
            ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp16 (ctx, r);
        }
        break;
    }
    case 0xA8: {
        uint8 r = (uint8)(get_r8 (ctx, REG_AX) & fetch_u8 (ctx));
        ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 (ctx, r);
        break;
    }
    case 0xA9: {
        if (ctx->op32) {
            uint32 r = ctx->er[REG_AX] & fetch_u32 (ctx);
            ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp32 (ctx, r);
        } else {
            uint16 r = (uint16)(get_r16 (ctx, REG_AX) & fetch_u16 (ctx));
            ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp16 (ctx, r);
        }
        break;
    }

    /* XCHG (memory operand implicitly asserts #LOCK per Intel SDM Vol. 2B) */
    case 0x86: {
        modrm = fetch_u8 (ctx);
        int reg = (modrm >> 3) & 7;
        uint8 b = get_r8 (ctx, reg);
        if ((modrm >> 6) != 3) {
            uint8 a = x86_atomic_rmw8 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_XCHG, b);
            set_r8 (ctx, reg, a);
        } else {
            uint8 a = rd_rm8 (ctx, modrm, &ea);
            wr_rm8 (ctx, modrm, b, ea, TRUE);
            set_r8 (ctx, reg, a);
        }
        break;
    }
    case 0x87: {
        modrm = fetch_u8 (ctx);
        int reg = (modrm >> 3) & 7;
        if (ctx->op32) {
            uint32 b = ctx->er[reg];
            if ((modrm >> 6) != 3) {
                uint32 a = x86_atomic_rmw32 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_XCHG, b);
                ctx->er[reg] = a;
            } else {
                uint32 a = rd_rm32 (ctx, modrm, &ea);
                wr_rm32 (ctx, modrm, b, ea, TRUE);
                ctx->er[reg] = a;
            }
        } else {
            uint16 b = get_r16 (ctx, reg);
            if ((modrm >> 6) != 3) {
                uint16 a = x86_atomic_rmw16 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_XCHG, b);
                set_r16 (ctx, reg, a);
            } else {
                uint16 a = rd_rm16 (ctx, modrm, &ea);
                wr_rm16 (ctx, modrm, b, ea, TRUE);
                set_r16 (ctx, reg, a);
            }
        }
        break;
    }
    case 0x90: break; /* NOP */
    case 0x91: case 0x92: case 0x93: case 0x94:
    case 0x95: case 0x96: case 0x97: {
        if (ctx->op32) {
            uint32 tmp = ctx->er[REG_AX];
            ctx->er[REG_AX] = ctx->er[op & 7];
            ctx->er[op & 7] = tmp;
        } else {
            uint16 tmp = get_r16 (ctx, REG_AX);
            set_r16 (ctx, REG_AX, get_r16 (ctx, op & 7));
            set_r16 (ctx, op & 7, tmp);
        }
        break;
    }

    /* MOV */
    case 0x88:
        modrm = fetch_u8 (ctx);
        wr_rm8 (ctx, modrm, get_r8 (ctx, (modrm >> 3) & 7), 0, FALSE);
        break;
    case 0x89:
        modrm = fetch_u8 (ctx);
        if (ctx->op32) wr_rm32 (ctx, modrm, ctx->er[(modrm >> 3) & 7], 0, FALSE);
        else wr_rm16 (ctx, modrm, get_r16 (ctx, (modrm >> 3) & 7), 0, FALSE);
        break;
    case 0x8A:
        modrm = fetch_u8 (ctx);
        set_r8 (ctx, (modrm >> 3) & 7, rd_rm8 (ctx, modrm, NULL));
        break;
    case 0x8B:
        modrm = fetch_u8 (ctx);
        if (ctx->op32) ctx->er[(modrm >> 3) & 7] = rd_rm32 (ctx, modrm, NULL);
        else set_r16 (ctx, (modrm >> 3) & 7, rd_rm16 (ctx, modrm, NULL));
        break;
    case 0x8C: { /* MOV r/m16/32, Sreg (zero-extends to r32 on P6 when mod==3 && op32) */
        modrm = fetch_u8 (ctx);
        uint16 sval = ctx->seg[(modrm >> 3) & 7];
        if ((modrm >> 6) == 3 && ctx->op32) ctx->er[modrm & 7] = sval;
        else wr_rm16 (ctx, modrm, sval, 0, FALSE);
        break;
    }
    case 0x8E: {
        modrm = fetch_u8 (ctx);
        int sreg = (modrm >> 3) & 7;
        if (seg_load (ctx, sreg, rd_rm16 (ctx, modrm, NULL)) && sreg == SEG_SS)
            ctx->irq_shadow = TRUE;
        break;
    }
    case 0x8D: { /* LEA */
        uint16 seg;
        uint32 off;
        modrm = fetch_u8 (ctx);
        (void)ea_calc (ctx, modrm, &seg, &off);
        if (ctx->op32) ctx->er[(modrm >> 3) & 7] = off;
        else set_r16 (ctx, (modrm >> 3) & 7, (uint16)off);
        break;
    }
    case 0xA0: {
        uint32 off = ctx->addr32 ? fetch_u32 (ctx) : fetch_u16 (ctx);
        int si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        set_r8 (ctx, REG_AX, x86_lin_rd8 (ctx, seg_addr_chk (ctx, si, off, 1u)));
        break;
    }
    case 0xA1: {
        uint32 off = ctx->addr32 ? fetch_u32 (ctx) : fetch_u16 (ctx);
        int si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        if (ctx->op32) ctx->er[REG_AX] = x86_lin_rd32 (ctx, seg_addr_chk (ctx, si, off, 4u));
        else set_r16 (ctx, REG_AX, x86_lin_rd16 (ctx, seg_addr_chk (ctx, si, off, 2u)));
        break;
    }
    case 0xA2: {
        uint32 off = ctx->addr32 ? fetch_u32 (ctx) : fetch_u16 (ctx);
        int si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        x86_lin_wr8 (ctx, seg_addr_chk (ctx, si, off, 1u), get_r8 (ctx, REG_AX));
        break;
    }
    case 0xA3: {
        uint32 off = ctx->addr32 ? fetch_u32 (ctx) : fetch_u16 (ctx);
        int si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        if (ctx->op32) x86_lin_wr32 (ctx, seg_addr_chk (ctx, si, off, 4u), ctx->er[REG_AX]);
        else x86_lin_wr16 (ctx, seg_addr_chk (ctx, si, off, 2u), get_r16 (ctx, REG_AX));
        break;
    }
    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        set_r8 (ctx, op & 7, fetch_u8 (ctx));
        break;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        if (ctx->op32) ctx->er[op & 7] = fetch_u32 (ctx);
        else set_r16 (ctx, op & 7, fetch_u16 (ctx));
        break;
    case 0xC6: {
        modrm = fetch_u8 (ctx);
        if ((modrm >> 6) == 3) {
            set_r8 (ctx, modrm & 7, fetch_u8 (ctx));
        } else {
            uint32 dst_ea = ea_calc (ctx, modrm, NULL, NULL);
            x86_lin_wr8 (ctx, dst_ea, fetch_u8 (ctx));
        }
        break;
    }
    case 0xC7: {
        modrm = fetch_u8 (ctx);
        if ((modrm >> 6) == 3) {
            if (ctx->op32) ctx->er[modrm & 7] = fetch_u32 (ctx);
            else set_r16 (ctx, modrm & 7, fetch_u16 (ctx));
        } else {
            uint32 dst_ea = ea_calc (ctx, modrm, NULL, NULL);
            if (ctx->op32) x86_lin_wr32 (ctx, dst_ea, fetch_u32 (ctx));
            else x86_lin_wr16 (ctx, dst_ea, fetch_u16 (ctx));
        }
        break;
    }

    /* CBW/CWDE, CWD/CDQ, PUSHF/POPF */
    case 0x98:
        if (ctx->op32) ctx->er[REG_AX] = (uint32)(int32)(int16)get_r16 (ctx, REG_AX);
        else set_r16 (ctx, REG_AX, (uint16)(int8)get_r8 (ctx, REG_AX));
        break;
    case 0x99:
        if (ctx->op32) ctx->er[REG_DX] = (ctx->er[REG_AX] & 0x80000000u) ? 0xFFFFFFFFu : 0u;
        else set_r16 (ctx, REG_DX, (get_r16 (ctx, REG_AX) & 0x8000u) ? 0xFFFFu : 0u);
        break;
    case 0x9C:
        if (is_v86 (ctx) && ((ctx->eflags >> 12) & 3u) < 3u) {
            x86_exception (ctx, 13, 0u, TRUE);
            break;
        }
        if (ctx->op32) push32 (ctx, (ctx->eflags & ~(FL_VM | FL_RF)) | 0x00000002u);
        else push16 (ctx, (uint16)((ctx->eflags & 0x7FD5u) | 0x0002u));
        break;
    case 0x9D: {
        if (is_v86 (ctx) && ((ctx->eflags >> 12) & 3u) < 3u) {
            x86_exception (ctx, 13, 0u, TRUE);
            break;
        }
        uint8 cpl = x86_cpl (ctx);
        uint8 iopl = (uint8)((ctx->eflags >> 12) & 3u);
        if (ctx->op32) {
            uint32 nv = pop32 (ctx);
            uint32 mask = FL_MASK & ~(FL_VM | FL_RF);
            if (cpl > 0) mask &= ~FL_IOPL_MASK;
            if (cpl > iopl) mask &= ~FL_IF;
            ctx->eflags = (ctx->eflags & ~mask) | (nv & mask) | 0x02u;
        } else {
            uint16 nv = pop16 (ctx);
            uint32 mask = 0x7FD5u;
            if (cpl > 0) mask &= ~FL_IOPL_MASK;
            if (cpl > iopl) mask &= ~FL_IF;
            ctx->eflags = (ctx->eflags & ~mask) | ((uint32)nv & mask) | 0x02u;
        }
        break;
    }
    case 0x9E: ctx->eflags = (ctx->eflags & 0xFFFFFF00u) | (get_r8 (ctx, 4) & 0xD5u) | 0x02u; break;
    case 0x9F: set_r8 (ctx, 4, (uint8)((ctx->eflags & 0xD5u) | 0x02u)); break;

    /* String ops (with optional REP and 0x67 32-bit addressing) */
    case 0xA4: case 0xA5: case 0xAA: case 0xAB:
    case 0xAC: case 0xAD: {
        int delta = (ctx->eflags & FL_DF) ? -1 : 1;
        int src_si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        do {
            uint32 cnt = ctx->addr32 ? ctx->er[REG_CX] : get_r16 (ctx, REG_CX);
            if (ctx->rep && cnt == 0)
                break;
            uint32 si = ctx->addr32 ? ctx->er[REG_SI] : get_r16 (ctx, REG_SI);
            uint32 di = ctx->addr32 ? ctx->er[REG_DI] : get_r16 (ctx, REG_DI);
            if (op == 0xA4) {
                x86_lin_wr8 (ctx, seg_addr (ctx, SEG_ES, di), x86_lin_rd8 (ctx, seg_addr (ctx, src_si, si)));
                si += (uint32)delta;
                di += (uint32)delta;
            } else if (op == 0xA5) {
                if (ctx->op32) {
                    x86_lin_wr32 (ctx, seg_addr (ctx, SEG_ES, di), x86_lin_rd32 (ctx, seg_addr (ctx, src_si, si)));
                    si += (uint32)(delta * 4);
                    di += (uint32)(delta * 4);
                } else {
                    x86_lin_wr16 (ctx, seg_addr (ctx, SEG_ES, di), x86_lin_rd16 (ctx, seg_addr (ctx, src_si, si)));
                    si += (uint32)(delta * 2);
                    di += (uint32)(delta * 2);
                }
            } else if (op == 0xAA) {
                x86_lin_wr8 (ctx, seg_addr (ctx, SEG_ES, di), get_r8 (ctx, REG_AX));
                di += (uint32)delta;
            } else if (op == 0xAB) {
                if (ctx->op32) {
                    x86_lin_wr32 (ctx, seg_addr (ctx, SEG_ES, di), ctx->er[REG_AX]);
                    di += (uint32)(delta * 4);
                } else {
                    x86_lin_wr16 (ctx, seg_addr (ctx, SEG_ES, di), get_r16 (ctx, REG_AX));
                    di += (uint32)(delta * 2);
                }
            } else if (op == 0xAC) {
                set_r8 (ctx, REG_AX, x86_lin_rd8 (ctx, seg_addr (ctx, src_si, si)));
                si += (uint32)delta;
            } else if (op == 0xAD) {
                if (ctx->op32) {
                    ctx->er[REG_AX] = x86_lin_rd32 (ctx, seg_addr (ctx, src_si, si));
                    si += (uint32)(delta * 4);
                } else {
                    set_r16 (ctx, REG_AX, x86_lin_rd16 (ctx, seg_addr (ctx, src_si, si)));
                    si += (uint32)(delta * 2);
                }
            }
            if (op == 0xA4 || op == 0xA5 || op == 0xAC || op == 0xAD) {
                if (ctx->addr32) ctx->er[REG_SI] = si; else set_r16 (ctx, REG_SI, (uint16)si);
            }
            if (op == 0xA4 || op == 0xA5 || op == 0xAA || op == 0xAB) {
                if (ctx->addr32) ctx->er[REG_DI] = di; else set_r16 (ctx, REG_DI, (uint16)di);
            }
            if (ctx->rep) {
                cnt -= 1u;
                if (ctx->addr32) ctx->er[REG_CX] = cnt; else set_r16 (ctx, REG_CX, (uint16)cnt);
                if (cnt == 0) break;
            }
        } while (ctx->rep);
        break;
    }

    /* CMPSB/CMPSW/CMPSD/SCASB/SCASW/SCASD (with optional REPE/REPNE and 0x67) */
    case 0xA6: case 0xA7: case 0xAE: case 0xAF: {
        int delta = (ctx->eflags & FL_DF) ? -1 : 1;
        int src_si = (ctx->seg_ovr >= 0) ? ctx->seg_ovr : SEG_DS;
        do {
            uint32 cnt = ctx->addr32 ? ctx->er[REG_CX] : get_r16 (ctx, REG_CX);
            if (ctx->rep && cnt == 0)
                break;
            uint32 si = ctx->addr32 ? ctx->er[REG_SI] : get_r16 (ctx, REG_SI);
            uint32 di = ctx->addr32 ? ctx->er[REG_DI] : get_r16 (ctx, REG_DI);
            if (op == 0xA6) {
                uint8 a = x86_lin_rd8 (ctx, seg_addr (ctx, src_si, si));
                uint8 b = x86_lin_rd8 (ctx, seg_addr (ctx, SEG_ES, di));
                (void)alu8 (ctx, 7, a, b);
                si += (uint32)delta;
                di += (uint32)delta;
            } else if (op == 0xA7) {
                if (ctx->op32) {
                    uint32 a = x86_lin_rd32 (ctx, seg_addr (ctx, src_si, si));
                    uint32 b = x86_lin_rd32 (ctx, seg_addr (ctx, SEG_ES, di));
                    (void)alu32 (ctx, 7, a, b);
                    si += (uint32)(delta * 4);
                    di += (uint32)(delta * 4);
                } else {
                    uint16 a = x86_lin_rd16 (ctx, seg_addr (ctx, src_si, si));
                    uint16 b = x86_lin_rd16 (ctx, seg_addr (ctx, SEG_ES, di));
                    (void)alu16 (ctx, 7, a, b);
                    si += (uint32)(delta * 2);
                    di += (uint32)(delta * 2);
                }
            } else if (op == 0xAE) {
                uint8 b = x86_lin_rd8 (ctx, seg_addr (ctx, SEG_ES, di));
                (void)alu8 (ctx, 7, get_r8 (ctx, REG_AX), b);
                di += (uint32)delta;
            } else {
                if (ctx->op32) {
                    uint32 b = x86_lin_rd32 (ctx, seg_addr (ctx, SEG_ES, di));
                    (void)alu32 (ctx, 7, ctx->er[REG_AX], b);
                    di += (uint32)(delta * 4);
                } else {
                    uint16 b = x86_lin_rd16 (ctx, seg_addr (ctx, SEG_ES, di));
                    (void)alu16 (ctx, 7, get_r16 (ctx, REG_AX), b);
                    di += (uint32)(delta * 2);
                }
            }
            if (op == 0xA6 || op == 0xA7) {
                if (ctx->addr32) ctx->er[REG_SI] = si; else set_r16 (ctx, REG_SI, (uint16)si);
            }
            if (ctx->addr32) ctx->er[REG_DI] = di; else set_r16 (ctx, REG_DI, (uint16)di);
            if (ctx->rep) {
                cnt -= 1u;
                if (ctx->addr32) ctx->er[REG_CX] = cnt; else set_r16 (ctx, REG_CX, (uint16)cnt);
                if (ctx->rep == 1 && !(ctx->eflags & FL_ZF)) break; /* REPE */
                if (ctx->rep == 2 &&  (ctx->eflags & FL_ZF)) break; /* REPNE */
                if (cnt == 0) break;
            }
        } while (ctx->rep);
        break;
    }

    /* LES / LDS */
    /* LES / LDS (load segment first so #NP leaves destination register untouched) */
    case 0xC4:
    case 0xC5: {
        modrm = fetch_u8 (ctx);
        /* [INTEL-SDM] Vol. 2: LES/LDS require a memory operand; mod==3 raises #UD.
         * Windows NT/2000/XP V86 BIOS trampoline executes C4 C4 (BOP) after INT 10h
         * and relies on #UD to exit back to Ke386CallBios. */
        if ((modrm & 0xC0u) == 0xC0u) {
            x86_exception (ctx, 6, 0u, FALSE);
            break;
        }
        uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
        int sidx = (op == 0xC4) ? SEG_ES : SEG_DS;
        if (ctx->op32) {
            uint32 off = x86_lin_rd32 (ctx, addr);
            uint16 sel = x86_lin_rd16 (ctx, addr + 4u);
            if (seg_load (ctx, sidx, sel))
                ctx->er[(modrm >> 3) & 7] = off;
        } else {
            uint16 off = x86_lin_rd16 (ctx, addr);
            uint16 sel = x86_lin_rd16 (ctx, addr + 2u);
            if (seg_load (ctx, sidx, sel))
                set_r16 (ctx, (modrm >> 3) & 7, off);
        }
        break;
    }

    /* Shift/rotate groups */
    case 0xC0: case 0xD0: case 0xD2: {
        modrm = fetch_u8 (ctx);
        uint8 v = rd_rm8 (ctx, modrm, &ea);
        uint8 cnt = (op == 0xD0) ? 1u : (op == 0xD2) ? get_r8 (ctx, REG_CX) : fetch_u8 (ctx);
        wr_rm8 (ctx, modrm, shift8 (ctx, (modrm >> 3) & 7, v, cnt), ea, TRUE);
        break;
    }
    case 0xC1: case 0xD1: case 0xD3: {
        modrm = fetch_u8 (ctx);
        if (ctx->op32) {
            uint32 v = rd_rm32 (ctx, modrm, &ea);
            uint8 cnt = (op == 0xD1) ? 1u : (op == 0xD3) ? get_r8 (ctx, REG_CX) : fetch_u8 (ctx);
            wr_rm32 (ctx, modrm, shift32 (ctx, (modrm >> 3) & 7, v, cnt), ea, TRUE);
        } else {
            uint16 v = rd_rm16 (ctx, modrm, &ea);
            uint8 cnt = (op == 0xD1) ? 1u : (op == 0xD3) ? get_r8 (ctx, REG_CX) : fetch_u8 (ctx);
            wr_rm16 (ctx, modrm, shift16 (ctx, (modrm >> 3) & 7, v, cnt), ea, TRUE);
        }
        break;
    }

    /* CALL / RET / JMP / IRET / INT */
    case 0xC2: {
        uint16 n = fetch_u16 (ctx);
        ctx->eip = ctx->op32 ? pop32 (ctx) : pop16 (ctx);
        if (ctx->segc[SEG_SS].db32) ctx->er[REG_SP] += n;
        else set_r16 (ctx, REG_SP, (uint16)(get_r16 (ctx, REG_SP) + n));
        break;
    }
    case 0xC3: ctx->eip = ctx->op32 ? pop32 (ctx) : pop16 (ctx); break;
    case 0xC8: { /* ENTER imm16, imm8 */
        uint16 alloc = fetch_u16 (ctx);
        uint8 level = fetch_u8 (ctx) & 31u;
        if (ctx->op32) {
            push32 (ctx, ctx->er[REG_BP]);
            uint32 frame = ctx->er[REG_SP];
            if (level > 0) {
                for (uint8 i = 1; i < level; i++) {
                    ctx->er[REG_BP] -= 4u;
                    push32 (ctx, x86_lin_rd32 (ctx, seg_addr (ctx, SEG_SS, ctx->er[REG_BP])));
                }
                push32 (ctx, frame);
            }
            ctx->er[REG_BP] = frame;
            ctx->er[REG_SP] -= alloc;
        } else {
            push16 (ctx, get_r16 (ctx, REG_BP));
            uint16 frame = get_r16 (ctx, REG_SP);
            if (level > 0) {
                for (uint8 i = 1; i < level; i++) {
                    set_r16 (ctx, REG_BP, (uint16)(get_r16 (ctx, REG_BP) - 2u));
                    push16 (ctx, x86_lin_rd16 (ctx, seg_addr (ctx, SEG_SS, get_r16 (ctx, REG_BP))));
                }
                push16 (ctx, frame);
            }
            set_r16 (ctx, REG_BP, frame);
            set_r16 (ctx, REG_SP, (uint16)(get_r16 (ctx, REG_SP) - alloc));
        }
        break;
    }
    case 0xC9: /* LEAVE */
        if (ctx->op32) {
            ctx->er[REG_SP] = ctx->er[REG_BP];
            ctx->er[REG_BP] = pop32 (ctx);
        } else {
            set_r16 (ctx, REG_SP, get_r16 (ctx, REG_BP));
            set_r16 (ctx, REG_BP, pop16 (ctx));
        }
        break;
    case 0xCA: x86_ret_far (ctx, fetch_u16 (ctx)); break;
    case 0xCB: x86_ret_far (ctx, 0); break;
    case 0xCC: x86_intr_ex (ctx, 3, 0u, FALSE, TRUE); break;
    case 0xCD: {
        uint8 vec = fetch_u8 (ctx);
        if (is_v86 (ctx)) {
            uint8 iopl = (uint8)((ctx->eflags >> 12) & 3u);
            if (iopl < 3u) {
                x86_exception (ctx, 13, 0u, TRUE);
                break;
            }
            /* [INTEL-SDM Vol. 3] §20.2.7 / §20.3.3: in V86 mode with IOPL == 3,
             * software INT n vectors through the real-mode IVT (unless redirected
             * by the TSS interrupt redirection bitmap when CR4.VME == 1).
             * WORKAROUND: Win95C VMM32 runs with IOPL==3, CR4.VME==0 and currently
             * relies on PM IDT dispatch for INT 15h/1Ch/2Ah/2Fh hooks; restrict
             * direct IVT dispatch to INT 10h (required by Win2K Ke386CallBios,
             * where IDT[0x10] is KiTrap10 rather than a V86 monitor) and INT 4Bh
             * (required by Win98 SE VMM32 VDS lock/unlock AX=8103h/8104h, where
             * IDT[0x4B] is VMM's unexpected-interrupt crash handler while
             * IVT[0x4B] points to the V86 ARPL/UD callback stub). */
            if (vec == 0x10u || vec == 0x4Bu) {
                push16 (ctx, (uint16)((ctx->eflags & 0x7FD5u) | 0x0002u));
                push16 (ctx, ctx->seg[SEG_CS]);
                push16 (ctx, (uint16)(ctx->eip & 0xFFFFu));
                ctx->eflags &= ~(FL_IF | FL_TF);
                uint32 ivt = (uint32)vec * 4u;
                ctx->eip = x86_lin_rd16 (ctx, ivt);
                seg_load_raw (ctx, SEG_CS, x86_lin_rd16 (ctx, ivt + 2u));
                break;
            }
        }
        x86_intr_ex (ctx, vec, 0u, FALSE, TRUE);
        break;
    }
    case 0xCE: /* INTO */
        if (ctx->eflags & FL_OF)
            x86_intr_ex (ctx, 4, 0u, FALSE, TRUE);
        break;
    case 0xCF: {
        if (is_v86 (ctx)) {
            if (((ctx->eflags >> 12) & 3u) < 3u) {
                x86_exception (ctx, 13, 0u, TRUE);
                break;
            }
            uint32 new_eip = ctx->op32 ? pop32 (ctx) : pop16 (ctx);
            uint16 new_cs  = (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx));
            uint32 new_fl  = ctx->op32 ? pop32 (ctx) : pop16 (ctx);
            uint32 mask = 0x4FD5u; /* Preserve VM and IOPL in V86 IRET */
            ctx->eflags = (ctx->eflags & ~mask) | (new_fl & mask) | 0x02u;
            seg_load_raw (ctx, SEG_CS, new_cs);
            ctx->eip = new_eip & 0xFFFFu;
            break;
        }
        uint8 old_cpl  = x86_cpl (ctx);
        uint8 old_iopl = (uint8)((ctx->eflags >> 12) & 3u);
        uint16 new_cs;
        uint32 new_eip, new_fl;
        if (ctx->op32) {
            new_eip = pop32 (ctx);
            new_cs  = (uint16)pop32 (ctx);
            new_fl  = (pop32 (ctx) & FL_MASK) | 0x02u;
        } else {
            new_eip = pop16 (ctx);
            new_cs  = pop16 (ctx);
            new_fl  = (ctx->eflags & 0xFFFF0000u) | (pop16 (ctx) & 0x7FD5u) | 0x02u;
        }
        if ((ctx->cr0 & CR0_PE) && ctx->op32 && old_cpl == 0 && (new_fl & FL_VM)) {
            /* 32-bit Ring 0 IRETD into Virtual-8086 Mode (Intel SDM Vol. 3 §20.2.5) */
            uint32 new_esp = pop32 (ctx);
            uint16 new_ss  = (uint16)pop32 (ctx);
            uint16 new_es  = (uint16)pop32 (ctx);
            uint16 new_ds  = (uint16)pop32 (ctx);
            uint16 new_fs  = (uint16)pop32 (ctx);
            uint16 new_gs  = (uint16)pop32 (ctx);
            ctx->eflags = new_fl;
            seg_load_raw (ctx, SEG_CS, new_cs);
            seg_load_raw (ctx, SEG_SS, new_ss);
            seg_load_raw (ctx, SEG_ES, new_es);
            seg_load_raw (ctx, SEG_DS, new_ds);
            seg_load_raw (ctx, SEG_FS, new_fs);
            seg_load_raw (ctx, SEG_GS, new_gs);
            ctx->er[REG_SP] = new_esp;
            ctx->eip = new_eip & 0xFFFFu;
            break;
        }
        if (ctx->cr0 & CR0_PE) {
            uint32 lo = 0, hi = 0;
            if ((new_cs & 0xFFFCu) == 0 || !desc_read (ctx, new_cs, &lo, &hi)) {
                x86_exception (ctx, 13, (uint32)(new_cs & 0xFFFCu), TRUE);
                break;
            }
            /* [INTEL-SDM Vol. 2A] IRET/IRETD: validate code segment type, DPL, and RPL.
             * Windows NT 4.0 and 2000 (Ki386SetupAndExitToV86Code) intentionally set
             * TrapFrame->SegCs = 0x000B (KGDT_R0_CODE | 3) and rely on IRETD raising
             * #GP(0x0008) so KiTrap0D returns to Ki386BiosCallReturnAddress at CPL=0. */
            uint8 acc = (uint8)((hi >> 8) & 0xFFu);
            uint8 dpl = (uint8)((acc >> 5) & 3u);
            uint8 rpl = (uint8)(new_cs & 3u);
            if (!(acc & 0x10u) || !(acc & 0x08u) || rpl < old_cpl ||
                ((acc & 0x04u) ? (dpl > rpl) : (dpl != rpl))) {
                x86_exception (ctx, 13, (uint32)(new_cs & 0xFFFCu), TRUE);
                break;
            }
            if (!(acc & 0x80u)) {
                x86_exception (ctx, 11, (uint32)(new_cs & 0xFFFCu), TRUE);
                break;
            }
            if (rpl > old_cpl) {
                uint8 new_cpl = rpl;
                uint32 new_sp = ctx->op32 ? pop32 (ctx) : pop16 (ctx);
                uint16 new_ss = (uint16)(ctx->op32 ? pop32 (ctx) : pop16 (ctx));
                if (!seg_load (ctx, SEG_SS, new_ss))
                    break;
                if (ctx->op32 || ctx->segc[SEG_SS].db32) ctx->er[REG_SP] = new_sp;
                else set_r16 (ctx, REG_SP, (uint16)new_sp);
                /* Intel SDM Vol. 2A IRET: clear data segments with DPL < new_cpl */
                static const int dregs[4] = { SEG_ES, SEG_DS, SEG_FS, SEG_GS };
                for (int k = 0; k < 4; k++) {
                    int s = dregs[k];
                    uint8 dacc = ctx->segc[s].access;
                    t_bool conforming = (dacc & 0x0Cu) == 0x0Cu;
                    if ((ctx->seg[s] & 0xFFFCu) != 0 && !conforming && (((dacc >> 5) & 3u) < new_cpl))
                        seg_load_raw (ctx, s, 0);
                }
            }
        }
        {
            uint32 fl_mask = ctx->op32 ? (FL_MASK & ~FL_VM) : 0x7FD5u;
            if ((ctx->cr0 & CR0_PE) && old_cpl > 0u)
                fl_mask &= ~FL_IOPL_MASK;
            if ((ctx->cr0 & CR0_PE) && old_cpl > old_iopl)
                fl_mask &= ~FL_IF;
            ctx->eflags = (ctx->eflags & ~fl_mask) | (new_fl & fl_mask) | 0x02u;
        }
        seg_load_raw (ctx, SEG_CS, new_cs);
        ctx->eip = new_eip;
        break;
    }
    case 0x9A: {
        uint32 off = ctx->op32 ? fetch_u32 (ctx) : fetch_u16 (ctx);
        uint16 seg = fetch_u16 (ctx);
        x86_call_far (ctx, seg, off);
        break;
    }
    case 0xE8:
        if (ctx->op32) { int32 d = fetch_s32 (ctx); push32 (ctx, ctx->eip); ctx->eip = (uint32)((int32)ctx->eip + d); }
        else          { int16 d = fetch_s16 (ctx); push16 (ctx, (uint16)ctx->eip); ctx->eip = (uint16)(ctx->eip + d); }
        break;
    case 0xE9:
        if (ctx->op32) { int32 d = fetch_s32 (ctx); ctx->eip = (uint32)((int32)ctx->eip + d); }
        else          { int16 d = fetch_s16 (ctx); ctx->eip = (uint16)(ctx->eip + d); }
        break;
    case 0xEA: {
        uint32 off = ctx->op32 ? fetch_u32 (ctx) : fetch_u16 (ctx);
        uint16 seg = fetch_u16 (ctx);
        x86_jmp_far (ctx, seg, off);
        break;
    }
    case 0xEB: {
        int8 d = fetch_s8 (ctx);
        ctx->eip = ctx->op32 ? (uint32)((int32)ctx->eip + d)
                               : (uint16)(ctx->eip + d);
        break;
    }

    /* FWAIT */
    case 0x9B:
        if ((ctx->cr0 & (CR0_MP | CR0_TS)) == (CR0_MP | CR0_TS)) {
            x86_exception (ctx, 7, 0u, FALSE);
            break;
        }
        break;

    /* x87 FPU (0xD8-0xDF) */
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        x86_exec_fpu (ctx, op);
        break;

    /* LOOP / JCXZ / JECXZ */
    case 0xE0: case 0xE1: case 0xE2: {
        int8 d = fetch_s8 (ctx);
        uint32 cnt = ctx->addr32 ? (ctx->er[REG_CX] - 1u) : (uint16)(get_r16 (ctx, REG_CX) - 1u);
        if (ctx->addr32) ctx->er[REG_CX] = cnt; else set_r16 (ctx, REG_CX, (uint16)cnt);
        t_bool take = (cnt != 0);
        if (op == 0xE0) take = take && !(ctx->eflags & FL_ZF);
        if (op == 0xE1) take = take &&  (ctx->eflags & FL_ZF);
        if (take)
            ctx->eip = ctx->op32 ? (uint32)((int32)ctx->eip + d)
                                   : (uint16)(ctx->eip + d);
        break;
    }
    case 0xE3: {
        int8 d = fetch_s8 (ctx);
        uint32 cnt = ctx->addr32 ? ctx->er[REG_CX] : get_r16 (ctx, REG_CX);
        if (cnt == 0)
            ctx->eip = ctx->op32 ? (uint32)((int32)ctx->eip + d)
                                   : (uint16)(ctx->eip + d);
        break;
    }

    /* IN / OUT (with V86/PM TSS I/O Permission Bitmap check) */
    case 0xE4: { uint16 p = fetch_u8 (ctx); if (v86_check_io (ctx, p, 1u)) set_r8 (ctx, REG_AX, x86_io_rd8 (p)); break; }
    case 0xE5: { uint16 p = fetch_u8 (ctx); if (v86_check_io (ctx, p, ctx->op32 ? 4u : 2u)) { if (ctx->op32) ctx->er[REG_AX] = x86_io_rd32 (p); else set_r16 (ctx, REG_AX, x86_io_rd16 (p)); } break; }
    case 0xE6: { uint16 p = fetch_u8 (ctx); if (v86_check_io (ctx, p, 1u)) x86_io_wr8 (p, get_r8 (ctx, REG_AX)); break; }
    case 0xE7: { uint16 p = fetch_u8 (ctx); if (v86_check_io (ctx, p, ctx->op32 ? 4u : 2u)) { if (ctx->op32) x86_io_wr32 (p, ctx->er[REG_AX]); else x86_io_wr16 (p, get_r16 (ctx, REG_AX)); } break; }
    case 0xEC: { uint16 p = get_r16 (ctx, REG_DX); if (v86_check_io (ctx, p, 1u)) set_r8 (ctx, REG_AX, x86_io_rd8 (p)); break; }
    case 0xED: { uint16 p = get_r16 (ctx, REG_DX); if (v86_check_io (ctx, p, ctx->op32 ? 4u : 2u)) { if (ctx->op32) ctx->er[REG_AX] = x86_io_rd32 (p); else set_r16 (ctx, REG_AX, x86_io_rd16 (p)); } break; }
    case 0xEE: { uint16 p = get_r16 (ctx, REG_DX); if (v86_check_io (ctx, p, 1u)) x86_io_wr8 (p, get_r8 (ctx, REG_AX)); break; }
    case 0xEF: { uint16 p = get_r16 (ctx, REG_DX); if (v86_check_io (ctx, p, ctx->op32 ? 4u : 2u)) { if (ctx->op32) x86_io_wr32 (p, ctx->er[REG_AX]); else x86_io_wr16 (p, get_r16 (ctx, REG_AX)); } break; }

    /* Flag ops & HLT */
    case 0xF1: /* ICEBP / INT1 (vector 1, #DB) */
        x86_intr (ctx, 1u);
        break;
    case 0xF4:
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > 0u) {
            x86_exception (ctx, 13, 0u, TRUE);
            break;
        }
        ctx->halted = TRUE;
        return STOP_HALT;
    case 0xF5: ctx->eflags ^= FL_CF; break;
    case 0xF8: ctx->eflags &= ~FL_CF; break;
    case 0xF9: ctx->eflags |= FL_CF; break;
    case 0xFA:
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > ((ctx->eflags >> 12) & 3u)) {
            x86_exception (ctx, 13, 0u, TRUE);
            break;
        }
        ctx->eflags &= ~FL_IF;
        break;
    case 0xFB:
        if ((ctx->cr0 & CR0_PE) && x86_cpl (ctx) > ((ctx->eflags >> 12) & 3u)) {
            x86_exception (ctx, 13, 0u, TRUE);
            break;
        }
        if (!(ctx->eflags & FL_IF))
            ctx->irq_shadow = TRUE;
        ctx->eflags |= FL_IF;
        break;
    case 0xFC: ctx->eflags &= ~FL_DF; break;
    case 0xFD: ctx->eflags |= FL_DF; break;

    /* Group 3 (F6/F7) */
    case 0xF6: {
        modrm = fetch_u8 (ctx);
        int sub = (modrm >> 3) & 7;
        uint8 v = rd_rm8 (ctx, modrm, &ea);
        switch (sub) {
        case 0: case 1: {
            uint8 r = (uint8)(v & fetch_u8 (ctx));
            ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp8 (ctx, r);
            break;
        }
        case 2:
            if (ctx->lock_pfx && (modrm >> 6) != 3)
                (void)x86_atomic_rmw8 (ctx, ea, X86_LOCK_NOT, 0u);
            else
                wr_rm8 (ctx, modrm, (uint8)~v, ea, TRUE);
            break;
        case 3:
            if (ctx->lock_pfx && (modrm >> 6) != 3)
                (void)alu8 (ctx, 5, 0, x86_atomic_rmw8 (ctx, ea, X86_LOCK_NEG, 0u));
            else
                wr_rm8 (ctx, modrm, alu8 (ctx, 5, 0, v), ea, TRUE);
            break;
        case 4: {
            uint16 p = (uint16)((uint16)get_r8 (ctx, REG_AX) * v);
            set_r16 (ctx, REG_AX, p);
            if (p > 0xFFu) ctx->eflags |= (FL_CF | FL_OF); else ctx->eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 5: {
            int16 p = (int16)((int16)(int8)get_r8 (ctx, REG_AX) * (int16)(int8)v);
            set_r16 (ctx, REG_AX, (uint16)p);
            if ((int16)(int8)(p & 0xFF) != p) ctx->eflags |= (FL_CF | FL_OF); else ctx->eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 6: {
            if (v == 0) { x86_exception (ctx, 0, 0u, FALSE); break; }
            uint16 num = get_r16 (ctx, REG_AX);
            uint16 q = (uint16)(num / v);
            if (q > 0xFFu) { x86_exception (ctx, 0, 0u, FALSE); break; }
            set_r8 (ctx, REG_AX, (uint8)q);
            set_r8 (ctx, 4, (uint8)(num % v));
            break;
        }
        case 7: {
            int8 dv = (int8)v;
            if (dv == 0) { x86_exception (ctx, 0, 0u, FALSE); break; }
            int16 num = (int16)get_r16 (ctx, REG_AX);
            int32 q = (int32)num / (int32)dv;
            if (q < -128 || q > 127) { x86_exception (ctx, 0, 0u, FALSE); break; }
            set_r8 (ctx, REG_AX, (uint8)(int8)q);
            set_r8 (ctx, 4, (uint8)(int8)((int32)num % (int32)dv));
            break;
        }
        default: x86_exception (ctx, 6, 0u, FALSE); break;
        }
        break;
    }
    case 0xF7: {
        modrm = fetch_u8 (ctx);
        int sub = (modrm >> 3) & 7;
        if (ctx->op32) {
            uint32 v = rd_rm32 (ctx, modrm, &ea);
            switch (sub) {
            case 0: case 1: {
                uint32 r = v & fetch_u32 (ctx);
                ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
                set_szp32 (ctx, r);
                break;
            }
            case 2:
                if (ctx->lock_pfx && (modrm >> 6) != 3)
                    (void)x86_atomic_rmw32 (ctx, ea, X86_LOCK_NOT, 0u);
                else
                    wr_rm32 (ctx, modrm, ~v, ea, TRUE);
                break;
            case 3:
                if (ctx->lock_pfx && (modrm >> 6) != 3)
                    (void)alu32 (ctx, 5, 0, x86_atomic_rmw32 (ctx, ea, X86_LOCK_NEG, 0u));
                else
                    wr_rm32 (ctx, modrm, alu32 (ctx, 5, 0, v), ea, TRUE);
                break;
            case 4: {
                t_uint64 p = (t_uint64)ctx->er[REG_AX] * v;
                ctx->er[REG_AX] = (uint32)p;
                ctx->er[REG_DX] = (uint32)(p >> 32);
                if (p > 0xFFFFFFFFull) ctx->eflags |= (FL_CF | FL_OF); else ctx->eflags &= ~(FL_CF | FL_OF);
                break;
            }
            case 5: {
                t_int64 p = (t_int64)(int32)ctx->er[REG_AX] * (t_int64)(int32)v;
                ctx->er[REG_AX] = (uint32)(t_uint64)p;
                ctx->er[REG_DX] = (uint32)((t_uint64)p >> 32);
                if ((t_int64)(int32)ctx->er[REG_AX] != p) ctx->eflags |= (FL_CF | FL_OF); else ctx->eflags &= ~(FL_CF | FL_OF);
                break;
            }
            case 6: {
                if (v == 0) { x86_exception (ctx, 0, 0u, FALSE); break; }
                t_uint64 num = ((t_uint64)ctx->er[REG_DX] << 32) | ctx->er[REG_AX];
                t_uint64 q = num / v;
                if (q > 0xFFFFFFFFull) { x86_exception (ctx, 0, 0u, FALSE); break; }
                ctx->er[REG_AX] = (uint32)q;
                ctx->er[REG_DX] = (uint32)(num % v);
                break;
            }
            case 7: {
                int32 dv = (int32)v;
                if (dv == 0) { x86_exception (ctx, 0, 0u, FALSE); break; }
                t_int64 num = (t_int64)(((t_uint64)ctx->er[REG_DX] << 32) | ctx->er[REG_AX]);
                if (num == (t_int64)0x8000000000000000ll && dv == -1) { x86_exception (ctx, 0, 0u, FALSE); break; }
                t_int64 q = num / dv;
                if (q < -(t_int64)0x80000000ll || q > (t_int64)0x7FFFFFFFll) { x86_exception (ctx, 0, 0u, FALSE); break; }
                ctx->er[REG_AX] = (uint32)(int32)q;
                ctx->er[REG_DX] = (uint32)(int32)(num % dv);
                break;
            }
            default: x86_exception (ctx, 6, 0u, FALSE); break;
            }
            break;
        }
        uint16 v = rd_rm16 (ctx, modrm, &ea);
        switch (sub) {
        case 0: case 1: {
            uint16 r = (uint16)(v & fetch_u16 (ctx));
            ctx->eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp16 (ctx, r);
            break;
        }
        case 2:
            if (ctx->lock_pfx && (modrm >> 6) != 3)
                (void)x86_atomic_rmw16 (ctx, ea, X86_LOCK_NOT, 0u);
            else
                wr_rm16 (ctx, modrm, (uint16)~v, ea, TRUE);
            break;
        case 3:
            if (ctx->lock_pfx && (modrm >> 6) != 3)
                (void)alu16 (ctx, 5, 0, x86_atomic_rmw16 (ctx, ea, X86_LOCK_NEG, 0u));
            else
                wr_rm16 (ctx, modrm, alu16 (ctx, 5, 0, v), ea, TRUE);
            break;
        case 4: {
            uint32 p = (uint32)get_r16 (ctx, REG_AX) * v;
            set_r16 (ctx, REG_AX, (uint16)p);
            set_r16 (ctx, REG_DX, (uint16)(p >> 16));
            if (p > 0xFFFFu) ctx->eflags |= (FL_CF | FL_OF); else ctx->eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 5: {
            int32 p = (int32)(int16)get_r16 (ctx, REG_AX) * (int32)(int16)v;
            set_r16 (ctx, REG_AX, (uint16)(uint32)p);
            set_r16 (ctx, REG_DX, (uint16)((uint32)p >> 16));
            if ((int32)(int16)(p & 0xFFFF) != p) ctx->eflags |= (FL_CF | FL_OF); else ctx->eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 6: {
            if (v == 0) { x86_exception (ctx, 0, 0u, FALSE); break; }
            uint32 num = ((uint32)get_r16 (ctx, REG_DX) << 16) | get_r16 (ctx, REG_AX);
            uint32 q = num / v;
            if (q > 0xFFFFu) { x86_exception (ctx, 0, 0u, FALSE); break; }
            set_r16 (ctx, REG_AX, (uint16)q);
            set_r16 (ctx, REG_DX, (uint16)(num % v));
            break;
        }
        case 7: {
            int16 dv = (int16)v;
            if (dv == 0) { x86_exception (ctx, 0, 0u, FALSE); break; }
            int32 num = (int32)(((uint32)get_r16 (ctx, REG_DX) << 16) | get_r16 (ctx, REG_AX));
            if (num == (int32)0x80000000u && dv == -1) { x86_exception (ctx, 0, 0u, FALSE); break; }
            int32 q = num / dv;
            if (q < -32768 || q > 32767) { x86_exception (ctx, 0, 0u, FALSE); break; }
            set_r16 (ctx, REG_AX, (uint16)(int16)q);
            set_r16 (ctx, REG_DX, (uint16)(int16)(num % dv));
            break;
        }
        default: x86_exception (ctx, 6, 0u, FALSE); break;
        }
        break;
    }

    /* Group 4/5 (FE/FF) */
    case 0xFE: {
        modrm = fetch_u8 (ctx);
        int sub = (modrm >> 3) & 7;
        if (sub >= 2) {
            /* Intel SDM Vol. 2B: FE /2..7 are undefined (#UD).
             * Win95 VMM32 uses FE 38 / FE 60 in V86 mode as Ring-0 callback traps. */
            x86_exception (ctx, 6, 0u, FALSE);
            break;
        }
        uint32 cf = ctx->eflags & FL_CF;
        if (ctx->lock_pfx && (modrm >> 6) != 3) {
            uint32 lop = (sub == 0) ? X86_LOCK_INC : X86_LOCK_DEC;
            uint8 v = x86_atomic_rmw8 (ctx, ea_calc (ctx, modrm, NULL, NULL), lop, 1u);
            (void)alu8 (ctx, (sub == 0) ? 0 : 5, v, 1u);
        } else {
            uint8 v = rd_rm8 (ctx, modrm, &ea);
            if (sub == 0) wr_rm8 (ctx, modrm, alu8 (ctx, 0, v, 1u), ea, TRUE);
            else          wr_rm8 (ctx, modrm, alu8 (ctx, 5, v, 1u), ea, TRUE);
        }
        ctx->eflags = (ctx->eflags & ~FL_CF) | cf;
        break;
    }
    case 0xFF: {
        modrm = fetch_u8 (ctx);
        int sub = (modrm >> 3) & 7;
        uint32 cf = ctx->eflags & FL_CF;
        switch (sub) {
        case 0:
            if (ctx->op32) {
                if (ctx->lock_pfx && (modrm >> 6) != 3) {
                    uint32 v = x86_atomic_rmw32 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_INC, 1u);
                    (void)alu32 (ctx, 0, v, 1u);
                } else {
                    uint32 v = rd_rm32 (ctx, modrm, &ea);
                    wr_rm32 (ctx, modrm, alu32 (ctx, 0, v, 1u), ea, TRUE);
                }
            } else {
                if (ctx->lock_pfx && (modrm >> 6) != 3) {
                    uint16 v = x86_atomic_rmw16 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_INC, 1u);
                    (void)alu16 (ctx, 0, v, 1u);
                } else {
                    uint16 v = rd_rm16 (ctx, modrm, &ea);
                    wr_rm16 (ctx, modrm, alu16 (ctx, 0, v, 1u), ea, TRUE);
                }
            }
            ctx->eflags = (ctx->eflags & ~FL_CF) | cf;
            break;
        case 1:
            if (ctx->op32) {
                if (ctx->lock_pfx && (modrm >> 6) != 3) {
                    uint32 v = x86_atomic_rmw32 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_DEC, 1u);
                    (void)alu32 (ctx, 5, v, 1u);
                } else {
                    uint32 v = rd_rm32 (ctx, modrm, &ea);
                    wr_rm32 (ctx, modrm, alu32 (ctx, 5, v, 1u), ea, TRUE);
                }
            } else {
                if (ctx->lock_pfx && (modrm >> 6) != 3) {
                    uint16 v = x86_atomic_rmw16 (ctx, ea_calc (ctx, modrm, NULL, NULL), X86_LOCK_DEC, 1u);
                    (void)alu16 (ctx, 5, v, 1u);
                } else {
                    uint16 v = rd_rm16 (ctx, modrm, &ea);
                    wr_rm16 (ctx, modrm, alu16 (ctx, 5, v, 1u), ea, TRUE);
                }
            }
            ctx->eflags = (ctx->eflags & ~FL_CF) | cf;
            break;
        case 2:
            if (ctx->op32) { uint32 t = rd_rm32 (ctx, modrm, NULL); push32 (ctx, ctx->eip); ctx->eip = t; }
            else          { uint16 t = rd_rm16 (ctx, modrm, NULL); push16 (ctx, (uint16)ctx->eip); ctx->eip = t; }
            break;
        case 3: { /* CALL FAR m16:16/32 */
            uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
            uint32 off = ctx->op32 ? x86_lin_rd32 (ctx, addr) : x86_lin_rd16 (ctx, addr);
            uint16 sel = x86_lin_rd16 (ctx, addr + (ctx->op32 ? 4u : 2u));
            x86_call_far (ctx, sel, off);
            break;
        }
        case 4:
            if (ctx->op32) ctx->eip = rd_rm32 (ctx, modrm, NULL);
            else          ctx->eip = rd_rm16 (ctx, modrm, NULL);
            break;
        case 5: { /* JMP FAR m16:16/32 */
            uint32 addr = ea_calc (ctx, modrm, NULL, NULL);
            uint32 off = ctx->op32 ? x86_lin_rd32 (ctx, addr) : x86_lin_rd16 (ctx, addr);
            uint16 sel = x86_lin_rd16 (ctx, addr + (ctx->op32 ? 4u : 2u));
            x86_jmp_far (ctx, sel, off);
            break;
        }
        case 6:
            if (ctx->op32) push32 (ctx, rd_rm32 (ctx, modrm, NULL));
            else          push16 (ctx, rd_rm16 (ctx, modrm, NULL));
            break;
        default:
            x86_exception (ctx, 6, 0u, FALSE);
            break;
        }
        break;
    }

    default:
        x86_exception (ctx, 6, 0u, FALSE);
        break;
    }

    return SCPE_OK;
}

/* =========================================================================
 * Dual Pentium Pro SMP: INIT / SIPI IPI delivery
 * ========================================================================= */
void x86_ap_init (uint32 apic_id)
{
    if (apic_id == 0 || apic_id >= x86_sys.ncpus)
        return;
    /* [B11] Stop and wait for a live AP thread to park before zeroing its ctx/TLB */
    atomic_store_explicit (&x86_ap_online, FALSE, memory_order_release);
    x86_cpu_wake (apic_id);
    for (int w = 0; w < 200000 && !atomic_load_explicit (&x86_ap_parked, memory_order_acquire); w++)
        __asm__ volatile ("" ::: "memory");
    X86_CPU_CTX *ap = &x86_cpus[apic_id];
    jmp_buf saved_jb;
    memcpy (saved_jb, ap->fault_jb, sizeof (saved_jb));
    memset (ap, 0, sizeof (*ap));
    memcpy (ap->fault_jb, saved_jb, sizeof (saved_jb));
    ap->apic_id = apic_id;
    ap->seg_ovr = -1;
    ap->tlb_rd  = x86_tlbs[apic_id].rd;
    ap->tlb_wr  = x86_tlbs[apic_id].wr;
    memset (&x86_tlbs[apic_id], 0, sizeof (x86_tlbs[apic_id]));
    ap->active  = FALSE;                        /* WAIT-FOR-SIPI */
    ap->seg[SEG_CS] = 0xFFFFu;
    ap->eip = 0x0000u;
    ap->eflags = 0x00000002u | FL_ID;
    ap->er[REG_DX] = PPRO_CPUID_SIG;
    ap->cr0 = 0x60000010u;
    ap->idtr.limit = 0x03FFu;
    ap->msr_apic_base = (t_uint64)X86_LAPIC_BASE | (1u << 11);
    for (int s = 0; s < 6; s++) {
        ap->segc[s].base   = (uint32)ap->seg[s] << 4;
        ap->segc[s].limit  = 0xFFFFu;
        ap->segc[s].access = 0x93u;
        ap->segc[s].db32   = FALSE;
    }
    fpu_reset (ap);
}

void x86_ap_startup (uint32 apic_id, uint8 sipi_vec)
{
    if (apic_id == 0 || apic_id >= x86_sys.ncpus)
        return;
    /* [INTEL-SDM Vol. 3A] §8.4.4.1 / [MP14] §B.4: Ignore redundant SIPIs
     * once the AP has left WAIT-FOR-SIPI state; otherwise the second SIPI
     * in the standard INIT-SIPI-SIPI sequence resets a live AP back to
     * real mode mid-execution (triggering NT4 STOP 0x0A / host SIGBUS). */
    if (atomic_load_explicit (&x86_ap_online, memory_order_acquire))
        return;
    X86_CPU_CTX *ap = &x86_cpus[apic_id];
    ap->seg[SEG_CS] = (uint16)((uint16)sipi_vec << 8);
    ap->segc[SEG_CS].base = (uint32)sipi_vec << 12;
    ap->segc[SEG_CS].limit = 0xFFFFu;
    ap->segc[SEG_CS].db32 = FALSE;
    ap->eip = 0x0000u;
    ap->halted = FALSE;
    ap->active = TRUE;
    atomic_store_explicit (&x86_ap_online, TRUE, memory_order_release);
    x86_cpu_wake (apic_id);
}

void x86_lapic_send_ipi (X86_CPU_CTX *ctx, uint32 icr_lo, uint32 icr_hi)
{
    uint32 deliv = (icr_lo >> 8) & 7u;
    t_bool logical = (icr_lo & (1u << 11)) != 0u;
    uint32 shorthand = (icr_lo >> 18) & 3u;
    uint32 dst_id = (icr_hi >> 24) & 0xFFu;
    uint8  vec = (uint8)(icr_lo & 0xFFu);

    /* Ignore INIT level de-assert broadcast [INTEL-SDM Vol. 3] §8.6.1 */
    if (deliv == 5 && (icr_lo & (1u << 14)) == 0u && (icr_lo & (1u << 15)) != 0u)
        return;

    for (uint32 i = 0; i < x86_sys.ncpus; i++) {
        t_bool match = FALSE;
        if (shorthand == 2)      match = TRUE;              /* all including self */
        else if (shorthand == 3) match = (i != ctx->apic_id); /* all excluding self */
        else if (shorthand == 1) match = (i == ctx->apic_id); /* self */
        else                     match = x86_lapic_match_dest (i, dst_id, logical);

        if (!match)
            continue;
        if (deliv == 5) {                                   /* INIT */
            if (i != 0)
                x86_ap_init (i);
        } else if (deliv == 6) {                            /* STARTUP (SIPI) */
            if (i != 0)
                x86_ap_startup (i, vec);
        } else if (deliv == 0 || deliv == 1) {              /* Fixed / Lowest Priority IPI */
            x86_lapic_raise_vec (i, vec);
        }
    }
}

static void *x86_ap_thread_fn (void *arg)
{
    (void)arg;
    X86_CPU_CTX *ap = &x86_cpus[1];

    if (setjmp (ap->fault_jb) != 0) {
        ap->in_step = FALSE;
        ap->intr_depth = 0u;
        ap->insn_count++;
    }

    while (!atomic_load_explicit (&x86_smp_stop, memory_order_acquire)) {
        if (!atomic_load_explicit (&x86_ap_online, memory_order_acquire)) {
            atomic_store_explicit (&x86_ap_parked, TRUE, memory_order_release);
            uint32 seq = atomic_load_explicit (&x86_wake[1].seq, memory_order_acquire);
            pthread_mutex_lock (&x86_wake[1].mu);
            if (!atomic_load_explicit (&x86_ap_online, memory_order_acquire) &&
                !atomic_load_explicit (&x86_smp_stop, memory_order_acquire) &&
                atomic_load_explicit (&x86_wake[1].seq, memory_order_acquire) == seq) {
                struct timespec ts;
                clock_gettime (CLOCK_REALTIME, &ts);
                t_uint64 abs_ns = (t_uint64)ts.tv_sec * 1000000000ull + (t_uint64)ts.tv_nsec + 5000000ull;
                ts.tv_sec  = (time_t)(abs_ns / 1000000000ull);
                ts.tv_nsec = (long)(abs_ns % 1000000000ull);
                pthread_cond_timedwait (&x86_wake[1].cv, &x86_wake[1].mu, &ts);
            }
            pthread_mutex_unlock (&x86_wake[1].mu);
            continue;
        }
        atomic_store_explicit (&x86_ap_parked, FALSE, memory_order_release);

        if (atomic_load_explicit (&ap->tlb_flush_all_req, memory_order_relaxed) &&
            atomic_exchange_explicit (&ap->tlb_flush_all_req, 0u, memory_order_acquire))
            x86_tlb_flush_all (ap);
        else if (atomic_load_explicit (&ap->tlb_flush_wr_req, memory_order_relaxed) &&
                 atomic_exchange_explicit (&ap->tlb_flush_wr_req, 0u, memory_order_acquire))
            x86_tlb_flush_wr (ap);

        t_bool had_shadow = FALSE;
        if (ap->irq_shadow) {
            ap->irq_shadow = FALSE;
            had_shadow = TRUE;
        } else if ((ap->eflags & FL_IF) && x86_pic_has_irq (ap)) {
            uint8 vec = x86_pic_ack_irq (ap);
            if (vec != 0xFFu)
                x86_intr (ap, vec);
        }

        if (ap->halted) {
            if (!(ap->eflags & FL_IF)) {
                atomic_store_explicit (&x86_ap_online, FALSE, memory_order_release);
                ap->active = FALSE;
                continue;
            }
            x86_cpu_wait_hlt (ap, 5000000ull);
            continue;
        }

        if (x86_jit_enabled && !had_shadow) {
            ap->step_eflags_valid = FALSE;
            ap->in_step = TRUE;
            uint32 jn = x86_jit_try_exec (ap);
            ap->in_step = FALSE;
            if (jn > 0) {
                ap->insn_count += jn;
                continue;
            }
        }

        ap->in_step = TRUE;
        t_stat st = x86_step (ap);
        ap->in_step = FALSE;
        ap->insn_count++;
        if (st != SCPE_OK && st != STOP_HALT) {
            atomic_store_explicit (&x86_ap_stop_reason, (int32)st, memory_order_release);
            atomic_store_explicit (&x86_smp_stop, TRUE, memory_order_release);
            x86_cpu_wake (0u);
            break;
        }
    }
    return NULL;
}

t_stat sim_instr (void)
{
    volatile t_stat reason = SCPE_OK;
    volatile uint32 last_steps = 1u;
    X86_CPU_CTX *ctx = &x86_cpus[0];
    pthread_t ap_thread;
    t_bool ap_started = FALSE;

    if (x86_sys.mem == NULL) {
        reason = x86_chipset_init ();
        if (reason != SCPE_OK)
            return reason;
    }

    atomic_store_explicit (&x86_smp_stop, FALSE, memory_order_release);
    atomic_store_explicit (&x86_ap_stop_reason, (int32)SCPE_OK, memory_order_release);
    atomic_store_explicit (&x86_ap_online, x86_cpus[1].active, memory_order_release);

    reason = x86_io_start ();
    if (reason != SCPE_OK)
        return reason;

    if (x86_sys.ncpus > 1u) {
        if (pthread_create (&ap_thread, NULL, x86_ap_thread_fn, NULL) != 0) {
            x86_io_stop_and_join ();
            return SCPE_IERR;
        }
        ap_started = TRUE;
    }

    /* Hoist setjmp() outside the hot instruction loop so normal execution pays
     * zero per-instruction setjmp/sigmask overhead; #PF/#GP/#UD unwind cleanly
     * via longjmp(ctx->fault_jb, 1) and resume at the top of the dispatch loop. */
    if (setjmp (ctx->fault_jb) != 0) {
        ctx->in_step = FALSE;
        ctx->intr_depth = 0u;
        ctx->insn_count++;
        last_steps = 1u;
        reason = SCPE_OK;
    }

    while (reason == SCPE_OK) {
        t_stat ap_st = (t_stat)atomic_load_explicit (&x86_ap_stop_reason, memory_order_acquire);
        if (ap_st != SCPE_OK) {
            reason = ap_st;
            break;
        }

        if (sim_interval <= 0) {
            reason = sim_process_event ();
            if (reason != SCPE_OK)
                break;
        }
        sim_interval -= (int32)last_steps;

        reason = x86_chipset_tick (last_steps);
        if (reason != SCPE_OK)
            break;
        last_steps = 1u;

        if (atomic_load_explicit (&x86_reset_pending, memory_order_acquire)) {
            /* [IBM-PS2] Guest-initiated warm CPU reset (i8042 0x64<-0xFE or port 0x92 bit 0).
             * Scrub guest RAM (BIOS ROM lives in separate x86_sys.rom) like POST memory
             * init so Windows 95 HIMEM.SYS never sees stale VDISK/VMM signatures after Restart. */
            atomic_store_explicit (&x86_smp_stop, TRUE, memory_order_release);
            x86_cpu_wake (1u);
            if (ap_started) {
                pthread_join (ap_thread, NULL);
                ap_started = FALSE;
            }
            atomic_store_explicit (&x86_reset_pending, FALSE, memory_order_release);
            if (x86_sys.mem && x86_sys.mem_size > 0)
                memset (x86_sys.mem, 0, x86_sys.mem_size);
            x86_cpu_reset (&cpu_dev);
            atomic_store_explicit (&x86_smp_stop, FALSE, memory_order_release);
            atomic_store_explicit (&x86_ap_online, FALSE, memory_order_release);
            if (x86_sys.ncpus > 1u &&
                pthread_create (&ap_thread, NULL, x86_ap_thread_fn, NULL) == 0)
                ap_started = TRUE;
            /* [A4] Check stop_cpu before continuing so tight reset loops remain breakable */
            if (stop_cpu) {
                reason = SCPE_STOP;
                break;
            }
            continue;
        }

        if (atomic_load_explicit (&ctx->tlb_flush_all_req, memory_order_relaxed) &&
            atomic_exchange_explicit (&ctx->tlb_flush_all_req, 0u, memory_order_acquire))
            x86_tlb_flush_all (ctx);
        else if (atomic_load_explicit (&ctx->tlb_flush_wr_req, memory_order_relaxed) &&
                 atomic_exchange_explicit (&ctx->tlb_flush_wr_req, 0u, memory_order_acquire))
            x86_tlb_flush_wr (ctx);

        /* External 8259 PIC interrupts route to BSP (CPU0) and wake HLT.
         * Honor Intel SDM Vol. 3 §6.8.3 1-instruction shadow after MOV SS,
         * POP SS, and STI so DOS/Win16 stack switches (MOV SS; MOV SP) never
         * take an IRQ with a mismatched SS:SP pair. */
        t_bool had_shadow = FALSE;
        if (ctx->irq_shadow) {
            ctx->irq_shadow = FALSE;
            had_shadow = TRUE;
        } else if ((ctx->eflags & FL_IF) && x86_pic_has_irq (ctx)) {
            uint8 vec = x86_pic_ack_irq (ctx);
            if (vec != 0xFFu)
                x86_intr (ctx, vec);
        }

        if (ctx->halted) {
            if (!(ctx->eflags & FL_IF)) {
                reason = STOP_HALT;
                break;
            }
            /* Deliver a deferred IDE INTRQ immediately instead of parking. */
            if (!x86_ide_flush_irq ())
                x86_cpu_wait_hlt (ctx, 5000000ull);
            last_steps = 10000u;
            continue;
        }

        if (sim_brk_summ && sim_brk_test (seg_addr (ctx, SEG_CS, ctx->eip), SWMASK ('E'))) {
            reason = STOP_IBKPT;
            break;
        }

        if (ctx->insn_count > 10u && !(ctx->cr0 & CR0_PE) &&
            seg_addr (ctx, SEG_CS, ctx->eip) == 0xFFFF0u) {
            /* [IBM-AT] Guest warm reboot via real-mode JMP FAR F000:FFF0 / FFFF:0000
             * (used by Windows 95 Start -> Restart and DOS Ctrl+Alt+Del). Trigger full
             * platform reset + RAM scrub so HIMEM.SYS does not detect stale VDISK state. */
            x86_request_reset ();
            continue;
        }

        if (!sim_brk_summ && x86_jit_enabled && !had_shadow && !(ctx->efer & EFER_LMA)) {
            ctx->step_eflags_valid = FALSE;
            ctx->in_step = TRUE;
            uint32 jn = x86_jit_try_exec (ctx);
            ctx->in_step = FALSE;
            if (jn > 0) {
                ctx->insn_count += jn;
                if (jn > last_steps)
                    last_steps = jn;
                continue;
            }
        }

        ctx->in_step = TRUE;
        t_stat st;
        if ((ctx->efer & EFER_LMA) && ctx->segc[SEG_CS].l) {
            if (ctx->rip == 0ULL && ctx->eip != 0u)
                x86_lm_sync_from_32 (ctx);
            st = x86_lm_step (ctx);
        } else {
            st = x86_step (ctx);
        }
        ctx->in_step = FALSE;
        ctx->insn_count++;
        if (x86_acpi_poweroff_requested ()) {
            reason = STOP_POWEROFF;
            break;
        }
        if (st == STOP_INVOP && (cpu_dev.dctrl & DBG_CPU_EXC)) {
            uint32 lin = seg_addr (ctx, SEG_CS, ctx->step_eip);
            uint8 b[8] = {0};
            for (uint32 k = 0; k < 8u; k++) {
                uint32 pa = lin + k;
                if (lin_to_phys (ctx, lin + k, FALSE, &pa))
                    b[k] = x86_cpu_phys_rd8 (ctx, pa);
            }
            sim_debug (DBG_CPU_EXC, &cpu_dev,
                       "STOP_INVOP CS=%04X(base=%08X):EIP=%08X CR0=%08X CR3=%08X "
                       "bytes=%02X %02X %02X %02X %02X %02X %02X %02X\n",
                       ctx->seg[SEG_CS], ctx->segc[SEG_CS].base, ctx->step_eip,
                       ctx->cr0, ctx->cr3,
                       b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        }
        if (st != SCPE_OK && st != STOP_HALT) {
            reason = st;
            break;
        }
    }

    atomic_store_explicit (&x86_smp_stop, TRUE, memory_order_release);
    x86_cpu_wake (1u);
    if (ap_started)
        pthread_join (ap_thread, NULL);
    x86_io_stop_and_join ();
    x86_vga_check_close ();
    return reason;
}

t_stat x86_cpu_reset (DEVICE *dptr)
{
    (void)dptr;
    t_stat r = x86_chipset_init ();
    if (r != SCPE_OK)
        return r;
    atomic_store_explicit (&x86_reset_pending, FALSE, memory_order_release);
    /* Preserve live fault_jb buffers across guest-initiated warm resets so
     * sim_instr()'s setjmp() remains valid for post-reset faults. */
    jmp_buf saved_jb[X86_MAX_CPUS];
    for (uint32 i = 0; i < X86_MAX_CPUS; i++)
        memcpy (saved_jb[i], x86_cpus[i].fault_jb, sizeof (saved_jb[i]));
    memset (x86_cpus, 0, sizeof (x86_cpus));
    for (uint32 i = 0; i < X86_MAX_CPUS; i++) {
        X86_CPU_CTX *ctx = &x86_cpus[i];
        memcpy (ctx->fault_jb, saved_jb[i], sizeof (ctx->fault_jb));
        ctx->apic_id = i;
        x86_tlb_flush_all (ctx);
        ctx->tlb_rd  = x86_tlbs[i].rd;
        ctx->tlb_wr  = x86_tlbs[i].wr;
        ctx->seg_ovr = -1;
        ctx->active = (i == 0);
        ctx->seg[SEG_CS] = 0xFFFFu;
        ctx->eip = 0x0000u;
        ctx->eflags = 0x00000002u | FL_ID; /* CPUID supported */
        ctx->er[REG_DX] = (x86_sys.machine == X86_MACH_K8) ? 0x00000F58u : PPRO_CPUID_SIG;
        ctx->cr0 = 0x60000010u;            /* ET=1, NW=1, CD=1 (Intel P6 reset) */
        ctx->mxcsr = 0x1F80u;              /* SSE default MXCSR (all masked) */
        ctx->msr_pat = 0x0007040600070406ULL;
        ctx->dr[6] = 0xFFFF0FF0u;
        ctx->dr[7] = 0x00000400u;
        ctx->idtr.limit = 0x03FFu;
        ctx->msr_apic_base = (t_uint64)X86_LAPIC_BASE | (1u << 11) | ((i == 0) ? (1u << 8) : 0u);
        for (int s = 0; s < 6; s++) {
            ctx->segc[s].base   = (uint32)ctx->seg[s] << 4;
            ctx->segc[s].limit  = 0xFFFFu;
            ctx->segc[s].access = 0x93u;
            ctx->segc[s].db32   = FALSE;
        }
        fpu_reset (ctx);
    }
    x86_sys.a20_enabled = FALSE;
    x86_jit_flush ();
    x86_chipset_reset ();
    sim_brk_types = sim_brk_dflt = SWMASK ('E');
    return SCPE_OK;
}

t_stat x86_cpu_boot (int32 unitno, DEVICE *dptr)
{
    (void)unitno;
    return x86_cpu_reset (dptr);
}

static UNIT cpu_unit = { UDATA (NULL, UNIT_FIX, X86_MEM_DEFAULT) };

static REG cpu_reg[] = {
    { HRDATA (EAX,    x86_cpus[0].er[REG_AX], 32) },
    { HRDATA (EBX,    x86_cpus[0].er[REG_BX], 32) },
    { HRDATA (ECX,    x86_cpus[0].er[REG_CX], 32) },
    { HRDATA (EDX,    x86_cpus[0].er[REG_DX], 32) },
    { HRDATA (ESP,    x86_cpus[0].er[REG_SP], 32) },
    { HRDATA (EBP,    x86_cpus[0].er[REG_BP], 32) },
    { HRDATA (ESI,    x86_cpus[0].er[REG_SI], 32) },
    { HRDATA (EDI,    x86_cpus[0].er[REG_DI], 32) },
    { HRDATA (CS,     x86_cpus[0].seg[SEG_CS], 16) },
    { HRDATA (DS,     x86_cpus[0].seg[SEG_DS], 16) },
    { HRDATA (ES,     x86_cpus[0].seg[SEG_ES], 16) },
    { HRDATA (SS,     x86_cpus[0].seg[SEG_SS], 16) },
    { HRDATA (FS,     x86_cpus[0].seg[SEG_FS], 16) },
    { HRDATA (GS,     x86_cpus[0].seg[SEG_GS], 16) },
    { HRDATA (EIP,    x86_cpus[0].eip, 32) },
    { HRDATA (CSBASE, x86_cpus[0].segc[SEG_CS].base, 32) },
    { HRDATA (EFLAGS, x86_cpus[0].eflags, 32) },
    { HRDATA (CR0,    x86_cpus[0].cr0, 32) },
    { HRDATA (CR2,    x86_cpus[0].cr2, 32) },
    { HRDATA (CR3,    x86_cpus[0].cr3, 32) },
    { HRDATA (CR4,    x86_cpus[0].cr4, 32) },
    { HRDATA (APICID, x86_cpus[0].apic_id, 32) },
    { HRDATA (NCPUS,  x86_sys.ncpus, 32) },
    { HRDATA (FCW,    x86_cpus[0].fpu.fcw, 16) },
    { HRDATA (FSW,    x86_cpus[0].fpu.fsw, 16) },
    { HRDATA (FTW,    x86_cpus[0].fpu.ftw, 16) },
    { HRDATA (AP1_ACT, x86_cpus[1].active, 1) },
    { HRDATA (AP1_EAX, x86_cpus[1].er[REG_AX], 32) },
    { HRDATA (AP1_EBX, x86_cpus[1].er[REG_BX], 32) },
    { HRDATA (AP1_CS,  x86_cpus[1].seg[SEG_CS], 16) },
    { HRDATA (AP1_EIP, x86_cpus[1].eip, 32) },
    { NULL }
};

REG *sim_PC = &cpu_reg[14];     /* EIP */

static t_stat cpu_ex (t_value *vptr, t_addr addr, UNIT *uptr, int32 sw)
{
    uint32 pa = (uint32)addr;
    (void)uptr;
    /* EXAMINE -V: treat the address as a CPU0 linear address and walk the
     * current page tables (no fault side effects).  Lets the debugger dump
     * guest user stacks / code at a breakpoint without manual CR3 walks. */
    if ((sw & SWMASK ('V')) && !x86_lin_translate_nofault (&x86_cpus[0], (uint32)addr, &pa))
        return SCPE_NXM;
    *vptr = x86_phys_rd8 (pa);
    return SCPE_OK;
}

static t_stat cpu_dep (t_value val, t_addr addr, UNIT *uptr, int32 sw)
{
    (void)uptr;
    (void)sw;
    x86_phys_wr8 ((uint32)addr, (uint8)val);
    return SCPE_OK;
}

static t_stat x86_cpu_set_size (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 new_size = (uint32)val * 1024u * 1024u;
    t_stat r;
    (void)uptr;
    (void)cptr;
    (void)desc;
    r = x86_chipset_set_mem_size (new_size);
    if (r != SCPE_OK)
        return r;
    cpu_unit.capac = new_size;
    for (uint32 i = 0; i < X86_MAX_CPUS; i++)
        x86_tlb_flush_all (&x86_cpus[i]);
    x86_jit_flush ();
    return SCPE_OK;
}

static t_stat x86_fastboot_set (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    t_bool enable = (val != 0);
    x86_sys.nofastboot = enable ? FALSE : TRUE;
    x86_cmos_set_fastboot (enable);
    return SCPE_OK;
}

static t_stat x86_machine_set (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)desc;
    if (!cptr || !*cptr)
        return SCPE_ARG;
    if (MATCH_CMD (cptr, "PR440FX") == 0) {
        x86_sys.machine = X86_MACH_PR440FX;
        x86_chipset_reset ();
        return SCPE_OK;
    }
    if (MATCH_CMD (cptr, "K8") == 0) {
        x86_sys.machine = X86_MACH_K8;
        x86_chipset_reset ();
        return SCPE_OK;
    }
    return SCPE_ARG;
}

static t_stat x86_machine_show (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf (st, "MACHINE=%s", (x86_sys.machine == X86_MACH_K8) ? "K8" : "PR440FX");
    return SCPE_OK;
}

static t_stat x86_fastboot_show (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf (st, "%s", x86_sys.nofastboot ? "NOFASTBOOT" : "FASTBOOT");
    return SCPE_OK;
}

static MTAB cpu_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "MACHINE", "MACHINE", &x86_machine_set, &x86_machine_show, NULL, "Select machine profile: PR440FX (default) or K8" },
    { MTAB_XTD | MTAB_VDV, 1,   "JIT",      "JIT",       &x86_jit_set,      &x86_jit_show,      NULL, "Enable ARM64 basic-block JIT" },
    { MTAB_XTD | MTAB_VDV, 0,   NULL,       "NOJIT",     &x86_jit_set,      NULL,               NULL, "Disable ARM64 basic-block JIT" },
    { MTAB_XTD | MTAB_VDV, 1,   "FASTBOOT", "FASTBOOT",  &x86_fastboot_set, &x86_fastboot_show, NULL, "Skip POST RAM delay and <DEL> Setup prompt (default)" },
    { MTAB_XTD | MTAB_VDV, 0,   NULL,       "NOFASTBOOT",&x86_fastboot_set, NULL,               NULL, "Show POST RAM check and <DEL> Setup window" },
    { MTAB_XTD | MTAB_VDV, 64,  NULL,       "64M",       &x86_cpu_set_size, NULL,               NULL, "Set physical RAM to 64 MB" },
    { MTAB_XTD | MTAB_VDV, 128, NULL,       "128M",      &x86_cpu_set_size, NULL,               NULL, "Set physical RAM to 128 MB" },
    { MTAB_XTD | MTAB_VDV, 256, NULL,       "256M",      &x86_cpu_set_size, NULL,               NULL, "Set physical RAM to 256 MB" },
    { MTAB_XTD | MTAB_VDV, 512, NULL,       "512M",      &x86_cpu_set_size, NULL,               NULL, "Set physical RAM to 512 MB" },
    { 0 }
};

static const char *cpu_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Dual Intel Pentium Pro 200 (P6 Family 6 Model 1 Stepping 9, Intel 440FX/PIIX3)";
}

DEVICE cpu_dev = {
    "CPU", &cpu_unit, cpu_reg, cpu_mod,
    1, 16, 32, 1, 16, 8,
    &cpu_ex, &cpu_dep, &x86_cpu_reset,
    &x86_cpu_boot, NULL, NULL,
    NULL, DEV_DEBUG, 0, cpu_deb,
    NULL, NULL, NULL, NULL, NULL,
    &cpu_desc
};
