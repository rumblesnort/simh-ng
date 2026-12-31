/* kn01_io.c: DECstation 3100/2100 (KN01 / PMAX) & DECsystem 5100 (KN230 / MIPSmate)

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
     [KN01SYS]   DECstation 3100/2100 (KN01) Functional Specification
     [KN230SYS]  DECsystem 5100 (KN230) System Manual
     [DC7061]    DEC DC7061 SII SCSI Interface Chip Specification
     [DC7085]    DEC DC7085 / DZ11 Asynchronous Multiplexer Technical Manual
     [AM7990]    AMD Am7990 LANCE Data Sheet
     [DS1287]    Dallas Semiconductor DS1287 / MC146818 Data Sheet
     [NETBSD]    NetBSD 11.x pmax (kn01.h, kn230.h, dec_3100.c, dec_5100.c) -
                 factual address/IRQ cross-check only; no code copied
*/

#include "kn05/kn05_defs.h"
#include "mips_banner.h"
#include <stdlib.h>

extern UNIT cpu_unit;
extern uint32 mips_dz_read(uint32 offset);
extern void mips_dz_write(uint32 offset, uint32 data);
extern uint32 mips_sii_read(uint32 offset);
extern void mips_sii_write(uint32 offset, uint32 data);
#if defined(MIPS_MACH_PMAX)
extern DEVICE fb_dev;
extern t_bool kn01_fb_is_mono(void);
extern uint32 kn01_fb_vram_read(uint32 off, uint32 width);
extern void kn01_fb_vram_write(uint32 off, uint32 width, uint32 data);
extern uint32 kn01_pcc_read(uint32 off);
extern void kn01_pcc_write(uint32 off, uint32 data);
extern uint32 kn01_vdac_read(uint32 off);
extern void kn01_vdac_write(uint32 off, uint32 data);
extern uint32 kn01_colmask_read(void);
extern void kn01_colmask_write(uint32 data);
#endif

#define KN01_ROM_SIZE      (256u * 1024u)
#define KN01_SRAM_SIZE     (128u * 1024u)
#define KN01_SII_SRAM_SIZE (256u * 1024u)

static uint8 *kn01_ram = NULL;
static t_addr kn01_ram_size = 0;
static uint8 kn01_rom[KN01_ROM_SIZE];
static uint8 lance_sram[KN01_SRAM_SIZE];
static uint8 sii_sram[KN01_SII_SRAM_SIZE];
static uint32 kn01_csr = 0x0400u; /* Mono/headless */
static uint32 kn230_csr = 0;

#if defined(MIPS_MACH_MIPSMATE)
static const uint8 esar_mac[6] = { 0x08, 0x00, 0x2B, 0x51, 0x00, 0x01 };
#else
static const uint8 esar_mac[6] = { 0x08, 0x00, 0x2B, 0x31, 0x00, 0x01 };
#endif

static t_stat rom_reset(DEVICE *dptr);
static t_stat kn01_reset(DEVICE *dptr);

static UNIT rom_unit = { UDATA(NULL, UNIT_FIX, KN01_ROM_SIZE) };
static UNIT kn01_unit = { UDATA(NULL, 0, 0) };

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_MIPSMATE)
    return "KN230 256KB Clean-Room REX Firmware ROM, PA 0x1FC00000";
#else
    return "KN01 256KB Clean-Room REX Firmware ROM, PA 0x1FC00000";
#endif
}

static MTAB rom_mod[] = {
#if defined(MIPS_MACH_MIPSMATE)
    { MTAB_XTD|MTAB_VDV, 0, "KN230 256KB Clean-Room REX Firmware ROM, PA 0x1FC00000", NULL, NULL, NULL, NULL, "Display ROM window" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "KN01 256KB Clean-Room REX Firmware ROM, PA 0x1FC00000", NULL, NULL, NULL, NULL, "Display ROM window" },
#endif
    { 0 }
};

static const char *kn01_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_MIPSMATE)
    return "DEC KN230 System CSR (PA 0x1E000000), SII (0x1A000000), LANCE (0x18000000)";
#else
    return "DEC KN01 System CSR (PA 0x1E000000), SII (0x1A000000), LANCE (0x18000000)";
#endif
}

