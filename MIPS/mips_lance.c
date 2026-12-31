/* mips_lance.c: AMD Am7990 LANCE Ethernet controller for DECsystem 5900 (KN05)

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
   THE AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   Except as contained in this notice, the name of the authors shall not be
   used in advertising or otherwise to promote the sale, use or other dealings
   in this Software without prior written authorization from the authors.

   Clean-room implementation based on:
   - [AM7990]    AMD Am7990 Local Area Network Controller for Ethernet (LANCE)
                 Data Sheet.
   - [KN05SYS]   DECstation/DECsystem 5000/260 & 5900/260 System Module
                 Functional Specification (IOASIC gap16 LANCE DMA).
   - [NETBSD]    NetBSD sys/arch/pmax/tc/if_le_ioasic.c (cross-check only).
   - [LINUX-DEC] Linux drivers/net/ethernet/amd/declance.c (cross-check only).
*/

#include "mips_defs.h"
#include "mips_sleep.h"
#include "mips_nfsd.h"
#include "kn05/kn05_defs.h"
#include "sim_ether.h"

#define LN_CSR0_ERR     0x8000u
#define LN_CSR0_BABL    0x4000u
#define LN_CSR0_CERR    0x2000u
#define LN_CSR0_MISS    0x1000u
#define LN_CSR0_MERR    0x0800u
#define LN_CSR0_RINT    0x0400u
#define LN_CSR0_TINT    0x0200u
#define LN_CSR0_IDON    0x0100u
#define LN_CSR0_INTR    0x0080u
#define LN_CSR0_INEA    0x0040u
#define LN_CSR0_RXON    0x0020u
#define LN_CSR0_TXON    0x0010u
#define LN_CSR0_TDMD    0x0008u
#define LN_CSR0_STOP    0x0004u
#define LN_CSR0_STRT    0x0002u
#define LN_CSR0_INIT    0x0001u

#define LN_MD1_OWN      0x8000u
#define LN_MD1_ERR      0x4000u
#define LN_MD1_STP      0x0200u
#define LN_MD1_ENP      0x0100u

static uint16 ln_rap = 0;
static uint16 ln_csr[4] = { LN_CSR0_STOP, 0, 0, 0 };
static uint16 ln_mode = 0;
static uint8  ln_mac[6] = { 0x08, 0x00, 0x2B, 0x59, 0x00, 0x01 };

const uint8 *mips_lance_get_mac(void)
{
    return ln_mac;
}
static uint32 ln_rx_ring = 0;
static uint32 ln_rx_len = 0;
static uint32 ln_rx_idx = 0;
static uint32 ln_tx_ring = 0;
static uint32 ln_tx_len = 0;
static uint32 ln_tx_idx = 0;

static ETH_DEV ln_eth;

static t_stat ln_svc(UNIT *uptr);
static t_stat ln_reset(DEVICE *dptr);
static t_stat ln_attach(UNIT *uptr, CONST char *cptr);
static t_stat ln_detach(UNIT *uptr);

extern DEVICE ln_dev;
static UNIT ln_unit = { UDATA(&ln_svc, UNIT_ATTABLE | UNIT_IDLE, 0), 10000 };
static uint32 ln_poll_us = MIPS_SLEEP_NIC_MIN_US;

static void ln_kick_poll(void)
{
    ln_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if ((ln_unit.flags & UNIT_ATT) && (ln_csr[0] & LN_CSR0_RXON)) {
        sim_cancel(&ln_unit);
        sim_activate_after(&ln_unit, MIPS_SLEEP_NIC_MIN_US);
    }
}

static REG ln_reg[] = {
    { HRDATA(RAP, ln_rap, 16) },
    { HRDATA(CSR0, ln_csr[0], 16) },
    { HRDATA(CSR1, ln_csr[1], 16) },
    { HRDATA(CSR2, ln_csr[2], 16) },
    { HRDATA(CSR3, ln_csr[3], 16) },
    { NULL }
};

static t_stat ln_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    ETH_MAC mac;
    (void)uptr; (void)val; (void)desc;
    if (!cptr || eth_mac_scan(mac, cptr) != SCPE_OK)
        return SCPE_ARG;
    memcpy(ln_mac, mac, 6);
    return SCPE_OK;
}

static t_stat ln_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    char buf[24];
    (void)uptr; (void)val; (void)desc;
    eth_mac_fmt(ln_mac, buf);
    fprintf(st, "MAC=%s", buf);
    return SCPE_OK;
}

