/* mips_tc_lance.c: DEC PMAD-AA TURBOchannel Am7990 LANCE Ethernet (le1)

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
     [AM7990]  AMD Am7990 Local Area Network Controller for Ethernet (LANCE)
               Data Sheet.
     [PMADAA]  DEC PMAD-AA TURBOchannel Ethernet Module Functional Specification
               (128KB SRAM +0x000000, LANCE +0x100000, ESAR +0x1C0000,
                TC Option ROM +0x3C0000 "PMAD-AA ").
     [TCFW]    DEC TURBOchannel Firmware Specification (EK-TCFW-OM-001).
     [NETBSD]  NetBSD 11.x sys/dev/tc/if_le_tc.c (cross-check only).
*/

#include "mips_defs.h"
#include "mips_sleep.h"
#include "mips_nfsd.h"
#include "kn05/kn05_defs.h"
#include "sim_ether.h"

extern void mips_tc_irq_set(uint32 slot);
extern void mips_tc_irq_clr(uint32 slot);

#define LN1_CSR0_ERR    0x8000u
#define LN1_CSR0_BABL   0x4000u
#define LN1_CSR0_CERR   0x2000u
#define LN1_CSR0_MISS   0x1000u
#define LN1_CSR0_MERR   0x0800u
#define LN1_CSR0_RINT   0x0400u
#define LN1_CSR0_TINT   0x0200u
#define LN1_CSR0_IDON   0x0100u
#define LN1_CSR0_INTR   0x0080u
#define LN1_CSR0_INEA   0x0040u
#define LN1_CSR0_RXON   0x0020u
#define LN1_CSR0_TXON   0x0010u
#define LN1_CSR0_TDMD   0x0008u
#define LN1_CSR0_STOP   0x0004u
#define LN1_CSR0_STRT   0x0002u
#define LN1_CSR0_INIT   0x0001u

#define LN1_MD1_OWN     0x8000u
#define LN1_MD1_ERR     0x4000u
#define LN1_MD1_STP     0x0200u
#define LN1_MD1_ENP     0x0100u

#define PMAD_SRAM_SIZE  (128u * 1024u)

static uint16 ln1_rap = 0;
static uint16 ln1_csr[4] = { LN1_CSR0_STOP, 0, 0, 0 };
static uint16 ln1_mode = 0;
static uint8  ln1_mac[6] = { 0x08, 0x00, 0x2B, 0x59, 0x01, 0x01 };

const uint8 *mips_tc_lance_get_mac(void)
{
    return ln1_mac;
}
static uint8  pmad1_sram[PMAD_SRAM_SIZE];
static uint32 ln1_rx_ring = 0;
static uint32 ln1_rx_len = 0;
static uint32 ln1_rx_idx = 0;
static uint32 ln1_tx_ring = 0;
static uint32 ln1_tx_len = 0;
static uint32 ln1_tx_idx = 0;
static uint32 ln1_tc_slot = 1u;

static ETH_DEV ln1_eth;

static t_stat ln1_svc(UNIT *uptr);
static t_stat ln1_reset(DEVICE *dptr);
static t_stat ln1_attach(UNIT *uptr, CONST char *cptr);
static t_stat ln1_detach(UNIT *uptr);

extern DEVICE ln1_dev;
static UNIT ln1_unit = { UDATA(&ln1_svc, UNIT_ATTABLE | UNIT_IDLE, 0), 10000 };
static uint32 ln1_poll_us = MIPS_SLEEP_NIC_MIN_US;

static void ln1_kick_poll(void)
{
    ln1_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if (!(ln1_dev.flags & DEV_DIS) && (ln1_unit.flags & UNIT_ATT) && (ln1_csr[0] & LN1_CSR0_RXON)) {
        sim_cancel(&ln1_unit);
        sim_activate_after(&ln1_unit, MIPS_SLEEP_NIC_MIN_US);
    }
}

static REG ln1_reg[] = {
    { HRDATA(RAP, ln1_rap, 16) },
    { HRDATA(CSR0, ln1_csr[0], 16) },
    { HRDATA(CSR1, ln1_csr[1], 16) },
    { HRDATA(CSR2, ln1_csr[2], 16) },
    { HRDATA(CSR3, ln1_csr[3], 16) },
    { DRDATA(SLOT, ln1_tc_slot, 32) },
    { NULL }
};

static t_stat ln1_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    ETH_MAC mac;
    (void)uptr; (void)val; (void)desc;
    if (!cptr || eth_mac_scan(mac, cptr) != SCPE_OK)
        return SCPE_ARG;
    memcpy(ln1_mac, mac, 6);
    return SCPE_OK;
}

