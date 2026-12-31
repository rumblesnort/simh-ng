/* ip22_sq.c: SGI IP22 SEEQ 8003 Ethernet & HPC3 Ethernet DMA Controller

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
     [SEEQ8003]   SEEQ Technology 8003 / 80C03 Ethernet Data Link Controller
                  Data Sheet (station MAC regs 0..5, RX/TX cmd & status)
     [SGI-HPC3]   Silicon Graphics, Inc., HPC3 Specification (Ethernet RX/TX
                  DMA CBP/NBDP/BC/CTRL descriptor rings)
     [NETBSD-SGI] NetBSD 11.1/sgimips (if_sq.c, seeq8003reg.h, hpcreg.h) -
                  factual register offsets and bitmasks only; no code copied
*/

#include "ip22_defs.h"
#include "../mips_sleep.h"
#include "../mips_nfsd.h"
#include "sim_ether.h"

#define SQ_DMA_ACTIVE       0x0200u
#define SQ_RESET_BIT        0x0001u
#define SQ_CLR_INT          0x0002u

/* HPC3 DMA descriptor bitmasks ([SGI-HPC3], [NETBSD-SGI] hpcreg.h) */
#define HPCDMA_EOX          0x80000000u
#define HPCDMA_EORP         0x40000000u
#define HPCDMA_XIE          0x20000000u
#define HPCDMA_XIU          0x01000000u
#define HPCDMA_ETXD         0x00008000u
#define HPCDMA_OWN          0x00004000u
#define HPCDMA_BCNT         0x00003FFFu

typedef struct {
    uint8 mac[6];
    uint8 rx_cmd;
    uint8 tx_cmd;
    uint8 rx_status;
    uint8 tx_status;
    uint32 rx_cbp;
    uint32 rx_nbdp;
    uint32 rx_bc;
    uint32 rx_ctrl;
    uint32 rx_gio;
    uint32 rx_dev;
    uint32 rx_dmacfg;
    uint32 rx_piocfg;
    uint32 tx_cbp;
    uint32 tx_nbdp;
    uint32 tx_bc;
    uint32 tx_ctrl;
    uint32 tx_gio;
    uint32 tx_dev;
    ETH_DEV eth;
    ETH_MAC eth_mac;
    t_bool attached;
    t_bool rx_irq;
    t_bool tx_irq;
    uint32 dbg_cnt;
    uint32 rx_dbg_cnt;
} SQ_STATE;

static SQ_STATE sq;

static t_stat sq_svc(UNIT *uptr);
static t_stat sq_reset(DEVICE *dptr);
static t_stat sq_attach(UNIT *uptr, CONST char *cptr);
static t_stat sq_detach(UNIT *uptr);

static UNIT sq_unit = { UDATA(&sq_svc, UNIT_ATTABLE|UNIT_DISABLE|UNIT_IDLE, 0), 10000 };
static uint32 sq_poll_us = MIPS_SLEEP_NIC_MIN_US;

static void sq_kick_poll(void)
{
    sq_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if (sq.attached && (sq.rx_ctrl & SQ_DMA_ACTIVE)) {
        sim_cancel(&sq_unit);
        sim_activate_after(&sq_unit, MIPS_SLEEP_NIC_MIN_US);
    }
}

static const char *sq_description(DEVICE *dptr)
{
    (void)dptr;
    return "SEEQ 80C03 Ethernet Controller & HPC3 DMA (PA 0x1FBD4000, S/N SQ8003)";
}

static MTAB sq_mod[] = {
    { 0 }
};

static DEBTAB sq_deb[] = {
    { "SQ", 0x01, "SEEQ 8003 PIO & HPC3 Ethernet DMA" },
    { NULL, 0 }
};

DEVICE sq_dev = {
    "SQ", &sq_unit, NULL, sq_mod,
    1, 16, 32, 1, 16, 8,
    NULL, NULL, &sq_reset,
    NULL, &sq_attach, &sq_detach,
    NULL, DEV_NET | DEV_DEBUG, 0, sq_deb,
    NULL, NULL, NULL, NULL, NULL, &sq_description
};

static uint32 sq_read_be32(t_uint64 pa)
{
    t_uint64 v = 0;
    mips_phys_read_debug(pa, 4, &v);
    return (uint32)v;
}

static void sq_write_be32(t_uint64 pa, uint32 val)
{
    mips_phys_write_debug(pa, 4, val);
}

