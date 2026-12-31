/* kn5800_xna.c: Clean-room DEC DEMNA (T2020) / DEBNI XNA Ethernet Adapter for KN5800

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
     [XMI]       DEC XMI (eXtended Memory Interconnect) Architecture Specification
                 (512KB per-node space, XDEV=0x00010C03, XBER, XFADR)
     [VAXBI]     DEC VAXBI System Architecture Reference Manual
                 (8KB per-node space, BIDEV=0x00010118 DEBNI, BICSR)
     [DEMNA]     DEC LANcontroller 400 / DEMNA (T2020) & DEBNI XNA Port Architecture
                 (XPD1/XPD2/XPST/XPUD/XPC/XPPD/XPP registers at +0x100 on XMI
                  and +0x1F8 on VAXBI; 1KB Port Data Block, Command/TX & RX rings)
     [KN5800SYS] DECsystem 5800 Series (5810/5820/5830/5840, Isis, KN5800)
                 XMI/VAXBI SMP System Manual
     [SIMH]      Open SIMH sim_ether.c Ethernet abstraction
*/

#include "kn05/kn05_defs.h"
#include "kn210/kn210_qbus_defs.h"
#include "mips_nfsd.h"
#include "sim_ether.h"
#include <string.h>

#define XNA_XDEV_ID         0x00010C03u /* [XMI] DEMNA (T2020) */
#define XNA_BIDEV_ID        0x00010118u /* [VAXBI] DEBNI (XNA on VAXBI) */

/* [DEMNA] Port Status (XPST) state codes */
#define XNA_XPST_UNINIT     0x00000001u
#define XNA_XPST_INIT       0x00000002u

/* [DEMNA] Port Control (XPC) commands */
#define XNA_XPC_INIT        0x00000001u

/* [DEMNA] Descriptor flags in byte +3 */
#define XNA_DESC_OWN        0x80u       /* 1 = Host owns, 0 = Adapter owns */
#define XNA_DESC_ERR        0x40u       /* 1 = Error */
#define XNA_DESC_CMD        0x20u       /* 1 = Command, 0 = Ethernet TX */

/* [DEMNA] Port command opcodes */
#define XNA_CMD_PARAM       2u
#define XNA_CMD_RDCNTR      3u
#define XNA_CMD_ZRCNTR      4u
#define XNA_CMD_START_USER  7u
#define XNA_CMD_CHG_USER    8u
#define XNA_CMD_STOP_USER   9u

#define XNA_RING_BYTES      1024u
#define XNA_RX_DESC_SIZE    16u
#define XNA_RX_ENTRIES      (XNA_RING_BYTES / XNA_RX_DESC_SIZE) /* 64 */
#define XNA_MAX_SEGS        12u
#define XNA_MAX_MC          12u

extern void kn5800_xna_irq_notify(void);

static ETH_DEV *xna_eth = NULL;
static ETH_MAC xna_mac = { 0x08, 0x00, 0x2B, 0x58, 0x00, 0x08 };
static ETH_MAC xna_filter_macs[1 + XNA_MAX_MC];
static uint32 xna_filter_cnt = 1u;
static t_bool xna_promisc = FALSE;
static t_bool xna_all_multi = FALSE;

static uint32 xna_xpst = XNA_XPST_UNINIT;
static uint32 xna_xpc = 0;
static uint32 xna_xpd1 = 0;
static uint32 xna_xpd2 = 0;
static uint32 xna_xpud = 0;
static uint32 xna_xppd = 0;
static uint32 xna_xpp = 0;

/* [DEMNA] Port Data Block & Ring state */
static uint32 xna_pdb_pa = 0;
static uint32 xna_cmd_ring_pa = 0;
static uint32 xna_cmd_entry_sz = 104u;
static uint32 xna_cmd_entries = 9u;
static uint32 xna_cmd_idx = 0;
static uint32 xna_rx_ring_pa = 0;
static uint32 xna_rx_idx = 0;
static uint32 xna_rx_vec = 0x0140u;
static uint32 xna_rx_ipl = 1u;
static uint32 xna_cmd_vec = 0x0140u;
static uint32 xna_cmd_ipl = 1u;
static t_bool xna_irq = FALSE;
static t_bool xna_irq_armed = TRUE;
static uint32 xna_comp_cnt = 0xFFFFFFFFu; /* [DEMNA]: completion counter (matches host sc_intrcnt init -1) */
static uint32 xna_irq_vec = 0x0140u;
static uint32 xna_irq_ipl = 1u;

