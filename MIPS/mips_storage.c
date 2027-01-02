/* mips_storage.c: Shared MIPS Layer 1 SIMH-ZBLK adapter & FB-030 storage presets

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

#include "mips_storage.h"
#include "simh_blkio.h"
#include "simh_zblk.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <io.h>
#define mips_open  _open
#define mips_close _close
#define MIPS_O_BINARY _O_BINARY
#else
#include <unistd.h>
#define mips_open  open
#define mips_close close
#define MIPS_O_BINARY 0
#endif

#if defined(MIPS_MACH_MIPSFAIR) || defined(MIPS_MACH_ISIS)
#define MIPS_STORAGE_HAS_SIM_SCSI 0
#else
#define MIPS_STORAGE_HAS_SIM_SCSI 1
#endif

/* ==================== FB-030 Era-Appropriate MIPS Storage Presets ==================== */
/* Strictly zero "(C) DEC" or trademarked copyright strings in INQUIRY fields;
 * vendor/product/rev fields are padded cleanly with ASCII space (0x20) on wire. */
static const MIPS_STORAGE_PRESET g_mips_presets[] = {
    /* DEC MIPS (ds5900, pmax, maxine, 3min, 3max, 3maxplus, mipsmate, mipsfair) */
    { "RZ25L",     "dec_rz25l",  SCSI_DISK,  FALSE, 512u,  1044922u,  0x00u, "DEC",     "RZ25L",            "0006" },
    { "RZ26L",     "dec_rz26l",  SCSI_DISK,  FALSE, 512u,  2050859u,  0x00u, "DEC",     "RZ26L",            "0440" },
    { "RZ28M",     "dec_rz28m",  SCSI_DISK,  FALSE, 512u,  4101718u,  0x00u, "DEC",     "RZ28M",            "0568" },
    { "RZ29B",     "dec_rz29b",  SCSI_DISK,  FALSE, 512u,  8399364u,  0x00u, "DEC",     "RZ29B",            "0016" },
    { "RZ1DB",     "dec_rz1db",  SCSI_DISK,  FALSE, 512u,  17773524u, 0x00u, "DEC",     "RZ1DB-CS",         "0372" },
    { "RRD46",     "dec_rrd46",  SCSI_CDROM, TRUE,  512u,  1160156u,  0x00u, "DEC",     "RRD46",            "0557" },
    { "TLZ06",     "dec_tlz06",  SCSI_TAPE,  TRUE,  0u,    0u,        0x13u, "DEC",     "TLZ06",            "04B1" },
    { "TZ88",      "dec_tz88",   SCSI_TAPE,  TRUE,  0u,    0u,        0x1Bu, "DEC",     "TZ88",             "0016" },
    /* SGI Indy (ip22) */
    { "sgi_2g",    "IBM_DORS",   SCSI_DISK,  FALSE, 512u,  4101718u,  0x00u, "IBM",     "DORS-32160",       "WA6A" },
    { "sgi_4g",    "IBM_DCAS",   SCSI_DISK,  FALSE, 512u,  8399364u,  0x00u, "IBM",     "DCAS-34330",       "S65A" },
    { "sgi_9g",    "ST39173N",   SCSI_DISK,  FALSE, 512u,  17773524u, 0x00u, "SEAGATE", "ST39173N",         "5958" },
    { "sgi_cd",    "XM-5701TA",  SCSI_CDROM, TRUE,  512u,  1160156u,  0x00u, "TOSHIBA", "XM-5701TA",        "0167" },
    { "ip27_9g",   "ST39102LC",  SCSI_DISK,  FALSE, 512u,  17783240u, 0x00u, "SEAGATE", "ST39102LC",        "0004" },
    { "ip27_cd",   "XM-6201",    SCSI_CDROM, TRUE,  2048u, 332800u,   0x00u, "TOSHIBA", "XM-6201TA",        "1099" },
    /* MIPS Magnum (magnum) */
    { "magnum_2g", "TM2110S",    SCSI_DISK,  FALSE, 512u,  4101718u,  0x00u, "QUANTUM", "FIREBALL_TM2110S", "300X" },
    /* Sony NEWS (news5000) */
    { "news_4g",   "IBM_DFHS",   SCSI_DISK,  FALSE, 512u,  8399364u,  0x00u, "IBM",     "DFHS",             "4141" },
    { "news_cd",   "CDU-561",    SCSI_CDROM, TRUE,  512u,  1160156u,  0x00u, "SONY",    "CDU-561",          "1.8k" }
};

#define MIPS_STORAGE_MAX_SLOTS 32u

typedef struct MIPS_UNIT_STATE {
    const UNIT                *uptr;
    const MIPS_STORAGE_PRESET *preset;
    t_bool                     is_zblk;
    t_bool                     is_tape;
    t_bool                     read_only;
    uint32_t                   blk_id;
    uint32                     block_size;
    uint64_t                   virtual_size;
    /* Active SCSI command state for SIMH-ZBLK targets */
    t_bool                     zblk_data_active;
    t_bool                     zblk_data_write;
    uint64_t                   zblk_io_off;
    uint32                     zblk_io_rem;
    uint32                     zblk_io_total;
    uint8                      zblk_cdb[16];
    uint8                      zblk_sense_key;
    uint8                      zblk_sense_asc;
    uint8                      zblk_sense_ascq;
    t_bool                     tape_fixed;
} MIPS_UNIT_STATE;

static MIPS_UNIT_STATE g_ustates[MIPS_STORAGE_MAX_SLOTS];

