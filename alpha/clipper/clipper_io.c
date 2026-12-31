/* clipper_io.c: AlphaServer ES40/DS20/DP264 (Clipper) 21272 Tsunami/Typhoon I/O

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [TSUNAMI] 21272 Core Logic Chipset Technical Reference Manual (DS-0025A-TE).
   - [CLIPPER] AlphaServer ES40 / DS20 / DP264 System Architecture.
   - [QLA1020] QLogic ISP1020 Firmware Interface & Hardware Reference.
*/

#include "alpha_defs.h"
#include "alpha_sleep.h"
#include "alpha_hostfs.h"
#include "alpha_sys_defs.h"
#include "alpha_isp1020.h"
#include "alpha_mser.h"
#include "alpha_isa.h"
#include "alpha_cia.h"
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
extern t_bool alpha_vga_console_graphics (void);
extern void alpha_vga_set_console_graphics (t_bool en);
extern t_bool alpha_vga_enabled (void);

extern uint32 fdc_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void fdc_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 dma8237_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void dma8237_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 sb_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void sb_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 kbd_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void kbd_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern void kbd_ccb_set_int (t_bool aux, t_bool rx_en);
extern void kbd_ccb_putc (t_bool aux, uint8 b);
extern t_bool kbd_ccb_getc (t_bool aux, uint8 *out, t_bool *more);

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

/* OS QUIRK (Linux clipper_map_irq): PCI0 slots 1..6 map to IRQs 24..47
   (DRIR bits 8..31); slot 10 fell outside 1..6 leaving dev->irq=0 (-ENOSPC
   in 8250_pci). Default MSER to unused PCI0 slot 1 (default SRM/BSD DRIR bit 22;
   Linux programs cfg[0x3C]=24 -> DRIR bit 8 via pyxis_resolve_pci_irq).
   Dynamic slot relocation (FB-025) supports SET MSER SLOT=0:<dev>. */
uint32 clipper_pci_route_drir (uint32 bus, uint32 slot, uint32 pin)
{
uint32 p = (pin >= 1u && pin <= 4u) ? (pin - 1u) : 0u;
if (bus == 0u) {
    if (slot == 1u) return 22u;
    if (slot >= 2u && slot <= 6u) return ((slot - 1u) * 4u) + p;
    if (slot >= 8u && slot <= 14u) return 24u + ((slot - 8u) * 4u) + p;
    return 24u + ((slot & 6u) * 4u) + p;
    }
return 36u + ((slot & 3u) * 4u) + p;
}

static uint32 clipper_mser_asserted = 64u;
static void clipper_mser_irq_cb (t_bool asserted)
{
uint32 mb = 0u, md = 1u;
uint8 cfg3c;
alpha_mser_get_slot (&mb, &md);
cfg3c = (uint8) (alpha_mser_cfg_rd (0x3Cu, L_BYTE) & 0xFFu);
pyxis_set_pci_irq (cfg3c, clipper_pci_route_drir (mb, md, 1u), &clipper_mser_asserted, asserted);
}

static t_bool clipper_mser_slot_valid (uint32 bus, uint32 dev)
{
uint32 sb = 0u, sd = 0u;
if (bus != 0u || dev == 0u || dev >= 32u)
    return FALSE;
if (dev >= 2u && dev <= 7u)                             /* ISP, TU, VGA, KZ, IDE, ISA */
    return FALSE;
if (sym_is_enabled ()) {
    sym_get_slot (&sb, &sd);
    if (bus == sb && dev == sd)
        return FALSE;
    }
return TRUE;
}

static void clipper_mser_slot_changed (uint32 bus, uint32 dev)
{
uint32 irq_bit = clipper_pci_route_drir (bus, dev, 1u);
if (clipper_mser_asserted < 64u) {
    cchip_drir &= ~(1ULL << clipper_mser_asserted);
    clipper_mser_asserted = 64u;
    tsunami_eval_irq ();
    }
alpha_mser_init_pci (0x8800u, 0x8820u, (uint8) irq_bit);
}