static const char *ln_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_3MAX)
    return "DEC PMAD-AA (54-19882-01) Am7990 LANCE 10Mb Ethernet, PA 0x1F900000, 128KB SRAM, S/N KA20014806";
#elif defined(MIPS_MACH_MIPSFAIR)
    return "DEC KN210 On-Board Am7990 LANCE 10Mb Ethernet, PA 0x10084400, 128KB SRAM at 0x10100000";
#elif defined(MIPS_MACH_PMAX) || defined(MIPS_MACH_MIPSMATE)
    return "DEC KN01/KN230 On-Board Am7990 LANCE 10Mb Ethernet, PA 0x18000000, 64KB gap2 SRAM at 0x19000000";
#elif defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    return "DEC On-Board Am7990 LANCE 10Mb Ethernet, PA 0x1C0C0000, IOASIC gap16 DMA";
#else
    return "DEC On-Board Am7990 LANCE 10Mb Ethernet, PA 0x1F8C0000, IOASIC gap16 DMA";
#endif
}

static MTAB ln_mod[] = {
#if defined(MIPS_MACH_3MAX)
    { MTAB_XTD | MTAB_VDV, 0, "DEC PMAD-AA (54-19882-01) Am7990 LANCE 10Mb Ethernet, PA 0x1F900000, S/N KA20014806", NULL,
      NULL, NULL, NULL, "Display LANCE controller" },
#elif defined(MIPS_MACH_MIPSFAIR)
    { MTAB_XTD | MTAB_VDV, 0, "DEC KN210 Am7990 LANCE 10Mb Ethernet, PA 0x10084400, 128KB SRAM at 0x10100000", NULL,
      NULL, NULL, NULL, "Display LANCE controller" },
#elif defined(MIPS_MACH_PMAX) || defined(MIPS_MACH_MIPSMATE)
    { MTAB_XTD | MTAB_VDV, 0, "DEC KN01/KN230 Am7990 LANCE 10Mb Ethernet, PA 0x18000000, 64KB gap2 SRAM at 0x19000000", NULL,
      NULL, NULL, NULL, "Display LANCE controller" },
#elif defined(MIPS_MACH_3MIN) || defined(MIPS_MACH_MAXINE)
    { MTAB_XTD | MTAB_VDV, 0, "DEC Am7990 LANCE 10Mb Ethernet, PA 0x1C0C0000, IOASIC gap16 DMA", NULL,
      NULL, NULL, NULL, "Display LANCE controller" },
#else
    { MTAB_XTD | MTAB_VDV, 0, "DEC Am7990 LANCE 10Mb Ethernet, PA 0x1F8C0000, IOASIC gap16 DMA", NULL,
      NULL, NULL, NULL, "Display LANCE controller" },
#endif
    { MTAB_XTD | MTAB_VDV, 0, "MAC", "MAC=xx:xx:xx:xx:xx:xx",
      &ln_set_mac, &ln_show_mac, NULL, "MAC address" },
    { MTAB_XTD | MTAB_VDV | MTAB_NMO, 0, "ETH", NULL,
      NULL, &eth_show, (void *)&ln_eth, "Display Ethernet devices" },
    { 0 }
};

static DEBTAB ln_debug[] = {
    { "REG",  0x0001, "Register accesses" },
    { "PKT",  0x0002, "Packet TX/RX" },
    { 0 }
};

DEVICE ln_dev = {
    "LN", &ln_unit, ln_reg, ln_mod,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &ln_reset,
    NULL, &ln_attach, &ln_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_ETHER, 0, ln_debug,
    NULL, NULL, NULL, &eth_attach_help, NULL, &ln_description
};

static void ln_update_irq(void)
{
    uint16 intr_bits = LN_CSR0_BABL | LN_CSR0_CERR | LN_CSR0_MISS |
                       LN_CSR0_MERR | LN_CSR0_RINT | LN_CSR0_TINT | LN_CSR0_IDON;
    if (ln_csr[0] & (LN_CSR0_BABL | LN_CSR0_CERR | LN_CSR0_MISS | LN_CSR0_MERR))
        ln_csr[0] |= LN_CSR0_ERR;
    else
        ln_csr[0] &= (uint16)~LN_CSR0_ERR;

    if (ln_csr[0] & intr_bits)
        ln_csr[0] |= LN_CSR0_INTR;
    else
        ln_csr[0] &= (uint16)~LN_CSR0_INTR;

    if ((ln_csr[0] & (LN_CSR0_INTR | LN_CSR0_INEA)) == (LN_CSR0_INTR | LN_CSR0_INEA))
        ioasic_irq_set(IO_INR_LANCE);
    else
        ioasic_irq_clr(IO_INR_LANCE);
}