static t_bool mips_str_ieq(const char *a, const char *b)
{
    if (!a || !b)
        return FALSE;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return FALSE;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

const MIPS_STORAGE_PRESET *mips_storage_find_preset(const char *name)
{
    size_t i;
    if (!name || !name[0])
        return NULL;
    for (i = 0; i < sizeof(g_mips_presets) / sizeof(g_mips_presets[0]); i++) {
        if (mips_str_ieq(name, g_mips_presets[i].id) ||
            (g_mips_presets[i].alias && mips_str_ieq(name, g_mips_presets[i].alias)))
            return &g_mips_presets[i];
    }
    return NULL;
}

static MIPS_UNIT_STATE *mips_ustate_find(const UNIT *uptr)
{
    uint32 i;
    if (!uptr)
        return NULL;
    for (i = 0; i < MIPS_STORAGE_MAX_SLOTS; i++) {
        if (g_ustates[i].uptr == uptr)
            return &g_ustates[i];
    }
    return NULL;
}

static MIPS_UNIT_STATE *mips_ustate_get(const UNIT *uptr)
{
    uint32 i;
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    if (s)
        return s;
    for (i = 0; i < MIPS_STORAGE_MAX_SLOTS; i++) {
        if (!g_ustates[i].uptr) {
            memset(&g_ustates[i], 0, sizeof(g_ustates[i]));
            g_ustates[i].uptr = uptr;
            g_ustates[i].blk_id = SIMH_BLKIO_INVALID_ID;
            g_ustates[i].block_size = 512u;
            return &g_ustates[i];
        }
    }
    return NULL;
}

const MIPS_STORAGE_PRESET *mips_storage_get_unit_preset(const UNIT *uptr)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    return s ? s->preset : NULL;
}

t_bool mips_storage_unit_is_zblk(const UNIT *uptr)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    return (s != NULL && s->is_zblk);
}

uint64_t mips_storage_unit_bytes(const UNIT *uptr)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    if (s && s->is_zblk)
        return s->virtual_size;
    if (uptr && uptr->filename) {
        struct stat st;
        if (stat(uptr->filename, &st) == 0 && st.st_size > 0)
            return (uint64_t)st.st_size;
    }
    return uptr ? ((uint64_t)uptr->capac * 512ULL) : 0ULL;
}

t_stat mips_storage_read_bytes(UNIT *uptr, uint64_t off, uint8 *buf, uint32 len, uint32 *bytes_read)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    if (bytes_read)
        *bytes_read = 0u;
    if (!uptr || !(uptr->flags & UNIT_ATT) || !buf)
        return SCPE_UNATT;
    if (len == 0u)
        return SCPE_OK;
    if (s && s->is_zblk) {
        uint64_t avail;
        uint32 take;
        if (off >= s->virtual_size)
            return SCPE_OK;
        avail = s->virtual_size - off;
        take = (len > avail) ? (uint32)avail : len;
        if (simh_blkio_read_sync(s->blk_id, off, take, buf) != 0)
            return SCPE_IOERR;
        if (bytes_read)
            *bytes_read = take;
        return SCPE_OK;
    }
    if (!uptr->fileref)
        return SCPE_UNATT;
    if (sim_fseeko(uptr->fileref, (t_offset)off, SEEK_SET) != 0)
        return SCPE_IOERR;
    {
        size_t got = sim_fread(buf, 1, len, uptr->fileref);
        if (bytes_read)
            *bytes_read = (uint32)got;
        return (got > 0 || len == 0u) ? SCPE_OK : SCPE_IOERR;
    }
}

t_stat mips_storage_write_bytes(UNIT *uptr, uint64_t off, const uint8 *buf, uint32 len, uint32 *bytes_written)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    if (bytes_written)
        *bytes_written = 0u;
    if (!uptr || !(uptr->flags & UNIT_ATT) || !buf)
        return SCPE_UNATT;
    if (uptr->flags & UNIT_RO)
        return SCPE_RO;
    if (len == 0u)
        return SCPE_OK;
    if (s && s->is_zblk) {
        if (s->read_only)
            return SCPE_RO;
        if (off >= s->virtual_size || len > s->virtual_size - off)
            return SCPE_IOERR;
        if (simh_blkio_write_sync(s->blk_id, off, len, buf) != 0)
            return SCPE_IOERR;
        if (bytes_written)
            *bytes_written = len;
        return SCPE_OK;
    }
    if (!uptr->fileref)
        return SCPE_UNATT;
    if (sim_fseeko(uptr->fileref, (t_offset)off, SEEK_SET) != 0)
        return SCPE_IOERR;
    {
        size_t put = sim_fwrite(buf, 1, len, uptr->fileref);
        if (bytes_written)
            *bytes_written = (uint32)put;
        return (put == len) ? SCPE_OK : SCPE_IOERR;
    }
}

void mips_storage_flush(UNIT *uptr)
{
    if (!uptr)
        return;
    if (uptr->io_flush != NULL) {
        uptr->io_flush(uptr);
        return;
    }
    {
        MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
        if (s && s->is_zblk)
            (void)simh_blkio_flush_sync(s->blk_id);
        else if (uptr->fileref != NULL)
            fflush(uptr->fileref);
    }
}

static void mips_make_serial(const char *tag, uint32 unit_idx, char *out, size_t sz)
{
    uint32 h = 2166136261u;
    const char *p = tag ? tag : "RZ";
    while (*p) {
        h ^= (uint8)(*p++);
        h *= 16777619u;
    }
    h ^= unit_idx;
    h *= 16777619u;
    snprintf(out, sz, "SNMP-%02u-%04X", unit_idx & 0xFFu, h & 0xFFFFu);
}

