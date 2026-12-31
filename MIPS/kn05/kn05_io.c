/* kn05_io.c: DECsystem 5900/260 (KN05) memory map, IOASIC, ESAR, and board CSRs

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
     [TCHW]      TURBOchannel Hardware Specification (EK-369AA-OD-006)
     [KN05SYS]   DECstation/DECsystem 5000/240 & 5900 Manuals (EK-PM38C-MG-002,
                 EK-D590A-SM): IOASIC DMA (pa << 3, 4KB chaining, SCR/SDR0/SDR1,
                 SCC TX DMA, write-0-to-clear SIR), ESAR, MCR, MBCSR/MBINT
     [NETBSD]    NetBSD 10.x/11.x pmax (kn03.h, kn05.h, ioasicreg.h) - factual
                 register/bitmask verification only; no code copied
     [LINUX-DEC] Linux 6.x DECstation (ioasic_addrs.h, kn03.h) - factual
                 register/bitmask verification only; no GPL code copied
*/

#include "kn05_defs.h"
#include "mips_hostfs.h"
#include "mips_banner.h"
#include <stdlib.h>
#include <time.h>

static t_uint64 kn05_monotonic_ns(void)
{
#if !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (t_uint64)ts.tv_sec * 1000000000ULL + (t_uint64)ts.tv_nsec;
#else
    return (t_uint64)sim_os_msec() * 1000000ULL;
#endif
}

#if defined(MIPS_MACH_MAXINE)
extern DEVICE xcfb_dev;
extern uint32 maxine_xcfb_vram_read(uint32 off, uint32 width);
extern void maxine_xcfb_vram_write(uint32 off, uint32 width, uint32 data);
extern uint32 maxine_ims332_read(uint32 off);
extern void maxine_ims332_write(uint32 off, uint32 data);
extern uint32 maxine_dtop_read(uint32 off);
extern void maxine_dtop_write(uint32 off, uint32 data);
extern uint32 maxine_bba_read(uint32 off);
extern void maxine_bba_write(uint32 off, uint32 data);
extern uint32 maxine_fdc_read(uint32 off);
extern void maxine_fdc_write(uint32 off, uint32 data);
#endif

extern UNIT cpu_unit;

static uint8 *kn05_ram = NULL;
static t_addr kn05_ram_size = 0;
static uint8 kn05_rom[KN05_ROM_SIZE];

/* IOASIC state */
static uint32 ioasic_regs[128];
static uint32 ioasic_csr = 0;
static uint32 ioasic_intr = 0;
static uint32 ioasic_imsk = 0;
static uint32 ioasic_scsi_dmaptr = 0;
static uint32 ioasic_scsi_nextptr = 0;
static uint32 ioasic_scsi_scr = 0;
static uint32 ioasic_scsi_sdr0 = 0;
static uint32 ioasic_scsi_sdr1 = 0;
static uint32 ioasic_scc_t1_ptr = 0;
static uint32 ioasic_scc_r1_ptr = 0;
static uint32 ioasic_scc_t2_ptr = 0;
static uint32 ioasic_lance_dmaptr = 0;
static uint32 ioasic_scc_r2_ptr = 0;

/* KN05 board CSRs */
static uint32 kn05_mcr = 0;
static uint32 kn05_mbcsr = 0;
static uint32 kn05_mbint = 0;

/* ESAR MAC: 08:00:2B:59:00:01 */
static const uint8 esar_mac[6] = { 0x08, 0x00, 0x2B, 0x59, 0x00, 0x01 };

static t_stat rom_reset(DEVICE *dptr);
static t_stat ioasic_reset(DEVICE *dptr);
static t_stat ioasic_svc(UNIT *uptr);

static UNIT rom_unit = { UDATA(NULL, UNIT_FIX, KN05_ROM_SIZE) };
static UNIT ioasic_unit = { UDATA(&ioasic_svc, 0, 0) };

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    return "256KB REX Firmware ROM, PA 0x1C000000/0x1FC00000";
#else
    return "KN05-AA 256KB REX Firmware ROM, PA 0x1F800000/0x1FC00000";
#endif
}

static MTAB rom_mod[] = {
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    { MTAB_XTD|MTAB_VDV, 0, "256KB REX Firmware ROM, PA 0x1C000000/0x1FC00000", NULL, NULL, NULL, NULL, "Display ROM window" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "KN05-AA 256KB REX Firmware ROM, PA 0x1F800000/0x1FC00000", NULL, NULL, NULL, NULL, "Display ROM window" },
#endif
    { 0 }
};

static const char *ioasic_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    return "DEC IOASIC, PA 0x1C040000, SCSI/LANCE/SCC DMA, ESAR, MCR";
#else
    return "DEC KN05 I/O ASIC, PA 0x1F840000, SCSI/LANCE/SCC DMA, ESAR, MCR, MBCSR";
