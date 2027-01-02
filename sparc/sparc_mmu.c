/* sparc_mmu.c: UltraSPARC-IIi MMU, 64-entry iTLB/dTLB, and ASI dispatch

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
     [US2I] UltraSPARC-IIi User's Manual (MMU, TLB, TSB, ASI 0x45..0x5F)
*/

#include "sparc_defs.h"
#include "sparc_jit.h"
#if SPARC_HOST_ARM64
#include <arm_neon.h>
#endif

#define TTE_VALID       (1ULL << 63)
#define TTE_SIZE_SHIFT  61
#define TTE_NFO         (1ULL << 60)
#define TTE_IE          (1ULL << 59)
#define TTE_PA_MASK     0x000001FFFFFFE000ULL /* PA[40:13] */
#define TTE_LOCK        (1ULL << 6)
#define TTE_PRIV        (1ULL << 2)
#define TTE_WRITE       (1ULL << 1)
#define TTE_GLOBAL      (1ULL << 0)

static t_uint64 bswap_val(t_uint64 val, uint32 size)
{
#if SPARC_HAS_BIT_BUILTINS
    switch (size) {
    case 2: return __builtin_bswap16((uint16)val);
    case 4: return __builtin_bswap32((uint32)val);
    case 8: return __builtin_bswap64(val);
    default: return val;
    }
#else
    switch (size) {
    case 2: return ((val & 0xFFu) << 8) | ((val >> 8) & 0xFFu);
    case 4: return ((val & 0xFFu) << 24) | ((val & 0xFF00u) << 8) |
                   ((val >> 8) & 0xFF00u) | ((val >> 24) & 0xFFu);
    case 8: return ((val & 0xFFULL) << 56) | ((val & 0xFF00ULL) << 40) |
                   ((val & 0xFF0000ULL) << 24) | ((val & 0xFF000000ULL) << 8) |
                   ((val >> 8) & 0xFF000000ULL) | ((val >> 24) & 0xFF0000ULL) |
                   ((val >> 40) & 0xFF00ULL) | ((val >> 56) & 0xFFULL);
    default: return val;
    }
#endif
}

static t_uint64 tte_page_mask(t_uint64 tte)
{
    uint32 sz = (uint32)((tte >> TTE_SIZE_SHIFT) & 3u);
    switch (sz) {
    case 0: return 0x1FFFULL;      /* 8 KB */
    case 1: return 0xFFFFULL;      /* 64 KB */
    case 2: return 0x7FFFFULL;     /* 512 KB */
    case 3: return 0x3FFFFFULL;    /* 4 MB */
    default: return 0x1FFFULL;
    }
}

static SIM_INLINE t_bool tte_is_4m(t_uint64 tte)
{
    return (((tte >> TTE_SIZE_SHIFT) & 3u) == 3u);
}

static void tlb_rebuild_super(const SPARC_TLB_ENTRY *tlb, int8 super_idx[4], uint8 *super_cnt)
{
    int i;
    uint8 cnt = 0;
    for (i = 0; i < SPARC_TLB_ENTRIES && cnt < 4u; i++) {
        if (tlb[i].valid && (tlb[i].data & TTE_VALID) && tte_is_4m(tlb[i].data))
            super_idx[cnt++] = (int8)i;
    }
    *super_cnt = cnt;
}

static int tlb_lookup(const SPARC_TLB_ENTRY *tlb, const int8 super_idx[4], uint8 super_cnt,
                      t_uint64 va, uint32 ctx)
{
    int i;
    uint32 s;
    uint32 ctx_m = ctx & 0x1FFFu;
    t_uint64 va_4m = va & ~0x3FFFFFULL;
    /* 4-entry 4 MB superpage mini-TLB fast check before 64-entry walk */
    for (s = 0; s < super_cnt; s++) {
        int idx = super_idx[s];
        t_uint64 td = tlb[idx].data;
        t_uint64 tg = tlb[idx].tag;
        if (((tg & ~0x3FFFFFULL) == va_4m) &&
            ((td & TTE_GLOBAL) || ((tg & 0x1FFFULL) == ctx_m)))
            return idx;
    }
    for (i = 0; i < SPARC_TLB_ENTRIES; i++) {
        t_uint64 tag, mask, va_tag;
        if (!tlb[i].valid || !(tlb[i].data & TTE_VALID))
            continue;
        tag = tlb[i].tag;
        if (!(tlb[i].data & TTE_GLOBAL) && ((tag & 0x1FFFULL) != ctx_m))
            continue;
        mask = tte_page_mask(tlb[i].data);
        va_tag = va & ~mask;
        if ((tag & ~mask) == va_tag)
            return i;
    }
    return -1;
}

static int tlb_insert(SPARC_TLB_ENTRY *tlb, uint32 *rr, t_uint64 tag, t_uint64 data,
                      t_uint64 *evict_tag, t_uint64 *evict_data)
{
    int i;
    /* Replace matching entry if present */
    t_uint64 mask = tte_page_mask(data);
    for (i = 0; i < SPARC_TLB_ENTRIES; i++) {
        if (tlb[i].valid &&
            ((tlb[i].tag & ~mask) == (tag & ~mask)) &&
            ((tlb[i].tag & 0x1FFFULL) == (tag & 0x1FFFULL))) {
            *evict_tag = tlb[i].tag;
            *evict_data = tlb[i].data;
            tlb[i].tag = tag;
            tlb[i].data = data;
            return (tte_page_mask(*evict_data) == SPARC_PAGE_MASK) ? 1 : 2;
        }
    }
    /* Otherwise find a free slot (no uTLB eviction required) */
    for (i = 0; i < SPARC_TLB_ENTRIES; i++) {
        if (!tlb[i].valid) {
            tlb[i].tag = tag;
            tlb[i].data = data;
            tlb[i].valid = 1;
            return 0;
        }
    }
    /* Round-robin replacement preserving TTE_LOCK entries */
    for (i = 0; i < SPARC_TLB_ENTRIES; i++) {
        uint32 slot = *rr % SPARC_TLB_ENTRIES;
        *rr = (*rr + 1u) % SPARC_TLB_ENTRIES;
        if (!(tlb[slot].data & TTE_LOCK)) {
            *evict_tag = tlb[slot].tag;
            *evict_data = tlb[slot].data;
            tlb[slot].tag = tag;
            tlb[slot].data = data;
            tlb[slot].valid = 1;
            return (tte_page_mask(*evict_data) == SPARC_PAGE_MASK) ? 1 : 2;
        }
    }
    i = (int)(*rr % SPARC_TLB_ENTRIES);
    *rr = (*rr + 1u) % SPARC_TLB_ENTRIES;
    *evict_tag = tlb[i].tag;
    *evict_data = tlb[i].data;
    tlb[i].tag = tag;
    tlb[i].data = data;
    tlb[i].valid = 1;
    return (tte_page_mask(*evict_data) == SPARC_PAGE_MASK) ? 1 : 2;
}