static t_stat xna_svc(UNIT *uptr);
static t_stat xna_cmd_svc(UNIT *uptr);
static t_stat xna_reset(DEVICE *dptr);
static t_stat xna_attach(UNIT *uptr, CONST char *cptr);
static t_stat xna_detach(UNIT *uptr);
static t_stat xna_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xna_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static const char *xna_description(DEVICE *dptr);

static UNIT xna_unit[] = {
    { UDATA(&xna_svc, UNIT_ATTABLE | UNIT_IDLE, 0) },
    { UDATA(&xna_cmd_svc, UNIT_DIS, 0), 500 }
};

static REG xna_reg[] = {
    { HRDATAD(XPST, xna_xpst, 32, "XNA Port Status") },
    { HRDATAD(XPC,  xna_xpc,  32, "XNA Port Control") },
    { HRDATAD(XPD1, xna_xpd1, 32, "XNA Port Data 1") },
    { HRDATAD(XPD2, xna_xpd2, 32, "XNA Port Data 2") },
    { HRDATAD(XPUD, xna_xpud, 32, "XNA Port User Data") },
    { HRDATAD(XPPD, xna_xppd, 32, "XNA Port Cmd/TX Poll") },
    { HRDATAD(XPP,  xna_xpp,  32, "XNA Port RX Poll") },
    { HRDATAD(PDB,  xna_pdb_pa, 32, "Port Data Block PA") },
    { NULL }
};

static MTAB xna_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "DEC DEMNA (T2020) / DEBNI XNA Ethernet, Node 8 / VAXBI11, S/N KN58-XNA-0008", NULL, NULL, NULL, NULL, "Display XNA info" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "MAC", "MAC=xx:xx:xx:xx:xx:xx",
      &xna_set_mac, &xna_show_mac, NULL, "Display or set XNA MAC address" },
    { 0 }
};

static DEBTAB xna_deb[] = {
    { "REG", 0x01, "Register accesses" },
    { "ETH", 0x02, "Ethernet frames" },
    { "CMD", 0x04, "Port commands & PDB" },
    { NULL, 0 }
};

DEVICE xna_dev = {
    "XNA", xna_unit, xna_reg, xna_mod,
    2, 16, 16, 4, 16, 32,
    NULL, NULL, &xna_reset,
    NULL, &xna_attach, &xna_detach,
    NULL, DEV_DISABLE | DEV_NET | DEV_DEBUG, 0, xna_deb,
    NULL, NULL, NULL, NULL, NULL, &xna_description
};

static const char *xna_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC DEMNA (T2020) / DEBNI XNA Ethernet Adapter (XMI Node 8 / VAXBI11, S/N KN58-XNA-0008)";
}

static uint16 le16_get(const uint8 *p)
{
    return (uint16)((uint32)p[0] | ((uint32)p[1] << 8));
}

static uint32 le32_get(const uint8 *p)
{
    return (uint32)p[0] | ((uint32)p[1] << 8) |
           ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
}

static void xna_load_mac_regs(void)
{
    /* [DEMNA]: In XPST_UNINIT state, XPD1 holds MAC[0..3] and XPD2 holds MAC[4..5] */
    xna_xpd1 = (uint32)xna_mac[0] |
               ((uint32)xna_mac[1] << 8) |
               ((uint32)xna_mac[2] << 16) |
               ((uint32)xna_mac[3] << 24);
    xna_xpd2 = (uint32)xna_mac[4] |
               ((uint32)xna_mac[5] << 8);
}

const uint8 *kn5800_xna_get_mac(void)
{
    return xna_mac;
}

