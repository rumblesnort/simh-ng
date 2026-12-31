/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_hostfs.c: Shared clean-room firmware HOSTFS MMIO doorbell device
 *
 * Implements the 4-register little-endian doorbell and 64-byte HOSTFS_REQ
 * protocol defined in HOSTFS_FIRMWARE_SPEC.md §2.
 *
 * Security invariants:
 *  - Attached root directory is canonicalized once via realpath().
 *  - Guest relative paths are checked for NUL bytes, leading '/', backslashes,
 *    and ".." traversal components; symlinks are verified via realpath() to
 *    stay strictly within the canonicalized root.
 *  - Read-only mode (-R / SET HOSTFS RO) rejects all mutating OPEN/WRITE ops
 *    with HOSTFS_EROFS (-30).
 *
 * Concurrency / SMC invariants:
 *  - Every write to guest RAM (READ, READDIR, HOSTFS_REQ writeback) invokes
 *    alpha_jit_invalidate_phys() before returning from the doorbell write.
 *  - Executes under normal MMIO lock ordering (alpha_io_lock when SMP); never
 *    acquires or holds a device lock across JIT compile or vCPU wait.
 */

#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1
#endif

#include "alpha_hostfs.h"
#include <ctype.h>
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

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) 0
#endif
#define lstat(p, st) stat ((p), (st))
static char *hostfs_win32_realpath (const char *path, char *out)
{
char *p;
if (_fullpath (out, path, PATH_MAX) == NULL)
    return NULL;
for (p = out; *p != '\0'; p++) {
    if (*p == '\\')
        *p = '/';
    }
if (stat (out, &(struct stat){0}) != 0)
    return NULL;
return out;
}
#define realpath(p, out) hostfs_win32_realpath ((p), (out))
static ssize_t hostfs_win32_pread (int fd, void *buf, size_t count, off_t off)
{
HANDLE h = (HANDLE) _get_osfhandle (fd);
OVERLAPPED ov;
DWORD nread = 0;
if (h == INVALID_HANDLE_VALUE) {
    errno = EBADF;
    return -1;
    }
memset (&ov, 0, sizeof (ov));
ov.Offset = (DWORD) ((uint64_t) off & 0xFFFFFFFFu);
ov.OffsetHigh = (DWORD) (((uint64_t) off >> 32) & 0xFFFFFFFFu);
if (!ReadFile (h, buf, (DWORD) count, &nread, &ov)) {
    DWORD err = GetLastError ();
    if (err == ERROR_HANDLE_EOF)
        return 0;
    errno = EIO;
    return -1;
    }
return (ssize_t) nread;
}
static ssize_t hostfs_win32_pwrite (int fd, const void *buf, size_t count, off_t off)
{
HANDLE h = (HANDLE) _get_osfhandle (fd);
OVERLAPPED ov;
DWORD nwritten = 0;
if (h == INVALID_HANDLE_VALUE) {
    errno = EBADF;
    return -1;
    }
memset (&ov, 0, sizeof (ov));
ov.Offset = (DWORD) ((uint64_t) off & 0xFFFFFFFFu);
ov.OffsetHigh = (DWORD) (((uint64_t) off >> 32) & 0xFFFFFFFFu);
if (!WriteFile (h, buf, (DWORD) count, &nwritten, &ov)) {
    errno = EIO;
    return -1;
    }
return (ssize_t) nwritten;
}
#define pread(fd, buf, len, off) hostfs_win32_pread ((fd), (buf), (len), (off))
#define pwrite(fd, buf, len, off) hostfs_win32_pwrite ((fd), (buf), (len), (off))
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
    int    host_fd;
    t_bool open;
    t_bool writable;
} HOSTFS_SLOT;

typedef struct {
    char     *name;
    t_uint64  file_size;
    uint32    mode;
} HOSTFS_DIR_ENT;