static int tlb_demap(SPARC_TLB_ENTRY *tlb, const SPARC_MMU_REGS *regs, t_uint64 va,
                     t_uint64 *evict_va)
{
    uint32 type = (uint32)((va >> 6) & 3u);
    uint32 ctx_sel = (uint32)((va >> 4) & 3u);
    uint32 ctx = (ctx_sel == 0) ? (uint32)regs->primary_ctx :
                 (ctx_sel == 1) ? (uint32)regs->secondary_ctx : 0u;
    t_uint64 page_va = va & ~0x1FFFULL;
    int i;
    int evicted = 0;
    t_bool need_full = FALSE;

    for (i = 0; i < SPARC_TLB_ENTRIES; i++) {
        if (!tlb[i].valid)
            continue;
        if (type == 2) {
            /* Demap All (non-locked, or all for simplicity) */
            if (!(tlb[i].data & (1ULL << 6))) {
                tlb[i].valid = 0;
                need_full = TRUE;
            }
        } else if (type == 1) {
            /* Demap Context */
            if ((tlb[i].tag & 0x1FFFULL) == (ctx & 0x1FFFu) && !(tlb[i].data & TTE_GLOBAL)) {
                tlb[i].valid = 0;
                need_full = TRUE;
            }
        } else {
            /* Demap Page */
            t_uint64 mask = tte_page_mask(tlb[i].data);
            if ((tlb[i].tag & ~mask) == (page_va & ~mask)) {
                if ((tlb[i].data & TTE_GLOBAL) || ((tlb[i].tag & 0x1FFFULL) == (ctx & 0x1FFFu))) {
                    tlb[i].valid = 0;
                    if (mask != SPARC_PAGE_MASK)
                        need_full = TRUE;
                    else
                        evicted++;
                }
            }
        }
    }
    if (need_full || evicted > 1)
        return 2;
    if (evicted == 1) {
        *evict_va = page_va;
        return 1;
    }
    return 0;
}

static t_uint64 compute_tsb_ptr(const SPARC_MMU_REGS *regs, t_uint64 va, t_bool is_64k)
{
    t_uint64 tsb = regs->tsb;
    uint32 sz = (uint32)(tsb & 7u);
    t_uint64 base = tsb & ~0x1FFFULL;
    uint32 shift = is_64k ? 16u : 13u;
    t_uint64 mask = ((512ULL << sz) - 1ULL);
    t_uint64 idx = (va >> shift) & mask;
    t_uint64 ptr = base + (idx << 4);
    if (is_64k && (tsb & 0x1000ULL))
        ptr |= (8192ULL << sz);
    return ptr;
}

static void record_mmu_fault(SPARC_MMU_REGS *regs, t_uint64 va, uint32 ctx, uint32 ct, uint32 asi, uint32 ft, t_bool write, t_bool priv)
{
    regs->tag_access = (va & ~0x1FFFULL) | (ctx & 0x1FFFu);
    regs->tag_target = ((t_uint64)(ctx & 0x1FFFu) << 48) | ((va >> 22) & 0x3FFFFFFFFFFULL);
    regs->sfar = va;
    regs->sfsr = ((regs->sfsr & 1u) ? 2ULL : 0ULL) | /* OW */
                 ((t_uint64)(asi & 0xFFu) << 16) |
                 ((t_uint64)(ft & 0x7Fu) << 7) |
                 ((t_uint64)(ct & 3u) << 4) |
                 (priv ? (1ULL << 3) : 0ULL) |
                 (write ? (1ULL << 2) : 0ULL) |
                 1ULL; /* FV */
}

/* [US2I] Sec. 6.10.2: Record D-SFAR/D-SFSR and raise alignment trap. */
void sparc_mem_align_trap(SPARC_CPU *cpu, t_uint64 va, uint32 asi, t_bool write, uint32 tt)
{
    uint32 ctx;
    uint32 ct;
    t_bool eff_priv = (cpu->pstate & PSTATE_PRIV) != 0;

    switch (asi) {
    case ASI_N:
    case ASI_NL:
        ctx = 0u; ct = 2u; eff_priv = TRUE; break;
    case ASI_AIUP:
    case ASI_AIUPL:
    case ASI_BLK_AIUP:
    case ASI_BLK_AIUP_L:
        ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; eff_priv = FALSE; break;
    case ASI_AIUS:
    case ASI_AIUSL:
    case ASI_BLK_AIUS:
    case ASI_BLK_AIUS_L:
        ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; eff_priv = FALSE; break;
    case ASI_S:
    case ASI_SL:
    case ASI_SNF:
    case ASI_SNFL:
    case ASI_BLK_S:
    case ASI_BLK_COMMIT_S:
    case ASI_BLK_SL:
        ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; break;
    default:
        if (cpu->tl > 0) { ctx = 0u; ct = 2u; }
        else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; }
        break;
    }
    record_mmu_fault(&cpu->dmmu, va, ctx, ct, asi, 0u, write, eff_priv);
    sparc_trap(cpu, tt);
}

t_bool sparc_immu_translate(SPARC_CPU *cpu, t_uint64 va, t_uint64 *pa)
{
    uint32 ctx;
    uint32 ct = (cpu->tl > 0) ? 2u : 0u;
    int idx;

    if ((cpu->pstate & PSTATE_RED) || !(cpu->lsu_ctrl & LSU_IM)) {
        *pa = va & 0x1FFFFFFFFFFULL;
        return TRUE;
    }

    ctx = (cpu->tl > 0) ? 0u : (uint32)(cpu->immu.primary_ctx & 0x1FFFu);
    idx = tlb_lookup(cpu->itlb, cpu->isuper_idx, cpu->isuper_cnt, va, ctx);
    if (idx < 0) {
        record_mmu_fault(&cpu->immu, va, ctx, ct, 0u, 0u, FALSE, (cpu->pstate & PSTATE_PRIV) != 0);
        sparc_trap(cpu, TT_FAST_IMMU_MISS);
        return FALSE;
    }

    if ((cpu->itlb[idx].data & TTE_PRIV) && !(cpu->pstate & PSTATE_PRIV)) {
        record_mmu_fault(&cpu->immu, va, ctx, ct, 0u, 0x01u, FALSE, FALSE);
        sparc_trap(cpu, TT_IAEX);
        return FALSE;
    }

    {
        t_uint64 mask = tte_page_mask(cpu->itlb[idx].data);
        *pa = (cpu->itlb[idx].data & TTE_PA_MASK & ~mask) | (va & mask);
    }
    return TRUE;
}

