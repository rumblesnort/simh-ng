/* mips_nfsd.c: Clean-room in-simulator SLiRP UDP NFSv2/MOUNTv1/PORTMAPv2
                responder backed by HOSTFS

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

   Clean-Room Protocol Sources:
     [RFC1057]  Sun Microsystems, RPC: Remote Procedure Call Protocol Spec v2
     [RFC1014]  Sun Microsystems, XDR: External Data Representation Standard
     [RFC4506]  M. Eisler, XDR: External Data Representation Standard (updated)
     [RFC1094]  Sun Microsystems, NFS: Network File System Protocol Spec v2
                (incl. Appendix A: Mount Protocol Spec v1)
     [RFC1833]  R. Srinivasan, Binding Protocols for ONC RPC Version 2 (Portmap)
*/

#include "mips_nfsd.h"
#include "mips_clip.h"
#include "mips_hostfs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <sys/statvfs.h>
#endif
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <sys/utime.h>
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
#ifndef S_ISBLK
#define S_ISBLK(m) 0
#endif
#define lstat(p, st) stat((p), (st))
#define mkdir(p, m) _mkdir((p))
#define ftruncate(fd, sz) _chsize_s((fd), (__int64)(sz))
static char *mips_nfsd_win32_realpath(const char *path, char *out)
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
#define realpath(p, out) mips_nfsd_win32_realpath((p), (out))
static int mips_nfsd_win32_truncate(const char *path, off_t sz)
{
    int fd = open(path, O_RDWR | O_BINARY);
    int rc;
    if (fd < 0)
        return -1;
    rc = _chsize_s(fd, (__int64)sz);
    close(fd);
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return 0;
}
#define truncate(p, sz) mips_nfsd_win32_truncate((p), (sz))
static int mips_nfsd_win32_utimes(const char *path, const struct timeval tv[2])
{
    struct _utimbuf ut;
    ut.actime = (time_t)tv[0].tv_sec;
    ut.modtime = (time_t)tv[1].tv_sec;
    return _utime(path, &ut);
}
#define utimes(p, tv) mips_nfsd_win32_utimes((p), (tv))
typedef long mips_suseconds_t;
static ssize_t mips_nfsd_win32_readlink(const char *path, char *buf, size_t sz)
{
    (void)path; (void)buf; (void)sz;
    errno = EINVAL;
    return -1;
}
#define readlink(p, b, s) mips_nfsd_win32_readlink((p), (b), (s))
static int mips_nfsd_win32_symlink(const char *target, const char *linkpath)
{
    (void)target; (void)linkpath;
    errno = ENOSYS;
    return -1;
}
#define symlink(t, p) mips_nfsd_win32_symlink((t), (p))
static int mips_nfsd_win32_link(const char *oldpath, const char *newpath)
{
    if (!CreateHardLinkA(newpath, oldpath, NULL)) {
        errno = EACCES;
        return -1;
    }
    return 0;
}
#define link(o, n) mips_nfsd_win32_link((o), (n))
static ssize_t mips_nfsd_win32_pread(int fd, void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nread = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((uint64_t)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((uint64_t)off >> 32) & 0xFFFFFFFFu);
    if (!ReadFile(h, buf, (DWORD)count, &nread, &ov)) {
        if (GetLastError() == ERROR_HANDLE_EOF)
            return 0;
        errno = EIO;
        return -1;
    }
    return (ssize_t)nread;
}
static ssize_t mips_nfsd_win32_pwrite(int fd, const void *buf, size_t count, off_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov;
    DWORD nwritten = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD)((uint64_t)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((uint64_t)off >> 32) & 0xFFFFFFFFu);
    if (!WriteFile(h, buf, (DWORD)count, &nwritten, &ov)) {
        errno = EIO;
        return -1;
    }
    return (ssize_t)nwritten;
}
#define pread(fd, buf, len, off)  mips_nfsd_win32_pread((fd), (buf), (len), (off))
#define pwrite(fd, buf, len, off) mips_nfsd_win32_pwrite((fd), (buf), (len), (off))
#else
#ifndef O_BINARY
#define O_BINARY 0
#endif
typedef suseconds_t mips_suseconds_t;
#endif

/* SLiRP gateway IPv4 address (10.0.2.2) and RPC service UDP ports */
#define NFSD_GW_IP              0x0A000202u
#define NFSD_PORT_PMAP          111u
#define NFSD_PORT_MOUNT         2048u
#define NFSD_PORT_NFS           2049u

/* ONC RPC v2 constants [RFC1057] */
#define NFSD_RPC_CALL           0u
#define NFSD_RPC_REPLY          1u
#define NFSD_RPC_MSG_ACCEPTED   0u
#define NFSD_RPC_SUCCESS        0u
#define NFSD_RPC_PROG_UNAVAIL   1u
#define NFSD_RPC_PROG_MISMATCH  2u
#define NFSD_RPC_PROC_UNAVAIL   3u
#define NFSD_RPC_GARBAGE_ARGS   4u

/* ONC RPC program numbers */
#define NFSD_PROG_PMAP          100000u
#define NFSD_PROG_NFS           100003u
#define NFSD_PROG_MOUNT         100005u

/* Portmap v2 procedures [RFC1833] */
#define PMAPPROC_NULL           0u
#define PMAPPROC_GETPORT        3u
#define PMAPPROC_DUMP           4u

/* Mount v1/v2 procedures [RFC1094 Appendix A] */
#define MOUNTPROC_NULL          0u
#define MOUNTPROC_MNT           1u
#define MOUNTPROC_DUMP          2u
#define MOUNTPROC_UMNT          3u
#define MOUNTPROC_UMNTALL       4u
#define MOUNTPROC_EXPORT        5u

/* NFS v2 procedures [RFC1094 §2.2] */
#define NFSPROC_NULL            0u
#define NFSPROC_GETATTR         1u
#define NFSPROC_SETATTR         2u
#define NFSPROC_ROOT            3u
#define NFSPROC_LOOKUP          4u
#define NFSPROC_READLINK        5u
#define NFSPROC_READ            6u
#define NFSPROC_WRITECACHE      7u
#define NFSPROC_WRITE           8u
#define NFSPROC_CREATE          9u
#define NFSPROC_REMOVE          10u
#define NFSPROC_RENAME          11u
#define NFSPROC_LINK            12u
#define NFSPROC_SYMLINK         13u
#define NFSPROC_MKDIR           14u
#define NFSPROC_RMDIR           15u
#define NFSPROC_READDIR         16u
#define NFSPROC_STATFS          17u

/* NFS v2 status codes [RFC1094 §2.3.1] */
#define NFS_OK                  0u
#define NFSERR_PERM             1u
#define NFSERR_NOENT            2u
#define NFSERR_IO               5u
#define NFSERR_ACCES            13u
#define NFSERR_EXIST            17u
#define NFSERR_NODEV            19u
#define NFSERR_NOTDIR           20u
#define NFSERR_ISDIR            21u
#define NFSERR_FBIG             27u
#define NFSERR_NOSPC            28u
#define NFSERR_ROFS             30u
#define NFSERR_NAMETOOLONG      63u
#define NFSERR_NOTEMPTY         66u
#define NFSERR_STALE            70u

/* NFS v2 file types [RFC1094 §2.3.4] */
#define NF_NON                  0u
#define NF_REG                  1u
#define NF_DIR                  2u
#define NF_BLK                  3u
#define NF_CHR                  4u
#define NF_LNK                  5u

#define NFSD_FH_SIZE            32u
#define NFSD_MAX_FH             1024u
#define NFSD_MAX_DATA           8192u
#define NFSD_MAX_XDR_REPLY      12288u
#define NFSD_MAX_UDP_PAYLOAD    16384u
#define NFSD_FRAG_SLOTS         4u
#define NFSD_FRAG_MTU           1500u
#define NFSD_IP_MAX_PAYLOAD     (NFSD_FRAG_MTU - 20u) /* 1480, multiple of 8 */
#define NFSD_FRAG_MAP_BYTES     (NFSD_MAX_UDP_PAYLOAD / 8u / 8u) /* 256 B */

typedef struct {
    t_bool  in_use;
    uint32  id;
    char    rel[HOSTFS_MAX_RELPATH];
} NFSD_FH_ENTRY;

