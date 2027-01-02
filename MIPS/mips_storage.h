/* mips_storage.h: Shared MIPS Layer 1 SIMH-ZBLK adapter & FB-030 storage presets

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

   Standards & Specifications Cited:
     - MENUCONFIG_DIST_SPEC.md §3.6 (SIMH-ZBLK v1 Layer 1 container format)
     - PERIPHERAL_IDENTITY_CATALOG.md §§2.1, 2.3 (FB-030 neutral storage presets)
     - [RFC1950] ZLIB Compressed Data Format Specification v3.3
     - [RFC1951] DEFLATE Compressed Data Format Specification v1.3
     - [SBC-3]   SCSI Block Commands - 3 (§5.21 SYNCHRONIZE CACHE (10))
     - [SSC-2]   SCSI Stream Commands - 2 (sequential tape marks/SPACE)
*/

#ifndef _MIPS_STORAGE_H_
#define _MIPS_STORAGE_H_ 0

#include "sim_scsi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MIPS_STORAGE_PRESET {
    const char *id;            /* canonical preset ID (e.g. "RZ29B", "sgi_2g") */
    const char *alias;         /* optional full catalog alias (e.g. "dec_rz29b") */
    uint8       devtype;       /* SCSI_DISK / SCSI_CDROM / SCSI_TAPE */
    t_bool      removable;
    uint32      block_size;    /* 512 disk, 2048/512 CD, 0 variable tape */
    uint32      nominal_lbn;   /* nominal 512B/block LBN count (0 for tape) */
    uint8       density_code;  /* tape MODE SENSE density code */
    const char *vendor;        /* <= 8 B ASCII, space-padded on wire */
    const char *product;       /* <= 16 B ASCII, space-padded on wire */
    const char *rev;           /* <= 4 B ASCII, space-padded on wire */
} MIPS_STORAGE_PRESET;

/* Preset catalog lookup & SIMH MTAB callbacks (SET <DEV> MODEL=<preset>) */
const MIPS_STORAGE_PRESET *mips_storage_find_preset(const char *name);
const MIPS_STORAGE_PRESET *mips_storage_get_unit_preset(const UNIT *uptr);
t_stat mips_storage_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
t_stat mips_storage_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

/* Live inquiry identity for firmware banners (FB-025) & SCSI INQUIRY (FB-030) */
void mips_storage_get_inquiry_info(const UNIT *uptr,
                                   char *vendor, size_t vsz,
                                   char *product, size_t psz,
                                   char *rev, size_t rsz,
                                   char *serial, size_t ssz,
                                   t_bool *out_is_zblk);

/* Transparent SIMH-ZBLK auto-detect attach / detach over Layer 1 simh_blkio */
t_stat mips_storage_attach_ex(UNIT *uptr, CONST char *cptr, const char **drv_types);
t_stat mips_storage_attach(UNIT *uptr, CONST char *cptr);
t_stat mips_storage_detach(UNIT *uptr);
void   mips_storage_unit_reset(UNIT *uptr);
t_bool mips_storage_unit_is_zblk(const UNIT *uptr);
uint64_t mips_storage_unit_bytes(const UNIT *uptr);
t_stat mips_storage_read_bytes(UNIT *uptr, uint64_t off, uint8 *buf, uint32 len, uint32 *bytes_read);
t_stat mips_storage_write_bytes(UNIT *uptr, uint64_t off, const uint8 *buf, uint32 len, uint32 *bytes_written);
void   mips_storage_flush(UNIT *uptr);

/* Shared SCSI command/data interceptors (strictly inside MIPS/, zero sim_scsi.c edits) */
uint32 mips_storage_write_cmd(SCSI_BUS *bus, uint8 *data, uint32 len);
uint32 mips_storage_write_data(SCSI_BUS *bus, uint8 *data, uint32 len);
uint32 mips_storage_read_data(SCSI_BUS *bus, uint8 *data, uint32 len);

#ifdef __cplusplus
}
#endif

#endif /* _MIPS_STORAGE_H_ */
