/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_rtl8139.c: Clean-room Realtek RTL8139C(L) PCI Fast Ethernet controller
 * (PCI 00:03.0, vendor 10EC:8139, rev 0x10, 256-byte I/O BAR0, IRQ 11) wired
 * to SIMH sim_ether (NAT/SLiRP, VDE, UDP, PCAP).
 *
 * Exposed on the PCI bus only when the RL device is attached so legacy ISA-only
 * guests (DOS, Win95/98, NT4, Win2K, Slackware, NetBSD, OpenBSD) remain
 * completely unaffected while modern guests that retired ISA NE2000 (such as
 * FreeBSD 14.x i386) probe rl0 natively.
 *
 * Reference: Realtek RTL8139C(L) Single-Chip Fast Ethernet Controller
 * Datasheet Rev 1.4, and 93C46 Microwire Serial EEPROM Specification.
 */

#include "x86_defs.h"
#include "x86_clip.h"
#include "x86_sleep.h"
#include "sim_ether.h"
#include <string.h>

#define RL_DEFAULT_IO_BASE  0xC100u
#define RL_DEFAULT_IRQ      11u

/* RTL8139 Command Register (0x37) bits */
#define RL_CR_BUFE          0x01u
#define RL_CR_TE            0x04u
#define RL_CR_RE            0x08u
#define RL_CR_RST           0x10u

/* RTL8139 ISR / IMR bits */
#define RL_INT_ROK          0x0001u
#define RL_INT_TOK          0x0004u

/* RTL8139 93C46 EEPROM register (0x50) bits */
#define RL_EE_DATA_OUT      0x01u
#define RL_EE_DATA_IN       0x02u
#define RL_EE_CLK           0x04u
#define RL_EE_CS            0x08u
#define RL_EE_MODE_MASK     0xC0u
#define RL_EE_MODE_PROG     0x80u

typedef struct {
    const X86_BUS_CB *cb;

    /* PCI config state */
    uint32 bar0;
    t_bool bar0_probe;
    uint16 pci_cmd;
    uint8  irq_line;

    /* Core MAC / ring / DMA registers */
    uint8  mac[6];
    uint8  mar[8];
    uint32 tsd[4];
    uint32 tsad[4];
    uint32 rbstart;
    uint8  cr;
    uint16 capr;
    uint16 cbr;
    uint16 imr;
    uint16 isr;
    uint32 tcr;
    uint32 rcr;
    uint8  cfg9346;
    uint8  config0;
    uint8  config1;
    uint8  config3;
    uint8  config4;
    uint8  config5;
    uint8  hltclk;
    uint16 bmcr;
    uint16 bmsr;
    uint16 anar;
    uint16 anlpar;
    uint16 aner;

    /* 93C46 64x16-bit Microwire serial EEPROM state */
    uint16 eeprom[64];
    uint8  ee_prev_clk;
    uint32 ee_shift_in;
    uint8  ee_bits_in;
    uint16 ee_shift_out;
    uint8  ee_bits_out;
    t_bool ee_reading;
} RTL8139_STATE;

static RTL8139_STATE rl;
static ETH_DEV rl_eth;
static t_bool  rl_eth_attached = FALSE;
static uint32  rl_poll_us = X86_SLEEP_NIC_ACTIVE_US;
static t_uint64 rl_next_poll_ns = 0ull;

