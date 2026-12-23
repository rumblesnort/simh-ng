/*
 * Copyright (c) 2026 Richard Fogle
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_cpu.c: Clean-room Dual Intel Pentium Pro 200 (P6 06/01/09) CPU core
 * for SIMH.
 *
 * Phase 1 scope:
 *   - 2 CPU contexts (BSP APIC ID 0 active, AP APIC ID 1 awaiting INIT/SIPI)
 *   - 32-bit registers (EAX-EDI, EIP, EFLAGS, CR0/CR2/CR3/CR4, GDTR/IDTR/LDTR/TR)
 *   - 0x66/0x67 operand/address-size overrides, FS:/GS: segment overrides
 *   - Full real-mode 8086/186 core (keeps rumblesnort/BIOS POST working)
 *   - P6 0x0F opcodes: CPUID (06/01/09 "GenuineIntel", 1 MB L2 leaf 2), RDTSC,
 *     RDMSR/WRMSR, MOV CRn, CMOVcc, SETcc, Jcc near, MOVZX/MOVSX, BSWAP,
 *     LGDT/LIDT/SGDT/SIDT/SMSW/LMSW, UD2.
 *
 * Implemented strictly from the Intel 64 and IA-32 Architectures Software
 * Developer's Manual (Vol. 1, 2 & 3) and Pentium Pro Family Developer's Manual.
 * Portable C targeting macOS ARM64, Linux ARM64, and Linux x86_64.
 */

#include "x86_defs.h"
#include <setjmp.h>
#include <string.h>

X86_SYS x86_sys;
X86_CPU_CTX x86_cpus[X86_MAX_CPUS];
uint32 x86_cur_cpu = 0;

static int32  x86_seg_ovr = -1;
static int32  x86_rep = 0;          /* 0 = none, 1 = REP/REPE, 2 = REPNE */
static t_bool x86_op32 = FALSE;     /* 0x66 operand-size override */
static t_bool x86_addr32 = FALSE;   /* 0x67 address-size override */
#define x86_step_eip (x86_cur.step_eip)
#define x86_step_esp (x86_cur.step_esp)
static jmp_buf x86_fault_jb;        /* Unwind target when an exception aborts x86_step() */
static t_bool  x86_in_step = FALSE;
static t_bool  x86_reset_pending = FALSE; /* i8042 0xFE / port 0x92 bit 0 warm CPU reset */

/* Per-CPU 4096-entry direct-mapped Software TLB (read + write tables) */
static struct {
    X86_TLB_ENTRY rd[X86_TLB_ENTRIES];
    X86_TLB_ENTRY wr[X86_TLB_ENTRIES];
    t_uint64      nonglob_rd[X86_TLB_ENTRIES / 64u]; /* 512 B dirty bitmap for CR4.PGE */
    t_uint64      nonglob_wr[X86_TLB_ENTRIES / 64u];
} x86_tlbs[X86_MAX_CPUS];

void x86_tlb_flush_all (void)
{
    memset (x86_tlbs, 0, sizeof (x86_tlbs));
}

/* [INTEL-SDM] Vol. 3 §4.10.2.4: MOV CR3 preserves PTE.G=1 entries when CR4.PGE=1 */
void x86_tlb_flush_nonglobal (void)
{
    for (uint32 c = 0; c < X86_MAX_CPUS; c++) {
        for (uint32 w = 0; w < (X86_TLB_ENTRIES / 64u); w++) {
            t_uint64 mr = x86_tlbs[c].nonglob_rd[w];
            if (mr) {
                uint32 base = w << 6;
                while (mr) {
                    uint32 b = (uint32)__builtin_ctzll (mr);
                    x86_tlbs[c].rd[base + b].tag = 0u;
                    mr &= mr - 1ull;
                }
                x86_tlbs[c].nonglob_rd[w] = 0ull;
            }
            t_uint64 mw = x86_tlbs[c].nonglob_wr[w];
            if (mw) {
                uint32 base = w << 6;
                while (mw) {
                    uint32 b = (uint32)__builtin_ctzll (mw);
                    x86_tlbs[c].wr[base + b].tag = 0u;
                    mw &= mw - 1ull;
                }
                x86_tlbs[c].nonglob_wr[w] = 0ull;
            }
        }
    }
}

void x86_tlb_flush_wr (void)
{
    for (uint32 i = 0; i < X86_MAX_CPUS; i++) {
        memset (x86_tlbs[i].wr, 0, sizeof (x86_tlbs[i].wr));
        memset (x86_tlbs[i].nonglob_wr, 0, sizeof (x86_tlbs[i].nonglob_wr));
    }
}

static inline void x86_tlb_invlpg (uint32 lin)
{
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    x86_tlbs[x86_cur_cpu].rd[idx].tag = 0u;
    x86_tlbs[x86_cur_cpu].wr[idx].tag = 0u;
}

void x86_request_reset (void)
{
    x86_reset_pending = TRUE;
}

static inline t_bool is_v86 (void)
{
    return ((x86_cur.cr0 & CR0_PE) != 0) && ((x86_cur.eflags & FL_VM) != 0);
}

static inline uint8 x86_cpl (void)
{
    if (!(x86_cur.cr0 & CR0_PE))
        return 0u;
    if (x86_cur.eflags & FL_VM)
        return 3u;
    /* Immediately after MOV CR0, EAX sets PE=1 from Real Mode, CS still holds
     * its real-mode cache (access=0x93, bit 3=0) and CPL remains 0 until the
     * far jump loads a protected-mode code descriptor (bit 3=1). */
    if (!(x86_cur.segc[SEG_CS].access & 0x08u))
        return 0u;
    return (uint8)(x86_cur.seg[SEG_CS] & 3u);
}

/* 8/16/32-bit register helpers */
static inline uint8 get_r8 (int idx)
{
    if (idx < 4)
        return (uint8)(x86_cur.er[idx] & 0xFFu);
    return (uint8)((x86_cur.er[idx - 4] >> 8) & 0xFFu);
}

static inline void set_r8 (int idx, uint8 val)
{
    if (idx < 4)
        x86_cur.er[idx] = (x86_cur.er[idx] & 0xFFFFFF00u) | val;
    else
        x86_cur.er[idx - 4] = (x86_cur.er[idx - 4] & 0xFFFF00FFu) | ((uint32)val << 8);
}

static inline uint16 get_r16 (int idx)
{
    return (uint16)(x86_cur.er[idx] & 0xFFFFu);
}

static inline void set_r16 (int idx, uint16 val)
{
    x86_cur.er[idx] = (x86_cur.er[idx] & 0xFFFF0000u) | val;
}

/* Forward declarations for protected-mode helpers */
static t_bool x86_irq_shadow = FALSE; /* Intel SDM Vol. 3 §6.8.3: MOV SS / POP SS / STI shadow */
static t_bool x86_sup_access = FALSE; /* Implicit supervisor access (IDT/GDT/LDT/TSS/Ring-0 stack) */
static t_bool seg_load (int idx, uint16 sel);
static void   seg_load_raw (int idx, uint16 sel);
static void   x86_intr_ex (uint8 vec, uint32 err_code, t_bool has_err, t_bool is_sw);
static void   x86_exception (uint8 vec, uint32 err_code, t_bool has_err);
static t_bool lin_to_phys (uint32 lin, t_bool is_write, uint32 *out_pa);
static uint32 parity8 (uint8 v);
static uint32 ea_calc (uint8 modrm, uint16 *out_seg, uint32 *out_off);

static inline uint32 seg_addr (int seg_idx, uint32 off)
{
    /* Intel SDM Vol. 3 §3.4.3 / §9.9: address calculation always uses the
     * hidden descriptor cache base in both Real Mode and Protected Mode.
     * Setting or clearing CR0.PE does not change segc[].base until the next
     * segment load (e.g. JMP FAR flushing CS after MOV CR0, EAX), and 0x67
     * (addr32) in Unreal Mode uses full 32-bit offsets without 16-bit masking. */
    return x86_cur.segc[seg_idx].base + off;
}

/*
 * Protected-mode segment null-selector and limit check (Intel SDM Vol. 3 §3.4.5).
 * Enforces both expand-up (0 <= off <= limit) and expand-down data segments
 * (limit < off <= max_off). Required by Windows 95 KRNL386.EXE, which uses an
 * expand-down 4 GB flat FS selector (013F, access=0xF6, limit=0xFFFF) so that
 * offsets 0x00000000..0x0000FFFF raise #GP(0) instead of reading low DOS RAM.
 */
static inline uint32 seg_addr_chk (int seg_idx, uint32 off, uint32 size)
{
    if ((x86_cur.cr0 & CR0_PE) && !is_v86 () && x86_in_step && !x86_sup_access &&
        (x86_cur.segc[SEG_CS].access & 0x08u)) {
        if (seg_idx != SEG_CS && seg_idx != SEG_SS &&
            (x86_cur.seg[seg_idx] & 0xFFFCu) == 0) {
            x86_exception (13, 0u, TRUE);
            return 0u;
        }
        uint8 acc = x86_cur.segc[seg_idx].access;
        uint32 lim = x86_cur.segc[seg_idx].limit;
        t_bool expand_down = ((acc & 0x1Cu) == 0x14u);
        if (expand_down) {
            uint32 max_off = x86_cur.segc[seg_idx].db32 ? 0xFFFFFFFFu : 0xFFFFu;
            if (off <= lim || (t_uint64)off + (size - 1u) > (t_uint64)max_off) {
                x86_exception ((seg_idx == SEG_SS) ? 12u : 13u, 0u, TRUE);
                return 0u;
            }
        }
        /*
         * Workaround (Windows 95 OSR 2.5 VGA.DRV / FRAMEBUF.DRV SaveBits):
         * Compiled 16-bit BitBlt loops in Win95's display drivers occasionally
         * read/write slightly past the byte-granular limit of huge (>64 KB)
         * SaveBits tile selectors (e.g. ES=0C77 limit=0x595F at off=0x596E).
         * Enforcing expand-up upper limits here triggers fatal RUNDLL32 /
         * KERNEL32!RaiseException (0137:BFF9A3C0) crashes in NETCPL.CPL, so
         * only null-selector and expand-down checks are enforced for now.
         */
    }
    return x86_cur.segc[seg_idx].base + off;
}

static inline uint32 tlb_make_tag (uint32 lin)
{
    uint32 uflag = (!x86_sup_access && x86_cpl () == 3u) ? 2u : 0u;
    return (lin & 0xFFFFF000u) | uflag | 1u;
}

static inline t_bool tlb_is_direct_ram_page (uint32 pa_base)
{
    return (pa_base < 0x000A0000u) ||
           (pa_base >= 0x00100000u && (pa_base + 0x1000u) <= x86_sys.mem_size);
}

static t_bool x86_tlb_last_global = FALSE;

static uint8 *x86_tlb_lookup_slow (uint32 lin, t_bool is_write, uint32 *out_pa)
{
    uint32 pa = lin;
    x86_tlb_last_global = FALSE;
    if (!lin_to_phys (lin, is_write, &pa))
        return NULL;
    pa &= x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    *out_pa = pa;
    uint32 pa_base = pa & 0xFFFFF000u;
    if (!tlb_is_direct_ram_page (pa_base))
        return NULL;
    if (is_write && x86_jit_page_is_code (pa_base))
        return NULL;
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    uint32 w = idx >> 6;
    t_uint64 bit = 1ull << (idx & 63u);
    t_bool is_global = x86_tlb_last_global;
    X86_TLB_ENTRY *e = is_write ? &x86_cur.tlb_wr[idx] : &x86_cur.tlb_rd[idx];
    e->paddr_base = pa_base | (is_global ? 1u : 0u);
    e->host_base  = x86_sys.mem + pa_base;
    e->tag        = tlb_make_tag (lin);
    if (is_write) {
        if (is_global) x86_tlbs[x86_cur_cpu].nonglob_wr[w] &= ~bit;
        else           x86_tlbs[x86_cur_cpu].nonglob_wr[w] |= bit;
    } else {
        if (is_global) x86_tlbs[x86_cur_cpu].nonglob_rd[w] &= ~bit;
        else           x86_tlbs[x86_cur_cpu].nonglob_rd[w] |= bit;
    }
    return e->host_base;
}

static inline uint8 x86_lin_rd8 (uint32 lin)
{
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    X86_TLB_ENTRY *e = &x86_cur.tlb_rd[idx];
    if (e->tag == tlb_make_tag (lin))
        return e->host_base[lin & 0xFFFu];
    uint32 pa = 0;
    uint8 *hp = x86_tlb_lookup_slow (lin, FALSE, &pa);
    if (hp)
        return hp[lin & 0xFFFu];
    return x86_phys_rd8 (pa);
}