typedef struct {
    t_bool  active;
    uint32  src_ip;
    uint16  ip_id;
    uint8   src_mac[6];
    uint8   dst_mac[6];
    uint32  total_len;
    t_bool  have_total;
    uint8   unit_map[NFSD_FRAG_MAP_BYTES]; /* 1 bit per 8-byte IPv4 fragment unit */
    uint8   buf[NFSD_MAX_UDP_PAYLOAD];
} NFSD_FRAG_SLOT;

static struct {
    char            root[PATH_MAX];
    size_t          root_len;
    uint32          gen;
    uint32          next_fh;
    NFSD_FH_ENTRY   fhs[NFSD_MAX_FH];
    NFSD_FRAG_SLOT  frags[NFSD_FRAG_SLOTS];
    uint32          frag_rr;
    uint16          tx_ip_id;
    uint8           reply_buf[NFSD_MAX_XDR_REPLY];
    uint8           read_buf[NFSD_MAX_DATA];
} nfsd_state;

/* Leaf mutex guarding nfsd_state; always released before deliver_rx() */
#if MIPS_HAS_PTHREAD
static pthread_mutex_t nfsd_lock = PTHREAD_MUTEX_INITIALIZER;
#define NFSD_LOCK()   pthread_mutex_lock(&nfsd_lock)
#define NFSD_UNLOCK() pthread_mutex_unlock(&nfsd_lock)
#else
#define NFSD_LOCK()   do { } while (0)
#define NFSD_UNLOCK() do { } while (0)
#endif

/* Big-endian read/write helpers */
static uint16 nfsd_rd16(const uint8 *p)
{
    return (uint16)(((uint16)p[0] << 8) | (uint16)p[1]);
}

static uint32 nfsd_rd32(const uint8 *p)
{
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
           ((uint32)p[2] << 8)  | (uint32)p[3];
}

static void nfsd_wr16(uint8 *p, uint16 v)
{
    p[0] = (uint8)(v >> 8);
    p[1] = (uint8)(v & 0xFFu);
}

static void nfsd_wr32(uint8 *p, uint32 v)
{
    p[0] = (uint8)(v >> 24);
    p[1] = (uint8)((v >> 16) & 0xFFu);
    p[2] = (uint8)((v >> 8) & 0xFFu);
    p[3] = (uint8)(v & 0xFFu);
}

static uint16 nfsd_ip_csum(const uint8 *hdr, uint32 len)
{
    uint32 sum = 0;
    uint32 i;
    for (i = 0; i + 1u < len; i += 2u)
        sum += ((uint32)hdr[i] << 8) | hdr[i + 1u];
    if (i < len)
        sum += (uint32)hdr[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16)(~sum & 0xFFFFu);
}

/* XDR cursor helpers [RFC4506] */
typedef struct {
    const uint8 *buf;
    uint32       len;
    uint32       pos;
} NFSD_XDR_IN;

typedef struct {
    uint8  *buf;
    uint32  cap;
    uint32  pos;
    t_bool  err;
} NFSD_XDR_OUT;

static uint32 nfsd_xdr_pad(uint32 n)
{
    return (4u - (n & 3u)) & 3u;
}

static t_bool nfsd_in_u32(NFSD_XDR_IN *x, uint32 *out)
{
    if (x->pos + 4u > x->len)
        return FALSE;
    *out = nfsd_rd32(x->buf + x->pos);
    x->pos += 4u;
    return TRUE;
}

static t_bool nfsd_in_opaque(NFSD_XDR_IN *x, const uint8 **data, uint32 *n, uint32 max_n)
{
    uint32 len, pad;
    if (!nfsd_in_u32(x, &len) || len > max_n)
        return FALSE;
    pad = nfsd_xdr_pad(len);
    if (len > x->len || x->pos > x->len - len || pad > x->len - (x->pos + len))
        return FALSE;
    *data = x->buf + x->pos;
    *n = len;
    x->pos += len + pad;
    return TRUE;
}

static t_bool nfsd_in_str(NFSD_XDR_IN *x, char *out, uint32 cap)
{
    const uint8 *ptr = NULL;
    uint32 n = 0;
    if (cap == 0u)
        return FALSE;
    if (!nfsd_in_opaque(x, &ptr, &n, cap - 1u))
        return FALSE;
    if (memchr(ptr, '\0', n) != NULL)
        return FALSE;
    memcpy(out, ptr, n);
    out[n] = '\0';
    return TRUE;
}

static t_bool nfsd_in_fh(NFSD_XDR_IN *x, uint8 fh[NFSD_FH_SIZE])
{
    if (NFSD_FH_SIZE > x->len || x->pos > x->len - NFSD_FH_SIZE)
        return FALSE;
    memcpy(fh, x->buf + x->pos, NFSD_FH_SIZE);
    x->pos += NFSD_FH_SIZE;
    return TRUE;
}

static void nfsd_out_u32(NFSD_XDR_OUT *x, uint32 v)
{
    if (x->err || x->pos + 4u > x->cap) {
        x->err = TRUE;
        return;
    }
    nfsd_wr32(x->buf + x->pos, v);
    x->pos += 4u;
}

static void nfsd_out_raw(NFSD_XDR_OUT *x, const void *data, uint32 n)
{
    uint32 pad = nfsd_xdr_pad(n);
    if (x->err || n > x->cap || x->pos > x->cap - n || pad > x->cap - (x->pos + n)) {
        x->err = TRUE;
        return;
    }
    if (n > 0u)
        memcpy(x->buf + x->pos, data, n);
    x->pos += n;
    if (pad > 0u) {
        memset(x->buf + x->pos, 0, pad);
        x->pos += pad;
    }
}

static void nfsd_out_opaque(NFSD_XDR_OUT *x, const void *data, uint32 n)
{
    nfsd_out_u32(x, n);
    nfsd_out_raw(x, data, n);
}

static void nfsd_out_str(NFSD_XDR_OUT *x, const char *s)
{
    uint32 n = (uint32)strlen(s);
    nfsd_out_opaque(x, s, n);
}

static t_bool nfsd_trace_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *e = getenv("MIPS_NFSD_TRACE");
        enabled = (e != NULL && e[0] != '\0' && e[0] != '0') ? 1 : 0;
    }
    return enabled != 0;
}

/* Filehandle table & root sandboxing (caller holds nfsd_lock) */
static void nfsd_sync_root(const char *root)
{
    size_t len = strlen(root);
    if (nfsd_state.root_len == len && strcmp(nfsd_state.root, root) == 0)
        return;
    memset(nfsd_state.fhs, 0, sizeof(nfsd_state.fhs));
    strncpy(nfsd_state.root, root, sizeof(nfsd_state.root) - 1u);
    nfsd_state.root[sizeof(nfsd_state.root) - 1u] = '\0';
    nfsd_state.root_len = strlen(nfsd_state.root);
    nfsd_state.gen++;
    if (nfsd_state.gen == 0u)
        nfsd_state.gen = 1u;
    nfsd_state.fhs[0].in_use = TRUE;
    nfsd_state.fhs[0].id = 1u;
    nfsd_state.fhs[0].rel[0] = '\0';
    nfsd_state.next_fh = 2u;
}

static void nfsd_encode_fh(uint32 id, uint8 fh[NFSD_FH_SIZE])
{
    memset(fh, 0, NFSD_FH_SIZE);
    fh[0] = 'H'; fh[1] = 'F'; fh[2] = 'S'; fh[3] = '2';
    nfsd_wr32(fh + 4, id);
    nfsd_wr32(fh + 8, nfsd_state.gen);
}

static t_bool nfsd_fh_lookup(const uint8 fh[NFSD_FH_SIZE], char *out_rel, size_t cap)
{
    uint32 id, gen, i;
    if (fh[0] != 'H' || fh[1] != 'F' || fh[2] != 'S' || fh[3] != '2')
        return FALSE;
    id = nfsd_rd32(fh + 4);
    gen = nfsd_rd32(fh + 8);
    if (gen != nfsd_state.gen || id == 0u)
        return FALSE;
    for (i = 0; i < NFSD_MAX_FH; i++) {
        if (nfsd_state.fhs[i].in_use && nfsd_state.fhs[i].id == id) {
            if (strlen(nfsd_state.fhs[i].rel) >= cap)
                return FALSE;
            strcpy(out_rel, nfsd_state.fhs[i].rel);
            return TRUE;
        }
    }
    return FALSE;
}