t_bool sparc_dmmu_translate(SPARC_CPU *cpu, t_uint64 va, uint32 asi, t_bool write, t_bool *le, t_bool *nofault, t_uint64 *pa)
{
    uint32 ctx = 0;
    uint32 ct = 0;
    t_bool eff_priv = (cpu->pstate & PSTATE_PRIV) != 0;
    int idx;

    *le = (cpu->pstate & PSTATE_CLE) != 0;
    *nofault = FALSE;

    /* [SPARCV9] Sec. 6.3.1.3: Restricted ASIs 0x00..0x7F require PSTATE.PRIV=1. */
    if (asi < 0x80u && !eff_priv) {
        sparc_trap(cpu, TT_PRIV_ACT);
        return FALSE;
    }

    switch (asi) {
    case ASI_PHYS_USE_EC:
    case ASI_PHYS_BYPASS_EC_E:
        *pa = va & 0x1FFFFFFFFFFULL;
        *le = FALSE;
        return TRUE;
    case ASI_PHYS_USE_EC_L:
    case ASI_PHYS_BYPASS_EC_E_L:
        *pa = va & 0x1FFFFFFFFFFULL;
        *le = TRUE;
        return TRUE;
    case ASI_N:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = 0; ct = 2u; eff_priv = TRUE; break;
    case ASI_NL:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = 0; ct = 2u; eff_priv = TRUE; *le = TRUE; break;
    case ASI_AIUP:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; eff_priv = FALSE; break;
    case ASI_AIUPL:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; eff_priv = FALSE; *le = TRUE; break;
    case ASI_AIUS:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; eff_priv = FALSE; break;
    case ASI_AIUSL:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; eff_priv = FALSE; *le = TRUE; break;
    case ASI_P:      if (cpu->tl > 0) { ctx = 0u; ct = 2u; } else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; } break;
    case ASI_PL:     if (cpu->tl > 0) { ctx = 0u; ct = 2u; } else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; } *le = TRUE; break;
    case ASI_S:      ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; break;
    case ASI_SL:     ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; *le = TRUE; break;
    case ASI_PNF:    if (cpu->tl > 0) { ctx = 0u; ct = 2u; } else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; } *nofault = TRUE; break;
    case ASI_PNFL:   if (cpu->tl > 0) { ctx = 0u; ct = 2u; } else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; } *nofault = TRUE; *le = TRUE; break;
    case ASI_SNF:    ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; *nofault = TRUE; break;
    case ASI_SNFL:   ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; *nofault = TRUE; *le = TRUE; break;
    case ASI_BLK_P:
    case ASI_BLK_COMMIT_P:
        if (cpu->tl > 0) { ctx = 0u; ct = 2u; } else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; } break;
    case ASI_BLK_S:
    case ASI_BLK_COMMIT_S:
        ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; break;
    case ASI_BLK_AIUP:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; eff_priv = FALSE; break;
    case ASI_BLK_AIUS:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; eff_priv = FALSE; break;
    case ASI_BLK_AIUP_L:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; eff_priv = FALSE; *le = TRUE; break;
    case ASI_BLK_AIUS_L:
        if (!eff_priv) { sparc_trap(cpu, TT_PRIV_ACT); return FALSE; }
        ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; eff_priv = FALSE; *le = TRUE; break;
    case ASI_BLK_PL: if (cpu->tl > 0) { ctx = 0u; ct = 2u; } else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; } *le = TRUE; break;
    case ASI_BLK_SL: ctx = (uint32)cpu->dmmu.secondary_ctx; ct = 1u; *le = TRUE; break;
    default:
        if (cpu->tl > 0) { ctx = 0u; ct = 2u; } else { ctx = (uint32)cpu->dmmu.primary_ctx; ct = 0u; }
        break;
    }

    if ((cpu->pstate & PSTATE_RED) || !(cpu->lsu_ctrl & LSU_DM)) {
        *pa = va & 0x1FFFFFFFFFFULL;
        return TRUE;
    }

    idx = tlb_lookup(cpu->dtlb, cpu->dsuper_idx, cpu->dsuper_cnt, va, ctx & 0x1FFFu);
    if (idx < 0) {
        /*
         * Per [US2I] Ch. 6, non-faulting loads (ASI_PNF/PNFL/SNF/SNFL) still
         * take TT_FAST_DMMU_MISS on a DTLB miss so the OS can refill the TLB
         * for valid mapped pages (e.g. glibc sparc64 strcmp/strlen using
         * ldxa [%o0] ASI_PNF on .dynstr). Clear *nofault so sparc_asi_load()
         * does not overwrite rd before the trap handler retries the load.
         */
        *nofault = FALSE;
        record_mmu_fault(&cpu->dmmu, va, ctx, ct, asi, 0u, write, eff_priv);
        sparc_trap(cpu, TT_FAST_DMMU_MISS);
        return FALSE;
    }

    {
        t_uint64 tte = cpu->dtlb[idx].data;
        if ((tte & TTE_PRIV) && !eff_priv) {
            if (*nofault)
                return FALSE;
            record_mmu_fault(&cpu->dmmu, va, ctx, ct, asi, 0x01u, write, FALSE);
            sparc_trap(cpu, TT_DAEX);
            return FALSE;
        }
        /*
         * Check write protection (TT_FAST_DMMU_PROT, 0x6C, PSTATE_MG) before
         * TTE_NFO (TT_DAEX, 0x30, PSTATE_AG) [US2I Ch. 6]. OpenBSD 8.0
         * data_miss inserts a synthetic V=1|NFO=1|W=0 TTE (0x9000000000000000)
         * for unmapped pages so retried stores (including window spills) enter
         * dmmu_prot -> winfix -> winfault in PSTATE_MG, preserving AG %g6
         * (the kernel stack pointer) across winfault's curpcbpa load before
         * wrpr %g0, 5, %pstate; mov %g6, %sp; done. Taking TT_DAEX here
         * clobbers AG %g6 with curpcbpa and panics OpenBSD on user stack growth.
         */
        if (write && !(tte & TTE_WRITE)) {
            record_mmu_fault(&cpu->dmmu, va, ctx, ct, asi, 0x00u, TRUE, eff_priv);
            sparc_trap(cpu, TT_FAST_DMMU_PROT);
            return FALSE;
        }
        if ((tte & TTE_NFO) && !*nofault) {
            record_mmu_fault(&cpu->dmmu, va, ctx, ct, asi, 0x10u, write, eff_priv);
            sparc_trap(cpu, TT_DAEX);
            return FALSE;
        }
        if (tte & TTE_IE)
            *le = !*le;
        {
            t_uint64 mask = tte_page_mask(tte);
            *pa = (tte & TTE_PA_MASK & ~mask) | (va & mask);
        }
    }
    return TRUE;
}

static t_uint64 mmu_reg_read(const SPARC_MMU_REGS *regs, t_uint64 va)
{
    switch (va & 0xFFULL) {
    case 0x00: return regs->tag_target;
    case 0x08: return regs->primary_ctx;
    case 0x10: return regs->secondary_ctx;
    case 0x18: return regs->sfsr;
    case 0x20: return regs->sfar;
    case 0x28: return regs->tsb;
    case 0x30: return regs->tag_access;
    case 0x38: return regs->va_watch;
    case 0x40: return regs->pa_watch;
    default:   return 0;
    }
}

