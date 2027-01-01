/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * x86_mser.c: Clean-room Oxford OX16PCI954-compatible 4-port PCI 16550A
 * serial expansion card (PCI 00:04.0, vendor 1415:9501, class 07:00:02)
 * with 4 attached clean-room U.S. Robotics 56K FAX EXT virtual modems.
 *
 * References:
 *   [NS16550A]   National Semiconductor PC16550D/NS16550A Datasheet
 *   [OX16PCI954] Oxford Semiconductor OX16PCI954 Quad UART Datasheet
 *   [ITU-V250]   ITU-T Recommendation V.250 (Serial async automatic dialing)
 *   [PNP-SER10A] Microsoft/Hayes External COM Device PnP Spec 1.0a
 *   [USR-AT]     U.S. Robotics 56K External Modem AT Command Reference
 */

#include "x86_defs.h"
#include "x86_sleep.h"
#include "sim_tmxr.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MSER_NUM_PORTS      4u
#define MSER_DEFAULT_SLOT   4u          /* Default PCI slot 00:04.0 */
#define MSER_DEFAULT_BAR0   0xC201u     /* 32-byte I/O: 4x 8-byte 16550A UARTs */
#define MSER_DEFAULT_BAR1   0xC221u     /* 32-byte I/O: GIS at +0x00 */
#define MSER_DEFAULT_IRQ    9u          /* Unused PCI IRQ on 440FX/PIIX3 */
#define MSER_FIFO_SIZE      64u         /* Internal queue (>= 16-byte [NS16550A] FIFO) */

/* 16550A Register offsets */
#define UART_RBR            0u          /* Receive Buffer (read, DLAB=0) */
#define UART_THR            0u          /* Transmit Holding (write, DLAB=0) */
#define UART_DLL            0u          /* Divisor Latch Low (DLAB=1) */
#define UART_IER            1u          /* Interrupt Enable (DLAB=0) */
#define UART_DLM            1u          /* Divisor Latch High (DLAB=1) */
#define UART_IIR            2u          /* Interrupt ID (read) */
#define UART_FCR            2u          /* FIFO Control (write) */
#define UART_LCR            3u          /* Line Control */
#define UART_MCR            4u          /* Modem Control */
#define UART_LSR            5u          /* Line Status */
#define UART_MSR            6u          /* Modem Status */
#define UART_SCR            7u          /* Scratch */

/* IER bits */
#define IER_RDA             0x01u
#define IER_THRE            0x02u
#define IER_RLS             0x04u
#define IER_MS              0x08u

/* LCR bits */
#define LCR_DLAB            0x80u

/* MCR bits */
#define MCR_DTR             0x01u
#define MCR_RTS             0x02u
#define MCR_OUT1            0x04u
#define MCR_OUT2            0x08u
#define MCR_LOOP            0x10u

/* LSR bits */
#define LSR_DR              0x01u
#define LSR_THRE            0x20u
#define LSR_TEMT            0x40u

/* MSR bits */
#define MSR_DCTS            0x01u
#define MSR_DDSR            0x02u
#define MSR_TERI            0x04u
#define MSR_DDCD            0x08u
#define MSR_CTS             0x10u
#define MSR_DSR             0x20u
#define MSR_RI              0x40u
#define MSR_DCD             0x80u

/* Debug flags (DEV_DEBUG) */
#define MSER_DBG_IO         (1u << 0)
#define MSER_DBG_IRQ        (1u << 1)
#define MSER_DBG_AT         (1u << 2)
#define MSER_DBG_DATA       (1u << 3)

typedef enum {
    MODEM_CMD = 0,
    MODEM_RINGING,
    MODEM_DIALING,
    MODEM_ONLINE
} MSER_MODEM_STATE;

typedef struct {
    /* 16550A UART registers */
    uint8  dll;
    uint8  dlm;
    uint8  ier;
    uint8  fcr;
    uint8  lcr;
    uint8  mcr;
    uint8  lsr;
    uint8  msr;
    uint8  scr;
    t_bool thre_ip;             /* Edge-latched THRE interrupt pending */

    /* Receive FIFO */
    uint8  rx_fifo[MSER_FIFO_SIZE];
    uint32 rx_head;
    uint32 rx_tail;
    uint32 rx_count;

    /* Virtual modem configuration & state */
    t_bool modem_enabled;       /* TRUE = USR56K, FALSE = DIRECT */
    MSER_MODEM_STATE state;
    int    peer_port;           /* Sibling port index for LOOP0..3, else -1 */
    uint8  prev_mcr;
    uint32 ring_ticks;
    uint32 ring_count;
    uint32 tx_bytes;
    uint32 rx_bytes;

    /* AT command buffer */
    char   cmd_buf[128];
    uint32 cmd_len;
    char   last_cmd[128];
    int    plus_count;          /* Guarded '+++' escape detector */

    /* Standard Hayes/USR profile state */
    uint8  at_echo;             /* E0/E1 */
    uint8  at_quiet;            /* Q0/Q1 */
    uint8  at_verbose;          /* V0/V1 */
    uint8  at_x;                /* X0..X7 */
    uint8  at_amp_c;            /* &C0/1 */
    uint8  at_amp_d;            /* &D0..3 */
    uint8  at_fclass;           /* 0, 1, 2 */
    uint8  sreg[40];            /* S0..S39 */
} MSER_PORT;

