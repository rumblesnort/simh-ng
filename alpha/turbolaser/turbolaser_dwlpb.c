/* turbolaser_dwlpb.c: KFTIA / DWLPB PCI Hose Bridge & Wired Alpha PCI Peripherals

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-room implementation based on:
   - [TL-TM]        AlphaServer 8200/8400 System Technical Manual (EK-T8030-TM)
   - [DWLPB-TM]     DWLPA / DWLPB PCI Bus Adapter Technical Manual (EK-DWLPB-TM)
   - [SYM53C875]    Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual
   - [NETBSD-ALPHA] NetBSD/alpha sys/arch/alpha/pci/dwlpxreg.h (register cross-ref)

   ======================================================================
   ALPHA SPARSE / DENSE PCI BYTE-ENABLE CONTRACT ([DWLPB-TM] Ch. 3-4)
   ======================================================================
   Because Alpha 21164 (EV5) lacks sub-longword memory operations (BWX arrived
   in EV56), DWLPB exposes both Sparse and Dense PCI address apertures per hose:

   1. Sparse PCI Space (Memory / I/O / Config):
      Physical address bits encode both the target PCI address and byte enables:
        - Target 32-bit aligned PCI address = (offset >> 5) & ~3u
        - Access width (size_code)          = (offset >> 3) & 3u
            0 -> L_BYTE (1 byte),  lane = ((offset >> 5) & 3u) or (offset & 3u)
            1 -> L_WORD (2 bytes), lane = ((offset >> 5) & 2u)
            2/3 -> L_LONG (4 bytes), lane = 0
        - Data is positioned in its natural byte lane: (val << (lane * 8)) on
          read, and (dat >> (lane * 8)) on write.
      Sparse PCI Memory ORs upper bits from compact PCIA_HAE_MEM (default
      0x00100000; native DWLPX sparse uses CTL.MHAE, default 0).
      Sparse PCI Config decodes bus (Type 1 when PCIA_CTL.T1CYC=1, else 0),
      slot = (cfg_addr >> 11) & 0x1F, func = (cfg_addr >> 8) & 7,
      reg  = cfg_addr & 0xFF.

   2. Dense PCI Space (Memory / I/O / Config):
      Linear byte/word/long/quad addressing without 5-bit shifting (used by
      EV56 BWX and 32/64-bit longword/quadword transfers). Dense PCI Memory
      combines (offset & 0x003FFFFF) with (PCIA_HAE_MEM & 0xFFC00000).

   3. DMA Windows (WBASE_A..C / WMASK_A..C / TBASE_A..C + 128 KB SG SRAM):
      - Real DWLPX bits: W_EN = 0x2, SG_EN = 0x1 [DWLPB-TM] [NETBSD-ALPHA].
      - Direct-mapped window (W_EN=1, SG_EN=0):
          phys_addr = (((t_uint64)(tbase & 0x00FFFFFEu)) << 15) | (pci_addr & win_mask)
      - Scatter-gather window (W_EN=1, SG_EN=1):
          pfn_idx = (pci_addr - win_base) >> 13
          If TBASE addresses DWLPB on-board 128 KB SG SRAM (TBASE < 128 KB or
          TBASE == 0x80000000u SRAM-select flag), fetch PTE from
          hose->sg_sram[pfn_idx]; otherwise fetch from host RAM at
          ((TBASE & ~0x3FFu) << 10) + pfn_idx * 8.
          Valid PTE bit 0 yields host PFN = (pte >> 1) & 0x07FFFFFFu.
      All DMA writes into guest RAM pass through alpha_dma_wr_pages(), which
      performs atomic alpha_ifetch_invalidate_phys() before raising any IRQ.

   PCI Hose 0 Default Topology (100% Reuse of Proven Alpha PCI Peripherals):
     Slot 1 : KZPSA/KZPBA — QLogic ISP1020 Fast-Wide SCSI (alpha_isp1020.c, DKA0..7 + TZ0)
     Slot 2 : DE500       — DEC 21143 Fast Ethernet       (alpha_tulip.c, TU0)
     Slot 3 : KZPCA       — Symbios 53C875 15-Target Wide (simh_hba_53c8xx.c, SYM0..6,8..15)
     Slot 5 : MSER        — Optional OX16PCI954 4-Port    (alpha_mser.c, disabled by default)
     Slots 6-8 : Optional TU1..TU3 (DE502/DE504)
*/

#include "turbolaser_defs.h"
#include "alpha_cia.h"
#include "alpha_isp1020.h"
#include "alpha_mser.h"
#include "simh_hba_53c8xx.h"
#include "simh_zblk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

/* Shared Alpha peripheral PCI bridges (alpha_tulip.c, alpha_periph.c) */
extern uint32 tu_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit);
extern void   tu_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 tu_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit);
extern void   tu_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit);
extern uint32 tu_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit);
extern void   tu_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit);
extern DEVICE tz_dev;
extern void   tz_exec_scsi (const uint8 *iocb, uint32 handle, uint8 lun, const uint8 *cdb,
                            alpha_isp_dma_fn dma_fn, alpha_isp_status_fn st_fn, uint8 *sense_buf);

#define DWLPB_DBG_CFG   0x0001u
#define DWLPB_DBG_IRQ   0x0002u
#define DWLPB_DBG_DMA   0x0004u
#define DWLPB_DBG_ISP   0x0008u

static DEBTAB dwlpb_deb[] = {
    { "CFG", DWLPB_DBG_CFG, "DWLPB PCI config space accesses" },
    { "IRQ", DWLPB_DBG_IRQ, "DWLPB IRR/IMASK/EOI interrupt routing" },
    { "DMA", DWLPB_DBG_DMA, "DWLPB Direct & Scatter-Gather DMA windows" },
    { "ISP", DWLPB_DBG_ISP, "QLogic ISP1020 SCSI mailbox & IOCB activity" },
    { NULL, 0 }
    };

/* ======================================================================
   1. DWLPB Unified Per-Hose / Per-HPC State & DEVVEC Interrupt Routing
   ====================================================================== */

#define DWLPX_NUM_HPCS  3u

typedef struct {
    uint32 ctl;
    uint32 mretry;
    uint32 gpr;
    uint32 err;
    uint32 fadr;
    uint32 imask;
    uint32 diag;
    uint32 irr;
    uint32 lvl;
    uint32 iprog;
    uint32 w_base[3];                                   /* Windows A, B, C */
    uint32 w_mask[3];
    uint32 t_base[3];
    uint32 errvec;
    uint32 devvec[4][4];                                /* [subslot][pin_idx] */
    uint32 scycle;
    } DWLPX_HPC;

typedef struct {
    t_bool    present;
    DWLPX_HPC hpc[DWLPX_NUM_HPCS];
    uint32    compact_hae_mem;                          /* SRM compact aperture only */
    uint32    w3_base;                                  /* 4th compact window alias */
    uint32    w3_mask;
    uint32    w3_tbase;
    uint32    tbit;
    uint32    mctl;
    uint32    dev_present_cache;
    t_bool    dev_present_valid;
    t_uint64  sg_sram[DWLPB_SG_SRAM_ENTRIES];
    } DWLPB_HOSE;

static DWLPB_HOSE dwlpb_hoses[DWLPB_MAX_HOSES];

static uint32 tl_slot_to_irq (uint32 slot, uint32 pin_idx)
{
uint32 hpc = slot >> 2;
uint32 subslot = slot & 3u;
if (hpc >= DWLPX_NUM_HPCS)
    hpc = 0u;
return (hpc * 16u) + (subslot * 4u) + (pin_idx & 3u);
}

static uint32 dwlpx_iack_vector (uint32 hose)
{
DWLPB_HOSE *h;
uint32 hpc, bit;
if (hose >= DWLPB_MAX_HOSES)
    return 0u;
h = &dwlpb_hoses[hose];
for (hpc = 0u; hpc < DWLPX_NUM_HPCS; hpc++) {
    uint32 pending = h->hpc[hpc].irr & h->hpc[hpc].imask;
    if (pending == 0u)
        continue;
    for (bit = 0u; bit < 16u; bit++) {
        if ((pending & (1u << bit)) != 0u)
            return h->hpc[hpc].devvec[bit >> 2][bit & 3u];
        }
    }
return 0u;
}

static void dwlpb_eval_irq (uint32 hose)
{
DWLPB_HOSE *h;
uint32 hpc;
t_bool act = FALSE;
if (hose >= DWLPB_MAX_HOSES)
    return;
h = &dwlpb_hoses[hose];
for (hpc = 0u; hpc < DWLPX_NUM_HPCS; hpc++) {
    if ((h->hpc[hpc].irr & h->hpc[hpc].imask) != 0u) {
        act = TRUE;
        break;
        }
    }
sim_debug (DWLPB_DBG_IRQ, &dwlpb_dev,
           "DWLPB hose %u IRQ eval: h0=%04X/%04X h1=%04X/%04X -> %u\n",
           hose, h->hpc[0].irr, h->hpc[0].imask,
           h->hpc[1].irr, h->hpc[1].imask, act ? 1u : 0u);
turbolaser_tlsb_set_irq (TLSB_IRQ_HOSE0 + hose, act);
}

void turbolaser_dwlpb_set_irq (uint32 hose, uint32 irq_bit, t_bool active)
{
uint32 hpc = irq_bit >> 4;
uint32 bit = irq_bit & 15u;
uint32 mask;
DWLPB_HOSE *h;
if (hose >= DWLPB_MAX_HOSES || hpc >= DWLPX_NUM_HPCS)
    return;
h = &dwlpb_hoses[hose];
mask = 1u << bit;
if (active) {
    h->hpc[hpc].lvl |= mask;
    h->hpc[hpc].irr |= mask;
    }
else {
    h->hpc[hpc].lvl &= ~mask;
    h->hpc[hpc].irr &= ~mask;
    }
dwlpb_eval_irq (hose);
}

/* Shared Alpha peripheral IRQ adapters (route Hose 0 PCI lines through DWLPB) */
void pyxis_set_irq (uint32 irq, t_bool active)
{
turbolaser_dwlpb_set_irq (0u, irq, active);
}

/* P1-7: On TurboLaser, PCI INTx routing is hard-wired by slot/pin; ignore
   guest-writable config INTLINE (0x3C) so OS writes never lose interrupts. */
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit)
{
(void) cfg3c;
return default_bit;
}

void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active)
{
uint32 bit = pyxis_resolve_pci_irq (cfg3c, default_bit);
if (active) {
    if (*asserted_bit < 48u && *asserted_bit != bit)
        pyxis_set_irq (*asserted_bit, FALSE);
    *asserted_bit = bit;
    pyxis_set_irq (bit, TRUE);
    }
else {
    if (*asserted_bit < 48u) {
        pyxis_set_irq (*asserted_bit, FALSE);
        *asserted_bit = 64u;
        }
    else {
        pyxis_set_irq (bit, FALSE);
        }
    }
}

/* ======================================================================
   2. DWLPB Direct & Scatter-Gather DMA Translation [DWLPB-TM]
   ====================================================================== */

