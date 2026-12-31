/* alpha_ev6_pal.c - Alpha 21264 (EV6) PAL mode simulator

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [EV6HRM] Alpha 21264/EV67 Hardware Reference Manual (DS-0027B-TE), Ch. 2 & 5.
   - [AARM3]  Alpha Architecture Reference Manual, 3rd Ed. (EC-QD2KC-TE).
*/

#include "alpha_defs.h"
#include "alpha_ev6_defs.h"
#include "sim_timer.h"

t_uint64 ev6_palshad[PALSHAD_SIZE] = { 0 };
t_uint64 ev6_palsave[PALSHAD_SIZE] = { 0 };
t_uint64 ev6_palbase = 0;
t_uint64 ev6_excaddr = 0;
t_uint64 ev6_ier = 0x7FFFC00000ULL;                     /* default all interrupts masked/off */
t_uint64 ev6_i_ctl = 0x00100000ULL;                     /* SDE=1 (bit 20) */
t_uint64 ev6_m_ctl = 0;
t_uint64 ev6_dc_ctl = 0;
t_uint64 ev6_dc_stat = 0;
t_uint64 ev6_va = 0;
t_uint64 ev6_va_form = 0;
t_uint64 ev6_iva_form = 0;
t_uint64 ev6_va_ctl = 0;
t_uint64 ev6_pctx = 0;
t_uint64 ev6_ld_lock = 0;

uint32 ev6_itb_tag = 0;
uint32 ev6_dtb_tag0 = 0;
uint32 ev6_dtb_tag1 = 0;
uint32 ev6_dtb_altmode = 0;
uint32 ev6_mm_stat = 0;
uint32 ev6_exc_sum = 0;
t_uint64 ev6_exc_mask = 0;
uint32 ev6_sirr = 0;
uint32 ev6_hw_int = 0;                                  /* bit 20=dev, bit 22=clk, etc. */
uint32 ev6_mchk = 0;
uint32 ev6_crd = 0;
uint32 ev6_pwrfl = 0;
uint32 ev6_sli = 0;
uint32 ev6_ipl = 0;
uint32 ev5_ipl = 0;                                     /* alias for alpha_cpu.c idle check */
uint32 ev6_va_lock = 0;
uint32 ev6_cc_off = 0;
const uint32 ast_map[4] = { 0x1, 0x3, 0x7, 0xF };

extern t_uint64 R[32];
extern t_uint64 PC;
extern t_uint64 trap_mask;
extern uint32 pal_mode, pal_type;
extern uint32 dmapen, fpen, cm_racc, cm_wacc;
extern uint32 itlb_cm, dtlb_cm;
extern uint32 itlb_asn, dtlb_asn;
extern uint32 itlb_spage, dtlb_spage;
extern uint32 arch_mask, impl_ver;
extern uint32 pcc_h, pcc_l, pcc_enb;
extern t_uint64 p1, p2;
extern uint32 ir;
extern jmp_buf save_env;

extern void itlb_load (uint32 vpn, uint32 pte, uint32 pfn);
extern void dtlb_load (uint32 vpn, uint32 pte, uint32 pfn);
extern void tlb_ia (uint32 flg);
extern void tlb_iap (uint32 flg);
extern void tlb_is (uint32 flg, uint32 vpn);
extern uint32 tlb_set_cm (int32 cm);
extern void dtlb_set_cm (uint32 cm);
extern void itlb_set_asn (uint32 asn);
extern void dtlb_set_asn (uint32 asn);
extern void itlb_set_spage (uint32 sp);
extern void dtlb_set_spage (uint32 sp);
extern t_uint64 trans_d (t_uint64 va, uint32 macc);

static t_stat ev6_palent (t_uint64 fpc, uint32 off);
static t_stat ev6_palent_d (t_uint64 fpc, uint32 off, uint32 sta);
uint32 pal_eval_intr (uint32 flag);

static t_stat ev6pal_reset (DEVICE *dptr)
{
(void) dptr;
ev6_sirr = 0;
ev6_hw_int = 0;
ev6_mchk = 0;
ev6_crd = 0;
ev6_pwrfl = 0;
ev6_sli = 0;
ev6_ipl = ev5_ipl = 0x1F;
ev6_ier = 0;
ev6_i_ctl = 0x00100000ULL;                              /* SDE=1 */
ev6_m_ctl = 0;
pcc_enb = 1;
ev6_va_ctl = 0;
ev6_pctx = 0;
return SCPE_OK;
}