static void nfsd_fh_alloc(const char *rel, uint8 fh[NFSD_FH_SIZE])
{
    uint32 i;
    uint32 slot = 0u;
    if (rel[0] == '\0') {
        nfsd_encode_fh(1u, fh);
        return;
    }
    for (i = 1u; i < NFSD_MAX_FH; i++) {
        if (nfsd_state.fhs[i].in_use && strcmp(nfsd_state.fhs[i].rel, rel) == 0) {
            nfsd_encode_fh(nfsd_state.fhs[i].id, fh);
            return;
        }
        if (slot == 0u && !nfsd_state.fhs[i].in_use)
            slot = i;
    }
    if (slot == 0u)
        slot = 1u + (nfsd_state.next_fh % (NFSD_MAX_FH - 1u));
    nfsd_state.fhs[slot].in_use = TRUE;
    nfsd_state.fhs[slot].id = nfsd_state.next_fh++;
    if (nfsd_state.next_fh < 2u)
        nfsd_state.next_fh = 2u;
    strncpy(nfsd_state.fhs[slot].rel, rel, sizeof(nfsd_state.fhs[slot].rel) - 1u);
    nfsd_state.fhs[slot].rel[sizeof(nfsd_state.fhs[slot].rel) - 1u] = '\0';
    nfsd_encode_fh(nfsd_state.fhs[slot].id, fh);
}

static void nfsd_fh_invalidate_rel(const char *rel)
{
    uint32 i;
    size_t rlen;
    if (rel[0] == '\0')
        return;
    rlen = strlen(rel);
    for (i = 1u; i < NFSD_MAX_FH; i++) {
        if (!nfsd_state.fhs[i].in_use)
            continue;
        if (strcmp(nfsd_state.fhs[i].rel, rel) == 0 ||
            (strncmp(nfsd_state.fhs[i].rel, rel, rlen) == 0 &&
             nfsd_state.fhs[i].rel[rlen] == '/')) {
            nfsd_state.fhs[i].in_use = FALSE;
            nfsd_state.fhs[i].id = 0u;
            nfsd_state.fhs[i].rel[0] = '\0';
        }
    }
}

static t_bool nfsd_within_root(const char *resolved)
{
    if (nfsd_state.root_len == 0u)
        return FALSE;
    if (strcmp(resolved, nfsd_state.root) == 0)
        return TRUE;
    if (nfsd_state.root_len == 1u && nfsd_state.root[0] == '/')
        return resolved[0] == '/';
    return (strncmp(resolved, nfsd_state.root, nfsd_state.root_len) == 0 &&
            resolved[nfsd_state.root_len] == '/');
}

static uint32 nfsd_errno_to_nfs(int err)
{
    switch (err) {
    case ENOENT:       return NFSERR_NOENT;
    case ENOTDIR:      return NFSERR_NOTDIR;
    case EISDIR:       return NFSERR_ISDIR;
    case EACCES:
    case ELOOP:        return NFSERR_ACCES;
    case EPERM:        return NFSERR_PERM;
    case EEXIST:       return NFSERR_EXIST;
    case EROFS:        return NFSERR_ROFS;
    case ENOSPC:       return NFSERR_NOSPC;
    case EFBIG:        return NFSERR_FBIG;
    case ENOTEMPTY:    return NFSERR_NOTEMPTY;
    case ENAMETOOLONG: return NFSERR_NAMETOOLONG;
    default:           return NFSERR_IO;
    }
}

static t_bool nfsd_valid_name(const char *name)
{
    if (name[0] == '\0')
        return FALSE;
    if (strchr(name, '/') != NULL)
        return FALSE;
    return TRUE;
}

static t_bool nfsd_is_dot_or_dotdot(const char *name)
{
    return (strcmp(name, ".") == 0 || strcmp(name, "..") == 0);
}

/* Build full host path for a relative path, strictly verifying realpath() containment */
static uint32 nfsd_resolve_existing(const char *rel, char *abs_out, size_t abs_cap, t_bool follow_symlink)
{
    char cand[PATH_MAX];
    char resolved[PATH_MAX];
    if (rel[0] == '\0') {
        if (nfsd_state.root_len >= abs_cap)
            return NFSERR_NAMETOOLONG;
        strcpy(abs_out, nfsd_state.root);
        return NFS_OK;
    }
    if (snprintf(cand, sizeof(cand), "%s/%s", nfsd_state.root, rel) >= (int)sizeof(cand))
        return NFSERR_NAMETOOLONG;
    if (follow_symlink) {
        if (realpath(cand, resolved) == NULL)
            return nfsd_errno_to_nfs(errno);
        if (!nfsd_within_root(resolved))
            return NFSERR_ACCES;
        if (strlen(resolved) >= abs_cap)
            return NFSERR_NAMETOOLONG;
        strcpy(abs_out, resolved);
        return NFS_OK;
    } else {
        /* Resolve parent directory to prevent symlink escape while allowing lstat on leaf */
        char parent[PATH_MAX];
        const char *slash = strrchr(cand, '/');
        if (slash == NULL)
            return NFSERR_IO;
        {
            size_t plen = (size_t)(slash - cand);
            if (plen == 0u) {
                strcpy(parent, "/");
            } else {
                if (plen >= sizeof(parent))
                    return NFSERR_NAMETOOLONG;
                memcpy(parent, cand, plen);
                parent[plen] = '\0';
            }
        }
        if (realpath(parent, resolved) == NULL)
            return nfsd_errno_to_nfs(errno);
        if (!nfsd_within_root(resolved))
            return NFSERR_ACCES;
        if (snprintf(abs_out, abs_cap, "%s/%s",
                     (strcmp(resolved, "/") == 0) ? "" : resolved, slash + 1) >= (int)abs_cap)
            return NFSERR_NAMETOOLONG;
        return NFS_OK;
    }
}

static uint32 nfsd_child_rel(const char *dir_rel, const char *name, char *out_rel, size_t cap)
{
    if (!nfsd_valid_name(name))
        return NFSERR_ACCES;
    if (strcmp(name, ".") == 0) {
        if (strlen(dir_rel) >= cap)
            return NFSERR_NAMETOOLONG;
        strcpy(out_rel, dir_rel);
        return NFS_OK;
    }
    if (strcmp(name, "..") == 0) {
        const char *slash;
        if (dir_rel[0] == '\0') {
            out_rel[0] = '\0';
            return NFS_OK;
        }
        slash = strrchr(dir_rel, '/');
        if (slash == NULL) {
            out_rel[0] = '\0';
        } else {
            size_t n = (size_t)(slash - dir_rel);
            if (n >= cap)
                return NFSERR_NAMETOOLONG;
            memcpy(out_rel, dir_rel, n);
            out_rel[n] = '\0';
        }
        return NFS_OK;
    }
    if (dir_rel[0] == '\0') {
        if (strlen(name) >= cap)
            return NFSERR_NAMETOOLONG;
        strcpy(out_rel, name);
    } else {
        if (snprintf(out_rel, cap, "%s/%s", dir_rel, name) >= (int)cap)
            return NFSERR_NAMETOOLONG;
    }
    return NFS_OK;
}

static void nfsd_out_fattr(NFSD_XDR_OUT *x, const struct stat *st)
{
    uint32 ftype = NF_NON;
    uint64_t fsize = (st->st_size > 0) ? (uint64_t)st->st_size : 0u;
    uint32 blocks;
    if (S_ISREG(st->st_mode))      ftype = NF_REG;
    else if (S_ISDIR(st->st_mode)) ftype = NF_DIR;
    else if (S_ISLNK(st->st_mode)) ftype = NF_LNK;
    else if (S_ISBLK(st->st_mode)) ftype = NF_BLK;
    else if (S_ISCHR(st->st_mode)) ftype = NF_CHR;

    blocks = (uint32)((fsize + 511u) / 512u);
    nfsd_out_u32(x, ftype);
    nfsd_out_u32(x, (uint32)st->st_mode & 0xFFFFu);
    nfsd_out_u32(x, (uint32)st->st_nlink);
    nfsd_out_u32(x, (uint32)st->st_uid);
    nfsd_out_u32(x, (uint32)st->st_gid);
    nfsd_out_u32(x, (uint32)(fsize > 0xFFFFFFFFULL ? 0xFFFFFFFFu : fsize));
    nfsd_out_u32(x, 4096u); /* blocksize */
    nfsd_out_u32(x, 0u);    /* rdev */
    nfsd_out_u32(x, blocks);
    nfsd_out_u32(x, 0x48465332u); /* fsid ("HFS2") */
    nfsd_out_u32(x, (uint32)(st->st_ino & 0xFFFFFFFFu));
    nfsd_out_u32(x, (uint32)st->st_atime); nfsd_out_u32(x, 0u);
    nfsd_out_u32(x, (uint32)st->st_mtime); nfsd_out_u32(x, 0u);
    nfsd_out_u32(x, (uint32)st->st_ctime); nfsd_out_u32(x, 0u);
}