static t_bool dwlpb_try_win (DWLPB_HOSE *h, uint32 wb, uint32 wm, uint32 tb,
                             uint32 pci_addr, t_uint64 *phys_addr)
{
uint32 win_base, win_size_mask;

if ((wb & PCIA_WBASE_EN) == 0u)
    return FALSE;
win_size_mask = (wm & 0xFFF00000u) | 0x000FFFFFu;
win_base = wb & ~win_size_mask;
if ((pci_addr & ~win_size_mask) != win_base)
    return FALSE;

if ((wb & PCIA_WBASE_SG) != 0u) {
    /* Scatter-Gather translation: 8 KB Alpha pages (32-bit or 64-bit PTE, V=bit 0) */
    uint32 offset_in_win = pci_addr - win_base;
    uint32 pte_idx = offset_in_win >> 13;
    t_uint64 pte = 0ULL;

    if ((tb & 0x80000000u) != 0u || tb < DWLPB_SG_SRAM_SIZE) {
        /* DWLPB on-board 128 KB SG SRAM [DWLPB-TM] */
        uint32 sram_idx = ((tb & 0x0001FFFFu) >> 3) + pte_idx;
        if (sram_idx >= DWLPB_SG_SRAM_ENTRIES)
            return FALSE;
        pte = h->sg_sram[sram_idx];
        }
    else {
        /* Host-RAM SG table fallback (CIA/Pyxis compatible encoding) */
        t_uint64 pt_pa = (((t_uint64) (tb & 0xFFFFFC00u)) << 10) + ((t_uint64) pte_idx * 8ULL);
        if (!ADDR_IS_MEM (pt_pa) || (pt_pa + 8ULL) > MEMSIZE)
            return FALSE;
        pte = ReadPQ (pt_pa);
        }
    if ((pte & 1ULL) == 0ULL)
        return FALSE;
    *phys_addr = ((((pte >> 1) & 0x07FFFFFFFULL) << 13) | ((t_uint64) (pci_addr & 0x1FFFu))) & PA_MASK;
    return ADDR_IS_MEM (*phys_addr);
    }
else {
    /* Direct-mapped DMA window: TBASE<23:1> shifted left by 15 [DWLPB-TM] */
    t_uint64 t_hi = ((t_uint64) (tb & 0x00FFFFFEu)) << 15;
    *phys_addr = (t_hi | (t_uint64) (pci_addr & win_size_mask)) & PA_MASK;
    return ADDR_IS_MEM (*phys_addr);
    }
}

t_bool turbolaser_dwlpb_dma_trans (uint32 hose, uint32 pci_addr, t_uint64 *phys_addr)
{
DWLPB_HOSE *h;
DWLPX_HPC *hp;
uint32 w;
if (hose >= DWLPB_MAX_HOSES || phys_addr == NULL)
    return FALSE;
h = &dwlpb_hoses[hose];
hp = &h->hpc[0];

/* Check Windows A, B, C on HPC 0 */
for (w = 0u; w < 3u; w++) {
    if (dwlpb_try_win (h, hp->w_base[w], hp->w_mask[w], hp->t_base[w], pci_addr, phys_addr))
        return TRUE;
    }
/* Check optional 4th compact aperture window */
if (dwlpb_try_win (h, h->w3_base, h->w3_mask, h->w3_tbase, pci_addr, phys_addr))
    return TRUE;

/* Fallback: identity-map low RAM if no window matched and address is in RAM */
if (ADDR_IS_MEM ((t_uint64) pci_addr)) {
    *phys_addr = (t_uint64) pci_addr;
    return TRUE;
    }
/* P1-9: Record DMA translation fault in PCIA_ERR & PCIA_FADR */
hp->err |= PCIA_ERR_PCINXM | 1u;
hp->fadr = pci_addr;
sim_debug (DWLPB_DBG_DMA, &dwlpb_dev,
           "DWLPB hose %u DMA fault pci=0x%08X -> ERR=0x%08X\n",
           hose, pci_addr, hp->err);
return FALSE;
}

static t_bool dwlpb_h0_dma_trans (uint32 pci_addr, t_uint64 *phys_addr)
{
return turbolaser_dwlpb_dma_trans (0u, pci_addr, phys_addr);
}

t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len)
{
return alpha_dma_rd_pages (dwlpb_h0_dma_trans, pci_addr, buf, len, &dwlpb_dev, DWLPB_DBG_DMA);
}

t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len)
{
return alpha_dma_wr_pages (dwlpb_h0_dma_trans, pci_addr, buf, len, &dwlpb_dev, DWLPB_DBG_DMA);
}

/* ======================================================================
   3. KZPSA/KZPBA — QLogic ISP1020 SCSI HBA (Hose 0, Slot 1, DKA0..7 + TZ0)
   ====================================================================== */

static uint8  isp_cfg[256];
static uint32 dka_blk_sz[8] = { 512, 512, 512, 512, 2048, 512, 512, 512 };

UNIT dka_units[8] = {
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
uint32 tid = (uint32) (uptr - dka_units);
dka_blk_sz[tid] = (uptr->u3 || tid == 4u) ? 2048u : 512u;
if (uptr->u3 || tid == 4u)
    uptr->flags |= UNIT_RO;
uptr->capac = 0;
return alpha_disk_attach (uptr, cptr, 512u);
}

static t_stat dka_detach (UNIT *uptr)
{
uptr->capac = 0;
return alpha_disk_detach (uptr);
}

