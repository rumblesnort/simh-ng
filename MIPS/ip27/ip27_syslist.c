/* ip27_syslist.c: SGI Origin 200 (IP27) simulator device registry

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
*/

#include "ip27_defs.h"
#include "mips_hostfs.h"
#include "mips_machines.h"

char sim_name[] = MIPS_MACH_SIM_NAME;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &ip27_dev,
    &rom_dev,
    &ioc3_dev,
    &ttya_dev,
    &ef_dev,
    &isp0_dev,
    &isp1_dev,
    &hostfs_dev,
    NULL
};

/* Stubs required by shared mips_sys.c / mips_banner.c / mips_clip.c on headless IP27 */
void mips_tc_set_slot_irq(uint32 slot, t_bool assert)
{
    (void)slot;
    (void)assert;
}

void mips_lance_get_mac(uint8 out[6])
{
    out[0] = 0x08u; out[1] = 0x00u; out[2] = 0x69u;
    out[3] = 0x00u; out[4] = 0x27u; out[5] = 0x00u;
}

uint32 mips_tc_fb_get_type(void)
{
    return 0u;
}

#if defined(__APPLE__)
int mips_macos_clip_get(char *buf, size_t cap)
{
    if (buf != NULL && cap > 0u)
        buf[0] = '\0';
    return 0;
}

int mips_macos_clip_set(const char *utf8)
{
    (void)utf8;
    return -1;
}
#endif
