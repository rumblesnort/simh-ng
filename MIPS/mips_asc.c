/* mips_asc.c: NCR 53C94 SCSI-2 controller for KN03/KN05 (IOASIC DMA)

   Adapted from Open SIMH V4.1-0 VAX/vax4xx_rz94.c (Copyright (c) 2019, Matt Burke):
   Copyright (c) 2019, Matt Burke

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
   THE AUTHOR BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   KN03/KN05 IOASIC DMA integration:
   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Clean-Room Sources Cited:
     [NCR53C94]  NCR 53C94 / 53C95 / 53C96 Advanced SCSI Controller Data Manual
     [KN05SYS]   DECstation/DECsystem 5000/240 & 5900 Manuals (IOASIC SCSI DMA)
     [NETBSD]    NetBSD 10.x/11.x pmax (asc_ioasic.c) - factual DMA verification
     [LINUX-DEC] Linux 6.x DECstation (dec_esp.c) - factual DMA/register
                 verification only; no GPL code copied
*/

#include "mips_defs.h"
#include "mips_rzdev.h"

extern void ioasic_irq_set(uint32 bit);
extern void ioasic_irq_clr(uint32 bit);
extern t_bool ioasic_scsi_dma_enabled(void);
extern t_bool ioasic_scsi_dma_is_read(void);
extern uint32 ioasic_scsi_dma_page_rem(void);
extern t_bool ioasic_scsi_dma_ptr_ld_pending(void);
extern void ioasic_scsi_dma_to_mem(const uint8 *buf, uint32 len, uint8 *odd_byte, t_bool *has_odd);
extern void ioasic_scsi_dma_from_mem(uint8 *buf, uint32 len);

#define IO_INR_SCSI     (1u << 9)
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
#define STS_CLR         0x10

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

#define RZ_MAXFR        (1u << 16)

static uint32 rz_last_cmd = 0;
static uint32 rz_txi = 0;
static uint32 rz_txc = 0;
static uint8 rz_cfg1 = 7;
static uint8 rz_cfg2 = 0;
static uint8 rz_cfg3 = 0;
static uint8 rz_int = 0;
static uint8 rz_stat = 0;
static uint32 rz_seq = 0;
static uint32 rz_dest = 0;
static uint8 rz_fifo[16] = { 0 };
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

static DEBTAB rz_debug[] = {
    { "SCMD", SCSI_DBG_CMD, "SCSI commands" },
    { "SMSG", SCSI_DBG_MSG, "SCSI messages" },
    { "SBUS", SCSI_DBG_BUS, "SCSI bus activity" },
    { "SDSK", SCSI_DBG_DSK, "SCSI disk activity" },
    { "STAP", SCSI_DBG_TAP, "SCSI tape activity" },
    { 0 }
};

static UNIT rz_unit[] = {
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_ROABLE+(RZU_DTYPE << UNIT_V_DTYPE), 512000) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RRD42_DTYPE << UNIT_V_DTYPE), 1160156) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(TZ30_DTYPE << UNIT_V_DTYPE), 0) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(TZK10_DTYPE << UNIT_V_DTYPE), 0) },
    { UDATA(&rz_svc, UNIT_DIS, 0) },
    { UDATA(&rz_svc, UNIT_DIS, 0) }
};

static MTAB rz_mod[] = {
    { MTAB_XTD|MTAB_VUN, 0, "write enabled", "WRITEENABLED", &scsi_set_wlk, &scsi_show_wlk, NULL },
    { MTAB_XTD|MTAB_VUN, 1, NULL, "LOCKED", &scsi_set_wlk, NULL, NULL },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "MODEL", "MODEL", &mips_storage_set_model, &mips_storage_show_model, NULL, "Set FB-030 storage identity preset" },
#if defined(MIPS_MACH_3MAX)
    { MTAB_XTD|MTAB_VDV, 0, "DEC PMAZ-AA (54-19912-01) NCR 53C94 SCSI-2 asc0, TC Slot 5, PA 0x1F400000, ID 7, S/N KA20014805", NULL, NULL, NULL, NULL, "Display SCSI controller" },