static pthread_mutex_t hostfs_root_lock = PTHREAD_MUTEX_INITIALIZER;
static t_bool      hostfs_attached = FALSE;
static t_bool      hostfs_ro = FALSE;
static t_bool      hostfs_trace = FALSE;
static AlphaHostfsOS hostfs_os = ALPHA_HOSTFS_OS_AUTO;
static char        hostfs_root[PATH_MAX];
static size_t      hostfs_root_len = 0u;
static uint32      hostfs_req_pa_lo = 0u;
static uint32      hostfs_req_pa_hi = 0u;
static int32       hostfs_last_status = HOSTFS_OK;
static HOSTFS_SLOT hostfs_fds[ALPHA_HOSTFS_MAX_FDS];
static uint8       hostfs_xfer_buf[ALPHA_HOSTFS_MAX_XFER];
static HOSTFS_DIR_ENT *hostfs_rd_ents = NULL;
static size_t      hostfs_rd_count = 0u;
static char        hostfs_rd_path[PATH_MAX];
static t_bool      hostfs_rd_valid = FALSE;
static uint32      hostfs_rd_gen = 1u;
static uint32      hostfs_rd_cached_gen = 0u;

static void hostfs_readdir_cache_clear (void)
{
size_t i;
if (hostfs_rd_ents != NULL) {
    for (i = 0u; i < hostfs_rd_count; i++)
        free (hostfs_rd_ents[i].name);
    free (hostfs_rd_ents);
    hostfs_rd_ents = NULL;
    }
hostfs_rd_count = 0u;
hostfs_rd_path[0] = '\0';
hostfs_rd_valid = FALSE;
hostfs_rd_gen++;
}

static int hostfs_dir_ent_cmp (const void *a, const void *b)
{
const HOSTFS_DIR_ENT *ea = (const HOSTFS_DIR_ENT *) a;
const HOSTFS_DIR_ENT *eb = (const HOSTFS_DIR_ENT *) b;
return strcmp (ea->name, eb->name);
}

static const char *hostfs_os_names[] = {
    "AUTO", "TRU64", "VMS", "NETBSD", "OPENBSD", "FREEBSD", "LINUX", "WINNT"
};

static t_bool hostfs_str_eq_ci (const char *a, const char *b)
{
while (*a && *b) {
    if (toupper ((unsigned char) *a) != toupper ((unsigned char) *b))
        return FALSE;
    a++;
    b++;
    }
return (*a == '\0' && *b == '\0');
}

AlphaHostfsOS alpha_hostfs_get_os (void)
{
AlphaHostfsOS os;
pthread_mutex_lock (&hostfs_root_lock);
os = hostfs_os;
pthread_mutex_unlock (&hostfs_root_lock);
return os;
}

const char *alpha_hostfs_get_os_name (void)
{
AlphaHostfsOS os = alpha_hostfs_get_os ();
if ((unsigned) os >= sizeof (hostfs_os_names) / sizeof (hostfs_os_names[0]))
    return "AUTO";
return hostfs_os_names[os];
}

int alpha_hostfs_get_root_cstr (char *buf, size_t sz)
{
return alpha_hostfs_get_root_copy (buf, sz, NULL) ? 1 : 0;
}

t_bool alpha_hostfs_get_root_copy (char *buf, size_t sz, t_bool *ro_out)
{
t_bool ok = FALSE;
if (buf == NULL || sz == 0u)
    return FALSE;
pthread_mutex_lock (&hostfs_root_lock);
if (hostfs_attached && hostfs_root_len < sz) {
    memcpy (buf, hostfs_root, hostfs_root_len + 1u);
    if (ro_out != NULL)
        *ro_out = hostfs_ro;
    ok = TRUE;
    }
pthread_mutex_unlock (&hostfs_root_lock);
return ok;
}

static void hostfs_close_all (void)
{
int i;
for (i = 0; i < ALPHA_HOSTFS_MAX_FDS; i++) {
    if (hostfs_fds[i].open) {
        if (hostfs_fds[i].host_fd >= 0)
            close (hostfs_fds[i].host_fd);
        hostfs_fds[i].host_fd = -1;
        hostfs_fds[i].open = FALSE;
        hostfs_fds[i].writable = FALSE;
        }
    }
}

