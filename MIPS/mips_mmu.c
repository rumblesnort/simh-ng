/* mips_mmu.c: R4400 MMU and 48-entry paired TLB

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
               - Ch. 4: 48-entry paired TLB, PageMask, EntryHi/EntryLo0/EntryLo1,
                 KSEG0/KSEG1/KSSEG/KSEG3/KUSEG & 64-bit XKPHYS/XKSEG/XUSEG
*/

#include "mips_defs.h"
#include "mips_jit.h"

static UNIT tlb_unit = { UDATA(NULL, 0, 0) };

static t_stat tlb_reset(DEVICE *dptr)
{
    uint32 i;
    for (i = 0; i < MIPS_MAX_CPUS; i++)
        mips_tlb_reset(&mips_cpu[i]);
    return SCPE_OK;
}

static const char *tlb_description(DEVICE *dptr)
{
    (void)dptr;
    return "48-entry joint R4400 TLB (96 odd/even pages, 4KB-16MB variable PageMask)";
}

static MTAB tlb_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "48-entry joint R4400 TLB (96 odd/even pages, 4KB-16MB variable PageMask)", NULL, NULL, NULL, NULL, "Display TLB configuration" },
    { 0 }
};

DEVICE tlb_dev = {
    "TLB", &tlb_unit, NULL, tlb_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &tlb_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &tlb_description
};

void mips_utlb_invalidate_i(MIPS_CPU *c)
{
    c->ifetch_page.valid = FALSE;
    c->utlb_igen++;
    if (c->utlb_igen == 0u) {
        memset(c->utlb_ifetch, 0, sizeof(c->utlb_ifetch));
        c->utlb_igen = 1u;
    }
}

void mips_utlb_invalidate_d(MIPS_CPU *c)
{
    c->utlb_dgen++;
    if (c->utlb_dgen == 0u) {
        memset(c->utlb_read, 0, sizeof(c->utlb_read));
        memset(c->utlb_write, 0, sizeof(c->utlb_write));
        c->utlb_dgen = 1u;
    }
}

void mips_utlb_invalidate(MIPS_CPU *c)
{
    mips_utlb_invalidate_i(c);
    mips_utlb_invalidate_d(c);
}

void mips_utlb_evict_phys_write(MIPS_CPU *c, t_uint64 ppage)
{
    uint32 i;
    t_uint64 pp = ppage & ~0xFFFULL;
    for (i = 0; i < MIPS_UTLB_SIZE; i++) {
        MIPS_UTLB_ENTRY *e = &c->utlb_write[i];
        if (e->gen == c->utlb_dgen && e->phys_page == pp) {
            e->gen = 0u;
            e->host_page = NULL;
        }
    }
}

/*
 * Evict only the uTLB slices covered by an overwritten TLB entry.
 * Invalid/reset sentinel entries cause zero flush; entries larger than
 * MIPS_UTLB_SIZE * 4KB fall back to generation bump (still no JIT wipe).
 * [R4400UM] Ch. 4: 4KB-16MB paired pages (PageMask).
 */
