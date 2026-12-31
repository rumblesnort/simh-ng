/* kn5800_io.c: DECsystem 5800 Series (KN5800 / Isis) XMI/VAXBI SMP I/O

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
     [KN5800SYS] DECsystem 5800 Series (5810/5820/5830/5840, Isis, KN5800)
                 XMI/VAXBI SMP System Manual
     [XMI]       DEC XMI (eXtended Memory Interconnect) Architecture Specification
                 (512KB per-node space, XDEV/XBER/XFADR, XMA, KDM70, XBI)
     [VAXBI]     DEC VAXBI System Architecture Reference Manual (DWMBA/XBI)
     [CVAXSSC]   DEC CVAX System Support Chip (DC339) User's Guide
     [UQSSP]     DEC UQSSP / MSCP Storage Architecture Reference Manual
     [ULTRIX45]  ULTRIX-32 V4.5 RISC kernel (/vmunix) factual cross-reference
                 for KN5800 physical address map, KDM70 XMI stride, and CCA
*/

#include "kn05/kn05_defs.h"
#include "mips_banner.h"
#include "kn210/kn210_qbus_defs.h"
#include <stdlib.h>

extern UNIT cpu_unit;
extern uint32 mips_ncpus;
extern uint32 mips_cur_cpu;
extern uint32 mips_ssc_read(uint32 offset);
extern void mips_ssc_write(uint32 offset, uint32 data);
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
extern DEVICE xna_dev;
extern t_bool kn5800_xna_read(uint32 off, uint32 width, t_uint64 *val);
extern t_bool kn5800_xna_write(uint32 off, uint32 width, t_uint64 val);
extern t_bool kn5800_xna_bi_read(uint32 off, uint32 width, t_uint64 *val);
extern t_bool kn5800_xna_bi_write(uint32 off, uint32 width, t_uint64 val);
extern t_bool kn5800_xna_irq_level(uint32 ipl);
extern uint32 kn5800_xna_iack(uint32 ipl);
extern void kn5800_xna_bus_reset(void);

#define KN5800_ROM_SIZE     (256u * 1024u)
#define KN5800_MAX_CPUS     4u

#define KN5800_XDEV_XMP     0x00018080u /* KN58A R3000 CPU */
#define KN5800_XDEV_XMA     0x00014001u /* XMA Memory Controller */
#define KN5800_XDEV_KDM70   0x00010C22u /* KDM70 XMI MSCP/TMSCP Controller */
#define KN5800_XDEV_XBI     0x00012001u /* DWMBA XMI-to-VAXBI Adapter */
#define KN5800_XDEV_XNA     0x00010C03u /* DEMNA XMI Ethernet Adapter */

#define KN5800_NODE_XMA         4u
#define KN5800_NODE_KDM70       5u
#define KN5800_NODE_KDM70_TAPE  7u
#define KN5800_NODE_XNA         8u
#define KN5800_NODE_XBI         11u     /* [KN5800SYS]: vaxbi11 (PA 0x36000000) */
#define KN5800_VAXBI11_BASE     0x36000000ULL /* 0x20000000 + (11 << 25) */
#define KN5800_VAXBI11_END      0x36020000ULL /* 16 BI nodes x 8KB */

#define KN5800_CSR_CLK_IE   0x00008000u
#define KN5800_CSR_IPI_PEND 0x10000000u
#define KN5800_CSR_CLK_PEND 0x20000000u

#define KN5800_IRQ_CLK      0x01u
#define KN5800_IRQ_RX       0x02u
#define KN5800_IRQ_TX       0x04u

static uint8 *kn5800_ram = NULL;
static t_addr kn5800_ram_size = 0;
static uint8 kn5800_rom[KN5800_ROM_SIZE];

static uint32 kn5800_cpu_csr[KN5800_MAX_CPUS];
static uint32 kn5800_ipl16_pending = 0;
static t_bool kn5800_rq_pending = FALSE;
static t_bool kn5800_tq_pending = FALSE;
#if MIPS_HAS_PTHREAD
/* Dedicated leaf lock protecting KN5800 IRQ pending state & kn5800_cpu_csr[].
   Lock hierarchy: mips_bus_lock -> kn5800_irq_lock -> mips_idle_lock.
   Never call rq_inta()/tq_inta()/mips_iccs_write() while holding this lock. */
static pthread_mutex_t kn5800_irq_lock = PTHREAD_MUTEX_INITIALIZER;
#define KN5800_IRQ_LOCK()   do { if (mips_ncpus > 1u) pthread_mutex_lock(&kn5800_irq_lock); } while (0)
#define KN5800_IRQ_UNLOCK() do { if (mips_ncpus > 1u) pthread_mutex_unlock(&kn5800_irq_lock); } while (0)
#else
#define KN5800_IRQ_LOCK()   do { } while (0)
#define KN5800_IRQ_UNLOCK() do { } while (0)
#endif
static uint32 kn5800_kdm_pd = 0;
static t_bool kn5800_kdm_s1 = FALSE;
static uint32 kn5800_kdm_tape_pd = 0;
static t_bool kn5800_kdm_tape_s1 = FALSE;
static uint32 kn5800_xbi_regs[32];
static uint32 kn5800_bi0_regs[32];
static uint8 kn5800_cca[4096];

