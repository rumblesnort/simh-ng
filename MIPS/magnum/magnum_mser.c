/* magnum_mser.c: Clean-room 4-Port ISA 16550A Expansion Card (MSER) +
                  4x U.S. Robotics 56K External Virtual Modems for MIPS Magnum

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
     [NS16550A]   National Semiconductor PC16550D UART Datasheet
     [ITU-V250]   ITU-T Recommendation V.250 (AT Command Set)
     [PNP-SER10A] Microsoft/Hayes Plug and Play External COM Device Spec 1.0a
     [USR-AT]     U.S. Robotics 56K / Courier V.Everything AT Reference
*/

#include "magnum_defs.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define MSER_NUM_PORTS          4u
#define MSER_FIFO_SIZE          16u
#define MSER_IO_BASE            0x02A0u
#define MSER_IO_END             0x02C0u  /* 0x2A0..0x2BF (4 x 8-byte banks) */
#define MSER_GIS_PORT           0x02BFu  /* Shared Interrupt Status read port */
#define MSER_CLK_HZ             1843200u /* 1.8432 MHz -> divisor 1 = 115200 bps */

#define MSER_DBG_IO             0x0001u
#define MSER_DBG_IRQ            0x0002u
#define MSER_DBG_AT             0x0004u
#define MSER_DBG_DATA           0x0008u

/* 16550A register bits [NS16550A] */
#define MSER_IER_ERBFI          0x01u
#define MSER_IER_ETBEI          0x02u
#define MSER_IER_ELSI           0x04u
#define MSER_IER_EDSSI          0x08u

#define MSER_IIR_NO_INT         0x01u
#define MSER_IIR_ID_MASK        0x0Eu
#define MSER_IIR_RLS            0x06u
#define MSER_IIR_RDA            0x04u
#define MSER_IIR_THRE           0x02u
#define MSER_IIR_MS             0x00u
#define MSER_IIR_FIFO_EN        0xC0u

#define MSER_FCR_ENABLE         0x01u
#define MSER_FCR_RX_CLR         0x02u
#define MSER_FCR_TX_CLR         0x04u

#define MSER_LCR_DLAB           0x80u

#define MSER_MCR_DTR            0x01u
#define MSER_MCR_RTS            0x02u
#define MSER_MCR_OUT1           0x04u
#define MSER_MCR_OUT2           0x08u
#define MSER_MCR_LOOP           0x10u

#define MSER_LSR_DR             0x01u
#define MSER_LSR_OE             0x02u
#define MSER_LSR_THRE           0x20u
#define MSER_LSR_TEMT           0x40u

#define MSER_MSR_DCTS           0x01u
#define MSER_MSR_DDSR           0x02u
#define MSER_MSR_TERI           0x04u
#define MSER_MSR_DDCD           0x08u
#define MSER_MSR_CTS            0x10u
#define MSER_MSR_DSR            0x20u
#define MSER_MSR_RI             0x40u
#define MSER_MSR_DCD            0x80u

#define MSER_RX_BUF_CAP         256u
#define MSER_CMD_BUF_CAP        128u

typedef enum {
    MODEM_IDLE = 0,
    MODEM_RINGING,
    MODEM_ONLINE,
    MODEM_ESCAPE_WAIT
} mser_modem_state_t;

typedef struct {
    /* 16550A UART state [NS16550A] */
    uint8 dll;
    uint8 dlh;
    uint8 ier;
    uint8 fcr;
    uint8 lcr;
    uint8 mcr;
    uint8 lsr;
    uint8 msr;
    uint8 scr;
    t_bool thre_ip;
    uint8 rx_buf[MSER_RX_BUF_CAP];
    uint32 rx_head;
    uint32 rx_tail;
    uint32 rx_count;
    uint8 prev_rts;
    uint8 prev_dtr;

    /* USR56K virtual modem state [ITU-V250] [USR-AT] */
    t_bool modem_enabled;
    mser_modem_state_t mstate;
    int32 peer_port; /* -1 = none, 0..3 = internal loopback peer */
    t_bool echo;
    t_bool quiet;
    t_bool verbose;
    uint8 result_x;
    uint8 cd_mode;   /* &C: 0=always on, 1=follows carrier */
    uint8 dtr_mode;  /* &D */
    uint8 fclass;    /* +FCLASS: 0, 1, 2 */
    uint8 sreg[40];
    uint8 cmd_buf[MSER_CMD_BUF_CAP];
    uint32 cmd_len;
    uint8 last_cmd[MSER_CMD_BUF_CAP];
    uint32 last_cmd_len;
    uint32 plus_count;
    uint32 tx_bytes;
    uint32 rx_bytes;
} mser_port_t;