static void xna_apply_filter(void)
{
    if (xna_eth == NULL)
        return;
    memcpy(xna_filter_macs[0], xna_mac, sizeof(ETH_MAC));
    if (xna_filter_cnt < 1u)
        xna_filter_cnt = 1u;
    eth_filter(xna_eth, xna_filter_cnt, xna_filter_macs,
               xna_all_multi ? 1 : 0, xna_promisc ? 1 : 0);
}

static void xna_raise_irq(uint32 vec, uint32 ipl)
{
    xna_irq_vec = vec & 0xFFFCu;
    xna_irq_ipl = ipl & 0x03u;
    /* [DEMNA]: Only assert a new interrupt when armed; stays disarmed until
       the host writes its processed completion counter to XPD2 at the end
       of xnaintr(). Prevents nested re-entry while xnaintr() is active. */
    if (!xna_irq_armed)
        return;
    xna_irq_armed = FALSE;
    xna_irq = TRUE;
    kn5800_xna_irq_notify();
}

static void xna_clear_irq(void)
{
    if (xna_irq) {
        xna_irq = FALSE;
        kn5800_xna_irq_notify();
    }
}

static void xna_ack_intrcnt(uint32 host_cnt)
{
    if (host_cnt != xna_comp_cnt) {
        /* More completions occurred while xnaintr() was running; re-trigger */
        xna_irq_armed = FALSE;
        xna_irq = TRUE;
        kn5800_xna_irq_notify();
    } else {
        xna_irq_armed = TRUE;
        xna_clear_irq();
    }
}

static void xna_init_port(void)
{
    uint8 pdb[64];
    uint8 rev[8] = { 'S', 'I', 'M', 'H', 'X', 'N', 'A', '1' };
    uint16 rx_iv, cmd_iv;

    xna_pdb_pa = xna_xpd1 & 0x1FFFFFFFu;
    memset(pdb, 0, sizeof(pdb));
    Map_ReadB(xna_pdb_pa, (int32)sizeof(pdb), pdb);

    xna_cmd_ring_pa = le32_get(pdb + 0x04) & 0x1FFFFFFFu;
    xna_cmd_entry_sz = le16_get(pdb + 0x0A);
    if (xna_cmd_entry_sz < 16u || xna_cmd_entry_sz > 256u)
        xna_cmd_entry_sz = 104u;
    xna_cmd_entries = XNA_RING_BYTES / xna_cmd_entry_sz;
    if (xna_cmd_entries == 0u)
        xna_cmd_entries = 9u;
    xna_rx_ring_pa = le32_get(pdb + 0x0C) & 0x1FFFFFFFu;

    rx_iv = le16_get(pdb + 0x24);
    cmd_iv = le16_get(pdb + 0x28);
    xna_rx_vec = (uint32)(rx_iv & 0xFFFCu);
    xna_rx_ipl = (uint32)(rx_iv & 0x0003u);
    xna_cmd_vec = (uint32)(cmd_iv & 0xFFFCu);
    xna_cmd_ipl = (uint32)(cmd_iv & 0x0003u);

    xna_cmd_idx = 0;
    xna_rx_idx = 0;
    xna_comp_cnt = 0xFFFFFFFFu;
    xna_irq_armed = TRUE;

    /* [DEMNA]: Write 8-byte firmware/HW revision block at PDB+0x34..0x3B */
    Map_WriteB(xna_pdb_pa + 0x34u, 8, rev);

    xna_xpst = XNA_XPST_INIT;
    xna_clear_irq();

    sim_debug(0x04, &xna_dev,
              "INIT pdb=0x%08X cmd_ring=0x%08X(%ux%uB) rx_ring=0x%08X rx_vec=0x%04X(ipl=%u) cmd_vec=0x%04X(ipl=%u)\n",
              xna_pdb_pa, xna_cmd_ring_pa, xna_cmd_entries, xna_cmd_entry_sz,
              xna_rx_ring_pa, xna_rx_vec, xna_rx_ipl, xna_cmd_vec, xna_cmd_ipl);

    if (xna_eth != NULL)
        sim_activate_after(&xna_unit[0], 1000);
}

