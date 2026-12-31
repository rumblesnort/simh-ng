/* mips_sii.c: DEC DC7061 SII SCSI controller for KN01 (PMAX) / KN230 (MIPSmate)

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
     [DC7061]    DEC DC7061 SII SCSI Interface Chip Specification
     [KN01SYS]   DECstation 3100/2100 (KN01) Functional Specification
     [KN230SYS]  DECsystem 5100 (KN230) System Manual
     [NETBSD]    NetBSD 11.x pmax (sii.c, siireg.h) - factual register/bitmask
                 cross-check only; no code copied
*/

#include "mips_defs.h"
#include "mips_rzdev.h"

extern uint8 sii_sram_read_byte(uint32 off);
extern void sii_sram_write_byte(uint32 off, uint8 val);
extern void sii_irq_set(void);
extern void sii_irq_clr(void);

#define SII_SCSI_ID         7u
#define SII_MAXFR           (1u << 16)

/* CSR bits */
#define SII_CSR_IE          0x0001u

/* CSTAT bits */
#define SII_CSTAT_CI        0x8000u
#define SII_CSTAT_DI        0x4000u
#define SII_CSTAT_RST       0x2000u
#define SII_CSTAT_BER       0x1000u
#define SII_CSTAT_OBC       0x0800u
#define SII_CSTAT_BUF       0x0400u
#define SII_CSTAT_LDN       0x0200u
#define SII_CSTAT_SCH       0x0080u
#define SII_CSTAT_CON       0x0040u
#define SII_CSTAT_SIP       0x0004u
#define SII_CSTAT_LST       0x0002u
#define SII_CSTAT_W1C_MASK  0x3E82u

/* DSTAT bits */
#define SII_DSTAT_CI        0x8000u
#define SII_DSTAT_DI        0x4000u
#define SII_DSTAT_DNE       0x2000u
#define SII_DSTAT_TCZ       0x1000u
#define SII_DSTAT_TBE       0x0800u
#define SII_DSTAT_IBF       0x0400u
#define SII_DSTAT_IPE       0x0200u
#define SII_DSTAT_OBB       0x0100u
#define SII_DSTAT_MIS       0x0010u
#define SII_DSTAT_W1C_MASK  0x2210u

/* COMM bits */
#define SII_COMM_DMA        0x8000u
#define SII_COMM_RST        0x4000u
#define SII_COMM_XFER       0x0800u
#define SII_COMM_SELECT     0x0400u
#define SII_COMM_DISCON     0x0200u
#define SII_COMM_CHIP_RST   0x0100u
#define SII_COMM_BUS_RST    0x0080u
#define SII_COMM_ATN        0x0008u

#define UNIT_V_DTYPE        (SCSI_V_UF + 0)
#define UNIT_M_DTYPE        0x1Fu
#define UNIT_DTYPE          (UNIT_M_DTYPE << UNIT_V_DTYPE)
#define GET_DTYPE(x)        (((x) >> UNIT_V_DTYPE) & UNIT_M_DTYPE)

static uint16 sii_csr = 0;
static uint16 sii_id = 0x8007u;
static uint16 sii_slcsr = 0;
static uint16 sii_destat = 0;
static uint16 sii_dstmo = 0;
static uint16 sii_data = 0;
static uint16 sii_dmctrl = 0;
static uint16 sii_dmlotc = 0;
static uint16 sii_dmaddrl = 0;
static uint16 sii_dmaddrh = 0;
static uint16 sii_dmabyte = 0;
static uint16 sii_stlp = 0;
static uint16 sii_ltlp = 0;
static uint16 sii_ilp = 0;
static uint16 sii_dsctrl = 0;
static uint16 sii_cstat = 0;
static uint16 sii_dstat = 0;
static uint16 sii_comm = 0;
static uint16 sii_dictrl = 0;
static uint16 sii_clock = 0;
static t_bool sii_rx_latched = FALSE;
static uint32 sii_rx_phase = 0;
static uint8 sii_pio_cmd[16];
static uint32 sii_pio_cmd_len = 0;
static uint8 *sii_buf = NULL;
static SCSI_BUS sii_bus;

