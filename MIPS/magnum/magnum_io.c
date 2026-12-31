/* magnum_io.c: MIPS Magnum R4000 (R4030 / Jazz) platform I/O skeleton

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
     [ARC]        Advanced RISC Computing Specification, Version 1.2 (1992)
     [R4030]      MIPS R4030 / RC4030 System Controller (Jazz) Architecture
     [NS16550A]   National Semiconductor PC16550D UART Datasheet
     [MC146818]   Motorola MC146818A / Dallas DS1287 RTC Datasheet
     [NETBSD-ARC] NetBSD/arc (sys/arch/arc/jazz/) - factual address/offset
                  cross-reference only
*/

#include "magnum_defs.h"
#include "../mips_sleep.h"
#include "../mips_hostfs.h"
#include "../mips_banner.h"
#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#endif
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern UNIT cpu_unit;

/* Guest RAM and Boot ROM */
static uint8 *magnum_ram = NULL;
static t_addr magnum_ram_size = 0;
static uint8 magnum_rom[MAGNUM_ROM_SIZE];
static uint8 magnum_nvram[MAGNUM_NVRAM_SIZE];

/* R4030 system controller state [R4030] */
static uint32 r4030_gconfig = 0x00000104u;
static uint32 r4030_revision = 0x00000002u;
static uint32 r4030_dma_tbl_base = 0;
static uint32 r4030_dma_tbl_limit = 0;
static uint32 r4030_nv_prot = 0;
static uint32 r4030_mem_diag = 0;
static uint32 r4030_intr_src = 0;
static uint32 r4030_intr_mask = 0;
static uint16 r4030_local_intr_mask = 0;  /* PA 0xF0000002 [R4030] */
static uint32 r4030_itimer_interval = 10u; /* Default 10 ms (100 Hz) */
static uint32 r4030_dma_regs[8 * 8];
static uint32 magnum_led = 0;

/* NS16550A UART state [NS16550A] */
typedef struct {
    uint8 ier;
    uint8 fcr;
    uint8 lcr;
    uint8 mcr;
    uint8 msr;
    uint8 scr;
    uint8 dll;
    uint8 dlh;
    uint8 thr_ip; /* [NS16550A] latched THRE interrupt pending */
    uint8 rx_buf[16];
    uint32 rx_head;
    uint32 rx_tail;
    uint32 rx_count;
} MAGNUM_UART;

static MAGNUM_UART magnum_uart[2];

/* MC146818 / DS1287 RTC state [MC146818] */
static uint8 rtc_index = 0;
static uint8 rtc_ram[64];

/* i8042 PS/2 Keyboard & Mouse Controller state [I8042] [R4030] */
#define MAGNUM_KBC_Q_SIZE 256u

typedef struct {
    uint8 data;
    uint8 is_aux;
} MAGNUM_KBC_ENTRY;

static MAGNUM_KBC_ENTRY kbc_q[MAGNUM_KBC_Q_SIZE];
static uint32 kbc_head = 0;
static uint32 kbc_tail = 0;
static uint32 kbc_cnt = 0;
static uint8  kbc_ccb = 0x45u;
static uint8  kbc_cmd = 0u;
static uint8  kbc_kbd_param = 0u;
static uint8  kbc_aux_param = 0u;
static uint8  kbc_scanset = 2u;
static t_bool kbc_kbd_en = TRUE;
static t_bool kbc_aux_en = FALSE;
static t_bool kbc_kbd_port_en = TRUE;
static t_bool kbc_aux_port_en = TRUE;
static t_bool kbc_aux_stream = TRUE;

static void magnum_kbc_reset(void);
static uint8 magnum_kbc_read_status(void);
static uint8 magnum_kbc_read_data(void);
static void magnum_kbc_write_cmd(uint8 v);
static void magnum_kbc_write_data(uint8 v);

/* Devices */
static t_stat rom_reset(DEVICE *dptr);
static t_stat magnum_reset(DEVICE *dptr);
static t_stat com_svc(UNIT *uptr);
static t_stat tmr_svc(UNIT *uptr);

static UNIT rom_unit = { UDATA(NULL, 0, MAGNUM_ROM_SIZE) };
static UNIT magnum_unit = { UDATA(&tmr_svc, 0, 0), 50000 };
static UNIT com_unit = { UDATA(&com_svc, UNIT_IDLE, 0), 2000 };
static uint32 com_last_act_ms = 0u;
static t_bool com_is_idle = FALSE;

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "Magnum R4000 Clean-Room ARC Boot ROM (512KB at 0xBFC00000)";
}

static MTAB rom_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "Magnum R4000 Clean-Room ARC Boot ROM (512KB)", NULL, NULL, NULL, NULL, "Display ROM info" },
    { 0 }
};

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 19, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

static const char *magnum_description(DEVICE *dptr)
{
    (void)dptr;
    return "MIPS Magnum R4000 R4030/Jazz System Controller, NS16550A UARTs, DS1287 RTC";
}

static MTAB magnum_mod[] = {
    { MTAB_XTD|MTAB_VDV, 0, "MIPS Magnum R4000 R4030/Jazz System Controller", NULL, NULL, NULL, NULL, "Display R4030 info" },
    { 0 }
};

static DEBTAB magnum_debug[] = {
    { "R4030", MAGNUM_DBG_R4030, "R4030 chipset registers" },
    { "IRQ",   MAGNUM_DBG_IRQ,   "R4030 local/timer interrupts" },
    { "DMA",   MAGNUM_DBG_DMA,   "R4030 DMA channels" },
    { "IO",    MAGNUM_DBG_IO,    "EISA/Video/Local I/O accesses" },
    { "UNMAP", MAGNUM_DBG_UNMAP, "Unmapped physical accesses" },
    { "RTC",   MAGNUM_DBG_RTC,   "DS1287 RTC accesses" },
    { "KBD",   MAGNUM_DBG_KBD,   "i8042 keyboard/mouse accesses" },
    { 0 }
};

DEVICE magnum_dev = {
    "MAGNUM", &magnum_unit, NULL, magnum_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &magnum_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, magnum_debug,
    NULL, NULL, NULL, NULL, NULL, &magnum_description
};

static const char *com_description(DEVICE *dptr)
{
    (void)dptr;
    return "Magnum R4000 Dual NS16550A Serial Console (COM1/COM2)";
}

DEVICE com_dev = {
    "COM", &com_unit, NULL, NULL,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &com_description
};

/* Little-endian memory helpers */
static t_uint64 le_load(const uint8 *buf, uint32 off, uint32 width)
{
    t_uint64 v = 0;
    uint32 i;
    for (i = 0; i < width; i++)
        v |= ((t_uint64)buf[off + i]) << (i * 8u);
    return v;
}

static void le_store(uint8 *buf, uint32 off, uint32 width, t_uint64 val)
{
    uint32 i;
    for (i = 0; i < width; i++)
        buf[off + i] = (uint8)((val >> (i * 8u)) & 0xFFu);
}

/* UART RX polling service */
static void uart_rx_push(MAGNUM_UART *u, uint8 ch)
{
    if (u->rx_count >= sizeof(u->rx_buf))
        return;
    u->rx_buf[u->rx_head] = ch;
    u->rx_head = (u->rx_head + 1u) % (uint32)sizeof(u->rx_buf);
    u->rx_count++;
}

static uint8 uart_rx_pop(MAGNUM_UART *u)
{
    uint8 ch;
    if (u->rx_count == 0)
        return 0;
    ch = u->rx_buf[u->rx_tail];
    u->rx_tail = (u->rx_tail + 1u) % (uint32)sizeof(u->rx_buf);
    u->rx_count--;
    return ch;
}

static t_stat com_svc(UNIT *uptr)
{
    int burst;
    t_bool got_any = FALSE;
    for (burst = 0; burst < 16; burst++) {
        int32 c = sim_poll_kbd();
        if (c == SCPE_STOP || c == SCPE_BREAK)
            return c;
        if (!(c & SCPE_KFLAG))
            break;
        {
            uint8 ch = (uint8)(c & 0xFF);
            if (ch == '\n')
                ch = '\r';
            uart_rx_push(&magnum_uart[0], ch);
            if (magnum_uart[0].ier & 0x01u)
                magnum_irq_set(MAGNUM_IRQ_COM1);
            got_any = TRUE;
        }
    }
    if (mips_periph_sleep_enabled()) {
        uint32 now_ms = sim_os_msec();
        if (got_any) {
            com_last_act_ms = now_ms;
            if (com_is_idle) {
                com_is_idle = FALSE;
                mips_sleep_trace("COM idle -> active (16667us)");
            }
            sim_activate_after(uptr, MIPS_SLEEP_ACTIVE_US);
        } else {
            if (com_last_act_ms == 0u)
                com_last_act_ms = now_ms;
            if (now_ms - com_last_act_ms >= MIPS_SLEEP_SER_IDLE_MS) {
                if (!com_is_idle) {
                    com_is_idle = TRUE;
                    mips_sleep_trace("COM active -> idle (50000us)");
                }
                sim_activate_after(uptr, MIPS_SLEEP_IDLE_GUI_US);
            } else {
                sim_activate_after(uptr, MIPS_SLEEP_ACTIVE_US);
            }
        }
    } else {
        sim_activate(uptr, 2000);
    }
    return SCPE_OK;
}

