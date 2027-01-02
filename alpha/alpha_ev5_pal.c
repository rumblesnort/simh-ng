/* alpha_ev5_pal.c - Alpha EV5 PAL mode simulator

   Copyright (c) 2003-2006, Robert M Supnik

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
   ROBERT M SUPNIK BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   Except as contained in this notice, the name of Robert M Supnik shall not be
   used in advertising or otherwise to promote the sale, use or other dealings
   in this Software without prior written authorization from Robert M Supnik.

   EV5 was the second generation Alpha CPU.  It was a four-way, in order issue
   CPU with onchip primary instruction and data caches, an onchip second level
   cache, and support for an offchip third level cache.  EV56 was a shrink, with
   added support for byte and word operations.  PCA56 was a version of EV56
   without the onchip second level cache.  PCA57 was a shrink of PCA56.

   EV5 includes the usual five PALcode instructions:

        HW_LD           PALcode load
        HW_ST           PALcode store
        HW_MTPR         PALcode move to internal processor register
        HW_MFPR         PALcode move from internal processor register
        HW_REI          PALcode return

   PALcode instructions can only be issued in PALmode, or in kernel mode
   if the appropriate bit is set in ICSR.

   EV5 implements 8 "PAL shadow" registers, which replace R8-R14, R25 in
   PALmode without save/restore; and 24 "PAL temporary" registers.

   Internal registers fall into three groups: IBox IPRs, MBox IPRs, and
   PAL temporaries.
*/

#include "alpha_defs.h"
#include "alpha_ev5_defs.h"
#include "sim_timer.h"

t_uint64 ev5_palshad[PALSHAD_SIZE] = { 0 };             /* PAL shadow reg */
t_uint64 ev5_palsave[PALSHAD_SIZE] = { 0 };             /* PAL save main */
t_uint64 ev5_paltemp[PALTEMP_SIZE] = { 0 };             /* PAL temps */
t_uint64 ev5_palbase = 0;                               /* PALcode base */
t_uint64 ev5_excaddr = 0;                               /* exception address */
uint32 ev5_exc_sum = 0;                                 /* latched EXC_SUM */
t_uint64 ev5_exc_mask = 0;                              /* latched EXC_MASK */
t_uint64 ev5_isr = 0;                                   /* intr summary */
t_uint64 ev5_icsr = 0;                                  /* IBox control */
t_uint64 ev5_itb_pte = 0;                               /* ITLB pte */
t_uint64 ev5_itb_pte_temp = 0;                          /* ITLB readout */
t_uint64 ev5_ivptbr = 0;                                /* IBox virt ptbl */
t_uint64 ev5_iva_form = 0;                              /* Ibox fmt'd VA */
t_uint64 ev5_va = 0;                                    /* Mbox VA */
t_uint64 ev5_mvptbr = 0;                                /* Mbox virt ptbl */
t_uint64 ev5_va_form = 0;                               /* Mbox fmt'd VA */
t_uint64 ev5_dtb_pte = 0;                               /* DTLB pte */
t_uint64 ev5_dtb_pte_temp = 0;                          /* DTLB readout */
t_uint64 ev5_dc_test_tag = 0;                           /* Dcache test tag */
t_uint64 ev5_dc_test_tag_temp = 0;                      /* Dcache tag readout */
/* EV56 Cbox L2 Scache & Off-Chip L3 B-Cache Module State ([EV5HRM] Sec. 5.3) */
t_uint64 ev5_sc_ctl = 0x0000000000000007ULL;            /* L2 Scache enabled (sets 0..2) */
t_uint64 ev5_sc_stat = 0;
t_uint64 ev5_sc_addr = 0;
t_uint64 ev5_bc_ctl = BC_CTL_BC_EN;                     /* L3 B-Cache enabled */
t_uint64 ev5_bc_cfg = 0x0000000000000012ULL;            /* 2MB L3 B-Cache (Miata default) */
t_uint64 ev5_bc_tag = 0;
t_uint64 ev5_ei_addr = 0;
t_uint64 ev5_ei_stat = 0x00000000F0000000ULL;           /* Clean no-error status */
t_uint64 ev5_fill_syn = 0;
t_uint64 ev5_ld_lock = 0;
uint32 bcache_size_mb = 2;                              /* 0 (none), 1, 2, or 4 MB */
t_uint64 bcache_hits = 0;
t_uint64 bcache_misses = 0;
t_uint64 bcache_flushes = 0;
uint32 ev5_itb_tag = 0;                                 /* ITLB tag (vpn) */
uint32 ev5_dtb_tag = 0;                                 /* DTLB tag (vpn) */
uint32 ev5_icperr = 0;                                  /* Icache par err */
uint32 ev5_mm_stat = 0;                                 /* MBox fault code */
uint32 ev5_mcsr = 0;                                    /* MBox control */
uint32 ev5_alt_mode = 0;                                /* MBox alt mode */
uint32 ev5_dc_mode = 0;                                 /* Dcache mode */
uint32 ev5_dcperr = 0;                                  /* Dcache par err */
uint32 ev5_dc_test_ctl = 0;                             /* Dcache test ctrl */
uint32 ev5_maf_mode = 0;                                /* MAF mode */
uint32 ev5_va_lock = 0;                                 /* VA lock flag */
uint32 ev5_mchk = 0;                                    /* machine check pin */
uint32 ev5_sli = 0;                                     /* serial line intr */
uint32 ev5_crd = 0;                                     /* corr read data pin */
uint32 ev5_pwrfl = 0;                                   /* power fail pin */
uint32 ev5_ipl = 0;                                     /* ipl */
uint32 ev5_sirr = 0;                                    /* software int req */
uint32 ev5_astrr = 0;                                   /* AST requests */
uint32 ev5_asten = 0;                                   /* AST enables */
uint32 ev5_sl_xmit = 0;                                 /* SROM serial xmit */
uint32 ev5_sl_rcv = 0;                                  /* SROM serial rcv */
uint32 ev5_sl_cnt = 0;                                  /* SROM bit counter */
const uint32 ast_map[4] = { 0x1, 0x3, 0x7, 0xF };

t_stat ev5_palent (t_uint64 fpc, uint32 off);
uint32 pal_eval_intr (uint32 flag);
t_stat ev5_palent_d (t_uint64 fpc, uint32 off, uint32 sta);
t_stat pal_proc_reset_hwre (DEVICE *dptr);
t_stat pal_proc_intr_ev5 (uint32 lvl);
uint32 pal_eval_intr_ev5 (uint32 flag);

extern t_uint64 R[32];
extern t_uint64 PC;
extern t_uint64 trap_mask;
extern t_uint64 p1;
extern uint32 ir;
extern uint32 vax_flag, lock_flag;
extern uint32 fpen;
extern uint32 pcc_h, pcc_l, pcc_enb;
extern uint32 trap_summ;
extern uint32 arch_mask, impl_ver;
extern uint32 pal_mode, pal_type;
extern uint32 int_req[IPL_HLVL];
extern uint32 itlb_cm, dtlb_cm;
extern uint32 itlb_asn, dtlb_asn;
extern uint32 itlb_spage, dtlb_spage;
extern jmp_buf save_env;
extern uint32 pal_type;
extern t_uint64 pcq[PCQ_SIZE];                          /* PC queue */
extern int32 pcq_p;                                     /* PC queue ptr */