static t_stat rz_svc(UNIT *uptr);
static t_stat rz_reset(DEVICE *dptr);
static t_stat rz_attach(UNIT *uptr, CONST char *cptr);
static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

#define SII_DBG_REG         0x0001u

static DEBTAB rz_debug[] = {
    { "REG",  SII_DBG_REG,  "SII register activity" },
    { "SCMD", SCSI_DBG_CMD, "SCSI commands" },
    { "SMSG", SCSI_DBG_MSG, "SCSI messages" },
    { "SBUS", SCSI_DBG_BUS, "SCSI bus activity" },
    { "SDSK", SCSI_DBG_DSK, "SCSI disk activity" },
    { "STAP", SCSI_DBG_TAP, "SCSI tape activity" },
    { 0 }
};

static UNIT rz_unit[] = {
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_ROABLE+(RZU_DTYPE << UNIT_V_DTYPE), 512000) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RZ24_DTYPE << UNIT_V_DTYPE), 409791) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(RRD42_DTYPE << UNIT_V_DTYPE), 1160156) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(TZ30_DTYPE << UNIT_V_DTYPE), 0) },
    { UDATA(&rz_svc, UNIT_FIX+UNIT_ATTABLE+UNIT_DISABLE+UNIT_DIS+UNIT_ROABLE+(TZK10_DTYPE << UNIT_V_DTYPE), 0) },
    { UDATA(&rz_svc, UNIT_DIS, 0) },
    { UDATA(&rz_svc, UNIT_DIS, 0) }
};

static MTAB rz_mod[] = {
    { MTAB_XTD|MTAB_VUN, 0, "write enabled", "WRITEENABLED", &scsi_set_wlk, &scsi_show_wlk, NULL },
    { MTAB_XTD|MTAB_VUN, 1, NULL, "LOCKED", &scsi_set_wlk, NULL, NULL },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "MODEL", "MODEL", &mips_storage_set_model, &mips_storage_show_model, NULL, "Set FB-030 storage identity preset" },
    { MTAB_XTD|MTAB_VDV, 0, "DEC DC7061 SII SCSI Controller sii0, PA 0x1A000000, ID 7", NULL, NULL, NULL, NULL, "Display SCSI controller" },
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
    return "DEC DC7061 SII SCSI Controller, PA 0x1A000000, 64KB DMA SRAM, 7 SCSI targets (RZ0-RZ6)";
}

DEVICE rz_dev = {
    "RZ", rz_unit, NULL, rz_mod,
    9, 16, 24, 1, 16, 8,
    NULL, NULL, &rz_reset,
    NULL, &rz_attach, &mips_storage_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_DISK | DEV_SECTORS,
    0, rz_debug, NULL, NULL, &scsi_help, &sim_disk_attach_help, NULL, &rz_description
};

