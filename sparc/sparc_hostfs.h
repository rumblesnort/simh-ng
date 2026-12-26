/* sparc_hostfs.h: Clean-room Tier 1 firmware HostFS device (SPARC v9 / sun4u)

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

   Specification: HOSTFS_FIRMWARE_SPEC.md §2 (clean-room big-endian 4-register
   MMIO doorbell mapped into unused EBus2 BAR1 / PCI Mem offset +0x500000).
*/

#ifndef _SPARC_HOSTFS_H_
#define _SPARC_HOSTFS_H_ 0

#include "sparc_defs.h"

/* Physical MMIO window (16 bytes, big-endian 32-bit registers).
   Ultra 5 / Blade: U5_PHYS_PCI_MEM + U5_EBUS_BAR1_BASE + 0x500000
   Ultra 1 / 1E / 2: U5_PHYS_PCI_MEM + 0xF1500000 (same UPA PA 0x1FFF1500000) */
#define SPARC_HOSTFS_EBUS_OFF   0x500000u
#define SPARC_HOSTFS_PCI_MEM    0xF1500000u
#define SPARC_HOSTFS_PA         0x1FFF1500000ULL
#define SPARC_HOSTFS_SIZE       16u

/* 4-register doorbell offsets */
#define HOSTFS_REG_MAGIC        0x00u   /* RO: 0x48463031 ("HF01") if attached */
#define HOSTFS_REG_REQ_PA_LO    0x04u   /* RW: low 32 bits of HOSTFS_REQ PA */
#define HOSTFS_REG_REQ_PA_HI    0x08u   /* RW: high 32 bits of HOSTFS_REQ PA */
#define HOSTFS_REG_DOORBELL     0x0Cu   /* W: execute request; R: last STATUS */

#define HOSTFS_MAGIC_HF01       0x48463031u

/* HOSTFS_REQ opcodes (HOSTFS_FIRMWARE_SPEC.md §2) */
#define HOSTFS_OP_OPEN          1u
#define HOSTFS_OP_READ          2u
#define HOSTFS_OP_WRITE         3u
#define HOSTFS_OP_CLOSE         4u
#define HOSTFS_OP_STAT          5u
#define HOSTFS_OP_READDIR       6u

/* HOSTFS_REQ open flags */
#define HOSTFS_O_RDONLY         0x00u
#define HOSTFS_O_WRONLY         0x01u
#define HOSTFS_O_RDWR           0x02u
#define HOSTFS_O_CREAT          0x04u
#define HOSTFS_O_TRUNC          0x08u

/* HOSTFS_REQ mode values */
#define HOSTFS_MODE_FILE        1u
#define HOSTFS_MODE_DIR         2u

/* Limits */
#define HOSTFS_MAX_FDS          32u
#define HOSTFS_MAX_XFER         65536u
#define HOSTFS_MAX_PATH         512u
#define HOSTFS_REQ_SIZE         64u

/* Negative POSIX-style error codes */
#define HOSTFS_OK               0
#define HOSTFS_ENOENT           (-2)
#define HOSTFS_EIO              (-5)
#define HOSTFS_EBADF            (-9)
#define HOSTFS_EACCES           (-13)
#define HOSTFS_EINVAL           (-22)
#define HOSTFS_EMFILE           (-24)
#define HOSTFS_EROFS            (-30)
#define HOSTFS_ENAMETOOLONG     (-36)
#define HOSTFS_ENOSYS           (-38)
#define HOSTFS_ELOOP            (-40)

/* 64-byte big-endian HOSTFS_REQ field offsets */
#define HFS_OFF_OP              0x00u
#define HFS_OFF_FLAGS           0x04u
#define HFS_OFF_FD              0x08u
#define HFS_OFF_STATUS          0x0Cu
#define HFS_OFF_OFFSET          0x10u
#define HFS_OFF_BUF_PA          0x18u
#define HFS_OFF_BUF_LEN         0x20u
#define HFS_OFF_PATH_LEN        0x24u
#define HFS_OFF_PATH_PA         0x28u
#define HFS_OFF_FILE_SIZE       0x30u
#define HFS_OFF_MODE            0x38u
#define HFS_OFF_RESERVED        0x3Cu

extern DEVICE hostfs_dev;

t_uint64 sparc_hostfs_read(uint32 off, uint32 size);
void sparc_hostfs_write(uint32 off, uint32 size, t_uint64 val);
t_bool sparc_hostfs_is_attached(void);
t_bool sparc_hostfs_is_ro(void);
t_bool sparc_hostfs_get_root_copy(char *out_buf, size_t out_len, t_bool *out_ro);
const char *sparc_hostfs_get_bootfile(void);

/* Firmware / PROM helpers (host-side convenience sharing identical security rules) */
t_stat sparc_hostfs_list_dir(const char *rel_path, void (*emit)(const char *line));
t_stat sparc_hostfs_read_file(const char *rel_path, uint8 **out_buf, size_t *out_len);

/* Board callback implemented in ultra5_prom.c */
t_stat ultra5_prom_boot_host(const char *rel_path, t_bool go);

#endif /* _SPARC_HOSTFS_H_ */
