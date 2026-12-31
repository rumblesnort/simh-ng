/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * mips_hostfs.c: Clean-room endian-aware Tier 1 Firmware HostFS device for
 * SIMH MIPS (big-endian ip22/news5000 and little-endian ds5900/magnum).
 *
 * Clean-Room Sources Cited:
 *   [SIMH-HOSTFS] simh-ng Clean-Room Firmware HOSTFS Specification
 *                 (HOSTFS_FIRMWARE_SPEC.md):
 *                 - §1 Operator UX (ATTACH [-R], SET RO|RW|TRACE|NOTRACE,
 *                   SHOW STATE) and realpath() confinement security invariants
 *                 - §2 4-register target-endian MMIO doorbell and 64-byte
 *                   HOSTFS_REQ descriptor (OPEN/READ/WRITE/CLOSE/STAT/READDIR)
 *                 - Phase 3 atomic SMC invalidation via
 *                   mips_ifetch_invalidate_phys() on every write to guest RAM
 */

#include "mips_hostfs.h"
#include "mips_machines.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) 0
#endif
#define lstat(p, st) stat((p), (st))
static char *mips_hfs_win32_realpath(const char *path, char *out)
{
    char *p;
    struct stat st;
    if (_fullpath(out, path, PATH_MAX) == NULL)
        return NULL;
    for (p = out; *p != '\0'; p++) {
        if (*p == '\\')
            *p = '/';
    }
    if (stat(out, &st) != 0)
        return NULL;
    return out;
}
#define realpath(p, out) mips_hfs_win32_realpath((p), (out))
static ssize_t mips_hfs_win32_pread(int fd, void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nread = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((t_uint64)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((t_uint64)off >> 32) & 0xFFFFFFFFu);
    if (!ReadFile(h, buf, (DWORD)count, &nread, &ov)) {
        if (GetLastError() == ERROR_HANDLE_EOF)
            return 0;
        errno = EIO;
        return -1;
    }
    return (ssize_t)nread;
}
static ssize_t mips_hfs_win32_pwrite(int fd, const void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nwritten = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((t_uint64)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((t_uint64)off >> 32) & 0xFFFFFFFFu);
    if (!WriteFile(h, buf, (DWORD)count, &nwritten, &ov)) {
        errno = EIO;
        return -1;
    }
    return (ssize_t)nwritten;
}
#define pread(fd, buf, len, off)  mips_hfs_win32_pread((fd), (buf), (len), (off))
#define pwrite(fd, buf, len, off) mips_hfs_win32_pwrite((fd), (buf), (len), (off))
#define fsync(fd) _commit((fd))
#else
#ifndef O_BINARY
#define O_BINARY 0
#endif
#endif

typedef struct {
    t_bool in_use;
    int    host_fd;
    t_bool writable;
    char   host_path[PATH_MAX];
} HOSTFS_SLOT;

typedef struct {
    char     name[256];
    t_uint64 size;
    uint32   mode;
} HFS_DIR_ITEM;

typedef struct {
    t_bool        attached;
    t_bool        read_only;
    t_bool        trace;
    MIPS_HOSTFS_OS os_hint;
    char          root[PATH_MAX];
    size_t        root_len;
    uint32        req_pa_lo;
    uint32        req_pa_hi;
    int32         last_status;
    HOSTFS_SLOT   slots[HOSTFS_MAX_FDS];
    uint8         xbuf[HOSTFS_MAX_XFER];
    /* Cached sorted READDIR snapshot to avoid O(N^2) rescans */
    t_bool        dir_cache_valid;
    char          dir_cache_path[PATH_MAX];
    HFS_DIR_ITEM *dir_cache_items;
    uint32        dir_cache_count;
    /* Stats for SHOW HOSTFS STATE */
    t_uint64      req_count;
    t_uint64      bytes_read;
    t_uint64      bytes_written;
} MIPS_HOSTFS_STATE;

static MIPS_HOSTFS_STATE hfs;
#if MIPS_HAS_PTHREAD
static pthread_mutex_t hfs_lock = PTHREAD_MUTEX_INITIALIZER;
#define HFS_LOCK()   pthread_mutex_lock(&hfs_lock)
#define HFS_UNLOCK() pthread_mutex_unlock(&hfs_lock)
#else
#define HFS_LOCK()   do { } while (0)
#define HFS_UNLOCK() do { } while (0)
#endif

static void hfs_dir_cache_clear(void)
{
    free(hfs.dir_cache_items);
    hfs.dir_cache_items = NULL;
    hfs.dir_cache_count = 0;
    hfs.dir_cache_path[0] = '\0';
    hfs.dir_cache_valid = FALSE;
}

t_bool mips_hostfs_get_root_copy(char *buf, size_t sz, t_bool *ro_out)
{
    t_bool ok = FALSE;
    if (!buf || sz == 0u)
        return FALSE;
    HFS_LOCK();
    if (hfs.attached && hfs.root_len > 0u && hfs.root_len < sz) {
        memcpy(buf, hfs.root, hfs.root_len + 1u);
        if (ro_out != NULL)
            *ro_out = hfs.read_only;
        ok = TRUE;
    }
    HFS_UNLOCK();
    return ok;
}