static t_stat tmr_svc(UNIT *uptr)
{
    /* Pace R4030 interval timer against wall-clock microseconds so NT 4.0
     * cursor blink and keyboard repeat run at authentic speed rather than
     * ~36x too fast under the ARM64 JIT [R4030]. */
    uint32 ms = (r4030_itimer_interval & 0x3FFu) + 1u;
    if (ms > 100u)
        ms = 100u;
    mips_irq_set(0, CAUSE_IP6);
    sim_activate_after(uptr, ms * 1000u);
    return SCPE_OK;
}

/* R4030 interrupt controller helpers [R4030]
 * Local device interrupts (LPT..COM2, bits 0..9) are masked by the 16-bit
 * register at PA 0xF0000002 (VA 0xFFFFD002 in NT Jazz HAL) and encoded as
 * (bit + 1) << 2 when read from PA 0xF0000000. On Jazz/Magnum, local device
 * IRQs drive MIPS CPU IP3 (Int1) and the interval timer drives IP6 (Int4). */
static uint16 r4030_local_irq_vector(void)
{
    uint32 pending = r4030_intr_src & (uint32)r4030_local_intr_mask;
    uint32 bit;
    for (bit = 0; bit < 16u; bit++) {
        if (pending & (1u << bit))
            return (uint16)((bit + 1u) << 2);
    }
    return 0;
}

static void magnum_irq_update(void)
{
    uint32 effective_mask = r4030_intr_mask | (uint32)r4030_local_intr_mask;
    if (r4030_intr_src & effective_mask)
        mips_irq_set(0, CAUSE_IP3);
    else
        mips_irq_clr(0, CAUSE_IP3);
}

void magnum_irq_set(uint32 bit)
{
    r4030_intr_src |= bit;
    magnum_irq_update();
}

void magnum_irq_clr(uint32 bit)
{
    r4030_intr_src &= ~bit;
    magnum_irq_update();
}

/* R4030 DMA translation table & channel helpers [R4030] */
static uint32 r4030_dma_base_idx(uint32 ch)
{
    return (ch & 7u) * 8u; /* 0x20 bytes / 4 = 8 uint32 regs */
}

t_bool magnum_dma_enabled(uint32 ch)
{
    uint32 idx = r4030_dma_base_idx(ch);
    return (r4030_dma_regs[idx + (R4030_DMA_ENABLE >> 2)] & R4030_DMA_EN_ENABLE) != 0;
}

t_bool magnum_dma_is_dev_to_mem(uint32 ch)
{
    uint32 idx = r4030_dma_base_idx(ch);
    return (r4030_dma_regs[idx + (R4030_DMA_ENABLE >> 2)] & R4030_DMA_EN_READ) != 0;
}

uint32 magnum_dma_count(uint32 ch)
{
    uint32 idx = r4030_dma_base_idx(ch);
    return r4030_dma_regs[idx + (R4030_DMA_COUNT >> 2)];
}

static t_bool r4030_translate_dma(uint32 vaddr, uint32 *pa_out)
{
    uint32 page_idx = vaddr >> 12;
    uint32 page_off = vaddr & 0x0FFFu;
    uint32 tbl_off = page_idx * 8u;
    uint32 tbl_base = r4030_dma_tbl_base & 0x1FFFFFFFu;
    uint32 frame;

    if (!magnum_ram)
        return FALSE;

    /* If DMA table is configured and covers this virtual page, translate via table */
    if (r4030_dma_tbl_limit > 0 && (tbl_off + 4u) <= r4030_dma_tbl_limit &&
        (tbl_base + tbl_off + 4u) <= magnum_ram_size) {
        frame = (uint32)le_load(magnum_ram, tbl_base + tbl_off, 4);
        *pa_out = (frame & 0xFFFFF000u) | page_off;
        return (*pa_out < magnum_ram_size);
    }

    /* Direct physical fallback when firmware/OS leaves translation table disabled */
    if ((vaddr & 0x1FFFFFFFu) < magnum_ram_size) {
        *pa_out = vaddr & 0x1FFFFFFFu;
        return TRUE;
    }
    return FALSE;
}

uint32 magnum_dma_to_mem(uint32 ch, const uint8 *buf, uint32 len)
{
    uint32 idx = r4030_dma_base_idx(ch);
    uint32 rem = r4030_dma_regs[idx + (R4030_DMA_COUNT >> 2)];
    uint32 vaddr = r4030_dma_regs[idx + (R4030_DMA_ADDR >> 2)];
    uint32 done = 0;

    if (len > rem)
        len = rem;
    while (done < len) {
        uint32 pa = 0;
        uint32 chunk = 4096u - (vaddr & 0x0FFFu);
        if (chunk > (len - done))
            chunk = len - done;
        if (!r4030_translate_dma(vaddr, &pa))
            break;
        if (pa + chunk > magnum_ram_size)
            chunk = (uint32)(magnum_ram_size - pa);
        if (chunk == 0)
            break;
        memcpy(magnum_ram + pa, buf + done, chunk);
        mips_ifetch_invalidate_phys((t_uint64)pa, (t_uint64)chunk);
        vaddr += chunk;
        done += chunk;
        rem -= chunk;
    }
    r4030_dma_regs[idx + (R4030_DMA_ADDR >> 2)] = vaddr;
    r4030_dma_regs[idx + (R4030_DMA_COUNT >> 2)] = rem;
    if (rem == 0)
        r4030_dma_regs[idx + (R4030_DMA_ENABLE >> 2)] &= ~R4030_DMA_EN_ENABLE;
    return done;
}

uint32 magnum_dma_from_mem(uint32 ch, uint8 *buf, uint32 len)
{
    uint32 idx = r4030_dma_base_idx(ch);
    uint32 rem = r4030_dma_regs[idx + (R4030_DMA_COUNT >> 2)];
    uint32 vaddr = r4030_dma_regs[idx + (R4030_DMA_ADDR >> 2)];
    uint32 done = 0;

    if (len > rem)
        len = rem;
    while (done < len) {
        uint32 pa = 0;
        uint32 chunk = 4096u - (vaddr & 0x0FFFu);
        if (chunk > (len - done))
            chunk = len - done;
        if (!r4030_translate_dma(vaddr, &pa))
            break;
        if (pa + chunk > magnum_ram_size)
            chunk = (uint32)(magnum_ram_size - pa);
        if (chunk == 0)
            break;
        memcpy(buf + done, magnum_ram + pa, chunk);
        vaddr += chunk;
        done += chunk;
        rem -= chunk;
    }
    r4030_dma_regs[idx + (R4030_DMA_ADDR >> 2)] = vaddr;
    r4030_dma_regs[idx + (R4030_DMA_COUNT >> 2)] = rem;
    if (rem == 0)
        r4030_dma_regs[idx + (R4030_DMA_ENABLE >> 2)] &= ~R4030_DMA_EN_ENABLE;
    return done;
}

/* Arbitrary DVMA read/write via R4030 translation table (used by DP83932 SONIC) [R4030] */
t_bool magnum_dma_read(uint32 dvma, uint8 *dst, uint32 len)
{
    uint32 done = 0;
    while (done < len) {
        uint32 pa = 0;
        uint32 chunk = 4096u - (dvma & 0x0FFFu);
        if (chunk > (len - done))
            chunk = len - done;
        if (!r4030_translate_dma(dvma, &pa) || (pa + chunk) > magnum_ram_size)
            return FALSE;
        memcpy(dst + done, magnum_ram + pa, chunk);
        dvma += chunk;
        done += chunk;
    }
    return TRUE;
}

t_bool magnum_dma_write(uint32 dvma, const uint8 *src, uint32 len)
{
    uint32 done = 0;
    while (done < len) {
        uint32 pa = 0;
        uint32 chunk = 4096u - (dvma & 0x0FFFu);
        if (chunk > (len - done))
            chunk = len - done;
        if (!r4030_translate_dma(dvma, &pa) || (pa + chunk) > magnum_ram_size)
            return FALSE;
        memcpy(magnum_ram + pa, src + done, chunk);
        mips_ifetch_invalidate_phys((t_uint64)pa, (t_uint64)chunk);
        dvma += chunk;
        done += chunk;
    }
    return TRUE;
}

/* NS16550A read/write [NS16550A] */
static void uart_update_irq(uint32 idx)
{
    uint32 i = idx & 1u;
    MAGNUM_UART *u = &magnum_uart[i];
    uint32 bit = (i == 0u) ? MAGNUM_IRQ_COM1 : MAGNUM_IRQ_COM2;
    t_bool pending = ((u->rx_count > 0 && (u->ier & 0x01u)) ||
                      (u->thr_ip && (u->ier & 0x02u)));
    if (pending)
        magnum_irq_set(bit);
    else
        magnum_irq_clr(bit);
}