static uint32 rl_crc32 (const uint8 *data, uint32 len)
{
    uint32 crc = 0xFFFFFFFFu;
    for (uint32 i = 0; i < len; i++) {
        crc ^= (uint32)data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
    return ~crc;
}

static void rl_update_irq (void)
{
    if (!rl_eth_attached || !rl.cb || !rl.cb->irq_set)
        return;
    uint32 irq = rl.irq_line ? (uint32)rl.irq_line : RL_DEFAULT_IRQ;
    rl.cb->irq_set (rl.cb->ctx, irq, (rl.isr & rl.imr) != 0);
}

static void rl_update_filter (void)
{
    if (!rl_eth_attached)
        return;
    ETH_MAC macs[2];
    memcpy (macs[0], rl.mac, 6);
    memset (macs[1], 0xFF, 6);
    t_bool promisc = (rl.rcr & 0x01u) != 0;
    t_bool all_mc  = (rl.rcr & 0x04u) != 0;
    eth_filter (&rl_eth, 2, macs, all_mc, promisc);
}

static uint32 rl_ring_size (void)
{
    return 8192u << ((rl.rcr >> 11) & 3u);
}

static void rl_soft_reset (void)
{
    rl.cr      = 0u;
    rl.capr    = 0xFFF0u;
    rl.cbr     = 0u;
    rl.imr     = 0u;
    rl.isr     = 0u;
    rl.tcr     = 0x74000000u; /* [RTL8139C] HWVERID = RTL8139C */
    rl.rcr     = 0u;
    rl.cfg9346 = 0u;
    rl.config1 = 0x00u;
    rl.bmcr    = 0x2100u;     /* 100 Mbps Full Duplex */
    rl.bmsr    = 0x782Du;     /* Link Up, Auto-Neg Complete, 100TX-FD */
    rl.anar    = 0x01E1u;
    rl.anlpar  = 0x41E1u;
    rl.aner    = 0x0001u;
    for (int i = 0; i < 4; i++)
        rl.tsd[i] = 0x00002000u; /* OWN = 1 (host owns descriptor) */
    rl_update_irq ();
}

static void rl_init_eeprom (void)
{
    memset (rl.eeprom, 0, sizeof (rl.eeprom));
    rl.eeprom[0] = 0x8129u; /* [RTL8139C] §5.28 EEPROM ID */
    rl.eeprom[1] = 0x10ECu; /* Vendor ID: Realtek */
    rl.eeprom[2] = 0x8139u; /* Device ID: RTL8139 */
    rl.eeprom[7] = (uint16)rl.mac[0] | ((uint16)rl.mac[1] << 8);
    rl.eeprom[8] = (uint16)rl.mac[2] | ((uint16)rl.mac[3] << 8);
    rl.eeprom[9] = (uint16)rl.mac[4] | ((uint16)rl.mac[5] << 8);
}

static void rl_reset (const X86_BUS_CB *cb)
{
    static const uint8 default_mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x57 };
    memset (&rl, 0, sizeof (rl));
    rl.cb       = cb;
    rl.bar0     = RL_DEFAULT_IO_BASE | 0x01u;
    rl.pci_cmd  = 0x0007u; /* I/O + Memory + Bus Master */
    rl.irq_line = RL_DEFAULT_IRQ;
    memcpy (rl.mac, default_mac, 6);
    rl_init_eeprom ();
    rl_soft_reset ();
    rl_update_filter ();
}