static MIPS_HOSTFS_OS hfs_default_os(void)
{
#if defined(MIPS_MACH_IP22)
    return MIPS_HOSTFS_OS_IRIX;
#elif defined(MIPS_MACH_NEWS5000)
    return MIPS_HOSTFS_OS_NEWSOS;
#elif defined(MIPS_MACH_MAGNUM)
    return MIPS_HOSTFS_OS_WINNT;
#else
    return MIPS_HOSTFS_OS_ULTRIX;
#endif
}

MIPS_HOSTFS_OS mips_hostfs_get_os_hint(void)
{
    MIPS_HOSTFS_OS os;
    HFS_LOCK();
    os = hfs.os_hint;
    HFS_UNLOCK();
    return os;
}

MIPS_HOSTFS_OS mips_hostfs_get_os_effective(void)
{
    MIPS_HOSTFS_OS os = mips_hostfs_get_os_hint();
    return (os == MIPS_HOSTFS_OS_AUTO) ? hfs_default_os() : os;
}

void mips_hostfs_set_os_hint(MIPS_HOSTFS_OS os)
{
    HFS_LOCK();
    hfs.os_hint = os;
    HFS_UNLOCK();
}

const char *mips_hostfs_os_name(MIPS_HOSTFS_OS os)
{
    switch (os) {
    case MIPS_HOSTFS_OS_IRIX:   return "IRIX";
    case MIPS_HOSTFS_OS_ULTRIX: return "ULTRIX";
    case MIPS_HOSTFS_OS_NEWSOS: return "NEWSOS";
    case MIPS_HOSTFS_OS_NETBSD: return "NETBSD";
    case MIPS_HOSTFS_OS_WINNT:  return "WINNT";
    case MIPS_HOSTFS_OS_AUTO:
    default:                    return "AUTO";
    }
}

const char *mips_hostfs_mount_cmd(MIPS_HOSTFS_OS os)
{
    if (os == MIPS_HOSTFS_OS_AUTO)
        os = hfs_default_os();
    switch (os) {
    case MIPS_HOSTFS_OS_IRIX:   return "mount -o vers=2 10.0.2.2:/hostfs /mnt";
    case MIPS_HOSTFS_OS_NETBSD: return "mount -t nfs -o -2,udp 10.0.2.2:/hostfs /mnt";
    case MIPS_HOSTFS_OS_ULTRIX: return "mount -t nfs 10.0.2.2:/hostfs /mnt";
    case MIPS_HOSTFS_OS_NEWSOS: return "mount -t nfs 10.0.2.2:/hostfs /mnt";
    case MIPS_HOSTFS_OS_WINNT:  return "";
    default:                    return "mount -t nfs 10.0.2.2:/hostfs /mnt";
    }
}

static t_bool hfs_streq_nocase(const char *a, const char *b)
{
    unsigned char ca, cb;
    while (*a && *b) {
        ca = (unsigned char)*a++;
        cb = (unsigned char)*b++;
        if (ca >= 'a' && ca <= 'z') ca = (unsigned char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (unsigned char)(cb - 'a' + 'A');
        if (ca != cb)
            return FALSE;
    }
    return (*a == '\0' && *b == '\0');
}

/* =========================================================================
 * Target-endian serialization & bounds-checked guest RAM helpers
 * ========================================================================= */

static uint32 hfs_get32(const uint8 *p)
{
#if defined(MIPS_BIG_ENDIAN)
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
           ((uint32)p[2] << 8)  |  (uint32)p[3];
#else
    return  (uint32)p[0]        | ((uint32)p[1] << 8)  |
           ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
#endif
}

static t_uint64 hfs_get64(const uint8 *p)
{
#if defined(MIPS_BIG_ENDIAN)
    return ((t_uint64)hfs_get32(p) << 32) | (t_uint64)hfs_get32(p + 4);
#else
    return (t_uint64)hfs_get32(p) | ((t_uint64)hfs_get32(p + 4) << 32);
#endif
}

static void hfs_put32(uint8 *p, uint32 v)
{
#if defined(MIPS_BIG_ENDIAN)
    p[0] = (uint8)((v >> 24) & 0xFFu);
    p[1] = (uint8)((v >> 16) & 0xFFu);
    p[2] = (uint8)((v >> 8)  & 0xFFu);
    p[3] = (uint8)(v & 0xFFu);
#else
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8)  & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
#endif
}

static void hfs_put64(uint8 *p, t_uint64 v)
{
#if defined(MIPS_BIG_ENDIAN)
    hfs_put32(p,     (uint32)(v >> 32));
    hfs_put32(p + 4, (uint32)(v & 0xFFFFFFFFULL));
#else
    hfs_put32(p,     (uint32)(v & 0xFFFFFFFFULL));
    hfs_put32(p + 4, (uint32)(v >> 32));
#endif
}

