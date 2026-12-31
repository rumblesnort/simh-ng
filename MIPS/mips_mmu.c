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

void mips_utlb_invalidate(MIPS_CPU *c)
{
    c->ifetch_page.valid = FALSE;
    mips_jit_invalidate_gen();
    c->utlb_gen++;
    if (c->utlb_gen == 0u) {
        memset(c->utlb_ifetch, 0, sizeof(c->utlb_ifetch));
        memset(c->utlb_read, 0, sizeof(c->utlb_read));
        memset(c->utlb_write, 0, sizeof(c->utlb_write));
        c->utlb_gen = 1u;
    }
}

void mips_tlb_reset(MIPS_CPU *c)
{
    uint32 i;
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
    for (i = 0; i < MIPS_R4400_TLB_ENTRIES; i++) {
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
        mips_utlb_invalidate(c);
        return;
    }
    uint32 idx = (uint32)(c->cp0[CP0_INDEX] & 0x3Fu);
    if (idx >= MIPS_R4400_TLB_ENTRIES)
        return;
    MIPS_TLB_ENTRY *e = &c->tlb[idx];
    c->cp0[CP0_PAGEMASK] = e->pagemask;
    c->cp0[CP0_ENTRYHI] = e->entryhi;
    c->cp0[CP0_ENTRYLO0] = (e->entrylo0 & ~1ULL) | (e->global ? 1ULL : 0ULL);
    c->cp0[CP0_ENTRYLO1] = (e->entrylo1 & ~1ULL) | (e->global ? 1ULL : 0ULL);
    mips_utlb_invalidate(c);
}

static void tlb_write_idx(MIPS_CPU *c, uint32 idx)
{
    if (c->is_r3000) {
        if (idx >= MIPS_R3000_TLB_ENTRIES)
            return;
        MIPS_TLB_ENTRY *e = &c->tlb[idx];
        e->pagemask = 0;
        e->entryhi = c->cp0[CP0_ENTRYHI] & 0xFFFFFFC0ULL;
        e->entrylo0 = c->cp0[CP0_ENTRYLO0] & 0xFFFFFF00ULL;
        e->entrylo1 = 0;
        e->global = (uint8)((e->entrylo0 & 0x100u) != 0);
        mips_utlb_invalidate(c);
        return;
    }
    if (idx >= MIPS_R4400_TLB_ENTRIES)
        return;
    MIPS_TLB_ENTRY *e = &c->tlb[idx];
    uint32 mask = (uint32)(c->cp0[CP0_PAGEMASK] & 0x01FFE000u);
    e->pagemask = mask;
    e->entryhi = c->cp0[CP0_ENTRYHI] & ~((t_uint64)mask | 0x1F00ULL);
    e->entrylo0 = c->cp0[CP0_ENTRYLO0] & 0x3FFFFFFFULL;
    e->entrylo1 = c->cp0[CP0_ENTRYLO1] & 0x3FFFFFFFULL;
    e->global = (uint8)((c->cp0[CP0_ENTRYLO0] & c->cp0[CP0_ENTRYLO1]) & 1u);
    mips_utlb_invalidate(c);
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
    uint32 wired = (uint32)(c->cp0[CP0_WIRED] & 0x3Fu);
    uint32 rnd = (uint32)(c->cp0[CP0_RANDOM] & 0x3Fu);
    if (wired >= MIPS_R4400_TLB_ENTRIES)
        wired = 0;
    if (rnd < wired || rnd >= MIPS_R4400_TLB_ENTRIES)
        rnd = wired;
    tlb_write_idx(c, rnd);
}

void mips_tlbp(MIPS_CPU *c)
{
    uint32 i;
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
    for (i = 0; i < MIPS_R4400_TLB_ENTRIES; i++) {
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

    /* 64-bit kernel segments */
    if (va >= 0x8000000000000000ULL && va <= 0xBFFFFFFFFFFFFFFFULL) {
        if (ksu != KSU_K || !(st & ST_KX))
            goto addr_err;
        *pa = va & 0x0000000FFFFFFFFFULL;
        return TRUE;
    }
    if (va >= 0xC000000000000000ULL && va <= 0xC00000FF7FFFFFFFULL) {
        if (ksu != KSU_K || !(st & ST_KX))
            goto addr_err;
        *is_xtlb = TRUE;
        goto tlb_lookup;
    }

    /* User / KUSEG */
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
        *is_xtlb = TRUE;
        goto tlb_lookup;
    }

addr_err:
    *exc_code = (access == ACC_STORE) ? EXC_ADES : EXC_ADEL;
    return FALSE;

tlb_lookup:
    for (i = 0; i < MIPS_R4400_TLB_ENTRIES; i++) {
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
                    t_uint64 pfn = (lo >> 6) & 0x00FFFFFFULL;
                    *pa = ((pfn << 12) & ~page_off_mask) | (va & page_off_mask);
                    return TRUE;
                }
            }
        }
    }

    *exc_code = (access == ACC_STORE) ? EXC_TLBS : EXC_TLBL;
    *is_tlb_refill = TRUE;
    return FALSE;
}