static uint32 uart_read(uint32 idx, uint32 reg)
{
    MAGNUM_UART *u = &magnum_uart[idx & 1u];
    switch (reg & 7u) {
    case UART_RBR:
        if (u->lcr & UART_LCR_DLAB)
            return u->dll;
        {
            uint8 ch = uart_rx_pop(u);
            uart_update_irq(idx);
            return ch;
        }
    case UART_IER:
        if (u->lcr & UART_LCR_DLAB)
            return u->dlh;
        return u->ier;
    case UART_IIR:
        if (u->rx_count > 0 && (u->ier & 0x01u))
            return 0xC4u; /* RDA pending */
        if (u->thr_ip && (u->ier & 0x02u)) {
            u->thr_ip = 0; /* [NS16550A] reading IIR clears THRE IP */
            uart_update_irq(idx);
            return 0xC2u; /* THRE pending */
        }
        return 0xC1u;     /* No interrupt pending */
    case UART_LCR:
        return u->lcr;
    case UART_MCR:
        return u->mcr;
    case UART_LSR: {
        uint32 lsr = UART_LSR_THRE | UART_LSR_TEMT;
        if (u->rx_count > 0)
            lsr |= UART_LSR_DR;
        return lsr;
    }
    case UART_MSR:
        return 0xB0u; /* CTS | DSR | DCD asserted */
    case UART_SCR:
        return u->scr;
    default:
        return 0;
    }
}

static void uart_write(uint32 idx, uint32 reg, uint32 val)
{
    MAGNUM_UART *u = &magnum_uart[idx & 1u];
    uint8 b = (uint8)(val & 0xFFu);
    switch (reg & 7u) {
    case UART_THR:
        if (u->lcr & UART_LCR_DLAB) {
            u->dll = b;
            return;
        }
        if (idx == 0)
            sim_putchar(b);
        u->thr_ip = 1; /* [NS16550A] immediate TX completion raises THRE */
        uart_update_irq(idx);
        break;
    case UART_IER:
        if (u->lcr & UART_LCR_DLAB) {
            u->dlh = b;
        } else {
            uint8 old = u->ier;
            u->ier = b & 0x0Fu;
            if ((u->ier & 0x02u) && !(old & 0x02u))
                u->thr_ip = 1;
            else if (!(u->ier & 0x02u))
                u->thr_ip = 0;
            uart_update_irq(idx);
        }
        break;
    case UART_FCR:
        u->fcr = b;
        if (b & 0x02u) {
            u->rx_head = 0;
            u->rx_tail = 0;
            u->rx_count = 0;
            uart_update_irq(idx);
        }
        break;
    case UART_LCR:
        u->lcr = b;
        break;
    case UART_MCR:
        u->mcr = b;
        break;
    case UART_SCR:
        u->scr = b;
        break;
    default:
        break;
    }
}

/* MC146818 / DS1287 RTC read [MC146818] [R4030]
 * Jazz / Magnum ARC firmware configures the DS1287 in binary 24-hour mode
 * (Register B = 0x06: DM=1, 24h=1). NT 4.0 HALFXS.DLL reads regs 0x0D, 0x0A,
 * 0x09..0x00 directly without reading Register B, so returning BCD causes
 * month/day values like 0x12 (18) or 0x26 (38) to fail validation. */
static uint32 rtc_data_read(void)
{
    time_t now = time(NULL);
    struct tm *t = gmtime(&now);
    uint8 idx = rtc_index & 0x3Fu;
    if (!t)
        return rtc_ram[idx];
    switch (idx) {
    case 0x00u: return (uint32)t->tm_sec;
    case 0x02u: return (uint32)t->tm_min;
    case 0x04u: return (uint32)t->tm_hour;
    case 0x06u: return (uint32)(t->tm_wday + 1);
    case 0x07u: return (uint32)t->tm_mday;
    case 0x08u: return (uint32)(t->tm_mon + 1);
    case 0x09u: return (uint32)(t->tm_year - 80); /* Years since 1980 (Jazz ARC) */
    case 0x0Au: return 0x26u; /* Divider running, UIP=0 */
    case 0x0Bu: return 0x06u; /* 24-hour mode, Binary (DM=1) */
    case 0x0Du: return 0x80u; /* VRT=1 (valid RAM & time) */
    default:    return rtc_ram[idx];
    }
}

/* ======================================================================
   i8042 PS/2 Keyboard & Mouse Controller [I8042] [R4030]
   Jazz maps i8042 at PA 0x80005000 with 1-byte stride:
     +0x00: Data port (read/write)
     +0x01: Status (read) / Command (write)
   Separate local IRQs: MAGNUM_IRQ_KBD (bit 6, Vec 23) and
   MAGNUM_IRQ_MOUSE (bit 7, Vec 24).
   ====================================================================== */

static void kbc_update_irq(void)
{
    if (kbc_cnt > 0u) {
        uint8 is_aux = kbc_q[kbc_head].is_aux;
        if (is_aux) {
            magnum_irq_clr(MAGNUM_IRQ_KBD);
            if (kbc_ccb & 0x02u)
                magnum_irq_set(MAGNUM_IRQ_MOUSE);
            else
                magnum_irq_clr(MAGNUM_IRQ_MOUSE);
        } else {
            magnum_irq_clr(MAGNUM_IRQ_MOUSE);
            if (kbc_ccb & 0x01u)
                magnum_irq_set(MAGNUM_IRQ_KBD);
            else
                magnum_irq_clr(MAGNUM_IRQ_KBD);
        }
    } else {
        magnum_irq_clr(MAGNUM_IRQ_KBD);
        magnum_irq_clr(MAGNUM_IRQ_MOUSE);
    }
}

static void kbc_push(uint8 b, uint8 is_aux)
{
    sim_debug(MAGNUM_DBG_KBD, &magnum_dev, "KBC PUSH 0x%02X aux=%u cnt=%u\n",
              b, is_aux, kbc_cnt);
    if (kbc_cnt < MAGNUM_KBC_Q_SIZE) {
        kbc_q[kbc_tail].data = b;
        kbc_q[kbc_tail].is_aux = is_aux;
        kbc_tail = (kbc_tail + 1u) % MAGNUM_KBC_Q_SIZE;
        kbc_cnt++;
    }
    kbc_update_irq();
}

static void magnum_kbc_reset(void)
{
    kbc_head = 0u;
    kbc_tail = 0u;
    kbc_cnt = 0u;
    kbc_ccb = 0x45u;
    kbc_cmd = 0u;
    kbc_kbd_param = 0u;
    kbc_aux_param = 0u;
    kbc_scanset = 2u;
    kbc_kbd_en = TRUE;
    kbc_aux_en = FALSE;
    kbc_kbd_port_en = TRUE;
    kbc_aux_port_en = TRUE;
    kbc_aux_stream = TRUE;
    magnum_irq_clr(MAGNUM_IRQ_KBD);
    magnum_irq_clr(MAGNUM_IRQ_MOUSE);
}

static uint8 magnum_kbc_read_status(void)
{
    if (kbc_cnt == 0u)
        return 0x14u;
    return kbc_q[kbc_head].is_aux ? 0x35u : 0x15u;
}

static uint8 magnum_kbc_read_data(void)
{
    uint8 b = 0u;
    if (kbc_cnt > 0u) {
        b = kbc_q[kbc_head].data;
        kbc_head = (kbc_head + 1u) % MAGNUM_KBC_Q_SIZE;
        kbc_cnt--;
    }
    sim_debug(MAGNUM_DBG_KBD, &magnum_dev, "KBC R DATA -> 0x%02X (rem=%u)\n", b, kbc_cnt);
    kbc_update_irq();
    return b;
}

static void magnum_kbc_write_cmd(uint8 v)
{
    sim_debug(MAGNUM_DBG_KBD, &magnum_dev, "KBC W CMD 0x%02X\n", v);
    kbc_cmd = v;
    switch (v) {
    case 0x20u: /* Read controller command byte */
        kbc_push(kbc_ccb, 0u);
        kbc_cmd = 0u;
        break;
    case 0x60u: /* Write controller command byte */
    case 0xD1u: /* Write output port */
    case 0xD2u: /* Write keyboard output buffer */
    case 0xD3u: /* Write mouse output buffer */
    case 0xD4u: /* Write to auxiliary (mouse) */
        break;
    case 0xA7u: kbc_aux_port_en = FALSE; kbc_cmd = 0u; break;
    case 0xA8u: kbc_aux_port_en = TRUE;  kbc_cmd = 0u; break;
    case 0xA9u: /* Auxiliary interface test */
        kbc_push(0x00u, 0u);
        kbc_cmd = 0u;
        break;
    case 0xAAu: /* Controller self-test */
        kbc_push(0x55u, 0u);
        kbc_cmd = 0u;
        break;
    case 0xABu: /* Keyboard interface test */
        kbc_push(0x00u, 0u);
        kbc_cmd = 0u;
        break;
    case 0xADu: kbc_kbd_port_en = FALSE; kbc_cmd = 0u; break;
    case 0xAEu: kbc_kbd_port_en = TRUE;  kbc_cmd = 0u; break;
    case 0xD0u: /* Read output port */
        kbc_push(0xDFu, 0u);
        kbc_cmd = 0u;
        break;
    default:
        kbc_cmd = 0u;
        break;
    }
}