static t_stat dka_set_cdrom (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{ (void) val; (void) cptr; (void) desc; uptr->u3 = 1; uptr->flags |= UNIT_RO; return SCPE_OK; }

static t_stat dka_set_disk (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{ (void) val; (void) cptr; (void) desc; uptr->u3 = 0; uptr->flags &= ~UNIT_RO; return SCPE_OK; }

static MTAB dka_mod[] = {
    { MTAB_XTD | MTAB_VUN, 0, NULL, "CDROM", &dka_set_cdrom, NULL, NULL, "CD-ROM" },
    { MTAB_XTD | MTAB_VUN, 0, NULL, "DISK",  &dka_set_disk,  NULL, NULL, "Disk" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR, 0, "MODEL", "MODEL=<preset>",
      &alpha_disk_set_model, &alpha_disk_show_model, NULL, "Display/set DEC storage identity preset" },
    { MTAB_XTD | MTAB_VUN, 0, "FORMAT", "FORMAT",
      &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Display/set disk format" },
    { 0 }
    };

static t_stat dka_reset (DEVICE *dptr) { (void) dptr; return SCPE_OK; }

DEVICE dka_dev = {
    "DKA", dka_units, NULL, dka_mod, 8, 16, 31, 1, 16, 8,
    NULL, NULL, &dka_reset, NULL, &dka_attach, &dka_detach,
    NULL, DEV_DISK, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

static t_bool tl_isp_exec_ext (const uint8 *iocb, uint32 handle, uint8 tid, uint8 lun,
                               const uint8 *cdb, alpha_isp_dma_fn dma_fn,
                               alpha_isp_status_fn st_fn, uint8 *sense_buf)
{
if (tid == 6u && !(tz_dev.flags & DEV_DIS) && tz_dev.units != NULL &&
    (tz_dev.units[0].flags & UNIT_ATT) != 0 && !(dka_units[6].flags & UNIT_ATT)) {
    tz_exec_scsi (iocb, handle, lun, cdb, dma_fn, st_fn, sense_buf);
    return TRUE;
    }
return FALSE;
}

static ALPHA_ISP_CTX tl_isp = {
    isp_cfg,
    dka_units,
    dka_blk_sz,
    TL_IRQ_ISP,
    (1u << 4),
    NULL,
    8u,
    "TL840000",
    &dwlpb_dev,
    DWLPB_DBG_ISP,
    { cia_dma_rd, cia_dma_wr, pyxis_set_pci_irq, tl_isp_exec_ext }
    };

/* ======================================================================
   4. KZPCA — Symbios 53C875 15-Target Wide UltraSCSI (Hose 0, Slot 3)
      SYM0..6, SYM8..15 -> targets 0..6, 8..15 (ID 7 initiator);
      SYMT0..SYMT1      -> compat aliases for targets 8..9 (no DEV_DIS!).
   ====================================================================== */

#define SYM_NUM_UNITS     SIMH_53C8XX_MAX_TARGETS
#define SYM_INITIATOR_ID  7u
#define SYM_NUM_TAPES     2u
#define SYM_BAR0_DEF      0x8C00u
#define SYM_BAR1_DEF      0x00102000u                   /* < 0x08000000 sparse W2 */
#define SYM_BAR2_DEF      0x00103000u                   /* < 0x08000000 sparse W2 */

static SIMH_53C8XX   g_sym_hba;
static SIMH_SCSI_DEV g_sym_devs[SIMH_53C8XX_MAX_TARGETS];
static uint8         g_sym_cfg[256];
static uint32        g_sym_bus = 0u;
static uint32        g_sym_dev = TL_SLOT_SYM;
static uint32        g_sym_asserted_irq = 64u;
static t_bool        g_sym_inited = FALSE;
static t_bool        g_sym_blkio_ready = FALSE;

static SIMH_SCSI_PRESET g_sym_unit_presets[SYM_NUM_UNITS] = {
    SIMH_SCSI_DEC_RZ1DB, SIMH_SCSI_DEC_RZ1DB, SIMH_SCSI_DEC_RZ28M, SIMH_SCSI_DEC_RZ29B,
    SIMH_SCSI_DEC_RZ1FB, SIMH_SCSI_DEC_BD036, SIMH_SCSI_DEC_RRD46, SIMH_SCSI_DEC_RZ1DB,
    SIMH_SCSI_DEC_TZ88,  SIMH_SCSI_DEC_TZ89,  SIMH_SCSI_DEC_RZ1DB, SIMH_SCSI_DEC_RZ28M,
    SIMH_SCSI_DEC_RZ29B, SIMH_SCSI_DEC_RZ1FB, SIMH_SCSI_DEC_BD036, SIMH_SCSI_DEC_RRD46
    };

static SIMH_SCSI_PRESET g_sym_tape_presets[SYM_NUM_TAPES] = {
    SIMH_SCSI_DEC_TZ88,
    SIMH_SCSI_DEC_TZ89
    };

static t_bool sym_preset_is_tape (SIMH_SCSI_PRESET p)
{
return (p == SIMH_SCSI_DEC_TZ88 || p == SIMH_SCSI_DEC_TZ89 || p == SIMH_SCSI_DEC_TLZ06)
       ? TRUE : FALSE;
}

static t_bool sym_is_enabled (void)
{
return ((sym_dev.flags & DEV_DIS) == 0) ? TRUE : FALSE;
}

void sym_get_slot (uint32 *bus_out, uint32 *dev_out)
{
if (bus_out) *bus_out = g_sym_bus;
if (dev_out) *dev_out = g_sym_dev;
}

static void sym_ensure_blkio (void)
{
if (!g_sym_blkio_ready) {
    (void) simh_blkio_init (4u);
    g_sym_blkio_ready = TRUE;
    }
}

static bool sym_cb_dma_read (void *ctx, uint32_t dma_addr, uint8_t *dst, uint32_t len)
{
(void) ctx;
return cia_dma_rd (dma_addr, dst, len) ? true : false;
}

static bool sym_cb_dma_write (void *ctx, uint32_t dma_addr, const uint8_t *src, uint32_t len)
{
(void) ctx;
return cia_dma_wr (dma_addr, src, len) ? true : false;
}

static void sym_cb_set_irq (void *ctx, bool level)
{
(void) ctx;
pyxis_set_pci_irq (g_sym_cfg[0x3C], tl_slot_to_irq (g_sym_dev, 0u),
                   &g_sym_asserted_irq, level ? TRUE : FALSE);
}

static uint32 sym_cfg_u32 (uint32 off)
{
return (uint32) g_sym_cfg[off] |
       ((uint32) g_sym_cfg[off + 1u] << 8) |
       ((uint32) g_sym_cfg[off + 2u] << 16) |
       ((uint32) g_sym_cfg[off + 3u] << 24);
}

static void sym_set_cfg_u32 (uint32 off, uint32 v)
{
g_sym_cfg[off + 0u] = (uint8) (v & 0xFFu);
g_sym_cfg[off + 1u] = (uint8) ((v >> 8) & 0xFFu);
g_sym_cfg[off + 2u] = (uint8) ((v >> 16) & 0xFFu);
g_sym_cfg[off + 3u] = (uint8) ((v >> 24) & 0xFFu);
}

static void sym_sync_ram_bar (void)
{
uint32 bar2 = sym_cfg_u32 (0x18u) & ~0xFu;
bool en = ((g_sym_cfg[0x04] & 0x02u) != 0u) && (bar2 != 0u) && (bar2 != 0xFFFFF000u);
simh_53c8xx_set_ram_bar (&g_sym_hba, bar2, en);
}

static void sym_init_pci_cfg (void)
{
memset (g_sym_cfg, 0, sizeof (g_sym_cfg));
g_sym_cfg[0x00] = (uint8) (SIMH_53C8XX_PCI_VID & 0xFFu);
g_sym_cfg[0x01] = (uint8) (SIMH_53C8XX_PCI_VID >> 8);
g_sym_cfg[0x02] = (uint8) (SIMH_53C8XX_PCI_DID_875 & 0xFFu);
g_sym_cfg[0x03] = (uint8) (SIMH_53C8XX_PCI_DID_875 >> 8);
g_sym_cfg[0x04] = 0x07u;                                /* I/O + MEM + BusMaster */
g_sym_cfg[0x06] = 0x00u; g_sym_cfg[0x07] = 0x02u;       /* Medium DEVSEL */
g_sym_cfg[0x08] = SIMH_53C8XX_PCI_REV_875;
g_sym_cfg[0x0A] = 0x00u; g_sym_cfg[0x0B] = 0x01u;       /* Mass storage / SCSI */
sym_set_cfg_u32 (0x10u, SYM_BAR0_DEF | 1u);
sym_set_cfg_u32 (0x14u, SYM_BAR1_DEF);
sym_set_cfg_u32 (0x18u, SYM_BAR2_DEF);
g_sym_cfg[0x2C] = (uint8) (SIMH_53C8XX_PCI_SUBVID & 0xFFu);
g_sym_cfg[0x2D] = (uint8) (SIMH_53C8XX_PCI_SUBVID >> 8);
g_sym_cfg[0x2E] = (uint8) (SIMH_53C8XX_PCI_SUBID & 0xFFu);
g_sym_cfg[0x2F] = (uint8) (SIMH_53C8XX_PCI_SUBID >> 8);
g_sym_cfg[0x3C] = (uint8) TL_IRQ_SYM;
g_sym_cfg[0x3D] = 0x01u;                                /* INTA# */
}

static void sym_ensure_init (void)
{
uint32 t;
const char *tr;
SIMH_53C8XX_BUS bus;
if (g_sym_inited)
    return;
memset (&bus, 0, sizeof (bus));
bus.ctx = NULL;
bus.dma_read = sym_cb_dma_read;
bus.dma_write = sym_cb_dma_write;
bus.set_irq = sym_cb_set_irq;
for (t = 0u; t < SIMH_53C8XX_MAX_TARGETS; t++)
    bus.targets[t] = &g_sym_devs[t];
(void) simh_53c8xx_init (&g_sym_hba, &bus, 0);
sym_init_pci_cfg ();
sym_sync_ram_bar ();
tr = getenv ("SIMH_TRACE_53C8XX");
if (tr && tr[0] != '\0' && tr[0] != '0')
    simh_53c8xx_set_trace (&g_sym_hba, true);
g_sym_inited = TRUE;
}

static uint32 sym_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit)
{
uint32 r = reg & 0xFCu, v;
*hit = FALSE;
if (!sym_is_enabled () || bus != g_sym_bus || slot != g_sym_dev || func != 0u)
    return 0xFFFFFFFFu;
sym_ensure_init ();
*hit = TRUE;
v = sym_cfg_u32 (r) >> ((reg & 3u) * 8u);
if (lnt == L_BYTE) return v & 0xFFu;
if (lnt == L_WORD) return v & 0xFFFFu;
return v;
}

static void sym_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 r = reg & 0xFCu;
*hit = FALSE;
if (!sym_is_enabled () || bus != g_sym_bus || slot != g_sym_dev || func != 0u)
    return;
sym_ensure_init ();
*hit = TRUE;
if (lnt == L_LONG && val == 0xFFFFFFFFu) {
    if (r == 0x10u) { sym_set_cfg_u32 (0x10u, 0xFFFFFF01u); return; }
    if (r == 0x14u) { sym_set_cfg_u32 (0x14u, 0xFFFFFF00u); return; }
    if (r == 0x18u) { sym_set_cfg_u32 (0x18u, 0xFFFFF000u); sym_sync_ram_bar (); return; }
    }
alpha_pci_cfg_wr_bytes (g_sym_cfg, reg, val, lnt, 0x30u, 0x33u);
if (r == 0x10u) g_sym_cfg[0x10] = (uint8) ((g_sym_cfg[0x10] & 0x00u) | 0x01u);
if (r == 0x14u) g_sym_cfg[0x14] = 0x00u;
if (r == 0x18u) { g_sym_cfg[0x18] = 0x00u; g_sym_cfg[0x19] &= 0xF0u; }
if (r == 0x04u || r == 0x18u) sym_sync_ram_bar ();
}

static uint32 sym_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 bar0, nbytes;
*hit = FALSE;
if (!sym_is_enabled () || (g_sym_cfg[0x04] & 0x01u) == 0u)
    return 0xFFFFFFFFu;
sym_ensure_init ();
bar0 = sym_cfg_u32 (0x10u) & ~0xFFu;
if (bar0 == 0u || bar0 == 0xFFFFFF00u || port < bar0 || port >= (bar0 + SIMH_53C8XX_REG_SIZE))
    return 0xFFFFFFFFu;
*hit = TRUE;
nbytes = (lnt == L_BYTE) ? 1u : ((lnt == L_WORD) ? 2u : 4u);
return simh_53c8xx_read_le (&g_sym_hba, port - bar0, nbytes);
}

static void sym_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 bar0, nbytes;
*hit = FALSE;
if (!sym_is_enabled () || (g_sym_cfg[0x04] & 0x01u) == 0u)
    return;
sym_ensure_init ();
bar0 = sym_cfg_u32 (0x10u) & ~0xFFu;
if (bar0 == 0u || bar0 == 0xFFFFFF00u || port < bar0 || port >= (bar0 + SIMH_53C8XX_REG_SIZE))
    return;
*hit = TRUE;
nbytes = (lnt == L_BYTE) ? 1u : ((lnt == L_WORD) ? 2u : 4u);
simh_53c8xx_write_le (&g_sym_hba, port - bar0, nbytes, val);
}

static uint32 sym_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit)
{
uint32 bar1, bar2, nbytes, i, v = 0u;
*hit = FALSE;
if (!sym_is_enabled () || (g_sym_cfg[0x04] & 0x02u) == 0u)
    return 0xFFFFFFFFu;
sym_ensure_init ();
nbytes = (lnt == L_BYTE) ? 1u : ((lnt == L_WORD) ? 2u : 4u);
bar1 = sym_cfg_u32 (0x14u) & ~0xFFu;
if (bar1 != 0u && bar1 != 0xFFFFFF00u && addr >= bar1 && addr < (bar1 + SIMH_53C8XX_REG_SIZE)) {
    *hit = TRUE;
    return simh_53c8xx_read_le (&g_sym_hba, addr - bar1, nbytes);
    }
bar2 = sym_cfg_u32 (0x18u) & ~0xFFFu;
if (bar2 != 0u && bar2 != 0xFFFFF000u && addr >= bar2 && addr < (bar2 + SIMH_53C8XX_RAM_SIZE)) {
    *hit = TRUE;
    for (i = 0u; i < nbytes; i++)
        v |= ((uint32) simh_53c8xx_ram_read_byte (&g_sym_hba, (addr - bar2) + i)) << (i * 8u);
    return v;
    }
return 0xFFFFFFFFu;
}

static void sym_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 bar1, bar2, nbytes, i;
*hit = FALSE;
if (!sym_is_enabled () || (g_sym_cfg[0x04] & 0x02u) == 0u)
    return;
sym_ensure_init ();
nbytes = (lnt == L_BYTE) ? 1u : ((lnt == L_WORD) ? 2u : 4u);
bar1 = sym_cfg_u32 (0x14u) & ~0xFFu;
if (bar1 != 0u && bar1 != 0xFFFFFF00u && addr >= bar1 && addr < (bar1 + SIMH_53C8XX_REG_SIZE)) {
    *hit = TRUE;
    simh_53c8xx_write_le (&g_sym_hba, addr - bar1, nbytes, val);
    return;
    }
bar2 = sym_cfg_u32 (0x18u) & ~0xFFFu;
if (bar2 != 0u && bar2 != 0xFFFFF000u && addr >= bar2 && addr < (bar2 + SIMH_53C8XX_RAM_SIZE)) {
    *hit = TRUE;
    for (i = 0u; i < nbytes; i++)
        simh_53c8xx_ram_write_byte (&g_sym_hba, (addr - bar2) + i, (uint8) ((val >> (i * 8u)) & 0xFFu));
    return;
    }
}

/* Direct SRM CCB byte accessors for DKB* (53C875 targets) */
t_bool turbolaser_sym_read_bytes (uint32 tid, t_offset byte_off, uint8 *buf, uint32 len, uint32 *bytes_read)
{
int rc;
if (tid >= SIMH_53C8XX_MAX_TARGETS || !g_sym_devs[tid].present ||
    g_sym_devs[tid].blk_id == SIMH_BLKIO_INVALID_ID)
    return FALSE;
rc = simh_blkio_read_sync (g_sym_devs[tid].blk_id, (uint64_t) byte_off, len, buf);
if (rc != 0)
    return FALSE;
if (bytes_read)
    *bytes_read = len;
return TRUE;
}

t_bool turbolaser_sym_write_bytes (uint32 tid, t_offset byte_off, const uint8 *buf, uint32 len, uint32 *bytes_written)
{
int rc;
if (tid >= SIMH_53C8XX_MAX_TARGETS || !g_sym_devs[tid].present ||
    g_sym_devs[tid].read_only || g_sym_devs[tid].blk_id == SIMH_BLKIO_INVALID_ID)
    return FALSE;
rc = simh_blkio_write_sync (g_sym_devs[tid].blk_id, (uint64_t) byte_off, len, buf);
if (rc != 0)
    return FALSE;
if (bytes_written)
    *bytes_written = len;
return TRUE;
}