static void mips_utlb_evict_tlb_entry(MIPS_CPU *c, const MIPS_TLB_ENTRY *old)
{
    if (c->is_r3000) {
        uint32 lo = (uint32)old->entrylo0;
        t_uint64 vpn;
        uint32 idx, pid;
        if (!(lo & 0x200u)) /* V == 0: invalid/empty slot */
            return;
        vpn = (t_uint64)((uint32)old->entryhi & 0xFFFFF000u);
        pid = ((uint32)old->entryhi >> 6) & 0x3Fu;
        idx = (uint32)((vpn >> 12) & MIPS_UTLB_MASK);
        if (c->ifetch_page.valid && c->ifetch_page.vpage_base == vpn &&
            (old->global || (c->ifetch_page.asid_ctx & 0x3Fu) == pid))
            c->ifetch_page.valid = FALSE;
        if (c->utlb_ifetch[idx].gen == c->utlb_igen &&
            c->utlb_ifetch[idx].vpn_tag == vpn &&
            (old->global || (c->utlb_ifetch[idx].asid_ctx & 0x3Fu) == pid)) {
            c->utlb_ifetch[idx].gen = 0u;
            c->utlb_ifetch[idx].host_page = NULL;
        }
        if (c->utlb_read[idx].gen == c->utlb_dgen &&
            c->utlb_read[idx].vpn_tag == vpn &&
            (old->global || (c->utlb_read[idx].asid_ctx & 0x3Fu) == pid)) {
            c->utlb_read[idx].gen = 0u;
            c->utlb_read[idx].host_page = NULL;
        }
        if (c->utlb_write[idx].gen == c->utlb_dgen &&
            c->utlb_write[idx].vpn_tag == vpn &&
            (old->global || (c->utlb_write[idx].asid_ctx & 0x3Fu) == pid)) {
            c->utlb_write[idx].gen = 0u;
            c->utlb_write[idx].host_page = NULL;
        }
        return;
    }

    if (!(old->entrylo0 & 2ULL) && !(old->entrylo1 & 2ULL))
        return; /* Both even/odd pages invalid: zero flush */

    {
        t_uint64 mask = ((t_uint64)(old->pagemask & 0x01FFE000u)) | 0x1FFFULL;
        t_uint64 vpn_mask = ~mask & 0xC00000FFFFFFE000ULL;
        t_uint64 vpn_base = old->entryhi & vpn_mask;
        uint32 asid = (uint32)(old->entryhi & 0xFFu);
        t_uint64 npages = (mask + 1ULL) >> 12;
        t_uint64 k;

        if (c->ifetch_page.valid &&
            (c->ifetch_page.vpage_base & vpn_mask) == vpn_base &&
            (old->global || (c->ifetch_page.asid_ctx & 0xFFu) == asid)) {
            c->ifetch_page.valid = FALSE;
        }

        if (npages > (t_uint64)MIPS_UTLB_SIZE) {
            mips_utlb_invalidate(c);
            return;
        }

        for (k = 0; k < npages; k++) {
            t_uint64 vpage = vpn_base + (k << 12);
            uint32 idx = (uint32)((vpage >> 12) & MIPS_UTLB_MASK);
            /* Match using vpn_mask (0xC00000FFFFFFE000) so sign-extended 32-bit
             * KSEG2/KSEG3 vpn_tags (0xFFFFFFFFCxxxxxxx) match EntryHi R+VPN2. */
            if (c->utlb_ifetch[idx].gen == c->utlb_igen &&
                ((c->utlb_ifetch[idx].vpn_tag & 0xC00000FFFFFFF000ULL) == vpage) &&
                (old->global || (c->utlb_ifetch[idx].asid_ctx & 0xFFu) == asid)) {
                c->utlb_ifetch[idx].gen = 0u;
                c->utlb_ifetch[idx].host_page = NULL;
            }
            if (c->utlb_read[idx].gen == c->utlb_dgen &&
                ((c->utlb_read[idx].vpn_tag & 0xC00000FFFFFFF000ULL) == vpage) &&
                (old->global || (c->utlb_read[idx].asid_ctx & 0xFFu) == asid)) {
                c->utlb_read[idx].gen = 0u;
                c->utlb_read[idx].host_page = NULL;
            }
            if (c->utlb_write[idx].gen == c->utlb_dgen &&
                ((c->utlb_write[idx].vpn_tag & 0xC00000FFFFFFF000ULL) == vpage) &&
                (old->global || (c->utlb_write[idx].asid_ctx & 0xFFu) == asid)) {
                c->utlb_write[idx].gen = 0u;
                c->utlb_write[idx].host_page = NULL;
            }
        }
    }
}

static inline uint32 mips_tlb_max(const MIPS_CPU *c)
{
    /* [R10KUM] Ch. 4: R10000/R12000 implements 64 paired TLB entries */
    return (c->is_r3000 || c->is_r10k) ? MIPS_R10K_TLB_ENTRIES : MIPS_R4400_TLB_ENTRIES;
}

void mips_tlb_reset(MIPS_CPU *c)
{
    uint32 i;
    uint32 nent = mips_tlb_max(c);
    mips_utlb_invalidate(c);
    if (c->is_r3000) {
        for (i = 0; i < MIPS_R3000_TLB_ENTRIES; i++) {
            c->tlb[i].pagemask = 0;
            c->tlb[i].entryhi = 0x80000000ULL + ((t_uint64)i << 12);
            c->tlb[i].entrylo0 = 0;
            c->tlb[i].entrylo1 = 0;
            c->tlb[i].global = 0;
        }
        return;
    }
    for (i = 0; i < nent; i++) {
        c->tlb[i].pagemask = 0;
        /* Unique unreachable VPN2 per entry to avoid duplicate-match hazards */
        c->tlb[i].entryhi = 0xFFFFFFFF80000000ULL + ((t_uint64)i << 13);
        c->tlb[i].entrylo0 = 0;
        c->tlb[i].entrylo1 = 0;
        c->tlb[i].global = 0;
    }
}

