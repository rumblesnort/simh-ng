/* magnum_io.c: MIPS Magnum R4000 (R4030 / Jazz) platform I/O skeleton

   Copyright (c) 2026, Richard Fogle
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
    uint8 rx_buf[16];
    uint32 rx_head;
    uint32 rx_tail;
    uint32 rx_count;
} MAGNUM_UART;

static MAGNUM_UART magnum_uart[2];

/* MC146818 / DS1287 RTC state [MC146818] */
static uint8 rtc_index = 0;
static uint8 rtc_ram[64];

/* i8042 PS/2 stub state */
static uint8 kbd_status = 0x10u; /* Keyboard unlocked */
static uint8 kbd_data = 0x00u;

/* Devices */
static t_stat rom_reset(DEVICE *dptr);
static t_stat magnum_reset(DEVICE *dptr);
static t_stat com_svc(UNIT *uptr);

static UNIT rom_unit = { UDATA(NULL, 0, MAGNUM_ROM_SIZE) };
static UNIT magnum_unit = { UDATA(NULL, 0, 0) };
static UNIT com_unit = { UDATA(&com_svc, 0, 0), 2000 };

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

DEVICE magnum_dev = {
    "MAGNUM", &magnum_unit, NULL, magnum_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &magnum_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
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
    int32 c = sim_poll_kbd();
    if (c == SCPE_STOP || c == SCPE_BREAK)
        return c;
    if (c & SCPE_KFLAG) {
        uint8 ch = (uint8)(c & 0xFF);
        if (ch == '\n')
            ch = '\r';
        uart_rx_push(&magnum_uart[0], ch);
    }
    sim_activate(uptr, 2000);
    return SCPE_OK;
}

