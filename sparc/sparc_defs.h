/* sparc_defs.h: SPARC v9 / UltraSPARC-IIi architecture definitions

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
     [US2I]    UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
     Factual register/ASI cross-reference: NetBSD/OpenBSD/Linux sparc64 (no code copied).
*/

#ifndef _SPARC_DEFS_H_
#define _SPARC_DEFS_H_ 0

#include "sim_defs.h"
#include "sparc_caps.h"
#include "sparc_machines.h"
#include <string.h>

/* Simulator stop codes */
#define STOP_HALT       1
#define STOP_IBKPT      2
#define STOP_UNIMP      3
#define STOP_RED        4
#define STOP_MCHECK     5

/* Configuration */
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
#define SPARC_INITMEMSIZE   (512u * 1024u * 1024u)
#define SPARC_MINMEMSIZE    (64u * 1024u * 1024u)
#define SPARC_MAXMEMSIZE    (4096ULL * 1024ULL * 1024ULL)
#elif defined(SPARC_MACH_NETRAT1)
#define SPARC_INITMEMSIZE   (512u * 1024u * 1024u)
#define SPARC_MINMEMSIZE    (64u * 1024u * 1024u)
#define SPARC_MAXMEMSIZE    (1024u * 1024u * 1024u)
#else
#define SPARC_INITMEMSIZE   (256u * 1024u * 1024u)
#define SPARC_MINMEMSIZE    (64u * 1024u * 1024u)
#define SPARC_MAXMEMSIZE    (1024u * 1024u * 1024u)
#endif
#define SPARC_MAX_CPUS      4u
#define SPARC_NWINDOWS      8
#define SPARC_MAXWIN        (SPARC_NWINDOWS - 1)
#define SPARC_MAXTL         5
#define SPARC_TLB_ENTRIES   64
#define SPARC_PAGE_SHIFT    13u
#define SPARC_PAGE_SIZE     8192u
#define SPARC_PAGE_MASK     0x1FFFULL
#ifndef SPARC_UTLB_I_BITS
#define SPARC_UTLB_I_BITS   10u
#endif
#ifndef SPARC_UTLB_D_BITS
#define SPARC_UTLB_D_BITS   11u
#endif
#define SPARC_UTLB_I_SIZE   (1u << SPARC_UTLB_I_BITS)
#define SPARC_UTLB_I_MASK   (SPARC_UTLB_I_SIZE - 1u)
#define SPARC_UTLB_D_SIZE   (1u << SPARC_UTLB_D_BITS)
#define SPARC_UTLB_D_MASK   (SPARC_UTLB_D_SIZE - 1u)
#define TMR_CLK             0

/* Instruction field extraction [SPARCV9 Ch. 6] */
#define SPARC_OP(i)         (((i) >> 30) & 0x3u)
#define SPARC_RD(i)         (((i) >> 25) & 0x1Fu)
#define SPARC_OP2(i)        (((i) >> 22) & 0x7u)
#define SPARC_OP3(i)        (((i) >> 19) & 0x3Fu)
#define SPARC_RS1(i)        (((i) >> 14) & 0x1Fu)
#define SPARC_I(i)          (((i) >> 13) & 0x1u)
#define SPARC_ASI(i)        (((i) >> 5) & 0xFFu)
#define SPARC_RS2(i)        ((i) & 0x1Fu)
#define SPARC_OPF(i)        (((i) >> 5) & 0x1FFu)
#define SPARC_A(i)          (((i) >> 29) & 0x1u)
#define SPARC_COND(i)       (((i) >> 25) & 0xFu)
#define SPARC_CC2(i)        (((i) >> 18) & 0x1u)
#define SPARC_CC1(i)        (((i) >> 12) & 0x1u)
#define SPARC_CC0(i)        (((i) >> 11) & 0x1u)
/* BPcc uses bits [21:20] for cc1/cc0, whereas MOVcc/Tcc use [12:11] [SPARCV9] */
#define SPARC_BP_CC1(i)     (((i) >> 21) & 0x1u)
#define SPARC_BP_CC0(i)     (((i) >> 20) & 0x1u)
#define SPARC_P(i)          (((i) >> 19) & 0x1u)
#define SPARC_RCOND(i)      (((i) >> 10) & 0x7u)
#define SPARC_MCOND(i)      (((i) >> 14) & 0xFu)