static t_stat rom_reset(DEVICE *dptr);
static t_stat kn5800_reset(DEVICE *dptr);
static t_stat kn5800_show_info(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT rom_unit = { UDATA(NULL, UNIT_FIX, KN5800_ROM_SIZE) };
static UNIT kn5800_unit = { UDATA(NULL, 0, 0) };

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC KN5800 256KB Clean-Room REX Firmware ROM (PA 0x1FC00000, S/N KN58-ROM-0100)";
}

static MTAB rom_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "KN5800 256KB Clean-Room REX Firmware ROM, PA 0x1FC00000, S/N KN58-ROM-0100", NULL, NULL, NULL, NULL, "Display ROM window" },
    { 0 }
};

static const char *kn5800_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC KN5800 XMI/VAXBI SMP Interconnect (S/N KN58-XMI-0001; Nodes 0-3 XMP, 4 XMA, 5/7 KDM70, 6 XBI, 8 DEMNA)";
}

static MTAB kn5800_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "XMI", NULL, NULL, &kn5800_show_info, NULL, "Display XMI node map" },
    { 0 }
};

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 18, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

DEVICE kn5800_dev = {
    "KN5800", &kn5800_unit, NULL, kn5800_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &kn5800_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &kn5800_description
};

static t_stat kn5800_show_info(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 i;
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "DECsystem 5800 (KN5800) XMI Bus (S/N KN58-XMI-0001): ");
    for (i = 0; i < mips_ncpus && i < KN5800_MAX_CPUS; i++)
        fprintf(st, "Node%u=XMP ", i);
    fprintf(st, "Node4=XMA Node5=KDM70(MSCP)");
    if (!(tq_dev.flags & DEV_DIS))
        fprintf(st, " Node7=KDM70(TMSCP)");
    if (!(xna_dev.flags & DEV_DIS))
        fprintf(st, " Node8=DEMNA(XNA)");
    fprintf(st, " Node11=XBI(VAXBI11)");
    return SCPE_OK;
}

static void ensure_ram(void)
{
    if (kn5800_ram == NULL || kn5800_ram_size != cpu_unit.capac) {
        free(kn5800_ram);
        kn5800_ram_size = cpu_unit.capac;
        kn5800_ram = (uint8 *)calloc(1, (size_t)kn5800_ram_size);
        mips_board_ram_set(kn5800_ram, 0ULL, kn5800_ram_size);
    }
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    ensure_ram();
    return SCPE_OK;
}

static uint32 current_cpu_id(void)
{
    uint32 id = mips_current_cpu_id();
    return (id < KN5800_MAX_CPUS) ? id : 0u;
}

static void kn5800_update_irqs_locked(void)
{
    uint32 i;
    for (i = 0; i < mips_ncpus && i < KN5800_MAX_CPUS; i++) {
        /* [KN5800SYS]: ULTRIX kn5800_splm[5] (splbio/splimp/spltty/splcons =
           0xF801) masks only CAUSE_IP2 (kn5800_intr0 -> IACK 0x50/0x54).
           Route all IPL 14/15 devices (KDM70, XNA IPL 14/15, SSC console RX/TX)
           through CAUSE_IP2 so spltty()/splimp()/splbio() mask them atomically.
           CAUSE_IP3 (kn5800_intr1) is clock level (masked only by splclock =
           0xF001). */
        if ((i == 0 && (kn5800_rq_pending || kn5800_tq_pending ||
                        kn5800_xna_irq_level(0u) || kn5800_xna_irq_level(1u) ||
                        (kn5800_ipl16_pending & (KN5800_IRQ_RX | KN5800_IRQ_TX)) != 0u)) ||
            (kn5800_cpu_csr[i] & KN5800_CSR_IPI_PEND))
            mips_irq_set(i, CAUSE_IP2);
        else
            mips_irq_clr(i, CAUSE_IP2);

        if ((kn5800_cpu_csr[i] & KN5800_CSR_CLK_PEND) ||
            (i == 0 && kn5800_xna_irq_level(2u)))
            mips_irq_set(i, CAUSE_IP3);
        else
            mips_irq_clr(i, CAUSE_IP3);

        if (i == 0 && kn5800_xna_irq_level(3u))
            mips_irq_set(i, CAUSE_IP4);
        else
            mips_irq_clr(i, CAUSE_IP4);
    }
}

static void kn5800_update_irqs(void)
{
    KN5800_IRQ_LOCK();
    kn5800_update_irqs_locked();
    KN5800_IRQ_UNLOCK();
}

