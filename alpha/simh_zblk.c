/* simh_zblk.c: Architecture-neutral growable + compressed R/W container (Layer 1)

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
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

   Standards & Specifications Cited:
     - MENUCONFIG_DIST_SPEC.md §3.6 (SIMH-ZBLK v1 Layer 1 container format)
     - [RFC1950] ZLIB Compressed Data Format Specification v3.3
     - [RFC1951] DEFLATE Compressed Data Format Specification v1.3
     - [SSC-2]   INCITS 380-2003 SCSI Stream Commands - 2 (sequential tape marks)
*/

#include "simh_zblk.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <io.h>
#include <windows.h>
#endif

/* ==================== Little-Endian Wire Helpers ==================== */

static uint16_t zblk_rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t zblk_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t zblk_rd64(const uint8_t *p)
{
    return (uint64_t)zblk_rd32(p) | ((uint64_t)zblk_rd32(p + 4) << 32);
}

static void zblk_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void zblk_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void zblk_wr64(uint8_t *p, uint64_t v)
{
    zblk_wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    zblk_wr32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t zblk_crc32_buf(const uint8_t *buf, uint32_t len)
{
    uLong c = crc32(0L, Z_NULL, 0);
    if (buf && len > 0u)
        c = crc32(c, (const Bytef *)buf, (uInt)len);
    return (uint32_t)c;
}

static uint64_t zblk_align_up(uint64_t v, uint64_t align)
{
    return (v + align - 1ULL) & ~(align - 1ULL);
}

/* ==================== Portable Host OS File Layer ==================== */

typedef struct ZBLK_OS_FILE {
#if !defined(_WIN32)
    int    fd;
#else
    HANDLE handle;
#endif
    bool   read_only;
} ZBLK_OS_FILE;

static void zblk_os_init_empty(ZBLK_OS_FILE *zf)
{
#if !defined(_WIN32)
    zf->fd = -1;
#else
    zf->handle = INVALID_HANDLE_VALUE;
#endif
    zf->read_only = true;
}

static int zblk_os_open_path(const char *path, bool read_only, bool create_trunc, ZBLK_OS_FILE *zf)
{
    if (!path || !path[0] || !zf)
        return -EINVAL;
    zblk_os_init_empty(zf);
    zf->read_only = read_only;
#if !defined(_WIN32)
    {
        int flags = read_only ? O_RDONLY : O_RDWR;
        int fd;
        if (create_trunc)
            flags = O_RDWR | O_CREAT | O_TRUNC;
#ifdef O_CLOEXEC
        flags |= O_CLOEXEC;
#endif
        fd = open(path, flags, 0644);
        if (fd < 0)
            return -errno;
#ifdef FD_CLOEXEC
        (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
        zf->fd = fd;
        return 0;
    }
#else
    {
        DWORD access = (read_only && !create_trunc) ? GENERIC_READ : (GENERIC_READ | GENERIC_WRITE);
        DWORD disp = create_trunc ? CREATE_ALWAYS : OPEN_EXISTING;
        HANDLE h = CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE)
            return (GetLastError() == ERROR_FILE_NOT_FOUND) ? -ENOENT : -EIO;
        zf->handle = h;
        zf->read_only = (read_only && !create_trunc);
        return 0;
    }
#endif
}

static int zblk_os_open_dup_fd(int fd, bool read_only, ZBLK_OS_FILE *zf)
{
    if (fd < 0 || !zf)
        return -EINVAL;
    zblk_os_init_empty(zf);
    zf->read_only = read_only;
#if !defined(_WIN32)
    {
        int dfd = dup(fd);
        if (dfd < 0)
            return -errno;
#ifdef FD_CLOEXEC
        (void)fcntl(dfd, F_SETFD, FD_CLOEXEC);
#endif
        zf->fd = dfd;
        return 0;
    }
#else
    {
        HANDLE src = (HANDLE)_get_osfhandle(fd);
        HANDLE dup_h = INVALID_HANDLE_VALUE;
        if (src == INVALID_HANDLE_VALUE)
            return -EBADF;
        if (!DuplicateHandle(GetCurrentProcess(), src,
                             GetCurrentProcess(), &dup_h,
                             0, FALSE, DUPLICATE_SAME_ACCESS))
            return -EBADF;
        zf->handle = dup_h;
        return 0;
    }
#endif
}

static int zblk_os_pread(ZBLK_OS_FILE *zf, uint64_t offset, uint32_t len, uint8_t *buf)
{
    uint32_t done = 0u;
    if (!zf || (len > 0u && !buf))
        return -EINVAL;
#if !defined(_WIN32)
    if (zf->fd < 0)
        return -EBADF;
    while (done < len) {
        ssize_t n = pread(zf->fd, buf + done, (size_t)(len - done), (off_t)(offset + done));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (uint32_t)n;
    }
    return 0;
#else
    if (zf->handle == INVALID_HANDLE_VALUE)
        return -EBADF;
    while (done < len) {
        OVERLAPPED ov;
        DWORD got = 0;
        uint64_t cur = offset + done;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)(cur & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)(cur >> 32);
        if (!ReadFile(zf->handle, buf + done, (DWORD)(len - done), &got, &ov) || got == 0u)
            return -EIO;
        done += (uint32_t)got;
    }
    return 0;
#endif
}

static int zblk_os_pwrite(ZBLK_OS_FILE *zf, uint64_t offset, uint32_t len, const uint8_t *buf)
{
    uint32_t done = 0u;
    if (!zf || (len > 0u && !buf))
        return -EINVAL;
    if (zf->read_only)
        return -EROFS;
#if !defined(_WIN32)
    if (zf->fd < 0)
        return -EBADF;
    while (done < len) {
        ssize_t n = pwrite(zf->fd, buf + done, (size_t)(len - done), (off_t)(offset + done));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (uint32_t)n;
    }
    return 0;
#else
    if (zf->handle == INVALID_HANDLE_VALUE)
        return -EBADF;
    while (done < len) {
        OVERLAPPED ov;
        DWORD put = 0;
        uint64_t cur = offset + done;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)(cur & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)(cur >> 32);
        if (!WriteFile(zf->handle, buf + done, (DWORD)(len - done), &put, &ov) || put == 0u)
            return -EIO;
        done += (uint32_t)put;
    }
    return 0;
#endif
}

static int zblk_os_sync(ZBLK_OS_FILE *zf)
{
    if (!zf)
        return -EINVAL;
    if (zf->read_only)
        return 0;
#if !defined(_WIN32)
    if (zf->fd < 0)
        return -EBADF;
#ifdef __linux__
    if (fdatasync(zf->fd) != 0)
        return -errno;
#else
    if (fsync(zf->fd) != 0)
        return -errno;
#endif
    return 0;
#else
    if (zf->handle == INVALID_HANDLE_VALUE)
        return -EBADF;
    return FlushFileBuffers(zf->handle) ? 0 : -EIO;
#endif
}

static int zblk_os_fsize(ZBLK_OS_FILE *zf, uint64_t *out_size)
{
    if (!zf || !out_size)
        return -EINVAL;
#if !defined(_WIN32)
    {
        struct stat st;
        if (zf->fd < 0 || fstat(zf->fd, &st) != 0)
            return -EBADF;
        *out_size = (st.st_size > 0) ? (uint64_t)st.st_size : 0ULL;
        return 0;
    }
#else
    {
        LARGE_INTEGER li;
        if (zf->handle == INVALID_HANDLE_VALUE || !GetFileSizeEx(zf->handle, &li))
            return -EBADF;
        *out_size = (li.QuadPart > 0) ? (uint64_t)li.QuadPart : 0ULL;
        return 0;
    }
#endif
}

static void zblk_os_close(ZBLK_OS_FILE *zf)
{
    if (!zf)
        return;
#if !defined(_WIN32)
    if (zf->fd >= 0) {
        (void)close(zf->fd);
        zf->fd = -1;
    }
#else
    if (zf->handle != INVALID_HANDLE_VALUE) {
        CloseHandle(zf->handle);
        zf->handle = INVALID_HANDLE_VALUE;
    }
#endif
}

/* ==================== Superblock Wire Codec ==================== */

typedef struct ZBLK_SUPER {
    uint32_t version;
    uint16_t kind;
    uint16_t algo_id;
    uint32_t cluster_size;
    uint32_t clean_flag;
    uint64_t virtual_size;
    uint64_t generation;
    uint64_t index_offset;
    uint64_t index_entries;
    uint64_t data_eof;
    uint32_t tape_density;
    uint32_t tape_filemarks;
} ZBLK_SUPER;

