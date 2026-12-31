/* news_sonic.c: National Semiconductor DP83932 SONIC Ethernet for Sony NEWS-5000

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
     [DP83932]       National Semiconductor DP83932B SONIC Systems-Oriented
                     Network Interface Controller Data Sheet
     [NEWS5000]      Sony NEWS NWS-5000 Hardware Architecture (APbus SONIC,
                     PA 0x1E000000 CSR/MAC, 0x1E010000 regs, 0x1E020000 SRAM)
     [NETBSD-NEWS]   NetBSD 11.1/newsmips (if_sn_ap.c, if_sn.c) - factual
                     register stride and descriptor cross-reference
     [BRICEONK-NEWS] Brice Onken, Sony NEWS / NEWS-OS preservation & hardware
                     documentation (https://github.com/briceonk/news-os/)
*/

#include "mips_defs.h"
#include "mips_nfsd.h"
#include "sim_ether.h"

extern void news5000_sonic_irq_set(void);
extern void news5000_sonic_irq_clr(void);

#define SN_SRAM_SIZE    (128u * 1024u)
#define SN_SRAM_MASK    (SN_SRAM_SIZE - 1u)

/* DP83932 Register Indices */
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
#define SN_RSC          43u
#define SN_DCR2         63u

/* CR bits */
#define SN_CR_HTX       0x0001u
#define SN_CR_TXP       0x0002u
#define SN_CR_RXDIS     0x0004u
#define SN_CR_RXEN      0x0008u
#define SN_CR_STP       0x0010u
#define SN_CR_ST        0x0020u
#define SN_CR_RST       0x0080u
#define SN_CR_RRRA      0x0100u
#define SN_CR_LCAM      0x0200u

/* ISR bits */
#define SN_ISR_RDE      0x0010u
#define SN_ISR_RBE      0x0020u
#define SN_ISR_TXER     0x0100u
#define SN_ISR_TXDN     0x0200u
#define SN_ISR_PKTRX    0x0400u
#define SN_ISR_LCD      0x1000u

static uint8  sn_sram[SN_SRAM_SIZE];
static uint32 sn_board_csr = 0;
static uint16 sn_regs[64];
static uint8  sn_mac[6] = { 0x08, 0x00, 0x46, 0x50, 0x00, 0x01 };

const uint8 *news_sonic_get_mac(void)
{
    return sn_mac;
}
static uint8  sn_cam_mac[16][6];
static uint16 sn_cam_en = 0;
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

static UNIT sn_unit = { UDATA(&sn_svc, UNIT_ATTABLE | UNIT_IDLE, 0), 2000 };

static REG sn_reg[] = {
    { HRDATA(CR,   sn_regs[SN_CR],   16) },
    { HRDATA(IMR,  sn_regs[SN_IMR],  16) },
    { HRDATA(ISR,  sn_regs[SN_ISR],  16) },
    { HRDATA(CTDA, sn_regs[SN_CTDA], 16) },
    { HRDATA(CRDA, sn_regs[SN_CRDA], 16) },
    { NULL }
};

static t_stat sn_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    ETH_MAC mac;
    (void)uptr; (void)val; (void)desc;
    if (!cptr || eth_mac_scan(mac, cptr) != SCPE_OK)
        return SCPE_ARG;
    memcpy(sn_mac, mac, 6);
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
    extern DEVICE sn_dev;
    (void)uptr;
    return eth_show_devices(st, &sn_dev, uptr, val, (CONST char *)desc);
}

static const char *sn_description(DEVICE *dptr)
{
    (void)dptr;
    return "Sony NWB-5000 DP83932 SONIC Ethernet, PA 0x1E000000, 128KB SRAM (S/N NW50EN01)";
}

static MTAB sn_mod[] = {
    { MTAB_XTD|MTAB_VDV,           0, "Sony NWB-5000 DP83932 SONIC Ethernet, PA 0x1E000000, 128KB SRAM (S/N NW50EN01)", NULL, NULL, NULL, NULL, "Display SONIC adapter" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "MAC", "MAC", &sn_set_mac, &sn_show_mac, NULL, "MAC address" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO,  0, "ETH", NULL, NULL, &sn_show_eth, NULL, "Display attachable devices" },
    { 0 }
};

static DEBTAB sn_debug[] = {
    { "REG", 0x0001, "Register accesses" },
    { "PKT", 0x0002, "TX/RX packet activity" },
    { 0 }
};

DEVICE sn_dev = {
    "SN", &sn_unit, sn_reg, sn_mod,
    1, 16, 17, 1, 16, 8,
    NULL, NULL, &sn_reset,
    NULL, &sn_attach, &sn_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_ETHER, 0, sn_debug,
    NULL, NULL, NULL, NULL, NULL, &sn_description
};