extern int32 parse_reg (const char *cptr);

/* EV5PAL data structures

   ev5pal_dev   device descriptor
   ev5pal_unit  unit
   ev5pal_reg   register list
*/

UNIT ev5pal_unit = { UDATA (NULL, 0, 0) };

REG ev5pal_reg[] = {
    { BRDATA (PALSHAD, ev5_palshad, 16, 64, PALSHAD_SIZE) },
    { BRDATA (PALSAVE, ev5_palsave, 16, 64, PALSHAD_SIZE) },
    { BRDATA (PALTEMP, ev5_paltemp, 16, 64, PALTEMP_SIZE) },
    { HRDATA (PALBASE, ev5_palbase, 64) },
    { HRDATA (EXCADDR, ev5_excaddr, 64) },
    { HRDATA (IPL, ev5_ipl, 5) },
    { HRDATA (SIRR, ev5_sirr, 15) },
    { HRDATA (ASTRR, ev5_astrr, 4) },
    { HRDATA (ASTEN, ev5_asten, 4) },
    { HRDATA (ISR, ev5_isr, 35) },
    { HRDATA (ICSR, ev5_icsr, 40) },
    { HRDATA (ITB_TAG, ev5_itb_tag, 32) },
    { HRDATA (ITB_PTE, ev5_itb_pte, 64) },
    { HRDATA (ITB_PTE_TEMP, ev5_itb_pte_temp, 64) },
    { HRDATA (IVA_FORM, ev5_iva_form, 64) },
    { HRDATA (IVPTBR, ev5_ivptbr, 64) },
    { HRDATA (ICPERR_STAT, ev5_icperr, 14) },
    { HRDATA (VA, ev5_va, 64) },
    { HRDATA (VA_FORM, ev5_va_form, 64) },
    { HRDATA (MVPTBR, ev5_mvptbr, 64) },
    { HRDATA (MM_STAT, ev5_mm_stat, 17) },
    { HRDATA (MCSR, ev5_mcsr, 6) },
    { HRDATA (ALTMODE, ev5_alt_mode, 2) },
    { HRDATA (DTB_TAG, ev5_dtb_tag, 32) },
    { HRDATA (DTB_PTE, ev5_dtb_pte, 64) },
    { HRDATA (DTB_PTE_TEMP, ev5_dtb_pte_temp, 64) },
    { HRDATA (DC_MODE, ev5_dc_mode, 4) },
    { HRDATA (DC_PERR_STAT, ev5_dcperr, 6) },
    { HRDATA (DC_TEST_CTL, ev5_dc_test_ctl, 13) },
    { HRDATA (DC_TEST_TAG, ev5_dc_test_tag, 39) },
    { HRDATA (DC_TEST_TAG_TEMP, ev5_dc_test_tag_temp, 39) },
    { HRDATA (MAF_MODE, ev5_maf_mode, 8) },
    { FLDATA (VA_LOCK, ev5_va_lock, 0) },
    { FLDATA (MCHK, ev5_mchk, 0) },
    { FLDATA (CRD, ev5_crd, 0) },
    { FLDATA (PWRFL, ev5_pwrfl, 0) },
    { FLDATA (SLI, ev5_sli, 0) },
    { HRDATA (SL_XMIT, ev5_sl_xmit, 8) },
    { HRDATA (SL_RCV, ev5_sl_rcv, 8) },
    { NULL }
    };

static const char *ev5pal_description (DEVICE *dptr)
{
(void) dptr;
return "Alpha EV5/EV56 PALcode IPRs, HW_MFPR/HW_MTPR, and SRM/OSF1/VMS PAL engine";
}

static MTAB ev5pal_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "EV5/EV56 PALcode IPR engine", NULL,
      NULL, NULL, NULL, "Display PALcode engine description" },
    { 0 }
    };

DEVICE ev5pal_dev = {
    "EV5PAL", &ev5pal_unit, ev5pal_reg, ev5pal_mod,
    1, 16, 1, 1, 16, 8,
    NULL, NULL, &pal_proc_reset_hwre,
    NULL, NULL, NULL,
    NULL, 0, 0, NULL, NULL, NULL,
    NULL, NULL, NULL, &ev5pal_description
    };

/* L3 B-Cache Module Device & EV56 Cbox MMIO CSRs (PA 0xFFFFF00000..0xFFFFF003FF) */

static void bcache_sync_cfg (void)
{
uint32 sz_code = 0;
if (bcache_size_mb == 1) sz_code = 1;
else if (bcache_size_mb == 2) sz_code = 2;
else if (bcache_size_mb == 4) sz_code = 3;
ev5_bc_cfg = (ev5_bc_cfg & ~BC_CFG_SZ_MASK) | sz_code;
if (bcache_size_mb == 0)
    ev5_bc_ctl &= ~BC_CTL_BC_EN;
else
    ev5_bc_ctl |= BC_CTL_BC_EN;
}

t_bool bcache_rd (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
uint32 off = (uint32) (pa - CBOX_BASE);
t_uint64 r = 0;

if ((off & ~0x3F8u) != 0) {
    *val = 0;
    return TRUE;
    }
switch (off & 0x3F8u) {
    case CBOX_FILL_SYN: r = ev5_fill_syn; break;
    case CBOX_SC_CTL:   r = ev5_sc_ctl; break;
    case CBOX_SC_STAT:  r = ev5_sc_stat; break;
    case CBOX_BC_TAG:   r = ev5_bc_tag; break;
    case CBOX_BC_CTL:   r = ev5_bc_ctl; break;
    case CBOX_EI_ADDR:  r = ev5_ei_addr; break;
    case CBOX_EI_STAT:  r = ev5_ei_stat; break;
    case CBOX_SC_ADDR:  r = ev5_sc_addr; break;
    case CBOX_BC_CFG:   r = ev5_bc_cfg; break;
    case CBOX_LD_LOCK:  r = ev5_ld_lock; break;
    default:            r = 0; break;
    }
switch (lnt) {
    case L_BYTE: *val = (r >> ((pa & 7u) * 8u)) & M8; break;
    case L_WORD: *val = (r >> ((pa & 6u) * 8u)) & M16; break;
    case L_LONG: *val = (pa & 4u)? ((r >> 32) & M32): (r & M32); break;
    default:     *val = r; break;
    }
return TRUE;
}

t_bool bcache_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
uint32 off = (uint32) (pa - CBOX_BASE) & 0x3F8u;
t_uint64 v = val;
(void) lnt;

