/* news5000_io.c: Sony NEWS NWS-5000 Series (R4400 Big-Endian, APbus) I/O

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
     [NEWS5000]   Sony NEWS NWS-5000 Hardware Architecture (R4400 Big-Endian,
                  APbus, Z85230 ESCC, MK48T02 RTC/NVRAM, IDROM)
     [Z8530]      Zilog Z8530 / Z85C30 / Z85230 SCC/ESCC Technical Manual
     [NETBSD-NEWS] NetBSD 11.1/newsmips (news5000.c, apbus.c, zsc_ap.c,
                  mkclock_ap.c) - factual register & bootinfo cross-reference
     [NEWSOS421]  Sony NEWS-OS 4.2.1R (vmunix_50) - factual cross-reference
     [BRICEONK-NEWS] Brice Onken, Sony NEWS / NEWS-OS preservation & hardware
                     documentation (https://github.com/briceonk/news-os/)
*/

#include "kn05/kn05_defs.h"
#include <stdlib.h>
#include <time.h>

extern UNIT cpu_unit;
extern uint32 mips_scc_read(uint32 chip, uint32 offset);
extern void mips_scc_write(uint32 chip, uint32 offset, uint32 data);
extern uint32 news5000_dmac3_read(uint32 off);
extern void news5000_dmac3_write(uint32 off, uint32 val);
extern uint32 news5000_dmac3_map_read(uint32 off);
extern void news5000_dmac3_map_write(uint32 off, uint32 val);
extern uint32 news5000_spifi_read(uint32 off);
extern void news5000_spifi_write(uint32 off, uint32 val);
extern uint32 news5000_sonic_csr_read(uint32 off);
extern void news5000_sonic_csr_write(uint32 off, uint32 val);
extern uint32 news5000_sonic_reg_read(uint32 off);
extern void news5000_sonic_reg_write(uint32 off, uint32 val);
extern uint32 news5000_sonic_sram_read(uint32 off, uint32 width);
extern void news5000_sonic_sram_write(uint32 off, uint32 width, uint32 val);

#define NEWS5000_ROM_SIZE   (256u * 1024u)
#define NEWS5000_SCC0_IRQ   (1u << 6)
#define NEWS5000_INT0_SPIFI 0x0001u
#define NEWS5000_INT0_SONIC 0x0002u
#define NEWS5000_INT1_SCC   0x0002u

static uint8 *news5000_ram = NULL;
static t_addr news5000_ram_size = 0;
static uint8 news5000_rom[NEWS5000_ROM_SIZE];

static uint32 news5000_inten[6];
static uint32 news5000_intst[6];
static uint32 news5000_apbus_irq[64];
static uint8 news5000_led = 0;
static uint8 news5000_idrom[128];
static uint8 news5000_nvram[2048];
static uint32 news5000_freerun_last = 0;
static uint32 news5000_freerun_t0 = 0;

static t_stat rom_reset(DEVICE *dptr);
static t_stat news5000_reset(DEVICE *dptr);
static t_stat news5000_clk_svc(UNIT *uptr);

static UNIT rom_unit = { UDATA(NULL, UNIT_FIX, NEWS5000_ROM_SIZE) };
static UNIT news5000_unit = { UDATA(&news5000_clk_svc, UNIT_IDLE, 0), 10000 };

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "Sony NWS-5000 256KB Clean-Room PROM, PA 0x1FC00000 (S/N NW50ROM1)";
}

static MTAB rom_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "Sony NWS-5000 256KB Clean-Room PROM, PA 0x1FC00000 (S/N NW50ROM1)", NULL, NULL, NULL, NULL, "Display ROM window" },
    { 0 }
};

static const char *news5000_description(DEVICE *dptr)
{
    (void)dptr;
    return "Sony NWS-5000 APbus Interconnect, 100Hz Timer, MK48T02 RTC, IDROM (S/N NW500001)";
}

static MTAB news5000_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "Sony NWS-5000 APbus Interconnect, 100Hz Timer, MK48T02 RTC, IDROM (S/N NW500001)", NULL, NULL, NULL, NULL, "Display APbus info" },
    { 0 }
};

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 18, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

DEVICE news5000_dev = {
    "NEWS5000", &news5000_unit, NULL, news5000_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &news5000_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &news5000_description
};