static MTAB kn01_mod[] = {
#if defined(MIPS_MACH_MIPSMATE)
    { MTAB_XTD|MTAB_VDV, 0, "DEC KN230 System CSR (PA 0x1E000000), SII (0x1A000000), LANCE (0x18000000)", NULL, NULL, NULL, NULL, "Display KN230 configuration" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "DEC KN01 System CSR (PA 0x1E000000), SII (0x1A000000), LANCE (0x18000000)", NULL, NULL, NULL, NULL, "Display KN01 configuration" },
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

DEVICE kn01_dev = {
#if defined(MIPS_MACH_MIPSMATE)
    "KN230",
#else
    "KN01",
#endif
    &kn01_unit, NULL, kn01_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &kn01_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &kn01_description
};

static void ensure_ram(void)
{
    if (kn01_ram == NULL || kn01_ram_size != cpu_unit.capac) {
        free(kn01_ram);
        kn01_ram_size = cpu_unit.capac;
        kn01_ram = (uint8 *)calloc(1, (size_t)kn01_ram_size);
        mips_board_ram_set(kn01_ram, 0ULL, kn01_ram_size);
    }
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    ensure_ram();
    return SCPE_OK;
}

#if defined(MIPS_MACH_MIPSMATE)
static void kn230_update_irq(void)
{
    if (kn230_csr & 0x0700u)
        mips_irq_set(0, CAUSE_IP2);
    else
        mips_irq_clr(0, CAUSE_IP2);

    if (kn230_csr & 0x1800u)
        mips_irq_set(0, CAUSE_IP3);
    else
        mips_irq_clr(0, CAUSE_IP3);
}
#endif

static t_stat kn01_reset(DEVICE *dptr)
{
    (void)dptr;
    kn01_csr = 0x0400u;
    kn230_csr = 0;
#if defined(MIPS_MACH_MIPSMATE)
    kn230_update_irq();
#endif
    return SCPE_OK;
}

void sii_irq_set(void)
{
#if defined(MIPS_MACH_MIPSMATE)
    kn230_csr |= 0x0800u;
    kn230_update_irq();
#else
    mips_irq_set(0, CAUSE_IP2);
#endif
}

void sii_irq_clr(void)
{
#if defined(MIPS_MACH_MIPSMATE)
    kn230_csr &= ~0x0800u;
    kn230_update_irq();
#else
    mips_irq_clr(0, CAUSE_IP2);
#endif
}

void ioasic_irq_set(uint32 bit)
{
    if (bit & IO_INR_LANCE) {
#if defined(MIPS_MACH_MIPSMATE)
        kn230_csr |= 0x1000u;
        kn230_update_irq();
#else
        mips_irq_set(0, CAUSE_IP3);
#endif
    }
}

void ioasic_irq_clr(uint32 bit)
{
    if (bit & IO_INR_LANCE) {
#if defined(MIPS_MACH_MIPSMATE)
        kn230_csr &= ~0x1000u;
        kn230_update_irq();
#else
        mips_irq_clr(0, CAUSE_IP3);
#endif
    }
}

void mips_dz_irq_set(void)
{
#if defined(MIPS_MACH_MIPSMATE)
    kn230_csr |= 0x0100u;
    kn230_update_irq();
#else
    mips_irq_set(0, CAUSE_IP4);
#endif
}

void mips_dz_irq_clr(void)
{
#if defined(MIPS_MACH_MIPSMATE)
    kn230_csr &= ~0x0100u;
    kn230_update_irq();
#else
    mips_irq_clr(0, CAUSE_IP4);
#endif
}

uint8 sii_sram_read_byte(uint32 off)
{
    uint32 a = off & 0x1FFFFu;
#if defined(MIPS_MACH_MIPSMATE)
    uint32 idx = ((a & ~3u) << 1) | (a & 3u);
#else
    uint32 idx = ((a & ~1u) << 1) | (a & 1u);
#endif
    return sii_sram[idx & (KN01_SII_SRAM_SIZE - 1u)];
}

void sii_sram_write_byte(uint32 off, uint8 val)
{
    uint32 a = off & 0x1FFFFu;
#if defined(MIPS_MACH_MIPSMATE)
    uint32 idx = ((a & ~3u) << 1) | (a & 3u);
#else
    uint32 idx = ((a & ~1u) << 1) | (a & 1u);
#endif
    sii_sram[idx & (KN01_SII_SRAM_SIZE - 1u)] = val;
}

void kn01_lance_sram_read(uint32 laddr, uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++) {
        uint32 a = (laddr + i) & 0xFFFFu;
        uint32 idx = ((a & ~1u) << 1) | (a & 1u);
        buf[i] = lance_sram[idx & (KN01_SRAM_SIZE - 1u)];
    }
}

void kn01_lance_sram_write(uint32 laddr, const uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++) {
        uint32 a = (laddr + i) & 0xFFFFu;
        uint32 idx = ((a & ~1u) << 1) | (a & 1u);
        lance_sram[idx & (KN01_SRAM_SIZE - 1u)] = buf[i];
    }
}

