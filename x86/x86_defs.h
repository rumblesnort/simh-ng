/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_defs.h: Clean-room Dual Pentium Pro (P6) PC/AT simulator definitions
 * and thin peripheral bus callbacks for SIMH.
 *
 * Emulated processor target:
 *   - Dual Intel Pentium Pro 200 MHz (1 MB on-package L2 cache)
 *   - CPUID Signature: 0x00000619 (Family 6, Model 1, Stepping 9)
 *   - Vendor String:   "GenuineIntel"
 *   - Dual SMP (2 CPUs: APIC ID 0 BSP, APIC ID 1 AP)
 *
 * Architecture references:
 *   - Intel 64 and IA-32 Architectures Software Developer's Manual, Vol. 1, 2 & 3
 *   - Intel Pentium Pro Family Developer's Manual, Vol. 1 & 2
 *   - Intel MultiProcessor Specification, Version 1.4
 *   - IBM PC/AT Technical Reference (8259A, 8254, 8237A, MC146818, 8042)
 *   - ATA/ATAPI-4 Specification (IDE primary channel 0x1F0-0x1F7, 0x3F6)
 *   - NS16550D UART Datasheet (COM1 0x3F8-0x3FF)
 */

#ifndef X86_DEFS_H_
#define X86_DEFS_H_

#include "sim_defs.h"
#include "sim_disk.h"
#include "x86_caps.h"
#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>

#define X86_MAX_CPUS        2u                     /* Dual Pentium Pro SMP */
#define X86_MEM_DEFAULT     (64u * 1024u * 1024u)  /* 64 MB physical RAM */
#define X86_MEM_MAX         (512u * 1024u * 1024u) /* 512 MB max RAM (Intel 440FX) */
#define X86_ROM_MAX         (64u * 1024u)          /* up to 64 KB BIOS ROM */
#define X86_ROM_TOP         0x100000u              /* 1 MB top of real-mode space */
#define X86_A20_MASK_OFF    0x000FFFFFu
#define X86_A20_MASK_ON     0xFFFFFFFFu

/* Local APIC & I/O APIC bases (Intel P6 / 82093AA defaults) */
#define X86_LAPIC_BASE      0xFEE00000u
#define X86_LAPIC_SIZE      0x00001000u
#define X86_IOAPIC_BASE     0xFEC00000u
#define X86_IOAPIC_SIZE     0x00001000u
#define X86_MP_FP_ADDR      0x0009FC00u /* _MP_ floating pointer in EBDA */
#define X86_MP_CT_ADDR      0x0009FC20u /* PCMP configuration table */

/* SVGA / S3 Trio64V+ & VBE 2.0 Linear Framebuffer (PCI BAR0, 16 MB) */
#define X86_VGA_LFB_BASE    0xE0000000u
#define X86_VGA_VRAM_SIZE   (16u * 1024u * 1024u)

/* Pentium Pro CPUID identity & feature flags (SDM Vol. 2 / Pentium Pro DM) */
#define PPRO_CPUID_MAX_LEAF 2u
#define PPRO_CPUID_SIG      0x00000619u /* Family 6, Model 1, Stepping 9 */
#define PPRO_FEAT_FPU       (1u << 0)
#define PPRO_FEAT_VME       (1u << 1)
#define PPRO_FEAT_DE        (1u << 2)
#define PPRO_FEAT_PSE       (1u << 3)
#define PPRO_FEAT_TSC       (1u << 4)
#define PPRO_FEAT_MSR       (1u << 5)
#define PPRO_FEAT_PAE       (1u << 6)
#define PPRO_FEAT_MCE       (1u << 7)
#define PPRO_FEAT_CX8       (1u << 8)
#define PPRO_FEAT_APIC      (1u << 9)
#define PPRO_FEAT_MTRR      (1u << 12)
#define PPRO_FEAT_PGE       (1u << 13)
#define PPRO_FEAT_MCA       (1u << 14)
#define PPRO_FEAT_CMOV      (1u << 15)
#define PPRO_CPUID_EDX      (PPRO_FEAT_FPU | PPRO_FEAT_DE  | \
                             PPRO_FEAT_PSE | PPRO_FEAT_TSC | PPRO_FEAT_MSR | \
                             PPRO_FEAT_MCE | PPRO_FEAT_CX8 | \
                             PPRO_FEAT_APIC | PPRO_FEAT_MTRR | PPRO_FEAT_PGE | \
                             PPRO_FEAT_MCA | PPRO_FEAT_CMOV)
                             /* PAE omitted until PAE 3-level paging is implemented. */

