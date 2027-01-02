/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * alpha_isp1020.c - Shared QLogic ISP1020 PCI-to-SCSI Controller Model
 *
 * Consolidates the duplicated ISP1020 implementations previously maintained
 * separately in alcor_io.c, miata_io.c, and clipper_io.c.
 *
 * Key guest-OS compatibility notes preserved here:
 * - Tru64 UNIX 5.1B (isp driver): reads RISC RAM word 0x1003 via mailbox 0x0005
 *   to size its DMA buffer; returning 0 triggers panic("contig_malloc: invalid size").
 * - OpenVMS Alpha DKDRIVER: requires MODE SENSE(6/10) page 0x01 + WP=0x80 for
 *   CD-ROMs/read-only media, MODE SELECT(6) 512/2048B sector-size switching, and
 *   CHECK CONDITION / Illegal Request (0x05/0x20) for unsupported opcodes.
 * - Digital UNIX V4.0E disklabel: requires MODE SENSE pages 0x03/0x04 + block desc.
 */

#include "alpha_isp1020.h"
#include <stdlib.h>
#include <string.h>

extern t_uint64 alpha_disk_size (UNIT *uptr);
extern void     alpha_disk_flush (UNIT *uptr);
extern t_stat   alpha_disk_read_bytes (UNIT *uptr, t_offset offset, uint8 *buf, uint32 len, uint32 *bytes_read);
extern t_stat   alpha_disk_write_bytes (UNIT *uptr, t_offset offset, const uint8 *buf, uint32 len, uint32 *bytes_written);
extern void     alpha_disk_get_preset (const UNIT *uptr, t_bool is_cd,
                                       const char **vendor_out,
                                       const char **product_out,
                                       const char **rev_out);
extern void     alpha_disk_preset_serial (const UNIT *uptr, t_bool is_cd, uint32 bus_id,
                                          uint32 unit_id, char out_serial[16]);

/* Active context pointer solely for legacy board SCSI hooks (tz/hsz) whose
   existing callback signatures take (iocb, buf, len, to_host) without userdata.
   Phase 1 SMP will guard controller access with a per-instance mutex. */
static ALPHA_ISP_CTX *isp_hook_ctx = NULL;

uint32 alpha_isp_bar0 (const ALPHA_ISP_CTX *ctx)
{
return ((uint32) ctx->cfg[0x10] | ((uint32) ctx->cfg[0x11] << 8)) & 0xFF00u;
}

uint32 alpha_isp_bar1 (const ALPHA_ISP_CTX *ctx)
{
return ((uint32) ctx->cfg[0x14] | ((uint32) ctx->cfg[0x15] << 8) |
        ((uint32) ctx->cfg[0x16] << 16) | ((uint32) ctx->cfg[0x17] << 24)) & ~0xFFFu;
}

static void isp_ensure_default_sram (ALPHA_ISP_CTX *ctx)
{
if (!ctx->fw_loaded && ctx->risc_ram[0x1003] == 0) {
    uint32 i;
    ctx->risc_ram[0x1003] = 0x0020u;
    for (i = 0x1005u; i < 0x1020u; i++)
        ctx->risc_ram[i] = 0x2020u;
    }
}

void alpha_isp_eval_irq (ALPHA_ISP_CTX *ctx)
{
t_bool act = ((ctx->icr & 0x0002u) != 0) && ((ctx->isr & 0x800Cu) != 0);
if (ctx->ops.set_pci_irq)
    ctx->ops.set_pci_irq (ctx->cfg[0x3C], ctx->default_irq, &ctx->asserted_irq, act);
if (act)
    alpha_smp_wake_all_idle ();
}

static void alpha_isp_reset_nodrain (ALPHA_ISP_CTX *ctx)
{
ctx->cfg0 = 0;
ctx->cfg1 = 0;
ctx->icr = 0;
ctx->isr = 0;
ctx->sema = 0;
ctx->hccr = 0x0020u;
memset (ctx->mbox, 0, sizeof (ctx->mbox));
ctx->mbox[1] = 0x4953u;
ctx->mbox[2] = 0x5020u;
ctx->mbox[3] = 0x2020u;
ctx->mbox[4] = 0x0001u;
memset (ctx->sxp_reg, 0, sizeof (ctx->sxp_reg));
ctx->req_addr = 0;
ctx->rsp_addr = 0;
ctx->req_len = 0;
ctx->rsp_len = 0;
ctx->req_in = ctx->req_out = 0;
ctx->rsp_in = ctx->rsp_out = 0;
ctx->fw_loaded = FALSE;
memset (ctx->sense, 0, sizeof (ctx->sense));
if (ctx->dka_blk_sz) {
    uint32 n = ctx->num_units ? ctx->num_units : ALPHA_ISP_MAX_TARGETS;
    memset (ctx->dka_blk_sz, 0, n * sizeof (uint32));
    }
/* Deassert any previously asserted PCI IRQ before resetting asserted_irq sentinel. */
alpha_isp_eval_irq (ctx);
ctx->asserted_irq = 64u;
}

void alpha_isp_reset (ALPHA_ISP_CTX *ctx)
{
alpha_aio_drain ();
alpha_isp_reset_nodrain (ctx);
}

