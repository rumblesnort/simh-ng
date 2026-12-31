/* alpha_ev6_defs.h: Alpha 21264 (EV6/EV67) chip definitions file

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [EV6HRM] Alpha 21264/EV67 Hardware Reference Manual (DS-0027B-TE).
   - [AARM3]  Alpha Architecture Reference Manual, 3rd Ed. (EC-QD2KC-TE).
*/

#ifndef ALPHA_EV6_DEFS_H_
#define ALPHA_EV6_DEFS_H_       0

/* Address limits */

#define VA_SIZE                 43                      /* default 43-bit VA (48b when VA_CTL.VA_48=1) */
#define NTVA_WIDTH              32                      /* VA width for NT */
#define VA_MASK                 0x000007FFFFFFFFFFULL
#define EV6_PA_SIZE             44                      /* 44-bit PA on 21264 */
#define EV6_PA_MASK             0x00000FFFFFFFFFFFULL

/* Virtual address */

#define VA_N_OFF                13                      /* 8KB page offset bits */
#define VA_PAGSIZE              (1u << VA_N_OFF)        /* 8192 bytes */
#define VA_M_OFF                ((1u << VA_N_OFF) - 1)
#define VA_N_LVL                10                      /* bits per page-table level */
#define VA_M_LVL                ((1u << VA_N_LVL) - 1)
#define VA_V_VPN                VA_N_OFF
#define VA_N_VPN                (VA_N_LVL * 3)
#define VA_M_VPN                ((1u << VA_N_VPN) - 1)
#define VA_WIDTH                (VA_N_VPN + VA_N_OFF)
#define VA_V_SEXT               (VA_WIDTH - 1)
#define VA_M_SEXT               ((1u << (64 - VA_V_SEXT)) - 1)
#define VA_GETOFF(x)            (((uint32) (x)) & VA_M_OFF)
#define VA_GETVPN(x)            (((uint32) ((x) >> VA_V_VPN)) & VA_M_VPN)
#define VA_GETSEXT(x)           (((uint32) ((x) >> VA_V_SEXT)) & VA_M_SEXT)
#define PHYS_ADDR(p,v)          (((((t_uint64) (p)) << VA_N_OFF) | VA_GETOFF (v)) & EV6_PA_MASK)

/* Superpages */

#define SPEN_32                 0x1
#define SPEN_43                 0x2
#define SPEN_48                 0x4
#define SP32_MASK               0x000000003FFFFFFFULL
#define SP43_MASK               EV6_PA_MASK
#define VPN_GETSP43(x)          ((uint32) (((x) >> (VA_WIDTH - VA_N_OFF - 2)) & 3))
#define VPN_GETSP32(x)          ((uint32) (((x) >> (NTVA_WIDTH - VA_N_OFF - 2)) & 0x1FFF))

/* TLBs */

#define INV_TAG                 M32
#define ITLB_SIZE               128
#define DTLB_SIZE               128
#define ITLB_WIDTH              7
#define DTLB_WIDTH              7
#define ITB_ASN_WIDTH           8
#define DTB_ASN_WIDTH           8

#define TLB_CI                  0x1
#define TLB_CD                  0x2
#define TLB_CA                  0x4

typedef struct {
    uint32                      tag;                    /* tag (VPN) */
    uint8                       asn;                    /* 8-bit ASN */
    uint8                       idx;
    uint16                      gh_mask;                /* granularity hint mask */
    uint32                      pfn;                    /* physical frame number */
    uint32                      pte;                    /* SWRE/PTE */
    } TLBENT;

/* EV6 PAL shadow registers: R4..R7 and R20..R23 ([EV6HRM] Sec. 2.5) */

#define PALSHAD_SIZE            8
#define PAL_USE_SHADOW \
    ev6_palsave[0] = R[4];  ev6_palsave[1] = R[5]; \
    ev6_palsave[2] = R[6];  ev6_palsave[3] = R[7]; \
    ev6_palsave[4] = R[20]; ev6_palsave[5] = R[21]; \
    ev6_palsave[6] = R[22]; ev6_palsave[7] = R[23]; \
    R[4]  = ev6_palshad[0]; R[5]  = ev6_palshad[1]; \
    R[6]  = ev6_palshad[2]; R[7]  = ev6_palshad[3]; \
    R[20] = ev6_palshad[4]; R[21] = ev6_palshad[5]; \
    R[22] = ev6_palshad[6]; R[23] = ev6_palshad[7]