static t_bool hostfs_guest_read (t_uint64 pa, void *dst, uint32 len)
{
if (len == 0u)
    return TRUE;
if (pa >= MEMSIZE || (t_uint64) len > (MEMSIZE - pa))
    return FALSE;
memcpy (dst, (const uint8 *) M + pa, len);
return TRUE;
}

static t_bool hostfs_guest_write (t_uint64 pa, const void *src, uint32 len)
{
if (len == 0u)
    return TRUE;
if (pa >= MEMSIZE || (t_uint64) len > (MEMSIZE - pa))
    return FALSE;
memcpy ((uint8 *) M + pa, src, len);
/* Mandatory atomic SMC coherence (ifetch page, LL/SC, JIT) before doorbell returns */
alpha_ifetch_invalidate_phys (pa, (t_uint64) len);
return TRUE;
}

static t_bool hostfs_within_root (const char *resolved)
{
if (hostfs_root_len == 0u)
    return FALSE;
if (strcmp (resolved, hostfs_root) == 0)
    return TRUE;
if (hostfs_root_len == 1u && hostfs_root[0] == '/')
    return (resolved[0] == '/');
return (strncmp (resolved, hostfs_root, hostfs_root_len) == 0 &&
        resolved[hostfs_root_len] == '/');
}

static int32 hostfs_read_rel_path (t_uint64 path_pa, uint32 path_len,
                                   char *out, size_t out_sz)
{
size_t i = 0u;
if (path_len == 0u) {
    out[0] = '\0';
    return HOSTFS_OK;
    }
if (path_len >= out_sz || path_len >= ALPHA_HOSTFS_MAX_PATH)
    return HOSTFS_ENAMETOOLONG;
if (!hostfs_guest_read (path_pa, out, path_len))
    return HOSTFS_EINVAL;
out[path_len] = '\0';

/* Reject embedded NUL bytes, leading '/', or backslashes */
for (i = 0u; i < path_len; i++) {
    if (out[i] == '\0' || out[i] == '\\')
        return HOSTFS_EINVAL;
    }
if (out[0] == '/')
    return HOSTFS_EINVAL;

/* Reject any ".." path component */
i = 0u;
while (i < path_len) {
    size_t start = i, seg_len;
    while (i < path_len && out[i] != '/')
        i++;
    seg_len = i - start;
    if (seg_len == 2u && out[start] == '.' && out[start + 1u] == '.')
        return HOSTFS_EINVAL;
    while (i < path_len && out[i] == '/')
        i++;
    }
return HOSTFS_OK;
}

static int32 hostfs_resolve_path (const char *rel, t_bool allow_create,
                                  char *resolved_out)
{
char candidate[PATH_MAX];
char parent_rel[PATH_MAX];
char parent_cand[PATH_MAX];
char parent_res[PATH_MAX];
const char *slash, *leaf;
int n;

if (!hostfs_attached)
    return HOSTFS_ENOENT;

if (rel[0] == '\0' || (rel[0] == '.' && rel[1] == '\0')) {
    if (strlen (hostfs_root) >= PATH_MAX)
        return HOSTFS_ENAMETOOLONG;
    strcpy (resolved_out, hostfs_root);
    return HOSTFS_OK;
    }

n = snprintf (candidate, sizeof (candidate), "%s/%s", hostfs_root, rel);
if (n < 0 || (size_t) n >= sizeof (candidate))
    return HOSTFS_ENAMETOOLONG;

/* Existing file/dir/symlink: canonicalize and enforce root containment */
if (realpath (candidate, resolved_out) != NULL) {
    if (!hostfs_within_root (resolved_out))
        return HOSTFS_EACCES;
    return HOSTFS_OK;
    }

/* Reject dangling symlinks on both read and create paths */
{
    struct stat lst;
    if (lstat (candidate, &lst) == 0 && S_ISLNK (lst.st_mode))
        return HOSTFS_EACCES;
}
/* Missing path: if not creating, reject */
if (!allow_create || errno != ENOENT)
    return HOSTFS_ENOENT;

/* Creation path: validate parent via realpath() and forbid '/' in leaf */
slash = strrchr (rel, '/');
if (slash != NULL) {
    size_t plen = (size_t) (slash - rel);
    if (plen >= sizeof (parent_rel))
        return HOSTFS_ENAMETOOLONG;
    memcpy (parent_rel, rel, plen);
    parent_rel[plen] = '\0';
    leaf = slash + 1;
    n = snprintf (parent_cand, sizeof (parent_cand), "%s/%s", hostfs_root, parent_rel);
    if (n < 0 || (size_t) n >= sizeof (parent_cand))
        return HOSTFS_ENAMETOOLONG;
    }
else {
    leaf = rel;
    strcpy (parent_cand, hostfs_root);
    }

if (leaf[0] == '\0' || strcmp (leaf, ".") == 0 || strcmp (leaf, "..") == 0 ||
    strchr (leaf, '/') != NULL)
    return HOSTFS_EINVAL;

if (realpath (parent_cand, parent_res) == NULL)
    return HOSTFS_ENOENT;
if (!hostfs_within_root (parent_res))
    return HOSTFS_EACCES;

n = snprintf (resolved_out, PATH_MAX, "%s/%s", parent_res, leaf);
if (n < 0 || (size_t) n >= PATH_MAX)
    return HOSTFS_ENAMETOOLONG;
return HOSTFS_OK;
}