/* 93C46 Microwire serial EEPROM bit-bang handler (READ opcode 110b + 6-bit addr) */
static void rl_ee_write (uint8 val)
{
    rl.cfg9346 = (uint8)((val & 0xFEu) | (rl.cfg9346 & RL_EE_DATA_OUT));
    if ((val & RL_EE_MODE_MASK) != RL_EE_MODE_PROG)
        return;

    t_bool cs  = (val & RL_EE_CS) != 0;
    t_bool clk = (val & RL_EE_CLK) != 0;
    uint8  di  = (val & RL_EE_DATA_IN) ? 1u : 0u;

    if (!cs) {
        rl.ee_prev_clk = 0;
        rl.ee_shift_in = 0;
        rl.ee_bits_in  = 0;
        rl.ee_bits_out = 0;
        rl.ee_reading  = FALSE;
        return;
    }

    if (clk && !rl.ee_prev_clk) {
        /* Rising clock edge */
        if (rl.ee_reading) {
            if (rl.ee_bits_out > 0) {
                uint8 bit = (uint8)((rl.ee_shift_out >> 15) & 1u);
                rl.ee_shift_out = (uint16)(rl.ee_shift_out << 1);
                rl.ee_bits_out--;
                if (bit)
                    rl.cfg9346 |= RL_EE_DATA_OUT;
                else
                    rl.cfg9346 &= (uint8)~RL_EE_DATA_OUT;
                if (rl.ee_bits_out == 0)
                    rl.ee_reading = FALSE;
            }
        } else {
            if (rl.ee_bits_in == 0 && di == 0) {
                /* Wait for start bit '1' */
            } else {
                rl.ee_shift_in = (rl.ee_shift_in << 1) | di;
                rl.ee_bits_in++;
                /* 1 start bit + 2 opcode bits (10 = READ) + 6 address bits = 9 bits */
                if (rl.ee_bits_in == 9u) {
                    uint8 op   = (uint8)((rl.ee_shift_in >> 6) & 7u);
                    uint8 addr = (uint8)(rl.ee_shift_in & 0x3Fu);
                    if (op == 6u) {
                        rl.ee_shift_out = rl.eeprom[addr];
                        rl.ee_bits_out  = 16u;
                        rl.ee_reading   = TRUE;
                        rl.cfg9346     &= (uint8)~RL_EE_DATA_OUT; /* dummy 0 bit */
                    }
                    rl.ee_shift_in = 0;
                    rl.ee_bits_in  = 0;
                }
            }
        }
    }
    rl.ee_prev_clk = clk ? 1u : 0u;
}

/* Deliver a received Ethernet frame into the guest DMA ring buffer at RBSTART */
static void rl_rx_deliver (const uint8 *data, uint32 len)
{
    if (!(rl.cr & RL_CR_RE) || rl.rbstart == 0)
        return;
    if (len < 60u)
        len = 60u;
    if (len > 1514u)
        len = 1514u;

    t_bool is_bcast = (data[0] == 0xFFu && data[1] == 0xFFu && data[2] == 0xFFu &&
                       data[3] == 0xFFu && data[4] == 0xFFu && data[5] == 0xFFu);
    t_bool is_mcast = !is_bcast && ((data[0] & 0x01u) != 0);
    t_bool is_phys  = (memcmp (data, rl.mac, 6) == 0);

    if (!((rl.rcr & 0x01u) ||                     /* AAP: promiscuous */
          (is_phys  && (rl.rcr & 0x02u)) ||       /* APM: physical match */
          (is_mcast && (rl.rcr & 0x04u)) ||       /* AM:  multicast */
          (is_bcast && (rl.rcr & 0x08u))))        /* AB:  broadcast */
        return;

    uint32 rsize = rl_ring_size ();
    uint32 rmask = rsize - 1u;
    uint32 total_bytes = len + 4u; /* payload + 4-byte Ethernet FCS */
    uint32 stride = (4u + total_bytes + 3u) & ~3u; /* 4-byte aligned entry */

    uint32 used = ((uint32)rl.cbr - ((uint32)rl.capr + 16u)) & rmask;
    if (used + stride + 16u >= rsize)
        return;

    uint16 status = 0x0001u; /* ROK */
    if (is_bcast) status |= 0x2000u;      /* BAR */
    else if (is_phys) status |= 0x4000u;  /* PAM */
    else if (is_mcast) status |= 0x8000u; /* MAR */

    uint32 fcs = rl_crc32 (data, len);
    uint8 frame[4 + 1518];
    frame[0] = (uint8)(status & 0xFFu);
    frame[1] = (uint8)(status >> 8);
    frame[2] = (uint8)(total_bytes & 0xFFu);
    frame[3] = (uint8)(total_bytes >> 8);
    memcpy (frame + 4, data, len);
    frame[4 + len + 0] = (uint8)(fcs & 0xFFu);
    frame[4 + len + 1] = (uint8)((fcs >> 8) & 0xFFu);
    frame[4 + len + 2] = (uint8)((fcs >> 16) & 0xFFu);
    frame[4 + len + 3] = (uint8)((fcs >> 24) & 0xFFu);

    uint32 pos = (uint32)rl.cbr & rmask;
    t_bool wrap = (rl.rcr & 0x80u) != 0; /* RCR.WRAP=1 allows linear overflow */
    for (uint32 i = 0; i < 4u + total_bytes; i++) {
        uint32 off = wrap ? (pos + i) : ((pos + i) & rmask);
        x86_cpu_phys_wr8 (&x86_cpus[0], rl.rbstart + off, frame[i]);
    }

    rl.cbr = (uint16)((pos + stride) & rmask);
    rl.isr |= RL_INT_ROK;
    rl_update_irq ();
}