static t_stat ln1_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    char buf[24];
    (void)uptr; (void)val; (void)desc;
    eth_mac_fmt(ln1_mac, buf);
    fprintf(st, "MAC=%s", buf);
    return SCPE_OK;
}

static const char *ln1_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC PMAD-AA (54-19882-01) TURBOchannel Am7990 LANCE 10Mb Ethernet (le1, 128KB SRAM, S/N KA21048912)";
}

static MTAB ln1_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC PMAD-AA (54-19882-01) TURBOchannel Am7990 LANCE 10Mb Ethernet (S/N KA21048912)", NULL,
      NULL, NULL, NULL, "Display PMAD-AA LANCE controller" },
    { MTAB_XTD | MTAB_VDV, 0, "MAC", "MAC=xx:xx:xx:xx:xx:xx",
      &ln1_set_mac, &ln1_show_mac, NULL, "MAC address" },
    { MTAB_XTD | MTAB_VDV | MTAB_NMO, 0, "ETH", NULL,
      NULL, &eth_show, (void *)&ln1_eth, "Display Ethernet devices" },
    { 0 }
};

static DEBTAB ln1_debug[] = {
    { "REG", 0x0001, "Register accesses" },
    { "PKT", 0x0002, "Packet TX/RX" },
    { 0 }
};

DEVICE ln1_dev = {
    "LN1", &ln1_unit, ln1_reg, ln1_mod,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &ln1_reset,
    NULL, &ln1_attach, &ln1_detach,
    NULL, DEV_DISABLE | DEV_DIS | DEV_DEBUG | DEV_ETHER, 0, ln1_debug,
    NULL, NULL, NULL, &eth_attach_help, NULL, &ln1_description
};

static void ln1_update_irq(void)
{
    uint16 intr_bits = LN1_CSR0_BABL | LN1_CSR0_CERR | LN1_CSR0_MISS |
                       LN1_CSR0_MERR | LN1_CSR0_RINT | LN1_CSR0_TINT | LN1_CSR0_IDON;
    if (ln1_csr[0] & (LN1_CSR0_BABL | LN1_CSR0_CERR | LN1_CSR0_MISS | LN1_CSR0_MERR))
        ln1_csr[0] |= LN1_CSR0_ERR;
    else
        ln1_csr[0] &= ~LN1_CSR0_ERR;

    if (ln1_csr[0] & intr_bits)
        ln1_csr[0] |= LN1_CSR0_INTR;
    else
        ln1_csr[0] &= ~LN1_CSR0_INTR;

    if ((ln1_csr[0] & LN1_CSR0_INTR) && (ln1_csr[0] & LN1_CSR0_INEA))
        mips_tc_irq_set(ln1_tc_slot);
    else
        mips_tc_irq_clr(ln1_tc_slot);
}

static void ln1_sram_read(uint32 laddr, uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++)
        buf[i] = pmad1_sram[(laddr + i) & (PMAD_SRAM_SIZE - 1u)];
}

static void ln1_sram_write(uint32 laddr, const uint8 *buf, uint32 len)
{
    uint32 i;
    for (i = 0; i < len; i++)
        pmad1_sram[(laddr + i) & (PMAD_SRAM_SIZE - 1u)] = buf[i];
}

static uint16 ln1_sram_r16(uint32 laddr)
{
    uint8 b[2];
    ln1_sram_read(laddr, b, 2);
    return (uint16)b[0] | ((uint16)b[1] << 8);
}

static void ln1_sram_w16(uint32 laddr, uint16 val)
{
    uint8 b[2];
    b[0] = (uint8)(val & 0xFFu);
    b[1] = (uint8)((val >> 8) & 0xFFu);
    ln1_sram_write(laddr, b, 2);
}