static uint32 mips_unit_index_guess(const UNIT *uptr)
{
    if (uptr && uptr->dptr && uptr->dptr->units) {
        ptrdiff_t idx = uptr - uptr->dptr->units;
        if (idx >= 0 && idx < 64)
            return (uint32)idx;
    }
    return 0u;
}

static void mips_copy_trimmed(char *dst, size_t dsz, const char *src)
{
    size_t n;
    if (!dst || dsz == 0)
        return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= dsz)
        n = dsz - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
    while (n > 0 && dst[n - 1] == ' ')
        dst[--n] = '\0';
}

void mips_storage_get_inquiry_info(const UNIT *uptr,
                                   char *vendor, size_t vsz,
                                   char *product, size_t psz,
                                   char *rev, size_t rsz,
                                   char *serial, size_t ssz,
                                   t_bool *out_is_zblk)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    uint32 uidx = mips_unit_index_guess(uptr);
    const char *v = "SIMH";
    const char *p = "VIRTUAL DISK";
    const char *r = "0100";
    const char *stag = "RZ";

    if (out_is_zblk)
        *out_is_zblk = (s != NULL && s->is_zblk);

    if (s && s->preset) {
        v = s->preset->vendor;
        p = s->preset->product;
        r = s->preset->rev;
        stag = s->preset->id;
    } else if (uptr && uptr->up7) {
        const SCSI_DEV *dev = (const SCSI_DEV *)uptr->up7;
        if (dev->manufacturer && dev->manufacturer[0])
            v = dev->manufacturer;
        if (dev->product && dev->product[0])
            p = dev->product;
        if (dev->rev && dev->rev[0])
            r = dev->rev;
        if (dev->name && dev->name[0])
            stag = dev->name;
    }

    mips_copy_trimmed(vendor, vsz, v);
    mips_copy_trimmed(product, psz, p);
    mips_copy_trimmed(rev, rsz, r);
    if (serial && ssz > 0)
        mips_make_serial(stag, uidx, serial, ssz);
}

static void mips_pad_ascii(uint8 *dst, size_t len, const char *src)
{
    size_t i, n = src ? strlen(src) : 0u;
    if (n > len)
        n = len;
    for (i = 0; i < len; i++)
        dst[i] = (i < n) ? (uint8)src[i] : (uint8)' ';
}

t_stat mips_storage_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    const MIPS_STORAGE_PRESET *p;
    MIPS_UNIT_STATE *s;
    (void)val;
    (void)desc;

    if (!uptr || !cptr || !cptr[0])
        return SCPE_ARG;
    if (uptr->flags & UNIT_ATT)
        return SCPE_ALATT;
    p = mips_storage_find_preset(cptr);
    if (!p)
        return SCPE_ARG;
    s = mips_ustate_get(uptr);
    if (!s)
        return SCPE_MEM;
    s->preset = p;
    s->is_tape = (p->devtype == SCSI_TAPE);
    if (p->devtype == SCSI_DISK || p->devtype == SCSI_CDROM) {
        s->block_size = p->block_size ? p->block_size : 512u;
        if (p->nominal_lbn > 0u)
            uptr->capac = (t_addr)p->nominal_lbn;
    } else {
        s->block_size = 0u;
    }
    if (p->removable)
        uptr->flags |= UNIT_ROABLE;
    return SCPE_OK;
}

t_stat mips_storage_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    char vendor[16], product[24], rev[8], serial[24];
    t_bool is_zblk = FALSE;
    const MIPS_STORAGE_PRESET *p = mips_storage_get_unit_preset(uptr);
    (void)val;
    (void)desc;

    mips_storage_get_inquiry_info(uptr, vendor, sizeof(vendor),
                                  product, sizeof(product),
                                  rev, sizeof(rev),
                                  serial, sizeof(serial), &is_zblk);
    if (p)
        fprintf(st, "MODEL=%s (%s %s rev %s, S/N %s%s)",
                p->id, vendor, product, rev, serial, is_zblk ? ", ZBLK" : "");
    else
        fprintf(st, "MODEL=default (%s %s rev %s, S/N %s%s)",
                vendor, product, rev, serial, is_zblk ? ", ZBLK" : "");
    return SCPE_OK;
}

/* ==================== Layer 1 SIMH-ZBLK Attach / Detach ==================== */

static void mips_zblk_uptr_flush(UNIT *uptr)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    if (s && s->is_zblk && s->blk_id != SIMH_BLKIO_INVALID_ID)
        (void)simh_blkio_flush_sync(s->blk_id);
}

