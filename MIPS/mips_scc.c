/* mips_scc.c: Dual Zilog Z8530 SCC for KN03/KN05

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
     [Z8530]     Zilog Z8530 / Z85C30 SCC Technical Manual (WR0-WR15, RR0-RR15)
     [KN05SYS]   DECstation/DECsystem 5000/240 & 5900 Manuals (bits [15:8]
                 byte-lane wiring, IOASIC SCC0 bit 6 / SCC1 bit 7 interrupts)
     [NETBSD]    NetBSD 10.x/11.x pmax (kn03.h) - factual IRQ bit verification
     [LINUX-DEC] Linux 6.x DECstation (kn03.h: KN03_IO_INR_SCC0=6, SCC1=7) -
                 factual IRQ bit verification only; no GPL code copied
*/

#include "mips_defs.h"
#include "mips_sleep.h"

extern void ioasic_irq_set(uint32 bit);
extern t_bool ioasic_scc1_rx_dma_put(uint8 ch);
extern void ioasic_irq_clr(uint32 bit);
extern void mips_lp_putchar(uint8 ch);
#if defined(MIPS_MACH_IP22)
extern t_bool ip22_midi_is_attached(void);
extern void ip22_midi_tx_byte(uint8 b);
extern t_bool ip22_midi_rx_pop(uint8 *out);
#endif
#if !defined(MIPS_MACH_NEWS5000) && !defined(MIPS_MACH_NEWS3400) && !defined(MIPS_MACH_IP22)
extern void mips_lk201_reset(void);
extern void mips_lk201_kbd_tx(uint8 byte);
extern void mips_lk201_mouse_tx(uint8 byte);
extern t_bool mips_lk201_kbd_pop(uint8 *out);
extern t_bool mips_lk201_mouse_pop(uint8 *out);
#endif
#define IOASIC_INTR_SCC0    (1u << 6)
#define IOASIC_INTR_SCC1    (1u << 7)

#define SCC_RX_FIFO_SIZE    256

typedef struct {
    uint8 wr[16];
    uint8 rr[16];
    uint8 reg_ptr;
    uint8 rx_fifo[SCC_RX_FIFO_SIZE];
    uint16 rx_head;
    uint16 rx_tail;
    uint16 rx_count;
    t_bool tx_pending;
    t_bool tx_armed;
} SCC_CHAN;

typedef struct {
    SCC_CHAN ch[2]; /* 0 = Ch B, 1 = Ch A */
    uint32 irq_bit;
} SCC_CHIP;

static SCC_CHIP scc[2];
static uint32 scc_last_act_ms = 0u;
static t_bool scc_is_idle = FALSE;

static void scc_note_activity(void)
{
    scc_last_act_ms = sim_os_msec();
    if (scc_is_idle && mips_periph_sleep_enabled()) {
        scc_is_idle = FALSE;
        mips_sleep_trace("SCC idle -> active (16667us)");
    }
}

static uint32 scc_poll_interval_us(void)
{
    uint32 now_ms;
    if (!mips_periph_sleep_enabled())
        return 0u; /* legacy instruction-tick mode */
    now_ms = sim_os_msec();
    if (scc_last_act_ms == 0u)
        scc_last_act_ms = now_ms;
    if (now_ms - scc_last_act_ms >= MIPS_SLEEP_SER_IDLE_MS) {
        if (!scc_is_idle) {
            scc_is_idle = TRUE;
            mips_sleep_trace("SCC active -> idle (50000us)");
        }
        return MIPS_SLEEP_IDLE_GUI_US;
    }
    return MIPS_SLEEP_ACTIVE_US;
}

static t_stat scc0_rx_svc(UNIT *uptr);
static t_stat scc1_rx_svc(UNIT *uptr);
static t_stat scc0_tx_svc(UNIT *uptr);
static t_stat scc1_tx_svc(UNIT *uptr);
static t_stat scc_reset(DEVICE *dptr);

static UNIT scc0_unit[] = {
    { UDATA(&scc0_rx_svc, UNIT_IDLE, 0), 10000 },
    { UDATA(&scc0_tx_svc, 0, 0), 200 }
};

static UNIT scc1_unit[] = {
    { UDATA(&scc1_rx_svc, UNIT_IDLE, 0), 10000 },
    { UDATA(&scc1_tx_svc, 0, 0), 200 }
};

