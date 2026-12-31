/* alcor_io.c: Alpha 21171/21172 (CIA) & Alcor GRU I/O for AlphaStation 500/600

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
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
#include <ctype.h>
#include <time.h>

extern t_uint64 R[32];
extern t_uint64 PC;
extern uint32 pal_mode;
extern uint32 arch_mask;
extern uint32 dmapen;
extern uint32 int_req[IPL_HLVL];
extern uint32 alpha_irq_dirty;
extern uint32 pal_type;
extern t_uint64 ev5_paltemp[];

/* Peripheral bridges in alpha_tulip.c and alpha_periph.c */
extern uint32 tu_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   tu_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 tu_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
extern void   tu_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 tu_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
extern void   tu_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);

extern uint32 vga_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   vga_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 vga_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
extern void   vga_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 vga_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
extern void   vga_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
extern t_bool alpha_vga_console_graphics (void);
extern void   alpha_vga_set_console_graphics (t_bool en);
extern uint32 kbd_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   kbd_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 fdc_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   fdc_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 dma8237_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   dma8237_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);

/* Shared PCI config byte-write helper lives in alpha_cia.c */

/* ======================================================================
   1. CIA & Alcor GRU State, CPU Models & Interrupt Controller
   ====================================================================== */

static uint32 cia_ctrl = 0x00000020u;
static uint32 cia_cnfg = 0u;                            /* [CIA] 0 at reset (EV5 has no BWX; EV56 OSes set BWEN=1) */
static uint32 cia_hae_mem = 0x00002028u;                /* [CIA] Reg1=0..512M, Reg2=512..640M, Reg3=640..704M */
static uint32 cia_hae_io = 0x02000000u;                 /* [CIA] RegA=0..32M, RegB=32..64M (non-overlapping) */
static uint32 cia_cfg_reg = 0;
static uint32 cia_err = 0;
static uint32 cia_err_mask = 0;
static uint32 cia_syn = 0;
static uint32 cia_w_base[4] = { 0, 0x40000001u, 0, 0 };
static uint32 cia_w_mask[4] = { 0, 0x3FF00000u, 0, 0 };
static uint32 cia_t_base[4] = { 0, 0, 0, 0 };

static uint32 gru_int_req = 0;
static uint32 gru_int_mask = 0;
static uint32 gru_int_edge = 0;
static uint32 gru_int_hilo = 0x80000000u;
static uint32 gru_int_lvl = 0;
t_uint64 pyxis_int_mask = 0;

static uint8 alcor_rom[ROMSIZE];

#define CIA_DBG_ISP     0x0001u
#define CIA_DBG_IRQ     0x0002u
#define CIA_DBG_DMA     0x0004u

static DEBTAB cia_deb[] = {
    { "ISP", CIA_DBG_ISP, "QLogic ISP1020 SCSI mailbox & IOCB activity" },
    { "IRQ", CIA_DBG_IRQ, "Alcor GRU interrupt activity" },
    { "DMA", CIA_DBG_DMA, "CIA PCI DMA window & translation activity" },
    { NULL, 0 }
    };

extern DEVICE cia_dev;

static void gru_eval_irq (void)
{
t_bool act = ((gru_int_req & gru_int_mask) != 0u);
uint32 nv = act ? 1u : 0u;
if (int_req[1] != nv) {
    int_req[1] = nv;
    alpha_irq_dirty = 1u;
    }
}

void pyxis_set_irq (uint32 irq, t_bool active)
{
uint32 bit;
if (irq >= 32u) return;
bit = 1u << irq;
if (active) {
    gru_int_lvl |= bit;
    gru_int_req |= bit;
    }
else {
    gru_int_lvl &= ~bit;
    if (!(gru_int_edge & bit))
        gru_int_req &= ~bit;
    }
gru_eval_irq ();
}

uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit)
{
if (cfg3c != 0u && cfg3c != 0xFFu && cfg3c < 31u)
    return (uint32) cfg3c;
return default_bit;
}

void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active)
{
uint32 bit = pyxis_resolve_pci_irq (cfg3c, default_bit);
if (active) {
    if (*asserted_bit < 32u && *asserted_bit != bit)
        pyxis_set_irq (*asserted_bit, FALSE);
    *asserted_bit = bit;
    pyxis_set_irq (bit, TRUE);
    }
else {
    if (*asserted_bit < 32u) {
        pyxis_set_irq (*asserted_bit, FALSE);
        *asserted_bit = 64u;
        }
    else
        pyxis_set_irq (bit, FALSE);
    }
}

/* CIA DMA Translation & Page-Chunked DMA (shared alpha_cia.c) */
t_bool cia_dma_trans (uint32 pci_addr, t_uint64 *phys_addr)
{
return alpha_cia_dma_trans (cia_w_base, cia_w_mask, cia_t_base, pci_addr, phys_addr);
}

t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len)
{
return alpha_dma_rd_pages (cia_dma_trans, pci_addr, buf, len, &cia_dev, CIA_DBG_DMA);
}

t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len)
{
return alpha_dma_wr_pages (cia_dma_trans, pci_addr, buf, len, &cia_dev, CIA_DBG_DMA);
}

/* ======================================================================
   2. ISA Fabric: Dual 8259A PICs, 8254 PIT, MC146818 RTC, 16550A COM1/2
   ====================================================================== */

static void alcor_pic_out_irq (t_bool active)
{
pyxis_set_irq (31u, active);                            /* KN20AA_PCEB_IRQ = GRU bit 31 */
}

static ALPHA_PIC_CTX alcor_pic = { { { 0 }, { 0 } }, { 0, 0 }, alcor_pic_out_irq };

static void pic_eval_irq (void) { alpha_pic_eval_irq (&alcor_pic); }
void isa_set_irq (uint32 irq, t_bool active) { alpha_pic_set_irq (&alcor_pic, irq, active); }
void isa_set_irq_ext (uint32 irq, t_bool active) { isa_set_irq (irq, active); }
static uint8 pic_iack (void) { return alpha_pic_iack (&alcor_pic); }
static uint8 pic_rd (uint32 c, uint32 a) { return alpha_pic_rd (&alcor_pic, c, a); }
static void pic_wr (uint32 c, uint32 a, uint8 v) { alpha_pic_wr (&alcor_pic, c, a, v); }

/* MC146818 RTC (Ports 0x70-0x71) */
static uint8 rtc_ram[128];
static uint8 rtc_idx = 0;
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
rtc_ram[0x09] = rtc_to_fmt ((tm->tm_year >= 52) ? (tm->tm_year - 52) : (tm->tm_year % 100));
rtc_ram[0x32] = rtc_to_fmt ((tm->tm_year + 1900) / 100);
}