static void zblk_super_encode(const ZBLK_SUPER *sb, uint8_t page[SIMH_ZBLK_SUPER_SIZE])
{
    uint32_t crc;
    memset(page, 0, SIMH_ZBLK_SUPER_SIZE);
    memcpy(page + 0x00u, SIMH_ZBLK_MAGIC, SIMH_ZBLK_MAGIC_LEN);
    zblk_wr32(page + 0x08u, sb->version);
    zblk_wr16(page + 0x0Cu, sb->kind);
    zblk_wr16(page + 0x0Eu, sb->algo_id);
    zblk_wr32(page + 0x10u, sb->cluster_size);
    zblk_wr32(page + 0x14u, sb->clean_flag);
    zblk_wr64(page + 0x18u, sb->virtual_size);
    zblk_wr64(page + 0x20u, sb->generation);
    zblk_wr64(page + 0x28u, sb->index_offset);
    zblk_wr64(page + 0x30u, sb->index_entries);
    zblk_wr64(page + 0x38u, sb->data_eof);
    zblk_wr32(page + 0x40u, sb->tape_density);
    zblk_wr32(page + 0x44u, sb->tape_filemarks);
    crc = zblk_crc32_buf(page, 0x7Cu);
    zblk_wr32(page + 0x7Cu, crc);
}

static int zblk_super_decode(const uint8_t *hdr128, ZBLK_SUPER *sb)
{
    uint32_t want_crc, got_crc;
    if (!hdr128 || !sb)
        return -EINVAL;
    if (memcmp(hdr128, SIMH_ZBLK_MAGIC, SIMH_ZBLK_MAGIC_LEN) != 0)
        return -EINVAL;
    want_crc = zblk_rd32(hdr128 + 0x7Cu);
    got_crc = zblk_crc32_buf(hdr128, 0x7Cu);
    if (want_crc != got_crc)
        return -EIO;
    memset(sb, 0, sizeof(*sb));
    sb->version        = zblk_rd32(hdr128 + 0x08u);
    sb->kind           = zblk_rd16(hdr128 + 0x0Cu);
    sb->algo_id        = zblk_rd16(hdr128 + 0x0Eu);
    sb->cluster_size   = zblk_rd32(hdr128 + 0x10u);
    sb->clean_flag     = zblk_rd32(hdr128 + 0x14u);
    sb->virtual_size   = zblk_rd64(hdr128 + 0x18u);
    sb->generation     = zblk_rd64(hdr128 + 0x20u);
    sb->index_offset   = zblk_rd64(hdr128 + 0x28u);
    sb->index_entries  = zblk_rd64(hdr128 + 0x30u);
    sb->data_eof       = zblk_rd64(hdr128 + 0x38u);
    sb->tape_density   = zblk_rd32(hdr128 + 0x40u);
    sb->tape_filemarks = zblk_rd32(hdr128 + 0x44u);
    if (sb->version != SIMH_ZBLK_VERSION)
        return -ENOTSUP;
    if (sb->algo_id != SIMH_ZBLK_ALGO_ZLIB1)
        return -ENOTSUP;
    return 0;
}

/* ==================== Auto-Detect & Peek Helpers ==================== */

bool simh_zblk_is_zblk_fd(int fd)
{
    uint8_t magic[SIMH_ZBLK_MAGIC_LEN];
    if (fd < 0)
        return false;
#if !defined(_WIN32)
    {
        ssize_t n;
        do {
            n = pread(fd, magic, SIMH_ZBLK_MAGIC_LEN, 0);
        } while (n < 0 && errno == EINTR);
        if (n != (ssize_t)SIMH_ZBLK_MAGIC_LEN)
            return false;
    }
#else
    {
        HANDLE h = (HANDLE)_get_osfhandle(fd);
        LARGE_INTEGER zero, saved;
        OVERLAPPED ov;
        DWORD got = 0;
        bool ok;
        if (h == INVALID_HANDLE_VALUE)
            return false;
        zero.QuadPart = 0;
        saved.QuadPart = 0;
        (void)SetFilePointerEx(h, zero, &saved, FILE_CURRENT);
        memset(&ov, 0, sizeof(ov));
        ok = ReadFile(h, magic, SIMH_ZBLK_MAGIC_LEN, &got, &ov) && (got == SIMH_ZBLK_MAGIC_LEN);
        (void)SetFilePointerEx(h, saved, NULL, FILE_BEGIN);
        if (!ok)
            return false;
    }
#endif
    return memcmp(magic, SIMH_ZBLK_MAGIC, SIMH_ZBLK_MAGIC_LEN) == 0;
}

bool simh_zblk_is_zblk_path(const char *path)
{
    ZBLK_OS_FILE zf;
    uint8_t magic[SIMH_ZBLK_MAGIC_LEN];
    bool match = false;
    if (zblk_os_open_path(path, true, false, &zf) != 0)
        return false;
    if (zblk_os_pread(&zf, 0ULL, SIMH_ZBLK_MAGIC_LEN, magic) == 0)
        match = (memcmp(magic, SIMH_ZBLK_MAGIC, SIMH_ZBLK_MAGIC_LEN) == 0);
    zblk_os_close(&zf);
    return match;
}

int simh_zblk_peek_fd(int fd, uint16_t *out_kind, uint64_t *out_virtual_size)
{
    ZBLK_OS_FILE zf;
    uint8_t hdr[128];
    ZBLK_SUPER sb;
    int rc = zblk_os_open_dup_fd(fd, true, &zf);
    if (rc != 0)
        return rc;
    rc = zblk_os_pread(&zf, 0ULL, sizeof(hdr), hdr);
    zblk_os_close(&zf);
    if (rc != 0)
        return rc;
    rc = zblk_super_decode(hdr, &sb);
    if (rc != 0)
        return rc;
    if (out_kind)
        *out_kind = sb.kind;
    if (out_virtual_size)
        *out_virtual_size = sb.virtual_size;
    return 0;
}

/* ==================== Disk Mode (kind = 1, 64 KiB Sparse Clusters) ==================== */

typedef struct ZBLK_L2_PAGE {
    uint64_t entries[SIMH_ZBLK_L2_ENTRIES];
    uint32_t slot_cap[SIMH_ZBLK_L2_ENTRIES];
    uint64_t slot_gen[SIMH_ZBLK_L2_ENTRIES];
    bool     dirty;
} ZBLK_L2_PAGE;

typedef struct ZBLK_DISK_CTX {
    ZBLK_OS_FILE   osf;
    ZBLK_SUPER     sb;
    uint64_t       num_clusters;
    uint64_t       l1_entries;
    uint64_t       l1_bytes;
    uint64_t      *l1;
    ZBLK_L2_PAGE **l2;
    bool           l1_dirty;
    bool           meta_dirty;
    bool           dz_ready;
    bool           iz_ready;
    z_stream       dstream;
    z_stream       istream;
    uint8_t        raw_buf[SIMH_ZBLK_CLUSTER_SIZE];
    uint8_t        comp_buf[SIMH_ZBLK_CLUSTER_SIZE + 1024u];
} ZBLK_DISK_CTX;

int simh_zblk_create_disk(const char *path, uint64_t virtual_size)
{
    ZBLK_OS_FILE zf;
    ZBLK_SUPER sb;
    uint8_t page[SIMH_ZBLK_SUPER_SIZE];
    uint8_t *l1_zero = NULL;
    uint64_t num_clusters, l1_entries, l1_bytes;
    int rc;

    if (!path || !path[0])
        return -EINVAL;
    num_clusters = (virtual_size + SIMH_ZBLK_CLUSTER_SIZE - 1ULL) >> SIMH_ZBLK_CLUSTER_SHIFT;
    l1_entries = (num_clusters > 0ULL)
        ? ((num_clusters + SIMH_ZBLK_L2_ENTRIES - 1ULL) >> SIMH_ZBLK_L2_SHIFT)
        : 1ULL;
    l1_bytes = zblk_align_up(l1_entries * 8ULL, 4096ULL);

    rc = zblk_os_open_path(path, false, true, &zf);
    if (rc != 0)
        return rc;

    memset(&sb, 0, sizeof(sb));
    sb.version       = SIMH_ZBLK_VERSION;
    sb.kind          = SIMH_ZBLK_KIND_DISK;
    sb.algo_id       = SIMH_ZBLK_ALGO_ZLIB1;
    sb.cluster_size  = SIMH_ZBLK_CLUSTER_SIZE;
    sb.clean_flag    = 1u;
    sb.virtual_size  = virtual_size;
    sb.generation    = 1ULL;
    sb.index_offset  = SIMH_ZBLK_SUPER_SIZE;
    sb.index_entries = l1_entries;
    sb.data_eof      = (uint64_t)SIMH_ZBLK_SUPER_SIZE + l1_bytes;

    zblk_super_encode(&sb, page);
    rc = zblk_os_pwrite(&zf, 0ULL, SIMH_ZBLK_SUPER_SIZE, page);
    if (rc == 0) {
        l1_zero = (uint8_t *)calloc(1u, (size_t)l1_bytes);
        if (!l1_zero)
            rc = -ENOMEM;
        else
            rc = zblk_os_pwrite(&zf, SIMH_ZBLK_SUPER_SIZE, (uint32_t)l1_bytes, l1_zero);
    }
    if (rc == 0)
        rc = zblk_os_sync(&zf);
    free(l1_zero);
    zblk_os_close(&zf);
    return rc;
}

