/* sparc_hostfs.c: Clean-room Tier 1 firmware HostFS device (SPARC v9 / sun4u)

   Copyright (c) 2026, Richard Fogle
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

   Design contract: HOSTFS_FIRMWARE_SPEC.md §2
   - Big-endian 4-register MMIO doorbell at SPARC_HOSTFS_PA (0x1FFF1500000).
   - 64-byte big-endian HOSTFS_REQ descriptor (OPEN/READ/WRITE/CLOSE/STAT/READDIR).
   - Root resolved once via realpath(); rejects NUL bytes, '..' traversal,
     and symlinks escaping the attached root directory.
   - Enforces read-only (-R or SET HOSTFS RO) returning HOSTFS_EROFS.
   - Calls atomic sparc_jit_invalidate_phys(pa, len) on every guest RAM write
     before returning from the doorbell (outside hostfs_lock).
*/

#include "sparc_hostfs.h"
#include "sparc_jit.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define UNIT_V_HFS_RO   (UNIT_V_UF + 0)
#define UNIT_HFS_RO     (1u << UNIT_V_HFS_RO)

#define HFS_DBG_TRACE   0x01u

typedef struct {
    t_bool  in_use;
    t_bool  writable;
    int     host_fd;
    char    rel[HOSTFS_MAX_PATH];
} HFS_FD;

typedef struct {
    t_bool  attached;
    t_bool  ro;
    t_bool  trace;
    char    root[PATH_MAX];
    size_t  root_len;
    char    bootfile[HOSTFS_MAX_PATH];
    uint32  req_pa_lo;
    uint32  req_pa_hi;
    int32   last_status;
    HFS_FD  fds[HOSTFS_MAX_FDS];
    t_uint64 stat_ops;
    t_uint64 stat_reads;
    t_uint64 stat_writes;
    t_uint64 stat_errors;
    /* Sorted READDIR cache (eliminates O(N^2) scans across sequential offsets) */
    t_bool  rd_cache_valid;
    char    rd_cache_rel[HOSTFS_MAX_PATH];
    char  **rd_cache_names;
    size_t  rd_cache_count;
} HFS_STATE;

static pthread_mutex_t hostfs_lock = PTHREAD_MUTEX_INITIALIZER;
static HFS_STATE hfs;

static DEBTAB hostfs_debug[] = {
    { "TRACE", HFS_DBG_TRACE, "Trace HostFS doorbell operations" },
    { NULL, 0, NULL }
};

static UNIT hostfs_unit = {
    UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0)
};

/* Helpers for big-endian byte encoding/decoding */
static uint32 hfs_get_be32(const uint8 *p)
{
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
           ((uint32)p[2] << 8)  | (uint32)p[3];
}

static t_uint64 hfs_get_be64(const uint8 *p)
{
    return ((t_uint64)hfs_get_be32(p) << 32) | (t_uint64)hfs_get_be32(p + 4);
}

static void hfs_put_be32(uint8 *p, uint32 v)
{
    p[0] = (uint8)(v >> 24);
    p[1] = (uint8)(v >> 16);
    p[2] = (uint8)(v >> 8);
    p[3] = (uint8)v;
}

static void hfs_put_be64(uint8 *p, t_uint64 v)
{
    hfs_put_be32(p, (uint32)(v >> 32));
    hfs_put_be32(p + 4, (uint32)v);
}

/* Bulk guest physical read/write (RAM fast path + generic fallback).
   Caller MUST NOT hold hostfs_lock during writes that trigger SMC invalidation. */
static t_bool hfs_guest_read(t_uint64 pa, uint8 *dst, uint32 len)
{
    uint32 i;
    if (len == 0u)
        return TRUE;
    if (sparc_mem != NULL && pa <= sparc_mem_size && (t_uint64)len <= sparc_mem_size - pa) {
        memcpy(dst, sparc_mem + pa, len);
        return TRUE;
    }
    for (i = 0; i < len; i++) {
        t_uint64 v = 0;
        if (!sparc_phys_read(pa + i, 1u, &v))
            return FALSE;
        dst[i] = (uint8)v;
    }
    return TRUE;
}

static t_bool hfs_guest_write(t_uint64 pa, const uint8 *src, uint32 len)
{
    uint32 i;
    if (len == 0u)
        return TRUE;
    if (sparc_mem != NULL && pa <= sparc_mem_size && (t_uint64)len <= sparc_mem_size - pa) {
        memcpy(sparc_mem + pa, src, len);
        sparc_jit_invalidate_phys(pa, len);
        return TRUE;
    }
    for (i = 0; i < len; i++) {
        if (!sparc_phys_write(pa + i, 1u, src[i]))
            return FALSE;
    }
    return TRUE;
}

/* Release sorted READDIR cache (caller holds hostfs_lock) */
static void hfs_rd_cache_clear_locked(void)
{
    size_t i;
    if (hfs.rd_cache_names != NULL) {
        for (i = 0; i < hfs.rd_cache_count; i++)
            free(hfs.rd_cache_names[i]);
        free(hfs.rd_cache_names);
        hfs.rd_cache_names = NULL;
    }
    hfs.rd_cache_count = 0;
    hfs.rd_cache_rel[0] = '\0';
    hfs.rd_cache_valid = FALSE;
}

