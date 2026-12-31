/* simh_proto_ide.c: Architecture-neutral ATA/ATAPI protocol wrapper (Layer 2)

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

   Standards cited:
     [ATA-4]  INCITS T13/1153D ATA/ATAPI-4 (IDENTIFY DEVICE / PACKET)
     [SPC-3]  INCITS 408-2005 SCSI Primary Commands - 3 (INQUIRY / SENSE)
*/

#include "simh_proto_ide.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Era-appropriate Sun Ultra 5 EIDE presets (FB-030, PERIPHERAL_IDENTITY_CATALOG.md §2.2). */
static const SIMH_IDE_PRESET_INFO g_ide_presets[] = {
    { SIMH_IDE_SUN_ATA_4G,    "sun_ata_4g",    "ST34342A",  "3.05", false },
    { SIMH_IDE_SUN_ATA_8G,    "sun_ata_8g",    "ST38420A",  "3.05", false },
    { SIMH_IDE_SUN_ATA_9G,    "sun_ata_9g",    "ST39140A",  "3.05", false },
    { SIMH_IDE_SUN_ATA_15G,   "sun_ata_15g",   "51536U3",   "DA62", false },
    { SIMH_IDE_SUN_ATA_20G,   "sun_ata_20g",   "ST320413A", "3.39", false },
    { SIMH_IDE_SUN_ATAPI_32X, "sun_atapi_32x", "CRD-8322B", "1.05", true  },
    { SIMH_IDE_SUN_ATAPI_48X, "sun_atapi_48x", "CRD-8480B", "1.03", true  },
    { SIMH_IDE_SUN_ATAPI_DVD, "sun_atapi_dvd", "SD-M1212",  "1004", true  },
};