switch (off) {
    case CBOX_SC_CTL:
        ev5_sc_ctl = v & 0x000000000000FFFFULL;
        if (v & 0x100u) bcache_flushes++;
        break;
    case CBOX_SC_STAT:
        ev5_sc_stat &= ~(v & 0x000000000000FFFFULL);
        break;
    case CBOX_BC_TAG:
        /* Latch L3 tag probe address; report valid/hit status when B-cache enabled */
        ev5_bc_tag = (bcache_size_mb > 0 && (ev5_bc_ctl & BC_CTL_BC_EN))?
            ((v & ~0x3Full) | 0x01u): (v & ~0x3Full);
        if (bcache_size_mb > 0 && (ev5_bc_ctl & BC_CTL_BC_EN))
            bcache_hits++;
        else
            bcache_misses++;
        break;
    case CBOX_BC_CTL:
        ev5_bc_ctl = v & 0x000000000FFFFFFFULL;
        if (bcache_size_mb == 0)
            ev5_bc_ctl &= ~BC_CTL_BC_EN;
        break;
    case CBOX_EI_STAT:
        ev5_ei_stat &= ~(v & EI_STAT_W1C);
        break;
    case CBOX_BC_CFG:
        ev5_bc_cfg = v;
        bcache_sync_cfg ();
        break;
    default:
        break;
    }
return TRUE;
}

static t_stat bcache_set_size (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
bcache_size_mb = (uint32) val;
bcache_sync_cfg ();
return SCPE_OK;
}

static t_stat bcache_show_cfg (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
if (bcache_size_mb == 0)
    fprintf (st, "L3 B-Cache disabled (no module installed)");
else
    fprintf (st, "%uMB L3 B-Cache module (BC_CTL=0x%llX, BC_CFG=0x%llX, %s)",
             bcache_size_mb,
             (unsigned long long) ev5_bc_ctl,
             (unsigned long long) ev5_bc_cfg,
             (ev5_bc_ctl & BC_CTL_BC_EN)? "enabled": "bypassed");
return SCPE_OK;
}

static t_stat bcache_reset (DEVICE *dptr)
{
(void) dptr;
ev5_sc_ctl = 0x0000000000000007ULL;
ev5_sc_stat = 0;
ev5_sc_addr = 0;
ev5_ei_addr = 0;
ev5_ei_stat = 0x00000000F0000000ULL;
ev5_fill_syn = 0;
ev5_bc_tag = 0;
ev5_bc_cfg = 0x0000000000000010ULL;
bcache_sync_cfg ();
bcache_hits = 0;
bcache_misses = 0;
bcache_flushes = 0;
return SCPE_OK;
}

static DIB bcache_dib = { CBOX_BASE, CBOX_END, &bcache_rd, &bcache_wr, 0 };
static UNIT bcache_unit = { UDATA (NULL, 0, 0) };

static REG bcache_reg[] = {
    { DRDATA (SIZE_MB, bcache_size_mb, 4) },
    { HRDATA (BC_CTL, ev5_bc_ctl, 64) },
    { HRDATA (BC_CFG, ev5_bc_cfg, 64) },
    { HRDATA (BC_TAG, ev5_bc_tag, 64) },
    { HRDATA (SC_CTL, ev5_sc_ctl, 64) },
    { HRDATA (SC_STAT, ev5_sc_stat, 64) },
    { HRDATA (SC_ADDR, ev5_sc_addr, 64) },
    { HRDATA (EI_STAT, ev5_ei_stat, 64) },
    { HRDATA (EI_ADDR, ev5_ei_addr, 64) },
    { HRDATA (FILL_SYN, ev5_fill_syn, 64) },
    { DRDATA (HITS, bcache_hits, 64), REG_RO },
    { DRDATA (MISSES, bcache_misses, 64), REG_RO },
    { DRDATA (FLUSHES, bcache_flushes, 64), REG_RO },
    { NULL }
    };

static const char *bcache_description (DEVICE *dptr)
{
(void) dptr;
return "Digital PWS Miata L3 B-Cache SSRAM module & EV56 Cbox CSRs (NONE/1MB/2MB/4MB)";
}

static MTAB bcache_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "CFG", NULL,
      NULL, &bcache_show_cfg, NULL, "Display L3 B-Cache configuration" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NONE",
      &bcache_set_size, NULL, NULL, "Remove L3 B-Cache module (0MB)" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "1M",
      &bcache_set_size, NULL, NULL, "Install 1MB L3 B-Cache module" },
    { MTAB_XTD|MTAB_VDV, 2, NULL, "2M",
      &bcache_set_size, NULL, NULL, "Install 2MB L3 B-Cache module (Miata default)" },
    { MTAB_XTD|MTAB_VDV, 4, NULL, "4M",
      &bcache_set_size, NULL, NULL, "Install 4MB L3 B-Cache module" },
    { 0 }
    };

DEVICE bcache_dev = {
    "BCACHE", &bcache_unit, bcache_reg, bcache_mod,
    1, 16, 12, 8, 16, 64,
    NULL, NULL, &bcache_reset,
    NULL, NULL, NULL,
    &bcache_dib, DEV_DIB | DEV_DISABLE, 0, NULL, NULL, NULL,
    NULL, NULL, NULL, &bcache_description
    };

/* EV5 interrupt dispatch - reached from top of instruction loop -
   dispatch to PALcode */

t_stat pal_proc_intr (uint32 lvl)
{
return ev5_palent (PC, PALO_INTR);
}

/* EV5 trap dispatch - reached from bottom of instruction loop -
   trap_mask and trap_summ are set up correctly - dispatch to PALcode */

t_stat pal_proc_trap (uint32 summ)
{
ev5_exc_sum = summ;
ev5_exc_mask = trap_mask;
return ev5_palent (PC, PALO_TRAP);
}

/* EV5 exception dispatch - reached from ABORT handler -
   set up any exception-specific registers - dispatch to PALcode */