static void ln1_do_init(void)
{
    uint32 iba = ((uint32)ln1_csr[2] << 16) | (uint32)ln1_csr[1];
    uint16 rdra_lo, rdra_hi, tdra_lo, tdra_hi;
    uint32 rlen_code, tlen_code;

    ln1_mode = ln1_sram_r16(iba + 0);
    /* [AM7990]: Honor logical physical address (PADR) from init block */
    ln1_sram_read(iba + 2, ln1_mac, 6);
    rdra_lo  = ln1_sram_r16(iba + 16);
    rdra_hi  = ln1_sram_r16(iba + 18);
    tdra_lo  = ln1_sram_r16(iba + 20);
    tdra_hi  = ln1_sram_r16(iba + 22);

    ln1_rx_ring = (((uint32)(rdra_hi & 0xFFu) << 16) | rdra_lo) & ~7u;
    ln1_tx_ring = (((uint32)(tdra_hi & 0xFFu) << 16) | tdra_lo) & ~7u;
    rlen_code = (rdra_hi >> 13) & 7u;
    tlen_code = (tdra_hi >> 13) & 7u;
    ln1_rx_len = 1u << rlen_code;
    ln1_tx_len = 1u << tlen_code;
    ln1_rx_idx = 0;
    ln1_tx_idx = 0;

    if (ln1_unit.flags & UNIT_ATT) {
        ETH_MAC macs[2];
        memcpy(macs[0], ln1_mac, 6);
        memset(macs[1], 0xFF, 6);
        eth_filter(&ln1_eth, 2, macs, TRUE, (ln1_mode & 0x8000u) != 0);
    }

    ln1_csr[0] |= LN1_CSR0_IDON;
    if (ln1_csr[0] & LN1_CSR0_STRT) {
        ln1_csr[0] |= LN1_CSR0_RXON | LN1_CSR0_TXON;
        ln1_csr[0] &= ~LN1_CSR0_STOP;
    }
    ln1_update_irq();
}

static void ln1_deliver_rx(const uint8 *data, uint32 len)
{
    uint32 daddr, baddr, max_len, frame_len, wire_len, copy_len, msg_len;
    uint16 rmd0, rmd1, rmd2;
    static const uint8 zero_fcs[4] = { 0, 0, 0, 0 };

    if (!(ln1_csr[0] & LN1_CSR0_RXON) || ln1_rx_len == 0)
        return;
    daddr = ln1_rx_ring + (ln1_rx_idx * 8u);
    rmd0 = ln1_sram_r16(daddr + 0);
    rmd1 = ln1_sram_r16(daddr + 2);
    rmd2 = ln1_sram_r16(daddr + 4);
    if (!(rmd1 & LN1_MD1_OWN)) {
        ln1_csr[0] |= LN1_CSR0_MISS;
        return;
    }
    if (len > ETH_MAX_PACKET)
        len = ETH_MAX_PACKET;
    baddr = ((uint32)(rmd1 & 0xFFu) << 16) | rmd0;
    max_len = (uint32)((-(int16)rmd2) & 0x0FFFu);
    frame_len = (len < 60u) ? 60u : len;
    wire_len = frame_len + 4u; /* [AM7990]: include 4-byte FCS */
    copy_len = (len <= max_len) ? len : max_len;
    msg_len = (wire_len <= max_len) ? wire_len : max_len;
    ln1_sram_write(baddr, data, copy_len);
    if (copy_len < msg_len) {
        uint32 pad_len = msg_len - copy_len;
        uint32 z = (pad_len <= 4u) ? pad_len : 4u;
        uint32 p = copy_len;
        while (p + z < msg_len) {
            ln1_sram_write(baddr + p, zero_fcs, 1);
            p++;
        }
        ln1_sram_write(baddr + p, zero_fcs, z);
    }
    ln1_sram_w16(daddr + 6, (uint16)(msg_len & 0x0FFFu));
    ln1_sram_w16(daddr + 2, (rmd1 & ~LN1_MD1_OWN) | LN1_MD1_STP | LN1_MD1_ENP);
    ln1_csr[0] |= LN1_CSR0_RINT;
    ln1_rx_idx = (ln1_rx_idx + 1u) % ln1_rx_len;
}

