/* alpha_ev6_tlb.c - Alpha 21264 (EV6) 128-entry ITLB & DTLB simulator

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [EV6HRM] Alpha 21264/EV67 Hardware Reference Manual (DS-0027B-TE), Ch. 2 & 5.
   - [AARM3]  Alpha Architecture Reference Manual, 3rd Ed. (EC-QD2KC-TE).
*/

#include "alpha_defs.h"
#include "alpha_ev6_defs.h"

/* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Removed qsort()
   on TLB loads/invalidates; utlb + mini_tlb handle the fast path, and misses
   scan the 128-entry architectural TLB linearly while preserving NLU order. */
#define TLB_ESIZE       (sizeof (TLBENT) / sizeof (uint32))
#define MM_RW(x)        (((x) & PTE_FOW)? EXC_W: EXC_R)

uint32 itlb_cm = 0;
uint32 itlb_spage = 0;
uint32 itlb_asn = 0;
uint32 itlb_nlu = 0;
TLBENT i_mini_tlb;
TLBENT itlb[ITLB_SIZE];
uint32 dtlb_cm = 0;
uint32 dtlb_spage = 0;
uint32 dtlb_asn = 0;
uint32 dtlb_nlu = 0;
TLBENT d_mini_tlb;
TLBENT dtlb[DTLB_SIZE];

uint32 cm_eacc = ACC_E (MODE_K);
uint32 cm_racc = ACC_R (MODE_K);
uint32 cm_wacc = ACC_W (MODE_K);
uint32 cm_macc = ACC_M (MODE_K);

extern t_uint64 p1;
extern jmp_buf save_env;

static uint32 mm_exc (uint32 not_set)
{
uint32 tacc;

tacc = not_set & ~(PTE_FOR | PTE_FOW | PTE_FOE | PTE_V);
if (tacc) return EXC_ACV;
tacc = not_set & (PTE_FOR | PTE_FOW | PTE_FOE);
if (tacc) return EXC_FOX;
return EXC_TNV;
}

static void tlb_inval (TLBENT *tlbp)
{
tlbp->tag = INV_TAG;
tlbp->asn = 0;
tlbp->gh_mask = 0;
tlbp->pfn = 0;
tlbp->pte = 0;
}

static t_stat itlb_reset (void)
{
uint32 i;
itlb_nlu = 0;
tlb_inval (&i_mini_tlb);
for (i = 0; i < ITLB_SIZE; i++) {
    tlb_inval (&itlb[i]);
    itlb[i].idx = (uint8) i;
    }
alpha_utlb_flush_i ();
return SCPE_OK;
}

uint32 tlb_set_cm (int32 cm);

t_stat dtlb_reset (void)
{
uint32 i;
dtlb_nlu = 0;
tlb_inval (&d_mini_tlb);
for (i = 0; i < DTLB_SIZE; i++) {
    tlb_inval (&dtlb[i]);
    dtlb[i].idx = (uint8) i;
    }
alpha_utlb_flush_d ();
return SCPE_OK;
}

static t_stat tlb_reset (DEVICE *dptr)
{
(void) dptr;
itlb_reset ();
dtlb_reset ();
tlb_set_cm (MODE_K);
return SCPE_OK;
}

UNIT tlb_unit = { UDATA (NULL, 0, 0) };

REG tlb_reg[] = {
    { HRDATA (ICM, itlb_cm, 2) },
    { HRDATA (ISPAGE, itlb_spage, 3), REG_HRO },
    { HRDATA (IASN, itlb_asn, ITB_ASN_WIDTH) },
    { HRDATA (INLU, itlb_nlu, ITLB_WIDTH) },
    { VBRDATA (IMINI, i_mini_tlb, 16, 32, TLB_ESIZE) },
    { VBRDATA (ITLB, itlb, 16, 32, ITLB_SIZE * TLB_ESIZE) },
    { HRDATA (DCM, dtlb_cm, 2) },
    { HRDATA (DSPAGE, dtlb_spage, 3), REG_HRO },
    { HRDATA (DASN, dtlb_asn, DTB_ASN_WIDTH) },
    { HRDATA (DNLU, dtlb_nlu, DTLB_WIDTH) },
    { VBRDATA (DMINI, d_mini_tlb, 16, 32, TLB_ESIZE) },
    { VBRDATA (DTLB, dtlb, 16, 32, DTLB_SIZE * TLB_ESIZE) },
    { NULL }
    };

static t_stat tlb_show_info (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "%d-entry ITLB, %d-entry DTLB (EV6)", ITLB_SIZE, DTLB_SIZE);
return SCPE_OK;
}