t_stat pal_proc_excp (uint32 abval)
{
t_uint64 fpc = (PC - 4) & M64;
uint32 op, sta;

switch (abval) {

    case EXC_RSVI:                                      /* reserved instruction */
        return ev5_palent (fpc, PALO_RSVI);

    case EXC_ALIGN:                                     /* unaligned */
        op = I_GETOP (ir);
        sta = ((op == OP_STW) || (op == OP_STB) ||
               ((op >= OP_STF) && (op <= OP_STT)) ||
               ((op >= OP_STL) && (op <= OP_STQ_C)) ||
               (op == OP_PAL1F))? MM_STAT_WR: 0;
        return ev5_palent_d (fpc, PALO_ALGN, sta);

    case EXC_FPDIS:                                     /* fp disabled */
        return ev5_palent (fpc, PALO_FDIS);

    case EXC_FOX+EXC_R:                                 /* FOR */
        return ev5_palent_d (fpc, PALO_DFLT, MM_STAT_FOR);

    case EXC_FOX+EXC_W:                                 /* FOW */
        return ev5_palent_d (fpc, PALO_DFLT, MM_STAT_FOW|MM_STAT_WR);

    case EXC_BVA+EXC_E:                                 /* instr bad VA */
    case EXC_ACV+EXC_E:                                 /* instr ACV */
        ev5_itb_tag = VA_GETVPN (PC);                   /* fault VPN */
        if (itlb_spage & SPEN_32)                       /* formatted addr */
            ev5_iva_form = FMT_IVA_NT (PC);
        else ev5_iva_form = FMT_IVA_VMS (PC);
        return ev5_palent (PC, PALO_IACV);

    case EXC_ACV+EXC_R:                                 /* data read ACV */
        return ev5_palent_d (fpc, PALO_DFLT, MM_STAT_ACV);

    case EXC_ACV+EXC_W:                                 /* data write ACV */
        return ev5_palent_d (fpc, PALO_DFLT, MM_STAT_ACV|MM_STAT_WR);

    case EXC_BVA+EXC_R:                                 /* data read bad addr */
        return ev5_palent_d (fpc, PALO_DFLT, MM_STAT_BVA);

    case EXC_BVA+EXC_W:                                 /* data write bad addr */
        return ev5_palent_d (fpc, PALO_DFLT, MM_STAT_BVA|MM_STAT_WR);

    case EXC_TBM + EXC_E:                               /* TLB miss */
        ev5_itb_tag = VA_GETVPN (PC);                   /* fault VPN */
        if (itlb_spage & SPEN_32)                       /* formatted addr */
            ev5_iva_form = FMT_IVA_NT (PC);
        else ev5_iva_form = FMT_IVA_VMS (PC);
        return ev5_palent (PC, PALO_ITBM);

    case EXC_TBM + EXC_R:                               /* data TB miss read */
        if ((I_GETOP (ir) == HW_LD) && (ir & HW_LD_PTE))
            return ev5_palent (fpc, PALO_DTBM_D);
        ev5_va_lock = 0;
        return ev5_palent_d (fpc, PALO_DTBM, MM_STAT_TBM);

    case EXC_TBM + EXC_W:                               /* data TB miss write */
        if ((I_GETOP (ir) == HW_LD) && (ir & HW_LD_PTE))
            return ev5_palent (fpc, PALO_DTBM_D);
        ev5_va_lock = 0;
        return ev5_palent_d (fpc, PALO_DTBM, MM_STAT_TBM|MM_STAT_WR);

    case EXC_RSVO:                                      /* reserved operand */
    case EXC_TNV+EXC_E:                                 /* instr TNV */
    case EXC_TNV+EXC_R:                                 /* data read TNV */
    case EXC_TNV+EXC_W:                                 /* data write TNV */
    case EXC_FOX+EXC_E:                                 /* FOE */
        return SCPE_IERR;                               /* should never get here */

    default:
        return STOP_INVABO;
        }

return SCPE_OK;
}

/* Backing host pointer for CALL_PAL RDUNIQUE/WRUNIQUE (0x9E/0x9F) JIT inlining.
   Returns NULL unless the active resident PALcode layout is recognized. */
t_uint64 *alpha_pal_unique_ptr (t_uint64 **aux_out)
{
if (aux_out)
    *aux_out = NULL;
if (pal_type == PAL_NT)
    return &ev5_paltemp[2];                             /* PT_NT_TEB (0x142) */
if (ev5_palbase == 0x00014000ULL) {                     /* Resident OSF/1 PALcode */
    t_uint64 pcbb = ev5_paltemp[10];                    /* PT_PCBB (0x14A) */
    if (pcbb != 0ULL && ((pcbb & 7ULL) == 0ULL) && ADDR_IS_MEM (pcbb + 0x20ULL)) {
        if (aux_out)
            *aux_out = &ev5_paltemp[15];                /* PT_UNIQUE (0x14F) */
        return (t_uint64 *) ((uint8 *) M + pcbb + 0x20ULL);
        }
    return &ev5_paltemp[15];
    }
if (ev5_palbase == 0x0001C000ULL)                       /* Resident OpenVMS PALcode */
    return &ev5_paltemp[15];                            /* PT_UNIQUE (0x14F) */
return NULL;
}

/* EV5 call PAL - reached from instruction decoder -
   compute offset from function code - dispatch to PALcode */

extern t_bool srm_try_ccb (void);

t_stat pal_proc_inst (uint32 fnc)
{
uint32 off = (fnc & 0x3F) << 6;

if (pal_mode && (fnc == 0)) return STOP_HALT;
if (fnc & 0x80) return ev5_palent (PC, PALO_CALLUNPR + off);
if (!pal_mode && (itlb_cm != MODE_K)) ABORT (EXC_RSVI);
if ((pal_type != PAL_NT) && (fnc == 0x3E) && sim_idle_enab && !pal_eval_intr (1)) {
    alpha_smp_idle_wait (alpha_smp_cur_vcpu (), 1000u);
    sim_interval = 0;
    }
if ((pal_type != PAL_NT) && (fnc == 0x09) && ((R[16] == 0x43) || (R[25] == 0x43434200ULL))) {
    t_bool ccb_ok;
    if (alpha_ncpus > 1u) pthread_mutex_lock (&alpha_io_lock);
    ccb_ok = srm_try_ccb ();
    if (alpha_ncpus > 1u) pthread_mutex_unlock (&alpha_io_lock);
    if (ccb_ok)
        return SCPE_OK;
    }
return ev5_palent (PC, PALO_CALLPR + off);
}

/* EV5 evaluate interrupts - returns highest outstanding
   interrupt level about target ipl - plus nonmaskable flags
   
   flag = 1: evaluate for real interrupt capability
   flag = 0: evaluate as though IPL = 0, normal mode */

uint32 pal_eval_intr (uint32 flag)
{
uint32 i, req = 0;
uint32 lvl = flag? ev5_ipl: 0;

if (flag && pal_mode) return 0;
if (ev5_mchk) req = IPL_1F;
else if (ev5_crd && (ev5_icsr & ICSR_CRDE)) req = IPL_CRD;
else if (ev5_pwrfl) req = IPL_PWRFL;
else if (int_req[3] && !(ev5_icsr & ICSR_MSK3)) req = IPL_HMIN + 3;
else if (int_req[2] && !(ev5_icsr & ICSR_MSK2)) req = IPL_HMIN + 2;
else if (int_req[1] && !(ev5_icsr & ICSR_MSK1)) req = IPL_HMIN + 1;
else if (int_req[0] && !(ev5_icsr & ICSR_MSK0)) req = IPL_HMIN + 0;
else if (ev5_sirr) {
    for (i = IPL_SMAX; i > 0; i--) {                    /* check swre int */
        if ((ev5_sirr >> (i - 1)) & 1) {                /* req != 0? int */
            req = i;
            break;
            }
        }
    }
if ((req < IPL_AST) && (ev5_astrr & ev5_asten & ast_map[itlb_cm]))
    req = IPL_AST;
if (req <= lvl) req = 0;
if (ev5_sli && (ev5_icsr & ICSR_SLE)) req = req | IPL_SLI;
if (ev5_isr & ISR_HALT) req = req | IPL_HALT;
return req;
}

/* EV5 enter PAL, data TLB miss/memory management flows -
   set Mbox registers - dispatch to PALcode  */