typedef struct {
    const X86_BUS_CB *cb;
    t_bool enabled;

    /* PCI config state */
    uint32 pci_dev;
    uint32 bar0;
    uint32 bar1;
    uint32 bar_port[MSER_NUM_PORTS];    /* BAR2..BAR5: per-port 8B I/O aliases for Win2K mf.sys */
    t_bool bar0_probe;
    t_bool bar1_probe;
    t_bool bar_port_probe[MSER_NUM_PORTS];
    uint16 pci_cmd;
    uint8  irq_line;
    t_bool irq_asserted;

    MSER_PORT port[MSER_NUM_PORTS];
} MSER_STATE;

static MSER_STATE mser;
static TMLN mser_ldsc[MSER_NUM_PORTS];
static TMXR mser_desc_tmxr = { (int32)MSER_NUM_PORTS, 0, 0, mser_ldsc };

static uint32 mser_port_baud (const MSER_PORT *p)
{
    uint32 div = ((uint32)p->dlm << 8) | (uint32)p->dll;
    if (div == 0)
        return 115200u;
    return 1843200u / (16u * div);
}

static uint8 mser_compute_iir (const MSER_PORT *p)
{
    uint8 fifo_bits = (p->fcr & 0x01u) ? 0xC0u : 0x00u;
    if ((p->ier & IER_RLS) && (p->lsr & 0x1Eu))
        return (uint8)(fifo_bits | 0x06u);
    if ((p->ier & IER_RDA) && (p->rx_count > 0u))
        return (uint8)(fifo_bits | 0x04u);
    if ((p->ier & IER_THRE) && p->thre_ip)
        return (uint8)(fifo_bits | 0x02u);
    if ((p->ier & IER_MS) && (p->msr & 0x0Fu))
        return (uint8)(fifo_bits | 0x00u);
    return (uint8)(fifo_bits | 0x01u);
}

static uint8 mser_compute_gis (void)
{
    uint8 gis = 0;
    for (uint32 i = 0; i < MSER_NUM_PORTS; i++) {
        /* [NS16550A] MCR.OUT2 tri-state gates interrupt output to bus IRQ/GIS */
        if (!(mser.port[i].mcr & MCR_OUT2))
            continue;
        uint8 iir = mser_compute_iir (&mser.port[i]);
        if ((iir & 0x01u) == 0u)
            gis |= (uint8)(1u << i);
    }
    return gis;
}

static void mser_update_irq (void)
{
    if (!mser.enabled || !mser.cb || !mser.cb->irq_set)
        return;
    uint8 gis = mser_compute_gis ();
    t_bool want = (gis != 0u);
    if (want != mser.irq_asserted) {
        uint32 irq = mser.irq_line ? (uint32)mser.irq_line : MSER_DEFAULT_IRQ;
        mser.irq_asserted = want;
        sim_debug (MSER_DBG_IRQ, &mser_dev, "INTA# -> %d (gis=0x%02X irq=%u)\n",
                   want ? 1 : 0, gis, irq);
        mser.cb->irq_set (mser.cb->ctx, irq, want);
    }
}

static void mser_set_msr_lines (MSER_PORT *p, uint8 new_lines)
{
    uint8 old_lines = (uint8)(p->msr & 0xF0u);
    uint8 diff = (uint8)(old_lines ^ (new_lines & 0xF0u));
    uint8 delta = 0;
    if (diff & MSR_CTS) delta |= MSR_DCTS;
    if (diff & MSR_DSR) delta |= MSR_DDSR;
    if ((old_lines & MSR_RI) && !(new_lines & MSR_RI)) delta |= MSR_TERI;
    if (diff & MSR_DCD) delta |= MSR_DDCD;
    p->msr = (uint8)((p->msr & 0x0Fu) | delta | (new_lines & 0xF0u));
}

static void mser_update_modem_lines (MSER_PORT *p)
{
    if (p->mcr & MCR_LOOP) {
        uint8 lines = 0;
        if (p->mcr & MCR_RTS)  lines |= MSR_CTS;
        if (p->mcr & MCR_DTR)  lines |= MSR_DSR;
        if (p->mcr & MCR_OUT1) lines |= MSR_RI;
        if (p->mcr & MCR_OUT2) lines |= MSR_DCD;
        mser_set_msr_lines (p, lines);
        return;
    }
    uint8 lines = MSR_CTS | MSR_DSR;
    if (p->state == MODEM_ONLINE || p->at_amp_c == 0u)
        lines |= MSR_DCD;
    if (p->state == MODEM_RINGING && (p->ring_ticks & 1u))
        lines |= MSR_RI;
    mser_set_msr_lines (p, lines);
}

static void mser_rx_push (MSER_PORT *p, uint8 ch)
{
    if (p->rx_count >= MSER_FIFO_SIZE) {
        p->lsr |= 0x02u; /* OE */
        return;
    }
    p->rx_fifo[p->rx_head] = ch;
    p->rx_head = (p->rx_head + 1u) % MSER_FIFO_SIZE;
    p->rx_count++;
    p->rx_bytes++;
    p->lsr |= LSR_DR;
}

static void mser_rx_push_str (MSER_PORT *p, const char *s)
{
    while (*s)
        mser_rx_push (p, (uint8)*s++);
}

static void mser_emit_result (MSER_PORT *p, int code, const char *text)
{
    if (p->at_quiet)
        return;
    if (p->at_verbose) {
        mser_rx_push_str (p, "\r\n");
        mser_rx_push_str (p, text);
        mser_rx_push_str (p, "\r\n");
    } else {
        char buf[16];
        snprintf (buf, sizeof (buf), "%d\r", code);
        mser_rx_push_str (p, buf);
    }
}

