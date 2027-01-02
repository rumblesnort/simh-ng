/* alpha_storage.c: DEC StorageWorks HSZ40/HSZ50 & Mylex KZPAC-CB (DAC960PD/PU)
   for Digital Personal WorkStation Miata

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
*/

#include "alpha_defs.h"
#include "alpha_sys_defs.h"
#include "sim_disk.h"
#include "simh_blkio.h"
#include "simh_zblk.h"
#if defined (_WIN32)
#include <io.h>
#include <fcntl.h>
#elif !ALPHA_HAS_PTHREAD
#include <unistd.h>
#include <fcntl.h>
#endif
#if defined (HAVE_ZLIB)
#include <zlib.h>
#endif
#if ALPHA_HAS_PTHREAD
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#if defined (HAVE_ZLIB)
#include <pthread.h>
#endif
#endif
#include <ctype.h>
#include <errno.h>
#include <time.h>

/* DMA & IRQ bridge functions exported from alpha_io.c */
extern t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len);
extern t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len);
extern void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active);
extern void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt,
                                    uint32 ro_lo, uint32 ro_hi);

/* ======================================================================
   1. KZPAC-CB: Mylex DAC960PD / DAC960PU 3-Channel SCSI RAID Controller
      PCI Bus 1, Slot 9, Function 0 (Vendor 0x1069, Device 0x0001 / 0x0002)
   ====================================================================== */

#define KZ_MAX_LDEVS            8u
#define KZ_NUM_CHANNELS         3u
#define KZ_SECTOR_SIZE          512u
#define KZ_XFER_BUF_MAX         (256u * 1024u)

#define KZ_MODEL_PD             0u                      /* DAC960PD (1069:0001) */
#define KZ_MODEL_PU             1u                      /* DAC960PU (1069:0002) */

/* Mylex DAC960P MMIO/I/O Register Map */
#define KZ_REG_CMD_BASE         0x00u                   /* 13-byte command mailbox */
#define KZ_REG_STAT_ID          0x0Du                   /* Status command ID */
#define KZ_REG_STAT_LO          0x0Eu                   /* Status byte 0 */
#define KZ_REG_STAT_HI          0x0Fu                   /* Status byte 1 */
#define KZ_REG_IDB              0x40u                   /* Inbound Doorbell */
#define KZ_REG_ODB              0x41u                   /* Outbound Doorbell */
#define KZ_REG_IENB             0x43u                   /* Interrupt Enable */

#define KZ_DBG_CFG              0x01u
#define KZ_DBG_REG              0x02u
#define KZ_DBG_CMD              0x04u

static DEBTAB kz_debug[] = {
    { "CFG", KZ_DBG_CFG, "PCI config reads/writes" },
    { "REG", KZ_DBG_REG, "Register reads/writes" },
    { "CMD", KZ_DBG_CMD, "Mailbox commands" },
    { NULL, 0, NULL }
    };

extern DEVICE kz_dev;

static uint32 kz_model = KZ_MODEL_PD;
static uint8  kz_cfg[256];
static uint8  kz_mbox[16];
static uint8  kz_idb = 0;
static uint8  kz_odb = 0;
static uint8  kz_ienb = 0;
static uint32 kz_asserted_irq = 64u;
static uint32 kz_cmd_count = 0;

static UNIT kz_units[KZ_MAX_LDEVS] = {
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) }
    };

static void kz_init_pci_cfg (void)
{
uint16 dev_id = (kz_model == KZ_MODEL_PU)? 0x0002u: 0x0001u;
memset (kz_cfg, 0, sizeof (kz_cfg));
kz_cfg[0x00] = 0x69u; kz_cfg[0x01] = 0x10u;             /* Mylex */
kz_cfg[0x02] = (uint8) (dev_id & 0xFFu);
kz_cfg[0x03] = (uint8) ((dev_id >> 8) & 0xFFu);
kz_cfg[0x04] = 0x07u; kz_cfg[0x05] = 0x00u;             /* IO + MEM + BusMaster */
kz_cfg[0x06] = 0x00u; kz_cfg[0x07] = 0x02u;
kz_cfg[0x08] = 0x02u;                                   /* Revision */
kz_cfg[0x09] = 0x00u; kz_cfg[0x0A] = 0x04u; kz_cfg[0x0B] = 0x01u; /* Class 010400 RAID */
kz_cfg[0x0C] = 0x08u; kz_cfg[0x0D] = 0x20u;
/* OS QUIRK (Linux myrb / NetBSD mlx): real DAC960PD/KZPAC-CB uses BAR0=I/O and BAR1=MMIO; both drivers fail probe if BAR0 is Memory. */
kz_cfg[0x10] = 0x01u;                                   /* BAR0 I/O indicator */
kz_cfg[0x14] = 0x00u;                                   /* BAR1 MMIO indicator */
kz_cfg[0x2C] = 0x11u; kz_cfg[0x2D] = 0x10u;             /* DEC KZPAC subsystem vendor */
kz_cfg[0x2E] = 0x15u; kz_cfg[0x2F] = 0x00u;             /* KZPAC-CB */
#ifdef ALPHA_CLIPPER
kz_cfg[0x11] = 0x88u;                                   /* Clipper PCI0 Slot 5 BAR0 = I/O 0x8800 */
kz_cfg[0x16] = 0x40u; kz_cfg[0x17] = 0x09u;             /* Clipper PCI0 Slot 5 BAR1 = MEM 0x09400000 */
kz_cfg[0x3C] = 16u;                                     /* Clipper DRIR bit 16 */
#endif
kz_cfg[0x3D] = 0x01u;                                   /* INTA# */
}

t_bool kz_is_enabled (void)
{
extern DEVICE kz_dev;
return !(kz_dev.flags & DEV_DIS);
}

static void kz_eval_irq (void)
{
t_bool active = kz_is_enabled () && ((kz_ienb & 0x01u) != 0) && ((kz_odb & 0x01u) != 0);
#ifdef ALPHA_CLIPPER
pyxis_set_pci_irq (kz_cfg[0x3C], 16u, &kz_asserted_irq, active);
#else
pyxis_set_pci_irq (kz_cfg[0x3C], 21u, &kz_asserted_irq, active);
#endif
}

static uint32 kz_read_bar (uint32 off)
{
return ((uint32) kz_cfg[off]) | ((uint32) kz_cfg[off + 1u] << 8) |
       ((uint32) kz_cfg[off + 2u] << 16) | ((uint32) kz_cfg[off + 3u] << 24);
}

static void kz_write_bar (uint32 off, uint32 val)
{
kz_cfg[off + 0u] = (uint8) (val & 0xFFu);
kz_cfg[off + 1u] = (uint8) ((val >> 8) & 0xFFu);
kz_cfg[off + 2u] = (uint8) ((val >> 16) & 0xFFu);
kz_cfg[off + 3u] = (uint8) ((val >> 24) & 0xFFu);
}

static uint32 kz_ldev_sectors (uint32 ld)
{
UNIT *u;
if (ld >= KZ_MAX_LDEVS)
    return 0;
u = &kz_units[ld];
if ((u->flags & UNIT_DIS) || !(u->flags & UNIT_ATT) || (u->fileref == NULL && u->up7 == NULL))
    return 0;
return (uint32) ((u->capac > 0xFFFFFFFFULL)? 0xFFFFFFFFu: (uint32) u->capac);
}

static uint16 kz_do_rw (uint32 ld, uint32 lba, uint32 nsec, uint32 dma_pa,
                        uint32 sg_cnt, t_bool is_write)
{
static uint8 xbuf[KZ_XFER_BUF_MAX];
UNIT *u;
t_seccnt done_s = 0;
t_stat st;
uint32 total_bytes;

if (ld >= KZ_MAX_LDEVS)
    return 0x0002u;
u = &kz_units[ld];
if ((u->flags & UNIT_DIS) || !(u->flags & UNIT_ATT) || (u->fileref == NULL && u->up7 == NULL))
    return 0x0002u;                                     /* Offline / nonexistent */
if (is_write && (u->flags & UNIT_RO))
    return 0x0104u;                                     /* Write protected */
if (nsec == 0)
    return 0x0000u;
if ((t_uint64) lba + nsec > u->capac)
    return 0x0104u;                                     /* Out of bounds */
total_bytes = nsec * KZ_SECTOR_SIZE;
if (total_bytes > sizeof (xbuf))
    return 0x0104u;

if (is_write) {
    if (sg_cnt > 0) {
        uint32 s, pos = 0;
        for (s = 0; s < sg_cnt && pos < total_bytes; s++) {
            uint8 sge[8];
            uint32 sa, sl, ch;
            if (!cia_dma_rd (dma_pa + (s * 8u), sge, 8u)) return 0x0104u;
            sa = ((uint32) sge[0]) | ((uint32) sge[1] << 8) |
                 ((uint32) sge[2] << 16) | ((uint32) sge[3] << 24);
            sl = ((uint32) sge[4]) | ((uint32) sge[5] << 8) |
                 ((uint32) sge[6] << 16) | ((uint32) sge[7] << 24);
            ch = ((total_bytes - pos) < sl)? (total_bytes - pos): sl;
            if (ch > 0 && !cia_dma_rd (sa, xbuf + pos, ch)) return 0x0104u;
            pos += ch;
            }
        }
    else if (!cia_dma_rd (dma_pa, xbuf, total_bytes)) {
        return 0x0104u;
        }
    st = sim_disk_wrsect (u, (t_lba) lba, xbuf, &done_s, (t_seccnt) nsec);
    return (st == SCPE_OK && done_s == (t_seccnt) nsec)? 0x0000u: 0x0104u;
    }

st = sim_disk_rdsect (u, (t_lba) lba, xbuf, &done_s, (t_seccnt) nsec);
if (st != SCPE_OK || done_s != (t_seccnt) nsec)
    return 0x0104u;
if (sg_cnt > 0) {
    uint32 s, pos = 0;
    for (s = 0; s < sg_cnt && pos < total_bytes; s++) {
        uint8 sge[8];
        uint32 sa, sl, ch;
        if (!cia_dma_rd (dma_pa + (s * 8u), sge, 8u)) return 0x0104u;
        sa = ((uint32) sge[0]) | ((uint32) sge[1] << 8) |
             ((uint32) sge[2] << 16) | ((uint32) sge[3] << 24);
        sl = ((uint32) sge[4]) | ((uint32) sge[5] << 8) |
             ((uint32) sge[6] << 16) | ((uint32) sge[7] << 24);
        ch = ((total_bytes - pos) < sl)? (total_bytes - pos): sl;
        if (ch > 0 && !cia_dma_wr (sa, xbuf + pos, ch)) return 0x0104u;
        pos += ch;
        }
    }
else if (!cia_dma_wr (dma_pa, xbuf, total_bytes)) {
    return 0x0104u;
    }
return 0x0000u;
}

