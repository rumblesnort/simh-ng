/* ip27_isp.c: Clean-room QLogic ISP1040B PCI UltraSCSI HBA (1077:1020)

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
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Sources Cited:
     [ISP1040]     QLogic ISP1040B PCI-to-UltraSCSI Controller Technical Manual
     [SPC-2]       SCSI Primary Commands - 2 (INQUIRY, LUN 0x7F, REQUEST SENSE)
     [SBC-3]       SCSI Block Commands - 3 (READ/WRITE/CAPACITY/SYNC CACHE 0x35)
     Architectural sibling blueprint: simh-alpha/alpha/alpha_isp1020.c (BSD-3-Clause)
*/

#include "ip27_defs.h"
#include "mips_storage.h"
#include "simh_zblk.h"
#include <stdlib.h>
#include <string.h>

#define ISP_MAX_TARGETS     16u
#define ISP_INITIATOR_ID    7u

/* ISP1040B register offsets (relative to BAR1 MMIO base, [ISP1040]) */
#define ISP_REG_FLASH_ADDR  0x00u
#define ISP_REG_FLASH_DATA  0x02u
#define ISP_REG_ICR         0x06u
#define ISP_REG_ISR         0x08u
#define ISP_REG_SEMA        0x0Au
#define ISP_REG_NV_RAM      0x0Cu
#define ISP_REG_CDMA_CFG    0x20u
#define ISP_REG_DDMA_CFG    0x40u
#define ISP_REG_MBOX0       0x70u
#define ISP_REG_MBOX7       0x7Eu
#define ISP_REG_HCCR        0xC0u

/* Mailbox commands ([ISP1040]) */
#define MBX_NOOP            0x0000u
#define MBX_LOAD_RAM        0x0001u
#define MBX_EXEC_FW         0x0002u
#define MBX_WRITE_RAM_WORD  0x0004u
#define MBX_READ_RAM_WORD   0x0005u
#define MBX_ABOUT_FW        0x0008u
#define MBX_INIT_REQ_Q      0x0010u
#define MBX_INIT_RSP_Q      0x0011u
#define MBX_EXEC_IOCB       0x0012u
#define MBX_STOP_FW         0x0014u
#define MBX_INIT_FW         0x0060u
#define MBX_GET_FW_STATE    0x0069u

typedef struct {
    uint32 pci_cfg[64];
    uint16 icr;
    uint16 isr;
    uint16 sema;
    uint16 hccr;
    uint16 mbox[8];
    uint16 risc_ram[0x2000];
    uint32 req_addr;
    uint32 rsp_addr;
    uint16 req_len;
    uint16 rsp_len;
    uint16 req_in;
    uint16 req_out;
    uint16 rsp_in;
    uint16 rsp_out;
    uint8  sense[18];
    t_bool fw_running;
    uint32 pci_dev;
} IP27_ISP_CTX;

static IP27_ISP_CTX isp_ctx[2];
static uint8 isp_scratch[256u * 4096u]; /* 1 MB reusable chunk buffer (Perf #4) */

static UNIT isp0_units[ISP_MAX_TARGETS];
static UNIT isp1_units[ISP_MAX_TARGETS];

static UNIT *isp_unit_ptr(uint32 ctrl, uint32 tid)
{
    if (tid >= ISP_MAX_TARGETS || tid == ISP_INITIATOR_ID)
        return NULL;
    return (ctrl == 0u) ? &isp0_units[tid] : &isp1_units[tid];
}

static void isp_eval_irq(IP27_ISP_CTX *ctx)
{
    t_bool act = ((ctx->icr & 0x0002u) != 0u) && ((ctx->isr & 0x800Cu) != 0u);
    ip27_bridge_pci_irq(ctx->pci_dev, act);
}

static void isp_set_sense(IP27_ISP_CTX *ctx, uint8 key, uint8 asc)
{
    memset(ctx->sense, 0, sizeof(ctx->sense));
    ctx->sense[0] = 0x70u;
    ctx->sense[2] = key;
    ctx->sense[7] = 10u;
    ctx->sense[12] = asc;
}