UNIT ev6pal_unit = { UDATA (NULL, 0, 0) };

REG ev6pal_reg[] = {
    { HRDATA (PALBASE, ev6_palbase, 44) },
    { HRDATA (EXCADDR, ev6_excaddr, 64) },
    { HRDATA (IER, ev6_ier, 40) },
    { HRDATA (ICTL, ev6_i_ctl, 48) },
    { HRDATA (MCTL, ev6_m_ctl, 8) },
    { HRDATA (VACTL, ev6_va_ctl, 64) },
    { HRDATA (PCTX, ev6_pctx, 48) },
    { HRDATA (IPL, ev6_ipl, 5) },
    { HRDATA (SIRR, ev6_sirr, 15) },
    { HRDATA (HWINT, ev6_hw_int, 24) },
    { BRDATA (PALSHAD, ev6_palshad, 16, 64, PALSHAD_SIZE) },
    { NULL }
    };

static const char *ev6pal_description (DEVICE *dptr)
{
(void) dptr;
return "Alpha 21264 (EV6) PALmode hardware and IPRs";
}

DEVICE ev6pal_dev = {
    "EV6PAL", &ev6pal_unit, ev6pal_reg, NULL,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &ev6pal_reset,
    NULL, NULL, NULL,
    NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, &ev6pal_description
    };

void ev6_set_irq_pin (uint32 pin, t_bool active)
{
if (pin < 32u) {
    if (active) ev6_hw_int |= (1u << pin);
    else ev6_hw_int &= ~(1u << pin);
    alpha_irq_dirty = 1u;
    }
}

static t_bool ev6_sde_enabled (void)
{
return (ev6_i_ctl & 0x00100000ULL) != 0;
}

static uint32 ev6_ipl_from_ier (t_uint64 ier)
{
uint32 i;
if (ev6_palbase == 0x28000ULL) {
    if (!(ier & (1ULL << 32))) return 23;
    if (!(ier & (1ULL << 31))) return 22;
    if (!(ier & (1ULL << 30))) return 21;
    if (!(ier & (1ULL << 29))) return 20;
    for (i = 15; i >= 1; i--) {
        if (!(ier & (1ULL << (13 + i)))) return i;
        }
    return 0;
    }
if (ier & (1ULL << 29)) return 0;
if (ier & (1ULL << 31)) return 4;
return 7;
}

/* HW_MFPR (0x19) */
t_stat pal_19 (uint32 ir)
{
uint32 ra = I_GETRA (ir);
uint32 ipr = (ir >> 8) & 0xFFu;
t_uint64 val = 0;

if (!pal_mode) return STOP_NSPAL;
switch (ipr) {
    case EV6_EXC_ADDR:   val = ev6_excaddr; break;
    case EV6_IVA_FORM:   val = ev6_iva_form; break;
    case EV6_CM:         val = ((t_uint64) itlb_cm) << 3; break;
    case EV6_IER:        val = ev6_ier; break;
    case EV6_IER_CM:     val = (ev6_ier & ~0x18ULL) | (((t_uint64) itlb_cm) << 3); break;
    case EV6_SIRR:       val = ((t_uint64) ev6_sirr) << 14; break;
    case EV6_ISUM: {
        t_uint64 s = ((t_uint64) ev6_sirr) << 14;
        uint32 ast = (uint32) (((ev6_pctx >> 5) & (ev6_pctx >> 9) & ast_map[itlb_cm]) & 0xFu);
        if (ast & 1u) s |= (1ULL << 3);
        if (ast & 2u) s |= (1ULL << 4);
        if (ast & 4u) s |= (1ULL << 9);
        if (ast & 8u) s |= (1ULL << 10);
        if (ev6_hw_int & (1u << 20)) s |= (1ULL << 29);
        if (ev6_hw_int & (1u << 21)) s |= (1ULL << 30);
        if (ev6_hw_int & (1u << 22)) s |= (1ULL << 31);
        if (ev6_hw_int & (1u << 23)) s |= (1ULL << 32);
        val = s & ev6_ier;
        break;
        }
    case EV6_EXC_SUM:    val = ev6_exc_sum; break;
    case EV6_EXC_MASK:   val = ev6_exc_mask; break;
    case EV6_PAL_BASE:   val = ev6_palbase; break;
    case EV6_I_CTL:      val = ev6_i_ctl; break;
    case EV6_DTB_ASN0:   val = ((t_uint64) dtlb_asn) << 39; break;
    case EV6_DTB_ALTMODE:val = ev6_dtb_altmode; break;
    case EV6_MM_STAT:    val = ev6_mm_stat; break;
    case EV6_M_CTL:      val = ev6_m_ctl; break;
    case EV6_DC_CTL:     val = ev6_dc_ctl; break;
    case EV6_DC_STAT:    val = ev6_dc_stat; break;
    case EV6_CC:         val = (((t_uint64) pcc_h) << 32) | ((t_uint64) pcc_l); break;
    case EV6_CC_CTL:     val = (((t_uint64) pcc_enb) << 32) | ((t_uint64) pcc_l); break;
    case EV6_VA:         val = ev6_va; break;
    case EV6_VA_FORM:    val = ev6_va_form; break;
    case EV6_VA_CTL:     val = ev6_va_ctl; break;
    default:
        if (ipr >= EV6_PCTX_BASE && ipr <= EV6_PCTX_END)
            val = ev6_pctx;
        break;
    }
if (ra != 31u) R[ra] = val;
return SCPE_OK;
}

