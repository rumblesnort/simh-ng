/* ip22_io.c: SGI Indy / Indigo2 / Challenge S (IP22 / IP24) System I/O & ARCS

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
     [SGI-IP22]   Silicon Graphics, Inc., Indy / Indigo2 / Challenge S
                  (IP22 / IP24) Hardware Architecture & Technical Reference
     [SGI-MC]     Silicon Graphics, Inc., MC / IMC Specification (0x1FA00000)
     [SGI-HPC3]   Silicon Graphics, Inc., HPC3 Specification (0x1FB80000)
     [SGI-ARCS]   Silicon Graphics, Inc., ARCS Firmware Specification
     [SGI-EFS]    SGI Extent File System (EFS) On-Disk Format (superblock
                  magic 0x072959, 128B dinode, 8B extents, 0xBEEF dir blocks)
     [DS1286]     Dallas Semiconductor DS1286 Watchdog Timekeeper Data Sheet
     [Z8530]      Zilog Z8530 / Z85C30 SCC Technical Manual
     [NETBSD-SGI] NetBSD 11.1/sgimips (ip22.c, imcreg.h, hpcreg.h, int2reg.h,
                  iocreg.h, arcbios.h) - factual register offsets, bitmasks,
                  and ARCS ABI verification only; no code copied
     [IRIX65]     SGI IRIX 6.5.22 (sashARCS) - black-box boot testing only
*/

#include "ip22_defs.h"
#include "../mips_hostfs.h"
#include "../mips_banner.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern UNIT cpu_unit;

/* ======================================================================
   1. IP22 / IP24 Hardware Model Profiles
   ====================================================================== */

const IP22_MODEL ip22_models[IP22_MOD_MAX] = {
    { "INDY-R4400", "SGI Indy R4400SC 200MHz (IP24 Guinness)", "SGI-IP22",
      MIPS_PRID_R4400, MIPS_FIR_R4400, 0x0004E463u, 200, 1024, 256,
      FALSE, FALSE, FALSE, 0x24u, 0x03u },
    { "INDY-R4600", "SGI Indy R4600SC 133MHz (IP24 Guinness)", "SGI-IP22",
      MIPS_PRID_R4600, MIPS_FIR_R4600, 0x0004E463u, 133, 512, 256,
      FALSE, FALSE, FALSE, 0x24u, 0x03u },
    { "INDY-R5000", "SGI Indy R5000SC 180MHz (IP24 Guinness)", "SGI-IP22",
      MIPS_PRID_R5000, MIPS_FIR_R5000, 0x0004E463u, 180, 512, 256,
      FALSE, FALSE, FALSE, 0x24u, 0x03u },
    { "INDY-R4000", "SGI Indy R4000SC 100MHz (IP24 Guinness)", "SGI-IP22",
      MIPS_PRID_R4000, MIPS_FIR_R4400, 0x0004E463u, 100, 1024, 256,
      FALSE, FALSE, FALSE, 0x24u, 0x03u },
    { "INDIGO2-R4400", "SGI Indigo2 R4400SC 250MHz (IP22 Fullhouse)", "SGI-IP22",
      MIPS_PRID_R4400, MIPS_FIR_R4400, 0x0004E463u, 250, 2048, 512,
      TRUE, FALSE, TRUE, 0x15u, 0x13u },
    { "INDIGO2-R4000", "SGI Indigo2 R4000SC 100MHz (IP22 Fullhouse)", "SGI-IP22",
      MIPS_PRID_R4000, MIPS_FIR_R4400, 0x0004E463u, 100, 1024, 512,
      TRUE, FALSE, TRUE, 0x15u, 0x13u },
    { "CHALLENGES-R4400", "SGI Challenge S R4400SC 200MHz (IP24 Server)", "SGI-IP22",
      MIPS_PRID_R4400, MIPS_FIR_R4400, 0x0004E463u, 200, 1024, 256,
      FALSE, TRUE, TRUE, 0x24u, 0x03u },
    { "CHALLENGES-R4600", "SGI Challenge S R4600SC 133MHz (IP24 Server)", "SGI-IP22",
      MIPS_PRID_R4600, MIPS_FIR_R4600, 0x0004E463u, 133, 512, 256,
      FALSE, TRUE, TRUE, 0x24u, 0x03u },
    { "CHALLENGES-R5000", "SGI Challenge S R5000SC 180MHz (IP24 Server)", "SGI-IP22",
      MIPS_PRID_R5000, MIPS_FIR_R5000, 0x0004E463u, 180, 512, 256,
      FALSE, TRUE, TRUE, 0x24u, 0x03u }
};

uint32 ip22_model_idx = IP22_MOD_INDY_R4400;

t_stat ip22_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    (void)uptr; (void)cptr; (void)desc;
    if (val >= 0 && val < IP22_MOD_MAX) {
        ip22_model_idx = (uint32)val;
        if (cpu_unit.capac > (t_addr)ip22_models[ip22_model_idx].max_ram_mb * 1024u * 1024u)
            cpu_unit.capac = (t_addr)ip22_models[ip22_model_idx].max_ram_mb * 1024u * 1024u;
    }
    return cpu_dev.reset(&cpu_dev);
}

t_stat ip22_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    (void)uptr; (void)val; (void)desc;
    fprintf(st, "model=%s (%s)",
            ip22_models[ip22_model_idx].name,
            ip22_models[ip22_model_idx].desc);
    return SCPE_OK;
}

void ip22_cpu_config_init(MIPS_CPU *c)
{
    const IP22_MODEL *m = &ip22_models[ip22_model_idx];
    c->is_r3000 = FALSE;
    c->cp0[CP0_PRID] = m->prid;
    c->cp0[CP0_CONFIG] = m->cp0_config;
    c->fir = m->fir;
    c->count_hz = (m->mhz * 1000000u) / 2u;
}

/* ======================================================================
   2. Memory, ROM, IMC, INT2/INT3, IOC2, DS1286 State
   ====================================================================== */

static uint8 *ip22_ram = NULL;
static t_addr ip22_ram_size = 0;
static uint8 ip22_rom[IP22_ROM_SIZE];

static uint32 imc_cpuctrl0 = 0x00000000u;
static uint32 imc_cpuctrl1 = 0x00000010u;
static uint32 imc_gio64arb = 0x00000000u;
static uint32 imc_rpss_div = 0x00000100u;
static t_uint64 imc_rpss_t0_ns = 0ULL;

static inline t_uint64 ip22_monotonic_ns(void)
{
#if MIPS_HAS_PTHREAD
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (t_uint64)ts.tv_sec * 1000000000ULL + (t_uint64)ts.tv_nsec;
#else
    return (t_uint64)sim_os_msec() * 1000000ULL;
#endif
}

/* IMC Virtual DMA (VDMA) state ([SGI-MC], Linux sgimc.h) */
static uint32 vdma_ctl = 0;
static uint32 vdma_cause = 0;
static uint32 vdma_tlb_hi[4] = { 0, 0, 0, 0 };
static uint32 vdma_tlb_lo[4] = { 0, 0, 0, 0 };
static uint32 vdma_memadr = 0;
static uint32 vdma_mode = 0;
static uint32 vdma_size = 0;
static uint32 vdma_stride = 0;
static uint32 vdma_gio_adrs = 0;
static uint32 vdma_run = 0;
static uint32 imc_dbg_cnt = 0;

static t_bool ip22_phys_rw(t_uint64 pa, uint32 width, t_uint64 *val, t_bool is_write, t_bool is_debug);
static t_uint64 be_load(const uint8 *buf, uint32 off, uint32 width);
static void be_store(uint8 *buf, uint32 off, uint32 width, t_uint64 val);
static uint32 ram_be_load32(uint32 ram_off);
static t_addr ip22_low_ram_bytes(void);
static t_bool ip22_pa_to_ram_off(t_uint64 pa, uint32 len, uint32 *off_out);

