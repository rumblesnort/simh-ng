/* simh_proto_scsi.c: Architecture-neutral SCSI-2/3 target wrapper (Layer 2)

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
     [SPC-3]  INCITS 408-2005 SCSI Primary Commands - 3
     [SBC-2]  INCITS 405-2005 SCSI Block Commands - 2
     [SSC-2]  INCITS 380-2003 SCSI Stream Commands - 2
*/

#include "simh_proto_scsi.h"

#include <errno.h>
#include <string.h>

typedef struct SCSI_PRESET_INFO {
    uint8_t     dev_type;
    bool        removable;
    uint32_t    block_size;
    uint8_t     density_code;
    const char *name;
    const char *vendor;
    const char *product;
    const char *revision;
} SCSI_PRESET_INFO;

static const SCSI_PRESET_INFO g_presets[] = {
    /* SIMH_SCSI_DISK_UNIPACK */
    { 0x00u, false, 512u,  0x00u, "UNIPACK",   "SUN     ", "UNIPACK 9G      ", "1.0 " },
    /* SIMH_SCSI_DISK_MULTIPACK */
    { 0x00u, false, 512u,  0x00u, "MULTIPACK", "SUN     ", "MULTIPACK 18G   ", "1.0 " },
    /* SIMH_SCSI_CDROM_SUN */
    { 0x05u, true,  2048u, 0x00u, "CDROM",     "SUN     ", "CD-ROM XM-6201TA", "1.0 " },
    /* SIMH_SCSI_TAPE_DDS3 */
    { 0x01u, true,  512u,  0x25u, "DDS3",      "SONY    ", "SDT-9000        ", "0100" },
    /* SIMH_SCSI_TAPE_DDS4 */
    { 0x01u, true,  512u,  0x26u, "DDS4",      "SONY    ", "SDT-10000       ", "0100" },
    /* SIMH_SCSI_TAPE_EXB8505 */
    { 0x01u, true,  512u,  0x15u, "EXB8505",   "EXABYTE ", "EXB-8505        ", "0793" },
    /* SIMH_SCSI_TAPE_DLT7000 */
    { 0x01u, true,  512u,  0x1Bu, "DLT7000",   "QUANTUM ", "DLT7000         ", "245F" },
    /* SIMH_SCSI_SUN_4_2G (FB-030) */
    { 0x00u, false, 512u,  0x00u, "SUN4.2G",   "SEAGATE ", "ST34371W SUN4.2G", "7462" },
    /* SIMH_SCSI_SUN_9_0G (FB-030) */
    { 0x00u, false, 512u,  0x00u, "SUN9.0G",   "SEAGATE ", "ST39102LCSUN9.0G", "6244" },
    /* SIMH_SCSI_SUN_18G (FB-030) */
    { 0x00u, false, 512u,  0x00u, "SUN18G",    "SEAGATE ", "ST318203LSUN18G ", "034A" },
    /* SIMH_SCSI_SUN_XM6201 (FB-030) */
    { 0x05u, true,  2048u, 0x00u, "XM6201",    "TOSHIBA ", "XM6201TASUN32XCD", "1103" },
    /* SIMH_SCSI_SUN_36G (Sun X6728A / Enterprise 450 36.4 GB Ultra-160 SCA) */
    { 0x00u, false, 512u,  0x00u, "SUN36G",    "SEAGATE ", "ST336704LSUN36G ", "0326" }
};