/* Key P6 & AMD64 K8 MSRs [AMD64-APM] Vol. 2 §3.1.7 */
#define MSR_IA32_TSC        0x00000010u
#define MSR_IA32_APIC_BASE  0x0000001Bu
#define MSR_IA32_MTRRCAP    0x000000FEu
#define MSR_IA32_PAT        0x00000277u
#define MSR_IA32_MTRR_DEF   0x000002FFu
#define MSR_IA32_EFER       0xC0000080u
#define MSR_IA32_STAR       0xC0000081u
#define MSR_IA32_LSTAR      0xC0000082u
#define MSR_IA32_CSTAR      0xC0000083u
#define MSR_IA32_SFMASK     0xC0000084u
#define MSR_IA32_FS_BASE    0xC0000100u
#define MSR_IA32_GS_BASE    0xC0000101u
#define MSR_IA32_KGS_BASE   0xC0000102u

/* IA32_EFER bits */
#define EFER_SCE            (1ULL << 0)
#define EFER_LME            (1ULL << 8)
#define EFER_LMA            (1ULL << 10)
#define EFER_NXE            (1ULL << 11)

/* Machine / Board profiles */
#define X86_MACH_PR440FX    0u
#define X86_MACH_K8         1u

/* Stop codes */
#define STOP_HALT           1
#define STOP_IBKPT          2
#define STOP_INVOP          3
#define STOP_MEM            4
#define STOP_POWEROFF       5

/* General-purpose register indices (Intel encoding order) */
#define REG_AX              0
#define REG_CX              1
#define REG_DX              2
#define REG_BX              3
#define REG_SP              4
#define REG_BP              5
#define REG_SI              6
#define REG_DI              7

/* Segment register indices */
#define SEG_ES              0
#define SEG_CS              1
#define SEG_SS              2
#define SEG_DS              3
#define SEG_FS              4
#define SEG_GS              5

/* EFLAGS bits (architectural positions) */
#define FL_CF               (1u << 0)
#define FL_PF               (1u << 2)
#define FL_AF               (1u << 4)
#define FL_ZF               (1u << 6)
#define FL_SF               (1u << 7)
#define FL_TF               (1u << 8)
#define FL_IF               (1u << 9)
#define FL_DF               (1u << 10)
#define FL_OF               (1u << 11)
#define FL_IOPL_MASK        (3u << 12)
#define FL_NT               (1u << 14)
#define FL_RF               (1u << 16)
#define FL_VM               (1u << 17)
#define FL_ID               (1u << 21)
#define FL_MASK             0x00277FD5u

/*
 * Thin bus/device callback interface.
 * Allows PC/AT peripherals (including future decoupled alpha_periph.c devices:
 * FD0 82077AA, IDE CMD646, KBD i8042, VGA S3 Trio64V+, SB16) to attach to the
 * x86 machine without depending on Alpha CPU/MMU/PALcode headers.
 */
typedef struct x86_bus_cb {
    void    *ctx;
    uint32 (*io_rd)(void *ctx, uint16 port, uint32 size);
    void   (*io_wr)(void *ctx, uint16 port, uint32 val, uint32 size);
    uint32 (*mem_rd)(void *ctx, uint32 paddr, uint32 size);
    void   (*mem_wr)(void *ctx, uint32 paddr, uint32 val, uint32 size);
    void   (*irq_set)(void *ctx, uint32 irq, t_bool level);
    t_bool (*dma_rd)(void *ctx, uint32 paddr, uint8 *buf, uint32 len);
    t_bool (*dma_wr)(void *ctx, uint32 paddr, const uint8 *buf, uint32 len);
} X86_BUS_CB;

