/* dec3000_io.c: DEC 3000 (KN15AA, EV4 + TURBOchannel) I/O, IOASIC, SCC & TCDS

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause
*/

#include "alpha_defs.h"
#include "alpha_sys_defs.h"
#include "sim_disk.h"
#include <ctype.h>
#include <time.h>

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

static uint32 tcds_cir = 0;
static uint32 tcds_imer = 0;

static uint8 dec3000_rom[ROMSIZE];

static uint32 kn15aa_read_ir_val (void)
{
uint32 ir = 0;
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
rtc_ram[0x09] = rtc_to_fmt ((tm->tm_year >= 52) ? (tm->tm_year - 52) : (tm->tm_year % 100));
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
} SCC_CH;

static SCC_CH scc_ch[4];                                /* 0=mouse,1=comm1,2=kybd,3=comm2 */

static void ioasic_drain_comm_tx (uint32 *ptr_reg, uint32 ssr_bit, uint32 sir_bit, t_bool is_cons)
{
if (!(ioasic_ssr & ssr_bit)) return;
while (1) {
    t_uint64 pa = ((t_uint64) (*ptr_reg >> 3)) & PA_MASK;
    uint32 word;
    uint8 ch;
    if (!ADDR_IS_MEM (pa)) break;
    word = (uint32) ((M[pa >> 3] >> ((pa & 4u) * 8u)) & 0xFFFFFFFFu);
    ch = (uint8) ((word >> 8) & 0xFFu);
    if (is_cons && ch != 0u) sim_putchar (ch);
    *ptr_reg += 4u << 3;
    if ((*ptr_reg & 0x7FFFu) == 0u) break;
    }
ioasic_ssr &= ~ssr_bit;
ioasic_sir |= sir_bit;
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
    if (c->rbr_cnt == 0u) {
        ioasic_sir &= ~c->sir_bit;
        kn15aa_eval_irq ();
        }
    return v;
    }
else {
    uint8 r = c->reg_ptr;
    c->reg_ptr = 0;
    if (r == 0u) return 0x6Cu | ((c->rbr_cnt > 0u) ? 0x01u : 0x00u);
    if (r == 1u) return 0x01u;
    if (r == 3u) return (c->rbr_cnt > 0u) ? 0x20u : 0x00u;
    return c->wr[r & 15u];
    }
}

static void scc_wr (uint32 ch, uint32 is_data, uint8 v)
{
SCC_CH *c = &scc_ch[ch & 3u];
if (is_data) {
    if (ch == 1u || ch == 3u) sim_putchar (v);
    return;
    }
if (c->reg_ptr == 0u) {
    if ((v & 0x38u) == 0x28u) {                         /* Reset Tx Int Pending */
        ioasic_sir &= ~c->sir_bit;
        kn15aa_eval_irq ();
        }
    c->reg_ptr = v & 0x0Fu;
    }
else {
    c->wr[c->reg_ptr & 15u] = v;
    c->reg_ptr = 0;
    }
}

