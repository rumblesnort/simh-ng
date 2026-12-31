/* alpha_digi.c: Clean-room HLE DigiBoard PC/Xe, C/X & EPC/X FEP5 Multiport Serial
   Backed by SIMH TMXR (8 TCP/serial lines by default) for Windows NT 4.0 Alpha
   NTEPC.SYS / DIGIFEP5.SYS and compatible FEP5 drivers.

   References:
   - DigiBoard PC/Xe, PC/Xem, C/X, and EPC/X Host Interface & FEP5 Programmers
     Reference (public hardware interface: 4-port ISA I/O control window,
     paged dual-port RAM window, "GD"/"OS" BIOS/FEPOS handshake signatures,
     command queue, event queue, and per-port channel descriptors).
   - No proprietary DigiBoard BIOS/FEPOS firmware code is included.

   Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_digi.h"
#include "alpha_sys_defs.h"
#include "sim_tmxr.h"

/* Defaults matching typical DigiBoard ISA configuration */
#define DIGI_DEF_PORT       0x300u
#define DIGI_DEF_MEM        0xD0000u
#define DIGI_DEF_IRQ        10u
#define DIGI_WIN_SZ         0x10000u                    /* 64 KB ISA window */
#define DIGI_RAM_SZ         0x40000u                    /* 256 KB board RAM */
#define DIGI_NPORTS         8u
#define DIGI_POLL_INTERVAL  20000

/* ISA Control Register (base + 0) bits */
#define DIGI_CTL_RESET      0x01u                       /* Reset board / hold in reset */
#define DIGI_CTL_CLRIRQ     0x02u                       /* Clear host interrupt */
#define DIGI_CTL_MEMEN      0x04u                       /* Enable dual-port RAM window */
#define DIGI_CTL_HOSTINT    0x08u                       /* Interrupt board (host attention) */
#define DIGI_CTL_INTEN      0x10u                       /* Enable host ISA IRQ */

/* ISA Window Select Register (base + 1) bits */
#define DIGI_WIN_MASK       0x03u                       /* 4 x 64 KB banks in 256 KB RAM */
#define DIGI_WIN_EN         0x80u                       /* Enable window mapping */

/* Dual-port RAM FEP5 layout (bank 0 offsets) */
#define DIGI_OFF_SIGN       0x0C00u                     /* BIOS "GD" / FEPOS "OS" signature */
#define DIGI_OFF_NPORT      0x0C04u                     /* Number of ports (uint16 LE) */
#define DIGI_OFF_CIN        0x0C08u                     /* Command queue head (uint16 LE) */
#define DIGI_OFF_COUT       0x0C0Au                     /* Command queue tail (uint16 LE) */
#define DIGI_OFF_EIN        0x0C0Cu                     /* Event queue head (uint16 LE) */
#define DIGI_OFF_EOUT       0x0C0Eu                     /* Event queue tail (uint16 LE) */
#define DIGI_OFF_CMDBUF     0x0D00u                     /* 64-byte command queue (4B entries) */
#define DIGI_CMDBUF_SZ      0x40u
#define DIGI_OFF_EVBUF      0x0E00u                     /* 256-byte event queue (4B entries) */
#define DIGI_EVBUF_SZ       0x100u
#define DIGI_OFF_CHAN       0x1000u                     /* Channel descriptors (0x40 each) */
#define DIGI_CHAN_SZ        0x40u
#define DIGI_OFF_TXBASE     0x2000u                     /* 1 KB TX ring per port (bank 0) */
#define DIGI_OFF_RXBASE     0x6000u                     /* 1 KB RX ring per port (bank 0) */
#define DIGI_BUF_SZ         0x0400u

/* Per-channel descriptor offsets (within 0x40-byte slot) */
#define CH_TSEG             0x00u
#define CH_RSEG             0x02u
#define CH_TIN              0x04u
#define CH_TOUT             0x06u
#define CH_RIN              0x08u
#define CH_ROUT             0x0Au
#define CH_TMAX             0x0Cu
#define CH_RMAX             0x0Eu
#define CH_MSTAT            0x10u
#define CH_IFLAG            0x12u
#define CH_BAUD             0x14u
#define CH_ENABLED          0x18u