static const char *scc0_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_MAXINE)
    return "Zilog Z8530 Dual SCC0, PA 0x1C100000, Ch B VT220-VT510 console / Ch A aux serial";
#elif defined(MIPS_MACH_3MIN)
    return "Zilog Z8530 Dual SCC0, PA 0x1C100000, Ch B LK201 keyboard / Ch A VSXXX mouse & aux serial";
#elif defined(MIPS_MACH_NEWS5000) || defined(MIPS_MACH_NEWS3400)
    return "Zilog Z85230/Z8530 ESCC, Ch A serial console / Ch B aux serial";
#elif defined(MIPS_MACH_IP22)
    return "Zilog Z8530 Dual SCC (IOC2), PA 0x1FBD9830, Ch B ttyd1 console / Ch A ttyd2 aux & MIDI";
#else
    return "Zilog Z8530 Dual SCC0, PA 0x1F900000, Ch B LK201 keyboard / Ch A VSXXX mouse & aux serial";
#endif
}

static const char *scc1_description(DEVICE *dptr)
{
    (void)dptr;
#if defined(MIPS_MACH_MAXINE)
    return "Zilog Z8530 Dual SCC1, PA 0x1C180000, Ch B unused / Ch A comm2 serial";
#elif defined(MIPS_MACH_3MIN)
    return "Zilog Z8530 Dual SCC1, PA 0x1C180000, Ch B VT220-VT510 console / Ch A comm2 serial";
#else
    return "Zilog Z8530 Dual SCC1, PA 0x1F980000, Ch B VT220-VT510 console / Ch A comm2 serial";
#endif
}

static MTAB scc0_mod[] = {
#if defined(MIPS_MACH_MAXINE)
    { MTAB_XTD|MTAB_VDV, 0, "Zilog Z8530 Dual SCC0, PA 0x1C100000, Ch B VT220-VT510 console / Ch A aux serial", NULL, NULL, NULL, NULL, "Display SCC0 configuration" },
#elif defined(MIPS_MACH_3MIN)
    { MTAB_XTD|MTAB_VDV, 0, "Zilog Z8530 Dual SCC0, PA 0x1C100000, Ch B LK201 keyboard / Ch A VSXXX mouse & aux serial", NULL, NULL, NULL, NULL, "Display SCC0 configuration" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "Zilog Z8530 Dual SCC0, PA 0x1F900000, Ch B LK201 keyboard / Ch A VSXXX mouse & aux serial", NULL, NULL, NULL, NULL, "Display SCC0 configuration" },
#endif
    { 0 }
};

static MTAB scc1_mod[] = {
#if defined(MIPS_MACH_MAXINE)
    { MTAB_XTD|MTAB_VDV, 0, "Zilog Z8530 Dual SCC1, PA 0x1C180000, Ch B unused / Ch A comm2 serial", NULL, NULL, NULL, NULL, "Display SCC1 configuration" },
#elif defined(MIPS_MACH_3MIN)
    { MTAB_XTD|MTAB_VDV, 0, "Zilog Z8530 Dual SCC1, PA 0x1C180000, Ch B VT220-VT510 console / Ch A comm2 serial", NULL, NULL, NULL, NULL, "Display SCC1 configuration" },
#else
    { MTAB_XTD|MTAB_VDV, 0, "Zilog Z8530 Dual SCC1, PA 0x1F980000, Ch B VT220-VT510 console / Ch A comm2 serial", NULL, NULL, NULL, NULL, "Display SCC1 configuration" },
#endif
    { 0 }
};

DEVICE scc0_dev = {
    "SCC0", scc0_unit, NULL, scc0_mod,
    2, 16, 8, 1, 16, 8,
    NULL, NULL, &scc_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &scc0_description
};

DEVICE scc1_dev = {
    "SCC1", scc1_unit, NULL, scc1_mod,
    2, 16, 8, 1, 16, 8,
    NULL, NULL, &scc_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &scc1_description
};

