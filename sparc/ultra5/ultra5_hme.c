/* ultra5_hme.c: Sun Happy Meal Ethernet (STP2002QFP / SUNW,hme) PCI Controller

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
     [STP2002QFP] Sun Microsystems, STP2002QFP Happy Meal PCI Ethernet User's Manual
     [DP83840]    National Semiconductor, DP83840A 10/100 Mb/s Ethernet Physical Layer Data Sheet
*/

#include "ultra5_defs.h"
#include "sim_ether.h"
#include "sim_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if SPARC_HAS_PTHREAD
#include <errno.h>
#include <pthread.h>
#include <time.h>
#endif

static void hme_deliver_rx(const uint8 *frame, uint32 flen);
#include "ultra5_nfsd.inc"
#include "sparc_clip.h"

#define HME_POLL_INTERVAL   5000
#define HME_BACKOFF_MIN_NS  1000000L   /* 1 ms active RX poll */
#define HME_BACKOFF_MAX_NS  20000000L  /* 20 ms idle RX poll cap */
#define HME_SYNC_MIN_US     1000u      /* 1 ms sync fallback min */
#define HME_SYNC_MAX_US     20000u     /* 20 ms sync fallback max */

/* Global Status / Interrupt bits */
#define HME_STAT_GOTFRAME   0x00000001u
#define HME_STAT_SENTFRAME  0x00000100u
#define HME_STAT_RXTOHOST   0x00010000u
#define HME_STAT_HOSTTOTX   0x01000000u
#define HME_STAT_TXALL      0x02000000u

/* Descriptor bits */
#define HME_DESC_OWN        0x80000000u
#define HME_TXD_SOP         0x40000000u
#define HME_TXD_EOP         0x20000000u
#define HME_TXD_CSENABLE    0x10000000u

static struct {
    ETH_DEV  eth;
    ETH_MAC  mac;
    t_bool   mac_set;
    t_bool   attached;

    uint32   glob_cfg;
    uint32   glob_status;
    uint32   glob_mask;

    uint32   etx[16];
    uint32   erx[16];
    uint32   bmac[256];
    uint32   mif[8];

    uint32   tx_idx;
    uint32   rx_idx;

    uint16   phy_regs[32];

    /* IEEE 802.3 Clause 22 MDIO bit-bang state */
    uint32   bb_prev_clk;
    uint32   bb_ones;
    uint32   bb_bit;
    uint32   bb_shift_in;
    uint16   bb_shift_out;
    uint32   bb_op;
    uint32   bb_phyad;
    uint32   bb_regad;
    t_bool   bb_active;
} hme;

static t_stat hme_svc(UNIT *uptr);
static t_stat hme_reset(DEVICE *dptr);
static int hme_use_sync(void);
static void hme_rx_start(void);
static t_stat hme_attach(UNIT *uptr, CONST char *cptr);
static t_stat hme_detach(UNIT *uptr);
static t_stat hme_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat hme_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static const char *hme_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_NET_DESC;
}

static MTAB hme_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "MAC", "MAC=xx:xx:xx:xx:xx:xx",
      &hme_set_mac, &hme_show_mac, NULL, "Set/display MAC address" },
    { MTAB_XTD | MTAB_VDV, 0, SPARC_MACH_NET_DESC, NULL, NULL, NULL, NULL,
      "Display network configuration" },
    { 0 }
};

UNIT hme_unit = { UDATA(&hme_svc, UNIT_IDLE | UNIT_ATTABLE, 0) };
DEVICE hme_dev = {
    "HME", &hme_unit, NULL, hme_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &hme_reset,
    NULL, &hme_attach, &hme_detach, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &hme_description
};

static t_bool hme_trace(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SPARC_HME_TRACE");
        cached = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    return cached ? TRUE : FALSE;
}

static uint32 bswap32(uint32 v)
{
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
           ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
}

static uint16 bswap16(uint16 v)
{
    return (uint16)(((v & 0xFFu) << 8) | ((v >> 8) & 0xFFu));
}

static uint32 hme_rd_desc32(const uint8 *p)
{
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    /* [STP2002QFP] SBus HME descriptors are big-endian. */
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | (uint32)p[3];
#else
    return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
#endif
}

static void hme_wr_desc32(uint8 *p, uint32 v)
{
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    /* [STP2002QFP] SBus HME descriptors are big-endian. */
    p[0] = (uint8)((v >> 24) & 0xFFu);
    p[1] = (uint8)((v >> 16) & 0xFFu);
    p[2] = (uint8)((v >> 8) & 0xFFu);
    p[3] = (uint8)(v & 0xFFu);
#else
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
#endif
}

