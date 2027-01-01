/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_sym.c: Optional Symbios 53C875 PCI UltraSCSI HBA for Intel PR440FX.
 *
 * Standards / Manuals Cited:
 *   [SYM53C875] Symbios Logic SYM53C875 PCI-SCSI I/O Processor Data Manual
 *   [SPC-3]     INCITS 408-2005 SCSI Primary Commands - 3
 *   [SBC-2]     INCITS 405-2005 SCSI Block Commands - 2
 *   [SSC-2]     INCITS 380-2003 SCSI Stream Commands - 2
 *
 * PCI Topology (disabled by default; zero impact on IDE/Windows/Unix harnesses):
 *   PCI 1000:000F rev 0x04, default 00:05.0 (SET SYM SLOT=0:<dev>)
 *   BAR0: 256 B I/O          (default 0xC400)
 *   BAR1: 256 B MMIO         (default 0xE8000000)
 *   BAR2: 4 KiB SCRIPTS RAM  (default 0xE8001000)
 *   Targets:
 *     SYM0..SYM6   -> targets 0..6  (any disk / CD-ROM / tape preset)
 *     SYM7         -> reserved for host initiator ID 7 (rejects ATTACH/MODEL)
 *     SYM8..SYM15  -> targets 8..15 (wide SCSI; any disk / CD-ROM / tape preset)
 *     SYMT0..SYMT1 -> legacy tape aliases for targets 8..9 (conflict-checked)
 */

#include "x86_defs.h"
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

#define SYM_NUM_TARGETS     SIMH_53C8XX_MAX_TARGETS
#define SYM_INITIATOR_ID    7u
#define SYM_NUM_TAPES       2u
#define SYM_DEFAULT_SLOT    5u
#define SYM_BAR0_DEF        0xC400u
#define SYM_BAR1_DEF        0xE8000000u
#define SYM_BAR2_DEF        0xE8001000u

static SIMH_53C8XX   g_sym_hba;
static SIMH_SCSI_DEV g_sym_devs[SIMH_53C8XX_MAX_TARGETS];
static uint32        g_sym_dev = SYM_DEFAULT_SLOT;
static uint32        g_sym_bar0 = SYM_BAR0_DEF | 0x01u;
static uint32        g_sym_bar1 = SYM_BAR1_DEF;
static uint32        g_sym_bar2 = SYM_BAR2_DEF;
static t_bool        g_sym_bar0_probe = FALSE;
static t_bool        g_sym_bar1_probe = FALSE;
static t_bool        g_sym_bar2_probe = FALSE;
static uint16        g_sym_pci_cmd = 0x0007u;   /* I/O + MEM + BusMaster */
static uint8         g_sym_irq_line = 10u;
static t_bool        g_sym_irq_asserted = FALSE;
static t_bool        g_sym_inited = FALSE;
static t_bool        g_sym_blkio_ready = FALSE;

static SIMH_SCSI_PRESET g_sym_unit_presets[SYM_NUM_TARGETS] = {
    SIMH_SCSI_PC_9G,     SIMH_SCSI_PC_9G,     SIMH_SCSI_PC_4G,     SIMH_SCSI_PC_18G,
    SIMH_SCSI_PC_9G,     SIMH_SCSI_PC_4G,     SIMH_SCSI_PC_XM6201, SIMH_SCSI_PC_9G,
    SIMH_SCSI_PC_DLT7000,SIMH_SCSI_PC_DDS4,   SIMH_SCSI_PC_9G,     SIMH_SCSI_PC_9G,
    SIMH_SCSI_PC_9G,     SIMH_SCSI_PC_9G,     SIMH_SCSI_PC_9G,     SIMH_SCSI_PC_9G
};

static SIMH_SCSI_PRESET g_sym_tape_presets[SYM_NUM_TAPES] = {
    SIMH_SCSI_PC_DLT7000,
    SIMH_SCSI_PC_DDS4
};

static bool sym_preset_is_tape (SIMH_SCSI_PRESET preset)
{
    return (preset == SIMH_SCSI_PC_DDS3 ||
            preset == SIMH_SCSI_PC_DDS4 ||
            preset == SIMH_SCSI_PC_DLT7000);
}

static void sym_ensure_blkio (void)
{
    if (!g_sym_blkio_ready) {
        (void)simh_blkio_init (4u);
        g_sym_blkio_ready = TRUE;
    }
}