static void rl_clip_rx_cb (void *ctx, const uint8_t *frame, uint32_t flen)
{
    (void)ctx;
    rl_rx_deliver (frame, flen);
}

static void rl_tx_send (int idx)
{
    uint32 tsd = rl.tsd[idx];
    uint32 len = tsd & 0x1FFFu;
    if (!(rl.cr & RL_CR_TE) || len == 0 || len > 1792u) {
        rl.tsd[idx] |= 0x0000A000u; /* OWN | TOK */
        return;
    }

    uint8 buf[1792];
    memset (buf, 0, sizeof (buf));
    uint32 pa = rl.tsad[idx];
    for (uint32 i = 0; i < len; i++)
        buf[i] = x86_cpu_phys_rd8 (&x86_cpus[0], pa + i);

    uint32 send_len = (len < ETH_MIN_PACKET) ? ETH_MIN_PACKET : len;
    if (((rl.tcr >> 17) & 3u) == 3u) {
        /* Internal loopback */
        rl_rx_deliver (buf, send_len);
    } else if (rl_eth_attached) {
        if (!x86_clip_handle_tx (buf, send_len, rl_clip_rx_cb, NULL)) {
            ETH_PACK pkt;
            memset (&pkt, 0, sizeof (pkt));
            pkt.len = (send_len > ETH_MAX_PACKET) ? ETH_MAX_PACKET : send_len;
            memcpy (pkt.msg, buf, pkt.len);
            eth_write (&rl_eth, &pkt, NULL);
        }
    }

    rl.tsd[idx] = (tsd & 0xFFFF1FFFu) | 0x0000A000u; /* OWN (13) | TOK (15) */
    rl.isr |= RL_INT_TOK;
    rl_poll_us = X86_SLEEP_NIC_ACTIVE_US;
    rl_next_poll_ns = 0ull;
    rl_update_irq ();
}

void x86_rtl8139_poll (void)
{
    if (!rl_eth_attached || !(rl.cr & RL_CR_RE)) {
        rl_poll_us = X86_SLEEP_NIC_ACTIVE_US;
        rl_next_poll_ns = 0ull;
        return;
    }
    t_bool sleep_on = x86_periph_sleep_enabled ();
    t_uint64 now_ns = x86_monotonic_ns ();
    if (sleep_on && rl_next_poll_ns != 0ull && now_ns < rl_next_poll_ns)
        return;
    ETH_PACK pkt;
    int got = 0;
    for (int n = 0; n < 8; n++) {
        if (eth_read (&rl_eth, &pkt, NULL) <= 0)
            break;
        if (pkt.len > 0) {
            rl_rx_deliver (pkt.msg, (uint32)pkt.len);
            got++;
        }
    }
    if (got > 0) {
        rl_poll_us = X86_SLEEP_NIC_ACTIVE_US;
        rl_next_poll_ns = sleep_on ? (now_ns + (t_uint64)rl_poll_us * 1000ull) : 0ull;
    } else if (sleep_on) {
        uint32 prev = rl_poll_us;
        rl_poll_us = x86_sleep_nic_backoff (rl_poll_us);
        if (rl_poll_us != prev)
            X86_SLEEP_TRACE ("RTL8139 idle backoff %u -> %u us", prev, rl_poll_us);
        rl_next_poll_ns = now_ns + (t_uint64)rl_poll_us * 1000ull;
    } else {
        rl_poll_us = X86_SLEEP_NIC_ACTIVE_US;
        rl_next_poll_ns = 0ull;
    }
}