static t_stat sym_attach_common (UNIT *uptr, CONST char *cptr, uint32 tid, SIMH_SCSI_PRESET preset)
{
t_stat r;
int fd;
uint64_t size_bytes = 0u;
uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
bool ro, is_tape, is_zblk = false;
char serial[17];

sym_ensure_init ();
sym_ensure_blkio ();
if (!uptr || !cptr)
    return SCPE_ARG;
if (g_sym_devs[tid].present && g_sym_devs[tid].blk_id != SIMH_BLKIO_INVALID_ID) {
    (void) simh_blkio_drain_target (g_sym_devs[tid].blk_id);
    simh_blkio_close (g_sym_devs[tid].blk_id);
    memset (&g_sym_devs[tid], 0, sizeof (g_sym_devs[tid]));
    }
r = attach_unit (uptr, cptr);
if (r != SCPE_OK)
    return r;
ro = ((uptr->flags & UNIT_RO) != 0) || (preset == SIMH_SCSI_DEC_RRD46);
is_tape = sym_preset_is_tape (preset) ? true : false;
fd = fileno (uptr->fileref);
if (fd < 0) {
    detach_unit (uptr);
    return SCPE_IOERR;
    }
#if defined(_WIN32)
{
    HANDLE h = (HANDLE) _get_osfhandle (fd);
    LARGE_INTEGER li;
    if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx (h, &li)) {
        detach_unit (uptr);
        return SCPE_IOERR;
        }
    size_bytes = (li.QuadPart > 0) ? (uint64_t) li.QuadPart : 0u;
}
#else
{
    struct stat st;
    if (fstat (fd, &st) != 0) {
        detach_unit (uptr);
        return SCPE_IOERR;
        }
    size_bytes = (st.st_size > 0) ? (uint64_t) st.st_size : 0u;
}
#endif
if (simh_zblk_open_auto_fd (fd, size_bytes, is_tape, ro, &blk_id, &is_zblk) != 0) {
    detach_unit (uptr);
    return SCPE_IOERR;
    }
if (is_zblk && !is_tape)
    size_bytes = simh_blkio_get_capacity (blk_id);
uptr->capac = (t_addr) size_bytes;
uptr->u3 = (preset == SIMH_SCSI_DEC_RRD46) ? 1 : 0;
uptr->u4 = is_tape ? 1 : 0;
simh_proto_scsi_format_serial (serial, sizeof (serial), "AL", g_sym_dev, tid, (uint32_t) preset);
simh_proto_scsi_init_dev (&g_sym_devs[tid], preset, blk_id, size_bytes, ro, serial);
return SCPE_OK;
}

static t_stat sym_detach_common (UNIT *uptr, uint32 tid)
{
if (!uptr)
    return SCPE_ARG;
if (g_sym_devs[tid].present && g_sym_devs[tid].blk_id != SIMH_BLKIO_INVALID_ID) {
    (void) simh_blkio_drain_target (g_sym_devs[tid].blk_id);
    simh_blkio_close (g_sym_devs[tid].blk_id);
    memset (&g_sym_devs[tid], 0, sizeof (g_sym_devs[tid]));
    }
uptr->u3 = 0;
uptr->u4 = 0;
return detach_unit (uptr);
}

static t_stat sym_attach (UNIT *uptr, CONST char *cptr)
{
uint32 idx = (uint32) (uptr - sym_dev.units);
if (idx >= SYM_NUM_UNITS)
    return SCPE_ARG;
if (idx == SYM_INITIATOR_ID) {
    sim_printf ("SYM%u is reserved as the 53C875 initiator ID %u\n", idx, SYM_INITIATOR_ID);
    return SCPE_NOATT;
    }
if ((idx == 8u || idx == 9u) && (symt_dev.units[idx - 8u].flags & UNIT_ATT) != 0) {
    sim_printf ("Target ID %u is already attached on SYMT%u\n", idx, idx - 8u);
    return SCPE_ARG;
    }
return sym_attach_common (uptr, cptr, idx, g_sym_unit_presets[idx]);
}

static t_stat sym_detach (UNIT *uptr)
{
uint32 idx = (uint32) (uptr - sym_dev.units);
if (idx >= SYM_NUM_UNITS)
    return SCPE_ARG;
if (idx == SYM_INITIATOR_ID)
    return SCPE_NOATT;
return sym_detach_common (uptr, idx);
}

static t_stat symt_attach (UNIT *uptr, CONST char *cptr)
{
uint32 idx = (uint32) (uptr - symt_dev.units);
uint32 tid = 8u + idx;
if (idx >= SYM_NUM_TAPES)
    return SCPE_ARG;
if ((sym_dev.units[tid].flags & UNIT_ATT) != 0) {
    sim_printf ("Target ID %u is already attached on SYM%u\n", tid, tid);
    return SCPE_ARG;
    }
return sym_attach_common (uptr, cptr, tid, g_sym_tape_presets[idx]);
}

static t_stat symt_detach (UNIT *uptr)
{
uint32 idx = (uint32) (uptr - symt_dev.units);
if (idx >= SYM_NUM_TAPES)
    return SCPE_ARG;
return sym_detach_common (uptr, 8u + idx);
}

static t_stat sym_reset (DEVICE *dptr)
{
uint32 t;
(void) dptr;
sym_ensure_init ();
for (t = 0u; t < SIMH_53C8XX_MAX_TARGETS; t++) {
    if (g_sym_devs[t].present && g_sym_devs[t].blk_id != SIMH_BLKIO_INVALID_ID) {
        (void) simh_blkio_drain_target (g_sym_devs[t].blk_id);
        if (g_sym_devs[t].dev_type == 0x01u) {
            void *tctx = NULL;
            const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops (g_sym_devs[t].blk_id, &tctx);
            if (tops && tops->rewind)
                (void) tops->rewind (tctx);
            g_sym_devs[t].tape_pos_bytes = 0u;
            g_sym_devs[t].tape_file_no = 0u;
            g_sym_devs[t].tape_eom = false;
            g_sym_devs[t].sense_filemark = false;
            }
        }
    }
simh_53c8xx_reset (&g_sym_hba);
sym_init_pci_cfg ();
sym_sync_ram_bar ();
g_sym_asserted_irq = 64u;
return SCPE_OK;
}

static t_stat symt_reset (DEVICE *dptr)
{
uint32 i;
(void) dptr;
sym_ensure_init ();
for (i = 0u; i < SYM_NUM_TAPES; i++) {
    uint32 tid = 8u + i;
    if ((symt_dev.units[i].flags & UNIT_ATT) != 0 &&
        g_sym_devs[tid].present && g_sym_devs[tid].dev_type == 0x01u) {
        void *tctx = NULL;
        const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops (g_sym_devs[tid].blk_id, &tctx);
        if (tops && tops->rewind) {
            (void) simh_blkio_drain_target (g_sym_devs[tid].blk_id);
            (void) tops->rewind (tctx);
            }
        g_sym_devs[tid].tape_pos_bytes = 0u;
        g_sym_devs[tid].tape_file_no = 0u;
        g_sym_devs[tid].tape_eom = false;
        g_sym_devs[tid].sense_filemark = false;
        }
    }
return SCPE_OK;
}

static t_stat sym_set_slot (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
unsigned int bus = 0u, dev = 0u;
uint32 mb = 0u, md = TL_SLOT_MSER;
(void) uptr; (void) val; (void) desc;
if (!cptr || sscanf (cptr, "%u:%u", &bus, &dev) != 2)
    return SCPE_ARG;
if (bus != 0u || dev == 0u || dev >= 32u)
    return SCPE_ARG;
if (dev == TL_SLOT_ISP || dev == TL_SLOT_TULIP0)
    return SCPE_ARG;
if (alpha_mser_is_enabled ()) {
    alpha_mser_get_slot (&mb, &md);
    if (bus == mb && dev == md)
        return SCPE_ARG;
    }
g_sym_bus = (uint32) bus;
g_sym_dev = (uint32) dev;
dwlpb_hoses[0].dev_present_valid = FALSE;
sym_ensure_init ();
return SCPE_OK;
}

static t_stat sym_show_slot (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
sym_ensure_init ();
fprintf (st, "%s slot=%u:%u (BAR0=0x%04X BAR1=0x%08X BAR2=0x%08X IRQ=%u)",
         sym_is_enabled () ? "enabled" : "disabled",
         g_sym_bus, g_sym_dev,
         sym_cfg_u32 (0x10u) & ~0xFFu,
         sym_cfg_u32 (0x14u) & ~0xFFu,
         sym_cfg_u32 (0x18u) & ~0xFFFu,
         g_sym_cfg[0x3C]);
return SCPE_OK;
}

static t_stat sym_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 idx = (uint32) (uptr - sym_dev.units);
SIMH_SCSI_PRESET preset;
(void) val; (void) desc;
if (idx >= SYM_NUM_UNITS)
    return SCPE_ARG;
if (idx == SYM_INITIATOR_ID) {
    sim_printf ("SYM%u is reserved as the 53C875 initiator ID %u\n", idx, SYM_INITIATOR_ID);
    return SCPE_NOATT;
    }
if (!cptr || !simh_proto_scsi_preset_by_name (cptr, &preset))
    return SCPE_ARG;
g_sym_unit_presets[idx] = preset;
if ((uptr->flags & UNIT_ATT) != 0 && g_sym_devs[idx].present) {
    char serial[17];
    bool is_tape = sym_preset_is_tape (preset) ? true : false;
    bool ro = ((uptr->flags & UNIT_RO) != 0) || (preset == SIMH_SCSI_DEC_RRD46);
    uint32_t blk_id = g_sym_devs[idx].blk_id;
    uint64_t size_bytes = simh_blkio_get_capacity (blk_id);
    uptr->u3 = (preset == SIMH_SCSI_DEC_RRD46) ? 1 : 0;
    uptr->u4 = is_tape ? 1 : 0;
    simh_proto_scsi_format_serial (serial, sizeof (serial), "AL", g_sym_dev, idx, (uint32_t) preset);
    simh_proto_scsi_init_dev (&g_sym_devs[idx], preset, blk_id, size_bytes, ro, serial);
    }
return SCPE_OK;
}

static t_stat sym_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 idx = (uint32) (uptr - sym_dev.units);
(void) val; (void) desc;
if (idx >= SYM_NUM_UNITS)
    return SCPE_ARG;
if (idx == SYM_INITIATOR_ID) {
    fprintf (st, "initiator (ID %u)", SYM_INITIATOR_ID);
    return SCPE_OK;
    }
fprintf (st, "model=%s", simh_proto_scsi_preset_name (g_sym_unit_presets[idx]));
return SCPE_OK;
}

static t_stat symt_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 idx = (uint32) (uptr - symt_dev.units);
uint32 tid = 8u + idx;
SIMH_SCSI_PRESET preset;
(void) val; (void) desc;
if (idx >= SYM_NUM_TAPES || !cptr || !simh_proto_scsi_preset_by_name (cptr, &preset))
    return SCPE_ARG;