static void xna_handle_cmd(uint32 buf_pa, uint32 buf_len)
{
    uint8 cbuf[256];
    uint32 n = (buf_len > sizeof(cbuf)) ? (uint32)sizeof(cbuf) : buf_len;
    uint32 opcode;

    memset(cbuf, 0, sizeof(cbuf));
    if (n > 0u)
        Map_ReadB(buf_pa, (int32)n, cbuf);
    opcode = le32_get(cbuf);

    sim_debug(0x04, &xna_dev, "CMD opcode=%u buf_pa=0x%08X len=%u\n",
              opcode, buf_pa, buf_len);

    if (opcode == XNA_CMD_PARAM && n >= 26u) {
        /* [DEMNA]: PARAM command supplies physical MAC at +20..+25 */
        if ((cbuf[20] | cbuf[21] | cbuf[22] | cbuf[23] | cbuf[24] | cbuf[25]) != 0u) {
            memcpy(xna_mac, cbuf + 20, 6);
            xna_apply_filter();
        }
    } else if ((opcode == XNA_CMD_START_USER || opcode == XNA_CMD_CHG_USER) && n >= 20u) {
        uint8 uflags = cbuf[7];
        uint16 mc_cnt = le16_get(cbuf + 16);
        uint32 i;
        xna_promisc = (uflags & 0x08u) != 0u;
        xna_all_multi = (uflags & 0x04u) != 0u;
        if ((cbuf[8] | cbuf[9] | cbuf[10] | cbuf[11] | cbuf[12] | cbuf[13]) != 0u)
            memcpy(xna_mac, cbuf + 8, 6);
        if (mc_cnt > XNA_MAX_MC)
            mc_cnt = XNA_MAX_MC;
        xna_filter_cnt = 1u;
        for (i = 0; i < mc_cnt && (20u + (i + 1u) * 6u) <= n; i++) {
            memcpy(xna_filter_macs[xna_filter_cnt], cbuf + 20u + i * 6u, 6);
            xna_filter_cnt++;
        }
        xna_apply_filter();
    } else if (opcode == XNA_CMD_RDCNTR || opcode == XNA_CMD_ZRCNTR) {
        /* Zero counter block payload past 4-byte opcode */
        if (buf_len > 4u) {
            uint8 zeros[256];
            uint32 rem = buf_len - 4u;
            uint32 pa = buf_pa + 4u;
            memset(zeros, 0, sizeof(zeros));
            while (rem > 0u) {
                uint32 chunk = (rem > sizeof(zeros)) ? (uint32)sizeof(zeros) : rem;
                Map_WriteB(pa, (int32)chunk, zeros);
                pa += chunk;
                rem -= chunk;
            }
        }
    }
}

static t_bool xna_deliver_rx(const uint8 *data, uint32 len)
{
    uint8 desc[XNA_RX_DESC_SIZE];
    uint32 dpa, buf_pa, rx_len, wire_len, desc_max;

    if (xna_xpst != XNA_XPST_INIT || xna_rx_ring_pa == 0u)
        return FALSE;

    dpa = xna_rx_ring_pa + xna_rx_idx * XNA_RX_DESC_SIZE;
    Map_ReadB(dpa, XNA_RX_DESC_SIZE, desc);
    if ((desc[3] & XNA_DESC_OWN) != 0u)
        return FALSE; /* No adapter-owned RX descriptor available */

    rx_len = len;
    if (rx_len < ETH_MIN_PACKET)
        rx_len = ETH_MIN_PACKET;
    if (rx_len > ETH_MAX_PACKET)
        rx_len = ETH_MAX_PACKET;

    desc_max = (uint32)desc[0] | ((uint32)desc[1] << 8);
    if (desc_max > 0u && rx_len > desc_max)
        rx_len = desc_max;

    buf_pa = le32_get(desc + 4) & 0x1FFFFFFFu;
    Map_WriteB(buf_pa, (int32)rx_len, data);

    /* [DEMNA]: RX descriptor length includes 4-byte Ethernet FCS (stripped by xnaread) */
    wire_len = rx_len + 4u;
    desc[0] = (uint8)(wire_len & 0xFFu);
    desc[1] = (uint8)((wire_len >> 8) & 0xFFu);
    desc[2] = 0;
    desc[3] = (uint8)((desc[3] & ~XNA_DESC_ERR) | XNA_DESC_OWN);
    Map_WriteB(dpa, 4, desc);

    sim_debug(0x02, &xna_dev, "rx %u bytes (wire=%u) -> idx=%u buf=0x%08X\n",
              rx_len, wire_len, xna_rx_idx, buf_pa);

    xna_rx_idx = (xna_rx_idx + 1u) % XNA_RX_ENTRIES;
    xna_comp_cnt++;
    return TRUE;
}