static bool sym_cb_dma_read (void *ctx, uint32_t dma_addr, uint8_t *dst, uint32_t len)
{
    (void)ctx;
    if (!x86_sys.mem || !dst)
        return false;
    if (len > x86_sys.mem_size || dma_addr > x86_sys.mem_size - len)
        return false;
    memcpy (dst, x86_sys.mem + dma_addr, len);
    return true;
}

static bool sym_cb_dma_write (void *ctx, uint32_t dma_addr, const uint8_t *src, uint32_t len)
{
    (void)ctx;
    if (!x86_sys.mem || !src)
        return false;
    if (len > x86_sys.mem_size || dma_addr > x86_sys.mem_size - len)
        return false;
    memcpy (x86_sys.mem + dma_addr, src, len);
    x86_jit_invalidate_phys_range (dma_addr, len);
    return true;
}

static void sym_cb_set_irq (void *ctx, bool level)
{
    uint32 irq = g_sym_irq_line ? (uint32)g_sym_irq_line : x86_pci_route_irq (g_sym_dev, 1u);
    (void)ctx;
    g_sym_irq_asserted = level ? TRUE : FALSE;
    x86_pic_set_irq (irq, g_sym_irq_asserted);
}

static void sym_cb_wake_cpu (void *ctx)
{
    (void)ctx;
    x86_cpu_wake (0u);
    if (x86_smp_is_active ())
        x86_cpu_wake (1u);
}

static void sym_sync_ram_bar (void)
{
    uint32 b2 = g_sym_bar2 & ~0xFFFu;
    bool en = ((g_sym_pci_cmd & 0x02u) != 0u) && (b2 != 0u) && (b2 != 0xFFFFF000u);
    simh_53c8xx_set_ram_bar (&g_sym_hba, b2, en);
}

static void sym_ensure_init (void)
{
    if (g_sym_inited)
        return;
    SIMH_53C8XX_BUS bus;
    memset (&bus, 0, sizeof (bus));
    bus.ctx = NULL;
    bus.dma_read = sym_cb_dma_read;
    bus.dma_write = sym_cb_dma_write;
    bus.set_irq = sym_cb_set_irq;
    bus.wake_cpu = sym_cb_wake_cpu;
    for (uint32 t = 0u; t < SIMH_53C8XX_MAX_TARGETS; t++)
        bus.targets[t] = &g_sym_devs[t];
    (void)simh_53c8xx_init (&g_sym_hba, &bus, 0);
    const char *tr = getenv ("X86_SYM_TRACE");
    simh_53c8xx_set_trace (&g_sym_hba, (tr != NULL && tr[0] != '\0' && tr[0] != '0'));
    g_sym_irq_line = (uint8)x86_pci_route_irq (g_sym_dev, 1u);
    sym_sync_ram_bar ();
    g_sym_inited = TRUE;
}

t_bool x86_sym_is_enabled (void)
{
    return (sym_dev.flags & DEV_DIS) == 0;
}

uint32 x86_sym_get_slot (void)
{
    return g_sym_dev ? g_sym_dev : SYM_DEFAULT_SLOT;
}

void x86_sym_run_scripts (uint32 max_steps)
{
    if (!x86_sym_is_enabled () || !g_sym_inited)
        return;
    simh_53c8xx_run_scripts (&g_sym_hba, max_steps);
}

/* ==================== PCI Config Space (32-bit aligned) ==================== */

uint32 x86_sym_pci_rd (uint32 reg)
{
    sym_ensure_init ();
    switch (reg & 0xFCu) {
    case 0x00u: return (uint32)SIMH_53C8XX_PCI_VID | ((uint32)SIMH_53C8XX_PCI_DID_875 << 16);
    case 0x04u: return (uint32)g_sym_pci_cmd | 0x02000000u; /* Medium DEVSEL */
    case 0x08u: return 0x01000000u | (uint32)SIMH_53C8XX_PCI_REV_875; /* Mass storage / SCSI */
    case 0x0Cu: return 0x00000000u; /* Header Type 0 */
    case 0x10u: return g_sym_bar0_probe ? 0xFFFFFF01u : g_sym_bar0;
    case 0x14u: return g_sym_bar1_probe ? 0xFFFFFF00u : g_sym_bar1;
    case 0x18u: return g_sym_bar2_probe ? 0xFFFFF000u : g_sym_bar2;
    case 0x2Cu: return (uint32)SIMH_53C8XX_PCI_SUBVID | ((uint32)SIMH_53C8XX_PCI_SUBID << 16);
    case 0x3Cu: return (uint32)g_sym_irq_line | 0x00000100u; /* INTA# */
    default:    return 0x00000000u;
    }
}