t_bool x86_rtl8139_is_attached (void)
{
    return rl_eth_attached;
}

uint32 x86_rtl8139_pci_rd (uint32 reg)
{
    switch (reg & 0xFCu) {
    case 0x00u: return 0x813910ECu; /* Realtek RTL8139 */
    case 0x04u: return (uint32)rl.pci_cmd | 0x02000000u; /* Medium DEVSEL */
    case 0x08u: return 0x02000010u; /* Ethernet controller, rev 0x10 (RTL8139C) */
    case 0x10u: return rl.bar0_probe ? 0xFFFFFF01u : rl.bar0;
    case 0x2Cu: return 0x813910ECu; /* Subsystem Vendor/Device ID */
    case 0x3Cu: return (uint32)rl.irq_line | 0x00000100u; /* INTA# */
    default:    return 0x00000000u;
    }
}

void x86_rtl8139_pci_wr (uint32 reg, uint32 val)
{
    switch (reg & 0xFCu) {
    case 0x04u:
        rl.pci_cmd = (uint16)(val & 0xFFFFu);
        break;
    case 0x10u:
        if (val == 0xFFFFFFFFu) {
            rl.bar0_probe = TRUE;
        } else {
            rl.bar0_probe = FALSE;
            rl.bar0 = (val & 0x0000FF00u) | 0x01u;
            x86_io_port_tabs_clear ();
        }
        break;
    case 0x3Cu:
        rl.irq_line = (uint8)(val & 0xFFu);
        break;
    default:
        break;
    }
}

static uint8 rl_rd8 (uint16 off)
{
    if (off <= 0x05u) return rl.mac[off];
    if (off >= 0x08u && off <= 0x0Fu) return rl.mar[off - 0x08u];
    if (off >= 0x10u && off <= 0x1Fu)
        return (uint8)(rl.tsd[(off - 0x10u) >> 2] >> (((off & 3u)) * 8u));
    if (off >= 0x20u && off <= 0x2Fu)
        return (uint8)(rl.tsad[(off - 0x20u) >> 2] >> (((off & 3u)) * 8u));
    if (off >= 0x30u && off <= 0x33u)
        return (uint8)(rl.rbstart >> ((off - 0x30u) * 8u));
    switch (off) {
    case 0x37u: {
        uint32 rmask = rl_ring_size () - 1u;
        t_bool empty = (((uint32)rl.capr + 16u) & rmask) == ((uint32)rl.cbr & rmask);
        return (uint8)((rl.cr & (uint8)~RL_CR_BUFE) | (empty ? RL_CR_BUFE : 0u));
    }
    case 0x38u: return (uint8)(rl.capr & 0xFFu);
    case 0x39u: return (uint8)(rl.capr >> 8);
    case 0x3Au: return (uint8)(rl.cbr & 0xFFu);
    case 0x3Bu: return (uint8)(rl.cbr >> 8);
    case 0x3Cu: return (uint8)(rl.imr & 0xFFu);
    case 0x3Du: return (uint8)(rl.imr >> 8);
    case 0x3Eu: return (uint8)(rl.isr & 0xFFu);
    case 0x3Fu: return (uint8)(rl.isr >> 8);
    case 0x40u: case 0x41u: case 0x42u: case 0x43u:
        return (uint8)(rl.tcr >> ((off - 0x40u) * 8u));
    case 0x44u: case 0x45u: case 0x46u: case 0x47u:
        return (uint8)(rl.rcr >> ((off - 0x44u) * 8u));
    case 0x50u: return rl.cfg9346;
    case 0x51u: return rl.config0;
    case 0x52u: return rl.config1;
    case 0x58u: return 0x00u; /* MEDIASTATUS: Link OK (bit2=0), 100Mbps (bit3=0) */
    case 0x59u: return rl.config3;
    case 0x5Au: return rl.config4;
    case 0x5Bu: return rl.hltclk;
    case 0x62u: return (uint8)(rl.bmcr & 0xFFu);
    case 0x63u: return (uint8)(rl.bmcr >> 8);
    case 0x64u: return (uint8)(rl.bmsr & 0xFFu);
    case 0x65u: return (uint8)(rl.bmsr >> 8);
    case 0x66u: return (uint8)(rl.anar & 0xFFu);
    case 0x67u: return (uint8)(rl.anar >> 8);
    case 0x68u: return (uint8)(rl.anlpar & 0xFFu);
    case 0x69u: return (uint8)(rl.anlpar >> 8);
    case 0x6Au: return (uint8)(rl.aner & 0xFFu);
    case 0x6Bu: return (uint8)(rl.aner >> 8);
    case 0xD8u: return rl.config5;
    default:    return 0x00u;
    }
}