#elif defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    { MTAB_XTD|MTAB_VDV, 0, "DEC NCR 53C94 SCSI-2 Controller asc0, PA 0x1C300000, ID 7", NULL, NULL, NULL, NULL, "Display SCSI controller" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "DEC NCR 53C94 SCSI-2 Controller asc0, PA 0x1FB00000, ID 7", NULL, NULL, NULL, NULL, "Display SCSI controller" },
#endif
    { MTAB_XTD|MTAB_VUN, RZ24_DTYPE,  NULL, "RZ24",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ25_DTYPE,  NULL, "RZ25",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ26_DTYPE,  NULL, "RZ26",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ56_DTYPE,  NULL, "RZ56",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ57_DTYPE,  NULL, "RZ57",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ58_DTYPE,  NULL, "RZ58",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD42_DTYPE, NULL, "RRD42", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD43_DTYPE, NULL, "RRD43", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD44_DTYPE, NULL, "RRD44", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RWZ01_DTYPE, NULL, "RWZ01", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ30_DTYPE,  NULL, "TZ30",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZK10_DTYPE, NULL, "TZK10", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZK11_DTYPE, NULL, "TZK11", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TLZ04_DTYPE, NULL, "TLZ04", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TLZ06_DTYPE, NULL, "TLZ06", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TLZ07_DTYPE, NULL, "TLZ07", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ85_DTYPE,  NULL, "TZ85",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ86_DTYPE,  NULL, "TZ86",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ87_DTYPE,  NULL, "TZ87",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TSZ07_DTYPE, NULL, "TSZ07", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RX23_DTYPE,  NULL, "RX23",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RX26_DTYPE,  NULL, "RX26",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RX33_DTYPE,  NULL, "RX33",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, SYQ44_DTYPE, NULL, "SYQ44", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, SYQ88_DTYPE, NULL, "SYQ88", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, BERN90_DTYPE, NULL, "BERN90", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, RZU_DTYPE, NULL, "RZUSER", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, 0, "TYPE", NULL, NULL, &rz_show_type, NULL },
    { SCSI_NOAUTO, SCSI_NOAUTO, "noautosize", "NOAUTOSIZE", NULL, NULL, NULL },
    { SCSI_NOAUTO, 0, "autosize", "AUTOSIZE", NULL, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, 0, "FORMAT", "FORMAT", &scsi_set_fmt, &scsi_show_fmt, NULL },
    { 0 }
};

static const char *drv_types[] = {
    "RZ24", "RZ25", "RZ26", "RZ56", "RZ57", "RZ58",
    "RRD42", "RRD43", "RRD44", "RWZ01",
    "TZ30", "TZK10", "TZK11", "TLZ04", "TLZ06", "TLZ07",
    "TZ85", "TZ86", "TZ87", "TSZ07",
    "RX23", "RX26", "RX33", "SYQ44", "SYQ88", "BERN90", "RZUSER"
};

static const char *rz_description(DEVICE *dptr)
{
    (void)dptr;
    return "NCR 53C94 SCSI-2 Controller (asc0, PA 0x1FB00000, ID 7) with RZ/RRD/RX/TZ/SYQ/BERN units";
}

DEVICE rz_dev = {
    "RZ", rz_unit, NULL, rz_mod,
    9, 16, 8, 1, 16, 8,
    NULL, NULL, &rz_reset,
    NULL, &rz_attach, &mips_storage_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_DISK | DEV_SECTORS,
    0, rz_debug, NULL, NULL, &scsi_help, &sim_disk_attach_help, NULL, &rz_description
};

static uint8 rz_fifo_rd(void)
{
    if (rz_fifo_c) {
        rz_fifo_t &= 0xF;
        rz_fifo_c--;
        return rz_fifo[rz_fifo_t++];
    }
    return rz_fifo[rz_fifo_b];
}

static void rz_fifo_wr(uint8 data)
{
    if (rz_fifo_c < 16) {
        rz_fifo[rz_fifo_b++] = data;
        rz_fifo_b &= 0xF;
        rz_fifo_c++;
    } else {
        rz_fifo[rz_fifo_b] = data;
        rz_stat |= STS_GE;
    }
}

static void rz_fifo_reset(void)
{
    rz_fifo_c = 0;
    rz_fifo_t = rz_fifo_b = 0;
    rz_fifo[0] = 0;
}

static t_bool rz_dma_cont = FALSE;
static uint32 rz_dma_phase = 0;
static uint32 rz_dma_wait = 0;

static void rz_dma_finish(uint32 tgt)
{
    rz_seq = 0;
    if (scsi_state(&rz_bus, tgt) == SCSI_DISC) {
        rz_int |= INT_DIS;
    } else {
        if (rz_bus.req)
            rz_int |= INT_BUSSV;
        if (rz_bus.phase == SCSI_MSGI)
            rz_int |= INT_FC;
    }
    sim_activate(&rz_unit[8], 50);
}