/* Thin external peripheral hook (for alpha_periph.c devices or add-ons) */
typedef struct x86_periph_ops {
    const char *name;
    t_bool (*io_rd)(uint16 port, uint32 size, uint32 *val);
    t_bool (*io_wr)(uint16 port, uint32 val, uint32 size);
    t_bool (*mem_rd)(uint32 paddr, uint32 size, uint32 *val);
    t_bool (*mem_wr)(uint32 paddr, uint32 val, uint32 size);
    void   (*reset)(const X86_BUS_CB *cb);
} X86_PERIPH_OPS;

/* Descriptor table pseudo-register (GDTR / IDTR) */
typedef struct x86_dtr {
    uint32   base;
    t_uint64 base64;
    uint16   limit;
} X86_DTR;

/* Cached segment descriptor (hidden portion loaded on selector write) */
typedef struct x86_seg_cache {
    uint32   base;
    t_uint64 base64;
    uint32   limit;
    uint8    access;
    t_bool   db32;            /* D/B bit: TRUE = 32-bit default operand/stack size */
    t_bool   gran;            /* G bit: TRUE = 4 KB limit granularity */
    t_bool   l;               /* L bit (bit 53): TRUE = 64-bit code segment (Long Mode) */
} X86_SEG_CACHE;

/* x87 FPU state (P6 integrated IEEE-754 FPU) */
typedef struct x86_fpu_state {
    double st[8];
    uint16 fcw;             /* Control word (reset 0x037F) */
    uint16 fsw;             /* Status word */
    uint16 ftw;             /* Tag word (reset 0xFFFF = all empty) */
    int    top;             /* Stack top index (0..7) */
} X86_FPU;

/* CR0 / CR4 control bits */
#define CR0_PE              (1u << 0)
#define CR0_MP              (1u << 1)
#define CR0_EM              (1u << 2)
#define CR0_TS              (1u << 3)
#define CR0_ET              (1u << 4)
#define CR0_WP              (1u << 16)
#define CR0_NW              (1u << 29)
#define CR0_CD              (1u << 30)
#define CR0_PG              (1u << 31)
#define CR4_PSE             (1u << 4)
#define CR4_PAE             (1u << 5)
#define CR4_PGE             (1u << 7)
#define CR4_OSFXSR          (1u << 9)
#define CR4_OSXMMEXCPT      (1u << 10)

/* Software TLB for fast linear->host-RAM translation (interpreter & ARM64 JIT) */
#define X86_TLB_BITS        12u
#define X86_TLB_ENTRIES     (1u << X86_TLB_BITS)   /* 4096 direct-mapped entries */
#define X86_TLB_MASK        (X86_TLB_ENTRIES - 1u)

typedef struct x86_tlb_entry {
    uint32 tag;             /* (lin & ~0xFFF) | (cpl3 ? 2 : 0) | 1; 0 = invalid */
    uint32 paddr_base;      /* physical 4 KB page base; bit 0 = PTE.G (Global) */
    uint8 *host_base;       /* x86_sys.mem + paddr_base (direct RAM pages only) */
} X86_TLB_ENTRY;

/* Software TLB for Long Mode 4-level paging (64-entry direct-mapped) */
#define X86_LM_TLB_ENTRIES  64u
#define X86_LM_TLB_MASK     (X86_LM_TLB_ENTRIES - 1u)

typedef struct x86_lm_tlb_entry {
    t_uint64 va_page;       /* Canonical 4 KB virtual page base */
    t_uint64 pa_page;       /* Physical 4 KB page base */
    uint8    flags;         /* bit0=valid, bit1=W, bit2=U, bit3=NX, bit4=G, bit5=D */
} X86_LM_TLB_ENTRY;