/* Dispatch Portmap v2 [RFC1833] */
static uint32 nfsd_dispatch_pmap(uint32 vers, uint32 proc, NFSD_XDR_IN *in, NFSD_XDR_OUT *out)
{
    if (vers != 2u) {
        nfsd_out_u32(out, NFSD_RPC_PROG_MISMATCH);
        nfsd_out_u32(out, 2u);
        nfsd_out_u32(out, 2u);
        return 0u;
    }
    switch (proc) {
    case PMAPPROC_NULL:
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        return 1u;
    case PMAPPROC_GETPORT: {
        uint32 prog = 0, pvers = 0, prot = 0, port = 0;
        if (!nfsd_in_u32(in, &prog) || !nfsd_in_u32(in, &pvers) ||
            !nfsd_in_u32(in, &prot) || !nfsd_in_u32(in, &port)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        (void)port;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (prot == 17u) {
            if (prog == NFSD_PROG_PMAP && pvers == 2u)
                nfsd_out_u32(out, NFSD_PORT_PMAP);
            else if (prog == NFSD_PROG_MOUNT && (pvers == 1u || pvers == 2u))
                nfsd_out_u32(out, NFSD_PORT_MOUNT);
            else if (prog == NFSD_PROG_NFS && pvers == 2u)
                nfsd_out_u32(out, NFSD_PORT_NFS);
            else
                nfsd_out_u32(out, 0u);
        } else {
            nfsd_out_u32(out, 0u);
        }
        return 1u;
    }
    case PMAPPROC_DUMP: {
        static const uint32 entries[4][4] = {
            { NFSD_PROG_PMAP,  2u, 17u, NFSD_PORT_PMAP  },
            { NFSD_PROG_MOUNT, 1u, 17u, NFSD_PORT_MOUNT },
            { NFSD_PROG_MOUNT, 2u, 17u, NFSD_PORT_MOUNT },
            { NFSD_PROG_NFS,   2u, 17u, NFSD_PORT_NFS   }
        };
        uint32 i;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        for (i = 0; i < 4u; i++) {
            nfsd_out_u32(out, 1u);
            nfsd_out_u32(out, entries[i][0]);
            nfsd_out_u32(out, entries[i][1]);
            nfsd_out_u32(out, entries[i][2]);
            nfsd_out_u32(out, entries[i][3]);
        }
        nfsd_out_u32(out, 0u);
        return 1u;
    }
    default:
        nfsd_out_u32(out, NFSD_RPC_PROC_UNAVAIL);
        return 0u;
    }
}

/* Dispatch MOUNT v1/v2 [RFC1094 Appendix A] */
static uint32 nfsd_dispatch_mount(uint32 vers, uint32 proc, NFSD_XDR_IN *in, NFSD_XDR_OUT *out)
{
    if (vers != 1u && vers != 2u) {
        nfsd_out_u32(out, NFSD_RPC_PROG_MISMATCH);
        nfsd_out_u32(out, 1u);
        nfsd_out_u32(out, 2u);
        return 0u;
    }
    switch (proc) {
    case MOUNTPROC_NULL:
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        return 1u;
    case MOUNTPROC_MNT: {
        char path[HOSTFS_MAX_RELPATH];
        uint8 fh[NFSD_FH_SIZE];
        if (!nfsd_in_str(in, path, sizeof(path))) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (strcmp(path, "/") == 0 ||
            strcmp(path, "/hostfs") == 0 || strcmp(path, "/hostfs/") == 0 ||
            strcmp(path, "hostfs") == 0 ||
            strcmp(path, "/host") == 0 || strcmp(path, "/host/") == 0 ||
            strcmp(path, "host") == 0) {
            nfsd_encode_fh(1u, fh);
            nfsd_out_u32(out, NFS_OK);
            nfsd_out_raw(out, fh, NFSD_FH_SIZE);
        } else {
            nfsd_out_u32(out, NFSERR_NOENT);
        }
        return 1u;
    }
    case MOUNTPROC_DUMP:
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        nfsd_out_u32(out, 0u);
        return 1u;
    case MOUNTPROC_UMNT:
    case MOUNTPROC_UMNTALL:
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        return 1u;
    case MOUNTPROC_EXPORT:
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        nfsd_out_u32(out, 1u);
        nfsd_out_str(out, "/hostfs");
        nfsd_out_u32(out, 0u); /* groups = everyone */
        nfsd_out_u32(out, 1u);
        nfsd_out_str(out, "/host");
        nfsd_out_u32(out, 0u); /* groups = everyone */
        nfsd_out_u32(out, 0u); /* end of export list */
        return 1u;
    default:
        nfsd_out_u32(out, NFSD_RPC_PROC_UNAVAIL);
        return 0u;
    }
}

/* Dispatch NFS v2 [RFC1094] */
static uint32 nfsd_dispatch_nfs(uint32 vers, uint32 proc, NFSD_XDR_IN *in, NFSD_XDR_OUT *out, t_bool ro)
{
    uint8 fh[NFSD_FH_SIZE], fh2[NFSD_FH_SIZE];
    char rel[HOSTFS_MAX_RELPATH], rel2[HOSTFS_MAX_RELPATH];
    char abs_p[PATH_MAX], abs_p2[PATH_MAX];
    char name[256], name2[256];
    struct stat st;
    uint32 status;

    if (vers != 2u) {
        nfsd_out_u32(out, NFSD_RPC_PROG_MISMATCH);
        nfsd_out_u32(out, 2u);
        nfsd_out_u32(out, 2u);
        return 0u;
    }
    switch (proc) {
    case NFSPROC_NULL:
    case NFSPROC_ROOT:
    case NFSPROC_WRITECACHE:
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        return 1u;

    case NFSPROC_GETATTR:
        if (!nfsd_in_fh(in, fh)) { nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS); return 0u; }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) {
            nfsd_out_u32(out, NFSERR_STALE);
            return 1u;
        }
        status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), FALSE);
        if (status == NFS_OK && lstat(abs_p, &st) != 0)
            status = nfsd_errno_to_nfs(errno);
        nfsd_out_u32(out, status);
        if (status == NFS_OK)
            nfsd_out_fattr(out, &st);
        return 1u;

    case NFSPROC_SETATTR: {
        uint32 mode, uid, gid, size, at_sec, at_usec, mt_sec, mt_usec;
        if (!nfsd_in_fh(in, fh) ||
            !nfsd_in_u32(in, &mode) || !nfsd_in_u32(in, &uid) || !nfsd_in_u32(in, &gid) ||
            !nfsd_in_u32(in, &size) || !nfsd_in_u32(in, &at_sec) || !nfsd_in_u32(in, &at_usec) ||
            !nfsd_in_u32(in, &mt_sec) || !nfsd_in_u32(in, &mt_usec)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        (void)uid; (void)gid;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), FALSE);
        if (status != NFS_OK) { nfsd_out_u32(out, status); return 1u; }
        if (lstat(abs_p, &st) != 0) {
            nfsd_out_u32(out, nfsd_errno_to_nfs(errno));
            return 1u;
        }
        if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) {
            nfsd_out_u32(out, NFSERR_ACCES);
            return 1u;
        }
        if (mode != 0xFFFFFFFFu) {
            if (chmod(abs_p, (mode_t)(mode & 07777u)) != 0) {
                nfsd_out_u32(out, nfsd_errno_to_nfs(errno));
                return 1u;
            }
        }
        if (size != 0xFFFFFFFFu) {
            if (truncate(abs_p, (off_t)size) != 0) {
                nfsd_out_u32(out, nfsd_errno_to_nfs(errno));
                return 1u;
            }
        }
        if (at_sec != 0xFFFFFFFFu || mt_sec != 0xFFFFFFFFu) {
            struct timeval tv[2];
            tv[0].tv_sec = (at_sec != 0xFFFFFFFFu) ? (time_t)at_sec : st.st_atime;
            tv[0].tv_usec = (at_usec != 0xFFFFFFFFu) ? (mips_suseconds_t)(at_usec % 1000000u) : 0;
            tv[1].tv_sec = (mt_sec != 0xFFFFFFFFu) ? (time_t)mt_sec : st.st_mtime;
            tv[1].tv_usec = (mt_usec != 0xFFFFFFFFu) ? (mips_suseconds_t)(mt_usec % 1000000u) : 0;
            if (utimes(abs_p, tv) != 0) {
                /* Best-effort timestamp update */
                (void)errno;
            }
        }
        if (lstat(abs_p, &st) != 0)
            nfsd_out_u32(out, nfsd_errno_to_nfs(errno));
        else {
            nfsd_out_u32(out, NFS_OK);
            nfsd_out_fattr(out, &st);
        }
        return 1u;
    }

    case NFSPROC_LOOKUP:
        if (!nfsd_in_fh(in, fh) || !nfsd_in_str(in, name, sizeof(name))) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        status = nfsd_child_rel(rel, name, rel2, sizeof(rel2));
        if (status == NFS_OK)
            status = nfsd_resolve_existing(rel2, abs_p, sizeof(abs_p), FALSE);
        if (status == NFS_OK && lstat(abs_p, &st) != 0)
            status = nfsd_errno_to_nfs(errno);
        nfsd_out_u32(out, status);
        if (status == NFS_OK) {
            nfsd_fh_alloc(rel2, fh2);
            nfsd_out_raw(out, fh2, NFSD_FH_SIZE);
            nfsd_out_fattr(out, &st);
        }
        return 1u;

    case NFSPROC_READLINK: {
        char linkbuf[1024];
        ssize_t n;
        if (!nfsd_in_fh(in, fh)) { nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS); return 0u; }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), FALSE);
        if (status != NFS_OK) { nfsd_out_u32(out, status); return 1u; }
        n = readlink(abs_p, linkbuf, sizeof(linkbuf) - 1u);
        if (n < 0) {
            nfsd_out_u32(out, nfsd_errno_to_nfs(errno));
            return 1u;
        }
        nfsd_out_u32(out, NFS_OK);
        nfsd_out_opaque(out, linkbuf, (uint32)n);
        return 1u;
    }

    case NFSPROC_READ: {
        uint32 offset, count, totalcount;
        int fd;
        ssize_t n;
        if (!nfsd_in_fh(in, fh) || !nfsd_in_u32(in, &offset) ||
            !nfsd_in_u32(in, &count) || !nfsd_in_u32(in, &totalcount)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        (void)totalcount;
        if (count > NFSD_MAX_DATA)
            count = NFSD_MAX_DATA;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), FALSE);
        if (status != NFS_OK) { nfsd_out_u32(out, status); return 1u; }
        fd = open(abs_p, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_BINARY);
        if (fd < 0) { nfsd_out_u32(out, nfsd_errno_to_nfs(errno)); return 1u; }
        if (fstat(fd, &st) != 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        if (S_ISDIR(st.st_mode)) {
            close(fd);
            nfsd_out_u32(out, NFSERR_ISDIR);
            return 1u;
        }
        if (!S_ISREG(st.st_mode)) {
            close(fd);
            nfsd_out_u32(out, NFSERR_ACCES);
            return 1u;
        }
        n = pread(fd, nfsd_state.read_buf, count, (off_t)offset);
        if (n < 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        close(fd);
        nfsd_out_u32(out, NFS_OK);
        nfsd_out_fattr(out, &st);
        nfsd_out_opaque(out, nfsd_state.read_buf, (uint32)n);
        return 1u;
    }

    case NFSPROC_WRITE: {
        uint32 beginoff, offset, totalcount, dlen = 0;
        const uint8 *data = NULL;
        int fd;
        ssize_t n;
        if (!nfsd_in_fh(in, fh) || !nfsd_in_u32(in, &beginoff) ||
            !nfsd_in_u32(in, &offset) || !nfsd_in_u32(in, &totalcount) ||
            !nfsd_in_opaque(in, &data, &dlen, NFSD_MAX_DATA)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        (void)beginoff; (void)totalcount;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), FALSE);
        if (status != NFS_OK) { nfsd_out_u32(out, status); return 1u; }
        fd = open(abs_p, O_WRONLY | O_NOFOLLOW | O_NONBLOCK | O_BINARY);
        if (fd < 0) { nfsd_out_u32(out, nfsd_errno_to_nfs(errno)); return 1u; }
        if (fstat(fd, &st) != 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        if (S_ISDIR(st.st_mode)) {
            close(fd);
            nfsd_out_u32(out, NFSERR_ISDIR);
            return 1u;
        }
        if (!S_ISREG(st.st_mode)) {
            close(fd);
            nfsd_out_u32(out, NFSERR_ACCES);
            return 1u;
        }
        n = pwrite(fd, data, dlen, (off_t)offset);
        if (n < 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        if ((uint32)n != dlen) {
            close(fd);
            nfsd_out_u32(out, NFSERR_NOSPC);
            return 1u;
        }
        if (fstat(fd, &st) != 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        close(fd);
        nfsd_out_u32(out, NFS_OK);
        nfsd_out_fattr(out, &st);
        return 1u;
    }

    case NFSPROC_CREATE: {
        uint32 mode, uid, gid, size, at_sec, at_usec, mt_sec, mt_usec;
        int fd;
        if (!nfsd_in_fh(in, fh) || !nfsd_in_str(in, name, sizeof(name)) ||
            !nfsd_in_u32(in, &mode) || !nfsd_in_u32(in, &uid) || !nfsd_in_u32(in, &gid) ||
            !nfsd_in_u32(in, &size) || !nfsd_in_u32(in, &at_sec) || !nfsd_in_u32(in, &at_usec) ||
            !nfsd_in_u32(in, &mt_sec) || !nfsd_in_u32(in, &mt_usec)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        (void)uid; (void)gid; (void)at_sec; (void)at_usec; (void)mt_sec; (void)mt_usec;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        if (nfsd_is_dot_or_dotdot(name)) { nfsd_out_u32(out, NFSERR_EXIST); return 1u; }
        status = nfsd_child_rel(rel, name, rel2, sizeof(rel2));
        if (status == NFS_OK)
            status = nfsd_resolve_existing(rel2, abs_p, sizeof(abs_p), FALSE);
        if (status != NFS_OK) { nfsd_out_u32(out, status); return 1u; }
        fd = open(abs_p, O_CREAT | O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_BINARY,
                  (mode == 0xFFFFFFFFu) ? 0644 : (mode_t)(mode & 0777u));
        if (fd < 0) { nfsd_out_u32(out, nfsd_errno_to_nfs(errno)); return 1u; }
        if (fstat(fd, &st) != 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        if (S_ISDIR(st.st_mode)) {
            close(fd);
            nfsd_out_u32(out, NFSERR_ISDIR);
            return 1u;
        }
        if (!S_ISREG(st.st_mode)) {
            close(fd);
            nfsd_out_u32(out, NFSERR_ACCES);
            return 1u;
        }
        if (size == 0u && ftruncate(fd, 0) != 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        if (fstat(fd, &st) != 0) {
            int e = errno;
            close(fd);
            nfsd_out_u32(out, nfsd_errno_to_nfs(e));
            return 1u;
        }
        close(fd);
        nfsd_fh_alloc(rel2, fh2);
        nfsd_out_u32(out, NFS_OK);
        nfsd_out_raw(out, fh2, NFSD_FH_SIZE);
        nfsd_out_fattr(out, &st);
        return 1u;
    }

    case NFSPROC_REMOVE:
        if (!nfsd_in_fh(in, fh) || !nfsd_in_str(in, name, sizeof(name))) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        if (nfsd_is_dot_or_dotdot(name)) { nfsd_out_u32(out, NFSERR_ACCES); return 1u; }
        status = nfsd_child_rel(rel, name, rel2, sizeof(rel2));
        if (status == NFS_OK)
            status = nfsd_resolve_existing(rel2, abs_p, sizeof(abs_p), FALSE);
        if (status == NFS_OK && unlink(abs_p) != 0)
            status = nfsd_errno_to_nfs(errno);
        if (status == NFS_OK)
            nfsd_fh_invalidate_rel(rel2);
        nfsd_out_u32(out, status);
        return 1u;

    case NFSPROC_RENAME:
        if (!nfsd_in_fh(in, fh) || !nfsd_in_str(in, name, sizeof(name)) ||
            !nfsd_in_fh(in, fh2) || !nfsd_in_str(in, name2, sizeof(name2))) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel)) || !nfsd_fh_lookup(fh2, rel2, sizeof(rel2))) {
            nfsd_out_u32(out, NFSERR_STALE);
            return 1u;
        }
        {
            char src_rel[HOSTFS_MAX_RELPATH], dst_rel[HOSTFS_MAX_RELPATH];
            if (nfsd_is_dot_or_dotdot(name) || nfsd_is_dot_or_dotdot(name2)) {
                nfsd_out_u32(out, NFSERR_ACCES);
                return 1u;
            }
            status = nfsd_child_rel(rel, name, src_rel, sizeof(src_rel));
            if (status == NFS_OK) status = nfsd_child_rel(rel2, name2, dst_rel, sizeof(dst_rel));
            if (status == NFS_OK) status = nfsd_resolve_existing(src_rel, abs_p, sizeof(abs_p), FALSE);
            if (status == NFS_OK) status = nfsd_resolve_existing(dst_rel, abs_p2, sizeof(abs_p2), FALSE);
            if (status == NFS_OK && rename(abs_p, abs_p2) != 0)
                status = nfsd_errno_to_nfs(errno);
            if (status == NFS_OK) {
                nfsd_fh_invalidate_rel(src_rel);
                nfsd_fh_invalidate_rel(dst_rel);
            }
        }
        nfsd_out_u32(out, status);
        return 1u;

    case NFSPROC_LINK:
        if (!nfsd_in_fh(in, fh) || !nfsd_in_fh(in, fh2) || !nfsd_in_str(in, name2, sizeof(name2))) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel)) || !nfsd_fh_lookup(fh2, rel2, sizeof(rel2))) {
            nfsd_out_u32(out, NFSERR_STALE);
            return 1u;
        }
        {
            char dst_rel[HOSTFS_MAX_RELPATH];
            if (nfsd_is_dot_or_dotdot(name2)) {
                nfsd_out_u32(out, NFSERR_ACCES);
                return 1u;
            }
            status = nfsd_child_rel(rel2, name2, dst_rel, sizeof(dst_rel));
            if (status == NFS_OK) status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), FALSE);
            if (status == NFS_OK) {
                if (lstat(abs_p, &st) != 0)
                    status = nfsd_errno_to_nfs(errno);
                else if (S_ISLNK(st.st_mode) || S_ISDIR(st.st_mode))
                    status = NFSERR_ACCES;
            }
            if (status == NFS_OK) status = nfsd_resolve_existing(dst_rel, abs_p2, sizeof(abs_p2), FALSE);
            if (status == NFS_OK && link(abs_p, abs_p2) != 0)
                status = nfsd_errno_to_nfs(errno);
        }
        nfsd_out_u32(out, status);
        return 1u;

    case NFSPROC_SYMLINK: {
        char target[1024];
        uint32 mode, uid, gid, size, at_sec, at_usec, mt_sec, mt_usec;
        if (!nfsd_in_fh(in, fh) || !nfsd_in_str(in, name, sizeof(name)) ||
            !nfsd_in_str(in, target, sizeof(target)) ||
            !nfsd_in_u32(in, &mode) || !nfsd_in_u32(in, &uid) || !nfsd_in_u32(in, &gid) ||
            !nfsd_in_u32(in, &size) || !nfsd_in_u32(in, &at_sec) || !nfsd_in_u32(in, &at_usec) ||
            !nfsd_in_u32(in, &mt_sec) || !nfsd_in_u32(in, &mt_usec)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        (void)mode; (void)uid; (void)gid; (void)size; (void)at_sec; (void)at_usec; (void)mt_sec; (void)mt_usec;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        if (nfsd_is_dot_or_dotdot(name)) { nfsd_out_u32(out, NFSERR_ACCES); return 1u; }
        status = nfsd_child_rel(rel, name, rel2, sizeof(rel2));
        if (status == NFS_OK)
            status = nfsd_resolve_existing(rel2, abs_p, sizeof(abs_p), FALSE);
        if (status == NFS_OK && symlink(target, abs_p) != 0)
            status = nfsd_errno_to_nfs(errno);
        nfsd_out_u32(out, status);
        return 1u;
    }

    case NFSPROC_MKDIR: {
        uint32 mode, uid, gid, size, at_sec, at_usec, mt_sec, mt_usec;
        if (!nfsd_in_fh(in, fh) || !nfsd_in_str(in, name, sizeof(name)) ||
            !nfsd_in_u32(in, &mode) || !nfsd_in_u32(in, &uid) || !nfsd_in_u32(in, &gid) ||
            !nfsd_in_u32(in, &size) || !nfsd_in_u32(in, &at_sec) || !nfsd_in_u32(in, &at_usec) ||
            !nfsd_in_u32(in, &mt_sec) || !nfsd_in_u32(in, &mt_usec)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        (void)uid; (void)gid; (void)size; (void)at_sec; (void)at_usec; (void)mt_sec; (void)mt_usec;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        if (nfsd_is_dot_or_dotdot(name)) { nfsd_out_u32(out, NFSERR_EXIST); return 1u; }
        status = nfsd_child_rel(rel, name, rel2, sizeof(rel2));
        if (status == NFS_OK)
            status = nfsd_resolve_existing(rel2, abs_p, sizeof(abs_p), FALSE);
        if (status == NFS_OK && mkdir(abs_p, (mode == 0xFFFFFFFFu) ? 0755 : (mode_t)(mode & 0777u)) != 0)
            status = nfsd_errno_to_nfs(errno);
        if (status == NFS_OK && lstat(abs_p, &st) != 0)
            status = nfsd_errno_to_nfs(errno);
        nfsd_out_u32(out, status);
        if (status == NFS_OK) {
            nfsd_fh_alloc(rel2, fh2);
            nfsd_out_raw(out, fh2, NFSD_FH_SIZE);
            nfsd_out_fattr(out, &st);
        }
        return 1u;
    }

    case NFSPROC_RMDIR:
        if (!nfsd_in_fh(in, fh) || !nfsd_in_str(in, name, sizeof(name))) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (ro) { nfsd_out_u32(out, NFSERR_ROFS); return 1u; }
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        if (nfsd_is_dot_or_dotdot(name)) { nfsd_out_u32(out, NFSERR_ACCES); return 1u; }
        status = nfsd_child_rel(rel, name, rel2, sizeof(rel2));
        if (status == NFS_OK)
            status = nfsd_resolve_existing(rel2, abs_p, sizeof(abs_p), FALSE);
        if (status == NFS_OK && rmdir(abs_p) != 0)
            status = nfsd_errno_to_nfs(errno);
        if (status == NFS_OK)
            nfsd_fh_invalidate_rel(rel2);
        nfsd_out_u32(out, status);
        return 1u;

    case NFSPROC_READDIR: {
        uint32 cookie = 0, count = 0;
        DIR *dir;
        struct dirent *de;
        uint32 idx = 0u, start_pos;
        t_bool eof = TRUE;
        if (!nfsd_in_fh(in, fh) || !nfsd_in_u32(in, &cookie) || !nfsd_in_u32(in, &count)) {
            nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS);
            return 0u;
        }
        if (count > NFSD_MAX_DATA)
            count = NFSD_MAX_DATA;
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), TRUE);
        if (status != NFS_OK) { nfsd_out_u32(out, status); return 1u; }
        dir = opendir(abs_p);
        if (dir == NULL) { nfsd_out_u32(out, nfsd_errno_to_nfs(errno)); return 1u; }
        nfsd_out_u32(out, NFS_OK);
        start_pos = out->pos;
        while ((de = readdir(dir)) != NULL) {
            uint32 nlen = (uint32)strlen(de->d_name);
            uint32 entry_bytes = 4u + 4u + 4u + nlen + nfsd_xdr_pad(nlen) + 4u;
            uint32 cur_idx = ++idx;
            uint32 fileid;
            if (cur_idx <= cookie)
                continue;
            if (out->pos - start_pos + entry_bytes + 8u > count ||
                out->pos + entry_bytes + 8u > out->cap) {
                eof = FALSE;
                break;
            }
            fileid = (uint32)(de->d_ino & 0xFFFFFFFFu);
            nfsd_out_u32(out, 1u);
            nfsd_out_u32(out, (fileid != 0u) ? fileid : cur_idx);
            nfsd_out_str(out, de->d_name);
            nfsd_out_u32(out, cur_idx);
        }
        closedir(dir);
        nfsd_out_u32(out, 0u);
        nfsd_out_u32(out, eof ? 1u : 0u);
        return 1u;
    }

    case NFSPROC_STATFS: {
        uint32 bsize = 4096u;
        uint32 blocks = 1024u * 1024u, bfree = 512u * 1024u, bavail = 512u * 1024u;
        if (!nfsd_in_fh(in, fh)) { nfsd_out_u32(out, NFSD_RPC_GARBAGE_ARGS); return 0u; }
        nfsd_out_u32(out, NFSD_RPC_SUCCESS);
        if (!nfsd_fh_lookup(fh, rel, sizeof(rel))) { nfsd_out_u32(out, NFSERR_STALE); return 1u; }
        status = nfsd_resolve_existing(rel, abs_p, sizeof(abs_p), TRUE);
        if (status != NFS_OK) { nfsd_out_u32(out, status); return 1u; }
#if !defined(_WIN32)
        {
            struct statvfs sv;
            if (statvfs(abs_p, &sv) == 0 && sv.f_frsize > 0u) {
                uint64_t scale = (uint64_t)sv.f_frsize;
                uint64_t tb = ((uint64_t)sv.f_blocks * scale) / bsize;
                uint64_t tf = ((uint64_t)sv.f_bfree * scale) / bsize;
                uint64_t ta = ((uint64_t)sv.f_bavail * scale) / bsize;
                blocks = (tb > 0x7FFFFFFFULL) ? 0x7FFFFFFFu : (uint32)tb;
                bfree  = (tf > 0x7FFFFFFFULL) ? 0x7FFFFFFFu : (uint32)tf;
                bavail = (ta > 0x7FFFFFFFULL) ? 0x7FFFFFFFu : (uint32)ta;
            }
        }
#endif
        nfsd_out_u32(out, NFS_OK);
        nfsd_out_u32(out, NFSD_MAX_DATA); /* tsize */
        nfsd_out_u32(out, bsize);         /* bsize */
        nfsd_out_u32(out, blocks);
        nfsd_out_u32(out, ro ? 0u : bfree);
        nfsd_out_u32(out, ro ? 0u : bavail);
        return 1u;
    }

    default:
        nfsd_out_u32(out, NFSD_RPC_PROC_UNAVAIL);
        return 0u;
    }
}