void x86_sym_pci_wr (uint32 reg, uint32 val)
{
    sym_ensure_init ();
    switch (reg & 0xFCu) {
    case 0x04u:
        g_sym_pci_cmd = (uint16)(val & 0xFFFFu);
        sym_sync_ram_bar ();
        x86_io_port_tabs_clear ();
        break;
    case 0x10u:
        if (val == 0xFFFFFFFFu) {
            g_sym_bar0_probe = TRUE;
        } else {
            g_sym_bar0_probe = FALSE;
            g_sym_bar0 = (val & 0x0000FF00u) | 0x01u;
            x86_io_port_tabs_clear ();
        }
        break;
    case 0x14u:
        if (val == 0xFFFFFFFFu) {
            g_sym_bar1_probe = TRUE;
        } else {
            g_sym_bar1_probe = FALSE;
            g_sym_bar1 = val & ~0xFFu;
        }
        break;
    case 0x18u:
        if (val == 0xFFFFFFFFu) {
            g_sym_bar2_probe = TRUE;
        } else {
            g_sym_bar2_probe = FALSE;
            g_sym_bar2 = val & ~0xFFFu;
            sym_sync_ram_bar ();
        }
        break;
    case 0x3Cu:
        g_sym_irq_line = (uint8)(val & 0xFFu);
        break;
    default:
        break;
    }
}

/* ==================== BAR0 I/O + BAR1/BAR2 MMIO ==================== */

static t_bool sym_io_rd (uint16 port, uint32 size, uint32 *val)
{
    if (!x86_sym_is_enabled () || !(g_sym_pci_cmd & 0x01u))
        return FALSE;
    sym_ensure_init ();
    uint32 b0 = g_sym_bar0 & 0xFF00u;
    if (b0 == 0u || b0 == 0xFF00u)
        return FALSE;
    if ((uint32)port >= b0 && (uint32)port < b0 + SIMH_53C8XX_REG_SIZE) {
        *val = simh_53c8xx_read_le (&g_sym_hba, (uint32)port - b0, size);
        return TRUE;
    }
    return FALSE;
}

static t_bool sym_io_wr (uint16 port, uint32 val, uint32 size)
{
    if (!x86_sym_is_enabled () || !(g_sym_pci_cmd & 0x01u))
        return FALSE;
    sym_ensure_init ();
    uint32 b0 = g_sym_bar0 & 0xFF00u;
    if (b0 == 0u || b0 == 0xFF00u)
        return FALSE;
    if ((uint32)port >= b0 && (uint32)port < b0 + SIMH_53C8XX_REG_SIZE) {
        simh_53c8xx_write_le (&g_sym_hba, (uint32)port - b0, size, val);
        return TRUE;
    }
    return FALSE;
}

static t_bool sym_mem_rd (uint32 paddr, uint32 size, uint32 *val)
{
    if (!x86_sym_is_enabled () || !(g_sym_pci_cmd & 0x02u))
        return FALSE;
    sym_ensure_init ();
    uint32 b1 = g_sym_bar1 & ~0xFFu;
    if (b1 != 0u && b1 != 0xFFFFFF00u && paddr >= b1 && paddr + size <= b1 + SIMH_53C8XX_REG_SIZE) {
        *val = simh_53c8xx_read_le (&g_sym_hba, paddr - b1, size);
        return TRUE;
    }
    uint32 b2 = g_sym_bar2 & ~0xFFFu;
    if (b2 != 0u && b2 != 0xFFFFF000u && paddr >= b2 && paddr + size <= b2 + SIMH_53C8XX_RAM_SIZE) {
        uint32 v = 0u, off = paddr - b2;
        for (uint32 i = 0u; i < size; i++)
            v |= ((uint32)simh_53c8xx_ram_read_byte (&g_sym_hba, off + i)) << (i * 8u);
        *val = v;
        return TRUE;
    }
    return FALSE;
}