/* Double/Quad FP register encoding: bit 5 is in bit 0 of 5-bit field */
#define SPARC_DFREG(enc)    ((((enc) & 1u) << 5) | ((enc) & 0x1Eu))

/* Sign extension helpers */
#define SEXT13(x)   ((t_uint64)(t_int64)((int32)(((x) & 0x1FFFu) << 19) >> 19))
#define SEXT10(x)   ((t_uint64)(t_int64)((int32)(((x) & 0x3FFu) << 22) >> 22))
#define SEXT11(x)   ((t_uint64)(t_int64)((int32)(((x) & 0x7FFu) << 21) >> 21))
#define SEXT16(x)   ((t_uint64)(t_int64)((int32)(((x) & 0xFFFFu) << 16) >> 16))
#define SEXT19(x)   ((t_uint64)(t_int64)((int32)(((x) & 0x7FFFFu) << 13) >> 13))
#define SEXT22(x)   ((t_uint64)(t_int64)((int32)(((x) & 0x3FFFFFu) << 10) >> 10))
#define SEXT32(x)   ((t_uint64)(t_int64)(int32)(uint32)(x))

/* PSTATE bits [SPARCV9 Ch. 5] */
#define PSTATE_AG           (1u << 0)
#define PSTATE_IE           (1u << 1)
#define PSTATE_PRIV         (1u << 2)
#define PSTATE_AM           (1u << 3)
#define PSTATE_PEF          (1u << 4)
#define PSTATE_RED          (1u << 5)
#define PSTATE_MM_MASK      (3u << 6)
#define PSTATE_TLE          (1u << 8)
#define PSTATE_CLE          (1u << 9)
#define PSTATE_MG           (1u << 10)
#define PSTATE_IG           (1u << 11)
#define PSTATE_MASK         0xFFFu

/* CCR bits [SPARCV9 Ch. 5] */
#define CCR_ICC_C           (1u << 0)
#define CCR_ICC_V           (1u << 1)
#define CCR_ICC_Z           (1u << 2)
#define CCR_ICC_N           (1u << 3)
#define CCR_XCC_C           (1u << 4)
#define CCR_XCC_V           (1u << 5)
#define CCR_XCC_Z           (1u << 6)
#define CCR_XCC_N           (1u << 7)

/* FPRS bits */
#define FPRS_DL             (1u << 0)
#define FPRS_DU             (1u << 1)
#define FPRS_FEF            (1u << 2)

/* FSR bits */
#define FSR_FTT_SHIFT       14
#define FSR_FTT_MASK        (0x7ULL << FSR_FTT_SHIFT)
#define FSR_FTT_NONE        0
#define FSR_FTT_IEEE        1
#define FSR_FTT_UNFIN       2
#define FSR_FTT_UNIMP       3
#define FSR_FTT_SEQ         4
#define FSR_FCC0_SHIFT      10
#define FSR_FCC1_SHIFT      32
#define FSR_FCC2_SHIFT      34
#define FSR_FCC3_SHIFT      36
#define FSR_RD_SHIFT        30
#define FSR_TEM_SHIFT       23
#define FSR_AEXC_SHIFT      5
#define FSR_CEXC_SHIFT      0

/* UltraSPARC-IIi VER register: Mfg=0x17 (Sun), Impl=0x12 (US-IIi), Mask=0x13, MaxTL=5, MaxWin=7 */
#define US2I_VER_VAL        ((0x0017ULL << 48) | (0x0012ULL << 32) | (0x13ULL << 24) | (5ULL << 8) | 7ULL)