/* Fragment and transmit prepared UDP/IPv4/Ethernet reply (no lock held) */
static void nfsd_send_udp_frames(const uint8 guest_mac[6], const uint8 gw_mac[6],
                                 uint32 guest_ip, uint16 ip_id,
                                 const uint8 *ip_payload, uint32 udp_len,
                                 void (*deliver_rx)(const uint8 *frame, uint32 flen))
{
    uint32 off = 0u;

    while (off < udp_len) {
        uint8 frame[NFSD_FRAG_MTU + 14u];
        uint32 chunk = udp_len - off;
        uint16 flags_frag;
        uint16 csum;
        uint32 flen;

        if (chunk > NFSD_IP_MAX_PAYLOAD) {
            chunk = NFSD_IP_MAX_PAYLOAD;
            flags_frag = (uint16)(0x2000u | ((off >> 3) & 0x1FFFu)); /* MF = 1 */
        } else {
            flags_frag = (uint16)((off >> 3) & 0x1FFFu);
        }

        /* Ethernet header */
        memcpy(frame + 0, guest_mac, 6u);
        memcpy(frame + 6, gw_mac, 6u);
        frame[12] = 0x08u;
        frame[13] = 0x00u;

        /* IPv4 header (20 bytes) */
        frame[14] = 0x45u;
        frame[15] = 0x00u;
        nfsd_wr16(frame + 16, (uint16)(20u + chunk));
        nfsd_wr16(frame + 18, ip_id);
        nfsd_wr16(frame + 20, flags_frag);
        frame[22] = 64u;
        frame[23] = 17u; /* UDP */
        frame[24] = 0u;
        frame[25] = 0u;
        nfsd_wr32(frame + 26, NFSD_GW_IP);
        nfsd_wr32(frame + 30, guest_ip);
        csum = nfsd_ip_csum(frame + 14, 20u);
        nfsd_wr16(frame + 24, csum);

        memcpy(frame + 34, ip_payload + off, chunk);
        flen = 34u + chunk;
        if (flen < 60u) {
            memset(frame + flen, 0, 60u - flen);
            flen = 60u;
        }
        deliver_rx(frame, flen);
        off += chunk;
    }
}

