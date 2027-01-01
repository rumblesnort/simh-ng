/* clipper_sym.c: Optional Symbios 53C875 PCI UltraSCSI HBA for Clipper

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Standards / Manuals Cited:
     [SYM53C875] Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual
     [TSUNAMI]   21272 Core Logic Chipset Technical Reference Manual (DS-0025A-TE)

   PCI Topology (disabled by default; zero impact on ISP1020/IDE harnesses):
     PCI 1000:000F rev 0x04, default Hose 0 Slot 9 (SET SYM SLOT=0:<dev>)
     BAR0: 256 B I/O   (default 0x8C00)
     BAR1: 256 B MMIO  (default 0x09600000)
     BAR2: 4 KiB SCRIPTS RAM (default 0x09601000)
     Targets:
       SYM0..SYM6, SYM8..SYM15 -> targets 0..6, 8..15 (any disk/CD-ROM/tape; initiator ID 7)
       SYMT0..SYMT1             -> backwards-compat aliases for wide tape targets 8..9
*/

#include "alpha_defs.h"
#include "alpha_sys_defs.h"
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

#define SYM_NUM_UNITS     SIMH_53C8XX_MAX_TARGETS
#define SYM_INITIATOR_ID  7u
#define SYM_NUM_TAPES     2u
#define SYM_BAR0_DEF      0x8C00u
#define SYM_BAR1_DEF      0x09600000u
#define SYM_BAR2_DEF      0x09601000u

static SIMH_53C8XX   g_sym_hba;
static SIMH_SCSI_DEV g_sym_devs[SIMH_53C8XX_MAX_TARGETS];
static uint8         g_sym_cfg[256];
static uint32        g_sym_bus = 0u;
static uint32        g_sym_dev = 9u;
static uint32        g_sym_asserted_irq = 64u;
static t_bool        g_sym_inited = FALSE;
static t_bool        g_sym_blkio_ready = FALSE;

static SIMH_SCSI_PRESET g_sym_unit_presets[SYM_NUM_UNITS] = {
    SIMH_SCSI_DEC_RZ1DB, SIMH_SCSI_DEC_RZ1DB, SIMH_SCSI_DEC_RZ28M, SIMH_SCSI_DEC_RZ29B,
    SIMH_SCSI_DEC_RZ1FB, SIMH_SCSI_DEC_BD036, SIMH_SCSI_DEC_RRD46, SIMH_SCSI_DEC_RZ1DB,
    SIMH_SCSI_DEC_TZ88,  SIMH_SCSI_DEC_TLZ06, SIMH_SCSI_DEC_RZ1DB, SIMH_SCSI_DEC_RZ28M,
    SIMH_SCSI_DEC_RZ29B, SIMH_SCSI_DEC_RZ1FB, SIMH_SCSI_DEC_BD036, SIMH_SCSI_DEC_RRD46
};

static SIMH_SCSI_PRESET g_sym_tape_presets[SYM_NUM_TAPES] = {
    SIMH_SCSI_DEC_TZ88,
    SIMH_SCSI_DEC_TLZ06
};

extern DEVICE sym_dev;
extern DEVICE symt_dev;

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
uint32 def_bit = clipper_pci_route_drir (g_sym_bus, g_sym_dev, 1u);
(void) ctx;
pyxis_set_pci_irq (g_sym_cfg[0x3C], def_bit, &g_sym_asserted_irq, level ? TRUE : FALSE);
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
g_sym_cfg[0x3C] = (uint8) clipper_pci_route_drir (g_sym_bus, g_sym_dev, 1u);
g_sym_cfg[0x3D] = 0x01u;                                /* INTA# */
}

static void sym_ensure_init (void)
{
uint32 t;
const char *tr;
if (g_sym_inited)
    return;
SIMH_53C8XX_BUS bus;
memset (&bus, 0, sizeof (bus));
bus.ctx = NULL;
bus.dma_read = sym_cb_dma_read;
bus.dma_write = sym_cb_dma_write;
bus.set_irq = sym_cb_set_irq;
bus.wake_cpu = NULL;
for (t = 0u; t < SIMH_53C8XX_MAX_TARGETS; t++)
    bus.targets[t] = &g_sym_devs[t];
(void) simh_53c8xx_init (&g_sym_hba, &bus, 0);
tr = getenv ("ALPHA_SYM_TRACE");
simh_53c8xx_set_trace (&g_sym_hba, (tr != NULL && tr[0] != '\0' && tr[0] != '0'));
sym_init_pci_cfg ();
sym_sync_ram_bar ();
g_sym_inited = TRUE;
}