static void mmu_reg_write(SPARC_CPU *cpu, SPARC_MMU_REGS *regs, t_uint64 va, t_uint64 val)
{
    switch (va & 0xFFULL) {
    case 0x08:
        /* UltraSPARC-IIi Primary Context Register is shared between I-MMU and D-MMU [US2I] */
        cpu->immu.primary_ctx = val & 0x1FFFULL;
        cpu->dmmu.primary_ctx = val & 0x1FFFULL;
        sparc_ifetch_invalidate(cpu);
        break;
    case 0x10:
        cpu->immu.secondary_ctx = val & 0x1FFFULL;
        cpu->dmmu.secondary_ctx = val & 0x1FFFULL;
        sparc_ifetch_invalidate(cpu);
        break;
    case 0x18: regs->sfsr = val; break;
    case 0x28: regs->tsb = val; break;
    case 0x30: regs->tag_access = val; break;
    case 0x38: regs->va_watch = val; break;
    case 0x40: regs->pa_watch = val; break;
    default:   break;
    }
}

void sparc_utlb_invalidate_i(SPARC_CPU *cpu)
{
    cpu->ifetch_page.valid = 0;
    cpu->utlb_igen++;
    if (cpu->utlb_igen == 0u) {
        memset(cpu->utlb_ifetch, 0, sizeof(cpu->utlb_ifetch));
        cpu->utlb_igen = 1u;
    }
}

void sparc_utlb_invalidate_d(SPARC_CPU *cpu)
{
    cpu->utlb_dgen++;
    if (cpu->utlb_dgen == 0u) {
        memset(cpu->utlb_read, 0, sizeof(cpu->utlb_read));
        memset(cpu->utlb_write, 0, sizeof(cpu->utlb_write));
        cpu->utlb_dgen = 1u;
    }
}

void sparc_utlb_invalidate(SPARC_CPU *cpu)
{
    sparc_utlb_invalidate_i(cpu);
    sparc_utlb_invalidate_d(cpu);
}

static SIM_INLINE void utlb_evict_va_i(SPARC_CPU *cpu, t_uint64 va)
{
    t_uint64 vpage = va & ~SPARC_PAGE_MASK;
    uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_I_MASK);
    if (cpu->ifetch_page.valid && cpu->ifetch_page.vpage_base == vpage)
        cpu->ifetch_page.valid = 0;
    if (cpu->utlb_ifetch[uidx].vpn_tag == vpage)
        cpu->utlb_ifetch[uidx].gen = 0u;
}

static SIM_INLINE void utlb_evict_va_d(SPARC_CPU *cpu, t_uint64 va)
{
    t_uint64 vpage = va & ~SPARC_PAGE_MASK;
    uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_D_MASK);
    if (cpu->utlb_read[uidx].vpn_tag == vpage)
        cpu->utlb_read[uidx].gen = 0u;
    if (cpu->utlb_write[uidx].vpn_tag == vpage)
        cpu->utlb_write[uidx].gen = 0u;
}

/*
 * Alias-safe write-TLB SMC exclusion: evict EVERY utlb_write slot backed by
 * physical page `ppage` (catching ASI_N/ASI_P and RX+RW virtual aliases).
 * Called only on jit_code_bitmap 0 -> 1 transitions.
 */
void sparc_utlb_evict_write_phys(SPARC_CPU *cpu, t_uint64 ppage)
{
    uint32 i;
    ppage &= ~SPARC_PAGE_MASK;
    for (i = 0; i < SPARC_UTLB_D_SIZE; i++) {
        if (cpu->utlb_write[i].gen != 0u && cpu->utlb_write[i].phys_page == ppage)
            cpu->utlb_write[i].gen = 0u;
    }
}

void sparc_ifetch_invalidate(SPARC_CPU *cpu)
{
    cpu->ifetch_page.valid = 0;
}

uint16 sparc_immu_ctx_key(const SPARC_CPU *cpu)
{
    uint32 bypass = ((cpu->pstate & PSTATE_RED) || !(cpu->lsu_ctrl & LSU_IM)) ? 1u : 0u;
    uint32 priv = (cpu->pstate & PSTATE_PRIV) ? 1u : 0u;
    uint32 ctx = bypass ? 0u : ((cpu->tl > 0) ? 0u : (uint32)(cpu->immu.primary_ctx & 0x1FFFu));
    return (uint16)(ctx | (priv << 13) | (bypass << 14));
}

static SIM_INLINE uint16 sparc_dmmu_ctx_key(const SPARC_CPU *cpu, uint32 ctx, t_bool cle)
{
    uint32 bypass = ((cpu->pstate & PSTATE_RED) || !(cpu->lsu_ctrl & LSU_DM)) ? 1u : 0u;
    uint32 priv = (cpu->pstate & PSTATE_PRIV) ? 1u : 0u;
    uint32 eff_ctx = bypass ? 0u : (ctx & 0x1FFFu);
    return (uint16)(eff_ctx | (priv << 13) | (bypass << 14) | ((cle ? 1u : 0u) << 15));
}

t_bool sparc_ifetch_fast(SPARC_CPU *cpu, t_uint64 va, uint32 *insn_out)
{
    uint16 key = sparc_immu_ctx_key(cpu);
    t_uint64 vpage = va & ~SPARC_PAGE_MASK;
    uint32 off = (uint32)(va & SPARC_PAGE_MASK);

#if SPARC_FAST_TLB
    if (cpu->ifetch_page.valid &&
        cpu->ifetch_page.gen == cpu->utlb_igen &&
        cpu->ifetch_page.ctx_key == key &&
        cpu->ifetch_page.vpage_base == vpage) {
        *insn_out = (uint32)sparc_ram_load_be(cpu->ifetch_page.host_page + off, 4);
        return TRUE;
    }
    {
        uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_I_MASK);
        const SPARC_UTLB_ENTRY *u = &cpu->utlb_ifetch[uidx];
        if (u->gen == cpu->utlb_igen && u->ctx_key == key && u->vpn_tag == vpage && u->host_page != NULL) {
            cpu->ifetch_page.vpage_base = vpage;
            cpu->ifetch_page.ppage_base = u->phys_page;
            cpu->ifetch_page.host_page = u->host_page;
            cpu->ifetch_page.gen = cpu->utlb_igen;
            cpu->ifetch_page.ctx_key = key;
            cpu->ifetch_page.valid = 1;
            *insn_out = (uint32)sparc_ram_load_be(u->host_page + off, 4);
            return TRUE;
        }
    }
#endif

    {
        t_uint64 pa = 0;
        t_uint64 ppage;
        const uint8 *hp;
        if (!sparc_immu_translate(cpu, va, &pa))
            return FALSE;
        ppage = pa & ~SPARC_PAGE_MASK;
        hp = sparc_phys_host_ptr(ppage);
        if (hp != NULL) {
#if SPARC_FAST_TLB
            uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_I_MASK);
            SPARC_UTLB_ENTRY *u = &cpu->utlb_ifetch[uidx];
            u->vpn_tag = vpage;
            u->host_page = (uint8 *)(uintptr_t)hp;
            u->phys_page = ppage;
            u->gen = cpu->utlb_igen;
            u->ctx_key = key;
            u->flags = 0;
            cpu->ifetch_page.vpage_base = vpage;
            cpu->ifetch_page.ppage_base = ppage;
            cpu->ifetch_page.host_page = hp;
            cpu->ifetch_page.gen = cpu->utlb_igen;
            cpu->ifetch_page.ctx_key = key;
            cpu->ifetch_page.valid = 1;
#endif
            *insn_out = (uint32)sparc_ram_load_be(hp + off, 4);
            return TRUE;
        }
        {
            t_uint64 insn64 = 0;
            if (!sparc_phys_read(pa, 4, &insn64)) {
                sparc_trap(cpu, TT_IAEX);
                return FALSE;
            }
            *insn_out = (uint32)insn64;
            return TRUE;
        }
    }
}

