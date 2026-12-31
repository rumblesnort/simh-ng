/* kn02_io.c: DECstation 5000/200 & DECsystem 5200 (KN02 / 3MAX) board I/O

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
     [KN02SYS]   DECstation 5000/200 & DECsystem 5200 (KN02) System Module
                 Functional Specification (4MB TC slots, System CSR 0x1FF00000,
                 PMAZ-AA Slot 5, PMAD-AA Slot 6, Slot 7 ROM/DZ/RTC)
     [TCHW]      TURBOchannel Hardware Specification (EK-369AA-OD-006)
     [NCR53C94]  NCR 53C94 Advanced SCSI Controller Data Manual
     [AM7990]    AMD Am7990 LANCE Data Sheet
     [DS1287]    Dallas Semiconductor DS1287 / MC146818 Data Sheet
     [DC7085]    DEC DC7085 / DZ11 Asynchronous Multiplexer Technical Manual
     [NETBSD]    NetBSD 11.x pmax (kn02.h, dec_3max.c) - factual register/IRQ
                 cross-check only; no code copied
*/

#include "kn05/kn05_defs.h"
#include "mips_banner.h"
#include <stdlib.h>

extern UNIT cpu_unit;
extern uint32 mips_dz_read(uint32 offset);
extern void mips_dz_write(uint32 offset, uint32 data);

#define KN02_ROM_SIZE   (256u * 1024u)
#define KN02_SRAM_SIZE  (128u * 1024u)

#define KN02_PHYS_TC0   0x1E000000ULL
#define KN02_PHYS_TC1   0x1E400000ULL
#define KN02_PHYS_TC2   0x1E800000ULL
#define KN02_PHYS_TC3   0x1EC00000ULL
#define KN02_PHYS_TC5   0x1F400000ULL /* PMAZ-AA */
#define KN02_PHYS_TC6   0x1F800000ULL /* PMAD-AA */
#define KN02_PHYS_TC7   0x1FC00000ULL /* KN02SYS */

static uint8 *kn02_ram = NULL;
static t_addr kn02_ram_size = 0;
static uint8 kn02_rom[KN02_ROM_SIZE];
static uint8 pmaz_sram[KN02_SRAM_SIZE];
static uint8 pmad_sram[KN02_SRAM_SIZE];
static uint32 pmaz_dmar = 0;
static uint32 kn02_csr_ctl = 0;
static uint32 kn02_irq_pending = 0;

/* ESAR MAC: 08:00:2B:50:00:02 */
static const uint8 esar_mac[6] = { 0x08, 0x00, 0x2B, 0x50, 0x00, 0x02 };

static t_stat rom_reset(DEVICE *dptr);
static t_stat kn02_reset(DEVICE *dptr);

static UNIT rom_unit = { UDATA(NULL, UNIT_FIX, KN02_ROM_SIZE) };
static UNIT kn02_unit = { UDATA(NULL, 0, 0) };

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "KN02-AA 256KB REX Firmware ROM, PA 0x1FC00000";
}

static MTAB rom_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "KN02-AA 256KB REX Firmware ROM, PA 0x1FC00000", NULL, NULL, NULL, NULL, "Display ROM window" },
    { 0 }
};

static const char *kn02_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC KN02 System CSR (PA 0x1FF00000), PMAZ-AA (Slot 5), PMAD-AA (Slot 6)";
}

static MTAB kn02_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "DEC KN02 System CSR (PA 0x1FF00000), PMAZ-AA (Slot 5), PMAD-AA (Slot 6)", NULL, NULL, NULL, NULL, "Display KN02 configuration" },
    { 0 }
};

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 18, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

DEVICE kn02_dev = {
    "KN02", &kn02_unit, NULL, kn02_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &kn02_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &kn02_description
};

static void ensure_ram(void)
{
    if (kn02_ram == NULL || kn02_ram_size != cpu_unit.capac) {
        free(kn02_ram);
        kn02_ram_size = cpu_unit.capac;
        kn02_ram = (uint8 *)calloc(1, (size_t)kn02_ram_size);
        mips_board_ram_set(kn02_ram, 0ULL, kn02_ram_size);
    }
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    ensure_ram();
    return SCPE_OK;
}