t_bool ioasic_scc1_rx_dma_put(uint8 ch) { (void)ch; return FALSE; }
t_uint64 ioasic_lance_dmaptr_pa(void) { return 0; }
void kn05_ram_read_bytes(t_uint64 pa, uint8 *buf, uint32 len) { (void)pa; memset(buf, 0, len); }
void kn05_ram_write_bytes(t_uint64 pa, const uint8 *buf, uint32 len) { (void)pa; (void)buf; (void)len; }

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
        *ram_size = kn01_ram_size;
    return kn01_ram;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;
    if (pa < kn01_ram_size) {
        t_uint64 v = 0;
        memcpy(&v, kn01_ram + pa, width);
        *val = v;
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        *val = mips_banner_read((uint32)(pa - MIPS_BANNER_PHYS_BASE));
        return TRUE;
    }
    if (pa < 0x18000000ULL) {
#if defined(MIPS_MACH_PMAX)
        if (!(fb_dev.flags & DEV_DIS)) {
            if (pa >= 0x0FC00000ULL && pa < 0x10000000ULL) {
                *val = kn01_fb_vram_read((uint32)(pa - 0x0FC00000ULL), width);
                return TRUE;
            }
            if (pa >= 0x10000000ULL && pa < 0x10001000ULL) {
                *val = kn01_colmask_read();
                return TRUE;
            }
            if (pa >= 0x11000000ULL && pa < 0x11001000ULL) {
                *val = kn01_pcc_read((uint32)(pa - 0x11000000ULL));
                return TRUE;
            }
            if (pa >= 0x12000000ULL && pa < 0x12001000ULL) {
                *val = kn01_vdac_read((uint32)(pa - 0x12000000ULL));
                return TRUE;
            }
        }
#endif
        /* [KN01SYS]/[KN230SYS]/[NETBSD]: SYS_ERRADR at PA 0x17000000 */
        if (pa >= 0x17000000ULL && pa < 0x17001000ULL) {
            *val = 0;
            return TRUE;
        }
#if defined(MIPS_MACH_MIPSMATE)
        /* [KN230SYS] / [NETBSD] kn230.h: KN230 system CSR / ICSR at PA 0x14000000 */
        if (pa >= 0x14000000ULL && pa < 0x14001000ULL) {
            *val = kn230_csr;
            return TRUE;
        }
        /* [KN230SYS]: KN230 MDC (multi-device/optional serial) at PA 0x15000000 */
        if (pa >= 0x15000000ULL && pa < 0x15001000ULL) {
            *val = 0;
            return TRUE;
        }
#endif
        return FALSE;
    }

    if (pa >= 0x18000000ULL && pa < 0x19000000ULL) {
        *val = mips_lance_read((uint32)(pa - 0x18000000ULL));
        return TRUE;
    }
    if (pa >= 0x19000000ULL && pa < 0x1A000000ULL) {
        t_uint64 v = 0;
        uint32 off = (uint32)((pa - 0x19000000ULL) & (KN01_SRAM_SIZE - 1u));
        memcpy(&v, lance_sram + off, width);
        *val = v;
        return TRUE;
    }
    if (pa >= 0x1A000000ULL && pa < 0x1B000000ULL) {
        *val = mips_sii_read((uint32)(pa - 0x1A000000ULL));
        return TRUE;
    }
    if (pa >= 0x1B000000ULL && pa < 0x1C000000ULL) {
        t_uint64 v = 0;
        uint32 off = (uint32)((pa - 0x1B000000ULL) & (KN01_SII_SRAM_SIZE - 1u));
        memcpy(&v, sii_sram + off, width);
        *val = v;
        return TRUE;
    }
    if (pa >= 0x1C000000ULL && pa < 0x1D000000ULL) {
        uint32 off = (uint32)(pa - 0x1C000000ULL);
        *val = (off < 0x80u) ? mips_dz_read(off) : 0;
        return TRUE;
    }
    if (pa >= 0x1D000000ULL && pa < 0x1E000000ULL) {
        uint32 off = (uint32)(pa - 0x1D000000ULL);
        if ((pa & 3ULL) == 1ULL) {
            *val = esar_read(off);
        } else {
            uint32 v = mips_rtc_read(off);
            /*
             * [KN01SYS]/[KN230SYS]: RTC and ESAR share each 32-bit word slot
             * (RTC in byte lane 0, ESAR in byte lane 1). Populate lane 1 on
             * halfword/word reads so ULTRIX V4.5 ln0 sees the station MAC.
             */
            if (width >= 2 && (pa & 3ULL) == 0ULL)
                v |= (esar_read(off + 1u) & 0xFFu) << 8;
            *val = v;
        }
        return TRUE;
    }
    if (pa >= 0x1E000000ULL && pa < 0x1F000000ULL) {
#if defined(MIPS_MACH_MIPSMATE)
        *val = kn230_csr;
#else
        *val = (kn01_csr & ~0x0400u) | (kn01_fb_is_mono() ? 0x0400u : 0u);
#endif
        return TRUE;
    }