t_bool sym_is_enabled (void)
{
return (sym_dev.flags & DEV_DIS) == 0;
}

void sym_get_slot (uint32 *bus_out, uint32 *dev_out)
{
if (bus_out) *bus_out = g_sym_bus;
if (dev_out) *dev_out = g_sym_dev;
}

uint32 sym_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit)
{
uint32 r, v;
*hit = FALSE;
if (!sym_is_enabled () || bus != g_sym_bus || slot != g_sym_dev || func != 0u)
    return 0xFFFFFFFFu;
sym_ensure_init ();
*hit = TRUE;
r = reg & 0xFFu;
v = g_sym_cfg[r];
if (lnt >= L_WORD) v |= ((uint32) g_sym_cfg[(r + 1u) & 0xFFu]) << 8;
if (lnt >= L_LONG) {
    v |= ((uint32) g_sym_cfg[(r + 2u) & 0xFFu]) << 16;
    v |= ((uint32) g_sym_cfg[(r + 3u) & 0xFFu]) << 24;
    }
return v;
}

void sym_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 r;
*hit = FALSE;
if (!sym_is_enabled () || bus != g_sym_bus || slot != g_sym_dev || func != 0u)
    return;
sym_ensure_init ();
*hit = TRUE;
r = reg & 0xFFu;
if (r == 0x10u && lnt == L_LONG) {
    uint32 b = (val == 0xFFFFFFFFu) ? 0xFFFFFF01u : ((val & ~0xFFu) | 1u);
    sym_set_cfg_u32 (0x10u, b);
    return;
    }
if (r == 0x14u && lnt == L_LONG) {
    uint32 b = (val == 0xFFFFFFFFu) ? 0xFFFFFF00u : (val & ~0xFFu);
    sym_set_cfg_u32 (0x14u, b);
    return;
    }
if (r == 0x18u && lnt == L_LONG) {
    uint32 b = (val == 0xFFFFFFFFu) ? 0xFFFFF000u : (val & ~0xFFFu);
    sym_set_cfg_u32 (0x18u, b);
    sym_sync_ram_bar ();
    return;
    }
if (r >= 0x1Cu && r <= 0x27u)
    return;
alpha_pci_cfg_wr_bytes (g_sym_cfg, r, val, lnt, 0x30u, 0x33u);
if (r == 0x04u)
    sym_sync_ram_bar ();
}

static uint32 sym_nbytes (uint32 lnt)
{
return (lnt == L_BYTE) ? 1u : ((lnt == L_WORD) ? 2u : 4u);
}

uint32 sym_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 b0, p = port & 0xFFFFu;
*hit = FALSE;
if (!sym_is_enabled ())
    return 0u;
sym_ensure_init ();
b0 = sym_cfg_u32 (0x10u) & ~0xFFu;
if (!(g_sym_cfg[0x04] & 0x01u) || b0 == 0u || b0 == 0xFFFFFF00u)
    return 0u;
if (p >= b0 && p < b0 + SIMH_53C8XX_REG_SIZE) {
    *hit = TRUE;
    return simh_53c8xx_read_le (&g_sym_hba, p - b0, sym_nbytes (lnt));
    }
return 0u;
}

void sym_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 b0, p = port & 0xFFFFu;
*hit = FALSE;
if (!sym_is_enabled ())
    return;
sym_ensure_init ();
b0 = sym_cfg_u32 (0x10u) & ~0xFFu;
if (!(g_sym_cfg[0x04] & 0x01u) || b0 == 0u || b0 == 0xFFFFFF00u)
    return;
if (p >= b0 && p < b0 + SIMH_53C8XX_REG_SIZE) {
    *hit = TRUE;
    simh_53c8xx_write_le (&g_sym_hba, p - b0, sym_nbytes (lnt), val);
    }
}

