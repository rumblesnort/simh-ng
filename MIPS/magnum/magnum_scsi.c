/* magnum_scsi.c: NCR 53C94 SCSI-2 controller for MIPS Magnum R4000 (R4030 DMA)

   Adapted from Open SIMH V4.1-0 VAX/vax4xx_rz94.c (Copyright (c) 2019, Matt Burke)
   and MIPS/mips_tc_asc.c:
   Copyright (c) 2019, Matt Burke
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
     [NCR53C94]   NCR 53C94 / 53C95 / 53C96 Advanced SCSI Controller Data Manual
     [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) DMA Ch 0
     [NETBSD-ARC] NetBSD/arc (sys/arch/arc/jazz/asc.c) - factual register stride
                  (1-byte spaced at 0xE0002000) cross-reference only
*/

#include "magnum_defs.h"
#include "../mips_rzdev.h"

#define RZ_SCSI_ID      7

/* Command groups */
#define CMD_DISC        0x40
#define CMD_TARG        0x20
#define CMD_INIT        0x10

/* Status register */
#define STS_INT         0x80
#define STS_GE          0x40
#define STS_PE          0x20
#define STS_TC          0x10
#define STS_VGC         0x08

/* Interrupt register */
#define INT_SCSIRST     0x80
#define INT_ILLCMD      0x40
#define INT_DIS         0x20
#define INT_BUSSV       0x10
#define INT_FC          0x08

/* Config register 1 */
#define CFG1_SRD        0x40
#define CFG1_MYID       0x07

#define UNIT_V_DTYPE    (SCSI_V_UF + 0)
#define UNIT_M_DTYPE    0x1F
#define UNIT_DTYPE      (UNIT_M_DTYPE << UNIT_V_DTYPE)
#define GET_DTYPE(x)    (((x) >> UNIT_V_DTYPE) & UNIT_M_DTYPE)

#define RZ_MAXFR        (1u << 18)

static uint32 rz_last_cmd = 0;
static uint32 rz_txi = 0;
static uint32 rz_txc = 0;
static uint8  rz_cfg1 = 7;
static uint8  rz_cfg2 = 0;
static uint8  rz_cfg3 = 0;
static uint8  rz_int = 0;
static uint8  rz_stat = 0;
static uint32 rz_seq = 0;
static uint32 rz_dest = 0;
static uint8  rz_fifo[16] = { 0 };
static uint32 rz_fifo_t = 0;
static uint32 rz_fifo_b = 0;
static uint32 rz_fifo_c = 0;
static uint8 *rz_buf = NULL;
static uint8  rz_msgo[16];
static uint32 rz_msgo_len = 0;
static SCSI_BUS rz_bus;

static t_stat rz_svc(UNIT *uptr);
static t_stat rz_reset(DEVICE *dptr);
static t_stat rz_attach(UNIT *uptr, CONST char *cptr);
static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static void rz_sw_reset(void);
static void rz_cmd(uint32 cmd);

#define RZ_DBG_REG      0x00010000u

static DEBTAB rz_debug[] = {
    { "SREG", RZ_DBG_REG,   "NCR 53C94 register accesses" },
    { "SCMD", SCSI_DBG_CMD, "SCSI commands" },
    { "SMSG", SCSI_DBG_MSG, "SCSI messages" },
    { "SBUS", SCSI_DBG_BUS, "SCSI bus activity" },
    { "SDSK", SCSI_DBG_DSK, "SCSI disk activity" },
    { "STAP", SCSI_DBG_TAP, "SCSI tape activity" },
    { 0 }
};

static UNIT rz_unit[] = {
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ26_DTYPE << UNIT_V_DTYPE), 2050860) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_ROABLE+(RRD42_DTYPE << UNIT_V_DTYPE), 1500000) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_DIS, 0) }
};