/* FEP5 Event codes */
#define DIGI_EV_RXDATA      0x01u
#define DIGI_EV_TXEMPTY     0x02u
#define DIGI_EV_MODEM       0x04u

/* FEP5 Command codes */
#define DIGI_CMD_SET_BAUD   0xE0u
#define DIGI_CMD_SET_MODEM  0xE2u
#define DIGI_CMD_SET_HFLOW  0xE4u
#define DIGI_CMD_FLUSH_TX   0xE7u
#define DIGI_CMD_FLUSH_RX   0xE8u
#define DIGI_CMD_SET_BREAK  0xECu
#define DIGI_CMD_ENABLE     0xF0u

/* DEV_DEBUG flags */
#define DIGI_DBG_IO         0x0001u
#define DIGI_DBG_MEM        0x0002u
#define DIGI_DBG_CMD        0x0004u
#define DIGI_DBG_DATA       0x0008u

static uint32 digi_port_base = DIGI_DEF_PORT;
static uint32 digi_mem_base  = DIGI_DEF_MEM;
static uint32 digi_irq_num   = DIGI_DEF_IRQ;
static uint8  digi_ctl_reg   = DIGI_CTL_RESET;
static uint8  digi_win_reg   = 0u;
static t_bool digi_irq_pend  = FALSE;
static t_bool digi_fep_ready = FALSE;
static t_bool digi_bios_done = FALSE;
static uint32 digi_tx_bytes  = 0u;
static uint32 digi_rx_bytes  = 0u;
static uint32 digi_cmd_count = 0u;
static uint32 digi_irq_count = 0u;
static uint8  digi_ram[DIGI_RAM_SZ];

static TMLN digi_ldsc[DIGI_NPORTS];
static TMXR digi_desc = { DIGI_NPORTS, 0, 0, digi_ldsc };

static uint16 digi_rd16 (uint32 off)
{
if (off + 1u >= DIGI_RAM_SZ)
    return 0u;
return (uint16) digi_ram[off] | ((uint16) digi_ram[off + 1u] << 8);
}

static void digi_wr16 (uint32 off, uint16 val)
{
if (off + 1u >= DIGI_RAM_SZ)
    return;
digi_ram[off]      = (uint8) (val & 0xFFu);
digi_ram[off + 1u] = (uint8) ((val >> 8) & 0xFFu);
}

static void digi_set_irq (t_bool assert_irq)
{
if (assert_irq) {
    if (!digi_irq_pend && (digi_ctl_reg & DIGI_CTL_INTEN)) {
        digi_irq_pend = TRUE;
        digi_irq_count++;
        isa_set_irq_ext (digi_irq_num, TRUE);
        }
    }
else {
    if (digi_irq_pend) {
        digi_irq_pend = FALSE;
        isa_set_irq_ext (digi_irq_num, FALSE);
        }
    }
}

static void digi_init_fep_state (void)
{
uint32 p;
digi_wr16 (DIGI_OFF_NPORT, (uint16) DIGI_NPORTS);
digi_wr16 (DIGI_OFF_CIN, 0u);
digi_wr16 (DIGI_OFF_COUT, 0u);
digi_wr16 (DIGI_OFF_EIN, 0u);
digi_wr16 (DIGI_OFF_EOUT, 0u);
for (p = 0; p < DIGI_NPORTS; p++) {
    uint32 ch = DIGI_OFF_CHAN + p * DIGI_CHAN_SZ;
    uint16 tbase = (uint16) (DIGI_OFF_TXBASE + p * DIGI_BUF_SZ);
    uint16 rbase = (uint16) (DIGI_OFF_RXBASE + p * DIGI_BUF_SZ);
    digi_wr16 (ch + CH_TSEG, tbase);
    digi_wr16 (ch + CH_RSEG, rbase);
    digi_wr16 (ch + CH_TIN, 0u);
    digi_wr16 (ch + CH_TOUT, 0u);
    digi_wr16 (ch + CH_RIN, 0u);
    digi_wr16 (ch + CH_ROUT, 0u);
    digi_wr16 (ch + CH_TMAX, (uint16) (DIGI_BUF_SZ - 1u));
    digi_wr16 (ch + CH_RMAX, (uint16) (DIGI_BUF_SZ - 1u));
    digi_wr16 (ch + CH_MSTAT, 0x0030u);                 /* CTS + DSR asserted */
    digi_wr16 (ch + CH_IFLAG, 0u);
    digi_wr16 (ch + CH_BAUD, 9600u);
    digi_wr16 (ch + CH_ENABLED, 1u);
    }
}