static void isp_pad_ascii(uint8 *dst, const char *src, size_t len)
{
    size_t i = 0;
    if (src != NULL) {
        while (i < len && src[i] != '\0') {
            dst[i] = (uint8)src[i];
            i++;
        }
    }
    while (i < len)
        dst[i++] = ' ';
}

static void isp_push_rsp(IP27_ISP_CTX *ctx, uint32 handle, uint32 scsi_st,
                         uint32 comp_st, uint32 state, uint32 resid)
{
    uint8 rsp[64];
    uint32 pa;
    uint16 sflags;
    if (ctx->rsp_len == 0u)
        return;
    if (comp_st != 0x0001u)
        state |= 0x1100u;
    sflags = (comp_st == 0x0001u && state == 0x0100u) ? 0x0040u : 0u;
    memset(rsp, 0, sizeof(rsp));
    rsp[0] = 0x03u; /* TYPE_STATUS */
    rsp[1] = 0x01u;
    rsp[4] = (uint8)handle;         rsp[5] = (uint8)(handle >> 8);
    rsp[6] = (uint8)(handle >> 16); rsp[7] = (uint8)(handle >> 24);
    rsp[8] = (uint8)scsi_st;        rsp[9] = (uint8)(scsi_st >> 8);
    rsp[10] = (uint8)comp_st;       rsp[11] = (uint8)(comp_st >> 8);
    rsp[12] = (uint8)state;         rsp[13] = (uint8)(state >> 8);
    rsp[14] = (uint8)sflags;        rsp[15] = (uint8)(sflags >> 8);
    if (scsi_st == 0x02u) {
        rsp[13] |= 0x20u;
        rsp[18] = 18u;
        memcpy(rsp + 32, ctx->sense, 18u);
    }
    rsp[20] = (uint8)resid;         rsp[21] = (uint8)(resid >> 8);
    rsp[22] = (uint8)(resid >> 16); rsp[23] = (uint8)(resid >> 24);
    pa = ctx->rsp_addr + ((uint32)ctx->rsp_in * 64u);
    (void)ip27_bridge_dma_wr(pa, rsp, 64u);
    ctx->rsp_in = (uint16)((ctx->rsp_in + 1u) % ctx->rsp_len);
    ctx->mbox[5] = ctx->rsp_in;
    ctx->isr |= 0x800Cu;
    isp_eval_irq(ctx);
}

static uint32 isp_dma_xfer(IP27_ISP_CTX *ctx, const uint8 *iocb,
                           uint8 *buf, uint32 len, t_bool to_host)
{
    uint32 seg_cnt = (uint32)iocb[18] | ((uint32)iocb[19] << 8);
    uint32 pos = 0u, rem = len, seg_done = 0u;
    t_bool is_a64 = (iocb[0] == 0x09u);
    uint32 dsd_off = is_a64 ? 40u : 32u;
    uint32 dsd_sz = is_a64 ? 12u : 8u;
    uint8 cur[64];
    if (seg_cnt == 0u)
        seg_cnt = 1u;
    memcpy(cur, iocb, 64u);
    while (seg_done < seg_cnt && rem > 0u) {
        for (; seg_done < seg_cnt && (dsd_off + dsd_sz) <= 64u && rem > 0u;
             seg_done++, dsd_off += dsd_sz) {
            uint32 seg_addr = (uint32)cur[dsd_off] |
                              ((uint32)cur[dsd_off + 1u] << 8) |
                              ((uint32)cur[dsd_off + 2u] << 16) |
                              ((uint32)cur[dsd_off + 3u] << 24);
            uint32 lo_off = is_a64 ? 8u : 4u;
            uint32 s_len = (uint32)cur[dsd_off + lo_off] |
                           ((uint32)cur[dsd_off + lo_off + 1u] << 8) |
                           ((uint32)cur[dsd_off + lo_off + 2u] << 16) |
                           ((uint32)cur[dsd_off + lo_off + 3u] << 24);
            uint32 chunk;
            if (s_len == 0u)
                continue;
            chunk = (s_len > rem) ? rem : s_len;
            if (to_host)
                (void)ip27_bridge_dma_wr(seg_addr, buf + pos, chunk);
            else
                (void)ip27_bridge_dma_rd(seg_addr, buf + pos, chunk);
            pos += chunk;
            rem -= chunk;
        }
        if (seg_done < seg_cnt && rem > 0u && ctx->req_out != ctx->req_in && ctx->req_len > 0u) {
            uint32 cpa = ctx->req_addr + ((uint32)ctx->req_out * 64u);
            ctx->req_out = (uint16)((ctx->req_out + 1u) % ctx->req_len);
            if (!ip27_bridge_dma_rd(cpa, cur, 64u))
                break;
            is_a64 = (cur[0] == 0x0Au);
            dsd_off = is_a64 ? 4u : 8u;
            dsd_sz = is_a64 ? 12u : 8u;
        } else {
            break;
        }
    }
    return pos;
}

