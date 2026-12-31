/* news_spifi.c: Sony NEWS NWS-5000 DMAC3 + HP SPIFI3-SE SCSI-2 Controller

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
     [NEWS5000]    Sony NEWS NWS-5000 Hardware Architecture (APbus, DMAC3)
     [SPIFI3]      Hewlett-Packard SPIFI3-SE SCSI-2 Protocol Controller
     [NETBSD-NEWS] NetBSD 11.1/newsmips (dmac3.c, spifi.c) - factual register
                   and DMA descriptor cross-reference
     [NEWSOS421]   Sony NEWS-OS 4.2.1R (scsi_spifi.c) - factual cross-reference
     [BRICEONK-NEWS] Brice Onken, Sony NEWS / NEWS-OS preservation & hardware
                     documentation (https://github.com/briceonk/news-os/)
*/

#include "mips_defs.h"
#include "mips_rzdev.h"

extern void news5000_spifi_irq_set(void);
extern void news5000_spifi_irq_clr(void);

#define SPIFI_HOST_ID   7u
#define UNIT_V_DTYPE    (SCSI_V_UF + 0)
#define UNIT_M_DTYPE    0x1F
#define UNIT_DTYPE      (UNIT_M_DTYPE << UNIT_V_DTYPE)
#define GET_DTYPE(x)    (((x) >> UNIT_V_DTYPE) & UNIT_M_DTYPE)

/* [NEWSOS421] NEWS-OS 4.2.1R compiled-in SCSI INQUIRY strings (indices 27..30,
 * local to news5000 so shared mips_rzdev.h stays untouched). */
#define NEWS_ST3600N_DTYPE  27
#define NEWS_ST1480_DTYPE   28
#define NEWS_ST42400N_DTYPE 29
#define NEWS_CDU541_DTYPE   30

static SCSI_DEV news_extra_dev[] = {
    { SCSI_DISK,  0, 2, FALSE, 512, 1025615, "SEAGATE", "ST3600N ",        "0001", "ST3600N",  0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 832526,  "SEAGATE", "ST1480 ",         "0001", "ST1480",   0 },
    { SCSI_DISK,  0, 2, FALSE, 512, 4194303, "SEAGATE", "ST42400N",        "0001", "ST42400N", 0 },
    { SCSI_CDROM, 0, 2, TRUE,  512, 1160156, "SONY",    "CD-ROM CDU-541 ", "1.0a", "CDU541",   0 }
};

static SCSI_DEV *news_rzdev_get(uint32 idx)
{
    if (idx >= NEWS_ST3600N_DTYPE && idx <= NEWS_CDU541_DTYPE)
        return &news_extra_dev[idx - NEWS_ST3600N_DTYPE];
    if (idx > RZU_DTYPE)
        idx = RZU_DTYPE;
    return &rzdev_tab[idx];
}

/* DMAC3 state */
static uint32 dmac3_csr = 0;
static uint32 dmac3_intr_cfg = 0;
static t_bool dmac3_intr_pend = FALSE;
static uint32 dmac3_len = 0;
static uint32 dmac3_addr = 0;
static uint32 dmac3_conf = 0;
static uint32 dmac3_map[512];

/* SPIFI3-SE state */
static uint32 spifi_spstat = 0;
static uint32 spifi_cmlen = 0;
static uint32 spifi_cmdpage = 0;
static uint32 spifi_cnt_hi = 0;
static uint32 spifi_cnt_mid = 0;
static uint32 spifi_cnt_lo = 0;
static uint32 spifi_intr_reg = 0;
static uint32 spifi_imask = 0;
static uint32 spifi_prctrl = 0;
static uint32 spifi_init_status = 0;
static uint32 spifi_config = SPIFI_HOST_ID;
static uint32 spifi_data_xfer = 0;
static uint32 spifi_select_reg = 0;
static uint32 spifi_select_cmd = 0; /* [NEWSOS421] reg 0x54 (select/cmd) readback on timeout */
static uint32 spifi_autodata = 0;
static uint32 spifi_loopdata = 0;
static uint32 spifi_icond = 0;
static uint32 spifi_fastwide = 0;
static uint32 spifi_exctrl = 0;
static uint32 spifi_reg88 = 0;
static uint32 spifi_cur_tgt = 0;
static uint32 spifi_cmbuf[8][16];
static uint8  spifi_dma_buf[65536];
static SCSI_BUS spifi_bus;