#if defined(MIPS_MACH_MIPSMATE)
    /* [KN230SYS]: KN230 baseboard option/system reg window at PA 0x1F000000 */
    if (pa >= 0x1F000000ULL && pa < 0x1F010000ULL) {
        *val = 0;
        return TRUE;
    }
#endif
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + KN01_ROM_SIZE) {
        t_uint64 v = 0;
        memcpy(&v, kn01_rom + (pa - 0x1FC00000ULL), width);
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
    if (pa < kn01_ram_size) {
        memcpy(kn01_ram + pa, &val, width);
        mips_ifetch_invalidate_phys(pa, width);
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        mips_banner_write((uint32)(pa - MIPS_BANNER_PHYS_BASE), (uint32)val);
        return TRUE;
    }
    if (pa < 0x18000000ULL) {
#if defined(MIPS_MACH_PMAX)
        if (!(fb_dev.flags & DEV_DIS)) {
            if (pa >= 0x0FC00000ULL && pa < 0x10000000ULL) {
                kn01_fb_vram_write((uint32)(pa - 0x0FC00000ULL), width, (uint32)val);
                return TRUE;
            }
            if (pa >= 0x10000000ULL && pa < 0x10001000ULL) {
                kn01_colmask_write((uint32)val);
                return TRUE;
            }
            if (pa >= 0x11000000ULL && pa < 0x11001000ULL) {
                kn01_pcc_write((uint32)(pa - 0x11000000ULL), (uint32)val);
                return TRUE;
            }
            if (pa >= 0x12000000ULL && pa < 0x12001000ULL) {
                kn01_vdac_write((uint32)(pa - 0x12000000ULL), (uint32)val);
                return TRUE;
            }
        }
#endif
        /* [KN01SYS]/[KN230SYS]/[NETBSD]: SYS_ERRADR at PA 0x17000000 */
        if (pa >= 0x17000000ULL && pa < 0x17001000ULL)
            return TRUE;
#if defined(MIPS_MACH_MIPSMATE)
        /* [KN230SYS] / [NETBSD] kn230.h: KN230 system CSR / ICSR at PA 0x14000000 */
        if (pa >= 0x14000000ULL && pa < 0x14001000ULL)
            return TRUE;
        /* [KN230SYS]: KN230 MDC (multi-device/optional serial) at PA 0x15000000 */
        if (pa >= 0x15000000ULL && pa < 0x15001000ULL)
            return TRUE;
#endif
        return FALSE;
    }

    if (pa >= 0x18000000ULL && pa < 0x19000000ULL) {
        mips_lance_write((uint32)(pa - 0x18000000ULL), (uint32)val);
        return TRUE;
    }
    if (pa >= 0x19000000ULL && pa < 0x1A000000ULL) {
        uint32 off = (uint32)((pa - 0x19000000ULL) & (KN01_SRAM_SIZE - 1u));
        memcpy(lance_sram + off, &val, width);
        return TRUE;
    }
    if (pa >= 0x1A000000ULL && pa < 0x1B000000ULL) {
        mips_sii_write((uint32)(pa - 0x1A000000ULL), (uint32)val);
        return TRUE;
    }
    if (pa >= 0x1B000000ULL && pa < 0x1C000000ULL) {
        uint32 off = (uint32)((pa - 0x1B000000ULL) & (KN01_SII_SRAM_SIZE - 1u));
        memcpy(sii_sram + off, &val, width);
        return TRUE;
    }
    if (pa >= 0x1C000000ULL && pa < 0x1D000000ULL) {
        uint32 off = (uint32)(pa - 0x1C000000ULL);
        if (off < 0x80u)
            mips_dz_write(off, (uint32)val);
        return TRUE;
    }
    if (pa >= 0x1D000000ULL && pa < 0x1E000000ULL) {
        mips_rtc_write((uint32)(pa - 0x1D000000ULL), (uint32)val);
        return TRUE;
    }
    if (pa >= 0x1E000000ULL && pa < 0x1F000000ULL) {
        return TRUE;
    }
#if defined(MIPS_MACH_MIPSMATE)
    /* [KN230SYS]: KN230 baseboard option/system reg window at PA 0x1F000000 */
    if (pa >= 0x1F000000ULL && pa < 0x1F010000ULL)
        return TRUE;
#endif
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
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + KN01_ROM_SIZE) {
        memcpy(kn01_rom + (pa - 0x1FC00000ULL), &val, width);
        return;
    }
    mips_phys_write(pa, width, val);
}