void kn5800_xna_irq_notify(void)
{
    kn5800_update_irqs();
}

void kn5800_sync_cca(void)
{
    uint32 mask = (mips_ncpus >= 32u) ? 0xFFFFFFFFu : ((1u << mips_ncpus) - 1u);
    kn5800_cca[0x00] = 0x00u;
    kn5800_cca[0x01] = 0x00u;
    kn5800_cca[0x02] = 0x18u;
    kn5800_cca[0x03] = 0x10u; /* PA 0x10180000 */
    kn5800_cca[0x04] = 0x00u;
    kn5800_cca[0x05] = 0x10u; /* Size 0x1000 */
    kn5800_cca[0x06] = 'C';
    kn5800_cca[0x07] = 'C';
    kn5800_cca[0x08] = (uint8)mips_ncpus;
    kn5800_cca[0x10] = (uint8)mask; /* Enabled CPUs */
    kn5800_cca[0x14] = (uint8)mask; /* Ready CPUs */
    kn5800_cca[0x18] = 0x01u;       /* Boot CPU 0 running */
}

static t_stat kn5800_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    KN5800_IRQ_LOCK();
    for (i = 0; i < KN5800_MAX_CPUS; i++)
        kn5800_cpu_csr[i] = i;
    kn5800_ipl16_pending = 0;
    kn5800_rq_pending = FALSE;
    kn5800_tq_pending = FALSE;
    kn5800_update_irqs_locked();
    KN5800_IRQ_UNLOCK();
    kn5800_kdm_pd = 0;
    kn5800_kdm_s1 = TRUE;
    kn5800_kdm_tape_pd = 0;
    kn5800_kdm_tape_s1 = TRUE;
    memset(kn5800_xbi_regs, 0, sizeof(kn5800_xbi_regs));
    memset(kn5800_bi0_regs, 0, sizeof(kn5800_bi0_regs));
    kn5800_bi0_regs[0] = 0x00010107u; /* [VAXBI] DWMBA/B BIIC (xbib) */
    tq_dib.ba = 0x10001940u;
    memset(kn5800_cca, 0, sizeof(kn5800_cca));
    kn5800_sync_cca();
    return SCPE_OK;
}

uint32 kn210_oldpc(void)
{
    return (CPU != NULL) ? (uint32)CPU->pc : 0;
}

void kn210_ipl16_set(uint32 bit)
{
    KN5800_IRQ_LOCK();
    if (bit & KN5800_IRQ_CLK) {
        uint32 i;
        for (i = 0; i < mips_ncpus && i < KN5800_MAX_CPUS; i++) {
            if (kn5800_cpu_csr[i] & KN5800_CSR_CLK_IE)
                kn5800_cpu_csr[i] |= KN5800_CSR_CLK_PEND;
        }
    }
    kn5800_ipl16_pending |= (bit & (KN5800_IRQ_RX | KN5800_IRQ_TX));
    kn5800_update_irqs_locked();
    KN5800_IRQ_UNLOCK();
}

void kn210_ipl16_clr(uint32 bit)
{
    KN5800_IRQ_LOCK();
    if (bit & KN5800_IRQ_CLK) {
        if (mips_ncpus <= 1u) {
            uint32 i;
            for (i = 0; i < KN5800_MAX_CPUS; i++)
                kn5800_cpu_csr[i] &= ~KN5800_CSR_CLK_PEND;
        } else {
            kn5800_cpu_csr[current_cpu_id()] &= ~KN5800_CSR_CLK_PEND;
        }
    }
    kn5800_ipl16_pending &= ~(bit & (KN5800_IRQ_RX | KN5800_IRQ_TX));
    kn5800_update_irqs_locked();
    KN5800_IRQ_UNLOCK();
}

int32 fault_PC = 0;
uint32 cpu_idle_mask = 0;
uint32 kn210_qbus_int_req = 0;

void kn210_qbus_set_int(uint32 mask)
{
    KN5800_IRQ_LOCK();
    kn210_qbus_int_req |= mask;
    if (mask & INT_RQ)
        kn5800_rq_pending = TRUE;
    if (mask & INT_TQ)
        kn5800_tq_pending = TRUE;
    if (mask & (INT_RQ | INT_TQ))
        kn5800_update_irqs_locked();
    KN5800_IRQ_UNLOCK();
}

void kn210_qbus_clr_int(uint32 mask)
{
    KN5800_IRQ_LOCK();
    kn210_qbus_int_req &= ~mask;
    if (mask & INT_RQ)
        kn5800_rq_pending = FALSE;
    if (mask & INT_TQ)
        kn5800_tq_pending = FALSE;
    if (mask & (INT_RQ | INT_TQ))
        kn5800_update_irqs_locked();
    KN5800_IRQ_UNLOCK();
}

