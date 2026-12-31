/* ip22_wdsc.c: SGI IP22 WD33C93B SCSI-2 & HPC3 SCSI DMA Controller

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
     [WD33C93B]   Western Digital WD33C93B SCSI-2 Bus Interface Controller
                  Data Sheet (ASR/DATA indirect registers 0x00..0x1F)
     [SGI-HPC3]   Silicon Graphics, Inc., HPC3 Specification (SCSI0/1 DMA
                  CBP/NBDP/BC/CTRL descriptor chains)
     [NETBSD-SGI] NetBSD 11.1/sgimips (wdsc.c, wd33c93.c, hpcreg.h) - factual
                  register offsets and DMA descriptor bitmasks only; no code copied
*/

#include "ip22_defs.h"
#include "mips_async_io.h"
#include "mips_rzdev.h"

#define WDSC_NUM_BUSES      2
#define WDSC_MAX_XFER       (4u * 1024u * 1024u)
#define UNIT_V_DTYPE        (SCSI_V_UF + 0)
#define UNIT_M_DTYPE        0x1F
#define UNIT_DTYPE          (UNIT_M_DTYPE << UNIT_V_DTYPE)
#define GET_DTYPE(x)        (((x) >> UNIT_V_DTYPE) & UNIT_M_DTYPE)

/* WD33C93B indirect register indices ([WD33C93B]) */
#define WD_OWN_ID           0x00u
#define WD_CONTROL          0x01u
#define WD_TIMEOUT          0x02u
#define WD_CDB_1            0x03u
#define WD_TARGET_LUN       0x0Fu
#define WD_COMMAND_PHASE    0x10u
#define WD_SYNC_XFER        0x11u
#define WD_TC_MSB           0x12u
#define WD_TC_MID           0x13u
#define WD_TC_LSB           0x14u
#define WD_DEST_ID          0x15u
#define WD_SRC_ID           0x16u
#define WD_SCSI_STATUS      0x17u
#define WD_COMMAND          0x18u
#define WD_DATA             0x19u

/* WD33C93B Auxiliary Status Register (ASR) bits */
#define WD_ASR_INT          0x80u
#define WD_ASR_LCI          0x40u
#define WD_ASR_BSY          0x20u
#define WD_ASR_CIP          0x10u
#define WD_ASR_DBR          0x01u

/* WD33C93B commands */
#define WD_CMD_RESET        0x00u
#define WD_CMD_ABORT        0x01u
#define WD_CMD_NEGATE_ACK_ALT 0x03u
#define WD_CMD_NEGATE_ACK   0x04u
#define WD_CMD_SEL_ATN_NX   0x06u
#define WD_CMD_SEL_NO_ATN_NX 0x07u
#define WD_CMD_SEL_ATN      0x08u
#define WD_CMD_SEL_NO_ATN   0x09u
#define WD_CMD_XFER_INFO    0x20u

/* HPC3 DMA control bits ([SGI-HPC3], [NETBSD-SGI] hpcreg.h) */
#define HPC3_DMACTRL_IRQ    (1u << 0)
#define HPC3_DMACTRL_ENDIAN (1u << 1)
#define HPC3_DMACTRL_DIR    (1u << 2)   /* 1 = to memory, 0 = from memory */
#define HPC3_DMACTRL_FLUSH  (1u << 3)
#define HPC3_DMACTRL_ACTIVE (1u << 4)
#define HPC3_DMACTRL_RESET  (1u << 6)
#define HPC3_DMACTRL_ENABLE (HPC3_DMACTRL_ACTIVE | (1u << 7))

typedef struct {
    uint8 regs[32];
    uint8 reg_ptr;
    uint8 asr;
    uint32 cbp;
    uint32 nbdp;
    uint32 bc;
    uint32 ctrl;
    uint32 dmacfg;
    uint32 piocfg;
    uint32 buf_pos;
    uint32 buf_len;
    uint8 next_csr;
    uint8 pio_dir;
    uint8 pio_phase;
    uint8 dma_pending;
    uint8 dma_phase;
    uint32 dma_want;
    uint32 dma_tc;
} WDSC_CTRL;

static WDSC_CTRL wdsc[WDSC_NUM_BUSES];
static uint8 wdsc_xfer_buf[WDSC_MAX_XFER];
static SCSI_BUS wdsc_scsi_bus;
static uint32 wdsc_dbg_count = 0;
static uint32 wdsc_dma_dbg_count = 0;