static void isp_exec_iocb(uint32 ctrl, uint32 pci_addr)
{
    IP27_ISP_CTX *ctx = &isp_ctx[ctrl];
    uint8 iocb[64];
    uint32 handle, tid, lun;
    const uint8 *cdb;
    UNIT *u;

    if (!ip27_bridge_dma_rd(pci_addr, iocb, 64u))
        return;
    if (iocb[0] != 0x01u && iocb[0] != 0x09u && iocb[0] != 0x11u)
        return;

    handle = (uint32)iocb[4] | ((uint32)iocb[5] << 8) |
             ((uint32)iocb[6] << 16) | ((uint32)iocb[7] << 24);
    lun = iocb[8];
    tid = iocb[9];
    cdb = &iocb[20];

    u = isp_unit_ptr(ctrl, tid);
    if (u == NULL || !(u->flags & UNIT_ATT)) {
        /* Selection timeout */
        isp_push_rsp(ctx, handle, 0u, 0x0001u, 0x0100u, 0u);
        return;
    }

    if (lun > 0u && cdb[0] != 0x12u) {
        isp_set_sense(ctx, 0x05u, 0x25u); /* ILLEGAL REQUEST: LUN not supported */
        isp_push_rsp(ctx, handle, 0x02u, 0x0000u, 0x0000u, 0u);
        return;
    }

    switch (cdb[0]) {
    case 0x00u: /* TEST UNIT READY */
        isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u, 0u);
        break;

    case 0x03u: { /* REQUEST SENSE */
        uint32 alen = cdb[4] ? cdb[4] : 18u;
        if (alen > 18u) alen = 18u;
        (void)isp_dma_xfer(ctx, iocb, ctx->sense, alen, TRUE);
        isp_set_sense(ctx, 0u, 0u);
        isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u, 0u);
        break;
    }

    case 0x12u: { /* INQUIRY ([SPC-2], [FB-030]) */
        uint8 inq[36];
        char vendor[16], product[24], rev[8], serial[24];
        t_bool is_zblk = FALSE;
        const MIPS_STORAGE_PRESET *p = mips_storage_get_unit_preset(u);
        uint32 alen = cdb[4] ? cdb[4] : 36u;
        if (alen > 36u) alen = 36u;
        memset(inq, 0, sizeof(inq));
        if (lun > 0u) {
            inq[0] = 0x7Fu; /* [SPC-2] Suppress ghost LUNs */
        } else {
            mips_storage_get_inquiry_info(u, vendor, sizeof(vendor),
                                          product, sizeof(product),
                                          rev, sizeof(rev),
                                          serial, sizeof(serial),
                                          &is_zblk);
            if (p != NULL && p->devtype == SCSI_CDROM) {
                inq[0] = 0x05u;
                inq[1] = 0x80u;
            } else {
                inq[0] = 0x00u;
            }
            inq[2] = 0x02u; /* SCSI-2 */
            inq[3] = 0x02u;
            inq[4] = 31u;
            inq[7] = 0x62u; /* Wide16 + Sync */
            isp_pad_ascii(inq + 8,  p ? p->vendor  : (vendor[0] ? vendor : "SEAGATE"), 8);
            isp_pad_ascii(inq + 16, p ? p->product : (product[0] ? product : "ST39102LC"), 16);
            isp_pad_ascii(inq + 32, p ? p->rev     : (rev[0] ? rev : "0004"), 4);
        }
        (void)isp_dma_xfer(ctx, iocb, inq, alen, TRUE);
        isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u, 0u);
        break;
    }

    case 0x25u: { /* READ CAPACITY (10) */
        const MIPS_STORAGE_PRESET *p = mips_storage_get_unit_preset(u);
        uint32 blk_sz = (p && p->block_size) ? p->block_size : 512u;
        uint64_t total_bytes = mips_storage_unit_bytes(u);
        uint64_t nblk = (blk_sz > 0u) ? (total_bytes / blk_sz) : 0ULL;
        uint32 last_lba = (nblk > 0ULL) ? (uint32)(nblk - 1ULL) : 0u;
        uint8 cap[8];
        cap[0] = (uint8)(last_lba >> 24);
        cap[1] = (uint8)(last_lba >> 16);
        cap[2] = (uint8)(last_lba >> 8);
        cap[3] = (uint8)last_lba;
        cap[4] = (uint8)(blk_sz >> 24);
        cap[5] = (uint8)(blk_sz >> 16);
        cap[6] = (uint8)(blk_sz >> 8);
        cap[7] = (uint8)blk_sz;
        (void)isp_dma_xfer(ctx, iocb, cap, 8u, TRUE);
        isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u, 0u);
        break;
    }

    case 0x08u: /* READ (6) */
    case 0x28u: { /* READ (10) */
        const MIPS_STORAGE_PRESET *p = mips_storage_get_unit_preset(u);
        uint32 blk_sz = (p && p->block_size) ? p->block_size : 512u;
        uint64_t lba;
        uint32 nblk, nbytes, total_got = 0u, rem;
        uint64_t offset;
        uint32 max_chunk = (uint32)sizeof(isp_scratch);
        t_bool io_err = FALSE;
        if (cdb[0] == 0x08u) {
            lba = ((uint64_t)(cdb[1] & 0x1Fu) << 16) | ((uint64_t)cdb[2] << 8) | cdb[3];
            nblk = cdb[4] ? cdb[4] : 256u;
        } else {
            lba = ((uint64_t)cdb[2] << 24) | ((uint64_t)cdb[3] << 16) |
                  ((uint64_t)cdb[4] << 8) | cdb[5];
            nblk = ((uint32)cdb[7] << 8) | cdb[8];
        }
        if (nblk == 0u) {
            isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u, 0u);
            break;
        }
        nbytes = nblk * blk_sz;
        offset = lba * blk_sz;
        rem = nbytes;
        /* P1-5: Handle arbitrary transfer sizes cleanly in chunks (zero truncation). */
        if (rem <= max_chunk) {
            uint32 got = 0u;
            if (mips_storage_read_bytes(u, offset, isp_scratch, rem, &got) != SCPE_OK) {
                io_err = TRUE;
            } else {
                (void)isp_dma_xfer(ctx, iocb, isp_scratch, got, TRUE);
                total_got = got;
            }
        } else {
            uint8 *big = (uint8 *)calloc(1, rem);
            if (big == NULL) {
                isp_set_sense(ctx, 0x04u, 0x00u);
                isp_push_rsp(ctx, handle, 0x02u, 0x0000u, 0x0000u, nbytes);
                break;
            }
            if (mips_storage_read_bytes(u, offset, big, rem, &total_got) != SCPE_OK) {
                io_err = TRUE;
            } else {
                (void)isp_dma_xfer(ctx, iocb, big, total_got, TRUE);
            }
            free(big);
        }
        if (io_err) {
            isp_set_sense(ctx, 0x03u, 0x11u);
            isp_push_rsp(ctx, handle, 0x02u, 0x0000u, 0x0000u, nbytes);
            break;
        }
        isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u,
                     (nbytes > total_got) ? (nbytes - total_got) : 0u);
        break;
    }

    case 0x0Au: /* WRITE (6) */
    case 0x2Au: { /* WRITE (10) */
        const MIPS_STORAGE_PRESET *p = mips_storage_get_unit_preset(u);
        uint32 blk_sz = (p && p->block_size) ? p->block_size : 512u;
        uint64_t lba;
        uint32 nblk, nbytes, put = 0u;
        uint8 *buf;
        t_bool is_heap = FALSE;
        if (cdb[0] == 0x0Au) {
            lba = ((uint64_t)(cdb[1] & 0x1Fu) << 16) | ((uint64_t)cdb[2] << 8) | cdb[3];
            nblk = cdb[4] ? cdb[4] : 256u;
        } else {
            lba = ((uint64_t)cdb[2] << 24) | ((uint64_t)cdb[3] << 16) |
                  ((uint64_t)cdb[4] << 8) | cdb[5];
            nblk = ((uint32)cdb[7] << 8) | cdb[8];
        }
        if (nblk == 0u) {
            isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u, 0u);
            break;
        }
        nbytes = nblk * blk_sz;
        if (nbytes <= (uint32)sizeof(isp_scratch)) {
            buf = isp_scratch;
        } else {
            buf = (uint8 *)calloc(1, nbytes);
            if (buf == NULL) {
                isp_set_sense(ctx, 0x04u, 0x00u);
                isp_push_rsp(ctx, handle, 0x02u, 0x0000u, 0x0000u, nbytes);
                break;
            }
            is_heap = TRUE;
        }
        (void)isp_dma_xfer(ctx, iocb, buf, nbytes, FALSE);
        if (mips_storage_write_bytes(u, lba * blk_sz, buf, nbytes, &put) != SCPE_OK) {
            if (is_heap) free(buf);
            isp_set_sense(ctx, 0x07u, 0x27u); /* DATA PROTECT */
            isp_push_rsp(ctx, handle, 0x02u, 0x0000u, 0x0000u, nbytes);
            break;
        }
        if (is_heap) free(buf);
        isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u,
                     (nbytes > put) ? (nbytes - put) : 0u);
        break;
    }

    case 0x35u: /* SYNCHRONIZE CACHE (10) ([SBC-3] §5.21) */
        mips_storage_flush(u);
        isp_push_rsp(ctx, handle, 0x00u, 0x0000u, 0x0F00u, 0u);
        break;

    default:
        isp_set_sense(ctx, 0x05u, 0x20u); /* ILLEGAL REQUEST */
        isp_push_rsp(ctx, handle, 0x02u, 0x0000u, 0x0000u, 0u);
        break;
    }
}