static MTAB rz_mod[] = {
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "MODEL", "MODEL", &mips_storage_set_model, &mips_storage_show_model, NULL, "Set FB-030 storage identity preset" },
    { UNIT_DTYPE, (RZ24_DTYPE  << UNIT_V_DTYPE), "RZ24",  "RZ24",  &rz_set_type, &rz_show_type, NULL, "Set RZ24 disk" },
    { UNIT_DTYPE, (RZ25_DTYPE  << UNIT_V_DTYPE), "RZ25",  "RZ25",  &rz_set_type, &rz_show_type, NULL, "Set RZ25 disk" },
    { UNIT_DTYPE, (RZ26_DTYPE  << UNIT_V_DTYPE), "RZ26",  "RZ26",  &rz_set_type, &rz_show_type, NULL, "Set RZ26 disk" },
    { UNIT_DTYPE, (ST34371N_DTYPE << UNIT_V_DTYPE), "RZ28",  "RZ28",  &rz_set_type, &rz_show_type, NULL, "Set large SCSI disk" },
    { UNIT_DTYPE, (RZU_DTYPE      << UNIT_V_DTYPE), "DISK",  "DISK",  &rz_set_type, &rz_show_type, NULL, "Set generic disk" },
    { UNIT_DTYPE, (RRD42_DTYPE    << UNIT_V_DTYPE), "CDROM", "CDROM", &rz_set_type, &rz_show_type, NULL, "Set CD-ROM drive" },
    { 0 }
};

static const char *rz_description(DEVICE *dptr)
{
    (void)dptr;
    return "Magnum R4000 NCR 53C94 SCSI-2 Controller (R4030 DMA Ch 0)";
}

DEVICE rz_dev = {
    "RZ", rz_unit, NULL, rz_mod,
    8, 16, 16, 1, 16, 8,
    NULL, NULL, &rz_reset,
    NULL, &rz_attach, &scsi_detach,
    NULL, DEV_DEBUG | DEV_DISK | DEV_SECTORS, 0, rz_debug,
    NULL, NULL, NULL, NULL, NULL, &rz_description
};

static void rz_set_irq(uint8 reason)
{
    rz_int |= reason;
    rz_stat |= STS_INT;
    magnum_irq_set(MAGNUM_IRQ_SCSI);
}

static void rz_clr_irq(void)
{
    rz_int = 0;
    rz_stat &= ~STS_INT;
    magnum_irq_clr(MAGNUM_IRQ_SCSI);
}

static uint32 rz_phase(void)
{
    return rz_bus.phase & 0x07u;
}

static void rz_fifo_clr(void)
{
    rz_fifo_t = 0;
    rz_fifo_b = 0;
    rz_fifo_c = 0;
    memset(rz_fifo, 0, sizeof(rz_fifo));
}

static void rz_fifo_put(uint8 data)
{
    if (rz_fifo_c < 16u) {
        rz_fifo[rz_fifo_b] = data;
        rz_fifo_b = (rz_fifo_b + 1u) & 0x0Fu;
        rz_fifo_c++;
    }
}

static uint8 rz_fifo_get(void)
{
    uint8 data = 0;
    if (rz_fifo_c > 0u) {
        data = rz_fifo[rz_fifo_t];
        rz_fifo_t = (rz_fifo_t + 1u) & 0x0Fu;
        rz_fifo_c--;
    }
    return data;
}

static void rz_sw_reset(void)
{
    rz_txi = 0;
    rz_txc = 0;
    rz_cfg1 = 7;
    rz_cfg2 = 0;
    rz_cfg3 = 0;
    rz_seq = 0;
    rz_stat = 0;
    rz_fifo_clr();
    rz_clr_irq();
    scsi_release(&rz_bus);
}