static int hfs_name_cmp(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

/* Close all open guest FDs (caller holds hostfs_lock) */
static void hfs_close_all_locked(void)
{
    uint32 i;
    hfs_rd_cache_clear_locked();
    for (i = 0; i < HOSTFS_MAX_FDS; i++) {
        if (hfs.fds[i].in_use) {
            if (hfs.fds[i].host_fd >= 0)
                close(hfs.fds[i].host_fd);
            memset(&hfs.fds[i], 0, sizeof(hfs.fds[i]));
            hfs.fds[i].host_fd = -1;
        }
    }
}

/* Map host errno to negative POSIX-style HostFS error code */
static int32 hfs_errno_map(int err)
{
    switch (err) {
    case ENOENT:       return HOSTFS_ENOENT;
    case ENOTDIR:      return HOSTFS_ENOENT;
    case EBADF:        return HOSTFS_EBADF;
    case EACCES:       return HOSTFS_EACCES;
    case EPERM:        return HOSTFS_EACCES;
    case EINVAL:       return HOSTFS_EINVAL;
    case EMFILE:       return HOSTFS_EMFILE;
    case ENFILE:       return HOSTFS_EMFILE;
    case EROFS:        return HOSTFS_EROFS;
    case ENAMETOOLONG: return HOSTFS_ENAMETOOLONG;
    case ELOOP:        return HOSTFS_ELOOP;
    default:           return HOSTFS_EIO;
    }
}

/* Check whether a resolved absolute path is strictly equal to or inside root */
static t_bool hfs_path_within_root(const char *root, size_t root_len, const char *resolved)
{
    if (root_len == 0)
        return FALSE;
    if (strcmp(resolved, root) == 0)
        return TRUE;
    if (root_len == 1 && root[0] == '/')
        return resolved[0] == '/';
    return (strncmp(resolved, root, root_len) == 0 && resolved[root_len] == '/');
}

/* Reject NUL bytes, '..' segments, and construct normalized relative path.
   Caller holds hostfs_lock. */
static int32 hfs_sanitize_rel(const char *raw, uint32 raw_len, char *out, size_t out_cap)
{
    uint32 i;
    const char *p, *end;
    size_t pos = 0;

    if (raw_len >= out_cap || raw_len >= HOSTFS_MAX_PATH)
        return HOSTFS_ENAMETOOLONG;

    for (i = 0; i < raw_len; i++) {
        if (raw[i] == '\0')
            return HOSTFS_EINVAL;
    }

    p = raw;
    end = raw + raw_len;
    while (p < end && *p == '/')
        p++;

    out[0] = '\0';
    while (p < end) {
        const char *seg = p;
        size_t slen;
        while (p < end && *p != '/')
            p++;
        slen = (size_t)(p - seg);
        while (p < end && *p == '/')
            p++;
        if (slen == 0 || (slen == 1 && seg[0] == '.'))
            continue;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.')
            return HOSTFS_EACCES;
        if (pos > 0) {
            if (pos + 1 >= out_cap)
                return HOSTFS_ENAMETOOLONG;
            out[pos++] = '/';
        }
        if (pos + slen >= out_cap)
            return HOSTFS_ENAMETOOLONG;
        memcpy(out + pos, seg, slen);
        pos += slen;
        out[pos] = '\0';
    }
    return HOSTFS_OK;
}

/* Resolve a sanitized relative path safely under hfs.root.
   When allow_create is TRUE and the leaf does not exist, validates parent realpath()
   and rejects symlink leaves escaping root. Caller holds hostfs_lock. */
static int32 hfs_resolve_locked(const char *rel, t_bool allow_create, char *out_abs, size_t out_cap)
{
    char candidate[PATH_MAX];
    char resolved[PATH_MAX];
    int n;

    if (!hfs.attached || hfs.root_len == 0)
        return HOSTFS_ENOENT;

    if (rel[0] == '\0') {
        if (hfs.root_len + 1 > out_cap)
            return HOSTFS_ENAMETOOLONG;
        memcpy(out_abs, hfs.root, hfs.root_len + 1);
        return HOSTFS_OK;
    }

    n = snprintf(candidate, sizeof(candidate), "%s/%s", hfs.root, rel);
    if (n < 0 || (size_t)n >= sizeof(candidate))
        return HOSTFS_ENAMETOOLONG;

    if (realpath(candidate, resolved) != NULL) {
        if (!hfs_path_within_root(hfs.root, hfs.root_len, resolved))
            return HOSTFS_EACCES;
        if (strlen(resolved) + 1 > out_cap)
            return HOSTFS_ENAMETOOLONG;
        strcpy(out_abs, resolved);
        return HOSTFS_OK;
    }

    if (!allow_create || errno != ENOENT) {
        if (errno == ENOENT) {
            struct stat lst;
            if (lstat(candidate, &lst) == 0 && S_ISLNK(lst.st_mode))
                return HOSTFS_EACCES;
            return HOSTFS_ENOENT;
        }
        return hfs_errno_map(errno);
    }

    /* New file creation: validate parent directory realpath() and reject '/' or '..' in base */
    {
        char parent_raw[PATH_MAX];
        char parent_res[PATH_MAX];
        const char *slash = strrchr(rel, '/');
        const char *base = slash ? (slash + 1) : rel;
        struct stat lst;

        if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0 || strchr(base, '/') != NULL)
            return HOSTFS_EINVAL;

        if (slash != NULL) {
            size_t plen = (size_t)(slash - rel);
            n = snprintf(parent_raw, sizeof(parent_raw), "%s/%.*s", hfs.root, (int)plen, rel);
        } else {
            n = snprintf(parent_raw, sizeof(parent_raw), "%s", hfs.root);
        }
        if (n < 0 || (size_t)n >= sizeof(parent_raw))
            return HOSTFS_ENAMETOOLONG;

        if (realpath(parent_raw, parent_res) == NULL)
            return hfs_errno_map(errno);
        if (!hfs_path_within_root(hfs.root, hfs.root_len, parent_res))
            return HOSTFS_EACCES;

        n = snprintf(out_abs, out_cap, "%s/%s", parent_res, base);
        if (n < 0 || (size_t)n >= out_cap)
            return HOSTFS_ENAMETOOLONG;

        /* Reject dangling symlink at target path */
        if (lstat(out_abs, &lst) == 0 && S_ISLNK(lst.st_mode))
            return HOSTFS_EACCES;
        return HOSTFS_OK;
    }
}