static t_uint64 ip22_vdma_translate(uint32 vaddr)
{
    uint32 i;
    static uint32 pte_dbg_cnt = 0;
    if ((vdma_ctl & 0x0010u) == 0u)
        return (t_uint64)vaddr;
    for (i = 0; i < 4u; i++) {
        if ((vdma_tlb_lo[i] & 0x02u) != 0u &&
            (vaddr & 0xFFC00000u) == (vdma_tlb_hi[i] & 0xFFC00000u)) {
            t_uint64 pt_pa = ((t_uint64)((vdma_tlb_lo[i] >> 6) & 0x00FFFFFFu)) << 12;
            uint32 vpn_idx = (vaddr >> 12) & 0x3FFu;
            uint32 pt_off = 0;
            if (ip22_pa_to_ram_off(pt_pa, 4096u, &pt_off)) {
                uint32 pte = ram_be_load32(pt_off + vpn_idx * 4u);
                t_uint64 pfn;
                if (pte_dbg_cnt < 16u) {
                    pte_dbg_cnt++;
                    sim_debug(0x02, &ip22_dev,
                              "VDMA_TLB[%u] va=0x%08X pt_pa=0x%08X idx=%u raw_pte=0x%08X ctl=0x%08X\n",
                              i, vaddr, (uint32)pt_pa, vpn_idx, pte, vdma_ctl);
                }
                if ((pte & 0x02u) == 0u)
                    return (t_uint64)vaddr;
                /* IRIX R4000 pde_t stores EntryLo PFN in bits [25:6] and sw flags in [31:26] */
                pfn = (pte >> 6) & 0x000FFFFFu;
                return (pfn << 12) | (t_uint64)(vaddr & 0x0FFFu);
            }
        }
    }
    return (t_uint64)vaddr;
}

static void ip22_vdma_exec(void)
{
    uint32 lines = (vdma_size >> 16) & 0xFFFFu;
    uint32 bytes_per_line = vdma_size & 0xFFFFu;
    int32 stride = (int32)(int16)(vdma_stride & 0xFFFFu);
    t_bool gio_inc = ((vdma_mode & 0x0008u) != 0u);
    t_bool is_fill = ((vdma_mode & 0x0002u) != 0u);
    t_bool gio_to_mem = ((vdma_mode & 0x0004u) != 0u);
    uint32 mem = vdma_memadr;
    uint32 gio = vdma_gio_adrs;
    uint32 y;

    if (lines == 0u || bytes_per_line == 0u) {
        if (imc_dbg_cnt < 2000u) {
            imc_dbg_cnt++;
            sim_debug(0x02, &ip22_dev,
                      "VDMA_EXEC(noop) ctl=0x%08X tlb0=0x%08X/0x%08X mem=0x%08X mode=0x%08X size=0x%08X stride=0x%08X gio=0x%08X\n",
                      vdma_ctl, vdma_tlb_hi[0], vdma_tlb_lo[0], vdma_memadr, vdma_mode, vdma_size, vdma_stride, vdma_gio_adrs);
        }
        vdma_run = 0u;
        vdma_cause |= 0x08u;
        ip22_int_set_local0(INT2_L0_GDMA);
        return;
    }
    if (imc_dbg_cnt < 2000u) {
        imc_dbg_cnt++;
        sim_debug(0x02, &ip22_dev,
                  "VDMA_EXEC ctl=0x%08X tlb0=0x%08X/0x%08X mem=0x%08X mode=0x%08X size=0x%08X(L=%u,B=%u) stride=%d gio=0x%08X pa0=0x%08X\n",
                  vdma_ctl, vdma_tlb_hi[0], vdma_tlb_lo[0], vdma_memadr, vdma_mode, vdma_size, lines, bytes_per_line, stride, vdma_gio_adrs,
                  (uint32)ip22_vdma_translate(mem));
    }
    if (lines > 4096u)
        lines = 4096u;
    if (bytes_per_line > 16384u)
        bytes_per_line = 16384u;

    vdma_run = 1u;
    for (y = 0; y < lines; y++) {
        uint32 rem = bytes_per_line;
        uint32 cur_mem = mem;
        while (rem > 0u) {
            uint32 page_rem = 0x1000u - (cur_mem & 0x0FFFu);
            uint32 chunk = (rem >= 4u) ? 4u : ((rem >= 2u) ? 2u : 1u);
            t_uint64 pa, val = 0;
            if (!is_fill && chunk > page_rem)
                chunk = (page_rem >= 2u && (page_rem & 1u) == 0u) ? 2u : 1u;
            pa = ip22_vdma_translate(cur_mem);
            if (gio_to_mem) {
                uint32 roff = 0;
                ip22_phys_rw((t_uint64)gio, chunk, &val, FALSE, FALSE);
                if (ip22_pa_to_ram_off(pa, chunk, &roff))
                    be_store(ip22_ram, roff, chunk, val);
            } else {
                uint32 roff = 0;
                if (is_fill) {
                    val = ((t_uint64)vdma_memadr << 32) | (t_uint64)vdma_memadr;
                } else if (ip22_pa_to_ram_off(pa, chunk, &roff)) {
                    val = be_load(ip22_ram, roff, chunk);
                }
                ip22_phys_rw((t_uint64)gio, chunk, &val, TRUE, FALSE);
            }
            if (!is_fill)
                cur_mem += chunk;
            if (gio_inc)
                gio += chunk;
            rem -= chunk;
        }
        if (!is_fill)
            mem = (uint32)((int32)(cur_mem) + stride);
    }

    vdma_memadr = mem;
    vdma_gio_adrs = gio;
    vdma_size = 0u;
    vdma_run = 0x08u; /* VDMA complete */
    vdma_cause |= 0x08u; /* VDMA complete */
    ip22_int_set_local0(INT2_L0_GDMA);
}

static uint8 int_local0_stat = 0;
static uint8 int_local0_mask = 0;
static uint8 int_local1_stat = 0;
static uint8 int_local1_mask = 0;
static uint8 int_map_stat = 0;
static uint8 int_map_mask0 = 0;
static uint8 int_map_mask1 = 0;
static uint8 int_map_pol = 0;

static uint16 pit_count[3];
static uint16 pit_reload[3];
static t_uint64 pit_t0_ns[3];
static uint16 pit_latch[3];
static uint8 pit_latched[3];
static uint8 pit_rw[3];
static uint8 pit_msb[3];
static uint8 pit_mode[3];
static uint8 pit_armed[3];

/* [SGI-IP22]: INT2/INT3 8254 PIT Channel 2 runs at 1 MHz (1 us/tick);
   Channels 0 & 1 cascade from Channel 2 output. Real-time wall-clock
   countdown ensures IRIX findcpufreq() calibrates the true CPU MHz
   consistently across both ARM64 JIT and portable C. */
static uint16 ip22_pit_cur_count(uint32 ch)
{
    t_uint64 now_ns, us, ticks;
    uint32 rel;
    if (ch >= 3u || !pit_armed[ch])
        return pit_count[ch];
    now_ns = ip22_monotonic_ns();
    us = (now_ns > pit_t0_ns[ch]) ? ((now_ns - pit_t0_ns[ch]) / 1000ULL) : 0ULL;
    rel = (pit_reload[ch] == 0u) ? 65536u : (uint32)pit_reload[ch];
    if (ch == 2u) {
        ticks = us;
    } else {
        uint32 rel2 = (pit_reload[2] == 0u) ? 1000u : (uint32)pit_reload[2];
        ticks = us / (t_uint64)rel2;
    }
    if (pit_mode[ch] == 2u || pit_mode[ch] == 3u) {
        uint32 rem = rel - (uint32)(ticks % (t_uint64)rel);
        return (uint16)(rem & 0xFFFFu);
    }
    if (ticks >= (t_uint64)rel)
        return 0u;
    return (uint16)((rel - (uint32)ticks) & 0xFFFFu);
}

static uint8 ioc_write_reg = 0xFFu;
static uint8 ds1286_nvram[64];
static uint32 hpc3_pbus_cfg[2048];
static uint32 io_seen_pa[256];
static uint8  io_seen_wr[256];
static uint32 io_seen_cnt = 0;

static void ip22_io_log_once(t_uint64 pa, t_bool is_write, const char *tag, uint32 width, uint32 val)
{
    uint32 i;
    uint32 p32 = (uint32)pa;
    uint8 wflag = is_write ? 1u : 0u;
    if (!(ip22_dev.dctrl & 0x08u))
        return;
    for (i = 0; i < io_seen_cnt; i++) {
        if (io_seen_pa[i] == p32 && io_seen_wr[i] == wflag)
            return;
    }
    if (io_seen_cnt < 256u) {
        io_seen_pa[io_seen_cnt] = p32;
        io_seen_wr[io_seen_cnt] = wflag;
        io_seen_cnt++;
        sim_debug(0x08, &ip22_dev, "%s %c pa=0x%08X w=%u val=0x%08X\n",
                  tag, is_write ? 'W' : 'R', p32, width, val);
    }
}

static t_stat rom_reset(DEVICE *dptr);
static t_stat ip22_reset(DEVICE *dptr);
static t_stat ip22_pit_svc(UNIT *uptr);

static UNIT rom_unit = { UDATA(NULL, UNIT_FIX, IP22_ROM_SIZE) };
static UNIT ip22_unit = { UDATA(&ip22_pit_svc, UNIT_IDLE, 0) };

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "SGI IP22/IP24 512KB Clean-Room ARCS PROM, PA 0x1FC00000 (S/N IP22ARCS)";
}