static void kz_exec_cmd (void)
{
uint8 op = kz_mbox[0];
uint8 cmd_id = kz_mbox[1];
uint32 dma_pa = ((uint32) kz_mbox[8]) | (((uint32) kz_mbox[9]) << 8) |
                (((uint32) kz_mbox[10]) << 16) | (((uint32) kz_mbox[11]) << 24);
uint16 stat = 0x0000u;
uint8 buf[256];

kz_cmd_count++;
memset (buf, 0, sizeof (buf));
sim_debug (KZ_DBG_CMD, &kz_dev, "cmd op=0x%02X id=0x%02X ld=%u nsec=%u dma=0x%08X\n",
           op, cmd_id, kz_mbox[7] & 0x1Fu, kz_mbox[2], dma_pa);

switch (op) {
    case 0x01u: {                                       /* FLUSH */
        uint32 i;
        for (i = 0; i < KZ_MAX_LDEVS; i++)
            alpha_disk_flush (&kz_units[i]);
        stat = 0x0000u;
        break;
        }
    case 0x31u:                                         /* START_CHANNEL / CONFIG NOP */
        stat = 0x0000u;
        break;
    case 0x02u:                                         /* READ (single) */
    case 0x33u:                                         /* READ_OLD */
    case 0x82u:                                         /* READ_SG */
    case 0xB3u:                                         /* READ_EXT_SG */
    case 0x03u:                                         /* WRITE (single) */
    case 0x34u:                                         /* WRITE_OLD */
    case 0x83u:                                         /* WRITE_SG */
    case 0xB4u: {                                       /* WRITE_EXT_SG */
        t_bool is_wr = (op == 0x03u || op == 0x34u || op == 0x83u || op == 0xB4u);
        uint32 sg_cnt = (op == 0x82u || op == 0x83u || op == 0xB3u || op == 0xB4u)? kz_mbox[12]: 0u;
        uint32 nsec = kz_mbox[2];
        uint32 lba = ((uint32) kz_mbox[4]) | (((uint32) kz_mbox[5]) << 8) |
                     (((uint32) kz_mbox[6]) << 16) | (((uint32) (kz_mbox[3] & 0xC0u)) << 18);
        uint32 ld = (uint32) (kz_mbox[7] & 0x1Fu);
        if (nsec == 0) nsec = 256u;
        stat = kz_do_rw (ld, lba, nsec, dma_pa, sg_cnt, is_wr);
        break;
        }
    case 0x04u:                                         /* DCDB pass-through */
        stat = 0x000Eu;                                 /* Selection timeout on unused targets */
        break;
    /* OS QUIRK (Linux myrb / NetBSD mlx): v3+ drivers issue Type 5 32-bit LBA R/W (0x36/0xB6/0x37/0xB7), ENQUIRY2 (0x1C), GET_DEVICE_STATE (0x50), and READ_CONFIG2 (0x3D). */
    case 0x36u:                                         /* READ (Type 5, 32-bit LBA) */
    case 0xB6u:                                         /* READ_SG (Type 5, 32-bit LBA) */
    case 0x37u:                                         /* WRITE (Type 5, 32-bit LBA) */
    case 0xB7u: {                                       /* WRITE_SG (Type 5, 32-bit LBA) */
        t_bool is_wr = (op == 0x37u || op == 0xB7u);
        uint32 sg_cnt = (op == 0xB6u || op == 0xB7u)? kz_mbox[12]: 0u;
        uint16 w23 = ((uint16) kz_mbox[2]) | (((uint16) kz_mbox[3]) << 8);
        uint32 nsec = (uint32) (w23 & 0x07FFu);
        uint32 ld = (uint32) ((w23 >> 11) & 0x1Fu);
        uint32 lba = ((uint32) kz_mbox[4]) | (((uint32) kz_mbox[5]) << 8) |
                     (((uint32) kz_mbox[6]) << 16) | (((uint32) kz_mbox[7]) << 24);
        if (nsec == 0) nsec = 0x0800u;
        stat = kz_do_rw (ld, lba, nsec, dma_pa, sg_cnt, is_wr);
        break;
        }
    case 0x1Cu: {                                       /* MYRB_CMD_ENQUIRY2 */
        uint32 dram_sz = 8u * 1024u * 1024u;
        buf[0] = (kz_model == KZ_MODEL_PU)? 0x02u: 0x01u; /* hw_id */
        buf[4] = (kz_model == KZ_MODEL_PU)? 4u: 3u;     /* fw_id major */
        buf[5] = (kz_model == KZ_MODEL_PU)? 6u: 51u;    /* fw_id minor */
        buf[6] = 0u; buf[7] = 'A';
        buf[24] = (uint8) (dram_sz & 0xFFu);
        buf[25] = (uint8) ((dram_sz >> 8) & 0xFFu);
        buf[26] = (uint8) ((dram_sz >> 16) & 0xFFu);
        buf[27] = (uint8) ((dram_sz >> 24) & 0xFFu);
        buf[56] = KZ_NUM_CHANNELS;
        buf[57] = 16u;                                  /* max_targets */
        buf[58] = 64u;                                  /* max_tags */
        buf[59] = KZ_MAX_LDEVS;
        buf[60] = 8u;                                   /* max_arms */
        buf[61] = 4u;                                   /* max_spans */
        buf[62] = 33u; buf[63] = 0u;                    /* max_sge */
        buf[64] = 64u; buf[65] = 0u;                    /* max_drv_cmds */
        buf[66] = 64u; buf[67] = 0u;                    /* max_io_desc */
        buf[68] = 0x00u; buf[69] = 0x01u;               /* max_sectors = 256 (128KB) */
        buf[116] = 0x00u; buf[117] = 0x02u;             /* block_size = 512 */
        cia_dma_wr (dma_pa, buf, 128u);
        stat = 0x0000u;
        break;
        }
    case 0x05u:                                         /* ENQUIRY */
    case 0x53u: {                                       /* ENQUIRY2 */
        uint32 i, nld = 0;
        for (i = 0; i < KZ_MAX_LDEVS; i++) {
            uint32 secs = kz_ldev_sectors (i);
            if (secs > 0) nld = i + 1u;
            buf[4 + i * 4u + 0u] = (uint8) (secs & 0xFFu);
            buf[4 + i * 4u + 1u] = (uint8) ((secs >> 8) & 0xFFu);
            buf[4 + i * 4u + 2u] = (uint8) ((secs >> 16) & 0xFFu);
            buf[4 + i * 4u + 3u] = (uint8) ((secs >> 24) & 0xFFu);
            }
        buf[0] = (uint8) nld;
        buf[36] = 250u;                                 /* Flash age */
        buf[40] = (kz_model == KZ_MODEL_PU)? 6u: 51u;   /* Firmware minor */
        buf[41] = (kz_model == KZ_MODEL_PU)? 4u: 3u;    /* Firmware major */
        /* OS QUIRK (OpenVMS SYS$DRDRIVER): ENQUIRY (0x05) places max_commands at offset 0x2B (43), whereas ENQUIRY2 (0x53) uses offset 0x2E (46). */
        buf[43] = 64u;                                  /* max_commands (0x05) */
        buf[46] = 64u;                                  /* max_commands (0x53) */
        cia_dma_wr (dma_pa, buf, (op == 0x53u)? 132u: 100u);
        stat = 0x0000u;
        break;
        }
    case 0x07u: {                                       /* READ_CONFIG */
        uint32 i, nld = 0;
        for (i = 0; i < KZ_MAX_LDEVS; i++) {
            if (kz_ldev_sectors (i) > 0) nld = i + 1u;
            }
        buf[0] = (uint8) nld;
        cia_dma_wr (dma_pa, buf, 256u);
        stat = 0x0000u;
        break;
        }
    case 0x19u: {                                       /* GET_LOGICAL_DRIVE_INFO */
        uint32 i;
        for (i = 0; i < KZ_MAX_LDEVS; i++) {
            uint32 secs = kz_ldev_sectors (i);
            buf[i * 8u + 0u] = (uint8) (secs & 0xFFu);
            buf[i * 8u + 1u] = (uint8) ((secs >> 8) & 0xFFu);
            buf[i * 8u + 2u] = (uint8) ((secs >> 16) & 0xFFu);
            buf[i * 8u + 3u] = (uint8) ((secs >> 24) & 0xFFu);
            buf[i * 8u + 4u] = (secs > 0)? 0x03u: 0xFFu; /* ONLINE / OFFLINE */
            buf[i * 8u + 5u] = 0x00u;                   /* RAID-0 */
            }
        cia_dma_wr (dma_pa, buf, 64u);
        stat = 0x0000u;
        break;
        }
    case 0x22u:                                         /* GET_REBUILD_PROGRESS */
        stat = 0x0105u;                                 /* No rebuild active */
        break;
    case 0x14u:                                         /* GET_DEVICE_STATE */
    case 0x50u:                                         /* GET_DEVICE_STATE (new) */
        buf[0] = 0x00u;                                 /* Absent physical target unless array */
        cia_dma_wr (dma_pa, buf, 12u);
        stat = 0x0000u;
        break;
    case 0x38u: {                                       /* READ_CONFIG (v2/v3 8-drive table, OpenVMS SYS$DRDRIVER) */
        static uint8 cfgbuf[4096];
        uint32 i, nld = 0;
        memset (cfgbuf, 0, 3364u);
        for (i = 0; i < KZ_MAX_LDEVS; i++) {
            uint32 off = 4u + i * 0x1A4u;
            if (kz_ldev_sectors (i) > 0) {
                nld = i + 1u;
                cfgbuf[off + 0u] = 0x03u;               /* ONLINE */
                cfgbuf[off + 1u] = 0x00u;               /* RAID-0 */
                cfgbuf[off + 2u] = 0x01u;               /* nr_arms = 1 */
                cfgbuf[off + 4u] = 0x01u;               /* Arm 0: nr_disks = 1 */
                }
            else {
                cfgbuf[off + 0u] = 0xFFu;               /* OFFLINE */
                }
            }
        cfgbuf[0] = (uint8) nld;
        cia_dma_wr (dma_pa, cfgbuf, 3364u);
        stat = 0x0000u;
        break;
        }
    case 0x3Cu:                                         /* CONFIG2 */
    case 0x3Du:                                         /* READ_CONFIG2 */
        buf[0] = 0x01u;
        buf[1] = KZ_NUM_CHANNELS;
        cia_dma_wr (dma_pa, buf, 64u);
        stat = 0x0000u;
        break;
    default:
        stat = 0x0104u;                                 /* Invalid command */
        break;
    }

kz_mbox[KZ_REG_STAT_ID] = cmd_id;
kz_mbox[KZ_REG_STAT_LO] = (uint8) (stat & 0xFFu);
kz_mbox[KZ_REG_STAT_HI] = (uint8) ((stat >> 8) & 0xFFu);
kz_odb |= 0x01u;
kz_eval_irq ();
}

static t_stat kz_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
t_bool set_cap = (uptr->capac == 0);
if (set_cap) {
    FILE *f = sim_fopen (cptr, "rb");
    if (f != NULL) {
        uptr->capac = (t_addr) (sim_fsize_ex (f) / KZ_SECTOR_SIZE);
        fclose (f);
        }
    if (uptr->capac == 0)
        uptr->capac = 64u * 1024u;
    }
r = sim_disk_attach (uptr, cptr, KZ_SECTOR_SIZE, 1u, FALSE, 0, NULL, 0, 0);
if (r == SCPE_OK)
    uptr->flags &= ~UNIT_DIS;
else if (set_cap)
    uptr->capac = 0;
return r;
}

static t_stat kz_detach (UNIT *uptr)
{
t_stat r = sim_disk_detach (uptr);
if (r == SCPE_OK)
    uptr->capac = 0;
return r;
}

static t_stat kz_reset (DEVICE *dptr)
{
(void) dptr;
kz_init_pci_cfg ();
memset (kz_mbox, 0, sizeof (kz_mbox));
kz_idb = 0;
kz_odb = 0;
kz_ienb = 0;
kz_cmd_count = 0;
#ifdef ALPHA_CLIPPER
pyxis_set_pci_irq (kz_cfg[0x3C], 16u, &kz_asserted_irq, FALSE);
#else
pyxis_set_pci_irq (kz_cfg[0x3C], 21u, &kz_asserted_irq, FALSE);
#endif
return SCPE_OK;
}

static t_stat kz_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
kz_model = (uint32) val;
kz_init_pci_cfg ();
return SCPE_OK;
}

static t_stat kz_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "%s", (kz_model == KZ_MODEL_PU)?
         "KZPAC / Mylex DAC960PU 3-ch Ultra SCSI RAID (1069:0002)":
         "KZPAC-CB / Mylex DAC960PD 3-ch SCSI RAID (1069:0001)");
return SCPE_OK;
}

static const char *kz_description (DEVICE *dptr)
{
(void) dptr;
return "DEC KZPAC-CB (Mylex DAC960PD/PU) 3-channel PCI SCSI RAID controller (PCI1 slot 9)";
}

static MTAB kz_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "MODEL", NULL,
      NULL, &kz_show_model, NULL, "Display KZPAC / DAC960 model" },
    { MTAB_XTD|MTAB_VDV, KZ_MODEL_PD, NULL, "PD",
      &kz_set_model, NULL, NULL, "Select DAC960PD / KZPAC-CB (1069:0001)" },
    { MTAB_XTD|MTAB_VDV, KZ_MODEL_PU, NULL, "PU",
      &kz_set_model, NULL, NULL, "Select DAC960PU (1069:0002)" },
    { MTAB_XTD|MTAB_VDV, 0, "3 channels, up to 8 logical drives", NULL,
      NULL, NULL, NULL, "Display channel and logical drive limits" },
    { 0 }
    };

static REG kz_reg[] = {
    { DRDATA (MODEL, kz_model, 2) },
    { HRDATA (IDB, kz_idb, 8) },
    { HRDATA (ODB, kz_odb, 8) },
    { HRDATA (IENB, kz_ienb, 8) },
    { DRDATA (CMDS, kz_cmd_count, 32), REG_RO },
    { BRDATA (MBOX, kz_mbox, 16, 8, 16) },
    { NULL }
    };

DEVICE kz_dev = {
    "KZ", kz_units, kz_reg, kz_mod,
    KZ_MAX_LDEVS, 10, 31, 1, 8, 8,
    NULL, NULL, &kz_reset,
    NULL, &kz_attach, &kz_detach,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DISK | DEV_SECTORS | DEV_DEBUG,
    0, kz_debug, NULL, NULL, NULL, &sim_disk_attach_help, NULL, &kz_description
    };

uint32 kz_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit)
{
*hit = FALSE;
#ifdef ALPHA_CLIPPER
if (!kz_is_enabled () || bus != 0 || slot != 5 || func != 0)
#else
if (!kz_is_enabled () || bus != 1 || slot != 9 || func != 0)
#endif
    return 0xFFFFFFFFu;
*hit = TRUE;
{
    uint32 r = reg & 0xFFu;
    uint32 v = kz_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) kz_cfg[(r + 1u) & 0xFFu]) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) kz_cfg[(r + 2u) & 0xFFu]) << 16;
        v |= ((uint32) kz_cfg[(r + 3u) & 0xFFu]) << 24;
        }
    return v;
}
}

void kz_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit)
{
*hit = FALSE;
#ifdef ALPHA_CLIPPER
if (!kz_is_enabled () || bus != 0 || slot != 5 || func != 0)
#else
if (!kz_is_enabled () || bus != 1 || slot != 9 || func != 0)
#endif
    return;
*hit = TRUE;
{
    uint32 r = reg & 0xFFu;
    if (r == 0x10u && lnt == L_LONG) {
        uint32 b = (val == 0xFFFFFFFFu || val == 0xFFFFFFFEu)? 0xFFFFFF81u: ((val & ~0x7Fu) | 1u);
        kz_write_bar (0x10u, b);
        return;
        }
    if (r == 0x14u && lnt == L_LONG) {
        uint32 b = (val == 0xFFFFFFFFu)? 0xFFFFF000u: (val & ~0xFFFu);
        kz_write_bar (0x14u, b);
        return;
        }
    alpha_pci_cfg_wr_bytes (kz_cfg, r, val, lnt, 0x30u, 0x33u);
    if (r == 0x3Cu) kz_eval_irq ();
}
}

static uint32 kz_reg_rd (uint32 off, uint32 lnt)
{
uint32 r = off & 0x7Fu;
uint32 v = 0;
uint32 n = (lnt == L_LONG)? 4u: ((lnt == L_WORD)? 2u: 1u);
uint32 i;
for (i = 0; i < n; i++) {
    uint32 ro = (r + i) & 0x7Fu;
    uint8 b = 0;
    if (ro < 16u) b = kz_mbox[ro];
    else if (ro == KZ_REG_IDB) b = kz_idb;
    else if (ro == KZ_REG_ODB) b = kz_odb;
    else if (ro == KZ_REG_IENB) b = kz_ienb;
    v |= ((uint32) b) << (i * 8u);
    }
return v;
}

static void kz_reg_wr (uint32 off, uint32 val, uint32 lnt)
{
uint32 r = off & 0x7Fu;
uint32 n = (lnt == L_LONG)? 4u: ((lnt == L_WORD)? 2u: 1u);
uint32 i;
for (i = 0; i < n; i++) {
    uint32 ro = (r + i) & 0x7Fu;
    uint8 b = (uint8) ((val >> (i * 8u)) & 0xFFu);
    if (ro < 13u) kz_mbox[ro] = b;
    else if (ro == KZ_REG_IDB) {
        sim_debug (KZ_DBG_REG, &kz_dev, "wr IDB=0x%02X\n", b);
        if (b & 0x08u) {
            memset (kz_mbox, 0, sizeof (kz_mbox));
            kz_odb = 0;
            kz_eval_irq ();
            }
        else {
            if (b & 0x02u) {
                kz_odb &= ~0x01u;
                kz_eval_irq ();
                }
            if (b & 0x01u) {
                kz_exec_cmd ();
                }
            }
        kz_idb = 0;
        }
    else if (ro == KZ_REG_ODB) {
        kz_odb &= ~b;
        kz_eval_irq ();
        }
    else if (ro == KZ_REG_IENB) {
        kz_ienb = b;
        kz_eval_irq ();
        }
    }
}

uint32 kz_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 bar0 = kz_read_bar (0x10u) & 0xFF80u;
*hit = FALSE;
if (!kz_is_enabled () || !(kz_cfg[0x04] & 1u) || bar0 == 0)
    return 0xFFFFFFFFu;
if ((port & 0xFF80u) != bar0)
    return 0xFFFFFFFFu;
*hit = TRUE;
return kz_reg_rd (port & 0x7Fu, lnt);
}

void kz_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 bar0 = kz_read_bar (0x10u) & 0xFF80u;
*hit = FALSE;
if (!kz_is_enabled () || !(kz_cfg[0x04] & 1u) || bar0 == 0)
    return;
if ((port & 0xFF80u) != bar0)
    return;
*hit = TRUE;
kz_reg_wr (port & 0x7Fu, val, lnt);
}

uint32 kz_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit)
{
uint32 bar1 = kz_read_bar (0x14u) & ~0xFFFu;
*hit = FALSE;
if (!kz_is_enabled () || !(kz_cfg[0x04] & 2u) || bar1 == 0)
    return 0xFFFFFFFFu;
if ((addr & ~0xFFFu) != bar1)
    return 0xFFFFFFFFu;
*hit = TRUE;
return kz_reg_rd (addr & 0x7Fu, lnt);
}

void kz_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 bar1 = kz_read_bar (0x14u) & ~0xFFFu;
*hit = FALSE;
if (!kz_is_enabled () || !(kz_cfg[0x04] & 2u) || bar1 == 0)
    return;
if ((addr & ~0xFFFu) != bar1)
    return;
*hit = TRUE;
kz_reg_wr (addr & 0x7Fu, val, lnt);
}