/* [PNP-SER10A] §4.2: Emit 7-bit External Serial PnP 1.0a ID packet */
static void mser_emit_pnp_id (MSER_PORT *p)
{
    /* [PNP-SER10A] §4.2.1-4.2.3: Minimal 7-bit PnP COM ID packet (no extended
     * fields, so no checksum required):
     *   '(' (0x28) + Rev 1.00 ("!$" = 0x21,0x24) + EISA("USR") + ProdID("3040")
     *   + ')' (0x29).
     * Win2K serenum.sys parses this into SERENUM\USR3040, which matches inbox
     * WHQL mdmusrk1.inf ("Sportster 56k Data Fax PnP", 115,200 bps). */
    static const char pkt[] = "(!$USR3040)";
    mser_rx_push_str (p, pkt);
    sim_debug (MSER_DBG_AT, &mser_dev, "PnP 1.0a ID emitted: %s\n", pkt);
}

static void mser_modem_defaults (MSER_PORT *p, t_bool full_reset)
{
    p->at_echo = 1;
    p->at_quiet = 0;
    p->at_verbose = 1;
    p->at_x = 4;
    p->at_amp_c = 1;
    p->at_amp_d = 2;
    p->at_fclass = 0;
    memset (p->sreg, 0, sizeof (p->sreg));
    p->sreg[2] = 43;    /* '+' escape char */
    p->sreg[3] = 13;    /* CR */
    p->sreg[4] = 10;    /* LF */
    p->sreg[5] = 8;     /* BS */
    p->sreg[7] = 60;    /* Carrier wait */
    p->sreg[12] = 50;   /* Guard time */
    if (full_reset) {
        p->state = MODEM_CMD;
        p->peer_port = -1;
        p->cmd_len = 0;
        p->plus_count = 0;
    }
    mser_update_modem_lines (p);
}

static void mser_hangup (int idx, t_bool notify_self)
{
    MSER_PORT *p = &mser.port[idx];
    int peer_idx = p->peer_port;
    p->state = MODEM_CMD;
    p->peer_port = -1;
    p->plus_count = 0;
    mser_update_modem_lines (p);
    if (notify_self)
        mser_emit_result (p, 0, "OK");
    if (peer_idx >= 0 && peer_idx < (int)MSER_NUM_PORTS && peer_idx != idx) {
        MSER_PORT *q = &mser.port[peer_idx];
        if (q->peer_port == idx) {
            q->state = MODEM_CMD;
            q->peer_port = -1;
            q->plus_count = 0;
            mser_update_modem_lines (q);
            mser_emit_result (q, 3, "NO CARRIER");
        }
    }
}

static void mser_answer_call (int idx)
{
    MSER_PORT *p = &mser.port[idx];
    if (p->state != MODEM_RINGING || p->peer_port < 0 || p->peer_port >= (int)MSER_NUM_PORTS) {
        mser_emit_result (p, 3, "NO CARRIER");
        return;
    }
    int peer_idx = p->peer_port;
    MSER_PORT *caller = &mser.port[peer_idx];
    p->state = MODEM_ONLINE;
    caller->state = MODEM_ONLINE;
    mser_update_modem_lines (p);
    mser_update_modem_lines (caller);
    const char *msg = (p->at_x >= 4) ? "CONNECT 57600/ARQ/V90/LAPM/V42BIS" : "CONNECT 115200";
    mser_emit_result (caller, 1, msg);
    mser_emit_result (p, 1, msg);
}

static int mser_parse_uint (const char **pp)
{
    int v = 0;
    while (isdigit ((unsigned char)**pp)) {
        v = v * 10 + (**pp - '0');
        (*pp)++;
    }
    return v;
}

