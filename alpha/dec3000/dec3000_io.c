/* dec3000_io.c: DEC 3000 (KN15AA, EV4 + TURBOchannel) I/O, IOASIC, SCC & TCDS

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_defs.h"
#include "alpha_hostfs.h"
#include "alpha_nfsd.h"
#include "alpha_clip.h"
#include "alpha_sleep.h"
#include "alpha_sys_defs.h"
#include "sim_disk.h"
#include "sim_ether.h"
#include "sim_timer.h"
#include "sim_video.h"
#ifdef USE_SIM_VIDEO
#include "alpha_macos_menu.h"
#include "alpha_logo_8bit.h"
#include "alpha_smp.h"
#if defined(HAVE_LIBSDL)
#include <SDL.h>
#endif
#endif
#include <stdatomic.h>
#include <ctype.h>
#include <time.h>
#include "alpha_fb_hotkey.h"

extern t_uint64 R[32];
extern t_uint64 PC;
extern uint32 pal_mode;
extern uint32 dmapen;
extern uint32 int_req[IPL_HLVL];
extern uint32 alpha_irq_dirty;
extern uint32 pal_type;
extern t_uint64 ev5_paltemp[];

/* ======================================================================
   1. KN15AA TURBOchannel Control, Interrupts & S/G Map
   ====================================================================== */

static uint32 kn15aa_ioslot = 0;
static uint32 kn15aa_ioslot_mask = 0;
static uint32 kn15aa_imr = 0x3Fu;                       /* active-low mask */
static uint32 kn15aa_sgmap[32768];                      /* 32K S/G PTEs */

static uint32 ioasic_ssr = 0;
static uint32 ioasic_sir = 0;
static uint32 ioasic_simr = 0;
static uint32 comm1_xdma_ptr = 0, comm1_rdma_ptr = 0;
static uint32 comm2_xdma_ptr = 0, comm2_rdma_ptr = 0;
static uint32 lance_dmaptr = 0;
static t_bool cfb_irq = FALSE;

static uint32 tcds_cir = 0;
static uint32 tcds_imer = 0;

/* Debug flags for TCDS / NCR 53C94 / SCSI / DMA / IRQ tracing (set dka debug=...) */
#define TCDS_DBG_REG    0x0001u
#define TCDS_DBG_ASC    0x0002u
#define TCDS_DBG_SCSI   0x0004u
#define TCDS_DBG_DMA    0x0008u
#define TCDS_DBG_IRQ    0x0010u

static DEBTAB dka_debug[] = {
    { "TCDS", TCDS_DBG_REG,  "TCDS CSR and DMA register accesses" },
    { "ASC",  TCDS_DBG_ASC,  "NCR 53C94 register reads/writes and commands" },
    { "SCSI", TCDS_DBG_SCSI, "SCSI CDB execution, status, and sense" },
    { "DMA",  TCDS_DBG_DMA,  "TCDS DMA transfers and S/G translations" },
    { "IRQ",  TCDS_DBG_IRQ,  "TCDS and KN15AA interrupt transitions" },
    { NULL,   0 }
    };

/* Debug flags for IOASIC / SCC / RTC / KN15AA tracing (set dec3000 debug=...) */
#define DEC3000_DBG_IOASIC  0x0001u
#define DEC3000_DBG_SCC     0x0002u
#define DEC3000_DBG_RTC     0x0004u
#define DEC3000_DBG_KN15AA  0x0008u

static DEBTAB dec3000_debug[] = {
    { "IOASIC", DEC3000_DBG_IOASIC, "IOASIC CSR/SSR/SIR/SIMR/DMA pointer accesses" },
    { "SCC",    DEC3000_DBG_SCC,    "Z85C30 SCC register and data accesses" },
    { "RTC",    DEC3000_DBG_RTC,    "MC146818 TOY/RTC control and IRQ activity" },
    { "KN15AA", DEC3000_DBG_KN15AA, "KN15AA IMR/IR/IOSLOT accesses" },
    { NULL,     0 }
    };

extern DEVICE dka_dev;
extern DEVICE dec3000_dev;

static uint8 dec3000_rom[ROMSIZE];

static uint32 kn15aa_read_ir_val (void)
{
uint32 ir = 0;
if (cfb_irq) ir |= 0x001u;                              /* CFB (slot 0) */
if (ioasic_sir & ioasic_simr) ir |= 0x080u;             /* IOASIC (slot 7) */
if (((tcds_cir >> 16) & (tcds_imer & 0xFFFFu)) != 0u)
    ir |= 0x040u;                                       /* TCDS (slot 6) */
return ir;
}

static void kn15aa_eval_irq (void)
{
uint32 ir = kn15aa_read_ir_val ();
uint32 act = ((ir & (~kn15aa_imr & 0xFFu)) != 0u) ? 1u : 0u;
if (int_req[1] != act) {
    sim_debug (TCDS_DBG_IRQ, &dka_dev,
               "KN15AA IRQ %u->%u (ir=0x%02X imr=0x%02X tcds_cir=0x%08X tcds_imer=0x%08X ioasic_sir=0x%08X ioasic_simr=0x%08X)\n",
               int_req[1], act, ir, kn15aa_imr, tcds_cir, tcds_imer, ioasic_sir, ioasic_simr);
    int_req[1] = act;
    alpha_irq_dirty = 1u;
    }
}

/* ======================================================================
   2. MC146818 TOY/RTC (0x1F0400000, stride 8)
   ====================================================================== */

static uint8 rtc_ram[128];
static uint32 rtc_tick_div = 0;

static uint8 rtc_to_fmt (int v)
{
if (rtc_ram[0x0B] & 0x04u) return (uint8) v;
return (uint8) (((v / 10) << 4) | (v % 10));
}

static void rtc_sync_to_ram (void)
{
time_t now = time (NULL);
struct tm *tm = localtime (&now);
if (!tm) return;
rtc_ram[0x00] = rtc_to_fmt (tm->tm_sec);
rtc_ram[0x02] = rtc_to_fmt (tm->tm_min);
rtc_ram[0x04] = rtc_to_fmt (tm->tm_hour);
rtc_ram[0x06] = rtc_to_fmt (tm->tm_wday + 1);
rtc_ram[0x07] = rtc_to_fmt (tm->tm_mday);
rtc_ram[0x08] = rtc_to_fmt (tm->tm_mon + 1);
/* OS QUIRK (OpenVMS vs OSF/1/BSD RTC epoch): OpenVMS expects raw 2-digit year
   (tm_year % 100 -> 26 for 2026), whereas Tru64/NetBSD/OpenBSD expect SRM's
   1952-based offset (tm_year - 52). */
rtc_ram[0x09] = rtc_to_fmt ((pal_type == PAL_VMS) ? (tm->tm_year % 100) :
                            ((tm->tm_year >= 52) ? (tm->tm_year - 52) : (tm->tm_year % 100)));
rtc_ram[0x32] = rtc_to_fmt ((tm->tm_year + 1900) / 100);
}

static t_stat rtc_svc (UNIT *uptr)
{
int32 t = sim_rtcn_calb (1024, TMR_CLK);
uint8 rs = rtc_ram[0x0A] & 0x0Fu;
sim_activate (uptr, t);
if (rs != 0 && ((rtc_ram[0x0A] & 0x70u) == 0x20u)) {
    rtc_ram[0x0C] |= 0x40u;
    int_req[2] = 1u;
    alpha_irq_dirty = 1u;
    if (rtc_ram[0x0B] & 0x40u)
        rtc_ram[0x0C] |= 0x80u;
    }
if (++rtc_tick_div >= 1024u) {
    rtc_tick_div = 0;
    if (!(rtc_ram[0x0B] & 0x80u)) {
        rtc_sync_to_ram ();
        rtc_ram[0x0C] |= 0x10u;
        }
    }
return SCPE_OK;
}

static t_stat rtc_reset (DEVICE *dptr)
{
int32 t;
(void) dptr;
sim_register_clock_unit_tmr (dptr->units, TMR_CLK);
rtc_tick_div = 0;
rtc_ram[0x0A] = 0x26u; rtc_ram[0x0B] = 0x0Eu;
rtc_ram[0x0C] = 0x00u; rtc_ram[0x0D] = 0x80u;
rtc_sync_to_ram ();
int_req[2] = 0u;
t = sim_rtcn_init_unit (dptr->units, 25000, TMR_CLK);
sim_activate (dptr->units, t);
return SCPE_OK;
}