static inline uint16 x86_lin_rd16 (uint32 lin)
{
    if ((lin & 0xFFFu) <= 0xFFEu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &x86_cur.tlb_rd[idx];
        uint8 *hp = (e->tag == tlb_make_tag (lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp)
            hp = x86_tlb_lookup_slow (lin, FALSE, &pa);
        if (hp) {
#if X86_HOST_LITTLE_ENDIAN
            uint16 v;
            memcpy (&v, hp + (lin & 0xFFFu), 2u);
            return v;
#else
            uint32 o = lin & 0xFFFu;
            return (uint16)hp[o] | ((uint16)hp[o + 1u] << 8);
#endif
        }
        return x86_phys_rd16 (pa);
    }
    uint8 lo = x86_lin_rd8 (lin);
    uint8 hi = x86_lin_rd8 (lin + 1u);
    return (uint16)lo | ((uint16)hi << 8);
}

static t_bool v86_check_io (uint16 port, uint32 size)
{
    if (!(x86_cur.cr0 & CR0_PE))
        return TRUE;
    uint8 iopl = (uint8)((x86_cur.eflags >> 12) & 3u);
    if (!is_v86 () && x86_cpl () <= iopl)
        return TRUE;
    /* Check 32-bit TSS I/O Permission Bitmap (Intel SDM Vol. 1 §19.5.2).
     * TSS accesses are implicit supervisor reads (Intel SDM Vol. 3 §4.6). */
    if (x86_cur.tr_c.limit >= 103u && ((x86_cur.tr_c.access & 0x0Fu) >= 9u)) {
        t_bool prev_sup = x86_sup_access;
        x86_sup_access = TRUE;
        uint16 iopb = x86_lin_rd16 (x86_cur.tr_c.base + 102u);
        for (uint32 k = 0; k < size; k++) {
            uint32 p = (uint32)port + k;
            uint32 boff = (uint32)iopb + (p >> 3);
            if (boff > x86_cur.tr_c.limit) {
                x86_sup_access = prev_sup;
                x86_exception (13, 0u, TRUE);
                return FALSE;
            }
            if (x86_lin_rd8 (x86_cur.tr_c.base + boff) & (1u << (p & 7u))) {
                x86_sup_access = prev_sup;
                x86_exception (13, 0u, TRUE);
                return FALSE;
            }
        }
        x86_sup_access = prev_sup;
        return TRUE;
    }
    x86_exception (13, 0u, TRUE);
    return FALSE;
}

static inline uint32 x86_lin_rd32 (uint32 lin)
{
    if ((lin & 0xFFFu) <= 0xFFCu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &x86_cur.tlb_rd[idx];
        uint8 *hp = (e->tag == tlb_make_tag (lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp)
            hp = x86_tlb_lookup_slow (lin, FALSE, &pa);
        if (hp) {
#if X86_HOST_LITTLE_ENDIAN
            uint32 v;
            memcpy (&v, hp + (lin & 0xFFFu), 4u);
            return v;
#else
            uint32 o = lin & 0xFFFu;
            return (uint32)hp[o] | ((uint32)hp[o + 1u] << 8) |
                   ((uint32)hp[o + 2u] << 16) | ((uint32)hp[o + 3u] << 24);
#endif
        }
        return x86_phys_rd32 (pa);
    }
    uint16 lo = x86_lin_rd16 (lin);
    uint16 hi = x86_lin_rd16 (lin + 2u);
    return (uint32)lo | ((uint32)hi << 16);
}

static inline void x86_lin_wr8 (uint32 lin, uint8 val)
{
    uint32 idx = (lin >> 12) & X86_TLB_MASK;
    X86_TLB_ENTRY *e = &x86_cur.tlb_wr[idx];
    if (e->tag == tlb_make_tag (lin)) {
        e->host_base[lin & 0xFFFu] = val;
        return;
    }
    uint32 pa = 0;
    uint8 *hp = x86_tlb_lookup_slow (lin, TRUE, &pa);
    if (hp) {
        hp[lin & 0xFFFu] = val;
        return;
    }
    x86_phys_wr8 (pa, val);
}

static inline void x86_lin_wr16 (uint32 lin, uint16 val)
{
    if ((lin & 0xFFFu) <= 0xFFEu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &x86_cur.tlb_wr[idx];
        uint8 *hp = (e->tag == tlb_make_tag (lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp)
            hp = x86_tlb_lookup_slow (lin, TRUE, &pa);
        if (hp) {
#if X86_HOST_LITTLE_ENDIAN
            memcpy (hp + (lin & 0xFFFu), &val, 2u);
#else
            uint32 o = lin & 0xFFFu;
            hp[o]      = (uint8)(val & 0xFFu);
            hp[o + 1u] = (uint8)(val >> 8);
#endif
            return;
        }
        x86_phys_wr16 (pa, val);
        return;
    }
    x86_lin_wr8 (lin, (uint8)(val & 0xFFu));
    x86_lin_wr8 (lin + 1u, (uint8)(val >> 8));
}

static inline void x86_lin_wr32 (uint32 lin, uint32 val)
{
    if ((lin & 0xFFFu) <= 0xFFCu) {
        uint32 idx = (lin >> 12) & X86_TLB_MASK;
        X86_TLB_ENTRY *e = &x86_cur.tlb_wr[idx];
        uint8 *hp = (e->tag == tlb_make_tag (lin)) ? e->host_base : NULL;
        uint32 pa = 0;
        if (!hp)
            hp = x86_tlb_lookup_slow (lin, TRUE, &pa);
        if (hp) {
#if X86_HOST_LITTLE_ENDIAN
            memcpy (hp + (lin & 0xFFFu), &val, 4u);
#else
            uint32 o = lin & 0xFFFu;
            hp[o]      = (uint8)(val & 0xFFu);
            hp[o + 1u] = (uint8)((val >> 8) & 0xFFu);
            hp[o + 2u] = (uint8)((val >> 16) & 0xFFu);
            hp[o + 3u] = (uint8)(val >> 24);
#endif
            return;
        }
        x86_phys_wr32 (pa, val);
        return;
    }
    x86_lin_wr16 (lin, (uint16)(val & 0xFFFFu));
    x86_lin_wr16 (lin + 2u, (uint16)(val >> 16));
}

/* Slow-path linear memory helpers callable from ARM64 JIT blocks on TLB miss */
uint8  x86_jit_mem_rd8  (uint32 lin) { return x86_lin_rd8  (lin); }
uint16 x86_jit_mem_rd16 (uint32 lin) { return x86_lin_rd16 (lin); }
uint32 x86_jit_mem_rd32 (uint32 lin) { return x86_lin_rd32 (lin); }
void   x86_jit_mem_wr8  (uint32 lin, uint8  val) { x86_lin_wr8  (lin, val); }
void   x86_jit_mem_wr16 (uint32 lin, uint16 val) { x86_lin_wr16 (lin, val); }
void   x86_jit_mem_wr32 (uint32 lin, uint32 val) { x86_lin_wr32 (lin, val); }

/* Non-faulting linear->physical translation probe for JIT code fetch */
t_bool x86_jit_translate_code (X86_CPU_CTX *ctx, uint32 lin, uint32 *out_pa)
{
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if (!(ctx->cr0 & CR0_PG)) {
        *out_pa = lin & a20;
        return TRUE;
    }
    uint8 cpl = ((ctx->cr0 & CR0_PE) && !(ctx->eflags & FL_VM) &&
                 (ctx->segc[SEG_CS].access & 0x08u)) ? (uint8)(ctx->seg[SEG_CS] & 3u) : 0u;
    uint32 pd_base = ctx->cr3 & 0xFFFFF000u;
    uint32 pdi = (lin >> 22) & 0x3FFu;
    uint32 pde = x86_phys_rd32 (pd_base + pdi * 4u);
    if (!(pde & 1u))
        return FALSE;
    if ((ctx->cr4 & CR4_PSE) && (pde & (1u << 7))) {
        if (cpl == 3u && !(pde & 4u))
            return FALSE;
        *out_pa = ((pde & 0xFFC00000u) | (lin & 0x003FFFFFu)) & a20;
        return TRUE;
    }
    uint32 pt_base = pde & 0xFFFFF000u;
    uint32 pti = (lin >> 12) & 0x3FFu;
    uint32 pte = x86_phys_rd32 (pt_base + pti * 4u);
    if (!(pte & 1u))
        return FALSE;
    if (cpl == 3u && (!(pde & 4u) || !(pte & 4u)))
        return FALSE;
    *out_pa = ((pte & 0xFFFFF000u) | (lin & 0x00000FFFu)) & a20;
    return TRUE;
}

/*
 * Non-faulting linear-address page walk & bulk RAM copy for paravirtual
 * devices (e.g., HostFS). Works identically in Real Mode (CR0.PG=0),
 * Windows 95 V86 VMs (CR0.PG=1), and flat 32-bit Protected Mode, while
 * invalidating ARM64 JIT SMC tracking on every written physical RAM page.
 */
t_bool x86_lin_translate_nofault (const X86_CPU_CTX *ctx, uint32 lin, uint32 *out_pa)
{
    uint32 a20 = x86_sys.a20_enabled ? X86_A20_MASK_ON : X86_A20_MASK_OFF;
    if (!(ctx->cr0 & CR0_PG)) {
        *out_pa = lin & a20;
        return TRUE;
    }
    uint32 pd_base = ctx->cr3 & 0xFFFFF000u;
    uint32 pdi = (lin >> 22) & 0x3FFu;
    uint32 pde = x86_phys_rd32 (pd_base + pdi * 4u);
    if (!(pde & 1u))
        return FALSE;
    if ((ctx->cr4 & CR4_PSE) && (pde & (1u << 7))) {
        *out_pa = ((pde & 0xFFC00000u) | (lin & 0x003FFFFFu)) & a20;
        return TRUE;
    }
    uint32 pt_base = pde & 0xFFFFF000u;
    uint32 pti = (lin >> 12) & 0x3FFu;
    uint32 pte = x86_phys_rd32 (pt_base + pti * 4u);
    if (!(pte & 1u))
        return FALSE;
    *out_pa = ((pte & 0xFFFFF000u) | (lin & 0x00000FFFu)) & a20;
    return TRUE;
}

t_bool x86_lin_rd_buf (uint32 lin, uint8 *dst, uint32 len)
{
    while (len > 0u) {
        uint32 pa = 0;
        if (!x86_lin_translate_nofault (&x86_cur, lin, &pa))
            return FALSE;
        uint32 page_rem = 0x1000u - (lin & 0xFFFu);
        uint32 chunk = (len < page_rem) ? len : page_rem;
        if (x86_sys.mem && pa < x86_sys.mem_size && chunk <= x86_sys.mem_size - pa &&
            (pa + chunk <= 0xA0000u || pa >= 0x100000u)) {
            memcpy (dst, x86_sys.mem + pa, chunk);
        } else {
            for (uint32 i = 0; i < chunk; i++)
                dst[i] = x86_phys_rd8 (pa + i);
        }
        lin += chunk;
        dst += chunk;
        len -= chunk;
    }
    return TRUE;
}

t_bool x86_lin_wr_buf (uint32 lin, const uint8 *src, uint32 len)
{
    while (len > 0u) {
        uint32 pa = 0;
        if (!x86_lin_translate_nofault (&x86_cur, lin, &pa))
            return FALSE;
        uint32 page_rem = 0x1000u - (lin & 0xFFFu);
        uint32 chunk = (len < page_rem) ? len : page_rem;
        if (x86_sys.mem && pa < x86_sys.mem_size && chunk <= x86_sys.mem_size - pa &&
            (pa + chunk <= 0xA0000u || pa >= 0x100000u)) {
            memcpy (x86_sys.mem + pa, src, chunk);
            x86_jit_invalidate_phys_range (pa, chunk);
        } else {
            for (uint32 i = 0; i < chunk; i++)
                x86_phys_wr8 (pa + i, src[i]);
        }
        lin += chunk;
        src += chunk;
        len -= chunk;
    }
    return TRUE;
}

static inline uint8 fetch_u8 (void)
{
    uint8 v = x86_lin_rd8 (seg_addr (SEG_CS, x86_cur.eip));
    if (x86_cur.segc[SEG_CS].db32)
        x86_cur.eip += 1u;
    else
        x86_cur.eip = (x86_cur.eip + 1u) & 0xFFFFu;
    return v;
}

static inline uint16 fetch_u16 (void)
{
    uint16 lo = fetch_u8 ();
    uint16 hi = fetch_u8 ();
    return (uint16)(lo | (hi << 8));
}

static inline uint32 fetch_u32 (void)
{
    uint32 lo = fetch_u16 ();
    uint32 hi = fetch_u16 ();
    return lo | (hi << 16);
}

static inline int8 fetch_s8 (void)   { return (int8)fetch_u8 (); }
static inline int16 fetch_s16 (void) { return (int16)fetch_u16 (); }
static inline int32 fetch_s32 (void) { return (int32)fetch_u32 (); }

static inline void push16 (uint16 val)
{
    if (x86_cur.segc[SEG_SS].db32)
        x86_cur.er[REG_SP] -= 2u;
    else
        set_r16 (REG_SP, (uint16)(get_r16 (REG_SP) - 2u));
    uint32 sp = x86_cur.segc[SEG_SS].db32 ? x86_cur.er[REG_SP] : get_r16 (REG_SP);
    x86_lin_wr16 (seg_addr (SEG_SS, sp), val);
}

static inline uint16 pop16 (void)
{
    uint32 sp = x86_cur.segc[SEG_SS].db32 ? x86_cur.er[REG_SP] : get_r16 (REG_SP);
    uint16 v = x86_lin_rd16 (seg_addr (SEG_SS, sp));
    if (x86_cur.segc[SEG_SS].db32)
        x86_cur.er[REG_SP] += 2u;
    else
        set_r16 (REG_SP, (uint16)(get_r16 (REG_SP) + 2u));
    return v;
}

static inline void push32 (uint32 val)
{
    if (x86_cur.segc[SEG_SS].db32)
        x86_cur.er[REG_SP] -= 4u;
    else
        set_r16 (REG_SP, (uint16)(get_r16 (REG_SP) - 4u));
    uint32 sp = x86_cur.segc[SEG_SS].db32 ? x86_cur.er[REG_SP] : get_r16 (REG_SP);
    x86_lin_wr32 (seg_addr (SEG_SS, sp), val);
}

static inline uint32 pop32 (void)
{
    uint32 sp = x86_cur.segc[SEG_SS].db32 ? x86_cur.er[REG_SP] : get_r16 (REG_SP);
    uint32 v = x86_lin_rd32 (seg_addr (SEG_SS, sp));
    if (x86_cur.segc[SEG_SS].db32)
        x86_cur.er[REG_SP] += 4u;
    else
        set_r16 (REG_SP, (uint16)(get_r16 (REG_SP) + 4u));
    return v;
}

/* =========================================================================
 * Protected-mode segmentation & 32-bit paging (with 4 MB PSE support)
 * ========================================================================= */
static t_bool desc_read (uint16 sel, uint32 *out_lo, uint32 *out_hi)
{
    uint16 ti  = (sel >> 2) & 1u;
    uint32 off = (uint32)(sel & 0xFFF8u);
    uint32 base  = ti ? x86_cur.ldtr_c.base  : x86_cur.gdtr.base;
    uint32 limit = ti ? x86_cur.ldtr_c.limit : (uint32)x86_cur.gdtr.limit;
    if (off == 0 && ti == 0)
        return FALSE;
    if (off + 7u > limit)
        return FALSE;
    uint32 daddr = base + off;
    /* Intel SDM Vol. 3 §4.6: GDT/LDT reads are implicit supervisor accesses */
    t_bool prev_sup = x86_sup_access;
    x86_sup_access = TRUE;
    *out_lo = x86_lin_rd32 (daddr);
    *out_hi = x86_lin_rd32 (daddr + 4u);
    x86_sup_access = prev_sup;
    return TRUE;
}

static void desc_parse (uint32 lo, uint32 hi, X86_SEG_CACHE *c)
{
    uint32 limit = (lo & 0xFFFFu) | (hi & 0x000F0000u);
    uint32 base  = ((lo >> 16) & 0xFFFFu) | ((hi & 0xFFu) << 16) | (hi & 0xFF000000u);
    t_bool gran  = (hi & (1u << 23)) != 0;
    if (gran)
        limit = (limit << 12) | 0xFFFu;
    c->base   = base;
    c->limit  = limit;
    c->access = (uint8)((hi >> 8) & 0xFFu);
    c->db32   = (hi & (1u << 22)) != 0;
    c->gran   = gran;
}

static void seg_load_raw (int idx, uint16 sel)
{
    if (idx < 0 || idx >= 6)
        return;
    x86_cur.seg[idx] = sel;
    if (!(x86_cur.cr0 & CR0_PE) || is_v86 ()) {
        x86_cur.segc[idx].base   = (uint32)sel << 4;
        x86_cur.segc[idx].limit  = 0xFFFFu;
        x86_cur.segc[idx].access = 0x93u;
        x86_cur.segc[idx].db32   = FALSE;
        x86_cur.segc[idx].gran   = FALSE;
        return;
    }
    uint16 ti  = (sel >> 2) & 1u;
    uint16 off = sel & 0xFFF8u;
    if (off == 0 && ti == 0) {
        memset (&x86_cur.segc[idx], 0, sizeof (X86_SEG_CACHE));
        return;
    }
    uint32 lo = 0, hi = 0;
    if (desc_read (sel, &lo, &hi))
        desc_parse (lo, hi, &x86_cur.segc[idx]);
}

/*
 * Protected-mode segment load with architectural Present-bit (#NP / #SS) and
 * descriptor-bounds (#GP) checks (Intel SDM Vol. 3 §6.15).
 * Required by Windows 95 mini-Windows (KRNL386.EXE), which marks unloaded NE
 * EXE/DLL segments P=0 in the LDT and relies on Exception 11 (#NP) to demand-
 * load segments on first far call or data selector load.
 */
static t_bool seg_load (int idx, uint16 sel)
{
    if (idx < 0 || idx >= 6)
        return TRUE;
    if (!(x86_cur.cr0 & CR0_PE) || is_v86 ()) {
        seg_load_raw (idx, sel);
        return TRUE;
    }
    uint16 ti  = (sel >> 2) & 1u;
    uint16 off = sel & 0xFFF8u;
    if (off == 0 && ti == 0) {
        if (idx == SEG_CS || idx == SEG_SS) {
            x86_exception (13, 0u, TRUE); /* #GP(0) */
            return FALSE;
        }
        x86_cur.seg[idx] = sel;
        memset (&x86_cur.segc[idx], 0, sizeof (X86_SEG_CACHE));
        return TRUE;
    }
    uint32 lo = 0, hi = 0;
    if (!desc_read (sel, &lo, &hi)) {
        x86_exception (13, (uint32)(sel & 0xFFFCu), TRUE); /* #GP(sel) */
        return FALSE;
    }
    uint8 acc = (uint8)((hi >> 8) & 0xFFu);
    if (!(acc & 0x80u)) {
        /* Segment Not Present: #SS (12) for SS, #NP (11) for CS/DS/ES/FS/GS */
        x86_exception ((idx == SEG_SS) ? 12u : 11u, (uint32)(sel & 0xFFFCu), TRUE);
        return FALSE;
    }
    x86_cur.seg[idx] = sel;
    desc_parse (lo, hi, &x86_cur.segc[idx]);
    return TRUE;
}

static void x86_call_far (uint16 sel, uint32 off)
{
    if ((x86_cur.cr0 & CR0_PE) && !is_v86 ()) {
        if ((sel & 0xFFFCu) == 0) {
            x86_exception (13, 0u, TRUE);
            return;
        }
        uint32 lo = 0, hi = 0;
        if (!desc_read (sel, &lo, &hi)) {
            x86_exception (13, (uint32)(sel & 0xFFFCu), TRUE);
            return;
        }
        uint8 acc = (uint8)((hi >> 8) & 0xFFu);
        if (!(acc & 0x80u)) {
            x86_exception (11, (uint32)(sel & 0xFFFCu), TRUE); /* #NP(sel) */
            return;
        }
        uint8 type = acc & 0x0Fu;
        if (!(acc & 0x10u) && (type == 0x04u || type == 0x0Cu)) {
            /* 16-bit (0x04) or 32-bit (0x0C) Call Gate */
            t_bool is32 = (type == 0x0Cu);
            uint16 tsel = (uint16)(lo >> 16);
            uint32 toff = is32 ? ((lo & 0xFFFFu) | (hi & 0xFFFF0000u)) : (lo & 0xFFFFu);
            uint8 pcnt = (uint8)(hi & 0x1Fu);
            uint8 cpl = x86_cpl ();
            uint16 old_cs = x86_cur.seg[SEG_CS];
            uint32 old_eip = x86_cur.eip;
            uint32 tlo = 0, thi = 0;
            if (!desc_read (tsel, &tlo, &thi)) {
                x86_exception (13, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            uint8 tacc = (uint8)((thi >> 8) & 0xFFu);
            if (!(tacc & 0x80u)) {
                x86_exception (11, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            uint8 dpl = cpl;
            uint8 tdpl = (uint8)((tacc >> 5) & 3u);
            if (!(tacc & 0x04u)) /* non-conforming code segment */
                dpl = tdpl;
            if (dpl < cpl) {
                /* Inter-privilege call gate: copy params and switch to TSS ring stack */
                uint16 old_ss = x86_cur.seg[SEG_SS];
                uint32 old_sp = x86_cur.er[REG_SP];
                uint32 old_ss_base = x86_cur.segc[SEG_SS].base;
                uint32 sp_off = x86_cur.segc[SEG_SS].db32 ? old_sp : (old_sp & 0xFFFFu);
                uint32 params[32];
                for (uint8 k = 0; k < pcnt; k++) {
                    if (is32) params[k] = x86_lin_rd32 (old_ss_base + sp_off + (uint32)k * 4u);
                    else      params[k] = x86_lin_rd16 (old_ss_base + ((sp_off + (uint32)k * 2u) & 0xFFFFu));
                }
                t_bool prev_sup = x86_sup_access;
                x86_sup_access = TRUE;
                t_bool tss32 = ((x86_cur.tr_c.access & 0x0Fu) >= 9u);
                uint32 new_sp;
                uint16 new_ss;
                if (tss32) {
                    new_sp = x86_lin_rd32 (x86_cur.tr_c.base + 4u + (uint32)dpl * 8u);
                    new_ss = x86_lin_rd16 (x86_cur.tr_c.base + 8u + (uint32)dpl * 8u);
                } else {
                    new_sp = x86_lin_rd16 (x86_cur.tr_c.base + 2u + (uint32)dpl * 4u);
                    new_ss = x86_lin_rd16 (x86_cur.tr_c.base + 4u + (uint32)dpl * 4u);
                }
                seg_load_raw (SEG_SS, new_ss);
                if (x86_cur.segc[SEG_SS].db32) x86_cur.er[REG_SP] = new_sp;
                else set_r16 (REG_SP, (uint16)new_sp);
                x86_sup_access = (dpl == 0u);
                if (is32) { push32 ((uint32)old_ss); push32 (old_sp); }
                else      { push16 (old_ss);         push16 ((uint16)old_sp); }
                for (int k = (int)pcnt - 1; k >= 0; k--) {
                    if (is32) push32 (params[k]);
                    else      push16 ((uint16)params[k]);
                }
                if (is32) { push32 ((uint32)old_cs); push32 (old_eip); }
                else      { push16 (old_cs);         push16 ((uint16)old_eip); }
                x86_sup_access = prev_sup;
                seg_load_raw (SEG_CS, (uint16)((tsel & ~3u) | dpl));
                x86_cur.eip = toff;
                return;
            }
            if (is32) { push32 ((uint32)old_cs); push32 (old_eip); }
            else      { push16 (old_cs);         push16 ((uint16)old_eip); }
            seg_load_raw (SEG_CS, (uint16)((tsel & ~3u) | dpl));
            x86_cur.eip = toff;
            return;
        }
        /* Same-privilege PM far call: keep CPL in CS.RPL */
        uint8 cpl = x86_cpl ();
        if (x86_op32) { push32 ((uint32)x86_cur.seg[SEG_CS]); push32 (x86_cur.eip); }
        else          { push16 (x86_cur.seg[SEG_CS]);         push16 ((uint16)x86_cur.eip); }
        seg_load_raw (SEG_CS, (uint16)((sel & ~3u) | cpl));
        x86_cur.eip = off;
        return;
    }
    if (x86_op32) { push32 ((uint32)x86_cur.seg[SEG_CS]); push32 (x86_cur.eip); }
    else          { push16 (x86_cur.seg[SEG_CS]);         push16 ((uint16)x86_cur.eip); }
    seg_load_raw (SEG_CS, sel);
    x86_cur.eip = off;
}

static void x86_jmp_far (uint16 sel, uint32 off)
{
    if ((x86_cur.cr0 & CR0_PE) && !is_v86 ()) {
        if ((sel & 0xFFFCu) == 0) {
            x86_exception (13, 0u, TRUE);
            return;
        }
        uint32 lo = 0, hi = 0;
        if (!desc_read (sel, &lo, &hi)) {
            x86_exception (13, (uint32)(sel & 0xFFFCu), TRUE);
            return;
        }
        uint8 acc = (uint8)((hi >> 8) & 0xFFu);
        if (!(acc & 0x80u)) {
            x86_exception (11, (uint32)(sel & 0xFFFCu), TRUE);
            return;
        }
        uint8 type = acc & 0x0Fu;
        if (!(acc & 0x10u) && (type == 0x04u || type == 0x0Cu)) {
            t_bool is32 = (type == 0x0Cu);
            uint16 tsel = (uint16)(lo >> 16);
            uint32 toff = is32 ? ((lo & 0xFFFFu) | (hi & 0xFFFF0000u)) : (lo & 0xFFFFu);
            uint32 tlo = 0, thi = 0;
            if (!desc_read (tsel, &tlo, &thi)) {
                x86_exception (13, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            if (!(((thi >> 8) & 0x80u))) {
                x86_exception (11, (uint32)(tsel & 0xFFFCu), TRUE);
                return;
            }
            uint8 cpl = x86_cpl ();
            seg_load_raw (SEG_CS, (uint16)((tsel & ~3u) | cpl));
            x86_cur.eip = toff;
            return;
        }
        uint8 cpl = x86_cpl ();
        seg_load_raw (SEG_CS, (uint16)((sel & ~3u) | cpl));
        x86_cur.eip = off;
        return;
    }
    seg_load_raw (SEG_CS, sel);
    x86_cur.eip = off;
}

static void x86_ret_far (uint16 pop_n)
{
    uint8 old_cpl = x86_cpl ();
    uint32 new_eip = x86_op32 ? pop32 () : pop16 ();
    uint16 new_cs  = (uint16)(x86_op32 ? pop32 () : pop16 ());
    if ((x86_cur.cr0 & CR0_PE) && !is_v86 ()) {
        if ((new_cs & 0xFFFCu) == 0) {
            x86_exception (13, 0u, TRUE);
            return;
        }
        uint32 lo = 0, hi = 0;
        if (!desc_read (new_cs, &lo, &hi)) {
            x86_exception (13, (uint32)(new_cs & 0xFFFCu), TRUE);
            return;
        }
        if (!(((hi >> 8) & 0x80u))) {
            x86_exception (11, (uint32)(new_cs & 0xFFFCu), TRUE);
            return;
        }
    }
    if (pop_n) {
        if (x86_cur.segc[SEG_SS].db32) x86_cur.er[REG_SP] += pop_n;
        else set_r16 (REG_SP, (uint16)(get_r16 (REG_SP) + pop_n));
    }
    if ((x86_cur.cr0 & CR0_PE) && !is_v86 () && ((new_cs & 3u) > old_cpl)) {
        uint8 new_cpl = (uint8)(new_cs & 3u);
        uint32 new_sp = x86_op32 ? pop32 () : pop16 ();
        uint16 new_ss = (uint16)(x86_op32 ? pop32 () : pop16 ());
        if (!seg_load (SEG_SS, new_ss))
            return;
        if (x86_op32 || x86_cur.segc[SEG_SS].db32) x86_cur.er[REG_SP] = new_sp + pop_n;
        else set_r16 (REG_SP, (uint16)(new_sp + pop_n));
        /* Intel SDM Vol. 2B RET: clear data segments with DPL < new_cpl */
        static const int dregs[4] = { SEG_ES, SEG_DS, SEG_FS, SEG_GS };
        for (int k = 0; k < 4; k++) {
            int s = dregs[k];
            uint8 acc = x86_cur.segc[s].access;
            t_bool conforming = (acc & 0x0Cu) == 0x0Cu;
            if ((x86_cur.seg[s] & 0xFFFCu) != 0 && !conforming && (((acc >> 5) & 3u) < new_cpl))
                seg_load_raw (s, 0);
        }
    }
    seg_load_raw (SEG_CS, new_cs);
    x86_cur.eip = new_eip;
}

static t_bool lin_to_phys (uint32 lin, t_bool is_write, uint32 *out_pa)
{
    if (!(x86_cur.cr0 & CR0_PG)) {
        *out_pa = lin;
        return TRUE;
    }
    uint8  cpl = x86_sup_access ? 0u : x86_cpl ();
    uint32 ubit = (cpl == 3u) ? 4u : 0u;
    uint32 wbit = is_write ? 2u : 0u;
    uint32 pd_base = x86_cur.cr3 & 0xFFFFF000u;
    uint32 pdi = (lin >> 22) & 0x3FFu;
    uint32 pde = x86_phys_rd32 (pd_base + pdi * 4u);
    if (!(pde & 1u)) {
        /* Not present -> #PF (vector 14) with error code [W/R | U/S] */
        x86_cur.cr2 = lin;
        x86_exception (14, wbit | ubit, TRUE);
        return FALSE;
    }
    /* 4 MB PSE page when CR4.PSE=1 and PDE.PS=1 */
    if ((x86_cur.cr4 & CR4_PSE) && (pde & (1u << 7))) {
        if ((cpl == 3u && !(pde & 4u)) ||
            (is_write && (cpl == 3u || (x86_cur.cr0 & CR0_WP)) && !(pde & 2u))) {
            x86_cur.cr2 = lin;
            x86_exception (14, 1u | wbit | ubit, TRUE);
            return FALSE;
        }
        uint32 new_pde = pde | (1u << 5) | (is_write ? (1u << 6) : 0u);
        if (new_pde != pde)
            x86_phys_wr32 (pd_base + pdi * 4u, new_pde);
        *out_pa = (pde & 0xFFC00000u) | (lin & 0x003FFFFFu);
        x86_tlb_last_global = ((x86_cur.cr4 & CR4_PGE) != 0) && ((pde & (1u << 8)) != 0);
        return TRUE;
    }
    if (!(pde & (1u << 5)))
        x86_phys_wr32 (pd_base + pdi * 4u, pde | (1u << 5));
    uint32 pt_base = pde & 0xFFFFF000u;
    uint32 pti = (lin >> 12) & 0x3FFu;
    uint32 pte = x86_phys_rd32 (pt_base + pti * 4u);
    if (!(pte & 1u)) {
        x86_cur.cr2 = lin;
        x86_exception (14, wbit | ubit, TRUE);
        return FALSE;
    }
    if ((cpl == 3u && (!(pde & 4u) || !(pte & 4u))) ||
        (is_write && (cpl == 3u || (x86_cur.cr0 & CR0_WP)) && (!(pde & 2u) || !(pte & 2u)))) {
        x86_cur.cr2 = lin;
        x86_exception (14, 1u | wbit | ubit, TRUE);
        return FALSE;
    }
    uint32 new_pte = pte | (1u << 5) | (is_write ? (1u << 6) : 0u);
    if (new_pte != pte)
        x86_phys_wr32 (pt_base + pti * 4u, new_pte);
    *out_pa = (pte & 0xFFFFF000u) | (lin & 0x00000FFFu);
    x86_tlb_last_global = ((x86_cur.cr4 & CR4_PGE) != 0) && ((pte & (1u << 8)) != 0);
    return TRUE;
}

static void set_szp32 (uint32 r)
{
    x86_cur.eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r == 0)          x86_cur.eflags |= FL_ZF;
    if (r & 0x80000000u) x86_cur.eflags |= FL_SF;
    x86_cur.eflags |= parity8 ((uint8)r);
}

static uint32 alu32 (int op, uint32 a, uint32 b)
{
    t_uint64 res = 0;
    t_uint64 cf_in = (x86_cur.eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0:
        res = (t_uint64)a + b;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) x86_cur.eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFFFFFu) & (a ^ (uint32)res)) & 0x80000000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp32 ((uint32)res);
        return (uint32)res;
    case 1:
        res = (t_uint64)(a | b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp32 ((uint32)res);
        return (uint32)res;
    case 2:
        res = (t_uint64)a + b + cf_in;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) x86_cur.eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFFFFFu) & (a ^ (uint32)res)) & 0x80000000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp32 ((uint32)res);
        return (uint32)res;
    case 3:
        res = (t_uint64)a - b - cf_in;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFFFFFull) x86_cur.eflags |= FL_CF;
        if (((a ^ b) & (a ^ (uint32)res)) & 0x80000000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp32 ((uint32)res);
        return (uint32)res;
    case 4:
        res = (t_uint64)(a & b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp32 ((uint32)res);
        return (uint32)res;
    case 5:
    case 7:
        res = (t_uint64)a - b;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) x86_cur.eflags |= FL_CF;
        if (((a ^ b) & (a ^ (uint32)res)) & 0x80000000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ (uint32)res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp32 ((uint32)res);
        return (op == 7) ? a : (uint32)res;
    case 6:
        res = (t_uint64)(a ^ b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp32 ((uint32)res);
        return (uint32)res;
    default:
        return a;
    }
}

/* =========================================================================
 * Minimal x87 FPU (P6 integrated IEEE-754 FPU, 0xD8-0xDF)
 * ========================================================================= */
static void fpu_reset (void)
{
    memset (&x86_cur.fpu, 0, sizeof (x86_cur.fpu));
    x86_cur.fpu.fcw = 0x037Fu;
    x86_cur.fpu.ftw = 0xFFFFu;
}

static inline int fpu_idx (int i)
{
    return (x86_cur.fpu.top + i) & 7;
}

static void fpu_push (double v)
{
    x86_cur.fpu.top = (x86_cur.fpu.top - 1) & 7;
    x86_cur.fpu.st[x86_cur.fpu.top] = v;
    x86_cur.fpu.fsw = (uint16)((x86_cur.fpu.fsw & ~0x3800u) | ((uint16)x86_cur.fpu.top << 11));
    x86_cur.fpu.ftw &= (uint16)~(3u << (x86_cur.fpu.top * 2));
}

static double fpu_pop (void)
{
    double v = x86_cur.fpu.st[x86_cur.fpu.top];
    x86_cur.fpu.ftw |= (uint16)(3u << (x86_cur.fpu.top * 2));
    x86_cur.fpu.top = (x86_cur.fpu.top + 1) & 7;
    x86_cur.fpu.fsw = (uint16)((x86_cur.fpu.fsw & ~0x3800u) | ((uint16)x86_cur.fpu.top << 11));
    return v;
}

static float fpu_rd_f32 (uint32 ea)
{
    uint32 u = x86_lin_rd32 (ea);
    float f;
    memcpy (&f, &u, sizeof (f));
    return f;
}

static void fpu_wr_f32 (uint32 ea, float f)
{
    uint32 u;
    memcpy (&u, &f, sizeof (u));
    x86_lin_wr32 (ea, u);
}

static double fpu_rd_f64 (uint32 ea)
{
    t_uint64 lo = x86_lin_rd32 (ea);
    t_uint64 hi = x86_lin_rd32 (ea + 4u);
    t_uint64 u = lo | (hi << 32);
    double d;
    memcpy (&d, &u, sizeof (d));
    return d;
}

static void fpu_wr_f64 (uint32 ea, double d)
{
    t_uint64 u;
    memcpy (&u, &d, sizeof (u));
    x86_lin_wr32 (ea, (uint32)(u & 0xFFFFFFFFu));
    x86_lin_wr32 (ea + 4u, (uint32)(u >> 32));
}

static double fpu_rd_f80 (uint32 ea)
{
    t_uint64 sig = (t_uint64)x86_lin_rd32 (ea) | ((t_uint64)x86_lin_rd32 (ea + 4u) << 32);
    uint16 se = x86_lin_rd16 (ea + 8u);
    int sign = (se >> 15) & 1;
    int exp80 = (se & 0x7FFFu);
    t_uint64 u = ((t_uint64)sign << 63);
    if (exp80 == 0 && sig == 0) {
        /* zero */
    } else if (exp80 == 0x7FFF) {
        u |= (0x7FFull << 52) | ((sig & 0x7FFFFFFFFFFFFFFFull) >> 11);
    } else {
        int exp64 = exp80 - 16383 + 1023;
        if (exp64 >= 0x7FF) {
            u |= (0x7FFull << 52);
        } else if (exp64 > 0) {
            u |= ((t_uint64)exp64 << 52) | ((sig >> 11) & 0x000FFFFFFFFFFFFFull);
        }
    }
    double d;
    memcpy (&d, &u, sizeof (d));
    return d;
}

static void fpu_wr_f80 (uint32 ea, double d)
{
    t_uint64 u;
    memcpy (&u, &d, sizeof (u));
    uint16 sign = (uint16)((u >> 63) & 1u);
    int exp64 = (int)((u >> 52) & 0x7FFu);
    t_uint64 frac = u & 0x000FFFFFFFFFFFFFull;
    t_uint64 sig = 0;
    uint16 se = (uint16)(sign << 15);
    if (exp64 == 0 && frac == 0) {
        /* zero */
    } else if (exp64 == 0x7FF) {
        se |= 0x7FFFu;
        sig = 0x8000000000000000ull | (frac << 11);
    } else {
        se |= (uint16)((exp64 - 1023 + 16383) & 0x7FFFu);
        sig = 0x8000000000000000ull | (frac << 11);
    }
    x86_lin_wr32 (ea, (uint32)(sig & 0xFFFFFFFFu));
    x86_lin_wr32 (ea + 4u, (uint32)(sig >> 32));
    x86_lin_wr16 (ea + 8u, se);
}

static t_int64 fpu_round_int (double v)
{
    int rc = (x86_cur.fpu.fcw >> 10) & 3;
    if (rc == 1) { /* floor */
        t_int64 t = (t_int64)v;
        return (v < (double)t) ? (t - 1) : t;
    } else if (rc == 2) { /* ceil */
        t_int64 t = (t_int64)v;
        return (v > (double)t) ? (t + 1) : t;
    } else if (rc == 3) { /* truncate */
        return (t_int64)v;
    }
    /* round to nearest */
    return (v >= 0.0) ? (t_int64)(v + 0.5) : (t_int64)(v - 0.5);
}

static void fpu_cmp (double a, double b)
{
    x86_cur.fpu.fsw &= (uint16)~0x4500u; /* clear C3, C2, C0 */
    if (a != a || b != b)       x86_cur.fpu.fsw |= 0x4500u; /* unordered */
    else if (a > b)             ;                           /* C3=0 C2=0 C0=0 */
    else if (a < b)             x86_cur.fpu.fsw |= 0x0100u; /* C0=1 */
    else                        x86_cur.fpu.fsw |= 0x4000u; /* C3=1 */
}

static void fpu_arith (int sub, double *dst, double a, double b)
{
    switch (sub) {
    case 0: *dst = a + b; break;
    case 1: *dst = a * b; break;
    case 2: fpu_cmp (a, b); break;
    case 3: fpu_cmp (a, b); (void)fpu_pop (); break;
    case 4: *dst = a - b; break;
    case 5: *dst = b - a; break;
    case 6: *dst = a / b; break;
    case 7: *dst = b / a; break;
    }
}

static void x86_exec_fpu (uint8 op)
{
    /* Intel SDM Vol. 3 §2.5: CR0.EM or CR0.TS raises #NM (vector 7) on x87 opcodes */
    if (x86_cur.cr0 & (CR0_EM | CR0_TS)) {
        x86_exception (7, 0u, FALSE);
        return;
    }
    uint8 modrm = fetch_u8 ();
    int mod = (modrm >> 6) & 3;
    int sub = (modrm >> 3) & 7;
    int rm  = modrm & 7;
    uint32 ea = (mod != 3) ? ea_calc (modrm, NULL, NULL) : 0u;

    switch (op) {
    case 0xD8:
        if (mod != 3) {
            double b = (double)fpu_rd_f32 (ea);
            fpu_arith (sub, &x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (0)], b);
        } else {
            double b = x86_cur.fpu.st[fpu_idx (rm)];
            fpu_arith (sub, &x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (0)], b);
        }
        break;

    case 0xD9:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push ((double)fpu_rd_f32 (ea)); break;
            case 2: fpu_wr_f32 (ea, (float)x86_cur.fpu.st[fpu_idx (0)]); break;
            case 3: fpu_wr_f32 (ea, (float)fpu_pop ()); break;
            case 4: /* FLDENV */
                x86_cur.fpu.fcw = x86_lin_rd16 (ea);
                x86_cur.fpu.fsw = x86_lin_rd16 (ea + (x86_op32 ? 4u : 2u));
                x86_cur.fpu.ftw = x86_lin_rd16 (ea + (x86_op32 ? 8u : 4u));
                x86_cur.fpu.top = (x86_cur.fpu.fsw >> 11) & 7;
                break;
            case 5: x86_cur.fpu.fcw = x86_lin_rd16 (ea); break;
            case 6: /* FNSTENV */
                x86_lin_wr16 (ea, x86_cur.fpu.fcw);
                x86_lin_wr16 (ea + (x86_op32 ? 4u : 2u), x86_cur.fpu.fsw);
                x86_lin_wr16 (ea + (x86_op32 ? 8u : 4u), x86_cur.fpu.ftw);
                break;
            case 7: x86_lin_wr16 (ea, x86_cur.fpu.fcw); break;
            default: break;
            }
        } else if (sub == 0) {
            fpu_push (x86_cur.fpu.st[fpu_idx (rm)]);
        } else if (sub == 1) {
            double tmp = x86_cur.fpu.st[fpu_idx (0)];
            x86_cur.fpu.st[fpu_idx (0)] = x86_cur.fpu.st[fpu_idx (rm)];
            x86_cur.fpu.st[fpu_idx (rm)] = tmp;
        } else {
            switch (modrm) {
            case 0xD0: break; /* FNOP */
            case 0xE0: x86_cur.fpu.st[fpu_idx (0)] = -x86_cur.fpu.st[fpu_idx (0)]; break;
            case 0xE1: if (x86_cur.fpu.st[fpu_idx (0)] < 0.0) x86_cur.fpu.st[fpu_idx (0)] = -x86_cur.fpu.st[fpu_idx (0)]; break;
            case 0xE4: fpu_cmp (x86_cur.fpu.st[fpu_idx (0)], 0.0); break;
            case 0xE5: { /* FXAM */
                double v = x86_cur.fpu.st[fpu_idx (0)];
                x86_cur.fpu.fsw &= (uint16)~0x4700u;
                if (v < 0.0) x86_cur.fpu.fsw |= 0x0200u;
                if (v == 0.0) x86_cur.fpu.fsw |= 0x4000u;
                else if (v != v) x86_cur.fpu.fsw |= 0x0100u;
                else x86_cur.fpu.fsw |= 0x0400u;
                break;
            }
            case 0xE8: fpu_push (1.0); break;
            case 0xE9: fpu_push (3.32192809488736234787); break; /* log2(10) */
            case 0xEA: fpu_push (1.44269504088896340736); break; /* log2(e) */
            case 0xEB: fpu_push (3.14159265358979323846); break; /* pi */
            case 0xEC: fpu_push (0.30102999566398119521); break; /* log10(2) */
            case 0xED: fpu_push (0.69314718055994530942); break; /* ln(2) */
            case 0xEE: fpu_push (0.0); break;
            case 0xFC: x86_cur.fpu.st[fpu_idx (0)] = (double)fpu_round_int (x86_cur.fpu.st[fpu_idx (0)]); break;
            case 0xFA: { /* FSQRT (Newton-Raphson, no -lm required) */
                double x = x86_cur.fpu.st[fpu_idx (0)];
                if (x > 0.0) {
                    double g = x > 1.0 ? x * 0.5 : 1.0;
                    for (int k = 0; k < 40; k++) g = 0.5 * (g + x / g);
                    x86_cur.fpu.st[fpu_idx (0)] = g;
                }
                break;
            }
            default: break;
            }
        }
        break;

    case 0xDA:
        if (mod != 3) {
            double b = (double)(int32)x86_lin_rd32 (ea);
            fpu_arith (sub, &x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (0)], b);
        } else if (modrm == 0xE9) { /* FUCOMPP */
            fpu_cmp (x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (1)]);
            (void)fpu_pop ();
            (void)fpu_pop ();
        }
        break;

    case 0xDB:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push ((double)(int32)x86_lin_rd32 (ea)); break;
            case 2: x86_lin_wr32 (ea, (uint32)(int32)fpu_round_int (x86_cur.fpu.st[fpu_idx (0)])); break;
            case 3: x86_lin_wr32 (ea, (uint32)(int32)fpu_round_int (fpu_pop ())); break;
            case 5: fpu_push (fpu_rd_f80 (ea)); break;
            case 7: fpu_wr_f80 (ea, fpu_pop ()); break;
            default: break;
            }
        } else if (modrm == 0xE2) {
            x86_cur.fpu.fsw &= (uint16)~0x80FFu; /* FNCLEX */
        } else if (modrm == 0xE3) {
            fpu_reset ();
        }
        break;

    case 0xDC:
        if (mod != 3) {
            double b = fpu_rd_f64 (ea);
            fpu_arith (sub, &x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (0)], b);
        } else {
            double a = x86_cur.fpu.st[fpu_idx (rm)];
            double b = x86_cur.fpu.st[fpu_idx (0)];
            switch (sub) {
            case 0: x86_cur.fpu.st[fpu_idx (rm)] = a + b; break;
            case 1: x86_cur.fpu.st[fpu_idx (rm)] = a * b; break;
            case 4: x86_cur.fpu.st[fpu_idx (rm)] = b - a; break; /* FSUBR ST(i), ST(0) */
            case 5: x86_cur.fpu.st[fpu_idx (rm)] = a - b; break; /* FSUB  ST(i), ST(0) */
            case 6: x86_cur.fpu.st[fpu_idx (rm)] = b / a; break; /* FDIVR ST(i), ST(0) */
            case 7: x86_cur.fpu.st[fpu_idx (rm)] = a / b; break; /* FDIV  ST(i), ST(0) */
            default: break;
            }
        }
        break;

    case 0xDD:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push (fpu_rd_f64 (ea)); break;
            case 2: fpu_wr_f64 (ea, x86_cur.fpu.st[fpu_idx (0)]); break;
            case 3: fpu_wr_f64 (ea, fpu_pop ()); break;
            case 4: { /* FRSTOR */
                uint32 env_sz = x86_op32 ? 28u : 14u;
                x86_cur.fpu.fcw = x86_lin_rd16 (ea);
                x86_cur.fpu.fsw = x86_lin_rd16 (ea + (x86_op32 ? 4u : 2u));
                x86_cur.fpu.ftw = x86_lin_rd16 (ea + (x86_op32 ? 8u : 4u));
                x86_cur.fpu.top = (x86_cur.fpu.fsw >> 11) & 7;
                for (int k = 0; k < 8; k++)
                    x86_cur.fpu.st[fpu_idx (k)] = fpu_rd_f80 (ea + env_sz + (uint32)k * 10u);
                break;
            }
            case 6: { /* FNSAVE */
                uint32 env_sz = x86_op32 ? 28u : 14u;
                x86_lin_wr16 (ea, x86_cur.fpu.fcw);
                x86_lin_wr16 (ea + (x86_op32 ? 4u : 2u), x86_cur.fpu.fsw);
                x86_lin_wr16 (ea + (x86_op32 ? 8u : 4u), x86_cur.fpu.ftw);
                for (int k = 0; k < 8; k++)
                    fpu_wr_f80 (ea + env_sz + (uint32)k * 10u, x86_cur.fpu.st[fpu_idx (k)]);
                fpu_reset ();
                break;
            }
            case 7: x86_lin_wr16 (ea, x86_cur.fpu.fsw); break;
            default: break;
            }
        } else {
            switch (sub) {
            case 0: x86_cur.fpu.ftw |= (uint16)(3u << (fpu_idx (rm) * 2)); break; /* FFREE */
            case 2: x86_cur.fpu.st[fpu_idx (rm)] = x86_cur.fpu.st[fpu_idx (0)]; break;
            case 3: { double v = fpu_pop (); x86_cur.fpu.st[fpu_idx (rm)] = v; break; }
            case 4: fpu_cmp (x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (rm)]); break;
            case 5: fpu_cmp (x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (rm)]); (void)fpu_pop (); break;
            default: break;
            }
        }
        break;

    case 0xDE:
        if (mod != 3) {
            double b = (double)(int16)x86_lin_rd16 (ea);
            fpu_arith (sub, &x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (0)], b);
        } else if (modrm == 0xD9) { /* FCOMPP */
            fpu_cmp (x86_cur.fpu.st[fpu_idx (0)], x86_cur.fpu.st[fpu_idx (1)]);
            (void)fpu_pop ();
            (void)fpu_pop ();
        } else {
            double a = x86_cur.fpu.st[fpu_idx (rm)];
            double b = x86_cur.fpu.st[fpu_idx (0)];
            switch (sub) {
            case 0: x86_cur.fpu.st[fpu_idx (rm)] = a + b; (void)fpu_pop (); break;
            case 1: x86_cur.fpu.st[fpu_idx (rm)] = a * b; (void)fpu_pop (); break;
            case 4: x86_cur.fpu.st[fpu_idx (rm)] = b - a; (void)fpu_pop (); break;
            case 5: x86_cur.fpu.st[fpu_idx (rm)] = a - b; (void)fpu_pop (); break;
            case 6: x86_cur.fpu.st[fpu_idx (rm)] = b / a; (void)fpu_pop (); break;
            case 7: x86_cur.fpu.st[fpu_idx (rm)] = a / b; (void)fpu_pop (); break;
            default: break;
            }
        }
        break;

    case 0xDF:
        if (mod != 3) {
            switch (sub) {
            case 0: fpu_push ((double)(int16)x86_lin_rd16 (ea)); break;
            case 2: x86_lin_wr16 (ea, (uint16)(int16)fpu_round_int (x86_cur.fpu.st[fpu_idx (0)])); break;
            case 3: x86_lin_wr16 (ea, (uint16)(int16)fpu_round_int (fpu_pop ())); break;
            case 5: { /* FILD m64int */
                t_uint64 u = (t_uint64)x86_lin_rd32 (ea) | ((t_uint64)x86_lin_rd32 (ea + 4u) << 32);
                fpu_push ((double)(t_int64)u);
                break;
            }
            case 7: { /* FISTP m64int */
                t_uint64 u = (t_uint64)fpu_round_int (fpu_pop ());
                x86_lin_wr32 (ea, (uint32)(u & 0xFFFFFFFFu));
                x86_lin_wr32 (ea + 4u, (uint32)(u >> 32));
                break;
            }
            default: break;
            }
        } else if (modrm == 0xE0) {
            set_r16 (REG_AX, x86_cur.fpu.fsw);
        }
        break;
    }
}