static t_stat rz_reset(DEVICE *dptr);
static t_stat rz_attach(UNIT *uptr, CONST char *cptr);
static t_stat rz_detach(UNIT *uptr);
static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT rz_unit[] = {
    { UDATA(NULL, UNIT_FIX|UNIT_ATTABLE|UNIT_ROABLE|(RZ58_DTYPE << UNIT_V_DTYPE), 2698061) },
    { UDATA(NULL, UNIT_FIX|UNIT_ATTABLE|UNIT_ROABLE|(RZ58_DTYPE << UNIT_V_DTYPE), 2698061) },
    { UDATA(NULL, UNIT_FIX|UNIT_ATTABLE|UNIT_ROABLE|(RZ58_DTYPE << UNIT_V_DTYPE), 2698061) },
    { UDATA(NULL, UNIT_FIX|UNIT_ATTABLE|UNIT_ROABLE|(RZ58_DTYPE << UNIT_V_DTYPE), 2698061) },
    { UDATA(NULL, UNIT_FIX|UNIT_ATTABLE|UNIT_ROABLE|(RRD42_DTYPE << UNIT_V_DTYPE), 1160156) },
    { UDATA(NULL, UNIT_FIX|UNIT_ATTABLE|UNIT_ROABLE|(RZ58_DTYPE << UNIT_V_DTYPE), 2698061) },
    { UDATA(NULL, UNIT_FIX|UNIT_ATTABLE|UNIT_ROABLE|(RRD42_DTYPE << UNIT_V_DTYPE), 1160156) }
};

static const char *rz_description(DEVICE *dptr)
{
    (void)dptr;
    return "Western Digital WD33C93B SCSI-2 Bus Controller & HPC3 DMA (RZ0-RZ6)";
}

static MTAB rz_mod[] = {
    { SCSI_WLK, 0, NULL, "WRITEENABLED", &scsi_set_wlk, NULL, NULL, "Write enable disk" },
    { SCSI_WLK, SCSI_WLK, NULL, "LOCKED", &scsi_set_wlk, NULL, NULL, "Write lock disk" },
    { MTAB_XTD|MTAB_VUN, 0, "FORMAT", "FORMAT", &scsi_set_fmt, &scsi_show_fmt, NULL, "Set disk format" },
    { MTAB_XTD|MTAB_VUN|MTAB_VALR, 0, "MODEL", "MODEL", &mips_storage_set_model, &mips_storage_show_model, NULL, "Set FB-030 storage identity preset" },
    { MTAB_XTD|MTAB_VUN, RZ24_DTYPE,  NULL, "RZ24",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RZ58_DTYPE,  NULL, "RZ58",  &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, ST34371N_DTYPE, NULL, "ST34371N", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, ST19171N_DTYPE, NULL, "ST19171N", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD42_DTYPE, NULL, "RRD42", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, RRD42_DTYPE, NULL, "CDROM", &rz_set_type, NULL, NULL },
    { MTAB_XTD|MTAB_VUN, 0, "TYPE", NULL, NULL, &rz_show_type, NULL, "Display unit type" },
    { 0 }
};

static DEBTAB rz_deb[] = {
    { "SCSI", 0x01, "WD33C93B PIO and HPC3 DMA" },
    { NULL, 0 }
};

DEVICE rz_dev = {
    "RZ", rz_unit, NULL, rz_mod,
    7, 16, 32, 1, 16, 8,
    NULL, NULL, &rz_reset,
    NULL, &rz_attach, &rz_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_DISK | DEV_SECTORS, 0, rz_deb,
    NULL, NULL, NULL, NULL, NULL, &rz_description
};

static void wdsc_raise_irq(uint32 bus, uint8 scsi_status)
{
    wdsc[bus].regs[WD_SCSI_STATUS] = scsi_status;
    wdsc[bus].asr |= WD_ASR_INT;
    ip22_int_set_local0(bus == 0 ? INT2_L0_SCSI0 : INT2_L0_SCSI1);
}

static void wdsc_clear_irq(uint32 bus)
{
    wdsc[bus].asr &= ~WD_ASR_INT;
    ip22_int_clr_local0(bus == 0 ? INT2_L0_SCSI0 : INT2_L0_SCSI1);
}

static uint32 read_be32(t_uint64 pa)
{
    t_uint64 v = 0;
    mips_phys_read_debug(pa, 4, &v);
    return (uint32)v;
}