t_stat auto_config(const char *name, int32 num)
{
    (void)name;
    (void)num;
    return SCPE_OK;
}

t_stat set_vec(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)cptr; (void)desc;
    return SCPE_NOFNC;
}

/* [KDM70] [UQSSP]: Read 32-bit host-RAM map register (PTE) for KDM70
   RQ_MAPXFER (bit 31 set in MSCP buffer descriptor; map base PA in RW_MAP). */
uint32 kn210_readl(uint32 pa)
{
    uint32 v = 0;
    ensure_ram();
    pa &= 0x1FFFFFFFu;
    if ((t_addr)pa + 4u <= kn5800_ram_size)
        memcpy(&v, kn5800_ram + pa, 4);
    return v;
}

/* Direct 32-bit physical RAM DMA for KDM70 on XMI */
int32 Map_ReadB(uint32 ba, int32 bc, uint8 *buf)
{
    ensure_ram();
    ba &= 0x1FFFFFFFu;
    if ((t_addr)ba + (t_addr)bc > kn5800_ram_size)
        return bc;
    memcpy(buf, kn5800_ram + ba, (size_t)bc);
    return 0;
}

int32 Map_ReadW(uint32 ba, int32 bc, uint16 *buf)
{
    ensure_ram();
    ba &= 0x1FFFFFFFu;
    if ((t_addr)ba + (t_addr)bc > kn5800_ram_size)
        return bc;
    memcpy(buf, kn5800_ram + ba, (size_t)bc);
    return 0;
}

int32 Map_WriteB(uint32 ba, int32 bc, const uint8 *buf)
{
    ensure_ram();
    ba &= 0x1FFFFFFFu;
    if ((t_addr)ba + (t_addr)bc > kn5800_ram_size)
        return bc;
    memcpy(kn5800_ram + ba, buf, (size_t)bc);
    mips_ifetch_invalidate_phys(ba, (t_uint64)bc);
    return 0;
}

int32 Map_WriteW(uint32 ba, int32 bc, const uint16 *buf)
{
    ensure_ram();
    ba &= 0x1FFFFFFFu;
    if ((t_addr)ba + (t_addr)bc > kn5800_ram_size)
        return bc;
    memcpy(kn5800_ram + ba, buf, (size_t)bc);
    mips_ifetch_invalidate_phys(ba, (t_uint64)bc);
    return 0;
}

t_stat set_addr(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)cptr; (void)desc;
    return SCPE_NOFNC;
}

t_stat show_addr(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    DEVICE *dev = (uptr != NULL) ? find_dev_from_unit(uptr) : NULL;
    (void)val; (void)desc;
    if (dev == &tq_dev)
        fprintf(st, "address=11B80040-11B8004B (XMI Node 7 KDM70 TMSCP)");
    else
        fprintf(st, "address=11A80040-11A8004B (XMI Node 5 KDM70 MSCP)");
    return SCPE_OK;
}

t_stat set_addr_flt(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)val; (void)cptr; (void)desc;
    return SCPE_OK;
}

t_stat show_vec(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    DEVICE *dev = (uptr != NULL) ? find_dev_from_unit(uptr) : NULL;
    (void)val; (void)desc;
    if (dev == &tq_dev)
        fprintf(st, "vector=%03o", (unsigned)(tq_dib.vec ? tq_dib.vec : 0260));
    else
        fprintf(st, "vector=%03o", (unsigned)(rq_dib.vec ? rq_dib.vec : 0154));
    return SCPE_OK;
}