static const char *tlb_description (DEVICE *dptr)
{
(void) dptr;
return "Alpha 21264 (EV6) instruction and data TLBs";
}

DEVICE tlb_dev = {
    "TLB", &tlb_unit, tlb_reg, NULL,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &tlb_reset,
    NULL, NULL, NULL,
    NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, &tlb_description
    };

static t_bool tlb_lookup (TLBENT *tlb, TLBENT *mini, uint32 size, uint32 vpn, uint32 asn, TLBENT *found)
{
uint32 p;
TLBENT *t;

if ((mini->tag != INV_TAG) &&
    ((vpn & ~((uint32) mini->gh_mask)) == mini->tag) &&
    ((mini->pte & PTE_ASM) || (mini->asn == asn))) {
    *found = *mini;
    return TRUE;
    }

for (p = 0; p < size; p++) {
    t = tlb + p;
    if ((t->tag != INV_TAG) &&
        ((vpn & ~((uint32) t->gh_mask)) == t->tag) &&
        ((t->pte & PTE_ASM) || (t->asn == asn))) {
        *mini = *t;
        *found = *t;
        return TRUE;
        }
    }
return FALSE;
}

static t_bool ev6_kseg_trans (t_uint64 va, uint32 spage, uint32 cm, t_uint64 *pa)
{
if (cm != MODE_K) return FALSE;
if ((spage & SPEN_43) && (VA_GETSEXT (va) == 0 || VA_GETSEXT (va) == VA_M_SEXT) &&
    (VPN_GETSP43 (VA_GETVPN (va)) == 2)) {
    /* 43-bit KSEG: VA[40] maps to PA[43] (I/O space bit on 44-bit EV6) */
    *pa = ((va & (1ULL << 40)) << 3) | (va & 0x000000FFFFFFFFFFULL);
    return TRUE;
    }
if ((spage & SPEN_48) && (((va >> 46) & 0x3FFFFULL) == 0x3FFFEULL)) {
    *pa = va & EV6_PA_MASK;
    return TRUE;
    }
if ((spage & SPEN_32) && ((va & 0xFFFFFFFFC0000000ULL) == 0xFFFFFFFF80000000ULL)) {
    *pa = va & SP32_MASK;
    return TRUE;
    }
return FALSE;
}

t_uint64 trans_i (t_uint64 va)
{
uint32 vpn, sext;
t_uint64 pa;
TLBENT found;

if (ev6_kseg_trans (va, itlb_spage, itlb_cm, &pa)) {
    alpha_last_i_utlb_flags = ALPHA_UTLB_KSEG;
    return pa;
    }
sext = VA_GETSEXT (va);
if ((sext != 0) && (sext != VA_M_SEXT)) ABORT1 (va, EXC_BVA + EXC_E);
vpn = VA_GETVPN (va);
if (!tlb_lookup (itlb, &i_mini_tlb, ITLB_SIZE, vpn, itlb_asn, &found))
    ABORT1 (va, EXC_TBM + EXC_E);
if ((found.pte & cm_eacc) != cm_eacc)
    ABORT1 (va, mm_exc (cm_eacc & ~found.pte) | EXC_E);
alpha_last_i_utlb_flags = (found.pte & PTE_ASM) ? ALPHA_UTLB_ASM : 0u;
return PHYS_ADDR (found.pfn | (vpn & found.gh_mask), va);
}

t_uint64 trans_d (t_uint64 va, uint32 macc)
{
uint32 vpn, sext;
t_uint64 pa;
TLBENT found;

if (ev6_kseg_trans (va, dtlb_spage, dtlb_cm, &pa)) {
    alpha_last_d_utlb_flags = ALPHA_UTLB_KSEG;
    return pa;
    }
sext = VA_GETSEXT (va);
if ((sext != 0) && (sext != VA_M_SEXT)) ABORT1 (va, EXC_BVA + ((macc & PTE_FOW) ? EXC_W : EXC_R));
vpn = VA_GETVPN (va);
if (!tlb_lookup (dtlb, &d_mini_tlb, DTLB_SIZE, vpn, dtlb_asn, &found))
    ABORT1 (va, EXC_TBM + ((macc & PTE_FOW) ? EXC_W : EXC_R));
if ((found.pte & macc) != macc)
    ABORT1 (va, mm_exc (macc & ~found.pte) | ((macc & PTE_FOW) ? EXC_W : EXC_R));
alpha_last_d_utlb_flags = (found.pte & PTE_ASM) ? ALPHA_UTLB_ASM : 0u;
return PHYS_ADDR (found.pfn | (vpn & found.gh_mask), va);
}