static void digi_push_event (uint8 port, uint8 ev, uint8 mstat)
{
uint16 ein  = digi_rd16 (DIGI_OFF_EIN) & (DIGI_EVBUF_SZ - 4u);
uint16 eout = digi_rd16 (DIGI_OFF_EOUT) & (DIGI_EVBUF_SZ - 4u);
uint16 next = (uint16) ((ein + 4u) & (DIGI_EVBUF_SZ - 1u));
if (next == eout)
    return;                                             /* Event queue full */
digi_ram[DIGI_OFF_EVBUF + ein + 0u] = port;
digi_ram[DIGI_OFF_EVBUF + ein + 1u] = ev;
digi_ram[DIGI_OFF_EVBUF + ein + 2u] = mstat;
digi_ram[DIGI_OFF_EVBUF + ein + 3u] = 0u;
digi_wr16 (DIGI_OFF_EIN, next);
digi_set_irq (TRUE);
}

static void digi_process_commands (void)
{
uint16 cin  = digi_rd16 (DIGI_OFF_CIN) & (DIGI_CMDBUF_SZ - 4u);
uint16 cout = digi_rd16 (DIGI_OFF_COUT) & (DIGI_CMDBUF_SZ - 4u);
while (cout != cin) {
    uint8 cmd  = digi_ram[DIGI_OFF_CMDBUF + cout + 0u];
    uint8 port = digi_ram[DIGI_OFF_CMDBUF + cout + 1u];
    uint8 arg0 = digi_ram[DIGI_OFF_CMDBUF + cout + 2u];
    uint8 arg1 = digi_ram[DIGI_OFF_CMDBUF + cout + 3u];
    uint32 ch;
    cout = (uint16) ((cout + 4u) & (DIGI_CMDBUF_SZ - 1u));
    digi_cmd_count++;
    if (port >= DIGI_NPORTS)
        continue;
    ch = DIGI_OFF_CHAN + (uint32) port * DIGI_CHAN_SZ;
    sim_debug (DIGI_DBG_CMD, &digi_dev, "cmd=0x%02X port=%u arg0=0x%02X arg1=0x%02X\n",
               cmd, port, arg0, arg1);
    switch (cmd) {
        case DIGI_CMD_SET_BAUD:
            digi_wr16 (ch + CH_BAUD, (uint16) arg0 | ((uint16) arg1 << 8));
            break;
        case DIGI_CMD_SET_MODEM:
            digi_wr16 (ch + CH_MSTAT, (uint16) (arg0 | 0x30u));
            digi_push_event (port, DIGI_EV_MODEM, (uint8) (arg0 | 0x30u));
            break;
        case DIGI_CMD_FLUSH_TX:
            digi_wr16 (ch + CH_TOUT, digi_rd16 (ch + CH_TIN));
            break;
        case DIGI_CMD_FLUSH_RX:
            digi_wr16 (ch + CH_ROUT, digi_rd16 (ch + CH_RIN));
            break;
        case DIGI_CMD_ENABLE:
            digi_wr16 (ch + CH_ENABLED, (uint16) (arg0? 1u: 0u));
            break;
        default:
            break;
        }
    }
digi_wr16 (DIGI_OFF_COUT, cout);
}

static t_bool digi_is_enabled (void)
{
return (digi_dev.flags & DEV_DIS) == 0;
}

t_bool digi_io_is_port (uint32 port)
{
if (!digi_is_enabled ())
    return FALSE;
return (port >= digi_port_base) && (port < digi_port_base + 4u);
}