static uint32 kn5800_iack(uint32 off)
{
    uint32 cpu = current_cpu_id();
    if (off == 0x50u) {
        uint32 vec = 0;
        KN5800_IRQ_LOCK();
        if (kn5800_cpu_csr[cpu] & KN5800_CSR_IPI_PEND) {
            kn5800_cpu_csr[cpu] &= ~KN5800_CSR_IPI_PEND;
            kn5800_update_irqs_locked();
            vec = 0x80u;
        }
        KN5800_IRQ_UNLOCK();
        return vec;
    }
    if (off == 0x54u) {
        /* [KN5800SYS]: CAUSE_IP2 device IACK (masked by splbio/splimp/spltty/
           splcons = 0xF801): KDM70 MSCP/TMSCP, SSC console RX (0xF8) / TX
           (0xFC), and XNA Ethernet (IPL 14/15). Unlock kn5800_irq_lock before
           calling rq_inta()/tq_inta() because they invoke kn210_qbus_clr_int(). */
        t_bool do_rq = FALSE, do_tq = FALSE;
        uint32 vec = 0;
        KN5800_IRQ_LOCK();
        if (kn5800_rq_pending) {
            kn5800_rq_pending = FALSE;
            do_rq = TRUE;
        } else if (kn5800_tq_pending) {
            kn5800_tq_pending = FALSE;
            do_tq = TRUE;
        } else if (kn5800_ipl16_pending & KN5800_IRQ_RX) {
            kn5800_ipl16_pending &= ~KN5800_IRQ_RX;
            kn5800_update_irqs_locked();
            vec = 0xF8u;
        } else if (kn5800_ipl16_pending & KN5800_IRQ_TX) {
            kn5800_ipl16_pending &= ~KN5800_IRQ_TX;
            kn5800_update_irqs_locked();
            vec = 0xFCu;
        } else if (kn5800_xna_irq_level(0u)) {
            vec = kn5800_xna_iack(0u) & 0xFFFCu;
            kn5800_update_irqs_locked();
        } else if (kn5800_xna_irq_level(1u)) {
            vec = kn5800_xna_iack(1u) & 0xFFFCu;
            kn5800_update_irqs_locked();
        }
        KN5800_IRQ_UNLOCK();
        if (do_rq) {
            int32 v = rq_inta();
            kn5800_update_irqs();
            return (uint32)(v & 0x1FF);
        }
        if (do_tq) {
            int32 v = tq_inta();
            kn5800_update_irqs();
            return (uint32)(v & 0x1FF);
        }
        return vec;
    }
    if (off == 0x58u) {
        uint32 vec = 0;
        KN5800_IRQ_LOCK();
        if (kn5800_xna_irq_level(2u)) {
            vec = kn5800_xna_iack(2u) & 0xFFFCu;
            kn5800_update_irqs_locked();
        }
        KN5800_IRQ_UNLOCK();
        return vec;
    }
    if (off == 0x5Cu) {
        uint32 vec = 0;
        KN5800_IRQ_LOCK();
        if (kn5800_xna_irq_level(3u)) {
            vec = kn5800_xna_iack(3u) & 0xFFFCu;
            kn5800_update_irqs_locked();
        }
        KN5800_IRQ_UNLOCK();
        return vec;
    }
    return 0;
}

static t_bool xmi_node_present(uint32 node)
{
    if (node < mips_ncpus && node < KN5800_MAX_CPUS)
        return TRUE;
    if (node == KN5800_NODE_XMA || node == KN5800_NODE_KDM70 || node == KN5800_NODE_XBI)
        return TRUE;
    if (node == KN5800_NODE_KDM70_TAPE && !(tq_dev.flags & DEV_DIS))
        return TRUE;
    if (node == KN5800_NODE_XNA && !(xna_dev.flags & DEV_DIS))
        return TRUE;
    return FALSE;
}

static t_bool xmi_read(uint32 node, uint32 off, uint32 width, t_uint64 *val)
{
    if (!xmi_node_present(node))
        return FALSE;

    if (node == KN5800_NODE_XNA)
        return kn5800_xna_read(off, width, val);

    if (off == 0x00u) {
        if (node < KN5800_MAX_CPUS)
            *val = KN5800_XDEV_XMP;
        else if (node == KN5800_NODE_XMA)
            *val = KN5800_XDEV_XMA;
        else if (node == KN5800_NODE_KDM70 || node == KN5800_NODE_KDM70_TAPE)
            *val = KN5800_XDEV_KDM70;
        else
            *val = KN5800_XDEV_XBI;
        return TRUE;
    }

    if (node == KN5800_NODE_XBI) {
        uint32 idx = (off & 0x7Cu) >> 2;
        *val = (off < 0x80u) ? kn5800_xbi_regs[idx] : 0u;
        return TRUE;
    }

    if (node == KN5800_NODE_KDM70_TAPE) {
        int32 dat = 0;
        if (off >= 0x40u && off < 0x42u) {
            if (tq_rd(&dat, (int32)tq_dib.ba, READ) == SCPE_OK) {
                *val = (uint32)(dat & 0xFFFFu);
                return TRUE;
            }
            return FALSE;
        }
        if (off >= 0x44u && off < 0x46u) {
            if (tq_rd(&dat, (int32)(tq_dib.ba + 2), READ) == SCPE_OK) {
                uint32 sa = (uint32)(dat & 0xFFFFu);
                /* [KDM70] [UQSSP]: KDM70 on XMI is not a Q22-bus controller;
                   clear SA_S1C_Q22 (0x0200) during Step 1 so ULTRIX uq_map_buf()
                   uses the 512-entry UBAKDM map (ubasetup) instead of Q-bus
                   qbasetup() (which reserves 513 entries and overruns
                   kdminit()'s 2048-byte map buffer). */
                if ((sa & 0xF800u) == 0x0800u)
                    sa &= ~0x0200u;
                *val = sa;
                return TRUE;
            }
            return FALSE;
        }
        if (off >= 0x48u && off < 0x4Cu) {
            *val = kn5800_kdm_tape_pd;
            return TRUE;
        }
    }

    if (node == KN5800_NODE_KDM70) {
        int32 dat = 0;
        if (off >= 0x40u && off < 0x42u) {
            if (rq_rd(&dat, (int32)rq_dib.ba, READ) == SCPE_OK) {
                *val = (uint32)(dat & 0xFFFFu);
                return TRUE;
            }
            return FALSE;
        }
        if (off >= 0x44u && off < 0x46u) {
            if (rq_rd(&dat, (int32)(rq_dib.ba + 2), READ) == SCPE_OK) {
                uint32 sa = (uint32)(dat & 0xFFFFu);
                /* [KDM70] [UQSSP]: KDM70 on XMI is not a Q22-bus controller;
                   clear SA_S1C_Q22 (0x0200) during Step 1 so ULTRIX uq_map_buf()
                   uses the 512-entry UBAKDM map (ubasetup) instead of Q-bus
                   qbasetup() (which reserves 513 entries and overruns
                   kdminit()'s 2048-byte map buffer). */
                if ((sa & 0xF800u) == 0x0800u)
                    sa &= ~0x0200u;
                *val = sa;
                return TRUE;
            }
            return FALSE;
        }
        if (off >= 0x48u && off < 0x4Cu) {
            *val = kn5800_kdm_pd;
            return TRUE;
        }
    }

    *val = 0;
    return TRUE;
}