/* Per-CPU state (Dual Pentium Pro SMP) */
typedef struct x86_cpu_ctx {
    uint32 apic_id;         /* 0 = BSP, 1 = AP */
    t_bool active;          /* TRUE for BSP on reset; AP waits for INIT/SIPI */
    uint32 er[8];           /* EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI */
    uint16 seg[6];          /* ES, CS, SS, DS, FS, GS */
    X86_SEG_CACHE segc[6];  /* Hidden descriptor cache */
    uint32 eip;
    uint32 eflags;
    uint32 step_eip;        /* EIP at start of current insn (for #PF/#GP recovery) */
    uint32 step_esp;        /* ESP at start of current insn (for #PF/#GP recovery) */
    uint32 step_eflags;     /* EFLAGS at start of current insn (for #PF/#GP recovery) */
    t_bool step_eflags_valid; /* TRUE only during interpreted x86_step(), FALSE in JIT */
    uint32 intr_depth;      /* Nested exception/IRQ delivery depth (for #DF / triple-fault) */
    X86_TLB_ENTRY *tlb_rd;  /* Per-CPU 4096-entry read TLB (direct RAM pages) */
    X86_TLB_ENTRY *tlb_wr;  /* Per-CPU 4096-entry write TLB (non-code RAM pages) */
    uint32 cr0, cr2, cr3, cr4;
    uint32 dr[8];
    X86_DTR gdtr, idtr;
    uint16 ldtr, tr;
    X86_SEG_CACHE ldtr_c, tr_c;
    X86_FPU fpu;
    t_uint64 msr_apic_base;
    t_uint64 msr_mtrr_def;
    t_uint64 tsc;
    t_bool halted;
    t_uint64 insn_count;
    /* Per-vCPU decode / fault / TLB sync state (Phase 3 SMP-safe) */
    int32  seg_ovr;
    int32  rep;
    t_bool op32;
    t_bool addr32;
    t_bool lock_pfx;
    t_bool in_step;
    t_bool irq_shadow;
    t_bool sup_access;
    t_bool tlb_last_global;
    jmp_buf fault_jb;
    _Atomic uint32 tlb_flush_all_req;
    _Atomic uint32 tlb_flush_wr_req;
    pthread_mutex_t wake_mu;
    pthread_cond_t  wake_cv;
    _Atomic uint32  wake_seq;
    /* AMD64 K8 Long Mode & MMX/SSE/SSE2 state (active when machine == K8 / EFER.LMA) */
    t_uint64 r64[16];       /* RAX..R15 */
    t_uint64 rip;           /* 64-bit instruction pointer */
    t_uint64 rflags;        /* 64-bit RFLAGS */
    t_uint64 cr2_64;        /* 64-bit CR2 fault linear address */
    t_uint64 cr3_64;        /* 64-bit CR3 PML4 physical address */
    uint8    cr8;           /* 64-bit CR8 Task Priority Register (bits 3:0) */
    t_uint64 efer;          /* IA32_EFER (0xC0000080) */
    t_uint64 msr_star;      /* 0xC0000081 */
    t_uint64 msr_lstar;     /* 0xC0000082 */
    t_uint64 msr_cstar;     /* 0xC0000083 */
    t_uint64 msr_sfmask;    /* 0xC0000084 */
    t_uint64 msr_fs_base;   /* 0xC0000100 */
    t_uint64 msr_gs_base;   /* 0xC0000101 */
    t_uint64 msr_kgs_base;  /* 0xC0000102 (KernelGSBase) */
    t_uint64 msr_pat;       /* 0x00000277 */
    t_uint64 msr_mtrr_physbase[8]; /* 0x200, 0x202, ... 0x20E */
    t_uint64 msr_mtrr_physmask[8]; /* 0x201, 0x203, ... 0x20F */
    t_uint64 msr_mtrr_fix[11];     /* 0x250, 0x258, 0x259, 0x268..0x26F */
    t_uint64 msr_k8_syscfg;        /* 0xC0010010 */
    t_uint64 msr_k8_hwcr;          /* 0xC0010015 */
    t_uint64 msr_k8_top_mem;       /* 0xC001001A */
    t_uint64 msr_k8_top_mem2;      /* 0xC001001D */
    t_uint64 mm[8];         /* MMX registers MM0..MM7 */
    t_uint64 xmm[16][2];    /* SSE/SSE2 registers XMM0..XMM15 ([0]=lo64, [1]=hi64) */
    uint32   mxcsr;         /* SSE MXCSR control/status (reset 0x1F80) */
    uint8    lm_rex;        /* Current 64-bit REX prefix (0 or 0x40..0x4F) */
    t_bool   lm_faulted;    /* Internal fault flag inside x86_lm_step */
    uint32   lm_fault_vec;  /* Pending exception vector in Long Mode */
    uint32   lm_fault_err;  /* Pending exception error code in Long Mode */
    uint32   lm_intr_depth; /* Nested exception/IRQ depth in Long Mode */
    X86_LM_TLB_ENTRY lm_tlb[X86_LM_TLB_ENTRIES];
    t_uint64 lm_fetch_va_page;
    t_uint64 lm_fetch_pa_page;
    t_bool   lm_fetch_valid;
    uint8   *lm_fetch_host; /* Direct RAM host pointer for current fetch page */
} X86_CPU_CTX;