static t_bool guest_ram_read(t_uint64 pa, void *dst, uint32 len)
{
    t_addr ram_size = 0;
    uint8 *ram = mips_ram_ptr(&ram_size);
    t_uint64 ram_base = MIPS_MACH_RAM_BASE;

    if (len == 0)
        return TRUE;
    if (!ram || pa < ram_base)
        return FALSE;
    t_uint64 off = pa - ram_base;
    if (off >= (t_uint64)ram_size || (t_uint64)len > (t_uint64)ram_size - off)
        return FALSE;
    memcpy(dst, ram + (size_t)off, len);
    return TRUE;
}

static t_bool guest_ram_write(t_uint64 pa, const void *src, uint32 len)
{
    t_addr ram_size = 0;
    uint8 *ram = mips_ram_ptr(&ram_size);
    t_uint64 ram_base = MIPS_MACH_RAM_BASE;

    if (len == 0)
        return TRUE;
    if (!ram || pa < ram_base)
        return FALSE;
    t_uint64 off = pa - ram_base;
    if (off >= (t_uint64)ram_size || (t_uint64)len > (t_uint64)ram_size - off)
        return FALSE;
    memcpy(ram + (size_t)off, src, len);
    /* Mandatory Phase 3 SMC invalidation before returning from doorbell */
    mips_ifetch_invalidate_phys(pa, (t_uint64)len);
    return TRUE;
}

/* =========================================================================
 * Security: path validation & realpath() root confinement [SIMH-HOSTFS] §1
 * ========================================================================= */

static int32 errno_to_hostfs(int e)
{
    switch (e) {
    case ENOENT:       return HOSTFS_ENOENT;
    case EACCES:
    case EPERM:        return HOSTFS_EACCES;
    case EEXIST:       return HOSTFS_EEXIST;
    case ENOTDIR:      return HOSTFS_ENOTDIR;
    case EISDIR:       return HOSTFS_EISDIR;
    case EROFS:        return HOSTFS_EROFS;
    case EMFILE:
    case ENFILE:       return HOSTFS_EMFILE;
    case ENAMETOOLONG: return HOSTFS_ENAMETOOLONG;
    case EINVAL:       return HOSTFS_EINVAL;
    default:           return HOSTFS_EIO;
    }
}

static t_bool path_is_within_root(const char *resolved)
{
    if (!resolved || !hfs.attached || hfs.root_len == 0)
        return FALSE;
    if (strcmp(resolved, hfs.root) == 0)
        return TRUE;
    if (hfs.root_len == 1 && hfs.root[0] == '/')
        return (resolved[0] == '/');
    return (strncmp(resolved, hfs.root, hfs.root_len) == 0 &&
            resolved[hfs.root_len] == '/');
}

/* Read guest relative path string, rejecting embedded NULs and '..' traversal */
static int32 read_guest_relpath(t_uint64 path_pa, uint32 path_len,
                                char *out_rel, size_t out_sz)
{
    uint8 raw[HOSTFS_MAX_RELPATH + 1u];
    uint32 i, len = 0;

    if (out_sz < 2u)
        return HOSTFS_EINVAL;
    if (path_pa == 0) {
        out_rel[0] = '\0';
        return HOSTFS_OK;
    }

    if (path_len > HOSTFS_MAX_RELPATH)
        return HOSTFS_ENAMETOOLONG;

    if (path_len > 0) {
        if (!guest_ram_read(path_pa, raw, path_len))
            return HOSTFS_EFAULT;
        for (i = 0; i < path_len; i++) {
            if (raw[i] == 0)
                return HOSTFS_EINVAL; /* Reject embedded NUL byte */
        }
        len = path_len;
        raw[len] = 0;
    } else {
        /* NUL-terminated path up to HOSTFS_MAX_RELPATH bytes */
        t_bool found_nul = FALSE;
        for (i = 0; i <= HOSTFS_MAX_RELPATH; i++) {
            uint8 b = 0;
            if (!guest_ram_read(path_pa + i, &b, 1u))
                return HOSTFS_EFAULT;
            raw[i] = b;
            if (b == 0) {
                len = i;
                found_nul = TRUE;
                break;
            }
        }
        if (!found_nul)
            return HOSTFS_ENAMETOOLONG;
    }

    /* Normalize separators and reject '..' components or backslash tricks */
    for (i = 0; i < len; i++) {
        if (raw[i] == '\\')
            raw[i] = '/';
    }

    /* Inspect every slash-delimited component for '..' */
    {
        const char *p = (const char *)raw;
        while (*p) {
            const char *seg;
            size_t seglen;
            while (*p == '/')
                p++;
            if (!*p)
                break;
            seg = p;
            while (*p && *p != '/')
                p++;
            seglen = (size_t)(p - seg);
            if (seglen == 2u && seg[0] == '.' && seg[1] == '.')
                return HOSTFS_EACCES;
        }
    }

    /* Strip leading '/' and '.'-only paths */
    {
        const char *src = (const char *)raw;
        while (*src == '/')
            src++;
        if (strcmp(src, ".") == 0)
            src = "";
        if (strlen(src) >= out_sz)
            return HOSTFS_ENAMETOOLONG;
        strcpy(out_rel, src);
    }
    return HOSTFS_OK;
}