static t_uint64 be_load(const uint8 *buf, uint32 off, uint32 width)
{
    t_uint64 v = 0;
    uint32 i;
    for (i = 0; i < width; i++)
        v = (v << 8) | buf[off + i];
    return v;
}

static void be_store(uint8 *buf, uint32 off, uint32 width, t_uint64 val)
{
    uint32 i;
    for (i = 0; i < width; i++)
        buf[off + i] = (uint8)(val >> ((width - 1u - i) * 8u));
}

static void rom_be_store32(uint32 rom_off, uint32 val)
{
    be_store(news5000_rom, rom_off, 4, val);
}

static void ram_be_store32(uint32 ram_off, uint32 val)
{
    if (news5000_ram != NULL && (t_addr)ram_off + 4u <= news5000_ram_size)
        be_store(news5000_ram, ram_off, 4, val);
}

static void news5000_build_tables(void)
{
    /* APbus ROM Device Table at PA 0x1FC20000 (KSEG1 0xBFC20000) */
    memset(news5000_rom + 0x20000u, 0, 0x1000u);

    /* _sip at 0xBFC20000 */
    rom_be_store32(0x20004u, 0xBFC20500u); /* apcall vector */
    rom_be_store32(0x20014u, 0xBFC20100u); /* apdev_head */
    rom_be_store32(0x20028u, (uint32)news5000_ram_size);

    /* Minimal apcall return stub at 0xBFC20500 */
    rom_be_store32(0x20500u, 0x03E00008u); /* jr $ra */
    rom_be_store32(0x20504u, 0x00001021u); /* addu $v0, $zero, $zero */

    /* Strings */
    memcpy(news5000_rom + 0x20400u, "esccf", 6);
    memcpy(news5000_rom + 0x20410u, "clock", 6);
    memcpy(news5000_rom + 0x20420u, "scsi(0,0,0)", 12);
    memcpy(news5000_rom + 0x20430u, "dmac3", 6);
    memcpy(news5000_rom + 0x20440u, "spifi", 6);
    memcpy(news5000_rom + 0x20450u, "sonic", 6);

    /* apdev[0]: esccf -> apctl[0] (0xBE900000) */
    rom_be_store32(0x20100u, 0xBFC20400u);
    rom_be_store32(0x20154u, 0xBFC20180u);
    rom_be_store32(0x20158u, 0xBFC20200u);
    rom_be_store32(0x20180u + 0x00u, 0u);
    rom_be_store32(0x20180u + 0x14u, 0xBE900000u);
    rom_be_store32(0x20180u + 0x24u, 0u);
    rom_be_store32(0x20180u + 0x68u, 0u);

    /* apdev[1]: clock -> apctl[1] (0xBF201FE0) */
    rom_be_store32(0x20200u, 0xBFC20410u);
    rom_be_store32(0x20254u, 0xBFC20280u);
    rom_be_store32(0x20258u, 0xBFC20300u);
    rom_be_store32(0x20280u + 0x00u, 0u);
    rom_be_store32(0x20280u + 0x14u, 0xBF201FE0u);
    rom_be_store32(0x20280u + 0x24u, 0u);
    rom_be_store32(0x20280u + 0x68u, 0u);

    /* apdev[2]: dmac3 -> apctl[2] (0xBE400000) */
    rom_be_store32(0x20300u, 0xBFC20430u);
    rom_be_store32(0x20354u, 0xBFC20380u);
    rom_be_store32(0x20358u, 0xBFC20600u);
    rom_be_store32(0x20380u + 0x00u, 0u);
    rom_be_store32(0x20380u + 0x14u, 0xBE400000u);
    rom_be_store32(0x20380u + 0x24u, 0u);
    rom_be_store32(0x20380u + 0x68u, 0u);

    /* apdev[3]: spifi -> apctl[3] (0xBE800000) */
    rom_be_store32(0x20600u, 0xBFC20440u);
    rom_be_store32(0x20654u, 0xBFC20680u);
    rom_be_store32(0x20658u, 0xBFC20700u);
    rom_be_store32(0x20680u + 0x00u, 0u);
    rom_be_store32(0x20680u + 0x14u, 0xBE800000u);
    rom_be_store32(0x20680u + 0x24u, 0u);
    rom_be_store32(0x20680u + 0x68u, 0u);

    /* apdev[4]: sonic -> apctl[4] (0xBE000000) */
    rom_be_store32(0x20700u, 0xBFC20450u);
    rom_be_store32(0x20754u, 0xBFC20780u);
    rom_be_store32(0x20758u, 0u);
    rom_be_store32(0x20780u + 0x00u, 0u);
    rom_be_store32(0x20780u + 0x14u, 0xBE000000u);
    rom_be_store32(0x20780u + 0x24u, 0u);
    rom_be_store32(0x20780u + 0x68u, 0u);

    /* NetBSD/newsmips bootinfo at PA 0x00000200 */
    ram_be_store32(0x200u, 12u);         /* BTINFO_MAGIC len */
    ram_be_store32(0x204u, 1u);          /* BTINFO_MAGIC */
    ram_be_store32(0x208u, 0xB007BABEu);

    ram_be_store32(0x20Cu, 24u);         /* BTINFO_BOOTARG len */
    ram_be_store32(0x210u, 3u);          /* BTINFO_BOOTARG */
    ram_be_store32(0x214u, 0u);          /* howto */
    ram_be_store32(0x218u, 0xBFC20420u); /* bootdev */
    ram_be_store32(0x21Cu, (uint32)news5000_ram_size);
    ram_be_store32(0x220u, 0xBFC20000u); /* sip */

    ram_be_store32(0x224u, 12u);         /* BTINFO_SYSTYPE len */
    ram_be_store32(0x228u, 5u);          /* BTINFO_SYSTYPE */
    ram_be_store32(0x22Cu, 2u);          /* NEWS5000 */

    ram_be_store32(0x230u, 0u);          /* terminator */
    ram_be_store32(0x234u, 0u);
}