static void isp_push_rsp (ALPHA_ISP_CTX *ctx, uint32 handle, uint32 scsi_st,
                          uint32 comp_st, uint32 state, uint32 resid)
{
uint8 rsp[64];
uint32 pa;
uint16 status_flags;
if (ctx->rsp_len == 0) return;
if (comp_st == 0u && scsi_st == 0u && resid != 0u) comp_st = 0x0015u;
if (comp_st != 0x0001u) state |= 0x1100u;
status_flags = (comp_st == 0x0001u && state == 0x0100u) ? 0x0040u : 0u;
memset (rsp, 0, sizeof (rsp));
rsp[0] = 0x03u; rsp[1] = 0x01u;
rsp[4] = (uint8) handle; rsp[5] = (uint8) (handle >> 8);
rsp[6] = (uint8) (handle >> 16); rsp[7] = (uint8) (handle >> 24);
rsp[8] = (uint8) scsi_st; rsp[9] = (uint8) (scsi_st >> 8);
rsp[10] = (uint8) comp_st; rsp[11] = (uint8) (comp_st >> 8);
rsp[12] = (uint8) state; rsp[13] = (uint8) (state >> 8);
rsp[14] = (uint8) status_flags; rsp[15] = (uint8) (status_flags >> 8);
if (scsi_st == 0x02u) {
    rsp[13] |= 0x20u;
    rsp[18] = 18u;
    memcpy (rsp + 32, ctx->sense, 18u);
    }
rsp[20] = (uint8) resid; rsp[21] = (uint8) (resid >> 8);
rsp[22] = (uint8) (resid >> 16); rsp[23] = (uint8) (resid >> 24);
pa = ctx->rsp_addr + (ctx->rsp_in * 64u);
if (ctx->ops.dma_wr)
    ctx->ops.dma_wr (pa, rsp, 64u);
ctx->rsp_in = (uint16) ((ctx->rsp_in + 1u) % ctx->rsp_len);
ctx->mbox[5] = ctx->rsp_in;
ctx->isr |= 0x800Cu;
alpha_isp_eval_irq (ctx);
}

static uint32 isp_dma_xfer_ctx (ALPHA_ISP_CTX *ctx, const uint8 *iocb,
                                uint8 *buf, uint32 len, t_bool to_host)
{
uint32 seg_cnt = ((uint32) iocb[18]) | (((uint32) iocb[19]) << 8);
uint32 pos = 0, rem = len, seg_done = 0;
t_bool is_a64 = (iocb[0] == 0x09u);
uint32 dsd_off = is_a64 ? 40u : 32u;
uint32 dsd_sz = is_a64 ? 12u : 8u;
uint8 cur[64];
if (seg_cnt == 0u) seg_cnt = 1u;
memcpy (cur, iocb, 64u);
while (seg_done < seg_cnt && rem > 0u) {
    for (; seg_done < seg_cnt && (dsd_off + dsd_sz) <= 64u && rem > 0u; seg_done++, dsd_off += dsd_sz) {
        uint32 seg_addr = ((uint32) cur[dsd_off]) | (((uint32) cur[dsd_off + 1u]) << 8) |
                          (((uint32) cur[dsd_off + 2u]) << 16) | (((uint32) cur[dsd_off + 3u]) << 24);
        uint32 lo_off = is_a64 ? 8u : 4u;
        uint32 s_len = ((uint32) cur[dsd_off + lo_off]) | (((uint32) cur[dsd_off + lo_off + 1u]) << 8) |
                       (((uint32) cur[dsd_off + lo_off + 2u]) << 16) | (((uint32) cur[dsd_off + lo_off + 3u]) << 24);
        if (s_len == 0u) continue;
        {
            uint32 chunk = (s_len > rem) ? rem : s_len;
            if (to_host) {
                if (ctx->ops.dma_wr) ctx->ops.dma_wr (seg_addr, buf + pos, chunk);
                }
            else {
                if (ctx->ops.dma_rd) ctx->ops.dma_rd (seg_addr, buf + pos, chunk);
                }
            pos += chunk; rem -= chunk;
        }
        }
    if (seg_done < seg_cnt && rem > 0u && ctx->req_out != ctx->req_in && ctx->req_len > 0u) {
        uint32 cpa = ctx->req_addr + (ctx->req_out * 64u);
        ctx->req_out = (uint16) ((ctx->req_out + 1u) % ctx->req_len);
        if (!ctx->ops.dma_rd || !ctx->ops.dma_rd (cpa, cur, 64u)) break;
        is_a64 = (cur[0] == 0x0Au);
        dsd_off = is_a64 ? 4u : 8u;
        dsd_sz = is_a64 ? 12u : 8u;
        }
    else break;
    }
return pos;
}

static uint32 isp_hook_dma (const uint8 *iocb, uint8 *buf, uint32 len, t_bool to_host)
{
return isp_hook_ctx ? isp_dma_xfer_ctx (isp_hook_ctx, iocb, buf, len, to_host) : 0u;
}

static void isp_hook_status (uint32 handle, uint16 scsi_st, uint16 comp_st, uint16 state, uint32 resid)
{
if (isp_hook_ctx)
    isp_push_rsp (isp_hook_ctx, handle, scsi_st, comp_st, state, resid);
}