static void sq_update_irq(void)
{
    if (sq.rx_irq || sq.tx_irq)
        ip22_int_set_local0(INT2_L0_ENET);
    else
        ip22_int_clr_local0(INT2_L0_ENET);
}

static void sq_update_filter(void)
{
    if (sq.attached) {
        ETH_MAC macs[2];
        memcpy(macs[0], sq.mac, 6);
        memset(macs[1], 0xFF, 6);
        eth_filter(&sq.eth, 2, macs, TRUE, TRUE);
    }
}

static void sq_rx_callback(int status)
{
    (void)status;
}

static void sq_deliver_rx(const uint8 *data, uint32 rx_len)
{
    uint32 desc = sq.rx_nbdp;
    uint32 cbp, bc, nbdp, max_len, avail, copy_len, rem, new_bc, i;

    if (desc == 0 || !(sq.rx_ctrl & SQ_DMA_ACTIVE))
        return;

    cbp = sq_read_be32(desc);
    bc = sq_read_be32(desc + 4u);
    nbdp = sq_read_be32(desc + 8u);
    max_len = bc & 0x3FFFu;

    if (sq.rx_dbg_cnt < 30u) {
        sq.rx_dbg_cnt++;
        sim_debug(0x01, &sq_dev, "SQ RX arrived len=%u rx_ctrl=0x%08X rx_nbdp=0x%08X desc_cbp=0x%08X desc_bc=0x%08X\n",
                  rx_len, sq.rx_ctrl, sq.rx_nbdp, cbp, bc);
    }

    if (cbp == 0 || max_len < 64u)
        return;
    avail = max_len - 3u;
    copy_len = (rx_len < avail) ? rx_len : avail;
    if (copy_len < 60u && avail >= 60u)
        copy_len = 60u;
    rem = max_len - (copy_len + 3u);
    new_bc = (bc & ~(HPCDMA_OWN | HPCDMA_BCNT)) | HPCDMA_EORP | (rem & HPCDMA_BCNT);

    if (sq.rx_dbg_cnt < 30u) {
        sq.rx_dbg_cnt++;
        sim_debug(0x01, &sq_dev, "SQ RX deliver desc=0x%08X cbp=0x%08X bc=0x%08X->0x%08X nbdp=0x%08X len=%u\n",
                  desc, cbp, bc, new_bc, nbdp, rx_len);
    }

    {
        uint8 *hp = ip22_dma_ram_ptr((t_uint64)cbp, copy_len + 3u);
        if (hp != NULL) {
            uint32 raw_copy = (rx_len < copy_len) ? rx_len : copy_len;
            hp[0] = 0u;
            hp[1] = 0u;
            if (raw_copy > 0u)
                memcpy(hp + 2u, data, raw_copy);
            if (copy_len > raw_copy)
                memset(hp + 2u + raw_copy, 0, copy_len - raw_copy);
            hp[2u + copy_len] = 0x20u; /* SEEQ_RSTAT_GOOD */
            mips_ifetch_invalidate_phys((t_uint64)cbp, copy_len + 3u);
        } else {
            mips_phys_write_debug((t_uint64)cbp + 0u, 1, 0u);
            mips_phys_write_debug((t_uint64)cbp + 1u, 1, 0u);
            for (i = 0; i < copy_len; i++)
                mips_phys_write_debug((t_uint64)cbp + 2u + i, 1, (i < rx_len) ? data[i] : 0u);
            mips_phys_write_debug((t_uint64)cbp + 2u + copy_len, 1, 0x20u); /* SEEQ_RSTAT_GOOD */
            mips_ifetch_invalidate_phys((t_uint64)cbp, copy_len + 3u);
        }
    }
    sq_write_be32(desc + 4u, new_bc);
    sq.rx_cbp = cbp + copy_len + 3u;
    sq.rx_nbdp = nbdp;
    sq.rx_bc = new_bc;
    if (bc & 0x80000000u)
        sq.rx_ctrl &= ~SQ_DMA_ACTIVE;
    sq.rx_status = 0x20u;
    sq.rx_irq = TRUE;
    sq_update_irq();
}