static t_bool rl_io_rd (uint16 port, uint32 size, uint32 *out)
{
    if (!rl_eth_attached)
        return FALSE;
    uint16 base = (uint16)(rl.bar0 & 0xFF00u);
    if (base == 0 || port < base || port >= (uint16)(base + 0x100u))
        return FALSE;
    uint16 off = (uint16)(port - base);
    uint32 v = 0;
    for (uint32 i = 0; i < size; i++)
        v |= ((uint32)rl_rd8 ((uint16)((off + i) & 0xFFu))) << (i * 8u);
    *out = v;
    return TRUE;
}

static t_bool rl_io_wr (uint16 port, uint32 val, uint32 size)
{
    if (!rl_eth_attached)
        return FALSE;
    uint16 base = (uint16)(rl.bar0 & 0xFF00u);
    if (base == 0 || port < base || port >= (uint16)(base + 0x100u))
        return FALSE;
    uint16 off = (uint16)(port - base);

    if (size == 4u) {
        if (off >= 0x10u && off <= 0x1Cu && (off & 3u) == 0u) {
            int idx = (int)((off - 0x10u) >> 2);
            rl.tsd[idx] = val;
            if (!(val & 0x00002000u)) /* Host cleared OWN -> start TX */
                rl_tx_send (idx);
            return TRUE;
        }
        if (off >= 0x20u && off <= 0x2Cu && (off & 3u) == 0u) {
            rl.tsad[(off - 0x20u) >> 2] = val;
            return TRUE;
        }
        if (off == 0x30u) {
            rl.rbstart = val;
            return TRUE;
        }
        if (off == 0x40u) {
            rl.tcr = (val & 0x03FFFFFFu) | 0x74000000u; /* Preserve HWVERID=RTL8139C */
            return TRUE;
        }
        if (off == 0x44u) {
            rl.rcr = val;
            rl_update_filter ();
            return TRUE;
        }
        if (off == 0x00u || off == 0x04u) {
            for (uint32 i = 0; i < 4u && (off + i) < 6u; i++)
                rl.mac[off + i] = (uint8)((val >> (i * 8u)) & 0xFFu);
            rl_update_filter ();
            return TRUE;
        }
        if (off == 0x08u || off == 0x0Cu) {
            for (uint32 i = 0; i < 4u; i++)
                rl.mar[(off - 0x08u) + i] = (uint8)((val >> (i * 8u)) & 0xFFu);
            return TRUE;
        }
    }

    if (size == 2u) {
        switch (off) {
        case 0x38u: rl.capr = (uint16)(val & 0xFFFFu); return TRUE;
        case 0x3Cu: rl.imr  = (uint16)(val & 0xFFFFu); rl_update_irq (); return TRUE;
        case 0x3Eu: rl.isr &= (uint16)~(val & 0xFFFFu); rl_update_irq (); return TRUE;
        case 0x62u:
            if (val & 0x8000u)
                rl.bmcr = 0x2100u;
            else
                rl.bmcr = (uint16)(val & 0x7FFFu);
            return TRUE;
        case 0x66u: rl.anar = (uint16)(val & 0xFFFFu); return TRUE;
        default: break;
        }
    }

    for (uint32 i = 0; i < size; i++) {
        uint16 o = (uint16)((off + i) & 0xFFu);
        uint8  b = (uint8)((val >> (i * 8u)) & 0xFFu);
        if (o <= 0x05u) {
            rl.mac[o] = b;
            rl_update_filter ();
        } else if (o >= 0x08u && o <= 0x0Fu) {
            rl.mar[o - 0x08u] = b;
        } else if (o == 0x37u) {
            if (b & RL_CR_RST)
                rl_soft_reset ();
            else
                rl.cr = (uint8)(b & (RL_CR_TE | RL_CR_RE));
        } else if (o == 0x38u) {
            rl.capr = (uint16)((rl.capr & 0xFF00u) | b);
        } else if (o == 0x39u) {
            rl.capr = (uint16)((rl.capr & 0x00FFu) | ((uint16)b << 8));
        } else if (o == 0x3Cu) {
            rl.imr = (uint16)((rl.imr & 0xFF00u) | b);
            rl_update_irq ();
        } else if (o == 0x3Du) {
            rl.imr = (uint16)((rl.imr & 0x00FFu) | ((uint16)b << 8));
            rl_update_irq ();
        } else if (o == 0x3Eu) {
            rl.isr &= (uint16)~b;
            rl_update_irq ();
        } else if (o == 0x3Fu) {
            rl.isr &= (uint16)~((uint16)b << 8);
            rl_update_irq ();
        } else if (o == 0x50u) {
            rl_ee_write (b);
        } else if (o == 0x51u) {
            rl.config0 = b;
        } else if (o == 0x52u) {
            rl.config1 = b;
        } else if (o == 0x59u) {
            rl.config3 = b;
        } else if (o == 0x5Au) {
            rl.config4 = b;
        } else if (o == 0x5Bu) {
            rl.hltclk = b;
        } else if (o == 0xD8u) {
            rl.config5 = b;
        }
    }
    return TRUE;
}