static const char *ip22_description(DEVICE *dptr)
{
    (void)dptr;
    return "SGI IP22/IP24 IMC, HPC3, IOC2, INT2/INT3, DS1286 RTC (S/N IP22SYS1)";
}

DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, NULL,
    1, 16, 19, 1, 16, 8,
    NULL, NULL, &rom_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

static DEBTAB ip22_deb[] = {
    { "ARCS", 0x01, "ARCS firmware vector calls" },
    { "IMC",  0x02, "IMC accesses" },
    { "INT",  0x04, "INT2/INT3 interrupts" },
    { "IO",   0x08, "Other I/O accesses" },
    { "KBC",  0x10, "IOC2 8042 keyboard/mouse controller" },
    { NULL, 0 }
};

static uint32 kbc_irqs = 0;

static t_stat ip22_set_testkey(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    uint32 sim_key = 0;
    (void)uptr; (void)val; (void)desc;
    if (cptr == NULL)
        return SCPE_ARG;
    sim_key = (uint32)strtoul(cptr, NULL, 0);
    ip22_kbc_key_event(sim_key, 0u); /* SIM_KEYPRESS_DOWN = 0 */
    ip22_kbc_key_event(sim_key, 1u); /* SIM_KEYPRESS_UP = 1 */
    return SCPE_OK;
}

static t_stat ip22_set_testmouse(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    int32 dx = 0, dy = 0;
    uint32 btns = 0;
    (void)uptr; (void)val; (void)desc;
    if (cptr == NULL)
        return SCPE_ARG;
    if (sscanf(cptr, "%d:%d:%u", &dx, &dy, &btns) < 2)
        return SCPE_ARG;
    ip22_kbc_mouse_event(dx, dy, (btns & 1u) != 0, (btns & 2u) != 0, (btns & 4u) != 0);
    return SCPE_OK;
}

static MTAB ip22_mod[] = {
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, NULL, "TESTKEY",   &ip22_set_testkey,   NULL, NULL, "Inject PS/2 key press/release" },
    { MTAB_XTD | MTAB_VDV | MTAB_VALR, 0, NULL, "TESTMOUSE", &ip22_set_testmouse, NULL, NULL, "Inject PS/2 mouse dx,dy,btns" },
    { 0 }
};

DEVICE ip22_dev = {
    "IP22", &ip22_unit, NULL, ip22_mod,
    1, 16, 16, 4, 16, 32,
    NULL, NULL, &ip22_reset,
    NULL, NULL, NULL, NULL, DEV_DEBUG, 0, ip22_deb,
    NULL, NULL, NULL, NULL, NULL, &ip22_description
};

static t_uint64 be_load(const uint8 *buf, uint32 off, uint32 width)
{
    t_uint64 v = 0;
    uint32 i;
    for (i = 0; i < width; i++)
        v = (v << 8) | buf[off + i];
    return v;
}

static void be_store(uint8 *buf, uint32 off, uint32 width, t_uint64 val)
{
    uint32 i;
    for (i = 0; i < width; i++)
        buf[off + i] = (uint8)(val >> ((width - 1u - i) * 8u));
}

static uint32 ram_be_load32(uint32 ram_off)
{
    if (ip22_ram != NULL && (t_addr)ram_off + 4u <= ip22_ram_size)
        return (uint32)be_load(ip22_ram, ram_off, 4);
    return 0;
}

/* [SGI-MC]: Physical I/O & Boot PROM occupy 0x1F000000..0x1FFFFFFF.
   When RAM <= 368 MB, all RAM sits contiguously at 0x08000000..0x1EFFFFFF.
   When RAM > 368 MB (e.g. Indigo2 384M/480M/512M), split banks cleanly around
   the I/O hole: 256 MB low at 0x08000000..0x17FFFFFF (Banks 0-1) and the
   remainder at 0x20000000.. (Banks 2-3). */
static t_addr ip22_low_ram_bytes(void)
{
    if (ip22_ram_size > IP22_LOW_RAM_MAX)
        return IP22_LOW_RAM_SPLIT;
    return ip22_ram_size;
}

static t_bool ip22_pa_to_ram_off(t_uint64 pa, uint32 len, uint32 *off_out)
{
    t_uint64 low_sz;
    if (ip22_ram == NULL || len == 0u)
        return FALSE;
    low_sz = (t_uint64)ip22_low_ram_bytes();
    if (pa >= IP22_RAM_BASE && pa - IP22_RAM_BASE <= low_sz &&
        (t_uint64)len <= low_sz - (pa - IP22_RAM_BASE)) {
        *off_out = (uint32)(pa - IP22_RAM_BASE);
        return TRUE;
    }
    if ((t_uint64)ip22_ram_size > low_sz) {
        t_uint64 high_sz = (t_uint64)ip22_ram_size - low_sz;
        if (pa >= IP22_HIGH_RAM_BASE && pa - IP22_HIGH_RAM_BASE <= high_sz &&
            (t_uint64)len <= high_sz - (pa - IP22_HIGH_RAM_BASE)) {
            *off_out = (uint32)(low_sz + (pa - IP22_HIGH_RAM_BASE));
            return TRUE;
        }
    }
    return FALSE;
}

static void ensure_ram(void)
{
    if (ip22_ram == NULL || ip22_ram_size != cpu_unit.capac) {
        free(ip22_ram);
        ip22_ram_size = cpu_unit.capac;
        ip22_ram = (uint8 *)calloc(1, (size_t)ip22_ram_size);
        /* Fast-path CPU/JIT RAM window covers low RAM strictly below 0x1F000000 I/O hole */
        mips_board_ram_set(ip22_ram, IP22_RAM_BASE, ip22_low_ram_bytes());
    }
}

uint8 *ip22_dma_ram_ptr(t_uint64 pa, uint32 len)
{
    uint32 off = 0;
    ensure_ram();
    if (ip22_pa_to_ram_off(pa, len, &off))
        return ip22_ram + off;
    return NULL;
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    ensure_ram();
    if (ram_size != NULL)
        *ram_size = ip22_low_ram_bytes();
    return ip22_ram;
}

/* ======================================================================
   3. Interrupt Routing (INT2 / INT3)
   ====================================================================== */

static void ip22_update_irqs(void)
{
    if ((int_map_stat & int_map_mask0) != 0)
        int_local0_stat |= INT2_L0_MAP0;
    else
        int_local0_stat &= ~INT2_L0_MAP0;

    if ((int_map_stat & int_map_mask1) != 0)
        int_local1_stat |= (1u << 3);
    else
        int_local1_stat &= ~(1u << 3);

    if ((int_local0_stat & int_local0_mask) != 0)
        mips_irq_set(0, CAUSE_IP2);
    else
        mips_irq_clr(0, CAUSE_IP2);

    if ((int_local1_stat & int_local1_mask) != 0)
        mips_irq_set(0, CAUSE_IP3);
    else
        mips_irq_clr(0, CAUSE_IP3);
}

static t_stat ip22_pit_svc(UNIT *uptr)
{
    if (pit_armed[0]) {
        mips_irq_set(0, CAUSE_IP4);
        if (pit_mode[0] != 2u && pit_mode[0] != 3u)
            pit_armed[0] = 0u;
    }
    if (pit_armed[1]) {
        mips_irq_set(0, CAUSE_IP5);
        if (pit_mode[1] != 2u && pit_mode[1] != 3u)
            pit_armed[1] = 0u;
    }
    sim_activate_after(uptr, 10000);
    return SCPE_OK;
}

void ip22_int_set_local0(uint8 bit)
{
    int_local0_stat |= bit;
    ip22_update_irqs();
}

void ip22_int_clr_local0(uint8 bit)
{
    int_local0_stat &= ~bit;
    ip22_update_irqs();
}

void ip22_int_set_local1(uint8 bit)
{
    int_local1_stat |= bit;
    ip22_update_irqs();
}

void ip22_int_clr_local1(uint8 bit)
{
    int_local1_stat &= ~bit;
    ip22_update_irqs();
}

void ip22_int_set_map(uint8 bit)
{
    int_map_stat |= bit;
    ip22_update_irqs();
}

void ip22_int_clr_map(uint8 bit)
{
    int_map_stat &= ~bit;
    ip22_update_irqs();
}

void ioasic_irq_set(uint32 bit)
{
    (void)bit;
    ip22_int_set_map(INT2_MAP_SERIAL);
}

void ioasic_irq_clr(uint32 bit)
{
    (void)bit;
    ip22_int_clr_map(INT2_MAP_SERIAL);
}