static t_stat tsunami_reset (DEVICE *dptr)
{
uint32 mb = 0u, md = 1u;
(void) dptr;
alpha_mser_set_irq_cb (clipper_mser_irq_cb);
alpha_mser_set_slot_validator (clipper_mser_slot_valid);
alpha_mser_set_slot_changed_cb (clipper_mser_slot_changed);
alpha_mser_get_slot (&mb, &md);
if (mb == 0u && md == 0u) {
    mb = 0u; md = 1u;
    alpha_mser_set_slot_default (mb, md);
    }
alpha_mser_init_pci (0x8800u, 0x8820u, (uint8) clipper_pci_route_drir (mb, md, 1u));
clipper_mser_asserted = 64u;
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
#define TSUNAMI_DBG_CCB 0x0002u
#define TSUNAMI_DBG_PCI 0x0004u
static DEBTAB tsunami_deb[] = {
    { "ISP", TSUNAMI_DBG_ISP, "ISP1020 & Pchip0 DMA" },
    { "CCB", TSUNAMI_DBG_CCB, "SRM Console Callback interceptions" },
    { "PCI", TSUNAMI_DBG_PCI, "Unclaimed PCI/IO reads and writes" },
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

/* OS QUIRK (Linux clipper_map_irq): Linux writes 16 + DRIR_bit (24..47 for PCI0
   slots 1..6) into PCI cfg[0x3C], whereas SRM/BSD/Tru64/OpenVMS use direct DRIR
   bits (4, 8, 12, 16, 20 < 24). Never test (cchip_dim[0] & (1 << cfg3c)) for
   cfg3c >= 24, or slot 2 (ISP1020, Linux cfg3c=28) collides with slot 6's DRIR
   bit 28 (CMD646 IDE IRQ #44) when qla1280 re-probes after missing firmware. */
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit)
{
if (cfg3c == default_bit && default_bit < 64u) return default_bit;
if (cfg3c >= 24u && cfg3c < 64u) return (uint32) cfg3c - 16u;
if (cfg3c > 0u && cfg3c < 24u) return (uint32) cfg3c;
return default_bit;
}

/* Shared PCI config byte-write helper lives in alpha_cia.c */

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

/* Page-chunked 8 KB PCI DMA read/write (shared alpha_cia.c) */
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len)
{
return alpha_dma_rd_pages (cia_dma_trans, pci_addr, buf, len, &tsunami_dev, TSUNAMI_DBG_ISP);
}

t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len)
{
return alpha_dma_wr_pages (cia_dma_trans, pci_addr, buf, len, &tsunami_dev, TSUNAMI_DBG_ISP);
}

/* ======================================================================
   2. Cypress 82C693 PCI-ISA Bridge, 8259A PICs, 8254 PIT, RTC, UARTs
   ====================================================================== */

static uint8 sio_cfg[256];
static uint8 lpt_ctrl = 0x0Cu;

static void clipper_pic_out_irq (t_bool active)
{
if (active) cchip_drir |= (1ULL << 55);
else cchip_drir &= ~(1ULL << 55);
tsunami_eval_irq ();
}

static ALPHA_PIC_CTX clipper_pic = { { { 0 }, { 0 } }, { 0, 0 }, clipper_pic_out_irq };

static void isa_eval_pic (void) { alpha_pic_eval_irq (&clipper_pic); }
void isa_set_irq_ext (uint32 irq, t_bool active) { alpha_pic_set_irq (&clipper_pic, irq, active); }
static uint32 isa_pic_iack (void) { return (uint32) alpha_pic_iack_irq (&clipper_pic); }

