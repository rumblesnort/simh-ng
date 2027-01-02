/* mips_defs.h: MIPS-III / R4400 architecture definitions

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
               - Ch. 4-5: CP0 registers, Status/Cause/ExcCode, 48-entry TLB
               - Ch. 6-7: CP1 FPU (FIR, FCSR)
     [KN05SYS] DECsystem 5900 / KN03 / KN05 System Manuals (480 MB max RAM)
*/

#ifndef _MIPS_DEFS_H_
#define _MIPS_DEFS_H_ 0

#include "sim_defs.h"
#include "mips_caps.h"
#if MIPS_HAS_PTHREAD
#include <pthread.h>
#include <stdatomic.h>
#endif

/* Simulator stops */
#define STOP_HALT       1
#define STOP_IBKPT      2
#define STOP_UNIMP      3
#define STOP_MCHECK     4

/* Configuration */
#define MIPS_MAX_CPUS   4
#define MIPS_TLB_ENTRIES       64
#define MIPS_R4400_TLB_ENTRIES 48
#define MIPS_R10K_TLB_ENTRIES  64
#define MIPS_R3000_TLB_ENTRIES 64
#define MIPS_INITMEMSIZE (64u * 1024u * 1024u)
#define MIPS_MAXMEMSIZE  (480u * 1024u * 1024u)
#define TMR_CLK         0

/* Instruction field extraction */
#define MIPS_OP(i)      (((i) >> 26) & 0x3Fu)
#define MIPS_RS(i)      (((i) >> 21) & 0x1Fu)
#define MIPS_RT(i)      (((i) >> 16) & 0x1Fu)
#define MIPS_RD(i)      (((i) >> 11) & 0x1Fu)
#define MIPS_SA(i)      (((i) >> 6) & 0x1Fu)
#define MIPS_FN(i)      ((i) & 0x3Fu)
#define MIPS_IMM(i)     ((i) & 0xFFFFu)
#define MIPS_SIMM(i)    ((int32)(int16)((i) & 0xFFFFu))
#define MIPS_TARGET(i)  ((i) & 0x03FFFFFFu)
#define MIPS_FMT(i)     (((i) >> 21) & 0x1Fu)
#define MIPS_FT(i)      (((i) >> 16) & 0x1Fu)
#define MIPS_FS(i)      (((i) >> 11) & 0x1Fu)
#define MIPS_FD(i)      (((i) >> 6) & 0x1Fu)

/* Sign extension */
#define SEXT32(x)       ((t_uint64)(t_int64)(int32)(uint32)(x))

/* CP0 register indices */
#define CP0_INDEX       0
#define CP0_RANDOM      1
#define CP0_ENTRYLO0    2
#define CP0_ENTRYLO1    3
#define CP0_CONTEXT     4
#define CP0_PAGEMASK    5
#define CP0_WIRED       6
#define CP0_BADVADDR    8
#define CP0_COUNT       9
#define CP0_ENTRYHI     10
#define CP0_COMPARE     11
#define CP0_STATUS      12
#define CP0_CAUSE       13
#define CP0_EPC         14
#define CP0_PRID        15
#define CP0_CONFIG      16
#define CP0_LLADDR      17
#define CP0_WATCHLO     18
#define CP0_WATCHHI     19
#define CP0_XCONTEXT    20
#define CP0_FRAMEMASK   21      /* [R10KUM] Ch. 4: R10000/R12000 FrameMask */
#define CP0_ECC         26
#define CP0_CACHEERR    27
#define CP0_TAGLO       28
#define CP0_TAGHI       29
#define CP0_ERROREPC    30

/* CP0 Status bits */
#define ST_IE           (1u << 0)
#define ST_EXL          (1u << 1)
#define ST_ERL          (1u << 2)
#define ST_KSU_SHIFT    3
#define ST_KSU_MASK     (3u << 3)
#define  KSU_K          0
#define  KSU_S          1
#define  KSU_U          2
#define ST_UX           (1u << 5)
#define ST_SX           (1u << 6)
#define ST_KX           (1u << 7)
#define ST_IM_SHIFT     8
#define ST_IM_MASK      (0xFFu << 8)
#define ST_DE           (1u << 16)
#define ST_SR           (1u << 20)
#define ST_TS           (1u << 21)
#define ST_BEV          (1u << 22)
#define ST_RE           (1u << 25)
#define ST_FR           (1u << 26)
#define ST_RP           (1u << 27)
#define ST_CU0          (1u << 28)
#define ST_CU1          (1u << 29)
#define ST_CU2          (1u << 30)
#define ST_CU3          (1u << 31)

/* R2000/R3000 CP0 Status bits */
#define ST_R3K_IEC      (1u << 0)
#define ST_R3K_KUC      (1u << 1)
#define ST_R3K_ISC      (1u << 16)
#define ST_R3K_SWC      (1u << 17)
#define ST_R3K_CM       (1u << 19)