static void wdsc_hpc3_dma_xfer(uint32 bus, t_bool to_mem, const uint8 *src, uint8 *dst, uint32 total)
{
    WDSC_CTRL *w = &wdsc[bus];
    uint32 desc = w->nbdp;
    uint32 done = 0;
    uint32 guard = 0;

    while (done < total && desc != 0 && guard++ < 4096u) {
        uint32 cbp = read_be32(desc);
        uint32 bc_word = read_be32(desc + 4u);
        uint32 nbdp = read_be32(desc + 8u);
        uint32 orig_len = bc_word & 0x3FFFu;
        uint32 len = orig_len;
        uint32 i;

        if (orig_len == 0) {
            if (bc_word & 0x80000000u)
                break;
            orig_len = 0x4000u;
            len = 0x4000u;
        }
        if (len > total - done)
            len = total - done;

        if (wdsc_dma_dbg_count < 40u) {
            wdsc_dma_dbg_count++;
            sim_debug(0x01, &rz_dev, "WDSC DMA xfer desc=0x%08X cbp=0x%08X bc=0x%08X nbdp=0x%08X dir=%u total=%u\n",
                      desc, cbp, bc_word, nbdp, to_mem ? 1u : 0u, total);
        }

        if (to_mem) {
            uint8 *hp = ip22_dma_ram_ptr((t_uint64)cbp, len);
            if (hp != NULL) {
                memcpy(hp, src + done, len);
                mips_ifetch_invalidate_phys((t_uint64)cbp, len);
            } else {
                for (i = 0; i < len; i++)
                    mips_phys_write_debug((t_uint64)cbp + i, 1, src[done + i]);
                mips_ifetch_invalidate_phys((t_uint64)cbp, len);
            }
        } else {
            uint8 *hp = ip22_dma_ram_ptr((t_uint64)cbp, len);
            if (hp != NULL) {
                memcpy(dst + done, hp, len);
            } else {
                for (i = 0; i < len; i++) {
                    t_uint64 v = 0;
                    mips_phys_read_debug((t_uint64)cbp + i, 1, &v);
                    dst[done + i] = (uint8)v;
                }
            }
        }
        done += len;
        w->cbp = cbp + len;
        w->nbdp = nbdp;
        w->bc = (bc_word & ~0x3FFFu) | ((orig_len - len) & 0x3FFFu);
        if (bc_word & 0x80000000u) /* EOX */
            break;
        desc = nbdp;
    }
    if (done != total) {
        sim_debug(0x01, &rz_dev, "WDSC DMA SHORT done=%u total=%u last_desc=0x%08X\n", done, total, desc);
    }
    w->ctrl &= ~(HPC3_DMACTRL_ACTIVE | HPC3_DMACTRL_FLUSH | (1u << 7));
}

static void wdsc_set_tc(WDSC_CTRL *w, uint32 rem)
{
    w->regs[WD_TC_MSB] = (uint8)((rem >> 16) & 0xFFu);
    w->regs[WD_TC_MID] = (uint8)((rem >> 8) & 0xFFu);
    w->regs[WD_TC_LSB] = (uint8)(rem & 0xFFu);
}