if (!sym_preset_is_tape (preset))
    return SCPE_ARG;
g_sym_tape_presets[idx] = preset;
if ((uptr->flags & UNIT_ATT) != 0 && g_sym_devs[tid].present) {
    char serial[17];
    bool ro = ((uptr->flags & UNIT_RO) != 0);
    uint32_t blk_id = g_sym_devs[tid].blk_id;
    uint64_t size_bytes = simh_blkio_get_capacity (blk_id);
    simh_proto_scsi_format_serial (serial, sizeof (serial), "AL", g_sym_dev, tid, (uint32_t) preset);
    simh_proto_scsi_init_dev (&g_sym_devs[tid], preset, blk_id, size_bytes, ro, serial);
    }
return SCPE_OK;
}

static t_stat symt_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 idx = (uint32) (uptr - symt_dev.units);
(void) val; (void) desc;
if (idx >= SYM_NUM_TAPES)
    return SCPE_ARG;
fprintf (st, "model=%s", simh_proto_scsi_preset_name (g_sym_tape_presets[idx]));
return SCPE_OK;
}

static const char *sym_description (DEVICE *dptr)
{
(void) dptr;
return "Symbios 53C875 PCI Wide UltraSCSI HBA (KZPCA, 1000:000F, 15 targets)";
}

static const char *symt_description (DEVICE *dptr)
{
(void) dptr;
return "SCSI-2 Sequential Tape Drives (53C875 wide targets 8..9)";
}

static MTAB sym_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "SLOT",  "SLOT=<hose>:<dev>",
      &sym_set_slot, &sym_show_slot, NULL, "Set PCI slot <hose>:<dev> (default 0:3)" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL=<preset>",
      &sym_set_model, &sym_show_model, NULL, "Set DEC SCSI identity preset" },
    { 0 }
    };

static MTAB symt_mod[] = {
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL=<preset>",
      &symt_set_model, &symt_show_model, NULL, "Set DEC SCSI tape preset (TZ88/TZ89/TLZ06)" },
    { 0 }
    };

static UNIT sym_units[SYM_NUM_UNITS] = {
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) }
    };

static UNIT symt_units[SYM_NUM_TAPES] = {
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE, 0) }
    };

/* Enabled by default on TurboLaser (no DEV_DIS on parent or companion tape) */
DEVICE sym_dev = {
    "SYM", sym_units, NULL, sym_mod,
    SYM_NUM_UNITS, 16, 32, 4, 16, 32,
    NULL, NULL, &sym_reset,
    NULL, &sym_attach, &sym_detach,
    NULL, DEV_DISABLE, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &sym_description
    };

DEVICE symt_dev = {
    "SYMT", symt_units, NULL, symt_mod,
    SYM_NUM_TAPES, 16, 32, 4, 16, 32,
    NULL, NULL, &symt_reset,
    NULL, &symt_attach, &symt_detach,
    NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &symt_description
    };

/* ======================================================================
   5. PCI Config / I/O / Memory Dispatch & Sparse/Dense Decoder [DWLPB-TM]
   ====================================================================== */

static void dwlpb_sparse_decode (t_uint64 off, uint32 *pci_addr, uint32 *lane, uint32 *lnt)
{
uint32 size_code = (uint32) ((off >> 3) & 3u);
uint32 addr = (uint32) (off >> 5);
uint32 l = 0u;
if (size_code == 0u) {
    *lnt = L_BYTE;
    l = addr & 3u;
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

uint32 turbolaser_pci_cfg_probe (uint32 hose, uint32 slot, uint32 func, uint32 reg, uint32 lnt)
{
uint32 r = reg & 0xFCu;
t_bool hit = FALSE;
uint32 v = 0xFFFFFFFFu;
uint32 mb = 0u, md = TL_SLOT_MSER;

if (hose != 0u || !dwlpb_hoses[0].present)
    return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);

if (slot == TL_SLOT_ISP && func == 0u) {
    v = (uint32) isp_cfg[r] | ((uint32) isp_cfg[r + 1u] << 8) |
        ((uint32) isp_cfg[r + 2u] << 16) | ((uint32) isp_cfg[r + 3u] << 24);
    v >>= (reg & 3u) * 8u;
    if (lnt == L_BYTE) return v & 0xFFu;
    if (lnt == L_WORD) return v & 0xFFFFu;
    return v;
    }
v = sym_pci_cfg_rd (hose, slot, func, reg, lnt, &hit);
if (hit) return v;
v = tu_pci_cfg_rd (hose, slot, func, reg, lnt, &hit);
if (hit) return v;
if (alpha_mser_is_enabled ()) {
    alpha_mser_get_slot (&mb, &md);
    if (hose == mb && slot == md && func == 0u)
        return alpha_mser_cfg_rd (reg, lnt);
    }
return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);
}

static void dwlpb_pci_cfg_wr (uint32 hose, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
uint32 mb = 0u, md = TL_SLOT_MSER;

if (hose != 0u || !dwlpb_hoses[0].present)
    return;

if (slot == TL_SLOT_ISP && func == 0u) {
    uint32 r = reg & 0xFCu;
    if (r == 0x10u && val == 0xFFFFFFFFu) {
        isp_cfg[0x10] = 0x01u; isp_cfg[0x11] = 0xFFu; isp_cfg[0x12] = 0xFFu; isp_cfg[0x13] = 0xFFu;
        return;
        }
    if (r == 0x14u && val == 0xFFFFFFFFu) {
        isp_cfg[0x14] = 0x00u; isp_cfg[0x15] = 0xF0u; isp_cfg[0x16] = 0xFFu; isp_cfg[0x17] = 0xFFu;
        return;
        }
    alpha_pci_cfg_wr_bytes (isp_cfg, reg, val, lnt, 0x30u, 0x33u);
    /* P0-6: Mask BAR low bits cleanly so OS writes cannot flip I/O vs MEM type */
    if (r == 0x10u) isp_cfg[0x10] = 0x01u;
    if (r == 0x14u) { isp_cfg[0x14] = 0x00u; isp_cfg[0x15] &= 0xF0u; }
    return;
    }
sym_pci_cfg_wr (hose, slot, func, reg, val, lnt, &hit);
if (hit) return;
tu_pci_cfg_wr (hose, slot, func, reg, val, lnt, &hit);
if (hit) return;
if (alpha_mser_is_enabled ()) {
    alpha_mser_get_slot (&mb, &md);
    if (hose == mb && slot == md && func == 0u) {
        alpha_mser_cfg_wr (reg, val, lnt);
        return;
        }
    }
}

static uint32 dwlpb_pci_io_rd (uint32 hose, uint32 port, uint32 lnt)
{
t_bool hit = FALSE;
uint32 v, ib0;
if (hose != 0u || !dwlpb_hoses[0].present)
    return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);

/* Legacy KFTIA/EISA COM1 (0x3F8..0x3FF) / COM2 (0x2F8..0x2FF) -> GBUS UARTs */
if (port >= 0x3F8u && port <= 0x3FFu)
    return (uint32) turbolaser_gbus_com_rd (0u, port - 0x3F8u);
if (port >= 0x2F8u && port <= 0x2FFu)
    return (uint32) turbolaser_gbus_com_rd (1u, port - 0x2F8u);

ib0 = alpha_isp_bar0 (&tl_isp);
if (ib0 != 0u && port >= ib0 && port < (ib0 + 0x100u)) {
    uint32 off = port - ib0;
    if (lnt == L_LONG)
        return (uint32) alpha_isp_reg_rd16 (&tl_isp, off) |
               ((uint32) alpha_isp_reg_rd16 (&tl_isp, off + 2u) << 16);
    {
        uint16 r = alpha_isp_reg_rd16 (&tl_isp, off);
        return (lnt == L_BYTE) ? ((port & 1u) ? (uint32) (r >> 8) : (uint32) (r & 0xFFu)) : (uint32) r;
    }
    }
v = sym_pci_io_rd (port, lnt, &hit);
if (hit) return v;
v = tu_pci_io_rd (port, lnt, &hit);
if (hit) return v;
v = alpha_mser_io_rd (port, lnt, &hit);
if (hit) return v;
return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);
}

static void dwlpb_pci_io_wr (uint32 hose, uint32 port, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
uint32 ib0;
if (hose != 0u || !dwlpb_hoses[0].present)
    return;

/* Legacy KFTIA/EISA COM1 (0x3F8..0x3FF) / COM2 (0x2F8..0x2FF) -> GBUS UARTs */
if (port >= 0x3F8u && port <= 0x3FFu) {
    turbolaser_gbus_com_wr (0u, port - 0x3F8u, (uint8) (val & 0xFFu));
    return;
    }
if (port >= 0x2F8u && port <= 0x2FFu) {
    turbolaser_gbus_com_wr (1u, port - 0x2F8u, (uint8) (val & 0xFFu));
    return;
    }

ib0 = alpha_isp_bar0 (&tl_isp);
if (ib0 != 0u && port >= ib0 && port < (ib0 + 0x100u)) {
    uint32 off = port - ib0;
    if (lnt == L_LONG) {
        alpha_isp_reg_wr16 (&tl_isp, off, (uint16) val);
        alpha_isp_reg_wr16 (&tl_isp, off + 2u, (uint16) (val >> 16));
        }
    else {
        alpha_isp_reg_wr16 (&tl_isp, off, (uint16) val);
        }
    return;
    }
sym_pci_io_wr (port, val, lnt, &hit);
if (hit) return;
tu_pci_io_wr (port, val, lnt, &hit);
if (hit) return;
alpha_mser_io_wr (port, val, lnt, &hit);
}

static uint32 dwlpb_pci_mem_rd (uint32 hose, uint32 pci_addr, uint32 lnt)
{
t_bool hit = FALSE;
uint32 v, ib1;
if (hose != 0u || !dwlpb_hoses[0].present)
    return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);

ib1 = alpha_isp_bar1 (&tl_isp);
if (ib1 != 0u && pci_addr >= ib1 && pci_addr < (ib1 + 0x1000u)) {
    uint32 off = pci_addr - ib1;
    if (lnt == L_LONG)
        return (uint32) alpha_isp_reg_rd16 (&tl_isp, off) |
               ((uint32) alpha_isp_reg_rd16 (&tl_isp, off + 2u) << 16);
    return (uint32) alpha_isp_reg_rd16 (&tl_isp, off);
    }
v = sym_pci_mem_rd (pci_addr, lnt, &hit);
if (hit) return v;
v = tu_pci_mem_rd (pci_addr, lnt, &hit);
if (hit) return v;
return (lnt == L_BYTE) ? 0xFFu : ((lnt == L_WORD) ? 0xFFFFu : 0xFFFFFFFFu);
}

