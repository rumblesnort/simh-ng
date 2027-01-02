/* alpha_tulip.c: DEC 21143 ("Tulip") 10/100 Ethernet Controller (ARM64 native target)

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
*/

#include "alpha_defs.h"
#include "alpha_sys_defs.h"
#include "alpha_nfsd.h"
#include "alpha_clip.h"
#include "alpha_sleep.h"
#include "sim_ether.h"
#include "sim_timer.h"

#define TU_MAX_NICS     4
#define TU_POLL_INTERVAL 5000                           /* RX poll interval (cycles) */
#define TU_SROM_SIZE    128                             /* 93LC46 64 x 16-bit words */

/* CSR offsets (8-byte stride) */
#define TU_CSR0         0x00u                           /* Bus Mode */
#define TU_CSR1         0x08u                           /* Transmit Poll Demand */
#define TU_CSR2         0x10u                           /* Receive Poll Demand */
#define TU_CSR3         0x18u                           /* Receive List Base Address */
#define TU_CSR4         0x20u                           /* Transmit List Base Address */
#define TU_CSR5         0x28u                           /* Status */
#define TU_CSR6         0x30u                           /* Operation Mode */
#define TU_CSR7         0x38u                           /* Interrupt Enable */
#define TU_CSR8         0x40u                           /* Missed Frames & Overflow */
#define TU_CSR9         0x48u                           /* Boot ROM / SROM / MII */
#define TU_CSR10        0x50u                           /* Boot ROM Address */
#define TU_CSR11        0x58u                           /* General-Purpose Timer */
#define TU_CSR12        0x60u                           /* SIA Status */
#define TU_CSR13        0x68u                           /* SIA Connectivity */
#define TU_CSR14        0x70u                           /* SIA TX and RX */
#define TU_CSR15        0x78u                           /* SIA General */

/* CSR0 bits */
#define CSR0_SWR        0x00000001u                     /* Software Reset */
#define CSR0_DSL_MASK   0x0000007Cu                     /* Descriptor Skip Length */
#define CSR0_TAP_MASK   0x000E0000u                     /* Transmit Automatic Polling */

/* CSR5 bits */
#define CSR5_TI         0x00000001u                     /* Transmit Interrupt */
#define CSR5_TPS        0x00000002u                     /* Transmit Process Stopped */
#define CSR5_TU         0x00000004u                     /* Transmit Buffer Unavailable */
#define CSR5_RI         0x00000040u                     /* Receive Interrupt */
#define CSR5_RU         0x00000080u                     /* Receive Buffer Unavailable */
#define CSR5_RPS        0x00000100u                     /* Receive Process Stopped */
#define CSR5_AIS        0x00008000u                     /* Abnormal Interrupt Summary */
#define CSR5_NIS        0x00010000u                     /* Normal Interrupt Summary */
#define CSR5_RS_MASK    0x000E0000u                     /* Receive Process State */
#define CSR5_TS_MASK    0x00700000u                     /* Transmit Process State */
#define CSR5_W1C_MASK   0x0001FFFFu                     /* Write-1-to-clear bits */

/* CSR6 bits */
#define CSR6_SR         0x00000002u                     /* Start/Stop Receive */
#define CSR6_PR         0x00000040u                     /* Promiscuous Mode */
#define CSR6_PM         0x00000080u                     /* Pass All Multicast */
#define CSR6_OM_MASK    0x00000C00u                     /* Operating Mode (loopback) */
#define CSR6_ST         0x00002000u                     /* Start/Stop Transmit */

/* CSR9 SROM bits */
#define CSR9_SR_CS      0x00000001u                     /* SROM Chip Select */
#define CSR9_SR_CLK     0x00000002u                     /* SROM Clock */
#define CSR9_SR_DI      0x00000004u                     /* SROM Data In */
#define CSR9_SR_DO      0x00000008u                     /* SROM Data Out */
#define CSR9_SR_SEL     0x00000800u                     /* Serial ROM Select */
#define CSR9_MII_MDC    0x00010000u                     /* MII Clock */
#define CSR9_MII_MDO    0x00020000u                     /* MII Data Out */
#define CSR9_MII_MDEN   0x00040000u                     /* MII Mode (1=read, 0=write) */
#define CSR9_MII_MDI    0x00080000u                     /* MII Data In */

/* Descriptor bits */
#define DES0_OWN        0x80000000u                     /* Owned by 21143 */
#define TDES0_ES        0x00008000u                     /* Error Summary */
#define TDES1_SET       0x08000000u                     /* Setup Packet */
#define TDES1_TCH       0x01000000u                     /* Second Address Chained */
#define TDES1_TER       0x02000000u                     /* Transmit End of Ring */
#define TDES1_FS        0x20000000u                     /* First Segment */
#define TDES1_LS        0x40000000u                     /* Last Segment */
#define TDES1_IC        0x80000000u                     /* Interrupt on Completion */
#define TDES1_TBS1_MASK 0x000007FFu
#define TDES1_TBS2_SHIFT 11

#define RDES0_ES        0x00008000u
#define RDES0_FS        0x00000200u
#define RDES0_LS        0x00000100u
#define RDES0_FL_SHIFT  16
#define RDES1_RCH       0x01000000u
#define RDES1_RER       0x02000000u
#define RDES1_RBS1_MASK 0x000007FFu
#define RDES1_RBS2_SHIFT 11

typedef struct {
    uint32 bus;
    uint32 slot;
    uint32 default_irq;
    uint32 asserted_irq;
    uint8  cfg[256];
    uint32 csr[16];
    uint32 rx_cur;
    uint32 tx_cur;
    uint8  srom[TU_SROM_SIZE];
    /* 93LC46 bit-bang state */
    uint32 srom_state;                                  /* 0=idle, 1=cmd, 2=data */
    uint32 srom_bits;
    uint32 srom_shift;
    uint32 srom_addr;
    uint16 srom_dout;
    uint32 srom_prev_clk;
    /* Ethernet backend */
    ETH_DEV eth;
    ETH_MAC mac;
    ETH_MAC filter_macs[16];
    int     filter_cnt;
    t_bool  attached;
    /* Loopback queue */
    ETH_PACK lb_pkt;
    t_bool   lb_pending;
    /* Demand-driven poll backoff (FB-029) */
    uint32   poll_us;
    } TU_NIC;