static t_stat spifi_irq_svc(UNIT *uptr);
static t_stat rz_reset(DEVICE *dptr);
static t_stat rz_attach(UNIT *uptr, CONST char *cptr);
static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static DEBTAB rz_debug[] = {
    { "SCMD", SCSI_DBG_CMD, "SCSI commands" },
    { "SMSG", SCSI_DBG_MSG, "SCSI messages" },
    { "SBUS", SCSI_DBG_BUS, "SCSI bus activity" },
    { "SDSK", SCSI_DBG_DSK, "SCSI disk activity" },
    { "STAP", SCSI_DBG_TAP, "SCSI tape activity" },
    { 0 }
};

static UNIT rz_unit[] = {
    { UDATA(&spifi_irq_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_ROABLE+(RZU_DTYPE << UNIT_V_DTYPE), 512000) },
    { UDATA(&spifi_irq_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&spifi_irq_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&spifi_irq_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&spifi_irq_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(RRD42_DTYPE << UNIT_V_DTYPE), 1160156) },
    { UDATA(&spifi_irq_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_ROABLE+(TZ30_DTYPE << UNIT_V_DTYPE), 0) },
    { UDATA(&spifi_irq_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_ROABLE+(RRD42_DTYPE << UNIT_V_DTYPE), 1160156) },
    { UDATA(&spifi_irq_svc, UNIT_DIS, 0) },
    { UDATA(&spifi_irq_svc, UNIT_DIS, 0) }
};

static MTAB rz_mod[] = {
    { MTAB_XTD|MTAB_VUN, 0, "write enabled", "WRITEENABLED", &scsi_set_wlk, &scsi_show_wlk, NULL },
    { MTAB_XTD|MTAB_VUN, 1, NULL, "LOCKED", &scsi_set_wlk, NULL, NULL },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "MODEL", "MODEL", &mips_storage_set_model, &mips_storage_show_model, NULL, "Set FB-030 storage identity preset" },
    { MTAB_XTD|MTAB_VDV, 0, "Sony DMAC3 + HP SPIFI3-SE SCSI-2 Controller, PA 0x1E400000 / 0x1E800000, ID 7 (S/N NW50SC01)", NULL, NULL, NULL, NULL, "Display SCSI controller" },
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
    { MTAB_XTD|MTAB_VUN, NEWS_ST3600N_DTYPE,  NULL, "ST3600N",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, NEWS_ST1480_DTYPE,   NULL, "ST1480",   &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, NEWS_ST42400N_DTYPE, NULL, "ST42400N", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, NEWS_CDU541_DTYPE,   NULL, "CDU541",   &rz_set_type, NULL, NULL },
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
    "RX23", "RX26", "RX33", "SYQ44", "SYQ88", "BERN90", "RZUSER",
    "ST3600N", "ST1480", "ST42400N", "CDU541"
};

static const char *rz_description(DEVICE *dptr)
{
    (void)dptr;
    return "Sony DMAC3 + HP SPIFI3-SE SCSI-2 Controller, PA 0x1E400000 / 0x1E800000, ID 7 (S/N NW50SC01)";
}

DEVICE rz_dev = {
    "RZ", rz_unit, NULL, rz_mod,
    9, 16, 8, 1, 16, 8,
    NULL, NULL, &rz_reset,
    NULL, &rz_attach, &mips_storage_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_DISK | DEV_SECTORS,
    0, rz_debug, NULL, NULL, &scsi_help, &sim_disk_attach_help, NULL, &rz_description
};

static t_stat spifi_irq_svc(UNIT *uptr)
{
    (void)uptr;
    dmac3_intr_pend = TRUE;
    news5000_spifi_irq_set();
    return SCPE_OK;
}