static void magnum_kbc_write_data(uint8 v)
{
    sim_debug(MAGNUM_DBG_KBD, &magnum_dev, "KBC W DATA 0x%02X (cmd=0x%02X kp=0x%02X ap=0x%02X)\n",
              v, kbc_cmd, kbc_kbd_param, kbc_aux_param);
    if (kbc_cmd == 0x60u) {
        kbc_ccb = v;
        kbc_kbd_port_en = ((v & 0x10u) == 0u);
        kbc_aux_port_en = ((v & 0x20u) == 0u);
        kbc_cmd = 0u;
        kbc_update_irq();
        return;
    }
    if (kbc_cmd == 0xD1u) {
        kbc_cmd = 0u;
        return;
    }
    if (kbc_cmd == 0xD2u) {
        kbc_push(v, 0u);
        kbc_cmd = 0u;
        return;
    }
    if (kbc_cmd == 0xD3u) {
        kbc_push(v, 1u);
        kbc_cmd = 0u;
        return;
    }
    if (kbc_cmd == 0xD4u) {
        kbc_cmd = 0u;
        if (kbc_aux_param != 0u) {
            kbc_aux_param = 0u;
            kbc_push(0xFAu, 1u);
            return;
        }
        switch (v) {
        case 0xFFu: /* Reset mouse */
            kbc_aux_en = FALSE;
            kbc_aux_stream = TRUE;
            kbc_push(0xFAu, 1u);
            kbc_push(0xAAu, 1u);
            kbc_push(0x00u, 1u);
            break;
        case 0xF2u: /* Get mouse ID */
            kbc_push(0xFAu, 1u);
            kbc_push(0x00u, 1u);
            break;
        case 0xF4u: /* Enable data reporting */
            kbc_aux_en = TRUE;
            kbc_push(0xFAu, 1u);
            break;
        case 0xF5u: /* Disable data reporting */
            kbc_aux_en = FALSE;
            kbc_push(0xFAu, 1u);
            break;
        case 0xF6u: /* Set defaults */
            kbc_aux_stream = TRUE;
            kbc_push(0xFAu, 1u);
            break;
        case 0xE9u: /* Status request */
            kbc_push(0xFAu, 1u);
            kbc_push((uint8)(kbc_aux_en ? 0x20u : 0x00u), 1u);
            kbc_push(0x02u, 1u);
            kbc_push(100u, 1u);
            break;
        case 0xEAu: /* Set stream mode */
            kbc_aux_stream = TRUE;
            kbc_push(0xFAu, 1u);
            break;
        case 0xEBu: /* Read data */
            kbc_push(0xFAu, 1u);
            kbc_push(0x08u, 1u);
            kbc_push(0x00u, 1u);
            kbc_push(0x00u, 1u);
            break;
        case 0xE6u:
        case 0xE7u:
            kbc_push(0xFAu, 1u);
            break;
        case 0xE8u:
        case 0xF3u:
            kbc_aux_param = v;
            kbc_push(0xFAu, 1u);
            break;
        default:
            kbc_push(0xFAu, 1u);
            break;
        }
        return;
    }

    if (kbc_kbd_param != 0u) {
        uint8 pcmd = kbc_kbd_param;
        kbc_kbd_param = 0u;
        kbc_push(0xFAu, 0u);
        if (pcmd == 0xF0u) {
            if (v == 0u)
                kbc_push(kbc_scanset, 0u);
            else if (v <= 3u)
                kbc_scanset = v;
        }
        return;
    }

    switch (v) {
    case 0xFFu: /* Reset keyboard */
        kbc_kbd_en = TRUE;
        kbc_scanset = 2u;
        kbc_push(0xFAu, 0u);
        kbc_push(0xAAu, 0u);
        break;
    case 0xEEu: /* Echo */
        kbc_push(0xEEu, 0u);
        break;
    case 0xF2u: /* Identify (MF2 keyboard) */
        kbc_push(0xFAu, 0u);
        kbc_push(0xABu, 0u);
        kbc_push(0x83u, 0u);
        break;
    case 0xF4u: /* Enable scanning */
        kbc_kbd_en = TRUE;
        kbc_push(0xFAu, 0u);
        break;
    case 0xF5u: /* Disable scanning */
        kbc_kbd_en = FALSE;
        kbc_push(0xFAu, 0u);
        break;
    case 0xF6u: /* Set defaults */
        kbc_scanset = 2u;
        kbc_push(0xFAu, 0u);
        break;
    case 0xEDu: /* Set LEDs */
    case 0xF0u: /* Get/Set scancode set */
    case 0xF3u: /* Set typematic rate/delay */
        kbc_kbd_param = v;
        kbc_push(0xFAu, 0u);
        break;
    default:
        kbc_push(0xFAu, 0u);
        break;
    }
}

static void kbc_emit_scancode(uint8 set1, uint8 set2, uint8 ext, t_bool pressed)
{
    t_bool translate = ((kbc_ccb & 0x40u) != 0u);
    if (!kbc_kbd_en)
        return;
    if (translate) {
        if (ext)
            kbc_push(0xE0u, 0u);
        kbc_push((uint8)(set1 | (pressed ? 0x00u : 0x80u)), 0u);
    } else {
        if (ext)
            kbc_push(0xE0u, 0u);
        if (!pressed)
            kbc_push(0xF0u, 0u);
        kbc_push(set2, 0u);
    }
}

void magnum_kbc_key_event(uint32 sim_key, uint32 state)
{
#ifdef USE_SIM_VIDEO
    static const struct { uint32 sim; uint8 set1; uint8 set2; uint8 ext; } map[] = {
        { SIM_KEY_ESC, 0x01u, 0x76u, 0u },
        { SIM_KEY_1, 0x02u, 0x16u, 0u }, { SIM_KEY_2, 0x03u, 0x1Eu, 0u },
        { SIM_KEY_3, 0x04u, 0x26u, 0u }, { SIM_KEY_4, 0x05u, 0x25u, 0u },
        { SIM_KEY_5, 0x06u, 0x2Eu, 0u }, { SIM_KEY_6, 0x07u, 0x36u, 0u },
        { SIM_KEY_7, 0x08u, 0x3Du, 0u }, { SIM_KEY_8, 0x09u, 0x3Eu, 0u },
        { SIM_KEY_9, 0x0Au, 0x46u, 0u }, { SIM_KEY_0, 0x0Bu, 0x45u, 0u },
        { SIM_KEY_MINUS, 0x0Cu, 0x4Eu, 0u }, { SIM_KEY_EQUALS, 0x0Du, 0x55u, 0u },
        { SIM_KEY_BACKSPACE, 0x0Eu, 0x66u, 0u }, { SIM_KEY_TAB, 0x0Fu, 0x0Du, 0u },
        { SIM_KEY_Q, 0x10u, 0x15u, 0u }, { SIM_KEY_W, 0x11u, 0x1Du, 0u },
        { SIM_KEY_E, 0x12u, 0x24u, 0u }, { SIM_KEY_R, 0x13u, 0x2Du, 0u },
        { SIM_KEY_T, 0x14u, 0x2Cu, 0u }, { SIM_KEY_Y, 0x15u, 0x35u, 0u },
        { SIM_KEY_U, 0x16u, 0x3Cu, 0u }, { SIM_KEY_I, 0x17u, 0x43u, 0u },
        { SIM_KEY_O, 0x18u, 0x44u, 0u }, { SIM_KEY_P, 0x19u, 0x4Du, 0u },
        { SIM_KEY_LEFT_BRACKET, 0x1Au, 0x54u, 0u }, { SIM_KEY_RIGHT_BRACKET, 0x1Bu, 0x5Bu, 0u },
        { SIM_KEY_ENTER, 0x1Cu, 0x5Au, 0u }, { SIM_KEY_CTRL_L, 0x1Du, 0x14u, 0u },
        { SIM_KEY_A, 0x1Eu, 0x1Cu, 0u }, { SIM_KEY_S, 0x1Fu, 0x1Bu, 0u },
        { SIM_KEY_D, 0x20u, 0x23u, 0u }, { SIM_KEY_F, 0x21u, 0x2Bu, 0u },
        { SIM_KEY_G, 0x22u, 0x34u, 0u }, { SIM_KEY_H, 0x23u, 0x33u, 0u },
        { SIM_KEY_J, 0x24u, 0x3Bu, 0u }, { SIM_KEY_K, 0x25u, 0x42u, 0u },
        { SIM_KEY_L, 0x26u, 0x4Bu, 0u }, { SIM_KEY_SEMICOLON, 0x27u, 0x4Cu, 0u },
        { SIM_KEY_SINGLE_QUOTE, 0x28u, 0x52u, 0u }, { SIM_KEY_BACKQUOTE, 0x29u, 0x0Eu, 0u },
        { SIM_KEY_SHIFT_L, 0x2Au, 0x12u, 0u }, { SIM_KEY_BACKSLASH, 0x2Bu, 0x5Du, 0u },
        { SIM_KEY_Z, 0x2Cu, 0x1Au, 0u }, { SIM_KEY_X, 0x2Du, 0x22u, 0u },
        { SIM_KEY_C, 0x2Eu, 0x21u, 0u }, { SIM_KEY_V, 0x2Fu, 0x2Au, 0u },
        { SIM_KEY_B, 0x30u, 0x32u, 0u }, { SIM_KEY_N, 0x31u, 0x31u, 0u },
        { SIM_KEY_M, 0x32u, 0x3Au, 0u }, { SIM_KEY_COMMA, 0x33u, 0x41u, 0u },
        { SIM_KEY_PERIOD, 0x34u, 0x49u, 0u }, { SIM_KEY_SLASH, 0x35u, 0x4Au, 0u },
        { SIM_KEY_SHIFT_R, 0x36u, 0x59u, 0u }, { SIM_KEY_ALT_L, 0x38u, 0x11u, 0u },
        { SIM_KEY_SPACE, 0x39u, 0x29u, 0u }, { SIM_KEY_CAPS_LOCK, 0x3Au, 0x58u, 0u },
        { SIM_KEY_F1, 0x3Bu, 0x05u, 0u }, { SIM_KEY_F2, 0x3Cu, 0x06u, 0u },
        { SIM_KEY_F3, 0x3Du, 0x04u, 0u }, { SIM_KEY_F4, 0x3Eu, 0x0Cu, 0u },
        { SIM_KEY_F5, 0x3Fu, 0x03u, 0u }, { SIM_KEY_F6, 0x40u, 0x0Bu, 0u },
        { SIM_KEY_F7, 0x41u, 0x83u, 0u }, { SIM_KEY_F8, 0x42u, 0x0Au, 0u },
        { SIM_KEY_F9, 0x43u, 0x01u, 0u }, { SIM_KEY_F10, 0x44u, 0x09u, 0u },
        { SIM_KEY_F11, 0x57u, 0x78u, 0u }, { SIM_KEY_F12, 0x58u, 0x07u, 0u },
        { SIM_KEY_CTRL_R, 0x1Du, 0x14u, 1u }, { SIM_KEY_ALT_R, 0x38u, 0x11u, 1u },
        { SIM_KEY_HOME, 0x47u, 0x6Cu, 1u }, { SIM_KEY_UP, 0x48u, 0x75u, 1u },
        { SIM_KEY_PAGE_UP, 0x49u, 0x7Du, 1u }, { SIM_KEY_LEFT, 0x4Bu, 0x6Bu, 1u },
        { SIM_KEY_RIGHT, 0x4Du, 0x74u, 1u }, { SIM_KEY_END, 0x4Fu, 0x69u, 1u },
        { SIM_KEY_DOWN, 0x50u, 0x72u, 1u }, { SIM_KEY_PAGE_DOWN, 0x51u, 0x7Au, 1u },
        { SIM_KEY_INSERT, 0x52u, 0x70u, 1u }, { SIM_KEY_DELETE, 0x53u, 0x71u, 1u }
    };
    uint32 i;
    t_bool pressed = (state == SIM_KEYPRESS_DOWN || state == SIM_KEYPRESS_REPEAT);
    for (i = 0u; i < (uint32)(sizeof(map) / sizeof(map[0])); i++) {
        if (map[i].sim == sim_key) {
            kbc_emit_scancode(map[i].set1, map[i].set2, map[i].ext, pressed);
            return;
        }
    }
#else
    (void)sim_key; (void)state;
#endif
}

