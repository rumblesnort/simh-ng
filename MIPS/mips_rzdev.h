/* mips_rzdev.h: DEC KN05 SCSI disk, CD-ROM, MO, and tape definitions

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

   Clean-Room Sources Cited:
     [KN05SYS] DECsystem 5900 / DECstation 5000 Storage Specifications
               (RZ24-RZ58 disks, 512B RRD42-RRD44 CD-ROMs, RWZ01 MO,
                TZ30/TZK10/TZK11/TLZ04-07/TZ85-87/TSZ07 tapes)
*/

#ifndef _MIPS_RZDEV_H_
#define _MIPS_RZDEV_H_ 0

#include "sim_scsi.h"

#define RZ24_DTYPE      0
#define RZ25_DTYPE      1
#define RZ26_DTYPE      2
#define RZ56_DTYPE      3
#define RZ57_DTYPE      4
#define RZ58_DTYPE      5
#define RRD42_DTYPE     6
#define RRD43_DTYPE     7
#define RRD44_DTYPE     8
#define RWZ01_DTYPE     9
#define TZ30_DTYPE      10
#define TZK10_DTYPE     11
#define TZK11_DTYPE     12
#define TLZ04_DTYPE     13
#define TLZ06_DTYPE     14
#define TLZ07_DTYPE     15
#define TZ85_DTYPE      16
#define TZ86_DTYPE      17
#define TZ87_DTYPE      18
#define TSZ07_DTYPE     19
#define RX23_DTYPE      20
#define RX26_DTYPE      21
#define RX33_DTYPE      22
#define SYQ44_DTYPE     23
#define SYQ88_DTYPE     24
#define BERN90_DTYPE    25
#define RZU_DTYPE       26
#define ST34371N_DTYPE  27
#define ST19171N_DTYPE  28

#define RZU_MINC        10000
#define RZU_MAXC        4194303
#define RZU_EMAXC       4194303

static SCSI_DEV rzdev_tab[] = {
    { SCSI_DISK,  0, 2, FALSE, 512, 409791,  "DEC", "RZ24     (C) DEC", "4041", "RZ24",  0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 832526,  "DEC", "RZ25     (C) DEC", "0700", "RZ25",  0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 2050859, "DEC", "RZ26     (C) DEC", "0700", "RZ26",  0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 1299174, "DEC", "RZ56     (C) DEC", "0300", "RZ56",  0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 2025788, "DEC", "RZ57     (C) DEC", "5000", "RZ57",  0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 2698061, "DEC", "RZ58     (C) DEC", "2000", "RZ58",  0 },
    { SCSI_CDROM, 0, 2, TRUE,  512, 1160156, "DEC", "RRD42",            "1.1A", "RRD42", 0 },
    { SCSI_CDROM, 0, 2, TRUE,  512, 1160156, "DEC", "RRD43",            "0064", "RRD43", 0 },
    { SCSI_CDROM, 0, 2, TRUE,  512, 1160156, "DEC", "RRD44",            "0064", "RRD44", 0 },
    { SCSI_DISK,  0, 2, TRUE,  512, 1269760, "DEC", "RWZ01",            "0100", "RWZ01", 0 },
    { SCSI_TAPE,  0, 1, TRUE,  0,   0,       "DEC", "TZ30",             "0000", "TZ30",  0 },
    { SCSI_TAPE,  0, 2, TRUE,  512, 0,       "DEC", "TZK10",            "0000", "TZK10", 0 },
    { SCSI_TAPE,  0, 2, TRUE,  512, 0,       "DEC", "TZK11",            "0000", "TZK11", 0 },
    { SCSI_TAPE,  0, 2, TRUE,  0,   0,       "DEC", "TLZ04",            "0000", "TLZ04", 0 },
    { SCSI_TAPE,  0, 2, TRUE,  0,   0,       "DEC", "TLZ06",            "0000", "TLZ06", 0 },
    { SCSI_TAPE,  0, 2, TRUE,  0,   0,       "DEC", "TLZ07",            "0000", "TLZ07", 0 },
    { SCSI_TAPE,  0, 2, TRUE,  0,   0,       "DEC", "TZ85",             "0000", "TZ85",  0 },
    { SCSI_TAPE,  0, 2, TRUE,  0,   0,       "DEC", "TZ86",             "0000", "TZ86",  0 },
    { SCSI_TAPE,  0, 2, TRUE,  0,   0,       "DEC", "TZ87",             "0000", "TZ87",  0 },
    { SCSI_TAPE,  0, 2, TRUE,  0,   0,       "DEC", "TSZ07",            "0000", "TSZ07", 0 },
    { SCSI_DISK,  0, 2, TRUE,  512, 2880,    "DEC", "RX23",             "0100", "RX23",  0 },
    { SCSI_DISK,  0, 2, TRUE,  512, 5760,    "DEC", "RX26",             "0100", "RX26",  0 },
    { SCSI_DISK,  0, 2, TRUE,  512, 2400,    "DEC", "RX33",             "0100", "RX33",  0 },
    { SCSI_DISK,  0, 2, TRUE,  512, 86835,   "SYQUEST", "SQ555",        "0100", "SYQ44", 0 },
    { SCSI_DISK,  0, 2, TRUE,  512, 173670,  "SYQUEST", "SQ5110",       "0100", "SYQ88", 0 },
    { SCSI_DISK,  0, 2, TRUE,  512, 177000,  "IOMEGA",  "BERNOULLI90",  "0100", "BERN90",0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 512000,  "DEC", "RZUSER",           "0100", "RZUSER",0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 8388608, "SEAGATE", "ST34371N",     "0484", "ST34371N", 0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 17773524,"SEAGATE", "ST19171N",     "0024", "ST19171N", 0 }
};

