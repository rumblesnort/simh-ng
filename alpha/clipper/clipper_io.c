/* clipper_io.c: AlphaServer ES40/DS20/DP264 (Clipper) 21272 Tsunami/Typhoon I/O

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [TSUNAMI] 21272 Core Logic Chipset Technical Reference Manual (DS-0025A-TE).
   - [CLIPPER] AlphaServer ES40 / DS20 / DP264 System Architecture.
   - [QLA1020] QLogic ISP1020 Firmware Interface & Hardware Reference.
*/

#include "alpha_defs.h"
#include "alpha_sys_defs.h"
#include "sim_disk.h"
#include "sim_tmxr.h"
#include <time.h>

extern t_uint64 *M;
extern t_uint64 R[32];
extern t_uint64 PC;
extern uint32 pal_mode;
extern UNIT cpu_unit;
extern t_uint64 ev6_palbase;

/* Shared peripheral hooks */
extern uint32 tu_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
extern void tu_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 tu_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void tu_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 tu_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
extern void tu_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);

extern uint32 kz_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
extern void kz_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 kz_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void kz_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 kz_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
extern void kz_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);

extern uint32 ide_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
extern void ide_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 ide_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void ide_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);

extern uint32 vga_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
extern void vga_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 vga_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void vga_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 vga_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
extern void vga_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
extern t_bool alpha_vga_enabled (void);

extern uint32 fdc_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void fdc_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 dma8237_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void dma8237_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 sb_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void sb_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 kbd_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void kbd_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);

typedef uint32 (*isp_dma_fn)(const uint8 *iocb, uint8 *buf, uint32 len, t_bool to_host);
typedef void (*isp_status_fn)(uint32 handle, uint16 scsi_st, uint16 comp_st, uint16 state, uint32 resid);
extern void tz_exec_scsi (const uint8 *iocb, uint32 handle, uint8 lun, const uint8 *cdb,
                          isp_dma_fn dma_fn, isp_status_fn st_fn, uint8 *sense_buf);
extern t_bool hsz_is_enabled (void);
extern void hsz_exec_scsi (const uint8 *iocb, uint32 handle, uint8 lun, const uint8 *cdb,
                           isp_dma_fn dma_fn, isp_status_fn st_fn, uint8 *sense_buf);

/* ======================================================================
   1. 21272 Tsunami / Typhoon Cchip, Dchip, Pchip0/1
   ====================================================================== */

/* OS QUIRK (Digital UNIX V4.0E): kn600_configure checks Cchip.CSC bit 14 (P1P)
   and only initializes the platform interrupt dispatch table when Hose 1 (Pchip1) is present. */
static t_uint64 cchip_csc = 0x0000000000004000ULL;      /* P1P=1 */
static t_uint64 cchip_mtr = 0;
static t_uint64 cchip_misc = 0;
static t_uint64 cchip_mpd = 0;
static t_uint64 cchip_aar[4] = { 0 };
static t_uint64 cchip_dim[4] = { 0 };
static t_uint64 cchip_drir = 0;
static t_uint64 cchip_prben = 0;
static t_uint64 cchip_iic[4] = { 0 };

static t_uint64 dchip_dsc = 0x0000000000000041ULL;
static t_uint64 dchip_str = 0;
static t_uint64 dchip_drev = 0x0000000000000001ULL;
static t_uint64 dchip_dsc2 = 0;

static t_uint64 p0_wsba[4] = { 0 };
static t_uint64 p0_wsm[4] = { 0 };
static t_uint64 p0_tba[4] = { 0 };
static t_uint64 p0_pctl = 0;
static t_uint64 p0_plat = 0;
static t_uint64 p0_perror = 0;
static t_uint64 p0_perrmask = 0;

static t_uint64 p1_wsba[4] = { 0 };
static t_uint64 p1_wsm[4] = { 0 };
static t_uint64 p1_tba[4] = { 0 };
static t_uint64 p1_pctl = 0;
static t_uint64 p1_plat = 0;
static t_uint64 p1_perror = 0;
static t_uint64 p1_perrmask = 0;

static void tsunami_eval_irq (void)
{
ev6_set_irq_pin (20u, (cchip_drir & cchip_dim[0]) != 0);
alpha_irq_dirty = 1u;
}

static t_stat tsunami_reset (DEVICE *dptr)
{
(void) dptr;
cchip_csc = alpha_cpu_tab[(cpu_model < ALPHA_MOD_MAX) ? cpu_model : 0u].dual_pchip ? 0x0000000000004000ULL : 0ULL;
cchip_drir = 0;
cchip_dim[0] = cchip_dim[1] = cchip_dim[2] = cchip_dim[3] = 0;
pyxis_int_mask = 0;
if (MEMSIZE > 0) {
    t_uint64 sz = 16ULL * 1024ULL * 1024ULL;
    uint32 code = 1u;
    while (code < 8u && sz < MEMSIZE) { sz <<= 1; code++; }
    cchip_aar[0] = (((t_uint64) code) << 12);
    }
else cchip_aar[0] = 0;
p0_wsba[0] = p0_wsba[1] = p0_wsba[2] = p0_wsba[3] = 0;
p0_wsm[0] = p0_wsm[1] = p0_wsm[2] = p0_wsm[3] = 0;
p0_tba[0] = p0_tba[1] = p0_tba[2] = p0_tba[3] = 0;
p1_wsba[0] = p1_wsba[1] = p1_wsba[2] = p1_wsba[3] = 0;
p1_wsm[0] = p1_wsm[1] = p1_wsm[2] = p1_wsm[3] = 0;
p1_tba[0] = p1_tba[1] = p1_tba[2] = p1_tba[3] = 0;
tsunami_eval_irq ();
return SCPE_OK;
}

#define TSUNAMI_DBG_ISP 0x0001u
static DEBTAB tsunami_deb[] = {
    { "ISP", TSUNAMI_DBG_ISP, "ISP1020 & Pchip0 DMA" },
    { NULL, 0 }
    };
static UNIT tsunami_unit = { UDATA (NULL, 0, 0) };
static REG tsunami_reg[] = {
    { HRDATA (CSC, cchip_csc, 64) },
    { HRDATA (DRIR, cchip_drir, 64) },
    { HRDATA (DIM0, cchip_dim[0], 64) },
    { BRDATA (WSBA, p0_wsba, 16, 64, 4) },
    { BRDATA (WSM, p0_wsm, 16, 64, 4) },
    { BRDATA (TBA, p0_tba, 16, 64, 4) },
    { NULL }
    };
DEVICE tsunami_dev = {
    "TSUNAMI", &tsunami_unit, tsunami_reg, NULL,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &tsunami_reset,
    NULL, NULL, NULL,
    NULL, DEV_DEBUG, 0, tsunami_deb, NULL, NULL, NULL, NULL, NULL, NULL
    };

t_uint64 pyxis_int_mask = 0;

/* OS QUIRK (Linux clipper_map_irq): Linux writes 16 + DRIR_bit into PCI cfg[0x3C];
   SRM/BSD/Digital UNIX/Tru64 write DRIR_bit (< 16). */
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit)
{
if (cfg3c < 48u && (cchip_dim[0] & (1ULL << cfg3c)) != 0) return (uint32) cfg3c;
if (cfg3c >= 16u && cfg3c < 64u && (cchip_dim[0] & (1ULL << (cfg3c - 16u))) != 0)
    return (uint32) cfg3c - 16u;
if (cfg3c >= 16u && cfg3c < 64u) return (uint32) cfg3c - 16u;
if (cfg3c > 0 && cfg3c < 16u) return (uint32) cfg3c;
return default_bit;
}

/* Unified disk I/O and GZIP backing routines live in alpha_storage.c */
void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt, uint32 ro_lo, uint32 ro_hi)
{
uint32 i, n = (lnt == L_BYTE) ? 1u : ((lnt == L_WORD) ? 2u : 4u);
for (i = 0; i < n; i++) {
    uint32 r = (reg + i) & 0xFFu;
    if (r >= 0x04u && (r < ro_lo || r > ro_hi))
        cfg[r] = (uint8) ((val >> (i * 8u)) & 0xFFu);
    }
}

void pyxis_set_irq (uint32 irq, t_bool active)
{
if (irq < 64u) {
    if (active) cchip_drir |= (1ULL << irq);
    else cchip_drir &= ~(1ULL << irq);
    tsunami_eval_irq ();
    }
}

void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active)
{
if (!active) {
    if (*asserted_bit < 64u) {
        cchip_drir &= ~(1ULL << *asserted_bit);
        *asserted_bit = 64u;
        }
    }
else {
    uint32 bit = pyxis_resolve_pci_irq (cfg3c, default_bit);
    if (*asserted_bit < 64u && *asserted_bit != bit)
        cchip_drir &= ~(1ULL << *asserted_bit);
    *asserted_bit = bit;
    cchip_drir |= (1ULL << bit);
    }
tsunami_eval_irq ();
}

/* Pchip0 DMA Translation */

t_bool cia_dma_trans (uint32 pci_addr, t_uint64 *phys_addr)
{
uint32 w;
for (w = 0; w < 4u; w++) {
    t_uint64 wsba = p0_wsba[w];
    t_uint64 wmask = (p0_wsm[w] & 0xFFF00000ULL) | 0xFFFFFULL;
    t_uint64 tba = p0_tba[w];
    if (!(wsba & 1ULL)) continue;
    if ((((t_uint64) pci_addr) & ~wmask) == (wsba & ~wmask & 0xFFF00000ULL)) {
        if (wsba & 2ULL) {                              /* Scatter-Gather */
            t_uint64 pte_pa = (tba & ~0x3FFULL) + ((((t_uint64) pci_addr & wmask) >> 13) * 8ULL);
            if (ADDR_IS_MEM (pte_pa)) {
                t_uint64 pte = M[pte_pa >> 3];
                if (pte & 1ULL) {
                    *phys_addr = (((pte >> 1) & 0x7FFFFFFFULL) << 13) | (pci_addr & 0x1FFFULL);
                    return TRUE;
                    }
                }
            sim_debug (TSUNAMI_DBG_ISP, &tsunami_dev, "SG DMA miss pci=0x%08X w=%u pte_pa=0x%llX\n",
                       pci_addr, w, (unsigned long long) pte_pa);
            return FALSE;
            }
        *phys_addr = (tba & 0x7FFF00000ULL) | (((t_uint64) pci_addr) & wmask);
        return TRUE;
        }
    }
if (ADDR_IS_MEM ((t_uint64) pci_addr)) {
    *phys_addr = (t_uint64) pci_addr;
    return TRUE;
    }
return FALSE;
}

/* PERF [Little-Endian 64-bit: ARM64 + Linux x86_64]: Page-chunked 8 KB PCI/SG DMA
   with direct memcpy in little-endian mode and byte-wise fallback otherwise;
   DMA writes invalidate cached instruction pages and JIT blocks. */
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len)
{
uint32 pos = 0;
while (pos < len) {
    t_uint64 pa = 0;
    uint32 page_rem = 0x2000u - ((pci_addr + pos) & 0x1FFFu);
    uint32 chunk = ((len - pos) < page_rem) ? (len - pos) : page_rem;
    if (!cia_dma_trans (pci_addr + pos, &pa) || !ADDR_IS_MEM (pa) ||
        ((t_uint64) chunk > (MEMSIZE - pa)))
        return FALSE;
#if ALPHA_HOST_LITTLE_ENDIAN
    memcpy (buf + pos, (const uint8 *) M + pa, chunk);
#else
    {
        uint32 j;
        for (j = 0; j < chunk; j++)
            buf[pos + j] = (uint8) ReadPB (pa + j);
    }
#endif
    pos += chunk;
    }
return TRUE;
}