t_stat mips_storage_attach_ex(UNIT *uptr, CONST char *cptr, const char **drv_types)
{
    MIPS_UNIT_STATE *s;
    t_bool is_tape = FALSE;
    t_bool read_only = FALSE;
    int flags, fd, rc;
    uint16_t kind = 0u;
    uint64_t vcap = 0ULL;
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    bool is_zblk = false;
    char *fn;

    if (!uptr || !cptr || !cptr[0])
        return SCPE_ARG;

    /* Fast path: non-ZBLK raw images pass straight through untouched. */
    if (!simh_zblk_is_zblk_path(cptr)) {
#if MIPS_STORAGE_HAS_SIM_SCSI
        if (drv_types)
            return scsi_attach_ex(uptr, cptr, drv_types);
        return scsi_attach(uptr, cptr);
#else
        (void)drv_types;
        return SCPE_NOFNC;
#endif
    }

    if (uptr->flags & UNIT_ATT) {
        t_stat dr = mips_storage_detach(uptr);
        if (dr != SCPE_OK)
            return dr;
    }

    s = mips_ustate_get(uptr);
    if (!s)
        return SCPE_MEM;

    if (s->preset)
        is_tape = (s->preset->devtype == SCSI_TAPE);
    else if (uptr->up7)
        is_tape = (((const SCSI_DEV *)uptr->up7)->devtype == SCSI_TAPE);

    read_only = ((sim_switches & SWMASK('R')) != 0) || ((uptr->flags & UNIT_RO) != 0);
    flags = (read_only ? O_RDONLY : O_RDWR) | MIPS_O_BINARY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    fd = mips_open(cptr, flags);
    if (fd < 0 && !read_only && (errno == EACCES || errno == EROFS)) {
        read_only = TRUE;
        flags = O_RDONLY | MIPS_O_BINARY;
#ifdef O_CLOEXEC
        flags |= O_CLOEXEC;
#endif
        fd = mips_open(cptr, flags);
    }
    if (fd < 0)
        return SCPE_OPENERR;

    if (simh_zblk_peek_fd(fd, &kind, &vcap) != 0) {
        mips_close(fd);
        return SCPE_IOERR;
    }
    if (kind == SIMH_ZBLK_KIND_TAPE)
        is_tape = TRUE;
    else if (kind == SIMH_ZBLK_KIND_DISK)
        is_tape = FALSE;

    if (simh_blkio_init(SIMH_BLKIO_MAX_WORKERS) != 0) {
        mips_close(fd);
        return SCPE_MEM;
    }

    rc = simh_zblk_open_auto_fd(fd, vcap, is_tape ? true : false,
                                read_only ? true : false, &blk_id, &is_zblk);
    mips_close(fd); /* Layer 1 dup()s the descriptor */
    if (rc != 0 || !is_zblk)
        return SCPE_IOERR;

    fn = (char *)malloc(strlen(cptr) + 1u);
    if (!fn) {
        simh_blkio_close(blk_id);
        return SCPE_MEM;
    }
    strcpy(fn, cptr);

    s->is_zblk = TRUE;
    s->is_tape = is_tape;
    s->read_only = read_only;
    s->blk_id = blk_id;
    s->virtual_size = is_tape ? 0ULL : simh_blkio_get_capacity(blk_id);
    if (!is_tape) {
        s->block_size = (s->preset && s->preset->block_size) ? s->preset->block_size : 512u;
        if (s->virtual_size > 0ULL && s->block_size > 0u)
            uptr->capac = (t_addr)(s->virtual_size / (uint64_t)s->block_size);
    } else {
        s->block_size = 0u;
    }
    s->zblk_data_active = FALSE;
    s->zblk_io_rem = 0u;
    s->zblk_sense_key = 0u;
    s->zblk_sense_asc = 0u;
    s->zblk_sense_ascq = 0u;

    uptr->filename = fn;
    uptr->fileref = NULL;
    uptr->flags |= UNIT_ATT;
    if (read_only)
        uptr->flags |= UNIT_RO;
    else
        uptr->flags &= ~UNIT_RO;
    uptr->io_flush = mips_zblk_uptr_flush;
    return SCPE_OK;
}

t_stat mips_storage_attach(UNIT *uptr, CONST char *cptr)
{
    return mips_storage_attach_ex(uptr, cptr, NULL);
}

t_stat mips_storage_detach(UNIT *uptr)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    if (s && s->is_zblk) {
        if (s->blk_id != SIMH_BLKIO_INVALID_ID) {
            (void)simh_blkio_flush_sync(s->blk_id);
            simh_blkio_close(s->blk_id);
            s->blk_id = SIMH_BLKIO_INVALID_ID;
        }
        s->is_zblk = FALSE;
        s->virtual_size = 0ULL;
        s->zblk_data_active = FALSE;
        s->zblk_io_rem = 0u;
        free(uptr->filename);
        uptr->filename = NULL;
        uptr->fileref = NULL;
        uptr->flags &= ~(UNIT_ATT | UNIT_RO);
        uptr->io_flush = NULL;
        return SCPE_OK;
    }
#if MIPS_STORAGE_HAS_SIM_SCSI
    return scsi_detach(uptr);
#else
    return SCPE_NOFNC;
#endif
}

void mips_storage_unit_reset(UNIT *uptr)
{
    MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
    if (s) {
        s->zblk_data_active = FALSE;
        s->zblk_io_rem = 0u;
        s->zblk_sense_key = 0u;
        s->zblk_sense_asc = 0u;
        s->zblk_sense_ascq = 0u;
    }
}

/* ==================== SCSI Status / Inquiry / ZBLK Helpers ==================== */

static void mips_scsi_finish_status(SCSI_BUS *bus, uint8 status, uint8 sk, uint8 asc, uint8 ascq)
{
    bus->status = status;
    bus->sense_key = sk;
    bus->sense_code = asc;
    bus->sense_qual = ascq;
    bus->sense_info = 0u;
    bus->buf[0] = status;
    bus->buf_b = 1u;
    bus->buf_t = 0u;
    bus->phase = SCSI_STS;
    bus->req = TRUE;
}