static void xna_deliver_nfsd_rx(const uint8 *frame, uint32 flen)
{
    uint8 padded[ETH_MAX_PACKET];
    const uint8 *src = frame;
    if (flen < ETH_MIN_PACKET) {
        memset(padded, 0, ETH_MIN_PACKET);
        if (flen > 0u)
            memcpy(padded, frame, flen);
        src = padded;
        flen = ETH_MIN_PACKET;
    }
    (void)xna_deliver_rx(src, flen);
}

static void xna_process_cmd_ring(void)
{
    uint32 processed = 0;
    t_bool did_any = FALSE;

    if (xna_xpst != XNA_XPST_INIT || xna_cmd_ring_pa == 0u)
        return;

    while (processed < xna_cmd_entries) {
        uint8 desc[128];
        uint32 dpa = xna_cmd_ring_pa + xna_cmd_idx * xna_cmd_entry_sz;
        uint32 dsz = (xna_cmd_entry_sz > sizeof(desc)) ? (uint32)sizeof(desc) : xna_cmd_entry_sz;

        Map_ReadB(dpa, (int32)dsz, desc);
        if ((desc[3] & XNA_DESC_OWN) != 0u) {
            if (processed == 0u)
                sim_debug(0x04, &xna_dev, "cmd ring empty at idx=%u dpa=0x%08X hdr=%02x %02x %02x %02x\n",
                          xna_cmd_idx, dpa, desc[0], desc[1], desc[2], desc[3]);
            break; /* Host still owns this entry */
        }

        if ((desc[3] & XNA_DESC_CMD) != 0u) {
            uint32 buf_pa = le32_get(desc + 8) & 0x1FFFFFFFu;
            uint32 buf_len = le16_get(desc + 14);
            xna_handle_cmd(buf_pa, buf_len);
        } else {
            /* [DEMNA]: Ethernet TX descriptor with 1..12 gather segments at +8 */
            ETH_PACK tx_pkt;
            uint32 seg_cnt = desc[1];
            uint32 total = 0;
            uint32 s;

            memset(&tx_pkt, 0, sizeof(tx_pkt));
            if (seg_cnt > XNA_MAX_SEGS)
                seg_cnt = XNA_MAX_SEGS;
            for (s = 0; s < seg_cnt; s++) {
                uint32 soff = 8u + s * 8u;
                uint32 spa, slen;
                if (soff + 8u > dsz)
                    break;
                spa = le32_get(desc + soff) & 0x1FFFFFFFu;
                slen = le16_get(desc + soff + 6u);
                if (total + slen > ETH_MAX_PACKET)
                    slen = (total < ETH_MAX_PACKET) ? (ETH_MAX_PACKET - total) : 0u;
                if (slen > 0u) {
                    Map_ReadB(spa, (int32)slen, tx_pkt.msg + total);
                    total += slen;
                }
            }
            if (total > 0u) {
                if (total < ETH_MIN_PACKET)
                    total = ETH_MIN_PACKET;
                tx_pkt.len = total;
                sim_debug(0x02, &xna_dev, "tx %u bytes (segs=%u dst=%02x:%02x:%02x:%02x:%02x:%02x type=%02x%02x)\n",
                          tx_pkt.len, seg_cnt,
                          tx_pkt.msg[0], tx_pkt.msg[1], tx_pkt.msg[2],
                          tx_pkt.msg[3], tx_pkt.msg[4], tx_pkt.msg[5],
                          tx_pkt.msg[12], tx_pkt.msg[13]);
                if (xna_eth != NULL) {
                    if (!mips_nfsd_handle_tx(tx_pkt.msg, tx_pkt.len, xna_deliver_nfsd_rx))
                        eth_write(xna_eth, &tx_pkt, NULL);
                }
            }
        }

        /* Complete descriptor: clear error, return ownership to host */
        desc[0] = 0;
        desc[2] = 0;
        desc[3] = (uint8)((desc[3] & ~XNA_DESC_ERR) | XNA_DESC_OWN);
        Map_WriteB(dpa, 4, desc);

        xna_cmd_idx = (xna_cmd_idx + 1u) % xna_cmd_entries;
        xna_comp_cnt++;
        processed++;
        did_any = TRUE;
    }

    if (did_any)
        xna_raise_irq(xna_cmd_vec, xna_cmd_ipl);
}

