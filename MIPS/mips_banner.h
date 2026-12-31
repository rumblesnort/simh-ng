/* mips_banner.h: Dynamic Clean-Room Firmware Boot Banner MMIO (BN01) [FB-021]
 *
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Clean-Room Sources Cited:
 *   [FB-021] simh-ng Dynamic Clean-Room Firmware Boot Banners & Hardware Probe
 *            Specification (FIRMWARE_BOOT_BANNER_SPEC.md §§1.3-1.11 & §2).
 *
 * MMIO Register Window (16 bytes, target-endian 32-bit reads/writes):
 *   Standard PA: 0x1FBF0010..0x1FBF001F (immediately after HOSTFS 0x1FBF0000)
 *   Magnum   PA: MAGNUM_IO_BASE + MAGNUM_HOSTFS_OFF + 0x10
 *
 *   +0x00  BN_REG_MAGIC  RO  0x424E3031 ("BN01")
 *   +0x04  BN_REG_CTRL   WO  0 = snapshot live topology & rewind cursor
 *                            1 = rewind cursor without re-snapshotting
 *                        RO  remaining unread bytes in snapshot buffer
 *   +0x08  BN_REG_DATA   RO  next byte from snapshot buffer (0 at EOF)
 *   +0x0C  BN_REG_LEN    RO  total byte length of current snapshot buffer
 */

#ifndef _MIPS_BANNER_H_
#define _MIPS_BANNER_H_ 0

#include "mips_defs.h"

#define MIPS_BANNER_PHYS_BASE   0x1FBF0010ULL
#define MIPS_BANNER_MMIO_SIZE   0x10ULL

#define BANNER_REG_MAGIC        0x00u
#define BANNER_REG_CTRL         0x04u
#define BANNER_REG_DATA         0x08u
#define BANNER_REG_LEN          0x0Cu

#define BANNER_MAGIC_VAL        0x424E3031u /* "BN01" */

uint32 mips_banner_read(uint32 off);
void   mips_banner_write(uint32 off, uint32 val);
void   mips_banner_snapshot(char *buf, size_t sz);

#endif /* _MIPS_BANNER_H_ */