#endif
}

static MTAB ioasic_mod[] = {
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    { MTAB_XTD|MTAB_VDV, 0, "DEC IOASIC, PA 0x1C040000, SCSI/LANCE/SCC DMA, ESAR, MCR", NULL, NULL, NULL, NULL, "Display IOASIC configuration" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "DEC KN05 I/O ASIC, PA 0x1F840000, SCSI/LANCE/SCC DMA, ESAR, MCR, MBCSR", NULL, NULL, NULL, NULL, "Display IOASIC configuration" },
#endif
    { 0 }
};

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 18, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

#define IOASIC_DBG_REG      0x0001u

static DEBTAB ioasic_debug[] = {
    { "REG", IOASIC_DBG_REG, "IOASIC/ESAR register activity" },
    { 0 }
};

DEVICE ioasic_dev = {
    "IOASIC", &ioasic_unit, NULL, ioasic_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &ioasic_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, ioasic_debug,
    NULL, NULL, NULL, NULL, NULL, &ioasic_description
};

static void ensure_ram(void)
{
    if (kn05_ram == NULL || kn05_ram_size != cpu_unit.capac) {
        free(kn05_ram);
        kn05_ram_size = cpu_unit.capac;
        kn05_ram = (uint8 *)calloc(1, (size_t)kn05_ram_size);
        mips_board_ram_set(kn05_ram, 0ULL, kn05_ram_size);
    }
}

static t_stat rom_reset(DEVICE *dptr)
{
    ensure_ram();
    return SCPE_OK;
}

static void ioasic_update_irq(void)
{
    if (ioasic_intr & ioasic_imsk)
        mips_irq_set(0, IOASIC_CPU_IRQ);
    else
        mips_irq_clr(0, IOASIC_CPU_IRQ);
}

void ioasic_irq_set(uint32 bit)
{
    ioasic_intr |= bit;
    ioasic_update_irq();
}

void ioasic_irq_clr(uint32 bit)
{
    ioasic_intr &= ~bit;
    ioasic_update_irq();
}

void mips_tc_irq_set(uint32 slot)
{
#if defined(MIPS_MACH_3MIN)
    /* [NETBSD] KN02-BA/KN04-BA (3MIN): TC option slots 0..2 wire directly to CPU IP2..IP4. */
    if (slot < 3u)
        mips_irq_set(0, CAUSE_IP2 << slot);
#elif defined(MIPS_MACH_MAXINE)
    /* [NETBSD] KN02-CA/KN04-CA (MAXINE): TC slot 0 = IOASIC bit 12, slot 1 = bit 5. */
    if (slot == 0u)
        ioasic_irq_set(1u << 12);
    else if (slot == 1u)
        ioasic_irq_set(1u << 5);
#else
    /* KN03/KN05 IOASIC_INTR TC option slots 0..2 are bits 11..13 (0x0800/0x1000/0x2000). */
    if (slot < 3u)
        ioasic_irq_set(1u << (11u + slot));
#endif
}

void mips_tc_irq_clr(uint32 slot)
{
#if defined(MIPS_MACH_3MIN)
    if (slot < 3u)
        mips_irq_clr(0, CAUSE_IP2 << slot);
#elif defined(MIPS_MACH_MAXINE)
    if (slot == 0u)
        ioasic_irq_clr(1u << 12);
    else if (slot == 1u)
        ioasic_irq_clr(1u << 5);
#else
    if (slot < 3u)
        ioasic_irq_clr(1u << (11u + slot));
#endif
}

static t_stat ioasic_reset(DEVICE *dptr)
{
    memset(ioasic_regs, 0, sizeof(ioasic_regs));
    ioasic_csr = 0;
    ioasic_intr = 0;
    ioasic_imsk = 0;
    ioasic_scsi_dmaptr = 0;
    ioasic_scsi_nextptr = 0;
    ioasic_scsi_scr = 0;
    ioasic_scsi_sdr0 = 0;
    ioasic_scsi_sdr1 = 0;
    kn05_mcr = (cpu_unit.capac > (120u * 1024u * 1024u)) ? 0x2000u : 0u;
    kn05_mbcsr = 0;
    kn05_mbint = 0;
    ioasic_scc_t1_ptr = 0;
    ioasic_scc_r1_ptr = 0;
    ioasic_scc_t2_ptr = 0;
    ioasic_lance_dmaptr = 0;
    ioasic_scc_r2_ptr = 0;
    sim_cancel(&ioasic_unit);
    ioasic_update_irq();
    return SCPE_OK;
}