/* HW_MTPR (0x1D) */
t_stat pal_1d (uint32 ir)
{
uint32 rb = I_GETRB (ir);
uint32 ipr = (ir >> 8) & 0xFFu;
t_uint64 val = R[rb];

if (!pal_mode) return STOP_NSPAL;
switch (ipr) {
    case EV6_ITB_TAG:    ev6_itb_tag = VA_GETVPN (val); break;
    case EV6_ITB_PTE: {
        uint32 pfn = (uint32) (val >> 32);
        uint32 pte = (uint32) (val & PTE_MASK);
        itlb_load (ev6_itb_tag, pte, pfn);
        break;
        }
    case EV6_ITB_IAP:    tlb_iap (TLB_CI); break;
    case EV6_ITB_IA:     tlb_ia (TLB_CI); break;
    case EV6_ITB_IS:     tlb_is (TLB_CI, VA_GETVPN (val)); break;
    case EV6_EXC_ADDR:   ev6_excaddr = val; break;
    case EV6_CM:         tlb_set_cm ((uint32) ((val >> 3) & 3)); break;
    case EV6_IER:        ev6_ier = val; ev6_ipl = ev5_ipl = ev6_ipl_from_ier (val); break;
    case EV6_IER_CM:
        ev6_ier = val & ~0x18ULL;
        tlb_set_cm ((uint32) ((val >> 3) & 3));
        ev6_ipl = ev5_ipl = ev6_ipl_from_ier (ev6_ier);
        break;
    case EV6_SIRR:       ev6_sirr = (uint32) ((val >> 14) & 0x7FFF); break;
    case EV6_EXC_SUM:    ev6_exc_sum = 0; ev6_exc_mask = 0; break;
    case EV6_HW_INT_CLR: ev6_hw_int &= ~(uint32) ((val >> 9) & 0x00F00000u); break;
    case EV6_PAL_BASE:   ev6_palbase = val & EV6_PA_MASK; break;
    case EV6_I_CTL: {
        t_bool old_sde = ev6_sde_enabled ();
        t_bool new_sde = (val & 0x00100000ULL) != 0;
        if (pal_mode && old_sde != new_sde) {
            if (new_sde) { PAL_USE_SHADOW; }
            else { PAL_USE_MAIN; }
            }
        ev6_i_ctl = val;
        fpen = (uint32) ((val >> 2) & 1);
        itlb_set_spage ((itlb_spage & ~SPEN_48) | ((val & 0x40000000ULL) ? SPEN_48 : 0));
        break;
        }
    case EV6_DTB_TAG0:   ev6_dtb_tag0 = VA_GETVPN (val); break;
    case EV6_DTB_TAG1:   ev6_dtb_tag1 = VA_GETVPN (val); break;
    case EV6_DTB_PTE0: {
        uint32 pfn = (uint32) (val >> 32);
        uint32 pte = (uint32) (val & PTE_MASK);
        dtlb_load (ev6_dtb_tag0, pte, pfn);
        break;
        }
    case EV6_DTB_PTE1: {
        uint32 pfn = (uint32) (val >> 32);
        uint32 pte = (uint32) (val & PTE_MASK);
        dtlb_load (ev6_dtb_tag1, pte, pfn);
        break;
        }
    case EV6_DTB_IAP:    tlb_iap (TLB_CD); break;
    case EV6_DTB_IA:     tlb_ia (TLB_CD); break;
    case EV6_DTB_IS0:
    case EV6_DTB_IS1:    tlb_is (TLB_CD, VA_GETVPN (val)); break;
    case EV6_DTB_ASN0:
    case EV6_DTB_ASN1:   dtlb_set_asn ((uint32) ((val >> 39) & 0xFF)); break;
    case EV6_DTB_ALTMODE:ev6_dtb_altmode = (uint32) (val & 3); break;
    case EV6_M_CTL:
        ev6_m_ctl = val;
        itlb_set_spage ((uint32) ((val >> 1) & 3) | ((ev6_va_ctl & 1) ? SPEN_48 : 0));
        dtlb_set_spage ((uint32) ((val >> 1) & 3) | ((ev6_va_ctl & 1) ? SPEN_48 : 0));
        break;
    case EV6_DC_CTL:     ev6_dc_ctl = val; break;
    case EV6_DC_STAT:    ev6_dc_stat &= ~val; break;
    case EV6_VA_CTL:
        ev6_va_ctl = val;
        itlb_set_spage ((itlb_spage & 3) | ((val & 1) ? SPEN_48 : 0));
        dtlb_set_spage ((dtlb_spage & 3) | ((val & 1) ? SPEN_48 : 0));
        break;
    case EV6_CC:
        pcc_h = (uint32) ((val >> 32) & M32);
        break;
    case EV6_CC_CTL:
        pcc_l = (uint32) (val & 0xFFFFFFF0u);
        pcc_enb = (val & (1ULL << 32)) ? 1u : 0u;
        break;
    default:
        if (ipr >= EV6_PCTX_BASE && ipr <= EV6_PCTX_END) {
            /* [EV6HRM] Sec. 5.2.9: IPR 0x40..0x7F encodes field-select mask in ipr<4:0>:
             * bit 0 = ASN<46:39>, bit 1 = ASTER<8:5>, bit 2 = ASTRR<12:9>,
             * bit 3 = PPCE<1>, bit 4 = FPE<2>. Treat unmasked 0x40 as full write. */
            uint32 pmask = ipr & 0x1Fu;
            if (pmask == 0u) pmask = 0x1Fu;
            if (pmask & 0x01u) {
                ev6_pctx = (ev6_pctx & ~0x00007F8000000000ULL) | (val & 0x00007F8000000000ULL);
                itlb_set_asn ((uint32) ((val >> 39) & 0xFFu));
                dtlb_set_asn ((uint32) ((val >> 39) & 0xFFu));
                }
            if (pmask & 0x02u)
                ev6_pctx = (ev6_pctx & ~0x00000000000001E0ULL) | (val & 0x00000000000001E0ULL);
            if (pmask & 0x04u)
                ev6_pctx = (ev6_pctx & ~0x0000000000001E00ULL) | (val & 0x0000000000001E00ULL);
            if (pmask & 0x08u)
                ev6_pctx = (ev6_pctx & ~0x0000000000000002ULL) | (val & 0x0000000000000002ULL);
            if (pmask & 0x10u) {
                ev6_pctx = (ev6_pctx & ~0x0000000000000004ULL) | (val & 0x0000000000000004ULL);
                fpen = (uint32) ((val >> 2) & 1u);
                }
            }
        break;
    }
return SCPE_OK;
}