static void dwlpb_pci_mem_wr (uint32 hose, uint32 pci_addr, uint32 val, uint32 lnt)
{
t_bool hit = FALSE;
uint32 ib1;
if (hose != 0u || !dwlpb_hoses[0].present)
    return;

ib1 = alpha_isp_bar1 (&tl_isp);
if (ib1 != 0u && pci_addr >= ib1 && pci_addr < (ib1 + 0x1000u)) {
    uint32 off = pci_addr - ib1;
    if (lnt == L_LONG) {
        alpha_isp_reg_wr16 (&tl_isp, off, (uint16) val);
        alpha_isp_reg_wr16 (&tl_isp, off + 2u, (uint16) (val >> 16));
        }
    else {
        alpha_isp_reg_wr16 (&tl_isp, off, (uint16) val);
        }
    return;
    }
sym_pci_mem_wr (pci_addr, val, lnt, &hit);
if (hit) return;
tu_pci_mem_wr (pci_addr, val, lnt, &hit);
}

static uint32 dwlpb_dev_present_mask (uint32 hose)
{
uint32 mask = 0u, slot;
if (hose != 0u || !dwlpb_hoses[0].present)
    return 0u;
/* P2-6: Cache populated slot mask to avoid 32 config probes per CSR read */
if (dwlpb_hoses[hose].dev_present_valid)
    return dwlpb_hoses[hose].dev_present_cache;
for (slot = 0u; slot < 32u; slot++) {
    uint32 id = turbolaser_pci_cfg_probe (hose, slot, 0u, 0x00u, L_LONG);
    if (id != 0xFFFFFFFFu && (id & 0xFFFFu) != 0xFFFFu)
        mask |= (1u << slot);
    }
dwlpb_hoses[hose].dev_present_cache = mask;
dwlpb_hoses[hose].dev_present_valid = TRUE;
return mask;
}

/* Compute real DWLPX PCIA_PRESENT slot occupancy bits (2 bits per slot) [DWLPB-TM] */
static uint32 dwlpx_present_reg (uint32 hose)
{
uint32 mask = dwlpb_dev_present_mask (hose);
uint32 val = 0x02000000u;                               /* REVSHIFT 25 = rev 1 */
uint32 slot;
if (hose != 0u || !dwlpb_hoses[0].present)
    return 0u;
for (slot = 0u; slot < 12u; slot++) {
    if ((mask & (1u << slot)) != 0u) {
        uint32 hpc = slot >> 2;
        uint32 subslot = slot & 3u;
        val |= (1u << ((hpc << 3) + (subslot << 1)));   /* slot populated */
        }
    }
return val;
}

static uint32 dwlpb_hpc_csr_rd (uint32 hose, uint32 roff, t_uint64 *val64)
{
DWLPB_HOSE *h = &dwlpb_hoses[hose];
DWLPX_HPC *hp = &h->hpc[0];
if (roff >= DWLPB_SG_SRAM_OFF && roff < DWLPB_SG_SRAM_END) {
    uint32 idx = (roff - DWLPB_SG_SRAM_OFF) >> 3;
    *val64 = h->sg_sram[idx];
    return 1u;
    }
if (roff >= PCIA_WIN_BASE && roff < (PCIA_WIN_BASE + 4u * PCIA_WIN_STRIDE)) {
    uint32 w = (roff - PCIA_WIN_BASE) / PCIA_WIN_STRIDE;
    uint32 r = (roff - PCIA_WIN_BASE) % PCIA_WIN_STRIDE;
    if (w < 3u) {
        if (r == 0x00u)      *val64 = (t_uint64) hp->w_base[w];
        else if (r == 0x40u) *val64 = (t_uint64) hp->w_mask[w];
        else if (r == 0x80u) *val64 = (t_uint64) hp->t_base[w];
        else                 *val64 = 0ULL;
        }
    else {
        if (r == 0x00u)      *val64 = (t_uint64) h->w3_base;
        else if (r == 0x40u) *val64 = (t_uint64) h->w3_mask;
        else if (r == 0x80u) *val64 = (t_uint64) h->w3_tbase;
        else                 *val64 = 0ULL;
        }
    return 1u;
    }
switch (roff) {
    case PCIA_PRESENT:     *val64 = (t_uint64) dwlpx_present_reg (hose); break;
    case PCIA_CTL:         *val64 = (t_uint64) hp->ctl; break;
    case PCIA_ERR:         *val64 = (t_uint64) hp->err; break;
    case PCIA_IMASK:       *val64 = (t_uint64) (hp->imask | (h->hpc[1].imask << 16)); break;
    case PCIA_IRR:         *val64 = (t_uint64) (hp->irr | (h->hpc[1].irr << 16)); break;
    case PCIA_EOI:         *val64 = 0ULL; break;
    case PCIA_HAE_MEM:     *val64 = (t_uint64) h->compact_hae_mem; break;
    case PCIA_DEV_PRESENT: *val64 = (t_uint64) dwlpb_dev_present_mask (hose); break;
    case PCIA_IACK:        *val64 = (t_uint64) dwlpx_iack_vector (hose); break;
    default:               *val64 = 0ULL; break;
    }
return 1u;
}

static void dwlpb_hpc_csr_wr (uint32 hose, uint32 roff, t_uint64 dat)
{
DWLPB_HOSE *h = &dwlpb_hoses[hose];
DWLPX_HPC *hp = &h->hpc[0];
if (roff >= DWLPB_SG_SRAM_OFF && roff < DWLPB_SG_SRAM_END) {
    uint32 idx = (roff - DWLPB_SG_SRAM_OFF) >> 3;
    h->sg_sram[idx] = dat;
    return;
    }
if (roff >= PCIA_WIN_BASE && roff < (PCIA_WIN_BASE + 4u * PCIA_WIN_STRIDE)) {
    uint32 w = (roff - PCIA_WIN_BASE) / PCIA_WIN_STRIDE;
    uint32 r = (roff - PCIA_WIN_BASE) % PCIA_WIN_STRIDE;
    if (w < 3u) {
        if (r == 0x00u)      hp->w_base[w] = (uint32) dat;
        else if (r == 0x40u) hp->w_mask[w] = (uint32) dat;
        else if (r == 0x80u) hp->t_base[w] = (uint32) dat;
        }
    else {
        if (r == 0x00u)      h->w3_base = (uint32) dat;
        else if (r == 0x40u) h->w3_mask = (uint32) dat;
        else if (r == 0x80u) h->w3_tbase = (uint32) dat;
        }
    sim_debug (DWLPB_DBG_DMA, &dwlpb_dev,
               "DWLPB hose %u WIN%u reg=0x%02X <- 0x%08X\n", hose, w, r, (uint32) dat);
    return;
    }
switch (roff) {
    case PCIA_CTL:     hp->ctl = (uint32) dat; break;
    case PCIA_ERR:     hp->err &= ~((uint32) dat); break;
    case PCIA_IMASK:
        hp->imask = (uint32) dat & 0xFFFFu;
        if (((uint32) dat >> 16) != 0u)
            h->hpc[1].imask = ((uint32) dat >> 16) & 0xFFFFu;
        dwlpb_eval_irq (hose);
        break;
    case PCIA_EOI: {
        uint32 d = (uint32) dat;
        hp->irr = (hp->irr & ~(d & 0xFFFFu)) | hp->lvl;
        h->hpc[1].irr = (h->hpc[1].irr & ~((d >> 16) & 0xFFFFu)) | h->hpc[1].lvl;
        dwlpb_eval_irq (hose);
        break;
        }
    case PCIA_HAE_MEM: h->compact_hae_mem = (uint32) dat; break;
    default: break;
    }
}