static t_bool hfs_path_join(char *dst, size_t dst_sz, const char *a, const char *b)
{
    size_t la = strlen(a);
    size_t lb = strlen(b);
    t_bool sep = (la > 0 && a[la - 1] != '/' && lb > 0 && b[0] != '/');
    size_t total = la + (sep ? 1u : 0u) + lb;
    if (total + 1u > dst_sz)
        return FALSE;
    memcpy(dst, a, la);
    if (sep)
        dst[la++] = '/';
    memcpy(dst + la, b, lb);
    dst[la + lb] = '\0';
    return TRUE;
}

/* Resolve an existing host path inside root via realpath() */
static int32 resolve_existing_path(const char *rel, char *out_host, size_t out_sz)
{
    char cand[PATH_MAX];
    char resolved[PATH_MAX];

    if (!hfs.attached)
        return HOSTFS_ENODEV;
    if (rel[0] == '\0') {
        if (strlen(hfs.root) >= out_sz)
            return HOSTFS_ENAMETOOLONG;
        strcpy(out_host, hfs.root);
        return HOSTFS_OK;
    }
    if (!hfs_path_join(cand, sizeof(cand), hfs.root, rel))
        return HOSTFS_ENAMETOOLONG;

    if (!realpath(cand, resolved))
        return errno_to_hostfs(errno);
    if (!path_is_within_root(resolved))
        return HOSTFS_EACCES;
    if (strlen(resolved) >= out_sz)
        return HOSTFS_ENAMETOOLONG;
    strcpy(out_host, resolved);
    return HOSTFS_OK;
}

/* Resolve a path for O_CREAT (validates parent directory via realpath()) */
static int32 resolve_create_path(const char *rel, char *out_host, size_t out_sz)
{
    char cand_parent[PATH_MAX];
    char real_parent[PATH_MAX];
    char cand_full[PATH_MAX];
    const char *slash;
    const char *base;
    struct stat lst;

    if (!hfs.attached)
        return HOSTFS_ENODEV;
    if (rel[0] == '\0')
        return HOSTFS_EISDIR;

    slash = strrchr(rel, '/');
    if (slash) {
        size_t plen = (size_t)(slash - rel);
        base = slash + 1;
        if (hfs.root_len + 1u + plen >= sizeof(cand_parent))
            return HOSTFS_ENAMETOOLONG;
        memcpy(cand_parent, hfs.root, hfs.root_len);
        cand_parent[hfs.root_len] = '/';
        memcpy(cand_parent + hfs.root_len + 1u, rel, plen);
        cand_parent[hfs.root_len + 1u + plen] = '\0';
    } else {
        base = rel;
        strcpy(cand_parent, hfs.root);
    }

    /* Forbid empty, '.', '..', or '/' in basename */
    if (!base[0] || strcmp(base, ".") == 0 || strcmp(base, "..") == 0 ||
        strchr(base, '/') != NULL)
        return HOSTFS_EINVAL;

    if (!realpath(cand_parent, real_parent))
        return errno_to_hostfs(errno);
    if (!path_is_within_root(real_parent))
        return HOSTFS_EACCES;

    if (!hfs_path_join(cand_full, sizeof(cand_full), real_parent, base))
        return HOSTFS_ENAMETOOLONG;

    /* If target already exists (or is a symlink), verify target confinement too */
    if (lstat(cand_full, &lst) == 0) {
        char real_target[PATH_MAX];
        if (S_ISLNK(lst.st_mode)) {
            if (!realpath(cand_full, real_target) || !path_is_within_root(real_target))
                return HOSTFS_EACCES;
            if (strlen(real_target) >= out_sz)
                return HOSTFS_ENAMETOOLONG;
            strcpy(out_host, real_target);
            return HOSTFS_OK;
        }
    }

    if (strlen(cand_full) >= out_sz)
        return HOSTFS_ENAMETOOLONG;
    strcpy(out_host, cand_full);
    return HOSTFS_OK;
}

static void close_all_slots(void)
{
    uint32 i;
    for (i = 0; i < HOSTFS_MAX_FDS; i++) {
        if (hfs.slots[i].in_use) {
            if (hfs.slots[i].host_fd >= 0)
                close(hfs.slots[i].host_fd);
            hfs.slots[i].in_use = FALSE;
            hfs.slots[i].host_fd = -1;
            hfs.slots[i].writable = FALSE;
            hfs.slots[i].host_path[0] = '\0';
        }
    }
}

/* =========================================================================
 * Request Execution [SIMH-HOSTFS] §2
 * ========================================================================= */

static int cmp_dir_item(const void *a, const void *b)
{
    const HFS_DIR_ITEM *da = (const HFS_DIR_ITEM *)a;
    const HFS_DIR_ITEM *db = (const HFS_DIR_ITEM *)b;
    return strcmp(da->name, db->name);
}