void magnum_kbc_mouse_event(int32 dx, int32 dy, t_bool b1, t_bool b2, t_bool b3)
{
#ifdef USE_SIM_VIDEO
    int32 dy_ps2 = -dy;
    uint8 hdr = 0x08u;
    if (!kbc_aux_en || !kbc_aux_stream)
        return;
    if (dx > 127) dx = 127;
    if (dx < -127) dx = -127;
    if (dy_ps2 > 127) dy_ps2 = 127;
    if (dy_ps2 < -127) dy_ps2 = -127;
    if (b1) hdr |= 0x01u;
    if (b3) hdr |= 0x02u;
    if (b2) hdr |= 0x04u;
    if (dx < 0) hdr |= 0x10u;
    if (dy_ps2 < 0) hdr |= 0x20u;
    if (kbc_cnt + 3u > MAGNUM_KBC_Q_SIZE)
        return;
    kbc_push(hdr, 1u);
    kbc_push((uint8)(dx & 0xFF), 1u);
    kbc_push((uint8)(dy_ps2 & 0xFF), 1u);
#else
    (void)dx; (void)dy; (void)b1; (void)b2; (void)b3;
#endif
}

void magnum_kbc_type_string(const char *s)
{
    static const struct { const char *tag; uint8 s1; uint8 s2; uint8 ext; } tags[] = {
        { "<enter>", 0x1Cu, 0x5Au, 0u }, { "<esc>",   0x01u, 0x76u, 0u },
        { "<tab>",   0x0Fu, 0x0Du, 0u }, { "<bs>",    0x0Eu, 0x66u, 0u },
        { "<space>", 0x39u, 0x29u, 0u }, { "<up>",    0x48u, 0x75u, 1u },
        { "<down>",  0x50u, 0x72u, 1u }, { "<left>",  0x4Bu, 0x6Bu, 1u },
        { "<right>", 0x4Du, 0x74u, 1u }, { "<pgup>",  0x49u, 0x7Du, 1u },
        { "<pgdn>",  0x51u, 0x7Au, 1u }, { "<home>",  0x47u, 0x6Cu, 1u },
        { "<end>",   0x4Fu, 0x69u, 1u }, { "<del>",   0x53u, 0x71u, 1u },
        { "<f1>",    0x3Bu, 0x05u, 0u }, { "<f2>",    0x3Cu, 0x06u, 0u },
        { "<f3>",    0x3Du, 0x04u, 0u }, { "<f4>",    0x3Eu, 0x0Cu, 0u },
        { "<f5>",    0x3Fu, 0x03u, 0u }, { "<f6>",    0x40u, 0x0Bu, 0u },
        { "<f7>",    0x41u, 0x83u, 0u }, { "<f8>",    0x42u, 0x0Au, 0u },
        { "<f9>",    0x43u, 0x01u, 0u }, { "<f10>",   0x44u, 0x09u, 0u },
        { "<f11>",   0x57u, 0x78u, 0u }, { "<f12>",   0x58u, 0x07u, 0u }
    };
    static const struct { char ch; uint8 s1; uint8 s2; uint8 shift; } ascii[] = {
        { '1', 0x02u, 0x16u, 0u }, { '!', 0x02u, 0x16u, 1u },
        { '2', 0x03u, 0x1Eu, 0u }, { '@', 0x03u, 0x1Eu, 1u },
        { '3', 0x04u, 0x26u, 0u }, { '#', 0x04u, 0x26u, 1u },
        { '4', 0x05u, 0x25u, 0u }, { '$', 0x05u, 0x25u, 1u },
        { '5', 0x06u, 0x2Eu, 0u }, { '%', 0x06u, 0x2Eu, 1u },
        { '6', 0x07u, 0x36u, 0u }, { '^', 0x07u, 0x36u, 1u },
        { '7', 0x08u, 0x3Du, 0u }, { '&', 0x08u, 0x3Du, 1u },
        { '8', 0x09u, 0x3Eu, 0u }, { '*', 0x09u, 0x3Eu, 1u },
        { '9', 0x0Au, 0x46u, 0u }, { '(', 0x0Au, 0x46u, 1u },
        { '0', 0x0Bu, 0x45u, 0u }, { ')', 0x0Bu, 0x45u, 1u },
        { '-', 0x0Cu, 0x4Eu, 0u }, { '_', 0x0Cu, 0x4Eu, 1u },
        { '=', 0x0Du, 0x55u, 0u }, { '+', 0x0Du, 0x55u, 1u },
        { 'q', 0x10u, 0x15u, 0u }, { 'Q', 0x10u, 0x15u, 1u },
        { 'w', 0x11u, 0x1Du, 0u }, { 'W', 0x11u, 0x1Du, 1u },
        { 'e', 0x12u, 0x24u, 0u }, { 'E', 0x12u, 0x24u, 1u },
        { 'r', 0x13u, 0x2Du, 0u }, { 'R', 0x13u, 0x2Du, 1u },
        { 't', 0x14u, 0x2Cu, 0u }, { 'T', 0x14u, 0x2Cu, 1u },
        { 'y', 0x15u, 0x35u, 0u }, { 'Y', 0x15u, 0x35u, 1u },
        { 'u', 0x16u, 0x3Cu, 0u }, { 'U', 0x16u, 0x3Cu, 1u },
        { 'i', 0x17u, 0x43u, 0u }, { 'I', 0x17u, 0x43u, 1u },
        { 'o', 0x18u, 0x44u, 0u }, { 'O', 0x18u, 0x44u, 1u },
        { 'p', 0x19u, 0x4Du, 0u }, { 'P', 0x19u, 0x4Du, 1u },
        { '[', 0x1Au, 0x54u, 0u }, { '{', 0x1Au, 0x54u, 1u },
        { ']', 0x1Bu, 0x5Bu, 0u }, { '}', 0x1Bu, 0x5Bu, 1u },
        { 'a', 0x1Eu, 0x1Cu, 0u }, { 'A', 0x1Eu, 0x1Cu, 1u },
        { 's', 0x1Fu, 0x1Bu, 0u }, { 'S', 0x1Fu, 0x1Bu, 1u },
        { 'd', 0x20u, 0x23u, 0u }, { 'D', 0x20u, 0x23u, 1u },
        { 'f', 0x21u, 0x2Bu, 0u }, { 'F', 0x21u, 0x2Bu, 1u },
        { 'g', 0x22u, 0x34u, 0u }, { 'G', 0x22u, 0x34u, 1u },
        { 'h', 0x23u, 0x33u, 0u }, { 'H', 0x23u, 0x33u, 1u },
        { 'j', 0x24u, 0x3Bu, 0u }, { 'J', 0x24u, 0x3Bu, 1u },
        { 'k', 0x25u, 0x42u, 0u }, { 'K', 0x25u, 0x42u, 1u },
        { 'l', 0x26u, 0x4Bu, 0u }, { 'L', 0x26u, 0x4Bu, 1u },
        { ';', 0x27u, 0x4Cu, 0u }, { ':', 0x27u, 0x4Cu, 1u },
        { '\'', 0x28u, 0x52u, 0u }, { '"', 0x28u, 0x52u, 1u },
        { '\\', 0x2Bu, 0x5Du, 0u }, { '|', 0x2Bu, 0x5Du, 1u },
        { 'z', 0x2Cu, 0x1Au, 0u }, { 'Z', 0x2Cu, 0x1Au, 1u },
        { 'x', 0x2Du, 0x22u, 0u }, { 'X', 0x2Du, 0x22u, 1u },
        { 'c', 0x2Eu, 0x21u, 0u }, { 'C', 0x2Eu, 0x21u, 1u },
        { 'v', 0x2Fu, 0x2Au, 0u }, { 'V', 0x2Fu, 0x2Au, 1u },
        { 'b', 0x30u, 0x32u, 0u }, { 'B', 0x30u, 0x32u, 1u },
        { 'n', 0x31u, 0x31u, 0u }, { 'N', 0x31u, 0x31u, 1u },
        { 'm', 0x32u, 0x3Au, 0u }, { 'M', 0x32u, 0x3Au, 1u },
        { ',', 0x33u, 0x41u, 0u }, { '<', 0x33u, 0x41u, 1u },
        { '.', 0x34u, 0x49u, 0u }, { '>', 0x34u, 0x49u, 1u },
        { '/', 0x35u, 0x4Au, 0u }, { '?', 0x35u, 0x4Au, 1u },
        { ' ', 0x39u, 0x29u, 0u }
    };

    while (s && *s) {
        if (strncasecmp(s, "<cad>", 5) == 0) {
            /* Ctrl + Alt + Delete (NT Secure Attention Sequence) */
            kbc_emit_scancode(0x1Du, 0x14u, 0u, TRUE);
            kbc_emit_scancode(0x38u, 0x11u, 0u, TRUE);
            kbc_emit_scancode(0x53u, 0x71u, 1u, TRUE);
            kbc_emit_scancode(0x53u, 0x71u, 1u, FALSE);
            kbc_emit_scancode(0x38u, 0x11u, 0u, FALSE);
            kbc_emit_scancode(0x1Du, 0x14u, 0u, FALSE);
            s += 5;
            continue;
        }
        if (strncasecmp(s, "<ctrl-esc>", 10) == 0) {
            /* Ctrl + Esc (Open Start Menu) */
            kbc_emit_scancode(0x1Du, 0x14u, 0u, TRUE);
            kbc_emit_scancode(0x01u, 0x76u, 0u, TRUE);
            kbc_emit_scancode(0x01u, 0x76u, 0u, FALSE);
            kbc_emit_scancode(0x1Du, 0x14u, 0u, FALSE);
            s += 10;
            continue;
        }
        if (*s == '<') {
            uint32 i;
            t_bool matched = FALSE;
            for (i = 0u; i < (uint32)(sizeof(tags) / sizeof(tags[0])); i++) {
                size_t len = strlen(tags[i].tag);
                if (strncasecmp(s, tags[i].tag, len) == 0) {
                    kbc_emit_scancode(tags[i].s1, tags[i].s2, tags[i].ext, TRUE);
                    kbc_emit_scancode(tags[i].s1, tags[i].s2, tags[i].ext, FALSE);
                    s += len;
                    matched = TRUE;
                    break;
                }
            }
            if (matched)
                continue;
        }
        {
            uint32 i;
            char ch = *s++;
            if (ch == '\r' || ch == '\n') {
                kbc_emit_scancode(0x1Cu, 0x5Au, 0u, TRUE);
                kbc_emit_scancode(0x1Cu, 0x5Au, 0u, FALSE);
                continue;
            }
            for (i = 0u; i < (uint32)(sizeof(ascii) / sizeof(ascii[0])); i++) {
                if (ascii[i].ch == ch) {
                    if (ascii[i].shift)
                        kbc_emit_scancode(0x2Au, 0x12u, 0u, TRUE);
                    kbc_emit_scancode(ascii[i].s1, ascii[i].s2, 0u, TRUE);
                    kbc_emit_scancode(ascii[i].s1, ascii[i].s2, 0u, FALSE);
                    if (ascii[i].shift)
                        kbc_emit_scancode(0x2Au, 0x12u, 0u, FALSE);
                    break;
                }
            }
        }
    }
}