static TU_NIC tu_nics[TU_MAX_NICS];

static const uint32 tu_pci_slot_map[TU_MAX_NICS][3] = {
    /* { bus, slot, default_pyxis_irq_bit } */
    /* OS QUIRK (Linux miata_map_irq / sys_miata.c): TU0 moved from PCI1 slot 7 (IRQ 24) to PCI0 slot 3 (IRQ 8 / SRM irq 0).
       Linux hardcodes the onboard 21143 at 00:03.0 (IdSel 14) and misroutes PCI1 slot 7; DU, VMS, NetBSD, OpenBSD also expect 00:03.0. */
#ifdef ALPHA_CLIPPER
    /* OS QUIRK (NetBSD/OpenBSD dec_6600): place TU0 at PCI0 slot 3 (cfg3c = 8 -> DRIR bit 8)
       instead of slot 1 (cfg3c = 0), since BSD treats PCI IRQ 0 as "no IRQ". */
    { 0u,  3u,  8u },                                   /* TU0: PCI0 slot 3 (Clipper DRIR bit 8) */
#elif defined(ALPHA_ALCOR)
    { 0u,  6u, 13u },                                   /* TU0: PCI0 slot 6 (Alcor GRU bit 13) */
#elif defined(ALPHA_TURBOLASER)
    { 0u,  2u,  8u },                                   /* TU0: DWLPB Hose 0 slot 2 (IRQ 8) */
#else
    { 0u,  3u,  8u },                                   /* TU0: PCI0 slot 3 (real Miata onboard 21143, IdSel 14, Pyxis IRQ bit 8) */
#endif
    { 1u,  9u, 25u },                                   /* TU1: PCI1 slot 9 */
    { 1u, 10u, 26u },                                   /* TU2: PCI1 slot 10 */
    { 1u, 11u, 27u },                                   /* TU3: PCI1 slot 11 */
    };

static t_stat tu_svc (UNIT *uptr);
static t_stat tu_reset (DEVICE *dptr);
static t_stat tu_attach (UNIT *uptr, CONST char *cptr);
static t_stat tu_detach (UNIT *uptr);
static t_stat tu_set_mac (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat tu_show_mac (FILE *st, UNIT *uptr, int32 val, CONST void *desc);

static UNIT tu_units[TU_MAX_NICS] = {
    { UDATA (&tu_svc, UNIT_IDLE | UNIT_ATTABLE | UNIT_DISABLE, 0) },
    { UDATA (&tu_svc, UNIT_IDLE | UNIT_ATTABLE | UNIT_DISABLE | UNIT_DIS, 0) },
    { UDATA (&tu_svc, UNIT_IDLE | UNIT_ATTABLE | UNIT_DISABLE | UNIT_DIS, 0) },
    { UDATA (&tu_svc, UNIT_IDLE | UNIT_ATTABLE | UNIT_DISABLE | UNIT_DIS, 0) },
    };

static t_stat tu_show_serial (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
int idx = (int) (uptr - tu_units);
(void) val; (void) desc;
fprintf (st, "S/N=DE500-000%d", idx);
return SCPE_OK;
}

static const char *tu_description (DEVICE *dptr)
{
(void) dptr;
return "DEC 21143-PD (DE500-BA) Tulip 10/100 Ethernet controllers (1011:0019, PCI1 slots 7,9,10,11)";
}

static MTAB tu_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "DEC 21143-PD DE500-BA (1011:0019)", NULL,
      NULL, NULL, NULL, "Display Tulip NIC controller model" },
    { MTAB_XTD | MTAB_VDV, 0, "PCI1 slots 7,9,10,11", NULL,
      NULL, NULL, NULL, "Display PCI slots for TU0-TU3" },
    { MTAB_XTD | MTAB_VUN, 0, "MAC", "MAC",
      &tu_set_mac, &tu_show_mac, NULL, "MAC address (XX:XX:XX:XX:XX:XX)" },
    { MTAB_XTD | MTAB_VUN, 0, "SERIAL", NULL,
      NULL, &tu_show_serial, NULL, "Display NIC serial number" },
    { MTAB_XTD | MTAB_VDV | MTAB_NMO, 0, "ETH", NULL,
      NULL, &eth_show, NULL, "Display host Ethernet devices" },
    { 0 }
    };

static DEBTAB tu_deb[] = {
    { "ALL", 0xFFFFu, "All Tulip events" },
    { NULL, 0 }
    };

DEVICE tu_dev = {
    "TU", tu_units, NULL, tu_mod,
    TU_MAX_NICS, 16, 32, 1, 16, 8,
    NULL, NULL, &tu_reset, NULL, &tu_attach, &tu_detach,
    NULL, DEV_DISABLE | DEV_ETHER | DEV_DEBUG, 0, tu_deb,
    NULL, NULL, NULL, &eth_attach_help, NULL, &tu_description
    };

static void tu_build_srom (TU_NIC *nic, uint32 idx)
{
uint32 crc;
uint8 *s = nic->srom;

memset (s, 0, TU_SROM_SIZE);
/* Subsystem Vendor/Device ID (DEC DE500-BA) */
s[0]  = 0x11; s[1]  = 0x10;
s[2]  = 0x0A; s[3]  = 0x50;
/* Format v3, 1 controller */
s[18] = 0x03;
s[19] = 0x01;
/* Ethernet MAC address */
memcpy (s + 20, nic->mac, 6);
/* Controller 0 PCI device number + info leaf offset */
s[26] = (uint8) nic->slot;
s[27] = 30; s[28] = 0;
/* Info leaf at offset 30 (21143 format: ConnType, BlockCount, MediaBlocks; no 21140 GPR byte) */
s[30] = 0x00; s[31] = 0x08;                            /* Dynamic Autosense (0x0800) */
s[32] = 2;                                              /* 2 media blocks */
/* Block 1: 21143 Extended Type 2 (SIA 10BaseT, no EXT CSR13..15) */
s[33] = 0x86; s[34] = 0x02; s[35] = 0x00;               /* Len=6, Type=2, Media=10BaseT */
s[36] = 0x00; s[37] = 0x08;                             /* GP Control = 0x0800 */
s[38] = 0x00; s[39] = 0x00;                             /* GP Data = 0x0000 */
/* Block 2: 21143 Extended Type 4 (SYM 100BaseTX) */
s[40] = 0x88; s[41] = 0x04; s[42] = 0x03;               /* Len=8, Type=4, Media=100BaseTX */
s[43] = 0x00; s[44] = 0x00;                             /* GP Control */
s[45] = 0x00; s[46] = 0x00;                             /* GP Data */
s[47] = 0x70; s[48] = 0x00;                             /* Command: PS|PCS|SCR (0x0070) */

/* Standard DEC 21143 SROM CRC-16 (low 16 bits of Ethernet CRC-32 over bytes 0..125) */
crc = eth_crc32 (0u, s, 126) & 0xFFFFu;
s[126] = (uint8) (crc & 0xFFu);
s[127] = (uint8) ((crc >> 8) & 0xFFu);
(void) idx;
}

