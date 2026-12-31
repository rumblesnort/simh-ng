/* magnum_sonic.c: National Semiconductor DP83932 SONIC Ethernet for MIPS Magnum R4000 (Jazz)

   Adapted from MIPS/news/news_sonic.c:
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
     [DP83932]    National Semiconductor DP83932B SONIC Systems-Oriented
                  Network Interface Controller Data Sheet
     [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) DMA Translation
     [NETBSD-ARC] NetBSD/arc (sys/arch/arc/jazz/if_sn_jazzio.c) - factual
                  register stride (4-byte at PA 0x80001000) & IRQ 4 cross-ref
*/

#include "magnum_defs.h"
#include "../mips_sleep.h"
#include "../mips_nfsd.h"
#include "sim_ether.h"
#include <stdlib.h>
#include <string.h>

/* DP83932 Register Indices [DP83932] §4 */
#define SN_CR           0u
#define SN_DCR          1u
#define SN_RCR          2u
#define SN_TCR          3u
#define SN_IMR          4u
#define SN_ISR          5u
#define SN_UTDA         6u
#define SN_CTDA         7u
#define SN_URDA         13u
#define SN_CRDA         14u
#define SN_EOBC         19u
#define SN_URRA         20u
#define SN_RSA          21u
#define SN_REA          22u
#define SN_RRP          23u
#define SN_RWP          24u
#define SN_CEP          33u
#define SN_CAP2         34u
#define SN_CAP1         35u
#define SN_CAP0         36u
#define SN_CE           37u
#define SN_CDP          38u
#define SN_CDC          39u
#define SN_SR           40u
#define SN_WT0          41u
#define SN_WT1          42u
#define SN_RSC          43u
#define SN_CRCT         44u
#define SN_FAET         45u
#define SN_MPT          46u
#define SN_DCR2         63u

/* Command Register (CR) bits [DP83932] §4.2 */
#define SN_CR_HTX       0x0001u
#define SN_CR_TXP       0x0002u
#define SN_CR_RXDIS     0x0004u
#define SN_CR_RXEN      0x0008u
#define SN_CR_STP       0x0010u
#define SN_CR_ST        0x0020u
#define SN_CR_RST       0x0080u
#define SN_CR_RRRA      0x0100u
#define SN_CR_LCAM      0x0200u

/* Data Configuration Register (DCR) bits */
#define SN_DCR_DW       0x0020u  /* 1 = 32-bit mode, 0 = 16-bit mode */

/* Interrupt Status Register (ISR) bits [DP83932] §4.7 */
#define SN_ISR_RDE      0x0010u
#define SN_ISR_RBE      0x0020u
#define SN_ISR_RBAE     0x0040u
#define SN_ISR_TXER     0x0100u
#define SN_ISR_TXDN     0x0200u
#define SN_ISR_PKTRX    0x0400u
#define SN_ISR_PINT     0x0800u
#define SN_ISR_LCD      0x1000u

#define SN_DBG_REG      0x0001u
#define SN_DBG_TX       0x0002u
#define SN_DBG_RX       0x0004u

static uint16 sn_regs[64];
static uint8  sn_mac[6] = { 0x08, 0x00, 0x2B, 0x4D, 0x41, 0x47 };
static uint8  sn_cam_mac[16][6];
static uint16 sn_cam_en = 0x0001u;
static uint8  sn_rba_seq = 0;
static uint8  sn_pkt_seq = 0;
static t_bool sn_rba_loaded = FALSE;
static uint32 sn_cur_rba = 0;
static uint32 sn_cur_rba_rem = 0;
static ETH_DEV sn_eth;