static uint32 mips_build_inquiry(const SCSI_BUS *bus, const UNIT *uptr, const uint8 *cdb, uint8 *out, uint32 out_cap)
{
    char vendor[16], product[24], rev[8], serial[24];
    t_bool is_zblk = FALSE;
    const MIPS_STORAGE_PRESET *p = mips_storage_get_unit_preset(uptr);
    uint8 devtype = SCSI_DISK;
    t_bool rmb = FALSE;
    uint32 alloc = cdb[4];
    uint32 n = 0u;
    t_bool bad_lun = (bus != NULL && bus->lun > 0);

    if (p) {
        devtype = p->devtype;
        rmb = p->removable;
    } else if (uptr && uptr->up7) {
        const SCSI_DEV *d = (const SCSI_DEV *)uptr->up7;
        devtype = d->devtype;
        rmb = (d->removeable != 0);
    }

    mips_storage_get_inquiry_info(uptr, vendor, sizeof(vendor),
                                  product, sizeof(product),
                                  rev, sizeof(rev),
                                  serial, sizeof(serial), &is_zblk);

    if (alloc == 0u)
        alloc = 36u;
    if (alloc > out_cap)
        alloc = out_cap;

    if (cdb[1] & 0x01u) {
        /* EVPD inquiry */
        uint8 page = cdb[2];
        memset(out, 0, alloc);
        out[0] = devtype;
        out[1] = page;
        if (page == 0x00u) {
            out[3] = 2u;
            if (alloc > 4u) out[4] = 0x00u;
            if (alloc > 5u) out[5] = 0x80u;
            n = 6u;
        } else if (page == 0x80u) {
            size_t slen = strlen(serial);
            out[3] = (uint8)slen;
            if (alloc > 4u) {
                size_t cp = (slen < (size_t)(alloc - 4u)) ? slen : (size_t)(alloc - 4u);
                memcpy(out + 4u, serial, cp);
            }
            n = 4u + (uint32)slen;
        } else {
            return 0u;
        }
        return (n < alloc) ? n : alloc;
    }

    memset(out, 0, (alloc < 36u) ? 36u : alloc);
    out[0] = bad_lun ? 0x7Fu : devtype;
    out[1] = rmb ? 0x80u : 0x00u;
    out[2] = 0x02u; /* SCSI-2 */
    out[3] = 0x02u; /* response data format 2 */
    out[4] = 31u;   /* additional length (36 - 5) */
    mips_pad_ascii(out + 8u,  8u,  vendor);
    mips_pad_ascii(out + 16u, 16u, product);
    mips_pad_ascii(out + 32u, 4u,  rev);
    n = 36u;
    return (n < alloc) ? n : alloc;
}