#if SPARC_HAS_PTHREAD
static pthread_mutex_t hme_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  hme_cond = PTHREAD_COND_INITIALIZER;
static pthread_t       hme_rx_thread;
static t_bool          hme_rx_started = FALSE;
static t_bool          hme_rx_stop = FALSE;
static t_bool          hme_atexit_reg = FALSE;
static long            hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
static uint32          hme_kick_seq = 0u;
static t_bool          hme_rx_parked = FALSE;
static t_bool          hme_rx_capped = FALSE;
static void hme_lock_acquire(void) { pthread_mutex_lock(&hme_lock); }
static void hme_lock_release(void) { pthread_mutex_unlock(&hme_lock); }
#else
static void hme_lock_acquire(void) {}
static void hme_lock_release(void) {}
#endif

static uint32 hme_sync_backoff_us = HME_SYNC_MIN_US;

static long hme_next_backoff_ns(long cur_ns)
{
    if (cur_ns < 2000000L) return 2000000L;
    if (cur_ns < 4000000L) return 4000000L;
    if (cur_ns < 8000000L) return 8000000L;
    return HME_BACKOFF_MAX_NS;
}

static uint32 hme_next_backoff_us(uint32 cur_us)
{
    if (cur_us < 2000u) return 2000u;
    if (cur_us < 4000u) return 4000u;
    if (cur_us < 8000u) return 8000u;
    return HME_SYNC_MAX_US;
}

static void hme_rx_kick_tx(void)
{
#if SPARC_HAS_PTHREAD
    pthread_mutex_lock(&hme_lock);
    hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
    hme_rx_capped = FALSE;
    hme_kick_seq++;
    if (hme_rx_started)
        pthread_cond_signal(&hme_cond);
    pthread_mutex_unlock(&hme_lock);
#endif
    hme_sync_backoff_us = HME_SYNC_MIN_US;
    if (hme_use_sync() && hme.attached && (hme.erx[0] & 1u))
        sim_activate_after_abs(&hme_unit, HME_SYNC_MIN_US);
}

static void hme_update_irq(void)
{
    t_bool lvl = (hme.glob_status & ~hme.glob_mask) != 0u;
    ultra5_set_irq(U5_INO_HME, lvl);
}

static void hme_init_phy(void)
{
    memset(hme.phy_regs, 0, sizeof(hme.phy_regs));
    hme.phy_regs[0] = 0x3100u; /* BMCR: 100Mbps, AN enable, Full Duplex */
    hme.phy_regs[1] = 0x786Du; /* BMSR: 100FD/HD, 10FD/HD, AN complete, Link UP */
    hme.phy_regs[2] = 0x2000u; /* PHYIDR1: National Semiconductor */
    hme.phy_regs[3] = 0x5C01u; /* PHYIDR2: DP83840A */
    hme.phy_regs[4] = 0x01E1u; /* ANAR */
    hme.phy_regs[5] = 0x41E1u; /* ANLPAR */
    hme.phy_regs[6] = 0x0001u; /* ANER */
}

static uint16 hme_phy_read(uint32 phyad, uint32 regad)
{
    if (phyad != 1u || regad >= 32u)
        return 0xFFFFu;
    return hme.phy_regs[regad];
}

static void hme_phy_write(uint32 phyad, uint32 regad, uint16 val)
{
    if (phyad != 1u || regad >= 32u)
        return;
    if (regad == 0u) {
        if (val & 0x8000u) {
            hme_init_phy();
            return;
        }
        hme.phy_regs[0] = val & ~0x0200u; /* self-clear restart AN */
    } else if (regad == 4u) {
        hme.phy_regs[4] = val;
    }
}

static void hme_apply_filter(void)
{
    if (!hme.attached)
        return;
    {
        uint32 rx_cfg = hme.bmac[0x30Cu >> 2];
        t_bool promisc = (rx_cfg & 0x40u) != 0u;
        t_bool all_multi = (rx_cfg & 0x400u) != 0u;
        eth_filter(&hme.eth, 1, &hme.mac, all_multi ? 1 : 0, promisc ? 1 : 0);
    }
}

static uint16 hme_ones_comp_sum(const uint8 *buf, uint32 len)
{
    uint32 sum = 0;
    uint32 i;
    for (i = 0; i + 1u < len; i += 2u)
        sum += ((uint32)buf[i] << 8) | buf[i + 1u];
    if (i < len)
        sum += (uint32)buf[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16)sum;
}

