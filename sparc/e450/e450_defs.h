/* e450_defs.h: Sun Enterprise 450 (SUNW,Ultra-4 / Psycho) board definitions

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
     [E450OG]  Sun Enterprise 450 Server Owner's Guide (Part No. 805-0429-12)
     [E450SM]  Sun Enterprise 450 Server Service Manual (Part No. 805-0430-11)
     [PSYCHO]  Sun Psycho (108e:8000) UPA-to-PCI Bridge Programmer's Reference
     [PCF8584] Philips PCF8584 I2C-Bus Controller Data Sheet
     [PCIO]    STP2003QFP PCI Input Output Controller (PCIO) User's Manual
     [M48T59]  STMicroelectronics M48T59 Timekeeper SRAM Data Sheet
     [SAB82532] Siemens SAB 82532 Dual ESCC User's Manual
*/

#ifndef _E450_DEFS_H_
#define _E450_DEFS_H_ 0

#include "ultra5_defs.h"
#include "sparc_psycho.h"

/* [E450SM] EBus2 PCF8584 I2C environmental controller offset within BAR1 */
#define E450_EBUS_ENV_OFF       0x600000u
#define E450_EBUS_ENV_SIZE      0x100u

/* [E450SM] Psycho 0 PBM B onboard PCI slots (bus 1, pci@1f,4000, 33 MHz) */
#define E450_DEV_EBUS_HME       1u  /* 1:1.0 EBus2, 1:1.1 HME */
#define E450_DEV_GLM0           2u  /* 1:2.0 Onboard SYM53C875 #0 (internal 4-bay) */
#define E450_DEV_GLM1           3u  /* 1:3.0 Onboard SYM53C875 #1 (CD-ROM/ext) */
#define E450_DEV_SLOT_B4        4u  /* 1:4.0 Optional expansion slot */

/* [E450SM] Default BARs for onboard E450 PCI devices */
#define E450_EBUS_BAR0_BASE     0xF0000000u
#define E450_EBUS_BAR1_BASE     0xF1000000u
#define E450_HME_BAR0_BASE      0xF2000000u
#define E450_GLM0_IO_BASE       0xC800u
#define E450_GLM0_MEM_BASE      0xF3000000u
#define E450_GLM0_RAM_BASE      0xF3001000u
#define E450_GLM1_IO_BASE       0xC900u
#define E450_GLM1_MEM_BASE      0xF3100000u
#define E450_GLM1_RAM_BASE      0xF3101000u

/* [E450SM] Interrupt assignments (Psycho 0 INO space 0x00..0x3F) */
#define E450_INO_GLM0           0x18u
#define E450_INO_GLM1           0x1Cu
#define E450_INO_HME            0x21u
#define E450_INO_M64            0x22u
#define E450_INO_MSER           0x1Du
#define E450_INO_SE             0x2Bu
#define E450_INO_ENV            0x29u /* [PSYCHO] Valid OBIO INO for EBus envctrl (no su kbd on e450) */

/* External E450 SIMH devices */
extern DEVICE psycho_dev;
extern DEVICE env_dev;

/* Global Psycho controller bus (Psycho 0 active, Psycho 1/2 scaffolded) */
extern SPARC_PSYCHO_BUS e450_psycho;

/* E450 board helpers */
uint32 e450_glm_get_bar0(uint32 ch);
uint32 e450_glm_get_bar1(uint32 ch);
uint32 e450_glm_get_bar2(uint32 ch);

#endif /* _E450_DEFS_H_ */