t_bool turbolaser_dwlpb_read (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
t_uint64 rel;
uint32 hose, off;
DWLPB_HOSE *h;

if (pa < DWLPB_BASE || pa >= DWLPB_END)
    return FALSE;

rel  = pa - DWLPB_BASE;
hose = (uint32) (rel >> 25);
off  = (uint32) (rel & 0x01FFFFFFu);
if (hose >= DWLPB_MAX_HOSES) {
    *val = 0xFFFFFFFFFFFFFFFFULL;
    return TRUE;
    }
h = &dwlpb_hoses[hose];

if (off < DWLPB_SPARSE_MEM_END) {
    uint32 addr, lane, slnt, v;
    dwlpb_sparse_decode ((t_uint64) (off - DWLPB_SPARSE_MEM_OFF), &addr, &lane, &slnt);
    addr = (addr & 0x0003FFFFu) | (h->compact_hae_mem & 0xFFFC0000u);
    v = dwlpb_pci_mem_rd (hose, addr, slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (off >= DWLPB_DENSE_MEM_OFF && off < DWLPB_DENSE_MEM_END) {
    uint32 pci_addr = ((off - DWLPB_DENSE_MEM_OFF) & 0x003FFFFFu) | (h->compact_hae_mem & 0xFFC00000u);
    if (lnt == L_QUAD) {
        t_uint64 lo = dwlpb_pci_mem_rd (hose, pci_addr, L_LONG);
        t_uint64 hi = dwlpb_pci_mem_rd (hose, pci_addr + 4u, L_LONG);
        *val = lo | (hi << 32);
        }
    else {
        *val = (t_uint64) dwlpb_pci_mem_rd (hose, pci_addr, lnt);
        }
    return TRUE;
    }
if (off >= DWLPB_SPARSE_IO_OFF && off < DWLPB_SPARSE_IO_END) {
    uint32 port, lane, slnt, v;
    dwlpb_sparse_decode ((t_uint64) (off - DWLPB_SPARSE_IO_OFF), &port, &lane, &slnt);
    v = dwlpb_pci_io_rd (hose, port & 0x1FFFFu, slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (off >= DWLPB_SPARSE_CFG_OFF && off < DWLPB_SPARSE_CFG_END) {
    uint32 cfg_addr, lane, slnt, bus, slot, func, reg, v;
    dwlpb_sparse_decode ((t_uint64) (off - DWLPB_SPARSE_CFG_OFF), &cfg_addr, &lane, &slnt);
    bus  = (h->hpc[0].ctl & PCIA_CTL_T1CYC) ? ((cfg_addr >> 16) & 0xFFu) : hose;
    slot = (cfg_addr >> 11) & 0x1Fu;
    func = (cfg_addr >> 8) & 7u;
    reg  = cfg_addr & 0xFFu;
    v = turbolaser_pci_cfg_probe (bus, slot, func, reg, slnt);
    sim_debug (DWLPB_DBG_CFG, &dwlpb_dev,
               "DWLPB CFG RD %u:%u.%u reg=0x%02X lnt=%u -> 0x%08X\n", bus, slot, func, reg, slnt, v);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (off >= DWLPB_DENSE_IO_OFF && off < DWLPB_DENSE_IO_END) {
    *val = (t_uint64) dwlpb_pci_io_rd (hose, off - DWLPB_DENSE_IO_OFF, lnt);
    return TRUE;
    }
if (off >= DWLPB_DENSE_CFG_OFF && off < DWLPB_DENSE_CFG_END) {
    uint32 coff = off - DWLPB_DENSE_CFG_OFF;
    uint32 slot = (coff >> 11) & 0x1Fu;
    uint32 func = (coff >> 8) & 7u;
    uint32 reg  = coff & 0xFFu;
    *val = (t_uint64) turbolaser_pci_cfg_probe (hose, slot, func, reg, lnt);
    return TRUE;
    }
if (off >= DWLPB_HPC_CSR_OFF && off < DWLPB_HPC_CSR_END) {
    dwlpb_hpc_csr_rd (hose, off - DWLPB_HPC_CSR_OFF, val);
    return TRUE;
    }

*val = 0xFFFFFFFFFFFFFFFFULL;
return TRUE;
}

t_bool turbolaser_dwlpb_write (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
t_uint64 rel;
uint32 hose, off;
DWLPB_HOSE *h;

if (pa < DWLPB_BASE || pa >= DWLPB_END)
    return FALSE;

rel  = pa - DWLPB_BASE;
hose = (uint32) (rel >> 25);
off  = (uint32) (rel & 0x01FFFFFFu);
if (hose >= DWLPB_MAX_HOSES)
    return TRUE;
h = &dwlpb_hoses[hose];

if (off < DWLPB_SPARSE_MEM_END) {
    uint32 addr, lane, slnt, v;
    dwlpb_sparse_decode ((t_uint64) (off - DWLPB_SPARSE_MEM_OFF), &addr, &lane, &slnt);
    addr = (addr & 0x0003FFFFu) | (h->compact_hae_mem & 0xFFFC0000u);
    v = (uint32) (dat >> (lane * 8u));
    dwlpb_pci_mem_wr (hose, addr, v, slnt);
    return TRUE;
    }
if (off >= DWLPB_DENSE_MEM_OFF && off < DWLPB_DENSE_MEM_END) {
    uint32 pci_addr = ((off - DWLPB_DENSE_MEM_OFF) & 0x003FFFFFu) | (h->compact_hae_mem & 0xFFC00000u);
    if (lnt == L_QUAD) {
        dwlpb_pci_mem_wr (hose, pci_addr, (uint32) (dat & 0xFFFFFFFFu), L_LONG);
        dwlpb_pci_mem_wr (hose, pci_addr + 4u, (uint32) (dat >> 32), L_LONG);
        }
    else {
        dwlpb_pci_mem_wr (hose, pci_addr, (uint32) dat, lnt);
        }
    return TRUE;
    }
if (off >= DWLPB_SPARSE_IO_OFF && off < DWLPB_SPARSE_IO_END) {
    uint32 port, lane, slnt, v;
    dwlpb_sparse_decode ((t_uint64) (off - DWLPB_SPARSE_IO_OFF), &port, &lane, &slnt);
    v = (uint32) (dat >> (lane * 8u));
    dwlpb_pci_io_wr (hose, port & 0x1FFFFu, v, slnt);
    return TRUE;
    }
if (off >= DWLPB_SPARSE_CFG_OFF && off < DWLPB_SPARSE_CFG_END) {
    uint32 cfg_addr, lane, slnt, bus, slot, func, reg, v;
    dwlpb_sparse_decode ((t_uint64) (off - DWLPB_SPARSE_CFG_OFF), &cfg_addr, &lane, &slnt);
    bus  = (h->hpc[0].ctl & PCIA_CTL_T1CYC) ? ((cfg_addr >> 16) & 0xFFu) : hose;
    slot = (cfg_addr >> 11) & 0x1Fu;
    func = (cfg_addr >> 8) & 7u;
    reg  = cfg_addr & 0xFFu;
    v = (uint32) (dat >> (lane * 8u));
    sim_debug (DWLPB_DBG_CFG, &dwlpb_dev,
               "DWLPB CFG WR %u:%u.%u reg=0x%02X lnt=%u <- 0x%08X\n", bus, slot, func, reg, slnt, v);
    dwlpb_pci_cfg_wr (bus, slot, func, reg, v, slnt);
    return TRUE;
    }
if (off >= DWLPB_DENSE_IO_OFF && off < DWLPB_DENSE_IO_END) {
    dwlpb_pci_io_wr (hose, off - DWLPB_DENSE_IO_OFF, (uint32) dat, lnt);
    return TRUE;
    }
if (off >= DWLPB_DENSE_CFG_OFF && off < DWLPB_DENSE_CFG_END) {
    uint32 coff = off - DWLPB_DENSE_CFG_OFF;
    uint32 slot = (coff >> 11) & 0x1Fu;
    uint32 func = (coff >> 8) & 7u;
    uint32 reg  = coff & 0xFFu;
    dwlpb_pci_cfg_wr (hose, slot, func, reg, (uint32) dat, lnt);
    return TRUE;
    }
if (off >= DWLPB_HPC_CSR_OFF && off < DWLPB_HPC_CSR_END) {
    dwlpb_hpc_csr_wr (hose, off - DWLPB_HPC_CSR_OFF, dat);
    return TRUE;
    }
return TRUE;
}

/* ======================================================================
   5b. Native DWLPX Physical Address Window (0xC0_0000_0000..0xC3_FFFF_FFFF)
       [DWLPB-TM] [NETBSD-ALPHA] Node 8 / Hose 0:
         0xC0_0000_0000 : Dense  PCI Memory (4 GB)  [region 0]
         0xC1_0000_0000 : Sparse PCI Memory (4 GB)  [region 1]
         0xC2_0000_0000 : Sparse PCI I/O    (1 GB)  [region 2]
         0xC3_0000_0000 : Sparse PCI Type 0 Config (3 HPCs x 4 slots)
         0xC3_8000_0000 : Unified HPC 0/1/2 CSRs (stride 0x200000)
         0xC3_8080_0000 : PCIA_PRESENT, TBIT (+0xA00000), MCTL (+0xC00000)
         0xC3_8100_0000 : On-board 128 KB Scatter-Gather SRAM (stride 0x80)
   ====================================================================== */

static uint32 dwlpx_mhae (const DWLPB_HOSE *h)
{
return ((h->hpc[0].ctl >> 14) & 0x1Fu) << 27;
}

static t_bool dwlpx_decode_cfg (uint32 off, uint32 *slot, uint32 *func,
                                uint32 *reg, uint32 *lane, uint32 *slnt)
{
uint32 hpc = (off >> 22) & 3u;
uint32 sbits = (off >> 18) & 0x0Fu;
uint32 size_code = (off >> 3) & 3u;
uint32 sidx, l = (off >> 5) & 3u;
if (hpc >= DWLPX_NUM_HPCS)
    return FALSE;
if (sbits == 1u) sidx = 0u;
else if (sbits == 2u) sidx = 1u;
else if (sbits == 4u) sidx = 2u;
else if (sbits == 8u) sidx = 3u;
else return FALSE;
if (size_code == 0u) {
    *slnt = L_BYTE;
    }
else if (size_code == 1u) {
    *slnt = L_WORD;
    l &= 2u;
    }
else {
    *slnt = L_LONG;
    l = 0u;
    }
*lane = l;
*slot = hpc * 4u + sidx;
*func = (off >> 13) & 7u;
*reg  = ((off >> 5) & 0xFCu) | l;
return TRUE;
}

static uint32 dwlpx_csr_rd (uint32 hose, uint32 off)
{
DWLPB_HOSE *h = &dwlpb_hoses[hose];
uint32 hpc, r;

if (off == DWLPX_SHARED_PRESENT) return dwlpx_present_reg (hose);
if (off == DWLPX_SHARED_TBIT)    return h->tbit;
if (off == DWLPX_SHARED_MCTL)    return h->mctl;
if (off < 0x80000000u || off >= 0x80600000u)
    return 0u;

hpc = (off >> 21) & 3u;
r = off & 0x1FFFFFu;
if (hpc >= DWLPX_NUM_HPCS)
    return 0u;

if (r >= DWLPX_REG_DEVVEC_BASE && r < DWLPX_REG_DEVVEC_END) {
    uint32 subslot = (r - DWLPX_REG_DEVVEC_BASE) >> 9;
    uint32 pin = ((r - DWLPX_REG_DEVVEC_BASE) >> 7) & 3u;
    return h->hpc[hpc].devvec[subslot][pin];
    }

switch (r) {
    case DWLPX_REG_CTL:     return h->hpc[hpc].ctl;
    case DWLPX_REG_MRETRY:  return h->hpc[hpc].mretry;
    case DWLPX_REG_GPR:     return h->hpc[hpc].gpr;
    case DWLPX_REG_ERR:     return h->hpc[hpc].err;
    case DWLPX_REG_FADR:    return h->hpc[hpc].fadr;
    case DWLPX_REG_IMASK:   return h->hpc[hpc].imask;
    case DWLPX_REG_DIAG:    return h->hpc[hpc].diag;
    case DWLPX_REG_IPEND:   return h->hpc[hpc].irr & h->hpc[hpc].imask;
    case DWLPX_REG_IPROG:   return h->hpc[hpc].iprog;
    case DWLPX_REG_WMASK_A: return h->hpc[hpc].w_mask[0];
    case DWLPX_REG_WBASE_A: return h->hpc[hpc].w_base[0];
    case DWLPX_REG_TBASE_A: return h->hpc[hpc].t_base[0];
    case DWLPX_REG_WMASK_B: return h->hpc[hpc].w_mask[1];
    case DWLPX_REG_WBASE_B: return h->hpc[hpc].w_base[1];
    case DWLPX_REG_TBASE_B: return h->hpc[hpc].t_base[1];
    case DWLPX_REG_WMASK_C: return h->hpc[hpc].w_mask[2];
    case DWLPX_REG_WBASE_C: return h->hpc[hpc].w_base[2];
    case DWLPX_REG_TBASE_C: return h->hpc[hpc].t_base[2];
    case DWLPX_REG_ERRVEC:  return h->hpc[hpc].errvec;
    case DWLPX_REG_SCYCLE:  return h->hpc[hpc].scycle;
    case DWLPX_REG_IACK:    return dwlpx_iack_vector (hose);
    default:                return 0u;
    }
}

static void dwlpx_csr_wr (uint32 hose, uint32 off, uint32 val)
{
DWLPB_HOSE *h = &dwlpb_hoses[hose];
uint32 hpc, r;

if (off == DWLPX_SHARED_TBIT) { h->tbit = val; return; }
if (off == DWLPX_SHARED_MCTL) { h->mctl = val; return; }
if (off < 0x80000000u || off >= 0x80600000u)
    return;

hpc = (off >> 21) & 3u;
r = off & 0x1FFFFFu;
if (hpc >= DWLPX_NUM_HPCS)
    return;

if (r >= DWLPX_REG_DEVVEC_BASE && r < DWLPX_REG_DEVVEC_END) {
    uint32 subslot = (r - DWLPX_REG_DEVVEC_BASE) >> 9;
    uint32 pin = ((r - DWLPX_REG_DEVVEC_BASE) >> 7) & 3u;
    h->hpc[hpc].devvec[subslot][pin] = val & 0xFFFFu;
    sim_debug (DWLPB_DBG_IRQ, &dwlpb_dev,
               "DWLPX DEVVEC hpc=%u slot=%u pin=%u <- 0x%04X\n",
               hpc, subslot, pin, val & 0xFFFFu);
    return;
    }

switch (r) {
    case DWLPX_REG_CTL:     h->hpc[hpc].ctl = val; break;
    case DWLPX_REG_MRETRY:  h->hpc[hpc].mretry = val; break;
    case DWLPX_REG_GPR:     h->hpc[hpc].gpr = val; break;
    case DWLPX_REG_ERR:     h->hpc[hpc].err &= ~val; break; /* W1C */
    case DWLPX_REG_IMASK:
        h->hpc[hpc].imask = val & 0xFFFFu;
        dwlpb_eval_irq (hose);
        break;
    case DWLPX_REG_DIAG:    h->hpc[hpc].diag = val; break;
    case DWLPX_REG_IPROG:   h->hpc[hpc].iprog = val; break;
    case DWLPX_REG_WMASK_A: h->hpc[hpc].w_mask[0] = val; break;
    case DWLPX_REG_WBASE_A: h->hpc[hpc].w_base[0] = val; break;
    case DWLPX_REG_TBASE_A: h->hpc[hpc].t_base[0] = val; break;
    case DWLPX_REG_WMASK_B: h->hpc[hpc].w_mask[1] = val; break;
    case DWLPX_REG_WBASE_B: h->hpc[hpc].w_base[1] = val; break;
    case DWLPX_REG_TBASE_B: h->hpc[hpc].t_base[1] = val; break;
    case DWLPX_REG_WMASK_C: h->hpc[hpc].w_mask[2] = val; break;
    case DWLPX_REG_WBASE_C: h->hpc[hpc].w_base[2] = val; break;
    case DWLPX_REG_TBASE_C: h->hpc[hpc].t_base[2] = val; break;
    case DWLPX_REG_ERRVEC:  h->hpc[hpc].errvec = val; break;
    case DWLPX_REG_SCYCLE:  h->hpc[hpc].scycle = val; break;
    default: break;
    }
}

t_bool turbolaser_dwlpx_read (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
t_uint64 rel = pa - 0x000000C000000000ULL;
uint32 region = (uint32) (rel >> 32);
uint32 off = (uint32) (rel & 0xFFFFFFFFULL);

if (region == 0u) {                                     /* P0-2: Dense PCI Mem */
    if (lnt == L_QUAD) {
        t_uint64 lo = dwlpb_pci_mem_rd (0u, off, L_LONG);
        t_uint64 hi = dwlpb_pci_mem_rd (0u, off + 4u, L_LONG);
        *val = lo | (hi << 32);
        }
    else {
        *val = (t_uint64) dwlpb_pci_mem_rd (0u, off, lnt);
        }
    return TRUE;
    }
if (region == 1u) {                                     /* P0-2/P0-6: Sparse PCI Mem */
    uint32 addr, lane, slnt, v;
    dwlpb_sparse_decode ((t_uint64) off, &addr, &lane, &slnt);
    v = dwlpb_pci_mem_rd (0u, dwlpx_mhae (&dwlpb_hoses[0]) | (addr & 0x07FFFFFFu), slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (region == 2u) {                                     /* Sparse PCI I/O */
    uint32 port, lane, slnt, v;
    dwlpb_sparse_decode ((t_uint64) off, &port, &lane, &slnt);
    v = dwlpb_pci_io_rd (0u, port & 0x1FFFFu, slnt);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
/* region == 3: Config / Unified HPC CSRs / SG SRAM */
if (off < 0x01000000u) {
    uint32 slot, func, reg, lane, slnt, v;
    if (!dwlpx_decode_cfg (off, &slot, &func, &reg, &lane, &slnt)) {
        *val = 0xFFFFFFFFULL;
        return TRUE;
        }
    v = turbolaser_pci_cfg_probe (0u, slot, func, reg, slnt);
    sim_debug (DWLPB_DBG_CFG, &dwlpb_dev,
               "DWLPX CFG RD 0:%u.%u reg=0x%02X lnt=%u -> 0x%08X\n", slot, func, reg, slnt, v);
    *val = ((t_uint64) v) << (lane * 8u);
    return TRUE;
    }
if (off >= 0x80000000u && off < 0x80E00000u) {
    *val = (t_uint64) dwlpx_csr_rd (0u, off);
    return TRUE;
    }
if (off >= 0x81000000u && off < 0x81200000u) {
    uint32 idx = (off - 0x81000000u) >> 7;
    *val = (idx < DWLPB_SG_SRAM_ENTRIES) ? dwlpb_hoses[0].sg_sram[idx] : 0ULL;
    return TRUE;
    }
*val = 0ULL;
return TRUE;
}

t_bool turbolaser_dwlpx_write (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
t_uint64 rel = pa - 0x000000C000000000ULL;
uint32 region = (uint32) (rel >> 32);
uint32 off = (uint32) (rel & 0xFFFFFFFFULL);

if (region == 0u) {                                     /* P0-2: Dense PCI Mem */
    if (lnt == L_QUAD) {
        dwlpb_pci_mem_wr (0u, off, (uint32) (dat & 0xFFFFFFFFu), L_LONG);
        dwlpb_pci_mem_wr (0u, off + 4u, (uint32) (dat >> 32), L_LONG);
        }
    else {
        dwlpb_pci_mem_wr (0u, off, (uint32) dat, lnt);
        }
    return TRUE;
    }
if (region == 1u) {                                     /* P0-2/P0-6: Sparse PCI Mem */
    uint32 addr, lane, slnt;
    dwlpb_sparse_decode ((t_uint64) off, &addr, &lane, &slnt);
    dwlpb_pci_mem_wr (0u, dwlpx_mhae (&dwlpb_hoses[0]) | (addr & 0x07FFFFFFu),
                      (uint32) (dat >> (lane * 8u)), slnt);
    return TRUE;
    }
if (region == 2u) {                                     /* Sparse PCI I/O */
    uint32 port, lane, slnt;
    dwlpb_sparse_decode ((t_uint64) off, &port, &lane, &slnt);
    dwlpb_pci_io_wr (0u, port & 0x1FFFFu, (uint32) (dat >> (lane * 8u)), slnt);
    return TRUE;
    }
/* region == 3: Config / Unified HPC CSRs / SG SRAM */
if (off < 0x01000000u) {
    uint32 slot, func, reg, lane, slnt, v;
    if (!dwlpx_decode_cfg (off, &slot, &func, &reg, &lane, &slnt))
        return TRUE;
    v = (uint32) (dat >> (lane * 8u));
    sim_debug (DWLPB_DBG_CFG, &dwlpb_dev,
               "DWLPX CFG WR 0:%u.%u reg=0x%02X lnt=%u <- 0x%08X\n", slot, func, reg, slnt, v);
    dwlpb_pci_cfg_wr (0u, slot, func, reg, v, slnt);
    return TRUE;
    }
if (off >= 0x80000000u && off < 0x80E00000u) {
    dwlpx_csr_wr (0u, off, (uint32) dat);
    return TRUE;
    }
if (off >= 0x81000000u && off < 0x81200000u) {
    uint32 idx = (off - 0x81000000u) >> 7;
    if (idx < DWLPB_SG_SRAM_ENTRIES)
        dwlpb_hoses[0].sg_sram[idx] = dat;
    return TRUE;
    }
return TRUE;
}

/* ======================================================================
   6. MSER Callback & DWLPB Device Reset / Registration
   ====================================================================== */

static uint32 tl_mser_asserted = 64u;
static void tl_mser_irq_cb (t_bool asserted)
{
uint32 mb = 0u, md = TL_SLOT_MSER;
uint8 cfg3c = (uint8) (alpha_mser_cfg_rd (0x3Cu, L_BYTE) & 0xFFu);
alpha_mser_get_slot (&mb, &md);
pyxis_set_pci_irq (cfg3c, tl_slot_to_irq (md, 0u), &tl_mser_asserted, asserted);
}

static t_bool tl_mser_slot_ok (uint32 bus, uint32 dev)
{
if (bus != 0u || dev == 0u || dev >= 32u)
    return FALSE;
if (dev == TL_SLOT_ISP || dev == TL_SLOT_TULIP0)
    return FALSE;
if (sym_is_enabled () && bus == g_sym_bus && dev == g_sym_dev)
    return FALSE;
return TRUE;
}

static t_stat dwlpb_reset (DEVICE *dptr)
{
uint32 i, hpc, s, p;
(void) dptr;
memset (dwlpb_hoses, 0, sizeof (dwlpb_hoses));
dwlpb_hoses[0].present = TRUE;
dwlpb_hoses[0].compact_hae_mem = 0x00100000u;           /* BARs < 0x08000000 */
/* Default Direct DMA Window B (idx 1): PCI 0x40000000..0x7FFFFFFF (1 GB) -> PA 0 */
dwlpb_hoses[0].hpc[0].w_base[1] = 0x40000000u | PCIA_WBASE_EN;
dwlpb_hoses[0].hpc[0].w_mask[1] = 0x3FF00000u;
dwlpb_hoses[0].hpc[0].t_base[1] = 0x00000000u;
dwlpb_hoses[0].hpc[0].imask     = (1u << TL_IRQ_ISP) | (1u << TL_IRQ_TULIP0) |
                                  (1u << TL_IRQ_SYM);
dwlpb_hoses[0].hpc[1].imask     = (1u << (TL_IRQ_MSER & 15u));
/* Default DEVVEC values (0x800 + irq_id*16); OSes overwrite via PCIA_DEVVEC */
for (hpc = 0u; hpc < DWLPX_NUM_HPCS; hpc++) {
    for (s = 0u; s < 4u; s++) {
        for (p = 0u; p < 4u; p++)
            dwlpb_hoses[0].hpc[hpc].devvec[s][p] = 0x800u + (((hpc * 16u) + (s * 4u) + p) << 4);
        }
    }

/* Initialize QLogic ISP1020 PCI config space (Hose 0, Slot 1) */
memset (isp_cfg, 0, sizeof (isp_cfg));
isp_cfg[0x00] = 0x77u; isp_cfg[0x01] = 0x10u;           /* QLogic 0x1077 */
isp_cfg[0x02] = 0x20u; isp_cfg[0x03] = 0x10u;           /* ISP1020 0x1020 */
isp_cfg[0x04] = 0x07u;                                  /* I/O + MEM + BusMaster */
isp_cfg[0x08] = 0x02u; isp_cfg[0x0A] = 0x00u; isp_cfg[0x0B] = 0x01u;
isp_cfg[0x10] = 0x01u; isp_cfg[0x11] = 0x80u;           /* BAR0 = I/O 0x8000 */
isp_cfg[0x16] = 0x10u;                                  /* BAR1 = MEM 0x00100000 (< 0x08000000) */
isp_cfg[0x3C] = (uint8) TL_IRQ_ISP;
isp_cfg[0x3D] = 0x01u;
alpha_isp_reset (&tl_isp);

/* Wire optional MSER (Hose 0, Slot 5, disabled by default) */
alpha_mser_set_slot_default (0u, TL_SLOT_MSER);
alpha_mser_set_slot_validator (tl_mser_slot_ok);
alpha_mser_set_irq_cb (tl_mser_irq_cb);
alpha_mser_init_pci (0x8800u, 0x8820u, (uint8) TL_IRQ_MSER);
tl_mser_asserted = 64u;

for (i = 0u; i < DWLPB_MAX_HOSES; i++)
    dwlpb_eval_irq (i);
return SCPE_OK;
}

static UNIT dwlpb_unit = { UDATA (NULL, 0, 0) };
DEVICE dwlpb_dev = {
    "DWLPB", &dwlpb_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &dwlpb_reset, NULL, NULL, NULL, NULL,
    DEV_DEBUG, 0, dwlpb_deb, NULL, NULL, NULL, NULL, NULL, NULL
    };