static t_stat rtc_svc (UNIT *uptr)
{
int32 t = sim_rtcn_calb (1024, TMR_CLK);
uint8 rs = rtc_ram[0x0A] & 0x0Fu;
sim_activate (uptr, t);
if (rs != 0 && ((rtc_ram[0x0A] & 0x70u) == 0x20u)) {
    rtc_ram[0x0C] |= 0x40u;
    int_req[2] = 1u;
    alpha_irq_dirty = 1u;
    if (rtc_ram[0x0B] & 0x40u)
        rtc_ram[0x0C] |= 0x80u;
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
rtc_idx = 0; rtc_tick_div = 0;
rtc_ram[0x0A] = 0x26u; rtc_ram[0x0B] = 0x0Eu;
rtc_ram[0x0C] = 0x00u; rtc_ram[0x0D] = 0x80u;
rtc_sync_to_ram ();
int_req[2] = 0u;
t = sim_rtcn_init_unit (dptr->units, 25000, TMR_CLK);
sim_activate (dptr->units, t);
return SCPE_OK;
}

static UNIT rtc_unit = { UDATA (&rtc_svc, UNIT_IDLE, 0) };
DEVICE rtc_dev = {
    "RTC", &rtc_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &rtc_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* 8254 PIT & Port 0x61 */
static ALPHA_PIT_CTX alcor_pit = { { { 0 }, { 0 }, { 0 } }, 0, 0x0Cu };
#define port61   (alcor_pit.port61)
#define lpt_ctrl (alcor_pit.lpt_ctrl)

static uint8 pit_rd (uint32 port) { return alpha_pit_rd (&alcor_pit, port); }
static void pit_wr (uint32 port, uint8 v) { alpha_pit_wr (&alcor_pit, port, v); }

/* 16550A COM1 (0x3F8, IRQ 4) & COM2 (0x2F8, IRQ 3) */
static t_stat com_tx_svc (UNIT *uptr);
static t_stat tti_svc (UNIT *uptr);
static UNIT tti_units[3] = {
    { UDATA (&tti_svc, UNIT_IDLE, 0), 5000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 }
    };

static ALPHA_UART_CTX alcor_uart = { { { { 0 } }, { { 0 } } }, &tti_units[1], isa_set_irq, NULL };
#define uart (alcor_uart.ch)
#define elcr (alcor_pic.elcr)
#define pic  (alcor_pic.chip)

static uint8 uart_rd (ALPHA_UART_CH *u, uint32 reg) { return alpha_uart_rd (&alcor_uart, (uint32) (u - uart), reg); }
static void uart_wr (ALPHA_UART_CH *u, uint32 reg, uint8 v, uint32 idx) { (void) u; alpha_uart_wr (&alcor_uart, idx, reg, v); }

static t_stat com_tx_svc (UNIT *uptr)
{
return alpha_uart_tx_svc (&alcor_uart, (uint32) (uptr - &tti_units[1]));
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
    alpha_uart_rx_push (&alcor_uart, 0u, (uint8) (c & 0x7F));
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
alpha_uart_reset (&alcor_uart);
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
   3. QLogic ISP1020 SCSI HBA (PCI0 Slot 9, GRU bit 12) & DKA0..7
   ====================================================================== */

static uint8 isp_cfg[256];
static uint32 dka_blk_sz[8] = { 512, 512, 512, 512, 2048, 512, 512, 512 };

static UNIT dka_units[] = {
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE | UNIT_RO, 0), 1 },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0) }
};

static t_stat dka_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
uint32 tid = (uint32) (uptr - dka_units);
dka_blk_sz[tid] = (uptr->u3 || tid == 4u) ? 2048u : 512u;
if (uptr->u3 || tid == 4u)
    uptr->flags |= UNIT_RO;
uptr->capac = 0;
r = alpha_disk_attach (uptr, cptr, 512u);
return r;
}

static t_stat dka_detach (UNIT *uptr) { uptr->capac = 0; return alpha_disk_detach (uptr); }