static void hostfs_exec_request(void)
{
    uint8 raw[HOSTFS_REQ_SIZE];
    t_uint64 req_pa = ((t_uint64)hfs.req_pa_hi << 32) | (t_uint64)hfs.req_pa_lo;
    uint32 op, flags, buf_len, path_len;
    int32  fd, status = HOSTFS_OK;
    t_uint64 offset, buf_pa, path_pa;
    t_uint64 out_size = 0;
    uint32 out_mode = 0;

    hfs.req_count++;

    if (!hfs.attached) {
        hfs.last_status = HOSTFS_ENODEV;
        return;
    }

    if (!guest_ram_read(req_pa, raw, HOSTFS_REQ_SIZE)) {
        hfs.last_status = HOSTFS_EFAULT;
        return;
    }

    op       = hfs_get32(raw + 0x00);
    flags    = hfs_get32(raw + 0x04);
    fd       = (int32)hfs_get32(raw + 0x08);
    offset   = hfs_get64(raw + 0x10);
    buf_pa   = hfs_get64(raw + 0x18);
    buf_len  = hfs_get32(raw + 0x20);
    path_len = hfs_get32(raw + 0x24);
    path_pa  = hfs_get64(raw + 0x28);

    switch (op) {
    case HOSTFS_OP_OPEN: {
        char rel[HOSTFS_MAX_RELPATH + 1u];
        char host_path[PATH_MAX];
        uint32 acc = flags & HOSTFS_O_ACCMODE;
        t_bool fd_writable = (acc == HOSTFS_O_WRONLY || acc == HOSTFS_O_RDWR);
        t_bool want_write = (fd_writable ||
                             (flags & (HOSTFS_O_CREAT | HOSTFS_O_TRUNC)) != 0);
        int oflags = 0;
        int host_fd;
        uint32 slot;
        struct stat st;

        if (want_write && hfs.read_only) {
            status = HOSTFS_EROFS;
            break;
        }
        status = read_guest_relpath(path_pa, path_len, rel, sizeof(rel));
        if (status != HOSTFS_OK)
            break;

        if (flags & HOSTFS_O_CREAT)
            status = resolve_create_path(rel, host_path, sizeof(host_path));
        else
            status = resolve_existing_path(rel, host_path, sizeof(host_path));
        if (status != HOSTFS_OK)
            break;

        for (slot = 0; slot < HOSTFS_MAX_FDS; slot++) {
            if (!hfs.slots[slot].in_use)
                break;
        }
        if (slot >= HOSTFS_MAX_FDS) {
            status = HOSTFS_EMFILE;
            break;
        }

        if (acc == HOSTFS_O_WRONLY)
            oflags = O_WRONLY;
        else if (acc == HOSTFS_O_RDWR)
            oflags = O_RDWR;
        else
            oflags = O_RDONLY;
        if (flags & HOSTFS_O_CREAT)
            oflags |= O_CREAT;
        if (flags & HOSTFS_O_TRUNC)
            oflags |= O_TRUNC;
        oflags |= O_NOFOLLOW | O_NONBLOCK | O_BINARY;

        host_fd = open(host_path, oflags, 0644);
        if (host_fd < 0) {
            status = errno_to_hostfs(errno);
            break;
        }
        if (fstat(host_fd, &st) != 0) {
            int e = errno;
            close(host_fd);
            status = errno_to_hostfs(e);
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            close(host_fd);
            status = HOSTFS_EISDIR;
            break;
        }
        if (!S_ISREG(st.st_mode)) {
            close(host_fd);
            status = HOSTFS_EACCES;
            break;
        }

        hfs.slots[slot].in_use = TRUE;
        hfs.slots[slot].host_fd = host_fd;
        hfs.slots[slot].writable = fd_writable;
        strcpy(hfs.slots[slot].host_path, host_path);

        fd = (int32)slot;
        out_size = (t_uint64)st.st_size;
        out_mode = HOSTFS_MODE_FILE;
        status = (int32)slot;
        if (hfs.trace)
            fprintf(stderr, "HOSTFS: OPEN '%s' flags=0x%x -> fd=%d size=%llu\n",
                    rel, flags, fd, (unsigned long long)out_size);
        break;
    }

    case HOSTFS_OP_READ: {
        ssize_t n;
        uint32 req_len = buf_len;

        if (fd < 0 || (uint32)fd >= HOSTFS_MAX_FDS || !hfs.slots[fd].in_use) {
            status = HOSTFS_EBADF;
            break;
        }
        if (req_len > HOSTFS_MAX_XFER)
            req_len = HOSTFS_MAX_XFER;
        if (req_len == 0) {
            status = 0;
            break;
        }
        n = pread(hfs.slots[fd].host_fd, hfs.xbuf, req_len, (off_t)offset);
        if (n < 0) {
            status = errno_to_hostfs(errno);
            break;
        }
        if (n > 0) {
            if (!guest_ram_write(buf_pa, hfs.xbuf, (uint32)n)) {
                status = HOSTFS_EFAULT;
                break;
            }
            hfs.bytes_read += (t_uint64)n;
        }
        status = (int32)n;
        if (hfs.trace)
            fprintf(stderr, "HOSTFS: READ fd=%d off=%llu len=%u -> %d\n",
                    fd, (unsigned long long)offset, req_len, status);
        break;
    }

    case HOSTFS_OP_WRITE: {
        ssize_t n;
        uint32 req_len = buf_len;

        if (hfs.read_only) {
            status = HOSTFS_EROFS;
            break;
        }
        if (fd < 0 || (uint32)fd >= HOSTFS_MAX_FDS || !hfs.slots[fd].in_use) {
            status = HOSTFS_EBADF;
            break;
        }
        if (!hfs.slots[fd].writable) {
            status = HOSTFS_EACCES;
            break;
        }
        if (req_len > HOSTFS_MAX_XFER)
            req_len = HOSTFS_MAX_XFER;
        if (req_len == 0) {
            status = 0;
            break;
        }
        if (!guest_ram_read(buf_pa, hfs.xbuf, req_len)) {
            status = HOSTFS_EFAULT;
            break;
        }
        n = pwrite(hfs.slots[fd].host_fd, hfs.xbuf, req_len, (off_t)offset);
        if (n < 0) {
            status = errno_to_hostfs(errno);
            break;
        }
        hfs.bytes_written += (t_uint64)n;
        status = (int32)n;
        if (hfs.trace)
            fprintf(stderr, "HOSTFS: WRITE fd=%d off=%llu len=%u -> %d\n",
                    fd, (unsigned long long)offset, req_len, status);
        break;
    }

    case HOSTFS_OP_CLOSE:
        if (fd < 0 || (uint32)fd >= HOSTFS_MAX_FDS || !hfs.slots[fd].in_use) {
            status = HOSTFS_EBADF;
            break;
        }
        close(hfs.slots[fd].host_fd);
        hfs.slots[fd].in_use = FALSE;
        hfs.slots[fd].host_fd = -1;
        hfs.slots[fd].writable = FALSE;
        hfs.slots[fd].host_path[0] = '\0';
        status = HOSTFS_OK;
        if (hfs.trace)
            fprintf(stderr, "HOSTFS: CLOSE fd=%d -> 0\n", fd);
        break;

    case HOSTFS_OP_STAT: {
        char rel[HOSTFS_MAX_RELPATH + 1u];
        char host_path[PATH_MAX];
        struct stat st;

        status = read_guest_relpath(path_pa, path_len, rel, sizeof(rel));
        if (status != HOSTFS_OK)
            break;
        status = resolve_existing_path(rel, host_path, sizeof(host_path));
        if (status != HOSTFS_OK)
            break;
        if (stat(host_path, &st) != 0) {
            status = errno_to_hostfs(errno);
            break;
        }
        out_size = S_ISDIR(st.st_mode) ? 0ULL : (t_uint64)st.st_size;
        out_mode = S_ISDIR(st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;
        status = HOSTFS_OK;
        if (hfs.trace)
            fprintf(stderr, "HOSTFS: STAT '%s' -> mode=%u size=%llu\n",
                    rel, out_mode, (unsigned long long)out_size);
        break;
    }

    case HOSTFS_OP_READDIR: {
        char rel[HOSTFS_MAX_RELPATH + 1u];
        char host_path[PATH_MAX];

        status = read_guest_relpath(path_pa, path_len, rel, sizeof(rel));
        if (status != HOSTFS_OK)
            break;
        status = resolve_existing_path(rel, host_path, sizeof(host_path));
        if (status != HOSTFS_OK)
            break;

        /* Refresh sorted snapshot on index 0 or directory change */
        if (offset == 0 || !hfs.dir_cache_valid ||
            strcmp(hfs.dir_cache_path, host_path) != 0) {
            DIR *dp;
            struct dirent *de;
            HFS_DIR_ITEM *items = NULL;
            uint32 count = 0, cap = 0;

            hfs_dir_cache_clear();
            dp = opendir(host_path);
            if (!dp) {
                status = errno_to_hostfs(errno);
                break;
            }
            while ((de = readdir(dp)) != NULL) {
                char child[PATH_MAX];
                char child_real[PATH_MAX];
                struct stat st;
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                    continue;
                if (!hfs_path_join(child, sizeof(child), host_path, de->d_name))
                    continue;
                /* Hide broken/escaping symlinks from directory listing */
                if (!realpath(child, child_real) || !path_is_within_root(child_real))
                    continue;
                if (stat(child_real, &st) != 0)
                    continue;
                if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
                    continue;
                if (count == cap) {
                    uint32 ncap = cap ? cap * 2u : 32u;
                    HFS_DIR_ITEM *ni = (HFS_DIR_ITEM *)realloc(items, ncap * sizeof(HFS_DIR_ITEM));
                    if (!ni) {
                        status = HOSTFS_EIO;
                        break;
                    }
                    items = ni;
                    cap = ncap;
                }
                strncpy(items[count].name, de->d_name, sizeof(items[count].name) - 1u);
                items[count].name[sizeof(items[count].name) - 1u] = '\0';
                items[count].size = S_ISDIR(st.st_mode) ? 0ULL : (t_uint64)st.st_size;
                items[count].mode = S_ISDIR(st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;
                count++;
            }
            closedir(dp);

            if (status == HOSTFS_OK) {
                if (count > 1u)
                    qsort(items, count, sizeof(HFS_DIR_ITEM), cmp_dir_item);
                strncpy(hfs.dir_cache_path, host_path, sizeof(hfs.dir_cache_path) - 1u);
                hfs.dir_cache_path[sizeof(hfs.dir_cache_path) - 1u] = '\0';
                hfs.dir_cache_items = items;
                hfs.dir_cache_count = count;
                hfs.dir_cache_valid = TRUE;
            } else {
                free(items);
            }
        }

        if (status == HOSTFS_OK) {
            if (offset >= (t_uint64)hfs.dir_cache_count) {
                status = 0; /* End of directory */
                hfs_dir_cache_clear();
            } else {
                const HFS_DIR_ITEM *it = &hfs.dir_cache_items[(size_t)offset];
                size_t nlen = strlen(it->name);
                if (buf_len == 0) {
                    status = HOSTFS_EINVAL;
                } else {
                    char out_name[256];
                    if (nlen >= buf_len)
                        nlen = buf_len - 1u;
                    if (nlen >= sizeof(out_name))
                        nlen = sizeof(out_name) - 1u;
                    memcpy(out_name, it->name, nlen);
                    out_name[nlen] = '\0';
                    if (!guest_ram_write(buf_pa, out_name, (uint32)(nlen + 1u))) {
                        status = HOSTFS_EFAULT;
                    } else {
                        out_size = it->size;
                        out_mode = it->mode;
                        status = (int32)nlen;
                    }
                }
            }
        }
        if (hfs.trace)
            fprintf(stderr, "HOSTFS: READDIR '%s' idx=%llu -> %d\n",
                    rel, (unsigned long long)offset, status);
        break;
    }

    default:
        status = HOSTFS_EINVAL;
        break;
    }

    /* Write back result fields into HOSTFS_REQ (with SMC invalidation) */
    hfs_put32(raw + 0x08, (uint32)fd);
    hfs_put32(raw + 0x0C, (uint32)status);
    hfs_put64(raw + 0x30, out_size);
    hfs_put32(raw + 0x38, out_mode);
    if (!guest_ram_write(req_pa, raw, HOSTFS_REQ_SIZE))
        status = HOSTFS_EFAULT;

    hfs.last_status = status;
}

/* =========================================================================
 * MMIO Doorbell Handlers [SIMH-HOSTFS] §2
 * ========================================================================= */

uint32 mips_hostfs_read(uint32 off)
{
    switch (off & 0x0Cu) {
    case HOSTFS_REG_MAGIC:
        return hfs.attached ? HOSTFS_MAGIC_VAL : 0u;
    case HOSTFS_REG_REQ_PA_LO:
        return hfs.req_pa_lo;
    case HOSTFS_REG_REQ_PA_HI:
        return hfs.req_pa_hi;
    case HOSTFS_REG_DOORBELL:
        return (uint32)hfs.last_status;
    default:
        return 0u;
    }
}

void mips_hostfs_write(uint32 off, uint32 val)
{
    switch (off & 0x0Cu) {
    case HOSTFS_REG_REQ_PA_LO:
        hfs.req_pa_lo = val;
        break;
    case HOSTFS_REG_REQ_PA_HI:
        hfs.req_pa_hi = val;
        break;
    case HOSTFS_REG_DOORBELL:
        hostfs_exec_request();
        break;
    default:
        break;
    }
}

/* =========================================================================
 * SIMH Device Interface [SIMH-HOSTFS] §1
 * ========================================================================= */

static t_stat hostfs_attach(UNIT *uptr, CONST char *cptr)
{
    struct stat st;
    char resolved[PATH_MAX];

    if (!cptr || !*cptr)
        return SCPE_2FARG;
    if (stat(cptr, &st) != 0 || !S_ISDIR(st.st_mode)) {
        sim_printf("HOSTFS: '%s' is not an existing directory\n", cptr);
        return SCPE_OPENERR;
    }
    if (!realpath(cptr, resolved)) {
        sim_printf("HOSTFS: realpath('%s') failed\n", cptr);
        return SCPE_OPENERR;
    }

    size_t rlen;
    HFS_LOCK();
    close_all_slots();
    hfs_dir_cache_clear();
    strcpy(hfs.root, resolved);
    hfs.root_len = strlen(hfs.root);
    rlen = hfs.root_len;
    hfs.attached = TRUE;
    hfs.read_only = (sim_switches & SWMASK('R')) ? TRUE : FALSE;
    hfs.last_status = HOSTFS_OK;
    HFS_UNLOCK();

    free(uptr->filename);
    uptr->filename = (char *)calloc(rlen + 1u, 1u);
    if (uptr->filename)
        strcpy(uptr->filename, resolved);
    uptr->flags |= UNIT_ATT;
    if (sim_switches & SWMASK('R'))
        uptr->flags |= UNIT_RO;
    else
        uptr->flags &= ~UNIT_RO;
    return SCPE_OK;
}

static t_stat hostfs_detach(UNIT *uptr)
{
    HFS_LOCK();
    close_all_slots();
    hfs_dir_cache_clear();
    hfs.attached = FALSE;
    hfs.root[0] = '\0';
    hfs.root_len = 0;
    hfs.last_status = HOSTFS_OK;
    HFS_UNLOCK();
    free(uptr->filename);
    uptr->filename = NULL;
    uptr->flags &= ~(UNIT_ATT | UNIT_RO);
    return SCPE_OK;
}

static t_stat hostfs_reset(DEVICE *dptr)
{
    (void)dptr;
    HFS_LOCK();
    close_all_slots();
    hfs_dir_cache_clear();
    hfs.req_pa_lo = 0;
    hfs.req_pa_hi = 0;
    hfs.last_status = HOSTFS_OK;
    HFS_UNLOCK();
    return SCPE_OK;
}

static t_stat hostfs_set_ro(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)cptr;
    (void)desc;
    HFS_LOCK();
    hfs.read_only = (val != 0);
    HFS_UNLOCK();
    if (val != 0)
        uptr->flags |= UNIT_RO;
    else
        uptr->flags &= ~UNIT_RO;
    return SCPE_OK;
}

static t_stat hostfs_set_trace(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    hfs.trace = (val != 0);
    return SCPE_OK;
}

static t_stat hostfs_set_os(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    MIPS_HOSTFS_OS os;
    (void)uptr;
    (void)val;
    (void)desc;

    if (!cptr || !*cptr)
        return SCPE_ARG;
    if (hfs_streq_nocase(cptr, "AUTO"))        os = MIPS_HOSTFS_OS_AUTO;
    else if (hfs_streq_nocase(cptr, "IRIX"))   os = MIPS_HOSTFS_OS_IRIX;
    else if (hfs_streq_nocase(cptr, "ULTRIX")) os = MIPS_HOSTFS_OS_ULTRIX;
    else if (hfs_streq_nocase(cptr, "NEWSOS")) os = MIPS_HOSTFS_OS_NEWSOS;
    else if (hfs_streq_nocase(cptr, "NETBSD")) os = MIPS_HOSTFS_OS_NETBSD;
    else if (hfs_streq_nocase(cptr, "WINNT"))  os = MIPS_HOSTFS_OS_WINNT;
    else return SCPE_ARG;

    mips_hostfs_set_os_hint(os);
    return SCPE_OK;
}

static t_stat hostfs_show_os(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    MIPS_HOSTFS_OS hint = mips_hostfs_get_os_hint();
    MIPS_HOSTFS_OS eff  = (hint == MIPS_HOSTFS_OS_AUTO) ? hfs_default_os() : hint;
    (void)uptr;
    (void)val;
    (void)desc;

    if (hint == MIPS_HOSTFS_OS_AUTO)
        fprintf(st, "os=AUTO(%s)", mips_hostfs_os_name(eff));
    else
        fprintf(st, "os=%s", mips_hostfs_os_name(hint));
    return SCPE_OK;
}

static t_stat hostfs_show_state(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 i, open_cnt = 0;
    MIPS_HOSTFS_OS hint = mips_hostfs_get_os_hint();
    MIPS_HOSTFS_OS eff  = (hint == MIPS_HOSTFS_OS_AUTO) ? hfs_default_os() : hint;
    (void)uptr;
    (void)val;
    (void)desc;

    for (i = 0; i < HOSTFS_MAX_FDS; i++) {
        if (hfs.slots[i].in_use)
            open_cnt++;
    }
    fprintf(st, "HOSTFS: %s root='%s' mode=%s endian=%s open=%u reqs=%llu rd=%lluB wr=%lluB os=%s",
            hfs.attached ? "attached" : "detached",
            hfs.attached ? hfs.root : "",
            hfs.read_only ? "RO" : "RW",
#if defined(MIPS_BIG_ENDIAN)
            "BE",
#else
            "LE",
#endif
            open_cnt,
            (unsigned long long)hfs.req_count,
            (unsigned long long)hfs.bytes_read,
            (unsigned long long)hfs.bytes_written,
            mips_hostfs_os_name(hint));
    if (hint == MIPS_HOSTFS_OS_AUTO)
        fprintf(st, "(%s)", mips_hostfs_os_name(eff));
    fprintf(st, "\n");
    return SCPE_OK;
}

static const char *hostfs_desc(DEVICE *dptr)
{
    (void)dptr;
    return "Clean-Room Paravirtual Firmware Host Filesystem (HOSTFS)";
}

static UNIT hostfs_unit = {
    UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE, 0)
};

static MTAB hostfs_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "RO",      &hostfs_set_ro,    NULL, NULL, "Set read-only mode" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "RW",      &hostfs_set_ro,    NULL, NULL, "Set read-write mode" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "TRACE",   &hostfs_set_trace, NULL, NULL, "Enable stderr trace" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOTRACE", &hostfs_set_trace, NULL, NULL, "Disable stderr trace" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "OS", "OS", &hostfs_set_os, &hostfs_show_os, NULL, "Set guest OS mount hint (AUTO|IRIX|ULTRIX|NEWSOS|NETBSD|WINNT)" },
    { MTAB_XTD | MTAB_VDV, 0, "STATE", NULL,   NULL, &hostfs_show_state, NULL, "Show HostFS state" },
    { 0 }
};

DEVICE hostfs_dev = {
    "HOSTFS", &hostfs_unit, NULL, hostfs_mod,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &hostfs_reset,
    NULL, &hostfs_attach, &hostfs_detach,
    NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL,
    &hostfs_desc
};