static t_stat sn_svc(UNIT *uptr);
static t_stat sn_reset(DEVICE *dptr);
static t_stat sn_attach(UNIT *uptr, CONST char *cptr);
static t_stat sn_detach(UNIT *uptr);
static t_stat sn_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat sn_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat sn_show_eth(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT sn_unit = { UDATA(&sn_svc, UNIT_ATTABLE | UNIT_IDLE, 0), 2000 };
static uint32 sn_poll_us = MIPS_SLEEP_NIC_MIN_US;

static void sn_kick_poll(void)
{
    sn_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if ((sn_unit.flags & UNIT_ATT) && (sn_regs[SN_CR] & SN_CR_RXEN)) {
        sim_cancel(&sn_unit);
        sim_activate_after(&sn_unit, MIPS_SLEEP_NIC_MIN_US);
    }
}

static REG sn_reg[] = {
    { HRDATA(CR,   sn_regs[SN_CR],   16) },
    { HRDATA(DCR,  sn_regs[SN_DCR],  16) },
    { HRDATA(IMR,  sn_regs[SN_IMR],  16) },
    { HRDATA(ISR,  sn_regs[SN_ISR],  16) },
    { HRDATA(CTDA, sn_regs[SN_CTDA], 16) },
    { HRDATA(CRDA, sn_regs[SN_CRDA], 16) },
    { NULL }
};

static const char *sn_description(DEVICE *dptr)
{
    (void)dptr;
    return "Magnum R4000 Jazz DP83932 SONIC Ethernet (PA 0x80001000, R4030 DVMA)";
}

static MTAB sn_mod[] = {
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "MAC", "MAC", &sn_set_mac, &sn_show_mac, NULL, "MAC address" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO,  0, "ETH", NULL, NULL, &sn_show_eth, NULL, "Display attachable devices" },
    { 0 }
};

static DEBTAB sn_debug[] = {
    { "REG", SN_DBG_REG, "SONIC register accesses" },
    { "TX",  SN_DBG_TX,  "SONIC transmit frames" },
    { "RX",  SN_DBG_RX,  "SONIC receive frames" },
    { 0 }
};

DEVICE sn_dev = {
    "SN", &sn_unit, sn_reg, sn_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &sn_reset,
    NULL, &sn_attach, &sn_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_ETHER, 0, sn_debug,
    NULL, NULL, NULL, NULL, NULL, &sn_description
};

void magnum_sonic_get_mac(uint8 out[6])
{
    memcpy(out, sn_mac, 6);
}

static uint32 sn_stride(void)
{
    return (sn_regs[SN_DCR] & SN_DCR_DW) ? 4u : 2u;
}

static uint16 sn_dmard16(uint32 dvma)
{
    uint8 b[2] = { 0, 0 };
    magnum_dma_read(dvma, b, 2u);
    return (uint16)b[0] | ((uint16)b[1] << 8);
}

static void sn_dmawr16(uint32 dvma, uint16 val)
{
    uint8 b[2];
    b[0] = (uint8)(val & 0xFFu);
    b[1] = (uint8)(val >> 8);
    magnum_dma_write(dvma, b, 2u);
}

static uint16 sn_field_rd(uint32 base, uint32 field_idx)
{
    return sn_dmard16(base + field_idx * sn_stride());
}

static void sn_field_wr(uint32 base, uint32 field_idx, uint16 val)
{
    uint32 s = sn_stride();
    if (s == 4u) {
        uint8 b[4];
        b[0] = (uint8)(val & 0xFFu);
        b[1] = (uint8)(val >> 8);
        b[2] = 0;
        b[3] = 0;
        magnum_dma_write(base + field_idx * 4u, b, 4u);
    } else {
        sn_dmawr16(base + field_idx * 2u, val);
    }
}

static void sn_update_irq(void)
{
    if ((sn_regs[SN_ISR] & sn_regs[SN_IMR]) != 0u)
        magnum_irq_set(MAGNUM_IRQ_SONIC);
    else
        magnum_irq_clr(MAGNUM_IRQ_SONIC);
}

static void sn_load_rra(void)
{
    uint32 s = sn_stride();
    uint32 rra = ((uint32)sn_regs[SN_URRA] << 16) | sn_regs[SN_RRP];
    uint32 ptr_lo = sn_field_rd(rra, 0u);
    uint32 ptr_hi = sn_field_rd(rra, 1u);
    uint32 wc_lo  = sn_field_rd(rra, 2u);
    uint32 wc_hi  = sn_field_rd(rra, 3u);
    sn_cur_rba = (ptr_hi << 16) | ptr_lo;
    sn_cur_rba_rem = ((wc_hi << 16) | wc_lo) * 2u;
    sn_regs[SN_RRP] = (uint16)(sn_regs[SN_RRP] + 4u * s);
    if (sn_regs[SN_RRP] >= sn_regs[SN_REA])
        sn_regs[SN_RRP] = sn_regs[SN_RSA];
    if (sn_rba_loaded)
        sn_rba_seq++;
    else
        sn_rba_loaded = TRUE;
    sn_pkt_seq = 0;
}