static void wdsc_exec_select(uint32 bus)
{
    WDSC_CTRL *w = &wdsc[bus];
    uint32 target = w->regs[WD_DEST_ID] & 0x07u;
    uint32 lun = w->regs[WD_TARGET_LUN] & 0x07u;
    uint32 tc = ((uint32)w->regs[WD_TC_MSB] << 16) |
                ((uint32)w->regs[WD_TC_MID] << 8) |
                (uint32)w->regs[WD_TC_LSB];
    uint8 *cdb = &w->regs[WD_CDB_1];
    uint32 grp = (cdb[0] >> 5) & 7u;
    uint32 cdb_len = (grp == 0) ? 6u : ((grp == 1 || grp == 2) ? 10u : ((grp == 5) ? 12u : 6u));
    uint8 cmd_phase = w->regs[WD_COMMAND_PHASE];
    uint32 status = 0;
    uint32 xfer_len = 0;

    if (bus != 0 || target >= 7 || !(rz_unit[target].flags & UNIT_ATT)) {
        wdsc_raise_irq(bus, 0x42u); /* Selection timeout */
        return;
    }

    if (tc > WDSC_MAX_XFER)
        tc = WDSC_MAX_XFER;

    if (wdsc_scsi_bus.target >= 0 && cmd_phase >= 0x46u && cmd_phase < 0x60u) {
        goto status_phase;
    } else if (wdsc_scsi_bus.target >= 0 && cmd_phase >= 0x41u && cmd_phase <= 0x45u) {
        goto data_phase;
    }

    if (wdsc_scsi_bus.target >= 0)
        scsi_release(&wdsc_scsi_bus);

    if (!scsi_arbitrate(&wdsc_scsi_bus, 0) || !scsi_select(&wdsc_scsi_bus, target)) {
        wdsc_raise_irq(bus, 0x42u);
        return;
    }

    scsi_set_atn(&wdsc_scsi_bus);
    {
        uint8 id_msg = (uint8)(0x80u | lun);
        scsi_write(&wdsc_scsi_bus, &id_msg, 1);
    }
    scsi_release_atn(&wdsc_scsi_bus);

    mips_scsi_write_cmd(&wdsc_scsi_bus, cdb, cdb_len);

data_phase:
    if (wdsc_scsi_bus.phase == SCSI_DATI) {
        xfer_len = mips_storage_read_data(&wdsc_scsi_bus, wdsc_xfer_buf, tc);
        if ((w->ctrl & HPC3_DMACTRL_ENABLE) && xfer_len > 0)
            wdsc_hpc3_dma_xfer(bus, TRUE, wdsc_xfer_buf, NULL, xfer_len);
    } else if (wdsc_scsi_bus.phase == SCSI_DATO) {
        if ((w->ctrl & HPC3_DMACTRL_ENABLE) && tc > 0)
            wdsc_hpc3_dma_xfer(bus, FALSE, NULL, wdsc_xfer_buf, tc);
        xfer_len = mips_storage_write_data(&wdsc_scsi_bus, wdsc_xfer_buf, tc);
    }

    {
        uint32 rem = (tc > xfer_len) ? (tc - xfer_len) : 0u;
        wdsc_set_tc(w, rem);
        w->ctrl &= ~(HPC3_DMACTRL_ACTIVE | HPC3_DMACTRL_FLUSH | (1u << 7));
    }

    /* Multi-transfer pause: target still in data phase after tc bytes */
    if (wdsc_scsi_bus.phase == SCSI_DATO || wdsc_scsi_bus.phase == SCSI_DATI) {
        w->regs[WD_COMMAND_PHASE] = 0x46u;
        wdsc_raise_irq(bus, (uint8)(0x48u | (wdsc_scsi_bus.phase & 7u)));
        return;
    }

status_phase:
    if (wdsc_scsi_bus.phase == SCSI_STS) {
        uint8 st = 0;
        scsi_read(&wdsc_scsi_bus, &st, 1);
        status = st;
    }
    if (wdsc_scsi_bus.phase == SCSI_MSGI) {
        uint8 msg = 0;
        scsi_read(&wdsc_scsi_bus, &msg, 1);
    }
    scsi_release(&wdsc_scsi_bus);

    w->regs[WD_TARGET_LUN] = (uint8)status;
    w->regs[WD_COMMAND_PHASE] = 0x60u;
    w->ctrl &= ~(HPC3_DMACTRL_ACTIVE | HPC3_DMACTRL_FLUSH | (1u << 7));
    sim_debug(0x01, &rz_dev, "WDSC bus=%u sel target=%u cdb0=0x%02X tc=%u -> sts=0x%02X xfer=%u phase=%u\n",
              bus, target, cdb[0], tc, status, xfer_len, (uint32)wdsc_scsi_bus.phase);
    wdsc_raise_irq(bus, 0x16u); /* Select-and-transfer complete */
}

typedef struct {
    t_bool is_write;
    uint32 want;
    uint32 xfer_len;
} WDSC_AIO_CTX;

static void wdsc_aio_work(void *ctx)
{
    WDSC_AIO_CTX *a = (WDSC_AIO_CTX *)ctx;
    if (a->is_write)
        a->xfer_len = mips_storage_write_data(&wdsc_scsi_bus, wdsc_xfer_buf, a->want);
    else
        a->xfer_len = mips_storage_read_data(&wdsc_scsi_bus, wdsc_xfer_buf, a->want);
}