static bool ide_str_eq_ci(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

bool simh_proto_ide_preset_by_name(const char *name, SIMH_IDE_PRESET *out)
{
    size_t i;
    if (!name || !name[0] || !out)
        return false;
    for (i = 0u; i < sizeof(g_ide_presets) / sizeof(g_ide_presets[0]); i++) {
        if (ide_str_eq_ci(name, g_ide_presets[i].model) ||
            ide_str_eq_ci(name, g_ide_presets[i].preset_id)) {
            *out = g_ide_presets[i].id;
            return true;
        }
    }
    return false;
}

const SIMH_IDE_PRESET_INFO *simh_proto_ide_preset_info(SIMH_IDE_PRESET preset)
{
    size_t i;
    for (i = 0u; i < sizeof(g_ide_presets) / sizeof(g_ide_presets[0]); i++) {
        if (g_ide_presets[i].id == preset)
            return &g_ide_presets[i];
    }
    return NULL;
}

void simh_proto_ide_format_serial(char *dst, uint32_t dst_sz,
                                  const char *arch_code, uint32_t bus_id,
                                  uint32_t unit_id, uint32_t preset_id)
{
    uint32_t h;
    if (!dst || dst_sz == 0u)
        return;
    h = ((bus_id & 0xFFu) << 16) ^ ((unit_id & 0xFFu) << 8) ^ (preset_id & 0xFFu) ^ 0xA4F2u;
    snprintf(dst, dst_sz, "SNG%.2s-%02u%02u-%04X",
             (arch_code && arch_code[0]) ? arch_code : "XX",
             bus_id & 0xFFu, unit_id & 0xFFu, h & 0xFFFFu);
}

static void copy_padded(char *dst, size_t dst_sz, const char *src)
{
    size_t n = 0u;
    size_t cap = (dst_sz > 0u) ? (dst_sz - 1u) : 0u;
    if (src) {
        n = strlen(src);
        if (n > cap)
            n = cap;
        memcpy(dst, src, n);
    }
    if (n < cap)
        memset(dst + n, ' ', cap - n);
    if (dst_sz > 0u)
        dst[cap] = '\0';
}

static void put_ata_str(uint8_t *dst, const char *src, uint32_t bytes)
{
    uint32_t i;
    for (i = 0u; i < bytes; i += 2u) {
        dst[i] = (uint8_t)src[i + 1u];
        dst[i + 1u] = (uint8_t)src[i];
    }
}

void simh_proto_ide_init_drive(SIMH_IDE_DRIVE *drv, uint32_t blk_id, bool is_atapi,
                               bool read_only, uint64_t sectors_512,
                               const char *model, const char *serial, const char *fw)
{
    if (!drv)
        return;
    memset(drv, 0, sizeof(*drv));
    drv->blk_id = blk_id;
    drv->present = (blk_id != SIMH_BLKIO_INVALID_ID);
    drv->is_atapi = is_atapi;
    drv->read_only = read_only;
    drv->sectors_512 = sectors_512;
    copy_padded(drv->model, sizeof(drv->model),
                model ? model : (is_atapi ? "CD-ROM XM-6201TA" : "SIMH DISK"));
    copy_padded(drv->serial, sizeof(drv->serial),
                serial ? serial : "SIMH0000000000000001");
    copy_padded(drv->firmware, sizeof(drv->firmware),
                fw ? fw : "1.0");
}

void simh_proto_ide_build_identify(const SIMH_IDE_DRIVE *drv, uint8_t out_512[512])
{
    uint64_t secs;
    uint32_t secs28;
    if (!drv || !out_512)
        return;
    memset(out_512, 0, 512u);
    secs = drv->sectors_512;
    secs28 = (secs > 0x0FFFFFFFULL) ? 0x0FFFFFFFu : (uint32_t)secs;

    /* [ATA-4] §8.12 / §8.13: Word 0 general configuration */
    out_512[0] = drv->is_atapi ? 0x80u : 0x40u;
    out_512[1] = drv->is_atapi ? 0x85u : 0x00u;

    if (!drv->is_atapi) {
        uint32_t heads = 16u, spt = 63u;
        uint32_t cyls = (secs28 > 0u) ? (secs28 / (heads * spt)) : 0u;
        uint32_t cur_secs;
        if (cyls > 16383u)
            cyls = 16383u;
        cur_secs = cyls * heads * spt;
        out_512[2] = (uint8_t)(cyls & 0xFFu); out_512[3] = (uint8_t)((cyls >> 8) & 0xFFu);
        out_512[6] = (uint8_t)(heads & 0xFFu); out_512[7] = (uint8_t)((heads >> 8) & 0xFFu);
        out_512[12] = (uint8_t)(spt & 0xFFu); out_512[13] = (uint8_t)((spt >> 8) & 0xFFu);
        put_ata_str(out_512 + 20u, drv->serial, 20u);
        put_ata_str(out_512 + 46u, drv->firmware, 8u);
        out_512[94] = 0x10u; out_512[95] = 0x80u;  /* word 47: max multiple = 16 */
        out_512[98] = 0x00u; out_512[99] = 0x03u;  /* word 49: LBA + DMA */
        out_512[106] = 0x03u; out_512[107] = 0x00u; /* word 53: 54-58 & 64-70 valid */
        out_512[108] = (uint8_t)(cyls & 0xFFu); out_512[109] = (uint8_t)((cyls >> 8) & 0xFFu);
        out_512[110] = (uint8_t)(heads & 0xFFu); out_512[111] = (uint8_t)((heads >> 8) & 0xFFu);
        out_512[112] = (uint8_t)(spt & 0xFFu); out_512[113] = (uint8_t)((spt >> 8) & 0xFFu);
        out_512[114] = (uint8_t)(cur_secs & 0xFFu);
        out_512[115] = (uint8_t)((cur_secs >> 8) & 0xFFu);
        out_512[116] = (uint8_t)((cur_secs >> 16) & 0xFFu);
        out_512[117] = (uint8_t)((cur_secs >> 24) & 0xFFu);
        out_512[118] = 0x10u; out_512[119] = 0x01u; /* word 59: multiple valid = 16 */
        out_512[126] = 0x07u; out_512[127] = 0x04u; /* word 63: MWDMA 0..2, MWDMA2 active */
        if (secs > 0x0FFFFFFFULL) {
            /* LBA48 supported (word 83 bit 10, word 86 bit 10, words 100..103) */
            out_512[166] = 0x00u; out_512[167] = 0x44u;
            out_512[172] = 0x00u; out_512[173] = 0x04u;
            out_512[200] = (uint8_t)(secs & 0xFFu);
            out_512[201] = (uint8_t)((secs >> 8) & 0xFFu);
            out_512[202] = (uint8_t)((secs >> 16) & 0xFFu);
            out_512[203] = (uint8_t)((secs >> 24) & 0xFFu);
            out_512[204] = (uint8_t)((secs >> 32) & 0xFFu);
            out_512[205] = (uint8_t)((secs >> 40) & 0xFFu);
            out_512[206] = (uint8_t)((secs >> 48) & 0xFFu);
            out_512[207] = (uint8_t)((secs >> 56) & 0xFFu);
        }
    } else {
        out_512[98] = 0x00u; out_512[99] = 0x02u;   /* word 49: LBA supported */
        out_512[106] = 0x02u; out_512[107] = 0x00u; /* word 53: word 64 valid */
    }

    put_ata_str(out_512 + 54u, drv->model, 40u);
    out_512[120] = (uint8_t)(secs28 & 0xFFu);
    out_512[121] = (uint8_t)((secs28 >> 8) & 0xFFu);
    out_512[122] = (uint8_t)((secs28 >> 16) & 0xFFu);
    out_512[123] = (uint8_t)((secs28 >> 24) & 0xFFu);
    out_512[128] = 0x03u; out_512[129] = 0x00u; /* word 64: PIO modes 3 & 4 */
}

int simh_proto_ide_read_sync(const SIMH_IDE_DRIVE *drv, uint64_t lba,
                              uint32_t count_512, uint8_t *buf)
{
    uint64_t off, bytes;
    if (!drv || !drv->present || drv->blk_id == SIMH_BLKIO_INVALID_ID)
        return -ENODEV;
    if (count_512 == 0u)
        return 0;
    if (lba >= drv->sectors_512 || (uint64_t)count_512 > drv->sectors_512 - lba)
        return -EIO;
    off = lba * 512ULL;
    bytes = (uint64_t)count_512 * 512ULL;
    if (bytes > 0xFFFFFFFFULL)
        return -EINVAL;
    return simh_blkio_read_sync(drv->blk_id, off, (uint32_t)bytes, buf);
}

int simh_proto_ide_write_sync(const SIMH_IDE_DRIVE *drv, uint64_t lba,
                               uint32_t count_512, const uint8_t *buf)
{
    uint64_t off, bytes;
    if (!drv || !drv->present || drv->blk_id == SIMH_BLKIO_INVALID_ID)
        return -ENODEV;
    if (drv->read_only || drv->is_atapi)
        return -EROFS;
    if (count_512 == 0u)
        return 0;
    if (lba >= drv->sectors_512 || (uint64_t)count_512 > drv->sectors_512 - lba)
        return -ENOSPC;
    off = lba * 512ULL;
    bytes = (uint64_t)count_512 * 512ULL;
    if (bytes > 0xFFFFFFFFULL)
        return -EINVAL;
    return simh_blkio_write_sync(drv->blk_id, off, (uint32_t)bytes, buf);
}

int simh_proto_ide_flush(const SIMH_IDE_DRIVE *drv)
{
    if (!drv || !drv->present || drv->blk_id == SIMH_BLKIO_INVALID_ID)
        return -ENODEV;
    if (drv->read_only || drv->is_atapi)
        return 0;
    return simh_blkio_flush_sync(drv->blk_id);
}

int simh_proto_ide_atapi_exec(SIMH_IDE_DRIVE *drv, const uint8_t cdb[12],
                               uint8_t *buf, uint32_t buf_cap,
                               uint32_t *out_len, bool *out_err)
{
    uint32_t resp_len = 0u;
    bool err = false;

    if (!drv || !cdb || !out_len || !out_err)
        return -EINVAL;
    *out_len = 0u;
    *out_err = false;
    if (!drv->present || !drv->is_atapi) {
        *out_err = true;
        return -ENODEV;
    }

    switch (cdb[0]) {
    case 0x00: /* TEST UNIT READY */
    case 0x1B: /* START/STOP UNIT */
    case 0x1E: /* PREVENT/ALLOW MEDIUM REMOVAL */
        break;
    case 0x03: /* REQUEST SENSE */
        if (buf_cap < 18u) {
            err = true;
            break;
        }
        memset(buf, 0, 18u);
        buf[0] = 0x70u;
        buf[2] = drv->sense_key;
        buf[7] = 10u;
        buf[12] = drv->sense_asc;
        buf[13] = drv->sense_ascq;
        drv->sense_key = 0u;
        drv->sense_asc = 0u;
        drv->sense_ascq = 0u;
        resp_len = 18u;
        break;
    case 0x12: { /* INQUIRY */
        uint32_t alloc = cdb[4] ? (uint32_t)cdb[4] : 36u;
        if (alloc > 96u)
            alloc = 96u;
        if (alloc > buf_cap)
            alloc = buf_cap;
        /* [SPC-3] §6.4.2: Reject EVPD=1 cleanly with ILLEGAL REQUEST / INVALID FIELD IN CDB. */
        if (cdb[1] & 0x01u) {
            drv->sense_key = 0x05u;
            drv->sense_asc = 0x24u;
            drv->sense_ascq = 0x00u;
            err = true;
            break;
        }
        memset(buf, 0, alloc);
        if (alloc >= 36u) {
            const char *prod = drv->model;
            size_t plen, flen;
            if (strncmp(prod, "SUN     ", 8u) == 0)
                prod += 8u;
            buf[0] = 0x05u; /* CD-ROM */
            buf[1] = 0x80u; /* Removable */
            buf[2] = 0x02u;
            buf[3] = 0x02u;
            buf[4] = 31u;
            memcpy(buf + 8, "SUN     ", 8u);
            memset(buf + 16, ' ', 16u);
            plen = strlen(prod);
            if (plen > 16u)
                plen = 16u;
            memcpy(buf + 16, prod, plen);
            memset(buf + 32, ' ', 4u);
            flen = strlen(drv->firmware);
            if (flen > 4u)
                flen = 4u;
            memcpy(buf + 32, drv->firmware, flen);
        }
        resp_len = alloc;
        break;
    }
    case 0x25: { /* READ CAPACITY(10) */
        uint64_t blks = drv->sectors_512 / 4ULL;
        uint32_t last = (blks > 0ULL) ? (uint32_t)((blks > 0xFFFFFFFFULL) ? 0xFFFFFFFFULL : (blks - 1ULL)) : 0u;
        if (buf_cap < 8u) {
            err = true;
            break;
        }
        memset(buf, 0, 8u);
        buf[0] = (uint8_t)(last >> 24);
        buf[1] = (uint8_t)(last >> 16);
        buf[2] = (uint8_t)(last >> 8);
        buf[3] = (uint8_t)last;
        buf[6] = 0x08u; /* 2048 bytes/block */
        buf[7] = 0x00u;
        resp_len = 8u;
        break;
    }
    case 0x08: /* READ(6) */
    case 0x28: /* READ(10) */
    case 0xA8: { /* READ(12) */
        uint32_t lba = (cdb[0] == 0x08u)
            ? (((uint32_t)(cdb[1] & 0x1Fu) << 16) | ((uint32_t)cdb[2] << 8) | cdb[3])
            : (((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
               ((uint32_t)cdb[4] << 8) | cdb[5]);
        uint32_t cnt = (cdb[0] == 0x08u)
            ? (cdb[4] ? (uint32_t)cdb[4] : 256u)
            : ((cdb[0] == 0x28u)
                ? (((uint32_t)cdb[7] << 8) | cdb[8])
                : (((uint32_t)cdb[6] << 24) | ((uint32_t)cdb[7] << 16) |
                   ((uint32_t)cdb[8] << 8) | cdb[9]));
        uint32_t max_cnt = buf_cap / 2048u;
        if (cnt > max_cnt)
            cnt = max_cnt;
        if (cnt > 0u && simh_proto_ide_read_sync(drv, (uint64_t)lba * 4ULL, cnt * 4u, buf) == 0) {
            resp_len = cnt * 2048u;
        } else {
            drv->sense_key = 0x05u;
            drv->sense_asc = 0x21u; /* LBA out of range */
            drv->sense_ascq = 0x00u;
            err = true;
        }
        break;
    }
    case 0x43: { /* READ TOC */
        uint32_t alloc = ((uint32_t)cdb[7] << 8) | cdb[8];
        if (alloc == 0u || alloc > 12u)
            alloc = 12u;
        if (alloc > buf_cap)
            alloc = buf_cap;
        memset(buf, 0, alloc);
        if (alloc >= 4u) {
            buf[0] = 0u; buf[1] = 10u; buf[2] = 1u; buf[3] = 1u;
        }
        if (alloc >= 7u) {
            buf[5] = 0x14u; buf[6] = 1u;
        }
        resp_len = alloc;
        break;
    }
    case 0x1A: /* MODE SENSE(6) */
    case 0x5A: /* MODE SENSE(10) */
        if (buf_cap < 8u) {
            err = true;
            break;
        }
        memset(buf, 0, 8u);
        resp_len = 8u;
        break;
    default:
        drv->sense_key = 0x05u;
        drv->sense_asc = 0x20u; /* Invalid Command Operation Code */
        drv->sense_ascq = 0x00u;
        err = true;
        break;
    }

    *out_len = resp_len;
    *out_err = err;
    return err ? -EIO : 0;
}