static t_bool xna_poll_rx(void)
{
    uint32 budget = 8u;
    t_bool got_any = FALSE;

    if (xna_eth == NULL || xna_xpst != XNA_XPST_INIT || xna_rx_ring_pa == 0u)
        return FALSE;

    while (budget-- > 0u) {
        uint8 desc[XNA_RX_DESC_SIZE];
        uint32 dpa = xna_rx_ring_pa + xna_rx_idx * XNA_RX_DESC_SIZE;
        ETH_PACK pkt;

        Map_ReadB(dpa, XNA_RX_DESC_SIZE, desc);
        if ((desc[3] & XNA_DESC_OWN) != 0u)
            break; /* No adapter-owned RX descriptor available */

        memset(&pkt, 0, sizeof(pkt));
        if (eth_read(xna_eth, &pkt, NULL) <= 0)
            break;

        if (!xna_deliver_rx(pkt.msg, pkt.len))
            break;
        got_any = TRUE;
    }

    if (got_any)
        xna_raise_irq(xna_rx_vec, xna_rx_ipl);

    return got_any;
}

static t_stat xna_svc(UNIT *uptr)
{
    if (xna_eth != NULL) {
        xna_poll_rx();
        sim_activate_after(uptr, (xna_xpst == XNA_XPST_INIT) ? 1000 : 5000);
    }
    return SCPE_OK;
}

/* [DEMNA]: Process CMD/TX ring asynchronously after XPPD doorbell write so
   completion IRQs never nest synchronously inside an active xnaintr/xnastart
   call (e.g. arpinput -> xnaoutput -> xnastart during RX delivery). */
static t_stat xna_cmd_svc(UNIT *uptr)
{
    (void)uptr;
    xna_process_cmd_ring();
    return SCPE_OK;
}

static t_stat xna_reset(DEVICE *dptr)
{
    (void)dptr;
    sim_cancel(&xna_unit[1]);
    xna_xpst = XNA_XPST_UNINIT;
    xna_xpc = 0;
    xna_xpud = 0;
    xna_xppd = 0;
    xna_xpp = 0;
    xna_pdb_pa = 0;
    xna_cmd_ring_pa = 0;
    xna_cmd_entry_sz = 104u;
    xna_cmd_entries = 9u;
    xna_cmd_idx = 0;
    xna_rx_ring_pa = 0;
    xna_rx_idx = 0;
    xna_promisc = FALSE;
    xna_all_multi = FALSE;
    xna_filter_cnt = 1u;
    xna_load_mac_regs();
    xna_comp_cnt = 0xFFFFFFFFu;
    xna_irq_armed = TRUE;
    xna_irq = FALSE;
    xna_apply_filter();
    return SCPE_OK;
}