static void kn02_update_irq(void)
{
    uint32 mask = (kn02_csr_ctl >> 16) & 0xFFu;
    if (kn02_irq_pending & mask)
        mips_irq_set(0, CAUSE_IP2);
    else
        mips_irq_clr(0, CAUSE_IP2);
}

static t_stat kn02_reset(DEVICE *dptr)
{
    (void)dptr;
    pmaz_dmar = 0;
    kn02_irq_pending = 0;
    kn02_csr_ctl = (cpu_unit.capac > (120u * 1024u * 1024u)) ? (1u << 9) : 0u;
    kn02_update_irq();
    return SCPE_OK;
}

void ioasic_irq_set(uint32 bit)
{
    if (bit & IO_INR_SCSI)
        kn02_irq_pending |= (1u << 5);
    if (bit & IO_INR_LANCE)
        kn02_irq_pending |= (1u << 6);
    kn02_update_irq();
}

void ioasic_irq_clr(uint32 bit)
{
    if (bit & IO_INR_SCSI)
        kn02_irq_pending &= ~(1u << 5);
    if (bit & IO_INR_LANCE)
        kn02_irq_pending &= ~(1u << 6);
    kn02_update_irq();
}

void mips_dz_irq_set(void)
{
    kn02_irq_pending |= (1u << 7);
    kn02_update_irq();
}

void mips_dz_irq_clr(void)
{
    kn02_irq_pending &= ~(1u << 7);
    kn02_update_irq();
}

void mips_tc_irq_set(uint32 slot)
{
    if (slot < 3u) {
        kn02_irq_pending |= (1u << slot);
        kn02_update_irq();
    }
}

void mips_tc_irq_clr(uint32 slot)
{
    if (slot < 3u) {
        kn02_irq_pending &= ~(1u << slot);
        kn02_update_irq();
    }
}

t_bool ioasic_scsi_dma_enabled(void)
{
    return TRUE;
}

t_bool ioasic_scsi_dma_is_read(void)
{
    return (pmaz_dmar & 0x80000000u) == 0;
}

uint32 ioasic_scsi_dma_page_rem(void)
{
    return 0;
}

t_bool ioasic_scsi_dma_ptr_ld_pending(void)
{
    return FALSE;
}

void ioasic_scsi_dma_to_mem(const uint8 *buf, uint32 len, uint8 *odd_byte, t_bool *has_odd)
{
    uint32 off = pmaz_dmar & 0x1FFFFu;
    uint32 i;
    (void)odd_byte;
    *has_odd = FALSE;
    for (i = 0; i < len; i++)
        pmaz_sram[(off + i) & 0x1FFFFu] = buf[i];
    pmaz_dmar = (pmaz_dmar & ~0x1FFFFu) | ((off + len) & 0x1FFFFu);
}

void ioasic_scsi_dma_from_mem(uint8 *buf, uint32 len)
{
    uint32 off = pmaz_dmar & 0x1FFFFu;
    uint32 i;
    for (i = 0; i < len; i++)
        buf[i] = pmaz_sram[(off + i) & 0x1FFFFu];
    pmaz_dmar = (pmaz_dmar & ~0x1FFFFu) | ((off + len) & 0x1FFFFu);
}

void pmad_sram_read(uint32 off, uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++)
        buf[i] = pmad_sram[(off + i) & 0x1FFFFu];
}

void pmad_sram_write(uint32 off, const uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++)
        pmad_sram[(off + i) & 0x1FFFFu] = buf[i];
}

t_bool ioasic_scc1_rx_dma_put(uint8 ch) { (void)ch; return FALSE; }
t_uint64 ioasic_lance_dmaptr_pa(void) { return 0; }
void kn05_ram_read_bytes(t_uint64 pa, uint8 *buf, uint32 len)
{
    ensure_ram();
    if (pa + len <= kn02_ram_size)
        memcpy(buf, kn02_ram + pa, len);
    else
        memset(buf, 0, len);
}
void kn05_ram_write_bytes(t_uint64 pa, const uint8 *buf, uint32 len)
{
    ensure_ram();
    if (pa + len <= kn02_ram_size) {
        memcpy(kn02_ram + pa, buf, len);
        mips_ifetch_invalidate_phys(pa, len);
    }
}