t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len)
{
uint32 pos = 0;
while (pos < len) {
    t_uint64 pa = 0;
    uint32 page_rem = 0x2000u - ((pci_addr + pos) & 0x1FFFu);
    uint32 chunk = ((len - pos) < page_rem) ? (len - pos) : page_rem;
    if (!cia_dma_trans (pci_addr + pos, &pa) || !ADDR_IS_MEM (pa) ||
        ((t_uint64) chunk > (MEMSIZE - pa)))
        return FALSE;
#if ALPHA_HOST_LITTLE_ENDIAN
    memcpy ((uint8 *) M + pa, buf + pos, chunk);
#else
    {
        uint32 j;
        for (j = 0; j < chunk; j++)
            WritePB (pa + j, buf[pos + j]);
    }
#endif
    alpha_ifetch_invalidate_phys (pa, chunk);
    pos += chunk;
    }
return TRUE;
}

/* ======================================================================
   2. Cypress 82C693 PCI-ISA Bridge, 8259A PICs, 8254 PIT, RTC, UARTs
   ====================================================================== */

static uint8 sio_cfg[256];
static uint8 pic_irr[2] = { 0, 0 };
static uint8 pic_imr[2] = { 0xFF, 0xFF };
static uint8 pic_isr[2] = { 0, 0 };
static uint8 pic_icw_step[2] = { 0, 0 };
static uint8 lpt_ctrl = 0x0Cu;

static void isa_eval_pic (void)
{
t_bool m_req = (pic_irr[0] & ~pic_imr[0]) != 0;
t_bool s_req = (pic_irr[1] & ~pic_imr[1]) != 0;
if (s_req) pic_irr[0] |= 0x04u;
else pic_irr[0] &= ~0x04u;
m_req = (pic_irr[0] & ~pic_imr[0]) != 0;
if (m_req) cchip_drir |= (1ULL << 55);
else cchip_drir &= ~(1ULL << 55);
tsunami_eval_irq ();
}

void isa_set_irq_ext (uint32 irq, t_bool active)
{
uint32 chip = (irq >= 8u) ? 1u : 0u;
uint8 bit = (uint8) (1u << (irq & 7u));
if (active) pic_irr[chip] |= bit;
else pic_irr[chip] &= ~bit;
isa_eval_pic ();
}

static uint32 isa_pic_iack (void)
{
uint32 i;
uint8 pend0 = pic_irr[0] & ~pic_imr[0];
for (i = 0; i < 8u; i++) {
    if (pend0 & (1u << i)) {
        if (i == 2u) {
            uint32 j;
            uint8 pend1 = pic_irr[1] & ~pic_imr[1];
            for (j = 0; j < 8u; j++) {
                if (pend1 & (1u << j)) return 8u + j;
                }
            }
        return i;
        }
    }
return 7u;
}

static t_stat isa_reset (DEVICE *dptr)
{
(void) dptr;
memset (sio_cfg, 0, sizeof (sio_cfg));
sio_cfg[0x00] = 0x80u; sio_cfg[0x01] = 0x10u;           /* Contaq/Cypress 82C693 */
sio_cfg[0x02] = 0x93u; sio_cfg[0x03] = 0xC6u;
sio_cfg[0x04] = 0x07u;
sio_cfg[0x0A] = 0x01u; sio_cfg[0x0B] = 0x06u;           /* PCI-ISA Bridge */
pic_irr[0] = pic_irr[1] = 0;
pic_imr[0] = pic_imr[1] = 0xFF;
pic_isr[0] = pic_isr[1] = 0;
pic_icw_step[0] = pic_icw_step[1] = 0;
isa_eval_pic ();
return SCPE_OK;
}