static void sn_update_filter(void)
{
    ETH_MAC filt[19];
    uint32 count = 0;
    uint32 i;
    t_bool promisc = (sn_regs[SN_RCR] & 0x1000u) != 0;

    if ((sn_unit.flags & UNIT_ATT) == 0)
        return;

    memcpy(filt[count++], sn_mac, 6);
    memset(filt[count++], 0xFF, 6);
    for (i = 0; i < 16u; i++) {
        if (sn_cam_en & (1u << i))
            memcpy(filt[count++], sn_cam_mac[i], 6);
    }
    eth_filter(&sn_eth, (int32)count, filt, 1, promisc);
}

static t_bool sn_rx_deliver(const ETH_PACK *pkt)
{
    uint32 rda;
    uint32 status = 0x0001u; /* PRX */
    uint32 frame_len;
    uint32 tot_len;
    uint32 eobc_bytes;
    uint32 link;
    uint8  pad[1536];

    rda = ((uint32)sn_regs[SN_URDA] << 16) | sn_regs[SN_CRDA];
    if (sn_field_rd(rda, 6u) == 0u) {
        sn_regs[SN_ISR] |= SN_ISR_RDE;
        sn_update_irq();
        return FALSE;
    }

    frame_len = (pkt->len < 60u) ? 60u : pkt->len;
    if (frame_len > 1518u)
        frame_len = 1518u;
    tot_len = frame_len + 4u; /* include 4-byte FCS space */

    if (!sn_rba_loaded || sn_cur_rba_rem < tot_len) {
        if (sn_regs[SN_RRP] == sn_regs[SN_RWP]) {
            sn_regs[SN_ISR] |= SN_ISR_RBE;
            sn_update_irq();
            return FALSE;
        }
        sn_load_rra();
        if (sn_cur_rba_rem < tot_len)
            return FALSE;
    }

    memset(pad, 0, tot_len);
    memcpy(pad, pkt->msg, (pkt->len < frame_len) ? pkt->len : frame_len);
    magnum_dma_write(sn_cur_rba, pad, tot_len);

    if (pkt->msg[0] == 0xFFu && pkt->msg[1] == 0xFFu && pkt->msg[2] == 0xFFu &&
        pkt->msg[3] == 0xFFu && pkt->msg[4] == 0xFFu && pkt->msg[5] == 0xFFu)
        status |= 0x0080u; /* BC */
    else if (pkt->msg[0] & 0x01u)
        status |= 0x0100u; /* MC */

    sn_field_wr(rda, 1u, (uint16)tot_len);
    sn_field_wr(rda, 2u, (uint16)(sn_cur_rba & 0xFFFFu));
    sn_field_wr(rda, 3u, (uint16)((sn_cur_rba >> 16) & 0xFFFFu));
    sn_field_wr(rda, 4u, (uint16)(((uint32)sn_rba_seq << 8) | sn_pkt_seq));

    {
        uint32 adv = (tot_len + 3u) & ~3u;
        sn_cur_rba += adv;
        sn_cur_rba_rem = (sn_cur_rba_rem > adv) ? (sn_cur_rba_rem - adv) : 0u;
    }
    eobc_bytes = (sn_regs[SN_EOBC] != 0u) ? ((uint32)sn_regs[SN_EOBC] * 2u) : 1520u;
    if (sn_cur_rba_rem < eobc_bytes) {
        status |= 0x0040u; /* LPKT */
        sn_cur_rba_rem = 0u;
        sn_regs[SN_ISR] |= SN_ISR_RBAE;
    }
    sn_pkt_seq++;

    sn_field_wr(rda, 0u, (uint16)status);
    sn_field_wr(rda, 6u, 0u); /* in_use = 0 -> hand to driver */

    link = sn_field_rd(rda, 5u);
    if ((link & 1u) == 0u)
        sn_regs[SN_CRDA] = (uint16)link;
    /* [DP83932] Do not raise RDE on the delivered packet itself when EOL=1;
     * if the driver fails to advance/re-arm CRDA before the next frame arrives,
     * the in_use==0 check at the top of sn_rx_deliver() raises RDE cleanly. */

    sn_regs[SN_ISR] |= SN_ISR_PKTRX;
    sim_debug(SN_DBG_RX, &sn_dev, "RX len=%u rda=0x%08X st=0x%04X\n", tot_len, rda, status);
    sn_update_irq();
    return TRUE;
}