static t_bool hfs_trace_on(void)
{
    return (hfs.trace || (hostfs_dev.dctrl & HFS_DBG_TRACE) != 0);
}

static int32 hfs_exec_req(t_uint64 req_pa)
{
    uint8 req[HOSTFS_REQ_SIZE];
    uint32 op, flags, buf_len, path_len, mode = 0;
    int32 fd, status = HOSTFS_OK;
    t_uint64 offset, buf_pa, path_pa, file_size = 0;
    char raw_path[HOSTFS_MAX_PATH];
    char rel_path[HOSTFS_MAX_PATH];
    char abs_path[PATH_MAX];
    uint8 *xfer_buf = NULL;
    t_uint64 write_pa = 0;
    uint32 write_len = 0;
    int host_fd = -1;
    t_bool trace = FALSE;

    if (!hfs_guest_read(req_pa, req, HOSTFS_REQ_SIZE))
        return HOSTFS_EIO;

    op       = hfs_get_be32(req + HFS_OFF_OP);
    flags    = hfs_get_be32(req + HFS_OFF_FLAGS);
    fd       = (int32)hfs_get_be32(req + HFS_OFF_FD);
    offset   = hfs_get_be64(req + HFS_OFF_OFFSET);
    buf_pa   = hfs_get_be64(req + HFS_OFF_BUF_PA);
    buf_len  = hfs_get_be32(req + HFS_OFF_BUF_LEN);
    path_len = hfs_get_be32(req + HFS_OFF_PATH_LEN);
    path_pa  = hfs_get_be64(req + HFS_OFF_PATH_PA);

    if (buf_len > HOSTFS_MAX_XFER)
        buf_len = HOSTFS_MAX_XFER;

    /* Read guest path string before taking hostfs_lock */
    if (op == HOSTFS_OP_OPEN || op == HOSTFS_OP_STAT || op == HOSTFS_OP_READDIR) {
        if (path_len >= HOSTFS_MAX_PATH) {
            status = HOSTFS_ENAMETOOLONG;
            goto writeback;
        }
        if (path_len > 0 && !hfs_guest_read(path_pa, (uint8 *)raw_path, path_len)) {
            status = HOSTFS_EIO;
            goto writeback;
        }
        raw_path[path_len] = '\0';
    }

    /* For WRITE, copy guest buffer out before taking hostfs_lock */
    if (op == HOSTFS_OP_WRITE && buf_len > 0) {
        xfer_buf = (uint8 *)malloc(buf_len);
        if (xfer_buf == NULL) {
            status = HOSTFS_EIO;
            goto writeback;
        }
        if (!hfs_guest_read(buf_pa, xfer_buf, buf_len)) {
            status = HOSTFS_EIO;
            goto writeback;
        }
    }

    pthread_mutex_lock(&hostfs_lock);
    trace = hfs_trace_on();
    hfs.stat_ops++;

    if (!hfs.attached) {
        status = HOSTFS_ENOENT;
        goto unlock_done;
    }

    switch (op) {
    case HOSTFS_OP_OPEN: {
        t_bool wants_write = ((flags & (HOSTFS_O_WRONLY | HOSTFS_O_RDWR | HOSTFS_O_CREAT | HOSTFS_O_TRUNC)) != 0);
        int oflags = 0;
        int slot = -1;
        uint32 i;
        struct stat st;

        if (wants_write && hfs.ro) {
            status = HOSTFS_EROFS;
            break;
        }
        status = hfs_sanitize_rel(raw_path, path_len, rel_path, sizeof(rel_path));
        if (status != HOSTFS_OK)
            break;
        status = hfs_resolve_locked(rel_path, (flags & HOSTFS_O_CREAT) != 0, abs_path, sizeof(abs_path));
        if (status != HOSTFS_OK)
            break;

        for (i = 0; i < HOSTFS_MAX_FDS; i++) {
            if (!hfs.fds[i].in_use) {
                slot = (int)i;
                break;
            }
        }
        if (slot < 0) {
            status = HOSTFS_EMFILE;
            break;
        }

        if ((flags & HOSTFS_O_RDWR) != 0)
            oflags = O_RDWR;
        else if ((flags & HOSTFS_O_WRONLY) != 0)
            oflags = O_WRONLY;
        else
            oflags = O_RDONLY;
        if (flags & HOSTFS_O_CREAT) oflags |= O_CREAT;
        if (flags & HOSTFS_O_TRUNC) oflags |= O_TRUNC;
        oflags |= O_NONBLOCK;
#ifdef O_NOFOLLOW
        oflags |= O_NOFOLLOW;
#endif
        host_fd = open(abs_path, oflags, 0644);
        if (host_fd < 0) {
            status = hfs_errno_map(errno);
            break;
        }
        if (fstat(host_fd, &st) != 0) {
            int e = errno;
            close(host_fd);
            host_fd = -1;
            status = hfs_errno_map(e);
            break;
        }
        if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) {
            close(host_fd);
            host_fd = -1;
            status = HOSTFS_EACCES;
            break;
        }
        file_size = (t_uint64)st.st_size;
        mode = S_ISDIR(st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;
        hfs.fds[slot].in_use = TRUE;
        hfs.fds[slot].writable = wants_write;
        hfs.fds[slot].host_fd = host_fd;
        strncpy(hfs.fds[slot].rel, rel_path, sizeof(hfs.fds[slot].rel) - 1);
        hfs.fds[slot].rel[sizeof(hfs.fds[slot].rel) - 1] = '\0';
        status = slot;
        break;
    }

    case HOSTFS_OP_READ: {
        ssize_t n;
        if (fd < 0 || (uint32)fd >= HOSTFS_MAX_FDS || !hfs.fds[fd].in_use) {
            status = HOSTFS_EBADF;
            break;
        }
        if (buf_len == 0) {
            status = 0;
            break;
        }
        xfer_buf = (uint8 *)malloc(buf_len);
        if (xfer_buf == NULL) {
            status = HOSTFS_EIO;
            break;
        }
        n = pread(hfs.fds[fd].host_fd, xfer_buf, buf_len, (off_t)offset);
        if (n < 0) {
            status = hfs_errno_map(errno);
            break;
        }
        status = (int32)n;
        write_pa = buf_pa;
        write_len = (uint32)n;
        hfs.stat_reads += (t_uint64)n;
        break;
    }

    case HOSTFS_OP_WRITE: {
        ssize_t n;
        if (hfs.ro) {
            status = HOSTFS_EROFS;
            break;
        }
        if (fd < 0 || (uint32)fd >= HOSTFS_MAX_FDS || !hfs.fds[fd].in_use) {
            status = HOSTFS_EBADF;
            break;
        }
        if (!hfs.fds[fd].writable) {
            status = HOSTFS_EBADF;
            break;
        }
        if (buf_len == 0) {
            status = 0;
            break;
        }
        n = pwrite(hfs.fds[fd].host_fd, xfer_buf, buf_len, (off_t)offset);
        if (n < 0) {
            status = hfs_errno_map(errno);
            break;
        }
        status = (int32)n;
        hfs.stat_writes += (t_uint64)n;
        break;
    }

    case HOSTFS_OP_CLOSE:
        if (fd < 0 || (uint32)fd >= HOSTFS_MAX_FDS || !hfs.fds[fd].in_use) {
            status = HOSTFS_EBADF;
            break;
        }
        if (hfs.fds[fd].host_fd >= 0)
            close(hfs.fds[fd].host_fd);
        memset(&hfs.fds[fd], 0, sizeof(hfs.fds[fd]));
        hfs.fds[fd].host_fd = -1;
        status = HOSTFS_OK;
        break;

    case HOSTFS_OP_STAT: {
        struct stat st;
        status = hfs_sanitize_rel(raw_path, path_len, rel_path, sizeof(rel_path));
        if (status != HOSTFS_OK)
            break;
        status = hfs_resolve_locked(rel_path, FALSE, abs_path, sizeof(abs_path));
        if (status != HOSTFS_OK)
            break;
        if (stat(abs_path, &st) != 0) {
            status = hfs_errno_map(errno);
            break;
        }
        file_size = (t_uint64)st.st_size;
        mode = S_ISDIR(st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;
        status = HOSTFS_OK;
        break;
    }

    case HOSTFS_OP_READDIR: {
        status = hfs_sanitize_rel(raw_path, path_len, rel_path, sizeof(rel_path));
        if (status != HOSTFS_OK)
            break;
        status = hfs_resolve_locked(rel_path, FALSE, abs_path, sizeof(abs_path));
        if (status != HOSTFS_OK)
            break;
        if (!hfs.rd_cache_valid || offset == 0u || strcmp(hfs.rd_cache_rel, rel_path) != 0) {
            DIR *dir;
            struct dirent *de;
            char **names = NULL;
            size_t count = 0, cap = 0;

            hfs_rd_cache_clear_locked();
            dir = opendir(abs_path);
            if (dir == NULL) {
                status = hfs_errno_map(errno);
                break;
            }
            while ((de = readdir(dir)) != NULL) {
                char *copy;
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                if (count == cap) {
                    size_t ncap = cap ? (cap * 2u) : 32u;
                    char **tmp = (char **)realloc(names, ncap * sizeof(char *));
                    if (tmp == NULL) {
                        size_t i;
                        for (i = 0; i < count; i++)
                            free(names[i]);
                        free(names);
                        closedir(dir);
                        status = HOSTFS_EIO;
                        goto readdir_done;
                    }
                    names = tmp;
                    cap = ncap;
                }
                copy = (char *)malloc(strlen(de->d_name) + 1u);
                if (copy == NULL) {
                    size_t i;
                    for (i = 0; i < count; i++)
                        free(names[i]);
                    free(names);
                    closedir(dir);
                    status = HOSTFS_EIO;
                    goto readdir_done;
                }
                strcpy(copy, de->d_name);
                names[count++] = copy;
            }
            closedir(dir);
            if (count > 1u)
                qsort(names, count, sizeof(char *), hfs_name_cmp);
            hfs.rd_cache_names = names;
            hfs.rd_cache_count = count;
            strncpy(hfs.rd_cache_rel, rel_path, sizeof(hfs.rd_cache_rel) - 1u);
            hfs.rd_cache_rel[sizeof(hfs.rd_cache_rel) - 1u] = '\0';
            hfs.rd_cache_valid = TRUE;
        }
        if (offset >= (t_uint64)hfs.rd_cache_count) {
            status = HOSTFS_ENOENT;
            break;
        }
        {
            const char *name = hfs.rd_cache_names[(size_t)offset];
            char entry_path[PATH_MAX];
            struct stat st;
            size_t nlen = strlen(name);
            if (buf_len == 0 || nlen + 1 > buf_len) {
                status = HOSTFS_ENAMETOOLONG;
            } else {
                xfer_buf = (uint8 *)malloc(nlen + 1);
                if (xfer_buf == NULL) {
                    status = HOSTFS_EIO;
                } else {
                    memcpy(xfer_buf, name, nlen + 1);
                    write_pa = buf_pa;
                    write_len = (uint32)(nlen + 1);
                    status = (int32)nlen;
                }
                if (snprintf(entry_path, sizeof(entry_path), "%s/%s", abs_path, name) < (int)sizeof(entry_path)) {
                    char eres[PATH_MAX];
                    if (realpath(entry_path, eres) != NULL &&
                        hfs_path_within_root(hfs.root, hfs.root_len, eres) &&
                        stat(eres, &st) == 0) {
                        file_size = (t_uint64)st.st_size;
                        mode = S_ISDIR(st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;
                    }
                }
            }
        }
    readdir_done:
        break;
    }

    default:
        status = HOSTFS_ENOSYS;
        break;
    }

unlock_done:
    if (status < 0)
        hfs.stat_errors++;
    hfs.last_status = status;
    pthread_mutex_unlock(&hostfs_lock);

    /* Perform guest RAM writes & atomic JIT SMC invalidation OUTSIDE hostfs_lock */
    if (write_len > 0 && xfer_buf != NULL) {
        if (!hfs_guest_write(write_pa, xfer_buf, write_len)) {
            status = HOSTFS_EIO;
            pthread_mutex_lock(&hostfs_lock);
            hfs.last_status = status;
            hfs.stat_errors++;
            pthread_mutex_unlock(&hostfs_lock);
        }
    }

writeback:
    free(xfer_buf);
    hfs_put_be32(req + HFS_OFF_STATUS, (uint32)status);
    hfs_put_be64(req + HFS_OFF_FILE_SIZE, file_size);
    hfs_put_be32(req + HFS_OFF_MODE, mode);
    hfs_guest_write(req_pa, req, HOSTFS_REQ_SIZE);

    if (trace) {
        fprintf(stderr, "[HOSTFS] op=%u fd=%d off=0x%llx len=%u path='%s' -> %d (sz=%llu mode=%u)\n",
                op, fd, (unsigned long long)offset, buf_len,
                (op == HOSTFS_OP_OPEN || op == HOSTFS_OP_STAT || op == HOSTFS_OP_READDIR) ? raw_path : "",
                status, (unsigned long long)file_size, mode);
    }
    return status;
}

/* Big-endian 4-register MMIO doorbell handlers */
t_uint64 sparc_hostfs_read(uint32 off, uint32 size)
{
    uint32 reg = off & ~3u;
    uint32 rval = 0;

    pthread_mutex_lock(&hostfs_lock);
    switch (reg) {
    case HOSTFS_REG_MAGIC:
        rval = hfs.attached ? HOSTFS_MAGIC_HF01 : 0u;
        break;
    case HOSTFS_REG_REQ_PA_LO:
        rval = hfs.req_pa_lo;
        break;
    case HOSTFS_REG_REQ_PA_HI:
        rval = hfs.req_pa_hi;
        break;
    case HOSTFS_REG_DOORBELL:
        rval = (uint32)hfs.last_status;
        break;
    default:
        rval = 0u;
        break;
    }
    pthread_mutex_unlock(&hostfs_lock);

    if (size == 4u)
        return (t_uint64)rval;
    if (size == 2u)
        return (t_uint64)((rval >> ((2u - (off & 2u)) * 8u)) & 0xFFFFu);
    if (size == 1u)
        return (t_uint64)((rval >> ((3u - (off & 3u)) * 8u)) & 0xFFu);
    return (t_uint64)rval;
}

void sparc_hostfs_write(uint32 off, uint32 size, t_uint64 val)
{
    uint32 reg = off & ~3u;
    uint32 v32 = (uint32)val;
    t_bool ring = FALSE;
    t_uint64 req_pa = 0;

    (void)size;
    pthread_mutex_lock(&hostfs_lock);
    switch (reg) {
    case HOSTFS_REG_REQ_PA_LO:
        hfs.req_pa_lo = v32;
        break;
    case HOSTFS_REG_REQ_PA_HI:
        hfs.req_pa_hi = v32;
        break;
    case HOSTFS_REG_DOORBELL:
        req_pa = ((t_uint64)hfs.req_pa_hi << 32) | (t_uint64)hfs.req_pa_lo;
        ring = TRUE;
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&hostfs_lock);

    if (ring)
        (void)hfs_exec_req(req_pa);
}

t_bool sparc_hostfs_is_attached(void)
{
    t_bool att;
    pthread_mutex_lock(&hostfs_lock);
    att = hfs.attached;
    pthread_mutex_unlock(&hostfs_lock);
    return att;
}

t_bool sparc_hostfs_is_ro(void)
{
    t_bool ro;
    pthread_mutex_lock(&hostfs_lock);
    ro = hfs.ro;
    pthread_mutex_unlock(&hostfs_lock);
    return ro;
}

t_bool sparc_hostfs_get_root_copy(char *out_buf, size_t out_len, t_bool *out_ro)
{
    t_bool att;
    pthread_mutex_lock(&hostfs_lock);
    att = hfs.attached;
    if (att) {
        if (out_buf != NULL && out_len > 0) {
            size_t n = hfs.root_len;
            if (n >= out_len)
                n = out_len - 1;
            memcpy(out_buf, hfs.root, n);
            out_buf[n] = '\0';
        }
        if (out_ro != NULL)
            *out_ro = hfs.ro;
    }
    pthread_mutex_unlock(&hostfs_lock);
    return att;
}

const char *sparc_hostfs_get_bootfile(void)
{
    static char bootfile_copy[HOSTFS_MAX_PATH];
    pthread_mutex_lock(&hostfs_lock);
    strncpy(bootfile_copy, hfs.bootfile, sizeof(bootfile_copy) - 1u);
    bootfile_copy[sizeof(bootfile_copy) - 1u] = '\0';
    pthread_mutex_unlock(&hostfs_lock);
    return bootfile_copy;
}

t_stat sparc_hostfs_list_dir(const char *rel_path, void (*emit)(const char *line))
{
    char rel[HOSTFS_MAX_PATH];
    char abs_dir[PATH_MAX];
    DIR *dir;
    struct dirent *de;
    int32 rc;

    if (rel_path == NULL)
        rel_path = "";

    pthread_mutex_lock(&hostfs_lock);
    if (!hfs.attached) {
        pthread_mutex_unlock(&hostfs_lock);
        return SCPE_UNATT;
    }
    rc = hfs_sanitize_rel(rel_path, (uint32)strlen(rel_path), rel, sizeof(rel));
    if (rc == HOSTFS_OK)
        rc = hfs_resolve_locked(rel, FALSE, abs_dir, sizeof(abs_dir));
    if (rc != HOSTFS_OK) {
        pthread_mutex_unlock(&hostfs_lock);
        return SCPE_ARG;
    }
    dir = opendir(abs_dir);
    if (dir == NULL) {
        pthread_mutex_unlock(&hostfs_lock);
        return SCPE_OPENERR;
    }
    while ((de = readdir(dir)) != NULL) {
        char entry_path[PATH_MAX];
        char eres[PATH_MAX];
        char line[HOSTFS_MAX_PATH + 64];
        struct stat st;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (snprintf(entry_path, sizeof(entry_path), "%s/%s", abs_dir, de->d_name) >= (int)sizeof(entry_path))
            continue;
        if (realpath(entry_path, eres) == NULL ||
            !hfs_path_within_root(hfs.root, hfs.root_len, eres) ||
            stat(eres, &st) != 0)
            continue;
        if (emit != NULL) {
            if (S_ISDIR(st.st_mode))
                snprintf(line, sizeof(line), "%10s  %s/\n", "<DIR>", de->d_name);
            else
                snprintf(line, sizeof(line), "%10llu  %s\n", (unsigned long long)st.st_size, de->d_name);
            emit(line);
        }
    }
    closedir(dir);
    pthread_mutex_unlock(&hostfs_lock);
    return SCPE_OK;
}

t_stat sparc_hostfs_read_file(const char *rel_path, uint8 **out_buf, size_t *out_len)
{
    char rel[HOSTFS_MAX_PATH];
    char abs_path[PATH_MAX];
    int fd;
    struct stat st;
    uint8 *buf = NULL;
    size_t got = 0, total = 0;
    int32 rc;

    if (rel_path == NULL || out_buf == NULL || out_len == NULL)
        return SCPE_ARG;
    *out_buf = NULL;
    *out_len = 0;

    pthread_mutex_lock(&hostfs_lock);
    if (!hfs.attached) {
        pthread_mutex_unlock(&hostfs_lock);
        return SCPE_UNATT;
    }
    rc = hfs_sanitize_rel(rel_path, (uint32)strlen(rel_path), rel, sizeof(rel));
    if (rc == HOSTFS_OK)
        rc = hfs_resolve_locked(rel, FALSE, abs_path, sizeof(abs_path));
    if (rc != HOSTFS_OK) {
        pthread_mutex_unlock(&hostfs_lock);
        return SCPE_OPENERR;
    }
    fd = open(abs_path, O_RDONLY
#ifdef O_NOFOLLOW
              | O_NOFOLLOW
#endif
              );
    pthread_mutex_unlock(&hostfs_lock);
    if (fd < 0)
        return SCPE_OPENERR;

    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return SCPE_OPENERR;
    }
    total = (size_t)st.st_size;
    buf = (uint8 *)malloc(total > 0 ? total : 1);
    if (buf == NULL) {
        close(fd);
        return SCPE_MEM;
    }
    while (got < total) {
        ssize_t n = read(fd, buf + got, total - got);
        if (n <= 0) {
            free(buf);
            close(fd);
            return SCPE_IOERR;
        }
        got += (size_t)n;
    }
    close(fd);
    *out_buf = buf;
    *out_len = total;
    return SCPE_OK;
}

/* SIMH device handlers */
static t_stat hostfs_attach(UNIT *uptr, CONST char *cptr)
{
    char resolved[PATH_MAX];
    struct stat st;

    if (cptr == NULL || *cptr == '\0')
        return SCPE_ARG;
    if (realpath(cptr, resolved) == NULL)
        return sim_messagef(SCPE_OPENERR, "HOSTFS: cannot resolve '%s': %s\n", cptr, strerror(errno));
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode))
        return sim_messagef(SCPE_OPENERR, "HOSTFS: '%s' is not a directory\n", resolved);

    pthread_mutex_lock(&hostfs_lock);
    hfs_close_all_locked();
    strncpy(hfs.root, resolved, sizeof(hfs.root) - 1);
    hfs.root[sizeof(hfs.root) - 1] = '\0';
    hfs.root_len = strlen(hfs.root);
    hfs.attached = TRUE;
    hfs.ro = ((sim_switches & SWMASK('R')) != 0) || ((uptr->flags & UNIT_HFS_RO) != 0);
    if (hfs.ro)
        uptr->flags |= UNIT_HFS_RO | UNIT_RO;
    else
        uptr->flags &= ~(UNIT_HFS_RO | UNIT_RO);
    hfs.last_status = HOSTFS_OK;
    pthread_mutex_unlock(&hostfs_lock);

    free(uptr->filename);
    uptr->filename = (char *)malloc(strlen(resolved) + 1);
    if (uptr->filename != NULL)
        strcpy(uptr->filename, resolved);
    uptr->flags |= UNIT_ATT;
    if (!sim_quiet)
        sim_printf("HOSTFS: attached %s (%s)\n", resolved, hfs.ro ? "RO" : "RW");
    return SCPE_OK;
}