static void ensure_ram(void)
{
    if (news5000_ram == NULL || news5000_ram_size != cpu_unit.capac) {
        free(news5000_ram);
        news5000_ram_size = cpu_unit.capac;
        news5000_ram = (uint8 *)calloc(1, (size_t)news5000_ram_size);
        mips_board_ram_set(news5000_ram, 0ULL, news5000_ram_size);
        news5000_build_tables();
    }
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    ensure_ram();
    news5000_build_tables();
    return SCPE_OK;
}

static void news5000_update_irqs(void)
{
    static const uint32 ip_bits[6] = {
        CAUSE_IP2, CAUSE_IP3, CAUSE_IP4, CAUSE_IP5, CAUSE_IP6, CAUSE_IP7
    };
    uint32 k;
    for (k = 0; k < 6; k++) {
        if ((news5000_intst[k] & news5000_inten[k]) != 0u)
            mips_irq_set(0, ip_bits[k]);
        else
            mips_irq_clr(0, ip_bits[k]);
    }
}

static t_stat news5000_clk_svc(UNIT *uptr)
{
    sim_activate_after(uptr, 10000); /* 100 Hz */
    news5000_intst[2] |= 1u;
    news5000_update_irqs();
    return SCPE_OK;
}

static t_stat news5000_reset(DEVICE *dptr)
{
    (void)dptr;
    ensure_ram();
    memset(news5000_inten, 0, sizeof(news5000_inten));
    memset(news5000_intst, 0, sizeof(news5000_intst));
    memset(news5000_apbus_irq, 0, sizeof(news5000_apbus_irq));
    news5000_led = 0;
    news5000_freerun_t0 = sim_os_msec();
    news5000_freerun_last = 0;

    memset(news5000_idrom, 0, sizeof(news5000_idrom));
    memcpy(news5000_idrom + 0x40, "news5000", 9); /* id_model at offset 0x40 */
    be_store(news5000_idrom, 0x14u, 4u, 0x00050001u);
    news5000_idrom[0x08] = 0x08;
    news5000_idrom[0x09] = 0x00;
    news5000_idrom[0x0A] = 0x46;
    news5000_idrom[0x0B] = 0x50;
    news5000_idrom[0x0C] = 0x00;
    news5000_idrom[0x0D] = 0x01;
    news5000_idrom[0x18] = 0x08;
    news5000_idrom[0x19] = 0x00;
    news5000_idrom[0x1A] = 0x46;
    news5000_idrom[0x1B] = 0x50;
    news5000_idrom[0x1C] = 0x00;
    news5000_idrom[0x1D] = 0x01;

    news5000_build_tables();
    news5000_update_irqs();
    sim_activate_after(&news5000_unit, 10000);
    return SCPE_OK;
}