/* Board reset & ROM loader */
static t_stat rom_reset(DEVICE *dptr)
{
    FILE *fp;
    const char *candidates[] = {
        "MIPS/kn05/firmware/build/magnum_arc.bin",
        "../MIPS/kn05/firmware/build/magnum_arc.bin",
        "magnum_arc.bin",
        NULL
    };
    int i;
    (void)dptr;

    memset(magnum_rom, 0, sizeof(magnum_rom));
    for (i = 0; candidates[i] != NULL; i++) {
        fp = fopen(candidates[i], "rb");
        if (fp) {
            size_t n = fread(magnum_rom, 1, sizeof(magnum_rom), fp);
            fclose(fp);
            if (n > 0)
                return SCPE_OK;
        }
    }
    return SCPE_OK;
}

/* Initialize Jazz / Magnum ARC NVRAM environment block at 0x0BFC..0x0FFF [R4030] [ARC]
 * HALFXS.DLL HalGetEnvironmentVariable() reads 1024 bytes of NUL-separated
 * KEY=VALUE pairs from PA 0x80009BFC..0x80009FFB and validates the 32-bit LE
 * byte-sum Checksum2 at PA 0x80009FFC..0x80009FFF. Only initialize if empty so
 * guest HalSetEnvironmentVariable() updates survive warm reboots. */
static void magnum_nvram_init_env(void)
{
    static const char *const defaults[] = {
        "SYSTEMPARTITION=scsi(0)disk(0)rdisk(0)partition(1)",
        "OSLOADER=scsi(0)disk(0)rdisk(0)partition(1)\\os\\winnt40\\osloader.exe",
        "OSLOADPARTITION=scsi(0)disk(0)rdisk(0)partition(2)",
        "OSLOADFILENAME=\\WINNT",
        "OSLOADOPTIONS=",
        "LOADIDENTIFIER=Windows NT Server Version 4.00",
        "CONSOLEIN=multi(0)key(0)keyboard(0)",
        "CONSOLEOUT=multi(0)video(0)monitor(0)",
        "FWSEARCHPATH=scsi(0)disk(0)rdisk(0)partition(1)",
        "AUTOLOAD=NO",
        "COUNTDOWN=5",
        NULL
    };
    uint32 pos = 0x0BFCu;
    uint32 sum = 0;
    uint32 i;

    if (magnum_nvram[0x0BFCu] != 0)
        return;

    memset(magnum_nvram + 0x0BFCu, 0, 1028u);
    for (i = 0; defaults[i] != NULL; i++) {
        size_t len = strlen(defaults[i]) + 1u;
        if (pos + len >= 0x0FFBu)
            break;
        memcpy(magnum_nvram + pos, defaults[i], len);
        pos += (uint32)len;
    }
    for (i = 0x0BFCu; i < 0x0FFCu; i++)
        sum += magnum_nvram[i];
    le_store(magnum_nvram, 0x0FFCu, 4u, sum);
}

static t_stat magnum_reset(DEVICE *dptr)
{
    (void)dptr;
    r4030_gconfig = 0x00000104u;
    r4030_revision = 0x00000002u;
    r4030_dma_tbl_base = 0;
    r4030_dma_tbl_limit = 0;
    r4030_nv_prot = 0;
    r4030_mem_diag = 0;
    r4030_intr_src = 0;
    r4030_intr_mask = 0;
    r4030_local_intr_mask = 0;
    r4030_itimer_interval = 10u;
    memset(r4030_dma_regs, 0, sizeof(r4030_dma_regs));
    memset(magnum_uart, 0, sizeof(magnum_uart));
    magnum_led = 0;
    rtc_index = 0;
    magnum_sonic_get_mac(magnum_nvram);
    magnum_nvram_init_env();
    magnum_kbc_reset();
    com_last_act_ms = sim_os_msec();
    com_is_idle = FALSE;
    if (mips_periph_sleep_enabled())
        sim_activate_after(&com_unit, MIPS_SLEEP_ACTIVE_US);
    else
        sim_activate(&com_unit, 2000);
    sim_activate_after(&magnum_unit, (r4030_itimer_interval + 1u) * 1000u);
    return SCPE_OK;
}

/* Required SIMH MIPS memory & bus hooks */
uint8 *mips_ram_ptr(t_addr *ram_size)
{
    if (!magnum_ram || magnum_ram_size != (t_addr)cpu_unit.capac) {
        free(magnum_ram);
        magnum_ram_size = (t_addr)cpu_unit.capac;
        magnum_ram = (uint8 *)calloc(1, (size_t)magnum_ram_size);
        mips_board_ram_set(magnum_ram, 0, magnum_ram_size);
    }
    if (ram_size)
        *ram_size = magnum_ram_size;
    return magnum_ram;
}