static void tu_init_pci_cfg (TU_NIC *nic, uint32 idx)
{
static const uint8 base_cfg[64] = {
    0x11, 0x10, 0x19, 0x00, 0x07, 0x00, 0x80, 0x02,     /* DEC 21143-PD */
    0x41, 0x00, 0x00, 0x02, 0x08, 0x20, 0x00, 0x00,     /* Rev 0x41, Ethernet */
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     /* BAR0 (IO), BAR1 (MEM) */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x11, 0x10, 0x0A, 0x50,     /* Subsys: DEC DE500-BA */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00      /* Int Pin = INTA# */
    };
memset (nic->cfg, 0, sizeof (nic->cfg));
memcpy (nic->cfg, base_cfg, 64);
nic->bus = tu_pci_slot_map[idx][0];
nic->slot = tu_pci_slot_map[idx][1];
nic->default_irq = tu_pci_slot_map[idx][2];
nic->asserted_irq = 64u;
#ifdef ALPHA_CLIPPER
if (idx == 0u) {
    nic->cfg[0x10] = 0x01u; nic->cfg[0x11] = 0x84u;     /* BAR0 = I/O 0x8400 */
    nic->cfg[0x15] = 0x10u; nic->cfg[0x17] = 0x09u;     /* BAR1 = MEM 0x09001000 */
    nic->cfg[0x3C] = 8u;                                /* Clipper DRIR bit 8 */
    }
#elif defined(ALPHA_ALCOR)
if (idx == 0u) {
    nic->cfg[0x10] = 0x01u; nic->cfg[0x11] = 0x84u;     /* BAR0 = I/O 0x8400 */
    nic->cfg[0x15] = 0x10u; nic->cfg[0x17] = 0x09u;     /* BAR1 = MEM 0x09001000 */
    nic->cfg[0x3C] = 13u;                               /* Alcor GRU bit 13 */
    }
#elif defined(ALPHA_TURBOLASER)
if (idx == 0u) {
    nic->cfg[0x10] = 0x01u; nic->cfg[0x11] = 0x84u;     /* BAR0 = I/O 0x8400 */
    nic->cfg[0x15] = 0x10u; nic->cfg[0x16] = 0x10u;     /* BAR1 = MEM 0x00101000 (< 0x08000000) */
    nic->cfg[0x3C] = 8u;                                /* DWLPB Hose 0 IRQ 8 */
    }
#endif
}

static void tu_ensure_init (void)
{
static t_bool initialized = FALSE;
uint32 i;
if (initialized)
    return;
initialized = TRUE;
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    memset (nic, 0, sizeof (*nic));
    nic->mac[0] = 0x08; nic->mac[1] = 0x00; nic->mac[2] = 0x2B;
    nic->mac[3] = 0x43; nic->mac[4] = 0x30; nic->mac[5] = (uint8) i;
    tu_init_pci_cfg (nic, i);
    tu_build_srom (nic, i);
    memcpy (nic->filter_macs[0], nic->mac, 6);
    nic->filter_cnt = 1;
    nic->csr[12] = 0x45E1D0C0u;                         /* Link up (100/10 LS=0), AN complete (0x5000), LPN */
    }
}

static uint32 tu_bar0 (const TU_NIC *nic)
{
return ((uint32) nic->cfg[0x10]) | (((uint32) nic->cfg[0x11]) << 8) |
       (((uint32) nic->cfg[0x12]) << 16) | (((uint32) nic->cfg[0x13]) << 24);
}

static uint32 tu_bar1 (const TU_NIC *nic)
{
return ((uint32) nic->cfg[0x14]) | (((uint32) nic->cfg[0x15]) << 8) |
       (((uint32) nic->cfg[0x16]) << 16) | (((uint32) nic->cfg[0x17]) << 24);
}

static t_bool tu_unit_enabled (uint32 idx)
{
if (tu_dev.flags & DEV_DIS)
    return FALSE;
return (tu_units[idx].flags & UNIT_DIS) == 0;
}

static void tu_eval_irq (TU_NIC *nic)
{
uint32 status = nic->csr[5] & 0x0000FFFFu;
uint32 enable = nic->csr[7] & 0x0000FFFFu;
/* [21143-HRM] §3.3.6: TI(0), TU(2), LNPANC(4), RI(6), ETI(10), ER(14) are Normal;
   TPS(1), TJT(3), UNF(5), RU(7), RPS(8), RWT(9), GTE(11), LNF(12), FBE(13) are Abnormal. */
uint32 nis = (status & enable & 0x00004855u) ? CSR5_NIS : 0u;
uint32 ais = (status & enable & 0x000037AAu) ? CSR5_AIS : 0u;
t_bool active;
uint32 irq_bit;

nic->csr[5] = (nic->csr[5] & ~(CSR5_NIS | CSR5_AIS)) | nis | ais;
active = (((nic->csr[5] & CSR5_NIS) != 0) && ((nic->csr[7] & CSR5_NIS) != 0)) ||
         (((nic->csr[5] & CSR5_AIS) != 0) && ((nic->csr[7] & CSR5_AIS) != 0));
irq_bit = pyxis_resolve_pci_irq (nic->cfg[0x3C], nic->default_irq);
sim_debug (1u, &tu_dev, "IRQ bit=%u (cfg3c=0x%02X) active=%d csr5=0x%08X csr7=0x%08X\n",
           irq_bit, nic->cfg[0x3C], active, nic->csr[5], nic->csr[7]);
pyxis_set_pci_irq (nic->cfg[0x3C], nic->default_irq, &nic->asserted_irq, active);
}

