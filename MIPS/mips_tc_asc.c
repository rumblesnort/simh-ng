/* mips_tc_asc.c: DEC PMAZ-AA TURBOchannel NCR 53C94 SCSI-2 Controller (asc1)

   Adapted from Open SIMH V4.1-0 VAX/vax4xx_rz94.c (Copyright (c) 2019, Matt Burke)
   and MIPS/mips_asc.c:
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
     [NCR53C94]  NCR 53C94 / 53C95 / 53C96 Advanced SCSI Controller Data Manual
     [PMAAZ]     DEC PMAZ-AA TURBOchannel SCSI-2 Module Functional Specification
                 (53C94 +0x000000, DMAR +0x040000, 128KB SRAM +0x080000,
                  TC Option ROM +0x3C0000 "PMAZ-AA ")
     [TCFW]      DEC TURBOchannel Firmware Specification (EK-TCFW-OM-001)
     [NETBSD]    NetBSD 11.x sys/dev/tc/asc_tc.c (cross-check only)
*/

#include "mips_defs.h"
#include "mips_async_io.h"
#include "mips_rzdev.h"

extern void mips_tc_irq_set(uint32 slot);
extern void mips_tc_irq_clr(uint32 slot);

#define RZB_SCSI_ID     7

#define CMD_DISC        0x40
#define CMD_TARG        0x20
#define CMD_INIT        0x10

#define STS_INT         0x80
#define STS_GE          0x40
#define STS_PE          0x20
#define STS_TC          0x10
#define STS_VGC         0x08
#define STS_CLR         0x10

#define INT_SCSIRST     0x80
#define INT_ILLCMD      0x40
#define INT_DIS         0x20
#define INT_BUSSV       0x10
#define INT_FC          0x08

#define CFG1_SRD        0x40
#define CFG1_MYID       0x07

#define UNIT_V_DTYPE    (SCSI_V_UF + 0)
#define UNIT_M_DTYPE    0x1F
#define UNIT_DTYPE      (UNIT_M_DTYPE << UNIT_V_DTYPE)
#define GET_DTYPE(x)    (((x) >> UNIT_V_DTYPE) & UNIT_M_DTYPE)

#define RZB_MAXFR       (1u << 16)
#define PMAZ_SRAM_SIZE  (128u * 1024u)

static uint32 rzb_last_cmd = 0;
static uint32 rzb_txi = 0;
static uint32 rzb_txc = 0;
static uint8  rzb_cfg1 = 7;
static uint8  rzb_cfg2 = 0;
static uint8  rzb_cfg3 = 0;
static uint8  rzb_int = 0;
static uint8  rzb_stat = 0;
static uint32 rzb_seq = 0;
static uint32 rzb_dest = 0;
static uint8  rzb_fifo[16] = { 0 };
static uint32 rzb_fifo_t = 0;
static uint32 rzb_fifo_b = 0;
static uint32 rzb_fifo_c = 0;
static uint8 *rzb_buf = NULL;
static uint8  rzb_msgo[16];
static uint32 rzb_msgo_len = 0;
static uint32 rzb_tc_slot = 2u;
static uint32 pmaz1_dmar = 0;
static uint8  pmaz1_sram[PMAZ_SRAM_SIZE];
static SCSI_BUS rzb_bus;

static t_stat rzb_svc(UNIT *uptr);
static t_stat rzb_reset(DEVICE *dptr);
static t_stat rzb_attach(UNIT *uptr, CONST char *cptr);
static t_stat rzb_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat rzb_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static void rzb_sw_reset(void);
static void rzb_cmd(uint32 cmd);

static DEBTAB rzb_debug[] = {
    { "SCMD", SCSI_DBG_CMD, "SCSI commands" },
    { "SMSG", SCSI_DBG_MSG, "SCSI messages" },
    { "SBUS", SCSI_DBG_BUS, "SCSI bus activity" },
    { "SDSK", SCSI_DBG_DSK, "SCSI disk activity" },
    { "STAP", SCSI_DBG_TAP, "SCSI tape activity" },
    { 0 }
};