static void rz_dma_step(uint32 tgt)
{
    uint32 old_phase = rz_bus.phase;
    uint32 page_rem = ioasic_scsi_dma_page_rem();
    uint32 step = rz_txc;
    uint32 txc;

    if (page_rem > 0 && step > page_rem)
        step = page_rem;

    if (old_phase == SCSI_DATO || old_phase == SCSI_CMD) {
        ioasic_scsi_dma_from_mem(rz_buf, step);
        txc = (old_phase == SCSI_DATO)
            ? mips_storage_write_data(&rz_bus, rz_buf, step)
            : mips_storage_write_cmd(&rz_bus, rz_buf, step);
        rz_txc -= txc;
    } else if (old_phase == SCSI_DATI || old_phase == SCSI_STS || old_phase == SCSI_MSGI) {
        uint32 total = 0;
        while ((rz_bus.phase == old_phase) && (total < step)) {
            txc = (old_phase == SCSI_DATI)
                ? mips_storage_read_data(&rz_bus, rz_buf + total, step - total)
                : scsi_read(&rz_bus, rz_buf + total, step - total);
            if (txc == 0)
                break;
            total += txc;
        }
        if (total > 0) {
            uint8 odd_b = 0;
            t_bool has_odd = FALSE;
            ioasic_scsi_dma_to_mem(rz_buf, total, &odd_b, &has_odd);
            if (has_odd)
                rz_fifo_wr(odd_b);
        }
        rz_txc -= total;
    }

    if (rz_txc == 0)
        rz_stat |= STS_TC;

    if (rz_txc > 0 && rz_bus.phase == old_phase && page_rem > 0) {
        rz_dma_cont = TRUE;
        rz_dma_phase = old_phase;
        rz_dma_wait = 0;
        sim_activate(&rz_unit[8], 200);
        return;
    }

    rz_dma_cont = FALSE;
    rz_dma_finish(tgt);
}

static t_stat rz_svc(UNIT *uptr)
{
    if (rz_dma_cont) {
        if (ioasic_scsi_dma_ptr_ld_pending() && rz_dma_wait < 50u) {
            rz_dma_wait++;
            sim_activate(uptr, 200);
            return SCPE_OK;
        }
        rz_dma_step(rz_dest);
        return SCPE_OK;
    }
    rz_stat |= STS_INT;
    ioasic_irq_set(IO_INR_SCSI);
    return SCPE_OK;
}

static void rz_setint(uint32 flag)
{
    rz_int |= (uint8)flag;
    sim_activate(&rz_unit[8], 50);
}

uint32 mips_asc_read(uint32 offset)
{
    uint32 data = 0;
    switch ((offset >> 2) & 0xFu) {
    case 0: data = rz_txc & 0xFFu; break;
    case 1: data = (rz_txc >> 8) & 0xFFu; break;
    case 2: data = rz_fifo_rd(); break;
    case 3: data = rz_last_cmd; break;
    case 4: data = rz_stat | (rz_bus.phase & 7u); break;
    case 5:
        data = rz_int;
        if (rz_stat & STS_INT) {
            rz_stat &= STS_CLR;
            rz_int = 0;
            ioasic_irq_clr(IO_INR_SCSI);
        }
        break;
    case 6: data = rz_seq; break;
    case 7: data = (rz_seq << 5) | rz_fifo_c; break;
    case 8: data = rz_cfg1; break;
    case 11: data = rz_cfg2; break;
    case 12: data = rz_cfg3; break;
    default: data = 0; break;
    }
    return data;
}

void mips_asc_write(uint32 offset, uint32 data)
{
    switch ((offset >> 2) & 0xFu) {
    case 0: rz_txi = (rz_txi & ~0xFFu) | (data & 0xFFu); break;
    case 1: rz_txi = (rz_txi & ~0xFF00u) | ((data << 8) & 0xFF00u); break;
    case 2: rz_fifo_wr((uint8)(data & 0xFFu)); break;
    case 3: rz_cmd(data & 0xFFu); break;
    case 4: rz_dest = data & 0x7u; break;
    case 8: rz_cfg1 = (uint8)(data & 0xFFu); break;
    case 11: rz_cfg2 = (uint8)(data & 0xFFu); break;
    case 12: rz_cfg3 = (uint8)(data & 0xFFu); break;
    default: break;
    }
}