static uint32 tu_rd_le32 (const uint8 *p)
{
return ((uint32) p[0]) | (((uint32) p[1]) << 8) |
       (((uint32) p[2]) << 16) | (((uint32) p[3]) << 24);
}

static void tu_wr_le32 (uint8 *p, uint32 v)
{
p[0] = (uint8) (v & 0xFFu);
p[1] = (uint8) ((v >> 8) & 0xFFu);
p[2] = (uint8) ((v >> 16) & 0xFFu);
p[3] = (uint8) ((v >> 24) & 0xFFu);
}

static uint32 tu_next_desc (const TU_NIC *nic, uint32 cur, uint32 des1, uint32 buf2, uint32 base, uint32 ch_bit, uint32 er_bit)
{
uint32 dsl = ((nic->csr[0] & CSR0_DSL_MASK) >> 2) * 4u;
if (des1 & ch_bit)
    return buf2;
if (des1 & er_bit)
    return base;
return cur + 16u + dsl;
}

static void tu_apply_filter (TU_NIC *nic)
{
if (!nic->attached)
    return;
eth_filter (&nic->eth, nic->filter_cnt, nic->filter_macs,
            (nic->csr[6] & CSR6_PM) != 0,
            (nic->csr[6] & CSR6_PR) != 0);
}

static void tu_handle_setup (TU_NIC *nic, const uint8 *frame)
{
int i, j, cnt = 0;
for (i = 0; i < 16 && cnt < 16; i++) {
    const uint8 *p = frame + i * 12;
    ETH_MAC m;
    t_bool dup = FALSE;
    m[0] = p[0]; m[1] = p[1];
    m[2] = p[4]; m[3] = p[5];
    m[4] = p[8]; m[5] = p[9];
    /* Preserve broadcast (FF:FF:FF:FF:FF:FF) when explicitly loaded by the guest
       (e.g. Windows NT DC21X4.SYS) so eth_filter() passes broadcast ARP/DHCP frames. */
    for (j = 0; j < cnt; j++) {
        if (memcmp (nic->filter_macs[j], m, 6) == 0) {
            dup = TRUE;
            break;
            }
        }
    if (!dup) {
        memcpy (nic->filter_macs[cnt], m, 6);
        cnt++;
        }
    }
if (cnt == 0) {
    memcpy (nic->filter_macs[0], nic->mac, 6);
    cnt = 1;
    }
nic->filter_cnt = cnt;
sim_debug (1u, &tu_dev, "SETUP cnt=%d mac0=%02X:%02X:%02X:%02X:%02X:%02X\n",
           cnt, nic->filter_macs[0][0], nic->filter_macs[0][1], nic->filter_macs[0][2],
           nic->filter_macs[0][3], nic->filter_macs[0][4], nic->filter_macs[0][5]);
tu_apply_filter (nic);
}

static void tu_deliver_rx_ex (TU_NIC *nic, const uint8 *data, uint32 len, t_bool defer_irq)
{
uint8 des_raw[16];
uint8 fbuf[ETH_MAX_PACKET + 4u];
uint32 rdes0, rdes1, buf1, buf2, rbs1, rbs2, flen, total, crc, n1, n2;

if (!(nic->csr[6] & CSR6_SR) || nic->rx_cur == 0) {
    sim_debug (1u, &tu_dev, "RX drop SR/rx_cur csr6=0x%08X rx_cur=0x%08X len=%u\n",
               nic->csr[6], nic->rx_cur, len);
    return;
    }
if (!cia_dma_rd (nic->rx_cur, des_raw, 16u)) {
    sim_debug (1u, &tu_dev, "RX dma_rd fail rx_cur=0x%08X len=%u\n", nic->rx_cur, len);
    return;
    }
rdes0 = tu_rd_le32 (des_raw + 0);
if (!(rdes0 & DES0_OWN)) {
    sim_debug (1u, &tu_dev, "RX not owned rdes0=0x%08X rx_cur=0x%08X\n", rdes0, nic->rx_cur);
    nic->csr[5] |= CSR5_RU;
    if (!defer_irq) tu_eval_irq (nic);
    return;
    }
if (len > ETH_MAX_PACKET)
    len = ETH_MAX_PACKET;
flen = (len < ETH_MIN_PACKET) ? ETH_MIN_PACKET : len;
memcpy (fbuf, data, len);
if (flen > len)
    memset (fbuf + len, 0, flen - len);
crc = eth_crc32 (0u, fbuf, flen);
fbuf[flen + 0u] = (uint8) (crc & 0xFFu);
fbuf[flen + 1u] = (uint8) ((crc >> 8) & 0xFFu);
fbuf[flen + 2u] = (uint8) ((crc >> 16) & 0xFFu);
fbuf[flen + 3u] = (uint8) ((crc >> 24) & 0xFFu);
total = flen + 4u;

rdes1 = tu_rd_le32 (des_raw + 4);
buf1  = tu_rd_le32 (des_raw + 8);
buf2  = tu_rd_le32 (des_raw + 12);
rbs1  = rdes1 & RDES1_RBS1_MASK;
rbs2  = (rdes1 >> RDES1_RBS2_SHIFT) & RDES1_RBS1_MASK;
n1 = (total < rbs1) ? total : rbs1;
sim_debug (1u, &tu_dev, "RX deliver len=%u total=%u n1=%u buf1=0x%08X rdes1=0x%08X rx_cur=0x%08X\n",
           len, total, n1, buf1, rdes1, nic->rx_cur);
if (n1 > 0 && buf1 != 0)
    cia_dma_wr (buf1, fbuf, n1);
if (!(rdes1 & RDES1_RCH) && n1 < total && rbs2 > 0 && buf2 != 0) {
    n2 = ((total - n1) < rbs2) ? (total - n1) : rbs2;
    cia_dma_wr (buf2, fbuf + n1, n2);
    }
rdes0 = RDES0_FS | RDES0_LS | (total << RDES0_FL_SHIFT);
tu_wr_le32 (des_raw + 0, rdes0);
cia_dma_wr (nic->rx_cur, des_raw, 4u);
nic->rx_cur = tu_next_desc (nic, nic->rx_cur, rdes1, buf2, nic->csr[3], RDES1_RCH, RDES1_RER);
nic->csr[5] |= CSR5_RI;
if (!defer_irq) tu_eval_irq (nic);
}