static uint32 tlb_gh_mask (uint32 pte)
{
static const uint32 gh_tab[4] = { 0, 0x7, 0x3F, 0x1FF };
return gh_tab[(pte >> PTE_V_GH) & PTE_M_GH];
}

void itlb_load (uint32 vpn, uint32 pte, uint32 pfn)
{
uint32 i, gh = tlb_gh_mask (pte), tag = vpn & ~gh, vic = 0;
t_bool found_inv = FALSE;
for (i = 0; i < ITLB_SIZE; i++) {
    if ((itlb[i].tag == tag) && ((itlb[i].pte & PTE_ASM) || (itlb[i].asn == itlb_asn))) {
        alpha_utlb_inval_i_va (alpha_vpn_to_va (itlb[i].tag), itlb[i].gh_mask);
        itlb[i].pfn = pfn & ~gh;
        itlb[i].pte = (pte & PTE_MASK) ^ (PTE_FOR | PTE_FOW | PTE_FOE);
        itlb[i].gh_mask = (uint16) gh;
        alpha_utlb_inval_i_va (alpha_vpn_to_va (tag), gh);
        tlb_inval (&i_mini_tlb);
        return;
        }
    }
for (i = 0; i < ITLB_SIZE; i++) {
    if (itlb[i].tag == INV_TAG) { vic = i; found_inv = TRUE; break; }
    }
if (!found_inv) {
    vic = itlb_nlu & (ITLB_SIZE - 1u);
    alpha_utlb_inval_i_va (alpha_vpn_to_va (itlb[vic].tag), itlb[vic].gh_mask);
    itlb_nlu = (itlb_nlu + 1u) & (ITLB_SIZE - 1u);
    }
itlb[vic].tag = tag;
itlb[vic].asn = (uint8) itlb_asn;
itlb[vic].gh_mask = (uint16) gh;
itlb[vic].pfn = pfn & ~gh;
itlb[vic].pte = (pte & PTE_MASK) ^ (PTE_FOR | PTE_FOW | PTE_FOE);
alpha_utlb_inval_i_va (alpha_vpn_to_va (tag), gh);
tlb_inval (&i_mini_tlb);
}

void dtlb_load (uint32 vpn, uint32 pte, uint32 pfn)
{
uint32 i, gh = tlb_gh_mask (pte), tag = vpn & ~gh, vic = 0;
t_bool found_inv = FALSE;
for (i = 0; i < DTLB_SIZE; i++) {
    if ((dtlb[i].tag == tag) && ((dtlb[i].pte & PTE_ASM) || (dtlb[i].asn == dtlb_asn))) {
        alpha_utlb_inval_d_va (alpha_vpn_to_va (dtlb[i].tag), dtlb[i].gh_mask);
        dtlb[i].pfn = pfn & ~gh;
        dtlb[i].pte = (pte & PTE_MASK) ^ (PTE_FOR | PTE_FOW | PTE_FOE);
        dtlb[i].gh_mask = (uint16) gh;
        alpha_utlb_inval_d_va (alpha_vpn_to_va (tag), gh);
        tlb_inval (&d_mini_tlb);
        return;
        }
    }
for (i = 0; i < DTLB_SIZE; i++) {
    if (dtlb[i].tag == INV_TAG) { vic = i; found_inv = TRUE; break; }
    }
if (!found_inv) {
    vic = dtlb_nlu & (DTLB_SIZE - 1u);
    alpha_utlb_inval_d_va (alpha_vpn_to_va (dtlb[vic].tag), dtlb[vic].gh_mask);
    dtlb_nlu = (dtlb_nlu + 1u) & (DTLB_SIZE - 1u);
    }
dtlb[vic].tag = tag;
dtlb[vic].asn = (uint8) dtlb_asn;
dtlb[vic].gh_mask = (uint16) gh;
dtlb[vic].pfn = pfn & ~gh;
dtlb[vic].pte = (pte & PTE_MASK) ^ (PTE_FOR | PTE_FOW | PTE_FOE);
alpha_utlb_inval_d_va (alpha_vpn_to_va (tag), gh);
tlb_inval (&d_mini_tlb);
}

void tlb_ia (uint32 flg)
{
if (flg & TLB_CI) itlb_reset ();
if (flg & TLB_CD) dtlb_reset ();
}