/* Process one complete reassembled UDP datagram destined for 10.0.2.2
   (caller holds nfsd_lock). Returns UDP reply length written to out_udp, or 0. */
static uint32 nfsd_process_udp_locked(const uint8 *udp, uint32 udp_len, t_bool ro,
                                      uint8 *out_udp, uint32 out_cap, uint16 *ip_id_out)
{
    uint16 guest_port, gw_port, pkt_udp_len;
    uint32 rpc_len, reply_udp_len;
    NFSD_XDR_IN in;
    NFSD_XDR_OUT out;
    uint32 xid, msg_type, rpcvers, prog, vers, proc;
    uint32 cred_flavor, cred_len, verf_flavor, verf_len;
    const uint8 *tmp;

    if (udp_len < 8u)
        return 0u;
    guest_port = nfsd_rd16(udp + 0);
    gw_port = nfsd_rd16(udp + 2);
    pkt_udp_len = nfsd_rd16(udp + 4);
    if (pkt_udp_len < 8u || pkt_udp_len > udp_len)
        rpc_len = udp_len - 8u;
    else
        rpc_len = pkt_udp_len - 8u;

    in.buf = udp + 8;
    in.len = rpc_len;
    in.pos = 0u;

    out.buf = nfsd_state.reply_buf;
    out.cap = (uint32)sizeof(nfsd_state.reply_buf);
    out.pos = 0u;
    out.err = FALSE;

    if (!nfsd_in_u32(&in, &xid) || !nfsd_in_u32(&in, &msg_type) ||
        msg_type != NFSD_RPC_CALL || !nfsd_in_u32(&in, &rpcvers) ||
        rpcvers != 2u || !nfsd_in_u32(&in, &prog) ||
        !nfsd_in_u32(&in, &vers) || !nfsd_in_u32(&in, &proc))
        return 0u;

    /* Skip credential and verifier opaque bodies */
    if (!nfsd_in_u32(&in, &cred_flavor) || !nfsd_in_opaque(&in, &tmp, &cred_len, 400u) ||
        !nfsd_in_u32(&in, &verf_flavor) || !nfsd_in_opaque(&in, &tmp, &verf_len, 400u))
        return 0u;
    (void)cred_flavor; (void)verf_flavor; (void)verf_len;

    if (nfsd_trace_enabled()) {
        fprintf(stderr, "[NFSD] xid=0x%08x prog=%u vers=%u proc=%u port=%u\n",
                xid, prog, vers, proc, gw_port);
    }

    /* RPC reply header [RFC1057 §9] */
    nfsd_out_u32(&out, xid);
    nfsd_out_u32(&out, NFSD_RPC_REPLY);
    nfsd_out_u32(&out, NFSD_RPC_MSG_ACCEPTED);
    nfsd_out_u32(&out, 0u); /* AUTH_NULL verifier */
    nfsd_out_u32(&out, 0u);

    if (prog == NFSD_PROG_PMAP && gw_port == NFSD_PORT_PMAP)
        (void)nfsd_dispatch_pmap(vers, proc, &in, &out);
    else if (prog == NFSD_PROG_MOUNT && gw_port == NFSD_PORT_MOUNT)
        (void)nfsd_dispatch_mount(vers, proc, &in, &out);
    else if (prog == NFSD_PROG_NFS && gw_port == NFSD_PORT_NFS)
        (void)nfsd_dispatch_nfs(vers, proc, &in, &out, ro);
    else
        nfsd_out_u32(&out, NFSD_RPC_PROG_UNAVAIL);

    if (out.err)
        return 0u;
    reply_udp_len = 8u + out.pos;
    if (reply_udp_len > out_cap)
        return 0u;

    nfsd_wr16(out_udp + 0, gw_port);
    nfsd_wr16(out_udp + 2, guest_port);
    nfsd_wr16(out_udp + 4, (uint16)reply_udp_len);
    nfsd_wr16(out_udp + 6, 0u); /* UDP checksum optional for IPv4 [RFC768] */
    memcpy(out_udp + 8, nfsd_state.reply_buf, out.pos);
    *ip_id_out = ++nfsd_state.tx_ip_id;
    return reply_udp_len;
}