static mser_port_t mser_ports[MSER_NUM_PORTS];
static t_bool mser_enabled = TRUE;

t_bool magnum_mser_is_enabled(void)
{
    return mser_enabled;
}
static uint32 mser_gis_mask = 0;

static t_stat mser_reset(DEVICE *dptr);
static t_stat mser_svc(UNIT *uptr);
static t_stat mser_set_en(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat mser_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat mser_show(FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static const char *mser_description(DEVICE *dptr);

static UNIT mser_unit[] = {
    { UDATA(&mser_svc, UNIT_IDLE, 0) },
    { UDATA(&mser_svc, UNIT_IDLE, 0) },
    { UDATA(&mser_svc, UNIT_IDLE, 0) },
    { UDATA(&mser_svc, UNIT_IDLE, 0) },
};

static MTAB mser_mod[] = {
    { MTAB_XTD|MTAB_VDV, 1, NULL, "ENABLE",  &mser_set_en, NULL, NULL, "Enable 4-port ISA 16550A MSER card" },
    { MTAB_XTD|MTAB_VDV, 0, NULL, "DISABLE", &mser_set_en, NULL, NULL, "Disable 4-port ISA 16550A MSER card" },
    { MTAB_XTD|MTAB_VUN, 1, NULL, "MODEM",   &mser_set_mode, NULL, NULL, "Attach clean-room USR 56K modem (default)" },
    { MTAB_XTD|MTAB_VUN, 0, NULL, "DIRECT",  &mser_set_mode, NULL, NULL, "Direct raw serial port mode" },
    { MTAB_XTD|MTAB_VDV|MTAB_NC, 0, "STATE", NULL, NULL, &mser_show, NULL, "Show MSER port and modem states" },
    { 0 }
};

static DEBTAB mser_debug[] = {
    { "IO",   MSER_DBG_IO,   "MSER 16550A register accesses" },
    { "IRQ",  MSER_DBG_IRQ,  "MSER shared ISA IRQ state" },
    { "AT",   MSER_DBG_AT,   "USR56K AT command parsing" },
    { "DATA", MSER_DBG_DATA, "USR56K RX/TX data stream" },
    { 0 }
};

DEVICE mser_dev = {
    "MSER", mser_unit, NULL, mser_mod,
    MSER_NUM_PORTS, 16, 16, 1, 16, 8,
    NULL, NULL, &mser_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, mser_debug,
    NULL, NULL, NULL, NULL, NULL, &mser_description
};

static const char *mser_description(DEVICE *dptr)
{
    (void)dptr;
    return "Clean-room 4-port ISA 16550A expansion card (0x2A0-0x2BF) + 4x USR 56K modems";
}

static uint32 mser_port_baud(const mser_port_t *p)
{
    uint32 div = ((uint32)p->dlh << 8) | (uint32)p->dll;
    if (div == 0u)
        return 115200u;
    return MSER_CLK_HZ / (16u * div);
}

static uint8 mser_port_iir(const mser_port_t *p)
{
    uint8 base = (p->fcr & MSER_FCR_ENABLE) ? MSER_IIR_FIFO_EN : 0u;
    if ((p->ier & MSER_IER_ELSI) && (p->lsr & MSER_LSR_OE))
        return (uint8)(base | MSER_IIR_RLS);
    if ((p->ier & MSER_IER_ERBFI) && p->rx_count > 0u)
        return (uint8)(base | MSER_IIR_RDA);
    if ((p->ier & MSER_IER_ETBEI) && p->thre_ip)
        return (uint8)(base | MSER_IIR_THRE);
    if ((p->ier & MSER_IER_EDSSI) && (p->msr & 0x0Fu))
        return (uint8)(base | MSER_IIR_MS);
    return (uint8)(base | MSER_IIR_NO_INT);
}

static void mser_irq_recompute(void)
{
    uint32 mask = 0;
    uint32 i;
    if (mser_enabled) {
        for (i = 0; i < MSER_NUM_PORTS; i++) {
            /* [NS16550A] PC/ISA cards gate INTRPT onto the shared IRQ line with MCR.OUT2. */
            if ((mser_ports[i].mcr & MSER_MCR_OUT2) == 0u)
                continue;
            uint8 iir = mser_port_iir(&mser_ports[i]);
            if ((iir & MSER_IIR_NO_INT) == 0u)
                mask |= (1u << i);
        }
    }
    if (mask != mser_gis_mask) {
        mser_gis_mask = mask;
        if (mser_dev.dctrl & MSER_DBG_IRQ)
            sim_debug(MSER_DBG_IRQ, &mser_dev, "GIS=0x%X -> IRQ %s\n",
                      mser_gis_mask, mser_gis_mask ? "ASSERT" : "CLEAR");
        if (mser_gis_mask)
            magnum_irq_set(MAGNUM_IRQ_EISA_MSER);
        else
            magnum_irq_clr(MAGNUM_IRQ_EISA_MSER);
    }
}

static void mser_set_msr_lines(mser_port_t *p, uint8 new_lines)
{
    uint8 old_lines = (uint8)(p->msr & 0xF0u);
    uint8 delta = (uint8)((old_lines ^ new_lines) >> 4);
    p->msr = (uint8)((new_lines & 0xF0u) | (p->msr & 0x0Fu) | delta);
}

static void mser_rx_push(uint32 port_idx, uint8 ch)
{
    mser_port_t *p = &mser_ports[port_idx];
    if (p->rx_count >= MSER_RX_BUF_CAP) {
        p->lsr |= MSER_LSR_OE;
        mser_irq_recompute();
        return;
    }
    p->rx_buf[p->rx_head] = ch;
    p->rx_head = (p->rx_head + 1u) % MSER_RX_BUF_CAP;
    p->rx_count++;
    p->rx_bytes++;
    p->lsr |= MSER_LSR_DR;
    mser_irq_recompute();
}

static void mser_rx_str(uint32 port_idx, const char *s)
{
    while (*s) {
        mser_rx_push(port_idx, (uint8)(*s));
        s++;
    }
}

static void mser_update_carrier(mser_port_t *p)
{
    uint8 lines = (uint8)(MSER_MSR_CTS | MSER_MSR_DSR);
    if (p->mstate == MODEM_RINGING)
        lines |= MSER_MSR_RI;
    if (p->cd_mode == 0u || p->mstate == MODEM_ONLINE || p->mstate == MODEM_ESCAPE_WAIT)
        lines |= MSER_MSR_DCD;
    mser_set_msr_lines(p, lines);
}

static void mser_modem_emit_pnp(uint32 port_idx)
{
    /* [PNP-SER10A] 7-bit PnP external modem ID frame with 2-hex-digit checksum.
     * USR0100 matches Windows NT 4.0 MIPS inbox MDMUSRCR.INF (SERENUM\USR0100,
     * Courier V.Everything External, 115,200 bps DTE). */
    static const char body[] = "$USR0100\\00000001\\MODEM\\U.S. Robotics 56K FAX EXT";
    uint32 sum = 0x28u; /* '(' start character */
    char frame[128];
    const char *s;
    for (s = body; *s; s++)
        sum += (uint8)(*s);
    snprintf(frame, sizeof(frame), "(%s%02X)", body, (unsigned)(sum & 0xFFu));
    if (mser_dev.dctrl & MSER_DBG_AT)
        sim_debug(MSER_DBG_AT, &mser_dev, "P%u PnP ID: %s\n", port_idx, frame);
    mser_rx_str(port_idx, frame);
}

static void mser_modem_result(uint32 port_idx, const char *verb, int code)
{
    mser_port_t *p = &mser_ports[port_idx];
    char out[128];
    if (p->quiet)
        return;
    if (p->verbose)
        snprintf(out, sizeof(out), "\r\n%s\r\n", verb);
    else
        snprintf(out, sizeof(out), "%d\r", code);
    mser_rx_str(port_idx, out);
}

static void mser_modem_load_defaults(mser_port_t *p)
{
    memset(p->sreg, 0, sizeof(p->sreg));
    p->echo = TRUE;
    p->quiet = FALSE;
    p->verbose = TRUE;
    p->result_x = 4u;
    p->cd_mode = 1u;
    p->dtr_mode = 2u;
    p->fclass = 0u;
    p->sreg[0] = 0u;   /* Auto-answer disabled */
    p->sreg[2] = 43u;  /* '+' escape char */
    p->sreg[3] = 13u;  /* CR */
    p->sreg[4] = 10u;  /* LF */
    p->sreg[5] = 8u;   /* BS */
    p->sreg[7] = 60u;  /* Wait for carrier */
    p->sreg[12] = 50u; /* Escape guard time */
}

static void mser_modem_hangup(uint32 port_idx)
{
    mser_port_t *p = &mser_ports[port_idx];
    if (p->peer_port >= 0 && p->peer_port < (int32)MSER_NUM_PORTS) {
        uint32 peer_idx = (uint32)p->peer_port;
        mser_port_t *peer = &mser_ports[peer_idx];
        peer->peer_port = -1;
        if (peer->mstate != MODEM_IDLE) {
            peer->mstate = MODEM_IDLE;
            peer->plus_count = 0;
            mser_update_carrier(peer);
            mser_modem_result(peer_idx, "NO CARRIER", 3);
        }
    }
    p->peer_port = -1;
    p->mstate = MODEM_IDLE;
    p->plus_count = 0;
    mser_update_carrier(p);
}

static void mser_modem_answer(uint32 port_idx)
{
    mser_port_t *p = &mser_ports[port_idx];
    if (p->peer_port < 0 || p->peer_port >= (int32)MSER_NUM_PORTS) {
        mser_modem_result(port_idx, "NO CARRIER", 3);
        return;
    }
    uint32 peer_idx = (uint32)p->peer_port;
    mser_port_t *peer = &mser_ports[peer_idx];
    p->mstate = MODEM_ONLINE;
    peer->mstate = MODEM_ONLINE;
    mser_update_carrier(p);
    mser_update_carrier(peer);
    mser_modem_result(port_idx, "CONNECT 57600/ARQ/V90/LAPM/V42BIS", 1);
    mser_modem_result(peer_idx, "CONNECT 57600/ARQ/V90/LAPM/V42BIS", 1);
}

static void mser_modem_exec_cmd(uint32 port_idx, const char *raw)
{
    mser_port_t *p = &mser_ports[port_idx];
    char cmd[MSER_CMD_BUF_CAP];
    size_t i, len = 0;
    t_bool emit_ok = TRUE;

    for (i = 0; raw[i] && len + 1 < sizeof(cmd); i++)
        cmd[len++] = (char)toupper((unsigned char)raw[i]);
    cmd[len] = '\0';

    if (mser_dev.dctrl & MSER_DBG_AT)
        sim_debug(MSER_DBG_AT, &mser_dev, "P%u AT CMD: %s\n", port_idx, cmd);

    if (strcmp(cmd, "A/") == 0) {
        if (p->last_cmd_len > 0) {
            memcpy(cmd, p->last_cmd, p->last_cmd_len + 1);
            len = p->last_cmd_len;
        } else {
            mser_modem_result(port_idx, "OK", 0);
            return;
        }
    } else {
        memcpy(p->last_cmd, cmd, len + 1);
        p->last_cmd_len = (uint32)len;
    }

    if (len < 2 || cmd[0] != 'A' || cmd[1] != 'T')
        return;

    i = 2;
    while (i < len) {
        char c = cmd[i];
        if (c == ' ' || c == '\t') {
            i++;
            continue;
        }
        if (c == 'Z') {
            i++;
            if (i < len && isdigit((unsigned char)cmd[i]))
                i++;
            mser_modem_hangup(port_idx);
            mser_modem_load_defaults(p);
            continue;
        }
        if (c == 'E') {
            i++;
            p->echo = (i < len && cmd[i] == '0') ? FALSE : TRUE;
            if (i < len && isdigit((unsigned char)cmd[i])) i++;
            continue;
        }
        if (c == 'Q') {
            i++;
            p->quiet = (i < len && cmd[i] == '1') ? TRUE : FALSE;
            if (i < len && isdigit((unsigned char)cmd[i])) i++;
            continue;
        }
        if (c == 'V') {
            i++;
            p->verbose = (i < len && cmd[i] == '0') ? FALSE : TRUE;
            if (i < len && isdigit((unsigned char)cmd[i])) i++;
            continue;
        }
        if (c == 'X') {
            i++;
            if (i < len && isdigit((unsigned char)cmd[i])) {
                p->result_x = (uint8)(cmd[i] - '0');
                i++;
            }
            continue;
        }
        if (c == 'H') {
            i++;
            if (i < len && isdigit((unsigned char)cmd[i])) i++;
            mser_modem_hangup(port_idx);
            continue;
        }
        if (c == 'O') {
            i++;
            if (i < len && isdigit((unsigned char)cmd[i])) i++;
            if (p->peer_port >= 0) {
                p->mstate = MODEM_ONLINE;
                mser_modem_result(port_idx, "CONNECT 115200", 1);
            } else {
                mser_modem_result(port_idx, "NO CARRIER", 3);
            }
            emit_ok = FALSE;
            break;
        }
        if (c == 'A') {
            mser_modem_answer(port_idx);
            emit_ok = FALSE;
            break;
        }
        if (c == 'D') {
            const char *dial = cmd + i + 1;
            int target = -1;
            while (*dial == ' ' || *dial == '\t')
                dial++;
            if (*dial == 'T' || *dial == 'P')
                dial++;
            while (*dial == ' ' || *dial == '\t')
                dial++;
            if (strncmp(dial, "LOOP", 4) == 0 && dial[4] >= '0' && dial[4] <= '3')
                target = dial[4] - '0';
            else if (strncmp(dial, "555", 3) == 0 && dial[3] >= '0' && dial[3] <= '3')
                target = dial[3] - '0';
            if (target >= 0 && target != (int)port_idx && mser_ports[target].mstate == MODEM_IDLE) {
                p->peer_port = target;
                mser_ports[target].peer_port = (int32)port_idx;
                p->mstate = MODEM_RINGING;
                mser_ports[target].mstate = MODEM_RINGING;
                mser_update_carrier(&mser_ports[target]);
                mser_rx_str((uint32)target, "\r\nRING\r\n");
                if (mser_ports[target].sreg[0] > 0u)
                    mser_modem_answer((uint32)target);
            } else {
                mser_modem_result(port_idx, "NO DIALTONE", 6);
            }
            emit_ok = FALSE;
            break;
        }
        if (c == 'I') {
            int n = 0;
            char buf[256];
            i++;
            if (i < len && isdigit((unsigned char)cmd[i])) {
                n = cmd[i] - '0';
                i++;
            }
            switch (n) {
            case 0: mser_rx_str(port_idx, "\r\n5601\r\n"); break;
            case 1: mser_rx_str(port_idx, "\r\nA1B2\r\n"); break;
            case 2: mser_rx_str(port_idx, "\r\nOK\r\n"); emit_ok = FALSE; break;
            case 3: mser_rx_str(port_idx, "\r\nU.S. Robotics 56K FAX EXT V5.2.1\r\n"); break;
            case 4:
                snprintf(buf, sizeof(buf), "\r\nU.S. Robotics 56K FAX EXT Settings...\r\nE%d Q%d V%d X%u &C%u &D%u S0=%u\r\n",
                         p->echo, p->quiet, p->verbose, p->result_x, p->cd_mode, p->dtr_mode, p->sreg[0]);
                mser_rx_str(port_idx, buf);
                break;
            case 5: mser_rx_str(port_idx, "\r\nU.S. Robotics 56K FAX EXT NVRAM Settings...\r\n"); break;
            case 6:
                snprintf(buf, sizeof(buf), "\r\nChars Sent: %u  Chars Recv: %u\r\nSpeed: 56000/115200  LAPM/V42BIS\r\n",
                         p->tx_bytes, p->rx_bytes);
                mser_rx_str(port_idx, buf);
                break;
            case 7:
                mser_rx_str(port_idx,
                    "\r\nConfiguration Profile...\r\n"
                    "Product type: US/Canada External\r\n"
                    "Options: V32bis,V.FC,V.34+,x2,V.90,V.92\r\n"
                    "Fax Options: Class 1/Class 2.0\r\n"
                    "DTE Speed: 115200\r\n");
                break;
            default:
                break;
            }
            continue;
        }
        if (c == 'S') {
            uint32 reg = 0, val = 0;
            i++;
            while (i < len && isdigit((unsigned char)cmd[i]))
                reg = reg * 10u + (uint32)(cmd[i++] - '0');
            if (i < len && cmd[i] == '?') {
                char out[32];
                i++;
                snprintf(out, sizeof(out), "\r\n%03u\r\n", (reg < 40u) ? p->sreg[reg] : 0u);
                mser_rx_str(port_idx, out);
            } else if (i < len && cmd[i] == '=') {
                i++;
                while (i < len && isdigit((unsigned char)cmd[i]))
                    val = val * 10u + (uint32)(cmd[i++] - '0');
                if (reg < 40u)
                    p->sreg[reg] = (uint8)(val & 0xFFu);
            }
            continue;
        }
        if (c == '&') {
            char sub = (i + 1 < len) ? cmd[i + 1] : '\0';
            i += (sub ? 2 : 1);
            if (sub == 'F') {
                if (i < len && isdigit((unsigned char)cmd[i])) i++;
                mser_modem_load_defaults(p);
            } else if (sub == 'C') {
                if (i < len && isdigit((unsigned char)cmd[i]))
                    p->cd_mode = (uint8)(cmd[i++] - '0');
                mser_update_carrier(p);
            } else if (sub == 'D') {
                if (i < len && isdigit((unsigned char)cmd[i]))
                    p->dtr_mode = (uint8)(cmd[i++] - '0');
            } else if (sub == 'V') {
                char buf[128];
                snprintf(buf, sizeof(buf), "\r\nACTIVE PROFILE: E%d Q%d V%d X%u &C%u &D%u S0=%u\r\n",
                         p->echo, p->quiet, p->verbose, p->result_x, p->cd_mode, p->dtr_mode, p->sreg[0]);
                mser_rx_str(port_idx, buf);
            } else {
                while (i < len && isdigit((unsigned char)cmd[i])) i++;
            }
            continue;
        }
        if (c == '+') {
            if (strncmp(cmd + i, "+FCLASS=?", 9) == 0) {
                mser_rx_str(port_idx, "\r\n0,1,2.0\r\n");
                i += 9;
            } else if (strncmp(cmd + i, "+FCLASS?", 8) == 0) {
                char out[16];
                snprintf(out, sizeof(out), "\r\n%u\r\n", p->fclass);
                mser_rx_str(port_idx, out);
                i += 8;
            } else if (strncmp(cmd + i, "+FCLASS=", 8) == 0) {
                i += 8;
                if (i < len && isdigit((unsigned char)cmd[i]))
                    p->fclass = (uint8)(cmd[i++] - '0');
                if (i + 1 < len && cmd[i] == '.' && cmd[i + 1] == '0') i += 2;
            } else if (strncmp(cmd + i, "+MS=?", 5) == 0) {
                mser_rx_str(port_idx, "\r\n(V92,V90,V34,V32B),(0,1),(300-56000),(300-56000)\r\n");
                i += 5;
            } else if (strncmp(cmd + i, "+MS?", 4) == 0) {
                mser_rx_str(port_idx, "\r\nV90,1,300,56000\r\n");
                i += 4;
            } else if (strncmp(cmd + i, "+GCI?", 5) == 0) {
                mser_rx_str(port_idx, "\r\n+GCI: B5\r\n");
                i += 5;
            } else if (strncmp(cmd + i, "+GCI=?", 6) == 0) {
                mser_rx_str(port_idx, "\r\n+GCI: (B5)\r\n");
                i += 6;
            } else {
                break; /* Accept unknown +EXT init commands cleanly */
            }
            continue;
        }
        if (c == '\\' || c == '%') {
            i += (i + 1 < len) ? 2 : 1;
            while (i < len && isdigit((unsigned char)cmd[i])) i++;
            continue;
        }
        /* Accept standard Hayes/USR modifiers (M, L, B, N, W, K, etc.) */
        i++;
        while (i < len && isdigit((unsigned char)cmd[i])) i++;
    }

    if (emit_ok)
        mser_modem_result(port_idx, "OK", 0);
}

static void mser_modem_tx(uint32 port_idx, uint8 ch)
{
    mser_port_t *p = &mser_ports[port_idx];
    p->tx_bytes++;
    if (mser_dev.dctrl & MSER_DBG_DATA)
        sim_debug(MSER_DBG_DATA, &mser_dev, "P%u TX 0x%02X (%c)\n",
                  port_idx, ch, (ch >= 0x20 && ch < 0x7F) ? ch : '.');

    if (!p->modem_enabled)
        return;

    if (p->mstate == MODEM_ONLINE) {
        if (ch == p->sreg[2]) {
            p->plus_count++;
            if (p->plus_count >= 3u) {
                p->plus_count = 0;
                p->mstate = MODEM_ESCAPE_WAIT;
                mser_modem_result(port_idx, "OK", 0);
                return;
            }
        } else {
            p->plus_count = 0;
        }
        if (p->peer_port >= 0 && p->peer_port < (int32)MSER_NUM_PORTS)
            mser_rx_push((uint32)p->peer_port, ch);
        return;
    }

    if (ch == '\r' || ch == '\n') {
        if (p->echo && ch == '\r')
            mser_rx_push(port_idx, '\r');
        p->cmd_buf[p->cmd_len] = '\0';
        if (p->cmd_len > 0u)
            mser_modem_exec_cmd(port_idx, (const char *)p->cmd_buf);
        p->cmd_len = 0u;
    } else if (ch == 0x08u || ch == 0x7Fu) {
        if (p->cmd_len > 0u) {
            p->cmd_len--;
            if (p->echo)
                mser_rx_push(port_idx, ch);
        }
    } else if (p->cmd_len + 1u < MSER_CMD_BUF_CAP) {
        p->cmd_buf[p->cmd_len++] = ch;
        if (p->echo)
            mser_rx_push(port_idx, ch);
    }
}

t_bool magnum_mser_handles(uint32 port)
{
    return (mser_enabled && port >= MSER_IO_BASE && port < MSER_IO_END);
}

uint32 magnum_mser_read(uint32 port)
{
    uint32 off = port - MSER_IO_BASE;
    uint32 idx = off >> 3;
    uint32 reg = off & 7u;
    mser_port_t *p = &mser_ports[idx];
    uint32 val = 0;

    if (port == MSER_GIS_PORT) {
        /* [FB-003 §1.2] Shared Interrupt Status bitmask across ports 0..3. */
        val = mser_gis_mask & 0x0Fu;
        return val;
    }

    switch (reg) {
    case 0:
        if (p->lcr & MSER_LCR_DLAB) {
            val = p->dll;
        } else if (p->rx_count > 0u) {
            val = p->rx_buf[p->rx_tail];
            p->rx_tail = (p->rx_tail + 1u) % MSER_RX_BUF_CAP;
            p->rx_count--;
            if (p->rx_count == 0u)
                p->lsr &= (uint8)~MSER_LSR_DR;
            mser_irq_recompute();
        }
        break;
    case 1:
        val = (p->lcr & MSER_LCR_DLAB) ? p->dlh : p->ier;
        break;
    case 2:
        val = mser_port_iir(p);
        if ((val & MSER_IIR_ID_MASK) == MSER_IIR_THRE) {
            p->thre_ip = FALSE;
            mser_irq_recompute();
        }
        break;
    case 3:
        val = p->lcr;
        break;
    case 4:
        val = p->mcr;
        break;
    case 5:
        val = p->lsr;
        p->lsr &= (uint8)~MSER_LSR_OE;
        mser_irq_recompute();
        break;
    case 6:
        val = p->msr;
        p->msr &= 0xF0u;
        mser_irq_recompute();
        break;
    case 7:
        val = p->scr;
        break;
    default:
        break;
    }
    if (mser_dev.dctrl & MSER_DBG_IO)
        sim_debug(MSER_DBG_IO, &mser_dev, "RD P%u reg=%u -> 0x%02X\n", idx, reg, val);
    return val;
}

void magnum_mser_write(uint32 port, uint32 val)
{
    uint32 off = port - MSER_IO_BASE;
    uint32 idx = off >> 3;
    uint32 reg = off & 7u;
    uint8 b = (uint8)(val & 0xFFu);
    mser_port_t *p = &mser_ports[idx];

    if (mser_dev.dctrl & MSER_DBG_IO)
        sim_debug(MSER_DBG_IO, &mser_dev, "WR P%u reg=%u <- 0x%02X\n", idx, reg, b);

    switch (reg) {
    case 0:
        if (p->lcr & MSER_LCR_DLAB) {
            p->dll = b;
        } else if (p->mcr & MSER_MCR_LOOP) {
            mser_rx_push(idx, b);
            p->thre_ip = TRUE;
            mser_irq_recompute();
        } else {
            mser_modem_tx(idx, b);
            p->lsr |= (MSER_LSR_THRE | MSER_LSR_TEMT);
            p->thre_ip = TRUE;
            mser_irq_recompute();
        }
        break;
    case 1:
        if (p->lcr & MSER_LCR_DLAB) {
            p->dlh = b;
        } else {
            p->ier = (uint8)(b & 0x0Fu);
            if ((p->ier & MSER_IER_ETBEI) && (p->lsr & MSER_LSR_THRE))
                p->thre_ip = TRUE;
            mser_irq_recompute();
        }
        break;
    case 2:
        p->fcr = b;
        if (b & MSER_FCR_RX_CLR) {
            p->rx_head = p->rx_tail = p->rx_count = 0u;
            p->lsr &= (uint8)~MSER_LSR_DR;
        }
        if (b & MSER_FCR_TX_CLR) {
            p->lsr |= (MSER_LSR_THRE | MSER_LSR_TEMT);
        }
        mser_irq_recompute();
        break;
    case 3:
        p->lcr = b;
        break;
    case 4: {
        uint8 new_dtr = (uint8)((b & MSER_MCR_DTR) ? 1u : 0u);
        uint8 new_rts = (uint8)((b & MSER_MCR_RTS) ? 1u : 0u);
        p->mcr = (uint8)(b & 0x1Fu);
        if (b & MSER_MCR_LOOP) {
            uint8 loop_msr = 0;
            if (b & MSER_MCR_RTS) loop_msr |= MSER_MSR_CTS;
            if (b & MSER_MCR_DTR) loop_msr |= MSER_MSR_DSR;
            if (b & MSER_MCR_OUT1) loop_msr |= MSER_MSR_RI;
            if (b & MSER_MCR_OUT2) loop_msr |= MSER_MSR_DCD;
            mser_set_msr_lines(p, loop_msr);
        } else {
            mser_update_carrier(p);
            /* [PNP-SER10A] §4.2: DTR held at 1 with RTS 0->1 pulse in command mode emits PnP ID. */
            if (p->modem_enabled && p->mstate == MODEM_IDLE &&
                p->prev_dtr && new_dtr && !p->prev_rts && new_rts) {
                mser_modem_emit_pnp(idx);
            }
        }
        p->prev_dtr = new_dtr;
        p->prev_rts = new_rts;
        mser_irq_recompute();
        break;
    }
    case 7:
        p->scr = b;
        break;
    default:
        break;
    }
}

static t_stat mser_svc(UNIT *uptr)
{
    (void)uptr;
    return SCPE_OK;
}

static t_stat mser_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    mser_gis_mask = 0;
    for (i = 0; i < MSER_NUM_PORTS; i++) {
        mser_port_t *p = &mser_ports[i];
        t_bool keep_modem = p->modem_enabled ? p->modem_enabled : TRUE;
        memset(p, 0, sizeof(*p));
        p->modem_enabled = keep_modem;
        p->dll = 0x0Cu; /* 9600 bps default */
        p->lsr = (uint8)(MSER_LSR_THRE | MSER_LSR_TEMT);
        p->peer_port = -1;
        mser_modem_load_defaults(p);
        mser_update_carrier(p);
        p->msr &= 0xF0u;
        sim_cancel(&mser_unit[i]);
    }
    magnum_irq_clr(MAGNUM_IRQ_EISA_MSER);
    return SCPE_OK;
}

static t_stat mser_set_en(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    mser_enabled = (val != 0);
    mser_irq_recompute();
    return SCPE_OK;
}

static t_stat mser_set_mode(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    ptrdiff_t idx = uptr - mser_unit;
    (void)cptr; (void)desc;
    if (idx < 0 || idx >= (ptrdiff_t)MSER_NUM_PORTS)
        return SCPE_ARG;
    mser_ports[idx].modem_enabled = (val != 0);
    return SCPE_OK;
}

static t_stat mser_show(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    uint32 i;
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "MSER ISA 4-port 16550A (0x%03X-0x%03X, GIS=0x%X): %s\n",
            MSER_IO_BASE, MSER_IO_END - 1u, mser_gis_mask,
            mser_enabled ? "ENABLED" : "DISABLED");
    for (i = 0; i < MSER_NUM_PORTS; i++) {
        const mser_port_t *p = &mser_ports[i];
        fprintf(st, "  MSER%u (0x%03X): %u bps mode=%s state=%d DCD=%d DTR=%d RTS=%d CTS=%d peer=%d\n",
                i, MSER_IO_BASE + i * 8u, mser_port_baud(p),
                p->modem_enabled ? "USR56K" : "DIRECT",
                (int)p->mstate,
                (p->msr & MSER_MSR_DCD) ? 1 : 0,
                (p->mcr & MSER_MCR_DTR) ? 1 : 0,
                (p->mcr & MSER_MCR_RTS) ? 1 : 0,
                (p->msr & MSER_MSR_CTS) ? 1 : 0,
                p->peer_port);
    }
    return SCPE_OK;
}