static t_stat ioasic_svc(UNIT *uptr)
{
    ensure_ram();
    if (ioasic_csr & IO_SSR_SCC1_TX_DMA_EN) {
        t_uint64 pa = (t_uint64)(ioasic_scc_t2_ptr >> 3);
        if ((pa & 0xFFFu) != 0) {
            t_uint64 page = pa >> 12;
            while (pa + 4u <= kn05_ram_size) {
                uint32 w = 0;
                memcpy(&w, kn05_ram + pa, 4);
                sim_putchar((uint8)((w >> 8) & 0xFFu));
                pa += 4u;
                if ((pa >> 12) != page)
                    break;
            }
            ioasic_scc_t2_ptr = (uint32)(pa << 3);
            ioasic_irq_set(IO_INR_T2_PAGE_END);
        }
    }
    if (ioasic_csr & IO_SSR_SCC0_TX_DMA_EN) {
        t_uint64 pa = (t_uint64)(ioasic_scc_t1_ptr >> 3);
        if ((pa & 0xFFFu) != 0) {
            t_uint64 page = pa >> 12;
            while (pa + 4u <= kn05_ram_size) {
#if defined(MIPS_MACH_MAXINE)
                uint32 w = 0;
                memcpy(&w, kn05_ram + pa, 4);
                sim_putchar((uint8)((w >> 8) & 0xFFu));
#endif
                pa += 4u;
                if ((pa >> 12) != page)
                    break;
            }
            ioasic_scc_t1_ptr = (uint32)(pa << 3);
            ioasic_irq_set(IO_INR_T1_PAGE_END);
        }
    }
    return SCPE_OK;
}

static uint32 ioasic_read(uint32 offset)
{
    uint32 reg = offset & 0x3FFu;
    uint32 val;
    switch (reg) {
    case 0x000: val = ioasic_scsi_dmaptr; break;
    case 0x010: val = ioasic_scsi_nextptr; break;
    case 0x030: val = ioasic_scc_t1_ptr; break;
    case 0x040: val = ioasic_scc_r1_ptr; break;
    case 0x050: val = ioasic_scc_t2_ptr; break;
    case 0x020: val = ioasic_lance_dmaptr; break;
    case 0x060: val = ioasic_scc_r2_ptr; break;
    case 0x100: val = ioasic_csr; break;
    case 0x110: val = ioasic_intr; break;
    case 0x120: val = ioasic_imsk; break;
    case 0x1B0: val = ioasic_scsi_scr; break;
    case 0x1C0: val = ioasic_scsi_sdr0; break;
    case 0x1D0: val = ioasic_scsi_sdr1; break;
    case 0x1E0: val = (uint32)(kn05_monotonic_ns() / 40ULL); break; /* 25 MHz TC bus cycle counter */
    default:    val = ioasic_regs[(reg >> 2) & 0x7Fu]; break;
    }
    if (reg == 0x020 || reg == 0x100 || reg == 0x110 || reg == 0x120) {
        sim_debug(IOASIC_DBG_REG, &ioasic_dev, "RD reg=0x%03X val=0x%08X pc=%08X\n",
                  reg, val, (uint32)CPU->pc);
    }
    return val;
}

static void ioasic_write(uint32 offset, uint32 val)
{
    uint32 reg = offset & 0x3FFu;
    if (reg == 0x020 || reg == 0x100 || reg == 0x110 || reg == 0x120) {
        sim_debug(IOASIC_DBG_REG, &ioasic_dev, "WR reg=0x%03X val=0x%08X pc=%08X\n",
                  reg, val, (uint32)CPU->pc);
    }
    switch (reg) {
    case 0x000: ioasic_scsi_dmaptr = val; break;
    case 0x010: ioasic_scsi_nextptr = val; break;
    case 0x030:
        ioasic_scc_t1_ptr = val;
        if ((ioasic_csr & IO_SSR_SCC0_TX_DMA_EN) && (((val >> 3) & 0xFFFu) != 0))
            sim_activate(&ioasic_unit, 50);
        break;
    case 0x040: ioasic_scc_r1_ptr = val; break;
    case 0x050:
        ioasic_scc_t2_ptr = val;
        if ((ioasic_csr & IO_SSR_SCC1_TX_DMA_EN) && (((val >> 3) & 0xFFFu) != 0))
            sim_activate(&ioasic_unit, 50);
        break;
    case 0x020: ioasic_lance_dmaptr = val; break;
    case 0x060: ioasic_scc_r2_ptr = val; break;
    case 0x100:
        ioasic_csr = val;
        if (((val & IO_SSR_SCC1_TX_DMA_EN) && (((ioasic_scc_t2_ptr >> 3) & 0xFFFu) != 0)) ||
            ((val & IO_SSR_SCC0_TX_DMA_EN) && (((ioasic_scc_t1_ptr >> 3) & 0xFFFu) != 0)))
            sim_activate(&ioasic_unit, 50);
        break;
    case 0x110:
        ioasic_intr = (ioasic_intr & 0x0000FFFFu) | (ioasic_intr & val & 0xFFFF0000u);
        ioasic_update_irq();
        break;
    case 0x120: ioasic_imsk = val; ioasic_update_irq(); break;
    case 0x1B0: ioasic_scsi_scr = val & 0x3u; break;
    case 0x1C0: ioasic_scsi_sdr0 = val; break;
    case 0x1D0: ioasic_scsi_sdr1 = val; break;
    default:    ioasic_regs[(reg >> 2) & 0x7Fu] = val; break;
    }
}