void mips_tlbr(MIPS_CPU *c)
{
    if (c->is_r3000) {
        uint32 idx = (uint32)((c->cp0[CP0_INDEX] >> 8) & 0x3Fu);
        MIPS_TLB_ENTRY *e = &c->tlb[idx];
        c->cp0[CP0_ENTRYHI] = e->entryhi;
        c->cp0[CP0_ENTRYLO0] = e->entrylo0;
        return;
    }
    uint32 idx = (uint32)(c->cp0[CP0_INDEX] & 0x3Fu);
    if (idx >= mips_tlb_max(c))
        return;
    MIPS_TLB_ENTRY *e = &c->tlb[idx];
    c->cp0[CP0_PAGEMASK] = e->pagemask;
    c->cp0[CP0_ENTRYHI] = e->entryhi;
    c->cp0[CP0_ENTRYLO0] = (e->entrylo0 & ~1ULL) | (e->global ? 1ULL : 0ULL);
    c->cp0[CP0_ENTRYLO1] = (e->entrylo1 & ~1ULL) | (e->global ? 1ULL : 0ULL);
}

static void tlb_write_idx(MIPS_CPU *c, uint32 idx)
{
    if (c->is_r3000) {
        if (idx >= MIPS_R3000_TLB_ENTRIES)
            return;
        MIPS_TLB_ENTRY *e = &c->tlb[idx];
        mips_utlb_evict_tlb_entry(c, e);
        e->pagemask = 0;
        e->entryhi = c->cp0[CP0_ENTRYHI] & 0xFFFFFFC0ULL;
        e->entrylo0 = c->cp0[CP0_ENTRYLO0] & 0xFFFFFF00ULL;
        e->entrylo1 = 0;
        e->global = (uint8)((e->entrylo0 & 0x100u) != 0);
        return;
    }
    if (idx >= mips_tlb_max(c))
        return;
    MIPS_TLB_ENTRY *e = &c->tlb[idx];
    mips_utlb_evict_tlb_entry(c, e);
    uint32 mask = (uint32)(c->cp0[CP0_PAGEMASK] & 0x01FFE000u);
    t_uint64 lo_mask = c->is_r10k ? 0x3FFFFFFFFFULL : 0x3FFFFFFFULL; /* [R10KUM] Ch. 4: 44-bit PA PFN */
    e->pagemask = mask;
    e->entryhi = c->cp0[CP0_ENTRYHI] & ~((t_uint64)mask | 0x1F00ULL);
    e->entrylo0 = c->cp0[CP0_ENTRYLO0] & lo_mask;
    e->entrylo1 = c->cp0[CP0_ENTRYLO1] & lo_mask;
    e->global = (uint8)((c->cp0[CP0_ENTRYLO0] & c->cp0[CP0_ENTRYLO1]) & 1u);
}

void mips_tlbwi(MIPS_CPU *c)
{
    uint32 idx = c->is_r3000 ? (uint32)((c->cp0[CP0_INDEX] >> 8) & 0x3Fu)
                             : (uint32)(c->cp0[CP0_INDEX] & 0x3Fu);
    tlb_write_idx(c, idx);
}

void mips_tlbwr(MIPS_CPU *c)
{
    if (c->is_r3000) {
        tlb_write_idx(c, (uint32)((c->cp0[CP0_RANDOM] >> 8) & 0x3Fu));
        return;
    }
    uint32 nent = mips_tlb_max(c);
    uint32 wired = (uint32)(c->cp0[CP0_WIRED] & 0x3Fu);
    uint32 rnd = (uint32)(c->cp0[CP0_RANDOM] & 0x3Fu);
    if (wired >= nent)
        wired = 0;
    if (rnd < wired || rnd >= nent)
        rnd = wired;
    tlb_write_idx(c, rnd);
}