static void tu_deliver_rx (TU_NIC *nic, const uint8 *data, uint32 len)
{
tu_deliver_rx_ex (nic, data, len, FALSE);
}

static void tu_nfsd_deliver_rx (void *ctx, const uint8 *frame, uint32 flen)
{
TU_NIC *nic = (TU_NIC *) ctx;
/* Defer IRQ evaluation until tu_process_tx() finishes so multi-fragment
   NFSv2 replies coalesce into a single RI interrupt. */
tu_deliver_rx_ex (nic, frame, flen, TRUE);
}

static void tu_wake_poll (TU_NIC *nic, uint32 unit_idx)
{
if (unit_idx >= TU_MAX_NICS || !tu_unit_enabled (unit_idx))
    return;
if (!nic->attached && !nic->lb_pending)
    return;
if (alpha_periph_sleep_enabled ()) {
    if (nic->poll_us > ALPHA_SLEEP_NIC_ACTIVE_US)
        ALPHA_SLEEP_TRACE ("TU%u backoff -> active (%uus)", unit_idx, ALPHA_SLEEP_NIC_ACTIVE_US);
    nic->poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
    sim_cancel (&tu_units[unit_idx]);
    sim_activate_after (&tu_units[unit_idx], ALPHA_SLEEP_NIC_ACTIVE_US);
    }
else {
    sim_activate (&tu_units[unit_idx], TU_POLL_INTERVAL);
    }
}

static void tu_process_tx (TU_NIC *nic)
{
uint8 des_raw[16];
uint8 frame[ETH_FRAME_SIZE];
uint32 flen = 0;
int guard = 0;

if (!(nic->csr[6] & CSR6_ST) || nic->tx_cur == 0)
    return;

while (guard++ < 64) {
    uint32 tdes0, tdes1, buf1, buf2, tbs1, tbs2;
    if (!cia_dma_rd (nic->tx_cur, des_raw, 16u)) {
        sim_debug (1u, &tu_dev, "TX dma_rd fail at tx_cur=0x%08X (csr4=0x%08X)\n",
                   nic->tx_cur, nic->csr[4]);
        break;
        }
    tdes0 = tu_rd_le32 (des_raw + 0);
    sim_debug (1u, &tu_dev, "TX desc @0x%08X tdes0=0x%08X tdes1=0x%08X buf1=0x%08X\n",
               nic->tx_cur, tdes0, tu_rd_le32 (des_raw + 4), tu_rd_le32 (des_raw + 8));
    if (!(tdes0 & DES0_OWN)) {
        nic->csr[5] |= CSR5_TU;
        break;
        }
    tdes1 = tu_rd_le32 (des_raw + 4);
    buf1  = tu_rd_le32 (des_raw + 8);
    buf2  = tu_rd_le32 (des_raw + 12);
    tbs1  = tdes1 & TDES1_TBS1_MASK;
    tbs2  = (tdes1 >> TDES1_TBS2_SHIFT) & TDES1_TBS1_MASK;

    if (tdes1 & TDES1_SET) {
        uint8 setup[192];
        if (tbs1 >= 192u && buf1 != 0 && cia_dma_rd (buf1, setup, 192u))
            tu_handle_setup (nic, setup);
        /* [21143-HRM] Setup Frame completion sets TDES0 = 0x7FFFFFFF (OWN=0,
         * bits 30:0 = 1). Tru64 UNIX tu0 checks this signature in tu_init()
         * and fails with "tu0: initialization failed" if TDES0 == 0. */
        tdes0 = 0x7FFFFFFFu;
        tu_wr_le32 (des_raw + 0, tdes0);
        cia_dma_wr (nic->tx_cur, des_raw, 4u);
        nic->tx_cur = tu_next_desc (nic, nic->tx_cur, tdes1, buf2, nic->csr[4], TDES1_TCH, TDES1_TER);
        if (tdes1 & TDES1_IC)
            nic->csr[5] |= CSR5_TI;
        continue;
        }

    if (tdes1 & TDES1_FS)
        flen = 0;
    if (tbs1 > 0 && buf1 != 0 && (flen + tbs1) <= sizeof (frame)) {
        cia_dma_rd (buf1, frame + flen, tbs1);
        flen += tbs1;
        }
    if (!(tdes1 & TDES1_TCH) && tbs2 > 0 && buf2 != 0 && (flen + tbs2) <= sizeof (frame)) {
        cia_dma_rd (buf2, frame + flen, tbs2);
        flen += tbs2;
        }

    tdes0 = 0;
    tu_wr_le32 (des_raw + 0, tdes0);
    cia_dma_wr (nic->tx_cur, des_raw, 4u);
    nic->tx_cur = tu_next_desc (nic, nic->tx_cur, tdes1, buf2, nic->csr[4], TDES1_TCH, TDES1_TER);

    if (tdes1 & TDES1_LS) {
        if ((nic->csr[6] & CSR6_OM_MASK) != 0) {
            if (flen <= sizeof (nic->lb_pkt.msg)) {
                memset (nic->lb_pkt.msg, 0, sizeof (nic->lb_pkt.msg));
                memcpy (nic->lb_pkt.msg, frame, flen);
                nic->lb_pkt.len = (flen < ETH_MIN_PACKET) ? ETH_MIN_PACKET : flen;
                nic->lb_pending = TRUE;
                }
            }
        else if (nic->attached && flen > 0) {
            if (!alpha_nfsd_handle_tx (frame, flen, tu_nfsd_deliver_rx, nic) &&
                !alpha_clip_handle_tx (frame, flen, tu_nfsd_deliver_rx, nic)) {
                ETH_PACK pkt;
                memset (&pkt, 0, sizeof (pkt));
                memcpy (pkt.msg, frame, flen);
                pkt.len = (flen < ETH_MIN_PACKET) ? ETH_MIN_PACKET : flen;
                sim_debug (1u, &tu_dev, "TX eth_write len=%u dst=%02X:%02X:%02X:%02X:%02X:%02X type=%02X%02X\n",
                           pkt.len, frame[0], frame[1], frame[2], frame[3], frame[4], frame[5],
                           flen >= 14 ? frame[12] : 0, flen >= 14 ? frame[13] : 0);
                eth_write (&nic->eth, &pkt, NULL);
                }
            }
        flen = 0;
        }
    if (tdes1 & TDES1_IC)
        nic->csr[5] |= CSR5_TI;
    }
tu_eval_irq (nic);
}