static void mser_exec_at (int idx, const char *raw)
{
    MSER_PORT *p = &mser.port[idx];
    char line[128];
    size_t n = 0;
    for (size_t i = 0; raw[i] && n + 1 < sizeof (line); i++)
        line[n++] = (char)toupper ((unsigned char)raw[i]);
    line[n] = '\0';

    sim_debug (MSER_DBG_AT, &mser_dev, "port%d AT cmd: '%s'\n", idx, line);

    if (n < 2 || line[0] != 'A' || line[1] != 'T')
        return;
    if (strcmp (line, "AT") == 0) {
        mser_emit_result (p, 0, "OK");
        return;
    }

    const char *s = line + 2;
    while (*s) {
        while (*s == ' ')
            s++;
        if (!*s)
            break;
        char c = *s++;
        switch (c) {
        case 'Z':
            if (isdigit ((unsigned char)*s)) s++;
            mser_modem_defaults (p, TRUE);
            break;
        case 'E':
            p->at_echo = (*s == '0') ? 0 : 1;
            if (isdigit ((unsigned char)*s)) s++;
            break;
        case 'Q':
            p->at_quiet = (*s == '1') ? 1 : 0;
            if (isdigit ((unsigned char)*s)) s++;
            break;
        case 'V':
            p->at_verbose = (*s == '0') ? 0 : 1;
            if (isdigit ((unsigned char)*s)) s++;
            break;
        case 'X':
            if (isdigit ((unsigned char)*s))
                p->at_x = (uint8)mser_parse_uint (&s);
            break;
        case 'H':
            if (isdigit ((unsigned char)*s)) s++;
            mser_hangup (idx, FALSE);
            break;
        case 'A':
            mser_answer_call (idx);
            return;
        case 'O':
            if (isdigit ((unsigned char)*s)) s++;
            if (p->peer_port >= 0) {
                p->state = MODEM_ONLINE;
                mser_update_modem_lines (p);
                mser_emit_result (p, 1, "CONNECT 115200");
                return;
            }
            mser_emit_result (p, 3, "NO CARRIER");
            return;
        case 'M': case 'L': case 'B': case 'N': case 'W':
            if (isdigit ((unsigned char)*s)) s++;
            break;
        case '\\': case '%':
            if (*s) s++;
            if (isdigit ((unsigned char)*s)) s++;
            break;
        case '&': {
            char sub = *s ? *s++ : '\0';
            if (sub == 'F') {
                if (isdigit ((unsigned char)*s)) s++;
                mser_modem_defaults (p, FALSE);
            } else if (sub == 'C') {
                p->at_amp_c = (*s == '0') ? 0 : 1;
                if (isdigit ((unsigned char)*s)) s++;
                mser_update_modem_lines (p);
            } else if (sub == 'D') {
                if (isdigit ((unsigned char)*s))
                    p->at_amp_d = (uint8)mser_parse_uint (&s);
            } else if (sub == 'V') {
                char buf[160];
                snprintf (buf, sizeof (buf),
                          "\r\nE%u Q%u V%u X%u &C%u &D%u S0=%u S7=%u\r\n",
                          p->at_echo, p->at_quiet, p->at_verbose, p->at_x,
                          p->at_amp_c, p->at_amp_d, p->sreg[0], p->sreg[7]);
                mser_rx_push_str (p, buf);
            } else if (sub == 'K' || sub == 'H' || sub == 'I' || sub == 'R' ||
                       sub == 'B' || sub == 'M' || sub == 'W') {
                if (isdigit ((unsigned char)*s)) s++;
            } else {
                mser_emit_result (p, 4, "ERROR");
                return;
            }
            break;
        }
        case 'S': {
            int reg = mser_parse_uint (&s);
            if (*s == '=') {
                s++;
                int val = mser_parse_uint (&s);
                if (reg >= 0 && reg < 40)
                    p->sreg[reg] = (uint8)(val & 0xFF);
            } else if (*s == '?') {
                s++;
                char buf[16];
                uint8 v = (reg >= 0 && reg < 40) ? p->sreg[reg] : 0;
                snprintf (buf, sizeof (buf), "\r\n%03u\r\n", (unsigned)v);
                mser_rx_push_str (p, buf);
            }
            break;
        }
        case 'I': {
            int q = isdigit ((unsigned char)*s) ? mser_parse_uint (&s) : 0;
            switch (q) {
            case 0: mser_rx_push_str (p, "\r\n5601\r\n"); break;
            case 1: mser_rx_push_str (p, "\r\nA1B2\r\n"); break;
            case 2: break;
            case 3: mser_rx_push_str (p, "\r\nU.S. Robotics 56K FAX EXT V5.2.1\r\n"); break;
            case 4: mser_rx_push_str (p, "\r\nU.S. Robotics 56K FAX EXT Settings...\r\n"); break;
            case 5: mser_rx_push_str (p, "\r\nU.S. Robotics 56K FAX EXT NVRAM Settings...\r\n"); break;
            case 6: {
                char buf[128];
                snprintf (buf, sizeof (buf),
                          "\r\nChars Sent: %u  Chars Recv: %u\r\nSpeed: 56000/115200 LAPM/V42BIS\r\n",
                          p->tx_bytes, p->rx_bytes);
                mser_rx_push_str (p, buf);
                break;
            }
            case 7:
                mser_rx_push_str (p,
                    "\r\nProduct type: US/Canada External\r\n"
                    "Options: V32bis,V.FC,V.34+,x2,V.90,V.92\r\n"
                    "Fax Options: Class 1/Class 2.0\r\n"
                    "DTE Speed: 115200\r\n");
                break;
            default:
                mser_emit_result (p, 4, "ERROR");
                return;
            }
            break;
        }
        case '+': {
            if (strncmp (s, "FCLASS=?", 8) == 0) {
                mser_rx_push_str (p, "\r\n0,1,2.0\r\n");
                s += 8;
            } else if (strncmp (s, "FCLASS?", 7) == 0) {
                char buf[16];
                snprintf (buf, sizeof (buf), "\r\n%u\r\n", (unsigned)p->at_fclass);
                mser_rx_push_str (p, buf);
                s += 7;
            } else if (strncmp (s, "FCLASS=", 7) == 0) {
                s += 7;
                p->at_fclass = (uint8)mser_parse_uint (&s);
                if (*s == '.' && *(s + 1) == '0') s += 2;
            } else if (strncmp (s, "MS=?", 4) == 0) {
                mser_rx_push_str (p, "\r\n(V92,V90,V34,V32B,V32),(0,1),(300-56000)\r\n");
                s += 4;
            } else if (strncmp (s, "MS?", 3) == 0) {
                mser_rx_push_str (p, "\r\nV90,1,300,56000,300,56000\r\n");
                s += 3;
            } else if (strncmp (s, "MS=", 3) == 0) {
                while (*s) s++;
            } else if (strncmp (s, "GCI=?", 5) == 0) {
                mser_rx_push_str (p, "\r\n(B5)\r\n");
                s += 5;
            } else if (strncmp (s, "GCI?", 4) == 0) {
                mser_rx_push_str (p, "\r\n+GCI: B5\r\n");
                s += 4;
            } else {
                mser_emit_result (p, 4, "ERROR");
                return;
            }
            break;
        }
        case 'D': {
            if (*s == 'T' || *s == 'P') s++;
            while (*s == ' ' || *s == '\t') s++;
            int target = -1;
            if (strncmp (s, "LOOP", 4) == 0 && isdigit ((unsigned char)s[4]))
                target = s[4] - '0';
            else if (strncmp (s, "555", 3) == 0 && isdigit ((unsigned char)s[3]))
                target = s[3] - '0';
            if (target >= 0 && target < (int)MSER_NUM_PORTS && target != idx) {
                MSER_PORT *callee = &mser.port[target];
                if (callee->state == MODEM_CMD) {
                    p->state = MODEM_DIALING;
                    p->peer_port = target;
                    callee->state = MODEM_RINGING;
                    callee->peer_port = idx;
                    callee->ring_ticks = 1;
                    callee->ring_count = 1;
                    mser_update_modem_lines (callee);
                    mser_emit_result (callee, 2, "RING");
                    if (callee->sreg[0] > 0)
                        mser_answer_call (target);
                    return;
                }
                mser_emit_result (p, 7, "BUSY");
                return;
            }
            mser_emit_result (p, 3, "NO CARRIER");
            return;
        }
        default:
            mser_emit_result (p, 4, "ERROR");
            return;
        }
    }
    mser_emit_result (p, 0, "OK");
}