static t_stat isa_reset (DEVICE *dptr)
{
(void) dptr;
memset (sio_cfg, 0, sizeof (sio_cfg));
sio_cfg[0x00] = 0x80u; sio_cfg[0x01] = 0x10u;           /* Contaq/Cypress 82C693 */
sio_cfg[0x02] = 0x93u; sio_cfg[0x03] = 0xC6u;
sio_cfg[0x04] = 0x07u;
sio_cfg[0x0A] = 0x01u; sio_cfg[0x0B] = 0x06u;           /* PCI-ISA Bridge */
alpha_pic_reset (&clipper_pic);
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

static uint8 rtc_to_fmt (int v) { return alpha_rtc_enc (v, (rtc_ram[0x0B] & 0x04u) != 0); }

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
static ALPHA_PIT_CTX clipper_pit = { { { 0 }, { 0 }, { 0 } }, 0, 0x0Cu };
#define pit_port_b (clipper_pit.port61)

static uint8 pit_rd (uint32 port) { return alpha_pit_rd (&clipper_pit, port); }
static void pit_wr (uint32 port, uint8 val) { alpha_pit_wr (&clipper_pit, port, val); }

/* COM1 & COM2 16550A UARTs */
static t_stat com_tx_svc (UNIT *uptr);
static t_stat tti_svc (UNIT *uptr);
static UNIT tti_units[3] = {
    { UDATA (&tti_svc, UNIT_IDLE, 0), 5000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 }
    };

static ALPHA_UART_CTX clipper_uart = { { { { 0 } }, { { 0 } } }, &tti_units[1], isa_set_irq_ext, NULL };
#define uart (clipper_uart.ch)

static uint8 uart_rd (uint32 idx, uint32 off) { return alpha_uart_rd (&clipper_uart, idx, off); }
static void uart_wr (uint32 idx, uint32 off, uint8 val) { alpha_uart_wr (&clipper_uart, idx, off, val); }

static t_stat com_tx_svc (UNIT *uptr)
{
return alpha_uart_tx_svc (&clipper_uart, (uint32) (uptr - &tti_units[1]));
}

static t_stat tti_svc (UNIT *uptr)
{
static uint32 tti_last_active_ms = 0u;
static t_bool tti_sleeping = FALSE;
t_bool got_rx = FALSE;
int burst = 0;
t_stat stop_st = SCPE_OK;
while (burst++ < 16) {
    int32 c = sim_poll_kbd ();
    if (c < SCPE_KFLAG) {
        if (c != SCPE_OK)
            stop_st = c;
        break;
        }
    got_rx = TRUE;
    alpha_uart_rx_push (&clipper_uart, 0u, (uint8) (c & 0x7F));
    }
if (alpha_periph_sleep_enabled ()) {
    uint32 now = sim_os_msec ();
    t_bool active;
    if (got_rx || tti_last_active_ms == 0u)
        tti_last_active_ms = now;
    active = ((uint32) (now - tti_last_active_ms) < ALPHA_SLEEP_SER_ACTIVE_MS);
    if (active) {
        if (tti_sleeping) {
            tti_sleeping = FALSE;
            ALPHA_SLEEP_TRACE ("TTI idle -> active (%uus)", ALPHA_SLEEP_SER_ACTIVE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_ACTIVE_US);
        }
    else {
        if (!tti_sleeping) {
            tti_sleeping = TRUE;
            ALPHA_SLEEP_TRACE ("TTI active -> idle (%uus)", ALPHA_SLEEP_SER_IDLE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_IDLE_US);
        }
    }
else if (sim_clock_coschedule_tmr (uptr, TMR_CLK, 20) != SCPE_OK)
    sim_activate (uptr, 5000);
return stop_st;
}

static t_stat tti_reset (DEVICE *dptr)
{
(void) dptr;
alpha_uart_reset (&clipper_uart);
if (alpha_periph_sleep_enabled ())
    sim_activate_after (dptr->units, ALPHA_SLEEP_SER_ACTIVE_US);
else if (sim_clock_coschedule_tmr (dptr->units, TMR_CLK, 20) != SCPE_OK)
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

static UNIT dka_units[8] = {
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) }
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
uptr->capac = 0;
r = alpha_disk_attach (uptr, cptr, 512u);
return r;
}
static t_stat dka_detach (UNIT *uptr)
{
int uidx = (int) (uptr - dka_units);
if (uidx >= 0 && uidx < 8)
    dka_blk_sz[uidx] = 0;
uptr->capac = 0;
return alpha_disk_detach (uptr);
}
static void clipper_isp_reset_all (void);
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
clipper_isp_reset_all ();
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
    { MTAB_XTD | MTAB_VUN | MTAB_VALR, 0, "MODEL", "MODEL=<preset>", &alpha_disk_set_model, &alpha_disk_show_model, NULL, "Display/set DEC storage identity preset" },
    { MTAB_XTD | MTAB_VUN, 0, "FORMAT", "FORMAT", &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Display/set disk format (AUTO/SIMH/RAW/VHD/GZIP)" },
    { 0 }
    };
DEVICE dka_dev = {
    "DKA", dka_units, NULL, dka_mod, 8, 16, 31, 1, 16, 8,
    NULL, NULL, &dka_reset, NULL, &dka_attach, &dka_detach,
    NULL, DEV_DISK, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

static t_bool clipper_isp_ext_scsi (const uint8 *iocb, uint32 handle, uint8 tid, uint8 lun,
                                    const uint8 *cdb, alpha_isp_dma_fn dma_fn,
                                    alpha_isp_status_fn st_fn, uint8 *sense_buf)
{
if (tid == 6u) {
    tz_exec_scsi (iocb, handle, lun, cdb, dma_fn, st_fn, sense_buf);
    return TRUE;
    }
if (tid == 5u && hsz_is_enabled ()) {
    hsz_exec_scsi (iocb, handle, lun, cdb, dma_fn, st_fn, sense_buf);
    return TRUE;
    }
return FALSE;
}

static ALPHA_ISP_CTX clipper_isp = {
    isp_cfg,
    dka_units,
    dka_blk_sz,
    4u,
    (1u << 4),
    NULL,
    8u,
    "CLIPPER0",
    &tsunami_dev,
    TSUNAMI_DBG_ISP,
    { cia_dma_rd, cia_dma_wr, pyxis_set_pci_irq, clipper_isp_ext_scsi }
};

static void clipper_isp_reset_all (void) { alpha_isp_reset (&clipper_isp); }
static void isp_eval_irq (void) { alpha_isp_eval_irq (&clipper_isp); }
static uint32 isp_bar0 (void) { return alpha_isp_bar0 (&clipper_isp); }
static uint32 isp_bar1 (void) { return alpha_isp_bar1 (&clipper_isp); }
static uint32 isp_reg_rd (uint32 off, uint32 lnt) { return alpha_isp_reg_rd (&clipper_isp, off, lnt); }
static void isp_reg_wr (uint32 off, uint32 val, uint32 lnt) { alpha_isp_reg_wr (&clipper_isp, off, val, lnt); }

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
if (alpha_mser_is_enabled ()) {
    uint32 mb = 0u, md = 1u;
    alpha_mser_get_slot (&mb, &md);
    if (bus == mb && slot == md && func == 0)
        return alpha_mser_cfg_rd (reg, lnt);
    }
v = tu_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
v = ide_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
v = vga_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
v = kz_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
v = sym_pci_cfg_rd (bus, slot, func, reg, lnt, &hit); if (hit) return v;
return 0xFFFFFFFFu;
}

uint32 clipper_pci_cfg_probe (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt)
{
return pci_cfg_rd (bus, slot, func, reg, lnt);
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
if (alpha_mser_is_enabled ()) {
    uint32 mb = 0u, md = 1u;
    alpha_mser_get_slot (&mb, &md);
    if (bus == mb && slot == md && func == 0) {
        alpha_mser_cfg_wr (reg, val, lnt);
        return;
        }
    }
tu_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit); if (hit) return;
ide_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit); if (hit) return;
vga_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit); if (hit) return;
kz_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit); if (hit) return;
sym_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit);
}