static void ln1_tx_poll(void)
{
    uint32 count;
    ETH_PACK pkt;
    uint32 pkt_len = 0;
    t_bool in_chain = FALSE;

    if (!(ln1_csr[0] & LN1_CSR0_TXON) || ln1_tx_len == 0)
        return;

    memset(&pkt, 0, sizeof(pkt));
    for (count = 0; count < ln1_tx_len; count++) {
        uint32 daddr = ln1_tx_ring + (ln1_tx_idx * 8u);
        uint16 tmd0 = ln1_sram_r16(daddr + 0);
        uint16 tmd1 = ln1_sram_r16(daddr + 2);
        uint16 tmd2 = ln1_sram_r16(daddr + 4);
        if (!(tmd1 & LN1_MD1_OWN))
            break;

        {
            uint32 baddr = ((uint32)(tmd1 & 0xFFu) << 16) | tmd0;
            uint32 seg_len = (uint32)((-(int16)tmd2) & 0x0FFFu);
            if (tmd1 & LN1_MD1_STP) {
                memset(&pkt, 0, sizeof(pkt));
                pkt_len = 0;
                in_chain = TRUE;
            }
            if (in_chain && seg_len > 0 && pkt_len < sizeof(pkt.msg)) {
                uint32 copy_len = seg_len;
                if (copy_len > sizeof(pkt.msg) - pkt_len)
                    copy_len = (uint32)sizeof(pkt.msg) - pkt_len;
                ln1_sram_read(baddr, pkt.msg + pkt_len, copy_len);
                pkt_len += copy_len;
            }
            if ((tmd1 & LN1_MD1_ENP) && in_chain) {
                if (pkt_len > 0 && pkt_len <= sizeof(pkt.msg) && (ln1_unit.flags & UNIT_ATT)) {
                    pkt.len = (pkt_len < 60u) ? 60u : pkt_len;
                    if (!mips_nfsd_handle_tx(pkt.msg, pkt.len, ln1_deliver_rx))
                        eth_write(&ln1_eth, &pkt, NULL);
                    ln1_kick_poll();
                }
                pkt_len = 0;
                in_chain = FALSE;
            }
            ln1_sram_w16(daddr + 2, tmd1 & ~LN1_MD1_OWN);
            ln1_sram_w16(daddr + 6, 0);
            ln1_csr[0] |= LN1_CSR0_TINT;
        }
        ln1_tx_idx = (ln1_tx_idx + 1u) % ln1_tx_len;
    }
    ln1_update_irq();
}

static t_bool ln1_rx_drain(void)
{
    ETH_PACK pkt;
    t_bool got_any = FALSE;
    if (!(ln1_csr[0] & LN1_CSR0_RXON) || ln1_rx_len == 0)
        return FALSE;
    while (eth_read(&ln1_eth, &pkt, NULL) > 0) {
        uint32 daddr = ln1_rx_ring + (ln1_rx_idx * 8u);
        uint16 rmd1 = ln1_sram_r16(daddr + 2);
        if (!(rmd1 & LN1_MD1_OWN)) {
            ln1_csr[0] |= LN1_CSR0_MISS;
            break;
        }
        ln1_deliver_rx(pkt.msg, pkt.len);
        got_any = TRUE;
    }
    ln1_update_irq();
    return got_any;
}

static t_stat ln1_svc(UNIT *uptr)
{
    if (!(ln1_dev.flags & DEV_DIS) && (uptr->flags & UNIT_ATT)) {
        t_bool got_any;
        if (mips_periph_sleep_enabled() && !(ln1_csr[0] & LN1_CSR0_RXON))
            return SCPE_OK;
        got_any = ln1_rx_drain();
        if (mips_periph_sleep_enabled()) {
            ln1_poll_us = got_any ? MIPS_SLEEP_NIC_MIN_US : mips_sleep_nic_backoff(ln1_poll_us);
            sim_activate_after(uptr, ln1_poll_us);
        } else {
            sim_activate_after(uptr, 10000);
        }
    }
    return SCPE_OK;
}

static t_stat ln1_reset(DEVICE *dptr)
{
    (void)dptr;
    ln1_rap = 0;
    ln1_csr[0] = LN1_CSR0_STOP;
    ln1_csr[1] = 0;
    ln1_csr[2] = 0;
    ln1_csr[3] = 0;
    ln1_rx_len = 0;
    ln1_tx_len = 0;
    mips_tc_irq_clr(ln1_tc_slot);
    ln1_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if (!(ln1_dev.flags & DEV_DIS) && (ln1_unit.flags & UNIT_ATT)) {
        if (mips_periph_sleep_enabled())
            sim_cancel(&ln1_unit);
        else
            sim_activate_after(&ln1_unit, 10000);
    } else
        sim_cancel(&ln1_unit);
    return SCPE_OK;
}

static t_stat ln1_attach(UNIT *uptr, CONST char *cptr)
{
    t_stat r;
    char buf[32];
    if (!cptr || !*cptr)
        return SCPE_ARG;
    memset(&ln1_eth, 0, sizeof(ln1_eth));
    ln1_eth.dptr = &ln1_dev;
    ln1_eth.dbit = 0x0002;
    r = eth_open(&ln1_eth, cptr, &ln1_dev, 0x0002);
    if (r != SCPE_OK)
        return r;
    uptr->flags |= UNIT_ATT;
    uptr->filename = (char *)calloc(1, strlen(cptr) + 1);
    if (uptr->filename)
        strcpy(uptr->filename, cptr);
    eth_mac_fmt(ln1_mac, buf);
    {
        ETH_MAC macs[2];
        memcpy(macs[0], ln1_mac, 6);
        memset(macs[1], 0xFF, 6);
        eth_filter(&ln1_eth, 2, macs, TRUE, FALSE);
    }
    ln1_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if (mips_periph_sleep_enabled()) {
        if (ln1_csr[0] & LN1_CSR0_RXON)
            sim_activate_after(uptr, ln1_poll_us);
    } else {
        sim_activate_after(uptr, 10000);
    }
    return SCPE_OK;
}