static void wdsc_complete_dma_xfer(uint32 bus)
{
    WDSC_CTRL *w = &wdsc[bus];
    uint32 want = w->dma_want;
    uint32 tc = w->dma_tc;
    uint32 xfer_len = 0;
    uint8 phase = w->dma_phase;

    w->dma_pending = 0u;
    if (phase == SCSI_DATI) {
        WDSC_AIO_CTX aio = { FALSE, want, 0u };
        wdsc_aio_work(&aio);
        xfer_len = aio.xfer_len;
        if (xfer_len > 0)
            wdsc_hpc3_dma_xfer(bus, TRUE, wdsc_xfer_buf, NULL, xfer_len);
    } else if (phase == SCSI_DATO) {
        WDSC_AIO_CTX aio = { TRUE, want, 0u };
        if (want > 0)
            wdsc_hpc3_dma_xfer(bus, FALSE, NULL, wdsc_xfer_buf, want);
        wdsc_aio_work(&aio);
        xfer_len = aio.xfer_len;
    }
    wdsc_set_tc(w, (tc > xfer_len) ? (tc - xfer_len) : 0u);
    w->ctrl &= ~(HPC3_DMACTRL_ACTIVE | HPC3_DMACTRL_FLUSH | (1u << 7));
    /* DMA buffer is committed and mips_ifetch_invalidate_phys() has already run */
    wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
}

static void wdsc_exec_xfer_info(uint32 bus, t_bool sbt)
{
    WDSC_CTRL *w = &wdsc[bus];
    uint32 tc = ((uint32)w->regs[WD_TC_MSB] << 16) |
                ((uint32)w->regs[WD_TC_MID] << 8) |
                (uint32)w->regs[WD_TC_LSB];
    uint32 want = sbt ? 1u : tc;
    uint32 xfer_len = 0;
    t_bool dma_mode = (!sbt) && (((w->ctrl & HPC3_DMACTRL_ENABLE) != 0u) ||
                                 ((w->regs[WD_CONTROL] & 0xE0u) != 0u));

    if (bus != 0 || wdsc_scsi_bus.target < 0) {
        wdsc_raise_irq(bus, 0x42u);
        return;
    }
    if (want > WDSC_MAX_XFER)
        want = WDSC_MAX_XFER;

    if (wdsc_scsi_bus.phase == SCSI_DATI) {
        if (sbt) {
            xfer_len = mips_storage_read_data(&wdsc_scsi_bus, wdsc_xfer_buf, 1u);
            if (xfer_len > 0)
                w->regs[WD_DATA] = wdsc_xfer_buf[0];
            w->asr |= WD_ASR_DBR;
            wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
        } else if (dma_mode) {
            w->dma_phase = SCSI_DATI;
            w->dma_want = want;
            w->dma_tc = tc;
            if (w->ctrl & HPC3_DMACTRL_ENABLE)
                wdsc_complete_dma_xfer(bus);
            else
                w->dma_pending = 1u;
        } else {
            xfer_len = (want > 0) ? mips_storage_read_data(&wdsc_scsi_bus, wdsc_xfer_buf, want) : 0u;
            if (xfer_len > 0) {
                w->buf_pos = 0u;
                w->buf_len = xfer_len;
                w->pio_dir = 1u;
                w->pio_phase = SCSI_DATI;
                w->regs[WD_DATA] = wdsc_xfer_buf[0];
                w->asr |= WD_ASR_DBR;
            } else {
                wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
            }
        }
    } else if (wdsc_scsi_bus.phase == SCSI_DATO && !sbt && dma_mode) {
        w->dma_phase = SCSI_DATO;
        w->dma_want = want;
        w->dma_tc = tc;
        if (w->ctrl & HPC3_DMACTRL_ENABLE)
            wdsc_complete_dma_xfer(bus);
        else
            w->dma_pending = 1u;
    } else if (wdsc_scsi_bus.phase == SCSI_DATO || wdsc_scsi_bus.phase == SCSI_CMD || wdsc_scsi_bus.phase == SCSI_MSGO) {
        uint32 n = sbt ? 1u : want;
        if (n > 0) {
            w->buf_pos = 0u;
            w->buf_len = n;
            w->pio_dir = 2u;
            w->pio_phase = (uint8)wdsc_scsi_bus.phase;
            w->asr |= WD_ASR_DBR;
        } else {
            wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
        }
    } else if (wdsc_scsi_bus.phase == SCSI_STS) {
        uint8 st = 0;
        scsi_read(&wdsc_scsi_bus, &st, 1);
        w->regs[WD_DATA] = st;
        w->regs[WD_TARGET_LUN] = st;
        w->asr |= WD_ASR_DBR;
        wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
    } else if (wdsc_scsi_bus.phase == SCSI_MSGI) {
        uint8 msg = 0;
        scsi_read(&wdsc_scsi_bus, &msg, 1);
        w->regs[WD_DATA] = msg;
        w->asr |= WD_ASR_DBR;
        wdsc_raise_irq(bus, 0x20u); /* ST_TRANPAUSE: paused with ACK asserted */
    } else {
        wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
    }
}