t_bool sparc_asi_load(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 size, t_uint64 *val)
{
    t_uint64 pa = 0;
    t_bool le = FALSE, nofault = FALSE;

    /* [SPARCV9] Sec. 6.3.1.3: Restricted ASIs 0x00..0x7F require PSTATE.PRIV=1. */
    if (asi < 0x80u && !(cpu->pstate & PSTATE_PRIV)) {
        sparc_trap(cpu, TT_PRIV_ACT);
        return FALSE;
    }

    switch (asi) {
    case ASI_LSU_CONTROL_REG:
        *val = cpu->lsu_ctrl;
        return TRUE;
    case ASI_INTR_DISPATCH_STATUS:
        if (sparc_smp_active) sparc_intr_lock();
        *val = cpu->intr_dispatch_status;
        if (sparc_smp_active) sparc_intr_unlock();
        return TRUE;
    case ASI_INTR_RECEIVE:
        if (sparc_smp_active) sparc_intr_lock();
        *val = cpu->intr_rx_reg;
        if (sparc_smp_active) sparc_intr_unlock();
        return TRUE;
    case ASI_UPA_CONFIG_REG:
        /* [US12] Return calling CPU's UPA_MID in bits [21:17]. */
        *val = (cpu->upa_config & ~0x003E0000ULL) | ((t_uint64)(cpu->upa_mid & 0x1Fu) << 17);
        return TRUE;
    case ASI_ESTATE_ERR_EN:
        *val = cpu->estate_err_en;
        return TRUE;
    case ASI_AFSR:
        *val = cpu->afsr;
        return TRUE;
    case ASI_AFAR:
        *val = cpu->afar;
        return TRUE;
    case ASI_INTR_R:
        if (sparc_smp_active) sparc_intr_lock();
        if (va == 0x40) *val = cpu->intr_data[0];
        else if (va == 0x50) *val = cpu->intr_data[1];
        else if (va == 0x60) *val = cpu->intr_data[2];
        else *val = 0;
        if (sparc_smp_active) sparc_intr_unlock();
        return TRUE;
    case ASI_IMMU:
        *val = mmu_reg_read(&cpu->immu, va);
        return TRUE;
    case ASI_IMMU_TSB_8KB_PTR:
        *val = compute_tsb_ptr(&cpu->immu, cpu->immu.tag_access, FALSE);
        return TRUE;
    case ASI_IMMU_TSB_64KB_PTR:
        *val = compute_tsb_ptr(&cpu->immu, cpu->immu.tag_access, TRUE);
        return TRUE;
    case ASI_ITLB_DATA_ACCESS: {
        uint32 idx = (uint32)((va >> 3) & (SPARC_TLB_ENTRIES - 1));
        *val = cpu->itlb[idx].data;
        return TRUE;
    }
    case ASI_ITLB_TAG_READ: {
        uint32 idx = (uint32)((va >> 3) & (SPARC_TLB_ENTRIES - 1));
        *val = cpu->itlb[idx].tag;
        return TRUE;
    }
    case ASI_DMMU:
        *val = mmu_reg_read(&cpu->dmmu, va);
        return TRUE;
    case ASI_DMMU_TSB_8KB_PTR:
        *val = compute_tsb_ptr(&cpu->dmmu, cpu->dmmu.tag_access, FALSE);
        return TRUE;
    case ASI_DMMU_TSB_64KB_PTR:
        *val = compute_tsb_ptr(&cpu->dmmu, cpu->dmmu.tag_access, TRUE);
        return TRUE;
    case ASI_DMMU_TSB_DIRECT_PTR:
        *val = compute_tsb_ptr(&cpu->dmmu, cpu->dmmu.tag_access, FALSE);
        return TRUE;
    case ASI_DTLB_DATA_ACCESS: {
        uint32 idx = (uint32)((va >> 3) & (SPARC_TLB_ENTRIES - 1));
        *val = cpu->dtlb[idx].data;
        return TRUE;
    }
    case ASI_DTLB_TAG_READ: {
        uint32 idx = (uint32)((va >> 3) & (SPARC_TLB_ENTRIES - 1));
        *val = cpu->dtlb[idx].tag;
        return TRUE;
    }
    case ASI_DCACHE_DATA:
    case ASI_DCACHE_TAG:
    case ASI_ECACHE_TAG_DATA:
    case ASI_ICACHE_INSTR:
    case ASI_ICACHE_TAG:
    case ASI_ICACHE_PRE_DECODE:
    case ASI_ICACHE_NEXT_FIELD:
    case ASI_ECACHE_R:
    case ASI_ECACHE_W:
        *val = 0;
        return TRUE;
    default:
        break;
    }

    /* [SPARCV9] Sec. 6.3.1.1: Natural alignment check for non-register ASIs. */
    if (size > 1u && (va & (t_uint64)(size - 1u)) != 0ULL) {
        sparc_mem_align_trap(cpu, va, asi, FALSE, TT_MEM_ALIGN);
        return FALSE;
    }

#if SPARC_FAST_TLB
    if (asi == ASI_P || asi == ASI_N || asi == ASI_S) {
        uint32 ctx = (asi == ASI_S) ? (uint32)(cpu->dmmu.secondary_ctx & 0x1FFFu)
                   : (asi == ASI_N || cpu->tl > 0) ? 0u
                   : (uint32)(cpu->dmmu.primary_ctx & 0x1FFFu);
        t_bool cle = (cpu->pstate & PSTATE_CLE) != 0;
        uint16 key = sparc_dmmu_ctx_key(cpu, ctx, cle);
        t_uint64 vpage = va & ~SPARC_PAGE_MASK;
        uint32 off = (uint32)(va & SPARC_PAGE_MASK);
        uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_D_MASK);
        const SPARC_UTLB_ENTRY *u = &cpu->utlb_read[uidx];
        uint32 dgen = sparc_smp_active ? __atomic_load_n(&cpu->utlb_dgen, __ATOMIC_ACQUIRE) : cpu->utlb_dgen;
        if (u->gen == dgen && u->ctx_key == key && u->vpn_tag == vpage &&
            u->host_page != NULL && off + size <= SPARC_PAGE_SIZE) {
            t_uint64 v;
            if (sparc_smp_active) {
                switch (size) {
                case 1: v = __atomic_load_n((const uint8 *)(u->host_page + off), __ATOMIC_ACQUIRE); break;
                case 2: { uint16 t = __atomic_load_n((const uint16 *)(u->host_page + off), __ATOMIC_ACQUIRE);
                          v = SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap16(t) : t; break; }
                case 4: { uint32 t = __atomic_load_n((const uint32 *)(u->host_page + off), __ATOMIC_ACQUIRE);
                          v = SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap32(t) : t; break; }
                case 8: { t_uint64 t = __atomic_load_n((const t_uint64 *)(u->host_page + off), __ATOMIC_ACQUIRE);
                          v = SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap64(t) : t; break; }
                default: v = 0; break;
                }
            } else {
                v = sparc_ram_load_be(u->host_page + off, size);
            }
            if ((u->flags & 1u) && size > 1)
                v = bswap_val(v, size);
            *val = v;
            return TRUE;
        }
    }