t_stat ev5_palent_d (t_uint64 fpc, uint32 off, uint32 sta)
{
if (!ev5_va_lock) {                                     /* not locked? */
    ev5_mm_stat = sta |                                 /* merge IR<31:21> */
        ((ir >> (I_V_RA - MM_STAT_V_RA)) & MM_STAT_IMASK);
    ev5_va = p1;                                        /* fault address */
    if (dtlb_spage & SPEN_32)                           /* formatted VA */
        ev5_va_form = FMT_MVA_NT (p1);
    else ev5_va_form = FMT_MVA_VMS (p1);
    ev5_va_lock = 1;                                    /* lock registers */
    }
return ev5_palent (fpc, off);
}

/* EV5 enter PAL */

t_stat ev5_palent (t_uint64 fpc, uint32 off)
{
ev5_excaddr = (fpc & ~((t_uint64) 3)) | pal_mode;       /* save exc addr */
PCQ_ENTRY;                                              /* save PC */
PC = ev5_palbase + off;                                 /* new PC */
if (!pal_mode && (ev5_icsr & ICSR_SDE)) {               /* entering PALmode? */
    PAL_USE_SHADOW;                                     /* swap in shadows */
    }
if (!pal_mode) {
    pal_mode = 1;                                       /* in PAL mode */
    alpha_ifetch_page.valid = 0u;
    }
return SCPE_OK;
}

/* PAL instructions */

/* 1B: HW_LD */

t_stat pal_1b (uint32 ir)
{
t_uint64 dsp, ea, res;
uint32 ra, rb, acc, mode;

if (!pal_mode && (!(itlb_cm == MODE_K) ||               /* pal mode, or kernel */
    !(ev5_icsr & ICSR_HWE))) ABORT (EXC_RSVI);          /* and enabled? */
ra = I_GETRA (ir);                                      /* get ra */
rb = I_GETRB (ir);                                      /* get rb */
dsp = HW_LD_GETDSP (ir);                                /* get displacement */
ea = (R[rb] + (SEXT_HW_LD_DSP (dsp))) & M64;            /* eff address */
if (ir & HW_LD_Q) ea = ea & ~((t_uint64) 7);
else ea = ea & ~((t_uint64) 3);
if (!(ir & HW_LD_V)) {                                  /* virtual (bit 15 = 0)? */
    mode = (ir & HW_LD_PTE) ? MODE_K :                       /* VPTE uses kernel mode */
        ((ir & HW_LD_ALT)? ev5_alt_mode: dtlb_cm);          /* access mode */
    acc = (ir & HW_LD_WCH)? ACC_W (mode): ACC_R (mode);
    if (ir & HW_LD_Q) res = ReadAccQ (ea, acc);         /* quad? */
    else {                                              /* long, sext */
        res = ReadAccL (ea, acc);
        res = SEXT_L_Q (res);
        }
    }
else if (ir & HW_LD_Q) res = ReadPQ (ea);               /* physical (bit 15 = 1), quad? */
else {
    res = ReadPL (ea);                                  /* long, sext */
    res = SEXT_L_Q (res);
    }
if (ir & HW_LD_LCK) lock_flag = 1;                      /* lock? set flag */
if (ra != 31) R[ra] = res;                              /* if not R31, store */
return SCPE_OK;
}

/* 1F: HW_ST */

t_stat pal_1f (uint32 ir)
{
t_uint64 dsp, ea;
uint32 ra, rb, acc, mode;

if (!pal_mode && (!(itlb_cm == MODE_K) ||               /* pal mode, or kernel */
    !(ev5_icsr & ICSR_HWE))) ABORT (EXC_RSVI);          /* and enabled? */
ra = I_GETRA (ir);                                      /* get ra */
rb = I_GETRB (ir);                                      /* get rb */
dsp = HW_LD_GETDSP (ir);                                /* get displacement */
ea = (R[rb] + (SEXT_HW_LD_DSP (dsp))) & M64;            /* eff address */
if (ir & HW_LD_Q) ea = ea & ~((t_uint64) 7);
else ea = ea & ~((t_uint64) 3);
if ((ir & HW_LD_LCK) && !lock_flag) {
    if (ra != 31) R[ra] = 0;                            /* lock fail? */
    }
else {
    if (!(ir & HW_LD_V)) {                              /* virtual (bit 15 = 0)? */
        mode = (ir & HW_LD_ALT)? ev5_alt_mode: dtlb_cm; /* access mode */
        acc = ACC_W (mode);
        if (ir & HW_LD_Q) WriteAccQ (ea, R[ra], acc);   /* quad? */
        else WriteAccL (ea, R[ra], acc);                /* long */
        }
    else if (ir & HW_LD_Q) WritePQ (ea, R[ra]);         /* physical (bit 15 = 1), quad? */
    else WritePL (ea,  R[ra]);                          /* long */
    if (ir & HW_LD_LCK) {
        lock_flag = 0;                                  /* unlock? clr flag */
        if (ra != 31) R[ra] = 1;
        }
    }
return SCPE_OK;
}

/* 1E: HW_REI */

t_stat pal_1e (uint32 ir)
{
uint32 new_pal = ((uint32) ev5_excaddr) & 1;

if (!pal_mode && (!(itlb_cm == MODE_K) ||               /* pal mode, or kernel */
    !(ev5_icsr & ICSR_HWE))) ABORT (EXC_RSVI);          /* and enabled? */
PCQ_ENTRY;
PC = ev5_excaddr & ~((t_uint64) 3);
if (pal_mode && !new_pal && (ev5_icsr & ICSR_SDE)) {    /* leaving PAL mode? */
    PAL_USE_MAIN;                                       /* swap out shadows */
    }
if (pal_mode != new_pal) {
    pal_mode = new_pal;
    alpha_ifetch_page.valid = 0u;
    }
return SCPE_OK;
}

/* PAL move from processor registers */