static void rz_dma_transfer_in(uint32 count, t_bool use_dma)
{
    uint32 n, done;
    if (count == 0u || !rz_buf)
        return;
    if (count > RZ_MAXFR)
        count = RZ_MAXFR;
    n = mips_storage_read_data(&rz_bus, rz_buf, count);
    if (n > 0u) {
        if (use_dma && magnum_dma_enabled(R4030_DMA_CH_SCSI)) {
            done = magnum_dma_to_mem(R4030_DMA_CH_SCSI, rz_buf, n);
            sim_debug(SCSI_DBG_BUS, &rz_dev, "DMA IN req=%u scsi=%u done=%u\n", count, n, done);
            if (done < rz_txc)
                rz_txc -= done;
            else
                rz_txc = 0;
        } else {
            uint32 i;
            sim_debug(SCSI_DBG_BUS, &rz_dev, "PIO IN req=%u scsi=%u\n", count, n);
            for (i = 0; i < n && i < 16u; i++)
                rz_fifo_put(rz_buf[i]);
            if (n < rz_txc)
                rz_txc -= n;
            else
                rz_txc = 0;
        }
    }
    if (rz_txc == 0u)
        rz_stat |= STS_TC;
}

static void rz_dma_transfer_out(uint32 count, t_bool use_dma)
{
    uint32 done;
    if (count == 0u || !rz_buf)
        return;
    if (count > RZ_MAXFR)
        count = RZ_MAXFR;
    if (use_dma && magnum_dma_enabled(R4030_DMA_CH_SCSI)) {
        done = magnum_dma_from_mem(R4030_DMA_CH_SCSI, rz_buf, count);
        if (done > 0u) {
            mips_storage_write_data(&rz_bus, rz_buf, done);
            if (done < rz_txc)
                rz_txc -= done;
            else
                rz_txc = 0;
        }
    } else {
        uint32 i = 0;
        while (rz_fifo_c > 0u && i < count)
            rz_buf[i++] = rz_fifo_get();
        if (i > 0u) {
            scsi_write(&rz_bus, rz_buf, i);
            if (i < rz_txc)
                rz_txc -= i;
            else
                rz_txc = 0;
        }
    }
    if (rz_txc == 0u)
        rz_stat |= STS_TC;
}