static t_uint64 r4030_read(uint32 off)
{
    if (off >= R4030_DMA_BASE && off < R4030_DMA_END)
        return r4030_dma_regs[(off - R4030_DMA_BASE) >> 2];
    switch (off & 0xFFFu) {
    case R4030_GCONFIG:         return r4030_gconfig;
    case R4030_REVISION:        return r4030_revision;
    case R4030_DMA_TBL_BASE:    return r4030_dma_tbl_base;
    case R4030_DMA_TBL_LIMIT:   return r4030_dma_tbl_limit;
    case R4030_NV_PROT:         return r4030_nv_prot;
    case R4030_MEM_DIAG:        return r4030_mem_diag;
    case R4030_INTR_SRC:        return r4030_intr_src;
    case R4030_INTR_MASK:       return r4030_intr_mask;
    case R4030_ITIMER_INTERVAL: return r4030_itimer_interval;
    case R4030_ITIMER_RELOAD:
        mips_irq_clr(0, CAUSE_IP6);
        return 0;
    default:                    return 0;
    }
}

static void r4030_write(uint32 off, uint32 val)
{
    if (off >= R4030_DMA_BASE && off < R4030_DMA_END) {
        uint32 dma_idx = (off - R4030_DMA_BASE) >> 2;
        r4030_dma_regs[dma_idx] = val;
        if (dma_idx == (R4030_DMA_CH_AUDIO * 8u + (R4030_DMA_ENABLE >> 2)) &&
            (val & R4030_DMA_EN_ENABLE) != 0u) {
            magnum_sound_kick_dma();
        }
        return;
    }
    switch (off & 0xFFFu) {
    case R4030_GCONFIG:         r4030_gconfig = val; break;
    case R4030_DMA_TBL_BASE:    r4030_dma_tbl_base = val; break;
    case R4030_DMA_TBL_LIMIT:   r4030_dma_tbl_limit = val; break;
    case R4030_DMA_TBL_INVAL:   break;
    case R4030_NV_PROT:         r4030_nv_prot = val; break;
    case R4030_MEM_DIAG:        r4030_mem_diag = val; break;
    case R4030_INTR_MASK:
        r4030_intr_mask = val;
        magnum_irq_update();
        break;
    case R4030_ITIMER_INTERVAL: r4030_itimer_interval = val; break;
    case R4030_ITIMER_RELOAD:
        mips_irq_clr(0, CAUSE_IP6);
        break;
    default:                    break;
    }
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    if (!magnum_ram || magnum_ram_size != (t_addr)cpu_unit.capac)
        mips_ram_ptr(NULL);

    /* Main RAM */
    if (pa < magnum_ram_size && (pa + width) <= magnum_ram_size) {
        *val = le_load(magnum_ram, (uint32)pa, width);
        return TRUE;
    }

    /* Boot ROM at PA 0x1FC00000 (KSEG1 0xBFC00000) */
    if (pa >= MAGNUM_ROM_BASE && (pa + width) <= (MAGNUM_ROM_BASE + MAGNUM_ROM_SIZE)) {
        *val = le_load(magnum_rom, (uint32)(pa - MAGNUM_ROM_BASE), width);
        return TRUE;
    }

    /* R4030 / Jazz local I/O at PA 0x80000000 (mapped to VA 0xE0000000) */
    if (pa >= MAGNUM_IO_PHYS_BASE && pa < (MAGNUM_IO_PHYS_BASE + MAGNUM_IO_PHYS_SIZE)) {
        uint32 off = (uint32)(pa - MAGNUM_IO_PHYS_BASE);
        uint32 page = off & 0xF000u;
        uint32 sub = off & 0x0FFFu;

        switch (page) {
        case MAGNUM_R4030_OFF:
            *val = r4030_read(sub);
            return TRUE;
        case MAGNUM_SONIC_OFF:
            *val = magnum_sonic_read(sub);
            return TRUE;
        case MAGNUM_SCSI_OFF:
            *val = magnum_scsi_read(sub);
            return TRUE;
        case MAGNUM_COM1_OFF:
            *val = uart_read(0, sub);
            return TRUE;
        case MAGNUM_COM2_OFF:
            *val = uart_read(1, sub);
            return TRUE;
        case MAGNUM_RTC_OFF:
            /* On MIPS Jazz / Magnum (R4030), EISA I/O port 0x70 selects the
             * DS1287/MC146818 register index and PA 0x80004000 is the data
             * register [R4030] [MC146818]. */
            *val = rtc_data_read();
            sim_debug(MAGNUM_DBG_RTC, &magnum_dev, "RTC RD sub=0x%X idx=0x%02X -> 0x%02X\n",
                      sub, rtc_index, (uint32)*val);
            return TRUE;
        case MAGNUM_KBD_OFF:
            *val = (sub == 0u) ? magnum_kbc_read_data() : magnum_kbc_read_status();
            return TRUE;
        case MAGNUM_NVRAM_OFF:
        case (MAGNUM_NVRAM_OFF + 0x1000u): {
            uint32 nvoff = off - MAGNUM_NVRAM_OFF;
            if (nvoff + width <= MAGNUM_NVRAM_SIZE)
                *val = le_load(magnum_nvram, nvoff, width);
            else
                *val = 0;
            sim_debug(MAGNUM_DBG_IO, &magnum_dev, "NVRAM RD off=0x%04X w=%u -> 0x%X\n",
                      nvoff, width, (uint32)*val);
            return TRUE;
        }
        case MAGNUM_MAC_OFF: {
            /* Jazz / R4030 Ethernet station-address PROM at PA 0x8000B000:
             * 6-byte MAC followed by 0x00 and 0xFF - ones_comp_sum(MAC[0..5]).
             * NT SONIC.SYS validates this checksum and logs 0xC0001390 if bad. */
            uint8 mac8[8];
            uint32 sum = 0;
            uint32 i;
            magnum_sonic_get_mac(mac8);
            for (i = 0; i < 6u; i++) {
                sum = (sum + mac8[i]) & 0xFFFFu;
                if (sum >= 256u)
                    sum -= 255u;
            }
            mac8[6] = 0x00u;
            mac8[7] = (uint8)(0xFFu - sum);
            if (sub + width <= sizeof(mac8))
                *val = le_load(mac8, sub, width);
            else
                *val = 0;
            return TRUE;
        }
        case MAGNUM_SOUND_OFF:
            *val = magnum_sound_read(sub);
            return TRUE;
        case MAGNUM_HOSTFS_OFF:
            if (sub >= 0x10u && sub < 0x20u)
                *val = mips_banner_read(sub - 0x10u);
            else
                *val = mips_hostfs_read(sub);
            return TRUE;
        case MAGNUM_LED_OFF:
            *val = (sub == 4u) ? magnum_fb_get_mode() : magnum_led;
            return TRUE;
        default:
            *val = 0;
            return TRUE;
        }
    }

    /* R4030 Local Interrupt Source/Enable at PA 0xF0000000 [R4030] */
    if (pa >= MAGNUM_INT_PHYS_BASE && pa < (MAGNUM_INT_PHYS_BASE + MAGNUM_INT_PHYS_SIZE)) {
        uint32 sub = (uint32)(pa - MAGNUM_INT_PHYS_BASE);
        if (sub == R4030_LOCAL_INT_SRC) {
            *val = r4030_local_irq_vector();
            sim_debug(MAGNUM_DBG_IRQ, &magnum_dev, "INT_SRC read -> 0x%04X (src=0x%X mask=0x%X)\n",
                      (uint32)*val, r4030_intr_src, (uint32)r4030_local_intr_mask);
        } else if (sub == R4030_LOCAL_INT_ENABLE) {
            *val = r4030_local_intr_mask;
        } else {
            *val = 0;
        }
        return TRUE;
    }

    /* Jazz G364 Video Framebuffer RAM at PA 0x40000000 [G364] [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_FB_PHYS_BASE && pa < (MAGNUM_FB_PHYS_BASE + MAGNUM_FB_PHYS_SIZE)) {
        *val = magnum_g364_vram_read((uint32)(pa - MAGNUM_FB_PHYS_BASE), width);
        return TRUE;
    }

    /* Jazz G364 Video Control / RAMDAC at PA 0x60000000 [G364] [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_G364_PHYS_BASE && pa < (MAGNUM_G364_PHYS_BASE + MAGNUM_G364_PHYS_SIZE)) {
        uint32 off = (uint32)(pa - MAGNUM_G364_PHYS_BASE);
        sim_debug(MAGNUM_DBG_IO, &magnum_dev, "G364 RD off=0x%06X w=%u\n", off, width);
        *val = magnum_g364_reg_read(off);
        return TRUE;
    }

    /* EISA I/O space at PA 0x90000000 [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_EISA_IO_BASE && pa < (MAGNUM_EISA_IO_BASE + MAGNUM_EISA_IO_SIZE)) {
        uint32 port = (uint32)(pa - MAGNUM_EISA_IO_BASE);
        sim_debug(MAGNUM_DBG_IO, &magnum_dev, "EISA IO RD port=0x%04X w=%u\n", port, width);
        if (port == 0x0061u)
            *val = 0x20u; /* Refresh/timer2 status bit */
        else if (port == 0x0070u || port == 0x0071u) {
            *val = (port == 0x0070u) ? rtc_index : rtc_data_read();
            sim_debug(MAGNUM_DBG_RTC, &magnum_dev, "EISA RTC RD port=0x%04X idx=0x%02X -> 0x%02X\n",
                      port, rtc_index, (uint32)*val);
        } else if (magnum_mser_handles(port)) {
            *val = magnum_mser_read(port);
        } else
            *val = (width == 1u) ? 0xFFu : ((width == 2u) ? 0xFFFFu : 0xFFFFFFFFu);
        return TRUE;
    }

    /* EISA Memory space at PA 0x91000000 [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_EISA_MEM_BASE && pa < (MAGNUM_EISA_MEM_BASE + MAGNUM_EISA_MEM_SIZE)) {
        sim_debug(MAGNUM_DBG_IO, &magnum_dev, "EISA MEM RD off=0x%06X w=%u\n",
                  (uint32)(pa - MAGNUM_EISA_MEM_BASE), width);
        *val = (width == 1u) ? 0xFFu : ((width == 2u) ? 0xFFFFu : 0xFFFFFFFFu);
        return TRUE;
    }

    sim_debug(MAGNUM_DBG_UNMAP, &magnum_dev, "UNMAPPED RD pa=0x%09llX w=%u\n",
              (unsigned long long)pa, width);
    *val = 0;
    return FALSE;
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    if (!magnum_ram || magnum_ram_size != (t_addr)cpu_unit.capac)
        mips_ram_ptr(NULL);

    /* Main RAM */
    if (pa < magnum_ram_size && (pa + width) <= magnum_ram_size) {
        le_store(magnum_ram, (uint32)pa, width, val);
        mips_ifetch_invalidate_phys(pa, width);
        return TRUE;
    }

    /* Ignore writes to ROM */
    if (pa >= MAGNUM_ROM_BASE && (pa + width) <= (MAGNUM_ROM_BASE + MAGNUM_ROM_SIZE))
        return TRUE;

    /* R4030 / Jazz local I/O */
    if (pa >= MAGNUM_IO_PHYS_BASE && pa < (MAGNUM_IO_PHYS_BASE + MAGNUM_IO_PHYS_SIZE)) {
        uint32 off = (uint32)(pa - MAGNUM_IO_PHYS_BASE);
        uint32 page = off & 0xF000u;
        uint32 sub = off & 0x0FFFu;

        switch (page) {
        case MAGNUM_R4030_OFF:
            r4030_write(sub, (uint32)val);
            return TRUE;
        case MAGNUM_SONIC_OFF:
            magnum_sonic_write(sub, (uint32)val);
            return TRUE;
        case MAGNUM_SCSI_OFF:
            magnum_scsi_write(sub, (uint32)val);
            return TRUE;
        case MAGNUM_COM1_OFF:
            uart_write(0, sub, (uint32)val);
            return TRUE;
        case MAGNUM_COM2_OFF:
            uart_write(1, sub, (uint32)val);
            return TRUE;
        case MAGNUM_RTC_OFF:
            sim_debug(MAGNUM_DBG_RTC, &magnum_dev, "RTC WR sub=0x%X idx=0x%02X <- 0x%02X\n",
                      sub, rtc_index, (uint32)val);
            if ((rtc_index & 0x3Fu) >= 0x0Eu)
                rtc_ram[rtc_index & 0x3Fu] = (uint8)(val & 0xFFu);
            return TRUE;
        case MAGNUM_KBD_OFF:
            if (sub == 0u)
                magnum_kbc_write_data((uint8)(val & 0xFFu));
            else
                magnum_kbc_write_cmd((uint8)(val & 0xFFu));
            return TRUE;
        case MAGNUM_NVRAM_OFF:
        case (MAGNUM_NVRAM_OFF + 0x1000u): {
            uint32 nvoff = off - MAGNUM_NVRAM_OFF;
            sim_debug(MAGNUM_DBG_IO, &magnum_dev, "NVRAM WR off=0x%04X w=%u <- 0x%X\n",
                      nvoff, width, (uint32)val);
            if (nvoff + width <= MAGNUM_NVRAM_SIZE)
                le_store(magnum_nvram, nvoff, width, val);
            return TRUE;
        }
        case MAGNUM_MAC_OFF:
            /* Station-address PROM is read-only. */
            return TRUE;
        case MAGNUM_SOUND_OFF:
            magnum_sound_write(sub, (uint32)val);
            return TRUE;
        case MAGNUM_HOSTFS_OFF:
            if (sub >= 0x10u && sub < 0x20u)
                mips_banner_write(sub - 0x10u, (uint32)val);
            else
                mips_hostfs_write(sub, (uint32)val);
            return TRUE;
        case MAGNUM_LED_OFF:
            magnum_led = (uint32)val;
            return TRUE;
        default:
            return TRUE;
        }
    }

    /* R4030 Local Interrupt Source/Enable at PA 0xF0000000 [R4030] */
    if (pa >= MAGNUM_INT_PHYS_BASE && pa < (MAGNUM_INT_PHYS_BASE + MAGNUM_INT_PHYS_SIZE)) {
        uint32 sub = (uint32)(pa - MAGNUM_INT_PHYS_BASE);
        if (sub == R4030_LOCAL_INT_ENABLE) {
            r4030_local_intr_mask = (uint16)(val & 0xFFFFu);
            sim_debug(MAGNUM_DBG_IRQ, &magnum_dev, "INT_ENABLE write 0x%04X\n",
                      (uint32)r4030_local_intr_mask);
            magnum_irq_update();
        }
        return TRUE;
    }

    /* Jazz G364 Video Framebuffer RAM at PA 0x40000000 [G364] [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_FB_PHYS_BASE && pa < (MAGNUM_FB_PHYS_BASE + MAGNUM_FB_PHYS_SIZE)) {
        magnum_g364_vram_write((uint32)(pa - MAGNUM_FB_PHYS_BASE), width, val);
        return TRUE;
    }

    /* Jazz G364 Video Control / RAMDAC at PA 0x60000000 [G364] [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_G364_PHYS_BASE && pa < (MAGNUM_G364_PHYS_BASE + MAGNUM_G364_PHYS_SIZE)) {
        uint32 off = (uint32)(pa - MAGNUM_G364_PHYS_BASE);
        sim_debug(MAGNUM_DBG_IO, &magnum_dev, "G364 WR off=0x%06X w=%u val=0x%08X\n",
                  off, width, (uint32)val);
        magnum_g364_reg_write(off, (uint32)val);
        return TRUE;
    }

    /* EISA I/O space at PA 0x90000000 [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_EISA_IO_BASE && pa < (MAGNUM_EISA_IO_BASE + MAGNUM_EISA_IO_SIZE)) {
        uint32 port = (uint32)(pa - MAGNUM_EISA_IO_BASE);
        if (port == 0x0070u || port == 0x0071u) {
            sim_debug(MAGNUM_DBG_RTC, &magnum_dev, "EISA RTC WR port=0x%04X idx=0x%02X <- 0x%02X\n",
                      port, rtc_index, (uint32)val);
            if (port == 0x0070u)
                rtc_index = (uint8)(val & 0x7Fu);
            else if ((rtc_index & 0x3Fu) >= 0x0Eu)
                rtc_ram[rtc_index & 0x3Fu] = (uint8)(val & 0xFFu);
            return TRUE;
        }
        if (magnum_mser_handles(port)) {
            magnum_mser_write(port, (uint32)val);
            return TRUE;
        }
        sim_debug(MAGNUM_DBG_IO, &magnum_dev, "EISA IO WR port=0x%04X w=%u val=0x%08X\n",
                  port, width, (uint32)val);
        return TRUE;
    }

    /* EISA Memory space at PA 0x91000000 [R4030] [NETBSD-ARC] */
    if (pa >= MAGNUM_EISA_MEM_BASE && pa < (MAGNUM_EISA_MEM_BASE + MAGNUM_EISA_MEM_SIZE)) {
        sim_debug(MAGNUM_DBG_IO, &magnum_dev, "EISA MEM WR off=0x%06X w=%u val=0x%08X\n",
                  (uint32)(pa - MAGNUM_EISA_MEM_BASE), width, (uint32)val);
        return TRUE;
    }

    sim_debug(MAGNUM_DBG_UNMAP, &magnum_dev, "UNMAPPED WR pa=0x%09llX w=%u val=0x%08X\n",
              (unsigned long long)pa, width, (uint32)val);
    return FALSE;
}

void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val)
{
    if (!mips_phys_read(pa, width, val))
        *val = 0;
}

void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val)
{
    t_uint64 p = pa & 0x1FFFFFFFULL;
    if (p >= MAGNUM_ROM_BASE && (p + width) <= (MAGNUM_ROM_BASE + MAGNUM_ROM_SIZE)) {
        le_store(magnum_rom, (uint32)(p - MAGNUM_ROM_BASE), width, val);
        mips_ifetch_invalidate_phys(p, width);
        return;
    }
    mips_phys_write(pa, width, val);
}