static t_stat hostfs_detach(UNIT *uptr)
{
    pthread_mutex_lock(&hostfs_lock);
    hfs_close_all_locked();
    hfs.attached = FALSE;
    hfs.root[0] = '\0';
    hfs.root_len = 0;
    hfs.last_status = HOSTFS_OK;
    pthread_mutex_unlock(&hostfs_lock);

    free(uptr->filename);
    uptr->filename = NULL;
    uptr->flags &= ~(UNIT_ATT | UNIT_RO);
    return SCPE_OK;
}

static t_stat hostfs_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    pthread_mutex_lock(&hostfs_lock);
    hfs_close_all_locked();
    for (i = 0; i < HOSTFS_MAX_FDS; i++)
        hfs.fds[i].host_fd = -1;
    hfs.req_pa_lo = 0;
    hfs.req_pa_hi = 0;
    hfs.last_status = HOSTFS_OK;
    pthread_mutex_unlock(&hostfs_lock);
    return SCPE_OK;
}

static t_stat hostfs_boot(int32 unitno, DEVICE *dptr)
{
    (void)unitno;
    (void)dptr;
    if (!sparc_hostfs_is_attached())
        return SCPE_UNATT;
    if (hfs.bootfile[0] == '\0')
        return sim_messagef(SCPE_ARG, "HOSTFS: set BOOTFILE=<file> before BOOT HOSTFS\n");
    return ultra5_prom_boot_host(hfs.bootfile, TRUE);
}