void news5000_spifi_irq_set(void)
{
    news5000_intst[0] |= NEWS5000_INT0_SPIFI;
    news5000_update_irqs();
}

void news5000_spifi_irq_clr(void)
{
    news5000_intst[0] &= ~NEWS5000_INT0_SPIFI;
    news5000_update_irqs();
}

void news5000_sonic_irq_set(void)
{
    news5000_intst[0] |= NEWS5000_INT0_SONIC;
    news5000_update_irqs();
}

void news5000_sonic_irq_clr(void)
{
    news5000_intst[0] &= ~NEWS5000_INT0_SONIC;
    news5000_update_irqs();
}

void ioasic_irq_set(uint32 bit)
{
    if (bit & NEWS5000_SCC0_IRQ)
        news5000_intst[1] |= NEWS5000_INT1_SCC;
    news5000_update_irqs();
}

void ioasic_irq_clr(uint32 bit)
{
    if (bit & NEWS5000_SCC0_IRQ)
        news5000_intst[1] &= ~NEWS5000_INT1_SCC;
    news5000_update_irqs();
}

t_bool ioasic_scc1_rx_dma_put(uint8 ch)
{
    (void)ch;
    return FALSE;
}

static uint8 to_bcd(int v)
{
    return (uint8)(((v / 10) << 4) | (v % 10));
}

