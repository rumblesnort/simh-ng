/* simh_proto_scsi.h: Architecture-neutral SCSI-2/3 target wrapper (Layer 2)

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
*/

#ifndef _SIMH_PROTO_SCSI_H_
#define _SIMH_PROTO_SCSI_H_

#include "simh_blkio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* FB-030 1996-2000 PC SCSI storage identity presets (PERIPHERAL_IDENTITY_CATALOG.md §2.4) */
typedef enum SIMH_SCSI_PRESET {
    SIMH_SCSI_PC_4G     = 0,  /* Seagate ST34371W (4.3 GB) */
    SIMH_SCSI_PC_9G     = 1,  /* IBM DDRS-39130W (9.1 GB) */
    SIMH_SCSI_PC_18G    = 2,  /* Quantum ATLAS_IV_18_WLS (18.2 GB) */
    SIMH_SCSI_PC_XM6201 = 3,  /* Toshiba CD-ROM XM-6201TA (32x) */
    SIMH_SCSI_PC_DDS3   = 4,  /* HP C1537A DDS-3 */
    SIMH_SCSI_PC_DDS4   = 5,  /* HP C5683A DDS-4 */
    SIMH_SCSI_PC_DLT7000 = 6  /* Quantum DLT7000 */
} SIMH_SCSI_PRESET;

typedef enum SIMH_SCSI_DIR {
    SIMH_SCSI_DIR_NONE = 0,
    SIMH_SCSI_DIR_IN   = 1,
    SIMH_SCSI_DIR_OUT  = 2
} SIMH_SCSI_DIR;

typedef struct SIMH_SCSI_DEV {
    uint32_t         blk_id;
    bool             present;
    bool             removable;
    bool             read_only;
    uint8_t          dev_type;    /* 0x00 disk, 0x01 tape, 0x05 CD-ROM */
    uint32_t         block_size;  /* 512 disk/tape fixed, 2048 CD-ROM */
    uint64_t         block_count;
    char             vendor[9];
    char             product[17];
    char             revision[5];
    char             serial[17];
    uint8_t          sense_key;
    uint8_t          sense_asc;
    uint8_t          sense_ascq;
    /* Sequential tape state (dev_type == 0x01) */
    uint8_t          density_code;
    uint64_t         tape_pos_bytes;
    uint32_t         tape_file_no;
    uint32_t         tape_filemarks;
    bool             tape_eom;
    bool             sense_filemark;
    bool             sense_ili;
    bool             sense_valid;
    uint32_t         sense_info;
} SIMH_SCSI_DEV;

typedef struct SIMH_SCSI_RESP {
    uint8_t       status;     /* 0x00 GOOD, 0x02 CHECK CONDITION */
    SIMH_SCSI_DIR data_dir;
    uint32_t      data_len;
    uint64_t      write_offset;
    uint32_t      write_len;
} SIMH_SCSI_RESP;

void simh_proto_scsi_init_dev(SIMH_SCSI_DEV *dev, SIMH_SCSI_PRESET preset,
                              uint32_t blk_id, uint64_t size_bytes, bool read_only,
                              const char *serial);
bool simh_proto_scsi_preset_by_name(const char *name, SIMH_SCSI_PRESET *out);
const char *simh_proto_scsi_preset_name(SIMH_SCSI_PRESET preset);
void simh_proto_scsi_format_serial(char *dst, uint32_t dst_sz,
                                   const char *arch_code, uint32_t bus_id,
                                   uint32_t unit_id, uint32_t preset_id);
int  simh_proto_scsi_exec_cdb(SIMH_SCSI_DEV *dev, const uint8_t *cdb, uint32_t cdb_len,
                              uint8_t *data_buf, uint32_t data_cap,
                              SIMH_SCSI_RESP *resp);
int  simh_proto_scsi_commit_write(SIMH_SCSI_DEV *dev, uint64_t byte_offset,
                                  uint32_t len, const uint8_t *data_buf);

#ifdef __cplusplus
}
#endif

#endif /* _SIMH_PROTO_SCSI_H_ */