static t_bool nfsd_is_our_port(uint16 port)
{
    return port == NFSD_PORT_PMAP || port == NFSD_PORT_MOUNT || port == NFSD_PORT_NFS;
}

static void nfsd_frag_mark_units(NFSD_FRAG_SLOT *slot, uint32 frag_off, uint32 seg_len)
{
    uint32 u0 = frag_off >> 3;
    uint32 u1 = (frag_off + seg_len + 7u) >> 3;
    uint32 u;
    if (u1 > NFSD_MAX_UDP_PAYLOAD / 8u)
        u1 = NFSD_MAX_UDP_PAYLOAD / 8u;
    for (u = u0; u < u1; u++)
        slot->unit_map[u >> 3] |= (uint8)(1u << (u & 7u));
}

static t_bool nfsd_frag_is_complete(const NFSD_FRAG_SLOT *slot)
{
    uint32 units, u;
    if (!slot->have_total || slot->total_len == 0u)
        return FALSE;
    units = (slot->total_len + 7u) >> 3;
    if (units > NFSD_MAX_UDP_PAYLOAD / 8u)
        return FALSE;
    for (u = 0; u < units; u++) {
        if ((slot->unit_map[u >> 3] & (uint8)(1u << (u & 7u))) == 0u)
            return FALSE;
    }
    return TRUE;
}