static void mser_tx_byte (int idx, uint8 b)
{
    MSER_PORT *p = &mser.port[idx];
    p->tx_bytes++;

    if (p->mcr & MCR_LOOP) {
        mser_rx_push (p, b);
        mser_update_irq ();
        return;
    }

    if (!p->modem_enabled) {
        if (mser_ldsc[idx].conn)
            tmxr_putc_ln (&mser_ldsc[idx], (int32)b);
        return;
    }

    if (p->state == MODEM_ONLINE) {
        if (b == p->sreg[2]) {
            p->plus_count++;
            if (p->plus_count == 3) {
                p->plus_count = 0;
                p->state = MODEM_CMD;
                mser_update_modem_lines (p);
                mser_emit_result (p, 0, "OK");
                mser_update_irq ();
                return;
            }
        } else {
            p->plus_count = 0;
        }
        if (p->peer_port >= 0 && p->peer_port < (int)MSER_NUM_PORTS) {
            mser_rx_push (&mser.port[p->peer_port], b);
        } else if (mser_ldsc[idx].conn) {
            tmxr_putc_ln (&mser_ldsc[idx], (int32)b);
        }
        mser_update_irq ();
        return;
    }

    /* Command mode */
    if (p->at_echo && b != '\r' && b != '\n') {
        mser_rx_push (p, b);
    } else if (p->at_echo && b == '\r') {
        mser_rx_push (p, '\r');
    }

    if (b == '\b' || b == 0x7Fu) {
        if (p->cmd_len > 0)
            p->cmd_len--;
    } else if (b == '\r') {
        p->cmd_buf[p->cmd_len] = '\0';
        if (p->cmd_len == 2 &&
            (p->cmd_buf[0] == 'A' || p->cmd_buf[0] == 'a') &&
            p->cmd_buf[1] == '/') {
            mser_exec_at (idx, p->last_cmd);
        } else if (p->cmd_len > 0) {
            strncpy (p->last_cmd, p->cmd_buf, sizeof (p->last_cmd) - 1);
            p->last_cmd[sizeof (p->last_cmd) - 1] = '\0';
            mser_exec_at (idx, p->cmd_buf);
        }
        p->cmd_len = 0;
    } else if (b == '\n') {
        /* Ignore LF in CR-terminated AT commands */
    } else if (p->cmd_len + 1 < sizeof (p->cmd_buf)) {
        p->cmd_buf[p->cmd_len++] = (char)b;
    }
    mser_update_irq ();
}

static uint8 mser_uart_rd8 (int idx, uint32 reg)
{
    MSER_PORT *p = &mser.port[idx];
    uint8 v = 0;
    switch (reg & 7u) {
    case UART_RBR:
        if (p->lcr & LCR_DLAB) {
            v = p->dll;
        } else if (p->rx_count > 0) {
            v = p->rx_fifo[p->rx_tail];
            p->rx_tail = (p->rx_tail + 1u) % MSER_FIFO_SIZE;
            p->rx_count--;
            if (p->rx_count == 0)
                p->lsr &= (uint8)~LSR_DR;
            sim_debug (MSER_DBG_DATA, &mser_dev, "port%d RX 0x%02X '%c' (rem=%u)\n",
                       idx, v, (v >= 0x20 && v < 0x7F) ? (char)v : '.', p->rx_count);
        }
        break;
    case UART_IER:
        v = (p->lcr & LCR_DLAB) ? p->dlm : p->ier;
        break;
    case UART_IIR:
        v = mser_compute_iir (p);
        if ((v & 0x0Fu) == 0x02u)
            p->thre_ip = FALSE;
        break;
    case UART_LCR:
        v = p->lcr;
        break;
    case UART_MCR:
        v = p->mcr;
        break;
    case UART_LSR:
        v = (uint8)(p->lsr | LSR_THRE | LSR_TEMT);
        p->lsr &= (uint8)~0x1Eu;
        break;
    case UART_MSR:
        v = p->msr;
        p->msr &= 0xF0u;
        break;
    case UART_SCR:
        v = p->scr;
        break;
    }
    mser_update_irq ();
    return v;
}

