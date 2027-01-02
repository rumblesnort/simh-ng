/* netrat1_lom.h: Clean-room Sun Netra t1 LOMlite (SUNW,lom) EBus controller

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
*/

#ifndef _NETRAT1_LOM_H_
#define _NETRAT1_LOM_H_ 0

#include "sim_defs.h"

/* Direct EBus port offsets (lom@14,300000) */
#define LOM_PORT_IDX            0x00u
#define LOM_PORT_DATA           0x01u
#define LOM_PORT_STATUS         0x02u

/* Status port handshake bits (LOM_PORT_STATUS) */
#define LOM_SR_READY            0x01u  /* Controller ready for command/index write */
#define LOM_SR_DATA_AVAIL       0x80u  /* Response byte ready in LOM_PORT_DATA */

/* Clean-room LOMlite command/register indices */
#define LOM_REG_STATUS          0x00u
#define LOM_REG_ID              0x01u
#define LOM_REG_FW_VER          0x02u
#define LOM_REG_PSU_STAT        0x03u
#define LOM_REG_FAN0            0x04u
#define LOM_REG_FAN1            0x05u
#define LOM_REG_FAN2            0x06u
#define LOM_REG_TEMP            0x07u
#define LOM_REG_FAULT_LED       0x08u
#define LOM_REG_ALARM           0x09u
#define LOM_REG_WDT_CTRL        0x0Au
#define LOM_REG_WDT_TIMEOUT     0x0Bu
#define LOM_REG_WDT_PET         0x0Cu
#define LOM_REG_POWER_CTRL      0x0Du  /* Read/Write polarity: bit 0 = 1 means powered off */
#define LOM_REG_MODEL           0x10u

/* Model numbers */
#define LOM_MODEL_100           100u  /* Dual -48V DC telco feeds */
#define LOM_MODEL_105           105u  /* Standard AC feed */

extern DEVICE lom_dev;

uint32 netrat1_lom_get_model(void);
const char *netrat1_lom_power_desc(void);
t_bool netrat1_lom_escape_enabled(void);
uint8  netrat1_lom_read(uint32 off);
void   netrat1_lom_write(uint32 off, uint8 val);
t_bool netrat1_lom_filter_rx(uint8 ch);
void   netrat1_lom_reset_state(void);

#endif /* _NETRAT1_LOM_H_ */