#endif

    if (!sparc_dmmu_translate(cpu, va, asi, FALSE, &le, &nofault, &pa)) {
        if (nofault) {
            *val = 0;
            return TRUE;
        }
        return FALSE;
    }
    if (!sparc_phys_read(pa, size, val)) {
        if (nofault) {
            *val = 0;
            return TRUE;
        }
        sparc_trap(cpu, TT_DAEX);
        return FALSE;
    }
#if SPARC_FAST_TLB
    if ((asi == ASI_P || asi == ASI_N || asi == ASI_S) && !nofault && pa + size <= sparc_mem_size &&
        (pa & SPARC_PAGE_MASK) + size <= SPARC_PAGE_SIZE) {
        uint32 ctx = (asi == ASI_S) ? (uint32)(cpu->dmmu.secondary_ctx & 0x1FFFu)
                   : (asi == ASI_N || cpu->tl > 0) ? 0u
                   : (uint32)(cpu->dmmu.primary_ctx & 0x1FFFu);
        t_bool cle = (cpu->pstate & PSTATE_CLE) != 0;
        uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_D_MASK);
        SPARC_UTLB_ENTRY *u = &cpu->utlb_read[uidx];
        u->vpn_tag = va & ~SPARC_PAGE_MASK;
        u->phys_page = pa & ~SPARC_PAGE_MASK;
        u->host_page = sparc_mem + u->phys_page;
        u->gen = cpu->utlb_dgen;
        u->ctx_key = sparc_dmmu_ctx_key(cpu, ctx, cle);
        u->flags = le ? 1u : 0u;
    }
#endif
    if (le && size > 1)
        *val = bswap_val(*val, size);
    return TRUE;
}