static void sn_deliver_nfsd_rx(const uint8 *frame, uint32 flen)
{
    ETH_PACK rxp;
    if (!(sn_regs[SN_CR] & SN_CR_RXEN) || flen == 0u)
        return;
    if (flen > sizeof(rxp.msg))
        flen = (uint32)sizeof(rxp.msg);
    memset(&rxp, 0, sizeof(rxp));
    memcpy(rxp.msg, frame, flen);
    rxp.len = flen;
    (void)sn_rx_deliver(&rxp);
}

static void sn_do_tx(void)
{
    uint32 count = 0;
    t_bool loopback = ((sn_regs[SN_RCR] & 0x0600u) != 0u);

    while (count++ < 32u) {
        uint32 tda = ((uint32)sn_regs[SN_UTDA] << 16) | sn_regs[SN_CTDA];
        uint16 cfg = sn_field_rd(tda, 1u);
        uint32 pkt_size = sn_field_rd(tda, 2u);
        uint32 frag_cnt = sn_field_rd(tda, 3u);
        uint32 f;
        uint32 off = 0;
        ETH_PACK pkt;

        if (frag_cnt == 0u || frag_cnt > 16u)
            break;

        memset(&pkt, 0, sizeof(pkt));
        for (f = 0; f < frag_cnt; f++) {
            uint32 fidx = 4u + f * 3u;
            uint32 lo = sn_field_rd(tda, fidx + 0u);
            uint32 hi = sn_field_rd(tda, fidx + 1u);
            uint32 sz = sn_field_rd(tda, fidx + 2u);
            uint32 addr = (hi << 16) | lo;
            if (off + sz > sizeof(pkt.msg))
                sz = (uint32)sizeof(pkt.msg) - off;
            if (sz > 0u) {
                magnum_dma_read(addr, pkt.msg + off, sz);
                off += sz;
            }
        }
        pkt.len = (pkt_size > off) ? pkt_size : off;
        if (pkt.len > sizeof(pkt.msg))
            pkt.len = (uint32)sizeof(pkt.msg);
        if (pkt.len < 60u)
            pkt.len = 60u;

        sim_debug(SN_DBG_TX, &sn_dev, "TX len=%u frags=%u tda=0x%08X lb=%u\n",
                  pkt.len, frag_cnt, tda, (uint32)loopback);

        if (loopback) {
            if (sn_regs[SN_CR] & SN_CR_RXEN)
                sn_rx_deliver(&pkt);
        } else if (sn_unit.flags & UNIT_ATT) {
            if (!mips_nfsd_handle_tx(pkt.msg, pkt.len, sn_deliver_nfsd_rx))
                eth_write(&sn_eth, &pkt, NULL);
        }

        sn_field_wr(tda, 0u, 0x0001u); /* PTX */
        if (cfg & 0x8000u)
            sn_regs[SN_ISR] |= SN_ISR_PINT;
        {
            uint32 link = sn_field_rd(tda, 4u + frag_cnt * 3u);
            sn_regs[SN_CTDA] = (uint16)(link & 0xFFFEu);
            if ((link & 1u) != 0u || link == 0u)
                break;
        }
    }
    sn_regs[SN_CR] &= (uint16)~SN_CR_TXP;
    sn_regs[SN_ISR] |= SN_ISR_TXDN;
    sn_update_irq();
}