static void isp_exec_mbox(uint32 ctrl)
{
    IP27_ISP_CTX *ctx = &isp_ctx[ctrl];
    uint16 cmd = ctx->mbox[0];
    switch (cmd) {
    case MBX_NOOP:
        ctx->mbox[0] = 0x4000u;
        break;
    case MBX_WRITE_RAM_WORD:
        if (ctx->mbox[2] < 0x2000u)
            ctx->risc_ram[ctx->mbox[2]] = ctx->mbox[1];
        ctx->mbox[0] = 0x4000u;
        break;
    case MBX_READ_RAM_WORD:
        ctx->mbox[1] = (ctx->mbox[2] < 0x2000u) ? ctx->risc_ram[ctx->mbox[2]] : 0u;
        ctx->mbox[0] = 0x4000u;
        break;
    case MBX_ABOUT_FW:
        ctx->mbox[0] = 0x4000u;
        ctx->mbox[1] = 0x0007u; /* major */
        ctx->mbox[2] = 0x0006u; /* minor */
        ctx->mbox[3] = 0x0005u; /* subminor */
        break;
    case MBX_INIT_REQ_Q:
        ctx->req_len = ctx->mbox[1];
        ctx->req_addr = ((uint32)ctx->mbox[2] << 16) | ctx->mbox[3];
        ctx->req_in = ctx->req_out = 0u;
        ctx->mbox[0] = 0x4000u;
        break;
    case MBX_INIT_RSP_Q:
        ctx->rsp_len = ctx->mbox[1];
        ctx->rsp_addr = ((uint32)ctx->mbox[2] << 16) | ctx->mbox[3];
        ctx->rsp_in = ctx->rsp_out = 0u;
        ctx->mbox[0] = 0x4000u;
        break;
    case MBX_EXEC_IOCB: {
        uint32 pa = ((uint32)ctx->mbox[2] << 16) | ctx->mbox[3];
        ctx->mbox[0] = 0x4000u;
        isp_exec_iocb(ctrl, pa);
        break;
    }
    case MBX_INIT_FW: {
        uint32 icb_pa = ((uint32)ctx->mbox[2] << 16) | ctx->mbox[3];
        uint8 icb[64];
        if (ip27_bridge_dma_rd(icb_pa, icb, 64u)) {
            ctx->req_len = (uint16)(icb[4] | ((uint16)icb[5] << 8));
            ctx->rsp_len = (uint16)(icb[6] | ((uint16)icb[7] << 8));
            ctx->req_addr = (uint32)icb[16] | ((uint32)icb[17] << 8) |
                            ((uint32)icb[18] << 16) | ((uint32)icb[19] << 24);
            ctx->rsp_addr = (uint32)icb[24] | ((uint32)icb[25] << 8) |
                            ((uint32)icb[26] << 16) | ((uint32)icb[27] << 24);
            ctx->req_in = ctx->req_out = 0u;
            ctx->rsp_in = ctx->rsp_out = 0u;
        }
        ctx->fw_running = TRUE;
        ctx->mbox[0] = 0x4000u;
        break;
    }
    case MBX_GET_FW_STATE:
        ctx->mbox[0] = 0x4000u;
        ctx->mbox[1] = ctx->fw_running ? 0x0003u : 0x0000u; /* FSTATE_READY */
        break;
    case MBX_STOP_FW:
        ctx->fw_running = FALSE;
        ctx->mbox[0] = 0x4000u;
        break;
    default:
        ctx->mbox[0] = 0x4000u;
        break;
    }
    ctx->sema |= 0x0001u;
    ctx->isr |= 0x8002u;
    isp_eval_irq(ctx);
}