t_bool sparc_asi_store(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 size, t_uint64 val)
{
    t_uint64 pa = 0;
    t_bool le = FALSE, nofault = FALSE;

    /* [SPARCV9] Sec. 6.3.1.3: Restricted ASIs 0x00..0x7F require PSTATE.PRIV=1. */
    if (asi < 0x80u && !(cpu->pstate & PSTATE_PRIV)) {
        sparc_trap(cpu, TT_PRIV_ACT);
        return FALSE;
    }

    switch (asi) {
    case ASI_LSU_CONTROL_REG:
        cpu->lsu_ctrl = val;
        sparc_utlb_invalidate(cpu);
        return TRUE;
    case ASI_INTR_RECEIVE:
        if (sparc_smp_active) sparc_intr_lock();
        cpu->intr_rx_reg = val;
        __atomic_store_n(&cpu->irq_dirty, 1u, __ATOMIC_RELEASE);
        if (sparc_smp_active) sparc_intr_unlock();
        return TRUE;
    case ASI_INTR_W: {
        /* [US12] §7.3.1: Mondo data regs at 0x40/0x50/0x60; dispatch at 0x70. */
        t_uint64 off = va & 0xFFULL;
        if (off == 0x40ULL) {
            cpu->xcall_buf[0] = val;
        } else if (off == 0x50ULL) {
            cpu->xcall_buf[1] = val;
        } else if (off == 0x60ULL) {
            cpu->xcall_buf[2] = val;
        } else if (off == 0x70ULL) {
            uint32 mid = (uint32)((va >> 14) & 0x1Fu);
            t_bool do_wake = FALSE;
            sparc_intr_lock();
            if (mid < sparc_ncpus && sparc_vcpu_is_online(mid)) {
                SPARC_CPU *target = &sparc_cpus[mid];
                if (target->intr_rx_reg & (1ULL << 5)) {
                    /* Target mailbox BUSY: return NACK (bit 1) so sender retries. */
                    cpu->intr_dispatch_status = (1ULL << 1);
                } else {
                    target->intr_data[0] = cpu->xcall_buf[0];
                    target->intr_data[1] = cpu->xcall_buf[1];
                    target->intr_data[2] = cpu->xcall_buf[2];
                    target->intr_rx_reg |= (1ULL << 5);
                    __atomic_store_n(&target->irq_dirty, 1u, __ATOMIC_RELEASE);
                    cpu->intr_dispatch_status = 0ULL;
                    do_wake = TRUE;
                }
            } else if (sparc_ncpus > 1u) {
                /* Target offline/invalid: return NACK (bit 1). */
                cpu->intr_dispatch_status = (1ULL << 1);
            } else {
                cpu->intr_dispatch_status = 0ULL;
            }
            sparc_intr_unlock();
            if (do_wake)
                sparc_vcpu_wake(&sparc_cpus[mid]);
        }
        return TRUE;
    }
    case ASI_UPA_CONFIG_REG:
        /* [US12] Preserve read-only UPA_MID bits [21:17]. */
        cpu->upa_config = (val & ~0x003E0000ULL) | ((t_uint64)(cpu->upa_mid & 0x1Fu) << 17);
        return TRUE;
    case ASI_ESTATE_ERR_EN:
        cpu->estate_err_en = val;
        return TRUE;
    case ASI_AFSR:
        cpu->afsr &= ~val;
        return TRUE;
    case ASI_IMMU:
        mmu_reg_write(cpu, &cpu->immu, va, val);
        return TRUE;
    case ASI_ITLB_DATA_IN: {
        t_uint64 etag = 0, edata = 0;
        int rc = tlb_insert(cpu->itlb, &cpu->itlb_rr, cpu->immu.tag_access, val, &etag, &edata);
        if (tte_is_4m(val) || (rc != 0 && tte_is_4m(edata)))
            tlb_rebuild_super(cpu->itlb, cpu->isuper_idx, &cpu->isuper_cnt);
        if (rc == 1) utlb_evict_va_i(cpu, etag);
        else if (rc == 2) sparc_utlb_invalidate_i(cpu);
        return TRUE;
    }
    case ASI_ITLB_DATA_ACCESS: {
        uint32 idx = (uint32)((va >> 3) & (SPARC_TLB_ENTRIES - 1));
        uint8 was_valid = cpu->itlb[idx].valid;
        t_uint64 old_tag = cpu->itlb[idx].tag;
        t_uint64 old_data = cpu->itlb[idx].data;
        cpu->itlb[idx].tag = cpu->immu.tag_access;
        cpu->itlb[idx].data = val;
        cpu->itlb[idx].valid = (val & TTE_VALID) ? 1 : 0;
        if (tte_is_4m(val) || (was_valid && tte_is_4m(old_data)))
            tlb_rebuild_super(cpu->itlb, cpu->isuper_idx, &cpu->isuper_cnt);
        if (was_valid) {
            if (tte_page_mask(old_data) == SPARC_PAGE_MASK)
                utlb_evict_va_i(cpu, old_tag);
            else
                sparc_utlb_invalidate_i(cpu);
        }
        return TRUE;
    }
    case ASI_IMMU_DEMAP: {
        t_uint64 eva = 0;
        int rc = tlb_demap(cpu->itlb, &cpu->immu, va, &eva);
        if (rc == 2)
            tlb_rebuild_super(cpu->itlb, cpu->isuper_idx, &cpu->isuper_cnt);
        if (rc == 1) utlb_evict_va_i(cpu, eva);
        else if (rc == 2) sparc_utlb_invalidate_i(cpu);
        return TRUE;
    }
    case ASI_DMMU:
        mmu_reg_write(cpu, &cpu->dmmu, va, val);
        return TRUE;
    case ASI_DTLB_DATA_IN: {
        t_uint64 etag = 0, edata = 0;
        int rc = tlb_insert(cpu->dtlb, &cpu->dtlb_rr, cpu->dmmu.tag_access, val, &etag, &edata);
        if (tte_is_4m(val) || (rc != 0 && tte_is_4m(edata)))
            tlb_rebuild_super(cpu->dtlb, cpu->dsuper_idx, &cpu->dsuper_cnt);
        if (rc == 1) utlb_evict_va_d(cpu, etag);
        else if (rc == 2) sparc_utlb_invalidate_d(cpu);
        return TRUE;
    }
    case ASI_DTLB_DATA_ACCESS: {
        uint32 idx = (uint32)((va >> 3) & (SPARC_TLB_ENTRIES - 1));
        uint8 was_valid = cpu->dtlb[idx].valid;
        t_uint64 old_tag = cpu->dtlb[idx].tag;
        t_uint64 old_data = cpu->dtlb[idx].data;
        cpu->dtlb[idx].tag = cpu->dmmu.tag_access;
        cpu->dtlb[idx].data = val;
        cpu->dtlb[idx].valid = (val & TTE_VALID) ? 1 : 0;
        if (tte_is_4m(val) || (was_valid && tte_is_4m(old_data)))
            tlb_rebuild_super(cpu->dtlb, cpu->dsuper_idx, &cpu->dsuper_cnt);
        if (was_valid) {
            if (tte_page_mask(old_data) == SPARC_PAGE_MASK)
                utlb_evict_va_d(cpu, old_tag);
            else
                sparc_utlb_invalidate_d(cpu);
        }
        return TRUE;
    }
    case ASI_DMMU_DEMAP: {
        t_uint64 eva = 0;
        int rc = tlb_demap(cpu->dtlb, &cpu->dmmu, va, &eva);
        if (rc == 2)
            tlb_rebuild_super(cpu->dtlb, cpu->dsuper_idx, &cpu->dsuper_cnt);
        if (rc == 1) utlb_evict_va_d(cpu, eva);
        else if (rc == 2) sparc_utlb_invalidate_d(cpu);
        return TRUE;
    }
    case ASI_DCACHE_DATA:
    case ASI_DCACHE_TAG:
    case ASI_ECACHE_TAG_DATA:
    case ASI_ICACHE_INSTR:
    case ASI_ICACHE_TAG:
    case ASI_ICACHE_PRE_DECODE:
    case ASI_ICACHE_NEXT_FIELD:
    case ASI_ECACHE_R:
    case ASI_ECACHE_W:
        return TRUE;
    default:
        break;
    }

    /* [SPARCV9] Sec. 6.3.1.1: Natural alignment check for non-register ASIs. */
    if (size > 1u && (va & (t_uint64)(size - 1u)) != 0ULL) {
        sparc_mem_align_trap(cpu, va, asi, TRUE, TT_MEM_ALIGN);
        return FALSE;
    }

#if SPARC_FAST_TLB
    if (asi == ASI_P || asi == ASI_N || asi == ASI_S) {
        uint32 ctx = (asi == ASI_S) ? (uint32)(cpu->dmmu.secondary_ctx & 0x1FFFu)
                   : (asi == ASI_N || cpu->tl > 0) ? 0u
                   : (uint32)(cpu->dmmu.primary_ctx & 0x1FFFu);
        t_bool cle = (cpu->pstate & PSTATE_CLE) != 0;
        uint16 key = sparc_dmmu_ctx_key(cpu, ctx, cle);
        t_uint64 vpage = va & ~SPARC_PAGE_MASK;
        uint32 off = (uint32)(va & SPARC_PAGE_MASK);
        uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_D_MASK);
        const SPARC_UTLB_ENTRY *u = &cpu->utlb_write[uidx];
        uint32 dgen = sparc_smp_active ? __atomic_load_n(&cpu->utlb_dgen, __ATOMIC_ACQUIRE) : cpu->utlb_dgen;
        /* Code pages are excluded from utlb_write (alias-safe SMC exclusion). */
        if (u->gen == dgen && u->ctx_key == key && u->vpn_tag == vpage &&
            u->host_page != NULL && off + size <= SPARC_PAGE_SIZE) {
            t_uint64 wv = ((u->flags & 1u) && size > 1) ? bswap_val(val, size) : val;
            if (sparc_smp_active) {
                switch (size) {
                case 1: __atomic_store_n((uint8 *)(u->host_page + off), (uint8)wv, __ATOMIC_RELEASE); break;
                case 2: __atomic_store_n((uint16 *)(u->host_page + off),
                                         SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap16((uint16)wv) : (uint16)wv,
                                         __ATOMIC_RELEASE); break;
                case 4: __atomic_store_n((uint32 *)(u->host_page + off),
                                         SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap32((uint32)wv) : (uint32)wv,
                                         __ATOMIC_RELEASE); break;
                case 8: __atomic_store_n((t_uint64 *)(u->host_page + off),
                                         SPARC_HOST_LITTLE_ENDIAN ? __builtin_bswap64(wv) : wv,
                                         __ATOMIC_RELEASE); break;
                default: break;
                }
            } else {
                sparc_ram_store_be(u->host_page + off, size, wv);
            }
            return TRUE;
        }
    }
#endif

    if (!sparc_dmmu_translate(cpu, va, asi, TRUE, &le, &nofault, &pa))
        return FALSE;
    if (le && size > 1)
        val = bswap_val(val, size);
    if (!sparc_phys_write(pa, size, val)) {
        static int trap_trace = -1;
        if (trap_trace < 0) {
            const char *ttr = getenv("SPARC_TRAP_TRACE");
            trap_trace = (ttr && ttr[0] && ttr[0] != '0') ? 1 : 0;
        }
        if (trap_trace)
            fprintf(stderr, "[DAEX-W] pc=0x%llx va=0x%llx asi=0x%x pa=0x%llx sz=%u val=0x%llx\n",
                    (unsigned long long)cpu->pc, (unsigned long long)va, asi,
                    (unsigned long long)pa, size, (unsigned long long)val);
        sparc_trap(cpu, TT_DAEX);
        return FALSE;
    }