static uint32 mk48t02_read(uint32 idx)
{
    if (idx >= 0x7F8u && idx <= 0x7FFu) {
        time_t now = time(NULL);
        struct tm *tm = gmtime(&now);
        if (tm != NULL) {
            switch (idx) {
            case 0x7F8u: return news5000_nvram[0x7F8u];
            case 0x7F9u: return to_bcd(tm->tm_sec);
            case 0x7FAu: return to_bcd(tm->tm_min);
            case 0x7FBu: return to_bcd(tm->tm_hour);
            case 0x7FCu: return (uint32)(tm->tm_wday + 1);
            case 0x7FDu: return to_bcd(tm->tm_mday);
            case 0x7FEu: return to_bcd(tm->tm_mon + 1);
            case 0x7FFu: return to_bcd(tm->tm_year % 100);
            default: break;
            }
        }
    }
    return news5000_nvram[idx & 0x7FFu];
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    ensure_ram();
    if (ram_size)
        *ram_size = news5000_ram_size;
    return news5000_ram;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    ensure_ram();
    pa &= 0x1FFFFFFFULL;

    if (pa < news5000_ram_size) {
        *val = be_load(news5000_ram, (uint32)pa, width);
        return TRUE;
    }

    if (pa >= 0x1ED20000ULL && pa < 0x1ED20010ULL) {
        *val = news5000_led;
        return TRUE;
    }

    if (pa >= 0x14C00000ULL && pa < 0x14C00100ULL) {
        uint32 idx = (uint32)((pa - 0x14C00000ULL) >> 2) & 0x3Fu;
        *val = news5000_apbus_irq[idx];
        return TRUE;
    }

    if (pa >= 0x14C20000ULL && pa < 0x14C21000ULL) {
        *val = news5000_dmac3_map_read((uint32)(pa - 0x14C20000ULL));
        return TRUE;
    }

    if (pa >= 0x1E000000ULL && pa < 0x1E010000ULL) {
        *val = news5000_sonic_csr_read((uint32)(pa - 0x1E000000ULL));
        return TRUE;
    }

    if (pa >= 0x1E010000ULL && pa < 0x1E020000ULL) {
        *val = news5000_sonic_reg_read((uint32)(pa - 0x1E010000ULL));
        return TRUE;
    }

    if (pa >= 0x1E020000ULL && pa < 0x1E040000ULL) {
        *val = news5000_sonic_sram_read((uint32)(pa - 0x1E020000ULL), width);
        return TRUE;
    }

    if (pa >= 0x1E100000ULL && pa < 0x1E100010ULL) {
        *val = 0;
        return TRUE;
    }

    if (pa >= 0x1E400000ULL && pa < 0x1E400100ULL) {
        *val = news5000_dmac3_read((uint32)(pa - 0x1E400000ULL));
        return TRUE;
    }

    if (pa >= 0x1E800000ULL && pa < 0x1E801000ULL) {
        *val = news5000_spifi_read((uint32)(pa - 0x1E800000ULL));
        return TRUE;
    }

    /* ESCC Z85230 (PA 0x1E900000..0x1E96FFFF) */
    if (pa >= 0x1E900000ULL && pa < 0x1E970000ULL) {
        if (pa >= 0x1E940000ULL && pa < 0x1E940010ULL) {
            uint32 off = (uint32)(pa - 0x1E940000ULL);
            if (off == 3u || (off == 0u && width == 4u)) { *val = mips_scc_read(0, 0x01u) & 0xFFu; return TRUE; }
            if (off == 7u || (off == 4u && width == 4u)) { *val = mips_scc_read(0, 0x05u) & 0xFFu; return TRUE; }
        } else if (pa >= 0x1E950000ULL && pa < 0x1E950010ULL) {
            uint32 off = (uint32)(pa - 0x1E950000ULL);
            if (off == 3u || (off == 0u && width == 4u)) { *val = mips_scc_read(0, 0x09u) & 0xFFu; return TRUE; }
            if (off == 7u || (off == 4u && width == 4u)) { *val = mips_scc_read(0, 0x0Du) & 0xFFu; return TRUE; }
        }
        *val = 0;
        return TRUE;
    }

    /* MK48T02 RTC/NVRAM (PA 0x1F200000..0x1F201FFF) */
    if (pa >= 0x1F200000ULL && pa < 0x1F202000ULL) {
        uint32 idx = (uint32)((pa - 0x1F200000ULL) >> 2);
        *val = mk48t02_read(idx);
        return TRUE;
    }

    /* IDROM (PA 0x1F3C0000..0x1F3C03FF) */
    if (pa >= 0x1F3C0000ULL && pa < 0x1F3C0400ULL) {
        uint32 idx = (uint32)((pa - 0x1F3C0000ULL) >> 2);
        uint8 b = news5000_idrom[(idx >> 1) & 0x7Fu];
        *val = (idx & 1u) ? (uint32)(b & 0x0Fu) : (uint32)((b >> 4) & 0x0Fu);
        return TRUE;
    }

    /* DIPSW (PA 0x1F3D0000..0x1F3D000F): 0 = serial console */
    if (pa >= 0x1F3D0000ULL && pa < 0x1F3D0010ULL) {
        *val = 0;
        return TRUE;
    }

    if (pa >= 0x1F520000ULL && pa < 0x1F520010ULL) {
        *val = 0;
        return TRUE;
    }

    if (pa >= 0x1F700000ULL && pa < 0x1F700010ULL) {
        *val = 0;
        return TRUE;
    }

    if (pa >= 0x1F800000ULL && pa < 0x1F800010ULL) {
        *val = 0;
        return TRUE;
    }

    if (pa >= 0x1F840000ULL && pa < 0x1F840010ULL) {
        uint32 now = (uint32)((sim_os_msec() - news5000_freerun_t0) * 1000u);
        if ((int32)(now - news5000_freerun_last) <= 0)
            now = news5000_freerun_last + 1u;
        news5000_freerun_last = now;
        *val = now;
        return TRUE;
    }

    /* APbus Interrupt Controller (PA 0x1FA00000..0x1FA0003F) */
    if (pa >= 0x1FA00000ULL && pa < 0x1FA00040ULL) {
        uint32 off = (uint32)(pa - 0x1FA00000ULL);
        if (off < 0x18u)
            *val = news5000_inten[off >> 2];
        else if (off >= 0x20u && off < 0x38u)
            *val = news5000_intst[(off - 0x20u) >> 2];
        else
            *val = 0;
        return TRUE;
    }

    /* PROM ROM (PA 0x1FC00000..0x1FC3FFFF) */
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + NEWS5000_ROM_SIZE) {
        *val = be_load(news5000_rom, (uint32)(pa - 0x1FC00000ULL), width);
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

    if (pa < news5000_ram_size) {
        be_store(news5000_ram, (uint32)pa, width, val);
        mips_ifetch_invalidate_phys(pa, width);
        return TRUE;
    }

    if (pa >= 0x1ED20000ULL && pa < 0x1ED20010ULL) {
        news5000_led = (uint8)val;
        return TRUE;
    }

    if (pa >= 0x14C00000ULL && pa < 0x14C00100ULL) {
        uint32 idx = (uint32)((pa - 0x14C00000ULL) >> 2) & 0x3Fu;
        news5000_apbus_irq[idx] = (uint32)val;
        return TRUE;
    }

    if (pa >= 0x14C20000ULL && pa < 0x14C21000ULL) {
        news5000_dmac3_map_write((uint32)(pa - 0x14C20000ULL), (uint32)val);
        return TRUE;
    }

    if (pa >= 0x1E000000ULL && pa < 0x1E010000ULL) {
        news5000_sonic_csr_write((uint32)(pa - 0x1E000000ULL), (uint32)val);
        return TRUE;
    }

    if (pa >= 0x1E010000ULL && pa < 0x1E020000ULL) {
        news5000_sonic_reg_write((uint32)(pa - 0x1E010000ULL), (uint32)val);
        return TRUE;
    }

    if (pa >= 0x1E020000ULL && pa < 0x1E040000ULL) {
        news5000_sonic_sram_write((uint32)(pa - 0x1E020000ULL), width, (uint32)val);
        return TRUE;
    }

    if (pa >= 0x1E100000ULL && pa < 0x1E100010ULL)
        return TRUE;

    if (pa >= 0x1E400000ULL && pa < 0x1E400100ULL) {
        news5000_dmac3_write((uint32)(pa - 0x1E400000ULL), (uint32)val);
        return TRUE;
    }

    if (pa >= 0x1E800000ULL && pa < 0x1E801000ULL) {
        news5000_spifi_write((uint32)(pa - 0x1E800000ULL), (uint32)val);
        return TRUE;
    }

    if (pa >= 0x1E900000ULL && pa < 0x1E970000ULL) {
        if (pa >= 0x1E940000ULL && pa < 0x1E940010ULL) {
            uint32 off = (uint32)(pa - 0x1E940000ULL);
            if (off == 3u || (off == 0u && width == 4u)) mips_scc_write(0, 0x01u, (uint32)(val & 0xFFu));
            else if (off == 7u || (off == 4u && width == 4u)) mips_scc_write(0, 0x05u, (uint32)(val & 0xFFu));
        } else if (pa >= 0x1E950000ULL && pa < 0x1E950010ULL) {
            uint32 off = (uint32)(pa - 0x1E950000ULL);
            if (off == 3u || (off == 0u && width == 4u)) mips_scc_write(0, 0x09u, (uint32)(val & 0xFFu));
            else if (off == 4u && width == 4u) mips_scc_write(0, 0x0Du, (uint32)(val & 0xFFu));
            else if (off == 7u) mips_scc_write(0, 0x0Du, (uint32)(val & 0xFFu));
        }
        return TRUE;
    }

    if (pa >= 0x1F200000ULL && pa < 0x1F202000ULL) {
        uint32 idx = (uint32)((pa - 0x1F200000ULL) >> 2) & 0x7FFu;
        news5000_nvram[idx] = (uint8)val;
        return TRUE;
    }

    if (pa >= 0x1F520000ULL && pa < 0x1F520010ULL)
        return TRUE;

    if (pa >= 0x1F700000ULL && pa < 0x1F700010ULL)
        return TRUE;

    if (pa >= 0x1F800000ULL && pa < 0x1F800010ULL) {
        news5000_intst[2] &= ~1u;
        news5000_update_irqs();
        return TRUE;
    }

    if (pa >= 0x1FA00000ULL && pa < 0x1FA00040ULL) {
        uint32 off = (uint32)(pa - 0x1FA00000ULL);
        if (off < 0x18u) {
            news5000_inten[off >> 2] = (uint32)val;
            news5000_update_irqs();
        }
        return TRUE;
    }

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
    if (pa >= 0x1FC00000ULL && pa < 0x1FC00000ULL + NEWS5000_ROM_SIZE) {
        be_store(news5000_rom, (uint32)(pa - 0x1FC00000ULL), width, val);
        return;
    }
    mips_phys_write(pa, width, val);
}