/* HW_LD (0x1B) */
t_stat pal_1b (uint32 ir)
{
uint32 ra = I_GETRA (ir);
uint32 rb = I_GETRB (ir);
t_uint64 va = R[rb] + SEXT_HW_LD_DSP (ir);
t_uint64 pa, dat;
uint32 acc;

if (!pal_mode) return STOP_NSPAL;
if (ir & HW_LS_VIRT) {
    acc = (ir & HW_LS_ALT) ? ACC_R (ev6_dtb_altmode) : cm_racc;
    pa = trans_d (va, acc);
    }
else pa = va & EV6_PA_MASK;

if (ir & HW_LS_QUAD) {
    if (pa & 7) ABORT1 (va, EXC_ALIGN);
    dat = ReadPQ (pa);
    }
else {
    if (pa & 3) ABORT1 (va, EXC_ALIGN);
    dat = SEXT_L_Q (ReadPL (pa));
    }
if (ir & HW_LS_LOCK) {
    ev6_ld_lock = pa;
    ev6_va_lock = 1;
    }
if (ra != 31u) R[ra] = dat;
return SCPE_OK;
}

/* HW_ST (0x1F) */
t_stat pal_1f (uint32 ir)
{
uint32 ra = I_GETRA (ir);
uint32 rb = I_GETRB (ir);
t_uint64 va = R[rb] + SEXT_HW_LD_DSP (ir);
t_uint64 pa;
uint32 acc;

if (!pal_mode) return STOP_NSPAL;
if (ir & HW_LS_VIRT) {
    acc = (ir & HW_LS_ALT) ? ACC_W (ev6_dtb_altmode) : cm_wacc;
    pa = trans_d (va, acc);
    }
else pa = va & EV6_PA_MASK;

if (ir & HW_LS_LOCK) {
    if (ir & HW_LS_QUAD) {
        if (pa & 7) ABORT1 (va, EXC_ALIGN);
        }
    else {
        if (pa & 3) ABORT1 (va, EXC_ALIGN);
        }
    if (ev6_va_lock && (ev6_ld_lock == pa)) {
        if (ir & HW_LS_QUAD) WritePQ (pa, R[ra]);
        else WritePL (pa, R[ra]);
        if (ra != 31u) R[ra] = 1;
        }
    else if (ra != 31u) R[ra] = 0;
    ev6_va_lock = 0;
    }
else {
    if (ir & HW_LS_QUAD) {
        if (pa & 7) ABORT1 (va, EXC_ALIGN);
        WritePQ (pa, R[ra]);
        }
    else {
        if (pa & 3) ABORT1 (va, EXC_ALIGN);
        WritePL (pa, R[ra]);
        }
    }
return SCPE_OK;
}