static UNIT rtc_unit = { UDATA (&rtc_svc, UNIT_IDLE, 0) };
DEVICE rtc_dev = {
    "RTC", &rtc_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &rtc_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* ======================================================================
   3. Z85C30 SCC0/SCC1 + IOASIC COMM1/COMM2 DMA
   ====================================================================== */

typedef struct {
    uint8 rbr[16], rbr_head, rbr_tail, rbr_cnt;
    uint8 wr[16], reg_ptr;
    uint32 sir_bit;
    t_bool tx_ip;
    t_bool ccb_tx_ack;                                  /* Auto-clear tx_ip on RR2 for SRM CCB_PUTS */
} SCC_CH;

static SCC_CH scc_ch[4];                                /* 0=mouse,1=comm1,2=kybd,3=comm2 */
static t_stat scc_tx_svc (UNIT *uptr);
static t_stat tti_svc (UNIT *uptr);
static UNIT tti_units[5] = {
    { UDATA (&tti_svc, UNIT_IDLE, 0), 1000 },
    { UDATA (&scc_tx_svc, 0, 0), 2000 },
    { UDATA (&scc_tx_svc, 0, 0), 2000 },
    { UDATA (&scc_tx_svc, 0, 0), 2000 },
    { UDATA (&scc_tx_svc, 0, 0), 2000 }
    };

/* IOASIC DMA pointer packs PA<28:2> in <31:5> and PA<33:29> in <4:0> [KN15AA]. */
static inline t_uint64 ioasic_dma_ptr_to_pa (uint32 ptr)
{
return ((((t_uint64) (ptr & ~0x1Fu)) >> 3) |
        (((t_uint64) (ptr & 0x1Fu)) << 29)) & PA_MASK;
}

static void ioasic_drain_comm_tx (uint32 *ptr_reg, uint32 ssr_bit, uint32 sir_bit, t_bool is_cons)
{
uint32 iter;
if (!(ioasic_ssr & ssr_bit)) return;
for (iter = 0; iter < 1024u; iter++) {
    t_uint64 pa = ioasic_dma_ptr_to_pa (*ptr_reg);
    uint32 word;
    uint8 ch;
    if (!ADDR_IS_MEM (pa)) break;
    word = (uint32) ((M[pa >> 3] >> ((pa & 4u) * 8u)) & 0xFFFFFFFFu);
    ch = (uint8) ((word >> 8) & 0xFFu);
    if (is_cons && ch != 0u) sim_putchar (ch);
    *ptr_reg += 4u << 3;
    if ((*ptr_reg & 0x7FE0u) == 0u) break;              /* 4KB half-page boundary, preserving PA<33:29> */
    }
ioasic_ssr &= ~ssr_bit;
ioasic_sir |= sir_bit;
kn15aa_eval_irq ();
}

static void scc_eval_irq (uint32 ch)
{
uint32 base = ch & ~1u;
t_bool mie = (scc_ch[base].wr[9] & 0x08u) != 0u;
t_bool pend = (scc_ch[base].rbr_cnt != 0u) || scc_ch[base].tx_ip ||
              (scc_ch[base + 1u].rbr_cnt != 0u) || scc_ch[base + 1u].tx_ip;
if (mie && pend) ioasic_sir |= scc_ch[base].sir_bit;
else             ioasic_sir &= ~scc_ch[base].sir_bit;
kn15aa_eval_irq ();
}

static uint32 scc_rd (uint32 ch, uint32 is_data)
{
SCC_CH *c = &scc_ch[ch & 3u];
if (is_data) {
    uint8 v = 0;
    if (c->rbr_cnt > 0u) {
        v = c->rbr[c->rbr_head];
        c->rbr_head = (c->rbr_head + 1u) & 15u;
        c->rbr_cnt--;
        }
    scc_eval_irq (ch & 3u);
    return v;
    }
else {
    uint8 r = c->reg_ptr;
    c->reg_ptr = 0;
    if (r == 0u) {
        uint32 rr0 = 0x6Cu | ((c->rbr_cnt > 0u) ? 0x01u : 0x00u);
        if ((ch & 3u) == 1u) alpha_smp_note_uart_poll (c->rbr_cnt == 0u);
        return rr0;
        }
    if (r == 1u) return 0x01u;
    if (r == 2u) {                                      /* Z85C30 RR2: Channel B returns status-modified vector */
        if ((ch & 1u) != 0u) {
            uint32 base = ch & ~1u;
            uint32 v = c->wr[2] & ~0x0Eu;
            if (scc_ch[base].rbr_cnt > 0u)      return v | 0x0Cu;   /* Ch A Rx */
            if (scc_ch[base].tx_ip)             return v | 0x08u;   /* Ch A Tx */
            if (scc_ch[base + 1u].rbr_cnt > 0u) return v | 0x04u;   /* Ch B Rx */
            if (scc_ch[base + 1u].tx_ip) {
                if (scc_ch[base + 1u].ccb_tx_ack) {
                    /*
                     * OS QUIRK (OpenVMS Alpha V7.3 on DEC 3000): OPDRIVER uses
                     * SRM CCB_PUTS/CCB_SET_TERM_INT rather than programming
                     * Z85C30 WR0=0x28 directly. Clear CCB-raised Ch B TX pending
                     * when SYS$CPU_ROUTINES_0402.EXE reads RR2 so the ISR does
                     * not spin forever on a stale TX interrupt.
                     */
                    scc_ch[base + 1u].tx_ip = FALSE;
                    scc_ch[base + 1u].ccb_tx_ack = FALSE;
                    scc_eval_irq (base + 1u);
                    }
                return v | 0x00u;                       /* Ch B Tx */
                }
            return v | 0x06u;                                       /* No pending int */
            }
        return c->wr[2];
        }
    if (r == 3u) {                                      /* Z85C30 RR3 exists on Channel A (0/2) */
        uint32 base = ch & ~1u;
        if ((ch & 1u) != 0u) return 0u;
        return ((scc_ch[base].rbr_cnt > 0u) ? 0x20u : 0x00u) |
               (scc_ch[base].tx_ip          ? 0x10u : 0x00u) |
               ((scc_ch[base + 1u].rbr_cnt > 0u) ? 0x04u : 0x00u) |
               (scc_ch[base + 1u].tx_ip          ? 0x02u : 0x00u);
        }
    return c->wr[r & 15u];
    }
}

static t_stat scc_tx_svc (UNIT *uptr)
{
uint32 ch = (uint32) (uptr - &tti_units[1]);
if (ch < 4u && (scc_ch[ch].wr[1] & 0x02u)) {
    scc_ch[ch].tx_ip = TRUE;
    scc_eval_irq (ch);
    }
return SCPE_OK;
}

static void scc_wr (uint32 ch, uint32 is_data, uint8 v)
{
SCC_CH *c = &scc_ch[ch & 3u];
if (is_data) {
    if (ch == 1u || ch == 3u) {
        alpha_smp_note_uart_activity ();
        sim_putchar (v);
        }
    /*
     * Defer Z85C30 TX-empty interrupts via tti_units[1..4] (matching the
     * deferred 16550A THRE contract in alpha_isa.c / alcor_io.c). Raising
     * tx_ip synchronously inside CCB_PUTS lets OpenVMS STARTUP complete
     * OPA0: writes without sleeping, starving SYSINIT before it sets
     * EXE$GL_STATE bit 0x10 (BOOSTATE$M_SYSINIT) and causing BUGCHECK 0x36C.
     */
    c->tx_ip = FALSE;
    scc_eval_irq (ch & 3u);
    if (c->wr[1] & 0x02u) {                             /* TX interrupt enable (TIE) */
        sim_cancel (&tti_units[1u + (ch & 3u)]);
        sim_activate (&tti_units[1u + (ch & 3u)], tti_units[1u + (ch & 3u)].wait);
        }
    return;
    }
{
    static uint32 scc_ctl_dbg = 0;
    if (scc_ctl_dbg < 120u) {
        scc_ctl_dbg++;
        sim_debug (DEC3000_DBG_SCC, &dec3000_dev, "SCC[%u] WR CTL(ptr=%u) <- 0x%02X\n", ch, c->reg_ptr, v);
        }
}
if (c->reg_ptr == 0u) {
    uint8 cmd = (v >> 3) & 0x07u;
    if (cmd == 0u)      c->reg_ptr = v & 0x07u;         /* Point Low (R0..R7) */
    else if (cmd == 1u) c->reg_ptr = (v & 0x07u) | 0x08u; /* Point High (R8..R15) */
    else if (cmd == 5u) {                               /* Reset Tx Int Pending (0x28) */
        c->tx_ip = FALSE;
        scc_eval_irq (ch & 3u);
        }
    }
else {
    uint8 r = c->reg_ptr & 15u;
    c->wr[r] = v;
    c->reg_ptr = 0;
    if (r == 9u) {                                      /* Master Interrupt Control (shared per chip) */
        scc_ch[ch & ~1u].wr[9] = v;
        scc_ch[(ch & ~1u) + 1u].wr[9] = v;
        scc_eval_irq (ch & 3u);
        }
    else if (r == 1u && !(v & 0x02u)) {
        sim_cancel (&tti_units[1u + (ch & 3u)]);
        c->tx_ip = FALSE;
        scc_eval_irq (ch & 3u);
        }
    }
}

static t_stat tti_svc (UNIT *uptr)
{
static uint32 tti_last_active_ms = 0u;
static t_bool tti_sleeping = FALSE;
t_bool got_rx = FALSE;
int burst = 0;
t_stat stop_st = SCPE_OK;

while (burst++ < 16) {
    int32 ch = sim_poll_kbd ();
    if (ch < SCPE_KFLAG) {
        if (ch != SCPE_OK)
            stop_st = ch;
        break;
        }
    got_rx = TRUE;
    ch &= 0x7F;
    /*
     * Route interactive console input to COMM2 when both COMM1_REN (0x40000000)
     * and COMM2_REN (0x10000000) are enabled in IOASIC SSR and COMM2 TX DMA is
     * active (DU 4.0E runs its serial console on COMM2 while keeping COMM1 REN set).
     */
    if ((ioasic_ssr & 0x10000000u) && (comm2_xdma_ptr != 0u || comm1_xdma_ptr == 0u)) {
        t_uint64 pa = ioasic_dma_ptr_to_pa (comm2_rdma_ptr);
        if (ADDR_IS_MEM (pa)) {
            uint32 shift = (uint32) ((pa & 4u) * 8u);
            t_uint64 word = ((t_uint64) ((uint32) ch << 8)) << shift;
            M[pa >> 3] = (M[pa >> 3] & ~(0xFFFFFFFFULL << shift)) | word;
            alpha_ifetch_invalidate_phys (pa, 4u);
            comm2_rdma_ptr += 4u << 3;
            ioasic_sir |= 0x02000000u;                  /* SIR_COMM2_RINT */
            kn15aa_eval_irq ();
            continue;
            }
        }
    /*
     * Route interactive console input to COMM1 RX DMA only when COMM1 is actually
     * the active console (not when OpenVMS has enabled SSR_COMM1_REN for TTA0:
     * during AUTOCONFIGURE while keeping OPA0: on SCC1 Ch B via CCB_SET_TERM_INT).
     */
    if ((ioasic_ssr & 0x40000000u) &&                   /* SSR_COMM1_REN */
        !((scc_ch[3].wr[1] & 0x10u) && (ioasic_simr & 0x00000080u))) {
        t_uint64 pa = ioasic_dma_ptr_to_pa (comm1_rdma_ptr);
        if (ADDR_IS_MEM (pa)) {
            uint32 shift = (uint32) ((pa & 4u) * 8u);
            t_uint64 word = ((t_uint64) ((uint32) ch << 8)) << shift;
            M[pa >> 3] = (M[pa >> 3] & ~(0xFFFFFFFFULL << shift)) | word;
            alpha_ifetch_invalidate_phys (pa, 4u);
            comm1_rdma_ptr += 4u << 3;
            ioasic_sir |= 0x20000000u;                  /* SIR_COMM1_RINT */
            kn15aa_eval_irq ();
            continue;
            }
        }
    {
        uint32 target = (comm2_xdma_ptr != 0u || (ioasic_simr & 0x00000080u)) ? 3u : 1u;
        if (scc_ch[target].rbr_cnt < 16u) {
            scc_ch[target].rbr[scc_ch[target].rbr_tail] = (uint8) ch;
            scc_ch[target].rbr_tail = (scc_ch[target].rbr_tail + 1u) & 15u;
            scc_ch[target].rbr_cnt++;
            ioasic_sir |= scc_ch[target].sir_bit;
            kn15aa_eval_irq ();
            }
    }
    }

if (alpha_periph_sleep_enabled ()) {
    uint32 now = sim_os_msec ();
    t_bool active;
    if (got_rx || tti_last_active_ms == 0u)
        tti_last_active_ms = now;
    active = ((uint32) (now - tti_last_active_ms) < ALPHA_SLEEP_SER_ACTIVE_MS);
    if (active) {
        if (tti_sleeping) {
            tti_sleeping = FALSE;
            ALPHA_SLEEP_TRACE ("TTI idle -> active (%uus)", ALPHA_SLEEP_SER_ACTIVE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_ACTIVE_US);
        }
    else {
        if (!tti_sleeping) {
            tti_sleeping = TRUE;
            ALPHA_SLEEP_TRACE ("TTI active -> idle (%uus)", ALPHA_SLEEP_SER_IDLE_US);
            }
        sim_activate_after (uptr, ALPHA_SLEEP_SER_IDLE_US);
        }
    }
else {
    sim_clock_coschedule (uptr, 1000);
    }
return stop_st;
}

static t_stat tti_reset (DEVICE *dptr)
{
uint32 i;
(void) dptr;
for (i = 1u; i <= 4u; i++)
    sim_cancel (&tti_units[i]);
memset (scc_ch, 0, sizeof (scc_ch));
scc_ch[0].sir_bit = 0x00000040u;                        /* SIR_SCC0 */
scc_ch[1].sir_bit = 0x00000040u;
scc_ch[2].sir_bit = 0x00000080u;                        /* SIR_SCC1 */
scc_ch[3].sir_bit = 0x00000080u;
sim_activate_after (&dptr->units[0], alpha_periph_sleep_enabled () ? ALPHA_SLEEP_SER_ACTIVE_US : 1000u);
return SCPE_OK;
}

DEVICE tti_dev = {
    "TTI", tti_units, NULL, NULL, 5, 10, 31, 1, 8, 8,
    NULL, NULL, &tti_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* ======================================================================
   3b. IOASIC Am7990 LANCE (ln0, PMAD-BA) Ethernet Controller
   ====================================================================== */

#define LANCE_CSR0_ERR      0x8000u
#define LANCE_CSR0_BABL     0x4000u
#define LANCE_CSR0_CERR     0x2000u
#define LANCE_CSR0_MISS     0x1000u
#define LANCE_CSR0_MERR     0x0800u
#define LANCE_CSR0_RINT     0x0400u
#define LANCE_CSR0_TINT     0x0200u
#define LANCE_CSR0_IDON     0x0100u
#define LANCE_CSR0_INTR     0x0080u
#define LANCE_CSR0_INEA     0x0040u
#define LANCE_CSR0_RXON     0x0020u
#define LANCE_CSR0_TXON     0x0010u
#define LANCE_CSR0_TDMD     0x0008u
#define LANCE_CSR0_STOP     0x0004u
#define LANCE_CSR0_STRT     0x0002u
#define LANCE_CSR0_INIT     0x0001u
#define LANCE_CSR0_W1C      (LANCE_CSR0_BABL | LANCE_CSR0_CERR | LANCE_CSR0_MISS | \
                             LANCE_CSR0_MERR | LANCE_CSR0_RINT | LANCE_CSR0_TINT | \
                             LANCE_CSR0_IDON)

#define IOASIC_SIR_LANCE    0x00000100u
#define LN_POLL_INTERVAL    5000

static uint16 lance_csr[4];
static uint16 lance_rap = 0;
static uint16 lance_mode = 0;
static uint8  ln_esar_mac[6] = { 0x08, 0x00, 0x2B, 0x30, 0x00, 0x01 };
static uint8  ln_mac[6] = { 0x08, 0x00, 0x2B, 0x30, 0x00, 0x01 };
static uint8  lance_ladrf[8];
static uint32 lance_rdra = 0, lance_rlen = 0, lance_rx_idx = 0;
static uint32 lance_tdra = 0, lance_tlen = 0, lance_tx_idx = 0;
static ETH_DEV ln_eth;
static ETH_PACK ln_rx_pkt;
static t_bool ln_attached = FALSE;

static t_uint64 lance_dma_base (void)
{
/*
 * IOASIC LANCE_DMAPTR (0x40020) packs physical/TC DMA address bits <28:2> in
 * <31:5> and bits <33:29> in <4:0> (IOASIC_DMA_ADDR in DEC 3000 KN15AA).
 */
return (((t_uint64) (lance_dmaptr & ~0x1Fu)) >> 3) |
       (((t_uint64) (lance_dmaptr & 0x1Fu)) << 29);
}

static t_uint64 lance_dma_to_pa (t_uint64 dma_addr)
{
/*
 * OS QUIRK (OpenVMS Alpha V7.3 SYS$ESDRIVER on DEC 3000): like PKZDRIVER,
 * OpenVMS populates valid KN15AA S/G PTEs via SGMAP2 (0x1D5000000) without
 * setting KN15AA_IOSLOT bit 21. Translate whenever a valid PTE is present and
 * fall back to direct physical DMA when empty (Digital UNIX direct-mapped DMA).
 */
uint32 pte_idx = (uint32) ((dma_addr >> 13) & 0x7FFFu);
uint32 pte = kn15aa_sgmap[pte_idx];
if ((pte & 0x001FFFFFu) != 0u)
    return (((t_uint64) (pte & 0x001FFFFFu)) << 13) | (dma_addr & 0x1FFFu);
return dma_addr & PA_MASK;
}

static t_uint64 lance_host_pa (uint32 laddr)
{
/* IOASIC maps 16-bit LANCE init/descriptor words via GAP2 (low 16 bits of 32-bit host words). */
t_uint64 dma_addr = lance_dma_base () + (((t_uint64) (laddr & ~1u)) << 1);
return lance_dma_to_pa (dma_addr);
}

static uint16 lance_rd16 (uint32 laddr)
{
t_uint64 pa = lance_host_pa (laddr);
if (!ADDR_IS_MEM (pa)) return 0u;
return (uint16) ((M[pa >> 3] >> ((pa & 4u) * 8u)) & 0xFFFFu);
}

static void lance_wr16 (uint32 laddr, uint16 val)
{
t_uint64 pa = lance_host_pa (laddr);
uint32 shift;
if (!ADDR_IS_MEM (pa)) return;
shift = (uint32) ((pa & 4u) * 8u);
M[pa >> 3] = (M[pa >> 3] & ~(0xFFFFFFFFULL << shift)) | ((t_uint64) val << shift);
alpha_ifetch_invalidate_phys (pa, 4u);
}

static t_uint64 lance_data_dma_addr (uint32 baddr, uint32 i)
{
/*
 * [KN15AA] DEC 3000 IOASIC LANCE DMA uses 16-byte bursts spaced 32 bytes apart
 * in host RAM (GAP16). The starting LANCE address shifts left by 1 into host
 * RAM (so even 0x..00 starts at +0x00 and odd 0x..08 starts at +0x10 inside
 * the 16-byte gap, which OpenVMS SYS$ESDRIVER uses to pack 2x 1536B buffers
 * per 3072B host stride), and every 16-byte burst advances host RAM by +32.
 */
uint32 sub = (baddr & 7u) + i;
uint32 base_host = (baddr & ~7u) << 1;
return lance_dma_base () + (t_uint64) (base_host + ((sub & ~15u) << 1) + (sub & 15u));
}

/* PERF [Little-Endian 64-bit: ARM64 + Linux x86_64]: Bulk 16-byte GAP16 burst
   memcpy for DEC 3000 LANCE TX/RX with page-level SMC invalidation. */
static void lance_data_read_buf (uint32 baddr, uint8 *dst, uint32 len)
{
uint32 pos = 0u;
while (pos < len) {
    uint32 sub = (baddr & 7u) + pos;
    uint32 burst_rem = 16u - (sub & 15u);
    t_uint64 dma_addr = lance_data_dma_addr (baddr, pos);
    uint32 page_rem = 0x2000u - (uint32) (dma_addr & 0x1FFFu);
    uint32 seg = len - pos;
    t_uint64 pa;
    if (seg > burst_rem) seg = burst_rem;
    if (seg > page_rem)  seg = page_rem;
    pa = lance_dma_to_pa (dma_addr);
    if (ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
        memcpy (dst + pos, (const uint8 *) M + pa, seg);
#else
        uint32 k;
        for (k = 0; k < seg; k++)
            dst[pos + k] = (uint8) ReadPB (pa + k);
#endif
        }
    else {
        memset (dst + pos, 0, seg);
        }
    pos += seg;
    }
}

static void lance_data_write_buf (uint32 baddr, const uint8 *src, uint32 len)
{
uint32 pos = 0u;
t_uint64 last_page = ~0ULL;
while (pos < len) {
    uint32 sub = (baddr & 7u) + pos;
    uint32 burst_rem = 16u - (sub & 15u);
    t_uint64 dma_addr = lance_data_dma_addr (baddr, pos);
    uint32 page_rem = 0x2000u - (uint32) (dma_addr & 0x1FFFu);
    uint32 seg = len - pos;
    t_uint64 pa;
    if (seg > burst_rem) seg = burst_rem;
    if (seg > page_rem)  seg = page_rem;
    pa = lance_dma_to_pa (dma_addr);
    if (ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
        memcpy ((uint8 *) M + pa, src + pos, seg);
#else
        uint32 k;
        for (k = 0; k < seg; k++)
            WritePB (pa + k, src[pos + k]);
#endif
        if ((pa & ~ALPHA_PAGE_MASK) != last_page) {
            last_page = pa & ~ALPHA_PAGE_MASK;
            alpha_ifetch_invalidate_phys (last_page, ALPHA_PAGE_SIZE);
            }
        }
    pos += seg;
    }
}

static uint8 lance_rdb (uint32 laddr)
{
uint16 w = lance_rd16 (laddr & ~1u);
return (laddr & 1u) ? (uint8) (w >> 8) : (uint8) (w & 0xFFu);
}

static void lance_eval_irq (void)
{
uint16 c0 = lance_csr[0];
uint16 errs = c0 & (LANCE_CSR0_BABL | LANCE_CSR0_CERR | LANCE_CSR0_MISS | LANCE_CSR0_MERR);
uint16 ints = c0 & (errs | LANCE_CSR0_RINT | LANCE_CSR0_TINT | LANCE_CSR0_IDON);
if (errs) c0 |= LANCE_CSR0_ERR;
else      c0 &= ~LANCE_CSR0_ERR;
if (ints) c0 |= LANCE_CSR0_INTR;
else      c0 &= ~LANCE_CSR0_INTR;
lance_csr[0] = c0;
if ((c0 & LANCE_CSR0_INTR) && (c0 & LANCE_CSR0_INEA)) ioasic_sir |= IOASIC_SIR_LANCE;
else                                                  ioasic_sir &= ~IOASIC_SIR_LANCE;
kn15aa_eval_irq ();
}

static void lance_do_init (void)
{
uint32 iadr = (uint32) lance_csr[1] | (((uint32) lance_csr[2] & 0xFFu) << 16);
uint16 w18, w22;
uint32 i;
lance_mode = lance_rd16 (iadr);
for (i = 0; i < 6u; i++) ln_mac[i] = lance_rdb (iadr + 2u + i);
for (i = 0; i < 8u; i++) lance_ladrf[i] = lance_rdb (iadr + 8u + i);
w18 = lance_rd16 (iadr + 18u);
lance_rdra = (uint32) lance_rd16 (iadr + 16u) | (((uint32) (w18 & 0xFFu)) << 16);
lance_rlen = 1u << ((w18 >> 13) & 7u);
w22 = lance_rd16 (iadr + 22u);
lance_tdra = (uint32) lance_rd16 (iadr + 20u) | (((uint32) (w22 & 0xFFu)) << 16);
lance_tlen = 1u << ((w22 >> 13) & 7u);
lance_rx_idx = 0;
lance_tx_idx = 0;
if (ln_attached) {
    ETH_MAC mac_filter[2];
    uint32 n = 0;
    t_bool all_mc = FALSE;
    for (i = 0; i < 8u; i++)
        if (lance_ladrf[i] != 0u) all_mc = TRUE;
    memcpy (mac_filter[n++], ln_mac, sizeof (ETH_MAC));
    eth_filter (&ln_eth, n, mac_filter, all_mc, (lance_mode & 0x8000u) != 0u);
    }
lance_csr[0] &= ~LANCE_CSR0_INIT;
lance_csr[0] |= LANCE_CSR0_IDON;
sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev,
           "LANCE INIT iadr=0x%06X dmaptr=0x%08X mac=%02X:%02X:%02X:%02X:%02X:%02X rdra=0x%06X(%u) tdra=0x%06X(%u) mode=0x%04X\n",
           iadr, lance_dmaptr, ln_mac[0], ln_mac[1], ln_mac[2], ln_mac[3], ln_mac[4], ln_mac[5],
           lance_rdra, lance_rlen, lance_tdra, lance_tlen, lance_mode);
for (i = 0; i < 6u; i++) {
    uint32 da = lance_rdra + i * 8u;
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev,
               "  RMD[%u] da=0x%04X pa=0x%08llX w0=%04X w1=%04X w2=%04X w3=%04X\n",
               i, da, (unsigned long long) lance_host_pa (da),
               lance_rd16 (da), lance_rd16 (da + 2u), lance_rd16 (da + 4u), lance_rd16 (da + 6u));
    }
for (i = 0; i < 4u; i++) {
    uint32 da = lance_tdra + i * 8u;
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev,
               "  TMD[%u] da=0x%04X pa=0x%08llX w0=%04X w1=%04X w2=%04X w3=%04X\n",
               i, da, (unsigned long long) lance_host_pa (da),
               lance_rd16 (da), lance_rd16 (da + 2u), lance_rd16 (da + 4u), lance_rd16 (da + 6u));
    }
lance_eval_irq ();
}

static void lance_deliver_rx (const ETH_PACK *pkt);

static void lance_nfsd_deliver_rx (void *ctx, const uint8 *frame, uint32 flen)
{
ETH_PACK rx_pkt;
uint32 n = (flen > sizeof (rx_pkt.msg)) ? (uint32) sizeof (rx_pkt.msg) : flen;
(void) ctx;
memset (&rx_pkt, 0, sizeof (rx_pkt));
memcpy (rx_pkt.msg, frame, n);
rx_pkt.len = n;
lance_deliver_rx (&rx_pkt);
}

static void ln_wake_poll (void);
static void lance_process_tx (void)
{
static ETH_PACK tx_pkt;
static uint32 tx_flen = 0u;
uint32 guard;
if (!(lance_csr[0] & LANCE_CSR0_TXON) || lance_tlen == 0u) return;
for (guard = 0; guard < lance_tlen; guard++) {
    uint32 da = lance_tdra + (lance_tx_idx * 8u);
    uint16 tmd0 = lance_rd16 (da);
    uint16 tmd1 = lance_rd16 (da + 2u);
    uint16 tmd2 = lance_rd16 (da + 4u);
    uint32 baddr, blen, low12;
    if (!(tmd1 & 0x8000u)) break;                       /* not owned by LANCE */
    if (tmd1 & 0x0200u) {                               /* STP: start new frame */
        memset (&tx_pkt, 0, sizeof (tx_pkt));
        tx_flen = 0u;
        }
    baddr = (uint32) tmd0 | (((uint32) (tmd1 & 0xFFu)) << 16);
    low12 = (uint32) (tmd2 & 0x0FFFu);
    blen = (low12 == 0u) ? 4096u : (4096u - low12);
    {
        uint32 copy_len = blen;
        if (copy_len > (uint32) sizeof (tx_pkt.msg) - tx_flen)
            copy_len = (uint32) sizeof (tx_pkt.msg) - tx_flen;
        if (copy_len > 0u) {
            lance_data_read_buf (baddr, &tx_pkt.msg[tx_flen], copy_len);
            tx_flen += copy_len;
            }
    }
    if (ln_attached && (tmd1 & 0x0100u)) {              /* ENP */
        tx_pkt.len = (tx_flen < ETH_MIN_PACKET) ? ETH_MIN_PACKET : tx_flen;
        sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev,
                   "LANCE TX idx=%u baddr=0x%06X tmd1=0x%04X len=%u et=0x%02X%02X dst=%02X:%02X:%02X:%02X:%02X:%02X\n",
                   lance_tx_idx, baddr, tmd1, tx_pkt.len, tx_pkt.msg[12], tx_pkt.msg[13],
                   tx_pkt.msg[0], tx_pkt.msg[1], tx_pkt.msg[2], tx_pkt.msg[3], tx_pkt.msg[4], tx_pkt.msg[5]);
        if (!alpha_nfsd_handle_tx (tx_pkt.msg, tx_pkt.len, lance_nfsd_deliver_rx, NULL) &&
            !alpha_clip_handle_tx (tx_pkt.msg, tx_pkt.len, lance_nfsd_deliver_rx, NULL))
            eth_write (&ln_eth, &tx_pkt, NULL);
        tx_flen = 0u;
        }
    lance_wr16 (da + 6u, 0u);
    lance_wr16 (da + 2u, (uint16) (tmd1 & ~0x8000u));
    lance_tx_idx = (lance_tx_idx + 1u) % lance_tlen;
    lance_csr[0] |= LANCE_CSR0_TINT;
    }
lance_eval_irq ();
}

static void lance_deliver_rx (const ETH_PACK *pkt)
{
uint32 da, rmd0, rmd1, rmd2, baddr, bsize, low12, rlen;
if (!(lance_csr[0] & LANCE_CSR0_RXON) || lance_rlen == 0u) return;
da = lance_rdra + (lance_rx_idx * 8u);
rmd0 = lance_rd16 (da);
rmd1 = lance_rd16 (da + 2u);
rmd2 = lance_rd16 (da + 4u);
if (!(rmd1 & 0x8000u)) {
    lance_csr[0] |= LANCE_CSR0_MISS;
    lance_eval_irq ();
    return;
    }
baddr = rmd0 | ((rmd1 & 0xFFu) << 16);
low12 = (uint32) (rmd2 & 0x0FFFu);
bsize = (low12 == 0u) ? 4096u : (4096u - low12);
rlen = (pkt->len > sizeof (pkt->msg)) ? (uint32) sizeof (pkt->msg) : pkt->len;
if (bsize < rlen) {
    lance_wr16 (da + 2u, (uint16) ((rmd1 & ~0x8000u) | 0x4000u));
    lance_rx_idx = (lance_rx_idx + 1u) % lance_rlen;
    lance_csr[0] |= LANCE_CSR0_RINT;
    lance_eval_irq ();
    return;
    }
lance_data_write_buf (baddr, pkt->msg, rlen);
sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev,
           "LANCE RX idx=%u baddr=0x%06X rmd1=0x%04X len=%u et=0x%02X%02X\n",
           lance_rx_idx, baddr, rmd1, rlen, pkt->msg[12], pkt->msg[13]);
lance_wr16 (da + 6u, (uint16) (rlen + 4u));             /* mcnt includes CRC */
lance_wr16 (da + 2u, (uint16) ((rmd1 & ~0x8000u) | 0x0300u)); /* STP | ENP */
lance_rx_idx = (lance_rx_idx + 1u) % lance_rlen;
lance_csr[0] |= LANCE_CSR0_RINT;
lance_eval_irq ();
}

static uint32 lance_rd (uint32 reg)
{
if (reg != 0u) return lance_rap;
lance_eval_irq ();
return lance_csr[lance_rap & 3u];
}

static void lance_wr (uint32 reg, uint16 val)
{
if (reg != 0u) {
    lance_rap = val & 3u;
    return;
    }
if ((lance_rap & 3u) == 0u) {
    uint16 c0 = lance_csr[0];
    c0 &= (uint16) ~(val & LANCE_CSR0_W1C);
    if (val & LANCE_CSR0_INEA) c0 |= LANCE_CSR0_INEA;
    else                       c0 &= ~LANCE_CSR0_INEA;
    lance_csr[0] = c0;
    if (val & LANCE_CSR0_STOP) {
        lance_csr[0] = LANCE_CSR0_STOP;
        lance_eval_irq ();
        return;
        }
    if (val & LANCE_CSR0_INIT) lance_do_init ();
    if (val & LANCE_CSR0_STRT) {
        lance_csr[0] &= ~LANCE_CSR0_STOP;
        lance_csr[0] |= (LANCE_CSR0_RXON | LANCE_CSR0_TXON);
        lance_process_tx ();
        ln_wake_poll ();
        }
    if (val & LANCE_CSR0_TDMD) {
        lance_process_tx ();
        ln_wake_poll ();
        }
    lance_eval_irq ();
    }
else {
    lance_csr[lance_rap & 3u] = val;
    }
}