#define PAL_USE_MAIN \
    ev6_palshad[0] = R[4];  ev6_palshad[1] = R[5]; \
    ev6_palshad[2] = R[6];  ev6_palshad[3] = R[7]; \
    ev6_palshad[4] = R[20]; ev6_palshad[5] = R[21]; \
    ev6_palshad[6] = R[22]; ev6_palshad[7] = R[23]; \
    R[4]  = ev6_palsave[0]; R[5]  = ev6_palsave[1]; \
    R[6]  = ev6_palsave[2]; R[7]  = ev6_palsave[3]; \
    R[20] = ev6_palsave[4]; R[21] = ev6_palsave[5]; \
    R[22] = ev6_palsave[6]; R[23] = ev6_palsave[7]

/* EV6 PAL instructions */

#define HW_MFPR                 0x19
#define HW_LD                   0x1B
#define HW_MTPR                 0x1D
#define HW_RET                  0x1E
#define HW_ST                   0x1F

#define HW_LS_MODE_MASK         0xF000
#define HW_LS_PHYS              0x0000                  /* mode 0: physical */
#define HW_LS_QUAD              0x1000                  /* bit 12: quadword (else longword) */
#define HW_LS_VIRT              0x2000                  /* bit 13: virtual */
#define HW_LS_ALT               0x4000                  /* bit 14: alt mode */
#define HW_LS_LOCK              0x8000                  /* bit 15: lock/cond */
#define HW_LD_DSP               0x0FFF                  /* 12-bit signed displacement */
#define SIGN_HW_LD_DSP          0x0800
#define SEXT_HW_LD_DSP(x)       (((x) & SIGN_HW_LD_DSP)? \
                                ((x) | ~((t_uint64) HW_LD_DSP)): ((x) & HW_LD_DSP))

/* EV6 PAL entry offsets ([EV6HRM] Table 5-2) */

#define PALO_RESET              0x0000
#define PALO_IACV               0x0080
#define PALO_INTR               0x0100
#define PALO_ITBM               0x0180
#define PALO_DTBM_S             0x0200
#define PALO_DTBM_D3            0x0280
#define PALO_DTBM_D4            0x0300
#define PALO_ALGN               0x0380
#define PALO_DFLT               0x0400
#define PALO_MCHK               0x0480
#define PALO_RSVI               0x0500
#define PALO_TRAP               0x0580
#define PALO_FDIS               0x0600
#define PALO_CALLPR             0x2000
#define PALO_CALLUNPR           0x3000

/* Special & normal interrupt levels */

#define IPL_HALT                0x40
#define IPL_SLI                 0x20
#define IPL_1F                  0x1F
#define IPL_CRD                 0x1F
#define IPL_PWRFL               0x1E
#define IPL_AST                 0x02

/* EV6 Internal Processor Registers ([EV6HRM] Table 5-1, 8-bit IPR index) */

enum ev6_internal_reg {
    EV6_ITB_TAG     = 0x00, EV6_ITB_PTE     = 0x01, EV6_ITB_IAP     = 0x02, EV6_ITB_IA      = 0x03,
    EV6_ITB_IS      = 0x04, EV6_EXC_ADDR    = 0x06, EV6_IVA_FORM    = 0x07, EV6_CM          = 0x09,
    EV6_IER         = 0x0A, EV6_IER_CM      = 0x0B, EV6_SIRR        = 0x0C, EV6_ISUM        = 0x0D,
    EV6_HW_INT_CLR  = 0x0E, EV6_EXC_SUM     = 0x0F, EV6_PAL_BASE    = 0x10, EV6_I_CTL       = 0x11,
    EV6_IC_FLUSH_ASM= 0x12, EV6_IC_FLUSH    = 0x13, EV6_PCTR_CTL    = 0x14, EV6_CLR_MAP     = 0x15,
    EV6_I_STAT      = 0x16, EV6_SLEEP       = 0x17, EV6_EXC_MASK    = 0x18,
    EV6_DTB_TAG0    = 0x20, EV6_DTB_PTE0    = 0x21, EV6_DTB_IS0     = 0x24, EV6_DTB_ASN0    = 0x25,
    EV6_DTB_ALTMODE = 0x26, EV6_MM_STAT     = 0x27, EV6_M_CTL       = 0x28, EV6_DC_CTL      = 0x29,
    EV6_DC_STAT     = 0x2A, EV6_C_DATA      = 0x2B, EV6_C_SHFT      = 0x2C,
    EV6_PCTX_BASE   = 0x40, EV6_PCTX_END    = 0x7F,
    EV6_DTB_TAG1    = 0xA0, EV6_DTB_PTE1    = 0xA1, EV6_DTB_IAP     = 0xA2, EV6_DTB_IA      = 0xA3,
    EV6_DTB_IS1     = 0xA4, EV6_DTB_ASN1    = 0xA5,
    EV6_CC          = 0xC0, EV6_CC_CTL      = 0xC1, EV6_VA          = 0xC2, EV6_VA_FORM     = 0xC3,
    EV6_VA_CTL      = 0xC4
    };

#endif