static UNIT isa_unit = { UDATA (NULL, 0, 0) };
DEVICE isa_dev = {
    "ISA", &isa_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &isa_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* DS1287 / MC146818 RTC */
static uint8 rtc_idx = 0;
static uint8 rtc_ram[128] = { 0 };
static uint32 rtc_tick_div = 0;
#ifndef TMR_CLK
#define TMR_CLK 0
#endif

static uint8 rtc_to_fmt (int v)
{
if (rtc_ram[0x0B] & 0x04u) return (uint8) v;
return (uint8) (((v / 10) << 4) | (v % 10));
}

static void rtc_sync_to_ram (void)
{
time_t now = time (NULL);
struct tm *tm = localtime (&now);
if (!tm) return;
rtc_ram[0x00] = rtc_to_fmt (tm->tm_sec);
rtc_ram[0x02] = rtc_to_fmt (tm->tm_min);
rtc_ram[0x04] = rtc_to_fmt (tm->tm_hour);
rtc_ram[0x06] = rtc_to_fmt (tm->tm_wday + 1);
rtc_ram[0x07] = rtc_to_fmt (tm->tm_mday);
rtc_ram[0x08] = rtc_to_fmt (tm->tm_mon + 1);
rtc_ram[0x09] = rtc_to_fmt ((ev6_palbase == 0x28000ULL) ? (tm->tm_year % 100) :
                            ((tm->tm_year >= 52) ? (tm->tm_year - 52) : (tm->tm_year % 100)));
rtc_ram[0x32] = rtc_to_fmt ((tm->tm_year + 1900) / 100);
}

static t_stat rtc_svc (UNIT *uptr)
{
int32 t = sim_rtcn_calb (1024, TMR_CLK);
uint8 rs = rtc_ram[0x0A] & 0x0Fu;
sim_activate (uptr, t);
if (rs != 0 && ((rtc_ram[0x0A] & 0x70u) == 0x20u)) {
    rtc_ram[0x0C] |= 0x40u;
    if (rtc_ram[0x0B] & 0x40u) {
        rtc_ram[0x0C] |= 0x80u;
        ev6_set_irq_pin (22u, TRUE);
        }
    }
if (++rtc_tick_div >= 1024u) {
    rtc_tick_div = 0;
    if (!(rtc_ram[0x0B] & 0x80u)) {
        rtc_sync_to_ram ();
        rtc_ram[0x0C] |= 0x10u;
        }
    }
return SCPE_OK;
}
static t_stat rtc_reset (DEVICE *dptr)
{
int32 t;
(void) dptr;
sim_register_clock_unit_tmr (dptr->units, TMR_CLK);
rtc_idx = 0;
rtc_tick_div = 0;
rtc_ram[0x0A] = 0x26u;
rtc_ram[0x0B] = 0x06u;
rtc_ram[0x0C] = 0x00u;
rtc_ram[0x0D] = 0x80u;
rtc_sync_to_ram ();
ev6_set_irq_pin (22u, FALSE);
t = sim_rtcn_init_unit (dptr->units, 25000, TMR_CLK);
sim_activate (dptr->units, t);
return SCPE_OK;
}
static UNIT rtc_unit = { UDATA (&rtc_svc, UNIT_IDLE, 0) };
DEVICE rtc_dev = {
    "RTC", &rtc_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &rtc_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* 8254 PIT State (Ports 0x40-0x43, Port B 0x61) */
static struct {
    uint16 reload, count, latch;
    uint8 rw_mode, mode, r_msb, w_msb, latched, out;
    } pit_ch[3];
static uint8 pit_port_b = 0;

static uint8 pit_rd (uint32 port)
{
uint32 ch = port & 3u;
uint16 v;
if (ch >= 3u) return 0;
if (!pit_ch[ch].latched) {
    if (pit_ch[ch].count > 10u) pit_ch[ch].count -= 10u;
    else {
        pit_ch[ch].count = pit_ch[ch].reload ? pit_ch[ch].reload : 0xFFFFu;
        pit_ch[ch].out = 1u;
        }
    }
v = pit_ch[ch].latched ? pit_ch[ch].latch : pit_ch[ch].count;
if (pit_ch[ch].rw_mode == 1u) { pit_ch[ch].latched = 0; return (uint8) (v & 0xFFu); }
if (pit_ch[ch].rw_mode == 2u) { pit_ch[ch].latched = 0; return (uint8) ((v >> 8) & 0xFFu); }
if (!pit_ch[ch].r_msb) { pit_ch[ch].r_msb = 1u; return (uint8) (v & 0xFFu); }
pit_ch[ch].r_msb = 0; pit_ch[ch].latched = 0;
return (uint8) ((v >> 8) & 0xFFu);
}

static void pit_wr (uint32 port, uint8 val)
{
uint32 ch = port & 3u;
if (ch == 3u) {
    uint32 sel = (val >> 6) & 3u, rw = (val >> 4) & 3u;
    if (sel >= 3u) return;
    if (rw == 0u) { pit_ch[sel].latch = pit_ch[sel].count; pit_ch[sel].latched = 1u; pit_ch[sel].r_msb = 0; }
    else {
        pit_ch[sel].rw_mode = (uint8) rw; pit_ch[sel].mode = (val >> 1) & 7u;
        pit_ch[sel].r_msb = pit_ch[sel].w_msb = pit_ch[sel].latched = 0;
        pit_ch[sel].out = (pit_ch[sel].mode == 0u) ? 0u : 1u;
        }
    return;
    }
if (pit_ch[ch].rw_mode == 1u) { pit_ch[ch].reload = (pit_ch[ch].reload & 0xFF00u) | val; pit_ch[ch].count = pit_ch[ch].reload; }
else if (pit_ch[ch].rw_mode == 2u) { pit_ch[ch].reload = (pit_ch[ch].reload & 0x00FFu) | (((uint16) val) << 8); pit_ch[ch].count = pit_ch[ch].reload; }
else if (!pit_ch[ch].w_msb) { pit_ch[ch].reload = (pit_ch[ch].reload & 0xFF00u) | val; pit_ch[ch].w_msb = 1u; }
else { pit_ch[ch].reload = (pit_ch[ch].reload & 0x00FFu) | (((uint16) val) << 8); pit_ch[ch].w_msb = 0; pit_ch[ch].count = pit_ch[ch].reload; }
}

/* COM1 & COM2 16550A UARTs */
#define UART_RX_FIFO_SZ 64
static struct {
    uint8 ier, iir, fcr, lcr, mcr, lsr, msr, scr, dll, dlm, rbr;
    uint8 rx_fifo[UART_RX_FIFO_SZ];
    uint8 rx_head, rx_tail, rx_cnt;
    uint8 thre_ip, irq;
    } uart[2];

static void uart_eval_irq (uint32 idx)
{
uint32 u_i = idx & 1u;
uint8 fifo_en = (uart[u_i].fcr & 1u) ? 0xC0u : 0x00u;
if ((uart[u_i].ier & 1u) && (uart[u_i].lsr & 1u)) {
    uart[u_i].iir = fifo_en | 0x04u;
    isa_set_irq_ext (uart[u_i].irq, TRUE);
    }
else if ((uart[u_i].ier & 2u) && uart[u_i].thre_ip) {
    uart[u_i].iir = fifo_en | 0x02u;
    isa_set_irq_ext (uart[u_i].irq, TRUE);
    }
else {
    uart[u_i].iir = fifo_en | 0x01u;
    isa_set_irq_ext (uart[u_i].irq, FALSE);
    }
}

static void uart_rx_push (uint32 idx, uint8 ch)
{
uint32 u_i = idx & 1u;
if (uart[u_i].rx_cnt < UART_RX_FIFO_SZ) {
    uart[u_i].rx_fifo[uart[u_i].rx_tail] = ch;
    uart[u_i].rx_tail = (uint8) ((uart[u_i].rx_tail + 1u) % UART_RX_FIFO_SZ);
    uart[u_i].rx_cnt++;
    }
uart[u_i].rbr = uart[u_i].rx_fifo[uart[u_i].rx_head];
uart[u_i].lsr |= 1u;
uart_eval_irq (u_i);
}

static uint8 uart_rd (uint32 idx, uint32 off)
{
uint32 u_i = idx & 1u;
uint8 val = 0;
switch (off & 7u) {
    case 0:
        if (uart[u_i].lcr & 0x80u) return uart[u_i].dll;
        if (uart[u_i].rx_cnt > 0u) {
            val = uart[u_i].rx_fifo[uart[u_i].rx_head];
            uart[u_i].rx_head = (uint8) ((uart[u_i].rx_head + 1u) % UART_RX_FIFO_SZ);
            uart[u_i].rx_cnt--;
            }
        else val = uart[u_i].rbr;
        if (uart[u_i].rx_cnt > 0u) {
            uart[u_i].rbr = uart[u_i].rx_fifo[uart[u_i].rx_head];
            uart[u_i].lsr |= 1u;
            }
        else uart[u_i].lsr &= ~1u;
        uart_eval_irq (u_i);
        return val;
    case 1: return (uart[u_i].lcr & 0x80u) ? uart[u_i].dlm : uart[u_i].ier;
    case 2:
        val = uart[u_i].iir;
        if ((val & 0x0Fu) == 0x02u) { uart[u_i].thre_ip = 0; uart_eval_irq (u_i); }
        return val;
    case 3: return uart[u_i].lcr;
    case 4: return uart[u_i].mcr;
    case 5: return uart[u_i].lsr;
    case 6: return (uart[u_i].mcr & 0x10u) ? ((uart[u_i].mcr & 0x0Fu) << 4) : uart[u_i].msr;
    case 7: return uart[u_i].scr;
    }
return 0;
}

static t_stat com_tx_svc (UNIT *uptr);
static t_stat tti_svc (UNIT *uptr);
static UNIT tti_units[3] = {
    { UDATA (&tti_svc, UNIT_IDLE, 0), 5000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 }
    };

static void uart_wr (uint32 idx, uint32 off, uint8 val)
{
uint32 u_i = idx & 1u;
switch (off & 7u) {
    case 0:
        if (uart[u_i].lcr & 0x80u) { uart[u_i].dll = val; return; }
        if (uart[u_i].mcr & 0x10u) uart_rx_push (u_i, val);
        else if (u_i == 0u) sim_putchar (val);
        uart[u_i].lsr |= 0x60u;
        uart[u_i].thre_ip = 0;
        uart_eval_irq (u_i);
        sim_cancel (&tti_units[1u + u_i]);
        sim_activate (&tti_units[1u + u_i], tti_units[1u + u_i].wait);
        break;
    case 1:
        if (uart[u_i].lcr & 0x80u) { uart[u_i].dlm = val; return; }
        uart[u_i].ier = val & 0x0Fu;
        if (uart[u_i].ier & 2u) { sim_cancel (&tti_units[1u + u_i]); uart[u_i].thre_ip = 1u; }
        else { uart[u_i].thre_ip = 0; sim_cancel (&tti_units[1u + u_i]); }
        uart_eval_irq (u_i);
        break;
    case 2:
        uart[u_i].fcr = val;
        if (val & 0x02u) { uart[u_i].rx_head = uart[u_i].rx_tail = uart[u_i].rx_cnt = 0; uart[u_i].lsr &= ~1u; }
        uart_eval_irq (u_i);
        break;
    case 3: uart[u_i].lcr = val; break;
    case 4: uart[u_i].mcr = val & 0x1Fu; break;
    case 7: uart[u_i].scr = val; break;
    }
}

static t_stat com_tx_svc (UNIT *uptr)
{
uint32 idx = (uint32) (uptr - &tti_units[1]);
if (idx < 2u && (uart[idx].ier & 2u)) {
    uart[idx].thre_ip = 1u;
    uart_eval_irq (idx);
    }
return SCPE_OK;
}

static t_stat tti_svc (UNIT *uptr)
{
int32 c = sim_poll_kbd ();
if (c >= SCPE_KFLAG)
    uart_rx_push (0u, (uint8) (c & 0xFF));
if (sim_clock_coschedule_tmr (uptr, TMR_CLK, 20) != SCPE_OK)
    sim_activate (uptr, 5000);
return SCPE_OK;
}
static t_stat tti_reset (DEVICE *dptr)
{
(void) dptr;
sim_cancel (&tti_units[1]);
sim_cancel (&tti_units[2]);
memset (uart, 0, sizeof (uart));
uart[0].lsr = uart[1].lsr = 0x60u;
uart[0].msr = uart[1].msr = 0xB0u;
uart[0].iir = uart[1].iir = 0x01u;
uart[0].irq = 4u; uart[1].irq = 3u;
if (sim_clock_coschedule_tmr (dptr->units, TMR_CLK, 20) != SCPE_OK)
    sim_activate (dptr->units, 5000);
return SCPE_OK;
}
DEVICE tti_dev = {
    "TTI", tti_units, NULL, NULL, 3, 16, 8, 1, 16, 8,
    NULL, NULL, &tti_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
static UNIT com2_unit = { UDATA (NULL, 0, 0) };
DEVICE com2_dev = {
    "COM2", &com2_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, DEV_DISABLE | DEV_DIS, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
static UNIT rom_unit = { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE, 0) };
DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* ======================================================================
   3. QLogic ISP1020 SCSI HBA (PCI0 Slot 2, DRIR bit 4) & DKA0..7
   ====================================================================== */

static uint8 isp_cfg[256];
static uint16 isp_cfg0 = 0, isp_cfg1 = 0, isp_icr = 0, isp_isr = 0, isp_sema = 0, isp_hccr = 0x0020u;
static uint16 isp_sxp_reg[32] = { 0 };
static uint16 isp_risc_ram[65536] = { 0 };
static t_bool isp_fw_loaded = FALSE;
static uint16 isp_mbox[8];
static uint32 isp_req_addr = 0, isp_rsp_addr = 0;
static uint16 isp_req_len = 0, isp_rsp_len = 0, isp_req_in = 0, isp_req_out = 0, isp_rsp_in = 0, isp_rsp_out = 0;
static uint32 isp_asserted_irq = 64u;

static UNIT dka_units[8] = {
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0xFFFFFFFFu) }
    };
static uint32 dka_blk_sz[8] = { 0 };

static t_stat dka_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
int uidx = (int) (uptr - dka_units);
if (uidx >= 0 && uidx < 8)
    dka_blk_sz[uidx] = 0;
if (uptr->u3 != 0)
    uptr->flags |= UNIT_RO;
r = alpha_disk_attach (uptr, cptr, 512u);
if (r == SCPE_OK && uptr->capac == 0 && uptr->fileref)
    uptr->capac = (t_addr) (sim_fsize_ex (uptr->fileref) / 512u);
return r;
}
static t_stat dka_detach (UNIT *uptr)
{
int uidx = (int) (uptr - dka_units);
if (uidx >= 0 && uidx < 8)
    dka_blk_sz[uidx] = 0;
return alpha_disk_detach (uptr);
}
static t_stat dka_reset (DEVICE *dptr)
{
(void) dptr;
memset (dka_blk_sz, 0, sizeof (dka_blk_sz));
memset (isp_cfg, 0, sizeof (isp_cfg));
isp_cfg[0x00] = 0x77u; isp_cfg[0x01] = 0x10u;           /* QLogic 1077:1020 */
isp_cfg[0x02] = 0x20u; isp_cfg[0x03] = 0x10u;
isp_cfg[0x04] = 0x07u;
isp_cfg[0x08] = 0x02u;
isp_cfg[0x0B] = 0x01u;                                  /* Mass storage / SCSI */
isp_cfg[0x10] = 0x01u; isp_cfg[0x11] = 0x80u;           /* I/O BAR0 = 0x8000 */
isp_cfg[0x17] = 0x09u;                                  /* MEM BAR1 = 0x09000000 */
isp_cfg[0x3C] = 4u;                                     /* Slot 2 INTA -> DRIR bit 4 */
isp_cfg[0x3D] = 0x01u;
isp_cfg0 = isp_cfg1 = isp_icr = isp_isr = isp_sema = 0;
isp_hccr = 0x0020u;
isp_fw_loaded = FALSE;
memset (isp_sxp_reg, 0, sizeof (isp_sxp_reg));
memset (isp_mbox, 0, sizeof (isp_mbox));
isp_mbox[1] = 0x4953u; isp_mbox[2] = 0x5020u; isp_mbox[3] = 0x2020u; isp_mbox[4] = 0x0001u;
isp_req_len = isp_rsp_len = 0;
isp_req_in = isp_req_out = isp_rsp_in = isp_rsp_out = 0;
pyxis_set_pci_irq (isp_cfg[0x3C], 4u, &isp_asserted_irq, FALSE);
return SCPE_OK;
}
static t_stat dka_set_cdrom (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) val; (void) cptr; (void) desc;
uptr->u3 = 1;
return SCPE_OK;
}
static t_stat dka_set_disk (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) val; (void) cptr; (void) desc;
uptr->u3 = 0;
uptr->flags &= ~UNIT_RO;
return SCPE_OK;
}
static MTAB dka_mod[] = {
    { MTAB_XTD | MTAB_VUN, 0, NULL, "CDROM", &dka_set_cdrom, NULL, NULL, "CD-ROM" },
    { MTAB_XTD | MTAB_VUN, 0, NULL, "DISK", &dka_set_disk, NULL, NULL, "Disk" },
    { MTAB_XTD | MTAB_VUN, 0, "FORMAT", "FORMAT", &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Display/set disk format (AUTO/SIMH/RAW/VHD/GZIP)" },
    { 0 }
    };
DEVICE dka_dev = {
    "DKA", dka_units, NULL, dka_mod, 8, 16, 31, 1, 16, 8,
    NULL, NULL, &dka_reset, NULL, &dka_attach, &dka_detach,
    NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

static uint32 isp_bar0 (void) { return ((uint32) isp_cfg[0x10] | ((uint32) isp_cfg[0x11] << 8)) & 0xFF00u; }
static uint32 isp_bar1 (void)
{
return ((uint32) isp_cfg[0x14] | ((uint32) isp_cfg[0x15] << 8) |
        ((uint32) isp_cfg[0x16] << 16) | ((uint32) isp_cfg[0x17] << 24)) & ~0xFFFu;
}

/* OS QUIRK (Tru64 UNIX 5.1B isp): reads RISC RAM word 0x1003 via mailbox 0x0005
   to size its DMA/firmware buffer; 0 causes panic("contig_malloc: invalid size argument"). */
static void isp_ensure_default_sram (void)
{
if (!isp_fw_loaded && isp_risc_ram[0x1003] == 0) {
    uint32 i;
    isp_risc_ram[0x1003] = 0x0020u;
    for (i = 0x1005u; i < 0x1020u; i++)
        isp_risc_ram[i] = 0x2020u;
    }
}

static void isp_eval_irq (void)
{
t_bool act = ((isp_icr & 0x0002u) != 0) && ((isp_isr & 0x800Cu) != 0);
pyxis_set_pci_irq (isp_cfg[0x3C], 4u, &isp_asserted_irq, act);
}

static uint8 isp_sense[32] = { 0 };

static void isp_push_rsp (uint32 handle, uint32 scsi_st, uint32 comp_st, uint32 state, uint32 resid)
{
uint8 rsp[64];
uint32 pa;
uint16 status_flags;
if (isp_rsp_len == 0) return;
if (comp_st == 0u && scsi_st == 0u && resid != 0u)
    comp_st = 0x0015u;
if (comp_st != 0x0001u)
    state |= 0x1100u;
status_flags = (comp_st == 0x0001u && state == 0x0100u) ? 0x0040u : 0u;
memset (rsp, 0, sizeof (rsp));
rsp[0] = 0x03u; rsp[1] = 0x01u;
rsp[4] = (uint8) handle; rsp[5] = (uint8) (handle >> 8);
rsp[6] = (uint8) (handle >> 16); rsp[7] = (uint8) (handle >> 24);
rsp[8] = (uint8) scsi_st; rsp[9] = (uint8) (scsi_st >> 8);
rsp[10] = (uint8) comp_st; rsp[11] = (uint8) (comp_st >> 8);
rsp[12] = (uint8) state; rsp[13] = (uint8) (state >> 8);
rsp[14] = (uint8) status_flags; rsp[15] = (uint8) (status_flags >> 8);
if (scsi_st == 0x02u) {
    rsp[13] |= 0x20u;
    rsp[18] = 18u; rsp[19] = 0u;
    memcpy (rsp + 32, isp_sense, 18u);
    }
rsp[20] = (uint8) resid; rsp[21] = (uint8) (resid >> 8);
rsp[22] = (uint8) (resid >> 16); rsp[23] = (uint8) (resid >> 24);
pa = isp_rsp_addr + (isp_rsp_in * 64u);
cia_dma_wr (pa, rsp, 64u);
isp_rsp_in = (isp_rsp_in + 1u) % isp_rsp_len;
isp_mbox[5] = isp_rsp_in;
isp_isr |= 0x800Cu;
isp_eval_irq ();
}

static uint32 isp_dma_xfer (const uint8 *iocb, uint8 *buf, uint32 len, t_bool to_host)
{
uint32 seg_cnt = ((uint32) iocb[18]) | (((uint32) iocb[19]) << 8);
uint32 pos = 0, rem = len, seg_done = 0;
t_bool is_a64 = (iocb[0] == 0x09u);
uint32 dsd_off = is_a64 ? 40u : 32u;
uint32 dsd_sz = is_a64 ? 12u : 8u;
uint8 cur[64];
if (seg_cnt == 0u) seg_cnt = 1u;
memcpy (cur, iocb, 64u);
while (seg_done < seg_cnt && rem > 0u) {
    for (; seg_done < seg_cnt && (dsd_off + dsd_sz) <= 64u && rem > 0u; seg_done++, dsd_off += dsd_sz) {
        uint32 s_addr = ((uint32) cur[dsd_off]) | (((uint32) cur[dsd_off + 1u]) << 8) |
                        (((uint32) cur[dsd_off + 2u]) << 16) | (((uint32) cur[dsd_off + 3u]) << 24);
        uint32 lo_off = is_a64 ? 8u : 4u;
        uint32 s_len = ((uint32) cur[dsd_off + lo_off]) | (((uint32) cur[dsd_off + lo_off + 1u]) << 8) |
                       (((uint32) cur[dsd_off + lo_off + 2u]) << 16) | (((uint32) cur[dsd_off + lo_off + 3u]) << 24);
        if (s_len == 0u) continue;
        {
            uint32 chunk = (s_len > rem) ? rem : s_len;
            if (to_host) cia_dma_wr (s_addr, buf + pos, chunk);
            else cia_dma_rd (s_addr, buf + pos, chunk);
            pos += chunk; rem -= chunk;
        }
        }
    if (seg_done < seg_cnt && rem > 0u && isp_req_out != isp_req_in && isp_req_len > 0u) {
        uint32 cpa = isp_req_addr + (isp_req_out * 64u);
        isp_req_out = (isp_req_out + 1u) % isp_req_len;
        if (!cia_dma_rd (cpa, cur, 64u)) break;
        is_a64 = (cur[0] == 0x0Au);
        dsd_off = is_a64 ? 4u : 8u;
        dsd_sz = is_a64 ? 12u : 8u;
        }
    else break;
    }
return pos;
}

static void isp_write_status_iocb (uint32 handle, uint16 scsi_st, uint16 comp_st, uint16 state, uint32 resid)
{
isp_push_rsp (handle, scsi_st, comp_st, state, resid);
}

static void isp_exec_iocb (uint32 pci_addr)
{
uint8 iocb[64];
uint32 handle, tid, lun;
const uint8 *cdb;
UNIT *u;
t_bool is_cd;
uint32 sec_sz, total_secs;

if (!cia_dma_rd (pci_addr, iocb, 64u)) {
    sim_debug (TSUNAMI_DBG_ISP, &tsunami_dev, "iocb dma_rd failed pa=0x%08X\n", pci_addr);
    return;
    }
sim_debug (TSUNAMI_DBG_ISP, &tsunami_dev, "iocb pa=0x%08X type=0x%02X tgt=%u lun=%u cdb0=0x%02X\n",
           pci_addr, iocb[0], iocb[9], iocb[8], iocb[20]);
if (iocb[0] == 0x04u) return;                           /* MARKER */
if (iocb[0] != 0x01u && iocb[0] != 0x09u && iocb[0] != 0x11u) return;
handle = ((uint32) iocb[4]) | (((uint32) iocb[5]) << 8) |
         (((uint32) iocb[6]) << 16) | (((uint32) iocb[7]) << 24);
lun = iocb[8];
tid = iocb[9];
cdb = &iocb[20];
if (tid == 6u) { tz_exec_scsi (iocb, handle, (uint8) lun, cdb, isp_dma_xfer, isp_write_status_iocb, isp_sense); return; }
if (tid == 5u && hsz_is_enabled ()) { hsz_exec_scsi (iocb, handle, (uint8) lun, cdb, isp_dma_xfer, isp_write_status_iocb, isp_sense); return; }

u = (tid < 8u) ? &dka_units[tid] : NULL;
if (!u || (u->flags & UNIT_DIS) || !(u->flags & UNIT_ATT) || !u->fileref) {
    isp_write_status_iocb (handle, 0, 0x0001u, 0x0100u, 0);
    return;
    }
if (lun != 0u) {
    if (cdb[0] == 0x12u) {
        uint8 inq[36];
        uint32 alen = (cdb[4] < 36u) ? cdb[4] : 36u;
        memset (inq, 0, sizeof (inq));
        inq[0] = 0x7Fu;
        if (alen > 0u) isp_dma_xfer (iocb, inq, alen, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0E00u, 0);
        }
    else {
        memset (isp_sense, 0, sizeof (isp_sense));
        isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x25u;
        isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
        }
    return;
    }
is_cd = (u->u3 != 0) || (tid == 4u) || (tid == 3u);
sec_sz = (is_cd && dka_blk_sz[tid] != 0u) ? dka_blk_sz[tid] : (is_cd ? 2048u : 512u);
total_secs = (uint32) (alpha_disk_size (u) / sec_sz);

switch (cdb[0]) {
    case 0x00u:                                         /* TEST UNIT READY */
    case 0x1Eu:                                         /* PREVENT/ALLOW */
    case 0x1Bu:                                         /* START/STOP */
    case 0x2Fu:                                         /* VERIFY */
    case 0x35u:                                         /* SYNCHRONIZE CACHE */
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
    case 0x03u: {                                       /* REQUEST SENSE */
        uint32 alen = cdb[4] ? cdb[4] : 18u;
        if (alen > 32u) alen = 32u;
        if (isp_sense[0] == 0u) { isp_sense[0] = 0x70u; isp_sense[7] = 10u; }
        isp_dma_xfer (iocb, isp_sense, alen, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x12u: {                                       /* INQUIRY */
        if (cdb[1] & 1u) {                              /* EVPD */
            uint8 pg = cdb[2], vpd[64];
            uint32 alen = cdb[4];
            memset (vpd, 0, sizeof (vpd));
            if (pg == 0x00u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x00u; vpd[3] = 3u;
                vpd[4] = 0x00u; vpd[5] = 0x80u; vpd[6] = 0x83u;
                if (alen > 7u) alen = 7u;
                if (alen > 0u) isp_dma_xfer (iocb, vpd, alen, TRUE);
                isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
                }
            else if (pg == 0x80u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x80u; vpd[3] = 8u;
                memcpy (vpd + 4, "CLIPPER0", 8);
                if (alen > 12u) alen = 12u;
                if (alen > 0u) isp_dma_xfer (iocb, vpd, alen, TRUE);
                isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
                }
            else if (pg == 0x83u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x83u; vpd[3] = 12u;
                vpd[4] = 0x02u; vpd[5] = 0x01u; vpd[7] = 8u;
                memcpy (vpd + 8, "CLIPPER0", 8);
                if (alen > 16u) alen = 16u;
                if (alen > 0u) isp_dma_xfer (iocb, vpd, alen, TRUE);
                isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
                }
            else {
                memset (isp_sense, 0, sizeof (isp_sense));
                isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x24u;
                isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
                }
            break;
            }
        uint8 inq[36];
        uint32 alen = cdb[4];
        memset (inq, 0, sizeof (inq));
        inq[0] = is_cd ? 0x05u : 0x00u;
        inq[1] = is_cd ? 0x80u : 0x00u;
        inq[2] = 0x02u; inq[3] = 0x02u; inq[4] = 31u;
        memcpy (inq + 8,  "DEC     ", 8);
        memcpy (inq + 16, is_cd ? "RRD46           " : "RZ28            ", 16);
        memcpy (inq + 32, "1.0 ", 4);
        if (alen > 36u) alen = 36u;
        if (alen > 0u) isp_dma_xfer (iocb, inq, alen, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x25u: {                                       /* READ CAPACITY(10) */
        uint8 cap[8];
        uint32 last = (total_secs > 0u) ? (total_secs - 1u) : 0u;
        cap[0] = (uint8) (last >> 24); cap[1] = (uint8) (last >> 16);
        cap[2] = (uint8) (last >> 8);  cap[3] = (uint8) last;
        cap[4] = (uint8) (sec_sz >> 24); cap[5] = (uint8) (sec_sz >> 16);
        cap[6] = (uint8) (sec_sz >> 8);  cap[7] = (uint8) sec_sz;
        isp_dma_xfer (iocb, cap, 8u, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x08u: case 0x28u: {                           /* READ(6) / READ(10) */
        /* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Reuse a
           static 2 MB transfer buffer in isp_exec_iocb() instead of malloc/memset/free. */
        static uint8 isp_xfer_buf[2u * 1024u * 1024u];
        uint32 lba = (cdb[0] == 0x08u)
            ? ((((uint32) (cdb[1] & 0x1Fu)) << 16) | (((uint32) cdb[2]) << 8) | cdb[3])
            : ((((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5]);
        uint32 cnt = (cdb[0] == 0x08u) ? (cdb[4] ? cdb[4] : 256u) : ((((uint32) cdb[7]) << 8) | cdb[8]);
        uint32 bytes = cnt * sec_sz;
        uint8 *heap_buf = (bytes > sizeof (isp_xfer_buf)) ? (uint8 *) malloc (bytes) : NULL;
        uint8 *buf = (bytes == 0u) ? NULL : ((heap_buf != NULL) ? heap_buf : ((bytes <= sizeof (isp_xfer_buf)) ? isp_xfer_buf : NULL));
        if (buf) {
            uint32 rd = 0;
            alpha_disk_read_bytes (u, (t_offset) (((t_uint64) lba) * sec_sz), buf, bytes, &rd);
            if (rd < bytes)
                memset (buf + rd, 0, bytes - rd);
            isp_dma_xfer (iocb, buf, bytes, TRUE);
            free (heap_buf);
            }
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x0Au: case 0x2Au: case 0x2Eu: {                /* WRITE(6/10) / WRITE AND VERIFY(10) */
        static uint8 isp_wr_buf[2u * 1024u * 1024u];
        uint32 lba, cnt, bytes;
        uint8 *heap_buf, *buf;
        if (u->flags & UNIT_RO) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x07u; isp_sense[7] = 10u; isp_sense[12] = 0x27u;
            isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        lba = (cdb[0] == 0x0Au)
            ? ((((uint32) (cdb[1] & 0x1Fu)) << 16) | (((uint32) cdb[2]) << 8) | cdb[3])
            : ((((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5]);
        cnt = (cdb[0] == 0x0Au) ? (cdb[4] ? cdb[4] : 256u) : ((((uint32) cdb[7]) << 8) | cdb[8]);
        bytes = cnt * sec_sz;
        heap_buf = (bytes > sizeof (isp_wr_buf)) ? (uint8 *) malloc (bytes) : NULL;
        buf = (bytes == 0u) ? NULL : ((heap_buf != NULL) ? heap_buf : ((bytes <= sizeof (isp_wr_buf)) ? isp_wr_buf : NULL));
        if (buf) {
            uint32 wr = 0;
            isp_dma_xfer (iocb, buf, bytes, FALSE);
            alpha_disk_write_bytes (u, (t_offset) (((t_uint64) lba) * sec_sz), buf, bytes, &wr);
            free (heap_buf);
            }
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x1Au: case 0x5Au: {                           /* MODE SENSE(6/10) */
        /* OS QUIRK (Digital UNIX V4.0E disklabel): requires valid Mode Sense page 0x03/0x04
           geometry + block descriptor; all-zeros causes "invented_geometry: bad flag". */
        t_bool m10 = (cdb[0] == 0x5Au);
        uint32 pc = (cdb[2] >> 6) & 3u;
        uint32 page = cdb[2] & 0x3Fu;
        uint32 dbd = cdb[1] & 0x08u;
        uint32 alen = m10 ? ((((uint32) cdb[7]) << 8) | cdb[8]) : cdb[4];
        uint32 pos = m10 ? 8u : 4u;
        uint32 xfer;
        uint8 ms[256];
        t_bool valid_page = is_cd
            ? (page == 0x00u || page == 0x01u || page == 0x2Au || page == 0x3Fu)
            : (page == 0x00u || page == 0x01u || page == 0x02u || page == 0x03u ||
               page == 0x04u || page == 0x08u || page == 0x0Au || page == 0x3Fu);
        if (!valid_page) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x24u;
            isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        memset (ms, 0, sizeof (ms));
        if (m10) {
            ms[3] = (is_cd || (u->flags & UNIT_RO)) ? 0x80u : 0x00u;
            ms[7] = dbd ? 0u : 8u;
            }
        else {
            ms[2] = (is_cd || (u->flags & UNIT_RO)) ? 0x80u : 0x00u;
            ms[3] = dbd ? 0u : 8u;
            }
        if (!dbd) {
            uint32 nblks_bd = (total_secs > 0xFFFFFFu) ? 0xFFFFFFu : total_secs;
            ms[pos + 1u] = (uint8) (nblks_bd >> 16);
            ms[pos + 2u] = (uint8) (nblks_bd >> 8);
            ms[pos + 3u] = (uint8) nblks_bd;
            ms[pos + 5u] = (uint8) (sec_sz >> 16);
            ms[pos + 6u] = (uint8) (sec_sz >> 8);
            ms[pos + 7u] = (uint8) sec_sz;
            pos += 8u;
            }
        if (page == 0x01u || page == 0x3Fu) {           /* Read-Write Error Recovery */
            ms[pos + 0u] = 0x01u; ms[pos + 1u] = 0x0Au;
            if (pc != 1u) { ms[pos + 3u] = 0x03u; ms[pos + 8u] = 0x03u; }
            pos += 12u;
            }
        if (!is_cd && (page == 0x02u || page == 0x3Fu)) { /* Disconnect-Reconnect */
            ms[pos + 0u] = 0x02u; ms[pos + 1u] = 0x0Eu;
            pos += 16u;
            }
        if (!is_cd && (page == 0x03u || page == 0x3Fu)) { /* Format Device */
            uint32 spt = 64u;
            ms[pos + 0u] = 0x03u; ms[pos + 1u] = 0x16u;
            if (pc != 1u) {
                ms[pos + 10u] = (uint8) (spt >> 8); ms[pos + 11u] = (uint8) spt;
                ms[pos + 12u] = (uint8) (sec_sz >> 8); ms[pos + 13u] = (uint8) sec_sz;
                ms[pos + 15u] = 1u; ms[pos + 20u] = 0x40u;
                }
            pos += 24u;
            }
        if (!is_cd && (page == 0x04u || page == 0x3Fu)) { /* Rigid Disk Geometry */
            uint32 heads = 16u, spt = 64u;
            uint32 ncyl = total_secs / (heads * spt);
            if (ncyl == 0u) ncyl = 1u;
            ms[pos + 0u] = 0x04u; ms[pos + 1u] = 0x16u;
            if (pc != 1u) {
                ms[pos + 2u] = (uint8) (ncyl >> 16); ms[pos + 3u] = (uint8) (ncyl >> 8);
                ms[pos + 4u] = (uint8) ncyl; ms[pos + 5u] = (uint8) heads;
                ms[pos + 20u] = 0x15u; ms[pos + 21u] = 0x18u;
                }
            pos += 24u;
            }
        if (!is_cd && (page == 0x08u || page == 0x3Fu)) { /* Caching */
            ms[pos + 0u] = 0x08u; ms[pos + 1u] = 0x0Au;
            if (pc != 1u) ms[pos + 2u] = 0x04u;         /* WCE=1 */
            pos += 12u;
            }
        if (!is_cd && (page == 0x0Au || page == 0x3Fu)) { /* Control Mode */
            ms[pos + 0u] = 0x0Au; ms[pos + 1u] = 0x06u;
            pos += 8u;
            }
        if (m10) {
            ms[0] = (uint8) (((pos - 2u) >> 8) & 0xFFu);
            ms[1] = (uint8) ((pos - 2u) & 0xFFu);
            }
        else {
            ms[0] = (uint8) (pos - 1u);
            }
        xfer = (alen < pos) ? alen : pos;
        if (xfer > 0u) isp_dma_xfer (iocb, ms, xfer, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x15u: {                                       /* MODE SELECT(6) */
        uint32 alen = (cdb[4] < 64u) ? cdb[4] : 64u;
        uint8 msel[64];
        if (alen > 0u) {
            memset (msel, 0, sizeof (msel));
            isp_dma_xfer (iocb, msel, alen, FALSE);
            if (is_cd && alen >= 12u && msel[3] >= 8u) {
                uint32 nsz = (((uint32) msel[9]) << 16) | (((uint32) msel[10]) << 8) | msel[11];
                if (nsz == 512u || nsz == 2048u)
                    dka_blk_sz[tid] = nsz;
                }
            }
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x55u: {                                       /* MODE SELECT(10) */
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        uint8 msel[256];
        if (alen > 256u) alen = 256u;
        if (alen > 0u)
            isp_dma_xfer (iocb, msel, alen, FALSE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x43u: {                                       /* READ TOC */
        uint8 toc[12];
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (!is_cd) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
            isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        memset (toc, 0, sizeof (toc));
        toc[1] = 10u; toc[2] = 1u; toc[3] = 1u;
        toc[5] = 0x14u; toc[6] = 1u;
        if (alen > sizeof (toc)) alen = sizeof (toc);
        if (alen > 0u) isp_dma_xfer (iocb, toc, alen, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x46u: {                                       /* GET CONFIGURATION */
        uint8 cfg[16];
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (!is_cd) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
            isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (alen > 16u) alen = 16u;
        memset (cfg, 0, sizeof (cfg));
        cfg[3] = 12u; cfg[7] = (tid == 3u) ? 0x10u : 0x08u;
        if (alen > 0u) isp_dma_xfer (iocb, cfg, alen, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0xADu: {                                       /* READ DVD STRUCTURE */
        uint8 dvd[20];
        uint32 alen = (((uint32) cdb[8]) << 8) | cdb[9];
        if (!is_cd) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
            isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (alen > 20u) alen = 20u;
        memset (dvd, 0, sizeof (dvd));
        dvd[1] = 18u; dvd[4] = 0x01u;
        if (alen > 0u) isp_dma_xfer (iocb, dvd, alen, TRUE);
        isp_write_status_iocb (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    default:
        /* OS QUIRK (OpenVMS DKDRIVER): retries 0x51 (READ DISC INFORMATION) infinitely
           if default: returns GOOD status without data; return Illegal Request instead. */
        memset (isp_sense, 0, sizeof (isp_sense));
        isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
        isp_write_status_iocb (handle, 0x02u, 0, 0x0E00u, 0);
        break;
    }
}

static uint32 isp_reg_rd (uint32 off, uint32 lnt)
{
uint16 v = 0;
uint32 r = off & 0xFEu;
if (lnt == L_LONG)
    return isp_reg_rd (off, L_WORD) | (isp_reg_rd (off + 2u, L_WORD) << 16);
if (r == 0x00u) v = 0x1077u;
else if (r == 0x02u) v = 0x1020u;
else if (r == 0x04u) v = isp_cfg0;
else if (r == 0x06u) v = isp_cfg1;
else if (r == 0x08u) v = isp_icr;
else if (r == 0x0Au) v = isp_isr;
else if (r == 0x0Cu) v = isp_sema;
else if (r == 0x0Eu) v = 0;
else if (r >= 0x70u && r <= 0x7Eu) v = isp_mbox[(r - 0x70u) >> 1];
else if (r >= 0x80u && r <= 0xBEu) v = isp_sxp_reg[(r - 0x80u) >> 1];
else if (r == 0xC0u) v = isp_hccr;
if (lnt == L_BYTE) return (off & 1u) ? ((v >> 8) & 0xFFu) : (v & 0xFFu);
return v;
}

static void isp_run_req_queue (void)
{
uint32 guard = 0;
/* OS QUIRK (ISP1020 continuation IOCBs): advance isp_req_out BEFORE calling
   isp_exec_iocb() so isp_dma_xfer() reads continuation IOCBs for seg_cnt > 4
   rather than re-reading the Command IOCB itself. */
while (isp_req_len > 0 && isp_req_out != isp_req_in && guard++ < 256u) {
    uint32 pa = isp_req_addr + (isp_req_out * 64u);
    isp_req_out = (isp_req_out + 1u) % isp_req_len;
    isp_exec_iocb (pa);
    }
}

static void isp_exec_mbox (void)
{
uint16 cmd = isp_mbox[0];
sim_debug (TSUNAMI_DBG_ISP, &tsunami_dev,
           "mbox cmd=0x%04X [1]=0x%04X [2]=0x%04X [3]=0x%04X [4]=0x%04X [5]=0x%04X\n",
           cmd, isp_mbox[1], isp_mbox[2], isp_mbox[3], isp_mbox[4], isp_mbox[5]);
switch (cmd) {
    case 0x0001u: case 0x0009u: case 0x000Bu: {
        uint32 raddr = isp_mbox[1];
        uint32 dma = (((uint32) isp_mbox[2]) << 16) | isp_mbox[3];
        uint32 wcnt = isp_mbox[4], i;
        for (i = 0; i < wcnt; i++) {
            uint8 tmp[2];
            if (!cia_dma_rd (dma + (i * 2u), tmp, 2u)) break;
            isp_risc_ram[(raddr + i) & 0xFFFFu] = ((uint16) tmp[0]) | (((uint16) tmp[1]) << 8);
            }
        if (wcnt > 0) isp_fw_loaded = TRUE;
        isp_mbox[0] = 0x4000u;
        break;
        }
    case 0x0002u:
        isp_mbox[0] = 0x4000u; isp_mbox[1] = 0x0000u;
        break;
    case 0x0003u: case 0x000Au: case 0x000Cu: {
        uint32 raddr = isp_mbox[1];
        uint32 dma = (((uint32) isp_mbox[2]) << 16) | isp_mbox[3];
        uint32 wcnt = isp_mbox[4], i;
        isp_ensure_default_sram ();
        for (i = 0; i < wcnt; i++) {
            uint16 w = isp_risc_ram[(raddr + i) & 0xFFFFu];
            uint8 tmp[2];
            tmp[0] = (uint8) (w & 0xFFu); tmp[1] = (uint8) ((w >> 8) & 0xFFu);
            if (!cia_dma_wr (dma + (i * 2u), tmp, 2u)) break;
            }
        isp_mbox[0] = 0x4000u;
        break;
        }
    case 0x0004u:
        isp_risc_ram[isp_mbox[1]] = isp_mbox[2];
        isp_fw_loaded = TRUE;
        isp_mbox[0] = 0x4000u;
        break;
    case 0x0005u:
        isp_ensure_default_sram ();
        isp_mbox[2] = isp_risc_ram[isp_mbox[1]];
        isp_mbox[0] = 0x4000u;
        break;
    case 0x0007u:
        isp_ensure_default_sram ();
        isp_mbox[0] = 0x4000u; isp_mbox[1] = 0x0000u; isp_mbox[2] = 0x0000u;
        break;
    case 0x0008u:
        isp_mbox[0] = 0x4000u;
        isp_mbox[1] = 1u; isp_mbox[2] = 0x35u; isp_mbox[3] = 0u;
        isp_mbox[4] = 0u; isp_mbox[5] = 0x1020u;
        break;
    case 0x000Fu:
        isp_mbox[0] = 0x4000u; isp_mbox[1] = 2u;
        break;
    case 0x0010u: case 0x0052u:
        isp_req_len = isp_mbox[1];
        isp_req_addr = (((uint32) isp_mbox[2]) << 16) | isp_mbox[3];
        isp_req_in = isp_req_out = isp_mbox[4];
        isp_mbox[0] = 0x4000u;
        break;
    case 0x0011u: case 0x0053u:
        isp_rsp_len = isp_mbox[1];
        isp_rsp_addr = (((uint32) isp_mbox[2]) << 16) | isp_mbox[3];
        isp_rsp_in = isp_rsp_out = isp_mbox[5];
        isp_mbox[0] = 0x4000u;
        break;
    case 0x0012u:
        isp_exec_iocb ((((uint32) isp_mbox[2]) << 16) | isp_mbox[3]);
        isp_mbox[0] = 0x4000u;
        break;
    case 0x0020u:
        isp_mbox[0] = 0x4000u; isp_mbox[1] = 7u;
        break;
    case 0x0069u:
        isp_mbox[0] = 0x4000u; isp_mbox[1] = 3u;
        break;
    default:
        isp_mbox[0] = 0x4000u;
        break;
    }
isp_hccr &= ~0x0080u;
isp_sema |= 0x0001u;
isp_isr |= 0x800Cu;
isp_eval_irq ();
}

static void isp_reg_wr (uint32 off, uint32 val, uint32 lnt)
{
uint16 v = (uint16) (val & 0xFFFFu);
uint32 r = off & 0xFEu;
if (lnt == L_LONG) {
    isp_reg_wr (off, val & 0xFFFFu, L_WORD);
    isp_reg_wr (off + 2u, (val >> 16) & 0xFFFFu, L_WORD);
    return;
    }
if (r == 0x04u) isp_cfg0 = v;
else if (r == 0x06u) isp_cfg1 = v;
else if (r == 0x08u) {
    if (v & 0x0001u) {
        memset (dka_blk_sz, 0, sizeof (dka_blk_sz));
        isp_icr = 0; isp_isr = 0; isp_sema = 0;
        isp_hccr = 0x0020u;
        isp_req_len = isp_rsp_len = 0;
        isp_req_in = isp_req_out = isp_rsp_in = isp_rsp_out = 0;
        isp_mbox[0] = 0x0000u;
        isp_mbox[1] = 0x4953u; isp_mbox[2] = 0x5020u;
        isp_mbox[3] = 0x2020u; isp_mbox[4] = 0x0001u;
        }
    else isp_icr = v;
    isp_eval_irq ();
    }
else if (r == 0x0Cu) isp_sema = v & 1u;
else if (r >= 0x70u && r <= 0x7Eu) {
    uint32 idx = (r - 0x70u) >> 1;
    if (lnt == L_BYTE) v &= 0xFFu;
    if (idx == 4u && isp_req_len > 0 && v < isp_req_len) {
        isp_req_in = v;
        isp_run_req_queue ();
        isp_mbox[4] = isp_req_out;
        }
    else if (idx == 5u && isp_rsp_len > 0 && v < isp_rsp_len) {
        isp_rsp_out = v;
        }
    else isp_mbox[idx] = v;
    }
else if (r >= 0x80u && r <= 0xBEu) isp_sxp_reg[(r - 0x80u) >> 1] = v;
else if (r == 0xC0u) {
    uint16 cmd = (uint16) (v & 0xF000u);
    if (cmd == 0x1000u) {
        isp_hccr = 0x0028u;
        isp_isr = 0; isp_sema = 0;
        isp_req_len = isp_rsp_len = 0;
        isp_req_in = isp_req_out = isp_rsp_in = isp_rsp_out = 0;
        isp_mbox[0] = 0x0004u;
        isp_eval_irq ();
        }
    else if (cmd == 0x2000u) isp_hccr |= 0x0020u;
    else if (cmd == 0x3000u) {
        t_bool was_reset = (isp_hccr & 0x0008u) != 0;
        isp_hccr &= ~0x0028u;
        if (was_reset) {
            isp_sema = 0;
            isp_mbox[0] = 0x0000u;
            isp_mbox[1] = 0x4953u; isp_mbox[2] = 0x5020u;
            isp_mbox[3] = 0x2020u; isp_mbox[4] = 0x0001u;
            }
        }
    else if (cmd == 0x5000u) { isp_hccr |= 0x0080u; isp_exec_mbox (); }
    else if (cmd == 0x6000u) isp_hccr &= ~0x0080u;
    else if (cmd == 0x7000u) { isp_isr &= ~0x800Cu; isp_eval_irq (); }
    }
}

/* ======================================================================
   4. PCI0 Config / I/O / Memory & 21272 ReadIO / WriteIO
   ====================================================================== */

static uint32 pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt)
{
t_bool hit = FALSE;
uint32 v;
if (bus == 0 && slot == 7 && func == 0) {
    uint32 r = reg & 0xFFu;
    v = sio_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) sio_cfg[(r + 1u) & 0xFFu]) << 8;
    if (lnt >= L_LONG) v |= (((uint32) sio_cfg[(r + 2u) & 0xFFu]) << 16) | (((uint32) sio_cfg[(r + 3u) & 0xFFu]) << 24);
    return v;
    }
if (bus == 0 && slot == 2 && func == 0) {
    uint32 r = reg & 0xFFu;
    v = isp_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) isp_cfg[(r + 1u) & 0xFFu]) << 8;
    if (lnt >= L_LONG) v |= (((uint32) isp_cfg[(r + 2u) & 0xFFu]) << 16) | (((uint32) isp_cfg[(r + 3u) & 0xFFu]) << 24);
    return v;
    }
v = tu_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
v = ide_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
v = vga_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
v = kz_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
return 0xFFFFFFFFu;
}

static void pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
if (bus == 0 && slot == 7 && func == 0) {
    alpha_pci_cfg_wr_bytes (sio_cfg, reg & 0xFFu, val, lnt, 0x30u, 0x33u);
    return;
    }
if (bus == 0 && slot == 2 && func == 0) {
    uint32 r = reg & 0xFFu;
    if (r == 0x10u && lnt == L_LONG) {
        uint32 b = (val == 0xFFFFFFFFu) ? 0xFFFFFF01u : ((val & ~0xFFu) | 1u);
        isp_cfg[0x10] = (uint8) b; isp_cfg[0x11] = (uint8) (b >> 8);
        isp_cfg[0x12] = (uint8) (b >> 16); isp_cfg[0x13] = (uint8) (b >> 24);
        return;
        }
    if (r == 0x14u && lnt == L_LONG) {
        uint32 b = (val == 0xFFFFFFFFu) ? 0xFFFFF000u : (val & ~0xFFFu);
        isp_cfg[0x14] = (uint8) b; isp_cfg[0x15] = (uint8) (b >> 8);
        isp_cfg[0x16] = (uint8) (b >> 16); isp_cfg[0x17] = (uint8) (b >> 24);
        return;
        }
    alpha_pci_cfg_wr_bytes (isp_cfg, r, val, lnt, 0x30u, 0x33u);
    if (r == 0x3Cu) isp_eval_irq ();
    return;
    }
tu_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit); if (hit) return;
ide_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit); if (hit) return;
vga_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit); if (hit) return;
kz_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit);
}

static uint32 pci_io_rd (uint32 port, uint32 lnt)
{
uint32 p = port & 0xFFFFu;
t_bool hit = FALSE;
uint32 tv;
if (p == 0x0020u || p == 0x0021u || p == 0x00A0u || p == 0x00A1u) {
    uint32 c = (p >= 0xA0u) ? 1u : 0u;
    return ((p & 1u) == 0) ? pic_irr[c] : pic_imr[c];
    }
if (p == 0x0070u || p == 0x0071u) {
    if (p == 0x0071u) {
        if (((rtc_idx <= 0x09u) || (rtc_idx == 0x32u)) && !(rtc_ram[0x0B] & 0x80u))
            rtc_sync_to_ram ();
        if (rtc_idx == 0x0Au)
            return (rtc_ram[0x0A] & 0x7Fu) | ((!(rtc_ram[0x0B] & 0x80u) && rtc_tick_div >= 1020u) ? 0x80u : 0u);
        if (rtc_idx == 0x0Cu) {
            uint8 v = rtc_ram[0x0C];
            rtc_ram[0x0C] = 0;
            ev6_set_irq_pin (22u, FALSE);
            sim_rtcn_tick_ack (2000, TMR_CLK);
            return v;
            }
        if (rtc_idx == 0x0Du) return 0x80u;
        return rtc_ram[rtc_idx & 0x7Fu];
        }
    return rtc_idx;
    }
if (p >= 0x0040u && p <= 0x0043u) return pit_rd (p);
if (p == 0x0061u) { pit_port_b ^= 0x10u; return pit_port_b; }
if (p >= 0x03F8u && p <= 0x03FFu) return uart_rd (0u, p & 7u);
if (p >= 0x02F8u && p <= 0x02FFu) return uart_rd (1u, p & 7u);
if (p >= 0x0378u && p <= 0x037Au) return (p == 0x0379u) ? 0xDFu : lpt_ctrl;
if ((isp_cfg[0x04] & 1u) && ((p & ~0xFFu) == isp_bar0 ())) return isp_reg_rd (p & 0xFFu, lnt);
tv = tu_pci_io_rd (p, lnt, &hit); if (hit) return tv;
tv = kz_pci_io_rd (p, lnt, &hit); if (hit) return tv;
tv = fdc_io_rd (p, lnt, &hit); if (hit) return tv;
tv = dma8237_io_rd (p, lnt, &hit); if (hit) return tv;
tv = ide_pci_io_rd (p, lnt, &hit); if (hit) return tv;
tv = sb_io_rd (p, lnt, &hit); if (hit) return tv;
tv = kbd_io_rd (p, lnt, &hit); if (hit) return tv;
tv = vga_pci_io_rd (p, lnt, &hit); if (hit) return tv;
return 0xFFFFFFFFu;
}

static void pci_io_wr (uint32 port, uint32 val, uint32 lnt)
{
uint32 p = port & 0xFFFFu;
uint8 b = (uint8) (val & 0xFFu);
t_bool hit = FALSE;
if (p == 0x0020u || p == 0x0021u || p == 0x00A0u || p == 0x00A1u) {
    uint32 c = (p >= 0xA0u) ? 1u : 0u;
    if ((p & 1u) == 0) {
        if (b & 0x10u) pic_icw_step[c] = 1;
        else if ((b & 0x18u) == 0x00u && (b & 0x20u)) pic_isr[c] = 0;
        }
    else {
        if (pic_icw_step[c] > 0) { if (++pic_icw_step[c] > 3) pic_icw_step[c] = 0; }
        else pic_imr[c] = b;
        }
    isa_eval_pic ();
    return;
    }
if (p == 0x0070u) { rtc_idx = b & 0x7Fu; return; }
if (p == 0x0071u) {
    uint8 idx = rtc_idx & 0x7Fu;
    if (idx == 0x0Cu || idx == 0x0Du) return;
    rtc_ram[idx] = b;
    if (idx == 0x0Bu && !(b & 0x40u)) ev6_set_irq_pin (22u, FALSE);
    return;
    }
if (p >= 0x0040u && p <= 0x0043u) { pit_wr (p, b); return; }
if (p == 0x0061u) { pit_port_b = (pit_port_b & 0xF0u) | (b & 0x0Fu); return; }
if (p >= 0x03F8u && p <= 0x03FFu) { uart_wr (0u, p & 7u, b); return; }
if (p >= 0x02F8u && p <= 0x02FFu) { uart_wr (1u, p & 7u, b); return; }
if (p == 0x037Au) { lpt_ctrl = b; return; }
if ((isp_cfg[0x04] & 1u) && ((p & ~0xFFu) == isp_bar0 ())) { isp_reg_wr (p & 0xFFu, val, lnt); return; }
tu_pci_io_wr (p, val, lnt, &hit); if (hit) return;
kz_pci_io_wr (p, val, lnt, &hit); if (hit) return;
fdc_io_wr (p, val, lnt, &hit); if (hit) return;
dma8237_io_wr (p, val, lnt, &hit); if (hit) return;
ide_pci_io_wr (p, val, lnt, &hit); if (hit) return;
sb_io_wr (p, val, lnt, &hit); if (hit) return;
kbd_io_wr (p, val, lnt, &hit); if (hit) return;
vga_pci_io_wr (p, val, lnt, &hit);
}

static uint32 pci_mem_rd (uint32 addr, uint32 lnt)
{
t_bool hit = FALSE;
uint32 tv;
if ((isp_cfg[0x04] & 2u) && ((addr & ~0xFFFu) == isp_bar1 ())) return isp_reg_rd (addr & 0xFFu, lnt);
tv = tu_pci_mem_rd (addr, lnt, &hit); if (hit) return tv;
tv = kz_pci_mem_rd (addr, lnt, &hit); if (hit) return tv;
tv = vga_pci_mem_rd (addr, lnt, &hit); if (hit) return tv;
return 0xFFFFFFFFu;
}

static void pci_mem_wr (uint32 addr, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
if ((isp_cfg[0x04] & 2u) && ((addr & ~0xFFFu) == isp_bar1 ())) { isp_reg_wr (addr & 0xFFu, val, lnt); return; }
tu_pci_mem_wr (addr, val, lnt, &hit); if (hit) return;
kz_pci_mem_wr (addr, val, lnt, &hit); if (hit) return;
vga_pci_mem_wr (addr, val, lnt, &hit);
}

t_stat ReadIO (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
*val = 0;
if (pa >= TSUNAMI_PCI0_MEM_BASE && pa < TSUNAMI_PCI0_MEM_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCI0_MEM_BASE);
    if (lnt == L_QUAD) {
        t_uint64 lo = (t_uint64) pci_mem_rd (off, L_LONG);
        t_uint64 hi = (t_uint64) pci_mem_rd (off + 4u, L_LONG);
        *val = lo | (hi << 32);
        }
    else
        *val = pci_mem_rd (off, lnt);
    return TRUE;
    }
if (pa >= TSUNAMI_PCHIP0_BASE && pa < TSUNAMI_PCHIP0_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCHIP0_BASE);
    if (off < 0x100u) *val = p0_wsba[(off >> 6) & 3u];
    else if (off < 0x200u) *val = p0_wsm[(off >> 6) & 3u];
    else if (off < 0x300u) *val = p0_tba[(off >> 6) & 3u];
    else if (off == 0x300u) *val = p0_pctl;
    else if (off == 0x340u) *val = p0_plat;
    else if (off == 0x3C0u) *val = p0_perror;
    else if (off == 0x400u) *val = p0_perrmask;
    return TRUE;
    }
if (pa >= TSUNAMI_CCHIP_BASE && pa < TSUNAMI_CCHIP_END) {
    uint32 off = (uint32) (pa - TSUNAMI_CCHIP_BASE);
    switch (off) {
        case 0x000u: *val = cchip_csc; break;
        case 0x040u: *val = cchip_mtr; break;
        case 0x080u: *val = cchip_misc; break;
        case 0x0C0u: *val = cchip_mpd; break;
        case 0x100u:
            if (MEMSIZE > 0) {
                t_uint64 sz = 16ULL * 1024ULL * 1024ULL;
                uint32 code = 1u;
                while (code < 8u && sz < MEMSIZE) { sz <<= 1; code++; }
                *val = (((t_uint64) code) << 12);
                }
            else *val = 0;
            break;
        case 0x140u: case 0x180u: case 0x1C0u:
            *val = cchip_aar[(off - 0x100u) >> 6]; break;
        case 0x200u: case 0x240u: *val = cchip_dim[(off - 0x200u) >> 6]; break;
        case 0x600u: case 0x640u: *val = cchip_dim[2u + ((off - 0x600u) >> 6)]; break;
        case 0x280u: case 0x2C0u: *val = cchip_drir & cchip_dim[(off - 0x280u) >> 6]; break;
        case 0x680u: case 0x6C0u: *val = cchip_drir & cchip_dim[2u + ((off - 0x680u) >> 6)]; break;
        case 0x300u: *val = cchip_drir; break;
        case 0x340u: *val = cchip_prben; break;
        case 0x380u: case 0x3C0u: *val = cchip_iic[(off - 0x380u) >> 6]; break;
        default: break;
        }
    return TRUE;
    }
if (pa >= TSUNAMI_DCHIP_BASE && pa < TSUNAMI_DCHIP_END) {
    uint32 off = (uint32) (pa - TSUNAMI_DCHIP_BASE);
    if (off == 0x800u) *val = dchip_dsc;
    else if (off == 0x840u) *val = dchip_str;
    else if (off == 0x880u) *val = dchip_drev;
    else if (off == 0x8C0u) *val = dchip_dsc2;
    return TRUE;
    }
if (pa >= TSUNAMI_PCI0_IACK_BASE && pa < TSUNAMI_PCI0_IACK_END) {
    *val = isa_pic_iack ();
    return TRUE;
    }
if (pa >= TSUNAMI_PCI0_IO_BASE && pa < TSUNAMI_PCI0_IO_END) {
    *val = pci_io_rd ((uint32) (pa - TSUNAMI_PCI0_IO_BASE), lnt);
    return TRUE;
    }
if (pa >= TSUNAMI_PCI0_CFG_BASE && pa < TSUNAMI_PCI0_CFG_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCI0_CFG_BASE);
    *val = pci_cfg_rd ((off >> 16) & 0xFFu, (off >> 11) & 0x1Fu, (off >> 8) & 7u, off & 0xFFu, lnt);
    return TRUE;
    }
if (pa >= TSUNAMI_PCHIP1_BASE && pa < TSUNAMI_PCHIP1_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCHIP1_BASE);
    if (off < 0x100u) *val = p1_wsba[(off >> 6) & 3u];
    else if (off < 0x200u) *val = p1_wsm[(off >> 6) & 3u];
    else if (off < 0x300u) *val = p1_tba[(off >> 6) & 3u];
    else if (off == 0x300u) *val = p1_pctl;
    else if (off == 0x340u) *val = p1_plat;
    else if (off == 0x3C0u) *val = p1_perror;
    else if (off == 0x400u) *val = p1_perrmask;
    return TRUE;
    }
if ((pa >= TSUNAMI_PCI1_MEM_BASE && pa < TSUNAMI_PCI1_MEM_END) ||
    (pa >= TSUNAMI_PCI1_IACK_BASE && pa < TSUNAMI_PCI1_IACK_END) ||
    (pa >= TSUNAMI_PCI1_IO_BASE && pa < TSUNAMI_PCI1_IO_END) ||
    (pa >= TSUNAMI_PCI1_CFG_BASE && pa < TSUNAMI_PCI1_CFG_END)) {
    *val = 0xFFFFFFFFu;
    return TRUE;
    }
return TRUE;
}

t_stat WriteIO (t_uint64 pa, t_uint64 val, uint32 lnt)
{
if (pa >= TSUNAMI_PCI0_MEM_BASE && pa < TSUNAMI_PCI0_MEM_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCI0_MEM_BASE);
    if (lnt == L_QUAD) {
        pci_mem_wr (off, (uint32) val, L_LONG);
        pci_mem_wr (off + 4u, (uint32) (val >> 32), L_LONG);
        }
    else
        pci_mem_wr (off, (uint32) val, lnt);
    return TRUE;
    }
if (pa >= TSUNAMI_PCHIP0_BASE && pa < TSUNAMI_PCHIP0_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCHIP0_BASE);
    if (off < 0x100u) p0_wsba[(off >> 6) & 3u] = val;
    else if (off < 0x200u) p0_wsm[(off >> 6) & 3u] = val;
    else if (off < 0x300u) p0_tba[(off >> 6) & 3u] = val;
    else if (off == 0x300u) p0_pctl = val;
    else if (off == 0x340u) p0_plat = val;
    else if (off == 0x3C0u) p0_perror &= ~val;
    else if (off == 0x400u) p0_perrmask = val;
    return TRUE;
    }
if (pa >= TSUNAMI_CCHIP_BASE && pa < TSUNAMI_CCHIP_END) {
    uint32 off = (uint32) (pa - TSUNAMI_CCHIP_BASE);
    switch (off) {
        case 0x000u: cchip_csc = val; break;
        case 0x040u: cchip_mtr = val; break;
        case 0x080u: cchip_misc = (cchip_misc & ~0x0FULL) | (val & 0x0FULL); break;
        case 0x0C0u: cchip_mpd = val; break;
        case 0x100u: case 0x140u: case 0x180u: case 0x1C0u:
            cchip_aar[(off - 0x100u) >> 6] = val; break;
        case 0x200u: case 0x240u:
            cchip_dim[(off - 0x200u) >> 6] = val;
            if (off == 0x200u) pyxis_int_mask = val;
            tsunami_eval_irq ();
            break;
        case 0x600u: case 0x640u:
            cchip_dim[2u + ((off - 0x600u) >> 6)] = val; tsunami_eval_irq (); break;
        case 0x340u: cchip_prben = val; break;
        default: break;
        }
    return TRUE;
    }
if (pa >= TSUNAMI_PCI0_IO_BASE && pa < TSUNAMI_PCI0_IO_END) {
    pci_io_wr ((uint32) (pa - TSUNAMI_PCI0_IO_BASE), (uint32) val, lnt);
    return TRUE;
    }
if (pa >= TSUNAMI_PCI0_CFG_BASE && pa < TSUNAMI_PCI0_CFG_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCI0_CFG_BASE);
    pci_cfg_wr ((off >> 16) & 0xFFu, (off >> 11) & 0x1Fu, (off >> 8) & 7u, off & 0xFFu, (uint32) val, lnt);
    return TRUE;
    }
if (pa >= TSUNAMI_PCHIP1_BASE && pa < TSUNAMI_PCHIP1_END) {
    uint32 off = (uint32) (pa - TSUNAMI_PCHIP1_BASE);
    if (off < 0x100u) p1_wsba[(off >> 6) & 3u] = val;
    else if (off < 0x200u) p1_wsm[(off >> 6) & 3u] = val;
    else if (off < 0x300u) p1_tba[(off >> 6) & 3u] = val;
    else if (off == 0x300u) p1_pctl = val;
    else if (off == 0x340u) p1_plat = val;
    else if (off == 0x3C0u) p1_perror &= ~val;
    else if (off == 0x400u) p1_perrmask = val;
    return TRUE;
    }
return TRUE;
}

/* ======================================================================
   5. SRM Console Callback Trap (0xF00000) for Clipper (ST_DEC_6600)
   ====================================================================== */

static t_uint64 srm_va_to_pa (t_uint64 va)
{
if ((va & 0xFFFFFC0000000000ULL) == 0xFFFFFC0000000000ULL)
    return va & 0x000000FFFFFFFFFFULL;
return va & PA_MASK;
}

t_bool srm_console_trap (t_uint64 pc_val)
{
uint32 ccb_op = (uint32) (R[16] & M32);
if ((pc_val & PA_MASK) != 0x0000000000F00000ULL) return FALSE;

if (ccb_op == 0x01u) {                                  /* CCB_GETC */
    int32 ch = sim_poll_kbd ();
    R[0] = (ch >= SCPE_KFLAG) ? (t_uint64) (ch & 0xFF) : 0x8000000000000000ULL;
    }
else if (ccb_op == 0x02u) {                             /* CCB_PUTS */
    t_uint64 va = R[18];
    uint32 len = (uint32) (R[19] & M32), k;
    for (k = 0; k < len; k++) sim_putchar ((int32) ReadPB (srm_va_to_pa (va + k)));
    R[0] = len;
    }
else if (ccb_op == 0x22u) {                             /* CCB_GET_ENV */
    uint32 env_id = (uint32) (R[17] & M32);
    t_uint64 va = R[18];
    uint32 maxlen = (uint32) (R[19] & M32), k;
    /* OS QUIRK (Clipper OpenVMS): HWRPB has HWRPB_N_CTB=1 (serial COM1 CTB[0]);
       returning "1" causes OpenVMS console init to index CTB[1] and HALT. */
    const char *val_str = (env_id == 0x0Fu) ? "0" : "";
    uint32 clen = (uint32) strlen (val_str);
    if (clen > maxlen) clen = maxlen;
    for (k = 0; k < clen; k++) WritePB (srm_va_to_pa (va + k), (uint8) val_str[k]);
    if (clen < maxlen) WritePB (srm_va_to_pa (va + clen), 0);
    R[0] = clen;
    }
else if (ccb_op == 0x10u) {                             /* CCB_OPEN */
    R[0] = 0;
    }
else if (ccb_op == 0x12u) {                             /* CCB_READ */
    uint32 bytes = (uint32) (R[18] & M32);
    t_uint64 buf_pa = srm_va_to_pa (R[19]);
    uint32 lbn = (uint32) (R[20] & M32);
    UNIT *u = &dka_units[0];
    if (u->flags & UNIT_ATT) {
        uint8 *tmp = (uint8 *) malloc (bytes);
        t_seccnt sects = (bytes + 511u) / 512u;
        t_seccnt done = 0;
        if (tmp && sim_disk_rdsect (u, lbn, tmp, &done, sects) == SCPE_OK) {
            uint32 k;
            for (k = 0; k < bytes; k++) WritePB (buf_pa + k, tmp[k]);
            R[0] = bytes;
            }
        else R[0] = 0x8000000000000000ULL;
        free (tmp);
        }
    else R[0] = 0x8000000000000000ULL;
    }
else {
    R[0] = 0;
    }
PC = R[26];
return TRUE;
}

#define CLIPPER_ROM_BYTES (2u * 1024u * 1024u)
static uint8 clipper_rom[CLIPPER_ROM_BYTES];

t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
t_uint64 off;
uint32 i;
if (pa < ROMBASE || pa >= (ROMBASE + ROMSIZE))
    return FALSE;
off = pa - ROMBASE;
if (off + lnt <= CLIPPER_ROM_BYTES) {
    for (i = 0; i < lnt; i++)
        clipper_rom[off + i] = (uint8) ((val >> (i * 8u)) & 0xFFu);
    }
return TRUE;
}

extern t_uint64 trans_c (t_uint64 va);

static t_uint64 ccb_va_to_pa (t_uint64 va)
{
t_uint64 pa, ptbr, pte1, pte2, pte3;
uint32 l1, l2, l3;

if (((va >> 41) & 0x7FFFFFULL) == 0x7FFFFEULL)
    return va & PA_MASK;
pa = trans_c (va);
if (pa != M64) return pa;

if (ev6_palbase == 0x28000ULL)
    ptbr = ReadPQ (0x29018ULL) & ~0x1FFFULL;
else {
    t_uint64 pcb_pa = R[23] & PA_MASK;
    if (pcb_pa != 0 && ADDR_IS_MEM (pcb_pa))
        ptbr = (ReadPQ (pcb_pa + 0x10ULL) << 13) & PA_MASK;
    else
        ptbr = 0x84000ULL;
    }

if (ptbr != 0 && ADDR_IS_MEM (ptbr)) {
    l1 = (uint32) ((va >> 33) & 0x3FFu);
    l2 = (uint32) ((va >> 23) & 0x3FFu);
    l3 = (uint32) ((va >> 13) & 0x3FFu);
    pte1 = ReadPQ (ptbr + (t_uint64) l1 * 8u);
    if (pte1 & 1ULL) {
        t_uint64 l2_pa = ((pte1 >> 32) << 13) & PA_MASK;
        if (ADDR_IS_MEM (l2_pa)) {
            pte2 = ReadPQ (l2_pa + (t_uint64) l2 * 8u);
            if (pte2 & 1ULL) {
                t_uint64 l3_pa = ((pte2 >> 32) << 13) & PA_MASK;
                if (ADDR_IS_MEM (l3_pa)) {
                    pte3 = ReadPQ (l3_pa + (t_uint64) l3 * 8u);
                    if (pte3 & 1ULL)
                        return (((pte3 >> 32) << 13) | (va & 0x1FFFULL)) & PA_MASK;
                    }
                }
            }
        }
    }
return srm_va_to_pa (va);
}

t_bool srm_try_ccb (void)
{
uint32 ccb_op;
if (R[25] != 0x43434200ULL) return FALSE;
ccb_op = (uint32) (R[16] & M32);

if (ccb_op == 0x01u) {                                  /* CCB_GETC */
    if (uart[0].lsr & 1u) {
        R[0] = (t_uint64) uart_rd (0u, 0u);
        }
    else {
        int32 ch = sim_poll_kbd ();
        R[0] = (ch >= SCPE_KFLAG) ? (t_uint64) (ch & 0xFF) : 0x8000000000000000ULL;
        }
    }
else if (ccb_op == 0x02u) {                             /* CCB_PUTS */
    t_uint64 va = R[18];
    uint32 len = (uint32) (R[19] & M32), k;
    for (k = 0; k < len; k++) uart_wr (0u, 0u, (uint8) ReadPB (ccb_va_to_pa (va + k)));
    R[0] = len;
    }
else if (ccb_op == 0x22u) {                             /* CCB_GET_ENV */
    uint32 env_id = (uint32) (R[17] & M32);
    t_uint64 va = R[18];
    uint32 maxlen = (uint32) (R[19] & M32), k;
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    char booted_dev[64];
    char srm_dev[16];
    char boot_flags[32];
    const char *val_str = NULL;
    if (env_id == 0x01u) val_str = "B";
    else if (env_id == 0x02u || env_id == 0x03u) {
        snprintf (srm_dev, sizeof (srm_dev), "DKA%u", boot_tid);
        val_str = srm_dev;
        }
    else if (env_id == 0x04u) {
        snprintf (booted_dev, sizeof (booted_dev), "SCSI 0 2 0 %u %u 0 0", boot_tid, boot_tid * 100u);
        val_str = booted_dev;
        }
    else if (env_id == 0x05u || env_id == 0x06u) val_str = "";
    else if (env_id == 0x07u || env_id == 0x08u) {
        char cmdline[64];
        uint32 i;
        boot_flags[0] = '\0';
        for (i = 0; i < 63u; i++) {
            cmdline[i] = (char) ReadPB (0x70000ULL + i);
            if (cmdline[i] == '\0') break;
            }
        cmdline[i] = '\0';
        for (i = 0; cmdline[i] != '\0'; i++) {
            if (cmdline[i] == '-' && (cmdline[i + 1u] == 'f' || cmdline[i + 1u] == 'F') &&
                (cmdline[i + 2u] == 'l' || cmdline[i + 2u] == 'L') &&
                (cmdline[i + 3u] == ' ' || cmdline[i + 3u] == '\t')) {
                uint32 j = i + 3u, fk = 0;
                while (cmdline[j] == ' ' || cmdline[j] == '\t') j++;
                while (cmdline[j] != '\0' && cmdline[j] != ' ' && cmdline[j] != '\t' &&
                       fk + 1u < sizeof (boot_flags))
                    boot_flags[fk++] = cmdline[j++];
                boot_flags[fk] = '\0';
                break;
                }
            }
        val_str = boot_flags;
        }
    else if (env_id == 0x09u) val_str = "ON";
    /* OS QUIRK (Clipper OpenVMS): HWRPB has HWRPB_N_CTB=1 (serial COM1 CTB[0]);
       returning "1" causes OpenVMS console init to index CTB[1] and HALT. */
    else if (env_id == 0x0Fu) val_str = "0";
    else if (env_id == 0x12u) val_str = "serial";
    if (val_str == NULL) {
        R[0] = 0x8000000000000000ULL;
        return TRUE;
        }
    {
        uint32 clen = (uint32) strlen (val_str);
        if (clen > maxlen) clen = maxlen;
        for (k = 0; k < clen; k++) WritePB (ccb_va_to_pa (va + k), (uint8) val_str[k]);
        if (clen < maxlen) WritePB (ccb_va_to_pa (va + clen), 0);
        R[0] = clen;
    }
    }
else if (ccb_op == 0x10u) {                             /* CCB_OPEN */
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    R[0] = (t_uint64) (boot_tid + 1u);
    }
else if (ccb_op == 0x04u) {                             /* CCB_SET_TERM_INT */
    uint32 mask = (uint32) (R[18] & M32);
    uint32 tx_mode = mask & 3u;
    uint32 rx_mode = (mask >> 8) & 3u;
    uint8 ier = uart[0].ier;
    if (tx_mode == 0u) ier &= (uint8) ~0x02u;
    else if (tx_mode != 3u) ier |= 0x02u;
    if (rx_mode == 0u) ier &= (uint8) ~0x01u;
    else if (rx_mode != 3u) ier |= 0x01u;
    uart_wr (0u, 1u, ier);
    if (ier != 0u) {
        pic_imr[0] &= (uint8) ~0x10u;                   /* Unmask ISA IRQ 4 (COM1) */
        cchip_dim[0] |= (1ULL << 55);                   /* Unmask Tsunami ISA cascade */
        }
    else {
        pic_imr[0] |= 0x10u;                            /* Mask ISA IRQ 4 (COM1) */
        }
    isa_eval_pic ();
    R[0] = 0;
    }
else if (ccb_op == 0x11u || ccb_op == 0x03u || ccb_op == 0x05u ||
         ccb_op == 0x21u || ccb_op == 0x23u) {
    R[0] = 0;
    }
else if (ccb_op == 0x13u) {                             /* CCB_READ */
    uint32 bytes = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    uint32 tid = (R[17] >= 1u && R[17] <= 8u) ? (uint32) (R[17] - 1u) : boot_tid;
    UNIT *u = &dka_units[tid];
    if (u->flags & UNIT_ATT) {
        uint8 *tmp = (uint8 *) malloc (bytes);
        uint32 rd = 0;
        if (tmp && alpha_disk_read_bytes (u, (t_offset) lbn * 512u, tmp, bytes, &rd) == SCPE_OK) {
            uint32 k;
            for (k = 0; k < bytes; k++) WritePB (ccb_va_to_pa (buf_va + k), tmp[k]);
            R[0] = bytes;
            }
        else R[0] = 0x8000000000000000ULL;
        free (tmp);
        }
    else R[0] = 0x8000000000000000ULL;
    }
else if (ccb_op == 0x14u) {                             /* CCB_WRITE */
    uint32 bytes = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    uint32 tid = (R[17] >= 1u && R[17] <= 8u) ? (uint32) (R[17] - 1u) : boot_tid;
    UNIT *u = &dka_units[tid];
    if ((u->flags & UNIT_ATT) && !(u->flags & UNIT_RO)) {
        uint8 *tmp = (uint8 *) malloc (bytes);
        uint32 wr = 0;
        if (tmp) {
            uint32 k;
            for (k = 0; k < bytes; k++) tmp[k] = ReadPB (ccb_va_to_pa (buf_va + k));
            if (alpha_disk_write_bytes (u, (t_offset) lbn * 512u, tmp, bytes, &wr) == SCPE_OK)
                R[0] = bytes;
            else
                R[0] = 0x8000000000000000ULL;
            free (tmp);
            }
        else R[0] = 0x8000000000000000ULL;
        }
    else R[0] = 0x8000000000000000ULL;
    }
else {
    R[0] = 0;
    }
return TRUE;
}