static t_bool sym_mem_wr (uint32 paddr, uint32 val, uint32 size)
{
    if (!x86_sym_is_enabled () || !(g_sym_pci_cmd & 0x02u))
        return FALSE;
    sym_ensure_init ();
    uint32 b1 = g_sym_bar1 & ~0xFFu;
    if (b1 != 0u && b1 != 0xFFFFFF00u && paddr >= b1 && paddr + size <= b1 + SIMH_53C8XX_REG_SIZE) {
        simh_53c8xx_write_le (&g_sym_hba, paddr - b1, size, val);
        return TRUE;
    }
    uint32 b2 = g_sym_bar2 & ~0xFFFu;
    if (b2 != 0u && b2 != 0xFFFFF000u && paddr >= b2 && paddr + size <= b2 + SIMH_53C8XX_RAM_SIZE) {
        uint32 off = paddr - b2;
        for (uint32 i = 0u; i < size; i++)
            simh_53c8xx_ram_write_byte (&g_sym_hba, off + i, (uint8)((val >> (i * 8u)) & 0xFFu));
        return TRUE;
    }
    return FALSE;
}

static void sym_bus_reset (const X86_BUS_CB *cb)
{
    (void)cb;
    sym_ensure_init ();
    for (uint32 t = 0u; t < SIMH_53C8XX_MAX_TARGETS; t++) {
        if (g_sym_devs[t].present && g_sym_devs[t].blk_id != SIMH_BLKIO_INVALID_ID)
            (void)simh_blkio_drain_target (g_sym_devs[t].blk_id);
    }
    simh_53c8xx_reset (&g_sym_hba);
    g_sym_bar0 = SYM_BAR0_DEF | 0x01u;
    g_sym_bar1 = SYM_BAR1_DEF;
    g_sym_bar2 = SYM_BAR2_DEF;
    g_sym_bar0_probe = FALSE;
    g_sym_bar1_probe = FALSE;
    g_sym_bar2_probe = FALSE;
    g_sym_pci_cmd = 0x0007u;
    g_sym_irq_line = (uint8)x86_pci_route_irq (g_sym_dev, 1u);
    g_sym_irq_asserted = FALSE;
    sym_sync_ram_bar ();
}

static const X86_PERIPH_OPS sym_ops = {
    "SYM",
    sym_io_rd,
    sym_io_wr,
    sym_mem_rd,
    sym_mem_wr,
    sym_bus_reset
};

void x86_sym_register (void)
{
    x86_register_periph (&sym_ops);
}

/* ==================== Attach / Detach / Reset ==================== */

static t_stat sym_attach_common (UNIT *uptr, CONST char *cptr, uint32 tid, SIMH_SCSI_PRESET preset)
{
    sym_ensure_init ();
    sym_ensure_blkio ();
    if (!uptr || !cptr)
        return SCPE_ARG;
    if (g_sym_devs[tid].present && g_sym_devs[tid].blk_id != SIMH_BLKIO_INVALID_ID) {
        (void)simh_blkio_drain_target (g_sym_devs[tid].blk_id);
        simh_blkio_close (g_sym_devs[tid].blk_id);
        memset (&g_sym_devs[tid], 0, sizeof (g_sym_devs[tid]));
    }
    t_stat r = attach_unit (uptr, cptr);
    if (r != SCPE_OK)
        return r;
    bool ro = ((uptr->flags & UNIT_RO) != 0) || (preset == SIMH_SCSI_PC_XM6201);
    bool is_tape = sym_preset_is_tape (preset);
    int fd = fileno (uptr->fileref);
    if (fd < 0) {
        detach_unit (uptr);
        return SCPE_IOERR;
    }
    uint64_t size_bytes = 0u;
#if defined(_WIN32)
    HANDLE h = (HANDLE)_get_osfhandle (fd);
    LARGE_INTEGER li;
    if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx (h, &li)) {
        detach_unit (uptr);
        return SCPE_IOERR;
    }
    size_bytes = (li.QuadPart > 0) ? (uint64_t)li.QuadPart : 0u;
#else
    struct stat st;
    if (fstat (fd, &st) != 0) {
        detach_unit (uptr);
        return SCPE_IOERR;
    }
    size_bytes = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
#endif
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    bool is_zblk = false;
    if (simh_zblk_open_auto_fd (fd, size_bytes, is_tape, ro, &blk_id, &is_zblk) != 0) {
        detach_unit (uptr);
        return SCPE_IOERR;
    }
    if (is_zblk && !is_tape)
        size_bytes = simh_blkio_get_capacity (blk_id);
    uptr->capac = (t_addr)size_bytes;
    char serial[17];
    simh_proto_scsi_format_serial (serial, sizeof (serial), "PC", g_sym_dev, tid, (uint32_t)preset);
    simh_proto_scsi_init_dev (&g_sym_devs[tid], preset, blk_id, size_bytes, ro, serial);
    return SCPE_OK;
}