static void sq_tx_flush(void)
{
    uint8 pkt[ETH_FRAME_SIZE];
    uint32 len = 0;
    uint32 desc = sq.tx_nbdp;
    uint32 guard = 0;

    if (!sq.attached || desc == 0)
        return;

    while (desc != 0 && guard++ < 64u) {
        uint32 cbp = sq_read_be32(desc);
        uint32 bc = sq_read_be32(desc + 4u);
        uint32 nbdp = sq_read_be32(desc + 8u);
        uint32 seg_len = bc & 0x3FFFu;
        uint32 i;

        if (sq.dbg_cnt < 300u) {
            sq.dbg_cnt++;
            sim_debug(0x01, &sq_dev, "SQ TX desc=0x%08X cbp=0x%08X bc=0x%08X nbdp=0x%08X\n",
                      desc, cbp, bc, nbdp);
        }

        if (len + seg_len <= sizeof(pkt)) {
            uint8 *hp = (seg_len > 0u) ? ip22_dma_ram_ptr((t_uint64)cbp, seg_len) : NULL;
            if (hp != NULL) {
                memcpy(pkt + len, hp, seg_len);
                len += seg_len;
            } else {
                for (i = 0; i < seg_len; i++) {
                    t_uint64 v = 0;
                    mips_phys_read_debug((t_uint64)cbp + i, 1, &v);
                    pkt[len++] = (uint8)v;
                }
            }
        }
        sq_write_be32(desc + 4u, (bc & ~HPCDMA_BCNT) | HPCDMA_ETXD);
        sq.tx_cbp = cbp + seg_len;
        sq.tx_nbdp = nbdp;
        sq.tx_bc = bc;

        if ((bc & (0x40000000u | 0x80000000u)) && len >= 14u) {
            ETH_PACK txp;
            t_stat r;
            t_bool nfsd_handled;
            memset(&txp, 0, sizeof(txp));
            if (len < 60u)
                len = 60u;
            if (len > sizeof(txp.msg))
                len = (uint32)sizeof(txp.msg);
            memcpy(txp.msg, pkt, len);
            txp.len = len;
            nfsd_handled = mips_nfsd_handle_tx(txp.msg, txp.len, sq_deliver_rx);
            if (!nfsd_handled)
                r = eth_write(&sq.eth, &txp, NULL);
            else
                r = SCPE_OK;
            if (sq.dbg_cnt < 300u) {
                sq.dbg_cnt++;
                sim_debug(0x01, &sq_dev,
                          "SQ TX %s len=%u r=%d dst=%02X:%02X:%02X:%02X:%02X:%02X src=%02X:%02X:%02X:%02X:%02X:%02X type=%02X%02X\n",
                          nfsd_handled ? "nfsd" : "eth_write",
                          len, (int)r,
                          pkt[0], pkt[1], pkt[2], pkt[3], pkt[4], pkt[5],
                          pkt[6], pkt[7], pkt[8], pkt[9], pkt[10], pkt[11],
                          pkt[12], pkt[13]);
            }
            if (!nfsd_handled &&
                (sq.rx_ctrl & SQ_DMA_ACTIVE) && sq.rx_nbdp != 0 &&
                (memcmp(pkt, sq.mac, 6) == 0 ||
                 (pkt[12] == 0x90u && pkt[13] == 0x00u) ||
                 ((sq.rx_cmd & 0x80u) != 0u &&
                  memcmp(pkt, "\xFF\xFF\xFF\xFF\xFF\xFF", 6) == 0 &&
                  memcmp(pkt + 6, sq.mac, 6) == 0 && len <= 64u) ||
                 ((sq.rx_cmd & 0xC0u) == 0xC0u && memcmp(pkt + 6, sq.mac, 6) == 0 && len <= 64u))) {
                sq_deliver_rx(pkt, len);
            }
            len = 0;
        }
        if (bc & 0x80000000u)
            break;
        desc = nbdp;
    }

    sq.tx_ctrl &= ~SQ_DMA_ACTIVE;
    sq.tx_status = 0x08u; /* SEEQ_TSTAT_OK */
    sq.tx_irq = TRUE;
    sq_update_irq();
    sq_kick_poll();
}

static t_stat sq_svc(UNIT *uptr)
{
    ETH_PACK rxp;
    uint32 budget = 16u;
    t_bool got_any = FALSE;
    if (!sq.attached)
        return SCPE_OK;
    if (mips_periph_sleep_enabled() && !(sq.rx_ctrl & SQ_DMA_ACTIVE))
        return SCPE_OK;
    while (budget-- > 0u && (sq.rx_ctrl & SQ_DMA_ACTIVE) && sq.rx_nbdp != 0) {
        if (eth_read(&sq.eth, &rxp, NULL) <= 0)
            break;
        sq_deliver_rx(rxp.msg, rxp.len);
        got_any = TRUE;
    }
    if (mips_periph_sleep_enabled()) {
        sq_poll_us = got_any ? MIPS_SLEEP_NIC_MIN_US : mips_sleep_nic_backoff(sq_poll_us);
        sim_activate_after(uptr, sq_poll_us);
    } else {
        sim_activate(uptr, uptr->wait);
    }
    return SCPE_OK;
}