void ip27_isp_reset_chip(uint32 ctrl)
{
    IP27_ISP_CTX *ctx;
    if (ctrl >= 2u)
        return;
    ctx = &isp_ctx[ctrl];
    /* P1-5: Soft chip reset preserves PCI config space (BARs, INTLINE, command). */
    ctx->icr = 0u;
    ctx->isr = 0u;
    ctx->sema = 0u;
    ctx->hccr = 0x0020u;
    memset(ctx->mbox, 0, sizeof(ctx->mbox));
    memset(ctx->risc_ram, 0, sizeof(ctx->risc_ram));
    ctx->req_addr = 0u;
    ctx->rsp_addr = 0u;
    ctx->req_len = 0u;
    ctx->rsp_len = 0u;
    ctx->req_in = ctx->req_out = 0u;
    ctx->rsp_in = ctx->rsp_out = 0u;
    memset(ctx->sense, 0, sizeof(ctx->sense));
    ctx->fw_running = FALSE;
    ctx->mbox[1] = 0x4953u; /* 'IS' */
    ctx->mbox[2] = 0x5020u; /* 'P ' */
    ctx->mbox[3] = 0x2020u;
    ctx->mbox[4] = 0x0001u;
    ctx->risc_ram[0x1003] = 0x0020u;
    isp_eval_irq(ctx);
}