static t_stat sym_detach_common (UNIT *uptr, uint32 tid)
{
    if (!uptr)
        return SCPE_ARG;
    if (g_sym_devs[tid].present && g_sym_devs[tid].blk_id != SIMH_BLKIO_INVALID_ID) {
        (void)simh_blkio_drain_target (g_sym_devs[tid].blk_id);
        simh_blkio_close (g_sym_devs[tid].blk_id);
        memset (&g_sym_devs[tid], 0, sizeof (g_sym_devs[tid]));
    }
    return detach_unit (uptr);
}

static t_stat sym_attach (UNIT *uptr, CONST char *cptr)
{
    uint32 idx = (uint32)(uptr - sym_dev.units);
    if (idx >= SYM_NUM_TARGETS)
        return SCPE_ARG;
    if (idx == SYM_INITIATOR_ID)
        return sim_messagef (SCPE_NOATT, "SYM%u is reserved for the SCSI initiator ID %u\n",
                             SYM_INITIATOR_ID, SYM_INITIATOR_ID);
    if ((idx == 8u || idx == 9u) && (symt_dev.units[idx - 8u].flags & UNIT_ATT) != 0)
        return sim_messagef (SCPE_ARG, "SYM%u conflicts with attached SYMT%u (target ID %u already in use)\n",
                             idx, idx - 8u, idx);
    return sym_attach_common (uptr, cptr, idx, g_sym_unit_presets[idx]);
}

static t_stat sym_detach (UNIT *uptr)
{
    uint32 idx = (uint32)(uptr - sym_dev.units);
    if (idx >= SYM_NUM_TARGETS)
        return SCPE_ARG;
    if (idx == SYM_INITIATOR_ID || (uptr->flags & UNIT_ATT) == 0)
        return SCPE_OK;
    return sym_detach_common (uptr, idx);
}

static t_stat symt_attach (UNIT *uptr, CONST char *cptr)
{
    uint32 idx = (uint32)(uptr - symt_dev.units);
    uint32 tid = 8u + idx;
    if (idx >= SYM_NUM_TAPES)
        return SCPE_ARG;
    if ((sym_dev.units[tid].flags & UNIT_ATT) != 0)
        return sim_messagef (SCPE_ARG, "SYMT%u conflicts with attached SYM%u (target ID %u already in use)\n",
                             idx, tid, tid);
    return sym_attach_common (uptr, cptr, tid, g_sym_tape_presets[idx]);
}

static t_stat symt_detach (UNIT *uptr)
{
    uint32 idx = (uint32)(uptr - symt_dev.units);
    if (idx >= SYM_NUM_TAPES)
        return SCPE_ARG;
    if ((uptr->flags & UNIT_ATT) == 0)
        return SCPE_OK;
    return sym_detach_common (uptr, 8u + idx);
}

static t_stat sym_dev_reset (DEVICE *dptr)
{
    (void)dptr;
    sym_bus_reset (NULL);
    return SCPE_OK;
}