static UNIT rzb_unit[] = {
    { UDATA(&rzb_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rzb_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rzb_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rzb_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rzb_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RRD42_DTYPE << UNIT_V_DTYPE), 1160156) },
    { UDATA(&rzb_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(TZ30_DTYPE << UNIT_V_DTYPE), 0) },
    { UDATA(&rzb_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(TZK10_DTYPE << UNIT_V_DTYPE), 0) },
    { UDATA(&rzb_svc, UNIT_DIS, 0) },
    { UDATA(&rzb_svc, UNIT_DIS, 0) }
};

static MTAB rzb_mod[] = {
    { MTAB_XTD|MTAB_VUN, 0, "write enabled", "WRITEENABLED", &scsi_set_wlk, &scsi_show_wlk, NULL },
    { MTAB_XTD|MTAB_VUN, 1, NULL, "LOCKED", &scsi_set_wlk, NULL, NULL },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "MODEL", "MODEL", &mips_storage_set_model, &mips_storage_show_model, NULL, "Set FB-030 storage identity preset" },
    { MTAB_XTD|MTAB_VDV, 0, "DEC PMAZ-AA (54-19912-01) TURBOchannel NCR 53C94 SCSI-2 asc1 (128KB SRAM, ID 7, S/N KA21051204)", NULL, NULL, NULL, NULL, "Display PMAZ-AA SCSI controller" },
    { MTAB_XTD|MTAB_VUN, RZ24_DTYPE,  NULL, "RZ24",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ25_DTYPE,  NULL, "RZ25",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ26_DTYPE,  NULL, "RZ26",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ56_DTYPE,  NULL, "RZ56",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ57_DTYPE,  NULL, "RZ57",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ58_DTYPE,  NULL, "RZ58",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD42_DTYPE, NULL, "RRD42", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD43_DTYPE, NULL, "RRD43", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD44_DTYPE, NULL, "RRD44", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RWZ01_DTYPE, NULL, "RWZ01", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ30_DTYPE,  NULL, "TZ30",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZK10_DTYPE, NULL, "TZK10", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZK11_DTYPE, NULL, "TZK11", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TLZ04_DTYPE, NULL, "TLZ04", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TLZ06_DTYPE, NULL, "TLZ06", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TLZ07_DTYPE, NULL, "TLZ07", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ85_DTYPE,  NULL, "TZ85",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ86_DTYPE,  NULL, "TZ86",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TZ87_DTYPE,  NULL, "TZ87",  &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, TSZ07_DTYPE, NULL, "TSZ07", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZU_DTYPE,   NULL, "RZUSER", &rzb_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, 0, "TYPE", NULL, NULL, &rzb_show_type, NULL },
    { 0 }
};

static REG rzb_reg[] = {
    { DRDATA(SLOT, rzb_tc_slot, 32) },
    { HRDATA(DMAR, pmaz1_dmar, 32) },
    { NULL }
};

static const char *rzb_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC PMAZ-AA (54-19912-01) TURBOchannel NCR 53C94 SCSI-2 Controller (asc1, 7 external targets, S/N KA21051204)";
}

DEVICE rzb_dev = {
    "RZB", rzb_unit, rzb_reg, rzb_mod,
    9, 16, 24, 1, 16, 8,
    NULL, NULL, &rzb_reset,
    NULL, &rzb_attach, &mips_storage_detach,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DEBUG, 0, rzb_debug,
    NULL, NULL, &scsi_help, NULL, NULL, &rzb_description
};

static void rzb_set_int(uint32 flag)
{
    rzb_int |= (uint8)flag;
    sim_activate(&rzb_unit[8], 50);
}

static void rzb_fifo_clr(void)
{
    rzb_fifo_t = 0;
    rzb_fifo_b = 0;
    rzb_fifo_c = 0;
}

static void rzb_fifo_wr(uint8 val)
{
    if (rzb_fifo_c < 16) {
        rzb_fifo[rzb_fifo_t] = val;
        rzb_fifo_t = (rzb_fifo_t + 1u) & 0xFu;
        rzb_fifo_c++;
    }
}