uint32 digi_io_rd (uint32 port)
{
uint32 off = port - digi_port_base;
uint32 val = 0xFFu;
switch (off) {
    case 0u:
        val = (uint32) (digi_ctl_reg & ~(DIGI_CTL_HOSTINT));
        if (digi_irq_pend)
            val |= 0x40u;
        break;
    case 1u:
        val = (uint32) digi_win_reg;
        break;
    case 2u:
        val = 0x05u;                                    /* EPC/X / FEP5 board ID nibble */
        break;
    case 3u:
        val = 0x10u;                                    /* Ready status */
        break;
    default:
        break;
    }
sim_debug (DIGI_DBG_IO, &digi_dev, "io_rd port=0x%X val=0x%02X\n", port, val);
return val;
}

void digi_io_wr (uint32 port, uint32 val)
{
uint32 off = port - digi_port_base;
uint8 b = (uint8) (val & 0xFFu);
sim_debug (DIGI_DBG_IO, &digi_dev, "io_wr port=0x%X val=0x%02X\n", port, b);
switch (off) {
    case 0u: {
        uint8 prev = digi_ctl_reg;
        if (b & DIGI_CTL_CLRIRQ)
            digi_set_irq (FALSE);
        digi_ctl_reg = (uint8) (b & ~DIGI_CTL_CLRIRQ);
        if ((b & DIGI_CTL_RESET) != 0u) {
            digi_bios_done = FALSE;
            digi_fep_ready = FALSE;
            digi_set_irq (FALSE);
            }
        else if ((prev & DIGI_CTL_RESET) != 0u) {
            /* Clean-room HLE BIOS boot: immediately post "GD" signature */
            digi_ram[DIGI_OFF_SIGN + 0u] = 'G';
            digi_ram[DIGI_OFF_SIGN + 1u] = 'D';
            digi_bios_done = TRUE;
            digi_init_fep_state ();
            sim_debug (DIGI_DBG_CMD, &digi_dev, "FEP5 BIOS ready ('GD')\n");
            }
        if (b & DIGI_CTL_HOSTINT) {
            if (digi_bios_done && !digi_fep_ready) {
                /* Promote to running FEPOS ("OS") after guest loads image */
                digi_ram[DIGI_OFF_SIGN + 0u] = 'O';
                digi_ram[DIGI_OFF_SIGN + 1u] = 'S';
                digi_fep_ready = TRUE;
                sim_debug (DIGI_DBG_CMD, &digi_dev, "FEP5 OS ready ('OS')\n");
                }
            digi_process_commands ();
            digi_ctl_reg &= (uint8) ~DIGI_CTL_HOSTINT;
            }
        break;
        }
    case 1u:
        digi_win_reg = b;
        break;
    default:
        break;
    }
}

t_bool digi_mem_is_addr (uint32 addr)
{
if (!digi_is_enabled ())
    return FALSE;
if ((digi_ctl_reg & DIGI_CTL_MEMEN) == 0u && (digi_win_reg & DIGI_WIN_EN) == 0u)
    return FALSE;
return (addr >= digi_mem_base) && (addr < digi_mem_base + DIGI_WIN_SZ);
}

static uint32 digi_ram_offset (uint32 addr)
{
uint32 bank = (uint32) (digi_win_reg & DIGI_WIN_MASK);
return (bank * DIGI_WIN_SZ) + (addr - digi_mem_base);
}

uint8 digi_mem_rd_byte (uint32 addr)
{
uint32 off = digi_ram_offset (addr);
if (off >= DIGI_RAM_SZ)
    return 0xFFu;
return digi_ram[off];
}

void digi_mem_wr_byte (uint32 addr, uint8 val)
{
uint32 off = digi_ram_offset (addr);
if (off >= DIGI_RAM_SZ)
    return;
digi_ram[off] = val;
sim_debug (DIGI_DBG_MEM, &digi_dev, "mem_wr off=0x%05X val=0x%02X\n", off, val);
}