static void tu_srom_write (TU_NIC *nic, uint32 val)
{
uint32 clk = (val & CSR9_SR_CLK) ? 1u : 0u;
if (!(val & CSR9_SR_CS)) {
    nic->srom_state = 0;
    nic->srom_bits = 0;
    nic->srom_shift = 0;
    nic->srom_dout = 0;
    nic->srom_prev_clk = clk;
    return;
    }
if (clk && !nic->srom_prev_clk) {
    uint32 di = (val & CSR9_SR_DI) ? 1u : 0u;
    if (nic->srom_state == 0) {
        if (di) {
            nic->srom_state = 1;
            nic->srom_bits = 0;
            nic->srom_shift = 0;
            }
        }
    else if (nic->srom_state == 1) {
        nic->srom_shift = (nic->srom_shift << 1) | di;
        nic->srom_bits++;
        if (nic->srom_bits == 8u) {
            uint32 op = (nic->srom_shift >> 6) & 3u;
            nic->srom_addr = nic->srom_shift & 0x3Fu;
            if (op == 2u) {                             /* READ */
                uint32 off = nic->srom_addr * 2u;
                nic->srom_dout = ((uint16) nic->srom[off]) | (((uint16) nic->srom[off + 1u]) << 8);
                sim_debug (1u, &tu_dev, "SROM READ word %u -> 0x%04X\n",
                           nic->srom_addr, nic->srom_dout);
                nic->srom_state = 2;
                nic->srom_bits = 17u;
                }
            else {
                nic->srom_state = 0;
                }
            }
        }
    else if (nic->srom_state == 2) {
        if (nic->srom_bits > 0)
            nic->srom_bits--;
        if (nic->srom_bits == 0)
            nic->srom_state = 0;
        }
    }
nic->srom_prev_clk = clk;
}

static uint32 tu_csr_rd (TU_NIC *nic, uint32 off)
{
uint32 idx = (off >> 3) & 0xFu;
uint32 v = nic->csr[idx];

if (idx == 9u) {
    uint32 dout = (nic->srom_state == 2u && nic->srom_bits >= 1u && nic->srom_bits <= 16u &&
                   ((nic->srom_dout >> (nic->srom_bits - 1u)) & 1u)) ? CSR9_SR_DO : 0u;
    v = (v & ~(CSR9_SR_DO | CSR9_MII_MDI)) | dout | CSR9_MII_MDI;
    }
else if (idx == 12u) {
    v = 0x45E1D0C0u;                                    /* Link up (LS10=0, LS100=0), AN complete */
    }
if (idx != 9u)
    sim_debug (1u, &tu_dev, "CSR%u RD -> 0x%08X\n", idx, v);
return v;
}

static void tu_csr_wr (TU_NIC *nic, uint32 off, uint32 val, uint32 unit_idx)
{
uint32 idx = (off >> 3) & 0xFu;
if (idx != 9u)
    sim_debug (1u, &tu_dev, "CSR%u WR <- 0x%08X\n", idx, val);

switch (idx) {
    case 0u:                                            /* CSR0: Bus Mode */
        if (val & CSR0_SWR) {
            memset (nic->csr, 0, sizeof (nic->csr));
            nic->csr[0] = 0xFE000000u;
            nic->csr[12] = 0x45E1D0C0u;
            nic->rx_cur = 0;
            nic->tx_cur = 0;
            nic->lb_pending = FALSE;
            nic->poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
            sim_cancel (&tu_units[unit_idx]);
            tu_eval_irq (nic);
            return;
            }
        nic->csr[0] = val & ~CSR0_SWR;
        if ((nic->csr[0] & CSR0_TAP_MASK) && (nic->csr[6] & CSR6_ST))
            tu_wake_poll (nic, unit_idx);
        break;
    case 1u:                                            /* CSR1: TX Poll Demand */
        tu_process_tx (nic);
        if ((nic->csr[6] & CSR6_SR) || ((nic->csr[6] & CSR6_ST) && (nic->csr[0] & CSR0_TAP_MASK)))
            tu_wake_poll (nic, unit_idx);
        break;
    case 2u:                                            /* CSR2: RX Poll Demand */
        if (nic->lb_pending) {
            nic->lb_pending = FALSE;
            tu_deliver_rx (nic, nic->lb_pkt.msg, nic->lb_pkt.len);
            }
        if (nic->csr[6] & CSR6_SR)
            tu_wake_poll (nic, unit_idx);
        break;
    case 3u:                                            /* CSR3: RX List Base */
        nic->csr[3] = val & ~3u;
        nic->rx_cur = nic->csr[3];
        break;
    case 4u:                                            /* CSR4: TX List Base */
        nic->csr[4] = val & ~3u;
        nic->tx_cur = nic->csr[4];
        break;
    case 5u:                                            /* CSR5: Status (W1C) */
        nic->csr[5] &= ~(val & CSR5_W1C_MASK);
        tu_eval_irq (nic);
        break;
    case 6u: {                                          /* CSR6: Operation Mode */
        uint32 old_csr6 = nic->csr[6];
        nic->csr[6] = val;
        if (val & CSR6_SR) {
            nic->csr[5] = (nic->csr[5] & ~CSR5_RS_MASK) | (0x3u << 17);
            tu_wake_poll (nic, unit_idx);
            }
        else {
            nic->csr[5] &= ~CSR5_RS_MASK;
            if (old_csr6 & CSR6_SR)
                nic->csr[5] |= CSR5_RPS;
            }
        if (val & CSR6_ST) {
            nic->csr[5] = (nic->csr[5] & ~CSR5_TS_MASK) | (0x3u << 20);
            tu_process_tx (nic);
            if (nic->csr[0] & CSR0_TAP_MASK)
                tu_wake_poll (nic, unit_idx);
            }
        else {
            nic->csr[5] &= ~CSR5_TS_MASK;
            if (old_csr6 & CSR6_ST)
                nic->csr[5] |= CSR5_TPS;
            }
        tu_apply_filter (nic);
        tu_eval_irq (nic);
        break;
        }
    case 7u:                                            /* CSR7: Interrupt Enable */
        nic->csr[7] = val;
        tu_eval_irq (nic);
        break;
    case 9u:                                            /* CSR9: SROM / MII */
        nic->csr[9] = val;
        tu_srom_write (nic, val);
        break;
    case 13u:                                           /* CSR13: SIA Connectivity */
        nic->csr[13] = val;
        /* [21143-HRM] §4.3.6: SIA enabled with NWay auto-negotiation (CSR14 bit 7)
           signals Link Pass / Auto-Negotiation Complete (CSR5 bit 4 LNPANC). */
        if ((val & 1u) && (nic->csr[14] & 0x0080u)) {
            nic->csr[5] |= 0x00000010u;
            tu_eval_irq (nic);
            }
        break;
    default:
        nic->csr[idx] = val;
        break;
    }
}

