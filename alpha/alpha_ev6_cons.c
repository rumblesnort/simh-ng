/* alpha_ev6_cons.c - Alpha console support routines for EV6 (21264)

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_defs.h"
#include "alpha_ev6_defs.h"

t_uint64 srm_ptbr = 1;

extern uint32 dtlb_spage;
extern uint32 pal_type;
extern t_uint64 *M;
extern t_uint64 ev6_palbase;
extern t_uint64 ev6_va_ctl;
extern t_uint64 ev6_palshad[];
extern t_uint64 R[32];
extern uint32 pal_mode;
extern UNIT cpu_unit;

static t_bool l_ReadPQ (t_uint64 pa, t_uint64 *dat)
{
if (ADDR_IS_MEM (pa)) {
    *dat = M[pa >> 3];
    return TRUE;
    }
return FALSE;
}

uint32 srm_vtop (t_uint64 va, t_uint64 *pte)
{
t_uint64 l1_idx, l2_idx, l3_idx, l1_pte, l2_pte, l3_pte, ptbr;

if (srm_ptbr == 1) {
    if (ev6_palbase == 0x28000ULL) {
        if (!l_ReadPQ (0x29018ULL, &ptbr) || (ptbr == 0)) {
            t_uint64 pcb_pa = (pal_mode ? R[23] : ev6_palshad[7]) & EV6_PA_MASK;
            t_uint64 ptbr_pfn = 0;
            if (!l_ReadPQ (pcb_pa + 0x20ULL, &ptbr_pfn)) return EXC_TNV;
            ptbr = (ptbr_pfn << VA_N_OFF) & EV6_PA_MASK;
            }
        }
    else {
        t_uint64 pcb_pa = (pal_mode ? R[23] : ev6_palshad[7]) & EV6_PA_MASK;
        t_uint64 ptbr_pfn = 0;
        if (!l_ReadPQ (pcb_pa + 0x10ULL, &ptbr_pfn)) return EXC_TNV;
        ptbr = (ptbr_pfn << VA_N_OFF) & EV6_PA_MASK;
        }
    }
else ptbr = srm_ptbr;
l1_idx = (va >> (VA_N_OFF + 2 * VA_N_LVL)) & VA_M_LVL;
if (!l_ReadPQ (ptbr + (l1_idx << 3), &l1_pte) || !(l1_pte & PTE_V)) return EXC_TNV;
l2_idx = (va >> (VA_N_OFF + VA_N_LVL)) & VA_M_LVL;
if (!l_ReadPQ (PHYS_ADDR (l1_pte >> 32, l2_idx << 3), &l2_pte) || !(l2_pte & PTE_V)) return EXC_TNV;
l3_idx = (va >> VA_N_OFF) & VA_M_LVL;
if (!l_ReadPQ (PHYS_ADDR (l2_pte >> 32, l3_idx << 3), &l3_pte) || !(l3_pte & PTE_V)) return EXC_TNV;
*pte = l3_pte;
return 0;
}

extern t_bool dtlb_lookup_cons (uint32 vpn, uint32 *pfn_out);

t_uint64 trans_c (t_uint64 va)
{
uint32 va_sext = VA_GETSEXT (va);
uint32 vpn = VA_GETVPN (va);
t_uint64 pte64;
uint32 exc, pfn;

if ((va_sext != 0) && (va_sext != VA_M_SEXT))
    return M64;
if ((dtlb_spage & SPEN_43) && (VPN_GETSP43 (vpn) == 2))
    return ((va & (1ULL << 40)) << 3) | (va & 0x000000FFFFFFFFFFULL);
if ((dtlb_spage & SPEN_32) && (VPN_GETSP32 (vpn) == 0x1FFE))
    return (va & SP32_MASK);
if (dtlb_lookup_cons (vpn, &pfn))
    return PHYS_ADDR (pfn, va);
exc = srm_vtop (va, &pte64);
if (exc || ((pte64 & PTE_V) == 0))
    return M64;
pfn = (uint32) (pte64 >> 32) & M32;
return PHYS_ADDR (pfn, va);
}