uint32 magnum_sonic_read(uint32 off)
{
    uint32 reg = (off >> 2) & 0x3Fu;
    uint32 val;
    if (reg == SN_SR) {
        val = 0x0004u; /* Silicon revision 4 [DP83932] */
    } else if (reg == SN_RSC) {
        val = ((uint32)sn_rba_seq << 8) | sn_pkt_seq;
    } else if (reg == SN_CAP0 || reg == SN_CAP1 || reg == SN_CAP2) {
        uint32 ep = sn_regs[SN_CEP] & 0x0Fu;
        if (reg == SN_CAP0)
            val = (uint32)sn_cam_mac[ep][0] | ((uint32)sn_cam_mac[ep][1] << 8);
        else if (reg == SN_CAP1)
            val = (uint32)sn_cam_mac[ep][2] | ((uint32)sn_cam_mac[ep][3] << 8);
        else
            val = (uint32)sn_cam_mac[ep][4] | ((uint32)sn_cam_mac[ep][5] << 8);
    } else if (reg == SN_CE) {
        val = sn_cam_en;
    } else {
        val = sn_regs[reg];
    }
    sim_debug(SN_DBG_REG, &sn_dev, "RD reg=%u (off=0x%03X) -> 0x%04X\n", reg, off, val);
    return val;
}

void magnum_sonic_write(uint32 off, uint32 val)
{
    uint32 reg = (off >> 2) & 0x3Fu;
    uint16 v = (uint16)(val & 0xFFFFu);
    sim_debug(SN_DBG_REG, &sn_dev, "WR reg=%u (off=0x%03X) <- 0x%04X\n", reg, off, v);

    if (reg == SN_ISR) {
        sn_regs[SN_ISR] &= (uint16)~v;
        sn_update_irq();
        return;
    }

    if (reg == SN_RSC) {
        sn_rba_seq = (uint8)((v >> 8) & 0xFFu);
        sn_pkt_seq = (uint8)(v & 0xFFu);
        sn_rba_loaded = FALSE;
        return;
    }

    if (reg == SN_CR) {
        if (v & SN_CR_RST) {
            sn_regs[SN_CR] = 0x0094u;
            sn_regs[SN_ISR] = 0;
            sn_rba_loaded = FALSE;
            sn_cur_rba_rem = 0;
            sn_update_irq();
            return;
        }
        sn_regs[SN_CR] = (uint16)((sn_regs[SN_CR] & ~SN_CR_RST) | (v & ~SN_CR_ST));
        if (v & SN_CR_RXEN) {
            sn_regs[SN_CR] |= SN_CR_RXEN;
            sn_regs[SN_CR] &= (uint16)~SN_CR_RXDIS;
            sn_kick_poll();
        }
        if (v & SN_CR_RXDIS) {
            sn_regs[SN_CR] &= (uint16)~SN_CR_RXEN;
            sn_regs[SN_CR] |= SN_CR_RXDIS;
        }
        if (v & SN_CR_RRRA) {
            sn_load_rra();
            sn_regs[SN_CR] &= (uint16)~SN_CR_RRRA;
        }
        if (v & SN_CR_LCAM) {
            uint32 s = sn_stride();
            uint32 cdp = ((uint32)sn_regs[SN_URRA] << 16) | sn_regs[SN_CDP];
            uint32 cnt = sn_regs[SN_CDC] & 0x1Fu;
            uint32 i;
            if (cnt > 16u) cnt = 16u;
            for (i = 0; i < cnt; i++) {
                uint32 base = cdp + i * 4u * s;
                uint32 ep   = sn_field_rd(base, 0u) & 0x0Fu;
                uint16 cap0 = sn_field_rd(base, 1u);
                uint16 cap1 = sn_field_rd(base, 2u);
                uint16 cap2 = sn_field_rd(base, 3u);
                sn_cam_mac[ep][0] = (uint8)(cap0 & 0xFFu);
                sn_cam_mac[ep][1] = (uint8)(cap0 >> 8);
                sn_cam_mac[ep][2] = (uint8)(cap1 & 0xFFu);
                sn_cam_mac[ep][3] = (uint8)(cap1 >> 8);
                sn_cam_mac[ep][4] = (uint8)(cap2 & 0xFFu);
                sn_cam_mac[ep][5] = (uint8)(cap2 >> 8);
            }
            sn_cam_en = sn_field_rd(cdp + cnt * 4u * s, 0u);
            sn_update_filter();
            sn_regs[SN_CR] &= (uint16)~SN_CR_LCAM;
            sn_regs[SN_ISR] |= SN_ISR_LCD;
            sn_update_irq();
        }
        if (v & SN_CR_TXP) {
            sn_do_tx();
            sn_kick_poll();
        }
        return;
    }

    sn_regs[reg] = v;
    if (reg == SN_IMR)
        sn_update_irq();
    else if (reg == SN_RCR)
        sn_update_filter();
}