static uint32 pci_io_rd (uint32 port, uint32 lnt)
{
uint32 p = port & 0xFFFFu;
t_bool hit = FALSE;
uint32 tv;
if (p == 0x0020u || p == 0x0021u || p == 0x00A0u || p == 0x00A1u) {
    uint32 c = (p >= 0xA0u) ? 1u : 0u;
    return alpha_pic_rd (&clipper_pic, c, p & 1u);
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
if (p == 0x0061u) return alpha_pit_port61_rd (&clipper_pit);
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
tv = alpha_mser_io_rd (p, lnt, &hit); if (hit) return tv;
tv = sym_pci_io_rd (p, lnt, &hit); if (hit) return tv;
sim_debug (TSUNAMI_DBG_PCI, &tsunami_dev, "unclaimed pci0_io_rd port=0x%04X lnt=%u pc=0x%llX\n",
           p, lnt, (unsigned long long) PC);
return 0xFFFFFFFFu;
}

static void pci_io_wr (uint32 port, uint32 val, uint32 lnt)
{
uint32 p = port & 0xFFFFu;
uint8 b = (uint8) (val & 0xFFu);
t_bool hit = FALSE;
if (p == 0x0020u || p == 0x0021u || p == 0x00A0u || p == 0x00A1u) {
    uint32 c = (p >= 0xA0u) ? 1u : 0u;
    alpha_pic_wr (&clipper_pic, c, p & 1u, b);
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
if (p == 0x0061u) { alpha_pit_port61_wr (&clipper_pit, b); return; }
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
vga_pci_io_wr (p, val, lnt, &hit); if (hit) return;
alpha_mser_io_wr (p, val, lnt, &hit); if (hit) return;
sym_pci_io_wr (p, val, lnt, &hit);
if (!hit)
    sim_debug (TSUNAMI_DBG_PCI, &tsunami_dev, "unclaimed pci0_io_wr port=0x%04X val=0x%08X lnt=%u pc=0x%llX\n",
               p, val, lnt, (unsigned long long) PC);
}

static uint32 pci_mem_rd (uint32 addr, uint32 lnt)
{
t_bool hit = FALSE;
uint32 tv;
if ((isp_cfg[0x04] & 2u) && ((addr & ~0xFFFu) == isp_bar1 ())) return isp_reg_rd (addr & 0xFFu, lnt);
tv = tu_pci_mem_rd (addr, lnt, &hit); if (hit) return tv;
tv = kz_pci_mem_rd (addr, lnt, &hit); if (hit) return tv;
tv = vga_pci_mem_rd (addr, lnt, &hit); if (hit) return tv;
tv = sym_pci_mem_rd (addr, lnt, &hit); if (hit) return tv;
sim_debug (TSUNAMI_DBG_PCI, &tsunami_dev, "unclaimed pci0_mem_rd addr=0x%08X lnt=%u pc=0x%llX\n",
           addr, lnt, (unsigned long long) PC);
return 0xFFFFFFFFu;
}

static void pci_mem_wr (uint32 addr, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
if ((isp_cfg[0x04] & 2u) && ((addr & ~0xFFFu) == isp_bar1 ())) { isp_reg_wr (addr & 0xFFu, val, lnt); return; }
tu_pci_mem_wr (addr, val, lnt, &hit); if (hit) return;
kz_pci_mem_wr (addr, val, lnt, &hit); if (hit) return;
vga_pci_mem_wr (addr, val, lnt, &hit); if (hit) return;
sym_pci_mem_wr (addr, val, lnt, &hit);
if (!hit)
    sim_debug (TSUNAMI_DBG_PCI, &tsunami_dev, "unclaimed pci0_mem_wr addr=0x%08X val=0x%08X lnt=%u pc=0x%llX\n",
               addr, val, lnt, (unsigned long long) PC);
}

#define CLIPPER_ROM_BYTES (2u * 1024u * 1024u)
static uint8 clipper_rom[CLIPPER_ROM_BYTES];

t_stat ReadIO (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
*val = 0;
if (alpha_hostfs_read (pa, val, lnt))
    return TRUE;
/* [EV6HRM] §3.5.3 / [TSUNAMI] §2.1: 43-bit EV6 SPE[1] and Tru64 user-space
   mmap() PFNs sign-extend PA[40]=1 across PA[43:41] (0xF00...), whereas
   canonical 44-bit Tsunami I/O uses PA[43:40]=0x8 (0x800...). The 21272 Cchip
   ignores PA[42:40] in I/O space; normalize so both decode identically. */
if (pa & 0x0000080000000000ULL)
    pa &= ~0x0000070000000000ULL;
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE)) {
    uint32 nbytes = 1u << (lnt & 3u), i;
    t_uint64 off = pa - ROMBASE, v = 0;
    for (i = 0; i < nbytes && (off + i) < CLIPPER_ROM_BYTES; i++)
        v |= ((t_uint64) clipper_rom[off + i]) << (i * 8u);
    *val = v;
    return TRUE;
    }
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
    if ((pa >= TSUNAMI_PCI1_MEM_BASE && pa < TSUNAMI_PCI1_MEM_END) ||
        (pa >= TSUNAMI_PCI1_IO_BASE && pa < TSUNAMI_PCI1_IO_END))
        sim_debug (TSUNAMI_DBG_PCI, &tsunami_dev, "unclaimed pci1_rd pa=0x%llX lnt=%u pc=0x%llX\n",
                   (unsigned long long) pa, lnt, (unsigned long long) PC);
    *val = 0xFFFFFFFFu;
    return TRUE;
    }