uint32 sym_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit)
{
uint32 b1, b2, sz = sym_nbytes (lnt);
*hit = FALSE;
if (!sym_is_enabled ())
    return 0u;
sym_ensure_init ();
if (!(g_sym_cfg[0x04] & 0x02u))
    return 0u;
b1 = sym_cfg_u32 (0x14u) & ~0xFFu;
if (b1 != 0u && b1 != 0xFFFFFF00u && addr >= b1 && addr + sz <= b1 + SIMH_53C8XX_REG_SIZE) {
    *hit = TRUE;
    return simh_53c8xx_read_le (&g_sym_hba, addr - b1, sz);
    }
b2 = sym_cfg_u32 (0x18u) & ~0xFFFu;
if (b2 != 0u && b2 != 0xFFFFF000u && addr >= b2 && addr + sz <= b2 + SIMH_53C8XX_RAM_SIZE) {
    uint32 v = 0u, i, off = addr - b2;
    *hit = TRUE;
    for (i = 0u; i < sz; i++)
        v |= ((uint32) simh_53c8xx_ram_read_byte (&g_sym_hba, off + i)) << (i * 8u);
    return v;
    }
return 0u;
}

void sym_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 b1, b2, sz = sym_nbytes (lnt);
*hit = FALSE;
if (!sym_is_enabled ())
    return;
sym_ensure_init ();
if (!(g_sym_cfg[0x04] & 0x02u))
    return;
b1 = sym_cfg_u32 (0x14u) & ~0xFFu;
if (b1 != 0u && b1 != 0xFFFFFF00u && addr >= b1 && addr + sz <= b1 + SIMH_53C8XX_REG_SIZE) {
    *hit = TRUE;
    simh_53c8xx_write_le (&g_sym_hba, addr - b1, sz, val);
    return;
    }
b2 = sym_cfg_u32 (0x18u) & ~0xFFFu;
if (b2 != 0u && b2 != 0xFFFFF000u && addr >= b2 && addr + sz <= b2 + SIMH_53C8XX_RAM_SIZE) {
    uint32 i, off = addr - b2;
    *hit = TRUE;
    for (i = 0u; i < sz; i++)
        simh_53c8xx_ram_write_byte (&g_sym_hba, off + i, (uint8) ((val >> (i * 8u)) & 0xFFu));
    }
}

/* ==================== Attach / Detach / Reset ==================== */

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
is_tape = (preset == SIMH_SCSI_DEC_TZ88 || preset == SIMH_SCSI_DEC_TLZ06);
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
uint32 mb = 0u, md = 1u;
(void) uptr; (void) val; (void) desc;
if (!cptr || sscanf (cptr, "%u:%u", &bus, &dev) != 2)
    return SCPE_ARG;
if (bus != 0u || dev == 0u || dev >= 32u)
    return SCPE_ARG;
if (dev >= 2u && dev <= 7u)                             /* ISP, TU, VGA, KZ, IDE, ISA */
    return SCPE_ARG;
if (alpha_mser_is_enabled ()) {
    alpha_mser_get_slot (&mb, &md);
    if (bus == mb && dev == md)
        return SCPE_ARG;
    }
g_sym_bus = (uint32) bus;
g_sym_dev = (uint32) dev;
sym_ensure_init ();
g_sym_cfg[0x3C] = (uint8) clipper_pci_route_drir (g_sym_bus, g_sym_dev, 1u);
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
    bool is_tape = (preset == SIMH_SCSI_DEC_TZ88 || preset == SIMH_SCSI_DEC_TLZ06);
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
if (preset != SIMH_SCSI_DEC_TZ88 && preset != SIMH_SCSI_DEC_TLZ06)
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
return "Symbios 53C875 PCI UltraSCSI HBA (1000:000F, disabled by default)";
}

static const char *symt_description (DEVICE *dptr)
{
(void) dptr;
return "SCSI-2 Sequential Tape Drives (53C875 wide targets 8..9)";
}

static MTAB sym_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "SLOT",  "SLOT=<hose>:<dev>", &sym_set_slot,  &sym_show_slot,  NULL, "Set PCI slot <hose>:<dev> (default 0:9)" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL=<preset>",    &sym_set_model, &sym_show_model, NULL, "Set DEC SCSI identity preset" },
    { 0 }
};

static MTAB symt_mod[] = {
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL=<preset>", &symt_set_model, &symt_show_model, NULL, "Set DEC SCSI tape preset (TZ88/TLZ06)" },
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

DEVICE sym_dev = {
    "SYM", sym_units, NULL, sym_mod,
    SYM_NUM_UNITS, 16, 32, 4, 16, 32,
    NULL, NULL, &sym_reset,
    NULL, &sym_attach, &sym_detach,
    NULL, DEV_DISABLE | DEV_DIS, 0, NULL,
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
