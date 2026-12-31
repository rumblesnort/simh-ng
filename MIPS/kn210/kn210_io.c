/* kn210_io.c: DECsystem 5400 (KN210 / MIPSfair) & 5500 (KN220 / MIPSfair-2) I/O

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
     [KN210SYS]  DECsystem 5400 (KN210 / MIPSfair) Q-bus System Manual
     [KN220SYS]  DECsystem 5500 (KN220 / MIPSfair-2) Q-bus System Manual
     [CQBIC]     DEC CQBIC (CVAX Q22-bus Interface Chip) Technical Manual
     [CVAXSSC]   DEC CVAX System Support Chip (DC339) User's Guide
     [UQSSP]     DEC UQSSP / MSCP Storage Architecture Reference Manual
     [AM7990]    AMD Am7990 LANCE Data Sheet
*/

#include "kn05/kn05_defs.h"
#include "mips_banner.h"
#include "kn210/kn210_qbus_defs.h"
#include <stdlib.h>

extern UNIT cpu_unit;
extern uint32 mips_ssc_read(uint32 offset);
extern void mips_ssc_write(uint32 offset, uint32 data);
extern uint32 mips_iccs_read(void);
extern void mips_iccs_write(uint32 data);
extern t_stat rq_rd(int32 *data, int32 PA, int32 access);
extern t_stat rq_wr(int32 data, int32 PA, int32 access);
extern int32 rq_inta(void);
extern DIB rq_dib;
extern DEVICE rq_dev;

extern t_stat tq_rd(int32 *data, int32 PA, int32 access);
extern t_stat tq_wr(int32 data, int32 PA, int32 access);
extern int32 tq_inta(void);
extern DIB tq_dib;
extern DEVICE tq_dev;

extern t_stat xq_rd(int32 *data, int32 PA, int32 access);
extern t_stat xq_wr(int32 data, int32 PA, int32 access);
extern int32 xq_int(void);
extern DIB xqa_dib;
extern DIB xqb_dib;
extern DEVICE xq_dev;
extern DEVICE xqb_dev;

extern DEVICE vh_dev;

int32 tmxr_poll = 16000;
int32 tmr_poll = 10000;
int32 clk_tps = 100;
int32 fault_PC = 0;
uint32 cpu_idle_mask = 0;
uint32 kn210_qbus_int_req = 0;

#define KN210_ROM_SIZE      (256u * 1024u)
#define KN210_LANCE_SIZE    (256u * 1024u)

#define KN210_IRQ_CLK       0x01u   /* SCB 0x0C0 */
#define KN210_IRQ_RX        0x02u   /* SCB 0x0F8 */
#define KN210_IRQ_TX        0x04u   /* SCB 0x0FC */

static uint8 *kn210_ram = NULL;
static t_addr kn210_ram_size = 0;
static uint8 kn210_rom[KN210_ROM_SIZE];
static uint8 kn210_lance_sram[KN210_LANCE_SIZE];

/* CQBIC registers */
static uint32 cqbic_scr = 0x00000000u;
static uint32 cqbic_dser = 0;
static uint32 cqbic_mear = 0;
static uint32 cqbic_sear = 0;
static uint32 cqbic_mbr = 0;        /* Q-bus Map Base Register (PA of 32KB map) */
static uint16 cqbic_ipcr = 0;

/* Interrupt state */
static uint32 kn210_ipl16_pending = 0;
static t_bool kn210_ln_pending = FALSE;

static const uint8 esar_mac[6] = { 0x08, 0x00, 0x2B, 0x54, 0x00, 0x01 };

static t_stat rom_reset(DEVICE *dptr);
static t_stat kn210_reset(DEVICE *dptr);

static UNIT rom_unit = { UDATA(NULL, UNIT_FIX, KN210_ROM_SIZE) };
static UNIT kn210_unit = { UDATA(NULL, 0, 0) };

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "KN210 256KB Clean-Room REX Firmware ROM, PA 0x1FC00000";
}

static MTAB rom_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "KN210 256KB Clean-Room REX Firmware ROM, PA 0x1FC00000", NULL, NULL, NULL, NULL, "Display ROM window" },
    { 0 }
};