static uint32 ln_poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
static UNIT ln_unit;

static void ln_wake_poll (void)
{
if (!ln_attached || !(lance_csr[0] & LANCE_CSR0_RXON))
    return;
if (alpha_periph_sleep_enabled ()) {
    if (ln_poll_us > ALPHA_SLEEP_NIC_ACTIVE_US)
        ALPHA_SLEEP_TRACE ("LN0 backoff -> active (%uus)", ALPHA_SLEEP_NIC_ACTIVE_US);
    ln_poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
    sim_cancel (&ln_unit);
    sim_activate_after (&ln_unit, ALPHA_SLEEP_NIC_ACTIVE_US);
    }
else {
    sim_activate (&ln_unit, LN_POLL_INTERVAL);
    }
}

static t_stat ln_svc (UNIT *uptr)
{
int cnt = 0;
if (!ln_attached || !(lance_csr[0] & LANCE_CSR0_RXON))
    return SCPE_OK;
while (cnt < 16 && eth_read (&ln_eth, &ln_rx_pkt, NULL) > 0) {
    lance_deliver_rx (&ln_rx_pkt);
    cnt++;
    }
if (alpha_periph_sleep_enabled ()) {
    if (cnt > 0) {
        if (ln_poll_us > ALPHA_SLEEP_NIC_ACTIVE_US)
            ALPHA_SLEEP_TRACE ("LN0 backoff -> active (%uus)", ALPHA_SLEEP_NIC_ACTIVE_US);
        ln_poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
        }
    else {
        uint32 next_us = alpha_sleep_nic_backoff (ln_poll_us);
        if (next_us != ln_poll_us)
            ALPHA_SLEEP_TRACE ("LN0 idle backoff %uus -> %uus", ln_poll_us, next_us);
        ln_poll_us = next_us;
        }
    sim_activate_after (uptr, ln_poll_us);
    }
else {
    sim_activate (uptr, LN_POLL_INTERVAL);
    }
return SCPE_OK;
}

static t_stat ln_attach (UNIT *uptr, CONST char *cptr)
{
t_stat r;
r = eth_open (&ln_eth, cptr, find_dev_from_unit (uptr), 0);
if (r != SCPE_OK) return r;
uptr->filename = (char *) calloc (CBUFSIZE, sizeof (char));
if (uptr->filename == NULL) {
    eth_close (&ln_eth);
    return SCPE_MEM;
    }
strncpy (uptr->filename, cptr, CBUFSIZE - 1);
uptr->flags |= UNIT_ATT;
ln_attached = TRUE;
ln_wake_poll ();
return SCPE_OK;
}

static t_stat ln_detach (UNIT *uptr)
{
if (ln_attached) {
    eth_close (&ln_eth);
    ln_attached = FALSE;
    }
uptr->flags &= ~UNIT_ATT;
free (uptr->filename);
uptr->filename = NULL;
sim_cancel (uptr);
return SCPE_OK;
}

static t_stat ln_reset (DEVICE *dptr)
{
memset (lance_csr, 0, sizeof (lance_csr));
lance_csr[0] = LANCE_CSR0_STOP;
lance_rap = 0;
lance_mode = 0;
lance_rdra = lance_rlen = lance_rx_idx = 0;
lance_tdra = lance_tlen = lance_tx_idx = 0;
ioasic_sir &= ~IOASIC_SIR_LANCE;
ln_poll_us = ALPHA_SLEEP_NIC_ACTIVE_US;
sim_cancel (&dptr->units[0]);
return SCPE_OK;
}

static t_stat ln_show_mac (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "MAC=%02X:%02X:%02X:%02X:%02X:%02X",
         ln_mac[0], ln_mac[1], ln_mac[2], ln_mac[3], ln_mac[4], ln_mac[5]);
return SCPE_OK;
}

static UNIT ln_unit = { UDATA (&ln_svc, UNIT_IDLE | UNIT_ATTABLE, 0) };
static MTAB ln_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, "MAC", NULL, NULL, &ln_show_mac, NULL, "Display MAC address" },
    { 0 }
    };