static void hme_deliver_rx_locked(const uint8 *data, uint32 len)
{
    uint32 erx_cfg = hme.erx[0];
    uint32 erx_ring = hme.erx[1];
    uint32 ring_size = 32u << ((erx_cfg >> 9) & 3u);
    uint32 rx_off = (erx_cfg >> 3) & 7u;
    uint32 cs_start = ((erx_cfg >> 16) & 0x7Fu) * 2u;
    uint8 des_raw[8];
    uint32 flags, daddr, csum = 0;
    uint8 frame[16384];
    uint32 flen = len;

    if (!(erx_cfg & 1u) || erx_ring == 0u)
        return;
    if (flen > sizeof(frame))
        flen = sizeof(frame);
    memcpy(frame, data, flen);
    if (flen < 60u) {
        memset(frame + flen, 0, 60u - flen);
        flen = 60u;
    }

    if (!ultra5_dma_copy_from_guest(erx_ring + hme.rx_idx * 8u, des_raw, 8u))
        return;
    flags = hme_rd_desc32(des_raw);
    daddr = hme_rd_desc32(des_raw + 4);
    if (!(flags & HME_DESC_OWN))
        return;
    {
        uint32 buf_sz = (flags >> 16) & 0x3FFFu;
        if (buf_sz == 0u || flen + rx_off > buf_sz)
            return;
    }

    if (!ultra5_dma_copy_to_guest(daddr + rx_off, frame, flen))
        return;

    if (cs_start < flen)
        csum = hme_ones_comp_sum(frame + cs_start, flen - cs_start);

    hme_wr_desc32(des_raw, ((flen & 0x3FFFu) << 16) | (csum & 0xFFFFu));
    ultra5_dma_copy_to_guest(erx_ring + hme.rx_idx * 8u, des_raw, 4u);

    hme.rx_idx = (hme.rx_idx + 1u) % ring_size;
    hme.glob_status |= HME_STAT_RXTOHOST | HME_STAT_GOTFRAME;
    hme_update_irq();
}

static void hme_deliver_rx(const uint8 *data, uint32 len)
{
    hme_lock_acquire();
    hme_deliver_rx_locked(data, len);
    hme_lock_release();
}

static void hme_process_tx(void)
{
    uint32 etx_cfg = hme.etx[1];
    uint32 etx_ring = hme.etx[2];
    uint32 ring_size = ((hme.etx[0x2Cu >> 2] & 0xFu) + 1u) * 16u;
    uint8 pkt_buf[16384];
    uint32 pkt_len = 0;
    t_bool in_pkt = FALSE;
    t_bool cs_en = FALSE;
    uint32 cs_start = 0, cs_stuff = 0;
    uint32 count = 0;

    if (!(etx_cfg & 1u) || etx_ring == 0u)
        return;

    while (count < ring_size) {
        uint8 des_raw[8];
        uint32 flags, daddr, seg_len;
        if (!ultra5_dma_copy_from_guest(etx_ring + hme.tx_idx * 8u, des_raw, 8u))
            break;
        flags = hme_rd_desc32(des_raw);
        daddr = hme_rd_desc32(des_raw + 4);
        if (!(flags & HME_DESC_OWN))
            break;

        seg_len = flags & 0x3FFFu;
        if (flags & HME_TXD_SOP) {
            pkt_len = 0;
            in_pkt = TRUE;
            cs_en = (flags & HME_TXD_CSENABLE) != 0u;
            cs_start = (flags >> 14) & 0x3Fu;
            cs_stuff = (flags >> 20) & 0xFFu;
        }
        if (in_pkt && seg_len > 0u && pkt_len + seg_len <= sizeof(pkt_buf)) {
            ultra5_dma_copy_from_guest(daddr, pkt_buf + pkt_len, seg_len);
            pkt_len += seg_len;
        }

        hme_wr_desc32(des_raw, flags & ~HME_DESC_OWN);
        ultra5_dma_copy_to_guest(etx_ring + hme.tx_idx * 8u, des_raw, 4u);
        hme.tx_idx = (hme.tx_idx + 1u) % ring_size;
        count++;

        if (in_pkt && (flags & HME_TXD_EOP)) {
            in_pkt = FALSE;
            if (cs_en && cs_start < pkt_len && cs_stuff + 1u < pkt_len) {
                uint16 csum = (uint16)(~hme_ones_comp_sum(pkt_buf + cs_start, pkt_len - cs_start));
                pkt_buf[cs_stuff] = (uint8)(csum >> 8);
                pkt_buf[cs_stuff + 1u] = (uint8)(csum & 0xFFu);
            }
            if (pkt_len < 60u) {
                memset(pkt_buf + pkt_len, 0, 60u - pkt_len);
                pkt_len = 60u;
            }
            if (hme_trace()) {
                fprintf(stderr, "[HME] TX len=%u dst=%02x:%02x:%02x:%02x:%02x:%02x\n",
                        pkt_len, pkt_buf[0], pkt_buf[1], pkt_buf[2], pkt_buf[3], pkt_buf[4], pkt_buf[5]);
            }
            if ((hme.bmac[0] & 0x02u) || (hme.phy_regs[0] & 0x4000u)) {
                hme_deliver_rx(pkt_buf, pkt_len);
            } else if (ultra5_nfsd_handle_tx(pkt_buf, pkt_len, hme_deliver_rx)) {
                /* Handled locally by clean-room HOSTFS NFSv2 responder on 10.0.2.2 */
            } else if (sparc_clip_handle_tx(pkt_buf, pkt_len, hme_deliver_rx)) {
                /* Handled locally by clean-room SIMHCLIP v1 responder on 10.0.2.2:19520 */
            } else if (hme.attached) {
                ETH_PACK pkt;
                if (pkt_len <= sizeof(pkt.msg)) {
                    memset(&pkt, 0, sizeof(pkt));
                    memcpy(pkt.msg, pkt_buf, pkt_len);
                    pkt.len = pkt_len;
                    eth_write(&hme.eth, &pkt, NULL);
                } else if (hme_trace()) {
                    fprintf(stderr, "[HME] TX drop oversized frame len=%u (max=%u)\n",
                            pkt_len, (unsigned)sizeof(pkt.msg));
                }
            }
            hme_rx_kick_tx();
            hme_lock_acquire();
            hme.glob_status |= HME_STAT_TXALL | HME_STAT_HOSTTOTX | HME_STAT_SENTFRAME;
            hme_update_irq();
            hme_lock_release();
        }
    }
}