static int32 hostfs_errno_to_status (int err)
{
switch (err) {
    case ENOENT:       return HOSTFS_ENOENT;
    case EACCES:
    case EPERM:        return HOSTFS_EACCES;
    case EROFS:        return HOSTFS_EROFS;
    case EBADF:        return HOSTFS_EBADF;
    case EINVAL:       return HOSTFS_EINVAL;
    case EMFILE:
    case ENFILE:       return HOSTFS_EMFILE;
    case ENAMETOOLONG: return HOSTFS_ENAMETOOLONG;
    default:           return HOSTFS_EIO;
    }
}

static int32 hostfs_exec_open (HOSTFS_REQ *req)
{
char rel[ALPHA_HOSTFS_MAX_PATH];
char resolved[PATH_MAX];
struct stat st;
uint32 acc = req->flags & 3u;
t_bool wants_write = (acc != HOSTFS_O_RDONLY) ||
                     ((req->flags & (HOSTFS_O_CREAT | HOSTFS_O_TRUNC)) != 0u);
int oflags = O_RDONLY;
int slot = -1, i, hfd;
int32 rc;

if (wants_write && hostfs_ro)
    return HOSTFS_EROFS;

rc = hostfs_read_rel_path (req->path_pa, req->path_len, rel, sizeof (rel));
if (rc != HOSTFS_OK)
    return rc;
rc = hostfs_resolve_path (rel, (req->flags & HOSTFS_O_CREAT) != 0u, resolved);
if (rc != HOSTFS_OK)
    return rc;

for (i = 0; i < ALPHA_HOSTFS_MAX_FDS; i++) {
    if (!hostfs_fds[i].open) {
        slot = i;
        break;
        }
    }
if (slot < 0)
    return HOSTFS_EMFILE;

if (acc == HOSTFS_O_WRONLY)      oflags = O_WRONLY;
else if (acc == HOSTFS_O_RDWR)   oflags = O_RDWR;
else                             oflags = O_RDONLY;
if (req->flags & HOSTFS_O_CREAT) oflags |= O_CREAT;
if (req->flags & HOSTFS_O_TRUNC) oflags |= O_TRUNC;
#ifdef O_NOFOLLOW
oflags |= O_NOFOLLOW;
#endif
#ifdef O_NONBLOCK
oflags |= O_NONBLOCK;
#endif

hfd = open (resolved, oflags, 0644);
if (hfd < 0)
    return hostfs_errno_to_status (errno);

if (fstat (hfd, &st) != 0 || (!S_ISREG (st.st_mode) && !S_ISDIR (st.st_mode))) {
    close (hfd);
    return HOSTFS_EACCES;
    }
req->file_size = (t_uint64) st.st_size;
req->mode = S_ISDIR (st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;

if (req->flags & HOSTFS_O_CREAT)
    hostfs_rd_gen++;

hostfs_fds[slot].host_fd = hfd;
hostfs_fds[slot].open = TRUE;
hostfs_fds[slot].writable = wants_write;
req->fd = slot;
return slot;
}

static int32 hostfs_exec_read (HOSTFS_REQ *req)
{
uint32 want = req->buf_len;
ssize_t got;
if (req->fd < 0 || req->fd >= ALPHA_HOSTFS_MAX_FDS || !hostfs_fds[req->fd].open)
    return HOSTFS_EBADF;
if (want > ALPHA_HOSTFS_MAX_XFER)
    want = ALPHA_HOSTFS_MAX_XFER;
if (want == 0u)
    return 0;
if (req->buf_pa >= MEMSIZE || (t_uint64) want > (MEMSIZE - req->buf_pa))
    return HOSTFS_EINVAL;
got = pread (hostfs_fds[req->fd].host_fd, hostfs_xfer_buf, want, (off_t) req->offset);
if (got < 0)
    return hostfs_errno_to_status (errno);
if (got > 0) {
    if (!hostfs_guest_write (req->buf_pa, hostfs_xfer_buf, (uint32) got))
        return HOSTFS_EINVAL;
    }
return (int32) got;
}

static int32 hostfs_exec_write (HOSTFS_REQ *req)
{
uint32 want = req->buf_len;
ssize_t put;
if (hostfs_ro)
    return HOSTFS_EROFS;
if (req->fd < 0 || req->fd >= ALPHA_HOSTFS_MAX_FDS || !hostfs_fds[req->fd].open)
    return HOSTFS_EBADF;
if (!hostfs_fds[req->fd].writable)
    return HOSTFS_EACCES;
if (want > ALPHA_HOSTFS_MAX_XFER)
    want = ALPHA_HOSTFS_MAX_XFER;
if (want == 0u)
    return 0;
if (!hostfs_guest_read (req->buf_pa, hostfs_xfer_buf, want))
    return HOSTFS_EINVAL;
put = pwrite (hostfs_fds[req->fd].host_fd, hostfs_xfer_buf, want, (off_t) req->offset);
if (put < 0)
    return hostfs_errno_to_status (errno);
hostfs_rd_gen++;
return (int32) put;
}

static int32 hostfs_exec_close (HOSTFS_REQ *req)
{
if (req->fd < 0 || req->fd >= ALPHA_HOSTFS_MAX_FDS || !hostfs_fds[req->fd].open)
    return HOSTFS_EBADF;
close (hostfs_fds[req->fd].host_fd);
hostfs_fds[req->fd].host_fd = -1;
hostfs_fds[req->fd].open = FALSE;
hostfs_fds[req->fd].writable = FALSE;
return HOSTFS_OK;
}

static int32 hostfs_exec_stat (HOSTFS_REQ *req)
{
char rel[ALPHA_HOSTFS_MAX_PATH];
char resolved[PATH_MAX];
struct stat st;
int32 rc;

rc = hostfs_read_rel_path (req->path_pa, req->path_len, rel, sizeof (rel));
if (rc != HOSTFS_OK)
    return rc;
rc = hostfs_resolve_path (rel, FALSE, resolved);
if (rc != HOSTFS_OK)
    return rc;
if (stat (resolved, &st) != 0)
    return hostfs_errno_to_status (errno);
req->file_size = (t_uint64) st.st_size;
req->mode = S_ISDIR (st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;
return HOSTFS_OK;
}

/* READDIR: returns the entry at index req->offset (skipping "." and ".."),
   writes NUL-terminated filename to req->buf_pa, sets file_size/mode.
   Returns filename length (>0) on entry, 0 at end-of-directory. */
static int32 hostfs_exec_readdir (HOSTFS_REQ *req)
{
char rel[ALPHA_HOSTFS_MAX_PATH];
char resolved[PATH_MAX];
int32 rc;

rc = hostfs_read_rel_path (req->path_pa, req->path_len, rel, sizeof (rel));
if (rc != HOSTFS_OK)
    return rc;
rc = hostfs_resolve_path (rel, FALSE, resolved);
if (rc != HOSTFS_OK)
    return rc;

/* Rebuild sorted directory cache on offset 0, path change, or invalidation
   so sequential READDIR sweeps run in O(N log N) instead of O(N^2). */
if (req->offset == 0u || !hostfs_rd_valid ||
    hostfs_rd_cached_gen != hostfs_rd_gen ||
    strcmp (hostfs_rd_path, resolved) != 0) {
    DIR *dp;
    struct dirent *de;
    HOSTFS_DIR_ENT *ents = NULL;
    size_t count = 0u, cap = 0u;

    hostfs_readdir_cache_clear ();
    dp = opendir (resolved);
    if (dp == NULL)
        return hostfs_errno_to_status (errno);

    while ((de = readdir (dp)) != NULL) {
        char ent_path[PATH_MAX];
        char ent_res[PATH_MAX];
        struct stat st;
        size_t nlen;
        char *ncopy;

        if (strcmp (de->d_name, ".") == 0 || strcmp (de->d_name, "..") == 0)
            continue;
        if (count == cap) {
            size_t ncap = (cap == 0u) ? 32u : (cap * 2u);
            HOSTFS_DIR_ENT *nents = (HOSTFS_DIR_ENT *) realloc (ents, ncap * sizeof (*nents));
            if (nents == NULL) {
                size_t j;
                for (j = 0u; j < count; j++)
                    free (ents[j].name);
                free (ents);
                closedir (dp);
                return HOSTFS_EIO;
                }
            ents = nents;
            cap = ncap;
            }
        nlen = strlen (de->d_name);
        ncopy = (char *) malloc (nlen + 1u);
        if (ncopy == NULL) {
            size_t j;
            for (j = 0u; j < count; j++)
                free (ents[j].name);
            free (ents);
            closedir (dp);
            return HOSTFS_EIO;
            }
        memcpy (ncopy, de->d_name, nlen + 1u);
        ents[count].name = ncopy;
        ents[count].file_size = 0u;
        ents[count].mode = HOSTFS_MODE_FILE;
        if (snprintf (ent_path, sizeof (ent_path), "%s/%s", resolved, de->d_name) < (int) sizeof (ent_path)) {
            if (realpath (ent_path, ent_res) != NULL && hostfs_within_root (ent_res) &&
                stat (ent_res, &st) == 0) {
                ents[count].file_size = (t_uint64) st.st_size;
                ents[count].mode = S_ISDIR (st.st_mode) ? HOSTFS_MODE_DIR : HOSTFS_MODE_FILE;
                }
            }
        count++;
        }
    closedir (dp);

    if (count > 1u)
        qsort (ents, count, sizeof (*ents), hostfs_dir_ent_cmp);
    hostfs_rd_ents = ents;
    hostfs_rd_count = count;
    strncpy (hostfs_rd_path, resolved, sizeof (hostfs_rd_path) - 1u);
    hostfs_rd_path[sizeof (hostfs_rd_path) - 1u] = '\0';
    hostfs_rd_valid = TRUE;
    hostfs_rd_cached_gen = hostfs_rd_gen;
    }

if (req->offset >= (t_uint64) hostfs_rd_count)
    return 0;
{
    const HOSTFS_DIR_ENT *e = &hostfs_rd_ents[req->offset];
    size_t nlen = strlen (e->name);
    if (nlen + 1u > req->buf_len || nlen + 1u > ALPHA_HOSTFS_MAX_XFER)
        return HOSTFS_ENAMETOOLONG;
    if (!hostfs_guest_write (req->buf_pa, e->name, (uint32) (nlen + 1u)))
        return HOSTFS_EINVAL;
    req->file_size = e->file_size;
    req->mode = e->mode;
    return (int32) nlen;
    }
}

static void hostfs_exec_doorbell (void)
{
t_uint64 req_pa = ((t_uint64) hostfs_req_pa_hi << 32) | (t_uint64) hostfs_req_pa_lo;
HOSTFS_REQ req;
int32 status;

if (!hostfs_attached) {
    hostfs_last_status = HOSTFS_ENOENT;
    return;
    }
if (!hostfs_guest_read (req_pa, &req, sizeof (req))) {
    hostfs_last_status = HOSTFS_EINVAL;
    return;
    }

switch (req.op) {
    case HOSTFS_OP_OPEN:    status = hostfs_exec_open (&req);    break;
    case HOSTFS_OP_READ:    status = hostfs_exec_read (&req);    break;
    case HOSTFS_OP_WRITE:   status = hostfs_exec_write (&req);   break;
    case HOSTFS_OP_CLOSE:   status = hostfs_exec_close (&req);   break;
    case HOSTFS_OP_STAT:    status = hostfs_exec_stat (&req);    break;
    case HOSTFS_OP_READDIR: status = hostfs_exec_readdir (&req); break;
    default:                status = HOSTFS_EINVAL;              break;
    }

req.status = status;
hostfs_last_status = status;
hostfs_guest_write (req_pa, &req, sizeof (req));

if (hostfs_trace) {
    sim_printf ("HOSTFS: op=%u fd=%d off=%llu len=%u status=%d\n",
                req.op, req.fd, (unsigned long long) req.offset, req.buf_len, status);
    }
}

t_bool alpha_hostfs_read (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
uint32 off, v = 0u;
(void) lnt;
if (pa < ALPHA_HOSTFS_MMIO_BASE || pa >= ALPHA_HOSTFS_MMIO_END)
    return FALSE;
off = (uint32) (pa - ALPHA_HOSTFS_MMIO_BASE);
switch (off & ~3u) {
    case ALPHA_HOSTFS_REG_MAGIC:
        v = hostfs_attached ? ALPHA_HOSTFS_MAGIC : 0u;
        break;
    case ALPHA_HOSTFS_REG_REQ_PA_LO:
        v = hostfs_req_pa_lo;
        break;
    case ALPHA_HOSTFS_REG_REQ_PA_HI:
        v = hostfs_req_pa_hi;
        break;
    case ALPHA_HOSTFS_REG_DOORBELL:
        v = (uint32) hostfs_last_status;
        break;
    default:
        break;
    }
*val = (t_uint64) v;
return TRUE;
}

t_bool alpha_hostfs_write (t_uint64 pa, t_uint64 val, uint32 lnt)
{
uint32 off, v = (uint32) (val & 0xFFFFFFFFu);
(void) lnt;
if (pa < ALPHA_HOSTFS_MMIO_BASE || pa >= ALPHA_HOSTFS_MMIO_END)
    return FALSE;
off = (uint32) (pa - ALPHA_HOSTFS_MMIO_BASE);
switch (off & ~3u) {
    case ALPHA_HOSTFS_REG_REQ_PA_LO:
        hostfs_req_pa_lo = v;
        break;
    case ALPHA_HOSTFS_REG_REQ_PA_HI:
        hostfs_req_pa_hi = v;
        break;
    case ALPHA_HOSTFS_REG_DOORBELL:
        hostfs_exec_doorbell ();
        break;
    default:
        break;
    }
return TRUE;
}

/* SIMH device routines */
static t_stat hostfs_attach (UNIT *uptr, CONST char *cptr)
{
struct stat st;
char resolved[PATH_MAX];
char *copy;

if (cptr == NULL || *cptr == '\0')
    return SCPE_2FARG;
if (realpath (cptr, resolved) == NULL)
    return SCPE_OPENERR;
if (stat (resolved, &st) != 0 || !S_ISDIR (st.st_mode))
    return SCPE_OPENERR;

hostfs_close_all ();
hostfs_readdir_cache_clear ();
if (uptr->filename != NULL) {
    free (uptr->filename);
    uptr->filename = NULL;
    }
copy = (char *) malloc (strlen (resolved) + 1u);
if (copy == NULL)
    return SCPE_MEM;
strcpy (copy, resolved);
uptr->filename = copy;
uptr->flags |= UNIT_ATT;

pthread_mutex_lock (&hostfs_root_lock);
strncpy (hostfs_root, resolved, sizeof (hostfs_root) - 1u);
hostfs_root[sizeof (hostfs_root) - 1u] = '\0';
hostfs_root_len = strlen (hostfs_root);
hostfs_attached = TRUE;
hostfs_ro = (sim_switches & SWMASK ('R')) ? TRUE : FALSE;
pthread_mutex_unlock (&hostfs_root_lock);
hostfs_last_status = HOSTFS_OK;
return SCPE_OK;
}

static t_stat hostfs_detach (UNIT *uptr)
{
hostfs_close_all ();
hostfs_readdir_cache_clear ();
pthread_mutex_lock (&hostfs_root_lock);
hostfs_attached = FALSE;
hostfs_ro = FALSE;
hostfs_root[0] = '\0';
hostfs_root_len = 0u;
pthread_mutex_unlock (&hostfs_root_lock);
hostfs_last_status = HOSTFS_OK;
if (uptr->filename != NULL) {
    free (uptr->filename);
    uptr->filename = NULL;
    }
uptr->flags &= ~UNIT_ATT;
return SCPE_OK;
}

static t_stat hostfs_reset (DEVICE *dptr)
{
(void) dptr;
hostfs_close_all ();
hostfs_readdir_cache_clear ();
hostfs_req_pa_lo = 0u;
hostfs_req_pa_hi = 0u;
hostfs_last_status = HOSTFS_OK;
return SCPE_OK;
}

static t_stat hostfs_set_ro (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
pthread_mutex_lock (&hostfs_root_lock);
hostfs_ro = val ? TRUE : FALSE;
pthread_mutex_unlock (&hostfs_root_lock);
return SCPE_OK;
}

static t_stat hostfs_set_trace (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
hostfs_trace = val ? TRUE : FALSE;
return SCPE_OK;
}

static t_stat hostfs_set_os (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
size_t i, n = sizeof (hostfs_os_names) / sizeof (hostfs_os_names[0]);
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == '\0')
    return SCPE_ARG;
for (i = 0; i < n; i++) {
    if (hostfs_str_eq_ci (cptr, hostfs_os_names[i])) {
        pthread_mutex_lock (&hostfs_root_lock);
        hostfs_os = (AlphaHostfsOS) i;
        pthread_mutex_unlock (&hostfs_root_lock);
        return SCPE_OK;
        }
    }
return SCPE_ARG;
}

static t_stat hostfs_show_os (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "os=%s", alpha_hostfs_get_os_name ());
return SCPE_OK;
}

