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
#include "sim_disk.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern UNIT cpu_unit;
extern DEVICE rz_dev;
extern DEVICE scc0_dev;
extern DEVICE sq_dev;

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
static uint32 imc_rpss_t0 = 0;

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

static t_bool ip22_phys_rw(t_uint64 pa, uint32 width, t_uint64 *val, t_bool is_write);
static t_uint64 be_load(const uint8 *buf, uint32 off, uint32 width);
static void be_store(uint8 *buf, uint32 off, uint32 width, t_uint64 val);
static uint32 ram_be_load32(uint32 ram_off);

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
            if (pt_pa >= IP22_RAM_BASE && pt_pa + 4096ULL <= IP22_RAM_BASE + ip22_ram_size) {
                uint32 pte = ram_be_load32((uint32)(pt_pa - IP22_RAM_BASE) + vpn_idx * 4u);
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
                ip22_phys_rw((t_uint64)gio, chunk, &val, FALSE);
                if (pa >= IP22_RAM_BASE && pa + chunk <= IP22_RAM_BASE + ip22_ram_size)
                    be_store(ip22_ram, (uint32)(pa - IP22_RAM_BASE), chunk, val);
            } else {
                if (is_fill) {
                    val = ((t_uint64)vdma_memadr << 32) | (t_uint64)vdma_memadr;
                } else if (pa >= IP22_RAM_BASE && pa + chunk <= IP22_RAM_BASE + ip22_ram_size) {
                    val = be_load(ip22_ram, (uint32)(pa - IP22_RAM_BASE), chunk);
                }
                ip22_phys_rw((t_uint64)gio, chunk, &val, TRUE);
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
static uint16 pit_latch[3];
static uint8 pit_latched[3];
static uint8 pit_rw[3];
static uint8 pit_msb[3];
static uint8 pit_mode[3];
static uint8 pit_armed[3];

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

static void ram_be_store32(uint32 ram_off, uint32 val)
{
    if (ip22_ram != NULL && (t_addr)ram_off + 4u <= ip22_ram_size)
        be_store(ip22_ram, ram_off, 4, val);
}

static uint32 ram_be_load32(uint32 ram_off)
{
    if (ip22_ram != NULL && (t_addr)ram_off + 4u <= ip22_ram_size)
        return (uint32)be_load(ip22_ram, ram_off, 4);
    return 0;
}

static void ensure_ram(void)
{
    if (ip22_ram == NULL || ip22_ram_size != cpu_unit.capac) {
        free(ip22_ram);
        ip22_ram_size = cpu_unit.capac;
        ip22_ram = (uint8 *)calloc(1, (size_t)ip22_ram_size);
        mips_board_ram_set(ip22_ram, IP22_RAM_BASE, ip22_ram_size);
    }
}

uint8 *mips_ram_ptr(t_addr *ram_size)
{
    ensure_ram();
    if (ram_size != NULL)
        *ram_size = ip22_ram_size;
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
   4. Clean-Room ARCS Firmware Engine (SPB, FVT, Components, Env, VH)
   ====================================================================== */

#define ARCS_SPB_VA         0x88001000u
#define ARCS_RB_VA          0x88001700u
#define ARCS_DB_VA          0x88001780u
#define ARCS_FVT_VA         0x88001800u
#define ARCS_PVT_VA         0x88001900u
#define ARCS_SYSID_VA       0x88001980u
#define ARCS_MEMDESC_VA     0x880019A0u
#define ARCS_COMP_VA        0x88001A00u
#define ARCS_STRINGS_VA     0x88001D00u
#define ARCS_SCRATCH_VA     0x88000400u
#define ARCS_ARGV_VA        0x88000800u
#define ARCS_TRAMP_BASE     0xBFC01000u

#define ARCS_ESUCCESS       0u
#define ARCS_EAGAIN         3u
#define ARCS_EBADF          4u
#define ARCS_EINVAL         7u
#define ARCS_EIO            8u
#define ARCS_ENOENT         14u

typedef struct {
    char name[32];
    char val[128];
} ARCS_ENV;

static ARCS_ENV arcs_env[32];
static uint32 arcs_env_count = 0;

typedef struct {
    t_bool open;
    uint32 unit;
    uint32 lbn_start;
    t_uint64 size;
    t_uint64 pos;
    uint8 *mem_buf;
} ARCS_FD;

static ARCS_FD arcs_fds[16];
static uint32 arcs_boot_entry = 0;
static uint32 arcs_retry_flag = 0;

static void arcs_setenv_c(const char *k, const char *v)
{
    uint32 i;
    for (i = 0; i < arcs_env_count; i++) {
        if (strcmp(arcs_env[i].name, k) == 0) {
            strncpy(arcs_env[i].val, v, sizeof(arcs_env[i].val) - 1);
            arcs_env[i].val[sizeof(arcs_env[i].val) - 1] = '\0';
            return;
        }
    }
    if (arcs_env_count < 32) {
        strncpy(arcs_env[arcs_env_count].name, k, 31);
        strncpy(arcs_env[arcs_env_count].val, v, 127);
        arcs_env_count++;
    }
}

static const char *arcs_getenv_c(const char *k)
{
    uint32 i;
    for (i = 0; i < arcs_env_count; i++) {
        if (strcmp(arcs_env[i].name, k) == 0)
            return arcs_env[i].val;
    }
    return NULL;
}

static void arcs_init_state(void)
{
    const IP22_MODEL *m = &ip22_models[ip22_model_idx];
    uint32 i;
    uint32 str_off = ARCS_STRINGS_VA - 0x88000000u;

    ensure_ram();
    for (i = 0; i < 16u; i++) {
        free(arcs_fds[i].mem_buf);
        arcs_fds[i].mem_buf = NULL;
    }
    memset(arcs_fds, 0, sizeof(arcs_fds));
    arcs_fds[0].open = TRUE; /* stdin */
    arcs_fds[1].open = TRUE; /* stdout */

    arcs_env_count = 0;
    arcs_setenv_c("SystemPartition", "scsi(0)disk(1)rdisk(0)partition(0)");
    arcs_setenv_c("OSLoadPartition", "scsi(0)disk(1)rdisk(0)partition(0)");
    arcs_setenv_c("OSLoader", "netbsd");
    arcs_setenv_c("OSLoadFilename", "/netbsd");
    arcs_setenv_c("ConsoleIn", "serial(0)");
    arcs_setenv_c("ConsoleOut", "serial(0)");
    arcs_setenv_c("console", "d");
    arcs_setenv_c("dbaud", "9600");
    arcs_setenv_c("rbaud", "19200");
    arcs_setenv_c("AutoLoad", "No");
    arcs_setenv_c("netaddr", "10.0.2.15");
    arcs_setenv_c("nogfxkbd", "1");
    arcs_setenv_c("eaddr", "08:00:69:12:34:56");
    arcs_setenv_c("cpufreq", "200");

    /* Populate ARCS SPB at 0x88001000 ([SGI-ARCS], [NETBSD-SGI] arcbios.h) */
    {
        uint32 spb = ARCS_SPB_VA - 0x88000000u;
        memset(ip22_ram + spb, 0, 0x800u);
        ram_be_store32(spb + 0x00u, 0x53435241u); /* Signature "ARCS" */
        ram_be_store32(spb + 0x04u, 0x00000038u); /* Length */
        be_store(ip22_ram, spb + 0x08u, 2, 1u);   /* Version */
        be_store(ip22_ram, spb + 0x0Au, 2, 10u);  /* Revision */
        ram_be_store32(spb + 0x0Cu, ARCS_RB_VA);  /* RestartBlock */
        ram_be_store32(spb + 0x10u, ARCS_DB_VA);  /* DebugBlock */
        ram_be_store32(spb + 0x1Cu, 37u * 4u);    /* FirmwareVectorLength */
        ram_be_store32(spb + 0x20u, ARCS_FVT_VA); /* FirmwareVector */
        ram_be_store32(spb + 0x24u, 32u * 4u);    /* PrivateVectorLength */
        ram_be_store32(spb + 0x28u, ARCS_PVT_VA); /* PrivateVector */

        {
            uint32 rb = ARCS_RB_VA - 0x88000000u;
            memset(ip22_ram + rb, 0, 0x100u);
            ram_be_store32(rb + 0x00u, 0x42545352u); /* Signature "RSTB" */
            ram_be_store32(rb + 0x04u, 0x00000034u); /* Length */
            be_store(ip22_ram, rb + 0x08u, 2, 1u);   /* Version */
            be_store(ip22_ram, rb + 0x0Au, 2, 10u);  /* Revision */
        }
    }

    /* Populate 37-entry FirmwareVector table */
    for (i = 0; i < 40u; i++)
        ram_be_store32((ARCS_FVT_VA - 0x88000000u) + i * 4u, ARCS_TRAMP_BASE + i * 16u);

    /* Populate 32-entry PrivateVector table */
    for (i = 0; i < 32u; i++)
        ram_be_store32((ARCS_PVT_VA - 0x88000000u) + i * 4u, ARCS_TRAMP_BASE + (40u + i) * 16u);

    /* Populate SystemId at ARCS_SYSID_VA */
    {
        uint32 sid = ARCS_SYSID_VA - 0x88000000u;
        memcpy(ip22_ram + sid, "SGI     IP22    ", 16);
    }

    /* Populate Component Tree: System -> CPU -> ICache -> DCache -> SCache */
    {
        uint32 sys = ARCS_COMP_VA - 0x88000000u;
        uint32 cpu = sys + 0x40u;
        uint32 ic  = sys + 0x80u;
        uint32 dc  = sys + 0xC0u;
        uint32 sc  = sys + 0x100u;
        size_t slen = strlen(m->arcs_sysid) + 1u;
        memcpy(ip22_ram + str_off, m->arcs_sysid, slen);
        /* SystemClass = 0 */
        ram_be_store32(sys + 0x00u, 0u);
        ram_be_store32(sys + 0x04u, 0u);
        ram_be_store32(sys + 0x1Cu, (uint32)slen);
        ram_be_store32(sys + 0x20u, ARCS_STRINGS_VA);
        /* CPU: ProcessorClass = 1, CentralProcessor = 1 */
        ram_be_store32(cpu + 0x00u, 1u);
        ram_be_store32(cpu + 0x04u, 1u);
        {
            const char *cpu_id = "MIPS-R4400";
            size_t clen = strlen(cpu_id) + 1u;
            uint32 coff = str_off + (uint32)slen;
            memcpy(ip22_ram + coff, cpu_id, clen);
            ram_be_store32(cpu + 0x1Cu, (uint32)clen);
            ram_be_store32(cpu + 0x20u, ARCS_STRINGS_VA + (uint32)slen);
            slen += clen;
        }
        /* ICache: CacheClass = 2, PrimaryICache = 3, Key = 0x00010502 (16KB, 32B line) */
        ram_be_store32(ic + 0x00u, 2u);
        ram_be_store32(ic + 0x04u, 3u);
        ram_be_store32(ic + 0x10u, 0x00010502u);
        /* DCache: CacheClass = 2, PrimaryDCache = 4, Key = 0x00010502 (16KB, 32B line) */
        ram_be_store32(dc + 0x00u, 2u);
        ram_be_store32(dc + 0x04u, 4u);
        ram_be_store32(dc + 0x10u, 0x00010502u);
        /* SCache: CacheClass = 2, SecondaryCache = 7, Key = 0x00010508 (1MB, 32B line) */
        ram_be_store32(sc + 0x00u, 2u);
        ram_be_store32(sc + 0x04u, 7u);
        ram_be_store32(sc + 0x10u, 0x00010508u);
        if (!(ng1_dev.flags & DEV_DIS)) {
            uint32 ng1c = sys + 0x140u;
            uint32 monc = sys + 0x180u;
            const char *ng1_id = "SGI-NG1";
            size_t nlen = strlen(ng1_id) + 1u;
            memcpy(ip22_ram + str_off + (uint32)slen, ng1_id, nlen);
            ram_be_store32(ng1c + 0x00u, 4u);  /* ControllerClass */
            ram_be_store32(ng1c + 0x04u, 19u); /* DisplayController */
            ram_be_store32(ng1c + 0x08u, 0x06u); /* Output | ConsoleOut */
            ram_be_store32(ng1c + 0x0Cu, 1u);
            ram_be_store32(ng1c + 0x1Cu, (uint32)nlen);
            ram_be_store32(ng1c + 0x20u, ARCS_STRINGS_VA + (uint32)slen);
            ram_be_store32(monc + 0x00u, 5u);  /* PeripheralClass */
            ram_be_store32(monc + 0x04u, 29u); /* MonitorPeripheral */
            ram_be_store32(monc + 0x08u, 0x06u);
        }
    }

    /* Populate SGI ARCS MemoryDescriptors (7=FirmwarePermanent, 3=FreeMemory) */
    {
        uint32 md = ARCS_MEMDESC_VA - 0x88000000u;
        ram_be_store32(md + 0x00u, 7u); /* FirmwarePermanent */
        ram_be_store32(md + 0x04u, 0x08000u);
        ram_be_store32(md + 0x08u, 0x00004u); /* 16 KB */

        ram_be_store32(md + 0x10u, 3u); /* FreeMemory */
        ram_be_store32(md + 0x14u, 0x08004u);
        ram_be_store32(md + 0x18u, (uint32)((ip22_ram_size >> 12) - 4u));
    }
}

static t_bool arcs_va_to_pa(uint32 va, uint32 *pa_out)
{
    if (va >= 0x80000000u && va < 0xC0000000u) {
        *pa_out = va & 0x1FFFFFFFu;
        return TRUE;
    }
    {
        t_uint64 pa64 = 0;
        uint32 exc = 0;
        t_bool refill = FALSE, xtlb = FALSE;
        if (mips_vtop(&mips_cpu[0], SEXT32(va), ACC_LOAD, &pa64, &exc, &refill, &xtlb)) {
            *pa_out = (uint32)pa64;
            return TRUE;
        }
    }
    *pa_out = va & 0x1FFFFFFFu;
    return FALSE;
}

static uint32 arcs_read_guest_str(uint32 va, char *out, uint32 max_len)
{
    uint32 pa = 0;
    uint32 i;
    for (i = 0; i + 1 < max_len; i++) {
        t_uint64 v = 0;
        arcs_va_to_pa(va + i, &pa);
        mips_phys_read_debug(pa, 1, &v);
        out[i] = (char)(v & 0xFFu);
        if (out[i] == '\0')
            return i;
    }
    out[max_len - 1] = '\0';
    return max_len - 1;
}

static t_bool arcs_read_unit_bytes(UNIT *u, t_uint64 byte_off, uint8 *dst, uint32 len)
{
    uint32 done = 0;
    if (u == NULL || !(u->flags & UNIT_ATT))
        return FALSE;
    while (done < len) {
        uint8 sec[512];
        t_uint64 cur = byte_off + (t_uint64)done;
        uint32 lbn = (uint32)(cur / 512u);
        uint32 in_sec = (uint32)(cur % 512u);
        uint32 chunk = 512u - in_sec;
        t_seccnt sects = 0;
        if (chunk > len - done)
            chunk = len - done;
        if (sim_disk_rdsect(u, (t_lba)lbn, sec, &sects, 1) != SCPE_OK || sects == 0)
            return FALSE;
        memcpy(dst + done, sec + in_sec, chunk);
        done += chunk;
    }
    return TRUE;
}

static t_bool arcs_open_vh_file(uint32 unit_id, const char *fname, uint32 *fd_out)
{
    UNIT *u = rz_dev.units + unit_id;
    uint8 vh[512];
    uint32 magic, i;

    if (unit_id >= 7 || !(u->flags & UNIT_ATT))
        return FALSE;

    if (!arcs_read_unit_bytes(u, 0, vh, 512))
        return FALSE;
    magic = (uint32)be_load(vh, 0, 4);
    if (magic != 0x0BE5A941u)
        return FALSE;

    for (i = 0; i < 15u; i++) {
        uint32 off = 72u + i * 16u;
        char entry[16];
        uint32 lbn, nbytes;
        memcpy(entry, vh + off, 8);
        entry[8] = '\0';
        lbn = (uint32)be_load(vh, off + 8u, 4);
        nbytes = (uint32)be_load(vh, off + 12u, 4);
        if (nbytes > 0 && strcmp(entry, fname) == 0) {
            uint32 fd;
            for (fd = 2; fd < 16u; fd++) {
                if (!arcs_fds[fd].open) {
                    arcs_fds[fd].open = TRUE;
                    arcs_fds[fd].unit = unit_id;
                    arcs_fds[fd].lbn_start = lbn;
                    arcs_fds[fd].size = nbytes;
                    arcs_fds[fd].pos = 0;
                    *fd_out = fd;
                    return TRUE;
                }
            }
        }
    }
    return FALSE;
}

typedef struct {
    uint32 bn;
    uint32 len;
    uint32 ex_offset;
} EFS_EXTENT;

static t_bool efs_read_inode(UNIT *u, uint32 part_lbn, uint32 fs_firstcg,
                             uint32 fs_cgfsize, uint32 fs_cgisize, uint32 ino,
                             uint16 *mode_out, uint32 *size_out,
                             int16 *numextents_out, EFS_EXTENT exts[12])
{
    uint8 d[128];
    uint32 inopcg = fs_cgisize * 4u;
    uint32 cg, idx, blk, off, i;
    if (inopcg == 0)
        return FALSE;
    cg = ino / inopcg;
    idx = ino % inopcg;
    blk = part_lbn + fs_firstcg + cg * fs_cgfsize + (idx / 4u);
    off = (idx % 4u) * 128u;
    if (!arcs_read_unit_bytes(u, (t_uint64)blk * 512ULL + (t_uint64)off, d, 128u))
        return FALSE;
    *mode_out = (uint16)be_load(d, 0, 2);
    *size_out = (uint32)be_load(d, 8, 4);
    *numextents_out = (int16)be_load(d, 28, 2);
    for (i = 0; i < 12u; i++) {
        t_uint64 raw = be_load(d, 32u + i * 8u, 8);
        exts[i].bn = (uint32)((raw >> 32) & 0xFFFFFFu);
        exts[i].len = (uint32)((raw >> 24) & 0xFFu);
        exts[i].ex_offset = (uint32)(raw & 0xFFFFFFu);
    }
    return TRUE;
}

static t_bool efs_read_inode_data(UNIT *u, uint32 part_lbn, uint32 size,
                                  int16 numextents, const EFS_EXTENT exts[12],
                                  uint8 **buf_out)
{
    uint8 *out;
    uint32 done = 0;
    int32 i;

    if (size == 0) {
        *buf_out = (uint8 *)malloc(1);
        return (*buf_out != NULL);
    }
    out = (uint8 *)malloc(size);
    if (out == NULL)
        return FALSE;

    if (numextents <= 12) {
        for (i = 0; i < numextents && done < size; i++) {
            uint32 bytes = exts[i].len * 512u;
            if (bytes > size - done)
                bytes = size - done;
            if (bytes > 0 && !arcs_read_unit_bytes(u, ((t_uint64)part_lbn + exts[i].bn) * 512ULL, out + done, bytes)) {
                free(out);
                return FALSE;
            }
            done += bytes;
        }
    } else {
        uint32 numindirs = exts[0].ex_offset;
        uint32 k;
        if (numindirs == 0 || numindirs > 12u)
            numindirs = 1u;
        for (k = 0; k < numindirs && done < size; k++) {
            uint32 ibytes = exts[k].len * 512u;
            uint8 *ibuf = (uint8 *)malloc(ibytes);
            uint32 j;
            if (ibuf == NULL) {
                free(out);
                return FALSE;
            }
            if (!arcs_read_unit_bytes(u, ((t_uint64)part_lbn + exts[k].bn) * 512ULL, ibuf, ibytes)) {
                free(ibuf);
                free(out);
                return FALSE;
            }
            for (j = 0; j + 8u <= ibytes && done < size; j += 8u) {
                t_uint64 raw = be_load(ibuf, j, 8);
                uint32 bn = (uint32)((raw >> 32) & 0xFFFFFFu);
                uint32 len = (uint32)((raw >> 24) & 0xFFu);
                uint32 bytes = len * 512u;
                if (len == 0)
                    continue;
                if (bytes > size - done)
                    bytes = size - done;
                if (!arcs_read_unit_bytes(u, ((t_uint64)part_lbn + bn) * 512ULL, out + done, bytes)) {
                    free(ibuf);
                    free(out);
                    return FALSE;
                }
                done += bytes;
            }
            free(ibuf);
        }
    }
    *buf_out = out;
    return TRUE;
}

static t_bool arcs_read_efs_file(uint32 unit_id, uint32 part_num, const char *path,
                                 uint8 **buf_out, uint32 *size_out)
{
    UNIT *u = rz_dev.units + unit_id;
    uint8 vh[512], sb[512];
    uint32 magic, part_lbn, part_nblks, fs_magic;
    uint32 fs_firstcg, fs_cgfsize, fs_cgisize;
    uint32 cur_ino = 2u;
    const char *p = path;

    if (unit_id >= 7u || !(u->flags & UNIT_ATT) || part_num >= 16u || path == NULL)
        return FALSE;
    if (!arcs_read_unit_bytes(u, 0, vh, 512u))
        return FALSE;
    if ((uint32)be_load(vh, 0, 4) != 0x0BE5A941u)
        return FALSE;
    part_nblks = (uint32)be_load(vh, 312u + part_num * 12u, 4);
    part_lbn = (uint32)be_load(vh, 312u + part_num * 12u + 4u, 4);
    if (part_nblks == 0)
        return FALSE;

    if (!arcs_read_unit_bytes(u, ((t_uint64)part_lbn + 1ULL) * 512ULL, sb, 512u))
        return FALSE;
    fs_magic = (uint32)be_load(sb, 28, 4);
    if (fs_magic != 0x00072959u && fs_magic != 0x0007295Au)
        return FALSE;
    fs_firstcg = (uint32)be_load(sb, 4, 4);
    fs_cgfsize = (uint32)be_load(sb, 8, 4);
    fs_cgisize = (uint32)be_load(sb, 12, 2);
    (void)magic;

    while (*p == '/')
        p++;
    while (*p != '\0') {
        char comp[64];
        size_t clen = 0;
        uint16 mode = 0;
        uint32 dsz = 0;
        int16 nexts = 0;
        EFS_EXTENT exts[12];
        uint8 *dir_buf = NULL;
        uint32 pos;
        t_bool found = FALSE;

        while (*p != '\0' && *p != '/') {
            if (clen + 1u < sizeof(comp))
                comp[clen++] = *p;
            p++;
        }
        comp[clen] = '\0';
        while (*p == '/')
            p++;
        if (clen == 0)
            continue;

        if (!efs_read_inode(u, part_lbn, fs_firstcg, fs_cgfsize, fs_cgisize,
                            cur_ino, &mode, &dsz, &nexts, exts))
            return FALSE;
        if ((mode & 0xF000u) != 0x4000u)
            return FALSE;
        if (!efs_read_inode_data(u, part_lbn, dsz, nexts, exts, &dir_buf))
            return FALSE;

        for (pos = 0; pos + 512u <= dsz && !found; pos += 512u) {
            const uint8 *blk = dir_buf + pos;
            uint16 dmagic = (uint16)be_load(blk, 0, 2);
            uint8 slots = blk[3];
            uint8 s;
            if (dmagic != 0xBEEFu)
                continue;
            for (s = 0; s < slots; s++) {
                uint32 soff = (uint32)blk[4u + s] * 2u;
                uint32 eino, nlen;
                if (soff == 0 || soff + 5u > 512u)
                    continue;
                eino = (uint32)be_load(blk, soff, 4);
                nlen = blk[soff + 4u];
                if (soff + 5u + nlen <= 512u && nlen == clen &&
                    memcmp(blk + soff + 5u, comp, clen) == 0) {
                    cur_ino = eino;
                    found = TRUE;
                    break;
                }
            }
        }
        free(dir_buf);
        if (!found)
            return FALSE;
    }

    {
        uint16 mode = 0;
        uint32 fsz = 0;
        int16 nexts = 0;
        EFS_EXTENT exts[12];
        if (!efs_read_inode(u, part_lbn, fs_firstcg, fs_cgfsize, fs_cgisize,
                            cur_ino, &mode, &fsz, &nexts, exts))
            return FALSE;
        if ((mode & 0xF000u) != 0x8000u)
            return FALSE;
        if (!efs_read_inode_data(u, part_lbn, fsz, nexts, exts, buf_out))
            return FALSE;
        *size_out = fsz;
        return TRUE;
    }
}

typedef struct {
    t_uint64 startoff;
    t_uint64 startblk;
    t_uint64 blkcnt;
} XFS_EXTENT;

static t_uint64 xfs_fsb_off(uint32 part_lbn, uint32 blksize, uint32 agblocks,
                            uint8 agblklog, t_uint64 fsb)
{
    t_uint64 ag = fsb >> agblklog;
    t_uint64 agb = fsb & ((1ULL << agblklog) - 1ULL);
    return (t_uint64)part_lbn * 512ULL + (ag * (t_uint64)agblocks + agb) * (t_uint64)blksize;
}

static t_bool xfs_read_inode(UNIT *u, uint32 part_lbn, uint32 blksize, uint32 agblocks,
                             uint16 inodesize, uint8 inopblog, uint8 agblklog,
                             t_uint64 ino, uint8 *di)
{
    t_uint64 ag = ino >> (agblklog + inopblog);
    t_uint64 rel = ino & ((1ULL << (agblklog + inopblog)) - 1ULL);
    t_uint64 agb = rel >> inopblog;
    t_uint64 idx = rel & ((1ULL << inopblog) - 1ULL);
    t_uint64 off = (t_uint64)part_lbn * 512ULL +
                   (ag * (t_uint64)agblocks + agb) * (t_uint64)blksize +
                   idx * (t_uint64)inodesize;
    uint16 magic;
    uint8 ver;

    if (!arcs_read_unit_bytes(u, off, di, inodesize))
        return FALSE;
    magic = (uint16)be_load(di, 0, 2);
    ver = di[4];
    return (magic == 0x494Eu && (ver == 1u || ver == 2u));
}

static void xfs_decode_bmbt_rec(const uint8 *rec, t_uint64 *startoff,
                                t_uint64 *startblk, t_uint64 *blkcnt)
{
    t_uint64 hi = be_load(rec, 0, 8);
    t_uint64 lo = be_load(rec, 8, 8);
    *startoff = (hi >> 9) & ((1ULL << 54) - 1ULL);
    *startblk = ((hi & 0x1FFULL) << 43) | (lo >> 21);
    *blkcnt = lo & ((1ULL << 21) - 1ULL);
}

static t_bool xfs_collect_bmap_blk(UNIT *u, uint32 part_lbn, uint32 blksize,
                                   uint32 agblocks, uint8 agblklog, t_uint64 fsb,
                                   XFS_EXTENT *exts, uint32 max_exts, uint32 *cnt)
{
    uint8 *blk = (uint8 *)malloc(blksize);
    uint16 level, numrecs, i;
    t_bool ok = TRUE;
    if (blk == NULL)
        return FALSE;
    if (!arcs_read_unit_bytes(u, xfs_fsb_off(part_lbn, blksize, agblocks, agblklog, fsb), blk, blksize) ||
        (uint32)be_load(blk, 0, 4) != 0x424D4150u) {
        free(blk);
        return FALSE;
    }
    level = (uint16)be_load(blk, 4, 2);
    numrecs = (uint16)be_load(blk, 6, 2);
    if (level == 0) {
        for (i = 0; i < numrecs && *cnt < max_exts; i++) {
            xfs_decode_bmbt_rec(blk + 24u + (uint32)i * 16u,
                                &exts[*cnt].startoff, &exts[*cnt].startblk, &exts[*cnt].blkcnt);
            (*cnt)++;
        }
    } else {
        uint32 maxr = (blksize - 24u) / 16u;
        uint32 ptr_off = 24u + maxr * 8u;
        for (i = 0; i < numrecs && ok; i++) {
            t_uint64 child = be_load(blk, ptr_off + (uint32)i * 8u, 8);
            ok = xfs_collect_bmap_blk(u, part_lbn, blksize, agblocks, agblklog, child, exts, max_exts, cnt);
        }
    }
    free(blk);
    return ok;
}

static t_bool xfs_collect_extents(UNIT *u, uint32 part_lbn, uint32 blksize,
                                  uint32 agblocks, uint16 inodesize, uint8 agblklog,
                                  const uint8 *di, XFS_EXTENT **exts_out, uint32 *cnt_out)
{
    uint8 fmt = di[5];
    uint32 nexts = (uint32)be_load(di, 76, 4);
    XFS_EXTENT *exts;
    uint32 cnt = 0, i;

    if (fmt == 2u) {
        uint32 max_inline = (inodesize - 100u) / 16u;
        if (nexts > max_inline)
            return FALSE;
        exts = (XFS_EXTENT *)calloc(nexts ? nexts : 1u, sizeof(XFS_EXTENT));
        if (exts == NULL)
            return FALSE;
        for (i = 0; i < nexts; i++)
            xfs_decode_bmbt_rec(di + 100u + i * 16u,
                                &exts[i].startoff, &exts[i].startblk, &exts[i].blkcnt);
        *exts_out = exts;
        *cnt_out = nexts;
        return TRUE;
    }
    if (fmt == 3u) {
        uint16 level = (uint16)be_load(di, 100, 2);
        uint16 numrecs = (uint16)be_load(di, 102, 2);
        uint32 maxrecs = (inodesize - 104u) / 16u;
        uint32 ptr_off = 104u + maxrecs * 8u;
        uint32 cap = (nexts > 0 && nexts < 65536u) ? nexts : 1024u;
        exts = (XFS_EXTENT *)calloc(cap, sizeof(XFS_EXTENT));
        if (exts == NULL)
            return FALSE;
        if (level == 0) {
            for (i = 0; i < numrecs && cnt < cap; i++) {
                xfs_decode_bmbt_rec(di + 104u + i * 16u,
                                    &exts[cnt].startoff, &exts[cnt].startblk, &exts[cnt].blkcnt);
                cnt++;
            }
        } else {
            for (i = 0; i < numrecs; i++) {
                t_uint64 child = be_load(di, ptr_off + i * 8u, 8);
                if (!xfs_collect_bmap_blk(u, part_lbn, blksize, agblocks, agblklog, child, exts, cap, &cnt)) {
                    free(exts);
                    return FALSE;
                }
            }
        }
        *exts_out = exts;
        *cnt_out = cnt;
        return TRUE;
    }
    return FALSE;
}

static t_bool arcs_read_xfs_file(uint32 unit_id, uint32 part_num, const char *path,
                                 uint8 **buf_out, uint32 *size_out)
{
    UNIT *u = rz_dev.units + unit_id;
    uint8 vh[512], sb[512];
    uint32 part_nblks, part_lbn, blksize, agblocks;
    uint16 inodesize;
    uint8 inopblog, agblklog;
    t_uint64 cur_ino;
    uint8 *di;
    const char *p = path;

    if (unit_id >= 7u || !(u->flags & UNIT_ATT) || part_num >= 16u || path == NULL)
        return FALSE;
    if (!arcs_read_unit_bytes(u, 0, vh, 512u) || (uint32)be_load(vh, 0, 4) != 0x0BE5A941u)
        return FALSE;
    part_nblks = (uint32)be_load(vh, 312u + part_num * 12u, 4);
    part_lbn = (uint32)be_load(vh, 312u + part_num * 12u + 4u, 4);
    if (part_nblks == 0)
        return FALSE;

    if (!arcs_read_unit_bytes(u, (t_uint64)part_lbn * 512ULL, sb, 512u) ||
        (uint32)be_load(sb, 0, 4) != 0x58465342u)
        return FALSE;
    blksize = (uint32)be_load(sb, 4, 4);
    cur_ino = be_load(sb, 56, 8);
    agblocks = (uint32)be_load(sb, 84, 4);
    inodesize = (uint16)be_load(sb, 104, 2);
    inopblog = sb[123];
    agblklog = sb[124];
    if (blksize < 512u || blksize > 65536u || inodesize < 256u || inodesize > 2048u || agblocks == 0)
        return FALSE;

    di = (uint8 *)malloc(inodesize);
    if (di == NULL)
        return FALSE;

    while (*p == '/')
        p++;
    while (*p != '\0') {
        char comp[256];
        size_t clen = 0;
        t_bool found = FALSE;
        uint8 fmt;

        while (*p != '\0' && *p != '/') {
            if (clen + 1u < sizeof(comp))
                comp[clen++] = *p;
            p++;
        }
        comp[clen] = '\0';
        while (*p == '/')
            p++;
        if (clen == 0)
            continue;

        if (!xfs_read_inode(u, part_lbn, blksize, agblocks, inodesize, inopblog, agblklog, cur_ino, di) ||
            ((uint16)be_load(di, 2, 2) & 0xF000u) != 0x4000u) {
            free(di);
            return FALSE;
        }
        fmt = di[5];
        if (fmt == 1u) {
            uint8 cnt = di[100];
            uint8 i8 = di[101];
            uint32 pos = 102u + (i8 ? 8u : 4u);
            uint8 i;
            for (i = 0; i < cnt && pos + 3u < inodesize; i++) {
                uint8 nlen = di[pos];
                uint32 ino_pos = pos + 3u + nlen;
                uint32 ino_sz = i8 ? 8u : 4u;
                if (ino_pos + ino_sz > inodesize)
                    break;
                if (nlen == clen && memcmp(di + pos + 3u, comp, clen) == 0) {
                    cur_ino = be_load(di, ino_pos, ino_sz);
                    found = TRUE;
                    break;
                }
                pos = ino_pos + ino_sz;
            }
        } else if (fmt == 2u || fmt == 3u) {
            XFS_EXTENT *exts = NULL;
            uint32 nexts = 0, ei;
            uint8 *blk = (uint8 *)malloc(blksize);
            if (blk != NULL && xfs_collect_extents(u, part_lbn, blksize, agblocks, inodesize, agblklog, di, &exts, &nexts)) {
                for (ei = 0; ei < nexts && !found; ei++) {
                    t_uint64 bi;
                    if (exts[ei].startoff * (t_uint64)blksize >= (32ULL << 30))
                        continue;
                    for (bi = 0; bi < exts[ei].blkcnt && !found; bi++) {
                        t_uint64 off = xfs_fsb_off(part_lbn, blksize, agblocks, agblklog, exts[ei].startblk + bi);
                        uint32 magic, end, pos = 16u;
                        if (!arcs_read_unit_bytes(u, off, blk, blksize))
                            continue;
                        magic = (uint32)be_load(blk, 0, 4);
                        if (magic == 0x58443242u) {
                            uint32 tcnt = (uint32)be_load(blk, blksize - 8u, 4);
                            end = (tcnt * 8u + 8u < blksize) ? (blksize - 8u - tcnt * 8u) : (blksize - 8u);
                        } else if (magic == 0x58443244u) {
                            end = blksize;
                        } else {
                            continue;
                        }
                        while (pos + 10u <= end) {
                            if ((uint16)be_load(blk, pos, 2) == 0xFFFFu) {
                                uint16 flen = (uint16)be_load(blk, pos + 2u, 2);
                                if (flen == 0)
                                    break;
                                pos += flen;
                            } else {
                                t_uint64 eino = be_load(blk, pos, 8);
                                uint8 nlen = blk[pos + 8u];
                                uint32 rlen = (8u + 1u + (uint32)nlen + 2u + 7u) & ~7u;
                                if (pos + 9u + nlen <= end && nlen == clen &&
                                    memcmp(blk + pos + 9u, comp, clen) == 0) {
                                    cur_ino = eino;
                                    found = TRUE;
                                    break;
                                }
                                pos += rlen;
                            }
                        }
                    }
                }
            }
            free(exts);
            free(blk);
        }
        if (!found) {
            free(di);
            return FALSE;
        }
    }

    if (!xfs_read_inode(u, part_lbn, blksize, agblocks, inodesize, inopblog, agblklog, cur_ino, di) ||
        ((uint16)be_load(di, 2, 2) & 0xF000u) != 0x8000u) {
        free(di);
        return FALSE;
    }

    {
        t_uint64 fsz64 = be_load(di, 56, 8);
        uint32 fsz = (uint32)fsz64;
        XFS_EXTENT *exts = NULL;
        uint32 nexts = 0, ei;
        uint8 *fbuf;

        if (fsz64 == 0 || fsz64 > 64ULL * 1024ULL * 1024ULL ||
            !xfs_collect_extents(u, part_lbn, blksize, agblocks, inodesize, agblklog, di, &exts, &nexts)) {
            free(di);
            return FALSE;
        }
        fbuf = (uint8 *)calloc(1u, fsz);
        if (fbuf == NULL) {
            free(exts);
            free(di);
            return FALSE;
        }
        for (ei = 0; ei < nexts; ei++) {
            t_uint64 foff = exts[ei].startoff * (t_uint64)blksize;
            t_uint64 bytes = exts[ei].blkcnt * (t_uint64)blksize;
            t_uint64 doff = xfs_fsb_off(part_lbn, blksize, agblocks, agblklog, exts[ei].startblk);
            if (foff >= fsz)
                continue;
            if (foff + bytes > fsz)
                bytes = (t_uint64)fsz - foff;
            if (!arcs_read_unit_bytes(u, doff, fbuf + foff, (uint32)bytes)) {
                free(fbuf);
                free(exts);
                free(di);
                return FALSE;
            }
        }
        free(exts);
        free(di);
        *buf_out = fbuf;
        *size_out = fsz;
        return TRUE;
    }
}

static t_bool arcs_open_raw_part(uint32 unit_id, uint32 part_num, uint32 *fd_out)
{
    UNIT *u = rz_dev.units + unit_id;
    uint8 vh[512];
    uint32 magic, lbn = 0, nblocks = 0, fd;

    if (unit_id >= 7 || !(u->flags & UNIT_ATT) || part_num >= 16u)
        return FALSE;

    if (arcs_read_unit_bytes(u, 0, vh, 512)) {
        magic = (uint32)be_load(vh, 0, 4);
        if (magic == 0x0BE5A941u) {
            uint32 off = 312u + part_num * 12u;
            nblocks = (uint32)be_load(vh, off + 0u, 4);
            lbn = (uint32)be_load(vh, off + 4u, 4);
        }
    }
    if (nblocks == 0) {
        nblocks = (uint32)(u->capac);
        lbn = 0;
    }
    for (fd = 2; fd < 16u; fd++) {
        if (!arcs_fds[fd].open) {
            arcs_fds[fd].open = TRUE;
            arcs_fds[fd].unit = unit_id;
            arcs_fds[fd].lbn_start = lbn;
            arcs_fds[fd].size = (t_uint64)nblocks * 512ULL;
            arcs_fds[fd].pos = 0;
            *fd_out = fd;
            return TRUE;
        }
    }
    return FALSE;
}

static void arcs_handle_fv_call(uint32 vec_idx)
{
    MIPS_CPU *c = &mips_cpu[0];
    uint32 a0 = (uint32)c->gpr[4];
    uint32 a1 = (uint32)c->gpr[5];
    uint32 a2 = (uint32)c->gpr[6];
    uint32 a3 = (uint32)c->gpr[7];
    uint32 ret = 0;

    arcs_retry_flag = 0;

    if (vec_idx >= 40u) {
        sim_debug(0x01, &ip22_dev, "ARCS PVT[%u](a0=0x%08X, a1=0x%08X, a2=0x%08X, a3=0x%08X)\n",
                  vec_idx - 40u, a0, a1, a2, a3);
        c->gpr[2] = 0;
        return;
    }

    sim_debug(0x01, &ip22_dev, "ARCS FV[%u](a0=0x%08X, a1=0x%08X, a2=0x%08X, a3=0x%08X)\n",
              vec_idx, a0, a1, a2, a3);

    switch (vec_idx) {
    case 3: /* Halt */
    case 4: /* PowerDown */
        c->halted = TRUE;
        break;
    case 5: /* Restart */
    case 6: /* Reboot */
    case 7: /* EnterInteractiveMode */
    {
        uint32 fi;
        for (fi = 2u; fi < 16u; fi++) {
            free(arcs_fds[fi].mem_buf);
            arcs_fds[fi].mem_buf = NULL;
            arcs_fds[fi].open = FALSE;
        }
        int_local0_stat = 0;
        int_local0_mask = 0;
        int_local1_stat = 0;
        int_local1_mask = 0;
        int_map_stat = 0;
        if (scc0_dev.reset) scc0_dev.reset(&scc0_dev);
        if (rz_dev.reset)   rz_dev.reset(&rz_dev);
        if (sq_dev.reset)   sq_dev.reset(&sq_dev);
        memset(c->tlb, 0, sizeof(c->tlb));
        c->cp0[CP0_STATUS] = 0x00400000u; /* BEV=1, IE=0 */
        c->cp0[CP0_CAUSE] = 0;
        c->cp0[CP0_WIRED] = 0;
        c->cp0[CP0_ENTRYHI] = 0;
        c->cp0[CP0_COMPARE] = 0;
        c->gpr[31] = SEXT32(0xBFC00000u); /* jr $ra in arcs_fv_dispatch -> _reset */
        mips_utlb_invalidate(c);
        mips_ifetch_invalidate_all();
        return;
    }
    case 8: /* ReturnFromMain */
        c->halted = TRUE;
        break;
    case 9: /* GetPeer */
        if (a0 == ARCS_COMP_VA + 0x40u && !(ng1_dev.flags & DEV_DIS)) ret = ARCS_COMP_VA + 0x140u; /* CPU -> NG1 */
        else if (a0 == ARCS_COMP_VA + 0x80u) ret = ARCS_COMP_VA + 0xC0u;      /* ICache -> DCache */
        else if (a0 == ARCS_COMP_VA + 0xC0u) ret = ARCS_COMP_VA + 0x100u; /* DCache -> SCache */
        else ret = 0;
        break;
    case 10: /* GetChild */
        if (a0 == 0) ret = ARCS_COMP_VA;
        else if (a0 == ARCS_COMP_VA) ret = ARCS_COMP_VA + 0x40u;        /* System -> CPU */
        else if (a0 == ARCS_COMP_VA + 0x40u) ret = ARCS_COMP_VA + 0x80u;/* CPU -> ICache */
        else if (a0 == ARCS_COMP_VA + 0x140u && !(ng1_dev.flags & DEV_DIS)) ret = ARCS_COMP_VA + 0x180u; /* NG1 -> Monitor */
        else ret = 0;
        break;
    case 11: /* GetParent */
        if (a0 == ARCS_COMP_VA + 0x40u || a0 == ARCS_COMP_VA + 0x140u) ret = ARCS_COMP_VA;
        else if (a0 == ARCS_COMP_VA + 0x180u) ret = ARCS_COMP_VA + 0x140u;
        else if (a0 >= ARCS_COMP_VA + 0x80u && a0 <= ARCS_COMP_VA + 0x100u) ret = ARCS_COMP_VA + 0x40u;
        else ret = 0;
        break;
    case 17: /* GetSystemId */
        ret = ARCS_SYSID_VA;
        break;
    case 18: /* GetMemoryDescriptor */
        if (a0 == 0)
            ret = ARCS_MEMDESC_VA;
        else if (a0 == ARCS_MEMDESC_VA)
            ret = ARCS_MEMDESC_VA + 0x10u;
        else
            ret = 0;
        break;
    case 21: /* GetRelativeTime */
        ret = (sim_os_msec() - imc_rpss_t0) / 1000u;
        break;
    case 23: /* Open(path, mode, &fd) */
    {
        char path[128];
        uint32 fd = 0, pa2 = 0;
        arcs_read_guest_str(a0, path, sizeof(path));
        arcs_va_to_pa(a2, &pa2);
        sim_debug(0x01, &ip22_dev, "ARCS Open('%s', mode=%u)\n", path, a1);
        if (strstr(path, "serial") != NULL || strstr(path, "console") != NULL) {
            ret = 0;
            mips_phys_write_debug(pa2, 4, (a1 == 0) ? 0u : 1u);
        } else {
            const char *fname = NULL;
            uint32 unit_id = 4;
            uint32 part_num = 0;
            const char *cd = strstr(path, "cdrom(");
            const char *dk = strstr(path, "disk(");
            const char *pt = strstr(path, "partition(");
            const char *dksc = strstr(path, "dksc(");
            if (cd != NULL) unit_id = (uint32)atoi(cd + 6);
            else if (dk != NULL) unit_id = (uint32)atoi(dk + 5);
            if (pt != NULL) {
                part_num = (uint32)atoi(pt + 10);
                const char *closep = strchr(pt, ')');
                if (closep != NULL && closep[1] != '\0')
                    fname = (closep[1] == '/') ? closep + 2 : closep + 1;
            } else if (dksc != NULL) {
                uint32 ctlr = 0, id = 0, part = 0;
                if (sscanf(dksc, "dksc(%u,%u,%u)", &ctlr, &id, &part) >= 2) {
                    (void)ctlr;
                    unit_id = id;
                    part_num = part;
                }
                const char *closep = strchr(dksc, ')');
                if (closep != NULL && closep[1] != '\0')
                    fname = (closep[1] == '/') ? closep + 2 : closep + 1;
            }
            if (fname == NULL) {
                const char *slash = strrchr(path, '/');
                if (slash != NULL && slash[1] != '\0')
                    fname = slash + 1;
            }
            if (fname != NULL && fname[0] != '\0') {
                if (arcs_open_vh_file(unit_id, fname, &fd)) {
                    mips_phys_write_debug(pa2, 4, fd);
                    ret = ARCS_ESUCCESS;
                } else {
                    uint8 *ebuf = NULL;
                    uint32 esz = 0;
                    if (arcs_read_efs_file(unit_id, part_num, fname, &ebuf, &esz) ||
                        arcs_read_xfs_file(unit_id, part_num, fname, &ebuf, &esz)) {
                        uint32 fdi;
                        ret = ARCS_ENOENT;
                        for (fdi = 2u; fdi < 16u; fdi++) {
                            if (!arcs_fds[fdi].open) {
                                arcs_fds[fdi].open = TRUE;
                                arcs_fds[fdi].unit = unit_id;
                                arcs_fds[fdi].lbn_start = 0;
                                arcs_fds[fdi].size = esz;
                                arcs_fds[fdi].pos = 0;
                                arcs_fds[fdi].mem_buf = ebuf;
                                mips_phys_write_debug(pa2, 4, fdi);
                                fd = fdi;
                                ret = ARCS_ESUCCESS;
                                break;
                            }
                        }
                        if (ret != ARCS_ESUCCESS)
                            free(ebuf);
                    } else {
                        ret = ARCS_ENOENT;
                    }
                }
            } else {
                if (arcs_open_raw_part(unit_id, part_num, &fd)) {
                    mips_phys_write_debug(pa2, 4, fd);
                    ret = ARCS_ESUCCESS;
                } else {
                    ret = ARCS_ENOENT;
                }
            }
        }
        sim_debug(0x01, &ip22_dev, "ARCS Open -> ret=%u fd=%u\n", ret, fd);
        break;
    }
    case 24: /* Close */
        if (a0 >= 2 && a0 < 16) {
            free(arcs_fds[a0].mem_buf);
            arcs_fds[a0].mem_buf = NULL;
            arcs_fds[a0].open = FALSE;
        }
        ret = ARCS_ESUCCESS;
        break;
    case 25: /* Read */
    {
        uint32 i;
        if (a0 == 0) {
            uint32 pa1 = 0, pa3 = 0;
            if ((mips_scc_read(0, 9u) & 0x01u) == 0u) {
                arcs_retry_flag = 1u;
                return;
            }
            arcs_va_to_pa(a1, &pa1);
            arcs_va_to_pa(a3, &pa3);
            if (a2 > 0) {
                uint8 ch = (uint8)mips_scc_read(0, 13u);
                mips_phys_write_debug(pa1, 1, ch);
                mips_phys_write_debug(pa3, 4, 1u);
            } else {
                mips_phys_write_debug(pa3, 4, 0u);
            }
            ret = 0;
        } else if (a0 < 16 && arcs_fds[a0].open) {
            ARCS_FD *f = &arcs_fds[a0];
            UNIT *u = rz_dev.units + f->unit;
            t_uint64 rem = (f->pos < f->size) ? (f->size - f->pos) : 0;
            uint32 cnt = ((t_uint64)a2 < rem) ? a2 : (uint32)rem;
            uint32 pa1 = 0, pa3 = 0;
            arcs_va_to_pa(a1, &pa1);
            arcs_va_to_pa(a3, &pa3);
            if (cnt > 0) {
                if (f->mem_buf != NULL) {
                    for (i = 0; i < cnt; i++) {
                        uint32 p = 0;
                        arcs_va_to_pa(a1 + i, &p);
                        mips_phys_write_debug(p, 1, f->mem_buf[f->pos + i]);
                    }
                    mips_ifetch_invalidate_phys(pa1, cnt);
                    f->pos += cnt;
                } else {
                    uint8 *tmp = (uint8 *)malloc(cnt);
                    if (tmp != NULL) {
                        if (arcs_read_unit_bytes(u, (t_uint64)f->lbn_start * 512ULL + (t_uint64)f->pos, tmp, cnt)) {
                            for (i = 0; i < cnt; i++) {
                                uint32 p = 0;
                                arcs_va_to_pa(a1 + i, &p);
                                mips_phys_write_debug(p, 1, tmp[i]);
                            }
                            mips_ifetch_invalidate_phys(pa1, cnt);
                            f->pos += cnt;
                        } else {
                            cnt = 0;
                        }
                        free(tmp);
                    } else {
                        cnt = 0;
                    }
                }
            }
            mips_phys_write_debug(pa3, 4, cnt);
            ret = ARCS_ESUCCESS;
        } else {
            ret = ARCS_EBADF;
        }
        break;
    }
    case 26: /* GetReadStatus */
        ret = (a0 == 0) ? ((mips_scc_read(0, 9u) & 0x01u) ? ARCS_ESUCCESS : ARCS_EAGAIN) : ARCS_ESUCCESS;
        break;
    case 27: /* Write */
    {
        uint32 i;
        if (a0 == 1 || a0 == 2) {
            uint32 pa3 = 0;
            for (i = 0; i < a2; i++) {
                t_uint64 v = 0;
                uint32 pa1 = 0;
                arcs_va_to_pa(a1 + i, &pa1);
                mips_phys_read_debug(pa1, 1, &v);
                sim_putchar((int)(v & 0xFFu));
            }
            arcs_va_to_pa(a3, &pa3);
            mips_phys_write_debug(pa3, 4, a2);
            ret = 0;
        } else {
            ret = ARCS_EBADF;
        }
        break;
    }
    case 28: /* Seek(fd, &large_int_offset, mode) */
        if (a0 >= 2 && a0 < 16 && arcs_fds[a0].open) {
            t_uint64 hi = 0, lo = 0, off64;
            uint32 pa1 = 0;
            arcs_va_to_pa(a1, &pa1);
            mips_phys_read_debug(pa1 + 0u, 4, &hi);
            mips_phys_read_debug(pa1 + 4u, 4, &lo);
            off64 = (hi << 32) | (lo & 0xFFFFFFFFULL);
            sim_debug(0x01, &ip22_dev, "ARCS Seek(fd=%u, off=0x%llX, mode=%u)\n",
                      a0, (unsigned long long)off64, a2);
            if (a2 == 0)
                arcs_fds[a0].pos = off64;
            else if (a2 == 1)
                arcs_fds[a0].pos += off64;
            else if (a2 == 2)
                arcs_fds[a0].pos = arcs_fds[a0].size + off64;
            ret = 0;
        } else {
            ret = ARCS_EBADF;
        }
        break;
    case 30: /* GetEnvironmentVariable */
    {
        char key[64];
        uint32 i;
        arcs_read_guest_str(a0, key, sizeof(key));
        ret = 0;
        for (i = 0; i < arcs_env_count; i++) {
            if (strcmp(arcs_env[i].name, key) == 0) {
                uint32 s_va = ARCS_SCRATCH_VA + (i & 15u) * 64u;
                size_t len = strlen(arcs_env[i].val) + 1u;
                if (len > 63u) len = 63u;
                memcpy(ip22_ram + (s_va - 0x88000000u), arcs_env[i].val, len);
                ip22_ram[(s_va - 0x88000000u) + len] = '\0';
                ret = s_va;
                break;
            }
        }
        break;
    }
    case 31: /* SetEnvironmentVariable */
    {
        char key[64], val[128];
        arcs_read_guest_str(a0, key, sizeof(key));
        arcs_read_guest_str(a1, val, sizeof(val));
        arcs_setenv_c(key, val);
        ret = 0;
        break;
    }
    case 32: /* GetFileInformation(fd, &info) */
        if (a0 >= 2 && a0 < 16 && arcs_fds[a0].open) {
            uint32 pa = 0;
            arcs_va_to_pa(a1, &pa);
            mips_phys_write_debug(pa + 0u, 4, 0u);
            mips_phys_write_debug(pa + 4u, 4, 0u);
            mips_phys_write_debug(pa + 8u, 4, (uint32)(arcs_fds[a0].size >> 32));
            mips_phys_write_debug(pa + 12u, 4, (uint32)(arcs_fds[a0].size & 0xFFFFFFFFULL));
            mips_phys_write_debug(pa + 16u, 4, (uint32)(arcs_fds[a0].pos >> 32));
            mips_phys_write_debug(pa + 20u, 4, (uint32)(arcs_fds[a0].pos & 0xFFFFFFFFULL));
            ret = 0;
        } else {
            ret = ARCS_EBADF;
        }
        break;
    case 34: /* FlushAllCaches */
        mips_ifetch_invalidate_all();
        ret = 0;
        break;
    default:
        ret = 0;
        break;
    }
    c->gpr[2] = SEXT32(ret);
}

static void arcs_puts(const char *s)
{
    while (*s) {
        if (*s == '\n')
            sim_putchar('\r');
        sim_putchar(*s++);
    }
}

static t_bool arcs_boot_buf(uint32 unit_id, uint32 part_num, const char *fname,
                             const uint8 *buf, uint32 sz, int argc, char *argv[])
{
    uint32 entry = 0;

    /* ELF32 Big-Endian */
    if (sz >= 52 && buf[0] == 0x7Fu && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F' && buf[4] == 1 && buf[5] == 2) {
        uint32 e_phoff = (uint32)be_load(buf, 28, 4);
        uint16 e_phentsize = (uint16)be_load(buf, 42, 2);
        uint16 e_phnum = (uint16)be_load(buf, 44, 2);
        uint16 i;
        entry = (uint32)be_load(buf, 24, 4);
        for (i = 0; i < e_phnum; i++) {
            uint32 off = e_phoff + (uint32)i * e_phentsize;
            uint32 p_type = (uint32)be_load(buf, off + 0, 4);
            uint32 p_offset = (uint32)be_load(buf, off + 4, 4);
            uint32 p_vaddr = (uint32)be_load(buf, off + 8, 4);
            uint32 p_filesz = (uint32)be_load(buf, off + 16, 4);
            uint32 p_memsz = (uint32)be_load(buf, off + 20, 4);
            uint32 pa, j;
            if (p_type != 1 || p_memsz == 0)
                continue;
            pa = p_vaddr & 0x1FFFFFFFu;
            for (j = 0; j < p_filesz && p_offset + j < sz; j++)
                mips_phys_write_debug(pa + j, 1, buf[p_offset + j]);
            for (; j < p_memsz; j++)
                mips_phys_write_debug(pa + j, 1, 0);
            mips_ifetch_invalidate_phys(pa, p_memsz);
        }
    } else if (sz >= 76 && (be_load(buf, 0, 2) == 0x0160u || be_load(buf, 0, 2) == 0x0163u)) {
        uint16 nscns = (uint16)be_load(buf, 2, 2);
        uint32 f_symptr = (uint32)be_load(buf, 8, 4);
        uint16 opthdr = (uint16)be_load(buf, 16, 2);
        uint32 text_start = (uint32)be_load(buf, 40, 4);
        uint16 i;
        t_bool has_relocs = FALSE;
        t_bool need_kuseg_tlb = FALSE;
        uint32 delta = 0;

        for (i = 0; i < nscns; i++) {
            uint32 off = 20u + opthdr + (uint32)i * 40u;
            if ((uint16)be_load(buf, off + 32u, 2) > 0) {
                has_relocs = TRUE;
                break;
            }
        }
        if (has_relocs && text_start < 0x80000000u)
            delta = 0x88800000u - text_start;

        entry = (uint32)be_load(buf, 36, 4) + delta;
        for (i = 0; i < nscns; i++) {
            uint32 off = 20u + opthdr + (uint32)i * 40u;
            uint32 s_vaddr = (uint32)be_load(buf, off + 12, 4);
            uint32 s_size = (uint32)be_load(buf, off + 16, 4);
            uint32 s_scnptr = (uint32)be_load(buf, off + 20, 4);
            uint32 pa;
            uint32 j;
            if (s_size == 0)
                continue;
            if (has_relocs && text_start < 0x80000000u) {
                pa = (s_vaddr + delta) & 0x1FFFFFFFu;
            } else if (s_vaddr < 0x80000000u) {
                need_kuseg_tlb = TRUE;
                pa = (uint32)IP22_RAM_BASE + 0x00800000u + (s_vaddr & 0x00FFFFFFu);
            } else {
                pa = s_vaddr & 0x1FFFFFFFu;
            }
            for (j = 0; j < s_size; j++)
                mips_phys_write_debug(pa + j, 1, (s_scnptr != 0 && s_scnptr + j < sz) ? buf[s_scnptr + j] : 0);
            mips_ifetch_invalidate_phys(pa, s_size);
        }

        if (has_relocs && f_symptr + 96u <= sz && be_load(buf, f_symptr, 2) == 0x7009u) {
            uint32 iextMax = (uint32)be_load(buf, f_symptr + 88u, 4);
            uint32 cbExtOffset = (uint32)be_load(buf, f_symptr + 92u, 4);
            for (i = 0; i < nscns; i++) {
                uint32 off = 20u + opthdr + (uint32)i * 40u;
                uint32 srelptr = (uint32)be_load(buf, off + 24u, 4);
                uint16 snreloc = (uint16)be_load(buf, off + 32u, 2);
                struct { uint32 pa; uint32 s_val; } hi_pend[32];
                uint32 hi_cnt = 0;
                uint16 r;
                if (snreloc == 0 || srelptr == 0)
                    continue;
                for (r = 0; r < snreloc; r++) {
                    uint32 roff = srelptr + (uint32)r * 8u;
                    uint32 rvaddr, rinfo, r_symndx, r_type, r_extern, pa, S;
                    t_uint64 w64 = 0;
                    uint32 w;
                    if (roff + 8u > sz)
                        break;
                    rvaddr = (uint32)be_load(buf, roff, 4);
                    rinfo = (uint32)be_load(buf, roff + 4u, 4);
                    r_symndx = (rinfo >> 8) & 0x00FFFFFFu;
                    r_type = (rinfo >> 1) & 0x0Fu;
                    r_extern = rinfo & 1u;
                    pa = (rvaddr + delta) & 0x1FFFFFFFu;
                    if (r_extern) {
                        uint32 sym_val = 0;
                        if (r_symndx < iextMax && cbExtOffset + r_symndx * 16u + 16u <= sz)
                            sym_val = (uint32)be_load(buf, cbExtOffset + r_symndx * 16u + 8u, 4);
                        S = sym_val + delta;
                    } else {
                        S = delta;
                    }
                    mips_phys_read_debug(pa, 4, &w64);
                    w = (uint32)w64;
                    switch (r_type) {
                    case 2: /* R_MIPS_32 */
                        mips_phys_write_debug(pa, 4, w + S);
                        break;
                    case 3: /* R_MIPS_26 */
                    {
                        uint32 target = r_extern ? (((w & 0x03FFFFFFu) << 2) + S)
                                                 : (((rvaddr & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2)) + delta);
                        mips_phys_write_debug(pa, 4, (w & 0xFC000000u) | ((target >> 2) & 0x03FFFFFFu));
                        break;
                    }
                    case 4: /* R_MIPS_HI16 */
                        if (hi_cnt < 32u) {
                            hi_pend[hi_cnt].pa = pa;
                            hi_pend[hi_cnt].s_val = S;
                            hi_cnt++;
                        }
                        break;
                    case 5: /* R_MIPS_LO16 */
                    {
                        int32 a_lo = (int32)(int16)(w & 0xFFFFu);
                        uint32 k;
                        for (k = 0; k < hi_cnt; k++) {
                            t_uint64 hw64 = 0;
                            uint32 hw, full, new_hi;
                            mips_phys_read_debug(hi_pend[k].pa, 4, &hw64);
                            hw = (uint32)hw64;
                            full = ((hw & 0xFFFFu) << 16) + (uint32)a_lo + hi_pend[k].s_val;
                            new_hi = ((full + 0x8000u) >> 16) & 0xFFFFu;
                            mips_phys_write_debug(hi_pend[k].pa, 4, (hw & 0xFFFF0000u) | new_hi);
                        }
                        hi_cnt = 0;
                        mips_phys_write_debug(pa, 4, (w & 0xFFFF0000u) | (((uint32)a_lo + S) & 0xFFFFu));
                        break;
                    }
                    default:
                        break;
                    }
                }
            }
            mips_ifetch_invalidate_all();
        }
        if (need_kuseg_tlb) {
            /* Map VA 0x10000000..0x10FFFFFF (16 MB) -> PA 0x08800000..0x097FFFFF via 4 MB wired R4400 TLB entries 0-1 */
            MIPS_CPU *c = &mips_cpu[0];
            c->tlb[0].pagemask = 0x007FE000u; /* 4 MB per even/odd page */
            c->tlb[0].entryhi = 0x10000000ULL;
            c->tlb[0].entrylo0 = (((0x08800000ULL >> 12) << 6) | (3u << 3) | (1u << 2) | (1u << 1) | 1u);
            c->tlb[0].entrylo1 = (((0x08C00000ULL >> 12) << 6) | (3u << 3) | (1u << 2) | (1u << 1) | 1u);
            c->tlb[0].global = 1;
            c->tlb[1].pagemask = 0x007FE000u;
            c->tlb[1].entryhi = 0x10800000ULL;
            c->tlb[1].entrylo0 = (((0x09000000ULL >> 12) << 6) | (3u << 3) | (1u << 2) | (1u << 1) | 1u);
            c->tlb[1].entrylo1 = (((0x09400000ULL >> 12) << 6) | (3u << 3) | (1u << 2) | (1u << 1) | 1u);
            c->tlb[1].global = 1;
            c->tlb[2].pagemask = 0x007FE000u;
            c->tlb[2].entryhi = 0x00000000ULL;
            c->tlb[2].entrylo0 = (((0x08000000ULL >> 12) << 6) | (3u << 3) | (1u << 2) | (1u << 1) | 1u);
            c->tlb[2].entrylo1 = (((0x08400000ULL >> 12) << 6) | (3u << 3) | (1u << 2) | (1u << 1) | 1u);
            c->tlb[2].global = 1;
            c->cp0[CP0_WIRED] = 3;
            mips_utlb_invalidate(c);
        }
    } else {
        return FALSE;
    }

    {
        MIPS_CPU *c = &mips_cpu[0];
        uint32 argv_va = ARCS_ARGV_VA;
        uint32 envp_va = ARCS_ARGV_VA + 0x80u;
        uint32 str_va  = ARCS_ARGV_VA + 0x180u;
        uint32 str_end = ARCS_ARGV_VA + 0x800u;
        char part[64], default_arg0[96];
        int i, out_argc = 0;
        uint32 ei;

        const char *dev_type = (unit_id == 4u || unit_id == 6u) ? "cdrom" : "disk";
        snprintf(part, sizeof(part), "scsi(0)%s(%u)rdisk(0)partition(%u)", dev_type, unit_id, part_num);
        snprintf(default_arg0, sizeof(default_arg0), "scsi(0)%s(%u)rdisk(0)partition(%u)%s", dev_type, unit_id, part_num, fname);
        arcs_setenv_c("OSLoadPartition", part);
        arcs_setenv_c("OSLoadFilename", (strcmp(fname, "sashARCS") == 0) ? "/unix" : fname);
        if (strcmp(fname, "sashARCS") != 0)
            arcs_setenv_c("Kernname", fname);

        if (argc <= 0 || argv == NULL) {
            size_t len = strlen(default_arg0) + 1u;
            memcpy(ip22_ram + (str_va - 0x88000000u), default_arg0, len);
            ram_be_store32((argv_va - 0x88000000u), str_va);
            str_va += (uint32)len;
            out_argc = 1;
        } else {
            for (i = 1; i < argc; i++) {
                const char *eq = strchr(argv[i], '=');
                if (eq != NULL && eq != argv[i]) {
                    char k[32];
                    size_t kl = (size_t)(eq - argv[i]);
                    if (kl >= sizeof(k)) kl = sizeof(k) - 1u;
                    memcpy(k, argv[i], kl);
                    k[kl] = '\0';
                    arcs_setenv_c(k, eq + 1);
                }
            }
            for (i = 0; i < argc && i < 30; i++) {
                size_t len = strlen(argv[i]) + 1u;
                if (str_va + len >= str_end)
                    break;
                memcpy(ip22_ram + (str_va - 0x88000000u), argv[i], len);
                ram_be_store32((argv_va - 0x88000000u) + (uint32)out_argc * 4u, str_va);
                str_va += (uint32)len;
                out_argc++;
            }
        }
        ram_be_store32((argv_va - 0x88000000u) + (uint32)out_argc * 4u, 0u);

        {
            uint32 out_envc = 0;
            for (ei = 0; ei < arcs_env_count && out_envc < 30u; ei++) {
                char kv[164];
                size_t len;
                snprintf(kv, sizeof(kv), "%s=%s", arcs_env[ei].name, arcs_env[ei].val);
                len = strlen(kv) + 1u;
                if (str_va + len >= str_end)
                    break;
                memcpy(ip22_ram + (str_va - 0x88000000u), kv, len);
                ram_be_store32((envp_va - 0x88000000u) + out_envc * 4u, str_va);
                str_va += (uint32)len;
                out_envc++;
            }
            ram_be_store32((envp_va - 0x88000000u) + out_envc * 4u, 0u);
        }

        c->gpr[4] = out_argc;
        c->gpr[5] = SEXT32(argv_va);
        c->gpr[6] = SEXT32(envp_va);
        c->gpr[29] = SEXT32(0x88000000u + (uint32)ip22_ram_size - 0x4000u);
        io_seen_cnt = 0;
        arcs_boot_entry = entry;
    }
    return TRUE;
}

static t_bool arcs_boot_vh(uint32 unit_id, const char *fname, const char *arg1)
{
    uint32 fd = 0;
    UNIT *u;
    uint8 *buf;
    uint32 sz;
    t_bool ok;
    (void)arg1;

    if (!arcs_open_vh_file(unit_id, fname, &fd))
        return FALSE;

    u = rz_dev.units + arcs_fds[fd].unit;
    sz = (uint32)arcs_fds[fd].size;
    buf = (uint8 *)malloc(sz);
    if (buf == NULL) {
        arcs_fds[fd].open = FALSE;
        return FALSE;
    }
    if (!arcs_read_unit_bytes(u, (t_uint64)arcs_fds[fd].lbn_start * 512ULL, buf, sz)) {
        free(buf);
        arcs_fds[fd].open = FALSE;
        return FALSE;
    }
    arcs_fds[fd].open = FALSE;
    ok = arcs_boot_buf(unit_id, 8u, fname, buf, sz, 0, NULL);
    free(buf);
    return ok;
}

static void arcs_exec_cmd(uint32 line_va)
{
    char line[128];
    arcs_boot_entry = 0;
    arcs_read_guest_str(line_va, line, sizeof(line));
    if (line[0] == '\0')
        return;

    if (strcmp(line, "hinv") == 0) {
        const IP22_MODEL *m = &ip22_models[ip22_model_idx];
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "System: %s\nMemory size: %u Mbytes\n",
                 m->desc, (uint32)(ip22_ram_size >> 20));
        arcs_puts(msg);
    } else if (strcmp(line, "printenv") == 0) {
        uint32 i;
        for (i = 0; i < arcs_env_count; i++) {
            char msg[192];
            snprintf(msg, sizeof(msg), "%s=%s\n", arcs_env[i].name, arcs_env[i].val);
            arcs_puts(msg);
        }
    } else if (strncmp(line, "setenv ", 7) == 0) {
        char *sp = strchr(line + 7, ' ');
        if (sp != NULL) {
            *sp = '\0';
            arcs_setenv_c(line + 7, sp + 1);
        }
    } else if (strcmp(line, "halt") == 0) {
        mips_cpu[0].halted = TRUE;
    } else if (strncmp(line, "boot", 4) == 0) {
        const char *arg = line + 4;
        while (*arg == ' ') arg++;
        if (*arg == '\0') {
            uint8 *ebuf = NULL;
            uint32 esz = 0;
            if (arcs_read_xfs_file(1u, 0u, "/unix", &ebuf, &esz)) {
                char a0[] = "dksc(0,1,0)/unix";
                char a1[] = "root=dks0d1s0";
                char *av[2] = { a0, a1 };
                arcs_boot_buf(1u, 0u, "/unix", ebuf, esz, 2, av);
                free(ebuf);
            } else if (!arcs_boot_vh(4, "ip2xboot", NULL) &&
                !arcs_boot_vh(1, "ip2xboot", NULL) &&
                !arcs_boot_vh(4, "sashARCS", NULL)) {
                arcs_puts("Unable to boot: no ip2xboot or sashARCS found in volume header\n");
            }
        } else {
            char arg_copy[128];
            char *toks[16];
            int ntok = 0;
            char *p = arg_copy;
            const char *path_tok;
            const char *fname = NULL;
            uint32 unit_id = 4u, part_num = 8u;
            const char *cd, *dk, *pt, *dksc;
            t_bool booted = FALSE;

            strncpy(arg_copy, arg, sizeof(arg_copy) - 1u);
            arg_copy[sizeof(arg_copy) - 1u] = '\0';
            while (*p != '\0' && ntok < 16) {
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '\0') break;
                toks[ntok++] = p;
                while (*p != '\0' && *p != ' ' && *p != '\t') p++;
                if (*p != '\0') *p++ = '\0';
            }
            if (ntok > 0 && strcmp(toks[0], "-f") == 0 && ntok > 1) {
                memmove(&toks[0], &toks[1], (size_t)(ntok - 1) * sizeof(char *));
                ntok--;
            }
            path_tok = (ntok > 0) ? toks[0] : arg;
            cd = strstr(path_tok, "cdrom(");
            dk = strstr(path_tok, "disk(");
            pt = strstr(path_tok, "partition(");
            dksc = strstr(path_tok, "dksc(");
            if (cd != NULL) unit_id = (uint32)atoi(cd + 6);
            else if (dk != NULL) unit_id = (uint32)atoi(dk + 5);
            if (pt != NULL) {
                const char *closep = strchr(pt, ')');
                part_num = (uint32)atoi(pt + 10);
                if (closep != NULL && closep[1] != '\0')
                    fname = closep + 1;
            } else if (dksc != NULL) {
                uint32 ctlr = 0, id = 0, part = 0;
                const char *closep = strchr(dksc, ')');
                if (sscanf(dksc, "dksc(%u,%u,%u)", &ctlr, &id, &part) >= 2) {
                    (void)ctlr;
                    unit_id = id;
                    part_num = part;
                }
                if (closep != NULL && closep[1] != '\0')
                    fname = closep + 1;
            } else {
                fname = path_tok;
            }
            if (fname != NULL && fname[0] != '\0') {
                uint8 *ebuf = NULL;
                uint32 esz = 0;
                const char *vh_name = (fname[0] == '/') ? fname + 1 : fname;
                if (part_num == 8u && arcs_boot_vh(unit_id, vh_name, NULL)) {
                    booted = TRUE;
                } else if (arcs_read_efs_file(unit_id, part_num, fname, &ebuf, &esz) ||
                           arcs_read_xfs_file(unit_id, part_num, fname, &ebuf, &esz)) {
                    booted = arcs_boot_buf(unit_id, part_num, fname, ebuf, esz, ntok, toks);
                    free(ebuf);
                }
            }
            if (!booted)
                arcs_puts("Boot failed\n");
        }
    } else {
        arcs_puts("Commands: boot [path], hinv, printenv, setenv <k> <v>, halt\n");
    }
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

static t_bool ip22_phys_rw(t_uint64 pa, uint32 width, t_uint64 *val, t_bool is_write)
{
    const IP22_MODEL *m = &ip22_models[ip22_model_idx];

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

    /* Main RAM at 0x08000000 */
    if (pa >= IP22_RAM_BASE && pa + width <= IP22_RAM_BASE + ip22_ram_size) {
        uint32 off = (uint32)(pa - IP22_RAM_BASE);
        if (is_write) {
            be_store(ip22_ram, off, width, *val);
            mips_ifetch_invalidate_phys(pa, width);
        } else {
            *val = be_load(ip22_ram, off, width);
        }
        return TRUE;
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

    /* Boot PROM: 0x1FC00000..0x1FC7FFFF */
    if (pa >= IP22_PHYS_ROM_BASE && pa + width <= IP22_PHYS_ROM_END) {
        uint32 off = (uint32)(pa - IP22_PHYS_ROM_BASE);
        if (is_write)
            be_store(ip22_rom, off, width, *val);
        else
            *val = be_load(ip22_rom, off, width);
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
                uint32 mb = (uint32)(ip22_ram_size >> 20);
                uint32 bank2 = 0u, bank3 = 0u;
                if (mb > 256u) {
                    uint32 mb2 = (mb - 256u > 128u) ? 128u : (mb - 256u);
                    uint32 sz2 = (mb2 >= 4u) ? ((mb2 / 4u) - 1u) : 0u;
                    bank2 = 0x2000u | ((sz2 & 0x1Fu) << 8) | 0x60u;
                }
                if (mb > 384u) {
                    uint32 mb3 = (mb - 384u > 128u) ? 128u : (mb - 384u);
                    uint32 sz3 = (mb3 >= 4u) ? ((mb3 / 4u) - 1u) : 0u;
                    bank3 = 0x2000u | ((sz3 & 0x1Fu) << 8) | 0x80u;
                }
                v = (bank3 << 16) | bank2;
                break;
            }
            case IMC_RPSS:
                v = (sim_os_msec() - imc_rpss_t0) * 10000u;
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

    /* Clean-room ARCS Doorbell */
    if (pa >= IP22_PHYS_ARCS_DOORBELL && pa < IP22_PHYS_ARCS_DOORBELL + 0x10u) {
        if (is_write) {
            uint32 off = (uint32)(pa - IP22_PHYS_ARCS_DOORBELL);
            if (off == 0x00u)
                arcs_init_state();
            else if (off == 0x04u)
                arcs_handle_fv_call((uint32)*val);
            else if (off == 0x08u)
                arcs_exec_cmd((uint32)*val);
        } else {
            uint32 off = (uint32)(pa - IP22_PHYS_ARCS_DOORBELL);
            if (off == 0x08u) {
                *val = arcs_boot_entry;
                arcs_boot_entry = 0;
            } else if (off == 0x0Cu) {
                *val = arcs_retry_flag;
            } else {
                *val = 0;
            }
        }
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
                if (arm)
                    pit_armed[ch] = (pit_count[ch] != 0 || pit_mode[ch] == 2u || pit_mode[ch] == 3u) ? 1u : 0u;
                break;
            }
            case INT2_TIMER_CONTROL:
            {
                uint32 ch = (v >> 6) & 3u;
                uint32 rw = (v >> 4) & 3u;
                if (ch < 3u) {
                    if (rw == 0u) {
                        pit_latch[ch] = pit_count[ch];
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
                uint16 cur = pit_latched[ch] ? pit_latch[ch] : pit_count[ch];
                if (!pit_msb[ch]) v = (uint8)(cur & 0xFFu);
                else {
                    v = (uint8)(cur >> 8);
                    pit_latched[ch] = 0;
                }
                pit_msb[ch] ^= 1u;
                if (pit_count[ch] > 0) pit_count[ch]--;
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

    if (pa >= 0x1F000000ULL)
        ip22_io_log_once(pa, is_write, "UNHANDLED", width, (uint32)*val);
    if (!is_write)
        *val = 0;
    return TRUE;
}

t_bool mips_phys_read(t_uint64 pa, uint32 width, t_uint64 *val)
{
    return ip22_phys_rw(pa, width, val, FALSE);
}

t_bool mips_phys_write(t_uint64 pa, uint32 width, t_uint64 val)
{
    return ip22_phys_rw(pa, width, &val, TRUE);
}

void mips_phys_read_debug(t_uint64 pa, uint32 width, t_uint64 *val)
{
    ip22_phys_rw(pa, width, val, FALSE);
}

void mips_phys_write_debug(t_uint64 pa, uint32 width, t_uint64 val)
{
    ip22_phys_rw(pa, width, &val, TRUE);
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
    imc_rpss_t0 = sim_os_msec();
    memset(pit_count, 0, sizeof(pit_count));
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