static t_stat tti_svc (UNIT *uptr)
{
int32 ch = sim_poll_kbd ();
sim_clock_coschedule (uptr, 1000);
if (ch < SCPE_KFLAG) return (ch == SCPE_OK) ? SCPE_OK : ch;
ch &= 0x7F;
if (ioasic_ssr & 0x40000000u) {                         /* SSR_COMM1_REN */
    t_uint64 pa = ((t_uint64) (comm1_rdma_ptr >> 3)) & PA_MASK;
    if (ADDR_IS_MEM (pa)) {
        uint32 shift = (uint32) ((pa & 4u) * 8u);
        t_uint64 word = ((t_uint64) ((uint32) ch << 8)) << shift;
        M[pa >> 3] = (M[pa >> 3] & ~(0xFFFFFFFFULL << shift)) | word;
        comm1_rdma_ptr += 4u << 3;
        ioasic_sir |= 0x20000000u;                      /* SIR_COMM1_RINT */
        kn15aa_eval_irq ();
        return SCPE_OK;
        }
    }
if (ioasic_ssr & 0x10000000u) {                         /* SSR_COMM2_REN */
    t_uint64 pa = ((t_uint64) (comm2_rdma_ptr >> 3)) & PA_MASK;
    if (ADDR_IS_MEM (pa)) {
        uint32 shift = (uint32) ((pa & 4u) * 8u);
        t_uint64 word = ((t_uint64) ((uint32) ch << 8)) << shift;
        M[pa >> 3] = (M[pa >> 3] & ~(0xFFFFFFFFULL << shift)) | word;
        comm2_rdma_ptr += 4u << 3;
        ioasic_sir |= 0x02000000u;                      /* SIR_COMM2_RINT */
        kn15aa_eval_irq ();
        return SCPE_OK;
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
return SCPE_OK;
}

static t_stat tti_reset (DEVICE *dptr)
{
(void) dptr;
memset (scc_ch, 0, sizeof (scc_ch));
scc_ch[0].sir_bit = 0x00000040u;                        /* SIR_SCC0 */
scc_ch[1].sir_bit = 0x00000040u;
scc_ch[2].sir_bit = 0x00000080u;                        /* SIR_SCC1 */
scc_ch[3].sir_bit = 0x00000080u;
sim_activate (&dptr->units[0], 1000);
return SCPE_OK;
}

static UNIT tti_unit = { UDATA (&tti_svc, UNIT_IDLE, 0) };
DEVICE tti_dev = {
    "TTI", &tti_unit, NULL, NULL, 1, 10, 31, 1, 8, 8,
    NULL, NULL, &tti_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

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
    { 0 }
    };

DEVICE dka_dev = {
    "DKA", dka_units, NULL, dka_mod, 8, 10, 31, 1, 8, 8,
    NULL, NULL, &dka_reset, NULL, &dka_attach, &alpha_disk_detach, NULL, DEV_DISK, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* TCDS DMA & NCR 53C94 state */
typedef struct {
    uint32 dma_addr, dma_sdic, dma_unaln0, dma_unaln1;
    uint8  fifo[32], fifo_len, fifo_pos, lun;
    uint8  regs[16];                                    /* 53C94 registers */
    uint8  cmd[16], cmd_len, target, phase, status, msg;
    uint32 tc_cnt, data_len, data_pos;
    uint32 wr_lba, wr_sec_sz;
    uint8  data_buf[262144];
    t_bool irq, data_out, msg_reject_pending;
} ASC_CH;

static ASC_CH asc[2];
static uint8 asc_sense[18];

static void tcds_eval_irq (void)
{
uint32 cir_hi = tcds_cir & 0xFFF30000u;
if (asc[0].irq) cir_hi |= 0x00040000u;                  /* SCSI0_C94 */
if (asc[1].irq) cir_hi |= 0x00080000u;                  /* SCSI1_C94 */
tcds_cir = (tcds_cir & 0x0000FFFFu) | cir_hi;
kn15aa_eval_irq ();
}

static void tcds_dma_rw (uint32 ch, uint8 *buf, uint32 len, t_bool to_host)
{
t_uint64 cur_addr = (((t_uint64) asc[ch].dma_addr) << 2) | (t_uint64) (asc[ch].dma_sdic & 3u);
uint32 i = 0;
t_bool use_sg = ((kn15aa_ioslot >> 18) & 1u) != 0u;
while (i < len) {
    t_uint64 pa;
    uint32 chunk = 8192u - (uint32) (cur_addr & 0x1FFFu);
    if (chunk > (len - i)) chunk = len - i;
    if (use_sg) {
        uint32 pte_idx = (uint32) ((cur_addr >> 13) & 0x7FFFu);
        uint32 pte = kn15aa_sgmap[pte_idx];
        pa = (((t_uint64) (pte & 0x001FFFFFu)) << 13) | (cur_addr & 0x1FFFu);
        }
    else {
        pa = cur_addr & PA_MASK;
        }
    if (ADDR_IS_MEM (pa) && ADDR_IS_MEM (pa + chunk - 1u)) {
        if (to_host) {
            memcpy ((uint8 *) M + pa, buf + i, chunk);
            alpha_ifetch_invalidate_phys (pa, chunk);
            }
        else         memcpy (buf + i, (const uint8 *) M + pa, chunk);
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
uint32 sec_sz = (tgt == 4u) ? 2048u : 512u;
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
        memset (a->data_buf, 0, 36u);
        if (lun != 0u) {
            a->data_buf[0] = 0x7Fu;
            a->data_len = (al < 36u) ? al : 36u;
            break;
            }
        a->data_buf[0] = (tgt == 4u) ? 0x05u : 0x00u;
        a->data_buf[1] = (tgt == 4u) ? 0x80u : 0x00u;
        a->data_buf[2] = 0x02u; a->data_buf[3] = 0x02u; a->data_buf[4] = 31u;
        memcpy (a->data_buf + 8,  "DEC     ", 8u);
        memcpy (a->data_buf + 16, (tgt == 4u) ? "RRD46           " : "RZ28            ", 16u);
        memcpy (a->data_buf + 32, "1.0 ", 4u);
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
    case 0x1Au: {                                       /* MODE SENSE(6) */
        uint32 al = a->cmd[4];
        memset (a->data_buf, 0, 4u);
        a->data_buf[0] = 3u;
        a->data_buf[2] = (tgt == 4u) ? 0x80u : 0x00u;
        a->data_len = (al < 4u) ? al : 4u;
        break;
        }
    case 0x1Bu:                                         /* START STOP UNIT */
    case 0x1Eu:                                         /* PREVENT/ALLOW */
    case 0x2Fu:                                         /* VERIFY */
    case 0x35u:                                         /* SYNCHRONIZE CACHE */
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
}

static uint32 asc_reg_rd (uint32 ch, uint32 reg)
{
ASC_CH *a = &asc[ch];
switch (reg & 15u) {
    case 0u: return a->tc_cnt & 0xFFu;
    case 1u: return (a->tc_cnt >> 8) & 0xFFu;
    case 2u:
        if (a->fifo_pos < a->fifo_len) return a->fifo[a->fifo_pos++];
        return 0u;
    case 3u: return a->regs[3];
    case 4u: return (a->regs[4] & 0x7Fu) | (a->irq ? 0x80u : 0x00u);
    case 5u: {
        uint8 v = a->regs[5];
        a->regs[5] = 0;
        a->regs[4] &= ~0x80u;
        a->irq = FALSE;
        tcds_eval_irq ();
        return v;
        }
    case 6u: return a->regs[6];
    case 7u: return (uint32) (a->fifo_len - a->fifo_pos) & 0x1Fu;
    case 14u: return (a->tc_cnt >> 16) & 0xFFu;
    default: return a->regs[reg & 15u];
    }
}

static void asc_reg_wr (uint32 ch, uint32 reg, uint8 v)
{
ASC_CH *a = &asc[ch];
switch (reg & 15u) {
    case 0u: a->tc_cnt = (a->tc_cnt & 0xFF00u) | v; break;
    case 1u: a->tc_cnt = (a->tc_cnt & 0x00FFu) | ((uint32) v << 8); break;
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
static const uint8 hdr[64] = {
    0x01, 0x04, 0x01, 0x08, 0x55, 0x00, 0xAA, 0xFF,     /* width=1,stride=4,size=1,slot=8,pat */
    'V','5','.','3',' ',' ',' ',' ',                    /* rev */
    'D','E','C',' ',' ',' ',' ',' ',                    /* vendor */
    'P','M','A','Z','-','D','S',' ',                    /* module */
    0x00, 0x00, 0x00, 0x00                              /* host bus = TC */
    };
if (off >= 0x3E0u && off < 0x420u) return hdr[off - 0x3E0u];
if (off >= 0x3C03E0u && off < 0x3C0420u) return hdr[off - 0x3C03E0u];
return 0u;
}

/* ======================================================================
   5. ReadIO / WriteIO & ROM
   ====================================================================== */

t_bool rom_wr (t_uint64 pa, t_uint64 val, uint32 lnt)
{
t_uint64 off;
uint32 i;
if (pa < ROMBASE || pa >= (ROMBASE + ROMSIZE)) return FALSE;
off = pa - ROMBASE;
for (i = 0; i < lnt && (off + i) < ROMSIZE; i++)
    dec3000_rom[off + i] = (uint8) ((val >> (i * 8u)) & 0xFFu);
return TRUE;
}

t_bool ReadIO (t_uint64 pa, t_uint64 *val, uint32 lnt)
{
*val = 0;
if (pa >= ROMBASE && pa < (ROMBASE + ROMSIZE)) {
    t_uint64 off = pa - ROMBASE, v = 0;
    uint32 i;
    for (i = 0; i < lnt && (off + i) < ROMSIZE; i++)
        v |= ((t_uint64) dec3000_rom[off + i]) << (i * 8u);
    *val = v;
    return TRUE;
    }
if (pa == KN15AA_IOSLOT)      { *val = kn15aa_ioslot; return TRUE; }
if (pa == KN15AA_IOSLOT_MASK) { *val = kn15aa_ioslot_mask; return TRUE; }
if (pa == KN15AA_IMR_RD)      { *val = kn15aa_imr; return TRUE; }
if (pa == KN15AA_IR)          { *val = kn15aa_read_ir_val (); return TRUE; }
if (pa >= KN15AA_SGMAP_BASE && pa < KN15AA_IMR_WR) {
    uint32 idx = (uint32) ((pa - KN15AA_SGMAP_BASE) >> 2) & 0x7FFFu;
    *val = kn15aa_sgmap[idx];
    return TRUE;
    }
if (pa >= TCDS_SPARSE_BASE && pa < TCDS_SPARSE_END) {
    uint32 off = (uint32) ((pa - TCDS_SPARSE_BASE) >> 1);
    if (off == 0x08u) { *val = 0x0000007Fu; return TRUE; } /* host_ids */
    if (off == 0x40000u) { *val = tcds_cir; return TRUE; }
    if (off == 0x40004u) { *val = tcds_imer; return TRUE; }
    if (off >= 0x41000u && off < 0x41200u) {
        uint32 ch = (off >> 8) & 1u, r = off & 0xFFu;
        if (r == 0x00u) *val = asc[ch].dma_addr;
        else if (r == 0x04u) *val = asc[ch].dma_sdic;
        else if (r == 0x08u) *val = asc[ch].dma_unaln0;
        else if (r == 0x0Cu) *val = asc[ch].dma_unaln1;
        return TRUE;
        }
    if (off >= 0x80000u && off < 0x80200u) {
        uint32 ch = (off >= 0x80100u) ? 1u : 0u;
        *val = asc_reg_rd (ch, (off >> 2) & 15u);
        return TRUE;
        }
    *val = tcds_rom_rd (off);
    return TRUE;
    }
if (pa >= TCDS_DENSE_BASE && pa < TCDS_DENSE_END) {
    *val = tcds_rom_rd ((uint32) (pa - TCDS_DENSE_BASE));
    return TRUE;
    }
if (pa >= IOASIC_DENSE_BASE && pa < IOASIC_DENSE_END) {
    uint32 off = (uint32) (pa - IOASIC_DENSE_BASE);
    if (off == 0x40100u) { *val = ioasic_ssr; return TRUE; }
    if (off == 0x40110u) { *val = ioasic_sir; return TRUE; }
    if (off == 0x40120u) { *val = ioasic_simr; return TRUE; }
    return TRUE;
    }
if (pa >= IOASIC_SPARSE_BASE && pa < IOASIC_SPARSE_END) {
    uint32 off = (uint32) ((pa - IOASIC_SPARSE_BASE) >> 1);
    if (off == 0x40030u) { *val = comm1_xdma_ptr; return TRUE; }
    if (off == 0x40040u) { *val = comm1_rdma_ptr; return TRUE; }
    if (off == 0x40050u) { *val = comm2_xdma_ptr; return TRUE; }
    if (off == 0x40060u) { *val = comm2_rdma_ptr; return TRUE; }
    if (off == 0x40100u) { *val = ioasic_ssr; return TRUE; }
    if (off == 0x40110u) { *val = ioasic_sir; return TRUE; }
    if (off == 0x40120u) { *val = ioasic_simr; return TRUE; }
    if (off >= 0x80000u && off < 0x80020u) {            /* ESAR */
        static const uint8 mac[6] = { 0x08, 0x00, 0x2B, 0x30, 0x00, 0x01 };
        *val = mac[(off >> 2) % 6u];
        return TRUE;
        }
    if (off >= 0x100000u && off < 0x100020u) {          /* SCC0 */
        uint32 ch = (off & 0x08u) ? 0u : 1u;            /* +0x00=Ch B(COMM1), +0x10=Ch A */
        *val = ((t_uint64) scc_rd (ch, (off & 0x04u) != 0u)) << 8;
        return TRUE;
        }
    if (off >= 0x180000u && off < 0x180020u) {          /* SCC1 */
        uint32 ch = (off & 0x08u) ? 2u : 3u;
        *val = ((t_uint64) scc_rd (ch, (off & 0x04u) != 0u)) << 8;
        return TRUE;
        }
    if (off >= 0x200000u && off < 0x200400u) {          /* TOY/RTC */
        uint32 idx = (off >> 2) & 0x7Fu;
        if (idx <= 0x09u && !(rtc_ram[0x0B] & 0x80u)) rtc_sync_to_ram ();
        *val = rtc_ram[idx];
        if (idx == 0x0Cu) { rtc_ram[0x0C] = 0; int_req[2] = 0u; alpha_irq_dirty = 1u; }
        return TRUE;
        }
    return TRUE;
    }
*val = (lnt == L_BYTE) ? 0xFFULL : ((lnt == L_WORD) ? 0xFFFFULL : 0xFFFFFFFFULL);
return TRUE;
}

t_bool WriteIO (t_uint64 pa, t_uint64 dat, uint32 lnt)
{
(void) lnt;
if (pa == KN15AA_IOSLOT)      { kn15aa_ioslot = (uint32) dat; return TRUE; }
if (pa == KN15AA_IOSLOT_MASK) { kn15aa_ioslot_mask = (uint32) dat; return TRUE; }
if (pa == KN15AA_IMR_WR)      { kn15aa_imr = (uint32) dat & 0xFFu; kn15aa_eval_irq (); return TRUE; }
if (pa >= KN15AA_SGMAP_BASE && pa < KN15AA_IMR_WR) {
    uint32 idx = (uint32) ((pa - KN15AA_SGMAP_BASE) >> 2) & 0x7FFFu;
    kn15aa_sgmap[idx] = (uint32) dat;
    return TRUE;
    }
if (pa >= TCDS_SPARSE_BASE && pa < TCDS_SPARSE_END) {
    uint32 off = (uint32) ((pa - TCDS_SPARSE_BASE) >> 1);
    if (off == 0x40000u) {
        tcds_cir = (tcds_cir & ~((uint32) dat & 0xFFFF0000u)) | ((uint32) dat & 0x0000FFFFu);
        tcds_eval_irq ();
        return TRUE;
        }
    if (off == 0x40004u) { tcds_imer = (uint32) dat; tcds_eval_irq (); return TRUE; }
    if (off >= 0x41000u && off < 0x41200u) {
        uint32 ch = (off >> 8) & 1u, r = off & 0xFFu;
        if (r == 0x00u) asc[ch].dma_addr = (uint32) dat;
        else if (r == 0x04u) asc[ch].dma_sdic = (uint32) dat;
        else if (r == 0x08u) asc[ch].dma_unaln0 = (uint32) dat;
        else if (r == 0x0Cu) asc[ch].dma_unaln1 = (uint32) dat;
        return TRUE;
        }
    if (off >= 0x80000u && off < 0x80200u) {
        uint32 ch = (off >= 0x80100u) ? 1u : 0u;
        asc_reg_wr (ch, (off >> 2) & 15u, (uint8) dat);
        return TRUE;
        }
    return TRUE;
    }
if (pa >= IOASIC_DENSE_BASE && pa < IOASIC_DENSE_END) {
    uint32 off = (uint32) (pa - IOASIC_DENSE_BASE);
    if (off == 0x40100u) {
        ioasic_ssr = (uint32) dat;
        ioasic_drain_comm_tx (&comm1_xdma_ptr, 0x80000000u, 0x80000000u, TRUE);
        ioasic_drain_comm_tx (&comm2_xdma_ptr, 0x20000000u, 0x08000000u, TRUE);
        return TRUE;
        }
    if (off == 0x40110u) { ioasic_sir &= (uint32) dat; kn15aa_eval_irq (); return TRUE; }
    if (off == 0x40120u) { ioasic_simr = (uint32) dat; kn15aa_eval_irq (); return TRUE; }
    return TRUE;
    }
if (pa >= IOASIC_SPARSE_BASE && pa < IOASIC_SPARSE_END) {
    uint32 off = (uint32) ((pa - IOASIC_SPARSE_BASE) >> 1);
    if (off == 0x40030u) { comm1_xdma_ptr = (uint32) dat; return TRUE; }
    if (off == 0x40040u) { comm1_rdma_ptr = (uint32) dat; return TRUE; }
    if (off == 0x40050u) { comm2_xdma_ptr = (uint32) dat; return TRUE; }
    if (off == 0x40060u) { comm2_rdma_ptr = (uint32) dat; return TRUE; }
    if (off == 0x40100u) {
        ioasic_ssr = (uint32) dat;
        ioasic_drain_comm_tx (&comm1_xdma_ptr, 0x80000000u, 0x80000000u, TRUE);
        ioasic_drain_comm_tx (&comm2_xdma_ptr, 0x20000000u, 0x08000000u, TRUE);
        return TRUE;
        }
    if (off == 0x40110u) { ioasic_sir &= (uint32) dat; kn15aa_eval_irq (); return TRUE; }
    if (off == 0x40120u) { ioasic_simr = (uint32) dat; kn15aa_eval_irq (); return TRUE; }
    if (off >= 0x100000u && off < 0x100020u) {
        uint32 ch = (off & 0x08u) ? 0u : 1u;
        scc_wr (ch, (off & 0x04u) != 0u, (uint8) ((dat >> 8) & 0xFFu));
        return TRUE;
        }
    if (off >= 0x180000u && off < 0x180020u) {
        uint32 ch = (off & 0x08u) ? 2u : 3u;
        scc_wr (ch, (off & 0x04u) != 0u, (uint8) ((dat >> 8) & 0xFFu));
        return TRUE;
        }
    if (off >= 0x200000u && off < 0x200400u) {
        uint32 idx = (off >> 2) & 0x7Fu;
        if (idx != 0x0Cu && idx != 0x0Du) rtc_ram[idx] = (uint8) dat;
        return TRUE;
        }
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

t_bool srm_try_ccb (void)
{
uint32 func;
t_uint64 ret = 0ULL;
if (R[25] != 0x43434200ULL) return FALSE;
func = (uint32) (R[16] & 0xFFFFFFFFu);
switch (func) {
    case 0x01u:                                         /* CCB_GETC */
        if (scc_ch[1].rbr_cnt > 0u) {
            ret = scc_rd (1u, 1u);
            }
        else {
            int32 c = sim_poll_kbd ();
            ret = (c >= SCPE_KFLAG) ? (t_uint64) (c & 0x7Fu) : 0x8000000000000000ULL;
            }
        break;
    case 0x02u: {                                       /* CCB_PUTS */
        t_uint64 va = R[18];
        uint32 len = (uint32) (R[19] & 0xFFFFu), i;
        for (i = 0; i < len; i++) {
            t_uint64 pa = ccb_va_to_pa (va + i);
            uint8 ch = ADDR_IS_MEM (pa) ? (uint8) ((M[pa >> 3] >> ((pa & 7u) * 8u)) & 0xFFu) : 0;
            sim_putchar (ch);
            }
        ret = (t_uint64) len;
        break;
        }
    case 0x03u:                                         /* CCB_RESET_TERM */
    case 0x04u:                                         /* CCB_SET_TERM_INT */
    case 0x05u:                                         /* CCB_SET_TERM_CTL */
    case 0x21u:                                         /* CCB_RESET_ENV */
    case 0x23u:                                         /* CCB_SET_ENV */
        ret = 0ULL;
        break;
    case 0x10u: {                                       /* CCB_OPEN */
        t_uint64 va = R[17];
        uint32 len = (uint32) (R[18] & 0xFFu), i;
        char dev[64];
        for (i = 0; i < len && i < 63u; i++) {
            t_uint64 pa = ccb_va_to_pa (va + i);
            dev[i] = ADDR_IS_MEM (pa) ? (char) ((M[pa >> 3] >> ((pa & 7u) * 8u)) & 0xFFu) : 0;
            }
        dev[i] = 0;
        if (strstr (dev, "400") || strstr (dev, " 4 ")) ccb_boot_unit = 4u;
        else                                            ccb_boot_unit = 0u;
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
            uint32 chunk = cnt - done, got = 0, j;
            if (chunk > sizeof (tmp)) chunk = sizeof (tmp);
            alpha_disk_read_bytes (&dka_units[unit], lba * 512 + done, tmp, chunk, &got);
            for (j = 0; j < got; j++) {
                t_uint64 pa = ccb_va_to_pa (buf_va + done + j);
                if (ADDR_IS_MEM (pa)) WritePB (pa, tmp[j]);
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
    case 0x20u:                                         /* CCB_GET_ENV */
    case 0x22u: {
        uint32 var = (uint32) (R[17] & 0xFFu);
        t_uint64 va = R[18];
        uint32 maxl = (uint32) (R[19] & 0xFFu), i;
        const char *val = "";
        if (var == 0x01u) val = "B";
        else if (var == 0x02u || var == 0x03u) val = (ccb_boot_unit == 4u) ? "DKA400" : "DKA0";
        else if (var == 0x04u) val = (ccb_boot_unit == 4u) ? "SCSI 0 6 0 4 400 0 0" : "SCSI 0 6 0 0 0 0 0";
        else if (var == 0x09u) val = "ON";
        else if (var == 0x0Fu) val = "0";
        else if (var == 0x12u) val = "serial";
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
    NULL, NULL, &dec3000_reset, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

/* Stubs for shared alpha_periph.c */
t_uint64 pyxis_int_mask = 0;
t_bool cia_dma_rd (uint32 pci_addr, uint8 *buf, uint32 len) { (void) pci_addr; (void) buf; (void) len; return FALSE; }
t_bool cia_dma_wr (uint32 pci_addr, const uint8 *buf, uint32 len) { (void) pci_addr; (void) buf; (void) len; return FALSE; }
uint32 pyxis_resolve_pci_irq (uint8 cfg3c, uint32 default_bit) { (void) cfg3c; return default_bit; }
void pyxis_set_irq (uint32 irq, t_bool active) { (void) irq; (void) active; }
void pyxis_set_pci_irq (uint8 cfg3c, uint32 default_bit, uint32 *asserted_bit, t_bool active) { (void) cfg3c; (void) default_bit; (void) asserted_bit; (void) active; }
void alpha_pci_cfg_wr_bytes (uint8 *cfg, uint32 reg, uint32 val, uint32 lnt, uint32 ro_lo, uint32 ro_hi) { (void) cfg; (void) reg; (void) val; (void) lnt; (void) ro_lo; (void) ro_hi; }
void isa_set_irq_ext (uint32 irq, t_bool active) { (void) irq; (void) active; }