static t_stat hostfs_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
int i, open_cnt = 0;
(void) uptr; (void) val; (void) desc;
for (i = 0; i < ALPHA_HOSTFS_MAX_FDS; i++) {
    if (hostfs_fds[i].open)
        open_cnt++;
    }
fprintf (st, "attached=%s, root=%s, mode=%s, trace=%s, open_fds=%d, last_status=%d\n",
         hostfs_attached ? "yes" : "no",
         hostfs_attached ? hostfs_root : "(none)",
         hostfs_ro ? "RO" : "RW",
         hostfs_trace ? "on" : "off",
         open_cnt,
         hostfs_last_status);
return SCPE_OK;
}

static UNIT hostfs_unit = {
    UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE, 0)
};

static MTAB hostfs_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "RO",      &hostfs_set_ro,    NULL, NULL, "Force read-only access" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "RW",      &hostfs_set_ro,    NULL, NULL, "Allow read-write access" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "TRACE",   &hostfs_set_trace, NULL, NULL, "Enable HOSTFS tracing" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOTRACE", &hostfs_set_trace, NULL, NULL, "Disable HOSTFS tracing" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "OS", "OS", &hostfs_set_os, &hostfs_show_os, NULL, "Set guest OS hint for HostFS mount popup" },
    { MTAB_XTD | MTAB_VDV, 0, "STATE", NULL,   NULL,              &hostfs_show_state, NULL, "Show HOSTFS state" },
    { 0 }
};

DEVICE hostfs_dev = {
    "HOSTFS", &hostfs_unit, NULL, hostfs_mod,
    1, 16, 32, 1, 16, 8,
    NULL, NULL, &hostfs_reset, NULL, &hostfs_attach, &hostfs_detach,
    NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};