static void mser_uart_wr8 (int idx, uint32 reg, uint8 val)
{
    MSER_PORT *p = &mser.port[idx];
    switch (reg & 7u) {
    case UART_THR:
        if (p->lcr & LCR_DLAB) {
            p->dll = val;
        } else {
            p->thre_ip = TRUE;
            mser_tx_byte (idx, val);
        }
        break;
    case UART_IER:
        if (p->lcr & LCR_DLAB) {
            p->dlm = val;
        } else {
            uint8 old_ier = p->ier;
            p->ier = (uint8)(val & 0x0Fu);
            if (!(old_ier & IER_THRE) && (p->ier & IER_THRE))
                p->thre_ip = TRUE;
        }
        break;
    case UART_FCR:
        sim_debug (MSER_DBG_IO, &mser_dev, "port%d WR FCR=0x%02X (rx_cnt=%u)\n", idx, val, p->rx_count);
        p->fcr = (uint8)(val & 0xC1u);
        if (val & 0x02u) {
            p->rx_head = p->rx_tail = p->rx_count = 0;
            p->lsr &= (uint8)~LSR_DR;
        }
        if (val & 0x04u)
            p->thre_ip = TRUE;
        break;
    case UART_LCR:
        sim_debug (MSER_DBG_IO, &mser_dev, "port%d WR LCR=0x%02X (baud=%u)\n", idx, val, mser_port_baud (p));
        p->lcr = val;
        break;
    case UART_MCR: {
        uint8 prev = p->mcr;
        p->mcr = (uint8)(val & 0x1Fu);
        sim_debug (MSER_DBG_IO, &mser_dev, "port%d WR MCR=0x%02X (prev=0x%02X baud=%u lcr=0x%02X)\n",
                   idx, p->mcr, prev, mser_port_baud (p), p->lcr);
        if ((p->mcr & MCR_LOOP) != (prev & MCR_LOOP))
            mser_update_modem_lines (p);
        /* [PNP-SER10A] §3.1: Emit PnP ID strictly at 1200 bps 7-bit (LCR[1:0]==2)
         * on DTR=1 + RTS 0->1 while idle so serenum.sys enumerates USR3040 without
         * injecting PnP bytes when apps open the port in 8-bit mode. */
        if (p->modem_enabled && p->state == MODEM_CMD && !(p->mcr & MCR_LOOP)) {
            if (mser_port_baud (p) == 1200u && (p->lcr & 0x03u) == 0x02u &&
                (p->mcr & MCR_DTR) && !(prev & MCR_RTS) && (p->mcr & MCR_RTS))
                mser_emit_pnp_id (p);
            /* &D2: DTR drop hangs up active call */
            if (p->at_amp_d >= 2 && (prev & MCR_DTR) && !(p->mcr & MCR_DTR))
                mser_hangup (idx, FALSE);
        }
        p->prev_mcr = prev;
        break;
    }
    case UART_LSR:
        break;
    case UART_MSR:
        break;
    case UART_SCR:
        p->scr = val;
        break;
    }
    mser_update_irq ();
}

static void mser_reset (const X86_BUS_CB *cb)
{
    if (cb)
        mser.cb = cb;
    mser.bar0 = MSER_DEFAULT_BAR0;
    mser.bar1 = MSER_DEFAULT_BAR1;
    mser.bar0_probe = FALSE;
    mser.bar1_probe = FALSE;
    for (uint32 i = 0; i < MSER_NUM_PORTS; i++) {
        mser.bar_port[i] = ((MSER_DEFAULT_BAR1 & 0xFFE0u) + 0x20u + i * 8u) | 0x01u;
        mser.bar_port_probe[i] = FALSE;
    }
    mser.pci_cmd = 0x0001u; /* I/O space enabled */
    mser.irq_line = (uint8)x86_pci_route_irq (mser.pci_dev, 1u);
    mser.irq_asserted = FALSE;
    for (uint32 i = 0; i < MSER_NUM_PORTS; i++) {
        MSER_PORT *p = &mser.port[i];
        t_bool mod = p->modem_enabled;
        memset (p, 0, sizeof (*p));
        p->modem_enabled = mod;
        p->dll = 1; /* 115,200 bps default */
        p->lsr = LSR_THRE | LSR_TEMT;
        p->peer_port = -1;
        mser_modem_defaults (p, TRUE);
    }
}

t_bool x86_mser_is_enabled (void)
{
    return mser.enabled && !(mser_dev.flags & DEV_DIS);
}

uint32 x86_mser_get_slot (void)
{
    return mser.pci_dev ? mser.pci_dev : MSER_DEFAULT_SLOT;
}

uint32 x86_mser_pci_rd (uint32 reg)
{
    switch (reg & 0xFCu) {
    case 0x00u: return 0x95011415u; /* [OX16PCI954] Oxford 1415:9501 */
    case 0x04u: return (uint32)mser.pci_cmd;
    case 0x08u: return 0x07000201u; /* Class 07:00:02 (16550A), Rev 0x01 */
    case 0x0Cu: return 0x00000000u; /* Header Type 0 */
    case 0x10u: return mser.bar0_probe ? 0xFFFFFFE1u : mser.bar0;
    case 0x14u: return mser.bar1_probe ? 0xFFFFFFE1u : mser.bar1;
    /* Guest workaround (Windows 2000 mf.sys): Win2K mf.sys does not support
     * XP's VaryingResourceMap; exposing 4 per-port 8-byte I/O BAR aliases
     * (BAR2..BAR5 at 0xC240..0xC25F) allows ox16pci954.inf to map each child
     * *PNP0501 via whole-BAR ResourceMap while preserving BAR0/BAR1 for Unix. */
    case 0x18u: return mser.bar_port_probe[0] ? 0xFFFFFFF9u : mser.bar_port[0];
    case 0x1Cu: return mser.bar_port_probe[1] ? 0xFFFFFFF9u : mser.bar_port[1];
    case 0x20u: return mser.bar_port_probe[2] ? 0xFFFFFFF9u : mser.bar_port[2];
    case 0x24u: return mser.bar_port_probe[3] ? 0xFFFFFFF9u : mser.bar_port[3];
    case 0x2Cu: return 0x00001415u; /* Subsystem VID/DID */
    case 0x3Cu: return (uint32)mser.irq_line | 0x00000100u; /* INTA# */
    default:    return 0x00000000u;
    }
}