static uint8 rzb_fifo_rd(void)
{
    uint8 val = 0;
    if (rzb_fifo_c > 0) {
        val = rzb_fifo[rzb_fifo_b];
        rzb_fifo_b = (rzb_fifo_b + 1u) & 0xFu;
        rzb_fifo_c--;
    }
    return val;
}

typedef struct {
    t_bool is_write;
    uint32 len;
    uint32 xfer;
} RZB_AIO_CTX;

static void rzb_aio_work(void *ctx)
{
    RZB_AIO_CTX *a = (RZB_AIO_CTX *)ctx;
    if (a->is_write)
        a->xfer = mips_storage_write_data(&rzb_bus, rzb_buf, a->len);
    else
        a->xfer = mips_storage_read_data(&rzb_bus, rzb_buf, a->len);
}

static void rzb_pmaz_to_sram(const uint8 *buf, uint32 len)
{
    uint32 off = pmaz1_dmar & 0x1FFFFu;
    uint32 i;
    for (i = 0; i < len; i++)
        pmaz1_sram[(off + i) & 0x1FFFFu] = buf[i];
    pmaz1_dmar = (pmaz1_dmar & ~0x1FFFFu) | ((off + len) & 0x1FFFFu);
}

static void rzb_pmaz_from_sram(uint8 *buf, uint32 len)
{
    uint32 off = pmaz1_dmar & 0x1FFFFu;
    uint32 i;
    for (i = 0; i < len; i++)
        buf[i] = pmaz1_sram[(off + i) & 0x1FFFFu];
    pmaz1_dmar = (pmaz1_dmar & ~0x1FFFFu) | ((off + len) & 0x1FFFFu);
}

static void rzb_sw_reset(void)
{
    rzb_last_cmd = 0;
    rzb_txi = 0;
    rzb_txc = 0;
    rzb_cfg1 = 7;
    rzb_cfg2 = 0;
    rzb_cfg3 = 0;
    rzb_int = 0;
    rzb_stat = 0;
    rzb_seq = 0;
    rzb_dest = 0;
    rzb_msgo_len = 0;
    rzb_fifo_clr();
    mips_tc_irq_clr(rzb_tc_slot);
}

static t_stat rzb_reset(DEVICE *dptr)
{
    uint32 i;
    t_stat r;
    (void)dptr;

    if (rzb_buf == NULL)
        rzb_buf = (uint8 *)calloc(RZB_MAXFR, sizeof(uint8));
    if (rzb_buf == NULL)
        return SCPE_MEM;

    r = scsi_init(&rzb_bus, RZB_MAXFR);
    if (r != SCPE_OK)
        return r;
    rzb_bus.dptr = &rzb_dev;

    for (i = 0; i < 8; i++) {
        UNIT *uptr = &rzb_unit[i];
        if (i == RZB_SCSI_ID)
            uptr->flags |= UNIT_DIS;
        scsi_add_unit(&rzb_bus, i, uptr);
        scsi_set_unit(&rzb_bus, uptr, &rzdev_tab[GET_DTYPE(uptr->flags)]);
        scsi_reset_unit(uptr);
    }
    pmaz1_dmar = 0;
    rzb_sw_reset();
    return SCPE_OK;
}

static t_stat rzb_attach(UNIT *uptr, CONST char *cptr)
{
    return mips_storage_attach(uptr, cptr);
}

static t_stat rzb_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 cap;
    (void)cptr; (void)desc;
    if ((val < 0) || (val > RZU_DTYPE))
        return SCPE_ARG;
    cap = rzdev_tab[val].lbn;
    scsi_set_unit(&rzb_bus, uptr, &rzdev_tab[val]);
    uptr->flags = (uptr->flags & ~UNIT_DTYPE) | ((uint32)val << UNIT_V_DTYPE);
    uptr->capac = (t_addr)cap * 512u;
    return SCPE_OK;
}

static t_stat rzb_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)val; (void)desc;
    fprintf(st, "%s", rzdev_tab[GET_DTYPE(uptr->flags)].name);
    return SCPE_OK;
}