sim_debug (TSUNAMI_DBG_PCI, &tsunami_dev, "unclaimed ReadIO pa=0x%llX lnt=%u pc=0x%llX\n",
           (unsigned long long) pa, lnt, (unsigned long long) PC);
return TRUE;
}

t_stat WriteIO (t_uint64 pa, t_uint64 val, uint32 lnt)
{
if (alpha_hostfs_write (pa, val, lnt))
    return TRUE;
/* [EV6HRM] §3.5.3 / [TSUNAMI] §2.1: normalize EV6 I/O PA[42:40] (0xF00.. -> 0x800..). */
if (pa & 0x0000080000000000ULL)
    pa &= ~0x0000070000000000ULL;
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
sim_debug (TSUNAMI_DBG_PCI, &tsunami_dev, "unclaimed WriteIO pa=0x%llX val=0x%llX lnt=%u pc=0x%llX\n",
           (unsigned long long) pa, (unsigned long long) val, lnt, (unsigned long long) PC);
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

if (ccb_op != 0x01u && ccb_op != 0x02u)
    sim_debug (TSUNAMI_DBG_CCB, &tsunami_dev,
               "ccb op=0x%X r17=0x%llX r18=0x%llX r19=0x%llX r20=0x%llX r23=0x%llX pc=0x%llX\n",
               ccb_op, (unsigned long long) R[17], (unsigned long long) R[18],
               (unsigned long long) R[19], (unsigned long long) R[20],
               (unsigned long long) R[23], (unsigned long long) PC);
if (ccb_op == 0x01u) {                                  /* CCB_GETC */
    int32 ch = sim_poll_kbd ();
    if (ch >= SCPE_KFLAG) {
        R[0] = (t_uint64) (ch & 0xFF);
        alpha_smp_note_uart_activity ();
        }
    else {
        R[0] = 0x8000000000000000ULL;
        alpha_smp_note_uart_poll (1u);
        alpha_smp_check_idle_park ();
        }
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
        if (bytes == 0u || bytes > (16u * 1024u * 1024u)) {
            R[0] = 0x8000000000000000ULL;
            }
        else {
            t_seccnt sects = (bytes + 511u) / 512u;
            uint8 *tmp = (uint8 *) calloc ((size_t) sects, 512u);
            t_seccnt done = 0;
            if (tmp && sim_disk_rdsect (u, lbn, tmp, &done, sects) == SCPE_OK) {
                uint32 k;
                for (k = 0; k < bytes; k++) WritePB (buf_pa + k, tmp[k]);
                R[0] = bytes;
                }
            else R[0] = 0x8000000000000000ULL;
            free (tmp);
            }
        }
    else R[0] = 0x8000000000000000ULL;
    }