/* CP0 Cause bits */
#define CAUSE_EXC_SHIFT 2
#define CAUSE_EXC_MASK  (0x1Fu << 2)
#define CAUSE_IP_SHIFT  8
#define CAUSE_IP_MASK   (0xFFu << 8)
#define CAUSE_IP0       (1u << 8)
#define CAUSE_IP1       (1u << 9)
#define CAUSE_IP2       (1u << 10)
#define CAUSE_IP3       (1u << 11)
#define CAUSE_IP4       (1u << 12)
#define CAUSE_IP5       (1u << 13)
#define CAUSE_IP6       (1u << 14)
#define CAUSE_IP7       (1u << 15)
#define CAUSE_CE_SHIFT  28
#define CAUSE_CE_MASK   (3u << 28)
#define CAUSE_BD        (1u << 31)

/* Exception codes */
#define EXC_INT         0
#define EXC_MOD         1
#define EXC_TLBL        2
#define EXC_TLBS        3
#define EXC_ADEL        4
#define EXC_ADES        5
#define EXC_IBE         6
#define EXC_DBE         7
#define EXC_SYS         8
#define EXC_BP          9
#define EXC_RI          10
#define EXC_CPU         11
#define EXC_OV          12
#define EXC_TR          13
#define EXC_FPE         15
#define EXC_WATCH       23

/* R4400 / R3000 / R2000 IDs */
#define MIPS_PRID_R2000 0x00000120u
#define MIPS_PRID_R3000 0x00000230u
#define MIPS_PRID_R4000 0x00000430u
#define MIPS_PRID_R4400 0x00000450u
#define MIPS_PRID_R4600 0x00002020u
#define MIPS_PRID_R5000  0x00002321u
#define MIPS_PRID_R10000 0x00000926u    /* [R10KUM] §4.1: R10000 rev 2.6 */
#define MIPS_PRID_R12000 0x00000E23u    /* [R10KUM] R12000 rev 2.3 */
#define MIPS_FIR_R2010   0x00000200u
#define MIPS_FIR_R3010   0x00000300u
#define MIPS_FIR_R4400   0x00000500u
#define MIPS_FIR_R4600   0x00002020u
#define MIPS_FIR_R5000   0x00002321u
#define MIPS_FIR_R10000  0x00000900u    /* [R10KUM] §7.1: R10000 FCR0 */
#define MIPS_FIR_R12000  0x00000E00u    /* [R10KUM] R12000 FCR0 */

/* Memory access types */
#define ACC_IFETCH      0
#define ACC_LOAD        1
#define ACC_STORE       2

/* Debug flags */
#define DBG_CPU         0x0001
#define DBG_EXC         0x0002
#define DBG_TLB         0x0004
#define DBG_FPU         0x0008
#define DBG_IO          0x0010
#define DBG_IRQ         0x0020

typedef struct {
    uint32 pagemask;
    t_uint64 entryhi;
    t_uint64 entrylo0;
    t_uint64 entrylo1;
    uint8 global;
} MIPS_TLB_ENTRY;

#ifndef MIPS_UTLB_SIZE
#define MIPS_UTLB_SIZE  4096u
#endif
#define MIPS_UTLB_MASK  (MIPS_UTLB_SIZE - 1u)

typedef struct {
    t_uint64 vpn_tag;
    uint8 *host_page;
    t_uint64 phys_page;
    uint32 gen;
    uint16 asid_ctx;
} MIPS_UTLB_ENTRY;

typedef struct {
    t_uint64 vpage_base;
    t_uint64 ppage_base;
    const uint8 *host_page;
    uint32 gen;
    uint16 asid_ctx;
    t_bool valid;
} MIPS_IFETCH_PAGE;

struct MIPS_JIT_STATE;

