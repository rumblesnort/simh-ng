/* alpha_mser.c: Clean-room OX16PCI954 4-port 16550A PCI serial & USR56K modem

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   References:
     [NS16550A]   National Semiconductor PC16550D / NS16550A Datasheet
     [OX16PCI954] Oxford Semiconductor OX16PCI954 Quad UART Data Sheet
     [ITU-V250]   ITU-T Recommendation V.250 Serial Asynchronous AT Commands
     [PNP-SER10A] External Plug and Play Serial Device Specification 1.0a
     [USR-AT]     U.S. Robotics 56K External / Courier AT Command Reference
*/

#include "alpha_mser.h"
#include "alpha_sleep.h"
#include "sim_tmxr.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MSER_FIFO_SIZE      16u
#define MSER_MODEM_RX_SZ    1024u
#define MSER_AT_BUF_SZ      160u
#define MSER_SREG_COUNT     39u

#define MSER_DBG_IO         0x0001u
#define MSER_DBG_IRQ        0x0002u
#define MSER_DBG_AT         0x0004u
#define MSER_DBG_DATA       0x0008u

/* 16550A IER bits [NS16550A] §8.2 */
#define IER_ERBFI           0x01u
#define IER_ETBEI           0x02u
#define IER_ELSI            0x04u
#define IER_EDSSI           0x08u

/* 16550A IIR codes [NS16550A] §8.3 */
#define IIR_NO_INT          0x01u
#define IIR_RLS             0x06u
#define IIR_RDA             0x04u
#define IIR_CTI             0x0Cu
#define IIR_THRE            0x02u
#define IIR_MS              0x00u
#define IIR_FIFO_EN         0xC0u

/* 16550A MCR bits [NS16550A] §8.5 */
#define MCR_DTR             0x01u
#define MCR_RTS             0x02u
#define MCR_OUT1            0x04u
#define MCR_OUT2            0x08u
#define MCR_LOOP            0x10u

/* 16550A LSR bits [NS16550A] §8.6 */
#define LSR_DR              0x01u
#define LSR_OE              0x02u
#define LSR_THRE            0x20u
#define LSR_TEMT            0x40u

/* 16550A MSR bits [NS16550A] §8.7 */
#define MSR_DCTS            0x01u
#define MSR_DDSR            0x02u
#define MSR_TERI            0x04u
#define MSR_DDCD            0x08u
#define MSR_CTS             0x10u
#define MSR_DSR             0x20u
#define MSR_RI              0x40u
#define MSR_DCD             0x80u

typedef enum {
    MDM_IDLE = 0,
    MDM_RINGING,
    MDM_ONLINE,
    MDM_ONLINE_CMD
    } MDM_STATE;

typedef struct {
    /* 16550A UART state */
    uint8 ier;
    uint8 fcr;
    uint8 lcr;
    uint8 mcr;
    uint8 lsr;
    uint8 msr;
    uint8 scr;
    uint8 dll;
    uint8 dlm;
    t_bool thre_ip;
    uint8 rx_fifo[MSER_FIFO_SIZE];
    uint32 rx_head;
    uint32 rx_count;
    uint8 tx_fifo[MSER_FIFO_SIZE];
    uint32 tx_count;

    /* USR56K virtual modem state */
    t_bool modem_mode;      /* TRUE=USR56K (default), FALSE=DIRECT TMXR */
    MDM_STATE mdm_state;
    int peer;               /* 0..3 for internal loopback, -1 if none */
    t_bool caller;
    uint8 sreg[MSER_SREG_COUNT];
    t_bool echo;            /* ATE */
    t_bool quiet;           /* ATQ */
    t_bool verbose;         /* ATV */
    uint8 xlevel;           /* ATX */
    uint8 dcd_mode;         /* AT&C */
    uint8 dtr_mode;         /* AT&D */
    uint8 fclass;           /* AT+FCLASS */
    char cmd_buf[MSER_AT_BUF_SZ];
    uint32 cmd_len;
    char last_cmd[MSER_AT_BUF_SZ];
    uint32 plus_cnt;
    uint32 tx_bytes;
    uint32 rx_bytes;
    uint8 mdm_rx[MSER_MODEM_RX_SZ];
    uint32 mdm_rx_head;
    uint32 mdm_rx_count;
    uint8 prev_mcr;
    t_bool ring_state;
    } MSER_PORT;

static MSER_PORT mser_ports[MSER_NUM_PORTS];
static uint8 mser_cfg[256];
static uint32 mser_bar0_def = 0x8400u;
static uint32 mser_bar1_def = 0x8420u;
static uint8 mser_int_line = 0u;
static uint32 mser_pci_bus = 0u;
static uint32 mser_pci_dev = 1u;
static void (*mser_irq_cb)(t_bool asserted) = NULL;
static t_bool (*mser_slot_valid_cb)(uint32 bus, uint32 dev) = NULL;
static void (*mser_slot_changed_cb)(uint32 bus, uint32 dev) = NULL;
static t_bool mser_irq_asserted = FALSE;

static TMLN mser_ldsc[MSER_NUM_PORTS] = { { 0 } };
static TMXR mser_desc = { MSER_NUM_PORTS, 0, 0, mser_ldsc };
static t_bool mser_sleeping = FALSE;
static uint32 mser_last_active_ms = 0u;

static DEBTAB mser_deb[] = {
    { "IO",   MSER_DBG_IO,   "16550A register reads and writes" },
    { "IRQ",  MSER_DBG_IRQ,  "Shared PCI INTA# and GIS transitions" },
    { "AT",   MSER_DBG_AT,   "USR56K AT commands and responses" },
    { "DATA", MSER_DBG_DATA, "Online modem loopback/TMXR data" },
    { NULL, 0 }
    };