uint32 ip22_sq_pio_read(uint32 off)
{
    uint32 reg = (off >> 2) & 0x07u;
    uint32 v = 0;
    if (reg < 6u) {
        v = sq.mac[reg];
    } else if (reg == 6u) {
        v = sq.rx_status;
        sq.rx_status |= 0x80u; /* OLD */
        sq.rx_irq = FALSE;
        sq_update_irq();
    } else if (reg == 7u) {
        v = sq.tx_status;
        sq.tx_status |= 0x80u; /* OLD */
        sq.tx_irq = FALSE;
        sq_update_irq();
    }
    if (sq.dbg_cnt < 300u) {
        sq.dbg_cnt++;
        sim_debug(0x01, &sq_dev, "SQ PIO R reg=%u -> 0x%02X\n", reg, v);
    }
    return v;
}

void ip22_sq_pio_write(uint32 off, uint32 val)
{
    uint32 reg = (off >> 2) & 0x07u;
    if (sq.dbg_cnt < 300u) {
        sq.dbg_cnt++;
        sim_debug(0x01, &sq_dev, "SQ PIO W reg=%u val=0x%02X\n", reg, val & 0xFFu);
    }
    if (reg < 6u) {
        sq.mac[reg] = (uint8)(val & 0xFFu);
        if (reg == 5u && sq.attached) {
            memcpy(sq.eth_mac, sq.mac, 6);
            sq_update_filter();
        }
    } else if (reg == 6u) {
        sq.rx_cmd = (uint8)(val & 0xFFu);
    } else if (reg == 7u) {
        sq.tx_cmd = (uint8)(val & 0xFFu);
    }
}

uint32 ip22_sq_dma_read(uint32 off)
{
    uint32 v = 0;
    switch (off & 0x3FFCu) {
    case 0x0000u: v = sq.rx_cbp; break;
    case 0x0004u: v = sq.rx_nbdp; break;
    case 0x1000u: v = sq.rx_bc; break;
    case 0x1004u:
        v = (sq.rx_ctrl & ~0xFFu) | sq.rx_status;
        sq.rx_status |= 0x80u;
        sq.rx_irq = FALSE;
        sq_update_irq();
        break;
    case 0x1008u: v = sq.rx_gio; break;
    case 0x100Cu: v = sq.rx_dev; break;
    case 0x1018u: v = sq.rx_dmacfg; break;
    case 0x101Cu: v = sq.rx_piocfg; break;
    case 0x2000u: v = sq.tx_cbp; break;
    case 0x2004u: v = sq.tx_nbdp; break;
    case 0x3000u: v = sq.tx_bc; break;
    case 0x3004u:
        v = (sq.tx_ctrl & ~0xFFu) | sq.tx_status;
        sq.tx_status |= 0x80u;
        sq.tx_irq = FALSE;
        sq_update_irq();
        break;
    case 0x3008u: v = sq.tx_gio; break;
    case 0x300Cu: v = sq.tx_dev; break;
    default:      v = 0; break;
    }
    if (sq.dbg_cnt < 300u) {
        sq.dbg_cnt++;
        sim_debug(0x01, &sq_dev, "SQ DMA R off=0x%04X -> 0x%08X\n", off & 0x3FFCu, v);
    }
    return v;
}