static bool zblk_is_all_zero_64k(const uint8_t *buf)
{
    const uint64_t *p64 = (const uint64_t *)buf;
    size_t i;
    for (i = 0u; i < (SIMH_ZBLK_CLUSTER_SIZE / sizeof(uint64_t)); i++) {
        if (p64[i] != 0ULL)
            return false;
    }
    return true;
}

static int zblk_disk_load_l2(ZBLK_DISK_CTX *dc, uint64_t l1_idx, bool allocate_if_missing)
{
    ZBLK_L2_PAGE *pg;
    uint64_t l2_off;
    uint8_t raw_l2[SIMH_ZBLK_L2_ENTRIES * 8u];
    uint32_t i;
    int rc;

    if (l1_idx >= dc->l1_entries)
        return -EIO;
    if (dc->l2[l1_idx])
        return 0;

    l2_off = dc->l1[l1_idx];
    if (l2_off == 0ULL && !allocate_if_missing)
        return 0;

    pg = (ZBLK_L2_PAGE *)calloc(1u, sizeof(*pg));
    if (!pg)
        return -ENOMEM;

    if (l2_off != 0ULL) {
        rc = zblk_os_pread(&dc->osf, l2_off, sizeof(raw_l2), raw_l2);
        if (rc != 0) {
            free(pg);
            return rc;
        }
        for (i = 0u; i < SIMH_ZBLK_L2_ENTRIES; i++)
            pg->entries[i] = zblk_rd64(raw_l2 + (size_t)i * 8u);
    } else {
        l2_off = zblk_align_up(dc->sb.data_eof, 4096ULL);
        dc->sb.data_eof = l2_off + sizeof(raw_l2);
        dc->l1[l1_idx] = l2_off;
        dc->l1_dirty = true;
        dc->meta_dirty = true;
        pg->dirty = true;
    }
    dc->l2[l1_idx] = pg;
    return 0;
}

static int zblk_disk_read_cluster(ZBLK_DISK_CTX *dc, uint64_t cidx, uint8_t *dst64k)
{
    uint64_t l1_idx = cidx >> SIMH_ZBLK_L2_SHIFT;
    uint32_t l2_idx = (uint32_t)(cidx & (SIMH_ZBLK_L2_ENTRIES - 1u));
    ZBLK_L2_PAGE *pg;
    uint64_t ent, off;
    uint32_t stored_len;
    int rc, zr;

    if (l1_idx >= dc->l1_entries || dc->l1[l1_idx] == 0ULL) {
        memset(dst64k, 0, SIMH_ZBLK_CLUSTER_SIZE);
        return 0;
    }
    rc = zblk_disk_load_l2(dc, l1_idx, false);
    if (rc != 0)
        return rc;
    pg = dc->l2[l1_idx];
    ent = pg ? pg->entries[l2_idx] : 0ULL;
    if (ent == 0ULL) {
        memset(dst64k, 0, SIMH_ZBLK_CLUSTER_SIZE);
        return 0;
    }
    off = ent & SIMH_ZBLK_OFF_MASK;
    stored_len = (uint32_t)((ent >> 47) & 0xFFFFu) + 1u;

    if ((ent & SIMH_ZBLK_FLAG_RAW) != 0ULL) {
        if (stored_len != SIMH_ZBLK_CLUSTER_SIZE)
            return -EIO;
        return zblk_os_pread(&dc->osf, off, SIMH_ZBLK_CLUSTER_SIZE, dst64k);
    }

    if (stored_len > sizeof(dc->comp_buf))
        return -EIO;
    rc = zblk_os_pread(&dc->osf, off, stored_len, dc->comp_buf);
    if (rc != 0)
        return rc;
    if (inflateReset(&dc->istream) != Z_OK)
        return -EIO;
    dc->istream.next_in   = (Bytef *)dc->comp_buf;
    dc->istream.avail_in  = (uInt)stored_len;
    dc->istream.next_out  = (Bytef *)dst64k;
    dc->istream.avail_out = (uInt)SIMH_ZBLK_CLUSTER_SIZE;
    zr = inflate(&dc->istream, Z_FINISH);
    if (zr != Z_STREAM_END || dc->istream.total_out != SIMH_ZBLK_CLUSTER_SIZE)
        return -EIO;
    return 0;
}

static int zblk_disk_mark_dirty_once(ZBLK_DISK_CTX *dc)
{
    uint8_t page[SIMH_ZBLK_SUPER_SIZE];
    int rc;
    if (dc->sb.clean_flag == 0u)
        return 0;
    dc->sb.clean_flag = 0u;
    dc->meta_dirty = true;
    zblk_super_encode(&dc->sb, page);
    rc = zblk_os_pwrite(&dc->osf, 0ULL, SIMH_ZBLK_SUPER_SIZE, page);
    return rc;
}

static int zblk_disk_write_cluster(ZBLK_DISK_CTX *dc, uint64_t cidx, const uint8_t *src64k)
{
    uint64_t l1_idx = cidx >> SIMH_ZBLK_L2_SHIFT;
    uint32_t l2_idx = (uint32_t)(cidx & (SIMH_ZBLK_L2_ENTRIES - 1u));
    uint64_t next_gen = dc->sb.generation + 1ULL;
    ZBLK_L2_PAGE *pg;
    const uint8_t *payload;
    uint32_t stored_len;
    bool is_raw = false;
    uint64_t write_off;
    int rc, zr;

    if (dc->osf.read_only)
        return -EROFS;
    if (l1_idx >= dc->l1_entries)
        return -ENOSPC;

    /* Sparse zero fast-path: keep all-zero clusters unallocated (0 bytes on disk). */
    if (zblk_is_all_zero_64k(src64k)) {
        if (dc->l1[l1_idx] == 0ULL)
            return 0;
        rc = zblk_disk_load_l2(dc, l1_idx, false);
        if (rc != 0)
            return rc;
        pg = dc->l2[l1_idx];
        if (!pg || pg->entries[l2_idx] == 0ULL)
            return 0;
        rc = zblk_disk_mark_dirty_once(dc);
        if (rc != 0)
            return rc;
        pg->entries[l2_idx] = 0ULL;
        pg->slot_cap[l2_idx] = 0u;
        pg->slot_gen[l2_idx] = 0ULL;
        pg->dirty = true;
        dc->meta_dirty = true;
        return 0;
    }

    rc = zblk_disk_mark_dirty_once(dc);
    if (rc != 0)
        return rc;
    rc = zblk_disk_load_l2(dc, l1_idx, true);
    if (rc != 0)
        return rc;
    pg = dc->l2[l1_idx];

    /* Deflate at Z_BEST_SPEED; fall back to ZBLK_FLAG_RAW if comp_len >= 65536. */
    if (deflateReset(&dc->dstream) != Z_OK)
        return -EIO;
    dc->dstream.next_in   = (Bytef *)(uintptr_t)src64k;
    dc->dstream.avail_in  = (uInt)SIMH_ZBLK_CLUSTER_SIZE;
    dc->dstream.next_out  = (Bytef *)dc->comp_buf;
    dc->dstream.avail_out = (uInt)sizeof(dc->comp_buf);
    zr = deflate(&dc->dstream, Z_FINISH);
    if (zr == Z_STREAM_END && dc->dstream.total_out > 0u &&
        dc->dstream.total_out < SIMH_ZBLK_CLUSTER_SIZE) {
        payload = dc->comp_buf;
        stored_len = (uint32_t)dc->dstream.total_out;
        is_raw = false;
    } else {
        payload = src64k;
        stored_len = SIMH_ZBLK_CLUSTER_SIZE;
        is_raw = true;
    }

    /*
     * Crash-safe Copy-on-Write relocation:
     * Never overwrite a cluster slot committed in an earlier flush generation
     * (slot_gen != next_gen), and relocate on overwrite-expansion whenever
     * stored_len > slot_cap.
     */
    if (pg->entries[l2_idx] != 0ULL &&
        pg->slot_gen[l2_idx] == next_gen &&
        stored_len <= pg->slot_cap[l2_idx]) {
        write_off = pg->entries[l2_idx] & SIMH_ZBLK_OFF_MASK;
    } else {
        uint32_t alloc_cap = (uint32_t)zblk_align_up(stored_len, 64ULL);
        write_off = zblk_align_up(dc->sb.data_eof, 64ULL);
        dc->sb.data_eof = write_off + alloc_cap;
        pg->slot_cap[l2_idx] = alloc_cap;
        pg->slot_gen[l2_idx] = next_gen;
    }

    /* Write relocated cluster payload BEFORE updating L2 entry. */
    rc = zblk_os_pwrite(&dc->osf, write_off, stored_len, payload);
    if (rc != 0)
        return rc;

    pg->entries[l2_idx] = (is_raw ? SIMH_ZBLK_FLAG_RAW : 0ULL) |
                          ((uint64_t)(stored_len - 1u) << 47) |
                          (write_off & SIMH_ZBLK_OFF_MASK);
    pg->dirty = true;
    dc->meta_dirty = true;
    return 0;
}