static t_bool mips_zblk_handle_cmd(SCSI_BUS *bus, UNIT *uptr, MIPS_UNIT_STATE *s,
                                   const uint8 *cdb, uint32 len)
{
    uint8 op = cdb[0];
    uint32 n;
    (void)len;

    s->zblk_data_active = FALSE;
    s->zblk_data_write = FALSE;
    s->zblk_io_rem = 0u;
    memcpy(s->zblk_cdb, cdb, (len < 16u) ? len : 16u);

    switch (op) {
    case 0x00u: /* TEST UNIT READY */
        mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
        return TRUE;

    case 0x03u: { /* REQUEST SENSE */
        uint32 alloc = cdb[4] ? cdb[4] : 18u;
        if (alloc > 18u) alloc = 18u;
        memset(bus->buf, 0, 18u);
        bus->buf[0] = 0x70u;
        bus->buf[2] = s->zblk_sense_key;
        bus->buf[7] = 10u;
        bus->buf[12] = s->zblk_sense_asc;
        bus->buf[13] = s->zblk_sense_ascq;
        s->zblk_sense_key = 0u;
        s->zblk_sense_asc = 0u;
        s->zblk_sense_ascq = 0u;
        bus->buf_b = alloc;
        bus->buf_t = 0u;
        bus->status = 0u;
        bus->phase = SCSI_DATI;
        bus->req = TRUE;
        return TRUE;
    }

    case 0x12u: /* INQUIRY */
        n = mips_build_inquiry(bus, uptr, cdb, bus->buf, 256u);
        if (n == 0u) {
            s->zblk_sense_key = 0x05u; /* ILLEGAL REQUEST */
            s->zblk_sense_asc = 0x24u;
            mips_scsi_finish_status(bus, 0x02u, 0x05u, 0x24u, 0u);
            return TRUE;
        }
        bus->buf_b = n;
        bus->buf_t = 0u;
        bus->status = 0u;
        bus->phase = SCSI_DATI;
        bus->req = TRUE;
        return TRUE;

    case 0x1Bu: /* START/STOP UNIT / LOAD/UNLOAD */
    case 0x1Du: /* SEND DIAGNOSTIC */
    case 0x1Eu: /* PREVENT/ALLOW MEDIUM REMOVAL */
    case 0x2Fu: /* VERIFY(10) */
        mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
        return TRUE;

    case 0x35u: /* [SBC-3] §5.21 SYNCHRONIZE CACHE (10) */
        if (!s->is_tape)
            (void)simh_blkio_flush_sync(s->blk_id);
        mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
        return TRUE;

    case 0x15u: /* MODE SELECT (6) */
        if (cdb[4] > 0u) {
            s->zblk_data_active = TRUE;
            s->zblk_data_write = TRUE;
            s->zblk_io_rem = cdb[4];
            s->zblk_io_total = cdb[4];
            bus->buf_b = 0u;
            bus->buf_t = 0u;
            bus->phase = SCSI_DATO;
            bus->req = TRUE;
        } else {
            mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
        }
        return TRUE;

    case 0x1Au: { /* MODE SENSE (6) */
        uint32 alloc = cdb[4];
        memset(bus->buf, 0, 32u);
        if (s->is_tape) {
            uint8 dens = (s->preset && s->preset->density_code) ? s->preset->density_code : 0x13u;
            bus->buf[0] = 11u;
            bus->buf[2] = (s->read_only ? 0x80u : 0x00u) | 0x10u; /* buffered */
            bus->buf[3] = 8u; /* block descriptor length */
            bus->buf[4] = dens;
            n = 12u;
        } else {
            uint32 bsz = s->block_size ? s->block_size : 512u;
            uint32 nblk = (bsz > 0u) ? (uint32)(s->virtual_size / bsz) : 0u;
            bus->buf[0] = 11u;
            bus->buf[2] = s->read_only ? 0x80u : 0x00u;
            bus->buf[3] = 8u;
            bus->buf[5] = (uint8)((nblk >> 16) & 0xFFu);
            bus->buf[6] = (uint8)((nblk >> 8) & 0xFFu);
            bus->buf[7] = (uint8)(nblk & 0xFFu);
            bus->buf[9]  = (uint8)((bsz >> 16) & 0xFFu);
            bus->buf[10] = (uint8)((bsz >> 8) & 0xFFu);
            bus->buf[11] = (uint8)(bsz & 0xFFu);
            n = 12u;
        }
        if (alloc < n) n = alloc;
        bus->buf_b = n;
        bus->buf_t = 0u;
        bus->status = 0u;
        bus->phase = SCSI_DATI;
        bus->req = TRUE;
        return TRUE;
    }

    case 0x5Au: { /* MODE SENSE (10) */
        uint32 alloc = ((uint32)cdb[7] << 8) | (uint32)cdb[8];
        memset(bus->buf, 0, 32u);
        bus->buf[1] = 14u;
        bus->buf[3] = s->read_only ? 0x80u : 0x00u;
        bus->buf[7] = 8u;
        n = 16u;
        if (alloc < n) n = alloc;
        bus->buf_b = n;
        bus->buf_t = 0u;
        bus->status = 0u;
        bus->phase = SCSI_DATI;
        bus->req = TRUE;
        return TRUE;
    }

    case 0x25u: { /* READ CAPACITY (10) */
        uint32 bsz = s->block_size ? s->block_size : 512u;
        uint32 last_lba = (s->virtual_size >= bsz) ? (uint32)((s->virtual_size / bsz) - 1ULL) : 0u;
        if (s->is_tape) {
            mips_scsi_finish_status(bus, 0x02u, 0x05u, 0x20u, 0u);
            return TRUE;
        }
        bus->buf[0] = (uint8)(last_lba >> 24);
        bus->buf[1] = (uint8)(last_lba >> 16);
        bus->buf[2] = (uint8)(last_lba >> 8);
        bus->buf[3] = (uint8)(last_lba);
        bus->buf[4] = (uint8)(bsz >> 24);
        bus->buf[5] = (uint8)(bsz >> 16);
        bus->buf[6] = (uint8)(bsz >> 8);
        bus->buf[7] = (uint8)(bsz);
        bus->buf_b = 8u;
        bus->buf_t = 0u;
        bus->status = 0u;
        bus->phase = SCSI_DATI;
        bus->req = TRUE;
        return TRUE;
    }

    case 0x01u: /* REWIND */
        if (s->is_tape) {
            (void)simh_zblk_tape_rewind(s->blk_id);
            mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
            return TRUE;
        }
        mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
        return TRUE;

    case 0x05u: /* READ BLOCK LIMITS (tape) */
        if (!s->is_tape) {
            mips_scsi_finish_status(bus, 0x02u, 0x05u, 0x20u, 0u);
            return TRUE;
        }
        bus->buf[0] = 0u;
        bus->buf[1] = 0x02u; /* max 128 KiB */
        bus->buf[2] = 0x00u;
        bus->buf[3] = 0x00u;
        bus->buf[4] = 0x00u;
        bus->buf[5] = 0x01u; /* min 1 B */
        bus->buf_b = 6u;
        bus->buf_t = 0u;
        bus->status = 0u;
        bus->phase = SCSI_DATI;
        bus->req = TRUE;
        return TRUE;

    case 0x10u: /* WRITE FILEMARKS (6) */
        if (s->is_tape) {
            uint32 cnt = ((uint32)cdb[2] << 16) | ((uint32)cdb[3] << 8) | (uint32)cdb[4];
            if (s->read_only) {
                mips_scsi_finish_status(bus, 0x02u, 0x07u, 0x27u, 0u);
                return TRUE;
            }
            if (cnt > 0u && simh_zblk_tape_write_filemarks(s->blk_id, cnt) != 0) {
                mips_scsi_finish_status(bus, 0x02u, 0x03u, 0x0Cu, 0u);
                return TRUE;
            }
            mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
            return TRUE;
        }
        mips_scsi_finish_status(bus, 0x02u, 0x05u, 0x20u, 0u);
        return TRUE;

    case 0x11u: /* SPACE (6) */
        if (s->is_tape) {
            uint8 code = cdb[1] & 0x07u;
            int32 cnt = (int32)(((uint32)cdb[2] << 16) | ((uint32)cdb[3] << 8) | (uint32)cdb[4]);
            int32 moved = 0;
            bool fm = false, eod = false;
            if (cnt & 0x00800000)
                cnt |= (int32)0xFF000000;
            (void)simh_zblk_tape_space(s->blk_id, code, cnt, &moved, &fm, &eod);
            if (eod) {
                s->zblk_sense_key = 0x08u; /* BLANK CHECK */
                mips_scsi_finish_status(bus, 0x02u, 0x08u, 0x00u, 0x05u);
            } else if (fm) {
                s->zblk_sense_key = 0x00u;
                mips_scsi_finish_status(bus, 0x02u, 0x00u, 0x00u, 0x01u);
            } else {
                mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
            }
            return TRUE;
        }
        mips_scsi_finish_status(bus, 0x02u, 0x05u, 0x20u, 0u);
        return TRUE;

    case 0x08u: /* READ (6) */
    case 0x28u: { /* READ (10) */
        uint32 bsz = s->block_size ? s->block_size : 512u;
        uint32 lba = 0u, cnt = 0u;
        if (s->is_tape) {
            uint32 tlen = ((uint32)cdb[2] << 16) | ((uint32)cdb[3] << 8) | (uint32)cdb[4];
            if (tlen == 0u) {
                mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
                return TRUE;
            }
            s->tape_fixed = (cdb[1] & 0x01u) != 0u;
            s->zblk_data_active = TRUE;
            s->zblk_data_write = FALSE;
            s->zblk_io_rem = tlen;
            s->zblk_io_total = tlen;
            bus->buf_b = tlen;
            bus->buf_t = 0u;
            bus->phase = SCSI_DATI;
            bus->req = TRUE;
            return TRUE;
        }
        if (op == 0x08u) {
            lba = (((uint32)cdb[1] & 0x1Fu) << 16) | ((uint32)cdb[2] << 8) | (uint32)cdb[3];
            cnt = cdb[4] ? cdb[4] : 256u;
        } else {
            lba = ((uint32)cdb[2] << 24) | ((uint32)cdb[3] << 16) | ((uint32)cdb[4] << 8) | (uint32)cdb[5];
            cnt = ((uint32)cdb[7] << 8) | (uint32)cdb[8];
        }
        if (cnt == 0u) {
            mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
            return TRUE;
        }
        s->zblk_data_active = TRUE;
        s->zblk_data_write = FALSE;
        s->zblk_io_off = (uint64_t)lba * (uint64_t)bsz;
        s->zblk_io_rem = cnt * bsz;
        s->zblk_io_total = s->zblk_io_rem;
        bus->buf_b = s->zblk_io_rem;
        bus->buf_t = 0u;
        bus->phase = SCSI_DATI;
        bus->req = TRUE;
        return TRUE;
    }

    case 0x0Au: /* WRITE (6) */
    case 0x2Au: { /* WRITE (10) */
        uint32 bsz = s->block_size ? s->block_size : 512u;
        uint32 lba = 0u, cnt = 0u;
        if (s->read_only) {
            s->zblk_sense_key = 0x07u; /* DATA PROTECT */
            s->zblk_sense_asc = 0x27u;
            mips_scsi_finish_status(bus, 0x02u, 0x07u, 0x27u, 0u);
            return TRUE;
        }
        if (s->is_tape) {
            uint32 tlen = ((uint32)cdb[2] << 16) | ((uint32)cdb[3] << 8) | (uint32)cdb[4];
            if (tlen == 0u) {
                mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
                return TRUE;
            }
            s->tape_fixed = (cdb[1] & 0x01u) != 0u;
            s->zblk_data_active = TRUE;
            s->zblk_data_write = TRUE;
            s->zblk_io_rem = tlen;
            s->zblk_io_total = tlen;
            bus->buf_b = 0u;
            bus->buf_t = 0u;
            bus->phase = SCSI_DATO;
            bus->req = TRUE;
            return TRUE;
        }
        if (op == 0x0Au) {
            lba = (((uint32)cdb[1] & 0x1Fu) << 16) | ((uint32)cdb[2] << 8) | (uint32)cdb[3];
            cnt = cdb[4] ? cdb[4] : 256u;
        } else {
            lba = ((uint32)cdb[2] << 24) | ((uint32)cdb[3] << 16) | ((uint32)cdb[4] << 8) | (uint32)cdb[5];
            cnt = ((uint32)cdb[7] << 8) | (uint32)cdb[8];
        }
        if (cnt == 0u) {
            mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
            return TRUE;
        }
        s->zblk_data_active = TRUE;
        s->zblk_data_write = TRUE;
        s->zblk_io_off = (uint64_t)lba * (uint64_t)bsz;
        s->zblk_io_rem = cnt * bsz;
        s->zblk_io_total = s->zblk_io_rem;
        bus->buf_b = 0u;
        bus->buf_t = 0u;
        bus->phase = SCSI_DATO;
        bus->req = TRUE;
        return TRUE;
    }

    default:
        s->zblk_sense_key = 0x05u;
        s->zblk_sense_asc = 0x20u;
        mips_scsi_finish_status(bus, 0x02u, 0x05u, 0x20u, 0u);
        return TRUE;
    }
}