static void spifi_sw_reset(void)
{
    spifi_spstat = 0;
    spifi_cmlen = 0;
    spifi_cmdpage = 0;
    spifi_cnt_hi = 0;
    spifi_cnt_mid = 0;
    spifi_cnt_lo = 0;
    spifi_intr_reg = 0;
    spifi_icond = 0;
    spifi_cur_tgt = 0;
    scsi_release(&spifi_bus);
    news5000_spifi_irq_clr();
}

static t_stat rz_reset(DEVICE *dptr)
{
    uint32 i;
    t_stat r;

    (void)dptr;
    for (i = 0; i < 9; i++)
        sim_cancel(&rz_unit[i]);

    dmac3_csr = 0;
    dmac3_intr_cfg = 0;
    dmac3_intr_pend = FALSE;
    dmac3_len = 0;
    dmac3_addr = 0;
    dmac3_conf = 0;
    memset(dmac3_map, 0, sizeof(dmac3_map));
    memset(spifi_cmbuf, 0, sizeof(spifi_cmbuf));
    spifi_config = SPIFI_HOST_ID;
    spifi_sw_reset();

    r = scsi_init(&spifi_bus, sizeof(spifi_dma_buf));
    if (r != SCPE_OK)
        return r;
    spifi_bus.dptr = dptr;
    for (i = 0; i < 8; i++) {
        if (i == SPIFI_HOST_ID)
            rz_unit[i].flags = UNIT_DIS;
        scsi_add_unit(&spifi_bus, i, &rz_unit[i]);
        scsi_set_unit(&spifi_bus, &rz_unit[i], news_rzdev_get(GET_DTYPE(rz_unit[i].flags)));
        scsi_reset_unit(&rz_unit[i]);
    }
    scsi_reset(&spifi_bus);
    return SCPE_OK;
}

static t_stat rz_attach(UNIT *uptr, CONST char *cptr)
{
    return mips_storage_attach_ex(uptr, cptr, drv_types);
}

static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 cap;
    t_stat r;
    SCSI_DEV *dev;
    (void)desc;
    if ((val < 0) || ((val != RZU_DTYPE) && cptr))
        return SCPE_ARG;
    if ((uptr->flags & UNIT_ATT) != 0)
        return SCPE_ALATT;
    dev = news_rzdev_get((uint32)val);
    if (cptr) {
        cap = (uint32)get_uint(cptr, 10, 0xFFFFFFFF, &r);
        if ((sim_switches & SWMASK('L')) == 0)
            cap = cap * 1954;
        if ((r != SCPE_OK) || (cap < RZU_MINC) || (cap > RZU_MAXC))
            return SCPE_ARG;
        dev->lbn = cap;
    }
    uptr->flags = (uptr->flags & ~UNIT_DTYPE) | ((uint32)val << UNIT_V_DTYPE);
    uptr->capac = (t_addr)dev->lbn;
    scsi_set_unit(&spifi_bus, uptr, dev);
    scsi_reset_unit(uptr);
    return SCPE_OK;
}

static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)val;
    (void)desc;
    fprintf(st, "%s", news_rzdev_get(GET_DTYPE(uptr->flags))->name);
    return SCPE_OK;
}

uint32 news5000_dmac3_read(uint32 off)
{
    switch (off & 0xFFu) {
    case 0x00u: return dmac3_csr;
    case 0x04u: return dmac3_intr_cfg | (dmac3_intr_pend ? 1u : 0u);
    case 0x08u: return dmac3_len;
    case 0x0Cu: return dmac3_addr;
    case 0x10u: return dmac3_conf;
    default:    return 0;
    }
}

void news5000_dmac3_write(uint32 off, uint32 val)
{
    sim_debug(SCSI_DBG_BUS, &rz_dev, "DMAC3 WR off=0x%02X val=0x%08X\n", off & 0xFFu, val);
    switch (off & 0xFFu) {
    case 0x00u:
        if (val & 0x04u) {
            dmac3_csr = 0;
            dmac3_len = 0;
            dmac3_addr = 0;
            dmac3_intr_pend = FALSE;
            news5000_spifi_irq_clr();
        } else {
            dmac3_csr = val;
        }
        break;
    case 0x04u:
        if (val & 0x01u) {
            dmac3_intr_pend = FALSE;
            news5000_spifi_irq_clr();
        }
        dmac3_intr_cfg = val & ~0x8001u;
        break;
    case 0x08u:
        dmac3_len = val;
        break;
    case 0x0Cu:
        dmac3_addr = val;
        break;
    case 0x10u:
        dmac3_conf = val & ~0xD000u;
        break;
    default:
        break;
    }
}