/* Intercept TX Ethernet frame; return TRUE if handled locally by HOSTFS NFSv2 */
t_bool mips_nfsd_handle_tx(const uint8 *pkt, uint32 pkt_len,
                           void (*deliver_rx)(const uint8 *frame, uint32 flen))
{
    char root[PATH_MAX];
    t_bool ro = TRUE;
    const uint8 *ip;
    uint32 ihl, ip_total, ip_avail, src_ip, dst_ip;
    uint16 ip_id, flags_frag, frag_off;
    t_bool mf;
    uint8 guest_mac[6], gw_mac[6];
    uint8 udp_reply[NFSD_MAX_UDP_PAYLOAD];
    uint32 reply_udp_len = 0u;
    uint16 reply_ip_id = 0u;

    if (pkt == NULL || deliver_rx == NULL)
        return FALSE;
    if (mips_clip_handle_tx(pkt, pkt_len, deliver_rx))
        return TRUE;
    if (!mips_hostfs_get_root_copy(root, sizeof(root), &ro))
        return FALSE;
    if (pkt_len < 34u || pkt[12] != 0x08u || pkt[13] != 0x00u)
        return FALSE;

    ip = pkt + 14;
    if ((ip[0] >> 4) != 4u)
        return FALSE;
    ihl = (uint32)(ip[0] & 0x0Fu) * 4u;
    if (ihl < 20u || 14u + ihl > pkt_len)
        return FALSE;
    if (ip[9] != 17u) /* UDP */
        return FALSE;
    dst_ip = nfsd_rd32(ip + 16);
    if (dst_ip != NFSD_GW_IP)
        return FALSE;

    ip_total = nfsd_rd16(ip + 2);
    ip_avail = pkt_len - 14u;
    if (ip_total < ihl || ip_total > ip_avail)
        return FALSE;

    src_ip = nfsd_rd32(ip + 12);
    ip_id = nfsd_rd16(ip + 4);
    flags_frag = nfsd_rd16(ip + 6);
    mf = (flags_frag & 0x2000u) != 0u;
    frag_off = (uint16)((flags_frag & 0x1FFFu) << 3);

    /* Unfragmented fast path */
    if (!mf && frag_off == 0u) {
        const uint8 *udp = ip + ihl;
        uint32 udp_len = ip_total - ihl;
        if (udp_len < 8u || !nfsd_is_our_port(nfsd_rd16(udp + 2)))
            return FALSE;
        memcpy(guest_mac, pkt + 6, 6u);
        memcpy(gw_mac, pkt + 0, 6u);

        NFSD_LOCK();
        nfsd_sync_root(root);
        reply_udp_len = nfsd_process_udp_locked(udp, udp_len, ro,
                                                udp_reply, (uint32)sizeof(udp_reply),
                                                &reply_ip_id);
        NFSD_UNLOCK();

        if (reply_udp_len > 0u)
            nfsd_send_udp_frames(guest_mac, gw_mac, src_ip, reply_ip_id,
                                 udp_reply, reply_udp_len, deliver_rx);
        return TRUE;
    }

    /* Fragmented IPv4 UDP packet reassembly (for 8 KB NFSv2 WRITE) */
    {
        uint32 seg_len = ip_total - ihl;
        NFSD_FRAG_SLOT *slot = NULL;
        uint32 i;
        t_bool handled = TRUE;

        if (frag_off == 0u) {
            const uint8 *udp = ip + ihl;
            if (seg_len < 8u || !nfsd_is_our_port(nfsd_rd16(udp + 2)))
                return FALSE;
        }

        NFSD_LOCK();
        nfsd_sync_root(root);
        for (i = 0; i < NFSD_FRAG_SLOTS; i++) {
            if (nfsd_state.frags[i].active &&
                nfsd_state.frags[i].src_ip == src_ip &&
                nfsd_state.frags[i].ip_id == ip_id) {
                slot = &nfsd_state.frags[i];
                break;
            }
        }
        if (frag_off == 0u) {
            if (slot == NULL)
                slot = &nfsd_state.frags[nfsd_state.frag_rr++ % NFSD_FRAG_SLOTS];
            memset(slot, 0, sizeof(*slot));
            slot->active = TRUE;
            slot->src_ip = src_ip;
            slot->ip_id = ip_id;
            memcpy(slot->src_mac, pkt + 6, 6u);
            memcpy(slot->dst_mac, pkt + 0, 6u);
        } else if (slot == NULL) {
            handled = FALSE;
        }

        if (handled) {
            if ((uint32)frag_off >= sizeof(slot->buf) ||
                seg_len > sizeof(slot->buf) - (uint32)frag_off) {
                slot->active = FALSE;
            } else {
                memcpy(slot->buf + frag_off, ip + ihl, seg_len);
                nfsd_frag_mark_units(slot, (uint32)frag_off, seg_len);
                if (!mf) {
                    slot->total_len = (uint32)frag_off + seg_len;
                    slot->have_total = TRUE;
                }
                if (nfsd_frag_is_complete(slot)) {
                    uint8 udp_copy[NFSD_MAX_UDP_PAYLOAD];
                    uint32 total = slot->total_len;
                    memcpy(guest_mac, slot->src_mac, 6u);
                    memcpy(gw_mac, slot->dst_mac, 6u);
                    memcpy(udp_copy, slot->buf, total);
                    slot->active = FALSE;
                    reply_udp_len = nfsd_process_udp_locked(udp_copy, total, ro,
                                                            udp_reply, (uint32)sizeof(udp_reply),
                                                            &reply_ip_id);
                }
            }
        }
        NFSD_UNLOCK();

        if (reply_udp_len > 0u)
            nfsd_send_udp_frames(guest_mac, gw_mac, src_ip, reply_ip_id,
                                 udp_reply, reply_udp_len, deliver_rx);
        return handled;
    }
}