static t_stat dka_set_cdrom (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{ (void) val; (void) cptr; (void) desc; uptr->u3 = 1; uptr->flags |= UNIT_RO; return SCPE_OK; }

static t_stat dka_set_disk (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{ (void) val; (void) cptr; (void) desc; uptr->u3 = 0; uptr->flags &= ~UNIT_RO; return SCPE_OK; }

static MTAB dka_mod[] = {
    { MTAB_XTD | MTAB_VUN, 0, NULL, "CDROM", &dka_set_cdrom, NULL, NULL, "CD-ROM" },
    { MTAB_XTD | MTAB_VUN, 0, NULL, "DISK", &dka_set_disk, NULL, NULL, "Disk" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR, 0, "MODEL", "MODEL=<preset>", &alpha_disk_set_model, &alpha_disk_show_model, NULL, "Display/set DEC storage identity preset" },
    { MTAB_XTD | MTAB_VUN, 0, "FORMAT", "FORMAT", &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Display/set disk format" },
    { 0 }
    };

static t_stat dka_reset (DEVICE *dptr) { (void) dptr; return SCPE_OK; }

DEVICE dka_dev = {
    "DKA", dka_units, NULL, dka_mod, 8, 16, 31, 1, 16, 8,
    NULL, NULL, &dka_reset, NULL, &dka_attach, &dka_detach,
    NULL, DEV_DISK, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

static ALPHA_ISP_CTX alcor_isp = {
    isp_cfg,
    dka_units,
    dka_blk_sz,
    12u,
    (1u << 4),
    NULL,
    8u,
    "ALCOR000",
    &cia_dev,
    CIA_DBG_ISP,
    { cia_dma_rd, cia_dma_wr, pyxis_set_pci_irq, NULL }
};

static uint32 isp_bar0 (void) { return alpha_isp_bar0 (&alcor_isp); }
static uint32 isp_bar1 (void) { return alpha_isp_bar1 (&alcor_isp); }
static uint16 isp_reg_rd (uint32 off) { return alpha_isp_reg_rd16 (&alcor_isp, off); }
static void isp_reg_wr (uint32 off, uint16 val) { alpha_isp_reg_wr16 (&alcor_isp, off, val); }

/* ======================================================================
   4. PCI Config, ISA I/O, CIA Sparse/Dense/CSR & Alcor GRU
   ====================================================================== */

static uint8 pceb_cfg[256] = {
    0x86, 0x80, 0x82, 0x04, 0x07, 0x00, 0x00, 0x02,     /* Intel 82375EB PCEB */
    0x03, 0x00, 0x01, 0x06, 0x00, 0x00, 0x00, 0x00
};

static uint32 pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt)
{
uint32 r = reg & 0xFCu;
t_bool hit = FALSE;
uint32 v = 0xFFFFFFFFu;
if (bus == 0u && slot == 7u && func == 0u) {            /* PCEB */
    v = (uint32) pceb_cfg[r] | ((uint32) pceb_cfg[r + 1u] << 8) |
        ((uint32) pceb_cfg[r + 2u] << 16) | ((uint32) pceb_cfg[r + 3u] << 24);
    }
else if (bus == 0u && slot == 9u && func == 0u) {       /* ISP1020 */
    v = (uint32) isp_cfg[r] | ((uint32) isp_cfg[r + 1u] << 8) |
        ((uint32) isp_cfg[r + 2u] << 16) | ((uint32) isp_cfg[r + 3u] << 24);
    }
else if (bus == 0u && slot == 11u && func == 0u && alpha_mser_is_enabled ()) {
    return alpha_mser_cfg_rd (reg, lnt);
    }
else {
    v = tu_pci_cfg_rd (bus, slot, func, reg, lnt, &hit);
    if (hit) return v;
    v = vga_pci_cfg_rd (bus, slot, func, reg, lnt, &hit);
    if (hit) return v;
    return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);
    }
v >>= (reg & 3u) * 8u;
if (lnt == L_BYTE) return v & 0xFFu;
if (lnt == L_WORD) return v & 0xFFFFu;
return v;
}

static void pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
if (bus == 0u && slot == 7u && func == 0u) {
    alpha_pci_cfg_wr_bytes (pceb_cfg, reg, val, lnt, 0x30u, 0x33u);
    return;
    }
if (bus == 0u && slot == 9u && func == 0u) {
    uint32 r = reg & 0xFCu;
    if (r == 0x10u && (val & 0xFFFFFFFFu) == 0xFFFFFFFFu) {
        isp_cfg[0x10] = 0x01u; isp_cfg[0x11] = 0xFFu; isp_cfg[0x12] = 0xFFu; isp_cfg[0x13] = 0xFFu;
        return;
        }
    if (r == 0x14u && (val & 0xFFFFFFFFu) == 0xFFFFFFFFu) {
        isp_cfg[0x14] = 0x00u; isp_cfg[0x15] = 0xF0u; isp_cfg[0x16] = 0xFFu; isp_cfg[0x17] = 0xFFu;
        return;
        }
    alpha_pci_cfg_wr_bytes (isp_cfg, reg, val, lnt, 0x30u, 0x33u);
    return;
    }
if (bus == 0u && slot == 11u && func == 0u && alpha_mser_is_enabled ()) {
    alpha_mser_cfg_wr (reg, val, lnt);
    return;
    }
tu_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit);
if (!hit) vga_pci_cfg_wr (bus, slot, func, reg, val, lnt, &hit);
}

static uint32 isa_io_rd (uint32 port, uint32 lnt)
{
uint32 val = 0xFFFFFFFFu;
t_bool hit = FALSE;
uint32 ib0 = isp_bar0 ();
if (ib0 != 0u && port >= ib0 && port < (ib0 + 0x100u)) {
    uint32 off = port - ib0;
    if (lnt == L_LONG) return (uint32) isp_reg_rd (off) | ((uint32) isp_reg_rd (off + 2u) << 16);
    uint16 r = isp_reg_rd (off);
    return (lnt == L_BYTE) ? ((port & 1u) ? (r >> 8) : (r & 0xFFu)) : r;
    }
val = tu_pci_io_rd (port, lnt, &hit);
if (hit) return val;
val = vga_pci_io_rd (port, lnt, &hit);
if (hit) return val;
val = alpha_mser_io_rd (port, lnt, &hit);
if (hit) return val;
val = kbd_io_rd (port, lnt, &hit);
if (hit) return val;
/*
 * Workaround/ISA parity with miata_io.c & clipper_io.c:
 * Wire 82077AA FDC (0x3F0-0x3F7), 8237 DMA, and LPT1 (0x378-0x37A) into ISA I/O.
 * Without FDC decoding, OpenVMS DVDRIVER reads MSR=0xFF (RQM=1|DIO=1) at 0x3F4
 * during SYSMAN autoconfigure, drains >10 bogus FIFO bytes, and hits BUGCHK 0x19C
 * (INCONSTATE) on both OpenVMS V7.3 and V8.4.
 */
if (port >= 0x378u && port <= 0x37Au) return (port == 0x379u) ? 0xDFu : lpt_ctrl;
val = fdc_io_rd (port, lnt, &hit);
if (hit) return val;
/*
 * Workaround for OpenVMS DVDRIVER on Alcor (KN20AA):
 * When fd_dev is disabled by default (DEV_DIS), OpenVMS SYSMAN still probes
 * the onboard 82077AA FDC at 0x3F0-0x3F7; reading 0xFF at MSR (0x3F4) sets
 * RQM=1|DIO=1 and makes DVDRIVER drain >10 bogus FIFO bytes into BUGCHK 0x19C
 * (INCONSTATE). Returning 0x00 reports no FDC present cleanly to both OpenVMS
 * and Unix/BSD guests without enabling floppy hardware.
 */
if (port >= 0x3F0u && port <= 0x3F7u && port != 0x3F6u) return 0x00u;
val = dma8237_io_rd (port, lnt, &hit);
if (hit) return val;
if (port >= 0x3F8u && port <= 0x3FFu) return uart_rd (&uart[0], port - 0x3F8u);
if (port >= 0x2F8u && port <= 0x2FFu) return uart_rd (&uart[1], port - 0x2F8u);
if (port == 0x20u || port == 0x21u)   return pic_rd (0u, port - 0x20u);
if (port == 0xA0u || port == 0xA1u)   return pic_rd (1u, port - 0xA0u);
if (port == 0x4D0u || port == 0x4D1u) return elcr[port - 0x4D0u];
if (port == 0x26u || port == 0x27u)   return elcr[port - 0x26u];
if (port >= 0x40u && port <= 0x43u)   return pit_rd (port);
if (port == 0x61u) return alpha_pit_port61_rd (&alcor_pit);
if (port == 0x70u) return rtc_idx;
if (port == 0x71u) {
    uint8 r = rtc_idx & 0x7Fu;
    uint8 v = rtc_ram[r];
    if (r == 0x0Au) {
        /* [MC146818] Pulse UIP bit <7> for ~4ms before each 1Hz tick (Linux/Alpha RTC sync) */
        if (!(rtc_ram[0x0Bu] & 0x80u) && (rtc_tick_div >= 1020u))
            v |= 0x80u;
        else
            v &= 0x7Fu;
        }
    else if (r == 0x0Cu) {
        rtc_ram[0x0C] = 0; int_req[2] = 0u; alpha_irq_dirty = 1u;
        sim_rtcn_tick_ack (2000, TMR_CLK);
        }
    else if (r == 0x0Du)
        v = 0x80u;
    return v;
    }
return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);
}