t_bool ioasic_scc1_rx_dma_put(uint8 ch)
{
    (void)ch;
    return FALSE;
}

/* ======================================================================
   4b. IOC2 8042 PS/2 Keyboard & Mouse Controller
   ====================================================================== */

#ifdef USE_SIM_VIDEO
#include "sim_video.h"
#endif

#define IP22_KBC_Q_SIZE 256u

typedef struct {
    uint8 data;
    uint8 is_aux;
} IP22_KBC_ENTRY;

static IP22_KBC_ENTRY kbc_q[IP22_KBC_Q_SIZE];
static uint32 kbc_head = 0;
static uint32 kbc_tail = 0;
static uint32 kbc_cnt = 0;
static uint8 kbc_ccb = 0x45u;
static uint8 kbc_cmd = 0u;
static uint8 kbc_kbd_param = 0u;
static uint8 kbc_aux_param = 0u;
static uint8 kbc_scanset = 2u;
static t_bool kbc_kbd_en = TRUE;
static t_bool kbc_aux_en = FALSE;
static t_bool kbc_kbd_port_en = TRUE;
static t_bool kbc_aux_port_en = TRUE;
static t_bool kbc_aux_stream = TRUE;

static void kbc_update_irq(void)
{
    if (kbc_cnt > 0u) {
        uint8 is_aux = kbc_q[kbc_head].is_aux;
        uint8 irq_en = is_aux ? (kbc_ccb & 0x02u) : (kbc_ccb & 0x01u);
        if (irq_en != 0u) {
            kbc_irqs++;
            ip22_int_set_map(INT2_MAP_KBDMS);
        } else {
            ip22_int_clr_map(INT2_MAP_KBDMS);
        }
    } else {
        ip22_int_clr_map(INT2_MAP_KBDMS);
    }
}

static void kbc_push(uint8 b, uint8 is_aux)
{
    sim_debug(0x10, &ip22_dev, "KBC PUSH 0x%02X aux=%u cnt=%u\n", b, is_aux, kbc_cnt);
    if (kbc_cnt < IP22_KBC_Q_SIZE) {
        kbc_q[kbc_tail].data = b;
        kbc_q[kbc_tail].is_aux = is_aux;
        kbc_tail = (kbc_tail + 1u) % IP22_KBC_Q_SIZE;
        kbc_cnt++;
    }
    kbc_update_irq();
}

static void ip22_kbc_reset(void)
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
    ip22_int_clr_map(INT2_MAP_KBDMS);
}

static uint8 ip22_kbc_read_status(void)
{
    if (kbc_cnt == 0u)
        return 0x14u;
    return kbc_q[kbc_head].is_aux ? 0x35u : 0x15u;
}

static uint8 ip22_kbc_read_data(void)
{
    uint8 b = 0u;
    if (kbc_cnt > 0u) {
        b = kbc_q[kbc_head].data;
        kbc_head = (kbc_head + 1u) % IP22_KBC_Q_SIZE;
        kbc_cnt--;
    }
    sim_debug(0x10, &ip22_dev, "KBC R DATA -> 0x%02X (rem=%u)\n", b, kbc_cnt);
    kbc_update_irq();
    return b;
}

static void ip22_kbc_write_cmd(uint8 v)
{
    sim_debug(0x10, &ip22_dev, "KBC W CMD 0x%02X\n", v);
    kbc_cmd = v;
    switch (v) {
    case 0x20u: /* Read controller command byte */
        kbc_push(kbc_ccb, 0u);
        kbc_cmd = 0u;
        break;
    case 0x60u: /* Write controller command byte (expects data byte) */
    case 0xD2u: /* Write keyboard output buffer */
    case 0xD3u: /* Write mouse output buffer */
    case 0xD4u: /* Write to mouse */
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
    default:
        kbc_cmd = 0u;
        break;
    }
}

static void ip22_kbc_write_data(uint8 v)
{
    sim_debug(0x10, &ip22_dev, "KBC W DATA 0x%02X (cmd=0x%02X kbd_p=0x%02X aux_p=0x%02X)\n",
              v, kbc_cmd, kbc_kbd_param, kbc_aux_param);
    if (kbc_cmd == 0x60u) {
        kbc_ccb = v;
        kbc_kbd_port_en = ((v & 0x10u) == 0u);
        kbc_aux_port_en = ((v & 0x20u) == 0u);
        kbc_cmd = 0u;
        kbc_update_irq();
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
            kbc_push((uint8)(0x20u | (kbc_aux_en ? 0x20u : 0x00u)), 1u);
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
        case 0xE6u: /* Set scaling 1:1 */
        case 0xE7u: /* Set scaling 2:1 */
            kbc_push(0xFAu, 1u);
            break;
        case 0xE8u: /* Set resolution */
        case 0xF3u: /* Set sample rate */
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
    case 0xF2u: /* Identify */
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
    case 0xFBu: /* Set-3: Set key type typematic */
    case 0xFCu: /* Set-3: Set key type make/break */
    case 0xFDu: /* Set-3: Set key type make-only */
        kbc_kbd_param = v;
        kbc_push(0xFAu, 0u);
        break;
    case 0xF7u: /* Set-3: Set all keys typematic */
    case 0xF8u: /* Set-3: Set all keys make/break */
    case 0xF9u: /* Set-3: Set all keys make-only */
    case 0xFAu: /* Set-3: Set all keys typematic/make/break */
        kbc_push(0xFAu, 0u);
        break;
    default:
        kbc_push(0xFAu, 0u);
        break;
    }
}