uint32 mips_storage_write_cmd(SCSI_BUS *bus, uint8 *data, uint32 len)
{
    uint32 consumed = 0u;
    if (bus->phase == SCSI_DATO)
        return mips_storage_write_data(bus, data, len);
    /* Handle SELECT-with-ATN combined buffer: [IDENTIFY msg][CDB...] */
    if (bus->phase == SCSI_MSGO && len > 1u && bus->target >= 0 && bus->target < 8) {
        UNIT *uptr = bus->dev[bus->target];
        MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
        if (s && (s->is_zblk || s->preset || (len >= 11u && data[1] == 0x35u))) {
#if MIPS_STORAGE_HAS_SIM_SCSI
            uint32 m = scsi_write(bus, data, 1u);
            consumed += m;
            data += m;
            len -= m;
#endif
        }
    }
    if (bus->phase == SCSI_CMD && bus->target >= 0 && bus->target < 8) {
        UNIT *uptr = bus->dev[bus->target];
        if (uptr != NULL && (uptr->flags & UNIT_ATT)) {
            MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
            /* Full SIMH-ZBLK command path */
            if (s && s->is_zblk && len >= 6u) {
                uint32 clen = (data[0] >= 0x20u && data[0] < 0x60u) ? 10u : 6u;
                if (len >= clen && mips_zblk_handle_cmd(bus, uptr, s, data, clen))
                    return consumed + clen;
            }
            /* FB-030: INQUIRY override on raw units when MODEL= is configured */
            if (s && s->preset && len >= 6u && data[0] == 0x12u) {
                uint32 n = mips_build_inquiry(bus, uptr, data, bus->buf, 256u);
                if (n == 0u) {
                    mips_scsi_finish_status(bus, 0x02u, 0x05u, 0x24u, 0u);
                    return consumed + 6u;
                }
                bus->buf_b = n;
                bus->buf_t = 0u;
                bus->status = 0u;
                bus->phase = SCSI_DATI;
                bus->req = TRUE;
                return consumed + 6u;
            }
            /* [SBC-3] §5.21 SYNCHRONIZE CACHE (10) (opcode 0x35) on raw units */
            if (len >= 10u && data[0] == 0x35u && uptr->up7 != NULL) {
                SCSI_DEV *dev = (SCSI_DEV *)uptr->up7;
                if (dev->devtype == SCSI_DISK) {
                    if (uptr->io_flush != NULL)
                        uptr->io_flush(uptr);
                    mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
                    return consumed + 10u;
                }
            }
        }
    }
#if MIPS_STORAGE_HAS_SIM_SCSI
    return consumed + scsi_write(bus, data, len);
#else
    (void)bus; (void)data; (void)len;
    return consumed;
#endif
}