void ip27_isp_reset(uint32 ctrl)
{
    IP27_ISP_CTX *ctx;
    if (ctrl >= 2u)
        return;
    ctx = &isp_ctx[ctrl];
    memset(ctx, 0, sizeof(*ctx));
    ctx->pci_dev = (ctrl == 0u) ? IP27_PCI_DEV_ISP0 : IP27_PCI_DEV_ISP1;
    /* PCI Config Space: QLogic ISP1040B (1077:1020), class 0x010000 (SCSI) */
    ctx->pci_cfg[0x00 / 4] = 0x10201077u;
    ctx->pci_cfg[0x04 / 4] = 0x02000007u;
    ctx->pci_cfg[0x08 / 4] = 0x01000005u;
    ctx->pci_cfg[0x10 / 4] = 0x00000001u; /* BAR0 I/O */
    ctx->pci_cfg[0x14 / 4] = (ctrl == 0u) ? IP27_ISP0_MMIO_OFF : IP27_ISP1_MMIO_OFF; /* BAR1 Mem */
    ctx->pci_cfg[0x3C / 4] = 0x00000100u | ctx->pci_dev;
    ip27_isp_reset_chip(ctrl);
}

uint32 ip27_isp_mmio_base(uint32 ctrl)
{
    if (ctrl >= 2u)
        return 0u;
    return isp_ctx[ctrl].pci_cfg[0x14 / 4] & ~0xFFFu;
}

