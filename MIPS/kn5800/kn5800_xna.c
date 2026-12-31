/* kn5800_xna.c: Clean-room DEC DEMNA (T2020) XMI Ethernet Adapter for KN5800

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
     [DEMNA]     DEC LANcontroller 400 / DEMNA (T2020) Technical Reference
                 (XMI Port Data/Status/Control registers: XPD1, XPD2, XPST, XPC)
     [KN5800SYS] DECsystem 5800 Series (5810/5820/5830/5840, Isis, KN5800)
                 XMI/VAXBI SMP System Manual
     [SIMH]      Open SIMH sim_ether.c Ethernet abstraction
*/

#include "kn05/kn05_defs.h"
#include "sim_ether.h"
#include <string.h>

#define XNA_XDEV_ID         0x00010C03u
#define XNA_XPST_UNINIT     0x00000000u
#define XNA_XPST_INIT       0x00000001u
#define XNA_XPST_MASK       0x00000007u

#define XNA_XPC_RESET       0x00000001u
#define XNA_XPC_IE          0x00000002u

#define XNA_VEC             0x0110u

static ETH_DEV *xna_eth = NULL;
static ETH_MAC xna_mac = { 0x08, 0x00, 0x2B, 0x58, 0x00, 0x08 };
static uint32 xna_xpst = XNA_XPST_INIT;
static uint32 xna_xpc = 0;
static uint32 xna_xpd1 = 0;
static uint32 xna_xpd2 = 0;
static uint32 xna_xpud = 0;
static uint32 xna_xpi = 0;
static t_bool xna_irq = FALSE;

static t_stat xna_svc(UNIT *uptr);
static t_stat xna_reset(DEVICE *dptr);
static t_stat xna_attach(UNIT *uptr, CONST char *cptr);
static t_stat xna_detach(UNIT *uptr);
static t_stat xna_set_mac(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat xna_show_mac(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static const char *xna_description(DEVICE *dptr);

static UNIT xna_unit = { UDATA(&xna_svc, UNIT_ATTABLE | UNIT_IDLE, 0) };

static REG xna_reg[] = {
    { HRDATAD(XPST, xna_xpst, 32, "XMI Port Status") },
    { HRDATAD(XPC,  xna_xpc,  32, "XMI Port Control") },
    { HRDATAD(XPD1, xna_xpd1, 32, "XMI Port Data 1") },
    { HRDATAD(XPD2, xna_xpd2, 32, "XMI Port Data 2") },
    { HRDATAD(XPUD, xna_xpud, 32, "XMI Port User Data") },
    { HRDATAD(XPI,  xna_xpi,  32, "XMI Port Interrupt") },
    { NULL }
};

static MTAB xna_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "DEC DEMNA (T2020) XMI Ethernet, Node 8, S/N KN58-XNA-0008", NULL, NULL, NULL, NULL, "Display DEMNA info" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "MAC", "MAC=xx:xx:xx:xx:xx:xx",
      &xna_set_mac, &xna_show_mac, NULL, "Display or set DEMNA MAC address" },
    { 0 }
};

static DEBTAB xna_deb[] = {
    { "REG", 0x01, "Register accesses" },
    { "ETH", 0x02, "Ethernet frames" },
    { NULL, 0 }
};

DEVICE xna_dev = {
    "XNA", &xna_unit, xna_reg, xna_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &xna_reset,
    NULL, &xna_attach, &xna_detach,
    NULL, DEV_DISABLE | DEV_NET | DEV_DEBUG, 0, xna_deb,
    NULL, NULL, NULL, NULL, NULL, &xna_description
};

static const char *xna_description(DEVICE *dptr)
{
    (void)dptr;
    return "DEC DEMNA (T2020) XMI Ethernet Adapter (XMI Node 8, S/N KN58-XNA-0008)";
}

static t_stat xna_svc(UNIT *uptr)
{
    if (xna_eth != NULL) {
        ETH_PACK pkt;
        if (eth_read(xna_eth, &pkt, NULL) > 0) {
            sim_debug(0x02, &xna_dev, "rx %u bytes\n", pkt.len);
        }
        sim_activate_after(uptr, 5000);
    }
    return SCPE_OK;
}

static t_stat xna_reset(DEVICE *dptr)
{
    (void)dptr;
    xna_xpst = XNA_XPST_INIT;
    xna_xpc = 0;
    xna_xpd1 = 0;
    xna_xpd2 = 0;
    xna_xpud = 0;
    xna_xpi = 0;
    xna_irq = FALSE;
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
    eth_filter(xna_eth, 1, &xna_mac, 0, 0);
    uptr->flags |= UNIT_ATT;
    uptr->filename = (char *)calloc(1, strlen(cptr) + 1);
    if (uptr->filename != NULL)
        strcpy(uptr->filename, cptr);
    sim_activate_after(uptr, 5000);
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
    if (xna_eth != NULL)
        eth_filter(xna_eth, 1, &xna_mac, 0, 0);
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

t_bool kn5800_xna_read(uint32 off, t_uint64 *val)
{
    switch (off & 0xFFFCu) {
    case 0x00u: *val = XNA_XDEV_ID; break;
    case 0x04u: *val = 0; break; /* XBER */
    case 0x08u: *val = 0; break; /* XFADR */
    case 0x10u: *val = xna_xpd1; break;
    case 0x14u: *val = xna_xpd2; break;
    case 0x18u: *val = xna_xpst; break;
    case 0x1Cu: *val = xna_xpc; break;
    case 0x20u: *val = xna_xpud; break;
    case 0x24u: *val = xna_xpi; break;
    default:    *val = 0; break;
    }
    sim_debug(0x01, &xna_dev, "rd off=0x%04X -> 0x%08X\n", off, (uint32)*val);
    return TRUE;
}

t_bool kn5800_xna_write(uint32 off, uint32 width, t_uint64 val)
{
    uint32 v = (uint32)val;
    (void)width;
    sim_debug(0x01, &xna_dev, "wr off=0x%04X <- 0x%08X\n", off, v);
    switch (off & 0xFFFCu) {
    case 0x10u: xna_xpd1 = v; break;
    case 0x14u: xna_xpd2 = v; break;
    case 0x18u: xna_xpst = (v & XNA_XPST_MASK) ? v : XNA_XPST_INIT; break;
    case 0x1Cu:
        xna_xpc = v;
        if (v & XNA_XPC_RESET) {
            xna_xpst = XNA_XPST_INIT;
            xna_irq = FALSE;
        }
        break;
    case 0x20u: xna_xpud = v; break;
    case 0x24u:
        xna_xpi = v;
        xna_irq = FALSE;
        break;
    default:
        break;
    }
    return TRUE;
}

t_bool kn5800_xna_irq_pending(void)
{
    return xna_irq;
}

uint32 kn5800_xna_iack(void)
{
    xna_irq = FALSE;
    return XNA_VEC;
}