t_bool ioasic_scsi_dma_enabled(void)
{
    return (ioasic_csr & IO_SSR_SCSI_DMA_EN) != 0;
}

t_bool ioasic_scsi_dma_is_read(void)
{
    return (ioasic_csr & IO_SSR_SCSI_DMA_DIR) != 0;
}

uint32 ioasic_scsi_dma_page_rem(void)
{
    uint32 pa = ioasic_scsi_dmaptr >> 3;
    uint32 start_off = (ioasic_scsi_scr & 3u) * 2u;
    uint32 off = (pa & 0xFFFu) + start_off;
    return (off < 0x1000u) ? (0x1000u - off) : 0x1000u;
}

t_bool ioasic_scsi_dma_ptr_ld_pending(void)
{
    return ((ioasic_intr & IO_INR_SCSI_DMA_PTR_LD) != 0u) &&
           ((ioasic_imsk & IO_INR_SCSI_DMA_PTR_LD) != 0u);
}

void ioasic_scsi_dma_to_mem(const uint8 *buf, uint32 len, uint8 *odd_byte, t_bool *has_odd)
{
    uint32 even_len = len & ~1u;
    uint32 start_off = (ioasic_scsi_scr & 3u) * 2u;
    uint32 pos = start_off;
    uint32 i = 0;
    uint8 blk[8];
    t_uint64 pa = (t_uint64)(ioasic_scsi_dmaptr >> 3);

    ensure_ram();
    *has_odd = FALSE;
    memset(blk, 0, sizeof(blk));
    if (start_off > 0 && pa + start_off <= kn05_ram_size)
        memcpy(blk, kn05_ram + pa, start_off);

    while (i < even_len) {
        if (pos == 0u && (even_len - i) >= 8u) {
            /* Bulk page-chunk memcpy + 1 SMC invalidation per contiguous 4 KB page */
            uint32 page_rem = 0x1000u - (uint32)(pa & 0xFFFu);
            uint32 bulk = (even_len - i);
            if (bulk > page_rem)
                bulk = page_rem;
            bulk &= ~7u;
            if (bulk >= 8u) {
                t_uint64 prev_page = pa >> 12;
                if (pa <= kn05_ram_size && (t_uint64)bulk <= kn05_ram_size - pa) {
                    memcpy(kn05_ram + pa, buf + i, bulk);
                    mips_ifetch_invalidate_phys(pa, bulk);
                }
                pa += bulk;
                i += bulk;
                if ((pa >> 12) != prev_page) {
                    ioasic_scsi_dmaptr = ioasic_scsi_nextptr;
                    pa = (t_uint64)(ioasic_scsi_dmaptr >> 3);
                    ioasic_irq_set(IO_INR_SCSI_DMA_PTR_LD);
                }
                continue;
            }
        }
        {
            uint32 space = 8u - pos;
            uint32 chunk = even_len - i;
            if (chunk > space)
                chunk = space;
            memcpy(blk + pos, buf + i, chunk);
            pos += chunk;
            i += chunk;
            if (pos == 8u) {
                t_uint64 prev_page = pa >> 12;
                uint32 page_rem = 0x1000u - (uint32)(pa & 0xFFFu);
                uint32 first = (page_rem < 8u) ? page_rem : 8u;
                if (pa <= kn05_ram_size && (t_uint64)first <= kn05_ram_size - pa) {
                    memcpy(kn05_ram + pa, blk, first);
                    mips_ifetch_invalidate_phys(pa, first);
                }
                pa += first;
                if ((pa >> 12) != prev_page) {
                    ioasic_scsi_dmaptr = ioasic_scsi_nextptr;
                    pa = (t_uint64)(ioasic_scsi_dmaptr >> 3);
                    ioasic_irq_set(IO_INR_SCSI_DMA_PTR_LD);
                }
                if (first < 8u) {
                    uint32 rem8 = 8u - first;
                    if (pa <= kn05_ram_size && (t_uint64)rem8 <= kn05_ram_size - pa) {
                        memcpy(kn05_ram + pa, blk + first, rem8);
                        mips_ifetch_invalidate_phys(pa, rem8);
                    }
                    pa += rem8;
                }
                pos = 0;
                memset(blk, 0, sizeof(blk));
            }
        }
    }

    ioasic_scsi_dmaptr = (uint32)(pa << 3);
    ioasic_scsi_scr = (pos >> 1) & 3u;
    memcpy(&ioasic_scsi_sdr0, blk + 0, 4);
    memcpy(&ioasic_scsi_sdr1, blk + 4, 4);

    if (len & 1u) {
        *odd_byte = buf[len - 1];
        *has_odd = TRUE;
    }
}