static t_stat mser_reset (DEVICE *dptr);
static t_stat mser_attach (UNIT *uptr, CONST char *cptr);
static t_stat mser_detach (UNIT *uptr);
static t_stat mser_svc (UNIT *uptr);
static t_stat mser_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat mser_set_mode (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat mser_set_slot (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat mser_show_slot (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static const char *mser_description (DEVICE *dptr);

static UNIT mser_unit[MSER_NUM_PORTS] = {
    { UDATA (&mser_svc, UNIT_IDLE | UNIT_ATTABLE, 0), 10000 },
    { UDATA (NULL, UNIT_IDLE, 0) },
    { UDATA (NULL, UNIT_IDLE, 0) },
    { UDATA (NULL, UNIT_IDLE, 0) }
    };

static MTAB mser_mod[] = {
    { MTAB_XTD|MTAB_VUN, 1, NULL, "MODEM",  &mser_set_mode, NULL, NULL, "Attach clean-room USR56K modem (default)" },
    { MTAB_XTD|MTAB_VUN, 0, NULL, "DIRECT", &mser_set_mode, NULL, NULL, "Direct TMXR serial passthrough" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR|MTAB_NC, 0, "SLOT", "SLOT=<hose>:<dev>", &mser_set_slot, &mser_show_slot, NULL, "Set PCI slot <hose>:<dev>" },
    { MTAB_XTD|MTAB_VDV, 0, "STATE", NULL, NULL, &mser_show_state, NULL, "Show OX16PCI954 and USR56K port state" },
    { 0 }
    };

DEVICE mser_dev = {
    "MSER", mser_unit, NULL, mser_mod,
    MSER_NUM_PORTS, 16, 8, 1, 16, 8,
    NULL, NULL, &mser_reset,
    NULL, &mser_attach, &mser_detach,
    NULL, DEV_DISABLE | DEV_DEBUG,
    0, mser_deb, NULL, NULL, NULL, NULL, NULL, &mser_description
    };

static const char *mser_description (DEVICE *dptr)
{
(void) dptr;
return "OX16PCI954 4-port 16550A PCI serial card (1415:9501) with USR56K virtual modems";
}

void alpha_mser_set_irq_cb (void (*cb)(t_bool asserted))
{
mser_irq_cb = cb;
}

void alpha_mser_set_slot_default (uint32 bus, uint32 dev)
{
mser_pci_bus = bus;
mser_pci_dev = dev;
}

void alpha_mser_get_slot (uint32 *bus_out, uint32 *dev_out)
{
if (bus_out) *bus_out = mser_pci_bus;
if (dev_out) *dev_out = mser_pci_dev;
}

void alpha_mser_set_slot_validator (t_bool (*cb)(uint32 bus, uint32 dev))
{
mser_slot_valid_cb = cb;
}

void alpha_mser_set_slot_changed_cb (void (*cb)(uint32 bus, uint32 dev))
{
mser_slot_changed_cb = cb;
}

t_bool alpha_mser_is_enabled (void)
{
return (mser_dev.flags & DEV_DIS) == 0;
}

static uint32 mser_bar0 (void)
{
return ((uint32) mser_cfg[0x10] | ((uint32) mser_cfg[0x11] << 8) |
        ((uint32) mser_cfg[0x12] << 16) | ((uint32) mser_cfg[0x13] << 24)) & 0xFFFFFFE0u;
}

static uint32 mser_bar1 (void)
{
return ((uint32) mser_cfg[0x14] | ((uint32) mser_cfg[0x15] << 8) |
        ((uint32) mser_cfg[0x16] << 16) | ((uint32) mser_cfg[0x17] << 24)) & 0xFFFFFFE0u;
}

static void mser_modem_defaults (MSER_PORT *pt)
{
memset (pt->sreg, 0, sizeof (pt->sreg));
pt->sreg[0] = 0u;   /* Auto-answer disabled by default */
pt->sreg[2] = 43u;  /* Escape char '+' */
pt->sreg[3] = 13u;  /* CR */
pt->sreg[4] = 10u;  /* LF */
pt->sreg[5] = 8u;   /* BS */
pt->sreg[7] = 60u;  /* Carrier wait */
pt->sreg[12] = 50u; /* Guard time */
pt->echo = TRUE;
pt->quiet = FALSE;
pt->verbose = TRUE;
pt->xlevel = 4u;
pt->dcd_mode = 1u;
pt->dtr_mode = 2u;
pt->fclass = 0u;
pt->cmd_len = 0u;
pt->plus_cnt = 0u;
}

static void mser_update_msr (uint32 idx, uint8 new_status)
{
MSER_PORT *pt = &mser_ports[idx];
uint8 old_hi = pt->msr & 0xF0u;
uint8 new_hi = new_status & 0xF0u;
uint8 diff = old_hi ^ new_hi;
if (diff & MSR_CTS) pt->msr |= MSR_DCTS;
if (diff & MSR_DSR) pt->msr |= MSR_DDSR;
if ((old_hi & MSR_RI) && !(new_hi & MSR_RI)) pt->msr |= MSR_TERI;
if (diff & MSR_DCD) pt->msr |= MSR_DDCD;
pt->msr = (uint8) ((pt->msr & 0x0Fu) | new_hi);
}

static uint8 mser_compute_iir (const MSER_PORT *pt)
{
uint8 fifo_bits = (pt->fcr & 0x01u) ? IIR_FIFO_EN : 0u;
if ((pt->ier & IER_ELSI) && (pt->lsr & 0x1Eu))
    return (uint8) (fifo_bits | IIR_RLS);
if ((pt->ier & IER_ERBFI) && pt->rx_count > 0u)
    return (uint8) (fifo_bits | IIR_RDA);
if ((pt->ier & IER_ETBEI) && pt->thre_ip)
    return (uint8) (fifo_bits | IIR_THRE);
if ((pt->ier & IER_EDSSI) && (pt->msr & 0x0Fu))
    return (uint8) (fifo_bits | IIR_MS);
return (uint8) (fifo_bits | IIR_NO_INT);
}

uint8 alpha_mser_gis (void)
{
uint8 gis = 0u;
uint32 i;
for (i = 0; i < MSER_NUM_PORTS; i++) {
    /* [NS16550A] MCR.OUT2 (bit 3) gates the UART interrupt output onto GIS/INTA# */
    if ((mser_ports[i].mcr & MCR_OUT2) &&
        (mser_compute_iir (&mser_ports[i]) & IIR_NO_INT) == 0u)
        gis |= (uint8) (1u << i);
    }
return gis;
}

static void mser_eval_irq (void)
{
uint8 gis = alpha_mser_gis ();
t_bool want = alpha_mser_is_enabled () && (gis != 0u);
if (want != mser_irq_asserted) {
    mser_irq_asserted = want;
    sim_debug (MSER_DBG_IRQ, &mser_dev, "INTA#=%u GIS=0x%02X\n", want ? 1u : 0u, gis);
    if (mser_irq_cb)
        mser_irq_cb (want);
    }
}

static void mser_rx_push (uint32 idx, uint8 b)
{
MSER_PORT *pt = &mser_ports[idx];
if (pt->rx_count < MSER_FIFO_SIZE) {
    uint32 tail = (pt->rx_head + pt->rx_count) % MSER_FIFO_SIZE;
    pt->rx_fifo[tail] = b;
    pt->rx_count++;
    pt->lsr |= LSR_DR;
    }
else if (pt->mdm_rx_count < MSER_MODEM_RX_SZ) {
    uint32 tail = (pt->mdm_rx_head + pt->mdm_rx_count) % MSER_MODEM_RX_SZ;
    pt->mdm_rx[tail] = b;
    pt->mdm_rx_count++;
    }
else {
    pt->lsr |= LSR_OE;
    }
}

static void mser_mdm_drain_to_fifo (uint32 idx)
{
MSER_PORT *pt = &mser_ports[idx];
while (pt->rx_count < MSER_FIFO_SIZE && pt->mdm_rx_count > 0u) {
    uint8 b = pt->mdm_rx[pt->mdm_rx_head];
    pt->mdm_rx_head = (pt->mdm_rx_head + 1u) % MSER_MODEM_RX_SZ;
    pt->mdm_rx_count--;
    mser_rx_push (idx, b);
    }
}

static void mser_mdm_send_bytes (uint32 idx, const char *s, size_t n)
{
size_t i;
MSER_PORT *pt = &mser_ports[idx];
for (i = 0; i < n; i++) {
    uint8 b = (uint8) s[i];
    if (pt->rx_count < MSER_FIFO_SIZE && pt->mdm_rx_count == 0u)
        mser_rx_push (idx, b);
    else if (pt->mdm_rx_count < MSER_MODEM_RX_SZ) {
        uint32 tail = (pt->mdm_rx_head + pt->mdm_rx_count) % MSER_MODEM_RX_SZ;
        pt->mdm_rx[tail] = b;
        pt->mdm_rx_count++;
        }
    pt->rx_bytes++;
    }
}

static void mser_mdm_send_str (uint32 idx, const char *s)
{
mser_mdm_send_bytes (idx, s, strlen (s));
}

static void mser_mdm_result (uint32 idx, const char *text, int code)
{
MSER_PORT *pt = &mser_ports[idx];
char buf[96];
if (pt->quiet)
    return;
if (pt->verbose)
    snprintf (buf, sizeof (buf), "\r\n%s\r\n", text);
else
    snprintf (buf, sizeof (buf), "%d\r", code);
sim_debug (MSER_DBG_AT, &mser_dev, "P%u <- %s (%d)\n", idx, text, code);
mser_mdm_send_str (idx, buf);
}

static void mser_mdm_emit_pnp (uint32 idx)
{
/* [PNP-SER10A] External PnP Serial Device Spec 1.0a (7-bit frame) */
static const char body[] = "$USR3070\\0001\\MODEM\\U.S. Robotics 56K FAX EXT";
uint32 sum = 0u;
size_t i;
char frame[128];
for (i = 0; i < sizeof (body) - 1u; i++)
    sum += (uint8) body[i];
snprintf (frame, sizeof (frame), "(%s%02X)", body, sum & 0xFFu);
sim_debug (MSER_DBG_AT, &mser_dev, "P%u PnP ID emitted\n", idx);
mser_mdm_send_str (idx, frame);
}

static uint8 mser_mdm_idle_msr (const MSER_PORT *pt)
{
uint8 msr = MSR_CTS | MSR_DSR;
if (pt->dcd_mode == 0u || pt->mdm_state == MDM_ONLINE || pt->mdm_state == MDM_ONLINE_CMD)
    msr |= MSR_DCD;
if (pt->mdm_state == MDM_RINGING && pt->ring_state)
    msr |= MSR_RI;
return msr;
}

static void mser_mdm_hangup (uint32 idx)
{
MSER_PORT *pt = &mser_ports[idx];
int peer = pt->peer;
pt->peer = -1;
pt->caller = FALSE;
pt->mdm_state = MDM_IDLE;
pt->ring_state = FALSE;
mser_update_msr (idx, mser_mdm_idle_msr (pt));
if (peer >= 0 && (uint32) peer < MSER_NUM_PORTS) {
    MSER_PORT *pp = &mser_ports[peer];
    if (pp->peer == (int) idx) {
        pp->peer = -1;
        pp->caller = FALSE;
        pp->mdm_state = MDM_IDLE;
        pp->ring_state = FALSE;
        mser_update_msr ((uint32) peer, mser_mdm_idle_msr (pp));
        mser_mdm_result ((uint32) peer, "NO CARRIER", 3);
        }
    }
}

static void mser_mdm_answer (uint32 idx)
{
MSER_PORT *pt = &mser_ports[idx];
int peer = pt->peer;
if (peer < 0 || (uint32) peer >= MSER_NUM_PORTS) {
    mser_mdm_result (idx, "NO CARRIER", 3);
    return;
    }
MSER_PORT *pp = &mser_ports[peer];
pt->mdm_state = MDM_ONLINE;
pt->ring_state = FALSE;
pp->mdm_state = MDM_ONLINE;
pp->ring_state = FALSE;
mser_update_msr (idx, mser_mdm_idle_msr (pt));
mser_update_msr ((uint32) peer, mser_mdm_idle_msr (pp));
mser_mdm_result (idx, "CONNECT 57600/ARQ/V90/LAPM/V42BIS", 1);
mser_mdm_result ((uint32) peer, "CONNECT 57600/ARQ/V90/LAPM/V42BIS", 1);
}

static void mser_mdm_handle_info (uint32 idx, char n)
{
switch (n) {
    case '0': mser_mdm_send_str (idx, "\r\n5601\r\n"); break;
    case '1': mser_mdm_send_str (idx, "\r\nA1B2\r\n"); break;
    case '2': break;
    case '3': mser_mdm_send_str (idx, "\r\nU.S. Robotics 56K FAX EXT V5.2.1\r\n"); break;
    case '4': mser_mdm_send_str (idx, "\r\nU.S. Robotics 56K FAX EXT Settings...\r\nB0 E1 L2 M1 Q0 V1 X4 &C1 &D2 &K1 S0=000\r\n"); break;
    case '5': mser_mdm_send_str (idx, "\r\nU.S. Robotics 56K FAX EXT NVRAM Settings...\r\nB0 E1 L2 M1 Q0 V1 X4 &C1 &D2 &K1 S0=000\r\n"); break;
    case '6': {
        MSER_PORT *pt = &mser_ports[idx];
        char buf[128];
        snprintf (buf, sizeof (buf), "\r\nSpeed 56000/115200 LAPM/V42BIS\r\nTX=%u RX=%u\r\n",
                  pt->tx_bytes, pt->rx_bytes);
        mser_mdm_send_str (idx, buf);
        break;
        }
    case '7':
        mser_mdm_send_str (idx,
            "\r\nProduct type: US/Canada External\r\n"
            "Options: V32bis,V.FC,V.34+,x2,V.90,V.92\r\n"
            "Fax Options: Class 1/Class 2.0\r\n"
            "DTE Speed: 115200\r\n");
        break;
    default:
        mser_mdm_result (idx, "ERROR", 4);
        return;
    }
mser_mdm_result (idx, "OK", 0);
}

static void mser_mdm_exec_at (uint32 idx, const char *raw)
{
MSER_PORT *pt = &mser_ports[idx];
char up[MSER_AT_BUF_SZ];
size_t len = strlen (raw), i = 0;
t_bool send_ok = TRUE;
sim_debug (MSER_DBG_AT, &mser_dev, "P%u -> %s\n", idx, raw);
if (len >= MSER_AT_BUF_SZ) len = MSER_AT_BUF_SZ - 1u;
for (i = 0; i < len; i++)
    up[i] = (char) toupper ((unsigned char) raw[i]);
up[len] = '\0';

if (strcmp (up, "A/") == 0) {
    if (pt->last_cmd[0])
        mser_mdm_exec_at (idx, pt->last_cmd);
    else
        mser_mdm_result (idx, "OK", 0);
    return;
    }
strncpy (pt->last_cmd, raw, MSER_AT_BUF_SZ - 1u);
pt->last_cmd[MSER_AT_BUF_SZ - 1u] = '\0';

if (strncmp (up, "AT", 2) != 0)
    return;
i = 2u;
if (up[i] == '\0') {
    mser_mdm_result (idx, "OK", 0);
    return;
    }

while (up[i] != '\0') {
    char c = up[i++];
    if (c == ' ' || c == '\t') continue;
    if (c == 'Z') {
        while (isdigit ((unsigned char) up[i])) i++;
        mser_mdm_hangup (idx);
        mser_modem_defaults (pt);
        }
    else if (c == 'E') { pt->echo = (up[i] != '0'); if (isdigit ((unsigned char) up[i])) i++; }
    else if (c == 'Q') { pt->quiet = (up[i] == '1'); if (isdigit ((unsigned char) up[i])) i++; }
    else if (c == 'V') { pt->verbose = (up[i] != '0'); if (isdigit ((unsigned char) up[i])) i++; }
    else if (c == 'X') {
        if (isdigit ((unsigned char) up[i])) pt->xlevel = (uint8) (up[i++] - '0');
        }
    else if (c == 'H') {
        while (isdigit ((unsigned char) up[i])) i++;
        mser_mdm_hangup (idx);
        }
    else if (c == 'O') {
        while (isdigit ((unsigned char) up[i])) i++;
        if (pt->peer >= 0) {
            pt->mdm_state = MDM_ONLINE;
            mser_mdm_result (idx, "CONNECT 57600", 1);
            send_ok = FALSE;
            }
        else {
            mser_mdm_result (idx, "NO CARRIER", 3);
            send_ok = FALSE;
            }
        break;
        }
    else if (c == 'A') {
        if (pt->mdm_state == MDM_RINGING) {
            mser_mdm_answer (idx);
            send_ok = FALSE;
            }
        else {
            mser_mdm_result (idx, "NO CARRIER", 3);
            send_ok = FALSE;
            }
        break;
        }
    else if (c == 'I') {
        char n = isdigit ((unsigned char) up[i]) ? up[i++] : '0';
        mser_mdm_handle_info (idx, n);
        send_ok = FALSE;
        break;
        }
    else if (c == 'D') {
        const char *dial = &up[i];
        int target = -1;
        while (*dial == ' ') dial++;
        if (*dial == 'T' || *dial == 'P') dial++;
        while (*dial == ' ' || *dial == '-') dial++;
        if (strncmp (dial, "LOOP", 4) == 0 && dial[4] >= '0' && dial[4] <= '3')
            target = dial[4] - '0';
        else if (strncmp (dial, "555", 3) == 0 && dial[3] >= '0' && dial[3] <= '3')
            target = dial[3] - '0';
        if (target >= 0 && (uint32) target != idx && mser_ports[target].mdm_state == MDM_IDLE) {
            MSER_PORT *tp = &mser_ports[target];
            pt->peer = target;
            pt->caller = TRUE;
            pt->mdm_state = MDM_RINGING;
            tp->peer = (int) idx;
            tp->caller = FALSE;
            tp->mdm_state = MDM_RINGING;
            tp->ring_state = TRUE;
            mser_update_msr ((uint32) target, mser_mdm_idle_msr (tp));
            mser_mdm_result ((uint32) target, "RING", 2);
            if (tp->sreg[0] > 0u)
                mser_mdm_answer ((uint32) target);
            send_ok = FALSE;
            }
        else {
            mser_mdm_result (idx, "NO CARRIER", 3);
            send_ok = FALSE;
            }
        break;
        }
    else if (c == 'S') {
        uint32 reg = 0u;
        while (isdigit ((unsigned char) up[i])) {
            reg = reg * 10u + (uint32) (up[i++] - '0');
            }
        if (up[i] == '=') {
            uint32 v = 0u;
            i++;
            while (isdigit ((unsigned char) up[i]))
                v = v * 10u + (uint32) (up[i++] - '0');
            if (reg < MSER_SREG_COUNT)
                pt->sreg[reg] = (uint8) (v & 0xFFu);
            }
        else if (up[i] == '?') {
            char buf[24];
            i++;
            snprintf (buf, sizeof (buf), "\r\n%03u\r\n",
                      (reg < MSER_SREG_COUNT) ? pt->sreg[reg] : 0u);
            mser_mdm_send_str (idx, buf);
            }
        }
    else if (c == '&') {
        char sub = up[i] ? up[i++] : '\0';
        uint8 arg = 0u;
        if (isdigit ((unsigned char) up[i])) arg = (uint8) (up[i++] - '0');
        if (sub == 'F') {
            mser_modem_defaults (pt);
            }
        else if (sub == 'C') {
            pt->dcd_mode = (arg != 0u) ? 1u : 0u;
            mser_update_msr (idx, mser_mdm_idle_msr (pt));
            }
        else if (sub == 'D') {
            pt->dtr_mode = arg;
            }
        else if (sub == 'V') {
            mser_mdm_send_str (idx, "\r\nACTIVE PROFILE:\r\nE1 Q0 V1 X4 &C1 &D2 &K1 S0=000 S2=043\r\n");
            }
        /* Accept &K, &H, &I, &R, &B, &M, &W cleanly */
        }
    else if (c == '\\' || c == '%') {
        if (up[i]) i++;
        while (isdigit ((unsigned char) up[i])) i++;
        }
    else if (c == '+') {
        const char *ext = &up[i];
        if (strncmp (ext, "FCLASS=?", 8) == 0) {
            mser_mdm_send_str (idx, "\r\n0,1,2.0\r\n");
            i += 8u;
            }
        else if (strncmp (ext, "FCLASS?", 7) == 0) {
            char buf[16];
            snprintf (buf, sizeof (buf), "\r\n%u\r\n", pt->fclass);
            mser_mdm_send_str (idx, buf);
            i += 7u;
            }
        else if (strncmp (ext, "FCLASS=", 7) == 0) {
            i += 7u;
            pt->fclass = (uint8) (up[i] - '0');
            while (isdigit ((unsigned char) up[i]) || up[i] == '.') i++;
            }
        else if (strncmp (ext, "GCI=?", 5) == 0) {
            mser_mdm_send_str (idx, "\r\n(B5)\r\n");
            i += 5u;
            }
        else if (strncmp (ext, "GCI?", 4) == 0) {
            mser_mdm_send_str (idx, "\r\n+GCI: B5\r\n");
            i += 4u;
            }
        else if (strncmp (ext, "MS=?", 4) == 0) {
            mser_mdm_send_str (idx, "\r\n+MS: (V92,V90,V34,V32B),(0,1),(300-56000),(300-56000)\r\n");
            i += 4u;
            }
        else if (strncmp (ext, "MS?", 3) == 0) {
            mser_mdm_send_str (idx, "\r\n+MS: V90,1,300,56000,300,56000\r\n");
            i += 3u;
            }
        else {
            while (up[i] && up[i] != ';' && up[i] != ' ') i++;
            }
        }
    else if (c == 'M' || c == 'L' || c == 'B' || c == 'N' || c == 'W') {
        while (isdigit ((unsigned char) up[i])) i++;
        }
    else {
        mser_mdm_result (idx, "ERROR", 4);
        send_ok = FALSE;
        break;
        }
    }

if (send_ok)
    mser_mdm_result (idx, "OK", 0);
}

static void mser_tx_byte (uint32 idx, uint8 b)
{
MSER_PORT *pt = &mser_ports[idx];
pt->tx_bytes++;

if (pt->mcr & MCR_LOOP) {
    mser_rx_push (idx, b);
    return;
    }

if (!pt->modem_mode) {
    if (mser_desc.master != 0)
        tmxr_putc_ln (&mser_ldsc[idx], b);
    return;
    }

if (pt->mdm_state == MDM_ONLINE) {
    if (b == pt->sreg[2]) {
        pt->plus_cnt++;
        if (pt->plus_cnt >= 3u) {
            pt->plus_cnt = 0u;
            pt->mdm_state = MDM_ONLINE_CMD;
            mser_mdm_result (idx, "OK", 0);
            return;
            }
        }
    else {
        pt->plus_cnt = 0u;
        }
    if (pt->peer >= 0 && (uint32) pt->peer < MSER_NUM_PORTS) {
        char ch = (char) b;
        sim_debug (MSER_DBG_DATA, &mser_dev, "P%u->P%d 0x%02X\n", idx, pt->peer, b);
        mser_mdm_send_bytes ((uint32) pt->peer, &ch, 1u);
        }
    return;
    }

if (pt->echo) {
    char ch = (char) b;
    mser_mdm_send_bytes (idx, &ch, 1u);
    }

if (b == '\r' || b == '\n') {
    if (pt->cmd_len > 0u) {
        pt->cmd_buf[pt->cmd_len] = '\0';
        mser_mdm_exec_at (idx, pt->cmd_buf);
        pt->cmd_len = 0u;
        }
    }
else if (b == 0x08u || b == 0x7Fu) {
    if (pt->cmd_len > 0u)
        pt->cmd_len--;
    }
else if (pt->cmd_len + 1u < MSER_AT_BUF_SZ) {
    pt->cmd_buf[pt->cmd_len++] = (char) b;
    }
}

uint8 alpha_mser_port_rd (uint32 idx, uint32 reg)
{
MSER_PORT *pt;
uint8 v = 0u;
if (idx >= MSER_NUM_PORTS)
    return 0xFFu;
pt = &mser_ports[idx];
reg &= 7u;

switch (reg) {
    case 0u:
        if (pt->lcr & 0x80u) {
            v = pt->dll;
            }
        else {
            mser_mdm_drain_to_fifo (idx);
            if (pt->rx_count > 0u) {
                v = pt->rx_fifo[pt->rx_head];
                pt->rx_head = (pt->rx_head + 1u) % MSER_FIFO_SIZE;
                pt->rx_count--;
                mser_mdm_drain_to_fifo (idx);
                }
            if (pt->rx_count == 0u)
                pt->lsr &= (uint8) ~LSR_DR;
            }
        break;
    case 1u:
        v = (pt->lcr & 0x80u) ? pt->dlm : pt->ier;
        break;
    case 2u:
        v = mser_compute_iir (pt);
        if ((v & 0x0Fu) == IIR_THRE)
            pt->thre_ip = FALSE;
        break;
    case 3u: v = pt->lcr; break;
    case 4u: v = pt->mcr; break;
    case 5u:
        mser_mdm_drain_to_fifo (idx);
        v = (uint8) (pt->lsr | LSR_THRE | LSR_TEMT | (pt->rx_count > 0u ? LSR_DR : 0u));
        pt->lsr &= (uint8) ~0x1Eu;
        break;
    case 6u:
        v = pt->msr;
        pt->msr &= 0xF0u;
        break;
    case 7u: v = pt->scr; break;
    }

sim_debug (MSER_DBG_IO, &mser_dev, "RD P%u[%u] -> 0x%02X\n", idx, reg, v);
mser_eval_irq ();
return v;
}

void alpha_mser_port_wr (uint32 idx, uint32 reg, uint8 val)
{
MSER_PORT *pt;
if (idx >= MSER_NUM_PORTS)
    return;
pt = &mser_ports[idx];
reg &= 7u;
sim_debug (MSER_DBG_IO, &mser_dev, "WR P%u[%u] <- 0x%02X\n", idx, reg, val);

switch (reg) {
    case 0u:
        if (pt->lcr & 0x80u) {
            pt->dll = val;
            }
        else {
            mser_tx_byte (idx, val);
            pt->thre_ip = TRUE;
            if (alpha_periph_sleep_enabled () && mser_desc.master != 0) {
                mser_last_active_ms = sim_os_msec ();
                if (mser_sleeping) {
                    mser_sleeping = FALSE;
                    ALPHA_SLEEP_TRACE ("MSER idle -> active (%uus)", ALPHA_SLEEP_MSER_ACTIVE_US);
                    sim_cancel (&mser_unit[0]);
                    sim_activate_after (&mser_unit[0], ALPHA_SLEEP_MSER_ACTIVE_US);
                    }
                }
            }
        break;
    case 1u:
        if (pt->lcr & 0x80u) {
            pt->dlm = val;
            }
        else {
            uint8 old = pt->ier;
            pt->ier = (uint8) (val & 0x0Fu);
            if ((pt->ier & IER_ETBEI) && !(old & IER_ETBEI))
                pt->thre_ip = TRUE;
            }
        break;
    case 2u:
        pt->fcr = val;
        if (val & 0x02u) {
            pt->rx_head = 0u;
            pt->rx_count = 0u;
            pt->lsr &= (uint8) ~LSR_DR;
            }
        if (val & 0x04u)
            pt->tx_count = 0u;
        break;
    case 3u: pt->lcr = val; break;
    case 4u: {
        uint8 prev = pt->prev_mcr;
        pt->mcr = (uint8) (val & 0x1Fu);
        pt->prev_mcr = pt->mcr;
        if (pt->mcr & MCR_LOOP) {
            uint8 lmsr = 0u;
            if (pt->mcr & MCR_RTS)  lmsr |= MSR_CTS;
            if (pt->mcr & MCR_DTR)  lmsr |= MSR_DSR;
            if (pt->mcr & MCR_OUT1) lmsr |= MSR_RI;
            if (pt->mcr & MCR_OUT2) lmsr |= MSR_DCD;
            mser_update_msr (idx, lmsr);
            }
        else {
            mser_update_msr (idx, mser_mdm_idle_msr (pt));
            /* [PNP-SER10A] §4.2: Require DTR already asserted (prev DTR=1, RTS=0)
               before RTS 0->1 pulse so normal Unix open() raising DTR+RTS together
               never injects spurious PnP bytes or triggers TTY echo loops. */
            if (pt->modem_mode && pt->mdm_state == MDM_IDLE &&
                (prev & MCR_DTR) && !(prev & MCR_RTS) &&
                (pt->mcr & MCR_DTR) && (pt->mcr & MCR_RTS))
                mser_mdm_emit_pnp (idx);
            }
        break;
        }
    case 5u: break;
    case 6u: break;
    case 7u: pt->scr = val; break;
    }

mser_eval_irq ();
}

void alpha_mser_init_pci (uint32 bar0_default, uint32 bar1_default, uint8 int_line)
{
mser_bar0_def = bar0_default & 0xFFFFFFE0u;
mser_bar1_def = bar1_default & 0xFFFFFFE0u;
mser_int_line = int_line;
memset (mser_cfg, 0, sizeof (mser_cfg));
mser_cfg[0x00] = (uint8) (MSER_PCI_VID & 0xFFu);
mser_cfg[0x01] = (uint8) (MSER_PCI_VID >> 8);
mser_cfg[0x02] = (uint8) (MSER_PCI_DID & 0xFFu);
mser_cfg[0x03] = (uint8) (MSER_PCI_DID >> 8);
mser_cfg[0x04] = 0x01u; /* I/O Space enable */
mser_cfg[0x08] = MSER_PCI_REV;
mser_cfg[0x09] = MSER_PCI_PROGIF;
mser_cfg[0x0A] = MSER_PCI_SUBCLASS;
mser_cfg[0x0B] = MSER_PCI_CLASS;
mser_cfg[0x10] = (uint8) ((mser_bar0_def | 1u) & 0xFFu);
mser_cfg[0x11] = (uint8) (mser_bar0_def >> 8);
mser_cfg[0x12] = (uint8) (mser_bar0_def >> 16);
mser_cfg[0x13] = (uint8) (mser_bar0_def >> 24);
mser_cfg[0x14] = (uint8) ((mser_bar1_def | 1u) & 0xFFu);
mser_cfg[0x15] = (uint8) (mser_bar1_def >> 8);
mser_cfg[0x16] = (uint8) (mser_bar1_def >> 16);
mser_cfg[0x17] = (uint8) (mser_bar1_def >> 24);
mser_cfg[0x2C] = (uint8) (MSER_PCI_SUBVID & 0xFFu);
mser_cfg[0x2D] = (uint8) (MSER_PCI_SUBVID >> 8);
mser_cfg[0x2E] = (uint8) (MSER_PCI_SUBDID & 0xFFu);
mser_cfg[0x2F] = (uint8) (MSER_PCI_SUBDID >> 8);
mser_cfg[0x3C] = int_line;
mser_cfg[0x3D] = 0x01u; /* INTA# */
}

uint32 alpha_mser_cfg_rd (uint32 reg, uint32 lnt)
{
uint32 r = reg & 0xFFu;
uint32 v;
if (!alpha_mser_is_enabled ())
    return 0xFFFFFFFFu;
v = mser_cfg[r];
if (lnt >= L_WORD) v |= ((uint32) mser_cfg[(r + 1u) & 0xFFu]) << 8;
if (lnt >= L_LONG) {
    v |= ((uint32) mser_cfg[(r + 2u) & 0xFFu]) << 16;
    v |= ((uint32) mser_cfg[(r + 3u) & 0xFFu]) << 24;
    }
return v;
}

void alpha_mser_cfg_wr (uint32 reg, uint32 val, uint32 lnt)
{
uint32 r = reg & 0xFFu;
if (!alpha_mser_is_enabled ())
    return;
if (r == 0x10u && lnt == L_LONG) {
    uint32 b = (val & 0xFFFFFFE0u) | 1u;
    mser_cfg[0x10] = (uint8) b; mser_cfg[0x11] = (uint8) (b >> 8);
    mser_cfg[0x12] = (uint8) (b >> 16); mser_cfg[0x13] = (uint8) (b >> 24);
    }
else if (r == 0x14u && lnt == L_LONG) {
    uint32 b = (val & 0xFFFFFFE0u) | 1u;
    mser_cfg[0x14] = (uint8) b; mser_cfg[0x15] = (uint8) (b >> 8);
    mser_cfg[0x16] = (uint8) (b >> 16); mser_cfg[0x17] = (uint8) (b >> 24);
    }
else if (r == 0x04u) {
    mser_cfg[0x04] = (uint8) (val & 0x05u);
    }
else if (r == 0x3Cu) {
    mser_cfg[0x3C] = (uint8) (val & 0xFFu);
    }
else if (r >= 0x18u && r <= 0x27u) {
    /* Unused BARs stay 0 */
    }
else if (r >= 0x30u && r <= 0x33u) {
    /* No expansion ROM */
    }
}

t_bool alpha_mser_io_match (uint32 port)
{
uint32 p = port & 0xFFFFu;
if (!alpha_mser_is_enabled () || !(mser_cfg[0x04] & 0x01u))
    return FALSE;
return (p >= mser_bar0 () && p < mser_bar0 () + 32u) ||
       (p >= mser_bar1 () && p < mser_bar1 () + 32u);
}

uint32 alpha_mser_io_rd (uint32 port, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
uint32 b0 = mser_bar0 (), b1 = mser_bar1 ();
(void) lnt;
if (!alpha_mser_is_enabled () || !(mser_cfg[0x04] & 0x01u))
    return 0u;
if (p >= b0 && p < b0 + 32u) {
    uint32 off = p - b0;
    *hit = TRUE;
    return alpha_mser_port_rd (off >> 3, off & 7u);
    }
if (p >= b1 && p < b1 + 32u) {
    uint32 off = p - b1;
    *hit = TRUE;
    if (off == 0u)
        return alpha_mser_gis ();
    return 0u;
    }
return 0u;
}

void alpha_mser_io_wr (uint32 port, uint32 val, uint32 lnt, t_bool *hit)
{
uint32 p = port & 0xFFFFu;
uint32 b0 = mser_bar0 (), b1 = mser_bar1 ();
(void) lnt;
if (!alpha_mser_is_enabled () || !(mser_cfg[0x04] & 0x01u))
    return;
if (p >= b0 && p < b0 + 32u) {
    uint32 off = p - b0;
    *hit = TRUE;
    alpha_mser_port_wr (off >> 3, off & 7u, (uint8) (val & 0xFFu));
    return;
    }
if (p >= b1 && p < b1 + 32u) {
    *hit = TRUE;
    return;
    }
}

static t_stat mser_svc (UNIT *uptr)
{
int32 ln, c;
t_bool any_conn = FALSE;
t_bool any_data = FALSE;
uint32 now;
(void) uptr;
if (mser_desc.master == 0)
    return SCPE_OK;
ln = tmxr_poll_conn (&mser_desc);
if (ln >= 0 && (uint32) ln < MSER_NUM_PORTS) {
    mser_ldsc[ln].rcve = 1;
    any_conn = TRUE;
    any_data = TRUE;
    }
tmxr_poll_rx (&mser_desc);
for (ln = 0; ln < (int32) MSER_NUM_PORTS; ln++) {
    if (mser_ldsc[ln].conn != 0)
        any_conn = TRUE;
    if (mser_ports[ln].rx_count > 0u || mser_ports[ln].tx_count > 0u ||
        mser_ports[ln].mdm_rx_count > 0u)
        any_data = TRUE;
    while ((c = tmxr_getc_ln (&mser_ldsc[ln])) != 0) {
        if (c & SCPE_BREAK) continue;
        any_data = TRUE;
        if (!mser_ports[ln].modem_mode)
            mser_rx_push ((uint32) ln, (uint8) (c & 0xFF));
        }
    }
mser_eval_irq ();
if (alpha_periph_sleep_enabled ()) {
    t_bool active;
    now = sim_os_msec ();
    if (any_conn || any_data)
        mser_last_active_ms = now;
    active = any_conn || any_data || ((uint32) (now - mser_last_active_ms) < ALPHA_SLEEP_SER_ACTIVE_MS);
    if (active) {
        if (mser_sleeping) {
            mser_sleeping = FALSE;
            ALPHA_SLEEP_TRACE ("MSER idle -> active (%uus)", ALPHA_SLEEP_MSER_ACTIVE_US);
            }
        sim_activate_after (&mser_unit[0], ALPHA_SLEEP_MSER_ACTIVE_US);
        }
    else {
        if (!mser_sleeping) {
            mser_sleeping = TRUE;
            ALPHA_SLEEP_TRACE ("MSER active -> idle (%uus)", ALPHA_SLEEP_MSER_IDLE_US);
            }
        sim_activate_after (&mser_unit[0], ALPHA_SLEEP_MSER_IDLE_US);
        }
    }
else {
    sim_activate_after (&mser_unit[0], 10000);
    }
return SCPE_OK;
}

static t_stat mser_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
(void) uptr;
r = tmxr_attach (&mser_desc, &mser_unit[0], cptr);
if (r == SCPE_OK) {
    if (alpha_periph_sleep_enabled ()) {
        mser_sleeping = TRUE;
        mser_last_active_ms = sim_os_msec () - ALPHA_SLEEP_SER_ACTIVE_MS - 1u;
        ALPHA_SLEEP_TRACE ("MSER attach -> idle (%uus)", ALPHA_SLEEP_MSER_IDLE_US);
        sim_activate_after (&mser_unit[0], ALPHA_SLEEP_MSER_IDLE_US);
        }
    else {
        mser_sleeping = FALSE;
        sim_activate_after (&mser_unit[0], 10000);
        }
    }
return r;
}

static t_stat mser_detach (UNIT *uptr)
{
(void) uptr;
sim_cancel (&mser_unit[0]);
return tmxr_detach (&mser_desc, &mser_unit[0]);
}

static t_stat mser_set_mode (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
uint32 idx = (uint32) (uptr - mser_unit);
(void) cptr; (void) desc;
if (idx >= MSER_NUM_PORTS)
    return SCPE_ARG;
mser_ports[idx].modem_mode = (val != 0);
return SCPE_OK;
}

static t_stat mser_set_slot (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
unsigned int bus = 0u, dev = 0u;
(void) uptr; (void) val; (void) desc;
if (!cptr || sscanf (cptr, "%u:%u", &bus, &dev) != 2)
    return SCPE_ARG;
if (bus > 1u || dev == 0u || dev >= 32u)
    return SCPE_ARG;
if (mser_slot_valid_cb != NULL && !mser_slot_valid_cb ((uint32) bus, (uint32) dev))
    return SCPE_ARG;
mser_pci_bus = (uint32) bus;
mser_pci_dev = (uint32) dev;
if (mser_slot_changed_cb != NULL)
    mser_slot_changed_cb (mser_pci_bus, mser_pci_dev);
return SCPE_OK;
}

static t_stat mser_show_slot (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "slot=%u:%u (BAR0=0x%04X BAR1=0x%04X IRQ=%u)",
         mser_pci_bus, mser_pci_dev, mser_bar0 (), mser_bar1 (), mser_cfg[0x3C]);
return SCPE_OK;
}

static t_stat mser_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
uint32 i;
(void) uptr; (void) val; (void) desc;
fprintf (st, "OX16PCI954 (1415:9501) slot=%u:%u BAR0=0x%04X BAR1=0x%04X IRQ=%u GIS=0x%02X\n",
         mser_pci_bus, mser_pci_dev, mser_bar0 (), mser_bar1 (), mser_cfg[0x3C], alpha_mser_gis ());
for (i = 0; i < MSER_NUM_PORTS; i++) {
    const MSER_PORT *pt = &mser_ports[i];
    fprintf (st, "  MSER%u: mode=%s state=%d peer=%d DTR=%u RTS=%u CTS=%u DCD=%u tx=%u rx=%u\n",
             i, pt->modem_mode ? "USR56K" : "DIRECT", (int) pt->mdm_state, pt->peer,
             (pt->mcr & MCR_DTR) ? 1u : 0u, (pt->mcr & MCR_RTS) ? 1u : 0u,
             (pt->msr & MSR_CTS) ? 1u : 0u, (pt->msr & MSR_DCD) ? 1u : 0u,
             pt->tx_bytes, pt->rx_bytes);
    }
return SCPE_OK;
}