static const char *kn210_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC KN210/KN220 CQBIC Q22-bus Bridge (PA 0x10080000), Q-bus I/O (0x10000000), Vector IACK (0x16000050)";
}

static MTAB kn210_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "DEC KN210/KN220 CQBIC Q22-bus Bridge & Interrupt Controller", NULL, NULL, NULL, NULL, "Display KN210 configuration" },
    { 0 }
};

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 18, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

DEVICE kn210_dev = {
    "KN210", &kn210_unit, NULL, kn210_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &kn210_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &kn210_description
};

static void ensure_ram(void)
{
    if (kn210_ram == NULL || kn210_ram_size != cpu_unit.capac) {
        free(kn210_ram);
        kn210_ram_size = cpu_unit.capac;
        kn210_ram = (uint8 *)calloc(1, (size_t)kn210_ram_size);
        mips_board_ram_set(kn210_ram, 0ULL, kn210_ram_size);
    }
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    ensure_ram();
    return SCPE_OK;
}

static void kn210_update_irqs(void)
{
    if (kn210_ln_pending || (kn210_qbus_int_req & (INT_XQ | INT_VHRX | INT_VHTX)))
        mips_irq_set(0, CAUSE_IP2);
    else
        mips_irq_clr(0, CAUSE_IP2);

    if (kn210_qbus_int_req & (INT_RQ | INT_TQ))
        mips_irq_set(0, CAUSE_IP3);
    else
        mips_irq_clr(0, CAUSE_IP3);

    if (kn210_ipl16_pending != 0)
        mips_irq_set(0, CAUSE_IP4);
    else
        mips_irq_clr(0, CAUSE_IP4);
}

static void kn210_assign_qbus_dibs(void)
{
    rq_dib.ba = 0x10001468u;    /* Q-bus 0172150 */
    tq_dib.ba = 0x10001940u;    /* Q-bus 0174500 */
    xqa_dib.ba = 0x10001920u;   /* Q-bus 0174440 */
    xqb_dib.ba = 0x10001930u;   /* Q-bus 0174460 */
    {
        DIB *vhd = (DIB *)vh_dev.ctxt;
        if (vhd != NULL) {
            vhd->ba = 0x10000120u;    /* Q-bus 0160440 */
            if (vhd->vec == 0)
                vhd->vec = 0300;
        }
    }
}

t_stat auto_config(const char *name, int32 num)
{
    (void)name;
    (void)num;
    kn210_assign_qbus_dibs();
    return SCPE_OK;
}

static t_stat kn210_reset(DEVICE *dptr)
{
    (void)dptr;
    cqbic_scr = 0;
    cqbic_dser = 0;
    cqbic_mear = 0;
    cqbic_sear = 0;
    cqbic_mbr = 0;
    cqbic_ipcr = 0;
    kn210_ipl16_pending = 0;
    kn210_qbus_int_req = 0;
    kn210_ln_pending = FALSE;
    kn210_assign_qbus_dibs();
    kn210_update_irqs();
    return SCPE_OK;
}

uint32 kn210_oldpc(void)
{
    return (uint32)CPU->pc;
}

void kn210_ipl16_set(uint32 bit)
{
    kn210_ipl16_pending |= bit;
    kn210_update_irqs();
}

void kn210_ipl16_clr(uint32 bit)
{
    kn210_ipl16_pending &= ~bit;
    kn210_update_irqs();
}

void kn210_qbus_set_int(uint32 mask)
{
    kn210_qbus_int_req |= mask;
    kn210_update_irqs();
}

void kn210_qbus_clr_int(uint32 mask)
{
    kn210_qbus_int_req &= ~mask;
    kn210_update_irqs();
}

void ioasic_irq_set(uint32 bit)
{
    if (bit & IO_INR_LANCE) {
        kn210_ln_pending = TRUE;
        kn210_update_irqs();
    }
}

void ioasic_irq_clr(uint32 bit)
{
    if (bit & IO_INR_LANCE) {
        kn210_ln_pending = FALSE;
        kn210_update_irqs();
    }
}