static void rz_cmd(uint32 cmd)
{
    uint32 op = cmd & 0x7Fu;
    t_bool dma = (cmd & 0x80u) != 0;

    rz_last_cmd = cmd;

    switch (op) {
    case 0x00: /* NOP */
        if (dma) {
            /* [NCR53C94] §4.2: DMA NOP initializes transfer counter / enables chip */
            rz_txc = rz_txi;
        }
        break;
    case 0x01: /* Flush FIFO */
        rz_fifo_clr();
        break;
    case 0x02: /* Reset Chip */
        rz_sw_reset();
        break;
    case 0x03: /* Reset SCSI Bus */
        scsi_reset(&rz_bus);
        rz_fifo_clr();
        if (!(rz_cfg1 & CFG1_SRD))
            rz_set_irq(INT_SCSIRST);
        break;
    case 0x41: /* Select without ATN */
    case 0x42: /* Select with ATN */
    case 0x43: /* Select with ATN and Stop */ {
        uint8 msg = 0x80u;
        uint8 cdb[16];
        uint32 cdb_len = 0;

        if (dma) {
            rz_txc = rz_txi ? rz_txi : 65536u;
            rz_stat &= ~STS_TC;
        }

        if (!scsi_arbitrate(&rz_bus, RZ_SCSI_ID)) {
            rz_seq = 0;
            rz_set_irq(INT_DIS);
            break;
        }
        /* [NCR53C94] §4.2: Assert ATN before selection for 0x42/0x43 so the
         * target enters MSGO phase to receive the IDENTIFY message byte. */
        if (op == 0x42 || op == 0x43)
            scsi_set_atn(&rz_bus);
        else
            scsi_release_atn(&rz_bus);

        if (!scsi_select(&rz_bus, rz_dest & 7u)) {
            rz_seq = 0;
            rz_set_irq(INT_DIS);
            break;
        }

        if (op == 0x42 || op == 0x43) {
            if (rz_fifo_c > 0u)
                msg = rz_fifo_get();
            else if (dma && rz_txc > 0u) {
                if (magnum_dma_from_mem(R4030_DMA_CH_SCSI, &msg, 1u) == 1u) {
                    rz_txc--;
                    if (rz_txc == 0u) rz_stat |= STS_TC;
                }
            }
            if (op == 0x42)
                scsi_release_atn(&rz_bus);
            scsi_write(&rz_bus, &msg, 1);
            if (op == 0x43) {
                /* Select with ATN and Stop leaves ATN asserted after 1 msg byte */
                rz_seq = 1;
                rz_set_irq(INT_BUSSV | INT_FC);
                break;
            }
        }

        if (dma) {
            uint32 n = rz_txc;
            if (n > 16u) n = 16u;
            cdb_len = magnum_dma_from_mem(R4030_DMA_CH_SCSI, cdb, n);
            if (cdb_len < rz_txc) rz_txc -= cdb_len;
            else rz_txc = 0;
            if (rz_txc == 0u) rz_stat |= STS_TC;
        } else {
            while (rz_fifo_c > 0u && cdb_len < 16u)
                cdb[cdb_len++] = rz_fifo_get();
        }
        if (cdb_len > 0u)
            mips_scsi_write_cmd(&rz_bus, cdb, cdb_len);
        rz_seq = 4;
        rz_set_irq(INT_BUSSV | INT_FC);
        break;
    }
    case 0x10: /* Transfer Information */ {
        uint32 ph;
        if (scsi_state(&rz_bus, RZ_SCSI_ID) != SCSI_INIT) {
            rz_set_irq(INT_ILLCMD);
            break;
        }
        ph = rz_phase();
        if (dma) {
            rz_txc = rz_txi ? rz_txi : 65536u;
            rz_stat &= ~STS_TC;
        }
        if (ph == SCSI_DATI) {
            uint32 cnt = dma ? rz_txc : 16u;
            rz_dma_transfer_in(cnt, dma);
        } else if (ph == SCSI_DATO) {
            uint32 cnt = dma ? rz_txc : rz_fifo_c;
            rz_dma_transfer_out(cnt, dma);
        } else if (ph == SCSI_CMD) {
            uint8 cdb[16];
            uint32 len = 0;
            if (dma) {
                uint32 n = rz_txc > 16u ? 16u : rz_txc;
                len = magnum_dma_from_mem(R4030_DMA_CH_SCSI, cdb, n);
            } else {
                while (rz_fifo_c > 0u && len < 16u)
                    cdb[len++] = rz_fifo_get();
            }
            if (len > 0u)
                mips_scsi_write_cmd(&rz_bus, cdb, len);
        } else if (ph == SCSI_STS) {
            uint8 st = 0;
            if (scsi_read(&rz_bus, &st, 1) > 0u)
                rz_fifo_put(st);
        } else if (ph == SCSI_MSGI) {
            uint8 ms = 0;
            if (scsi_read(&rz_bus, &ms, 1) > 0u)
                rz_fifo_put(ms);
        } else if (ph == SCSI_MSGO) {
            uint8 mbuf[16];
            uint32 len = 0;
            if (dma) {
                uint32 n = rz_txc > 16u ? 16u : rz_txc;
                len = magnum_dma_from_mem(R4030_DMA_CH_SCSI, mbuf, n);
                if (len < rz_txc) rz_txc -= len;
                else rz_txc = 0;
                if (rz_txc == 0u) rz_stat |= STS_TC;
            } else {
                while (rz_fifo_c > 0u && len < 16u)
                    mbuf[len++] = rz_fifo_get();
            }
            if (len > 0u) {
                scsi_release_atn(&rz_bus);
                scsi_write(&rz_bus, mbuf, len);
            } else if (rz_msgo_len > 0u) {
                scsi_release_atn(&rz_bus);
                scsi_write(&rz_bus, rz_msgo, rz_msgo_len);
                rz_msgo_len = 0;
            }
        }
        rz_set_irq(INT_BUSSV);
        break;
    }
    case 0x11: /* Initiator Command Complete */ {
        uint8 b = 0;
        /* [NCR53C94] §4.2: Initiator commands while disconnected raise INT_ILLCMD
         * (used by NT ncr53c9x.sys FindAdapter to probe NCR 53C94 presence). */
        if (scsi_state(&rz_bus, RZ_SCSI_ID) != SCSI_INIT) {
            rz_set_irq(INT_ILLCMD);
            break;
        }
        if (rz_phase() == SCSI_STS && scsi_read(&rz_bus, &b, 1) > 0u)
            rz_fifo_put(b);
        if (rz_phase() == SCSI_MSGI && scsi_read(&rz_bus, &b, 1) > 0u)
            rz_fifo_put(b);
        rz_set_irq(INT_FC);
        break;
    }
    case 0x12: /* Message Accepted */
        if (scsi_state(&rz_bus, RZ_SCSI_ID) != SCSI_INIT) {
            rz_set_irq(INT_ILLCMD);
            break;
        }
        /* After Command Complete (0x11) consumes the MSGI byte, release the bus */
        scsi_release(&rz_bus);
        rz_set_irq(INT_DIS);
        break;
    case 0x18: /* Transfer Pad */ {
        uint32 old_phase;
        uint8 pad = 0;
        if (scsi_state(&rz_bus, RZ_SCSI_ID) != SCSI_INIT) {
            rz_set_irq(INT_ILLCMD);
            break;
        }
        if (dma) {
            rz_txc = rz_txi ? rz_txi : 65536u;
            rz_stat &= ~STS_TC;
        } else if (rz_txc == 0u) {
            rz_txc = 1u;
        }
        old_phase = rz_phase();
        if (old_phase == SCSI_DATO || old_phase == SCSI_CMD || old_phase == SCSI_MSGO) {
            if (old_phase == SCSI_MSGO)
                scsi_release_atn(&rz_bus);
            for (; rz_phase() == old_phase && rz_txc > 0u; rz_txc--)
                scsi_write(&rz_bus, &pad, 1);
        } else {
            for (; rz_phase() == old_phase && rz_txc > 0u; rz_txc--)
                scsi_read(&rz_bus, &pad, 1);
        }
        if (rz_txc == 0u)
            rz_stat |= STS_TC;
        rz_set_irq(INT_BUSSV);
        break;
    }
    case 0x44: /* Enable Selection/Reselection */
        break;
    case 0x1A: /* Set ATN */
        scsi_set_atn(&rz_bus);
        break;
    case 0x1B: /* Reset ATN */
        scsi_release_atn(&rz_bus);
        break;
    default:
        rz_set_irq(INT_ILLCMD);
        break;
    }
}

