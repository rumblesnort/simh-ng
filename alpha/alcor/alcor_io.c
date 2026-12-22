/* alcor_io.c: Alpha 21171/21172 (CIA) & Alcor GRU I/O for AlphaStation 500/600

   Copyright (c) 2026, Richard Fogle
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_defs.h"
#include "alpha_sys_defs.h"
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
extern uint32 kbd_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   kbd_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 fdc_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   fdc_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 dma8237_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   dma8237_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);

void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt, uint32 ro_lo, uint32 ro_hi)
{
uint32 i, n = (lnt == L_BYTE) ? 1u : ((lnt == L_WORD) ? 2u : 4u);
for (i = 0; i < n; i++) {
    uint32 r = (reg + i) & 0xFFu;
    if (r >= 0x04u && (r < ro_lo || r > ro_hi))
        cfg[r] = (uint8) ((val >> (i * 8u)) & 0xFFu);
    }
}

/* ======================================================================
   1. CIA & Alcor GRU State, CPU Models & Interrupt Controller
   ====================================================================== */

static uint32 cia_ctrl = 0x00000020u;
static uint32 cia_hae_mem = 0;
static uint32 cia_hae_io = 0;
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

/* CIA DMA Translation (4 windows; matches DEC 21171 CIA / miata_io.c) */
t_bool cia_dma_trans (uint32 pci_addr, t_uint64 *phys_addr)
{
uint32 w;
for (w = 0; w < 4u; w++) {
    uint32 wsba = cia_w_base[w];
    uint32 wmask = (cia_w_mask[w] & 0xFFF00000u) | 0xFFFFFu;
    uint32 tba = cia_t_base[w];
    if (!(wsba & 1u)) continue;
    if ((pci_addr & ~wmask) == (wsba & ~wmask & 0xFFF00000u)) {
        if (wsba & 2u) {
            /* Scatter-Gather translation: T_BASE<31:8> << 2 = PA<33:10> of 1KB-aligned SG PTE table */
            t_uint64 sg_base = ((t_uint64) (tba & 0xFFFFFF00u)) << 2;
            uint32 vpn = (pci_addr & wmask) >> 13;
            t_uint64 pte_pa = (sg_base + (((t_uint64) vpn) << 3)) & PA_MASK;
            if (ADDR_IS_MEM (pte_pa)) {
                t_uint64 pte = M[pte_pa >> 3];
                if (pte & 1ULL) {
                    *phys_addr = (((pte >> 1) & 0x7FFFFFFFULL) << 13) | (pci_addr & 0x1FFFULL);
                    return TRUE;
                    }
                }
            return FALSE;
            }
        /* Direct-mapped DMA window: T_BASE<31:2> << 18 supplies PA<39:20> */
        *phys_addr = ((((t_uint64) (tba & 0xFFFFFFFCu)) << 18) | ((t_uint64) (pci_addr & wmask))) & PA_MASK;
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
   with direct memcpy in little-endian mode and byte-wise fallback otherwise. */
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len)
{
uint32 pos = 0;
while (pos < len) {
    t_uint64 pa = 0;
    uint32 page_rem = 0x2000u - ((pci_addr + pos) & 0x1FFFu);
    uint32 chunk = ((len - pos) < page_rem) ? (len - pos) : page_rem;
    if (!cia_dma_trans (pci_addr + pos, &pa) || !ADDR_IS_MEM (pa) ||
        ((t_uint64) chunk > (MEMSIZE - pa))) {
        sim_debug (CIA_DBG_DMA, &cia_dev, "dma_rd FAIL pci=0x%08X len=%u\n", pci_addr + pos, len);
        return FALSE;
        }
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
        ((t_uint64) chunk > (MEMSIZE - pa))) {
        sim_debug (CIA_DBG_DMA, &cia_dev, "dma_wr FAIL pci=0x%08X len=%u\n", pci_addr + pos, len);
        return FALSE;
        }
#if ALPHA_HOST_LITTLE_ENDIAN
    memcpy ((uint8 *) M + pa, buf + pos, chunk);
#else
    {
        uint32 j;
        for (j = 0; j < chunk; j++)
            WritePB (pa + j, buf[pos + j]);
    }
#endif
    alpha_ifetch_invalidate_phys (pa, (t_uint64) chunk);
    pos += chunk;
    }
return TRUE;
}

/* ======================================================================
   2. ISA Fabric: Dual 8259A PICs, 8254 PIT, MC146818 RTC, 16550A COM1/2
   ====================================================================== */

static struct {
    uint8 irr, imr, isr, icw_step, icw[4], read_isr, auto_eoi;
} pic[2];
static uint8 elcr[2] = { 0, 0 };

static void pic_eval_irq (void)
{
uint8 m_pend = pic[0].irr & ~pic[0].imr;
uint8 s_pend = pic[1].irr & ~pic[1].imr;
if (s_pend) m_pend |= 0x04u;
pyxis_set_irq (31u, (m_pend != 0u));                   /* KN20AA_PCEB_IRQ = GRU bit 31 */
}

void isa_set_irq (uint32 irq, t_bool active)
{
uint32 c = (irq >> 3) & 1u, b = 1u << (irq & 7u);
if (irq >= 16u) return;
if (active) pic[c].irr |= b;
else        pic[c].irr &= ~b;
pic_eval_irq ();
}

void isa_set_irq_ext (uint32 irq, t_bool active) { isa_set_irq (irq, active); }

static uint8 pic_iack (void)
{
uint8 m = pic[0].irr & ~pic[0].imr;
uint32 i;
if (pic[1].irr & ~pic[1].imr) m |= 0x04u;
for (i = 0; i < 8u; i++) {
    if (m & (1u << i)) {
        if (i == 2u) {
            uint8 s = pic[1].irr & ~pic[1].imr;
            uint32 j;
            for (j = 0; j < 8u; j++) {
                if (s & (1u << j)) {
                    if (!(elcr[1] & (1u << j))) pic[1].irr &= ~(1u << j);
                    if (!pic[1].auto_eoi) pic[1].isr |= (1u << j);
                    pic_eval_irq ();
                    return (uint8) (0x70u + j);
                    }
                }
            }
        if (!(elcr[0] & (1u << i))) pic[0].irr &= ~(1u << i);
        if (!pic[0].auto_eoi) pic[0].isr |= (1u << i);
        pic_eval_irq ();
        return (uint8) (0x08u + i);
        }
    }
return 0x0Fu;
}

static uint8 pic_rd (uint32 c, uint32 a)
{
if (a == 0u) return pic[c].read_isr ? pic[c].isr : pic[c].irr;
return pic[c].imr;
}

static void pic_wr (uint32 c, uint32 a, uint8 v)
{
if (a == 0u) {
    if (v & 0x10u) {
        pic[c].icw[0] = v; pic[c].icw_step = 1u;
        pic[c].imr = 0; pic[c].isr = 0; pic[c].irr = 0;
        pic[c].read_isr = 0; pic[c].auto_eoi = 0;
        }
    else if (v & 0x08u) {
        if (v & 0x02u) pic[c].read_isr = v & 0x01u;
        }
    else {
        uint8 cmd = (v >> 5) & 7u;
        if (cmd == 1u) {
            uint32 i;
            for (i = 0; i < 8u; i++) {
                if (pic[c].isr & (1u << i)) { pic[c].isr &= ~(1u << i); break; }
                }
            }
        else if (cmd == 3u)
            pic[c].isr &= ~(1u << (v & 7u));
        }
    }
else {
    if (pic[c].icw_step == 1u)      { pic[c].icw[1] = v; pic[c].icw_step = 2u; }
    else if (pic[c].icw_step == 2u) { pic[c].icw[2] = v; pic[c].icw_step = (pic[c].icw[0] & 0x01u) ? 3u : 0u; }
    else if (pic[c].icw_step == 3u) { pic[c].icw[3] = v; pic[c].auto_eoi = (v & 0x02u) ? 1u : 0u; pic[c].icw_step = 0u; }
    else                            { pic[c].imr = v; }
    }
pic_eval_irq ();
}

/* MC146818 RTC (Ports 0x70-0x71) */
static uint8 rtc_ram[128];
static uint8 rtc_idx = 0;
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
static struct { uint16 reload, count, latch; uint8 rw_mode, mode, r_msb, w_msb, latched, out; } pit_ch[3];
static uint8 port61 = 0;
static uint8 lpt_ctrl = 0x0Cu;

static void pit_wr (uint32 port, uint8 v)
{
uint32 ch = port & 3u;
if (ch == 3u) {
    uint32 s = (v >> 6) & 3u;
    if (s == 3u) return;
    if (((v >> 4) & 3u) == 0u) {
        pit_ch[s].latch = pit_ch[s].count;
        pit_ch[s].latched = 1u;
        pit_ch[s].r_msb = 0u;
        }
    else {
        pit_ch[s].rw_mode = (v >> 4) & 3u;
        pit_ch[s].mode = (v >> 1) & 7u;
        pit_ch[s].r_msb = 0u; pit_ch[s].w_msb = 0u;
        }
    return;
    }
if (pit_ch[ch].rw_mode == 1u)      pit_ch[ch].reload = (pit_ch[ch].reload & 0xFF00u) | v;
else if (pit_ch[ch].rw_mode == 2u) pit_ch[ch].reload = (pit_ch[ch].reload & 0x00FFu) | ((uint16) v << 8);
else {
    if (!pit_ch[ch].w_msb) { pit_ch[ch].reload = (pit_ch[ch].reload & 0xFF00u) | v; pit_ch[ch].w_msb = 1u; }
    else { pit_ch[ch].reload = (pit_ch[ch].reload & 0x00FFu) | ((uint16) v << 8); pit_ch[ch].w_msb = 0u; pit_ch[ch].count = pit_ch[ch].reload; }
    }
}

static uint8 pit_rd (uint32 port)
{
uint32 ch = port & 3u;
uint16 val;
if (ch >= 3u) return 0xFFu;
val = pit_ch[ch].latched ? pit_ch[ch].latch : pit_ch[ch].count;
if (pit_ch[ch].rw_mode == 1u)      { pit_ch[ch].latched = 0u; return (uint8) (val & 0xFFu); }
else if (pit_ch[ch].rw_mode == 2u) { pit_ch[ch].latched = 0u; return (uint8) (val >> 8); }
if (!pit_ch[ch].r_msb) { pit_ch[ch].r_msb = 1u; return (uint8) (val & 0xFFu); }
pit_ch[ch].r_msb = 0u; pit_ch[ch].latched = 0u;
return (uint8) (val >> 8);
}

/* 16550A COM1 (0x3F8, IRQ 4) & COM2 (0x2F8, IRQ 3) */
typedef struct {
    uint8 rbr[16], rbr_head, rbr_tail, rbr_cnt;
    uint8 ier, iir, lcr, mcr, lsr, msr, scr, dll, dlm, fcr;
    uint8 thre_int;
    uint32 irq;
} UART16550;

static UART16550 uart[2];
static t_stat com_tx_svc (UNIT *uptr);
static t_stat tti_svc (UNIT *uptr);
static UNIT tti_units[3] = {
    { UDATA (&tti_svc, UNIT_IDLE, 0), 5000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 },
    { UDATA (&com_tx_svc, 0, 0), 2000 }
    };

/*
 * Workaround/parity with miata_io.c & clipper_io.c for OpenVMS OPDRIVER/TTDRIVER:
 * - Do not gate COM1/COM2 ISA IRQ on MCR.OUT2 (0x08); Alpha OpenVMS console UART
 *   drivers assert IER without requiring MCR.OUT2 to route IRQ4/IRQ3.
 * - Defer THRE interrupts via com_tx_svc() after THR writes rather than asserting
 *   IRQ4 synchronously inside uart_wr(), preventing lost edge-triggered THRE IRQs
 *   before the guest ISR finishes EOI.
 */
static void uart_eval_irq (UART16550 *u)
{
uint8 iid = 0x01u;
if ((u->ier & 0x01u) && (u->rbr_cnt > 0u)) iid = 0x04u;
else if ((u->ier & 0x02u) && u->thre_int)  iid = 0x02u;
u->iir = ((u->fcr & 0x01u) ? 0xC0u : 0x00u) | iid;
isa_set_irq (u->irq, (iid != 0x01u));
}

static void uart_rx_push (UART16550 *u, uint8 ch)
{
if (u->rbr_cnt < 16u) {
    u->rbr[u->rbr_tail] = ch;
    u->rbr_tail = (u->rbr_tail + 1u) & 15u;
    u->rbr_cnt++;
    }
u->lsr |= 0x01u;
uart_eval_irq (u);
}

static uint8 uart_rd (UART16550 *u, uint32 reg)
{
uint8 v = 0;
switch (reg & 7u) {
    case 0u:
        if (u->lcr & 0x80u) return u->dll;
        if (u->rbr_cnt > 0u) {
            v = u->rbr[u->rbr_head];
            u->rbr_head = (u->rbr_head + 1u) & 15u;
            u->rbr_cnt--;
            if (u->rbr_cnt == 0u) u->lsr &= ~0x01u;
            }
        uart_eval_irq (u);
        return v;
    case 1u: return (u->lcr & 0x80u) ? u->dlm : u->ier;
    case 2u:
        uart_eval_irq (u);
        v = u->iir;
        if ((v & 0x0Fu) == 0x02u) { u->thre_int = 0; uart_eval_irq (u); }
        return v;
    case 3u: return u->lcr;
    case 4u: return u->mcr;
    case 5u: return u->lsr | 0x60u;
    case 6u: return (u->mcr & 0x10u) ? ((u->mcr & 0x0Fu) << 4) : u->msr;
    case 7u: return u->scr;
    }
return 0xFFu;
}

static void uart_wr (UART16550 *u, uint32 reg, uint8 v, uint32 idx)
{
uint32 u_i = idx & 1u;
switch (reg & 7u) {
    case 0u:
        if (u->lcr & 0x80u) { u->dll = v; break; }
        if (u->mcr & 0x10u) uart_rx_push (u, v);
        else if (u_i == 0u) sim_putchar (v);
        u->lsr |= 0x60u;
        u->thre_int = 0u;
        uart_eval_irq (u);
        sim_cancel (&tti_units[1u + u_i]);
        sim_activate (&tti_units[1u + u_i], tti_units[1u + u_i].wait);
        break;
    case 1u:
        if (u->lcr & 0x80u) u->dlm = v;
        else {
            u->ier = v & 0x0Fu;
            if (u->ier & 0x02u) { sim_cancel (&tti_units[1u + u_i]); u->thre_int = 1u; }
            else { u->thre_int = 0u; sim_cancel (&tti_units[1u + u_i]); }
            uart_eval_irq (u);
            }
        break;
    case 2u:
        u->fcr = v;
        if (v & 0x02u) { u->rbr_head = u->rbr_tail = u->rbr_cnt = 0; u->lsr &= ~0x01u; }
        uart_eval_irq (u);
        break;
    case 3u: u->lcr = v; break;
    case 4u: u->mcr = v & 0x1Fu; uart_eval_irq (u); break;
    case 7u: u->scr = v; break;
    }
}

static t_stat com_tx_svc (UNIT *uptr)
{
uint32 idx = (uint32) (uptr - &tti_units[1]);
if (idx < 2u && (uart[idx].ier & 0x02u)) {
    uart[idx].thre_int = 1u;
    uart_eval_irq (&uart[idx]);
    }
return SCPE_OK;
}

static t_stat tti_svc (UNIT *uptr)
{
int32 c = sim_poll_kbd ();
if (c >= SCPE_KFLAG)
    uart_rx_push (&uart[0], (uint8) (c & 0x7F));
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
uart[0].irq = 4u; uart[0].lsr = 0x60u; uart[0].msr = 0xB0u; uart[0].iir = 0x01u;
uart[1].irq = 3u; uart[1].lsr = 0x60u; uart[1].msr = 0xB0u; uart[1].iir = 0x01u;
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
   3. QLogic ISP1020 SCSI HBA (PCI0 Slot 9, GRU bit 12) & DKA0..7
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
static uint32 dka_blk_sz[8] = { 512, 512, 512, 512, 2048, 512, 512, 512 };
static uint8 isp_sense[32] = { 0 };

static UNIT dka_units[] = {
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE | UNIT_RO, 0xFFFFFFFFu), 1 },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0xFFFFFFFFu) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE | UNIT_ROABLE, 0xFFFFFFFFu) }
};