#if defined(MIPS_MACH_3MAX)
extern void pmad_sram_read(uint32 off, uint8 *buf, uint32 len);
extern void pmad_sram_write(uint32 off, const uint8 *buf, uint32 len);

static void ln_mem_read(uint32 baddr, uint8 *buf, uint32 len)
{
    pmad_sram_read(baddr, buf, len);
}

static void ln_mem_write(uint32 baddr, const uint8 *buf, uint32 len)
{
    pmad_sram_write(baddr, buf, len);
}

static uint16 ln_rd16(uint32 laddr)
{
    uint8 b[2];
    pmad_sram_read(laddr, b, 2);
    return (uint16)(b[0] | (b[1] << 8));
}

static void ln_wr16(uint32 laddr, uint16 val)
{
    uint8 b[2];
    b[0] = (uint8)(val & 0xFFu);
    b[1] = (uint8)((val >> 8) & 0xFFu);
    pmad_sram_write(laddr, b, 2);
}
#elif defined(MIPS_MACH_PMAX) || defined(MIPS_MACH_MIPSMATE) || defined(MIPS_MACH_MIPSFAIR)
extern void kn01_lance_sram_read(uint32 laddr, uint8 *buf, uint32 len);
extern void kn01_lance_sram_write(uint32 laddr, const uint8 *buf, uint32 len);

static void ln_mem_read(uint32 baddr, uint8 *buf, uint32 len)
{
    kn01_lance_sram_read(baddr, buf, len);
}

static void ln_mem_write(uint32 baddr, const uint8 *buf, uint32 len)
{
    kn01_lance_sram_write(baddr, buf, len);
}

static uint16 ln_rd16(uint32 laddr)
{
    uint8 b[2];
    kn01_lance_sram_read(laddr, b, 2);
    return (uint16)(b[0] | (b[1] << 8));
}

static void ln_wr16(uint32 laddr, uint16 val)
{
    uint8 b[2];
    b[0] = (uint8)(val & 0xFFu);
    b[1] = (uint8)((val >> 8) & 0xFFu);
    kn01_lance_sram_write(laddr, b, 2);
}
#else
/* [DS5000] IOASIC LANCE DMA layout: ULTRIX V4.5 if_ln.c passes buffer start
   addresses offset by 2 bytes in GAP2 space (base + (baddr << 1)) and reads
   packet bytes in GAP16 16-byte chunks relative to that start, while NetBSD
   if_le_ioasic.c uses 16-byte-aligned baddr where both formulas coincide. */
static void ln_mem_read(uint32 baddr, uint8 *buf, uint32 len)
{
    t_uint64 base = ioasic_lance_dmaptr_pa() + ((t_uint64)(baddr & 0xFFFFu) << 1);
    uint32 i = 0;
    while (i < len) {
        uint32 chunk = 16u - (i & 0xFu);
        t_uint64 pa = base + (t_uint64)(((i & ~0xFu) << 1) | (i & 0xFu));
        if (chunk > len - i)
            chunk = len - i;
        kn05_ram_read_bytes(pa, buf + i, chunk);
        i += chunk;
    }
}

static void ln_mem_write(uint32 baddr, const uint8 *buf, uint32 len)
{
    t_uint64 base = ioasic_lance_dmaptr_pa() + ((t_uint64)(baddr & 0xFFFFu) << 1);
    uint32 i = 0;
    while (i < len) {
        uint32 chunk = 16u - (i & 0xFu);
        t_uint64 pa = base + (t_uint64)(((i & ~0xFu) << 1) | (i & 0xFu));
        if (chunk > len - i)
            chunk = len - i;
        kn05_ram_write_bytes(pa, buf + i, chunk);
        i += chunk;
    }
}

/* KN05 IOASIC gap2 translation: 16-bit words separated by 16-bit gaps */
static t_uint64 ln_gap2_pa(uint32 laddr)
{
    t_uint64 base = ioasic_lance_dmaptr_pa();
    uint32 a = laddr & 0xFFFFu;
    return base + (t_uint64)(((a & ~1u) << 1) | (a & 1u));
}

