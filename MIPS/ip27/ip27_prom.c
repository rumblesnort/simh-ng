/* ip27_prom.c: SGI Origin 200 (IP27) clean-room boot firmware loader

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
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [ARCS64] SGI ARCS / 64-Bit Firmware Specification
     [SGI-SN0] SGI Origin 2000/SN0 Reset Vector & CALIAS ROM Map
*/

#include "ip27_defs.h"
#include <stdio.h>
#include <string.h>

static uint8 ip27_prom_buf[IP27_PROM_SIZE];
static t_bool ip27_prom_loaded = FALSE;

static t_bool load_prom_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (f == NULL)
        return FALSE;
    memset(ip27_prom_buf, 0, sizeof(ip27_prom_buf));
    n = fread(ip27_prom_buf, 1, sizeof(ip27_prom_buf), f);
    fclose(f);
    if (n == 0)
        return FALSE;
    ip27_prom_loaded = TRUE;
    return TRUE;
}

static t_stat ip27_rom_attach(UNIT *uptr, CONST char *cptr)
{
    if (cptr == NULL || !cptr[0])
        return SCPE_ARG;
    if (!load_prom_file(cptr))
        return SCPE_OPENERR;
    uptr->flags |= UNIT_ATT;
    if (uptr->filename)
        free(uptr->filename);
    uptr->filename = (char *)malloc(strlen(cptr) + 1u);
    if (uptr->filename)
        strcpy(uptr->filename, cptr);
    return SCPE_OK;
}

static t_stat ip27_rom_reset(DEVICE *dptr)
{
    (void)dptr;
    if (!ip27_prom_loaded) {
        static const char *const candidates[] = {
            "MIPS/ip27/firmware/build/ip27_prom.bin",
            "ip27_prom.bin",
            "MIPS/kn05/firmware/build/ip27_prom.bin",
            "../MIPS/ip27/firmware/build/ip27_prom.bin",
            NULL
        };
        int i;
        for (i = 0; candidates[i] != NULL; i++) {
            if (load_prom_file(candidates[i]))
                break;
        }
    }
    return SCPE_OK;
}

t_bool ip27_prom_read(uint32 off, uint32 width, t_uint64 *val)
{
    uint64_t v = 0;
    uint32 i;
    if (off >= IP27_PROM_SIZE || width > IP27_PROM_SIZE - off) {
        *val = 0;
        return TRUE;
    }
    for (i = 0; i < width; i++)
        v = (v << 8) | (uint64_t)ip27_prom_buf[off + i];
    *val = v;
    return TRUE;
}

static UNIT rom_unit = { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE, IP27_PROM_SIZE) };

static const char *rom_desc(DEVICE *dptr)
{
    (void)dptr;
    return "Clean-room SGI IP27 64-bit boot firmware ROM";
}

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, NULL,
    1, 16, 32, 4, 16, 32,
    NULL, NULL, &ip27_rom_reset,
    NULL, &ip27_rom_attach, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_desc
};
