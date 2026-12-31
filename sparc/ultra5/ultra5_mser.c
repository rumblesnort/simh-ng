/* ultra5_mser.c: Clean-room Oxford OX16PCI954 4-port PCI 16550A + USR 56K modem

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

   References:
   - [NS16550A] National Semiconductor PC16550D/NS16550A UART Datasheet
   - [OX16PCI954] Oxford Semiconductor OX16PCI954 Quad PCI UART Datasheet
   - [ITU-V250] ITU-T Recommendation V.250 (AT command set)
   - [PNP-SER10A] External Serial Plug-and-Play Device Spec 1.0a
   - [USR-AT] U.S. Robotics 56K FAX EXT / Courier V.Everything AT Reference
*/

#include "ultra5_defs.h"
#include "sim_tmxr.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MSER_NUM_PORTS   4u
#define MSER_FIFO_SIZE   16u
#define MSER_RX_Q_SIZE   256u
#define MSER_CMD_MAX     128u
#define MSER_COM_FREQ    1843200u
#define MSER_ACTIVE_US   16667u   /* 60 Hz when connected or TX/RX active */
#define MSER_IDLE_US     50000u   /* 20 Hz when attached with no clients */
#define MSER_IDLE_HOLD_MS 2000u

/* 16550A IER bits [NS16550A] */
#define UART_IER_RDA     0x01u
#define UART_IER_THRE    0x02u
#define UART_IER_RLS     0x04u
#define UART_IER_MS      0x08u

/* 16550A IIR values [NS16550A] */
#define UART_IIR_NOINT   0x01u
#define UART_IIR_MS      0x00u
#define UART_IIR_THRE    0x02u
#define UART_IIR_RDA     0x04u
#define UART_IIR_RLS     0x06u
#define UART_IIR_CTI     0x0Cu
#define UART_IIR_FIFO_EN 0xC0u

/* 16550A FCR bits [NS16550A] */
#define UART_FCR_EN      0x01u
#define UART_FCR_CLRRX   0x02u
#define UART_FCR_CLRTX   0x04u

/* 16550A LCR bits [NS16550A] */
#define UART_LCR_DLAB    0x80u

/* 16550A MCR bits [NS16550A] */
#define UART_MCR_DTR     0x01u
#define UART_MCR_RTS     0x02u
#define UART_MCR_OUT1    0x04u
#define UART_MCR_OUT2    0x08u
#define UART_MCR_LOOP    0x10u

/* 16550A LSR bits [NS16550A] */
#define UART_LSR_DR      0x01u
#define UART_LSR_THRE    0x20u
#define UART_LSR_TEMT    0x40u

/* 16550A MSR bits [NS16550A] */
#define UART_MSR_DCTS    0x01u
#define UART_MSR_DDSR    0x02u
#define UART_MSR_TERI    0x04u
#define UART_MSR_DDCD    0x08u
#define UART_MSR_CTS     0x10u
#define UART_MSR_DSR     0x20u
#define UART_MSR_RI      0x40u
#define UART_MSR_DCD     0x80u

/* Device debug flags */
#define MSER_DBG_IO      0x0001u
#define MSER_DBG_IRQ     0x0002u
#define MSER_DBG_AT      0x0004u
#define MSER_DBG_DATA    0x0008u

typedef enum {
    MODEM_CMD = 0,
    MODEM_RINGING,
    MODEM_ONLINE
} MSER_MODEM_STATE;

typedef struct {
    /* 16550A registers */
    uint8 dll;
    uint8 dlm;
    uint8 ier;
    uint8 fcr;
    uint8 lcr;
    uint8 mcr;
    uint8 msr;
    uint8 scr;
    t_bool thre_ip;
    t_bool msr_ip;
    uint8 rx_q[MSER_RX_Q_SIZE];
    uint32 rx_head;
    uint32 rx_tail;
    uint32 rx_cnt;

    /* Modem state [ITU-V250] / [USR-AT] */
    t_bool modem_mode;        /* TRUE = USR56K (default), FALSE = DIRECT */
    MSER_MODEM_STATE state;
    int    peer;              /* -1 none, 0..3 sibling loopback port */
    t_bool echo;              /* E0/E1 */
    t_bool quiet;             /* Q0/Q1 */
    t_bool verbose;           /* V0/V1 */
    uint8  xcode;             /* X0..X7 */
    uint8  cd_mode;           /* &C0/1 */
    uint8  dtr_mode;          /* &D0..3 */
    uint8  sreg[40];          /* S0..S39 */
    uint8  fclass;            /* 0, 1, 2 */
    char   cmd_buf[MSER_CMD_MAX];
    char   last_cmd[MSER_CMD_MAX];
    uint32 cmd_len;
    uint32 plus_cnt;
    uint32 ring_ticks;
    uint32 tx_bytes;
    uint32 rx_bytes;
    uint8  prev_mcr;
    t_bool pnp_sent;
} MSER_PORT;