static t_stat symt_dev_reset (DEVICE *dptr)
{
    (void)dptr;
    sym_ensure_init ();
    for (uint32 i = 0u; i < SYM_NUM_TAPES; i++) {
        uint32 tid = 8u + i;
        if ((symt_dev.units[i].flags & UNIT_ATT) != 0 && g_sym_devs[tid].present) {
            void *tctx = NULL;
            const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops (g_sym_devs[tid].blk_id, &tctx);
            if (tops && tops->rewind) {
                (void)simh_blkio_drain_target (g_sym_devs[tid].blk_id);
                (void)tops->rewind (tctx);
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
    (void)uptr; (void)val; (void)desc;
    if (!cptr || sscanf (cptr, "%u:%u", &bus, &dev) != 2)
        return SCPE_ARG;
    if (bus != 0u || dev >= 32u)
        return SCPE_ARG;
    if (x86_pci_slot_in_use ((uint32)dev, "SYM"))
        return SCPE_ARG;
    g_sym_dev = (uint32)dev;
    g_sym_irq_line = (uint8)x86_pci_route_irq (g_sym_dev, 1u);
    x86_mp_rebuild ();
    return SCPE_OK;
}

static t_stat sym_show_slot (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    sym_ensure_init ();
    fprintf (st, "%s slot=0:%u (BAR0=0x%04X BAR1=0x%08X BAR2=0x%08X IRQ=%u)",
             x86_sym_is_enabled () ? "enabled" : "disabled",
             x86_sym_get_slot (),
             g_sym_bar0 & 0xFF00u,
             g_sym_bar1 & ~0xFFu,
             g_sym_bar2 & ~0xFFFu,
             g_sym_irq_line);
    return SCPE_OK;
}

static t_stat sym_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 idx = (uint32)(uptr - sym_dev.units);
    SIMH_SCSI_PRESET preset;
    (void)val; (void)desc;
    if (idx >= SYM_NUM_TARGETS)
        return SCPE_ARG;
    if (idx == SYM_INITIATOR_ID)
        return sim_messagef (SCPE_NOATT, "SYM%u is reserved for the SCSI initiator ID %u\n",
                             SYM_INITIATOR_ID, SYM_INITIATOR_ID);
    if (!cptr || !simh_proto_scsi_preset_by_name (cptr, &preset))
        return SCPE_ARG;
    g_sym_unit_presets[idx] = preset;
    if ((uptr->flags & UNIT_ATT) != 0 && g_sym_devs[idx].present) {
        char serial[17];
        bool ro = ((uptr->flags & UNIT_RO) != 0) || (preset == SIMH_SCSI_PC_XM6201);
        uint32_t blk_id = g_sym_devs[idx].blk_id;
        uint64_t size_bytes = simh_blkio_get_capacity (blk_id);
        simh_proto_scsi_format_serial (serial, sizeof (serial), "PC", g_sym_dev, idx, (uint32_t)preset);
        simh_proto_scsi_init_dev (&g_sym_devs[idx], preset, blk_id, size_bytes, ro, serial);
    }
    return SCPE_OK;
}

static t_stat sym_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 idx = (uint32)(uptr - sym_dev.units);
    (void)val; (void)desc;
    if (idx >= SYM_NUM_TARGETS)
        return SCPE_ARG;
    if (idx == SYM_INITIATOR_ID) {
        fprintf (st, "initiator (ID %u - reserved)", SYM_INITIATOR_ID);
        return SCPE_OK;
    }
    fprintf (st, "model=%s", simh_proto_scsi_preset_name (g_sym_unit_presets[idx]));
    return SCPE_OK;
}

static t_stat symt_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 idx = (uint32)(uptr - symt_dev.units);
    uint32 tid = 8u + idx;
    SIMH_SCSI_PRESET preset;
    (void)val; (void)desc;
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
        simh_proto_scsi_format_serial (serial, sizeof (serial), "PC", g_sym_dev, tid, (uint32_t)preset);
        simh_proto_scsi_init_dev (&g_sym_devs[tid], preset, blk_id, size_bytes, ro, serial);
    }
    return SCPE_OK;
}

static t_stat symt_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 idx = (uint32)(uptr - symt_dev.units);
    (void)val; (void)desc;
    if (idx >= SYM_NUM_TAPES)
        return SCPE_ARG;
    fprintf (st, "model=%s", simh_proto_scsi_preset_name (g_sym_tape_presets[idx]));
    return SCPE_OK;
}

static const char *sym_description (DEVICE *dptr)
{
    (void)dptr;
    return "Symbios 53C875 PCI UltraSCSI HBA (1000:000F, disabled by default)";
}

static const char *symt_description (DEVICE *dptr)
{
    (void)dptr;
    return "SCSI-2 Sequential Tape Drives (53C875 wide targets 8..9)";
}

static MTAB sym_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "SLOT",  "SLOT=<bus>:<dev>", &sym_set_slot,  &sym_show_slot,  NULL, "Set PCI slot <bus>:<dev> (default 0:5)" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL=<preset>",   &sym_set_model, &sym_show_model, NULL, "Set PC SCSI identity preset (disk, CD-ROM, or tape)" },
    { 0 }
};

static MTAB symt_mod[] = {
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL=<preset>", &symt_set_model, &symt_show_model, NULL, "Set PC SCSI tape preset (DLT7000/DDS3/DDS4)" },
    { 0 }
};

static UNIT sym_units[SYM_NUM_TARGETS] = {
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) },
    { UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_FIX, 0) }, /* ID 7 initiator (reserved) */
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
    SYM_NUM_TARGETS, 16, 32, 4, 16, 32,
    NULL, NULL, &sym_dev_reset,
    NULL, &sym_attach, &sym_detach,
    NULL, DEV_DISABLE | DEV_DIS, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &sym_description
};

DEVICE symt_dev = {
    "SYMT", symt_units, NULL, symt_mod,
    SYM_NUM_TAPES, 16, 32, 4, 16, 32,
    NULL, NULL, &symt_dev_reset,
    NULL, &symt_attach, &symt_detach,
    NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &symt_description
};