uint32 news5000_dmac3_map_read(uint32 off)
{
    uint32 entry = (off >> 3) & 0x1FFu;
    if (off >= 0x1000u)
        return 0;
    if ((off & 7u) == 4u)
        return dmac3_map[entry];
    return 0;
}

void news5000_dmac3_map_write(uint32 off, uint32 val)
{
    uint32 entry = (off >> 3) & 0x1FFu;
    if (off >= 0x1000u)
        return;
    if ((off & 7u) == 4u)
        dmac3_map[entry] = val;
}

uint32 news5000_spifi_read(uint32 off)
{
    uint32 r = 0;
    off &= 0xFFCu; /* [NEWSOS421] spifi_read_reg uses byte access at reg+3 */
    if (off >= 0x200u && off < 0x400u) {
        uint32 slot = ((off - 0x200u) >> 6) & 7u;
        uint32 idx = ((off - 0x200u) >> 2) & 15u;
        r = spifi_cmbuf[slot][idx];
        sim_debug(SCSI_DBG_BUS, &rz_dev, "SPIFI CMBUF RD slot=%u idx=%u -> 0x%02X\n", slot, idx, r);
        return r;
    }
    switch (off) {
    case 0x00u: r = spifi_spstat; break;
    case 0x04u: r = spifi_cmlen; break;
    case 0x08u: r = spifi_cmdpage; break;
    case 0x0Cu: r = spifi_cnt_hi; break;
    case 0x10u: r = spifi_cnt_mid; break;
    case 0x14u: r = spifi_cnt_lo; break;
    case 0x24u: r = spifi_intr_reg & 0xFFu; break;
    case 0x28u: r = spifi_imask; break;
    case 0x2Cu: r = spifi_prctrl; break;
    case 0x30u: r = (spifi_bus.phase & 7u) << 3; break;
    case 0x34u: r = spifi_init_status; break;
    case 0x38u: r = 0; break; /* fifoctrl: FIFO empty */
    case 0x40u: r = spifi_config; break;
    case 0x44u: r = spifi_data_xfer; break;
    case 0x4Cu: r = spifi_select_reg; break;
    case 0x54u: r = spifi_select_cmd; break;
    case 0x5Cu: r = spifi_autodata; break;
    case 0x60u: r = spifi_loopdata; break;
    case 0x7Cu: r = spifi_icond; break;
    case 0x80u: r = spifi_fastwide; break;
    case 0x84u: r = spifi_exctrl; break;
    case 0x88u: r = spifi_reg88; break;
    default:    r = 0; break;
    }
    sim_debug(SCSI_DBG_BUS, &rz_dev, "SPIFI RD off=0x%03X -> 0x%08X\n", off, r);
    return r;
}