static t_stat xna_attach(UNIT *uptr, CONST char *cptr)
{
    t_stat st;
    if (xna_eth == NULL)
        xna_eth = (ETH_DEV *)calloc(1, sizeof(ETH_DEV));
    if (xna_eth == NULL)
        return SCPE_MEM;
    st = eth_open(xna_eth, cptr, &xna_dev, 0);
    if (st != SCPE_OK) {
        free(xna_eth);
        xna_eth = NULL;
        return st;
    }
    xna_filter_cnt = 1u;
    xna_apply_filter();
    uptr->flags |= UNIT_ATT;
    uptr->filename = (char *)calloc(1, strlen(cptr) + 1);
    if (uptr->filename != NULL)
        strcpy(uptr->filename, cptr);
    sim_activate_after(uptr, 2000);
    return SCPE_OK;
}

static t_stat xna_detach(UNIT *uptr)
{
    sim_cancel(uptr);
    if (xna_eth != NULL) {
        eth_close(xna_eth);
        free(xna_eth);
        xna_eth = NULL;
    }
    uptr->flags &= ~UNIT_ATT;
    free(uptr->filename);
    uptr->filename = NULL;
    return SCPE_OK;
}

static t_stat xna_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    ETH_MAC new_mac;
    (void)uptr; (void)val; (void)desc;
    if (cptr == NULL)
        return SCPE_ARG;
    if (eth_mac_scan_ex(new_mac, cptr, uptr) != SCPE_OK)
        return SCPE_ARG;
    memcpy(xna_mac, new_mac, sizeof(ETH_MAC));
    if (xna_xpst == XNA_XPST_UNINIT)
        xna_load_mac_regs();
    xna_apply_filter();
    return SCPE_OK;
}

static t_stat xna_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    char buf[32];
    (void)uptr; (void)val; (void)desc;
    eth_mac_fmt(xna_mac, buf);
    fprintf(st, "MAC=%s", buf);
    return SCPE_OK;
}

static uint32 xna_port_read_word(uint32 reg_idx)
{
    switch (reg_idx) {
    case 0u: return xna_xpd1;
    case 1u: return xna_xpd2;
    case 2u: return xna_xpst;
    case 3u: return xna_xpud;
    case 4u: return xna_xpc;
    case 5u: return xna_xppd;
    case 6u: return xna_xpp;
    default: return 0u;
    }
}

static void xna_soft_reset(void)
{
    mips_event_cancel(&xna_unit[1]);
    xna_xpst = XNA_XPST_UNINIT;
    xna_cmd_idx = 0;
    xna_rx_idx = 0;
    xna_comp_cnt = 0xFFFFFFFFu;
    xna_irq_armed = TRUE;
    xna_load_mac_regs();
    xna_clear_irq();
}

static void xna_port_write_word(uint32 reg_idx, uint32 v)
{
    switch (reg_idx) {
    case 0u: /* XPD1: PDB physical address */
        xna_xpd1 = v;
        break;
    case 1u: /* XPD2: PDB high PA (init) or interrupt completion ack (runtime) */
        xna_xpd2 = v;
        if (xna_xpst == XNA_XPST_INIT)
            xna_ack_intrcnt(v);
        break;
    case 2u: /* XPST (read-only status) */
        break;
    case 3u: /* XPUD */
        xna_xpud = v;
        break;
    case 4u: /* XPC: Port Control */
        xna_xpc = v;
        if (v == XNA_XPC_INIT)
            xna_init_port();
        else
            xna_soft_reset();
        break;
    case 5u: /* XPPD: Command/Transmit Ring Poll Doorbell */
        xna_xppd = v;
        mips_event_activate(&xna_unit[1], xna_unit[1].wait);
        break;
    case 6u: /* XPP: Receive Ring Poll Doorbell */
        xna_xpp = v;
        xna_poll_rx();
        break;
    default:
        break;
    }
}

static t_uint64 xna_extract_lane(uint32 word, uint32 off, uint32 width)
{
    uint32 shift = (off & 3u) * 8u;
    uint32 mask = (width == 1u) ? 0xFFu : ((width == 2u) ? 0xFFFFu : 0xFFFFFFFFu);
    return (t_uint64)((word >> shift) & mask);
}