uint32 ip22_wdsc_pio_read(uint32 bus, uint32 off)
{
    WDSC_CTRL *w;
    if (bus >= WDSC_NUM_BUSES || (bus == 1 && !ip22_models[ip22_model_idx].dual_scsi))
        return 0;
    w = &wdsc[bus];
    if ((off & 0x04u) == 0u) {
        if (wdsc_dbg_count < 50u) {
            wdsc_dbg_count++;
            sim_debug(0x01, &rz_dev, "WDSC PIO R bus=%u ASR off=0x%04X -> 0x%02X\n", bus, off & 0xFFFFu, w->asr);
        }
        return w->asr;
    }
    {
        uint8 r = w->reg_ptr & 0x1Fu;
        uint8 v = w->regs[r];
        if (r == WD_SCSI_STATUS) {
            wdsc_clear_irq(bus);
            if (w->next_csr != 0u) {
                uint8 next = w->next_csr;
                w->next_csr = 0u;
                wdsc_raise_irq(bus, next);
            }
        } else if (r == WD_DATA) {
            if (w->pio_dir == 1u && w->buf_pos < w->buf_len) {
                uint32 rem = ((uint32)w->regs[WD_TC_MSB] << 16) |
                             ((uint32)w->regs[WD_TC_MID] << 8) |
                             (uint32)w->regs[WD_TC_LSB];
                v = wdsc_xfer_buf[w->buf_pos++];
                if (rem > 0u)
                    rem--;
                wdsc_set_tc(w, rem);
                if (w->buf_pos >= w->buf_len) {
                    w->pio_dir = 0u;
                    w->asr &= ~WD_ASR_DBR;
                    wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
                } else {
                    w->regs[WD_DATA] = wdsc_xfer_buf[w->buf_pos];
                }
            } else {
                w->asr &= ~WD_ASR_DBR;
            }
        }
        if (r != WD_DATA && r != WD_SCSI_STATUS)
            w->reg_ptr = (uint8)((r + 1u) & 0x1Fu);
        if (wdsc_dbg_count < 50u) {
            wdsc_dbg_count++;
            sim_debug(0x01, &rz_dev, "WDSC PIO R bus=%u reg=0x%02X -> 0x%02X\n", bus, r, v);
        }
        return v;
    }
}