void mips_tlbp(MIPS_CPU *c)
{
    uint32 i;
    uint32 nent = mips_tlb_max(c);
    if (c->is_r3000) {
        uint32 hi = (uint32)c->cp0[CP0_ENTRYHI];
        uint32 pid = hi & 0xFC0u;
        uint32 vpn = hi & 0xFFFFF000u;
        c->cp0[CP0_INDEX] = 0x80000000ULL;
        for (i = 0; i < MIPS_R3000_TLB_ENTRIES; i++) {
            MIPS_TLB_ENTRY *e = &c->tlb[i];
            if (((uint32)e->entryhi & 0xFFFFF000u) == vpn) {
                if ((e->entrylo0 & 0x100u) || (((uint32)e->entryhi & 0xFC0u) == pid)) {
                    c->cp0[CP0_INDEX] = (t_uint64)(i << 8);
                    return;
                }
            }
        }
        return;
    }
    t_uint64 hi = c->cp0[CP0_ENTRYHI];
    uint32 asid = (uint32)(hi & 0xFFu);

    c->cp0[CP0_INDEX] = 0x80000000ULL;
    for (i = 0; i < nent; i++) {
        MIPS_TLB_ENTRY *e = &c->tlb[i];
        t_uint64 mask = ((t_uint64)(e->pagemask & 0x01FFE000u)) | 0x1FFFULL;
        t_uint64 vpn_mask = ~mask & 0xC00000FFFFFFE000ULL;
        if ((hi & vpn_mask) == (e->entryhi & vpn_mask)) {
            if (e->global || ((e->entryhi & 0xFFu) == asid)) {
                c->cp0[CP0_INDEX] = i;
                return;
            }
        }
    }
}