static uint32 parity8 (uint8 v)
{
    v ^= (uint8)(v >> 4);
    v ^= (uint8)(v >> 2);
    v ^= (uint8)(v >> 1);
    return (v & 1u) ? 0u : FL_PF;
}

static void set_szp8 (uint8 r)
{
    x86_cur.eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r == 0)    x86_cur.eflags |= FL_ZF;
    if (r & 0x80u) x86_cur.eflags |= FL_SF;
    x86_cur.eflags |= parity8 (r);
}

static void set_szp16 (uint16 r)
{
    x86_cur.eflags &= ~(FL_SF | FL_ZF | FL_PF);
    if (r == 0)      x86_cur.eflags |= FL_ZF;
    if (r & 0x8000u) x86_cur.eflags |= FL_SF;
    x86_cur.eflags |= parity8 ((uint8)r);
}

static uint8 alu8 (int op, uint8 a, uint8 b)
{
    uint32 res = 0;
    uint32 cf_in = (x86_cur.eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0: /* ADD */
        res = (uint32)a + b;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) x86_cur.eflags |= FL_CF;
        if (((a ^ b ^ 0xFFu) & (a ^ res)) & 0x80u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp8 ((uint8)res);
        return (uint8)res;
    case 1: /* OR */
        res = (uint32)(a | b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 ((uint8)res);
        return (uint8)res;
    case 2: /* ADC */
        res = (uint32)a + b + cf_in;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) x86_cur.eflags |= FL_CF;
        if (((a ^ b ^ 0xFFu) & (a ^ res)) & 0x80u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp8 ((uint8)res);
        return (uint8)res;
    case 3: /* SBB */
        res = (uint32)a - b - cf_in;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFu) x86_cur.eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x80u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp8 ((uint8)res);
        return (uint8)res;
    case 4: /* AND */
        res = (uint32)(a & b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 ((uint8)res);
        return (uint8)res;
    case 5: /* SUB */
    case 7: /* CMP */
        res = (uint32)a - b;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) x86_cur.eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x80u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp8 ((uint8)res);
        return (op == 7) ? a : (uint8)res;
    case 6: /* XOR */
        res = (uint32)(a ^ b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 ((uint8)res);
        return (uint8)res;
    default:
        return a;
    }
}

static uint16 alu16 (int op, uint16 a, uint16 b)
{
    uint32 res = 0;
    uint32 cf_in = (x86_cur.eflags & FL_CF) ? 1u : 0u;
    switch (op) {
    case 0:
        res = (uint32)a + b;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) x86_cur.eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp16 ((uint16)res);
        return (uint16)res;
    case 1:
        res = (uint32)(a | b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp16 ((uint16)res);
        return (uint16)res;
    case 2:
        res = (uint32)a + b + cf_in;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) x86_cur.eflags |= FL_CF;
        if (((a ^ b ^ 0xFFFFu) & (a ^ res)) & 0x8000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp16 ((uint16)res);
        return (uint16)res;
    case 3:
        res = (uint32)a - b - cf_in;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (res > 0xFFFFu) x86_cur.eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp16 ((uint16)res);
        return (uint16)res;
    case 4:
        res = (uint32)(a & b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp16 ((uint16)res);
        return (uint16)res;
    case 5:
    case 7:
        res = (uint32)a - b;
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        if (a < b) x86_cur.eflags |= FL_CF;
        if (((a ^ b) & (a ^ res)) & 0x8000u) x86_cur.eflags |= FL_OF;
        if ((a ^ b ^ res) & 0x10u) x86_cur.eflags |= FL_AF;
        set_szp16 ((uint16)res);
        return (op == 7) ? a : (uint16)res;
    case 6:
        res = (uint32)(a ^ b);
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp16 ((uint16)res);
        return (uint16)res;
    default:
        return a;
    }
}

static uint32 ea_calc (uint8 modrm, uint16 *out_seg, uint32 *out_off)
{
    uint8 mod = (uint8)(modrm >> 6);
    uint8 rm  = (uint8)(modrm & 7u);
    int def_seg = SEG_DS;
    uint32 off = 0;

    if (!x86_addr32) {
        uint16 o16 = 0;
        if (mod == 0 && rm == 6) {
            o16 = fetch_u16 ();
        } else {
            switch (rm) {
            case 0: o16 = (uint16)(get_r16 (REG_BX) + get_r16 (REG_SI)); break;
            case 1: o16 = (uint16)(get_r16 (REG_BX) + get_r16 (REG_DI)); break;
            case 2: o16 = (uint16)(get_r16 (REG_BP) + get_r16 (REG_SI)); def_seg = SEG_SS; break;
            case 3: o16 = (uint16)(get_r16 (REG_BP) + get_r16 (REG_DI)); def_seg = SEG_SS; break;
            case 4: o16 = get_r16 (REG_SI); break;
            case 5: o16 = get_r16 (REG_DI); break;
            case 6: o16 = get_r16 (REG_BP); def_seg = SEG_SS; break;
            case 7: o16 = get_r16 (REG_BX); break;
            }
            if (mod == 1)      o16 = (uint16)(o16 + (uint16)fetch_s8 ());
            else if (mod == 2) o16 = (uint16)(o16 + fetch_u16 ());
        }
        off = o16;
    } else {
        /* 32-bit addressing mode with SIB support */
        if (rm == 4) {
            uint8 sib = fetch_u8 ();
            uint8 scale = (uint8)(sib >> 6);
            uint8 idx   = (uint8)((sib >> 3) & 7u);
            uint8 base  = (uint8)(sib & 7u);
            uint32 base_val = (mod == 0 && base == 5) ? fetch_u32 () : x86_cur.er[base];
            if (base == 4 || (mod != 0 && base == 5))
                def_seg = SEG_SS;
            uint32 idx_val = (idx == 4) ? 0u : (x86_cur.er[idx] << scale);
            off = base_val + idx_val;
        } else if (mod == 0 && rm == 5) {
            off = fetch_u32 ();
        } else {
            off = x86_cur.er[rm];
            if (rm == 4 || rm == 5)
                def_seg = SEG_SS;
        }
        if (mod == 1)      off += (uint32)(int32)fetch_s8 ();
        else if (mod == 2) off += fetch_u32 ();
    }

    int seg_i = (x86_seg_ovr >= 0) ? x86_seg_ovr : def_seg;
    uint16 seg = x86_cur.seg[seg_i];
    if (out_seg) *out_seg = seg;
    if (out_off) {
        *out_off = off;
        return seg_addr (seg_i, off);
    }
    return seg_addr_chk (seg_i, off, 1u);
}

static uint8 rd_rm8 (uint8 modrm, uint32 *ea_cache)
{
    if ((modrm >> 6) == 3)
        return get_r8 (modrm & 7);
    uint32 ea = ea_calc (modrm, NULL, NULL);
    if (ea_cache) *ea_cache = ea;
    return x86_lin_rd8 (ea);
}

static void wr_rm8 (uint8 modrm, uint8 val, uint32 ea_cache, t_bool have_ea)
{
    if ((modrm >> 6) == 3) {
        set_r8 (modrm & 7, val);
        return;
    }
    uint32 ea = have_ea ? ea_cache : ea_calc (modrm, NULL, NULL);
    x86_lin_wr8 (ea, val);
}

static uint16 rd_rm16 (uint8 modrm, uint32 *ea_cache)
{
    if ((modrm >> 6) == 3)
        return get_r16 (modrm & 7);
    uint32 ea = ea_calc (modrm, NULL, NULL);
    if (ea_cache) *ea_cache = ea;
    return x86_lin_rd16 (ea);
}

static void wr_rm16 (uint8 modrm, uint16 val, uint32 ea_cache, t_bool have_ea)
{
    if ((modrm >> 6) == 3) {
        set_r16 (modrm & 7, val);
        return;
    }
    uint32 ea = have_ea ? ea_cache : ea_calc (modrm, NULL, NULL);
    x86_lin_wr16 (ea, val);
}

static uint32 rd_rm32 (uint8 modrm, uint32 *ea_cache)
{
    if ((modrm >> 6) == 3)
        return x86_cur.er[modrm & 7];
    uint32 ea = ea_calc (modrm, NULL, NULL);
    if (ea_cache) *ea_cache = ea;
    return x86_lin_rd32 (ea);
}

static void wr_rm32 (uint8 modrm, uint32 val, uint32 ea_cache, t_bool have_ea)
{
    if ((modrm >> 6) == 3) {
        x86_cur.er[modrm & 7] = val;
        return;
    }
    uint32 ea = have_ea ? ea_cache : ea_calc (modrm, NULL, NULL);
    x86_lin_wr32 (ea, val);
}

static t_bool eval_cc (uint8 cc)
{
    t_bool cf = (x86_cur.eflags & FL_CF) != 0;
    t_bool pf = (x86_cur.eflags & FL_PF) != 0;
    t_bool zf = (x86_cur.eflags & FL_ZF) != 0;
    t_bool sf = (x86_cur.eflags & FL_SF) != 0;
    t_bool of = (x86_cur.eflags & FL_OF) != 0;
    switch (cc & 0x0Fu) {
    case 0x0: return of;
    case 0x1: return !of;
    case 0x2: return cf;
    case 0x3: return !cf;
    case 0x4: return zf;
    case 0x5: return !zf;
    case 0x6: return cf || zf;
    case 0x7: return !cf && !zf;
    case 0x8: return sf;
    case 0x9: return !sf;
    case 0xA: return pf;
    case 0xB: return !pf;
    case 0xC: return sf != of;
    case 0xD: return sf == of;
    case 0xE: return zf || (sf != of);
    case 0xF: return !zf && (sf == of);
    }
    return FALSE;
}

static uint8 shift8 (int op, uint8 v, uint8 cnt)
{
    cnt &= 0x1Fu;
    if (cnt == 0)
        return v;
    uint8 orig = v;
    uint8 cf = (x86_cur.eflags & FL_CF) ? 1u : 0u;
    for (uint8 i = 0; i < cnt; i++) {
        switch (op) {
        case 0: cf = (v >> 7) & 1u; v = (uint8)((v << 1) | cf); break;
        case 1: cf = v & 1u; v = (uint8)((v >> 1) | (cf << 7)); break;
        case 2: { uint8 ncf = (v >> 7) & 1u; v = (uint8)((v << 1) | cf); cf = ncf; break; }
        case 3: { uint8 ncf = v & 1u; v = (uint8)((v >> 1) | (cf << 7)); cf = ncf; break; }
        case 4:
        case 6: cf = (v >> 7) & 1u; v = (uint8)(v << 1); break;
        case 5: cf = v & 1u; v = (uint8)(v >> 1); break;
        case 7: cf = v & 1u; v = (uint8)((int8)v >> 1); break;
        }
    }
    if (cf) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
    if (cnt == 1) {
        t_bool of = FALSE;
        if (op == 0 || op == 2 || op == 4 || op == 6) of = (((v >> 7) & 1u) ^ cf) != 0;
        else if (op == 1 || op == 3)                  of = (((v >> 7) ^ (v >> 6)) & 1u) != 0;
        else if (op == 5)                             of = (orig & 0x80u) != 0;
        if (of) x86_cur.eflags |= FL_OF; else x86_cur.eflags &= ~FL_OF;
    }
    if (op >= 4)
        set_szp8 (v);
    return v;
}

static uint32 shift32 (int op, uint32 v, uint8 cnt)
{
    cnt &= 0x1Fu;
    if (cnt == 0)
        return v;
    uint32 orig = v;
    uint32 cf = (x86_cur.eflags & FL_CF) ? 1u : 0u;
    for (uint8 i = 0; i < cnt; i++) {
        switch (op) {
        case 0: cf = (v >> 31) & 1u; v = (v << 1) | cf; break;
        case 1: cf = v & 1u; v = (v >> 1) | (cf << 31); break;
        case 2: { uint32 ncf = (v >> 31) & 1u; v = (v << 1) | cf; cf = ncf; break; }
        case 3: { uint32 ncf = v & 1u; v = (v >> 1) | (cf << 31); cf = ncf; break; }
        case 4:
        case 6: cf = (v >> 31) & 1u; v = v << 1; break;
        case 5: cf = v & 1u; v = v >> 1; break;
        case 7: cf = v & 1u; v = (uint32)((int32)v >> 1); break;
        }
    }
    if (cf) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
    if (cnt == 1) {
        t_bool of = FALSE;
        if (op == 0 || op == 2 || op == 4 || op == 6) of = (((v >> 31) & 1u) ^ cf) != 0;
        else if (op == 1 || op == 3)                  of = (((v >> 31) ^ (v >> 30)) & 1u) != 0;
        else if (op == 5)                             of = (orig & 0x80000000u) != 0;
        if (of) x86_cur.eflags |= FL_OF; else x86_cur.eflags &= ~FL_OF;
    }
    if (op >= 4)
        set_szp32 (v);
    return v;
}

static uint16 shift16 (int op, uint16 v, uint8 cnt)
{
    cnt &= 0x1Fu;
    if (cnt == 0)
        return v;
    uint16 orig = v;
    uint16 cf = (x86_cur.eflags & FL_CF) ? 1u : 0u;
    for (uint8 i = 0; i < cnt; i++) {
        switch (op) {
        case 0: cf = (v >> 15) & 1u; v = (uint16)((v << 1) | cf); break;
        case 1: cf = v & 1u; v = (uint16)((v >> 1) | (cf << 15)); break;
        case 2: { uint16 ncf = (v >> 15) & 1u; v = (uint16)((v << 1) | cf); cf = ncf; break; }
        case 3: { uint16 ncf = v & 1u; v = (uint16)((v >> 1) | (cf << 15)); cf = ncf; break; }
        case 4:
        case 6: cf = (v >> 15) & 1u; v = (uint16)(v << 1); break;
        case 5: cf = v & 1u; v = (uint16)(v >> 1); break;
        case 7: cf = v & 1u; v = (uint16)((int16)v >> 1); break;
        }
    }
    if (cf) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
    if (cnt == 1) {
        t_bool of = FALSE;
        if (op == 0 || op == 2 || op == 4 || op == 6) of = (((v >> 15) & 1u) ^ cf) != 0;
        else if (op == 1 || op == 3)                  of = (((v >> 15) ^ (v >> 14)) & 1u) != 0;
        else if (op == 5)                             of = (orig & 0x8000u) != 0;
        if (of) x86_cur.eflags |= FL_OF; else x86_cur.eflags &= ~FL_OF;
    }
    if (op >= 4)
        set_szp16 (v);
    return v;
}

static void x86_intr_ex (uint8 vec, uint32 err_code, t_bool has_err, t_bool is_sw)
{
    x86_cur.halted = FALSE;
    if (x86_cur.cr0 & CR0_PE) {
        /* Protected-mode IDT interrupt/trap gate (8-byte descriptor) */
        uint32 off = (uint32)vec * 8u;
        uint8  cpl = x86_cpl ();
        t_bool from_v86 = is_v86 ();
        if (off + 7u > (uint32)x86_cur.idtr.limit) {
            x86_exception (13, ((uint32)vec << 3) | 2u | (is_sw ? 0u : 1u), TRUE);
            return;
        }
        /* Intel SDM Vol. 3 §4.6: IDT/GDT/TSS reads are implicit supervisor accesses */
        t_bool prev_sup = x86_sup_access;
        x86_sup_access = TRUE;
        uint32 daddr = x86_cur.idtr.base + off;
        uint32 lo = x86_lin_rd32 (daddr);
        uint32 hi = x86_lin_rd32 (daddr + 4u);
        uint8  gate_dpl = (uint8)((hi >> 13) & 3u);
        if (is_sw && !from_v86 && gate_dpl < cpl) {
            x86_sup_access = prev_sup;
            x86_exception (13, ((uint32)vec << 3) | 2u, TRUE);
            return;
        }
        if (!(hi & (1u << 15))) {
            x86_sup_access = prev_sup;
            x86_exception (11, ((uint32)vec << 3) | 2u | (is_sw ? 0u : 1u), TRUE);
            return;
        }
        uint32 old_eflags = x86_cur.eflags;
        uint16 old_cs = x86_cur.seg[SEG_CS];
        uint32 old_eip = x86_cur.eip;
        uint16 old_ss = x86_cur.seg[SEG_SS];
        uint32 old_sp = x86_cur.er[REG_SP];
        uint16 old_es = x86_cur.seg[SEG_ES];
        uint16 old_ds = x86_cur.seg[SEG_DS];
        uint16 old_fs = x86_cur.seg[SEG_FS];
        uint16 old_gs = x86_cur.seg[SEG_GS];
        /* Clear VM before loading PM descriptors */
        x86_cur.eflags &= ~(FL_VM | FL_RF | FL_NT);
        uint16 sel = (uint16)(lo >> 16);
        uint32 target = (lo & 0xFFFFu) | (hi & 0xFFFF0000u);
        uint8  type = (uint8)((hi >> 8) & 0x0Fu);
        t_bool is32 = (type == 0x0Eu || type == 0x0Fu);
        uint32 tlo = 0, thi = 0;
        uint8 dpl = cpl;
        if (desc_read (sel, &tlo, &thi))
            dpl = (uint8)((thi >> 13) & 3u);
        if (from_v86 || dpl < cpl) {
            /* Privilege level change via TSS ring stack (Intel SDM Vol. 3 §6.12.1 / §20.2.6) */
            t_bool tss32 = ((x86_cur.tr_c.access & 0x0Fu) >= 9u);
            uint32 new_sp;
            uint16 new_ss;
            if (tss32) {
                new_sp = x86_lin_rd32 (x86_cur.tr_c.base + 4u + (uint32)dpl * 8u);
                new_ss = x86_lin_rd16 (x86_cur.tr_c.base + 8u + (uint32)dpl * 8u);
            } else {
                new_sp = x86_lin_rd16 (x86_cur.tr_c.base + 2u + (uint32)dpl * 4u);
                new_ss = x86_lin_rd16 (x86_cur.tr_c.base + 4u + (uint32)dpl * 4u);
            }
            seg_load_raw (SEG_SS, new_ss);
            if (x86_cur.segc[SEG_SS].db32) x86_cur.er[REG_SP] = new_sp;
            else set_r16 (REG_SP, (uint16)new_sp);
            x86_sup_access = (dpl == 0u);
            if (from_v86) {
                /* V86 -> Ring 0 pushes GS, FS, DS, ES before SS, ESP */
                if (is32) {
                    push32 ((uint32)old_gs); push32 ((uint32)old_fs);
                    push32 ((uint32)old_ds); push32 ((uint32)old_es);
                } else {
                    push16 (old_gs); push16 (old_fs);
                    push16 (old_ds); push16 (old_es);
                }
                seg_load_raw (SEG_DS, 0); seg_load_raw (SEG_ES, 0);
                seg_load_raw (SEG_FS, 0); seg_load_raw (SEG_GS, 0);
            }
            if (is32) { push32 ((uint32)old_ss); push32 (old_sp); }
            else      { push16 (old_ss);         push16 ((uint16)old_sp); }
        } else {
            x86_sup_access = (dpl == 0u);
        }
        if (is32) {
            push32 (old_eflags | 0x02u);
            push32 ((uint32)old_cs);
            push32 (old_eip);
            if (has_err) push32 (err_code);
        } else {
            push16 ((uint16)((old_eflags & 0x7FD5u) | 0x0002u));
            push16 (old_cs);
            push16 ((uint16)(old_eip & 0xFFFFu));
            if (has_err) push16 ((uint16)err_code);
            target &= 0xFFFFu;
        }
        x86_sup_access = prev_sup;
        if (type == 0x0Eu || type == 0x06u) /* Interrupt gate clears IF */
            x86_cur.eflags &= ~(FL_IF | FL_TF);
        else
            x86_cur.eflags &= ~FL_TF;
        seg_load_raw (SEG_CS, (uint16)((sel & ~3u) | dpl));
        x86_cur.eip = target;
        return;
    }
    push16 ((uint16)((x86_cur.eflags & 0x7FD5u) | 0x0002u));
    push16 (x86_cur.seg[SEG_CS]);
    push16 ((uint16)(x86_cur.eip & 0xFFFFu));
    x86_cur.eflags &= ~(FL_IF | FL_TF);
    uint32 ivt = (uint32)vec * 4u;
    x86_cur.eip = x86_phys_rd16 (ivt);
    seg_load_raw (SEG_CS, x86_phys_rd16 (ivt + 2u));
}

void x86_intr (uint8 vec)
{
    x86_intr_ex (vec, 0u, FALSE, FALSE);
}

static void x86_exception (uint8 vec, uint32 err_code, t_bool has_err)
{
    t_bool was_in_step = x86_in_step;
    x86_in_step = FALSE;
    x86_sup_access = FALSE;
    x86_cur.eip = x86_step_eip;
    x86_cur.er[REG_SP] = x86_step_esp;
    x86_intr_ex (vec, err_code, has_err, FALSE);
    if (was_in_step)
        longjmp (x86_fault_jb, 1);
}

/* =========================================================================
 * P6 CPUID (Intel Pentium Pro 200, 1 MB L2, Family 6 / Model 1 / Stepping 9)
 * ========================================================================= */
static void exec_cpuid (void)
{
    uint32 leaf = x86_cur.er[REG_AX];
    switch (leaf) {
    case 0:
        x86_cur.er[REG_AX] = PPRO_CPUID_MAX_LEAF;
        x86_cur.er[REG_BX] = 0x756E6547u;   /* "Genu" */
        x86_cur.er[REG_DX] = 0x49656E69u;   /* "ineI" */
        x86_cur.er[REG_CX] = 0x6C65746Eu;   /* "ntel" */
        break;
    case 1:
        x86_cur.er[REG_AX] = PPRO_CPUID_SIG;
        x86_cur.er[REG_BX] = (x86_cur.apic_id << 24);
        x86_cur.er[REG_CX] = 0u;
        x86_cur.er[REG_DX] = PPRO_CPUID_EDX;
        break;
    case 2:
        /* Pentium Pro 1 MB L2 cache/TLB descriptor bytes (Intel SDM Table 3-12) */
        x86_cur.er[REG_AX] = 0x03020101u;
        x86_cur.er[REG_BX] = 0x00000000u;
        x86_cur.er[REG_CX] = 0x00000000u;
        x86_cur.er[REG_DX] = 0x0C040844u;   /* 44h = 1 MB unified L2 cache */
        break;
    default:
        x86_cur.er[REG_AX] = 0u;
        x86_cur.er[REG_BX] = 0u;
        x86_cur.er[REG_CX] = 0u;
        x86_cur.er[REG_DX] = 0u;
        break;
    }
}

/* =========================================================================
 * 0x0F two-byte opcode handler (Pentium Pro / P6)
 * ========================================================================= */
static t_stat x86_exec_0f (void)
{
    uint8 op2 = fetch_u8 ();
    uint8 modrm;

    /* Jcc rel16/rel32 (0x0F 0x80..0x8F) */
    if (op2 >= 0x80 && op2 <= 0x8F) {
        if (x86_op32) {
            int32 d = fetch_s32 ();
            if (eval_cc (op2))
                x86_cur.eip = (uint32)((int32)x86_cur.eip + d);
        } else {
            int16 d = fetch_s16 ();
            if (eval_cc (op2))
                x86_cur.eip = (uint16)(x86_cur.eip + d);
        }
        return SCPE_OK;
    }

    /* CMOVcc r, r/m (0x0F 0x40..0x4F) */
    if (op2 >= 0x40 && op2 <= 0x4F) {
        modrm = fetch_u8 ();
        int reg = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 s = rd_rm32 (modrm, NULL);
            if (eval_cc (op2)) x86_cur.er[reg] = s;
        } else {
            uint16 s = rd_rm16 (modrm, NULL);
            if (eval_cc (op2)) set_r16 (reg, s);
        }
        return SCPE_OK;
    }

    /* SETcc r/m8 (0x0F 0x90..0x9F) */
    if (op2 >= 0x90 && op2 <= 0x9F) {
        modrm = fetch_u8 ();
        wr_rm8 (modrm, eval_cc (op2) ? 1u : 0u, 0, FALSE);
        return SCPE_OK;
    }

    /* BSWAP r32 (0x0F 0xC8..0xCF) */
    if (op2 >= 0xC8 && op2 <= 0xCF) {
        uint32 v = x86_cur.er[op2 & 7];
        x86_cur.er[op2 & 7] = ((v >> 24) & 0x000000FFu) |
                              ((v >> 8)  & 0x0000FF00u) |
                              ((v << 8)  & 0x00FF0000u) |
                              ((v << 24) & 0xFF000000u);
        return SCPE_OK;
    }

    switch (op2) {
    case 0x00: { /* Group 6: SLDT/STR/LLDT/LTR/VERR/VERW */
        if (!(x86_cur.cr0 & CR0_PE) || is_v86 ()) {
            x86_exception (6, 0u, FALSE);
            return SCPE_OK;
        }
        modrm = fetch_u8 ();
        int sub = (modrm >> 3) & 7;
        switch (sub) {
        case 0: /* SLDT: zero-extends into r32 on P6 when mod==3 && op32 */
            if ((modrm >> 6) == 3 && x86_op32) x86_cur.er[modrm & 7] = x86_cur.ldtr;
            else wr_rm16 (modrm, x86_cur.ldtr, 0, FALSE);
            break;
        case 1: /* STR: zero-extends into r32 on P6 when mod==3 && op32 */
            if ((modrm >> 6) == 3 && x86_op32) x86_cur.er[modrm & 7] = x86_cur.tr;
            else wr_rm16 (modrm, x86_cur.tr, 0, FALSE);
            break;
        case 2: { /* LLDT */
            if (x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
            uint16 sel = rd_rm16 (modrm, NULL);
            x86_cur.ldtr = sel;
            uint32 lo = 0, hi = 0;
            if ((sel & 0xFFFCu) == 0)
                memset (&x86_cur.ldtr_c, 0, sizeof (X86_SEG_CACHE));
            else if (desc_read (sel, &lo, &hi))
                desc_parse (lo, hi, &x86_cur.ldtr_c);
            break;
        }
        case 3: { /* LTR */
            if (x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
            uint16 sel = rd_rm16 (modrm, NULL);
            x86_cur.tr = sel;
            uint32 lo = 0, hi = 0;
            if (desc_read (sel, &lo, &hi))
                desc_parse (lo, hi, &x86_cur.tr_c);
            break;
        }
        case 4: case 5: { /* VERR / VERW */
            uint16 sel = rd_rm16 (modrm, NULL);
            uint32 lo = 0, hi = 0;
            t_bool ok = FALSE;
            if (desc_read (sel, &lo, &hi)) {
                uint8 acc = (uint8)((hi >> 8) & 0xFFu);
                uint8 dpl = (uint8)((acc >> 5) & 3u);
                uint8 rpl = (uint8)(sel & 3u);
                uint8 cpl = x86_cpl ();
                t_bool conforming = (acc & 0x0Cu) == 0x0Cu;
                if ((acc & 0x90u) == 0x90u && (conforming || (dpl >= cpl && dpl >= rpl))) {
                    if (sub == 4) ok = !(acc & 0x08u) || ((acc & 0x02u) != 0); /* data or readable code */
                    else          ok = !(acc & 0x08u) && ((acc & 0x02u) != 0); /* writable data */
                }
            }
            if (ok) x86_cur.eflags |= FL_ZF; else x86_cur.eflags &= ~FL_ZF;
            break;
        }
        default:
            x86_exception (6, 0u, FALSE);
            break;
        }
        return SCPE_OK;
    }

    case 0x01: { /* SGDT/SIDT/LGDT/LIDT/SMSW/LMSW/INVLPG */
        modrm = fetch_u8 ();
        int sub = (modrm >> 3) & 7;
        uint32 ea = 0;
        if ((sub == 2 || sub == 3 || sub == 6 || sub == 7) &&
            (x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) {
            x86_exception (13, 0u, TRUE);
            return SCPE_OK;
        }
        switch (sub) {
        case 0: /* SGDT */
            ea = ea_calc (modrm, NULL, NULL);
            x86_lin_wr16 (ea, x86_cur.gdtr.limit);
            x86_lin_wr32 (ea + 2u, x86_cur.gdtr.base);
            break;
        case 1: /* SIDT */
            ea = ea_calc (modrm, NULL, NULL);
            x86_lin_wr16 (ea, x86_cur.idtr.limit);
            x86_lin_wr32 (ea + 2u, x86_cur.idtr.base);
            break;
        case 2: /* LGDT */
            ea = ea_calc (modrm, NULL, NULL);
            x86_cur.gdtr.limit = x86_lin_rd16 (ea);
            x86_cur.gdtr.base  = x86_lin_rd32 (ea + 2u);
            if (!x86_op32) x86_cur.gdtr.base &= 0x00FFFFFFu;
            break;
        case 3: /* LIDT */
            ea = ea_calc (modrm, NULL, NULL);
            x86_cur.idtr.limit = x86_lin_rd16 (ea);
            x86_cur.idtr.base  = x86_lin_rd32 (ea + 2u);
            if (!x86_op32) x86_cur.idtr.base &= 0x00FFFFFFu;
            break;
        case 4: /* SMSW: zero-extends into r32 on P6 when mod==3 && op32 */
            if ((modrm >> 6) == 3 && x86_op32) x86_cur.er[modrm & 7] = x86_cur.cr0 & 0xFFFFu;
            else wr_rm16 (modrm, (uint16)(x86_cur.cr0 & 0xFFFFu), 0, FALSE);
            break;
        case 6: { /* LMSW (cannot clear CR0.PE once set) */
            uint16 msw = rd_rm16 (modrm, NULL);
            x86_cur.cr0 = (x86_cur.cr0 & 0xFFFF0000u) | msw | (x86_cur.cr0 & CR0_PE);
            x86_tlb_flush_all ();
            break;
        }
        case 7: { /* INVLPG (does not fault on segment limit) */
            uint16 s = 0;
            uint32 off = 0;
            uint32 lin = ea_calc (modrm, &s, &off);
            x86_tlb_invlpg (lin);
            break;
        }
        default:
            x86_exception (6, 0u, FALSE);
            break;
        }
        return SCPE_OK;
    }

    case 0x02: { /* LAR r16/32, r/m16 */
        if (!(x86_cur.cr0 & CR0_PE) || is_v86 ()) {
            x86_exception (6, 0u, FALSE);
            return SCPE_OK;
        }
        modrm = fetch_u8 ();
        uint16 sel = rd_rm16 (modrm, NULL);
        uint32 lo = 0, hi = 0;
        t_bool ok = FALSE;
        if (desc_read (sel, &lo, &hi)) {
            uint8 acc = (uint8)((hi >> 8) & 0xFFu);
            uint8 dpl = (uint8)((acc >> 5) & 3u);
            uint8 rpl = (uint8)(sel & 3u);
            uint8 cpl = x86_cpl ();
            t_bool conforming = (acc & 0x1Cu) == 0x1Cu;
            if (conforming || (dpl >= cpl && dpl >= rpl)) {
                ok = TRUE;
                uint32 ar = hi & 0x00F0FF00u;
                if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = ar;
                else set_r16 ((modrm >> 3) & 7, (uint16)ar);
            }
        }
        if (ok) x86_cur.eflags |= FL_ZF; else x86_cur.eflags &= ~FL_ZF;
        return SCPE_OK;
    }

    case 0x03: { /* LSL r16/32, r/m16 */
        if (!(x86_cur.cr0 & CR0_PE) || is_v86 ()) {
            x86_exception (6, 0u, FALSE);
            return SCPE_OK;
        }
        modrm = fetch_u8 ();
        uint16 sel = rd_rm16 (modrm, NULL);
        uint32 lo = 0, hi = 0;
        t_bool ok = FALSE;
        if (desc_read (sel, &lo, &hi)) {
            uint8 acc = (uint8)((hi >> 8) & 0xFFu);
            uint8 dpl = (uint8)((acc >> 5) & 3u);
            uint8 rpl = (uint8)(sel & 3u);
            uint8 cpl = x86_cpl ();
            t_bool conforming = (acc & 0x1Cu) == 0x1Cu;
            if (conforming || (dpl >= cpl && dpl >= rpl)) {
                X86_SEG_CACHE c;
                desc_parse (lo, hi, &c);
                if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = c.limit;
                else set_r16 ((modrm >> 3) & 7, (uint16)c.limit);
                ok = TRUE;
            }
        }
        if (ok) x86_cur.eflags |= FL_ZF; else x86_cur.eflags &= ~FL_ZF;
        return SCPE_OK;
    }

    case 0x06: /* CLTS */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) {
            x86_exception (13, 0u, TRUE);
            return SCPE_OK;
        }
        x86_cur.cr0 &= ~CR0_TS;
        return SCPE_OK;

    case 0x08: /* INVD */
    case 0x09: /* WBINVD */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) {
            x86_exception (13, 0u, TRUE);
            return SCPE_OK;
        }
        return SCPE_OK;

    case 0x0B: /* UD2 - architectural #UD (vector 6) */
    case 0xFF: /* UD0 (0F FF) - architectural #UD (vector 6), used by Win95 KRNL386/DOSX */
        x86_exception (6, 0u, FALSE);
        return SCPE_OK;

    case 0x20: { /* MOV r32, CRn */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 ();
        int reg = modrm & 7;
        int cr  = (modrm >> 3) & 7;
        switch (cr) {
        case 0: x86_cur.er[reg] = x86_cur.cr0; break;
        case 2: x86_cur.er[reg] = x86_cur.cr2; break;
        case 3: x86_cur.er[reg] = x86_cur.cr3; break;
        case 4: x86_cur.er[reg] = x86_cur.cr4; break;
        default: x86_cur.er[reg] = 0u; break;
        }
        return SCPE_OK;
    }
    case 0x21: { /* MOV r32, DRn */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 ();
        int reg = modrm & 7;
        int dr  = (modrm >> 3) & 7;
        x86_cur.er[reg] = x86_cur.dr[dr];
        return SCPE_OK;
    }
    case 0x22: { /* MOV CRn, r32 */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 ();
        int reg = modrm & 7;
        int cr  = (modrm >> 3) & 7;
        switch (cr) {
        case 0: x86_cur.cr0 = x86_cur.er[reg]; x86_tlb_flush_all (); break;
        case 2: x86_cur.cr2 = x86_cur.er[reg]; break;
        case 3:
            x86_cur.cr3 = x86_cur.er[reg];
            if (x86_cur.cr4 & CR4_PGE)
                x86_tlb_flush_nonglobal ();
            else
                x86_tlb_flush_all ();
            break;
        case 4: x86_cur.cr4 = x86_cur.er[reg]; x86_tlb_flush_all (); break;
        default: break;
        }
        return SCPE_OK;
    }
    case 0x23: { /* MOV DRn, r32 */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 ();
        int reg = modrm & 7;
        int dr  = (modrm >> 3) & 7;
        x86_cur.dr[dr] = x86_cur.er[reg];
        return SCPE_OK;
    }
    case 0x24: { /* MOV r32, TRn (legacy 386/486 probe -> 0) */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        modrm = fetch_u8 ();
        x86_cur.er[modrm & 7] = 0u;
        return SCPE_OK;
    }
    case 0x26: { /* MOV TRn, r32 (legacy 386/486 probe -> no-op) */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        (void)fetch_u8 ();
        return SCPE_OK;
    }

    case 0x30: { /* WRMSR */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        uint32 msr = x86_cur.er[REG_CX];
        t_uint64 val = ((t_uint64)x86_cur.er[REG_DX] << 32) | x86_cur.er[REG_AX];
        switch (msr) {
        case MSR_IA32_TSC:       x86_cur.tsc = val; break;
        case MSR_IA32_APIC_BASE: x86_cur.msr_apic_base = val; break;
        case MSR_IA32_MTRR_DEF:  x86_cur.msr_mtrr_def = val; break;
        default: break;
        }
        return SCPE_OK;
    }
    case 0x31: /* RDTSC */
        x86_cur.er[REG_AX] = (uint32)(x86_cur.tsc & 0xFFFFFFFFu);
        x86_cur.er[REG_DX] = (uint32)(x86_cur.tsc >> 32);
        return SCPE_OK;
    case 0x32: { /* RDMSR */
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) { x86_exception (13, 0u, TRUE); return SCPE_OK; }
        uint32 msr = x86_cur.er[REG_CX];
        t_uint64 val = 0;
        switch (msr) {
        case MSR_IA32_TSC:       val = x86_cur.tsc; break;
        case MSR_IA32_APIC_BASE: val = x86_cur.msr_apic_base; break;
        case MSR_IA32_MTRRCAP:   val = 0x00000508u; break; /* 8 var MTRRs + fixed + WC */
        case MSR_IA32_MTRR_DEF:  val = x86_cur.msr_mtrr_def; break;
        default: val = 0; break;
        }
        x86_cur.er[REG_AX] = (uint32)(val & 0xFFFFFFFFu);
        x86_cur.er[REG_DX] = (uint32)(val >> 32);
        return SCPE_OK;
    }

    case 0xAF: { /* IMUL r16/32, r/m16/32 */
        modrm = fetch_u8 ();
        int reg = (modrm >> 3) & 7;
        if (x86_op32) {
            t_int64 p = (t_int64)(int32)x86_cur.er[reg] * (t_int64)(int32)rd_rm32 (modrm, NULL);
            x86_cur.er[reg] = (uint32)(t_uint64)p;
            if ((t_int64)(int32)x86_cur.er[reg] != p) x86_cur.eflags |= (FL_CF | FL_OF);
            else x86_cur.eflags &= ~(FL_CF | FL_OF);
        } else {
            int32 p = (int32)(int16)get_r16 (reg) * (int32)(int16)rd_rm16 (modrm, NULL);
            set_r16 (reg, (uint16)(uint32)p);
            if ((int32)(int16)(p & 0xFFFF) != p) x86_cur.eflags |= (FL_CF | FL_OF);
            else x86_cur.eflags &= ~(FL_CF | FL_OF);
        }
        return SCPE_OK;
    }

    case 0xA0: /* PUSH FS */
        if (x86_op32) push32 ((uint32)x86_cur.seg[SEG_FS]);
        else          push16 (x86_cur.seg[SEG_FS]);
        return SCPE_OK;
    case 0xA1: /* POP FS */
        seg_load (SEG_FS, (uint16)(x86_op32 ? pop32 () : pop16 ()));
        return SCPE_OK;
    case 0xA8: /* PUSH GS */
        if (x86_op32) push32 ((uint32)x86_cur.seg[SEG_GS]);
        else          push16 (x86_cur.seg[SEG_GS]);
        return SCPE_OK;
    case 0xA9: /* POP GS */
        seg_load (SEG_GS, (uint16)(x86_op32 ? pop32 () : pop16 ()));
        return SCPE_OK;

    case 0xB0: { /* CMPXCHG r/m8, r8 */
        modrm = fetch_u8 ();
        uint32 ea = 0;
        uint8 dst = rd_rm8 (modrm, &ea);
        uint8 src = get_r8 ((modrm >> 3) & 7);
        uint8 al  = get_r8 (REG_AX);
        (void)alu8 (7, al, dst);
        if (al == dst) wr_rm8 (modrm, src, ea, TRUE);
        else           set_r8 (REG_AX, dst);
        return SCPE_OK;
    }
    case 0xB1: { /* CMPXCHG r/m16/32, r16/32 */
        modrm = fetch_u8 ();
        uint32 ea = 0;
        if (x86_op32) {
            uint32 dst = rd_rm32 (modrm, &ea);
            uint32 src = x86_cur.er[(modrm >> 3) & 7];
            uint32 ax  = x86_cur.er[REG_AX];
            (void)alu32 (7, ax, dst);
            if (ax == dst) wr_rm32 (modrm, src, ea, TRUE);
            else           x86_cur.er[REG_AX] = dst;
        } else {
            uint16 dst = rd_rm16 (modrm, &ea);
            uint16 src = get_r16 ((modrm >> 3) & 7);
            uint16 ax  = get_r16 (REG_AX);
            (void)alu16 (7, ax, dst);
            if (ax == dst) wr_rm16 (modrm, src, ea, TRUE);
            else           set_r16 (REG_AX, dst);
        }
        return SCPE_OK;
    }
    case 0xC0: { /* XADD r/m8, r8 */
        modrm = fetch_u8 ();
        uint32 ea = 0;
        int reg = (modrm >> 3) & 7;
        uint8 dst = rd_rm8 (modrm, &ea);
        uint8 src = get_r8 (reg);
        uint8 sum = alu8 (0, dst, src);
        set_r8 (reg, dst);
        wr_rm8 (modrm, sum, ea, TRUE);
        return SCPE_OK;
    }
    case 0xC1: { /* XADD r/m16/32, r16/32 */
        modrm = fetch_u8 ();
        uint32 ea = 0;
        int reg = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 dst = rd_rm32 (modrm, &ea);
            uint32 src = x86_cur.er[reg];
            uint32 sum = alu32 (0, dst, src);
            x86_cur.er[reg] = dst;
            wr_rm32 (modrm, sum, ea, TRUE);
        } else {
            uint16 dst = rd_rm16 (modrm, &ea);
            uint16 src = get_r16 (reg);
            uint16 sum = alu16 (0, dst, src);
            set_r16 (reg, dst);
            wr_rm16 (modrm, sum, ea, TRUE);
        }
        return SCPE_OK;
    }
    case 0xC7: { /* CMPXCHG8B m64 (/1) */
        modrm = fetch_u8 ();
        if (((modrm >> 3) & 7) != 1)
            return STOP_INVOP;
        uint32 ea = ea_calc (modrm, NULL, NULL);
        uint32 mlo = x86_lin_rd32 (ea);
        uint32 mhi = x86_lin_rd32 (ea + 4u);
        if (mlo == x86_cur.er[REG_AX] && mhi == x86_cur.er[REG_DX]) {
            x86_cur.eflags |= FL_ZF;
            x86_lin_wr32 (ea, x86_cur.er[REG_BX]);
            x86_lin_wr32 (ea + 4u, x86_cur.er[REG_CX]);
        } else {
            x86_cur.eflags &= ~FL_ZF;
            x86_cur.er[REG_AX] = mlo;
            x86_cur.er[REG_DX] = mhi;
        }
        return SCPE_OK;
    }

    case 0xA2: /* CPUID */
        exec_cpuid ();
        return SCPE_OK;

    case 0xA3: /* BT r/m, r */
    case 0xAB: /* BTS r/m, r */
    case 0xB3: /* BTR r/m, r */
    case 0xBB: { /* BTC r/m, r */
        modrm = fetch_u8 ();
        int b_op = (op2 == 0xA3) ? 4 : (op2 == 0xAB) ? 5 : (op2 == 0xB3) ? 6 : 7;
        t_bool is_mem = ((modrm >> 6) != 3);
        if (x86_op32) {
            int32 bidx = (int32)x86_cur.er[(modrm >> 3) & 7];
            uint32 bit = (uint32)(bidx & 31);
            if (!is_mem) {
                uint32 v = x86_cur.er[modrm & 7];
                if ((v >> bit) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                if (b_op == 5) x86_cur.er[modrm & 7] = v | (1u << bit);
                else if (b_op == 6) x86_cur.er[modrm & 7] = v & ~(1u << bit);
                else if (b_op == 7) x86_cur.er[modrm & 7] = v ^ (1u << bit);
            } else {
                /* Intel SDM Vol. 2A: memory-operand BT/BTS/BTR/BTC with a register
                 * bit offset indexes across memory at EA + floor(bidx/32)*4.
                 * Required by Windows 95 Setup's FAT cluster crosslink bitmap. */
                uint32 ea = ea_calc (modrm, NULL, NULL);
                int32 dwords = (bidx - (int32)bit) / 32;
                ea += (uint32)(dwords * 4);
                uint32 v = x86_lin_rd32 (ea);
                if ((v >> bit) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                if (b_op == 5) x86_lin_wr32 (ea, v | (1u << bit));
                else if (b_op == 6) x86_lin_wr32 (ea, v & ~(1u << bit));
                else if (b_op == 7) x86_lin_wr32 (ea, v ^ (1u << bit));
            }
        } else {
            int32 bidx = (int32)(int16)get_r16 ((modrm >> 3) & 7);
            uint32 bit = (uint32)(bidx & 15);
            if (!is_mem) {
                uint16 v = get_r16 (modrm & 7);
                if ((v >> bit) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                if (b_op == 5) set_r16 (modrm & 7, (uint16)(v | (1u << bit)));
                else if (b_op == 6) set_r16 (modrm & 7, (uint16)(v & ~(1u << bit)));
                else if (b_op == 7) set_r16 (modrm & 7, (uint16)(v ^ (1u << bit)));
            } else {
                uint32 ea = ea_calc (modrm, NULL, NULL);
                int32 words = (bidx - (int32)bit) / 16;
                ea += (uint32)(words * 2);
                uint16 v = x86_lin_rd16 (ea);
                if ((v >> bit) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                if (b_op == 5) x86_lin_wr16 (ea, (uint16)(v | (1u << bit)));
                else if (b_op == 6) x86_lin_wr16 (ea, (uint16)(v & ~(1u << bit)));
                else if (b_op == 7) x86_lin_wr16 (ea, (uint16)(v ^ (1u << bit)));
            }
        }
        return SCPE_OK;
    }

    case 0xBA: { /* Group 8: BT/BTS/BTR/BTC r/m, imm8 */
        modrm = fetch_u8 ();
        int b_op = (modrm >> 3) & 7;
        uint32 ea = 0;
        if (x86_op32) {
            uint32 v = rd_rm32 (modrm, &ea);
            uint32 bit = fetch_u8 () & 31u;
            if ((v >> bit) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
            if (b_op == 5) wr_rm32 (modrm, v | (1u << bit), ea, TRUE);
            else if (b_op == 6) wr_rm32 (modrm, v & ~(1u << bit), ea, TRUE);
            else if (b_op == 7) wr_rm32 (modrm, v ^ (1u << bit), ea, TRUE);
        } else {
            uint16 v = rd_rm16 (modrm, &ea);
            uint16 bit = fetch_u8 () & 15u;
            if ((v >> bit) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
            if (b_op == 5) wr_rm16 (modrm, (uint16)(v | (1u << bit)), ea, TRUE);
            else if (b_op == 6) wr_rm16 (modrm, (uint16)(v & ~(1u << bit)), ea, TRUE);
            else if (b_op == 7) wr_rm16 (modrm, (uint16)(v ^ (1u << bit)), ea, TRUE);
        }
        return SCPE_OK;
    }

    case 0xA4: case 0xA5: { /* SHLD r/m, r, imm8/CL */
        modrm = fetch_u8 ();
        uint32 ea = 0;
        if (x86_op32) {
            uint32 dst = rd_rm32 (modrm, &ea);
            uint32 src = x86_cur.er[(modrm >> 3) & 7];
            uint8 cnt = (op2 == 0xA4) ? fetch_u8 () : get_r8 (REG_CX);
            cnt &= 31u;
            if (cnt) {
                uint32 res = (dst << cnt) | (src >> (32u - cnt));
                if ((dst >> (32u - cnt)) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                set_szp32 (res);
                wr_rm32 (modrm, res, ea, TRUE);
            }
        } else {
            uint16 dst = rd_rm16 (modrm, &ea);
            uint16 src = get_r16 ((modrm >> 3) & 7);
            uint8 cnt = (op2 == 0xA4) ? fetch_u8 () : get_r8 (REG_CX);
            cnt &= 31u;
            if (cnt && cnt < 16u) {
                uint16 res = (uint16)((dst << cnt) | (src >> (16u - cnt)));
                if ((dst >> (16u - cnt)) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                set_szp16 (res);
                wr_rm16 (modrm, res, ea, TRUE);
            }
        }
        return SCPE_OK;
    }
    case 0xAC: case 0xAD: { /* SHRD r/m, r, imm8/CL */
        modrm = fetch_u8 ();
        uint32 ea = 0;
        if (x86_op32) {
            uint32 dst = rd_rm32 (modrm, &ea);
            uint32 src = x86_cur.er[(modrm >> 3) & 7];
            uint8 cnt = (op2 == 0xAC) ? fetch_u8 () : get_r8 (REG_CX);
            cnt &= 31u;
            if (cnt) {
                uint32 res = (dst >> cnt) | (src << (32u - cnt));
                if ((dst >> (cnt - 1u)) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                set_szp32 (res);
                wr_rm32 (modrm, res, ea, TRUE);
            }
        } else {
            uint16 dst = rd_rm16 (modrm, &ea);
            uint16 src = get_r16 ((modrm >> 3) & 7);
            uint8 cnt = (op2 == 0xAC) ? fetch_u8 () : get_r8 (REG_CX);
            cnt &= 31u;
            if (cnt && cnt < 16u) {
                uint16 res = (uint16)((dst >> cnt) | (src << (16u - cnt)));
                if ((dst >> (cnt - 1u)) & 1u) x86_cur.eflags |= FL_CF; else x86_cur.eflags &= ~FL_CF;
                set_szp16 (res);
                wr_rm16 (modrm, res, ea, TRUE);
            }
        }
        return SCPE_OK;
    }

    case 0xB2: /* LSS */
    case 0xB4: /* LFS */
    case 0xB5: { /* LGS */
        modrm = fetch_u8 ();
        int sidx = (op2 == 0xB2) ? SEG_SS : (op2 == 0xB4) ? SEG_FS : SEG_GS;
        uint32 addr = ea_calc (modrm, NULL, NULL);
        if (x86_op32) {
            uint32 off = x86_lin_rd32 (addr);
            uint16 sel = x86_lin_rd16 (addr + 4u);
            if (seg_load (sidx, sel))
                x86_cur.er[(modrm >> 3) & 7] = off;
        } else {
            uint16 off = x86_lin_rd16 (addr);
            uint16 sel = x86_lin_rd16 (addr + 2u);
            if (seg_load (sidx, sel))
                set_r16 ((modrm >> 3) & 7, off);
        }
        return SCPE_OK;
    }

    case 0xB6: { /* MOVZX r16/32, r/m8 */
        modrm = fetch_u8 ();
        uint8 s = rd_rm8 (modrm, NULL);
        if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = s;
        else set_r16 ((modrm >> 3) & 7, s);
        return SCPE_OK;
    }
    case 0xB7: { /* MOVZX r16/32, r/m16 */
        modrm = fetch_u8 ();
        uint16 s = rd_rm16 (modrm, NULL);
        if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = s;
        else set_r16 ((modrm >> 3) & 7, s);
        return SCPE_OK;
    }
    case 0xBC: { /* BSF r, r/m */
        modrm = fetch_u8 ();
        int reg = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 s = rd_rm32 (modrm, NULL);
            if (s == 0) { x86_cur.eflags |= FL_ZF; }
            else {
                x86_cur.eflags &= ~FL_ZF;
                uint32 idx = 0;
                while (!(s & (1u << idx))) idx++;
                x86_cur.er[reg] = idx;
            }
        } else {
            uint16 s = rd_rm16 (modrm, NULL);
            if (s == 0) { x86_cur.eflags |= FL_ZF; }
            else {
                x86_cur.eflags &= ~FL_ZF;
                uint16 idx = 0;
                while (!(s & (1u << idx))) idx++;
                set_r16 (reg, idx);
            }
        }
        return SCPE_OK;
    }
    case 0xBD: { /* BSR r, r/m */
        modrm = fetch_u8 ();
        int reg = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 s = rd_rm32 (modrm, NULL);
            if (s == 0) { x86_cur.eflags |= FL_ZF; }
            else {
                x86_cur.eflags &= ~FL_ZF;
                uint32 idx = 31;
                while (!(s & (1u << idx))) idx--;
                x86_cur.er[reg] = idx;
            }
        } else {
            uint16 s = rd_rm16 (modrm, NULL);
            if (s == 0) { x86_cur.eflags |= FL_ZF; }
            else {
                x86_cur.eflags &= ~FL_ZF;
                uint16 idx = 15;
                while (!(s & (1u << idx))) idx--;
                set_r16 (reg, idx);
            }
        }
        return SCPE_OK;
    }
    case 0xBE: { /* MOVSX r16/32, r/m8 */
        modrm = fetch_u8 ();
        int8 s = (int8)rd_rm8 (modrm, NULL);
        if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = (uint32)(int32)s;
        else set_r16 ((modrm >> 3) & 7, (uint16)(int16)s);
        return SCPE_OK;
    }
    case 0xBF: { /* MOVSX r16/32, r/m16 */
        modrm = fetch_u8 ();
        int16 s = (int16)rd_rm16 (modrm, NULL);
        if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = (uint32)(int32)s;
        else set_r16 ((modrm >> 3) & 7, (uint16)s);
        return SCPE_OK;
    }

    default:
        return STOP_INVOP;
    }
}

static t_stat x86_step (void)
{
    x86_step_eip = x86_cur.eip;
    x86_step_esp = x86_cur.er[REG_SP];
    x86_seg_ovr = -1;
    x86_rep = 0;
    x86_op32 = x86_cur.segc[SEG_CS].db32;
    x86_addr32 = x86_cur.segc[SEG_CS].db32;

    uint8 op;
    for (;;) {
        op = fetch_u8 ();
        if (op == 0x26) { x86_seg_ovr = SEG_ES; continue; }
        if (op == 0x2E) { x86_seg_ovr = SEG_CS; continue; }
        if (op == 0x36) { x86_seg_ovr = SEG_SS; continue; }
        if (op == 0x3E) { x86_seg_ovr = SEG_DS; continue; }
        if (op == 0x64) { x86_seg_ovr = SEG_FS; continue; }
        if (op == 0x65) { x86_seg_ovr = SEG_GS; continue; }
        /* Intel SDM Vol. 2A §2.1.1: repeated 0x66 / 0x67 prefixes are idempotent
         * (override default CS.D once rather than toggling). Windows 95 VGA.DRV
         * emits double 0x67 prefixes (67 67 2E FF ...) in its jump tables; toggling
         * caused a misdecoded 16-bit indirect jump and #GP in WINSETUP. */
        if (op == 0x66) { x86_op32 = !x86_cur.segc[SEG_CS].db32; continue; }
        if (op == 0x67) { x86_addr32 = !x86_cur.segc[SEG_CS].db32; continue; }
        if (op == 0xF0) { continue; } /* LOCK */
        if (op == 0xF2) { x86_rep = 2; continue; }
        if (op == 0xF3) { x86_rep = 1; continue; }
        break;
    }

    if (op == 0x0F)
        return x86_exec_0f ();

    uint32 ea = 0;
    uint8 modrm;

    /* ALU r/m, r and r, r/m and AL/AX, imm (0x00..0x3F) */
    if ((op & 0xC0u) == 0 && (op & 0x07u) < 6) {
        int aop = (op >> 3) & 7;
        int mode = op & 7;
        if (mode == 0) {
            modrm = fetch_u8 ();
            uint8 d = rd_rm8 (modrm, &ea);
            uint8 s = get_r8 ((modrm >> 3) & 7);
            uint8 r = alu8 (aop, d, s);
            if (aop != 7) wr_rm8 (modrm, r, ea, TRUE);
        } else if (mode == 1) {
            modrm = fetch_u8 ();
            if (x86_op32) {
                uint32 d = rd_rm32 (modrm, &ea);
                uint32 s = x86_cur.er[(modrm >> 3) & 7];
                uint32 r = alu32 (aop, d, s);
                if (aop != 7) wr_rm32 (modrm, r, ea, TRUE);
            } else {
                uint16 d = rd_rm16 (modrm, &ea);
                uint16 s = get_r16 ((modrm >> 3) & 7);
                uint16 r = alu16 (aop, d, s);
                if (aop != 7) wr_rm16 (modrm, r, ea, TRUE);
            }
        } else if (mode == 2) {
            modrm = fetch_u8 ();
            int reg = (modrm >> 3) & 7;
            set_r8 (reg, alu8 (aop, get_r8 (reg), rd_rm8 (modrm, NULL)));
        } else if (mode == 3) {
            modrm = fetch_u8 ();
            int reg = (modrm >> 3) & 7;
            if (x86_op32)
                x86_cur.er[reg] = alu32 (aop, x86_cur.er[reg], rd_rm32 (modrm, NULL));
            else
                set_r16 (reg, alu16 (aop, get_r16 (reg), rd_rm16 (modrm, NULL)));
        } else if (mode == 4) {
            set_r8 (REG_AX, alu8 (aop, get_r8 (REG_AX), fetch_u8 ()));
        } else {
            if (x86_op32)
                x86_cur.er[REG_AX] = alu32 (aop, x86_cur.er[REG_AX], fetch_u32 ());
            else
                set_r16 (REG_AX, alu16 (aop, get_r16 (REG_AX), fetch_u16 ()));
        }
        return SCPE_OK;
    }

    switch (op) {
    /* Segment PUSH/POP */
    case 0x06: if (x86_op32) push32 ((uint32)x86_cur.seg[SEG_ES]); else push16 (x86_cur.seg[SEG_ES]); break;
    case 0x07: seg_load (SEG_ES, (uint16)(x86_op32 ? pop32 () : pop16 ())); break;
    case 0x0E: if (x86_op32) push32 ((uint32)x86_cur.seg[SEG_CS]); else push16 (x86_cur.seg[SEG_CS]); break;
    case 0x16: if (x86_op32) push32 ((uint32)x86_cur.seg[SEG_SS]); else push16 (x86_cur.seg[SEG_SS]); break;
    case 0x17:
        if (seg_load (SEG_SS, (uint16)(x86_op32 ? pop32 () : pop16 ())))
            x86_irq_shadow = TRUE;
        break;
    case 0x1E: if (x86_op32) push32 ((uint32)x86_cur.seg[SEG_DS]); else push16 (x86_cur.seg[SEG_DS]); break;
    case 0x1F: seg_load (SEG_DS, (uint16)(x86_op32 ? pop32 () : pop16 ())); break;

    /* INC/DEC r16/r32 */
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47: {
        uint32 cf = x86_cur.eflags & FL_CF;
        if (x86_op32) x86_cur.er[op & 7] = alu32 (0, x86_cur.er[op & 7], 1u);
        else set_r16 (op & 7, alu16 (0, get_r16 (op & 7), 1u));
        x86_cur.eflags = (x86_cur.eflags & ~FL_CF) | cf;
        break;
    }
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
        uint32 cf = x86_cur.eflags & FL_CF;
        if (x86_op32) x86_cur.er[op & 7] = alu32 (5, x86_cur.er[op & 7], 1u);
        else set_r16 (op & 7, alu16 (5, get_r16 (op & 7), 1u));
        x86_cur.eflags = (x86_cur.eflags & ~FL_CF) | cf;
        break;
    }

    /* PUSH/POP r16/r32 */
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57:
        if (x86_op32) push32 (x86_cur.er[op & 7]);
        else push16 (get_r16 (op & 7));
        break;
    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        if (x86_op32) x86_cur.er[op & 7] = pop32 ();
        else set_r16 (op & 7, pop16 ());
        break;
    case 0x8F: { /* POP r/m16/32 */
        modrm = fetch_u8 ();
        if (x86_op32) wr_rm32 (modrm, pop32 (), 0, FALSE);
        else wr_rm16 (modrm, pop16 (), 0, FALSE);
        break;
    }

    /* 80186+ PUSHA/PUSHAD / POPA/POPAD / PUSH imm */
    case 0x60: {
        if (x86_op32) {
            uint32 esp = x86_cur.er[REG_SP];
            push32 (x86_cur.er[REG_AX]); push32 (x86_cur.er[REG_CX]);
            push32 (x86_cur.er[REG_DX]); push32 (x86_cur.er[REG_BX]);
            push32 (esp);                push32 (x86_cur.er[REG_BP]);
            push32 (x86_cur.er[REG_SI]); push32 (x86_cur.er[REG_DI]);
        } else {
            uint16 sp = get_r16 (REG_SP);
            push16 (get_r16 (REG_AX)); push16 (get_r16 (REG_CX));
            push16 (get_r16 (REG_DX)); push16 (get_r16 (REG_BX));
            push16 (sp);               push16 (get_r16 (REG_BP));
            push16 (get_r16 (REG_SI)); push16 (get_r16 (REG_DI));
        }
        break;
    }
    case 0x61:
        if (x86_op32) {
            x86_cur.er[REG_DI] = pop32 (); x86_cur.er[REG_SI] = pop32 ();
            x86_cur.er[REG_BP] = pop32 (); (void)pop32 ();
            x86_cur.er[REG_BX] = pop32 (); x86_cur.er[REG_DX] = pop32 ();
            x86_cur.er[REG_CX] = pop32 (); x86_cur.er[REG_AX] = pop32 ();
        } else {
            set_r16 (REG_DI, pop16 ()); set_r16 (REG_SI, pop16 ());
            set_r16 (REG_BP, pop16 ()); (void)pop16 ();
            set_r16 (REG_BX, pop16 ()); set_r16 (REG_DX, pop16 ());
            set_r16 (REG_CX, pop16 ()); set_r16 (REG_AX, pop16 ());
        }
        break;
    case 0x62: { /* BOUND r16/32, m16&16/m32&32 */
        modrm = fetch_u8 ();
        uint32 addr = ea_calc (modrm, NULL, NULL);
        if (x86_op32) {
            int32 v  = (int32)x86_cur.er[(modrm >> 3) & 7];
            int32 lo = (int32)x86_lin_rd32 (addr);
            int32 hi = (int32)x86_lin_rd32 (addr + 4u);
            if (v < lo || v > hi) x86_exception (5, 0u, FALSE);
        } else {
            int16 v  = (int16)get_r16 ((modrm >> 3) & 7);
            int16 lo = (int16)x86_lin_rd16 (addr);
            int16 hi = (int16)x86_lin_rd16 (addr + 2u);
            if (v < lo || v > hi) x86_exception (5, 0u, FALSE);
        }
        break;
    }
    case 0x63: { /* ARPL r/m16, r16 (#UD in Real Mode and V86 Mode; Win95 VMM32 V86 hook) */
        if (!(x86_cur.cr0 & CR0_PE) || is_v86 ()) {
            x86_exception (6, 0u, FALSE);
            break;
        }
        modrm = fetch_u8 ();
        uint16 dst = rd_rm16 (modrm, &ea);
        uint16 src = get_r16 ((modrm >> 3) & 7);
        if ((dst & 3u) < (src & 3u)) {
            x86_cur.eflags |= FL_ZF;
            wr_rm16 (modrm, (uint16)((dst & ~3u) | (src & 3u)), ea, TRUE);
        } else {
            x86_cur.eflags &= ~FL_ZF;
        }
        break;
    }
    case 0x68:
        if (x86_op32) push32 (fetch_u32 ());
        else push16 (fetch_u16 ());
        break;
    case 0x69: /* IMUL r16/32, r/m16/32, imm16/32 */
    case 0x6B: { /* IMUL r16/32, r/m16/32, imm8 */
        modrm = fetch_u8 ();
        int reg = (modrm >> 3) & 7;
        if (x86_op32) {
            int32 a = (int32)rd_rm32 (modrm, NULL);
            int32 b = (op == 0x6B) ? (int32)fetch_s8 () : fetch_s32 ();
            t_int64 p = (t_int64)a * (t_int64)b;
            x86_cur.er[reg] = (uint32)(t_uint64)p;
            if ((t_int64)(int32)x86_cur.er[reg] != p) x86_cur.eflags |= (FL_CF | FL_OF);
            else x86_cur.eflags &= ~(FL_CF | FL_OF);
        } else {
            int16 a = (int16)rd_rm16 (modrm, NULL);
            int16 b = (op == 0x6B) ? (int16)fetch_s8 () : fetch_s16 ();
            int32 p = (int32)a * (int32)b;
            set_r16 (reg, (uint16)(uint32)p);
            if ((int32)(int16)(p & 0xFFFF) != p) x86_cur.eflags |= (FL_CF | FL_OF);
            else x86_cur.eflags &= ~(FL_CF | FL_OF);
        }
        break;
    }
    case 0x6A:
        if (x86_op32) push32 ((uint32)(int32)fetch_s8 ());
        else push16 ((uint16)fetch_s8 ());
        break;
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: { /* INSB/INSW/INSD/OUTSB/OUTSW/OUTSD */
        int delta = (x86_cur.eflags & FL_DF) ? -1 : 1;
        int src_si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        uint16 port = get_r16 (REG_DX);
        uint32 iosz = (op == 0x6C || op == 0x6E) ? 1u : (x86_op32 ? 4u : 2u);
        if (!v86_check_io (port, iosz))
            break;
        do {
            uint32 cnt = x86_addr32 ? x86_cur.er[REG_CX] : get_r16 (REG_CX);
            if (x86_rep && cnt == 0)
                break;
            uint32 si = x86_addr32 ? x86_cur.er[REG_SI] : get_r16 (REG_SI);
            uint32 di = x86_addr32 ? x86_cur.er[REG_DI] : get_r16 (REG_DI);
            if (op == 0x6C) {
                x86_lin_wr8 (seg_addr (SEG_ES, di), x86_io_rd8 (port));
                di += (uint32)delta;
            } else if (op == 0x6D) {
                if (x86_op32) { x86_lin_wr32 (seg_addr (SEG_ES, di), x86_io_rd32 (port)); di += (uint32)(delta * 4); }
                else          { x86_lin_wr16 (seg_addr (SEG_ES, di), x86_io_rd16 (port)); di += (uint32)(delta * 2); }
            } else if (op == 0x6E) {
                x86_io_wr8 (port, x86_lin_rd8 (seg_addr (src_si, si)));
                si += (uint32)delta;
            } else {
                if (x86_op32) { x86_io_wr32 (port, x86_lin_rd32 (seg_addr (src_si, si))); si += (uint32)(delta * 4); }
                else          { x86_io_wr16 (port, x86_lin_rd16 (seg_addr (src_si, si))); si += (uint32)(delta * 2); }
            }
            if (op == 0x6C || op == 0x6D) {
                if (x86_addr32) x86_cur.er[REG_DI] = di; else set_r16 (REG_DI, (uint16)di);
            } else {
                if (x86_addr32) x86_cur.er[REG_SI] = si; else set_r16 (REG_SI, (uint16)si);
            }
            if (x86_rep) {
                cnt -= 1u;
                if (x86_addr32) x86_cur.er[REG_CX] = cnt; else set_r16 (REG_CX, (uint16)cnt);
                if (cnt == 0) break;
            }
        } while (x86_rep);
        break;
    }
    case 0xD7: { /* XLATB */
        int si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        uint32 off = x86_addr32 ? (x86_cur.er[REG_BX] + get_r8 (REG_AX))
                                : (uint32)(uint16)(get_r16 (REG_BX) + get_r8 (REG_AX));
        set_r8 (REG_AX, x86_lin_rd8 (seg_addr (si, off)));
        break;
    }
    case 0xD4: { /* AAM */
        uint8 base = fetch_u8 ();
        if (base == 0) { x86_intr (0); break; }
        uint8 al = get_r8 (REG_AX);
        set_r8 (4, (uint8)(al / base));
        set_r8 (REG_AX, (uint8)(al % base));
        set_szp8 (get_r8 (REG_AX));
        break;
    }
    case 0xD5: { /* AAD */
        uint8 base = fetch_u8 ();
        uint8 res = (uint8)(get_r8 (4) * base + get_r8 (REG_AX));
        set_r8 (REG_AX, res);
        set_r8 (4, 0);
        set_szp8 (res);
        break;
    }

    /* Jcc rel8 */
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B:
    case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        int8 disp = fetch_s8 ();
        if (eval_cc (op))
            x86_cur.eip = x86_op32 ? (uint32)((int32)x86_cur.eip + disp)
                                   : (uint16)(x86_cur.eip + disp);
        break;
    }

    /* Group 1 ALU r/m, imm (CMP /7 must not write back to read-only memory) */
    case 0x80:
    case 0x82: {
        modrm = fetch_u8 ();
        int aop = (modrm >> 3) & 7;
        uint8 d = rd_rm8 (modrm, &ea);
        uint8 imm = fetch_u8 ();
        uint8 r = alu8 (aop, d, imm);
        if (aop != 7) wr_rm8 (modrm, r, ea, TRUE);
        break;
    }
    case 0x81: {
        modrm = fetch_u8 ();
        int aop = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 d = rd_rm32 (modrm, &ea);
            uint32 imm = fetch_u32 ();
            uint32 r = alu32 (aop, d, imm);
            if (aop != 7) wr_rm32 (modrm, r, ea, TRUE);
        } else {
            uint16 d = rd_rm16 (modrm, &ea);
            uint16 imm = fetch_u16 ();
            uint16 r = alu16 (aop, d, imm);
            if (aop != 7) wr_rm16 (modrm, r, ea, TRUE);
        }
        break;
    }
    case 0x83: {
        modrm = fetch_u8 ();
        int aop = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 d = rd_rm32 (modrm, &ea);
            uint32 imm = (uint32)(int32)fetch_s8 ();
            uint32 r = alu32 (aop, d, imm);
            if (aop != 7) wr_rm32 (modrm, r, ea, TRUE);
        } else {
            uint16 d = rd_rm16 (modrm, &ea);
            uint16 imm = (uint16)fetch_s8 ();
            uint16 r = alu16 (aop, d, imm);
            if (aop != 7) wr_rm16 (modrm, r, ea, TRUE);
        }
        break;
    }

    /* TEST */
    case 0x84: {
        modrm = fetch_u8 ();
        uint8 r = (uint8)(rd_rm8 (modrm, NULL) & get_r8 ((modrm >> 3) & 7));
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 (r);
        break;
    }
    case 0x85: {
        modrm = fetch_u8 ();
        if (x86_op32) {
            uint32 r = rd_rm32 (modrm, NULL) & x86_cur.er[(modrm >> 3) & 7];
            x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp32 (r);
        } else {
            uint16 r = (uint16)(rd_rm16 (modrm, NULL) & get_r16 ((modrm >> 3) & 7));
            x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp16 (r);
        }
        break;
    }
    case 0xA8: {
        uint8 r = (uint8)(get_r8 (REG_AX) & fetch_u8 ());
        x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
        set_szp8 (r);
        break;
    }
    case 0xA9: {
        if (x86_op32) {
            uint32 r = x86_cur.er[REG_AX] & fetch_u32 ();
            x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp32 (r);
        } else {
            uint16 r = (uint16)(get_r16 (REG_AX) & fetch_u16 ());
            x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp16 (r);
        }
        break;
    }

    /* XCHG */
    case 0x86: {
        modrm = fetch_u8 ();
        int reg = (modrm >> 3) & 7;
        uint8 a = rd_rm8 (modrm, &ea);
        uint8 b = get_r8 (reg);
        wr_rm8 (modrm, b, ea, TRUE);
        set_r8 (reg, a);
        break;
    }
    case 0x87: {
        modrm = fetch_u8 ();
        int reg = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 a = rd_rm32 (modrm, &ea);
            uint32 b = x86_cur.er[reg];
            wr_rm32 (modrm, b, ea, TRUE);
            x86_cur.er[reg] = a;
        } else {
            uint16 a = rd_rm16 (modrm, &ea);
            uint16 b = get_r16 (reg);
            wr_rm16 (modrm, b, ea, TRUE);
            set_r16 (reg, a);
        }
        break;
    }
    case 0x90: break; /* NOP */
    case 0x91: case 0x92: case 0x93: case 0x94:
    case 0x95: case 0x96: case 0x97: {
        if (x86_op32) {
            uint32 tmp = x86_cur.er[REG_AX];
            x86_cur.er[REG_AX] = x86_cur.er[op & 7];
            x86_cur.er[op & 7] = tmp;
        } else {
            uint16 tmp = get_r16 (REG_AX);
            set_r16 (REG_AX, get_r16 (op & 7));
            set_r16 (op & 7, tmp);
        }
        break;
    }

    /* MOV */
    case 0x88:
        modrm = fetch_u8 ();
        wr_rm8 (modrm, get_r8 ((modrm >> 3) & 7), 0, FALSE);
        break;
    case 0x89:
        modrm = fetch_u8 ();
        if (x86_op32) wr_rm32 (modrm, x86_cur.er[(modrm >> 3) & 7], 0, FALSE);
        else wr_rm16 (modrm, get_r16 ((modrm >> 3) & 7), 0, FALSE);
        break;
    case 0x8A:
        modrm = fetch_u8 ();
        set_r8 ((modrm >> 3) & 7, rd_rm8 (modrm, NULL));
        break;
    case 0x8B:
        modrm = fetch_u8 ();
        if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = rd_rm32 (modrm, NULL);
        else set_r16 ((modrm >> 3) & 7, rd_rm16 (modrm, NULL));
        break;
    case 0x8C: { /* MOV r/m16/32, Sreg (zero-extends to r32 on P6 when mod==3 && op32) */
        modrm = fetch_u8 ();
        uint16 sval = x86_cur.seg[(modrm >> 3) & 7];
        if ((modrm >> 6) == 3 && x86_op32) x86_cur.er[modrm & 7] = sval;
        else wr_rm16 (modrm, sval, 0, FALSE);
        break;
    }
    case 0x8E: {
        modrm = fetch_u8 ();
        int sreg = (modrm >> 3) & 7;
        if (seg_load (sreg, rd_rm16 (modrm, NULL)) && sreg == SEG_SS)
            x86_irq_shadow = TRUE;
        break;
    }
    case 0x8D: { /* LEA */
        uint16 seg;
        uint32 off;
        modrm = fetch_u8 ();
        (void)ea_calc (modrm, &seg, &off);
        if (x86_op32) x86_cur.er[(modrm >> 3) & 7] = off;
        else set_r16 ((modrm >> 3) & 7, (uint16)off);
        break;
    }
    case 0xA0: {
        uint32 off = x86_addr32 ? fetch_u32 () : fetch_u16 ();
        int si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        set_r8 (REG_AX, x86_lin_rd8 (seg_addr_chk (si, off, 1u)));
        break;
    }
    case 0xA1: {
        uint32 off = x86_addr32 ? fetch_u32 () : fetch_u16 ();
        int si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        if (x86_op32) x86_cur.er[REG_AX] = x86_lin_rd32 (seg_addr_chk (si, off, 4u));
        else set_r16 (REG_AX, x86_lin_rd16 (seg_addr_chk (si, off, 2u)));
        break;
    }
    case 0xA2: {
        uint32 off = x86_addr32 ? fetch_u32 () : fetch_u16 ();
        int si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        x86_lin_wr8 (seg_addr_chk (si, off, 1u), get_r8 (REG_AX));
        break;
    }
    case 0xA3: {
        uint32 off = x86_addr32 ? fetch_u32 () : fetch_u16 ();
        int si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        if (x86_op32) x86_lin_wr32 (seg_addr_chk (si, off, 4u), x86_cur.er[REG_AX]);
        else x86_lin_wr16 (seg_addr_chk (si, off, 2u), get_r16 (REG_AX));
        break;
    }
    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        set_r8 (op & 7, fetch_u8 ());
        break;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        if (x86_op32) x86_cur.er[op & 7] = fetch_u32 ();
        else set_r16 (op & 7, fetch_u16 ());
        break;
    case 0xC6: {
        modrm = fetch_u8 ();
        if ((modrm >> 6) == 3) {
            set_r8 (modrm & 7, fetch_u8 ());
        } else {
            uint32 dst_ea = ea_calc (modrm, NULL, NULL);
            x86_lin_wr8 (dst_ea, fetch_u8 ());
        }
        break;
    }
    case 0xC7: {
        modrm = fetch_u8 ();
        if ((modrm >> 6) == 3) {
            if (x86_op32) x86_cur.er[modrm & 7] = fetch_u32 ();
            else set_r16 (modrm & 7, fetch_u16 ());
        } else {
            uint32 dst_ea = ea_calc (modrm, NULL, NULL);
            if (x86_op32) x86_lin_wr32 (dst_ea, fetch_u32 ());
            else x86_lin_wr16 (dst_ea, fetch_u16 ());
        }
        break;
    }

    /* CBW/CWDE, CWD/CDQ, PUSHF/POPF */
    case 0x98:
        if (x86_op32) x86_cur.er[REG_AX] = (uint32)(int32)(int16)get_r16 (REG_AX);
        else set_r16 (REG_AX, (uint16)(int8)get_r8 (REG_AX));
        break;
    case 0x99:
        if (x86_op32) x86_cur.er[REG_DX] = (x86_cur.er[REG_AX] & 0x80000000u) ? 0xFFFFFFFFu : 0u;
        else set_r16 (REG_DX, (get_r16 (REG_AX) & 0x8000u) ? 0xFFFFu : 0u);
        break;
    case 0x9C:
        if (is_v86 () && ((x86_cur.eflags >> 12) & 3u) < 3u) {
            x86_exception (13, 0u, TRUE);
            break;
        }
        if (x86_op32) push32 ((x86_cur.eflags & ~(FL_VM | FL_RF)) | 0x00000002u);
        else push16 ((uint16)((x86_cur.eflags & 0x7FD5u) | 0x0002u));
        break;
    case 0x9D: {
        if (is_v86 () && ((x86_cur.eflags >> 12) & 3u) < 3u) {
            x86_exception (13, 0u, TRUE);
            break;
        }
        uint8 cpl = x86_cpl ();
        uint8 iopl = (uint8)((x86_cur.eflags >> 12) & 3u);
        if (x86_op32) {
            uint32 nv = pop32 ();
            uint32 mask = FL_MASK & ~(FL_VM | FL_RF);
            if (cpl > 0) mask &= ~FL_IOPL_MASK;
            if (cpl > iopl) mask &= ~FL_IF;
            x86_cur.eflags = (x86_cur.eflags & ~mask) | (nv & mask) | 0x02u;
        } else {
            uint16 nv = pop16 ();
            uint32 mask = 0x7FD5u;
            if (cpl > 0) mask &= ~FL_IOPL_MASK;
            if (cpl > iopl) mask &= ~FL_IF;
            x86_cur.eflags = (x86_cur.eflags & ~mask) | ((uint32)nv & mask) | 0x02u;
        }
        break;
    }
    case 0x9E: x86_cur.eflags = (x86_cur.eflags & 0xFFFFFF00u) | (get_r8 (4) & 0xD5u) | 0x02u; break;
    case 0x9F: set_r8 (4, (uint8)((x86_cur.eflags & 0xD5u) | 0x02u)); break;

    /* String ops (with optional REP and 0x67 32-bit addressing) */
    case 0xA4: case 0xA5: case 0xAA: case 0xAB:
    case 0xAC: case 0xAD: {
        int delta = (x86_cur.eflags & FL_DF) ? -1 : 1;
        int src_si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        do {
            uint32 cnt = x86_addr32 ? x86_cur.er[REG_CX] : get_r16 (REG_CX);
            if (x86_rep && cnt == 0)
                break;
            uint32 si = x86_addr32 ? x86_cur.er[REG_SI] : get_r16 (REG_SI);
            uint32 di = x86_addr32 ? x86_cur.er[REG_DI] : get_r16 (REG_DI);
            if (op == 0xA4) {
                x86_lin_wr8 (seg_addr (SEG_ES, di), x86_lin_rd8 (seg_addr (src_si, si)));
                si += (uint32)delta;
                di += (uint32)delta;
            } else if (op == 0xA5) {
                if (x86_op32) {
                    x86_lin_wr32 (seg_addr (SEG_ES, di), x86_lin_rd32 (seg_addr (src_si, si)));
                    si += (uint32)(delta * 4);
                    di += (uint32)(delta * 4);
                } else {
                    x86_lin_wr16 (seg_addr (SEG_ES, di), x86_lin_rd16 (seg_addr (src_si, si)));
                    si += (uint32)(delta * 2);
                    di += (uint32)(delta * 2);
                }
            } else if (op == 0xAA) {
                x86_lin_wr8 (seg_addr (SEG_ES, di), get_r8 (REG_AX));
                di += (uint32)delta;
            } else if (op == 0xAB) {
                if (x86_op32) {
                    x86_lin_wr32 (seg_addr (SEG_ES, di), x86_cur.er[REG_AX]);
                    di += (uint32)(delta * 4);
                } else {
                    x86_lin_wr16 (seg_addr (SEG_ES, di), get_r16 (REG_AX));
                    di += (uint32)(delta * 2);
                }
            } else if (op == 0xAC) {
                set_r8 (REG_AX, x86_lin_rd8 (seg_addr (src_si, si)));
                si += (uint32)delta;
            } else if (op == 0xAD) {
                if (x86_op32) {
                    x86_cur.er[REG_AX] = x86_lin_rd32 (seg_addr (src_si, si));
                    si += (uint32)(delta * 4);
                } else {
                    set_r16 (REG_AX, x86_lin_rd16 (seg_addr (src_si, si)));
                    si += (uint32)(delta * 2);
                }
            }
            if (op == 0xA4 || op == 0xA5 || op == 0xAC || op == 0xAD) {
                if (x86_addr32) x86_cur.er[REG_SI] = si; else set_r16 (REG_SI, (uint16)si);
            }
            if (op == 0xA4 || op == 0xA5 || op == 0xAA || op == 0xAB) {
                if (x86_addr32) x86_cur.er[REG_DI] = di; else set_r16 (REG_DI, (uint16)di);
            }
            if (x86_rep) {
                cnt -= 1u;
                if (x86_addr32) x86_cur.er[REG_CX] = cnt; else set_r16 (REG_CX, (uint16)cnt);
                if (cnt == 0) break;
            }
        } while (x86_rep);
        break;
    }

    /* CMPSB/CMPSW/CMPSD/SCASB/SCASW/SCASD (with optional REPE/REPNE and 0x67) */
    case 0xA6: case 0xA7: case 0xAE: case 0xAF: {
        int delta = (x86_cur.eflags & FL_DF) ? -1 : 1;
        int src_si = (x86_seg_ovr >= 0) ? x86_seg_ovr : SEG_DS;
        do {
            uint32 cnt = x86_addr32 ? x86_cur.er[REG_CX] : get_r16 (REG_CX);
            if (x86_rep && cnt == 0)
                break;
            uint32 si = x86_addr32 ? x86_cur.er[REG_SI] : get_r16 (REG_SI);
            uint32 di = x86_addr32 ? x86_cur.er[REG_DI] : get_r16 (REG_DI);
            if (op == 0xA6) {
                uint8 a = x86_lin_rd8 (seg_addr (src_si, si));
                uint8 b = x86_lin_rd8 (seg_addr (SEG_ES, di));
                (void)alu8 (7, a, b);
                si += (uint32)delta;
                di += (uint32)delta;
            } else if (op == 0xA7) {
                if (x86_op32) {
                    uint32 a = x86_lin_rd32 (seg_addr (src_si, si));
                    uint32 b = x86_lin_rd32 (seg_addr (SEG_ES, di));
                    (void)alu32 (7, a, b);
                    si += (uint32)(delta * 4);
                    di += (uint32)(delta * 4);
                } else {
                    uint16 a = x86_lin_rd16 (seg_addr (src_si, si));
                    uint16 b = x86_lin_rd16 (seg_addr (SEG_ES, di));
                    (void)alu16 (7, a, b);
                    si += (uint32)(delta * 2);
                    di += (uint32)(delta * 2);
                }
            } else if (op == 0xAE) {
                uint8 b = x86_lin_rd8 (seg_addr (SEG_ES, di));
                (void)alu8 (7, get_r8 (REG_AX), b);
                di += (uint32)delta;
            } else {
                if (x86_op32) {
                    uint32 b = x86_lin_rd32 (seg_addr (SEG_ES, di));
                    (void)alu32 (7, x86_cur.er[REG_AX], b);
                    di += (uint32)(delta * 4);
                } else {
                    uint16 b = x86_lin_rd16 (seg_addr (SEG_ES, di));
                    (void)alu16 (7, get_r16 (REG_AX), b);
                    di += (uint32)(delta * 2);
                }
            }
            if (op == 0xA6 || op == 0xA7) {
                if (x86_addr32) x86_cur.er[REG_SI] = si; else set_r16 (REG_SI, (uint16)si);
            }
            if (x86_addr32) x86_cur.er[REG_DI] = di; else set_r16 (REG_DI, (uint16)di);
            if (x86_rep) {
                cnt -= 1u;
                if (x86_addr32) x86_cur.er[REG_CX] = cnt; else set_r16 (REG_CX, (uint16)cnt);
                if (x86_rep == 1 && !(x86_cur.eflags & FL_ZF)) break; /* REPE */
                if (x86_rep == 2 &&  (x86_cur.eflags & FL_ZF)) break; /* REPNE */
                if (cnt == 0) break;
            }
        } while (x86_rep);
        break;
    }

    /* LES / LDS */
    /* LES / LDS (load segment first so #NP leaves destination register untouched) */
    case 0xC4:
    case 0xC5: {
        modrm = fetch_u8 ();
        uint32 addr = ea_calc (modrm, NULL, NULL);
        int sidx = (op == 0xC4) ? SEG_ES : SEG_DS;
        if (x86_op32) {
            uint32 off = x86_lin_rd32 (addr);
            uint16 sel = x86_lin_rd16 (addr + 4u);
            if (seg_load (sidx, sel))
                x86_cur.er[(modrm >> 3) & 7] = off;
        } else {
            uint16 off = x86_lin_rd16 (addr);
            uint16 sel = x86_lin_rd16 (addr + 2u);
            if (seg_load (sidx, sel))
                set_r16 ((modrm >> 3) & 7, off);
        }
        break;
    }

    /* Shift/rotate groups */
    case 0xC0: case 0xD0: case 0xD2: {
        modrm = fetch_u8 ();
        uint8 v = rd_rm8 (modrm, &ea);
        uint8 cnt = (op == 0xD0) ? 1u : (op == 0xD2) ? get_r8 (REG_CX) : fetch_u8 ();
        wr_rm8 (modrm, shift8 ((modrm >> 3) & 7, v, cnt), ea, TRUE);
        break;
    }
    case 0xC1: case 0xD1: case 0xD3: {
        modrm = fetch_u8 ();
        if (x86_op32) {
            uint32 v = rd_rm32 (modrm, &ea);
            uint8 cnt = (op == 0xD1) ? 1u : (op == 0xD3) ? get_r8 (REG_CX) : fetch_u8 ();
            wr_rm32 (modrm, shift32 ((modrm >> 3) & 7, v, cnt), ea, TRUE);
        } else {
            uint16 v = rd_rm16 (modrm, &ea);
            uint8 cnt = (op == 0xD1) ? 1u : (op == 0xD3) ? get_r8 (REG_CX) : fetch_u8 ();
            wr_rm16 (modrm, shift16 ((modrm >> 3) & 7, v, cnt), ea, TRUE);
        }
        break;
    }

    /* CALL / RET / JMP / IRET / INT */
    case 0xC2: {
        uint16 n = fetch_u16 ();
        x86_cur.eip = x86_op32 ? pop32 () : pop16 ();
        if (x86_cur.segc[SEG_SS].db32) x86_cur.er[REG_SP] += n;
        else set_r16 (REG_SP, (uint16)(get_r16 (REG_SP) + n));
        break;
    }
    case 0xC3: x86_cur.eip = x86_op32 ? pop32 () : pop16 (); break;
    case 0xC8: { /* ENTER imm16, imm8 */
        uint16 alloc = fetch_u16 ();
        uint8 level = fetch_u8 () & 31u;
        if (x86_op32) {
            push32 (x86_cur.er[REG_BP]);
            uint32 frame = x86_cur.er[REG_SP];
            if (level > 0) {
                for (uint8 i = 1; i < level; i++) {
                    x86_cur.er[REG_BP] -= 4u;
                    push32 (x86_lin_rd32 (seg_addr (SEG_SS, x86_cur.er[REG_BP])));
                }
                push32 (frame);
            }
            x86_cur.er[REG_BP] = frame;
            x86_cur.er[REG_SP] -= alloc;
        } else {
            push16 (get_r16 (REG_BP));
            uint16 frame = get_r16 (REG_SP);
            if (level > 0) {
                for (uint8 i = 1; i < level; i++) {
                    set_r16 (REG_BP, (uint16)(get_r16 (REG_BP) - 2u));
                    push16 (x86_lin_rd16 (seg_addr (SEG_SS, get_r16 (REG_BP))));
                }
                push16 (frame);
            }
            set_r16 (REG_BP, frame);
            set_r16 (REG_SP, (uint16)(get_r16 (REG_SP) - alloc));
        }
        break;
    }
    case 0xC9: /* LEAVE */
        if (x86_op32) {
            x86_cur.er[REG_SP] = x86_cur.er[REG_BP];
            x86_cur.er[REG_BP] = pop32 ();
        } else {
            set_r16 (REG_SP, get_r16 (REG_BP));
            set_r16 (REG_BP, pop16 ());
        }
        break;
    case 0xCA: x86_ret_far (fetch_u16 ()); break;
    case 0xCB: x86_ret_far (0); break;
    case 0xCC: x86_intr_ex (3, 0u, FALSE, TRUE); break;
    case 0xCD: {
        uint8 vec = fetch_u8 ();
        if (is_v86 () && ((x86_cur.eflags >> 12) & 3u) < 3u) {
            x86_exception (13, 0u, TRUE);
            break;
        }
        x86_intr_ex (vec, 0u, FALSE, TRUE);
        break;
    }
    case 0xCE: /* INTO */
        if (x86_cur.eflags & FL_OF)
            x86_intr_ex (4, 0u, FALSE, TRUE);
        break;
    case 0xCF: {
        if (is_v86 ()) {
            if (((x86_cur.eflags >> 12) & 3u) < 3u) {
                x86_exception (13, 0u, TRUE);
                break;
            }
            uint32 new_eip = x86_op32 ? pop32 () : pop16 ();
            uint16 new_cs  = (uint16)(x86_op32 ? pop32 () : pop16 ());
            uint32 new_fl  = x86_op32 ? pop32 () : pop16 ();
            uint32 mask = 0x4FD5u; /* Preserve VM and IOPL in V86 IRET */
            x86_cur.eflags = (x86_cur.eflags & ~mask) | (new_fl & mask) | 0x02u;
            seg_load_raw (SEG_CS, new_cs);
            x86_cur.eip = new_eip & 0xFFFFu;
            break;
        }
        uint8 old_cpl  = x86_cpl ();
        uint8 old_iopl = (uint8)((x86_cur.eflags >> 12) & 3u);
        uint16 new_cs;
        uint32 new_eip, new_fl;
        if (x86_op32) {
            new_eip = pop32 ();
            new_cs  = (uint16)pop32 ();
            new_fl  = (pop32 () & FL_MASK) | 0x02u;
        } else {
            new_eip = pop16 ();
            new_cs  = pop16 ();
            new_fl  = (x86_cur.eflags & 0xFFFF0000u) | (pop16 () & 0x7FD5u) | 0x02u;
        }
        if ((x86_cur.cr0 & CR0_PE) && x86_op32 && old_cpl == 0 && (new_fl & FL_VM)) {
            /* 32-bit Ring 0 IRETD into Virtual-8086 Mode (Intel SDM Vol. 3 §20.2.5) */
            uint32 new_esp = pop32 ();
            uint16 new_ss  = (uint16)pop32 ();
            uint16 new_es  = (uint16)pop32 ();
            uint16 new_ds  = (uint16)pop32 ();
            uint16 new_fs  = (uint16)pop32 ();
            uint16 new_gs  = (uint16)pop32 ();
            x86_cur.eflags = new_fl;
            seg_load_raw (SEG_CS, new_cs);
            seg_load_raw (SEG_SS, new_ss);
            seg_load_raw (SEG_ES, new_es);
            seg_load_raw (SEG_DS, new_ds);
            seg_load_raw (SEG_FS, new_fs);
            seg_load_raw (SEG_GS, new_gs);
            x86_cur.er[REG_SP] = new_esp;
            x86_cur.eip = new_eip & 0xFFFFu;
            break;
        }
        if (x86_cur.cr0 & CR0_PE) {
            uint32 lo = 0, hi = 0;
            if ((new_cs & 0xFFFCu) == 0 || !desc_read (new_cs, &lo, &hi)) {
                x86_exception (13, (uint32)(new_cs & 0xFFFCu), TRUE);
                break;
            }
            if (!(((hi >> 8) & 0x80u))) {
                x86_exception (11, (uint32)(new_cs & 0xFFFCu), TRUE);
                break;
            }
            if ((new_cs & 3u) > old_cpl) {
                uint8 new_cpl = (uint8)(new_cs & 3u);
                uint32 new_sp = x86_op32 ? pop32 () : pop16 ();
                uint16 new_ss = (uint16)(x86_op32 ? pop32 () : pop16 ());
                if (!seg_load (SEG_SS, new_ss))
                    break;
                if (x86_op32 || x86_cur.segc[SEG_SS].db32) x86_cur.er[REG_SP] = new_sp;
                else set_r16 (REG_SP, (uint16)new_sp);
                /* Intel SDM Vol. 2A IRET: clear data segments with DPL < new_cpl */
                static const int dregs[4] = { SEG_ES, SEG_DS, SEG_FS, SEG_GS };
                for (int k = 0; k < 4; k++) {
                    int s = dregs[k];
                    uint8 acc = x86_cur.segc[s].access;
                    t_bool conforming = (acc & 0x0Cu) == 0x0Cu;
                    if ((x86_cur.seg[s] & 0xFFFCu) != 0 && !conforming && (((acc >> 5) & 3u) < new_cpl))
                        seg_load_raw (s, 0);
                }
            }
        }
        {
            uint32 fl_mask = x86_op32 ? (FL_MASK & ~FL_VM) : 0x7FD5u;
            if ((x86_cur.cr0 & CR0_PE) && old_cpl > 0u)
                fl_mask &= ~FL_IOPL_MASK;
            if ((x86_cur.cr0 & CR0_PE) && old_cpl > old_iopl)
                fl_mask &= ~FL_IF;
            x86_cur.eflags = (x86_cur.eflags & ~fl_mask) | (new_fl & fl_mask) | 0x02u;
        }
        seg_load_raw (SEG_CS, new_cs);
        x86_cur.eip = new_eip;
        break;
    }
    case 0x9A: {
        uint32 off = x86_op32 ? fetch_u32 () : fetch_u16 ();
        uint16 seg = fetch_u16 ();
        x86_call_far (seg, off);
        break;
    }
    case 0xE8:
        if (x86_op32) { int32 d = fetch_s32 (); push32 (x86_cur.eip); x86_cur.eip = (uint32)((int32)x86_cur.eip + d); }
        else          { int16 d = fetch_s16 (); push16 ((uint16)x86_cur.eip); x86_cur.eip = (uint16)(x86_cur.eip + d); }
        break;
    case 0xE9:
        if (x86_op32) { int32 d = fetch_s32 (); x86_cur.eip = (uint32)((int32)x86_cur.eip + d); }
        else          { int16 d = fetch_s16 (); x86_cur.eip = (uint16)(x86_cur.eip + d); }
        break;
    case 0xEA: {
        uint32 off = x86_op32 ? fetch_u32 () : fetch_u16 ();
        uint16 seg = fetch_u16 ();
        x86_jmp_far (seg, off);
        break;
    }
    case 0xEB: {
        int8 d = fetch_s8 ();
        x86_cur.eip = x86_op32 ? (uint32)((int32)x86_cur.eip + d)
                               : (uint16)(x86_cur.eip + d);
        break;
    }

    /* FWAIT */
    case 0x9B:
        if ((x86_cur.cr0 & (CR0_MP | CR0_TS)) == (CR0_MP | CR0_TS)) {
            x86_exception (7, 0u, FALSE);
            break;
        }
        break;

    /* x87 FPU (0xD8-0xDF) */
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        x86_exec_fpu (op);
        break;

    /* LOOP / JCXZ / JECXZ */
    case 0xE0: case 0xE1: case 0xE2: {
        int8 d = fetch_s8 ();
        uint32 cnt = x86_addr32 ? (x86_cur.er[REG_CX] - 1u) : (uint16)(get_r16 (REG_CX) - 1u);
        if (x86_addr32) x86_cur.er[REG_CX] = cnt; else set_r16 (REG_CX, (uint16)cnt);
        t_bool take = (cnt != 0);
        if (op == 0xE0) take = take && !(x86_cur.eflags & FL_ZF);
        if (op == 0xE1) take = take &&  (x86_cur.eflags & FL_ZF);
        if (take)
            x86_cur.eip = x86_op32 ? (uint32)((int32)x86_cur.eip + d)
                                   : (uint16)(x86_cur.eip + d);
        break;
    }
    case 0xE3: {
        int8 d = fetch_s8 ();
        uint32 cnt = x86_addr32 ? x86_cur.er[REG_CX] : get_r16 (REG_CX);
        if (cnt == 0)
            x86_cur.eip = x86_op32 ? (uint32)((int32)x86_cur.eip + d)
                                   : (uint16)(x86_cur.eip + d);
        break;
    }

    /* IN / OUT (with V86/PM TSS I/O Permission Bitmap check) */
    case 0xE4: { uint16 p = fetch_u8 (); if (v86_check_io (p, 1u)) set_r8 (REG_AX, x86_io_rd8 (p)); break; }
    case 0xE5: { uint16 p = fetch_u8 (); if (v86_check_io (p, x86_op32 ? 4u : 2u)) { if (x86_op32) x86_cur.er[REG_AX] = x86_io_rd32 (p); else set_r16 (REG_AX, x86_io_rd16 (p)); } break; }
    case 0xE6: { uint16 p = fetch_u8 (); if (v86_check_io (p, 1u)) x86_io_wr8 (p, get_r8 (REG_AX)); break; }
    case 0xE7: { uint16 p = fetch_u8 (); if (v86_check_io (p, x86_op32 ? 4u : 2u)) { if (x86_op32) x86_io_wr32 (p, x86_cur.er[REG_AX]); else x86_io_wr16 (p, get_r16 (REG_AX)); } break; }
    case 0xEC: { uint16 p = get_r16 (REG_DX); if (v86_check_io (p, 1u)) set_r8 (REG_AX, x86_io_rd8 (p)); break; }
    case 0xED: { uint16 p = get_r16 (REG_DX); if (v86_check_io (p, x86_op32 ? 4u : 2u)) { if (x86_op32) x86_cur.er[REG_AX] = x86_io_rd32 (p); else set_r16 (REG_AX, x86_io_rd16 (p)); } break; }
    case 0xEE: { uint16 p = get_r16 (REG_DX); if (v86_check_io (p, 1u)) x86_io_wr8 (p, get_r8 (REG_AX)); break; }
    case 0xEF: { uint16 p = get_r16 (REG_DX); if (v86_check_io (p, x86_op32 ? 4u : 2u)) { if (x86_op32) x86_io_wr32 (p, x86_cur.er[REG_AX]); else x86_io_wr16 (p, get_r16 (REG_AX)); } break; }

    /* Flag ops & HLT */
    case 0xF4:
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > 0u) {
            x86_exception (13, 0u, TRUE);
            break;
        }
        x86_cur.halted = TRUE;
        return STOP_HALT;
    case 0xF5: x86_cur.eflags ^= FL_CF; break;
    case 0xF8: x86_cur.eflags &= ~FL_CF; break;
    case 0xF9: x86_cur.eflags |= FL_CF; break;
    case 0xFA:
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > ((x86_cur.eflags >> 12) & 3u)) {
            x86_exception (13, 0u, TRUE);
            break;
        }
        x86_cur.eflags &= ~FL_IF;
        break;
    case 0xFB:
        if ((x86_cur.cr0 & CR0_PE) && x86_cpl () > ((x86_cur.eflags >> 12) & 3u)) {
            x86_exception (13, 0u, TRUE);
            break;
        }
        if (!(x86_cur.eflags & FL_IF))
            x86_irq_shadow = TRUE;
        x86_cur.eflags |= FL_IF;
        break;
    case 0xFC: x86_cur.eflags &= ~FL_DF; break;
    case 0xFD: x86_cur.eflags |= FL_DF; break;

    /* Group 3 (F6/F7) */
    case 0xF6: {
        modrm = fetch_u8 ();
        int sub = (modrm >> 3) & 7;
        uint8 v = rd_rm8 (modrm, &ea);
        switch (sub) {
        case 0: case 1: {
            uint8 r = (uint8)(v & fetch_u8 ());
            x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp8 (r);
            break;
        }
        case 2: wr_rm8 (modrm, (uint8)~v, ea, TRUE); break;
        case 3: wr_rm8 (modrm, alu8 (5, 0, v), ea, TRUE); break;
        case 4: {
            uint16 p = (uint16)((uint16)get_r8 (REG_AX) * v);
            set_r16 (REG_AX, p);
            if (p > 0xFFu) x86_cur.eflags |= (FL_CF | FL_OF); else x86_cur.eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 5: {
            int16 p = (int16)((int16)(int8)get_r8 (REG_AX) * (int16)(int8)v);
            set_r16 (REG_AX, (uint16)p);
            if ((int16)(int8)(p & 0xFF) != p) x86_cur.eflags |= (FL_CF | FL_OF); else x86_cur.eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 6: {
            if (v == 0) { x86_exception (0, 0u, FALSE); break; }
            uint16 num = get_r16 (REG_AX);
            uint16 q = (uint16)(num / v);
            if (q > 0xFFu) { x86_exception (0, 0u, FALSE); break; }
            set_r8 (REG_AX, (uint8)q);
            set_r8 (4, (uint8)(num % v));
            break;
        }
        case 7: {
            int8 dv = (int8)v;
            if (dv == 0) { x86_exception (0, 0u, FALSE); break; }
            int16 num = (int16)get_r16 (REG_AX);
            int32 q = (int32)num / (int32)dv;
            if (q < -128 || q > 127) { x86_exception (0, 0u, FALSE); break; }
            set_r8 (REG_AX, (uint8)(int8)q);
            set_r8 (4, (uint8)(int8)((int32)num % (int32)dv));
            break;
        }
        default: return STOP_INVOP;
        }
        break;
    }
    case 0xF7: {
        modrm = fetch_u8 ();
        int sub = (modrm >> 3) & 7;
        if (x86_op32) {
            uint32 v = rd_rm32 (modrm, &ea);
            switch (sub) {
            case 0: case 1: {
                uint32 r = v & fetch_u32 ();
                x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
                set_szp32 (r);
                break;
            }
            case 2: wr_rm32 (modrm, ~v, ea, TRUE); break;
            case 3: wr_rm32 (modrm, alu32 (5, 0, v), ea, TRUE); break;
            case 4: {
                t_uint64 p = (t_uint64)x86_cur.er[REG_AX] * v;
                x86_cur.er[REG_AX] = (uint32)p;
                x86_cur.er[REG_DX] = (uint32)(p >> 32);
                if (p > 0xFFFFFFFFull) x86_cur.eflags |= (FL_CF | FL_OF); else x86_cur.eflags &= ~(FL_CF | FL_OF);
                break;
            }
            case 5: {
                t_int64 p = (t_int64)(int32)x86_cur.er[REG_AX] * (t_int64)(int32)v;
                x86_cur.er[REG_AX] = (uint32)(t_uint64)p;
                x86_cur.er[REG_DX] = (uint32)((t_uint64)p >> 32);
                if ((t_int64)(int32)x86_cur.er[REG_AX] != p) x86_cur.eflags |= (FL_CF | FL_OF); else x86_cur.eflags &= ~(FL_CF | FL_OF);
                break;
            }
            case 6: {
                if (v == 0) { x86_exception (0, 0u, FALSE); break; }
                t_uint64 num = ((t_uint64)x86_cur.er[REG_DX] << 32) | x86_cur.er[REG_AX];
                t_uint64 q = num / v;
                if (q > 0xFFFFFFFFull) { x86_exception (0, 0u, FALSE); break; }
                x86_cur.er[REG_AX] = (uint32)q;
                x86_cur.er[REG_DX] = (uint32)(num % v);
                break;
            }
            case 7: {
                int32 dv = (int32)v;
                if (dv == 0) { x86_exception (0, 0u, FALSE); break; }
                t_int64 num = (t_int64)(((t_uint64)x86_cur.er[REG_DX] << 32) | x86_cur.er[REG_AX]);
                if (num == (t_int64)0x8000000000000000ll && dv == -1) { x86_exception (0, 0u, FALSE); break; }
                t_int64 q = num / dv;
                if (q < -(t_int64)0x80000000ll || q > (t_int64)0x7FFFFFFFll) { x86_exception (0, 0u, FALSE); break; }
                x86_cur.er[REG_AX] = (uint32)(int32)q;
                x86_cur.er[REG_DX] = (uint32)(int32)(num % dv);
                break;
            }
            default: return STOP_INVOP;
            }
            break;
        }
        uint16 v = rd_rm16 (modrm, &ea);
        switch (sub) {
        case 0: case 1: {
            uint16 r = (uint16)(v & fetch_u16 ());
            x86_cur.eflags &= ~(FL_CF | FL_OF | FL_AF);
            set_szp16 (r);
            break;
        }
        case 2: wr_rm16 (modrm, (uint16)~v, ea, TRUE); break;
        case 3: wr_rm16 (modrm, alu16 (5, 0, v), ea, TRUE); break;
        case 4: {
            uint32 p = (uint32)get_r16 (REG_AX) * v;
            set_r16 (REG_AX, (uint16)p);
            set_r16 (REG_DX, (uint16)(p >> 16));
            if (p > 0xFFFFu) x86_cur.eflags |= (FL_CF | FL_OF); else x86_cur.eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 5: {
            int32 p = (int32)(int16)get_r16 (REG_AX) * (int32)(int16)v;
            set_r16 (REG_AX, (uint16)(uint32)p);
            set_r16 (REG_DX, (uint16)((uint32)p >> 16));
            if ((int32)(int16)(p & 0xFFFF) != p) x86_cur.eflags |= (FL_CF | FL_OF); else x86_cur.eflags &= ~(FL_CF | FL_OF);
            break;
        }
        case 6: {
            if (v == 0) { x86_exception (0, 0u, FALSE); break; }
            uint32 num = ((uint32)get_r16 (REG_DX) << 16) | get_r16 (REG_AX);
            uint32 q = num / v;
            if (q > 0xFFFFu) { x86_exception (0, 0u, FALSE); break; }
            set_r16 (REG_AX, (uint16)q);
            set_r16 (REG_DX, (uint16)(num % v));
            break;
        }
        case 7: {
            int16 dv = (int16)v;
            if (dv == 0) { x86_exception (0, 0u, FALSE); break; }
            int32 num = (int32)(((uint32)get_r16 (REG_DX) << 16) | get_r16 (REG_AX));
            if (num == (int32)0x80000000u && dv == -1) { x86_exception (0, 0u, FALSE); break; }
            int32 q = num / dv;
            if (q < -32768 || q > 32767) { x86_exception (0, 0u, FALSE); break; }
            set_r16 (REG_AX, (uint16)(int16)q);
            set_r16 (REG_DX, (uint16)(int16)(num % dv));
            break;
        }
        default: return STOP_INVOP;
        }
        break;
    }

    /* Group 4/5 (FE/FF) */
    case 0xFE: {
        modrm = fetch_u8 ();
        int sub = (modrm >> 3) & 7;
        if (sub >= 2) {
            /* Intel SDM Vol. 2B: FE /2..7 are undefined (#UD).
             * Win95 VMM32 uses FE 38 / FE 60 in V86 mode as Ring-0 callback traps. */
            x86_exception (6, 0u, FALSE);
            break;
        }
        uint8 v = rd_rm8 (modrm, &ea);
        uint32 cf = x86_cur.eflags & FL_CF;
        if (sub == 0) wr_rm8 (modrm, alu8 (0, v, 1u), ea, TRUE);
        else          wr_rm8 (modrm, alu8 (5, v, 1u), ea, TRUE);
        x86_cur.eflags = (x86_cur.eflags & ~FL_CF) | cf;
        break;
    }
    case 0xFF: {
        modrm = fetch_u8 ();
        int sub = (modrm >> 3) & 7;
        uint32 cf = x86_cur.eflags & FL_CF;
        switch (sub) {
        case 0:
            if (x86_op32) {
                uint32 v = rd_rm32 (modrm, &ea);
                wr_rm32 (modrm, alu32 (0, v, 1u), ea, TRUE);
            } else {
                uint16 v = rd_rm16 (modrm, &ea);
                wr_rm16 (modrm, alu16 (0, v, 1u), ea, TRUE);
            }
            x86_cur.eflags = (x86_cur.eflags & ~FL_CF) | cf;
            break;
        case 1:
            if (x86_op32) {
                uint32 v = rd_rm32 (modrm, &ea);
                wr_rm32 (modrm, alu32 (5, v, 1u), ea, TRUE);
            } else {
                uint16 v = rd_rm16 (modrm, &ea);
                wr_rm16 (modrm, alu16 (5, v, 1u), ea, TRUE);
            }
            x86_cur.eflags = (x86_cur.eflags & ~FL_CF) | cf;
            break;
        case 2:
            if (x86_op32) { uint32 t = rd_rm32 (modrm, NULL); push32 (x86_cur.eip); x86_cur.eip = t; }
            else          { uint16 t = rd_rm16 (modrm, NULL); push16 ((uint16)x86_cur.eip); x86_cur.eip = t; }
            break;
        case 3: { /* CALL FAR m16:16/32 */
            uint32 addr = ea_calc (modrm, NULL, NULL);
            uint32 off = x86_op32 ? x86_lin_rd32 (addr) : x86_lin_rd16 (addr);
            uint16 sel = x86_lin_rd16 (addr + (x86_op32 ? 4u : 2u));
            x86_call_far (sel, off);
            break;
        }
        case 4:
            if (x86_op32) x86_cur.eip = rd_rm32 (modrm, NULL);
            else          x86_cur.eip = rd_rm16 (modrm, NULL);
            break;
        case 5: { /* JMP FAR m16:16/32 */
            uint32 addr = ea_calc (modrm, NULL, NULL);
            uint32 off = x86_op32 ? x86_lin_rd32 (addr) : x86_lin_rd16 (addr);
            uint16 sel = x86_lin_rd16 (addr + (x86_op32 ? 4u : 2u));
            x86_jmp_far (sel, off);
            break;
        }
        case 6:
            if (x86_op32) push32 (rd_rm32 (modrm, NULL));
            else          push16 (rd_rm16 (modrm, NULL));
            break;
        default:
            x86_exception (6, 0u, FALSE);
            break;
        }
        break;
    }

    default:
        return STOP_INVOP;
    }

    return SCPE_OK;
}

/* =========================================================================
 * Dual Pentium Pro SMP: INIT / SIPI IPI delivery
 * ========================================================================= */
void x86_ap_init (uint32 apic_id)
{
    if (apic_id == 0 || apic_id >= x86_sys.ncpus)
        return;
    X86_CPU_CTX *ap = &x86_cpus[apic_id];
    uint32 saved_cpu = x86_cur_cpu;
    memset (ap, 0, sizeof (*ap));
    ap->apic_id = apic_id;
    ap->tlb_rd  = x86_tlbs[apic_id].rd;
    ap->tlb_wr  = x86_tlbs[apic_id].wr;
    memset (&x86_tlbs[apic_id], 0, sizeof (x86_tlbs[apic_id]));
    ap->active  = FALSE;                        /* WAIT-FOR-SIPI */
    ap->seg[SEG_CS] = 0xFFFFu;
    ap->eip = 0x0000u;
    ap->eflags = 0x00000002u | FL_ID;
    ap->er[REG_DX] = PPRO_CPUID_SIG;
    ap->cr0 = 0x60000010u;
    ap->idtr.limit = 0x03FFu;
    ap->msr_apic_base = (t_uint64)X86_LAPIC_BASE | (1u << 11);
    for (int s = 0; s < 6; s++) {
        ap->segc[s].base   = (uint32)ap->seg[s] << 4;
        ap->segc[s].limit  = 0xFFFFu;
        ap->segc[s].access = 0x93u;
        ap->segc[s].db32   = FALSE;
    }
    x86_cur_cpu = apic_id;
    fpu_reset ();
    x86_cur_cpu = saved_cpu;
}

void x86_ap_startup (uint32 apic_id, uint8 sipi_vec)
{
    if (apic_id == 0 || apic_id >= x86_sys.ncpus)
        return;
    X86_CPU_CTX *ap = &x86_cpus[apic_id];
    ap->seg[SEG_CS] = (uint16)((uint16)sipi_vec << 8);
    ap->segc[SEG_CS].base = (uint32)sipi_vec << 12;
    ap->segc[SEG_CS].limit = 0xFFFFu;
    ap->segc[SEG_CS].db32 = FALSE;
    ap->eip = 0x0000u;
    ap->halted = FALSE;
    ap->active = TRUE;
}

void x86_lapic_send_ipi (uint32 icr_lo, uint32 icr_hi)
{
    uint32 deliv = (icr_lo >> 8) & 7u;
    uint32 shorthand = (icr_lo >> 18) & 3u;
    uint32 dst_id = (icr_hi >> 24) & 0xFFu;
    uint8  vec = (uint8)(icr_lo & 0xFFu);

    for (uint32 i = 0; i < x86_sys.ncpus; i++) {
        t_bool match = FALSE;
        if (shorthand == 2)      match = TRUE;              /* all including self */
        else if (shorthand == 3) match = (i != x86_cur_cpu);/* all excluding self */
        else if (shorthand == 1) match = (i == x86_cur_cpu);/* self */
        else                     match = (x86_cpus[i].apic_id == dst_id);

        if (!match || i == 0)
            continue;
        if (deliv == 5) {                                   /* INIT */
            x86_ap_init (i);
        } else if (deliv == 6) {                            /* STARTUP (SIPI) */
            x86_ap_startup (i, vec);
        }
    }
}

t_stat sim_instr (void)
{
    volatile t_stat reason = SCPE_OK;
    volatile uint32 last_steps = 1u;

    if (x86_sys.mem == NULL) {
        reason = x86_chipset_init ();
        if (reason != SCPE_OK)
            return reason;
    }

    /* Hoist setjmp() outside the hot instruction loop so normal execution pays
     * zero per-instruction setjmp/sigmask overhead; #PF/#GP/#UD unwind cleanly
     * via longjmp(x86_fault_jb, 1) and resume at the top of the dispatch loop. */
    if (setjmp (x86_fault_jb) != 0) {
        x86_in_step = FALSE;
        x86_cur.insn_count++;
        x86_cur.tsc++;
        x86_cur_cpu = 0;
        last_steps = 1u;
        reason = SCPE_OK;
    }

    while (reason == SCPE_OK) {
        if (sim_interval <= 0) {
            reason = sim_process_event ();
            if (reason != SCPE_OK)
                break;
        }
        sim_interval -= (int32)last_steps;

        reason = x86_chipset_tick (last_steps);
        if (reason != SCPE_OK)
            break;
        last_steps = 1u;

        if (x86_reset_pending) {
            /* [IBM-PS2] Guest-initiated warm CPU reset (i8042 0x64<-0xFE or port 0x92 bit 0).
             * Scrub guest RAM (BIOS ROM lives in separate x86_sys.rom) like POST memory
             * init so Windows 95 HIMEM.SYS never sees stale VDISK/VMM signatures after Restart. */
            x86_reset_pending = FALSE;
            if (x86_sys.mem && x86_sys.mem_size > 0)
                memset (x86_sys.mem, 0, x86_sys.mem_size);
            x86_cpu_reset (&cpu_dev);
            continue;
        }

        t_bool any_active = FALSE;
        for (uint32 c = 0; c < x86_sys.ncpus; c++) {
            x86_cur_cpu = c;
            if (!x86_cur.active)
                continue;

            /* External 8259 PIC interrupts route to BSP (CPU0) and wake HLT.
             * Honor Intel SDM Vol. 3 §6.8.3 1-instruction shadow after MOV SS,
             * POP SS, and STI so DOS/Win16 stack switches (MOV SS; MOV SP) never
             * take an IRQ with a mismatched SS:SP pair. */
            t_bool had_shadow = FALSE;
            if (c == 0) {
                if (x86_irq_shadow) {
                    x86_irq_shadow = FALSE;
                    had_shadow = TRUE;
                } else if ((x86_cur.eflags & FL_IF) && x86_pic_has_irq ()) {
                    uint8 vec = x86_pic_ack_irq ();
                    if (vec != 0xFFu)
                        x86_intr (vec);
                }
            }

            if (x86_cur.halted) {
                /* HLT with IF=1 waits for the next interrupt instead of stopping SIMH */
                if (x86_cur.eflags & FL_IF)
                    any_active = TRUE;
                continue;
            }
            any_active = TRUE;

            if (sim_brk_summ && sim_brk_test (seg_addr (SEG_CS, x86_cur.eip), SWMASK ('E'))) {
                reason = STOP_IBKPT;
                break;
            }

            if (c == 0 && x86_cur.insn_count > 10u && !(x86_cur.cr0 & CR0_PE) &&
                seg_addr (SEG_CS, x86_cur.eip) == 0xFFFF0u) {
                /* [IBM-AT] Guest warm reboot via real-mode JMP FAR F000:FFF0 / FFFF:0000
                 * (used by Windows 95 Start -> Restart and DOS Ctrl+Alt+Del). Trigger full
                 * platform reset + RAM scrub so HIMEM.SYS does not detect stale VDISK state. */
                x86_request_reset ();
                break;
            }

            if (!sim_brk_summ && x86_jit_enabled && !had_shadow) {
                x86_in_step = TRUE;
                uint32 jn = x86_jit_try_exec (&x86_cur);
                x86_in_step = FALSE;
                if (jn > 0) {
                    x86_cur.insn_count += jn;
                    x86_cur.tsc += jn;
                    if (jn > last_steps)
                        last_steps = jn;
                    continue;
                }
            }

            x86_in_step = TRUE;
            t_stat st = x86_step ();
            x86_in_step = FALSE;
            x86_cur.insn_count++;
            x86_cur.tsc++;
            if (st == STOP_INVOP) {
                uint32 lin = seg_addr (SEG_CS, x86_step_eip);
                fprintf (stderr, "[STOP_INVOP] CS=%04X(base=%08X):EIP=%08X CR0=%08X CR3=%08X bytes=",
                         x86_cur.seg[SEG_CS], x86_cur.segc[SEG_CS].base, x86_step_eip,
                         x86_cur.cr0, x86_cur.cr3);
                for (uint32 k = 0; k < 8u; k++) {
                    uint32 pa = lin + k;
                    if (lin_to_phys (lin + k, FALSE, &pa))
                        fprintf (stderr, "%02X ", x86_phys_rd8 (pa));
                    else
                        fprintf (stderr, "?? ");
                }
                fprintf (stderr, "\n");
            }
            if (st != SCPE_OK && st != STOP_HALT) {
                reason = st;
                break;
            }
        }
        x86_cur_cpu = 0;
        if (!any_active && reason == SCPE_OK) {
            reason = STOP_HALT;
            break;
        }
    }
    return reason;
}

t_stat x86_cpu_reset (DEVICE *dptr)
{
    (void)dptr;
    t_stat r = x86_chipset_init ();
    if (r != SCPE_OK)
        return r;
    x86_irq_shadow = FALSE;
    x86_sup_access = FALSE;
    x86_reset_pending = FALSE;
    memset (x86_cpus, 0, sizeof (x86_cpus));
    x86_tlb_flush_all ();
    for (uint32 i = 0; i < X86_MAX_CPUS; i++) {
        x86_cpus[i].apic_id = i;
        x86_cpus[i].tlb_rd  = x86_tlbs[i].rd;
        x86_cpus[i].tlb_wr  = x86_tlbs[i].wr;
        x86_cpus[i].active = (i == 0);
        x86_cpus[i].seg[SEG_CS] = 0xFFFFu;
        x86_cpus[i].eip = 0x0000u;
        x86_cpus[i].eflags = 0x00000002u | FL_ID; /* CPUID supported */
        x86_cpus[i].er[REG_DX] = PPRO_CPUID_SIG;  /* Reset EDX = 0x00000619 (P6 06/01/09) */
        x86_cpus[i].cr0 = 0x60000010u;            /* ET=1, NW=1, CD=1 (Intel P6 reset) */
        x86_cpus[i].dr[6] = 0xFFFF0FF0u;
        x86_cpus[i].dr[7] = 0x00000400u;
        x86_cpus[i].idtr.limit = 0x03FFu;
        x86_cpus[i].msr_apic_base = (t_uint64)X86_LAPIC_BASE | (1u << 11) | ((i == 0) ? (1u << 8) : 0u);
        for (int s = 0; s < 6; s++) {
            x86_cpus[i].segc[s].base   = (uint32)x86_cpus[i].seg[s] << 4;
            x86_cpus[i].segc[s].limit  = 0xFFFFu;
            x86_cpus[i].segc[s].access = 0x93u;
            x86_cpus[i].segc[s].db32   = FALSE;
        }
        x86_cur_cpu = i;
        fpu_reset ();
    }
    x86_cur_cpu = 0;
    x86_sys.a20_enabled = FALSE;
    x86_jit_flush ();
    x86_chipset_reset ();
    sim_brk_types = sim_brk_dflt = SWMASK ('E');
    return SCPE_OK;
}

t_stat x86_cpu_boot (int32 unitno, DEVICE *dptr)
{
    (void)unitno;
    return x86_cpu_reset (dptr);
}

static UNIT cpu_unit = { UDATA (NULL, UNIT_FIX, X86_MEM_DEFAULT) };

static REG cpu_reg[] = {
    { HRDATA (EAX,    x86_cpus[0].er[REG_AX], 32) },
    { HRDATA (EBX,    x86_cpus[0].er[REG_BX], 32) },
    { HRDATA (ECX,    x86_cpus[0].er[REG_CX], 32) },
    { HRDATA (EDX,    x86_cpus[0].er[REG_DX], 32) },
    { HRDATA (ESP,    x86_cpus[0].er[REG_SP], 32) },
    { HRDATA (EBP,    x86_cpus[0].er[REG_BP], 32) },
    { HRDATA (ESI,    x86_cpus[0].er[REG_SI], 32) },
    { HRDATA (EDI,    x86_cpus[0].er[REG_DI], 32) },
    { HRDATA (CS,     x86_cpus[0].seg[SEG_CS], 16) },
    { HRDATA (DS,     x86_cpus[0].seg[SEG_DS], 16) },
    { HRDATA (ES,     x86_cpus[0].seg[SEG_ES], 16) },
    { HRDATA (SS,     x86_cpus[0].seg[SEG_SS], 16) },
    { HRDATA (FS,     x86_cpus[0].seg[SEG_FS], 16) },
    { HRDATA (GS,     x86_cpus[0].seg[SEG_GS], 16) },
    { HRDATA (EIP,    x86_cpus[0].eip, 32) },
    { HRDATA (CSBASE, x86_cpus[0].segc[SEG_CS].base, 32) },
    { HRDATA (EFLAGS, x86_cpus[0].eflags, 32) },
    { HRDATA (CR0,    x86_cpus[0].cr0, 32) },
    { HRDATA (CR2,    x86_cpus[0].cr2, 32) },
    { HRDATA (CR3,    x86_cpus[0].cr3, 32) },
    { HRDATA (CR4,    x86_cpus[0].cr4, 32) },
    { HRDATA (APICID, x86_cpus[0].apic_id, 32) },
    { HRDATA (NCPUS,  x86_sys.ncpus, 32) },
    { HRDATA (FCW,    x86_cpus[0].fpu.fcw, 16) },
    { HRDATA (FSW,    x86_cpus[0].fpu.fsw, 16) },
    { HRDATA (FTW,    x86_cpus[0].fpu.ftw, 16) },
    { HRDATA (AP1_ACT, x86_cpus[1].active, 1) },
    { HRDATA (AP1_EAX, x86_cpus[1].er[REG_AX], 32) },
    { HRDATA (AP1_EBX, x86_cpus[1].er[REG_BX], 32) },
    { HRDATA (AP1_CS,  x86_cpus[1].seg[SEG_CS], 16) },
    { HRDATA (AP1_EIP, x86_cpus[1].eip, 32) },
    { NULL }
};

REG *sim_PC = &cpu_reg[14];     /* EIP */

static t_stat cpu_ex (t_value *vptr, t_addr addr, UNIT *uptr, int32 sw)
{
    (void)uptr;
    (void)sw;
    *vptr = x86_phys_rd8 ((uint32)addr);
    return SCPE_OK;
}

static t_stat cpu_dep (t_value val, t_addr addr, UNIT *uptr, int32 sw)
{
    (void)uptr;
    (void)sw;
    x86_phys_wr8 ((uint32)addr, (uint8)val);
    return SCPE_OK;
}

static MTAB cpu_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, "JIT",   "JIT",   &x86_jit_set, &x86_jit_show, NULL, "Enable ARM64 basic-block JIT" },
    { MTAB_XTD | MTAB_VDV, 0, NULL,    "NOJIT", &x86_jit_set, NULL,          NULL, "Disable ARM64 basic-block JIT" },
    { 0 }
};

DEVICE cpu_dev = {
    "CPU", &cpu_unit, cpu_reg, cpu_mod,
    1, 16, 32, 1, 16, 8,
    &cpu_ex, &cpu_dep, &x86_cpu_reset,
    &x86_cpu_boot, NULL, NULL,
    NULL, 0
};