static t_bool xmi_write(uint32 node, uint32 off, uint32 width, t_uint64 val)
{
    if (!xmi_node_present(node))
        return FALSE;

    if (node == KN5800_NODE_XNA)
        return kn5800_xna_write(off, width, val);

    if (node == KN5800_NODE_XBI) {
        uint32 idx = (off & 0x7Cu) >> 2;
        if (idx == 1u) {
            /* [XMI] [VAXBI]: XBER bit 1 (0x00000002) is NRST (resets downstream
               VAXBI11 nodes); upper error bits (e.g. XMI_ES 0x80000000) are W1C. */
            if (((uint32)val & 0x00000002u) != 0u)
                kn5800_xna_bus_reset();
            kn5800_xbi_regs[1] &= ~(uint32)val;
            return TRUE;
        }
        if (off < 0x80u && idx != 0u)
            kn5800_xbi_regs[idx] = (uint32)val;
        return TRUE;
    }

    if (node == KN5800_NODE_KDM70_TAPE) {
        if (off >= 0x40u && off < 0x42u) {
            kn5800_kdm_tape_s1 = TRUE;
            return (tq_wr((int32)(val & 0xFFFFu), (int32)tq_dib.ba,
                          (width == 1) ? WRITEB : WRITE) == SCPE_OK);
        }
        if (off >= 0x44u && off < 0x46u) {
            uint32 sa_val = (uint32)(val & 0xFFFFu);
            if (kn5800_kdm_tape_s1) {
                sa_val |= 0x8000u;
                kn5800_kdm_tape_s1 = FALSE;
            }
            return (tq_wr((int32)sa_val, (int32)(tq_dib.ba + 2),
                          (width == 1) ? WRITEB : WRITE) == SCPE_OK);
        }
        if (off >= 0x48u && off < 0x4Cu) {
            kn5800_kdm_tape_pd = (uint32)val;
            return TRUE;
        }
    }

    if (node == KN5800_NODE_KDM70) {
        if (off >= 0x40u && off < 0x42u) {
            kn5800_kdm_s1 = TRUE;
            return (rq_wr((int32)(val & 0xFFFFu), (int32)rq_dib.ba,
                          (width == 1) ? WRITEB : WRITE) == SCPE_OK);
        }
        if (off >= 0x44u && off < 0x46u) {
            uint32 sa_val = (uint32)(val & 0xFFFFu);
            if (kn5800_kdm_s1) {
                sa_val |= 0x8000u; /* KDM70 Step 1 omits Q-bus SA_S1H_VL */
                kn5800_kdm_s1 = FALSE;
            }
            return (rq_wr((int32)sa_val, (int32)(rq_dib.ba + 2),
                          (width == 1) ? WRITEB : WRITE) == SCPE_OK);
        }
        if (off >= 0x48u && off < 0x4Cu) {
            kn5800_kdm_pd = (uint32)val;
            return TRUE;
        }
    }
    return TRUE;
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    ensure_ram();
    if (ram_size)
        *ram_size = kn5800_ram_size;
    return kn5800_ram;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    t_bool ok = FALSE;
    ensure_ram();
    pa &= 0xFFFFFFFFULL;

    if (pa < kn5800_ram_size) {
        t_uint64 v = 0;
        memcpy(&v, kn5800_ram + pa, width);
        *val = v;
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        *val = mips_banner_read((uint32)(pa - MIPS_BANNER_PHYS_BASE));
        return TRUE;
    }
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + KN5800_ROM_SIZE) {
        /* Immutable firmware ROM (0x1FC00000..0x1FC3FFFF) -- lock-free on SMP */
        t_uint64 v = 0;
        memcpy(&v, kn5800_rom + (pa - 0x1FC00000ULL), width);
        *val = v;
        return TRUE;
    }
    if (pa >= 0x1FC00000ULL && pa < 0x20000000ULL) {
        *val = 0;
        return TRUE;
    }
    if (pa < 0x10000000ULL)
        return FALSE;