static void isa_io_wr (uint32 port, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
uint32 ib0 = isp_bar0 ();
if (ib0 != 0u && port >= ib0 && port < (ib0 + 0x100u)) {
    uint32 off = port - ib0;
    if (lnt == L_LONG) { isp_reg_wr (off, (uint16) val); isp_reg_wr (off + 2u, (uint16) (val >> 16)); }
    else isp_reg_wr (off, (uint16) val);
    return;
    }
tu_pci_io_wr (port, val, lnt, &hit);
if (hit) return;
vga_pci_io_wr (port, val, lnt, &hit);
if (hit) return;
alpha_mser_io_wr (port, val, lnt, &hit);
if (hit) return;
kbd_io_wr (port, val, lnt, &hit);
if (hit) return;
if (port == 0x37Au) { lpt_ctrl = (uint8) val; return; }
fdc_io_wr (port, val, lnt, &hit);
if (hit) return;
dma8237_io_wr (port, val, lnt, &hit);
if (hit) return;
if (port >= 0x3F8u && port <= 0x3FFu) { uart_wr (&uart[0], port - 0x3F8u, (uint8) val, 0u); return; }
if (port >= 0x2F8u && port <= 0x2FFu) { uart_wr (&uart[1], port - 0x2F8u, (uint8) val, 1u); return; }
if (port == 0x20u || port == 0x21u)   { pic_wr (0u, port - 0x20u, (uint8) val); return; }
if (port == 0xA0u || port == 0xA1u)   { pic_wr (1u, port - 0xA0u, (uint8) val); return; }
if (port == 0x4D0u || port == 0x4D1u) { elcr[port - 0x4D0u] = (uint8) val; return; }
if (port == 0x26u || port == 0x27u)   { elcr[port - 0x26u] = (uint8) val; return; }
if (port >= 0x40u && port <= 0x43u)   { pit_wr (port, (uint8) val); return; }
if (port == 0x61u) { alpha_pit_port61_wr (&alcor_pit, (uint8) val); return; }
if (port == 0x70u) { rtc_idx = (uint8) (val & 0x7Fu); return; }
if (port == 0x71u) {
    uint8 r = rtc_idx & 0x7Fu;
    if (r != 0x0Cu && r != 0x0Du) rtc_ram[r] = (uint8) val;
    return;
    }
}

static void cia_sparse_decode (t_uint64 pa, t_uint64 base, uint32 *pci_addr, uint32 *lane, uint32 *lnt)
{
t_uint64 off = pa - base;
uint32 size_code = (uint32) ((off >> 3) & 3u);
uint32 addr = (uint32) (off >> 5);
uint32 l = 0;
if (size_code == 0u) {
    *lnt = L_BYTE;
    if ((addr & 3u) == 0u) {
        if ((off & 3u) == 1u) l = 1u;
        else if ((off & 3u) == 2u) l = 2u;
        else if ((off & 3u) == 3u) l = 3u;
        }
    else l = addr & 3u;
    }
else if (size_code == 1u) {
    *lnt = L_WORD;
    l = addr & 2u;
    }
else {
    *lnt = L_LONG;
    }
*lane = l;
*pci_addr = (addr & ~3u) | l;
}

static uint32 pci_mem_rd (uint32 pci_addr, uint32 lnt)
{
uint32 val = 0xFFFFFFFFu;
t_bool hit = FALSE;
uint32 ib1 = isp_bar1 ();
if (ib1 != 0u && pci_addr >= ib1 && pci_addr < (ib1 + 0x1000u)) {
    uint32 off = pci_addr - ib1;
    if (lnt == L_LONG) return (uint32) isp_reg_rd (off) | ((uint32) isp_reg_rd (off + 2u) << 16);
    return isp_reg_rd (off);
    }
val = tu_pci_mem_rd (pci_addr, lnt, &hit);
if (hit) return val;
val = vga_pci_mem_rd (pci_addr, lnt, &hit);
if (hit) return val;
return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);
}

static void pci_mem_wr (uint32 pci_addr, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
uint32 ib1 = isp_bar1 ();
if (ib1 != 0u && pci_addr >= ib1 && pci_addr < (ib1 + 0x1000u)) {
    uint32 off = pci_addr - ib1;
    if (lnt == L_LONG) { isp_reg_wr (off, (uint16) val); isp_reg_wr (off + 2u, (uint16) (val >> 16)); }
    else isp_reg_wr (off, (uint16) val);
    return;
    }
tu_pci_mem_wr (pci_addr, val, lnt, &hit);
if (hit) return;
vga_pci_mem_wr (pci_addr, val, lnt, &hit);
if (hit) return;
}

t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
t_uint64 off;
uint32 i, nbytes = 1u << (lnt & 3u);
if (pa < ROMBASE || pa >= (ROMBASE + ROMSIZE))
    return FALSE;
off = pa - ROMBASE;
for (i = 0; i < nbytes && (off + i) < ROMSIZE; i++)
    alcor_rom[off + i] = (uint8) ((val >> (i * 8u)) & 0xFFu);
return TRUE;
}

t_bool ReadIO (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
if (alpha_hostfs_read (pa, val, lnt))
    return TRUE;
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE)) {
    t_uint64 off = pa - ROMBASE, v = 0;
    uint32 i, nbytes = 1u << (lnt & 3u);
    for (i = 0; i < nbytes && (off + i) < ROMSIZE; i++)
        v |= ((t_uint64) alcor_rom[off + i]) << (i * 8u);
    *val = v;
    return TRUE;
    }