static int zblk_disk_read(void *ctx, uint64_t offset, uint32_t len, uint8_t *buf)
{
    ZBLK_DISK_CTX *dc = (ZBLK_DISK_CTX *)ctx;
    uint32_t done = 0u;
    if (!dc)
        return -EBADF;
    if (offset > dc->sb.virtual_size || (uint64_t)len > dc->sb.virtual_size - offset)
        return -EIO;
    while (done < len) {
        uint64_t cur = offset + done;
        uint64_t cidx = cur >> SIMH_ZBLK_CLUSTER_SHIFT;
        uint32_t coff = (uint32_t)(cur & (SIMH_ZBLK_CLUSTER_SIZE - 1u));
        uint32_t chunk = SIMH_ZBLK_CLUSTER_SIZE - coff;
        int rc;
        if (chunk > len - done)
            chunk = len - done;
        if (coff == 0u && chunk == SIMH_ZBLK_CLUSTER_SIZE) {
            rc = zblk_disk_read_cluster(dc, cidx, buf + done);
            if (rc != 0)
                return rc;
        } else {
            rc = zblk_disk_read_cluster(dc, cidx, dc->raw_buf);
            if (rc != 0)
                return rc;
            memcpy(buf + done, dc->raw_buf + coff, chunk);
        }
        done += chunk;
    }
    return 0;
}

static int zblk_disk_write(void *ctx, uint64_t offset, uint32_t len, const uint8_t *buf)
{
    ZBLK_DISK_CTX *dc = (ZBLK_DISK_CTX *)ctx;
    uint32_t done = 0u;
    if (!dc)
        return -EBADF;
    if (dc->osf.read_only)
        return -EROFS;
    if (offset > dc->sb.virtual_size || (uint64_t)len > dc->sb.virtual_size - offset)
        return -ENOSPC;
    while (done < len) {
        uint64_t cur = offset + done;
        uint64_t cidx = cur >> SIMH_ZBLK_CLUSTER_SHIFT;
        uint32_t coff = (uint32_t)(cur & (SIMH_ZBLK_CLUSTER_SIZE - 1u));
        uint32_t chunk = SIMH_ZBLK_CLUSTER_SIZE - coff;
        int rc;
        if (chunk > len - done)
            chunk = len - done;
        if (coff == 0u && chunk == SIMH_ZBLK_CLUSTER_SIZE) {
            rc = zblk_disk_write_cluster(dc, cidx, buf + done);
            if (rc != 0)
                return rc;
        } else {
            /* Sub-cluster RMW */
            rc = zblk_disk_read_cluster(dc, cidx, dc->raw_buf);
            if (rc != 0)
                return rc;
            memcpy(dc->raw_buf + coff, buf + done, chunk);
            rc = zblk_disk_write_cluster(dc, cidx, dc->raw_buf);
            if (rc != 0)
                return rc;
        }
        done += chunk;
    }
    return 0;
}

static int zblk_disk_flush(void *ctx)
{
    ZBLK_DISK_CTX *dc = (ZBLK_DISK_CTX *)ctx;
    uint8_t raw_l2[SIMH_ZBLK_L2_ENTRIES * 8u];
    uint8_t page[SIMH_ZBLK_SUPER_SIZE];
    uint64_t i;
    int rc;

    if (!dc)
        return -EBADF;
    if (dc->osf.read_only)
        return 0;
    if (!dc->meta_dirty && dc->sb.clean_flag == 1u)
        return 0;

    /* 1. Durable barrier on relocated cluster payloads BEFORE writing L2/L1 entries. */
    rc = zblk_os_sync(&dc->osf);
    if (rc != 0)
        return rc;

    /* 2. Persist dirty L2 tables and dirty L1 table, then sync. */
    for (i = 0ULL; i < dc->l1_entries; i++) {
        ZBLK_L2_PAGE *pg = dc->l2[i];
        uint32_t j;
        if (!pg || !pg->dirty || dc->l1[i] == 0ULL)
            continue;
        for (j = 0u; j < SIMH_ZBLK_L2_ENTRIES; j++)
            zblk_wr64(raw_l2 + (size_t)j * 8u, pg->entries[j]);
        rc = zblk_os_pwrite(&dc->osf, dc->l1[i], sizeof(raw_l2), raw_l2);
        if (rc != 0)
            return rc;
        pg->dirty = false;
    }
    if (dc->l1_dirty) {
        uint8_t *l1_buf = (uint8_t *)calloc(1u, (size_t)dc->l1_bytes);
        if (!l1_buf)
            return -ENOMEM;
        for (i = 0ULL; i < dc->l1_entries; i++)
            zblk_wr64(l1_buf + (size_t)i * 8u, dc->l1[i]);
        rc = zblk_os_pwrite(&dc->osf, dc->sb.index_offset, (uint32_t)dc->l1_bytes, l1_buf);
        free(l1_buf);
        if (rc != 0)
            return rc;
        dc->l1_dirty = false;
    }
    rc = zblk_os_sync(&dc->osf);
    if (rc != 0)
        return rc;

    /* 3. Persist CRC-32-protected superblock (gen++, clean_flag = 1), then sync. */
    dc->sb.generation++;
    dc->sb.clean_flag = 1u;
    zblk_super_encode(&dc->sb, page);
    rc = zblk_os_pwrite(&dc->osf, 0ULL, SIMH_ZBLK_SUPER_SIZE, page);
    if (rc != 0)
        return rc;
    rc = zblk_os_sync(&dc->osf);
    if (rc != 0)
        return rc;

    dc->meta_dirty = false;
    return 0;
}

static uint64_t zblk_disk_capacity(void *ctx)
{
    ZBLK_DISK_CTX *dc = (ZBLK_DISK_CTX *)ctx;
    return dc ? dc->sb.virtual_size : 0ULL;
}

static void zblk_disk_close(void *ctx)
{
    ZBLK_DISK_CTX *dc = (ZBLK_DISK_CTX *)ctx;
    uint64_t i;
    if (!dc)
        return;
    if (!dc->osf.read_only)
        (void)zblk_disk_flush(dc);
    if (dc->dz_ready)
        (void)deflateEnd(&dc->dstream);
    if (dc->iz_ready)
        (void)inflateEnd(&dc->istream);
    if (dc->l2) {
        for (i = 0ULL; i < dc->l1_entries; i++)
            free(dc->l2[i]);
        free(dc->l2);
    }
    free(dc->l1);
    zblk_os_close(&dc->osf);
    free(dc);
}

static const SIMH_BLKIO_OPS g_zblk_disk_ops = {
    zblk_disk_read, zblk_disk_write, zblk_disk_flush, zblk_disk_capacity, zblk_disk_close
};

static int zblk_open_disk_common(ZBLK_OS_FILE *zf, bool read_only, uint32_t *out_blk_id)
{
    ZBLK_DISK_CTX *dc;
    uint8_t hdr[128];
    uint8_t *l1_raw = NULL;
    uint64_t phys_sz = 0ULL, i;
    int rc;

    if (!out_blk_id) {
        zblk_os_close(zf);
        return -EINVAL;
    }
    dc = (ZBLK_DISK_CTX *)calloc(1u, sizeof(*dc));
    if (!dc) {
        zblk_os_close(zf);
        return -ENOMEM;
    }
    dc->osf = *zf;
    zblk_os_init_empty(zf);

    rc = zblk_os_pread(&dc->osf, 0ULL, sizeof(hdr), hdr);
    if (rc != 0)
        goto fail;
    rc = zblk_super_decode(hdr, &dc->sb);
    if (rc != 0)
        goto fail;
    if (dc->sb.kind != SIMH_ZBLK_KIND_DISK || dc->sb.cluster_size != SIMH_ZBLK_CLUSTER_SIZE) {
        rc = -EINVAL;
        goto fail;
    }
    dc->num_clusters = (dc->sb.virtual_size + SIMH_ZBLK_CLUSTER_SIZE - 1ULL) >> SIMH_ZBLK_CLUSTER_SHIFT;
    dc->l1_entries = dc->sb.index_entries;
    if (dc->l1_entries == 0ULL || dc->l1_entries > (1ULL << 24)) {
        rc = -EIO;
        goto fail;
    }
    dc->l1_bytes = zblk_align_up(dc->l1_entries * 8ULL, 4096ULL);
    if (zblk_os_fsize(&dc->osf, &phys_sz) == 0 && phys_sz > dc->sb.data_eof)
        dc->sb.data_eof = phys_sz;

    dc->l1 = (uint64_t *)calloc((size_t)dc->l1_entries, sizeof(uint64_t));
    dc->l2 = (ZBLK_L2_PAGE **)calloc((size_t)dc->l1_entries, sizeof(ZBLK_L2_PAGE *));
    l1_raw = (uint8_t *)malloc((size_t)dc->l1_bytes);
    if (!dc->l1 || !dc->l2 || !l1_raw) {
        rc = -ENOMEM;
        goto fail;
    }
    rc = zblk_os_pread(&dc->osf, dc->sb.index_offset, (uint32_t)dc->l1_bytes, l1_raw);
    if (rc != 0)
        goto fail;
    for (i = 0ULL; i < dc->l1_entries; i++)
        dc->l1[i] = zblk_rd64(l1_raw + (size_t)i * 8u);
    free(l1_raw);
    l1_raw = NULL;

    if (deflateInit(&dc->dstream, Z_BEST_SPEED) != Z_OK) {
        rc = -ENOMEM;
        goto fail;
    }
    dc->dz_ready = true;
    if (inflateInit(&dc->istream) != Z_OK) {
        rc = -ENOMEM;
        goto fail;
    }
    dc->iz_ready = true;

    rc = simh_blkio_open_custom(&g_zblk_disk_ops, dc, read_only, out_blk_id);
    if (rc != 0)
        goto fail;
    return 0;

fail:
    free(l1_raw);
    zblk_disk_close(dc);
    return rc;
}