static t_stat ln1_detach(UNIT *uptr)
{
    if (!(uptr->flags & UNIT_ATT))
        return SCPE_OK;
    sim_cancel(uptr);
    eth_close(&ln1_eth);
    uptr->flags &= ~UNIT_ATT;
    free(uptr->filename);
    uptr->filename = NULL;
    return SCPE_OK;
}

static uint32 pmad_esar_read(uint32 off)
{
    uint32 idx = (off >> 2) & 0x3Fu;
    if (idx < 6u) return ln1_mac[idx];
    if (idx >= 8u && idx < 14u) return ln1_mac[13u - idx];
    if (idx >= 16u && idx < 22u) return ln1_mac[idx - 16u];
    if (idx == 24u) return 0xFFu;
    if (idx == 25u) return 0x00u;
    if (idx == 26u) return 0x55u;
    if (idx == 27u) return 0xAAu;
    return 0;
}

static uint32 pmad_tc_rom_read(uint32 off)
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
        return (uint32)(uint8)"PMAD-AA "[idx - (0x440 / 4)];
    if (idx >= 0x460 / 4 && idx < 0x470 / 4)
        return (uint32)(uint8)"TCF0"[idx - (0x460 / 4)];
    return 0;
}

uint32 mips_tc_lance_read(uint32 slot, uint32 off, uint32 width)
{
    ln1_tc_slot = slot;
    if (off < PMAD_SRAM_SIZE) {
        uint32 v = 0;
        uint32 w = (width > sizeof(v)) ? (uint32)sizeof(v) : width;
        if (off + w <= PMAD_SRAM_SIZE)
            memcpy(&v, pmad1_sram + off, w);
        return v;
    }
    if (off >= 0x100000u && off < 0x140000u) {
        if ((off & 0xFu) == 0u)
            return ln1_csr[ln1_rap & 3u];
        return ln1_rap;
    }
    if (off >= 0x1C0000u && off < 0x200000u) {
        uint32 b = pmad_esar_read(off - 0x1C0000u);
        return (width == 1u) ? b : (b << 16);
    }
    if (off >= 0x3C0000u && off < 0x400000u)
        return pmad_tc_rom_read(off);
    return 0;
}

void mips_tc_lance_write(uint32 slot, uint32 off, uint32 width, uint32 data)
{
    ln1_tc_slot = slot;
    if (off < PMAD_SRAM_SIZE) {
        uint32 w = (width > sizeof(data)) ? (uint32)sizeof(data) : width;
        if (off + w <= PMAD_SRAM_SIZE)
            memcpy(pmad1_sram + off, &data, w);
        return;
    }
    if (off >= 0x100000u && off < 0x140000u) {
        uint16 v = (uint16)(data & 0xFFFFu);
        if ((off & 0xFu) != 0u) {
            ln1_rap = v & 3u;
            return;
        }
        if ((ln1_rap & 3u) == 0u) {
            uint16 w1c = LN1_CSR0_BABL | LN1_CSR0_CERR | LN1_CSR0_MISS |
                         LN1_CSR0_MERR | LN1_CSR0_RINT | LN1_CSR0_TINT | LN1_CSR0_IDON;
            ln1_csr[0] &= ~(v & w1c);
            if (v & LN1_CSR0_INEA)
                ln1_csr[0] |= LN1_CSR0_INEA;
            else
                ln1_csr[0] &= ~LN1_CSR0_INEA;
            if (v & LN1_CSR0_STOP) {
                ln1_csr[0] = LN1_CSR0_STOP;
                ln1_update_irq();
                return;
            }
            if (v & LN1_CSR0_STRT) {
                ln1_csr[0] |= LN1_CSR0_STRT | LN1_CSR0_RXON | LN1_CSR0_TXON;
                ln1_csr[0] &= ~LN1_CSR0_STOP;
                ln1_kick_poll();
            }
            if (v & LN1_CSR0_INIT)
                ln1_do_init();
            if (v & LN1_CSR0_TDMD)
                ln1_tx_poll();
            ln1_update_irq();
        } else {
            ln1_csr[ln1_rap & 3u] = v;
        }
    }
}