#if MIPS_HAS_PTHREAD
    if (mips_ncpus > 1u)
        pthread_mutex_lock(&mips_bus_lock);
#endif
    /* KN5800 local CPU CSR (v5800csr: PA 0x10000000..0x10000FFF) */
    if (pa >= 0x10000000ULL && pa < 0x10001000ULL) {
        uint32 cpu = current_cpu_id();
        KN5800_IRQ_LOCK();
        *val = kn5800_cpu_csr[cpu];
        KN5800_IRQ_UNLOCK();
        ok = TRUE;
    } else if (pa >= 0x10140000ULL && pa < 0x10141000ULL) {
        /* CVAX SSC (0x10140000..0x10140FFF) */
        *val = mips_ssc_read((uint32)(pa - 0x10140000ULL));
        ok = TRUE;
    } else if (pa >= 0x10180000ULL && pa < 0x10181000ULL) {
        /* Console Communication Area (CCA: PA 0x10180000..0x10180FFF) */
        uint32 off = (uint32)(pa - 0x10180000ULL);
        t_uint64 v = 0;
        if (off + width <= sizeof(kn5800_cca))
            memcpy(&v, kn5800_cca + off, width);
        *val = v;
        ok = TRUE;
    } else if (pa >= 0x11010000ULL && pa < 0x11020000ULL) {
        /* KN5800 IPI space (0x11010000..0x1101FFFF) */
        *val = 0;
        ok = TRUE;
    } else if (pa >= 0x11800000ULL && pa < 0x12000000ULL) {
        /* XMI 16-node space (0x11800000..0x11FFFFFF, 512KB per node) */
        uint32 node = (uint32)((pa - 0x11800000ULL) >> 19);
        uint32 off = (uint32)((pa - 0x11800000ULL) & 0x7FFFFu);
        ok = xmi_read(node, off, width, val);
    } else if (pa >= KN5800_VAXBI11_BASE && pa < KN5800_VAXBI11_END) {
        /* [VAXBI]: VAXBI11 16-node space (8KB per BI node) via XMI Node 11 XBI */
        uint32 bi_node = (uint32)((pa - KN5800_VAXBI11_BASE) >> 13);
        uint32 bi_off = (uint32)(pa & 0x1FFFu);
        if (bi_node == 0u) {
            uint32 idx = (bi_off & 0x7Cu) >> 2;
            uint32 w = (bi_off < 0x80u) ? kn5800_bi0_regs[idx] : 0u;
            *val = (bi_off < 0x80u) ? w : 0u;
            ok = TRUE;
        } else if (bi_node == 1u && !(xna_dev.flags & DEV_DIS)) {
            ok = kn5800_xna_bi_read(bi_off, width, val);
        } else {
            ok = FALSE;
        }
    } else if (pa >= 0x40000000ULL && pa < 0x40001000ULL) {
        /* Vectorized IACK page (kn5800_vectors: PA 0x40000000..0x40000FFF) */
        *val = kn5800_iack((uint32)(pa - 0x40000000ULL));
        ok = TRUE;
    }
#if MIPS_HAS_PTHREAD
    if (mips_ncpus > 1u)
        pthread_mutex_unlock(&mips_bus_lock);