static uint16 ln_rd16(uint32 laddr)
{
    uint8 b[2];
    kn05_ram_read_bytes(ln_gap2_pa(laddr), b, 2);
    return (uint16)(b[0] | (b[1] << 8));
}

static void ln_wr16(uint32 laddr, uint16 val)
{
    uint8 b[2];
    b[0] = (uint8)(val & 0xFFu);
    b[1] = (uint8)((val >> 8) & 0xFFu);
    kn05_ram_write_bytes(ln_gap2_pa(laddr), b, 2);
}
#endif

static void ln_update_filter(void)
{
    if (ln_unit.flags & UNIT_ATT) {
        ETH_MAC macs[2];
        memcpy(macs[0], ln_mac, 6);
        memset(macs[1], 0xFF, 6);
        eth_filter(&ln_eth, 2, macs, TRUE, (ln_mode & 0x8000u) != 0);
    }
}

static void ln_do_init(void)
{
    uint32 ib = ((uint32)ln_csr[2] << 16) | ln_csr[1];
    uint16 p0, p1, p2, rdra_lo, rdra_hi, tdra_lo, tdra_hi;

    ln_mode = ln_rd16(ib + 0);
    p0 = ln_rd16(ib + 2);
    p1 = ln_rd16(ib + 4);
    p2 = ln_rd16(ib + 6);
    ln_mac[0] = (uint8)(p0 & 0xFFu);
    ln_mac[1] = (uint8)((p0 >> 8) & 0xFFu);
    ln_mac[2] = (uint8)(p1 & 0xFFu);
    ln_mac[3] = (uint8)((p1 >> 8) & 0xFFu);
    ln_mac[4] = (uint8)(p2 & 0xFFu);
    ln_mac[5] = (uint8)((p2 >> 8) & 0xFFu);

    rdra_lo = ln_rd16(ib + 16);
    rdra_hi = ln_rd16(ib + 18);
    ln_rx_ring = (uint32)rdra_lo | ((uint32)(rdra_hi & 0xFFu) << 16);
    ln_rx_len = 1u << ((rdra_hi >> 13) & 0x7u);
    ln_rx_idx = 0;

    tdra_lo = ln_rd16(ib + 20);
    tdra_hi = ln_rd16(ib + 22);
    ln_tx_ring = (uint32)tdra_lo | ((uint32)(tdra_hi & 0xFFu) << 16);
    ln_tx_len = 1u << ((tdra_hi >> 13) & 0x7u);
    ln_tx_idx = 0;

    ln_update_filter();
    ln_csr[0] &= (uint16)~LN_CSR0_STOP;
    ln_csr[0] |= LN_CSR0_IDON;
    ln_update_irq();
}

static void ln_deliver_rx(const uint8 *data, uint32 len)
{
    uint32 desc, baddr, padded, total, off, used;
    uint16 rmd0, rmd1, rmd2;
    uint8 buf[ETH_MAX_PACKET + 4];

    if (!(ln_csr[0] & LN_CSR0_RXON) || ln_rx_len == 0)
        return;
    desc = ln_rx_ring + (ln_rx_idx * 8u);
    rmd0 = ln_rd16(desc + 0);
    rmd1 = ln_rd16(desc + 2);
    if (!(rmd1 & LN_MD1_OWN)) {
        ln_csr[0] |= LN_CSR0_MISS;
        return;
    }
    if (len > ETH_MAX_PACKET)
        len = ETH_MAX_PACKET;
    padded = (len < ETH_MIN_PACKET) ? ETH_MIN_PACKET : len;
    memcpy(buf, data, len);
    if (padded > len)
        memset(buf + len, 0, padded - len);
    memset(buf + padded, 0, 4); /* 4-byte FCS */
    total = padded + 4u;

    sim_debug(0x0002, &ln_dev, "RX len=%u type=%02X%02X\n",
              total, buf[12], buf[13]);

    off = 0u;
    used = 0u;
    while (off < total && used < ln_rx_len) {
        uint32 blen, chunk;
        uint16 flags;
        desc = ln_rx_ring + (ln_rx_idx * 8u);
        rmd0 = ln_rd16(desc + 0);
        rmd1 = ln_rd16(desc + 2);
        rmd2 = ln_rd16(desc + 4);
        if (!(rmd1 & LN_MD1_OWN)) {
            ln_csr[0] |= LN_CSR0_MISS;
            break;
        }
        blen = (uint32)(-(int16)rmd2) & 0x0FFFu;
        if (blen == 0u)
            blen = 4096u;
        chunk = total - off;
        if (chunk > blen)
            chunk = blen;
        baddr = ((uint32)(rmd1 & 0xFFu) << 16) | rmd0;
        ln_mem_write(baddr, buf + off, chunk);
        off += chunk;
        flags = (uint16)(rmd1 & 0x00FFu);
        if (used == 0u)
            flags |= LN_MD1_STP;
        if (off >= total) {
            flags |= LN_MD1_ENP;
            ln_wr16(desc + 6, (uint16)(total & 0x0FFFu));
        } else {
            ln_wr16(desc + 6, 0u);
        }
        ln_wr16(desc + 2, flags);
        ln_rx_idx = (ln_rx_idx + 1u) % ln_rx_len;
        used++;
    }
    ln_csr[0] |= LN_CSR0_RINT;
}