static void scc_update_irq(uint32 chip)
{
    SCC_CHIP *s = &scc[chip];
    uint8 rr3 = 0;
    /* Ch A (1) */
    if (s->ch[1].rx_count > 0 && (s->ch[1].wr[1] & 0x18))
        rr3 |= 0x20;
    if (s->ch[1].tx_pending && (s->ch[1].wr[1] & 0x02))
        rr3 |= 0x10;
    /* Ch B (0) */
    if (s->ch[0].rx_count > 0 && (s->ch[0].wr[1] & 0x18))
        rr3 |= 0x04;
    if (s->ch[0].tx_pending && (s->ch[0].wr[1] & 0x02))
        rr3 |= 0x02;

    s->ch[1].rr[3] = rr3;
    if ((s->ch[1].wr[9] & 0x08) && rr3)
        ioasic_irq_set(s->irq_bit);
    else
        ioasic_irq_clr(s->irq_bit);
}

static void scc_push_rx(uint32 chip, uint32 ch_idx, uint8 b)
{
    SCC_CHAN *c = &scc[chip & 1u].ch[ch_idx & 1u];
    if (c->rx_count < SCC_RX_FIFO_SIZE) {
        c->rx_fifo[c->rx_tail] = b;
        c->rx_tail = (c->rx_tail + 1) % SCC_RX_FIFO_SIZE;
        c->rx_count++;
        c->rr[0] |= 0x01;
        scc_update_irq(chip & 1u);
    }
}

static t_stat scc_reset(DEVICE *dptr)
{
    uint32 chip = (dptr == &scc1_dev) ? 1 : 0;
    memset(&scc[chip], 0, sizeof(SCC_CHIP));
    scc[chip].irq_bit = (chip == 1) ? IOASIC_INTR_SCC1 : IOASIC_INTR_SCC0;
    for (int c = 0; c < 2; c++) {
        scc[chip].ch[c].rr[0] = 0x2C; /* TxEmpty | DCD | CTS */
        scc[chip].ch[c].rr[1] = 0x01; /* All Sent */
    }
    scc_last_act_ms = sim_os_msec();
    scc_is_idle = FALSE;
#if defined(MIPS_MACH_MAXINE) || defined(MIPS_MACH_NEWS5000) || defined(MIPS_MACH_NEWS3400) || defined(MIPS_MACH_IP22)
    if (chip == 0) {
        if (mips_periph_sleep_enabled())
            sim_activate_after(&scc0_unit[0], MIPS_SLEEP_ACTIVE_US);
        else
            sim_activate(&scc0_unit[0], scc0_unit[0].wait);
    }
#else
    if (chip == 0) {
        mips_lk201_reset();
        if (mips_periph_sleep_enabled())
            sim_activate_after(&scc0_unit[0], MIPS_SLEEP_ACTIVE_US);
        else
            sim_activate(&scc0_unit[0], scc0_unit[0].wait);
    }
    if (chip == 1) {
        if (mips_periph_sleep_enabled())
            sim_activate_after(&scc1_unit[0], MIPS_SLEEP_ACTIVE_US);
        else
            sim_activate(&scc1_unit[0], scc1_unit[0].wait);
    }
#endif
    return SCPE_OK;
}