/* Trap types [SPARCV9 Ch. 7, US2I] */
#define TT_POR              0x01
#define TT_WDR              0x02
#define TT_XIR              0x03
#define TT_SIR              0x04
#define TT_RED_EX           0x05
#define TT_IAEX             0x08
#define TT_IERR             0x09
#define TT_ILL_INSN         0x10
#define TT_PRIV_OP          0x11
#define TT_UNIMP_LDD        0x12
#define TT_UNIMP_STD        0x13
#define TT_FP_DIS           0x20
#define TT_FP_IEEE          0x21
#define TT_FP_OTHER         0x22
#define TT_TAG_OVF          0x23
#define TT_CLEAN_WIN        0x24
#define TT_DIV_ZERO         0x28
#define TT_INTERNAL_ERR     0x29
#define TT_DAEX             0x30
#define TT_DERR             0x32
#define TT_MEM_ALIGN        0x34
#define TT_LDDF_ALIGN       0x35
#define TT_STDF_ALIGN       0x36
#define TT_PRIV_ACT         0x37
#define TT_INT_LVL1         0x41
#define TT_INT_LVL14        0x4E
#define TT_INT_LVL15        0x4F
#define TT_INT_VEC          0x60
#define TT_PA_WATCH         0x61
#define TT_VA_WATCH         0x62
#define TT_FAST_IMMU_MISS   0x64
#define TT_FAST_DMMU_MISS   0x68
#define TT_FAST_DMMU_PROT   0x6C
#define TT_SPILL_0N         0x80
#define TT_SPILL_0O         0xA0
#define TT_FILL_0N          0xC0
#define TT_FILL_0O          0xE0
#define TT_SW_TRAP          0x100

/* Address Space Identifiers (ASIs) [SPARCV9, US2I] */
#define ASI_N               0x04
#define ASI_NL              0x0C
#define ASI_AIUP            0x10
#define ASI_AIUS            0x11
#define ASI_PHYS_USE_EC     0x14
#define ASI_PHYS_BYPASS_EC_E 0x15
#define ASI_AIUPL           0x18
#define ASI_AIUSL           0x19
#define ASI_PHYS_USE_EC_L   0x1C
#define ASI_PHYS_BYPASS_EC_E_L 0x1D
#define ASI_NUCLEUS_QUAD_LDD   0x24
#define ASI_NUCLEUS_QUAD_LDD_L 0x2C
#define ASI_QUAD_LDD_PHYS      0x34
#define ASI_QUAD_LDD_PHYS_L    0x3C
#define ASI_LSU_CONTROL_REG 0x45
#define ASI_DCACHE_DATA     0x46
#define ASI_DCACHE_TAG      0x47
#define ASI_INTR_DISPATCH_STATUS 0x48
#define ASI_INTR_RECEIVE    0x49
#define ASI_UPA_CONFIG_REG  0x4A
#define ASI_ESTATE_ERR_EN   0x4B
#define ASI_AFSR            0x4C
#define ASI_AFAR            0x4D
#define ASI_ECACHE_TAG_DATA 0x4E
#define ASI_IMMU            0x50
#define ASI_IMMU_TSB_8KB_PTR 0x51
#define ASI_IMMU_TSB_64KB_PTR 0x52
#define ASI_ITLB_DATA_IN    0x54
#define ASI_ITLB_DATA_ACCESS 0x55
#define ASI_ITLB_TAG_READ   0x56
#define ASI_IMMU_DEMAP      0x57
#define ASI_DMMU            0x58
#define ASI_DMMU_TSB_8KB_PTR 0x59
#define ASI_DMMU_TSB_64KB_PTR 0x5A
#define ASI_DMMU_TSB_DIRECT_PTR 0x5B
#define ASI_DTLB_DATA_IN    0x5C
#define ASI_DTLB_DATA_ACCESS 0x5D
#define ASI_DTLB_TAG_READ   0x5E
#define ASI_DMMU_DEMAP      0x5F
#define ASI_ICACHE_INSTR    0x66
#define ASI_ICACHE_TAG      0x67
#define ASI_ICACHE_PRE_DECODE 0x6E
#define ASI_ICACHE_NEXT_FIELD 0x6F
#define ASI_ECACHE_R        0x76
#define ASI_ECACHE_W        0x7E
#define ASI_BLK_AIUP_L      0x78
#define ASI_BLK_AIUS_L      0x79
#define ASI_BLK_PL          0xF8
#define ASI_BLK_SL          0xF9
#define ASI_INTR_W          0x77
#define ASI_INTR_R          0x7F
#define ASI_P               0x80
#define ASI_S               0x81
#define ASI_PNF             0x82
#define ASI_SNF             0x83
#define ASI_PL              0x88
#define ASI_SL              0x89
#define ASI_PNFL            0x8A
#define ASI_SNFL            0x8B
#define ASI_BLK_AIUP        0x70
#define ASI_BLK_AIUS        0x71
#define ASI_BLK_COMMIT_P    0xE0
#define ASI_BLK_COMMIT_S    0xE1
#define ASI_BLK_P           0xF0
#define ASI_BLK_S           0xF1
#define ASI_BLK_PL          0xF8
#define ASI_BLK_SL          0xF9