static void sii_update_status_irq(t_bool async_irq)
{
    t_bool ci = (sii_cstat & SII_CSTAT_W1C_MASK) != 0;
    t_bool di = (sii_dstat & SII_DSTAT_W1C_MASK) != 0;
    uint16 flags;

    /*
     * [DC7061] / ULTRIX V4.5: After SELECT completes with CON=1 and the host
     * writes COMM with matching output phase (no XFER), TBE is asserted.
     * ULTRIX's sii_sm clears the process-phase flag on the SELECT completion
     * interrupt and relies on a follow-up interrupt while TBE is asserted to
     * enter the MSGO phase handler. Only assert DI for TBE/IBF when connected
     * and not already in an XFER/DNE completion.
     */
    if ((sii_cstat & SII_CSTAT_CON) &&
        !(sii_dstat & SII_DSTAT_DNE) &&
        (sii_dstat & (SII_DSTAT_TBE | SII_DSTAT_IBF)))
        di = TRUE;

    flags = (ci ? SII_CSTAT_CI : 0) | (di ? SII_DSTAT_DI : 0);

    sii_cstat = (uint16)((sii_cstat & ~(SII_CSTAT_CI | SII_CSTAT_DI)) | flags);
    sii_dstat = (uint16)((sii_dstat & ~(SII_DSTAT_CI | SII_DSTAT_DI)) | flags);

    if ((sii_csr & SII_CSR_IE) && (ci || di)) {
        sim_debug(SII_DBG_REG, &rz_dev,
                  "IRQ set async=%d csr=%04X cstat=%04X dstat=%04X\n",
                  async_irq ? 1 : 0, sii_csr, sii_cstat, sii_dstat);
        if (async_irq)
            sim_activate(&rz_unit[8], 30);
        else
            sii_irq_set();
    } else {
        sim_cancel(&rz_unit[8]);
        sii_irq_clr();
    }
}

static t_stat rz_svc(UNIT *uptr)
{
    (void)uptr;
    if ((sii_csr & SII_CSR_IE) && ((sii_cstat & (SII_CSTAT_CI | SII_CSTAT_DI)) != 0))
        sii_irq_set();
    return SCPE_OK;
}

static void sii_chip_reset(t_bool bus_rst)
{
    sii_csr = 0;
    sii_id = 0x8007u;
    sii_slcsr = 0;
    sii_destat = 0;
    sii_dstmo = 0;
    sii_data = 0;
    sii_dmctrl = 0;
    sii_dmlotc = 0;
    sii_dmaddrl = 0;
    sii_dmaddrh = 0;
    sii_dmabyte = 0;
    sii_cstat = bus_rst ? SII_CSTAT_RST : 0;
    sii_dstat = 0;
    sii_comm = 0;
    sii_rx_latched = FALSE;
    sii_rx_phase = 0;
    sii_pio_cmd_len = 0;
    scsi_reset(&sii_bus);
    sii_update_status_irq(FALSE);
}

static t_stat rz_reset(DEVICE *dptr)
{
    uint32 i;
    t_stat r;
    if (sii_buf == NULL)
        sii_buf = (uint8 *)calloc(SII_MAXFR, 1);
    if (sii_buf == NULL)
        return SCPE_MEM;

    r = scsi_init(&sii_bus, SII_MAXFR);
    if (r != SCPE_OK)
        return r;
    sii_bus.dptr = dptr;
    for (i = 0; i < 8u; i++) {
        if (i == SII_SCSI_ID)
            rz_unit[i].flags = UNIT_DIS;
        scsi_add_unit(&sii_bus, i, &rz_unit[i]);
        scsi_set_unit(&sii_bus, &rz_unit[i], &rzdev_tab[GET_DTYPE(rz_unit[i].flags)]);
        scsi_reset_unit(&rz_unit[i]);
    }

    sii_chip_reset(FALSE);
    return SCPE_OK;
}

static t_stat rz_attach(UNIT *uptr, CONST char *cptr)
{
    if (uptr->flags & UNIT_DIS)
        uptr->flags &= ~UNIT_DIS;
    return mips_storage_attach_ex(uptr, cptr, drv_types);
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
    scsi_set_unit(&sii_bus, uptr, &rzdev_tab[val]);
    scsi_reset_unit(uptr);
    return SCPE_OK;
}

static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 dt = GET_DTYPE(uptr->flags);
    (void)val; (void)desc;
    if (dt < sizeof(drv_types) / sizeof(drv_types[0]))
        fprintf(st, "%s", drv_types[dt]);
    return SCPE_OK;
}