static t_stat hostfs_set_ro(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)cptr;
    (void)desc;
    pthread_mutex_lock(&hostfs_lock);
    hfs.ro = (val != 0);
    if (hfs.ro)
        uptr->flags |= UNIT_HFS_RO | UNIT_RO;
    else
        uptr->flags &= ~(UNIT_HFS_RO | UNIT_RO);
    pthread_mutex_unlock(&hostfs_lock);
    return SCPE_OK;
}

static t_stat hostfs_set_trace(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    pthread_mutex_lock(&hostfs_lock);
    hfs.trace = (val != 0);
    pthread_mutex_unlock(&hostfs_lock);
    return SCPE_OK;
}

static t_stat hostfs_set_bootfile(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    pthread_mutex_lock(&hostfs_lock);
    if (cptr == NULL || *cptr == '\0') {
        hfs.bootfile[0] = '\0';
    } else {
        strncpy(hfs.bootfile, cptr, sizeof(hfs.bootfile) - 1);
        hfs.bootfile[sizeof(hfs.bootfile) - 1] = '\0';
    }
    pthread_mutex_unlock(&hostfs_lock);
    return SCPE_OK;
}

static t_stat hostfs_show_state(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 open_cnt = 0, i;
    (void)uptr;
    (void)val;
    (void)desc;

    pthread_mutex_lock(&hostfs_lock);
    for (i = 0; i < HOSTFS_MAX_FDS; i++) {
        if (hfs.fds[i].in_use)
            open_cnt++;
    }
    fprintf(st, "HOSTFS state:\n");
    fprintf(st, "  attached : %s\n", hfs.attached ? hfs.root : "(detached)");
    fprintf(st, "  mode     : %s\n", hfs.ro ? "RO" : "RW");
    fprintf(st, "  trace    : %s\n", hfs.trace ? "ON" : "OFF");
    fprintf(st, "  mmio_pa  : 0x%llx (MAGIC=0x%08x)\n",
            (unsigned long long)SPARC_HOSTFS_PA,
            hfs.attached ? HOSTFS_MAGIC_HF01 : 0u);
    if (hfs.bootfile[0] != '\0')
        fprintf(st, "  bootfile : %s\n", hfs.bootfile);
    fprintf(st, "  open_fds : %u / %u\n", open_cnt, HOSTFS_MAX_FDS);
    fprintf(st, "  stats    : ops=%llu rd=%llu wr=%llu err=%llu last=%d\n",
            (unsigned long long)hfs.stat_ops,
            (unsigned long long)hfs.stat_reads,
            (unsigned long long)hfs.stat_writes,
            (unsigned long long)hfs.stat_errors,
            hfs.last_status);
    pthread_mutex_unlock(&hostfs_lock);
    return SCPE_OK;
}

