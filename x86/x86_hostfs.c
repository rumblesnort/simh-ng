/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_hostfs.c: Clean-room paravirtual Host Filesystem (HostFS) device for
 * the SIMH x86 Dual Pentium Pro simulator.
 *
 * Exposes a host directory (ATTACH HOSTFS <dir>) as a live bidirectional
 * drive letter (default Z:\) to MS-DOS and Windows 95 guests via a tiny
 * clean-room NASM TSR (x86/hostfs/hostfs.asm -> HOSTFS.COM) implementing:
 *   - MS-DOS 4.0-7.1 Network Redirector (INT 2Fh AX=11xxh)
 *   - Windows 95 / MS-DOS 7.1 Long File Name API (INT 21h AX=71xxh)
 *   - Deterministic Windows-95-style 8.3 <-> Long File Name translation so
 *     both SFN and LFN callers access host long filenames cleanly.
 *
 * Data-transfer path uses direct linear-address guest RAM access
 * (x86_lin_rd_buf / x86_lin_wr_buf), working transparently in Real Mode
 * (CR0.PG=0), Windows 95 V86 VMs (CR0.PG=1), and flat Protected Mode while
 * keeping ARM64 JIT SMC tracking coherent.
 *
 * References:
 *   - [RBIL]      Ralf Brown's Interrupt List: INT 2Fh AX=1100h-112Eh
 *                 (DOS Network Redirector) and INT 21h AX=71xxh (Win95 LFN)
 *   - [UNDOC-DOS] Schulman et al., "Undocumented DOS" (2nd ed.): SDA, CDS,
 *                 SFT, and Network Redirector contracts
 */

#include "x86_defs.h"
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
#if !defined(_WIN32)
#include <sys/statvfs.h>
#endif
#include <time.h>
#include <unistd.h>
#include <utime.h>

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
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) 0
#endif
#define lstat(p, st) stat ((p), (st))
#define mkdir(p, m) _mkdir (p)
#define fsync(fd) _commit (fd)

static char *hostfs_win32_realpath (const char *path, char *out)
{
    char *p;
    if (_fullpath (out, path, PATH_MAX) == NULL)
        return NULL;
    for (p = out; *p != '\0'; p++) {
        if (*p == '\\')
            *p = '/';
    }
    struct stat st;
    if (stat (out, &st) != 0)
        return NULL;
    return out;
}
#define realpath(p, out) hostfs_win32_realpath ((p), (out))

static ssize_t hostfs_win32_pread (int fd, void *buf, size_t count, int64_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle (fd);
    OVERLAPPED ov;
    DWORD nread = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    if (off < 0) {
        errno = EINVAL;
        return -1;
    }
    memset (&ov, 0, sizeof (ov));
    ov.Offset = (DWORD)((uint64_t)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((uint64_t)off >> 32) & 0xFFFFFFFFu);
    if (!ReadFile (h, buf, (DWORD)count, &nread, &ov)) {
        if (GetLastError () == ERROR_HANDLE_EOF)
            return 0;
        errno = EIO;
        return -1;
    }
    return (ssize_t)nread;
}

static ssize_t hostfs_win32_pwrite (int fd, const void *buf, size_t count, int64_t off)
{
    HANDLE h = (HANDLE)_get_osfhandle (fd);
    OVERLAPPED ov;
    DWORD nwritten = 0;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    if (off < 0) {
        errno = EINVAL;
        return -1;
    }
    memset (&ov, 0, sizeof (ov));
    ov.Offset = (DWORD)((uint64_t)off & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(((uint64_t)off >> 32) & 0xFFFFFFFFu);
    if (!WriteFile (h, buf, (DWORD)count, &nwritten, &ov)) {
        errno = EIO;
        return -1;
    }
    return (ssize_t)nwritten;
}
#define pread(fd, buf, len, off) hostfs_win32_pread ((fd), (buf), (len), (int64_t)(off))
#define pwrite(fd, buf, len, off) hostfs_win32_pwrite ((fd), (buf), (len), (int64_t)(off))
#endif

static t_bool hostfs_query_disk_space (const char *path, t_uint64 *out_total, t_uint64 *out_avail)
{
#if defined(_WIN32)
    ULARGE_INTEGER avail_caller, total_bytes, total_free;
    if (!GetDiskFreeSpaceExA (path, &avail_caller, &total_bytes, &total_free))
        return FALSE;
    *out_total = (t_uint64)total_bytes.QuadPart;
    *out_avail = (t_uint64)avail_caller.QuadPart;
    return TRUE;
#else
    struct statvfs sv;
    if (statvfs (path, &sv) != 0)
        return FALSE;
    t_uint64 bsz = sv.f_frsize ? (t_uint64)sv.f_frsize : (t_uint64)sv.f_bsize;
    *out_total = (t_uint64)sv.f_blocks * bsz;
    *out_avail = (t_uint64)sv.f_bavail * bsz;
    return TRUE;
#endif
}

/* Paravirtual I/O port window (clean-room SIMH HostFS) */
#define HOSTFS_PORT_BASE    0x5640u
#define HOSTFS_PORT_END     0x5647u
#define HOSTFS_PORT_MAGIC   0x5640u /* R (16-bit): 0x4846 ("HF") when attached */
#define HOSTFS_PORT_SEG     0x5642u /* W (16-bit): frame/init block segment */
#define HOSTFS_PORT_OFF     0x5644u /* W (16-bit): frame/init block offset */
#define HOSTFS_PORT_CMD     0x5646u /* W/R (8-bit): doorbell cmd & result */

#define HOSTFS_MAGIC        0x4846u /* "HF" */
#define HOSTFS_SFT_SIG      0x48465301u
#define HOSTFS_SDB_SIG      0x4846u

#define HOSTFS_CMD_INIT     0x00u
#define HOSTFS_CMD_INT2F    0x01u
#define HOSTFS_CMD_INT21LFN 0x02u
#define HOSTFS_CMD_VXD_INIT 0x03u
#define HOSTFS_CMD_VXD_W32  0x04u
#define HOSTFS_CMD_VXD_V86  0x05u
#define HOSTFS_CMD_NT       0x06u

/* Clean-room Windows NT/2000/XP kernel driver protocol (HFS_NT_REQ, 64 bytes) */
#define HFS_NT_MAGIC              0x4E544846u /* "FHTN" */
#define HFS_NT_VERSION            1u
#define HFS_NT_REQ_SIZE           64u
#define HFS_NT_FINFO_SIZE         40u
#define HFS_NT_VOLINFO_SIZE       24u

#define HFS_NT_OP_PING            0u
#define HFS_NT_OP_OPEN            1u
#define HFS_NT_OP_CLOSE           2u
#define HFS_NT_OP_READ            3u
#define HFS_NT_OP_WRITE           4u
#define HFS_NT_OP_QUERY_INFO      5u
#define HFS_NT_OP_SET_INFO        6u
#define HFS_NT_OP_READDIR         7u
#define HFS_NT_OP_QUERY_VOL       8u
#define HFS_NT_OP_FLUSH           9u
#define HFS_NT_OP_TRUNCATE        10u

#define HFS_NT_CAP_READONLY       0x0001u

/* Open dispositions (NT FILE_SUPERSEDE..FILE_OVERWRITE_IF) */
#define HFS_NT_DISP_SUPERSEDE     0u
#define HFS_NT_DISP_OPEN          1u
#define HFS_NT_DISP_CREATE        2u
#define HFS_NT_DISP_OPEN_IF       3u
#define HFS_NT_DISP_OVERWRITE     4u
#define HFS_NT_DISP_OVERWRITE_IF  5u

/* Open flags (req.flags >> 8) */
#define HFS_NT_OF_DIRECTORY       0x0001u
#define HFS_NT_OF_NON_DIR         0x0002u
#define HFS_NT_OF_DELETE_CLOSE    0x0004u
#define HFS_NT_OF_READ            0x0008u
#define HFS_NT_OF_WRITE           0x0010u
#define HFS_NT_OF_TARGET_DIR      0x0020u
#define HFS_NT_RF_RESTART         0x0001u /* req.flags >> 16 for READDIR */

/* NT info sub-ops (SET_INFO req.aux32) */
#define HFS_NT_SET_EOF            1u
#define HFS_NT_SET_DELETE         2u
#define HFS_NT_SET_RENAME         3u
#define HFS_NT_SET_BASIC          4u

/* NT FILE_ATTRIBUTE_* flags */
#define NT_ATTR_READONLY          0x00000001u
#define NT_ATTR_HIDDEN            0x00000002u
#define NT_ATTR_SYSTEM            0x00000004u
#define NT_ATTR_DIRECTORY         0x00000010u
#define NT_ATTR_ARCHIVE           0x00000020u
#define NT_ATTR_NORMAL            0x00000080u

/* NTSTATUS return codes */
#define NT_STATUS_SUCCESS               0x00000000u
#define NT_STATUS_NO_MORE_FILES         0x80000006u
#define NT_STATUS_UNSUCCESSFUL          0xC0000001u
#define NT_STATUS_INVALID_PARAMETER     0xC000000Du
#define NT_STATUS_NO_SUCH_FILE          0xC000000Fu
#define NT_STATUS_END_OF_FILE           0xC0000011u
#define NT_STATUS_ACCESS_DENIED         0xC0000022u
#define NT_STATUS_OBJECT_NAME_INVALID   0xC0000033u
#define NT_STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034u
#define NT_STATUS_OBJECT_NAME_COLLISION 0xC0000035u
#define NT_STATUS_OBJECT_PATH_NOT_FOUND 0xC000003Au
#define NT_STATUS_DISK_FULL             0xC000007Fu
#define NT_STATUS_MEDIA_WRITE_PROTECTED 0xC00000A2u
#define NT_STATUS_FILE_IS_A_DIRECTORY   0xC00000BAu
#define NT_STATUS_NOT_SAME_DEVICE       0xC00000D4u
#define NT_STATUS_DIRECTORY_NOT_EMPTY   0xC0000101u
#define NT_STATUS_NOT_A_DIRECTORY       0xC0000103u
#define NT_STATUS_TOO_MANY_OPENED_FILES 0xC000011Fu
#define NT_STATUS_INVALID_HANDLE        0xC0000008u

/* DOS Swappable Data Area (SDA) offsets, MS-DOS 4.0-7.1 ([UNDOC-DOS], [RBIL]) */
#define SDA_OFF_DTA         0x000Cu /* DWORD far ptr: current DTA */
#define SDA_OFF_PSP         0x0010u /* WORD: current PSP segment */
#define SDA_OFF_CUR_DRV     0x0016u /* BYTE: current default drive (0=A..25=Z) */
#define SDA_OFF_FN1         0x009Eu /* char[128]: canonicalized filename 1 */
#define SDA_OFF_FN2         0x011Eu /* char[128]: canonicalized filename 2 */
#define SDA_OFF_SDB         0x019Eu /* 21 bytes: Search Data Block */
#define SDA_OFF_DIRENT      0x01B3u /* 32 bytes: found FAT directory entry */
#define SDA_OFF_CUR_CDS     0x022Eu /* DWORD far ptr: current CDS entry */
#define SDA_OFF_OPEN_MODE   0x023Au /* WORD: open mode (1116h) */
#define SDA_OFF_SEARCH_ATTR 0x024Du /* BYTE: search/delete attribute */
#define SDA_OFF_EXT_ACTION  0x02DDu /* WORD: extended open action (112Eh) */
#define SDA_OFF_EXT_ATTR    0x02DFu /* WORD: extended open attr (112Eh) */
#define SDA_OFF_EXT_MODE    0x02E1u /* WORD: extended open mode (112Eh) */

/* DOS System File Table (SFT) offsets, MS-DOS 4.0-7.1 ([RBIL] INT 21h/52h) */
#define SFT_OFF_REFCOUNT    0x00u
#define SFT_OFF_OPEN_MODE   0x02u
#define SFT_OFF_ATTR        0x04u
#define SFT_OFF_DEV_INFO    0x05u
#define SFT_OFF_REDIR_SIG   0x07u
#define SFT_OFF_SLOT        0x0Bu
#define SFT_OFF_TIME        0x0Du
#define SFT_OFF_DATE        0x0Fu
#define SFT_OFF_SIZE        0x11u
#define SFT_OFF_POS         0x15u
#define SFT_OFF_FCB_NAME    0x20u

/* DOS file attributes */
#define DOS_ATTR_RO         0x01u
#define DOS_ATTR_HID        0x02u
#define DOS_ATTR_SYS        0x04u
#define DOS_ATTR_VOL        0x08u
#define DOS_ATTR_DIR        0x10u
#define DOS_ATTR_ARCH       0x20u

/* DOS error codes */
#define DOS_ERR_INV_FUNC    0x01u
#define DOS_ERR_FILE_NF     0x02u
#define DOS_ERR_PATH_NF     0x03u
#define DOS_ERR_TOO_MANY    0x04u
#define DOS_ERR_ACCESS      0x05u
#define DOS_ERR_INV_HANDLE  0x06u
#define DOS_ERR_RM_CURDIR   0x10u
#define DOS_ERR_NOT_SAME    0x11u
#define DOS_ERR_NO_MORE     0x12u
#define DOS_ERR_DISK_FULL   0x27u
#define DOS_ERR_FILE_EXISTS 0x50u

/* Limits */
#define HOSTFS_MAX_FILES    64u
#define HOSTFS_MAX_SFN_SRCH 32u
#define HOSTFS_MAX_LFN_SRCH 32u
#define HOSTFS_LFN_HBASE    0x7F00u
#define HOSTFS_DIR_CACHE_SZ 8u

/* Stack frame saved by HOSTFS.COM around OUT 0x5646:
 *   +0  ES, +2 DS, +4 DI, +6 SI, +8 BP, +10 origSP, +12 BX,
 *   +14 DX, +16 CX, +18 AX, +20 retIP, +22 retCS, +24 retFLAGS, +26 stack_arg
 */
typedef struct hostfs_frame {
    uint16 es, ds, di, si, bp, orig_sp, bx, dx, cx, ax;
    uint16 ret_ip, ret_cs, ret_flags, stack_arg;
} HOSTFS_FRAME;

typedef struct hostfs_dir_ent {
    char   lfn[260];
    char   sfn[13];     /* "NAME.EXT" (8.3, uppercase) */
    char   fcb[11];     /* Space-padded 11-byte FCB name */
    uint8  attr;
    uint32 size;
    time_t mtime;
    time_t atime;
    time_t ctime;
} HOSTFS_DIR_ENT;

typedef struct hostfs_dir_list {
    HOSTFS_DIR_ENT *items;
    uint32          count;
    uint32          cap;
} HOSTFS_DIR_LIST;

typedef struct hostfs_file_slot {
    t_bool in_use;
    t_bool closing;
    uint32 refcnt;
    int    fd;
} HOSTFS_FILE_SLOT;

typedef struct hostfs_nt_slot {
    t_bool          in_use;
    t_bool          closing;
    uint32          refcnt;
    int             fd;
    t_bool          is_dir;
    t_bool          delete_on_close;
    t_bool          writable;
    char            host_path[PATH_MAX];
    char            rel_path[260];
    HOSTFS_DIR_LIST dir_list;
    t_bool          dir_loaded;
    char            dir_pat[260];
} HOSTFS_NT_SLOT;

typedef struct hostfs_dir_cache_ent {
    t_bool          valid;
    char            dir_path[PATH_MAX];
    dev_t           dev;
    ino_t           ino;
    time_t          mtime_sec;
    long            mtime_nsec;
    t_uint64        last_use;
    HOSTFS_DIR_LIST list; /* always scanned with include_dots = TRUE */
} HOSTFS_DIR_CACHE_ENT;

typedef struct hostfs_search_slot {
    t_bool          in_use;
    uint32          seq;
    HOSTFS_DIR_LIST list;
    uint32          cursor;
    uint8           attr_mask;
    uint8           attr_must;
    char            pattern[260];
    char            fcb_tmpl[11];
    t_bool          vol_only;
} HOSTFS_SEARCH_SLOT;

typedef struct hostfs_state {
    t_bool   attached;
    t_bool   read_only;
    t_bool   inited;
    t_bool   trace;
    char     root[PATH_MAX];
    char     cwd_rel[260];      /* Relative LFN CWD using '/', "" for root */
    uint8    drive_idx;         /* 0='A', ..., 25='Z' */
    uint8    dos_major;
    uint8    dos_minor;
    uint16   sda_seg, sda_off;
    uint16   cds_seg, cds_off;
    uint16   scratch_seg, scratch_off;
    uint16   frame_seg, frame_off;
    uint32   lin_arg;
    t_bool   vxd_active;
    t_bool   nt_active;
    uint16   last_w32_err;
    uint8    last_result;
    uint32   search_seq;
    HOSTFS_FILE_SLOT   files[HOSTFS_MAX_FILES];
    HOSTFS_NT_SLOT     nt_files[HOSTFS_MAX_FILES];
    HOSTFS_SEARCH_SLOT sfn_srch[HOSTFS_MAX_SFN_SRCH];
    HOSTFS_SEARCH_SLOT lfn_srch[HOSTFS_MAX_LFN_SRCH];
    /* Stats for SHOW HOSTFS STATE */
    t_uint64 int2f_calls;
    t_uint64 lfn_calls;
    t_uint64 w32_lfn_calls;
    t_uint64 nt_calls;
    t_uint64 bytes_read;
    t_uint64 bytes_written;
} HOSTFS_STATE;

static HOSTFS_STATE hfs;
static t_bool hostfs_registered = FALSE;
/* Leaf lock protecting HOSTFS_FILE_SLOT refcnt/closing/fd around unlocked host I/O */
static pthread_mutex_t hostfs_slot_lock = PTHREAD_MUTEX_INITIALIZER;
static HOSTFS_DIR_CACHE_ENT hostfs_dir_cache[HOSTFS_DIR_CACHE_SZ];
static t_uint64 hostfs_dir_cache_tick = 0;

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif
#define HOSTFS_OPEN_SAFE_FLAGS (O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_BINARY)

static void hostfs_dir_cache_invalidate (void)
{
    for (uint32 i = 0; i < HOSTFS_DIR_CACHE_SZ; i++) {
        if (hostfs_dir_cache[i].valid) {
            free (hostfs_dir_cache[i].list.items);
            memset (&hostfs_dir_cache[i], 0, sizeof (hostfs_dir_cache[i]));
        }
    }
}

static void stat_get_mtime_ns (const struct stat *st, time_t *sec, long *nsec)
{
    *sec = st->st_mtime;
#if defined(__APPLE__)
    *nsec = st->st_mtimespec.tv_nsec;
#elif defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
    *nsec = st->st_mtim.tv_nsec;
#else
    *nsec = 0L;
#endif
}

/* =========================================================================
 * Low-level guest linear memory helpers
 * ========================================================================= */

static inline uint32 far_lin (uint16 seg, uint16 off)
{
    return ((uint32)seg << 4) + (uint32)off;
}

static uint8 guest_rd8 (uint32 lin)
{
    uint8 v = 0;
    x86_lin_rd_buf (&x86_cpus[0], lin, &v, 1u);
    return v;
}

static uint16 guest_rd16 (uint32 lin)
{
    uint8 b[2] = { 0, 0 };
    x86_lin_rd_buf (&x86_cpus[0], lin, b, 2u);
    return (uint16)((uint16)b[0] | ((uint16)b[1] << 8));
}

static uint32 guest_rd32 (uint32 lin)
{
    uint8 b[4] = { 0, 0, 0, 0 };
    x86_lin_rd_buf (&x86_cpus[0], lin, b, 4u);
    return (uint32)b[0] | ((uint32)b[1] << 8) |
           ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
}

static void guest_wr8 (uint32 lin, uint8 v)
{
    x86_lin_wr_buf (&x86_cpus[0], lin, &v, 1u);
}

static void guest_wr16 (uint32 lin, uint16 v)
{
    uint8 b[2];
    b[0] = (uint8)(v & 0xFFu);
    b[1] = (uint8)(v >> 8);
    x86_lin_wr_buf (&x86_cpus[0], lin, b, 2u);
}

static void guest_wr32 (uint32 lin, uint32 v)
{
    uint8 b[4];
    b[0] = (uint8)(v & 0xFFu);
    b[1] = (uint8)((v >> 8) & 0xFFu);
    b[2] = (uint8)((v >> 16) & 0xFFu);
    b[3] = (uint8)(v >> 24);
    x86_lin_wr_buf (&x86_cpus[0], lin, b, 4u);
}

static void guest_rd_cstr (uint32 lin, char *dst, size_t max_len)
{
    if (max_len == 0)
        return;
    size_t i;
    for (i = 0; i + 1 < max_len; i++) {
        uint8 c = guest_rd8 (lin + (uint32)i);
        dst[i] = (char)c;
        if (c == 0)
            return;
    }
    dst[max_len - 1] = '\0';
}

static void guest_wr_cstr (uint32 lin, const char *src, size_t max_len)
{
    if (max_len == 0)
        return;
    size_t len = strlen (src);
    if (len >= max_len)
        len = max_len - 1;
    if (len > 0)
        x86_lin_wr_buf (&x86_cpus[0], lin, (const uint8 *)src, (uint32)len);
    guest_wr8 (lin + (uint32)len, 0u);
}

static t_bool read_frame (HOSTFS_FRAME *f)
{
    uint8 raw[28];
    if (!x86_lin_rd_buf (&x86_cpus[0], far_lin (hfs.frame_seg, hfs.frame_off), raw, sizeof (raw)))
        return FALSE;
    uint16 *dst[14] = {
        &f->es, &f->ds, &f->di, &f->si, &f->bp, &f->orig_sp, &f->bx,
        &f->dx, &f->cx, &f->ax, &f->ret_ip, &f->ret_cs, &f->ret_flags, &f->stack_arg
    };
    for (int i = 0; i < 14; i++)
        *dst[i] = (uint16)((uint16)raw[i * 2] | ((uint16)raw[i * 2 + 1] << 8));
    return TRUE;
}

static void write_frame (const HOSTFS_FRAME *f)
{
    /* Write back ES..AX and ret_flags (preserve ret_ip, ret_cs, stack_arg) */
    uint8 raw[26];
    const uint16 vals[13] = {
        f->es, f->ds, f->di, f->si, f->bp, f->orig_sp, f->bx,
        f->dx, f->cx, f->ax, f->ret_ip, f->ret_cs, f->ret_flags
    };
    for (int i = 0; i < 13; i++) {
        raw[i * 2]     = (uint8)(vals[i] & 0xFFu);
        raw[i * 2 + 1] = (uint8)(vals[i] >> 8);
    }
    x86_lin_wr_buf (&x86_cpus[0], far_lin (hfs.frame_seg, hfs.frame_off), raw, sizeof (raw));
}

static inline void frame_ok (HOSTFS_FRAME *f)
{
    f->ret_flags &= (uint16)~FL_CF;
}

static inline void frame_err (HOSTFS_FRAME *f, uint16 err)
{
    f->ax = err;
    f->ret_flags |= (uint16)FL_CF;
}

static uint16 errno_to_dos (int e)
{
    switch (e) {
    case ENOENT:  return DOS_ERR_FILE_NF;
    case ENOTDIR: return DOS_ERR_PATH_NF;
    case EMFILE:
    case ENFILE:  return DOS_ERR_TOO_MANY;
    case EEXIST:  return DOS_ERR_FILE_EXISTS;
    case EXDEV:   return DOS_ERR_NOT_SAME;
    case ENOSPC:
#ifdef EDQUOT
    case EDQUOT:
#endif
                  return DOS_ERR_DISK_FULL;
    case EACCES:
    case EPERM:
    case EROFS:
    case EISDIR:
    case ENOTEMPTY:
    default:      return DOS_ERR_ACCESS;
    }
}

/* =========================================================================
 * Time / Attribute / Bounded Path / 8.3 <-> LFN Utilities
 * ========================================================================= */

static void unix_to_dos_time (time_t t, uint16 *out_time, uint16 *out_date)
{
    struct tm tm_buf;
#if defined(_WIN32)
    struct tm *tm = (localtime_s (&tm_buf, &t) == 0) ? &tm_buf : NULL;
#else
    struct tm *tm = localtime_r (&t, &tm_buf);
#endif
    if (!tm) {
        *out_time = 0u;
        *out_date = 0x0021u; /* 1980-01-01 */
        return;
    }
    int yr = tm->tm_year + 1900;
    if (yr < 1980) yr = 1980;
    if (yr > 2107) yr = 2107;
    *out_time = (uint16)(((tm->tm_hour & 0x1F) << 11) |
                         ((tm->tm_min  & 0x3F) << 5) |
                         ((tm->tm_sec / 2) & 0x1F));
    *out_date = (uint16)((((yr - 1980) & 0x7F) << 9) |
                         (((tm->tm_mon + 1) & 0x0F) << 5) |
                         (tm->tm_mday & 0x1F));
}

static time_t dos_to_unix_time (uint16 dtime, uint16 ddate)
{
    struct tm tm_buf;
    memset (&tm_buf, 0, sizeof (tm_buf));
    tm_buf.tm_year  = ((ddate >> 9) & 0x7F) + 80;
    tm_buf.tm_mon   = ((ddate >> 5) & 0x0F) - 1;
    tm_buf.tm_mday  = (ddate & 0x1F);
    tm_buf.tm_hour  = (dtime >> 11) & 0x1F;
    tm_buf.tm_min   = (dtime >> 5) & 0x3F;
    tm_buf.tm_sec   = (dtime & 0x1F) * 2;
    tm_buf.tm_isdst = -1;
    return mktime (&tm_buf);
}

static t_uint64 unix_to_filetime (time_t t)
{
    /* Windows FILETIME: 100 ns intervals since 1601-01-01 UTC */
    return ((t_uint64)t + 11644473600ULL) * 10000000ULL;
}

static uint8 stat_to_dos_attr (const struct stat *st, const char *name)
{
    uint8 attr = 0u;
    if (S_ISDIR (st->st_mode))
        attr |= DOS_ATTR_DIR;
    else
        attr |= DOS_ATTR_ARCH;
    if ((st->st_mode & 0222u) == 0u || hfs.read_only)
        attr |= DOS_ATTR_RO;
    if (name && name[0] == '.' && name[1] != '\0' &&
        !(name[1] == '.' && name[2] == '\0'))
        attr |= DOS_ATTR_HID;
    return attr;
}

static t_bool path_join (char *dst, size_t dst_sz, const char *a, const char *b)
{
    size_t la = strlen (a);
    size_t lb = strlen (b);
    t_bool need_sep = (la > 0 && a[la - 1] != '/' && lb > 0 && b[0] != '/');
    size_t total = la + (need_sep ? 1u : 0u) + lb;
    if (total + 1u > dst_sz)
        return FALSE;
    memcpy (dst, a, la);
    size_t pos = la;
    if (need_sep)
        dst[pos++] = '/';
    memcpy (dst + pos, b, lb);
    dst[pos + lb] = '\0';
    return TRUE;
}

static t_bool is_valid_83_char (unsigned char c)
{
    if (isalnum (c))
        return TRUE;
    switch (c) {
    case '$': case '%': case '\'': case '-': case '_': case '@':
    case '~': case '`': case '!':  case '(': case ')': case '{':
    case '}': case '^': case '#':  case '&':
        return TRUE;
    default:
        return FALSE;
    }
}

/* Check if a filename is already a valid DOS 8.3 name (case-insensitive) */
static t_bool is_valid_83_name (const char *name)
{
    if (!name || !name[0])
        return FALSE;
    if (strcmp (name, ".") == 0 || strcmp (name, "..") == 0)
        return TRUE;
    const char *dot = strchr (name, '.');
    size_t base_len = dot ? (size_t)(dot - name) : strlen (name);
    if (base_len == 0 || base_len > 8)
        return FALSE;
    for (size_t i = 0; i < base_len; i++) {
        if (!is_valid_83_char ((unsigned char)name[i]))
            return FALSE;
    }
    if (dot) {
        const char *ext = dot + 1;
        if (strchr (ext, '.') != NULL)
            return FALSE;
        size_t ext_len = strlen (ext);
        if (ext_len == 0 || ext_len > 3)
            return FALSE;
        for (size_t i = 0; i < ext_len; i++) {
            if (!is_valid_83_char ((unsigned char)ext[i]))
                return FALSE;
        }
    }
    return TRUE;
}

static void sfn_to_fcb (const char *sfn, char fcb[11])
{
    memset (fcb, ' ', 11);
    if (strcmp (sfn, ".") == 0) {
        fcb[0] = '.';
        return;
    }
    if (strcmp (sfn, "..") == 0) {
        fcb[0] = '.';
        fcb[1] = '.';
        return;
    }
    const char *dot = strchr (sfn, '.');
    size_t blen = dot ? (size_t)(dot - sfn) : strlen (sfn);
    if (blen > 8) blen = 8;
    for (size_t i = 0; i < blen; i++)
        fcb[i] = (char)toupper ((unsigned char)sfn[i]);
    if (dot) {
        const char *ext = dot + 1;
        size_t elen = strlen (ext);
        if (elen > 3) elen = 3;
        for (size_t i = 0; i < elen; i++)
            fcb[8 + i] = (char)toupper ((unsigned char)ext[i]);
    }
}

static int dir_ent_cmp (const void *a, const void *b)
{
    const HOSTFS_DIR_ENT *ea = (const HOSTFS_DIR_ENT *)a;
    const HOSTFS_DIR_ENT *eb = (const HOSTFS_DIR_ENT *)b;
    /* Keep "." and ".." first, then lexicographical by host LFN */
    if (strcmp (ea->lfn, ".") == 0) return -1;
    if (strcmp (eb->lfn, ".") == 0) return 1;
    if (strcmp (ea->lfn, "..") == 0) return -1;
    if (strcmp (eb->lfn, "..") == 0) return 1;
    return strcmp (ea->lfn, eb->lfn);
}

static void dir_list_free (HOSTFS_DIR_LIST *dl)
{
    free (dl->items);
    dl->items = NULL;
    dl->count = 0;
    dl->cap = 0;
}

static t_bool is_regular_or_dir_mode (mode_t m)
{
    return S_ISREG (m) || S_ISDIR (m);
}

static t_bool has_dos_wildcard (const char *s)
{
    return strchr (s, '*') != NULL || strchr (s, '?') != NULL;
}

static uint32 sfn_hash_str (const char *s)
{
    uint32 h = 2166136261u; /* FNV-1a */
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint32)*p;
        h *= 16777619u;
    }
    return h;
}