static const X86_PERIPH_OPS rtl8139_ops = {
    "RTL8139",
    rl_io_rd,
    rl_io_wr,
    NULL,
    NULL,
    rl_reset
};

void x86_rtl8139_register (void)
{
    x86_register_periph (&rtl8139_ops);
}

static t_stat rl_dev_reset (DEVICE *dptr)
{
    (void)dptr;
    rl_reset (&x86_bus);
    return SCPE_OK;
}

static t_stat rl_attach (UNIT *uptr, CONST char *cptr)
{
    t_stat r = eth_open (&rl_eth, cptr, &rl_dev, 0);
    if (r != SCPE_OK)
        return r;
    rl_eth_attached = TRUE;
    rl_poll_us = X86_SLEEP_NIC_ACTIVE_US;
    rl_next_poll_ns = 0ull;
    x86_io_port_tabs_clear ();
    eth_setcrc (&rl_eth, 0);
    uptr->filename = (char *)calloc (CBUFSIZE, sizeof (char));
    if (uptr->filename)
        strncpy (uptr->filename, cptr, CBUFSIZE - 1);
    uptr->flags |= UNIT_ATT;
    rl_update_filter ();
    return SCPE_OK;
}

static t_stat rl_detach (UNIT *uptr)
{
    if (!(uptr->flags & UNIT_ATT))
        return SCPE_OK;
    eth_close (&rl_eth);
    rl_eth_attached = FALSE;
    x86_io_port_tabs_clear ();
    free (uptr->filename);
    uptr->filename = NULL;
    uptr->flags &= ~UNIT_ATT;
    return SCPE_OK;
}

static UNIT rl_unit = { UDATA (NULL, UNIT_ATTABLE | UNIT_DISABLE, 0) };

static MTAB rl_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_NMO, 0, "ETH", NULL, NULL, &eth_show, NULL, "Display attachable Ethernet devices" },
    { 0 }
};

static const char *rl_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Realtek RTL8139C(L) PCI Fast Ethernet Adapter (PCI 00:03.0, IRQ 11)";
}

DEVICE rl_dev = {
    "RL", &rl_unit, NULL, rl_mod,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &rl_dev_reset,
    NULL, &rl_attach, &rl_detach,
    NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL,
    &rl_desc
};