void ip22_kbc_key_event(uint32 sim_key, uint32 state)
{
#ifdef USE_SIM_VIDEO
    static const struct { uint32 sim; uint8 set1; uint8 set2; uint8 set3; uint8 ext; } map[] = {
        { SIM_KEY_ESC, 0x01u, 0x76u, 0x08u, 0u },
        { SIM_KEY_1, 0x02u, 0x16u, 0x16u, 0u }, { SIM_KEY_2, 0x03u, 0x1Eu, 0x1Eu, 0u },
        { SIM_KEY_3, 0x04u, 0x26u, 0x26u, 0u }, { SIM_KEY_4, 0x05u, 0x25u, 0x25u, 0u },
        { SIM_KEY_5, 0x06u, 0x2Eu, 0x2Eu, 0u }, { SIM_KEY_6, 0x07u, 0x36u, 0x36u, 0u },
        { SIM_KEY_7, 0x08u, 0x3Du, 0x3Du, 0u }, { SIM_KEY_8, 0x09u, 0x3Eu, 0x3Eu, 0u },
        { SIM_KEY_9, 0x0Au, 0x46u, 0x46u, 0u }, { SIM_KEY_0, 0x0Bu, 0x45u, 0x45u, 0u },
        { SIM_KEY_MINUS, 0x0Cu, 0x4Eu, 0x4Eu, 0u }, { SIM_KEY_EQUALS, 0x0Du, 0x55u, 0x55u, 0u },
        { SIM_KEY_BACKSPACE, 0x0Eu, 0x66u, 0x66u, 0u }, { SIM_KEY_TAB, 0x0Fu, 0x0Du, 0x0Du, 0u },
        { SIM_KEY_Q, 0x10u, 0x15u, 0x15u, 0u }, { SIM_KEY_W, 0x11u, 0x1Du, 0x1Du, 0u },
        { SIM_KEY_E, 0x12u, 0x24u, 0x24u, 0u }, { SIM_KEY_R, 0x13u, 0x2Du, 0x2Du, 0u },
        { SIM_KEY_T, 0x14u, 0x2Cu, 0x2Cu, 0u }, { SIM_KEY_Y, 0x15u, 0x35u, 0x35u, 0u },
        { SIM_KEY_U, 0x16u, 0x3Cu, 0x3Cu, 0u }, { SIM_KEY_I, 0x17u, 0x43u, 0x43u, 0u },
        { SIM_KEY_O, 0x18u, 0x44u, 0x44u, 0u }, { SIM_KEY_P, 0x19u, 0x4Du, 0x4Du, 0u },
        { SIM_KEY_LEFT_BRACKET, 0x1Au, 0x54u, 0x54u, 0u }, { SIM_KEY_RIGHT_BRACKET, 0x1Bu, 0x5Bu, 0x5Bu, 0u },
        { SIM_KEY_ENTER, 0x1Cu, 0x5Au, 0x5Au, 0u }, { SIM_KEY_CTRL_L, 0x1Du, 0x14u, 0x11u, 0u },
        { SIM_KEY_A, 0x1Eu, 0x1Cu, 0x1Cu, 0u }, { SIM_KEY_S, 0x1Fu, 0x1Bu, 0x1Bu, 0u },
        { SIM_KEY_D, 0x20u, 0x23u, 0x23u, 0u }, { SIM_KEY_F, 0x21u, 0x2Bu, 0x2Bu, 0u },
        { SIM_KEY_G, 0x22u, 0x34u, 0x34u, 0u }, { SIM_KEY_H, 0x23u, 0x33u, 0x33u, 0u },
        { SIM_KEY_J, 0x24u, 0x3Bu, 0x3Bu, 0u }, { SIM_KEY_K, 0x25u, 0x42u, 0x42u, 0u },
        { SIM_KEY_L, 0x26u, 0x4Bu, 0x4Bu, 0u }, { SIM_KEY_SEMICOLON, 0x27u, 0x4Cu, 0x4Cu, 0u },
        { SIM_KEY_SINGLE_QUOTE, 0x28u, 0x52u, 0x52u, 0u }, { SIM_KEY_BACKQUOTE, 0x29u, 0x0Eu, 0x0Eu, 0u },
        { SIM_KEY_SHIFT_L, 0x2Au, 0x12u, 0x12u, 0u }, { SIM_KEY_BACKSLASH, 0x2Bu, 0x5Du, 0x5Cu, 0u },
        { SIM_KEY_Z, 0x2Cu, 0x1Au, 0x1Au, 0u }, { SIM_KEY_X, 0x2Du, 0x22u, 0x22u, 0u },
        { SIM_KEY_C, 0x2Eu, 0x21u, 0x21u, 0u }, { SIM_KEY_V, 0x2Fu, 0x2Au, 0x2Au, 0u },
        { SIM_KEY_B, 0x30u, 0x32u, 0x32u, 0u }, { SIM_KEY_N, 0x31u, 0x31u, 0x31u, 0u },
        { SIM_KEY_M, 0x32u, 0x3Au, 0x3Au, 0u }, { SIM_KEY_COMMA, 0x33u, 0x41u, 0x41u, 0u },
        { SIM_KEY_PERIOD, 0x34u, 0x49u, 0x49u, 0u }, { SIM_KEY_SLASH, 0x35u, 0x4Au, 0x4Au, 0u },
        { SIM_KEY_SHIFT_R, 0x36u, 0x59u, 0x59u, 0u }, { SIM_KEY_ALT_L, 0x38u, 0x11u, 0x19u, 0u },
        { SIM_KEY_SPACE, 0x39u, 0x29u, 0x29u, 0u }, { SIM_KEY_CAPS_LOCK, 0x3Au, 0x58u, 0x14u, 0u },
        { SIM_KEY_F1, 0x3Bu, 0x05u, 0x07u, 0u }, { SIM_KEY_F2, 0x3Cu, 0x06u, 0x0Fu, 0u },
        { SIM_KEY_F3, 0x3Du, 0x04u, 0x17u, 0u }, { SIM_KEY_F4, 0x3Eu, 0x0Cu, 0x1Fu, 0u },
        { SIM_KEY_F5, 0x3Fu, 0x03u, 0x27u, 0u }, { SIM_KEY_F6, 0x40u, 0x0Bu, 0x2Fu, 0u },
        { SIM_KEY_F7, 0x41u, 0x83u, 0x37u, 0u }, { SIM_KEY_F8, 0x42u, 0x0Au, 0x3Fu, 0u },
        { SIM_KEY_F9, 0x43u, 0x01u, 0x47u, 0u }, { SIM_KEY_F10, 0x44u, 0x09u, 0x4Fu, 0u },
        { SIM_KEY_F11, 0x57u, 0x78u, 0x56u, 0u }, { SIM_KEY_F12, 0x58u, 0x07u, 0x5Eu, 0u },
        { SIM_KEY_CTRL_R, 0x1Du, 0x14u, 0x58u, 1u }, { SIM_KEY_ALT_R, 0x38u, 0x11u, 0x39u, 1u },
        { SIM_KEY_HOME, 0x47u, 0x6Cu, 0x6Eu, 1u }, { SIM_KEY_UP, 0x48u, 0x75u, 0x63u, 1u },
        { SIM_KEY_PAGE_UP, 0x49u, 0x7Du, 0x6Fu, 1u }, { SIM_KEY_LEFT, 0x4Bu, 0x6Bu, 0x61u, 1u },
        { SIM_KEY_RIGHT, 0x4Du, 0x74u, 0x6Au, 1u }, { SIM_KEY_END, 0x4Fu, 0x69u, 0x65u, 1u },
        { SIM_KEY_DOWN, 0x50u, 0x72u, 0x60u, 1u }, { SIM_KEY_PAGE_DOWN, 0x51u, 0x7Au, 0x6Du, 1u },
        { SIM_KEY_INSERT, 0x52u, 0x70u, 0x67u, 1u }, { SIM_KEY_DELETE, 0x53u, 0x71u, 0x64u, 1u }
    };
    uint32 i;
    t_bool pressed = (state == SIM_KEYPRESS_DOWN || state == SIM_KEYPRESS_REPEAT);
    t_bool translate = ((kbc_ccb & 0x40u) != 0u);

    if (!kbc_kbd_en)
        return;

    for (i = 0u; i < (uint32)(sizeof(map) / sizeof(map[0])); i++) {
        if (map[i].sim == sim_key) {
            if (translate) {
                if (map[i].ext)
                    kbc_push(0xE0u, 0u);
                kbc_push((uint8)(map[i].set1 | (pressed ? 0x00u : 0x80u)), 0u);
            } else if (kbc_scanset == 3u) {
                if (!pressed)
                    kbc_push(0xF0u, 0u);
                kbc_push(map[i].set3, 0u);
            } else {
                if (map[i].ext)
                    kbc_push(0xE0u, 0u);
                if (!pressed)
                    kbc_push(0xF0u, 0u);
                kbc_push(map[i].set2, 0u);
            }
            return;
        }
    }
#else
    (void)sim_key; (void)state;
#endif
}

void ip22_kbc_mouse_event(int32 dx, int32 dy, t_bool b1, t_bool b2, t_bool b3)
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
    if (kbc_cnt + 3u > IP22_KBC_Q_SIZE)
        return;
    kbc_push(hdr, 1u);
    kbc_push((uint8)(dx & 0xFF), 1u);
    kbc_push((uint8)(dy_ps2 & 0xFF), 1u);
#else
    (void)dx; (void)dy; (void)b1; (void)b2; (void)b3;
#endif
}

/* ======================================================================
   5. Physical Bus Read / Write
   ====================================================================== */