t_stat pal_19 (uint32 ir)
{
t_uint64 res;
uint32 fnc, ra;
static const uint32 itbr_map_gh[4] = {
    ITBR_PTE_GH0, ITBR_PTE_GH1, ITBR_PTE_GH2, ITBR_PTE_GH3 };

if (!pal_mode && (!(itlb_cm == MODE_K) ||               /* pal mode, or kernel */
    !(ev5_icsr & ICSR_HWE))) ABORT (EXC_RSVI);          /* and enabled? */
fnc = I_GETMDSP (ir);
ra = I_GETRA (ir);
switch (fnc) {

    case ISR:                                           /* intr summary */
        res = ev5_isr | ((ev5_astrr & ev5_asten) << ISR_V_AST) |
            ((ev5_sirr & SIRR_M_SIRR) << ISR_V_SIRR) |
            (int_req[0] && !(ev5_icsr & ICSR_MSK0)? ISR_IRQ0: 0) |
            (int_req[1] && !(ev5_icsr & ICSR_MSK1)? ISR_IRQ1: 0) |
            (int_req[2] && !(ev5_icsr & ICSR_MSK2)? ISR_IRQ2: 0) |
            (int_req[3] && !(ev5_icsr & ICSR_MSK3)? ISR_IRQ3: 0) |
            (ev5_pwrfl? (((t_uint64) 1u) << ISR_V_PFL): 0) |
            (ev5_mchk? (((t_uint64) 1u) << ISR_V_MCHK): 0) |
            ((ev5_crd && (ev5_icsr & ICSR_CRDE))? (((t_uint64) 1u) << ISR_V_CRD): 0) |
            ((ev5_sli && (ev5_icsr & ICSR_SLE))? (((t_uint64) 1u) << ISR_V_SLI): 0);
        if (ev5_astrr & ev5_asten & ast_map[itlb_cm]) res = res | ISR_ATR;
        break;

    case ITB_PTE:
        res = itlb_read ();
        ev5_itb_pte_temp = (res & PFN_MASK) |
            ((res & PTE_ASM)? ITBR_PTE_ASM: 0) |
            ((res & (PTE_KRE|PTE_ERE|PTE_SRE|PTE_URE)) << 
                (ITBR_PTE_V_KRE - PTE_V_KRE)) |
            itbr_map_gh[PTE_GETGH (res)];
        res = 0;
        break;

    case ITB_ASN:
        res = (itlb_asn & ITB_ASN_M_ASN) << ITB_ASN_V_ASN;
        break;

    case ITB_PTE_TEMP:
        res = ev5_itb_pte_temp;
        break;

    case SIRR:
        res = (ev5_sirr & SIRR_M_SIRR) << SIRR_V_SIRR;
        break;

    case ASTRR:
        res = ev5_astrr & AST_MASK;
        break;

    case ASTEN:
        res = ev5_asten & AST_MASK;
        break;

    case EXC_ADDR:
        res = ev5_excaddr;
        break;

    case EXC_SUMM:
        res = ev5_exc_sum & TRAP_SUMM_RW;
        break;

    case EXC_MASK:
        res = ev5_exc_mask;
        break;

    case PAL_BASE:
        res = ev5_palbase & PAL_BASE_RW;
        break;

    case ICM:
        res = (itlb_cm & ICM_M_CM) << ICM_V_CM;
        break;

    case IPLR:
        res = (ev5_ipl & IPLR_M_IPL) << IPLR_V_IPL;
        break;

    case INTID:
        res = pal_eval_intr (0) & INTID_MASK;
        break;

    case IFAULT_VA_FORM:
        res = ev5_iva_form;
        break;

    case IVPTBR:
        res = ev5_ivptbr;
        break;

    case SL_RCV:
        res = ev5_sl_rcv & SL_RCV_RD;
        break;

    case ICSR:
        res = (ev5_icsr & ICSR_RW) | ICSR_MBO |
            ((itlb_spage & ICSR_M_SPE) << ICSR_V_SPE) |
            ((fpen & 1) << ICSR_V_FPE) |
            ((arch_mask & AMASK_BWX)? ICSR_BSE: 0);
        break;

    case PALTEMP+0x00:     case PALTEMP+0x01:     case PALTEMP+0x02:     case PALTEMP+0x03:
    case PALTEMP+0x04:     case PALTEMP+0x05:     case PALTEMP+0x06:     case PALTEMP+0x07:
    case PALTEMP+0x08:     case PALTEMP+0x09:     case PALTEMP+0x0A:     case PALTEMP+0x0B:
    case PALTEMP+0x0C:     case PALTEMP+0x0D:     case PALTEMP+0x0E:     case PALTEMP+0x0F:
    case PALTEMP+0x10:     case PALTEMP+0x11:     case PALTEMP+0x12:     case PALTEMP+0x13:
    case PALTEMP+0x14:     case PALTEMP+0x15:     case PALTEMP+0x16:     case PALTEMP+0x17:
        res = ev5_paltemp[fnc - PALTEMP];
        break;

    case DTB_PTE:
        ev5_dtb_pte_temp = dtlb_read ();
        res = 0;
        break;

    case DTB_PTE_TEMP:
        res = ev5_dtb_pte_temp;
        break;

    case MM_STAT:
        res = ev5_mm_stat;
        break;

    case VA:
        res = ev5_va;
        ev5_va_lock = 0;
        break;

    case VA_FORM:
        res = ev5_va_form;
        break;

    case DC_PERR_STAT:
        res = ev5_dcperr;
        break;

    case MCSR:
        res = (ev5_mcsr & MCSR_RW) | ((dtlb_spage & MCSR_M_SPE) << MCSR_V_SPE);
        break;

    case DC_MODE:
        res = ev5_dc_mode & DC_MODE_RW;
        break;

    case MAF_MODE:
        res = ev5_maf_mode & MAF_MODE_RW;
        break;

    case CC:
        res = (((t_uint64) pcc_h) << 32) | ((t_uint64) pcc_l);
        break;

    case DC_TEST_CTL:
        res = ev5_dc_test_ctl & DC_TEST_CTL_RW;
        break;

    case DC_TEST_TAG:
        // to be determined
        res = 0;
        break;

    case DC_TEST_TAG_TEMP:
        res = ev5_dc_test_tag_temp & DC_TEST_TAG_RW;
        break;

    default:
        res = 0;
        break;
        }

if (ra != 31) R[ra] = res & M64;
return SCPE_OK;
}

/* PAL move to processor registers */