static void hme_bb_step(void)
{
    uint32 clk = hme.mif[0] & 1u;
    uint32 din = hme.mif[1] & 1u;
    uint32 oen = hme.mif[2] & 1u;
    if (clk && !hme.bb_prev_clk) {
        if (!hme.bb_active) {
            if (oen && din) {
                hme.bb_ones++;
            } else if (oen && !din && hme.bb_ones >= 32u) {
                hme.bb_active = TRUE;
                hme.bb_bit = 1u;
                hme.bb_shift_in = 0u;
                hme.bb_ones = 0u;
            } else {
                hme.bb_ones = 0u;
            }
        } else {
            hme.bb_bit++;
            if (hme.bb_bit <= 14u) {
                hme.bb_shift_in = (hme.bb_shift_in << 1) | din;
                if (hme.bb_bit == 14u) {
                    hme.bb_op = (hme.bb_shift_in >> 10) & 3u;
                    hme.bb_phyad = (hme.bb_shift_in >> 5) & 0x1Fu;
                    hme.bb_regad = hme.bb_shift_in & 0x1Fu;
                    if (hme.bb_op == 2u)
                        hme.bb_shift_out = hme_phy_read(hme.bb_phyad, hme.bb_regad);
                }
            } else if (hme.bb_bit <= 16u) {
                /* Turnaround bits */
            } else if (hme.bb_bit <= 32u) {
                uint32 dbit = 32u - hme.bb_bit;
                if (hme.bb_op == 2u) {
                    hme.mif[1] = (hme.bb_shift_out >> dbit) & 1u;
                } else if (hme.bb_op == 1u) {
                    hme.bb_shift_in = (hme.bb_shift_in << 1) | din;
                    if (hme.bb_bit == 32u)
                        hme_phy_write(hme.bb_phyad, hme.bb_regad, (uint16)(hme.bb_shift_in & 0xFFFFu));
                }
                if (hme.bb_bit == 32u) {
                    hme.bb_active = FALSE;
                    hme.bb_ones = 0u;
                }
            }
        }
    }
    hme.bb_prev_clk = clk;
}

static uint32 hme_reg_read(uint32 off)
{
    if (off < 0x2000u) {
        switch (off) {
        case 0x0000: return 0u;
        case 0x0004: return hme.glob_cfg;
        case 0x0100: {
            uint32 s;
            hme_lock_acquire();
            s = hme.glob_status;
            hme.glob_status = 0u;
            hme_update_irq();
            hme_lock_release();
            return s;
        }
        case 0x0104: {
            uint32 m;
            hme_lock_acquire();
            m = hme.glob_mask;
            hme_lock_release();
            return m;
        }
        default:     return 0u;
        }
    }
    if (off >= 0x2000u && off < 0x2040u)
        return hme.etx[(off - 0x2000u) >> 2];
    if (off >= 0x4000u && off < 0x4040u) {
        uint32 v;
        hme_lock_acquire();
        v = hme.erx[(off - 0x4000u) >> 2];
        hme_lock_release();
        return v;
    }
    if (off >= 0x6000u && off < 0x6400u)
        return hme.bmac[(off - 0x6000u) >> 2];
    if (off >= 0x7000u && off < 0x7020u) {
        uint32 idx = (off - 0x7000u) >> 2;
        if (idx == 4u)
            return hme.mif[4] | 0x00000100u; /* MDI0 internal transceiver present */
        if (idx == 6u) {
            uint32 cfg = hme.mif[3];
            uint8 phyad = (uint8)((cfg >> 10) & 0x1Fu);
            uint8 regad = (uint8)((cfg >> 5) & 0x1Fu);
            return ((uint32)hme_phy_read(phyad, regad) << 16);
        }
        return hme.mif[idx];
    }
    return 0u;
}

