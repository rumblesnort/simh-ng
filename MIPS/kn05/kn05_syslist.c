/* kn05_syslist.c: DECsystem 5900/260 (KN05 / 3MAX+) device list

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

#include "kn05_defs.h"
#include "../mips_machines.h"

char sim_name[] = MIPS_MACH_SIM_NAME;

extern DEVICE ln_dev;
extern DEVICE ln1_dev;
extern DEVICE tc_dev;
extern DEVICE fb_dev;
extern DEVICE rzb_dev;
extern DEVICE pmazc_dev;
extern DEVICE audio_dev;
extern DEVICE cr_dev;
extern DEVICE lp_dev;
#if defined(MIPS_MACH_MAXINE)
extern DEVICE xcfb_dev;
extern DEVICE dtop_dev;
extern DEVICE bba_dev;
extern DEVICE fd_dev;
#endif

#if defined(MIPS_MACH_3MAX)
extern DEVICE kn02_dev;
extern DEVICE dz_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &kn02_dev,
    &rtc_dev,
    &dz_dev,
    &rz_dev,
    &ln_dev,
    &tc_dev,
    &fb_dev,
    &ln1_dev,
    &rzb_dev,
    &pmazc_dev,
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#elif defined(MIPS_MACH_PMAX) || defined(MIPS_MACH_MIPSMATE)
extern DEVICE kn01_dev;
extern DEVICE dz_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &kn01_dev,
    &rtc_dev,
    &dz_dev,
    &rz_dev,
    &ln_dev,
#if defined(MIPS_MACH_PMAX)
    &fb_dev,
#endif
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#elif defined(MIPS_MACH_MIPSFAIR)
extern DEVICE kn210_dev;
extern DEVICE ssc_dev;
extern DEVICE rq_dev;
extern DEVICE tq_dev;
extern DEVICE xq_dev;
extern DEVICE xqb_dev;
extern DEVICE vh_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &kn210_dev,
    &ssc_dev,
    &rq_dev,
    &tq_dev,
    &ln_dev,
    &xq_dev,
    &xqb_dev,
    &vh_dev,
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#elif defined(MIPS_MACH_ISIS)
extern DEVICE kn5800_dev;
extern DEVICE ssc_dev;
extern DEVICE rq_dev;
extern DEVICE tq_dev;
extern DEVICE xna_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &kn5800_dev,
    &ssc_dev,
    &rq_dev,
    &tq_dev,
    &xna_dev,
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#elif defined(MIPS_MACH_NEWS5000)
extern DEVICE news5000_dev;
extern DEVICE sn_dev;
extern DEVICE scc0_dev;
extern DEVICE rz_dev;
extern DEVICE xa_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &news5000_dev,
    &scc0_dev,
    &rz_dev,
    &sn_dev,
    &xa_dev,
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#elif defined(MIPS_MACH_IP22)
extern DEVICE ip22_dev;
extern DEVICE scc0_dev;
extern DEVICE rz_dev;
extern DEVICE sq_dev;
extern DEVICE ng1_dev;
extern DEVICE midi_dev;
extern DEVICE hal2_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &ip22_dev,
    &scc0_dev,
    &rz_dev,
    &sq_dev,
    &ng1_dev,
    &midi_dev,
    &hal2_dev,
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#elif defined(MIPS_MACH_MAGNUM)
extern DEVICE magnum_dev;
extern DEVICE com_dev;
extern DEVICE rz_dev;
extern DEVICE sn_dev;
extern DEVICE fb_dev;
extern DEVICE sound_dev;
extern DEVICE mser_dev;
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &magnum_dev,
    &com_dev,
    &mser_dev,
    &rz_dev,
    &sn_dev,
    &fb_dev,
    &sound_dev,
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#else
extern DEVICE hostfs_dev;

DEVICE *sim_devices[] = {
    &cpu_dev,
    &tlb_dev,
    &rom_dev,
    &ioasic_dev,
    &rtc_dev,
    &scc0_dev,
    &scc1_dev,
    &rz_dev,
    &ln_dev,
    &tc_dev,
    &fb_dev,
    &ln1_dev,
    &rzb_dev,
    &pmazc_dev,
    &audio_dev,
#if defined(MIPS_MACH_MAXINE)
    &xcfb_dev,
    &dtop_dev,
    &bba_dev,
    &fd_dev,
#endif
    &hostfs_dev,
    &cr_dev,
    &lp_dev,
    NULL
};
#endif