/* HW_RET (0x1E) */
t_stat pal_1e (uint32 ir)
{
uint32 rb = I_GETRB (ir);
t_uint64 target = R[rb];

if (!pal_mode) return STOP_NSPAL;
PC = target & ~3ULL;
if ((target & 1ULL) == 0) {
    pal_mode = 0;
    dmapen = 1;
    alpha_ifetch_page.valid = 0u;
    if (ev6_sde_enabled ()) {
        PAL_USE_MAIN;
        }
    }
ev6_va_lock = 0;
return SCPE_OK;
}

static t_uint64 ev6_build_va_form (t_uint64 va)
{
/* [EV6HRM] Sec. 5.2.3 & 5.2.15: preserve full 30-bit (43b VA) or 35-bit (48b VA) VPN. */
if (ev6_va_ctl & 1ULL)
    return (ev6_va_ctl & ~0x0000003FFFFFFFFFULL) | ((va >> 10) & 0x0000003FFFFFFFF8ULL);
return (ev6_va_ctl & ~0x00000001FFFFFFFFULL) | ((va >> 10) & 0x00000001FFFFFFF8ULL);
}

static t_stat ev6_palent (t_uint64 fpc, uint32 off)
{
ev6_excaddr = fpc | (pal_mode ? 1ULL : 0ULL);
if (off == PALO_ITBM)
    ev6_iva_form = ev6_build_va_form (fpc);
if (!pal_mode) {
    pal_mode = 1;
    dmapen = 0;
    alpha_ifetch_page.valid = 0u;
    if (ev6_sde_enabled ()) {
        PAL_USE_SHADOW;
        }
    }
PC = (ev6_palbase + off) & EV6_PA_MASK;
return SCPE_OK;
}

static t_stat ev6_palent_d (t_uint64 fpc, uint32 off, uint32 sta)
{
ev6_va = p1;
ev6_mm_stat = sta | ((ir >> (I_V_RA - 6)) & 0x1FFC0u);
if (off == PALO_DTBM_S)
    ev6_va_form = ev6_build_va_form (p1);
return ev6_palent (fpc, off);
}