/* PCI Bus Dispatch Hooks called from alpha_io.c */

uint32 tu_pci_cfg_rd (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 lnt, t_bool *hit)
{
uint32 i;
tu_ensure_init ();
*hit = FALSE;
if (func != 0)
    return 0xFFFFFFFFu;
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    if (tu_unit_enabled (i) && nic->bus == bus && nic->slot == slot) {
        uint32 r = reg & 0xFFu;
        uint32 v = nic->cfg[r];
        if (lnt >= L_WORD) v |= ((uint32) nic->cfg[(r + 1u) & 0xFFu]) << 8;
        if (lnt >= L_LONG) {
            v |= ((uint32) nic->cfg[(r + 2u) & 0xFFu]) << 16;
            v |= ((uint32) nic->cfg[(r + 3u) & 0xFFu]) << 24;
            }
        *hit = TRUE;
        return v;
        }
    }
return 0xFFFFFFFFu;
}

void tu_pci_cfg_wr (uint32 bus, uint32 slot, uint32 func, uint32 reg, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 i;
tu_ensure_init ();
*hit = FALSE;
if (func != 0)
    return;
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    if (tu_unit_enabled (i) && nic->bus == bus && nic->slot == slot) {
        uint32 r = reg & 0xFFu;
        *hit = TRUE;
        if (r == 0x10u && lnt == L_LONG) {
            uint32 b = (val == 0xFFFFFFFFu || val == 0xFFFFFFFEu) ? 0xFFFFFF81u : ((val & ~0x7Fu) | 1u);
            tu_wr_le32 (&nic->cfg[0x10], b);
            return;
            }
        if (r == 0x14u && lnt == L_LONG) {
            uint32 b = (val == 0xFFFFFFFFu) ? 0xFFFFFC00u : (val & ~0x3FFu);
            tu_wr_le32 (&nic->cfg[0x14], b);
            return;
            }
        if (((r >= 0x18u && r <= 0x24u) || r == 0x30u) && lnt == L_LONG) {
            nic->cfg[r] = nic->cfg[r + 1u] = nic->cfg[r + 2u] = nic->cfg[r + 3u] = 0;
            return;
            }
        alpha_pci_cfg_wr_bytes (nic->cfg, r, val, lnt, 0x30u, 0x33u);
        /* OS QUIRK (Linux miata_fixup): overwrites PCI Interrupt Line (0x3C) during enumeration; re-evaluate IRQ routing immediately. */
        if (r == 0x3Cu) tu_eval_irq (nic);
        return;
        }
    }
}

uint32 tu_pci_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 i;
tu_ensure_init ();
*hit = FALSE;
(void) lnt;
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    uint32 bar0 = tu_bar0 (nic) & 0xFF80u;
    if (tu_unit_enabled (i) && (nic->cfg[0x04] & 1u) && bar0 != 0 && (port & ~0x7Fu) == bar0) {
        *hit = TRUE;
        return tu_csr_rd (nic, port & 0x7Fu);
        }
    }
return 0xFFFFFFFFu;
}

void tu_pci_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 i;
tu_ensure_init ();
*hit = FALSE;
(void) lnt;
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    uint32 bar0 = tu_bar0 (nic) & 0xFF80u;
    if (tu_unit_enabled (i) && (nic->cfg[0x04] & 1u) && bar0 != 0 && (port & ~0x7Fu) == bar0) {
        *hit = TRUE;
        tu_csr_wr (nic, port & 0x7Fu, val, i);
        return;
        }
    }
}

uint32 tu_pci_mem_rd (uint32 addr, uint32 lnt, t_bool *hit)
{
uint32 i;
tu_ensure_init ();
*hit = FALSE;
(void) lnt;
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    uint32 bar1 = tu_bar1 (nic) & ~0x3FFu;
    if (tu_unit_enabled (i) && (nic->cfg[0x04] & 2u) && bar1 != 0 && (addr & ~0x3FFu) == bar1) {
        *hit = TRUE;
        return tu_csr_rd (nic, addr & 0x7Fu);
        }
    }
return 0xFFFFFFFFu;
}

void tu_pci_mem_wr (uint32 addr, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 i;
tu_ensure_init ();
*hit = FALSE;
(void) lnt;
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    uint32 bar1 = tu_bar1 (nic) & ~0x3FFu;
    if (tu_unit_enabled (i) && (nic->cfg[0x04] & 2u) && bar1 != 0 && (addr & ~0x3FFu) == bar1) {
        *hit = TRUE;
        tu_csr_wr (nic, addr & 0x7Fu, val, i);
        return;
        }
    }
}

/* SIMH Device Service, Reset, Attach/Detach, and MAC Config */