/* LSU Control Register bits */
#define LSU_IC              (1ULL << 0)
#define LSU_DC              (1ULL << 1)
#define LSU_IM              (1ULL << 2)
#define LSU_DM              (1ULL << 3)

/* TLB Entry */
typedef struct {
    t_uint64 tag;   /* [63:13]=VA[63:13], [12:0]=Context */
    t_uint64 data;  /* TTE: [63]=V, [62:61]=Size, [60]=NFO, [59]=IE, [40:13]=PA[40:13], [6]=L, [5]=CP, [4]=CV, [3]=E, [2]=P, [1]=W, [0]=G */
    uint8    valid;
} SPARC_TLB_ENTRY;

/* 32-byte Direct-Mapped Micro-TLB Entry */
typedef struct {
    t_uint64 vpn_tag;    /* VA & ~0x1FFFULL */
    uint8   *host_page;  /* host RAM (or PROM for ifetch) page base */
    t_uint64 phys_page;  /* PA & ~0x1FFFULL */
    uint32   gen;
    uint16   ctx_key;    /* [12:0]=ctx, [13]=priv, [14]=bypass, [15]=cle */
    uint16   flags;      /* bit 0 = eff_le (cle ^ tte_ie) */
} SPARC_UTLB_ENTRY;

/* 8 KB Instruction-Fetch Page Cache */
typedef struct {
    t_uint64     vpage_base;
    t_uint64     ppage_base;
    const uint8 *host_page;
    uint32       gen;
    uint16       ctx_key;
    uint8        valid;
    uint8        pad;
} SPARC_IFETCH_PAGE;

/* Lock-free per-vCPU SMC invalidation ring */
#define SPARC_SMC_RING_SIZE 256u
#define SPARC_SMC_RING_MASK (SPARC_SMC_RING_SIZE - 1u)

typedef struct {
    t_uint64 pa;
    t_uint64 len;
} SPARC_SMC_INVAL_ENTRY;

struct SPARC_JIT_STATE;

/* MMU Register Bank */
typedef struct {
    t_uint64 tag_target;
    t_uint64 sfsr;
    t_uint64 sfar;
    t_uint64 tsb;
    t_uint64 tag_access;
    t_uint64 primary_ctx;
    t_uint64 secondary_ctx;
    t_uint64 va_watch;
    t_uint64 pa_watch;
} SPARC_MMU_REGS;