#endif
    return ok;
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    t_bool ok = FALSE;
    t_uint64 start_pcs[KN5800_MAX_CPUS];
    uint32 i;
    memset(start_pcs, 0, sizeof(start_pcs));

    ensure_ram();
    pa &= 0xFFFFFFFFULL;

    if (pa < kn5800_ram_size) {
        memcpy(kn5800_ram + pa, &val, width);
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

#if MIPS_HAS_PTHREAD
    if (mips_ncpus > 1u)
        pthread_mutex_lock(&mips_bus_lock);
#endif
    if (pa >= 0x10000000ULL && pa < 0x10001000ULL) {
        uint32 cpu = current_cpu_id();
        uint32 w = (uint32)val;
        t_bool any_clk = FALSE;
        KN5800_IRQ_LOCK();
        if ((w & KN5800_CSR_CLK_IE) == 0u) {
            kn5800_cpu_csr[cpu] &= ~(KN5800_CSR_CLK_IE | KN5800_CSR_CLK_PEND);
        } else {
            kn5800_cpu_csr[cpu] |= KN5800_CSR_CLK_IE;
            if (w & KN5800_CSR_CLK_PEND)
                kn5800_cpu_csr[cpu] &= ~KN5800_CSR_CLK_PEND;
        }
        for (i = 0; i < mips_ncpus && i < KN5800_MAX_CPUS; i++) {
            if (kn5800_cpu_csr[i] & KN5800_CSR_CLK_IE) {
                any_clk = TRUE;
                break;
            }
        }
        if (w & 0x00010000u)
            kn5800_cpu_csr[cpu] |= 0x00010000u;
        else
            kn5800_cpu_csr[cpu] &= ~0x00010000u;
        kn5800_update_irqs_locked();
        KN5800_IRQ_UNLOCK();
        /* Call outside kn5800_irq_lock because mips_iccs_write(0) invokes kn210_ipl16_clr() */
        mips_iccs_write(any_clk ? 0x40u : 0u);
        ok = TRUE;
    } else if (pa >= 0x10140000ULL && pa < 0x10141000ULL) {
        mips_ssc_write((uint32)(pa - 0x10140000ULL), (uint32)val);
        ok = TRUE;
    } else if (pa >= 0x10180000ULL && pa < 0x10181000ULL) {
        uint32 off = (uint32)(pa - 0x10180000ULL);
        if (off + width <= sizeof(kn5800_cca))
            memcpy(kn5800_cca + off, &val, width);
        ok = TRUE;
    } else if (pa >= 0x11010000ULL && pa < 0x11020000ULL) {
        uint32 mask = (uint32)(pa - 0x11010000ULL);
        KN5800_IRQ_LOCK();
        for (i = 0; i < mips_ncpus && i < KN5800_MAX_CPUS; i++) {
            if ((mask & (1u << i)) != 0u) {
                if (i > 0u && !mips_cpu[i].cpu_active) {
                    uint32 spc = 0;
                    memcpy(&spc, &kn5800_cca[0x200u + i * 4u], 4);
                    if (spc == 0u)
                        memcpy(&spc, &kn5800_cca[0x20u], 4);
                    if (spc != 0u) {
                        start_pcs[i] = (t_uint64)(t_int64)(int32)spc;
                        kn5800_cpu_csr[i] = i | KN5800_CSR_IPI_PEND;
                        kn5800_cca[0x18] |= (uint8)(1u << i);
                    }
                } else if (mips_cpu[i].cpu_active) {
                    kn5800_cpu_csr[i] |= KN5800_CSR_IPI_PEND;
                }
            }
        }
        kn5800_update_irqs_locked();
        KN5800_IRQ_UNLOCK();
        ok = TRUE;
    } else if (pa >= 0x11800000ULL && pa < 0x12000000ULL) {
        uint32 node = (uint32)((pa - 0x11800000ULL) >> 19);
        uint32 off = (uint32)((pa - 0x11800000ULL) & 0x7FFFFu);
        ok = xmi_write(node, off, width, val);
    } else if (pa >= KN5800_VAXBI11_BASE && pa < KN5800_VAXBI11_END) {
        /* [VAXBI]: VAXBI11 16-node space via XMI Node 11 XBI */
        uint32 bi_node = (uint32)((pa - KN5800_VAXBI11_BASE) >> 13);
        uint32 bi_off = (uint32)(pa & 0x1FFFu);
        if (bi_node == 0u) {
            uint32 idx = (bi_off & 0x7Cu) >> 2;
            if (bi_off < 0x80u) {
                uint32 w = (uint32)val;
                if (idx == 1u)
                    w &= ~0x1000u; /* [VAXBI]: BICSR_BROKE (0x1000) is W1C */
                kn5800_bi0_regs[idx] = w;
            }
            ok = TRUE;
        } else if (bi_node == 1u && !(xna_dev.flags & DEV_DIS)) {
            ok = kn5800_xna_bi_write(bi_off, width, val);
        } else {
            ok = FALSE;
        }
    } else if (pa == 0x1FF800FCULL && (uint32)val == 0x48414C54u) {
        uint32 cpu = current_cpu_id();
        if (cpu > 0u)
            kn5800_cca[0x18] &= (uint8)~(1u << cpu);
        mips_cpu[cpu].halted = TRUE;
        ok = TRUE;
    } else if (pa >= 0x1FC00000ULL && pa < 0x20000000ULL) {
        ok = TRUE;
    }
#if MIPS_HAS_PTHREAD
    if (mips_ncpus > 1u)
        pthread_mutex_unlock(&mips_bus_lock);
#endif
    /* Start secondary vCPU threads outside mips_bus_lock to preserve lock order */
    for (i = 1; i < mips_ncpus && i < KN5800_MAX_CPUS; i++) {
        if (start_pcs[i] != 0ULL)
            mips_smp_start_cpu(i, start_pcs[i]);
    }
    return ok;
}

void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val)
{
    if (!mips_phys_read(pa, width, val))
        *val = 0;
}

void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val)
{
    ensure_ram();
    pa &= 0xFFFFFFFFULL;
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + KN5800_ROM_SIZE) {
        memcpy(kn5800_rom + (pa - 0x1FC00000ULL), &val, width);
        return;
    }
    mips_phys_write(pa, width, val);
}