static t_stat rzb_svc(UNIT *uptr)
{
    if (uptr == &rzb_unit[8]) {
        rzb_stat |= STS_INT;
        mips_tc_irq_set(rzb_tc_slot);
    }
    return SCPE_OK;
}

static uint32 rzb_asc_read_reg(uint32 off)
{
    uint32 reg = (off >> 2) & 0xFu;
    switch (reg) {
    case 0: return (uint32)(rzb_txc & 0xFFu);
    case 1: return (uint32)((rzb_txc >> 8) & 0xFFu);
    case 2: return (uint32)rzb_fifo_rd();
    case 3: return (uint32)rzb_last_cmd;
    case 4: return (uint32)((rzb_stat & ~0x07u) | (rzb_bus.phase & 0x07u));
    case 5: {
        uint8 val = rzb_int;
        rzb_int = 0;
        rzb_stat &= ~(STS_INT | STS_PE | STS_GE);
        mips_tc_irq_clr(rzb_tc_slot);
        return (uint32)val;
    }
    case 6: return (uint32)(rzb_seq & 0x07u);
    case 7: return (uint32)(rzb_fifo_c & 0x1Fu);
    case 8: return (uint32)rzb_cfg1;
    case 11: return (uint32)rzb_cfg2;
    case 12: return (uint32)rzb_cfg3;
    default: return 0;
    }
}

static void rzb_asc_write_reg(uint32 off, uint32 data)
{
    uint32 reg = (off >> 2) & 0xFu;
    uint8 b = (uint8)(data & 0xFFu);
    switch (reg) {
    case 0: rzb_txi = (rzb_txi & ~0x00FFu) | (uint32)b; break;
    case 1: rzb_txi = (rzb_txi & ~0xFF00u) | ((uint32)b << 8); break;
    case 2: rzb_fifo_wr(b); break;
    case 3: rzb_cmd(b); break;
    case 4: rzb_dest = b & 7u; break;
    case 8: rzb_cfg1 = b; break;
    case 11: rzb_cfg2 = b; break;
    case 12: rzb_cfg3 = b; break;
    default: break;
    }
}