static t_bool ip22_phys_rw(t_uint64 pa, uint32 width, t_uint64 *val, t_bool is_write, t_bool is_debug)
{
    const IP22_MODEL *m = &ip22_models[ip22_model_idx];
    ensure_ram();

    /* Newport (NG1) GIO64 Graphics at 0x1F0F0000 */
    if (!(ng1_dev.flags & DEV_DIS) &&
        pa >= IP22_PHYS_NG1_BASE && pa < IP22_PHYS_NG1_BASE + IP22_PHYS_NG1_SIZE) {
        uint32 off = (uint32)(pa - IP22_PHYS_NG1_BASE);
        if (width == 8u) {
            if (is_write) {
                if ((off & 0x17FCu) == 0x0230u) {
                    /* 64-bit hostrw0+hostrw1: latch set.hostrw1 (low 32) before hostrw0 (high 32) */
                    ip22_ng1_write(0x0234u, 4u, (uint32)(*val & 0xFFFFFFFFu));
                    ip22_ng1_write(off, 4u, (uint32)(*val >> 32));
                } else {
                    ip22_ng1_write(off, 4u, (uint32)(*val >> 32));
                    ip22_ng1_write(off + 4u, 4u, (uint32)(*val & 0xFFFFFFFFu));
                }
            } else {
                *val = ((t_uint64)ip22_ng1_read(off, 4u) << 32) |
                       (t_uint64)ip22_ng1_read(off + 4u, 4u);
            }
        } else {
            if (is_write) ip22_ng1_write(off, width, (uint32)*val);
            else *val = ip22_ng1_read(off, width);
        }
        return TRUE;
    }

    /* Main RAM: low window 0x08000000..<=0x1EFFFFFF and Indigo2 high window 0x20000000..
       Strictly disjoint from 0x1F000000..0x1FFFFFFF I/O & Boot PROM space. */
    {
        uint32 off = 0;
        if ((pa < 0x1F000000ULL || pa >= 0x20000000ULL) &&
            ip22_pa_to_ram_off(pa, width, &off)) {
            if (is_write) {
                be_store(ip22_ram, off, width, *val);
                mips_ifetch_invalidate_phys(pa, width);
            } else {
                *val = be_load(ip22_ram, off, width);
            }
            return TRUE;
        }
    }

    /* MC Low-Memory Alias: 0x00000000..0x0007FFFF -> RAM[0..512KB] */
    if (pa + width <= IP22_LOW_ALIAS_SIZE && ip22_ram != NULL) {
        uint32 off = (uint32)pa;
        if (is_write) {
            be_store(ip22_ram, off, width, *val);
            mips_ifetch_invalidate_phys(IP22_RAM_BASE + off, width);
        } else {
            *val = be_load(ip22_ram, off, width);
        }
        return TRUE;
    }

    /* Boot PROM: 0x1FC00000..0x1FC7FFFF (read-only to guest; writable by loader/debug) */
    if (pa >= IP22_PHYS_ROM_BASE && pa + width <= IP22_PHYS_ROM_END) {
        uint32 off = (uint32)(pa - IP22_PHYS_ROM_BASE);
        if (is_write) {
            if (is_debug)
                be_store(ip22_rom, off, width, *val);
        } else {
            *val = be_load(ip22_rom, off, width);
        }
        return TRUE;
    }

    /* IMC: 0x1FA00000..0x1FA01FFF */
    if (pa >= IP22_PHYS_IMC_BASE && pa < IP22_PHYS_IMC_END) {
        uint32 off = (uint32)(pa - IP22_PHYS_IMC_BASE);
        if (is_write) {
            switch (off) {
            case IMC_CPUCTRL0: imc_cpuctrl0 = (uint32)*val; break;
            case IMC_CPUCTRL1: imc_cpuctrl1 = (uint32)*val; break;
            case IMC_GIO64ARB: imc_gio64arb = (uint32)*val; break;
            case IMC_RPSS_DIV: imc_rpss_div = (uint32)*val; break;
            case IMC_DMA_CTL:  vdma_ctl = (uint32)*val; break;
            case IMC_DMA_TLB_HI0: vdma_tlb_hi[0] = (uint32)*val; break;
            case IMC_DMA_TLB_LO0: vdma_tlb_lo[0] = (uint32)*val; break;
            case IMC_DMA_TLB_HI1: vdma_tlb_hi[1] = (uint32)*val; break;
            case IMC_DMA_TLB_LO1: vdma_tlb_lo[1] = (uint32)*val; break;
            case IMC_DMA_TLB_HI2: vdma_tlb_hi[2] = (uint32)*val; break;
            case IMC_DMA_TLB_LO2: vdma_tlb_lo[2] = (uint32)*val; break;
            case IMC_DMA_TLB_HI3: vdma_tlb_hi[3] = (uint32)*val; break;
            case IMC_DMA_TLB_LO3: vdma_tlb_lo[3] = (uint32)*val; break;
            case IMC_DMA_CAUSE:
                vdma_cause &= ~(uint32)*val;
                if ((uint32)*val == 0u)
                    vdma_cause = 0u;
                if (vdma_cause == 0u) {
                    vdma_run = 0u;
                    ip22_int_clr_local0(INT2_L0_GDMA);
                }
                break;
            case IMC_DMA_MEMADR:
            case IMC_DMA_MEMADR_D:
                vdma_memadr = (uint32)*val;
                break;
            case IMC_DMA_MODE:   vdma_mode = (uint32)*val; break;
            case IMC_DMA_SIZE:   vdma_size = (uint32)*val; break;
            case IMC_DMA_STRIDE: vdma_stride = (uint32)*val; break;
            case IMC_DMA_GIO_ADRS:
                vdma_gio_adrs = (uint32)*val;
                ip22_vdma_exec();
                break;
            case IMC_DMA_STDMA:
                ip22_vdma_exec();
                break;
            default: break;
            }
        } else {
            uint32 v = 0;
            switch (off) {
            case IMC_CPUCTRL0: v = imc_cpuctrl0; break;
            case IMC_CPUCTRL1: v = imc_cpuctrl1; break;
            case IMC_SYSID:    v = m->imc_sysid; break;
            case IMC_RPSS_DIV: v = imc_rpss_div; break;
            case IMC_GIO64ARB: v = imc_gio64arb; break;
            case IMC_DMA_CTL:  v = vdma_ctl; break;
            case IMC_DMA_TLB_HI0: v = vdma_tlb_hi[0]; break;
            case IMC_DMA_TLB_LO0: v = vdma_tlb_lo[0]; break;
            case IMC_DMA_TLB_HI1: v = vdma_tlb_hi[1]; break;
            case IMC_DMA_TLB_LO1: v = vdma_tlb_lo[1]; break;
            case IMC_DMA_TLB_HI2: v = vdma_tlb_hi[2]; break;
            case IMC_DMA_TLB_LO2: v = vdma_tlb_lo[2]; break;
            case IMC_DMA_TLB_HI3: v = vdma_tlb_hi[3]; break;
            case IMC_DMA_TLB_LO3: v = vdma_tlb_lo[3]; break;
            case IMC_DMA_CAUSE: v = vdma_cause; break;
            case IMC_DMA_MEMADR:
            case IMC_DMA_MEMADR_D: v = vdma_memadr; break;
            case IMC_DMA_MODE:   v = vdma_mode; break;
            case IMC_DMA_SIZE:   v = vdma_size; break;
            case IMC_DMA_STRIDE: v = vdma_stride; break;
            case IMC_DMA_GIO_ADRS: v = vdma_gio_adrs; break;
            case IMC_DMA_RUN:  v = vdma_run; break;
            case IMC_MEMCFG0:
            {
                uint32 mb = (uint32)(ip22_ram_size >> 20);
                uint32 mb0 = (mb > 128u) ? 128u : mb;
                uint32 sz0 = (mb0 >= 4u) ? ((mb0 / 4u) - 1u) : 0u;
                uint32 bank0 = 0x2000u | ((sz0 & 0x1Fu) << 8) | 0x20u;
                uint32 bank1 = 0u;
                if (mb > 128u) {
                    uint32 mb1 = (mb - 128u > 128u) ? 128u : (mb - 128u);
                    uint32 sz1 = (mb1 >= 4u) ? ((mb1 / 4u) - 1u) : 0u;
                    bank1 = 0x2000u | ((sz1 & 0x1Fu) << 8) | 0x40u;
                }
                v = (bank1 << 16) | bank0;
                break;
            }
            case IMC_MEMCFG1:
            {
                /* [SGI-MC]: When RAM <= 368 MB, Bank 2 sits at 0x18000000 (base 0x60, <=112 MB).
                   When RAM > 368 MB (Indigo2 384M/480M/512M), skip the 0x1F000000 I/O hole:
                   Bank 2 sits at 0x20000000 (base 0x80) and Bank 3 at 0x28000000 (base 0xA0). */
                uint32 mb = (uint32)(ip22_ram_size >> 20);
                uint32 bank2 = 0u, bank3 = 0u;
                if (mb > 256u) {
                    uint32 mb2 = (mb - 256u > 128u) ? 128u : (mb - 256u);
                    uint32 sz2 = (mb2 >= 4u) ? ((mb2 / 4u) - 1u) : 0u;
                    uint32 base2 = (mb > 368u) ? 0x80u : 0x60u;
                    bank2 = 0x2000u | ((sz2 & 0x1Fu) << 8) | base2;
                }
                if (mb > 384u) {
                    uint32 mb3 = (mb - 384u > 128u) ? 128u : (mb - 384u);
                    uint32 sz3 = (mb3 >= 4u) ? ((mb3 / 4u) - 1u) : 0u;
                    bank3 = 0x2000u | ((sz3 & 0x1Fu) << 8) | 0xA0u;
                }
                v = (bank3 << 16) | bank2;
                break;
            }
            case IMC_RPSS:
                v = (uint32)((ip22_monotonic_ns() - imc_rpss_t0_ns) / 100ULL);
                break;
            default: break;
            }
            *val = v;
        }
        if (off >= 0x0100u && off != IMC_RPSS && imc_dbg_cnt < 2000u) {
            imc_dbg_cnt++;
            sim_debug(0x02, &ip22_dev, "IMC %c off=0x%04X w=%u val=0x%08X\n",
                      is_write ? 'W' : 'R', off, width, (uint32)*val);
        }
        ip22_io_log_once(pa, is_write, "IMC", width, (uint32)*val);
        return TRUE;
    }

    /* HPC3 SCSI0/1 DMA */
    if (pa >= IP22_PHYS_SCSI0_DMA && pa < IP22_PHYS_SCSI0_DMA + 0x2000u) {
        uint32 off = (uint32)(pa - IP22_PHYS_SCSI0_DMA);
        if (is_write) ip22_wdsc_dma_write(0, off, (uint32)*val);
        else *val = ip22_wdsc_dma_read(0, off);
        return TRUE;
    }
    if (pa >= IP22_PHYS_SCSI1_DMA && pa < IP22_PHYS_SCSI1_DMA + 0x2000u) {
        uint32 off = (uint32)(pa - IP22_PHYS_SCSI1_DMA);
        if (is_write) ip22_wdsc_dma_write(1, off, (uint32)*val);
        else *val = ip22_wdsc_dma_read(1, off);
        return TRUE;
    }

    /* HPC3 Ethernet DMA (RX 0x0000..0x1FFC, TX 0x2000..0x3FFC) */
    if (pa >= IP22_PHYS_ENET_DMA && pa < IP22_PHYS_ENET_DMA + 0x4000u) {
        uint32 off = (uint32)(pa - IP22_PHYS_ENET_DMA);
        if (is_write) ip22_sq_dma_write(off, (uint32)*val);
        else *val = ip22_sq_dma_read(off);
        return TRUE;
    }

    /* WD33C93B SCSI0/1 PIO (0x1FBC0000/0x1FBC8000 + 0x1FBC4000/0x1FBCC000 aliases) */
    if (pa >= IP22_PHYS_SCSI0_PIO && pa < IP22_PHYS_SCSI1_PIO) {
        uint32 off = (uint32)(pa - IP22_PHYS_SCSI0_PIO);
        if (is_write) ip22_wdsc_pio_write(0, off, (uint32)*val);
        else *val = ip22_wdsc_pio_read(0, off);
        return TRUE;
    }
    if (pa >= IP22_PHYS_SCSI1_PIO && pa < 0x1FBD0000ULL) {
        uint32 off = (uint32)(pa - IP22_PHYS_SCSI1_PIO);
        if (is_write) ip22_wdsc_pio_write(1, off, (uint32)*val);
        else *val = ip22_wdsc_pio_read(1, off);
        return TRUE;
    }

    /* SEEQ 8003 Ethernet PIO */
    if (pa >= IP22_PHYS_ENET_PIO && pa < IP22_PHYS_ENET_PIO + 0x100u) {
        uint32 off = (uint32)(pa - IP22_PHYS_ENET_PIO);
        if (is_write) ip22_sq_pio_write(off, (uint32)*val);
        else *val = ip22_sq_pio_read(off);
        return TRUE;
    }

    /* Z8530 SCC at 0x1FBD9830 (Ch B = +0x03/+0x07, Ch A = +0x0B/+0x0F) */
    if (pa >= IP22_PHYS_SCC_BASE && pa < IP22_PHYS_SCC_BASE + 0x10u) {
        uint32 off = (uint32)(pa - IP22_PHYS_SCC_BASE);
        uint32 scc_off = (off & 0x0Cu) | 1u;
        if (is_write) {
            ip22_io_log_once(pa, TRUE, "SCC", width, (uint32)*val & 0xFFu);
            mips_scc_write(0, scc_off, (uint32)*val);
        } else {
            *val = mips_scc_read(0, scc_off);
            ip22_io_log_once(pa, FALSE, "SCC", width, (uint32)*val);
        }
        return TRUE;
    }

    /* HAL2 Audio (0x1FBD8000..0x1FBD83FF) */
    if (pa >= IP22_PHYS_HAL2_BASE && pa < IP22_PHYS_HAL2_END) {
        uint32 off = (uint32)(pa - IP22_PHYS_HAL2_BASE);
        if (is_write) ip22_hal2_write(off, (uint32)*val);
        else *val = ip22_hal2_read(off);
        return TRUE;
    }

    /* HPC3 PBUS DMA (0x1FBA0000..0x1FBBFFFF) */
    if (pa >= IP22_PHYS_PBUS_DMA_BASE && pa < IP22_PHYS_PBUS_DMA_END) {
        uint32 off = (uint32)(pa - IP22_PHYS_PBUS_DMA_BASE);
        if (is_write) ip22_pbus_dma_write(off, (uint32)*val);
        else *val = ip22_pbus_dma_read(off);
        return TRUE;
    }

    /* HPC3 PBUS DMA/PIO config space (0x1FBDC000..0x1FBDDFFF) */
    if (pa >= 0x1FBDC000ULL && pa < 0x1FBDE000ULL) {
        uint32 idx = (uint32)((pa - 0x1FBDC000ULL) >> 2) & 0x7FFu;
        if (is_write)
            hpc3_pbus_cfg[idx] = (uint32)*val;
        else
            *val = hpc3_pbus_cfg[idx];
        ip22_io_log_once(pa, is_write, "PBUS_CFG", width,
                         is_write ? (uint32)*val : hpc3_pbus_cfg[idx]);
        return TRUE;
    }

    /* INT2 (0x1FBD9000) / INT3 (0x1FBD9880) */
    if ((m->is_fullhouse && pa >= IP22_PHYS_INT2_BASE && pa < IP22_PHYS_INT2_BASE + 0x40u) ||
        (!m->is_fullhouse && pa >= IP22_PHYS_INT3_BASE && pa < IP22_PHYS_INT3_BASE + 0x40u)) {
        uint32 base = m->is_fullhouse ? (uint32)IP22_PHYS_INT2_BASE : (uint32)IP22_PHYS_INT3_BASE;
        uint32 off = (uint32)(pa - base);
        uint32 reg = (off & ~3u) | 3u;
        if (is_write) {
            uint8 v = (uint8)(*val & 0xFFu);
            switch (reg) {
            case INT2_LOCAL0_MASK:  int_local0_mask = v; ip22_update_irqs(); break;
            case INT2_LOCAL1_MASK:  int_local1_mask = v; ip22_update_irqs(); break;
            case INT2_MAP_MASK0:    int_map_mask0 = v; ip22_update_irqs(); break;
            case INT2_MAP_MASK1:    int_map_mask1 = v; ip22_update_irqs(); break;
            case INT2_MAP_POL:      int_map_pol = v; break;
            case INT2_TIMER_CLEAR:
                if (v & 1u) mips_irq_clr(0, CAUSE_IP4);
                if (v & 2u) mips_irq_clr(0, CAUSE_IP5);
                break;
            case INT2_TIMER_0:
            case INT2_TIMER_1:
            case INT2_TIMER_2:
            {
                uint32 ch = (reg - INT2_TIMER_0) >> 2;
                t_bool arm = FALSE;
                if (pit_rw[ch] == 1u) {
                    pit_count[ch] = (pit_count[ch] & 0xFF00u) | v;
                    arm = TRUE;
                } else if (pit_rw[ch] == 2u) {
                    pit_count[ch] = (pit_count[ch] & 0x00FFu) | ((uint16)v << 8);
                    arm = TRUE;
                } else if (pit_rw[ch] == 3u) {
                    if (!pit_msb[ch]) {
                        pit_count[ch] = (pit_count[ch] & 0xFF00u) | v;
                    } else {
                        pit_count[ch] = (pit_count[ch] & 0x00FFu) | ((uint16)v << 8);
                        arm = TRUE;
                    }
                    pit_msb[ch] ^= 1u;
                }
                if (arm) {
                    pit_reload[ch] = pit_count[ch];
                    pit_t0_ns[ch] = ip22_monotonic_ns();
                    pit_armed[ch] = (pit_count[ch] != 0 || pit_mode[ch] == 2u || pit_mode[ch] == 3u) ? 1u : 0u;
                }
                break;
            }
            case INT2_TIMER_CONTROL:
            {
                uint32 ch = (v >> 6) & 3u;
                uint32 rw = (v >> 4) & 3u;
                if (ch < 3u) {
                    if (rw == 0u) {
                        pit_latch[ch] = ip22_pit_cur_count(ch);
                        pit_latched[ch] = 1u;
                    } else {
                        pit_mode[ch] = (v >> 1) & 7u;
                        pit_rw[ch] = (uint8)rw;
                        pit_msb[ch] = 0;
                        pit_armed[ch] = 0u;
                    }
                }
                break;
            }
            default: break;
            }
        } else {
            uint8 v = 0;
            switch (reg) {
            case INT2_LOCAL0_STATUS: v = int_local0_stat; break;
            case INT2_LOCAL0_MASK:   v = int_local0_mask; break;
            case INT2_LOCAL1_STATUS: v = int_local1_stat; break;
            case INT2_LOCAL1_MASK:   v = int_local1_mask; break;
            case INT2_MAP_STATUS:    v = int_map_stat; break;
            case INT2_MAP_MASK0:     v = int_map_mask0; break;
            case INT2_MAP_MASK1:     v = int_map_mask1; break;
            case INT2_MAP_POL:       v = int_map_pol; break;
            case INT2_TIMER_0:
            case INT2_TIMER_1:
            case INT2_TIMER_2:
            {
                uint32 ch = (reg - INT2_TIMER_0) >> 2;
                uint16 cur = pit_latched[ch] ? pit_latch[ch] : ip22_pit_cur_count(ch);
                if (!pit_msb[ch]) v = (uint8)(cur & 0xFFu);
                else {
                    v = (uint8)(cur >> 8);
                    pit_latched[ch] = 0;
                }
                pit_msb[ch] ^= 1u;
                break;
            }
            default: break;
            }
            *val = v;
        }
        ip22_io_log_once(pa, is_write, "IMC", width, (uint32)*val);
        return TRUE;
    }

    /* IOC2 (0x1FBD9800..0x1FBD987F) */
    if (pa >= IP22_PHYS_IOC2_BASE && pa < IP22_PHYS_INT3_BASE) {
        uint32 off = (uint32)(pa - IP22_PHYS_IOC2_BASE);
        uint32 reg = (off & ~3u) | 3u;
        if (is_write) {
            uint8 v = (uint8)(*val & 0xFFu);
            if (reg == 0x43u) {
                ip22_kbc_write_data(v);
            } else if (reg == 0x47u) {
                ip22_kbc_write_cmd(v);
            } else if (reg == 0x73u) {
                ioc_write_reg = v;
            } else if (reg == 0x7Bu) {
                /* [SGI-IP22] IOC2 panel/power control (0x1FBD987B):
                   IRIX keeps power-on bits set (0x3F); writing 0x00 requests
                   clean hardware power-down / halt. */
                if (v == 0x00u)
                    mips_cpu[0].halted = TRUE;
            }
        } else {
            if (reg == 0x43u) {
                *val = ip22_kbc_read_data();
            } else if (reg == 0x47u) {
                *val = ip22_kbc_read_status();
            } else if (reg == 0x5Bu) {
                *val = m->ioc_sysid;
            } else if (reg == 0x73u) {
                *val = ioc_write_reg;
            } else {
                *val = 0;
            }
        }
        ip22_io_log_once(pa, is_write, "IOC2", width, (uint32)*val);
        return TRUE;
    }

    /* DS1286 RTC (0x1FBE0000) */
    if (pa >= IP22_PHYS_RTC_BASE && pa < IP22_PHYS_RTC_BASE + 0x100u) {
        uint32 reg = (uint32)((pa - IP22_PHYS_RTC_BASE) >> 2) & 0x3Fu;
        if (is_write) {
            ds1286_nvram[reg] = (uint8)(*val & 0xFFu);
        } else {
            time_t now = time(NULL);
            struct tm *tm = gmtime(&now);
            uint8 v = ds1286_nvram[reg];
            if (tm != NULL) {
                switch (reg) {
                case 0x01u: v = (uint8)(((tm->tm_sec / 10) << 4) | (tm->tm_sec % 10)); break;
                case 0x02u: v = (uint8)(((tm->tm_min / 10) << 4) | (tm->tm_min % 10)); break;
                case 0x04u: v = (uint8)(((tm->tm_hour / 10) << 4) | (tm->tm_hour % 10)); break;
                case 0x06u: v = (uint8)(tm->tm_wday + 1); break;
                case 0x08u: v = (uint8)(((tm->tm_mday / 10) << 4) | (tm->tm_mday % 10)); break;
                case 0x09u: v = (uint8)((((tm->tm_mon + 1) / 10) << 4) | ((tm->tm_mon + 1) % 10)); break;
                case 0x0Au:
                {
                    /* SGI IP22/IP24 DS1286 RTC stores year relative to 1940 (leap-year aligned). */
                    int y = tm->tm_year - 40;
                    if (y < 0)
                        y = 0;
                    else if (y > 99)
                        y = 99;
                    v = (uint8)(((y / 10) << 4) | (y % 10));
                    break;
                }
                default: break;
                }
            }
            *val = v;
        }
        ip22_io_log_once(pa, is_write, "IMC", width, (uint32)*val);
        return TRUE;
    }

    /* Clean-Room Firmware HOSTFS doorbell (PA 0x1FBF0000..0x1FBF000F) [SIMH-HOSTFS] */
    if (pa >= MIPS_HOSTFS_PHYS_BASE && pa < MIPS_HOSTFS_PHYS_BASE + MIPS_HOSTFS_MMIO_SIZE) {
        uint32 off = (uint32)(pa - MIPS_HOSTFS_PHYS_BASE);
        if (is_write)
            mips_hostfs_write(off, (uint32)*val);
        else
            *val = mips_hostfs_read(off);
        return TRUE;
    }
    /* Dynamic Clean-Room Firmware Boot Banner MMIO (PA 0x1FBF0010..0x1FBF001F) [FB-021] */
    if (pa >= MIPS_BANNER_PHYS_BASE && pa < MIPS_BANNER_PHYS_BASE + MIPS_BANNER_MMIO_SIZE) {
        uint32 off = (uint32)(pa - MIPS_BANNER_PHYS_BASE);
        if (is_write)
            mips_banner_write(off, (uint32)*val);
        else
            *val = mips_banner_read(off);
        return TRUE;
    }

    if (!is_write)
        *val = 0;
    if (pa >= 0x1F000000ULL)
        ip22_io_log_once(pa, is_write, "UNHANDLED", width, (uint32)*val);
    return TRUE;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    return ip22_phys_rw(pa, width, val, FALSE, FALSE);
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    return ip22_phys_rw(pa, width, &val, TRUE, FALSE);
}