/* Shared system state */
typedef struct x86_sys_state {
    uint32   ncpus;
    uint32   machine;       /* X86_MACH_PR440FX (default) or X86_MACH_K8 */
    t_bool   a20_enabled;
    t_bool   nofastboot;    /* FALSE = FASTBOOT enabled (default), TRUE = NOFASTBOOT */
    uint32   mem_size;      /* Low-4GB addressable RAM bytes */
    t_uint64 mem_size64;    /* Total configured RAM bytes (supports >4 GB on K8) */
    uint8   *mem;
    uint32   rom_base;      /* physical start of BIOS ROM (e.g. 0xFE000 or 0xF0000) */
    uint32   rom_size;
    uint8    rom[X86_ROM_MAX];
} X86_SYS;

extern X86_SYS x86_sys;
extern X86_CPU_CTX x86_cpus[X86_MAX_CPUS];
extern const X86_BUS_CB x86_bus;

/* CPU functions (x86_cpu.c) */
extern t_stat x86_cpu_reset (DEVICE *dptr);
extern t_stat x86_cpu_boot (int32 unitno, DEVICE *dptr);
extern void   x86_intr (X86_CPU_CTX *ctx, uint8 vec);
extern void   x86_register_periph (const X86_PERIPH_OPS *ops);
extern void   x86_cmos_set_fastboot (t_bool enable);
extern t_stat x86_optrom_load (uint32 base_addr, const char *path);

/* AMD64 K8 Long Mode & MMX/SSE/SSE2 engine (x86_longmode.c / x86_sse.c) */
extern t_stat x86_lm_step (X86_CPU_CTX *ctx);
extern void   x86_lm_sync_from_32 (X86_CPU_CTX *ctx);
extern void   x86_lm_sync_to_32 (X86_CPU_CTX *ctx);
extern void   x86_lm_update_lma (X86_CPU_CTX *ctx);
extern t_bool x86_lm_translate (X86_CPU_CTX *ctx, t_uint64 va, t_bool is_write,
                                t_bool is_exec, t_bool is_user, t_uint64 *out_pa);
extern t_bool x86_lm_translate_ex (X86_CPU_CTX *ctx, t_uint64 va, t_bool is_write,
                                   t_bool is_exec, t_bool is_user, t_bool is_stack,
                                   t_uint64 *out_pa);