t_stat pal_1d (uint32 ir)
{
uint32 fnc = I_GETMDSP (ir);
uint32 ra = I_GETRA (ir);
t_uint64 val = R[ra];

if (!pal_mode && (!(itlb_cm == MODE_K) ||               /* pal mode, or kernel */
    !(ev5_icsr & ICSR_HWE))) ABORT (EXC_RSVI);          /* and enabled? */
switch (fnc) {

    case ITB_TAG:
        ev5_itb_tag = VA_GETVPN (val);
        break;

    case ITB_PTE:
        ev5_itb_pte = (val | PTE_V) & (PFN_MASK | ((t_uint64) (PTE_ASM | PTE_GH |
                PTE_KRE | PTE_ERE | PTE_SRE | PTE_URE | PTE_V)));           
        itlb_load (ev5_itb_tag, ev5_itb_pte);
        break;

    case ITB_ASN:
        itlb_set_asn ((((uint32) val) >> ITB_ASN_V_ASN) & ITB_ASN_M_ASN);
        break;

    case ITB_IA:
        tlb_ia (TLB_CI | TLB_CA);
        break;

    case ITB_IAP:
        tlb_ia (TLB_CI);
        break;

    case ITB_IS:
        tlb_is (val, TLB_CI);
        break;

    case SIRR:
        ev5_sirr = (((uint32) val) >> SIRR_V_SIRR) & SIRR_M_SIRR;
        break;

    case ASTRR:
        ev5_astrr = ((uint32) val) & AST_MASK;
        break;

    case ASTEN:
        ev5_asten = ((uint32) val) & AST_MASK;
        break;

    case EXC_ADDR:
        ev5_excaddr = val;
        ev5_itb_tag = VA_GETVPN (val);
        break;

    case EXC_SUMM:
        ev5_exc_sum = 0;
        ev5_exc_mask = 0;
        trap_summ = 0;
        trap_mask = 0;
        break;

    case PAL_BASE:
        ev5_palbase = val & PAL_BASE_RW;
        break;

    case ICM:
        itlb_set_cm ((((uint32) val) >> ICM_V_CM) & ICM_M_CM);
        break;

    case IPLR:
        ev5_ipl = (((uint32) val) >> IPLR_V_IPL) & IPLR_M_IPL;
        break;

    case IVPTBR:
        if (itlb_spage & SPEN_32) ev5_ivptbr = val & IVPTBR_NT;
        else ev5_ivptbr = val & IVPTBR_VMS;
        break;

    case HWINT_CLR:
        ev5_isr = ev5_isr & ~(val & HWINT_CLR_W1C);
        if (val & 0x78000000ULL) {
            if (int_req[2] != 0)
                /* Allow >=2000 instructions between catchup ticks so OSF/1 & VMS 1024Hz
                 * clock handlers cannot starve guest progress when catching up. */
                sim_rtcn_tick_ack (2000, TMR_CLK);
            int_req[2] = 0;
            }
        if (val & 0x100000000ULL) ev5_mchk = 0;
        if (val & 0x200000000ULL) ev5_sli = 0;
        if (val & 0x400000000ULL) ev5_crd = 0;
        break;

    case SL_XMIT:
        ev5_sl_xmit = ((uint32) val) & SL_XMIT_TMD;
        ev5_sl_cnt++;
        break;

    case ICSR:
        if (pal_mode && ((val ^ ev5_icsr) & ICSR_SDE)) {
            if (val & ICSR_SDE) { PAL_USE_SHADOW; }
            else { PAL_USE_MAIN; }
            }
        ev5_icsr = val & ICSR_RW;
        itlb_set_spage ((((uint32) val) >> ICSR_V_SPE) & ICSR_M_SPE);
        fpen = (((uint32) val) >> ICSR_V_FPE) & 1;
        /* OS quirk: legacy EV5 PALcode (e.g. A221164.PAL) writes ICSR with bit 17=0;
         * on EV56 (21164A) silicon, ICSR<17> does not disable BWX. */
        if ((val & ICSR_BSE) &&
            (alpha_cpu_tab[(cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u].amask & AMASK_BWX))
            arch_mask = arch_mask | AMASK_BWX;
        break;

    case ICPERR_STAT:
        ev5_icperr = ev5_icperr & ~(((uint32) val) & ICPERR_W1C);
        break;

    case PALTEMP+0x00:     case PALTEMP+0x01:     case PALTEMP+0x02:     case PALTEMP+0x03:
    case PALTEMP+0x04:     case PALTEMP+0x05:     case PALTEMP+0x06:     case PALTEMP+0x07:
    case PALTEMP+0x08:     case PALTEMP+0x09:     case PALTEMP+0x0A:     case PALTEMP+0x0B:
    case PALTEMP+0x0C:     case PALTEMP+0x0D:     case PALTEMP+0x0E:     case PALTEMP+0x0F:
    case PALTEMP+0x10:     case PALTEMP+0x11:     case PALTEMP+0x12:     case PALTEMP+0x13:
    case PALTEMP+0x14:     case PALTEMP+0x15:     case PALTEMP+0x16:     case PALTEMP+0x17:
        ev5_paltemp[fnc - PALTEMP] = val;
        break;

    case DTB_ASN:
        dtlb_set_asn (((uint32) (val >> DTB_ASN_V_ASN)) & DTB_ASN_M_ASN);
        break;

    case DTB_CM:
        dtlb_set_cm (((uint32) (val >> ICM_V_CM)) & ICM_M_CM);
        break;

    case DTB_TAG:
        ev5_dtb_tag = VA_GETVPN (val);
        dtlb_load (ev5_dtb_tag, ev5_dtb_pte);
        break;

    case DTB_PTE:
        ev5_dtb_pte = (val | PTE_V) & (PFN_MASK | ((t_uint64) (PTE_MASK & ~PTE_FOE)));
        break;

    case MVPTBR:
        ev5_mvptbr = val & ~MVPTBR_MBZ;
        break;

    case DC_PERR_STAT:
        ev5_dcperr = ev5_dcperr & ~(((uint32) val) & DC_PERR_W1C);
        if ((ev5_dcperr & DC_PERR_W1C) == 0) ev5_dcperr = 0;
        break;

    case DTB_IA:
        tlb_ia (TLB_CD | TLB_CA);
        break;

    case DTB_IAP:
        tlb_ia (TLB_CD);
        break;

    case DTB_IS:
        tlb_is (val, TLB_CD);
        break;

    case ALTMODE:
        ev5_alt_mode = (((uint32) val) >> ALT_V_CM) & ALT_M_CM;
        break;

    case MCSR:
        ev5_mcsr = ((uint32) val) & MCSR_RW;
        dtlb_set_spage ((((uint32) val) >> MCSR_V_SPE) & MCSR_M_SPE);
        pal_type = (dtlb_spage & SPEN_32) ? PAL_NT :
                   ((pal_type == PAL_NT) ? PAL_UNDF : pal_type);
        break;

    case DC_MODE:
        ev5_dc_mode = ((uint32) val) & DC_MODE_RW;
        break;

    case MAF_MODE:
        ev5_maf_mode = ((uint32) val) & MAF_MODE_RW;
        break;

    case CC:
        pcc_h = (uint32) ((val >> 32) & M32);
        break;

    case CC_CTL:
        pcc_l = ((uint32) val) & (M32 & ~CC_CTL_MBZ);
        if (val & CC_CTL_ENB) pcc_enb = 1;
        else pcc_enb = 0;
        break;

    case DC_TEST_CTL:
        ev5_dc_test_ctl = ((uint32) val) & DC_TEST_CTL_RW;
        break;

    case DC_TEST_TAG:
        ev5_dc_test_tag = val & DC_TEST_TAG_RW;
        break;

    default:
        break;
        }

return SCPE_OK;
}

/* EV5 PALcode reset */

t_stat pal_proc_reset_hwre (DEVICE *dptr)
{
ev5_palbase = 0;
pal_type = PAL_UNDF;
ev5_mchk = 0;
ev5_pwrfl = 0;
ev5_crd = 0;
ev5_sli = 0;
itlb_set_cm (MODE_K);
itlb_set_asn (0);
itlb_set_spage (0);
dtlb_set_cm (MODE_K);
dtlb_set_asn (0);
dtlb_set_spage (0);
ev5_alt_mode = MODE_K;
ev5_sl_xmit = 0;
ev5_sl_rcv = 0;
ev5_sl_cnt = 0;
return SCPE_OK;
}

/* EV5 SROM-to-SRM/PALcode handoff initialization */

#if !defined(ALPHA_DEC3000) && !defined(ALPHA_TURBOLASER)
extern t_bool alpha_vga_console_graphics (void);
#endif

void pal_srom_init (t_uint64 entry, t_uint64 memsize)
{
const ALPHA_CPUTAB *m = &alpha_cpu_tab[(cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u];
entry = entry & ~((t_uint64) 3);
PC = entry;
pal_mode = 1;
pal_type = PAL_UNDF;
alpha_utlb_flush ();
ev5_palbase = entry & PAL_BASE_RW;
ev5_ipl = IPL_1F;
ev5_icsr = ICSR_SDE | ICSR_HWE | ((m->amask & AMASK_BWX) ? ICSR_BSE : 0);
arch_mask = m->amask;
impl_ver = m->implver;
fpen = 1;
ev5_va_lock = 0;
itlb_set_cm (MODE_K);
itlb_set_asn (0);
itlb_set_spage (0);
dtlb_set_cm (MODE_K);
dtlb_set_asn (0);
dtlb_set_spage (0);
ev5_alt_mode = MODE_K;
tlb_ia (TLB_CI | TLB_CD | TLB_CA);
R[16] = SROM_PROC_EV56;                                 /* a0: processor ID */
R[17] = memsize;                                        /* a1: good mem size */
R[18] = m->cycle_ps;                                    /* a2: cycle time (ps) */
R[19] = SROM_SIG_VALID;                                 /* a3: SROM signature */
R[20] = 1;                                              /* a4: active CPU mask */
R[21] = (cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u;   /* a5: sys context (bits 7:0=model, bit 8=SRM graphics CTB) */
#if !defined(ALPHA_DEC3000) && !defined(ALPHA_TURBOLASER)
if (alpha_vga_console_graphics ())
    R[21] |= 0x100ULL;
#endif
return;
}

/* EV5 PAL instruction print and parse routines */

static const char *pal_inam[] = {
    "HW_MFPR", "HW_LD", "HW_MTPR", "HW_REI", "HW_ST", NULL
    };

static const uint32 pal_ival[] = {
    0x64000000, 0x6C000000, 0x74000000, 0x7BFF8000, 0x7C000000
    };

struct pal_opt {
    uint32      mask;                                   /* bit mask */
    char        let;                                    /* matching letter */
    };

static struct pal_opt ld_st_opt[] = {
    { HW_LD_V,      'V' },
    { HW_LD_ALT,    'A' },
    { HW_LD_WCH,    'W' },
    { HW_LD_Q,      'Q' },
    { HW_LD_PTE,    'P' },
    { HW_LD_LCK,    'L' },
    { 0 }
    };

static struct pal_opt rei_opt[] = {
    { HW_REI_S, 'S' },
    { 0 }
    };

/* Print options for hardware PAL instruction */

void fprint_opt_ev5 (FILE *of, uint32 inst, struct pal_opt opt[])
{
uint32 i;

for (i = 0; opt[i].mask != 0; i++) {
    if (inst & opt[i].mask) {
        fprintf (of, "/%c", opt[i].let);
        inst = inst & ~opt[i].mask;
        }
    }
return;
}

/* Parse options for hardware PAL instruction */

CONST char *parse_opt_ev5 (CONST char *cptr, uint32 *val, struct pal_opt opt[])
{
uint32 i;
char *tptr, gbuf[CBUFSIZE];

if (*(cptr - 1) != '/') return cptr;
cptr = get_glyph (cptr - 1, tptr = gbuf, 0);
while (*tptr == '/') {
    tptr++;
    for (i = 0; opt[i].mask != 0; i++) {
        if (*tptr == opt[i].let) {
            *val = *val | opt[i].mask;
            break;
            }
        }
    if (opt[i].mask == 0) return NULL;
    tptr++;
    }
if (*tptr != 0) return NULL;
return cptr;
}

/* Print PAL hardware opcode symbolically */

t_stat fprint_pal_hwre (FILE *of, uint32 inst)
{
uint32 op, ra, rb;

op = I_GETOP (inst);
ra = I_GETRA (inst);
rb = I_GETRB (inst);
switch (op) {

    case OP_PAL19:                                              /* HW_MFPR */
    case OP_PAL1D:                                              /* HW_MTPR */
        fputs ((op == OP_PAL19)? "HW_MFPR": "HW_MTPR", of);
        fprintf (of, " R%d,%X", ra, inst & M16);
        break;

    case OP_PAL1B:                                              /* HW_LD */
    case OP_PAL1F:                                              /* HW_ST */
        fputs ((op == OP_PAL1B)? "HW_LD": "HW_ST", of);
        fprint_opt_ev5 (of, inst, ld_st_opt);
        fprintf (of, " R%d,%X", ra, inst & HW_LD_DSP);
        if (rb != 31) fprintf (of, "(R%d)", rb);
        break;
 
   case OP_PAL1E:                                               /* HW_REI */
        fputs ("HW_REI", of);
        fprint_opt_ev5 (of, inst, rei_opt);
        break;

    default:
        return SCPE_ARG;
        }

return -3;
}

/* Parse PAL hardware opcode symbolically */

t_stat parse_pal_hwre (CONST char *cptr, t_value *inst)
{
uint32 i, d, val = 0;
int32 reg;
CONST char *tptr;
char gbuf[CBUFSIZE];
t_stat r;

cptr = get_glyph (cptr, gbuf, '/');
for (i = 0; pal_inam[i] != NULL; i++) {
    if (strcmp (gbuf, pal_inam[i]) == 0) val = pal_ival[i];
    }
if (val == 0) return SCPE_ARG;
switch (I_GETOP (val)) {

    case OP_PAL19:                                              /* HW_MFPR */
    case OP_PAL1D:                                              /* HW_MTPR */
        if (*(cptr - 1) == '/') return SCPE_ARG;
        cptr = get_glyph (cptr, gbuf, ',');             /* get reg */
        if ((reg = parse_reg (gbuf)) < 0) return SCPE_ARG;
        val = val | (reg << I_V_RA) | (reg << I_V_RB);
        cptr = get_glyph (cptr, gbuf, 0);               /* get ipr */
        d = (uint32) get_uint (gbuf, 16, M16, &r);
        if (r != SCPE_OK) return r;
        val = val | d;
        break;

    case OP_PAL1B:                                              /* HW_LD */
    case OP_PAL1F:                                              /* HW_ST */
        cptr = parse_opt_ev5 (cptr, &val, ld_st_opt);
        if (cptr == NULL) return SCPE_ARG;
        cptr = get_glyph (cptr, gbuf, ',');             /* get reg */
        if ((reg = parse_reg (gbuf)) < 0) return SCPE_ARG;
        val = val | (reg << I_V_RA);
        cptr = get_glyph (cptr, gbuf, 0);
        d = (uint32) strtotv (gbuf, &tptr, 16);
        if ((gbuf == tptr) || (d > HW_LD_DSP)) return SCPE_ARG;
        val = val | d;
        if (*tptr == '(') {
            tptr = get_glyph (tptr + 1, gbuf, ')');
            if ((reg = parse_reg (gbuf)) < 0) return SCPE_ARG;
            val = val | (reg << I_V_RB);
            }
        else val = val | (31 << I_V_RB);
        break;

    case OP_PAL1E:                                              /* HW_REI */
        cptr = parse_opt_ev5 (cptr, &val, rei_opt);
        if (cptr == NULL) return SCPE_ARG;
        break;

    default:
        return SCPE_ARG;
        }

*inst = val;
if (*cptr != 0) return SCPE_ARG;
return -3;
}