int simh_zblk_open_disk(const char *path, bool read_only, uint32_t *out_blk_id)
{
    ZBLK_OS_FILE zf;
    int rc = zblk_os_open_path(path, read_only, false, &zf);
    if (rc != 0)
        return rc;
    return zblk_open_disk_common(&zf, read_only, out_blk_id);
}

int simh_zblk_open_disk_fd(int fd, bool read_only, uint32_t *out_blk_id)
{
    ZBLK_OS_FILE zf;
    int rc = zblk_os_open_dup_fd(fd, read_only, &zf);
    if (rc != 0)
        return rc;
    return zblk_open_disk_common(&zf, read_only, out_blk_id);
}

/* ==================== Tape Mode (kind = 2, Framed Variable-Record Stream) ==================== */

#define ZBLK_TAPE_REC_MAGIC     0x5254425Au /* "ZBTR" LE */
#define ZBLK_TAPE_REC_HDR_LEN   20u
#define ZBLK_TAPE_IDX_ENT_LEN   24u
#define ZBLK_TAPE_MAX_REC_BYTES (16u * 1024u * 1024u)

typedef struct ZBLK_TAPE_IDX_ENT {
    uint64_t file_offset;
    uint32_t raw_len;
    uint32_t stored_len;
    uint32_t crc32;
    uint8_t  rec_type;
    uint8_t  flags;
} ZBLK_TAPE_IDX_ENT;

typedef struct ZBLK_TAPE_CTX {
    ZBLK_OS_FILE       osf;
    ZBLK_SUPER         sb;
    ZBLK_TAPE_IDX_ENT *idx;
    uint64_t           num_recs;
    uint64_t           cap_recs;
    uint64_t           cur_rec;
    uint32_t           cur_rec_off; /* sub-record offset for fixed-block reads */
    bool               meta_dirty;
    bool               dz_ready;
    bool               iz_ready;
    z_stream           dstream;
    z_stream           istream;
    uint8_t           *work_raw;
    uint32_t           work_raw_cap;
    uint64_t           cached_rec_idx;
    uint8_t           *work_comp;
    uint32_t           work_comp_cap;
} ZBLK_TAPE_CTX;

int simh_zblk_create_tape(const char *path, uint8_t density_code)
{
    ZBLK_OS_FILE zf;
    ZBLK_SUPER sb;
    uint8_t page[SIMH_ZBLK_SUPER_SIZE];
    int rc;

    if (!path || !path[0])
        return -EINVAL;
    rc = zblk_os_open_path(path, false, true, &zf);
    if (rc != 0)
        return rc;

    memset(&sb, 0, sizeof(sb));
    sb.version       = SIMH_ZBLK_VERSION;
    sb.kind          = SIMH_ZBLK_KIND_TAPE;
    sb.algo_id       = SIMH_ZBLK_ALGO_ZLIB1;
    sb.cluster_size  = 0u;
    sb.clean_flag    = 1u;
    sb.virtual_size  = 0ULL;
    sb.generation    = 1ULL;
    sb.index_offset  = SIMH_ZBLK_SUPER_SIZE;
    sb.index_entries = 0ULL;
    sb.data_eof      = SIMH_ZBLK_SUPER_SIZE;
    sb.tape_density  = (uint32_t)density_code;
    sb.tape_filemarks = 0u;

    zblk_super_encode(&sb, page);
    rc = zblk_os_pwrite(&zf, 0ULL, SIMH_ZBLK_SUPER_SIZE, page);
    if (rc == 0)
        rc = zblk_os_sync(&zf);
    zblk_os_close(&zf);
    return rc;
}

static int zblk_tape_ensure_idx(ZBLK_TAPE_CTX *tc, uint64_t need)
{
    uint64_t ncap;
    ZBLK_TAPE_IDX_ENT *nidx;
    if (need <= tc->cap_recs)
        return 0;
    ncap = tc->cap_recs ? (tc->cap_recs * 2ULL) : 64ULL;
    while (ncap < need)
        ncap *= 2ULL;
    nidx = (ZBLK_TAPE_IDX_ENT *)realloc(tc->idx, (size_t)ncap * sizeof(*nidx));
    if (!nidx)
        return -ENOMEM;
    tc->idx = nidx;
    tc->cap_recs = ncap;
    return 0;
}

static int zblk_tape_ensure_bufs(ZBLK_TAPE_CTX *tc, uint32_t raw_need)
{
    uint32_t comp_need;
    if (raw_need > ZBLK_TAPE_MAX_REC_BYTES)
        return -EINVAL;
    if (raw_need > tc->work_raw_cap) {
        uint32_t ncap = (raw_need < 65536u) ? 65536u : raw_need;
        uint8_t *nb = (uint8_t *)realloc(tc->work_raw, ncap);
        if (!nb)
            return -ENOMEM;
        tc->work_raw = nb;
        tc->work_raw_cap = ncap;
        tc->cached_rec_idx = UINT64_MAX;
    }
    comp_need = raw_need + (raw_need >> 8) + 1024u;
    if (comp_need > tc->work_comp_cap) {
        uint8_t *nb = (uint8_t *)realloc(tc->work_comp, comp_need);
        if (!nb)
            return -ENOMEM;
        tc->work_comp = nb;
        tc->work_comp_cap = comp_need;
    }
    return 0;
}

static uint32_t zblk_tape_recount_filemarks(const ZBLK_TAPE_CTX *tc)
{
    uint64_t i;
    uint32_t fms = 0u;
    for (i = 0ULL; i < tc->num_recs; i++) {
        if (tc->idx[i].rec_type == SIMH_ZBLK_REC_FILEMARK)
            fms++;
    }
    return fms;
}

static int zblk_tape_mark_dirty_once(ZBLK_TAPE_CTX *tc)
{
    uint8_t page[SIMH_ZBLK_SUPER_SIZE];
    if (tc->sb.clean_flag == 0u)
        return 0;
    tc->sb.clean_flag = 0u;
    tc->meta_dirty = true;
    zblk_super_encode(&tc->sb, page);
    return zblk_os_pwrite(&tc->osf, 0ULL, SIMH_ZBLK_SUPER_SIZE, page);
}

/* Truncate logical stream at cur_rec when writing after REWIND or reverse SPACE. */
static void zblk_tape_prepare_append(ZBLK_TAPE_CTX *tc)
{
    if (tc->cur_rec < tc->num_recs) {
        tc->sb.data_eof = (tc->cur_rec == 0ULL)
            ? (uint64_t)SIMH_ZBLK_SUPER_SIZE
            : tc->idx[tc->cur_rec].file_offset;
        tc->num_recs = tc->cur_rec;
        tc->sb.tape_filemarks = zblk_tape_recount_filemarks(tc);
    }
    tc->cur_rec_off = 0u;
    tc->cached_rec_idx = UINT64_MAX;
}