static void rzb_cmd(uint32 cmd)
{
    uint8 cdb[16];
    uint32 i, len, xfer;
    t_bool use_dma = ((cmd & 0x80u) != 0);

    rzb_last_cmd = cmd;
    rzb_stat &= ~STS_TC;

    switch (cmd & 0x7Fu) {
    case 0x00: /* NOP */
        break;
    case 0x01: /* Flush FIFO */
        rzb_fifo_clr();
        break;
    case 0x02: /* Reset Chip */
        rzb_sw_reset();
        break;
    case 0x03: /* Reset SCSI Bus */
        scsi_reset(&rzb_bus);
        rzb_fifo_clr();
        if (!(rzb_cfg1 & CFG1_SRD))
            rzb_set_int(INT_SCSIRST);
        break;
    case 0x41: /* Select without ATN */
    case 0x42: /* Select with ATN */
    case 0x43: /* Select with ATN and Stop */
        rzb_msgo_len = 0;
        if (((cmd & 0x7Fu) == 0x42 || (cmd & 0x7Fu) == 0x43) && rzb_fifo_c > 0)
            rzb_msgo[rzb_msgo_len++] = rzb_fifo_rd();
        if (!scsi_arbitrate(&rzb_bus, RZB_SCSI_ID)) {
            rzb_seq = 0;
            rzb_set_int(INT_DIS);
            break;
        }
        /* [NCR53C94] §4.2: Assert ATN before selection for 0x42/0x43 so the
           target enters MSGO phase to accept the IDENTIFY message byte. */
        if ((cmd & 0x7Fu) == 0x42 || (cmd & 0x7Fu) == 0x43)
            scsi_set_atn(&rzb_bus);
        else
            scsi_release_atn(&rzb_bus);
        if (!scsi_select(&rzb_bus, rzb_dest)) {
            rzb_seq = 0;
            rzb_set_int(INT_DIS);
            break;
        }
        if ((cmd & 0x7Fu) == 0x42)
            scsi_release_atn(&rzb_bus);
        if (rzb_msgo_len > 0)
            scsi_write(&rzb_bus, rzb_msgo, rzb_msgo_len);
        if ((cmd & 0x7Fu) == 0x43) {
            rzb_seq = 1;
            rzb_set_int(INT_FC | INT_BUSSV);
            break;
        }
        len = 0;
        if (use_dma && rzb_txi > 0) {
            len = (rzb_txi <= sizeof(cdb)) ? rzb_txi : sizeof(cdb);
            rzb_pmaz_from_sram(cdb, len);
            rzb_txc = 0;
            rzb_stat |= STS_TC;
        } else {
            while (rzb_fifo_c > 0 && len < sizeof(cdb))
                cdb[len++] = rzb_fifo_rd();
        }
        if (len > 0 && rzb_bus.phase == SCSI_CMD)
            mips_scsi_write_cmd(&rzb_bus, cdb, len);
        rzb_seq = 4;
        rzb_set_int(INT_FC | INT_BUSSV);
        break;
    case 0x10: /* Transfer Information */
        if (rzb_bus.phase == SCSI_DATI) {
            if (use_dma) {
                RZB_AIO_CTX aio;
                len = (rzb_txi == 0) ? 65536u : rzb_txi;
                if (len > RZB_MAXFR) len = RZB_MAXFR;
                aio.is_write = FALSE;
                aio.len = len;
                aio.xfer = 0u;
                rzb_aio_work(&aio);
                xfer = aio.xfer;
                if (xfer > 0)
                    rzb_pmaz_to_sram(rzb_buf, xfer);
                rzb_txc = (len > xfer) ? (len - xfer) : 0u;
                if (rzb_txc == 0) rzb_stat |= STS_TC;
            } else {
                uint8 b = 0;
                if (scsi_read(&rzb_bus, &b, 1) == 1)
                    rzb_fifo_wr(b);
            }
            rzb_set_int(INT_BUSSV);
        } else if (rzb_bus.phase == SCSI_DATO) {
            if (use_dma) {
                RZB_AIO_CTX aio;
                len = (rzb_txi == 0) ? 65536u : rzb_txi;
                if (len > RZB_MAXFR) len = RZB_MAXFR;
                rzb_pmaz_from_sram(rzb_buf, len);
                aio.is_write = TRUE;
                aio.len = len;
                aio.xfer = 0u;
                rzb_aio_work(&aio);
                xfer = aio.xfer;
                rzb_txc = (len > xfer) ? (len - xfer) : 0u;
                if (rzb_txc == 0) rzb_stat |= STS_TC;
            } else {
                uint8 tmp[16];
                len = 0;
                while (rzb_fifo_c > 0 && len < 16)
                    tmp[len++] = rzb_fifo_rd();
                if (len > 0)
                    scsi_write(&rzb_bus, tmp, len);
            }
            rzb_set_int(INT_BUSSV);
        } else if (rzb_bus.phase == SCSI_CMD) {
            len = 0;
            if (use_dma && rzb_txi > 0) {
                len = (rzb_txi <= sizeof(cdb)) ? rzb_txi : sizeof(cdb);
                rzb_pmaz_from_sram(cdb, len);
                rzb_txc = 0;
                rzb_stat |= STS_TC;
            } else {
                while (rzb_fifo_c > 0 && len < sizeof(cdb))
                    cdb[len++] = rzb_fifo_rd();
            }
            if (len > 0)
                mips_scsi_write_cmd(&rzb_bus, cdb, len);
            rzb_set_int(INT_BUSSV);
        } else if (rzb_bus.phase == SCSI_MSGO) {
            uint8 tmp[16];
            len = 0;
            while (rzb_fifo_c > 0 && len < 16)
                tmp[len++] = rzb_fifo_rd();
            if (len > 0)
                scsi_write(&rzb_bus, tmp, len);
            rzb_set_int(INT_BUSSV);
        } else if (rzb_bus.phase == SCSI_STS || rzb_bus.phase == SCSI_MSGI) {
            uint8 tmp[4];
            xfer = scsi_read(&rzb_bus, tmp, 1);
            for (i = 0; i < xfer; i++)
                rzb_fifo_wr(tmp[i]);
            rzb_set_int(INT_BUSSV);
        } else {
            rzb_set_int(INT_DIS);
        }
        break;
    case 0x11: /* Initiator Command Complete */ {
        uint8 b = 0;
        /* Read STATUS byte first, then MSGI byte after target transitions phase */
        if (rzb_bus.phase == SCSI_STS && scsi_read(&rzb_bus, &b, 1) == 1)
            rzb_fifo_wr(b);
        if (rzb_bus.phase == SCSI_MSGI && scsi_read(&rzb_bus, &b, 1) == 1)
            rzb_fifo_wr(b);
        rzb_set_int(INT_FC);
        break;
    }
    case 0x12: /* Message Accepted */
        scsi_release(&rzb_bus);
        rzb_set_int(INT_DIS);
        break;
    case 0x1A: /* Set ATN */
        scsi_set_atn(&rzb_bus);
        break;
    case 0x1B: /* Reset ATN */
        scsi_release_atn(&rzb_bus);
        break;
    default:
        rzb_set_int(INT_ILLCMD);
        break;
    }
}