uint32 mips_storage_write_data(SCSI_BUS *bus, uint8 *data, uint32 len)
{
    if (bus->phase == SCSI_DATO && bus->target >= 0 && bus->target < 8) {
        UNIT *uptr = bus->dev[bus->target];
        MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
        if (s && s->is_zblk && s->zblk_data_active && s->zblk_data_write) {
            uint32 take = (len < s->zblk_io_rem) ? len : s->zblk_io_rem;
            if (s->zblk_cdb[0] == 0x15u) {
                /* MODE SELECT (6) consume & succeed */
                s->zblk_io_rem -= take;
                if (s->zblk_io_rem == 0u) {
                    s->zblk_data_active = FALSE;
                    mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
                }
                return take;
            }
            if (s->is_tape) {
                if (simh_zblk_tape_write_record(s->blk_id, data, take) != 0) {
                    s->zblk_data_active = FALSE;
                    s->zblk_sense_key = 0x03u;
                    mips_scsi_finish_status(bus, 0x02u, 0x03u, 0x0Cu, 0u);
                    return take;
                }
                s->zblk_io_rem -= take;
            } else {
                if (simh_blkio_write_sync(s->blk_id, s->zblk_io_off, take, data) != 0) {
                    s->zblk_data_active = FALSE;
                    s->zblk_sense_key = 0x03u;
                    mips_scsi_finish_status(bus, 0x02u, 0x03u, 0x0Cu, 0u);
                    return take;
                }
                s->zblk_io_off += take;
                s->zblk_io_rem -= take;
            }
            if (s->zblk_io_rem == 0u) {
                s->zblk_data_active = FALSE;
                mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
            }
            return take;
        }
    }
#if MIPS_STORAGE_HAS_SIM_SCSI
    return scsi_write(bus, data, len);
#else
    (void)bus; (void)data; (void)len;
    return 0u;
#endif
}

uint32 mips_storage_read_data(SCSI_BUS *bus, uint8 *data, uint32 len)
{
    if (bus->phase == SCSI_DATI && bus->target >= 0 && bus->target < 8) {
        UNIT *uptr = bus->dev[bus->target];
        MIPS_UNIT_STATE *s = mips_ustate_find(uptr);
        if (s && s->is_zblk && s->zblk_data_active && !s->zblk_data_write) {
            uint32 take = (len < s->zblk_io_rem) ? len : s->zblk_io_rem;
            if (s->is_tape) {
                void *tctx = NULL;
                const SIMH_BLKIO_TAPE_OPS *tops = simh_blkio_get_tape_ops(s->blk_id, &tctx);
                uint32 got = 0u;
                bool fm = false, eod = false, ili = false;
                if (!tops || !tops->read_stream ||
                    tops->read_stream(tctx, s->tape_fixed ? true : false,
                                      take, data, &got, &fm, &eod, &ili) != 0) {
                    s->zblk_data_active = FALSE;
                    s->zblk_sense_key = 0x03u;
                    mips_scsi_finish_status(bus, 0x02u, 0x03u, 0x11u, 0u);
                    return 0u;
                }
                s->zblk_data_active = FALSE;
                if (eod) {
                    s->zblk_sense_key = 0x08u;
                    mips_scsi_finish_status(bus, 0x02u, 0x08u, 0x00u, 0x05u);
                } else if (fm) {
                    s->zblk_sense_key = 0x00u;
                    mips_scsi_finish_status(bus, 0x02u, 0x00u, 0x00u, 0x01u);
                } else {
                    mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
                }
                return got;
            }
            if (simh_blkio_read_sync(s->blk_id, s->zblk_io_off, take, data) != 0) {
                s->zblk_data_active = FALSE;
                s->zblk_sense_key = 0x03u;
                mips_scsi_finish_status(bus, 0x02u, 0x03u, 0x11u, 0u);
                return 0u;
            }
            s->zblk_io_off += take;
            s->zblk_io_rem -= take;
            if (s->zblk_io_rem == 0u) {
                s->zblk_data_active = FALSE;
                mips_scsi_finish_status(bus, 0u, 0u, 0u, 0u);
            }
            return take;
        }
    }
#if MIPS_STORAGE_HAS_SIM_SCSI
    return scsi_read(bus, data, len);
#else
    (void)bus; (void)data; (void)len;
    return 0u;
#endif
}