/* CPU State */
typedef struct {
    t_uint64 pc;
    t_uint64 npc;
    t_uint64 r_g_norm[8];
    t_uint64 r_g_alt[8];
    t_uint64 r_g_mmu[8];
    t_uint64 r_g_intr[8];
    t_uint64 regwin[SPARC_NWINDOWS][16]; /* [w][0..7]=%i0..%i7, [w][8..15]=%l0..%l7 */

    uint32   cwp;
    uint32   cansave;
    uint32   canrestore;
    uint32   otherwin;
    uint32   cleanwin;
    uint32   wstate;

    uint32   tl;
    t_uint64 tpc[SPARC_MAXTL + 1];
    t_uint64 tnpc[SPARC_MAXTL + 1];
    t_uint64 tstate[SPARC_MAXTL + 1];
    uint32   tt[SPARC_MAXTL + 1];
    t_uint64 tba;

    uint32   pstate;
    uint32   ccr;
    uint32   asi;
    volatile uint32 irq_dirty;
    t_uint64 y;
    uint32   pil;
    t_uint64 tick;
    t_uint64 tick_cmpr;
    t_uint64 stick_cmpr; /* [US2E] ASR 25 STICK_CMPR (bit 63 = INT_DIS) */
    uint32   softint;
    uint32   fprs;
    t_uint64 gsr;
    t_uint64 ver;

    uint32   f[64];
    t_uint64 fsr;

    t_uint64 lsu_ctrl;
    SPARC_MMU_REGS immu;
    SPARC_MMU_REGS dmmu;
    SPARC_TLB_ENTRY itlb[SPARC_TLB_ENTRIES];
    SPARC_TLB_ENTRY dtlb[SPARC_TLB_ENTRIES];
    uint32   itlb_rr;
    uint32   dtlb_rr;
    uint8    isuper_cnt;
    uint8    dsuper_cnt;
    int8     isuper_idx[4];
    int8     dsuper_idx[4];

    t_uint64 intr_rx_reg;
    t_uint64 intr_data[3];
    t_uint64 xcall_buf[3];
    t_uint64 intr_dispatch_status;
    t_uint64 upa_config;
    t_uint64 estate_err_en;
    t_uint64 afsr;
    t_uint64 afar;

    /* Fast-path RAM, uTLB & ifetch cache */
    uint8   *ram_host_base;
    t_uint64 ram_size_bytes;
    uint32   utlb_igen;
    uint32   utlb_dgen;
    SPARC_IFETCH_PAGE ifetch_page;
    SPARC_UTLB_ENTRY  utlb_ifetch[SPARC_UTLB_I_SIZE];
    SPARC_UTLB_ENTRY  utlb_read[SPARC_UTLB_D_SIZE];
    SPARC_UTLB_ENTRY  utlb_write[SPARC_UTLB_D_SIZE];

    /* Per-vCPU JIT state & SMC invalidation ring */
    struct SPARC_JIT_STATE *jit;
    SPARC_SMC_INVAL_ENTRY smc_ring[SPARC_SMC_RING_SIZE];
    volatile uint32 smc_head;
    volatile uint32 smc_tail;
    volatile uint32 smc_overflow;

    /* Per-vCPU instruction step state */
    t_bool   trap_taken;
    t_bool   ctrl_transfer;
    t_uint64 next_pc_val;
    t_uint64 next_npc_val;
    uint32   last_insn;

    /* Per-vCPU idle detection state (FB-029b: multi-block fixed-point detector) */
#define SPARC_IDLE_SET_MAX        64u
#define SPARC_IDLE_WARM_MAX       8u
#define SPARC_IDLE_PC_HASH_MAX    8u
#define SPARC_IDLE_SAMPLE_INSNS   2048u
#define SPARC_IDLE_ENTER_INSNS    8192u
#define SPARC_IDLE_WARM_INSNS     2048u
#define SPARC_IDLE_PROBE_BUDGET   4096u
#define SPARC_IDLE_RECHECK_BUDGET 256u
#define SPARC_IDLE_RECHECK_INSNS  128u
    t_bool   idle_enabled;
    t_bool   idle_uart_poll;
    uint8    idle_in_loop;
    uint8    idle_set_cnt;
    uint8    idle_warm_cnt;
    uint32   idle_mmio_seq;
    uint32   idle_last_mmio_seq;
    uint32   idle_match_insns;
    uint32   idle_sample_accum;
    t_uint64 idle_tick_credit;
    t_uint64 idle_waits;
    t_uint64 idle_pcs[SPARC_IDLE_SET_MAX];
    t_uint64 idle_hashes[SPARC_IDLE_SET_MAX];
    t_uint64 idle_warm_pcs[SPARC_IDLE_WARM_MAX];
    t_uint64 idle_warm_hashes[SPARC_IDLE_WARM_MAX];

    /* Per-vCPU SMP state (Stage 5: E450 4-way UltraSPARC-II) */
    uint32   upa_mid;
    uint32   cpu_online;          /* 0=offline, 1=running, 2=idled (atomic access) */
    uint32   was_online;          /* preserved across Ctrl-E / STOP for CONT resume */
    uint32   vcpu_stop;           /* 1=request secondary thread exit (atomic access) */
    uint32   ext_pending;         /* fast-path external IRQ pending hint (atomic access) */
    t_uint64 tick_offset;         /* offset relative to sparc_global_tick */
    t_uint64 tick_npt;            /* bit 63 (TICK.NPT) in SMP mode */
    const volatile t_uint64 *gtick_ptr; /* &sparc_global_tick for JIT RD %tick */
} SPARC_CPU;