static void ln_do_tx(void)
{
    uint32 count;
    ETH_PACK pkt;
    uint32 pkt_len = 0;
    t_bool in_pkt = FALSE;

    if (!(ln_csr[0] & LN_CSR0_TXON) || ln_tx_len == 0)
        return;

    memset(&pkt, 0, sizeof(pkt));
    for (count = 0; count < ln_tx_len; count++) {
        uint32 desc = ln_tx_ring + (ln_tx_idx * 8u);
        uint16 tmd0 = ln_rd16(desc + 0);
        uint16 tmd1 = ln_rd16(desc + 2);
        uint16 tmd2 = ln_rd16(desc + 4);
        uint32 baddr, blen;
        if (!(tmd1 & LN_MD1_OWN))
            break;

        if (tmd1 & LN_MD1_STP) {
            pkt_len = 0;
            in_pkt = TRUE;
        }
        baddr = ((uint32)(tmd1 & 0xFFu) << 16) | tmd0;
        blen = (uint32)(-(int16)tmd2) & 0x0FFFu;
        if (in_pkt && pkt_len + blen <= ETH_MAX_PACKET) {
            ln_mem_read(baddr, pkt.msg + pkt_len, blen);
            pkt_len += blen;
        }
        tmd1 &= (uint16)~LN_MD1_OWN;
        ln_wr16(desc + 2, tmd1);
        ln_tx_idx = (ln_tx_idx + 1u) % ln_tx_len;

        if (in_pkt && (tmd1 & LN_MD1_ENP)) {
            if (pkt_len < ETH_MIN_PACKET) {
                memset(pkt.msg + pkt_len, 0, ETH_MIN_PACKET - pkt_len);
                pkt_len = ETH_MIN_PACKET;
            }
            pkt.len = pkt_len;
            sim_debug(0x0002, &ln_dev, "TX len=%u type=%02X%02X\n",
                      pkt.len, pkt.msg[12], pkt.msg[13]);
            if (ln_mode & 0x0004u)
                ln_deliver_rx(pkt.msg, pkt.len);
            else if (ln_unit.flags & UNIT_ATT) {
                if (!mips_nfsd_handle_tx(pkt.msg, pkt.len, ln_deliver_rx))
                    eth_write(&ln_eth, &pkt, NULL);
            }
            in_pkt = FALSE;
            pkt_len = 0;
            ln_csr[0] |= LN_CSR0_TINT;
        }
    }
    ln_update_irq();
}

static t_bool ln_rx_drain(void)
{
    ETH_PACK pkt;
    t_bool got_any = FALSE;
    if (!(ln_csr[0] & LN_CSR0_RXON) || ln_rx_len == 0)
        return FALSE;
    while (eth_read(&ln_eth, &pkt, NULL) > 0) {
        ln_deliver_rx(pkt.msg, pkt.len);
        got_any = TRUE;
    }
    ln_update_irq();
    return got_any;
}