extern t_bool x86_lm_rd_mem (X86_CPU_CTX *ctx, t_uint64 va, void *dst, uint32 len, t_bool is_exec);
extern t_bool x86_lm_wr_mem (X86_CPU_CTX *ctx, t_uint64 va, const void *src, uint32 len);
extern t_bool x86_lm_rd_mem_ex (X86_CPU_CTX *ctx, t_uint64 va, void *dst, uint32 len,
                                t_bool is_exec, t_bool is_stack);
extern t_bool x86_lm_wr_mem_ex (X86_CPU_CTX *ctx, t_uint64 va, const void *src, uint32 len,
                                t_bool is_stack);
extern void   x86_lm_raise_fault (X86_CPU_CTX *ctx, uint32 vec, uint32 err);
extern void   x86_lm_deliver_irq (X86_CPU_CTX *ctx, uint8 vec);
extern void   x86_lm_tlb_flush_all (X86_CPU_CTX *ctx);
extern void   x86_lm_tlb_flush_nonglobal (X86_CPU_CTX *ctx);
extern void   x86_lm_tlb_invlpg (X86_CPU_CTX *ctx, t_uint64 va);
extern void   x86_k8_cpuid (X86_CPU_CTX *ctx, uint32 leaf,
                            uint32 *a, uint32 *b, uint32 *c, uint32 *d);
extern t_bool x86_lm_exec_x87 (X86_CPU_CTX *ctx, uint8 op, uint8 rex,
                               t_uint64 (*read_ea)(X86_CPU_CTX *, uint8, uint8));
extern t_bool x86_sse_exec_0f (X86_CPU_CTX *ctx, uint8 pfx, uint8 op, uint8 rex,
                               t_bool is_64, t_uint64 (*read_ea_addr)(X86_CPU_CTX *ctx, uint8 modrm, uint8 rex));
extern void   x86_sse_fxsave (X86_CPU_CTX *ctx, t_uint64 va);
extern void   x86_sse_fxrstor (X86_CPU_CTX *ctx, t_uint64 va);
extern t_bool x86_phys_is_direct_ram (uint32 paddr, uint32 size);

/* Chipset / memory / I/O functions (x86_chipset.c) */
extern t_stat x86_chipset_init (void);
extern t_stat x86_chipset_set_mem_size (uint32 new_size);
extern void   x86_chipset_reset (void);
extern t_stat x86_chipset_tick (uint32 steps);

extern uint8  x86_phys_rd8  (uint32 paddr);
extern uint16 x86_phys_rd16 (uint32 paddr);
extern uint32 x86_phys_rd32 (uint32 paddr);
extern void   x86_phys_wr8  (uint32 paddr, uint8 val);
extern void   x86_phys_wr16 (uint32 paddr, uint16 val);
extern void   x86_phys_wr32 (uint32 paddr, uint32 val);

extern uint8  x86_cpu_phys_rd8  (X86_CPU_CTX *ctx, uint32 paddr);
extern uint16 x86_cpu_phys_rd16 (X86_CPU_CTX *ctx, uint32 paddr);
extern uint32 x86_cpu_phys_rd32 (X86_CPU_CTX *ctx, uint32 paddr);
extern void   x86_cpu_phys_wr8  (X86_CPU_CTX *ctx, uint32 paddr, uint8 val);
extern void   x86_cpu_phys_wr16 (X86_CPU_CTX *ctx, uint32 paddr, uint16 val);
extern void   x86_cpu_phys_wr32 (X86_CPU_CTX *ctx, uint32 paddr, uint32 val);

extern uint8  x86_io_rd8  (uint16 port);
extern uint16 x86_io_rd16 (uint16 port);
extern uint32 x86_io_rd32 (uint16 port);
extern void   x86_io_wr8  (uint16 port, uint8 val);
extern void   x86_io_wr16 (uint16 port, uint16 val);
extern void   x86_io_wr32 (uint16 port, uint32 val);
extern void   x86_io_lock_acquire (void);
extern void   x86_io_lock_release (void);