DEVICE ln_dev = {
    "LN", &ln_unit, NULL, ln_mod, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &ln_reset, NULL, &ln_attach, &ln_detach, NULL, DEV_NET, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* ======================================================================
   3c. Slot 0 PMAGB-BA (HX / SFB, 1280x1024x8 + Bt459 RAMDAC)
   ====================================================================== */

#define CFB_WIDTH           1280u
#define CFB_HEIGHT          1024u
#define CFB_VRAM_SIZE       (2u * 1024u * 1024u)
#define CFB_REFRESH_TICKS   33000

static uint8  cfb_vram[CFB_VRAM_SIZE];
static uint32 cfb_argb[CFB_WIDTH * CFB_HEIGHT];
static uint32 sfb_regs[64];
static uint32 sfb_pmask_oneshot = 0xFFFFFFFFu;
static uint8  sfb_copy_buf[32];
static uint8  sfb_copy_res[8];
static uint8  sfb_copy_phase = 0u;
static int32  sfb_bres_err = 0;
static uint32 sfb_bres_rem = 0u;
static uint8  bt459_addr_lo = 0, bt459_addr_hi = 0, bt459_rgb_idx = 0;
static uint8  bt459_cmap[256][3];
static uint8  bt459_regs[2048];
static t_bool cfb_enabled = TRUE;
static t_bool cfb_window_en = FALSE;
#define CFB_FS_RETRY1_MS        500u
#define CFB_FS_RETRY2_MS        1000u

static t_bool cfb_fullscreen_wanted = FALSE;
static _Atomic int cfb_stretch_wanted = 0;
static uint32 cfb_fs_retry_base_ms = 0u;
static uint32 cfb_fs_retry_stage = 0u;   /* 0=idle, 1=wait +500ms, 2=wait +1000ms */
static ALPHA_FB_HOTKEY cfb_fb_hotkey;

int cfb_get_stretch (void)
{
return atomic_load_explicit (&cfb_stretch_wanted, memory_order_acquire);
}
static t_bool cfb_vid_open = FALSE;
static t_bool cfb_dirty = FALSE;
static t_bool cfb_vram_written = FALSE;
static t_bool cfb_splash_active = FALSE;

/* [PMAGB-BA] DEC Smart Frame Buffer (SFB/HX) 8-bpp raster-op pixel write */
static void cfb_sfb_write_px (uint32 foff, uint8 src, uint8 pm, uint8 rop)
{
uint8 dst, out;
if (foff >= CFB_VRAM_SIZE)
    return;
dst = cfb_vram[foff];
switch (rop & 0x0Fu) {
    case 0x0u: out = 0x00u; break;
    case 0x1u: out = (uint8) (src & dst); break;
    case 0x2u: out = (uint8) (src & ~dst); break;
    case 0x3u: out = src; break;
    case 0x4u: out = (uint8) (~src & dst); break;
    case 0x5u: out = dst; break;
    case 0x6u: out = (uint8) (src ^ dst); break;
    case 0x7u: out = (uint8) (src | dst); break;
    case 0x8u: out = (uint8) ~(src | dst); break;
    case 0x9u: out = (uint8) ~(src ^ dst); break;
    case 0xAu: out = (uint8) ~dst; break;
    case 0xBu: out = (uint8) (src | ~dst); break;
    case 0xCu: out = (uint8) ~src; break;
    case 0xDu: out = (uint8) (~src | dst); break;
    case 0xEu: out = (uint8) ~(src & dst); break;
    default:   out = 0xFFu; break;
    }
cfb_vram[foff] = (uint8) ((dst & ~pm) | (out & pm));
cfb_vram_written = TRUE;
}

static void cfb_sfb_draw_line (uint32 mask16)
{
uint32 b1 = sfb_regs[0x10u];                            /* +0x40 BRES1 */
uint32 b2 = sfb_regs[0x11u];                            /* +0x44 BRES2 */
int32 a1 = (int16) (b1 >> 16);
int32 e1 = (int32) (b1 & 0xFFFFu);
int32 a2 = (int16) (b2 >> 16);
int32 e2 = (int32) (b2 & 0xFFFFu);
uint8 rop = (uint8) (sfb_regs[0x0Du] & 0x0Fu);
uint8 pm  = (uint8) (sfb_regs[0x0Au] & 0xFFu);
uint8 fg  = (uint8) (sfb_regs[0x08u] & 0xFFu);
uint8 bg  = (uint8) (sfb_regs[0x09u] & 0xFFu);
t_bool opaque = ((sfb_regs[0x0Cu] & 0x0Fu) == 0x02u);
uint32 cnt = (sfb_bres_rem > 16u) ? 16u : sfb_bres_rem;
uint32 addr = sfb_regs[0x0Fu];
uint32 i;
if (cnt == 0u)
    return;
sfb_bres_rem -= cnt;
for (i = 0; i < cnt; i++) {
    if ((sfb_pmask_oneshot >> (i & 31u)) & 1u) {
        if ((mask16 >> (i & 15u)) & 1u)
            cfb_sfb_write_px (addr, fg, pm, rop);
        else if (opaque)
            cfb_sfb_write_px (addr, bg, pm, rop);
        }
    if (sfb_bres_err < 0) {
        sfb_bres_err += e1;
        addr = (uint32) ((int32) addr + a1);
        }
    else {
        sfb_bres_err -= e2;
        addr = (uint32) ((int32) addr + a2);
        }
    }
sfb_regs[0x0Fu] = addr;
sfb_pmask_oneshot = 0xFFFFFFFFu;
cfb_dirty = TRUE;
}

static void cfb_sfb_vram_wr32 (uint32 foff, uint32 val, uint32 nb)
{
uint32 mode = sfb_regs[0x0Cu] & 0x0Fu;                  /* +0x30 MODE */
uint8  rop  = (uint8) (sfb_regs[0x0Du] & 0x0Fu);        /* +0x34 ROP */
uint32 pm32 = sfb_regs[0x0Au];                          /* +0x28 PLANEMASK */
uint32 fg32 = sfb_regs[0x08u];                          /* +0x20 FOREGROUND */
uint32 bg32 = sfb_regs[0x09u];                          /* +0x24 BACKGROUND */
if (mode == 0x00u) {                                    /* SIMPLE */
    uint32 pmo = (nb >= 4u) ? sfb_pmask_oneshot : 0xFFFFFFFFu;
    uint32 i;
    if (nb >= 4u)
        sfb_pmask_oneshot = 0xFFFFFFFFu;
    for (i = 0; i < nb; i++) {
        if ((pmo >> i) & 1u) {
            uint8 pm = (uint8) ((pm32 >> (((foff + i) & 3u) * 8u)) & 0xFFu);
            cfb_sfb_write_px (foff + i, (uint8) ((val >> (i * 8u)) & 0xFFu), pm, rop);
            }
        }
    }
else if (mode == 0x01u || mode == 0x05u) {              /* OPAQUE / TRANSPARENT STIPPLE */
    uint32 base = foff & ~3u;
    uint32 bits = val & sfb_pmask_oneshot;
    uint32 i;
    sfb_pmask_oneshot = 0xFFFFFFFFu;
    for (i = 0; i < 32u; i++) {
        uint32 lane = ((base + i) & 3u) * 8u;
        uint8 pm = (uint8) ((pm32 >> lane) & 0xFFu);
        if ((bits >> i) & 1u)
            cfb_sfb_write_px (base + i, (uint8) ((fg32 >> lane) & 0xFFu), pm, rop);
        else if (mode == 0x01u)
            cfb_sfb_write_px (base + i, (uint8) ((bg32 >> lane) & 0xFFu), pm, rop);
        }
    }
else if (mode == 0x02u || mode == 0x06u) {              /* OPAQUE / TRANSPARENT LINE */
    sfb_regs[0x0Fu] = foff;
    cfb_sfb_draw_line (val & 0xFFFFu);
    }
else if (mode == 0x07u) {                               /* COPY */
    if (sfb_copy_phase == 0u) {
        uint32 sbase = foff & ~7u;
        if (sbase + 32u <= CFB_VRAM_SIZE)
            memcpy (sfb_copy_buf, &cfb_vram[sbase], 32u);
        sfb_copy_phase = 1u;
        }
    else {
        uint32 dbase = foff & ~3u;
        uint32 mask = val & sfb_pmask_oneshot;
        int32 shift = (int32) (sfb_regs[0x0Eu] & 0x0Fu);
        uint32 i;
        if (shift & 8) shift -= 16;
        sfb_copy_phase = 0u;
        sfb_pmask_oneshot = 0xFFFFFFFFu;
        for (i = 0; i < 32u; i++) {
            if ((mask >> i) & 1u) {
                uint8 pm = (uint8) ((pm32 >> (((dbase + i) & 3u) * 8u)) & 0xFFu);
                uint8 px;
                if (shift > 0 && shift <= 7)
                    px = (i < (uint32) shift) ? sfb_copy_res[8u - (uint32) shift + i]
                                              : sfb_copy_buf[i - (uint32) shift];
                else if (shift < 0 && shift >= -7) {
                    uint32 k = (uint32) (-shift);
                    px = (i + k < 32u) ? sfb_copy_buf[i + k] : sfb_copy_res[i + k - 32u];
                    }
                else
                    px = sfb_copy_buf[i];
                cfb_sfb_write_px (dbase + i, px, pm, rop);
                }
            }
        if (shift >= 0) memcpy (sfb_copy_res, &sfb_copy_buf[24], 8u);
        else            memcpy (sfb_copy_res, sfb_copy_buf, 8u);
        }
    }
else {
    uint32 i;
    for (i = 0; i < nb; i++) {
        uint8 pm = (uint8) ((pm32 >> (((foff + i) & 3u) * 8u)) & 0xFFu);
        cfb_sfb_write_px (foff + i, (uint8) ((val >> (i * 8u)) & 0xFFu), pm, rop);
        }
    }
cfb_dirty = TRUE;
}

static void cfb_sfb_reg_wr (uint32 ridx, uint32 val)
{
ridx &= 63u;
sfb_regs[ridx] = val;
if (ridx == 0x0Bu) {                                    /* +0x2C PIXELMASK (one-shot) */
    sfb_pmask_oneshot = val;
    }
else if (ridx == 0x0Cu) {                               /* +0x30 MODE */
    sfb_copy_phase = 0u;
    }
else if (ridx == 0x12u) {                               /* +0x48 BRES3 */
    sfb_bres_err = (int32) val >> 15;
    sfb_bres_rem = ((val & 0xFu) == 0u) ? 16u : (val & 0xFu);
    }
else if (ridx == 0x13u) {                               /* +0x4C BCONT */
    cfb_sfb_draw_line (val & 0xFFFFu);
    }
else if (ridx == 0x15u) {                               /* +0x54 START */
    cfb_sfb_vram_wr32 (sfb_regs[0x0Fu], val, 4u);
    }
else if (ridx == 0x1Du) {                               /* +0x74 SFB_ASIC_ENABLE_INTR */
    cfb_irq = FALSE;
    kn15aa_eval_irq ();
    }
}

static uint32 cfb_rom_rd (uint32 off)
{
static const uint8 hdr[36] = {
    0x01, 0x04, 0x01, 0x08, 0x55, 0x00, 0xAA, 0xFF,     /* width=1,stride=4,size=1,slot=8,pat */
    'V','5','.','3',' ',' ',' ',' ',                    /* rev */
    'D','E','C',' ',' ',' ',' ',' ',                    /* vendor */
    'P','M','A','G','B','-','B','A',                    /* module */
    0x00, 0x00, 0x00, 0x00                              /* host bus = TC */
    };
if (off >= 0x3C03E0u && off < 0x3C0470u) {
    uint32 idx = (off - 0x3C03E0u) >> 2;
    return (idx < sizeof (hdr)) ? hdr[idx] : 0u;
    }
if (off >= 0x3803E0u && off < 0x380470u) {
    uint32 idx = (off - 0x3803E0u) >> 2;
    return (idx < sizeof (hdr)) ? hdr[idx] : 0u;
    }
if (off >= 0x0003E0u && off < 0x000470u) {
    uint32 idx = (off - 0x0003E0u) >> 2;
    return (idx < sizeof (hdr)) ? hdr[idx] : 0u;
    }
return 0u;
}

static uint32 bt459_rd (uint32 reg)
{
uint32 addr = ((uint32) bt459_addr_hi << 8) | bt459_addr_lo;
switch (reg & 3u) {
    case 0u: return bt459_addr_lo;
    case 1u: return bt459_addr_hi;
    case 2u: {
        uint8 v = (addr < sizeof (bt459_regs)) ? bt459_regs[addr] : 0u;
        addr = (addr + 1u) & 0xFFFFu;
        bt459_addr_lo = (uint8) (addr & 0xFFu);
        bt459_addr_hi = (uint8) (addr >> 8);
        return v;
        }
    case 3u: {
        uint8 v = bt459_cmap[addr & 0xFFu][bt459_rgb_idx];
        if (++bt459_rgb_idx >= 3u) {
            bt459_rgb_idx = 0;
            addr = (addr + 1u) & 0xFFFFu;
            bt459_addr_lo = (uint8) (addr & 0xFFu);
            bt459_addr_hi = (uint8) (addr >> 8);
            }
        return v;
        }
    default: return 0u;
    }
}

static void bt459_wr (uint32 reg, uint8 val)
{
uint32 addr = ((uint32) bt459_addr_hi << 8) | bt459_addr_lo;
switch (reg & 3u) {
    case 0u: bt459_addr_lo = val; bt459_rgb_idx = 0; break;
    case 1u: bt459_addr_hi = val; bt459_rgb_idx = 0; break;
    case 2u:
        if (addr < sizeof (bt459_regs)) bt459_regs[addr] = val;
        addr = (addr + 1u) & 0xFFFFu;
        bt459_addr_lo = (uint8) (addr & 0xFFu);
        bt459_addr_hi = (uint8) (addr >> 8);
        break;
    case 3u:
        bt459_cmap[addr & 0xFFu][bt459_rgb_idx] = val;
        cfb_dirty = TRUE;
        if (++bt459_rgb_idx >= 3u) {
            bt459_rgb_idx = 0;
            addr = (addr + 1u) & 0xFFFFu;
            bt459_addr_lo = (uint8) (addr & 0xFFu);
            bt459_addr_hi = (uint8) (addr >> 8);
            }
        break;
    default:
        break;
    }
}

static t_stat cfb_svc (UNIT *uptr);
static t_stat cfb_reset (DEVICE *dptr);
static t_stat cfb_set_en (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat cfb_show_en (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat cfb_set_win (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat cfb_show_win (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat cfb_set_fullscreen (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat cfb_show_fullscreen (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat cfb_set_stretch (UNIT *uptr, int32 val, CONST char *cptr, void *desc);
static t_stat cfb_show_stretch (FILE *st, UNIT *uptr, int32 val, CONST void *desc);
static t_stat cfb_set_dump (UNIT *uptr, int32 val, CONST char *cptr, void *desc);

static UNIT cfb_unit = { UDATA (&cfb_svc, UNIT_IDLE, 0) };
static MTAB cfb_mod[] = {
    { MTAB_XTD | MTAB_VDV, 1, NULL, "ENABLE",   &cfb_set_en,   NULL,         NULL, "Enable PMAG-BA CFB in slot 0" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "DISABLE",  &cfb_set_en,   NULL,         NULL, "Disable PMAG-BA CFB in slot 0" },
    { MTAB_XTD | MTAB_VDV, 0, "CFB", NULL,      NULL,          &cfb_show_en, NULL, "Display CFB status" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "WINDOW",   &cfb_set_win,  NULL,         NULL, "Open SDL framebuffer window" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOWINDOW", &cfb_set_win,  NULL,         NULL, "Close SDL framebuffer window" },
    { MTAB_XTD | MTAB_VDV, 0, "WINDOW", NULL,   NULL,          &cfb_show_win, NULL, "Display SDL window status" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "FULLSCREEN",   &cfb_set_fullscreen, NULL, NULL, "Enable native fullscreen mode" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOFULLSCREEN", &cfb_set_fullscreen, NULL, NULL, "Disable native fullscreen mode" },
    { MTAB_XTD | MTAB_VDV, 0, "FULLSCREEN", NULL,   NULL, &cfb_show_fullscreen, NULL, "Display fullscreen state" },
    { MTAB_XTD | MTAB_VDV, 1, NULL, "STRETCH",      &cfb_set_stretch, NULL, NULL, "Stretch image to fill window/screen" },
    { MTAB_XTD | MTAB_VDV, 0, NULL, "NOSTRETCH",    &cfb_set_stretch, NULL, NULL, "Preserve aspect ratio (default)" },
    { MTAB_XTD | MTAB_VDV, 0, "STRETCH", NULL,      NULL, &cfb_show_stretch, NULL, "Display stretch-to-fill state" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, NULL, "DUMP", &cfb_set_dump, NULL, NULL, "Dump PMAGB-BA framebuffer to PPM" },
    { 0 }
    };
DEVICE cfb_dev = {
    "CFB", &cfb_unit, NULL, cfb_mod, 1, 16, 20, 1, 16, 8,
    NULL, NULL, &cfb_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

static t_stat cfb_set_en (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
cfb_enabled = (val != 0);
return SCPE_OK;
}

static t_stat cfb_show_en (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "%s", cfb_enabled ? "PMAGB-BA (1280x1024x8 SFB) enabled" : "disabled");
return SCPE_OK;
}

static t_stat cfb_set_win (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
cfb_window_en = (val != 0);
if (!cfb_window_en && cfb_vid_open) {
    vid_close ();
    cfb_vid_open = FALSE;
    cfb_fs_retry_stage = 0u;
    alpha_fb_hotkey_reset (&cfb_fb_hotkey);
    }
return SCPE_OK;
}

static t_stat cfb_show_win (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "%s", cfb_window_en ? "enabled" : "disabled");
return SCPE_OK;
}

static t_stat cfb_set_fullscreen (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
(void) uptr; (void) cptr; (void) desc;
cfb_fullscreen_wanted = (val != 0);
cfb_fs_retry_stage = 0u;
#ifdef USE_SIM_VIDEO
if (cfb_vid_open)
    vid_set_fullscreen (cfb_fullscreen_wanted);
alpha_macos_menu_set_fullscreen (cfb_fullscreen_wanted ? 1 : 0);
#endif
return SCPE_OK;
}

static t_stat cfb_show_fullscreen (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
(void) uptr; (void) val; (void) desc;
fprintf (st, "fullscreen=%s", cfb_fullscreen_wanted ? "ON" : "OFF");
return SCPE_OK;
}

#ifdef USE_SIM_VIDEO
static void cfb_open_window (void);
#endif

static t_stat cfb_set_stretch (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
int want = (val != 0) ? 1 : 0;
int prev;
(void) uptr; (void) cptr; (void) desc;
prev = atomic_exchange_explicit (&cfb_stretch_wanted, want, memory_order_acq_rel);
#ifdef USE_SIM_VIDEO
if (cfb_vid_open && prev != want) {
    if (cfb_fs_retry_stage == 0u)
        cfb_fullscreen_wanted = vid_is_fullscreen () ? TRUE : FALSE;
    vid_close ();
    cfb_vid_open = FALSE;
    if (cfb_window_en)
        cfb_open_window ();
    }
#else
(void) prev;
#endif
return SCPE_OK;
}

static t_stat cfb_show_stretch (FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
t_bool on = atomic_load_explicit (&cfb_stretch_wanted, memory_order_acquire) ? TRUE : FALSE;
(void) uptr; (void) val; (void) desc;
fprintf (st, "stretch=%s", on ? "ON" : "OFF");
return SCPE_OK;
}

static t_stat cfb_set_dump (UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
FILE *fp;
uint32 nonblack = 0, vram_nz = 0;
uint8 row[CFB_WIDTH * 3u];
uint32 y, x;
(void) uptr; (void) val; (void) desc;
if (!cptr || !*cptr)
    return SCPE_ARG;
fp = fopen (cptr, "wb");
if (!fp)
    return SCPE_OPENERR;
fprintf (fp, "P6\n%u %u\n255\n", CFB_WIDTH, CFB_HEIGHT);
for (y = 0; y < CFB_HEIGHT; y++) {
    for (x = 0; x < CFB_WIDTH; x++) {
        uint8 idx = cfb_vram[y * CFB_WIDTH + x];
        uint8 r = bt459_cmap[idx][0];
        uint8 g = bt459_cmap[idx][1];
        uint8 b = bt459_cmap[idx][2];
        row[x * 3u + 0u] = r;
        row[x * 3u + 1u] = g;
        row[x * 3u + 2u] = b;
        if (idx) vram_nz++;
        if (r || g || b)
            nonblack++;
        }
    fwrite (row, 1u, sizeof (row), fp);
    }
fclose (fp);
sim_printf ("[CFB] Dumped %ux%u PPM to %s (nonblack=%u vram_nz=%u cmap0=%02X%02X%02X cmap1=%02X%02X%02X mode=%u)\n",
            CFB_WIDTH, CFB_HEIGHT, cptr, nonblack, vram_nz,
            bt459_cmap[0][0], bt459_cmap[0][1], bt459_cmap[0][2],
            bt459_cmap[1][0], bt459_cmap[1][1], bt459_cmap[1][2],
            sfb_regs[0x0Cu] & 0x0Fu);
return SCPE_OK;
}

#ifdef USE_SIM_VIDEO
extern t_stat alpha_menu_attach_unit (const char *unit_name, const char *path, t_bool ro);
extern t_stat alpha_menu_detach_unit (const char *unit_name);

static _Atomic int cfb_close_req = 0;

static void cfb_quit_callback (void)
{
atomic_store_explicit (&cfb_close_req, 1, memory_order_release);
stop_cpu = 1;
alpha_smp_wake_all_idle ();
}

#define CFB_PASTE_MAX           4096u
#define LK401_KEY_UP            0xB3u
#define LK401_KEY_SHIFT         0xAEu
#define LK401_KEY_RET           0xBDu
#define LK401_KEY_TAB           0xBEu
static char   cfb_paste_buf[CFB_PASTE_MAX];
static uint32 cfb_paste_head = 0u;
static uint32 cfb_paste_len = 0u;
static t_bool cfb_paste_skip_lf = FALSE;

static void cfb_paste_clear (void)
{
cfb_paste_head = 0u;
cfb_paste_len = 0u;
cfb_paste_skip_lf = FALSE;
}

static void cfb_paste_enqueue (const char *text)
{
size_t n;
if (!text || !text[0])
    return;
n = strlen (text);
if (n > CFB_PASTE_MAX)
    n = CFB_PASTE_MAX;
memcpy (cfb_paste_buf, text, n);
cfb_paste_head = 0u;
cfb_paste_len = (uint32) n;
cfb_paste_skip_lf = FALSE;
}

static void cfb_paste_from_host (void)
{
char *text = alpha_clip_get_host_utf8 ();
if (text) {
    cfb_paste_enqueue (text);
    free (text);
    }
}

/* [LK201] DEC LK201/LK401 keycodes matching MIPS/mips_lk201.c. */
static t_bool ascii_to_lk401 (unsigned char ch, uint8 *code, t_bool *need_shift)
{
*need_shift = FALSE;
if (ch >= 'a' && ch <= 'z') {
    static const uint8 alpha_codes[26] = {
        0xC2u, 0xD9u, 0xCEu, 0xCDu, 0xCCu, 0xD2u, 0xD8u, 0xDDu, 0xE6u,
        0xE2u, 0xE7u, 0xECu, 0xE3u, 0xDEu, 0xEBu, 0xF0u, 0xC1u, 0xD1u,
        0xC7u, 0xD7u, 0xE1u, 0xD3u, 0xC6u, 0xC8u, 0xDCu, 0xC3u
        };
    *code = alpha_codes[ch - 'a'];
    return TRUE;
    }
if (ch >= 'A' && ch <= 'Z') {
    (void) ascii_to_lk401 ((unsigned char) (ch - 'A' + 'a'), code, need_shift);
    *need_shift = TRUE;
    return TRUE;
    }
switch (ch) {
    case '1': *code = 0xC0u; return TRUE;
    case '2': *code = 0xC5u; return TRUE;
    case '3': *code = 0xCBu; return TRUE;
    case '4': *code = 0xD0u; return TRUE;
    case '5': *code = 0xD6u; return TRUE;
    case '6': *code = 0xDBu; return TRUE;
    case '7': *code = 0xE0u; return TRUE;
    case '8': *code = 0xE5u; return TRUE;
    case '9': *code = 0xEAu; return TRUE;
    case '0': *code = 0xEFu; return TRUE;
    case '!': *code = 0xC0u; *need_shift = TRUE; return TRUE;
    case '@': *code = 0xC5u; *need_shift = TRUE; return TRUE;
    case '#': *code = 0xCBu; *need_shift = TRUE; return TRUE;
    case '$': *code = 0xD0u; *need_shift = TRUE; return TRUE;
    case '%': *code = 0xD6u; *need_shift = TRUE; return TRUE;
    case '^': *code = 0xDBu; *need_shift = TRUE; return TRUE;
    case '&': *code = 0xE0u; *need_shift = TRUE; return TRUE;
    case '*': *code = 0xE5u; *need_shift = TRUE; return TRUE;
    case '(': *code = 0xEAu; *need_shift = TRUE; return TRUE;
    case ')': *code = 0xEFu; *need_shift = TRUE; return TRUE;
    case '-': *code = 0xF9u; return TRUE;
    case '_': *code = 0xF9u; *need_shift = TRUE; return TRUE;
    case '=': *code = 0xF5u; return TRUE;
    case '+': *code = 0xF5u; *need_shift = TRUE; return TRUE;
    case '[': *code = 0xFAu; return TRUE;
    case '{': *code = 0xFAu; *need_shift = TRUE; return TRUE;
    case ']': *code = 0xF6u; return TRUE;
    case '}': *code = 0xF6u; *need_shift = TRUE; return TRUE;
    case ';': *code = 0xF2u; return TRUE;
    case ':': *code = 0xF2u; *need_shift = TRUE; return TRUE;
    case '\'': *code = 0xFBu; return TRUE;
    case '"': *code = 0xFBu; *need_shift = TRUE; return TRUE;
    case ',': *code = 0xE8u; return TRUE;
    case '<': *code = 0xE8u; *need_shift = TRUE; return TRUE;
    case '.': *code = 0xEDu; return TRUE;
    case '>': *code = 0xEDu; *need_shift = TRUE; return TRUE;
    case '/': *code = 0xF3u; return TRUE;
    case '?': *code = 0xF3u; *need_shift = TRUE; return TRUE;
    case '\\': *code = 0xF7u; return TRUE;
    case '|': *code = 0xF7u; *need_shift = TRUE; return TRUE;
    case '`': *code = 0xBFu; return TRUE;
    case '~': *code = 0xBFu; *need_shift = TRUE; return TRUE;
    case ' ': *code = 0xD4u; return TRUE;
    case '\t': *code = LK401_KEY_TAB; return TRUE;
    case '\r':
    case '\n': *code = LK401_KEY_RET; return TRUE;
    default: return FALSE;
    }
}

static void scc0_kbd_push (uint8 b)
{
if (scc_ch[0].rbr_cnt < 16u) {
    scc_ch[0].rbr[scc_ch[0].rbr_tail] = b;
    scc_ch[0].rbr_tail = (scc_ch[0].rbr_tail + 1u) & 15u;
    scc_ch[0].rbr_cnt++;
    ioasic_sir |= scc_ch[0].sir_bit;
    kn15aa_eval_irq ();
    }
}

static void cfb_paste_tick (void)
{
while (cfb_paste_head < cfb_paste_len) {
    unsigned char ch;
    uint8 code = 0u;
    t_bool need_shift = FALSE;
    if (scc_ch[0].rbr_cnt > 12u)
        return;
    ch = (unsigned char) cfb_paste_buf[cfb_paste_head++];
    if (cfb_paste_skip_lf) {
        cfb_paste_skip_lf = FALSE;
        if (ch == '\n')
            continue;
        }
    if (ch == '\r')
        cfb_paste_skip_lf = TRUE;
    if (!ascii_to_lk401 (ch, &code, &need_shift))
        continue;
    if (need_shift)
        scc0_kbd_push (LK401_KEY_SHIFT);
    scc0_kbd_push (code);
    scc0_kbd_push (LK401_KEY_UP);
    return;
    }
}

void cfb_service_close (void)
{
if (atomic_exchange_explicit (&cfb_close_req, 0, memory_order_acq_rel)) {
    if (cfb_vid_open) {
        vid_close ();
        cfb_vid_open = FALSE;
        cfb_fs_retry_stage = 0u;
        cfb_fullscreen_wanted = FALSE;
        alpha_fb_hotkey_reset (&cfb_fb_hotkey);
        cfb_paste_clear ();
        }
    cfb_window_en = FALSE;
    sim_printf ("\r\n[CFB] Window closed; broke to sim>\r\n");
    stop_cpu = 1;
    }
}

static void cfb_install_macos_menu (void)
{
AlphaMenuConfig cfg;
memset (&cfg, 0, sizeof (cfg));
cfg.default_png_name = "dec3000-screenshot.png";
cfg.cd_label = "DKA4";
cfg.has_break = 1;
cfg.has_cd = 1;
cfg.has_hostfs = 1;
alpha_macos_menu_install (&cfg);
}

static void cfb_poll_macos_menu (void)
{
AlphaMenuAction act = ALPHA_MENU_NONE;
char path[1024];
while (alpha_macos_menu_pop (&act, path, sizeof (path))) {
    switch (act) {
        case ALPHA_MENU_SEND_BREAK:
            sim_printf ("\r\n[CFB] Break requested; broke to sim>\r\n");
            stop_cpu = 1;
            alpha_smp_wake_all_idle ();
            break;
        case ALPHA_MENU_MOUNT_CD: {
            t_stat st = alpha_menu_attach_unit ("DKA4", path, TRUE);
            sim_printf ("\r\n[Media] Mount DKA4 (-R) '%s': %s\r\n", path, sim_error_text (st));
            break;
            }
        case ALPHA_MENU_EJECT_CD: {
            t_stat st = alpha_menu_detach_unit ("DKA4");
            sim_printf ("\r\n[Media] Eject DKA4: %s\r\n", sim_error_text (st));
            break;
            }
        case ALPHA_MENU_SET_HOSTFS: {
            t_stat st = alpha_menu_attach_unit ("HOSTFS", path, FALSE);
            sim_printf ("\r\n[Media] HostFS '%s': %s\r\n", path, sim_error_text (st));
            break;
            }
        case ALPHA_MENU_DETACH_HOSTFS: {
            t_stat st = alpha_menu_detach_unit ("HOSTFS");
            sim_printf ("\r\n[Media] Detach HostFS: %s\r\n", sim_error_text (st));
            break;
            }
        case ALPHA_MENU_SCREENSHOT:
            if (alpha_macos_save_png (path, cfb_argb, CFB_WIDTH, CFB_HEIGHT) == 0)
                sim_printf ("\r\n[CFB] Saved PNG screenshot: %s (%ux%u)\r\n", path, CFB_WIDTH, CFB_HEIGHT);
            else
                sim_printf ("\r\n[CFB] Failed to save PNG screenshot: %s\r\n", path);
            break;
        case ALPHA_MENU_TOGGLE_FULLSCREEN: {
            t_bool next = !vid_is_fullscreen ();
            cfb_fullscreen_wanted = next;
            cfb_fs_retry_stage = 0u;
            vid_set_fullscreen (next);
            alpha_macos_menu_set_fullscreen (next ? 1 : 0);
            break;
            }
        case ALPHA_MENU_TOGGLE_STRETCH: {
            int next = atomic_load_explicit (&cfb_stretch_wanted, memory_order_acquire) ? 0 : 1;
            atomic_store_explicit (&cfb_stretch_wanted, next, memory_order_release);
            if (cfb_vid_open) {
                if (cfb_fs_retry_stage == 0u)
                    cfb_fullscreen_wanted = vid_is_fullscreen () ? TRUE : FALSE;
                vid_close ();
                cfb_vid_open = FALSE;
                }
            break;
            }
        case ALPHA_MENU_PASTE:
            cfb_paste_from_host ();
            break;
        case ALPHA_MENU_BREAK:
            sim_printf ("\r\n[CFB] Break to sim>\r\n");
            stop_cpu = 1;
            alpha_smp_wake_all_idle ();
            break;
        default:
            break;
        }
    }
}
#endif

#ifdef USE_SIM_VIDEO
/* Paint Dark Console (#0B0F19) boot splash with 8-bit Interlocking S-Diamond
 * (STYLE_GUIDE.md §2.0). Yields cleanly the moment the guest writes VRAM.
 */
static void cfb_draw_boot_splash (void)
{
uint32 i, x, y;
const uint32 bg = 0xFF0B0F19u;                          /* Dark Console #0B0F19 */
const uint32 accent = 0xFF8A1538u;                      /* DEC Burgundy #8A1538 */
const uint32 lx = 48u, ly = 48u;
const uint32 npx = CFB_WIDTH * CFB_HEIGHT;
for (i = 0; i < npx; i++)
    cfb_argb[i] = bg;
for (y = 0; y < ALPHA_LOGO_8BIT_H; y++) {
    uint32 *dst = &cfb_argb[(ly + y) * CFB_WIDTH + lx];
    for (x = 0; x < ALPHA_LOGO_8BIT_W; x++) {
        uint8 idx = alpha_logo_8bit_px[y * ALPHA_LOGO_8BIT_W + x];
        if (idx != 0u && idx < ALPHA_LOGO_8BIT_PAL_SIZE) {
            dst[x] = 0xFF000000u |
                     ((uint32) alpha_logo_8bit_pal[idx][0] << 16) |
                     ((uint32) alpha_logo_8bit_pal[idx][1] << 8)  |
                     ((uint32) alpha_logo_8bit_pal[idx][2]);
            }
        }
    }
for (x = 48u; x < CFB_WIDTH - 48u; x++) {
    uint32 ry = ly + ALPHA_LOGO_8BIT_H + 16u;
    cfb_argb[ry * CFB_WIDTH + x] = accent;
    cfb_argb[(ry + 1u) * CFB_WIDTH + x] = accent;
    }
vid_draw (0, 0, (int32) CFB_WIDTH, (int32) CFB_HEIGHT, cfb_argb);
vid_refresh ();
cfb_splash_active = TRUE;
}

static void cfb_open_window (void)
{
int flags = SIM_VID_RESIZABLE;
#if defined(HAVE_LIBSDL)
if (getenv ("SDL_RENDER_SCALE_QUALITY") == NULL)
    (void) SDL_SetHint (SDL_HINT_RENDER_SCALE_QUALITY, "linear");
#endif
if (atomic_load_explicit (&cfb_stretch_wanted, memory_order_acquire))
    flags |= SIM_VID_IGNORE_VBAR;
if (vid_open (&cfb_dev, "simh-ng: DEC 3000 (OpenSRM / PMAGB-BA)", CFB_WIDTH, CFB_HEIGHT, flags) == SCPE_OK) {
    cfb_vid_open = TRUE;
    cfb_dirty = TRUE;
    vid_register_quit_callback (cfb_quit_callback);
    cfb_install_macos_menu ();
    if (cfb_fullscreen_wanted) {
        vid_set_fullscreen (TRUE);
        cfb_fs_retry_base_ms = sim_os_msec ();
        cfb_fs_retry_stage = 1u;
        }
    else {
        cfb_fs_retry_stage = 0u;
        }
    alpha_macos_menu_set_fullscreen (cfb_fullscreen_wanted ? 1 : 0);
    if (!cfb_vram_written)
        cfb_draw_boot_splash ();
    }
}
#endif

static t_stat cfb_svc (UNIT *uptr)
{
static uint32 cfb_last_active_ms = 0u;
static uint32 cfb_poll_us = ALPHA_SLEEP_FB_ACTIVE_US;
t_bool input_ev = FALSE;
t_bool work_done = FALSE;
uint32 i;
#ifdef USE_SIM_VIDEO
cfb_service_close ();
if (stop_cpu)
    return SCPE_OK;
#endif
if (!cfb_enabled) return SCPE_OK;
/*
 * NOTE: kn15aa_imr is active-low (bit 0 == 0 enables TC slot 0). Keep VBLANK
 * IRQ gated off here: even with 0x080000..0x0BFFFF, 0x100074 (ENABLE_INTR),
 * and 0x180000..0x1BFFFF wired to clear cfb_irq, OpenVMS 7.3 SYS$GYCDRIVER
 * still hits an uncleared IPL=0x15 storm during site-specific startup.
 */
if (0 && !cfb_irq && (sfb_regs[0x1Du] & 1u) != 0u && (kn15aa_imr & 0x001u) == 0u) {
    cfb_irq = TRUE;
    kn15aa_eval_irq ();
    }
#ifdef USE_SIM_VIDEO
if (cfb_window_en && !cfb_vid_open)
    cfb_open_window ();
if (cfb_vid_open && cfb_fs_retry_stage != 0u) {
    if (!cfb_fullscreen_wanted) {
        cfb_fs_retry_stage = 0u;
        }
    else {
        uint32 elapsed = (uint32) (sim_os_msec () - cfb_fs_retry_base_ms);
        if (cfb_fs_retry_stage == 1u && elapsed >= CFB_FS_RETRY1_MS) {
            if (!vid_is_fullscreen ())
                vid_set_fullscreen (TRUE);
            cfb_fs_retry_stage = 2u;
            }
        else if (cfb_fs_retry_stage == 2u && elapsed >= CFB_FS_RETRY2_MS) {
            if (!vid_is_fullscreen ())
                vid_set_fullscreen (TRUE);
            cfb_fs_retry_stage = 0u;
            }
        }
    }
if (cfb_vid_open) {
    SIM_KEY_EVENT kev;
    while (vid_poll_kb (&kev) == SCPE_OK) {
        t_bool toggle_fs = FALSE;
        t_bool do_paste = FALSE;
        input_ev = TRUE;
        if (alpha_fb_hotkey_filter_ex (&cfb_fb_hotkey, kev.key, kev.state, &toggle_fs, &do_paste)) {
            if (toggle_fs) {
                t_bool next = !vid_is_fullscreen ();
                cfb_fullscreen_wanted = next;
                cfb_fs_retry_stage = 0u;
                vid_set_fullscreen (next);
                alpha_macos_menu_set_fullscreen (next ? 1 : 0);
                }
            else if (do_paste) {
                cfb_paste_from_host ();
                }
            }
        }
    cfb_poll_macos_menu ();
    cfb_paste_tick ();
    }
#endif
if (cfb_splash_active && cfb_vram_written) {
    cfb_splash_active = FALSE;
    cfb_dirty = TRUE;
    }
if (cfb_vid_open && !cfb_splash_active && cfb_dirty) {
    for (i = 0; i < (CFB_WIDTH * CFB_HEIGHT); i++) {
        uint8 idx = cfb_vram[i];
        uint32 r = bt459_cmap[idx][0];
        uint32 g = bt459_cmap[idx][1];
        uint32 b = bt459_cmap[idx][2];
        cfb_argb[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    vid_draw (0, 0, (int32) CFB_WIDTH, (int32) CFB_HEIGHT, cfb_argb);
    vid_refresh ();
    cfb_dirty = FALSE;
    work_done = TRUE;
    }
if (alpha_periph_sleep_enabled ()) {
    uint32 now = sim_os_msec ();
    t_bool active;
    uint32 next_us;
    if (work_done || input_ev || (cfb_vid_open && cfb_dirty) ||
        cfb_fs_retry_stage != 0u
#ifdef USE_SIM_VIDEO
        || cfb_paste_head < cfb_paste_len
#endif
        )
        cfb_last_active_ms = now;
    active = ((uint32) (now - cfb_last_active_ms) < ALPHA_SLEEP_FB_ACTIVE_MS);
    next_us = active ? ALPHA_SLEEP_FB_ACTIVE_US
                     : (cfb_vid_open ? ALPHA_SLEEP_FB_IDLE_GUI_US : ALPHA_SLEEP_FB_IDLE_HEADLESS_US);
    if (next_us != cfb_poll_us) {
        if (next_us == ALPHA_SLEEP_FB_ACTIVE_US)
            ALPHA_SLEEP_TRACE ("CFB idle -> active (%uus)", next_us);
        else if (next_us == ALPHA_SLEEP_FB_IDLE_GUI_US)
            ALPHA_SLEEP_TRACE ("CFB active -> idle-gui (%uus)", next_us);
        else
            ALPHA_SLEEP_TRACE ("CFB active -> idle-headless (%uus)", next_us);
        cfb_poll_us = next_us;
        }
    sim_activate_after (uptr, next_us);
    }
else {
    cfb_poll_us = ALPHA_SLEEP_FB_ACTIVE_US;
    sim_activate_after (uptr, ALPHA_SLEEP_FB_ACTIVE_US);
    }
return SCPE_OK;
}

static t_stat cfb_reset (DEVICE *dptr)
{
uint32 i;
cfb_fs_retry_stage = 0u;
alpha_fb_hotkey_reset (&cfb_fb_hotkey);
#ifdef USE_SIM_VIDEO
cfb_paste_clear ();
#endif
memset (cfb_vram, 0, sizeof (cfb_vram));
memset (sfb_regs, 0, sizeof (sfb_regs));
/*
 * Initialize PMAGB-BA (HX / SFB) default 1280x1024x8 ASIC timing registers
 * (DEC PMAGB-BA / SFB specification; NetBSD dev/tc/sfb.c sfb_getdevconfig()
 * reads HSETUP<8:0>*4 and VSETUP<10:0> and divides by them during attach).
 */
sfb_regs[0x0Au] = 0xFFFFFFFFu;                          /* +0x28: SFB_ASIC_PLANEMASK */
sfb_regs[0x0Bu] = 0xFFFFFFFFu;                          /* +0x2C: SFB_ASIC_PIXELMASK */
sfb_regs[0x0Du] = 0x00000003u;                          /* +0x34: SFB_ASIC_ROP (GXcopy) */
sfb_pmask_oneshot = 0xFFFFFFFFu;
sfb_copy_phase = 0u;
sfb_bres_err = 0;
sfb_bres_rem = 0u;
sfb_regs[0x12u] = 0x00000000u;                          /* +0x48: SFB_ASIC_DEEP (8-bpp) */
sfb_regs[0x19u] = (56u << 21) | (32u << 14) | (8u << 9) | (CFB_WIDTH / 4u);  /* +0x64: HSETUP (1280) */
sfb_regs[0x1Au] = (33u << 22) | (3u << 16)  | (3u << 11) | CFB_HEIGHT;       /* +0x68: VSETUP (1024) */
sfb_regs[0x1Bu] = 0x00000000u;                          /* +0x6C: VIDEO_BASE */
sfb_regs[0x1Cu] = 0x00000001u;                          /* +0x70: VIDEO_VALID */
memset (bt459_regs, 0, sizeof (bt459_regs));
for (i = 0; i < 256u; i++) {
    bt459_cmap[i][0] = (uint8) i;
    bt459_cmap[i][1] = (uint8) i;
    bt459_cmap[i][2] = (uint8) i;
    }
bt459_addr_lo = bt459_addr_hi = bt459_rgb_idx = 0;
cfb_vram_written = FALSE;
cfb_splash_active = FALSE;
cfb_dirty = TRUE;
cfb_irq = FALSE;
sim_activate (&dptr->units[0], CFB_REFRESH_TICKS);
return SCPE_OK;
}

/* ======================================================================
   4. Slot 6 TCDS (PMAZ-DS) + Dual NCR 53C94 + DKA0..DKA7
   ====================================================================== */

static UNIT dka_units[8] = {
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0), 512 },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0), 512 },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0), 512 },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0), 512 },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE + UNIT_RO, 0), 2048 },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0), 512 },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0), 512 },
    { UDATA (NULL, UNIT_FIX + UNIT_ATTABLE + UNIT_DISABLE + UNIT_ROABLE, 0), 512 }
    };