static t_stat ln_svc(UNIT *uptr)
{
    t_bool got_any = FALSE;
    if (!(uptr->flags & UNIT_ATT))
        return SCPE_OK;
    if (mips_periph_sleep_enabled() && !(ln_csr[0] & LN_CSR0_RXON))
        return SCPE_OK;
    if (ln_csr[0] & LN_CSR0_RXON)
        got_any = ln_rx_drain();
    if (mips_periph_sleep_enabled()) {
        ln_poll_us = got_any ? MIPS_SLEEP_NIC_MIN_US : mips_sleep_nic_backoff(ln_poll_us);
        sim_activate_after(uptr, ln_poll_us);
    } else {
        sim_activate(uptr, uptr->wait);
    }
    return SCPE_OK;
}

uint32 mips_lance_read(uint32 offset)
{
    uint32 reg = (offset >> 2) & 0x1u;
    uint32 val = (reg == 1) ? ln_rap : ((ln_rap < 4) ? ln_csr[ln_rap] : 0);
    sim_debug(0x0001, &ln_dev, "RD off=0x%X reg=%s val=0x%04X\n",
              offset, (reg == 1) ? "RAP" : "RDP", val);
    return val;
}

void mips_lance_write(uint32 offset, uint32 data)
{
    uint32 reg = (offset >> 2) & 0x1u;
    uint16 val = (uint16)(data & 0xFFFFu);
    sim_debug(0x0001, &ln_dev, "WR off=0x%X reg=%s(rap=%u) val=0x%04X csr0=0x%04X\n",
              offset, (reg == 1) ? "RAP" : "RDP", ln_rap, val, ln_csr[0]);
    if (reg == 1) {
        ln_rap = val & 0x3u;
        return;
    }
    if (ln_rap == 0) {
        uint16 w1c = val & (LN_CSR0_BABL | LN_CSR0_CERR | LN_CSR0_MISS |
                            LN_CSR0_MERR | LN_CSR0_RINT | LN_CSR0_TINT | LN_CSR0_IDON);
        ln_csr[0] &= (uint16)~w1c;
        ln_csr[0] = (uint16)((ln_csr[0] & ~LN_CSR0_INEA) | (val & LN_CSR0_INEA));
        if (val & LN_CSR0_STOP) {
            ln_csr[0] = LN_CSR0_STOP;
            ln_update_irq();
            return;
        }
        if (val & LN_CSR0_INIT)
            ln_do_init();
        if (val & LN_CSR0_STRT) {
            ln_csr[0] &= (uint16)~LN_CSR0_STOP;
            if (!(ln_mode & 0x0001u))
                ln_csr[0] |= LN_CSR0_RXON;
            if (!(ln_mode & 0x0002u))
                ln_csr[0] |= LN_CSR0_TXON;
            ln_kick_poll();
        }
        if (val & LN_CSR0_TDMD) {
            ln_do_tx();
            ln_kick_poll();
        }
        ln_update_irq();
    } else if (ln_rap < 4) {
        ln_csr[ln_rap] = val;
    }
}

static t_stat ln_reset(DEVICE *dptr)
{
    (void)dptr;
    ln_rap = 0;
    ln_csr[0] = LN_CSR0_STOP;
    ln_csr[1] = ln_csr[2] = ln_csr[3] = 0;
    ioasic_irq_clr(IO_INR_LANCE);
    if (ln_unit.flags & UNIT_ATT) {
        ln_poll_us = MIPS_SLEEP_NIC_MIN_US;
        if (mips_periph_sleep_enabled())
            sim_cancel(&ln_unit);
        else
            sim_activate(&ln_unit, ln_unit.wait);
    }
    return SCPE_OK;
}

static t_stat ln_attach(UNIT *uptr, CONST char *cptr)
{
    t_stat r = eth_open(&ln_eth, cptr, &ln_dev, 0x0002);
    if (r != SCPE_OK)
        return r;
    eth_setcrc(&ln_eth, 0);
    eth_set_async(&ln_eth, 0);
    uptr->flags |= UNIT_ATT;
    ln_update_filter();
    ln_poll_us = MIPS_SLEEP_NIC_MIN_US;
    if (mips_periph_sleep_enabled()) {
        if (ln_csr[0] & LN_CSR0_RXON)
            sim_activate_after(uptr, ln_poll_us);
    } else {
        sim_activate(uptr, uptr->wait);
    }
    return SCPE_OK;
}

static t_stat ln_detach(UNIT *uptr)
{
    if (uptr->flags & UNIT_ATT) {
        eth_close(&ln_eth);
        uptr->flags &= ~UNIT_ATT;
    }
    sim_cancel(uptr);
    return SCPE_OK;
}