if (pa >= CIA_SPARSE_IO_BASE && pa < CIA_SPARSE_IO_END) {
    uint32 port, lane, slnt, v;
    cia_sparse_decode (pa, CIA_SPARSE_IO_BASE, &port, &lane, &slnt);
    port &= 0x01FFFFFFu;
    if (pa >= 0x00000085C0000000ULL)
        port |= (cia_hae_io & 0xFE000000u);
    v = isa_io_rd (port, slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (pa >= CIA_SPARSE_MEM_BASE && pa < CIA_SPARSE_MEM_END) {
    uint32 addr, lane, slnt, v;
    if (pa < 0x0000008400000000ULL) {
        cia_sparse_decode (pa, 0x0000008000000000ULL, &addr, &lane, &slnt);
        addr = (addr & 0x1FFFFFFFu) | (cia_hae_mem & 0xE0000000u);
        }
    else if (pa < 0x0000008500000000ULL) {
        cia_sparse_decode (pa, 0x0000008400000000ULL, &addr, &lane, &slnt);
        addr = (addr & 0x07FFFFFFu) | ((cia_hae_mem << 16) & 0xF8000000u);
        }
    else {
        cia_sparse_decode (pa, 0x0000008500000000ULL, &addr, &lane, &slnt);
        addr = (addr & 0x03FFFFFFu) | ((cia_hae_mem << 24) & 0xFC000000u);
        }
    v = pci_mem_rd (addr, slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (pa >= CIA_DENSE_MEM_BASE && pa < CIA_DENSE_MEM_END) {
    uint32 pci_addr = (uint32) (pa - CIA_DENSE_MEM_BASE);
    if (lnt == L_QUAD) {
        t_uint64 lo = pci_mem_rd (pci_addr, L_LONG);
        t_uint64 hi = pci_mem_rd (pci_addr + 4u, L_LONG);
        *val = lo | (hi << 32);
        }
    else
        *val = pci_mem_rd (pci_addr, lnt);
    return TRUE;
    }
if (pa >= CIA_CFG_BASE && pa < CIA_CFG_END) {
    uint32 addr, lane, slnt, bus, slot, func, reg, v;
    cia_sparse_decode (pa, CIA_CFG_BASE, &addr, &lane, &slnt);
    bus  = ((cia_cfg_reg & 3u) != 0u) ? ((addr >> 16) & 0xFFu) : 0u;
    slot = (addr >> 11) & 0x1Fu;
    func = (addr >> 8) & 7u;
    reg  = addr & 0xFFu;
    v = pci_cfg_rd (bus, slot, func, reg, slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (pa >= CIA_IACK_BASE && pa < CIA_IACK_END) {
    *val = (t_uint64) pic_iack ();
    return TRUE;
    }
if (pa >= CIA_CSR_BASE && pa < CIA_CSR_END) {
    uint32 off = (uint32) (pa - CIA_CSR_BASE);
    switch (off) {
        case 0x0080u: *val = 0x02u; break;
        case 0x0100u: *val = cia_ctrl; break;
        case 0x0140u: *val = cia_cnfg; break;
        case 0x0400u: *val = cia_hae_mem; break;
        case 0x0440u: *val = cia_hae_io; break;
        case 0x0480u: *val = cia_cfg_reg; break;
        case 0x8200u: *val = cia_err; break;
        case 0x8280u: *val = cia_err_mask; break;
        case 0x8300u: *val = cia_syn; break;
        default: *val = 0u; break;
        }
    return TRUE;
    }
if (pa >= CIA_WIN_BASE && pa < CIA_WIN_END) {
    uint32 off = (uint32) (pa - CIA_WIN_BASE);
    *val = 0u;
    if (off >= 0x0400u && off < 0x0800u) {
        uint32 w = (off - 0x0400u) >> 8;
        uint32 r = off & 0xC0u;
        if (r == 0x00u) *val = cia_w_base[w];
        else if (r == 0x40u) *val = cia_w_mask[w];
        else if (r == 0x80u) *val = cia_t_base[w];
        }
    return TRUE;
    }
if (pa >= ALCOR_GRU_BASE && pa < ALCOR_GRU_END) {
    uint32 off = (uint32) (pa - ALCOR_GRU_BASE);
    switch (off) {
        case 0x0000u: *val = gru_int_req; break;
        case 0x0040u: *val = gru_int_mask; break;
        case 0x0080u: *val = gru_int_edge; break;
        case 0x00C0u: *val = gru_int_hilo; break;
        default: *val = 0u; break;
        }
    return TRUE;
    }
/* [CIA] DECchip 21172 CIA pass 2 EV56 BWX linear PCI spaces (500 5/400, 500 5/500 Bret) */
if (pa >= CIA_BWX_MEM_BASE && pa < CIA_BWX_MEM_END) {
    uint32 pci_addr = (uint32) (pa - CIA_BWX_MEM_BASE);
    if (lnt == L_QUAD) {
        t_uint64 lo = pci_mem_rd (pci_addr, L_LONG);
        t_uint64 hi = pci_mem_rd (pci_addr + 4u, L_LONG);
        *val = lo | (hi << 32);
        }
    else
        *val = pci_mem_rd (pci_addr, lnt);
    return TRUE;
    }
if (pa >= CIA_BWX_IO_BASE && pa < CIA_BWX_IO_END) {
    *val = isa_io_rd ((uint32) (pa - CIA_BWX_IO_BASE), lnt);
    return TRUE;
    }
if (pa >= CIA_BWX_CFG0_BASE && pa < CIA_BWX_CFG0_END) {
    uint32 off = (uint32) (pa - CIA_BWX_CFG0_BASE);
    *val = pci_cfg_rd (0u, (off >> 11) & 0x1Fu, (off >> 8) & 7u, off & 0xFFu, lnt);
    return TRUE;
    }
if (pa >= CIA_BWX_CFG1_BASE && pa < CIA_BWX_CFG1_END) {
    uint32 off = (uint32) (pa - CIA_BWX_CFG1_BASE);
    *val = pci_cfg_rd ((off >> 16) & 0xFFu, (off >> 11) & 0x1Fu, (off >> 8) & 7u, off & 0xFFu, lnt);
    return TRUE;
    }
*val = (lnt == L_BYTE) ? 0xFFULL : ((lnt == L_WORD) ? 0xFFFFULL : ((lnt == L_LONG) ? 0xFFFFFFFFULL : 0xFFFFFFFFFFFFFFFFULL));
return TRUE;
}

t_bool WriteIO (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
if (alpha_hostfs_write (pa, dat, lnt))
    return TRUE;
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE)) {
    t_uint64 off = pa - ROMBASE;
    uint32 i, nbytes = 1u << (lnt & 3u);
    for (i = 0; i < nbytes && (off + i) < ROMSIZE; i++)
        alcor_rom[off + i] = (uint8) ((dat >> (i * 8u)) & 0xFFu);
    return TRUE;
    }
if (pa >= CIA_SPARSE_IO_BASE && pa < CIA_SPARSE_IO_END) {
    uint32 port, lane, slnt, v;
    cia_sparse_decode (pa, CIA_SPARSE_IO_BASE, &port, &lane, &slnt);
    port &= 0x01FFFFFFu;
    if (pa >= 0x00000085C0000000ULL)
        port |= (cia_hae_io & 0xFE000000u);
    v = (uint32) (dat >> (lane * 8u));
    isa_io_wr (port, v, slnt);
    return TRUE;
    }
if (pa >= CIA_SPARSE_MEM_BASE && pa < CIA_SPARSE_MEM_END) {
    uint32 addr, lane, slnt, v;
    if (pa < 0x0000008400000000ULL) {
        cia_sparse_decode (pa, 0x0000008000000000ULL, &addr, &lane, &slnt);
        addr = (addr & 0x1FFFFFFFu) | (cia_hae_mem & 0xE0000000u);
        }
    else if (pa < 0x0000008500000000ULL) {
        cia_sparse_decode (pa, 0x0000008400000000ULL, &addr, &lane, &slnt);
        addr = (addr & 0x07FFFFFFu) | ((cia_hae_mem << 16) & 0xF8000000u);
        }
    else {
        cia_sparse_decode (pa, 0x0000008500000000ULL, &addr, &lane, &slnt);
        addr = (addr & 0x03FFFFFFu) | ((cia_hae_mem << 24) & 0xFC000000u);
        }
    v = (uint32) (dat >> (lane * 8u));
    pci_mem_wr (addr, v, slnt);
    return TRUE;
    }
if (pa >= CIA_DENSE_MEM_BASE && pa < CIA_DENSE_MEM_END) {
    uint32 pci_addr = (uint32) (pa - CIA_DENSE_MEM_BASE);
    if (lnt == L_QUAD) {
        pci_mem_wr (pci_addr, (uint32) (dat & 0xFFFFFFFFu), L_LONG);
        pci_mem_wr (pci_addr + 4u, (uint32) (dat >> 32), L_LONG);
        }
    else
        pci_mem_wr (pci_addr, (uint32) dat, lnt);
    return TRUE;
    }
if (pa >= CIA_CFG_BASE && pa < CIA_CFG_END) {
    uint32 addr, lane, slnt, bus, slot, func, reg, v;
    cia_sparse_decode (pa, CIA_CFG_BASE, &addr, &lane, &slnt);
    bus  = ((cia_cfg_reg & 3u) != 0u) ? ((addr >> 16) & 0xFFu) : 0u;
    slot = (addr >> 11) & 0x1Fu;
    func = (addr >> 8) & 7u;
    reg  = addr & 0xFFu;
    v = (uint32) (dat >> (lane * 8u));
    pci_cfg_wr (bus, slot, func, reg, v, slnt);
    return TRUE;
    }
if (pa >= CIA_CSR_BASE && pa < CIA_CSR_END) {
    uint32 off = (uint32) (pa - CIA_CSR_BASE);
    switch (off) {
        case 0x0100u: cia_ctrl = (uint32) dat; break;
        case 0x0140u: cia_cnfg = (uint32) dat; break;
        case 0x0400u: cia_hae_mem = (uint32) dat; break;
        case 0x0440u: cia_hae_io = (uint32) dat; break;
        case 0x0480u: cia_cfg_reg = (uint32) dat; break;
        case 0x8200u: cia_err &= ~((uint32) dat); break;
        case 0x8280u: cia_err_mask = (uint32) dat; break;
        default: break;
        }
    return TRUE;
    }
if (pa >= CIA_WIN_BASE && pa < CIA_WIN_END) {
    uint32 off = (uint32) (pa - CIA_WIN_BASE);
    if (off >= 0x0400u && off < 0x0800u) {
        uint32 w = (off - 0x0400u) >> 8;
        uint32 r = off & 0xC0u;
        if (r == 0x00u)      cia_w_base[w] = (uint32) dat;
        else if (r == 0x40u) cia_w_mask[w] = (uint32) dat;
        else if (r == 0x80u) cia_t_base[w] = (uint32) dat;
        }
    return TRUE;
    }
if (pa >= ALCOR_GRU_BASE && pa < ALCOR_GRU_END) {
    uint32 off = (uint32) (pa - ALCOR_GRU_BASE);
    switch (off) {
        case 0x0040u: gru_int_mask = (uint32) dat; gru_eval_irq (); break;
        case 0x0080u: gru_int_edge = (uint32) dat; break;
        case 0x00C0u: gru_int_hilo = (uint32) dat; break;
        case 0x0100u:
            gru_int_req = (gru_int_req & ~((uint32) dat)) | gru_int_lvl;
            gru_eval_irq ();
            break;
        default: break;
        }
    return TRUE;
    }
/* [CIA] DECchip 21172 CIA pass 2 EV56 BWX linear PCI spaces (500 5/400, 500 5/500 Bret) */
if (pa >= CIA_BWX_MEM_BASE && pa < CIA_BWX_MEM_END) {
    uint32 pci_addr = (uint32) (pa - CIA_BWX_MEM_BASE);
    if (lnt == L_QUAD) {
        pci_mem_wr (pci_addr, (uint32) (dat & 0xFFFFFFFFu), L_LONG);
        pci_mem_wr (pci_addr + 4u, (uint32) (dat >> 32), L_LONG);
        }
    else
        pci_mem_wr (pci_addr, (uint32) dat, lnt);
    return TRUE;
    }
if (pa >= CIA_BWX_IO_BASE && pa < CIA_BWX_IO_END) {
    isa_io_wr ((uint32) (pa - CIA_BWX_IO_BASE), (uint32) dat, lnt);
    return TRUE;
    }
if (pa >= CIA_BWX_CFG0_BASE && pa < CIA_BWX_CFG0_END) {
    uint32 off = (uint32) (pa - CIA_BWX_CFG0_BASE);
    pci_cfg_wr (0u, (off >> 11) & 0x1Fu, (off >> 8) & 7u, off & 0xFFu, (uint32) dat, lnt);
    return TRUE;
    }
if (pa >= CIA_BWX_CFG1_BASE && pa < CIA_BWX_CFG1_END) {
    uint32 off = (uint32) (pa - CIA_BWX_CFG1_BASE);
    pci_cfg_wr ((off >> 16) & 0xFFu, (off >> 11) & 0x1Fu, (off >> 8) & 7u, off & 0xFFu, (uint32) dat, lnt);
    return TRUE;
    }
return TRUE;
}

/* ======================================================================
   5. SRM Console Callbacks (srm_try_ccb) & Device Registration
   ====================================================================== */

extern t_uint64 trans_c (t_uint64 va);

static t_uint64 ccb_va_to_pa (t_uint64 va)
{
t_uint64 pa, ptbr, pte1, pte2, pte3;
uint32 l1, l2, l3;
if (((va >> 41) & 0x7FFFFFULL) == 0x7FFFFEULL) return va & PA_MASK;
pa = trans_c (va);
if (pa != M64) return pa;
ptbr = (ev5_paltemp[20] != 0 && ADDR_IS_MEM (ev5_paltemp[20] & PA_MASK))
    ? (ev5_paltemp[20] & PA_MASK)
    : 0x84000ULL;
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
return va & 0x1FFFFFFFULL;
}

t_bool srm_try_ccb (void)
{
uint32 ccb_op;
if (R[25] != 0x43434200ULL) return FALSE;
ccb_op = (uint32) (R[16] & M32);

if (ccb_op == 0x01u) {                                  /* CCB_GETC */
    /*
     * Workaround/parity with clipper_io.c for OpenVMS OPDRIVER:
     * Drain buffered COM1 RX bytes via uart_rd() first so tti_svc() keyboard
     * input delivered via IRQ4 is visible to CCB_GETC and clears LSR.DR/IRQ4.
     */
    if (uart[0].lsr & 0x01u) {
        R[0] = (t_uint64) uart_rd (&uart[0], 0u);
        alpha_smp_note_uart_activity ();
        }
    else {
        int32 c = sim_poll_kbd ();
        if (c >= SCPE_KFLAG) {
            R[0] = (t_uint64) (c & 0xFFu);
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
    /*
     * Workaround/parity with clipper_io.c for OpenVMS OPDRIVER:
     * Route CCB_PUTS through uart_wr() instead of calling sim_putchar() directly
     * so deferred THRE interrupts (COM1 IRQ4 -> SCB 0x840) fire after each write.
     * Without this, OpenVMS OPDRIVER prints the first newline and sleeps forever
     * in SCH$IDLE waiting for the TX-complete interrupt.
     */
    t_uint64 str_va = R[18];
    uint32 len = (uint32) (R[19] & 0xFFFFu), i;
    for (i = 0; i < len; i++) {
        t_uint64 pa = ccb_va_to_pa (str_va + i);
        if (ADDR_IS_MEM (pa)) uart_wr (&uart[0], 0u, (uint8) ReadPB (pa), 0u);
        }
    R[0] = (t_uint64) len;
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
    uart_wr (&uart[0], 1u, ier, 0u);
    if (ier != 0u) {
        pic[0].imr &= (uint8) ~0x10u;
        gru_int_mask |= 0x80000000u;
        }
    else {
        pic[0].imr |= 0x10u;
        }
    pic_eval_irq ();
    R[0] = 0;
    }
else if (ccb_op == 0x10u) {                             /* CCB_OPEN */
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    R[0] = (t_uint64) (boot_tid + 1u);
    }
else if (ccb_op == 0x20u) {                             /* CCB_SET_ENV */
    uint32 eid = (uint32) (R[17] & M32);
    if (eid == 0x12u && (R[19] & M32) > 0u) {
        t_uint64 pa = ccb_va_to_pa (R[18]);
        if (ADDR_IS_MEM (pa)) {
            uint8 c = (uint8) ReadPB (pa);
            if (c == 'g' || c == 'G') alpha_vga_set_console_graphics (TRUE);
            else if (c == 's' || c == 'S') alpha_vga_set_console_graphics (FALSE);
            }
        }
    R[0] = 0;
    }
else if (ccb_op == 0x11u || ccb_op == 0x03u || ccb_op == 0x05u ||
         ccb_op == 0x21u || ccb_op == 0x23u) { /* CLOSE / TERM / RESET_ENV / SAVE_ENV */
    R[0] = 0;
    }
else if (ccb_op == 0x13u) {                             /* CCB_READ */
    uint32 bytes = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    uint32 tid = (R[17] >= 1u && R[17] <= 8u) ? (uint32) (R[17] - 1u)
               : ((R[17] >= 0x100u && R[17] < 0x108u) ? (uint32) (R[17] - 0x100u) : boot_tid);
    UNIT *u = (tid < 8u) ? &dka_units[tid] : NULL;
    if (u && (u->flags & UNIT_ATT) && bytes > 0u && bytes <= (16u * 1024u * 1024u)) {
        uint8 ccb_buf[8192];
        uint32 done = 0u, total_rd = 0u;
        t_bool ok = TRUE;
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
    else R[0] = 0x8000000000000000ULL;
    }
else if (ccb_op == 0x14u) {                             /* CCB_WRITE */
    uint32 bytes = (uint32) (R[18] & M32);
    t_uint64 buf_va = R[19];
    uint32 lbn = (uint32) (R[20] & M32);
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    uint32 tid = (R[17] >= 1u && R[17] <= 8u) ? (uint32) (R[17] - 1u)
               : ((R[17] >= 0x100u && R[17] < 0x108u) ? (uint32) (R[17] - 0x100u) : boot_tid);
    UNIT *u = (tid < 8u) ? &dka_units[tid] : NULL;
    if (u && (u->flags & UNIT_ATT) && !(u->flags & UNIT_RO) && bytes > 0u && bytes <= (16u * 1024u * 1024u)) {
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
else if (ccb_op == 0x22u) {                             /* CCB_GET_ENV */
    uint32 eid = (uint32) (R[17] & M32);
    t_uint64 buf_va = R[18];
    uint32 max_len = (uint32) (R[19] & M32), i;
    uint32 boot_tid = (uint32) (ReadPB (0x700F8ULL) & 7u);
    const char *val = NULL;
    char bootdev[64], srm_dev[16];
    if (eid == 0x01u) val = "B";
    else if (eid == 0x02u || eid == 0x03u) {
        snprintf (srm_dev, sizeof (srm_dev), "DKA%u", boot_tid);
        val = srm_dev;
        }
    else if (eid == 0x04u) {
        snprintf (bootdev, sizeof (bootdev), "SCSI 0 9 0 %u %u 0 0", boot_tid, boot_tid * 100u);
        val = bootdev;
        }
    else if (eid == 0x05u || eid == 0x06u) {
        static char bootfile[64];
        char cmd[128];
        uint32 k, fi = 0;
        bootfile[0] = '\0';
        for (k = 0; k < sizeof (cmd) - 1u; k++) {
            uint8 ch = ReadPB (0x70000ULL + k);
            cmd[k] = (char) ch;
            if (ch == 0u) break;
            }
        cmd[k] = '\0';
        for (k = 0; cmd[k] != '\0'; k++) {
            if (cmd[k] == '-' && (cmd[k + 1] == 'f' || cmd[k + 1] == 'F') &&
                (cmd[k + 2] == 'i' || cmd[k + 2] == 'I') &&
                (cmd[k + 3] == ' ' || cmd[k + 3] == '\t')) {
                uint32 p = k + 3u;
                while (cmd[p] == ' ' || cmd[p] == '\t') p++;
                while (cmd[p] != '\0' && cmd[p] != ' ' && cmd[p] != '\t' &&
                       fi < sizeof (bootfile) - 1u)
                    bootfile[fi++] = cmd[p++];
                bootfile[fi] = '\0';
                break;
                }
            }
        val = bootfile;
        }
    else if (eid == 0x07u || eid == 0x08u) {
        /* Parse optional "-fl <flags>" from the SRM command buffer at PA 0x70000
         * (written by alcor_readline in alcor_srm.S); preserve case because
         * Tru64 UNIX osboot requires lowercase 'a' for multi-user autoboot. */
        static char osflags[32];
        char cmd[128];
        uint32 k, fi = 0;
        osflags[0] = '\0';
        for (k = 0; k < sizeof (cmd) - 1u; k++) {
            uint8 ch = ReadPB (0x70000ULL + k);
            cmd[k] = (char) ch;
            if (ch == 0u) break;
            }
        cmd[k] = '\0';
        for (k = 0; cmd[k] != '\0'; k++) {
            if (cmd[k] == '-' && (cmd[k + 1] == 'f' || cmd[k + 1] == 'F') &&
                (cmd[k + 2] == 'l' || cmd[k + 2] == 'L')) {
                uint32 p = k + 3u;
                while (cmd[p] == ' ' || cmd[p] == '\t') p++;
                while (cmd[p] != '\0' && cmd[p] != ' ' && cmd[p] != '\t' &&
                       fi < sizeof (osflags) - 1u)
                    osflags[fi++] = cmd[p++];
                osflags[fi] = '\0';
                break;
                }
            }
        val = osflags;
        }
    else if (eid == 0x09u) val = "ON";
    else if (eid == 0x0Fu) val = "0";
    else if (eid == 0x12u) {
        t_bool gfx = alpha_vga_console_graphics () || (ReadPQ (0x80438ULL) == 3ULL);
        val = gfx ? "graphics" : "serial";
        }
    if (val == NULL) {
        R[0] = 0x8000000000000000ULL;
        }
    else {
        uint32 clen = (uint32) strlen (val);
        if (clen > max_len) clen = max_len;
        for (i = 0; i < clen; i++) {
            t_uint64 pa = ccb_va_to_pa (buf_va + i);
            if (ADDR_IS_MEM (pa)) WritePB (pa, (uint8) val[i]);
            }
        if (clen < max_len) {
            t_uint64 pa = ccb_va_to_pa (buf_va + clen);
            if (ADDR_IS_MEM (pa)) WritePB (pa, 0);
            }
        R[0] = (t_uint64) clen;
        }
    }
else {
    R[0] = 0;
    }
return TRUE;
}

static uint32 alcor_mser_asserted = 64u;
static void alcor_mser_irq_cb (t_bool asserted)
{
uint8 cfg3c = (uint8) (alpha_mser_cfg_rd (0x3Cu, L_BYTE) & 0xFFu);
pyxis_set_pci_irq (cfg3c, 17u, &alcor_mser_asserted, asserted);
}

static t_stat cia_reset (DEVICE *dptr)
{
(void) dptr;
alpha_mser_set_irq_cb (alcor_mser_irq_cb);
alpha_mser_init_pci (0x8800u, 0x8820u, 17u);
alcor_mser_asserted = 64u;
cia_ctrl = 0x00000020u;
cia_cnfg = 0u;
cia_hae_mem = 0x00002028u; cia_hae_io = 0x02000000u; cia_cfg_reg = 0;
cia_err = 0; cia_err_mask = 0; cia_syn = 0;
cia_w_base[0] = 0; cia_w_base[1] = 0x40000001u; cia_w_base[2] = 0; cia_w_base[3] = 0;
cia_w_mask[0] = 0; cia_w_mask[1] = 0x3FF00000u; cia_w_mask[2] = 0; cia_w_mask[3] = 0;
cia_t_base[0] = 0; cia_t_base[1] = 0; cia_t_base[2] = 0; cia_t_base[3] = 0;
gru_int_req = 0; gru_int_mask = 0; gru_int_edge = 0; gru_int_hilo = 0x80000000u; gru_int_lvl = 0;
memset (isp_cfg, 0, sizeof (isp_cfg));
isp_cfg[0x00] = 0x77u; isp_cfg[0x01] = 0x10u; isp_cfg[0x02] = 0x20u; isp_cfg[0x03] = 0x10u;
isp_cfg[0x04] = 0x07u; isp_cfg[0x08] = 0x02u; isp_cfg[0x0A] = 0x00u; isp_cfg[0x0B] = 0x01u;
isp_cfg[0x10] = 0x01u; isp_cfg[0x11] = 0x80u;           /* I/O BAR0 = 0x8000 */
isp_cfg[0x17] = 0x09u;                                  /* MEM BAR1 = 0x09000000 */
isp_cfg[0x3D] = 0x01u; isp_cfg[0x3C] = 12u;
alpha_isp_reset (&alcor_isp);
alpha_pic_reset (&alcor_pic);
int_req[1] = 0u;
return SCPE_OK;
}

static UNIT cia_unit = { UDATA (NULL, 0, 0) };
DEVICE cia_dev = {
    "CIA", &cia_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &cia_reset, NULL, NULL, NULL, NULL, DEV_DEBUG, 0, cia_deb, NULL, NULL, NULL, NULL, NULL, NULL
    };

static UNIT isa_unit = { UDATA (NULL, 0, 0) };
DEVICE isa_dev = {
    "ISA", &isa_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