static t_stat dka_attach (UNIT *uptr, CONST char *cptr)
{
(void) uptr;
return alpha_disk_attach (uptr, cptr, 512u);
}

static t_stat dka_reset (DEVICE *dptr)
{
uint32 i;
(void) dptr;
for (i = 0; i < 8u; i++) dka_units[i].flags &= ~UNIT_DIS;
return SCPE_OK;
}

static MTAB dka_mod[] = {
    { ADK_GZIP, 0,        "RAW",  "RAW",  &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Raw disk image" },
    { ADK_GZIP, ADK_GZIP, "GZIP", "GZIP", &alpha_disk_set_fmt, &alpha_disk_show_fmt, NULL, "Gzip disk image" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR, 0, "MODEL", "MODEL=<preset>", &alpha_disk_set_model, &alpha_disk_show_model, NULL, "Display/set DEC storage identity preset" },
    { 0 }
    };

DEVICE dka_dev = {
    "DKA", dka_units, NULL, dka_mod, 8, 10, 31, 1, 8, 8,
    NULL, NULL, &dka_reset, NULL, &dka_attach, &alpha_disk_detach, NULL,
    DEV_DISK | DEV_DEBUG, 0, dka_debug, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* TCDS DMA & NCR 53C94 state */
typedef struct {
    uint32 dma_addr, dma_sdic, dma_unaln0, dma_unaln1;
    uint8  fifo[32], fifo_len, fifo_pos, lun;
    uint8  regs[16];                                    /* 53C94 registers */
    uint8  cmd[16], cmd_len, target, phase, status, msg;
    uint32 tc_cnt, data_len, data_pos;
    uint32 wr_lba, wr_sec_sz;
    uint32 blk_sz[8];
    uint8  data_buf[262144];
    t_bool irq, data_out, msg_reject_pending;
} ASC_CH;

static ASC_CH asc[2];
static uint8 asc_sense[18];

static void tcds_eval_irq (void)
{
uint32 old_cir = tcds_cir;
uint32 cir_hi = tcds_cir & 0xFFF30000u;
if (asc[0].irq) cir_hi |= 0x00040000u;                  /* SCSI0_C94 */
if (asc[1].irq) cir_hi |= 0x00080000u;                  /* SCSI1_C94 */
tcds_cir = (tcds_cir & 0x0000FFFFu) | cir_hi;
if (tcds_cir != old_cir)
    sim_debug (TCDS_DBG_IRQ, &dka_dev,
               "TCDS CIR 0x%08X->0x%08X (imer=0x%08X asc0_irq=%d asc1_irq=%d)\n",
               old_cir, tcds_cir, tcds_imer, asc[0].irq, asc[1].irq);
kn15aa_eval_irq ();
}

static void tcds_dma_rw (uint32 ch, uint8 *buf, uint32 len, t_bool to_host)
{
t_uint64 cur_addr = (((t_uint64) asc[ch].dma_addr) << 2) | (t_uint64) (asc[ch].dma_sdic & 3u);
uint32 i = 0;
t_bool use_sg = ((kn15aa_ioslot >> 18) & 1u) != 0u;
sim_debug (TCDS_DBG_DMA, &dka_dev,
           "TCDS[%u] DMA %s len=%u dma_addr=0x%08X sdic=0x%08X cur=0x%09llX sg=%d pte0=0x%08X ioslot=0x%08X\n",
           ch, to_host ? "TO_HOST" : "FROM_HOST", len,
           asc[ch].dma_addr, asc[ch].dma_sdic, (unsigned long long) cur_addr, use_sg,
           kn15aa_sgmap[0], kn15aa_ioslot);
while (i < len) {
    t_uint64 pa;
    uint32 chunk = 8192u - (uint32) (cur_addr & 0x1FFFu);
    uint32 pte_idx = (uint32) ((cur_addr >> 13) & 0x7FFFu);
    uint32 pte = kn15aa_sgmap[pte_idx];
    if (chunk > (len - i)) chunk = len - i;
    /*
     * OS QUIRK (OpenVMS Alpha V7.3 PKZDRIVER on DEC 3000): populates valid
     * KN15AA S/G PTEs via SGMAP2 (0x1D5000000, V=bit<23>) without setting
     * KN15AA_IOSLOT bit 18. Translate whenever a valid PTE is present and
     * fall back to direct physical DMA when the PTE is empty (Digital UNIX).
     */
    if ((pte & 0x001FFFFFu) != 0u)
        pa = (((t_uint64) (pte & 0x001FFFFFu)) << 13) | (cur_addr & 0x1FFFu);
    else
        pa = cur_addr & PA_MASK;
    if (ADDR_IS_MEM (pa) && ADDR_IS_MEM (pa + chunk - 1u)) {
        if (to_host) {
            memcpy ((uint8 *) M + pa, buf + i, chunk);
            alpha_ifetch_invalidate_phys (pa, chunk);
            }
        else         memcpy (buf + i, (const uint8 *) M + pa, chunk);
        }
    else {
        sim_debug (TCDS_DBG_DMA, &dka_dev,
                   "TCDS[%u] DMA OOB pa=0x%09llX chunk=%u\n",
                   ch, (unsigned long long) pa, chunk);
        }
    cur_addr += chunk;
    i += chunk;
    }
asc[ch].dma_addr = (uint32) (cur_addr >> 2);
asc[ch].dma_sdic = (asc[ch].dma_sdic & ~3u) | (uint32) (cur_addr & 3u);
}

static void asc_exec_scsi (uint32 ch)
{
ASC_CH *a = &asc[ch];
uint32 tgt = a->target & 7u;
UNIT *uptr = (ch == 0u) ? &dka_units[tgt] : NULL;
uint8 op = a->cmd[0];
uint32 sec_sz = (a->blk_sz[tgt] == 512u || a->blk_sz[tgt] == 2048u)
    ? a->blk_sz[tgt] : ((tgt == 4u) ? 2048u : 512u);
uint32 lun = a->lun ? a->lun : ((a->cmd[1] >> 5) & 7u);

a->status = 0x00u; a->msg = 0x00u; a->data_len = 0; a->data_pos = 0; a->data_out = FALSE;
if (!uptr || !(uptr->flags & UNIT_ATT)) {
    a->status = 0x02u;
    memset (asc_sense, 0, sizeof (asc_sense));
    asc_sense[0] = 0x70u; asc_sense[2] = 0x02u; asc_sense[12] = 0x3Au;
    return;
    }
if (lun != 0u && op != 0x12u && op != 0x03u) {
    a->status = 0x02u;
    memset (asc_sense, 0, sizeof (asc_sense));
    asc_sense[0] = 0x70u; asc_sense[2] = 0x05u; asc_sense[12] = 0x25u;
    return;
    }
switch (op) {
    case 0x00u: break;                                  /* TEST UNIT READY */
    case 0x03u:                                         /* REQUEST SENSE */
        a->data_len = (a->cmd[4] < 18u) ? a->cmd[4] : 18u;
        memcpy (a->data_buf, asc_sense, a->data_len);
        break;
    case 0x12u: {                                       /* INQUIRY */
        uint32 al = a->cmd[4];
        const char *vend = "DEC     ";
        const char *prod = (tgt == 4u) ? "RRD46           " : "RZ28            ";
        const char *rev  = "1.0 ";
        memset (a->data_buf, 0, 36u);
        if (lun != 0u) {
            a->data_buf[0] = 0x7Fu;
            a->data_len = (al < 36u) ? al : 36u;
            break;
            }
        if (uptr != NULL && uptr->u4 != 0)
            alpha_disk_get_preset (uptr, (tgt == 4u), &vend, &prod, &rev);
        a->data_buf[0] = (tgt == 4u) ? 0x05u : 0x00u;
        a->data_buf[1] = (tgt == 4u) ? 0x80u : 0x00u;
        a->data_buf[2] = 0x02u; a->data_buf[3] = 0x02u; a->data_buf[4] = 31u;
        memcpy (a->data_buf + 8,  vend, 8u);
        memcpy (a->data_buf + 16, prod, 16u);
        memcpy (a->data_buf + 32, rev, 4u);
        a->data_len = (al < 36u) ? al : 36u;
        break;
        }
    case 0x25u: {                                       /* READ CAPACITY(10) */
        t_offset tot = alpha_disk_size (uptr);
        uint32 last = (tot >= sec_sz) ? (uint32) ((tot / sec_sz) - 1u) : 0u;
        memset (a->data_buf, 0, 8u);
        a->data_buf[0] = (uint8) (last >> 24); a->data_buf[1] = (uint8) (last >> 16);
        a->data_buf[2] = (uint8) (last >> 8);  a->data_buf[3] = (uint8) last;
        a->data_buf[4] = (uint8) (sec_sz >> 24); a->data_buf[5] = (uint8) (sec_sz >> 16);
        a->data_buf[6] = (uint8) (sec_sz >> 8);  a->data_buf[7] = (uint8) sec_sz;
        a->data_len = 8u;
        break;
        }
    case 0x08u: case 0x28u: {                           /* READ(6/10) */
        uint32 lba = (op == 0x08u) ?
            (((uint32) (a->cmd[1] & 0x1Fu) << 16) | ((uint32) a->cmd[2] << 8) | a->cmd[3]) :
            (((uint32) a->cmd[2] << 24) | ((uint32) a->cmd[3] << 16) | ((uint32) a->cmd[4] << 8) | a->cmd[5]);
        uint32 cnt = (op == 0x08u) ? (a->cmd[4] ? a->cmd[4] : 256u) : (((uint32) a->cmd[7] << 8) | a->cmd[8]);
        uint32 bytes = cnt * sec_sz, got = 0;
        if (bytes > sizeof (a->data_buf)) bytes = sizeof (a->data_buf);
        alpha_disk_read_bytes (uptr, (t_offset) lba * sec_sz, a->data_buf, bytes, &got);
        a->data_len = got;
        break;
        }
    case 0x0Au: case 0x2Au: {                           /* WRITE(6/10) */
        uint32 lba = (op == 0x0Au) ?
            (((uint32) (a->cmd[1] & 0x1Fu) << 16) | ((uint32) a->cmd[2] << 8) | a->cmd[3]) :
            (((uint32) a->cmd[2] << 24) | ((uint32) a->cmd[3] << 16) | ((uint32) a->cmd[4] << 8) | a->cmd[5]);
        uint32 cnt = (op == 0x0Au) ? (a->cmd[4] ? a->cmd[4] : 256u) : (((uint32) a->cmd[7] << 8) | a->cmd[8]);
        uint32 bytes = cnt * sec_sz;
        if (bytes > sizeof (a->data_buf)) bytes = sizeof (a->data_buf);
        a->data_out = TRUE;
        a->data_len = bytes;
        a->data_pos = 0;
        a->wr_lba = lba;
        a->wr_sec_sz = sec_sz;
        break;
        }
    case 0x15u:                                         /* MODE SELECT(6) */
        if (a->cmd[4] > 0u) {
            a->data_out = TRUE;
            a->data_len = a->cmd[4];
            a->data_pos = 0;
            a->wr_sec_sz = 0;
            }
        break;
    case 0x1Au: case 0x5Au: {                           /* MODE SENSE(6/10) */
        t_bool m10 = (op == 0x5Au);
        uint32 al = m10 ? (((uint32) a->cmd[7] << 8) | a->cmd[8]) : a->cmd[4];
        uint32 pc = (a->cmd[2] >> 6) & 3u;
        uint32 page = a->cmd[2] & 0x3Fu;
        t_bool dbd = (a->cmd[1] & 0x08u) != 0u;
        t_bool is_cd = (tgt == 4u);
        uint32 off = m10 ? 8u : 4u;
        t_bool valid_page = is_cd
            ? (page == 0x00u || page == 0x01u || page == 0x2Au || page == 0x3Fu)
            : (page == 0x00u || page == 0x01u || page == 0x02u || page == 0x03u ||
               page == 0x04u || page == 0x08u || page == 0x0Au || page == 0x3Fu);
        if (!valid_page) {
            a->status = 0x02u;
            memset (asc_sense, 0, sizeof (asc_sense));
            asc_sense[0] = 0x70u; asc_sense[2] = 0x05u; asc_sense[12] = 0x24u;
            break;
            }
        memset (a->data_buf, 0, 128u);
        if (m10) {
            a->data_buf[3] = (is_cd || (uptr->flags & UNIT_RO)) ? 0x80u : 0x00u;
            a->data_buf[7] = dbd ? 0u : 8u;
            }
        else {
            a->data_buf[2] = (is_cd || (uptr->flags & UNIT_RO)) ? 0x80u : 0x00u;
            a->data_buf[3] = dbd ? 0u : 8u;
            }
        if (!dbd) {
            t_offset tot = alpha_disk_size (uptr);
            uint32 blocks = (tot >= sec_sz) ? (uint32) (tot / sec_sz) : 0u;
            if (blocks > 0x00FFFFFFu) blocks = 0x00FFFFFFu;
            a->data_buf[off + 1u] = (uint8) (blocks >> 16);
            a->data_buf[off + 2u] = (uint8) (blocks >> 8);
            a->data_buf[off + 3u] = (uint8) blocks;
            a->data_buf[off + 5u] = (uint8) (sec_sz >> 16);
            a->data_buf[off + 6u] = (uint8) (sec_sz >> 8);
            a->data_buf[off + 7u] = (uint8) sec_sz;
            off += 8u;
            }
        if (page == 0x01u || page == 0x3Fu) {           /* Read-Write Error Recovery */
            uint8 *p = a->data_buf + off;
            p[0] = 0x01u; p[1] = 0x0Au;
            if (pc != 1u) { p[3] = 0x03u; p[8] = 0x03u; }
            off += 12u;
            }
        if (!is_cd) {
            t_offset tot = alpha_disk_size (uptr);
            uint32 sectors = (tot >= 512u) ? (uint32) (tot / 512u) : 1u;
            uint32 spt = 64u, heads = 16u;
            uint32 cyls = sectors / (spt * heads);
            if (cyls == 0u) cyls = 1u;
            if (page == 0x02u || page == 0x3Fu) {       /* Disconnect-Reconnect */
                uint8 *p = a->data_buf + off;
                p[0] = 0x02u; p[1] = 0x0Eu;
                off += 16u;
                }
            if (page == 0x03u || page == 0x3Fu) {       /* Format Device */
                uint8 *p = a->data_buf + off;
                p[0] = 0x03u; p[1] = 0x16u;
                if (pc != 1u) {
                    p[10] = (uint8) (spt >> 8); p[11] = (uint8) spt;
                    p[12] = (uint8) (sec_sz >> 8); p[13] = (uint8) sec_sz;
                    p[15] = 1u; p[20] = 0x40u;
                    }
                off += 24u;
                }
            if (page == 0x04u || page == 0x3Fu) {       /* Rigid Disk Geometry */
                uint8 *p = a->data_buf + off;
                p[0] = 0x04u; p[1] = 0x16u;
                if (pc != 1u) {
                    p[2] = (uint8) (cyls >> 16);
                    p[3] = (uint8) (cyls >> 8);
                    p[4] = (uint8) cyls;
                    p[5] = (uint8) heads;
                    p[20] = 0x15u; p[21] = 0x18u;       /* 5400 RPM */
                    }
                off += 24u;
                }
            if (page == 0x08u || page == 0x3Fu) {       /* Caching */
                uint8 *p = a->data_buf + off;
                p[0] = 0x08u; p[1] = 0x0Au;
                if (pc != 1u) p[2] = 0x04u;
                off += 12u;
                }
            if (page == 0x0Au || page == 0x3Fu) {       /* Control Mode */
                uint8 *p = a->data_buf + off;
                p[0] = 0x0Au; p[1] = 0x06u;
                off += 8u;
                }
            }
        if (m10) {
            a->data_buf[0] = (uint8) (((off - 2u) >> 8) & 0xFFu);
            a->data_buf[1] = (uint8) ((off - 2u) & 0xFFu);
            }
        else {
            a->data_buf[0] = (uint8) (off - 1u);
            }
        a->data_len = (al < off) ? al : off;
        break;
        }
    case 0x1Bu:                                         /* START STOP UNIT */
    case 0x1Eu:                                         /* PREVENT/ALLOW */
    case 0x2Fu:                                         /* VERIFY */
        break;
    case 0x35u:                                         /* SYNCHRONIZE CACHE(10) */
    case 0x91u:                                         /* SYNCHRONIZE CACHE(16) */
        alpha_disk_flush (uptr);
        break;
    case 0x43u: {                                       /* READ TOC */
        uint32 al = ((uint32) a->cmd[7] << 8) | a->cmd[8];
        memset (a->data_buf, 0, 12u);
        a->data_buf[0] = 0u; a->data_buf[1] = 10u; a->data_buf[2] = 1u; a->data_buf[3] = 1u;
        a->data_buf[5] = 0x14u; a->data_buf[6] = 1u;
        a->data_len = (al < 12u) ? al : 12u;
        break;
        }
    default:
        a->status = 0x02u;
        memset (asc_sense, 0, sizeof (asc_sense));
        asc_sense[0] = 0x70u; asc_sense[2] = 0x05u; asc_sense[12] = 0x20u;
        break;
    }
sim_debug (TCDS_DBG_SCSI, &dka_dev,
           "SCSI[%u] tgt=%u lun=%u op=0x%02X cdb=[%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X] -> st=0x%02X len=%u out=%d sec_sz=%u\n",
           ch, tgt, lun, op,
           a->cmd[0], a->cmd[1], a->cmd[2], a->cmd[3], a->cmd[4],
           a->cmd[5], a->cmd[6], a->cmd[7], a->cmd[8], a->cmd[9],
           a->status, a->data_len, a->data_out, sec_sz);
}

static uint32 asc_reg_rd (uint32 ch, uint32 reg)
{
ASC_CH *a = &asc[ch];
uint32 rv;
switch (reg & 15u) {
    case 0u: rv = a->tc_cnt & 0xFFu; break;
    case 1u: rv = (a->tc_cnt >> 8) & 0xFFu; break;
    case 2u:
        rv = (a->fifo_pos < a->fifo_len) ? a->fifo[a->fifo_pos++] : 0u;
        break;
    case 3u: rv = a->regs[3]; break;
    case 4u: rv = (a->regs[4] & 0x7Fu) | (a->irq ? 0x80u : 0x00u); break;
    case 5u: {
        uint8 v = a->regs[5];
        a->regs[5] = 0;
        a->regs[4] &= ~0x80u;
        a->irq = FALSE;
        tcds_eval_irq ();
        rv = v;
        break;
        }
    case 6u: rv = a->regs[6]; break;
    case 7u:
        /* NCR 53C94 FFLAG (r7): bits <7:5> mirror SEQSTEP (r6<2:0>), bits <4:0> = FIFO count. */
        rv = ((uint32) (a->regs[6] & 7u) << 5) | ((uint32) (a->fifo_len - a->fifo_pos) & 0x1Fu);
        break;
    case 14u: rv = (a->tc_cnt >> 16) & 0xFFu; break;
    default: rv = a->regs[reg & 15u]; break;
    }
sim_debug (TCDS_DBG_ASC, &dka_dev,
           "ASC[%u] RD r%u -> 0x%02X (stat=0x%02X irq=%d fifo=%u tc=%u)\n",
           ch, reg & 15u, rv, a->regs[4], a->irq,
           (uint32) (a->fifo_len - a->fifo_pos), a->tc_cnt);
return rv;
}

static void asc_reg_wr (uint32 ch, uint32 reg, uint8 v)
{
ASC_CH *a = &asc[ch];
sim_debug (TCDS_DBG_ASC, &dka_dev,
           "ASC[%u] WR r%u <- 0x%02X (tgt=%u tc=%u fifo=%u stat=0x%02X)\n",
           ch, reg & 15u, v, a->target, a->tc_cnt,
           (uint32) (a->fifo_len - a->fifo_pos), a->regs[4]);
switch (reg & 15u) {
    case 0u: a->tc_cnt = (a->tc_cnt & 0xFFFF00u) | v; break;
    case 1u: a->tc_cnt = (a->tc_cnt & 0xFF00FFu) | ((uint32) v << 8); break;
    case 2u:
        if (a->fifo_len < sizeof (a->fifo)) a->fifo[a->fifo_len++] = v;
        break;
    case 3u:
        a->regs[3] = v;
        switch (v & 0x7Fu) {
            case 0x00u: break;                          /* NOP */
            case 0x01u: a->fifo_len = a->fifo_pos = 0; break; /* FLUSH FIFO */
            case 0x02u:                                 /* RESET CHIP */
                memset (a->regs, 0, sizeof (a->regs));
                a->regs[8] = 0x07u;
                a->fifo_len = a->fifo_pos = 0;
                a->tc_cnt = 0;
                a->irq = FALSE; tcds_eval_irq ();
                break;
            case 0x03u:                                 /* RESET SCSI BUS */
                a->fifo_len = a->fifo_pos = 0;
                a->tc_cnt = 0;
                if (!(a->regs[8] & 0x40u)) {
                    a->regs[4] = 0x80u; a->regs[5] = 0x80u; a->regs[6] = 0u;
                    a->irq = TRUE; tcds_eval_irq ();
                    }
                break;
            case 0x1Au: case 0x1Bu:                     /* SET/RESET ATN */
            case 0x44u: case 0x45u:                     /* ENABLE/DISABLE SEL/RESEL */
                break;
            case 0x41u: case 0x42u: case 0x43u: {       /* SELECT */
                uint32 tgt = a->target & 7u;
                UNIT *uptr = (ch == 0u && tgt < 7u) ? &dka_units[tgt] : NULL;
                uint8 sel_buf[32];
                uint32 sel_len = 0, tc_bit = 0;
                if (!uptr || !(uptr->flags & UNIT_ATT)) {
                    a->fifo_len = a->fifo_pos = 0;
                    a->tc_cnt = 0;
                    a->regs[6] = 0u;
                    a->regs[4] = 0x80u;
                    a->regs[5] = 0x20u;                 /* DIS (Selection Timeout) */
                    a->irq = TRUE; tcds_eval_irq ();
                    break;
                    }
                while (a->fifo_pos < a->fifo_len && sel_len < sizeof (sel_buf))
                    sel_buf[sel_len++] = a->fifo[a->fifo_pos++];
                if ((v & 0x80u) && a->tc_cnt > 0u) {
                    uint32 n = a->tc_cnt;
                    if (n > sizeof (sel_buf) - sel_len) n = (uint32) (sizeof (sel_buf) - sel_len);
                    tcds_dma_rw (ch, sel_buf + sel_len, n, FALSE);
                    sel_len += n;
                    a->tc_cnt = 0;
                    tc_bit = 0x10u;
                    }
                a->fifo_len = a->fifo_pos = 0;
                a->lun = (((v & 0x7Fu) == 0x41u) || sel_len == 0u) ? 0u : (sel_buf[0] & 7u);
                if ((v & 0x7Fu) == 0x43u && sel_len <= 1u) {
                    a->regs[6] = 1u;
                    a->regs[4] = (uint8) (0x86u | tc_bit); /* MSG OUT */
                    a->regs[5] = 0x18u;
                    a->msg_reject_pending = FALSE;
                    a->irq = TRUE; tcds_eval_irq ();
                    break;
                    }
                {
                    uint32 offset = ((v & 0x7Fu) == 0x41u) ? 0u : 1u;
                    uint8 phase;
                    a->cmd_len = (sel_len > offset) ? (sel_len - offset) : 0u;
                    if (a->cmd_len > 12u) a->cmd_len = 12u;
                    memcpy (a->cmd, sel_buf + offset, a->cmd_len);
                    asc_exec_scsi (ch);
                    a->regs[6] = 4u;
                    phase = a->data_out ? 0x00u : ((a->data_len > 0u) ? 0x01u : 0x03u);
                    a->regs[4] = (uint8) (0x80u | tc_bit | phase);
                    a->regs[5] = 0x18u;
                    a->irq = TRUE; tcds_eval_irq ();
                }
                break;
                }
            case 0x10u: {                               /* TRANSFER INFO */
                uint8 phase = a->regs[4] & 0x07u;
                uint32 tc_bit = 0;
                if (phase == 0x02u) {                   /* COMMAND */
                    uint8 cdb[16];
                    uint32 clen = 0;
                    while (a->fifo_pos < a->fifo_len && clen < sizeof (cdb))
                        cdb[clen++] = a->fifo[a->fifo_pos++];
                    if ((v & 0x80u) && a->tc_cnt > 0u) {
                        uint32 n = a->tc_cnt;
                        if (n > sizeof (cdb) - clen) n = (uint32) (sizeof (cdb) - clen);
                        tcds_dma_rw (ch, cdb + clen, n, FALSE);
                        clen += n;
                        a->tc_cnt = 0;
                        tc_bit = 0x10u;
                        }
                    a->fifo_len = a->fifo_pos = 0;
                    a->cmd_len = (clen > 12u) ? 12u : clen;
                    memcpy (a->cmd, cdb, a->cmd_len);
                    asc_exec_scsi (ch);
                    phase = a->data_out ? 0x00u : ((a->data_len > 0u) ? 0x01u : 0x03u);
                    a->regs[4] = (uint8) (0x80u | tc_bit | phase);
                    a->regs[5] = 0x10u;
                    }
                else if (phase == 0x01u) {              /* DATA IN */
                    uint32 rem = (a->data_len > a->data_pos) ? (a->data_len - a->data_pos) : 0u;
                    if ((v & 0x80u) && rem > 0u) {
                        uint32 xfer = a->tc_cnt ? a->tc_cnt : rem;
                        if (xfer > rem) xfer = rem;
                        tcds_dma_rw (ch, a->data_buf + a->data_pos, xfer, TRUE);
                        a->data_pos += xfer;
                        if (a->tc_cnt > xfer) a->tc_cnt -= xfer;
                        else { a->tc_cnt = 0; tc_bit = 0x10u; }
                        }
                    else if (!(v & 0x80u) && rem > 0u) {
                        uint32 n = (rem > 16u) ? 16u : rem;
                        a->fifo_len = a->fifo_pos = 0;
                        memcpy (a->fifo, a->data_buf + a->data_pos, n);
                        a->fifo_len = (uint8) n;
                        a->data_pos += n;
                        }
                    phase = (a->data_pos < a->data_len) ? 0x01u : 0x03u;
                    a->regs[4] = (uint8) (0x80u | tc_bit | phase);
                    a->regs[5] = 0x10u;
                    }
                else if (phase == 0x00u) {              /* DATA OUT */
                    uint32 rem = (a->data_len > a->data_pos) ? (a->data_len - a->data_pos) : 0u;
                    if ((v & 0x80u) && rem > 0u) {
                        uint32 xfer = a->tc_cnt ? a->tc_cnt : rem;
                        if (xfer > rem) xfer = rem;
                        tcds_dma_rw (ch, a->data_buf + a->data_pos, xfer, FALSE);
                        a->data_pos += xfer;
                        if (a->tc_cnt > xfer) a->tc_cnt -= xfer;
                        else { a->tc_cnt = 0; tc_bit = 0x10u; }
                        }
                    else if (!(v & 0x80u)) {
                        while (a->fifo_pos < a->fifo_len && a->data_pos < a->data_len)
                            a->data_buf[a->data_pos++] = a->fifo[a->fifo_pos++];
                        a->fifo_len = a->fifo_pos = 0;
                        }
                    if (a->data_pos >= a->data_len) {
                        if (a->wr_sec_sz > 0u && ch == 0u) {
                            uint32 put = 0;
                            alpha_disk_write_bytes (&dka_units[a->target & 7u],
                                (t_offset) a->wr_lba * a->wr_sec_sz, a->data_buf, a->data_len, &put);
                            }
                        else if (a->cmd[0] == 0x15u && (a->target & 7u) == 4u &&
                                 a->data_len >= 12u && a->data_buf[3] >= 8u) {
                            uint32 nsz = (((uint32) a->data_buf[9]) << 16) |
                                         (((uint32) a->data_buf[10]) << 8) | a->data_buf[11];
                            if (nsz == 512u || nsz == 2048u)
                                a->blk_sz[a->target & 7u] = nsz;
                            }
                        phase = 0x03u;
                        }
                    else {
                        phase = 0x00u;
                        }
                    a->regs[4] = (uint8) (0x80u | tc_bit | phase);
                    a->regs[5] = 0x10u;
                    }
                else if (phase == 0x06u) {              /* MSG OUT */
                    uint8 mbuf[16];
                    uint32 mlen = 0;
                    while (a->fifo_pos < a->fifo_len && mlen < sizeof (mbuf))
                        mbuf[mlen++] = a->fifo[a->fifo_pos++];
                    if ((v & 0x80u) && a->tc_cnt > 0u) {
                        uint32 n = a->tc_cnt;
                        if (n > sizeof (mbuf) - mlen) n = (uint32) (sizeof (mbuf) - mlen);
                        tcds_dma_rw (ch, mbuf + mlen, n, FALSE);
                        mlen += n;
                        a->tc_cnt = 0;
                        tc_bit = 0x10u;
                        }
                    a->fifo_len = a->fifo_pos = 0;
                    if (mlen > 0u && mbuf[0] == 0x01u) {
                        a->msg_reject_pending = TRUE;
                        a->regs[4] = (uint8) (0x87u | tc_bit); /* MSG IN */
                        a->regs[5] = 0x10u;
                        }
                    else {
                        a->regs[4] = (uint8) (0x82u | tc_bit); /* COMMAND */
                        a->regs[5] = 0x10u;
                        }
                    }
                else if (phase == 0x07u && a->msg_reject_pending) { /* MSG IN */
                    uint8 rej = 0x07u;
                    if (v & 0x80u) {
                        tcds_dma_rw (ch, &rej, 1u, TRUE);
                        a->tc_cnt = 0;
                        tc_bit = 0x10u;
                        }
                    else {
                        a->fifo_len = 1u; a->fifo_pos = 0;
                        a->fifo[0] = rej;
                        }
                    a->regs[4] = (uint8) (0x87u | tc_bit);
                    a->regs[5] = 0x10u;
                    }
                else {
                    a->regs[4] = 0x83u; a->regs[5] = 0x10u;
                    }
                a->irq = TRUE; tcds_eval_irq ();
                break;
                }
            case 0x11u:                                 /* INIT CMD COMPLETE */
                a->fifo[0] = a->status; a->fifo[1] = a->msg;
                a->fifo_pos = 0; a->fifo_len = 2u;
                a->regs[4] = 0x87u; a->regs[5] = 0x08u; /* FC */
                a->irq = TRUE; tcds_eval_irq ();
                break;
            case 0x12u:                                 /* MSG ACCEPTED */
                if (a->msg_reject_pending) {
                    a->msg_reject_pending = FALSE;
                    a->regs[4] = 0x82u; a->regs[5] = 0x10u; /* COMMAND */
                    }
                else {
                    a->regs[4] = 0x80u; a->regs[5] = 0x20u; /* disconnected */
                    }
                a->irq = TRUE; tcds_eval_irq ();
                break;
            case 0x18u: {                               /* TRANSFER PAD */
                /*
                 * NCR 53C94 Transfer Pad (0x18, or 0x98 with DMA bit):
                 * Discards target DATA IN bytes (or pads DATA OUT with 0x00)
                 * without writing/reading host DMA memory. Used by OpenVMS
                 * PKZDRIVER to drain the remainder of a 512-byte sector after
                 * a shorter Transfer Info read (e.g. tc=32 followed by 0x98 tc=480).
                 */
                uint8 phase = a->regs[4] & 0x07u;
                uint32 tc_bit = (v & 0x80u) ? 0x10u : 0x00u;
                uint32 xfer = a->tc_cnt ? a->tc_cnt :
                              ((a->data_len > a->data_pos) ? (a->data_len - a->data_pos) : 0u);
                if (phase == 0x01u) {                   /* DATA IN: discard */
                    if (a->data_pos + xfer >= a->data_len) {
                        a->data_pos = a->data_len;
                        phase = 0x03u;                  /* STATUS */
                        }
                    else {
                        a->data_pos += xfer;
                        }
                    }
                else if (phase == 0x00u) {              /* DATA OUT: zero-pad */
                    if (a->data_pos < a->data_len) {
                        uint32 rem = a->data_len - a->data_pos;
                        uint32 n = (xfer < rem) ? xfer : rem;
                        memset (a->data_buf + a->data_pos, 0, n);
                        a->data_pos += n;
                        }
                    if (a->data_pos >= a->data_len) {
                        if (a->wr_sec_sz > 0u && ch == 0u) {
                            uint32 put = 0;
                            alpha_disk_write_bytes (&dka_units[a->target & 7u],
                                (t_offset) a->wr_lba * a->wr_sec_sz, a->data_buf, a->data_len, &put);
                            }
                        phase = 0x03u;
                        }
                    }
                else {
                    phase = 0x03u;
                    }
                a->tc_cnt = 0;
                a->regs[4] = (uint8) (0x80u | tc_bit | phase);
                a->regs[5] = 0x10u;                     /* BS (Bus Service) */
                a->irq = TRUE; tcds_eval_irq ();
                break;
                }
            default:
                break;
            }
        break;
    case 4u: a->target = v & 7u; break;
    case 14u: a->tc_cnt = (a->tc_cnt & 0x00FFFFu) | ((uint32) v << 16); break;
    default: a->regs[reg & 15u] = v; break;
    }
}

static uint32 tcds_rom_rd (uint32 off)
{
static const uint8 hdr[36] = {
    0x01, 0x04, 0x01, 0x08, 0x55, 0x00, 0xAA, 0xFF,     /* width=1,stride=4,size=1,slot=8,pat */
    'V','5','.','3',' ',' ',' ',' ',                    /* rev */
    'D','E','C',' ',' ',' ',' ',' ',                    /* vendor */
    'P','M','A','Z','-','D','S',' ',                    /* module */
    0x00, 0x00, 0x00, 0x00                              /* host bus = TC */
    };
if (off >= 0x3E0u && off < 0x470u) {
    uint32 idx = (off - 0x3E0u) >> 2;
    return (idx < sizeof (hdr)) ? hdr[idx] : 0u;
    }
if (off >= 0x3C03E0u && off < 0x3C0470u) {
    uint32 idx = (off - 0x3C03E0u) >> 2;
    return (idx < sizeof (hdr)) ? hdr[idx] : 0u;
    }
return 0u;
}

/* ======================================================================
   5. ReadIO / WriteIO & ROM
   ====================================================================== */

t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
t_uint64 off;
uint32 i, nbytes = 1u << (lnt & 3u);
if (pa < ROMBASE || pa >= (ROMBASE + ROMSIZE)) return FALSE;
off = pa - ROMBASE;
for (i = 0; i < nbytes && (off + i) < ROMSIZE; i++)
    dec3000_rom[off + i] = (uint8) ((val >> (i * 8u)) & 0xFFu);
return TRUE;
}

static void tcds_reg_rd (uint32 off, t_uint64 *val)
{
if (off == 0x08u) {
    *val = 0x0000007Fu;
    sim_debug (TCDS_DBG_REG, &dka_dev, "TCDS RD HOST_IDS(0x08) -> 0x%08X\n", (uint32) *val);
    return;
    }         /* host_ids */
if (off == 0x40000u) {
    *val = tcds_cir;
    sim_debug (TCDS_DBG_REG, &dka_dev, "TCDS RD CIR -> 0x%08X\n", tcds_cir);
    return;
    }
if (off == 0x40004u) {
    *val = tcds_imer;
    sim_debug (TCDS_DBG_REG, &dka_dev, "TCDS RD IMER -> 0x%08X\n", tcds_imer);
    return;
    }
if (off >= 0x41000u && off < 0x41200u) {
    uint32 ch = (off >> 8) & 1u, r = off & 0xFFu;
    if (r == 0x00u) *val = asc[ch].dma_addr;
    else if (r == 0x04u) *val = asc[ch].dma_sdic;
    else if (r == 0x08u) *val = asc[ch].dma_unaln0;
    else if (r == 0x0Cu) *val = asc[ch].dma_unaln1;
    sim_debug (TCDS_DBG_REG, &dka_dev, "TCDS[%u] RD DMA+0x%02X -> 0x%08X\n", ch, r, (uint32) *val);
    return;
    }
if (off >= 0x80000u && off < 0x80200u) {
    uint32 ch = (off >= 0x80100u) ? 1u : 0u;
    *val = asc_reg_rd (ch, (off >> 2) & 15u);
    return;
    }
*val = tcds_rom_rd (off);
}

static void tcds_reg_wr (uint32 off, t_uint64 dat)
{
if (off == 0x40000u) {
    sim_debug (TCDS_DBG_REG, &dka_dev, "TCDS WR CIR <- 0x%08X (was 0x%08X)\n", (uint32) dat, tcds_cir);
    tcds_cir = (tcds_cir & ~((uint32) dat & 0xFFFF0000u)) | ((uint32) dat & 0x0000FFFFu);
    tcds_eval_irq ();
    return;
    }
if (off == 0x40004u) {
    sim_debug (TCDS_DBG_REG, &dka_dev, "TCDS WR IMER <- 0x%08X (was 0x%08X)\n", (uint32) dat, tcds_imer);
    tcds_imer = (uint32) dat;
    tcds_eval_irq ();
    return;
    }
if (off >= 0x41000u && off < 0x41200u) {
    uint32 ch = (off >> 8) & 1u, r = off & 0xFFu;
    sim_debug (TCDS_DBG_REG, &dka_dev, "TCDS[%u] WR DMA+0x%02X <- 0x%08X\n", ch, r, (uint32) dat);
    if (r == 0x00u) asc[ch].dma_addr = (uint32) dat;
    else if (r == 0x04u) asc[ch].dma_sdic = (uint32) dat;
    else if (r == 0x08u) asc[ch].dma_unaln0 = (uint32) dat;
    else if (r == 0x0Cu) asc[ch].dma_unaln1 = (uint32) dat;
    return;
    }
if (off >= 0x80000u && off < 0x80200u) {
    uint32 ch = (off >= 0x80100u) ? 1u : 0u;
    asc_reg_wr (ch, (off >> 2) & 15u, (uint8) dat);
    return;
    }
}

static void ioasic_reg_rd (uint32 off, t_uint64 *val)
{
if (off == 0x40020u) { *val = lance_dmaptr; return; }
if (off == 0x40030u) { *val = comm1_xdma_ptr; return; }
if (off == 0x40040u) { *val = comm1_rdma_ptr; return; }
if (off == 0x40050u) { *val = comm2_xdma_ptr; return; }
if (off == 0x40060u) { *val = comm2_rdma_ptr; return; }
if (off == 0x40100u) { *val = ioasic_ssr; return; }
if (off == 0x40110u) { *val = ioasic_sir; return; }
if (off == 0x40120u) { *val = ioasic_simr; return; }
if (off >= 0x80000u && off < 0x80080u) {                /* [KN15AA] 32-byte DEC Ethernet Station Address ROM (ESAR) */
    uint32 idx = (off >> 2) & 31u;
    uint8 esar[32];
    uint32 s, k;
    static const uint8 pat[8] = { 0xFFu, 0x00u, 0x55u, 0xAAu, 0xFFu, 0x00u, 0x55u, 0xAAu };
    for (k = 0; k < 6u; k++) esar[k] = ln_esar_mac[k];
    s = ((uint32) esar[0] << 8) | esar[1];
    s = (s << 1); if (s > 0xFFFFu) s -= 0xFFFFu;
    s += ((uint32) esar[2] << 8) | esar[3];
    if (s > 0xFFFFu) s -= 0xFFFFu;
    s = (s << 1); if (s > 0xFFFFu) s -= 0xFFFFu;
    s += ((uint32) esar[4] << 8) | esar[5];
    if (s > 0xFFFFu) s -= 0xFFFFu;
    if (s == 0xFFFFu) s = 0u;
    esar[6] = (uint8) (s >> 8);
    esar[7] = (uint8) (s & 0xFFu);
    for (k = 0; k < 8u; k++) {
        esar[15u - k] = esar[k];
        esar[16u + k] = esar[k];
        esar[24u + k] = pat[k];
        }
    *val = (t_uint64) esar[idx];
    if (idx == 0u || idx == 6u || idx == 24u || idx == 31u)
        sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC RD ESAR[%u] -> 0x%02X\n", idx, esar[idx]);
    return;
    }
if (off == 0xC0000u) { *val = lance_rd (0u); return; }
if (off == 0xC0004u) { *val = lance_rd (1u); return; }
if (off >= 0x100000u && off < 0x100020u) {              /* SCC0 */
    uint32 ch = (off & 0x08u) ? 0u : 1u;                /* +0x00=Ch B(COMM1), +0x10=Ch A */
    *val = ((t_uint64) scc_rd (ch, (off & 0x04u) != 0u)) << 8;
    return;
    }
if (off >= 0x180000u && off < 0x180020u) {              /* SCC1 */
    uint32 ch = (off & 0x08u) ? 2u : 3u;
    *val = ((t_uint64) scc_rd (ch, (off & 0x04u) != 0u)) << 8;
    return;
    }
if (off >= 0x200000u && off < 0x200400u) {              /* TOY/RTC */
    uint32 idx = (off >> 2) & 0x7Fu;
    if (idx <= 0x09u && !(rtc_ram[0x0B] & 0x80u)) rtc_sync_to_ram ();
    *val = rtc_ram[idx];
    if (idx == 0x0Cu) {
        static uint32 rtc_c_rds = 0;
        rtc_c_rds++;
        if (rtc_c_rds <= 5u || (rtc_c_rds % 500u) == 0u)
            sim_debug (DEC3000_DBG_RTC, &dec3000_dev, "RTC RD [0x0C] #%u -> 0x%02X (int_req2=%u)\n",
                       rtc_c_rds, (uint8) *val, int_req[2]);
        rtc_ram[0x0C] = 0;
        int_req[2] = 0u;
        alpha_irq_dirty = 1u;
        }
    return;
    }
sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC RD unhandled off=0x%06X\n", off);
}

static void ioasic_reg_wr (uint32 off, t_uint64 dat)
{
if (off == 0x40020u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR LANCE_DMAPTR <- 0x%08X\n", (uint32) dat);
    lance_dmaptr = (uint32) dat;
    return;
    }
if (off == 0x40030u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR COMM1_XDMA <- 0x%08X\n", (uint32) dat);
    comm1_xdma_ptr = (uint32) dat;
    return;
    }
if (off == 0x40040u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR COMM1_RDMA <- 0x%08X\n", (uint32) dat);
    comm1_rdma_ptr = (uint32) dat;
    return;
    }
if (off == 0x40050u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR COMM2_XDMA <- 0x%08X\n", (uint32) dat);
    comm2_xdma_ptr = (uint32) dat;
    return;
    }
if (off == 0x40060u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR COMM2_RDMA <- 0x%08X\n", (uint32) dat);
    comm2_rdma_ptr = (uint32) dat;
    return;
    }
if (off == 0x40100u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR SSR <- 0x%08X (was 0x%08X)\n", (uint32) dat, ioasic_ssr);
    ioasic_ssr = (uint32) dat;
    ioasic_drain_comm_tx (&comm1_xdma_ptr, 0x80000000u, 0x80000000u, TRUE);
    ioasic_drain_comm_tx (&comm2_xdma_ptr, 0x20000000u, 0x08000000u, TRUE);
    return;
    }
if (off == 0x40110u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR SIR <- 0x%08X (was 0x%08X)\n", (uint32) dat, ioasic_sir);
    ioasic_sir &= (uint32) dat;
    kn15aa_eval_irq ();
    return;
    }
if (off == 0x40120u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR SIMR <- 0x%08X (was 0x%08X)\n", (uint32) dat, ioasic_simr);
    ioasic_simr = (uint32) dat;
    kn15aa_eval_irq ();
    return;
    }
if (off == 0xC0000u) {
    sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR LANCE RDP <- 0x%04X (rap=%u)\n", (uint16) dat, lance_rap);
    lance_wr (0u, (uint16) dat);
    return;
    }
if (off == 0xC0004u) {
    lance_wr (1u, (uint16) dat);
    return;
    }
if (off >= 0x100000u && off < 0x100020u) {
    uint32 ch = (off & 0x08u) ? 0u : 1u;
    scc_wr (ch, (off & 0x04u) != 0u, (uint8) ((dat >> 8) & 0xFFu));
    return;
    }
if (off >= 0x180000u && off < 0x180020u) {
    uint32 ch = (off & 0x08u) ? 2u : 3u;
    scc_wr (ch, (off & 0x04u) != 0u, (uint8) ((dat >> 8) & 0xFFu));
    return;
    }
if (off >= 0x200000u && off < 0x200400u) {
    uint32 idx = (off >> 2) & 0x7Fu;
    if (idx >= 0x0Au && idx <= 0x0Du)
        sim_debug (DEC3000_DBG_RTC, &dec3000_dev, "RTC WR [0x%02X] <- 0x%02X\n", idx, (uint8) dat);
    if (idx != 0x0Cu && idx != 0x0Du) rtc_ram[idx] = (uint8) dat;
    return;
    }
sim_debug (DEC3000_DBG_IOASIC, &dec3000_dev, "IOASIC WR unhandled off=0x%06X <- 0x%08X\n", off, (uint32) dat);
}

t_bool ReadIO (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
*val = 0;
if (alpha_hostfs_read (pa, val, lnt))
    return TRUE;
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE)) {
    t_uint64 off = pa - ROMBASE, v = 0;
    uint32 i, nbytes = 1u << (lnt & 3u);
    for (i = 0; i < nbytes && (off + i) < ROMSIZE; i++)
        v |= ((t_uint64) dec3000_rom[off + i]) << (i * 8u);
    *val = v;
    return TRUE;
    }