static t_stat scc0_rx_svc(UNIT *uptr)
{
    uint32 poll_us;
#if defined(MIPS_MACH_MAXINE)
    int burst;
    for (burst = 0; burst < 16; burst++) {
        int32 ch = sim_poll_kbd();
        if (ch == SCPE_STOP || ch == SCPE_BREAK)
            return ch;
        if (!(ch >= SCPE_KFLAG))
            break;
        {
            uint8 c = (uint8)(ch & 0xFF);
            scc_note_activity();
            if (!ioasic_scc1_rx_dma_put(c)) {
                SCC_CHAN *cb = &scc[0].ch[0]; /* Ch B = MAXINE serial console */
                if (cb->rx_count < SCC_RX_FIFO_SIZE) {
                    cb->rx_fifo[cb->rx_tail] = c;
                    cb->rx_tail = (cb->rx_tail + 1) % SCC_RX_FIFO_SIZE;
                    cb->rx_count++;
                    cb->rr[0] |= 0x01;
                    scc_update_irq(0);
                }
            }
        }
    }
#elif defined(MIPS_MACH_NEWS5000) || defined(MIPS_MACH_NEWS3400)
    int burst;
    for (burst = 0; burst < 16; burst++) {
        int32 ch = sim_poll_kbd();
        if (ch == SCPE_STOP || ch == SCPE_BREAK)
            return ch;
        if (!(ch >= SCPE_KFLAG))
            break;
        {
            uint8 c = (uint8)(ch & 0xFF);
            SCC_CHAN *ca = &scc[0].ch[1]; /* Ch A = Sony NEWS serial console */
            scc_note_activity();
            if (ca->rx_count < SCC_RX_FIFO_SIZE) {
                ca->rx_fifo[ca->rx_tail] = c;
                ca->rx_tail = (ca->rx_tail + 1) % SCC_RX_FIFO_SIZE;
                ca->rx_count++;
                ca->rr[0] |= 0x01;
                scc_update_irq(0);
            }
        }
    }
#elif defined(MIPS_MACH_IP22)
    {
        int burst;
        for (burst = 0; burst < 16; burst++) {
            int32 ch = sim_poll_kbd();
            if (ch == SCPE_STOP || ch == SCPE_BREAK)
                return ch;
            if (!(ch >= SCPE_KFLAG))
                break;
            {
                uint8 c = (uint8)(ch & 0xFF);
                uint32 ch_idx = (scc[0].ch[0].wr[3] & 0x01u) ? 0u : 1u; /* Ch B if IRIX du RX enabled, else Ch A */
                scc_note_activity();
                scc_push_rx(0, ch_idx, c);
            }
        }
        if ((scc[0].ch[0].wr[3] & 0x01u) && ip22_midi_is_attached()) {
            uint8 mb;
            while (ip22_midi_rx_pop(&mb)) {
                scc_note_activity();
                scc_push_rx(0, 1u, mb); /* Ch A = ttyd2 MIDI */
            }
        }
    }
#else
    {
        uint8 b;
        while (mips_lk201_mouse_pop(&b)) {
            scc_note_activity();
            scc_push_rx(0, 1, b); /* SCC0 Ch A = VSXXX-AA mouse */
        }
    }
#endif
    poll_us = scc_poll_interval_us();
    if (poll_us > 0u)
        sim_activate_after(uptr, poll_us);
    else
        sim_activate(uptr, uptr->wait);
    return SCPE_OK;
}

static t_stat scc1_rx_svc(UNIT *uptr)
{
    int burst;
    uint32 poll_us;
    for (burst = 0; burst < 16; burst++) {
        int32 ch = sim_poll_kbd();
        if (ch == SCPE_STOP || ch == SCPE_BREAK)
            return ch;
        if (!(ch >= SCPE_KFLAG))
            break;
        {
            uint8 c = (uint8)(ch & 0xFF);
            scc_note_activity();
            if (!ioasic_scc1_rx_dma_put(c)) {
                scc_push_rx(1, 0, c); /* SCC1 Ch B = serial console */
            }
        }
    }
#if !defined(MIPS_MACH_MAXINE) && !defined(MIPS_MACH_NEWS5000) && !defined(MIPS_MACH_NEWS3400) && !defined(MIPS_MACH_IP22)
    {
        uint8 b;
        while (mips_lk201_kbd_pop(&b)) {
            scc_note_activity();
            scc_push_rx(1, 1, b); /* SCC1 Ch A = LK201 keyboard */
        }
    }
#endif
    poll_us = scc_poll_interval_us();
    if (poll_us > 0u)
        sim_activate_after(uptr, poll_us);
    else
        sim_activate(uptr, uptr->wait);
    return SCPE_OK;
}

static t_stat scc0_tx_svc(UNIT *uptr)
{
    int i;
    (void)uptr;
    for (i = 0; i < 2; i++) {
        if (scc[0].ch[i].tx_armed) {
            scc[0].ch[i].rr[0] |= 0x04;
            scc[0].ch[i].tx_pending = TRUE;
            scc[0].ch[i].tx_armed = FALSE;
        }
    }
    scc_update_irq(0);
    return SCPE_OK;
}

static t_stat scc1_tx_svc(UNIT *uptr)
{
    int i;
    (void)uptr;
    for (i = 0; i < 2; i++) {
        if (scc[1].ch[i].tx_armed) {
            scc[1].ch[i].rr[0] |= 0x04;
            scc[1].ch[i].tx_pending = TRUE;
            scc[1].ch[i].tx_armed = FALSE;
        }
    }
    scc_update_irq(1);
    return SCPE_OK;
}