t_stat pal_proc_excp (uint32 type)
{
uint32 rw = type & 3u;
uint32 kind = type & ~3u;
uint32 mm_sta = (rw == EXC_W) ? 1u : 0u;
if (kind == EXC_ACV || kind == EXC_BVA) mm_sta |= 2u;
else if (kind == EXC_FOX) {
    if (rw == EXC_R) mm_sta |= 4u;
    else mm_sta |= 8u;
    }
switch (type) {
    case EXC_TBM + EXC_E:  return ev6_palent (PC, PALO_ITBM);
    case EXC_ACV + EXC_E:
    case EXC_FOX + EXC_E:
    case EXC_BVA + EXC_E:  return ev6_palent_d (PC, PALO_IACV, mm_sta);
    case EXC_TBM + EXC_R:
    case EXC_TBM + EXC_W:  return ev6_palent_d (PC - 4, PALO_DTBM_S, mm_sta);
    case EXC_FOX + EXC_R:
    case EXC_FOX + EXC_W:
    case EXC_ACV + EXC_R:
    case EXC_ACV + EXC_W:
    case EXC_TNV + EXC_R:
    case EXC_TNV + EXC_W:
    case EXC_BVA + EXC_R:
    case EXC_BVA + EXC_W:  return ev6_palent_d (PC - 4, PALO_DFLT, mm_sta);
    case EXC_ALIGN: {
        uint32 op = I_GETOP (ir);
        uint32 sta = ((op == OP_STW) || (op == OP_STB) ||
                      ((op >= OP_STF) && (op <= OP_STT)) ||
                      ((op >= OP_STL) && (op <= OP_STQ_C)) ||
                      (op == OP_PAL1F)) ? 1u : 0u;
        return ev6_palent_d (PC - 4, PALO_ALGN, sta);
        }
    case EXC_RSVI:         return ev6_palent (PC - 4, PALO_RSVI);
    case EXC_FPDIS:        return ev6_palent (PC - 4, PALO_FDIS);
    default:        return STOP_INVABO;
    }
}

t_stat pal_proc_trap (uint32 type)
{
ev6_exc_sum = type;
ev6_exc_mask = trap_mask;
return ev6_palent (PC, PALO_TRAP);
}

uint32 pal_eval_intr (uint32 flag)
{
uint32 i, ast;
(void) flag;
if (pal_mode) return 0;
if ((ev6_hw_int & (1u << 23)) && (ev6_ier & (1ULL << 32))) return 23u;
if ((ev6_hw_int & (1u << 22)) && (ev6_ier & (1ULL << 31))) return 22u;
if ((ev6_hw_int & (1u << 21)) && (ev6_ier & (1ULL << 30))) return 21u;
if ((ev6_hw_int & (1u << 20)) && (ev6_ier & (1ULL << 29))) return 20u;
for (i = 15; i >= 2; i--) {
    if ((ev6_sirr & (1u << (i - 1))) && (ev6_ier & (1ULL << (13 + i))))
        return i;
    }
ast = (uint32) (((ev6_pctx >> 5) & (ev6_pctx >> 9) & ast_map[itlb_cm]) & 0xFu);
if (((ast & 1u) && (ev6_ier & (1ULL << 3))) ||
    ((ast & 2u) && (ev6_ier & (1ULL << 4))) ||
    ((ast & 4u) && (ev6_ier & (1ULL << 9))) ||
    ((ast & 8u) && (ev6_ier & (1ULL << 10))))
    return IPL_AST;
if ((ev6_sirr & 1u) && (ev6_ier & (1ULL << 14))) return 1u;
return 0;
}

t_stat pal_proc_intr (uint32 type)
{
(void) type;
return ev6_palent (PC, PALO_INTR);
}

/* Backing host pointer for CALL_PAL RDUNIQUE/WRUNIQUE (0x9E/0x9F) JIT inlining. */
t_uint64 *alpha_pal_unique_ptr (t_uint64 **aux_out)
{
if (aux_out)
    *aux_out = NULL;
/* EV6 OSF/1 PALcode (PA 0x20000): PCB_UNIQUE($23) at ev6_palshad[7] + 0x20 */
if (ev6_palbase == 0x20000ULL && ev6_palshad[7] != 0ULL &&
    ((ev6_palshad[7] & 7ULL) == 0ULL) &&
    ADDR_IS_MEM (ev6_palshad[7] + 0x20ULL) &&
    ADDR_IS_MEM (ev6_palbase + 0x3780ULL) &&
    M[(ev6_palbase + 0x3780ULL) >> 3] != 0ULL) {
    return (t_uint64 *) ((uint8 *) M + ev6_palshad[7] + 0x20ULL);
    }
/* EV6 OpenVMS PALcode (PA 0x28000): VMS_SCR_OFF (0x1000) + VMS_SCR_UNIQUE (0x58) */
if (ev6_palbase == 0x28000ULL && ADDR_IS_MEM (ev6_palbase + 0x1058ULL) &&
    ADDR_IS_MEM (ev6_palbase + 0x3780ULL) &&
    M[(ev6_palbase + 0x3780ULL) >> 3] != 0ULL) {
    return (t_uint64 *) ((uint8 *) M + ev6_palbase + 0x1058ULL);
    }
return NULL;
}