void ip22_wdsc_pio_write(uint32 bus, uint32 off, uint32 val)
{
    WDSC_CTRL *w;
    if (bus >= WDSC_NUM_BUSES || (bus == 1 && !ip22_models[ip22_model_idx].dual_scsi))
        return;
    w = &wdsc[bus];
    if (wdsc_dbg_count < 50u) {
        wdsc_dbg_count++;
        sim_debug(0x01, &rz_dev, "WDSC PIO W bus=%u off=0x%04X val=0x%08X\n", bus, off & 0xFFFFu, val);
    }
    if ((off & 0x04u) == 0u) {
        w->reg_ptr = (uint8)(val & 0x1Fu);
    } else {
        uint8 r = w->reg_ptr & 0x1Fu;
        w->regs[r] = (uint8)(val & 0xFFu);
        if (r == WD_DATA) {
            if (w->pio_dir == 2u && w->buf_pos < w->buf_len) {
                uint32 rem = ((uint32)w->regs[WD_TC_MSB] << 16) |
                             ((uint32)w->regs[WD_TC_MID] << 8) |
                             (uint32)w->regs[WD_TC_LSB];
                wdsc_xfer_buf[w->buf_pos++] = (uint8)(val & 0xFFu);
                if (rem > 0u)
                    rem--;
                wdsc_set_tc(w, rem);
                if (w->buf_pos >= w->buf_len) {
                    w->pio_dir = 0u;
                    w->asr &= ~WD_ASR_DBR;
                    mips_scsi_write_cmd(&wdsc_scsi_bus, wdsc_xfer_buf, w->buf_len);
                    if (w->pio_phase == SCSI_MSGO)
                        scsi_release_atn(&wdsc_scsi_bus);
                    wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
                }
            } else {
                w->asr &= ~WD_ASR_DBR;
            }
        } else if (r == WD_COMMAND) {
            uint8 cmd = (uint8)(val & 0xFFu);
            sim_debug(0x01, &rz_dev, "WDSC bus=%u cmd=0x%02X target=%u cdb0=0x%02X tc=%u ctrl=0x%02X\n",
                      bus, cmd, w->regs[WD_DEST_ID] & 7u, w->regs[WD_CDB_1],
                      ((uint32)w->regs[WD_TC_MSB] << 16) | ((uint32)w->regs[WD_TC_MID] << 8) | w->regs[WD_TC_LSB],
                      w->ctrl);
            if (cmd == WD_CMD_RESET) {
                if (bus == 0 && wdsc_scsi_bus.target >= 0)
                    scsi_release(&wdsc_scsi_bus);
                w->next_csr = 0u;
                w->pio_dir = 0u;
                w->pio_phase = 0u;
                w->dma_pending = 0u;
                w->buf_pos = 0u;
                w->buf_len = 0u;
                w->asr &= ~WD_ASR_DBR;
                if (w->regs[WD_OWN_ID] & 0x08u) {
                    w->regs[WD_CDB_1] = 0x0Cu; /* WD33C93B microcode rev 12 */
                    wdsc_raise_irq(bus, 0x01u);
                } else {
                    wdsc_raise_irq(bus, 0x00u);
                }
            } else if (cmd == WD_CMD_SEL_ATN_NX || cmd == WD_CMD_SEL_NO_ATN_NX) {
                uint32 target = w->regs[WD_DEST_ID] & 0x07u;
                if (bus != 0 || target >= 7 || !(rz_unit[target].flags & UNIT_ATT)) {
                    wdsc_raise_irq(bus, 0x42u);
                } else {
                    if (wdsc_scsi_bus.target >= 0)
                        scsi_release(&wdsc_scsi_bus);
                    if (!scsi_arbitrate(&wdsc_scsi_bus, 0) || !scsi_select(&wdsc_scsi_bus, target)) {
                        wdsc_raise_irq(bus, 0x42u);
                    } else {
                        if (cmd == WD_CMD_SEL_ATN_NX)
                            scsi_set_atn(&wdsc_scsi_bus);
                        w->next_csr = (uint8)(0x88u | (wdsc_scsi_bus.phase & 7u));
                        wdsc_raise_irq(bus, 0x11u);
                    }
                }
            } else if (cmd == WD_CMD_SEL_ATN || cmd == WD_CMD_SEL_NO_ATN) {
                wdsc_exec_select(bus);
            } else if ((cmd & 0x7Fu) == WD_CMD_XFER_INFO) {
                wdsc_exec_xfer_info(bus, (cmd & 0x80u) != 0);
            } else if (cmd == WD_CMD_NEGATE_ACK || cmd == WD_CMD_NEGATE_ACK_ALT) {
                if (bus == 0 && wdsc_scsi_bus.target >= 0) {
                    if (!wdsc_scsi_bus.req) {
                        scsi_release(&wdsc_scsi_bus);
                        wdsc_raise_irq(bus, 0x85u); /* ST_DISCONNECT */
                    } else {
                        wdsc_raise_irq(bus, (uint8)(0x18u | (wdsc_scsi_bus.phase & 7u)));
                    }
                } else {
                    wdsc_raise_irq(bus, 0x85u);
                }
            } else if (cmd == WD_CMD_ABORT) {
                if (bus == 0 && wdsc_scsi_bus.target >= 0)
                    scsi_release(&wdsc_scsi_bus);
                w->next_csr = 0u;
                w->pio_dir = 0u;
                w->pio_phase = 0u;
                w->dma_pending = 0u;
                w->asr &= ~WD_ASR_DBR;
                wdsc_raise_irq(bus, 0x16u);
            } else {
                sim_debug(0x01, &rz_dev, "WDSC bus=%u unhandled cmd=0x%02X\n", bus, cmd);
            }
        }
        if (r != WD_DATA && r != WD_SCSI_STATUS)
            w->reg_ptr = (uint8)((r + 1u) & 0x1Fu);
    }
}