/* [XMI] [DEMNA]: XMI Node 8 register space (port regs at +0x100..+0x11B) */
t_bool kn5800_xna_read(uint32 off, uint32 width, t_uint64 *val)
{
    uint32 aligned = off & 0xFFFCu;
    uint32 word = 0u;
    if (aligned == 0x000u)
        word = XNA_XDEV_ID;
    else if (aligned == 0x004u || aligned == 0x008u)
        word = 0u; /* XBER (XMI_STF clear), XFADR */
    else if (aligned >= 0x100u && aligned <= 0x118u)
        word = xna_port_read_word((aligned - 0x100u) >> 2);
    *val = xna_extract_lane(word, off, width);
    sim_debug(0x01, &xna_dev, "xmi rd off=0x%04X w=%u -> 0x%08X\n", off, width, (uint32)*val);
    return TRUE;
}

t_bool kn5800_xna_write(uint32 off, uint32 width, t_uint64 val)
{
    uint32 aligned = off & 0xFFFCu;
    uint32 v = (uint32)val;
    (void)width;
    sim_debug(0x01, &xna_dev, "xmi wr off=0x%04X w=%u <- 0x%08X\n", off, width, v);
    if (aligned == 0x004u && (v & 0x00000002u) != 0u) /* [XMI]: XBER_NRST (bit 1) */
        xna_soft_reset();
    else if (aligned >= 0x100u && aligned <= 0x118u)
        xna_port_write_word((aligned - 0x100u) >> 2, v);
    return TRUE;
}

/* [VAXBI] [DEMNA]: VAXBI DEBNI register space:
   +0x000 BIDEV, +0x004 BICSR,
   +0x0F0 XPST (reg 2), +0x0F4 XPD1 (reg 0), +0x0F8 XPD2 (reg 1), +0x0FC XPUD (reg 3),
   +0x208 XPC  (reg 4), +0x20C XPPD (reg 5), +0x210 XPP  (reg 6). */
static int xna_bi_reg_idx(uint32 aligned)
{
    switch (aligned) {
    case 0x0F0u: return 2; /* XPST */
    case 0x0F4u: return 0; /* XPD1 */
    case 0x0F8u: return 1; /* XPD2 */
    case 0x0FCu: return 3; /* XPUD */
    case 0x208u: return 4; /* XPC  */
    case 0x20Cu: return 5; /* XPPD */
    case 0x210u: return 6; /* XPP  */
    default:     return -1;
    }
}

t_bool kn5800_xna_bi_read(uint32 off, uint32 width, t_uint64 *val)
{
    uint32 aligned = off & 0x1FFCu;
    uint32 word = 0u;
    int ridx = xna_bi_reg_idx(aligned);
    if (aligned == 0x000u)
        word = XNA_BIDEV_ID;
    else if (aligned == 0x004u)
        word = 0x00000001u; /* BICSR: node 1, BROKE (0x1000) clear */
    else if (ridx >= 0)
        word = xna_port_read_word((uint32)ridx);
    *val = xna_extract_lane(word, off, width);
    sim_debug(0x01, &xna_dev, "bi  rd off=0x%04X w=%u -> 0x%08X\n", off, width, (uint32)*val);
    return TRUE;
}

void kn5800_xna_bus_reset(void)
{
    xna_soft_reset();
}

t_bool kn5800_xna_bi_write(uint32 off, uint32 width, t_uint64 val)
{
    uint32 aligned = off & 0x1FFCu;
    uint32 v = (uint32)val;
    int ridx = xna_bi_reg_idx(aligned);
    (void)width;
    sim_debug(0x01, &xna_dev, "bi  wr off=0x%04X w=%u <- 0x%08X\n", off, width, v);
    if (aligned == 0x004u && (v & 0x0400u) != 0u) /* [VAXBI]: BICSR_NRST (bit 10) */
        xna_soft_reset();
    else if (ridx >= 0)
        xna_port_write_word((uint32)ridx, v);
    return TRUE;
}

t_bool kn5800_xna_irq_level(uint32 ipl)
{
    return xna_irq && (xna_irq_ipl == ipl);
}

uint32 kn5800_xna_iack(uint32 ipl)
{
    if (xna_irq && xna_irq_ipl == ipl) {
        xna_irq = FALSE;
        return xna_irq_vec;
    }
    return 0u;
}