static void hme_reg_write(uint32 off, uint32 val)
{
    if (hme_trace()) {
        static uint32 wcnt = 0;
        if (wcnt < 200u &&
            (off == 0x0000u || off == 0x0104u || off == 0x2004u || off == 0x2008u ||
             off == 0x4000u || off == 0x4004u || off == 0x620Cu || off == 0x630Cu ||
             off == 0x700Cu || off == 0x7010u)) {
            wcnt++;
            fprintf(stderr, "[HME] W off=0x%04x val=0x%08x\n", off, val);
        }
    }
    if (off < 0x2000u) {
        switch (off) {
        case 0x0000:
            hme_lock_acquire();
            if (val & 1u) hme.tx_idx = 0u;
            if (val & 2u) hme.rx_idx = 0u;
            hme_lock_release();
            break;
        case 0x0004:
            hme.glob_cfg = val;
            break;
        case 0x0104:
            hme_lock_acquire();
            hme.glob_mask = val;
            hme_update_irq();
            hme_lock_release();
            break;
        default:
            break;
        }
        return;
    }
    if (off >= 0x2000u && off < 0x2040u) {
        uint32 idx = (off - 0x2000u) >> 2;
        hme.etx[idx] = val;
        if (off == 0x2000u && (val & 1u))
            hme_process_tx();
        return;
    }
    if (off >= 0x4000u && off < 0x4040u) {
        uint32 idx = (off - 0x4000u) >> 2;
        uint32 prev;
        t_bool att;
        hme_lock_acquire();
        prev = hme.erx[idx];
        hme.erx[idx] = val;
        att = hme.attached;
#if SPARC_HAS_PTHREAD
        if (off == 0x4000u && !(prev & 1u) && (val & 1u)) {
            hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
            hme_rx_capped = FALSE;
            hme_kick_seq++;
            if (hme_rx_started)
                pthread_cond_signal(&hme_cond);
        }
#endif
        hme_lock_release();
        if (off == 0x4000u && !(prev & 1u) && (val & 1u)) {
            hme_sync_backoff_us = HME_SYNC_MIN_US;
            if (hme_use_sync())
                sim_activate_after_abs(&hme_unit, ultra5_periph_sleep_enabled() ? HME_SYNC_MIN_US : HME_POLL_INTERVAL);
            else if (att)
                hme_rx_start();
        }
        return;
    }
    if (off >= 0x6000u && off < 0x6400u) {
        uint32 idx = (off - 0x6000u) >> 2;
        if (off == 0x6208u || off == 0x6308u) {
            hme.bmac[idx] = 0u;
            return;
        }
        hme.bmac[idx] = val;
        if (off == 0x630Cu)
            hme_apply_filter();
        return;
    }
    if (off >= 0x7000u && off < 0x7020u) {
        uint32 idx = (off - 0x7000u) >> 2;
        hme.mif[idx] = val;
        if (idx <= 2u) {
            hme_bb_step();
        } else if (idx == 3u) {
            uint32 op = (val >> 28) & 3u;
            uint32 phyad = (val >> 23) & 0x1Fu;
            uint32 regad = (val >> 18) & 0x1Fu;
            if (op == 2u) {
                uint16 r = hme_phy_read(phyad, regad);
                hme.mif[3] = (val & ~0xFFFFu) | 0x00010000u | r;
            } else if (op == 1u) {
                hme_phy_write(phyad, regad, (uint16)(val & 0xFFFFu));
                hme.mif[3] = val | 0x00010000u;
            }
        }
    }
}

t_uint64 ultra5_hme_read(uint32 off, uint32 size)
{
    uint32 v = hme_reg_read(off & ~3u);
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    /* [STP2002QFP] SBus HME registers are big-endian (native SPARC order). */
    if (size == 4u)
        return (t_uint64)v;
    if (size == 2u)
        return (t_uint64)((v >> ((2u - (off & 2u)) * 8u)) & 0xFFFFu);
    return (t_uint64)((v >> ((3u - (off & 3u)) * 8u)) & 0xFFu);
#else
    if (size == 4u)
        return (t_uint64)bswap32(v);
    if (size == 2u) {
        uint16 h = (uint16)((v >> ((off & 2u) * 8u)) & 0xFFFFu);
        return (t_uint64)bswap16(h);
    }
    return (t_uint64)((v >> ((off & 3u) * 8u)) & 0xFFu);
#endif
}

void ultra5_hme_write(uint32 off, uint32 size, t_uint64 val)
{
    uint32 v;
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    /* [STP2002QFP] SBus HME registers are big-endian (native SPARC order). */
    if (size == 4u)
        v = (uint32)val;
    else if (size == 2u)
        v = (uint32)(val & 0xFFFFu);
    else
        v = (uint32)(val & 0xFFu);
#else
    if (size == 4u)
        v = bswap32((uint32)val);
    else if (size == 2u)
        v = (uint32)bswap16((uint16)val);
    else
        v = (uint32)(val & 0xFFu);
#endif
    hme_reg_write(off & ~3u, v);
}