uint32 mips_sii_read(uint32 offset)
{
    uint32 reg = (offset >> 2) & 0x3Fu;
    switch (reg) {
    case 0x00: return 0;
    case 0x01: { /* [DC7061] SC1: live SCSI control signals */
        uint32 sc1 = 0;
        if (sii_cstat & SII_CSTAT_CON) {
            sc1 |= (uint32)(sii_bus.phase & 7u); /* IO=bit0, CD=bit1, MSG=bit2 */
            /*
             * [DC7061]: While a prefetched input byte is latched in DATA
             * (sii_rx_latched), ACK has not yet been driven for it on the
             * SCSI bus, so keep REQ asserted in SC1 (needed by ULTRIX V4.5
             * IBF handler on the final MSGI COMMAND COMPLETE byte).
             */
            if (sii_bus.req || sii_rx_latched)
                sc1 |= 0x0010u; /* REQ */
            sc1 |= 0x0100u;     /* BSY */
        }
        return sc1;
    }
    case 0x02: return 0;
    case 0x03: return sii_csr;
    case 0x04: return sii_id;
    case 0x05: return sii_slcsr;
    case 0x06: return sii_destat;
    case 0x07: return sii_dstmo;
    case 0x08:
        sii_dstat &= (uint16)~SII_DSTAT_IBF;
        return sii_data;
    case 0x09: return sii_dmctrl;
    case 0x0A: return sii_dmlotc;
    case 0x0B: return sii_dmaddrl;
    case 0x0C: return sii_dmaddrh;
    case 0x0D: return sii_dmabyte;
    case 0x0E: return sii_stlp;
    case 0x0F: return sii_ltlp;
    case 0x10: return sii_ilp;
    case 0x11: return sii_dsctrl;
    case 0x12:
        sim_debug(SII_DBG_REG, &rz_dev, "R CSTAT=%04X pc=%08X\n", sii_cstat, (uint32)CPU->pc);
        return sii_cstat;
    case 0x13:
        sim_debug(SII_DBG_REG, &rz_dev, "R DSTAT=%04X pc=%08X\n", sii_dstat, (uint32)CPU->pc);
        return sii_dstat;
    case 0x14:
        sim_debug(SII_DBG_REG, &rz_dev, "R COMM=%04X pc=%08X\n", sii_comm, (uint32)CPU->pc);
        return sii_comm;
    case 0x15: return sii_dictrl;
    case 0x16: return sii_clock;
    default:   return 0;
    }
}