else {
    R[0] = 0;
    }
PC = R[26];
return TRUE;
}

t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
t_uint64 off;
uint32 i, nbytes = 1u << (lnt & 3u);
if (pa < ROMBASE || pa >= (ROMBASE + ROMSIZE))
    return FALSE;
off = pa - ROMBASE;
if (off + nbytes <= CLIPPER_ROM_BYTES) {
    for (i = 0; i < nbytes; i++)
        clipper_rom[off + i] = (uint8) ((val >> (i * 8u)) & 0xFFu);
    }
return TRUE;
}

extern t_uint64 trans_c (t_uint64 va);

static t_uint64 ccb_va_to_pa (t_uint64 va)
{
t_uint64 pa, ptbr, pte1, pte2, pte3;
uint32 l1, l2, l3;

/* EV6 PA_MASK is 44 bits (0x00000FFFFFFFFFFFULL), so masking a KSEG VA
 * (0xFFFFFC00_00000000..0xFFFFFDFF_FFFFFFFF) with PA_MASK leaves bits 42..43
 * (0xC) set and drops CCB_READ/WRITE DMA buffers out of memory (breaking Tru64
 * early kds /etc/gen_databases & disklabel reads). Mask to the 40-bit RAM PA. */
if (((va >> 41) & 0x7FFFFFULL) == 0x7FFFFEULL)
    return va & 0x000000FFFFFFFFFFULL;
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

if (ccb_op != 0x01u && ccb_op != 0x02u)
    sim_debug (TSUNAMI_DBG_CCB, &tsunami_dev,
               "ccb op=0x%X r17=0x%llX r18=0x%llX r19=0x%llX r20=0x%llX r23=0x%llX pc=0x%llX\n",
               ccb_op, (unsigned long long) R[17], (unsigned long long) R[18],
               (unsigned long long) R[19], (unsigned long long) R[20],
               (unsigned long long) R[23], (unsigned long long) PC);
if (ccb_op == 0x01u) {                                  /* CCB_GETC */
    uint32 unit = (uint32) (R[17] & M32);
    if (unit == 2u || unit == 3u) {
        uint8 b = 0;
        t_bool more = FALSE;
        if (kbd_ccb_getc (unit == 3u, &b, &more)) {
            R[0] = (t_uint64) b | (((t_uint64) unit) << 32) | (more ? 0x2000000000000000ULL : 0ULL);
            alpha_smp_note_uart_activity ();
            }
        else {
            R[0] = 0x8000000000000000ULL;
            }
        }
    else if (uart[0].lsr & 1u) {
        R[0] = (t_uint64) uart_rd (0u, 0u);
        alpha_smp_note_uart_activity ();
        }
    else {
        int32 ch = sim_poll_kbd ();
        if (ch >= SCPE_KFLAG) {
            R[0] = (t_uint64) (ch & 0xFF);
            alpha_smp_note_uart_activity ();
            }
        else {
            R[0] = 0x8000000000000000ULL;
            alpha_smp_note_uart_poll (1u);
            alpha_smp_check_idle_park ();
            }
        }
    }
else if (ccb_op == 0x02u) {                             /* CCB_PUTS */
    uint32 unit = (uint32) (R[17] & M32);
    t_uint64 va = R[18];
    uint32 len = (uint32) (R[19] & M32), k;
    if (unit == 2u || unit == 3u) {
        for (k = 0; k < len; k++)
            kbd_ccb_putc (unit == 3u, (uint8) ReadPB (ccb_va_to_pa (va + k)));
        }
    else {
        for (k = 0; k < len; k++) uart_wr (0u, 0u, (uint8) ReadPB (ccb_va_to_pa (va + k)));
        }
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
    else if (env_id == 0x05u || env_id == 0x06u) {
        static char boot_file[64];
        char cmdline[128];
        uint32 i;
        boot_file[0] = '\0';
        for (i = 0; i < sizeof (cmdline) - 1u; i++) {
            cmdline[i] = (char) ReadPB (0x70000ULL + i);
            if (cmdline[i] == '\0') break;
            }
        cmdline[i] = '\0';
        for (i = 0; cmdline[i] != '\0'; i++) {
            if (cmdline[i] == '-' && (cmdline[i + 1u] == 'f' || cmdline[i + 1u] == 'F') &&
                (cmdline[i + 2u] == 'i' || cmdline[i + 2u] == 'I') &&
                (cmdline[i + 3u] == ' ' || cmdline[i + 3u] == '\t')) {
                uint32 j = i + 3u, fk = 0;
                while (cmdline[j] == ' ' || cmdline[j] == '\t') j++;
                while (cmdline[j] != '\0' && cmdline[j] != ' ' && cmdline[j] != '\t' &&
                       fk + 1u < sizeof (boot_file))
                    boot_file[fk++] = cmdline[j++];
                boot_file[fk] = '\0';
                break;
                }
            }
        val_str = boot_file;
        }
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
    /* OS QUIRK (Clipper OpenVMS): HWRPB has HWRPB_N_CTB=1 (CTB[0]);
       returning "1" causes OpenVMS console init to index CTB[1] and HALT. */
    else if (env_id == 0x0Fu) val_str = "0";
    else if (env_id == 0x12u) {
        t_bool gfx = alpha_vga_console_graphics () || (ReadPQ (0x80438ULL) == 3ULL);
        val_str = gfx ? "graphics" : "serial";
        }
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
    uint32 unit = (uint32) (R[17] & M32);
    uint32 mask = (uint32) (R[18] & M32);
    uint32 tx_mode = mask & 3u;
    uint32 rx_mode = (mask >> 8) & 3u;
    if (unit == 2u) {                                   /* OPA2: PS/2 Keyboard (IRQ 1) */
        if (rx_mode != 3u) {
            t_bool en = (rx_mode != 0u);
            kbd_ccb_set_int (FALSE, en);
            if (en) {
                clipper_pic.chip[0].imr &= (uint8) ~0x02u;
                cchip_dim[0] |= (1ULL << 55);
                }
            else {
                clipper_pic.chip[0].imr |= 0x02u;
                }
            isa_eval_pic ();
            }
        }
    else if (unit == 3u) {                              /* OPA3: PS/2 Mouse (IRQ 12) */
        if (rx_mode != 3u) {
            t_bool en = (rx_mode != 0u);
            kbd_ccb_set_int (TRUE, en);
            if (en) {
                clipper_pic.chip[0].imr &= (uint8) ~0x04u;
                clipper_pic.chip[1].imr &= (uint8) ~0x10u;
                cchip_dim[0] |= (1ULL << 55);
                }
            else {
                clipper_pic.chip[1].imr |= 0x10u;
                }
            isa_eval_pic ();
            }
        }
    else {
        t_bool gfx = alpha_vga_console_graphics () || (ReadPQ (0x80438ULL) == 3ULL);
        if (!gfx) {
            uint8 ier = uart[0].ier;
            if (tx_mode == 0u) ier &= (uint8) ~0x02u;
            else if (tx_mode != 3u) ier |= 0x02u;
            if (rx_mode == 0u) ier &= (uint8) ~0x01u;
            else if (rx_mode != 3u) ier |= 0x01u;
            uart_wr (0u, 1u, ier);
            if (ier != 0u) {
                clipper_pic.chip[0].imr &= (uint8) ~0x10u;  /* Unmask ISA IRQ 4 (COM1) */
                cchip_dim[0] |= (1ULL << 55);               /* Unmask Tsunami ISA cascade */
                }
            else {
                clipper_pic.chip[0].imr |= 0x10u;           /* Mask ISA IRQ 4 (COM1) */
                }
            isa_eval_pic ();
            }
        }
    R[0] = 0;
    }
else if (ccb_op == 0x20u) {                             /* CCB_SET_ENV */
    uint32 env_id = (uint32) (R[17] & M32);
    if (env_id == 0x12u && (R[19] & M32) > 0u) {
        uint8 c = (uint8) ReadPB (ccb_va_to_pa (R[18]));
        if (c == 'g' || c == 'G') alpha_vga_set_console_graphics (TRUE);
        else if (c == 's' || c == 'S') alpha_vga_set_console_graphics (FALSE);
        }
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
        if (bytes == 0u || bytes > (16u * 1024u * 1024u)) {
            R[0] = 0x8000000000000000ULL;
            }
        else {
            uint8 ccb_buf[8192];
            uint32 done = 0u, total_rd = 0u;
            t_bool ok = TRUE;
            t_uint64 buf_pa = ccb_va_to_pa (buf_va);
            sim_debug (TSUNAMI_DBG_CCB, &tsunami_dev,
                       "  ccb_read tid=%u lbn=%u bytes=%u va=0x%llX -> pa=0x%llX\n",
                       tid, lbn, bytes, (unsigned long long) buf_va, (unsigned long long) buf_pa);
            while (done < bytes) {
                uint32 chunk = ((bytes - done) > sizeof (ccb_buf)) ? (uint32) sizeof (ccb_buf) : (bytes - done);
                uint32 rd = 0u, pos = 0u;
                if (alpha_disk_read_bytes (u, (t_offset) ((t_uint64) lbn * 512ULL + done), ccb_buf, chunk, &rd) != SCPE_OK) {
                    ok = FALSE;
                    break;
                    }
                if (rd > chunk) rd = chunk;
                if (rd < chunk) memset (ccb_buf + rd, 0, chunk - rd);
                total_rd += rd;
                while (pos < chunk) {
                    t_uint64 va = buf_va + done + pos;
                    t_uint64 pa = ccb_va_to_pa (va);
                    uint32 p_rem = 0x2000u - (uint32) (va & 0x1FFFu);
                    uint32 seg = ((chunk - pos) < p_rem) ? (chunk - pos) : p_rem;
                    if (ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
                        memcpy ((uint8 *) M + pa, ccb_buf + pos, seg);
                        alpha_ifetch_invalidate_phys (pa, (t_uint64) seg);
#else
                        uint32 k;
                        for (k = 0; k < seg; k++) WritePB (pa + k, ccb_buf[pos + k]);
#endif
                        }
                    pos += seg;
                    }
                done += chunk;
                }
            R[0] = ok ? (t_uint64) total_rd : 0x8000000000000000ULL;
            }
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
    if ((u->flags & UNIT_ATT) && !(u->flags & UNIT_RO) && bytes > 0u && bytes <= (16u * 1024u * 1024u)) {
        uint8 ccb_buf[8192];
        uint32 done = 0u;
        t_bool ok = TRUE;
        while (done < bytes) {
            uint32 chunk = ((bytes - done) > sizeof (ccb_buf)) ? (uint32) sizeof (ccb_buf) : (bytes - done);
            uint32 wr = 0u, pos = 0u;
            while (pos < chunk) {
                t_uint64 va = buf_va + done + pos;
                t_uint64 pa = ccb_va_to_pa (va);
                uint32 p_rem = 0x2000u - (uint32) (va & 0x1FFFu);
                uint32 seg = ((chunk - pos) < p_rem) ? (chunk - pos) : p_rem;
                if (ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
                    memcpy (ccb_buf + pos, (const uint8 *) M + pa, seg);
#else
                    uint32 k;
                    for (k = 0; k < seg; k++) ccb_buf[pos + k] = (uint8) ReadPB (pa + k);
#endif
                    }
                else memset (ccb_buf + pos, 0, seg);
                pos += seg;
                }
            if (alpha_disk_write_bytes (u, (t_offset) ((t_uint64) lbn * 512ULL + done), ccb_buf, chunk, &wr) != SCPE_OK) {
                ok = FALSE;
                break;
                }
            done += chunk;
            }
        R[0] = ok ? (t_uint64) bytes : 0x8000000000000000ULL;
        }
    else R[0] = 0x8000000000000000ULL;
    }
else {
    R[0] = 0;
    }
return TRUE;
}