static void rz_cmd(uint32 cmd)
{
    uint32 ini = (rz_cfg1 & CFG1_MYID);
    uint32 tgt = rz_dest;
    uint32 state = scsi_state(&rz_bus, ini);
    uint32 txc, i, old_phase;

    if ((cmd & CMD_DISC) && (state != SCSI_DISC)) {
        rz_setint(INT_ILLCMD);
        return;
    }
    if ((cmd & CMD_TARG) && (state != SCSI_TARG)) {
        rz_setint(INT_ILLCMD);
        return;
    }
    if ((cmd & CMD_INIT) && (state != SCSI_INIT)) {
        rz_setint(INT_ILLCMD);
        return;
    }

    switch (cmd & 0x7Fu) {
    case 0x00: /* NOP */
        if (cmd & 0x80u) {
            rz_stat &= ~STS_TC;
            rz_txc = (rz_txi == 0) ? RZ_MAXFR : rz_txi;
        }
        break;
    case 0x01: /* Flush FIFO */
        rz_fifo_reset();
        rz_int |= INT_FC;
        break;
    case 0x02: /* Reset chip */
        rz_sw_reset();
        break;
    case 0x03: /* Reset SCSI */
        rz_msgo_len = 0;
        scsi_reset(&rz_bus);
        if ((rz_cfg1 & CFG1_SRD) == 0)
            rz_setint(INT_SCSIRST);
        break;

    case 0x41: /* Select without ATN */
    case 0x42: /* Select with ATN */
        rz_msgo_len = 0;
        rz_seq = 0;
        if (!scsi_arbitrate(&rz_bus, ini)) {
            rz_int |= INT_DIS;
            sim_activate(&rz_unit[8], 100);
            break;
        }
        if ((cmd & 0x7Fu) == 0x42)
            scsi_set_atn(&rz_bus);
        else
            scsi_release_atn(&rz_bus);
        if (!scsi_select(&rz_bus, tgt)) {
            rz_int |= INT_DIS;
            scsi_release(&rz_bus);
            sim_activate(&rz_unit[8], 100);
            break;
        }
        rz_seq = 2;
        i = 0;
        while (rz_fifo_c > 0)
            rz_buf[i++] = rz_fifo_rd();
        if ((cmd & 0x80u) && ioasic_scsi_dma_enabled()) {
            uint32 dma_len;
            rz_stat &= ~STS_TC;
            rz_txc = (rz_txi == 0) ? RZ_MAXFR : rz_txi;
            dma_len = (i < RZ_MAXFR) ? (RZ_MAXFR - i) : 0u;
            if (dma_len > rz_txc)
                dma_len = rz_txc;
            if (dma_len > 0u)
                ioasic_scsi_dma_from_mem(&rz_buf[i], dma_len);
            i += dma_len;
            rz_txc = 0;
            rz_stat |= STS_TC;
        }
        mips_scsi_write_cmd(&rz_bus, rz_buf, i);
        if (scsi_state(&rz_bus, tgt) == SCSI_DISC) {
            rz_seq = 3;
            rz_int |= INT_DIS;
        } else {
            rz_seq = 4;
            rz_int |= (INT_BUSSV | INT_FC);
        }
        sim_activate(&rz_unit[8], 50);
        break;

    case 0x43: /* Select with ATN and stop */
        rz_msgo_len = 0;
        if (!scsi_arbitrate(&rz_bus, ini)) {
            rz_seq = 0;
            rz_int |= INT_DIS;
            sim_activate(&rz_unit[8], 100);
            break;
        }
        scsi_set_atn(&rz_bus);
        if (!scsi_select(&rz_bus, tgt)) {
            rz_seq = 0;
            rz_int |= INT_DIS;
            scsi_release(&rz_bus);
            sim_activate(&rz_unit[8], 100);
            break;
        }
        rz_buf[0] = rz_fifo_rd();
        scsi_write(&rz_bus, rz_buf, 1);
        if (scsi_state(&rz_bus, tgt) == SCSI_DISC) {
            rz_seq = 0;
            rz_int |= INT_DIS;
        } else {
            scsi_set_atn(&rz_bus);
            rz_seq = 1;
            rz_int |= (INT_BUSSV | INT_FC);
        }
        sim_activate(&rz_unit[8], 50);
        break;

    case 0x1A: /* Set ATN */
        scsi_set_atn(&rz_bus);
        if (rz_bus.phase == SCSI_MSGO) {
            rz_int |= (INT_BUSSV | INT_FC);
            sim_activate(&rz_unit[8], 50);
        }
        break;
    case 0x1B: /* Reset ATN */
        scsi_release_atn(&rz_bus);
        break;

    case 0x10: /* Transfer Information */
        if (cmd & 0x80u) {
            rz_stat &= ~STS_TC;
            rz_txc = (rz_txi == 0) ? RZ_MAXFR : rz_txi;
            if (rz_bus.phase == SCSI_DATO || rz_bus.phase == SCSI_DATI) {
                rz_dma_step(tgt);
                break;
            }
        }
        old_phase = rz_bus.phase;
        switch (rz_bus.phase) {
        case SCSI_DATO:
        case SCSI_CMD:
            if (cmd & 0x80u) {
                ioasic_scsi_dma_from_mem(rz_buf, rz_txc);
                txc = mips_scsi_write_cmd(&rz_bus, rz_buf, rz_txc);
                rz_txc -= txc;
                if (rz_txc == 0)
                    rz_stat |= STS_TC;
            } else {
                for (txc = 0; rz_fifo_c > 0; txc++)
                    rz_buf[txc] = rz_fifo_rd();
                mips_scsi_write_cmd(&rz_bus, rz_buf, txc);
            }
            break;

        case SCSI_MSGO: {
            uint32 k;
            t_bool complete = FALSE;
            if (cmd & 0x80u) {
                ioasic_scsi_dma_from_mem(rz_buf, rz_txc);
                txc = rz_txc;
                rz_txc = 0;
                rz_stat |= STS_TC;
            } else {
                for (txc = 0; rz_fifo_c > 0; txc++)
                    rz_buf[txc] = rz_fifo_rd();
            }
            for (k = 0; k < txc && rz_msgo_len < sizeof(rz_msgo); k++)
                rz_msgo[rz_msgo_len++] = rz_buf[k];
            if (rz_msgo_len > 0) {
                if (rz_msgo[0] == 0x01) {
                    if (rz_msgo_len >= 2 && rz_msgo_len >= (uint32)rz_msgo[1] + 2u)
                        complete = TRUE;
                } else if (rz_msgo[0] >= 0x20 && rz_msgo[0] <= 0x22) {
                    if (rz_msgo_len >= 2)
                        complete = TRUE;
                } else {
                    complete = TRUE;
                }
            }
            if (complete) {
                scsi_release_atn(&rz_bus);
                scsi_write(&rz_bus, rz_msgo, rz_msgo_len);
                rz_msgo_len = 0;
            }
            break;
        }

        case SCSI_DATI:
        case SCSI_STS:
        case SCSI_MSGI:
            if (cmd & 0x80u) {
                uint32 total = 0;
                while ((rz_bus.phase == old_phase) && (rz_txc != 0)) {
                    txc = (old_phase == SCSI_DATI)
                        ? mips_storage_read_data(&rz_bus, rz_buf + total, rz_txc)
                        : scsi_read(&rz_bus, rz_buf + total, rz_txc);
                    if (txc == 0)
                        break;
                    total += txc;
                    rz_txc -= txc;
                }
                if (total > 0) {
                    uint8 odd_b = 0;
                    t_bool has_odd = FALSE;
                    ioasic_scsi_dma_to_mem(rz_buf, total, &odd_b, &has_odd);
                    if (has_odd)
                        rz_fifo_wr(odd_b);
                }
                if (rz_txc == 0)
                    rz_stat |= STS_TC;
            } else {
                if (old_phase == SCSI_DATI)
                    mips_storage_read_data(&rz_bus, rz_buf, 1);
                else
                    scsi_read(&rz_bus, rz_buf, 1);
                rz_fifo_wr(rz_buf[0]);
            }
            break;
        }
        rz_seq = 0;
        if (scsi_state(&rz_bus, tgt) == SCSI_DISC) {
            rz_int |= INT_DIS;
        } else {
            if (rz_bus.req)
                rz_int |= INT_BUSSV;
            if (rz_bus.phase == SCSI_MSGI)
                rz_int |= INT_FC;
        }
        sim_activate(&rz_unit[8], 50);
        break;

    case 0x11: /* Initiator Command Complete */
        scsi_read(&rz_bus, &rz_buf[0], 1);
        scsi_read(&rz_bus, &rz_buf[1], 1);
        rz_fifo_wr(rz_buf[0]);
        rz_fifo_wr(rz_buf[1]);
        rz_seq = 0;
        rz_int |= INT_FC;
        sim_activate(&rz_unit[8], 50);
        break;

    case 0x12: /* Message Accepted */
        rz_msgo_len = 0;
        scsi_release(&rz_bus);
        rz_seq = 0;
        rz_int |= INT_DIS;
        sim_activate(&rz_unit[8], 50);
        break;

    case 0x18: /* Transfer Pad */
        if (cmd & 0x80u) {
            rz_stat &= ~STS_TC;
            rz_txc = (rz_txi == 0) ? RZ_MAXFR : rz_txi;
        }
        old_phase = rz_bus.phase;
        rz_buf[0] = 0;
        if (rz_bus.phase == SCSI_DATO || rz_bus.phase == SCSI_CMD || rz_bus.phase == SCSI_MSGO) {
            if (rz_bus.phase == SCSI_MSGO) scsi_release_atn(&rz_bus);
            for (; (rz_bus.phase == old_phase) && (rz_txc > 0); rz_txc--)
                scsi_write(&rz_bus, rz_buf, 1);
        } else {
            for (; (rz_bus.phase == old_phase) && (rz_txc > 0); rz_txc--)
                scsi_read(&rz_bus, rz_buf, 1);
        }
        if (rz_txc == 0)
            rz_stat |= STS_TC;
        rz_seq = 0;
        if (scsi_state(&rz_bus, tgt) == SCSI_DISC)
            rz_int |= INT_DIS;
        else {
            if (rz_bus.req) rz_int |= INT_BUSSV;
            rz_int |= INT_FC;
        }
        sim_activate(&rz_unit[8], 50);
        break;

    default:
        break;
    }

    if (cmd > 0)
        rz_last_cmd = cmd;
}

