/* simh_zblk.h: Architecture-neutral growable + compressed R/W container (Layer 1)

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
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

   Container Specification (MENUCONFIG_DIST_SPEC.md §3.6 — SIMH-ZBLK v1):
     - SIMH-header-free, architecture-neutral Layer 1 backend plugging directly
       into simh_blkio's SIMH_BLKIO_OPS vtable (drop-in across sparc/alpha/mips/x86).
     - Superblock magic = "SMHZBLK1", version = 1, algo_id = 1 (zlib Z_BEST_SPEED,
       extensible for future LZ4/zstd), CRC-32 protected.
     - Disk Mode (kind = 1): 64 KiB sparse random-access L1/L2 clusters, zero-byte
       unwritten clusters, ZBLK_FLAG_RAW incompressible fast-path (zero expansion),
       and crash-safe Copy-on-Write ordering (relocated payload synced before
       persisting dirty L1/L2 + CRC-32 superblock on FLUSH and close).
     - Tape Mode (kind = 2): Append-only variable-record framed stream (DATA,
       FILEMARK, EOM) with CRC-32 + persisted record/filemark index so REWIND,
       SPACE (records & filemarks), WRITE FILEMARKS, and unbounded sequential
       reads hit exact EOF/filemarks across close and reopen.
*/

#ifndef _SIMH_ZBLK_H_
#define _SIMH_ZBLK_H_

#include "simh_blkio.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SIMH_ZBLK_MAGIC         "SMHZBLK1"
#define SIMH_ZBLK_MAGIC_LEN     8u
#define SIMH_ZBLK_VERSION       1u

/* Container kinds */
#define SIMH_ZBLK_KIND_DISK     1u
#define SIMH_ZBLK_KIND_TAPE     2u

/* Compression algorithm IDs (extensible for LZ4/zstd) */
#define SIMH_ZBLK_ALGO_ZLIB1    1u

/* Disk Mode cluster geometry & L2 flags */
#define SIMH_ZBLK_SUPER_SIZE    4096u
#define SIMH_ZBLK_CLUSTER_SHIFT 16u
#define SIMH_ZBLK_CLUSTER_SIZE  65536u /* 64 KiB */
#define SIMH_ZBLK_L2_SHIFT      9u
#define SIMH_ZBLK_L2_ENTRIES    512u   /* 512 * 8 B = 4 KiB per L2 page (32 MiB span) */
#define SIMH_ZBLK_FLAG_RAW      (1ULL << 63)
#define SIMH_ZBLK_OFF_MASK      0x00007FFFFFFFFFFFULL

/* Tape Mode framed record types & flags */
#define SIMH_ZBLK_REC_DATA      1u
#define SIMH_ZBLK_REC_FILEMARK  2u
#define SIMH_ZBLK_REC_EOM       3u
#define SIMH_ZBLK_REC_FLAG_RAW  0x01u

/* Auto-detection & header inspection (never disturbs caller FD offset) */
bool simh_zblk_is_zblk_fd(int fd);
bool simh_zblk_is_zblk_path(const char *path);
int  simh_zblk_peek_fd(int fd, uint16_t *out_kind, uint64_t *out_virtual_size);

/* Container creation helpers */
int simh_zblk_create_disk(const char *path, uint64_t virtual_size);
int simh_zblk_create_tape(const char *path, uint8_t density_code);

/* Open SIMH-ZBLK container onto Layer 1 simh_blkio target ID */
int simh_zblk_open_disk(const char *path, bool read_only, uint32_t *out_blk_id);
int simh_zblk_open_disk_fd(int fd, bool read_only, uint32_t *out_blk_id);
int simh_zblk_open_tape(const char *path, bool read_only, uint32_t *out_blk_id);
int simh_zblk_open_tape_fd(int fd, bool read_only, uint32_t *out_blk_id);

/* Unified auto-detect helper for board ATTACH: opens SIMH-ZBLK if magic matches,
   otherwise passes raw files (.dsk/.iso/.tap) straight through to simh_blkio_open_raw. */
int simh_zblk_open_auto_fd(int fd, uint64_t raw_size_bytes, bool is_tape,
                           bool read_only, uint32_t *out_blk_id, bool *out_is_zblk);

/* Sequential Tape Mode variable-record & filemark operations over Layer 1 blk_id */
int simh_zblk_tape_write_record(uint32_t blk_id, const uint8_t *buf, uint32_t len);
int simh_zblk_tape_read_record(uint32_t blk_id, uint8_t *buf, uint32_t cap,
                               uint32_t *out_len, bool *out_filemark, bool *out_eod);
int simh_zblk_tape_write_filemarks(uint32_t blk_id, uint32_t count);
int simh_zblk_tape_write_eom(uint32_t blk_id);
int simh_zblk_tape_rewind(uint32_t blk_id);
/* SSC-2 SPACE codes: 0 = records/blocks, 1 = filemarks, 3 = end-of-data (EOD) */
int simh_zblk_tape_space(uint32_t blk_id, uint8_t code, int32_t count,
                         int32_t *out_moved, bool *out_filemark, bool *out_eod);
int simh_zblk_tape_get_stats(uint32_t blk_id, uint64_t *out_num_records,
                             uint64_t *out_cur_rec, uint32_t *out_filemarks,
                             uint8_t *out_density);

#ifdef __cplusplus
}
#endif

#endif /* _SIMH_ZBLK_H_ */