static MSER_PORT mser_ports[MSER_NUM_PORTS];
static t_bool mser_enabled = TRUE;
static uint32 mser_bus = 1u;
static uint32 mser_pci_dev = 4u;
static uint32 mser_ino = U5_INO_MSER;
static uint32 mser_bar0 = U5_MSER_BAR0_BASE;
static uint32 mser_bar1 = U5_MSER_BAR1_BASE;
static t_bool mser_irq_asserted = FALSE;
static uint32 mser_last_active_ms = 0u;
static t_bool mser_is_idle = FALSE;

static TMLN mser_ldsc[MSER_NUM_PORTS];
static TMXR mser_desc = { MSER_NUM_PORTS, 0, 0, mser_ldsc };

static DEBTAB mser_debug[] = {
    { "IO",   MSER_DBG_IO,   "Register I/O" },
    { "IRQ",  MSER_DBG_IRQ,  "Interrupt transitions" },
    { "AT",   MSER_DBG_AT,   "Modem AT commands" },
    { "DATA", MSER_DBG_DATA, "Serial data traffic" },
    { NULL, 0, NULL }
};

static t_stat mser_svc(UNIT *uptr);
static t_stat mser_reset(DEVICE *dptr);
static t_stat mser_attach(UNIT *uptr, CONST char *cptr);
static t_stat mser_detach(UNIT *uptr);
static t_stat mser_show(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat mser_show_slot(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat mser_set_slot(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat mser_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat mser_set_en(UNIT *uptr, int32 val, CONST char *cptr, void *desc);

static MTAB mser_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "ENABLE",  &mser_set_en, NULL, NULL, "Enable 4-port PCI serial card" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "DISABLE", &mser_set_en, NULL, NULL, "Disable 4-port PCI serial card" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "SLOT", "SLOT", &mser_set_slot, &mser_show_slot, NULL,
      "Set PCI expansion slot (<bus>:<dev>: 1:4, 1:5, 2:1..2:4)" },
    { MTAB_XTD | MTAB_VUN, 1, NULL, "MODEM",   &mser_set_mode, NULL, NULL, "Attach clean-room USR 56K modem" },
    { MTAB_XTD | MTAB_VUN, 0, NULL, "DIRECT",  &mser_set_mode, NULL, NULL, "Direct TMXR serial passthrough" },
    { MTAB_XTD | MTAB_VDV, 0, "STATE", NULL, NULL, &mser_show, NULL, "Show MSER port status" },
    { 0 }
};

static UNIT mser_units[MSER_NUM_PORTS] = {
    { UDATA(&mser_svc, UNIT_IDLE | UNIT_ATTABLE, 0), 1000 },
    { UDATA(&mser_svc, UNIT_IDLE | UNIT_ATTABLE, 0), 1000 },
    { UDATA(&mser_svc, UNIT_IDLE | UNIT_ATTABLE, 0), 1000 },
    { UDATA(&mser_svc, UNIT_IDLE | UNIT_ATTABLE, 0), 1000 }
};

static t_bool mser_any_active(void)
{
    uint32 i;
    for (i = 0u; i < MSER_NUM_PORTS; i++) {
        if (mser_ldsc[i].conn || mser_ports[i].rx_cnt > 0u)
            return TRUE;
    }
    return ((uint32)(sim_os_msec() - mser_last_active_ms) < MSER_IDLE_HOLD_MS) ? TRUE : FALSE;
}

static void mser_note_activity(void)
{
    mser_last_active_ms = sim_os_msec();
    if (ultra5_periph_sleep_enabled() && (mser_units[0].flags & UNIT_ATT) && mser_is_idle) {
        mser_is_idle = FALSE;
        if (ultra5_sleep_trace_enabled())
            fprintf(stderr, "[SLEEP] MSER idle -> active (%uus)\n", MSER_ACTIVE_US);
        sim_activate_after_abs(&mser_units[0], MSER_ACTIVE_US);
    }
}

DEVICE mser_dev = {
    "MSER", mser_units, NULL, mser_mod,
    MSER_NUM_PORTS, 16, 32, 1, 16, 8,
    NULL, NULL, &mser_reset,
    NULL, &mser_attach, &mser_detach,
    NULL, DEV_DISABLE | DEV_DEBUG | DEV_MUX, 0, mser_debug,
    NULL, NULL, NULL, NULL, NULL, NULL
};

static uint32 mser_port_baud(const MSER_PORT *p)
{
    uint32 div = ((uint32)p->dlm << 8) | p->dll;
    if (div == 0u)
        return 115200u;
    return MSER_COM_FREQ / (16u * div);
}

static uint32 mser_port_iir(const MSER_PORT *p)
{
    uint32 hi = (p->fcr & UART_FCR_EN) ? UART_IIR_FIFO_EN : 0u;
    if ((p->ier & UART_IER_RDA) && p->rx_cnt > 0u)
        return hi | UART_IIR_RDA;
    if ((p->ier & UART_IER_THRE) && p->thre_ip)
        return hi | UART_IIR_THRE;
    if ((p->ier & UART_IER_MS) && p->msr_ip)
        return hi | UART_IIR_MS;
    return hi | UART_IIR_NOINT;
}

static uint32 mser_gis(void)
{
    uint32 gis = 0u;
    uint32 i;
    if (!mser_enabled)
        return 0u;
    for (i = 0u; i < MSER_NUM_PORTS; i++) {
        /* [NS16550A] MCR.OUT2 (0x08) gates the port's external IRQ output. */
        if ((mser_ports[i].mcr & UART_MCR_OUT2) &&
            (mser_port_iir(&mser_ports[i]) & UART_IIR_NOINT) == 0u)
            gis |= (1u << i);
    }
    return gis;
}

static void mser_update_irq(void)
{
    t_bool want = (mser_gis() != 0u);
    if (want != mser_irq_asserted) {
        mser_irq_asserted = want;
        sim_debug(MSER_DBG_IRQ, &mser_dev, "IRQ -> %d (INO=0x%02x GIS=0x%x)\n",
                  want ? 1 : 0, mser_ino, mser_gis());
        ultra5_set_irq(mser_ino, want);
    }
}

static void mser_rx_push(uint32 idx, uint8 ch)
{
    MSER_PORT *p = &mser_ports[idx];
    if (p->rx_cnt >= MSER_RX_Q_SIZE)
        return;
    p->rx_q[p->rx_head] = ch;
    p->rx_head = (p->rx_head + 1u) % MSER_RX_Q_SIZE;
    p->rx_cnt++;
    p->rx_bytes++;
}

static void mser_rx_str(uint32 idx, const char *s)
{
    while (*s)
        mser_rx_push(idx, (uint8)*s++);
}

static void mser_set_msr_lines(uint32 idx, uint8 mask, uint8 val)
{
    MSER_PORT *p = &mser_ports[idx];
    uint8 old = p->msr & 0xF0u;
    uint8 neu = (old & (uint8)~mask) | (val & mask);
    uint8 diff = old ^ neu;
    p->msr = (p->msr & 0x0Fu) | neu;
    if (diff & UART_MSR_CTS) p->msr |= UART_MSR_DCTS;
    if (diff & UART_MSR_DSR) p->msr |= UART_MSR_DDSR;
    if ((diff & UART_MSR_RI) && (old & UART_MSR_RI)) p->msr |= UART_MSR_TERI;
    if (diff & UART_MSR_DCD) p->msr |= UART_MSR_DDCD;
    if (diff != 0u)
        p->msr_ip = TRUE;
}

static void mser_refresh_dcd(uint32 idx)
{
    MSER_PORT *p = &mser_ports[idx];
    t_bool dcd = (p->cd_mode == 0u) || (p->state == MODEM_ONLINE);
    mser_set_msr_lines(idx, UART_MSR_DCD, dcd ? UART_MSR_DCD : 0u);
}

static void mser_send_result(uint32 idx, const char *verbose_str, const char *num_str)
{
    MSER_PORT *p = &mser_ports[idx];
    if (p->quiet)
        return;
    if (p->verbose) {
        mser_rx_str(idx, "\r\n");
        mser_rx_str(idx, verbose_str);
        mser_rx_str(idx, "\r\n");
    } else {
        mser_rx_str(idx, num_str);
        mser_rx_str(idx, "\r");
    }
}

static void mser_modem_defaults(MSER_PORT *p)
{
    p->echo = TRUE;
    p->quiet = FALSE;
    p->verbose = TRUE;
    p->xcode = 4u;
    p->cd_mode = 1u;
    p->dtr_mode = 2u;
    memset(p->sreg, 0, sizeof(p->sreg));
    p->sreg[2] = 43u;  /* '+' escape char */
    p->sreg[7] = 60u;  /* carrier wait seconds */
    p->sreg[12] = 50u; /* guard time */
    p->fclass = 0u;
}

static void mser_hangup(uint32 idx, t_bool notify_peer)
{
    MSER_PORT *p = &mser_ports[idx];
    int peer = p->peer;
    p->state = MODEM_CMD;
    p->peer = -1;
    p->plus_cnt = 0u;
    mser_set_msr_lines(idx, UART_MSR_RI, 0u);
    mser_refresh_dcd(idx);
    if (notify_peer && peer >= 0 && peer < (int)MSER_NUM_PORTS) {
        MSER_PORT *q = &mser_ports[peer];
        if (q->peer == (int)idx) {
            q->peer = -1;
            q->state = MODEM_CMD;
            mser_set_msr_lines((uint32)peer, UART_MSR_RI, 0u);
            mser_refresh_dcd((uint32)peer);
            mser_send_result((uint32)peer, "NO CARRIER", "3");
        }
    }
}

static void mser_emit_pnp_id(uint32 idx)
{
    /* [PNP-SER10A] External Serial PnP 1.0a ID packet for USR 56K FAX EXT */
    const char *body = "$USR3070\\00000001\\MODEM\\U.S. Robotics 56K FAX EXT";
    uint32 sum = 0u;
    const char *s;
    char pkt[96];

    for (s = body; *s; s++)
        sum += (uint8)*s;
    snprintf(pkt, sizeof(pkt), "(%s%02X)", body, sum & 0xFFu);
    mser_rx_str(idx, pkt);
    sim_debug(MSER_DBG_AT, &mser_dev, "P%u PnP ID: %s\n", idx, pkt);
}

static void mser_answer_call(uint32 idx)
{
    MSER_PORT *p = &mser_ports[idx];
    MSER_PORT *q;
    if (p->state != MODEM_RINGING || p->peer < 0 || p->peer >= (int)MSER_NUM_PORTS) {
        mser_send_result(idx, "NO CARRIER", "3");
        return;
    }
    q = &mser_ports[p->peer];
    p->state = MODEM_ONLINE;
    q->state = MODEM_ONLINE;
    mser_set_msr_lines(idx, UART_MSR_RI, 0u);
    mser_refresh_dcd(idx);
    mser_refresh_dcd((uint32)p->peer);
    mser_send_result(idx, "CONNECT 57600/ARQ/V90/LAPM/V42BIS", "1");
    mser_send_result((uint32)p->peer, "CONNECT 57600/ARQ/V90/LAPM/V42BIS", "1");
}

static int mser_parse_num(const char **sp, int defval)
{
    int v = 0;
    t_bool any = FALSE;
    while (isdigit((unsigned char)**sp)) {
        v = v * 10 + (**sp - '0');
        (*sp)++;
        any = TRUE;
    }
    return any ? v : defval;
}

static void mser_exec_at(uint32 idx, const char *raw)
{
    MSER_PORT *p = &mser_ports[idx];
    const char *s = raw;
    char up[MSER_CMD_MAX];
    size_t i, n;

    while (*s == ' ')
        s++;
    if (s[0] == '\0')
        return;
    n = strlen(s);
    if (n >= sizeof(up))
        n = sizeof(up) - 1u;
    for (i = 0u; i < n; i++)
        up[i] = (char)toupper((unsigned char)s[i]);
    up[n] = '\0';

    sim_debug(MSER_DBG_AT, &mser_dev, "P%u AT: %s\n", idx, up);

    if (strcmp(up, "A/") == 0) {
        if (p->last_cmd[0])
            mser_exec_at(idx, p->last_cmd);
        else
            mser_send_result(idx, "OK", "0");
        return;
    }
    if (up[0] != 'A' || up[1] != 'T') {
        mser_send_result(idx, "ERROR", "4");
        return;
    }
    strncpy(p->last_cmd, up, sizeof(p->last_cmd) - 1u);
    p->last_cmd[sizeof(p->last_cmd) - 1u] = '\0';

    s = up + 2;
    while (*s) {
        char c;
        if (*s == ' ' || *s == ';') {
            s++;
            continue;
        }
        c = *s++;
        switch (c) {
        case 'Z':
            (void)mser_parse_num(&s, 0);
            mser_hangup(idx, TRUE);
            mser_modem_defaults(p);
            break;
        case 'E':
            p->echo = (mser_parse_num(&s, 1) != 0);
            break;
        case 'Q':
            p->quiet = (mser_parse_num(&s, 0) != 0);
            break;
        case 'V':
            p->verbose = (mser_parse_num(&s, 1) != 0);
            break;
        case 'X':
            p->xcode = (uint8)mser_parse_num(&s, 4);
            break;
        case 'M':
        case 'L':
        case 'B':
        case 'N':
        case 'W':
            (void)mser_parse_num(&s, 0);
            break;
        case 'H':
            (void)mser_parse_num(&s, 0);
            mser_hangup(idx, TRUE);
            break;
        case 'O':
            (void)mser_parse_num(&s, 0);
            if (p->peer >= 0) {
                p->state = MODEM_ONLINE;
                mser_refresh_dcd(idx);
                mser_send_result(idx, "CONNECT 57600", "1");
            } else {
                mser_send_result(idx, "NO CARRIER", "3");
            }
            return;
        case 'A':
            mser_answer_call(idx);
            return;
        case 'D': {
            char num[64];
            size_t nl = 0u;
            int target = -1;
            if (*s == 'T' || *s == 'P')
                s++;
            while (*s == ' ')
                s++;
            while (*s && nl < sizeof(num) - 1u)
                num[nl++] = *s++;
            num[nl] = '\0';
            if (strncmp(num, "LOOP", 4) == 0 && isdigit((unsigned char)num[4]))
                target = num[4] - '0';
            else if (strncmp(num, "555", 3) == 0 && isdigit((unsigned char)num[3]))
                target = num[3] - '0';
            if (target >= 0 && target < (int)MSER_NUM_PORTS && target != (int)idx) {
                MSER_PORT *q = &mser_ports[target];
                if (q->state != MODEM_CMD || q->peer >= 0) {
                    mser_send_result(idx, "BUSY", "7");
                } else {
                    p->peer = target;
                    p->state = MODEM_RINGING;
                    q->peer = (int)idx;
                    q->state = MODEM_RINGING;
                    q->ring_ticks = 0u;
                    mser_set_msr_lines((uint32)target, UART_MSR_RI, UART_MSR_RI);
                    mser_send_result((uint32)target, "RING", "2");
                    if (q->sreg[0] > 0u)
                        mser_answer_call((uint32)target);
                }
            } else {
                mser_send_result(idx, "NO DIALTONE", "6");
            }
            return;
        }
        case 'S': {
            int reg = mser_parse_num(&s, -1);
            if (reg < 0 || reg >= (int)(sizeof(p->sreg))) {
                mser_send_result(idx, "ERROR", "4");
                return;
            }
            if (*s == '=') {
                s++;
                p->sreg[reg] = (uint8)mser_parse_num(&s, 0);
            } else if (*s == '?') {
                char buf[16];
                s++;
                snprintf(buf, sizeof(buf), "\r\n%03u\r\n", p->sreg[reg]);
                mser_rx_str(idx, buf);
            }
            break;
        }
        case 'I': {
            int q = mser_parse_num(&s, 0);
            switch (q) {
            case 0: mser_rx_str(idx, "\r\n5601\r\n"); break;
            case 1: mser_rx_str(idx, "\r\nA1B2\r\n"); break;
            case 2: mser_rx_str(idx, "\r\nOK\r\n"); break;
            case 3: mser_rx_str(idx, "\r\nU.S. Robotics 56K FAX EXT V5.2.1\r\n"); break;
            case 4: mser_rx_str(idx, "\r\nU.S. Robotics 56K FAX EXT Settings...\r\n"); break;
            case 5: mser_rx_str(idx, "\r\nU.S. Robotics 56K FAX EXT NVRAM...\r\n"); break;
            case 6: mser_rx_str(idx, "\r\nLink Diagnostics: 56000/115200 LAPM/V42BIS\r\n"); break;
            case 7:
                mser_rx_str(idx, "\r\nProduct type: US/Canada External\r\n");
                mser_rx_str(idx, "Options: V32bis,V.FC,V.34+,x2,V.90,V.92\r\n");
                mser_rx_str(idx, "Fax Options: Class 1/Class 2.0\r\n");
                mser_rx_str(idx, "DTE Speed: 115200\r\n");
                break;
            default:
                mser_send_result(idx, "ERROR", "4");
                return;
            }
            break;
        }
        case '&': {
            char sub = *s++;
            switch (sub) {
            case 'F':
                (void)mser_parse_num(&s, 0);
                mser_modem_defaults(p);
                break;
            case 'C':
                p->cd_mode = (uint8)(mser_parse_num(&s, 1) ? 1u : 0u);
                mser_refresh_dcd(idx);
                break;
            case 'D':
                p->dtr_mode = (uint8)mser_parse_num(&s, 2);
                break;
            case 'V':
                mser_rx_str(idx, "\r\nACTIVE PROFILE: E1 Q0 V1 X4 &C1 &D2 S0=0\r\n");
                break;
            case 'K': case 'H': case 'I': case 'R': case 'B': case 'M': case 'W':
                (void)mser_parse_num(&s, 0);
                break;
            default:
                mser_send_result(idx, "ERROR", "4");
                return;
            }
            break;
        }
        case '\\':
        case '%':
            if (*s) s++;
            (void)mser_parse_num(&s, 0);
            break;
        case '+':
            if (strncmp(s, "FCLASS=?", 8) == 0) {
                s += 8;
                mser_rx_str(idx, "\r\n0,1,2.0\r\n");
            } else if (strncmp(s, "FCLASS?", 7) == 0) {
                char buf[16];
                s += 7;
                snprintf(buf, sizeof(buf), "\r\n%u\r\n", p->fclass);
                mser_rx_str(idx, buf);
            } else if (strncmp(s, "FCLASS=", 7) == 0) {
                s += 7;
                p->fclass = (uint8)mser_parse_num(&s, 0);
                while (*s == '.' || isdigit((unsigned char)*s)) s++;
            } else if (strncmp(s, "GCI=?", 5) == 0) {
                s += 5;
                mser_rx_str(idx, "\r\n+GCI: (B5)\r\n");
            } else if (strncmp(s, "GCI?", 4) == 0) {
                s += 4;
                mser_rx_str(idx, "\r\n+GCI: B5\r\n");
            } else if (strncmp(s, "MS=?", 4) == 0) {
                s += 4;
                mser_rx_str(idx, "\r\n+MS: (V90,V92,V34),1,300,56000\r\n");
            } else if (strncmp(s, "MS?", 3) == 0) {
                s += 3;
                mser_rx_str(idx, "\r\n+MS: V90,1,300,56000\r\n");
            } else if (strncmp(s, "MS=", 3) == 0) {
                s += 3;
                while (*s && *s != ';') s++;
            } else {
                mser_send_result(idx, "ERROR", "4");
                return;
            }
            break;
        default:
            mser_send_result(idx, "ERROR", "4");
            return;
        }
    }
    mser_send_result(idx, "OK", "0");
}

static void mser_tx_byte(uint32 idx, uint8 ch)
{
    MSER_PORT *p = &mser_ports[idx];
    p->tx_bytes++;
    mser_note_activity();
    if (p->mcr & UART_MCR_LOOP) {
        mser_rx_push(idx, ch);
        return;
    }
    if (!p->modem_mode) {
        if (mser_ldsc[idx].conn)
            tmxr_putc_ln(&mser_ldsc[idx], (int32)ch);
        return;
    }
    if (p->state == MODEM_ONLINE) {
        if (ch == p->sreg[2]) {
            p->plus_cnt++;
            if (p->plus_cnt >= 3u) {
                p->plus_cnt = 0u;
                p->state = MODEM_CMD;
                mser_send_result(idx, "OK", "0");
                return;
            }
        } else {
            p->plus_cnt = 0u;
        }
        if (p->peer >= 0 && p->peer < (int)MSER_NUM_PORTS) {
            mser_rx_push((uint32)p->peer, ch);
            sim_debug(MSER_DBG_DATA, &mser_dev, "P%u->P%d 0x%02x\n", idx, p->peer, ch);
        }
        return;
    }
    /* Command / ringing mode */
    if (ch == '\r' || ch == '\n') {
        if (p->echo)
            mser_rx_push(idx, ch);
        p->cmd_buf[p->cmd_len] = '\0';
        if (p->cmd_len > 0u) {
            p->cmd_len = 0u;
            mser_exec_at(idx, p->cmd_buf);
        }
    } else if (ch == '\b' || ch == 0x7Fu) {
        if (p->cmd_len > 0u) {
            p->cmd_len--;
            if (p->echo)
                mser_rx_str(idx, "\b \b");
        }
    } else if (p->cmd_len + 1u < sizeof(p->cmd_buf)) {
        p->cmd_buf[p->cmd_len++] = (char)ch;
        if (p->echo)
            mser_rx_push(idx, ch);
    }
}

void ultra5_mser_set_bars(uint32 bar0, uint32 bar1)
{
    mser_bar0 = bar0 & 0xFFFFFFE0u;
    mser_bar1 = bar1 & 0xFFFFFFE0u;
}

void ultra5_mser_get_bars(uint32 *bar0_out, uint32 *bar1_out)
{
    if (bar0_out) *bar0_out = mser_bar0;
    if (bar1_out) *bar1_out = mser_bar1;
}

void ultra5_mser_get_slot(uint32 *bus_out, uint32 *dev_out)
{
    if (bus_out) *bus_out = mser_bus;
    if (dev_out) *dev_out = mser_pci_dev;
}

uint32 ultra5_mser_get_ino(void)
{
    return ultra5_pci_route_ino(mser_bus, mser_pci_dev, 1u);
}

t_bool ultra5_mser_is_enabled(void)
{
    return mser_enabled;
}

t_bool ultra5_mser_io_read(uint32 port, uint32 size, t_uint64 *val)
{
    uint32 idx, reg;
    MSER_PORT *p;
    uint8 out = 0u;
    (void)size;

    if (!mser_enabled)
        return FALSE;
    if (port >= mser_bar1 && port < mser_bar1 + 0x20u) {
        uint32 off = port - mser_bar1;
        *val = (off == 0u) ? (t_uint64)mser_gis() : 0ULL;
        return TRUE;
    }
    if (port < mser_bar0 || port >= mser_bar0 + 0x20u)
        return FALSE;

    idx = (port - mser_bar0) >> 3;
    reg = (port - mser_bar0) & 7u;
    p = &mser_ports[idx];
    switch (reg) {
    case 0: /* RBR / DLL */
        if (p->lcr & UART_LCR_DLAB) {
            out = p->dll;
        } else if (p->rx_cnt > 0u) {
            out = p->rx_q[p->rx_tail];
            p->rx_tail = (p->rx_tail + 1u) % MSER_RX_Q_SIZE;
            p->rx_cnt--;
        }
        break;
    case 1: /* IER / DLM */
        out = (p->lcr & UART_LCR_DLAB) ? p->dlm : p->ier;
        break;
    case 2: /* IIR */
        out = (uint8)mser_port_iir(p);
        if ((out & 0x0Fu) == UART_IIR_THRE)
            p->thre_ip = FALSE;
        break;
    case 3:
        out = p->lcr;
        break;
    case 4:
        out = p->mcr;
        break;
    case 5:
        out = (uint8)(UART_LSR_THRE | UART_LSR_TEMT | (p->rx_cnt ? UART_LSR_DR : 0u));
        break;
    case 6:
        out = p->msr;
        p->msr &= 0xF0u;
        p->msr_ip = FALSE;
        break;
    case 7:
        out = p->scr;
        break;
    }
    mser_update_irq();
    *val = (t_uint64)out;
    sim_debug(MSER_DBG_IO, &mser_dev, "R P%u+%u -> 0x%02x\n", idx, reg, out);
    return TRUE;
}

t_bool ultra5_mser_io_write(uint32 port, uint32 size, t_uint64 val)
{
    uint32 idx, reg;
    MSER_PORT *p;
    uint8 b = (uint8)(val & 0xFFu);
    (void)size;

    if (!mser_enabled)
        return FALSE;
    if (port >= mser_bar1 && port < mser_bar1 + 0x20u)
        return TRUE;
    if (port < mser_bar0 || port >= mser_bar0 + 0x20u)
        return FALSE;

    idx = (port - mser_bar0) >> 3;
    reg = (port - mser_bar0) & 7u;
    p = &mser_ports[idx];
    sim_debug(MSER_DBG_IO, &mser_dev, "W P%u+%u <- 0x%02x\n", idx, reg, b);
    switch (reg) {
    case 0: /* THR / DLL */
        if (p->lcr & UART_LCR_DLAB) {
            p->dll = b;
        } else {
            mser_tx_byte(idx, b);
            p->thre_ip = TRUE;
        }
        break;
    case 1: /* IER / DLM */
        if (p->lcr & UART_LCR_DLAB) {
            p->dlm = b;
        } else {
            uint8 old = p->ier;
            p->ier = b & 0x0Fu;
            if ((p->ier & UART_IER_THRE) && !(old & UART_IER_THRE))
                p->thre_ip = TRUE;
        }
        break;
    case 2: /* FCR */
        p->fcr = b;
        if (b & UART_FCR_CLRRX) {
            p->rx_head = p->rx_tail = p->rx_cnt = 0u;
        }
        if (b & UART_FCR_CLRTX) {
            p->thre_ip = TRUE;
        }
        break;
    case 3:
        p->lcr = b;
        break;
    case 4: {
        uint8 prev = p->mcr;
        p->mcr = b & 0x1Fu;
        if (p->modem_mode && p->state == MODEM_CMD) {
            /* [PNP-SER10A] §4.2: DTR held high (1->1) and RTS 0->1 emits PnP ID frame */
            if ((prev & UART_MCR_DTR) && (p->mcr & UART_MCR_DTR) &&
                !(prev & UART_MCR_RTS) && (p->mcr & UART_MCR_RTS) &&
                !p->pnp_sent) {
                p->pnp_sent = TRUE;
                mser_emit_pnp_id(idx);
            }
            if (!(p->mcr & UART_MCR_DTR)) {
                p->pnp_sent = FALSE;
                if (prev & UART_MCR_DTR)
                    mser_hangup(idx, TRUE);
            }
        }
        p->prev_mcr = prev;
        break;
    }
    case 5:
        break;
    case 6:
        break;
    case 7:
        p->scr = b;
        break;
    }
    mser_update_irq();
    return TRUE;
}

static t_stat mser_svc(UNIT *uptr)
{
    uint32 idx = (uint32)(uptr - mser_units);
    if (idx == 0u && (mser_units[0].flags & UNIT_ATT)) {
        tmxr_poll_conn(&mser_desc);
        tmxr_poll_rx(&mser_desc);
        tmxr_poll_tx(&mser_desc);
    }
    if (mser_ldsc[idx].conn && !mser_ports[idx].modem_mode) {
        int32 c = tmxr_getc_ln(&mser_ldsc[idx]);
        if (c & TMXR_VALID)
            mser_rx_push(idx, (uint8)(c & 0xFF));
    }
    mser_update_irq();
    if (mser_units[0].flags & UNIT_ATT) {
        if (ultra5_periph_sleep_enabled()) {
            t_bool active = mser_any_active();
            uint32 next_us = active ? MSER_ACTIVE_US : MSER_IDLE_US;
            if (active == mser_is_idle) {
                mser_is_idle = !active;
                if (ultra5_sleep_trace_enabled())
                    fprintf(stderr, "[SLEEP] MSER %s -> %s (%uus)\n",
                            mser_is_idle ? "active" : "idle",
                            mser_is_idle ? "idle" : "active", next_us);
            }
            sim_activate_after(uptr, next_us);
        } else {
            sim_activate(uptr, uptr->wait);
        }
    }
    return SCPE_OK;
}

static t_stat mser_reset(DEVICE *dptr)
{
    uint32 i;
    if (mser_irq_asserted) {
        ultra5_set_irq(mser_ino, FALSE);
        mser_irq_asserted = FALSE;
    }
    mser_last_active_ms = 0u;
    mser_is_idle = FALSE;
    mser_ino = ultra5_pci_route_ino(mser_bus, mser_pci_dev, 1u);
    mser_bar0 = (mser_bus == 2u) ? U5_MSER_A_BAR0_BASE : U5_MSER_BAR0_BASE;
    mser_bar1 = (mser_bus == 2u) ? U5_MSER_A_BAR1_BASE : U5_MSER_BAR1_BASE;
    for (i = 0u; i < MSER_NUM_PORTS; i++) {
        t_bool keep_mode = mser_ports[i].modem_mode;
        memset(&mser_ports[i], 0, sizeof(mser_ports[i]));
        mser_ports[i].modem_mode = TRUE;
        if (dptr->flags & DEV_DIS)
            mser_ports[i].modem_mode = keep_mode;
        mser_ports[i].peer = -1;
        mser_ports[i].dll = 1u; /* 115200 bps default */
        mser_ports[i].msr = UART_MSR_CTS | UART_MSR_DSR;
        mser_modem_defaults(&mser_ports[i]);
        sim_cancel(&mser_units[i]);
    }
    return SCPE_OK;
}

static t_stat mser_attach(UNIT *uptr, CONST char *cptr)
{
    t_stat st;
    if (uptr != &mser_units[0])
        return SCPE_NOATT;
    st = tmxr_attach(&mser_desc, uptr, cptr);
    if (st == SCPE_OK) {
        if (ultra5_periph_sleep_enabled()) {
            mser_is_idle = TRUE;
            if (ultra5_sleep_trace_enabled())
                fprintf(stderr, "[SLEEP] MSER attach -> idle (%uus)\n", MSER_IDLE_US);
            sim_activate_after_abs(uptr, MSER_IDLE_US);
        } else {
            sim_activate(uptr, uptr->wait);
        }
    }
    return st;
}

static t_stat mser_detach(UNIT *uptr)
{
    if (uptr != &mser_units[0])
        return SCPE_OK;
    sim_cancel(uptr);
    return tmxr_detach(&mser_desc, uptr);
}

static t_stat mser_set_en(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    mser_enabled = (val != 0);
    if (!mser_enabled)
        mser_update_irq();
    ultra5_pci_reinit_cfg();
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat mser_set_slot(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    unsigned int bus = 0u, dev = 0u;
    char extra = 0;
    (void)uptr; (void)val; (void)desc;
    if (!cptr || *cptr == '\0')
        return SCPE_ARG;
    if (sscanf(cptr, "%u:%u%c", &bus, &dev, &extra) != 2) {
        sim_printf("MSER: invalid SLOT '%s' (expected <bus>:<dev>, e.g. 1:4, 1:5, 2:1..2:4)\n", cptr);
        return SCPE_ARG;
    }
    if (!((bus == 1u && (dev == 4u || dev == 5u)) ||
          (bus == 2u && dev >= 1u && dev <= 4u))) {
        sim_printf("MSER: unsupported expansion slot %u:%u (valid: Simba B 1:4..1:5, Simba A 2:1..2:4)\n",
                   bus, dev);
        return SCPE_ARG;
    }
    if (mser_irq_asserted) {
        ultra5_set_irq(mser_ino, FALSE);
        mser_irq_asserted = FALSE;
    }
    mser_bus = bus;
    mser_pci_dev = dev;
    mser_ino = ultra5_pci_route_ino(mser_bus, mser_pci_dev, 1u);
    mser_bar0 = (mser_bus == 2u) ? U5_MSER_A_BAR0_BASE : U5_MSER_BAR0_BASE;
    mser_bar1 = (mser_bus == 2u) ? U5_MSER_A_BAR1_BASE : U5_MSER_BAR1_BASE;
    ultra5_pci_reinit_cfg();
    ultra5_prom_init_tree();
    return SCPE_OK;
}

static t_stat mser_show_slot(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "slot=%u:%u.0", mser_bus, mser_pci_dev);
    return SCPE_OK;
}

static t_stat mser_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 idx = (uint32)(uptr - mser_units);
    (void)cptr; (void)desc;
    if (idx < MSER_NUM_PORTS) {
        mser_hangup(idx, TRUE);
        mser_ports[idx].modem_mode = (val != 0);
    }
    return SCPE_OK;
}

