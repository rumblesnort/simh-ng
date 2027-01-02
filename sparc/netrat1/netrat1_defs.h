/* netrat1_defs.h: Sun Netra t1 Model 100/105 (SUNW,UltraSPARC-IIi-cEngine) defs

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
     [NETRAT1UG]   Sun Netra t1 Model 100/105 Server User's Guide (806-1305)
     [LOMLITE]     Sun Netra t1 Lights Out Management (LOMlite) Administration Guide
     [OPENBSD-LOM] OpenBSD sparc64 lom(4) factual idx/data register reference (no code copied)
     [PCIO]        STP2003QFP PCI Input Output Controller (PCIO) User's Manual
     [M48T59]      STMicroelectronics M48T59 Timekeeper SRAM Data Sheet
     [SAB82532]    Siemens SAB 82532 Dual ESCC User's Manual
*/

#ifndef _NETRAT1_DEFS_H_
#define _NETRAT1_DEFS_H_ 0

#include "ultra5_defs.h"
#include "sparc_psycho.h"
#include "netrat1_lom.h"

/* [NETRAT1UG] EBus2 LOMlite controller offset within BAR1 (lom@14,300000) */
#define NETRAT1_EBUS_LOM_OFF    0x300000u
#define NETRAT1_EBUS_LOM_SIZE   0x10u

/* [NETRAT1UG] Onboard PCI slots (bus 1, Simba B 33 MHz) */
#define NETRAT1_DEV_EBUS_HME0   1u  /* 1:1.0 EBus2, 1:1.1 HME0 */
#define NETRAT1_DEV_GLM0        2u  /* 1:2.0 Onboard SYM53C875 #0 (front SCA bays) */
#define NETRAT1_DEV_GLM1        3u  /* 1:3.0 Onboard SYM53C875 #1 (ext UltraSCSI) */
#define NETRAT1_DEV_HME1        4u  /* 1:4.0 Secondary onboard SUNW,hme (hme1) */

/* Default BARs for onboard Netra t1 PCI devices */
#define NETRAT1_EBUS_BAR0_BASE  0xF0000000u
#define NETRAT1_EBUS_BAR1_BASE  0xF1000000u
#define NETRAT1_HME0_BAR0_BASE  0xF2000000u
#define NETRAT1_HME1_BAR0_BASE  0xF2100000u
#define NETRAT1_GLM0_IO_BASE    0xC800u
#define NETRAT1_GLM0_MEM_BASE   0xF3000000u
#define NETRAT1_GLM0_RAM_BASE   0xF3001000u
#define NETRAT1_GLM1_IO_BASE    0xC900u
#define NETRAT1_GLM1_MEM_BASE   0xF3100000u
#define NETRAT1_GLM1_RAM_BASE   0xF3101000u

/* Interrupt assignments (Sabre INO space 0x00..0x3F) */
#define NETRAT1_INO_GLM0        0x18u
#define NETRAT1_INO_GLM1        0x1Cu
#define NETRAT1_INO_MSER        0x1Du
#define NETRAT1_INO_HME0        0x21u
#define NETRAT1_INO_HME1        0x22u
#define NETRAT1_INO_SE          0x2Bu

extern DEVICE netrat1_sabre_dev;
extern SPARC_PSYCHO_BUS netrat1_bus;

uint32 netrat1_glm_get_bar0(uint32 ch);
uint32 netrat1_glm_get_bar1(uint32 ch);
uint32 netrat1_glm_get_bar2(uint32 ch);

#endif /* _NETRAT1_DEFS_H_ */