#if SPARC_HAS_PTHREAD
static void *hme_rx_worker(void *arg)
{
    (void)arg;
    for (;;) {
        ETH_PACK pkt;
        struct timespec ts;
        t_bool active;
        t_bool sleep_en = ultra5_periph_sleep_enabled();
        uint32 seen_seq;
        long wait_ns;
        int wrc = 0;

        pthread_mutex_lock(&hme_lock);
        if (hme_rx_stop) {
            pthread_mutex_unlock(&hme_lock);
            break;
        }
        seen_seq = hme_kick_seq;
#if SPARC_MACH_BUS == SPARC_BUS_SBUS && !SPARC_MACH_HAS_HME
        active = hme.attached;
        pthread_mutex_unlock(&hme_lock);
        if (active)
            active = sbus_le_rx_active();
        pthread_mutex_lock(&hme_lock);
        if (hme_rx_stop) {
            pthread_mutex_unlock(&hme_lock);
            break;
        }
        active = active && hme.attached;
#else
        active = (hme.attached && (hme.erx[0] & 1u) != 0u);
#endif

        if (!active) {
            hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
            hme_rx_capped = FALSE;
            if (sleep_en) {
                if (!hme_rx_parked) {
                    hme_rx_parked = TRUE;
                    if (ultra5_sleep_trace_enabled())
                        fprintf(stderr, "[SLEEP] HME active -> parked (0 wakeups/s)\n");
                }
                if (hme_kick_seq == seen_seq)
                    pthread_cond_wait(&hme_cond, &hme_lock);
            } else {
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 2000000L; /* legacy 2 ms fixed poll */
                if (ts.tv_nsec >= 1000000000L) {
                    ts.tv_sec += 1;
                    ts.tv_nsec -= 1000000000L;
                }
                if (hme_kick_seq == seen_seq)
                    pthread_cond_timedwait(&hme_cond, &hme_lock, &ts);
            }
            pthread_mutex_unlock(&hme_lock);
            continue;
        }

        if (hme_rx_parked) {
            hme_rx_parked = FALSE;
            if (ultra5_sleep_trace_enabled())
                fprintf(stderr, "[SLEEP] HME parked -> active (1ms)\n");
        }
        wait_ns = sleep_en ? hme_rx_backoff_ns : 2000000L;
        pthread_mutex_unlock(&hme_lock);

        if (eth_read(&hme.eth, &pkt, NULL) > 0) {
#if SPARC_MACH_BUS == SPARC_BUS_SBUS && !SPARC_MACH_HAS_HME
            t_bool ok;
            pthread_mutex_lock(&hme_lock);
            ok = (!hme_rx_stop && hme.attached);
            hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
            hme_rx_capped = FALSE;
            pthread_mutex_unlock(&hme_lock);
            if (ok) {
                if (hme_trace()) {
                    fprintf(stderr, "[LE] RX len=%u dst=%02x:%02x:%02x:%02x:%02x:%02x\n",
                            pkt.len, pkt.msg[0], pkt.msg[1], pkt.msg[2], pkt.msg[3], pkt.msg[4], pkt.msg[5]);
                }
                sbus_le_deliver_rx(pkt.msg, pkt.len);
            }
#else
            pthread_mutex_lock(&hme_lock);
            hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
            hme_rx_capped = FALSE;
            if (!hme_rx_stop && hme.attached && (hme.erx[0] & 1u)) {
                if (hme_trace()) {
                    fprintf(stderr, "[HME] RX len=%u dst=%02x:%02x:%02x:%02x:%02x:%02x\n",
                            pkt.len, pkt.msg[0], pkt.msg[1], pkt.msg[2], pkt.msg[3], pkt.msg[4], pkt.msg[5]);
                }
                hme_deliver_rx_locked(pkt.msg, pkt.len);
            }
            pthread_mutex_unlock(&hme_lock);
#endif
            continue;
        }

        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += wait_ns;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_mutex_lock(&hme_lock);
        if (!hme_rx_stop && hme.attached && hme_kick_seq == seen_seq)
            wrc = pthread_cond_timedwait(&hme_cond, &hme_lock, &ts);
        if (sleep_en && wrc == ETIMEDOUT && hme_kick_seq == seen_seq) {
            long next_ns = hme_next_backoff_ns(hme_rx_backoff_ns);
            if (next_ns != hme_rx_backoff_ns) {
                hme_rx_backoff_ns = next_ns;
                if (next_ns >= HME_BACKOFF_MAX_NS && !hme_rx_capped) {
                    hme_rx_capped = TRUE;
                    if (ultra5_sleep_trace_enabled())
                        fprintf(stderr, "[SLEEP] HME active -> backoff (20ms)\n");
                }
            }
        }
        pthread_mutex_unlock(&hme_lock);
    }
    return NULL;
}