extern t_bool srm_try_ccb (void);

t_stat pal_proc_inst (uint32 fnc)
{
if (pal_mode && (fnc == 0)) return STOP_HALT;
if ((fnc == 0x3Eu) && sim_idle_enab && !pal_eval_intr (1)) {
    alpha_smp_idle_wait (alpha_smp_cur_vcpu (), 1000u);
    sim_interval = 0;
    }
if (fnc == 0x09u) {
    t_bool ccb_ok;
    if (alpha_ncpus > 1u) pthread_mutex_lock (&alpha_io_lock);
    ccb_ok = srm_try_ccb ();
    if (alpha_ncpus > 1u) pthread_mutex_unlock (&alpha_io_lock);
    if (ccb_ok)
        return SCPE_OK;
    }
if ((fnc & 0xFFu) < 0x80u) {
    if (itlb_cm != MODE_K && !pal_mode) return ev6_palent (PC - 4, PALO_RSVI);
    return ev6_palent (PC, PALO_CALLPR + ((fnc & 0x3Fu) << 6));
    }
return ev6_palent (PC, PALO_CALLUNPR + ((fnc & 0x3Fu) << 6));
}

extern t_bool alpha_vga_console_graphics (void);

void pal_srom_init (t_uint64 entry, t_uint64 memsize)
{
const ALPHA_CPUTAB *m = &alpha_cpu_tab[(cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u];
entry = entry & ~((t_uint64) 3);
PC = entry;
pal_mode = 1;
dmapen = 0;
alpha_utlb_flush ();
ev6_palbase = entry & EV6_PA_MASK;
ev6_ipl = ev5_ipl = IPL_1F;
ev6_ier = 0;
ev6_i_ctl = 0x00100000ULL;                              /* SDE=1 */
ev6_va_ctl = 0;
ev6_m_ctl = 0;
fpen = 1;
ev6_va_lock = 0;
pcc_enb = 1;
tlb_set_cm (MODE_K);
itlb_set_asn (0);
dtlb_set_asn (0);
itlb_set_spage (0);
dtlb_set_spage (0);
tlb_ia (TLB_CI | TLB_CD | TLB_CA);
arch_mask = m->amask;
impl_ver = m->implver;
R[16] = m->cpu_type;                                    /* a0: EV6/EV67/EV68CB CPU type */
R[17] = memsize;                                        /* a1: good mem size */
R[18] = (cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u;   /* a2: sys context (bits 7:0=model, bit 8=SRM graphics CTB) */
if (alpha_vga_console_graphics ())
    R[18] |= 0x100ULL;
R[19] = m->cycle_ps;                                    /* a3: cycle time (ps) */
}

t_stat fprint_pal_hwre (FILE *of, uint32 inst)
{
uint32 op = I_GETOP (inst);
uint32 ra = I_GETRA (inst);
uint32 rb = I_GETRB (inst);

switch (op) {
    case OP_PAL19:
        fprintf (of, "HW_MFPR R%d,%02X", ra, (inst >> 8) & 0xFFu);
        return -3;
    case OP_PAL1D:
        fprintf (of, "HW_MTPR R%d,%02X", rb, (inst >> 8) & 0xFFu);
        return -3;
    case OP_PAL1B:
    case OP_PAL1F:
        fprintf (of, "%s R%d,%03X(R%d)", (op == OP_PAL1B)? "HW_LD": "HW_ST",
                 ra, inst & HW_LD_DSP, rb);
        return -3;
    case OP_PAL1E:
        fprintf (of, "HW_RET%s (R%d)", (inst & 0x8000u)? "/STALL": "", rb);
        return -3;
    default:
        return SCPE_ARG;
    }
}

t_stat parse_pal_hwre (CONST char *cptr, t_value *inst)
{
(void) cptr;
(void) inst;
return SCPE_ARG;
}