if (pa == KN15AA_IOSLOT)      { *val = kn15aa_ioslot; return TRUE; }
if (pa == KN15AA_IOSLOT_MASK) { *val = kn15aa_ioslot_mask; return TRUE; }
if (pa == KN15AA_IMR_RD)      { *val = kn15aa_imr; return TRUE; }
if (pa == KN15AA_IR)          { *val = kn15aa_read_ir_val (); return TRUE; }
/*
 * NetBSD/alpha (tc_3000_500_iointr) reads KN15AA TC interrupt + error status
 * at 0x1D4C00000 (low bits 0..8 = slot IRQs, high bits 19..31 = TC/DMA errors),
 * whereas Digital UNIX 4.0E reads 0x1D4800000. Returning 0 for the high error
 * bits and kn15aa_read_ir_val() for the low slot bits prevents both the TC
 * error storm (from the default 0xFFFFFFFF fallback) and lost TCDS/IOASIC IRQs.
 */
if (pa == KN15AA_ERR)         { *val = kn15aa_read_ir_val (); return TRUE; }
if (pa >= KN15AA_SGMAP_BASE && pa < KN15AA_IMR_WR) {
    uint32 idx = (uint32) ((pa - KN15AA_SGMAP_BASE) >> 2) & 0x7FFFu;
    *val = kn15aa_sgmap[idx];
    return TRUE;
    }