static int hme_use_sync(void)
{
    static int sync_hme = -1;
    if (sync_hme < 0) {
        const char *env = getenv("SPARC_SYNC_HME");
        sync_hme = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    return sync_hme;
}

static void hme_rx_start(void)
{
    if (hme_use_sync())
        return;
    pthread_mutex_lock(&hme_lock);
    hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
    hme_rx_capped = FALSE;
    hme_kick_seq++;
    if (!hme_rx_started) {
        hme_rx_stop = FALSE;
        hme_rx_parked = FALSE;
        if (pthread_create(&hme_rx_thread, NULL, hme_rx_worker, NULL) == 0) {
            hme_rx_started = TRUE;
            if (!hme_atexit_reg) {
                atexit(ultra5_hme_quiesce);
                hme_atexit_reg = TRUE;
            }
        }
    } else {
        pthread_cond_signal(&hme_cond);
    }
    pthread_mutex_unlock(&hme_lock);
}

void ultra5_hme_quiesce(void)
{
    pthread_t th;
    t_bool need_join = FALSE;
    pthread_mutex_lock(&hme_lock);
    if (hme_rx_started) {
        hme_rx_stop = TRUE;
        pthread_cond_signal(&hme_cond);
        th = hme_rx_thread;
        hme_rx_started = FALSE;
        need_join = TRUE;
    }
    pthread_mutex_unlock(&hme_lock);
    if (need_join)
        pthread_join(th, NULL);
}
#else
static int hme_use_sync(void) { return 1; }
static void hme_rx_start(void) {}
void ultra5_hme_quiesce(void) {}
#endif

static t_stat hme_svc(UNIT *uptr)
{
    ETH_PACK pkt;
    int cnt = 0;

    if (!hme_use_sync())
        return SCPE_OK;
#if SPARC_MACH_BUS == SPARC_BUS_SBUS && !SPARC_MACH_HAS_HME
    if (!sbus_le_rx_active())
        return SCPE_OK;
    if (hme.attached) {
        while (cnt < 8 && eth_read(&hme.eth, &pkt, NULL) > 0) {
            if (hme_trace()) {
                fprintf(stderr, "[LE] RX len=%u dst=%02x:%02x:%02x:%02x:%02x:%02x\n",
                        pkt.len, pkt.msg[0], pkt.msg[1], pkt.msg[2], pkt.msg[3], pkt.msg[4], pkt.msg[5]);
            }
            sbus_le_deliver_rx(pkt.msg, pkt.len);
            cnt++;
        }
    }
#else
    if (!(hme.erx[0] & 1u))
        return SCPE_OK;
    if (hme.attached) {
        while (cnt < 8 && eth_read(&hme.eth, &pkt, NULL) > 0) {
            if (hme_trace()) {
                fprintf(stderr, "[HME] RX len=%u dst=%02x:%02x:%02x:%02x:%02x:%02x\n",
                        pkt.len, pkt.msg[0], pkt.msg[1], pkt.msg[2], pkt.msg[3], pkt.msg[4], pkt.msg[5]);
            }
            hme_deliver_rx(pkt.msg, pkt.len);
            cnt++;
        }
    }
#endif
    if (ultra5_periph_sleep_enabled()) {
        if (cnt > 0) {
            hme_sync_backoff_us = HME_SYNC_MIN_US;
        } else {
            hme_sync_backoff_us = hme_next_backoff_us(hme_sync_backoff_us);
        }
        sim_activate_after_abs(uptr, hme_sync_backoff_us);
    } else {
        if (cnt >= 8)
            sim_activate(uptr, HME_POLL_INTERVAL);
        else
            sim_clock_coschedule_tmr(uptr, TMR_CLK, 50);
    }
    return SCPE_OK;
}

#if SPARC_MACH_BUS == SPARC_BUS_SBUS && !SPARC_MACH_HAS_HME
void ultra5_net_tx_frame(const uint8 *pkt_buf, uint32 pkt_len)
{
    if (ultra5_nfsd_handle_tx(pkt_buf, pkt_len, sbus_le_deliver_rx))
        return;
    if (sparc_clip_handle_tx(pkt_buf, pkt_len, sbus_le_deliver_rx))
        return;
    if (hme.attached) {
        ETH_PACK pkt;
        if (pkt_len <= sizeof(pkt.msg)) {
            memset(&pkt, 0, sizeof(pkt));
            memcpy(pkt.msg, pkt_buf, pkt_len);
            pkt.len = pkt_len;
            eth_write(&hme.eth, &pkt, NULL);
        } else if (hme_trace()) {
            fprintf(stderr, "[LE] TX drop oversized frame len=%u (max=%u)\n",
                    pkt_len, (unsigned)sizeof(pkt.msg));
        }
    }
    hme_rx_kick_tx();
}

void ultra5_net_set_filter(const uint8 mac[6], t_bool promisc, t_bool all_multi)
{
    hme_lock_acquire();
    memcpy(hme.mac, mac, 6u);
    hme.mac_set = TRUE;
    if (hme.attached) {
        ETH_MAC macs[2];
        memcpy(macs[0], hme.mac, 6u);
        memset(macs[1], 0xFF, 6u);
        eth_filter(&hme.eth, 2, macs, all_multi ? 1 : 0, promisc ? 1 : 0);
    }
    hme_lock_release();
}

void ultra5_net_rx_kick(void)
{
    t_bool att;
    hme_lock_acquire();
    att = hme.attached;
#if SPARC_HAS_PTHREAD
    hme_rx_backoff_ns = HME_BACKOFF_MIN_NS;
    hme_rx_capped = FALSE;
    hme_kick_seq++;
    if (hme_rx_started)
        pthread_cond_signal(&hme_cond);
#endif
    hme_lock_release();
    hme_sync_backoff_us = HME_SYNC_MIN_US;
    if (hme_use_sync())
        sim_activate_after_abs(&hme_unit, ultra5_periph_sleep_enabled() ? HME_SYNC_MIN_US : HME_POLL_INTERVAL);
    else if (att)
        hme_rx_start();
}
#endif

static t_stat hme_reset(DEVICE *dptr)
{
    (void)dptr;
    ultra5_hme_quiesce();
    hme_lock_acquire();
    ultra5_set_irq(U5_INO_HME, FALSE);
    if (!hme.mac_set) {
        hme.mac[0] = 0x08u; hme.mac[1] = 0x00u; hme.mac[2] = 0x20u;
        hme.mac[3] = 0xAAu; hme.mac[4] = 0x55u; hme.mac[5] = SPARC_MACH_IDPROM_MAC5;
        hme.mac_set = TRUE;
    }
    hme.glob_cfg = 0u;
    hme.glob_status = 0u;
    hme.glob_mask = 0xFFFFFFFFu;
    memset(hme.etx, 0, sizeof(hme.etx));
    memset(hme.erx, 0, sizeof(hme.erx));
    memset(hme.bmac, 0, sizeof(hme.bmac));
    memset(hme.mif, 0, sizeof(hme.mif));
    hme.tx_idx = 0u;
    hme.rx_idx = 0u;
    hme.bb_prev_clk = 0u;
    hme.bb_ones = 0u;
    hme.bb_bit = 0u;
    hme.bb_active = FALSE;
    hme_init_phy();
    hme_lock_release();
#if SPARC_MACH_BUS == SPARC_BUS_SBUS && !SPARC_MACH_HAS_HME
    sbus_le_reset();
#endif
    sim_cancel(&hme_unit);
    return SCPE_OK;
}

static t_stat hme_attach(UNIT *uptr, CONST char *cptr)
{
    t_stat r;
    if (uptr->flags & UNIT_DIS)
        return SCPE_UDIS;
    r = eth_open(&hme.eth, cptr, &hme_dev, 1u);
    if (r != SCPE_OK)
        return r;
    uptr->filename = (char *)calloc(CBUFSIZE, sizeof(char));
    if (uptr->filename == NULL) {
        eth_close(&hme.eth);
        return SCPE_MEM;
    }
    strncpy(uptr->filename, cptr, CBUFSIZE - 1u);
    uptr->flags |= UNIT_ATT;
    hme.attached = TRUE;
    eth_setcrc(&hme.eth, 0);
    hme_apply_filter();
    hme_rx_start();
    return SCPE_OK;
}

static t_stat hme_detach(UNIT *uptr)
{
    if (!(uptr->flags & UNIT_ATT))
        return SCPE_OK;
    ultra5_hme_quiesce();
    eth_close(&hme.eth);
    hme.attached = FALSE;
    uptr->flags &= ~UNIT_ATT;
    free(uptr->filename);
    uptr->filename = NULL;
    return SCPE_OK;
}

static t_stat hme_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    ETH_MAC mac;
    t_stat r;
    (void)val; (void)desc;
    if (cptr == NULL)
        return SCPE_ARG;
    r = eth_mac_scan_ex(mac, cptr, uptr);
    if (r != SCPE_OK)
        return r;
    memcpy(hme.mac, mac, 6);
    hme.mac_set = TRUE;
    hme_apply_filter();
    return SCPE_OK;
}

static t_stat hme_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    char buf[32];
    (void)uptr; (void)val; (void)desc;
    eth_mac_fmt(hme.mac, buf);
    fprintf(st, "MAC=%s", buf);
    return SCPE_OK;
}