static void isp_set_sense (ALPHA_ISP_CTX *ctx, uint8 key, uint8 asc)
{
memset (ctx->sense, 0, sizeof (ctx->sense));
ctx->sense[0] = 0x70u;
ctx->sense[2] = key;
ctx->sense[7] = 10u;
ctx->sense[12] = asc;
}

static void isp_exec_iocb (ALPHA_ISP_CTX *ctx, uint32 pci_addr)
{
uint8 iocb[64];
uint32 handle, tid, lun;
const uint8 *cdb;
UNIT *u;
t_bool is_cd;
uint32 sec_sz, total_secs;
const char *serial = ctx->serial_tag ? ctx->serial_tag : "ALPHA000";

if (!ctx->ops.dma_rd || !ctx->ops.dma_rd (pci_addr, iocb, 64u)) return;
if (ctx->debug_dev && ctx->debug_flag) {
    sim_debug (ctx->debug_flag, ctx->debug_dev,
               "iocb pa=0x%08X type=0x%02X tgt=%u lun=%u cdb=%02X %02X %02X %02X %02X %02X hdl=0x%08X seg=%u\n",
               pci_addr, iocb[0], iocb[9], iocb[8],
               iocb[20], iocb[21], iocb[22], iocb[23], iocb[24], iocb[25],
               ((uint32) iocb[4]) | (((uint32) iocb[5]) << 8) |
               (((uint32) iocb[6]) << 16) | (((uint32) iocb[7]) << 24),
               ((uint32) iocb[18]) | (((uint32) iocb[19]) << 8));
    }
if (iocb[0] == 0x04u) return;
if (iocb[0] != 0x01u && iocb[0] != 0x09u && iocb[0] != 0x11u) return;
handle = ((uint32) iocb[4]) | (((uint32) iocb[5]) << 8) |
         (((uint32) iocb[6]) << 16) | (((uint32) iocb[7]) << 24);
lun = iocb[8]; tid = iocb[9]; cdb = &iocb[20];

if (ctx->ops.exec_ext_scsi) {
    ALPHA_ISP_CTX *prev = isp_hook_ctx;
    t_bool handled;
    isp_hook_ctx = ctx;
    handled = ctx->ops.exec_ext_scsi (iocb, handle, (uint8) tid, (uint8) lun, cdb,
                                        isp_hook_dma, isp_hook_status, ctx->sense);
    isp_hook_ctx = prev;
    if (handled) return;
    }

{
    uint32 nunits = ctx->num_units ? ctx->num_units : ALPHA_ISP_MAX_TARGETS;
    int uidx = (tid < ALPHA_ISP_MAX_TARGETS)
        ? (ctx->tid_to_unit ? (int) ctx->tid_to_unit[tid] : (int) tid)
        : -1;
    u = (uidx >= 0 && (uint32) uidx < nunits && ctx->dka_units) ? &ctx->dka_units[uidx] : NULL;
    if (!u || (u->flags & UNIT_DIS) || !(u->flags & UNIT_ATT) || (!u->fileref && !u->up7)) {
        isp_push_rsp (ctx, handle, 0, 0x0001u, 0x0100u, 0);
        return;
        }
    if (lun != 0u) {
        if (cdb[0] == 0x12u) {
            uint8 inq[36];
            uint32 alen = (cdb[4] < 36u) ? cdb[4] : 36u;
            memset (inq, 0, sizeof (inq));
            inq[0] = 0x7Fu;
            if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, inq, alen, TRUE);
            isp_push_rsp (ctx, handle, 0, 0, 0x0E00u, 0);
            }
        else {
            isp_set_sense (ctx, 0x05u, 0x25u);
            isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
            }
        return;
        }
    is_cd = (u->u3 != 0) || ((ctx->cd_tid_mask & (1u << tid)) != 0u);
    sec_sz = (is_cd && ctx->dka_blk_sz && ctx->dka_blk_sz[uidx] != 0u)
        ? ctx->dka_blk_sz[uidx]
        : (is_cd ? 2048u : 512u);
    total_secs = (uint32) (alpha_disk_size (u) / sec_sz);

switch (cdb[0]) {
    case 0x00u: case 0x1Eu: case 0x1Bu: case 0x2Fu:
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
    case 0x35u:                                         /* SYNCHRONIZE CACHE(10) */
    case 0x91u:                                         /* SYNCHRONIZE CACHE(16) */
        alpha_disk_flush (u);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
    case 0x03u: {
        uint32 alen = cdb[4] ? cdb[4] : 18u;
        if (alen > 32u) alen = 32u;
        if (ctx->sense[0] == 0u) { ctx->sense[0] = 0x70u; ctx->sense[7] = 10u; }
        isp_dma_xfer_ctx (ctx, iocb, ctx->sense, alen, TRUE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x12u: {
        if (cdb[1] & 1u) {                              /* EVPD */
            uint8 pg = cdb[2], vpd[64];
            uint32 alen = cdb[4];
            memset (vpd, 0, sizeof (vpd));
            if (pg == 0x00u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x00u; vpd[3] = 3u;
                vpd[4] = 0x00u; vpd[5] = 0x80u; vpd[6] = 0x83u;
                if (alen > 7u) alen = 7u;
                if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, vpd, alen, TRUE);
                isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
                }
            else if (pg == 0x80u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x80u; vpd[3] = 8u;
                memcpy (vpd + 4, serial, 8);
                if (alen > 12u) alen = 12u;
                if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, vpd, alen, TRUE);
                isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
                }
            else if (pg == 0x83u) {
                vpd[0] = is_cd ? 0x05u : 0x00u; vpd[1] = 0x83u; vpd[3] = 12u;
                vpd[4] = 0x02u; vpd[5] = 0x01u; vpd[7] = 8u;
                memcpy (vpd + 8, serial, 8);
                if (alen > 16u) alen = 16u;
                if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, vpd, alen, TRUE);
                isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
                }
            else {
                isp_set_sense (ctx, 0x05u, 0x24u);
                isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
                }
            break;
            }
        {
        uint8 inq[36];
        uint32 alen = cdb[4];
        const char *vend = "DEC     ";
        const char *prod = is_cd ? "RRD46           " : "RZ28            ";
        const char *rev  = "1.0 ";
        /* Preserve legacy RZ28/RRD46 rev 1.0 when MODEL is unset (u4 == 0) so
           existing Tru64 dsfmgr/LSM disk labels do not re-enumerate as clones. */
        if (u != NULL && u->u4 != 0)
            alpha_disk_get_preset (u, is_cd, &vend, &prod, &rev);
        memset (inq, 0, sizeof (inq));
        inq[0] = is_cd ? 0x05u : 0x00u;
        inq[1] = is_cd ? 0x80u : 0x00u;
        inq[2] = 0x02u; inq[3] = 0x02u; inq[4] = 31u;
        memcpy (inq + 8,  vend, 8);
        memcpy (inq + 16, prod, 16);
        memcpy (inq + 32, rev, 4);
        if (alen > 36u) alen = 36u;
        if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, inq, alen, TRUE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        }
        break;
        }
    case 0x25u: {
        uint8 cap[8];
        uint32 last = (total_secs > 0u) ? (total_secs - 1u) : 0u;
        cap[0] = (uint8) (last >> 24); cap[1] = (uint8) (last >> 16);
        cap[2] = (uint8) (last >> 8);  cap[3] = (uint8) last;
        cap[4] = (uint8) (sec_sz >> 24); cap[5] = (uint8) (sec_sz >> 16);
        cap[6] = (uint8) (sec_sz >> 8);  cap[7] = (uint8) sec_sz;
        isp_dma_xfer_ctx (ctx, iocb, cap, 8u, TRUE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x08u: case 0x28u: {
        static uint8 isp_xfer_buf[ALPHA_ISP_XFER_BUF_SZ];
        uint32 lba = (cdb[0] == 0x08u)
            ? ((((uint32) (cdb[1] & 0x1Fu)) << 16) | (((uint32) cdb[2]) << 8) | cdb[3])
            : ((((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5]);
        uint32 cnt = (cdb[0] == 0x08u) ? (cdb[4] ? cdb[4] : 256u) : ((((uint32) cdb[7]) << 8) | cdb[8]);
        t_uint64 bytes64 = (t_uint64) cnt * (t_uint64) sec_sz;
        uint32 bytes = (uint32) bytes64;
        uint8 *heap_buf = NULL, *buf = NULL;
        if (bytes64 > 0x04000000ULL) {
            isp_set_sense (ctx, 0x05u, 0x24u);
            isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (bytes > sizeof (isp_xfer_buf)) {
            heap_buf = (uint8 *) malloc (bytes);
            if (heap_buf == NULL) {
                isp_set_sense (ctx, 0x04u, 0x44u);
                isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
                break;
                }
            buf = heap_buf;
            }
        else if (bytes > 0u) {
            buf = isp_xfer_buf;
            }
        if (buf) {
            uint32 rd = 0;
            alpha_disk_read_bytes (u, (t_offset) (((t_uint64) lba) * sec_sz), buf, bytes, &rd);
            if (rd < bytes) memset (buf + rd, 0, bytes - rd);
            isp_dma_xfer_ctx (ctx, iocb, buf, bytes, TRUE);
            free (heap_buf);
            }
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x0Au: case 0x2Au: case 0x2Eu: {
        static uint8 isp_wr_buf[ALPHA_ISP_XFER_BUF_SZ];
        uint32 lba, cnt, bytes;
        uint8 *heap_buf, *buf;
        if (u->flags & UNIT_RO) {
            isp_set_sense (ctx, 0x07u, 0x27u);
            isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        lba = (cdb[0] == 0x0Au)
            ? ((((uint32) (cdb[1] & 0x1Fu)) << 16) | (((uint32) cdb[2]) << 8) | cdb[3])
            : ((((uint32) cdb[2]) << 24) | (((uint32) cdb[3]) << 16) | (((uint32) cdb[4]) << 8) | cdb[5]);
        cnt = (cdb[0] == 0x0Au) ? (cdb[4] ? cdb[4] : 256u) : ((((uint32) cdb[7]) << 8) | cdb[8]);
        {
            t_uint64 bytes64 = (t_uint64) cnt * (t_uint64) sec_sz;
            if (bytes64 > 0x04000000ULL) {
                isp_set_sense (ctx, 0x05u, 0x24u);
                isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
                break;
                }
            bytes = (uint32) bytes64;
        }
        heap_buf = NULL;
        buf = NULL;
        if (bytes > sizeof (isp_wr_buf)) {
            heap_buf = (uint8 *) malloc (bytes);
            if (heap_buf == NULL) {
                isp_set_sense (ctx, 0x04u, 0x44u);
                isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
                break;
                }
            buf = heap_buf;
            }
        else if (bytes > 0u) {
            buf = isp_wr_buf;
            }
        if (buf) {
            uint32 wr = 0;
            isp_dma_xfer_ctx (ctx, iocb, buf, bytes, FALSE);
            alpha_disk_write_bytes (u, (t_offset) (((t_uint64) lba) * sec_sz), buf, bytes, &wr);
            free (heap_buf);
            }
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x1Au: case 0x5Au: {                           /* MODE SENSE(6/10) */
        t_bool m10 = (cdb[0] == 0x5Au);
        uint32 pc = (cdb[2] >> 6) & 3u;
        uint32 page = cdb[2] & 0x3Fu;
        uint32 dbd = cdb[1] & 0x08u;
        uint32 alen = m10 ? ((((uint32) cdb[7]) << 8) | cdb[8]) : cdb[4];
        uint32 pos = m10 ? 8u : 4u;
        uint32 xfer;
        uint8 ms[256];
        t_bool valid_page = is_cd
            ? (page == 0x00u || page == 0x01u || page == 0x2Au || page == 0x3Fu)
            : (page == 0x00u || page == 0x01u || page == 0x02u || page == 0x03u ||
               page == 0x04u || page == 0x08u || page == 0x0Au || page == 0x3Fu);
        if (!valid_page) {
            isp_set_sense (ctx, 0x05u, 0x24u);
            isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        memset (ms, 0, sizeof (ms));
        if (m10) {
            ms[3] = (is_cd || (u->flags & UNIT_RO)) ? 0x80u : 0x00u;
            ms[7] = dbd ? 0u : 8u;
            }
        else {
            ms[2] = (is_cd || (u->flags & UNIT_RO)) ? 0x80u : 0x00u;
            ms[3] = dbd ? 0u : 8u;
            }
        if (!dbd) {
            uint32 nblks_bd = (total_secs > 0xFFFFFFu) ? 0xFFFFFFu : total_secs;
            ms[pos + 1u] = (uint8) (nblks_bd >> 16);
            ms[pos + 2u] = (uint8) (nblks_bd >> 8);
            ms[pos + 3u] = (uint8) nblks_bd;
            ms[pos + 5u] = (uint8) (sec_sz >> 16);
            ms[pos + 6u] = (uint8) (sec_sz >> 8);
            ms[pos + 7u] = (uint8) sec_sz;
            pos += 8u;
            }
        if (page == 0x01u || page == 0x3Fu) {           /* Read-Write Error Recovery */
            ms[pos + 0u] = 0x01u; ms[pos + 1u] = 0x0Au;
            if (pc != 1u) { ms[pos + 3u] = 0x03u; ms[pos + 8u] = 0x03u; }
            pos += 12u;
            }
        if (!is_cd && (page == 0x02u || page == 0x3Fu)) { /* Disconnect-Reconnect */
            ms[pos + 0u] = 0x02u; ms[pos + 1u] = 0x0Eu;
            pos += 16u;
            }
        if (!is_cd && (page == 0x03u || page == 0x3Fu)) { /* Format Device */
            uint32 spt = 64u;
            ms[pos + 0u] = 0x03u; ms[pos + 1u] = 0x16u;
            if (pc != 1u) {
                ms[pos + 10u] = (uint8) (spt >> 8); ms[pos + 11u] = (uint8) spt;
                ms[pos + 12u] = (uint8) (sec_sz >> 8); ms[pos + 13u] = (uint8) sec_sz;
                ms[pos + 15u] = 1u; ms[pos + 20u] = 0x40u;
                }
            pos += 24u;
            }
        if (!is_cd && (page == 0x04u || page == 0x3Fu)) { /* Rigid Disk Geometry */
            uint32 heads = 16u, spt = 64u;
            uint32 ncyl = total_secs / (heads * spt);
            if (ncyl == 0u) ncyl = 1u;
            ms[pos + 0u] = 0x04u; ms[pos + 1u] = 0x16u;
            if (pc != 1u) {
                ms[pos + 2u] = (uint8) (ncyl >> 16); ms[pos + 3u] = (uint8) (ncyl >> 8);
                ms[pos + 4u] = (uint8) ncyl; ms[pos + 5u] = (uint8) heads;
                ms[pos + 20u] = 0x15u; ms[pos + 21u] = 0x18u;
                }
            pos += 24u;
            }
        if (!is_cd && (page == 0x08u || page == 0x3Fu)) { /* Caching */
            ms[pos + 0u] = 0x08u; ms[pos + 1u] = 0x0Au;
            if (pc != 1u) ms[pos + 2u] = 0x04u;
            pos += 12u;
            }
        if (!is_cd && (page == 0x0Au || page == 0x3Fu)) { /* Control Mode */
            ms[pos + 0u] = 0x0Au; ms[pos + 1u] = 0x06u;
            pos += 8u;
            }
        if (m10) {
            ms[0] = (uint8) (((pos - 2u) >> 8) & 0xFFu);
            ms[1] = (uint8) ((pos - 2u) & 0xFFu);
            }
        else {
            ms[0] = (uint8) (pos - 1u);
            }
        xfer = (alen < pos) ? alen : pos;
        if (xfer > 0u) isp_dma_xfer_ctx (ctx, iocb, ms, xfer, TRUE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x15u: {                                       /* MODE SELECT(6) */
        uint32 alen = (cdb[4] < 64u) ? cdb[4] : 64u;
        uint8 msel[64];
        if (alen > 0u) {
            memset (msel, 0, sizeof (msel));
            isp_dma_xfer_ctx (ctx, iocb, msel, alen, FALSE);
            if (is_cd && ctx->dka_blk_sz && alen >= 12u && msel[3] >= 8u) {
                uint32 nsz = (((uint32) msel[9]) << 16) | (((uint32) msel[10]) << 8) | msel[11];
                if (nsz == 512u || nsz == 2048u)
                    ctx->dka_blk_sz[uidx] = nsz;
                }
            }
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x55u: {                                       /* MODE SELECT(10) */
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        uint8 msel[256];
        if (alen > 256u) alen = 256u;
        if (alen > 0u)
            isp_dma_xfer_ctx (ctx, iocb, msel, alen, FALSE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x43u: {                                       /* READ TOC */
        uint8 toc[12];
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (!is_cd) {
            isp_set_sense (ctx, 0x05u, 0x20u);
            isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        memset (toc, 0, sizeof (toc));
        toc[1] = 10u; toc[2] = 1u; toc[3] = 1u;
        toc[5] = 0x14u; toc[6] = 1u;
        if (alen > sizeof (toc)) alen = sizeof (toc);
        if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, toc, alen, TRUE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0x46u: {                                       /* GET CONFIGURATION */
        uint8 cfg[16];
        uint32 alen = (((uint32) cdb[7]) << 8) | cdb[8];
        if (!is_cd) {
            isp_set_sense (ctx, 0x05u, 0x20u);
            isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (alen > 16u) alen = 16u;
        memset (cfg, 0, sizeof (cfg));
        cfg[3] = 12u; cfg[7] = (tid == 3u) ? 0x10u : 0x08u;
        if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, cfg, alen, TRUE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    case 0xADu: {                                       /* READ DVD STRUCTURE */
        uint8 dvd[20];
        uint32 alen = (((uint32) cdb[8]) << 8) | cdb[9];
        if (!is_cd) {
            isp_set_sense (ctx, 0x05u, 0x20u);
            isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
            break;
            }
        if (alen > 20u) alen = 20u;
        memset (dvd, 0, sizeof (dvd));
        dvd[1] = 18u; dvd[4] = 0x01u;
        if (alen > 0u) isp_dma_xfer_ctx (ctx, iocb, dvd, alen, TRUE);
        isp_push_rsp (ctx, handle, 0, 0, 0x0F00u, 0);
        break;
        }
    default:
        isp_set_sense (ctx, 0x05u, 0x20u);
        isp_push_rsp (ctx, handle, 0x02u, 0, 0x0E00u, 0);
        break;
    }
}
}

uint16 alpha_isp_reg_rd16 (ALPHA_ISP_CTX *ctx, uint32 off)
{
off &= 0xFEu;
if (off >= 0x80u && off < 0xC0u) return ctx->sxp_reg[(off - 0x80u) >> 1];
switch (off) {
    case 0x00u: return 0x1077u;
    case 0x02u: return 0x1020u;
    case 0x04u: return ctx->cfg0;
    case 0x06u: return ctx->cfg1;
    case 0x08u: return ctx->icr;
    case 0x0Au: return ctx->isr;
    case 0x0Cu: return ctx->sema;
    case 0x0Eu: return 0u;
    case 0x70u: case 0x72u: case 0x74u: case 0x76u:
    case 0x78u: case 0x7Au: case 0x7Cu: case 0x7Eu:
        return ctx->mbox[(off - 0x70u) >> 1];
    case 0xC0u: return ctx->hccr;
    default: return 0u;
    }
}

static void isp_run_req_queue (ALPHA_ISP_CTX *ctx)
{
while (ctx->req_len > 0u && ctx->req_out != ctx->req_in) {
    uint32 pa = ctx->req_addr + (ctx->req_out * 64u);
    ctx->req_out = (uint16) ((ctx->req_out + 1u) % ctx->req_len);
    isp_exec_iocb (ctx, pa);
    }
ctx->mbox[4] = ctx->req_out;
}

static void isp_exec_mbox (ALPHA_ISP_CTX *ctx)
{
uint16 mcmd = ctx->mbox[0];
ctx->hccr |= 0x0080u;
if (ctx->debug_dev && ctx->debug_flag) {
    sim_debug (ctx->debug_flag, ctx->debug_dev,
               "mbox cmd=0x%04X [1]=0x%04X [2]=0x%04X [3]=0x%04X [4]=0x%04X [5]=0x%04X\n",
               mcmd, ctx->mbox[1], ctx->mbox[2], ctx->mbox[3], ctx->mbox[4], ctx->mbox[5]);
    }
switch (mcmd) {
    case 0x0001u: case 0x0009u: case 0x000Bu: {
        uint32 raddr = ctx->mbox[1];
        uint32 dma = (((uint32) ctx->mbox[2]) << 16) | ctx->mbox[3];
        uint32 wcnt = ctx->mbox[4], i;
        for (i = 0; i < wcnt; i++) {
            uint8 tmp[2];
            if (!ctx->ops.dma_rd || !ctx->ops.dma_rd (dma + (i * 2u), tmp, 2u)) break;
            ctx->risc_ram[(raddr + i) & 0xFFFFu] = ((uint16) tmp[0]) | (((uint16) tmp[1]) << 8);
            }
        if (wcnt > 0) ctx->fw_loaded = TRUE;
        ctx->mbox[0] = 0x4000u;
        break;
        }
    case 0x0002u:
        ctx->mbox[0] = 0x4000u; ctx->mbox[1] = 0x0000u;
        break;
    case 0x0003u: case 0x000Au: case 0x000Cu: {
        uint32 raddr = ctx->mbox[1];
        uint32 dma = (((uint32) ctx->mbox[2]) << 16) | ctx->mbox[3];
        uint32 wcnt = ctx->mbox[4], i;
        isp_ensure_default_sram (ctx);
        for (i = 0; i < wcnt; i++) {
            uint16 w = ctx->risc_ram[(raddr + i) & 0xFFFFu];
            uint8 tmp[2];
            tmp[0] = (uint8) (w & 0xFFu); tmp[1] = (uint8) ((w >> 8) & 0xFFu);
            if (!ctx->ops.dma_wr || !ctx->ops.dma_wr (dma + (i * 2u), tmp, 2u)) break;
            }
        ctx->mbox[0] = 0x4000u;
        break;
        }
    case 0x0004u:
        ctx->risc_ram[ctx->mbox[1]] = ctx->mbox[2];
        ctx->fw_loaded = TRUE;
        ctx->mbox[0] = 0x4000u;
        break;
    case 0x0005u:
        isp_ensure_default_sram (ctx);
        ctx->mbox[2] = ctx->risc_ram[ctx->mbox[1]];
        ctx->mbox[0] = 0x4000u;
        break;
    case 0x0007u:
        isp_ensure_default_sram (ctx);
        ctx->mbox[0] = 0x4000u; ctx->mbox[1] = 0x0000u; ctx->mbox[2] = 0x0000u;
        break;
    case 0x0008u:
        ctx->mbox[0] = 0x4000u;
        ctx->mbox[1] = 1u; ctx->mbox[2] = 0x35u; ctx->mbox[3] = 0u;
        ctx->mbox[4] = 0u; ctx->mbox[5] = 0x1020u;
        break;
    case 0x000Fu:
        ctx->mbox[0] = 0x4000u; ctx->mbox[1] = 2u;
        break;
    case 0x0010u: case 0x0052u:
        ctx->req_len = ctx->mbox[1];
        ctx->req_addr = ((uint32) ctx->mbox[2] << 16) | ctx->mbox[3];
        ctx->req_in = ctx->req_out = ctx->mbox[4];
        ctx->mbox[0] = 0x4000u;
        break;
    case 0x0011u: case 0x0053u:
        ctx->rsp_len = ctx->mbox[1];
        ctx->rsp_addr = ((uint32) ctx->mbox[2] << 16) | ctx->mbox[3];
        ctx->rsp_in = ctx->rsp_out = ctx->mbox[5];
        ctx->mbox[0] = 0x4000u;
        break;
    case 0x0012u: {
        uint32 iocb_pa = ((uint32) ctx->mbox[2] << 16) | ctx->mbox[3];
        isp_exec_iocb (ctx, iocb_pa);
        ctx->mbox[0] = 0x4000u;
        break;
        }
    case 0x0015u:
        ctx->mbox[0] = 0x4000u; ctx->mbox[1] = 1u; ctx->mbox[2] = 7u; ctx->mbox[3] = 1u;
        break;
    case 0x0020u:
        ctx->mbox[0] = 0x4000u; ctx->mbox[1] = 7u;
        break;
    case 0x0069u:
        ctx->mbox[0] = 0x4000u; ctx->mbox[1] = 3u;
        break;
    default:
        ctx->mbox[0] = 0x4000u;
        break;
    }
ctx->hccr &= ~0x0080u;
ctx->sema |= 0x0001u;
ctx->isr |= 0x800Cu;
alpha_isp_eval_irq (ctx);
}

static void isp_run_req_queue_async (void *arg)
{
ALPHA_ISP_CTX *ctx = (ALPHA_ISP_CTX *) arg;
pthread_mutex_lock (&alpha_io_lock);
isp_run_req_queue (ctx);
pthread_mutex_unlock (&alpha_io_lock);
}

void alpha_isp_reg_wr16 (ALPHA_ISP_CTX *ctx, uint32 off, uint16 val)
{
off &= 0xFEu;
if (off >= 0x80u && off < 0xC0u) { ctx->sxp_reg[(off - 0x80u) >> 1] = val; return; }
switch (off) {
    case 0x04u: ctx->cfg0 = val; break;
    case 0x06u: ctx->cfg1 = val; break;
    case 0x08u:
        if (val & 0x0001u) {
            /* Release alpha_io_lock across alpha_aio_drain() so the AIO worker
               cannot AB-BA deadlock waiting for alpha_io_lock. */
            if (alpha_ncpus > 1u) {
                pthread_mutex_unlock (&alpha_io_lock);
                alpha_aio_drain ();
                pthread_mutex_lock (&alpha_io_lock);
                }
            else {
                alpha_aio_drain ();
                }
            alpha_isp_reset_nodrain (ctx);
            }
        else {
            ctx->icr = val;
            alpha_isp_eval_irq (ctx);
            }
        break;
    case 0x0Au: ctx->isr &= ~val; alpha_isp_eval_irq (ctx); break;
    case 0x0Cu: ctx->sema = val & 1u; break;
    case 0x70u: ctx->mbox[0] = val; break;
    case 0x72u: ctx->mbox[1] = val; break;
    case 0x74u: ctx->mbox[2] = val; break;
    case 0x76u: ctx->mbox[3] = val; break;
    case 0x78u:
        if (ctx->req_len > 0u && val < ctx->req_len) {
            ctx->req_in = val;
            if (alpha_ncpus > 1u && alpha_aio_enab) {
                if (!alpha_aio_submit (isp_run_req_queue_async, ctx))
                    isp_run_req_queue (ctx);
                }
            else
                isp_run_req_queue (ctx);
            }
        else ctx->mbox[4] = val;
        break;
    case 0x7Au:
        if (ctx->rsp_len > 0u && val < ctx->rsp_len) {
            ctx->rsp_out = val;
            if (ctx->rsp_out == ctx->rsp_in) {
                ctx->isr &= ~0x800Cu;
                alpha_isp_eval_irq (ctx);
                }
            }
        else ctx->mbox[5] = val;
        break;
    case 0x7Cu: ctx->mbox[6] = val; break;
    case 0x7Eu: ctx->mbox[7] = val; break;
    case 0xC0u: {
        uint16 cmd = (val >> 12) & 0x0Fu;
        if (cmd == 0x1u) {
            ctx->hccr = 0x0028u; ctx->isr = 0; ctx->sema = 0;
            ctx->req_len = ctx->rsp_len = 0;
            ctx->req_in = ctx->req_out = ctx->rsp_in = ctx->rsp_out = 0;
            ctx->mbox[0] = 0x0004u;
            alpha_isp_eval_irq (ctx);
            }
        else if (cmd == 0x2u) ctx->hccr |= 0x0020u;
        else if (cmd == 0x3u) {
            t_bool was_reset = (ctx->hccr & 0x0008u) != 0;
            ctx->hccr &= ~0x0028u;
            if (was_reset) {
                ctx->sema = 0;
                ctx->mbox[0] = 0; ctx->mbox[1] = 0x4953u;
                ctx->mbox[2] = 0x5020u; ctx->mbox[3] = 0x2020u; ctx->mbox[4] = 0x0001u;
                }
            }
        else if (cmd == 0x7u) {
            ctx->isr &= ~0x800Cu;
            ctx->hccr &= ~0x0040u;
            alpha_isp_eval_irq (ctx);
            }
        else if (cmd == 0x5u)
            isp_exec_mbox (ctx);
        else if (cmd == 0x6u)
            ctx->hccr &= ~0x0080u;
        break;
        }
    default: break;
    }
}

uint32 alpha_isp_reg_rd (ALPHA_ISP_CTX *ctx, uint32 off, uint32 lnt)
{
if (lnt == L_LONG)
    return (uint32) alpha_isp_reg_rd16 (ctx, off) |
           ((uint32) alpha_isp_reg_rd16 (ctx, off + 2u) << 16);
{
    uint16 r = alpha_isp_reg_rd16 (ctx, off);
    return (lnt == L_BYTE) ? ((off & 1u) ? (uint32) (r >> 8) : (uint32) (r & 0xFFu)) : (uint32) r;
}
}

void alpha_isp_reg_wr (ALPHA_ISP_CTX *ctx, uint32 off, uint32 val, uint32 lnt)
{
if (lnt == L_LONG) {
    alpha_isp_reg_wr16 (ctx, off, (uint16) (val & 0xFFFFu));
    alpha_isp_reg_wr16 (ctx, off + 2u, (uint16) ((val >> 16) & 0xFFFFu));
    }
else if (lnt == L_BYTE) {
    uint16 cur = alpha_isp_reg_rd16 (ctx, off);
    uint16 v = (off & 1u)
        ? (uint16) ((cur & 0x00FFu) | ((val & 0xFFu) << 8))
        : (uint16) ((cur & 0xFF00u) | (val & 0xFFu));
    alpha_isp_reg_wr16 (ctx, off, v);
    }
else
    alpha_isp_reg_wr16 (ctx, off, (uint16) (val & 0xFFFFu));
}