/* ======================================================================
   2. StorageWorks HSZ40 / HSZ50 SCSI Array Controller (BA350 / BA356 / SW800)
      Attached on ISP1020 SCSI Target 5, supporting up to 8 Logical Units (HSZ0..HSZ7)
   ====================================================================== */

#define HSZ_MAX_LUNS            8u
#define HSZ_SECTOR_SIZE         512u
#define HSZ_MODEL_40            0u
#define HSZ_MODEL_50            1u

static uint32 hsz_model = HSZ_MODEL_50;
static uint8  hsz_sense[18] = { 0x70, 0, 0, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

static UNIT hsz_units[HSZ_MAX_LUNS] = {
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE + UNIT_DISABLE, 0) }
    };

t_bool hsz_is_enabled (void)
{
extern DEVICE hsz_dev;
return !(hsz_dev.flags & DEV_DIS);
}

static t_stat hsz_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
t_bool set_cap = (uptr->capac == 0);
if (set_cap) {
    FILE *f = sim_fopen (cptr, "rb");
    if (f != NULL) {
        uptr->capac = (t_addr) (sim_fsize_ex (f) / HSZ_SECTOR_SIZE);
        fclose (f);
        }
    if (uptr->capac == 0)
        uptr->capac = 64u * 1024u;
    }
r = sim_disk_attach (uptr, cptr, HSZ_SECTOR_SIZE, 1u, FALSE, 0, NULL, 0, 0);
if (r == SCPE_OK)
    uptr->flags &= ~UNIT_DIS;
else if (set_cap)
    uptr->capac = 0;
return r;
}

static t_stat hsz_detach (UNIT *uptr)
{
t_stat r = sim_disk_detach (uptr);
if (r == SCPE_OK)
    uptr->capac = 0;
return r;
}

static t_stat hsz_reset (DEVICE *dptr)
{
(void) dptr;
memset (hsz_sense, 0, sizeof (hsz_sense));
hsz_sense[0] = 0x70; hsz_sense[7] = 10;
return SCPE_OK;
}

static t_stat hsz_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
hsz_model = (uint32) val;
return SCPE_OK;
}

static t_stat hsz_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "%s", (hsz_model == HSZ_MODEL_40)?
         "DEC StorageWorks HSZ40 SCSI Array (BA350/BA356/SW800)":
         "DEC StorageWorks HSZ50 SCSI Array (BA350/BA356/SW800)");
return SCPE_OK;
}

static const char *hsz_description (DEVICE *dptr)
{
(void) dptr;
return "DEC StorageWorks HSZ40/HSZ50 multi-LUN SCSI array controller (BA350/BA356/SW800, Target 5)";
}

static MTAB hsz_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "MODEL", NULL,
      NULL, &hsz_show_model, NULL, "Display StorageWorks HSZ model" },
    { MTAB_XTD|MTAB_VDV, HSZ_MODEL_40, NULL, "HSZ40",
      &hsz_set_model, NULL, NULL, "Set controller identity to HSZ40" },
    { MTAB_XTD|MTAB_VDV, HSZ_MODEL_50, NULL, "HSZ50",
      &hsz_set_model, NULL, NULL, "Set controller identity to HSZ50 (default)" },
    { MTAB_XTD|MTAB_VDV, 0, "ISP1020 Target 5, up to 8 LUNs (HSZ0..HSZ7)", NULL,
      NULL, NULL, NULL, "Display SCSI target and LUN topology" },
    { 0 }
    };

static REG hsz_reg[] = {
    { DRDATA (MODEL, hsz_model, 2) },
    { NULL }
    };

DEVICE hsz_dev = {
    "HSZ", hsz_units, hsz_reg, hsz_mod,
    HSZ_MAX_LUNS, 10, 31, 1, 8, 8,
    NULL, NULL, &hsz_reset,
    NULL, &hsz_attach, &hsz_detach,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DISK | DEV_SECTORS,
    0, NULL, NULL, NULL, NULL, &sim_disk_attach_help, NULL, &hsz_description
    };