static uint32 esar_read(uint32 offset)
{
    uint32 idx = (offset >> 2) & 0x3Fu;
    if (idx < 6) return esar_mac[idx];
    if (idx >= 8 && idx < 14) return esar_mac[13 - idx];
    if (idx >= 16 && idx < 22) return esar_mac[idx - 16];
    if (idx == 24) return 0xFF;
    if (idx == 25) return 0x00;
    if (idx == 26) return 0x55;
    if (idx == 27) return 0xAA;
    return 0;
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    ensure_ram();
    if (ram_size)
        *ram_size = kn02_ram_size;
    return kn02_ram;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;
    if (pa < kn02_ram_size) {
        t_uint64 v = 0;
        memcpy(&v, kn02_ram + pa, width);
        *val = v;
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        *val = mips_banner_read((uint32)(pa - MIPS_BANNER_PHYS_BASE));
        return TRUE;
    }
    if (pa < KN02_PHYS_TC0)
        return FALSE;

    if (pa >= KN02_PHYS_TC0 && pa < KN02_PHYS_TC1) {
        uint32 v = 0;
        if (mips_tc_read(0, (uint32)(pa - KN02_PHYS_TC0), width, &v)) {
            *val = v;
            return TRUE;
        }
        return FALSE;
    }
    if (pa >= KN02_PHYS_TC1 && pa < KN02_PHYS_TC2) {
        uint32 v = 0;
        if (mips_tc_read(1, (uint32)(pa - KN02_PHYS_TC1), width, &v)) {
            *val = v;
            return TRUE;
        }
        return FALSE;
    }
    if (pa >= KN02_PHYS_TC2 && pa < KN02_PHYS_TC3) {
        uint32 v = 0;
        if (mips_tc_read(2, (uint32)(pa - KN02_PHYS_TC2), width, &v)) {
            *val = v;
            return TRUE;
        }
        return FALSE;
    }
    if (pa >= KN02_PHYS_TC3 && pa < KN02_PHYS_TC5)
        return FALSE;

    if (pa >= KN02_PHYS_TC5 && pa < KN02_PHYS_TC6) {
        uint32 off = (uint32)(pa - KN02_PHYS_TC5);
        if (off < 0x040000u) {
            *val = mips_asc_read(off);
            return TRUE;
        }
        if (off < 0x080000u) {
            *val = pmaz_dmar;
            return TRUE;
        }
        if (off < 0x0A0000u) {
            t_uint64 v = 0;
            memcpy(&v, pmaz_sram + (off - 0x080000u), width);
            *val = v;
            return TRUE;
        }
        *val = 0;
        return TRUE;
    }

    if (pa >= KN02_PHYS_TC6 && pa < KN02_PHYS_TC7) {
        uint32 off = (uint32)(pa - KN02_PHYS_TC6);
        if (off < KN02_SRAM_SIZE) {
            t_uint64 v = 0;
            memcpy(&v, pmad_sram + off, width);
            *val = v;
            return TRUE;
        }
        if (off >= 0x100000u && off < 0x140000u) {
            *val = mips_lance_read(off - 0x100000u);
            return TRUE;
        }
        if (off >= 0x1C0000u && off < 0x200000u) {
            uint32 b = esar_read(off - 0x1C0000u);
            *val = (width == 1) ? b : (b << 16);
            return TRUE;
        }
        *val = 0;
        return TRUE;
    }

    if (pa >= KN02_PHYS_TC7 && pa < 0x20000000ULL) {
        if (pa < KN02_PHYS_TC7 + KN02_ROM_SIZE) {
            t_uint64 v = 0;
            memcpy(&v, kn02_rom + (pa - KN02_PHYS_TC7), width);
            *val = v;
            return TRUE;
        }
        if (pa >= 0x1FE00000ULL && pa < 0x1FE80000ULL) {
            *val = mips_dz_read((uint32)(pa - 0x1FE00000ULL));
            return TRUE;
        }
        if (pa >= 0x1FE80000ULL && pa < 0x1FF00000ULL) {
            *val = mips_rtc_read((uint32)(pa - 0x1FE80000ULL));
            return TRUE;
        }
        if (pa >= 0x1FF00000ULL && pa < 0x1FF80000ULL) {
            *val = (kn02_csr_ctl & 0x00FFFF00u) | (kn02_irq_pending & 0x000000FFu);
            return TRUE;
        }
        *val = 0;
        return TRUE;
    }

    return FALSE;
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;
    if (pa < kn02_ram_size) {
        memcpy(kn02_ram + pa, &val, width);
        mips_ifetch_invalidate_phys(pa, width);
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        mips_banner_write((uint32)(pa - MIPS_BANNER_PHYS_BASE), (uint32)val);
        return TRUE;
    }
    if (pa < KN02_PHYS_TC0)
        return FALSE;

    if (pa >= KN02_PHYS_TC0 && pa < KN02_PHYS_TC1)
        return mips_tc_write(0, (uint32)(pa - KN02_PHYS_TC0), width, (uint32)val);
    if (pa >= KN02_PHYS_TC1 && pa < KN02_PHYS_TC2)
        return mips_tc_write(1, (uint32)(pa - KN02_PHYS_TC1), width, (uint32)val);
    if (pa >= KN02_PHYS_TC2 && pa < KN02_PHYS_TC3)
        return mips_tc_write(2, (uint32)(pa - KN02_PHYS_TC2), width, (uint32)val);
    if (pa >= KN02_PHYS_TC3 && pa < KN02_PHYS_TC5)
        return FALSE;

    if (pa >= KN02_PHYS_TC5 && pa < KN02_PHYS_TC6) {
        uint32 off = (uint32)(pa - KN02_PHYS_TC5);
        if (off < 0x040000u) {
            mips_asc_write(off, (uint32)val);
            return TRUE;
        }
        if (off < 0x080000u) {
            pmaz_dmar = (uint32)val;
            return TRUE;
        }
        if (off < 0x0A0000u) {
            memcpy(pmaz_sram + (off - 0x080000u), &val, width);
            return TRUE;
        }
        return TRUE;
    }

    if (pa >= KN02_PHYS_TC6 && pa < KN02_PHYS_TC7) {
        uint32 off = (uint32)(pa - KN02_PHYS_TC6);
        if (off < KN02_SRAM_SIZE) {
            memcpy(pmad_sram + off, &val, width);
            return TRUE;
        }
        if (off >= 0x100000u && off < 0x140000u) {
            mips_lance_write(off - 0x100000u, (uint32)val);
            return TRUE;
        }
        return TRUE;
    }

    if (pa >= KN02_PHYS_TC7 && pa < 0x20000000ULL) {
        if (pa >= 0x1FE00000ULL && pa < 0x1FE80000ULL) {
            mips_dz_write((uint32)(pa - 0x1FE00000ULL), (uint32)val);
            return TRUE;
        }
        if (pa >= 0x1FE80000ULL && pa < 0x1FF00000ULL) {
            mips_rtc_write((uint32)(pa - 0x1FE80000ULL), (uint32)val);
            return TRUE;
        }
        if (pa >= 0x1FF00000ULL && pa < 0x1FF80000ULL) {
            kn02_csr_ctl = (uint32)val & 0x00FFFF00u;
            kn02_update_irq();
            return TRUE;
        }
        if (pa == 0x1FF800FCULL && (uint32)val == 0x48414C54u) {
            CPU->halted = TRUE;
            return TRUE;
        }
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
    if (pa >= KN02_PHYS_TC7 && pa < KN02_PHYS_TC7 + KN02_ROM_SIZE) {
        memcpy(kn02_rom + (pa - KN02_PHYS_TC7), &val, width);
        return;
    }
    mips_phys_write(pa, width, val);
}