static t_stat mser_show(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 i;
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "MSER (%s): Oxford OX16PCI954 1415:9501 slot=%u:%u.0 BAR0=0x%04x BAR1=0x%04x INO=0x%02x GIS=0x%x\n",
            mser_enabled ? "enabled" : "disabled", mser_bus, mser_pci_dev,
            mser_bar0, mser_bar1, mser_ino, mser_gis());
    for (i = 0u; i < MSER_NUM_PORTS; i++) {
        const MSER_PORT *p = &mser_ports[i];
        fprintf(st, "  MSER%u: %s baud=%u state=%s peer=%d DTR=%d RTS=%d CTS=%d DCD=%d TX=%u RX=%u\n",
                i, p->modem_mode ? "USR56K" : "DIRECT", mser_port_baud(p),
                (p->state == MODEM_ONLINE) ? "ONLINE" : (p->state == MODEM_RINGING) ? "RING" : "CMD",
                p->peer, (p->mcr & UART_MCR_DTR) ? 1 : 0, (p->mcr & UART_MCR_RTS) ? 1 : 0,
                (p->msr & UART_MSR_CTS) ? 1 : 0, (p->msr & UART_MSR_DCD) ? 1 : 0,
                p->tx_bytes, p->rx_bytes);
    }
    return SCPE_OK;
}