static void rz_sw_reset(void)
{
    uint32 i;
    for (i = 0; i < 9; i++)
        sim_cancel(&rz_unit[i]);
    rz_txc = 0;
    rz_cfg1 = rz_cfg1 & 0x7u;
    rz_cfg2 = 0;
    rz_cfg3 = 0;
    rz_stat = 0;
    rz_seq = 0;
    rz_int = 0;
    rz_dest = 0;
    rz_dma_cont = FALSE;
    rz_msgo_len = 0;
    rz_fifo_reset();
    ioasic_irq_clr(IO_INR_SCSI);
    scsi_reset(&rz_bus);
}

static t_stat rz_reset(DEVICE *dptr)
{
    uint32 i;
    t_stat r;
    if (rz_buf == NULL)
        rz_buf = (uint8 *)calloc(RZ_MAXFR, sizeof(uint8));
    if (rz_buf == NULL)
        return SCPE_MEM;
    r = scsi_init(&rz_bus, RZ_MAXFR);
    if (r != SCPE_OK)
        return r;
    rz_bus.dptr = dptr;
    for (i = 0; i < 8; i++) {
        if (i == RZ_SCSI_ID)
            rz_unit[i].flags = UNIT_DIS;
        scsi_add_unit(&rz_bus, i, &rz_unit[i]);
        scsi_set_unit(&rz_bus, &rz_unit[i], &rzdev_tab[GET_DTYPE(rz_unit[i].flags)]);
        scsi_reset_unit(&rz_unit[i]);
    }
    rz_sw_reset();
    return SCPE_OK;
}

static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 cap;
    t_stat r;
    if ((val < 0) || ((val != RZU_DTYPE) && cptr))
        return SCPE_ARG;
    if (uptr->flags & UNIT_ATT)
        return SCPE_ALATT;
    if (cptr) {
        cap = (uint32)get_uint(cptr, 10, 0xFFFFFFFF, &r);
        if ((sim_switches & SWMASK('L')) == 0)
            cap = cap * 1954;
        if ((r != SCPE_OK) || (cap < RZU_MINC) || (cap > RZU_MAXC))
            return SCPE_ARG;
        rzdev_tab[val].lbn = cap;
    }
    uptr->flags = (uptr->flags & ~UNIT_DTYPE) | (val << UNIT_V_DTYPE);
    uptr->capac = (t_addr)rzdev_tab[val].lbn;
    scsi_set_unit(&rz_bus, uptr, &rzdev_tab[val]);
    scsi_reset_unit(uptr);
    return SCPE_OK;
}

static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    fprintf(st, "%s", rzdev_tab[GET_DTYPE(uptr->flags)].name);
    return SCPE_OK;
}

static t_stat rz_attach(UNIT *uptr, CONST char *cptr)
{
    return mips_storage_attach_ex(uptr, cptr, drv_types);
}