if (cfb_enabled && pa >= CFB_DENSE_BASE && pa < CFB_DENSE_END) {
    uint32 off = (uint32) (pa - CFB_DENSE_BASE);
    if (off >= 0x200000u && off < (0x200000u + CFB_VRAM_SIZE)) {
        uint32 vo = off - 0x200000u, nb = (lnt <= L_QUAD) ? (1u << lnt) : 4u, i;
        t_uint64 v = 0;
        for (i = 0; i < nb && (vo + i) < CFB_VRAM_SIZE; i++)
            v |= ((t_uint64) cfb_vram[vo + i]) << (i * 8u);
        *val = v;
        return TRUE;
        }
    if (off >= 0x1C0000u && off < 0x1C0010u) { *val = bt459_rd ((off >> 2) & 3u); return TRUE; }
    if (off >= 0x100000u && off < 0x180000u) { *val = sfb_regs[(off >> 2) & 63u]; return TRUE; }
    if (off == 0x080000u) { cfb_irq = FALSE; kn15aa_eval_irq (); return TRUE; }
    /* EV4 has no BWX (LDBU): NetBSD/OpenBSD tc_checkslot() reads TC option ROM bytes via
     * 64-bit LDQ_U + EXTBL in dense space, so pack both 32-bit words on L_QUAD reads. */
    *val = (lnt == L_QUAD) ?
        (((t_uint64) cfb_rom_rd (off)) | (((t_uint64) cfb_rom_rd (off + 4u)) << 32)) :
        ((t_uint64) cfb_rom_rd (off));
    return TRUE;
    }
if (cfb_enabled && pa >= CFB_SPARSE_BASE && pa < CFB_SPARSE_END) {
    uint32 off = (uint32) ((pa - CFB_SPARSE_BASE) >> 1);
    if (off >= 0x200000u && off < (0x200000u + CFB_VRAM_SIZE)) {
        uint32 vo = off - 0x200000u, nb = (lnt <= L_QUAD) ? (1u << lnt) : 4u, i;
        t_uint64 v = 0;
        for (i = 0; i < nb && (vo + i) < CFB_VRAM_SIZE; i++)
            v |= ((t_uint64) cfb_vram[vo + i]) << (i * 8u);
        *val = v;
        return TRUE;
        }
    if (off >= 0x1C0000u && off < 0x1C0010u) { *val = bt459_rd ((off >> 2) & 3u); return TRUE; }
    if (off >= 0x100000u && off < 0x180000u) { *val = sfb_regs[(off >> 2) & 63u]; return TRUE; }
    if (off == 0x080000u) { cfb_irq = FALSE; kn15aa_eval_irq (); return TRUE; }
    *val = cfb_rom_rd (off);
    return TRUE;
    }
if (pa >= TCDS_SPARSE_BASE && pa < TCDS_SPARSE_END) {
    tcds_reg_rd ((uint32) ((pa - TCDS_SPARSE_BASE) >> 1), val);
    return TRUE;
    }
if (pa >= TCDS_DENSE_BASE && pa < TCDS_DENSE_END) {
    uint32 off = (uint32) (pa - TCDS_DENSE_BASE);
    tcds_reg_rd (off, val);
    if (lnt == L_QUAD && (off < 0x1000u || off >= 0x3C0000u)) {
        t_uint64 hi = 0;
        tcds_reg_rd (off + 4u, &hi);
        *val = (*val & 0xFFFFFFFFULL) | (hi << 32);
        }
    return TRUE;
    }
if (pa >= IOASIC_DENSE_BASE && pa < IOASIC_DENSE_END) {
    uint32 off = (uint32) (pa - IOASIC_DENSE_BASE);
    ioasic_reg_rd (off, val);
    /*
     * EV4 has no BWX (LDBU): NetBSD/OpenBSD le_ioasic_attach() (ESAR at
     * +0x80000..+0x8001F) and mcclock_ioasic_read() (MC146818 TOY/RTC at
     * +0x200000..+0x2003FF) read stride-4 byte registers via 64-bit LDQ_U +
     * EXTBL in dense space, expecting odd registers in bits <63:32>.
     */
    if (lnt == L_QUAD &&
        ((off >= 0x80000u && off < 0x80080u) ||
         (off >= 0x200000u && off < 0x200400u))) {
        t_uint64 hi = 0;
        ioasic_reg_rd (off + 4u, &hi);
        *val = (*val & 0xFFFFFFFFULL) | (hi << 32);
        }
    return TRUE;
    }
if (pa >= IOASIC_SPARSE_BASE && pa < IOASIC_SPARSE_END) {
    ioasic_reg_rd ((uint32) ((pa - IOASIC_SPARSE_BASE) >> 1), val);
    return TRUE;
    }
*val = (lnt == L_BYTE) ? 0xFFULL : ((lnt == L_WORD) ? 0xFFFFULL : 0xFFFFFFFFULL);
return TRUE;
}