void news5000_spifi_write(uint32 off, uint32 val)
{
    off &= 0xFFCu; /* [NEWSOS421] spifi_write_reg uses byte access at reg+3 */
    sim_debug(SCSI_DBG_BUS, &rz_dev, "SPIFI WR off=0x%03X val=0x%08X\n", off, val);
    if (off >= 0x200u && off < 0x400u) {
        uint32 slot = ((off - 0x200u) >> 6) & 7u;
        uint32 idx = ((off - 0x200u) >> 2) & 15u;
        spifi_cmbuf[slot][idx] = val & 0xFFu;
        return;
    }
    switch (off) {
    case 0x00u: spifi_spstat = val & 0xFFu; break;
    case 0x04u: spifi_cmlen = val; break;
    case 0x08u: spifi_cmdpage = val & 7u; break;
    case 0x0Cu: spifi_cnt_hi = val & 0xFFu; break;
    case 0x10u: spifi_cnt_mid = val & 0xFFu; break;
    case 0x14u: spifi_cnt_lo = val & 0xFFu; break;
    case 0x24u: spifi_intr_reg &= (val & 0xFFu); break;
    case 0x28u: spifi_imask = val; break;
    case 0x2Cu: spifi_prctrl = val; break;
    case 0x34u: spifi_init_status = val; break;
    case 0x38u: break;
    case 0x40u: spifi_config = val; break;
    case 0x44u: spifi_data_xfer = val; break;
    case 0x4Cu:
        /* [NEWSOS421] reg 0x4C (PRSEL): write-1-to-set bits (FCOMP clears completed target bit) */
        spifi_select_reg |= (val & 0xFFu);
        break;
    case 0x54u: {
        uint32 host_id = spifi_config & 7u;
        uint32 tid = (val >> 4) & 7u;
        spifi_select_cmd = val & 0xFFu;
        spifi_cur_tgt = tid;
        spifi_cmdpage = tid & 7u; /* [NEWSOS421] reg 0x08 (cmdpage) reflects selected target ID */
        if (tid == host_id || !scsi_arbitrate(&spifi_bus, host_id)) {
            spifi_intr_reg |= 0x08u; /* timeout */
            sim_activate(&rz_unit[8], 20);
            break;
        }
        scsi_set_atn(&spifi_bus);
        if (!scsi_select(&spifi_bus, tid)) {
            scsi_release(&spifi_bus);
            spifi_intr_reg |= 0x08u; /* timeout */
            sim_activate(&rz_unit[8], 20);
            break;
        }
        if (spifi_bus.phase == SCSI_MSGO) {
            uint8 msg = (uint8)(spifi_cmbuf[host_id][0] & 0xFFu);
            scsi_release_atn(&spifi_bus);
            scsi_write(&spifi_bus, &msg, 1);
        }
        spifi_icond = 0;
        spifi_spstat = 0;
        spifi_intr_reg |= 0x01u;
        sim_activate(&rz_unit[8], 20);
        break;
    }
    case 0x58u: {
        uint32 cmd = val & 0xFFu;
        uint32 host_id = spifi_config & 7u;
        if (cmd == 0x02u) { /* Send CDB */
            uint8 cdb[16];
            uint32 len = spifi_cmlen & 0x3Fu;
            uint32 i;
            if (len > 16u) len = 16u;
            for (i = 0; i < len; i++)
                cdb[i] = (uint8)(spifi_cmbuf[host_id][i] & 0xFFu);
            mips_scsi_write_cmd(&spifi_bus, cdb, len);
            spifi_intr_reg |= 0x01u;
            sim_activate(&rz_unit[8], 20);
        } else if (cmd == 0x01u || cmd == 0x00u) { /* DATA IN / DATA OUT via DMAC3 */
            uint32 total = ((spifi_cnt_hi & 0xFFu) << 16) |
                           ((spifi_cnt_mid & 0xFFu) << 8) |
                           (spifi_cnt_lo & 0xFFu);
            uint32 rem = dmac3_len;
            if (rem > total) rem = total;
            while (rem > 0) {
                uint32 chunk = rem;
                t_addr ram_sz = 0;
                uint8 *ram = mips_ram_ptr(&ram_sz);
                if (chunk > sizeof(spifi_dma_buf)) chunk = sizeof(spifi_dma_buf);
                if (cmd == 0x01u) {
                    uint32 got = mips_storage_read_data(&spifi_bus, spifi_dma_buf, chunk);
                    uint32 off = 0;
                    if (got == 0)
                        break;
                    while (off < got) {
                        uint32 va = dmac3_addr + off;
                        uint32 page_rem = 0x1000u - (va & 0xFFFu);
                        uint32 seg = got - off;
                        uint32 pte = dmac3_map[(va >> 12) & 0x1FFu];
                        t_uint64 pa;
                        if (seg > page_rem)
                            seg = page_rem;
                        /* [NEWSOS421] NEWS-OS passes KSEG0/KSEG1 addresses directly when the
                         * corresponding DMAC3 map slot is unpopulated (0). */
                        if (pte == 0 && (va & 0xC0000000u) == 0x80000000u)
                            pa = (t_uint64)(va & 0x1FFFFFFFu);
                        else
                            pa = ((t_uint64)(pte & 0x000FFFFFu) << 12) | (va & 0xFFFu);
                        if (ram != NULL && pa <= (t_uint64)ram_sz && (t_uint64)seg <= (t_uint64)ram_sz - pa) {
                            memcpy(ram + pa, spifi_dma_buf + off, seg);
                            mips_ifetch_invalidate_phys(pa, seg);
                        } else {
                            uint32 k;
                            for (k = 0; k < seg; k++)
                                mips_phys_write(pa + k, 1, spifi_dma_buf[off + k]);
                        }
                        off += seg;
                    }
                    dmac3_addr += got;
                    dmac3_len -= got;
                    total -= got;
                    rem -= got;
                    if (got < chunk)
                        break;
                } else {
                    uint32 put;
                    uint32 off = 0;
                    while (off < chunk) {
                        uint32 va = dmac3_addr + off;
                        uint32 page_rem = 0x1000u - (va & 0xFFFu);
                        uint32 seg = chunk - off;
                        uint32 pte = dmac3_map[(va >> 12) & 0x1FFu];
                        t_uint64 pa;
                        if (seg > page_rem)
                            seg = page_rem;
                        if (pte == 0 && (va & 0xC0000000u) == 0x80000000u)
                            pa = (t_uint64)(va & 0x1FFFFFFFu);
                        else
                            pa = ((t_uint64)(pte & 0x000FFFFFu) << 12) | (va & 0xFFFu);
                        if (ram != NULL && pa <= (t_uint64)ram_sz && (t_uint64)seg <= (t_uint64)ram_sz - pa) {
                            memcpy(spifi_dma_buf + off, ram + pa, seg);
                        } else {
                            uint32 k;
                            for (k = 0; k < seg; k++) {
                                t_uint64 v = 0;
                                mips_phys_read(pa + k, 1, &v);
                                spifi_dma_buf[off + k] = (uint8)v;
                            }
                        }
                        off += seg;
                    }
                    put = mips_storage_write_data(&spifi_bus, spifi_dma_buf, chunk);
                    if (put == 0)
                        break;
                    dmac3_addr += put;
                    dmac3_len -= put;
                    total -= put;
                    rem -= put;
                    if (put < chunk)
                        break;
                }
            }
            spifi_cnt_hi = (total >> 16) & 0xFFu;
            spifi_cnt_mid = (total >> 8) & 0xFFu;
            spifi_cnt_lo = total & 0xFFu;
            dmac3_csr &= ~1u;
            spifi_intr_reg |= 0x01u;
            sim_activate(&rz_unit[8], 20);
        } else if (cmd == 0x03u) { /* STATUS + MSG IN */
            uint8 sts = 0, msg = 0;
            if (spifi_bus.phase == SCSI_STS)
                scsi_read(&spifi_bus, &sts, 1);
            if (spifi_bus.phase == SCSI_MSGI)
                scsi_read(&spifi_bus, &msg, 1);
            spifi_cmbuf[spifi_cur_tgt & 7u][15] = sts;
            scsi_release(&spifi_bus);
            spifi_select_reg &= ~(1u << (spifi_cur_tgt & 7u)); /* [NEWSOS421] signal completed target in reg 0x4C */
            spifi_intr_reg |= 0x80u; /* INTR_FCOMP */
            sim_activate(&rz_unit[8], 20);
        } else if (cmd == 0x04u) { /* Abort */
            scsi_release(&spifi_bus);
        }
        break;
    }
    case 0x5Cu:
        spifi_autodata = val;
        if (val & 0xC0u)
            spifi_sw_reset();
        break;
    case 0x60u: spifi_loopdata = val; break;
    case 0x7Cu: spifi_icond = val; break;
    case 0x80u: spifi_fastwide = val; break;
    case 0x84u: spifi_exctrl = val; break;
    case 0x88u: spifi_reg88 = val; break;
    default: break;
    }
}