/*
 * [SBC-3] §5.21 SYNCHRONIZE CACHE (10) (opcode 0x35).
 * Upstream sim_scsi.c does not implement opcode 0x35 and returns
 * CHECK CONDITION / ILLEGAL REQUEST, stalling NetBSD 11.1 WAPBL (,log)
 * journal flushes (e.g. "SCSI: unknown disk command 35" on sgimips/ip22).
 * Intercept complete 10-byte CDBs strictly inside MIPS/, flush the attached
 * disk via io_flush(), and complete with SCSI GOOD (0x00) status.
 */
static SIM_INLINE t_bool mips_scsi_try_sync_cache(SCSI_BUS *bus, const uint8 *data, uint32 len)
{
    if (bus->phase == SCSI_CMD && len >= 10u && data[0] == 0x35u &&
        bus->target >= 0 && bus->target < 8) {
        UNIT *uptr = bus->dev[bus->target];
        if (uptr != NULL && (uptr->flags & UNIT_ATT) && uptr->up7 != NULL) {
            SCSI_DEV *dev = (SCSI_DEV *)uptr->up7;
            if (dev->devtype == SCSI_DISK) {
                if (uptr->io_flush != NULL)
                    uptr->io_flush(uptr);
                bus->status = 0u;
                bus->sense_key = 0u;
                bus->sense_code = 0u;
                bus->sense_qual = 0u;
                bus->sense_info = 0u;
                bus->buf[0] = 0u; /* GOOD */
                bus->buf_b = 1u;
                bus->buf_t = 0u;
                bus->phase = SCSI_STS;
                bus->req = TRUE;
                return TRUE;
            }
        }
    }
    return FALSE;
}

static SIM_INLINE uint32 mips_scsi_write_cmd(SCSI_BUS *bus, uint8 *data, uint32 len)
{
    if (mips_scsi_try_sync_cache(bus, data, len))
        return 10u;
    return scsi_write(bus, data, len);
}

#endif /* _MIPS_RZDEV_H_ */