#if SPARC_FAST_TLB
    if ((asi == ASI_P || asi == ASI_N || asi == ASI_S) && pa + size <= sparc_mem_size &&
        (pa & SPARC_PAGE_MASK) + size <= SPARC_PAGE_SIZE) {
        /* Acquire-read dgen before checking is_code_page to avoid racing a sibling compile (P2-9). */
        uint32 dgen = sparc_smp_active ? __atomic_load_n(&cpu->utlb_dgen, __ATOMIC_ACQUIRE) : cpu->utlb_dgen;
        if (!sparc_jit_is_code_page(pa & ~SPARC_PAGE_MASK)) {
            uint32 ctx = (asi == ASI_S) ? (uint32)(cpu->dmmu.secondary_ctx & 0x1FFFu)
                       : (asi == ASI_N || cpu->tl > 0) ? 0u
                       : (uint32)(cpu->dmmu.primary_ctx & 0x1FFFu);
            t_bool cle = (cpu->pstate & PSTATE_CLE) != 0;
            uint32 uidx = (uint32)((va >> SPARC_PAGE_SHIFT) & SPARC_UTLB_D_MASK);
            SPARC_UTLB_ENTRY *u = &cpu->utlb_write[uidx];
            u->vpn_tag = va & ~SPARC_PAGE_MASK;
            u->phys_page = pa & ~SPARC_PAGE_MASK;
            u->host_page = sparc_mem + u->phys_page;
            u->gen = dgen;
            u->ctx_key = sparc_dmmu_ctx_key(cpu, ctx, cle);
            u->flags = le ? 1u : 0u;
        }
    }
#endif
    return TRUE;
}

/*
 * Fast 64-byte VIS block load (ASI_BLK_*) [US2I Ch. 13].
 * Performs a single MMU translation for 64-byte-aligned big-endian RAM hits
 * and transfers all 16 FP words via NEON (ARM64) or portable C fallback.
 */
t_bool sparc_asi_blk_load(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 base_freg)
{
    t_bool le = FALSE, nofault = FALSE;
    t_uint64 pa = 0;

    if (asi < 0x80u && !(cpu->pstate & PSTATE_PRIV)) {
        sparc_trap(cpu, TT_PRIV_ACT);
        return FALSE;
    }
    if ((va & 0x3FULL) != 0ULL) {
        sparc_mem_align_trap(cpu, va, asi, FALSE, TT_MEM_ALIGN);
        return FALSE;
    }

    if (base_freg <= 48u) {
        if (!sparc_dmmu_translate(cpu, va, asi, FALSE, &le, &nofault, &pa))
            return FALSE; /* Trap already raised; do NOT fall through! */
        if (!le && pa + 64ULL <= sparc_mem_size) {
            const uint8 *src = sparc_mem + pa;
#if SPARC_HOST_ARM64 && SPARC_HOST_LITTLE_ENDIAN
            /* ARM64 NEON: byte-swap 4x16-byte chunks directly from big-endian RAM into f[] */
            uint32 i;
            for (i = 0; i < 4u; i++) {
                uint8x16_t v = vrev32q_u8(vld1q_u8(src + i * 16u));
                vst1q_u32(&cpu->f[base_freg + i * 4u], vreinterpretq_u32_u8(v));
            }
#else
            uint32 i;
            for (i = 0; i < 16u; i++)
                cpu->f[base_freg + i] = (uint32)sparc_ram_load_be(src + i * 4u, 4);
#endif
            return TRUE;
        }
        {
            uint32 i;
            for (i = 0; i < 8u; i++) {
                t_uint64 val = 0;
                if (!sparc_phys_read(pa + i * 8ULL, 8, &val)) {
                    sparc_trap(cpu, TT_DAEX);
                    return FALSE;
                }
                if (le)
                    val = bswap_val(val, 8);
                cpu->f[(base_freg + i * 2u) & 63u] = (uint32)(val >> 32);
                cpu->f[(base_freg + i * 2u + 1u) & 63u] = (uint32)val;
            }
            return TRUE;
        }
    }

    {
        uint32 i;
        for (i = 0; i < 8u; i++) {
            t_uint64 val = 0;
            if (!sparc_asi_load(cpu, va + i * 8ULL, asi, 8, &val))
                return FALSE;
            cpu->f[(base_freg + i * 2u) & 63u] = (uint32)(val >> 32);
            cpu->f[(base_freg + i * 2u + 1u) & 63u] = (uint32)val;
        }
    }
    return TRUE;
}

/*
 * Fast 64-byte VIS block store (ASI_BLK_* / ASI_BLK_COMMIT_*) [US2I Ch. 13].
 * Performs a single MMU translation and a single sparc_jit_invalidate_phys(pa, 64)
 * for 64-byte-aligned big-endian RAM hits.
 */
t_bool sparc_asi_blk_store(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 base_freg)
{
    t_bool le = FALSE, nofault = FALSE;
    t_uint64 pa = 0;

    if (asi < 0x80u && !(cpu->pstate & PSTATE_PRIV)) {
        sparc_trap(cpu, TT_PRIV_ACT);
        return FALSE;
    }
    if ((va & 0x3FULL) != 0ULL) {
        sparc_mem_align_trap(cpu, va, asi, TRUE, TT_MEM_ALIGN);
        return FALSE;
    }

    if (base_freg <= 48u) {
        if (!sparc_dmmu_translate(cpu, va, asi, TRUE, &le, &nofault, &pa))
            return FALSE; /* Trap already raised; do NOT fall through! */
        if (!le && pa + 64ULL <= sparc_mem_size) {
            uint8 *dst = sparc_mem + pa;
#if SPARC_HOST_ARM64 && SPARC_HOST_LITTLE_ENDIAN
            uint32 i;
            for (i = 0; i < 4u; i++) {
                uint8x16_t v = vrev32q_u8(vreinterpretq_u8_u32(vld1q_u32(&cpu->f[base_freg + i * 4u])));
                vst1q_u8(dst + i * 16u, v);
            }
#else
            uint32 i;
            for (i = 0; i < 16u; i++)
                sparc_ram_store_be(dst + i * 4u, 4, cpu->f[base_freg + i]);
#endif
            sparc_jit_invalidate_phys(pa, 64ULL);
            return TRUE;
        }
        {
            uint32 i;
            for (i = 0; i < 8u; i++) {
                t_uint64 val = ((t_uint64)cpu->f[(base_freg + i * 2u) & 63u] << 32) |
                               (t_uint64)cpu->f[(base_freg + i * 2u + 1u) & 63u];
                if (le)
                    val = bswap_val(val, 8);
                if (!sparc_phys_write(pa + i * 8ULL, 8, val)) {
                    sparc_trap(cpu, TT_DAEX);
                    return FALSE;
                }
            }
            sparc_jit_invalidate_phys(pa, 64ULL);
            return TRUE;
        }
    }

    {
        uint32 i;
        for (i = 0; i < 8u; i++) {
            t_uint64 val = ((t_uint64)cpu->f[(base_freg + i * 2u) & 63u] << 32) |
                           (t_uint64)cpu->f[(base_freg + i * 2u + 1u) & 63u];
            if (!sparc_asi_store(cpu, va + i * 8ULL, asi, 8, val))
                return FALSE;
        }
    }
    return TRUE;
}