static int zblk_tape_append_frame(ZBLK_TAPE_CTX *tc, uint8_t rec_type,
                                  const uint8_t *buf, uint32_t raw_len)
{
    uint8_t hdr[ZBLK_TAPE_REC_HDR_LEN];
    const uint8_t *payload = NULL;
    uint32_t stored_len = 0u, crc = 0u;
    uint8_t flags = 0u;
    uint64_t rec_off;
    int rc;

    if (!tc)
        return -EBADF;
    if (tc->osf.read_only)
        return -EROFS;
    if (raw_len > ZBLK_TAPE_MAX_REC_BYTES || (raw_len > 0u && !buf))
        return -EINVAL;

    rc = zblk_tape_mark_dirty_once(tc);
    if (rc != 0)
        return rc;
    rc = zblk_tape_ensure_idx(tc, tc->cur_rec + 1ULL);
    if (rc != 0)
        return rc;

    zblk_tape_prepare_append(tc);
    rec_off = tc->sb.data_eof;

    if (rec_type == SIMH_ZBLK_REC_DATA && raw_len > 0u) {
        int zr;
        rc = zblk_tape_ensure_bufs(tc, raw_len);
        if (rc != 0)
            return rc;
        crc = zblk_crc32_buf(buf, raw_len);
        if (deflateReset(&tc->dstream) != Z_OK)
            return -EIO;
        tc->dstream.next_in   = (Bytef *)(uintptr_t)buf;
        tc->dstream.avail_in  = (uInt)raw_len;
        tc->dstream.next_out  = (Bytef *)tc->work_comp;
        tc->dstream.avail_out = (uInt)tc->work_comp_cap;
        zr = deflate(&tc->dstream, Z_FINISH);
        if (zr == Z_STREAM_END && tc->dstream.total_out > 0u &&
            tc->dstream.total_out < raw_len) {
            payload = tc->work_comp;
            stored_len = (uint32_t)tc->dstream.total_out;
            flags = 0u;
        } else {
            payload = buf;
            stored_len = raw_len;
            flags = SIMH_ZBLK_REC_FLAG_RAW;
        }
    } else if (rec_type == SIMH_ZBLK_REC_DATA) {
        flags = SIMH_ZBLK_REC_FLAG_RAW;
    }

    zblk_wr32(hdr + 0x00u, ZBLK_TAPE_REC_MAGIC);
    hdr[0x04u] = rec_type;
    hdr[0x05u] = flags;
    zblk_wr16(hdr + 0x06u, 0u);
    zblk_wr32(hdr + 0x08u, raw_len);
    zblk_wr32(hdr + 0x0Cu, stored_len);
    zblk_wr32(hdr + 0x10u, crc);

    rc = zblk_os_pwrite(&tc->osf, rec_off, ZBLK_TAPE_REC_HDR_LEN, hdr);
    if (rc != 0)
        return rc;
    if (stored_len > 0u) {
        rc = zblk_os_pwrite(&tc->osf, rec_off + ZBLK_TAPE_REC_HDR_LEN, stored_len, payload);
        if (rc != 0)
            return rc;
    }

    tc->idx[tc->num_recs].file_offset = rec_off;
    tc->idx[tc->num_recs].raw_len     = raw_len;
    tc->idx[tc->num_recs].stored_len  = stored_len;
    tc->idx[tc->num_recs].crc32       = crc;
    tc->idx[tc->num_recs].rec_type    = rec_type;
    tc->idx[tc->num_recs].flags       = flags;
    tc->num_recs++;
    tc->cur_rec = tc->num_recs;
    tc->sb.data_eof = rec_off + ZBLK_TAPE_REC_HDR_LEN + stored_len;
    if (rec_type == SIMH_ZBLK_REC_FILEMARK)
        tc->sb.tape_filemarks++;
    tc->meta_dirty = true;
    return 0;
}

static int zblk_tape_load_record_raw(ZBLK_TAPE_CTX *tc, uint64_t ridx)
{
    const ZBLK_TAPE_IDX_ENT *e;
    int rc;

    if (ridx >= tc->num_recs)
        return -EIO;
    if (tc->cached_rec_idx == ridx)
        return 0;
    e = &tc->idx[ridx];
    if (e->rec_type != SIMH_ZBLK_REC_DATA)
        return -EINVAL;
    rc = zblk_tape_ensure_bufs(tc, e->raw_len ? e->raw_len : 1u);
    if (rc != 0)
        return rc;
    if (e->raw_len == 0u) {
        tc->cached_rec_idx = ridx;
        return 0;
    }
    if ((e->flags & SIMH_ZBLK_REC_FLAG_RAW) != 0u) {
        if (e->stored_len != e->raw_len)
            return -EIO;
        rc = zblk_os_pread(&tc->osf, e->file_offset + ZBLK_TAPE_REC_HDR_LEN,
                           e->raw_len, tc->work_raw);
        if (rc != 0)
            return rc;
    } else {
        int zr;
        if (e->stored_len > tc->work_comp_cap)
            return -EIO;
        rc = zblk_os_pread(&tc->osf, e->file_offset + ZBLK_TAPE_REC_HDR_LEN,
                           e->stored_len, tc->work_comp);
        if (rc != 0)
            return rc;
        if (inflateReset(&tc->istream) != Z_OK)
            return -EIO;
        tc->istream.next_in   = (Bytef *)tc->work_comp;
        tc->istream.avail_in  = (uInt)e->stored_len;
        tc->istream.next_out  = (Bytef *)tc->work_raw;
        tc->istream.avail_out = (uInt)e->raw_len;
        zr = inflate(&tc->istream, Z_FINISH);
        if (zr != Z_STREAM_END || tc->istream.total_out != e->raw_len)
            return -EIO;
    }
    if (zblk_crc32_buf(tc->work_raw, e->raw_len) != e->crc32)
        return -EIO;
    tc->cached_rec_idx = ridx;
    return 0;
}

static int zblk_tape_flush(void *ctx)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    uint8_t page[SIMH_ZBLK_SUPER_SIZE];
    int rc;

    if (!tc)
        return -EBADF;
    if (tc->osf.read_only)
        return 0;
    if (!tc->meta_dirty && tc->sb.clean_flag == 1u)
        return 0;

    rc = zblk_os_sync(&tc->osf);
    if (rc != 0)
        return rc;

    /* Persist record/filemark index right after data_eof. */
    tc->sb.index_offset  = tc->sb.data_eof;
    tc->sb.index_entries = tc->num_recs;
    if (tc->num_recs > 0ULL) {
        size_t ibytes = (size_t)tc->num_recs * ZBLK_TAPE_IDX_ENT_LEN;
        uint8_t *ibuf = (uint8_t *)malloc(ibytes);
        uint64_t i;
        if (!ibuf)
            return -ENOMEM;
        for (i = 0ULL; i < tc->num_recs; i++) {
            uint8_t *p = ibuf + (size_t)i * ZBLK_TAPE_IDX_ENT_LEN;
            zblk_wr64(p + 0x00u, tc->idx[i].file_offset);
            zblk_wr32(p + 0x08u, tc->idx[i].raw_len);
            zblk_wr32(p + 0x0Cu, tc->idx[i].stored_len);
            zblk_wr32(p + 0x10u, tc->idx[i].crc32);
            p[0x14u] = tc->idx[i].rec_type;
            p[0x15u] = tc->idx[i].flags;
            zblk_wr16(p + 0x16u, 0u);
        }
        rc = zblk_os_pwrite(&tc->osf, tc->sb.index_offset, (uint32_t)ibytes, ibuf);
        free(ibuf);
        if (rc != 0)
            return rc;
        rc = zblk_os_sync(&tc->osf);
        if (rc != 0)
            return rc;
    }

    tc->sb.generation++;
    tc->sb.clean_flag = 1u;
    zblk_super_encode(&tc->sb, page);
    rc = zblk_os_pwrite(&tc->osf, 0ULL, SIMH_ZBLK_SUPER_SIZE, page);
    if (rc != 0)
        return rc;
    rc = zblk_os_sync(&tc->osf);
    if (rc != 0)
        return rc;
    tc->meta_dirty = false;
    return 0;
}

static int zblk_tape_ops_write_record(void *ctx, const uint8_t *buf, uint32_t len)
{
    return zblk_tape_append_frame((ZBLK_TAPE_CTX *)ctx, SIMH_ZBLK_REC_DATA, buf, len);
}

static int zblk_tape_ops_read_stream(void *ctx, bool fixed_mode, uint32_t req_bytes,
                                     uint8_t *buf, uint32_t *out_bytes,
                                     bool *out_filemark, bool *out_eod, bool *out_ili)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    uint32_t copied = 0u;
    int rc;

    if (!tc || !out_bytes || !out_filemark || !out_eod || !out_ili)
        return -EINVAL;
    *out_bytes = 0u;
    *out_filemark = false;
    *out_eod = false;
    *out_ili = false;
    if (req_bytes == 0u)
        return 0;
    if (!buf)
        return -EINVAL;

    if (!fixed_mode) {
        /* Variable-record mode: read at most 1 framed record. */
        const ZBLK_TAPE_IDX_ENT *e;
        uint32_t n;
        tc->cur_rec_off = 0u;
        if (tc->cur_rec >= tc->num_recs || tc->idx[tc->cur_rec].rec_type == SIMH_ZBLK_REC_EOM) {
            *out_eod = true;
            return 0;
        }
        e = &tc->idx[tc->cur_rec];
        if (e->rec_type == SIMH_ZBLK_REC_FILEMARK) {
            tc->cur_rec++;
            *out_filemark = true;
            return 0;
        }
        rc = zblk_tape_load_record_raw(tc, tc->cur_rec);
        if (rc != 0)
            return rc;
        n = (e->raw_len < req_bytes) ? e->raw_len : req_bytes;
        if (n > 0u)
            memcpy(buf, tc->work_raw, n);
        if (e->raw_len != req_bytes)
            *out_ili = true;
        tc->cur_rec++;
        *out_bytes = n;
        return 0;
    }

    /* Fixed-block mode: satisfy req_bytes across DATA records up to FILEMARK/EOD. */
    while (copied < req_bytes) {
        const ZBLK_TAPE_IDX_ENT *e;
        uint32_t avail, take;
        if (tc->cur_rec >= tc->num_recs || tc->idx[tc->cur_rec].rec_type == SIMH_ZBLK_REC_EOM) {
            if (copied == 0u)
                *out_eod = true;
            break;
        }
        e = &tc->idx[tc->cur_rec];
        if (e->rec_type == SIMH_ZBLK_REC_FILEMARK) {
            if (copied == 0u) {
                tc->cur_rec++;
                tc->cur_rec_off = 0u;
                *out_filemark = true;
            }
            break;
        }
        rc = zblk_tape_load_record_raw(tc, tc->cur_rec);
        if (rc != 0)
            return rc;
        if (tc->cur_rec_off >= e->raw_len) {
            tc->cur_rec++;
            tc->cur_rec_off = 0u;
            continue;
        }
        avail = e->raw_len - tc->cur_rec_off;
        take = req_bytes - copied;
        if (take > avail)
            take = avail;
        memcpy(buf + copied, tc->work_raw + tc->cur_rec_off, take);
        copied += take;
        tc->cur_rec_off += take;
        if (tc->cur_rec_off >= e->raw_len) {
            tc->cur_rec++;
            tc->cur_rec_off = 0u;
        }
    }
    *out_bytes = copied;
    return 0;
}