extern SPARC_CPU sparc_cpus[SPARC_MAX_CPUS];
#define sparc_cpu (sparc_cpus[0])
extern uint32 sparc_ncpus;
extern uint32 sparc_cpu_clock_hz;
extern uint32 sparc_cpu_ecache_bytes;
#if SPARC_MACH_BUS == SPARC_BUS_PSYCHO
extern uint32 sparc_e450_mfg_options;
#endif
extern volatile uint32 sparc_started_cpus;
extern volatile uint32 sparc_smp_active;
extern volatile t_uint64 sparc_global_tick;
extern volatile t_bool sparc_halt_req;
#define sparc_irq_dirty (sparc_cpu.irq_dirty)
extern volatile t_bool sparc_idle_default;
extern uint8 *sparc_mem;
extern t_uint64 sparc_mem_size;
extern DEVICE cpu_dev;
extern DEVICE mmu_dev;
extern REG cpu_reg[];
extern uint32 sim_brk_types;
extern uint32 sim_brk_summ;
extern uint32 sim_brk_dflt;

/* Register window accessors */
static SIM_INLINE t_uint64 sparc_get_reg(const SPARC_CPU *cpu, uint32 r)
{
    if (r == 0)
        return 0;
    if (r < 8) {
        if (cpu->pstate & PSTATE_IG) return cpu->r_g_intr[r];
        if (cpu->pstate & PSTATE_MG) return cpu->r_g_mmu[r];
        if (cpu->pstate & PSTATE_AG) return cpu->r_g_alt[r];
        return cpu->r_g_norm[r];
    }
    if (r < 16)
        return cpu->regwin[(cpu->cwp + 1) & SPARC_MAXWIN][r - 8];
    if (r < 24)
        return cpu->regwin[cpu->cwp & SPARC_MAXWIN][r - 8];
    return cpu->regwin[cpu->cwp & SPARC_MAXWIN][r - 24];
}

static SIM_INLINE void sparc_set_reg(SPARC_CPU *cpu, uint32 r, t_uint64 val)
{
    if (r == 0)
        return;
    if (r < 8) {
        if (cpu->pstate & PSTATE_IG)      cpu->r_g_intr[r] = val;
        else if (cpu->pstate & PSTATE_MG) cpu->r_g_mmu[r] = val;
        else if (cpu->pstate & PSTATE_AG) cpu->r_g_alt[r] = val;
        else                              cpu->r_g_norm[r] = val;
        return;
    }
    if (r < 16)
        cpu->regwin[(cpu->cwp + 1) & SPARC_MAXWIN][r - 8] = val;
    else if (r < 24)
        cpu->regwin[cpu->cwp & SPARC_MAXWIN][r - 8] = val;
    else
        cpu->regwin[cpu->cwp & SPARC_MAXWIN][r - 24] = val;
}