extern void   x86_pic_set_irq (uint32 irq, t_bool level);
extern t_bool x86_ide_flush_irq (void);
extern uint32 x86_ide_pio_rd_batch (int ch, uint8 *dst, uint32 max_bytes, uint32 align);
extern uint32 x86_ide_pio_wr_batch (int ch, const uint8 *src, uint32 max_bytes, uint32 align);   /* deliver deferred IDE INTRQ now (HLT path) */
extern t_bool x86_pic_has_irq (X86_CPU_CTX *ctx);
extern uint8  x86_pic_ack_irq (X86_CPU_CTX *ctx);
extern void   x86_pic_get_debug (uint8 *imr0, uint8 *irr0, uint8 *isr0,
                                 uint8 *imr1, uint8 *irr1, uint8 *isr1);
extern t_bool x86_irq_is_unmasked (uint32 irq);

extern t_stat x86_load_bios_file (const char *path);
extern void   x86_mp_build_tables (void);
extern void   x86_lapic_send_ipi (X86_CPU_CTX *ctx, uint32 icr_lo, uint32 icr_hi);
extern void   x86_lapic_raise_vec (uint32 cpu, uint8 vec);
extern t_bool x86_lapic_match_dest (uint32 cpu, uint32 dst_mask, t_bool logical);
extern void   x86_cpu_wake (uint32 cpu_id);
extern t_stat x86_io_start (void);
extern void   x86_io_stop_and_join (void);
extern t_stat x86_io_poll_stop_reason (void);
extern void   x86_ap_startup (uint32 apic_id, uint8 sipi_vec);
extern void   x86_ap_init (uint32 apic_id);
extern void   x86_request_reset (void);
extern void   x86_tlb_flush_all (X86_CPU_CTX *ctx);
extern void   x86_tlb_flush_all_cpus (void);
extern void   x86_tlb_flush_nonglobal (X86_CPU_CTX *ctx);
extern void   x86_tlb_flush_wr (X86_CPU_CTX *ctx);
extern void   x86_tlb_request_wr_flush_all (void);
extern t_bool x86_jit_translate_code (X86_CPU_CTX *ctx, uint32 lin, uint32 *out_pa);
extern t_bool x86_lin_translate_nofault (const X86_CPU_CTX *ctx, uint32 lin, uint32 *out_pa);
extern t_bool x86_lin_rd_buf (X86_CPU_CTX *ctx, uint32 lin, uint8 *dst, uint32 len);
extern t_bool x86_lin_wr_buf (X86_CPU_CTX *ctx, uint32 lin, const uint8 *src, uint32 len);
extern uint8  x86_jit_mem_rd8  (X86_CPU_CTX *ctx, uint32 lin);
extern uint16 x86_jit_mem_rd16 (X86_CPU_CTX *ctx, uint32 lin);
extern uint32 x86_jit_mem_rd32 (X86_CPU_CTX *ctx, uint32 lin);
extern void   x86_jit_mem_wr8  (X86_CPU_CTX *ctx, uint32 lin, uint8 val);
extern void   x86_jit_mem_wr16 (X86_CPU_CTX *ctx, uint32 lin, uint16 val);
extern void   x86_jit_mem_wr32 (X86_CPU_CTX *ctx, uint32 lin, uint32 val);
/* Atomic LOCK RMW operation codes shared between C interpreter and ARM64 JIT */
enum {
    X86_LOCK_ADD = 0u,
    X86_LOCK_OR  = 1u,
    X86_LOCK_ADC = 2u,
    X86_LOCK_SBB = 3u,
    X86_LOCK_AND = 4u,
    X86_LOCK_SUB = 5u,
    X86_LOCK_XOR = 6u,
    X86_LOCK_XCHG = 7u,
    X86_LOCK_XADD = 8u,
    X86_LOCK_CMPXCHG = 9u,
    X86_LOCK_BTS = 10u,
    X86_LOCK_BTR = 11u,
    X86_LOCK_BTC = 12u,
    X86_LOCK_INC = 13u,
    X86_LOCK_DEC = 14u,
    X86_LOCK_NEG = 15u,
    X86_LOCK_NOT = 16u
};