static t_stat mser_reset (DEVICE *dptr)
{
uint32 i;
(void) dptr;
sim_cancel (&mser_unit[0]);
for (i = 0; i < MSER_NUM_PORTS; i++) {
    MSER_PORT *pt = &mser_ports[i];
    t_bool keep_mode = (i < MSER_NUM_PORTS && pt->tx_bytes + pt->rx_bytes > 0) ? pt->modem_mode : TRUE;
    memset (pt, 0, sizeof (*pt));
    pt->modem_mode = keep_mode;
    pt->peer = -1;
    pt->lsr = LSR_THRE | LSR_TEMT;
    pt->msr = MSR_CTS | MSR_DSR;
    pt->dll = 1u; /* 115200 bps default divisor */
    mser_modem_defaults (pt);
    }
alpha_mser_init_pci (mser_bar0_def, mser_bar1_def, mser_int_line);
mser_irq_asserted = FALSE;
mser_eval_irq ();
if (mser_desc.master != 0) {
    if (alpha_periph_sleep_enabled ()) {
        mser_sleeping = TRUE;
        mser_last_active_ms = sim_os_msec () - ALPHA_SLEEP_SER_ACTIVE_MS - 1u;
        sim_activate_after (&mser_unit[0], ALPHA_SLEEP_MSER_IDLE_US);
        }
    else {
        mser_sleeping = FALSE;
        sim_activate_after (&mser_unit[0], 10000);
        }
    }
return SCPE_OK;
}