void x86_mser_pci_wr (uint32 reg, uint32 val)
{
    switch (reg & 0xFCu) {
    case 0x04u:
        mser.pci_cmd = (uint16)(val & 0xFFFFu);
        x86_io_port_tabs_clear ();
        break;
    case 0x10u:
        if (val == 0xFFFFFFFFu) {
            mser.bar0_probe = TRUE;
        } else {
            mser.bar0_probe = FALSE;
            mser.bar0 = (val & 0x0000FFE0u) | 0x01u;
            x86_io_port_tabs_clear ();
        }
        break;
    case 0x14u:
        if (val == 0xFFFFFFFFu) {
            mser.bar1_probe = TRUE;
        } else {
            mser.bar1_probe = FALSE;
            mser.bar1 = (val & 0x0000FFE0u) | 0x01u;
            x86_io_port_tabs_clear ();
        }
        break;
    case 0x18u:
    case 0x1Cu:
    case 0x20u:
    case 0x24u: {
        uint32 idx = ((reg & 0xFCu) - 0x18u) >> 2;
        if (val == 0xFFFFFFFFu) {
            mser.bar_port_probe[idx] = TRUE;
        } else {
            mser.bar_port_probe[idx] = FALSE;
            mser.bar_port[idx] = (val & 0x0000FFF8u) | 0x01u;
            x86_io_port_tabs_clear ();
        }
        break;
    }
    case 0x3Cu:
        mser.irq_line = (uint8)(val & 0xFFu);
        break;
    default:
        break;
    }
}

static t_bool mser_io_rd (uint16 port, uint32 size, uint32 *val)
{
    if (!mser.enabled || !(mser.pci_cmd & 0x01u))
        return FALSE;
    uint16 b0 = (uint16)(mser.bar0 & 0xFFE0u);
    uint16 b1 = (uint16)(mser.bar1 & 0xFFE0u);
    if (b0 && port >= b0 && port < (uint16)(b0 + 32u)) {
        uint32 v = 0;
        for (uint32 i = 0; i < size; i++) {
            uint32 off = (uint32)((port + i) - b0);
            int idx = (int)(off >> 3);
            if (idx >= 0 && idx < (int)MSER_NUM_PORTS)
                v |= (uint32)mser_uart_rd8 (idx, off & 7u) << (i * 8u);
        }
        *val = v;
        return TRUE;
    }
    if (b1 && port >= b1 && port < (uint16)(b1 + 32u)) {
        *val = (port == b1) ? (uint32)mser_compute_gis () : 0u;
        return TRUE;
    }
    for (int idx = 0; idx < (int)MSER_NUM_PORTS; idx++) {
        uint16 bp = (uint16)(mser.bar_port[idx] & 0xFFF8u);
        if (bp && port >= bp && port < (uint16)(bp + 8u)) {
            uint32 v = 0;
            for (uint32 i = 0; i < size; i++) {
                uint32 off = (uint32)((port + i) - bp);
                if (off < 8u)
                    v |= (uint32)mser_uart_rd8 (idx, off) << (i * 8u);
            }
            *val = v;
            return TRUE;
        }
    }
    return FALSE;
}

static t_bool mser_io_wr (uint16 port, uint32 val, uint32 size)
{
    if (!mser.enabled || !(mser.pci_cmd & 0x01u))
        return FALSE;
    uint16 b0 = (uint16)(mser.bar0 & 0xFFE0u);
    uint16 b1 = (uint16)(mser.bar1 & 0xFFE0u);
    if (b0 && port >= b0 && port < (uint16)(b0 + 32u)) {
        for (uint32 i = 0; i < size; i++) {
            uint32 off = (uint32)((port + i) - b0);
            int idx = (int)(off >> 3);
            if (idx >= 0 && idx < (int)MSER_NUM_PORTS)
                mser_uart_wr8 (idx, off & 7u, (uint8)((val >> (i * 8u)) & 0xFFu));
        }
        return TRUE;
    }
    if (b1 && port >= b1 && port < (uint16)(b1 + 32u))
        return TRUE;
    for (int idx = 0; idx < (int)MSER_NUM_PORTS; idx++) {
        uint16 bp = (uint16)(mser.bar_port[idx] & 0xFFF8u);
        if (bp && port >= bp && port < (uint16)(bp + 8u)) {
            for (uint32 i = 0; i < size; i++) {
                uint32 off = (uint32)((port + i) - bp);
                if (off < 8u)
                    mser_uart_wr8 (idx, off, (uint8)((val >> (i * 8u)) & 0xFFu));
            }
            return TRUE;
        }
    }
    return FALSE;
}

static t_uint64 mser_next_poll_ns = 0ull;
static uint32   mser_last_act_ms = 0u;

void x86_mser_poll (void)
{
    if (!mser.enabled || mser_desc_tmxr.master == 0) {
        mser_next_poll_ns = 0ull;
        return;
    }
    t_bool sleep_on = x86_periph_sleep_enabled ();
    t_uint64 now_ns = x86_monotonic_ns ();
    if (sleep_on && mser_next_poll_ns != 0ull && now_ns < mser_next_poll_ns)
        return;
    uint32 now_ms = sim_os_msec ();
    t_bool active = FALSE;
    int32 ln = tmxr_poll_conn (&mser_desc_tmxr);
    if (ln >= 0 && ln < (int32)MSER_NUM_PORTS) {
        mser_ldsc[ln].rcve = 1;
        active = TRUE;
    }
    tmxr_poll_rx (&mser_desc_tmxr);
    for (int i = 0; i < (int)MSER_NUM_PORTS; i++) {
        if (mser_ldsc[i].conn) {
            active = TRUE;
            int32 ch = tmxr_getc_ln (&mser_ldsc[i]);
            if (ch & TMXR_VALID)
                mser_rx_push (&mser.port[i], (uint8)(ch & 0xFF));
        }
    }
    mser_update_irq ();
    if (active)
        mser_last_act_ms = now_ms;
    if (sleep_on) {
        uint32 delay_us = (active || (now_ms - mser_last_act_ms) < X86_SLEEP_SER_ACTIVE_MS)
            ? X86_SLEEP_MSER_ACTIVE_US
            : X86_SLEEP_MSER_IDLE_US;
        mser_next_poll_ns = now_ns + (t_uint64)delay_us * 1000ull;
    } else {
        mser_next_poll_ns = 0ull;
    }
}