uint32 ip27_isp_pci_cfg_read(uint32 ctrl, uint32 reg)
{
    if (ctrl >= 2u || reg >= sizeof(isp_ctx[0].pci_cfg))
        return 0u;
    return isp_ctx[ctrl].pci_cfg[reg >> 2];
}

void ip27_isp_pci_cfg_write(uint32 ctrl, uint32 reg, uint32 val)
{
    IP27_ISP_CTX *ctx;
    if (ctrl >= 2u)
        return;
    ctx = &isp_ctx[ctrl];
    if (reg == 0x10u) {
        ctx->pci_cfg[0x10 / 4] = (val == 0xFFFFFFFFu) ? 0xFFFFFF01u : (val | 1u);
        return;
    }
    if (reg == 0x14u) {
        ctx->pci_cfg[0x14 / 4] = (val == 0xFFFFFFFFu) ? 0xFFFFF000u : (val & ~0xFFFu);
        return;
    }
    if (reg == 0x04u) {
        ctx->pci_cfg[0x04 / 4] = (ctx->pci_cfg[0x04 / 4] & 0xFFFF0000u) | (val & 0x00000147u);
        return;
    }
    if (reg == 0x3Cu) {
        ctx->pci_cfg[0x3C / 4] = (ctx->pci_cfg[0x3C / 4] & 0xFFFFFF00u) | (val & 0xFFu);
    }
}

uint32 ip27_isp_read(uint32 ctrl, uint32 off, uint32 width)
{
    IP27_ISP_CTX *ctx;
    (void)width;
    if (ctrl >= 2u)
        return 0u;
    ctx = &isp_ctx[ctrl];
    off &= 0xFEu;
    if (off >= ISP_REG_MBOX0 && off <= ISP_REG_MBOX7)
        return (uint32)ctx->mbox[(off - ISP_REG_MBOX0) >> 1];
    switch (off) {
    case ISP_REG_ICR:  return (uint32)ctx->icr;
    case ISP_REG_ISR:  return (uint32)ctx->isr;
    case ISP_REG_SEMA: return (uint32)ctx->sema;
    case ISP_REG_HCCR: return (uint32)ctx->hccr;
    default:           return 0u;
    }
}