uint32 magnum_scsi_read(uint32 reg)
{
    uint32 val = 0;
    switch (reg & 0x0Fu) {
    case 0x00: val = rz_txc & 0xFFu; break;
    case 0x01: val = (rz_txc >> 8) & 0xFFu; break;
    case 0x02: val = rz_fifo_get(); break;
    case 0x03: val = rz_last_cmd & 0xFFu; break;
    case 0x04:
        val = (rz_stat & 0xF8u) | (rz_phase() & 0x07u);
        break;
    case 0x05:
        val = rz_int;
        rz_clr_irq();
        break;
    case 0x06: val = rz_seq & 0x07u; break;
    case 0x07: val = rz_fifo_c & 0x1Fu; break;
    case 0x08: val = rz_cfg1; break;
    case 0x0B: val = rz_cfg2; break;
    case 0x0C: val = rz_cfg3; break;
    case 0x0E: val = (rz_txc >> 16) & 0xFFu; break;
    default:   val = 0; break;
    }
    sim_debug(RZ_DBG_REG, &rz_dev, "RD reg=0x%X -> 0x%02X\n", reg & 0x0Fu, val & 0xFFu);
    return val;
}

void magnum_scsi_write(uint32 reg, uint32 val)
{
    uint8 b = (uint8)(val & 0xFFu);
    sim_debug(RZ_DBG_REG, &rz_dev, "WR reg=0x%X <- 0x%02X\n", reg & 0x0Fu, b);
    switch (reg & 0x0Fu) {
    case 0x00: rz_txi = (rz_txi & 0xFFFF00u) | b; break;
    case 0x01: rz_txi = (rz_txi & 0xFF00FFu) | ((uint32)b << 8); break;
    case 0x02: rz_fifo_put(b); break;
    case 0x03: rz_cmd(b); break;
    case 0x04: rz_dest = b & 7u; break;
    case 0x05: break; /* timeout */
    case 0x06: break; /* synch period */
    case 0x07: break; /* synch offset */
    case 0x08: rz_cfg1 = b; break;
    case 0x09: break; /* clock factor */
    case 0x0A: break; /* test mode */
    case 0x0B: rz_cfg2 = b; break;
    case 0x0C: rz_cfg3 = b; break;
    case 0x0E: rz_txi = (rz_txi & 0x00FFFFu) | ((uint32)b << 16); break;
    default:   break;
    }
}