static void copy_fixed(char *dst, size_t dst_sz, const char *src)
{
    size_t cap = (dst_sz > 0u) ? (dst_sz - 1u) : 0u;
    size_t n = 0u;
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

static void set_check(SIMH_SCSI_DEV *dev, SIMH_SCSI_RESP *resp,
                      uint8_t key, uint8_t asc, uint8_t ascq)
{
    dev->sense_key = key;
    dev->sense_asc = asc;
    dev->sense_ascq = ascq;
    resp->status = 0x02u; /* CHECK CONDITION */
    resp->data_dir = SIMH_SCSI_DIR_NONE;
    resp->data_len = 0u;
}

void simh_proto_scsi_init_dev(SIMH_SCSI_DEV *dev, SIMH_SCSI_PRESET preset,
                              uint32_t blk_id, uint64_t size_bytes, bool read_only,
                              const char *serial)
{
    const SCSI_PRESET_INFO *p;
    if (!dev)
        return;
    memset(dev, 0, sizeof(*dev));
    if ((uint32_t)preset >= (uint32_t)(sizeof(g_presets) / sizeof(g_presets[0])))
        preset = SIMH_SCSI_DISK_UNIPACK;
    p = &g_presets[preset];
    dev->blk_id = blk_id;
    dev->present = (blk_id != SIMH_BLKIO_INVALID_ID);
    dev->removable = p->removable;
    dev->read_only = read_only || (p->dev_type == 0x05u);
    dev->dev_type = p->dev_type;
    dev->block_size = p->block_size;
    dev->density_code = p->density_code;
    dev->block_count = (p->block_size > 0u) ? (size_bytes / p->block_size) : 0u;
    copy_fixed(dev->vendor, sizeof(dev->vendor), p->vendor);
    copy_fixed(dev->product, sizeof(dev->product), p->product);
    copy_fixed(dev->revision, sizeof(dev->revision), p->revision);
    copy_fixed(dev->serial, sizeof(dev->serial), serial ? serial : "SNG0-0000-0001");
    if (dev->present && dev->dev_type == 0x01u) {
        void *tctx = NULL;
        const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops(blk_id, &tctx);
        if (tops && tops->get_stats) {
            uint8_t dens = 0u;
            uint32_t fms = 0u;
            if (tops->get_stats(tctx, NULL, NULL, &fms, &dens) == 0) {
                dev->tape_filemarks = fms;
                if (dens != 0u)
                    dev->density_code = dens;
            }
        }
    }
}

static bool ascii_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'a' && ca <= 'z') ca = (unsigned char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (unsigned char)(cb - 'a' + 'A');
        if (ca != cb)
            return false;
    }
    return (*a == '\0' && *b == '\0');
}

bool simh_proto_scsi_preset_by_name(const char *name, SIMH_SCSI_PRESET *out)
{
    uint32_t i, n;
    if (!name || !name[0] || !out)
        return false;
    n = (uint32_t)(sizeof(g_presets) / sizeof(g_presets[0]));
    for (i = 0u; i < n; i++) {
        if (ascii_ieq(name, g_presets[i].name)) {
            *out = (SIMH_SCSI_PRESET)i;
            return true;
        }
    }
    /* Friendly aliases from PERIPHERAL_IDENTITY_CATALOG.md */
    if (ascii_ieq(name, "SUN_SCSI_4G"))   { *out = SIMH_SCSI_SUN_4_2G;  return true; }
    if (ascii_ieq(name, "SUN_SCSI_9G"))   { *out = SIMH_SCSI_SUN_9_0G;  return true; }
    if (ascii_ieq(name, "SUN_SCSI_18G"))  { *out = SIMH_SCSI_SUN_18G;   return true; }
    if (ascii_ieq(name, "SUN_SCSI_36G"))  { *out = SIMH_SCSI_SUN_36G;   return true; }
    if (ascii_ieq(name, "SUN_SCSI_CD"))   { *out = SIMH_SCSI_SUN_XM6201; return true; }
    if (ascii_ieq(name, "SUN_DDS3"))      { *out = SIMH_SCSI_TAPE_DDS3; return true; }
    if (ascii_ieq(name, "SUN_DDS4"))      { *out = SIMH_SCSI_TAPE_DDS4; return true; }
    if (ascii_ieq(name, "SUN_EXB8505"))   { *out = SIMH_SCSI_TAPE_EXB8505; return true; }
    if (ascii_ieq(name, "SUN_DLT7000"))   { *out = SIMH_SCSI_TAPE_DLT7000; return true; }
    if (ascii_ieq(name, "DDS-3"))         { *out = SIMH_SCSI_TAPE_DDS3; return true; }
    if (ascii_ieq(name, "DDS-4"))         { *out = SIMH_SCSI_TAPE_DDS4; return true; }
    if (ascii_ieq(name, "EXB-8505"))      { *out = SIMH_SCSI_TAPE_EXB8505; return true; }
    return false;
}