/* Fast big-endian RAM load/store helpers */
static SIM_INLINE t_uint64 sparc_ram_load_be(const uint8 *p, uint32 size)
{
#if SPARC_HOST_LITTLE_ENDIAN && SPARC_HAS_BIT_BUILTINS
    switch (size) {
    case 1: return p[0];
    case 2: { uint16 v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
    case 4: { uint32 v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
    case 8: { t_uint64 v; memcpy(&v, p, 8); return __builtin_bswap64(v); }
    default: return 0;
    }
#else
    t_uint64 v = 0;
    uint32 i;
    for (i = 0; i < size; i++)
        v = (v << 8) | p[i];
    return v;
#endif
}

static SIM_INLINE void sparc_ram_store_be(uint8 *p, uint32 size, t_uint64 val)
{
#if SPARC_HOST_LITTLE_ENDIAN && SPARC_HAS_BIT_BUILTINS
    switch (size) {
    case 1: p[0] = (uint8)val; break;
    case 2: { uint16 v = __builtin_bswap16((uint16)val); memcpy(p, &v, 2); break; }
    case 4: { uint32 v = __builtin_bswap32((uint32)val); memcpy(p, &v, 4); break; }
    case 8: { t_uint64 v = __builtin_bswap64(val); memcpy(p, &v, 8); break; }
    default: break;
    }
#else
    uint32 i;
    for (i = 0; i < size; i++)
        p[i] = (uint8)(val >> ((size - 1u - i) * 8u));
#endif
}

/* Core functions */
void sparc_trap(SPARC_CPU *cpu, uint32 tt);
void sparc_mem_align_trap(SPARC_CPU *cpu, t_uint64 va, uint32 asi, t_bool write, uint32 tt);
t_bool sparc_immu_translate(SPARC_CPU *cpu, t_uint64 va, t_uint64 *pa);
t_bool sparc_dmmu_translate(SPARC_CPU *cpu, t_uint64 va, uint32 asi, t_bool write, t_bool *le, t_bool *nofault, t_uint64 *pa);
t_bool sparc_asi_load(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 size, t_uint64 *val);
t_bool sparc_asi_store(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 size, t_uint64 val);
t_bool sparc_asi_blk_load(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 base_freg);
t_bool sparc_asi_blk_store(SPARC_CPU *cpu, t_uint64 va, uint32 asi, uint32 base_freg);
void sparc_utlb_invalidate(SPARC_CPU *cpu);
void sparc_utlb_invalidate_i(SPARC_CPU *cpu);
void sparc_utlb_invalidate_d(SPARC_CPU *cpu);
void sparc_utlb_evict_write_phys(SPARC_CPU *cpu, t_uint64 ppage);
void sparc_ifetch_invalidate(SPARC_CPU *cpu);
t_bool sparc_ifetch_fast(SPARC_CPU *cpu, t_uint64 va, uint32 *insn_out);
uint16 sparc_immu_ctx_key(const SPARC_CPU *cpu);
void sparc_exec_fpop1(SPARC_CPU *cpu, uint32 insn);
void sparc_exec_fpop2(SPARC_CPU *cpu, uint32 insn);
void sparc_exec_vis(SPARC_CPU *cpu, uint32 insn);
t_bool sparc_eval_icc_xcc(uint32 ccr, uint32 cond, t_bool use_xcc);
t_bool sparc_eval_fcc(t_uint64 fsr, uint32 cc, uint32 cond);

/* Board hooks (implemented in ultra5_io.c / ultra5_prom.c) */
t_bool sparc_phys_read(t_uint64 pa, uint32 size, t_uint64 *val);
t_bool sparc_phys_write(t_uint64 pa, uint32 size, t_uint64 val);
const uint8 *sparc_phys_host_ptr(t_uint64 pa_page);
void sparc_prom_hypercall(SPARC_CPU *cpu, uint32 imm);
void sparc_check_irqs(SPARC_CPU *cpu);
void sparc_vcpu_wake(SPARC_CPU *cpu);
void sparc_notify_all_vcpus(void);
void sparc_xcall_send(SPARC_CPU *target, t_uint64 d0, t_uint64 d1, t_uint64 d2);
void sparc_intr_lock(void);
void sparc_intr_unlock(void);
void sparc_io_lock(void);
void sparc_io_unlock(void);
t_bool sparc_vcpu_is_online(uint32 mid);
t_stat sparc_smp_start_cpu(uint32 cpuid, t_uint64 pc, t_uint64 arg);
void sparc_smp_stop_self(SPARC_CPU *cpu);
void sparc_smp_idle_self(SPARC_CPU *cpu);
t_stat sparc_smp_resume_cpu(uint32 cpuid);
void sparc_smp_pause_all(void);
void sparc_smp_stop_all(void);
void sparc_smp_resume_all(void);
void ultra5_io_poll_done(void);
t_bool ultra5_io_has_active_cmd(void);
void ultra5_io_quiesce(void);
void ultra5_hme_quiesce(void);

#endif /* _SPARC_DEFS_H_ */