void hsz_exec_scsi (const uint8 *iocb, uint32 handle, uint8 lun, const uint8 *cdb,
                    uint32 (*dma_xfer)(const uint8 *, uint8 *, uint32, t_bool),
                    void (*status_cb)(uint32, uint16, uint16, uint16, uint32),
                    uint8 *sense_out)
{
static uint8 hbuf[262144];
UNIT *u = (lun < HSZ_MAX_LUNS)? &hsz_units[lun]: NULL;
t_bool lun_ready = (u != NULL && !(u->flags & UNIT_DIS) && (u->flags & UNIT_ATT) && (u->fileref != NULL || u->up7 != NULL));
const char *prod = (hsz_model == HSZ_MODEL_40)? "HSZ40           ": "HSZ50           ";
const char *rev  = (hsz_model == HSZ_MODEL_40)? "V31Z": "V54Z";

if (cdb[0] == 0x12u) {                                  /* INQUIRY */
    if (cdb[1] & 1u) {
        uint8 pg = cdb[2];
        uint32 alen = cdb[4];
        memset (hbuf, 0, 64);
        hbuf[0] = lun_ready? 0x00u: 0x7Fu;
        hbuf[1] = pg;
        if (pg == 0x00u) {
            hbuf[3] = 3u; hbuf[4] = 0x00u; hbuf[5] = 0x80u; hbuf[6] = 0x83u;
            dma_xfer (iocb, hbuf, (alen < 7u)? alen: 7u, TRUE);
            status_cb (handle, 0, 0, 0x0E00u, 0);
            return;
            }
        if (pg == 0x80u) {
            hbuf[3] = 10u; memcpy (hbuf + 4, "BA356-HSZ0", 10);
            hbuf[13] = (uint8) ('0' + (lun & 7u));
            dma_xfer (iocb, hbuf, (alen < 14u)? alen: 14u, TRUE);
            status_cb (handle, 0, 0, 0x0E00u, 0);
            return;
            }
        if (pg == 0x83u) {
            hbuf[3] = 20u;
            hbuf[4] = 0x02u; hbuf[5] = 0x01u; hbuf[7] = 16u;
            memcpy (hbuf + 8, "DEC     HSZ50-LUN", 16);
            hbuf[23] = (uint8) ('0' + (lun & 7u));
            dma_xfer (iocb, hbuf, (alen < 24u)? alen: 24u, TRUE);
            status_cb (handle, 0, 0, 0x0E00u, 0);
            return;
            }
        memset (sense_out, 0, 18);
        sense_out[0] = 0x70; sense_out[2] = 0x05u; sense_out[7] = 10; sense_out[12] = 0x24u;
        memcpy (hsz_sense, sense_out, 18);
        status_cb (handle, 0x02u, 0, 0x0E00u, 0);
        return;
        }
    {
        uint32 alen = (cdb[4] < 36u)? cdb[4]: 36u;
        memset (hbuf, 0, 36);
        hbuf[0] = lun_ready? 0x00u: ((lun == 0)? 0x20u: 0x7Fu);
        hbuf[2] = 0x02u; hbuf[3] = 0x02u; hbuf[4] = 31u; hbuf[7] = 0x22u;
        memcpy (hbuf + 8,  "DEC     ", 8);
        memcpy (hbuf + 16, prod, 16);
        memcpy (hbuf + 32, rev, 4);
        dma_xfer (iocb, hbuf, alen, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        return;
    }
    }

if (cdb[0] == 0xA0u) {                                  /* REPORT LUNS */
    uint32 req_len = (((uint32) cdb[6]) << 24) | (((uint32) cdb[7]) << 16) |
                     (((uint32) cdb[8]) << 8) | cdb[9];
    uint32 i, cnt = 0, total;
    memset (hbuf, 0, 8u + HSZ_MAX_LUNS * 8u);
    for (i = 0; i < HSZ_MAX_LUNS; i++) {
        if (!(hsz_units[i].flags & UNIT_DIS) && (hsz_units[i].flags & UNIT_ATT)) {
            hbuf[8u + cnt * 8u + 1u] = (uint8) i;
            cnt++;
            }
        }
    if (cnt == 0) cnt = 1u;                             /* Always report at least LUN 0 */
    {
        uint32 lbytes = cnt * 8u;
        hbuf[0] = (uint8) ((lbytes >> 24) & 0xFFu);
        hbuf[1] = (uint8) ((lbytes >> 16) & 0xFFu);
        hbuf[2] = (uint8) ((lbytes >> 8) & 0xFFu);
        hbuf[3] = (uint8) (lbytes & 0xFFu);
        total = 8u + lbytes;
    }
    dma_xfer (iocb, hbuf, (req_len < total)? req_len: total, TRUE);
    status_cb (handle, 0, 0, 0x0E00u, 0);
    return;
    }

if (cdb[0] == 0x03u) {                                  /* REQUEST SENSE */
    uint32 alen = (cdb[4] < 18u)? cdb[4]: 18u;
    dma_xfer (iocb, hsz_sense, alen, TRUE);
    status_cb (handle, 0, 0, 0x0E00u, 0);
    return;
    }

if (!lun_ready) {
    memset (sense_out, 0, 18);
    sense_out[0] = 0x70; sense_out[2] = (lun == 0)? 0x02u: 0x05u;
    sense_out[7] = 10; sense_out[12] = (lun == 0)? 0x3Au: 0x25u;
    memcpy (hsz_sense, sense_out, 18);
    status_cb (handle, 0x02u, 0, 0x0E00u, 0);
    return;
    }

switch (cdb[0]) {
    case 0x00u:                                         /* TEST UNIT READY */
    case 0x01u:                                         /* REZERO UNIT */
    case 0x0Bu:                                         /* SEEK(6) */
    case 0x16u:                                         /* RESERVE(6) */
    case 0x17u:                                         /* RELEASE(6) */
    case 0x1Bu:                                         /* START STOP UNIT */
    case 0x1Eu:                                         /* PREVENT/ALLOW */
    case 0x2Bu:                                         /* SEEK(10) */
    case 0x2Fu:                                         /* VERIFY(10) */
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
    case 0x35u:                                         /* SYNCHRONIZE CACHE(10) */
    case 0x91u:                                         /* SYNCHRONIZE CACHE(16) */
        alpha_disk_flush (u);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
    case 0x15u:                                         /* MODE SELECT(6) */
    case 0x55u: {                                       /* MODE SELECT(10) */
        uint32 alen = (cdb[0] == 0x15u)? cdb[4]: ((((uint32) cdb[7]) << 8) | cdb[8]);
        if (alen > sizeof (hbuf)) alen = sizeof (hbuf);
        if (alen > 0) dma_xfer (iocb, hbuf, alen, FALSE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x25u: {                                       /* READ CAPACITY(10) */
        uint32 last_lba = (u->capac > 0)? (uint32) ((u->capac > 0xFFFFFFFFULL)? 0xFFFFFFFFu: (u->capac - 1u)): 0u;
        memset (hbuf, 0, 8);
        hbuf[0] = (uint8) ((last_lba >> 24) & 0xFFu);
        hbuf[1] = (uint8) ((last_lba >> 16) & 0xFFu);
        hbuf[2] = (uint8) ((last_lba >> 8) & 0xFFu);
        hbuf[3] = (uint8) (last_lba & 0xFFu);
        hbuf[6] = (uint8) ((HSZ_SECTOR_SIZE >> 8) & 0xFFu);
        dma_xfer (iocb, hbuf, 8u, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x9Eu: {                                       /* READ CAPACITY(16) */
        t_uint64 last_lba = (u->capac > 0)? (t_uint64) (u->capac - 1u): 0u;
        uint32 alen = (cdb[13] < 32u)? cdb[13]: 32u;
        int b;
        memset (hbuf, 0, 32);
        for (b = 0; b < 8; b++)
            hbuf[7 - b] = (uint8) ((last_lba >> (b * 8)) & 0xFFu);
        hbuf[10] = (uint8) ((HSZ_SECTOR_SIZE >> 8) & 0xFFu);
        dma_xfer (iocb, hbuf, alen, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x1Au:                                         /* MODE SENSE(6) */
    case 0x5Au: {                                       /* MODE SENSE(10) */
        t_bool m10 = (cdb[0] == 0x5Au);
        uint32 pc = (cdb[2] >> 6) & 3u;
        uint32 page = cdb[2] & 0x3Fu;
        uint32 dbd = cdb[1] & 0x08u;
        uint32 pos = m10? 8u: 4u;
        uint32 nsec = (u->capac > 0xFFFFFFFFULL)? 0xFFFFFFFFu: (uint32) u->capac;
        uint32 req_len = m10? ((((uint32) cdb[7]) << 8) | cdb[8]): cdb[4];
        t_bool valid_page = (page == 0x00u || page == 0x01u || page == 0x02u || page == 0x03u ||
                             page == 0x04u || page == 0x08u || page == 0x0Au || page == 0x3Fu);
        if (!valid_page) {
            memset (sense_out, 0, 18);
            sense_out[0] = 0x70; sense_out[2] = 0x05u; sense_out[7] = 10; sense_out[12] = 0x24u;
            memcpy (hsz_sense, sense_out, 18);
            status_cb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        memset (hbuf, 0, 256);
        if (m10) { hbuf[3] = (u->flags & UNIT_RO)? 0x80u: 0x00u; hbuf[7] = dbd? 0u: 8u; }
        else     { hbuf[2] = (u->flags & UNIT_RO)? 0x80u: 0x00u; hbuf[3] = dbd? 0u: 8u; }
        if (!dbd) {
            uint32 nblks_bd = (nsec > 0xFFFFFFu)? 0xFFFFFFu: nsec;
            hbuf[pos + 1] = (uint8) ((nblks_bd >> 16) & 0xFFu);
            hbuf[pos + 2] = (uint8) ((nblks_bd >> 8) & 0xFFu);
            hbuf[pos + 3] = (uint8) (nblks_bd & 0xFFu);
            hbuf[pos + 6] = 0x02u;
            pos += 8u;
            }
        if (page == 0x01u || page == 0x3Fu) {           /* Read-Write Error Recovery */
            hbuf[pos + 0] = 0x01u; hbuf[pos + 1] = 0x0Au;
            if (pc != 1u) { hbuf[pos + 3] = 0x03u; hbuf[pos + 8] = 0x03u; }
            pos += 12u;
            }
        if (page == 0x02u || page == 0x3Fu) {           /* Disconnect-Reconnect */
            hbuf[pos + 0] = 0x02u; hbuf[pos + 1] = 0x0Eu;
            pos += 16u;
            }
        if (page == 0x03u || page == 0x3Fu) {           /* Format Device */
            uint32 spt = 64u;
            hbuf[pos + 0] = 0x03u; hbuf[pos + 1] = 0x16u;
            if (pc != 1u) {
                hbuf[pos + 10] = (uint8) (spt >> 8); hbuf[pos + 11] = (uint8) spt;
                hbuf[pos + 12] = (uint8) (HSZ_SECTOR_SIZE >> 8); hbuf[pos + 13] = (uint8) (HSZ_SECTOR_SIZE & 0xFFu);
                hbuf[pos + 15] = 1u; hbuf[pos + 20] = 0x40u;
                }
            pos += 24u;
            }
        if (page == 0x04u || page == 0x3Fu) {           /* Rigid Disk Geometry */
            uint32 heads = 16u, spt = 64u;
            uint32 ncyl = nsec / (heads * spt);
            if (ncyl == 0u) ncyl = 1u;
            hbuf[pos + 0] = 0x04u; hbuf[pos + 1] = 0x16u;
            if (pc != 1u) {
                hbuf[pos + 2] = (uint8) (ncyl >> 16); hbuf[pos + 3] = (uint8) (ncyl >> 8); hbuf[pos + 4] = (uint8) ncyl;
                hbuf[pos + 5] = (uint8) heads; hbuf[pos + 20] = 0x15u; hbuf[pos + 21] = 0x18u;
                }
            pos += 24u;
            }
        if (page == 0x08u || page == 0x3Fu) {           /* Caching */
            hbuf[pos + 0] = 0x08u; hbuf[pos + 1] = 0x0Au;
            if (pc != 1u) hbuf[pos + 2] = 0x04u;        /* WCE=1 */
            pos += 12u;
            }
        if (page == 0x0Au || page == 0x3Fu) {           /* Control Mode */
            hbuf[pos + 0] = 0x0Au; hbuf[pos + 1] = 0x06u;
            pos += 8u;
            }
        if (m10) { hbuf[0] = (uint8) (((pos - 2u) >> 8) & 0xFFu); hbuf[1] = (uint8) ((pos - 2u) & 0xFFu); }
        else     { hbuf[0] = (uint8) (pos - 1u); }
        dma_xfer (iocb, hbuf, (req_len < pos)? req_len: pos, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x08u: case 0x28u: case 0xA8u:                 /* READ(6/10/12) */
    case 0x0Au: case 0x2Au: case 0xAAu: {               /* WRITE(6/10/12) */
        t_bool is_wr = (cdb[0] == 0x0Au || cdb[0] == 0x2Au || cdb[0] == 0xAAu);
        uint32 lba = 0, cnt = 0;
        t_seccnt done_s = 0;
        t_stat st;
        if (cdb[0] == 0x08u || cdb[0] == 0x0Au) {
            lba = (((uint32) (cdb[1] & 0x1Fu)) << 16) | (((uint32) cdb[2]) << 8) | cdb[3];
            cnt = (cdb[4] == 0)? 256u: cdb[4];
            }
        else if (cdb[0] == 0x28u || cdb[0] == 0x2Au) {
            lba = (((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5];
            cnt = (((uint32) cdb[7]) << 8) | cdb[8];
            }
        else {
            lba = (((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5];
            cnt = (((uint32) cdb[6]) << 24) | (((uint32) cdb[7]) << 16) | (((uint32) cdb[8]) << 8) | cdb[9];
            }
        if (((t_uint64) cnt * (t_uint64) HSZ_SECTOR_SIZE) > sizeof (hbuf)) {
            status_cb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (is_wr) {
            if (u->flags & UNIT_RO) {
                memset (sense_out, 0, 18);
                sense_out[0] = 0x70; sense_out[2] = 0x07; sense_out[7] = 10; sense_out[12] = 0x27;
                memcpy (hsz_sense, sense_out, 18);
                status_cb (handle, 0x02u, 0, 0x0E00u, cnt * HSZ_SECTOR_SIZE);
                break;
                }
            dma_xfer (iocb, hbuf, cnt * HSZ_SECTOR_SIZE, FALSE);
            st = sim_disk_wrsect (u, (t_lba) lba, hbuf, &done_s, (t_seccnt) cnt);
            status_cb (handle, (st == SCPE_OK)? 0u: 0x02u, 0, 0x0E00u, 0);
            }
        else {
            st = sim_disk_rdsect (u, (t_lba) lba, hbuf, &done_s, (t_seccnt) cnt);
            if (st == SCPE_OK) {
                dma_xfer (iocb, hbuf, cnt * HSZ_SECTOR_SIZE, TRUE);
                status_cb (handle, 0, 0, 0x0E00u, 0);
                }
            else {
                status_cb (handle, 0x02u, 0, 0x0E00u, cnt * HSZ_SECTOR_SIZE);
                }
            }
        break;
        }
    default:
        memset (sense_out, 0, 18);
        sense_out[0] = 0x70; sense_out[2] = 0x05; sense_out[7] = 10; sense_out[12] = 0x20;
        memcpy (hsz_sense, sense_out, 18);
        status_cb (handle, 0x02u, 0, 0x0E00u, 0);
        break;
    }
}

/* ======================================================================
   3. Unified Zero-Copy Aligned Disk I/O & GZIP Backing (Miata + Clipper)
   ====================================================================== */

/* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Shared zero-copy
   512B-aligned disk I/O and multi-threaded zlib .gz backing for both
   Miata and Clipper, avoiding per-I/O malloc/memcpy on aligned transfers. */

typedef struct {
    uint32 saved_flags;
    t_bool dirty;
    t_bool is_zblk;
    uint32 blk_id;
    char   *gz_filename;
    char   *tmp_path;
} ALPHA_GZ_STATE;

/* ======================================================================
   FB-030: Authentic DEC Storage Identity Presets
   Per PERIPHERAL_IDENTITY_CATALOG.md §2.1:
     - Clean space-padded ASCII strings (NO copyright markers).
     - Functional equivalence across all presets in a class.
     - Synthetic deterministic serial numbers (SNG-...) only.
   ====================================================================== */

typedef struct {
    const char *preset_id;
    const char *cli_name;
    const char *vendor;                                 /* 8 bytes */
    const char *product;                                /* 16 bytes */
    const char *rev;                                    /* 4 bytes */
    t_bool      is_cdrom;
    t_bool      is_tape;
} ALPHA_STORAGE_PRESET;

static const ALPHA_STORAGE_PRESET alpha_storage_presets[] = {
    { "dec_rz25l", "RZ25L", "DEC     ", "RZ25L           ", "0006", FALSE, FALSE },
    { "dec_rz26l", "RZ26L", "DEC     ", "RZ26L           ", "0440", FALSE, FALSE },
    { "dec_rz28m", "RZ28M", "DEC     ", "RZ28M           ", "0568", FALSE, FALSE },
    { "dec_rz29b", "RZ29B", "DEC     ", "RZ29B           ", "0016", FALSE, FALSE },
    { "dec_rz1db", "RZ1DB", "DEC     ", "RZ1DB-CS        ", "0372", FALSE, FALSE },
    { "dec_rz1fb", "RZ1FB", "DEC     ", "RZ1FB-CA        ", "0372", FALSE, FALSE },
    { "dec_bd036", "BD036", "COMPAQ  ", "BD0366349B      ", "3B05", FALSE, FALSE },
    { "dec_rrd46", "RRD46", "DEC     ", "RRD46           ", "0557", TRUE,  FALSE },
    { "dec_tlz06", "TLZ06", "DEC     ", "TLZ06           ", "04B1", FALSE, TRUE  },
    { "dec_tz88",  "TZ88",  "DEC     ", "TZ88            ", "0016", FALSE, TRUE  },
    { "dec_rz28",  "RZ28",  "DEC     ", "RZ28            ", "0442", FALSE, FALSE },
    { "dec_rz1cb", "RZ1CB", "DEC     ", "RZ1CB-CS        ", "0844", FALSE, FALSE },
    { "dec_rz1gb", "RZ1GB", "DEC     ", "RZ1GB-CA        ", "0372", FALSE, FALSE },
    { "dec_tz89",  "TZ89",  "DEC     ", "TZ89            ", "2250", FALSE, TRUE  }
    };

#define ALPHA_NUM_STORAGE_PRESETS ((uint32) (sizeof (alpha_storage_presets) / sizeof (alpha_storage_presets[0])))
#define ALPHA_PRESET_DEFAULT_DISK 2u                    /* RZ28M */
#define ALPHA_PRESET_DEFAULT_CD   7u                    /* RRD46 */

static uint32 alpha_disk_preset_index (const UNIT *uptr, t_bool is_cd)
{
if (uptr != NULL && uptr->u4 != 0 && (uint32) (uptr->u4 - 1) < ALPHA_NUM_STORAGE_PRESETS)
    return (uint32) (uptr->u4 - 1);
return is_cd ? ALPHA_PRESET_DEFAULT_CD : ALPHA_PRESET_DEFAULT_DISK;
}

void alpha_disk_get_preset (const UNIT *uptr, t_bool is_cd,
                            const char **vendor_out,
                            const char **product_out,
                            const char **rev_out)
{
const ALPHA_STORAGE_PRESET *p = &alpha_storage_presets[alpha_disk_preset_index (uptr, is_cd)];
if (vendor_out)  *vendor_out  = p->vendor;
if (product_out) *product_out = p->product;
if (rev_out)     *rev_out     = p->rev;
}

void alpha_disk_preset_serial (const UNIT *uptr, t_bool is_cd, uint32 bus_id,
                               uint32 unit_id, char out_serial[16])
{
uint32 pidx = alpha_disk_preset_index (uptr, is_cd);
uint32 hash = (0xA1F0u ^ (bus_id * 0x131u) ^ (unit_id * 0x47u) ^ (pidx * 0x9Du)) & 0xFFFFu;
snprintf (out_serial, 16, "SNG-%02X%02X-%04X", bus_id & 0xFFu, unit_id & 0xFFu, hash);
}

t_stat alpha_disk_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 i;
(void) val; (void) desc;
if (uptr == NULL || cptr == NULL || *cptr == '\0')
    return SCPE_ARG;
for (i = 0; i < ALPHA_NUM_STORAGE_PRESETS; i++) {
    if (MATCH_CMD (cptr, alpha_storage_presets[i].cli_name) == 0 ||
        MATCH_CMD (cptr, alpha_storage_presets[i].preset_id) == 0) {
        uptr->u4 = (int32) (i + 1u);
        return SCPE_OK;
        }
    }
return sim_messagef (SCPE_ARG, "%s: Unknown DEC storage preset '%s'\n", sim_uname (uptr), cptr);
}

t_stat alpha_disk_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
t_bool is_cd = (uptr != NULL && uptr->u3 != 0);
const ALPHA_STORAGE_PRESET *p = &alpha_storage_presets[alpha_disk_preset_index (uptr, is_cd)];
char serial[16];
uint32 unit_id = 0;
(void) val; (void) desc;
if (uptr != NULL) {
    DEVICE *dptr = find_dev_from_unit (uptr);
    if (dptr != NULL && dptr->units != NULL)
        unit_id = (uint32) (uptr - dptr->units);
    }
alpha_disk_preset_serial (uptr, is_cd, 0u, unit_id, serial);
fprintf (st, "%.8s %.16s rev %.4s S/N=%s", p->vendor, p->product, p->rev, serial);
return SCPE_OK;
}

static t_bool alpha_disk_ends_with (const char *s, const char *ext)
{
size_t len, elen, i;
if (s == NULL || ext == NULL)
    return FALSE;
len = strlen (s);
elen = strlen (ext);
if (len < elen)
    return FALSE;
for (i = 0; i < elen; i++) {
    if (tolower ((unsigned char) s[len - elen + i]) != tolower ((unsigned char) ext[i]))
        return FALSE;
    }
return TRUE;
}

static void alpha_disk_mark_dirty (UNIT *uptr)
{
if (uptr != NULL && uptr->up7 != NULL)
    ((ALPHA_GZ_STATE *) uptr->up7)->dirty = TRUE;
}

#if defined (HAVE_ZLIB)
static t_bool alpha_disk_is_all_zero (const uint8 *buf, size_t len)
{
size_t i = 0;
while (i + 8u <= len) {
    t_uint64 v;
    memcpy (&v, buf + i, sizeof (v));
    if (v != 0ULL)
        return FALSE;
    i += 8u;
    }
while (i < len) {
    if (buf[i] != 0u)
        return FALSE;
    i++;
    }
return TRUE;
}

static t_stat alpha_disk_open_temp (char **out_path, FILE **out_fp)
{
const char *tmpdir = getenv ("TMPDIR");
char *tmpl;
size_t len;
FILE *fp = NULL;

if (tmpdir == NULL || *tmpdir == '\0')
    tmpdir = "/tmp";
len = strlen (tmpdir) + 32u;
tmpl = (char *) malloc (len);
if (tmpl == NULL)
    return SCPE_MEM;
#if !defined (_WIN32)
{
    int fd;
    size_t tlen = strlen (tmpdir);
    if (tlen > 0 && tmpdir[tlen - 1u] == '/')
        snprintf (tmpl, len, "%ssimh_alpha_gz_XXXXXX", tmpdir);
    else
        snprintf (tmpl, len, "%s/simh_alpha_gz_XXXXXX", tmpdir);
    fd = mkstemp (tmpl);
    if (fd < 0) {
        free (tmpl);
        return SCPE_OPENERR;
        }
    fp = fdopen (fd, "wb+");
    if (fp == NULL) {
        close (fd);
        remove (tmpl);
        free (tmpl);
        return SCPE_OPENERR;
        }
}
#else
snprintf (tmpl, len, "%s\\simh_alpha_gz_%lu.tmp", tmpdir, (unsigned long) clock ());
fp = fopen (tmpl, "wb+");
if (fp == NULL) {
    free (tmpl);
    return SCPE_OPENERR;
    }
#endif
*out_path = tmpl;
*out_fp = fp;
return SCPE_OK;
}

typedef z_stream alpha_z_stream;
#define az_deflateInit2(s,l,m,w,ml,st) deflateInit2 ((s), (l), (m), (w), (ml), (st))
#define az_deflate(s,f)                deflate ((s), (f))
#define az_deflateEnd(s)               deflateEnd ((s))
#define az_deflateReset(s)             deflateReset ((s))
#define az_deflateBound(s,len)         deflateBound ((s), (len))
#define az_inflateInit2(s,w)           inflateInit2 ((s), (w))
#define az_inflate(s,f)                inflate ((s), (f))
#define az_inflateEnd(s)               inflateEnd ((s))
#define az_inflateReset(s)             inflateReset ((s))
#define az_crc32(c,b,l)                crc32 ((c), (b), (l))
#define az_gzopen                      gzopen
#if defined (ZLIB_VERNUM) && (ZLIB_VERNUM >= 0x1240)
#define az_gzbuffer(f,sz)              gzbuffer ((f), (sz))
#else
#define az_gzbuffer(f,sz)              ((void) (f), (void) (sz))
#endif
#define az_gzread                      gzread
#define az_gzwrite                     gzwrite
#define az_gzerror                     gzerror
#define az_gzclose                     gzclose
#define ALPHA_ZLIB_NAME                "zlib"

#if !defined (_WIN32)
#define ALPHA_GZ_CHUNK_SZ              (4u * 1024u * 1024u)
#define ALPHA_GZ_HDR_LEN               24u
#define ALPHA_GZ_TRL_LEN               8u
#define ALPHA_GZ_MAX_THREADS           8u
#define ALPHA_GZ_RD_BLK                (256u * 1024u)
#define ALPHA_GZ_RD_SLOTS              8u
#define ALPHA_GZ_WR_BLK                (1024u * 1024u)
#define ALPHA_GZ_WR_SLOTS              4u

static uint32 alpha_disk_get_le32 (const uint8 *p)
{
return ((uint32) p[0]) | (((uint32) p[1]) << 8) | (((uint32) p[2]) << 16) | (((uint32) p[3]) << 24);
}

static void alpha_disk_put_le32 (uint8 *p, uint32 v)
{
p[0] = (uint8) (v & 0xFFu);
p[1] = (uint8) ((v >> 8) & 0xFFu);
p[2] = (uint8) ((v >> 16) & 0xFFu);
p[3] = (uint8) ((v >> 24) & 0xFFu);
}

static uint32 alpha_disk_thread_count (void)
{
long n = sysconf (_SC_NPROCESSORS_ONLN);
if (n < 1)
    return 2u;
if ((unsigned long) n > ALPHA_GZ_MAX_THREADS)
    return ALPHA_GZ_MAX_THREADS;
return (uint32) n;
}

static t_bool alpha_disk_pread_full (int fd, uint8 *buf, size_t len, off_t off)
{
size_t done = 0;
while (done < len) {
    ssize_t n = pread (fd, buf + done, len - done, off + (off_t) done);
    if (n < 0) {
        if (errno == EINTR)
            continue;
        return FALSE;
        }
    if (n == 0)
        return FALSE;
    done += (size_t) n;
    }
return TRUE;
}

static t_bool alpha_disk_pwrite_full (int fd, const uint8 *buf, size_t len, off_t off)
{
size_t done = 0;
while (done < len) {
    ssize_t n = pwrite (fd, buf + done, len - done, off + (off_t) done);
    if (n < 0) {
        if (errno == EINTR)
            continue;
        return FALSE;
        }
    if (n == 0)
        return FALSE;
    done += (size_t) n;
    }
return TRUE;
}

/* Parallel multi-member SH-tagged gzip decompression */
typedef struct {
    off_t file_off;
    uint32 comp_len;
    off_t out_off;
    uint32 orig_len;
    } ALPHA_GZ_CHUNK;

typedef struct {
    int in_fd;
    int out_fd;
    const ALPHA_GZ_CHUNK *chunks;
    size_t nchunks;
    size_t next_idx;
    t_bool failed;
    pthread_mutex_t mtx;
    } ALPHA_GZ_SH_CTX;

static void *alpha_gz_sh_worker (void *arg)
{
ALPHA_GZ_SH_CTX *ctx = (ALPHA_GZ_SH_CTX *) arg;
alpha_z_stream zs;
uint8 *comp_buf = NULL;
size_t comp_cap = 0;
uint8 *out_buf = (uint8 *) malloc (ALPHA_GZ_CHUNK_SZ);
t_bool zs_init = FALSE;

if (out_buf == NULL) {
    pthread_mutex_lock (&ctx->mtx);
    ctx->failed = TRUE;
    pthread_mutex_unlock (&ctx->mtx);
    return NULL;
    }

memset (&zs, 0, sizeof (zs));
if (az_inflateInit2 (&zs, -15) != Z_OK) {
    free (out_buf);
    pthread_mutex_lock (&ctx->mtx);
    ctx->failed = TRUE;
    pthread_mutex_unlock (&ctx->mtx);
    return NULL;
    }
zs_init = TRUE;

for (;;) {
    size_t idx;
    const ALPHA_GZ_CHUNK *ck;
    uint32 payload_len, exp_crc, exp_isize, got_crc;
    size_t sub_off;
    int zr;

    pthread_mutex_lock (&ctx->mtx);
    if (ctx->failed || ctx->next_idx >= ctx->nchunks) {
        pthread_mutex_unlock (&ctx->mtx);
        break;
        }
    idx = ctx->next_idx++;
    pthread_mutex_unlock (&ctx->mtx);

    ck = &ctx->chunks[idx];
    if (ck->comp_len < ALPHA_GZ_HDR_LEN + ALPHA_GZ_TRL_LEN || ck->orig_len > ALPHA_GZ_CHUNK_SZ) {
        pthread_mutex_lock (&ctx->mtx);
        ctx->failed = TRUE;
        pthread_mutex_unlock (&ctx->mtx);
        break;
        }
    if ((size_t) ck->comp_len > comp_cap) {
        uint8 *nb = (uint8 *) realloc (comp_buf, ck->comp_len);
        if (nb == NULL) {
            pthread_mutex_lock (&ctx->mtx);
            ctx->failed = TRUE;
            pthread_mutex_unlock (&ctx->mtx);
            break;
            }
        comp_buf = nb;
        comp_cap = ck->comp_len;
        }
    if (!alpha_disk_pread_full (ctx->in_fd, comp_buf, ck->comp_len, ck->file_off)) {
        pthread_mutex_lock (&ctx->mtx);
        ctx->failed = TRUE;
        pthread_mutex_unlock (&ctx->mtx);
        break;
        }

    payload_len = ck->comp_len - (ALPHA_GZ_HDR_LEN + ALPHA_GZ_TRL_LEN);
    exp_crc = alpha_disk_get_le32 (comp_buf + ck->comp_len - 8u);
    exp_isize = alpha_disk_get_le32 (comp_buf + ck->comp_len - 4u);
    if (exp_isize != ck->orig_len) {
        pthread_mutex_lock (&ctx->mtx);
        ctx->failed = TRUE;
        pthread_mutex_unlock (&ctx->mtx);
        break;
        }

    az_inflateReset (&zs);
    zs.next_in = comp_buf + ALPHA_GZ_HDR_LEN;
    zs.avail_in = payload_len;
    zs.next_out = out_buf;
    zs.avail_out = ck->orig_len;
    zr = az_inflate (&zs, Z_FINISH);
    if (zr != Z_STREAM_END || zs.total_out != (uLong) ck->orig_len) {
        pthread_mutex_lock (&ctx->mtx);
        ctx->failed = TRUE;
        pthread_mutex_unlock (&ctx->mtx);
        break;
        }
    got_crc = (ck->orig_len > 0u) ? (uint32) az_crc32 (0u, out_buf, ck->orig_len) : 0u;
    if (got_crc != exp_crc) {
        pthread_mutex_lock (&ctx->mtx);
        ctx->failed = TRUE;
        pthread_mutex_unlock (&ctx->mtx);
        break;
        }

    for (sub_off = 0; sub_off < (size_t) ck->orig_len; sub_off += 65536u) {
        size_t step = (size_t) ck->orig_len - sub_off;
        if (step > 65536u)
            step = 65536u;
        if (!alpha_disk_is_all_zero (out_buf + sub_off, step)) {
            if (!alpha_disk_pwrite_full (ctx->out_fd, out_buf + sub_off, step,
                                         ck->out_off + (off_t) sub_off)) {
                pthread_mutex_lock (&ctx->mtx);
                ctx->failed = TRUE;
                pthread_mutex_unlock (&ctx->mtx);
                break;
                }
            }
        }
    }

if (zs_init)
    az_inflateEnd (&zs);
free (comp_buf);
free (out_buf);
return NULL;
}

static int alpha_disk_decompress_sh_parallel (int in_fd, off_t file_size, int out_fd,
                                            uint32 nthreads, t_offset *out_total,
                                            uint32 *out_used_threads)
{
ALPHA_GZ_CHUNK *chunks = NULL;
size_t cap = 0, nchunks = 0;
off_t pos = 0, total_out = 0;
ALPHA_GZ_SH_CTX ctx;
pthread_t *tids;
uint32 i, threads_to_run;

if (file_size < (off_t) (ALPHA_GZ_HDR_LEN + ALPHA_GZ_TRL_LEN))
    return 0;

while (pos < file_size) {
    uint8 hdr[ALPHA_GZ_HDR_LEN];
    uint32 comp_len, orig_len;
    if (!alpha_disk_pread_full (in_fd, hdr, sizeof (hdr), pos)) {
        free (chunks);
        return (nchunks == 0) ? 0 : -1;
        }
    if (hdr[0] != 0x1Fu || hdr[1] != 0x8Bu || hdr[2] != 0x08u || hdr[3] != 0x04u ||
        hdr[10] != 0x0Cu || hdr[11] != 0x00u ||
        hdr[12] != 'S' || hdr[13] != 'H' || hdr[14] != 0x08u || hdr[15] != 0x00u) {
        free (chunks);
        return 0;
        }
    comp_len = alpha_disk_get_le32 (hdr + 16);
    orig_len = alpha_disk_get_le32 (hdr + 20);
    if (comp_len < ALPHA_GZ_HDR_LEN + ALPHA_GZ_TRL_LEN ||
        orig_len > ALPHA_GZ_CHUNK_SZ ||
        pos + (off_t) comp_len > file_size) {
        free (chunks);
        return (nchunks == 0) ? 0 : -1;
        }
    if (nchunks == cap) {
        size_t ncap = (cap == 0) ? 64u : cap * 2u;
        ALPHA_GZ_CHUNK *nc = (ALPHA_GZ_CHUNK *) realloc (chunks, ncap * sizeof (ALPHA_GZ_CHUNK));
        if (nc == NULL) {
            free (chunks);
            return -1;
            }
        chunks = nc;
        cap = ncap;
        }
    chunks[nchunks].file_off = pos;
    chunks[nchunks].comp_len = comp_len;
    chunks[nchunks].out_off = total_out;
    chunks[nchunks].orig_len = orig_len;
    nchunks++;
    pos += (off_t) comp_len;
    total_out += (off_t) orig_len;
    }

if (nchunks == 0) {
    free (chunks);
    return 0;
    }
if (ftruncate (out_fd, total_out) != 0) {
    free (chunks);
    return -1;
    }

threads_to_run = nthreads;
if ((size_t) threads_to_run > nchunks)
    threads_to_run = (uint32) nchunks;
if (threads_to_run < 1u)
    threads_to_run = 1u;

ctx.in_fd = in_fd;
ctx.out_fd = out_fd;
ctx.chunks = chunks;
ctx.nchunks = nchunks;
ctx.next_idx = 0;
ctx.failed = FALSE;
pthread_mutex_init (&ctx.mtx, NULL);

tids = (pthread_t *) calloc (threads_to_run, sizeof (pthread_t));
if (tids == NULL) {
    pthread_mutex_destroy (&ctx.mtx);
    free (chunks);
    return -1;
    }
for (i = 0; i < threads_to_run; i++) {
    if (pthread_create (&tids[i], NULL, alpha_gz_sh_worker, &ctx) != 0) {
        pthread_mutex_lock (&ctx.mtx);
        ctx.failed = TRUE;
        pthread_mutex_unlock (&ctx.mtx);
        break;
        }
    }
for (uint32 j = 0; j < i; j++)
    pthread_join (tids[j], NULL);

free (tids);
pthread_mutex_destroy (&ctx.mtx);
free (chunks);
if (ctx.failed)
    return -1;
*out_total = (t_offset) total_out;
*out_used_threads = threads_to_run;
return 1;
}

/* 3-stage pipelined decompression (Reader -> zlib -> Sparse Writer) */
typedef struct {
    FILE *inf;
    uint8 *buf[ALPHA_GZ_RD_SLOTS];
    size_t len[ALPHA_GZ_RD_SLOTS];
    uint32 head;
    uint32 tail;
    uint32 count;
    t_bool eof;
    t_bool err;
    t_bool abort;
    pthread_mutex_t mtx;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    } ALPHA_GZ_RD_RING;

typedef struct {
    FILE *outf;
    uint8 *buf[ALPHA_GZ_WR_SLOTS];
    size_t len[ALPHA_GZ_WR_SLOTS];
    uint32 head;
    uint32 tail;
    uint32 count;
    t_bool done;
    t_bool err;
    t_offset total;
    pthread_mutex_t mtx;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    } ALPHA_GZ_WR_RING;

static void *alpha_gz_reader_thread (void *arg)
{
ALPHA_GZ_RD_RING *r = (ALPHA_GZ_RD_RING *) arg;
for (;;) {
    uint8 *slot;
    size_t nr;
    t_bool is_eof, is_err;

    pthread_mutex_lock (&r->mtx);
    while (r->count == ALPHA_GZ_RD_SLOTS && !r->abort)
        pthread_cond_wait (&r->not_full, &r->mtx);
    if (r->abort) {
        pthread_mutex_unlock (&r->mtx);
        break;
        }
    slot = r->buf[r->tail];
    pthread_mutex_unlock (&r->mtx);

    nr = fread (slot, 1, ALPHA_GZ_RD_BLK, r->inf);
    is_err = (ferror (r->inf) != 0);
    is_eof = (nr == 0 && feof (r->inf) != 0);

    pthread_mutex_lock (&r->mtx);
    if (is_err) {
        r->err = TRUE;
        r->eof = TRUE;
        pthread_cond_broadcast (&r->not_empty);
        pthread_mutex_unlock (&r->mtx);
        break;
        }
    if (nr > 0) {
        r->len[r->tail] = nr;
        r->tail = (r->tail + 1u) % ALPHA_GZ_RD_SLOTS;
        r->count++;
        }
    if (is_eof) {
        r->eof = TRUE;
        pthread_cond_broadcast (&r->not_empty);
        pthread_mutex_unlock (&r->mtx);
        break;
        }
    pthread_cond_signal (&r->not_empty);
    pthread_mutex_unlock (&r->mtx);
    }
return NULL;
}

static void *alpha_gz_writer_thread (void *arg)
{
ALPHA_GZ_WR_RING *w = (ALPHA_GZ_WR_RING *) arg;
t_offset total = 0;
t_bool tail_zero = FALSE;
t_bool err = FALSE;

for (;;) {
    uint8 *slot;
    size_t len, off;

    pthread_mutex_lock (&w->mtx);
    while (w->count == 0u && !w->done)
        pthread_cond_wait (&w->not_empty, &w->mtx);
    if (w->count == 0u && w->done) {
        pthread_mutex_unlock (&w->mtx);
        break;
        }
    slot = w->buf[w->head];
    len = w->len[w->head];
    pthread_mutex_unlock (&w->mtx);

    for (off = 0; off < len && !err; off += 65536u) {
        size_t step = len - off;
        if (step > 65536u)
            step = 65536u;
        if (total > 0 && alpha_disk_is_all_zero (slot + off, step)) {
            if (sim_fseeko (w->outf, (t_offset) step, SEEK_CUR) != 0)
                err = TRUE;
            else
                tail_zero = TRUE;
            }
        else {
            if (fwrite (slot + off, 1, step, w->outf) != step)
                err = TRUE;
            else
                tail_zero = FALSE;
            }
        total += (t_offset) step;
        }

    pthread_mutex_lock (&w->mtx);
    w->head = (w->head + 1u) % ALPHA_GZ_WR_SLOTS;
    w->count--;
    if (err)
        w->err = TRUE;
    pthread_cond_signal (&w->not_full);
    pthread_mutex_unlock (&w->mtx);
    if (err)
        break;
    }

if (!err && tail_zero && total > 0) {
    if (sim_fseeko (w->outf, total - 1, SEEK_SET) != 0 || fputc (0, w->outf) == EOF)
        err = TRUE;
    }
pthread_mutex_lock (&w->mtx);
w->err = w->err || err;
w->total = total;
pthread_mutex_unlock (&w->mtx);
return NULL;
}

static t_bool alpha_disk_decompress_stream_threaded (FILE *inf, FILE *tmpf, t_offset *out_total)
{
ALPHA_GZ_RD_RING rd;
ALPHA_GZ_WR_RING wr;
pthread_t rt, wt;
t_bool rt_ok = FALSE, wt_ok = FALSE, zs_ok = FALSE, ok = TRUE;
alpha_z_stream zs;
uint32 i;
int cur_rd_slot = -1;

memset (&rd, 0, sizeof (rd));
memset (&wr, 0, sizeof (wr));
memset (&zs, 0, sizeof (zs));
rd.inf = inf;
wr.outf = tmpf;
pthread_mutex_init (&rd.mtx, NULL);
pthread_cond_init (&rd.not_empty, NULL);
pthread_cond_init (&rd.not_full, NULL);
pthread_mutex_init (&wr.mtx, NULL);
pthread_cond_init (&wr.not_empty, NULL);
pthread_cond_init (&wr.not_full, NULL);

for (i = 0; i < ALPHA_GZ_RD_SLOTS; i++) {
    rd.buf[i] = (uint8 *) malloc (ALPHA_GZ_RD_BLK);
    if (rd.buf[i] == NULL) ok = FALSE;
    }
for (i = 0; i < ALPHA_GZ_WR_SLOTS; i++) {
    wr.buf[i] = (uint8 *) malloc (ALPHA_GZ_WR_BLK);
    if (wr.buf[i] == NULL) ok = FALSE;
    }
if (ok && az_inflateInit2 (&zs, 15 + 32) == Z_OK)
    zs_ok = TRUE;
else
    ok = FALSE;

if (ok && pthread_create (&rt, NULL, alpha_gz_reader_thread, &rd) == 0)
    rt_ok = TRUE;
else
    ok = FALSE;

if (ok && pthread_create (&wt, NULL, alpha_gz_writer_thread, &wr) == 0)
    wt_ok = TRUE;
else
    ok = FALSE;

if (ok) {
    t_bool stream_finished = FALSE;
    uint32 wr_idx = 0;
    uint8 *wr_buf = NULL;
    size_t wr_pos = 0;

    for (;;) {
        int zr;
        if (wr_buf == NULL) {
            pthread_mutex_lock (&wr.mtx);
            while (wr.count == ALPHA_GZ_WR_SLOTS && !wr.err)
                pthread_cond_wait (&wr.not_full, &wr.mtx);
            if (wr.err) {
                ok = FALSE;
                pthread_mutex_unlock (&wr.mtx);
                break;
                }
            wr_idx = wr.tail;
            wr_buf = wr.buf[wr_idx];
            wr_pos = 0;
            pthread_mutex_unlock (&wr.mtx);
            }

        if (zs.avail_in == 0u) {
            if (cur_rd_slot >= 0) {
                pthread_mutex_lock (&rd.mtx);
                rd.head = (rd.head + 1u) % ALPHA_GZ_RD_SLOTS;
                rd.count--;
                pthread_cond_signal (&rd.not_full);
                pthread_mutex_unlock (&rd.mtx);
                cur_rd_slot = -1;
                }
            pthread_mutex_lock (&rd.mtx);
            while (rd.count == 0u && !rd.eof)
                pthread_cond_wait (&rd.not_empty, &rd.mtx);
            if (rd.err) {
                ok = FALSE;
                pthread_mutex_unlock (&rd.mtx);
                break;
                }
            if (rd.count == 0u && rd.eof) {
                pthread_mutex_unlock (&rd.mtx);
                if (!stream_finished)
                    ok = FALSE;
                break;
                }
            cur_rd_slot = (int) rd.head;
            zs.next_in = rd.buf[rd.head];
            zs.avail_in = (uint32) rd.len[rd.head];
            pthread_mutex_unlock (&rd.mtx);
            if (stream_finished) {
                if (az_inflateReset (&zs) != Z_OK) {
                    ok = FALSE;
                    break;
                    }
                stream_finished = FALSE;
                }
            }

        if (stream_finished) {
            if (az_inflateReset (&zs) != Z_OK) {
                ok = FALSE;
                break;
                }
            stream_finished = FALSE;
            }

        zs.next_out = wr_buf + wr_pos;
        zs.avail_out = (uint32) (ALPHA_GZ_WR_BLK - wr_pos);
        zr = az_inflate (&zs, Z_NO_FLUSH);
        wr_pos = ALPHA_GZ_WR_BLK - zs.avail_out;
        if (zr == Z_STREAM_END) {
            stream_finished = TRUE;
            }
        else if (zr != Z_OK) {
            ok = FALSE;
            break;
            }

        if (wr_pos == ALPHA_GZ_WR_BLK || stream_finished) {
            if (wr_pos > 0u) {
                pthread_mutex_lock (&wr.mtx);
                wr.len[wr_idx] = wr_pos;
                wr.tail = (wr.tail + 1u) % ALPHA_GZ_WR_SLOTS;
                wr.count++;
                pthread_cond_signal (&wr.not_empty);
                pthread_mutex_unlock (&wr.mtx);
                wr_buf = NULL;
                wr_pos = 0;
                }
            }
        }

    if (ok && wr_buf != NULL && wr_pos > 0u) {
        pthread_mutex_lock (&wr.mtx);
        wr.len[wr_idx] = wr_pos;
        wr.tail = (wr.tail + 1u) % ALPHA_GZ_WR_SLOTS;
        wr.count++;
        pthread_cond_signal (&wr.not_empty);
        pthread_mutex_unlock (&wr.mtx);
        }
    }

pthread_mutex_lock (&rd.mtx);
rd.abort = TRUE;
pthread_cond_broadcast (&rd.not_full);
pthread_mutex_unlock (&rd.mtx);
if (rt_ok) pthread_join (rt, NULL);

pthread_mutex_lock (&wr.mtx);
wr.done = TRUE;
pthread_cond_broadcast (&wr.not_empty);
pthread_mutex_unlock (&wr.mtx);
if (wt_ok) pthread_join (wt, NULL);

if (wr.err) ok = FALSE;
if (ok) *out_total = wr.total;
if (zs_ok) az_inflateEnd (&zs);
for (i = 0; i < ALPHA_GZ_RD_SLOTS; i++) free (rd.buf[i]);
for (i = 0; i < ALPHA_GZ_WR_SLOTS; i++) free (wr.buf[i]);
pthread_mutex_destroy (&rd.mtx);
pthread_cond_destroy (&rd.not_empty);
pthread_cond_destroy (&rd.not_full);
pthread_mutex_destroy (&wr.mtx);
pthread_cond_destroy (&wr.not_empty);
pthread_cond_destroy (&wr.not_full);
return ok;
}

static t_stat alpha_disk_decompress_to_path (UNIT *uptr, const char *gzpath, char **out_tmppath)
{
FILE *tmpf = NULL;
char *tmppath = NULL;
t_offset total = 0;
uint32 nthreads = alpha_disk_thread_count ();
uint32 used_threads = 3u;
int in_fd;
struct stat st;
t_stat r;
int sh_rc = 0;

in_fd = open (gzpath, O_RDONLY);
if (in_fd < 0)
    return sim_messagef (SCPE_OPENERR, "%s: Can't open gzip image '%s': %s\n",
                         sim_uname (uptr), gzpath, strerror (errno));
if (fstat (in_fd, &st) != 0) {
    close (in_fd);
    return sim_messagef (SCPE_IOERR, "%s: Can't stat gzip image '%s': %s\n",
                         sim_uname (uptr), gzpath, strerror (errno));
    }
r = alpha_disk_open_temp (&tmppath, &tmpf);
if (r != SCPE_OK) {
    close (in_fd);
    return sim_messagef (r, "%s: Can't create temporary backing file: %s\n",
                         sim_uname (uptr), strerror (errno));
    }

sh_rc = alpha_disk_decompress_sh_parallel (in_fd, st.st_size, fileno (tmpf), nthreads,
                                           &total, &used_threads);
if (sh_rc == 0) {
    FILE *inf = fdopen (in_fd, "rb");
    if (inf == NULL) {
        close (in_fd);
        fclose (tmpf);
        remove (tmppath);
        free (tmppath);
        return sim_messagef (SCPE_OPENERR, "%s: Can't reopen gzip image '%s'\n",
                             sim_uname (uptr), gzpath);
        }
    (void) lseek (in_fd, 0, SEEK_SET);
    used_threads = 3u;
    if (!alpha_disk_decompress_stream_threaded (inf, tmpf, &total))
        sh_rc = -1;
    fclose (inf);
    }
else {
    close (in_fd);
    }

if (sh_rc < 0 || fflush (tmpf) != 0 || fclose (tmpf) != 0) {
    if (sh_rc < 0)
        fclose (tmpf);
    remove (tmppath);
    free (tmppath);
    return sim_messagef (SCPE_IOERR, "%s: Gzip decompression error on '%s'\n",
                         sim_uname (uptr), gzpath);
    }
sim_messagef (SCPE_OK, "%s: uncompressed '%s' (%llu bytes, %s %uT)\n",
              sim_uname (uptr), gzpath, (unsigned long long) total,
              ALPHA_ZLIB_NAME, used_threads);
*out_tmppath = tmppath;
return SCPE_OK;
}

/* Parallel multi-member chunked gzip compression */
typedef struct {
    uint8 *in_buf;
    size_t in_len;
    uint8 *out_buf;
    size_t out_cap;
    size_t out_len;
    t_uint64 seq;
    int state;                                          /* 0=FREE, 1=READY, 2=BUSY, 3=DONE */
    t_bool err;
    } ALPHA_GZ_CSLOT;

typedef struct {
    ALPHA_GZ_CSLOT *slots;
    uint32 nslots;
    t_bool stop;
    pthread_mutex_t mtx;
    pthread_cond_t cond_work;
    pthread_cond_t cond_done;
    } ALPHA_GZ_CP_CTX;

static void *alpha_gz_compress_worker (void *arg)
{
ALPHA_GZ_CP_CTX *ctx = (ALPHA_GZ_CP_CTX *) arg;
alpha_z_stream zs;
t_bool zs_ok = FALSE;

memset (&zs, 0, sizeof (zs));
if (az_deflateInit2 (&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK)
    zs_ok = TRUE;

for (;;) {
    ALPHA_GZ_CSLOT *best = NULL;
    uint32 i;

    pthread_mutex_lock (&ctx->mtx);
    for (;;) {
        t_uint64 best_seq = ~(t_uint64) 0;
        best = NULL;
        for (i = 0; i < ctx->nslots; i++) {
            if (ctx->slots[i].state == 1 && ctx->slots[i].seq < best_seq) {
                best_seq = ctx->slots[i].seq;
                best = &ctx->slots[i];
                }
            }
        if (best != NULL || ctx->stop)
            break;
        pthread_cond_wait (&ctx->cond_work, &ctx->mtx);
        }
    if (best == NULL) {
        pthread_mutex_unlock (&ctx->mtx);
        break;
        }
    best->state = 2;
    pthread_mutex_unlock (&ctx->mtx);

    if (!zs_ok) {
        best->err = TRUE;
        }
    else {
        uint8 *ob = best->out_buf;
        int zr;
        uint32 crc, orig_len, comp_total;

        az_deflateReset (&zs);
        orig_len = (uint32) best->in_len;
        zs.next_in = best->in_buf;
        zs.avail_in = orig_len;
        zs.next_out = ob + ALPHA_GZ_HDR_LEN;
        zs.avail_out = (uint32) (best->out_cap - (ALPHA_GZ_HDR_LEN + ALPHA_GZ_TRL_LEN));
        zr = az_deflate (&zs, Z_FINISH);
        if (zr != Z_STREAM_END) {
            best->err = TRUE;
            }
        else {
            comp_total = ALPHA_GZ_HDR_LEN + (uint32) zs.total_out + ALPHA_GZ_TRL_LEN;
            crc = (orig_len > 0u) ? (uint32) az_crc32 (0u, best->in_buf, orig_len) : 0u;
            memset (ob, 0, ALPHA_GZ_HDR_LEN);
            ob[0] = 0x1Fu; ob[1] = 0x8Bu; ob[2] = 0x08u; ob[3] = 0x04u;
            ob[8] = 0x00u; ob[9] = 0x03u;
            ob[10] = 0x0Cu; ob[11] = 0x00u;
            ob[12] = 'S'; ob[13] = 'H'; ob[14] = 0x08u; ob[15] = 0x00u;
            alpha_disk_put_le32 (ob + 16, comp_total);
            alpha_disk_put_le32 (ob + 20, orig_len);
            alpha_disk_put_le32 (ob + comp_total - 8u, crc);
            alpha_disk_put_le32 (ob + comp_total - 4u, orig_len);
            best->out_len = (size_t) comp_total;
            best->err = FALSE;
            }
        }

    pthread_mutex_lock (&ctx->mtx);
    best->state = 3;
    pthread_cond_signal (&ctx->cond_done);
    pthread_mutex_unlock (&ctx->mtx);
    }

if (zs_ok)
    az_deflateEnd (&zs);
return NULL;
}

static size_t alpha_disk_read_chunk_full (FILE *fp, uint8 *buf, size_t max_len)
{
size_t got = 0;
while (got < max_len) {
    size_t n = fread (buf + got, 1, max_len - got, fp);
    if (n == 0u)
        break;
    got += n;
    }
return got;
}

static t_stat alpha_disk_compress_from_path (UNIT *uptr, const char *src_path, const char *dst_gzpath)
{
FILE *srcf, *outf = NULL;
size_t path_len, tmplen, out_cap;
char *tmppath = NULL;
t_bool use_tmp = FALSE;
uint32 nthreads = alpha_disk_thread_count ();
uint32 nslots = nthreads + 2u;
ALPHA_GZ_CSLOT *slots = NULL;
ALPHA_GZ_CP_CTX ctx;
pthread_t *tids = NULL;
alpha_z_stream bound_zs;
t_uint64 next_seq = 0, write_seq = 0;
t_bool eof_hit = FALSE;
t_stat r = SCPE_OK;
uint32 i, started = 0;

srcf = sim_fopen (src_path, "rb");
if (srcf == NULL)
    return sim_messagef (SCPE_IOERR, "%s: Can't reopen temp image '%s': %s\n",
                         sim_uname (uptr), src_path, strerror (errno));

path_len = strlen (dst_gzpath);
tmplen = path_len + 16u;
tmppath = (char *) malloc (tmplen);
if (tmppath != NULL) {
    snprintf (tmppath, tmplen, "%s.tmp.gz", dst_gzpath);
    outf = sim_fopen (tmppath, "wb");
    if (outf != NULL)
        use_tmp = TRUE;
    else {
        free (tmppath);
        tmppath = NULL;
        outf = sim_fopen (dst_gzpath, "wb");
        }
    }
else
    outf = sim_fopen (dst_gzpath, "wb");
if (outf == NULL) {
    fclose (srcf);
    free (tmppath);
    return sim_messagef (SCPE_IOERR, "%s: Can't write gzip image '%s': %s\n",
                         sim_uname (uptr), dst_gzpath, strerror (errno));
    }

memset (&bound_zs, 0, sizeof (bound_zs));
out_cap = (size_t) az_deflateBound (&bound_zs, ALPHA_GZ_CHUNK_SZ) +
          ALPHA_GZ_HDR_LEN + ALPHA_GZ_TRL_LEN + 128u;
slots = (ALPHA_GZ_CSLOT *) calloc (nslots, sizeof (ALPHA_GZ_CSLOT));
tids = (pthread_t *) calloc (nthreads, sizeof (pthread_t));
if (slots == NULL || tids == NULL) {
    free (slots);
    free (tids);
    fclose (outf);
    fclose (srcf);
    if (use_tmp) remove (tmppath);
    free (tmppath);
    return SCPE_MEM;
    }
for (i = 0; i < nslots; i++) {
    slots[i].in_buf = (uint8 *) malloc (ALPHA_GZ_CHUNK_SZ);
    slots[i].out_buf = (uint8 *) malloc (out_cap);
    slots[i].out_cap = out_cap;
    if (slots[i].in_buf == NULL || slots[i].out_buf == NULL)
        r = SCPE_MEM;
    }

ctx.slots = slots;
ctx.nslots = nslots;
ctx.stop = FALSE;
pthread_mutex_init (&ctx.mtx, NULL);
pthread_cond_init (&ctx.cond_work, NULL);
pthread_cond_init (&ctx.cond_done, NULL);

if (r == SCPE_OK) {
    for (i = 0; i < nslots && !eof_hit; i++) {
        size_t nr = alpha_disk_read_chunk_full (srcf, slots[i].in_buf, ALPHA_GZ_CHUNK_SZ);
        if (ferror (srcf)) {
            r = SCPE_IOERR;
            break;
            }
        if (nr == 0u) {
            eof_hit = TRUE;
            if (next_seq == 0) {
                slots[i].in_len = 0;
                slots[i].seq = next_seq++;
                slots[i].state = 1;
                }
            break;
            }
        slots[i].in_len = nr;
        slots[i].seq = next_seq++;
        slots[i].state = 1;
        }
    }

if (r == SCPE_OK) {
    for (started = 0; started < nthreads; started++) {
        if (pthread_create (&tids[started], NULL, alpha_gz_compress_worker, &ctx) != 0) {
            if (started == 0u)
                r = SCPE_MEM;
            break;
            }
        }
    }

while (r == SCPE_OK && write_seq < next_seq) {
    uint32 widx = (uint32) (write_seq % nslots);
    size_t nr = 0;

    pthread_mutex_lock (&ctx.mtx);
    while (slots[widx].state != 3)
        pthread_cond_wait (&ctx.cond_done, &ctx.mtx);
    pthread_mutex_unlock (&ctx.mtx);

    if (slots[widx].err) {
        r = SCPE_IOERR;
        break;
        }
    if (fwrite (slots[widx].out_buf, 1, slots[widx].out_len, outf) != slots[widx].out_len) {
        r = SCPE_IOERR;
        break;
        }
    write_seq++;

    if (!eof_hit) {
        nr = alpha_disk_read_chunk_full (srcf, slots[widx].in_buf, ALPHA_GZ_CHUNK_SZ);
        if (ferror (srcf)) {
            r = SCPE_IOERR;
            break;
            }
        }
    pthread_mutex_lock (&ctx.mtx);
    if (!eof_hit && nr > 0u) {
        slots[widx].in_len = nr;
        slots[widx].seq = next_seq++;
        slots[widx].state = 1;
        pthread_cond_signal (&ctx.cond_work);
        }
    else {
        eof_hit = TRUE;
        slots[widx].state = 0;
        }
    pthread_mutex_unlock (&ctx.mtx);
    }

pthread_mutex_lock (&ctx.mtx);
ctx.stop = TRUE;
pthread_cond_broadcast (&ctx.cond_work);
pthread_mutex_unlock (&ctx.mtx);
for (i = 0; i < started; i++)
    pthread_join (tids[i], NULL);

pthread_mutex_destroy (&ctx.mtx);
pthread_cond_destroy (&ctx.cond_work);
pthread_cond_destroy (&ctx.cond_done);
for (i = 0; i < nslots; i++) {
    free (slots[i].in_buf);
    free (slots[i].out_buf);
    }
free (slots);
free (tids);
fclose (srcf);
if (fflush (outf) != 0 || fclose (outf) != 0)
    r = SCPE_IOERR;

if (use_tmp) {
    if (r == SCPE_OK) {
        if (rename (tmppath, dst_gzpath) != 0) {
            remove (dst_gzpath);
            if (rename (tmppath, dst_gzpath) != 0)
                r = SCPE_IOERR;
            }
        }
    if (r != SCPE_OK)
        remove (tmppath);
    free (tmppath);
    }
if (r != SCPE_OK)
    sim_messagef (r, "%s: Gzip compression error saving '%s'\n",
                  sim_uname (uptr), dst_gzpath);
return r;
}

#else /* _WIN32 sequential fallback */
static t_stat alpha_disk_decompress_to_path (UNIT *uptr, const char *gzpath, char **out_tmppath)
{
gzFile gzf;
FILE *tmpf = NULL;
char *tmppath = NULL;
uint8 *buf;
int nr, zerr = Z_OK;
t_offset total = 0;
t_bool tail_zero = FALSE;
t_stat r;

gzf = az_gzopen (gzpath, "rb");
if (gzf == NULL)
    return sim_messagef (SCPE_OPENERR, "%s: Can't open gzip image '%s': %s\n",
                         sim_uname (uptr), gzpath, strerror (errno));
az_gzbuffer (gzf, 65536u);
r = alpha_disk_open_temp (&tmppath, &tmpf);
if (r != SCPE_OK) {
    az_gzclose (gzf);
    return sim_messagef (r, "%s: Can't create temporary backing file: %s\n",
                         sim_uname (uptr), strerror (errno));
    }
buf = (uint8 *) malloc (65536u);
if (buf == NULL) {
    fclose (tmpf);
    remove (tmppath);
    free (tmppath);
    az_gzclose (gzf);
    return SCPE_MEM;
    }
while ((nr = az_gzread (gzf, buf, 65536u)) > 0) {
    if (total > 0 && alpha_disk_is_all_zero (buf, (size_t) nr)) {
        if (sim_fseeko (tmpf, (t_offset) nr, SEEK_CUR) != 0) {
            r = SCPE_IOERR;
            break;
            }
        tail_zero = TRUE;
        }
    else {
        if (fwrite (buf, 1, (size_t) nr, tmpf) != (size_t) nr) {
            r = SCPE_IOERR;
            break;
            }
        tail_zero = FALSE;
        }
    total += (t_offset) nr;
    }
if (nr < 0)
    (void) az_gzerror (gzf, &zerr);
free (buf);
az_gzclose (gzf);
if (r != SCPE_OK || nr < 0 || (zerr != Z_OK && zerr != Z_STREAM_END)) {
    fclose (tmpf);
    remove (tmppath);
    free (tmppath);
    return sim_messagef (SCPE_IOERR, "%s: Gzip decompression error on '%s'\n",
                         sim_uname (uptr), gzpath);
    }
if (tail_zero && total > 0) {
    if (sim_fseeko (tmpf, total - 1, SEEK_SET) != 0 || fputc (0, tmpf) == EOF) {
        fclose (tmpf);
        remove (tmppath);
        free (tmppath);
        return SCPE_IOERR;
        }
    }
if (fflush (tmpf) != 0 || fclose (tmpf) != 0) {
    remove (tmppath);
    free (tmppath);
    return SCPE_IOERR;
    }
sim_messagef (SCPE_OK, "%s: uncompressed '%s' (%llu bytes)\n",
              sim_uname (uptr), gzpath, (unsigned long long) total);
*out_tmppath = tmppath;
return SCPE_OK;
}

static t_stat alpha_disk_compress_from_path (UNIT *uptr, const char *src_path, const char *dst_gzpath)
{
FILE *srcf;
size_t path_len, tmplen;
char *tmppath = NULL;
t_bool use_tmp = FALSE;
gzFile gzf;
uint8 *buf;
size_t nr;
int zclose;
t_stat r = SCPE_OK;

srcf = sim_fopen (src_path, "rb");
if (srcf == NULL)
    return sim_messagef (SCPE_IOERR, "%s: Can't reopen temp image '%s': %s\n",
                         sim_uname (uptr), src_path, strerror (errno));
path_len = strlen (dst_gzpath);
tmplen = path_len + 16u;
tmppath = (char *) malloc (tmplen);
if (tmppath != NULL) {
    snprintf (tmppath, tmplen, "%s.tmp.gz", dst_gzpath);
    gzf = az_gzopen (tmppath, "wb");
    if (gzf != NULL)
        use_tmp = TRUE;
    else {
        free (tmppath);
        tmppath = NULL;
        gzf = az_gzopen (dst_gzpath, "wb");
        }
    }
else
    gzf = az_gzopen (dst_gzpath, "wb");
if (gzf == NULL) {
    fclose (srcf);
    free (tmppath);
    return sim_messagef (SCPE_IOERR, "%s: Can't write gzip image '%s': %s\n",
                         sim_uname (uptr), dst_gzpath, strerror (errno));
    }
az_gzbuffer (gzf, 65536u);
buf = (uint8 *) malloc (65536u);
if (buf == NULL) {
    az_gzclose (gzf);
    fclose (srcf);
    if (use_tmp) remove (tmppath);
    free (tmppath);
    return SCPE_MEM;
    }
while ((nr = fread (buf, 1, 65536u, srcf)) > 0) {
    if (az_gzwrite (gzf, buf, (unsigned int) nr) != (int) nr) {
        r = SCPE_IOERR;
        break;
        }
    }
if (ferror (srcf))
    r = SCPE_IOERR;
free (buf);
fclose (srcf);
zclose = az_gzclose (gzf);
if (zclose != Z_OK)
    r = SCPE_IOERR;
if (use_tmp) {
    if (r == SCPE_OK) {
        if (rename (tmppath, dst_gzpath) != 0) {
            remove (dst_gzpath);
            if (rename (tmppath, dst_gzpath) != 0)
                r = SCPE_IOERR;
            }
        }
    if (r != SCPE_OK)
        remove (tmppath);
    free (tmppath);
    }
if (r != SCPE_OK)
    sim_messagef (r, "%s: Gzip compression error saving '%s'\n",
                  sim_uname (uptr), dst_gzpath);
return r;
}
#endif
#endif

t_stat alpha_disk_set_fmt (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
(void) val;
(void) desc;
if (uptr == NULL)
    return SCPE_IERR;
if (uptr->flags & UNIT_ATT)
    return SCPE_ALATT;
if ((cptr == NULL) || (*cptr == '\0'))
    return SCPE_ARG;
if (MATCH_CMD (cptr, "GZIP") == 0 || MATCH_CMD (cptr, "COMPRESSED") == 0 || MATCH_CMD (cptr, "GZ") == 0) {
#if !defined (HAVE_ZLIB)
    return sim_messagef (SCPE_NOFNC, "%s: GZIP format requires zlib support\n", sim_uname (uptr));
#else
    uptr->flags = (uptr->flags & ~DKUF_FMT) | (DKUF_F_AUTO << DKUF_V_FMT) | ADK_GZIP;
    return SCPE_OK;
#endif
    }
r = sim_disk_set_fmt (uptr, val, cptr, desc);
if (r == SCPE_OK)
    uptr->flags &= ~ADK_GZIP;
return r;
}

t_stat alpha_disk_show_fmt (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
ALPHA_GZ_STATE *gs;
if (uptr == NULL)
    return SCPE_IERR;
gs = (ALPHA_GZ_STATE *) uptr->up7;
if (gs != NULL && gs->is_zblk) {
    fprintf (st, "SIMH-ZBLK format");
    return SCPE_OK;
    }
if (uptr->flags & ADK_GZIP) {
    if (uptr->flags & UNIT_ATT) {
        uint32 inner = DK_GET_FMT (uptr);
        fprintf (st, "GZIP (%s) format",
                 (inner == DKUF_F_VHD) ? "VHD" : (inner == DKUF_F_STD) ? "SIMH" : "RAW");
        }
    else
        fprintf (st, "GZIP format");
    return SCPE_OK;
    }
return sim_disk_show_fmt (st, uptr, val, desc);
}

t_stat alpha_disk_attach (UNIT *uptr, CONST char *cptr, uint32 sector_size)
{
uint32 saved_flags;
t_bool is_gzip = FALSE;
t_bool ro_only, create_vhd = FALSE;
char fbuf[CBUFSIZE];
const char *path = cptr;
t_offset saved_capac;
t_stat r;

if (!(uptr->flags & UNIT_ATTABLE))
    return SCPE_NOATT;
saved_flags = uptr->flags & (DKUF_FMT | ADK_GZIP);
saved_capac = (t_offset) uptr->capac;

if (sim_switches & SWMASK ('F')) {
    char fmtbuf[CBUFSIZE];
    CONST char *rest = get_glyph (cptr, fmtbuf, 0);
    if (*rest == '\0')
        return SCPE_2FARG;
    r = alpha_disk_set_fmt (uptr, 0, fmtbuf, NULL);
    if (r != SCPE_OK)
        return r;
    if (!(uptr->flags & ADK_GZIP) && (DK_GET_FMT (uptr) == DKUF_F_AUTO)) {
        uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
        return sim_messagef (SCPE_ARG, "Invalid override disk format: %s\n", fmtbuf);
        }
    sim_switches &= ~SWMASK ('F');
    strlcpy (fbuf, rest, sizeof (fbuf));
    path = fbuf;
    }

ro_only = ((sim_switches & SWMASK ('R')) != 0) || ((uptr->flags & UNIT_RO) != 0);

/* Auto-detect SMHZBLK1 (SIMH-ZBLK v1) growable+compressed container via Layer 1 simh_blkio. */
if (!(sim_switches & (SWMASK ('C') | SWMASK ('D') | SWMASK ('M') | SWMASK ('N'))) &&
    !(uptr->flags & ADK_GZIP) &&
    simh_zblk_is_zblk_path (path)) {
    int fd;
    uint32 blk_id = SIMH_BLKIO_INVALID_ID;
    bool is_zblk = false;
    int zrc;
#if defined (_WIN32)
    fd = _open (path, (ro_only ? _O_RDONLY : _O_RDWR) | _O_BINARY);
#else
    fd = open (path, ro_only ? O_RDONLY : O_RDWR);
#endif
    if (fd >= 0) {
        zrc = simh_zblk_open_auto_fd (fd, 0ULL, false, (bool) ro_only, &blk_id, &is_zblk);
#if defined (_WIN32)
        _close (fd);
#else
        close (fd);
#endif
        if (zrc != 0) {
            uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
            uptr->capac = (t_addr) saved_capac;
            return sim_messagef (SCPE_OPENERR, "%s: Failed to open SIMH-ZBLK '%s' (err=%d)\n",
                                 sim_uname (uptr), path, zrc);
            }
        if (is_zblk) {
            ALPHA_GZ_STATE *gs = (ALPHA_GZ_STATE *) calloc (1, sizeof (ALPHA_GZ_STATE));
            uint64_t vsz = simh_blkio_get_capacity (blk_id);
            DEVICE *dptr = find_dev_from_unit (uptr);
            if (gs == NULL) {
                simh_blkio_close (blk_id);
                return SCPE_MEM;
                }
            gs->saved_flags = saved_flags;
            gs->is_zblk = TRUE;
            gs->blk_id = blk_id;
            uptr->up7 = gs;
            uptr->filename = (char *) malloc (strlen (path) + 1u);
            if (uptr->filename != NULL)
                strcpy (uptr->filename, path);
            uptr->flags |= UNIT_ATT;
            if (ro_only)
                uptr->flags |= UNIT_RO;
            else
                uptr->flags &= ~UNIT_RO;
            uptr->capac = (t_addr) ((dptr != NULL && (dptr->flags & DEV_SECTORS)) ? (vsz / sector_size) : vsz);
            sim_messagef (SCPE_OK, "%s: '%s' Contains SIMH-ZBLK v1 container (%llu bytes)\n",
                          sim_uname (uptr), path, (unsigned long long) vsz);
            return SCPE_OK;
            }
        simh_blkio_close (blk_id);
        }
    }

if (uptr->flags & ADK_GZIP)
    is_gzip = TRUE;
else if ((DK_GET_FMT (uptr) == DKUF_F_AUTO) &&
         !(sim_switches & (SWMASK ('C') | SWMASK ('D') | SWMASK ('M')))) {
    if (sim_switches & SWMASK ('N'))
        is_gzip = alpha_disk_ends_with (path, ".gz");
    else {
        FILE *probe = sim_fopen (path, "rb");
        if (probe != NULL) {
            uint8 mag[2] = { 0, 0 };
            size_t rd = fread (mag, 1, 2, probe);
            fclose (probe);
            is_gzip = (rd == 2u && mag[0] == 0x1Fu && mag[1] == 0x8Bu);
            }
        else
            is_gzip = alpha_disk_ends_with (path, ".gz");
        }
    }

if (!is_gzip) {
    /* When creating a brand-new .vhd file, auto-select VHD and a 2 GiB default capacity if unset */
    if (!(sim_switches & (SWMASK ('C') | SWMASK ('D') | SWMASK ('M'))) && !ro_only) {
        FILE *ex_chk = (sim_switches & SWMASK ('N')) ? NULL : sim_fopen (path, "rb");
        if (ex_chk != NULL)
            fclose (ex_chk);
        else {
            if ((DK_GET_FMT (uptr) == DKUF_F_AUTO) && alpha_disk_ends_with (path, ".vhd")) {
                sim_disk_set_fmt (uptr, 0, "VHD", NULL);
                create_vhd = TRUE;
                }
            else if (DK_GET_FMT (uptr) == DKUF_F_VHD)
                create_vhd = TRUE;
            if (create_vhd && uptr->capac == 0)
                uptr->capac = (t_addr) (2048ULL * 1024ULL * 1024ULL);
            }
        }
    if (uptr->capac == 0 && !create_vhd) {
        FILE *f = sim_fopen (path, "rb");
        if (f != NULL) {
            t_offset sz = sim_fsize_ex (f);
            DEVICE *dptr = find_dev_from_unit (uptr);
            fclose (f);
            if (sz > 0)
                uptr->capac = (t_addr) ((dptr != NULL && (dptr->flags & DEV_SECTORS)) ? (sz / sector_size) : sz);
            }
        }
    r = sim_disk_attach_ex2 (uptr, path, sector_size, 1u, FALSE, 0, NULL, 0, 0, NULL, 0);
    if (r != SCPE_OK) {
        uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
        uptr->capac = (t_addr) saved_capac;
        }
    else if (create_vhd && uptr->up8 != NULL && ((saved_flags & DKUF_FMT) == (DKUF_F_AUTO << DKUF_V_FMT))) {
        ALPHA_GZ_STATE *gs = (ALPHA_GZ_STATE *) calloc (1, sizeof (ALPHA_GZ_STATE));
        if (gs != NULL) {
            gs->saved_flags = saved_flags;
            uptr->up7 = gs;
            }
        }
    return r;
    }

#if !defined (HAVE_ZLIB)
uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
return sim_messagef (SCPE_NOFNC, "%s: GZIP format requires zlib support\n", sim_uname (uptr));
#else
{
    char *tmppath = NULL;
    t_bool new_file = FALSE;
    t_bool eff_ro = ro_only;
    int32 inner_sw = sim_switches;

    if (ro_only) {
        FILE *chk = sim_fopen (path, "rb");
        if (chk == NULL) {
            uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
            return sim_messagef (SCPE_OPENERR, "%s: Can't open '%s': %s\n",
                                 sim_uname (uptr), path, strerror (errno));
            }
        fclose (chk);
        }
    else if (sim_switches & SWMASK ('N')) {
        FILE *chk = sim_fopen (path, "wb+");
        if (chk == NULL) {
            uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
            return sim_messagef (SCPE_OPENERR, "%s: Can't open '%s': %s\n",
                                 sim_uname (uptr), path, strerror (errno));
            }
        fclose (chk);
        new_file = TRUE;
        }
    else {
        FILE *chk = sim_fopen (path, "rb+");
        if (chk != NULL)
            fclose (chk);
        else {
#if defined (EPERM)
            if (errno == EROFS || errno == EACCES || errno == EPERM) {
#else
            if (errno == EROFS || errno == EACCES) {
#endif
                if ((uptr->flags & UNIT_ROABLE) == 0) {
                    uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
                    return sim_messagef (SCPE_NORO, "%s: Read Only operation not allowed\n", sim_uname (uptr));
                    }
                chk = sim_fopen (path, "rb");
                if (chk == NULL) {
                    uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
                    return sim_messagef (SCPE_OPENERR, "%s: Can't open '%s': %s\n",
                                         sim_uname (uptr), path, strerror (errno));
                    }
                fclose (chk);
                eff_ro = TRUE;
                uptr->flags |= UNIT_RO;
                sim_switches |= SWMASK ('R');
                }
            else {
                if (sim_switches & SWMASK ('E')) {
                    uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
                    return sim_messagef (SCPE_OPENERR, "%s: Can't open '%s': %s\n",
                                         sim_uname (uptr), path, strerror (errno));
                    }
                chk = sim_fopen (path, "wb+");
                if (chk == NULL) {
                    uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
                    return sim_messagef (SCPE_OPENERR, "%s: Can't open '%s': %s\n",
                                         sim_uname (uptr), path, strerror (errno));
                    }
                fclose (chk);
                new_file = TRUE;
                }
            }
        }

    if (new_file) {
        FILE *tmpf = NULL;
        r = alpha_disk_open_temp (&tmppath, &tmpf);
        if (r != SCPE_OK) {
            uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
            sim_switches = inner_sw;
            return sim_messagef (r, "%s: Can't create temporary backing file\n", sim_uname (uptr));
            }
        fclose (tmpf);
        remove (tmppath);
        }
    else {
        r = alpha_disk_decompress_to_path (uptr, path, &tmppath);
        if (r != SCPE_OK) {
            uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
            sim_switches = inner_sw;
            return r;
            }
        }

    /* Attach the uncompressed temp backing image via sim_disk (supports both raw and VHD inside .gz) */
    uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | (DKUF_F_AUTO << DKUF_V_FMT);
    if (alpha_disk_ends_with (path, ".vhd.gz") && new_file) {
        sim_disk_set_fmt (uptr, 0, "VHD", NULL);
        if (uptr->capac == 0)
            uptr->capac = (t_addr) (2048ULL * 1024ULL * 1024ULL);
        }
    r = sim_disk_attach_ex2 (uptr, tmppath, sector_size, 1u, FALSE, 0, NULL, 0, 0, NULL, 0);
    sim_switches = inner_sw;
    if (r != SCPE_OK) {
        remove (tmppath);
        free (tmppath);
        uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
        uptr->capac = (t_addr) saved_capac;
        return r;
        }
    {
        ALPHA_GZ_STATE *gs = (ALPHA_GZ_STATE *) calloc (1, sizeof (ALPHA_GZ_STATE));
        char *orig_name = (char *) calloc (CBUFSIZE, sizeof (char));
        if (gs == NULL || orig_name == NULL) {
            free (gs);
            free (orig_name);
            sim_disk_detach (uptr);
            remove (tmppath);
            free (tmppath);
            uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | saved_flags;
            return SCPE_MEM;
            }
        strlcpy (orig_name, path, CBUFSIZE);
        free (uptr->filename);
        uptr->filename = orig_name;
        uptr->flags |= ADK_GZIP;
        if (eff_ro)
            uptr->flags |= UNIT_RO;
        gs->saved_flags = saved_flags;
        gs->dirty = new_file;
        gs->gz_filename = strdup (path);
        gs->tmp_path = tmppath;
        uptr->up7 = gs;
    }
    return SCPE_OK;
}
#endif
}

t_stat alpha_disk_detach (UNIT *uptr)
{
ALPHA_GZ_STATE *gs = (ALPHA_GZ_STATE *) uptr->up7;
t_stat cr = SCPE_OK;
t_stat dr;
t_bool ro_on_detach = ((uptr->flags & UNIT_RO) != 0);

uptr->up7 = NULL;
if (gs != NULL && gs->is_zblk) {
    simh_blkio_close (gs->blk_id);
    if (uptr->filename != NULL) {
        free (uptr->filename);
        uptr->filename = NULL;
        }
    uptr->flags = (uptr->flags & ~(UNIT_ATT | UNIT_RO | DKUF_FMT | ADK_GZIP)) | gs->saved_flags;
    uptr->capac = 0;
    free (gs);
    return SCPE_OK;
    }
dr = sim_disk_detach (uptr);
if (gs != NULL) {
#if defined (HAVE_ZLIB)
    if (gs->tmp_path != NULL && gs->gz_filename != NULL && gs->dirty && !ro_on_detach)
        cr = alpha_disk_compress_from_path (uptr, gs->tmp_path, gs->gz_filename);
#endif
    if (gs->tmp_path != NULL) {
        remove (gs->tmp_path);
        free (gs->tmp_path);
        }
    free (gs->gz_filename);
    uptr->flags = (uptr->flags & ~(DKUF_FMT | ADK_GZIP)) | gs->saved_flags;
    free (gs);
    }
return (cr != SCPE_OK) ? cr : dr;
}

t_offset alpha_disk_size (UNIT *uptr)
{
ALPHA_GZ_STATE *gs;
t_offset sz;
if (uptr == NULL || !(uptr->flags & UNIT_ATT))
    return 0;
gs = (ALPHA_GZ_STATE *) uptr->up7;
if (gs != NULL && gs->is_zblk)
    return (t_offset) simh_blkio_get_capacity (gs->blk_id);
sz = sim_disk_size (uptr);
if (sz == (t_offset) -1)
    return 0;
return sz;
}

void alpha_disk_flush (UNIT *uptr)
{
ALPHA_GZ_STATE *gs;
if (uptr == NULL || !(uptr->flags & UNIT_ATT))
    return;
gs = (ALPHA_GZ_STATE *) uptr->up7;
if (gs != NULL && gs->is_zblk) {
    (void) simh_blkio_flush_sync (gs->blk_id);
    return;
    }
/* Dispatch guest cache-flush commands strictly through sim_disk's io_flush
   hook; never call raw fflush(u->fileref) / fsync(fileno(u->fileref)). */
if (uptr->io_flush != NULL)
    uptr->io_flush (uptr);
}

t_stat alpha_disk_read_bytes (UNIT *uptr, t_offset offset, uint8 *buf, uint32 len, uint32 *bytes_read)
{
ALPHA_GZ_STATE *gs;
uint32 sec_sz = 512u;
t_lba start_lba;
uint32 head_off;
t_seccnt nsecs, sread = 0;
t_stat r;

if (bytes_read)
    *bytes_read = 0;
if (uptr == NULL || !(uptr->flags & UNIT_ATT))
    return SCPE_UNATT;
if (len == 0)
    return SCPE_OK;
gs = (ALPHA_GZ_STATE *) uptr->up7;
if (gs != NULL && gs->is_zblk) {
    uint64_t cap = simh_blkio_get_capacity (gs->blk_id);
    uint32 to_rd;
    int zrc;
    if (offset < 0 || (uint64_t) offset >= cap) {
        memset (buf, 0, len);
        return SCPE_OK;
        }
    to_rd = (uint32) (((uint64_t) len > cap - (uint64_t) offset) ? (cap - (uint64_t) offset) : (uint64_t) len);
    zrc = simh_blkio_read_sync (gs->blk_id, (uint64_t) offset, to_rd, buf);
    if (zrc != 0)
        return SCPE_IOERR;
    if (to_rd < len)
        memset (buf + to_rd, 0, len - to_rd);
    if (bytes_read)
        *bytes_read = to_rd;
    return SCPE_OK;
    }
if (uptr->up8 == NULL)
    return SCPE_UNATT;
head_off = (uint32) (offset % sec_sz);
start_lba = (t_lba) (offset / sec_sz);
if (head_off == 0 && (len % sec_sz) == 0) {
    uint32 got;
    nsecs = (t_seccnt) (len / sec_sz);
    r = sim_disk_rdsect (uptr, start_lba, buf, &sread, nsecs);
    got = (uint32) sread * sec_sz;
    if (got > len)
        got = len;
    if (got < len)
        memset (buf + got, 0, len - got);
    if (bytes_read)
        *bytes_read = got;
    return r;
    }
{
    uint32 span = head_off + len;
    nsecs = (t_seccnt) ((span + sec_sz - 1u) / sec_sz);
    uint8 *tmp = (uint8 *) malloc ((size_t) nsecs * sec_sz);
    if (tmp == NULL)
        return SCPE_MEM;
    r = sim_disk_rdsect (uptr, start_lba, tmp, &sread, nsecs);
    {
        uint32 avail = (uint32) sread * sec_sz;
        uint32 copy_len = (avail > head_off) ? (avail - head_off) : 0u;
        if (copy_len > len)
            copy_len = len;
        if (copy_len > 0)
            memcpy (buf, tmp + head_off, copy_len);
        if (bytes_read)
            *bytes_read = copy_len;
    }
    free (tmp);
    return r;
}
}

t_stat alpha_disk_write_bytes (UNIT *uptr, t_offset offset, const uint8 *buf, uint32 len, uint32 *bytes_written)
{
ALPHA_GZ_STATE *gs;
uint32 sec_sz = 512u;
t_lba start_lba;
uint32 head_off;
t_seccnt nsecs, swritten = 0;
t_stat r;

if (bytes_written)
    *bytes_written = 0;
if (uptr == NULL || !(uptr->flags & UNIT_ATT))
    return SCPE_UNATT;
if (uptr->flags & UNIT_RO)
    return SCPE_RO;
if (len == 0)
    return SCPE_OK;
gs = (ALPHA_GZ_STATE *) uptr->up7;
if (gs != NULL && gs->is_zblk) {
    uint64_t cap = simh_blkio_get_capacity (gs->blk_id);
    uint32 to_wr;
    int zrc;
    if (offset < 0 || (uint64_t) offset >= cap)
        return SCPE_OK;
    to_wr = (uint32) (((uint64_t) len > cap - (uint64_t) offset) ? (cap - (uint64_t) offset) : (uint64_t) len);
    zrc = simh_blkio_write_sync (gs->blk_id, (uint64_t) offset, to_wr, buf);
    if (zrc != 0)
        return SCPE_IOERR;
    if (bytes_written)
        *bytes_written = to_wr;
    return SCPE_OK;
    }
if (uptr->up8 == NULL)
    return SCPE_UNATT;
head_off = (uint32) (offset % sec_sz);
start_lba = (t_lba) (offset / sec_sz);
if (head_off == 0 && (len % sec_sz) == 0) {
    nsecs = (t_seccnt) (len / sec_sz);
    r = sim_disk_wrsect (uptr, start_lba, (uint8 *) buf, &swritten, nsecs);
    if (swritten > 0)
        alpha_disk_mark_dirty (uptr);
    if (bytes_written) {
        uint32 put = (uint32) swritten * sec_sz;
        *bytes_written = (put > len) ? len : put;
        }
    return r;
    }
{
    uint32 span = head_off + len;
    nsecs = (t_seccnt) ((span + sec_sz - 1u) / sec_sz);
    uint8 *tmp = (uint8 *) calloc ((size_t) nsecs, sec_sz);
    if (tmp == NULL)
        return SCPE_MEM;
    (void) sim_disk_rdsect (uptr, start_lba, tmp, NULL, nsecs);
    memcpy (tmp + head_off, buf, len);
    r = sim_disk_wrsect (uptr, start_lba, tmp, &swritten, nsecs);
    if (swritten > 0)
        alpha_disk_mark_dirty (uptr);
    if (bytes_written) {
        uint32 avail = (uint32) swritten * sec_sz;
        uint32 put = (avail > head_off) ? (avail - head_off) : 0u;
        *bytes_written = (put > len) ? len : put;
        }
    free (tmp);
    return r;
}
}