static t_stat digi_svc (UNIT *uptr)
{
int32 ln, c;
uint32 p;

if ((uptr->flags & UNIT_ATT) == 0)
    return SCPE_OK;
sim_activate (uptr, uptr->wait);

ln = tmxr_poll_conn (&digi_desc);
if (ln >= 0 && (uint32) ln < DIGI_NPORTS) {
    digi_ldsc[ln].rcve = 1;
    if (digi_fep_ready) {
        uint32 ch = DIGI_OFF_CHAN + (uint32) ln * DIGI_CHAN_SZ;
        digi_wr16 (ch + CH_MSTAT, 0x00B0u);             /* CD + CTS + DSR */
        digi_push_event ((uint8) ln, DIGI_EV_MODEM, 0xB0u);
        }
    }

tmxr_poll_rx (&digi_desc);

if (digi_fep_ready) {
    digi_process_commands ();
    for (p = 0; p < DIGI_NPORTS; p++) {
        uint32 ch = DIGI_OFF_CHAN + p * DIGI_CHAN_SZ;
        uint16 tbase = digi_rd16 (ch + CH_TSEG);
        uint16 rbase = digi_rd16 (ch + CH_RSEG);
        uint16 tin   = digi_rd16 (ch + CH_TIN)  & (DIGI_BUF_SZ - 1u);
        uint16 tout  = digi_rd16 (ch + CH_TOUT) & (DIGI_BUF_SZ - 1u);
        uint16 rin   = digi_rd16 (ch + CH_RIN)  & (DIGI_BUF_SZ - 1u);
        uint16 rout  = digi_rd16 (ch + CH_ROUT) & (DIGI_BUF_SZ - 1u);
        t_bool sent_any = FALSE;
        t_bool rx_any = FALSE;

        /* TX: drain guest ring to TMXR line */
        while (tout != tin && digi_ldsc[p].conn) {
            uint8 ch_out = digi_ram[(tbase + tout) & (DIGI_RAM_SZ - 1u)];
            if (tmxr_putc_ln (&digi_ldsc[p], ch_out) != SCPE_OK)
                break;
            tout = (uint16) ((tout + 1u) & (DIGI_BUF_SZ - 1u));
            digi_tx_bytes++;
            sent_any = TRUE;
            }
        if (sent_any) {
            digi_wr16 (ch + CH_TOUT, tout);
            if (tout == tin)
                digi_push_event ((uint8) p, DIGI_EV_TXEMPTY, 0u);
            }

        /* RX: push TMXR bytes into guest ring */
        while (digi_ldsc[p].conn) {
            uint16 rnext = (uint16) ((rin + 1u) & (DIGI_BUF_SZ - 1u));
            if (rnext == rout)
                break;
            c = tmxr_getc_ln (&digi_ldsc[p]);
            if ((c & TMXR_VALID) == 0)
                break;
            digi_ram[(rbase + rin) & (DIGI_RAM_SZ - 1u)] = (uint8) (c & 0xFF);
            rin = rnext;
            digi_rx_bytes++;
            rx_any = TRUE;
            }
        if (rx_any) {
            digi_wr16 (ch + CH_RIN, rin);
            digi_push_event ((uint8) p, DIGI_EV_RXDATA, 0u);
            }
        }
    }

tmxr_poll_tx (&digi_desc);
return SCPE_OK;
}

static t_stat digi_attach (UNIT *uptr, CONST char *cptr)
{
t_stat st = tmxr_attach (&digi_desc, uptr, cptr);
if (st == SCPE_OK) {
    uint32 p;
    for (p = 0; p < DIGI_NPORTS; p++)
        digi_ldsc[p].rcve = 1;
    sim_activate (uptr, uptr->wait);
    }
return st;
}

static t_stat digi_detach (UNIT *uptr)
{
sim_cancel (uptr);
return tmxr_detach (&digi_desc, uptr);
}

static t_stat digi_reset (DEVICE *dptr)
{
uint32 p;
(void) dptr;
memset (digi_ram, 0, sizeof (digi_ram));
digi_ctl_reg   = DIGI_CTL_RESET;
digi_win_reg   = 0u;
digi_irq_pend  = FALSE;
digi_bios_done = FALSE;
digi_fep_ready = FALSE;
digi_tx_bytes  = 0u;
digi_rx_bytes  = 0u;
digi_cmd_count = 0u;
digi_irq_count = 0u;
for (p = 0; p < DIGI_NPORTS; p++)
    tmxr_reset_ln (&digi_ldsc[p]);
if (digi_desc.master != INVALID_SOCKET && digi_is_enabled ())
    sim_activate (dptr->units, dptr->units->wait);
return SCPE_OK;
}

