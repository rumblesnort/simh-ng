/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_hostfs.h: Shared clean-room firmware HOSTFS MMIO doorbell device
 *
 * Implements the 4-register little-endian doorbell and 64-byte HOSTFS_REQ
 * protocol defined in HOSTFS_FIRMWARE_SPEC.md §2. Reused across all Alpha
 * boards (clipper, miata, alcor, dec3000).
 */

#ifndef ALPHA_HOSTFS_H
#define ALPHA_HOSTFS_H

#include "alpha_defs.h"
#include <stddef.h>

/* Uniform paravirtual 16-byte MMIO window (fits within EV4/EV5 40-bit PA_MASK
   and EV6 44-bit PA_MASK; disjoint from RAM, ROMBASE, CIA, Tsunami, KN15AA). */
#define ALPHA_HOSTFS_MMIO_BASE  0x000000FFE0000000ULL
#define ALPHA_HOSTFS_MMIO_SIZE  0x10ULL
#define ALPHA_HOSTFS_MMIO_END   (ALPHA_HOSTFS_MMIO_BASE + ALPHA_HOSTFS_MMIO_SIZE)

/* Doorbell register offsets (32-bit little-endian) [HOSTFS_FIRMWARE_SPEC] §2 */
#define ALPHA_HOSTFS_REG_MAGIC      0x00u
#define ALPHA_HOSTFS_REG_REQ_PA_LO  0x04u
#define ALPHA_HOSTFS_REG_REQ_PA_HI  0x08u
#define ALPHA_HOSTFS_REG_DOORBELL   0x0Cu

#define ALPHA_HOSTFS_MAGIC          0x48463031u     /* "HF01" */

/* Operations */
#define HOSTFS_OP_OPEN              1u
#define HOSTFS_OP_READ              2u
#define HOSTFS_OP_WRITE             3u
#define HOSTFS_OP_CLOSE             4u
#define HOSTFS_OP_STAT              5u
#define HOSTFS_OP_READDIR           6u

/* Open flags */
#define HOSTFS_O_RDONLY             0u
#define HOSTFS_O_WRONLY             1u
#define HOSTFS_O_RDWR               2u
#define HOSTFS_O_CREAT              4u
#define HOSTFS_O_TRUNC              8u

/* Mode values */
#define HOSTFS_MODE_FILE            1u
#define HOSTFS_MODE_DIR             2u

/* POSIX-style negative error codes */
#define HOSTFS_OK                   0
#define HOSTFS_ENOENT               (-2)
#define HOSTFS_EIO                  (-5)
#define HOSTFS_EBADF                (-9)
#define HOSTFS_EACCES               (-13)
#define HOSTFS_EINVAL               (-22)
#define HOSTFS_EMFILE               (-24)
#define HOSTFS_EROFS                (-30)
#define HOSTFS_ENAMETOOLONG         (-36)

#define ALPHA_HOSTFS_MAX_FDS        32
#define ALPHA_HOSTFS_MAX_XFER       65536u
#define ALPHA_HOSTFS_MAX_PATH       1024u

/* Exact 64-byte wire descriptor (target-native little-endian) */
typedef struct {
    uint32   op;
    uint32   flags;
    int32    fd;
    int32    status;
    t_uint64 offset;
    t_uint64 buf_pa;
    uint32   buf_len;
    uint32   path_len;
    t_uint64 path_pa;
    t_uint64 file_size;
    uint32   mode;
    uint32   reserved;
} HOSTFS_REQ;

typedef enum {
    ALPHA_HOSTFS_OS_AUTO = 0,
    ALPHA_HOSTFS_OS_TRU64,
    ALPHA_HOSTFS_OS_VMS,
    ALPHA_HOSTFS_OS_NETBSD,
    ALPHA_HOSTFS_OS_OPENBSD,
    ALPHA_HOSTFS_OS_FREEBSD,
    ALPHA_HOSTFS_OS_LINUX,
    ALPHA_HOSTFS_OS_WINNT
} AlphaHostfsOS;

extern DEVICE hostfs_dev;

t_bool        alpha_hostfs_read          (t_uint64 pa, t_uint64 *val, uint32 lnt);
t_bool        alpha_hostfs_write         (t_uint64 pa, t_uint64 val, uint32 lnt);
t_bool        alpha_hostfs_get_root_copy (char *buf, size_t sz, t_bool *ro_out);
int           alpha_hostfs_get_root_cstr (char *buf, size_t sz);
AlphaHostfsOS alpha_hostfs_get_os        (void);
const char   *alpha_hostfs_get_os_name   (void);

#endif /* ALPHA_HOSTFS_H */