static void sfn_ht_insert (int32 *ht, uint32 mask, const HOSTFS_DIR_ENT *items, uint32 idx)
{
    uint32 pos = sfn_hash_str (items[idx].sfn) & mask;
    while (ht[pos] >= 0)
        pos = (pos + 1u) & mask;
    ht[pos] = (int32)idx;
}

static t_bool sfn_ht_contains (const int32 *ht, uint32 mask, const HOSTFS_DIR_ENT *items,
                               const char *sfn)
{
    uint32 pos = sfn_hash_str (sfn) & mask;
    while (ht[pos] >= 0) {
        if (strcmp (items[ht[pos]].sfn, sfn) == 0)
            return TRUE;
        pos = (pos + 1u) & mask;
    }
    return FALSE;
}

/*
 * Build a fresh sorted directory listing with collision-free Windows-95-style
 * 8.3 short names (XXXXXX~N.EXT) using an O(n) hash set (no O(m^2*n) scans).
 * Rejects symlinks, FIFOs, sockets, and device nodes via lstat() (F27/F28).
 */
static t_bool hostfs_scan_dir_raw (const char *host_dir, HOSTFS_DIR_LIST *dl)
{
    memset (dl, 0, sizeof (*dl));
    DIR *dp = opendir (host_dir);
    if (!dp)
        return FALSE;

    struct dirent *de;
    while ((de = readdir (dp)) != NULL) {
        const char *nm = de->d_name;
        if (strcmp (nm, ".DS_Store") == 0)
            continue;
        if (strlen (nm) >= 260)
            continue;

        char full[PATH_MAX];
        if (!path_join (full, sizeof (full), host_dir, nm))
            continue;
        struct stat st;
        if (lstat (full, &st) != 0)
            continue;
        if (S_ISLNK (st.st_mode) || !is_regular_or_dir_mode (st.st_mode))
            continue;

        if (dl->count == dl->cap) {
            uint32 ncap = (dl->cap == 0) ? 32u : (dl->cap * 2u);
            HOSTFS_DIR_ENT *ni = (HOSTFS_DIR_ENT *)realloc (dl->items, ncap * sizeof (*ni));
            if (!ni) {
                closedir (dp);
                dir_list_free (dl);
                return FALSE;
            }
            dl->items = ni;
            dl->cap = ncap;
        }
        HOSTFS_DIR_ENT *e = &dl->items[dl->count++];
        memset (e, 0, sizeof (*e));
        strcpy (e->lfn, nm);
        e->attr  = stat_to_dos_attr (&st, nm);
        e->size  = S_ISDIR (st.st_mode) ? 0u :
                   (((int64_t)st.st_size > 0xFFFFFFFFLL) ? 0xFFFFFFFFu : (uint32)st.st_size);
        e->mtime = st.st_mtime;
        e->atime = st.st_atime;
        e->ctime = st.st_ctime;
    }
    closedir (dp);

    if (dl->count > 1)
        qsort (dl->items, dl->count, sizeof (HOSTFS_DIR_ENT), dir_ent_cmp);

    if (dl->count == 0)
        return TRUE;

    /* Open-addressed hash set of assigned SFNs (load factor <= 0.5) */
    uint32 ht_cap = 16u;
    while (ht_cap < dl->count * 2u)
        ht_cap <<= 1;
    uint32 ht_mask = ht_cap - 1u;
    int32 *ht = (int32 *)malloc (ht_cap * sizeof (int32));
    if (!ht) {
        dir_list_free (dl);
        return FALSE;
    }
    for (uint32 i = 0; i < ht_cap; i++)
        ht[i] = -1;

    /* Pass 1: assign exact uppercase 8.3 names to entries already valid 8.3 */
    for (uint32 i = 0; i < dl->count; i++) {
        HOSTFS_DIR_ENT *e = &dl->items[i];
        if (is_valid_83_name (e->lfn)) {
            char cand[13];
            size_t j = 0;
            for (; e->lfn[j] && j < 12; j++)
                cand[j] = (char)toupper ((unsigned char)e->lfn[j]);
            cand[j] = '\0';
            if (!sfn_ht_contains (ht, ht_mask, dl->items, cand)) {
                strcpy (e->sfn, cand);
                sfn_to_fcb (e->sfn, e->fcb);
                sfn_ht_insert (ht, ht_mask, dl->items, i);
            }
        }
    }

    /* Pass 2: synthesize deterministic XXXXXX~N.EXT for remaining entries */
    for (uint32 i = 0; i < dl->count; i++) {
        HOSTFS_DIR_ENT *e = &dl->items[i];
        if (e->sfn[0] != '\0')
            continue;

        const char *last_dot = strrchr (e->lfn, '.');
        if (last_dot == e->lfn)
            last_dot = NULL; /* leading dot only */

        char base[9];
        size_t bl = 0;
        for (const char *p = e->lfn; *p && p != last_dot && bl < 6; p++) {
            unsigned char c = (unsigned char)*p;
            if (c == ' ' || c == '.')
                continue;
            if (is_valid_83_char (c))
                base[bl++] = (char)toupper (c);
            else
                base[bl++] = '_';
        }
        if (bl == 0) {
            base[0] = '_';
            bl = 1;
        }
        base[bl] = '\0';

        char ext[4];
        size_t el = 0;
        if (last_dot) {
            for (const char *p = last_dot + 1; *p && el < 3; p++) {
                unsigned char c = (unsigned char)*p;
                if (c == ' ' || c == '.')
                    continue;
                if (is_valid_83_char (c))
                    ext[el++] = (char)toupper (c);
                else
                    ext[el++] = '_';
            }
        }
        ext[el] = '\0';

        char cand[13];
        for (uint32 num = 1; num <= 999999u; num++) {
            char numbuf[10];
            snprintf (numbuf, sizeof (numbuf), "~%u", (unsigned)num);
            size_t nlen = strlen (numbuf);
            size_t keep = (bl + nlen <= 8) ? bl : (8 - nlen);
            size_t pos = 0;
            memcpy (cand, base, keep);
            pos += keep;
            memcpy (cand + pos, numbuf, nlen);
            pos += nlen;
            if (el > 0) {
                cand[pos++] = '.';
                memcpy (cand + pos, ext, el);
                pos += el;
            }
            cand[pos] = '\0';
            if (!sfn_ht_contains (ht, ht_mask, dl->items, cand)) {
                strcpy (e->sfn, cand);
                sfn_to_fcb (e->sfn, e->fcb);
                sfn_ht_insert (ht, ht_mask, dl->items, i);
                break;
            }
        }
    }

    free (ht);
    return TRUE;
}

static t_bool dir_list_clone_filtered (const HOSTFS_DIR_LIST *src, t_bool include_dots,
                                       HOSTFS_DIR_LIST *dst)
{
    memset (dst, 0, sizeof (*dst));
    if (src->count == 0)
        return TRUE;
    HOSTFS_DIR_ENT *ni = (HOSTFS_DIR_ENT *)malloc (src->count * sizeof (*ni));
    if (!ni)
        return FALSE;
    uint32 n = 0;
    for (uint32 i = 0; i < src->count; i++) {
        const HOSTFS_DIR_ENT *e = &src->items[i];
        if (!include_dots && (strcmp (e->lfn, ".") == 0 || strcmp (e->lfn, "..") == 0))
            continue;
        ni[n++] = *e;
    }
    dst->items = ni;
    dst->count = n;
    dst->cap   = src->count;
    return TRUE;
}

/*
 * Cached directory scan keyed by (path, st_dev, st_ino, mtime_sec, mtime_nsec).
 */
static t_bool hostfs_scan_dir (const char *host_dir, t_bool include_dots, HOSTFS_DIR_LIST *dl)
{
    memset (dl, 0, sizeof (*dl));
    struct stat dst;
    if (lstat (host_dir, &dst) != 0 || !S_ISDIR (dst.st_mode))
        return FALSE;
    time_t msec = 0;
    long mnsec = 0;
    stat_get_mtime_ns (&dst, &msec, &mnsec);

    uint32 victim = 0;
    t_uint64 oldest = (t_uint64)-1;
    for (uint32 i = 0; i < HOSTFS_DIR_CACHE_SZ; i++) {
        HOSTFS_DIR_CACHE_ENT *ce = &hostfs_dir_cache[i];
        if (ce->valid &&
            ce->dev == dst.st_dev &&
            ce->ino == dst.st_ino &&
            ce->mtime_sec == msec &&
            ce->mtime_nsec == mnsec &&
            strcmp (ce->dir_path, host_dir) == 0) {
            ce->last_use = ++hostfs_dir_cache_tick;
            return dir_list_clone_filtered (&ce->list, include_dots, dl);
        }
        if (!ce->valid) {
            victim = i;
            oldest = 0;
        } else if (oldest != 0 && ce->last_use < oldest) {
            oldest = ce->last_use;
            victim = i;
        }
    }

    HOSTFS_DIR_LIST fresh;
    if (!hostfs_scan_dir_raw (host_dir, &fresh))
        return FALSE;

    if (strlen (host_dir) < PATH_MAX) {
        HOSTFS_DIR_CACHE_ENT *ce = &hostfs_dir_cache[victim];
        if (ce->valid)
            dir_list_free (&ce->list);
        ce->valid      = TRUE;
        strcpy (ce->dir_path, host_dir);
        ce->dev        = dst.st_dev;
        ce->ino        = dst.st_ino;
        ce->mtime_sec  = msec;
        ce->mtime_nsec = mnsec;
        ce->last_use   = ++hostfs_dir_cache_tick;
        ce->list       = fresh;
        return dir_list_clone_filtered (&ce->list, include_dots, dl);
    }

    /* Path too long for cache slot: return filtered directly */
    t_bool ok = dir_list_clone_filtered (&fresh, include_dots, dl);
    dir_list_free (&fresh);
    return ok;
}

