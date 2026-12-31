/* simh_proto_ide.h: Architecture-neutral ATA/ATAPI protocol wrapper (Layer 2)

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

#ifndef _SIMH_PROTO_IDE_H_
#define _SIMH_PROTO_IDE_H_

#include "simh_blkio.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SIMH_IDE_PRESET {
    SIMH_IDE_SUN_ATA_4G     = 0,
    SIMH_IDE_SUN_ATA_8G     = 1,
    SIMH_IDE_SUN_ATA_9G     = 2,
    SIMH_IDE_SUN_ATA_15G    = 3,
    SIMH_IDE_SUN_ATA_20G    = 4,
    SIMH_IDE_SUN_ATAPI_32X  = 5,
    SIMH_IDE_SUN_ATAPI_48X  = 6,
    SIMH_IDE_SUN_ATAPI_DVD  = 7
} SIMH_IDE_PRESET;

typedef struct SIMH_IDE_PRESET_INFO {
    SIMH_IDE_PRESET id;
    const char     *preset_id;
    const char     *model;
    const char     *firmware;
    bool            is_atapi;
} SIMH_IDE_PRESET_INFO;

typedef struct SIMH_IDE_DRIVE {
    uint32_t blk_id;
    bool     present;
    bool     is_atapi;
    bool     read_only;
    uint64_t sectors_512;
    char     model[41];
    char     serial[21];
    char     firmware[9];
    uint8_t  sense_key;
    uint8_t  sense_asc;
    uint8_t  sense_ascq;
} SIMH_IDE_DRIVE;

bool simh_proto_ide_preset_by_name(const char *name, SIMH_IDE_PRESET *out);
const SIMH_IDE_PRESET_INFO *simh_proto_ide_preset_info(SIMH_IDE_PRESET preset);
void simh_proto_ide_format_serial(char *dst, uint32_t dst_sz,
                                  const char *arch_code, uint32_t bus_id,
                                  uint32_t unit_id, uint32_t preset_id);
void simh_proto_ide_init_drive(SIMH_IDE_DRIVE *drv, uint32_t blk_id, bool is_atapi,
                               bool read_only, uint64_t sectors_512,
                               const char *model, const char *serial, const char *fw);
void simh_proto_ide_build_identify(const SIMH_IDE_DRIVE *drv, uint8_t out_512[512]);
int  simh_proto_ide_read_sync(const SIMH_IDE_DRIVE *drv, uint64_t lba,
                              uint32_t count_512, uint8_t *buf);
int  simh_proto_ide_write_sync(const SIMH_IDE_DRIVE *drv, uint64_t lba,
                               uint32_t count_512, const uint8_t *buf);
int  simh_proto_ide_flush(const SIMH_IDE_DRIVE *drv);
int  simh_proto_ide_atapi_exec(SIMH_IDE_DRIVE *drv, const uint8_t cdb[12],
                               uint8_t *buf, uint32_t buf_cap,
                               uint32_t *out_len, bool *out_err);

#ifdef __cplusplus
}
#endif

#endif /* _SIMH_PROTO_IDE_H_ */