/* NS16550A read/write [NS16550A] */
static uint32 uart_read(uint32 idx, uint32 reg)
{
    MAGNUM_UART *u = &magnum_uart[idx & 1u];
    switch (reg & 7u) {
    case UART_RBR:
        if (u->lcr & UART_LCR_DLAB)
            return u->dll;
        return uart_rx_pop(u);
    case UART_IER:
        if (u->lcr & UART_LCR_DLAB)
            return u->dlh;
        return u->ier;
    case UART_IIR:
        if (u->rx_count > 0 && (u->ier & 0x01u))
            return 0xC4u; /* RDA pending */
        if (u->ier & 0x02u)
            return 0xC2u; /* THRE pending */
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
        break;
    case UART_IER:
        if (u->lcr & UART_LCR_DLAB)
            u->dlh = b;
        else
            u->ier = b & 0x0Fu;
        break;
    case UART_FCR:
        u->fcr = b;
        if (b & 0x02u) {
            u->rx_head = 0;
            u->rx_tail = 0;
            u->rx_count = 0;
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

/* MC146818 / DS1287 RTC read [MC146818] */
static uint8 to_bcd(uint32 v)
{
    return (uint8)(((v / 10u) << 4) | (v % 10u));
}

static uint32 rtc_data_read(void)
{
    time_t now = time(NULL);
    struct tm *t = gmtime(&now);
    uint8 idx = rtc_index & 0x3Fu;
    if (!t)
        return rtc_ram[idx];
    switch (idx) {
    case 0x00u: return to_bcd((uint32)t->tm_sec);
    case 0x02u: return to_bcd((uint32)t->tm_min);
    case 0x04u: return to_bcd((uint32)t->tm_hour);
    case 0x06u: return to_bcd((uint32)(t->tm_wday + 1));
    case 0x07u: return to_bcd((uint32)t->tm_mday);
    case 0x08u: return to_bcd((uint32)(t->tm_mon + 1));
    case 0x09u: return to_bcd((uint32)(t->tm_year % 100));
    case 0x0Au: return 0x26u; /* Divider running, UIP=0 */
    case 0x0Bu: return 0x02u; /* 24-hour mode, BCD */
    case 0x0Du: return 0x80u; /* VRT=1 (valid RAM & time) */
    default:    return rtc_ram[idx];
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
    r4030_itimer_interval = 10u;
    memset(r4030_dma_regs, 0, sizeof(r4030_dma_regs));
    memset(magnum_uart, 0, sizeof(magnum_uart));
    magnum_led = 0;
    rtc_index = 0;
    kbd_status = 0x10u;
    kbd_data = 0;
    sim_activate(&com_unit, 2000);
    return SCPE_OK;
}

/* Required SIMH MIPS memory & bus hooks */
uint8 *mips_ram_ptr(t_addr *ram_size)
{
    if (!magnum_ram || magnum_ram_size != (t_addr)cpu_unit.capac) {
        free(magnum_ram);
        magnum_ram_size = (t_addr)cpu_unit.capac;
        magnum_ram = (uint8 *)calloc(1, (size_t)magnum_ram_size);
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
    case R4030_ITIMER_RELOAD:   return 0;
    default:                    return 0;
    }
}

static void r4030_write(uint32 off, uint32 val)
{
    if (off >= R4030_DMA_BASE && off < R4030_DMA_END) {
        r4030_dma_regs[(off - R4030_DMA_BASE) >> 2] = val;
        return;
    }
    switch (off & 0xFFFu) {
    case R4030_GCONFIG:         r4030_gconfig = val; break;
    case R4030_DMA_TBL_BASE:    r4030_dma_tbl_base = val; break;
    case R4030_DMA_TBL_LIMIT:   r4030_dma_tbl_limit = val; break;
    case R4030_DMA_TBL_INVAL:   break;
    case R4030_NV_PROT:         r4030_nv_prot = val; break;
    case R4030_MEM_DIAG:        r4030_mem_diag = val; break;
    case R4030_INTR_MASK:       r4030_intr_mask = val; break;
    case R4030_ITIMER_INTERVAL: r4030_itimer_interval = val; break;
    case R4030_ITIMER_RELOAD:   break;
    default:                    break;
    }
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    if (!magnum_ram)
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
        case MAGNUM_COM1_OFF:
            *val = uart_read(0, sub);
            return TRUE;
        case MAGNUM_COM2_OFF:
            *val = uart_read(1, sub);
            return TRUE;
        case MAGNUM_RTC_OFF:
            *val = (sub == 0) ? rtc_index : rtc_data_read();
            return TRUE;
        case MAGNUM_KBD_OFF:
            *val = (sub == 4) ? kbd_status : kbd_data;
            return TRUE;
        case MAGNUM_NVRAM_OFF:
            if (sub + width <= MAGNUM_NVRAM_SIZE)
                *val = le_load(magnum_nvram, sub, width);
            else
                *val = 0;
            return TRUE;
        case MAGNUM_LED_OFF:
            *val = magnum_led;
            return TRUE;
        default:
            *val = 0;
            return TRUE;
        }
    }

    *val = 0;
    return FALSE;
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    if (!magnum_ram)
        mips_ram_ptr(NULL);

    /* Main RAM */
    if (pa < magnum_ram_size && (pa + width) <= magnum_ram_size) {
        le_store(magnum_ram, (uint32)pa, width, val);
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
        case MAGNUM_COM1_OFF:
            uart_write(0, sub, (uint32)val);
            return TRUE;
        case MAGNUM_COM2_OFF:
            uart_write(1, sub, (uint32)val);
            return TRUE;
        case MAGNUM_RTC_OFF:
            if (sub == 0)
                rtc_index = (uint8)(val & 0x7Fu);
            else if ((rtc_index & 0x3Fu) >= 0x0Eu)
                rtc_ram[rtc_index & 0x3Fu] = (uint8)(val & 0xFFu);
            return TRUE;
        case MAGNUM_KBD_OFF:
            return TRUE;
        case MAGNUM_NVRAM_OFF:
            if (sub + width <= MAGNUM_NVRAM_SIZE)
                le_store(magnum_nvram, sub, width, val);
            return TRUE;
        case MAGNUM_LED_OFF:
            magnum_led = (uint32)val;
            return TRUE;
        default:
            return TRUE;
        }
    }

    return FALSE;
}

void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val)
{
    if (!mips_phys_read(pa, width, val))
        *val = 0;
}

void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val)
{
    mips_phys_write(pa, width, val);
}