void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val)
{
    ip22_phys_rw(pa, width, val, FALSE, TRUE);
}

void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val)
{
    ip22_phys_rw(pa, width, &val, TRUE, TRUE);
}

static t_stat rom_reset(DEVICE *dptr)
{
    (void)dptr;
    ensure_ram();
    return SCPE_OK;
}

static REG ip22_reg[] = {
    { HRDATA(INT_L0S, int_local0_stat, 8) },
    { HRDATA(INT_L0M, int_local0_mask, 8) },
    { HRDATA(INT_L1S, int_local1_stat, 8) },
    { HRDATA(INT_L1M, int_local1_mask, 8) },
    { HRDATA(INT_MS,  int_map_stat, 8) },
    { HRDATA(INT_MM0, int_map_mask0, 8) },
    { HRDATA(INT_MM1, int_map_mask1, 8) },
    { HRDATA(KBC_CCB, kbc_ccb, 8) },
    { DRDATA(KBC_SCANSET, kbc_scanset, 8) },
    { FLDATA(KBC_KBD_EN, kbc_kbd_en, 0) },
    { FLDATA(KBC_AUX_EN, kbc_aux_en, 0) },
    { DRDATA(KBC_CNT, kbc_cnt, 32) },
    { DRDATA(KBC_IRQS, kbc_irqs, 32) },
    { NULL }
};