static const X86_PERIPH_OPS mser_ops = {
    "MSER",
    mser_io_rd,
    mser_io_wr,
    NULL,
    NULL,
    mser_reset
};

void x86_mser_register (void)
{
    mser.enabled = TRUE;
    mser.pci_dev = MSER_DEFAULT_SLOT;
    for (uint32 i = 0; i < MSER_NUM_PORTS; i++)
        mser.port[i].modem_enabled = TRUE;
    mser_reset (NULL);
    x86_register_periph (&mser_ops);
}

static t_stat mser_dev_reset (DEVICE *dptr)
{
    (void)dptr;
    mser_reset (&x86_bus);
    return SCPE_OK;
}

static t_stat mser_attach (UNIT *uptr, CONST char *cptr)
{
    mser_next_poll_ns = 0ull;
    return tmxr_attach (&mser_desc_tmxr, uptr, cptr);
}

static t_stat mser_detach (UNIT *uptr)
{
    return tmxr_detach (&mser_desc_tmxr, uptr);
}

static t_stat mser_set_slot (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    unsigned int bus = 0u, dev = 0u;
    (void)uptr;
    (void)val;
    (void)desc;
    if (!cptr || sscanf (cptr, "%u:%u", &bus, &dev) != 2)
        return SCPE_ARG;
    if (bus != 0u || dev >= 32u)
        return SCPE_ARG;
    if (x86_pci_slot_in_use ((uint32)dev, "MSER"))
        return SCPE_ARG;
    mser.pci_dev = (uint32)dev;
    mser.irq_line = (uint8)x86_pci_route_irq (mser.pci_dev, 1u);
    x86_mp_rebuild ();
    return SCPE_OK;
}

static t_stat mser_show_slot (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    fprintf (st, "%s slot=0:%u (BAR0=0x%04X BAR1=0x%04X IRQ=%u)",
             x86_mser_is_enabled () ? "enabled" : "disabled",
             x86_mser_get_slot (),
             mser.bar0 & 0xFFE0u, mser.bar1 & 0xFFE0u,
             mser.irq_line);
    return SCPE_OK;
}

static t_stat mser_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr;
    (void)val;
    (void)desc;
    fprintf (st, "MSER: %s | PCI 00:%02X.0 (1415:9501) BAR0=0x%04X BAR1=0x%04X IRQ=%u GIS=0x%02X\n",
             x86_mser_is_enabled () ? "ENABLED" : "DISABLED",
             x86_mser_get_slot (),
             mser.bar0 & 0xFFE0u, mser.bar1 & 0xFFE0u,
             mser.irq_line, mser_compute_gis ());
    for (uint32 i = 0; i < MSER_NUM_PORTS; i++) {
        const MSER_PORT *p = &mser.port[i];
        fprintf (st, "  Port %u: %s baud=%u state=%d DCD=%d DTR=%d RTS=%d CTS=%d peer=%d\n",
                 i, p->modem_enabled ? "USR56K" : "DIRECT",
                 mser_port_baud (p), (int)p->state,
                 (p->msr & MSR_DCD) ? 1 : 0, (p->mcr & MCR_DTR) ? 1 : 0,
                 (p->mcr & MCR_RTS) ? 1 : 0, (p->msr & MSR_CTS) ? 1 : 0,
                 p->peer_port);
    }
    return SCPE_OK;
}

static UNIT mser_unit = { UDATA (NULL, UNIT_ATTABLE | UNIT_IDLE, 0) };

static DEBTAB mser_debug[] = {
    { "IO",   MSER_DBG_IO,   "UART register I/O" },
    { "IRQ",  MSER_DBG_IRQ,  "Shared PCI INTA# transitions" },
    { "AT",   MSER_DBG_AT,   "USR 56K AT commands and PnP ID" },
    { "DATA", MSER_DBG_DATA, "Serial TX/RX data" },
    { NULL, 0 }
};

static MTAB mser_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR | MTAB_NC, 0, "SLOT",  "SLOT=<bus>:<dev>", &mser_set_slot, &mser_show_slot, NULL, "Set PCI slot <bus>:<dev> (default 0:4)" },
    { MTAB_XTD | MTAB_VDV | MTAB_NMO,            0, "STATE", NULL,               NULL,           &mser_show_state, NULL, "Show MSER PCI & port state" },
    { 0 }
};

static const char *mser_desc (DEVICE *dptr)
{
    (void)dptr;
    return "Oxford OX16PCI954 4-Port PCI 16550A Serial + 4x USR 56K Modems (PCI 00:04.0)";
}

DEVICE mser_dev = {
    "MSER", &mser_unit, NULL, mser_mod,
    1, 16, 16, 1, 16, 8,
    NULL, NULL, &mser_dev_reset,
    NULL, &mser_attach, &mser_detach,
    NULL, DEV_DEBUG | DEV_DISABLE, 0, mser_debug,
    NULL, NULL, NULL, NULL, NULL,
    &mser_desc
};
