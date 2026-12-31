/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * mips_hostfs.h: Clean-room Tier 1 Firmware HostFS paravirtual device for SIMH MIPS
 *
 * Clean-Room Sources Cited:
 *   [SIMH-HOSTFS] simh-ng Clean-Room Firmware HOSTFS Specification
 *                 (HOSTFS_FIRMWARE_SPEC.md): 4-register target-endian MMIO
 *                 doorbell and 64-byte HOSTFS_REQ descriptor.
 */

#ifndef _MIPS_HOSTFS_H_
#define _MIPS_HOSTFS_H_ 0

#include "mips_defs.h"

/* Standard unused MMIO physical base addresses per board [SIMH-HOSTFS] */
#define MIPS_HOSTFS_PHYS_BASE   0x1FBF0000ULL /* ds5900/kn05, ip22, news5000 */
#define MIPS_HOSTFS_MMIO_SIZE   0x10ULL       /* 4 x 32-bit registers */

/* MMIO register offsets [SIMH-HOSTFS] §2 */
#define HOSTFS_REG_MAGIC        0x00u /* RO: 0x48463031 ("HF01") if attached, 0 if detached */
#define HOSTFS_REG_REQ_PA_LO    0x04u /* RW: low 32 bits of HOSTFS_REQ physical address */
#define HOSTFS_REG_REQ_PA_HI    0x08u /* RW: high 32 bits of HOSTFS_REQ physical address */
#define HOSTFS_REG_DOORBELL     0x0Cu /* W: execute request; R: last status */

#define HOSTFS_MAGIC_VAL        0x48463031u /* "HF01" */

/* Request opcodes [SIMH-HOSTFS] §2 */
#define HOSTFS_OP_OPEN          1u
#define HOSTFS_OP_READ          2u
#define HOSTFS_OP_WRITE         3u
#define HOSTFS_OP_CLOSE         4u
#define HOSTFS_OP_STAT          5u
#define HOSTFS_OP_READDIR       6u

/* Open flags [SIMH-HOSTFS] §2 */
#define HOSTFS_O_RDONLY         0u
#define HOSTFS_O_WRONLY         1u
#define HOSTFS_O_RDWR           2u
#define HOSTFS_O_ACCMODE        3u
#define HOSTFS_O_CREAT          4u
#define HOSTFS_O_TRUNC          8u

/* Mode values [SIMH-HOSTFS] §2 */
#define HOSTFS_MODE_FILE        1u
#define HOSTFS_MODE_DIR         2u

/* Negative POSIX-style error codes */
#define HOSTFS_OK               0
#define HOSTFS_ENOENT           (-2)
#define HOSTFS_EIO              (-5)
#define HOSTFS_EBADF            (-9)
#define HOSTFS_EACCES           (-13)
#define HOSTFS_EFAULT           (-14)
#define HOSTFS_EEXIST           (-17)
#define HOSTFS_ENODEV           (-19)
#define HOSTFS_ENOTDIR          (-20)
#define HOSTFS_EISDIR           (-21)
#define HOSTFS_EINVAL           (-22)
#define HOSTFS_EMFILE           (-24)
#define HOSTFS_EROFS            (-30)
#define HOSTFS_ENAMETOOLONG     (-36)

/* Transfer and descriptor limits */
#define HOSTFS_REQ_SIZE         64u
#define HOSTFS_MAX_XFER         65536u
#define HOSTFS_MAX_FDS          32u
#define HOSTFS_MAX_RELPATH      1024u

/* Guest OS hint tokens for HostFS mount command popup [HT-001] */
typedef enum {
    MIPS_HOSTFS_OS_AUTO = 0,
    MIPS_HOSTFS_OS_IRIX,
    MIPS_HOSTFS_OS_ULTRIX,
    MIPS_HOSTFS_OS_NEWSOS,
    MIPS_HOSTFS_OS_NETBSD,
    MIPS_HOSTFS_OS_WINNT
} MIPS_HOSTFS_OS;

extern DEVICE hostfs_dev;

uint32         mips_hostfs_read(uint32 off);
void           mips_hostfs_write(uint32 off, uint32 val);
t_bool         mips_hostfs_get_root_copy(char *buf, size_t sz, t_bool *ro_out);
MIPS_HOSTFS_OS mips_hostfs_get_os_hint(void);
MIPS_HOSTFS_OS mips_hostfs_get_os_effective(void);
void           mips_hostfs_set_os_hint(MIPS_HOSTFS_OS os);
const char    *mips_hostfs_os_name(MIPS_HOSTFS_OS os);
const char    *mips_hostfs_mount_cmd(MIPS_HOSTFS_OS os);

#endif /* _MIPS_HOSTFS_H_ */