/* CQBIC Q-bus 22-bit DMA translation into MIPS physical RAM */
static t_bool cqbic_translate(uint32 qba, uint32 *pa_out)
{
    ensure_ram();
    qba &= 0x3FFFFFu;
    if ((cqbic_mbr & 0x1FFF8000u) == 0u) {
        /* Firmware / unmapped mode: direct identity map into low 4MB RAM */
        if (qba < kn210_ram_size) {
            *pa_out = qba;
            return TRUE;
        }
        return FALSE;
    }
    {
        uint32 vpn = (qba >> 9) & 0x1FFFu;
        uint32 map_pa = (cqbic_mbr & 0x1FFF8000u) + (vpn << 2);
        uint32 pte = 0;
        if (map_pa + 4u > kn210_ram_size)
            return FALSE;
        memcpy(&pte, kn210_ram + map_pa, 4);
        if ((pte & 0x80000000u) == 0u)
            return FALSE;
        *pa_out = ((pte & 0x001FFFFFu) << 9) | (qba & 0x1FFu);
        return (*pa_out < kn210_ram_size);
    }
}

uint32 kn210_readl(uint32 pa)
{
    uint32 v = 0;
    ensure_ram();
    pa &= 0x1FFFFFFFu;
    if ((t_addr)pa + 4u <= kn210_ram_size)
        memcpy(&v, kn210_ram + pa, 4);
    return v;
}

/* Bulk 512-byte CQBIC page-chunk DMA with 1 SMC invalidation per contiguous page */
int32 Map_ReadB(uint32 ba, int32 bc, uint8 *buf)
{
    int32 off = 0;
    while (off < bc) {
        uint32 qba = ba + (uint32)off;
        uint32 pa = 0;
        uint32 page_rem = 0x200u - (qba & 0x1FFu);
        uint32 chunk = (uint32)(bc - off);
        if (chunk > page_rem)
            chunk = page_rem;
        if (!cqbic_translate(qba, &pa) || (t_addr)pa + (t_addr)chunk > kn210_ram_size)
            return bc - off;
        memcpy(buf + off, kn210_ram + pa, chunk);
        off += (int32)chunk;
    }
    return 0;
}

int32 Map_ReadW(uint32 ba, int32 bc, uint16 *buf)
{
    return Map_ReadB(ba, bc, (uint8 *)buf);
}

int32 Map_WriteB(uint32 ba, int32 bc, const uint8 *buf)
{
    int32 off = 0;
    while (off < bc) {
        uint32 qba = ba + (uint32)off;
        uint32 pa = 0;
        uint32 page_rem = 0x200u - (qba & 0x1FFu);
        uint32 chunk = (uint32)(bc - off);
        if (chunk > page_rem)
            chunk = page_rem;
        if (!cqbic_translate(qba, &pa) || (t_addr)pa + (t_addr)chunk > kn210_ram_size)
            return bc - off;
        memcpy(kn210_ram + pa, buf + off, chunk);
        mips_ifetch_invalidate_phys(pa, chunk);
        off += (int32)chunk;
    }
    return 0;
}

int32 Map_WriteW(uint32 ba, int32 bc, const uint16 *buf)
{
    return Map_WriteB(ba, bc, (const uint8 *)buf);
}

/* Minimal DIB address/vector modifier helpers for pdp11_rq.c */
t_stat set_addr(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)cptr; (void)desc;
    return SCPE_NOFNC;
}

t_stat show_addr(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    const DIB *dptr = (const DIB *)desc;
    (void)val;
    if (dptr == NULL && uptr != NULL) {
        DEVICE *dev = find_dev_from_unit(uptr);
        if (dev != NULL)
            dptr = (const DIB *)dev->ctxt;
    }
    if (dptr != NULL) {
        uint32 qoff = dptr->ba & 0x1FFFu;
        const char *tag = (qoff == 0x1468u) ? "M7555 RQDX3 S/N AB19021104" :
                          (qoff == 0x1940u) ? "M7546 TQK50 S/N AB19024812" :
                          (qoff == 0x1920u || qoff == 0x1930u) ? "M7516 DELQA S/N AB19030519" :
                          (qoff == 0x0120u) ? "M3104 DHQ11 S/N AB19037701" : "Q-bus";
        fprintf(st, "address=%08X-%08X (Q-bus %06o, %s)",
                dptr->ba, dptr->ba + dptr->lnt - 1u,
                (unsigned)(0160000u + qoff), tag);
    }
    return SCPE_OK;
}