const char *simh_proto_scsi_preset_name(SIMH_SCSI_PRESET preset)
{
    uint32_t idx = (uint32_t)preset;
    uint32_t n = (uint32_t)(sizeof(g_presets) / sizeof(g_presets[0]));
    if (idx >= n)
        idx = (uint32_t)SIMH_SCSI_DISK_UNIPACK;
    return g_presets[idx].name;
}

void simh_proto_scsi_format_serial(char *dst, uint32_t dst_sz,
                                   const char *arch_code, uint32_t bus_id,
                                   uint32_t unit_id, uint32_t preset_id)
{
    static const char hex[] = "0123456789ABCDEF";
    char a0 = 'S', a1 = 'P';
    uint32_t hash = 0x5A3Cu ^ (bus_id * 0x131u) ^ (unit_id * 0x271u) ^ (preset_id * 0x9E3u);
    char tmp[17];
    uint32_t n;
    if (!dst || dst_sz == 0u)
        return;
    if (arch_code && arch_code[0]) {
        a0 = arch_code[0];
        if (arch_code[1]) a1 = arch_code[1];
    }
    tmp[0]  = 'S';
    tmp[1]  = 'N';
    tmp[2]  = a0;
    tmp[3]  = a1;
    tmp[4]  = '-';
    tmp[5]  = hex[(bus_id >> 4) & 0xFu];
    tmp[6]  = hex[bus_id & 0xFu];
    tmp[7]  = hex[(unit_id >> 4) & 0xFu];
    tmp[8]  = hex[unit_id & 0xFu];
    tmp[9]  = '-';
    tmp[10] = hex[(hash >> 12) & 0xFu];
    tmp[11] = hex[(hash >> 8) & 0xFu];
    tmp[12] = hex[(hash >> 4) & 0xFu];
    tmp[13] = hex[hash & 0xFu];
    tmp[14] = ' ';
    tmp[15] = ' ';
    tmp[16] = '\0';
    n = (dst_sz - 1u < 16u) ? (dst_sz - 1u) : 16u;
    memcpy(dst, tmp, n);
    dst[n] = '\0';
}

int simh_proto_scsi_commit_write(SIMH_SCSI_DEV *dev, uint64_t byte_offset,
                                  uint32_t len, const uint8_t *data_buf)
{
    uint64_t cap;
    int st;
    if (!dev || !dev->present || dev->blk_id == SIMH_BLKIO_INVALID_ID)
        return -ENODEV;
    if (dev->read_only)
        return -EROFS;
    if (len == 0u)
        return 0;
    if (dev->dev_type == 0x01u) {
        void *tctx = NULL;
        const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops(dev->blk_id, &tctx);
        if (tops && tops->write_record) {
            (void)simh_blkio_drain_target(dev->blk_id);
            st = tops->write_record(tctx, data_buf, len);
            if (st == 0)
                dev->tape_pos_bytes += len;
            return st;
        }
    }
    cap = dev->block_count * (uint64_t)dev->block_size;
    if (cap > 0u && (byte_offset > cap || (uint64_t)len > cap - byte_offset))
        return -ENOSPC;
    st = simh_blkio_write_sync(dev->blk_id, byte_offset, len, data_buf);
    if (st == 0 && dev->dev_type == 0x01u)
        dev->tape_pos_bytes = byte_offset + len;
    return st;
}

