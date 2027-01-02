/* alpha_periph.c: Era Peripherals for DEC Alpha AXP (ARM64 native target)
   - TZ0:  SCSI Sequential-Access Tape Drive (DEC TZ88 DLT4000, Target 6)
   - FD0:  Intel 82077AA / uPD765 Floppy Controller + 8237A ISA DMA (IRQ 6)
   - IDE:  CMD646 PCI IDE Controller (Bus 0 Slot 4, IDE0..IDE3)
   - SB:   ESS1888 / SoundBlaster 16 ISA Audio (0x220..0x22F, IRQ 5)
   - KBD:  i8042 PS/2 Keyboard & Mouse Controller (0x60/0x64, IRQ 1 / IRQ 12)
   - VGA:  PCI VGA Framebuffer (S3 Trio64V+ 5333:8811, Bus 1 Slot 12)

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
#include "alpha_fb_hotkey.h"
#include "alpha_clip.h"
#include "alpha_sleep.h"
#include "alpha_logo_8bit.h"
#if !defined(ALPHA_CLIPPER) && !defined(ALPHA_ALCOR) && !defined(ALPHA_DEC3000) && !defined(ALPHA_TURBOLASER)
#include "alpha_banner.h"
#endif
#include <stdatomic.h>
#include "sim_tape.h"

/* ======================================================================
   1. SCSI Sequential-Access Tape Drive Family (TZ0, ISP1020 Target 6)
      Supports DEC TZ30/TK50Z-GA, TZ85/86/87 (DLT2000), TZ88/89 (DLT4000/7000),
      DLT8000/SDLT220/SDLT320, TLZ04/06 (DDS-1), TLZ07/09 (DDS-2),
      TLZ10/DAT40/DAT72 (DDS-3/4), LTO-1..4, and DEC TSZ07 9-track bridge.
   ====================================================================== */

typedef struct {
    const char *cli_name;
    const char *vendor;                                 /* 8 bytes */
    const char *product;                                /* 16 bytes */
    const char *rev;                                    /* 4 bytes */
    uint8       density;                                /* SCSI density code */
    t_bool      compression;                            /* HW DCLZ/IDRC compression */
    uint32      capac_mb;                               /* Native capacity in MB */
    const char *desc;
    } TZ_MODEL_INFO;

static const TZ_MODEL_INFO tz_models[] = {
    { "TZ30",    "DEC     ", "TZ30            ", "0200", 0x0Fu, FALSE,    95u, "DEC TZ30 CompacTape I/II (95MB native SCSI)" },
    { "TK50Z",   "DEC     ", "TK50Z-GA        ", "0100", 0x0Fu, FALSE,   296u, "DEC TK50Z-GA CompacTape I/II SCSI bridge (95-296MB)" },
    { "TZ85",    "DEC     ", "TZ85            ", "0510", 0x17u, FALSE,  2600u, "DEC TZ85 DLTtape III (2.6GB)" },
    { "TZ86",    "DEC     ", "TZ86            ", "0610", 0x18u, TRUE,   6000u, "DEC TZ86 DLTtape III (6GB)" },
    { "TZ87",    "DEC     ", "TZ87            ", "0710", 0x19u, TRUE,  10000u, "DEC TZ87 / DLT2000 DLTtape IIIXT (10GB)" },
    { "TZ88",    "DEC     ", "TZ88            ", "CD50", 0x1Au, TRUE,  20000u, "DEC TZ88 / DLT4000 DLTtape IV (20GB)" },
    { "TZ89",    "DEC     ", "TZ89            ", "2250", 0x1Bu, TRUE,  35000u, "DEC TZ89 / DLT7000 DLTtape IV (35GB)" },
    { "DLT8000", "QUANTUM ", "DLT8000         ", "0250", 0x41u, TRUE,  40000u, "Quantum DLT8000 DLTtape IV (40GB)" },
    { "SDLT220", "QUANTUM ", "SuperDLT1       ", "2929", 0x48u, TRUE, 110000u, "Quantum SuperDLT 220 (110GB)" },
    { "SDLT320", "QUANTUM ", "SDLT320         ", "4D4D", 0x49u, TRUE, 160000u, "Quantum SuperDLT 320 (160GB)" },
    { "TLZ04",   "DEC     ", "TLZ04           ", "0417", 0x13u, FALSE,  1200u, "DEC TLZ04 DDS-1 DAT (1.2GB)" },
    { "TLZ06",   "DEC     ", "TLZ06           ", "044B", 0x13u, TRUE,   2000u, "DEC TLZ06 DDS-1 DCLZ DAT (2.0GB)" },
    { "TLZ07",   "DEC     ", "TLZ07           ", "044C", 0x24u, TRUE,   4000u, "DEC TLZ07 DDS-2 DAT (4.0GB)" },
    { "TLZ09",   "DEC     ", "TLZ09           ", "0175", 0x24u, TRUE,   4000u, "DEC TLZ09 DDS-2 DAT (4.0GB)" },
    { "TLZ10",   "DEC     ", "TLZ10           ", "01CD", 0x25u, TRUE,  12000u, "DEC TLZ10 DDS-3 DAT (12GB)" },
    { "DAT40",   "HP      ", "C5683A          ", "C109", 0x26u, TRUE,  20000u, "HP DAT40 / DDS-4 (20GB)" },
    { "DAT72",   "HP      ", "C7438A          ", "ZP5A", 0x47u, TRUE,  36000u, "HP DAT72 (36GB)" },
    { "LTO1",    "HP      ", "Ultrium 1-SCSI  ", "E31R", 0x40u, TRUE, 100000u, "LTO Ultrium 1 (100GB)" },
    { "LTO2",    "HP      ", "Ultrium 2-SCSI  ", "F63W", 0x42u, TRUE, 200000u, "LTO Ultrium 2 (200GB)" },
    { "LTO3",    "HP      ", "Ultrium 3-SCSI  ", "G54Z", 0x44u, TRUE, 400000u, "LTO Ultrium 3 (400GB)" },
    { "LTO4",    "HP      ", "Ultrium 4-SCSI  ", "H56W", 0x46u, TRUE, 800000u, "LTO Ultrium 4 (800GB)" },
    { "TSZ07",   "DEC     ", "TSZ07           ", "0300", 0x03u, FALSE,   140u, "DEC TSZ07 Kennedy/Cipher 9-track SCSI bridge (1600/6250 bpi)" }
    };

#define TZ_MODEL_DEFAULT        5                       /* TZ88 */
#define TZ_NUM_MODELS           ((uint32) (sizeof (tz_models) / sizeof (tz_models[0])))

static uint32 tz_model_idx = TZ_MODEL_DEFAULT;
static uint32 tz_fixed_blk = 512u;
static t_bool tz_compress_en = TRUE;

static UNIT tz_units[1] = {
    { UDATA (NULL, UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0) }
    };

static void tz_apply_model_caps (UNIT *uptr)
{
const TZ_MODEL_INFO *m = &tz_models[tz_model_idx];
uptr->capac = ((t_addr) m->capac_mb) * 1024u * 1024u;
tz_compress_en = m->compression;
}

static t_stat tz_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 i;
(void) desc;
if (cptr != NULL && *cptr != 0) {
    for (i = 0; i < TZ_NUM_MODELS; i++) {
        if (strcmp (cptr, tz_models[i].cli_name) == 0) {
            tz_model_idx = i;
            tz_apply_model_caps (uptr);
            return SCPE_OK;
            }
        }
    return SCPE_ARG;
    }
if (val >= 0 && (uint32) val < TZ_NUM_MODELS) {
    tz_model_idx = (uint32) val;
    tz_apply_model_caps (uptr);
    return SCPE_OK;
    }
return SCPE_ARG;
}

static t_stat tz_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
const TZ_MODEL_INFO *m = &tz_models[tz_model_idx];
(void) uptr; (void) val; (void) desc;
fprintf (st, "%s (%s, density=0x%02X, %uMB)", m->cli_name, m->desc, m->density, m->capac_mb);
return SCPE_OK;
}

static t_stat tz_attach (UNIT *uptr, CONST char *cptr)
{
tz_apply_model_caps (uptr);
return sim_tape_attach (uptr, cptr);
}

static t_stat tz_detach (UNIT *uptr)
{
return sim_tape_detach (uptr);
}

static t_stat tz_reset (DEVICE *dptr)
{
(void) dptr;
tz_fixed_blk = 512u;
tz_apply_model_caps (&tz_units[0]);
sim_tape_rewind (&tz_units[0]);
return SCPE_OK;
}

static const char *tz_description (DEVICE *dptr)
{
(void) dptr;
return "DEC/StorageWorks SCSI tape drive (TZ30/TK50Z/TZ85-89/DLT/SDLT/TLZ/DAT/LTO/TSZ07, target 6)";
}

static MTAB tz_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "MODEL", "MODEL",
      &tz_set_model, &tz_show_model, NULL, "Select or display SCSI tape drive model" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "TZ30",    &tz_set_model, NULL, NULL, "DEC TZ30 CompacTape I/II" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "TK50Z",   &tz_set_model, NULL, NULL, "DEC TK50Z-GA CompacTape bridge" },
    { MTAB_XTD|MTAB_VDV, 2, NULL, "TZ85",    &tz_set_model, NULL, NULL, "DEC TZ85 DLTtape III" },
    { MTAB_XTD|MTAB_VDV, 3, NULL, "TZ86",    &tz_set_model, NULL, NULL, "DEC TZ86 DLTtape III/IIIXT" },
    { MTAB_XTD|MTAB_VDV, 4, NULL, "TZ87",    &tz_set_model, NULL, NULL, "DEC TZ87 DLT2000" },
    { MTAB_XTD|MTAB_VDV, 5, NULL, "TZ88",    &tz_set_model, NULL, NULL, "DEC TZ88 DLT4000 (default)" },
    { MTAB_XTD|MTAB_VDV, 6, NULL, "TZ89",    &tz_set_model, NULL, NULL, "DEC TZ89 DLT7000" },
    { MTAB_XTD|MTAB_VDV, 7, NULL, "DLT8000", &tz_set_model, NULL, NULL, "Quantum DLT8000" },
    { MTAB_XTD|MTAB_VDV, 8, NULL, "SDLT220", &tz_set_model, NULL, NULL, "Quantum SuperDLT 220" },
    { MTAB_XTD|MTAB_VDV, 9, NULL, "SDLT320", &tz_set_model, NULL, NULL, "Quantum SuperDLT 320" },
    { MTAB_XTD|MTAB_VDV,10, NULL, "TLZ04",   &tz_set_model, NULL, NULL, "DEC TLZ04 DDS-1" },
    { MTAB_XTD|MTAB_VDV,11, NULL, "TLZ06",   &tz_set_model, NULL, NULL, "DEC TLZ06 DDS-1 DCLZ" },
    { MTAB_XTD|MTAB_VDV,12, NULL, "TLZ07",   &tz_set_model, NULL, NULL, "DEC TLZ07 DDS-2" },
    { MTAB_XTD|MTAB_VDV,13, NULL, "TLZ09",   &tz_set_model, NULL, NULL, "DEC TLZ09 DDS-2" },
    { MTAB_XTD|MTAB_VDV,14, NULL, "TLZ10",   &tz_set_model, NULL, NULL, "DEC TLZ10 DDS-3" },
    { MTAB_XTD|MTAB_VDV,15, NULL, "DAT40",   &tz_set_model, NULL, NULL, "HP DAT40 / DDS-4" },
    { MTAB_XTD|MTAB_VDV,16, NULL, "DAT72",   &tz_set_model, NULL, NULL, "HP DAT72" },
    { MTAB_XTD|MTAB_VDV,17, NULL, "LTO1",    &tz_set_model, NULL, NULL, "LTO Ultrium 1" },
    { MTAB_XTD|MTAB_VDV,18, NULL, "LTO2",    &tz_set_model, NULL, NULL, "LTO Ultrium 2" },
    { MTAB_XTD|MTAB_VDV,19, NULL, "LTO3",    &tz_set_model, NULL, NULL, "LTO Ultrium 3" },
    { MTAB_XTD|MTAB_VDV,20, NULL, "LTO4",    &tz_set_model, NULL, NULL, "LTO Ultrium 4" },
    { MTAB_XTD|MTAB_VDV,21, NULL, "TSZ07",   &tz_set_model, NULL, NULL, "DEC TSZ07 9-track bridge" },
    { MTAB_XTD|MTAB_VDV, 0, "SCSI target 6 (ISP1020)", NULL,
      NULL, NULL, NULL, "Display SCSI target assignment" },
    { MTAB_XTD|MTAB_VDV, 0, "S/N=CX8800006", NULL,
      NULL, NULL, NULL, "Display tape drive serial number" },
    { 0 }
    };

static REG tz_reg[] = {
    { DRDATA (MODEL, tz_model_idx, 5) },
    { DRDATA (BLKLEN, tz_fixed_blk, 24) },
    { FLDATA (COMP, tz_compress_en, 0) },
    { NULL }
    };

DEVICE tz_dev = {
    "TZ", tz_units, tz_reg, tz_mod,
    1, 10, 31, 1, 8, 8,
    NULL, NULL, &tz_reset,
    NULL, &tz_attach, &tz_detach,
    NULL, DEV_DISABLE | DEV_TAPE, 0, NULL,
    NULL, NULL, NULL, &sim_tape_attach_help, NULL, &tz_description
    };

static void tz_build_mode_pages (uint8 *buf, uint8 pc, UNIT *u, uint32 *out_len, t_bool mode10)
{
const TZ_MODEL_INFO *m = &tz_models[tz_model_idx];
uint32 pos = mode10? 8u: 4u;
memset (buf, 0, 64);
if (mode10) {
    buf[3] = sim_tape_wrp (u)? 0x80u: 0x00u;
    buf[7] = 8u;
    }
else {
    buf[2] = sim_tape_wrp (u)? 0x80u: 0x00u;
    buf[3] = 8u;
    }
buf[pos + 0] = m->density;
buf[pos + 5] = (uint8) ((tz_fixed_blk >> 16) & 0xFFu);
buf[pos + 6] = (uint8) ((tz_fixed_blk >> 8) & 0xFFu);
buf[pos + 7] = (uint8) (tz_fixed_blk & 0xFFu);
pos += 8u;
if (pc == 0x0Fu || pc == 0x3Fu) {                       /* Data Compression Mode Page 0x0F */
    buf[pos + 0] = 0x0Fu; buf[pos + 1] = 14u;
    buf[pos + 2] = (m->compression && tz_compress_en)? 0x80u: 0x00u; /* DCE */
    buf[pos + 3] = m->compression? 0x80u: 0x00u;        /* DDE */
    buf[pos + 7] = m->compression? 0x10u: 0x00u;        /* DCLZ / IDRC */
    pos += 16u;
    }
if (pc == 0x10u || pc == 0x3Fu) {                       /* Device Configuration Page 0x10 */
    buf[pos + 0] = 0x10u; buf[pos + 1] = 14u;
    buf[pos + 14] = (m->compression && tz_compress_en)? 0x01u: 0x00u;
    pos += 16u;
    }
if (mode10) {
    uint32 ml = pos - 2u;
    buf[0] = (uint8) ((ml >> 8) & 0xFFu);
    buf[1] = (uint8) (ml & 0xFFu);
    }
else {
    buf[0] = (uint8) (pos - 1u);
    }
*out_len = pos;
}

void tz_exec_scsi (const uint8 *iocb, uint32 handle, uint8 lun, const uint8 *cdb,
                   uint32 (*dma_xfer)(const uint8 *, uint8 *, uint32, t_bool),
                   void (*status_cb)(uint32, uint16, uint16, uint16, uint32),
                   uint8 *sense_buf)
{
UNIT *u = &tz_units[0];
const TZ_MODEL_INFO *m = &tz_models[tz_model_idx];
static uint8 tbuf[262144];

if ((tz_dev.flags & DEV_DIS) || (u->flags & UNIT_DIS) ||
    !(u->flags & UNIT_ATT) || u->fileref == NULL) {
    status_cb (handle, 0, 0x0001u, 0x0100u, 0);         /* CS_INCOMPLETE + SF_GOT_BUS -> selection timeout */
    return;
    }
if (lun != 0) {
    if (cdb[0] == 0x12) {
        uint32 alen = (cdb[4] < 36u)? cdb[4]: 36u;
        memset (tbuf, 0, 36);
        tbuf[0] = 0x7F;
        dma_xfer (iocb, tbuf, alen, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        }
    else {
        memset (sense_buf, 0, 18);
        sense_buf[0] = 0x70; sense_buf[2] = 0x05; sense_buf[7] = 10; sense_buf[12] = 0x25;
        status_cb (handle, 0x02u, 0, 0x0E00u, 0);
        }
    return;
    }

/* OS QUIRK (OpenVMS MKDRIVER / BACKUP): SIMH sim_tape sets UNIT_TAPE_PNU on MTSE_EOM
   for legacy TM11/TS11 drives, which causes a subsequent reverse SPACE(6) (-1) to return
   MTSE_OK without crossing the trailing EOD filemark (%BACKUP-F-POSITERR / OPINCOMPL).
   SCSI-2 sequential-access drives do not use PNU semantics; clear it before each CDB. */
MT_CLR_PNU (u);

switch (cdb[0]) {
    case 0x00:                                          /* TEST UNIT READY */
    case 0x1E:                                          /* PREVENT/ALLOW */
    case 0x1B:                                          /* LOAD/UNLOAD */
        if (cdb[0] == 0x1B && (cdb[4] & 1u) == 0)
            sim_tape_rewind (u);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
    case 0x01:                                          /* REWIND */
        sim_tape_rewind (u);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
    case 0x03: {                                        /* REQUEST SENSE */
        uint32 alen = (cdb[4] < 18u)? cdb[4]: 18u;
        dma_xfer (iocb, sense_buf, alen, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x05: {                                        /* READ BLOCK LIMITS */
        memset (tbuf, 0, 6);
        tbuf[1] = 0x04; tbuf[2] = 0x00; tbuf[3] = 0x00; /* Max 256KB */
        tbuf[4] = 0x00; tbuf[5] = 0x01;                 /* Min 1 byte */
        dma_xfer (iocb, tbuf, 6u, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x12: {                                        /* INQUIRY (Standard & VPD) */
        if (cdb[1] & 1u) {                              /* EVPD=1 */
            uint8 pg = cdb[2];
            uint32 alen = cdb[4];
            memset (tbuf, 0, 64);
            tbuf[0] = 0x01; tbuf[1] = pg;
            if (pg == 0x00u) {
                tbuf[3] = 2u; tbuf[4] = 0x00u; tbuf[5] = 0x80u;
                dma_xfer (iocb, tbuf, (alen < 6u)? alen: 6u, TRUE);
                status_cb (handle, 0, 0, 0x0E00u, 0);
                break;
                }
            if (pg == 0x80u) {
                tbuf[3] = 10u; memcpy (tbuf + 4, "CX88000006", 10);
                dma_xfer (iocb, tbuf, (alen < 14u)? alen: 14u, TRUE);
                status_cb (handle, 0, 0, 0x0E00u, 0);
                break;
                }
            }
        {
            uint32 alen = (cdb[4] < 36u)? cdb[4]: 36u;
            memset (tbuf, 0, 36);
            tbuf[0] = 0x01;                             /* Sequential-access */
            tbuf[1] = 0x80;                             /* Removable */
            tbuf[2] = 0x02; tbuf[3] = 0x02; tbuf[4] = 31;
            memcpy (tbuf + 8,  m->vendor, 8);
            memcpy (tbuf + 16, m->product, 16);
            memcpy (tbuf + 32, m->rev, 4);
            dma_xfer (iocb, tbuf, alen, TRUE);
            status_cb (handle, 0, 0, 0x0E00u, 0);
        }
        break;
        }
    case 0x1A: {                                        /* MODE SENSE(6) */
        uint32 out_len = 0, alen;
        tz_build_mode_pages (tbuf, (uint8) (cdb[2] & 0x3Fu), u, &out_len, FALSE);
        alen = (cdb[4] < out_len)? cdb[4]: out_len;
        dma_xfer (iocb, tbuf, alen, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x5A: {                                        /* MODE SENSE(10) */
        uint32 out_len = 0, req_len = (((uint32) cdb[7]) << 8) | cdb[8], alen;
        tz_build_mode_pages (tbuf, (uint8) (cdb[2] & 0x3Fu), u, &out_len, TRUE);
        alen = (req_len < out_len)? req_len: out_len;
        dma_xfer (iocb, tbuf, alen, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x15:                                          /* MODE SELECT(6) */
    case 0x55: {                                        /* MODE SELECT(10) */
        uint32 alen = (cdb[0] == 0x15)? cdb[4]: ((((uint32) cdb[7]) << 8) | cdb[8]);
        uint32 hdr = (cdb[0] == 0x15)? 4u: 8u;
        uint32 bd_len;
        if (alen > 64u) alen = 64u;
        if (alen > 0) {
            dma_xfer (iocb, tbuf, alen, FALSE);
            bd_len = (cdb[0] == 0x15)? tbuf[3]: ((((uint32) tbuf[6]) << 8) | tbuf[7]);
            if (bd_len >= 8u && alen >= (hdr + 8u)) {
                uint32 bl = (((uint32) tbuf[hdr + 5]) << 16) |
                            (((uint32) tbuf[hdr + 6]) << 8) |
                            tbuf[hdr + 7];
                if (bl <= 262144u) tz_fixed_blk = bl;
                }
            if (m->compression && alen >= (hdr + bd_len + 4u) && (tbuf[hdr + bd_len] & 0x3Fu) == 0x0Fu)
                tz_compress_en = (tbuf[hdr + bd_len + 2] & 0x80u) != 0;
            /* OS QUIRK (OpenVMS MKDRIVER): TLZ06/TZ88 compaction control uses Mode Page 0x10
               byte +14 (Select Data Compression Algorithm) and re-reads Page 0x10 via MODE SENSE
               to verify the change; ignoring Page 0x10 causes %INIT-F-DRVERR on INITIALIZE. */
            if (m->compression && alen >= (hdr + bd_len + 16u) && (tbuf[hdr + bd_len] & 0x3Fu) == 0x10u)
                tz_compress_en = (tbuf[hdr + bd_len + 14] != 0u);
            }
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x34: {                                        /* READ POSITION */
        uint32 pos = (uint32) (u->pos & 0xFFFFFFFFu);
        uint32 alen = (cdb[4] != 0)? cdb[4]: 20u;
        memset (tbuf, 0, 20);
        if (sim_tape_bot (u)) tbuf[0] |= 0x80u;         /* BOP */
        if (sim_tape_eot (u)) tbuf[0] |= 0x40u;         /* EOP */
        tbuf[4] = (uint8) ((pos >> 24) & 0xFFu);
        tbuf[5] = (uint8) ((pos >> 16) & 0xFFu);
        tbuf[6] = (uint8) ((pos >> 8) & 0xFFu);
        tbuf[7] = (uint8) (pos & 0xFFu);
        dma_xfer (iocb, tbuf, (alen < 20u)? alen: 20u, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x44: {                                        /* REPORT DENSITY SUPPORT */
        uint32 req_len = (((uint32) cdb[7]) << 8) | cdb[8];
        uint32 len = 56u;
        memset (tbuf, 0, len);
        tbuf[1] = 54u;                                  /* Available density data length */
        tbuf[4] = m->density; tbuf[5] = m->density;
        tbuf[6] = 0x80u | 0x40u;                        /* WrtOK | Dup */
        tbuf[8] = 0; tbuf[9] = 52u;
        tbuf[20] = (uint8) ((m->capac_mb >> 24) & 0xFFu);
        tbuf[21] = (uint8) ((m->capac_mb >> 16) & 0xFFu);
        tbuf[22] = (uint8) ((m->capac_mb >> 8) & 0xFFu);
        tbuf[23] = (uint8) (m->capac_mb & 0xFFu);
        memcpy (tbuf + 24, m->vendor, 8);
        memcpy (tbuf + 32, m->product, 16);
        dma_xfer (iocb, tbuf, (req_len < len)? req_len: len, TRUE);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x08: {                                        /* READ(6) */
        t_bool fixed = (cdb[1] & 1u) != 0;
        t_bool sili = (cdb[1] & 2u) != 0;
        uint32 len = (((uint32) cdb[2]) << 16) | (((uint32) cdb[3]) << 8) | cdb[4];
        uint32 bsz = (tz_fixed_blk != 0u) ? tz_fixed_blk : 512u;
        t_mtrlnt bc = 0;
        t_stat st = MTSE_OK;
        if (len == 0u) {
            status_cb (handle, 0, 0, 0x0E00u, 0);
            break;
            }
        /* OS QUIRK (Linux st / NetBSD st0 / OpenBSD st0): multi-block fixed-mode transfers expect per-block tape records and exact remaining block residual on filemark/EOM. */
        if (fixed) {
            uint32 max_blks = (uint32) (sizeof (tbuf) / bsz);
            uint32 done = 0;
            if (len > max_blks) len = max_blks;
            while (done < len) {
                st = sim_tape_rdrecf (u, tbuf + (done * bsz), &bc, bsz);
                if (st != MTSE_OK)
                    break;
                if (bc < bsz)
                    memset (tbuf + (done * bsz) + bc, 0, bsz - bc);
                done++;
                }
            if (done > 0)
                dma_xfer (iocb, tbuf, done * bsz, TRUE);
            if (done == len) {
                status_cb (handle, 0, 0, 0x0E00u, 0);
                }
            else {
                uint32 rem_blks = len - done;
                memset (sense_buf, 0, 18);
                sense_buf[0] = 0xF0;
                sense_buf[2] = (st == MTSE_TMK)? 0x80u: 0x08u;
                sense_buf[3] = (uint8) ((rem_blks >> 24) & 0xFFu);
                sense_buf[4] = (uint8) ((rem_blks >> 16) & 0xFFu);
                sense_buf[5] = (uint8) ((rem_blks >> 8) & 0xFFu);
                sense_buf[6] = (uint8) (rem_blks & 0xFFu);
                sense_buf[7] = 10;
                sense_buf[12] = 0x00u;
                sense_buf[13] = (st == MTSE_TMK)? 0x01u: 0x05u;
                status_cb (handle, 0x02u, 0, 0x0E00u, rem_blks * bsz);
                }
            }
        else {
            uint32 req_bytes = len;
            if (req_bytes > sizeof (tbuf)) req_bytes = sizeof (tbuf);
            st = sim_tape_rdrecf (u, tbuf, &bc, sizeof (tbuf));
            if (st == MTSE_OK) {
                uint32 xfer = (bc < req_bytes) ? bc : req_bytes;
                dma_xfer (iocb, tbuf, xfer, TRUE);
                if (bc == req_bytes) {
                    status_cb (handle, 0, 0, 0x0E00u, 0);
                    }
                else if (bc < req_bytes) {
                    uint32 resid = req_bytes - bc;
                    if (sili) {
                        status_cb (handle, 0, 0x0015u, 0x0E00u, resid); /* CS_DATA_UNDERRUN */
                        }
                    else {
                        memset (sense_buf, 0, 18);
                        sense_buf[0] = 0xF0; sense_buf[2] = 0x20; /* ILI, NO SENSE */
                        sense_buf[3] = (uint8) ((resid >> 24) & 0xFFu);
                        sense_buf[4] = (uint8) ((resid >> 16) & 0xFFu);
                        sense_buf[5] = (uint8) ((resid >> 8) & 0xFFu);
                        sense_buf[6] = (uint8) (resid & 0xFFu);
                        sense_buf[7] = 10;
                        status_cb (handle, 0x02u, 0, 0x0E00u, resid);
                        }
                    }
                else {                                  /* bc > req_bytes: overlength */
                    uint32 info = (uint32) (-((int32) (bc - req_bytes)));
                    memset (sense_buf, 0, 18);
                    sense_buf[0] = 0xF0; sense_buf[2] = 0x20; /* ILI, NO SENSE */
                    sense_buf[3] = (uint8) ((info >> 24) & 0xFFu);
                    sense_buf[4] = (uint8) ((info >> 16) & 0xFFu);
                    sense_buf[5] = (uint8) ((info >> 8) & 0xFFu);
                    sense_buf[6] = (uint8) (info & 0xFFu);
                    sense_buf[7] = 10;
                    status_cb (handle, 0x02u, 0, 0x0E00u, 0);
                    }
                }
            else if (st == MTSE_TMK) {
                memset (sense_buf, 0, 18);
                sense_buf[0] = 0xF0; sense_buf[2] = 0x80; /* Filemark */
                sense_buf[3] = (uint8) ((req_bytes >> 24) & 0xFFu);
                sense_buf[4] = (uint8) ((req_bytes >> 16) & 0xFFu);
                sense_buf[5] = (uint8) ((req_bytes >> 8) & 0xFFu);
                sense_buf[6] = (uint8) (req_bytes & 0xFFu);
                sense_buf[7] = 10;
                sense_buf[13] = 0x01u;
                status_cb (handle, 0x02u, 0, 0x0E00u, req_bytes);
                }
            else {
                memset (sense_buf, 0, 18);
                sense_buf[0] = 0xF0; sense_buf[2] = 0x08; /* Blank Check / EOM */
                sense_buf[3] = (uint8) ((req_bytes >> 24) & 0xFFu);
                sense_buf[4] = (uint8) ((req_bytes >> 16) & 0xFFu);
                sense_buf[5] = (uint8) ((req_bytes >> 8) & 0xFFu);
                sense_buf[6] = (uint8) (req_bytes & 0xFFu);
                sense_buf[7] = 10;
                sense_buf[13] = 0x05u;
                status_cb (handle, 0x02u, 0, 0x0E00u, req_bytes);
                }
            }
        break;
        }
    case 0x0A: {                                        /* WRITE(6) */
        t_bool fixed = (cdb[1] & 1u) != 0;
        uint32 len = (((uint32) cdb[2]) << 16) | (((uint32) cdb[3]) << 8) | cdb[4];
        uint32 bsz = (tz_fixed_blk != 0u) ? tz_fixed_blk : 512u;
        if (len == 0u) {
            status_cb (handle, 0, 0, 0x0E00u, 0);
            break;
            }
        if (sim_tape_wrp (u)) {
            memset (sense_buf, 0, 18);
            sense_buf[0] = 0x70; sense_buf[2] = 0x07; sense_buf[7] = 10; sense_buf[12] = 0x27;
            status_cb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        /* OS QUIRK (Linux st / NetBSD st0 / OpenBSD st0): multi-block fixed-mode transfers expect per-block tape records and exact remaining block residual on filemark/EOM. */
        if (fixed) {
            uint32 max_blks = (uint32) (sizeof (tbuf) / bsz);
            uint32 i;
            if (len > max_blks) len = max_blks;
            dma_xfer (iocb, tbuf, len * bsz, FALSE);
            for (i = 0; i < len; i++) {
                if (sim_tape_wrrecf (u, tbuf + (i * bsz), bsz) != MTSE_OK)
                    break;
                }
            if (i == len)
                status_cb (handle, 0, 0, 0x0E00u, 0);
            else
                status_cb (handle, 0x02u, 0, 0x0E00u, (len - i) * bsz);
            }
        else {
            uint32 req_bytes = len;
            if (req_bytes > sizeof (tbuf)) req_bytes = sizeof (tbuf);
            dma_xfer (iocb, tbuf, req_bytes, FALSE);
            if (sim_tape_wrrecf (u, tbuf, req_bytes) == MTSE_OK)
                status_cb (handle, 0, 0, 0x0E00u, 0);
            else
                status_cb (handle, 0x02u, 0, 0x0E00u, req_bytes);
            }
        break;
        }
    case 0x10: {                                        /* WRITE FILEMARKS(6) */
        uint32 cnt = (((uint32) cdb[2]) << 16) | (((uint32) cdb[3]) << 8) | cdb[4];
        uint32 i;
        for (i = 0; i < cnt; i++)
            sim_tape_wrtmk (u);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
        }
    case 0x11: {                                        /* SPACE(6) */
        uint8 code = cdb[1] & 7u;
        int32 cnt = (int32) ((((uint32) cdb[2]) << 16) | (((uint32) cdb[3]) << 8) | cdb[4]);
        uint32 req, skipped = 0;
        t_stat st = MTSE_OK;
        if (cnt & 0x800000) cnt |= ~0xFFFFFF;
        req = (cnt >= 0)? (uint32) cnt: (uint32) (-cnt);
        if (code == 0u) {                               /* Blocks */
            if (cnt > 0) st = sim_tape_sprecsf (u, req, &skipped);
            else if (cnt < 0) st = sim_tape_sprecsr (u, req, &skipped);
            }
        else if (code == 1u) {                          /* Filemarks */
            if (cnt > 0) st = sim_tape_spfilef (u, req, &skipped);
            else if (cnt < 0) st = sim_tape_spfiler (u, req, &skipped);
            }
        else if (code == 3u) {                          /* End-of-Data (EOD) */
            sim_tape_spfilef (u, 0x7FFFFFFFu, &skipped);
            status_cb (handle, 0, 0, 0x0E00u, 0);
            break;
            }
        else {
            memset (sense_buf, 0, 18);
            sense_buf[0] = 0x70; sense_buf[2] = 0x05; sense_buf[7] = 10; sense_buf[12] = 0x24;
            status_cb (handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (st == MTSE_OK) {
            status_cb (handle, 0, 0, 0x0E00u, 0);
            }
        else {
            int32 rem = (cnt >= 0)? (int32) (req - skipped): -(int32) (req - skipped);
            uint32 info = (uint32) rem;
            memset (sense_buf, 0, 18);
            sense_buf[0] = 0xF0u;
            if (st == MTSE_TMK) {
                sense_buf[2] = 0x80u;                   /* FMK, NO SENSE */
                sense_buf[13] = 0x01u;                  /* Filemark detected */
                }
            else if (st == MTSE_BOT) {
                sense_buf[2] = 0x40u;                   /* EOM, NO SENSE */
                sense_buf[13] = 0x04u;                  /* Beginning-of-medium detected */
                }
            else {
                sense_buf[2] = 0x08u;                   /* BLANK CHECK (EOM/EOD) */
                sense_buf[13] = 0x05u;                  /* End-of-data detected */
                }
            sense_buf[3] = (uint8) ((info >> 24) & 0xFFu);
            sense_buf[4] = (uint8) ((info >> 16) & 0xFFu);
            sense_buf[5] = (uint8) ((info >> 8) & 0xFFu);
            sense_buf[6] = (uint8) (info & 0xFFu);
            sense_buf[7] = 10u;
            status_cb (handle, 0x02u, 0, 0x0E00u, 0);
            }
        break;
        }
    case 0x19:                                          /* ERASE */
        sim_tape_wreom (u);
        status_cb (handle, 0, 0, 0x0E00u, 0);
        break;
    default:
        memset (sense_buf, 0, 18);
        sense_buf[0] = 0x70; sense_buf[2] = 0x05; sense_buf[7] = 10; sense_buf[12] = 0x20;
        status_cb (handle, 0x02u, 0, 0x0E00u, 0);
        break;
    }
}

/* ======================================================================
   2. 8237A ISA DMA + 82077AA / uPD765 Floppy Controller (FD0, IRQ 6)
   ====================================================================== */

static struct {
    uint16 addr[8];
    uint16 count[8];
    uint16 base_addr[8];
    uint16 base_count[8];
    uint8  page[8];
    uint8  ff;
    uint8  ff2;
    uint8  mask;
    uint8  mode[8];
    } dma8237;

static uint32 dma8237_ch_addr (uint32 ch)
{
uint32 c = ch & 7u;
if (c >= 4u)
    return ((uint32) (dma8237.page[c] & 0xFEu) << 16) | ((uint32) dma8237.addr[c] << 1);
return ((uint32) dma8237.page[c] << 16) | dma8237.addr[c];
}

t_bool dma8237_ch_enabled (int ch)
{
if (ch < 0 || ch > 7)
    return FALSE;
return (dma8237.mask & (1u << ch)) == 0u;
}

uint32 dma8237_read_ch (int ch, uint8 *buf, uint32 nbytes, t_bool *tc)
{
uint32 c, i = 0;
extern t_uint64 *M;
if (tc) *tc = FALSE;
if (ch < 0 || ch > 7 || !buf || nbytes == 0u || !M)
    return 0u;
c = (uint32) ch;
if (c >= 4u) {
    /* 16-bit DMA channel (Ch 4..7): route through CIA/SG DMA with direct RAM fallback */
    uint32 words = nbytes >> 1;
    for (i = 0; i < words; i++) {
        uint32 pa = dma8237_ch_addr (c);
        if (!cia_dma_rd (pa, &buf[i * 2u], 2u)) {
            if (ADDR_IS_MEM (pa + 1u)) {
                buf[i * 2u]      = (uint8) ReadPB (pa);
                buf[i * 2u + 1u] = (uint8) ReadPB (pa + 1u);
                }
            else {
                buf[i * 2u] = buf[i * 2u + 1u] = 0u;
                }
            }
        dma8237.addr[c] = (uint16) (dma8237.addr[c] + 1u);
        if (dma8237.count[c] == 0u) {
            if (tc) *tc = TRUE;
            if (dma8237.mode[c] & 0x10u) {
                dma8237.addr[c]  = dma8237.base_addr[c];
                dma8237.count[c] = dma8237.base_count[c];
                }
            else {
                i++;
                break;
                }
            }
        else {
            dma8237.count[c] = (uint16) (dma8237.count[c] - 1u);
            }
        }
    return i << 1;
    }
for (i = 0; i < nbytes; i++) {
    uint32 pa = dma8237_ch_addr (c);
    if (!cia_dma_rd (pa, &buf[i], 1u))
        buf[i] = ADDR_IS_MEM (pa) ? (uint8) ReadPB (pa) : 0u;
    dma8237.addr[c] = (uint16) (dma8237.addr[c] + 1u);
    if (dma8237.count[c] == 0u) {
        if (tc) *tc = TRUE;
        if (dma8237.mode[c] & 0x10u) {
            dma8237.addr[c]  = dma8237.base_addr[c];
            dma8237.count[c] = dma8237.base_count[c];
            }
        else {
            i++;
            break;
            }
        }
    else {
        dma8237.count[c] = (uint16) (dma8237.count[c] - 1u);
        }
    }
return i;
}

uint32 dma8237_write_ch (int ch, const uint8 *buf, uint32 nbytes)
{
uint32 c, i = 0;
extern t_uint64 *M;
if (ch < 0 || ch > 7 || !buf || nbytes == 0u || !M)
    return 0u;
c = (uint32) ch;
if (c >= 4u) {
    uint32 words = nbytes >> 1;
    for (i = 0; i < words; i++) {
        uint32 pa = dma8237_ch_addr (c);
        if (!cia_dma_wr (pa, &buf[i * 2u], 2u) && ADDR_IS_MEM (pa + 1u)) {
            WritePB (pa, buf[i * 2u]);
            WritePB (pa + 1u, buf[i * 2u + 1u]);
            }
        dma8237.addr[c] = (uint16) (dma8237.addr[c] + 1u);
        if (dma8237.count[c] == 0u) {
            if (dma8237.mode[c] & 0x10u) {
                dma8237.addr[c]  = dma8237.base_addr[c];
                dma8237.count[c] = dma8237.base_count[c];
                }
            else {
                i++;
                break;
                }
            }
        else {
            dma8237.count[c] = (uint16) (dma8237.count[c] - 1u);
            }
        }
    return i << 1;
    }
for (i = 0; i < nbytes; i++) {
    uint32 pa = dma8237_ch_addr (c);
    if (!cia_dma_wr (pa, &buf[i], 1u) && ADDR_IS_MEM (pa))
        WritePB (pa, buf[i]);
    dma8237.addr[c] = (uint16) (dma8237.addr[c] + 1u);
    if (dma8237.count[c] == 0u) {
        if (dma8237.mode[c] & 0x10u) {
            dma8237.addr[c]  = dma8237.base_addr[c];
            dma8237.count[c] = dma8237.base_count[c];
            }
        else {
            i++;
            break;
            }
        }
    else {
        dma8237.count[c] = (uint16) (dma8237.count[c] - 1u);
        }
    }
return i;
}

uint32 dma8237_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
*hit = FALSE;
(void) lnt;
if (p <= 0x0Fu) {
    *hit = TRUE;
    if (p < 0x08u) {
        uint32 ch = p >> 1;
        uint16 v = (p & 1u) ? dma8237.count[ch] : dma8237.addr[ch];
        uint8 res = dma8237.ff ? (uint8) (v >> 8) : (uint8) (v & 0xFFu);
        dma8237.ff ^= 1u;
        return res;
        }
    if (p == 0x08u) return 0;                           /* Status */
    return 0xFFu;
    }
if (p >= 0x80u && p <= 0x8Fu) {
    *hit = TRUE;
    if (p == 0x81u) return dma8237.page[2];
    if (p == 0x82u) return dma8237.page[3];
    if (p == 0x83u) return dma8237.page[1];
    if (p == 0x87u) return dma8237.page[0];
    if (p == 0x89u) return dma8237.page[6];
    if (p == 0x8Au) return dma8237.page[7];
    if (p == 0x8Bu) return dma8237.page[5];
    if (p == 0x8Fu) return dma8237.page[4];
    return 0;
    }
if (p >= 0xC0u && p <= 0xDFu) {
    *hit = TRUE;
    if (p < 0xD0u) {
        uint32 ch = 4u + ((p - 0xC0u) >> 2);
        uint16 v = ((p - 0xC0u) & 2u) ? dma8237.count[ch] : dma8237.addr[ch];
        uint8 res = dma8237.ff2 ? (uint8) (v >> 8) : (uint8) (v & 0xFFu);
        dma8237.ff2 ^= 1u;
        return res;
        }
    if (p == 0xD0u) return 0;                           /* Slave status */
    return 0xFFu;
    }
return 0xFFFFFFFFu;
}

void dma8237_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
uint8 b = (uint8) (val & 0xFFu);
*hit = FALSE;
(void) lnt;
if (p <= 0x0Fu) {
    *hit = TRUE;
    if (p < 0x08u) {
        uint32 ch = p >> 1;
        uint16 *dst = (p & 1u) ? &dma8237.count[ch] : &dma8237.addr[ch];
        uint16 *bdst = (p & 1u) ? &dma8237.base_count[ch] : &dma8237.base_addr[ch];
        if (dma8237.ff == 0) *dst = (*dst & 0xFF00u) | b;
        else *dst = (*dst & 0x00FFu) | ((uint16) b << 8);
        *bdst = *dst;
        dma8237.ff ^= 1u;
        }
    else if (p == 0x0Au) {
        uint8 ch = b & 3u;
        if (b & 4u) dma8237.mask |= (1u << ch);
        else dma8237.mask &= ~(1u << ch);
        }
    else if (p == 0x0Bu) dma8237.mode[b & 3u] = b;
    else if (p == 0x0Cu) dma8237.ff = 0;
    else if (p == 0x0Du) { dma8237.ff = 0; dma8237.mask = (dma8237.mask & 0xF0u) | 0x0Fu; }
    else if (p == 0x0Eu) dma8237.mask &= 0xF0u;
    else if (p == 0x0Fu) dma8237.mask = (dma8237.mask & 0xF0u) | (b & 0x0Fu);
    return;
    }
if (p >= 0x80u && p <= 0x8Fu) {
    *hit = TRUE;
    if (p == 0x81u) dma8237.page[2] = b;
    else if (p == 0x82u) dma8237.page[3] = b;
    else if (p == 0x83u) dma8237.page[1] = b;
    else if (p == 0x87u) dma8237.page[0] = b;
    else if (p == 0x89u) dma8237.page[6] = b;
    else if (p == 0x8Au) dma8237.page[7] = b;
    else if (p == 0x8Bu) dma8237.page[5] = b;
    else if (p == 0x8Fu) dma8237.page[4] = b;
    return;
    }
if (p >= 0xC0u && p <= 0xDFu) {
    *hit = TRUE;
    if (p < 0xD0u) {
        uint32 ch = 4u + ((p - 0xC0u) >> 2);
        uint16 *dst = ((p - 0xC0u) & 2u) ? &dma8237.count[ch] : &dma8237.addr[ch];
        uint16 *bdst = ((p - 0xC0u) & 2u) ? &dma8237.base_count[ch] : &dma8237.base_addr[ch];
        if (dma8237.ff2 == 0) *dst = (*dst & 0xFF00u) | b;
        else *dst = (*dst & 0x00FFu) | ((uint16) b << 8);
        *bdst = *dst;
        dma8237.ff2 ^= 1u;
        }
    else if (p == 0xD4u) {
        uint8 ch = 4u + (b & 3u);
        if (b & 4u) dma8237.mask |= (1u << ch);
        else dma8237.mask &= ~(1u << ch);
        }
    else if (p == 0xD6u) dma8237.mode[4u + (b & 3u)] = b;
    else if (p == 0xD8u) dma8237.ff2 = 0;
    else if (p == 0xDAu) { dma8237.ff2 = 0; dma8237.mask = (dma8237.mask & 0x0Fu) | 0xF0u; }
    else if (p == 0xDCu) dma8237.mask &= 0x0Fu;
    else if (p == 0xDEu) dma8237.mask = (dma8237.mask & 0x0Fu) | ((b & 0x0Fu) << 4);
    return;
    }
}

static struct {
    uint8 dor;
    uint8 msr;
    uint8 dir;
    uint8 cmd[16];
    uint8 cmd_len;
    uint8 cmd_need;
    uint8 res[16];
    uint8 res_len;
    uint8 res_pos;
    uint8 cyl;
    uint8 st0;
    uint8 specify[2];
    uint8 config[2];
    uint8 perp;
    uint8 locked;
    uint8 dsr;
    uint8 ccr;
    uint8 reset_irqs;
    t_bool irq;
    } fdc;

#define FD_DBG_IO   0x01u
#define FD_DBG_CMD  0x02u

static DEBTAB fd_debug[] = {
    { "IO",  FD_DBG_IO,  "FDC register reads/writes" },
    { "CMD", FD_DBG_CMD, "FDC commands" },
    { NULL, 0, NULL }
    };

static UNIT fd_units[1] = {
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE, 1474560) }
    };

static t_stat fd_reset (DEVICE *dptr)
{
(void) dptr;
memset (&fdc, 0, sizeof (fdc));
fdc.msr = 0x80u;                                        /* RQM = 1 */
fdc.dor = 0x0Cu;
fdc.specify[0] = 0xAFu;
fdc.specify[1] = 0x02u;
isa_set_irq_ext (6u, FALSE);
return SCPE_OK;
}

extern DEVICE fd_dev;

static t_stat fd_attach (UNIT *uptr, CONST char *cptr)
{
t_stat st = alpha_disk_attach (uptr, cptr, 512u);
/* Keep FD disabled by default when no floppy image is attached so OS probes
   (such as NetBSD/alpha fd0/fd1 disklabel checks) do not suffer empty-drive
   timeouts/errors; auto-enable the controller when the user attaches media. */
if (st == SCPE_OK)
    fd_dev.flags &= ~DEV_DIS;
return st;
}

static t_stat fd_detach (UNIT *uptr)
{
return alpha_disk_detach (uptr);
}

static const char *fd_description (DEVICE *dptr)
{
(void) dptr;
return "Intel 82077AA / uPD765 floppy disk controller with 8237A DMA (ISA 0x3F0-0x3F7, IRQ 6, DMA 2)";
}

static MTAB fd_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "Intel 82077AA / uPD765 Floppy", NULL,
      NULL, NULL, NULL, "Display floppy controller model" },
    { MTAB_XTD|MTAB_VDV, 0, "ISA 0x3F0-0x3F7, IRQ 6, DMA 2", NULL,
      NULL, NULL, NULL, "Display floppy I/O, IRQ, and DMA" },
    { MTAB_XTD|MTAB_VDV, 0, "S/N=FD82077-00", NULL,
      NULL, NULL, NULL, "Display floppy controller serial number" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "FORMAT", "FORMAT={AUTO|SIMH|VHD|RAW|GZIP}",
      &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Set/Display disk format" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "CAPAC", "CAPAC=MB",
      &sim_disk_set_capac, &sim_disk_show_capac, NULL, "Set/Display disk capacity" },
    { 0 }
    };

DEVICE fd_dev = {
    "FD", fd_units, NULL, fd_mod,
    1, 16, 24, 1, 16, 8,
    NULL, NULL, &fd_reset,
    NULL, &fd_attach, &fd_detach,
    NULL, DEV_DISABLE | DEV_DISK | DEV_DIS | DEV_DEBUG, /* Disabled until SET FD ENABLE or ATTACH FD0 */
    0, fd_debug, NULL, NULL, NULL, &sim_disk_attach_help, NULL, &fd_description
    };

static void fdc_exec (void)
{
uint8 op = fdc.cmd[0] & 0x1Fu;
UNIT *u = &fd_units[0];
fdc.res_len = 0;
fdc.res_pos = 0;

switch (op) {
    case 0x03u:                                         /* SPECIFY */
        fdc.specify[0] = fdc.cmd[1];
        fdc.specify[1] = fdc.cmd[2];
        fdc.msr = 0x80u;
        return;
    case 0x12u:                                         /* PERPENDICULAR MODE */
        fdc.perp = fdc.cmd[1] & 0x7Fu;
        fdc.msr = 0x80u;
        return;
    case 0x13u:                                         /* CONFIGURE */
        fdc.config[0] = fdc.cmd[2];
        fdc.config[1] = fdc.cmd[3];
        fdc.msr = 0x80u;
        return;
    case 0x14u:                                         /* LOCK / UNLOCK */
        fdc.locked = (fdc.cmd[0] & 0x80u)? 1u: 0u;
        fdc.res[0] = fdc.locked? 0x10u: 0x00u;
        fdc.res_len = 1u;
        fdc.msr = 0xD0u;
        return;
    case 0x04u:                                         /* SENSE DRIVE STATUS */
        fdc.res[0] = (fdc.cmd[1] & 0x07u) | ((fdc.cyl == 0)? 0x10u: 0x00u) | 0x20u;
        fdc.res_len = 1u;
        fdc.msr = 0xD0u;
        return;
    case 0x07u:                                         /* RECALIBRATE */
        fdc.cyl = 0;
        if ((fdc.cmd[1] & 3u) != 0 || !(u->flags & UNIT_ATT))
            fdc.st0 = 0x50u | (fdc.cmd[1] & 3u);        /* Abnormal termination + Equipment Check (no drive/media) */
        else
            fdc.st0 = 0x20u | (fdc.cmd[1] & 3u);
        fdc.msr = 0x80u;
        if (fdc.dor & 0x08u) { fdc.irq = TRUE; isa_set_irq_ext (6u, TRUE); }
        return;
    case 0x08u:                                         /* SENSE INTERRUPT */
        if (fdc.reset_irqs > 0u) {
            fdc.res[0] = (uint8) (0xC0u | (4u - fdc.reset_irqs));
            fdc.reset_irqs--;
            fdc.res[1] = fdc.cyl;
            fdc.res_len = 2u;
            }
        else if (fdc.st0 != 0u) {
            fdc.res[0] = fdc.st0;
            fdc.res[1] = fdc.cyl;
            fdc.res_len = 2u;
            fdc.st0 = 0u;
            }
        else {
            fdc.res[0] = 0x80u;
            fdc.res_len = 1u;
            }
        fdc.msr = 0xD0u;
        fdc.irq = FALSE;
        isa_set_irq_ext (6u, FALSE);
        return;
    case 0x0Fu:                                         /* SEEK / RELATIVE SEEK */
        if (fdc.cmd[0] & 0x80u) {
            int32 nc = (int32) fdc.cyl + ((fdc.cmd[0] & 0x40u)? (int32) fdc.cmd[2]: -((int32) fdc.cmd[2]));
            if (nc < 0) nc = 0;
            if (nc > 79) nc = 79;
            fdc.cyl = (uint8) nc;
            }
        else {
            fdc.cyl = fdc.cmd[2];
            }
        fdc.st0 = ((fdc.cmd[1] & 3u) != 0 || !(u->flags & UNIT_ATT))
                  ? (0x48u | (fdc.cmd[1] & 3u)) : (0x20u | (fdc.cmd[1] & 3u));
        fdc.msr = 0x80u;
        if (fdc.dor & 0x08u) { fdc.irq = TRUE; isa_set_irq_ext (6u, TRUE); }
        return;
    case 0x0Au:                                         /* READ ID */
        if ((fdc.cmd[1] & 3u) != 0 || !(u->flags & UNIT_ATT)) {
            fdc.st0 = 0x48u | (fdc.cmd[1] & 3u);        /* Not Ready */
            fdc.res[0] = fdc.st0; fdc.res[1] = 0x01u; fdc.res[2] = 0;
            }
        else {
            fdc.res[0] = 0x00u; fdc.res[1] = 0; fdc.res[2] = 0;
            }
        fdc.res[3] = fdc.cyl; fdc.res[4] = 0; fdc.res[5] = 1; fdc.res[6] = 2;
        fdc.res_len = 7u;
        fdc.msr = 0xD0u;
        if (fdc.dor & 0x08u) { fdc.irq = TRUE; isa_set_irq_ext (6u, TRUE); }
        return;
    case 0x06u:                                         /* READ DATA */
    case 0x05u: {                                       /* WRITE DATA */
        uint8 c = fdc.cmd[2], h = fdc.cmd[3], r = fdc.cmd[4];
        uint8 eot = (fdc.cmd[6] > 0u) ? fdc.cmd[6] : 18u;
        uint32 lba = ((uint32) c * 2u + h) * 18u + (r > 0? (r - 1u): 0u);
        uint32 len = (uint32) (dma8237.count[2] + 1u);
        uint32 pa = dma8237_ch_addr (2u);
        uint8 sec[18432];
        uint32 nsec = (len + 511u) / 512u;
        uint32 end_r = (uint32) r + nsec;
        uint8 end_h = h, end_c = c;
        if (len > sizeof (sec)) len = sizeof (sec);
        while (end_r > eot) {
            end_r -= eot;
            if (fdc.cmd[0] & 0x80u) {
                end_h ^= 1u;
                if (end_h == 0u)
                    end_c++;
                }
            else {
                end_c++;
                }
            }
        if ((fdc.cmd[1] & 3u) == 0 && (u->flags & UNIT_ATT)) {
            if (op == 0x06u) {
                uint32 rd = 0;
                if (alpha_disk_read_bytes (u, (t_offset) lba * 512u, sec, len, &rd) == SCPE_OK) {
                    if (rd < len) memset (sec + rd, 0, len - rd);
                    cia_dma_wr (pa, sec, len);
                    fdc.st0 = (fdc.cmd[1] & 7u);
                    }
                else {
                    fdc.st0 = 0x40u | (fdc.cmd[1] & 7u);
                    }
                }
            else if (!(u->flags & UNIT_RO)) {
                cia_dma_rd (pa, sec, len);
                alpha_disk_write_bytes (u, (t_offset) lba * 512u, sec, len, NULL);
                fdc.st0 = (fdc.cmd[1] & 7u);
                }
            else {
                fdc.st0 = (fdc.cmd[1] & 7u);
                }
            fdc.res[1] = 0;
            }
        else {
            fdc.st0 = 0x48u | (fdc.cmd[1] & 7u);        /* Abnormal termination + Not Ready */
            fdc.res[1] = 0x05u;                         /* No Data + Missing Address Mark */
            }
        fdc.res[0] = fdc.st0; fdc.res[2] = 0;
        fdc.res[3] = end_c; fdc.res[4] = end_h; fdc.res[5] = (uint8) end_r; fdc.res[6] = 2;
        fdc.res_len = 7u;
        fdc.msr = 0xD0u;
        if (fdc.dor & 0x08u) { fdc.irq = TRUE; isa_set_irq_ext (6u, TRUE); }
        return;
        }
    case 0x0Eu:                                         /* DUMPREG (10 bytes) */
        fdc.res[0] = fdc.cyl;
        fdc.res[1] = 0u; fdc.res[2] = 0u; fdc.res[3] = 0u;
        fdc.res[4] = fdc.specify[0];
        fdc.res[5] = fdc.specify[1];
        fdc.res[6] = 18u;
        fdc.res[7] = (uint8) ((fdc.locked << 7) | (fdc.perp & 0x3Fu));
        fdc.res[8] = fdc.config[0];
        fdc.res[9] = fdc.config[1];
        fdc.res_len = 10u;
        fdc.msr = 0xD0u;
        return;
    case 0x10u:                                         /* VERSION */
        fdc.res[0] = 0x90u;                             /* 82077AA */
        fdc.res_len = 1u;
        fdc.msr = 0xD0u;
        return;
    default:
        fdc.res[0] = 0x80u;
        fdc.res_len = 1u;
        fdc.msr = 0xD0u;
        return;
    }
}

uint32 fdc_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
*hit = FALSE;
(void) lnt;
if (p < 0x3F0u || p > 0x3F7u || p == 0x3F6u)
    return 0xFFFFFFFFu;
if ((fd_dev.flags & DEV_DIS) || (fd_units[0].flags & UNIT_DIS)) {
    *hit = TRUE;
    return 0x00u;
    }
*hit = TRUE;
if (p == 0x3F0u) return (fdc.irq? 0x80u: 0x00u) | ((fdc.cyl == 0u)? 0x10u: 0x00u); /* SRA */
if (p == 0x3F1u) return 0x00u;                          /* SRB */
if (p == 0x3F2u) return fdc.dor;
if (p == 0x3F4u) return fdc.msr;
if (p == 0x3F5u) {
    uint8 v = (fdc.res_pos < fdc.res_len)? fdc.res[fdc.res_pos++]: 0x00u;
    if (fdc.irq) {
        fdc.irq = FALSE;
        isa_set_irq_ext (6u, FALSE);
        }
    if (fdc.res_pos >= fdc.res_len)
        fdc.msr = 0x80u;
    return v;
    }
if (p == 0x3F7u) return (fd_units[0].flags & UNIT_ATT)? 0x00u: 0x80u;
return 0x00u;
}

void fdc_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
uint8 b = (uint8) (val & 0xFFu);
*hit = FALSE;
(void) lnt;
if (p < 0x3F0u || p > 0x3F7u || p == 0x3F6u)
    return;
if ((fd_dev.flags & DEV_DIS) || (fd_units[0].flags & UNIT_DIS))
    return;
*hit = TRUE;
if (p == 0x3F2u) {
    uint8 prev = fdc.dor;
    fdc.dor = b;
    if ((b & 4u) == 0u) {
        fdc.cmd_len = 0;
        fdc.res_len = 0;
        fdc.res_pos = 0;
        fdc.msr = 0x00u;
        fdc.irq = FALSE;
        isa_set_irq_ext (6u, FALSE);
        return;
        }
    if ((b & 8u) == 0u) {
        isa_set_irq_ext (6u, FALSE);
        }
    if (!(prev & 4u) && (b & 4u)) {
        fdc.cmd_len = 0;
        fdc.res_len = 0;
        fdc.res_pos = 0;
        fdc.msr = 0x80u;
        fdc.st0 = 0xC0u;
        fdc.reset_irqs = 4u;
        if (b & 8u) { fdc.irq = TRUE; isa_set_irq_ext (6u, TRUE); }
        }
    return;
    }
if (p == 0x3F4u) {                                      /* DSR */
    fdc.dsr = b & 0x7Fu;
    if (b & 0x80u) {                                    /* DSR_SW_RESET */
        fdc.cmd_len = 0;
        fdc.res_len = 0;
        fdc.res_pos = 0;
        fdc.msr = 0x80u;
        fdc.st0 = 0xC0u;
        fdc.reset_irqs = 4u;
        if (fdc.dor & 8u) { fdc.irq = TRUE; isa_set_irq_ext (6u, TRUE); }
        }
    return;
    }
if (p == 0x3F7u) {                                      /* CCR */
    fdc.ccr = b & 0x03u;
    return;
    }
if (p == 0x3F5u) {
    if (fdc.cmd_len == 0) {
        uint8 op = b & 0x1Fu;
        static const uint8 cmd_sizes[32] = {
            1, 1, 9, 3, 2, 9, 9, 2, 1, 9, 2, 1, 9, 6, 1, 3,
            1, 9, 2, 4, 1, 1, 9, 1, 1, 9, 1, 1, 1, 9, 1, 1
            };
        fdc.cmd_need = cmd_sizes[op];
        }
    if (fdc.cmd_len < sizeof (fdc.cmd))
        fdc.cmd[fdc.cmd_len++] = b;
    if (fdc.cmd_len >= fdc.cmd_need) {
        fdc.cmd_len = 0;
        sim_debug (FD_DBG_CMD, &fd_dev, "cmd op=0x%02X c=%u h=%u r=%u\n",
                   fdc.cmd[0], fdc.cmd[2], fdc.cmd[3], fdc.cmd[4]);
        fdc_exec ();
        }
    else {
        fdc.msr = 0x90u;                                /* MSR_RQM | MSR_CMD_BSY */
        }
    }
}

/* ======================================================================
   3. CMD646 PCI IDE Controller (Bus 0, Slot 7, Func 1, IDE0..IDE3)
      Supports Legacy Compatibility mode (0x1F0/0x170, IRQ 14/15) + Native
      PCI BAR0..4, ATA LBA28/LBA48 multi-sector PIO & BMDMA, and ATAPI CD-ROM
      (PACKET PIO & BMDMA).
      Why: On DEC PWS 433au (Miata), SRM rejects unknown PCI devices on
      arbitrary Bus 0 slots ("Illegal device detected on primary bus") while
      Linux blocks legacy 0x1F0/0x170 IDE BAR claims behind the Bus 1 21152 P2P
      bridge ("no compatible bridge window"). Placing IDE on Bus 0 Slot 7
      Func 1 (where Miata's southbridge IDE function lives) passes SRM POST,
      claims 0x1F0/0x170 + ISA IRQ 14/15 on Bus 0 cleanly, and lets Debian 13
      install without non-free qlogic/1040.bin firmware.
   ====================================================================== */

#define IDE_DBG_CFG 0x01u
#define IDE_DBG_IO  0x02u
#define IDE_DBG_CMD 0x04u
#define IDE_DBG_DMA 0x08u
#define IDE_DBG_IRQ 0x10u

static uint8 ide_cfg[256] = {
    0x95, 0x10, 0x46, 0x06, 0x07, 0x00, 0x80, 0x02,     /* CMD646 Rev 3 PCI IDE */
    0x03, 0x85, 0x01, 0x01, 0x08, 0x20, 0x00, 0x00,     /* ProgIF 0x85 (Native + BM) */
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,     /* BAR0, BAR1 (I/O) */
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,     /* BAR2, BAR3 (I/O) */
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     /* BAR4 (16B BMDMA IO) */
    0x00, 0x00, 0x00, 0x00, 0x95, 0x10, 0x46, 0x06,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x0E, 0x01, 0x00, 0x00      /* IRQ 14, INTA# */
    };

typedef enum {
    IDE_PHASE_IDLE = 0,
    IDE_PHASE_PIO_IN,
    IDE_PHASE_PIO_OUT,
    IDE_PHASE_ATAPI_CDB,
    IDE_PHASE_ATAPI_DATA_IN
    } IDE_PHASE;

typedef struct {
    uint8  error;
    uint8  feature, feature_hob;
    uint8  seccnt, seccnt_hob;
    uint8  lba0, lba0_hob;
    uint8  lba1, lba1_hob;
    uint8  lba2, lba2_hob;
    uint8  devsel;
    uint8  status;
    uint8  ctrl;
    uint8  sense_key;
    uint8  asc;
    uint8  bm_cmd;
    uint8  bm_status;
    uint32 bm_prdt;
    t_bool irq_pend;
    IDE_PHASE phase;
    uint8  pio_buf[65536];
    uint32 pio_pos;
    uint32 pio_len;
    uint32 pio_drq_end;
    t_uint64 cur_lba;
    uint32 secs_left;
    t_bool is_lba48;
    uint8  cdb[12];
    uint32 cdb_pos;
    t_bool dma_pending;
    t_bool dma_to_host;
    t_bool dma_is_atapi;
    t_bool dma_is_nodata;
    t_uint64 dma_lba;
    uint32 dma_bytes;
    t_bool unatt_sig_active[2];
    } IDE_CH;

static IDE_CH ide_ch[2];
static uint32 ide_asserted_irq[2] = { 64u, 64u };

static UNIT ide_units[4] = {
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE, 0) },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_ROABLE, 0) }
    };

UNIT *alpha_ide_unit (int idx)
{
if (idx < 0 || idx >= 4)
    return NULL;
return &ide_units[idx];
}

static t_bool ide_unit_is_cd[4] = { FALSE, FALSE, FALSE, FALSE };

static t_bool ide_probe_cdrom (UNIT *u)
{
uint8 hdr[6];
uint32 rd = 0;
if (u == NULL || !(u->flags & UNIT_ATT) || u->fileref == NULL)
    return FALSE;
if (alpha_disk_read_bytes (u, (t_offset) 0x8000u, hdr, 6u, &rd) == SCPE_OK &&
    rd == 6u && hdr[0] == 0x01u && memcmp (hdr + 1, "CD001", 5) == 0)
    return TRUE;
return FALSE;
}

static t_bool ide_is_cdrom (UNIT *u)
{
int idx;
if (u == NULL || !(u->flags & UNIT_ATT) || u->fileref == NULL)
    return FALSE;
idx = (int) (u - ide_units);
if (idx < 0 || idx >= 4)
    return FALSE;
return ide_unit_is_cd[idx];
}

static uint32 ide_bar (uint32 idx)
{
uint32 r = 0x10u + (idx * 4u);
return ((uint32) ide_cfg[r]) | ((uint32) ide_cfg[r + 1u] << 8) |
       ((uint32) ide_cfg[r + 2u] << 16) | ((uint32) ide_cfg[r + 3u] << 24);
}

static void ide_update_irq (int c, t_bool active)
{
IDE_CH *ch = &ide_ch[c];
uint8 mrd_bit = (c == 0) ? 0x04u : 0x08u;

ch->irq_pend = active;
if (active) {
    ide_cfg[0x71] |= mrd_bit;                           /* MRDMODE_INTR_CH0/CH1 */
    if (c == 0) ide_cfg[0x50] |= 0x04u;                 /* CFR_INTR_CH0 */
    else ide_cfg[0x57] |= 0x10u;                        /* ARTTIM23_INTR_CH1 */
    ch->bm_status |= 0x04u;
    }
else {
    ide_cfg[0x71] &= ~mrd_bit;
    if (c == 0) ide_cfg[0x50] &= ~0x04u;
    else ide_cfg[0x57] &= ~0x10u;
    }
extern DEVICE ide_dev;
extern uint32 pal_type;

if (pal_type == PAL_NT) {
    sim_debug (IDE_DBG_IRQ, &ide_dev, "ch%d NT ISA irq %d active=%d\n",
               c, 14 + c, active);
    isa_set_irq_ext ((uint32) (14 + c), active);
    return;
    }

    {
#ifdef ALPHA_CLIPPER
    uint32 pci_irq_bit = pyxis_resolve_pci_irq (ide_cfg[0x3C], 20u);
#else
    uint32 pci_irq_bit = pyxis_resolve_pci_irq (ide_cfg[0x3C], 14u);
#endif
    t_bool split_ch1 = (pci_irq_bit + 1u < 32u) &&
                       ((pyxis_int_mask & (1ULL << (pci_irq_bit + 1u))) != 0);
    /* Native PCI mode routes to Pyxis (Linux writes cfg[0x3C]=bit+16, while
       SRM/Tru64/DU4.0E write bit-8; Tru64 also unmasks bit+1 for ch1). Compat
       mode still uses Pyxis when the guest unmasks pci_irq_bit, else ISA 14/15. */
    if ((ide_cfg[0x09] & (c == 0 ? 1u : 4u)) != 0 || ide_asserted_irq[c] < 64u ||
        (pci_irq_bit < 32u && (pyxis_int_mask & (1ULL << pci_irq_bit)) != 0) ||
        (c == 1 && split_ch1)) {
        uint32 ch_bit = (c == 1 && split_ch1) ? (pci_irq_bit + 1u) : pci_irq_bit;
        t_bool irq_lvl = split_ch1 ? ide_ch[c].irq_pend
                                   : (ide_ch[0].irq_pend || ide_ch[1].irq_pend);
        sim_debug (IDE_DBG_IRQ, &ide_dev, "ch%d PCI irq active=%d irq_bit=%u cfg3c=0x%02X mask=0x%08llX pending=(%d,%d)\n",
                   c, active, ch_bit, ide_cfg[0x3C], (unsigned long long) pyxis_int_mask, ide_ch[0].irq_pend, ide_ch[1].irq_pend);
        if (!active)
            isa_set_irq_ext ((uint32) (14 + c), FALSE);
        if (irq_lvl) {
            if (ide_asserted_irq[c] < 64u && ide_asserted_irq[c] != ch_bit &&
                ide_asserted_irq[c] != ide_asserted_irq[1 - c])
                pyxis_set_irq (ide_asserted_irq[c], FALSE);
            ide_asserted_irq[c] = ch_bit;
            pyxis_set_irq (ch_bit, TRUE);
            }
        else if (!split_ch1) {
            int k;
            for (k = 0; k < 2; k++) {
                if (ide_asserted_irq[k] < 64u) {
                    pyxis_set_irq (ide_asserted_irq[k], FALSE);
                    ide_asserted_irq[k] = 64u;
                    }
                }
            }
        else if (ide_asserted_irq[c] < 64u) {
            if (ide_asserted_irq[c] != ide_asserted_irq[1 - c] || !ide_ch[1 - c].irq_pend)
                pyxis_set_irq (ide_asserted_irq[c], FALSE);
            ide_asserted_irq[c] = 64u;
            }
        }
    else {
        sim_debug (IDE_DBG_IRQ, &ide_dev, "ch%d ISA irq %d active=%d cfg09=0x%02X cfg3c=0x%02X\n",
                   c, 14 + c, active, ide_cfg[0x09], ide_cfg[0x3C]);
        isa_set_irq_ext ((uint32) (14 + c), active);
        }
}
}

static void ide_raise_irq (int c)
{
if (!(ide_ch[c].ctrl & 0x02u))                          /* Respect nIEN bit */
    ide_update_irq (c, TRUE);
else
    ide_ch[c].bm_status |= 0x04u;
}

static void ide_load_signature (IDE_CH *ch, UNIT *u)
{
ch->error = 0x01u;
ch->seccnt = 0x01u;
ch->lba0 = 0x01u;
if (ide_is_cdrom (u)) {
    ch->lba1 = 0x14u;
    ch->lba2 = 0xEBu;
    /* Keep DSC (0x10) non-zero so NetBSD wdcprobe sees a present device prior
       to SRST while keeping DRDY=0 per ATAPI reset specification. */
    ch->status = 0x10u;
    }
else if ((u->flags & UNIT_ATT) != 0) {
    ch->lba1 = 0x00u;
    ch->lba2 = 0x00u;
    ch->status = 0x50u;
    }
else {
    ch->lba1 = 0xFFu;
    ch->lba2 = 0xFFu;
    ch->status = 0x00u;
    }
}

static t_stat ide_reset (DEVICE *dptr)
{
int c;
(void) dptr;
memset (ide_ch, 0, sizeof (ide_ch));
ide_cfg[0x09] = 0x85u;
memset (ide_cfg + 0x10, 0, 16u);
ide_cfg[0x10] = ide_cfg[0x14] = ide_cfg[0x18] = ide_cfg[0x1C] = 0x01u;
ide_cfg[0x50] = 0x00u;
ide_cfg[0x51] = 0x0Cu;                                  /* CNTRL: enable Primary & Secondary channels */
ide_cfg[0x57] = 0x00u;
ide_cfg[0x71] = 0x00u;
#ifdef ALPHA_CLIPPER
ide_cfg[0x3C] = 20u;                                    /* Clipper PCI0 Slot 6 -> DRIR bit 20 */
#endif
for (c = 0; c < 2; c++) {
    ide_ch[c].devsel = 0xA0u;
    ide_ch[c].bm_status = 0x60u;                        /* Drive 0 & 1 DMA capable */
    ide_load_signature (&ide_ch[c], &ide_units[c * 2]);
    ide_ch[c].unatt_sig_active[0] = !(ide_units[c * 2].flags & UNIT_ATT);
    ide_ch[c].unatt_sig_active[1] = !(ide_units[c * 2 + 1].flags & UNIT_ATT);
    ide_update_irq (c, FALSE);
    }
isa_set_irq_ext (14u, FALSE);
isa_set_irq_ext (15u, FALSE);
if (ide_asserted_irq[0] < 64u) {
    pyxis_set_irq (ide_asserted_irq[0], FALSE);
    ide_asserted_irq[0] = 64u;
    }
if (ide_asserted_irq[1] < 64u) {
    pyxis_set_irq (ide_asserted_irq[1], FALSE);
    ide_asserted_irq[1] = 64u;
    }
pyxis_set_irq ((ide_cfg[0x3C] & 0x3Fu) + 8u, FALSE);
pyxis_set_irq ((ide_cfg[0x3C] & 0x3Fu) + 9u, FALSE);
pyxis_set_irq (29u, FALSE);
return SCPE_OK;
}

static t_stat ide_attach (UNIT *uptr, CONST char *cptr)
{
t_stat st = alpha_disk_attach (uptr, cptr, 512u);
if (st == SCPE_OK) {
    int idx = (int) (uptr - ide_units);
    if (idx >= 0 && idx < 4) {
        ide_unit_is_cd[idx] = ide_probe_cdrom (uptr);
        ide_load_signature (&ide_ch[idx / 2], &ide_units[(idx & ~1)]);
        ide_ch[idx / 2].unatt_sig_active[idx & 1] = FALSE;
        }
    }
return st;
}

static t_stat ide_detach (UNIT *uptr)
{
t_stat r = alpha_disk_detach (uptr);
if (r == SCPE_OK) {
    int idx = (int) (uptr - ide_units);
    if (idx >= 0 && idx < 4)
        ide_unit_is_cd[idx] = FALSE;
    uptr->capac = 0;
    }
return r;
}

static DEBTAB ide_debug[] = {
    { "CFG", IDE_DBG_CFG, "PCI config reads/writes" },
    { "IO",  IDE_DBG_IO,  "IDE taskfile / BMIO reads/writes" },
    { "CMD", IDE_DBG_CMD, "ATA/ATAPI commands" },
    { "DMA", IDE_DBG_DMA, "BMDMA transfers" },
    { "IRQ", IDE_DBG_IRQ, "IRQ assertions/clears" },
    { NULL, 0, NULL }
    };

static t_stat ide_show_unit_info (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
static const char *const chan_role[4] = {
    "Primary Master", "Primary Slave", "Secondary Master", "Secondary Slave"
    };
int idx = (int) (uptr - ide_units);
(void) val; (void) desc;
if (idx < 0 || idx >= 4)
    return SCPE_IERR;
fprintf (st, "%s, S/N=CMD0646-U%d", chan_role[idx], idx);
return SCPE_OK;
}

static const char *ide_description (DEVICE *dptr)
{
(void) dptr;
return "CMD Technology PCI0646 dual-channel EIDE/ATAPI controller (1095:0646 rev 3, PCI0 slot 7 fn 1)";
}

static MTAB ide_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "CMD PCI0646 EIDE (1095:0646 rev 3)", NULL,
      NULL, NULL, NULL, "Display IDE controller model" },
    { MTAB_XTD|MTAB_VDV, 0, "PCI0 slot 7 fn 1, IRQ 14/15", NULL,
      NULL, NULL, NULL, "Display PCI location and IRQs" },
    { MTAB_XTD|MTAB_VDV, 0, "S/N=CMD0646-03", NULL,
      NULL, NULL, NULL, "Display IDE controller serial number" },
    { MTAB_XTD|MTAB_VUN, 0, "CHANNEL", NULL,
      NULL, &ide_show_unit_info, NULL, "Display IDE channel role and serial" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "FORMAT", "FORMAT={AUTO|SIMH|VHD|RAW|GZIP}",
      &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Set/Display disk format" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "CAPAC", "CAPAC=MB",
      &sim_disk_set_capac, &sim_disk_show_capac, NULL, "Set/Display disk capacity" },
    { 0 }
    };

DEVICE ide_dev = {
    "IDE", ide_units, NULL, ide_mod,
    4, 16, 8, 1, 16, 8,
    NULL, NULL, &ide_reset,
    NULL, &ide_attach, &ide_detach,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DISK | DEV_DEBUG,   /* Disabled by default; SET IDE ENABLE */
    0, ide_debug, NULL, NULL, NULL, &sim_disk_attach_help, NULL, &ide_description
    };

static void ide_put_id_ascii (uint16 *w, int start_word, int nwords, const char *s)
{
int i;
size_t slen = strlen (s);
for (i = 0; i < nwords; i++) {
    uint8 hi = (uint8) (((size_t) (i * 2) < slen) ? s[i * 2] : ' ');
    uint8 lo = (uint8) (((size_t) (i * 2 + 1) < slen) ? s[i * 2 + 1] : ' ');
    w[start_word + i] = ((uint16) hi << 8) | lo;
    }
}

static void ide_identify (IDE_CH *ch, UNIT *u, t_bool atapi_pkt)
{
uint16 id[256];
t_offset fsz = (u->flags & UNIT_ATT) ? alpha_disk_size (u) : 0;
t_uint64 secs = (t_uint64) (fsz / 512u);
uint32 secs28 = (secs > 0x0FFFFFFFull) ? 0x0FFFFFFFu : (uint32) secs;
memset (id, 0, sizeof (id));
if (atapi_pkt) {
    id[0] = 0x85C0u;                                    /* ATAPI, CD-ROM, removable, 12B packet */
    ide_put_id_ascii (id, 10, 10, "SIMH0001");
    ide_put_id_ascii (id, 23, 4, "1.0");
    ide_put_id_ascii (id, 27, 20, "SIMH-ALPHA CD-ROM");
    id[49] = 0x0300u;                                   /* DMA + LBA supported */
    id[53] = 0x0007u;
    id[63] = 0x0407u;                                   /* MWDMA0-2, MWDMA2 selected */
    id[80] = 0x007Eu;                                   /* ATA-1..ATA-6 */
    id[88] = 0x043Fu;                                   /* UDMA0-5 */
    }
else {
    t_uint64 ncyl = secs28 / (16u * 63u);
    if (ncyl > 16383u) ncyl = 16383u;
    if (ncyl == 0u) ncyl = 1u;
    id[0] = 0x0040u;
    id[1] = (uint16) ncyl;
    id[3] = 16u;
    id[6] = 63u;
    ide_put_id_ascii (id, 10, 10, "SIMH0000");
    ide_put_id_ascii (id, 23, 4, "1.0");
    ide_put_id_ascii (id, 27, 20, "SIMH-ALPHA IDE DISK");
    id[47] = 0x8001u;
    id[49] = 0x0300u;                                   /* DMA + LBA supported */
    id[53] = 0x0007u;
    id[54] = (uint16) ncyl;
    id[55] = 16u;
    id[56] = 63u;
    id[57] = (uint16) (secs28 & 0xFFFFu);
    id[58] = (uint16) (secs28 >> 16);
    id[59] = 0x0101u;
    id[60] = (uint16) (secs28 & 0xFFFFu);
    id[61] = (uint16) (secs28 >> 16);
    id[63] = 0x0407u;                                   /* MWDMA0-2, MWDMA2 selected */
    id[80] = 0x007Eu;
    id[82] = 0x4200u;
    id[83] = 0x4400u;                                   /* LBA48 supported */
    id[86] = 0x0400u;                                   /* LBA48 enabled */
    id[88] = 0x043Fu;
    id[100] = (uint16) (secs & 0xFFFFu);
    id[101] = (uint16) ((secs >> 16) & 0xFFFFu);
    id[102] = (uint16) ((secs >> 32) & 0xFFFFu);
    id[103] = (uint16) ((secs >> 48) & 0xFFFFu);
    }
{
    uint32 i;
    for (i = 0; i < 256u; i++) {
        ch->pio_buf[i * 2u] = (uint8) (id[i] & 0xFFu);
        ch->pio_buf[i * 2u + 1u] = (uint8) (id[i] >> 8);
        }
}
ch->pio_pos = 0;
ch->pio_len = 512u;
ch->secs_left = 1u;
ch->phase = IDE_PHASE_PIO_IN;
ch->status = 0x58u;                                     /* DRDY | DSC | DRQ */
}

static t_bool ide_pio_start_sector (IDE_CH *ch, UNIT *u, t_bool write)
{
if (ch->secs_left == 0 || !(u->flags & UNIT_ATT))
    return FALSE;
if (!write) {
    uint32 rd = 0;
    memset (ch->pio_buf, 0, 512u);
    alpha_disk_read_bytes (u, (t_offset) (ch->cur_lba * 512ull), ch->pio_buf, 512u, &rd);
    ch->phase = IDE_PHASE_PIO_IN;
    }
else {
    ch->phase = IDE_PHASE_PIO_OUT;
    }
ch->pio_pos = 0;
ch->pio_len = 512u;
ch->status = 0x58u;                                     /* DRDY | DSC | DRQ */
return TRUE;
}

static void ide_finish_dma (int c, IDE_CH *ch, UNIT *u)
{
uint32 prdt_pa = ch->bm_prdt & ~3u;
t_offset disk_off = ch->dma_is_atapi
    ? (t_offset) (ch->dma_lba * 2048ull)
    : (t_offset) (ch->dma_lba * 512ull);
uint32 rem = ch->dma_bytes;
uint32 pos = 0;
uint32 iter = 0;

if (ch->dma_is_nodata) {
    ch->dma_pending = FALSE;
    ch->dma_is_nodata = FALSE;
    ch->bm_status = (ch->bm_status & ~0x03u) | 0x04u;
    ch->bm_cmd &= ~0x01u;
    ch->seccnt = 0x03u;
    ch->status = 0x50u;
    ide_raise_irq (c);
    return;
    }

while (rem > 0 && iter < 4096u) {
    uint8 ent[8];
    uint32 paddr, cnt, chunk;
    t_bool eot;
    if (!cia_dma_rd (prdt_pa, ent, 8u)) {
        ch->bm_status |= 0x02u;
        break;
        }
    paddr = ((uint32) ent[0]) | (((uint32) ent[1]) << 8) |
            (((uint32) ent[2]) << 16) | (((uint32) ent[3]) << 24);
    cnt = ((uint32) ent[4]) | (((uint32) ent[5]) << 8);
    if (cnt == 0u) cnt = 65536u;
    eot = (ent[7] & 0x80u) != 0;
    chunk = (cnt < rem) ? cnt : rem;
    if (ch->dma_is_atapi && ch->dma_lba == ~0ULL) {
        /* Metadata buffer already generated in ch->pio_buf */
        uint32 bchunk = (pos < ch->pio_len) ? ((chunk < (ch->pio_len - pos)) ? chunk : (ch->pio_len - pos)) : 0u;
        if (bchunk > 0)
            cia_dma_wr (paddr, ch->pio_buf + pos, bchunk);
        }
    else if (ch->dma_to_host) {
        /* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Widen IDE
           BMDMA buffer to 64 KB so a full PRD entry transfers in one disk/DMA pass. */
        static uint8 ide_dma_buf[65536];
        uint32 off2 = 0;
        while (off2 < chunk) {
            uint32 step = ((chunk - off2) < sizeof (ide_dma_buf)) ? (chunk - off2) : (uint32) sizeof (ide_dma_buf);
            uint32 rd = 0;
            alpha_disk_read_bytes (u, disk_off + pos + off2, ide_dma_buf, step, &rd);
            if (rd < step)
                memset (ide_dma_buf + rd, 0, step - rd);
            if (!cia_dma_wr (paddr + off2, ide_dma_buf, step)) {
                ch->bm_status |= 0x02u;
                break;
                }
            off2 += step;
            }
        }
    else {
        static uint8 ide_dma_wr_buf[65536];
        uint32 off2 = 0;
        while (off2 < chunk) {
            uint32 step = ((chunk - off2) < sizeof (ide_dma_wr_buf)) ? (chunk - off2) : (uint32) sizeof (ide_dma_wr_buf);
            if (!cia_dma_rd (paddr + off2, ide_dma_wr_buf, step)) {
                ch->bm_status |= 0x02u;
                break;
                }
            if (!(u->flags & UNIT_RO))
                alpha_disk_write_bytes (u, disk_off + pos + off2, ide_dma_wr_buf, step, NULL);
            off2 += step;
            }
        }
    pos += chunk;
    rem -= chunk;
    prdt_pa += 8u;
    iter++;
    if (eot)
        break;
    }

ch->dma_pending = FALSE;
ch->bm_status = (ch->bm_status & ~0x01u) | 0x04u;
ch->bm_cmd &= ~0x01u;
ch->seccnt = 0x03u;                                     /* ATAPI completion: C/D=1, I/O=1 */
ch->status = 0x50u;                                     /* DRDY | DSC */
ide_raise_irq (c);
}

static void ide_exec_atapi_cdb (int c, IDE_CH *ch, UNIT *u)
{
const uint8 *cdb = ch->cdb;
t_bool use_dma = (ch->feature & 0x01u) != 0;
t_bool has_data = FALSE;
uint32 total = 0;
t_offset fsz = (u->flags & UNIT_ATT) ? alpha_disk_size (u) : 0;

if (!(u->flags & UNIT_ATT) || !ide_is_cdrom (u)) {
    ch->sense_key = 0x02u; ch->asc = 0x3Au;
    ch->error = (ch->sense_key << 4);
    ch->seccnt = 0x03u;
    ch->status = 0x51u;
    ide_raise_irq (c);
    return;
    }

ch->dma_lba = ~0ULL;
ch->dma_is_atapi = TRUE;
ch->dma_is_nodata = FALSE;
ch->dma_to_host = TRUE;
memset (ch->pio_buf, 0, 512u);

switch (cdb[0]) {
    case 0x00:                                          /* TEST UNIT READY */
    case 0x1B:                                          /* START/STOP UNIT */
    case 0x1E:                                          /* PREVENT/ALLOW */
    case 0x35:                                          /* SYNCHRONIZE CACHE */
        ch->sense_key = 0; ch->asc = 0;
        break;
    case 0x03: {                                        /* REQUEST SENSE */
        uint32 alen = cdb[4];
        if (alen > 18u) alen = 18u;
        ch->pio_buf[0] = 0x70u;
        ch->pio_buf[2] = ch->sense_key;
        ch->pio_buf[7] = 10u;
        ch->pio_buf[12] = ch->asc;
        ch->sense_key = 0; ch->asc = 0;
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0x12: {                                        /* INQUIRY */
        uint32 alen = cdb[4];
        if (alen > 36u) alen = 36u;
        ch->pio_buf[0] = 0x05u;                         /* CD/DVD-ROM */
        ch->pio_buf[1] = 0x80u;                         /* Removable */
        ch->pio_buf[2] = 0x02u;
        ch->pio_buf[3] = 0x21u;
        ch->pio_buf[4] = 31u;
        memcpy (ch->pio_buf + 8,  "SIMH    ", 8);
        memcpy (ch->pio_buf + 16, "ALPHA CD-ROM    ", 16);
        memcpy (ch->pio_buf + 32, "1.0 ", 4);
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0x25: {                                        /* READ CAPACITY */
        uint32 last = (fsz > 2048u) ? (uint32) ((fsz / 2048u) - 1u) : 0u;
        ch->pio_buf[0] = (uint8) (last >> 24);
        ch->pio_buf[1] = (uint8) (last >> 16);
        ch->pio_buf[2] = (uint8) (last >> 8);
        ch->pio_buf[3] = (uint8) last;
        ch->pio_buf[4] = 0x00u; ch->pio_buf[5] = 0x00u;
        ch->pio_buf[6] = 0x08u; ch->pio_buf[7] = 0x00u; /* 2048 */
        has_data = TRUE;
        total = 8u;
        break;
        }
    case 0x43: {                                        /* READ TOC */
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        uint32 last = (uint32) (fsz / 2048u);
        if ((cdb[1] & 0x02u) != 0) {
            if (alen > 20u) alen = 20u;
            ch->pio_buf[1] = 18u; ch->pio_buf[2] = 1u; ch->pio_buf[3] = 1u;
            ch->pio_buf[5] = 0x14u; ch->pio_buf[6] = 1u;
            ch->pio_buf[9] = 0u; ch->pio_buf[10] = 2u; ch->pio_buf[11] = 0u;
            ch->pio_buf[13] = 0x14u; ch->pio_buf[14] = 0xAAu;
            }
        else {
            if (alen > 20u) alen = 20u;
            ch->pio_buf[1] = 18u; ch->pio_buf[2] = 1u; ch->pio_buf[3] = 1u;
            ch->pio_buf[5] = 0x14u; ch->pio_buf[6] = 1u;
            ch->pio_buf[13] = 0x14u; ch->pio_buf[14] = 0xAAu;
            ch->pio_buf[16] = (uint8) (last >> 24);
            ch->pio_buf[17] = (uint8) (last >> 16);
            ch->pio_buf[18] = (uint8) (last >> 8);
            ch->pio_buf[19] = (uint8) last;
            }
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0x46: {                                        /* GET CONFIGURATION */
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (alen > 16u) alen = 16u;
        ch->pio_buf[3] = 12u;
        ch->pio_buf[7] = 0x08u;                         /* CD-ROM */
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0x4A: {                                        /* GET EVENT STATUS NOTIFICATION */
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (alen > 8u) alen = 8u;
        ch->pio_buf[1] = 6u;
        ch->pio_buf[2] = 0x04u;
        ch->pio_buf[3] = 0x10u;
        ch->pio_buf[5] = 0x02u;                         /* Media present */
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0x51: {                                        /* READ DISC INFORMATION */
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (alen > 34u) alen = 34u;
        ch->pio_buf[1] = 32u;
        ch->pio_buf[2] = 0x0Eu;                         /* Finalized, complete */
        ch->pio_buf[3] = 1u; ch->pio_buf[4] = 1u; ch->pio_buf[5] = 1u; ch->pio_buf[6] = 1u;
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0x1A:                                          /* MODE SENSE(6) */
    case 0x5A: {                                        /* MODE SENSE(10) */
        uint32 alen = (cdb[0] == 0x1Au) ? cdb[4] : ((((uint32) cdb[7]) << 8) | cdb[8]);
        uint8 page = cdb[2] & 0x3Fu;
        uint32 hlen = (cdb[0] == 0x1Au) ? 4u : 8u;
        uint32 plen = hlen;
        if (cdb[0] == 0x1Au) ch->pio_buf[2] = 0x70u;
        else ch->pio_buf[3] = 0x70u;
        if (page == 0x2Au || page == 0x3Fu) {
            ch->pio_buf[hlen] = 0x2Au;
            ch->pio_buf[hlen + 1u] = 20u;
            ch->pio_buf[hlen + 2u] = 0x03u;             /* CD-R/RW/ROM read */
            ch->pio_buf[hlen + 4u] = 0x70u;
            ch->pio_buf[hlen + 6u] = 0x28u;
            plen += 22u;
            }
        if (cdb[0] == 0x1Au) ch->pio_buf[0] = (uint8) (plen - 1u);
        else { ch->pio_buf[0] = (uint8) ((plen - 2u) >> 8); ch->pio_buf[1] = (uint8) (plen - 2u); }
        if (alen > plen) alen = plen;
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0xAD: {                                        /* READ DVD STRUCTURE */
        uint32 alen = (((uint32) cdb[8]) << 8) | cdb[9];
        if (alen > 20u) alen = 20u;
        ch->pio_buf[1] = 18u;
        ch->pio_buf[4] = 0x01u;
        has_data = (alen > 0);
        total = alen;
        break;
        }
    case 0x28:                                          /* READ(10) */
    case 0xA8: {                                        /* READ(12) */
        uint32 lba = (((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) |
                     (((uint32) cdb[4]) << 8) | cdb[5];
        uint32 nblks = (cdb[0] == 0x28u)
            ? ((((uint32) cdb[7]) << 8) | cdb[8])
            : ((((uint32) cdb[6]) << 24) | (((uint32) cdb[7]) << 16) | (((uint32) cdb[8]) << 8) | cdb[9]);
        uint32 bytes = nblks * 2048u;
        if (bytes == 0u) {
            break;
            }
        ch->dma_lba = lba;
        if (!use_dma) {
            uint32 rd = 0;
            if (bytes > sizeof (ch->pio_buf))
                bytes = (uint32) sizeof (ch->pio_buf);
            memset (ch->pio_buf, 0, bytes);
            alpha_disk_read_bytes (u, (t_offset) ((t_uint64) lba * 2048ull), ch->pio_buf, bytes, &rd);
            }
        has_data = TRUE;
        total = bytes;
        break;
        }
    default:
        ch->sense_key = 0x05u; ch->asc = 0x20u;         /* Illegal Request / Invalid CDB */
        ch->error = (ch->sense_key << 4);
        ch->seccnt = 0x03u;
        ch->status = 0x51u;
        ide_raise_irq (c);
        return;
    }

if (!has_data) {
    if (use_dma && (ch->bm_cmd & 0x01u))
        ch->bm_status = (ch->bm_status & ~0x01u) | 0x04u;
    ch->seccnt = 0x03u;
    ch->status = 0x50u;
    ch->phase = IDE_PHASE_IDLE;
    if (use_dma) {
        ch->dma_pending = TRUE;
        ch->dma_is_nodata = TRUE;
        if (ch->bm_cmd & 0x01u)
            ide_finish_dma (c, ch, u);
        }
    else
        ide_raise_irq (c);
    return;
    }

if (use_dma) {
    ch->pio_len = total;
    ch->dma_pending = TRUE;
    ch->dma_bytes = total;
    ch->dma_to_host = TRUE;
    ch->dma_is_atapi = TRUE;
    ch->dma_is_nodata = FALSE;
    ch->phase = IDE_PHASE_IDLE;
    ch->status = 0xD0u;                                 /* BSY | DRDY while awaiting/running DMA */
    if (ch->bm_cmd & 0x01u)
        ide_finish_dma (c, ch, u);
    return;
    }

/* ATAPI PIO Data-In: cap each DRQ block to <= 0xF800 (31 x 2KB sectors)
   so 32-sector (65536B) reads never wrap 16-bit lba1/lba2 to 0x0000. */
ch->pio_pos = 0;
ch->pio_len = total;
{
    uint32 chunk = (total > 0xF800u) ? 0xF800u : total;
    ch->pio_drq_end = chunk;
    ch->lba1 = (uint8) (chunk & 0xFFu);
    ch->lba2 = (uint8) ((chunk >> 8) & 0xFFu);
}
ch->seccnt = 0x02u;                                     /* C/D=0, I/O=1 (Host reads data) */
ch->phase = IDE_PHASE_ATAPI_DATA_IN;
ch->status = 0x58u;                                     /* DRDY | DSC | DRQ */
ide_raise_irq (c);
}

static void ide_wr_mrdmode (uint8 bv)
{
if (bv & 0x04u) ide_update_irq (0, FALSE);
if (bv & 0x08u) ide_update_irq (1, FALSE);
ide_cfg[0x71] = (ide_cfg[0x71] & 0x0Cu) | (bv & ~0x0Cu);
}

uint32 ide_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit)
{
*hit = FALSE;
#ifdef ALPHA_CLIPPER
/* OS QUIRK (Clipper PCI0 slot map): tu0 occupies PCI0 slot 3; place CMD646 IDE at slot 6. */
if ((ide_dev.flags & DEV_DIS) || bus != 0 || slot != 6 || func != 0)
#else
if ((ide_dev.flags & DEV_DIS) || bus != 1 || slot != 10 || func != 0)
#endif
    return 0xFFFFFFFFu;
*hit = TRUE;
{
    uint32 r = reg & 0xFFu;
    uint32 v = ide_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) ide_cfg[(r + 1u) & 0xFFu]) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) ide_cfg[(r + 2u) & 0xFFu]) << 16;
        v |= ((uint32) ide_cfg[(r + 3u) & 0xFFu]) << 24;
        }
    sim_debug (IDE_DBG_CFG, &ide_dev, "cfg_rd reg=0x%02X lnt=%u -> 0x%08X\n", r, lnt, v);
    return v;
}
}

static void ide_write_bar (uint32 off, uint32 val, uint32 size_bytes)
{
uint32 mask = ~(size_bytes - 1u);
uint32 b = (val == 0xFFFFFFFFu || val == 0xFFFFFFFEu) ? (mask | 1u) : ((val & mask) | 1u);
ide_cfg[off + 0u] = (uint8) (b & 0xFFu);
ide_cfg[off + 1u] = (uint8) ((b >> 8) & 0xFFu);
ide_cfg[off + 2u] = (uint8) ((b >> 16) & 0xFFu);
ide_cfg[off + 3u] = (uint8) ((b >> 24) & 0xFFu);
}

void ide_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit)
{
*hit = FALSE;
#ifdef ALPHA_CLIPPER
/* OS QUIRK (Clipper PCI0 slot map): tu0 occupies PCI0 slot 3; place CMD646 IDE at slot 6. */
if ((ide_dev.flags & DEV_DIS) || bus != 0 || slot != 6 || func != 0)
#else
if ((ide_dev.flags & DEV_DIS) || bus != 1 || slot != 10 || func != 0)
#endif
    return;
*hit = TRUE;
{
    uint32 r = reg & 0xFFu;
    uint32 nb = (lnt == L_BYTE) ? 1u : (lnt == L_WORD) ? 2u : 4u;
    uint32 i;
    sim_debug (IDE_DBG_CFG, &ide_dev, "cfg_wr reg=0x%02X lnt=%u val=0x%08X\n", r, lnt, val);
    if (lnt == L_LONG) {
        if ((r == 0x10u) && (ide_cfg[0x09] & 1u)) { ide_write_bar (r, val, 8u); return; }
        if ((r == 0x14u) && (ide_cfg[0x09] & 1u)) { ide_write_bar (r, val, 4u); return; }
        if ((r == 0x18u) && (ide_cfg[0x09] & 4u)) { ide_write_bar (r, val, 8u); return; }
        if ((r == 0x1Cu) && (ide_cfg[0x09] & 4u)) { ide_write_bar (r, val, 4u); return; }
        if (r == 0x10u || r == 0x14u || r == 0x18u || r == 0x1Cu) {
            ide_cfg[r] = ide_cfg[r + 1u] = ide_cfg[r + 2u] = ide_cfg[r + 3u] = 0;
            return;
            }
        if (r == 0x20u) { ide_write_bar (r, val, 16u); return; }
        if (r == 0x24u || r == 0x30u) {
            ide_cfg[r] = ide_cfg[r + 1u] = ide_cfg[r + 2u] = ide_cfg[r + 3u] = 0;
            return;
            }
        }
    for (i = 0; i < nb; i++) {
        uint32 off = (r + i) & 0xFFu;
        uint8 bv = (uint8) ((val >> (i * 8u)) & 0xFFu);
        if (off <= 0x03u || (off >= 0x08u && off <= 0x0Bu) ||
            off == 0x0Eu || (off >= 0x30u && off <= 0x33u))
            continue;
        if (off == 0x50u) {                             /* CFR: bit 2 W1C CH0 IRQ */
            if (bv & 0x04u) ide_update_irq (0, FALSE);
            ide_cfg[0x50] = (ide_cfg[0x50] & 0x04u) | (bv & ~0x04u);
            continue;
            }
        if (off == 0x57u) {                             /* ARTTIM23: bit 4 W1C CH1 IRQ */
            if (bv & 0x10u) ide_update_irq (1, FALSE);
            ide_cfg[0x57] = (ide_cfg[0x57] & 0x10u) | (bv & ~0x10u);
            continue;
            }
        if (off == 0x71u) {                             /* MRDMODE: bits 2,3 W1C IRQs */
            ide_wr_mrdmode (bv);
            continue;
            }
        ide_cfg[off] = bv;
        }
}
}

static t_bool ide_decode_port (uint32 p, int *ch_out, uint32 *reg_out, t_bool *is_bmdma)
{
uint32 bar0 = ide_bar (0) & 0xFFF8u;
uint32 bar1 = ide_bar (1) & 0xFFFCu;
uint32 bar2 = ide_bar (2) & 0xFFF8u;
uint32 bar3 = ide_bar (3) & 0xFFFCu;
uint32 bar4 = ide_bar (4) & 0xFFF0u;
t_bool io_en = (ide_cfg[0x04] & 1u) != 0;

*is_bmdma = FALSE;
if (io_en && bar4 >= 0x100u && p >= bar4 && p < (bar4 + 16u)) {
    *ch_out = (p >= (bar4 + 8u)) ? 1 : 0;
    *reg_out = (p - bar4) & 7u;
    *is_bmdma = TRUE;
    return TRUE;
    }
if (io_en && (ide_cfg[0x09] & 1u)) {
    if (bar0 >= 0x100u && p >= bar0 && p < (bar0 + 8u)) {
        *ch_out = 0; *reg_out = p - bar0; return TRUE;
        }
    if (bar1 >= 0x100u && p == (bar1 + 2u)) {
        *ch_out = 0; *reg_out = 8u; return TRUE;
        }
    }
else {
    if (p >= 0x1F0u && p <= 0x1F7u) { *ch_out = 0; *reg_out = p - 0x1F0u; return TRUE; }
    if (p == 0x3F6u) { *ch_out = 0; *reg_out = 8u; return TRUE; }
    }
if (io_en && (ide_cfg[0x09] & 4u)) {
    if (bar2 >= 0x100u && p >= bar2 && p < (bar2 + 8u)) {
        *ch_out = 1; *reg_out = p - bar2; return TRUE;
        }
    if (bar3 >= 0x100u && p == (bar3 + 2u)) {
        *ch_out = 1; *reg_out = 8u; return TRUE;
        }
    }
else {
    if (p >= 0x170u && p <= 0x177u) { *ch_out = 1; *reg_out = p - 0x170u; return TRUE; }
    if (p == 0x376u) { *ch_out = 1; *reg_out = 8u; return TRUE; }
    }
return FALSE;
}

uint32 ide_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
int c = -1;
uint32 reg = 0;
t_bool is_bm = FALSE;
*hit = FALSE;
if (ide_dev.flags & DEV_DIS)
    return 0xFFFFFFFFu;
if (!ide_decode_port (p, &c, &reg, &is_bm))
    return 0xFFFFFFFFu;
*hit = TRUE;
{
    IDE_CH *ch = &ide_ch[c];
    UNIT *u = &ide_units[c * 2 + ((ch->devsel >> 4) & 1)];
    if (is_bm) {
        if (reg == 0u) return ch->bm_cmd;
        /* CMD646U exposes MRDMODE (0x71) at BAR4+1 and BMIDECSR (0x79) at BAR4+9 */
        if (reg == 1u) return (c == 0) ? ide_cfg[0x71] : ide_cfg[0x79];
        if (reg == 2u) return ch->bm_status | 0x60u;
        if (reg == 3u) return (c == 0) ? ide_cfg[0x73] : ide_cfg[0x7B];
        if (reg >= 4u && reg <= 7u) {
            uint32 sh = (reg - 4u) * 8u;
            return (ch->bm_prdt >> sh);
            }
        return 0;
        }
    if (!(u->flags & UNIT_ATT) && reg == 7u) {
        sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd unatt status=0x00 (irq_pend=%d drv=%d)\n",
                   c, ch->irq_pend, (ch->devsel >> 4) & 1);
        ide_update_irq (c, FALSE);
        return 0x00u;
        }
    if (!(u->flags & UNIT_ATT) && reg == 8u)
        return 0x00u;
    if (!(u->flags & UNIT_ATT) && reg >= 1u && reg <= 5u &&
        ch->unatt_sig_active[(ch->devsel >> 4) & 1]) {
        sim_debug (IDE_DBG_IO, &ide_dev, "ch%d drv%d rd unatt reg%u=0xFF\n",
                   c, (ch->devsel >> 4) & 1, reg);
        return 0xFFu;
        }
    if (reg == 0u) {
        uint32 v = 0;
        uint32 nb = (lnt >= L_LONG) ? 4u : (lnt == L_WORD) ? 2u : 1u;
        uint32 k;
        for (k = 0; k < nb; k++) {
            uint8 b = (ch->pio_pos < ch->pio_len) ? ch->pio_buf[ch->pio_pos++] : 0u;
            v |= ((uint32) b) << (k * 8u);
            }
        if (ch->phase == IDE_PHASE_ATAPI_DATA_IN) {
            if (ch->pio_pos >= ch->pio_drq_end) {
                if (ch->pio_pos < ch->pio_len) {
                    uint32 rem = ch->pio_len - ch->pio_pos;
                    uint32 chunk = (rem > 0xF800u) ? 0xF800u : rem;
                    ch->pio_drq_end = ch->pio_pos + chunk;
                    ch->lba1 = (uint8) (chunk & 0xFFu);
                    ch->lba2 = (uint8) ((chunk >> 8) & 0xFFu);
                    ch->seccnt = 0x02u;
                    ch->status = 0x58u;
                    ide_raise_irq (c);
                    }
                else {
                    ch->seccnt = 0x03u;
                    ch->phase = IDE_PHASE_IDLE;
                    ch->status = 0x50u;
                    ide_raise_irq (c);
                    }
                }
            }
        else if (ch->pio_pos >= ch->pio_len) {
            if (ch->phase == IDE_PHASE_PIO_IN && ch->secs_left > 1u) {
                ch->secs_left--;
                ch->cur_lba++;
                ide_pio_start_sector (ch, u, FALSE);
                ide_raise_irq (c);
                }
            else {
                ch->secs_left = 0;
                ch->phase = IDE_PHASE_IDLE;
                ch->status = 0x50u;
                }
            }
        return v;
        }
    switch (reg) {
        case 1: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd err=0x%02X\n", c, ch->error); return ch->error;
        case 2: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd cnt=0x%02X\n", c, ch->seccnt); return ch->seccnt;
        case 3: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd lba0=0x%02X\n", c, ch->lba0); return ch->lba0;
        case 4: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd lba1=0x%02X\n", c, ch->lba1); return ch->lba1;
        case 5: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd lba2=0x%02X\n", c, ch->lba2); return ch->lba2;
        case 6: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd devsel=0x%02X\n", c, ch->devsel); return ch->devsel;
        case 7:
            sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd status=0x%02X (irq_pend=%d drv=%d)\n",
                       c, ch->status, ch->irq_pend, (ch->devsel >> 4) & 1);
            ide_update_irq (c, FALSE);
            return ch->status;
        case 8:
            sim_debug (IDE_DBG_IO, &ide_dev, "ch%d rd altstat=0x%02X\n", c, ch->status);
            return ch->status;
        default: return 0;
        }
}
}

static t_uint64 ide_extract_lba (const IDE_CH *ch, t_bool lba48)
{
if (lba48)
    return ((t_uint64) ch->lba0) | (((t_uint64) ch->lba1) << 8) | (((t_uint64) ch->lba2) << 16) |
           (((t_uint64) ch->lba0_hob) << 24) | (((t_uint64) ch->lba1_hob) << 32) | (((t_uint64) ch->lba2_hob) << 40);
return ((t_uint64) ch->lba0) | (((t_uint64) ch->lba1) << 8) | (((t_uint64) ch->lba2) << 16) |
       (((t_uint64) (ch->devsel & 0x0Fu)) << 24);
}

void ide_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
int c = -1;
uint32 reg = 0;
t_bool is_bm = FALSE;
*hit = FALSE;
if (ide_dev.flags & DEV_DIS)
    return;
if (!ide_decode_port (p, &c, &reg, &is_bm))
    return;
*hit = TRUE;
{
    IDE_CH *ch = &ide_ch[c];
    UNIT *u = &ide_units[c * 2 + ((ch->devsel >> 4) & 1)];
    uint8 b = (uint8) (val & 0xFFu);
    if (is_bm) {
        if (reg == 0u) {
            uint8 prev = ch->bm_cmd;
            ch->bm_cmd = b & 0x09u;
            if ((b & 0x01u) != 0) {
                ch->bm_status |= 0x01u;
                if (!(prev & 0x01u) && ch->dma_pending)
                    ide_finish_dma (c, ch, u);
                }
            else
                ch->bm_status &= ~0x01u;
            }
        else if (reg == 1u) {
            if (c == 0)
                ide_wr_mrdmode (b);
            else
                ide_cfg[0x79] = b;
            }
        else if (reg == 2u) {
            if (b & 0x04u) ide_update_irq (c, FALSE);
            ch->bm_status = (ch->bm_status & ~(b & 0x06u)) | 0x60u;
            }
        else if (reg == 3u) {
            ide_cfg[(c == 0) ? 0x73u : 0x7Bu] = b;
            }
        else if (reg >= 4u && reg <= 7u) {
            if (lnt == L_LONG && reg == 4u)
                ch->bm_prdt = val;
            else if (lnt == L_WORD && (reg == 4u || reg == 6u)) {
                uint32 sh = (reg - 4u) * 8u;
                ch->bm_prdt = (ch->bm_prdt & ~(0xFFFFu << sh)) | ((val & 0xFFFFu) << sh);
                }
            else {
                uint32 sh = (reg - 4u) * 8u;
                ch->bm_prdt = (ch->bm_prdt & ~(0xFFu << sh)) | (((uint32) b) << sh);
                }
            }
        return;
        }
    if (reg == 0u) {
        uint32 nb = (lnt >= L_LONG) ? 4u : (lnt == L_WORD) ? 2u : 1u;
        uint32 k;
        if (ch->phase == IDE_PHASE_ATAPI_CDB) {
            for (k = 0; k < nb && ch->cdb_pos < 12u; k++)
                ch->cdb[ch->cdb_pos++] = (uint8) ((val >> (k * 8u)) & 0xFFu);
            if (ch->cdb_pos >= 12u)
                ide_exec_atapi_cdb (c, ch, u);
            return;
            }
        for (k = 0; k < nb && ch->pio_pos < ch->pio_len; k++)
            ch->pio_buf[ch->pio_pos++] = (uint8) ((val >> (k * 8u)) & 0xFFu);
        if (ch->pio_pos >= ch->pio_len && ch->phase == IDE_PHASE_PIO_OUT && (u->flags & UNIT_ATT)) {
            if (!(u->flags & UNIT_RO))
                alpha_disk_write_bytes (u, (t_offset) (ch->cur_lba * 512ull), ch->pio_buf, 512u, NULL);
            if (ch->secs_left > 1u) {
                ch->secs_left--;
                ch->cur_lba++;
                ide_pio_start_sector (ch, u, TRUE);
                }
            else {
                ch->secs_left = 0;
                ch->phase = IDE_PHASE_IDLE;
                ch->status = 0x50u;
                }
            ide_raise_irq (c);
            }
        return;
        }
    switch (reg) {
        case 1: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d wr feat=0x%02X\n", c, b); ch->unatt_sig_active[(ch->devsel >> 4) & 1] = FALSE; ch->feature_hob = ch->feature; ch->feature = b; break;
        case 2: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d wr cnt=0x%02X\n", c, b); ch->unatt_sig_active[(ch->devsel >> 4) & 1] = FALSE; ch->seccnt_hob = ch->seccnt; ch->seccnt = b; break;
        case 3: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d wr lba0=0x%02X\n", c, b); ch->unatt_sig_active[(ch->devsel >> 4) & 1] = FALSE; ch->lba0_hob = ch->lba0; ch->lba0 = b; break;
        case 4: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d wr lba1=0x%02X\n", c, b); ch->unatt_sig_active[(ch->devsel >> 4) & 1] = FALSE; ch->lba1_hob = ch->lba1; ch->lba1 = b; break;
        case 5: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d wr lba2=0x%02X\n", c, b); ch->unatt_sig_active[(ch->devsel >> 4) & 1] = FALSE; ch->lba2_hob = ch->lba2; ch->lba2 = b; break;
        case 6: sim_debug (IDE_DBG_IO, &ide_dev, "ch%d wr devsel=0x%02X\n", c, b); ch->devsel = b; break;
        case 7: {
            t_bool is_cd = ide_is_cdrom (u);
            uint32 nsec48 = (((uint32) ch->seccnt_hob) << 8) | ch->seccnt;
            uint32 nsec28 = (ch->seccnt == 0u) ? 256u : ch->seccnt;
            sim_debug (IDE_DBG_CMD, &ide_dev, "ch%d drv%d cmd=0x%02X feat=0x%02X cnt=0x%02X lba=%02X:%02X:%02X devsel=0x%02X att=%d cd=%d\n",
                       c, (ch->devsel >> 4) & 1, b, ch->feature, ch->seccnt, ch->lba2, ch->lba1, ch->lba0, ch->devsel,
                       (u->flags & UNIT_ATT) != 0, is_cd);
            if (nsec48 == 0u) nsec48 = 65536u;
            if (!(u->flags & UNIT_ATT)) {
                ch->status = 0x51u; ch->error = 0x04u;
                ide_raise_irq (c);
                break;
                }
            if (b == 0x90u) {                           /* EXECUTE DEVICE DIAGNOSTIC */
                ide_load_signature (ch, &ide_units[c * 2]);
                ch->unatt_sig_active[0] = !(ide_units[c * 2].flags & UNIT_ATT);
                ch->unatt_sig_active[1] = !(ide_units[c * 2 + 1].flags & UNIT_ATT);
                ide_raise_irq (c);
                break;
                }
            if (b == 0x08u) {                           /* ATAPI DEVICE RESET */
                if (is_cd) {
                    /* ATA/ATAPI DEVICE RESET (0x08) resets an ATAPI device
                       and loads its signature without asserting INTRQ. */
                    ch->phase = IDE_PHASE_IDLE;
                    ch->pio_len = ch->pio_pos = 0;
                    ch->secs_left = 0;
                    ide_load_signature (ch, u);
                    }
                else {
                    ch->status = 0x51u; ch->error = 0x04u;
                    ide_raise_irq (c);
                    }
                break;
                }
            if (b == 0xA1u) {                           /* IDENTIFY PACKET DEVICE */
                if (is_cd) ide_identify (ch, u, TRUE);
                else { ch->status = 0x51u; ch->error = 0x04u; }
                ide_raise_irq (c);
                break;
                }
            if (b == 0xECu) {                           /* IDENTIFY DEVICE */
                if (is_cd) {
                    ide_load_signature (ch, u);
                    ch->status = 0x51u; ch->error = 0x04u;
                    }
                else
                    ide_identify (ch, u, FALSE);
                ide_raise_irq (c);
                break;
                }
            if (b == 0xA0u && is_cd) {                  /* ATAPI PACKET */
                ch->cdb_pos = 0;
                memset (ch->cdb, 0, sizeof (ch->cdb));
                ch->seccnt = 0x01u;                     /* C/D=1, I/O=0 (Await CDB) */
                ch->phase = IDE_PHASE_ATAPI_CDB;
                ch->status = 0x58u;
                /* Word 0=0x85C0 advertises Accelerated DRQ (no INTRQ before CDB). */
                break;
                }
            if (b == 0x20u || b == 0x21u || b == 0xC4u || b == 0x24u || b == 0x29u) {
                t_bool l48 = (b == 0x24u || b == 0x29u);
                ch->is_lba48 = l48;
                ch->cur_lba = ide_extract_lba (ch, l48);
                ch->secs_left = l48 ? nsec48 : nsec28;
                ide_pio_start_sector (ch, u, FALSE);
                ide_raise_irq (c);
                }
            else if (b == 0x30u || b == 0x31u || b == 0xC5u || b == 0x34u || b == 0x39u) {
                t_bool l48 = (b == 0x34u || b == 0x39u);
                ch->is_lba48 = l48;
                ch->cur_lba = ide_extract_lba (ch, l48);
                ch->secs_left = l48 ? nsec48 : nsec28;
                ide_pio_start_sector (ch, u, TRUE);
                }
            else if (b == 0xC8u || b == 0xC9u || b == 0x25u ||
                     b == 0xCAu || b == 0xCBu || b == 0x35u) {
                t_bool l48 = (b == 0x25u || b == 0x35u);
                t_bool is_rd = (b == 0xC8u || b == 0xC9u || b == 0x25u);
                uint32 nsec = l48 ? nsec48 : nsec28;
                ch->dma_lba = ide_extract_lba (ch, l48);
                ch->dma_bytes = nsec * 512u;
                ch->dma_to_host = is_rd;
                ch->dma_is_atapi = FALSE;
                ch->dma_is_nodata = FALSE;
                ch->dma_pending = TRUE;
                ch->status = 0xD0u;
                if (ch->bm_cmd & 0x01u)
                    ide_finish_dma (c, ch, u);
                }
            else if (b == 0xE7u || b == 0xEAu) {        /* FLUSH CACHE / FLUSH CACHE EXT */
                alpha_disk_flush (u);
                ch->error = 0;
                ch->status = 0x50u;
                ide_raise_irq (c);
                }
            else {
                ch->error = 0;
                ch->status = 0x50u;
                ide_raise_irq (c);
                }
            break;
            }
        case 8: {
            t_bool prev_srst = (ch->ctrl & 0x04u) != 0;
            sim_debug (IDE_DBG_IO, &ide_dev, "ch%d wr ctrl=0x%02X (prev_srst=%d)\n", c, b, prev_srst);
            ch->ctrl = b;
            if (!prev_srst && (b & 0x04u)) {
                ch->phase = IDE_PHASE_IDLE;
                ch->dma_pending = FALSE;
                ch->status = 0x80u;
                }
            else if (prev_srst && !(b & 0x04u)) {
                ch->devsel &= ~0x10u;
                ide_load_signature (ch, &ide_units[c * 2]);
                ch->unatt_sig_active[0] = !(ide_units[c * 2].flags & UNIT_ATT);
                ch->unatt_sig_active[1] = !(ide_units[c * 2 + 1].flags & UNIT_ATT);
                }
            break;
            }
        }
}
}

/* ======================================================================
   4. Creative Sound Blaster 16 / ESS1888 ISA Audio (0x220..0x22F, IRQ 5)
      Clean-room DSP v4.05, CT1745 Mixer, OPL3 stub, 8237A DMA Ch 1 & Ch 5,
      SDL2 live audio output and optional RIFF WAV capture via ATTACH SB.
      References: [SB16-HW] Creative Sound Blaster Series HW Programming Guide,
                  [8237A] Intel 8237A Programmable DMA Controller Datasheet.
   ====================================================================== */

#if defined(USE_SIM_VIDEO) && defined(HAVE_LIBSDL)
#include <SDL.h>
#define ALPHA_HAS_SDL_AUDIO 1
#else
#define ALPHA_HAS_SDL_AUDIO 0
#endif

#define SB16_OUT_RATE       44100u
#define SB16_READ_FIFO_SZ   64u
#define SB16_POLL_INTERVAL  200000

static struct {
    uint8  reset_reg;
    uint8  cmd;
    uint8  cmd_params[4];
    uint32 cmd_need;
    uint32 cmd_got;
    uint8  read_fifo[SB16_READ_FIFO_SZ];
    uint32 rf_head, rf_tail;
    uint8  test_reg;
    t_bool speaker_on;
    uint8  e2_val;
    uint32 e2_cnt;

    uint8  mixer_idx;
    uint8  mixer[256];
    uint8  irq_stat;                                    /* Mixer 0x82: bit0=8-bit, bit1=16-bit */

    uint8  opl_idx;
    uint8  opl_regs[256];
    uint8  opl_status;

    t_bool dma_active;
    t_bool dma_paused;
    t_bool dma_auto;
    t_bool dma_exit_auto;
    t_bool dma_16bit;
    t_bool dma_stereo;
    t_bool dma_signed;
    t_bool dma_input;
    t_bool silence_active;
    uint32 sample_rate;
    uint32 block_samples;
    uint32 dma_rem;
    uint32 last_poll_ms;
    uint32 frac_accum;

    uint32 resamp_phase;
    int16  prev_l, prev_r;

    t_bool audio_enabled;
    uint32 total_frames;
    uint32 nonsilent_frames;
    uint32 irqs_raised;
    uint32 dsp_cmds;

    FILE  *wav_fp;
    uint32 wav_data_bytes;

#if ALPHA_HAS_SDL_AUDIO
    SDL_AudioDeviceID sdl_dev;
    t_bool sdl_failed;
    t_bool sdl_paused;
    uint32 sdl_idle_since_ms;
#endif
    } sb_state;

static t_stat sb_svc (UNIT *uptr);
static UNIT sb_unit = { UDATA (&sb_svc, UNIT_IDLE | UNIT_ATTABLE, 0) };

static t_bool alpha_sb16_is_active (void)
{
return sb_state.dma_active && !sb_state.dma_paused;
}

static uint32 sb16_irq_num (void)
{
uint8 v = sb_state.mixer[0x80];
if (v & 0x01u) return 9u;
if (v & 0x02u) return 5u;
if (v & 0x04u) return 7u;
if (v & 0x08u) return 10u;
return 5u;
}

static int sb16_dma8_ch (void)
{
uint8 v = sb_state.mixer[0x81];
if (v & 0x02u) return 1;
if (v & 0x08u) return 3;
if (v & 0x01u) return 0;
return 1;
}

static int sb16_dma16_ch (void)
{
uint8 v = sb_state.mixer[0x81];
if (v & 0x20u) return 5;
if (v & 0x40u) return 6;
if (v & 0x80u) return 7;
return sb16_dma8_ch ();
}

static void sb16_update_irq (void)
{
isa_set_irq_ext (sb16_irq_num (), (sb_state.irq_stat & 0x07u) != 0);
}

static void sb16_raise_irq (uint8 bit)
{
sb_state.irq_stat |= bit;
sb_state.irqs_raised++;
sb16_update_irq ();
}

static void sb16_fifo_clear (void)
{
sb_state.rf_head = 0;
sb_state.rf_tail = 0;
}

static void sb16_fifo_push (uint8 b)
{
uint32 next = (sb_state.rf_head + 1u) % SB16_READ_FIFO_SZ;
if (next != sb_state.rf_tail) {
    sb_state.read_fifo[sb_state.rf_head] = b;
    sb_state.rf_head = next;
    }
}

static t_bool sb16_fifo_has (void)
{
return sb_state.rf_head != sb_state.rf_tail;
}

static uint8 sb16_fifo_pop (void)
{
uint8 b;
if (!sb16_fifo_has ())
    return 0xAAu;
b = sb_state.read_fifo[sb_state.rf_tail];
sb_state.rf_tail = (sb_state.rf_tail + 1u) % SB16_READ_FIFO_SZ;
return b;
}

#if ALPHA_HAS_SDL_AUDIO
static void sb16_sdl_close (void)
{
if (sb_state.sdl_dev != 0) {
    SDL_CloseAudioDevice (sb_state.sdl_dev);
    sb_state.sdl_dev = 0;
    sb_state.sdl_paused = FALSE;
    sb_state.sdl_idle_since_ms = 0u;
    }
}

static void sb16_sdl_ensure_open (void)
{
SDL_AudioSpec want, have;
if (!sb_state.audio_enabled || sb_state.sdl_dev != 0 || sb_state.sdl_failed)
    return;
if (!(SDL_WasInit (SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
    if (SDL_InitSubSystem (SDL_INIT_AUDIO) < 0) {
        sb_state.sdl_failed = TRUE;
        return;
        }
    }
memset (&want, 0, sizeof (want));
want.freq     = (int) SB16_OUT_RATE;
want.format   = AUDIO_S16SYS;
want.channels = 2;
want.samples  = 1024;
sb_state.sdl_dev = SDL_OpenAudioDevice (NULL, 0, &want, &have, 0);
if (sb_state.sdl_dev == 0) {
    sb_state.sdl_failed = TRUE;
    return;
    }
sb_state.sdl_paused = FALSE;
sb_state.sdl_idle_since_ms = 0u;
SDL_PauseAudioDevice (sb_state.sdl_dev, 0);
}

static void sb16_wake_audio (void)
{
if (sb_state.sdl_dev != 0 && sb_state.sdl_paused) {
    SDL_PauseAudioDevice (sb_state.sdl_dev, 0);
    sb_state.sdl_paused = FALSE;
    sb_state.sdl_idle_since_ms = 0u;
    ALPHA_SLEEP_TRACE ("SB16 paused -> active");
    }
}
#else
static inline void sb16_wake_audio (void) {}
#endif

static void sb16_wav_write_header (FILE *fp, uint32 data_bytes)
{
uint32 riff_sz = 36u + data_bytes;
uint32 byte_rate = SB16_OUT_RATE * 4u;
uint8 hdr[44] = {
    'R','I','F','F',
    (uint8) (riff_sz & 0xFFu), (uint8) ((riff_sz >> 8) & 0xFFu),
    (uint8) ((riff_sz >> 16) & 0xFFu), (uint8) ((riff_sz >> 24) & 0xFFu),
    'W','A','V','E','f','m','t',' ',
    16, 0, 0, 0, 1, 0, 2, 0,
    (uint8) (SB16_OUT_RATE & 0xFFu), (uint8) ((SB16_OUT_RATE >> 8) & 0xFFu),
    (uint8) ((SB16_OUT_RATE >> 16) & 0xFFu), (uint8) ((SB16_OUT_RATE >> 24) & 0xFFu),
    (uint8) (byte_rate & 0xFFu), (uint8) ((byte_rate >> 8) & 0xFFu),
    (uint8) ((byte_rate >> 16) & 0xFFu), (uint8) ((byte_rate >> 24) & 0xFFu),
    4, 0, 16, 0, 'd','a','t','a',
    (uint8) (data_bytes & 0xFFu), (uint8) ((data_bytes >> 8) & 0xFFu),
    (uint8) ((data_bytes >> 16) & 0xFFu), (uint8) ((data_bytes >> 24) & 0xFFu)
    };
fseek (fp, 0, SEEK_SET);
fwrite (hdr, 1, sizeof (hdr), fp);
}

static void sb16_emit_stereo (const int16 *pcm, uint32 frames)
{
uint32 i;
if (frames == 0u)
    return;
sb_state.total_frames += frames;
for (i = 0; i < frames; i++) {
    int32 l = pcm[i * 2u];
    int32 r = pcm[i * 2u + 1u];
    if (l > 32 || l < -32 || r > 32 || r < -32)
        sb_state.nonsilent_frames++;
    }
if (sb_state.wav_fp) {
    fwrite (pcm, 4u, frames, sb_state.wav_fp);
    sb_state.wav_data_bytes += frames * 4u;
    }
#if ALPHA_HAS_SDL_AUDIO
if (sb_state.audio_enabled) {
    sb16_sdl_ensure_open ();
    if (sb_state.sdl_dev != 0) {
        uint32 max_q = (SB16_OUT_RATE * 4u * 160u) / 1000u;
        sb16_wake_audio ();
        if (SDL_GetQueuedAudioSize (sb_state.sdl_dev) < max_q)
            SDL_QueueAudio (sb_state.sdl_dev, pcm, frames * 4u);
        sb_state.sdl_idle_since_ms = 0u;
        }
    }
#endif
}

static void sb16_mixer_reset (void)
{
memset (sb_state.mixer, 0, sizeof (sb_state.mixer));
sb_state.mixer[0x04] = 0xCCu;
sb_state.mixer[0x22] = 0xCCu;
sb_state.mixer[0x26] = 0xCCu;
sb_state.mixer[0x30] = 0xF8u;
sb_state.mixer[0x31] = 0xF8u;
sb_state.mixer[0x32] = 0xF8u;
sb_state.mixer[0x33] = 0xF8u;
sb_state.mixer[0x34] = 0xF8u;
sb_state.mixer[0x35] = 0xF8u;
sb_state.mixer[0x36] = 0xF8u;
sb_state.mixer[0x37] = 0xF8u;
sb_state.mixer[0x38] = 0xF8u;
sb_state.mixer[0x39] = 0xF8u;
sb_state.mixer[0x3C] = 0x1Fu;
sb_state.mixer[0x44] = 0x80u;
sb_state.mixer[0x45] = 0x80u;
sb_state.mixer[0x46] = 0x80u;
sb_state.mixer[0x47] = 0x80u;
/* OS QUIRK (Linux snd-sb16): probes mixer 0x80/0x81 for ISA IRQ 5 / DMA 1&5,
   triggers 0xF2 to verify IRQ delivery via 0x82, and ACKs via 0x22E/0x22F. */
sb_state.mixer[0x80] = 0x02u;                           /* IRQ 5 */
sb_state.mixer[0x81] = 0x22u;                           /* DMA 1 + DMA 5 */
sb_state.mixer[0x82] = 0x00u;
}

static void sb16_dsp_reset (void)
{
sb_state.cmd = 0;
sb_state.cmd_need = 0;
sb_state.cmd_got = 0;
sb_state.dma_active = FALSE;
sb_state.dma_paused = FALSE;
sb_state.dma_auto = FALSE;
sb_state.dma_exit_auto = FALSE;
sb_state.silence_active = FALSE;
sb_state.sample_rate = 22050u;
sb_state.block_samples = 2048u;
sb_state.dma_rem = 0;
sb_state.irq_stat = 0;
sb_state.e2_val = 0xAAu;
sb_state.e2_cnt = 0;
sb_state.prev_l = 0;
sb_state.prev_r = 0;
sb_state.resamp_phase = 0;
sb_state.frac_accum = 0;
sb_state.last_poll_ms = sim_os_msec ();
sb16_fifo_clear ();
sb16_update_irq ();
}

static t_stat sb_reset (DEVICE *dptr)
{
FILE  *saved_wav = sb_state.wav_fp;
uint32 saved_wav_bytes = sb_state.wav_data_bytes;
t_bool saved_audio = sb_state.audio_enabled;
#if ALPHA_HAS_SDL_AUDIO
SDL_AudioDeviceID saved_dev = sb_state.sdl_dev;
t_bool saved_paused = sb_state.sdl_paused;
uint32 saved_idle_since = sb_state.sdl_idle_since_ms;
#endif
(void) dptr;
memset (&sb_state, 0, sizeof (sb_state));
sb_state.wav_fp = saved_wav;
sb_state.wav_data_bytes = saved_wav_bytes;
sb_state.audio_enabled = saved_audio;
#if ALPHA_HAS_SDL_AUDIO
sb_state.sdl_dev = saved_dev;
sb_state.sdl_paused = saved_paused;
sb_state.sdl_idle_since_ms = saved_idle_since;
#endif
sb16_mixer_reset ();
sb16_dsp_reset ();
if (sim_is_active (&sb_unit))
    sim_cancel (&sb_unit);
#if ALPHA_HAS_SDL_AUDIO
if (alpha_periph_sleep_enabled () && sb_state.sdl_dev != 0 && !sb_state.sdl_paused) {
    sb_state.sdl_idle_since_ms = sim_os_msec ();
    sim_activate_after (&sb_unit, ALPHA_SLEEP_AUDIO_CHECK_US);
    }
#endif
return SCPE_OK;
}

static uint32 sb16_cmd_param_count (uint8 cmd)
{
if ((cmd >= 0xB0u && cmd <= 0xBFu) || (cmd >= 0xC0u && cmd <= 0xCFu))
    return 3u;
switch (cmd) {
    case 0x10u: case 0x40u: case 0xE0u: case 0xE2u: case 0xE4u:
    case 0x04u: case 0x08u: case 0x0Fu:
        return 1u;
    case 0x05u: case 0x0Eu: case 0x14u: case 0x16u: case 0x17u:
    case 0x24u: case 0x41u: case 0x42u: case 0x48u: case 0x74u:
    case 0x75u: case 0x76u: case 0x77u: case 0x80u:
        return 2u;
    default:
        return 0u;
    }
}

static void sb16_exec_cmd (uint8 cmd)
{
const uint8 *p = sb_state.cmd_params;
sb_state.dsp_cmds++;

if ((cmd >= 0xB0u && cmd <= 0xBFu) || (cmd >= 0xC0u && cmd <= 0xCFu)) {
    uint32 len = ((uint32) p[1] | ((uint32) p[2] << 8)) + 1u;
    sb_state.dma_16bit      = (cmd < 0xC0u);
    sb_state.dma_input      = (cmd & 0x08u) != 0;
    sb_state.dma_auto       = (cmd & 0x04u) != 0;
    sb_state.dma_exit_auto  = FALSE;
    sb_state.dma_stereo     = (p[0] & 0x20u) != 0;
    sb_state.dma_signed     = (p[0] & 0x10u) != 0;
    sb_state.block_samples  = len;
    sb_state.dma_rem        = len;
    sb_state.dma_active     = TRUE;
    sb_state.dma_paused     = FALSE;
    sb_state.silence_active = FALSE;
    sb_state.last_poll_ms   = sim_os_msec ();
    sb_state.frac_accum     = 0;
    sb16_wake_audio ();
    sim_activate (&sb_unit, SB16_POLL_INTERVAL);
    return;
    }

switch (cmd) {
    case 0x10u: {
        int16 s = (int16) (((int32) p[0] - 128) << 8);
        int16 pair[2] = { s, s };
        sb16_emit_stereo (pair, 1u);
        break;
        }
    case 0x14u:
    case 0x24u:
        sb_state.dma_16bit      = FALSE;
        sb_state.dma_input      = (cmd == 0x24u);
        sb_state.dma_auto       = FALSE;
        sb_state.dma_exit_auto  = FALSE;
        sb_state.dma_stereo     = FALSE;
        sb_state.dma_signed     = FALSE;
        sb_state.block_samples  = ((uint32) p[0] | ((uint32) p[1] << 8)) + 1u;
        sb_state.dma_rem        = sb_state.block_samples;
        sb_state.dma_active     = TRUE;
        sb_state.dma_paused     = FALSE;
        sb_state.silence_active = FALSE;
        sb_state.last_poll_ms   = sim_os_msec ();
        sb_state.frac_accum     = 0;
        sb16_wake_audio ();
        sim_activate (&sb_unit, SB16_POLL_INTERVAL);
        break;
    case 0x1Cu:
    case 0x90u:
    case 0x91u:
        sb_state.dma_16bit      = FALSE;
        sb_state.dma_input      = FALSE;
        sb_state.dma_auto       = (cmd != 0x91u);
        sb_state.dma_exit_auto  = FALSE;
        sb_state.dma_stereo     = FALSE;
        sb_state.dma_signed     = FALSE;
        sb_state.dma_rem        = sb_state.block_samples ? sb_state.block_samples : 1024u;
        sb_state.dma_active     = TRUE;
        sb_state.dma_paused     = FALSE;
        sb_state.silence_active = FALSE;
        sb_state.last_poll_ms   = sim_os_msec ();
        sb_state.frac_accum     = 0;
        sb16_wake_audio ();
        sim_activate (&sb_unit, SB16_POLL_INTERVAL);
        break;
    case 0x40u: {
        uint32 d = 256u - (uint32) p[0];
        uint32 r = d ? (1000000u / d) : 44100u;
        if (r < 4000u) r = 4000u;
        if (r > 48000u) r = 48000u;
        sb_state.sample_rate = r;
        break;
        }
    case 0x41u:
    case 0x42u: {
        uint32 r = ((uint32) p[0] << 8) | (uint32) p[1];
        if (r < 4000u) r = 4000u;
        if (r > 48000u) r = 48000u;
        sb_state.sample_rate = r;
        break;
        }
    case 0x48u:
        sb_state.block_samples = ((uint32) p[0] | ((uint32) p[1] << 8)) + 1u;
        break;
    case 0x80u:
        sb_state.dma_16bit      = FALSE;
        sb_state.dma_auto       = FALSE;
        sb_state.dma_active     = TRUE;
        sb_state.dma_paused     = FALSE;
        sb_state.silence_active = TRUE;
        sb_state.dma_rem        = ((uint32) p[0] | ((uint32) p[1] << 8)) + 1u;
        sb_state.last_poll_ms   = sim_os_msec ();
        sb_state.frac_accum     = 0;
        sim_activate (&sb_unit, SB16_POLL_INTERVAL);
        break;
    case 0xD0u: case 0xD5u: sb_state.dma_paused = TRUE; break;
    case 0xD4u: case 0xD6u:
        sb_state.dma_paused = FALSE;
        sb_state.last_poll_ms = sim_os_msec ();
        sb16_wake_audio ();
        sim_activate (&sb_unit, SB16_POLL_INTERVAL);
        break;
    case 0xD9u: case 0xDAu:
        sb_state.dma_exit_auto = TRUE;
        sb_state.dma_auto = FALSE;
        break;
    case 0xD1u: sb_state.speaker_on = TRUE; break;
    case 0xD3u: sb_state.speaker_on = FALSE; break;
    case 0xD8u: sb16_fifo_push (sb_state.speaker_on ? 0xFFu : 0x00u); break;
    case 0xE0u: sb16_fifo_push ((uint8) (~p[0])); break;
    case 0xE1u:                                         /* DSP Version 4.05 (SB16) */
        sb16_fifo_push (0x04u);
        sb16_fifo_push (0x05u);
        break;
    case 0xE2u: {
        static const uint8 e2_tbl[2][4] = {
            { 0x96u, 0xA5u, 0x69u, 0x5Au },
            { 0x69u, 0x5Au, 0x96u, 0xA5u }
            };
        sb_state.e2_val = (uint8) (sb_state.e2_val +
            (p[0] ^ e2_tbl[sb_state.e2_cnt & 1u][(sb_state.e2_cnt >> 1) & 3u]));
        sb_state.e2_cnt++;
        dma8237_write_ch (sb16_dma8_ch (), &sb_state.e2_val, 1u);
        break;
        }
    case 0xE3u: {
        static const char cstr[] = "COPYRIGHT (C) CREATIVE TECHNOLOGY LTD, 1992.";
        size_t i;
        for (i = 0; i <= sizeof (cstr) - 1u; i++)
            sb16_fifo_push ((uint8) cstr[i]);
        break;
        }
    case 0xE4u: sb_state.test_reg = p[0]; break;
    case 0xE8u: sb16_fifo_push (sb_state.test_reg); break;
    case 0xF2u: sb16_raise_irq (0x01u); break;
    case 0xF3u: sb16_raise_irq (0x02u); break;
    case 0x08u: case 0x0Fu: case 0xF9u: sb16_fifo_push (0xFFu); break;
    case 0xFBu: case 0xFCu: case 0xFDu: sb16_fifo_push (0x00u); break;
    default: break;
    }
}

static t_stat sb_svc (UNIT *uptr)
{
uint32 now, dt_ms, rate, spf, bps, bpf, want_frames, vol_l, vol_r, step;
int ch;
uint8 raw[1024];
int16 out_pcm[2048 * 2];
uint32 out_cnt = 0u;
(void) uptr;

if (!sb_state.dma_active || sb_state.dma_paused) {
#if ALPHA_HAS_SDL_AUDIO
    if (alpha_periph_sleep_enabled () && sb_state.sdl_dev != 0 && !sb_state.sdl_paused) {
        if (SDL_GetQueuedAudioSize (sb_state.sdl_dev) == 0u) {
            uint32 tnow = sim_os_msec ();
            if (sb_state.sdl_idle_since_ms == 0u)
                sb_state.sdl_idle_since_ms = tnow;
            if ((uint32) (tnow - sb_state.sdl_idle_since_ms) >= ALPHA_SLEEP_AUDIO_PAUSE_MS) {
                SDL_PauseAudioDevice (sb_state.sdl_dev, 1);
                sb_state.sdl_paused = TRUE;
                ALPHA_SLEEP_TRACE ("SB16 idle -> paused");
                return SCPE_OK;
                }
            }
        else {
            sb_state.sdl_idle_since_ms = 0u;
            }
        sim_activate_after (&sb_unit, ALPHA_SLEEP_AUDIO_CHECK_US);
        }
#endif
    return SCPE_OK;
    }

now = sim_os_msec ();
dt_ms = now - sb_state.last_poll_ms;
if (dt_ms == 0u) {
    sim_activate (&sb_unit, SB16_POLL_INTERVAL);
    return SCPE_OK;
    }
sb_state.last_poll_ms = now;
if (dt_ms > 40u)
    dt_ms = 40u;

rate = sb_state.sample_rate ? sb_state.sample_rate : 22050u;
spf  = sb_state.dma_stereo ? 2u : 1u;
bps  = sb_state.dma_16bit  ? 2u : 1u;
bpf  = spf * bps;

sb_state.frac_accum += rate * dt_ms;
want_frames = sb_state.frac_accum / 1000u;
sb_state.frac_accum %= 1000u;
if (want_frames == 0u) {
    sim_activate (&sb_unit, SB16_POLL_INTERVAL);
    return SCPE_OK;
    }
if (want_frames > 2048u)
    want_frames = 2048u;

vol_l = ((((uint32) (sb_state.mixer[0x30] >> 3) + 1u) *
          ((uint32) (sb_state.mixer[0x32] >> 3) + 1u)) >> 2);
vol_r = ((((uint32) (sb_state.mixer[0x31] >> 3) + 1u) *
          ((uint32) (sb_state.mixer[0x33] >> 3) + 1u)) >> 2);
if (vol_l > 256u) vol_l = 256u;
if (vol_r > 256u) vol_r = 256u;

ch = sb_state.dma_16bit ? sb16_dma16_ch () : sb16_dma8_ch ();
step = (uint32) (((t_uint64) rate << 16) / SB16_OUT_RATE);
if (step == 0u) step = 1u;

while (want_frames > 0u && sb_state.dma_active && !sb_state.dma_paused) {
    uint32 rem_frames = (sb_state.dma_rem + spf - 1u) / spf;
    uint32 chunk = want_frames;
    uint32 max_chunk = sizeof (raw) / bpf;
    uint32 nbytes, consumed;
    if (chunk > rem_frames) chunk = rem_frames;
    if (chunk > max_chunk) chunk = max_chunk;
    if (chunk == 0u) break;

    nbytes = chunk * bpf;
    if (sb_state.silence_active) {
        memset (raw, sb_state.dma_signed ? 0x00 : 0x80, nbytes);
        }
    else if (sb_state.dma_input) {
        memset (raw, sb_state.dma_signed ? 0x00 : 0x80, nbytes);
        dma8237_write_ch (ch, raw, nbytes);
        }
    else {
        t_bool tc = FALSE;
        uint32 got;
        if (!dma8237_ch_enabled (ch))
            break;
        got = dma8237_read_ch (ch, raw, nbytes, &tc);
        if (got < nbytes)
            memset (raw + got, sb_state.dma_signed ? 0x00 : 0x80, nbytes - got);
        }

    if (!sb_state.dma_input) {
        uint32 i;
        for (i = 0; i < chunk; i++) {
            int32 sl = 0, sr = 0;
            const uint8 *p = raw + i * bpf;
            if (sb_state.dma_16bit) {
                uint16 ul = (uint16) p[0] | ((uint16) p[1] << 8);
                sl = sb_state.dma_signed ? (int16) ul : (int32) ul - 32768;
                if (sb_state.dma_stereo) {
                    uint16 ur = (uint16) p[2] | ((uint16) p[3] << 8);
                    sr = sb_state.dma_signed ? (int16) ur : (int32) ur - 32768;
                    }
                else sr = sl;
                }
            else {
                sl = sb_state.dma_signed ? ((int32) (int8) p[0] << 8)
                                         : (((int32) p[0] - 128) << 8);
                if (sb_state.dma_stereo)
                    sr = sb_state.dma_signed ? ((int32) (int8) p[1] << 8)
                                             : (((int32) p[1] - 128) << 8);
                else sr = sl;
                }
            sl = (sl * (int32) vol_l) >> 8;
            sr = (sr * (int32) vol_r) >> 8;
            if (sl > 32767) sl = 32767; else if (sl < -32768) sl = -32768;
            if (sr > 32767) sr = 32767; else if (sr < -32768) sr = -32768;

            while (sb_state.resamp_phase < 0x10000u) {
                uint32 f = sb_state.resamp_phase;
                int32 ol = ((int32) sb_state.prev_l * (int32) (0x10000u - f) + sl * (int32) f) >> 16;
                int32 or_ = ((int32) sb_state.prev_r * (int32) (0x10000u - f) + sr * (int32) f) >> 16;
                out_pcm[out_cnt * 2u + 0u] = (int16) ol;
                out_pcm[out_cnt * 2u + 1u] = (int16) or_;
                out_cnt++;
                if (out_cnt >= 2048u) {
                    sb16_emit_stereo (out_pcm, out_cnt);
                    out_cnt = 0u;
                    }
                sb_state.resamp_phase += step;
                }
            sb_state.resamp_phase -= 0x10000u;
            sb_state.prev_l = (int16) sl;
            sb_state.prev_r = (int16) sr;
            }
        }

    consumed = chunk * spf;
    if (consumed >= sb_state.dma_rem) {
        sb_state.dma_rem = 0u;
        sb16_raise_irq (sb_state.dma_16bit ? 0x02u : 0x01u);
        if (sb_state.dma_auto && !sb_state.dma_exit_auto)
            sb_state.dma_rem = sb_state.block_samples ? sb_state.block_samples : 1024u;
        else {
            sb_state.dma_active = FALSE;
            sb_state.silence_active = FALSE;
            }
        }
    else {
        sb_state.dma_rem -= consumed;
        }
    want_frames -= chunk;
    }

if (out_cnt > 0u)
    sb16_emit_stereo (out_pcm, out_cnt);
if (sb_state.dma_active && !sb_state.dma_paused)
    sim_activate (&sb_unit, SB16_POLL_INTERVAL);
#if ALPHA_HAS_SDL_AUDIO
else if (alpha_periph_sleep_enabled () && sb_state.sdl_dev != 0 && !sb_state.sdl_paused) {
    sb_state.sdl_idle_since_ms = (SDL_GetQueuedAudioSize (sb_state.sdl_dev) == 0u) ? sim_os_msec () : 0u;
    sim_activate_after (&sb_unit, ALPHA_SLEEP_AUDIO_CHECK_US);
    }
#endif
return SCPE_OK;
}

static t_stat sb_attach (UNIT *uptr, CONST char *cptr)
{
FILE *fp;
if (!cptr || !*cptr)
    return SCPE_ARG;
if (sb_state.wav_fp) {
    sb16_wav_write_header (sb_state.wav_fp, sb_state.wav_data_bytes);
    fclose (sb_state.wav_fp);
    sb_state.wav_fp = NULL;
    sb_state.wav_data_bytes = 0u;
    }
fp = fopen (cptr, "wb");
if (!fp)
    return SCPE_OPENERR;
sb_state.wav_data_bytes = 0u;
sb16_wav_write_header (fp, 0u);
sb_state.wav_fp = fp;
uptr->filename = (char *) calloc (1, strlen (cptr) + 1u);
if (uptr->filename)
    strcpy (uptr->filename, cptr);
uptr->flags |= UNIT_ATT;
return SCPE_OK;
}

static t_stat sb_detach (UNIT *uptr)
{
if (sb_state.wav_fp) {
    sb16_wav_write_header (sb_state.wav_fp, sb_state.wav_data_bytes);
    fclose (sb_state.wav_fp);
    sb_state.wav_fp = NULL;
    }
if (uptr->filename) {
    free (uptr->filename);
    uptr->filename = NULL;
    }
uptr->flags &= ~UNIT_ATT;
return SCPE_OK;
}

static t_stat sb_set_audio (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr;
(void) cptr;
(void) desc;
sb_state.audio_enabled = (val != 0);
#if ALPHA_HAS_SDL_AUDIO
if (!sb_state.audio_enabled)
    sb16_sdl_close ();
#endif
return SCPE_OK;
}

static t_stat sb_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr;
(void) val;
(void) desc;
fprintf (st, "Sound Blaster 16 (DSP 4.05) | IO=0x220 IRQ=%u DMA8=%d DMA16=%d | audio=%s | active=%s (%uHz %ubit %s) | cmds=%u irqs=%u frames=%u nonsilent=%u wav=%uB\n",
         sb16_irq_num (), sb16_dma8_ch (), sb16_dma16_ch (),
         sb_state.audio_enabled ? (ALPHA_HAS_SDL_AUDIO ? "SDL2" : "NO-SDL") : "OFF",
         sb_state.dma_active ? "PLAY" : "IDLE",
         sb_state.sample_rate, sb_state.dma_16bit ? 16u : 8u,
         sb_state.dma_stereo ? "stereo" : "mono",
         sb_state.dsp_cmds, sb_state.irqs_raised, sb_state.total_frames,
         sb_state.nonsilent_frames, sb_state.wav_data_bytes);
return SCPE_OK;
}

static const char *sb_description (DEVICE *dptr)
{
(void) dptr;
return "Creative Sound Blaster 16 / ESS1888 (DSP 4.05, ISA 0x220-0x22F, AdLib 0x388, IRQ 5, DMA 1/5)";
}

static MTAB sb_mod[] = {
    { MTAB_XTD|MTAB_VDV, 1, NULL, "AUDIO",   &sb_set_audio, NULL, NULL, "Enable SDL2 audio output" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOAUDIO", &sb_set_audio, NULL, NULL, "Disable SDL2 audio output" },
    { MTAB_XTD|MTAB_VDV, 0, "STATE", NULL,   NULL, &sb_show_state, NULL, "Show Sound Blaster 16 status" },
    { MTAB_XTD|MTAB_VDV, 0, "ISA 0x220-0x22F, AdLib 0x388, IRQ 5, DMA 1/5", NULL,
      NULL, NULL, NULL, "Display audio I/O ports, IRQ and DMA" },
    { 0 }
    };

DEVICE sb_dev = {
    "SB", &sb_unit, NULL, sb_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &sb_reset,
    NULL, &sb_attach, &sb_detach,
    NULL, DEV_DISABLE, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &sb_description
    };

uint32 sb_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
*hit = FALSE;
(void) lnt;
if ((sb_dev.flags & DEV_DIS) || (sb_unit.flags & UNIT_DIS))
    return 0xFFFFFFFFu;
if ((p >= 0x388u && p <= 0x38Bu) || (p >= 0x220u && p <= 0x223u) ||
    p == 0x228u || p == 0x229u) {
    *hit = TRUE;
    return ((p & 1u) == 0u) ? sb_state.opl_status : 0xFFu;
    }
if (p < 0x220u || p > 0x22Fu)
    return 0xFFFFFFFFu;
*hit = TRUE;
switch (p) {
    case 0x224u: return sb_state.mixer_idx;
    case 0x225u:
        return (sb_state.mixer_idx == 0x82u) ? (0x20u | (sb_state.irq_stat & 0x07u))
                                             : sb_state.mixer[sb_state.mixer_idx];
    case 0x22Au: return sb16_fifo_pop ();
    case 0x22Cu: return 0x7Fu;
    case 0x22Eu:
        if (sb_state.irq_stat & 0x01u) {
            sb_state.irq_stat &= (uint8) ~0x01u;
            sb16_update_irq ();
            }
        return sb16_fifo_has () ? 0xAAu : 0x2Au;
    case 0x22Fu:
        if (sb_state.irq_stat & 0x02u) {
            sb_state.irq_stat &= (uint8) ~0x02u;
            sb16_update_irq ();
            }
        return 0xFFu;
    default:
        return 0xFFu;
    }
}

void sb_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
uint8 b = (uint8) (val & 0xFFu);
*hit = FALSE;
(void) lnt;
if ((sb_dev.flags & DEV_DIS) || (sb_unit.flags & UNIT_DIS))
    return;
if ((p >= 0x388u && p <= 0x38Bu) || (p >= 0x220u && p <= 0x223u) ||
    p == 0x228u || p == 0x229u) {
    *hit = TRUE;
    if ((p & 1u) == 0u) sb_state.opl_idx = b;
    else {
        sb_state.opl_regs[sb_state.opl_idx] = b;
        if (sb_state.opl_idx == 0x04u) {
            if (b & 0x80u) sb_state.opl_status = 0x00u;
            else {
                if ((b & 0x01u) && !(b & 0x40u)) sb_state.opl_status |= 0xC0u;
                if ((b & 0x02u) && !(b & 0x20u)) sb_state.opl_status |= 0xA0u;
                }
            }
        }
    return;
    }
if (p < 0x220u || p > 0x22Fu)
    return;
*hit = TRUE;
switch (p) {
    case 0x224u: sb_state.mixer_idx = b; break;
    case 0x225u:
        if (sb_state.mixer_idx == 0x00u) sb16_mixer_reset ();
        else if (sb_state.mixer_idx == 0x80u) {
            sb_state.mixer[0x80] = b & 0x0Fu;
            sb16_update_irq ();
            }
        else if (sb_state.mixer_idx == 0x81u) sb_state.mixer[0x81] = b & 0xEBu;
        else if (sb_state.mixer_idx != 0x82u) {
            sb_state.mixer[sb_state.mixer_idx] = b;
            if (sb_state.mixer_idx == 0x22u) {
                sb_state.mixer[0x30] = (uint8) ((b & 0xF0u) | 0x08u);
                sb_state.mixer[0x31] = (uint8) (((b & 0x0Fu) << 4) | 0x08u);
                }
            else if (sb_state.mixer_idx == 0x04u) {
                sb_state.mixer[0x32] = (uint8) ((b & 0xF0u) | 0x08u);
                sb_state.mixer[0x33] = (uint8) (((b & 0x0Fu) << 4) | 0x08u);
                }
            }
        break;
    case 0x226u:
        if (b & 0x01u) {
            sb_state.reset_reg = 1u;
            sb16_dsp_reset ();
            }
        else if (sb_state.reset_reg) {
            sb_state.reset_reg = 0u;
            sb16_dsp_reset ();
            sb16_fifo_push (0xAAu);
            }
        break;
    case 0x22Cu:
        if (sb_state.cmd_need == 0u) {
            sb_state.cmd = b;
            sb_state.cmd_need = sb16_cmd_param_count (b);
            sb_state.cmd_got = 0u;
            if (sb_state.cmd_need == 0u)
                sb16_exec_cmd (b);
            }
        else {
            sb_state.cmd_params[sb_state.cmd_got++] = b;
            if (sb_state.cmd_got >= sb_state.cmd_need) {
                sb_state.cmd_need = 0u;
                sb16_exec_cmd (sb_state.cmd);
                }
            }
        break;
    default: break;
    }
}

/* ======================================================================
   5. i8042 PS/2 Keyboard & Mouse (0x60/0x64, IRQ 1 / IRQ 12)
   ====================================================================== */

#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#include "alpha_macos_menu.h"
#include "alpha_smp.h"
#include <stdatomic.h>
#endif

#define KBD_Q_SIZE 256u
#define KBD_Q_MASK 255u

static struct {
    uint8 obuf[KBD_Q_SIZE];
    uint8 obuf_head;
    uint8 obuf_tail;
    uint8 obuf_aux[KBD_Q_SIZE];
    uint8 cmd;
    uint8 ccb;
    t_bool expect_param;
    t_bool aux_reporting;
    t_bool aux_expect_arg;
    t_bool kbd_expect_arg;
    uint8 aux_rate;
    uint8 aux_res;
    uint8 aux_last_cmd;
    uint8 kbd_scancode_set;
    uint8 kbd_last_cmd;
    t_bool prev_b1, prev_b2, prev_b3;
    } kbd8042;

static UNIT kbd_unit = { UDATA (NULL, UNIT_DISABLE, 0) };

static void kbd_update_irq (void)
{
if (kbd8042.obuf_head == kbd8042.obuf_tail) {
    isa_set_irq_ext (1u, FALSE);
    isa_set_irq_ext (12u, FALSE);
    }
else if (kbd8042.obuf_aux[kbd8042.obuf_head]) {
    isa_set_irq_ext (1u, FALSE);
    isa_set_irq_ext (12u, (kbd8042.ccb & 0x02u) != 0u);
    }
else {
    isa_set_irq_ext (12u, FALSE);
    isa_set_irq_ext (1u, (kbd8042.ccb & 0x01u) != 0u);
    }
}

static uint32 kbd_q_free (void)
{
uint32 used = (kbd8042.obuf_tail - kbd8042.obuf_head) & KBD_Q_MASK;
return (KBD_Q_SIZE - 1u) - used;
}

static void kbd_push (uint8 b, t_bool aux)
{
uint8 next = (kbd8042.obuf_tail + 1u) & KBD_Q_MASK;
if (next != kbd8042.obuf_head) {
    kbd8042.obuf[kbd8042.obuf_tail] = b;
    kbd8042.obuf_aux[kbd8042.obuf_tail] = aux? 1u: 0u;
    kbd8042.obuf_tail = next;
    kbd_update_irq ();
    }
}

/* Push a 3-byte PS/2 mouse packet atomically so FIFO saturation never splits a
   packet and desynchronizes button/delta framing on fast host mouse motion. */
static void kbd_push_mouse3 (uint8 b0, uint8 dx, uint8 dy)
{
if (kbd_q_free () < 3u)
    return;
kbd_push (b0, TRUE);
kbd_push (dx, TRUE);
kbd_push (dy, TRUE);
}

static t_stat kbd_reset (DEVICE *dptr)
{
(void) dptr;
memset (&kbd8042, 0, sizeof (kbd8042));
kbd8042.ccb = 0x45u;
kbd8042.aux_rate = 100u;
kbd8042.aux_res = 2u;
kbd8042.kbd_scancode_set = 2u;
isa_set_irq_ext (1u, FALSE);
isa_set_irq_ext (12u, FALSE);
return SCPE_OK;
}

static t_bool kbd_is_enabled (void);

static const char *kbd_description (DEVICE *dptr)
{
(void) dptr;
return "Intel 8042 PS/2 keyboard & auxiliary mouse controller (ISA 0x60/0x64, IRQ 1 & IRQ 12)";
}

static t_stat kbd_set_testmouse (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) val; (void) cptr; (void) desc;
kbd_push (0x28u, TRUE);
kbd_push (0x28u, TRUE);
kbd_push (0xECu, TRUE);
return SCPE_OK;
}

/* Inject a PS/2 Set-1 scancode make+break sequence (hex, e.g. 1C=Enter, E050=Down)
 * for headless automated testing of i8042 keyboard guests (Windows NT, BSD, Linux). */
static t_stat kbd_set_scan (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_value sc;
t_stat r;
(void) uptr; (void) val; (void) desc;
if (!cptr || !*cptr)
    return SCPE_ARG;
sc = get_uint (cptr, 16, 0xFFFFu, &r);
if (r != SCPE_OK)
    return r;
if (sc > 0xFFu) {
    uint8 pfx = (uint8) ((sc >> 8) & 0xFFu);
    uint8 code = (uint8) (sc & 0x7Fu);
    kbd_push (pfx, FALSE);
    kbd_push (code, FALSE);
    kbd_push (pfx, FALSE);
    kbd_push ((uint8) (code | 0x80u), FALSE);
    }
else {
    uint8 code = (uint8) (sc & 0x7Fu);
    kbd_push (code, FALSE);
    kbd_push ((uint8) (code | 0x80u), FALSE);
    }
return SCPE_OK;
}

/* Inject a single raw PS/2 Set-1 scancode byte (hex, e.g. 2A=LShift down, AA=up)
 * for modifier chords (Shift, Alt+key, Ctrl+Alt+Del) in headless automated tests. */
static t_stat kbd_set_raw (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_value sc;
t_stat r;
(void) uptr; (void) val; (void) desc;
if (!cptr || !*cptr)
    return SCPE_ARG;
sc = get_uint (cptr, 16, 0xFFu, &r);
if (r != SCPE_OK)
    return r;
kbd_push ((uint8) sc, FALSE);
return SCPE_OK;
}

/* Inject a 3-byte PS/2 mouse packet: SET KBD MOUSE=dx,dy,btn (PS/2 dy: +up, -down). */
static t_stat kbd_set_mouse (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
int dx = 0, dy = 0, btn = 0;
uint8 hdr;
(void) uptr; (void) val; (void) desc;
if (!cptr || sscanf (cptr, "%d,%d,%d", &dx, &dy, &btn) < 2)
    return SCPE_ARG;
if (dx < -127) dx = -127;
if (dx > 127) dx = 127;
if (dy < -127) dy = -127;
if (dy > 127) dy = 127;
hdr = (uint8) (0x08u | (btn & 0x07u) | ((dx < 0)? 0x10u: 0u) | ((dy < 0)? 0x20u: 0u));
kbd_push_mouse3 (hdr, (uint8) (dx & 0xFF), (uint8) (dy & 0xFF));
return SCPE_OK;
}

static REG kbd_reg[] = {
    { HRDATA (CCB, kbd8042.ccb, 8) },
    { FLDATA (AUX_REP, kbd8042.aux_reporting, 0) },
    { DRDATA (HEAD, kbd8042.obuf_head, 8) },
    { DRDATA (TAIL, kbd8042.obuf_tail, 8) },
    { HRDATA (CMD, kbd8042.cmd, 8) },
    { NULL }
    };

static MTAB kbd_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "Intel 8042 PS/2 Keyboard & Mouse", NULL,
      NULL, NULL, NULL, "Display keyboard controller model" },
    { MTAB_XTD|MTAB_VDV, 0, "ISA 0x60/0x64, IRQ 1/12", NULL,
      NULL, NULL, NULL, "Display keyboard controller ports and IRQs" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "TESTMOUSE",
      &kbd_set_testmouse, NULL, NULL, "Inject a synthetic PS/2 mouse packet" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "SCAN",
      &kbd_set_scan, NULL, NULL, "Inject a PS/2 Set-1 scancode make+break (hex)" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "RAW",
      &kbd_set_raw, NULL, NULL, "Inject a single raw PS/2 Set-1 scancode byte (hex)" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "MOUSE",
      &kbd_set_mouse, NULL, NULL, "Inject a PS/2 mouse packet (dx,dy,btn)" },
    { 0 }
    };

#define KBD_DBG_IO 0x0001u

static DEBTAB kbd_deb[] = {
    { "IO", KBD_DBG_IO, "i8042 port 0x60/0x64 reads, writes, and aux packets" },
    { NULL, 0 }
    };

DEVICE kbd_dev = {
    "KBD", &kbd_unit, kbd_reg, kbd_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &kbd_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DEBUG,            /* Disabled by default (enabled with VGA or SET KBD ENABLE) */
    0, kbd_deb, NULL, NULL, NULL, NULL, NULL, &kbd_description
    };

uint32 kbd_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
*hit = FALSE;
(void) lnt;
if (!kbd_is_enabled () || (p != 0x60u && p != 0x64u))
    return 0xFFFFFFFFu;
*hit = TRUE;
if (p == 0x64u) {
    uint8 st = 0x10u;                                   /* Keyboard unlocked */
    if (kbd8042.obuf_head != kbd8042.obuf_tail) {
        st |= 0x01u;
        if (kbd8042.obuf_aux[kbd8042.obuf_head]) st |= 0x20u;
        }
    sim_debug (KBD_DBG_IO, &kbd_dev, "RD 0x64 -> 0x%02X\n", st);
    return st;
    }
if (kbd8042.obuf_head != kbd8042.obuf_tail) {
    uint8 v = kbd8042.obuf[kbd8042.obuf_head];
    uint8 a = kbd8042.obuf_aux[kbd8042.obuf_head];
    kbd8042.obuf_head = (kbd8042.obuf_head + 1u) & KBD_Q_MASK;
    kbd_update_irq ();
    sim_debug (KBD_DBG_IO, &kbd_dev, "RD 0x60 -> 0x%02X (aux=%u)\n", v, a);
    return v;
    }
sim_debug (KBD_DBG_IO, &kbd_dev, "RD 0x60 -> 0x00 (empty)\n");
return 0x00u;
}

void kbd_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
uint8 b = (uint8) (val & 0xFFu);
*hit = FALSE;
(void) lnt;
if (!kbd_is_enabled () || (p != 0x60u && p != 0x64u))
    return;
*hit = TRUE;
sim_debug (KBD_DBG_IO, &kbd_dev, "WR 0x%02X <- 0x%02X (cmd=0x%02X exp=%d aux_exp=%d)\n",
           p, b, kbd8042.cmd, kbd8042.expect_param, kbd8042.aux_expect_arg);
if (p == 0x64u) {
    kbd8042.cmd = b;
    kbd8042.expect_param = FALSE;
    switch (b) {
        case 0x20u: kbd_push (kbd8042.ccb, FALSE); break;
        case 0x60u: kbd8042.expect_param = TRUE; break;
        case 0xAAu: kbd_push (0x55u, FALSE); break;      /* Self-test OK */
        case 0xABu: kbd_push (0x00u, FALSE); break;      /* Kbd test OK */
        case 0xA9u: kbd_push (0x00u, FALSE); break;      /* Aux test OK */
        case 0xA7u: kbd8042.ccb |= 0x20u; break;        /* Disable AUX */
        case 0xA8u: kbd8042.ccb &= ~0x20u; break;       /* Enable AUX */
        case 0xADu: kbd8042.ccb |= 0x10u; break;        /* Disable KBD */
        case 0xAEu: kbd8042.ccb &= ~0x10u; break;       /* Enable KBD */
        case 0xD2u:                                     /* Write KBD obuf */
        case 0xD3u:                                     /* Write AUX obuf */
        case 0xD4u: kbd8042.expect_param = TRUE; break;  /* Write aux */
        default: break;
        }
    return;
    }
if (kbd8042.expect_param) {
    kbd8042.expect_param = FALSE;
    if (kbd8042.cmd == 0x60u) {
        kbd8042.ccb = b;
        kbd_update_irq ();
        }
    else if (kbd8042.cmd == 0xD2u) {
        kbd_push (b, FALSE);
        }
    else if (kbd8042.cmd == 0xD3u) {
        kbd_push (b, TRUE);
        }
    else if (kbd8042.cmd == 0xD4u) {
        if (kbd8042.aux_expect_arg) {
            kbd8042.aux_expect_arg = FALSE;
            if (kbd8042.aux_last_cmd == 0xF3u) kbd8042.aux_rate = b;
            else if (kbd8042.aux_last_cmd == 0xE8u) kbd8042.aux_res = b;
            kbd_push (0xFAu, TRUE);
            }
        else if (b == 0xFFu) {
            kbd8042.aux_reporting = FALSE;
            kbd_push (0xFAu, TRUE); kbd_push (0xAAu, TRUE); kbd_push (0x00u, TRUE);
            }
        else if (b == 0xF2u) { kbd_push (0xFAu, TRUE); kbd_push (0x00u, TRUE); }
        else if (b == 0xF4u) { kbd8042.aux_reporting = TRUE;  kbd_push (0xFAu, TRUE); }
        else if (b == 0xF5u) { kbd8042.aux_reporting = FALSE; kbd_push (0xFAu, TRUE); }
        else if (b == 0xF6u) {
            kbd8042.aux_reporting = FALSE; kbd8042.aux_rate = 100u; kbd8042.aux_res = 2u;
            kbd_push (0xFAu, TRUE);
            }
        else if (b == 0xE9u) {
            kbd_push (0xFAu, TRUE);
            kbd_push (kbd8042.aux_reporting? 0x20u: 0x00u, TRUE);
            kbd_push (kbd8042.aux_res, TRUE);
            kbd_push (kbd8042.aux_rate, TRUE);
            }
        else if (b == 0xF3u || b == 0xE8u) {
            kbd8042.aux_expect_arg = TRUE;
            kbd8042.aux_last_cmd = b;
            kbd_push (0xFAu, TRUE);
            }
        else if (b == 0xEBu) {
            kbd_push (0xFAu, TRUE);
            kbd_push (0x08u, TRUE); kbd_push (0x00u, TRUE); kbd_push (0x00u, TRUE);
            }
        else kbd_push (0xFAu, TRUE);
        }
    return;
    }
if (kbd8042.kbd_expect_arg) {
    kbd8042.kbd_expect_arg = FALSE;
    if (kbd8042.kbd_last_cmd == 0xF0u) {
        if (b == 0x00u) {
            kbd_push (0xFAu, FALSE);
            kbd_push (kbd8042.kbd_scancode_set, FALSE);
            }
        else if (b >= 1u && b <= 3u) {
            kbd8042.kbd_scancode_set = b;
            kbd_push (0xFAu, FALSE);
            }
        else
            kbd_push (0xFAu, FALSE);
        }
    else
        kbd_push (0xFAu, FALSE);
    return;
    }
if (b == 0xFFu) { kbd8042.kbd_scancode_set = 2u; kbd_push (0xFAu, FALSE); kbd_push (0xAAu, FALSE); }
else if (b == 0xF6u) { kbd8042.kbd_scancode_set = 2u; kbd_push (0xFAu, FALSE); }
else if (b == 0xF2u) { kbd_push (0xFAu, FALSE); kbd_push (0xABu, FALSE); kbd_push (0x83u, FALSE); }
else if (b == 0xABu) { kbd_push (0xFEu, FALSE); }       /* Not a DEC LK411; tell OpenVMS to probe PS/2 0xF2 */
else if (b == 0xEEu) { kbd_push (0xEEu, FALSE); }
else if (b == 0xEDu || b == 0xF0u || b == 0xF3u || b == 0xFBu || b == 0xFCu || b == 0xFDu) {
    kbd8042.kbd_expect_arg = TRUE;
    kbd8042.kbd_last_cmd = b;
    kbd_push (0xFAu, FALSE);
    }
else kbd_push (0xFAu, FALSE);
}

/* SRM Console Callback (CCB) accessors for OpenVMS SYS$OPDRIVER OPA2: (aux=FALSE)
   and OPA3: (aux=TRUE), which drive PS/2 keyboard & mouse via CCB_GETC/PUTS/SET_TERM_INT. */
void kbd_ccb_set_int (t_bool aux, t_bool rx_en)
{
if (aux) {
    if (rx_en) { kbd8042.ccb |= 0x02u; kbd8042.ccb &= (uint8) ~0x20u; }
    else         kbd8042.ccb &= (uint8) ~0x02u;
    }
else {
    if (rx_en) {
        /* SRM OPA2: delivers raw PS/2 scancodes (Set 2/3, no i8042 Set-1 XLAT). */
        kbd8042.ccb |= 0x01u;
        kbd8042.ccb &= (uint8) ~(0x10u | 0x40u);
        }
    else
        kbd8042.ccb &= (uint8) ~0x01u;
    }
sim_debug (KBD_DBG_IO, &kbd_dev, "CCB SET_INT aux=%u rx=%u ccb=0x%02X\n",
           aux ? 1u : 0u, rx_en ? 1u : 0u, kbd8042.ccb);
kbd_update_irq ();
}

void kbd_ccb_putc (t_bool aux, uint8 b)
{
t_bool hit = FALSE;
if (!kbd_is_enabled ())
    return;
if (aux)
    kbd_io_wr (0x64u, 0xD4u, L_BYTE, &hit);
kbd_io_wr (0x60u, b, L_BYTE, &hit);
}

t_bool kbd_ccb_getc (t_bool aux, uint8 *out, t_bool *more)
{
uint8 idx, next;
uint8 want = aux ? 1u : 0u;
*more = FALSE;
if (!kbd_is_enabled () || kbd8042.obuf_head == kbd8042.obuf_tail)
    return FALSE;
for (idx = kbd8042.obuf_head; idx != kbd8042.obuf_tail; idx = (uint8) ((idx + 1u) & KBD_Q_MASK)) {
    if (kbd8042.obuf_aux[idx] == want) {
        *out = kbd8042.obuf[idx];
        while (idx != kbd8042.obuf_head) {
            uint8 prev = (uint8) ((idx - 1u) & KBD_Q_MASK);
            kbd8042.obuf[idx] = kbd8042.obuf[prev];
            kbd8042.obuf_aux[idx] = kbd8042.obuf_aux[prev];
            idx = prev;
            }
        kbd8042.obuf_head = (uint8) ((kbd8042.obuf_head + 1u) & KBD_Q_MASK);
        for (next = kbd8042.obuf_head; next != kbd8042.obuf_tail; next = (uint8) ((next + 1u) & KBD_Q_MASK)) {
            if (kbd8042.obuf_aux[next] == want) {
                *more = TRUE;
                break;
                }
            }
        sim_debug (KBD_DBG_IO, &kbd_dev, "CCB GETC aux=%u -> 0x%02X (more=%u)\n",
                   want, *out, *more ? 1u : 0u);
        kbd_update_irq ();
        return TRUE;
        }
    }
return FALSE;
}

#ifdef USE_SIM_VIDEO
static uint8 sim_key_to_ps2 (uint32 k, t_bool *ext)
{
*ext = FALSE;
switch (k) {
    case SIM_KEY_ESC:           return 0x01u;
    case SIM_KEY_1:             return 0x02u;
    case SIM_KEY_2:             return 0x03u;
    case SIM_KEY_3:             return 0x04u;
    case SIM_KEY_4:             return 0x05u;
    case SIM_KEY_5:             return 0x06u;
    case SIM_KEY_6:             return 0x07u;
    case SIM_KEY_7:             return 0x08u;
    case SIM_KEY_8:             return 0x09u;
    case SIM_KEY_9:             return 0x0Au;
    case SIM_KEY_0:             return 0x0Bu;
    case SIM_KEY_MINUS:         return 0x0Cu;
    case SIM_KEY_EQUALS:        return 0x0Du;
    case SIM_KEY_BACKSPACE:     return 0x0Eu;
    case SIM_KEY_TAB:           return 0x0Fu;
    case SIM_KEY_Q:             return 0x10u;
    case SIM_KEY_W:             return 0x11u;
    case SIM_KEY_E:             return 0x12u;
    case SIM_KEY_R:             return 0x13u;
    case SIM_KEY_T:             return 0x14u;
    case SIM_KEY_Y:             return 0x15u;
    case SIM_KEY_U:             return 0x16u;
    case SIM_KEY_I:             return 0x17u;
    case SIM_KEY_O:             return 0x18u;
    case SIM_KEY_P:             return 0x19u;
    case SIM_KEY_LEFT_BRACKET:  return 0x1Au;
    case SIM_KEY_RIGHT_BRACKET: return 0x1Bu;
    case SIM_KEY_ENTER:         return 0x1Cu;
    case SIM_KEY_CTRL_L:        return 0x1Du;
    case SIM_KEY_CTRL_R:        *ext = TRUE; return 0x1Du;
    case SIM_KEY_A:             return 0x1Eu;
    case SIM_KEY_S:             return 0x1Fu;
    case SIM_KEY_D:             return 0x20u;
    case SIM_KEY_F:             return 0x21u;
    case SIM_KEY_G:             return 0x22u;
    case SIM_KEY_H:             return 0x23u;
    case SIM_KEY_J:             return 0x24u;
    case SIM_KEY_K:             return 0x25u;
    case SIM_KEY_L:             return 0x26u;
    case SIM_KEY_SEMICOLON:     return 0x27u;
    case SIM_KEY_SINGLE_QUOTE:  return 0x28u;
    case SIM_KEY_BACKQUOTE:     return 0x29u;
    case SIM_KEY_SHIFT_L:       return 0x2Au;
    case SIM_KEY_BACKSLASH:     return 0x2Bu;
    case SIM_KEY_Z:             return 0x2Cu;
    case SIM_KEY_X:             return 0x2Du;
    case SIM_KEY_C:             return 0x2Eu;
    case SIM_KEY_V:             return 0x2Fu;
    case SIM_KEY_B:             return 0x30u;
    case SIM_KEY_N:             return 0x31u;
    case SIM_KEY_M:             return 0x32u;
    case SIM_KEY_COMMA:         return 0x33u;
    case SIM_KEY_PERIOD:        return 0x34u;
    case SIM_KEY_SLASH:         return 0x35u;
    case SIM_KEY_SHIFT_R:       return 0x36u;
    case SIM_KEY_KP_MULTIPLY:   return 0x37u;
    case SIM_KEY_ALT_L:         return 0x38u;
    case SIM_KEY_ALT_R:         *ext = TRUE; return 0x38u;
    case SIM_KEY_SPACE:         return 0x39u;
    case SIM_KEY_CAPS_LOCK:     return 0x3Au;
    case SIM_KEY_F1:            return 0x3Bu;
    case SIM_KEY_F2:            return 0x3Cu;
    case SIM_KEY_F3:            return 0x3Du;
    case SIM_KEY_F4:            return 0x3Eu;
    case SIM_KEY_F5:            return 0x3Fu;
    case SIM_KEY_F6:            return 0x40u;
    case SIM_KEY_F7:            return 0x41u;
    case SIM_KEY_F8:            return 0x42u;
    case SIM_KEY_F9:            return 0x43u;
    case SIM_KEY_F10:           return 0x44u;
    case SIM_KEY_NUM_LOCK:      return 0x45u;
    case SIM_KEY_SCRL_LOCK:     return 0x46u;
    case SIM_KEY_KP_HOME:       return 0x47u;
    case SIM_KEY_KP_UP:         return 0x48u;
    case SIM_KEY_KP_PAGE_UP:    return 0x49u;
    case SIM_KEY_KP_SUBTRACT:   return 0x4Au;
    case SIM_KEY_KP_LEFT:       return 0x4Bu;
    case SIM_KEY_KP_5:          return 0x4Cu;
    case SIM_KEY_KP_RIGHT:      return 0x4Du;
    case SIM_KEY_KP_ADD:        return 0x4Eu;
    case SIM_KEY_KP_END:        return 0x4Fu;
    case SIM_KEY_KP_DOWN:       return 0x50u;
    case SIM_KEY_KP_PAGE_DOWN:  return 0x51u;
    case SIM_KEY_KP_INSERT:     return 0x52u;
    case SIM_KEY_KP_DELETE:     return 0x53u;
    case SIM_KEY_F11:           return 0x57u;
    case SIM_KEY_F12:           return 0x58u;
    case SIM_KEY_KP_ENTER:      *ext = TRUE; return 0x1Cu;
    case SIM_KEY_KP_DIVIDE:     *ext = TRUE; return 0x35u;
    case SIM_KEY_HOME:          *ext = TRUE; return 0x47u;
    case SIM_KEY_UP:            *ext = TRUE; return 0x48u;
    case SIM_KEY_PAGE_UP:       *ext = TRUE; return 0x49u;
    case SIM_KEY_LEFT:          *ext = TRUE; return 0x4Bu;
    case SIM_KEY_RIGHT:         *ext = TRUE; return 0x4Du;
    case SIM_KEY_END:           *ext = TRUE; return 0x4Fu;
    case SIM_KEY_DOWN:          *ext = TRUE; return 0x50u;
    case SIM_KEY_PAGE_DOWN:     *ext = TRUE; return 0x51u;
    case SIM_KEY_INSERT:        *ext = TRUE; return 0x52u;
    case SIM_KEY_DELETE:        *ext = TRUE; return 0x53u;
    default:                    return 0u;
    }
}

static uint8 sim_key_to_ps2_set3 (uint32 k)
{
switch (k) {
    case SIM_KEY_ESC:           return 0x08u;
    case SIM_KEY_1:             return 0x16u;
    case SIM_KEY_2:             return 0x1Eu;
    case SIM_KEY_3:             return 0x26u;
    case SIM_KEY_4:             return 0x25u;
    case SIM_KEY_5:             return 0x2Eu;
    case SIM_KEY_6:             return 0x36u;
    case SIM_KEY_7:             return 0x3Du;
    case SIM_KEY_8:             return 0x3Eu;
    case SIM_KEY_9:             return 0x46u;
    case SIM_KEY_0:             return 0x45u;
    case SIM_KEY_MINUS:         return 0x4Eu;
    case SIM_KEY_EQUALS:        return 0x55u;
    case SIM_KEY_BACKSPACE:     return 0x66u;
    case SIM_KEY_TAB:           return 0x0Du;
    case SIM_KEY_Q:             return 0x15u;
    case SIM_KEY_W:             return 0x1Du;
    case SIM_KEY_E:             return 0x24u;
    case SIM_KEY_R:             return 0x2Du;
    case SIM_KEY_T:             return 0x2Cu;
    case SIM_KEY_Y:             return 0x35u;
    case SIM_KEY_U:             return 0x3Cu;
    case SIM_KEY_I:             return 0x43u;
    case SIM_KEY_O:             return 0x44u;
    case SIM_KEY_P:             return 0x4Du;
    case SIM_KEY_LEFT_BRACKET:  return 0x54u;
    case SIM_KEY_RIGHT_BRACKET: return 0x5Bu;
    case SIM_KEY_ENTER:         return 0x5Au;
    case SIM_KEY_BACKSLASH:     return 0x5Cu;
    case SIM_KEY_A:             return 0x1Cu;
    case SIM_KEY_S:             return 0x1Bu;
    case SIM_KEY_D:             return 0x23u;
    case SIM_KEY_F:             return 0x2Bu;
    case SIM_KEY_G:             return 0x34u;
    case SIM_KEY_H:             return 0x33u;
    case SIM_KEY_J:             return 0x3Bu;
    case SIM_KEY_K:             return 0x42u;
    case SIM_KEY_L:             return 0x4Bu;
    case SIM_KEY_SEMICOLON:     return 0x4Cu;
    case SIM_KEY_SINGLE_QUOTE:  return 0x52u;
    case SIM_KEY_BACKQUOTE:     return 0x0Eu;
    case SIM_KEY_Z:             return 0x1Au;
    case SIM_KEY_X:             return 0x22u;
    case SIM_KEY_C:             return 0x21u;
    case SIM_KEY_V:             return 0x2Au;
    case SIM_KEY_B:             return 0x32u;
    case SIM_KEY_N:             return 0x31u;
    case SIM_KEY_M:             return 0x3Au;
    case SIM_KEY_COMMA:         return 0x41u;
    case SIM_KEY_PERIOD:        return 0x49u;
    case SIM_KEY_SLASH:         return 0x4Au;
    case SIM_KEY_SPACE:         return 0x29u;
    case SIM_KEY_SHIFT_L:       return 0x12u;
    case SIM_KEY_SHIFT_R:       return 0x59u;
    case SIM_KEY_CTRL_L:        return 0x11u;
    case SIM_KEY_CTRL_R:        return 0x58u;
    case SIM_KEY_ALT_L:         return 0x19u;
    case SIM_KEY_ALT_R:         return 0x39u;
    case SIM_KEY_CAPS_LOCK:     return 0x14u;
    case SIM_KEY_F1:            return 0x07u;
    case SIM_KEY_F2:            return 0x0Fu;
    case SIM_KEY_F3:            return 0x17u;
    case SIM_KEY_F4:            return 0x1Fu;
    case SIM_KEY_F5:            return 0x27u;
    case SIM_KEY_F6:            return 0x2Fu;
    case SIM_KEY_F7:            return 0x37u;
    case SIM_KEY_F8:            return 0x3Fu;
    case SIM_KEY_F9:            return 0x47u;
    case SIM_KEY_F10:           return 0x4Fu;
    case SIM_KEY_F11:           return 0x56u;
    case SIM_KEY_F12:           return 0x5Eu;
    case SIM_KEY_NUM_LOCK:      return 0x76u;
    case SIM_KEY_SCRL_LOCK:     return 0x5Fu;
    case SIM_KEY_INSERT:        return 0x67u;
    case SIM_KEY_DELETE:        return 0x64u;
    case SIM_KEY_HOME:          return 0x6Eu;
    case SIM_KEY_END:           return 0x65u;
    case SIM_KEY_PAGE_UP:       return 0x6Fu;
    case SIM_KEY_PAGE_DOWN:     return 0x6Du;
    case SIM_KEY_UP:            return 0x63u;
    case SIM_KEY_DOWN:          return 0x60u;
    case SIM_KEY_LEFT:          return 0x61u;
    case SIM_KEY_RIGHT:         return 0x6Au;
    case SIM_KEY_KP_INSERT:     return 0x70u;
    case SIM_KEY_KP_END:        return 0x69u;
    case SIM_KEY_KP_DOWN:       return 0x72u;
    case SIM_KEY_KP_PAGE_DOWN:  return 0x7Au;
    case SIM_KEY_KP_LEFT:       return 0x6Bu;
    case SIM_KEY_KP_5:          return 0x73u;
    case SIM_KEY_KP_RIGHT:      return 0x74u;
    case SIM_KEY_KP_HOME:       return 0x6Cu;
    case SIM_KEY_KP_UP:         return 0x75u;
    case SIM_KEY_KP_PAGE_UP:    return 0x7Du;
    case SIM_KEY_KP_DELETE:     return 0x71u;
    case SIM_KEY_KP_ENTER:      return 0x79u;
    case SIM_KEY_KP_ADD:        return 0x7Cu;
    case SIM_KEY_KP_SUBTRACT:   return 0x84u;
    case SIM_KEY_KP_MULTIPLY:   return 0x7Eu;
    case SIM_KEY_KP_DIVIDE:     return 0x77u;
    default:                    return 0u;
    }
}

static uint8 sim_key_to_ps2_set2 (uint32 k, t_bool *ext)
{
*ext = FALSE;
switch (k) {
    case SIM_KEY_ESC:           return 0x76u;
    case SIM_KEY_CTRL_L:        return 0x14u;
    case SIM_KEY_CTRL_R:        *ext = TRUE; return 0x14u;
    case SIM_KEY_ALT_L:         return 0x11u;
    case SIM_KEY_ALT_R:         *ext = TRUE; return 0x11u;
    case SIM_KEY_CAPS_LOCK:     return 0x58u;
    case SIM_KEY_BACKSLASH:     return 0x5Du;
    case SIM_KEY_F1:            return 0x05u;
    case SIM_KEY_F2:            return 0x06u;
    case SIM_KEY_F3:            return 0x04u;
    case SIM_KEY_F4:            return 0x0Cu;
    case SIM_KEY_F5:            return 0x03u;
    case SIM_KEY_F6:            return 0x0Bu;
    case SIM_KEY_F7:            return 0x83u;
    case SIM_KEY_F8:            return 0x0Au;
    case SIM_KEY_F9:            return 0x01u;
    case SIM_KEY_F10:           return 0x09u;
    case SIM_KEY_F11:           return 0x78u;
    case SIM_KEY_F12:           return 0x07u;
    case SIM_KEY_INSERT:        *ext = TRUE; return 0x70u;
    case SIM_KEY_DELETE:        *ext = TRUE; return 0x71u;
    case SIM_KEY_HOME:          *ext = TRUE; return 0x6Cu;
    case SIM_KEY_END:           *ext = TRUE; return 0x69u;
    case SIM_KEY_PAGE_UP:       *ext = TRUE; return 0x7Du;
    case SIM_KEY_PAGE_DOWN:     *ext = TRUE; return 0x7Au;
    case SIM_KEY_UP:            *ext = TRUE; return 0x75u;
    case SIM_KEY_DOWN:          *ext = TRUE; return 0x72u;
    case SIM_KEY_LEFT:          *ext = TRUE; return 0x6Bu;
    case SIM_KEY_RIGHT:         *ext = TRUE; return 0x74u;
    case SIM_KEY_KP_ENTER:      *ext = TRUE; return 0x5Au;
    case SIM_KEY_KP_DIVIDE:     *ext = TRUE; return 0x4Au;
    default:                    return sim_key_to_ps2_set3 (k);
    }
}

static void kbd_send_sim_key (uint32 key, uint32 state)
{
t_bool ext = FALSE;
uint8 code;
/* Ignore key repeat on lock keys so holding Caps/Num/Scroll Lock cannot
 * re-toggle guest state unexpectedly (e.g. macOS SDL2 toggle events). */
if (state == SIM_KEYPRESS_REPEAT &&
    (key == SIM_KEY_CAPS_LOCK || key == SIM_KEY_NUM_LOCK || key == SIM_KEY_SCRL_LOCK))
    return;
if ((kbd8042.ccb & 0x40u) != 0u || kbd8042.kbd_scancode_set == 1u) {
    code = sim_key_to_ps2 (key, &ext);
    if (code != 0u) {
        if (ext) kbd_push (0xE0u, FALSE);
        if (state == SIM_KEYPRESS_DOWN || state == SIM_KEYPRESS_REPEAT)
            kbd_push (code, FALSE);
        else if (state == SIM_KEYPRESS_UP)
            kbd_push ((uint8) (code | 0x80u), FALSE);
        }
    }
else if (kbd8042.kbd_scancode_set == 3u) {
    code = sim_key_to_ps2_set3 (key);
    if (code != 0u) {
        if (state == SIM_KEYPRESS_DOWN || state == SIM_KEYPRESS_REPEAT)
            kbd_push (code, FALSE);
        else if (state == SIM_KEYPRESS_UP) {
            kbd_push (0xF0u, FALSE);
            kbd_push (code, FALSE);
            }
        }
    }
else {
    code = sim_key_to_ps2_set2 (key, &ext);
    if (code != 0u) {
        if (ext) kbd_push (0xE0u, FALSE);
        if (state == SIM_KEYPRESS_DOWN || state == SIM_KEYPRESS_REPEAT)
            kbd_push (code, FALSE);
        else if (state == SIM_KEYPRESS_UP) {
            kbd_push (0xF0u, FALSE);
            kbd_push (code, FALSE);
            }
        }
    }
}
#endif

#define VGA_RESIZE_DEBOUNCE_MS  350u
#define VGA_FS_RETRY1_MS        500u
#define VGA_FS_RETRY2_MS        1000u

static t_bool vga_fullscreen_wanted = FALSE;
static _Atomic int vga_stretch_wanted = 0;
static uint32 vga_fs_retry_base_ms = 0u;
static uint32 vga_fs_retry_stage = 0u;   /* 0=idle, 1=wait +500ms, 2=wait +1000ms */
static t_bool vga_resize_pending = FALSE;
static uint32 vga_resize_w = 0u;
static uint32 vga_resize_h = 0u;
static uint32 vga_resize_since_ms = 0u;
static ALPHA_FB_HOTKEY vga_fb_hotkey;

int alpha_vid_get_stretch (void)
{
#ifdef ALPHA_DEC3000
extern int cfb_get_stretch (void);
return cfb_get_stretch ();
#else
return atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire);
#endif
}

#define VGA_PASTE_MAX           4096u
static char   vga_paste_buf[VGA_PASTE_MAX];
static uint32 vga_paste_head = 0u;
static uint32 vga_paste_len = 0u;
static t_bool vga_paste_skip_lf = FALSE;

static void vga_paste_clear (void)
{
vga_paste_head = 0u;
vga_paste_len = 0u;
vga_paste_skip_lf = FALSE;
}

#ifdef USE_SIM_VIDEO
static void vga_paste_enqueue (const char *text)
{
size_t n;
if (!text || !text[0])
    return;
n = strlen (text);
if (n > VGA_PASTE_MAX)
    n = VGA_PASTE_MAX;
memcpy (vga_paste_buf, text, n);
vga_paste_head = 0u;
vga_paste_len = (uint32) n;
vga_paste_skip_lf = FALSE;
}

static void vga_paste_from_host (void)
{
char *text = alpha_clip_get_host_utf8 ();
if (text) {
    vga_paste_enqueue (text);
    free (text);
    }
}

static t_bool ascii_to_sim_key (unsigned char ch, uint32 *key_out, t_bool *shift_out)
{
*shift_out = FALSE;
if (ch >= 'a' && ch <= 'z') {
    static const uint32 alpha_keys[26] = {
        SIM_KEY_A, SIM_KEY_B, SIM_KEY_C, SIM_KEY_D, SIM_KEY_E, SIM_KEY_F,
        SIM_KEY_G, SIM_KEY_H, SIM_KEY_I, SIM_KEY_J, SIM_KEY_K, SIM_KEY_L,
        SIM_KEY_M, SIM_KEY_N, SIM_KEY_O, SIM_KEY_P, SIM_KEY_Q, SIM_KEY_R,
        SIM_KEY_S, SIM_KEY_T, SIM_KEY_U, SIM_KEY_V, SIM_KEY_W, SIM_KEY_X,
        SIM_KEY_Y, SIM_KEY_Z
        };
    *key_out = alpha_keys[ch - 'a'];
    return TRUE;
    }
if (ch >= 'A' && ch <= 'Z') {
    (void) ascii_to_sim_key ((unsigned char) (ch - 'A' + 'a'), key_out, shift_out);
    *shift_out = TRUE;
    return TRUE;
    }
switch (ch) {
    case '0': *key_out = SIM_KEY_0; return TRUE;
    case '1': *key_out = SIM_KEY_1; return TRUE;
    case '2': *key_out = SIM_KEY_2; return TRUE;
    case '3': *key_out = SIM_KEY_3; return TRUE;
    case '4': *key_out = SIM_KEY_4; return TRUE;
    case '5': *key_out = SIM_KEY_5; return TRUE;
    case '6': *key_out = SIM_KEY_6; return TRUE;
    case '7': *key_out = SIM_KEY_7; return TRUE;
    case '8': *key_out = SIM_KEY_8; return TRUE;
    case '9': *key_out = SIM_KEY_9; return TRUE;
    case ')': *key_out = SIM_KEY_0; *shift_out = TRUE; return TRUE;
    case '!': *key_out = SIM_KEY_1; *shift_out = TRUE; return TRUE;
    case '@': *key_out = SIM_KEY_2; *shift_out = TRUE; return TRUE;
    case '#': *key_out = SIM_KEY_3; *shift_out = TRUE; return TRUE;
    case '$': *key_out = SIM_KEY_4; *shift_out = TRUE; return TRUE;
    case '%': *key_out = SIM_KEY_5; *shift_out = TRUE; return TRUE;
    case '^': *key_out = SIM_KEY_6; *shift_out = TRUE; return TRUE;
    case '&': *key_out = SIM_KEY_7; *shift_out = TRUE; return TRUE;
    case '*': *key_out = SIM_KEY_8; *shift_out = TRUE; return TRUE;
    case '(': *key_out = SIM_KEY_9; *shift_out = TRUE; return TRUE;
    case ' ': *key_out = SIM_KEY_SPACE; return TRUE;
    case '\t': *key_out = SIM_KEY_TAB; return TRUE;
    case '\r':
    case '\n': *key_out = SIM_KEY_ENTER; return TRUE;
    case '-': *key_out = SIM_KEY_MINUS; return TRUE;
    case '_': *key_out = SIM_KEY_MINUS; *shift_out = TRUE; return TRUE;
    case '=': *key_out = SIM_KEY_EQUALS; return TRUE;
    case '+': *key_out = SIM_KEY_EQUALS; *shift_out = TRUE; return TRUE;
    case '[': *key_out = SIM_KEY_LEFT_BRACKET; return TRUE;
    case '{': *key_out = SIM_KEY_LEFT_BRACKET; *shift_out = TRUE; return TRUE;
    case ']': *key_out = SIM_KEY_RIGHT_BRACKET; return TRUE;
    case '}': *key_out = SIM_KEY_RIGHT_BRACKET; *shift_out = TRUE; return TRUE;
    case '\\': *key_out = SIM_KEY_BACKSLASH; return TRUE;
    case '|': *key_out = SIM_KEY_BACKSLASH; *shift_out = TRUE; return TRUE;
    case ';': *key_out = SIM_KEY_SEMICOLON; return TRUE;
    case ':': *key_out = SIM_KEY_SEMICOLON; *shift_out = TRUE; return TRUE;
    case '\'': *key_out = SIM_KEY_SINGLE_QUOTE; return TRUE;
    case '"': *key_out = SIM_KEY_SINGLE_QUOTE; *shift_out = TRUE; return TRUE;
    case '`': *key_out = SIM_KEY_BACKQUOTE; return TRUE;
    case '~': *key_out = SIM_KEY_BACKQUOTE; *shift_out = TRUE; return TRUE;
    case ',': *key_out = SIM_KEY_COMMA; return TRUE;
    case '<': *key_out = SIM_KEY_COMMA; *shift_out = TRUE; return TRUE;
    case '.': *key_out = SIM_KEY_PERIOD; return TRUE;
    case '>': *key_out = SIM_KEY_PERIOD; *shift_out = TRUE; return TRUE;
    case '/': *key_out = SIM_KEY_SLASH; return TRUE;
    case '?': *key_out = SIM_KEY_SLASH; *shift_out = TRUE; return TRUE;
    default: return FALSE;
    }
}

static void vga_paste_tick (void)
{
while (vga_paste_head < vga_paste_len) {
    unsigned char ch;
    uint32 key = 0u;
    t_bool need_shift = FALSE;
    if (kbd_q_free () < 8u)
        return;
    ch = (unsigned char) vga_paste_buf[vga_paste_head++];
    if (vga_paste_skip_lf) {
        vga_paste_skip_lf = FALSE;
        if (ch == '\n')
            continue;
        }
    if (ch == '\r')
        vga_paste_skip_lf = TRUE;
    if (!ascii_to_sim_key (ch, &key, &need_shift))
        continue;
    if (need_shift)
        kbd_send_sim_key (SIM_KEY_SHIFT_L, SIM_KEYPRESS_DOWN);
    kbd_send_sim_key (key, SIM_KEYPRESS_DOWN);
    kbd_send_sim_key (key, SIM_KEYPRESS_UP);
    if (need_shift)
        kbd_send_sim_key (SIM_KEY_SHIFT_L, SIM_KEYPRESS_UP);
    return;
    }
}
#endif

static t_bool vga_input_event = FALSE;
static void kbd_poll_video (void)
{
#ifdef USE_SIM_VIDEO
SIM_KEY_EVENT kev;
SIM_MOUSE_EVENT mev;

while (vid_poll_kb (&kev) == SCPE_OK) {
    t_bool toggle_fs = FALSE;
    t_bool do_paste = FALSE;
    vga_input_event = TRUE;
    if (alpha_fb_hotkey_filter_ex (&vga_fb_hotkey, kev.key, kev.state, &toggle_fs, &do_paste)) {
        if (toggle_fs) {
            t_bool next = !vid_is_fullscreen ();
            vga_fullscreen_wanted = next;
            vga_fs_retry_stage = 0u;
            vid_set_fullscreen (next);
            alpha_macos_menu_set_fullscreen (next ? 1 : 0);
            }
        else if (do_paste) {
            vga_paste_from_host ();
            }
        continue;
        }
    kbd_send_sim_key (kev.key, kev.state);
    }

while (vid_poll_mouse (&mev) == SCPE_OK) {
    vga_input_event = TRUE;
    if (kbd8042.aux_reporting) {
        int32 dx = mev.x_rel;
        int32 dy = -mev.y_rel;
        if (dx == 0 && dy == 0 &&
            mev.b1_state == kbd8042.prev_b1 &&
            mev.b2_state == kbd8042.prev_b2 &&
            mev.b3_state == kbd8042.prev_b3)
            continue;
        kbd8042.prev_b1 = mev.b1_state;
        kbd8042.prev_b2 = mev.b2_state;
        kbd8042.prev_b3 = mev.b3_state;
        {
        uint8 b0 = 0x08u;
        if (dx > 127) dx = 127;
        if (dx < -127) dx = -127;
        if (dy > 127) dy = 127;
        if (dy < -127) dy = -127;
        if (mev.b1_state) b0 |= 0x01u;
        if (mev.b3_state) b0 |= 0x02u;
        if (mev.b2_state) b0 |= 0x04u;
        if (dx < 0) b0 |= 0x10u;
        if (dy < 0) b0 |= 0x20u;
        kbd_push_mouse3 (b0, (uint8) (dx & 0xFF), (uint8) (dy & 0xFF));
        }
        }
    }
#endif
}

/* ======================================================================
   6. Selectable PCI Graphics Controller (Bus 1, Slot 12)
      Models:
        - S3TRIO64   : S3 Trio64V+ (86C765, 5333:8811)
        - S3VIRGE    : S3 ViRGE (86C325, 5333:5631)
        - PBXGA      : DEC PBXGA-AA / ZLXp-E1 21030 TGA (1011:0004)
        - MACH64     : ATI Mach64 CT (1002:4354)
        - MILLENNIUM : Matrox MGA 2064W Millennium / PowerStorm 3D10 (102B:0519)
        - 4D40T      : Digital PowerStorm 4D40T / Intense 3D (1091:0020)
   ====================================================================== */

typedef struct {
    const char *cli_name;
    uint16      vendor_id;
    uint16      device_id;
    uint8       rev_id;
    uint32      class_code;                             /* <23:16>=Base, <15:8>=Sub, <7:0>=PI */
    uint32      bar0_size;
    uint32      bar1_size;                              /* 0 = no BAR1 */
    uint32      fb_size;
    const char *desc;
    } VGA_MODEL_INFO;

static const VGA_MODEL_INFO vga_models[] = {
    { "S3TRIO64",   0x5333u, 0x8811u, 0x44u, 0x030000u, 0x00800000u, 0x00000000u, 4u * 1024u * 1024u,
      "S3 Trio64V+ (86C765, 5333:8811, 4MB LFB)" },
    { "S3VIRGE",    0x5333u, 0x5631u, 0x06u, 0x030000u, 0x01000000u, 0x00000000u, 4u * 1024u * 1024u,
      "S3 ViRGE (86C325, 5333:5631, 4MB LFB)" },
    { "PBXGA",      0x1011u, 0x0004u, 0x03u, 0x038000u, 0x02000000u, 0x00000000u, 8u * 1024u * 1024u,
      "DEC PBXGA-AA / ZLXp-E1 21030 TGA (1011:0004, 8MB)" },
    { "MACH64",     0x1002u, 0x4354u, 0x09u, 0x030000u, 0x01000000u, 0x00000100u, 4u * 1024u * 1024u,
      "ATI Mach64 CT (1002:4354, 4MB + I/O BAR1)" },
    { "MILLENNIUM", 0x102Bu, 0x0519u, 0x01u, 0x030000u, 0x00004000u, 0x00800000u, 8u * 1024u * 1024u,
      "Matrox MGA 2064W Millennium / PowerStorm 3D10 (102B:0519, 8MB)" },
    { "4D40T",      0x1091u, 0x0020u, 0x01u, 0x038000u, 0x01000000u, 0x00100000u, 8u * 1024u * 1024u,
      "Digital PowerStorm 4D40T (1091:0020, 8MB 3D)" }
    };

#define VGA_MODEL_S3TRIO64      0
#define VGA_MODEL_S3VIRGE       1
#define VGA_MODEL_PBXGA         2
#define VGA_MODEL_MACH64        3
#define VGA_MODEL_MILLENNIUM    4
#define VGA_MODEL_4D40T         5
#define VGA_NUM_MODELS          ((uint32) (sizeof (vga_models) / sizeof (vga_models[0])))

static uint32 vga_model_idx = VGA_MODEL_S3TRIO64;
static t_bool vga_window_en = FALSE;
static t_bool vga_capture_en = FALSE;
static t_bool vga_console_graphics = FALSE;             /* SRM CTB Type 4: FALSE=serial (2), TRUE=graphics (3) */
#ifdef ALPHA_CLIPPER
static const char * const vga_win_title = "simh-ng: AlphaServer ES40 (OpenSRM / TGA)";
#elif defined(ALPHA_ALCOR)
static const char * const vga_win_title = "simh-ng: AlphaStation 500/600 (OpenSRM / TGA)";
#else
static const char * const vga_win_title = "simh-ng: Personal Workstation (OpenSRM / AlphaBIOS)";
#endif
static t_bool vga_vid_open = FALSE;
static t_bool vga_splash_active = FALSE;
static uint32 vga_vid_w = 640u;
static uint32 vga_vid_h = 480u;
static uint32 vga_vram_writes = 0u;
static t_bool vga_dirty[1024];
static t_bool vga_any_dirty = TRUE;
static uint32 vga_last_active_ms = 0u;
static uint32 vga_poll_us = ALPHA_SLEEP_FB_ACTIVE_US;
static UNIT vga_unit;

static t_bool vga_cmap_dirty = TRUE;

static inline void vga_mark_dirty_row (uint32 y)
{
if (y < 1024u) {
    vga_dirty[y] = TRUE;
    vga_any_dirty = TRUE;
    if (alpha_periph_sleep_enabled () && vga_poll_us > ALPHA_SLEEP_FB_ACTIVE_US) {
        vga_last_active_ms = sim_os_msec ();
        vga_poll_us = ALPHA_SLEEP_FB_ACTIVE_US;
        sim_cancel (&vga_unit);
        sim_activate_after (&vga_unit, ALPHA_SLEEP_FB_ACTIVE_US);
        ALPHA_SLEEP_TRACE ("VGA idle -> active (%uus)", ALPHA_SLEEP_FB_ACTIVE_US);
        }
    }
}

static inline void vga_mark_dirty_all (void)
{
memset (vga_dirty, 1, sizeof (vga_dirty));
vga_any_dirty = TRUE;
if (alpha_periph_sleep_enabled () && vga_poll_us > ALPHA_SLEEP_FB_ACTIVE_US) {
    vga_last_active_ms = sim_os_msec ();
    vga_poll_us = ALPHA_SLEEP_FB_ACTIVE_US;
    sim_cancel (&vga_unit);
    sim_activate_after (&vga_unit, ALPHA_SLEEP_FB_ACTIVE_US);
    ALPHA_SLEEP_TRACE ("VGA idle -> active (%uus)", ALPHA_SLEEP_FB_ACTIVE_US);
    }
}

static inline void vga_mark_text_cursor_row (uint16 pos)
{
uint32 row = pos / 80u;
uint32 gy;
for (gy = 0; gy < 16u; gy++) {
    uint32 y = row * 16u + gy;
    if (y < 400u)
        vga_mark_dirty_row (y);
    }
}
static t_bool vga_lfb_written = FALSE;
static t_bool tga_active = FALSE;
static uint32 vga_asserted_irq = 64u;
#ifdef USE_SIM_VIDEO
static uint32 vga_scan_buf[1280u * 1024u];
/* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Precomputed host
   RGB LUTs rebuilt only when vga_cmap_dirty is set, eliminating vid_map_rgb()
   calls from the inner per-pixel scanline loops. */
static uint32 vga_dac_lut[256];
static uint32 tga_cmap_lut[256];
static uint32 tga_cur_lut[4];
static uint32 vga_text_lut[16];
static t_bool vga_lut_valid = FALSE;

static _Atomic int vga_close_req = 0;

static void vga_quit_callback (void)
{
atomic_store_explicit (&vga_close_req, 1, memory_order_release);
stop_cpu = 1;
alpha_smp_wake_all_idle ();
}

static const char *vga_cd_unit_name (void)
{
#if defined(ALPHA_CLIPPER) || defined(ALPHA_ALCOR)
return "DKA4";
#else
return "DKA0";
#endif
}

t_stat alpha_menu_attach_unit (const char *unit_name, const char *path, t_bool ro)
{
UNIT *uptr = NULL;
DEVICE *dptr = find_unit (unit_name, &uptr);
int32 saved_sw;
t_stat st;
if (!uptr || !dptr)
    return SCPE_NXDEV;
if (alpha_ncpus > 1u) {
    pthread_mutex_unlock (&alpha_io_lock);
    alpha_aio_drain ();
    pthread_mutex_lock (&alpha_io_lock);
    }
else {
    alpha_aio_drain ();
    }
saved_sw = sim_switches;
sim_switches = ro ? SWMASK ('R') : 0;
st = attach_unit (uptr, path);
sim_switches = saved_sw;
return st;
}

t_stat alpha_menu_detach_unit (const char *unit_name)
{
UNIT *uptr = NULL;
DEVICE *dptr = find_unit (unit_name, &uptr);
if (!uptr || !dptr)
    return SCPE_NXDEV;
if (alpha_ncpus > 1u) {
    pthread_mutex_unlock (&alpha_io_lock);
    alpha_aio_drain ();
    pthread_mutex_lock (&alpha_io_lock);
    }
else {
    alpha_aio_drain ();
    }
return detach_unit (uptr);
}

static void vga_service_close (void)
{
if (atomic_exchange_explicit (&vga_close_req, 0, memory_order_acq_rel)) {
    if (vga_vid_open) {
        vid_close ();
        vga_vid_open = FALSE;
        vga_resize_pending = FALSE;
        vga_fs_retry_stage = 0u;
        vga_fullscreen_wanted = FALSE;
        alpha_fb_hotkey_reset (&vga_fb_hotkey);
        vga_paste_clear ();
        }
    vga_window_en = FALSE;
    sim_printf ("\r\n[VGA] Window closed; broke to sim>\r\n");
    stop_cpu = 1;
    }
}

void alpha_vid_service_close (void)
{
#ifdef ALPHA_DEC3000
extern void cfb_service_close (void);
cfb_service_close ();
#else
vga_service_close ();
#endif
}

static void vga_install_macos_menu (void)
{
AlphaMenuConfig cfg;
memset (&cfg, 0, sizeof (cfg));
#if defined(ALPHA_CLIPPER)
cfg.default_png_name = "clipper-screenshot.png";
#elif defined(ALPHA_ALCOR)
cfg.default_png_name = "alcor-screenshot.png";
#else
cfg.default_png_name = "miata-screenshot.png";
#endif
cfg.cd_label = vga_cd_unit_name ();
cfg.has_cad = 1;
cfg.has_ctrl_esc = 1;
cfg.has_break = 1;
cfg.has_cd = 1;
cfg.has_tape = 1;
cfg.has_floppy = 1;
cfg.has_hostfs = 1;
alpha_macos_menu_install (&cfg);
}

static void vga_save_screenshot (const char *path)
{
if (!path || !*path || vga_vid_w == 0u || vga_vid_h == 0u)
    return;
if (alpha_macos_save_png (path, vga_scan_buf, vga_vid_w, vga_vid_h) == 0) {
    sim_printf ("\r\n[VGA] Saved PNG screenshot: %s (%ux%u)\r\n", path, vga_vid_w, vga_vid_h);
    return;
    }
/* Fallback: binary P6 PPM when not on Darwin AppKit */
{
FILE *f = fopen (path, "wb");
uint32 i, npx = vga_vid_w * vga_vid_h;
if (!f) {
    sim_printf ("\r\n[VGA] Failed to save screenshot: %s\r\n", path);
    return;
    }
fprintf (f, "P6\n%u %u\n255\n", vga_vid_w, vga_vid_h);
for (i = 0; i < npx; i++) {
    uint32 p = vga_scan_buf[i];
    uint8 rgb[3];
    rgb[0] = (uint8) ((p >> 16) & 0xFFu);
    rgb[1] = (uint8) ((p >> 8)  & 0xFFu);
    rgb[2] = (uint8) (p & 0xFFu);
    fwrite (rgb, 1, 3, f);
    }
fclose (f);
sim_printf ("\r\n[VGA] Saved PPM screenshot: %s (%ux%u)\r\n", path, vga_vid_w, vga_vid_h);
}
}

static void vga_poll_macos_menu (void)
{
AlphaMenuAction act = ALPHA_MENU_NONE;
char path[1024];
while (alpha_macos_menu_pop (&act, path, sizeof (path))) {
    switch (act) {
        case ALPHA_MENU_SEND_CAD:
            kbd_send_sim_key (SIM_KEY_CTRL_L, SIM_KEYPRESS_DOWN);
            kbd_send_sim_key (SIM_KEY_ALT_L, SIM_KEYPRESS_DOWN);
            kbd_send_sim_key (SIM_KEY_DELETE, SIM_KEYPRESS_DOWN);
            kbd_send_sim_key (SIM_KEY_DELETE, SIM_KEYPRESS_UP);
            kbd_send_sim_key (SIM_KEY_ALT_L, SIM_KEYPRESS_UP);
            kbd_send_sim_key (SIM_KEY_CTRL_L, SIM_KEYPRESS_UP);
            break;
        case ALPHA_MENU_SEND_CTRL_ESC:
            kbd_send_sim_key (SIM_KEY_CTRL_L, SIM_KEYPRESS_DOWN);
            kbd_send_sim_key (SIM_KEY_ESC, SIM_KEYPRESS_DOWN);
            kbd_send_sim_key (SIM_KEY_ESC, SIM_KEYPRESS_UP);
            kbd_send_sim_key (SIM_KEY_CTRL_L, SIM_KEYPRESS_UP);
            break;
        case ALPHA_MENU_SEND_BREAK:
            kbd_send_sim_key (SIM_KEY_CTRL_L, SIM_KEYPRESS_DOWN);
            kbd_send_sim_key (SIM_KEY_P, SIM_KEYPRESS_DOWN);
            kbd_send_sim_key (SIM_KEY_P, SIM_KEYPRESS_UP);
            kbd_send_sim_key (SIM_KEY_CTRL_L, SIM_KEYPRESS_UP);
            sim_printf ("\r\n[VGA] Sent Ctrl+P console break\r\n");
            break;
        case ALPHA_MENU_MOUNT_CD: {
            const char *cd = vga_cd_unit_name ();
            t_stat st = alpha_menu_attach_unit (cd, path, TRUE);
            sim_printf ("\r\n[Media] Mount %s (-R) '%s': %s\r\n", cd, path, sim_error_text (st));
            break;
            }
        case ALPHA_MENU_EJECT_CD: {
            const char *cd = vga_cd_unit_name ();
            t_stat st = alpha_menu_detach_unit (cd);
            sim_printf ("\r\n[Media] Eject %s: %s\r\n", cd, sim_error_text (st));
            break;
            }
        case ALPHA_MENU_MOUNT_TAPE: {
            t_stat st = alpha_menu_attach_unit ("TZ0", path, FALSE);
            sim_printf ("\r\n[Media] Mount TZ0 '%s': %s\r\n", path, sim_error_text (st));
            break;
            }
        case ALPHA_MENU_EJECT_TAPE: {
            t_stat st = alpha_menu_detach_unit ("TZ0");
            sim_printf ("\r\n[Media] Eject TZ0: %s\r\n", sim_error_text (st));
            break;
            }
        case ALPHA_MENU_MOUNT_FLOPPY: {
            t_stat st = alpha_menu_attach_unit ("FD0", path, FALSE);
            sim_printf ("\r\n[Media] Mount FD0 '%s': %s\r\n", path, sim_error_text (st));
            break;
            }
        case ALPHA_MENU_EJECT_FLOPPY: {
            t_stat st = alpha_menu_detach_unit ("FD0");
            sim_printf ("\r\n[Media] Eject FD0: %s\r\n", sim_error_text (st));
            break;
            }
        case ALPHA_MENU_SET_HOSTFS: {
            t_stat st = alpha_menu_attach_unit ("HOSTFS", path, FALSE);
            sim_printf ("\r\n[Media] HostFS '%s': %s\r\n", path, sim_error_text (st));
            break;
            }
        case ALPHA_MENU_DETACH_HOSTFS: {
            t_stat st = alpha_menu_detach_unit ("HOSTFS");
            sim_printf ("\r\n[Media] Detach HostFS: %s\r\n", sim_error_text (st));
            break;
            }
        case ALPHA_MENU_SCREENSHOT:
            vga_save_screenshot (path);
            break;
        case ALPHA_MENU_TOGGLE_FULLSCREEN: {
            t_bool next = !vid_is_fullscreen ();
            vga_fullscreen_wanted = next;
            vga_fs_retry_stage = 0u;
            vid_set_fullscreen (next);
            alpha_macos_menu_set_fullscreen (next ? 1 : 0);
            break;
            }
        case ALPHA_MENU_TOGGLE_STRETCH: {
            int next = atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire) ? 0 : 1;
            atomic_store_explicit (&vga_stretch_wanted, next, memory_order_release);
            if (vga_vid_open) {
                if (vga_fs_retry_stage == 0u)
                    vga_fullscreen_wanted = vid_is_fullscreen () ? TRUE : FALSE;
                vid_close ();
                vga_vid_open = FALSE;
                vga_resize_pending = FALSE;
                }
            break;
            }
        case ALPHA_MENU_PASTE:
            vga_paste_from_host ();
            break;
        case ALPHA_MENU_BREAK:
            sim_printf ("\r\n[VGA] Break to sim>\r\n");
            stop_cpu = 1;
            alpha_smp_wake_all_idle ();
            break;
        default:
            break;
        }
    }
}
#endif

static uint8 vga_cfg[256];

#define VGA_FB_SIZE (8u * 1024u * 1024u)
static uint8 vga_fb[VGA_FB_SIZE];
/* [IBM-VGA] 4-plane 64KB video memory + latches for planar Mode 12h (640x480x16) */
static uint8 vga_planes[4][65536];
static uint8 vga_latch[4];
static uint8 vga_regs[64];
static uint8 vga_crtc[64];
static uint8 vga_seq[32];
static uint8 vga_gr[16];
static uint8 vga_attr[32];
static uint8 vga_attr_idx = 0;
static t_bool vga_attr_flip = FALSE;
static uint8 vga_dac[768];
static uint8 vga_dac_mask = 0xFFu;
static uint16 vga_dac_wr_idx = 0;
static uint16 vga_dac_rd_idx = 0;
static uint8 vga_misc_out = 0x67u;
static uint8 vga_status_flip = 0;
static uint32 vga_mmio_regs[256];

/* Keep PBXGA rendering legacy VGA text / Mode 12h until the guest OS actually
 * writes to the 21030 ASIC MMIO or linear framebuffer (+0x200000). This keeps
 * ARC/AlphaBIOS/OSLOADER boot screens visible on Windows NT 4.0 Miata prior to
 * TGA.SYS initialization without affecting SRM/Unix guests that program TGA. */
static t_bool vga_is_pbxga_active (void)
{
return (vga_model_idx == VGA_MODEL_PBXGA) && tga_active;
}

static t_bool vga_is_planar (void)
{
return !vga_is_pbxga_active () &&
       ((vga_gr[6] & 1u) != 0u) &&
       ((vga_seq[4] & 0x08u) == 0u) &&
       !vga_lfb_written;
}

static uint8 vga_attr_to_dac (uint8 idx4)
{
uint8 pal = vga_attr[idx4 & 0x0Fu] & 0x3Fu;
if (vga_attr[0x10] & 0x80u)
    return (uint8) ((((vga_attr[0x14] & 0x0Fu) << 4) | (pal & 0x0Fu)) & vga_dac_mask);
return (uint8) ((((vga_attr[0x14] & 0x0Cu) << 4) | pal) & vga_dac_mask);
}

static uint8 vga_planar_rd_byte (uint32 a)
{
uint32 p;
a &= 0xFFFFu;
for (p = 0; p < 4u; p++)
    vga_latch[p] = vga_planes[p][a];
if ((vga_gr[5] & 0x08u) == 0u)                          /* Read Mode 0 */
    return vga_latch[vga_gr[4] & 3u];
else {                                                  /* Read Mode 1: Color Compare */
    uint8 cc = vga_gr[2] & 0x0Fu;
    uint8 cdc = vga_gr[7] & 0x0Fu;
    uint8 res = 0xFFu;
    for (p = 0; p < 4u; p++) {
        if (cdc & (1u << p)) {
            uint8 target = (cc & (1u << p))? 0xFFu: 0x00u;
            res &= (uint8) (~(vga_latch[p] ^ target));
            }
        }
    return res;
    }
}

static void vga_planar_wr_byte (uint32 a, uint8 data)
{
uint8 wm = vga_gr[5] & 3u;
uint8 map_mask = vga_seq[2] & 0x0Fu;
uint8 sr = vga_gr[0] & 0x0Fu;
uint8 en_sr = vga_gr[1] & 0x0Fu;
uint8 rot = vga_gr[3] & 7u;
uint8 func = (vga_gr[3] >> 3) & 3u;
uint8 bit_mask = vga_gr[8];
uint8 rdata = (rot != 0u)? (uint8) ((data >> rot) | (data << (8u - rot))): data;
uint32 p, stride, y;

a &= 0xFFFFu;
for (p = 0; p < 4u; p++) {
    uint8 latch, src, alu, out;
    if (!(map_mask & (1u << p)))
        continue;
    latch = vga_latch[p];
    if (wm == 0u) {
        src = (en_sr & (1u << p))? ((sr & (1u << p))? 0xFFu: 0x00u): rdata;
        alu = (func == 1u)? (src & latch):
              (func == 2u)? (src | latch):
              (func == 3u)? (src ^ latch): src;
        out = (uint8) ((alu & bit_mask) | (latch & ~bit_mask));
        }
    else if (wm == 1u) {
        out = latch;
        }
    else if (wm == 2u) {
        src = (data & (1u << p))? 0xFFu: 0x00u;
        alu = (func == 1u)? (src & latch):
              (func == 2u)? (src | latch):
              (func == 3u)? (src ^ latch): src;
        out = (uint8) ((alu & bit_mask) | (latch & ~bit_mask));
        }
    else {                                              /* Write Mode 3 */
        uint8 eff_mask = rdata & bit_mask;
        src = (sr & (1u << p))? 0xFFu: 0x00u;
        out = (uint8) ((src & eff_mask) | (latch & ~eff_mask));
        }
    vga_planes[p][a] = out;
    }
stride = (vga_crtc[0x13] != 0u)? ((uint32) vga_crtc[0x13] * 2u): 80u;
y = a / stride;
vga_mark_dirty_row (y);
}

/* Bt485 RAMDAC state for DEC PBXGA-AA (21030 TGA) */
static uint32 tga_cmap[256];
static uint8  tga_dac_wr_idx = 0, tga_dac_wr_rgb = 0;
static uint8  tga_dac_rd_idx = 0, tga_dac_rd_rgb = 0;
static uint8  tga_dac_mask = 0xFFu;
static uint32 tga_cur_cmap[4];
static uint8  tga_coc_wr_idx = 0, tga_coc_wr_rgb = 0;
static uint8  tga_coc_rd_idx = 0, tga_coc_rd_rgb = 0;
static uint8  tga_bt485_cmd[4];
static uint8  tga_bt485_cur_ram[1024];
static uint16 tga_bt485_cur_x = 0, tga_bt485_cur_y = 0;
static uint8  tga_epsr_reg = 0;
/* DEC 21030 TGA 2D accelerator state */
static uint32 tga_fore = 0xFFFFFFFFu, tga_back = 0u, tga_planemask = 0xFFFFFFFFu;
static uint32 tga_pmask_persist = 0xFFFFFFFFu, tga_pmask_oneshot = 0xFFFFFFFFu;
static uint32 tga_mode = 0u, tga_rop = 3u, tga_address = 0u, tga_data = 0xFFFFFFFFu, tga_dma_base = 0u;
static uint32 tga_bres1 = 0u, tga_bres2 = 0u, tga_bres3 = 0u, tga_bres_cnt = 0u, tga_bres_rem = 0u;
static int32  tga_pixelshift = 0, tga_bres_err = 0;
static uint32 tga_block_color[8];
static uint8  tga_copy_buf[64];
static uint8  tga_copy_res[8];
static uint8  tga_copy_phase = 0u;

static uint8 tga_copy_shifted_byte (uint32 i, uint32 len)
{
int32 s = tga_pixelshift;
if (s > 0 && s <= 7)
    return (i < (uint32) s)? tga_copy_res[8u - (uint32) s + i]: tga_copy_buf[i - (uint32) s];
if (s < 0 && s >= -8) {
    uint32 k = (uint32) (-s);
    return (i + k < len)? tga_copy_buf[i + k]: tga_copy_res[i + k - len];
    }
return tga_copy_buf[i];
}
static t_uint64 tga_modes_lo = 0u, tga_modes_hi = 0u;
typedef struct { uint32 mode; uint32 foff; uint32 val; uint32 extra; } TGA_LOG_ENT;
static TGA_LOG_ENT tga_log[32];
static uint32 tga_log_cnt = 0u;

static void tga_record_log (uint32 mode, uint32 foff, uint32 val, uint32 extra)
{
uint32 i, seen = 0u;
if (tga_log_cnt >= 32u) return;
for (i = 0; i < tga_log_cnt; i++) {
    if (tga_log[i].mode == mode && ++seen >= 4u)
        return;
    }
tga_log[tga_log_cnt].mode = mode;
tga_log[tga_log_cnt].foff = foff;
tga_log[tga_log_cnt].val = val;
tga_log[tga_log_cnt].extra = extra;
tga_log_cnt++;
}

static uint8 tga_rop_byte (uint8 src, uint8 dst, uint8 rop)
{
switch (rop & 0x0Fu) {
    case 0x0u: return 0x00u;
    case 0x1u: return src & dst;
    case 0x2u: return src & (uint8) (~dst);
    case 0x3u: return src;
    case 0x4u: return (uint8) (~src) & dst;
    case 0x5u: return dst;
    case 0x6u: return src ^ dst;
    case 0x7u: return src | dst;
    case 0x8u: return (uint8) (~(src | dst));
    case 0x9u: return (uint8) (~(src ^ dst));
    case 0xAu: return (uint8) (~dst);
    case 0xBu: return src | (uint8) (~dst);
    case 0xCu: return (uint8) (~src);
    case 0xDu: return (uint8) (~src) | dst;
    case 0xEu: return (uint8) (~(src & dst));
    case 0xFu: return 0xFFu;
    }
return src;
}

static uint32 vga_pbxga_stride (void)
{
uint32 vw = (vga_mmio_regs[0x64u >> 2] & 0x1FFu) * 4u;
return (vw >= 640u && vw <= 1280u)? vw: 640u;
}

static uint32 vga_pbxga_vbase (void)
{
uint32 vb = (vga_mmio_regs[0x58u >> 2] & 0x1FFu) << 12u;
/* OS QUIRK (OpenVMS GYDRIVER / sfb+): sets VHCR<31>=1 (ODD) with VIDEO_BASE=0
   and maps scanline 0 at VRAM +0x1000 (4 KB).
   OS QUIRK (Windows NT 4.0 Alpha TGA.SYS/TGA.DLL): leaves VIDEO_BASE=0 and
   VHCR<31>=0 but maps scanline 0 at VRAM +0x1000 (4 KB, leaving +0x0000..+0x0FFF
   for the hardware cursor/scratch). */
#if !defined(ALPHA_CLIPPER) && !defined(ALPHA_ALCOR)
extern uint32 pal_type;
if (vb == 0u && ((vga_mmio_regs[0x64u >> 2] & 0x80000000u) != 0u ||
                 pal_type == PAL_NT))
#else
if (vb == 0u && (vga_mmio_regs[0x64u >> 2] & 0x80000000u) != 0u)
#endif
    vb = 0x1000u;
return (vb < 0x100000u)? vb: 0u;
}

/* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: Hoisted TGA
   pixel writer + span dirty marker (avoids per-pixel stride/vbase calls and
   divisions inside FILL/STIPPLE/COPY/COPY64/DMA loops). */
static inline void tga_write_px_raw (uint32 foff, uint8 src, uint8 pm, uint8 rop)
{
if (foff >= 0x200000u)
    return;
{
    uint8 dst = vga_fb[0x200000u + foff];
    uint8 out = (rop == 3u)? src: tga_rop_byte (src, dst, rop);
    if (pm != 0xFFu)
        out = (out & pm) | (dst & (uint8) (~pm));
    vga_fb[0x200000u + foff] = out;
}
}

static inline void tga_mark_span_dirty (uint32 foff_start, uint32 len,
                                        uint32 h, uint32 stride, uint32 vb)
{
uint32 foff_end, y0, y1, y;
if (len == 0u || stride == 0u)
    return;
foff_end = foff_start + len - 1u;
if (foff_end < vb)
    return;
y0 = (foff_start > vb) ? ((foff_start - vb) / stride) : 0u;
y1 = (foff_end - vb) / stride;
if (y1 >= h) y1 = (h > 0u) ? (h - 1u) : 0u;
if (y1 >= 1024u) y1 = 1023u;
for (y = y0; y <= y1; y++)
    vga_dirty[y] = TRUE;
if (y0 <= y1)
    vga_any_dirty = TRUE;
}

static inline void tga_write_px_fast (uint32 foff, uint8 src, uint8 pm, uint8 rop,
                                      uint32 h, uint32 stride, uint32 vb)
{
tga_write_px_raw (foff, src, pm, rop);
if (foff >= vb && stride > 0u) {
    uint32 y = (foff - vb) / stride;
    if (y < h && y < 1024u)
        vga_mark_dirty_row (y);
    }
}

static uint8 tga_block_px (uint32 foff)
{
return (uint8) ((tga_block_color[(foff >> 2) & 1u] >> ((foff & 3u) * 8u)) & 0xFFu);
}

static void vga_get_dims (uint32 *w_out, uint32 *h_out);

static void tga_draw_line (uint32 mask16)
{
uint32 w, h, cnt, i, stride, vb;
int32 a1 = (int16) (tga_bres1 >> 16);
int32 e1 = (int32) (tga_bres1 & 0xFFFFu);
int32 a2 = (int16) (tga_bres2 >> 16);
int32 e2 = (int32) (tga_bres2 & 0xFFFFu);
uint8 rop = (uint8) (tga_rop & 0x0Fu);
uint8 pm = (uint8) (tga_planemask & 0xFFu);
t_bool opaque = ((tga_mode & 0x0Fu) == 0x02u);
vga_get_dims (&w, &h);
stride = vga_pbxga_stride ();
vb = vga_pbxga_vbase ();
cnt = (tga_bres_rem > 16u)? 16u: tga_bres_rem;
if (cnt == 0u)
    return;
tga_bres_rem -= cnt;
for (i = 0; i < cnt; i++) {
    uint32 pmo = (tga_pmask_oneshot >> (i & 31u)) & 1u;
    if (pmo) {
        if ((mask16 >> (i & 15u)) & 1u)
            tga_write_px_fast (tga_address, (uint8) (tga_fore & 0xFFu), pm, rop, h, stride, vb);
        else if (opaque)
            tga_write_px_fast (tga_address, (uint8) (tga_back & 0xFFu), pm, rop, h, stride, vb);
        }
    if (tga_bres_err < 0) {
        tga_bres_err += e1;
        tga_address = (uint32) ((int32) tga_address + a1) & 0x1FFFFFu;
        }
    else {
        tga_bres_err -= e2;
        tga_address = (uint32) ((int32) tga_address + a2) & 0x1FFFFFu;
        }
    }
tga_pmask_oneshot = tga_pmask_persist;
}
static int32  vga_cur_x = -100, vga_cur_y = -100;
static int32  vga_prev_cur_x = -100, vga_prev_cur_y = -100;
static t_bool vga_prev_cur_en = FALSE;

static const uint32 vga_text_pal[16] = {
    0x000000u, 0x0000AAu, 0x00AA00u, 0x00AAAAu,
    0xAA0000u, 0xAA00AAu, 0xAA5500u, 0xAAAAAAu,
    0x555555u, 0x5555FFu, 0x55FF55u, 0x55FFFFu,
    0xFF5555u, 0xFF55FFu, 0xFFFF55u, 0xFFFFFFu
    };

/* Clean-room 8x16 bitmap font for printable ASCII 0x20..0x7F */
static const uint8 vga_font_8x16[96][16] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 20 ' ' */
    {0x00,0x00,0x18,0x3C,0x3C,0x3C,0x18,0x18,0x18,0x00,0x18,0x18,0x00,0x00,0x00,0x00}, /* 21 '!' */
    {0x00,0x66,0x66,0x66,0x24,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 22 '"' */
    {0x00,0x00,0x00,0x6C,0x6C,0xFE,0x6C,0x6C,0x6C,0xFE,0x6C,0x6C,0x00,0x00,0x00,0x00}, /* 23 '#' */
    {0x18,0x18,0x7C,0xC6,0xC2,0xC0,0x7C,0x06,0x06,0x86,0xC6,0x7C,0x18,0x18,0x00,0x00}, /* 24 '$' */
    {0x00,0x00,0x00,0x00,0xC2,0xC6,0x0C,0x18,0x30,0x60,0xC6,0x86,0x00,0x00,0x00,0x00}, /* 25 '%' */
    {0x00,0x00,0x38,0x6C,0x6C,0x38,0x76,0xDC,0xCC,0xCC,0xCC,0x76,0x00,0x00,0x00,0x00}, /* 26 '&' */
    {0x00,0x30,0x30,0x30,0x60,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 27 ''' */
    {0x00,0x00,0x0C,0x18,0x30,0x30,0x30,0x30,0x30,0x30,0x18,0x0C,0x00,0x00,0x00,0x00}, /* 28 '(' */
    {0x00,0x00,0x30,0x18,0x0C,0x0C,0x0C,0x0C,0x0C,0x0C,0x18,0x30,0x00,0x00,0x00,0x00}, /* 29 ')' */
    {0x00,0x00,0x00,0x00,0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00,0x00,0x00,0x00,0x00}, /* 2A '*' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00,0x00,0x00,0x00,0x00}, /* 2B '+' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x18,0x30,0x00,0x00,0x00}, /* 2C ',' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFE,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 2D '-' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x00}, /* 2E '.' */
    {0x00,0x00,0x00,0x00,0x02,0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00,0x00,0x00,0x00}, /* 2F '/' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xCE,0xDE,0xF6,0xE6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 30 '0' */
    {0x00,0x00,0x18,0x38,0x78,0x18,0x18,0x18,0x18,0x18,0x18,0x7E,0x00,0x00,0x00,0x00}, /* 31 '1' */
    {0x00,0x00,0x7C,0xC6,0x06,0x0C,0x18,0x30,0x60,0xC0,0xC6,0xFE,0x00,0x00,0x00,0x00}, /* 32 '2' */
    {0x00,0x00,0x7C,0xC6,0x06,0x06,0x3C,0x06,0x06,0x06,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 33 '3' */
    {0x00,0x00,0x0C,0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x0C,0x0C,0x1E,0x00,0x00,0x00,0x00}, /* 34 '4' */
    {0x00,0x00,0xFE,0xC0,0xC0,0xC0,0xFC,0x06,0x06,0x06,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 35 '5' */
    {0x00,0x00,0x38,0x60,0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 36 '6' */
    {0x00,0x00,0xFE,0xC6,0x06,0x06,0x0C,0x18,0x30,0x30,0x30,0x30,0x00,0x00,0x00,0x00}, /* 37 '7' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 38 '8' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7E,0x06,0x06,0x06,0x0C,0x78,0x00,0x00,0x00,0x00}, /* 39 '9' */
    {0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x00,0x00}, /* 3A ':' */
    {0x00,0x00,0x00,0x00,0x18,0x18,0x00,0x00,0x00,0x18,0x18,0x30,0x00,0x00,0x00,0x00}, /* 3B ';' */
    {0x00,0x00,0x00,0x06,0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x06,0x00,0x00,0x00,0x00}, /* 3C '<' */
    {0x00,0x00,0x00,0x00,0x00,0x7E,0x00,0x00,0x7E,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 3D '=' */
    {0x00,0x00,0x00,0x60,0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x60,0x00,0x00,0x00,0x00}, /* 3E '>' */
    {0x00,0x00,0x7C,0xC6,0xC6,0x0C,0x18,0x18,0x18,0x00,0x18,0x18,0x00,0x00,0x00,0x00}, /* 3F '?' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xDE,0xDE,0xDE,0xDC,0xC0,0xC0,0x7C,0x00,0x00,0x00,0x00}, /* 40 '@' */
    {0x00,0x00,0x10,0x38,0x6C,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0xC6,0x00,0x00,0x00,0x00}, /* 41 'A' */
    {0x00,0x00,0xFC,0x66,0x66,0x66,0x7C,0x66,0x66,0x66,0x66,0xFC,0x00,0x00,0x00,0x00}, /* 42 'B' */
    {0x00,0x00,0x3C,0x66,0xC2,0xC0,0xC0,0xC0,0xC0,0xC2,0x66,0x3C,0x00,0x00,0x00,0x00}, /* 43 'C' */
    {0x00,0x00,0xF8,0x6C,0x66,0x66,0x66,0x66,0x66,0x66,0x6C,0xF8,0x00,0x00,0x00,0x00}, /* 44 'D' */
    {0x00,0x00,0xFE,0x66,0x62,0x68,0x78,0x68,0x60,0x62,0x66,0xFE,0x00,0x00,0x00,0x00}, /* 45 'E' */
    {0x00,0x00,0xFE,0x66,0x62,0x68,0x78,0x68,0x60,0x60,0x60,0xF0,0x00,0x00,0x00,0x00}, /* 46 'F' */
    {0x00,0x00,0x3C,0x66,0xC2,0xC0,0xC0,0xDE,0xC6,0xC6,0x66,0x3A,0x00,0x00,0x00,0x00}, /* 47 'G' */
    {0x00,0x00,0xC6,0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0xC6,0xC6,0x00,0x00,0x00,0x00}, /* 48 'H' */
    {0x00,0x00,0x3C,0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x3C,0x00,0x00,0x00,0x00}, /* 49 'I' */
    {0x00,0x00,0x1E,0x0C,0x0C,0x0C,0x0C,0x0C,0xCC,0xCC,0xCC,0x78,0x00,0x00,0x00,0x00}, /* 4A 'J' */
    {0x00,0x00,0xE6,0x66,0x66,0x6C,0x78,0x78,0x6C,0x66,0x66,0xE6,0x00,0x00,0x00,0x00}, /* 4B 'K' */
    {0x00,0x00,0xF0,0x60,0x60,0x60,0x60,0x60,0x60,0x62,0x66,0xFE,0x00,0x00,0x00,0x00}, /* 4C 'L' */
    {0x00,0x00,0xC6,0xEE,0xFE,0xFE,0xD6,0xC6,0xC6,0xC6,0xC6,0xC6,0x00,0x00,0x00,0x00}, /* 4D 'M' */
    {0x00,0x00,0xC6,0xE6,0xF6,0xFE,0xDE,0xCE,0xC6,0xC6,0xC6,0xC6,0x00,0x00,0x00,0x00}, /* 4E 'N' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 4F 'O' */
    {0x00,0x00,0xFC,0x66,0x66,0x66,0x7C,0x60,0x60,0x60,0x60,0xF0,0x00,0x00,0x00,0x00}, /* 50 'P' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0xD6,0xDE,0x7C,0x0C,0x0E,0x00,0x00}, /* 51 'Q' */
    {0x00,0x00,0xFC,0x66,0x66,0x66,0x7C,0x6C,0x66,0x66,0x66,0xE6,0x00,0x00,0x00,0x00}, /* 52 'R' */
    {0x00,0x00,0x7C,0xC6,0xC6,0x60,0x38,0x0C,0x06,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 53 'S' */
    {0x00,0x00,0x7E,0x7E,0x5A,0x18,0x18,0x18,0x18,0x18,0x18,0x3C,0x00,0x00,0x00,0x00}, /* 54 'T' */
    {0x00,0x00,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 55 'U' */
    {0x00,0x00,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x10,0x00,0x00,0x00,0x00}, /* 56 'V' */
    {0x00,0x00,0xC6,0xC6,0xC6,0xC6,0xD6,0xD6,0xFE,0xFE,0xEE,0xC6,0x00,0x00,0x00,0x00}, /* 57 'W' */
    {0x00,0x00,0xC6,0xC6,0x6C,0x7C,0x38,0x38,0x7C,0x6C,0xC6,0xC6,0x00,0x00,0x00,0x00}, /* 58 'X' */
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x18,0x3C,0x00,0x00,0x00,0x00}, /* 59 'Y' */
    {0x00,0x00,0xFE,0xC6,0x86,0x0C,0x18,0x30,0x60,0xC2,0xC6,0xFE,0x00,0x00,0x00,0x00}, /* 5A 'Z' */
    {0x00,0x00,0x3C,0x30,0x30,0x30,0x30,0x30,0x30,0x30,0x30,0x3C,0x00,0x00,0x00,0x00}, /* 5B '[' */
    {0x00,0x00,0x00,0x80,0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00,0x00,0x00,0x00,0x00}, /* 5C '\' */
    {0x00,0x00,0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00,0x00,0x00,0x00}, /* 5D ']' */
    {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 5E '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0x00,0x00}, /* 5F '_' */
    {0x30,0x30,0x18,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 60 '`' */
    {0x00,0x00,0x00,0x00,0x00,0x78,0x0C,0x7C,0xCC,0xCC,0xCC,0x76,0x00,0x00,0x00,0x00}, /* 61 'a' */
    {0x00,0x00,0xE0,0x60,0x60,0x78,0x6C,0x66,0x66,0x66,0x66,0x7C,0x00,0x00,0x00,0x00}, /* 62 'b' */
    {0x00,0x00,0x00,0x00,0x00,0x7C,0xC6,0xC0,0xC0,0xC0,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 63 'c' */
    {0x00,0x00,0x1C,0x0C,0x0C,0x3C,0x6C,0xCC,0xCC,0xCC,0xCC,0x76,0x00,0x00,0x00,0x00}, /* 64 'd' */
    {0x00,0x00,0x00,0x00,0x00,0x7C,0xC6,0xFE,0xC0,0xC0,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 65 'e' */
    {0x00,0x00,0x38,0x6C,0x64,0x60,0xF0,0x60,0x60,0x60,0x60,0xF0,0x00,0x00,0x00,0x00}, /* 66 'f' */
    {0x00,0x00,0x00,0x00,0x00,0x76,0xCC,0xCC,0xCC,0xCC,0x7C,0x0C,0xCC,0x78,0x00,0x00}, /* 67 'g' */
    {0x00,0x00,0xE0,0x60,0x60,0x6C,0x76,0x66,0x66,0x66,0x66,0xE6,0x00,0x00,0x00,0x00}, /* 68 'h' */
    {0x00,0x00,0x18,0x18,0x00,0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00,0x00,0x00,0x00}, /* 69 'i' */
    {0x00,0x00,0x06,0x06,0x00,0x0E,0x06,0x06,0x06,0x06,0x06,0x66,0x66,0x3C,0x00,0x00}, /* 6A 'j' */
    {0x00,0x00,0xE0,0x60,0x60,0x66,0x6C,0x78,0x78,0x6C,0x66,0xE6,0x00,0x00,0x00,0x00}, /* 6B 'k' */
    {0x00,0x00,0x38,0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x3C,0x00,0x00,0x00,0x00}, /* 6C 'l' */
    {0x00,0x00,0x00,0x00,0x00,0xEC,0xFE,0xD6,0xD6,0xD6,0xD6,0xC6,0x00,0x00,0x00,0x00}, /* 6D 'm' */
    {0x00,0x00,0x00,0x00,0x00,0xDC,0x66,0x66,0x66,0x66,0x66,0x66,0x00,0x00,0x00,0x00}, /* 6E 'n' */
    {0x00,0x00,0x00,0x00,0x00,0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 6F 'o' */
    {0x00,0x00,0x00,0x00,0x00,0xDC,0x66,0x66,0x66,0x66,0x7C,0x60,0x60,0xF0,0x00,0x00}, /* 70 'p' */
    {0x00,0x00,0x00,0x00,0x00,0x76,0xCC,0xCC,0xCC,0xCC,0x7C,0x0C,0x0C,0x1E,0x00,0x00}, /* 71 'q' */
    {0x00,0x00,0x00,0x00,0x00,0xDC,0x76,0x66,0x60,0x60,0x60,0xF0,0x00,0x00,0x00,0x00}, /* 72 'r' */
    {0x00,0x00,0x00,0x00,0x00,0x7C,0xC6,0x60,0x38,0x0C,0xC6,0x7C,0x00,0x00,0x00,0x00}, /* 73 's' */
    {0x00,0x00,0x10,0x30,0x30,0xFC,0x30,0x30,0x30,0x30,0x36,0x1C,0x00,0x00,0x00,0x00}, /* 74 't' */
    {0x00,0x00,0x00,0x00,0x00,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0x76,0x00,0x00,0x00,0x00}, /* 75 'u' */
    {0x00,0x00,0x00,0x00,0x00,0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00,0x00,0x00,0x00}, /* 76 'v' */
    {0x00,0x00,0x00,0x00,0x00,0xC6,0xC6,0xD6,0xD6,0xD6,0xFE,0x6C,0x00,0x00,0x00,0x00}, /* 77 'w' */
    {0x00,0x00,0x00,0x00,0x00,0xC6,0x6C,0x38,0x38,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, /* 78 'x' */
    {0x00,0x00,0x00,0x00,0x00,0xC6,0xC6,0xC6,0xC6,0xC6,0x7E,0x06,0x0C,0xF8,0x00,0x00}, /* 79 'y' */
    {0x00,0x00,0x00,0x00,0x00,0xFE,0xCC,0x18,0x30,0x60,0xC6,0xFE,0x00,0x00,0x00,0x00}, /* 7A 'z' */
    {0x00,0x00,0x0E,0x18,0x18,0x18,0x70,0x18,0x18,0x18,0x18,0x0E,0x00,0x00,0x00,0x00}, /* 7B '{' */
    {0x00,0x00,0x18,0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x18,0x18,0x00,0x00,0x00,0x00}, /* 7C '|' */
    {0x00,0x00,0x70,0x18,0x18,0x18,0x0E,0x18,0x18,0x18,0x18,0x70,0x00,0x00,0x00,0x00}, /* 7D '}' */
    {0x00,0x00,0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 7E '~' */
    {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF}  /* 7F block */
    };

static void vga_init_pci_cfg (void)
{
const VGA_MODEL_INFO *m = &vga_models[vga_model_idx];
memset (vga_cfg, 0, sizeof (vga_cfg));
vga_cfg[0x00] = (uint8) (m->vendor_id & 0xFFu);
vga_cfg[0x01] = (uint8) ((m->vendor_id >> 8) & 0xFFu);
vga_cfg[0x02] = (uint8) (m->device_id & 0xFFu);
vga_cfg[0x03] = (uint8) ((m->device_id >> 8) & 0xFFu);
vga_cfg[0x04] = 0x03u; vga_cfg[0x05] = 0x00u;           /* IO + Mem decode */
vga_cfg[0x06] = 0x00u; vga_cfg[0x07] = 0x02u;           /* Medium DEVSEL */
vga_cfg[0x08] = m->rev_id;
vga_cfg[0x09] = (uint8) (m->class_code & 0xFFu);
vga_cfg[0x0A] = (uint8) ((m->class_code >> 8) & 0xFFu);
vga_cfg[0x0B] = (uint8) ((m->class_code >> 16) & 0xFFu);
vga_cfg[0x0C] = 0x08u; vga_cfg[0x0D] = 0x20u;
/* OS QUIRK (NetBSD tga0): panics ("tga memory not prefetchable") if BAR0 bit 3 is clear. */
if (vga_model_idx == VGA_MODEL_PBXGA)
    vga_cfg[0x10] = 0x08u;                              /* Prefetchable memory BAR0 */
if (vga_model_idx == VGA_MODEL_MACH64)
    vga_cfg[0x14] = 0x01u;                              /* I/O BAR1 indicator */
vga_cfg[0x2C] = vga_cfg[0x00]; vga_cfg[0x2D] = vga_cfg[0x01];
vga_cfg[0x2E] = vga_cfg[0x02]; vga_cfg[0x2F] = vga_cfg[0x03];
#ifdef ALPHA_CLIPPER
vga_cfg[0x13] = 0x10u;                                  /* Clipper PCI0 Slot 4 BAR0 = 0x10000000 */
vga_cfg[0x3C] = 12u;                                    /* Clipper DRIR bit 12 */
#elif defined(ALPHA_ALCOR)
vga_cfg[0x13] = 0x10u;                                  /* Alcor PCI0 Slot 8 BAR0 = 0x10000000 */
vga_cfg[0x3C] = 16u;                                    /* Alcor GRU bit 16 */
#endif
vga_cfg[0x3D] = 0x01u;                                  /* INTA# */
}

static t_stat vga_svc (UNIT *uptr);
static t_stat vga_reset (DEVICE *dptr);
static UNIT vga_unit = { UDATA (&vga_svc, UNIT_IDLE, 0), ALPHA_SLEEP_FB_ACTIVE_US };
extern DEVICE vga_dev;

static void vga_get_dims (uint32 *w_out, uint32 *h_out)
{
uint32 w = 640u, h = 480u;
/* OS QUIRK (NetBSD tga_init / OpenBSD tga_getdevconfig): reads GREV (0x54) and VHCR/VVCR/VVVR at attach; panics ("TGA Revision not recognized") if 0. */
if (vga_is_pbxga_active ()) {
    uint32 vw = vga_pbxga_stride () & ~7u;
    uint32 vh = vga_mmio_regs[0x68u >> 2] & 0x7FFu;
    w = (vw >= 640u && vw <= 1280u)? vw: 640u;
    h = (vh >= 400u && vh <= 1024u)? vh: 480u;
    }
else if ((vga_gr[6] & 1u) == 0u && !vga_lfb_written) {
    w = 640u;
    h = 400u;
    }
*w_out = w;
*h_out = h;
}

static uint8 tga_bt485_read (uint32 reg)
{
switch (reg & 0x0Fu) {
    case 0x0u: return tga_dac_wr_idx;
    case 0x1u: {
        uint32 c = tga_cmap[tga_dac_rd_idx];
        uint8 b = (tga_dac_rd_rgb == 0u)? (uint8) ((c >> 16) & 0xFFu):
                  (tga_dac_rd_rgb == 1u)? (uint8) ((c >> 8) & 0xFFu):
                                          (uint8) (c & 0xFFu);
        if (++tga_dac_rd_rgb >= 3u) { tga_dac_rd_rgb = 0u; tga_dac_rd_idx++; }
        return b;
        }
    case 0x2u: return tga_dac_mask;
    case 0x3u: return tga_dac_rd_idx;
    case 0x4u: return tga_coc_wr_idx;
    case 0x5u: {
        uint32 c = tga_cur_cmap[tga_coc_rd_idx & 3u];
        uint8 b = (tga_coc_rd_rgb == 0u)? (uint8) ((c >> 16) & 0xFFu):
                  (tga_coc_rd_rgb == 1u)? (uint8) ((c >> 8) & 0xFFu):
                                          (uint8) (c & 0xFFu);
        if (++tga_coc_rd_rgb >= 3u) { tga_coc_rd_rgb = 0u; tga_coc_rd_idx = (uint8) ((tga_coc_rd_idx + 1u) & 3u); }
        return b;
        }
    case 0x6u: return tga_bt485_cmd[0];
    case 0x7u: return tga_coc_rd_idx;
    case 0x8u: return tga_bt485_cmd[1];
    case 0x9u: return tga_bt485_cmd[2];
    case 0xAu: return ((tga_bt485_cmd[0] & 0x80u) && tga_dac_wr_idx == 0x01u)? tga_bt485_cmd[3]: 0x00u;
    case 0xBu: {
        /* Brooktree Bt485: 10-bit cursor RAM address {CMD3<1:0>, ADDR<7:0>}
         * only carries into CMD3<1:0> in 64x64 mode (CMD3<2> == 1); in 32x32
         * mode ADDR<7:0> wraps within the 256-byte cursor RAM (0..255). */
        uint32 idx = (tga_bt485_cmd[3] & 0x04u)
                     ? ((((uint32) (tga_bt485_cmd[3] & 0x03u)) << 8) | tga_dac_rd_idx)
                     : (uint32) tga_dac_rd_idx;
        uint8 b = tga_bt485_cur_ram[idx & 1023u];
        tga_dac_rd_idx++;
        if (tga_dac_rd_idx == 0u && (tga_bt485_cmd[3] & 0x04u))
            tga_bt485_cmd[3] = (uint8) ((tga_bt485_cmd[3] & 0xFCu) |
                                        (((tga_bt485_cmd[3] & 0x03u) + 1u) & 0x03u));
        return b;
        }
    case 0xCu: return (uint8) (tga_bt485_cur_x & 0xFFu);
    case 0xDu: return (uint8) ((tga_bt485_cur_x >> 8) & 0x0Fu);
    case 0xEu: return (uint8) (tga_bt485_cur_y & 0xFFu);
    case 0xFu: return (uint8) ((tga_bt485_cur_y >> 8) & 0x0Fu);
    }
return 0u;
}

static void tga_bt485_write (uint32 reg, uint8 val)
{
switch (reg & 0x0Fu) {
    case 0x0u: tga_dac_wr_idx = val; tga_dac_wr_rgb = 0u; break;
    case 0x1u: {
        uint32 c = tga_cmap[tga_dac_wr_idx];
        if (tga_dac_wr_rgb == 0u) c = (c & 0x00FFFFu) | ((uint32) val << 16);
        else if (tga_dac_wr_rgb == 1u) c = (c & 0xFF00FFu) | ((uint32) val << 8);
        else c = (c & 0xFFFF00u) | val;
        tga_cmap[tga_dac_wr_idx] = c;
        if (++tga_dac_wr_rgb >= 3u) { tga_dac_wr_rgb = 0u; tga_dac_wr_idx++; }
        vga_cmap_dirty = TRUE;
        break;
        }
    case 0x2u: tga_dac_mask = val; vga_cmap_dirty = TRUE; break;
    case 0x3u: tga_dac_rd_idx = val; tga_dac_rd_rgb = 0u; break;
    case 0x4u: tga_coc_wr_idx = val; tga_coc_wr_rgb = 0u; break;
    case 0x5u: {
        uint32 c = tga_cur_cmap[tga_coc_wr_idx & 3u];
        if (tga_coc_wr_rgb == 0u) c = (c & 0x00FFFFu) | ((uint32) val << 16);
        else if (tga_coc_wr_rgb == 1u) c = (c & 0xFF00FFu) | ((uint32) val << 8);
        else c = (c & 0xFFFF00u) | val;
        tga_cur_cmap[tga_coc_wr_idx & 3u] = c;
        if (++tga_coc_wr_rgb >= 3u) {
            sim_debug (0x0004u, &vga_dev, "bt485 CUR_CMAP[%u]=0x%06X\n", tga_coc_wr_idx & 3u, c);
            tga_coc_wr_rgb = 0u;
            tga_coc_wr_idx = (uint8) ((tga_coc_wr_idx + 1u) & 3u);
            }
        vga_cmap_dirty = TRUE;
        break;
        }
    case 0x6u:
        tga_bt485_cmd[0] = val;
        sim_debug (0x0004u, &vga_dev, "bt485 CMD0=0x%02X\n", val);
        break;
    case 0x7u: tga_coc_rd_idx = val; tga_coc_rd_rgb = 0u; break;
    case 0x8u:
        tga_bt485_cmd[1] = val;
        sim_debug (0x0004u, &vga_dev, "bt485 CMD1=0x%02X\n", val);
        break;
    case 0x9u:
        tga_bt485_cmd[2] = val;
        sim_debug (0x0004u, &vga_dev, "bt485 CMD2=0x%02X\n", val);
        {
        int32 r, cur_sz = (tga_bt485_cmd[3] & 0x04u)? 64: 32;
        for (r = 0; r < cur_sz; r++) {
            int32 ry = vga_cur_y + r;
            if (ry >= 0)
                vga_mark_dirty_row ((uint32) ry);
            }
        }
        break;
    case 0xAu:
        if ((tga_bt485_cmd[0] & 0x80u) && tga_dac_wr_idx == 0x01u) {
            tga_bt485_cmd[3] = val;
            sim_debug (0x0004u, &vga_dev, "bt485 CMD3=0x%02X (dac_wr_idx=0x%02X)\n", val, tga_dac_wr_idx);
            }
        break;
    case 0xBu: {
        /* Brooktree Bt485: 10-bit cursor RAM address {CMD3<1:0>, ADDR<7:0>}
         * in 64x64 mode (CMD3<2> == 1), or 8-bit ADDR<7:0> in 32x32 mode. */
        uint32 idx = (tga_bt485_cmd[3] & 0x04u)
                     ? ((((uint32) (tga_bt485_cmd[3] & 0x03u)) << 8) | tga_dac_wr_idx)
                     : (uint32) tga_dac_wr_idx;
        int32 r, cur_sz = (tga_bt485_cmd[3] & 0x04u)? 64: 32;
        if (tga_dac_wr_idx == 0u)
            sim_debug (0x0004u, &vga_dev, "bt485 CUR_RAM write idx=0x%03X CMD2=0x%02X CMD3=0x%02X val=0x%02X\n",
                       idx, tga_bt485_cmd[2], tga_bt485_cmd[3], val);
        tga_bt485_cur_ram[idx & 1023u] = val;
        tga_dac_wr_idx++;
        if (tga_dac_wr_idx == 0u && (tga_bt485_cmd[3] & 0x04u))
            tga_bt485_cmd[3] = (uint8) ((tga_bt485_cmd[3] & 0xFCu) |
                                        (((tga_bt485_cmd[3] & 0x03u) + 1u) & 0x03u));
        for (r = 0; r < cur_sz; r++) {
            int32 ry = vga_cur_y + r;
            if (ry >= 0)
                vga_mark_dirty_row ((uint32) ry);
            }
        break;
        }
    case 0xCu: tga_bt485_cur_x = (uint16) ((tga_bt485_cur_x & 0x0F00u) | val); break;
    case 0xDu: tga_bt485_cur_x = (uint16) ((tga_bt485_cur_x & 0x00FFu) | (((uint16) (val & 0x0Fu)) << 8)); break;
    case 0xEu: tga_bt485_cur_y = (uint16) ((tga_bt485_cur_y & 0x0F00u) | val); break;
    case 0xFu: tga_bt485_cur_y = (uint16) ((tga_bt485_cur_y & 0x00FFu) | (((uint16) (val & 0x0Fu)) << 8)); break;
    }
}

#ifdef USE_SIM_VIDEO
/* Paint Dark Console (#0B0F19) boot splash with 8-bit Interlocking S-Diamond
 * (STYLE_GUIDE.md §2.0). Yields cleanly the moment the guest writes VRAM.
 */
static void vga_splash_draw_str (uint32 w, uint32 h, uint32 x0, uint32 y0,
                                 const char *str, uint32 color)
{
uint32 x = x0;
for (; *str != '\0'; str++, x += 8u) {
    uint8 ch = (uint8) *str;
    uint32 gly;
    if (x + 8u > w || y0 + 16u > h)
        break;
    if (ch < 0x20u || ch > 0x7Fu)
        continue;
    for (gly = 0; gly < 16u; gly++) {
        uint8 bits = vga_font_8x16[ch - 0x20u][gly];
        uint32 c;
        uint32 *row = &vga_scan_buf[(y0 + gly) * w + x];
        for (c = 0; c < 8u; c++) {
            if (bits & (0x80u >> c))
                row[c] = color;
            }
        }
    }
}

static void vga_draw_boot_splash (uint32 w, uint32 h)
{
uint32 bg = vid_map_rgb (0x0Bu, 0x0Fu, 0x19u);          /* Dark Console #0B0F19 */
uint32 fg = vid_map_rgb (0xF1u, 0xF5u, 0xF9u);          /* Crisp white text */
uint32 muted = vid_map_rgb (0x94u, 0xA3u, 0xB8u);       /* Secondary attribution */
uint32 accent = vid_map_rgb (0x8Au, 0x15u, 0x38u);      /* DEC Burgundy #8A1538 */
uint32 i, lx, ly, tx, ty;
uint32 npx = w * h;
const char *hdr = "simh-ng OpenSRM Console V1.0";
#if !defined(ALPHA_CLIPPER) && !defined(ALPHA_ALCOR) && !defined(ALPHA_DEC3000) && !defined(ALPHA_TURBOLASER)
if (alpha_miata_is_arc ())
    hdr = "simh-ng AlphaBIOS V1.0";
#endif
for (i = 0; i < npx; i++)
    vga_scan_buf[i] = bg;
lx = 32u;
ly = 32u;
if (lx + ALPHA_LOGO_8BIT_W <= w && ly + ALPHA_LOGO_8BIT_H <= h) {
    uint32 y, x;
    for (y = 0; y < ALPHA_LOGO_8BIT_H; y++) {
        uint32 *dst = &vga_scan_buf[(ly + y) * w + lx];
        for (x = 0; x < ALPHA_LOGO_8BIT_W; x++) {
            uint8 idx = alpha_logo_8bit_px[y * ALPHA_LOGO_8BIT_W + x];
            if (idx != 0u && idx < ALPHA_LOGO_8BIT_PAL_SIZE) {
                dst[x] = vid_map_rgb (alpha_logo_8bit_pal[idx][0],
                                      alpha_logo_8bit_pal[idx][1],
                                      alpha_logo_8bit_pal[idx][2]);
                }
            }
        }
    }
tx = lx + ALPHA_LOGO_8BIT_W + 24u;
ty = ly + 4u;
vga_splash_draw_str (w, h, tx, ty, hdr, fg);
vga_splash_draw_str (w, h, tx, ty + 20u, "(C) 2026 rumblesnort (github.com/rumblesnort/simh-ng)", fg);
vga_splash_draw_str (w, h, tx, ty + 38u, "SPDX-License-Identifier: BSD-3-Clause", muted);
vga_splash_draw_str (w, h, tx, ty + 56u, "Upstream SIMH components MIT licensed.", muted);
if (ly + ALPHA_LOGO_8BIT_H + 14u < h && w > 64u) {
    uint32 x, ry = ly + ALPHA_LOGO_8BIT_H + 12u;
    for (x = 32u; x < w - 32u; x++) {
        vga_scan_buf[ry * w + x] = accent;
        vga_scan_buf[(ry + 1u) * w + x] = accent;
        }
    }
vid_draw (0, 0, (int32) w, (int32) h, vga_scan_buf);
vid_refresh ();
vga_splash_active = TRUE;
}

static void vga_open_window (uint32 w, uint32 h)
{
int flags = SIM_VID_RESIZABLE | (vga_capture_en? SIM_VID_INPUTCAPTURED: 0);
#if defined(HAVE_LIBSDL)
if (getenv ("SDL_RENDER_SCALE_QUALITY") == NULL)
    (void) SDL_SetHint (SDL_HINT_RENDER_SCALE_QUALITY, "linear");
#endif
if (atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire))
    flags |= SIM_VID_IGNORE_VBAR;
if (vid_open (&vga_dev, vga_win_title, w, h, flags) == SCPE_OK) {
    vga_vid_open = TRUE;
    vga_vid_w = w;
    vga_vid_h = h;
    vga_resize_pending = FALSE;
    vga_cmap_dirty = TRUE;
    vga_lut_valid = FALSE;
    vga_mark_dirty_all ();
    vid_register_quit_callback (vga_quit_callback);
    vga_install_macos_menu ();
    if (vga_fullscreen_wanted) {
        vid_set_fullscreen (TRUE);
        vga_fs_retry_base_ms = sim_os_msec ();
        vga_fs_retry_stage = 1u;
        }
    else {
        vga_fs_retry_stage = 0u;
        }
    alpha_macos_menu_set_fullscreen (vga_fullscreen_wanted ? 1 : 0);
    if (!vga_capture_en) {
        static uint8 blank[8] = { 0 };
        vid_set_cursor (TRUE, 8, 8, blank, blank, 0, 0);
        }
    if (vga_vram_writes == 0u && !vga_lfb_written)
        vga_draw_boot_splash (w, h);
    }
}
#endif

static t_stat vga_reset (DEVICE *dptr)
{
uint32 i, w, h;
(void) dptr;
vga_resize_pending = FALSE;
vga_fs_retry_stage = 0u;
alpha_fb_hotkey_reset (&vga_fb_hotkey);
vga_paste_clear ();
vga_init_pci_cfg ();
memset (vga_regs, 0, sizeof (vga_regs));
memset (vga_crtc, 0, sizeof (vga_crtc));
memset (vga_seq, 0, sizeof (vga_seq));
memset (vga_gr, 0, sizeof (vga_gr));
memset (vga_attr, 0, sizeof (vga_attr));
memset (vga_planes, 0, sizeof (vga_planes));
memset (vga_latch, 0, sizeof (vga_latch));
memset (vga_mmio_regs, 0, sizeof (vga_mmio_regs));
vga_seq[2] = 0x0Fu;
vga_gr[8] = 0xFFu;
for (i = 0; i < 16u; i++)
    vga_attr[i] = (uint8) i;
vga_attr[0x12] = 0x0Fu;
vga_attr_idx = 0;
vga_attr_flip = FALSE;
vga_dac_mask = 0xFFu;
/* OS QUIRK (NetBSD tga_init / OpenBSD tga_getdevconfig): reads GREV (0x54) and VHCR/VVCR/VVVR at attach; panics ("TGA Revision not recognized") if 0. */
if (vga_model_idx == VGA_MODEL_PBXGA) {
#ifdef ALPHA_CLIPPER
    vga_mmio_regs[0x64u >> 2] = (40u << 21) | (34u << 14) | (6u << 9) | 0x100u; /* VHCR: 1024px */
    vga_mmio_regs[0x68u >> 2] = (29u << 22) | (6u << 16) | (3u << 11) | 0x300u; /* VVCR: 768 lines */
#else
    vga_mmio_regs[0x64u >> 2] = 0xA0u;  /* VHCR: 640px (160 * 4) */
    vga_mmio_regs[0x68u >> 2] = 0x1E0u; /* VVCR: 480 lines */
#endif
    vga_mmio_regs[0x6Cu >> 2] = 1u;     /* VVVR: video valid */
    vga_mmio_regs[0x54u >> 2] = 0x03u;  /* GREV (0x54): TGA1 rev 3 */
    }
vga_misc_out = 0x67u;
vga_dac_wr_idx = 0;
vga_dac_rd_idx = 0;
vga_status_flip = 0;
vga_lfb_written = FALSE;
vga_splash_active = FALSE;
tga_active = FALSE;
vga_vram_writes = 0u;
vga_mark_dirty_all ();
vga_cmap_dirty = TRUE;
#ifdef ALPHA_CLIPPER
pyxis_set_pci_irq (vga_cfg[0x3C], 12u, &vga_asserted_irq, FALSE);
#elif defined(ALPHA_ALCOR)
pyxis_set_pci_irq (vga_cfg[0x3C], 16u, &vga_asserted_irq, FALSE);
#else
pyxis_set_pci_irq (vga_cfg[0x3C], 22u, &vga_asserted_irq, FALSE);
#endif
/* Populate S3 Trio64/ViRGE Chip ID CRTC registers 0x2D..0x30 */
vga_crtc[0x2D] = vga_cfg[0x01];
vga_crtc[0x2E] = vga_cfg[0x02];
vga_crtc[0x2F] = vga_cfg[0x03];
vga_crtc[0x30] = (vga_model_idx == VGA_MODEL_S3VIRGE)? 0xE1u: 0xE1u;
for (i = 0; i < 256u; i++) {
    if (i < 16u) {
        uint32 rgb = vga_text_pal[i];
        vga_dac[i * 3u + 0] = (uint8) (((rgb >> 16) & 0xFFu) >> 2);
        vga_dac[i * 3u + 1] = (uint8) (((rgb >> 8) & 0xFFu) >> 2);
        vga_dac[i * 3u + 2] = (uint8) ((rgb & 0xFFu) >> 2);
        }
    else {
        vga_dac[i * 3u + 0] = (uint8) (i >> 2);
        vga_dac[i * 3u + 1] = (uint8) (i >> 2);
        vga_dac[i * 3u + 2] = (uint8) (i >> 2);
        }
    tga_cmap[i] = (i << 16) | (i << 8) | i;
    }
tga_dac_wr_idx = tga_dac_wr_rgb = 0u;
tga_dac_rd_idx = tga_dac_rd_rgb = 0u;
tga_dac_mask = 0xFFu;
tga_cur_cmap[0] = 0x000000u; tga_cur_cmap[1] = 0x000000u;
tga_cur_cmap[2] = 0xFFFFFFu; tga_cur_cmap[3] = 0xFFFFFFu;
tga_coc_wr_idx = tga_coc_wr_rgb = 0u;
tga_coc_rd_idx = tga_coc_rd_rgb = 0u;
memset (tga_bt485_cmd, 0, sizeof (tga_bt485_cmd));
memset (tga_bt485_cur_ram, 0, sizeof (tga_bt485_cur_ram));
tga_bt485_cur_x = tga_bt485_cur_y = 0u;
tga_epsr_reg = 0u;
tga_fore = 0xFFFFFFFFu; tga_back = 0u; tga_planemask = 0xFFFFFFFFu;
tga_pmask_persist = 0xFFFFFFFFu; tga_pmask_oneshot = 0xFFFFFFFFu;
tga_mode = 0u; tga_rop = 3u; tga_address = 0u; tga_data = 0xFFFFFFFFu; tga_dma_base = 0u;
tga_bres1 = 0u; tga_bres2 = 0u; tga_bres3 = 0u; tga_bres_cnt = 0u; tga_bres_rem = 0u;
tga_pixelshift = 0; tga_bres_err = 0; tga_copy_phase = 0u;
tga_modes_lo = 0u; tga_modes_hi = 0u; tga_log_cnt = 0u;
memset (tga_block_color, 0, sizeof (tga_block_color));
memset (tga_copy_buf, 0, sizeof (tga_copy_buf));
memset (tga_copy_res, 0, sizeof (tga_copy_res));
memset (tga_log, 0, sizeof (tga_log));
vga_cur_x = vga_prev_cur_x = -100;
vga_cur_y = vga_prev_cur_y = -100;
vga_prev_cur_en = FALSE;
vga_get_dims (&w, &h);
#ifdef USE_SIM_VIDEO
if (vga_vid_open && (!alpha_vga_enabled () || !vga_window_en)) {
    vid_close ();
    vga_vid_open = FALSE;
    vga_resize_pending = FALSE;
    vga_fs_retry_stage = 0u;
    alpha_fb_hotkey_reset (&vga_fb_hotkey);
    }
if (alpha_vga_enabled () && vga_window_en && !vga_vid_open)
    vga_open_window (w, h);
#endif
if (!alpha_vga_enabled ())
    sim_cancel (&vga_unit);
else {
    vga_last_active_ms = sim_os_msec ();
    vga_poll_us = ALPHA_SLEEP_FB_ACTIVE_US;
    sim_activate_after (&vga_unit, ALPHA_SLEEP_FB_ACTIVE_US);
    }
return SCPE_OK;
}

/* OS QUIRK (NetBSD tga0 / OpenBSD tga0): SET VGA PBXGA must reset MMIO defaults (GREV/VHCR/VVCR/VVVR) via vga_reset(). */
static t_stat vga_set_model (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 i;
(void) uptr; (void) desc;
if (cptr != NULL && *cptr != 0) {
    for (i = 0; i < VGA_NUM_MODELS; i++) {
        if (strcmp (cptr, vga_models[i].cli_name) == 0) {
            vga_model_idx = i;
            return vga_reset (&vga_dev);
            }
        }
    return SCPE_ARG;
    }
if (val >= 0 && (uint32) val < VGA_NUM_MODELS) {
    vga_model_idx = (uint32) val;
    return vga_reset (&vga_dev);
    }
return SCPE_ARG;
}

static t_stat vga_show_model (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
const VGA_MODEL_INFO *m = &vga_models[vga_model_idx];
(void) uptr; (void) val; (void) desc;
fprintf (st, "%s (%s)", m->cli_name, m->desc);
return SCPE_OK;
}

static t_stat vga_set_display (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
vga_window_en = (val != 0);
return vga_reset (&vga_dev);
}

static t_stat vga_set_fullscreen (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
vga_fullscreen_wanted = (val != 0);
vga_fs_retry_stage = 0u;
#ifdef USE_SIM_VIDEO
if (vga_vid_open)
    vid_set_fullscreen (vga_fullscreen_wanted);
alpha_macos_menu_set_fullscreen (vga_fullscreen_wanted ? 1 : 0);
#endif
return SCPE_OK;
}

static t_stat vga_show_fullscreen (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "fullscreen=%s", vga_fullscreen_wanted ? "ON" : "OFF");
return SCPE_OK;
}

static t_stat vga_set_stretch (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
int want = (val != 0) ? 1 : 0;
int prev;
(void) uptr; (void) cptr; (void) desc;
prev = atomic_exchange_explicit (&vga_stretch_wanted, want, memory_order_acq_rel);
#ifdef USE_SIM_VIDEO
if (vga_vid_open && prev != want) {
    uint32 w, h;
    if (vga_fs_retry_stage == 0u)
        vga_fullscreen_wanted = vid_is_fullscreen () ? TRUE : FALSE;
    vid_close ();
    vga_vid_open = FALSE;
    vga_resize_pending = FALSE;
    vga_get_dims (&w, &h);
    if (alpha_vga_enabled () && vga_window_en)
        vga_open_window (w, h);
    }
#else
(void) prev;
#endif
return SCPE_OK;
}

static t_stat vga_show_stretch (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
t_bool on = atomic_load_explicit (&vga_stretch_wanted, memory_order_acquire) ? TRUE : FALSE;
(void) uptr; (void) val; (void) desc;
fprintf (st, "stretch=%s", on ? "ON" : "OFF");
return SCPE_OK;
}

static t_stat vga_set_console (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
vga_console_graphics = (val != 0);
return SCPE_OK;
}

static t_stat vga_show_console (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
if (vga_console_graphics)
    fprintf (st, "console=graphics%s", alpha_vga_enabled () ? "" : " (VGA disabled)");
else
    fprintf (st, "console=serial");
return SCPE_OK;
}

t_bool alpha_vga_console_graphics (void)
{
return alpha_vga_enabled () && vga_console_graphics;
}

void alpha_vga_set_console_graphics (t_bool en)
{
vga_console_graphics = en;
}

static t_stat vga_set_capture (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
vga_capture_en = (val != 0);
#ifdef USE_SIM_VIDEO
if (vga_vid_open) {
    vid_close ();
    vga_vid_open = FALSE;
    }
#endif
return vga_reset (&vga_dev);
}

static t_stat vga_show_display (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 w, h;
(void) uptr; (void) val; (void) desc;
vga_get_dims (&w, &h);
#ifdef USE_SIM_VIDEO
fprintf (st, "%s %ux%u %s (%s, fullscreen=%s, SDL2 available, %u VRAM writes)",
         vga_window_en? "WINDOW": "HEADLESS", w, h,
         vga_models[vga_model_idx].cli_name,
         vga_capture_en? "CAPTURE": "NOCAPTURE",
         vga_fullscreen_wanted? "ON": "OFF",
         vga_vram_writes);
#else
fprintf (st, "HEADLESS %ux%u %s (fullscreen=%s, compiled without USE_SIM_VIDEO, %u VRAM writes)",
         w, h, vga_models[vga_model_idx].cli_name,
         vga_fullscreen_wanted? "ON": "OFF",
         vga_vram_writes);
#endif
return SCPE_OK;
}

static t_stat vga_show_screen (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 row, col;
(void) uptr; (void) val; (void) desc;
fprintf (st, "\n");
for (row = 0; row < 25u; row++) {
    char line[81];
    uint32 last = 0;
    for (col = 0; col < 80u; col++) {
        uint8 ch = vga_fb[0x18000u + (row * 80u + col) * 2u];
        char c = (ch >= 0x20u && ch <= 0x7Eu)? (char) ch: ' ';
        line[col] = c;
        if (c != ' ')
            last = col + 1u;
        }
    line[last] = '\0';
    fprintf (st, "%02u|%s\n", row, line);
    }
return SCPE_OK;
}

static const char *vga_description (DEVICE *dptr)
{
(void) dptr;
return "Selectable PCI Graphics (S3 Trio64/ViRGE/PBXGA-AA/ATI Mach64/Matrox Millennium/PowerStorm 4D40T, PCI1 slot 12)";
}

static t_stat vga_dump_ppm (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
FILE *f;
uint32 w, h, x, y;
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == 0)
    return SCPE_ARG;
vga_get_dims (&w, &h);
f = fopen (cptr, "wb");
if (f == NULL)
    return SCPE_OPENERR;
fprintf (f, "P6\n%u %u\n255\n", w, h);
{
t_bool text_mode = !vga_is_pbxga_active () &&
                   ((vga_gr[6] & 1u) == 0u) && !vga_lfb_written;
t_bool planar_mode = vga_is_planar ();
uint32 start_addr = (((uint32) vga_crtc[0x0C]) << 8) | vga_crtc[0x0D];
uint32 pstride = (vga_crtc[0x13] != 0u)? ((uint32) vga_crtc[0x13] * 2u): 80u;
uint8 cpe = vga_attr[0x12] & 0x0Fu;
for (y = 0; y < h; y++) {
    for (x = 0; x < w; x++) {
        uint8 r = 0, g = 0, b = 0;
        if (text_mode) {
            uint32 row = y >> 4, gly = y & 15u, col = x >> 3;
            uint32 cell = row * 80u + col;
            uint8 ch = vga_fb[0x18000u + cell * 2u];
            uint8 attr = vga_fb[0x18000u + cell * 2u + 1u];
            uint8 bits = (ch >= 0x20u && ch <= 0x7Fu)? vga_font_8x16[ch - 0x20u][gly]: 0u;
            uint32 rgb = vga_text_pal[(bits & (0x80u >> (x & 7u)))? (attr & 0x0Fu): ((attr >> 4) & 0x0Fu)];
            r = (uint8) ((rgb >> 16) & 0xFFu);
            g = (uint8) ((rgb >> 8) & 0xFFu);
            b = (uint8) (rgb & 0xFFu);
            }
        else if (planar_mode) {
            uint32 a = (start_addr + y * pstride + (x >> 3)) & 0xFFFFu;
            uint8 sh = (uint8) (7u - (x & 7u));
            uint8 idx4 = (uint8) ((((vga_planes[0][a] >> sh) & 1u) |
                                   (((vga_planes[1][a] >> sh) & 1u) << 1) |
                                   (((vga_planes[2][a] >> sh) & 1u) << 2) |
                                   (((vga_planes[3][a] >> sh) & 1u) << 3)) & cpe);
            uint8 didx = vga_attr_to_dac (idx4);
            uint8 r6 = vga_dac[didx * 3u + 0u] & 0x3Fu;
            uint8 g6 = vga_dac[didx * 3u + 1u] & 0x3Fu;
            uint8 b6 = vga_dac[didx * 3u + 2u] & 0x3Fu;
            r = (uint8) ((r6 << 2) | (r6 >> 4));
            g = (uint8) ((g6 << 2) | (g6 >> 4));
            b = (uint8) ((b6 << 2) | (b6 >> 4));
            }
        else if (vga_is_pbxga_active ()) {
            uint32 stride = vga_pbxga_stride ();
            uint32 off = 0x200000u + vga_pbxga_vbase () + y * stride + x;
            uint8 idx = (off < VGA_FB_SIZE)? vga_fb[off]: 0u;
            uint32 rgb = tga_cmap[idx & tga_dac_mask];
            if ((tga_bt485_cmd[2] & 0x03u) != 0u) {
                t_bool cur_64 = (tga_bt485_cmd[3] & 0x04u) != 0u;
                int32 cur_sz = cur_64? 64: 32;
                uint32 cur_bpr = cur_64? 8u: 4u;
                uint32 cur_p1 = cur_64? 512u: 128u;
                int32 cx = (int32) tga_bt485_cur_x - cur_sz;
                int32 cy = (int32) tga_bt485_cur_y - cur_sz;
                if ((int32) x >= cx && (int32) x < cx + cur_sz &&
                    (int32) y >= cy && (int32) y < cy + cur_sz) {
                    uint32 crow = (uint32) ((int32) y - cy);
                    uint32 col = (uint32) ((int32) x - cx);
                    uint8 p0 = (tga_bt485_cur_ram[crow * cur_bpr + (col >> 3)] >> (7u - (col & 7u))) & 1u;
                    uint8 p1 = (tga_bt485_cur_ram[cur_p1 + crow * cur_bpr + (col >> 3)] >> (7u - (col & 7u))) & 1u;
                    uint8 cidx = (uint8) ((p1 << 1) | p0);
                    uint8 cur_mode = tga_bt485_cmd[2] & 0x03u;
                    /* Brooktree Bt485 CMD2<1:0> (CR21:CR20):
                     *   0x01 = Three-color (00=trans, 01=CC1, 10=CC2, 11=CC3)
                     *   0x02 = Windows/PM (00=CC1, 01=CC2, 10=trans, 11=complement)
                     *   0x03 = X-Windows (00/01=trans, 10=CC1, 11=CC2) */
                    if (cur_mode == 0x02u) {
                        if (cidx == 0u) rgb = tga_cur_cmap[1];
                        else if (cidx == 1u) rgb = tga_cur_cmap[2];
                        else if (cidx == 3u) rgb ^= 0xFFFFFFu;
                        }
                    else if (cur_mode == 0x03u) {
                        if (cidx >= 2u)
                            rgb = tga_cur_cmap[cidx - 1u];
                        }
                    else if (cidx != 0u)
                        rgb = tga_cur_cmap[cidx];
                    }
                }
            r = (uint8) ((rgb >> 16) & 0xFFu);
            g = (uint8) ((rgb >> 8) & 0xFFu);
            b = (uint8) (rgb & 0xFFu);
            }
        else {
            uint8 idx = vga_fb[y * w + x];
            uint8 r6 = vga_dac[idx * 3u + 0u] & 0x3Fu;
            uint8 g6 = vga_dac[idx * 3u + 1u] & 0x3Fu;
            uint8 b6 = vga_dac[idx * 3u + 2u] & 0x3Fu;
            r = (uint8) ((r6 << 2) | (r6 >> 4));
            g = (uint8) ((g6 << 2) | (g6 >> 4));
            b = (uint8) ((b6 << 2) | (b6 >> 4));
            }
        fputc (r, f);
        fputc (g, f);
        fputc (b, f);
        }
    }
}
fclose (f);
{
    uint32 li;
    sim_messagef (SCPE_OK, "VGA_DUMP %ux%u writes=%u VHCR=0x%X VVCR=0x%X VBA=0x%X MODE=0x%X modes_lo=0x%llX modes_hi=0x%llX dac_mask=0x%02X bt485(c2=%02X,c3=%02X,x=%u,y=%u) cmap0..3=%06X,%06X,%06X,%06X\n",
                  w, h, vga_vram_writes, vga_mmio_regs[0x64u >> 2], vga_mmio_regs[0x68u >> 2],
                  vga_mmio_regs[0x58u >> 2], vga_mmio_regs[0x30u >> 2],
                  (unsigned long long) tga_modes_lo, (unsigned long long) tga_modes_hi,
                  tga_dac_mask, tga_bt485_cmd[2], tga_bt485_cmd[3],
                  tga_bt485_cur_x, tga_bt485_cur_y,
                  tga_cmap[0], tga_cmap[1], tga_cmap[2], tga_cmap[3]);
    for (li = 0; li < tga_log_cnt; li++)
        sim_messagef (SCPE_OK, "  TGA_LOG[%u]: mode=0x%02X foff=0x%06X val=0x%08X extra=0x%08X\n",
                      li, tga_log[li].mode, tga_log[li].foff, tga_log[li].val, tga_log[li].extra);
}
return SCPE_OK;
}

static t_stat vga_set_testkey (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) val; (void) cptr; (void) desc;
#ifdef USE_SIM_VIDEO
kbd_send_sim_key (SIM_KEY_R, SIM_KEYPRESS_DOWN);
kbd_send_sim_key (SIM_KEY_R, SIM_KEYPRESS_UP);
kbd_send_sim_key (SIM_KEY_O, SIM_KEYPRESS_DOWN);
kbd_send_sim_key (SIM_KEY_O, SIM_KEYPRESS_UP);
kbd_send_sim_key (SIM_KEY_O, SIM_KEYPRESS_DOWN);
kbd_send_sim_key (SIM_KEY_O, SIM_KEYPRESS_UP);
kbd_send_sim_key (SIM_KEY_T, SIM_KEYPRESS_DOWN);
kbd_send_sim_key (SIM_KEY_T, SIM_KEYPRESS_UP);
#endif
return SCPE_OK;
}

static MTAB vga_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "MODEL", "MODEL",
      &vga_set_model, &vga_show_model, NULL, "Select or display PCI graphics model" },
    { MTAB_XTD|MTAB_VDV, VGA_MODEL_S3TRIO64,   NULL, "S3TRIO64",   &vga_set_model, NULL, NULL, "S3 Trio64V+ (5333:8811)" },
    { MTAB_XTD|MTAB_VDV, VGA_MODEL_S3VIRGE,    NULL, "S3VIRGE",    &vga_set_model, NULL, NULL, "S3 ViRGE (5333:5631)" },
    { MTAB_XTD|MTAB_VDV, VGA_MODEL_PBXGA,      NULL, "PBXGA",      &vga_set_model, NULL, NULL, "DEC PBXGA-AA / ZLXp-E1 TGA (1011:0004)" },
    { MTAB_XTD|MTAB_VDV, VGA_MODEL_MACH64,     NULL, "MACH64",     &vga_set_model, NULL, NULL, "ATI Mach64 CT (1002:4354)" },
    { MTAB_XTD|MTAB_VDV, VGA_MODEL_MILLENNIUM, NULL, "MILLENNIUM", &vga_set_model, NULL, NULL, "Matrox Millennium 2064W / PowerStorm 3D10 (102B:0519)" },
    { MTAB_XTD|MTAB_VDV, VGA_MODEL_4D40T,      NULL, "4D40T",      &vga_set_model, NULL, NULL, "Digital PowerStorm 4D40T (1091:0020)" },
    { MTAB_XTD|MTAB_VDV, 0, "DISPLAY", NULL,
      NULL, &vga_show_display, NULL, "Show video window status" },
    { MTAB_XTD|MTAB_VDV, 0, "CONSOLE", NULL,
      NULL, &vga_show_console, NULL, "Show SRM console mode (serial|graphics)" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "GRAPHICS",
      &vga_set_console, NULL, NULL, "Advertise SRM CTB Type 4 graphics console (ctb_term_type=3)" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "SERIAL",
      &vga_set_console, NULL, NULL, "Advertise SRM CTB Type 4 serial console (ctb_term_type=2, default)" },
    { MTAB_XTD|MTAB_VDV, 0, "SCREEN", NULL,
      NULL, &vga_show_screen, NULL, "Display 80x25 VGA text screen buffer" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "WINDOW",
      &vga_set_display, NULL, NULL, "Enable SDL2 display window via sim_video" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "HEADLESS",
      &vga_set_display, NULL, NULL, "Use headless framebuffer (no GUI window)" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "FULLSCREEN",
      &vga_set_fullscreen, NULL, NULL, "Enable native fullscreen mode" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOFULLSCREEN",
      &vga_set_fullscreen, NULL, NULL, "Disable native fullscreen mode" },
    { MTAB_XTD|MTAB_VDV, 0, "FULLSCREEN", NULL,
      NULL, &vga_show_fullscreen, NULL, "Show fullscreen state" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "STRETCH",
      &vga_set_stretch, NULL, NULL, "Stretch image to fill window/screen" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOSTRETCH",
      &vga_set_stretch, NULL, NULL, "Preserve aspect ratio (default)" },
    { MTAB_XTD|MTAB_VDV, 0, "STRETCH", NULL,
      NULL, &vga_show_stretch, NULL, "Show stretch-to-fill state" },
    { MTAB_XTD|MTAB_VDV, 1, NULL, "CAPTURE",
      &vga_set_capture, NULL, NULL, "Capture mouse/keyboard in SDL2 window" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, NULL, "DUMP",
      &vga_dump_ppm, NULL, NULL, "Dump current framebuffer to PPM file" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "TESTKEY",
      &vga_set_testkey, NULL, NULL, "Inject synthetic 'root' keystrokes" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "NOCAPTURE",
      &vga_set_capture, NULL, NULL, "Do not capture mouse/keyboard" },
    { MTAB_XTD|MTAB_VDV, 0, "PCI1 slot 12 (up to 8MB VRAM)", NULL,
      NULL, NULL, NULL, "Display PCI location and VRAM" },
    { 0 }
    };

static DEBTAB vga_debug[] = {
    { "REG",   0x0001, "VGA/TGA register accesses" },
    { "COPY",  0x0002, "TGA COPY/COPY64/PIXELSHIFT operations" },
    { "BT485", 0x0004, "Bt485 RAMDAC cursor control writes" },
    { "VRAM",  0x0008, "Sampled VGA/TGA VRAM writes" },
    { 0 }
    };

static REG vga_reg[] = {
    { DRDATA (MODEL, vga_model_idx, 4) },
    { FLDATA (WINDOW, vga_window_en, 0) },
    { FLDATA (FULLSCREEN, vga_fullscreen_wanted, 0) },
    { FLDATA (CAPTURE, vga_capture_en, 0) },
    { FLDATA (GRAPHICS, vga_console_graphics, 0) },
    { DRDATA (VRAM_WRITES, vga_vram_writes, 32) },
    { HRDATA (MISC, vga_misc_out, 8) },
    { DRDATA (CUR_X, vga_cur_x, 32) },
    { DRDATA (CUR_Y, vga_cur_y, 32) },
    { HRDATA (BT485_CMD2, tga_bt485_cmd[2], 8) },
    { DRDATA (BT485_X, tga_bt485_cur_x, 16) },
    { DRDATA (BT485_Y, tga_bt485_cur_y, 16) },
    { HRDATA (KBD_CCB, kbd8042.ccb, 8) },
    { DRDATA (KBD_SET, kbd8042.kbd_scancode_set, 8) },
    { NULL }
    };

DEVICE vga_dev = {
    "VGA", &vga_unit, vga_reg, vga_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &vga_reset,
    NULL, NULL, NULL,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DISPLAY | DEV_DEBUG, /* Disabled by default; SET VGA ENABLE */
    0, vga_debug, NULL, NULL, NULL, NULL, NULL, &vga_description
    };

t_bool alpha_vga_enabled (void)
{
return !(vga_dev.flags & DEV_DIS) && !(vga_unit.flags & UNIT_DIS);
}

static t_bool kbd_is_enabled (void)
{
if (kbd_unit.flags & UNIT_DIS)
    return FALSE;
return !(kbd_dev.flags & DEV_DIS) || alpha_vga_enabled ();
}

static t_stat vga_svc (UNIT *uptr)
{
t_bool work_done = FALSE;
vga_input_event = FALSE;
#ifdef USE_SIM_VIDEO
vga_service_close ();
if (stop_cpu)
    return SCPE_OK;
#endif
if (alpha_vga_enabled ()) {
    uint32 w, h;
    t_bool cur_en = vga_is_pbxga_active () && ((tga_bt485_cmd[2] & 0x03u) != 0u);
    t_bool cur_64 = (tga_bt485_cmd[3] & 0x04u) != 0u;
    int32 cur_sz = cur_64? 64: 32;
    uint32 cur_bpr = cur_64? 8u: 4u;
    uint32 cur_p1 = cur_64? 512u: 128u;
    if (cur_en) {
        vga_cur_x = (int32) tga_bt485_cur_x - cur_sz;
        vga_cur_y = (int32) tga_bt485_cur_y - cur_sz;
        }
    if (vga_vid_open) {
        kbd_poll_video ();
#ifdef USE_SIM_VIDEO
        vga_poll_macos_menu ();
        vga_paste_tick ();
#endif
        }
    vga_get_dims (&w, &h);
#ifdef USE_SIM_VIDEO
    if (vga_vid_open && vga_fs_retry_stage != 0u) {
        if (!vga_fullscreen_wanted) {
            vga_fs_retry_stage = 0u;
            }
        else {
            uint32 elapsed = (uint32) (sim_os_msec () - vga_fs_retry_base_ms);
            if (vga_fs_retry_stage == 1u && elapsed >= VGA_FS_RETRY1_MS) {
                if (!vid_is_fullscreen ())
                    vid_set_fullscreen (TRUE);
                vga_fs_retry_stage = 2u;
                }
            else if (vga_fs_retry_stage == 2u && elapsed >= VGA_FS_RETRY2_MS) {
                if (!vid_is_fullscreen ())
                    vid_set_fullscreen (TRUE);
                vga_fs_retry_stage = 0u;
                }
            }
        }
    if (vga_vid_open) {
        if (w == vga_vid_w && h == vga_vid_h) {
            vga_resize_pending = FALSE;
            }
        else {
            uint32 now = sim_os_msec ();
            if (!vga_resize_pending || w != vga_resize_w || h != vga_resize_h) {
                vga_resize_pending = TRUE;
                vga_resize_w = w;
                vga_resize_h = h;
                vga_resize_since_ms = now;
                }
            else if ((uint32) (now - vga_resize_since_ms) >= VGA_RESIZE_DEBOUNCE_MS) {
                if (vga_fs_retry_stage == 0u)
                    vga_fullscreen_wanted = vid_is_fullscreen () ? TRUE : FALSE;
                vid_close ();
                vga_vid_open = FALSE;
                vga_resize_pending = FALSE;
                }
            }
        }
    if (vga_window_en && !vga_vid_open)
        vga_open_window (w, h);
    if (vga_splash_active && (vga_vram_writes > 0u || vga_lfb_written)) {
        vga_splash_active = FALSE;
        vga_mark_dirty_all ();
        }
    if (vga_vid_open && !vga_splash_active) {
        uint32 y, span = 0;
        t_bool any = FALSE;
        t_bool text_mode = !vga_is_pbxga_active () &&
                           ((vga_gr[6] & 1u) == 0u) && !vga_lfb_written;
        if (vga_cmap_dirty || !vga_lut_valid) {
            uint32 ci;
            for (ci = 0; ci < 16u; ci++) {
                uint32 rgb = vga_text_pal[ci];
                vga_text_lut[ci] = vid_map_rgb ((uint8) (rgb >> 16), (uint8) (rgb >> 8), (uint8) rgb);
                }
            for (ci = 0; ci < 4u; ci++) {
                uint32 rgb = tga_cur_cmap[ci];
                tga_cur_lut[ci] = vid_map_rgb ((uint8) (rgb >> 16), (uint8) (rgb >> 8), (uint8) rgb);
                }
            for (ci = 0; ci < 256u; ci++) {
                uint32 rgb = tga_cmap[ci & tga_dac_mask];
                uint8 r6 = vga_dac[ci * 3u + 0u] & 0x3Fu;
                uint8 g6 = vga_dac[ci * 3u + 1u] & 0x3Fu;
                uint8 b6 = vga_dac[ci * 3u + 2u] & 0x3Fu;
                uint8 r = (uint8) ((r6 << 2) | (r6 >> 4));
                uint8 g = (uint8) ((g6 << 2) | (g6 >> 4));
                uint8 b = (uint8) ((b6 << 2) | (b6 >> 4));
                tga_cmap_lut[ci] = vid_map_rgb ((uint8) (rgb >> 16), (uint8) (rgb >> 8), (uint8) rgb);
                vga_dac_lut[ci] = vid_map_rgb (r, g, b);
                }
            vga_lut_valid = TRUE;
            }
        if (cur_en != vga_prev_cur_en ||
            (cur_en && (vga_cur_x != vga_prev_cur_x || vga_cur_y != vga_prev_cur_y))) {
            int32 r;
            for (r = 0; r < 64; r++) {
                if (vga_prev_cur_en && vga_prev_cur_y + r >= 0 && vga_prev_cur_y + r < (int32) h)
                    vga_mark_dirty_row ((uint32) (vga_prev_cur_y + r));
                if (cur_en && vga_cur_y + r >= 0 && vga_cur_y + r < (int32) h)
                    vga_mark_dirty_row ((uint32) (vga_cur_y + r));
                }
            vga_prev_cur_x = vga_cur_x;
            vga_prev_cur_y = vga_cur_y;
            vga_prev_cur_en = cur_en;
            if (!vga_capture_en && cur_en)
                vid_set_cursor_position (vga_cur_x, vga_cur_y);
            }
        if (vga_any_dirty || vga_cmap_dirty) {
        for (y = 0; y < h; y++) {
            if (vga_dirty[y] || vga_cmap_dirty) {
                uint32 x;
                uint32 *dst = &vga_scan_buf[y * w];
                if (text_mode) {
                    uint32 row = y >> 4;
                    uint32 gly = y & 15u;
                    uint16 cur_pos = (uint16) (((uint16) vga_crtc[0x0E] << 8) | vga_crtc[0x0F]);
                    uint8 cur_start = vga_crtc[0x0A] & 0x1Fu;
                    uint8 cur_end = vga_crtc[0x0B] & 0x1Fu;
                    t_bool cur_vis = ((vga_crtc[0x0A] & 0x20u) == 0u) && (gly >= cur_start && gly <= cur_end);
                    for (x = 0; x < 80u; x++) {
                        uint32 cell = row * 80u + x;
                        uint8 ch = vga_fb[0x18000u + cell * 2u];
                        uint8 attr = vga_fb[0x18000u + cell * 2u + 1u];
                        uint32 fg = vga_text_lut[attr & 0x0Fu];
                        uint32 bg = vga_text_lut[(attr >> 4) & 0x0Fu];
                        uint8 bits = (ch >= 0x20u && ch <= 0x7Fu)? vga_font_8x16[ch - 0x20u][gly]: 0u;
                        uint32 c;
                        if (cur_vis && cell == cur_pos)
                            bits = 0xFFu;
                        for (c = 0; c < 8u; c++) {
                            dst[x * 8u + c] = (bits & (0x80u >> c))? fg: bg;
                            }
                        }
                    }
                else /* OS QUIRK (NetBSD tga_init / OpenBSD tga_getdevconfig): reads GREV (0x54) and VHCR/VVCR/VVVR at attach; panics ("TGA Revision not recognized") if 0. */
if (vga_is_pbxga_active ()) {
                    uint32 stride = vga_pbxga_stride ();
                    uint32 roff = 0x200000u + vga_pbxga_vbase () + y * stride;
                    const uint8 *src = (roff + w <= VGA_FB_SIZE)? &vga_fb[roff]: &vga_fb[0x200000u];
                    for (x = 0; x < w; x++)
                        dst[x] = tga_cmap_lut[src[x]];
                    if (cur_en && (int32) y >= vga_cur_y && (int32) y < vga_cur_y + cur_sz) {
                        uint8 cur_mode = tga_bt485_cmd[2] & 0x03u;
                        uint32 crow = (uint32) ((int32) y - vga_cur_y);
                        uint32 col;
                        for (col = 0; col < (uint32) cur_sz; col++) {
                            int32 sx = vga_cur_x + (int32) col;
                            if (sx >= 0 && sx < (int32) w) {
                                uint8 p0 = (tga_bt485_cur_ram[crow * cur_bpr + (col >> 3)] >> (7u - (col & 7u))) & 1u;
                                uint8 p1 = (tga_bt485_cur_ram[cur_p1 + crow * cur_bpr + (col >> 3)] >> (7u - (col & 7u))) & 1u;
                                uint8 cidx = (uint8) ((p1 << 1) | p0);
                                /* Brooktree Bt485 CMD2<1:0> (CR21:CR20):
                                 *   0x01 = Three-color (00=trans, 01=CC1, 10=CC2, 11=CC3)
                                 *   0x02 = Windows/PM (00=CC1, 01=CC2, 10=trans, 11=complement)
                                 *   0x03 = X-Windows (00/01=trans, 10=CC1, 11=CC2) */
                                if (cur_mode == 0x02u) {
                                    if (cidx == 0u)
                                        dst[sx] = tga_cur_lut[1];
                                    else if (cidx == 1u)
                                        dst[sx] = tga_cur_lut[2];
                                    else if (cidx == 3u) {
                                        uint32 inv = tga_cmap[src[sx] & tga_dac_mask] ^ 0xFFFFFFu;
                                        dst[sx] = vid_map_rgb ((uint8) (inv >> 16), (uint8) (inv >> 8), (uint8) inv);
                                        }
                                    }
                                else if (cur_mode == 0x03u) {
                                    if (cidx >= 2u)
                                        dst[sx] = tga_cur_lut[cidx - 1u];
                                    }
                                else if (cidx != 0u)
                                    dst[sx] = tga_cur_lut[cidx];
                                }
                            }
                        }
                    }
                else if (vga_is_planar ()) {
                    uint32 start_addr = (((uint32) vga_crtc[0x0C]) << 8) | vga_crtc[0x0D];
                    uint32 pstride = (vga_crtc[0x13] != 0u)? ((uint32) vga_crtc[0x13] * 2u): 80u;
                    uint8 cpe = vga_attr[0x12] & 0x0Fu;
                    uint32 bx, bcnt = w >> 3;
                    for (bx = 0; bx < bcnt; bx++) {
                        uint32 a = (start_addr + y * pstride + bx) & 0xFFFFu;
                        uint8 p0 = vga_planes[0][a], p1 = vga_planes[1][a];
                        uint8 p2 = vga_planes[2][a], p3 = vga_planes[3][a];
                        uint32 bit;
                        for (bit = 0; bit < 8u; bit++) {
                            uint8 sh = (uint8) (7u - bit);
                            uint8 idx4 = (uint8) ((((p0 >> sh) & 1u) |
                                                   (((p1 >> sh) & 1u) << 1) |
                                                   (((p2 >> sh) & 1u) << 2) |
                                                   (((p3 >> sh) & 1u) << 3)) & cpe);
                            dst[bx * 8u + bit] = vga_dac_lut[vga_attr_to_dac (idx4)];
                            }
                        }
                    }
                else {
                    const uint8 *src = &vga_fb[y * w];
                    for (x = 0; x < w; x++)
                        dst[x] = vga_dac_lut[src[x]];
                    }
                vga_dirty[y] = FALSE;
                span++;
                any = TRUE;
                }
            else if (span > 0u) {
                vid_draw (0, (int32) (y - span), (int32) w, (int32) span, &vga_scan_buf[(y - span) * w]);
                span = 0u;
                }
            }
        if (span > 0u)
            vid_draw (0, (int32) (h - span), (int32) w, (int32) span, &vga_scan_buf[(h - span) * w]);
        vga_any_dirty = FALSE;
        vga_cmap_dirty = FALSE;
        if (any) {
            vid_refresh ();
            work_done = TRUE;
            }
        }
        }
#endif
    if (vga_model_idx == VGA_MODEL_PBXGA && (vga_mmio_regs[0x7Cu >> 2] & 0x10000u)) {
        vga_mmio_regs[0x7Cu >> 2] |= 1u;
#ifdef ALPHA_CLIPPER
        pyxis_set_pci_irq (vga_cfg[0x3C], 12u, &vga_asserted_irq, TRUE);
#elif defined(ALPHA_ALCOR)
        pyxis_set_pci_irq (vga_cfg[0x3C], 16u, &vga_asserted_irq, TRUE);
#else
        pyxis_set_pci_irq (vga_cfg[0x3C], 22u, &vga_asserted_irq, TRUE);
#endif
        }
    if (alpha_periph_sleep_enabled ()) {
        uint32 now = sim_os_msec ();
        t_bool active;
        uint32 next_us;
        if (work_done || vga_input_event ||
            (vga_vid_open && (vga_any_dirty || vga_cmap_dirty)) ||
            vga_resize_pending || vga_fs_retry_stage != 0u ||
            vga_paste_head < vga_paste_len || alpha_sb16_is_active () ||
            (vga_model_idx == VGA_MODEL_PBXGA && (vga_mmio_regs[0x7Cu >> 2] & 0x10000u)))
            vga_last_active_ms = now;
        active = ((uint32) (now - vga_last_active_ms) < ALPHA_SLEEP_FB_ACTIVE_MS);
        next_us = active ? ALPHA_SLEEP_FB_ACTIVE_US
                         : (vga_vid_open ? ALPHA_SLEEP_FB_IDLE_GUI_US : ALPHA_SLEEP_FB_IDLE_HEADLESS_US);
        if (next_us != vga_poll_us) {
            if (next_us == ALPHA_SLEEP_FB_ACTIVE_US)
                ALPHA_SLEEP_TRACE ("VGA idle -> active (%uus)", next_us);
            else if (next_us == ALPHA_SLEEP_FB_IDLE_GUI_US)
                ALPHA_SLEEP_TRACE ("VGA active -> idle-gui (%uus)", next_us);
            else
                ALPHA_SLEEP_TRACE ("VGA active -> idle-headless (%uus)", next_us);
            vga_poll_us = next_us;
            }
        sim_activate_after (uptr, next_us);
        }
    else {
        vga_poll_us = (uint32) uptr->wait;
        sim_activate_after (uptr, uptr->wait);
        }
    }
return SCPE_OK;
}

static uint32 vga_read_bar (uint32 off)
{
return ((uint32) vga_cfg[off]) | ((uint32) vga_cfg[off + 1u] << 8) |
       ((uint32) vga_cfg[off + 2u] << 16) | ((uint32) vga_cfg[off + 3u] << 24);
}

static void vga_write_bar (uint32 off, uint32 val)
{
vga_cfg[off + 0u] = (uint8) (val & 0xFFu);
vga_cfg[off + 1u] = (uint8) ((val >> 8) & 0xFFu);
vga_cfg[off + 2u] = (uint8) ((val >> 16) & 0xFFu);
vga_cfg[off + 3u] = (uint8) ((val >> 24) & 0xFFu);
}

#ifndef ALPHA_CLIPPER
extern uint32 pal_type;
#endif

uint32 vga_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit)
{
*hit = FALSE;
if (!alpha_vga_enabled () ||
#ifdef ALPHA_CLIPPER
    bus != 0 || slot != 4 || func != 0)
#elif defined(ALPHA_ALCOR)
    bus != 0 || slot != 8 || func != 0)
#else
    ((pal_type == PAL_NT) ? (bus != 0 || slot != 7 || func != 0)
                          : (bus != 1 || slot != 12 || func != 0)))
#endif
    return 0xFFFFFFFFu;
*hit = TRUE;
{
    uint32 r = reg & 0xFFu;
    uint32 v = vga_cfg[r];
    if (lnt >= L_WORD) v |= ((uint32) vga_cfg[(r + 1u) & 0xFFu]) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) vga_cfg[(r + 2u) & 0xFFu]) << 16;
        v |= ((uint32) vga_cfg[(r + 3u) & 0xFFu]) << 24;
        }
    return v;
}
}

void vga_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit)
{
const VGA_MODEL_INFO *m = &vga_models[vga_model_idx];
*hit = FALSE;
if (!alpha_vga_enabled () ||
#ifdef ALPHA_CLIPPER
    bus != 0 || slot != 4 || func != 0)
#elif defined(ALPHA_ALCOR)
    bus != 0 || slot != 8 || func != 0)
#else
    ((pal_type == PAL_NT) ? (bus != 0 || slot != 7 || func != 0)
                          : (bus != 1 || slot != 12 || func != 0)))
#endif
    return;
*hit = TRUE;
{
    static uint32 tga_saved_bar0 = 0u;
    static t_bool tga_cfg_shift_skip = FALSE;
    uint32 r = reg & 0xFFu;
    if (r == 0x06u && lnt == L_WORD && vga_model_idx == VGA_MODEL_PBXGA &&
        val == m->vendor_id) {
        /* OS QUIRK (Windows NT 4.0 Alpha HALEB164.DLL / TGA.SYS):
         * After sizing slot 7 with 0xFFFFFFFF, NT writes the saved 64-byte
         * PCI_COMMON_CONFIG starting from buffer offset 0x00 into register 0x06
         * (putting VendorID 0x1011 at 0x06, Class/Lat at 0x10, and 0x0000 at
         * IntLine/IntPin 0x3C-0x3D), then writes regs 0x00/0x02/0x04 normally.
         * Ignore the shifted 0x06..0x3C burst and restore pre-probe BAR0. */
        tga_cfg_shift_skip = TRUE;
        if (tga_saved_bar0 != 0u) {
            sim_debug (0x0001u, &vga_dev, "cfg_wr shifted burst @0x06 -> restore BAR0=0x%08X\n",
                       tga_saved_bar0);
            vga_write_bar (0x10u, tga_saved_bar0);
            }
        return;
        }
    if (tga_cfg_shift_skip) {
        if (r == 0x3Cu)
            tga_cfg_shift_skip = FALSE;
        else if (r == 0x00u)
            tga_cfg_shift_skip = FALSE;
        else
            return;
        if (r == 0x3Cu)
            return;
        }
    if (r == 0x10u && lnt == L_LONG) {
        uint32 mask = ~(m->bar0_size - 1u);
        uint32 b;
        if (vga_model_idx == VGA_MODEL_PBXGA && val == 0xFFFFFFFFu)
            tga_saved_bar0 = vga_read_bar (0x10u);
        b = (val == 0xFFFFFFFFu)? mask: (val & mask);
        if (vga_model_idx == VGA_MODEL_PBXGA)
            b |= 0x08u;
        if (vga_model_idx == VGA_MODEL_PBXGA && val != 0xFFFFFFFFu)
            tga_saved_bar0 = b;
        sim_debug (0x0001u, &vga_dev, "cfg_wr BAR0 val=0x%08X -> 0x%08X\n", val, b);
        vga_write_bar (0x10u, b);
        return;
        }
    if (r == 0x14u && lnt == L_LONG) {
        if (m->bar1_size == 0) {
            vga_write_bar (0x14u, 0);
            return;
            }
        {
            uint32 is_io = (vga_model_idx == VGA_MODEL_MACH64)? 1u: 0u;
            uint32 mask = ~(m->bar1_size - 1u);
            uint32 b = (val == 0xFFFFFFFFu)? (mask | is_io): ((val & mask) | is_io);
            vga_write_bar (0x14u, b);
            return;
        }
        }
    /* Unimplemented BAR2..BAR5 (0x18..0x24) are hardwired to 0 (PCI spec §6.2.5.1).
     * Without this, NT 4.0 HalAssignSlotResources reads back 0xFFFFFFFF on
     * BAR2..BAR5 after sizing and fails TGA.SYS with System error 31. */
    if (r >= 0x18u && r <= 0x24u && lnt == L_LONG) {
        vga_write_bar (r, 0u);
        return;
        }
    alpha_pci_cfg_wr_bytes (vga_cfg, r, val, lnt, 0x30u, 0x33u);
}
}

static uint8 vga_legacy_io_rd_byte (uint32 p)
{
if (p == 0x3CCu) return vga_misc_out;
if (p == 0x3DAu || p == 0x3BAu) {
    vga_attr_flip = FALSE;
    vga_status_flip ^= 0x09u;                           /* Toggle VBlank & Display Enable */
    return vga_status_flip;
    }
if (p == 0x3C0u) return vga_attr_idx;
if (p == 0x3C1u) return vga_attr[vga_attr_idx & 0x1Fu];
if (p == 0x3C6u) return vga_dac_mask;
if (p == 0x3C5u) return vga_seq[vga_regs[0x3C4u - 0x3B0u] & 0x1Fu];
if (p == 0x3CFu) return vga_gr[vga_regs[0x3CEu - 0x3B0u] & 0x0Fu];
if (p == 0x3D5u || p == 0x3B5u) {
    uint8 idx = vga_regs[p - 1u - 0x3B0u] & 0x3Fu;
    return vga_crtc[idx];
    }
if (p == 0x3C9u) {
    uint8 v = vga_dac[vga_dac_rd_idx % 768u];
    vga_dac_rd_idx++;
    return v;
    }
if (p >= 0x3B0u && p <= 0x3DFu)
    return vga_regs[p - 0x3B0u];
return 0xFFu;
}

uint32 vga_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
*hit = FALSE;
if (!alpha_vga_enabled ())
    return 0xFFFFFFFFu;
if (vga_model_idx == VGA_MODEL_MACH64 && (vga_cfg[0x04] & 1u)) {
    uint32 bar1 = vga_read_bar (0x14u) & ~0xFFu;
    if (bar1 != 0 && (p & ~0xFFu) == bar1) {
        *hit = TRUE;
        if ((p & 0xFCu) == 0xE0u) return 0x00004354u;  /* CONFIG_CHIP_ID (Mach64 CT) */
        return vga_mmio_regs[(p >> 2) & 0xFFu];
        }
    }
/* OS QUIRK (NetBSD lpt0): legacy VGA 0x3B0..0x3DF overlaps parallel port 0x3BC..0x3BF; exclude 0x3BC..0x3BF so lpt0 attaches at 0x378. */
if (p < 0x3B0u || p > 0x3DFu || (p >= 0x3BCu && p <= 0x3BFu))
    return 0xFFFFFFFFu;
*hit = TRUE;
{
    uint32 v = vga_legacy_io_rd_byte (p);
    if (lnt >= L_WORD)
        v |= ((uint32) vga_legacy_io_rd_byte (p + 1u)) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) vga_legacy_io_rd_byte (p + 2u)) << 16;
        v |= ((uint32) vga_legacy_io_rd_byte (p + 3u)) << 24;
        }
    return v;
}
}

static void vga_legacy_io_wr_byte (uint32 p, uint8 b)
{
if (p < 0x3B0u || p > 0x3DFu || (p >= 0x3BCu && p <= 0x3BFu))
    return;
vga_regs[p - 0x3B0u] = b;
if (p == 0x3C0u) {
    if (!vga_attr_flip) {
        vga_attr_idx = b & 0x1Fu;
        vga_attr_flip = TRUE;
        }
    else {
        vga_attr[vga_attr_idx & 0x1Fu] = b;
        vga_attr_flip = FALSE;
        vga_cmap_dirty = TRUE;
        }
    }
else if (p == 0x3C2u) vga_misc_out = b;
else if (p == 0x3C5u) vga_seq[vga_regs[0x3C4u - 0x3B0u] & 0x1Fu] = b;
else if (p == 0x3C6u) { vga_dac_mask = b; vga_cmap_dirty = TRUE; }
else if (p == 0x3CFu) {
    uint8 gidx = vga_regs[0x3CEu - 0x3B0u] & 0x0Fu;
    uint8 prev = vga_gr[gidx];
    vga_gr[gidx] = b;
    if (gidx == 6u && ((prev ^ b) & 1u)) {
        vga_cmap_dirty = TRUE;
        vga_mark_dirty_all ();
        }
    }
else if (p == 0x3D5u || p == 0x3B5u) {
    uint8 idx = vga_regs[p - 1u - 0x3B0u] & 0x3Fu;
    uint16 old_cur = (uint16) (((uint16) vga_crtc[0x0E] << 8) | vga_crtc[0x0F]);
    if (idx < 0x2Du || idx > 0x30u) vga_crtc[idx] = b;  /* Keep S3 ChipID RO */
    if (idx == 0x0Au || idx == 0x0Bu || idx == 0x0Eu || idx == 0x0Fu) {
        /* PERF: Cursor writes dirty only old + new text rows, never rebuilding
           the 532-entry RGB LUT or redrawing the entire screen. */
        uint16 new_cur = (uint16) (((uint16) vga_crtc[0x0E] << 8) | vga_crtc[0x0F]);
        vga_mark_text_cursor_row (old_cur);
        if (new_cur != old_cur)
            vga_mark_text_cursor_row (new_cur);
        }
    else if (idx == 0x0Cu || idx == 0x0Du || idx == 0x13u) {
        vga_mark_dirty_all ();
        }
    }
else if (p == 0x3C7u) vga_dac_rd_idx = (uint16) (b * 3u);
else if (p == 0x3C8u) vga_dac_wr_idx = (uint16) (b * 3u);
else if (p == 0x3C9u) {
    vga_dac[vga_dac_wr_idx % 768u] = b;
    vga_dac_wr_idx++;
    vga_cmap_dirty = TRUE;
    }
}

void vga_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
*hit = FALSE;
if (!alpha_vga_enabled ())
    return;
if (vga_model_idx == VGA_MODEL_MACH64 && (vga_cfg[0x04] & 1u)) {
    uint32 bar1 = vga_read_bar (0x14u) & ~0xFFu;
    if (bar1 != 0 && (p & ~0xFFu) == bar1) {
        *hit = TRUE;
        vga_mmio_regs[(p >> 2) & 0xFFu] = val;
        return;
        }
    }
if (p < 0x3B0u || p > 0x3DFu || (p >= 0x3BCu && p <= 0x3BFu))
    return;
*hit = TRUE;
/* [IBM-VGA] Legacy VGA ports support 16-bit index+data OUTW (e.g. Windows NT VGA.SYS
 * WRITE_PORT_USHORT to 0x3C4/0x3CE/0x3D4); decompose word/long writes into byte accesses. */
vga_legacy_io_wr_byte (p, (uint8) (val & 0xFFu));
if (lnt >= L_WORD)
    vga_legacy_io_wr_byte (p + 1u, (uint8) ((val >> 8) & 0xFFu));
if (lnt >= L_LONG) {
    vga_legacy_io_wr_byte (p + 2u, (uint8) ((val >> 16) & 0xFFu));
    vga_legacy_io_wr_byte (p + 3u, (uint8) ((val >> 24) & 0xFFu));
    }
}

static t_bool vga_decode_mem (uint32 addr, uint32 *fb_off, t_bool *is_mmio, uint32 *mmio_reg)
{
const VGA_MODEL_INFO *m = &vga_models[vga_model_idx];
uint32 bar0 = vga_read_bar (0x10u) & ~0xFFu;
uint32 bar1 = vga_read_bar (0x14u) & ~0xFFu;
*is_mmio = FALSE;
*fb_off = 0;
*mmio_reg = 0;

if (addr >= 0xA0000u && addr < 0xC0000u) {
    *fb_off = addr - 0xA0000u;
    return TRUE;
    }
if (!(vga_cfg[0x04] & 2u))
    return FALSE;

if (vga_model_idx == VGA_MODEL_MILLENNIUM) {
    if (bar0 != 0 && addr >= bar0 && addr < (bar0 + m->bar0_size)) {
        *is_mmio = TRUE;
        *mmio_reg = addr - bar0;
        return TRUE;
        }
    if (bar1 != 0 && addr >= bar1 && addr < (bar1 + m->fb_size)) {
        *fb_off = addr - bar1;
        return TRUE;
        }
    return FALSE;
    }
if (vga_model_idx == VGA_MODEL_4D40T && bar1 != 0 &&
    addr >= bar1 && addr < (bar1 + m->bar1_size)) {
    *is_mmio = TRUE;
    *mmio_reg = addr - bar1;
    return TRUE;
    }
if (bar0 != 0 && addr >= bar0 && addr < (bar0 + m->bar0_size)) {
    uint32 rel = addr - bar0;
    /* DEC 21030 TGA (PBXGA-AA) places ASIC registers at +0x100000..+0x1FFFFF, LFB aliases at +0x200000+ */
    if (vga_model_idx == VGA_MODEL_PBXGA && rel >= 0x100000u && rel < 0x200000u) {
        *is_mmio = TRUE;
        *mmio_reg = rel - 0x100000u;
        return TRUE;
        }
    if (vga_model_idx == VGA_MODEL_PBXGA && rel >= 0x200000u) {
        *fb_off = 0x200000u + (rel & 0x1FFFFFu);
        return TRUE;
        }
    /* OS QUIRK (NetBSD 11.1 tga0 + xf86-video-wsfb): NetBSD tga_mmap() returns
       BAR0 + offset (0x000000..0x0BFFFF) without adding the +0x200000 TGA VRAM
       base, while wsfb falls back to old probe and mmaps offset 0 as a 768KB
       linear framebuffer. Real 21030 BAR0 + 0x000000..0x0FFFFF is read-only
       Alt ROM (unpopulated here); aliasing it to VRAM (+0x200000) lets NetBSD
       wsfb render onto the 1024x768 framebuffer without affecting Tru64/DU
       Xdec, OpenVMS, NT 4.0, or Linux tgafb (which use +0x100000/+0x200000). */
    if (vga_model_idx == VGA_MODEL_PBXGA && rel < 0x100000u) {
        *fb_off = 0x200000u + rel;
        return TRUE;
        }
    /* ATI Mach64 places MMIO registers at end of aperture (+0x7FFC00 / +0xFFFC00) */
    if (vga_model_idx == VGA_MODEL_MACH64 && (rel & 0x00FFFC00u) == 0x00FFFC00u) {
        *is_mmio = TRUE;
        *mmio_reg = rel & 0x3FFu;
        return TRUE;
        }
    if (rel < m->fb_size) {
        *fb_off = rel;
        return TRUE;
        }
    }
return FALSE;
}

uint32 vga_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit)
{
uint32 off = 0, mreg = 0;
t_bool is_mmio = FALSE;
*hit = FALSE;
if (!alpha_vga_enabled ())
    return 0xFFFFFFFFu;
if (!vga_decode_mem (addr, &off, &is_mmio, &mreg))
    return 0xFFFFFFFFu;
*hit = TRUE;
if (is_mmio) {
    uint32 rv;
    if (vga_model_idx == VGA_MODEL_MILLENNIUM && (mreg == 0x1E10u || mreg == 0x1E14u))
        rv = (mreg == 0x1E10u)? 0x000000FFu: 0x00000000u; /* MGA FIFOSTATUS=empty, STATUS=idle */
    else if (vga_model_idx == VGA_MODEL_PBXGA && (mreg & 0x3FCu) < 0x0020u) {
        uint32 ci = mreg & 0x1Cu;
        rv = ((uint32) tga_copy_buf[ci]) | ((uint32) tga_copy_buf[ci + 1u] << 8) |
             ((uint32) tga_copy_buf[ci + 2u] << 16) | ((uint32) tga_copy_buf[ci + 3u] << 24);
        }
    else if (vga_model_idx == VGA_MODEL_PBXGA && mreg == 0x0050u)
        rv = 0x00000000u;                               /* TGA Deep: 8bpp packed */
    else if (vga_model_idx == VGA_MODEL_PBXGA && (mreg & 0x3FCu) == 0x0054u)
        rv = 0x00000003u;                               /* TGA GREV: TGA1 rev 3 */
    else if (vga_model_idx == VGA_MODEL_PBXGA && (mreg & 0x3FCu) == 0x01F0u)
        rv = ((uint32) tga_bt485_read (tga_epsr_reg)) << 16; /* TGA EPDR */
    else if (vga_model_idx == VGA_MODEL_MACH64 && (mreg & 0x3FCu) == 0x3E0u)
        rv = 0x00004354u;                               /* Mach64 CONFIG_CHIP_ID */
    else if (vga_model_idx == VGA_MODEL_4D40T && mreg == 0x0000u)
        rv = 0x10910020u;                               /* PowerStorm 4D40T Board ID */
    else
        rv = vga_mmio_regs[(mreg >> 2) & 0xFFu];
    sim_debug (0x0001u, &vga_dev, "mmio_rd addr=0x%08X reg=0x%04X -> 0x%08X\n", addr, mreg, rv);
    return rv;
    }
/* OS QUIRK (Windows NT 4.0 Alpha VGA.SYS): calls HAL x86 BIOS INT 10h AX=0x0012
 * to enter 640x480x4bpp Mode 12h, which is a no-op without an x86 Option ROM at
 * 0xC0000, leaving GR[6]=0x0E (0xB8000 text window) before VGA.DLL starts planar
 * 4-plane drawing at 0xA0000..0xAFFFF. Promote GR[6] to Mode 12h (0x05) on such writes. */
if (addr >= 0xA0000u && addr < 0xB0000u &&
    !vga_is_pbxga_active () && !vga_lfb_written &&
    (vga_gr[6] & 1u) == 0u && (vga_gr[6] & 0x0Cu) == 0x0Cu) {
    vga_gr[6] = 0x05u;
    vga_seq[4] &= (uint8) (~0x08u);
    vga_crtc[0x13] = 40u;
    vga_cmap_dirty = TRUE;
    vga_mark_dirty_all ();
    }
if (addr >= 0xA0000u && addr < 0xB0000u && vga_is_planar ()) {
    uint32 v = vga_planar_rd_byte (off);
    if (lnt >= L_WORD) v |= ((uint32) vga_planar_rd_byte (off + 1u)) << 8;
    if (lnt >= L_LONG) {
        v |= ((uint32) vga_planar_rd_byte (off + 2u)) << 16;
        v |= ((uint32) vga_planar_rd_byte (off + 3u)) << 24;
        }
    return v;
    }
{
    uint32 v = vga_fb[off];
    if (lnt >= L_WORD && (off + 1u) < VGA_FB_SIZE) v |= ((uint32) vga_fb[off + 1u]) << 8;
    if (lnt >= L_LONG && (off + 3u) < VGA_FB_SIZE) {
        v |= ((uint32) vga_fb[off + 2u]) << 16;
        v |= ((uint32) vga_fb[off + 3u]) << 24;
        }
    return v;
}
}

void vga_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 off = 0, mreg = 0;
t_bool is_mmio = FALSE;
*hit = FALSE;
if (!alpha_vga_enabled ())
    return;
if (!vga_decode_mem (addr, &off, &is_mmio, &mreg))
    return;
*hit = TRUE;
if (is_mmio) {
    uint32 r = mreg & 0x3FCu;
    sim_debug (0x0001u, &vga_dev, "mmio_wr addr=0x%08X reg=0x%04X val=0x%08X\n", addr, mreg, val);
    /* OS QUIRK (NetBSD tga_init / OpenBSD tga_getdevconfig): reads GREV (0x54) and VHCR/VVCR/VVVR at attach; panics ("TGA Revision not recognized") if 0. */
if (vga_model_idx == VGA_MODEL_PBXGA) {
        if (!tga_active) {
            tga_active = TRUE;
            vga_cmap_dirty = TRUE;
            vga_mark_dirty_all ();
            }
        if (r == 0x00C0u) {
            tga_epsr_reg = (uint8) ((val >> 1) & 0x0Fu);
            return;
            }
        if (r == 0x01F0u) {
            tga_bt485_write ((val >> 9) & 0x0Fu, (uint8) (val & 0xFFu));
            return;
            }
        if (r == 0x007Cu) {
            uint32 cur = vga_mmio_regs[0x7Cu >> 2];
            uint32 st = (cur & 0xFFFFu) & ~(val & 0xFFFFu);
            uint32 en = val & 0xFFFF0000u;
            vga_mmio_regs[0x7Cu >> 2] = en | st;
            if ((st & 1u) == 0u)
#ifdef ALPHA_CLIPPER
                pyxis_set_pci_irq (vga_cfg[0x3C], 12u, &vga_asserted_irq, FALSE);
#elif defined(ALPHA_ALCOR)
                pyxis_set_pci_irq (vga_cfg[0x3C], 16u, &vga_asserted_irq, FALSE);
#else
                pyxis_set_pci_irq (vga_cfg[0x3C], 22u, &vga_asserted_irq, FALSE);
#endif
            return;
            }
        if (r == 0x0058u || r == 0x0064u || r == 0x0068u)
            vga_cmap_dirty = TRUE;
        if (r < 0x0020u) {
            tga_copy_buf[r + 0u] = (uint8) (val & 0xFFu);
            tga_copy_buf[r + 1u] = (uint8) ((val >> 8) & 0xFFu);
            tga_copy_buf[r + 2u] = (uint8) ((val >> 16) & 0xFFu);
            tga_copy_buf[r + 3u] = (uint8) ((val >> 24) & 0xFFu);
            }
        else if (r == 0x0020u) tga_fore = val;
        else if (r == 0x0024u) tga_back = val;
        else if (r == 0x0028u) tga_planemask = val;
        else if (r == 0x002Cu) tga_pmask_oneshot = val;
        /* [21030-HRM] §5.4: 0x005C = GPXR_P (persistent pixel mask); keep 0x00B4 alias. */
        else if (r == 0x005Cu || r == 0x00B4u) { tga_pmask_persist = val; tga_pmask_oneshot = val; }
        else if (r == 0x0030u) {
            uint32 m7 = val & 0x7Fu;
            tga_mode = val;
            tga_copy_phase = 0u;
            if (m7 < 64u) tga_modes_lo |= (1ULL << m7);
            else tga_modes_hi |= (1ULL << (m7 - 64u));
            }
        else if (r == 0x0034u) tga_rop = val;
        else if (r == 0x0038u) {
            tga_pixelshift = (int32) ((val & 0x0Fu) ^ 0x08u) - 8;
            sim_debug (0x0002u, &vga_dev, "PIXELSHIFT=%d (raw=0x%08X)\n", tga_pixelshift, val);
            }
        else if (r == 0x003Cu) tga_address = val & 0x1FFFFFu;
        else if (r == 0x0040u) tga_bres1 = val;
        else if (r == 0x0044u) tga_bres2 = val;
        else if (r == 0x0048u) {
            tga_bres3 = val;
            tga_bres_err = (int32) val >> 15;
            tga_bres_cnt = val & 0xFu;
            tga_bres_rem = (tga_bres_cnt == 0u)? 16u: tga_bres_cnt;
            }
        else if (r == 0x004Cu) tga_draw_line (val & 0xFFFFu);
        else if (r == 0x0080u) tga_data = val;
        else if (r == 0x0098u) tga_dma_base = val;
        else if (r >= 0x0100u && r <= 0x013Cu) {
            /* DEC 21030 TGA SLOPE0..7 (0x100..0x11C no-go, 0x120..0x13C go):
               s<0>: dy>=0 (+stride/-stride), s<1>: dx>=0 (+1/-1),
               s<2>: X-major (dx>=dy) vs Y-major (dy>=dx); MODE<15>=CAPENDS. */
            uint32 s = (r >> 2) & 7u;
            uint32 dx = val & 0x7FFu;
            uint32 dy = (val >> 16) & 0x7FFu;
            uint32 dmaj, dmin, cap;
            int32 step_x, step_y, a1, a2, e2x;
            step_y = (s & 1u)? (int32) vga_pbxga_stride (): -(int32) vga_pbxga_stride ();
            step_x = (s & 2u)? 1: -1;
            dmaj = (s & 4u)? dx: dy;
            dmin = (s & 4u)? dy: dx;
            a1 = (s & 4u)? step_x: step_y;
            a2 = step_x + step_y;
            tga_bres1 = ((uint32) (uint16) (int16) a1 << 16) | (dmin & 0xFFFFu);
            tga_bres2 = ((uint32) (uint16) (int16) a2 << 16) | ((dmaj >= dmin)? (dmaj - dmin) & 0xFFFFu: 0u);
            e2x = (int32) (2u * dmin) - (int32) dmaj;
            tga_bres_err = (e2x < 0)? -((-e2x + 1) / 2): (e2x / 2);
            cap = ((tga_mode & 0x8000u) != 0u)? 1u: 0u;
            tga_bres_cnt = (dmaj + cap) & 0xFu;
            tga_bres_rem = dmaj + cap;
            if (r >= 0x0120u && tga_bres_rem > 0u)
                tga_draw_line (0xFFFFu);
            }
        else if (r >= 0x0140u && r <= 0x015Cu)
            tga_block_color[(r - 0x0140u) >> 2] = val;
        else if (r >= 0x0160u && r <= 0x017Cu) {
            /* DEC 21030 TGA COPY64 (8x 64-bit quadwords = 64 bytes):
               PIXELSHIFT >= 0 (0..+7) steps forward (+8 bytes/qword from boff);
               PIXELSHIFT < 0 (-8..-1) steps backward (-8 bytes/qword from boff,
               covering [boff - 56 .. boff + 7]) for right-to-left overlapping copies. */
            uint32 boff = val & 0x1FFFF8u;
            sim_debug (0x0002u, &vga_dev, "COPY64 %s r=0x%03X boff=0x%06X raw=0x%08X pshift=%d rop=%u pm=0x%02X\n",
                       ((r & 4u) == 0u)? "SRC": "DST", r, boff, val, tga_pixelshift, tga_rop & 0xFu, tga_planemask & 0xFFu);
            if ((r & 4u) == 0u) {
                if (tga_pixelshift < 0) {
                    uint32 q;
                    for (q = 0; q < 8u; q++) {
                        uint32 qaddr = boff - q * 8u;
                        if (boff >= q * 8u && qaddr + 8u <= 0x200000u)
                            memcpy (&tga_copy_buf[(7u - q) * 8u], &vga_fb[0x200000u + qaddr], 8u);
                        else
                            memset (&tga_copy_buf[(7u - q) * 8u], 0, 8u);
                        }
                    }
                else if (boff + 64u <= 0x200000u) {
                    memcpy (tga_copy_buf, &vga_fb[0x200000u + boff], 64u);
                    }
                }
            else {
                uint32 w, h, i, stride, vb;
                uint8 pm = (uint8) (tga_planemask & 0xFFu);
                uint8 rop = (uint8) (tga_rop & 0x0Fu);
                vga_get_dims (&w, &h);
                stride = vga_pbxga_stride ();
                vb = vga_pbxga_vbase ();
                if (tga_pixelshift < 0) {
                    uint32 q, b;
                    for (q = 0; q < 8u; q++) {
                        uint32 qaddr = boff - q * 8u;
                        uint32 base_idx = (7u - q) * 8u;
                        if (boff < q * 8u)
                            continue;
                        for (b = 0; b < 8u; b++)
                            tga_write_px_raw (qaddr + b, tga_copy_shifted_byte (base_idx + b, 64u), pm, rop);
                        }
                    tga_mark_span_dirty ((boff >= 56u)? (boff - 56u): 0u, 64u, h, stride, vb);
                    memcpy (tga_copy_res, tga_copy_buf, 8u);
                    }
                else {
                    for (i = 0; i < 64u; i++)
                        tga_write_px_raw (boff + i, tga_copy_shifted_byte (i, 64u), pm, rop);
                    tga_mark_span_dirty (boff, 64u, h, stride, vb);
                    memcpy (tga_copy_res, &tga_copy_buf[56], 8u);
                    }
                }
            }
        }
    vga_mmio_regs[(mreg >> 2) & 0xFFu] = val;
    return;
    }
if (vga_model_idx == VGA_MODEL_PBXGA && off >= 0x200000u) {
    uint32 w, h, stride, vb, foff = off - 0x200000u;
    uint32 mode = tga_mode & 0x7Fu;
    uint8 pm = (uint8) (tga_planemask & 0xFFu);
    uint8 rop = (uint8) (tga_rop & 0x0Fu);
    if (!tga_active) {
        tga_active = TRUE;
        vga_cmap_dirty = TRUE;
        vga_mark_dirty_all ();
        }
    vga_vram_writes++;
    vga_get_dims (&w, &h);
    stride = vga_pbxga_stride ();
    vb = vga_pbxga_vbase ();
    if (mode != 0x00u)
        tga_record_log (mode, foff, val,
                        (mode == 0x07u)? (((uint32) tga_copy_phase << 16) | ((uint32) tga_pixelshift & 0xFFFFu)): tga_block_color[0]);
    if ((vga_vram_writes & 0x3FFFu) == 1u)
        sim_debug (0x0008u, &vga_dev, "tga_vram_wr addr=0x%08X off=0x%06X foff=0x%06X lnt=%u mode=0x%02X val=0x%08X pm=0x%02X pmo=0x%08X rop=%u\n",
                   addr, off, foff, lnt, mode, val, pm, tga_pmask_oneshot, rop);
    if (mode == 0x00u) { /* SIMPLE */
        uint32 nb = (lnt >= L_LONG)? 4u: (lnt >= L_WORD)? 2u: 1u;
        uint32 pmo = (lnt >= L_LONG)? tga_pmask_oneshot: 0xFFFFFFFFu;
        uint32 i;
        if (lnt >= L_LONG)
            tga_pmask_oneshot = tga_pmask_persist;
        for (i = 0; i < nb; i++) {
            if ((pmo >> i) & 1u)
                tga_write_px_raw (foff + i, (uint8) ((val >> (i * 8u)) & 0xFFu), pm, rop);
            }
        tga_mark_span_dirty (foff, nb, h, stride, vb);
        }
    else if (mode == 0x01u || mode == 0x05u || mode == 0x0Du) { /* STIPPLE */
        uint32 base = foff & ~3u;
        uint32 pmo = tga_pmask_oneshot;
        uint32 i;
        tga_pmask_oneshot = tga_pmask_persist;
        for (i = 0; i < 32u; i++) {
            if (!((pmo >> i) & 1u))
                continue;
            if (mode == 0x0Du) {
                if ((val >> i) & 1u)
                    tga_write_px_raw (base + i, tga_block_px (base + i), 0xFFu, 3u);
                }
            else if ((val >> i) & 1u)
                tga_write_px_raw (base + i, (uint8) (tga_fore & 0xFFu), pm, rop);
            else if (mode == 0x01u)
                tga_write_px_raw (base + i, (uint8) (tga_back & 0xFFu), pm, rop);
            }
        tga_mark_span_dirty (base, 32u, h, stride, vb);
        }
    else if (mode == 0x21u || mode == 0x25u || mode == 0x2Du) { /* FILL */
        uint32 count = (val & 0x7FFu) + 1u;
        uint32 start = ((val >> 16) <= 3u)? ((foff & ~3u) + ((val >> 16) & 3u)): foff;
        uint32 i;
        tga_pmask_oneshot = tga_pmask_persist;
        for (i = 0; i < count; i++) {
            if (mode == 0x2Du)
                tga_write_px_raw (start + i, tga_block_px (start + i), 0xFFu, 3u);
            else if ((tga_data >> (i & 31u)) & 1u)
                tga_write_px_raw (start + i, (uint8) (tga_fore & 0xFFu), pm, rop);
            else if (mode == 0x21u)
                tga_write_px_raw (start + i, (uint8) (tga_back & 0xFFu), pm, rop);
            }
        tga_mark_span_dirty (start, count, h, stride, vb);
        }
    else if (mode == 0x07u) { /* COPY */
        if (tga_copy_phase == 0u) {
            uint32 sbase = foff & ~7u;
            sim_debug (0x0002u, &vga_dev, "COPY SRC foff=0x%06X sbase=0x%06X val=0x%08X pshift=%d rop=%u\n",
                       foff, sbase, val, tga_pixelshift, rop);
            if (tga_pixelshift < 0) {
                uint32 q;
                for (q = 0; q < 4u; q++) {
                    uint32 qaddr = sbase - q * 8u;
                    if (sbase >= q * 8u && qaddr + 8u <= 0x200000u)
                        memcpy (&tga_copy_buf[(3u - q) * 8u], &vga_fb[0x200000u + qaddr], 8u);
                    else
                        memset (&tga_copy_buf[(3u - q) * 8u], 0, 8u);
                    }
                }
            else if (sbase + 32u <= 0x200000u) {
                memcpy (tga_copy_buf, &vga_fb[0x200000u + sbase], 32u);
                }
            tga_copy_phase = 1u;
            }
        else {
            uint32 dbase = foff & ~3u;
            uint32 mask = val & tga_pmask_oneshot;
            uint32 i;
            sim_debug (0x0002u, &vga_dev, "COPY DST foff=0x%06X dbase=0x%06X mask=0x%08X pshift=%d rop=%u\n",
                       foff, dbase, mask, tga_pixelshift, rop);
            tga_copy_phase = 0u;
            tga_pmask_oneshot = tga_pmask_persist;
            /* DEC 21030 TGA COPY barrel shifter with 8-byte cross-write residue
               (tga_copy_res), shared with COPY64 (0x160..0x17C). PIXELSHIFT < 0
               steps backward (-8 bytes per 8-byte quadword, mask bits q*8+b). */
            if (tga_pixelshift < 0) {
                uint32 q, b;
                for (q = 0; q < 4u; q++) {
                    uint32 qaddr = dbase - q * 8u;
                    uint32 base_idx = (3u - q) * 8u;
                    if (dbase < q * 8u)
                        continue;
                    for (b = 0; b < 8u; b++) {
                        if ((mask >> (q * 8u + b)) & 1u)
                            tga_write_px_raw (qaddr + b, tga_copy_shifted_byte (base_idx + b, 32u), pm, rop);
                        }
                    }
                tga_mark_span_dirty ((dbase >= 24u)? (dbase - 24u): 0u, 32u, h, stride, vb);
                memcpy (tga_copy_res, tga_copy_buf, 8u);
                }
            else {
                for (i = 0; i < 32u; i++) {
                    if ((mask >> i) & 1u)
                        tga_write_px_raw (dbase + i, tga_copy_shifted_byte (i, 32u), pm, rop);
                    }
                tga_mark_span_dirty (dbase, 32u, h, stride, vb);
                memcpy (tga_copy_res, &tga_copy_buf[24], 8u);
                }
            }
        }
    else if (mode == 0x17u) { /* DMA_READ_COPY_ND */
        uint8 tmp[2048];
        uint32 n_dw = ((val >> 16) & 0xFFu) + 1u;
        uint32 len = n_dw * 4u;
        uint32 i;
        if (len > sizeof (tmp)) len = sizeof (tmp);
        cia_dma_rd (tga_dma_base, tmp, len);
        for (i = 0; i < len; i++)
            tga_write_px_raw (foff + i, tmp[i], pm, rop);
        tga_mark_span_dirty (foff, len, h, stride, vb);
        tga_dma_base += len;
        }
    else if (mode == 0x02u || mode == 0x06u || mode == 0x42u || mode == 0x46u) {
        /* DEC 21030 TGA VRAM line write: val<17:16> is sub-longword pixel
           offset (0..3), val<15:0> is 16-bit stipple mask; pixel count comes
           from BRES3<3:0> / SLOPE (not val<19:16>). */
        tga_address = (foff & ~3u) + ((val >> 16) & 3u);
        if (tga_bres_rem == 0u)
            tga_bres_rem = (tga_bres_cnt == 0u)? 16u: tga_bres_cnt;
        tga_draw_line (val & 0xFFFFu);
        }
    return;
    }
/* OS QUIRK (Windows NT 4.0 Alpha VGA.SYS): calls HAL x86 BIOS INT 10h AX=0x0012
 * to enter 640x480x4bpp Mode 12h, which is a no-op without an x86 Option ROM at
 * 0xC0000, leaving GR[6]=0x0E (0xB8000 text window) before VGA.DLL starts planar
 * 4-plane drawing at 0xA0000..0xAFFFF. Promote GR[6] to Mode 12h (0x05) on such writes. */
if (addr >= 0xA0000u && addr < 0xB0000u &&
    !vga_is_pbxga_active () && !vga_lfb_written &&
    (vga_gr[6] & 1u) == 0u && (vga_gr[6] & 0x0Cu) == 0x0Cu) {
    vga_gr[6] = 0x05u;
    vga_seq[4] &= (uint8) (~0x08u);
    vga_crtc[0x13] = 40u;
    vga_cmap_dirty = TRUE;
    vga_mark_dirty_all ();
    }
if (addr >= 0xA0000u && addr < 0xB0000u && vga_is_planar ()) {
    vga_planar_wr_byte (off, (uint8) (val & 0xFFu));
    if (lnt >= L_WORD) vga_planar_wr_byte (off + 1u, (uint8) ((val >> 8) & 0xFFu));
    if (lnt >= L_LONG) {
        vga_planar_wr_byte (off + 2u, (uint8) ((val >> 16) & 0xFFu));
        vga_planar_wr_byte (off + 3u, (uint8) ((val >> 24) & 0xFFu));
        }
    vga_vram_writes++;
    return;
    }
vga_fb[off] = (uint8) (val & 0xFFu);
if (lnt >= L_WORD && (off + 1u) < VGA_FB_SIZE) vga_fb[off + 1u] = (uint8) ((val >> 8) & 0xFFu);
if (lnt >= L_LONG && (off + 3u) < VGA_FB_SIZE) {
    vga_fb[off + 2u] = (uint8) ((val >> 16) & 0xFFu);
    vga_fb[off + 3u] = (uint8) ((val >> 24) & 0xFFu);
    }
vga_vram_writes++;
if ((vga_vram_writes & 0x3FFFu) == 1u)
    sim_debug (0x0008u, &vga_dev, "lfb_vram_wr addr=0x%08X off=0x%06X lnt=%u val=0x%08X\n",
               addr, off, lnt, val);
if (addr >= 0xB8000u && addr < 0xC0000u && (vga_gr[6] & 1u) == 0u) {
    uint32 row = (addr - 0xB8000u) / 160u;
    uint32 gy;
    for (gy = 0; gy < 16u; gy++) {
        uint32 y = row * 16u + gy;
        if (y < 400u) vga_mark_dirty_row (y);
        }
    }
else {
    uint32 w, h, y;
    if (addr >= 0xC0000u)
        vga_lfb_written = TRUE;
    vga_get_dims (&w, &h);
    y = off / w;
    if (y < h) vga_mark_dirty_row (y);
    if ((off + 3u) / w != y && (y + 1u) < h)
        vga_mark_dirty_row (y + 1u);
    }
}

const char *alpha_vga_model_desc (void)
{
if (vga_model_idx < VGA_NUM_MODELS)
    return vga_models[vga_model_idx].desc;
return "VGA Graphics";
}

t_bool alpha_vga_is_graphics_console (void)
{
return vga_console_graphics || vga_window_en;
}