uint32 mips_scc_read(uint32 chip, uint32 offset)
{
    SCC_CHIP *s = &scc[chip & 1u];
    uint32 reg_idx = (offset >> 2) & 3u;
    uint32 ch_idx = (reg_idx >= 2) ? 1u : 0u; /* 0=B, 1=A */
    t_bool is_data = (reg_idx & 1u) != 0;
    SCC_CHAN *c = &s->ch[ch_idx];
    uint8 val = 0;

    if (is_data) {
        if (c->rx_count > 0) {
            val = c->rx_fifo[c->rx_head];
            c->rx_head = (c->rx_head + 1) % SCC_RX_FIFO_SIZE;
            c->rx_count--;
            if (c->rx_count == 0)
                c->rr[0] &= ~0x01;
        }
        scc_update_irq(chip & 1u);
    } else {
        uint8 ptr = c->reg_ptr & 0x0Fu;
        if (ptr == 8) {
            if (c->rx_count > 0) {
                val = c->rx_fifo[c->rx_head];
                c->rx_head = (c->rx_head + 1) % SCC_RX_FIFO_SIZE;
                c->rx_count--;
                if (c->rx_count == 0)
                    c->rr[0] &= ~0x01;
            }
            scc_update_irq(chip & 1u);
        } else if (ptr == 2 && ch_idx == 0) {
            /* [Z8530] Ch B RR2 returns modified interrupt vector when RR3 has pending IRQs */
            uint8 rr3 = s->ch[1].rr[3];
            uint8 mod = 0x06u; /* default: no pending (011 << 1) */
            if (rr3 & 0x20u)      mod = 0x0Cu; /* Ch A RX */
            else if (rr3 & 0x10u) mod = 0x08u; /* Ch A TX */
            else if (rr3 & 0x08u) mod = 0x0Au; /* Ch A Ext/Stat */
            else if (rr3 & 0x04u) mod = 0x04u; /* Ch B RX */
            else if (rr3 & 0x02u) mod = 0x00u; /* Ch B TX */
            else if (rr3 & 0x01u) mod = 0x02u; /* Ch B Ext/Stat */
#if defined(MIPS_MACH_NEWS5000) || defined(MIPS_MACH_NEWS3400)
            val = (uint8)((s->ch[1].wr[2] & ~0x0Eu) | mod);
#else
            if (s->ch[1].wr[9] & 0x01u) /* VIS: Vector Includes Status */
                val = (uint8)((s->ch[1].wr[2] & ~0x0Eu) | mod);
            else
                val = s->ch[1].wr[2];
#endif
        } else if (ptr == 3 && ch_idx == 1) {
#if defined(MIPS_MACH_NEWS5000)
            extern t_bool news5000_escc_fifo_mode(void);
            /* [NEWSOS421] When NEWS-OS enables APbus FIFO mode (BE960004 & 0x3C),
             * RX/TX are serviced via esccf_async_fifo_rint/xint, not direct RR3. */
            val = news5000_escc_fifo_mode() ? 0u : c->rr[ptr];
#else
            val = c->rr[ptr];
#endif
        } else {
            val = c->rr[ptr];
        }
        c->reg_ptr = 0;
    }

    /* KN03/KN05 byte lane: bits [15:8] */
    if ((offset & 3u) == 1u)
        return val;
    return ((uint32)val << 8);
}

uint32 mips_scc_rx_avail(uint32 chip, uint32 ch_idx)
{
    SCC_CHAN *c = &scc[chip & 1u].ch[ch_idx & 1u];
    return c->rx_count;
}

int32 mips_scc_rx_pop(uint32 chip, uint32 ch_idx)
{
    SCC_CHIP *s = &scc[chip & 1u];
    SCC_CHAN *c = &s->ch[ch_idx & 1u];
    int32 val = -1;
    if (c->rx_count > 0) {
        val = (int32)c->rx_fifo[c->rx_head];
        c->rx_head = (c->rx_head + 1) % SCC_RX_FIFO_SIZE;
        c->rx_count--;
        if (c->rx_count == 0)
            c->rr[0] &= ~0x01;
        scc_update_irq(chip & 1u);
    }
    return val;
}