static t_stat tu_svc (UNIT *uptr)
{
uint32 idx = (uint32) (uptr - tu_units);
TU_NIC *nic;
ETH_PACK pkt;

if (idx >= TU_MAX_NICS || !tu_unit_enabled (idx))
    return SCPE_OK;
nic = &tu_nics[idx];
if (!(nic->csr[6] & CSR6_SR) &&
    !((nic->csr[6] & CSR6_ST) && (nic->csr[0] & CSR0_TAP_MASK)))
    return SCPE_OK;
if (!nic->attached && !nic->lb_pending)
    return SCPE_OK;

t_bool tx_sent = FALSE;
if ((nic->csr[6] & CSR6_ST) && (nic->csr[0] & CSR0_TAP_MASK) && nic->tx_cur != 0) {
    uint8 des_raw[4];
    if (cia_dma_rd (nic->tx_cur, des_raw, 4u) && (tu_rd_le32 (des_raw) & DES0_OWN)) {
        tu_process_tx (nic);
        tx_sent = TRUE;
        }
    }

int cnt = 0;
if (nic->csr[6] & CSR6_SR) {
    if (nic->lb_pending) {
        nic->lb_pending = FALSE;
        tu_deliver_rx_ex (nic, nic->lb_pkt.msg, nic->lb_pkt.len, TRUE);
        cnt++;
        }
    else if (nic->attached) {
        while (cnt < 8 && eth_read (&nic->eth, &pkt, NULL) > 0) {
            sim_debug (1u, &tu_dev, "SVC eth_read len=%u dst=%02X:%02X:%02X:%02X:%02X:%02X\n",
                       pkt.len, pkt.msg[0], pkt.msg[1], pkt.msg[2], pkt.msg[3], pkt.msg[4], pkt.msg[5]);
            tu_deliver_rx_ex (nic, pkt.msg, pkt.len, TRUE);
            cnt++;
            }
        }
    if (cnt > 0)
        tu_eval_irq (nic);
    }
if (alpha_periph_sleep_enabled ()) {
    if (cnt > 0 || nic->lb_pending || tx_sent) {
        if (nic->poll_us > ALPHA_SLEEP_NIC_ACTIVE_US)
            ALPHA_SLEEP_TRACE ("TU%u backoff -> active (%uus)", idx, ALPHA_SLEEP_NIC_ACTIVE_US);
        nic->poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
        }
    else {
        uint32 next_us = alpha_sleep_nic_backoff (nic->poll_us);
        if (next_us != nic->poll_us)
            ALPHA_SLEEP_TRACE ("TU%u idle backoff %uus -> %uus", idx, nic->poll_us, next_us);
        nic->poll_us = next_us;
        }
    sim_activate_after (uptr, nic->poll_us);
    }
else {
    if (cnt > 0 || nic->lb_pending || tx_sent)
        sim_activate (uptr, TU_POLL_INTERVAL);
    else if (sim_clock_coschedule_tmr (uptr, TMR_CLK, 50) != SCPE_OK)
        sim_activate (uptr, TU_POLL_INTERVAL);
    }
return SCPE_OK;
}

void tu_reset_all (void)
{
uint32 i;
tu_ensure_init ();
for (i = 0; i < TU_MAX_NICS; i++) {
    TU_NIC *nic = &tu_nics[i];
    if (nic->asserted_irq < 64u)
        pyxis_set_irq (nic->asserted_irq, FALSE);
    memset (nic->csr, 0, sizeof (nic->csr));
    nic->csr[12] = 0x45E1D0C0u;
    nic->rx_cur = 0;
    nic->tx_cur = 0;
    nic->lb_pending = FALSE;
    nic->poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
    tu_init_pci_cfg (nic, i);
    sim_cancel (&tu_units[i]);
    }
}

static t_stat tu_reset (DEVICE *dptr)
{
(void) dptr;
tu_reset_all ();
return SCPE_OK;
}

static t_stat tu_attach (UNIT *uptr, CONST char *cptr)
{
uint32 idx = (uint32) (uptr - tu_units);
TU_NIC *nic;
t_stat r;

tu_ensure_init ();
if (idx >= TU_MAX_NICS)
    return SCPE_ARG;
if (uptr->flags & UNIT_DIS)
    return SCPE_UDIS;
nic = &tu_nics[idx];
r = eth_open (&nic->eth, cptr, &tu_dev, 1u);
if (r != SCPE_OK)
    return r;
uptr->filename = (char *) calloc (CBUFSIZE, sizeof (char));
if (uptr->filename == NULL) {
    eth_close (&nic->eth);
    return SCPE_MEM;
    }
strncpy (uptr->filename, cptr, CBUFSIZE - 1);
uptr->flags |= UNIT_ATT;
nic->attached = TRUE;
eth_setcrc (&nic->eth, 0);
tu_apply_filter (nic);
if ((nic->csr[6] & CSR6_SR) || ((nic->csr[6] & CSR6_ST) && (nic->csr[0] & CSR0_TAP_MASK)))
    tu_wake_poll (nic, idx);
return SCPE_OK;
}

static t_stat tu_detach (UNIT *uptr)
{
uint32 idx = (uint32) (uptr - tu_units);
TU_NIC *nic;

if (idx >= TU_MAX_NICS || !(uptr->flags & UNIT_ATT))
    return SCPE_OK;
nic = &tu_nics[idx];
eth_close (&nic->eth);
nic->attached = FALSE;
sim_cancel (uptr);
uptr->flags &= ~UNIT_ATT;
free (uptr->filename);
uptr->filename = NULL;
return SCPE_OK;
}

static t_stat tu_set_mac (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 idx = (uint32) (uptr - tu_units);
ETH_MAC mac;
t_stat r;
(void) val; (void) desc;

tu_ensure_init ();
if (idx >= TU_MAX_NICS || cptr == NULL)
    return SCPE_ARG;
r = eth_mac_scan_ex (mac, cptr, uptr);
if (r != SCPE_OK)
    return r;
memcpy (tu_nics[idx].mac, mac, 6);
tu_build_srom (&tu_nics[idx], idx);
memcpy (tu_nics[idx].filter_macs[0], mac, 6);
tu_apply_filter (&tu_nics[idx]);
return SCPE_OK;
}

static t_stat tu_show_mac (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 idx = (uint32) (uptr - tu_units);
char buf[32];
(void) val; (void) desc;

tu_ensure_init ();
if (idx >= TU_MAX_NICS)
    return SCPE_ARG;
eth_mac_fmt (tu_nics[idx].mac, buf);
fprintf (st, "MAC=%s", buf);
return SCPE_OK;
}

t_bool alpha_tulip_get_mac (uint8 out[6])
{
if (out == NULL)
    return FALSE;
tu_ensure_init ();
memcpy (out, tu_nics[0].mac, 6);
return TRUE;
}