static t_stat sn_svc(UNIT *uptr)
{
    uint32 n = 0;
    t_bool got_any = FALSE;
    if ((sn_regs[SN_CR] & SN_CR_RXEN) == 0u || (uptr->flags & UNIT_ATT) == 0)
        return SCPE_OK;

    while (n++ < 8u) {
        ETH_PACK pkt;
        if (eth_read(&sn_eth, &pkt, NULL) <= 0)
            break;
        got_any = TRUE;
        if (!sn_rx_deliver(&pkt))
            break;
    }
    if (mips_periph_sleep_enabled()) {
        sn_poll_us = got_any ? MIPS_SLEEP_NIC_MIN_US : mips_sleep_nic_backoff(sn_poll_us);
        sim_activate_after(uptr, sn_poll_us);
    } else {
        sim_activate_after(uptr, 2000);
    }
    return SCPE_OK;
}

static t_stat sn_reset(DEVICE *dptr)
{
    (void)dptr;
    sim_cancel(&sn_unit);
    memset(sn_regs, 0, sizeof(sn_regs));
    memset(sn_cam_mac, 0, sizeof(sn_cam_mac));
    memcpy(sn_cam_mac[0], sn_mac, 6);
    sn_cam_en = 0x0001u;
    sn_rba_seq = 0;
    sn_pkt_seq = 0;
    sn_rba_loaded = FALSE;
    sn_cur_rba = 0;
    sn_cur_rba_rem = 0;
    sn_regs[SN_CR] = 0x0094u;
    magnum_irq_clr(MAGNUM_IRQ_SONIC);
    sn_update_filter();
    return SCPE_OK;
}

static t_stat sn_attach(UNIT *uptr, CONST char *cptr)
{
    t_stat r = eth_open(&sn_eth, cptr, &sn_dev, 0);
    if (r != SCPE_OK)
        return r;
    eth_setcrc(&sn_eth, 0);
    uptr->flags |= UNIT_ATT;
    uptr->filename = (char *)calloc(1, strlen(cptr) + 1);
    if (uptr->filename)
        strcpy(uptr->filename, cptr);
    sn_update_filter();
    if (sn_regs[SN_CR] & SN_CR_RXEN)
        sn_kick_poll();
    return SCPE_OK;
}

static t_stat sn_detach(UNIT *uptr)
{
    sim_cancel(uptr);
    if (uptr->flags & UNIT_ATT) {
        eth_close(&sn_eth);
        uptr->flags &= ~UNIT_ATT;
    }
    free(uptr->filename);
    uptr->filename = NULL;
    return SCPE_OK;
}

static t_stat sn_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    ETH_MAC mac;
    (void)uptr; (void)val; (void)desc;
    if (!cptr || eth_mac_scan(mac, cptr) != SCPE_OK)
        return SCPE_ARG;
    memcpy(sn_mac, mac, 6);
    memcpy(sn_cam_mac[0], sn_mac, 6);
    sn_update_filter();
    return SCPE_OK;
}

static t_stat sn_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    char buf[32];
    (void)uptr; (void)val; (void)desc;
    eth_mac_fmt(sn_mac, buf);
    fprintf(st, "MAC=%s", buf);
    return SCPE_OK;
}

static t_stat sn_show_eth(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    return eth_show_devices(st, &sn_dev, uptr, val, (CONST char *)desc);
}