void mips_sii_write(uint32 offset, uint32 data)
{
    uint32 reg = (offset >> 2) & 0x3Fu;
    uint16 val = (uint16)(data & 0xFFFFu);

    if (reg == 0x03 || reg == 0x04 || reg == 0x12 || reg == 0x13 || reg == 0x14 ||
        reg == 0x05 || reg == 0x08 || reg == 0x09 || reg == 0x0A || reg == 0x0B || reg == 0x0C) {
        sim_debug(SII_DBG_REG, &rz_dev,
                  "W reg=0x%02X val=0x%04X pc=%08X (csr=%04X cstat=%04X dstat=%04X comm=%04X phase=%u)\n",
                  reg, val, (uint32)CPU->pc, sii_csr, sii_cstat, sii_dstat, sii_comm, (uint32)(sii_bus.phase & 7u));
    }

    switch (reg) {
    case 0x03:
        sii_csr = val;
        sii_update_status_irq(FALSE);
        break;
    case 0x04: sii_id = val; break;
    case 0x05: sii_slcsr = val; break;
    case 0x06: sii_destat = val; break;
    case 0x07: sii_dstmo = val; break;
    case 0x08: sii_data = val; break;
    case 0x09: sii_dmctrl = val; break;
    case 0x0A: sii_dmlotc = val & 0x1FFFu; break;
    case 0x0B: sii_dmaddrl = val; break;
    case 0x0C: sii_dmaddrh = val & 0x0003u; break;
    case 0x0D: sii_dmabyte = val; break;
    case 0x0E: sii_stlp = val; break;
    case 0x0F: sii_ltlp = val; break;
    case 0x10: sii_ilp = val; break;
    case 0x11: sii_dsctrl = val; break;
    case 0x12: /* CSTAT W1C */
        sii_cstat &= (uint16)~(val & SII_CSTAT_W1C_MASK);
        sii_update_status_irq(FALSE);
        break;
    case 0x13: /* DSTAT W1C */
        sii_dstat &= (uint16)~(val & SII_DSTAT_W1C_MASK);
        if ((val & SII_DSTAT_DNE) && (sii_cstat & SII_CSTAT_CON) &&
            (sii_dstat & SII_DSTAT_TCZ) && sii_bus.req &&
            !(sii_dstat & SII_DSTAT_MIS)) {
            /*
             * [DC7061] / ULTRIX V4.5: A multi-chunk DMA transfer (e.g. 16 KB
             * Read(6) split into 4 KB DMLOTC chunks) finishes with DNE|TCZ and
             * REQ still asserted in DATI/DATO. Once the host W1Cs DNE, assert
             * IBF (DATI) or TBE (DATO) so the follow-up interrupt schedules the
             * next DMA chunk at 801F0C7C.
             */
            uint32 ph = sii_bus.phase & 7u;
            if (ph == SCSI_DATI)
                sii_dstat |= SII_DSTAT_IBF;
            else if (ph == SCSI_DATO)
                sii_dstat |= SII_DSTAT_TBE;
        }
        sii_update_status_irq(FALSE);
        break;
    case 0x15: sii_dictrl = val; break;
    case 0x16: sii_clock = val; break;
    case 0x14: { /* COMM */
        uint32 tgt = sii_slcsr & 7u;
        uint32 ini = sii_id & 7u;
        sii_comm = val;

        if (val & (SII_COMM_CHIP_RST | SII_COMM_BUS_RST | SII_COMM_RST)) {
            /*
             * [DC7061] / ULTRIX V4.5: sii_init issues a reset write to COMM
             * before CAM structures are allocated. Raising SII_CSTAT_RST here
             * triggers an immediate SCSI bus-reset interrupt and NULL deref
             * in sii_intr(). Leave bus-reset status clear on COMM reset.
             *
             * Also, after a selection timeout (CSTAT_SIP), ULTRIX V4.5 writes
             * COMM=0x0100 (abort/chip reset) and then immediately does
             * CSR |= RSE without re-programming CSR/ID/DSTMO. Preserve host
             * configuration registers on standalone 0x0100 so IE/PCE/HPM are
             * not permanently wiped after probing an empty SCSI target ID.
             */
            if ((val & (SII_COMM_BUS_RST | SII_COMM_RST)) == 0 &&
                (sii_cstat & SII_CSTAT_SIP) != 0) {
                sii_cstat = 0;
                sii_dstat = 0;
                sii_comm = 0;
                sii_rx_latched = FALSE;
                sii_rx_phase = 0;
                sii_pio_cmd_len = 0;
                scsi_release(&sii_bus);
                sii_update_status_irq(FALSE);
            } else {
                sii_chip_reset(FALSE);
            }
            break;
        }
        if (val & SII_COMM_DISCON) {
            scsi_release(&sii_bus);
            sii_rx_latched = FALSE;
            sii_pio_cmd_len = 0;
            sii_cstat = (uint16)((sii_cstat & ~(SII_CSTAT_CON | SII_CSTAT_SIP)) | SII_CSTAT_SCH);
            sii_dstat &= ~0x0007u;
            sii_update_status_irq(TRUE);
            break;
        }
        if (val & SII_COMM_SELECT) {
            if (sii_cstat & SII_CSTAT_CON) {
                /*
                 * [DC7061] / ULTRIX V4.5: s_clear_atn reads COMM (which still
                 * has SELECT latched from the preceding selection), clears ATN,
                 * and writes it back. While already connected (CON=1), do NOT
                 * re-arbitrate (which falsely fails with LST and drops CON).
                 */
                if (val & SII_COMM_ATN)
                    scsi_set_atn(&sii_bus);
                else
                    scsi_release_atn(&sii_bus);
                if (!(val & SII_COMM_XFER))
                    break;
            } else {
                sii_rx_latched = FALSE;
                sii_pio_cmd_len = 0;
                if (!scsi_arbitrate(&sii_bus, ini)) {
                    sii_cstat = (uint16)((sii_cstat & ~(SII_CSTAT_CON | SII_CSTAT_SIP)) | SII_CSTAT_LST);
                    sii_update_status_irq(TRUE);
                    break;
                }
                if (val & SII_COMM_ATN)
                    scsi_set_atn(&sii_bus);
                else
                    scsi_release_atn(&sii_bus);
                if (!scsi_select(&sii_bus, tgt)) {
                    scsi_release(&sii_bus);
                    /* No target responded: leave SIP set (no CI/DI) so host times out with ENXIO */
                    sii_cstat = (uint16)((sii_cstat & ~SII_CSTAT_CON) | SII_CSTAT_SIP);
                    sii_dstat &= ~0x0007u;
                    sii_update_status_irq(FALSE);
                    break;
                }
                sii_cstat = (uint16)((sii_cstat & ~SII_CSTAT_SIP) | SII_CSTAT_CON | SII_CSTAT_SCH);
                if ((val & SII_COMM_XFER) && sii_bus.phase == SCSI_MSGO) {
                    uint8 b = (uint8)(sii_data & 0xFFu);
                    scsi_release_atn(&sii_bus);
                    scsi_write(&sii_bus, &b, 1);
                    sii_dstat |= SII_DSTAT_DNE;
                }
                sii_dstat = (uint16)((sii_dstat & ~0x0007u) | (sii_bus.phase & 7u));
                if ((sii_cstat & SII_CSTAT_CON) && ((sii_bus.phase & 7u) != (val & 7u)))
                    sii_dstat |= SII_DSTAT_MIS;
                if (scsi_state(&sii_bus, tgt) == SCSI_DISC)
                    sii_cstat = (uint16)((sii_cstat & ~SII_CSTAT_CON) | SII_CSTAT_SCH);
                sii_update_status_irq(TRUE);
                break;
            }
        }
        if ((val & 0x0F80u) == 0u) {
            if (sii_cstat & SII_CSTAT_CON) {
                uint32 exp = val & 7u;
                if (sii_rx_latched && sii_rx_phase != (sii_bus.phase & 7u))
                    sii_rx_latched = FALSE;
                if (sii_rx_latched && exp == sii_rx_phase) {
                    sii_dstat = (uint16)((sii_dstat & ~(SII_DSTAT_MIS | 7u)) | SII_DSTAT_IBF | exp);
                    sii_update_status_irq(FALSE);
                } else if (!sii_rx_latched && (exp & 1u) && ((sii_bus.phase & 7u) == exp)) {
                    uint8 b = 0;
                    if (scsi_read(&sii_bus, &b, 1) > 0) {
                        sii_data = b;
                        sii_rx_latched = TRUE;
                        sii_rx_phase = exp;
                        sii_dstat = (uint16)((sii_dstat & ~(SII_DSTAT_MIS | 7u)) | SII_DSTAT_IBF | exp);
                    } else {
                        sii_dstat = (uint16)((sii_dstat & ~7u) | (sii_bus.phase & 7u) | SII_DSTAT_MIS);
                    }
                    sii_update_status_irq(FALSE);
                } else if (!sii_rx_latched && !(exp & 1u) && ((sii_bus.phase & 7u) == exp)) {
                    /*
                     * [DC7061]: When the host writes COMM with CON + matching output
                     * phase (MSGO/CMD/DATO) without XFER (e.g. ULTRIX V4.5 s_xfer_msgo),
                     * clear MIS and assert TBE so the host proceeds to load DATA.
                     */
                    sii_dstat = (uint16)((sii_dstat & ~(SII_DSTAT_MIS | 7u)) | SII_DSTAT_TBE | exp);
                    sii_update_status_irq(FALSE);
                } else if ((sii_bus.phase & 7u) != exp) {
                    sii_dstat = (uint16)((sii_dstat & ~7u) | (sii_bus.phase & 7u) | SII_DSTAT_MIS);
                    sii_update_status_irq(FALSE);
                }
            }
            break;
        }
        if (val & SII_COMM_XFER) {
            uint32 exp = val & 7u;
            uint32 cur = sii_bus.phase & 7u;
            if (!(val & SII_COMM_DMA) && sii_rx_latched && exp == sii_rx_phase) {
                sii_rx_latched = FALSE;
                sii_dstat &= (uint16)~(SII_DSTAT_DNE | SII_DSTAT_TCZ | SII_DSTAT_OBB |
                                       SII_DSTAT_MIS | SII_DSTAT_IBF | SII_DSTAT_TBE);
                sii_dstat |= SII_DSTAT_DNE;
                if (exp == SCSI_MSGI && !sii_bus.req)
                    scsi_release(&sii_bus);
                if (scsi_state(&sii_bus, tgt) == SCSI_DISC)
                    sii_cstat = (uint16)((sii_cstat & ~SII_CSTAT_CON) | SII_CSTAT_SCH);
                else if ((sii_bus.phase & 7u) != exp)
                    sii_dstat |= SII_DSTAT_MIS;
                sii_dstat = (uint16)((sii_dstat & ~0x0007u) | (sii_bus.phase & 7u));
                sii_update_status_irq(FALSE);
                break;
            }
            sii_dstat &= (uint16)~(SII_DSTAT_DNE | SII_DSTAT_TCZ | SII_DSTAT_OBB |
                                   SII_DSTAT_MIS | SII_DSTAT_IBF | SII_DSTAT_TBE);
            if (!(sii_cstat & SII_CSTAT_CON) || exp != cur) {
                sii_dstat = (uint16)((sii_dstat & ~0x0007u) | cur | SII_DSTAT_MIS);
                sii_update_status_irq((val & SII_COMM_DMA) != 0);
                break;
            }
            if (val & SII_COMM_DMA) {
                uint32 len = sii_dmlotc & 0x1FFFu;
                uint32 addr = (((uint32)(sii_dmaddrh & 3u) << 16) | sii_dmaddrl) & 0x1FFFFu;
                uint32 rem = 0;
                if (len == 0)
                    len = 8192u;
                if (cur == SCSI_DATO || cur == SCSI_CMD || cur == SCSI_MSGO) {
                    uint32 i, txc;
                    for (i = 0; i < len; i++)
                        sii_buf[i] = sii_sram_read_byte((addr + i) & 0x1FFFFu);
                    if (cur == SCSI_MSGO && !(val & SII_COMM_ATN))
                        scsi_release_atn(&sii_bus);
                    txc = mips_scsi_write_cmd(&sii_bus, sii_buf, len);
                    addr = (addr + txc) & 0x1FFFFu;
                    rem = len - txc;
                } else {
                    uint32 i, total = 0;
                    if (sii_rx_latched) {
                        /*
                         * [DC7061] / ULTRIX V4.5: A non-XFER COMM write in an
                         * input phase (e.g. DATI) prefetches byte 0 into DATA
                         * to assert IBF. When the host then starts DMA for the
                         * full transfer length, drain that latched byte first
                         * so we do not lose byte 0 or leave a stale latch into
                         * the subsequent phase (e.g. STS).
                         */
                        if (sii_rx_phase == cur && total < len)
                            sii_buf[total++] = (uint8)(sii_data & 0xFFu);
                        sii_rx_latched = FALSE;
                    }
                    while (sii_bus.phase == cur && total < len) {
                        uint32 txc = (cur == SCSI_DATI)
                            ? mips_storage_read_data(&sii_bus, sii_buf + total, len - total)
                            : scsi_read(&sii_bus, sii_buf + total, len - total);
                        if (txc == 0)
                            break;
                        total += txc;
                    }
                    for (i = 0; i < total; i++)
                        sii_sram_write_byte((addr + i) & 0x1FFFFu, sii_buf[i]);
                    if (total > 0 && ((addr + total) & 1u)) {
                        sii_dmabyte = sii_buf[total - 1];
                        sii_dstat |= SII_DSTAT_OBB;
                    }
                    addr = (addr + total) & 0x1FFFFu;
                    rem = len - total;
                }
                sii_dmlotc = (uint16)(rem & 0x1FFFu);
                sii_dmaddrl = (uint16)(addr & 0xFFFFu);
                sii_dmaddrh = (uint16)((addr >> 16) & 3u);
                sii_dstat |= SII_DSTAT_DNE;
                if (rem == 0)
                    sii_dstat |= SII_DSTAT_TCZ;
                else
                    sii_dstat |= SII_DSTAT_MIS;
                if (sii_bus.phase != cur && (sii_cstat & SII_CSTAT_CON))
                    sii_dstat |= SII_DSTAT_MIS;
                if (scsi_state(&sii_bus, tgt) == SCSI_DISC)
                    sii_cstat = (uint16)((sii_cstat & ~SII_CSTAT_CON) | SII_CSTAT_SCH);
                sii_dstat = (uint16)((sii_dstat & ~0x0007u) | (sii_bus.phase & 7u));
                sii_update_status_irq(TRUE);
            } else {
                if (cur == SCSI_DATO || cur == SCSI_CMD || cur == SCSI_MSGO) {
                    uint8 b = (uint8)(sii_data & 0xFFu);
                    if (cur == SCSI_CMD) {
                        /*
                         * [DC7061] / sim_scsi: scsi_command() returns 0 until
                         * all CDB bytes are supplied in one scsi_write() call.
                         * Buffer 1-byte PIO CMD writes (used by ULTRIX V4.5)
                         * and flush once sim_scsi accepts the complete CDB.
                         */
                        if (sii_pio_cmd_len < sizeof(sii_pio_cmd))
                            sii_pio_cmd[sii_pio_cmd_len++] = b;
                        if (mips_scsi_write_cmd(&sii_bus, sii_pio_cmd, sii_pio_cmd_len) > 0 ||
                            sii_pio_cmd_len >= sizeof(sii_pio_cmd))
                            sii_pio_cmd_len = 0;
                    } else {
                        if (cur == SCSI_MSGO && !(val & SII_COMM_ATN))
                            scsi_release_atn(&sii_bus);
                        scsi_write(&sii_bus, &b, 1);
                    }
                    sii_dstat |= (SII_DSTAT_DNE | SII_DSTAT_TBE);
                } else {
                    uint8 b = 0;
                    if (scsi_read(&sii_bus, &b, 1) > 0) {
                        sii_data = b;
                        sii_dstat |= (SII_DSTAT_DNE | SII_DSTAT_IBF);
                        if (cur == SCSI_MSGI && !sii_bus.req)
                            scsi_release(&sii_bus);
                    } else {
                        sii_dstat |= SII_DSTAT_MIS;
                    }
                }
                if (scsi_state(&sii_bus, tgt) == SCSI_DISC)
                    sii_cstat = (uint16)((sii_cstat & ~SII_CSTAT_CON) | SII_CSTAT_SCH);
                if ((sii_cstat & SII_CSTAT_CON) && ((sii_bus.phase & 7u) != cur))
                    sii_dstat |= SII_DSTAT_MIS;
                sii_dstat = (uint16)((sii_dstat & ~0x0007u) | (sii_bus.phase & 7u));
                sii_update_status_irq(FALSE);
            }
        }
        break;
    }
    default:
        break;
    }
}