void mips_scc_write(uint32 chip, uint32 offset, uint32 data)
{
    SCC_CHIP *s = &scc[chip & 1u];
    uint32 reg_idx = (offset >> 2) & 3u;
    uint32 ch_idx = (reg_idx >= 2) ? 1u : 0u;
    t_bool is_data = (reg_idx & 1u) != 0;
    SCC_CHAN *c = &s->ch[ch_idx];
    uint8 val = ((offset & 3u) == 1u) ? (uint8)(data & 0xFFu) : (uint8)((data >> 8) & 0xFFu);

    if (is_data) {
#if defined(MIPS_MACH_MAXINE)
        if (chip == 0 && ch_idx == 0)
            sim_putchar(val);
        else if (chip == 1 && ch_idx == 1)
            mips_lp_putchar(val);
#elif defined(MIPS_MACH_NEWS5000) || defined(MIPS_MACH_NEWS3400)
        if (chip == 0 && ch_idx == 1)
            sim_putchar(val);
#elif defined(MIPS_MACH_IP22)
        if (chip == 0 && ch_idx == 1u && (scc[0].ch[0].wr[3] & 0x01u) && ip22_midi_is_attached())
            ip22_midi_tx_byte(val);
        else if (chip == 0)
            sim_putchar(val);
#else
        if (chip == 1 && ch_idx == 0)
            sim_putchar(val);
        else if (chip == 1 && ch_idx == 1) {
            uint8 b;
            mips_lk201_kbd_tx(val);
            while (mips_lk201_kbd_pop(&b))
                scc_push_rx(1, 1, b);
        } else if (chip == 0 && ch_idx == 1) {
            uint8 b;
            mips_lk201_mouse_tx(val);
            while (mips_lk201_mouse_pop(&b))
                scc_push_rx(0, 1, b);
        } else if (chip == 0 && ch_idx == 0)
            mips_lp_putchar(val);
#endif
        c->rr[0] &= ~0x04;
        c->tx_pending = FALSE;
        c->tx_armed = TRUE;
        scc_note_activity();
        sim_activate((chip == 1) ? &scc1_unit[1] : &scc0_unit[1], 200);
        scc_update_irq(chip & 1u);
    } else {
        uint8 ptr = c->reg_ptr & 0x0Fu;
        if (ptr == 0) {
            uint8 cmd = (val >> 3) & 7u;
            c->reg_ptr = val & 7u;
            if (cmd == 1) c->reg_ptr |= 8u; /* point high */
            if (cmd == 5) { /* Reset Tx Int Pending */
                c->tx_pending = FALSE;
                scc_update_irq(chip & 1u);
            }
        } else if (ptr == 8) {
#if defined(MIPS_MACH_MAXINE)
            if (chip == 0 && ch_idx == 0)
                sim_putchar(val);
            else if (chip == 1 && ch_idx == 1)
                mips_lp_putchar(val);
#elif defined(MIPS_MACH_NEWS5000) || defined(MIPS_MACH_NEWS3400)
            if (chip == 0 && ch_idx == 1)
                sim_putchar(val);
#elif defined(MIPS_MACH_IP22)
            if (chip == 0 && ch_idx == 1u && (scc[0].ch[0].wr[3] & 0x01u) && ip22_midi_is_attached())
                ip22_midi_tx_byte(val);
            else if (chip == 0)
                sim_putchar(val);
#else
            if (chip == 1 && ch_idx == 0)
                sim_putchar(val);
            else if (chip == 1 && ch_idx == 1) {
                uint8 b;
                mips_lk201_kbd_tx(val);
                while (mips_lk201_kbd_pop(&b))
                    scc_push_rx(1, 1, b);
            } else if (chip == 0 && ch_idx == 1) {
                uint8 b;
                mips_lk201_mouse_tx(val);
                while (mips_lk201_mouse_pop(&b))
                    scc_push_rx(0, 1, b);
            } else if (chip == 0 && ch_idx == 0)
                mips_lp_putchar(val);
#endif
            c->rr[0] &= ~0x04;
            c->tx_pending = FALSE;
            c->tx_armed = TRUE;
            sim_activate((chip == 1) ? &scc1_unit[1] : &scc0_unit[1], 200);
            c->reg_ptr = 0;
            scc_update_irq(chip & 1u);
        } else {
            if (ptr == 2 || ptr == 9) {
                s->ch[0].wr[ptr] = val;
                s->ch[1].wr[ptr] = val;
            } else {
                c->wr[ptr] = val;
            }
            c->reg_ptr = 0;
            scc_update_irq(chip & 1u);
        }
    }
}