t_stat set_addr_flt(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)cptr; (void)desc;
    return SCPE_OK;
}

t_stat show_vec(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    const DIB *dptr = (const DIB *)desc;
    (void)val;
    if (dptr == NULL && uptr != NULL) {
        DEVICE *dev = find_dev_from_unit(uptr);
        if (dev != NULL)
            dptr = (const DIB *)dev->ctxt;
    }
    fprintf(st, "vector=%03o", (unsigned)((dptr && dptr->vec) ? dptr->vec : 0));
    return SCPE_OK;
}

t_stat set_vec(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)cptr; (void)desc;
    return SCPE_NOFNC;
}

/* [KN210SYS] KN210 onboard LANCE buffer RAM (PA 0x10100000..0x1013FFFF) is
   contiguous linear memory (no KN01 GAP2 stride); LANCE DMA addresses map
   into the 256KB window via (laddr & 0x3FFFF). */
void kn01_lance_sram_read(uint32 laddr, uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++)
        buf[i] = kn210_lance_sram[(laddr + i) & (KN210_LANCE_SIZE - 1u)];
}

void kn01_lance_sram_write(uint32 laddr, const uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++)
        kn210_lance_sram[(laddr + i) & (KN210_LANCE_SIZE - 1u)] = buf[i];
}

t_bool ioasic_scc1_rx_dma_put(uint8 ch) { (void)ch; return FALSE; }
t_uint64 ioasic_lance_dmaptr_pa(void) { return 0; }
void kn05_ram_read_bytes(t_uint64 pa, uint8 *buf, uint32 len) { (void)pa; memset(buf, 0, len); }
void kn05_ram_write_bytes(t_uint64 pa, const uint8 *buf, uint32 len) { (void)pa; (void)buf; (void)len; }

static uint32 kn210_esar_read(uint32 off)
{
    uint32 idx = (off >> 2) & 0x3Fu;
    if (idx < 6) return esar_mac[idx];
    return 0;
}