void ip27_isp_write(uint32 ctrl, uint32 off, uint32 width, uint32 val)
{
    IP27_ISP_CTX *ctx;
    uint16 v = (uint16)(val & 0xFFFFu);
    (void)width;
    if (ctrl >= 2u)
        return;
    ctx = &isp_ctx[ctrl];
    off &= 0xFEu;
    if (off == ISP_REG_MBOX0 + 8u) { /* MBOX4: req_in */
        ctx->mbox[4] = v;
        if (ctx->req_len > 0u) {
            ctx->req_in = (uint16)(v % ctx->req_len);
            while (ctx->req_out != ctx->req_in) {
                uint32 pa = ctx->req_addr + ((uint32)ctx->req_out * 64u);
                ctx->req_out = (uint16)((ctx->req_out + 1u) % ctx->req_len);
                isp_exec_iocb(ctrl, pa);
            }
        }
        return;
    }
    if (off == ISP_REG_MBOX0 + 10u) { /* MBOX5: rsp_out */
        ctx->mbox[5] = v;
        ctx->rsp_out = v;
        return;
    }
    if (off >= ISP_REG_MBOX0 && off <= ISP_REG_MBOX7) {
        ctx->mbox[(off - ISP_REG_MBOX0) >> 1] = v;
        return;
    }
    switch (off) {
    case ISP_REG_ICR:
        if (v & 0x0001u)
            ip27_isp_reset_chip(ctrl);
        else
            ctx->icr = v;
        isp_eval_irq(ctx);
        break;
    case ISP_REG_SEMA:
        ctx->sema = (uint16)(ctx->sema & ~v);
        break;
    case ISP_REG_HCCR: {
        uint16 cmd = (uint16)(v & 0xF000u);
        if (cmd == 0x1000u)      ip27_isp_reset_chip(ctrl);
        else if (cmd == 0x2000u) ctx->hccr |= 0x0020u;
        else if (cmd == 0x3000u) ctx->hccr &= ~0x0020u;
        else if (cmd == 0x5000u) isp_exec_mbox(ctrl);
        else if (cmd == 0x6000u) { ctx->hccr &= ~0x0080u; ctx->isr &= ~0x0004u; }
        else if (cmd == 0x7000u) { ctx->isr &= ~0x8002u; }
        isp_eval_irq(ctx);
        break;
    }
    default:
        break;
    }
}

/* Transparent raw / SIMH-ZBLK attach wrapper (zero DEV_DIS on child units) */
static t_stat isp_unit_attach(UNIT *uptr, CONST char *cptr)
{
    if (cptr == NULL || !cptr[0])
        return SCPE_ARG;
    if (simh_zblk_is_zblk_path(cptr))
        return mips_storage_attach(uptr, cptr);
    return attach_unit(uptr, cptr);
}

static t_stat isp_unit_detach(UNIT *uptr)
{
    if (mips_storage_unit_is_zblk(uptr))
        return mips_storage_detach(uptr);
    return detach_unit(uptr);
}

static t_stat isp0_reset(DEVICE *dptr) { (void)dptr; ip27_isp_reset(0u); return SCPE_OK; }
static t_stat isp1_reset(DEVICE *dptr) { (void)dptr; ip27_isp_reset(1u); return SCPE_OK; }

static MTAB isp_mod[] = {
    { MTAB_XTD | MTAB_VUN | MTAB_VALR, 0, "MODEL", "MODEL",
      &mips_storage_set_model, &mips_storage_show_model, NULL,
      "Set authentic SCSI identity preset (e.g. ip27_9g, ip27_cd, sgi_2g, sgi_4g)" },
    { 0 }
};

static const char *isp0_desc(DEVICE *dptr) { (void)dptr; return "QLogic ISP1040B PCI UltraSCSI Controller 0 (1077:1020)"; }
static const char *isp1_desc(DEVICE *dptr) { (void)dptr; return "QLogic ISP1040B PCI UltraSCSI Controller 1 (1077:1020)"; }

DEVICE isp0_dev = {
    "ISP0", isp0_units, NULL, isp_mod,
    ISP_MAX_TARGETS, 16, 32, 1, 16, 8,
    NULL, NULL, &isp0_reset,
    NULL, &isp_unit_attach, &isp_unit_detach, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &isp0_desc
};

DEVICE isp1_dev = {
    "ISP1", isp1_units, NULL, isp_mod,
    ISP_MAX_TARGETS, 16, 32, 1, 16, 8,
    NULL, NULL, &isp1_reset,
    NULL, &isp_unit_attach, &isp_unit_detach, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &isp1_desc
};

/* Initialize unit flags once */
__attribute__((constructor))
static void ip27_isp_init_units(void)
{
    uint32 i;
    for (i = 0; i < ISP_MAX_TARGETS; i++) {
        isp0_units[i].flags = UNIT_ATTABLE | UNIT_FIX | UNIT_BINK;
        isp1_units[i].flags = UNIT_ATTABLE | UNIT_FIX | UNIT_BINK;
    }
}