static t_stat dka_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
uint32 tid = (uint32) (uptr - dka_units);
dka_blk_sz[tid] = (uptr->u3 || tid == 4u) ? 2048u : 512u;
if (uptr->u3 || tid == 4u)
    uptr->flags |= UNIT_RO;
r = alpha_disk_attach (uptr, cptr, 512u);
if (r == SCPE_OK && uptr->capac == 0 && uptr->fileref)
    uptr->capac = (t_addr) (sim_fsize_ex (uptr->fileref) / 512u);
return r;
}

static t_stat dka_detach (UNIT *uptr) { return alpha_disk_detach (uptr); }

static t_stat dka_set_cdrom (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{ (void) val; (void) cptr; (void) desc; uptr->u3 = 1; uptr->flags |= UNIT_RO; return SCPE_OK; }

static t_stat dka_set_disk (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{ (void) val; (void) cptr; (void) desc; uptr->u3 = 0; uptr->flags &= ~UNIT_RO; return SCPE_OK; }

static MTAB dka_mod[] = {
    { MTAB_XTD | MTAB_VUN, 0, NULL, "CDROM", &dka_set_cdrom, NULL, NULL, "CD-ROM" },
    { MTAB_XTD | MTAB_VUN, 0, NULL, "DISK", &dka_set_disk, NULL, NULL, "Disk" },
    { MTAB_XTD | MTAB_VUN, 0, "FORMAT", "FORMAT", &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Display/set disk format" },
    { 0 }
    };

static t_stat dka_reset (DEVICE *dptr) { (void) dptr; return SCPE_OK; }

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
pyxis_set_pci_irq (isp_cfg[0x3C], 12u, &isp_asserted_irq, act);
}

static void isp_push_rsp (uint32 handle, uint32 scsi_st, uint32 comp_st, uint32 state, uint32 resid)
{
uint8 rsp[64];
uint32 pa;
uint16 status_flags;
if (isp_rsp_len == 0) return;
if (comp_st == 0u && scsi_st == 0u && resid != 0u) comp_st = 0x0015u;
if (comp_st != 0x0001u) state |= 0x1100u;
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
    rsp[13] |= 0x20u; rsp[18] = 18u;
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
            else         cia_dma_rd (s_addr, buf + pos, chunk);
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

static void isp_exec_iocb (uint32 pci_addr)
{
uint8 iocb[64];
uint32 handle, tid, lun;
const uint8 *cdb;
UNIT *u;
t_bool is_cd;
uint32 sec_sz, total_secs;

if (!cia_dma_rd (pci_addr, iocb, 64u)) return;
sim_debug (CIA_DBG_ISP, &cia_dev,
           "iocb pa=0x%08X type=0x%02X tgt=%u lun=%u cdb=%02X %02X %02X %02X %02X %02X hdl=0x%08X seg=%u\n",
           pci_addr, iocb[0], iocb[9], iocb[8],
           iocb[20], iocb[21], iocb[22], iocb[23], iocb[24], iocb[25],
           ((uint32) iocb[4]) | (((uint32) iocb[5]) << 8) |
           (((uint32) iocb[6]) << 16) | (((uint32) iocb[7]) << 24),
           ((uint32) iocb[18]) | (((uint32) iocb[19]) << 8));
if (iocb[0] == 0x04u) return;
if (iocb[0] != 0x01u && iocb[0] != 0x09u && iocb[0] != 0x11u) return;
handle = ((uint32) iocb[4]) | (((uint32) iocb[5]) << 8) |
         (((uint32) iocb[6]) << 16) | (((uint32) iocb[7]) << 24);
lun = iocb[8]; tid = iocb[9]; cdb = &iocb[20];
u = (tid < 8u) ? &dka_units[tid] : NULL;
if (!u || (u->flags & UNIT_DIS) || !(u->flags & UNIT_ATT) || !u->fileref) {
    isp_push_rsp (handle, 0, 0x0001u, 0x0100u, 0);
    return;
    }
if (lun != 0u) {
    if (cdb[0] == 0x12u) {
        uint8 inq[36];
        uint32 alen = (cdb[4] < 36u) ? cdb[4] : 36u;
        memset (inq, 0, sizeof (inq)); inq[0] = 0x7Fu;
        if (alen > 0u) isp_dma_xfer (iocb, inq, alen, TRUE);
        isp_push_rsp (handle, 0, 0, 0x0E00u, 0);
        }
    else {
        memset (isp_sense, 0, sizeof (isp_sense));
        isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x25u;
        isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
        }
    return;
    }
is_cd = (u->u3 != 0) || (tid == 4u);
sec_sz = (is_cd && dka_blk_sz[tid] != 0u) ? dka_blk_sz[tid] : (is_cd ? 2048u : 512u);
total_secs = (uint32) (alpha_disk_size (u) / sec_sz);

switch (cdb[0]) {
    case 0x00u: case 0x1Eu: case 0x1Bu: case 0x2Fu: case 0x35u:
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
    case 0x03u: {
        uint32 alen = cdb[4] ? cdb[4] : 18u;
        if (alen > 32u) alen = 32u;
        if (isp_sense[0] == 0u) { isp_sense[0] = 0x70u; isp_sense[7] = 10u; }
        isp_dma_xfer (iocb, isp_sense, alen, TRUE);
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x12u: {
        if (cdb[1] & 1u) {                              /* EVPD */
            uint8 pg = cdb[2], vpd[64];
            uint32 alen = cdb[4];
            memset (vpd, 0, sizeof (vpd));
            if (pg == 0x00u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x00u; vpd[3] = 3u;
                vpd[4] = 0x00u; vpd[5] = 0x80u; vpd[6] = 0x83u;
                if (alen > 7u) alen = 7u;
                if (alen > 0u) isp_dma_xfer (iocb, vpd, alen, TRUE);
                isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
                }
            else if (pg == 0x80u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x80u; vpd[3] = 8u;
                memcpy (vpd + 4, "ALCOR000", 8);
                if (alen > 12u) alen = 12u;
                if (alen > 0u) isp_dma_xfer (iocb, vpd, alen, TRUE);
                isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
                }
            else if (pg == 0x83u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x83u; vpd[3] = 12u;
                vpd[4] = 0x02u; vpd[5] = 0x01u; vpd[7] = 8u;
                memcpy (vpd + 8, "ALCOR000", 8);
                if (alen > 16u) alen = 16u;
                if (alen > 0u) isp_dma_xfer (iocb, vpd, alen, TRUE);
                isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
                }
            else {
                memset (isp_sense, 0, sizeof (isp_sense));
                isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x24u;
                isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
                }
            break;
            }
        {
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
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        }
        break;
        }
    case 0x25u: {
        uint8 cap[8];
        uint32 last = (total_secs > 0u) ? (total_secs - 1u) : 0u;
        cap[0] = (uint8) (last >> 24); cap[1] = (uint8) (last >> 16);
        cap[2] = (uint8) (last >> 8);  cap[3] = (uint8) last;
        cap[4] = (uint8) (sec_sz >> 24); cap[5] = (uint8) (sec_sz >> 16);
        cap[6] = (uint8) (sec_sz >> 8);  cap[7] = (uint8) sec_sz;
        isp_dma_xfer (iocb, cap, 8u, TRUE);
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x08u: case 0x28u: {
        static uint8 isp_xfer_buf[2u * 1024u * 1024u];
        uint32 lba = (cdb[0] == 0x08u)
            ? ((((uint32) (cdb[1] & 0x1Fu)) << 16) | (((uint32) cdb[2]) << 8) | cdb[3])
            : ((((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5]);
        uint32 cnt = (cdb[0] == 0x08u) ? (cdb[4] ? cdb[4] : 256u) : ((((uint32) cdb[7]) << 8) | cdb[8]);
        uint32 bytes = cnt * sec_sz;
        uint8 *heap_buf = (bytes > sizeof (isp_xfer_buf)) ? (uint8 *) malloc (bytes) : NULL;
        uint8 *buf = (bytes == 0u) ? NULL : ((heap_buf != NULL) ? heap_buf : isp_xfer_buf);
        if (buf) {
            uint32 rd = 0;
            alpha_disk_read_bytes (u, (t_offset) (((t_uint64) lba) * sec_sz), buf, bytes, &rd);
            if (rd < bytes) memset (buf + rd, 0, bytes - rd);
            isp_dma_xfer (iocb, buf, bytes, TRUE);
            free (heap_buf);
            }
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x0Au: case 0x2Au: case 0x2Eu: {
        static uint8 isp_wr_buf[2u * 1024u * 1024u];
        uint32 lba, cnt, bytes;
        uint8 *heap_buf, *buf;
        if (u->flags & UNIT_RO) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x07u; isp_sense[7] = 10u; isp_sense[12] = 0x27u;
            isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        lba = (cdb[0] == 0x0Au)
            ? ((((uint32) (cdb[1] & 0x1Fu)) << 16) | (((uint32) cdb[2]) << 8) | cdb[3])
            : ((((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5]);
        cnt = (cdb[0] == 0x0Au) ? (cdb[4] ? cdb[4] : 256u) : ((((uint32) cdb[7]) << 8) | cdb[8]);
        bytes = cnt * sec_sz;
        heap_buf = (bytes > sizeof (isp_wr_buf)) ? (uint8 *) malloc (bytes) : NULL;
        buf = (bytes == 0u) ? NULL : ((heap_buf != NULL) ? heap_buf : isp_wr_buf);
        if (buf) {
            uint32 wr = 0;
            isp_dma_xfer (iocb, buf, bytes, FALSE);
            alpha_disk_write_bytes (u, (t_offset) (((t_uint64) lba) * sec_sz), buf, bytes, &wr);
            free (heap_buf);
            }
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x1Au: case 0x5Au: {                           /* MODE SENSE(6/10) */
        /*
         * Workaround/SCSI parity with clipper_io.c & miata_io.c:
         * - OpenVMS DKDRIVER queries MODE SENSE(6) page 0x01 (Read-Write Error Recovery)
         *   and checks the WP bit (0x80) for CD-ROMs; omitting page 0x01 causes DKDRIVER
         *   to loop INQUIRY/READ CAPACITY/MODE SENSE(6) indefinitely during mount.
         * - Digital UNIX V4.0E disklabel requires valid pages 0x03/0x04 + block descriptor.
         */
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
            isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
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
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x15u: {                                       /* MODE SELECT(6) */
        /*
         * Workaround/SCSI contract for OpenVMS DKDRIVER on DEC RRD46 CD-ROMs:
         * OpenVMS issues MODE SELECT(6) with block length 512 to switch the CD-ROM
         * from 2048-byte to 512-byte sectors before reading ODS-2 volume blocks.
         * Without updating dka_blk_sz[tid], subsequent READ(6)/(10) LBAs are
         * multiplied by 2048 instead of 512 and return wrong data.
         */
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
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x55u: {                                       /* MODE SELECT(10) */
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        uint8 msel[256];
        if (alen > 256u) alen = 256u;
        if (alen > 0u)
            isp_dma_xfer (iocb, msel, alen, FALSE);
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x43u: {                                       /* READ TOC */
        uint8 toc[12];
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (!is_cd) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
            isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        memset (toc, 0, sizeof (toc));
        toc[1] = 10u; toc[2] = 1u; toc[3] = 1u;
        toc[5] = 0x14u; toc[6] = 1u;
        if (alen > sizeof (toc)) alen = sizeof (toc);
        if (alen > 0u) isp_dma_xfer (iocb, toc, alen, TRUE);
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x46u: {                                       /* GET CONFIGURATION */
        uint8 cfg[16];
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (!is_cd) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
            isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (alen > 16u) alen = 16u;
        memset (cfg, 0, sizeof (cfg));
        cfg[3] = 12u; cfg[7] = (tid == 3u) ? 0x10u : 0x08u;
        if (alen > 0u) isp_dma_xfer (iocb, cfg, alen, TRUE);
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0xADu: {                                       /* READ DVD STRUCTURE */
        uint8 dvd[20];
        uint32 alen = (((uint32) cdb[8]) << 8) | cdb[9];
        if (!is_cd) {
            memset (isp_sense, 0, sizeof (isp_sense));
            isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
            isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (alen > 20u) alen = 20u;
        memset (dvd, 0, sizeof (dvd));
        dvd[1] = 18u; dvd[4] = 0x01u;
        if (alen > 0u) isp_dma_xfer (iocb, dvd, alen, TRUE);
        isp_push_rsp (handle, 0, 0, 0x0F00u, 0);
        break;
        }
    default:
        /*
         * Workaround for OpenVMS DKDRIVER: unsupported SCSI commands (such as 0x51
         * READ DISC INFORMATION) are retried infinitely if GOOD status is returned
         * without data; return CHECK CONDITION / Illegal Request (0x05/0x20) instead.
         */
        memset (isp_sense, 0, sizeof (isp_sense));
        isp_sense[0] = 0x70u; isp_sense[2] = 0x05u; isp_sense[7] = 10u; isp_sense[12] = 0x20u;
        isp_push_rsp (handle, 0x02u, 0, 0x0E00u, 0);
        break;
    }
}

static uint16 isp_reg_rd (uint32 off)
{
off &= 0xFEu;
if (off >= 0x80u && off < 0xC0u) return isp_sxp_reg[(off - 0x80u) >> 1];
switch (off) {
    case 0x00u: return 0x1077u;
    case 0x02u: return 0x1020u;
    case 0x04u: return isp_cfg0;
    case 0x06u: return isp_cfg1;
    case 0x08u: return isp_icr;
    case 0x0Au: return isp_isr;
    case 0x0Cu: return isp_sema;
    case 0x0Eu: return 0u;
    case 0x70u: case 0x72u: case 0x74u: case 0x76u:
    case 0x78u: case 0x7Au: case 0x7Cu: case 0x7Eu:
        return isp_mbox[(off - 0x70u) >> 1];
    case 0xC0u: return isp_hccr;
    default: return 0u;
    }
}

static void isp_reg_wr (uint32 off, uint16 val)
{
off &= 0xFEu;
if (off >= 0x80u && off < 0xC0u) { isp_sxp_reg[(off - 0x80u) >> 1] = val; return; }
switch (off) {
    case 0x04u: isp_cfg0 = val; break;
    case 0x06u: isp_cfg1 = val; break;
    case 0x08u:
        if (val & 0x0001u) {
            memset (dka_blk_sz, 0, sizeof (dka_blk_sz));
            isp_icr = 0; isp_isr = 0; isp_sema = 0; isp_hccr = 0x0020u;
            isp_req_len = isp_rsp_len = 0;
            isp_req_in = isp_req_out = isp_rsp_in = isp_rsp_out = 0;
            isp_mbox[0] = 0; isp_mbox[1] = 0x4953u; isp_mbox[2] = 0x5020u;
            isp_mbox[3] = 0x2020u; isp_mbox[4] = 0x0001u;
            }
        else isp_icr = val;
        isp_eval_irq ();
        break;
    case 0x0Au: isp_isr &= ~val; isp_eval_irq (); break;
    case 0x0Cu: isp_sema = val & 1u; break;
    case 0x70u: isp_mbox[0] = val; break;
    case 0x72u: isp_mbox[1] = val; break;
    case 0x74u: isp_mbox[2] = val; break;
    case 0x76u: isp_mbox[3] = val; break;
    case 0x78u:
        if (isp_req_len > 0u && val < isp_req_len) {
            isp_req_in = val;
            while (isp_req_out != isp_req_in) {
                uint32 pa = isp_req_addr + (isp_req_out * 64u);
                isp_req_out = (isp_req_out + 1u) % isp_req_len;
                isp_exec_iocb (pa);
                }
            isp_mbox[4] = isp_req_out;
            }
        else isp_mbox[4] = val;
        break;
    case 0x7Au:
        if (isp_rsp_len > 0u && val < isp_rsp_len) {
            isp_rsp_out = val;
            if (isp_rsp_out == isp_rsp_in) { isp_isr &= ~0x800Cu; isp_eval_irq (); }
            }
        else isp_mbox[5] = val;
        break;
    case 0x7Cu: isp_mbox[6] = val; break;
    case 0x7Eu: isp_mbox[7] = val; break;
    case 0xC0u: {
        uint16 cmd = (val >> 12) & 0x0Fu;
        if (cmd == 0x1u) {
            isp_hccr = 0x0028u; isp_isr = 0; isp_sema = 0;
            isp_req_len = isp_rsp_len = 0;
            isp_req_in = isp_req_out = isp_rsp_in = isp_rsp_out = 0;
            isp_mbox[0] = 0x0004u;
            isp_eval_irq ();
            }
        else if (cmd == 0x2u) isp_hccr |= 0x0020u;
        else if (cmd == 0x3u) {
            t_bool was_reset = (isp_hccr & 0x0008u) != 0;
            isp_hccr &= ~0x0028u;
            if (was_reset) {
                isp_sema = 0; isp_mbox[0] = 0; isp_mbox[1] = 0x4953u;
                isp_mbox[2] = 0x5020u; isp_mbox[3] = 0x2020u; isp_mbox[4] = 0x0001u;
                }
            }
        else if (cmd == 0x7u) { isp_isr &= ~0x800Cu; isp_hccr &= ~0x0040u; isp_eval_irq (); }
        else if (cmd == 0x5u) {
            uint16 mcmd = isp_mbox[0];
            isp_hccr |= 0x0080u;
            sim_debug (CIA_DBG_ISP, &cia_dev,
                       "mbox cmd=0x%04X [1]=0x%04X [2]=0x%04X [3]=0x%04X [4]=0x%04X [5]=0x%04X\n",
                       mcmd, isp_mbox[1], isp_mbox[2], isp_mbox[3], isp_mbox[4], isp_mbox[5]);
            switch (mcmd) {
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
                    isp_req_addr = ((uint32) isp_mbox[2] << 16) | isp_mbox[3];
                    isp_req_in = isp_req_out = isp_mbox[4];
                    isp_mbox[0] = 0x4000u;
                    break;
                case 0x0011u: case 0x0053u:
                    isp_rsp_len = isp_mbox[1];
                    isp_rsp_addr = ((uint32) isp_mbox[2] << 16) | isp_mbox[3];
                    isp_rsp_in = isp_rsp_out = isp_mbox[5];
                    isp_mbox[0] = 0x4000u;
                    break;
                case 0x0012u: {
                    uint32 iocb_pa = ((uint32) isp_mbox[2] << 16) | isp_mbox[3];
                    isp_exec_iocb (iocb_pa);
                    isp_mbox[0] = 0x4000u;
                    break;
                    }
                case 0x0015u:
                    isp_mbox[0] = 0x4000u; isp_mbox[1] = 1u; isp_mbox[2] = 7u; isp_mbox[3] = 1u;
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
        else if (cmd == 0x6u) isp_hccr &= ~0x0080u;
        break;
        }
    default: break;
    }
}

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
if (port == 0x61u) { port61 ^= 0x10u; return port61; }
if (port == 0x70u) return rtc_idx;
if (port == 0x71u) {
    uint8 v = rtc_ram[rtc_idx & 0x7Fu];
    if ((rtc_idx & 0x7Fu) == 0x0Cu) { rtc_ram[0x0C] = 0; int_req[2] = 0u; alpha_irq_dirty = 1u; }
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
if (port == 0x61u) { port61 = (uint8) ((port61 & 0xF0u) | (val & 0x0Fu)); return; }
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
uint32 i;
if (pa < ROMBASE || pa >= (ROMBASE + ROMSIZE))
    return FALSE;
off = pa - ROMBASE;
for (i = 0; i < lnt && (off + i) < ROMSIZE; i++)
    alcor_rom[off + i] = (uint8) ((val >> (i * 8u)) & 0xFFu);
return TRUE;
}

t_bool ReadIO (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE)) {
    t_uint64 off = pa - ROMBASE, v = 0;
    uint32 i;
    for (i = 0; i < lnt && (off + i) < ROMSIZE; i++)
        v |= ((t_uint64) alcor_rom[off + i]) << (i * 8u);
    *val = v;
    return TRUE;
    }
if (pa >= CIA_SPARSE_IO_BASE && pa < CIA_SPARSE_IO_END) {
    uint32 port, lane, slnt, v;
    cia_sparse_decode (pa, CIA_SPARSE_IO_BASE, &port, &lane, &slnt);
    port |= (cia_hae_io & 0xFE000000u);
    v = isa_io_rd (port, slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (pa >= CIA_SPARSE_MEM_BASE && pa < CIA_SPARSE_MEM_END) {
    uint32 addr, lane, slnt, v;
    cia_sparse_decode (pa, CIA_SPARSE_MEM_BASE, &addr, &lane, &slnt);
    addr = (addr & 0x1FFFFFFFu) | (cia_hae_mem & 0xE0000000u);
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
*val = (lnt == L_BYTE) ? 0xFFULL : ((lnt == L_WORD) ? 0xFFFFULL : ((lnt == L_LONG) ? 0xFFFFFFFFULL : 0xFFFFFFFFFFFFFFFFULL));
return TRUE;
}

t_bool WriteIO (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE)) {
    t_uint64 off = pa - ROMBASE;
    uint32 i;
    for (i = 0; i < lnt && (off + i) < ROMSIZE; i++)
        alcor_rom[off + i] = (uint8) ((dat >> (i * 8u)) & 0xFFu);
    return TRUE;
    }
if (pa >= CIA_SPARSE_IO_BASE && pa < CIA_SPARSE_IO_END) {
    uint32 port, lane, slnt, v;
    cia_sparse_decode (pa, CIA_SPARSE_IO_BASE, &port, &lane, &slnt);
    port |= (cia_hae_io & 0xFE000000u);
    v = (uint32) (dat >> (lane * 8u));
    isa_io_wr (port, v, slnt);
    return TRUE;
    }
if (pa >= CIA_SPARSE_MEM_BASE && pa < CIA_SPARSE_MEM_END) {
    uint32 addr, lane, slnt, v;
    cia_sparse_decode (pa, CIA_SPARSE_MEM_BASE, &addr, &lane, &slnt);
    addr = (addr & 0x1FFFFFFFu) | (cia_hae_mem & 0xE0000000u);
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
        }
    else {
        int32 c = sim_poll_kbd ();
        if (c >= SCPE_KFLAG) R[0] = (t_uint64) (c & 0xFFu);
        else                 R[0] = 0x8000000000000000ULL;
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
else if (ccb_op == 0x11u || ccb_op == 0x03u || ccb_op == 0x05u ||
         ccb_op == 0x21u || ccb_op == 0x23u) {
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
    if (u && (u->flags & UNIT_ATT) && bytes > 0u) {
        uint8 *tmp = (uint8 *) malloc (bytes);
        uint32 rd = 0;
        if (tmp && alpha_disk_read_bytes (u, (t_offset) ((t_uint64) lbn * 512ULL), tmp, bytes, &rd) == SCPE_OK) {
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
    uint32 tid = (R[17] >= 1u && R[17] <= 8u) ? (uint32) (R[17] - 1u)
               : ((R[17] >= 0x100u && R[17] < 0x108u) ? (uint32) (R[17] - 0x100u) : boot_tid);
    UNIT *u = (tid < 8u) ? &dka_units[tid] : NULL;
    if (u && (u->flags & UNIT_ATT) && !(u->flags & UNIT_RO) && bytes > 0u) {
        uint8 *tmp = (uint8 *) malloc (bytes);
        uint32 wr = 0;
        if (tmp) {
            uint32 k;
            for (k = 0; k < bytes; k++) tmp[k] = (uint8) ReadPB (ccb_va_to_pa (buf_va + k));
            if (alpha_disk_write_bytes (u, (t_offset) ((t_uint64) lbn * 512ULL), tmp, bytes, &wr) == SCPE_OK)
                R[0] = bytes;
            else
                R[0] = 0x8000000000000000ULL;
            free (tmp);
            }
        else R[0] = 0x8000000000000000ULL;
        }
    else R[0] = 0x8000000000000000ULL;
    }
else if (ccb_op == 0x20u || ccb_op == 0x22u) {          /* CCB_GET_ENV */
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
    else if (eid == 0x05u || eid == 0x06u || eid == 0x07u || eid == 0x08u) val = "";
    else if (eid == 0x09u) val = "ON";
    else if (eid == 0x0Fu) val = "0";
    else if (eid == 0x12u) val = "serial";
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

static t_stat cia_reset (DEVICE *dptr)
{
(void) dptr;
cia_ctrl = 0x00000020u;
cia_hae_mem = 0; cia_hae_io = 0; cia_cfg_reg = 0;
cia_err = 0; cia_err_mask = 0; cia_syn = 0;
cia_w_base[0] = 0; cia_w_base[1] = 0x40000001u; cia_w_base[2] = 0; cia_w_base[3] = 0;
cia_w_mask[0] = 0; cia_w_mask[1] = 0x3FF00000u; cia_w_mask[2] = 0; cia_w_mask[3] = 0;
cia_t_base[0] = 0; cia_t_base[1] = 0; cia_t_base[2] = 0; cia_t_base[3] = 0;
gru_int_req = 0; gru_int_mask = 0; gru_int_edge = 0; gru_int_hilo = 0x80000000u; gru_int_lvl = 0;
memset (isp_cfg, 0, sizeof (isp_cfg));
isp_cfg[0x00] = 0x77u; isp_cfg[0x01] = 0x10u; isp_cfg[0x02] = 0x20u; isp_cfg[0x03] = 0x10u;
isp_cfg[0x04] = 0x07u; isp_cfg[0x08] = 0x02u; isp_cfg[0x0A] = 0x00u; isp_cfg[0x0B] = 0x01u; isp_cfg[0x3D] = 0x01u;
isp_cfg[0x3C] = 12u;
isp_cfg0 = isp_cfg1 = isp_icr = isp_isr = isp_sema = 0;
isp_hccr = 0x0020u; isp_asserted_irq = 64u; isp_fw_loaded = FALSE;
memset (dka_blk_sz, 0, sizeof (dka_blk_sz));
isp_mbox[0] = 0; isp_mbox[1] = 0x4953u; isp_mbox[2] = 0x5020u; isp_mbox[3] = 0x2020u; isp_mbox[4] = 0x0001u;
memset (pic, 0, sizeof (pic));
pic[0].imr = 0xFFu; pic[1].imr = 0xFFu;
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