static int zblk_tape_ops_write_filemarks(void *ctx, uint32_t count)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    uint32_t i;
    int rc;
    if (!tc)
        return -EBADF;
    for (i = 0u; i < count; i++) {
        rc = zblk_tape_append_frame(tc, SIMH_ZBLK_REC_FILEMARK, NULL, 0u);
        if (rc != 0)
            return rc;
    }
    return zblk_tape_flush(tc);
}

static int zblk_tape_ops_write_eom(void *ctx)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    int rc = zblk_tape_append_frame(tc, SIMH_ZBLK_REC_EOM, NULL, 0u);
    if (rc != 0)
        return rc;
    return zblk_tape_flush(tc);
}

static int zblk_tape_ops_rewind(void *ctx)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    if (!tc)
        return -EBADF;
    tc->cur_rec = 0ULL;
    tc->cur_rec_off = 0u;
    return 0;
}

static int zblk_tape_ops_space(void *ctx, uint8_t code, int32_t count,
                               int32_t *out_moved, bool *out_filemark, bool *out_eod)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    int32_t moved = 0;
    if (!tc)
        return -EBADF;
    if (out_moved) *out_moved = 0;
    if (out_filemark) *out_filemark = false;
    if (out_eod) *out_eod = false;
    tc->cur_rec_off = 0u;

    if (code == 3u) { /* EOD */
        uint64_t pos = tc->num_recs;
        if (pos > 0ULL && tc->idx[pos - 1ULL].rec_type == SIMH_ZBLK_REC_EOM)
            pos--;
        tc->cur_rec = pos;
        return 0;
    }

    if (code == 0u) { /* [SSC-2] §6.8 records / blocks */
        if (count > 0) {
            while (moved < count) {
                if (tc->cur_rec >= tc->num_recs ||
                    tc->idx[tc->cur_rec].rec_type == SIMH_ZBLK_REC_EOM) {
                    if (out_eod) *out_eod = true;
                    break;
                }
                if (tc->idx[tc->cur_rec].rec_type == SIMH_ZBLK_REC_FILEMARK) {
                    tc->cur_rec++;
                    if (out_filemark) *out_filemark = true;
                    break;
                }
                tc->cur_rec++;
                moved++;
            }
        } else if (count < 0) {
            while (moved > count) {
                if (tc->cur_rec == 0ULL) {
                    if (out_eod) *out_eod = true;
                    break;
                }
                if (tc->idx[tc->cur_rec - 1ULL].rec_type == SIMH_ZBLK_REC_FILEMARK) {
                    tc->cur_rec--;
                    if (out_filemark) *out_filemark = true;
                    break;
                }
                tc->cur_rec--;
                moved--;
            }
        }
        if (out_moved) *out_moved = moved;
        return 0;
    }

    if (code == 1u) { /* [SSC-2] §6.8 filemarks */
        if (count > 0) {
            while (moved < count) {
                if (tc->cur_rec >= tc->num_recs ||
                    tc->idx[tc->cur_rec].rec_type == SIMH_ZBLK_REC_EOM) {
                    if (out_eod) *out_eod = true;
                    break;
                }
                if (tc->idx[tc->cur_rec].rec_type == SIMH_ZBLK_REC_FILEMARK)
                    moved++;
                tc->cur_rec++;
            }
        } else if (count < 0) {
            while (moved > count) {
                if (tc->cur_rec == 0ULL) {
                    if (out_eod) *out_eod = true;
                    break;
                }
                tc->cur_rec--;
                if (tc->idx[tc->cur_rec].rec_type == SIMH_ZBLK_REC_FILEMARK)
                    moved--;
            }
        }
        if (out_moved) *out_moved = moved;
        return 0;
    }

    return -ENOTSUP;
}

static int zblk_tape_ops_get_stats(void *ctx, uint64_t *out_num_records,
                                   uint64_t *out_cur_rec, uint32_t *out_filemarks,
                                   uint8_t *out_density)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    if (!tc)
        return -EBADF;
    if (out_num_records) *out_num_records = tc->num_recs;
    if (out_cur_rec)     *out_cur_rec     = tc->cur_rec;
    if (out_filemarks)   *out_filemarks   = tc->sb.tape_filemarks;
    if (out_density)     *out_density     = (uint8_t)tc->sb.tape_density;
    return 0;
}

/* Fallback SIMH_BLKIO_OPS for tape targets (flush/close lifecycle). */
static int zblk_tape_blk_read(void *ctx, uint64_t offset, uint32_t len, uint8_t *buf)
{
    uint32_t got = 0u;
    bool fm = false, eod = false, ili = false;
    (void)offset;
    return zblk_tape_ops_read_stream(ctx, true, len, buf, &got, &fm, &eod, &ili);
}

static int zblk_tape_blk_write(void *ctx, uint64_t offset, uint32_t len, const uint8_t *buf)
{
    (void)offset;
    return zblk_tape_ops_write_record(ctx, buf, len);
}

static uint64_t zblk_tape_blk_capacity(void *ctx)
{
    (void)ctx;
    return 0ULL; /* sequential stream */
}

static void zblk_tape_close(void *ctx)
{
    ZBLK_TAPE_CTX *tc = (ZBLK_TAPE_CTX *)ctx;
    if (!tc)
        return;
    if (!tc->osf.read_only)
        (void)zblk_tape_flush(tc);
    if (tc->dz_ready)
        (void)deflateEnd(&tc->dstream);
    if (tc->iz_ready)
        (void)inflateEnd(&tc->istream);
    free(tc->idx);
    free(tc->work_raw);
    free(tc->work_comp);
    zblk_os_close(&tc->osf);
    free(tc);
}

static const SIMH_BLKIO_OPS g_zblk_tape_blk_ops = {
    zblk_tape_blk_read, zblk_tape_blk_write, zblk_tape_flush, zblk_tape_blk_capacity, zblk_tape_close
};

static const SIMH_BLKIO_TAPE_OPS g_zblk_tape_stream_ops = {
    zblk_tape_ops_write_record,
    zblk_tape_ops_read_stream,
    zblk_tape_ops_write_filemarks,
    zblk_tape_ops_write_eom,
    zblk_tape_ops_rewind,
    zblk_tape_ops_space,
    zblk_tape_ops_get_stats
};

/* Scan framed "ZBTR" stream sequentially when recovering an un-flushed tape. */
static int zblk_tape_scan_frames(ZBLK_TAPE_CTX *tc, uint64_t phys_sz)
{
    uint64_t off = SIMH_ZBLK_SUPER_SIZE;
    tc->num_recs = 0ULL;
    while (off + ZBLK_TAPE_REC_HDR_LEN <= phys_sz) {
        uint8_t hdr[ZBLK_TAPE_REC_HDR_LEN];
        uint32_t magic, raw_len, stored_len, crc;
        uint8_t rec_type, flags;
        int rc;
        if (zblk_os_pread(&tc->osf, off, ZBLK_TAPE_REC_HDR_LEN, hdr) != 0)
            break;
        magic = zblk_rd32(hdr + 0x00u);
        if (magic != ZBLK_TAPE_REC_MAGIC)
            break;
        rec_type   = hdr[0x04u];
        flags      = hdr[0x05u];
        raw_len    = zblk_rd32(hdr + 0x08u);
        stored_len = zblk_rd32(hdr + 0x0Cu);
        crc        = zblk_rd32(hdr + 0x10u);
        if (rec_type < SIMH_ZBLK_REC_DATA || rec_type > SIMH_ZBLK_REC_EOM)
            break;
        if (stored_len > ZBLK_TAPE_MAX_REC_BYTES ||
            off + ZBLK_TAPE_REC_HDR_LEN + stored_len > phys_sz)
            break;
        rc = zblk_tape_ensure_idx(tc, tc->num_recs + 1ULL);
        if (rc != 0)
            return rc;
        tc->idx[tc->num_recs].file_offset = off;
        tc->idx[tc->num_recs].raw_len     = raw_len;
        tc->idx[tc->num_recs].stored_len  = stored_len;
        tc->idx[tc->num_recs].crc32       = crc;
        tc->idx[tc->num_recs].rec_type    = rec_type;
        tc->idx[tc->num_recs].flags       = flags;
        tc->num_recs++;
        off += ZBLK_TAPE_REC_HDR_LEN + stored_len;
    }
    tc->sb.data_eof = off;
    tc->sb.tape_filemarks = zblk_tape_recount_filemarks(tc);
    return 0;
}