void ip22_sq_dma_write(uint32 off, uint32 val)
{
    if (sq.dbg_cnt < 300u) {
        sq.dbg_cnt++;
        sim_debug(0x01, &sq_dev, "SQ DMA W off=0x%04X val=0x%08X\n", off & 0x3FFCu, val);
    }
    switch (off & 0x3FFCu) {
    case 0x0000u: sq.rx_cbp = val; break;
    case 0x0004u: sq.rx_nbdp = val; break;
    case 0x1000u: sq.rx_bc = val; break;
    case 0x1004u:
        sq.rx_ctrl = val;
        if ((val & 0x0001u) || val == 0) {
            sq.rx_irq = FALSE;
            sq_update_irq();
        }
        if ((val & SQ_DMA_ACTIVE) && sq.attached)
            sq_kick_poll();
        break;
    case 0x1008u: sq.rx_gio = val; break;
    case 0x100Cu: sq.rx_dev = val; break;
    case 0x1014u:
        if (val & SQ_RESET_BIT) {
            sq.rx_ctrl = 0;
            sq.tx_ctrl = 0;
            sq.rx_status = 0x80u;
            sq.tx_status = 0x80u;
        }
        if (val & (SQ_RESET_BIT | SQ_CLR_INT)) {
            sq.rx_irq = FALSE;
            sq.tx_irq = FALSE;
            sq_update_irq();
        }
        break;
    case 0x1018u: sq.rx_dmacfg = val; break;
    case 0x101Cu: sq.rx_piocfg = val; break;
    case 0x2000u: sq.tx_cbp = val; break;
    case 0x2004u: sq.tx_nbdp = val; break;
    case 0x3000u: sq.tx_bc = val; break;
    case 0x3004u:
        sq.tx_ctrl = val;
        if ((val & 0x0001u) || val == 0) {
            sq.tx_irq = FALSE;
            sq_update_irq();
        }
        if (val & SQ_DMA_ACTIVE)
            sq_tx_flush();
        break;
    case 0x3008u: sq.tx_gio = val; break;
    case 0x300Cu: sq.tx_dev = val; break;
    default: break;
    }
}

static t_stat sq_reset(DEVICE *dptr)
{
    static const uint8 def_mac[6] = { 0x08, 0x00, 0x69, 0x12, 0x34, 0x56 };
    (void)dptr;
    if ((sq.mac[0] | sq.mac[1] | sq.mac[2] | sq.mac[3] | sq.mac[4] | sq.mac[5]) == 0) {
        memcpy(sq.mac, def_mac, 6);
        memcpy(sq.eth_mac, def_mac, 6);
    }
    sq.rx_cmd = 0;
    sq.tx_cmd = 0;
    sq.rx_status = 0x80u;
    sq.tx_status = 0x80u;
    sq.rx_ctrl = 0;
    sq.tx_ctrl = 0;
    sq.rx_irq = FALSE;
    sq.tx_irq = FALSE;
    sq.dbg_cnt = 0;
    sq.rx_dbg_cnt = 0;
    sq_update_irq();
    if (sq.attached) {
        sq_poll_us = MIPS_SLEEP_NIC_MIN_US;
        if (mips_periph_sleep_enabled()) {
            if (sq.rx_ctrl & SQ_DMA_ACTIVE)
                sim_activate_after(&sq_unit, sq_poll_us);
            else
                sim_cancel(&sq_unit);
        } else {
            sim_activate(&sq_unit, sq_unit.wait);
        }
    }
    return SCPE_OK;
}

static t_stat sq_attach(UNIT *uptr, CONST char *cptr)
{
    static const uint8 def_mac[6] = { 0x08, 0x00, 0x69, 0x12, 0x34, 0x56 };
    t_stat r;
    (void)uptr;
    r = eth_open(&sq.eth, cptr, &sq_dev, DBG_IO);
    if (r != SCPE_OK)
        return r;
    memcpy(sq.mac, def_mac, 6);
    memcpy(sq.eth_mac, def_mac, 6);
    if (eth_check_address_conflict(&sq.eth, sq.eth_mac))
        memcpy(sq.mac, sq.eth_mac, 6);
    sq.attached = TRUE;
    uptr->flags |= UNIT_ATT;
    eth_setcrc(&sq.eth, 0);
    eth_set_async(&sq.eth, 0);
    sq_update_filter();
    (void)sq_rx_callback;
    sq_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if (mips_periph_sleep_enabled()) {
        if (sq.rx_ctrl & SQ_DMA_ACTIVE)
            sim_activate_after(&sq_unit, sq_poll_us);
    } else {
        sim_activate(&sq_unit, sq_unit.wait);
    }
    return SCPE_OK;
}

static t_stat sq_detach(UNIT *uptr)
{
    if (sq.attached) {
        eth_close(&sq.eth);
        sq.attached = FALSE;
    }
    uptr->flags &= ~UNIT_ATT;
    sim_cancel(&sq_unit);
    return SCPE_OK;
}

const uint8 *ip22_sq_get_mac(void)
{
    return sq.mac;
}