t_bool WriteIO (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
(void) lnt;
if (alpha_hostfs_write (pa, dat, lnt))
    return TRUE;
if (pa == KN15AA_IOSLOT)      {
    sim_debug (TCDS_DBG_DMA, &dka_dev, "KN15AA WR IOSLOT <- 0x%08X\n", (uint32) dat);
    kn15aa_ioslot = (uint32) dat;
    return TRUE;
    }
if (pa == KN15AA_IOSLOT_MASK) { kn15aa_ioslot_mask = (uint32) dat; return TRUE; }
if (pa == KN15AA_IMR_WR) {
    sim_debug (DEC3000_DBG_KN15AA, &dec3000_dev, "KN15AA WR IMR <- 0x%02X (was 0x%02X)\n", (uint32) dat & 0xFFu, kn15aa_imr);
    kn15aa_imr = (uint32) dat & 0xFFu;
    kn15aa_eval_irq ();
    return TRUE;
    }
if (pa == KN15AA_ERR)         { return TRUE; }
if (pa >= KN15AA_SGMAP_BASE && pa < KN15AA_IMR_WR) {
    uint32 idx = (uint32) ((pa - KN15AA_SGMAP_BASE) >> 2) & 0x7FFFu;
    if (idx < 8u)
        sim_debug (TCDS_DBG_DMA, &dka_dev, "KN15AA WR SGMAP[%u] <- 0x%08X\n", idx, (uint32) dat);
    kn15aa_sgmap[idx] = (uint32) dat;
    return TRUE;
    }
if (pa >= KN15AA_SGMAP2_BASE && pa < KN15AA_SGMAP2_END) {
    /* OpenBSD/alpha 8.0 writes KN15AA TC S/G PTEs at 0x1D5000000 (stride 8, V=bit<23>, PFN=bits<22:4>). */
    uint32 idx = (uint32) ((pa - KN15AA_SGMAP2_BASE) >> 3) & 0x7FFFu;
    if (idx < 8u)
        sim_debug (TCDS_DBG_DMA, &dka_dev, "KN15AA WR SGMAP2[%u] <- 0x%08X\n", idx, (uint32) dat);
    kn15aa_sgmap[idx] = ((uint32) dat & 0x00800000u) ? (((uint32) dat >> 4) & 0x0007FFFFu) : 0u;
    return TRUE;
    }
if (cfb_enabled && pa >= CFB_DENSE_BASE && pa < CFB_DENSE_END) {
    uint32 off = (uint32) (pa - CFB_DENSE_BASE);
    if (off >= 0x200000u && off < (0x200000u + CFB_VRAM_SIZE)) {
        uint32 vo = off - 0x200000u;
        uint32 nb = (lnt <= L_QUAD) ? (1u << lnt) : 4u;
        if (lnt == L_QUAD) {
            cfb_sfb_vram_wr32 (vo, (uint32) dat, 4u);
            cfb_sfb_vram_wr32 (vo + 4u, (uint32) (dat >> 32), 4u);
            }
        else {
            cfb_sfb_vram_wr32 (vo, (uint32) dat, nb);
            }
        return TRUE;
        }
    if (off >= 0x1C0000u && off < 0x1C0010u) { bt459_wr ((off >> 2) & 3u, (uint8) dat); return TRUE; }
    if (off >= 0x180000u && off < 0x1C0000u) { cfb_irq = FALSE; kn15aa_eval_irq (); return TRUE; }
    if (off >= 0x100000u && off < 0x180000u) { cfb_sfb_reg_wr ((off >> 2) & 63u, (uint32) dat); return TRUE; }
    if (off >= 0x080000u && off < 0x0C0000u) { cfb_irq = FALSE; kn15aa_eval_irq (); return TRUE; }
    return TRUE;
    }
if (cfb_enabled && pa >= CFB_SPARSE_BASE && pa < CFB_SPARSE_END) {
    uint32 off = (uint32) ((pa - CFB_SPARSE_BASE) >> 1);
    if (off >= 0x200000u && off < (0x200000u + CFB_VRAM_SIZE)) {
        uint32 vo = off - 0x200000u;
        uint32 nb = (lnt >= L_LONG) ? 4u : (1u << lnt);
        cfb_sfb_vram_wr32 (vo, (uint32) dat, nb);
        return TRUE;
        }
    if (off >= 0x1C0000u && off < 0x1C0010u) { bt459_wr ((off >> 2) & 3u, (uint8) dat); return TRUE; }
    if (off >= 0x180000u && off < 0x1C0000u) { cfb_irq = FALSE; kn15aa_eval_irq (); return TRUE; }
    if (off >= 0x100000u && off < 0x180000u) { cfb_sfb_reg_wr ((off >> 2) & 63u, (uint32) dat); return TRUE; }
    if (off >= 0x080000u && off < 0x0C0000u) { cfb_irq = FALSE; kn15aa_eval_irq (); return TRUE; }
    return TRUE;
    }
if (pa >= TCDS_SPARSE_BASE && pa < TCDS_SPARSE_END) {
    tcds_reg_wr ((uint32) ((pa - TCDS_SPARSE_BASE) >> 1), dat);
    return TRUE;
    }
if (pa >= TCDS_DENSE_BASE && pa < TCDS_DENSE_END) {
    tcds_reg_wr ((uint32) (pa - TCDS_DENSE_BASE), dat);
    return TRUE;
    }
if (pa >= IOASIC_DENSE_BASE && pa < IOASIC_DENSE_END) {
    uint32 off = (uint32) (pa - IOASIC_DENSE_BASE);
    /*
     * EV4 has no BWX (STB): OpenBSD/NetBSD mcclock_ioasic_write() modifies
     * stride-4 MC146818 registers in dense space via LDQ_U + INSBL + STQ_U,
     * placing odd registers in bits <63:32> of the 64-bit store.
     */
    if (lnt == L_QUAD && off >= 0x200000u && off < 0x200400u) {
        ioasic_reg_wr (off, dat & 0xFFFFFFFFULL);
        ioasic_reg_wr (off + 4u, dat >> 32);
        }
    else {
        ioasic_reg_wr (off, dat);
        }
    return TRUE;
    }
if (pa >= IOASIC_SPARSE_BASE && pa < IOASIC_SPARSE_END) {
    ioasic_reg_wr ((uint32) ((pa - IOASIC_SPARSE_BASE) >> 1), dat);
    return TRUE;
    }
return TRUE;
}

/* ======================================================================
   6. SRM Console Callbacks (srm_try_ccb) & Device Registration
   ====================================================================== */

extern t_uint64 trans_c (t_uint64 va);

static t_uint64 ccb_va_to_pa (t_uint64 va)
{
t_uint64 pa, ptbr, pte1, pte2, pte3;
uint32 l1, l2, l3;
if (((va >> 41) & 0x7FFFFFULL) == 0x7FFFFEULL) return va & PA_MASK;
pa = trans_c (va);
if (pa != M64) return pa;
ptbr = (ev5_paltemp[20] != 0ULL) ? (ev5_paltemp[20] & PA_MASK)
                                 : ((ev5_paltemp[12] << 13) & PA_MASK);
if (ptbr == 0ULL) return va & PA_MASK;
l1 = (uint32) ((va >> 33) & 0x3FFu);
l2 = (uint32) ((va >> 23) & 0x3FFu);
l3 = (uint32) ((va >> 13) & 0x3FFu);
pa = ptbr + ((t_uint64) l1 * 8ULL);
if (!ADDR_IS_MEM (pa)) return va & PA_MASK;
pte1 = M[pa >> 3];
if (!(pte1 & 1ULL)) return va & PA_MASK;
pa = ((pte1 >> 32) << 13) + ((t_uint64) l2 * 8ULL);
if (!ADDR_IS_MEM (pa)) return va & PA_MASK;
pte2 = M[pa >> 3];
if (!(pte2 & 1ULL)) return va & PA_MASK;
pa = ((pte2 >> 32) << 13) + ((t_uint64) l3 * 8ULL);
if (!ADDR_IS_MEM (pa)) return va & PA_MASK;
pte3 = M[pa >> 3];
if (!(pte3 & 1ULL)) return va & PA_MASK;
return ((pte3 >> 32) << 13) | (va & 0x1FFFULL);
}

static uint32 ccb_boot_unit = 4u;
static t_bool ccb_boot_single = FALSE;

t_bool srm_try_ccb (void)
{
uint32 func;
t_uint64 ret = 0ULL;
if (R[25] != 0x43434200ULL) return FALSE;
func = (uint32) (R[16] & 0xFFFFFFFFu);
switch (func) {
    case 0x01u:                                         /* CCB_GETC */
        if (scc_ch[3].rbr_cnt > 0u) {
            ret = scc_rd (3u, 1u);
            alpha_smp_note_uart_activity ();
            }
        else if (scc_ch[1].rbr_cnt > 0u) {
            ret = scc_rd (1u, 1u);
            alpha_smp_note_uart_activity ();
            }
        else {
            int32 c = sim_poll_kbd ();
            if (c >= SCPE_KFLAG) {
                ret = (t_uint64) (c & 0x7Fu);
                alpha_smp_note_uart_activity ();
                }
            else {
                ret = 0x8000000000000000ULL;
                alpha_smp_note_uart_poll (1u);
                alpha_smp_check_idle_park ();
                }
            }
        break;
    case 0x02u: {                                       /* CCB_PUTS */
        /*
         * Route CCB_PUTS through scc_wr() (COMM2 / SCC1 Ch B) rather than calling
         * sim_putchar() directly so Z85C30 TX interrupts (SIR_SCC1 -> SCB 0x800)
         * fire when enabled via CCB_SET_TERM_INT. On DEC 3000 (KN15AA), both
         * Digital UNIX 4.0E and OpenVMS V7.3 SYS$CPU_ROUTINES_0402.EXE bind
         * the serial console TX/RX handlers to SCC1 (R4+0x2C / R4+0x30), leaving
         * SCC0 (R4+0x28) empty.
         */
        t_uint64 va = R[18];
        uint32 len = (uint32) (R[19] & 0xFFFFu), i;
        {
            static uint32 ccb_puts_dbg = 0;
            if (ccb_puts_dbg < 20u) {
                ccb_puts_dbg++;
                sim_debug (DEC3000_DBG_SCC, &dec3000_dev,
                           "CCB_PUTS len=%u (wr1=0x%02X wr9=0x%02X simr=0x%08X)\n",
                           len, scc_ch[3].wr[1], scc_ch[3].wr[9], ioasic_simr);
                }
        }
        for (i = 0; i < len; i++) {
            t_uint64 pa = ccb_va_to_pa (va + i);
            uint8 ch = ADDR_IS_MEM (pa) ? (uint8) ((M[pa >> 3] >> ((pa & 7u) * 8u)) & 0xFFu) : 0;
            scc_wr (3u, 1u, ch);
            }
        if (len > 0u && (scc_ch[3].wr[1] & 0x02u))
            scc_ch[3].ccb_tx_ack = TRUE;
        ret = (t_uint64) len;
        break;
        }
    case 0x03u:                                         /* CCB_RESET_TERM */
    case 0x05u:                                         /* CCB_SET_TERM_CTL */
    case 0x20u:                                         /* CCB_SET_ENV */
    case 0x21u:                                         /* CCB_RESET_ENV */
    case 0x23u:                                         /* CCB_SAVE_ENV */
        ret = 0ULL;
        break;
    case 0x04u: {                                       /* CCB_SET_TERM_INT */
        uint32 mask = (uint32) (R[18] & 0xFFFFFFFFu);
        uint32 tx_mode = mask & 3u;
        uint32 rx_mode = (mask >> 8) & 3u;
        sim_debug (DEC3000_DBG_SCC, &dec3000_dev,
                   "CCB_SET_TERM_INT mask=0x%08X (tx=%u rx=%u)\n",
                   mask, tx_mode, rx_mode);
        if (tx_mode == 0u)      scc_ch[3].wr[1] &= (uint8) ~0x02u;
        else if (tx_mode != 3u) scc_ch[3].wr[1] |= 0x02u;
        if (rx_mode == 0u)      scc_ch[3].wr[1] &= (uint8) ~0x10u;
        else if (rx_mode != 3u) scc_ch[3].wr[1] |= 0x10u;
        if (scc_ch[3].wr[1] & 0x12u) {
            scc_ch[2].wr[9] |= 0x08u;
            scc_ch[3].wr[9] |= 0x08u;
            ioasic_simr |= 0x00000080u;                 /* Unmask SIR_SCC1 in IOASIC SIMR */
            }
        else {
            ioasic_simr &= ~0x00000080u;
            }
        scc_eval_irq (3u);
        ret = 0ULL;
        break;
        }
    case 0x10u: {                                       /* CCB_OPEN */
        t_uint64 va = R[17];
        uint32 len = (uint32) (R[18] & 0xFFu), i;
        char dev[64];
        for (i = 0; i < len && i < 63u; i++) {
            t_uint64 pa = ccb_va_to_pa (va + i);
            dev[i] = ADDR_IS_MEM (pa) ? (char) ((M[pa >> 3] >> ((pa & 7u) * 8u)) & 0xFFu) : 0;
            }
        dev[i] = 0;
        if (strncmp (dev, "DKA", 3) == 0 && dev[3] >= '0' && dev[3] <= '6') {
            ccb_boot_unit = (uint32) (dev[3] - '0');
            }
        else if (strncmp (dev, "SCSI", 4) == 0) {
            unsigned bus = 0, slot = 0, chan = 0, tid = 0;
            if (sscanf (dev, "SCSI %u %u %u %u", &bus, &slot, &chan, &tid) == 4 && tid <= 6u)
                ccb_boot_unit = tid;
            else
                ccb_boot_unit = 0u;
            }
        else {
            ccb_boot_unit = 0u;
            }
        if (strstr (dev, " S") != NULL) ccb_boot_single = TRUE;
        else if (strncmp (dev, "DKA", 3) == 0) ccb_boot_single = FALSE;
        ret = 1ULL;
        break;
        }
    case 0x11u:                                         /* CCB_CLOSE */
        ret = 0ULL;
        break;
    case 0x13u: {                                       /* CCB_READ */
        uint32 ch = (uint32) (R[17] & 7u);
        uint32 cnt = (uint32) (R[18] & 0xFFFFFFFFu);
        t_uint64 buf_va = R[19];
        t_offset lba = (t_offset) R[20];
        uint32 unit = (ch == 1u) ? ccb_boot_unit : 4u;
        uint32 sec_sz = (unit == 4u) ? 2048u : 512u;
        uint8 tmp[8192];
        uint32 done = 0;
        while (done < cnt) {
            uint32 chunk = cnt - done, got = 0, pos = 0;
            if (chunk > sizeof (tmp)) chunk = sizeof (tmp);
            alpha_disk_read_bytes (&dka_units[unit], lba * 512 + done, tmp, chunk, &got);
            while (pos < got) {
                t_uint64 va = buf_va + done + pos;
                t_uint64 pa = ccb_va_to_pa (va);
                uint32 p_rem = 0x2000u - (uint32) (va & 0x1FFFu);
                uint32 seg = ((got - pos) < p_rem) ? (got - pos) : p_rem;
                if (ADDR_IS_MEM (pa) && ((t_uint64) seg <= (MEMSIZE - pa))) {
#if ALPHA_HOST_LITTLE_ENDIAN
                    memcpy ((uint8 *) M + pa, tmp + pos, seg);
                    alpha_ifetch_invalidate_phys (pa, (t_uint64) seg);
#else
                    uint32 j;
                    for (j = 0; j < seg; j++) WritePB (pa + j, tmp[pos + j]);
#endif
                    }
                pos += seg;
                }
            done += got;
            if (got < chunk) break;
            }
        (void) sec_sz;
        ret = (t_uint64) done;
        break;
        }
    case 0x14u:                                         /* CCB_WRITE */
        ret = R[18];
        break;
    case 0x22u: {                                       /* CCB_GET_ENV */
        uint32 var = (uint32) (R[17] & 0xFFu);
        t_uint64 va = R[18];
        uint32 maxl = (uint32) (R[19] & 0xFFFFFFFFu), i;
        const char *val = NULL;
        static char boot_dev_str[16];
        static char boot_path_str[32];
        if (var == 0x01u) val = "B";
        else if (var == 0x02u || var == 0x03u) {
            if (ccb_boot_unit == 0u) val = "DKA0";
            else {
                snprintf (boot_dev_str, sizeof (boot_dev_str), "DKA%u00", ccb_boot_unit);
                val = boot_dev_str;
                }
            }
        else if (var == 0x04u) {
            snprintf (boot_path_str, sizeof (boot_path_str), "SCSI 0 6 0 %u %u 0 0",
                      ccb_boot_unit, ccb_boot_unit * 100u);
            val = boot_path_str;
            }
        else if (var == 0x07u || var == 0x08u) {
            /*
             * Match alcor_io.c: parse optional "-fl <flags>" from the SRM
             * command buffer at PA 0x7E000 (e.g., "b dka100 -fl 0,0" for
             * OpenVMS SYS0; without it, APB treats default "A" as [SYSA.]).
             * Preserve existing fallback ("", "S", "A") when -fl is omitted
             * so DU 4.0E / BSD boot behavior is unchanged.
             */
            static char osflags[32];
            char cmd[128];
            uint32 k, fi = 0;
            osflags[0] = '\0';
            for (k = 0; k < sizeof (cmd) - 1u; k++) {
                uint8 ch = ReadPB (0x7E000ULL + k);
                cmd[k] = (char) ch;
                if (ch == 0u) break;
                }
            cmd[k] = '\0';
            for (k = 0; cmd[k] != '\0'; k++) {
                if (cmd[k] == '-' && (cmd[k + 1] == 'f' || cmd[k + 1] == 'F') &&
                    (cmd[k + 2] == 'l' || cmd[k + 2] == 'L')) {
                    uint32 p = k + 3u;
                    while (cmd[p] == ' ' || cmd[p] == '\t') p++;
                    while (cmd[p] != '\0' && cmd[p] != ' ' && cmd[p] != '\t' &&
                           fi < sizeof (osflags) - 1u)
                        osflags[fi++] = cmd[p++];
                    osflags[fi] = '\0';
                    break;
                    }
                }
            val = (fi > 0u) ? osflags :
                  ((ccb_boot_unit == 4u) ? "" : (ccb_boot_single ? "S" : "A"));
            }
        else if (var == 0x09u) val = "ON";
        else if (var == 0x0Fu) val = "0";
        else if (var == 0x12u) val = "serial";
        /*
         * Workaround/SRM contract for DEC 3000 (KN15AA) Dual TCDS SCSI:
         * Digital UNIX 4.0E queries system-specific SRM env var 0x42 to obtain
         * both onboard NCR 53C94 host IDs as a space-separated pair ("<id0> <id1>").
         * Without it, DU 4.0E programs scsi0 CFG1=0x10 (host ID 0), skipping target 0
         * (DKA0/rz0) during bus probe and failing the installer when only DKA0+DKA4
         * are attached. Returning "7 7" sets both scsi0 and scsi1 host IDs to 7.
         */
        else if (var == 0x42u) val = "7 7";
        sim_debug (TCDS_DBG_REG, &dka_dev, "CCB_GET_ENV var=0x%02X -> %s\n",
                   var, val ? val : "<UNDEF>");
        if (val == NULL) {
            ret = 0x8000000000000000ULL;
            break;
            }
        for (i = 0; val[i] && i < maxl; i++) {
            t_uint64 pa = ccb_va_to_pa (va + i);
            if (ADDR_IS_MEM (pa)) WritePB (pa, (uint8) val[i]);
            }
        if (i < maxl) {
            t_uint64 pa = ccb_va_to_pa (va + i);
            if (ADDR_IS_MEM (pa)) WritePB (pa, 0);
            }
        ret = (t_uint64) i;
        break;
        }
    default:
        return FALSE;
    }
R[0] = ret;
return TRUE;
}

static t_stat dec3000_reset (DEVICE *dptr)
{
(void) dptr;
kn15aa_ioslot = 0;
kn15aa_ioslot_mask = 0;
kn15aa_imr = 0x3Fu;
memset (kn15aa_sgmap, 0, sizeof (kn15aa_sgmap));
ioasic_ssr = ioasic_sir = ioasic_simr = 0;
comm1_xdma_ptr = comm1_rdma_ptr = comm2_xdma_ptr = comm2_rdma_ptr = 0;
lance_dmaptr = 0;
ccb_boot_single = FALSE;
tcds_cir = tcds_imer = 0;
memset (asc, 0, sizeof (asc));
asc[0].regs[8] = 0x07u; asc[1].regs[8] = 0x07u;
int_req[1] = 0u;
alpha_irq_dirty = 1u;
return SCPE_OK;
}

static UNIT rom_unit = { UDATA (NULL, UNIT_ATTABLE + UNIT_ROABLE, ROMSIZE) };
DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, NULL, 1, 16, 21, 1, 16, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

static UNIT dec3000_unit = { UDATA (NULL, 0, 0) };
DEVICE dec3000_dev = {
    "DEC3000", &dec3000_unit, NULL, NULL, 1, 16, 8, 1, 16, 8,
    NULL, NULL, &dec3000_reset, NULL, NULL, NULL, NULL,
    DEV_DEBUG, 0, dec3000_debug, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* Stubs for shared alpha_periph.c */
t_uint64 pyxis_int_mask = 0;
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len) { (void) pci_addr; (void) buf; (void) len; return FALSE; }
t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len) { (void) pci_addr; (void) buf; (void) len; return FALSE; }
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit) { (void) cfg3c; return default_bit; }
void pyxis_set_irq (uint32 irq, t_bool active) { (void) irq; (void) active; }
void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active) { (void) cfg3c; (void) default_bit; (void) asserted_bit; (void) active; }
/* alpha_pci_cfg_wr_bytes() is provided by shared alpha_cia.c */
void isa_set_irq_ext (uint32 irq, t_bool active) { (void) irq; (void) active; }

t_bool alpha_dec3000_get_ln_mac (uint8 out[6])
{
if (out == NULL)
    return FALSE;
memcpy (out, ln_esar_mac, 6);
return TRUE;
}

t_bool alpha_dec3000_cfb_enabled (void)
{
return cfb_enabled;
}