static uint32 sram_rd32(uint32 off)
{
    uint32 a = off & 0x1FFFCu;
    return ((uint32)sn_sram[a] << 24) |
           ((uint32)sn_sram[a + 1u] << 16) |
           ((uint32)sn_sram[a + 2u] << 8) |
           (uint32)sn_sram[a + 3u];
}

static void sram_wr32(uint32 off, uint32 val)
{
    uint32 a = off & 0x1FFFCu;
    sn_sram[a]      = (uint8)(val >> 24);
    sn_sram[a + 1u] = (uint8)(val >> 16);
    sn_sram[a + 2u] = (uint8)(val >> 8);
    sn_sram[a + 3u] = (uint8)val;
}

uint32 news5000_sonic_sram_read(uint32 off, uint32 width)
{
    uint32 a = off & SN_SRAM_MASK;
    uint32 v = 0;
    uint32 w = (width > 4u) ? 4u : width;
    uint32 i;
    for (i = 0; i < w; i++)
        v = (v << 8) | sn_sram[(a + i) & SN_SRAM_MASK];
    return v;
}

void news5000_sonic_sram_write(uint32 off, uint32 width, uint32 val)
{
    uint32 a = off & SN_SRAM_MASK;
    uint32 w = (width > 4u) ? 4u : width;
    uint32 i;
    for (i = 0; i < w; i++)
        sn_sram[(a + i) & SN_SRAM_MASK] = (uint8)(val >> ((w - 1u - i) * 8u));
}

uint32 news5000_sonic_csr_read(uint32 off)
{
    uint32 v = 0;
    off &= 0xFFFFu;
    if (off >= 0x40u && off < 0x70u) {
        uint32 idx = (off - 0x40u) >> 2;
        uint8 b = sn_mac[(idx >> 1) % 6u];
        v = (idx & 1u) ? (uint32)(b & 0x0Fu) : (uint32)((b >> 4) & 0x0Fu);
    } else if (off == 0u) {
        v = sn_board_csr;
    }
    sim_debug(0x0001, &sn_dev, "CSR RD off=0x%x -> 0x%x\n", off, v);
    return v;
}

/* [NEWSOS421] Board CSR (PA 0x1E100000) interrupt status bit for DP83932 SONIC
 * (sc->csr_mask = 1u << ((base & 0xFFFFFu) >> 18) = 0x0001 for 0xBE000000). */
#define SN_CSR_SONIC_IRQ 0x0001u

void news5000_sonic_csr_write(uint32 off, uint32 val)
{
    off &= 0xFFFFu;
    sim_debug(0x0001, &sn_dev, "CSR WR off=0x%x val=0x%x\n", off, val);
    if (off == 0u)
        sn_board_csr = (sn_board_csr & SN_CSR_SONIC_IRQ) | (val & ~SN_CSR_SONIC_IRQ);
}

static void sn_update_irq(void)
{
    uint16 pending = (uint16)(sn_regs[SN_ISR] & sn_regs[SN_IMR]);
    sim_debug(0x0001, &sn_dev, "IRQ ISR=0x%04x IMR=0x%04x pending=0x%04x\n",
              sn_regs[SN_ISR], sn_regs[SN_IMR], pending);
    if (pending != 0u) {
        sn_board_csr |= SN_CSR_SONIC_IRQ;
        news5000_sonic_irq_set();
    } else {
        sn_board_csr &= ~SN_CSR_SONIC_IRQ;
        news5000_sonic_irq_clr();
    }
}