extern t_bool x86_smp_is_active (void);
extern uint32 x86_jit_lock_rmw32 (X86_CPU_CTX *ctx, uint32 lin, uint32 lock_op, uint32 src_val);

extern void   x86_ne2000_register (void);
extern void   x86_ne2000_poll (void);
extern void   x86_rtl8139_register (void);
extern void   x86_rtl8139_poll (void);
extern t_bool x86_rtl8139_is_attached (void);
extern uint32 x86_rtl8139_pci_rd (uint32 reg);
extern void   x86_rtl8139_pci_wr (uint32 reg, uint32 val);
extern void   x86_mser_register (void);
extern void   x86_mser_poll (void);
extern t_bool x86_mser_is_enabled (void);
extern uint32 x86_mser_get_slot (void);
extern uint32 x86_mser_pci_rd (uint32 reg);
extern void   x86_mser_pci_wr (uint32 reg, uint32 val);
extern void   x86_sym_register (void);
extern t_bool x86_sym_is_enabled (void);
extern uint32 x86_sym_get_slot (void);
extern uint32 x86_sym_pci_rd (uint32 reg);
extern void   x86_sym_pci_wr (uint32 reg, uint32 val);
extern void   x86_sym_run_scripts (uint32 max_steps);
extern uint32 x86_pci_route_irq (uint32 dev, uint32 pin);
extern t_bool x86_pci_slot_in_use (uint32 dev, const char *self_name);
extern void   x86_mp_rebuild (void);
extern void   x86_io_port_tabs_clear (void);
extern void   x86_sb16_register (void);
extern void   x86_sb16_poll (void);
extern t_bool x86_sb16_audio_is_active (void);
extern void   x86_hostfs_register (void);
extern t_uint64 x86_monotonic_ns (void);
extern t_bool x86_dma_ch_enabled (int ch);
extern uint32 x86_dma_read_ch (int ch, uint8 *buf, uint32 max_bytes, t_bool *hit_tc);
extern uint32 x86_dma_write_ch (int ch, const uint8 *buf, uint32 len);
#include "x86_jit.h"
extern void   x86_vga_kbd_register (void);
extern void   x86_kbd_enqueue (uint8 scancode, t_bool aux);
extern void   x86_kbd_inject_ascii (uint8 ch);
extern t_stat x86_vga_poll (void);
extern void   x86_vga_refresh (void);
extern void   x86_vga_check_close (void);
extern t_stat x86_vga_show_text (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
extern t_stat x86_vga_show_mode (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
extern t_stat x86_vga_set_type (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat x86_vga_set_paste (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat x86_vga_set_mouse (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat x86_vga_set_window (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat x86_vga_set_fullscreen (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat x86_vga_show_fullscreen (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
extern int    x86_vga_get_stretch (void);
extern t_stat x86_vga_set_stretch (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat x86_vga_show_stretch (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
extern t_stat x86_vga_set_screenshot (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern uint32 x86_vga_get_lfb_base (void);
extern void   x86_vga_set_lfb_base (uint32 base);
extern uint8 *x86_vga_lfb_direct (uint32 paddr, uint32 size, t_bool is_write);

/* SIMH devices */
extern DEVICE cpu_dev;
extern DEVICE rom_dev;
extern DEVICE ide_dev;
extern DEVICE fd_dev;
extern DEVICE ne_dev;
extern DEVICE rl_dev;
extern DEVICE mser_dev;
extern DEVICE sym_dev;
extern DEVICE symt_dev;
extern DEVICE tti_dev;
extern DEVICE vga_dev;
extern DEVICE sb16_dev;
extern DEVICE hostfs_dev;

#endif /* X86_DEFS_H_ */