static uint32 kn210_iack(uint32 off)
{
    /* 0x16000050 = IP2 (IPL14/BR4), 0x16000058 = IP3 (IPL15/BR5), 0x1600005C = IP4 (IPL16/BR6) */
    if (off == 0x50u) {
        if (kn210_ln_pending)
            return 0xD4u;
        if (kn210_qbus_int_req & INT_XQ) {
            int32 v = xq_int();
            kn210_update_irqs();
            return (uint32)(0x200 + (v & 0x1FF));
        }
        if (kn210_qbus_int_req & INT_VHRX) {
            DIB *vhd = (DIB *)vh_dev.ctxt;
            int32 v = (vhd && vhd->ack[0]) ? vhd->ack[0]() : 0;
            kn210_update_irqs();
            return (uint32)(0x200 + (v & 0x1FF));
        }
        if (kn210_qbus_int_req & INT_VHTX) {
            DIB *vhd = (DIB *)vh_dev.ctxt;
            int32 v = (vhd && vhd->ack[1]) ? vhd->ack[1]() : 0;
            kn210_update_irqs();
            return (uint32)(0x200 + (v & 0x1FF));
        }
        return 0;
    }
    if (off == 0x58u) {
        if (kn210_qbus_int_req & INT_RQ) {
            int32 v = rq_inta();
            kn210_qbus_int_req &= ~INT_RQ;
            kn210_update_irqs();
            return (uint32)(0x200 + (v & 0x1FF));
        }
        if (kn210_qbus_int_req & INT_TQ) {
            int32 v = tq_inta();
            kn210_qbus_int_req &= ~INT_TQ;
            kn210_update_irqs();
            return (uint32)(0x200 + (v & 0x1FF));
        }
        return 0;
    }
    if (off == 0x5Cu) {
        if (kn210_ipl16_pending & KN210_IRQ_CLK) {
            kn210_ipl16_pending &= ~KN210_IRQ_CLK;
            kn210_update_irqs();
            return 0xC0u;
        }
        if (kn210_ipl16_pending & KN210_IRQ_RX) {
            kn210_ipl16_pending &= ~KN210_IRQ_RX;
            kn210_update_irqs();
            return 0xF8u;
        }
        if (kn210_ipl16_pending & KN210_IRQ_TX) {
            kn210_ipl16_pending &= ~KN210_IRQ_TX;
            kn210_update_irqs();
            return 0xFCu;
        }
        return 0;
    }
    return 0;
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    ensure_ram();
    if (ram_size)
        *ram_size = kn210_ram_size;
    return kn210_ram;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;

    if (pa < kn210_ram_size) {
        t_uint64 v = 0;
        memcpy(&v, kn210_ram + pa, width);
        *val = v;
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        *val = mips_banner_read((uint32)(pa - MIPS_BANNER_PHYS_BASE));
        return TRUE;
    }
    if (pa < 0x10000000ULL)
        return FALSE;

    /* Q-bus I/O page: PA 0x10000000..0x10001FFF */
    if (pa >= 0x10000000ULL && pa < 0x10002000ULL) {
        uint32 qoff = (uint32)(pa - 0x10000000ULL);
        int32 dat = 0;
        if (qoff >= 0x1468u && qoff < 0x146Cu && !(rq_dev.flags & DEV_DIS)) {
            if (rq_rd(&dat, (int32)(0x10000000u + qoff), READ) == SCPE_OK) {
                *val = (uint32)(dat & 0xFFFF);
                return TRUE;
            }
            return FALSE;
        }
        if (qoff >= 0x1940u && qoff < 0x1944u && !(tq_dev.flags & DEV_DIS)) {
            if (tq_rd(&dat, (int32)(0x10000000u + qoff), READ) == SCPE_OK) {
                *val = (uint32)(dat & 0xFFFF);
                return TRUE;
            }
            return FALSE;
        }
        if (qoff >= 0x1920u && qoff < 0x1930u && !(xq_dev.flags & DEV_DIS)) {
            if (xq_rd(&dat, (int32)(0x10000000u + qoff), READ) == SCPE_OK) {
                *val = (uint32)(dat & 0xFFFF);
                return TRUE;
            }
            return FALSE;
        }
        if (qoff >= 0x1930u && qoff < 0x1940u && !(xqb_dev.flags & DEV_DIS)) {
            if (xq_rd(&dat, (int32)(0x10000000u + qoff), READ) == SCPE_OK) {
                *val = (uint32)(dat & 0xFFFF);
                return TRUE;
            }
            return FALSE;
        }
        if (qoff >= 0x0120u && qoff < 0x0130u && !(vh_dev.flags & DEV_DIS)) {
            DIB *vhd = (DIB *)vh_dev.ctxt;
            if (vhd && vhd->rd && vhd->rd(&dat, (int32)(0x10000000u + qoff), READ) == SCPE_OK) {
                *val = (uint32)(dat & 0xFFFF);
                return TRUE;
            }
            return FALSE;
        }
        if (qoff == 0x1F40u) {
            *val = cqbic_ipcr;
            return TRUE;
        }
        return FALSE; /* Unpopulated Q-bus CSR -> Bus Error for unifind probe! */
    }

    /* CQBIC CSRs (0x10080000..0x100800FF) */
    if (pa >= 0x10080000ULL && pa < 0x10080100ULL) {
        switch ((uint32)(pa - 0x10080000ULL)) {
        case 0x00: *val = cqbic_scr; return TRUE;
        case 0x04: *val = cqbic_dser; return TRUE;
        case 0x08: *val = cqbic_mear; return TRUE;
        case 0x0C: *val = cqbic_sear; return TRUE;
        case 0x10: *val = cqbic_mbr; return TRUE;
        default:   *val = 0; return TRUE;
        }
    }

    /* MS650-BA Memory Controller CSRs (0x10080100..0x100801FF) */
    if (pa >= 0x10080100ULL && pa < 0x10080200ULL) {
        *val = 0;
        return TRUE;
    }

    /* ICCS 100 Hz Interval Clock (0x10084010) */
    if (pa == 0x10084010ULL) {
        *val = mips_iccs_read();
        return TRUE;
    }

    /* Onboard LANCE ESAR (0x10084200..0x100843FF) */
    if (pa >= 0x10084200ULL && pa < 0x10084400ULL) {
        *val = kn210_esar_read((uint32)(pa - 0x10084200ULL));
        return TRUE;
    }

    /* Onboard LANCE (0x10084400) */
    if (pa >= 0x10084400ULL && pa < 0x10084410ULL) {
        *val = mips_lance_read((uint32)(pa - 0x10084400ULL));
        return TRUE;
    }

    /* Onboard DSSI SII (0x10084600..0x100846FF): present on KN210, idle/empty */
    if (pa >= 0x10084600ULL && pa < 0x10084700ULL) {
        *val = 0;
        return TRUE;
    }

    /* CQBIC Q-bus Map window (0x10087800..0x1008FFFF) */
    if (pa >= 0x10087800ULL && pa < 0x10090000ULL) {
        if (pa >= 0x10088000ULL && (cqbic_mbr & 0x1FFF8000u)) {
            uint32 mpa = (cqbic_mbr & 0x1FFF8000u) + (uint32)(pa - 0x10088000ULL);
            if (mpa + width <= kn210_ram_size) {
                t_uint64 v = 0;
                memcpy(&v, kn210_ram + mpa, width);
                *val = v;
                return TRUE;
            }
        }
        *val = 0;
        return TRUE;
    }

    /* LANCE buffer RAM (0x10100000..0x1013FFFF) */
    if (pa >= 0x10100000ULL && pa < 0x10140000ULL) {
        t_uint64 v = 0;
        uint32 off = (uint32)((pa - 0x10100000ULL) & (KN210_LANCE_SIZE - 1u));
        memcpy(&v, kn210_lance_sram + off, width);
        *val = v;
        return TRUE;
    }

    /* CVAX SSC (0x10140000..0x10140FFF) */
    if (pa >= 0x10140000ULL && pa < 0x10141000ULL) {
        *val = mips_ssc_read((uint32)(pa - 0x10140000ULL));
        return TRUE;
    }

    /* Q-bus 4MB Memory Space (0x14000000..0x143FFFFF) */
    if (pa >= 0x14000000ULL && pa < 0x14400000ULL) {
        uint32 qba = (uint32)(pa - 0x14000000ULL);
        uint32 mpa = 0;
        if (cqbic_translate(qba, &mpa) && mpa + width <= kn210_ram_size) {
            t_uint64 v = 0;
            memcpy(&v, kn210_ram + mpa, width);
            *val = v;
            return TRUE;
        }
        return FALSE;
    }

    /* Vectorized Interrupt Acknowledge Registers (0x16000050/58/5C) */
    if (pa >= 0x16000000ULL && pa < 0x16000100ULL) {
        *val = kn210_iack((uint32)(pa - 0x16000000ULL));
        return TRUE;
    }

    /* KN210/KN220 System Error & Status Registers (WEAR/ISR at 0x17000000) */
    if (pa >= 0x17000000ULL && pa < 0x18000000ULL) {
        *val = 0;
        return TRUE;
    }

    /* Firmware ROM (0x1FC00000..0x1FC3FFFF) */
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + KN210_ROM_SIZE) {
        t_uint64 v = 0;
        memcpy(&v, kn210_rom + (pa - 0x1FC00000ULL), width);
        *val = v;
        return TRUE;
    }
    if (pa >= 0x1FC00000ULL && pa < 0x20000000ULL) {
        *val = 0;
        return TRUE;
    }

    return FALSE;
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;

    if (pa < kn210_ram_size) {
        memcpy(kn210_ram + pa, &val, width);
        mips_ifetch_invalidate_phys(pa, width);
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        mips_banner_write((uint32)(pa - MIPS_BANNER_PHYS_BASE), (uint32)val);
        return TRUE;
    }
    if (pa < 0x10000000ULL)
        return FALSE;

    /* Q-bus I/O page */
    if (pa >= 0x10000000ULL && pa < 0x10002000ULL) {
        uint32 qoff = (uint32)(pa - 0x10000000ULL);
        int32 acc = (width == 1) ? WRITEB : WRITE;
        if (qoff >= 0x1468u && qoff < 0x146Cu && !(rq_dev.flags & DEV_DIS))
            return (rq_wr((int32)(val & 0xFFFFu), (int32)(0x10000000u + qoff), acc) == SCPE_OK);
        if (qoff >= 0x1940u && qoff < 0x1944u && !(tq_dev.flags & DEV_DIS))
            return (tq_wr((int32)(val & 0xFFFFu), (int32)(0x10000000u + qoff), acc) == SCPE_OK);
        if (qoff >= 0x1920u && qoff < 0x1930u && !(xq_dev.flags & DEV_DIS))
            return (xq_wr((int32)(val & 0xFFFFu), (int32)(0x10000000u + qoff), acc) == SCPE_OK);
        if (qoff >= 0x1930u && qoff < 0x1940u && !(xqb_dev.flags & DEV_DIS))
            return (xq_wr((int32)(val & 0xFFFFu), (int32)(0x10000000u + qoff), acc) == SCPE_OK);
        if (qoff >= 0x0120u && qoff < 0x0130u && !(vh_dev.flags & DEV_DIS)) {
            DIB *vhd = (DIB *)vh_dev.ctxt;
            return (vhd && vhd->wr && vhd->wr((int32)(val & 0xFFFFu), (int32)(0x10000000u + qoff), acc) == SCPE_OK);
        }
        if (qoff == 0x1F40u) {
            cqbic_ipcr = (uint16)(val & 0xFFFFu);
            return TRUE;
        }
        return FALSE;
    }

    /* CQBIC CSRs */
    if (pa >= 0x10080000ULL && pa < 0x10080100ULL) {
        switch ((uint32)(pa - 0x10080000ULL)) {
        case 0x00: cqbic_scr = (uint32)val; return TRUE;
        case 0x04: cqbic_dser &= ~(uint32)val; return TRUE;
        case 0x10: cqbic_mbr = (uint32)val & 0x1FFF8000u; return TRUE;
        default:   return TRUE;
        }
    }

    if (pa >= 0x10080100ULL && pa < 0x10080200ULL)
        return TRUE;

    if (pa == 0x10084010ULL) {
        mips_iccs_write((uint32)val);
        return TRUE;
    }

    if (pa >= 0x10084400ULL && pa < 0x10084410ULL) {
        mips_lance_write((uint32)(pa - 0x10084400ULL), (uint32)val);
        return TRUE;
    }

    if (pa >= 0x10084600ULL && pa < 0x10084700ULL)
        return TRUE;

    if (pa >= 0x10087800ULL && pa < 0x10090000ULL) {
        if (pa >= 0x10088000ULL && (cqbic_mbr & 0x1FFF8000u)) {
            uint32 mpa = (cqbic_mbr & 0x1FFF8000u) + (uint32)(pa - 0x10088000ULL);
            if (mpa + width <= kn210_ram_size)
                memcpy(kn210_ram + mpa, &val, width);
            mips_ifetch_invalidate_phys(mpa, width);
        }
        return TRUE;
    }

    if (pa >= 0x10100000ULL && pa < 0x10140000ULL) {
        uint32 off = (uint32)((pa - 0x10100000ULL) & (KN210_LANCE_SIZE - 1u));
        memcpy(kn210_lance_sram + off, &val, width);
        return TRUE;
    }

    if (pa >= 0x10140000ULL && pa < 0x10141000ULL) {
        mips_ssc_write((uint32)(pa - 0x10140000ULL), (uint32)val);
        return TRUE;
    }

    if (pa >= 0x14000000ULL && pa < 0x14400000ULL) {
        uint32 qba = (uint32)(pa - 0x14000000ULL);
        uint32 mpa = 0;
        if (cqbic_translate(qba, &mpa) && mpa + width <= kn210_ram_size) {
            memcpy(kn210_ram + mpa, &val, width);
            mips_ifetch_invalidate_phys(mpa, width);
            return TRUE;
        }
        return FALSE;
    }

    if (pa >= 0x17000000ULL && pa < 0x18000000ULL)
        return TRUE;

    if (pa == 0x1FF800FCULL && (uint32)val == 0x48414C54u) {
        CPU->halted = TRUE;
        return TRUE;
    }
    if (pa >= 0x1FC00000ULL && pa < 0x20000000ULL)
        return TRUE;

    return FALSE;
}

void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val)
{
    if (!mips_phys_read(pa, width, val))
        *val = 0;
}

void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + KN210_ROM_SIZE) {
        memcpy(kn210_rom + (pa - 0x1FC00000ULL), &val, width);
        return;
    }
    mips_phys_write(pa, width, val);
}