static t_stat ip22_reset(DEVICE *dptr)
{
    (void)dptr;
    ip22_dev.registers = ip22_reg;
    ensure_ram();
    int_local0_stat = 0;
    int_local0_mask = 0;
    int_local1_stat = 0;
    int_local1_mask = 0;
    int_map_stat = 0;
    int_map_mask0 = 0;
    int_map_mask1 = 0;
    vdma_ctl = 0;
    vdma_cause = 0;
    memset(vdma_tlb_hi, 0, sizeof(vdma_tlb_hi));
    memset(vdma_tlb_lo, 0, sizeof(vdma_tlb_lo));
    vdma_memadr = 0;
    vdma_mode = 0;
    vdma_size = 0;
    vdma_stride = 0;
    vdma_gio_adrs = 0;
    vdma_run = 0;
    imc_rpss_t0_ns = ip22_monotonic_ns();
    memset(pit_count, 0, sizeof(pit_count));
    memset(pit_reload, 0, sizeof(pit_reload));
    memset(pit_t0_ns, 0, sizeof(pit_t0_ns));
    memset(pit_latch, 0, sizeof(pit_latch));
    memset(pit_latched, 0, sizeof(pit_latched));
    memset(pit_rw, 0, sizeof(pit_rw));
    memset(pit_msb, 0, sizeof(pit_msb));
    memset(pit_mode, 0, sizeof(pit_mode));
    memset(pit_armed, 0, sizeof(pit_armed));
    memset(hpc3_pbus_cfg, 0, sizeof(hpc3_pbus_cfg));
    io_seen_cnt = 0;
    ip22_kbc_reset();
    mips_irq_clr(0, CAUSE_IP4);
    mips_irq_clr(0, CAUSE_IP5);
    sim_activate_after(&ip22_unit, 10000);
    return SCPE_OK;
}

#include "ip22_midi.h"
#include "ip22_hal2.h"