void ioasic_scsi_dma_from_mem(uint8 *buf, uint32 len)
{
    uint32 i = 0;
    t_uint64 pa = (t_uint64)(ioasic_scsi_dmaptr >> 3);

    ensure_ram();
    while (i < len) {
        uint32 chunk = len - i;
        uint32 page_rem = 0x1000u - (uint32)(pa & 0xFFFu);
        if (chunk > page_rem)
            chunk = page_rem;
        if (pa + chunk <= kn05_ram_size)
            memcpy(buf + i, kn05_ram + pa, chunk);
        else
            memset(buf + i, 0, chunk);
        i += chunk;
        pa += chunk;
        if ((pa & 0xFFFu) == 0) {
            ioasic_scsi_dmaptr = ioasic_scsi_nextptr;
            pa = (t_uint64)(ioasic_scsi_dmaptr >> 3);
            ioasic_irq_set(IO_INR_SCSI_DMA_PTR_LD);
        }
    }
    ioasic_scsi_dmaptr = (uint32)(pa << 3);
}

t_bool ioasic_scc1_rx_dma_put(uint8 ch)
{
    t_uint64 pa;
#if defined(MIPS_MACH_MAXINE)
    if (!(ioasic_csr & IO_SSR_SCC0_RX_DMA_EN))
        return FALSE;
    ensure_ram();
    pa = (t_uint64)(ioasic_scc_r1_ptr >> 3);
    if (pa + 3 < kn05_ram_size) {
        kn05_ram[pa]     = 0;
        kn05_ram[pa + 1] = ch;
        kn05_ram[pa + 2] = 0;
        kn05_ram[pa + 3] = 0;
        mips_ifetch_invalidate_phys(pa, 4u);
    }
    pa += 4;
    ioasic_scc_r1_ptr = (uint32)(pa << 3);
    if ((pa & 0x7FFu) == 0)
        ioasic_irq_set(IO_INR_R1_HALF_PAGE);
    return TRUE;
#else
    if (!(ioasic_csr & IO_SSR_SCC1_RX_DMA_EN))
        return FALSE;
    ensure_ram();
    pa = (t_uint64)(ioasic_scc_r2_ptr >> 3);
    if (pa + 3 < kn05_ram_size) {
        kn05_ram[pa]     = 0;
        kn05_ram[pa + 1] = ch;
        kn05_ram[pa + 2] = 0;
        kn05_ram[pa + 3] = 0;
        mips_ifetch_invalidate_phys(pa, 4u);
    }
    pa += 4;
    ioasic_scc_r2_ptr = (uint32)(pa << 3);
    if ((pa & 0x7FFu) == 0)
        ioasic_irq_set(IO_INR_R2_HALF_PAGE);
    return TRUE;
#endif
}

t_uint64 ioasic_lance_dmaptr_pa(void)
{
    return ((t_uint64)(ioasic_lance_dmaptr >> 3)) & ~0x1FFFFULL;
}

void kn05_ram_read_bytes(t_uint64 pa, uint8 *buf, uint32 len)
{
    ensure_ram();
    if (pa + len <= kn05_ram_size)
        memcpy(buf, kn05_ram + pa, len);
    else if (pa < kn05_ram_size) {
        uint32 avail = (uint32)(kn05_ram_size - pa);
        memcpy(buf, kn05_ram + pa, avail);
        memset(buf + avail, 0, len - avail);
    } else {
        memset(buf, 0, len);
    }
}

void kn05_ram_write_bytes(t_uint64 pa, const uint8 *buf, uint32 len)
{
    ensure_ram();
    if (pa + len <= kn05_ram_size) {
        memcpy(kn05_ram + pa, buf, len);
        mips_ifetch_invalidate_phys(pa, len);
    } else if (pa < kn05_ram_size) {
        uint32 avail = (uint32)(kn05_ram_size - pa);
        memcpy(kn05_ram + pa, buf, avail);
        mips_ifetch_invalidate_phys(pa, avail);
    }
}