static MTAB hostfs_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "RO",       &hostfs_set_ro,       NULL, NULL, "Set HostFS read-only" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "RW",       &hostfs_set_ro,       NULL, NULL, "Set HostFS read-write" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "TRACE",    &hostfs_set_trace,    NULL, NULL, "Enable HostFS trace logging" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOTRACE",  &hostfs_set_trace,    NULL, NULL, "Disable HostFS trace logging" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, NULL, "BOOTFILE", &hostfs_set_bootfile, NULL, NULL, "Set default boot host:<file>" },
    { MTAB_XTD | MTAB_VDV | MTAB_NMO,  0, "STATE", NULL, NULL, &hostfs_show_state, NULL, "Show HostFS state" },
    { 0 }
};

static const char *hostfs_description(DEVICE *dptr)
{
    (void)dptr;
    return "Clean-room firmware HostFS (big-endian MMIO doorbell at 0x1FFF1500000)";
}

DEVICE hostfs_dev = {
    "HOSTFS", &hostfs_unit, NULL, hostfs_mod,
    1, 16, 32, 1, 16, 8,
    NULL, NULL, &hostfs_reset,
    &hostfs_boot, &hostfs_attach, &hostfs_detach, NULL,
    DEV_DISABLE | DEV_DEBUG, 0, hostfs_debug,
    NULL, NULL, NULL, NULL, NULL, &hostfs_description
};