static t_bool str_ieq (const char *a, const char *b)
{
    while (*a && *b) {
        if (toupper ((unsigned char)*a) != toupper ((unsigned char)*b))
            return FALSE;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Case-insensitive DOS/Win95 wildcard match (handles "*.*" matching dotless names) */
static t_bool lfn_wildcard_match (const char *pat, const char *name)
{
    if (strcmp (pat, "*.*") == 0 || strcmp (pat, "*") == 0)
        return TRUE;
    const char *p = pat, *n = name;
    const char *star_p = NULL, *star_n = NULL;
    while (*n) {
        if (*p == '*') {
            star_p = ++p;
            star_n = n;
        } else if (*p == '?' || toupper ((unsigned char)*p) == toupper ((unsigned char)*n)) {
            p++;
            n++;
        } else if (star_p) {
            p = star_p;
            n = ++star_n;
        } else {
            return FALSE;
        }
    }
    while (*p == '*')
        p++;
    /* DOS quirk: trailing ".*" matches names with no dot */
    if (p[0] == '.' && p[1] == '*' && p[2] == '\0' && strchr (name, '.') == NULL)
        return TRUE;
    return *p == '\0';
}

static t_bool fcb_wildcard_match (const char tmpl[11], const char fcb[11])
{
    for (int i = 0; i < 11; i++) {
        if (tmpl[i] == '?')
            continue;
        if (toupper ((unsigned char)tmpl[i]) != toupper ((unsigned char)fcb[i]))
            return FALSE;
    }
    return TRUE;
}

/*
 * Normalize a guest DOS/Win95 path (absolute "Z:\...", root-relative "\...",
 * or CWD-relative "sub\file") into a clean slash-separated relative path
 * (no leading '/', no '..' escape above root).
 * Returns FALSE if the path belongs to another drive or is a UNC path.
 */
static t_bool guest_path_to_rel (const char *dos_path, t_bool allow_default_drive,
                                 char *out_rel, size_t out_sz)
{
    if (!dos_path)
        return FALSE;
    if (dos_path[0] == '\\' && dos_path[1] == '\\')
        return FALSE; /* UNC path */
    if (dos_path[0] == '/' && dos_path[1] == '/')
        return FALSE;

    const char *p = dos_path;
    if (isalpha ((unsigned char)p[0]) && p[1] == ':') {
        uint8 d = (uint8)(toupper ((unsigned char)p[0]) - 'A');
        if (d != hfs.drive_idx)
            return FALSE;
        p += 2;
    } else if (!allow_default_drive) {
        return FALSE;
    } else {
        uint8 cur_drv = guest_rd8 (far_lin (hfs.sda_seg, (uint16)(hfs.sda_off + SDA_OFF_CUR_DRV)));
        if (cur_drv != hfs.drive_idx)
            return FALSE;
    }

    char combined[520];
    if (*p == '\\' || *p == '/') {
        while (*p == '\\' || *p == '/')
            p++;
        size_t len = strlen (p);
        if (len >= sizeof (combined))
            return FALSE;
        memcpy (combined, p, len + 1);
    } else {
        if (hfs.cwd_rel[0] != '\0') {
            if (!path_join (combined, sizeof (combined), hfs.cwd_rel, p))
                return FALSE;
        } else {
            size_t len = strlen (p);
            if (len >= sizeof (combined))
                return FALSE;
            memcpy (combined, p, len + 1);
        }
    }

    /* Split into path components and collapse '.' and '..' cleanly */
    char *segs[64];
    int nsegs = 0;
    char *q = combined;
    while (*q) {
        while (*q == '\\' || *q == '/')
            q++;
        if (!*q)
            break;
        char *start = q;
        while (*q && *q != '\\' && *q != '/')
            q++;
        if (*q)
            *q++ = '\0';
        if (strcmp (start, ".") == 0)
            continue;
        if (strcmp (start, "..") == 0) {
            if (nsegs > 0)
                nsegs--;
            continue;
        }
        if (nsegs < 64)
            segs[nsegs++] = start;
    }

    out_rel[0] = '\0';
    size_t pos = 0;
    for (int i = 0; i < nsegs; i++) {
        size_t sl = strlen (segs[i]);
        if (pos + (pos ? 1u : 0u) + sl + 1u > out_sz)
            return FALSE;
        if (pos > 0)
            out_rel[pos++] = '/';
        memcpy (out_rel + pos, segs[i], sl);
        pos += sl;
        out_rel[pos] = '\0';
    }
    return TRUE;
}

/*
 * Resolve a relative guest path (each component may be an LFN, case-folded LFN,
 * or synthesized 8.3 short name!) to a real host path under hfs.root.
 * If allow_missing_leaf is TRUE, the final component need not exist yet
 * (returns its real parent dir + exact leaf name for create/mkdir/rename).
 */
static t_bool hostfs_resolve_rel (const char *rel, t_bool allow_missing_leaf,
                                  char *out_host, size_t out_host_sz,
                                  char *out_lfn_rel, size_t out_lfn_sz,
                                  char *out_sfn_rel, size_t out_sfn_sz)
{
    if (!hfs.attached)
        return FALSE;
    size_t rlen = strlen (hfs.root);
    if (rlen + 1u > out_host_sz)
        return FALSE;
    strcpy (out_host, hfs.root);
    if (out_lfn_rel && out_lfn_sz > 0) out_lfn_rel[0] = '\0';
    if (out_sfn_rel && out_sfn_sz > 0) out_sfn_rel[0] = '\0';

    if (!rel || !rel[0])
        return TRUE;

    char tmp[520];
    size_t rl = strlen (rel);
    if (rl >= sizeof (tmp))
        return FALSE;
    memcpy (tmp, rel, rl + 1);

    char *p = tmp;
    while (*p) {
        char *slash = strchr (p, '/');
        t_bool is_leaf = (slash == NULL);
        if (slash)
            *slash = '\0';

        /* Fast path (F30): lstat exact component first to avoid scanning the directory
         * on normal LFN hits. Fall back to cached scan only on miss or when the caller
         * requires a deterministic synthesized 8.3 alias for a non-8.3 name. */
        t_bool need_exact_sfn = (out_sfn_rel != NULL && out_sfn_sz > 0);
        char exact_host[PATH_MAX];
        struct stat est;
        if (path_join (exact_host, sizeof (exact_host), out_host, p) &&
            lstat (exact_host, &est) == 0) {
            if (S_ISLNK (est.st_mode) || !is_regular_or_dir_mode (est.st_mode))
                return FALSE;
            if (!need_exact_sfn || is_valid_83_name (p)) {
                strcpy (out_host, exact_host);
                if (out_lfn_rel && out_lfn_sz > 0) {
                    char nl[260];
                    if (path_join (nl, sizeof (nl), out_lfn_rel, p))
                        strcpy (out_lfn_rel, nl);
                }
                if (need_exact_sfn) {
                    char sfn_comp[13];
                    size_t j = 0;
                    for (; p[j] && j < 12; j++)
                        sfn_comp[j] = (char)toupper ((unsigned char)p[j]);
                    sfn_comp[j] = '\0';
                    char ns[260];
                    if (path_join (ns, sizeof (ns), out_sfn_rel, sfn_comp))
                        strcpy (out_sfn_rel, ns);
                }
                if (is_leaf)
                    break;
                p = slash + 1;
                continue;
            }
        }

        HOSTFS_DIR_LIST dl;
        if (!hostfs_scan_dir (out_host, FALSE, &dl))
            return FALSE;

        const HOSTFS_DIR_ENT *match = NULL;
        /* Prefer exact LFN match, then case-insensitive LFN, then 8.3 SFN */
        for (uint32 i = 0; i < dl.count; i++) {
            if (strcmp (dl.items[i].lfn, p) == 0) {
                match = &dl.items[i];
                break;
            }
        }
        if (!match) {
            for (uint32 i = 0; i < dl.count; i++) {
                if (str_ieq (dl.items[i].lfn, p)) {
                    match = &dl.items[i];
                    break;
                }
            }
        }
        if (!match) {
            for (uint32 i = 0; i < dl.count; i++) {
                if (str_ieq (dl.items[i].sfn, p)) {
                    match = &dl.items[i];
                    break;
                }
            }
        }

        if (match) {
            char next_host[PATH_MAX];
            if (!path_join (next_host, sizeof (next_host), out_host, match->lfn)) {
                dir_list_free (&dl);
                return FALSE;
            }
            strcpy (out_host, next_host);
            if (out_lfn_rel && out_lfn_sz > 0) {
                char nl[260];
                if (path_join (nl, sizeof (nl), out_lfn_rel, match->lfn))
                    strcpy (out_lfn_rel, nl);
            }
            if (out_sfn_rel && out_sfn_sz > 0) {
                char ns[260];
                if (path_join (ns, sizeof (ns), out_sfn_rel, match->sfn))
                    strcpy (out_sfn_rel, ns);
            }
            dir_list_free (&dl);
        } else if (is_leaf && allow_missing_leaf) {
            dir_list_free (&dl);
            char next_host[PATH_MAX];
            if (!path_join (next_host, sizeof (next_host), out_host, p))
                return FALSE;
            strcpy (out_host, next_host);
            if (out_lfn_rel && out_lfn_sz > 0) {
                char nl[260];
                if (path_join (nl, sizeof (nl), out_lfn_rel, p))
                    strcpy (out_lfn_rel, nl);
            }
            if (out_sfn_rel && out_sfn_sz > 0) {
                char ns[260];
                if (path_join (ns, sizeof (ns), out_sfn_rel, p))
                    strcpy (out_sfn_rel, ns);
            }
            return TRUE;
        } else {
            dir_list_free (&dl);
            return FALSE;
        }

        if (is_leaf)
            break;
        p = slash + 1;
    }
    return TRUE;
}

static void rel_to_dos_path (const char *rel, char *out, size_t out_sz)
{
    if (out_sz < 4)
        return;
    out[0] = (char)('A' + hfs.drive_idx);
    out[1] = ':';
    out[2] = '\\';
    out[3] = '\0';
    size_t pos = 3;
    for (const char *p = rel; p && *p && pos + 1 < out_sz; p++)
        out[pos++] = (*p == '/') ? '\\' : *p;
    out[pos] = '\0';
}

static void update_guest_cds_path (const char *sfn_rel)
{
    if (!hfs.inited)
        return;
    char cds_path[67];
    rel_to_dos_path (sfn_rel, cds_path, sizeof (cds_path));
    for (size_t i = 0; cds_path[i]; i++)
        cds_path[i] = (char)toupper ((unsigned char)cds_path[i]);
    uint32 cds_lin = far_lin (hfs.cds_seg, hfs.cds_off);
    guest_wr_cstr (cds_lin, cds_path, 67u);
}

/* =========================================================================
 * Open File & Search Slot Management
 * ========================================================================= */

static void close_all_slots (void)
{
    hostfs_dir_cache_invalidate ();
    pthread_mutex_lock (&hostfs_slot_lock);
    for (uint32 i = 0; i < HOSTFS_MAX_FILES; i++) {
        if (hfs.files[i].in_use) {
            if (hfs.files[i].refcnt == 0) {
                if (hfs.files[i].fd >= 0)
                    close (hfs.files[i].fd);
                hfs.files[i].in_use = FALSE;
                hfs.files[i].closing = FALSE;
                hfs.files[i].fd = -1;
            } else {
                hfs.files[i].closing = TRUE;
            }
        }
        if (hfs.nt_files[i].in_use) {
            if (hfs.nt_files[i].refcnt == 0) {
                if (hfs.nt_files[i].fd >= 0)
                    close (hfs.nt_files[i].fd);
                hfs.nt_files[i].fd = -1;
                if (hfs.nt_files[i].dir_loaded) {
                    dir_list_free (&hfs.nt_files[i].dir_list);
                    hfs.nt_files[i].dir_loaded = FALSE;
                }
                hfs.nt_files[i].in_use = FALSE;
                hfs.nt_files[i].closing = FALSE;
            } else {
                hfs.nt_files[i].closing = TRUE;
            }
        }
    }
    pthread_mutex_unlock (&hostfs_slot_lock);
    for (uint32 i = 0; i < HOSTFS_MAX_SFN_SRCH; i++) {
        dir_list_free (&hfs.sfn_srch[i].list);
        hfs.sfn_srch[i].in_use = FALSE;
    }
    for (uint32 i = 0; i < HOSTFS_MAX_LFN_SRCH; i++) {
        dir_list_free (&hfs.lfn_srch[i].list);
        hfs.lfn_srch[i].in_use = FALSE;
    }
}

static int alloc_file_slot (void)
{
    int res = -1;
    pthread_mutex_lock (&hostfs_slot_lock);
    for (uint32 i = 0; i < HOSTFS_MAX_FILES; i++) {
        if (!hfs.files[i].in_use) {
            res = (int)i;
            break;
        }
    }
    pthread_mutex_unlock (&hostfs_slot_lock);
    return res;
}

static int slot_acquire_fd (int slot)
{
    int fd = -1;
    pthread_mutex_lock (&hostfs_slot_lock);
    if (slot >= 0 && (uint32)slot < HOSTFS_MAX_FILES &&
        hfs.files[slot].in_use && !hfs.files[slot].closing && hfs.files[slot].fd >= 0) {
        hfs.files[slot].refcnt++;
        fd = hfs.files[slot].fd;
    }
    pthread_mutex_unlock (&hostfs_slot_lock);
    return fd;
}

static void slot_release_fd (int slot)
{
    int to_close = -1;
    pthread_mutex_lock (&hostfs_slot_lock);
    if (slot >= 0 && (uint32)slot < HOSTFS_MAX_FILES && hfs.files[slot].refcnt > 0) {
        hfs.files[slot].refcnt--;
        if (hfs.files[slot].refcnt == 0 && hfs.files[slot].closing) {
            to_close = hfs.files[slot].fd;
            hfs.files[slot].fd = -1;
            hfs.files[slot].in_use = FALSE;
            hfs.files[slot].closing = FALSE;
        }
    }
    pthread_mutex_unlock (&hostfs_slot_lock);
    if (to_close >= 0)
        close (to_close);
}

static t_bool hostfs_safe_rename (const char *hsrc, const char *hdst, uint16 *out_err)
{
    struct stat src_st, dst_st;
    if (lstat (hsrc, &src_st) != 0) {
        *out_err = errno_to_dos (errno);
        return FALSE;
    }
    if (S_ISLNK (src_st.st_mode) || !is_regular_or_dir_mode (src_st.st_mode)) {
        *out_err = DOS_ERR_ACCESS;
        return FALSE;
    }
    /* DOS rename must not silently overwrite an existing distinct destination.
     * Allow case-only rename of the same inode on case-insensitive filesystems. */
    if (lstat (hdst, &dst_st) == 0) {
        if (src_st.st_dev != dst_st.st_dev || src_st.st_ino != dst_st.st_ino) {
            *out_err = DOS_ERR_ACCESS;
            return FALSE;
        }
    }
    if (rename (hsrc, hdst) != 0) {
        *out_err = errno_to_dos (errno);
        return FALSE;
    }
    hostfs_dir_cache_invalidate ();
    return TRUE;
}

static int alloc_search_slot (HOSTFS_SEARCH_SLOT *pool, uint32 cap)
{
    int oldest = 0;
    uint32 oldest_seq = 0xFFFFFFFFu;
    for (uint32 i = 0; i < cap; i++) {
        if (!pool[i].in_use)
            return (int)i;
        if (pool[i].seq < oldest_seq) {
            oldest_seq = pool[i].seq;
            oldest = (int)i;
        }
    }
    dir_list_free (&pool[oldest].list);
    pool[oldest].in_use = FALSE;
    return oldest;
}

static t_bool sft_is_ours (uint32 sft_lin, int *out_slot)
{
    uint16 dev_info = guest_rd16 (sft_lin + SFT_OFF_DEV_INFO);
    uint32 sig      = guest_rd32 (sft_lin + SFT_OFF_REDIR_SIG);
    if (!(dev_info & 0x8000u) || (dev_info & 0x3Fu) != hfs.drive_idx || sig != HOSTFS_SFT_SIG)
        return FALSE;
    uint16 slot = guest_rd16 (sft_lin + SFT_OFF_SLOT);
    if (slot >= HOSTFS_MAX_FILES || !hfs.files[slot].in_use)
        return FALSE;
    if (out_slot)
        *out_slot = (int)slot;
    return TRUE;
}

static void fill_sft (uint32 sft_lin, int slot, uint16 open_mode,
                      const struct stat *st, const char *sfn_leaf)
{
    uint16 dt, dd;
    unix_to_dos_time (st->st_mtime, &dt, &dd);
    uint32 fsize = ((int64_t)st->st_size > 0xFFFFFFFFLL) ? 0xFFFFFFFFu : (uint32)st->st_size;
    uint8 attr = stat_to_dos_attr (st, sfn_leaf);
    char fcb[11];
    sfn_to_fcb (sfn_leaf, fcb);

    guest_wr16 (sft_lin + SFT_OFF_OPEN_MODE, (uint16)(open_mode & 0x7Fu));
    guest_wr8  (sft_lin + SFT_OFF_ATTR, attr);
    guest_wr16 (sft_lin + SFT_OFF_DEV_INFO, (uint16)(0x8000u | (hfs.drive_idx & 0x3Fu)));
    guest_wr32 (sft_lin + SFT_OFF_REDIR_SIG, HOSTFS_SFT_SIG);
    guest_wr16 (sft_lin + SFT_OFF_SLOT, (uint16)slot);
    guest_wr16 (sft_lin + SFT_OFF_TIME, dt);
    guest_wr16 (sft_lin + SFT_OFF_DATE, dd);
    guest_wr32 (sft_lin + SFT_OFF_SIZE, fsize);
    guest_wr32 (sft_lin + SFT_OFF_POS, 0u);
    x86_lin_wr_buf (&x86_cpus[0], sft_lin + SFT_OFF_FCB_NAME, (const uint8 *)fcb, 11u);
}

static void fill_sfn_dirent (uint32 dirent_lin, const HOSTFS_DIR_ENT *e)
{
    uint8 buf[32];
    memset (buf, 0, sizeof (buf));
    memcpy (buf, e->fcb, 11u);
    buf[11] = e->attr;
    uint16 dt, dd;
    unix_to_dos_time (e->mtime, &dt, &dd);
    buf[22] = (uint8)(dt & 0xFFu);
    buf[23] = (uint8)(dt >> 8);
    buf[24] = (uint8)(dd & 0xFFu);
    buf[25] = (uint8)(dd >> 8);
    buf[28] = (uint8)(e->size & 0xFFu);
    buf[29] = (uint8)((e->size >> 8) & 0xFFu);
    buf[30] = (uint8)((e->size >> 16) & 0xFFu);
    buf[31] = (uint8)(e->size >> 24);
    x86_lin_wr_buf (&x86_cpus[0], dirent_lin, buf, 32u);
}

static void fill_win32_find_data (uint32 dst_lin, const HOSTFS_DIR_ENT *e, uint16 dt_fmt)
{
    uint8 buf[318];
    memset (buf, 0, sizeof (buf));
    buf[0] = e->attr;

    if (dt_fmt == 1u) {
        /* DOS time/date format in low DWORD of each 8-byte timestamp */
        uint16 ct, cd, at, ad, mt, md;
        unix_to_dos_time (e->ctime, &ct, &cd);
        unix_to_dos_time (e->atime, &at, &ad);
        unix_to_dos_time (e->mtime, &mt, &md);
        uint32 cv = (uint32)ct | ((uint32)cd << 16);
        uint32 av = (uint32)at | ((uint32)ad << 16);
        uint32 mv = (uint32)mt | ((uint32)md << 16);
        for (int i = 0; i < 4; i++) {
            buf[0x04 + i] = (uint8)((cv >> (i * 8)) & 0xFFu);
            buf[0x0C + i] = (uint8)((av >> (i * 8)) & 0xFFu);
            buf[0x14 + i] = (uint8)((mv >> (i * 8)) & 0xFFu);
        }
    } else {
        /* 64-bit Windows FILETIME (100ns since 1601-01-01) */
        t_uint64 cf = unix_to_filetime (e->ctime);
        t_uint64 af = unix_to_filetime (e->atime);
        t_uint64 mf = unix_to_filetime (e->mtime);
        for (int i = 0; i < 8; i++) {
            buf[0x04 + i] = (uint8)((cf >> (i * 8)) & 0xFFu);
            buf[0x0C + i] = (uint8)((af >> (i * 8)) & 0xFFu);
            buf[0x14 + i] = (uint8)((mf >> (i * 8)) & 0xFFu);
        }
    }

    /* File size high (+0x1C = 0) and low (+0x20) */
    buf[0x20] = (uint8)(e->size & 0xFFu);
    buf[0x21] = (uint8)((e->size >> 8) & 0xFFu);
    buf[0x22] = (uint8)((e->size >> 16) & 0xFFu);
    buf[0x23] = (uint8)(e->size >> 24);

    /* Full Long File Name at +0x2C (260 bytes) */
    size_t ll = strlen (e->lfn);
    if (ll > 259) ll = 259;
    memcpy (buf + 0x2C, e->lfn, ll);
    buf[0x2C + ll] = '\0';

    /* Alternate 8.3 Short Name at +0x130 (14 bytes); empty if LFN == SFN */
    if (!str_ieq (e->lfn, e->sfn)) {
        size_t sl = strlen (e->sfn);
        if (sl > 13) sl = 13;
        memcpy (buf + 0x130, e->sfn, sl);
        buf[0x130 + sl] = '\0';
    }

    x86_lin_wr_buf (&x86_cpus[0], dst_lin, buf, sizeof (buf));
}

/* Check DOS FindFirst/FindNext attribute filter */
static t_bool attr_matches (uint8 ent_attr, uint8 allow_mask, uint8 must_mask)
{
    uint8 special = ent_attr & (DOS_ATTR_HID | DOS_ATTR_SYS | DOS_ATTR_VOL | DOS_ATTR_DIR);
    if ((special & (uint8)~allow_mask) != 0u)
        return FALSE;
    if ((ent_attr & must_mask) != must_mask)
        return FALSE;
    return TRUE;
}

/* Split relative path into parent dir relative path + leaf name */
static void split_rel_parent_leaf (const char *rel, char *parent, size_t psz,
                                   char *leaf, size_t lsz)
{
    const char *slash = strrchr (rel, '/');
    if (!slash) {
        parent[0] = '\0';
        size_t ll = strlen (rel);
        if (ll >= lsz) ll = lsz - 1;
        memcpy (leaf, rel, ll);
        leaf[ll] = '\0';
    } else {
        size_t pl = (size_t)(slash - rel);
        if (pl >= psz) pl = psz - 1;
        memcpy (parent, rel, pl);
        parent[pl] = '\0';
        size_t ll = strlen (slash + 1);
        if (ll >= lsz) ll = lsz - 1;
        memcpy (leaf, slash + 1, ll);
        leaf[ll] = '\0';
    }
}

/* =========================================================================
 * INT 2Fh AX=11xxh Network Redirector Dispatcher ([RBIL], [UNDOC-DOS])
 * ========================================================================= */

static uint8 handle_int2f (void)
{
    if (!hfs.attached || !hfs.inited)
        return 0u;

    HOSTFS_FRAME f;
    if (!read_frame (&f))
        return 0u;

    uint8 fn = (uint8)(f.ax & 0xFFu);
    uint32 sda_lin = far_lin (hfs.sda_seg, hfs.sda_off);
    uint32 sft_lin = far_lin (f.es, f.di);

    if (fn == 0x00u) {
        /* 1100h: Installation check -> AL = 0xFF */
        f.ax = (uint16)((f.ax & 0xFF00u) | 0x00FFu);
        frame_ok (&f);
        write_frame (&f);
        return 1u;
    }

    if (fn == 0x20u) {
        /* 1120h: Flush all disk buffers -> flush ours outside x86_io_lock and chain */
        for (uint32 i = 0; i < HOSTFS_MAX_FILES; i++) {
            int fd = slot_acquire_fd ((int)i);
            if (fd >= 0) {
                x86_io_lock_release ();
                fsync (fd);
                x86_io_lock_acquire ();
                slot_release_fd ((int)i);
            }
        }
        return 0u;
    }

    if (fn == 0x1Du || fn == 0x22u || fn == 0x23u) {
        /* 111Dh close-all, 1122h process-end, 1123h qualify-name -> let DOS handle/chain */
        return 0u;
    }

    /* SFT-based calls: verify SFT ownership before claiming */
    if (fn == 0x06u || fn == 0x07u || fn == 0x08u || fn == 0x09u ||
        fn == 0x0Au || fn == 0x0Bu || fn == 0x21u) {
        int slot = -1;
        if (!sft_is_ours (sft_lin, &slot))
            return 0u;

        hfs.int2f_calls++;
        int fd = hfs.files[slot].fd;

        switch (fn) {
        case 0x06u: { /* Close remote file */
            uint16 refc = guest_rd16 (sft_lin + SFT_OFF_REFCOUNT);
            if (refc > 0) {
                refc--;
                guest_wr16 (sft_lin + SFT_OFF_REFCOUNT, refc);
            }
            if (refc == 0) {
                int to_close = -1;
                pthread_mutex_lock (&hostfs_slot_lock);
                if (hfs.files[slot].in_use) {
                    if (hfs.files[slot].refcnt == 0) {
                        to_close = hfs.files[slot].fd;
                        hfs.files[slot].fd = -1;
                        hfs.files[slot].in_use = FALSE;
                        hfs.files[slot].closing = FALSE;
                    } else {
                        hfs.files[slot].closing = TRUE;
                    }
                }
                pthread_mutex_unlock (&hostfs_slot_lock);
                if (to_close >= 0)
                    close (to_close);
                guest_wr32 (sft_lin + SFT_OFF_REDIR_SIG, 0u);
            }
            frame_ok (&f);
            break;
        }
        case 0x07u: { /* Commit/Flush remote file (outside x86_io_lock) */
            int afd = slot_acquire_fd (slot);
            if (afd >= 0) {
                x86_io_lock_release ();
                fsync (afd);
                x86_io_lock_acquire ();
                slot_release_fd (slot);
            }
            frame_ok (&f);
            break;
        }
        case 0x08u: { /* Read from remote file (CX bytes -> SDA.DTA) */
            uint32 pos = guest_rd32 (sft_lin + SFT_OFF_POS);
            uint16 dta_off = guest_rd16 (sda_lin + SDA_OFF_DTA);
            uint16 dta_seg = guest_rd16 (sda_lin + SDA_OFF_DTA + 2u);
            uint32 dta_lin = far_lin (dta_seg, dta_off);
            uint32 want = f.cx;
            uint32 total = 0;

            if (want > 0) {
                int afd = slot_acquire_fd (slot);
                if (afd < 0) {
                    frame_err (&f, DOS_ERR_INV_HANDLE);
                    break;
                }
                uint8 buf[4096];
                while (total < want) {
                    uint32 chunk = want - total;
                    if (chunk > sizeof (buf))
                        chunk = sizeof (buf);
                    x86_io_lock_release ();
                    ssize_t nr = pread (afd, buf, chunk, (off_t)(pos + total));
                    int saved_err = errno;
                    x86_io_lock_acquire ();
                    if (nr < 0) {
                        slot_release_fd (slot);
                        frame_err (&f, errno_to_dos (saved_err));
                        write_frame (&f);
                        return 1u;
                    }
                    if (nr == 0)
                        break;
                    if (!x86_lin_wr_buf (&x86_cpus[0], dta_lin + total, buf, (uint32)nr)) {
                        slot_release_fd (slot);
                        frame_err (&f, DOS_ERR_ACCESS);
                        write_frame (&f);
                        return 1u;
                    }
                    total += (uint32)nr;
                }
                slot_release_fd (slot);
                guest_wr32 (sft_lin + SFT_OFF_POS, pos + total);
                hfs.bytes_read += total;
            }
            f.cx = (uint16)total;
            frame_ok (&f);
            break;
        }
        case 0x09u: { /* Write to remote file (CX bytes from SDA.DTA; CX=0 truncates) */
            if (hfs.read_only) {
                frame_err (&f, DOS_ERR_ACCESS);
                break;
            }
            uint32 pos  = guest_rd32 (sft_lin + SFT_OFF_POS);
            uint32 size = guest_rd32 (sft_lin + SFT_OFF_SIZE);
            uint16 dta_off = guest_rd16 (sda_lin + SDA_OFF_DTA);
            uint16 dta_seg = guest_rd16 (sda_lin + SDA_OFF_DTA + 2u);
            uint32 dta_lin = far_lin (dta_seg, dta_off);
            uint32 want = f.cx;
            int afd = slot_acquire_fd (slot);
            if (afd < 0) {
                frame_err (&f, DOS_ERR_INV_HANDLE);
                break;
            }

            if (want == 0) {
                x86_io_lock_release ();
                int rc = ftruncate (afd, (off_t)pos);
                int saved_err = errno;
                x86_io_lock_acquire ();
                slot_release_fd (slot);
                if (rc != 0) {
                    frame_err (&f, errno_to_dos (saved_err));
                    break;
                }
                guest_wr32 (sft_lin + SFT_OFF_SIZE, pos);
                f.cx = 0;
                frame_ok (&f);
                break;
            }

            uint8 buf[4096];
            uint32 total = 0;
            while (total < want) {
                uint32 chunk = want - total;
                if (chunk > sizeof (buf))
                    chunk = sizeof (buf);
                if (!x86_lin_rd_buf (&x86_cpus[0], dta_lin + total, buf, chunk)) {
                    slot_release_fd (slot);
                    frame_err (&f, DOS_ERR_ACCESS);
                    write_frame (&f);
                    return 1u;
                }
                x86_io_lock_release ();
                ssize_t nw = pwrite (afd, buf, chunk, (off_t)(pos + total));
                int saved_err = errno;
                x86_io_lock_acquire ();
                if (nw < 0) {
                    slot_release_fd (slot);
                    frame_err (&f, errno_to_dos (saved_err));
                    write_frame (&f);
                    return 1u;
                }
                total += (uint32)nw;
                if ((uint32)nw < chunk)
                    break;
            }
            slot_release_fd (slot);
            pos += total;
            guest_wr32 (sft_lin + SFT_OFF_POS, pos);
            if (pos > size)
                guest_wr32 (sft_lin + SFT_OFF_SIZE, pos);
            hfs.bytes_written += total;
            f.cx = (uint16)total;
            frame_ok (&f);
            break;
        }
        case 0x0Au: /* Lock region */
        case 0x0Bu: /* Unlock region */
            frame_ok (&f);
            break;

        case 0x21u: { /* Seek from end (CX:DX = signed 32-bit offset) */
            struct stat st;
            uint32 size = guest_rd32 (sft_lin + SFT_OFF_SIZE);
            if (fstat (fd, &st) == 0 && (int64_t)st.st_size <= 0xFFFFFFFFLL) {
                size = (uint32)st.st_size;
                guest_wr32 (sft_lin + SFT_OFF_SIZE, size);
            }
            int32 rel_off = (int32)(((uint32)f.cx << 16) | (uint32)f.dx);
            t_int64 npos = (t_int64)size + (t_int64)rel_off;
            if (npos < 0) npos = 0;
            if (npos > 0xFFFFFFFFLL) npos = 0xFFFFFFFFLL;
            uint32 upos = (uint32)npos;
            guest_wr32 (sft_lin + SFT_OFF_POS, upos);
            f.dx = (uint16)(upos >> 16);
            f.ax = (uint16)(upos & 0xFFFFu);
            frame_ok (&f);
            break;
        }
        }
        write_frame (&f);
        return 1u;
    }

    /* 110Ch: Get Disk Space (ES:DI = CDS) */
    if (fn == 0x0Cu) {
        char cds_head[3];
        guest_rd_cstr (sft_lin, cds_head, sizeof (cds_head));
        if (toupper ((unsigned char)cds_head[0]) != ('A' + hfs.drive_idx) || cds_head[1] != ':')
            return 0u;
        hfs.int2f_calls++;
        t_uint64 total_bytes = 0, avail_bytes = 0;
        uint32 total_cl = 32768u;
        uint32 free_cl  = 16384u;
        if (hostfs_query_disk_space (hfs.root, &total_bytes, &avail_bytes)) {
            t_uint64 tot = total_bytes / 32768ULL;
            t_uint64 av  = avail_bytes / 32768ULL;
            /* Cap below 65535 clusters (32 KB clusters = ~2 GB max for 16-bit DOS) */
            if (tot > 65500ULL) tot = 65500ULL;
            if (av > tot) av = tot;
            total_cl = (uint32)tot;
            free_cl  = (uint32)av;
        }
        f.ax = 64u;             /* sectors per cluster */
        f.bx = (uint16)total_cl;
        f.cx = 512u;            /* bytes per sector */
        f.dx = (uint16)free_cl;
        frame_ok (&f);
        write_frame (&f);
        return 1u;
    }

    /* 111Ch: Find Next (SDB at SDA+0x19E) */
    if (fn == 0x1Cu) {
        uint32 sdb_lin = sda_lin + SDA_OFF_SDB;
        uint8 drv_byte = guest_rd8 (sdb_lin);
        uint16 sig     = guest_rd16 (sdb_lin + 0x11u);
        if (drv_byte != (uint8)(0x80u | hfs.drive_idx) || sig != HOSTFS_SDB_SIG)
            return 0u;
        hfs.int2f_calls++;
        uint16 sidx = guest_rd16 (sdb_lin + 0x0Fu);
        if (sidx >= HOSTFS_MAX_SFN_SRCH || !hfs.sfn_srch[sidx].in_use) {
            frame_err (&f, DOS_ERR_NO_MORE);
            write_frame (&f);
            return 1u;
        }
        HOSTFS_SEARCH_SLOT *ss = &hfs.sfn_srch[sidx];
        t_bool found = FALSE;
        while (ss->cursor < ss->list.count) {
            const HOSTFS_DIR_ENT *e = &ss->list.items[ss->cursor++];
            if (attr_matches (e->attr, ss->attr_mask, 0u) &&
                fcb_wildcard_match (ss->fcb_tmpl, e->fcb)) {
                fill_sfn_dirent (sda_lin + SDA_OFF_DIRENT, e);
                guest_wr16 (sdb_lin + 0x0Du, (uint16)ss->cursor);
                found = TRUE;
                break;
            }
        }
        if (found) {
            frame_ok (&f);
        } else {
            dir_list_free (&ss->list);
            ss->in_use = FALSE;
            frame_err (&f, DOS_ERR_NO_MORE);
        }
        write_frame (&f);
        return 1u;
    }

    /* FN1-based calls: verify FN1 is on our drive */
    char fn1[128];
    guest_rd_cstr (sda_lin + SDA_OFF_FN1, fn1, sizeof (fn1));
    char rel1[260];
    if (!guest_path_to_rel (fn1, FALSE, rel1, sizeof (rel1)))
        return 0u;

    hfs.int2f_calls++;
    if (hfs.trace)
        fprintf (stderr, "[HOSTFS] INT2F %04X fn1='%s' rel='%s'\n", f.ax, fn1, rel1);

    switch (fn) {
    case 0x01u: { /* RMDIR */
        if (hfs.read_only) { frame_err (&f, DOS_ERR_ACCESS); break; }
        if (rel1[0] == '\0') { frame_err (&f, DOS_ERR_RM_CURDIR); break; }
        char hpath[PATH_MAX];
        if (!hostfs_resolve_rel (rel1, FALSE, hpath, sizeof (hpath), NULL, 0, NULL, 0)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        if (rmdir (hpath) != 0)
            frame_err (&f, errno_to_dos (errno));
        else {
            hostfs_dir_cache_invalidate ();
            frame_ok (&f);
        }
        break;
    }
    case 0x03u: { /* MKDIR */
        if (hfs.read_only) { frame_err (&f, DOS_ERR_ACCESS); break; }
        char hpath[PATH_MAX];
        if (!hostfs_resolve_rel (rel1, TRUE, hpath, sizeof (hpath), NULL, 0, NULL, 0)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        if (mkdir (hpath, 0755) != 0)
            frame_err (&f, (errno == EEXIST) ? DOS_ERR_ACCESS : errno_to_dos (errno));
        else {
            hostfs_dir_cache_invalidate ();
            frame_ok (&f);
        }
        break;
    }
    case 0x05u: { /* CHDIR */
        char hpath[PATH_MAX], lfn_rel[260], sfn_rel[260];
        if (!hostfs_resolve_rel (rel1, FALSE, hpath, sizeof (hpath),
                                 lfn_rel, sizeof (lfn_rel), sfn_rel, sizeof (sfn_rel))) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        struct stat st;
        if (lstat (hpath, &st) != 0 || !S_ISDIR (st.st_mode)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        strcpy (hfs.cwd_rel, lfn_rel);
        update_guest_cds_path (sfn_rel);
        frame_ok (&f);
        break;
    }
    case 0x0Eu: { /* Set File Attributes (stack_arg = new attr) */
        if (hfs.read_only) { frame_err (&f, DOS_ERR_ACCESS); break; }
        char hpath[PATH_MAX];
        if (!hostfs_resolve_rel (rel1, FALSE, hpath, sizeof (hpath), NULL, 0, NULL, 0)) {
            frame_err (&f, DOS_ERR_FILE_NF);
            break;
        }
        struct stat st;
        if (lstat (hpath, &st) != 0 || !is_regular_or_dir_mode (st.st_mode)) {
            frame_err (&f, DOS_ERR_ACCESS);
            break;
        }
        mode_t m = st.st_mode;
        if (f.stack_arg & DOS_ATTR_RO)
            m &= (mode_t)~0222u;
        else
            m |= 0200u;
        if (!S_ISDIR (st.st_mode))
            chmod (hpath, m);
        hostfs_dir_cache_invalidate ();
        frame_ok (&f);
        break;
    }
    case 0x0Fu: { /* Get File Attributes */
        char hpath[PATH_MAX], lfn_rel[260];
        if (!hostfs_resolve_rel (rel1, FALSE, hpath, sizeof (hpath),
                                 lfn_rel, sizeof (lfn_rel), NULL, 0)) {
            frame_err (&f, DOS_ERR_FILE_NF);
            break;
        }
        struct stat st;
        if (lstat (hpath, &st) != 0 || !is_regular_or_dir_mode (st.st_mode)) {
            frame_err (&f, DOS_ERR_FILE_NF);
            break;
        }
        uint16 dt, dd;
        unix_to_dos_time (st.st_mtime, &dt, &dd);
        uint32 sz = S_ISDIR (st.st_mode) ? 0u :
                    (((int64_t)st.st_size > 0xFFFFFFFFLL) ? 0xFFFFFFFFu : (uint32)st.st_size);
        f.ax = stat_to_dos_attr (&st, lfn_rel);
        f.bx = (uint16)(sz >> 16);
        f.di = (uint16)(sz & 0xFFFFu);
        f.cx = dt;
        f.dx = dd;
        frame_ok (&f);
        break;
    }
    case 0x11u: { /* Rename Remote File (FN1 -> FN2) */
        if (hfs.read_only) { frame_err (&f, DOS_ERR_ACCESS); break; }
        char fn2[128], rel2[260];
        guest_rd_cstr (sda_lin + SDA_OFF_FN2, fn2, sizeof (fn2));
        if (!guest_path_to_rel (fn2, FALSE, rel2, sizeof (rel2))) {
            frame_err (&f, DOS_ERR_NOT_SAME);
            break;
        }
        char hsrc[PATH_MAX], hdst[PATH_MAX];
        if (!hostfs_resolve_rel (rel1, FALSE, hsrc, sizeof (hsrc), NULL, 0, NULL, 0)) {
            frame_err (&f, DOS_ERR_FILE_NF);
            break;
        }
        if (!hostfs_resolve_rel (rel2, TRUE, hdst, sizeof (hdst), NULL, 0, NULL, 0)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        uint16 rerr = DOS_ERR_ACCESS;
        if (!hostfs_safe_rename (hsrc, hdst, &rerr))
            frame_err (&f, rerr);
        else
            frame_ok (&f);
        break;
    }
    case 0x13u: { /* Delete Remote File (wildcard capable; exact avoids duplicate-8.3 unlink) */
        if (hfs.read_only) { frame_err (&f, DOS_ERR_ACCESS); break; }
        char parent_rel[260], leaf[260], hparent[PATH_MAX];
        split_rel_parent_leaf (rel1, parent_rel, sizeof (parent_rel), leaf, sizeof (leaf));
        if (!hostfs_resolve_rel (parent_rel, FALSE, hparent, sizeof (hparent), NULL, 0, NULL, 0)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        HOSTFS_DIR_LIST dl;
        if (!hostfs_scan_dir (hparent, FALSE, &dl)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        int deleted = 0;
        if (!has_dos_wildcard (leaf)) {
            const HOSTFS_DIR_ENT *target = NULL;
            for (uint32 i = 0; i < dl.count; i++) {
                const HOSTFS_DIR_ENT *e = &dl.items[i];
                if (e->attr & (DOS_ATTR_DIR | DOS_ATTR_RO | DOS_ATTR_HID | DOS_ATTR_SYS))
                    continue;
                if (strcmp (leaf, e->lfn) == 0) { target = e; break; }
            }
            if (!target) {
                for (uint32 i = 0; i < dl.count; i++) {
                    const HOSTFS_DIR_ENT *e = &dl.items[i];
                    if (e->attr & (DOS_ATTR_DIR | DOS_ATTR_RO | DOS_ATTR_HID | DOS_ATTR_SYS))
                        continue;
                    if (str_ieq (leaf, e->lfn) || str_ieq (leaf, e->sfn)) { target = e; break; }
                }
            }
            if (target) {
                char fp[PATH_MAX];
                if (path_join (fp, sizeof (fp), hparent, target->lfn) && unlink (fp) == 0)
                    deleted = 1;
            }
        } else {
            char fcb_tmpl[11];
            sfn_to_fcb (leaf, fcb_tmpl);
            for (uint32 i = 0; i < dl.count; i++) {
                const HOSTFS_DIR_ENT *e = &dl.items[i];
                if (e->attr & (DOS_ATTR_DIR | DOS_ATTR_RO | DOS_ATTR_HID | DOS_ATTR_SYS))
                    continue;
                if (fcb_wildcard_match (fcb_tmpl, e->fcb) || lfn_wildcard_match (leaf, e->lfn)) {
                    char fp[PATH_MAX];
                    if (path_join (fp, sizeof (fp), hparent, e->lfn) && unlink (fp) == 0)
                        deleted++;
                }
            }
        }
        dir_list_free (&dl);
        if (deleted > 0)
            hostfs_dir_cache_invalidate ();
        if (deleted == 0)
            frame_err (&f, DOS_ERR_FILE_NF);
        else
            frame_ok (&f);
        break;
    }
    case 0x16u:   /* Open Existing File */
    case 0x17u:   /* Create / Truncate File */
    case 0x18u:   /* Create File Without CDS */
    case 0x2Eu: { /* Extended Open / Create */
        uint16 mode   = 0;
        uint16 action = 0x0001u; /* open existing */
        if (fn == 0x16u) {
            mode = f.stack_arg & 0x07u;
            action = 0x0001u;
        } else if (fn == 0x17u || fn == 0x18u) {
            mode = 2u; /* RW */
            action = 0x0012u; /* create or truncate */
        } else {
            action = guest_rd16 (sda_lin + SDA_OFF_EXT_ACTION);
            mode   = guest_rd16 (sda_lin + SDA_OFF_EXT_MODE) & 0x07u;
        }

        t_bool want_write = (mode == 1u || mode == 2u || fn == 0x17u || fn == 0x18u ||
                             (action & 0x12u) != 0u);
        if (want_write && hfs.read_only) {
            frame_err (&f, DOS_ERR_ACCESS);
            break;
        }

        char hpath[PATH_MAX], sfn_rel[260];
        t_bool existed = hostfs_resolve_rel (rel1, FALSE, hpath, sizeof (hpath),
                                             NULL, 0, sfn_rel, sizeof (sfn_rel));
        struct stat st;
        if (existed && lstat (hpath, &st) == 0) {
            if (!S_ISREG (st.st_mode)) {
                frame_err (&f, DOS_ERR_ACCESS);
                break;
            }
        } else {
            existed = FALSE;
        }

        int oflags = (mode == 0u) ? O_RDONLY : ((mode == 1u) ? O_WRONLY : O_RDWR);
        oflags |= HOSTFS_OPEN_SAFE_FLAGS;
        uint16 res_cx = 1u; /* 1=opened, 2=created, 3=replaced */

        if (existed) {
            uint8 act_ex = (uint8)(action & 0x0Fu);
            if (act_ex == 0u) {
                frame_err (&f, DOS_ERR_FILE_EXISTS);
                break;
            } else if (act_ex == 2u) {
                if (mode == 0u) oflags = O_RDWR;
                oflags |= O_TRUNC;
                res_cx = 3u;
            } else {
                res_cx = 1u;
            }
        } else {
            uint8 act_no = (uint8)(action & 0xF0u);
            if (act_no != 0x10u) {
                frame_err (&f, DOS_ERR_FILE_NF);
                break;
            }
            if (!hostfs_resolve_rel (rel1, TRUE, hpath, sizeof (hpath),
                                     NULL, 0, sfn_rel, sizeof (sfn_rel))) {
                frame_err (&f, DOS_ERR_PATH_NF);
                break;
            }
            if (mode == 0u) oflags = O_RDWR;
            oflags |= O_CREAT | O_TRUNC;
            res_cx = 2u;
        }

        int slot = alloc_file_slot ();
        if (slot < 0) {
            frame_err (&f, DOS_ERR_TOO_MANY);
            break;
        }
        int fd = open (hpath, oflags, 0644);
        if (fd < 0) {
            frame_err (&f, errno_to_dos (errno));
            break;
        }
        if (fstat (fd, &st) != 0 || !S_ISREG (st.st_mode)) {
            close (fd);
            frame_err (&f, DOS_ERR_ACCESS);
            break;
        }
        if (res_cx == 2u)
            hostfs_dir_cache_invalidate ();
        pthread_mutex_lock (&hostfs_slot_lock);
        hfs.files[slot].in_use = TRUE;
        hfs.files[slot].closing = FALSE;
        hfs.files[slot].refcnt = 0;
        hfs.files[slot].fd = fd;
        pthread_mutex_unlock (&hostfs_slot_lock);

        char dummy_p[260], sfn_leaf[260];
        split_rel_parent_leaf (sfn_rel, dummy_p, sizeof (dummy_p), sfn_leaf, sizeof (sfn_leaf));
        fill_sft (sft_lin, slot, mode, &st, sfn_leaf);
        if (fn == 0x2Eu)
            f.cx = res_cx;
        frame_ok (&f);
        break;
    }
    case 0x1Bu: { /* Find First */
        uint8 sattr = guest_rd8 (sda_lin + SDA_OFF_SEARCH_ATTR);
        uint32 sdb_lin = sda_lin + SDA_OFF_SDB;

        /* Volume label query (attr == 0x08) */
        if (sattr == DOS_ATTR_VOL) {
            HOSTFS_DIR_ENT vol;
            memset (&vol, 0, sizeof (vol));
            memcpy (vol.fcb, "SIMH_HOSTFS", 11u);
            vol.attr = DOS_ATTR_VOL;
            vol.mtime = time (NULL);
            fill_sfn_dirent (sda_lin + SDA_OFF_DIRENT, &vol);
            guest_wr8  (sdb_lin, (uint8)(0x80u | hfs.drive_idx));
            guest_wr16 (sdb_lin + 0x0Fu, 0xFFFFu);
            guest_wr16 (sdb_lin + 0x11u, HOSTFS_SDB_SIG);
            frame_ok (&f);
            break;
        }

        char parent_rel[260], leaf[260], hparent[PATH_MAX];
        split_rel_parent_leaf (rel1, parent_rel, sizeof (parent_rel), leaf, sizeof (leaf));
        if (!hostfs_resolve_rel (parent_rel, FALSE, hparent, sizeof (hparent), NULL, 0, NULL, 0)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }

        int sidx = alloc_search_slot (hfs.sfn_srch, HOSTFS_MAX_SFN_SRCH);
        HOSTFS_SEARCH_SLOT *ss = &hfs.sfn_srch[sidx];
        t_bool include_dots = (parent_rel[0] != '\0');
        if (!hostfs_scan_dir (hparent, include_dots, &ss->list)) {
            frame_err (&f, DOS_ERR_PATH_NF);
            break;
        }
        ss->in_use    = TRUE;
        ss->seq       = ++hfs.search_seq;
        ss->cursor    = 0;
        ss->attr_mask = sattr;
        sfn_to_fcb (leaf, ss->fcb_tmpl);

        t_bool found = FALSE;
        while (ss->cursor < ss->list.count) {
            const HOSTFS_DIR_ENT *e = &ss->list.items[ss->cursor++];
            if (attr_matches (e->attr, ss->attr_mask, 0u) &&
                fcb_wildcard_match (ss->fcb_tmpl, e->fcb)) {
                fill_sfn_dirent (sda_lin + SDA_OFF_DIRENT, e);
                guest_wr8  (sdb_lin, (uint8)(0x80u | hfs.drive_idx));
                x86_lin_wr_buf (&x86_cpus[0], sdb_lin + 1u, (const uint8 *)ss->fcb_tmpl, 11u);
                guest_wr8  (sdb_lin + 0x0Cu, sattr);
                guest_wr16 (sdb_lin + 0x0Du, (uint16)ss->cursor);
                guest_wr16 (sdb_lin + 0x0Fu, (uint16)sidx);
                guest_wr16 (sdb_lin + 0x11u, HOSTFS_SDB_SIG);
                found = TRUE;
                break;
            }
        }
        if (found) {
            frame_ok (&f);
        } else {
            dir_list_free (&ss->list);
            ss->in_use = FALSE;
            frame_err (&f, DOS_ERR_NO_MORE);
        }
        break;
    }
    default:
        return 0u;
    }

    write_frame (&f);
    return 1u;
}

/* =========================================================================
 * Shared INT 21h AX=71xxh Long File Name Core ([RBIL], [WIN95-DDK])
 * Serves 16-bit Real Mode (HOSTFS.COM), 32-bit Win32 (HOSTFS.VXD via
 * VWIN32_Int21Dispatch 0x002A0010), and Win95 V86 DOS boxes identically.
 *
 * Returns:
 *   0 = not ours (chain to previous handler)
 *   1 = fully handled (r->eax..r->edi & r->cf updated)
 *   2 = 716Ch bridge: open/trunc existing LFN via deterministic 8.3 alias
 *   3 = 716Ch bridge: newly created LFN; open existing alias then return CX=2
 * ========================================================================= */

typedef struct hostfs_lfn_ctx {
    uint32 eax, ebx, ecx, edx, esi, edi;
    uint16 ds, es;
    t_bool flat32;      /* TRUE for Win32 flat linear pointers, FALSE for seg:off */
    t_bool cf;          /* Output Carry Flag (1 = DOS error in eax) */
    uint32 scratch_lin; /* Output linear address of 8.3 alias on bridge (2/3) */
} HOSTFS_LFN_CTX;

static inline uint32 lfn_ptr_ds (const HOSTFS_LFN_CTX *c, uint32 reg)
{
    return c->flat32 ? reg : far_lin (c->ds, (uint16)(reg & 0xFFFFu));
}

static inline uint32 lfn_ptr_es (const HOSTFS_LFN_CTX *c, uint32 reg)
{
    return c->flat32 ? reg : far_lin (c->es, (uint16)(reg & 0xFFFFu));
}

static uint8 hostfs_exec_lfn (HOSTFS_LFN_CTX *c)
{
    if (!hfs.attached || !hfs.inited)
        return 0u;

    uint8 sub = (uint8)(c->eax & 0xFFu);
    uint32 sda_lin = far_lin (hfs.sda_seg, hfs.sda_off);
    c->cf = FALSE;

    /* Handle-based LFN calls: FindNext (714Fh) and FindClose (71A1h) */
    if (sub == 0x4Fu || sub == 0xA1u) {
        uint16 hdl = (uint16)(c->ebx & 0xFFFFu);
        if (hdl < HOSTFS_LFN_HBASE || hdl >= HOSTFS_LFN_HBASE + HOSTFS_MAX_LFN_SRCH)
            return 0u;
        uint32 sidx = (uint32)(hdl - HOSTFS_LFN_HBASE);
        HOSTFS_SEARCH_SLOT *ss = &hfs.lfn_srch[sidx];
        hfs.lfn_calls++;
        if (c->flat32)
            hfs.w32_lfn_calls++;
        if (sub == 0xA1u) {
            if (!ss->in_use) {
                c->eax = DOS_ERR_INV_HANDLE;
                c->cf = TRUE;
            } else {
                dir_list_free (&ss->list);
                ss->in_use = FALSE;
                if (c->flat32)
                    c->eax = 0u;
            }
            return 1u;
        }
        /* 714Fh: LFN FindNext */
        if (!ss->in_use) {
            c->eax = DOS_ERR_INV_HANDLE;
            c->cf = TRUE;
            return 1u;
        }
        t_bool found = FALSE;
        while (ss->cursor < ss->list.count) {
            const HOSTFS_DIR_ENT *e = &ss->list.items[ss->cursor++];
            if (attr_matches (e->attr, ss->attr_mask, ss->attr_must) &&
                (lfn_wildcard_match (ss->pattern, e->lfn) ||
                 lfn_wildcard_match (ss->pattern, e->sfn))) {
                fill_win32_find_data (lfn_ptr_es (c, c->edi), e, (uint16)(c->esi & 0xFFFFu));
                c->ecx = 0u; /* no Unicode conversion warnings */
                if (c->flat32)
                    c->eax = 0u;
                found = TRUE;
                break;
            }
        }
        if (!found) {
            c->eax = DOS_ERR_NO_MORE;
            c->cf = TRUE;
        }
        return 1u;
    }

    /* 7147h: LFN Get Current Directory (DL = 0 default, 1=A..26=Z; DS:SI/ESI = buf) */
    if (sub == 0x47u) {
        uint8 dl = (uint8)(c->edx & 0xFFu);
        uint8 target = (dl == 0u)
            ? guest_rd8 (sda_lin + SDA_OFF_CUR_DRV)
            : (uint8)(dl - 1u);
        if (target != hfs.drive_idx)
            return 0u;
        hfs.lfn_calls++;
        if (c->flat32)
            hfs.w32_lfn_calls++;
        char out[260];
        size_t i = 0;
        for (; hfs.cwd_rel[i] && i < sizeof (out) - 1; i++)
            out[i] = (hfs.cwd_rel[i] == '/') ? '\\' : hfs.cwd_rel[i];
        out[i] = '\0';
        guest_wr_cstr (lfn_ptr_ds (c, c->esi), out, sizeof (out));
        if (c->flat32)
            c->eax = 0u;
        return 1u;
    }

    /* Path-based LFN calls: extract path from DS:DX/EDX or DS:SI/ESI */
    uint32 path_lin;
    if (sub == 0x60u || sub == 0x6Cu)
        path_lin = lfn_ptr_ds (c, c->esi);
    else if (sub == 0x39u || sub == 0x3Au || sub == 0x3Bu || sub == 0x41u ||
             sub == 0x43u || sub == 0x4Eu || sub == 0x56u || sub == 0xA0u)
        path_lin = lfn_ptr_ds (c, c->edx);
    else
        return 0u;

    if (c->flat32 && path_lin < 0x1000u)
        return 0u;

    char dpath[260];
    guest_rd_cstr (path_lin, dpath, sizeof (dpath));
    char rel[260];
    if (!guest_path_to_rel (dpath, TRUE, rel, sizeof (rel)))
        return 0u;

    hfs.lfn_calls++;
    if (c->flat32)
        hfs.w32_lfn_calls++;
    if (hfs.trace)
        fprintf (stderr, "[HOSTFS] %s LFN %04X path='%s' rel='%s'\n",
                 c->flat32 ? "W32" : "INT21", (unsigned)(c->eax & 0xFFFFu), dpath, rel);

    switch (sub) {
    case 0x39u: { /* LFN MKDIR */
        if (hfs.read_only) { c->eax = DOS_ERR_ACCESS; c->cf = TRUE; break; }
        char hpath[PATH_MAX];
        if (!hostfs_resolve_rel (rel, TRUE, hpath, sizeof (hpath), NULL, 0, NULL, 0)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        if (mkdir (hpath, 0755) != 0) {
            c->eax = (errno == EEXIST) ? DOS_ERR_ACCESS : errno_to_dos (errno);
            c->cf = TRUE;
        } else {
            hostfs_dir_cache_invalidate ();
            if (c->flat32)
                c->eax = 0u;
        }
        break;
    }
    case 0x3Au: { /* LFN RMDIR */
        if (hfs.read_only) { c->eax = DOS_ERR_ACCESS; c->cf = TRUE; break; }
        if (rel[0] == '\0') { c->eax = DOS_ERR_RM_CURDIR; c->cf = TRUE; break; }
        char hpath[PATH_MAX];
        if (!hostfs_resolve_rel (rel, FALSE, hpath, sizeof (hpath), NULL, 0, NULL, 0)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        if (rmdir (hpath) != 0) {
            c->eax = errno_to_dos (errno);
            c->cf = TRUE;
        } else {
            hostfs_dir_cache_invalidate ();
            if (c->flat32)
                c->eax = 0u;
        }
        break;
    }
    case 0x3Bu: { /* LFN CHDIR */
        char hpath[PATH_MAX], lfn_rel[260], sfn_rel[260];
        if (!hostfs_resolve_rel (rel, FALSE, hpath, sizeof (hpath),
                                 lfn_rel, sizeof (lfn_rel), sfn_rel, sizeof (sfn_rel))) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        struct stat st;
        if (lstat (hpath, &st) != 0 || !S_ISDIR (st.st_mode)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        strcpy (hfs.cwd_rel, lfn_rel);
        update_guest_cds_path (sfn_rel);
        if (c->flat32)
            c->eax = 0u;
        break;
    }
    case 0x41u: { /* LFN Delete File (SI=1 wildcard, SI=0 exact; avoid dup-8.3 unlink) */
        if (hfs.read_only) { c->eax = DOS_ERR_ACCESS; c->cf = TRUE; break; }
        char parent_rel[260], leaf[260], hparent[PATH_MAX];
        split_rel_parent_leaf (rel, parent_rel, sizeof (parent_rel), leaf, sizeof (leaf));
        if (!hostfs_resolve_rel (parent_rel, FALSE, hparent, sizeof (hparent), NULL, 0, NULL, 0)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        HOSTFS_DIR_LIST dl;
        if (!hostfs_scan_dir (hparent, FALSE, &dl)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        int deleted = 0;
        t_bool allow_wild = ((c->esi & 0xFFFFu) != 0u);
        if (!allow_wild) {
            const HOSTFS_DIR_ENT *target = NULL;
            for (uint32 i = 0; i < dl.count; i++) {
                const HOSTFS_DIR_ENT *e = &dl.items[i];
                if (e->attr & (DOS_ATTR_DIR | DOS_ATTR_RO))
                    continue;
                if (strcmp (leaf, e->lfn) == 0) { target = e; break; }
            }
            if (!target) {
                for (uint32 i = 0; i < dl.count; i++) {
                    const HOSTFS_DIR_ENT *e = &dl.items[i];
                    if (e->attr & (DOS_ATTR_DIR | DOS_ATTR_RO))
                        continue;
                    if (str_ieq (leaf, e->lfn) || str_ieq (leaf, e->sfn)) { target = e; break; }
                }
            }
            if (target) {
                char fp[PATH_MAX];
                if (path_join (fp, sizeof (fp), hparent, target->lfn) && unlink (fp) == 0)
                    deleted = 1;
            }
        } else {
            for (uint32 i = 0; i < dl.count; i++) {
                const HOSTFS_DIR_ENT *e = &dl.items[i];
                if (e->attr & (DOS_ATTR_DIR | DOS_ATTR_RO))
                    continue;
                if (lfn_wildcard_match (leaf, e->lfn) || lfn_wildcard_match (leaf, e->sfn)) {
                    char fp[PATH_MAX];
                    if (path_join (fp, sizeof (fp), hparent, e->lfn) && unlink (fp) == 0)
                        deleted++;
                }
            }
        }
        dir_list_free (&dl);
        if (deleted > 0)
            hostfs_dir_cache_invalidate ();
        if (deleted == 0) {
            c->eax = DOS_ERR_FILE_NF;
            c->cf = TRUE;
        } else if (c->flat32) {
            c->eax = 0u;
        }
        break;
    }
    case 0x43u: { /* LFN Extended Get/Set Attributes & Timestamps (BL = subfunc) */
        uint8 bl = (uint8)(c->ebx & 0xFFu);
        char hpath[PATH_MAX], lfn_rel[260];
        if (!hostfs_resolve_rel (rel, FALSE, hpath, sizeof (hpath),
                                 lfn_rel, sizeof (lfn_rel), NULL, 0)) {
            c->eax = DOS_ERR_FILE_NF;
            c->cf = TRUE;
            break;
        }
        struct stat st;
        if (lstat (hpath, &st) != 0 || !is_regular_or_dir_mode (st.st_mode)) {
            c->eax = DOS_ERR_FILE_NF;
            c->cf = TRUE;
            break;
        }
        switch (bl) {
        case 0u: /* Get attributes -> CX */
            c->ecx = stat_to_dos_attr (&st, lfn_rel);
            if (c->flat32) c->eax = 0u;
            break;
        case 1u: /* Set attributes <- CX */
            if (hfs.read_only) { c->eax = DOS_ERR_ACCESS; c->cf = TRUE; break; }
            if (!S_ISDIR (st.st_mode)) {
                mode_t m = st.st_mode;
                if (c->ecx & DOS_ATTR_RO) m &= (mode_t)~0222u;
                else m |= 0200u;
                chmod (hpath, m);
            }
            hostfs_dir_cache_invalidate ();
            if (c->flat32) c->eax = 0u;
            break;
        case 2u: { /* Get physical file size -> DX:AX */
            uint32 sz = S_ISDIR (st.st_mode) ? 0u :
                        (((int64_t)st.st_size > 0xFFFFFFFFLL) ? 0xFFFFFFFFu : (uint32)st.st_size);
            c->edx = (sz >> 16) & 0xFFFFu;
            c->eax = sz & 0xFFFFu;
            break;
        }
        case 3u: /* Set last-write time (CX=time, DI=date) */
        case 5u: /* Set last-access date */
        case 7u: { /* Set creation time */
            if (hfs.read_only) { c->eax = DOS_ERR_ACCESS; c->cf = TRUE; break; }
            struct utimbuf ut;
            time_t nt = dos_to_unix_time ((uint16)(c->ecx & 0xFFFFu), (uint16)(c->edi & 0xFFFFu));
            ut.actime  = (bl == 5u) ? nt : st.st_atime;
            ut.modtime = (bl == 3u) ? nt : st.st_mtime;
            utime (hpath, &ut);
            hostfs_dir_cache_invalidate ();
            if (c->flat32) c->eax = 0u;
            break;
        }
        case 4u: { /* Get last-write time -> CX=time, DI=date */
            uint16 dt, dd;
            unix_to_dos_time (st.st_mtime, &dt, &dd);
            c->ecx = dt;
            c->edi = dd;
            if (c->flat32) c->eax = 0u;
            break;
        }
        case 6u: { /* Get last-access date -> DI=date */
            uint16 dt, dd;
            unix_to_dos_time (st.st_atime, &dt, &dd);
            c->ecx = dt;
            c->edi = dd;
            if (c->flat32) c->eax = 0u;
            break;
        }
        case 8u: { /* Get creation time -> CX=time, DI=date, SI=10ms */
            uint16 dt, dd;
            unix_to_dos_time (st.st_ctime, &dt, &dd);
            c->ecx = dt;
            c->edi = dd;
            c->esi = 0u;
            if (c->flat32) c->eax = 0u;
            break;
        }
        default:
            c->eax = DOS_ERR_INV_FUNC;
            c->cf = TRUE;
            break;
        }
        break;
    }
    case 0x4Eu: { /* LFN FindFirst (DS:DX/EDX=pattern, CX=attr(CH=must,CL=allow), SI=dtfmt, ES:DI/EDI=buf) */
        char parent_rel[260], leaf[260], hparent[PATH_MAX];
        split_rel_parent_leaf (rel, parent_rel, sizeof (parent_rel), leaf, sizeof (leaf));
        if (leaf[0] == '\0') {
            c->eax = DOS_ERR_FILE_NF;
            c->cf = TRUE;
            break;
        }
        uint8 allow_mask = (uint8)(c->ecx & 0xFFu);
        uint8 must_mask  = (uint8)((c->ecx >> 8) & 0xFFu);

        /* Volume-label-only query on root (e.g., Win32 GetVolumeInformationA) */
        t_bool vol_query = (parent_rel[0] == '\0') &&
            (((must_mask & DOS_ATTR_VOL) != 0u) ||
             ((allow_mask & DOS_ATTR_VOL) != 0u &&
              (allow_mask & (DOS_ATTR_DIR | DOS_ATTR_HID | DOS_ATTR_SYS)) == 0u));
        if (vol_query) {
            int sidx = alloc_search_slot (hfs.lfn_srch, HOSTFS_MAX_LFN_SRCH);
            HOSTFS_SEARCH_SLOT *ss = &hfs.lfn_srch[sidx];
            HOSTFS_DIR_ENT ve;
            memset (&ve, 0, sizeof (ve));
            strcpy (ve.lfn, "SIMH_HOSTFS");
            strcpy (ve.sfn, "SIMH_HOSTFS");
            ve.attr = DOS_ATTR_VOL;
            ss->in_use    = TRUE;
            ss->seq       = ++hfs.search_seq;
            ss->cursor    = 0;
            ss->attr_mask = allow_mask;
            ss->attr_must = must_mask;
            strcpy (ss->pattern, leaf);
            fill_win32_find_data (lfn_ptr_es (c, c->edi), &ve, (uint16)(c->esi & 0xFFFFu));
            c->eax = HOSTFS_LFN_HBASE + (uint32)sidx;
            c->ecx = 0u;
            break;
        }

        if (!hostfs_resolve_rel (parent_rel, FALSE, hparent, sizeof (hparent), NULL, 0, NULL, 0)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        int sidx = alloc_search_slot (hfs.lfn_srch, HOSTFS_MAX_LFN_SRCH);
        HOSTFS_SEARCH_SLOT *ss = &hfs.lfn_srch[sidx];
        t_bool include_dots = (parent_rel[0] != '\0');
        if (!hostfs_scan_dir (hparent, include_dots, &ss->list)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        ss->in_use    = TRUE;
        ss->seq       = ++hfs.search_seq;
        ss->cursor    = 0;
        ss->attr_mask = allow_mask;
        ss->attr_must = must_mask;
        strcpy (ss->pattern, leaf);

        t_bool found = FALSE;
        while (ss->cursor < ss->list.count) {
            const HOSTFS_DIR_ENT *e = &ss->list.items[ss->cursor++];
            if (attr_matches (e->attr, ss->attr_mask, ss->attr_must) &&
                (lfn_wildcard_match (ss->pattern, e->lfn) ||
                 lfn_wildcard_match (ss->pattern, e->sfn))) {
                fill_win32_find_data (lfn_ptr_es (c, c->edi), e, (uint16)(c->esi & 0xFFFFu));
                c->eax = HOSTFS_LFN_HBASE + (uint32)sidx;
                c->ecx = 0u;
                found = TRUE;
                break;
            }
        }
        if (!found) {
            dir_list_free (&ss->list);
            ss->in_use = FALSE;
            c->eax = DOS_ERR_FILE_NF;
            c->cf = TRUE;
        }
        break;
    }
    case 0x56u: { /* LFN Rename (DS:DX/EDX=old, ES:DI/EDI=new) */
        if (hfs.read_only) { c->eax = DOS_ERR_ACCESS; c->cf = TRUE; break; }
        char dpath2[260], rel2[260];
        guest_rd_cstr (lfn_ptr_es (c, c->edi), dpath2, sizeof (dpath2));
        if (!guest_path_to_rel (dpath2, TRUE, rel2, sizeof (rel2))) {
            c->eax = DOS_ERR_NOT_SAME;
            c->cf = TRUE;
            break;
        }
        char hsrc[PATH_MAX], hdst[PATH_MAX];
        if (!hostfs_resolve_rel (rel, FALSE, hsrc, sizeof (hsrc), NULL, 0, NULL, 0)) {
            c->eax = DOS_ERR_FILE_NF;
            c->cf = TRUE;
            break;
        }
        if (!hostfs_resolve_rel (rel2, TRUE, hdst, sizeof (hdst), NULL, 0, NULL, 0)) {
            c->eax = DOS_ERR_PATH_NF;
            c->cf = TRUE;
            break;
        }
        uint16 rerr = DOS_ERR_ACCESS;
        if (!hostfs_safe_rename (hsrc, hdst, &rerr)) {
            c->eax = rerr;
            c->cf = TRUE;
        } else if (c->flat32) {
            c->eax = 0u;
        }
        break;
    }
    case 0x60u: { /* LFN Canonicalize (CL=0), Get Short Path (CL=1), Get Long Path (CL=2) */
        uint8 cl = (uint8)(c->ecx & 0xFFu);
        char hpath[PATH_MAX], lfn_rel[260], sfn_rel[260];
        t_bool allow_miss = (cl == 0u);
        if (!hostfs_resolve_rel (rel, allow_miss, hpath, sizeof (hpath),
                                 lfn_rel, sizeof (lfn_rel), sfn_rel, sizeof (sfn_rel))) {
            c->eax = DOS_ERR_FILE_NF;
            c->cf = TRUE;
            break;
        }
        char out[260];
        if (cl == 1u)
            rel_to_dos_path (sfn_rel, out, sizeof (out));
        else
            rel_to_dos_path (lfn_rel, out, sizeof (out));
        guest_wr_cstr (lfn_ptr_es (c, c->edi), out, sizeof (out));
        if (c->flat32)
            c->eax = 0u;
        break;
    }
    case 0x6Cu: { /* LFN Extended Open/Create -> bridge via deterministic 8.3 alias */
        uint16 action = (uint16)(c->edx & 0xFFFFu);
        char hpath[PATH_MAX], sfn_rel[260];
        t_bool existed = hostfs_resolve_rel (rel, FALSE, hpath, sizeof (hpath),
                                             NULL, 0, sfn_rel, sizeof (sfn_rel));
        struct stat st;
        if (existed && lstat (hpath, &st) == 0) {
            if (!S_ISREG (st.st_mode)) {
                c->eax = DOS_ERR_ACCESS;
                c->cf = TRUE;
                break;
            }
        } else {
            existed = FALSE;
        }

        uint8 bridge_mode = 2u; /* open/truncate existing via 8.3 alias */
        if (existed) {
            if ((action & 0x0Fu) == 0u) {
                c->eax = DOS_ERR_FILE_EXISTS;
                c->cf = TRUE;
                break;
            }
            if ((action & 0x0Fu) == 2u && hfs.read_only) {
                c->eax = DOS_ERR_ACCESS;
                c->cf = TRUE;
                break;
            }
        } else {
            if ((action & 0xF0u) != 0x10u) {
                c->eax = DOS_ERR_FILE_NF;
                c->cf = TRUE;
                break;
            }
            if (hfs.read_only) {
                c->eax = DOS_ERR_ACCESS;
                c->cf = TRUE;
                break;
            }
            if (!hostfs_resolve_rel (rel, TRUE, hpath, sizeof (hpath), NULL, 0, NULL, 0)) {
                c->eax = DOS_ERR_PATH_NF;
                c->cf = TRUE;
                break;
            }
            int fd = open (hpath, O_CREAT | O_EXCL | O_RDWR | HOSTFS_OPEN_SAFE_FLAGS, 0644);
            if (fd < 0) {
                c->eax = errno_to_dos (errno);
                c->cf = TRUE;
                break;
            }
            if (fstat (fd, &st) != 0 || !S_ISREG (st.st_mode)) {
                close (fd);
                unlink (hpath);
                c->eax = DOS_ERR_ACCESS;
                c->cf = TRUE;
                break;
            }
            close (fd);
            hostfs_dir_cache_invalidate ();
            /* Re-resolve to obtain deterministic 8.3 alias of the newly created LFN */
            if (!hostfs_resolve_rel (rel, FALSE, hpath, sizeof (hpath),
                                     NULL, 0, sfn_rel, sizeof (sfn_rel))) {
                c->eax = DOS_ERR_PATH_NF;
                c->cf = TRUE;
                break;
            }
            bridge_mode = 3u; /* open existing alias, then override CX=2 (created) */
        }

        char sfn_dos[260];
        rel_to_dos_path (sfn_rel, sfn_dos, sizeof (sfn_dos));
        c->scratch_lin = far_lin (hfs.scratch_seg, hfs.scratch_off);
        guest_wr_cstr (c->scratch_lin, sfn_dos, 260u);
        return bridge_mode;
    }
    case 0xA0u: { /* LFN Get Volume Information */
        uint32 fs_buf_sz = c->ecx & 0xFFFFu;
        uint32 fs_dst = lfn_ptr_es (c, c->edi);
        if (fs_buf_sz > 0 && (!c->flat32 || fs_dst >= 0x1000u))
            guest_wr_cstr (fs_dst, "HOSTFS", (fs_buf_sz > 32u) ? 32u : fs_buf_sz);
        /* FS_CASE_IS_PRESERVED (0x0002) | FS_VOL_SUPPORTS_LONG_NAMES (0x4000) */
        c->ebx = 0x4002u;
        c->ecx = 255u;  /* max filename length */
        c->edx = 260u;  /* max path length */
        if (c->flat32)
            c->eax = 0u;
        break;
    }
    default:
        return 0u;
    }

    return 1u;
}

static uint8 handle_int21_lfn (void)
{
    if (!hfs.attached || !hfs.inited)
        return 0u;

    HOSTFS_FRAME f;
    if (!read_frame (&f))
        return 0u;

    HOSTFS_LFN_CTX ctx;
    memset (&ctx, 0, sizeof (ctx));
    ctx.eax    = f.ax;
    ctx.ebx    = f.bx;
    ctx.ecx    = f.cx;
    ctx.edx    = f.dx;
    ctx.esi    = f.si;
    ctx.edi    = f.di;
    ctx.ds     = f.ds;
    ctx.es     = f.es;
    ctx.flat32 = FALSE;

    uint8 res = hostfs_exec_lfn (&ctx);
    if (res != 1u)
        return res; /* 0 = chain, 2/3 = 716Ch bridge */

    f.ax = (uint16)(ctx.eax & 0xFFFFu);
    f.bx = (uint16)(ctx.ebx & 0xFFFFu);
    f.cx = (uint16)(ctx.ecx & 0xFFFFu);
    f.dx = (uint16)(ctx.edx & 0xFFFFu);
    f.si = (uint16)(ctx.esi & 0xFFFFu);
    f.di = (uint16)(ctx.edi & 0xFFFFu);
    if (ctx.cf)
        frame_err (&f, (uint16)(ctx.eax & 0xFFFFu));
    else
        frame_ok (&f);
    write_frame (&f);
    return 1u;
}

/* =========================================================================
 * Init Block & I/O Port Interface (0x5640..0x5647)
 * ========================================================================= */

static uint8 handle_init (void)
{
    if (!hfs.attached)
        return 0u;
    uint32 lin = far_lin (hfs.frame_seg, hfs.frame_off);
    uint8 blk[16];
    if (!x86_lin_rd_buf (&x86_cpus[0], lin, blk, sizeof (blk)))
        return 0u;

    close_all_slots ();
    hfs.sda_seg     = (uint16)((uint16)blk[0]  | ((uint16)blk[1]  << 8));
    hfs.sda_off     = (uint16)((uint16)blk[2]  | ((uint16)blk[3]  << 8));
    hfs.cds_seg     = (uint16)((uint16)blk[4]  | ((uint16)blk[5]  << 8));
    hfs.cds_off     = (uint16)((uint16)blk[6]  | ((uint16)blk[7]  << 8));
    hfs.scratch_seg = (uint16)((uint16)blk[8]  | ((uint16)blk[9]  << 8));
    hfs.scratch_off = (uint16)((uint16)blk[10] | ((uint16)blk[11] << 8));
    hfs.drive_idx   = blk[12];
    hfs.dos_major   = blk[13];
    hfs.dos_minor   = blk[14];
    hfs.cwd_rel[0]  = '\0';
    hfs.inited      = (hfs.drive_idx < 26u);
    return hfs.inited ? 1u : 0u;
}

static t_bool hostfs_io_rd (uint16 port, uint32 size, uint32 *val)
{
    if (port < HOSTFS_PORT_BASE || port > HOSTFS_PORT_END)
        return FALSE;
    (void)size;
    switch (port) {
    case HOSTFS_PORT_MAGIC:
        *val = hfs.attached ? HOSTFS_MAGIC : 0u;
        return TRUE;
    case HOSTFS_PORT_CMD:
        *val = hfs.last_result;
        return TRUE;
    default:
        *val = 0u;
        return TRUE;
    }
}

static uint8 handle_vxd_init (void)
{
    if (!hfs.attached)
        return 0u;
    uint32 blk[3] = { 0, 0, 0 };
    x86_lin_rd_buf (&x86_cpus[0], hfs.lin_arg, (uint8 *)blk, sizeof (blk));
    if (blk[2] != 0)
        hfs.vxd_active = TRUE;
    if (hfs.trace) {
        fprintf (stderr, "[HOSTFS-VXD] active msg=0x%X vwin32_ddb=0x%08X drv=%u\n",
                 blk[0], blk[2], (unsigned)(hfs.inited ? hfs.drive_idx + 1u : 26u));
    }
    return hfs.inited ? (uint8)(hfs.drive_idx + 1u) : 26u;
}

/* Ring-0 hook on VWIN32_Int21Dispatch (Win32 service 0x002A0010, __cdecl) */
static uint8 handle_vxd_w32 (void)
{
    if (!hfs.attached || !hfs.inited)
        return 0u;

    /* Stack at hfs.lin_arg:
     *   [0..7]  pushad (EDI, ESI, EBP, ESP, EBX, EDX, ECX, EAX)
     *   [8]     pushfd (EFLAGS)
     *   [9]     scratch_lin output slot (sub esp, 4)
     *   [10]    VMM return address
     *   [11]    a0 = Client_Reg_Struc * (CRS)
     *   [12]    a1 = hVM
     *   [13]    a2 = INT 21h AX function code
     *   [14]    a3 = INT 21h ECX argument
     */
    uint32 st[15];
    if (!x86_lin_rd_buf (&x86_cpus[0], hfs.lin_arg, (uint8 *)st, sizeof (st)))
        return 0u;
    uint32 crs_lin = st[11];
    uint16 fn_ax   = (uint16)(st[13] & 0xFFFFu);
    if (crs_lin < 0x80000000u)
        return 0u;

    /* INT 21h AH=59h (Get Extended Error Information) right after a HostFS LFN error:
     * KERNEL32.DLL calls AH=59h whenever VWIN32_Int21Dispatch returns CF=1 so it can
     * translate the DOS error code via SetLastError(). Without this, IFSMGR returns a
     * stale error code (e.g. ERROR_ACCESS_DENIED) for our intercepted LFN failures. */
    if ((fn_ax & 0xFF00u) == 0x5900u) {
        if (hfs.last_w32_err == 0u)
            return 0u;
        uint32 crs[12];
        if (!x86_lin_rd_buf (&x86_cpus[0], crs_lin, (uint8 *)crs, sizeof (crs)))
            return 0u;
        uint16 err = hfs.last_w32_err;
        hfs.last_w32_err = 0u;
        uint8 err_cls = (err == DOS_ERR_ACCESS) ? 0x03u :
                        (err == DOS_ERR_FILE_EXISTS) ? 0x0Cu : 0x08u;
        crs[7]  = (uint32)err;                              /* EAX = extended error */
        crs[4]  = ((uint32)err_cls << 8) | 0x04u;           /* BH = class, BL = action */
        crs[6]  = (0x02u << 8);                             /* CH = locus (block dev) */
        crs[11] &= ~1u;
        st[8]   &= ~1u;
        x86_lin_wr_buf (&x86_cpus[0], crs_lin, (const uint8 *)crs, sizeof (crs));
        guest_wr32 (hfs.lin_arg + 28u, (uint32)err);
        guest_wr32 (hfs.lin_arg + 32u, st[8]);
        return 1u;
    }

    if ((fn_ax & 0xFF00u) != 0x7100u) {
        hfs.last_w32_err = 0u;
        return 0u;
    }

    uint32 crs[12];
    if (!x86_lin_rd_buf (&x86_cpus[0], crs_lin, (uint8 *)crs, sizeof (crs)))
        return 0u;

    HOSTFS_LFN_CTX ctx;
    memset (&ctx, 0, sizeof (ctx));
    ctx.eax    = fn_ax;
    ctx.ebx    = crs[4];
    ctx.ecx    = st[14];
    ctx.edx    = crs[5];
    ctx.esi    = crs[1];
    ctx.edi    = crs[0];
    ctx.flat32 = TRUE;

    uint8 res = hostfs_exec_lfn (&ctx);
    if (res == 0u) {
        hfs.last_w32_err = 0u;
        return 0u;
    }
    if (res == 2u || res == 3u) {
        /* Pass low-memory 8.3 alias pointer back to hostfs_w32_int21 in [esp+36] */
        hfs.last_w32_err = 0u;
        guest_wr32 (hfs.lin_arg + 36u, ctx.scratch_lin);
        return res;
    }

    /* Fully handled: update Client_Reg_Struc + return EAX (st[7]) & CF (st[8]) */
    crs[0]  = ctx.edi;
    crs[1]  = ctx.esi;
    crs[4]  = ctx.ebx;
    crs[5]  = ctx.edx;
    crs[6]  = ctx.ecx;
    crs[7]  = ctx.eax;
    if (ctx.cf) {
        crs[11] |= 1u;
        st[8]   |= 1u;
        hfs.last_w32_err = (uint16)(ctx.eax & 0xFFFFu);
    } else {
        crs[11] &= ~1u;
        st[8]   &= ~1u;
        hfs.last_w32_err = 0u;
    }
    x86_lin_wr_buf (&x86_cpus[0], crs_lin, (const uint8 *)crs, sizeof (crs));
    guest_wr32 (hfs.lin_arg + 28u, ctx.eax);
    guest_wr32 (hfs.lin_arg + 32u, st[8]);
    return ctx.cf ? 4u : 1u;
}

/* Ring-0 VMM V86 INT 21h hook for Windows 95 MS-DOS Prompt boxes */
static uint8 handle_vxd_v86 (void)
{
    if (!hfs.attached || !hfs.inited)
        return 0u;

    uint32 crs_lin = hfs.lin_arg;
    if (crs_lin < 0x80000000u)
        return 0u;
    uint32 crs[16];
    if (!x86_lin_rd_buf (&x86_cpus[0], crs_lin, (uint8 *)crs, sizeof (crs)))
        return 0u;
    if (((crs[7] >> 8) & 0xFFu) != 0x71u)
        return 0u;

    HOSTFS_LFN_CTX ctx;
    memset (&ctx, 0, sizeof (ctx));
    ctx.eax    = crs[7] & 0xFFFFu;
    ctx.ebx    = crs[4] & 0xFFFFu;
    ctx.ecx    = crs[6] & 0xFFFFu;
    ctx.edx    = crs[5] & 0xFFFFu;
    ctx.esi    = crs[1] & 0xFFFFu;
    ctx.edi    = crs[0] & 0xFFFFu;
    ctx.es     = (uint16)(crs[14] & 0xFFFFu);
    ctx.ds     = (uint16)(crs[15] & 0xFFFFu);
    ctx.flat32 = FALSE;

    uint8 res = hostfs_exec_lfn (&ctx);
    if (res == 0u)
        return 0u;
    if (res == 2u || res == 3u) {
        /* Bridge V86 716Ch through DOS 6C00h on low-memory 8.3 alias */
        crs[7]  = (crs[7] & 0xFFFF0000u) | 0x6C00u;
        crs[4]  = (crs[4] & 0xFFFF0000u) | (crs[4] & 0x6077u);
        if (res == 3u)
            crs[5] = (crs[5] & 0xFFFF0000u) | 0x0001u;
        crs[15] = (crs[15] & 0xFFFF0000u) | hfs.scratch_seg;
        crs[1]  = (crs[1] & 0xFFFF0000u) | hfs.scratch_off;
        x86_lin_wr_buf (&x86_cpus[0], crs_lin, (const uint8 *)crs, sizeof (crs));
        return 0u; /* chain to IFSMGR/DOS 6C00h */
    }

    crs[0] = (crs[0] & 0xFFFF0000u) | (ctx.edi & 0xFFFFu);
    crs[1] = (crs[1] & 0xFFFF0000u) | (ctx.esi & 0xFFFFu);
    crs[4] = (crs[4] & 0xFFFF0000u) | (ctx.ebx & 0xFFFFu);
    crs[5] = (crs[5] & 0xFFFF0000u) | (ctx.edx & 0xFFFFu);
    crs[6] = (crs[6] & 0xFFFF0000u) | (ctx.ecx & 0xFFFFu);
    crs[7] = (crs[7] & 0xFFFF0000u) | (ctx.eax & 0xFFFFu);
    if (ctx.cf)
        crs[11] |= 1u;
    else
        crs[11] &= ~1u;
    x86_lin_wr_buf (&x86_cpus[0], crs_lin, (const uint8 *)crs, sizeof (crs));
    return 1u;
}

/* =========================================================================
 * Windows NT / 2000 / XP Kernel Driver Doorbell (HOSTFS_CMD_NT = 0x06)
 *
 * Uses a flat 64-byte HFS_NT_REQ structure passed by linear address in
 * HOSTFS_PORT_MAGIC (0x5640). Completely independent of DOS SDA/CDS/SFT and
 * Win9x VWIN32 so the same clean-room hostfs.sys works across NT 4.0,
 * Windows 2000, Windows XP (x86), and Windows Server 2003 (x86).
 * ========================================================================= */

static uint32 errno_to_nt (int e)
{
    switch (e) {
    case ENOENT:    return NT_STATUS_OBJECT_NAME_NOT_FOUND;
    case ENOTDIR:   return NT_STATUS_NOT_A_DIRECTORY;
    case EISDIR:    return NT_STATUS_FILE_IS_A_DIRECTORY;
    case EEXIST:    return NT_STATUS_OBJECT_NAME_COLLISION;
    case ENOTEMPTY: return NT_STATUS_DIRECTORY_NOT_EMPTY;
    case EXDEV:     return NT_STATUS_NOT_SAME_DEVICE;
    case EMFILE:
    case ENFILE:    return NT_STATUS_TOO_MANY_OPENED_FILES;
    case EROFS:     return NT_STATUS_MEDIA_WRITE_PROTECTED;
    case ENOSPC:
#ifdef EDQUOT
    case EDQUOT:
#endif
                    return NT_STATUS_DISK_FULL;
    case EACCES:
    case EPERM:     return NT_STATUS_ACCESS_DENIED;
    default:        return NT_STATUS_UNSUCCESSFUL;
    }
}

static uint32 stat_to_nt_attr (const struct stat *st, const char *name)
{
    uint32 attr = 0u;
    if (S_ISDIR (st->st_mode))
        attr |= NT_ATTR_DIRECTORY;
    else
        attr |= NT_ATTR_ARCHIVE;
    if ((st->st_mode & 0222u) == 0u || hfs.read_only)
        attr |= NT_ATTR_READONLY;
    if (name && name[0] == '.' && name[1] != '\0' &&
        !(name[1] == '.' && name[2] == '\0'))
        attr |= NT_ATTR_HIDDEN;
    if (attr == 0u)
        attr = NT_ATTR_NORMAL;
    return attr;
}

static t_bool nt_utf16le_to_utf8_rel (uint32 lin, uint32 byte_len,
                                      char *out, size_t out_sz)
{
    if (out_sz == 0)
        return FALSE;
    out[0] = '\0';
    if (byte_len == 0)
        return TRUE;
    if (byte_len > 1024u || (byte_len & 1u) != 0u)
        return FALSE;

    uint8 raw[1024];
    if (!x86_lin_rd_buf (&x86_cpus[0], lin, raw, byte_len))
        return FALSE;

    size_t pos = 0;
    uint32 nchars = byte_len / 2u;
    for (uint32 i = 0; i < nchars; i++) {
        uint16 ch = (uint16)((uint16)raw[i * 2] | ((uint16)raw[i * 2 + 1] << 8));
        if (ch == 0u)
            break;
        if (ch == '\\')
            ch = '/';
        /* Reject host-escape characters */
        if (ch == ':')
            return FALSE;
        if (ch < 0x80u) {
            if (pos + 2u > out_sz) return FALSE;
            out[pos++] = (char)ch;
        } else if (ch < 0x800u) {
            if (pos + 3u > out_sz) return FALSE;
            out[pos++] = (char)(0xC0u | (ch >> 6));
            out[pos++] = (char)(0x80u | (ch & 0x3Fu));
        } else {
            if (pos + 4u > out_sz) return FALSE;
            out[pos++] = (char)(0xE0u | (ch >> 12));
            out[pos++] = (char)(0x80u | ((ch >> 6) & 0x3Fu));
            out[pos++] = (char)(0x80u | (ch & 0x3Fu));
        }
    }
    out[pos] = '\0';

    /* Strip leading '/' and collapse duplicate '/', reject ".." segments */
    char clean[520];
    size_t cl = 0;
    char *p = out;
    while (*p == '/') p++;
    while (*p) {
        char *slash = strchr (p, '/');
        size_t sl = slash ? (size_t)(slash - p) : strlen (p);
        if (sl == 1u && p[0] == '.') {
            /* skip */
        } else if (sl == 2u && p[0] == '.' && p[1] == '.') {
            return FALSE;
        } else if (sl > 0) {
            if (cl > 0) {
                if (cl + 2u > sizeof (clean)) return FALSE;
                clean[cl++] = '/';
            }
            if (cl + sl + 1u > sizeof (clean)) return FALSE;
            memcpy (clean + cl, p, sl);
            cl += sl;
        }
        if (!slash) break;
        p = slash + 1;
        while (*p == '/') p++;
    }
    clean[cl] = '\0';
    if (cl + 1u > out_sz) return FALSE;
    memcpy (out, clean, cl + 1u);
    return TRUE;
}

static uint32 utf8_to_utf16le (const char *src, uint8 *dst, uint32 max_bytes)
{
    uint32 pos = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && pos + 2u <= max_bytes) {
        uint16 ch = '?';
        if (*p < 0x80u) {
            ch = *p++;
        } else if ((*p & 0xE0u) == 0xC0u && p[1]) {
            ch = (uint16)(((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu));
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u && p[1] && p[2]) {
            ch = (uint16)(((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu));
            p += 3;
        } else {
            p++;
        }
        dst[pos++] = (uint8)(ch & 0xFFu);
        dst[pos++] = (uint8)(ch >> 8);
    }
    return pos;
}

static void nt_pack_finfo (uint8 buf[HFS_NT_FINFO_SIZE], const struct stat *st,
                           const char *name, uint32 name_bytes)
{
    t_uint64 ct = unix_to_filetime (st->st_ctime);
    t_uint64 at = unix_to_filetime (st->st_atime);
    t_uint64 wt = unix_to_filetime (st->st_mtime);
    t_uint64 sz = S_ISDIR (st->st_mode) ? 0ULL : (t_uint64)st->st_size;
    uint32 attr = stat_to_nt_attr (st, name);
    memcpy (buf + 0x00, &ct, 8);
    memcpy (buf + 0x08, &at, 8);
    memcpy (buf + 0x10, &wt, 8);
    memcpy (buf + 0x18, &sz, 8);
    memcpy (buf + 0x20, &attr, 4);
    memcpy (buf + 0x24, &name_bytes, 4);
}

static int nt_alloc_slot (void)
{
    int res = -1;
    pthread_mutex_lock (&hostfs_slot_lock);
    for (uint32 i = 0; i < HOSTFS_MAX_FILES; i++) {
        if (!hfs.nt_files[i].in_use) {
            memset (&hfs.nt_files[i], 0, sizeof (hfs.nt_files[i]));
            hfs.nt_files[i].fd = -1;
            hfs.nt_files[i].in_use = TRUE;
            res = (int)i;
            break;
        }
    }
    pthread_mutex_unlock (&hostfs_slot_lock);
    return res;
}

static uint32 nt_req_rd32 (const uint8 *b, uint32 off)
{
    uint32 v;
    memcpy (&v, b + off, 4);
    return v;
}

static uint16 nt_req_rd16 (const uint8 *b, uint32 off)
{
    uint16 v;
    memcpy (&v, b + off, 2);
    return v;
}

static t_uint64 nt_req_rd64 (const uint8 *b, uint32 off)
{
    t_uint64 v;
    memcpy (&v, b + off, 8);
    return v;
}

static void nt_req_wr32 (uint8 *b, uint32 off, uint32 v)
{
    memcpy (b + off, &v, 4);
}

static void nt_req_wr64 (uint8 *b, uint32 off, t_uint64 v)
{
    memcpy (b + off, &v, 8);
}

static int nt_slot_acquire_fd (uint32 handle, t_bool *out_is_dir)
{
    if (handle == 0u || handle > HOSTFS_MAX_FILES)
        return -1;
    uint32 idx = handle - 1u;
    int fd = -1;
    pthread_mutex_lock (&hostfs_slot_lock);
    if (hfs.nt_files[idx].in_use && !hfs.nt_files[idx].closing) {
        hfs.nt_files[idx].refcnt++;
        fd = hfs.nt_files[idx].fd;
        if (out_is_dir) *out_is_dir = hfs.nt_files[idx].is_dir;
    }
    pthread_mutex_unlock (&hostfs_slot_lock);
    return fd;
}

static void nt_slot_release_fd (uint32 handle)
{
    if (handle == 0u || handle > HOSTFS_MAX_FILES)
        return;
    uint32 idx = handle - 1u;
    int close_fd = -1;
    t_bool do_free = FALSE;
    t_bool do_unlink = FALSE;
    t_bool is_dir = FALSE;
    char upath[PATH_MAX];
    HOSTFS_DIR_LIST old_dl = { NULL, 0, 0 };

    pthread_mutex_lock (&hostfs_slot_lock);
    if (hfs.nt_files[idx].in_use && hfs.nt_files[idx].refcnt > 0u) {
        hfs.nt_files[idx].refcnt--;
        if (hfs.nt_files[idx].refcnt == 0u && hfs.nt_files[idx].closing) {
            close_fd = hfs.nt_files[idx].fd;
            hfs.nt_files[idx].fd = -1;
            if (hfs.nt_files[idx].dir_loaded) {
                old_dl = hfs.nt_files[idx].dir_list;
                memset (&hfs.nt_files[idx].dir_list, 0, sizeof (HOSTFS_DIR_LIST));
                hfs.nt_files[idx].dir_loaded = FALSE;
            }
            if (hfs.nt_files[idx].delete_on_close && !hfs.read_only &&
                hfs.nt_files[idx].rel_path[0] != '\0') {
                do_unlink = TRUE;
                is_dir = hfs.nt_files[idx].is_dir;
                strcpy (upath, hfs.nt_files[idx].host_path);
            }
            hfs.nt_files[idx].in_use = FALSE;
            hfs.nt_files[idx].closing = FALSE;
            do_free = TRUE;
        }
    }
    pthread_mutex_unlock (&hostfs_slot_lock);

    if (close_fd >= 0)
        close (close_fd);
    if (old_dl.items)
        dir_list_free (&old_dl);
    if (do_unlink) {
        if (is_dir)
            rmdir (upath);
        else
            unlink (upath);
        hostfs_dir_cache_invalidate ();
    }
    (void)do_free;
}

static uint8 handle_nt (void)
{
    uint32 req_lin = hfs.lin_arg;
    uint8 req[HFS_NT_REQ_SIZE];
    if (!x86_lin_rd_buf (&x86_cpus[0], req_lin, req, sizeof (req)))
        return 0u;
    if (nt_req_rd32 (req, 0x00) != HFS_NT_MAGIC || nt_req_rd16 (req, 0x04) != HFS_NT_VERSION) {
        nt_req_wr32 (req, 0x08, NT_STATUS_INVALID_PARAMETER);
        x86_lin_wr_buf (&x86_cpus[0], req_lin, req, sizeof (req));
        return 0u;
    }

    uint16 op       = nt_req_rd16 (req, 0x06);
    uint32 handle   = nt_req_rd32 (req, 0x10);
    uint32 flags    = nt_req_rd32 (req, 0x14);
    uint32 path_lin = nt_req_rd32 (req, 0x18);
    uint32 path_len = nt_req_rd32 (req, 0x1C);
    uint32 buf_lin  = nt_req_rd32 (req, 0x20);
    uint32 buf_len  = nt_req_rd32 (req, 0x24);
    t_uint64 offset = nt_req_rd64 (req, 0x28);
    t_uint64 aux64  = nt_req_rd64 (req, 0x30);
    uint32 aux32    = nt_req_rd32 (req, 0x38);

    uint32 status = NT_STATUS_SUCCESS;
    uint32 info   = 0u;
    hfs.nt_calls++;

    if (!hfs.attached) {
        status = NT_STATUS_UNSUCCESSFUL;
        goto done;
    }

    switch (op) {
    case HFS_NT_OP_PING:
        hfs.nt_active = TRUE;
        info = hfs.read_only ? HFS_NT_CAP_READONLY : 0u;
        status = NT_STATUS_SUCCESS;
        break;

    case HFS_NT_OP_OPEN: {
        char rel[260];
        if (!nt_utf16le_to_utf8_rel (path_lin, path_len, rel, sizeof (rel))) {
            status = NT_STATUS_OBJECT_NAME_INVALID;
            break;
        }
        uint32 disp  = flags & 0xFFu;
        uint32 oflag = (flags >> 8) & 0xFFFFu;
        t_bool want_dir    = (oflag & HFS_NT_OF_DIRECTORY) != 0u;
        t_bool want_nondir = (oflag & HFS_NT_OF_NON_DIR) != 0u;
        t_bool want_write  = (oflag & HFS_NT_OF_WRITE) != 0u;
        t_bool del_close   = (oflag & HFS_NT_OF_DELETE_CLOSE) != 0u;
        t_bool target_dir  = (oflag & HFS_NT_OF_TARGET_DIR) != 0u;

        if (target_dir) {
            /* SL_OPEN_TARGET_DIRECTORY (NtSetInformationFile rename target):
             * open parent directory and report FILE_EXISTS(4) / FILE_DOES_NOT_EXIST(5). */
            char parent_rel[260], leaf[260], hparent[PATH_MAX], parent_lfn[260];
            split_rel_parent_leaf (rel, parent_rel, sizeof (parent_rel), leaf, sizeof (leaf));
            if (!hostfs_resolve_rel (parent_rel, FALSE, hparent, sizeof (hparent),
                                     parent_lfn, sizeof (parent_lfn), NULL, 0)) {
                status = NT_STATUS_OBJECT_PATH_NOT_FOUND;
                break;
            }
            struct stat pst;
            if (lstat (hparent, &pst) != 0 || !S_ISDIR (pst.st_mode)) {
                status = NT_STATUS_NOT_A_DIRECTORY;
                break;
            }
            char htarget[PATH_MAX];
            t_bool target_exists = hostfs_resolve_rel (rel, FALSE, htarget, sizeof (htarget),
                                                       NULL, 0, NULL, 0);
            int slot = nt_alloc_slot ();
            if (slot < 0) {
                status = NT_STATUS_TOO_MANY_OPENED_FILES;
                break;
            }
            pthread_mutex_lock (&hostfs_slot_lock);
            hfs.nt_files[slot].fd = -1;
            hfs.nt_files[slot].is_dir = TRUE;
            hfs.nt_files[slot].writable = !hfs.read_only;
            hfs.nt_files[slot].delete_on_close = FALSE;
            strcpy (hfs.nt_files[slot].host_path, hparent);
            strcpy (hfs.nt_files[slot].rel_path, parent_lfn);
            pthread_mutex_unlock (&hostfs_slot_lock);
            handle = (uint32)slot + 1u;
            info = target_exists ? 4u : 5u; /* FILE_EXISTS / FILE_DOES_NOT_EXIST */
            status = NT_STATUS_SUCCESS;
            break;
        }

        if (hfs.read_only && (want_write || del_close ||
            disp == HFS_NT_DISP_CREATE || disp == HFS_NT_DISP_SUPERSEDE ||
            disp == HFS_NT_DISP_OVERWRITE || disp == HFS_NT_DISP_OVERWRITE_IF)) {
            if (disp != HFS_NT_DISP_OPEN && disp != HFS_NT_DISP_OPEN_IF) {
                status = NT_STATUS_MEDIA_WRITE_PROTECTED;
                break;
            }
            want_write = FALSE;
        }

        char host_path[PATH_MAX];
        char lfn_rel[260];
        if (!hostfs_resolve_rel (rel, TRUE, host_path, sizeof (host_path),
                                 lfn_rel, sizeof (lfn_rel), NULL, 0)) {
            status = NT_STATUS_OBJECT_PATH_NOT_FOUND;
            break;
        }

        struct stat st;
        t_bool exists = (lstat (host_path, &st) == 0);
        if (exists && (S_ISLNK (st.st_mode) || !is_regular_or_dir_mode (st.st_mode))) {
            status = NT_STATUS_ACCESS_DENIED;
            break;
        }

        uint32 io_info = 1u; /* FILE_OPENED */
        if (exists) {
            t_bool is_dir = S_ISDIR (st.st_mode);
            if (disp == HFS_NT_DISP_CREATE) {
                status = NT_STATUS_OBJECT_NAME_COLLISION;
                break;
            }
            if (want_dir && !is_dir) {
                status = NT_STATUS_NOT_A_DIRECTORY;
                break;
            }
            if (want_nondir && is_dir) {
                status = NT_STATUS_FILE_IS_A_DIRECTORY;
                break;
            }
            int fd = -1;
            if (!is_dir) {
                int of = (want_write ? O_RDWR : O_RDONLY) | HOSTFS_OPEN_SAFE_FLAGS;
                if (disp == HFS_NT_DISP_SUPERSEDE ||
                    disp == HFS_NT_DISP_OVERWRITE ||
                    disp == HFS_NT_DISP_OVERWRITE_IF) {
                    of |= O_TRUNC;
                    io_info = 3u; /* FILE_OVERWRITTEN */
                }
                fd = open (host_path, of);
                if (fd < 0) {
                    status = errno_to_nt (errno);
                    break;
                }
                struct stat fst;
                if (fstat (fd, &fst) != 0 || !S_ISREG (fst.st_mode)) {
                    close (fd);
                    status = NT_STATUS_ACCESS_DENIED;
                    break;
                }
            }
            int slot = nt_alloc_slot ();
            if (slot < 0) {
                if (fd >= 0) close (fd);
                status = NT_STATUS_TOO_MANY_OPENED_FILES;
                break;
            }
            pthread_mutex_lock (&hostfs_slot_lock);
            hfs.nt_files[slot].fd = fd;
            hfs.nt_files[slot].is_dir = is_dir;
            hfs.nt_files[slot].writable = want_write && !hfs.read_only;
            hfs.nt_files[slot].delete_on_close = del_close;
            strcpy (hfs.nt_files[slot].host_path, host_path);
            strcpy (hfs.nt_files[slot].rel_path, lfn_rel);
            pthread_mutex_unlock (&hostfs_slot_lock);
            handle = (uint32)slot + 1u;
            info = io_info;
            offset = (is_dir || io_info == 3u) ? 0ULL : (t_uint64)st.st_size;
            status = NT_STATUS_SUCCESS;
        } else {
            if (disp == HFS_NT_DISP_OPEN || disp == HFS_NT_DISP_OVERWRITE) {
                status = NT_STATUS_OBJECT_NAME_NOT_FOUND;
                break;
            }
            if (hfs.read_only) {
                status = NT_STATUS_MEDIA_WRITE_PROTECTED;
                break;
            }
            if (want_dir) {
                if (mkdir (host_path, 0755) != 0) {
                    status = errno_to_nt (errno);
                    break;
                }
                hostfs_dir_cache_invalidate ();
                int slot = nt_alloc_slot ();
                if (slot < 0) {
                    status = NT_STATUS_TOO_MANY_OPENED_FILES;
                    break;
                }
                pthread_mutex_lock (&hostfs_slot_lock);
                hfs.nt_files[slot].fd = -1;
                hfs.nt_files[slot].is_dir = TRUE;
                hfs.nt_files[slot].writable = TRUE;
                hfs.nt_files[slot].delete_on_close = del_close;
                strcpy (hfs.nt_files[slot].host_path, host_path);
                strcpy (hfs.nt_files[slot].rel_path, lfn_rel);
                pthread_mutex_unlock (&hostfs_slot_lock);
                handle = (uint32)slot + 1u;
                info = 2u; /* FILE_CREATED */
                status = NT_STATUS_SUCCESS;
            } else {
                int of = O_RDWR | O_CREAT | O_EXCL | HOSTFS_OPEN_SAFE_FLAGS;
                int fd = open (host_path, of, 0644);
                if (fd < 0) {
                    status = errno_to_nt (errno);
                    break;
                }
                hostfs_dir_cache_invalidate ();
                int slot = nt_alloc_slot ();
                if (slot < 0) {
                    close (fd);
                    status = NT_STATUS_TOO_MANY_OPENED_FILES;
                    break;
                }
                pthread_mutex_lock (&hostfs_slot_lock);
                hfs.nt_files[slot].fd = fd;
                hfs.nt_files[slot].is_dir = FALSE;
                hfs.nt_files[slot].writable = TRUE;
                hfs.nt_files[slot].delete_on_close = del_close;
                strcpy (hfs.nt_files[slot].host_path, host_path);
                strcpy (hfs.nt_files[slot].rel_path, lfn_rel);
                pthread_mutex_unlock (&hostfs_slot_lock);
                handle = (uint32)slot + 1u;
                info = 2u; /* FILE_CREATED */
                status = NT_STATUS_SUCCESS;
            }
        }
        break;
    }

    case HFS_NT_OP_CLOSE: {
        if (handle == 0u || handle > HOSTFS_MAX_FILES) {
            status = NT_STATUS_INVALID_HANDLE;
            break;
        }
        uint32 idx = handle - 1u;
        int close_fd = -1;
        t_bool do_unlink = FALSE;
        t_bool is_dir = FALSE;
        char upath[PATH_MAX];
        HOSTFS_DIR_LIST old_dl = { NULL, 0, 0 };

        pthread_mutex_lock (&hostfs_slot_lock);
        if (!hfs.nt_files[idx].in_use) {
            pthread_mutex_unlock (&hostfs_slot_lock);
            status = NT_STATUS_INVALID_HANDLE;
            break;
        }
        if (hfs.nt_files[idx].refcnt == 0u) {
            close_fd = hfs.nt_files[idx].fd;
            hfs.nt_files[idx].fd = -1;
            if (hfs.nt_files[idx].dir_loaded) {
                old_dl = hfs.nt_files[idx].dir_list;
                memset (&hfs.nt_files[idx].dir_list, 0, sizeof (HOSTFS_DIR_LIST));
                hfs.nt_files[idx].dir_loaded = FALSE;
            }
            if (hfs.nt_files[idx].delete_on_close && !hfs.read_only &&
                hfs.nt_files[idx].rel_path[0] != '\0') {
                do_unlink = TRUE;
                is_dir = hfs.nt_files[idx].is_dir;
                strcpy (upath, hfs.nt_files[idx].host_path);
            }
            hfs.nt_files[idx].in_use = FALSE;
            hfs.nt_files[idx].closing = FALSE;
        } else {
            hfs.nt_files[idx].closing = TRUE;
        }
        pthread_mutex_unlock (&hostfs_slot_lock);

        if (close_fd >= 0) close (close_fd);
        if (old_dl.items) dir_list_free (&old_dl);
        if (do_unlink) {
            if (is_dir)
                rmdir (upath);
            else
                unlink (upath);
            hostfs_dir_cache_invalidate ();
        }
        status = NT_STATUS_SUCCESS;
        break;
    }

    case HFS_NT_OP_READ: {
        t_bool is_dir = FALSE;
        int fd = nt_slot_acquire_fd (handle, &is_dir);
        if (fd < 0) {
            status = is_dir ? NT_STATUS_FILE_IS_A_DIRECTORY : NT_STATUS_INVALID_HANDLE;
            if (is_dir) nt_slot_release_fd (handle);
            break;
        }
        uint32 chunk = buf_len;
        if (chunk > 65536u) chunk = 65536u;
        uint8 *kbuf = (uint8 *)malloc (chunk ? chunk : 1u);
        if (!kbuf) {
            nt_slot_release_fd (handle);
            status = NT_STATUS_UNSUCCESSFUL;
            break;
        }
        x86_io_lock_release ();
        ssize_t n = pread (fd, kbuf, chunk, (off_t)offset);
        int saved_err = errno;
        x86_io_lock_acquire ();
        nt_slot_release_fd (handle);
        if (n < 0) {
            status = errno_to_nt (saved_err);
        } else if (n == 0) {
            status = NT_STATUS_END_OF_FILE;
        } else {
            if (!x86_lin_wr_buf (&x86_cpus[0], buf_lin, kbuf, (uint32)n))
                status = NT_STATUS_ACCESS_DENIED;
            else {
                info = (uint32)n;
                hfs.bytes_read += (t_uint64)n;
                status = NT_STATUS_SUCCESS;
            }
        }
        free (kbuf);
        break;
    }

    case HFS_NT_OP_WRITE: {
        if (hfs.read_only) {
            status = NT_STATUS_MEDIA_WRITE_PROTECTED;
            break;
        }
        t_bool is_dir = FALSE;
        int fd = nt_slot_acquire_fd (handle, &is_dir);
        if (fd < 0) {
            status = is_dir ? NT_STATUS_FILE_IS_A_DIRECTORY : NT_STATUS_INVALID_HANDLE;
            if (is_dir) nt_slot_release_fd (handle);
            break;
        }
        uint32 chunk = buf_len;
        if (chunk > 65536u) chunk = 65536u;
        uint8 *kbuf = (uint8 *)malloc (chunk ? chunk : 1u);
        if (!kbuf) {
            nt_slot_release_fd (handle);
            status = NT_STATUS_UNSUCCESSFUL;
            break;
        }
        if (chunk > 0u && !x86_lin_rd_buf (&x86_cpus[0], buf_lin, kbuf, chunk)) {
            free (kbuf);
            nt_slot_release_fd (handle);
            status = NT_STATUS_ACCESS_DENIED;
            break;
        }
        x86_io_lock_release ();
        off_t woff = (off_t)offset;
        if (offset == 0xFFFFFFFFFFFFFFFFULL) {
            struct stat wst;
            woff = (fstat (fd, &wst) == 0) ? wst.st_size : 0;
            offset = (t_uint64)woff;
        }
        ssize_t n = pwrite (fd, kbuf, chunk, woff);
        int saved_err = errno;
        x86_io_lock_acquire ();
        nt_slot_release_fd (handle);
        free (kbuf);
        if (n < 0) {
            status = errno_to_nt (saved_err);
        } else {
            info = (uint32)n;
            hfs.bytes_written += (t_uint64)n;
            hostfs_dir_cache_invalidate ();
            status = NT_STATUS_SUCCESS;
        }
        break;
    }

    case HFS_NT_OP_QUERY_INFO: {
        if (handle == 0u || handle > HOSTFS_MAX_FILES || buf_len < HFS_NT_FINFO_SIZE) {
            status = NT_STATUS_INVALID_PARAMETER;
            break;
        }
        uint32 idx = handle - 1u;
        if (!hfs.nt_files[idx].in_use) {
            status = NT_STATUS_INVALID_HANDLE;
            break;
        }
        struct stat st;
        int rc = (hfs.nt_files[idx].fd >= 0) ?
                 fstat (hfs.nt_files[idx].fd, &st) :
                 lstat (hfs.nt_files[idx].host_path, &st);
        if (rc != 0) {
            status = errno_to_nt (errno);
            break;
        }
        const char *base = strrchr (hfs.nt_files[idx].rel_path, '/');
        base = base ? base + 1 : hfs.nt_files[idx].rel_path;
        uint8 finfo[HFS_NT_FINFO_SIZE];
        nt_pack_finfo (finfo, &st, base, 0u);
        if (!x86_lin_wr_buf (&x86_cpus[0], buf_lin, finfo, sizeof (finfo)))
            status = NT_STATUS_ACCESS_DENIED;
        else {
            info = HFS_NT_FINFO_SIZE;
            status = NT_STATUS_SUCCESS;
        }
        break;
    }

    case HFS_NT_OP_SET_INFO: {
        if (handle == 0u || handle > HOSTFS_MAX_FILES) {
            status = NT_STATUS_INVALID_HANDLE;
            break;
        }
        uint32 idx = handle - 1u;
        if (!hfs.nt_files[idx].in_use) {
            status = NT_STATUS_INVALID_HANDLE;
            break;
        }
        if (hfs.read_only) {
            status = NT_STATUS_MEDIA_WRITE_PROTECTED;
            break;
        }
        if (aux32 == HFS_NT_SET_EOF) {
            t_bool is_dir = FALSE;
            int fd = nt_slot_acquire_fd (handle, &is_dir);
            if (fd < 0) {
                status = is_dir ? NT_STATUS_FILE_IS_A_DIRECTORY : NT_STATUS_INVALID_HANDLE;
                if (is_dir) nt_slot_release_fd (handle);
                break;
            }
            x86_io_lock_release ();
            int rc = ftruncate (fd, (off_t)offset);
            int saved_err = errno;
            x86_io_lock_acquire ();
            nt_slot_release_fd (handle);
            if (rc != 0)
                status = errno_to_nt (saved_err);
            else {
                hostfs_dir_cache_invalidate ();
                status = NT_STATUS_SUCCESS;
            }
        } else if (aux32 == HFS_NT_SET_DELETE) {
            if (hfs.nt_files[idx].is_dir && hfs.nt_files[idx].rel_path[0] == '\0') {
                status = NT_STATUS_ACCESS_DENIED;
                break;
            }
            hfs.nt_files[idx].delete_on_close = (aux64 != 0u);
            status = NT_STATUS_SUCCESS;
        } else if (aux32 == HFS_NT_SET_RENAME) {
            char raw_rel[260], dst_rel[524];
            if (!nt_utf16le_to_utf8_rel (buf_lin, buf_len, raw_rel, sizeof (raw_rel)) ||
                raw_rel[0] == '\0') {
                status = NT_STATUS_OBJECT_NAME_INVALID;
                break;
            }
            const char *p = raw_rel;
            /* Strip NT namespace prefixes (\??\Z:\ or \Device\HostFS\) */
            if (p[0] == '?' && p[1] == '?' && p[2] == '/' && p[3] && p[4] == ':' && p[5] == '/')
                p += 6;
            else if (strncasecmp (p, "Device/HostFS/", 14) == 0)
                p += 14;
            else if (p[0] && p[1] == ':' && p[2] == '/')
                p += 3;
            if (*p == '\0') {
                status = NT_STATUS_OBJECT_NAME_INVALID;
                break;
            }
            /* If TargetFileObject directory handle was supplied and name is relative, join */
            uint32 tdir_h = (uint32)aux64;
            if (tdir_h > 0u && tdir_h <= HOSTFS_MAX_FILES &&
                hfs.nt_files[tdir_h - 1u].in_use && hfs.nt_files[tdir_h - 1u].is_dir &&
                strchr (p, '/') == NULL) {
                const char *trel = hfs.nt_files[tdir_h - 1u].rel_path;
                if (trel[0] != '\0')
                    snprintf (dst_rel, sizeof (dst_rel), "%s/%s", trel, p);
                else
                    snprintf (dst_rel, sizeof (dst_rel), "%s", p);
            } else {
                snprintf (dst_rel, sizeof (dst_rel), "%s", p);
            }
            char hdst[PATH_MAX], dst_lfn[260];
            if (!hostfs_resolve_rel (dst_rel, TRUE, hdst, sizeof (hdst),
                                     dst_lfn, sizeof (dst_lfn), NULL, 0)) {
                status = NT_STATUS_OBJECT_PATH_NOT_FOUND;
                break;
            }
            if ((flags & 1u) != 0u && strcmp (hfs.nt_files[idx].host_path, hdst) != 0) {
                struct stat dst_st;
                if (lstat (hdst, &dst_st) == 0 && S_ISREG (dst_st.st_mode))
                    unlink (hdst);
            }
            uint16 dos_err = 0;
            if (!hostfs_safe_rename (hfs.nt_files[idx].host_path, hdst, &dos_err)) {
                status = (dos_err == DOS_ERR_ACCESS) ?
                         NT_STATUS_OBJECT_NAME_COLLISION : NT_STATUS_UNSUCCESSFUL;
            } else {
                strcpy (hfs.nt_files[idx].host_path, hdst);
                strcpy (hfs.nt_files[idx].rel_path, dst_lfn);
                hostfs_dir_cache_invalidate ();
                status = NT_STATUS_SUCCESS;
            }
        } else if (aux32 == HFS_NT_SET_BASIC) {
            /* Update mtime if provided as non-zero FILETIME in offset */
            if (offset != 0ULL && offset > 116444736000000000ULL) {
                time_t wt = (time_t)((offset - 116444736000000000ULL) / 10000000ULL);
                struct utimbuf ut;
                ut.actime = wt;
                ut.modtime = wt;
                utime (hfs.nt_files[idx].host_path, &ut);
            }
            status = NT_STATUS_SUCCESS;
        } else {
            status = NT_STATUS_INVALID_PARAMETER;
        }
        break;
    }

    case HFS_NT_OP_READDIR: {
        if (handle == 0u || handle > HOSTFS_MAX_FILES || buf_len < HFS_NT_FINFO_SIZE + 2u) {
            status = NT_STATUS_INVALID_PARAMETER;
            break;
        }
        uint32 idx = handle - 1u;
        HOSTFS_NT_SLOT *s = &hfs.nt_files[idx];
        if (!s->in_use || !s->is_dir) {
            status = NT_STATUS_INVALID_HANDLE;
            break;
        }
        t_bool restart = ((flags >> 16) & HFS_NT_RF_RESTART) != 0u;
        if (restart || !s->dir_loaded) {
            char pat[260];
            if (path_len > 0u) {
                if (!nt_utf16le_to_utf8_rel (path_lin, path_len, pat, sizeof (pat)))
                    strcpy (pat, "*");
            } else {
                strcpy (pat, "*");
            }
            if (pat[0] == '\0')
                strcpy (pat, "*");
            strcpy (s->dir_pat, pat);
            if (s->dir_loaded) {
                dir_list_free (&s->dir_list);
                s->dir_loaded = FALSE;
            }
            if (!hostfs_scan_dir (s->host_path, (s->rel_path[0] != '\0'), &s->dir_list)) {
                status = NT_STATUS_ACCESS_DENIED;
                break;
            }
            s->dir_loaded = TRUE;
            aux32 = 0u;
        }

        uint32 cur = aux32;
        t_bool found = FALSE;
        while (cur < s->dir_list.count) {
            const HOSTFS_DIR_ENT *e = &s->dir_list.items[cur++];
            if (s->dir_pat[0] == '\0' || strcmp (s->dir_pat, "*") == 0 ||
                strcmp (s->dir_pat, "*.*") == 0 ||
                lfn_wildcard_match (s->dir_pat, e->lfn) ||
                lfn_wildcard_match (s->dir_pat, e->sfn)) {
                uint8 out[HFS_NT_FINFO_SIZE + 520];
                struct stat st;
                memset (&st, 0, sizeof (st));
                st.st_mode = (e->attr & DOS_ATTR_DIR) ? (S_IFDIR | 0755) : (S_IFREG | 0644);
                if (e->attr & DOS_ATTR_RO)
                    st.st_mode &= ~0222u;
                st.st_size  = (off_t)e->size;
                st.st_mtime = e->mtime;
                st.st_atime = e->atime;
                st.st_ctime = e->ctime;
                uint32 max_nb = buf_len - HFS_NT_FINFO_SIZE;
                if (max_nb > 520u) max_nb = 520u;
                uint32 nb = utf8_to_utf16le (e->lfn, out + HFS_NT_FINFO_SIZE, max_nb);
                nt_pack_finfo (out, &st, e->lfn, nb);
                if (!x86_lin_wr_buf (&x86_cpus[0], buf_lin, out, HFS_NT_FINFO_SIZE + nb)) {
                    status = NT_STATUS_ACCESS_DENIED;
                } else {
                    info = HFS_NT_FINFO_SIZE + nb;
                    status = NT_STATUS_SUCCESS;
                }
                found = TRUE;
                break;
            }
        }
        aux32 = cur;
        if (!found)
            status = NT_STATUS_NO_MORE_FILES;
        break;
    }

    case HFS_NT_OP_QUERY_VOL: {
        if (buf_len < HFS_NT_VOLINFO_SIZE) {
            status = NT_STATUS_INVALID_PARAMETER;
            break;
        }
        t_uint64 total = 2147483648ULL;
        t_uint64 avail = 1073741824ULL;
        hostfs_query_disk_space (hfs.root, &total, &avail);
        /* Clamp slightly below 2 GB? No, 64-bit AllocationUnits handles > 4 GB cleanly */
        uint32 ssz = 512u;
        uint32 spc = 8u;
        uint8 vbuf[HFS_NT_VOLINFO_SIZE];
        memcpy (vbuf + 0x00, &total, 8);
        memcpy (vbuf + 0x08, &avail, 8);
        memcpy (vbuf + 0x10, &ssz, 4);
        memcpy (vbuf + 0x14, &spc, 4);
        if (!x86_lin_wr_buf (&x86_cpus[0], buf_lin, vbuf, sizeof (vbuf)))
            status = NT_STATUS_ACCESS_DENIED;
        else {
            info = HFS_NT_VOLINFO_SIZE;
            status = NT_STATUS_SUCCESS;
        }
        break;
    }

    case HFS_NT_OP_FLUSH: {
        t_bool is_dir = FALSE;
        int fd = nt_slot_acquire_fd (handle, &is_dir);
        if (fd < 0) {
            if (is_dir) nt_slot_release_fd (handle);
            status = is_dir ? NT_STATUS_SUCCESS : NT_STATUS_INVALID_HANDLE;
            break;
        }
        x86_io_lock_release ();
        fsync (fd);
        x86_io_lock_acquire ();
        nt_slot_release_fd (handle);
        status = NT_STATUS_SUCCESS;
        break;
    }

    case HFS_NT_OP_TRUNCATE: {
        if (hfs.read_only) {
            status = NT_STATUS_MEDIA_WRITE_PROTECTED;
            break;
        }
        t_bool is_dir = FALSE;
        int fd = nt_slot_acquire_fd (handle, &is_dir);
        if (fd < 0) {
            if (is_dir) nt_slot_release_fd (handle);
            status = is_dir ? NT_STATUS_FILE_IS_A_DIRECTORY : NT_STATUS_INVALID_HANDLE;
            break;
        }
        x86_io_lock_release ();
        int rc = ftruncate (fd, (off_t)offset);
        int saved_err = errno;
        x86_io_lock_acquire ();
        nt_slot_release_fd (handle);
        if (rc != 0)
            status = errno_to_nt (saved_err);
        else {
            hostfs_dir_cache_invalidate ();
            status = NT_STATUS_SUCCESS;
        }
        break;
    }

    default:
        status = NT_STATUS_INVALID_PARAMETER;
        break;
    }

done:
    if (hfs.trace)
        fprintf (stderr,
                 "HOSTFS-NT: op=%u h=%u flags=0x%x plen=%u blen=%u off=%llu aux32=%u -> st=0x%08x info=%u\n",
                 op, handle, flags, path_len, buf_len,
                 (unsigned long long)offset, aux32, status, info);
    nt_req_wr32 (req, 0x08, status);
    nt_req_wr32 (req, 0x0C, info);
    nt_req_wr32 (req, 0x10, handle);
    nt_req_wr32 (req, 0x28, (uint32)(offset & 0xFFFFFFFFULL));
    nt_req_wr32 (req, 0x2C, (uint32)(offset >> 32));
    nt_req_wr32 (req, 0x38, aux32);
    x86_lin_wr_buf (&x86_cpus[0], req_lin, req, sizeof (req));
    return (status == NT_STATUS_SUCCESS) ? 1u : 0u;
}

static t_bool hostfs_io_wr (uint16 port, uint32 val, uint32 size)
{
    if (port < HOSTFS_PORT_BASE || port > HOSTFS_PORT_END)
        return FALSE;
    (void)size;
    switch (port) {
    case HOSTFS_PORT_MAGIC:
        hfs.lin_arg = val;
        return TRUE;
    case HOSTFS_PORT_SEG:
        hfs.frame_seg = (uint16)(val & 0xFFFFu);
        return TRUE;
    case HOSTFS_PORT_OFF:
        hfs.frame_off = (uint16)(val & 0xFFFFu);
        return TRUE;
    case HOSTFS_PORT_CMD:
        switch ((uint8)(val & 0xFFu)) {
        case HOSTFS_CMD_INIT:
            hfs.last_result = handle_init ();
            break;
        case HOSTFS_CMD_INT2F:
            hfs.last_result = handle_int2f ();
            break;
        case HOSTFS_CMD_INT21LFN:
            hfs.last_result = handle_int21_lfn ();
            break;
        case HOSTFS_CMD_VXD_INIT:
            hfs.last_result = handle_vxd_init ();
            break;
        case HOSTFS_CMD_VXD_W32:
            hfs.last_result = handle_vxd_w32 ();
            break;
        case HOSTFS_CMD_VXD_V86:
            hfs.last_result = handle_vxd_v86 ();
            break;
        case HOSTFS_CMD_NT:
            hfs.last_result = handle_nt ();
            break;
        default:
            hfs.last_result = 0u;
            break;
        }
        return TRUE;
    default:
        return TRUE;
    }
}

static void hostfs_bus_reset (const X86_BUS_CB *cb)
{
    (void)cb;
    close_all_slots ();
    hfs.inited = FALSE;
    hfs.vxd_active = FALSE;
    hfs.nt_active = FALSE;
    hfs.last_w32_err = 0u;
    hfs.cwd_rel[0] = '\0';
}

static const X86_PERIPH_OPS hostfs_periph_ops = {
    "HOSTFS",
    hostfs_io_rd,
    hostfs_io_wr,
    NULL,
    NULL,
    hostfs_bus_reset
};

void x86_hostfs_register (void)
{
    if (!hostfs_registered) {
        x86_register_periph (&hostfs_periph_ops);
        hostfs_registered = TRUE;
    }
}

/* =========================================================================
 * SIMH Device Interface (ATTACH HOSTFS <dir>, SET RO/RW/TRACE, SHOW STATE)
 * ========================================================================= */

static t_stat hostfs_attach (UNIT *uptr, CONST char *cptr)
{
    if (!cptr || !*cptr)
        return SCPE_2FARG;
    struct stat st;
    if (stat (cptr, &st) != 0 || !S_ISDIR (st.st_mode)) {
        sim_printf ("HOSTFS: '%s' is not an existing directory\n", cptr);
        return SCPE_OPENERR;
    }
    char resolved[PATH_MAX];
    if (!realpath (cptr, resolved)) {
        size_t cl = strlen (cptr);
        if (cl >= sizeof (resolved))
            return SCPE_ARG;
        strcpy (resolved, cptr);
    }

    close_all_slots ();
    strcpy (hfs.root, resolved);
    hfs.attached = TRUE;
    hfs.cwd_rel[0] = '\0';
    hfs.read_only = (sim_switches & SWMASK ('R')) ? TRUE : FALSE;

    free (uptr->filename);
    uptr->filename = (char *)calloc (strlen (resolved) + 1u, 1u);
    if (uptr->filename)
        strcpy (uptr->filename, resolved);
    uptr->flags |= UNIT_ATT;
    if (hfs.read_only)
        uptr->flags |= UNIT_RO;
    else
        uptr->flags &= ~UNIT_RO;
    return SCPE_OK;
}

static t_stat hostfs_detach (UNIT *uptr)
{
    close_all_slots ();
    hfs.attached = FALSE;
    hfs.inited = FALSE;
    hfs.root[0] = '\0';
    free (uptr->filename);
    uptr->filename = NULL;
    uptr->flags &= ~(UNIT_ATT | UNIT_RO);
    return SCPE_OK;
}

static t_stat hostfs_reset (DEVICE *dptr)
{
    (void)dptr;
    close_all_slots ();
    hfs.inited = FALSE;
    hfs.vxd_active = FALSE;
    hfs.nt_active = FALSE;
    hfs.last_w32_err = 0u;
    hfs.cwd_rel[0] = '\0';
    return SCPE_OK;
}

static t_stat hostfs_set_ro (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)cptr;
    (void)desc;
    hfs.read_only = (val != 0);
    hostfs_dir_cache_invalidate ();
    if (hfs.read_only)
        uptr->flags |= UNIT_RO;
    else
        uptr->flags &= ~UNIT_RO;
    return SCPE_OK;
}

static t_stat hostfs_set_trace (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr;
    (void)cptr;
    (void)desc;
    hfs.trace = (val != 0);
    return SCPE_OK;
}

static t_stat hostfs_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    uint32 open_cnt = 0, nt_open = 0;
    for (uint32 i = 0; i < HOSTFS_MAX_FILES; i++) {
        if (hfs.files[i].in_use) open_cnt++;
        if (hfs.nt_files[i].in_use) nt_open++;
    }
    fprintf (st, "HOSTFS: %s root='%s' mode=%s driver=%s",
             hfs.attached ? "attached" : "detached",
             hfs.attached ? hfs.root : "",
             hfs.read_only ? "RO" : "RW",
             hfs.inited ? "active" : (hfs.nt_active ? "NT" : "not-loaded"));
    if (hfs.inited)
        fprintf (st, " drive=%c: dos=%u.%u cwd='\\%s'",
                 'A' + hfs.drive_idx, hfs.dos_major, hfs.dos_minor, hfs.cwd_rel);
    if (hfs.vxd_active)
        fprintf (st, " vxd=active");
    if (hfs.inited && hfs.nt_active)
        fprintf (st, " nt_drv=active");
    fprintf (st, " open=%u nt_open=%u int2f=%llu lfn=%llu w32_lfn=%llu nt=%llu rd=%lluB wr=%lluB\n",
             open_cnt, nt_open,
             (unsigned long long)hfs.int2f_calls,
             (unsigned long long)hfs.lfn_calls,
             (unsigned long long)hfs.w32_lfn_calls,
             (unsigned long long)hfs.nt_calls,
             (unsigned long long)hfs.bytes_read,
             (unsigned long long)hfs.bytes_written);
    return SCPE_OK;
}

static const char *hostfs_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Paravirtual Host Filesystem Redirector (INT 2Fh + Win95 LFN)";
}

static UNIT hostfs_unit = {
    UDATA (NULL, UNIT_ATTABLE | UNIT_ROABLE, 0)
};

static MTAB hostfs_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "RO",      &hostfs_set_ro,    NULL, NULL, "Set read-only mode" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "RW",      &hostfs_set_ro,    NULL, NULL, "Set read-write mode" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "TRACE",   &hostfs_set_trace, NULL, NULL, "Enable stderr trace" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOTRACE", &hostfs_set_trace, NULL, NULL, "Disable stderr trace" },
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
