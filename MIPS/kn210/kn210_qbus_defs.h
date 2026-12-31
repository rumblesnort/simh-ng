/* kn210_qbus_defs.h: Clean-room Q-bus / CQBIC adapter definitions for KN210/KN220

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
     [KN210SYS]  DECsystem 5400 (KN210 / MIPSfair) Q-bus System Manual
     [KN220SYS]  DECsystem 5500 (KN220 / MIPSfair-2) Q-bus System Manual
     [CQBIC]     DEC CQBIC (CVAX Q22-bus Interface Chip) Technical Manual
     [UQSSP]     DEC UQSSP / MSCP Storage Architecture Reference Manual
*/

#ifndef _KN210_QBUS_DEFS_H_
#define _KN210_QBUS_DEFS_H_ 0

#include "sim_defs.h"

#define UNIBUS          0
#define DEV_RDX         16

#define DEV_V_UBUS      (DEV_V_UF + 0)
#define DEV_V_QBUS      (DEV_V_UF + 1)
#define DEV_V_MBUS      (DEV_V_UF + 2)
#define DEV_UBUS        (1u << DEV_V_UBUS)
#define DEV_QBUS        (1u << DEV_V_QBUS)
#define DEV_MBUS        (1u << DEV_V_MBUS)

#define IOBA_AUTO       0x10001468u     /* Standard Q-bus CSR 0172150 */

#define READ            0
#define WRITE           1
#define WRITEB          2
#define STOP_RQ         SCPE_IERR
#define STOP_SANITY     SCPE_IERR

#define VEC_Q           0x0000
#define VEC_QBUS        1
#define VEC_FLOAT       0

#define VA_N_OFF        9
#define VA_M_OFF        ((1u << VA_N_OFF) - 1u)
#define VA_GETVPN(x)    (((x) >> VA_N_OFF) & 0x3FFFFFu)
#define PTE_V           0x80000000u
#define VAX_IDLE_ULT1X  0x04u

extern uint32 kn210_readl(uint32 pa);
#define ReadL(pa)       kn210_readl(pa)
#define MT_MAXFR        (1 << 16)

#define INT_V_RQ        0
#define INT_V_TQ        1
#define INT_V_XQ        2
#define INT_V_VHRX      3
#define INT_V_VHTX      4

#define INT_RQ          (1u << INT_V_RQ)
#define INT_TQ          (1u << INT_V_TQ)
#define INT_XQ          (1u << INT_V_XQ)
#define INT_VHRX        (1u << INT_V_VHRX)
#define INT_VHTX        (1u << INT_V_VHTX)

#define IVCL(dv)        INT_V_##dv
#define IREQ(dv)        kn210_qbus_int_req
#define SET_INT(dv)     kn210_qbus_set_int(INT_##dv)
#define CLR_INT(dv)     kn210_qbus_clr_int(INT_##dv)

typedef struct {
    uint32 ba;
    uint32 lnt;
    t_stat (*rd)(int32 *dat, int32 ad, int32 md);
    t_stat (*wr)(int32 dat, int32 ad, int32 md);
    int32 vnum;
    int32 vloc;
    int32 vec;
    int32 (*ack[2])(void);
    uint32 ulnt;
} DIB;

extern uint32 kn210_oldpc(void);
extern int32 fault_PC;
extern uint32 cpu_idle_mask;
extern uint32 kn210_qbus_int_req;
extern void kn210_qbus_set_int(uint32 mask);
extern void kn210_qbus_clr_int(uint32 mask);
extern int32 Map_ReadB(uint32 ba, int32 bc, uint8 *buf);
extern int32 Map_ReadW(uint32 ba, int32 bc, uint16 *buf);
extern int32 Map_WriteB(uint32 ba, int32 bc, const uint8 *buf);
extern int32 Map_WriteW(uint32 ba, int32 bc, const uint16 *buf);
extern t_stat set_addr(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat show_addr(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
extern t_stat set_addr_flt(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat show_vec(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
extern t_stat set_vec(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
extern t_stat auto_config(const char *name, int32 num);

#endif /* _KN210_QBUS_DEFS_H_ */