static uint32 pmaz_tc_rom_read(uint32 off)
{
    uint32 roff = off & 0x3FFFFu;
    uint32 idx = (roff >> 2) & 0x3FFu;
    if (idx == 0x3E0 / 4) return 0x01;
    if (idx == 0x3E4 / 4) return 0x04;
    if (idx == 0x3E8 / 4) return 0x01;
    if (idx == 0x3EC / 4) return 0x01; /* 4MB */
    if (idx == 0x3F0 / 4) return 0x55;
    if (idx == 0x3F4 / 4) return 0x00;
    if (idx == 0x3F8 / 4) return 0xAA;
    if (idx == 0x3FC / 4) return 0xFF;
    if (idx >= 0x400 / 4 && idx < 0x420 / 4)
        return (uint32)(uint8)"V1.0    "[idx - (0x400 / 4)];
    if (idx >= 0x420 / 4 && idx < 0x440 / 4)
        return (uint32)(uint8)"DEC     "[idx - (0x420 / 4)];
    if (idx >= 0x440 / 4 && idx < 0x460 / 4)
        return (uint32)(uint8)"PMAZ-AA "[idx - (0x440 / 4)];
    if (idx >= 0x460 / 4 && idx < 0x470 / 4)
        return (uint32)(uint8)"TCF0"[idx - (0x460 / 4)];
    return 0;
}

uint32 mips_tc_asc_read(uint32 slot, uint32 off, uint32 width)
{
    rzb_tc_slot = slot;
    if (off < 0x040000u)
        return rzb_asc_read_reg(off);
    if (off < 0x080000u)
        return pmaz1_dmar;
    if (off < 0x0A0000u) {
        uint32 v = 0;
        uint32 soff = off - 0x080000u;
        uint32 w = (width > sizeof(v)) ? (uint32)sizeof(v) : width;
        if (soff + w <= PMAZ_SRAM_SIZE)
            memcpy(&v, pmaz1_sram + soff, w);
        return v;
    }
    if (off >= 0x3C0000u && off < 0x400000u)
        return pmaz_tc_rom_read(off);
    return 0;
}

void mips_tc_asc_write(uint32 slot, uint32 off, uint32 width, uint32 data)
{
    rzb_tc_slot = slot;
    if (off < 0x040000u) {
        rzb_asc_write_reg(off, data);
        return;
    }
    if (off < 0x080000u) {
        pmaz1_dmar = data;
        return;
    }
    if (off < 0x0A0000u) {
        uint32 soff = off - 0x080000u;
        uint32 w = (width > sizeof(data)) ? (uint32)sizeof(data) : width;
        if (soff + w <= PMAZ_SRAM_SIZE)
            memcpy(pmaz1_sram + soff, &data, w);
    }
}