static t_stat digi_set_port (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
t_value v;
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == 0)
    return SCPE_ARG;
v = get_uint (cptr, 16, 0xFFCu, &r);
if (r != SCPE_OK)
    return r;
digi_port_base = (uint32) v;
return SCPE_OK;
}

static t_stat digi_set_mem (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
t_value v;
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == 0)
    return SCPE_ARG;
v = get_uint (cptr, 16, 0xF0000u, &r);
if (r != SCPE_OK)
    return r;
digi_mem_base = (uint32) (v & ~0xFFFFu);
return SCPE_OK;
}

static t_stat digi_set_irq_cmd (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
t_stat r;
t_value v;
(void) uptr; (void) val; (void) desc;
if (cptr == NULL || *cptr == 0)
    return SCPE_ARG;
v = get_uint (cptr, 10, 15u, &r);
if (r != SCPE_OK || v < 2u)
    return SCPE_ARG;
digi_irq_num = (uint32) v;
return SCPE_OK;
}

static t_stat digi_show_state (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "PORT=0x%X MEM=0x%X IRQ=%u PORTS=%u BIOS=%s FEP=%s cmds=%u tx=%u rx=%u irqs=%u\n",
         digi_port_base, digi_mem_base, digi_irq_num, DIGI_NPORTS,
         digi_bios_done? "RDY": "RST", digi_fep_ready? "RUN": "STOP",
         digi_cmd_count, digi_tx_bytes, digi_rx_bytes, digi_irq_count);
return SCPE_OK;
}

static UNIT digi_unit = {
    UDATA (&digi_svc, UNIT_IDLE | UNIT_ATTABLE | UNIT_DISABLE, 0), DIGI_POLL_INTERVAL
    };

static DEBTAB digi_deb[] = {
    { "IO",   DIGI_DBG_IO,   "ISA control/status I/O register accesses" },
    { "MEM",  DIGI_DBG_MEM,  "Dual-port RAM writes" },
    { "CMD",  DIGI_DBG_CMD,  "FEP5 BIOS/OS handshakes and commands" },
    { "DATA", DIGI_DBG_DATA, "Serial TX/RX traffic" },
    { NULL, 0 }
    };

static MTAB digi_mod[] = {
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "PORT", "PORT", &digi_set_port, NULL, NULL, "Set ISA base I/O port (hex)" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "MEM",  "MEM",  &digi_set_mem,  NULL, NULL, "Set ISA dual-port RAM base (hex)" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 0, "IRQ",  "IRQ",  &digi_set_irq_cmd,  NULL, NULL, "Set ISA IRQ line (2..15)" },
    { MTAB_XTD|MTAB_VDV,           0, "STATE", NULL,  NULL, &digi_show_state, NULL, "Show DigiBoard FEP5 state" },
    { MTAB_XTD|MTAB_VDV|MTAB_VALR, 1, "LOG",  "LOG",  &tmxr_set_log, &tmxr_show_log, &digi_desc, "Enable session logging" },
    { MTAB_XTD|MTAB_VDV|MTAB_NC,   0, NULL,  "NOLOG", &tmxr_set_nolog, NULL, &digi_desc, "Disable session logging" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO,  0, "CONNECTIONS", NULL, NULL, &tmxr_show_cstat, &digi_desc, "Show TMXR connections" },
    { MTAB_XTD|MTAB_VDV|MTAB_NMO,  0, "SUMMARY",     NULL, NULL, &tmxr_show_summ,  &digi_desc, "Show TMXR summary" },
    { 0 }
    };

static const char *digi_description (DEVICE *dptr)
{
(void) dptr;
return "DigiBoard PC/Xe / C/X / EPC/X FEP5 8-port serial controller (clean-room HLE over TMXR)";
}

DEVICE digi_dev = {
    "DIGI", &digi_unit, NULL, digi_mod,
    1, 10, 31, 1, 8, 8,
    &tmxr_ex, &tmxr_dep, &digi_reset,
    NULL, &digi_attach, &digi_detach,
    NULL, DEV_MUX | DEV_DISABLE | DEV_DIS | DEV_DEBUG, 0,
    digi_deb, NULL, NULL, NULL, &tmxr_attach_help, NULL, &digi_description
    };