typedef struct {
    t_uint64 pc;
    t_uint64 gpr[32];
    t_uint64 hi;
    t_uint64 lo;
    t_uint64 cp0[32];
    t_uint64 fpr[32];
    uint32 fir;
    uint32 fcsr;
    t_bool in_delay_slot;
    t_bool nullify_delay;
    t_uint64 delay_pc;
    t_bool ll_bit;
    t_uint64 ll_addr;
    uint32 hw_irq;
    uint32 idle_dirty;
    /* Multi-block fixed-point idle detection state (FB-029b) */
#define MIPS_IDLE_SET_MAX        64u
#define MIPS_IDLE_WARM_MAX       8u
#define MIPS_IDLE_PC_HASH_MAX    8u
#define MIPS_IDLE_SAMPLE_INSNS   2048u
#define MIPS_IDLE_ENTER_INSNS    8192u
#define MIPS_IDLE_WARM_INSNS     2048u
#define MIPS_IDLE_RECHECK_INSNS  128u
    uint8    idle_in_loop;
    uint8    idle_set_cnt;
    uint8    idle_warm_cnt;
    uint32   idle_mmio_seq;
    uint32   idle_last_mmio_seq;
    uint32   idle_match_insns;
    uint32   idle_sample_accum;
    t_uint64 idle_waits;
    t_uint64 idle_pcs[MIPS_IDLE_SET_MAX];
    t_uint64 idle_hashes[MIPS_IDLE_SET_MAX];
    t_uint64 idle_warm_pcs[MIPS_IDLE_WARM_MAX];
    t_uint64 idle_warm_hashes[MIPS_IDLE_WARM_MAX];
#if MIPS_HAS_PTHREAD
    _Atomic uint32 ext_irq_mask;
#endif
    uint32 count_sub;
    uint32 count_hz;            /* CP0_COUNT wall-clock Hz (PClock / 2) */
    t_uint64 count_base_ns;     /* Monotonic clock anchor (ns) */
    uint32 count_base_val;      /* CP0_COUNT value at count_base_ns */
    uint32 count_sync_rem;      /* Interpreter sync countdown */
    t_bool compare_armed;
    t_bool halted;
    t_bool cpu_active;
    t_bool is_r3000;
    t_bool is_r10k;             /* [R10KUM] 64-entry TLB, 44-bit XKPHYS */
    t_bool is_mips4;            /* [R10KUM] MIPS IV ISA (MOVZ/MOVN/COP1X/FCC0-7) */
    uint8 *ram_host_base;
    t_uint64 ram_phys_base;
    t_addr ram_size_bytes;
    uint32 utlb_igen;
    uint32 utlb_dgen;
    uint16 cur_ctx;
    MIPS_IFETCH_PAGE ifetch_page;
    MIPS_UTLB_ENTRY utlb_ifetch[MIPS_UTLB_SIZE];
    MIPS_UTLB_ENTRY utlb_read[MIPS_UTLB_SIZE];
    MIPS_UTLB_ENTRY utlb_write[MIPS_UTLB_SIZE];
    uint8 r3k_dcache[65536];
    uint8 r3k_icache[65536];
    uint32 r3k_dtag[16384];
    uint32 r3k_itag[16384];
    uint32 scache_tags[65536]; /* 1 MB R4400SC secondary cache tags (min 16B line) */
    MIPS_TLB_ENTRY tlb[MIPS_TLB_ENTRIES];
    uint32 cpu_id;
    struct MIPS_JIT_STATE *jit;
} MIPS_CPU;

extern MIPS_CPU mips_cpu[MIPS_MAX_CPUS];
extern uint32 mips_ncpus;
extern uint32 mips_cur_cpu;
#define CPU (&mips_cpu[mips_cur_cpu])

#if MIPS_HAS_PTHREAD
extern pthread_mutex_t mips_bus_lock;
extern pthread_mutex_t mips_llsc_lock;
extern _Atomic t_uint64 mips_ll_active_mask;
#endif
void mips_llsc_clear_pa(t_uint64 pa);

extern DEVICE cpu_dev;
extern DEVICE tlb_dev;
extern REG cpu_reg[];

/* Platform bus callbacks */
uint8 *mips_ram_ptr(t_addr *ram_size);
void mips_board_ram_set(uint8 *host_base, t_uint64 phys_base, t_addr size_bytes);
void mips_ifetch_invalidate_all(void);
void mips_ifetch_invalidate_phys(t_uint64 pa, t_uint64 len);
t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val);
t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val);
void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val);
void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val);
void mips_irq_set(uint32 cpu_id, uint32 ip_bit);
void mips_irq_clr(uint32 cpu_id, uint32 ip_bit);
void mips_smp_start_cpu(uint32 cpu_id, t_uint64 start_pc);
void mips_smp_stop_cpu(uint32 cpu_id);
void mips_smp_join_all(void);
uint32 mips_current_cpu_id(void);
void mips_idle_wake(void);
void mips_event_activate(UNIT *uptr, int32 event_time);
void mips_event_cancel(UNIT *uptr);

/* MMU & FPU & Exception interfaces */
t_bool mips_vtop(MIPS_CPU *c, t_uint64 va, uint32 access, t_uint64 *pa,
                 uint32 *exc_code, t_bool *is_tlb_refill, t_bool *is_xtlb);
void mips_tlb_reset(MIPS_CPU *c);
void mips_utlb_invalidate(MIPS_CPU *c);
void mips_utlb_invalidate_i(MIPS_CPU *c);
void mips_utlb_invalidate_d(MIPS_CPU *c);
void mips_utlb_evict_phys_write(MIPS_CPU *c, t_uint64 ppage);
void mips_tlbr(MIPS_CPU *c);
void mips_tlbwi(MIPS_CPU *c);
void mips_tlbwr(MIPS_CPU *c);
void mips_tlbp(MIPS_CPU *c);
t_bool mips_fpu_exec(MIPS_CPU *c, uint32 inst);
t_bool mips_cop1x_fp_exec(MIPS_CPU *c, uint32 inst);
t_bool mips_fpu_get_fcc(const MIPS_CPU *c, uint32 cc);
void mips_exception(MIPS_CPU *c, uint32 exc_code, t_uint64 badva,
                    t_bool tlb_refill, t_bool xtlb, uint32 ce);

#endif /* _MIPS_DEFS_H_ */