static t_stat rz_svc(UNIT *uptr)
{
    (void)uptr;
    return SCPE_OK;
}

static t_stat rz_reset(DEVICE *dptr)
{
    int i;
    (void)dptr;

    if (!rz_buf) {
        rz_buf = (uint8 *)calloc(1, RZ_MAXFR);
        if (!rz_buf)
            return SCPE_MEM;
    }
    rz_msgo_len = 0;
    rz_bus.dptr = &rz_dev;
    scsi_init(&rz_bus, RZ_MAXFR);
    for (i = 0; i < 7; i++) {
        uint32 dtype = GET_DTYPE(rz_unit[i].flags);
        rz_unit[i].dptr = &rz_dev;
        scsi_add_unit(&rz_bus, (uint32)i, &rz_unit[i]);
        if (dtype < (sizeof(rzdev_tab) / sizeof(rzdev_tab[0])))
            scsi_set_unit(&rz_bus, &rz_unit[i], &rzdev_tab[dtype]);
    }
    rz_sw_reset();
    return SCPE_OK;
}

static t_stat rz_attach(UNIT *uptr, CONST char *cptr)
{
    return mips_storage_attach(uptr, cptr);
}

static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 dtype = (uint32)val >> UNIT_V_DTYPE;
    (void)cptr;
    (void)desc;
    if (uptr->flags & UNIT_ATT)
        return SCPE_ALATT;
    uptr->flags = (uptr->flags & ~UNIT_DTYPE) | ((uint32)val & UNIT_DTYPE);
    if (dtype == RRD42_DTYPE) {
        uptr->flags |= UNIT_FIX | UNIT_ROABLE;
        uptr->capac = 1500000;
    } else if (dtype == RZ24_DTYPE) {
        uptr->flags |= UNIT_FIX;
        uptr->capac = 409791;
    } else if (dtype == RZ25_DTYPE) {
        uptr->flags |= UNIT_FIX;
        uptr->capac = 832527;
    } else if (dtype == RZ26_DTYPE) {
        uptr->flags |= UNIT_FIX;
        uptr->capac = 2050860;
    } else if (dtype == ST34371N_DTYPE) {
        uptr->flags |= UNIT_FIX;
        uptr->capac = 8388608;
    }
    if (dtype < (sizeof(rzdev_tab) / sizeof(rzdev_tab[0])))
        scsi_set_unit(&rz_bus, uptr, &rzdev_tab[dtype]);
    return SCPE_OK;
}

static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 dtype = GET_DTYPE(uptr->flags);
    (void)val;
    (void)desc;
    switch (dtype) {
    case RRD42_DTYPE:    fprintf(st, "CDROM"); break;
    case RZ24_DTYPE:     fprintf(st, "RZ24");  break;
    case RZ25_DTYPE:     fprintf(st, "RZ25");  break;
    case RZ26_DTYPE:     fprintf(st, "RZ26");  break;
    case ST34371N_DTYPE: fprintf(st, "RZ28");  break;
    default:             fprintf(st, "DISK");  break;
    }
    return SCPE_OK;
}