int simh_proto_scsi_exec_cdb(SIMH_SCSI_DEV *dev, const uint8_t *cdb, uint32_t cdb_len,
                              uint8_t *data_buf, uint32_t data_cap,
                              SIMH_SCSI_RESP *resp)
{
    uint8_t op;
    if (!dev || !cdb || cdb_len == 0u || !resp)
        return -EINVAL;
    memset(resp, 0, sizeof(*resp));
    if (!dev->present) {
        set_check(dev, resp, 0x02u, 0x3Au, 0x00u); /* NOT READY / MEDIUM NOT PRESENT */
        return -ENODEV;
    }

    op = cdb[0];
    switch (op) {
    case 0x00: /* TEST UNIT READY */
    case 0x16: /* RESERVE(6) */
    case 0x17: /* RELEASE(6) */
    case 0x1B: /* START/STOP UNIT / LOAD/UNLOAD */
    case 0x1D: /* SEND DIAGNOSTIC */
    case 0x1E: /* PREVENT/ALLOW MEDIUM REMOVAL */
        return 0;

    case 0x01: /* [SSC-2] REWIND */
        if (dev->dev_type != 0x01u) {
            set_check(dev, resp, 0x05u, 0x20u, 0x00u);
            return -ENOTSUP;
        }
        {
            void *tctx = NULL;
            const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops(dev->blk_id, &tctx);
            if (tops && tops->rewind) {
                (void)simh_blkio_drain_target(dev->blk_id);
                (void)tops->rewind(tctx);
            }
        }
        dev->tape_pos_bytes = 0u;
        dev->tape_file_no = 0u;
        dev->tape_eom = false;
        dev->sense_filemark = false;
        dev->sense_ili = false;
        dev->sense_valid = false;
        dev->sense_info = 0u;
        return 0;

    case 0x03: { /* [SPC-3] REQUEST SENSE */
        uint32_t alloc = (cdb_len >= 5u && cdb[4]) ? (uint32_t)cdb[4] : 18u;
        if (alloc > 18u)
            alloc = 18u;
        if (alloc > data_cap)
            alloc = data_cap;
        if (!data_buf || alloc < 14u) {
            set_check(dev, resp, 0x05u, 0x24u, 0x00u);
            return -EINVAL;
        }
        memset(data_buf, 0, alloc);
        data_buf[0] = (uint8_t)(0x70u | (dev->sense_valid ? 0x80u : 0x00u));
        data_buf[2] = (uint8_t)(dev->sense_key |
                                (dev->sense_filemark ? 0x80u : 0x00u) |
                                (dev->sense_ili ? 0x20u : 0x00u));
        if (dev->sense_valid) {
            data_buf[3] = (uint8_t)(dev->sense_info >> 24);
            data_buf[4] = (uint8_t)(dev->sense_info >> 16);
            data_buf[5] = (uint8_t)(dev->sense_info >> 8);
            data_buf[6] = (uint8_t)dev->sense_info;
        }
        data_buf[7] = 10u;
        data_buf[12] = dev->sense_asc;
        data_buf[13] = dev->sense_ascq;
        dev->sense_key = 0u;
        dev->sense_asc = 0u;
        dev->sense_ascq = 0u;
        dev->sense_filemark = false;
        dev->sense_ili = false;
        dev->sense_valid = false;
        dev->sense_info = 0u;
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = alloc;
        return 0;
    }

    case 0x05: { /* [SSC-2] READ BLOCK LIMITS */
        if (dev->dev_type != 0x01u) {
            set_check(dev, resp, 0x05u, 0x20u, 0x00u);
            return -ENOTSUP;
        }
        if (!data_buf || data_cap < 6u)
            return -EINVAL;
        memset(data_buf, 0, 6u);
        /* Max 128 KiB (0x020000), Min 1 byte (0x0001) */
        data_buf[1] = 0x02u; data_buf[2] = 0x00u; data_buf[3] = 0x00u;
        data_buf[4] = 0x00u; data_buf[5] = 0x01u;
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = 6u;
        return 0;
    }

    case 0x12: { /* [SPC-3] §6.4 INQUIRY */
        uint32_t alloc = (cdb_len >= 5u && cdb[4]) ? (uint32_t)cdb[4] : 36u;
        if (alloc > 96u)
            alloc = 96u;
        if (alloc > data_cap)
            alloc = data_cap;
        if (!data_buf)
            return -EINVAL;
        if (cdb_len >= 3u && (cdb[1] & 0x01u)) {
            uint8_t page = cdb[2];
            memset(data_buf, 0, alloc);
            if (page == 0x00u && alloc >= 6u) {
                data_buf[0] = dev->dev_type;
                data_buf[1] = 0x00u;
                data_buf[3] = 2u;
                data_buf[4] = 0x00u;
                data_buf[5] = 0x80u;
                resp->data_dir = SIMH_SCSI_DIR_IN;
                resp->data_len = alloc;
                return 0;
            }
            if (page == 0x80u && alloc >= 20u) {
                data_buf[0] = dev->dev_type;
                data_buf[1] = 0x80u;
                data_buf[3] = 16u;
                memcpy(data_buf + 4, dev->serial, 16u);
                resp->data_dir = SIMH_SCSI_DIR_IN;
                resp->data_len = alloc;
                return 0;
            }
            set_check(dev, resp, 0x05u, 0x24u, 0x00u);
            return -EINVAL;
        }
        memset(data_buf, 0, alloc);
        if (alloc >= 36u) {
            data_buf[0] = dev->dev_type;
            data_buf[1] = dev->removable ? 0x80u : 0x00u;
            data_buf[2] = 0x02u; /* SCSI-2 */
            data_buf[3] = 0x02u; /* Response data format 2 */
            data_buf[4] = 31u;   /* Additional length */
            data_buf[7] = (dev->dev_type == 0x00u) ? 0x10u : 0x00u; /* Sync */
            memcpy(data_buf + 8,  dev->vendor, 8u);
            memcpy(data_buf + 16, dev->product, 16u);
            memcpy(data_buf + 32, dev->revision, 4u);
        }
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = alloc;
        return 0;
    }

    case 0x25: { /* [SBC-2] READ CAPACITY(10) */
        uint32_t last;
        if (dev->dev_type == 0x01u) {
            set_check(dev, resp, 0x05u, 0x20u, 0x00u);
            return -ENOTSUP;
        }
        if (!data_buf || data_cap < 8u)
            return -EINVAL;
        last = (dev->block_count > 0ULL)
            ? (uint32_t)((dev->block_count > 0xFFFFFFFFULL) ? 0xFFFFFFFFULL : (dev->block_count - 1ULL))
            : 0u;
        memset(data_buf, 0, 8u);
        data_buf[0] = (uint8_t)(last >> 24);
        data_buf[1] = (uint8_t)(last >> 16);
        data_buf[2] = (uint8_t)(last >> 8);
        data_buf[3] = (uint8_t)last;
        data_buf[4] = (uint8_t)(dev->block_size >> 24);
        data_buf[5] = (uint8_t)(dev->block_size >> 16);
        data_buf[6] = (uint8_t)(dev->block_size >> 8);
        data_buf[7] = (uint8_t)dev->block_size;
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = 8u;
        return 0;
    }

    case 0x08: /* READ(6) */
    case 0x28: { /* READ(10) */
        uint64_t off;
        uint32_t len;
        int st;
        if (!data_buf)
            return -EINVAL;
        if (dev->dev_type == 0x01u) {
            bool fixed = (cdb_len >= 2u) && ((cdb[1] & 0x01u) != 0u);
            uint32_t xfer = ((uint32_t)cdb[2] << 16) | ((uint32_t)cdb[3] << 8) | cdb[4];
            void *tctx = NULL;
            const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops(dev->blk_id, &tctx);
            len = fixed ? (xfer * dev->block_size) : xfer;
            off = dev->tape_pos_bytes;
            if (len > data_cap) {
                set_check(dev, resp, 0x05u, 0x24u, 0x00u);
                return -EINVAL;
            }
            if (len == 0u)
                return 0;
            if (tops && tops->read_stream) {
                uint32_t got = 0u;
                bool hit_fm = false, hit_eod = false, hit_ili = false;
                (void)simh_blkio_drain_target(dev->blk_id);
                st = tops->read_stream(tctx, fixed, len, data_buf, &got, &hit_fm, &hit_eod, &hit_ili);
                if (st != 0) {
                    set_check(dev, resp, 0x03u, 0x11u, 0x00u);
                    return st;
                }
                dev->tape_pos_bytes += got;
                if (hit_fm) {
                    dev->tape_file_no++;
                    set_check(dev, resp, 0x00u, 0x00u, 0x01u); /* FILEMARK DETECTED */
                    dev->sense_filemark = true;
                    dev->sense_valid = true;
                    dev->sense_info = fixed ? ((len - got) / dev->block_size) : (len - got);
                    resp->data_dir = (got > 0u) ? SIMH_SCSI_DIR_IN : SIMH_SCSI_DIR_NONE;
                    resp->data_len = got;
                    return 0;
                }
                if (hit_eod) {
                    dev->tape_eom = true;
                    set_check(dev, resp, 0x08u, 0x00u, 0x05u); /* BLANK CHECK / EOD */
                    dev->sense_valid = true;
                    dev->sense_info = fixed ? ((len - got) / dev->block_size) : (len - got);
                    resp->data_dir = (got > 0u) ? SIMH_SCSI_DIR_IN : SIMH_SCSI_DIR_NONE;
                    resp->data_len = got;
                    return 0;
                }
                resp->data_dir = SIMH_SCSI_DIR_IN;
                resp->data_len = got;
                return 0;
            }
        } else {
            uint64_t lba = (op == 0x08u)
                ? (uint64_t)(((uint32_t)(cdb[1] & 0x1Fu) << 16) | ((uint32_t)cdb[2] << 8) | cdb[3])
                : (uint64_t)(((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
                             ((uint32_t)cdb[4] << 8) | cdb[5]);
            uint32_t cnt = (op == 0x08u)
                ? (cdb[4] ? (uint32_t)cdb[4] : 256u)
                : (((uint32_t)cdb[7] << 8) | cdb[8]);
            if (lba >= dev->block_count || (uint64_t)cnt > dev->block_count - lba) {
                set_check(dev, resp, 0x05u, 0x21u, 0x00u);
                return -EIO;
            }
            off = lba * (uint64_t)dev->block_size;
            len = cnt * dev->block_size;
        }
        if (len > data_cap) {
            set_check(dev, resp, 0x05u, 0x24u, 0x00u);
            return -EINVAL;
        }
        if (len == 0u)
            return 0;
        st = simh_blkio_read_sync(dev->blk_id, off, len, data_buf);
        if (st != 0) {
            set_check(dev, resp, 0x03u, 0x11u, 0x00u); /* MEDIUM ERROR */
            return st;
        }
        if (dev->dev_type == 0x01u)
            dev->tape_pos_bytes = off + len;
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = len;
        return 0;
    }

    case 0x0A: /* WRITE(6) */
    case 0x2A: { /* WRITE(10) */
        uint64_t off;
        uint32_t len;
        if (dev->read_only) {
            set_check(dev, resp, 0x07u, 0x27u, 0x00u); /* DATA PROTECT / WRITE PROTECTED */
            return -EROFS;
        }
        if (dev->dev_type == 0x01u) {
            bool fixed = (cdb_len >= 2u) && ((cdb[1] & 0x01u) != 0u);
            uint32_t xfer = ((uint32_t)cdb[2] << 16) | ((uint32_t)cdb[3] << 8) | cdb[4];
            len = fixed ? (xfer * dev->block_size) : xfer;
            off = dev->tape_pos_bytes;
        } else {
            uint64_t lba = (op == 0x0Au)
                ? (uint64_t)(((uint32_t)(cdb[1] & 0x1Fu) << 16) | ((uint32_t)cdb[2] << 8) | cdb[3])
                : (uint64_t)(((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
                             ((uint32_t)cdb[4] << 8) | cdb[5]);
            uint32_t cnt = (op == 0x0Au)
                ? (cdb[4] ? (uint32_t)cdb[4] : 256u)
                : (((uint32_t)cdb[7] << 8) | cdb[8]);
            if (lba >= dev->block_count || (uint64_t)cnt > dev->block_count - lba) {
                set_check(dev, resp, 0x05u, 0x21u, 0x00u);
                return -ENOSPC;
            }
            off = lba * (uint64_t)dev->block_size;
            len = cnt * dev->block_size;
        }
        resp->data_dir = SIMH_SCSI_DIR_OUT;
        resp->data_len = len;
        resp->write_offset = off;
        resp->write_len = len;
        return 0;
    }

    case 0x10: { /* [SSC-2] WRITE FILEMARKS(6) */
        uint32_t cnt;
        void *tctx = NULL;
        const SIMH_BLKIO_TAPE_OPS *tops;
        if (dev->dev_type != 0x01u) {
            set_check(dev, resp, 0x05u, 0x20u, 0x00u);
            return -ENOTSUP;
        }
        if (dev->read_only) {
            set_check(dev, resp, 0x07u, 0x27u, 0x00u);
            return -EROFS;
        }
        cnt = ((uint32_t)cdb[2] << 16) | ((uint32_t)cdb[3] << 8) | cdb[4];
        tops = simh_blkio_get_tape_ops(dev->blk_id, &tctx);
        if (tops && tops->write_filemarks) {
            int st;
            (void)simh_blkio_drain_target(dev->blk_id);
            st = tops->write_filemarks(tctx, cnt);
            if (st != 0) {
                set_check(dev, resp, 0x03u, 0x0Cu, 0x00u);
                return st;
            }
            if (tops->get_stats)
                (void)tops->get_stats(tctx, NULL, NULL, &dev->tape_filemarks, NULL);
            else
                dev->tape_filemarks += cnt;
            dev->tape_file_no += cnt;
            return 0;
        }
        dev->tape_filemarks += cnt;
        dev->tape_file_no += cnt;
        return simh_blkio_flush_sync(dev->blk_id);
    }

    case 0x11: { /* [SSC-2] SPACE(6) */
        uint8_t code;
        int32_t cnt;
        void *tctx = NULL;
        const SIMH_BLKIO_TAPE_OPS *tops;
        if (dev->dev_type != 0x01u) {
            set_check(dev, resp, 0x05u, 0x20u, 0x00u);
            return -ENOTSUP;
        }
        code = cdb[1] & 0x07u;
        cnt = (int32_t)(((uint32_t)cdb[2] << 16) | ((uint32_t)cdb[3] << 8) | cdb[4]);
        if (cnt & 0x00800000)
            cnt |= (int32_t)0xFF000000u;
        tops = simh_blkio_get_tape_ops(dev->blk_id, &tctx);
        if (tops && tops->space) {
            int32_t moved = 0;
            bool hit_fm = false, hit_eod = false;
            int st;
            (void)simh_blkio_drain_target(dev->blk_id);
            st = tops->space(tctx, code, cnt, &moved, &hit_fm, &hit_eod);
            if (st != 0) {
                set_check(dev, resp, 0x05u, 0x24u, 0x00u);
                return st;
            }
            if (code == 1u) {
                int64_t nf = (int64_t)dev->tape_file_no + (int64_t)moved;
                dev->tape_file_no = (nf > 0) ? (uint32_t)nf : 0u;
            }
            if (hit_fm) {
                set_check(dev, resp, 0x00u, 0x00u, 0x01u);
                dev->sense_filemark = true;
            } else if (hit_eod) {
                dev->tape_eom = true;
                set_check(dev, resp, 0x08u, 0x00u, 0x05u);
            }
            return 0;
        }
        if (code == 0x00u) { /* blocks */
            int64_t delta = (int64_t)cnt * (int64_t)dev->block_size;
            if (delta < 0 && (uint64_t)(-delta) > dev->tape_pos_bytes)
                dev->tape_pos_bytes = 0u;
            else
                dev->tape_pos_bytes = (uint64_t)((int64_t)dev->tape_pos_bytes + delta);
        } else if (code == 0x03u) { /* EOD */
            dev->tape_pos_bytes = dev->block_count * (uint64_t)dev->block_size;
            dev->tape_eom = true;
        }
        return 0;
    }

    case 0x35: { /* [SBC-2] SYNCHRONIZE CACHE(10) */
        int st = simh_blkio_flush_sync(dev->blk_id);
        if (st != 0)
            set_check(dev, resp, 0x04u, 0x00u, 0x00u);
        return st;
    }

    case 0x15: /* MODE SELECT(6) */
        return 0;

    case 0x1A: /* MODE SENSE(6) */
    case 0x5A: { /* MODE SENSE(10) */
        uint32_t len = (op == 0x1Au) ? 12u : 16u;
        uint32_t alloc;
        if (op == 0x1Au)
            alloc = (cdb_len >= 5u && cdb[4]) ? (uint32_t)cdb[4] : len;
        else
            alloc = (cdb_len >= 9u) ? (((uint32_t)cdb[7] << 8) | cdb[8]) : len;
        if (alloc == 0u || alloc > len)
            alloc = len;
        if (alloc > data_cap)
            alloc = data_cap;
        if (!data_buf || alloc < 4u)
            return -EINVAL;
        memset(data_buf, 0, len <= data_cap ? len : alloc);
        if (op == 0x1Au) {
            data_buf[0] = (uint8_t)(len - 1u);
            data_buf[2] = (uint8_t)((dev->read_only ? 0x80u : 0x00u) |
                                    ((dev->dev_type == 0x01u) ? 0x10u : 0x00u));
            data_buf[3] = 8u; /* block descriptor length */
            if (alloc >= 12u) {
                data_buf[4]  = dev->density_code;
                data_buf[9]  = (uint8_t)(dev->block_size >> 16);
                data_buf[10] = (uint8_t)(dev->block_size >> 8);
                data_buf[11] = (uint8_t)dev->block_size;
            }
        } else {
            data_buf[1] = (uint8_t)(len - 2u);
            data_buf[3] = (uint8_t)((dev->read_only ? 0x80u : 0x00u) |
                                    ((dev->dev_type == 0x01u) ? 0x10u : 0x00u));
            data_buf[7] = 8u;
            if (alloc >= 16u) {
                data_buf[8]  = dev->density_code;
                data_buf[13] = (uint8_t)(dev->block_size >> 16);
                data_buf[14] = (uint8_t)(dev->block_size >> 8);
                data_buf[15] = (uint8_t)dev->block_size;
            }
        }
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = alloc;
        return 0;
    }

    case 0xA0: { /* [SPC-3] REPORT LUNS */
        uint32_t alloc = (cdb_len >= 10u)
            ? (((uint32_t)cdb[6] << 24) | ((uint32_t)cdb[7] << 16) |
               ((uint32_t)cdb[8] << 8) | cdb[9])
            : 16u;
        if (alloc < 16u)
            alloc = 16u;
        if (alloc > 16u)
            alloc = 16u;
        if (alloc > data_cap)
            alloc = data_cap;
        if (!data_buf || alloc < 8u)
            return -EINVAL;
        memset(data_buf, 0, alloc);
        data_buf[3] = 8u; /* 1 LUN (8 bytes) */
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = alloc;
        return 0;
    }

    case 0x43: { /* READ TOC (CD-ROM) */
        uint32_t alloc = (cdb_len >= 9u) ? (((uint32_t)cdb[7] << 8) | cdb[8]) : 12u;
        if (dev->dev_type != 0x05u) {
            set_check(dev, resp, 0x05u, 0x20u, 0x00u);
            return -ENOTSUP;
        }
        if (alloc == 0u || alloc > 12u)
            alloc = 12u;
        if (alloc > data_cap)
            alloc = data_cap;
        if (!data_buf)
            return -EINVAL;
        memset(data_buf, 0, alloc);
        if (alloc >= 4u) {
            data_buf[0] = 0u; data_buf[1] = 10u; data_buf[2] = 1u; data_buf[3] = 1u;
        }
        if (alloc >= 7u) {
            data_buf[5] = 0x14u; data_buf[6] = 1u;
        }
        resp->data_dir = SIMH_SCSI_DIR_IN;
        resp->data_len = alloc;
        return 0;
    }

    default:
        set_check(dev, resp, 0x05u, 0x20u, 0x00u); /* Invalid Command Operation Code */
        return -ENOTSUP;
    }
}