static void sn_load_rra(void)
{
    uint32 rra = (((uint32)sn_regs[SN_URRA] << 16) | sn_regs[SN_RRP]) & SN_SRAM_MASK;
    uint32 ptr_lo = sram_rd32(rra + 0u) & 0xFFFFu;
    uint32 ptr_hi = sram_rd32(rra + 4u) & 0xFFFFu;
    uint32 wc_lo  = sram_rd32(rra + 8u) & 0xFFFFu;
    sn_cur_rba = ((ptr_hi << 16) | ptr_lo) & SN_SRAM_MASK;
    sn_cur_rba_rem = wc_lo * 2u;
    sn_regs[SN_RRP] = (uint16)(sn_regs[SN_RRP] + 16u);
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

static t_bool sn_deliver_rx(const uint8 *data, uint32 len)
{
    uint32 rda;
    uint32 status = 0x0001u; /* PRX */
    uint32 frame_len;
    uint32 tot_len;
    uint32 eobc_bytes;
    uint32 link;
    uint32 i;

    if ((sn_regs[SN_CR] & SN_CR_RXEN) == 0u || len == 0u)
        return FALSE;
    if (len > 1518u)
        len = 1518u;

    rda = (((uint32)sn_regs[SN_URDA] << 16) | sn_regs[SN_CRDA]) & SN_SRAM_MASK;
    if (sram_rd32(rda + 24u) == 0u) {
        sn_regs[SN_ISR] |= SN_ISR_RDE;
        sn_update_irq();
        return FALSE;
    }

    frame_len = (len < 60u) ? 60u : len;
    tot_len = frame_len + 4u;
    if (sn_cur_rba_rem < tot_len) {
        if (sn_regs[SN_RRP] == sn_regs[SN_RWP]) {
            sn_regs[SN_ISR] |= SN_ISR_RBE;
            sn_update_irq();
            return FALSE;
        }
        sn_load_rra();
        if (sn_cur_rba_rem < tot_len)
            return FALSE;
    }

    for (i = 0; i < len; i++)
        sn_sram[(sn_cur_rba + i) & SN_SRAM_MASK] = data[i];
    for (; i < tot_len; i++)
        sn_sram[(sn_cur_rba + i) & SN_SRAM_MASK] = 0;

    if (data[0] == 0xFFu && data[1] == 0xFFu && data[2] == 0xFFu &&
        data[3] == 0xFFu && data[4] == 0xFFu && data[5] == 0xFFu)
        status |= 0x0080u; /* BC */
    else if (data[0] & 0x01u)
        status |= 0x0100u; /* MC */

    sram_wr32(rda + 4u, tot_len);
    sram_wr32(rda + 8u, sn_cur_rba & 0xFFFFu);
    sram_wr32(rda + 12u, (sn_cur_rba >> 16) & 0xFFFFu);
    sram_wr32(rda + 16u, ((uint32)sn_rba_seq << 8) | sn_pkt_seq);

    {
        uint32 adv = (tot_len + 3u) & ~3u;
        sn_cur_rba = (sn_cur_rba + adv) & SN_SRAM_MASK;
        sn_cur_rba_rem = (sn_cur_rba_rem > adv) ? (sn_cur_rba_rem - adv) : 0u;
    }
    eobc_bytes = (sn_regs[SN_EOBC] != 0u) ? ((uint32)sn_regs[SN_EOBC] * 2u) : 1520u;
    if (sn_cur_rba_rem < eobc_bytes) {
        status |= 0x0040u; /* LPKT */
        sn_cur_rba_rem = 0u;
    }
    sn_pkt_seq++;

    sram_wr32(rda + 0u, status);
    sram_wr32(rda + 24u, 0u); /* hand to driver */

    link = sram_rd32(rda + 20u) & 0xFFFFu;
    if ((link & 1u) == 0u)
        sn_regs[SN_CRDA] = (uint16)link;
    else
        sn_regs[SN_ISR] |= SN_ISR_RDE;

    sim_debug(0x0002, &sn_dev, "RX rda=0x%x len=%u tot=%u status=0x%04x\n",
              rda, len, tot_len, status);

    sn_regs[SN_ISR] |= SN_ISR_PKTRX;
    sn_update_irq();
    return TRUE;
}

static void sn_deliver_nfsd_rx(const uint8 *frame, uint32 flen)
{
    (void)sn_deliver_rx(frame, flen);
}

static void sn_do_tx(void)
{
    uint32 count = 0;
    while (count++ < 32u) {
        uint32 tda = (((uint32)sn_regs[SN_UTDA] << 16) | sn_regs[SN_CTDA]) & SN_SRAM_MASK;
        uint32 pkt_size = sram_rd32(tda + 8u) & 0xFFFFu;
        uint32 frag_cnt = sram_rd32(tda + 12u) & 0xFFFFu;
        uint32 f;
        uint32 off = 0;
        ETH_PACK pkt;

        if (frag_cnt == 0u || frag_cnt > 16u)
            break;

        memset(&pkt, 0, sizeof(pkt));
        for (f = 0; f < frag_cnt; f++) {
            uint32 fbase = tda + 16u + f * 12u;
            uint32 lo = sram_rd32(fbase + 0u) & 0xFFFFu;
            uint32 hi = sram_rd32(fbase + 4u) & 0xFFFFu;
            uint32 sz = sram_rd32(fbase + 8u) & 0xFFFFu;
            uint32 addr = ((hi << 16) | lo) & SN_SRAM_MASK;
            uint32 k;
            for (k = 0; k < sz && off < sizeof(pkt.msg); k++)
                pkt.msg[off++] = sn_sram[(addr + k) & SN_SRAM_MASK];
        }
        pkt.len = (pkt_size > off) ? pkt_size : off;
        if (pkt.len > sizeof(pkt.msg))
            pkt.len = (uint32)sizeof(pkt.msg);
        if (pkt.len < 60u)
            pkt.len = 60u;

        if (sn_unit.flags & UNIT_ATT) {
            if (!mips_nfsd_handle_tx(pkt.msg, pkt.len, sn_deliver_nfsd_rx))
                eth_write(&sn_eth, &pkt, NULL);
        }

        sim_debug(0x0002, &sn_dev, "TX tda=0x%x pkt_size=%u frag_cnt=%u len=%u dst=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  tda, pkt_size, frag_cnt, pkt.len,
                  pkt.msg[0], pkt.msg[1], pkt.msg[2], pkt.msg[3], pkt.msg[4], pkt.msg[5]);

        sram_wr32(tda + 0u, 0x0001u); /* PTX */
        {
            uint32 link = sram_rd32(tda + 16u + frag_cnt * 12u) & 0xFFFFu;
            sn_regs[SN_CTDA] = (uint16)(link & 0xFFFEu);
            if ((link & 1u) != 0u || link == 0u)
                break;
        }
    }
    sn_regs[SN_CR] &= (uint16)~SN_CR_TXP;
    sn_regs[SN_ISR] |= SN_ISR_TXDN;
    sn_update_irq();
}

uint32 news5000_sonic_reg_read(uint32 off)
{
    uint32 reg = (off >> 3) & 0x3Fu;
    uint32 v;
    if (reg == SN_SR)
        v = 0x0004u;
    else if (reg == SN_RSC)
        v = ((uint32)sn_rba_seq << 8) | sn_pkt_seq;
    else
        v = sn_regs[reg];
    sim_debug(0x0001, &sn_dev, "REG RD r%u (off=0x%x) -> 0x%04x\n", reg, off, v);
    return v;
}

void news5000_sonic_reg_write(uint32 off, uint32 val)
{
    uint32 reg = (off >> 3) & 0x3Fu;
    uint16 v = (uint16)(val & 0xFFFFu);
    sim_debug(0x0001, &sn_dev, "REG WR r%u (off=0x%x) <- 0x%04x\n", reg, off, v);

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
            sim_activate_after(&sn_unit, 2000);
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
            uint32 cdp = (((uint32)sn_regs[SN_URRA] << 16) | sn_regs[SN_CDP]) & SN_SRAM_MASK;
            uint32 cnt = sn_regs[SN_CDC] & 0x1Fu;
            uint32 i;
            if (cnt > 16u) cnt = 16u;
            for (i = 0; i < cnt; i++) {
                uint32 ep   = sram_rd32(cdp + i * 16u + 0u) & 0x0Fu;
                uint32 cap0 = sram_rd32(cdp + i * 16u + 4u) & 0xFFFFu;
                uint32 cap1 = sram_rd32(cdp + i * 16u + 8u) & 0xFFFFu;
                uint32 cap2 = sram_rd32(cdp + i * 16u + 12u) & 0xFFFFu;
                sn_cam_mac[ep][0] = (uint8)(cap0 & 0xFFu);
                sn_cam_mac[ep][1] = (uint8)(cap0 >> 8);
                sn_cam_mac[ep][2] = (uint8)(cap1 & 0xFFu);
                sn_cam_mac[ep][3] = (uint8)(cap1 >> 8);
                sn_cam_mac[ep][4] = (uint8)(cap2 & 0xFFu);
                sn_cam_mac[ep][5] = (uint8)(cap2 >> 8);
            }
            sn_cam_en = (uint16)(sram_rd32(cdp + cnt * 16u) & 0xFFFFu);
            sn_update_filter();
            sn_regs[SN_CR] &= (uint16)~SN_CR_LCAM;
            sn_regs[SN_ISR] |= SN_ISR_LCD;
            sn_update_irq();
        }
        if (v & SN_CR_TXP) {
            sn_do_tx();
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
    if ((sn_regs[SN_CR] & SN_CR_RXEN) == 0u || (uptr->flags & UNIT_ATT) == 0)
        return SCPE_OK;

    while (n++ < 8u) {
        ETH_PACK pkt;
        if (eth_read(&sn_eth, &pkt, NULL) <= 0)
            break;
        if (!sn_deliver_rx(pkt.msg, pkt.len))
            break;
    }

    sim_activate_after(uptr, 2000);
    return SCPE_OK;
}

static t_stat sn_reset(DEVICE *dptr)
{
    (void)dptr;
    sim_cancel(&sn_unit);
    memset(sn_sram, 0, sizeof(sn_sram));
    memset(sn_regs, 0, sizeof(sn_regs));
    memset(sn_cam_mac, 0, sizeof(sn_cam_mac));
    sn_board_csr = 0;
    sn_cam_en = 0;
    sn_rba_seq = 0;
    sn_pkt_seq = 0;
    sn_rba_loaded = FALSE;
    sn_cur_rba = 0;
    sn_cur_rba_rem = 0;
    sn_regs[SN_CR] = 0x0094u;
    news5000_sonic_irq_clr();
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
        sim_activate_after(uptr, 2000);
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