void tlb_iap (uint32 flg)
{
uint32 i;
if (flg & TLB_CI) {
    for (i = 0; i < ITLB_SIZE; i++)
        if (!(itlb[i].pte & PTE_ASM)) tlb_inval (&itlb[i]);
    tlb_inval (&i_mini_tlb);
    alpha_utlb_flush_i ();
    }
if (flg & TLB_CD) {
    for (i = 0; i < DTLB_SIZE; i++)
        if (!(dtlb[i].pte & PTE_ASM)) tlb_inval (&dtlb[i]);
    tlb_inval (&d_mini_tlb);
    alpha_utlb_flush_d ();
    }
}

void tlb_is (uint32 flg, uint32 vpn)
{
uint32 i;
if (flg & TLB_CI) {
    for (i = 0; i < ITLB_SIZE; i++) {
        if ((itlb[i].tag != INV_TAG) && ((vpn & ~((uint32) itlb[i].gh_mask)) == itlb[i].tag)) {
            alpha_utlb_inval_i_va (alpha_vpn_to_va (itlb[i].tag), itlb[i].gh_mask);
            tlb_inval (&itlb[i]);
            }
        }
    tlb_inval (&i_mini_tlb);
    }
if (flg & TLB_CD) {
    for (i = 0; i < DTLB_SIZE; i++) {
        if ((dtlb[i].tag != INV_TAG) && ((vpn & ~((uint32) dtlb[i].gh_mask)) == dtlb[i].tag)) {
            alpha_utlb_inval_d_va (alpha_vpn_to_va (dtlb[i].tag), dtlb[i].gh_mask);
            tlb_inval (&dtlb[i]);
            }
        }
    tlb_inval (&d_mini_tlb);
    }
}

uint32 tlb_set_cm (int32 cm)
{
if (cm >= 0)
    itlb_cm = dtlb_cm = ((uint32) cm) & 3u;
cm_eacc = ACC_E (itlb_cm);
cm_racc = ACC_R (dtlb_cm);
cm_wacc = ACC_W (dtlb_cm);
cm_macc = ACC_M (dtlb_cm);
alpha_ifetch_page.valid = 0u;
return dtlb_cm;
}

void itlb_set_cm (uint32 cm) { itlb_cm = cm & 3; cm_eacc = ACC_E (itlb_cm); alpha_ifetch_page.valid = 0u; }
void dtlb_set_cm (uint32 cm) { dtlb_cm = cm & 3; cm_racc = ACC_R (dtlb_cm); cm_wacc = ACC_W (dtlb_cm); cm_macc = ACC_M (dtlb_cm); }

t_bool dtlb_lookup_cons (uint32 vpn, uint32 *pfn_out)
{
TLBENT found;
if (!tlb_lookup (dtlb, &d_mini_tlb, DTLB_SIZE, vpn, dtlb_asn, &found))
    return FALSE;
*pfn_out = found.pfn | (vpn & found.gh_mask);
return TRUE;
}

t_stat cpu_show_tlb (FILE *of, UNIT *uptr, int32 val, CONST void *desc)
{
t_addr lo, hi;
uint32 lnt;
TLBENT *tlbp;
DEVICE *dptr;
CONST char *cptr = (CONST char *) desc;

lnt = (val)? DTLB_SIZE: ITLB_SIZE;
dptr = find_dev_from_unit (uptr);
if (dptr == NULL) return SCPE_IERR;
if (cptr) {
    cptr = get_range (dptr, cptr, &lo, &hi, 10, lnt, 0);
    if ((cptr == NULL) || (*cptr != 0)) return SCPE_ARG;
    }
else {
    lo = 0;
    hi = lnt - 1;
    }
tlbp = (val)? dtlb + lo: itlb + lo;

do {
    fprintf (of, "TLB %03d\tTAG=%02X/%08X, ", (uint32) lo, tlbp->asn, tlbp->tag);
    fprintf (of, "MASK=%X, INDX=%d, ", tlbp->gh_mask, tlbp->idx);
    fprintf (of, "PTE=%04X, PFN=%08X\n", tlbp->pte, tlbp->pfn);
    tlbp++;
    lo++;
    } while (lo <= hi);

return SCPE_OK;
}
void itlb_set_asn (uint32 asn) { itlb_asn = asn & ((1u << ITB_ASN_WIDTH) - 1); tlb_inval (&i_mini_tlb); alpha_ifetch_page.valid = 0u; }
void dtlb_set_asn (uint32 asn) { dtlb_asn = asn & ((1u << DTB_ASN_WIDTH) - 1); tlb_inval (&d_mini_tlb); }
void itlb_set_spage (uint32 sp) { itlb_spage = sp & 7; alpha_utlb_flush_i (); }
void dtlb_set_spage (uint32 sp) { dtlb_spage = sp & 7; alpha_utlb_flush_d (); }