uint32 ip22_wdsc_dma_read(uint32 bus, uint32 off)
{
    WDSC_CTRL *w;
    uint32 v = 0;
    if (bus >= WDSC_NUM_BUSES)
        return 0;
    w = &wdsc[bus];
    switch (off & 0x1FFCu) {
    case 0x0000u: v = w->cbp; break;
    case 0x0004u: v = w->nbdp; break;
    case 0x1000u: v = w->bc; break;
    case 0x1004u: v = w->ctrl; break;
    case 0x100Cu:
    case 0x1014u: v = w->dmacfg; break;
    case 0x1010u: v = w->piocfg; break;
    default:      v = 0; break;
    }
    if (wdsc_dbg_count < 50u) {
        wdsc_dbg_count++;
        sim_debug(0x01, &rz_dev, "WDSC DMA R bus=%u off=0x%04X -> 0x%08X\n", bus, off & 0x1FFCu, v);
    }
    return v;
}

void ip22_wdsc_dma_write(uint32 bus, uint32 off, uint32 val)
{
    WDSC_CTRL *w;
    if (bus >= WDSC_NUM_BUSES)
        return;
    w = &wdsc[bus];
    if (wdsc_dbg_count < 50u) {
        wdsc_dbg_count++;
        sim_debug(0x01, &rz_dev, "WDSC PIO W bus=%u off=0x%04X val=0x%08X\n", bus, off & 0xFFFFu, val);
    }
    switch (off & 0x1FFCu) {
    case 0x0000u: w->cbp = val; break;
    case 0x0004u: w->nbdp = val; break;
    case 0x1000u: w->bc = val; break;
    case 0x1004u:
        w->ctrl = val;
        if (val & HPC3_DMACTRL_FLUSH)
            w->ctrl &= ~(HPC3_DMACTRL_ACTIVE | HPC3_DMACTRL_FLUSH | (1u << 7));
        if (val & HPC3_DMACTRL_RESET) {
            wdsc_dbg_count = 0;
            if (bus == 0)
                scsi_reset(&wdsc_scsi_bus);
            if (bus == 0 || ip22_models[ip22_model_idx].dual_scsi) {
                w->reg_ptr = 0;
                w->regs[WD_OWN_ID] = 0;
                w->buf_pos = 0;
                w->buf_len = 0;
                w->next_csr = 0;
                w->pio_dir = 0;
                w->pio_phase = 0;
                w->dma_pending = 0;
                w->asr = 0;
                wdsc_raise_irq(bus, 0x00u);
            }
            w->ctrl &= ~(HPC3_DMACTRL_ACTIVE | (1u << 7));
        }
        if (val & HPC3_DMACTRL_IRQ) {
            wdsc_clear_irq(bus);
            w->ctrl &= ~HPC3_DMACTRL_IRQ;
        }
        if (w->dma_pending && (w->ctrl & HPC3_DMACTRL_ENABLE))
            wdsc_complete_dma_xfer(bus);
        break;
    case 0x100Cu:
    case 0x1014u: w->dmacfg = val; break;
    case 0x1010u: w->piocfg = val; break;
    default: break;
    }
}

static t_stat rz_set_type(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)cptr; (void)desc;
    if (uptr->flags & UNIT_ATT)
        return SCPE_ALATT;
    uptr->flags = (uptr->flags & ~UNIT_DTYPE) | ((uint32)val << UNIT_V_DTYPE);
    uptr->capac = rzdev_tab[val].lbn;
    scsi_set_unit(&wdsc_scsi_bus, uptr, &rzdev_tab[val]);
    return SCPE_OK;
}

static t_stat rz_show_type(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)val; (void)desc;
    fprintf(st, "%s", rzdev_tab[GET_DTYPE(uptr->flags)].name);
    return SCPE_OK;
}

static t_stat rz_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    memset(wdsc, 0, sizeof(wdsc));
    wdsc_dbg_count = 0;
    wdsc_dma_dbg_count = 0;
    scsi_init(&wdsc_scsi_bus, WDSC_MAX_XFER);
    for (i = 0; i < 7; i++) {
        scsi_add_unit(&wdsc_scsi_bus, i, &rz_unit[i]);
        scsi_set_unit(&wdsc_scsi_bus, &rz_unit[i], &rzdev_tab[GET_DTYPE(rz_unit[i].flags)]);
    }
    scsi_reset(&wdsc_scsi_bus);
    return SCPE_OK;
}

static t_stat rz_attach(UNIT *uptr, CONST char *cptr)
{
    return mips_storage_attach(uptr, cptr);
}

static t_stat rz_detach(UNIT *uptr)
{
    return mips_storage_detach(uptr);
}