static uint32 esar_read(uint32 offset)
{
    uint32 idx = (offset >> 2) & 0x3Fu;
    uint32 val = 0;
    if (idx < 6) val = esar_mac[idx];
    else if (idx >= 8 && idx < 14) val = esar_mac[13 - idx];
    else if (idx >= 16 && idx < 22) val = esar_mac[idx - 16];
    else if (idx == 24) val = 0xFF;
    else if (idx == 25) val = 0x00;
    else if (idx == 26) val = 0x55;
    else if (idx == 27) val = 0xAA;
    sim_debug(IOASIC_DBG_REG, &ioasic_dev, "ESAR idx=%u val=0x%02X pc=%08X\n",
              idx, val, (uint32)CPU->pc);
    return val;
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    ensure_ram();
    if (ram_size)
        *ram_size = kn05_ram_size;
    return kn05_ram;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;
    if (pa < kn05_ram_size) {
        t_uint64 v = 0;
        memcpy(&v, kn05_ram + pa, width);
        *val = v;
        return TRUE;
    }
    if (pa < KN05_PHYS_TC0) {
#if defined(MIPS_MACH_MAXINE)
        if (pa >= 0x0A000000ULL && pa < 0x0A100000ULL && !(xcfb_dev.flags & DEV_DIS)) {
            *val = maxine_xcfb_vram_read((uint32)(pa - 0x0A000000ULL), width);
            return TRUE;
        }
#endif
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
        if (pa >= 0x0C000000ULL && pa < 0x10000000ULL) {
#if defined(MIPS_MACH_MAXINE)
            if (pa >= 0x0CA00000ULL && pa < 0x0CC00000ULL) {
                *val = (uint32)(kn05_monotonic_ns() / 1000ULL); /* 1 MHz XINE_REG_FCTR */
                return TRUE;
            }
#endif
            *val = (pa < KN05_PHYS_ERRADR) ? kn05_mcr : 0;
            return TRUE;
        }
#endif
        return FALSE; /* Unpopulated RAM -> bus error */
    }

    if ((pa >= KN05_PHYS_ROM0 && pa < KN05_PHYS_ROM0 + KN05_ROM_SIZE) ||
        (pa >= KN05_PHYS_ROM1 && pa < KN05_PHYS_ROM1 + KN05_ROM_SIZE)) {
        uint32 off = (uint32)(pa & (KN05_ROM_SIZE - 1u));
        t_uint64 v = 0;
        memcpy(&v, kn05_rom + off, width);
        *val = v;
        return TRUE;
    }

    if (pa >= KN05_PHYS_TC0 && pa < KN05_PHYS_TC1) {
        uint32 v = 0;
        if (mips_tc_read(0, (uint32)(pa - KN05_PHYS_TC0), width, &v)) {
            *val = v;
            return TRUE;
        }
        return FALSE;
    }
    if (pa >= KN05_PHYS_TC1 && pa < KN05_PHYS_TC2) {
        uint32 v = 0;
        if (mips_tc_read(1, (uint32)(pa - KN05_PHYS_TC1), width, &v)) {
            *val = v;
            return TRUE;
        }
        return FALSE;
    }
    if (pa >= KN05_PHYS_TC2 && pa < KN05_PHYS_IOASIC) {
        uint32 v = 0;
        if (mips_tc_read(2, (uint32)(pa - KN05_PHYS_TC2), width, &v)) {
            *val = v;
            return TRUE;
        }
        return FALSE;
    }
    if (pa >= KN05_PHYS_IOASIC && pa < KN05_PHYS_ESAR) {
        *val = ioasic_read((uint32)(pa - KN05_PHYS_IOASIC));
        return TRUE;
    }
    if (pa >= KN05_PHYS_ESAR && pa < KN05_PHYS_LANCE) {
        *val = esar_read((uint32)(pa - KN05_PHYS_ESAR));
        return TRUE;
    }
    if (pa >= KN05_PHYS_LANCE && pa < KN05_PHYS_SCC0) {
        *val = mips_lance_read((uint32)(pa - KN05_PHYS_LANCE));
        return TRUE;
    }
    if (pa >= KN05_PHYS_SCC0 && pa < KN05_PHYS_SCC0 + 0x40000ULL) {
        *val = mips_scc_read(0, (uint32)(pa - KN05_PHYS_SCC0));
        return TRUE;
    }
    if (pa >= KN05_PHYS_SCC1 && pa < KN05_PHYS_SCC1 + 0x40000ULL) {
        *val = mips_scc_read(1, (uint32)(pa - KN05_PHYS_SCC1));
        return TRUE;
    }
    if (pa >= KN05_PHYS_RTC && pa < KN05_PHYS_RTC + 0x40000ULL) {
        *val = mips_rtc_read((uint32)(pa - KN05_PHYS_RTC));
        return TRUE;
    }
#if defined(MIPS_MACH_MAXINE)
    if (pa >= 0x1C140000ULL && pa < 0x1C180000ULL && !(xcfb_dev.flags & DEV_DIS)) {
        *val = maxine_ims332_read((uint32)(pa - 0x1C140000ULL));
        return TRUE;
    }
    if (pa >= KN05_PHYS_ISDN && pa < KN05_PHYS_DTOP) {
        *val = maxine_bba_read((uint32)(pa - KN05_PHYS_ISDN));
        return TRUE;
    }
    if (pa >= KN05_PHYS_DTOP && pa < KN05_PHYS_FLOPPY) {
        *val = maxine_dtop_read((uint32)(pa - KN05_PHYS_DTOP));
        return TRUE;
    }
    if (pa >= KN05_PHYS_FLOPPY && pa < KN05_PHYS_SCSI) {
        *val = maxine_fdc_read((uint32)(pa - KN05_PHYS_FLOPPY));
        return TRUE;
    }
#endif
    if (pa >= KN05_PHYS_SCSI && pa < KN05_PHYS_SCSI + 0x40000ULL) {
        *val = mips_asc_read((uint32)(pa - KN05_PHYS_SCSI));
        return TRUE;
    }
#if defined(MIPS_MACH_MAXINE)
    /*
     * Workaround for ULTRIX V4.5 (Rev. 47) lnprobe() on MAXINE (cpu == 29):
     * at 0x8018C924..0x8018C950, the branch for MAXINE's 0x1C040000 table
     * (0x802C9C48) is unreachable and falls through to the 3MAX+ table
     * (0x802C9CA0: IOASIC 0x1F840000, ESAR 0x1F880000, LANCE 0x1F8C0000).
     * Alias those three unused windows on MAXINE so ln0 initializes cleanly.
     */
    if (pa >= 0x1F840000ULL && pa < 0x1F880000ULL) {
        *val = ioasic_read((uint32)(pa - 0x1F840000ULL));
        return TRUE;
    }
    if (pa >= 0x1F880000ULL && pa < 0x1F8C0000ULL) {
        *val = esar_read((uint32)(pa - 0x1F880000ULL));
        return TRUE;
    }
    if (pa >= 0x1F8C0000ULL && pa < 0x1F900000ULL) {
        *val = mips_lance_read((uint32)(pa - 0x1F8C0000ULL));
        return TRUE;
    }
#endif
    /* Clean-Room Firmware HOSTFS doorbell (PA 0x1FBF0000..0x1FBF000F) [SIMH-HOSTFS] */
    if (pa >= MIPS_HOSTFS_PHYS_BASE && pa < MIPS_HOSTFS_PHYS_BASE + MIPS_HOSTFS_MMIO_SIZE) {
        *val = mips_hostfs_read((uint32)(pa - MIPS_HOSTFS_PHYS_BASE));
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        *val = mips_banner_read((uint32)(pa - MIPS_BANNER_PHYS_BASE));
        return TRUE;
    }
    if (pa >= KN05_PHYS_MCR && pa < KN05_PHYS_ERRADR) {
        *val = kn05_mcr;
        return TRUE;
    }
    if (pa >= KN05_PHYS_ERRADR && pa < KN05_PHYS_MBCSR) {
        *val = 0;
        return TRUE;
    }
    if (pa >= KN05_PHYS_MBCSR && pa < KN05_PHYS_MBINT) {
        *val = kn05_mbcsr;
        return TRUE;
    }
    if (pa >= KN05_PHYS_MBINT && pa < 0x20000000ULL) {
        *val = kn05_mbint;
        return TRUE;
    }
    if (pa >= KN05_PHYS_ROM0 && pa < 0x20000000ULL) {
        *val = 0;
        return TRUE;
    }

    return FALSE;
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;
    if (pa < kn05_ram_size) {
        memcpy(kn05_ram + pa, &val, width);
        mips_ifetch_invalidate_phys(pa, width);
        return TRUE;
    }
    if (pa < KN05_PHYS_TC0) {
#if defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
        if (pa >= 0x0C000000ULL && pa < 0x10000000ULL) {
            if (pa < KN05_PHYS_ERRADR)
                kn05_mcr = (uint32)val;
            return TRUE;
        }
#if defined(MIPS_MACH_MAXINE)
        if (pa >= 0x0A000000ULL && pa < 0x0A100000ULL && !(xcfb_dev.flags & DEV_DIS)) {
            maxine_xcfb_vram_write((uint32)(pa - 0x0A000000ULL), width, (uint32)val);
            return TRUE;
        }
#endif
#endif
        return FALSE;
    }

    if (pa >= KN05_PHYS_TC0 && pa < KN05_PHYS_TC1)
        return mips_tc_write(0, (uint32)(pa - KN05_PHYS_TC0), width, (uint32)val);
    if (pa >= KN05_PHYS_TC1 && pa < KN05_PHYS_TC2)
        return mips_tc_write(1, (uint32)(pa - KN05_PHYS_TC1), width, (uint32)val);
    if (pa >= KN05_PHYS_TC2 && pa < KN05_PHYS_IOASIC)
        return mips_tc_write(2, (uint32)(pa - KN05_PHYS_TC2), width, (uint32)val);
    if (pa >= KN05_PHYS_IOASIC && pa < KN05_PHYS_ESAR) {
        ioasic_write((uint32)(pa - KN05_PHYS_IOASIC), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_LANCE && pa < KN05_PHYS_SCC0) {
        mips_lance_write((uint32)(pa - KN05_PHYS_LANCE), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_SCC0 && pa < KN05_PHYS_SCC0 + 0x40000ULL) {
        mips_scc_write(0, (uint32)(pa - KN05_PHYS_SCC0), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_SCC1 && pa < KN05_PHYS_SCC1 + 0x40000ULL) {
        mips_scc_write(1, (uint32)(pa - KN05_PHYS_SCC1), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_RTC && pa < KN05_PHYS_RTC + 0x40000ULL) {
        mips_rtc_write((uint32)(pa - KN05_PHYS_RTC), (uint32)val);
        return TRUE;
    }
#if defined(MIPS_MACH_MAXINE)
    if (pa >= 0x1C140000ULL && pa < 0x1C180000ULL && !(xcfb_dev.flags & DEV_DIS)) {
        maxine_ims332_write((uint32)(pa - 0x1C140000ULL), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_ISDN && pa < KN05_PHYS_DTOP) {
        maxine_bba_write((uint32)(pa - KN05_PHYS_ISDN), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_DTOP && pa < KN05_PHYS_FLOPPY) {
        maxine_dtop_write((uint32)(pa - KN05_PHYS_DTOP), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_FLOPPY && pa < KN05_PHYS_SCSI) {
        maxine_fdc_write((uint32)(pa - KN05_PHYS_FLOPPY), (uint32)val);
        return TRUE;
    }
#endif
    if (pa >= KN05_PHYS_SCSI && pa < KN05_PHYS_SCSI + 0x40000ULL) {
        mips_asc_write((uint32)(pa - KN05_PHYS_SCSI), (uint32)val);
        return TRUE;
    }
#if defined(MIPS_MACH_MAXINE)
    /* ULTRIX V4.5 (Rev. 47) MAXINE lnprobe() alias (see mips_phys_read). */
    if (pa >= 0x1F840000ULL && pa < 0x1F880000ULL) {
        ioasic_write((uint32)(pa - 0x1F840000ULL), (uint32)val);
        return TRUE;
    }
    if (pa >= 0x1F8C0000ULL && pa < 0x1F900000ULL) {
        mips_lance_write((uint32)(pa - 0x1F8C0000ULL), (uint32)val);
        return TRUE;
    }
#endif
    /* Clean-Room Firmware HOSTFS doorbell (PA 0x1FBF0000..0x1FBF000F) [SIMH-HOSTFS] */
    if (pa >= MIPS_HOSTFS_PHYS_BASE && pa < MIPS_HOSTFS_PHYS_BASE + MIPS_HOSTFS_MMIO_SIZE) {
        mips_hostfs_write((uint32)(pa - MIPS_HOSTFS_PHYS_BASE), (uint32)val);
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        mips_banner_write((uint32)(pa - MIPS_BANNER_PHYS_BASE), (uint32)val);
        return TRUE;
    }
    if (pa >= KN05_PHYS_MCR && pa < KN05_PHYS_ERRADR) {
        kn05_mcr = (uint32)val;
        return TRUE;
    }
    if (pa >= KN05_PHYS_ERRADR && pa < KN05_PHYS_MBCSR) {
        return TRUE;
    }
    if (pa >= KN05_PHYS_MBCSR && pa < KN05_PHYS_MBINT) {
        kn05_mbcsr = (uint32)val;
        return TRUE;
    }
    if (pa == 0x1FF800FCULL && (uint32)val == 0x48414C54u) {
        CPU->halted = TRUE;
        return TRUE;
    }
    if (pa >= KN05_PHYS_MBINT && pa < 0x20000000ULL) {
        kn05_mbint &= ~(uint32)val;
        return TRUE;
    }
    if (pa >= KN05_PHYS_ROM0 && pa < 0x20000000ULL) {
        return TRUE;
    }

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
    if ((pa >= KN05_PHYS_ROM0 && pa < KN05_PHYS_ROM0 + KN05_ROM_SIZE) ||
        (pa >= KN05_PHYS_ROM1 && pa < KN05_PHYS_ROM1 + KN05_ROM_SIZE)) {
        uint32 off = (uint32)(pa & (KN05_ROM_SIZE - 1u));
        memcpy(kn05_rom + off, &val, width);
        return;
    }
    mips_phys_write(pa, width, val);
}