static int zblk_open_tape_common(ZBLK_OS_FILE *zf, bool read_only, uint32_t *out_blk_id)
{
    ZBLK_TAPE_CTX *tc;
    uint8_t hdr[128];
    uint64_t phys_sz = 0ULL;
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    int rc;

    if (!out_blk_id) {
        zblk_os_close(zf);
        return -EINVAL;
    }
    tc = (ZBLK_TAPE_CTX *)calloc(1u, sizeof(*tc));
    if (!tc) {
        zblk_os_close(zf);
        return -ENOMEM;
    }
    tc->osf = *zf;
    tc->cached_rec_idx = UINT64_MAX;
    zblk_os_init_empty(zf);

    rc = zblk_os_pread(&tc->osf, 0ULL, sizeof(hdr), hdr);
    if (rc != 0)
        goto fail;
    rc = zblk_super_decode(hdr, &tc->sb);
    if (rc != 0)
        goto fail;
    if (tc->sb.kind != SIMH_ZBLK_KIND_TAPE) {
        rc = -EINVAL;
        goto fail;
    }
    (void)zblk_os_fsize(&tc->osf, &phys_sz);

    if (tc->sb.clean_flag == 1u && tc->sb.index_entries > 0ULL) {
        size_t ibytes = (size_t)tc->sb.index_entries * ZBLK_TAPE_IDX_ENT_LEN;
        uint8_t *ibuf;
        uint64_t i;
        if (tc->sb.index_entries > (1ULL << 24)) {
            rc = -EIO;
            goto fail;
        }
        rc = zblk_tape_ensure_idx(tc, tc->sb.index_entries);
        if (rc != 0)
            goto fail;
        ibuf = (uint8_t *)malloc(ibytes);
        if (!ibuf) {
            rc = -ENOMEM;
            goto fail;
        }
        rc = zblk_os_pread(&tc->osf, tc->sb.index_offset, (uint32_t)ibytes, ibuf);
        if (rc != 0) {
            free(ibuf);
            goto fail;
        }
        for (i = 0ULL; i < tc->sb.index_entries; i++) {
            const uint8_t *p = ibuf + (size_t)i * ZBLK_TAPE_IDX_ENT_LEN;
            tc->idx[i].file_offset = zblk_rd64(p + 0x00u);
            tc->idx[i].raw_len     = zblk_rd32(p + 0x08u);
            tc->idx[i].stored_len  = zblk_rd32(p + 0x0Cu);
            tc->idx[i].crc32       = zblk_rd32(p + 0x10u);
            tc->idx[i].rec_type    = p[0x14u];
            tc->idx[i].flags       = p[0x15u];
        }
        free(ibuf);
        tc->num_recs = tc->sb.index_entries;
        tc->sb.tape_filemarks = zblk_tape_recount_filemarks(tc);
    } else if (tc->sb.clean_flag == 0u && phys_sz > SIMH_ZBLK_SUPER_SIZE) {
        rc = zblk_tape_scan_frames(tc, phys_sz);
        if (rc != 0)
            goto fail;
    }

    if (deflateInit(&tc->dstream, Z_BEST_SPEED) != Z_OK) {
        rc = -ENOMEM;
        goto fail;
    }
    tc->dz_ready = true;
    if (inflateInit(&tc->istream) != Z_OK) {
        rc = -ENOMEM;
        goto fail;
    }
    tc->iz_ready = true;

    rc = simh_blkio_open_custom(&g_zblk_tape_blk_ops, tc, read_only, &blk_id);
    if (rc != 0)
        goto fail;
    (void)simh_blkio_set_tape_ops(blk_id, &g_zblk_tape_stream_ops);
    *out_blk_id = blk_id;
    return 0;

fail:
    zblk_tape_close(tc);
    return rc;
}

int simh_zblk_open_tape(const char *path, bool read_only, uint32_t *out_blk_id)
{
    ZBLK_OS_FILE zf;
    int rc = zblk_os_open_path(path, read_only, false, &zf);
    if (rc != 0)
        return rc;
    return zblk_open_tape_common(&zf, read_only, out_blk_id);
}

int simh_zblk_open_tape_fd(int fd, bool read_only, uint32_t *out_blk_id)
{
    ZBLK_OS_FILE zf;
    int rc = zblk_os_open_dup_fd(fd, read_only, &zf);
    if (rc != 0)
        return rc;
    return zblk_open_tape_common(&zf, read_only, out_blk_id);
}

/* ==================== Unified Auto-Detect & Public Tape Wrappers ==================== */

int simh_zblk_open_auto_fd(int fd, uint64_t raw_size_bytes, bool is_tape,
                           bool read_only, uint32_t *out_blk_id, bool *out_is_zblk)
{
    if (out_is_zblk)
        *out_is_zblk = false;
    if (fd < 0 || !out_blk_id)
        return -EINVAL;
    if (simh_zblk_is_zblk_fd(fd)) {
        int rc = is_tape
            ? simh_zblk_open_tape_fd(fd, read_only, out_blk_id)
            : simh_zblk_open_disk_fd(fd, read_only, out_blk_id);
        if (rc == 0 && out_is_zblk)
            *out_is_zblk = true;
        return rc;
    }
    return simh_blkio_open_raw(fd, raw_size_bytes, read_only, out_blk_id);
}

static ZBLK_TAPE_CTX *zblk_get_tape_ctx(uint32_t blk_id)
{
    (void)simh_blkio_drain_target(blk_id);
    return (ZBLK_TAPE_CTX *)simh_blkio_get_custom_ctx(blk_id, &g_zblk_tape_blk_ops);
}

int simh_zblk_tape_write_record(uint32_t blk_id, const uint8_t *buf, uint32_t len)
{
    ZBLK_TAPE_CTX *tc = zblk_get_tape_ctx(blk_id);
    if (!tc)
        return -EBADF;
    if (simh_blkio_is_ro(blk_id))
        return -EROFS;
    return zblk_tape_ops_write_record(tc, buf, len);
}

int simh_zblk_tape_read_record(uint32_t blk_id, uint8_t *buf, uint32_t cap,
                               uint32_t *out_len, bool *out_filemark, bool *out_eod)
{
    ZBLK_TAPE_CTX *tc = zblk_get_tape_ctx(blk_id);
    bool ili = false;
    uint32_t got = 0u;
    bool fm = false, eod = false;
    int rc;
    if (!tc)
        return -EBADF;
    rc = zblk_tape_ops_read_stream(tc, false, cap, buf, &got, &fm, &eod, &ili);
    if (out_len)      *out_len      = got;
    if (out_filemark) *out_filemark = fm;
    if (out_eod)      *out_eod      = eod;
    return rc;
}

int simh_zblk_tape_write_filemarks(uint32_t blk_id, uint32_t count)
{
    ZBLK_TAPE_CTX *tc = zblk_get_tape_ctx(blk_id);
    if (!tc)
        return -EBADF;
    if (simh_blkio_is_ro(blk_id))
        return -EROFS;
    return zblk_tape_ops_write_filemarks(tc, count);
}

int simh_zblk_tape_write_eom(uint32_t blk_id)
{
    ZBLK_TAPE_CTX *tc = zblk_get_tape_ctx(blk_id);
    if (!tc)
        return -EBADF;
    if (simh_blkio_is_ro(blk_id))
        return -EROFS;
    return zblk_tape_ops_write_eom(tc);
}

int simh_zblk_tape_rewind(uint32_t blk_id)
{
    ZBLK_TAPE_CTX *tc = zblk_get_tape_ctx(blk_id);
    if (!tc)
        return -EBADF;
    return zblk_tape_ops_rewind(tc);
}

int simh_zblk_tape_space(uint32_t blk_id, uint8_t code, int32_t count,
                         int32_t *out_moved, bool *out_filemark, bool *out_eod)
{
    ZBLK_TAPE_CTX *tc = zblk_get_tape_ctx(blk_id);
    if (!tc)
        return -EBADF;
    return zblk_tape_ops_space(tc, code, count, out_moved, out_filemark, out_eod);
}

int simh_zblk_tape_get_stats(uint32_t blk_id, uint64_t *out_num_records,
                             uint64_t *out_cur_rec, uint32_t *out_filemarks,
                             uint8_t *out_density)
{
    ZBLK_TAPE_CTX *tc = zblk_get_tape_ctx(blk_id);
    if (!tc)
        return -EBADF;
    return zblk_tape_ops_get_stats(tc, out_num_records, out_cur_rec,
                                   out_filemarks, out_density);
}