t_bool mips_vtop(MIPS_CPU *c, t_uint64 va, uint32 access, t_uint64 *pa,
                 uint32 *exc_code, t_bool *is_tlb_refill, t_bool *is_xtlb)
{
    uint32 st = (uint32)c->cp0[CP0_STATUS];
    if (c->is_r3000) {
        uint32 va32 = (uint32)va;
        t_bool user = (st & ST_R3K_KUC) != 0;
        uint32 pid = (uint32)c->cp0[CP0_ENTRYHI] & 0xFC0u;
        uint32 vpn = va32 & 0xFFFFF000u;
        uint32 i;
        *is_tlb_refill = FALSE;
        *is_xtlb = FALSE;
        if (user && va32 >= 0x80000000u) {
            *exc_code = (access == ACC_STORE) ? EXC_ADES : EXC_ADEL;
            return FALSE;
        }
        if (va32 >= 0x80000000u && va32 < 0xC0000000u) {
            *pa = (t_uint64)(va32 & 0x1FFFFFFFu);
            return TRUE;
        }
        for (i = 0; i < MIPS_R3000_TLB_ENTRIES; i++) {
            MIPS_TLB_ENTRY *e = &c->tlb[i];
            if (((uint32)e->entryhi & 0xFFFFF000u) == vpn) {
                if ((e->entrylo0 & 0x100u) || (((uint32)e->entryhi & 0xFC0u) == pid)) {
                    uint32 lo = (uint32)e->entrylo0;
                    if (!(lo & 0x200u)) {
                        *exc_code = (access == ACC_STORE) ? EXC_TLBS : EXC_TLBL;
                        *is_tlb_refill = FALSE;
                        return FALSE;
                    }
                    if (access == ACC_STORE && !(lo & 0x400u)) {
                        *exc_code = EXC_MOD;
                        *is_tlb_refill = FALSE;
                        return FALSE;
                    }
                    *pa = (t_uint64)((lo & 0xFFFFF000u) | (va32 & 0xFFFu));
                    return TRUE;
                }
            }
        }
        *exc_code = (access == ACC_STORE) ? EXC_TLBS : EXC_TLBL;
        *is_tlb_refill = (va32 < 0x80000000u);
        return FALSE;
    }
    uint32 ksu = (st & (ST_EXL | ST_ERL)) ? KSU_K : ((st >> ST_KSU_SHIFT) & 3u);
    uint32 asid = (uint32)(c->cp0[CP0_ENTRYHI] & 0xFFu);
    uint32 i;

    *is_tlb_refill = FALSE;
    *is_xtlb = FALSE;

    /* 32-bit compatibility segments (sign-extended) */
    if (va >= 0xFFFFFFFF80000000ULL && va <= 0xFFFFFFFF9FFFFFFFULL) {
        if (ksu != KSU_K)
            goto addr_err;
        *pa = va & 0x1FFFFFFFULL;
        return TRUE;
    }
    if (va >= 0xFFFFFFFFA0000000ULL && va <= 0xFFFFFFFFBFFFFFFFULL) {
        if (ksu != KSU_K)
            goto addr_err;
        *pa = va & 0x1FFFFFFFULL;
        return TRUE;
    }
    if (va >= 0xFFFFFFFFC0000000ULL && va <= 0xFFFFFFFFDFFFFFFFULL) {
        if (ksu == KSU_U)
            goto addr_err;
        goto tlb_lookup;
    }
    if (va >= 0xFFFFFFFFE0000000ULL) {
        if (ksu != KSU_K)
            goto addr_err;
        goto tlb_lookup;
    }

    /* 64-bit kernel & supervisor segments ([R4400UM] Table 4-1, [R10KUM] Ch. 4) */
    if (va >= 0x8000000000000000ULL && va <= 0xBFFFFFFFFFFFFFFFULL) {
        if (ksu != KSU_K || !(st & ST_KX))
            goto addr_err;
        if (c->is_r10k) {
            /* [SGI-SN0] Preserve XKPHYS sub-region bits [58:57] in PA so
               0x9000/0x9800/0xA800 (00=RAM) do not collide with 0x9200 (01=IO),
               0x9400 (10=MSPEC), or 0x9600 (11=HSPEC), while keeping 44-bit PA. */
            *pa = va & 0x06000FFFFFFFFFFFULL;
        } else {
            *pa = va & 0x0000000FFFFFFFFFULL;
        }
        return TRUE;
    }
    if (va >= 0xC000000000000000ULL && va <= 0xC00000FF7FFFFFFFULL) {
        if (ksu != KSU_K || !(st & ST_KX))
            goto addr_err;
        goto tlb_lookup;
    }
    if (va >= 0x4000000000000000ULL && va <= 0x400000FFFFFFFFFFULL) {
        /* XSSEG: 64-bit mapped supervisor segment (Supervisor w/ SX or Kernel w/ KX) */
        t_bool s_ok = (ksu == KSU_K && (st & ST_KX)) ||
                      (ksu == KSU_S && (st & ST_SX));
        if (!s_ok)
            goto addr_err;
        goto tlb_lookup;
    }

    /* User / KUSEG / XUSEG */
    if (va <= 0x000000007FFFFFFFULL) {
        if (st & ST_ERL) {
            *pa = va & 0x7FFFFFFFULL;
            return TRUE;
        }
        goto tlb_lookup;
    }
    if (va <= 0x000000FFFFFFFFFFULL) {
        t_bool x_ok = (ksu == KSU_K && (st & ST_KX)) ||
                      (ksu == KSU_S && (st & ST_SX)) ||
                      (ksu == KSU_U && (st & ST_UX));
        if (!x_ok)
            goto addr_err;
        goto tlb_lookup;
    }

addr_err:
    *exc_code = (access == ACC_STORE) ? EXC_ADES : EXC_ADEL;
    return FALSE;

tlb_lookup:
    {
        uint32 nent = mips_tlb_max(c);
        t_uint64 pfn_mask = c->is_r10k ? 0xFFFFFFFFULL : 0x00FFFFFFULL;
        for (i = 0; i < nent; i++) {
            MIPS_TLB_ENTRY *e = &c->tlb[i];
            t_uint64 mask = ((t_uint64)(e->pagemask & 0x01FFE000u)) | 0x1FFFULL;
            t_uint64 vpn_mask = ~mask & 0xC00000FFFFFFE000ULL;
            if ((va & vpn_mask) == (e->entryhi & vpn_mask)) {
                if (e->global || ((e->entryhi & 0xFFu) == asid)) {
                    t_uint64 odd_bit = (mask + 1ULL) >> 1;
                    t_uint64 lo = (va & odd_bit) ? e->entrylo1 : e->entrylo0;
                    if (!(lo & 2ULL)) { /* V == 0 */
                        *exc_code = (access == ACC_STORE) ? EXC_TLBS : EXC_TLBL;
                        *is_tlb_refill = FALSE;
                        return FALSE;
                    }
                    if (access == ACC_STORE && !(lo & 4ULL)) { /* D == 0 */
                        *exc_code = EXC_MOD;
                        *is_tlb_refill = FALSE;
                        return FALSE;
                    }
                    {
                        t_uint64 page_off_mask = odd_bit - 1ULL;
                        t_uint64 pfn = (lo >> 6) & pfn_mask;
                        *pa = ((pfn << 12) & ~page_off_mask) | (va & page_off_mask);
                        return TRUE;
                    }
                }
            }
        }
    }

    /* [R4400UM] §5.4: XTLB Refill vector (+0x080) is selected by current mode's
       UX/SX/KX extended-addressing bit, not merely by VA range. */
    *exc_code = (access == ACC_STORE) ? EXC_TLBS : EXC_TLBL;
    *is_tlb_refill = TRUE;
    *is_xtlb = (ksu == KSU_U) ? ((st & ST_UX) != 0u)
             : (ksu == KSU_S) ? ((st & ST_SX) != 0u)
             : ((st & ST_KX) != 0u);
    return FALSE;
}
