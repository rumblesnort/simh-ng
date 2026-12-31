/* ultra5_io.c: Sun Ultra 5 chipset, Sabre PBM/IOMMU, EBus2, M48T59, SAB82532, CMD646 IDE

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
     [US2I]     UltraSPARC-IIi User's Manual (Sun Microsystems, Part No. 805-0087-01)
     [SIMBA]    SME2411BGA-66 Advanced PCI Bridge (APB) User's Manual (Part No. 805-1251-01)
     [PCIO]     STP2003QFP PCI Input Output Controller (PCIO) User's Manual (Part No. 802-7837-01)
     [CMD646]   CMD Technology PCI0646 Dual Channel PCI IDE Data Sheet
     [SAB82532] Siemens SAB 82532 ESCC2 User's Manual
     [NS16550]  National Semiconductor PC16550D Data Sheet
     [M48T59]   STMicroelectronics M48T59 Timekeeper SRAM Data Sheet
*/

#include "ultra5_defs.h"
#include "sparc_hostfs.h"
#include "sparc_jit.h"
#include "simh_blkio.h"
#include "simh_zblk.h"
#include "simh_proto_ide.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <unistd.h>
#elif defined(_WIN32)
#include <io.h>
#include <windows.h>
#define fseeko _fseeki64
#define ftello _ftelli64
#endif
#if SPARC_HAS_PTHREAD
#include <pthread.h>
#endif

/* ==================== Cached Trace Flags ==================== */
static int u5_tr_init = 0;

t_bool ultra5_periph_sleep_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SIMH_PERIPH_SLEEP");
        cached = (env && env[0] == '0' && env[1] == '\0') ? 0 : 1;
    }
    return cached ? TRUE : FALSE;
}

t_bool ultra5_sleep_trace_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SIMH_SLEEP_TRACE");
        cached = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    return cached ? TRUE : FALSE;
}
static int u5_tr_zs = 0;    /* 0=off, 1=on, 2=mode "2" */
static int u5_tr_esp = 0;
static int u5_tr_ide = 0;
static int u5_tr_se = 0;    /* 0=off, 1/2/3=mode digit */
static int u5_tr_sysio = 0;
static int u5_tr_le = 0;

static void ultra5_init_trace_flags(void)
{
    const char *e;
    e = getenv("SPARC_ZS_TRACE");
    u5_tr_zs = (e && e[0] && e[0] != '0') ? (e[0] == '2' && e[1] == '\0' ? 2 : 1) : 0;
    e = getenv("SPARC_ESP_TRACE");
    u5_tr_esp = (e && e[0] && e[0] != '0') ? 1 : 0;
    e = getenv("SPARC_IDE_TRACE");
    u5_tr_ide = (e && e[0] && e[0] != '0') ? 1 : 0;
    e = getenv("SPARC_SE_TRACE");
    u5_tr_se = (e && e[0] && e[0] != '0') ? (int)(e[0] - '0') : 0;
    if (u5_tr_se < 0 || u5_tr_se > 9)
        u5_tr_se = 1;
    e = getenv("SPARC_SYSIO_TRACE");
    u5_tr_sysio = (e && e[0] && e[0] != '0') ? 1 : 0;
    e = getenv("SPARC_LE_TRACE");
    u5_tr_le = (e && e[0] && e[0] != '0') ? 1 : 0;
    u5_tr_init = 1;
}

/* ==================== Boot PROM ==================== */
static uint8 prom_buf[U5_PROM_SIZE];

static t_stat rom_reset(DEVICE *dptr);
static t_stat rom_attach(UNIT *uptr, CONST char *cptr);

static const char *rom_description(DEVICE *dptr)
{
    (void)dptr;
    return "OBP-compatible Clean-Room Flash PROM (512 KB, PA 0x1FFF0000000, " SPARC_MACH_BOARD_PN ", " SPARC_MACH_SERIAL ")";
}

static MTAB rom_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, "OBP-compatible Clean-Room Flash PROM (512 KB, PA 0x1FFF0000000, " SPARC_MACH_BOARD_PN ", " SPARC_MACH_SERIAL ")", NULL, NULL, NULL, NULL, "Display PROM configuration" },
    { 0 }
};

UNIT rom_unit = { UDATA(NULL, UNIT_ATTABLE | UNIT_ROABLE, U5_PROM_SIZE) };
DEVICE rom_dev = {
    "ROM", &rom_unit, NULL, rom_mod,
    1, 16, 20, 4, 16, 32,
    NULL, NULL, &rom_reset,
    NULL, &rom_attach, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rom_description
};

static t_stat rom_load_file(const char *path)
{
    FILE *fp = fopen(path, "rb");
    size_t n;
    if (!fp)
        return SCPE_OPENERR;
    memset(prom_buf, 0, sizeof(prom_buf));
    n = fread(prom_buf, 1, sizeof(prom_buf), fp);
    fclose(fp);
    return (n > 0) ? SCPE_OK : SCPE_IOERR;
}

static t_stat rom_attach(UNIT *uptr, CONST char *cptr)
{
    t_stat st = attach_unit(uptr, cptr);
    if (st != SCPE_OK)
        return st;
    st = rom_load_file(uptr->filename);
    if (st == SCPE_OK) {
        ultra5_prom_patch_u32(0x2020u, 1u);
        ultra5_prom_patch_u32(0x2024u, 0u);
        ultra5_prom_patch_u64(0x2028u, 0ULL);
        ultra5_prom_init_tree();
    }
    return st;
}

void ultra5_prom_patch_u32(uint32 off, uint32 val)
{
    if (off + 4u > U5_PROM_SIZE)
        return;
    prom_buf[off + 0u] = (uint8)((val >> 24) & 0xFFu);
    prom_buf[off + 1u] = (uint8)((val >> 16) & 0xFFu);
    prom_buf[off + 2u] = (uint8)((val >> 8)  & 0xFFu);
    prom_buf[off + 3u] = (uint8)(val & 0xFFu);
}

void ultra5_prom_patch_u64(uint32 off, t_uint64 val)
{
    if (off + 8u > U5_PROM_SIZE)
        return;
    ultra5_prom_patch_u32(off, (uint32)(val >> 32));
    ultra5_prom_patch_u32(off + 4u, (uint32)(val & 0xFFFFFFFFULL));
}

uint32 ultra5_prom_read_u32(uint32 off)
{
    if (off + 4u > U5_PROM_SIZE)
        return 0;
    return ((uint32)prom_buf[off + 0u] << 24) |
           ((uint32)prom_buf[off + 1u] << 16) |
           ((uint32)prom_buf[off + 2u] << 8)  |
           ((uint32)prom_buf[off + 3u]);
}

void ultra5_prom_write_bytes(uint32 off, const void *src, uint32 len)
{
    if (len == 0 || off > U5_PROM_SIZE || len > U5_PROM_SIZE - off)
        return;
    if (src)
        memcpy(prom_buf + off, src, len);
    else
        memset(prom_buf + off, 0, len);
}

void ultra5_prom_zero_scratch(void)
{
    memset(prom_buf + U5_PROM_SCRATCH_OFF, 0, U5_PROM_SIZE - U5_PROM_SCRATCH_OFF);
}

static t_stat rom_load_exe_relative(void)
{
    char exe_path[1024];
    char cand[1152];
    char *slash;
#if defined(__APPLE__)
    uint32_t sz = (uint32_t)sizeof(exe_path);
    if (_NSGetExecutablePath(exe_path, &sz) != 0)
        return SCPE_OPENERR;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (n <= 0)
        return SCPE_OPENERR;
    exe_path[n] = '\0';
#elif defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, exe_path, (DWORD)(sizeof(exe_path) - 1));
    char *p;
    if (n == 0 || n >= sizeof(exe_path))
        return SCPE_OPENERR;
    exe_path[n] = '\0';
    for (p = exe_path; *p != '\0'; p++) {
        if (*p == '\\')
            *p = '/';
    }
#else
    return SCPE_OPENERR;
#endif
    /* Expected layout: <repo>/BIN/<sim> -> <repo>/sparc/ultra5/firmware/build/ultra5_prom.bin */
    slash = strrchr(exe_path, '/');
    if (!slash)
        return SCPE_OPENERR;
    *slash = '\0';
    slash = strrchr(exe_path, '/');
    if (slash) {
        *slash = '\0';
        if (snprintf(cand, sizeof(cand), "%s/sparc/ultra5/firmware/build/ultra5_prom.bin", exe_path) < (int)sizeof(cand) &&
            rom_load_file(cand) == SCPE_OK)
            return SCPE_OK;
    }
    return SCPE_OPENERR;
}

static t_stat rom_reset(DEVICE *dptr)
{
    t_stat st = SCPE_OK;
    (void)dptr;
    ultra5_init_trace_flags();
    if (rom_unit.flags & UNIT_ATT)
        st = rom_load_file(rom_unit.filename);
    else if (rom_load_file("sparc/ultra5/firmware/build/ultra5_prom.bin") == SCPE_OK)
        st = SCPE_OK;
    else if (rom_load_file("firmware/build/ultra5_prom.bin") == SCPE_OK)
        st = SCPE_OK;
    else if (rom_load_exe_relative() == SCPE_OK)
        st = SCPE_OK;
    else {
        sim_printf("ROM: WARNING: could not locate ultra5_prom.bin (checked CWD and executable-relative path)\n");
        st = SCPE_OPENERR;
    }
    /*
     * Enable native SPARC v9 assembler OFW device tree & CIF dispatcher
     * unconditionally across all 6 sun4u boards (offset 0x2020).
     */
    if (st == SCPE_OK) {
        ultra5_prom_patch_u32(0x2020u, 1u);
        ultra5_prom_patch_u32(0x2024u, 0u);
        ultra5_prom_patch_u64(0x2028u, 0ULL);
        ultra5_prom_init_tree();
    }
    return st;
}

/* ==================== Sabre PBM, IOMMU & Interrupts ==================== */
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
/* [US12] STP2220 SysIO has a 16-entry fully-associative IOTLB. */
#define U5_IOMMU_TLB_SIZE 16u
#else
#define U5_IOMMU_TLB_SIZE 64u
#endif
#define U5_IOMMU_TLB_MASK (U5_IOMMU_TLB_SIZE - 1u)

typedef struct {
    t_uint64 vpn;
    t_uint64 pbase;
    uint32   gen;
    uint8    page_shift;
    uint8    valid;
} U5_IOMMU_TLB_ENTRY;

static struct {
    t_uint64 pbm_ctrl;
    t_uint64 pbm_csr;
    t_uint64 pbm_afsr;
    t_uint64 pbm_afar;
    t_uint64 pbm_diag;
    t_uint64 pbm_tas;   /* PCI Target Address Space (UltraSPARC-IIi PBM +0x2028) */
    t_uint64 stc_ctrl[2];
    t_uint64 iommu_ctrl;
    t_uint64 tsb_base;
    uint32   iommu_tlb_gen;
    uint32   iommu_tlb_rr;
    U5_IOMMU_TLB_ENTRY iommu_tlb[U5_IOMMU_TLB_SIZE];
    t_uint64 imr[64];
    t_uint64 icr[64];
    uint32   irq_pending[2];
    uint32   ign;
    uint8    pci_cfg[256][8][256]; /* [bus*32 + dev][func][reg] */
} sabre;

#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
#define U5_EBUS_BUS     0u
#define U5_EBUS_DEV     12u
#define U5_HME_BUS      0u
#define U5_HME_DEV      12u
#define U5_M64_BUS      0u
#define U5_M64_DEV      2u
#define U5_IDE_BUS      0u
#define U5_IDE_DEV      13u
#else
#define U5_EBUS_BUS     1u
#define U5_EBUS_DEV     1u
#define U5_HME_BUS      1u
#define U5_HME_DEV      1u
#define U5_M64_BUS      1u
#define U5_M64_DEV      2u
#define U5_IDE_BUS      1u
#define U5_IDE_DEV      3u
#endif
#define U5_IDE_CFG_SLOT (U5_IDE_BUS * 32u + U5_IDE_DEV)

#if SPARC_HAS_PTHREAD
static pthread_mutex_t sabre_iommu_lock = PTHREAD_MUTEX_INITIALIZER;
#define IOMMU_LOCK()   pthread_mutex_lock(&sabre_iommu_lock)
#define IOMMU_UNLOCK() pthread_mutex_unlock(&sabre_iommu_lock)
#else
#define IOMMU_LOCK()   do {} while (0)
#define IOMMU_UNLOCK() do {} while (0)
#endif

static void ultra5_iommu_tlb_flush(void)
{
    IOMMU_LOCK();
    sabre.iommu_tlb_gen++;
    sabre.iommu_tlb_rr = 0u;
    if (sabre.iommu_tlb_gen == 0u) {
        memset(sabre.iommu_tlb, 0, sizeof(sabre.iommu_tlb));
        sabre.iommu_tlb_gen = 1u;
    }
    IOMMU_UNLOCK();
}

/*
 * Dynamic Sabre/Simba PCI INTA..INTD -> INO routing table ([US2I] §11 / [SIMBA]).
 * PCI INOs 0x08..0x1F live in Sabre slot groups 2..7 so both slot-grouped IMAP
 * addressing (0x0C00 + (ino >> 2)*8) and direct IMAP addressing (0x0C00 + ino*8)
 * resolve unambiguously to sabre.imr[ino].
 */
uint32 ultra5_pci_route_ino(uint32 bus, uint32 dev, uint32 pin)
{
    uint32 p = (pin >= 1u && pin <= 4u) ? (pin - 1u) : 0u;
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
    if (bus == 1u) {
        if (dev == 1u) return U5_INO_HME;                  /* 1:1.1 onboard HME -> 0x21 */
        if (dev == 2u) return U5_INO_M64;                  /* 1:2.0 onboard Mach64 -> 0x22 */
        if (dev == 3u) return U5_INO_IDE;                  /* 1:3.0 onboard CMD646 -> 0x1C */
        if (dev == 4u) return 0x1Cu + ((p + 1u) & 3u);     /* 1:4 INTA -> 0x1D (default MSER) */
        if (dev == 5u) return 0x08u + (p & 3u);            /* 1:5 group 2 -> 0x08..0x0B */
        return 0x08u + ((dev + p) & 3u);
    }
    if (bus == 2u) {
        if (dev >= 1u && dev <= 4u) {
            uint32 grp = 0x0Cu + (dev - 1u) * 4u;          /* 2:1..2:4 groups 3..6 -> 0x0C..0x1B */
            return grp + ((p + (dev - 1u)) & 3u);
        }
        return 0x0Cu + ((dev + p) & 0x0Fu);
    }
#elif SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
    if (bus == 0u) {
        if (dev == 12u) return U5_INO_HME;
        if (dev == 2u)  return U5_INO_M64;
        if (dev == 13u) return U5_INO_IDE;
    }
#endif
    return U5_INO_MSER;
}

static uint32 pci_cfg_rd32_le(const uint8 *c, uint32 reg)
{
    return (uint32)c[reg + 0] |
           ((uint32)c[reg + 1] << 8) |
           ((uint32)c[reg + 2] << 16) |
           ((uint32)c[reg + 3] << 24);
}

static uint32 pci_bar_size_mask(const uint8 *c, uint32 reg)
{
    uint32 vid = (uint32)c[0x00] | ((uint32)c[0x01] << 8);
    uint32 did = (uint32)c[0x02] | ((uint32)c[0x03] << 8);
    if (vid == U5_PCI_VID_SUN && did == U5_PCI_DID_EBUS2) {
        if (reg == 0x10 || reg == 0x14) return 0xFF000000u; /* 16 MB MEM */
    } else if (vid == U5_PCI_VID_SUN && did == U5_PCI_DID_HME) {
        if (reg == 0x10) return 0xFFFF8000u;                /* 32 KB MEM */
    } else if (vid == U5_PCI_VID_ATI && did == U5_PCI_DID_M64) {
        if (reg == 0x10) return 0xFF000000u;                /* 16 MB MEM */
    } else if (vid == U5_PCI_VID_CMD && did == U5_PCI_DID_CMD646) {
        if (reg == 0x10 || reg == 0x18) return 0xFFFFFFF9u; /* 8 B I/O */
        if (reg == 0x14 || reg == 0x1C) return 0xFFFFFFFDu; /* 4 B I/O */
        if (reg == 0x20) return 0xFFFFFFF1u;                /* 16 B I/O */
    } else if (vid == U5_PCI_VID_OXFORD && did == U5_PCI_DID_OX954) {
        if (reg == 0x10 || reg == 0x14) return 0xFFFFFFE1u; /* 32 B I/O */
    } else if (vid == U5_PCI_VID_SYMBIOS && did == U5_PCI_DID_53C875) {
        if (reg == 0x10) return 0xFFFFFF01u;                /* 256 B I/O */
        if (reg == 0x14) return 0xFFFFFF00u;                /* 256 B MMIO */
        if (reg == 0x18) return 0xFFFFF000u;                /* 4 KB SCRIPTS RAM */
    }
    return 0u;
}

static t_bool pci_bar_mem_base(const uint8 *c, uint32 reg, uint32 *base_out)
{
    uint32 raw, mask;
    if ((c[0x04] & 0x02u) == 0u) /* PCI_COMMAND_MEM */
        return FALSE;
    raw = pci_cfg_rd32_le(c, reg);
    if (raw == 0u || (raw & 1u) != 0u)
        return FALSE;
    mask = pci_bar_size_mask(c, reg);
    if (mask != 0u && raw == mask)
        return FALSE;
    *base_out = raw & ~0xFu;
    return TRUE;
}

static t_bool pci_bar_io_base(const uint8 *c, uint32 reg, uint32 *base_out)
{
    uint32 raw, mask;
    if ((c[0x04] & 0x01u) == 0u) /* PCI_COMMAND_IO */
        return FALSE;
    raw = pci_cfg_rd32_le(c, reg);
    if ((raw & 1u) == 0u)
        return FALSE;
    mask = pci_bar_size_mask(c, reg);
    if (mask != 0u && raw == mask)
        return FALSE;
    *base_out = raw & ~0x3u;
    return TRUE;
}

static void init_pci_cfg(void)
{
    memset(sabre.pci_cfg, 0, sizeof(sabre.pci_cfg));
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
    /* 0:0.0 Sabre (108e:a000) */
    {
        uint8 *c = sabre.pci_cfg[0][0];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x00; c[0x03] = 0xA0;
        c[0x04] = 0x06; c[0x05] = 0x00; c[0x0A] = 0x00; c[0x0B] = 0x06;
    }
    /* 0:1.0 Simba A (108e:5000, bus 2..2) - expansion PCI slots */
    {
        uint8 *c = sabre.pci_cfg[1][0];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x00; c[0x03] = 0x50;
        /*
         * Keep bridge command disabled and base>limit when empty so Linux
         * sparc64 does not decode 0x00/0x00 as [io 0x0000-0x0FFF] /
         * [mem 0x00000000-0x000FFFFF] colliding with Simba B (0:1.1).
         * of_probe_simba_bus() enables windows when Bus 2 has cards.
         */
        c[0x04] = 0x00; c[0x0A] = 0x04; c[0x0B] = 0x06; c[0x0E] = 0x01;
        c[0x18] = 0; c[0x19] = 2; c[0x1A] = 2;
        c[0x1C] = 0xF0; c[0x1D] = 0x00;
        c[0x20] = 0xF0; c[0x21] = 0xFF; c[0x22] = 0x00; c[0x23] = 0x00;
        c[0x24] = 0xF0; c[0x25] = 0xFF; c[0x26] = 0x00; c[0x27] = 0x00;
        c[0xDE] = 0x00;
        c[0xDF] = 0x00;
    }
    /* 0:1.1 Simba B (108e:5000, bus 1..1) */
    {
        uint8 *c = sabre.pci_cfg[1][1];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x00; c[0x03] = 0x50;
        c[0x04] = 0x07; c[0x0A] = 0x04; c[0x0B] = 0x06; c[0x0E] = 0x01;
        c[0x18] = 0; c[0x19] = 1; c[0x1A] = 1;
        /*
         * Sun APB (Simba) non-standard PCI window map registers (0xDE I/O map,
         * 2 MB/bit; 0xDF Mem map, 512 MB/bit). Enable bit 0 (0x000000..0x1FFFFF)
         * for IDE/BusMaster I/O and bit 7 (0xE0000000..0xFFFFFFFF) for m64/ebus/hme.
         * Without these, FreeBSD 12 sparc64 apb(4) rejects every bus 1 BAR/range.
         */
        c[0xDE] = 0x01;
        c[0xDF] = 0x80;
    }
    /* 1:1.0 EBus2 / PCIO (108e:1000) */
    {
        uint8 *c = sabre.pci_cfg[32 + 1][0];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x00; c[0x03] = 0x10;
        c[0x04] = 0x07; c[0x0A] = 0x80; c[0x0B] = 0x06;
        c[0x0E] = 0x80; /* multi-function header */
        c[0x10] = 0x00; c[0x11] = 0x00; c[0x12] = 0x00; c[0x13] = 0xF0; /* BAR0 */
        c[0x14] = 0x00; c[0x15] = 0x00; c[0x16] = 0x00; c[0x17] = 0xF1; /* BAR1 */
    }
    /* 1:1.1 HME (108e:1001) */
    {
        uint8 *c = sabre.pci_cfg[32 + 1][1];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x01; c[0x03] = 0x10;
        c[0x04] = 0x06; c[0x08] = 0x01; c[0x0A] = 0x00; c[0x0B] = 0x02;
        c[0x10] = 0x00; c[0x11] = 0x00; c[0x12] = 0x00; c[0x13] = 0xF2; /* BAR0 */
        c[0x3C] = (uint8)ultra5_pci_route_ino(1u, 1u, 1u);
        c[0x3D] = 0x01;
    }
    /* 1:2.0 ATI Mach64 / 3D Rage II+ (1002:4754) */
    {
        uint8 *c = sabre.pci_cfg[32 + 2][0];
        c[0x00] = 0x02; c[0x01] = 0x10; c[0x02] = 0x54; c[0x03] = 0x47;
        c[0x04] = 0x02; c[0x08] = 0x9A; c[0x0A] = 0x00; c[0x0B] = 0x03;
        c[0x10] = 0x00; c[0x11] = 0x00; c[0x12] = 0x00; c[0x13] = 0xE0; /* BAR0 */
        c[0x3C] = (uint8)ultra5_pci_route_ino(1u, 2u, 1u);
        c[0x3D] = 0x01;
    }
    /* 1:3.0 CMD646 IDE (1095:0646) */
    {
        uint8 *c = sabre.pci_cfg[32 + 3][0];
        c[0x00] = 0x95; c[0x01] = 0x10; c[0x02] = 0x46; c[0x03] = 0x06;
        c[0x04] = 0x05; c[0x08] = 0x03; c[0x09] = 0x8F; c[0x0A] = 0x01; c[0x0B] = 0x01;
        c[0x10] = 0xF1; c[0x11] = 0x01; /* BAR0: 0x1F0 */
        c[0x14] = 0xF5; c[0x15] = 0x03; /* BAR1: 0x3F4 */
        c[0x18] = 0x71; c[0x19] = 0x01; /* BAR2: 0x170 */
        c[0x1C] = 0x75; c[0x1D] = 0x03; /* BAR3: 0x374 */
        c[0x20] = 0x01; c[0x21] = 0xC0; /* BAR4: 0xC000 BMDMA */
        c[0x3C] = (uint8)ultra5_pci_route_ino(1u, 3u, 1u);
        c[0x3D] = 0x01;
        /*
         * CMD646 CNTRL (0x51): bit 2 (0x04) = primary channel enable (CNTRL_CH0),
         * bit 3 (0x08) = secondary channel enable (CNTRL_CH1), bit 6 (0x40) =
         * primary enable on rev >= 3. Linux pata_cmd64x disables primary port
         * ("Primary port is disabled") if bit 2 is clear.
         */
        c[0x51] = 0x4C; /* CNTRL: primary + secondary channels enabled */
    }
    /* Oxford OX16PCI954 Quad 16550A (1415:9501) at configurable expansion slot */
    if (ultra5_mser_is_enabled()) {
        uint32 mbus = 1u, mdev = 4u, b0, b1;
        uint8 *c;
        ultra5_mser_get_slot(&mbus, &mdev);
        b0 = (mbus == 2u) ? U5_MSER_A_BAR0_BASE : U5_MSER_BAR0_BASE;
        b1 = (mbus == 2u) ? U5_MSER_A_BAR1_BASE : U5_MSER_BAR1_BASE;
        c = sabre.pci_cfg[mbus * 32u + mdev][0];
        c[0x00] = 0x15; c[0x01] = 0x14; c[0x02] = 0x01; c[0x03] = 0x95;
        c[0x04] = 0x01; /* I/O space enable */
        c[0x08] = 0x01; /* rev 1 */
        c[0x09] = 0x02; c[0x0A] = 0x00; c[0x0B] = 0x07; /* Serial 16550A */
        c[0x10] = (uint8)((b0 | 1u) & 0xFFu); c[0x11] = (uint8)(b0 >> 8);
        c[0x12] = (uint8)(b0 >> 16);          c[0x13] = (uint8)(b0 >> 24);
        c[0x14] = (uint8)((b1 | 1u) & 0xFFu); c[0x15] = (uint8)(b1 >> 8);
        c[0x16] = (uint8)(b1 >> 16);          c[0x17] = (uint8)(b1 >> 24);
        c[0x2C] = 0x15; c[0x2D] = 0x14; c[0x2E] = 0x00; c[0x2F] = 0x00; /* Subsys 1415:0000 */
        c[0x3C] = (uint8)ultra5_pci_route_ino(mbus, mdev, 1u);
        c[0x3D] = 0x01; /* INTA# */
        if (mbus == 2u)
            sabre.pci_cfg[1][0][0xDE] |= 0x02u; /* Simba A I/O window 0x200000..0x3FFFFF */
        ultra5_mser_set_bars(b0, b1);
    }
    /* Sun X6540A Dual-Channel Symbios 53C875 UltraSCSI (1000:000F, rev 0x04, subsys 1000:1000) */
    if (ultra5_glm_is_enabled()) {
        uint32 gbus = 2u, gdev = 1u, fn;
        ultra5_glm_get_slot(&gbus, &gdev);
        for (fn = 0u; fn < 2u; fn++) {
            uint32 io_b = ((gbus == 2u) ? U5_GLM_A_IO_BASE : U5_GLM_B_IO_BASE) + fn * 0x100u;
            uint32 m1_b = ((gbus == 2u) ? U5_GLM_A_MEM_BASE : U5_GLM_B_MEM_BASE) + fn * 0x2000u;
            uint32 m2_b = m1_b + 0x1000u;
            uint8 *c = sabre.pci_cfg[gbus * 32u + gdev][fn];
            c[0x00] = 0x00; c[0x01] = 0x10; c[0x02] = 0x0F; c[0x03] = 0x00; /* 1000:000F */
            c[0x04] = 0x07; /* IO + MEM + Bus Master */
            c[0x08] = 0x04; /* rev 0x04 (Ultra-Wide, 4KB RAM) */
            c[0x09] = 0x00; c[0x0A] = 0x00; c[0x0B] = 0x01; /* class 01:00:00 SCSI */
            c[0x0E] = (fn == 0u) ? 0x80u : 0x00u; /* multi-function card */
            c[0x10] = (uint8)((io_b | 1u) & 0xFFu); c[0x11] = (uint8)(io_b >> 8);
            c[0x12] = (uint8)(io_b >> 16);          c[0x13] = (uint8)(io_b >> 24);
            c[0x14] = (uint8)(m1_b & 0xFFu);        c[0x15] = (uint8)(m1_b >> 8);
            c[0x16] = (uint8)(m1_b >> 16);          c[0x17] = (uint8)(m1_b >> 24);
            c[0x18] = (uint8)(m2_b & 0xFFu);        c[0x19] = (uint8)(m2_b >> 8);
            c[0x1A] = (uint8)(m2_b >> 16);          c[0x1B] = (uint8)(m2_b >> 24);
            c[0x2C] = 0x00; c[0x2D] = 0x10; c[0x2E] = 0x00; c[0x2F] = 0x10; /* subsys 1000:1000 */
            c[0x3C] = (uint8)ultra5_pci_route_ino(gbus, gdev, fn + 1u);
            c[0x3D] = (uint8)(fn + 1u); /* INTA# / INTB# */
            ultra5_glm_set_bars(fn, io_b | 1u, m1_b, m2_b, c[0x04]);
        }
        if (gbus == 2u) {
            uint8 *br = sabre.pci_cfg[1][0];
            br[0x04] |= 0x07u;
            br[0x1C] = 0x00u; br[0x1D] = 0x30u; /* I/O window */
            br[0x20] = 0x00u; br[0x21] = 0xA0u; br[0x22] = 0xF0u; br[0x23] = 0xBFu; /* Mem A0000000..BFFFFFFF */
            br[0xDE] |= 0x02u; /* Simba A I/O 0x200000..0x3FFFFF */
            br[0xDF] |= 0x20u; /* Simba A Mem 0xA0000000..0xBFFFFFFF */
        }
    }
#elif SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
    /* 0:0.0 Hummingbird (108e:a001) */
    {
        uint8 *c = sabre.pci_cfg[0][0];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x01; c[0x03] = 0xA0;
        c[0x04] = 0x06; c[0x0A] = 0x00; c[0x0B] = 0x06;
    }
    /* 0:2.0 ATI Mach64 / 3D Rage II+ (1002:4754) */
    {
        uint8 *c = sabre.pci_cfg[2][0];
        c[0x00] = 0x02; c[0x01] = 0x10; c[0x02] = 0x54; c[0x03] = 0x47;
        c[0x04] = 0x02; c[0x08] = 0x9A; c[0x0A] = 0x00; c[0x0B] = 0x03;
        c[0x10] = 0x00; c[0x11] = 0x00; c[0x12] = 0x00; c[0x13] = 0xE0; /* BAR0 */
        c[0x3D] = 0x01;
    }
    /* 0:7.0 ALi M1533/M1535D+ ISA Bridge (10b9:1533) */
    {
        uint8 *c = sabre.pci_cfg[7][0];
        c[0x00] = 0xB9; c[0x01] = 0x10; c[0x02] = 0x33; c[0x03] = 0x15;
        c[0x04] = 0x07; c[0x0A] = 0x01; c[0x0B] = 0x06;
    }
    /* 0:12.0 EBus2 / PCIO (108e:1000) */
    {
        uint8 *c = sabre.pci_cfg[12][0];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x00; c[0x03] = 0x10;
        c[0x04] = 0x07; c[0x0A] = 0x80; c[0x0B] = 0x06;
        c[0x10] = 0x00; c[0x11] = 0x00; c[0x12] = 0x00; c[0x13] = 0xF0;
        c[0x14] = 0x00; c[0x15] = 0x00; c[0x16] = 0x00; c[0x17] = 0xF1;
    }
    /* 0:12.1 HME (108e:1001) */
    {
        uint8 *c = sabre.pci_cfg[12][1];
        c[0x00] = 0x8E; c[0x01] = 0x10; c[0x02] = 0x01; c[0x03] = 0x10;
        c[0x04] = 0x06; c[0x08] = 0x01; c[0x0A] = 0x00; c[0x0B] = 0x02;
        c[0x10] = 0x00; c[0x11] = 0x00; c[0x12] = 0x00; c[0x13] = 0xF2;
        c[0x3D] = 0x01;
    }
    /* 0:13.0 CMD646 IDE (1095:0646) */
    {
        uint8 *c = sabre.pci_cfg[13][0];
        c[0x00] = 0x95; c[0x01] = 0x10; c[0x02] = 0x46; c[0x03] = 0x06;
        c[0x04] = 0x05; c[0x08] = 0x03; c[0x09] = 0x8F; c[0x0A] = 0x01; c[0x0B] = 0x01;
        c[0x10] = 0xF1; c[0x11] = 0x01;
        c[0x14] = 0xF5; c[0x15] = 0x03;
        c[0x18] = 0x71; c[0x19] = 0x01;
        c[0x1C] = 0x75; c[0x1D] = 0x03;
        c[0x20] = 0x01; c[0x21] = 0xC0;
        c[0x3D] = 0x01;
        c[0x51] = 0x4C; /* CNTRL: primary + secondary channels enabled */
    }
    /* 1:4.0 Oxford OX16PCI954 Quad 16550A (1415:9501) */
    if (ultra5_mser_is_enabled()) {
        uint8 *c = sabre.pci_cfg[U5_MSER_CFG_SLOT][0];
        c[0x00] = 0x15; c[0x01] = 0x14; c[0x02] = 0x01; c[0x03] = 0x95;
        c[0x04] = 0x01; /* I/O space enable */
        c[0x08] = 0x01; /* rev 1 */
        c[0x09] = 0x02; c[0x0A] = 0x00; c[0x0B] = 0x07; /* Serial 16550A */
        c[0x10] = (uint8)(U5_MSER_BAR0_BASE | 1u); c[0x11] = (uint8)(U5_MSER_BAR0_BASE >> 8);
        c[0x14] = (uint8)(U5_MSER_BAR1_BASE | 1u); c[0x15] = (uint8)(U5_MSER_BAR1_BASE >> 8);
        c[0x2C] = 0x15; c[0x2D] = 0x14; c[0x2E] = 0x00; c[0x2F] = 0x00; /* Subsys 1415:0000 */
        c[0x3D] = 0x01; /* INTA# */
    }
#endif
}

void ultra5_pci_reinit_cfg(void)
{
    init_pci_cfg();
}

static t_stat sabre_reset(DEVICE *dptr)
{
    uint32 i;
    (void)dptr;
    if (!u5_tr_init)
        ultra5_init_trace_flags();
    memset(&sabre, 0, sizeof(sabre));
    sabre.ign = 0x1Fu;
    /*
     * PCI Target Address Space: one bit per 512 MB PCI window claimed as DVMA
     * target. Preset to match our OFW /pci "virtual-dma" (0xC0000000, 1 GB ->
     * bit 6), as OBP does on real Ultra 5/10.
     * OS QUIRK (FreeBSD 12 sparc64 psycho_attach): Sabre mode panics
     * "Hummingbird/Sabre TAS not initialized" if this reads back as 0, and
     * derives its DVMA base from the lowest set bit.
     */
    sabre.pbm_tas = 1ULL << (0xC0000000ULL >> 29);
    /* Pre-populate Sabre IMAP IGN|INO fields as OBP does so NetBSD psycho_intr_map finds every vector */
    for (i = 0; i < 64u; i++)
        sabre.imr[i] = ((t_uint64)sabre.ign << 6) | (t_uint64)i;
    init_pci_cfg();
    return SCPE_OK;
}

static const char *sabre_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_BUS_DESC;
}

static MTAB sabre_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, SPARC_MACH_BUS_DESC, NULL, NULL, NULL, NULL, "Display bus bridge configuration" },
    { 0 }
};

UNIT sabre_unit = { UDATA(NULL, 0, 0) };
DEVICE sabre_dev = {
    "SABRE", &sabre_unit, NULL, sabre_mod,
    1, 16, 41, 4, 16, 64,
    NULL, NULL, &sabre_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &sabre_description
};

void ultra5_set_irq(uint32 ino, t_bool level)
{
    uint32 idx = ino & 0x3Fu;
    uint32 mask = 1u << (idx & 31u);
    if (level) {
        __atomic_fetch_or(&sabre.irq_pending[idx >> 5], mask, __ATOMIC_ACQ_REL);
        sparc_vcpu_wake(&sparc_cpu);
    } else {
        __atomic_fetch_and(&sabre.irq_pending[idx >> 5], ~mask, __ATOMIC_ACQ_REL);
        __atomic_store_n(&sparc_irq_dirty, 1u, __ATOMIC_RELEASE);
    }
}

void sparc_check_irqs(SPARC_CPU *cpu)
{
    uint32 i;
    if (cpu->intr_rx_reg & (1ULL << 5))
        return;
    for (i = 0; i < 64; i++) {
        uint32 pend = __atomic_load_n(&sabre.irq_pending[i >> 5], __ATOMIC_ACQUIRE);
        if ((pend & (1u << (i & 31u))) &&
            (sabre.imr[i] & (1ULL << 31)) &&
            ((sabre.icr[i] & 3ULL) == 0)) {
            sabre.icr[i] = 3ULL; /* pending */
            cpu->intr_data[0] = ((t_uint64)sabre.ign << 6) | i;
            cpu->intr_data[1] = 0;
            cpu->intr_data[2] = 0;
            cpu->intr_rx_reg |= (1ULL << 5);
            if (i == U5_INO_IDE || i == U5_INO_SE) {
                if ((i == U5_INO_IDE && u5_tr_ide) ||
                    (i == U5_INO_SE && u5_tr_se)) {
                    fprintf(stderr, "[SABRE-DELIVER] ino=0x%x vec=0x%llx\n",
                            i, (unsigned long long)cpu->intr_data[0]);
                    fflush(stderr);
                }
            }
            return;
        }
    }
}

t_bool ultra5_iommu_translate(t_uint64 dma_addr, t_uint64 *pa)
{
    t_uint64 ctrl;
    IOMMU_LOCK();
    ctrl = sabre.iommu_ctrl;
    IOMMU_UNLOCK();
    if (!(ctrl & 1ULL)) {
        *pa = dma_addr & 0xFFFFFFFFULL;
        return TRUE;
    }
    {
        uint32 tsbsz = (uint32)((ctrl >> 16) & 7ULL);
        uint32 page_shift = (ctrl & 4ULL) ? 16u : 13u;
        t_uint64 page_mask = (1ULL << page_shift) - 1ULL;
        t_uint64 vpn = dma_addr >> page_shift;
        uint32 slot = (uint32)(vpn & U5_IOMMU_TLB_MASK);
        t_uint64 tsb, idx, tte = 0, pbase;

        IOMMU_LOCK();
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
        /* [US12] STP2220 SysIO 16-entry fully-associative FIFO IOTLB cache. */
        {
            uint32 i;
            for (i = 0u; i < U5_IOMMU_TLB_SIZE; i++) {
                if (sabre.iommu_tlb[i].valid &&
                    sabre.iommu_tlb[i].gen == sabre.iommu_tlb_gen &&
                    sabre.iommu_tlb[i].vpn == vpn &&
                    sabre.iommu_tlb[i].page_shift == page_shift) {
                    *pa = sabre.iommu_tlb[i].pbase | (dma_addr & page_mask);
                    IOMMU_UNLOCK();
                    return TRUE;
                }
            }
        }
        (void)slot;
#else
        if (sabre.iommu_tlb[slot].valid &&
            sabre.iommu_tlb[slot].gen == sabre.iommu_tlb_gen &&
            sabre.iommu_tlb[slot].vpn == vpn &&
            sabre.iommu_tlb[slot].page_shift == page_shift) {
            *pa = sabre.iommu_tlb[slot].pbase | (dma_addr & page_mask);
            IOMMU_UNLOCK();
            return TRUE;
        }
#endif
        tsb = sabre.tsb_base & ~0x1FFFULL;
        idx = vpn & ((1024ULL << tsbsz) - 1ULL);
        IOMMU_UNLOCK();

        {
            t_uint64 tte_pa = tsb + (idx << 3);
            if (sparc_mem == NULL || tte_pa + 8ULL > sparc_mem_size)
                return FALSE;
            tte = ((t_uint64)sparc_mem[tte_pa + 0] << 56) |
                  ((t_uint64)sparc_mem[tte_pa + 1] << 48) |
                  ((t_uint64)sparc_mem[tte_pa + 2] << 40) |
                  ((t_uint64)sparc_mem[tte_pa + 3] << 32) |
                  ((t_uint64)sparc_mem[tte_pa + 4] << 24) |
                  ((t_uint64)sparc_mem[tte_pa + 5] << 16) |
                  ((t_uint64)sparc_mem[tte_pa + 6] << 8)  |
                  ((t_uint64)sparc_mem[tte_pa + 7]);
        }
        if (!(tte & (1ULL << 63)))
            return FALSE;
        pbase = tte & 0x000001FFFFFFE000ULL & ~page_mask;
        IOMMU_LOCK();
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
        {
            uint32 ins = U5_IOMMU_TLB_SIZE;
            uint32 i;
            for (i = 0u; i < U5_IOMMU_TLB_SIZE; i++) {
                if (sabre.iommu_tlb[i].valid &&
                    sabre.iommu_tlb[i].gen == sabre.iommu_tlb_gen &&
                    sabre.iommu_tlb[i].vpn == vpn &&
                    sabre.iommu_tlb[i].page_shift == page_shift) {
                    ins = i;
                    break;
                }
            }
            if (ins >= U5_IOMMU_TLB_SIZE) {
                ins = sabre.iommu_tlb_rr & U5_IOMMU_TLB_MASK;
                sabre.iommu_tlb_rr = (sabre.iommu_tlb_rr + 1u) & U5_IOMMU_TLB_MASK;
            }
            sabre.iommu_tlb[ins].vpn = vpn;
            sabre.iommu_tlb[ins].pbase = pbase;
            sabre.iommu_tlb[ins].gen = sabre.iommu_tlb_gen;
            sabre.iommu_tlb[ins].page_shift = (uint8)page_shift;
            sabre.iommu_tlb[ins].valid = 1u;
        }
#else
        sabre.iommu_tlb[slot].vpn = vpn;
        sabre.iommu_tlb[slot].pbase = pbase;
        sabre.iommu_tlb[slot].gen = sabre.iommu_tlb_gen;
        sabre.iommu_tlb[slot].page_shift = (uint8)page_shift;
        sabre.iommu_tlb[slot].valid = 1u;
#endif
        IOMMU_UNLOCK();
        *pa = pbase | (dma_addr & page_mask);
        return TRUE;
    }
}

/* ==================== M48T59 NVRAM / RTC ==================== */
static uint8 nvram[8192];

void ultra5_get_nvram_mac(uint8 mac_out[6])
{
    uint32 i;
    if (nvram[0x1FD8] != 0x01) {
        mac_out[0] = 0x08; mac_out[1] = 0x00; mac_out[2] = 0x20;
        mac_out[3] = 0xAA; mac_out[4] = 0x55; mac_out[5] = SPARC_MACH_IDPROM_MAC5;
        return;
    }
    for (i = 0; i < 6u; i++)
        mac_out[i] = nvram[0x1FDAu + i];
}

uint32 ultra5_get_hostid(void)
{
    uint8 mac[6];
    uint8 mtype = (nvram[0x1FD8] == 0x01) ? nvram[0x1FD9] : 0x80u;
    ultra5_get_nvram_mac(mac);
    return ((uint32)mtype << 24) | ((uint32)mac[3] << 16) |
           ((uint32)mac[4] << 8) | (uint32)mac[5];
}
static time_t rtc_boot_epoch = 0;
static time_t rtc_latched_time = 0;
static time_t rtc_cached_now = (time_t)-1;
static struct tm rtc_cached_tm;
static t_bool rtc_read_locked = FALSE;
static t_bool rtc_write_mode = FALSE;
static uint32 u5_rtc_trace_cnt = 0;

static uint8 to_bcd(int v)
{
    if (v < 0) v = 0;
    if (v > 99) v = 99;
    return (uint8)(((v / 10) << 4) | (v % 10));
}

static int from_bcd(uint8 b)
{
    return (int)(((b >> 4) & 0x0Fu) * 10u + (b & 0x0Fu));
}

/* Portable C99 UTC epoch calculation (avoids non-standard timegm()). */
static time_t rtc_utc_epoch(int year, int mon, int mday, int hour, int min, int sec)
{
    int y = year - (mon <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + mday - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    t_int64 days = (t_int64)era * 146097 + (t_int64)doe - 719468;
    return (time_t)(days * 86400 + (t_int64)hour * 3600 + (t_int64)min * 60 + (t_int64)sec);
}

static time_t rtc_current_time(void)
{
    return rtc_boot_epoch + (time_t)(sparc_cpu.tick / (t_uint64)SPARC_MACH_CLOCK_HZ);
}

static t_stat rtc_reset(DEVICE *dptr)
{
    uint8 csum = 0;
    int i;
    (void)dptr;
    memset(nvram, 0, sizeof(nvram));
    rtc_boot_epoch = time(NULL);
    if (rtc_boot_epoch <= 0)
        rtc_boot_epoch = (time_t)946684800;
    rtc_latched_time = rtc_boot_epoch;
    rtc_cached_now = (time_t)-1;
    rtc_read_locked = FALSE;
    rtc_write_mode = FALSE;
    u5_rtc_trace_cnt = 0;
    /* Sun sun4u IDPROM at 0x1FD8..0x1FF7 */
    nvram[0x1FD8] = 0x01; /* format */
    nvram[0x1FD9] = 0x80; /* Ultra 5/10 sun4u machine type */
    nvram[0x1FDA] = 0x08; nvram[0x1FDB] = 0x00; nvram[0x1FDC] = 0x20;
    nvram[0x1FDD] = 0xAA; nvram[0x1FDE] = 0x55; nvram[0x1FDF] = SPARC_MACH_IDPROM_MAC5;
    nvram[0x1FE4] = 0x80; nvram[0x1FE5] = 0xAA; nvram[0x1FE6] = 0x55; nvram[0x1FE7] = SPARC_MACH_IDPROM_MAC5;
    for (i = 0; i < 15; i++)
        csum ^= nvram[0x1FD8 + i];
    nvram[0x1FE7] = csum;
    return SCPE_OK;
}

static const char *rtc_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_RTC_DESC;
}

static MTAB rtc_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, SPARC_MACH_RTC_DESC, NULL, NULL, NULL, NULL, "Display RTC/IDPROM configuration" },
    { 0 }
};

UNIT rtc_unit = { UDATA(NULL, 0, 8192) };
DEVICE rtc_dev = {
    "RTC", &rtc_unit, NULL, rtc_mod,
    1, 16, 13, 1, 16, 8,
    NULL, NULL, &rtc_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &rtc_description
};

static t_bool u5_io_trace(void);
static uint32 u5_atapi_trace_cnt = 0;

static uint8 rtc_read(uint32 off)
{
    uint8 res;
    off &= 0x1FFFu;
    if (off >= 0x1FF9u) {
        time_t now = rtc_read_locked ? rtc_latched_time : rtc_current_time();
        struct tm *tm = &rtc_cached_tm;
        if (now != rtc_cached_now) {
#if defined(_WIN32)
            struct tm *tmp = gmtime(&now);
            if (tmp)
                rtc_cached_tm = *tmp;
#else
            struct tm tmp;
            if (gmtime_r(&now, &tmp) != NULL)
                rtc_cached_tm = tmp;
#endif
            rtc_cached_now = now;
        }
        switch (off) {
        case 0x1FF9: res = to_bcd(tm->tm_sec); break;
        case 0x1FFA: res = to_bcd(tm->tm_min); break;
        case 0x1FFB: res = to_bcd(tm->tm_hour); break;
        case 0x1FFC: res = (uint8)(tm->tm_wday + 1); break;
        case 0x1FFD: res = to_bcd(tm->tm_mday); break;
        case 0x1FFE: res = to_bcd(tm->tm_mon + 1); break;
        /*
         * Sun UltraSPARC M48T59 TOD clock stores year relative to 1968
         * (Solaris todm48t59 YRBASE=1968, OpenBSD/NetBSD YEAR0=1968,
         * Linux rtc-m48t59 M48T59_YEAR_OFFSET=1968).
         */
        case 0x1FFF: res = to_bcd((tm->tm_year >= 68) ? (tm->tm_year - 68) : 0); break;
        default:     res = nvram[off]; break;
        }
    } else {
        res = nvram[off];
    }
    if (off >= 0x1FF8u && u5_io_trace() && u5_rtc_trace_cnt < 60u) {
        u5_rtc_trace_cnt++;
        fprintf(stderr, "[IO] RTC R off=0x%04x -> 0x%02x tick=0x%llx\n",
                off, res, (unsigned long long)sparc_cpu.tick);
    }
    return res;
}

static void rtc_write(uint32 off, uint8 val)
{
    off &= 0x1FFFu;
    nvram[off] = val;
    if (off == 0x1FF8u) {
        if ((val & 0x40u) && !rtc_read_locked) {
            rtc_latched_time = rtc_current_time();
            rtc_read_locked = TRUE;
        } else if (!(val & 0x40u)) {
            rtc_read_locked = FALSE;
        }
        /* [M48T59] Table 7: Control bit 7 (W) latches written TOD on 1->0. */
        if (val & 0x80u) {
            rtc_write_mode = TRUE;
        } else if (rtc_write_mode) {
            int sec  = from_bcd(nvram[0x1FF9u] & 0x7Fu);
            int min  = from_bcd(nvram[0x1FFAu] & 0x7Fu);
            int hour = from_bcd(nvram[0x1FFBu] & 0x3Fu);
            int mday = from_bcd(nvram[0x1FFDu] & 0x3Fu);
            int mon  = from_bcd(nvram[0x1FFEu] & 0x1Fu);
            int yr   = from_bcd(nvram[0x1FFFu]);
            rtc_write_mode = FALSE;
            if (mon >= 1 && mon <= 12 && mday >= 1 && mday <= 31 &&
                hour >= 0 && hour <= 23 && min >= 0 && min <= 59 &&
                sec >= 0 && sec <= 59) {
                time_t new_ep = rtc_utc_epoch(1968 + yr, mon, mday, hour, min, sec);
                rtc_boot_epoch = new_ep - (time_t)(sparc_cpu.tick / (t_uint64)SPARC_MACH_CLOCK_HZ);
                rtc_latched_time = new_ep;
                rtc_cached_now = (time_t)-1;
            }
        }
    }
    if (off >= 0x1FF8u && u5_io_trace() && u5_rtc_trace_cnt < 60u) {
        u5_rtc_trace_cnt++;
        fprintf(stderr, "[IO] RTC W off=0x%04x val=0x%02x tick=0x%llx\n",
                off, val, (unsigned long long)sparc_cpu.tick);
    }
}

/* ==================== SAB82532 (se) & NS16550 (su) Serial ==================== */
static t_stat se_svc(UNIT *uptr);
static t_stat se_reset(DEVICE *dptr);

static const char *se_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_SER_DESC;
}

static MTAB se_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, SPARC_MACH_SER_DESC, NULL, NULL, NULL, NULL, "Display serial configuration" },
    { 0 }
};

UNIT se_unit = { UDATA(&se_svc, UNIT_IDLE, 0), 10000 };
#define SE_ACTIVE_US      16667u   /* 60 Hz active interactive polling */
#define SE_IDLE_US        50000u   /* 20 Hz quiet console polling */
#define SE_IDLE_HOLD_MS   2000u    /* hold 60 Hz for 2 s after RX/TX activity */
static uint32 se_last_active_ms = 0u;
static t_bool se_is_idle = FALSE;

static void se_note_activity(void)
{
    se_last_active_ms = sim_os_msec();
    if (ultra5_periph_sleep_enabled() && se_is_idle) {
        se_is_idle = FALSE;
        if (ultra5_sleep_trace_enabled())
            fprintf(stderr, "[SLEEP] SE idle -> active (%uus)\n", SE_ACTIVE_US);
        sim_activate_after_abs(&se_unit, SE_ACTIVE_US);
    }
}
DEVICE se_dev = {
    "SE", &se_unit, NULL, se_mod,
    1, 16, 8, 1, 16, 8,
    NULL, NULL, &se_reset,
    NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &se_description
};

static uint8 se_rx_fifo[64];
static uint32 se_rx_head = 0, se_rx_tail = 0, se_rx_cnt = 0;
static t_bool se_rx_status_phase = FALSE;
static t_bool se_rx_seen = FALSE;
static uint8 se_isr0[2], se_isr1[2], se_imr0[2], se_imr1[2];
static uint8 se_regs[2][64];

static struct {
    uint8 ier, iir, fcr, lcr, mcr, lsr, msr, scr, dll, dlm;
    uint8 lb_fifo[16];
    uint8 lb_head, lb_tail, lb_cnt;
} su_uart, su1_uart;

/*
 * Sun Type 5 keyboard (su@14,3083f8, INO 0x29) and Mouse Systems 3-button mouse
 * (su@14,3062f8, INO 0x2A) attached to EBus2 NS16550A ports (1200 baud 8N1).
 * Clean-room protocol per Sun Keyboard/Mouse Serial Interface documentation.
 */
typedef struct {
    uint8 ier, iir, fcr, lcr, mcr, lsr, msr, scr, dll, dlm;
    uint8 lb_fifo[16];
    uint8 lb_head, lb_tail, lb_cnt;
    uint8 rx_fifo[64];
    uint8 rx_head, rx_tail, rx_cnt;
    uint8 tx_expect_arg;
    uint8 thre_pending;
} SU_DEV;

static SU_DEV su_kbd, su_mse;

static void su_dev_update_irq(SU_DEV *d, uint32 ino)
{
    t_bool rx_hit = ((d->mcr & 0x10u) ? (d->lb_cnt > 0u) : (d->rx_cnt > 0u)) && (d->ier & 0x01u);
    t_bool tx_hit = (d->thre_pending != 0u) && (d->ier & 0x02u);
    ultra5_set_irq(ino, (rx_hit || tx_hit) ? TRUE : FALSE);
}

static void su_dev_push_rx(SU_DEV *d, uint8 b, uint32 ino)
{
    if (d->rx_cnt < (uint8)sizeof(d->rx_fifo)) {
        d->rx_fifo[d->rx_tail] = b;
        d->rx_tail = (uint8)((d->rx_tail + 1u) & 63u);
        d->rx_cnt++;
    }
    su_dev_update_irq(d, ino);
}

static uint8 su_dev_pop_rx(SU_DEV *d, uint32 ino)
{
    uint8 b = 0u;
    if (d->rx_cnt > 0u) {
        b = d->rx_fifo[d->rx_head];
        d->rx_head = (uint8)((d->rx_head + 1u) & 63u);
        d->rx_cnt--;
    }
    su_dev_update_irq(d, ino);
    return b;
}

void ultra5_kbd_event(uint8 sun_code, t_bool down)
{
    uint8 b = (uint8)((sun_code & 0x7Fu) | (down ? 0x00u : 0x80u));
    su_dev_push_rx(&su_kbd, b, U5_INO_SU_KBD);
}

void ultra5_mse_event(int32 dx, int32 dy, uint8 buttons)
{
    /* Mouse Systems 5-byte packet: active-low L=bit2, M=bit1, R=bit0 */
    int8 sx = (dx < -127) ? -127 : ((dx > 127) ? 127 : (int8)dx);
    int8 sy = (dy < -127) ? -127 : ((dy > 127) ? 127 : (int8)dy);
    uint8 hdr = (uint8)(0x80u | ((~buttons) & 0x07u));
    su_dev_push_rx(&su_mse, hdr, U5_INO_SU_MSE);
    su_dev_push_rx(&su_mse, (uint8)sx, U5_INO_SU_MSE);
    su_dev_push_rx(&su_mse, (uint8)sy, U5_INO_SU_MSE);
    su_dev_push_rx(&su_mse, 0u, U5_INO_SU_MSE);
    su_dev_push_rx(&su_mse, 0u, U5_INO_SU_MSE);
}

/*
 * EBus2 DMA controller (PCIO 108e:1000, BAR0 + 0x700000..0x703FFF, 4 channels):
 *   +0x00: DCSR (Control/Status)
 *   +0x04: DACR (Address)
 *   +0x08: DBCR (Byte Count)
 * Clean-room minimal register model per Sun PCIO/EBus2 architecture.
 */
static struct {
    uint32 dcsr;
    uint32 dacr;
    uint32 dbcr;
    uint32 next_dacr;
    uint32 next_dbcr;
} ebus_dma[4];

#include "ultra5_cs4231.inc"

/*
 * NS87317 / PC87317 SuperIO minimal register stubs:
 *   - IEEE 1284 parallel port (ecpp0)
 *   - Intel 82077AA-compatible floppy controller (fd0, 3.5" 1.44 MB)
 *   - SuperIO configuration index/data (SID = 0xCF)
 */
static struct {
    uint8 data, dsr, dcr, epp_addr, epp_data, ecr;
} ecpp_st;

static struct {
    uint8 dor, tdr, msr, fifo, dir, ccr;
} fd_st = { 0x00u, 0x00u, 0x80u, 0x00u, 0x00u, 0x00u };

static struct {
    uint8 idx;
    uint8 cfg[256];
} sio_st;

static uint8 se_gis(void)
{
    return (uint8)(((se_isr0[1] & ~se_imr0[1]) ? 0x01u : 0u) | /* ISB0 */
                   ((se_isr1[1] & ~se_imr1[1]) ? 0x02u : 0u) | /* ISB1 */
                   ((se_isr0[0] & ~se_imr0[0]) ? 0x04u : 0u) | /* ISA0 */
                   ((se_isr1[0] & ~se_imr1[0]) ? 0x08u : 0u)); /* ISA1 */
}

static void se_update_irq(void)
{
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    extern void sbus_zs_update_irq(void);
    sbus_zs_update_irq();
#else
    ultra5_set_irq(U5_INO_SE, (se_gis() != 0u) ? TRUE : FALSE);
#endif
}

static void se_push_rx(uint8 c)
{
    se_note_activity();
    if (se_rx_cnt < 64u) {
        se_rx_fifo[se_rx_tail] = c;
        se_rx_tail = (se_rx_tail + 1u) & 63u;
        se_rx_cnt++;
        if (se_imr0[0] != 0xFFu)
            se_rx_seen = TRUE;
        se_isr0[0] |= 0x80u; /* TCD */
        {
            if (u5_tr_se)
                fprintf(stderr, "[IO] SE RX c=0x%02x cnt=%u gis=0x%x imr0=0x%02x imr43=0x%llx icr43=0x%llx\n",
                        c, se_rx_cnt, se_gis(), se_imr0[0],
                        (unsigned long long)sabre.imr[U5_INO_SE],
                        (unsigned long long)sabre.icr[U5_INO_SE]);
        }
        se_update_irq();
    }
}

static uint8 se_pop_rx(void)
{
    uint8 c = 0;
    if (se_rx_cnt > 0u) {
        c = se_rx_fifo[se_rx_head];
        se_rx_head = (se_rx_head + 1u) & 63u;
        se_rx_cnt--;
    }
    if (se_rx_cnt == 0u) {
        se_isr0[0] &= ~0x81u;
        se_update_irq();
    }
    return c;
}

#include "ultra5_sbus.inc"

void ultra5_se_inject_rx(uint8 c)
{
    se_push_rx(c);
}

static t_stat se_svc(UNIT *uptr)
{
    if (ultra5_periph_sleep_enabled()) {
        int burst;
        for (burst = 0; burst < 16 && se_rx_cnt < 48u; burst++) {
            int32 c = sim_poll_kbd();
            if (c == SCPE_STOP)
                return SCPE_STOP;
            if (c <= 0)
                break;
            se_push_rx((uint8)(c & 0xFF));
        }
        {
            uint32 now = sim_os_msec();
            t_bool active = ((uint32)(now - se_last_active_ms) < SE_IDLE_HOLD_MS) || (se_rx_cnt > 0u);
            uint32 next_us = active ? SE_ACTIVE_US : SE_IDLE_US;
            if (active == se_is_idle) {
                se_is_idle = !active;
                if (ultra5_sleep_trace_enabled())
                    fprintf(stderr, "[SLEEP] SE %s -> %s (%uus)\n",
                            se_is_idle ? "active" : "idle",
                            se_is_idle ? "idle" : "active", next_us);
            }
            sim_activate_after(uptr, next_us);
        }
        return SCPE_OK;
    }
    {
        int32 c = sim_poll_kbd();
        if (c == SCPE_STOP)
            return SCPE_STOP;
        if (c > 0)
            se_push_rx((uint8)(c & 0xFF));
        sim_activate(uptr, uptr->wait);
        return SCPE_OK;
    }
}

static uint32 se_trace_cnt = 0;
static uint32 se_empty_poll_streak = 0;

static t_stat se_reset(DEVICE *dptr)
{
    (void)dptr;
    se_rx_head = se_rx_tail = se_rx_cnt = 0;
    se_rx_status_phase = FALSE;
    memset(se_isr0, 0, sizeof(se_isr0));
    memset(se_isr1, 0, sizeof(se_isr1));
    memset(se_regs, 0, sizeof(se_regs));
    se_imr0[0] = se_imr0[1] = se_imr1[0] = se_imr1[1] = 0xFFu;
    se_trace_cnt = 0;
    se_empty_poll_streak = 0;
    se_rx_seen = FALSE;
    memset(&su_uart, 0, sizeof(su_uart));
    su_uart.lsr = 0x60u;
    memset(&su1_uart, 0, sizeof(su1_uart));
    su1_uart.lsr = 0x60u;
    memset(&su_kbd, 0, sizeof(su_kbd));
    su_kbd.lsr = 0x60u;
    su_kbd.msr = 0xB0u; /* DCD|DSR|CTS asserted */
    memset(&su_mse, 0, sizeof(su_mse));
    su_mse.lsr = 0x60u;
    su_mse.msr = 0xB0u; /* DCD|DSR|CTS asserted */
    ultra5_set_irq(U5_INO_SU_KBD, FALSE);
    ultra5_set_irq(U5_INO_SU_MSE, FALSE);
    cs4231_reset();
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    sbus_zs_reset();
#endif
    se_last_active_ms = sim_os_msec();
    se_is_idle = FALSE;
    if (ultra5_periph_sleep_enabled())
        sim_activate_after_abs(&se_unit, SE_ACTIVE_US);
    else
        sim_activate(&se_unit, se_unit.wait);
    return SCPE_OK;
}

static uint8 se_read(uint32 off)
{
    int ch = (off >= 0x40u) ? 1 : 0;
    uint32 reg = off & 0x3Fu;
    /*
     * Per [SAB82532] Sec. 3.3.15 (RFC, offset 0x28; 0x27 is DAFO), bit 4
     * (RFDF) = 0 stores data bytes only in RFIFO (Solaris se and Linux sunsab
     * write RFC=0x4C); bit 4 (RFDF) = 1 stores (data, status) pairs (OpenBSD
     * and NetBSD sab write RFC=0x5C). Previously this checked offset 0x27
     * (DAFO), so Linux writing DAFO=0x10 falsely enabled (data, status) pairs
     * and injected spurious NUL bytes after every typed character.
     */
    t_bool rfdf_pair = (se_regs[ch][0x28] & 0x10u) != 0u;
    uint8 res;
    if (reg < 0x20u) {
        if (ch == 0 && rfdf_pair) {
            if (!se_rx_status_phase) {
                res = se_pop_rx();
                se_rx_status_phase = TRUE;
            } else {
                res = 0x00u; /* clean status */
                se_rx_status_phase = FALSE;
            }
        } else {
            res = (ch == 0) ? se_pop_rx() : 0u;
        }
    } else {
        switch (reg) {
        case 0x20:
            if (ch == 0 && se_rx_cnt == 0u && !se_rx_status_phase) {
                if (sparc_cpu.idle_enabled && ++se_empty_poll_streak >= 65536u) {
                    se_empty_poll_streak = 0u;
                    if (sim_poll_kbd() == SCPE_OK)
                        sparc_cpu.idle_uart_poll = TRUE;
                }
            } else if (ch == 0) {
                se_empty_poll_streak = 0u;
            }
            res = (uint8)(0x42u | ((ch == 0 && (se_rx_cnt > 0u || se_rx_status_phase)) ? 0x20u : 0x00u));
            break; /* STAR: XFW | CTS | RFNE */
        case 0x21: res = 0u; break; /* RSTA */
        case 0x2A:
            if (ch == 0) {
                uint32 n = rfdf_pair ? (se_rx_cnt * 2u + (se_rx_status_phase ? 1u : 0u)) : se_rx_cnt;
                if (n >= 32u) n = 30u;
                res = (uint8)(n & 0x1Fu);
            } else {
                res = 0u;
            }
            break; /* RBCL */
        case 0x2B: res = 0u; break; /* RBCH */
        case 0x34: res = 0x02u; break; /* VSTR: ESCC2 v3.2, CD=0 (Carrier Present) */
        case 0x38: res = se_gis(); break; /* GIS */
        case 0x3A: { uint8 v = se_isr0[ch]; se_isr0[ch] = 0; se_update_irq(); res = v; break; } /* ISR0 */
        case 0x3B: { uint8 v = se_isr1[ch]; se_isr1[ch] = 0; se_update_irq(); res = v; break; } /* ISR1 */
        case 0x3C: res = (uint8)(se_regs[0][0x3C] & ~0x0Cu); break; /* PVR (shared, active-low DSR) */
        case 0x3D: res = 0u; break; /* PIS */
        default:   res = se_regs[ch][reg]; break;
        }
    }
    if (reg != 0x20u && reg != 0x35u && se_trace_cnt < 400u) {
        if (u5_tr_se && ((u5_tr_se == 2 && se_rx_seen) || (u5_tr_se == 1) || (u5_tr_se == 3 && reg >= 0x20u))) {
            se_trace_cnt++;
            fprintf(stderr, "[IO] SE R off=0x%02x -> 0x%02x\n", off, res);
        }
    }
    return res;
}

static void se_write(uint32 off, uint8 val)
{
    int ch = (off >= 0x40u) ? 1 : 0;
    uint32 reg = off & 0x3Fu;
    if (reg != 0x35u && se_trace_cnt < 400u) {
        if (u5_tr_se && ((u5_tr_se == 2 && se_rx_seen) || (u5_tr_se == 1) || (u5_tr_se == 3 && reg >= 0x20u))) {
            se_trace_cnt++;
            fprintf(stderr, "[IO] SE W off=0x%02x val=0x%02x\n", off, val);
        }
    }
    if (reg < 0x20u) { /* XFIFO */
        if (ch == 0) {
            se_note_activity();
            sim_putchar(val);
        }
        return;
    }
    switch (reg) {
    case 0x20: /* CMDR */
        if (val & 0x80u) { /* RMC */
            se_rx_status_phase = FALSE;
            if (ch == 0 && se_rx_cnt > 0u)
                se_isr0[0] |= 0x80u; /* TCD */
        }
        if (val & 0x40u) {
            if (ch == 0) {
                se_rx_head = se_rx_tail = se_rx_cnt = 0;
                se_rx_status_phase = FALSE;
            }
            se_isr0[ch] &= ~0x83u;
        }
        if (val & 0x08u) /* XTF */
            se_isr1[ch] |= 0x21u; /* ALLS | XPR */
        if (val & 0x01u) /* XRES */
            se_isr1[ch] |= 0x01u; /* XPR */
        se_update_irq();
        break;
    case 0x35: /* TIC: Transmit Immediate Character (used by NetBSD sabtty_cnputc) */
        if (ch == 0) {
            se_note_activity();
            sim_putchar(val);
        }
        se_isr1[ch] |= 0x20u; /* ALLS */
        se_update_irq();
        break;
    case 0x3A: se_imr0[ch] = val; se_update_irq(); break; /* IMR0 */
    case 0x3B: { /* IMR1 */
        /* NetBSD sabtty_start() unmasks XPR (bit 0: 1->0) without writing
         * XFIFO/CMDR directly, expecting an XPR interrupt whenever the TX pool
         * is ready; without this, serial output stalls after boot/init. */
        uint8 prev = se_imr1[ch];
        se_imr1[ch] = val;
        if ((prev & 0x01u) && !(val & 0x01u))
            se_isr1[ch] |= 0x01u;
        se_update_irq();
        break;
    }
    case 0x3C: se_regs[0][0x3C] = val; break; /* PVR (shared) */
    default:   se_regs[ch][reg] = val; break;
    }
}

static uint8 su_lb_pop(uint8 *fifo, uint8 *head, uint8 *cnt)
{
    uint8 ch = 0;
    if (*cnt > 0u) {
        ch = fifo[*head];
        *head = (uint8)((*head + 1u) & 15u);
        (*cnt)--;
    }
    return ch;
}

static uint8 su_read_port(uint32 port_idx, uint32 r)
{
    uint8 is_primary = (port_idx == 0u);
    uint8 lcr = is_primary ? su_uart.lcr : su1_uart.lcr;
    uint8 fcr = is_primary ? su_uart.fcr : su1_uart.fcr;
    uint8 mcr = is_primary ? su_uart.mcr : su1_uart.mcr;
    uint8 iir_fifo = (fcr & 0x01u) ? 0xC0u : 0x00u; /* NS16550A: FIFO enabled -> IIR[7:6]=11 */
    uint8 msr;
    r &= 7u;
    if ((lcr & 0x80u) && r <= 1u) {
        if (is_primary) return (r == 0u) ? su_uart.dll : su_uart.dlm;
        return (r == 0u) ? su1_uart.dll : su1_uart.dlm;
    }
    if (mcr & 0x10u) {
        /* Loopback mode (NS16550D MCR[4]): OUT2->DCD, OUT1->RI, DTR->DSR, RTS->CTS */
        msr = (uint8)(((mcr & 0x08u) ? 0x80u : 0u) |
                      ((mcr & 0x04u) ? 0x40u : 0u) |
                      ((mcr & 0x01u) ? 0x20u : 0u) |
                      ((mcr & 0x02u) ? 0x10u : 0u));
    } else {
        msr = is_primary ? su_uart.msr : su1_uart.msr;
    }
    if (is_primary) {
        uint8 rx_ready = (mcr & 0x10u) ? (su_uart.lb_cnt > 0u) : (se_rx_cnt > 0u);
        switch (r) {
        case 0: return (mcr & 0x10u) ? su_lb_pop(su_uart.lb_fifo, &su_uart.lb_head, &su_uart.lb_cnt) : se_pop_rx();
        case 1: return su_uart.ier;
        case 2: return (uint8)(iir_fifo | (rx_ready ? 0x04u : 0x01u));
        case 3: return su_uart.lcr;
        case 4: return su_uart.mcr;
        case 5: return (uint8)(0x60u | (rx_ready ? 1u : 0u));
        case 6: return msr;
        case 7: return su_uart.scr;
        default: return 0;
        }
    }
    {
        uint8 rx_ready = (mcr & 0x10u) ? (su1_uart.lb_cnt > 0u) : 0u;
        switch (r) {
        case 0: return (mcr & 0x10u) ? su_lb_pop(su1_uart.lb_fifo, &su1_uart.lb_head, &su1_uart.lb_cnt) : 0u;
        case 1: return su1_uart.ier;
        case 2: return (uint8)(iir_fifo | (rx_ready ? 0x04u : 0x01u));
        case 3: return su1_uart.lcr;
        case 4: return su1_uart.mcr;
        case 5: return (uint8)(0x60u | (rx_ready ? 1u : 0u));
        case 6: return msr;
        case 7: return su1_uart.scr;
        default: return 0;
        }
    }
}

static uint8 su_read(uint32 r) { return su_read_port(0u, r); }

static void su_lb_push(uint8 *fifo, uint8 *head, uint8 *tail, uint8 *cnt, uint8 fcr, uint8 val)
{
    /*
     * NS16550A loopback RX FIFO (MCR[4]=1): OpenBSD 8.0 com_probe_fifo() writes
     * 256 bytes (0x00..0xFF) in loopback mode with FCR[0]=1 and counts RBR reads
     * to determine FIFO depth. Without a 16-byte loopback FIFO, all 256 bytes
     * leak onto console output and com0 reports "probed fifo depth: 0 bytes".
     */
    if (fcr & 0x01u) {
        if (*cnt < 16u) {
            fifo[*tail] = val;
            *tail = (uint8)((*tail + 1u) & 15u);
            (*cnt)++;
        }
    } else {
        fifo[0] = val;
        *head = 0u;
        *tail = 1u;
        *cnt = 1u;
    }
}

static void su_write_port(uint32 port_idx, uint32 r, uint8 val)
{
    r &= 7u;
    if (port_idx == 0u) {
        if ((su_uart.lcr & 0x80u) && r <= 1u) {
            if (r == 0u) su_uart.dll = val;
            else su_uart.dlm = val;
            return;
        }
        switch (r) {
        case 0:
            if (su_uart.mcr & 0x10u)
                su_lb_push(su_uart.lb_fifo, &su_uart.lb_head, &su_uart.lb_tail, &su_uart.lb_cnt, su_uart.fcr, val);
            else {
                se_note_activity();
                sim_putchar(val);
            }
            break;
        case 1: su_uart.ier = val; break;
        case 2:
            if ((val & 0x02u) || ((val ^ su_uart.fcr) & 0x01u))
                su_uart.lb_head = su_uart.lb_tail = su_uart.lb_cnt = 0u;
            su_uart.fcr = val;
            break;
        case 3: su_uart.lcr = val; break;
        case 4: su_uart.mcr = val; break;
        case 7: su_uart.scr = val; break;
        default: break;
        }
        return;
    }
    if ((su1_uart.lcr & 0x80u) && r <= 1u) {
        if (r == 0u) su1_uart.dll = val;
        else su1_uart.dlm = val;
        return;
    }
    switch (r) {
    case 0:
        if (su1_uart.mcr & 0x10u)
            su_lb_push(su1_uart.lb_fifo, &su1_uart.lb_head, &su1_uart.lb_tail, &su1_uart.lb_cnt, su1_uart.fcr, val);
        break; /* secondary UART (ttyb) sink when unattached */
    case 1: su1_uart.ier = val; break;
    case 2:
        if ((val & 0x02u) || ((val ^ su1_uart.fcr) & 0x01u))
            su1_uart.lb_head = su1_uart.lb_tail = su1_uart.lb_cnt = 0u;
        su1_uart.fcr = val;
        break;
    case 3: su1_uart.lcr = val; break;
    case 4: su1_uart.mcr = val; break;
    case 7: su1_uart.scr = val; break;
    default: break;
    }
}

static void su_write(uint32 r, uint8 val) { su_write_port(0u, r, val); }

static uint8 su_dev_read(SU_DEV *d, uint32 r, uint32 ino)
{
    uint8 iir_fifo = (d->fcr & 0x01u) ? 0xC0u : 0x00u;
    uint8 rx_ready;
    r &= 7u;
    if ((d->lcr & 0x80u) && r <= 1u)
        return (r == 0u) ? d->dll : d->dlm;
    rx_ready = (d->mcr & 0x10u) ? (d->lb_cnt > 0u) : (d->rx_cnt > 0u);
    switch (r) {
    case 0:
        if (d->mcr & 0x10u) {
            uint8 v = su_lb_pop(d->lb_fifo, &d->lb_head, &d->lb_cnt);
            su_dev_update_irq(d, ino);
            return v;
        }
        return su_dev_pop_rx(d, ino);
    case 1: return d->ier;
    case 2:
        if (rx_ready && (d->ier & 0x01u))
            return (uint8)(iir_fifo | 0x04u);
        if (d->thre_pending && (d->ier & 0x02u)) {
            d->thre_pending = 0u;
            su_dev_update_irq(d, ino);
            return (uint8)(iir_fifo | 0x02u);
        }
        return (uint8)(iir_fifo | 0x01u);
    case 3: return d->lcr;
    case 4: return d->mcr;
    case 5: return (uint8)(0x60u | (rx_ready ? 0x01u : 0x00u));
    case 6:
        if (d->mcr & 0x10u) {
            return (uint8)(((d->mcr & 0x08u) ? 0x80u : 0u) |
                           ((d->mcr & 0x04u) ? 0x40u : 0u) |
                           ((d->mcr & 0x01u) ? 0x20u : 0u) |
                           ((d->mcr & 0x02u) ? 0x10u : 0u));
        }
        return d->msr;
    case 7: return d->scr;
    default: return 0u;
    }
}

static void su_dev_write(SU_DEV *d, uint32 r, uint8 val, t_bool is_kbd, uint32 ino)
{
    r &= 7u;
    if ((d->lcr & 0x80u) && r <= 1u) {
        if (r == 0u) d->dll = val;
        else d->dlm = val;
        return;
    }
    switch (r) {
    case 0:
        if (d->mcr & 0x10u) {
            su_lb_push(d->lb_fifo, &d->lb_head, &d->lb_tail, &d->lb_cnt, d->fcr, val);
        } else if (is_kbd) {
            if (d->tx_expect_arg != 0u) {
                d->tx_expect_arg = 0u;
            } else {
                switch (val) {
                case 0x01u: /* KBD_CMD_RESET */
                    su_dev_push_rx(d, 0xFFu, ino);
                    su_dev_push_rx(d, 0x04u, ino); /* Sun Type 4/5 keyboard ID */
                    su_dev_push_rx(d, 0x7Fu, ino); /* Idle (all keys up) */
                    break;
                case 0x0Fu: /* KBD_CMD_GETLAYOUT */
                    su_dev_push_rx(d, 0xFEu, ino);
                    su_dev_push_rx(d, 0x21u, ino); /* US Type 5 layout */
                    break;
                case 0x0Eu: /* KBD_CMD_SETLED (takes 1 byte arg) */
                    d->tx_expect_arg = 0x0Eu;
                    break;
                default:
                    break;
                }
            }
        }
        d->thre_pending = 1u;
        su_dev_update_irq(d, ino);
        break;
    case 1:
        d->ier = val;
        if (val & 0x02u)
            d->thre_pending = 1u;
        su_dev_update_irq(d, ino);
        break;
    case 2:
        if ((val & 0x02u) || ((val ^ d->fcr) & 0x01u)) {
            d->lb_head = d->lb_tail = d->lb_cnt = 0u;
            d->rx_head = d->rx_tail = d->rx_cnt = 0u;
        }
        d->fcr = val;
        su_dev_update_irq(d, ino);
        break;
    case 3: d->lcr = val; break;
    case 4: d->mcr = val; su_dev_update_irq(d, ino); break;
    case 7: d->scr = val; break;
    default: break;
    }
}

static uint32 ebdma_bswap32(uint32 v)
{
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
           ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
}

static uint32 ebus_dma_read(uint32 off)
{
    uint32 ch = (off >> 13) & 3u;
    uint32 r = off & 0x1FFFu;
    uint32 v = 0u;
    if (r == 0x00u) v = ebus_dma[ch].dcsr;
    else if (r == 0x04u) v = ebus_dma[ch].dacr;
    else if (r == 0x08u) v = ebus_dma[ch].dbcr;
    if (cs4231_trace_enabled())
        fprintf(stderr, "[AUD] ebdma_rd ch=%u r=0x%02x -> 0x%08x\n", ch, r, v);
    /* [PCIO] EBus2 DMA registers are PCI little-endian; sun4u accesses via ASI_PHYS_BYPASS_EC_E_L. */
    return ebdma_bswap32(v);
}

static void ebus_dma_write(uint32 off, uint32 val)
{
    uint32 ch = (off >> 13) & 3u;
    uint32 r = off & 0x1FFFu;
    /* [PCIO] EBus2 DMA registers are PCI little-endian; sun4u accesses via ASI_PHYS_BYPASS_EC_E_L. */
    val = ebdma_bswap32(val);
    if (cs4231_trace_enabled())
        fprintf(stderr, "[AUD] ebdma ch=%u r=0x%02x val=0x%08x (dcsr=0x%08x)\n",
                ch, r, val, ebus_dma[ch].dcsr);
    if (r == 0x00u) {
        if (val & EBDMA_DCSR_RESET) {
            /*
             * [PCIO] STP2003QFP §6.3.1: After DCSR RESET (0x80), bit 2 (0x04,
             * DIS_ERR_PEND / DRAIN) reads 1 when the channel is quiescent;
             * Solaris 9 eb2_reset() polls for (dcsr & 0x04) != 0 up to 100k us.
             */
            ebus_dma[ch].dcsr = EBDMA_DCSR_DRAINING;
            ebus_dma[ch].dacr = 0u;
            ebus_dma[ch].dbcr = 0u;
            ebus_dma[ch].next_dacr = 0u;
            ebus_dma[ch].next_dbcr = 0u;
        } else {
            uint32 cur = ebus_dma[ch].dcsr;
            uint32 w1c = val & (EBDMA_DCSR_TC | EBDMA_DCSR_ERR_PEND);
            uint32 keep = cur & (EBDMA_DCSR_A_LOADED | EBDMA_DCSR_NA_LOADED |
                                 EBDMA_DCSR_TC | EBDMA_DCSR_ERR_PEND |
                                 EBDMA_DCSR_INT_PEND);
            keep &= ~w1c;
            if (w1c & EBDMA_DCSR_TC)
                keep &= ~EBDMA_DCSR_INT_PEND;
            ebus_dma[ch].dcsr = (val & ~(EBDMA_DCSR_A_LOADED | EBDMA_DCSR_NA_LOADED |
                                         EBDMA_DCSR_TC | EBDMA_DCSR_ERR_PEND |
                                         EBDMA_DCSR_INT_PEND)) | keep;
        }
        if (ch == EBDMA_CH_AUDIO_PLAY || ch == EBDMA_CH_AUDIO_REC)
            cs4231_update_irq();
        if (ch == EBDMA_CH_AUDIO_PLAY && ultra5_cs4231_is_active()) {
            cs4231_wake_audio();
            ultra5_m64_wake();
        }
    } else if (r == 0x04u) {
        if ((ebus_dma[ch].dcsr & EBDMA_DCSR_A_LOADED) &&
            (ebus_dma[ch].dcsr & EBDMA_DCSR_EN_NEXT))
            ebus_dma[ch].next_dacr = val;
        else
            ebus_dma[ch].dacr = val;
    } else if (r == 0x08u) {
        if ((ebus_dma[ch].dcsr & EBDMA_DCSR_A_LOADED) &&
            (ebus_dma[ch].dcsr & EBDMA_DCSR_EN_NEXT)) {
            ebus_dma[ch].next_dbcr = val;
            ebus_dma[ch].dcsr |= EBDMA_DCSR_NA_LOADED;
        } else {
            ebus_dma[ch].dbcr = val;
            ebus_dma[ch].dcsr |= EBDMA_DCSR_A_LOADED;
        }
    }
}

static uint8 ecpp_read(uint32 r)
{
    switch (r & 7u) {
    case 0: return ecpp_st.data;
    case 1: return 0xD8u; /* DSR: ready, not busy, no error */
    case 2: return ecpp_st.dcr;
    case 3: return ecpp_st.epp_addr;
    case 4: return ecpp_st.epp_data;
    default: return ecpp_st.ecr;
    }
}

static void ecpp_write(uint32 r, uint8 val)
{
    switch (r & 7u) {
    case 0: ecpp_st.data = val; break;
    case 2: ecpp_st.dcr = val; break;
    case 3: ecpp_st.epp_addr = val; break;
    case 4: ecpp_st.epp_data = val; break;
    default: ecpp_st.ecr = val; break;
    }
}

static uint8 fd_read(uint32 r)
{
    switch (r & 7u) {
    case 2: return fd_st.dor;
    case 3: return fd_st.tdr;
    case 4: return 0x80u; /* MSR: RQM=1, DIO=0 (ready for host command) */
    case 5: return fd_st.fifo;
    case 7: return fd_st.dir;
    default: return 0u;
    }
}

static void fd_write(uint32 r, uint8 val)
{
    switch (r & 7u) {
    case 2: fd_st.dor = val; break;
    case 3: fd_st.tdr = val; break;
    case 5: fd_st.fifo = val; break;
    case 7: fd_st.ccr = val; break;
    default: break;
    }
}

static uint8 sio_read(uint32 r)
{
    if ((r & 1u) == 0u) return sio_st.idx;
    if (sio_st.idx == 0x20u) return 0xCFu; /* PC87317 / NS87317 SID */
    return sio_st.cfg[sio_st.idx];
}

static void sio_write(uint32 r, uint8 val)
{
    if ((r & 1u) == 0u) sio_st.idx = val;
    else sio_st.cfg[sio_st.idx] = val;
}

/* ==================== EBus2 Device ==================== */
static const char *ebus_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_EBUS_DESC;
}

static MTAB ebus_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, SPARC_MACH_EBUS_DESC, NULL, NULL, NULL, NULL, "Display EBus/SBus configuration" },
    { 0 }
};

UNIT ebus_unit = { UDATA(NULL, 0, 0) };
DEVICE ebus_dev = {
    "EBUS", &ebus_unit, NULL, ebus_mod, 1, 16, 24, 1, 16, 8,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &ebus_description
};

/* ==================== CMD646 PCI IDE / ATAPI ==================== */
#define IDE_DATA_MAX (4u * 1024u * 1024u)

static struct {
    uint8  status[2];
    uint8  error[2];
    uint8  feat[2];
    uint8  nsect[2];
    uint8  lba0[2];
    uint8  lba1[2];
    uint8  lba2[2];
    uint8  dev[2];
    uint8  cmd[2];
    uint8 *buf[2];
    uint32 buf_pos[2];
    uint32 buf_len[2];
    uint32 atapi_drq_end[2];
    uint32 atapi_bcl[2];
    t_bool atapi_pkt[2];
    t_bool atapi_data[2];
    t_bool atapi_dma[2];
    t_bool atapi_dma_async[2];
    t_uint64 atapi_dma_lba[2];
    t_bool ch_busy[2];
    uint8  sense_key[2];
    uint8  sense_asc[2];
    uint8  pkt_cmd[2][12];
    uint8  devctl[2];
    uint8  mult_cnt[2];
    t_bool pio_write[2];
    t_uint64 write_lba[2];
    uint32 write_cnt[2];
    uint8  bm_cmd[2];
    uint8  bm_stat[2];
    uint32 bm_prdt[2];
    t_bool irq_line[2];
} ide_ch;

typedef struct IDE_DMA_CTX {
    int      ch;
    int      unit;
    t_bool   to_mem;
    uint32   prdt;
    t_bool   is_atapi;
    uint32   total_bytes;
} IDE_DMA_CTX;

static IDE_DMA_CTX    ide_dma_ctx[2];
static SIMH_IDE_DRIVE ide_drives[4];
static SIMH_IDE_PRESET ide_presets[4] = {
    SIMH_IDE_SUN_ATA_8G, SIMH_IDE_SUN_ATA_8G,
    SIMH_IDE_SUN_ATAPI_32X, SIMH_IDE_SUN_ATA_8G
};
static t_bool         ide_preset_set[4] = { FALSE, FALSE, FALSE, FALSE };
static t_bool         ide_blkio_ready = FALSE;
static uint8         *ide_buf_mem[2] = { NULL, NULL };
/* PIO / IDENTIFY / large-ATAPI scratch buffers allocated per-channel in ide_buf_mem[] (IDE_DATA_MAX). */

static t_stat ide_reset(DEVICE *dptr);
static t_stat ide_attach(UNIT *uptr, CONST char *cptr);
static t_stat ide_detach(UNIT *uptr);

static void ide_blkio_wake_cb(void *ctx)
{
    (void)ctx;
    sparc_vcpu_wake(&sparc_cpu);
}

static void ide_ensure_blkio(void)
{
    if (!ide_blkio_ready) {
        const char *env = getenv("SPARC_SYNC_DMA");
        uint32 i;
        (void)simh_blkio_init(SIMH_BLKIO_MAX_WORKERS);
        if (env && env[0] && env[0] != '0')
            simh_blkio_set_sync_mode(true);
        simh_blkio_set_notify_cb(ide_blkio_wake_cb, NULL);
        for (i = 0u; i < 4u; i++) {
            if (!ide_drives[i].present)
                ide_drives[i].blk_id = SIMH_BLKIO_INVALID_ID;
        }
        ide_blkio_ready = TRUE;
    }
}

typedef struct IDE_UFILE_CTX {
    UNIT *uptr;
} IDE_UFILE_CTX;

#if SPARC_HAS_PTHREAD
static pthread_mutex_t ide_ufile_lock = PTHREAD_MUTEX_INITIALIZER;
#define UFILE_LOCK()   pthread_mutex_lock(&ide_ufile_lock)
#define UFILE_UNLOCK() pthread_mutex_unlock(&ide_ufile_lock)
#else
#define UFILE_LOCK()   do { } while (0)
#define UFILE_UNLOCK() do { } while (0)
#endif

static int ufile_read(void *ctx, uint64_t offset, uint32_t len, uint8_t *buf)
{
    IDE_UFILE_CTX *uc = (IDE_UFILE_CTX *)ctx;
    int rc = 0;
    if (!uc || !uc->uptr || !uc->uptr->fileref)
        return -EBADF;
    UFILE_LOCK();
    if (fseeko(uc->uptr->fileref, (off_t)offset, SEEK_SET) != 0 ||
        fread(buf, 1u, len, uc->uptr->fileref) != len)
        rc = -EIO;
    UFILE_UNLOCK();
    return rc;
}

static int ufile_write(void *ctx, uint64_t offset, uint32_t len, const uint8_t *buf)
{
    IDE_UFILE_CTX *uc = (IDE_UFILE_CTX *)ctx;
    int rc = 0;
    if (!uc || !uc->uptr || !uc->uptr->fileref)
        return -EBADF;
    if (uc->uptr->flags & UNIT_RO)
        return -EROFS;
    UFILE_LOCK();
    if (fseeko(uc->uptr->fileref, (off_t)offset, SEEK_SET) != 0 ||
        fwrite(buf, 1u, len, uc->uptr->fileref) != len)
        rc = -EIO;
    UFILE_UNLOCK();
    return rc;
}

static int ufile_flush(void *ctx)
{
    IDE_UFILE_CTX *uc = (IDE_UFILE_CTX *)ctx;
    if (!uc || !uc->uptr)
        return -EBADF;
    UFILE_LOCK();
    if (uc->uptr->io_flush)
        uc->uptr->io_flush(uc->uptr);
    UFILE_UNLOCK();
    return 0;
}

static uint64_t ufile_cap(void *ctx)
{
    IDE_UFILE_CTX *uc = (IDE_UFILE_CTX *)ctx;
    return (uc && uc->uptr) ? ((uint64_t)uc->uptr->capac * 512ULL) : 0ULL;
}

static void ufile_close(void *ctx)
{
    free(ctx);
}

static const SIMH_BLKIO_OPS ide_ufile_ops = {
    ufile_read, ufile_write, ufile_flush, ufile_cap, ufile_close
};

UNIT ide_units[4] = {
    { UDATA(NULL, UNIT_FIX | UNIT_ATTABLE | UNIT_DISABLE, 0) },
    { UDATA(NULL, UNIT_FIX | UNIT_ATTABLE | UNIT_DISABLE, 0) },
    { UDATA(NULL, UNIT_FIX | UNIT_ATTABLE | UNIT_ROABLE | UNIT_DISABLE, 0) },
    { UDATA(NULL, UNIT_FIX | UNIT_ATTABLE | UNIT_DISABLE, 0) }
};

static const char *ide_description(DEVICE *dptr)
{
    (void)dptr;
    return SPARC_MACH_STOR_DESC;
}

static t_stat ide_boot(int32 unitno, DEVICE *dptr)
{
    (void)dptr;
    return ultra5_prom_boot_device(unitno);
}

static void ide_apply_drive_identity(int unit, uint32_t blk_id, UNIT *uptr)
{
    t_bool ro = ((uptr->flags & UNIT_RO) != 0) || (unit == 2);
    t_bool is_atapi = (unit == 2);
    if (ide_preset_set[unit]) {
        const SIMH_IDE_PRESET_INFO *info = simh_proto_ide_preset_info(ide_presets[unit]);
        if (info) {
            char serial[21];
            simh_proto_ide_format_serial(serial, sizeof(serial), "SP",
                                         (uint32_t)(unit / 2), (uint32_t)(unit % 2),
                                         (uint32_t)ide_presets[unit]);
            simh_proto_ide_init_drive(&ide_drives[unit], blk_id, is_atapi ? true : false,
                                      ro ? true : false, (uint64_t)uptr->capac,
                                      info->model, serial, info->firmware);
            return;
        }
    }
    simh_proto_ide_init_drive(&ide_drives[unit], blk_id, is_atapi ? true : false,
                              ro ? true : false, (uint64_t)uptr->capac,
                              is_atapi ? "SUN     CD-ROM XM-6201TA" : "SUN     SIMH ULTRA5 DISK",
                              "SIMH0000000000000001", "1.0");
}

static t_stat ide_set_model(UNIT *uptr, int32 val, CONST char *cptr, void *desc)
{
    int unit = (int)(uptr - ide_units);
    SIMH_IDE_PRESET preset;
    const SIMH_IDE_PRESET_INFO *info;
    (void)val; (void)desc;
    if (unit < 0 || unit >= 4 || !cptr || !simh_proto_ide_preset_by_name(cptr, &preset))
        return SCPE_ARG;
    info = simh_proto_ide_preset_info(preset);
    if (!info || (info->is_atapi ? 1 : 0) != ((unit == 2) ? 1 : 0))
        return SCPE_ARG;
    ide_presets[unit] = preset;
    ide_preset_set[unit] = TRUE;
    if (ide_drives[unit].present) {
        ide_apply_drive_identity(unit, ide_drives[unit].blk_id, uptr);
        ultra5_prom_refresh_sram();
    }
    return SCPE_OK;
}

static t_stat ide_show_model(FILE *st, UNIT *uptr, int32 val, CONST void *desc)
{
    int unit = (int)(uptr - ide_units);
    (void)val; (void)desc;
    if (unit < 0 || unit >= 4)
        return SCPE_ARG;
    if (ide_preset_set[unit]) {
        const SIMH_IDE_PRESET_INFO *info = simh_proto_ide_preset_info(ide_presets[unit]);
        if (info) {
            fprintf(st, "model=%s", info->model);
            return SCPE_OK;
        }
    }
    fprintf(st, "model=%s (default)", (unit == 2) ? "CD-ROM XM-6201TA" : "SIMH ULTRA5 DISK");
    return SCPE_OK;
}

static MTAB ide_mod[] = {
    { MTAB_XTD | MTAB_VDV, 0, SPARC_MACH_STOR_DESC, NULL, NULL, NULL, NULL, "Display storage controller configuration" },
    { MTAB_XTD | MTAB_VUN | MTAB_VALR | MTAB_NC, 0, "MODEL", "MODEL", &ide_set_model, &ide_show_model, NULL, "Set EIDE/ATAPI identity preset (FB-030)" },
    { 0 }
};

DEVICE ide_dev = {
    "IDE", ide_units, NULL, ide_mod,
    4, 16, 32, 1, 16, 8,
    NULL, NULL, &ide_reset,
    &ide_boot, &ide_attach, &ide_detach, NULL, 0, 0, NULL,
    NULL, NULL, NULL, NULL, NULL, &ide_description
};

static void ide_drain_channel(int ch);

static void ide_bind_unit_blkio(int unit, UNIT *uptr)
{
    uint64_t sz_bytes = (uint64_t)uptr->capac * 512ULL;
    uint32_t blk_id = SIMH_BLKIO_INVALID_ID;
    t_bool ro = ((uptr->flags & UNIT_RO) != 0) || (unit == 2);
    t_bool is_atapi = (unit == 2);
    bool is_zblk = false;
    int fd;

    ide_ensure_blkio();
    if (ide_drives[unit].present && ide_drives[unit].blk_id != SIMH_BLKIO_INVALID_ID) {
        simh_blkio_close(ide_drives[unit].blk_id);
        ide_drives[unit].blk_id = SIMH_BLKIO_INVALID_ID;
        ide_drives[unit].present = false;
    }
    fd = uptr->fileref ? fileno(uptr->fileref) : -1;
    if (fd >= 0 && simh_zblk_open_auto_fd(fd, sz_bytes, false, ro ? true : false, &blk_id, &is_zblk) == 0) {
        /* Preferred fast path: SIMH-ZBLK sparse compressed container or stateless dup()'d raw FD. */
        if (is_zblk) {
            uint64_t vcap = simh_blkio_get_capacity(blk_id);
            uptr->capac = (uint32)(vcap / 512ULL);
        }
    } else if (uptr->fileref) {
        IDE_UFILE_CTX *uc = (IDE_UFILE_CTX *)calloc(1u, sizeof(*uc));
        if (uc) {
            uc->uptr = uptr;
            if (simh_blkio_open_custom(&ide_ufile_ops, uc, ro ? true : false, &blk_id) != 0)
                free(uc);
        }
    }
    ide_apply_drive_identity(unit, blk_id, uptr);
}

static t_stat ide_attach(UNIT *uptr, CONST char *cptr)
{
    int unit = (int)(uptr - ide_units);
    t_stat st;
    if (unit < 0 || unit >= 4)
        return SCPE_IERR;
    ide_drain_channel(unit / 2);
    if (ide_drives[unit].present && ide_drives[unit].blk_id != SIMH_BLKIO_INVALID_ID) {
        simh_blkio_close(ide_drives[unit].blk_id);
        ide_drives[unit].blk_id = SIMH_BLKIO_INVALID_ID;
        ide_drives[unit].present = false;
    }
    st = attach_unit(uptr, cptr);
    if (st == SCPE_OK && uptr->fileref && fseeko(uptr->fileref, 0, SEEK_END) == 0) {
        int64_t sz = (int64_t)ftello(uptr->fileref);
        uptr->capac = (sz > 0) ? (uint32)((uint64_t)sz / 512ULL) : 0u;
        (void)fseeko(uptr->fileref, 0, SEEK_SET);
        ide_bind_unit_blkio(unit, uptr);
        ultra5_prom_refresh_sram();
    }
    return st;
}

static t_stat ide_detach(UNIT *uptr)
{
    int unit = (int)(uptr - ide_units);
    if (unit >= 0 && unit < 4) {
        ide_drain_channel(unit / 2);
        if (ide_drives[unit].present && ide_drives[unit].blk_id != SIMH_BLKIO_INVALID_ID) {
            simh_blkio_close(ide_drives[unit].blk_id);
            ide_drives[unit].blk_id = SIMH_BLKIO_INVALID_ID;
            ide_drives[unit].present = false;
        }
    }
    return detach_unit(uptr);
}

static t_stat ide_reset(DEVICE *dptr)
{
    int i;
    (void)dptr;
    ultra5_io_quiesce();
    ide_ensure_blkio();
    u5_atapi_trace_cnt = 0;
    memset(&ide_ch, 0, sizeof(ide_ch));
    memset(ide_dma_ctx, 0, sizeof(ide_dma_ctx));
    for (i = 0; i < 4; i++) {
        if ((ide_units[i].flags & UNIT_ATT) && ide_units[i].fileref && !ide_drives[i].present)
            ide_bind_unit_blkio(i, &ide_units[i]);
    }
    {
        int ch;
        for (ch = 0; ch < 2; ch++) {
            if (!ide_buf_mem[ch])
                ide_buf_mem[ch] = (uint8 *)calloc(1u, IDE_DATA_MAX);
            else
                memset(ide_buf_mem[ch], 0, IDE_DATA_MAX);
            ide_ch.buf[ch] = ide_buf_mem[ch];
        }
    }
    ide_ch.status[0] = 0x50;
    /*
     * Idle ATAPI devices report DRDY|DSC (0x50) when probed long after power-on;
     * only the post-SRST/DEVICE RESET status is 0x00 (ATA/ATAPI-4 9.1, kept below
     * in the SRST paths). OS QUIRK (NetBSD 11 sparc64 pciide): wdcprobe1() treats
     * a status of exactly 0x00 as "no drive" (WDC_CAPABILITY_ZERO_ABSENT), so
     * reporting 0x00 at kernel probe time hides cd0 and leaves NetBSD with no
     * root device.
     */
    ide_ch.status[1] = 0x50;
    ide_ch.nsect[1] = 0x01;
    ide_ch.lba0[1] = 0x01;
    ide_ch.lba1[1] = 0x14;
    ide_ch.lba2[1] = 0xEB;
    ide_ch.error[1] = 0x01;
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
    sbus_esp_reset();
#endif
    return SCPE_OK;
}

t_bool ultra5_ide_is_attached(int unit)
{
    return (unit >= 0 && unit < 4 && (ide_units[unit].flags & UNIT_ATT) != 0);
}

t_bool ultra5_ide_is_cdrom(int unit)
{
    return (unit == 2);
}

uint32 ultra5_ide_sector_count(int unit)
{
    if (!ultra5_ide_is_attached(unit))
        return 0u;
    return (uint32)ide_units[unit].capac;
}

t_bool ultra5_ide_read_sectors(int unit, t_uint64 lba, uint32 count, uint8 *buf)
{
    if (unit < 0 || unit >= 4 || !ide_drives[unit].present)
        return FALSE;
    return simh_proto_ide_read_sync(&ide_drives[unit], (uint64_t)lba, count, buf) == 0;
}

t_bool ultra5_ide_write_sectors(int unit, t_uint64 lba, uint32 count, const uint8 *buf)
{
    if (unit < 0 || unit >= 4 || unit == 2 || !ide_drives[unit].present)
        return FALSE;
    return simh_proto_ide_write_sync(&ide_drives[unit], (uint64_t)lba, count, buf) == 0;
}

static void ide_build_identify(int ch, int drv, t_bool atapi)
{
    int unit = ch * 2 + drv;
    uint8 *b;
    (void)atapi;
    if (!ide_buf_mem[ch])
        ide_buf_mem[ch] = (uint8 *)calloc(1u, IDE_DATA_MAX);
    ide_ch.buf[ch] = ide_buf_mem[ch];
    b = ide_ch.buf[ch];
    if (!b)
        return;
    simh_proto_ide_build_identify(&ide_drives[unit], b);
    ide_ch.buf_pos[ch] = 0;
    ide_ch.buf_len[ch] = 512;
    ide_ch.status[ch] = 0x58; /* DRDY | DSC | DRQ */
}

static void ide_update_irq(void)
{
    uint8 *c = sabre.pci_cfg[U5_IDE_CFG_SLOT][0];
    t_bool ch0 = ide_ch.irq_line[0] &&
                 !(ide_ch.devctl[0] & 0x02u) &&
                 !(c[0x71] & 0x10u);
    t_bool ch1 = ide_ch.irq_line[1] &&
                 !(ide_ch.devctl[1] & 0x02u) &&
                 !(c[0x71] & 0x20u);
    ultra5_set_irq(U5_INO_IDE, (ch0 || ch1) ? TRUE : FALSE);
}

static void ide_raise_irq(int ch)
{
    uint8 *c = sabre.pci_cfg[U5_IDE_CFG_SLOT][0];
    /*
     * [CMD646] MRDMODE (PCI cfg 0x71 / BAR4 + 0x01): bit 4 (INT_BLOCK_CH0) and
     * bit 5 (INT_BLOCK_CH1) mask the respective channel's interrupt from driving
     * PCI INTA# while still latching the status bits in CFR (0x50), ARTTIM23
     * (0x57), and MRDMODE (0x71). Solaris 10 uata sets INT_BLOCK_CH0/CH1 before
     * polling CFR/ARTTIM23 for SET FEATURES completion.
     */
    c[0x50] |= (ch == 0) ? 0x04u : 0x00u;
    c[0x57] |= (ch == 1) ? 0x10u : 0x00u;
    c[0x71] |= (ch == 0) ? 0x04u : 0x08u;
    ide_ch.irq_line[ch] = TRUE;
    ide_update_irq();
    ide_ch.bm_stat[ch] |= 0x04u; /* Interrupt bit */
    if (u5_tr_ide) {
        fprintf(stderr, "[IDE-IRQ ch=%d] devctl=0x%02x c71=0x%02x imr=0x%llx icr=0x%llx pstate=0x%x pil=%u tl=%u irx=0x%llx pend=%08x:%08x\n",
                ch, ide_ch.devctl[ch], c[0x71],
                (unsigned long long)sabre.imr[U5_INO_IDE],
                (unsigned long long)sabre.icr[U5_INO_IDE],
                sparc_cpu.pstate, sparc_cpu.pil, sparc_cpu.tl,
                (unsigned long long)sparc_cpu.intr_rx_reg,
                sabre.irq_pending[0], sabre.irq_pending[1]);
        fflush(stderr);
    }
}

/* [CMD646] MRDMODE (PCI cfg 0x71 / BAR4 + 0x01): bits 2..3 W1C intr status, bits 4..5 intr block */
static void ide_mrdmode_write(uint8 b)
{
    uint8 *c = sabre.pci_cfg[U5_IDE_CFG_SLOT][0];
    if (b & 0x04u) {
        c[0x50] &= ~0x04u;
        ide_ch.irq_line[0] = FALSE;
    }
    if (b & 0x08u) {
        c[0x57] &= ~0x10u;
        ide_ch.irq_line[1] = FALSE;
    }
    c[0x71] = (uint8)((c[0x71] & 0x0Cu & ~(b & 0x0Cu)) | (b & ~0x0Cu));
    ide_update_irq();
}

static t_bool u5_io_trace(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("SPARC_IO_TRACE");
        cached = (env && env[0] && env[0] != '0') ? 1 : 0;
    }
    return cached ? TRUE : FALSE;
}

#if SPARC_MACH_BUS == SPARC_BUS_SBUS
/*
 * [US12] STP2220 SysIO OBIO/error IMR/ICR index mapping (offsets 0x3000..0x30FF
 * and 0x3800..0x38FF):
 *  - Offset 0x28 (0x3028/0x3828) maps to onboard serial zs0 (INO 0x28, vec 0x7e8)
 *    for Solaris 8 sun4u, not linear slot 0x25.
 *  - Offset 0x38 (0x3038/0x3838) maps to thermal/overtemp (INO 0x2A, vec 0x7ea);
 *    FreeBSD 12.4 sbus_attach checks INTVEC(reg[0x3038]) against sb_ints[3].
 */
static uint32 sbus_obio_idx(uint32 rel)
{
    if (rel == 0x28u) return 0x28u;
    if (rel == 0x38u) return 0x2Au;
    return 0x20u + (rel >> 3);
}
#endif

static uint32 u5_io_trace_cnt = 0;
static uint32 u5_last_rd_port = ~0u;
static t_uint64 u5_last_rd_res = ~0ULL;

static void ide_bmdma_exec(int ch);

t_bool ultra5_dma_copy_to_guest(uint32 dma_addr, const uint8 *src, uint32 len)
{
    uint32 off = 0;
    while (off < len) {
        uint32 cur = dma_addr + off;
        uint32 chunk = len - off;
        uint32 page_rem = 0x2000u - (cur & 0x1FFFu);
        t_uint64 pa = 0;
        if (chunk > page_rem) chunk = page_rem;
        if (!ultra5_iommu_translate(cur, &pa))
            return FALSE;
        if (sparc_mem != NULL && pa <= sparc_mem_size && (t_uint64)chunk <= sparc_mem_size - pa) {
            memcpy(sparc_mem + pa, src + off, chunk);
        } else {
            return FALSE;
        }
        sparc_jit_invalidate_phys(pa, chunk);
        off += chunk;
    }
    return TRUE;
}

t_bool ultra5_dma_copy_from_guest(uint32 dma_addr, uint8 *dst, uint32 len)
{
    uint32 off = 0;
    while (off < len) {
        uint32 cur = dma_addr + off;
        uint32 chunk = len - off;
        uint32 page_rem = 0x2000u - (cur & 0x1FFFu);
        t_uint64 pa = 0;
        if (chunk > page_rem) chunk = page_rem;
        if (!ultra5_iommu_translate(cur, &pa))
            return FALSE;
        if (sparc_mem != NULL && pa <= sparc_mem_size && (t_uint64)chunk <= sparc_mem_size - pa) {
            memcpy(dst + off, sparc_mem + pa, chunk);
        } else {
            return FALSE;
        }
        off += chunk;
    }
    return TRUE;
}

static void ide_atapi_exec(int ch)
{
    const uint8 *pkt = ide_ch.pkt_cmd[ch];
    uint8 *b = ide_ch.buf[ch];
    uint32 resp_len = 0;
    bool err = false;
    ide_ch.atapi_dma[ch] = FALSE;
    ide_ch.atapi_dma_async[ch] = FALSE;

    if (u5_io_trace() && u5_atapi_trace_cnt < 2000u) {
        u5_atapi_trace_cnt++;
        fprintf(stderr, "[IO] ATAPI ch=%d cmd=0x%02x pkt=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                ch, pkt[0], pkt[0], pkt[1], pkt[2], pkt[3], pkt[4], pkt[5], pkt[6], pkt[7], pkt[8], pkt[9]);
    }

    /* Fast async Layer 1 path for DMA CD-ROM READ(6/10/12) <= SIMH_BLKIO_BUF_SIZE. */
    if ((ide_ch.feat[ch] & 0x01u) && (pkt[0] == 0x08u || pkt[0] == 0x28u || pkt[0] == 0xA8u)) {
        uint32 lba = (pkt[0] == 0x08u)
            ? (((uint32)(pkt[1] & 0x1Fu) << 16) | ((uint32)pkt[2] << 8) | pkt[3])
            : (((uint32)pkt[2] << 24) | ((uint32)pkt[3] << 16) |
               ((uint32)pkt[4] << 8) | pkt[5]);
        uint32 cnt = (pkt[0] == 0x08u)
            ? (pkt[4] ? (uint32)pkt[4] : 256u)
            : ((pkt[0] == 0x28u)
                ? (((uint32)pkt[7] << 8) | pkt[8])
                : (((uint32)pkt[6] << 24) | ((uint32)pkt[7] << 16) |
                   ((uint32)pkt[8] << 8) | pkt[9]));
        if (cnt > 0u && cnt <= SIMH_BLKIO_BUF_SIZE / 2048u) {
            ide_ch.buf_pos[ch] = 0;
            ide_ch.buf_len[ch] = cnt * 2048u;
            ide_ch.atapi_dma[ch] = TRUE;
            ide_ch.atapi_dma_async[ch] = TRUE;
            ide_ch.atapi_dma_lba[ch] = (t_uint64)lba * 4ULL;
            if (ide_ch.bm_cmd[ch] & 0x01u)
                ide_bmdma_exec(ch);
            return;
        }
    }

    if (pkt[0] == 0x00u || pkt[0] == 0x1Bu || pkt[0] == 0x1Eu) {
        ide_ch.status[ch] = 0x50;
        ide_ch.nsect[ch] = 0x03; /* CoD=1, IO=1 */
        ide_raise_irq(ch);
        return;
    }

    (void)simh_proto_ide_atapi_exec(&ide_drives[2], pkt, b, IDE_DATA_MAX, &resp_len, &err);
    if (err) {
        if (u5_io_trace() && pkt[0] != 0x12u && pkt[0] != 0x08u && pkt[0] != 0x28u && pkt[0] != 0xA8u)
            fprintf(stderr, "[IO] ATAPI ch=%d UNSUPPORTED/ERR cmd=0x%02x\n", ch, pkt[0]);
        ide_ch.error[ch] = 0x50;
        ide_ch.status[ch] = 0x51;
        ide_ch.nsect[ch] = 0x03;
        ide_raise_irq(ch);
        return;
    }

    ide_ch.buf_pos[ch] = 0;
    ide_ch.buf_len[ch] = resp_len;
    if (ide_ch.feat[ch] & 0x01u) {
        ide_ch.atapi_dma[ch] = TRUE;
        if (ide_ch.bm_cmd[ch] & 0x01u)
            ide_bmdma_exec(ch);
        return;
    }
    /*
     * OS QUIRK (NetBSD 11 sparc64 cmdide/wdc_atapi_intr): ATAPI Byte Count
     * registers (lba1/lba2) are 16 bits, so a single 65536-byte DRQ phase
     * wraps to 0 and stalls the driver ("lost interrupt ... tc_bcount: 65536").
     * Chunk large ATAPI PIO transfers per ATAPI Byte Count Limit (default 32 KB).
     */
    {
        uint32 chunk = resp_len;
        uint32 max_chunk = ide_ch.atapi_bcl[ch] ? ide_ch.atapi_bcl[ch] : 0x8000u;
        if (chunk > max_chunk)
            chunk = max_chunk;
        ide_ch.atapi_drq_end[ch] = chunk;
        ide_ch.lba1[ch] = (uint8)(chunk & 0xFFu);
        ide_ch.lba2[ch] = (uint8)((chunk >> 8) & 0xFFu);
    }
    ide_ch.nsect[ch] = 0x02; /* CoD=0, IO=1 */
    ide_ch.status[ch] = 0x58;
    ide_ch.atapi_data[ch] = TRUE;
    ide_raise_irq(ch);
}

static t_bool u5_dma_read_prdt_le32(t_uint64 pa, uint32 *out)
{
    if (sparc_mem == NULL || pa > sparc_mem_size || 4ULL > sparc_mem_size - pa)
        return FALSE;
    *out = (uint32)sparc_mem[pa + 0] |
           ((uint32)sparc_mem[pa + 1] << 8) |
           ((uint32)sparc_mem[pa + 2] << 16) |
           ((uint32)sparc_mem[pa + 3] << 24);
    return TRUE;
}

/* Walk guest PRDT strictly on the simulator CPU thread (copies RAM + atomic JIT invalidation). */
static t_bool ide_prdt_xfer(uint32 prdt, uint8 *buf, uint32 total_bytes, t_bool to_mem, uint32 *out_copied)
{
    uint32 prd_off = 0u;
    uint32 copied = 0u;
    for (;;) {
        t_uint64 entry_pa = 0;
        uint32 dma_addr = 0, ce = 0, len, n;
        t_bool eot;
        if (!ultra5_iommu_translate(prdt + prd_off, &entry_pa) ||
            !u5_dma_read_prdt_le32(entry_pa, &dma_addr) ||
            !u5_dma_read_prdt_le32(entry_pa + 4ULL, &ce)) {
            if (out_copied) *out_copied = copied;
            return FALSE;
        }
        /* PCI PRDT entries are little-endian */
        len = ce & 0xFFFFu;
        if (len == 0u) len = 65536u;
        eot = (ce & 0x80000000u) != 0u;
        n = total_bytes - copied;
        if (n > len) n = len;
        if (n > 0u) {
            if (to_mem) {
                if (!ultra5_dma_copy_to_guest(dma_addr, buf + copied, n)) {
                    if (out_copied) *out_copied = copied;
                    return FALSE;
                }
            } else {
                if (!ultra5_dma_copy_from_guest(dma_addr, buf + copied, n)) {
                    if (out_copied) *out_copied = copied;
                    return FALSE;
                }
            }
            copied += n;
        }
        if (eot || copied >= total_bytes)
            break;
        prd_off += 8u;
    }
    if (out_copied) *out_copied = copied;
    return TRUE;
}

static void ide_finish_channel_dma(int ch, t_bool is_atapi, t_bool err)
{
    ide_ch.ch_busy[ch] = FALSE;
    ide_ch.atapi_dma[ch] = FALSE;
    ide_ch.atapi_dma_async[ch] = FALSE;
    ide_ch.bm_cmd[ch] &= ~0x01u;
    ide_ch.bm_stat[ch] &= ~0x01u;
    if (err)
        ide_ch.bm_stat[ch] |= 0x02u;
    if (is_atapi)
        ide_ch.nsect[ch] = 0x03;
    ide_ch.status[ch] = err ? 0x51 : 0x50;
    ide_raise_irq(ch);
}

static void ide_complete_dma_cpu(IDE_DMA_CTX *dctx, SIMH_BLKIO_REQ *req)
{
    int ch = dctx->ch;
    t_bool err = (req->status != 0);
    uint32 copied = 0u;

    if (!err && dctx->to_mem && dctx->total_bytes > 0u) {
        if (!ide_prdt_xfer(dctx->prdt, req->buf, dctx->total_bytes, TRUE, &copied))
            err = TRUE;
    }
    if (dctx->is_atapi && u5_io_trace() && (err || u5_atapi_trace_cnt < 2000u)) {
        u5_atapi_trace_cnt++;
        fprintf(stderr, "[IO] BMDMA ch=%d atapi=1 prdt=0x%08x copied=%u/%u err=%u\n",
                ch, dctx->prdt, copied, dctx->total_bytes, err ? 1u : 0u);
    }
    ide_finish_channel_dma(ch, dctx->is_atapi, err);
}

/*
 * Drain Layer 1 completed requests strictly on the simulator CPU thread:
 * guest-RAM DMA copy, atomic sparc_jit_invalidate_phys(), register updates,
 * and IRQ assertion all execute here — NEVER on a worker thread.
 */
void ultra5_io_poll_done(void)
{
    SIMH_BLKIO_REQ *req;
    if (!simh_blkio_has_done())
        return;
    while ((req = simh_blkio_poll_done()) != NULL) {
        IDE_DMA_CTX *dctx = (IDE_DMA_CTX *)req->user_ctx;
        sparc_cpu.idle_mmio_seq++;
        if (dctx)
            ide_complete_dma_cpu(dctx, req);
        simh_blkio_free_req(req);
    }
}

t_bool ultra5_io_has_active_cmd(void)
{
    int ch;
    if (simh_blkio_pending_count() > 0u)
        return TRUE;
    for (ch = 0; ch < 2; ch++) {
        if (ide_ch.ch_busy[ch] ||
            ide_ch.atapi_dma[ch] ||
            (ide_ch.status[ch] & 0x88u) != 0u ||
            (ide_ch.bm_stat[ch] & 0x01u) != 0u) {
            return TRUE;
        }
    }
    return FALSE;
}

static void ide_drain_channel(int ch)
{
    int u0, u1;
    if (ch < 0 || ch > 1)
        return;
    ultra5_io_poll_done();
    if (!ide_ch.ch_busy[ch])
        return;
    u0 = ch * 2;
    u1 = u0 + 1;
    if (ide_drives[u0].present && ide_drives[u0].blk_id != SIMH_BLKIO_INVALID_ID)
        (void)simh_blkio_drain_target(ide_drives[u0].blk_id);
    if (ide_drives[u1].present && ide_drives[u1].blk_id != SIMH_BLKIO_INVALID_ID)
        (void)simh_blkio_drain_target(ide_drives[u1].blk_id);
    ultra5_io_poll_done();
}

void ultra5_io_quiesce(void)
{
    ultra5_glm_quiesce();
    (void)simh_blkio_drain_all();
    ultra5_io_poll_done();
    simh_blkio_quiesce();
    ide_blkio_ready = FALSE;
}

static void ide_bmdma_exec(int ch)
{
    int drv = (ide_ch.dev[ch] >> 4) & 1;
    int unit = ch * 2 + drv;
    t_uint64 lba = ((t_uint64)(ide_ch.dev[ch] & 0x0Fu) << 24) |
                   ((t_uint64)ide_ch.lba2[ch] << 16) |
                   ((t_uint64)ide_ch.lba1[ch] << 8) | ide_ch.lba0[ch];
    uint32 nsect = ide_ch.nsect[ch];
    t_bool to_mem = (ide_ch.bm_cmd[ch] & 0x08u) != 0u;
    uint32 prdt = ide_ch.bm_prdt[ch];
    t_bool is_atapi = ide_ch.atapi_dma[ch];
    t_bool atapi_async = ide_ch.atapi_dma_async[ch];
    uint32 total_bytes;
    SIMH_BLKIO_REQ *req;

    se_empty_poll_streak = 0u;
    ide_ensure_blkio();
    if (ide_ch.ch_busy[ch])
        ide_drain_channel(ch);

    /* Non-async ATAPI DMA (metadata or >128 KiB pre-buffered in ide_ch.buf[ch]). */
    if (is_atapi && !atapi_async) {
        uint32 atapi_len = ide_ch.buf_len[ch];
        uint32 copied = 0u;
        t_bool err = !ide_prdt_xfer(prdt, ide_ch.buf[ch], atapi_len, TRUE, &copied);
        if (u5_io_trace() && (err || u5_atapi_trace_cnt < 2000u)) {
            u5_atapi_trace_cnt++;
            fprintf(stderr, "[IO] BMDMA ch=%d atapi=1 prdt=0x%08x copied=%u/%u err=%u\n",
                    ch, prdt, copied, atapi_len, err ? 1u : 0u);
        }
        ide_finish_channel_dma(ch, TRUE, err);
        return;
    }

    if (is_atapi) {
        unit = 2;
        lba = ide_ch.atapi_dma_lba[ch];
        total_bytes = ide_ch.buf_len[ch];
        to_mem = TRUE;
    } else {
        uint32 total_sec = nsect ? nsect : 256u;
        if (unit == 2)
            return;
        total_bytes = total_sec * 512u;
    }

    if (total_bytes > SIMH_BLKIO_BUF_SIZE)
        total_bytes = SIMH_BLKIO_BUF_SIZE;
    if (!ide_drives[unit].present || ide_drives[unit].blk_id == SIMH_BLKIO_INVALID_ID) {
        ide_finish_channel_dma(ch, is_atapi, TRUE);
        return;
    }

    req = simh_blkio_alloc_req(total_bytes);
    if (!req) {
        ide_finish_channel_dma(ch, is_atapi, TRUE);
        return;
    }

    if (!to_mem) {
        uint32 copied = 0u;
        uint32 wbytes;
        if (!ide_prdt_xfer(prdt, req->buf, total_bytes, FALSE, &copied)) {
            simh_blkio_free_req(req);
            ide_finish_channel_dma(ch, is_atapi, TRUE);
            return;
        }
        if (copied == 0u) {
            simh_blkio_free_req(req);
            ide_finish_channel_dma(ch, is_atapi, FALSE);
            return;
        }
        wbytes = ((copied + 511u) / 512u) * 512u;
        if (wbytes > copied)
            memset(req->buf + copied, 0, wbytes - copied);
        total_bytes = wbytes;
    }

    ide_dma_ctx[ch].ch = ch;
    ide_dma_ctx[ch].unit = unit;
    ide_dma_ctx[ch].to_mem = to_mem;
    ide_dma_ctx[ch].prdt = prdt;
    ide_dma_ctx[ch].is_atapi = is_atapi;
    ide_dma_ctx[ch].total_bytes = total_bytes;

    req->tag = (uint32)ch;
    req->blk_id = ide_drives[unit].blk_id;
    req->op = to_mem ? BLKIO_OP_READ : BLKIO_OP_WRITE;
    req->offset = (uint64_t)lba * 512ULL;
    req->len = total_bytes;
    req->user_ctx = &ide_dma_ctx[ch];

    ide_ch.ch_busy[ch] = TRUE;
    ide_ch.bm_stat[ch] |= 0x01u; /* active */

    if (simh_blkio_submit(req) != 0) {
        simh_blkio_free_req(req);
        ide_finish_channel_dma(ch, is_atapi, TRUE);
        return;
    }
    if (simh_blkio_has_done())
        ultra5_io_poll_done();
}

static void ide_exec_cmd(int ch, uint8 cmd)
{
    int drv = (ide_ch.dev[ch] >> 4) & 1;
    int unit = ch * 2 + drv;
    ide_drain_channel(ch);
    if (!ultra5_ide_is_attached(unit)) {
        /*
         * OS QUIRK (OpenBSD 8.0 wdcprobe): probes absent slave (0xB0) with
         * CHECK POWER MODE (0xE5) and then reselects master (0xA0). Do NOT
         * overwrite the shared channel status/error with 0x7F when the master
         * drive is present, or master reselection sees DRQ|ERR|DF and disables
         * channel 0 ("pciide0: channel 0 disabled (no drives)").
         */
        if (!ultra5_ide_is_attached(ch * 2)) {
            ide_ch.error[ch] = 0x04;
            ide_ch.status[ch] = 0x7Fu;
        }
        return;
    }
    ide_ch.error[ch] = 0;
    ide_ch.pio_write[ch] = FALSE;
    ide_ch.atapi_data[ch] = FALSE;
    ide_ch.atapi_dma[ch] = FALSE;

    switch (cmd) {
    case 0x08: /* ATAPI DEVICE RESET */
        if (unit == 2) {
            ide_ch.nsect[ch] = 0x01;
            ide_ch.lba0[ch] = 0x01;
            ide_ch.lba1[ch] = 0x14;
            ide_ch.lba2[ch] = 0xEB;
            ide_ch.error[ch] = 0x01;
            ide_ch.status[ch] = 0x00;
            ide_ch.atapi_pkt[ch] = FALSE;
            ide_ch.atapi_data[ch] = FALSE;
        } else {
            ide_ch.error[ch] = 0x04;
            ide_ch.status[ch] = 0x51;
            ide_raise_irq(ch);
        }
        break;
    case 0x90: /* EXECUTE DEVICE DIAGNOSTIC */
        ide_ch.error[ch] = ultra5_ide_is_attached(ch * 2 + 1) ? 0x01u : 0x81u;
        ide_ch.nsect[ch] = 0x01;
        ide_ch.lba0[ch] = 0x01;
        if (unit == 2) {
            ide_ch.lba1[ch] = 0x14;
            ide_ch.lba2[ch] = 0xEB;
            ide_ch.status[ch] = 0x00;
        } else {
            ide_ch.lba1[ch] = 0;
            ide_ch.lba2[ch] = 0;
            ide_ch.status[ch] = 0x50;
        }
        break;
    case 0xEC: /* IDENTIFY DEVICE */
        if (unit == 2) {
            ide_ch.lba1[ch] = 0x14; ide_ch.lba2[ch] = 0xEB;
            ide_ch.error[ch] = 0x04;
            ide_ch.status[ch] = 0x41;
        } else {
            ide_build_identify(ch, drv, FALSE);
        }
        ide_raise_irq(ch);
        break;
    case 0xA1: /* IDENTIFY PACKET DEVICE */
        if (unit == 2) ide_build_identify(ch, drv, TRUE);
        else { ide_ch.error[ch] = 0x04; ide_ch.status[ch] = 0x41; }
        ide_raise_irq(ch);
        break;
    case 0x20: /* READ SECTORS */
    case 0xC4: { /* READ MULTIPLE */
        t_uint64 lba = ((t_uint64)(ide_ch.dev[ch] & 0x0F) << 24) |
                       ((t_uint64)ide_ch.lba2[ch] << 16) |
                       ((t_uint64)ide_ch.lba1[ch] << 8) | ide_ch.lba0[ch];
        uint32 cnt = ide_ch.nsect[ch] ? ide_ch.nsect[ch] : 256u;
        if (cnt > IDE_DATA_MAX / 512u) cnt = IDE_DATA_MAX / 512u;
        if (ultra5_ide_read_sectors(unit, lba, cnt, ide_ch.buf[ch])) {
            ide_ch.buf_pos[ch] = 0;
            ide_ch.buf_len[ch] = cnt * 512u;
            ide_ch.status[ch] = 0x58;
        } else {
            ide_ch.error[ch] = 0x10;
            ide_ch.status[ch] = 0x51;
        }
        ide_raise_irq(ch);
        break;
    }
    case 0x30: /* WRITE SECTORS */
    case 0xC5: { /* WRITE MULTIPLE */
        t_uint64 lba = ((t_uint64)(ide_ch.dev[ch] & 0x0F) << 24) |
                       ((t_uint64)ide_ch.lba2[ch] << 16) |
                       ((t_uint64)ide_ch.lba1[ch] << 8) | ide_ch.lba0[ch];
        uint32 cnt = ide_ch.nsect[ch] ? ide_ch.nsect[ch] : 256u;
        if (cnt > IDE_DATA_MAX / 512u) cnt = IDE_DATA_MAX / 512u;
        ide_ch.pio_write[ch] = TRUE;
        ide_ch.write_lba[ch] = lba;
        ide_ch.write_cnt[ch] = cnt;
        ide_ch.buf_pos[ch] = 0;
        ide_ch.buf_len[ch] = cnt * 512u;
        ide_ch.status[ch] = 0x58;
        break;
    }
    case 0xC8: /* READ DMA */
    case 0xCA: /* WRITE DMA */
        ide_ch.status[ch] = 0x58;
        if (ide_ch.bm_cmd[ch] & 0x01u)
            ide_bmdma_exec(ch);
        break;
    case 0xA0: { /* ATAPI PACKET */
        uint32 bcl = ((uint32)ide_ch.lba2[ch] << 8) | ide_ch.lba1[ch];
        if (bcl == 0u || bcl > 0xFFFEu)
            bcl = 0x8000u;
        else
            bcl = (bcl & ~1u) ? (bcl & ~1u) : 2u;
        ide_ch.atapi_bcl[ch] = bcl;
        ide_ch.atapi_pkt[ch] = TRUE;
        ide_ch.buf_pos[ch] = 0;
        ide_ch.buf_len[ch] = 12;
        ide_ch.nsect[ch] = 0x01; /* CoD=1, IO=0 */
        ide_ch.status[ch] = 0x58;
        break;
    }
    case 0xC6: /* SET MULTIPLE MODE */
        ide_ch.mult_cnt[ch] = ide_ch.nsect[ch];
        ide_ch.status[ch] = 0x50;
        ide_raise_irq(ch);
        break;
    case 0xE7: /* FLUSH CACHE */
        (void)simh_proto_ide_flush(&ide_drives[unit]);
        ide_ch.status[ch] = 0x50;
        ide_raise_irq(ch);
        break;
    case 0x40: /* READ VERIFY */
    case 0x91: /* INITIALIZE DEVICE PARAMETERS */
    case 0xEF: /* SET FEATURES */
        ide_ch.status[ch] = 0x50;
        ide_raise_irq(ch);
        break;
    default:
        ide_ch.status[ch] = 0x50;
        ide_raise_irq(ch);
        break;
    }
}

static uint32 ide_io_read(int ch, uint32 reg, uint32 size)
{
    ultra5_io_poll_done();
    if (reg == 0) {
        ide_drain_channel(ch);
        uint32 val = 0, i;
        uint32 stop = ide_ch.atapi_data[ch] ? ide_ch.atapi_drq_end[ch] : ide_ch.buf_len[ch];
        if (stop > ide_ch.buf_len[ch])
            stop = ide_ch.buf_len[ch];
        for (i = 0; i < size && ide_ch.buf_pos[ch] < stop; i++)
            val = (val << 8) | ide_ch.buf[ch][ide_ch.buf_pos[ch]++];
        if (ide_ch.buf_pos[ch] >= stop) {
            if (ide_ch.atapi_data[ch] && ide_ch.buf_pos[ch] < ide_ch.buf_len[ch]) {
                uint32 rem = ide_ch.buf_len[ch] - ide_ch.buf_pos[ch];
                uint32 max_chunk = ide_ch.atapi_bcl[ch] ? ide_ch.atapi_bcl[ch] : 0x8000u;
                uint32 chunk = (rem > max_chunk) ? max_chunk : rem;
                ide_ch.atapi_drq_end[ch] = ide_ch.buf_pos[ch] + chunk;
                ide_ch.lba1[ch] = (uint8)(chunk & 0xFFu);
                ide_ch.lba2[ch] = (uint8)((chunk >> 8) & 0xFFu);
                ide_ch.nsect[ch] = 0x02; /* CoD=0, IO=1: next DRQ chunk */
                ide_ch.status[ch] = 0x58;
                ide_raise_irq(ch);
            } else {
                ide_ch.status[ch] = 0x50;
                if (ide_ch.atapi_data[ch]) {
                    ide_ch.atapi_data[ch] = FALSE;
                    ide_ch.nsect[ch] = 0x03; /* CoD=1, IO=1: ATAPI status/completion */
                    ide_raise_irq(ch);
                }
            }
        }
        return val;
    }
    {
        int unit = ch * 2 + ((ide_ch.dev[ch] >> 4) & 1);
        uint32 res = 0;
        if (reg >= 1u && reg <= 5u && !ultra5_ide_is_attached(unit)) {
            res = 0xFFu;
        } else if (reg == 6u && !ultra5_ide_is_attached(unit)) {
            res = ultra5_ide_is_attached(ch * 2) ? ide_ch.dev[ch] : 0xFFu;
        } else {
            switch (reg) {
            case 1: res = ide_ch.error[ch]; break;
            case 2: res = ide_ch.nsect[ch]; break;
            case 3: res = ide_ch.lba0[ch]; break;
            case 4: res = ide_ch.lba1[ch]; break;
            case 5: res = ide_ch.lba2[ch]; break;
            case 6: res = ide_ch.dev[ch]; break;
            case 7:
                if (!ultra5_ide_is_attached(unit)) {
                    /*
                     * On a real IDE bus, an empty channel floats to 0xFF, while
                     * selecting an absent slave when a master is present returns
                     * 0x00 (BSY=0, DRDY=0) so Linux libata does not wait on BSY=1.
                     */
                    res = ultra5_ide_is_attached(ch * 2) ? 0x00u : 0xFFu;
                } else if (ide_ch.ch_busy[ch]) {
                    res = 0xD0u; /* BSY | DRDY | DSC while Layer 1 DMA is executing */
                } else {
                    /*
                     * [CMD646] Shared PCI INTA# (INO 0x1C): clearing channel ch's
                     * INTRQ must NOT drop the shared line while the other channel
                     * still has an unacknowledged, unmasked interrupt pending.
                     */
                    ide_ch.irq_line[ch] = FALSE;
                    ide_update_irq();
                    res = ide_ch.status[ch];
                }
                break;
            default: res = 0; break;
            }
        }
        if (u5_tr_ide && ch == 1 && u5_atapi_trace_cnt < 120u) {
            u5_atapi_trace_cnt++;
            fprintf(stderr, "[IDE1] R reg=%u -> 0x%02x (att=%d dev=0x%02x)\n",
                    reg, res, ultra5_ide_is_attached(unit), ide_ch.dev[ch]);
        }
        return res;
    }
}

static void ide_io_write(int ch, uint32 reg, uint32 size, uint32 val)
{
    ultra5_io_poll_done();
    if (reg == 0 && ide_ch.atapi_pkt[ch]) {
        uint32 i;
        ide_drain_channel(ch);
        for (i = 0; i < size && ide_ch.buf_pos[ch] < 12; i++)
            ide_ch.pkt_cmd[ch][ide_ch.buf_pos[ch]++] = (uint8)(val >> ((size - 1u - i) * 8u));
        if (ide_ch.buf_pos[ch] >= 12) {
            ide_ch.atapi_pkt[ch] = FALSE;
            ide_atapi_exec(ch);
        }
        return;
    }
    if (reg == 0 && ide_ch.pio_write[ch]) {
        uint32 i;
        int drv = (ide_ch.dev[ch] >> 4) & 1;
        int unit = ch * 2 + drv;
        for (i = 0; i < size && ide_ch.buf_pos[ch] < ide_ch.buf_len[ch]; i++)
            ide_ch.buf[ch][ide_ch.buf_pos[ch]++] = (uint8)(val >> ((size - 1u - i) * 8u));
        if (ide_ch.buf_pos[ch] >= ide_ch.buf_len[ch]) {
            ide_ch.pio_write[ch] = FALSE;
            if (ultra5_ide_write_sectors(unit, ide_ch.write_lba[ch], ide_ch.write_cnt[ch], ide_ch.buf[ch])) {
                ide_ch.status[ch] = 0x50;
            } else {
                ide_ch.error[ch] = 0x04;
                ide_ch.status[ch] = 0x51;
            }
            ide_raise_irq(ch);
        }
        return;
    }
    if (ch == 1 && u5_atapi_trace_cnt < 120u) {
        if (u5_tr_ide) {
            u5_atapi_trace_cnt++;
            fprintf(stderr, "[IDE1] W reg=%u val=0x%02x\n", reg, (uint8)val);
        }
    }
    switch (reg) {
    case 1: ide_ch.feat[ch] = (uint8)val; break;
    case 2: ide_ch.nsect[ch] = (uint8)val; break;
    case 3: ide_ch.lba0[ch] = (uint8)val; break;
    case 4: ide_ch.lba1[ch] = (uint8)val; break;
    case 5: ide_ch.lba2[ch] = (uint8)val; break;
    case 6: ide_ch.dev[ch] = (uint8)val; break;
    case 7:
        ide_exec_cmd(ch, (uint8)val);
        break;
    default: break;
    }
}

/* ==================== Physical Memory / I/O Decode ==================== */
const uint8 *sparc_phys_host_ptr(t_uint64 pa_page)
{
    if (pa_page + SPARC_PAGE_SIZE <= sparc_mem_size && sparc_mem != NULL)
        return sparc_mem + pa_page;
    if (pa_page >= U5_PHYS_PROM && pa_page + SPARC_PAGE_SIZE - 1ULL <= U5_PHYS_PROM_END)
        return prom_buf + (pa_page - U5_PHYS_PROM);
    return NULL;
}

t_bool sparc_phys_read(t_uint64 pa, uint32 size, t_uint64 *val)
{
    if (pa + size <= sparc_mem_size && sparc_mem != NULL) {
        *val = sparc_ram_load_be(sparc_mem + pa, size);
        return TRUE;
    }

    if (pa >= U5_PHYS_PROM && pa + size - 1ULL <= U5_PHYS_PROM_END) {
        t_uint64 off = pa - U5_PHYS_PROM;
        t_uint64 v = 0;
        uint32 i;
        for (i = 0; i < size; i++)
            v = (v << 8) | prom_buf[off + i];
        *val = v;
        return TRUE;
    }

    sparc_cpu.idle_mmio_seq++;
    sparc_cpu.idle_tick_credit = 0ULL;
    sparc_cpu.idle_warm_cnt = 0u;

    if (pa >= U5_PHYS_SABRE_PBM && pa <= U5_PHYS_SABRE_END) {
        t_uint64 off = pa - U5_PHYS_SABRE_PBM;
        if (off == 0x0000) *val = sabre.pbm_ctrl;
        else if (off == 0x0200) *val = sabre.iommu_ctrl;
        else if (off == 0x0208) *val = sabre.tsb_base;
        else if (off >= 0x0C00 && off < 0x0C40) *val = sabre.imr[((off - 0x0C00) >> 3) * 4u];
        else if (off >= 0x0C40 && off < 0x1000) *val = sabre.imr[(off - 0x0C00) >> 3];
        else if (off >= 0x1000 && off < 0x1100) *val = sabre.imr[0x20u + ((off - 0x1000) >> 3)];
        else if (off >= 0x1400 && off < 0x1800) *val = sabre.icr[(off - 0x1400) >> 3];
        else if (off >= 0x1800 && off < 0x1900) *val = sabre.icr[0x20u + ((off - 0x1800) >> 3)];
        else if (off == 0x2000) *val = sabre.pbm_csr;
        else if (off == 0x2010) *val = sabre.pbm_afsr;
        else if (off == 0x2018) *val = sabre.pbm_afar;
        else if (off == 0x2020) *val = sabre.pbm_diag;
        else if (off == 0x2028) *val = sabre.pbm_tas;
        else if (off == 0x2800) *val = sabre.stc_ctrl[0];
        else if (off == 0x4800) *val = sabre.stc_ctrl[1];
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
        /* [US12] SysIO STP2220 IOMMU (0x2400/08) and SBus/onboard IMR/ICR */
        else if (off == 0x2400) *val = sabre.iommu_ctrl;
        else if (off == 0x2408) *val = sabre.tsb_base;
        else if (off >= 0x2C00 && off < 0x2C80) *val = sabre.imr[(off - 0x2C00) >> 3];
        /*
         * [US12] STP2220 SysIO OBIO/error IMR/ICR cover INOs 0x20..0x3F
         * (offsets 0x3000..0x30FF and 0x3800..0x38FF), including error/thermal
         * INOs 0x34..0x36 (0x30A0..0x30B0) and 0x2A (0x3050).
         * Offset 0x28 (0x3028 / 0x3828) maps to onboard serial zs0 (INO 0x28,
         * vector 0x7e8) in Solaris 8 sun4u, not linear slot 0x25.
         */
        else if (off >= 0x3000 && off < 0x3100) {
            uint32 idx = sbus_obio_idx((uint32)(off - 0x3000ULL));
            *val = (idx < 64u) ? sabre.imr[idx] : 0ULL;
        }
        else if (off >= 0x3400 && off < 0x3480) *val = sabre.icr[(off - 0x3400) >> 3];
        else if (off >= 0x3800 && off < 0x3900) {
            uint32 idx = sbus_obio_idx((uint32)(off - 0x3800ULL));
            *val = (idx < 64u) ? sabre.icr[idx] : 0ULL;
        }
#endif
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
        /* [US2E]/[SB100SM] Hummingbird STICK MMIO: 0xF060/F068 = CMP lo/hi, 0xF070/F078 = STICK lo/hi */
        else if (off == 0xF060) *val = sparc_cpu.stick_cmpr & 0xFFFFFFFFULL;
        else if (off == 0xF068) *val = (sparc_cpu.stick_cmpr >> 32) & 0xFFFFFFFFULL;
        else if (off == 0xF070) *val = sparc_cpu.tick & 0xFFFFFFFFULL;
        else if (off == 0xF078) *val = (sparc_cpu.tick >> 32) & 0xFFFFFFFFULL;
#endif
        else *val = 0;
        if (u5_io_trace() && u5_io_trace_cnt < 250u) {
            u5_io_trace_cnt++;
            fprintf(stderr, "[IO] R pa=0x%llx sz=%u val=0x%llx\n",
                    (unsigned long long)pa, size, (unsigned long long)*val);
        } else if (off >= 0x2C00 && off < 0x3900 && u5_tr_sysio) {
            static uint32 sysio_tr_cnt = 0;
            if (sysio_tr_cnt < 600u) {
                sysio_tr_cnt++;
                fprintf(stderr, "[SYSIO] R off=0x%04llx val=0x%llx\n",
                        (unsigned long long)off, (unsigned long long)*val);
            }
        }
        return TRUE;
    }

    if (pa >= U5_PHYS_PCI_CFG && pa <= U5_PHYS_PCI_CFG_END) {
        t_uint64 off = pa - U5_PHYS_PCI_CFG;
        uint32 bus = (uint32)((off >> 16) & 0xFFu);
        uint32 dev = (uint32)((off >> 11) & 0x1Fu);
        uint32 fn  = (uint32)((off >> 8) & 0x7u);
        uint32 reg = (uint32)(off & 0xFFu);
        t_uint64 res = ~0ULL;
        if (bus < 8 && reg + size <= 256) {
            const uint8 *c = sabre.pci_cfg[bus * 32 + dev][fn];
            if (c[0] != 0 || c[1] != 0) {
                t_uint64 v = 0;
                uint32 i;
                if (bus * 32 + dev == U5_IDE_CFG_SLOT && fn == 0)
                    ultra5_io_poll_done();
                for (i = 0; i < size; i++)
                    v = (v << 8) | c[reg + i];
                res = v;
            }
        }
        *val = res;
        if (u5_io_trace() && (u5_io_trace_cnt < 250u || (bus == 1 && dev == 1 && fn == 1))) {
            u5_io_trace_cnt++;
            fprintf(stderr, "[IO] RD PCI_CFG b%u d%u f%u reg=0x%02x sz=%u -> 0x%llx\n",
                    bus, dev, fn, reg, size, (unsigned long long)res);
        }
        return TRUE;
    }

    if (pa >= U5_PHYS_PCI_IO && pa <= U5_PHYS_PCI_IO_END) {
        uint32 port = (uint32)(pa - U5_PHYS_PCI_IO);
        t_uint64 res = 0;
        const uint8 *ic = sabre.pci_cfg[U5_IDE_CFG_SLOT][0];
        uint32 b;
        if (pci_bar_io_base(ic, 0x10, &b) && port >= b && port < b + 8u) {
            res = ide_io_read(0, port - b, size);
        } else if (pci_bar_io_base(ic, 0x14, &b) && port == b + 2u) {
            int unit = (ide_ch.dev[0] >> 4) & 1;
            ultra5_io_poll_done();
            res = !ultra5_ide_is_attached(unit) ? (ultra5_ide_is_attached(0) ? 0x00u : 0xFFu)
                : (ide_ch.ch_busy[0] ? 0xD0u : ide_ch.status[0]);
        } else if (pci_bar_io_base(ic, 0x18, &b) && port >= b && port < b + 8u) {
            res = ide_io_read(1, port - b, size);
        } else if (pci_bar_io_base(ic, 0x1C, &b) && port == b + 2u) {
            int unit = 2 + ((ide_ch.dev[1] >> 4) & 1);
            ultra5_io_poll_done();
            res = !ultra5_ide_is_attached(unit) ? (ultra5_ide_is_attached(2) ? 0x00u : 0xFFu)
                : (ide_ch.ch_busy[1] ? 0xD0u : ide_ch.status[1]);
        } else if (pci_bar_io_base(ic, 0x20, &b) && port >= b && port < b + 16u) {
            int ch = ((port - b) >= 8u) ? 1 : 0;
            uint32 r = (port - b) & 7u;
            /* [CMD646] BAR4+0x01 aliases PCI cfg 0x71 (MRDMODE); +0x03/+0x0B alias 0x73/0x7B (UDIDETCR0/1) */
            ultra5_io_poll_done();
            if (r == 0u) res = ide_ch.bm_cmd[ch];
            else if (r == 1u) res = (ch == 0) ? ic[0x71] : ic[0x79];
            else if (r == 2u) res = ide_ch.bm_stat[ch];
            else if (r == 3u) res = ic[ch ? 0x7B : 0x73];
            else if (r == 4u && size == 4u) {
                uint32 v = ide_ch.bm_prdt[ch];
                res = ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
            }
        } else if (port >= 0x3F8 && port <= 0x3FF) {
            *val = su_read_port(0u, port - 0x3F8);
            return TRUE;
        } else if (port >= 0x2F8 && port <= 0x2FF) {
            *val = su_read_port(1u, port - 0x2F8);
            return TRUE;
        } else if (port >= 0x378 && port <= 0x37F) {
            *val = ecpp_read(port - 0x378);
            return TRUE;
        } else if (port >= 0x3F0 && port <= 0x3F7 && port != 0x3F6) {
            *val = fd_read(port - 0x3F0);
            return TRUE;
        } else if (port == 0x398 || port == 0x399) {
            *val = sio_read(port - 0x398);
            return TRUE;
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
        } else if (ultra5_mser_is_enabled()) {
            uint32 mbus = 1u, mdev = 4u;
            ultra5_mser_get_slot(&mbus, &mdev);
            if ((sabre.pci_cfg[mbus * 32u + mdev][0][0x04] & 0x01u) &&
                ultra5_mser_io_read(port, size, val))
                return TRUE;
#endif
        }
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
        if (ultra5_glm_io_read(port, size, val))
            return TRUE;
#endif
        *val = res;
        if (u5_io_trace() && u5_io_trace_cnt < 2000u && port != 0x1F0u && port != 0x170u &&
            !((port == 0x1F7u || port == 0x177u) && res == 0x7Fu) &&
            (port != u5_last_rd_port || res != u5_last_rd_res)) {
            u5_last_rd_port = port;
            u5_last_rd_res = res;
            u5_io_trace_cnt++;
            fprintf(stderr, "[IO] RD PCI_IO port=0x%04x sz=%u -> 0x%llx\n",
                    port, size, (unsigned long long)res);
        }
        return TRUE;
    }

    if (pa >= U5_PHYS_PCI_MEM && pa <= U5_PHYS_PCI_MEM_END) {
        uint32 addr = (uint32)(pa - U5_PHYS_PCI_MEM);
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
        /* [US12]/[Z8530]/[FAS366] SBus slot 0xE (0xE0000000) and slot 0xF (0xF0000000) */
        if (addr >= 0xF1100000u && addr < 0xF1100020u) {
            *val = sbus_zs_read(addr - 0xF1100000u);
            return TRUE;
        }
        if (addr >= 0xF1200000u && addr < 0xF1202000u) {
            t_uint64 v = 0;
            uint32 i;
            for (i = 0; i < size; i++)
                v = (v << 8) | rtc_read((addr - 0xF1200000u) + i);
            *val = v;
            return TRUE;
        }
        if (addr >= 0xF1900000u && addr < 0xF1900010u) {
            *val = sbus_auxio_reg;
            return TRUE;
        }
#if SPARC_MACH_HAS_FAS
        if (addr >= 0xE8800000u && addr < 0xE8800010u) {
            *val = sbus_dma_read(addr - 0xE8800000u);
            return TRUE;
        }
        if (addr >= 0xE8810000u && addr < 0xE8810040u) {
            *val = sbus_esp_read(addr - 0xE8810000u);
            return TRUE;
        }
#else
        if (addr >= 0xE8400000u && addr < 0xE8400010u) {
            *val = sbus_dma_read(addr - 0xE8400000u);
            return TRUE;
        }
        if (addr >= 0xE8800000u && addr < 0xE8800040u) {
            *val = sbus_esp_read(addr - 0xE8800000u);
            return TRUE;
        }
#endif
#if SPARC_MACH_HAS_HME
        if (addr >= 0xE8C00000u && addr < 0xE8C00108u) {
            *val = ultra5_hme_read(addr - 0xE8C00000u, size);
            return TRUE;
        }
        if (addr >= 0xE8C02000u && addr < 0xE8C02100u) {
            *val = ultra5_hme_read(0x2000u + (addr - 0xE8C02000u), size);
            return TRUE;
        }
        if (addr >= 0xE8C04000u && addr < 0xE8C04100u) {
            *val = ultra5_hme_read(0x4000u + (addr - 0xE8C04000u), size);
            return TRUE;
        }
        if (addr >= 0xE8C06000u && addr < 0xE8C06400u) {
            *val = ultra5_hme_read(0x6000u + (addr - 0xE8C06000u), size);
            return TRUE;
        }
        if (addr >= 0xE8C07000u && addr < 0xE8C07100u) {
            *val = ultra5_hme_read(0x7000u + (addr - 0xE8C07000u), size);
            return TRUE;
        }
#else
        if (addr >= 0xE8C00000u && addr < 0xE8C00010u) {
            *val = sbus_le_read(addr - 0xE8C00000u, size);
            return TRUE;
        }
        if (addr >= 0xE0C00000u && addr < 0xE0C00010u) {
            *val = sbus_le_read(addr - 0xE0C00000u, size);
            return TRUE;
        }
        if (addr >= 0xE8400010u && addr < 0xE8400030u) {
            *val = sbus_ledma_read(addr - 0xE8400010u);
            return TRUE;
        }
#endif
        if (addr >= SPARC_HOSTFS_PCI_MEM && addr < SPARC_HOSTFS_PCI_MEM + SPARC_HOSTFS_SIZE) {
            *val = sparc_hostfs_read(addr - SPARC_HOSTFS_PCI_MEM, size);
            return TRUE;
        }
#else
        {
            uint32 eb_b0 = U5_EBUS_BAR0_BASE, eb_b1 = U5_EBUS_BAR1_BASE, hme_b0 = U5_HME_BAR0_BASE, m64_b0 = U5_M64_BAR0_BASE;
            t_bool eb0_en = pci_bar_mem_base(sabre.pci_cfg[U5_EBUS_BUS * 32u + U5_EBUS_DEV][0], 0x10, &eb_b0);
            t_bool eb1_en = pci_bar_mem_base(sabre.pci_cfg[U5_EBUS_BUS * 32u + U5_EBUS_DEV][0], 0x14, &eb_b1);
            t_bool hme_en = pci_bar_mem_base(sabre.pci_cfg[U5_HME_BUS * 32u + U5_HME_DEV][1], 0x10, &hme_b0);
            t_bool m64_en = pci_bar_mem_base(sabre.pci_cfg[U5_M64_BUS * 32u + U5_M64_DEV][0], 0x10, &m64_b0);
            if (eb0_en && addr >= eb_b0 && addr < eb_b0 + 0x01000000u) {
                uint32 eoff = addr - eb_b0;
                if (eoff >= 0x700000u && eoff < 0x708000u) {
                    *val = ebus_dma_read(eoff - 0x700000u);
                    return TRUE;
                }
            }
            if (eb1_en && addr >= eb_b1 && addr < eb_b1 + 0x01000000u) {
                uint32 eoff = addr - eb_b1;
                if (eoff >= 0x200000u && eoff < 0x200010u) {
                    *val = cs4231_read(eoff - 0x200000u);
                    return TRUE;
                }
                if (eoff >= 0x700000u && eoff < 0x708000u) {
                    *val = ebus_dma_read(eoff - 0x700000u);
                    return TRUE;
                }
                if (eoff >= 0x722000u && eoff < 0x722004u) {
                    if (cs4231_trace_enabled())
                        fprintf(stderr, "[AUD] auxio2_rd -> 0x%08x\n", cs4231.auxio2);
                    *val = cs4231.auxio2;
                    return TRUE;
                }
                if (eoff < 0x2000u) {
                    t_uint64 v = 0;
                    uint32 i;
                    for (i = 0; i < size; i++)
                        v = (v << 8) | rtc_read(eoff + i);
                    *val = v;
                    return TRUE;
                }
                if (eoff >= 0x400000u && eoff < 0x400100u) {
                    t_uint64 v = 0;
                    uint32 i;
                    for (i = 0; i < size; i++)
                        v = (v << 8) | se_read((eoff - 0x400000u) + i);
                    *val = v;
                    return TRUE;
                }
                if (eoff >= 0x3083F8u && eoff <= 0x3083FFu) {
                    *val = su_dev_read(&su_kbd, eoff & 7u, U5_INO_SU_KBD);
                    return TRUE;
                }
                if (eoff >= 0x3062F8u && eoff <= 0x3062FFu) {
                    *val = su_dev_read(&su_mse, eoff & 7u, U5_INO_SU_MSE);
                    return TRUE;
                }
                if (eoff >= 0x3003F8u && eoff <= 0x3003FFu) {
                    *val = su_read_port(0u, eoff & 7u);
                    return TRUE;
                }
                if (eoff >= 0x3002F8u && eoff <= 0x3002FFu) {
                    *val = su_read_port(1u, eoff & 7u);
                    return TRUE;
                }
                if ((eoff >= 0x3043BCu && eoff <= 0x3043C3u) || (eoff >= 0x300378u && eoff <= 0x30037Fu)) {
                    *val = ecpp_read(eoff & 7u);
                    return TRUE;
                }
                if ((eoff >= 0x3023F0u && eoff <= 0x3023F7u) || (eoff >= 0x3003F0u && eoff <= 0x3003F7u)) {
                    *val = fd_read(eoff & 7u);
                    return TRUE;
                }
                if (eoff == 0x300398u || eoff == 0x300399u) {
                    *val = sio_read(eoff & 1u);
                    return TRUE;
                }
                if (eoff >= SPARC_HOSTFS_EBUS_OFF && eoff < SPARC_HOSTFS_EBUS_OFF + SPARC_HOSTFS_SIZE) {
                    *val = sparc_hostfs_read(eoff - SPARC_HOSTFS_EBUS_OFF, size);
                    return TRUE;
                }
            }
            if (hme_en && addr >= hme_b0 && addr < hme_b0 + 0x8000u) {
                *val = ultra5_hme_read(addr - hme_b0, size);
                return TRUE;
            }
            if (m64_en && addr >= m64_b0 && addr < m64_b0 + U5_M64_BAR0_SIZE) {
                *val = ultra5_m64_read(addr - m64_b0, size);
                return TRUE;
            }
            if (ultra5_glm_mem_read(addr, size, val))
                return TRUE;
        }
#endif
        *val = 0;
        return TRUE;
    }

    return FALSE;
}

t_bool sparc_phys_write(t_uint64 pa, uint32 size, t_uint64 val)
{
    if (pa + size <= sparc_mem_size && sparc_mem != NULL) {
        sparc_ram_store_be(sparc_mem + pa, size, val);
        sparc_jit_invalidate_phys(pa, size);
        return TRUE;
    }

    if (pa >= U5_PHYS_PROM && pa + size - 1ULL <= U5_PHYS_PROM_END) {
        t_uint64 off = pa - U5_PHYS_PROM;
        if (off >= U5_PROM_SCRATCH_OFF) {
            /* Writable 64 KB OBP runtime scratch SRAM (0x1FFF0070000..0x1FFF007FFFF) */
            uint32 i;
            for (i = 0; i < size; i++)
                prom_buf[off + i] = (uint8)((val >> ((size - 1u - i) * 8u)) & 0xFFu);
        }
        return TRUE;
    }

    sparc_cpu.idle_mmio_seq++;
    sparc_cpu.idle_tick_credit = 0ULL;
    sparc_cpu.idle_warm_cnt = 0u;

    if (pa >= U5_PHYS_SABRE_PBM && pa <= U5_PHYS_SABRE_END) {
        t_uint64 off = pa - U5_PHYS_SABRE_PBM;
        if (u5_io_trace() && u5_io_trace_cnt < 250u) {
            u5_io_trace_cnt++;
            fprintf(stderr, "[IO] W pa=0x%llx sz=%u val=0x%llx\n",
                    (unsigned long long)pa, size, (unsigned long long)val);
        } else if (off >= 0x2C00 && off < 0x3900 && u5_tr_sysio) {
            static uint32 sysio_tr_cnt_w = 0;
            if (sysio_tr_cnt_w < 600u) {
                sysio_tr_cnt_w++;
                fprintf(stderr, "[SYSIO] W off=0x%04llx val=0x%llx\n",
                        (unsigned long long)off, (unsigned long long)val);
            }
        }
        if (off == 0x0000) sabre.pbm_ctrl = val;
        else if (off == 0x0200) { IOMMU_LOCK(); sabre.iommu_ctrl = val; IOMMU_UNLOCK(); ultra5_iommu_tlb_flush(); }
        else if (off == 0x0208) { IOMMU_LOCK(); sabre.tsb_base = val; IOMMU_UNLOCK(); ultra5_iommu_tlb_flush(); }
        else if (off == 0x0210) { ultra5_iommu_tlb_flush(); }
        else if (off >= 0x0C00 && off < 0x0C40) {
            uint32 base = (uint32)(((off - 0x0C00ULL) >> 3) * 4u);
            sabre.imr[base] = sabre.imr[base + 1u] = sabre.imr[base + 2u] = sabre.imr[base + 3u] = val;
            sparc_irq_dirty = 1u;
        } else if (off >= 0x0C40 && off < 0x1000) {
            sabre.imr[(off - 0x0C00) >> 3] = val;
            sparc_irq_dirty = 1u;
        } else if (off >= 0x1000 && off < 0x1100) {
            uint32 idx = 0x20u + (uint32)((off - 0x1000ULL) >> 3);
            if (idx < 64u) sabre.imr[idx] = val;
            if (idx == U5_INO_SE) {
                if (u5_tr_se)
                    fprintf(stderr, "[SABRE-IMR] idx=0x%x val=0x%llx gis=0x%x\n",
                            idx, (unsigned long long)val, se_gis());
            }
            sparc_irq_dirty = 1u;
        } else if (off >= 0x1400 && off < 0x1800) {
            uint32 idx = (uint32)((off - 0x1400) >> 3);
            if ((val & 3ULL) == 0ULL)
                sabre.icr[idx] = 0ULL;
            else
                sabre.icr[idx] = val;
            if (idx == U5_INO_IDE) {
                if (u5_tr_ide) {
                    fprintf(stderr, "[SABRE-ICR] idx=0x%x val=0x%llx pend=%d\n",
                            idx, (unsigned long long)val,
                            (sabre.irq_pending[idx >> 5] >> (idx & 31u)) & 1u);
                    fflush(stderr);
                }
            }
            sparc_irq_dirty = 1u;
        } else if (off >= 0x1800 && off < 0x1900) {
            uint32 idx = 0x20u + (uint32)((off - 0x1800ULL) >> 3);
            if (idx < 64u) {
                if ((val & 3ULL) == 0ULL)
                    sabre.icr[idx] = 0ULL;
                else
                    sabre.icr[idx] = val;
            }
            sparc_irq_dirty = 1u;
        } else if (off == 0x2000) sabre.pbm_csr = val;
        else if (off == 0x2010) sabre.pbm_afsr &= ~val;
        else if (off == 0x2018) sabre.pbm_afar = val;
        else if (off == 0x2020) sabre.pbm_diag = val;
        else if (off == 0x2028) sabre.pbm_tas = val;
        else if (off == 0x2800) sabre.stc_ctrl[0] = val;
        else if (off == 0x4800) sabre.stc_ctrl[1] = val;
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
        /* [US12] SysIO STP2220 IOMMU (0x2400/08/10) and SBus/onboard IMR/ICR */
        else if (off == 0x2400) { IOMMU_LOCK(); sabre.iommu_ctrl = val; IOMMU_UNLOCK(); ultra5_iommu_tlb_flush(); }
        else if (off == 0x2408) { IOMMU_LOCK(); sabre.tsb_base = val; IOMMU_UNLOCK(); ultra5_iommu_tlb_flush(); }
        else if (off == 0x2410) { ultra5_iommu_tlb_flush(); }
        else if (off >= 0x2C00 && off < 0x2C80) {
            sabre.imr[(off - 0x2C00) >> 3] = val;
            sparc_irq_dirty = 1u;
        } else if (off >= 0x3000 && off < 0x3100) {
            uint32 idx = sbus_obio_idx((uint32)(off - 0x3000ULL));
            if (idx < 64u) sabre.imr[idx] = val;
            if (u5_tr_zs)
                fprintf(stderr, "[SYSIO] IMR W off=0x%llx idx=0x%x val=0x%llx\n",
                        (unsigned long long)off, idx, (unsigned long long)val);
            sparc_irq_dirty = 1u;
        } else if (off >= 0x3400 && off < 0x3480) {
            uint32 idx = (uint32)((off - 0x3400) >> 3);
            sabre.icr[idx] = ((val & 3ULL) == 0ULL) ? 0ULL : val;
            sparc_irq_dirty = 1u;
        } else if (off >= 0x3800 && off < 0x3900) {
            uint32 idx = sbus_obio_idx((uint32)(off - 0x3800ULL));
            if (idx < 64u) sabre.icr[idx] = ((val & 3ULL) == 0ULL) ? 0ULL : val;
            if (u5_tr_zs)
                fprintf(stderr, "[SYSIO] ICR W off=0x%llx idx=0x%x val=0x%llx\n",
                        (unsigned long long)off, idx, (unsigned long long)val);
            sparc_irq_dirty = 1u;
        }
#endif
#if SPARC_MACH_BUS == SPARC_BUS_HUMMINGBIRD
        /* [US2E]/[SB100SM] Hummingbird STICK MMIO: 0xF060/F068 = CMP lo/hi, 0xF070/F078 = STICK lo/hi */
        else if (off == 0xF060) {
            sparc_cpu.stick_cmpr = (sparc_cpu.stick_cmpr & 0xFFFFFFFF00000000ULL) | (val & 0xFFFFFFFFULL);
            sparc_irq_dirty = 1u;
        } else if (off == 0xF068) {
            sparc_cpu.stick_cmpr = (sparc_cpu.stick_cmpr & 0x00000000FFFFFFFFULL) | ((val & 0xFFFFFFFFULL) << 32);
            sparc_irq_dirty = 1u;
        } else if (off == 0xF070) {
            sparc_cpu.tick = (sparc_cpu.tick & 0xFFFFFFFF00000000ULL) | (val & 0xFFFFFFFFULL);
        } else if (off == 0xF078) {
            sparc_cpu.tick = (sparc_cpu.tick & 0x00000000FFFFFFFFULL) | ((val & 0xFFFFFFFFULL) << 32);
        }
#endif
        else if (off == 0x2808 || off == 0x4808) { /* STC page flush */ }
        else if (off == 0x2810 || off == 0x4810) {
            /* NetBSD 11.1 sparc64 passes 32-byte aligned flush sync PAs (e.g.
             * 0xfe88420) on SysIO; mask to 8 bytes so the sync word is written. */
            t_uint64 sync_pa = val & ~0x7ULL;
            if (sync_pa + 8ULL <= sparc_mem_size && sparc_mem != NULL)
                sparc_phys_write(sync_pa, 8, 1ULL);
        }
        return TRUE;
    }

    if (pa >= U5_PHYS_PCI_CFG && pa <= U5_PHYS_PCI_CFG_END) {
        t_uint64 off = pa - U5_PHYS_PCI_CFG;
        uint32 bus = (uint32)((off >> 16) & 0xFFu);
        uint32 dev = (uint32)((off >> 11) & 0x1Fu);
        uint32 fn  = (uint32)((off >> 8) & 0x7u);
        uint32 reg = (uint32)(off & 0xFFu);
        if (u5_io_trace() && (u5_io_trace_cnt < 250u || (bus == 1 && dev == 1 && fn == 1))) {
            u5_io_trace_cnt++;
            fprintf(stderr, "[IO] WR PCI_CFG b%u d%u f%u reg=0x%02x sz=%u val=0x%llx\n",
                    bus, dev, fn, reg, size, (unsigned long long)val);
        }
        if (bus < 8 && reg + size <= 256 && reg >= 0x04) {
            uint8 *c = sabre.pci_cfg[bus * 32 + dev][fn];
            /*
             * OS QUIRK (OpenBSD 8 sparc64 pci_mapreg_probe): probes BAR sizes by
             * writing PCI_MAPREG_MEM_ADDR_MASK (0xFFFFFFF0 LE / 0xF0FFFFFF BE) or
             * PCI_MAPREG_IO_ADDR_MASK (0xFFFFFFFC LE) rather than 0xFFFFFFFF.
             * Match any 32-bit BAR write where all bits above the 4 flag bits are 1s.
             */
            if (size == 4u && reg >= 0x10 && reg <= 0x24) {
                uint32 v = (uint32)val;
                uint32 le = ((v >> 24) & 0xFFu) | ((v >> 8) & 0xFF00u) |
                            ((v & 0xFF00u) << 8) | ((v & 0xFFu) << 24);
                if ((le | 0xFu) == 0xFFFFFFFFu) {
                    uint32 mask = pci_bar_size_mask(c, reg);
                    if (mask != 0u) {
                        c[reg+0] = (uint8)mask; c[reg+1] = (uint8)(mask >> 8);
                        c[reg+2] = (uint8)(mask >> 16); c[reg+3] = (uint8)(mask >> 24);
                        return TRUE;
                    }
                }
            }
            {
                uint32 i;
                for (i = 0; i < size; i++) {
                    uint8 b = (uint8)(val >> ((size - 1u - i) * 8u));
                    uint32 r = reg + i;
                    if (bus == U5_IDE_BUS && dev == U5_IDE_DEV && fn == 0) {
                        if (r == 0x50) {
                            if (b & 0x04u) {
                                c[0x71] &= ~0x04u;
                                ide_ch.irq_line[0] = FALSE;
                            }
                            c[0x50] = (uint8)((c[0x50] & 0x04u & ~(b & 0x04u)) | (b & ~0x04u));
                            ide_update_irq();
                            continue;
                        } else if (r == 0x57) {
                            if (b & 0x10u) {
                                c[0x71] &= ~0x08u;
                                ide_ch.irq_line[1] = FALSE;
                            }
                            c[0x57] = (uint8)((c[0x57] & 0x10u & ~(b & 0x10u)) | (b & ~0x10u));
                            ide_update_irq();
                            continue;
                        } else if (r == 0x71) {
                            ide_mrdmode_write(b);
                            continue;
                        }
                    }
                    c[r] = b;
                }
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
                {
                    uint32 vid = (uint32)c[0x00] | ((uint32)c[0x01] << 8);
                    uint32 did = (uint32)c[0x02] | ((uint32)c[0x03] << 8);
                    if (vid == U5_PCI_VID_OXFORD && did == U5_PCI_DID_OX954) {
                        uint32 b0 = pci_cfg_rd32_le(c, 0x10);
                        uint32 b1 = pci_cfg_rd32_le(c, 0x14);
                        ultra5_mser_set_bars(b0, b1);
                    } else if (vid == U5_PCI_VID_SYMBIOS && did == U5_PCI_DID_53C875) {
                        uint32 b0 = pci_cfg_rd32_le(c, 0x10);
                        uint32 b1 = pci_cfg_rd32_le(c, 0x14);
                        uint32 b2 = pci_cfg_rd32_le(c, 0x18);
                        ultra5_glm_set_bars(fn, b0, b1, b2, c[0x04]);
                    }
                }
#endif
            }
        }
        return TRUE;
    }

    if (pa >= U5_PHYS_PCI_IO && pa <= U5_PHYS_PCI_IO_END) {
        uint32 port = (uint32)(pa - U5_PHYS_PCI_IO);
        uint8 *ic = sabre.pci_cfg[U5_IDE_CFG_SLOT][0];
        uint32 b;
        u5_last_rd_port = ~0u;
        if (u5_io_trace() && u5_io_trace_cnt < 2000u &&
            !(port >= 0x3F8 && port <= 0x3FF) && port != 0x1F0u && port != 0x170u) {
            u5_io_trace_cnt++;
            fprintf(stderr, "[IO] WR PCI_IO port=0x%04x sz=%u val=0x%llx\n",
                    port, size, (unsigned long long)val);
        }
        if (pci_bar_io_base(ic, 0x10, &b) && port >= b && port < b + 8u) { ide_io_write(0, port - b, size, (uint32)val); return TRUE; }
        if ((pci_bar_io_base(ic, 0x14, &b) && port == b + 2u) ||
            (pci_bar_io_base(ic, 0x1C, &b) && port == b + 2u)) {
            uint32 b1;
            int ch = (pci_bar_io_base(ic, 0x1C, &b1) && port == b1 + 2u) ? 1 : 0;
            uint8 prev;
            ide_drain_channel(ch);
            prev = ide_ch.devctl[ch];
            ide_ch.devctl[ch] = (uint8)val;
            if ((val & 4u) || ((prev & 4u) && !(val & 4u))) {
                ide_ch.dev[ch] = 0xA0;
                ide_ch.nsect[ch] = 0x01;
                ide_ch.lba0[ch] = 0x01;
                ide_ch.error[ch] = ultra5_ide_is_attached(ch * 2 + 1) ? 0x01u : 0x81u;
                ide_ch.irq_line[ch] = FALSE;
                ide_ch.atapi_pkt[ch] = FALSE;
                ide_ch.atapi_data[ch] = FALSE;
                ide_ch.atapi_dma[ch] = FALSE;
                ide_ch.atapi_dma_async[ch] = FALSE;
                ide_ch.pio_write[ch] = FALSE;
                if (ch == 1 && ultra5_ide_is_attached(2)) {
                    ide_ch.lba1[1] = 0x14;
                    ide_ch.lba2[1] = 0xEB;
                    ide_ch.status[1] = 0x00;
                } else {
                    ide_ch.lba1[ch] = 0;
                    ide_ch.lba2[ch] = 0;
                    ide_ch.status[ch] = ultra5_ide_is_attached(ch * 2) ? 0x50u : 0x7Fu;
                }
            }
            ide_update_irq();
            return TRUE;
        }
        if (pci_bar_io_base(ic, 0x18, &b) && port >= b && port < b + 8u) { ide_io_write(1, port - b, size, (uint32)val); return TRUE; }
        if (pci_bar_io_base(ic, 0x20, &b) && port >= b && port < b + 16u) {
            int ch = ((port - b) >= 8u) ? 1 : 0;
            uint32 r = (port - b) & 7u;
            /* [CMD646] BAR4+0x01 aliases PCI cfg 0x71 (MRDMODE); +0x03/+0x0B alias 0x73/0x7B (UDIDETCR0/1) */
            ultra5_io_poll_done();
            if (r == 0u) {
                if (!(val & 0x01u) && ide_ch.ch_busy[ch])
                    ide_drain_channel(ch);
                ide_ch.bm_cmd[ch] = (uint8)val;
                if (val & 0x01u) ide_bmdma_exec(ch);
            } else if (r == 1u) {
                if (ch == 0) ide_mrdmode_write((uint8)val);
                else ic[0x79] = (uint8)val;
            } else if (r == 2u) {
                ide_ch.bm_stat[ch] &= ~(uint8)(val & 0x06u);
            } else if (r == 3u) {
                ic[ch ? 0x7B : 0x73] = (uint8)val;
            } else if (r == 4u && size == 4u) {
                uint32 v = (uint32)val;
                ide_ch.bm_prdt[ch] = ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
            }
            return TRUE;
        }
        if (port >= 0x3F8 && port <= 0x3FF) { su_write_port(0u, port - 0x3F8, (uint8)val); return TRUE; }
        if (port >= 0x2F8 && port <= 0x2FF) { su_write_port(1u, port - 0x2F8, (uint8)val); return TRUE; }
        if (port >= 0x378 && port <= 0x37F) { ecpp_write(port - 0x378, (uint8)val); return TRUE; }
        if (port >= 0x3F0 && port <= 0x3F7 && port != 0x3F6) { fd_write(port - 0x3F0, (uint8)val); return TRUE; }
        if (port == 0x398 || port == 0x399) { sio_write(port - 0x398, (uint8)val); return TRUE; }
#if SPARC_MACH_BUS == SPARC_BUS_SABRE
        if (ultra5_mser_is_enabled()) {
            uint32 mbus = 1u, mdev = 4u;
            ultra5_mser_get_slot(&mbus, &mdev);
            if ((sabre.pci_cfg[mbus * 32u + mdev][0][0x04] & 0x01u) &&
                ultra5_mser_io_write(port, size, val))
                return TRUE;
        }
        if (ultra5_glm_io_write(port, size, val))
            return TRUE;
#endif
        return TRUE;
    }

    if (pa >= U5_PHYS_PCI_MEM && pa <= U5_PHYS_PCI_MEM_END) {
        uint32 addr = (uint32)(pa - U5_PHYS_PCI_MEM);
#if SPARC_MACH_BUS == SPARC_BUS_SBUS
        if (addr >= 0xF1100000u && addr < 0xF1100020u) {
            sbus_zs_write(addr - 0xF1100000u, (uint8)val);
            return TRUE;
        }
        if (addr >= 0xF1200000u && addr < 0xF1202000u) {
            uint32 i;
            for (i = 0; i < size; i++)
                rtc_write((addr - 0xF1200000u) + i, (uint8)(val >> ((size - 1u - i) * 8u)));
            return TRUE;
        }
        if (addr >= 0xF1900000u && addr < 0xF1900010u) {
            sbus_auxio_reg = (uint8)val;
            return TRUE;
        }
#if SPARC_MACH_HAS_FAS
        if (addr >= 0xE8800000u && addr < 0xE8800010u) {
            sbus_dma_write(addr - 0xE8800000u, (uint32)val);
            return TRUE;
        }
        if (addr >= 0xE8810000u && addr < 0xE8810040u) {
            sbus_esp_write(addr - 0xE8810000u, (uint8)val);
            return TRUE;
        }
#else
        if (addr >= 0xE8400000u && addr < 0xE8400010u) {
            sbus_dma_write(addr - 0xE8400000u, (uint32)val);
            return TRUE;
        }
        if (addr >= 0xE8800000u && addr < 0xE8800040u) {
            sbus_esp_write(addr - 0xE8800000u, (uint8)val);
            return TRUE;
        }
#endif
#if SPARC_MACH_HAS_HME
        if (addr >= 0xE8C00000u && addr < 0xE8C00108u) {
            ultra5_hme_write(addr - 0xE8C00000u, size, val);
            return TRUE;
        }
        if (addr >= 0xE8C02000u && addr < 0xE8C02100u) {
            ultra5_hme_write(0x2000u + (addr - 0xE8C02000u), size, val);
            return TRUE;
        }
        if (addr >= 0xE8C04000u && addr < 0xE8C04100u) {
            ultra5_hme_write(0x4000u + (addr - 0xE8C04000u), size, val);
            return TRUE;
        }
        if (addr >= 0xE8C06000u && addr < 0xE8C06400u) {
            ultra5_hme_write(0x6000u + (addr - 0xE8C06000u), size, val);
            return TRUE;
        }
        if (addr >= 0xE8C07000u && addr < 0xE8C07100u) {
            ultra5_hme_write(0x7000u + (addr - 0xE8C07000u), size, val);
            return TRUE;
        }
#else
        if (addr >= 0xE8C00000u && addr < 0xE8C00010u) {
            sbus_le_write(addr - 0xE8C00000u, size, val);
            return TRUE;
        }
        if (addr >= 0xE0C00000u && addr < 0xE0C00010u) {
            sbus_le_write(addr - 0xE0C00000u, size, val);
            return TRUE;
        }
        if (addr >= 0xE8400010u && addr < 0xE8400030u) {
            sbus_ledma_write(addr - 0xE8400010u, (uint32)val);
            return TRUE;
        }
#endif
        if (addr >= SPARC_HOSTFS_PCI_MEM && addr < SPARC_HOSTFS_PCI_MEM + SPARC_HOSTFS_SIZE) {
            sparc_hostfs_write(addr - SPARC_HOSTFS_PCI_MEM, size, val);
            return TRUE;
        }
#else
        {
            uint32 eb_b0 = U5_EBUS_BAR0_BASE, eb_b1 = U5_EBUS_BAR1_BASE, hme_b0 = U5_HME_BAR0_BASE, m64_b0 = U5_M64_BAR0_BASE;
            t_bool eb0_en = pci_bar_mem_base(sabre.pci_cfg[U5_EBUS_BUS * 32u + U5_EBUS_DEV][0], 0x10, &eb_b0);
            t_bool eb1_en = pci_bar_mem_base(sabre.pci_cfg[U5_EBUS_BUS * 32u + U5_EBUS_DEV][0], 0x14, &eb_b1);
            t_bool hme_en = pci_bar_mem_base(sabre.pci_cfg[U5_HME_BUS * 32u + U5_HME_DEV][1], 0x10, &hme_b0);
            t_bool m64_en = pci_bar_mem_base(sabre.pci_cfg[U5_M64_BUS * 32u + U5_M64_DEV][0], 0x10, &m64_b0);
            if (eb0_en && addr >= eb_b0 && addr < eb_b0 + 0x01000000u) {
                uint32 eoff = addr - eb_b0;
                if (eoff >= 0x700000u && eoff < 0x708000u) {
                    ebus_dma_write(eoff - 0x700000u, (uint32)val);
                    return TRUE;
                }
            }
            if (eb1_en && addr >= eb_b1 && addr < eb_b1 + 0x01000000u) {
                uint32 eoff = addr - eb_b1;
                if (eoff >= 0x200000u && eoff < 0x200010u) {
                    cs4231_write(eoff - 0x200000u, (uint8)val);
                    return TRUE;
                }
                if (eoff >= 0x700000u && eoff < 0x708000u) {
                    ebus_dma_write(eoff - 0x700000u, (uint32)val);
                    return TRUE;
                }
                if (eoff >= 0x722000u && eoff < 0x722004u) {
                    if (cs4231_trace_enabled())
                        fprintf(stderr, "[AUD] auxio2_wr <- 0x%08x\n", (uint32)val);
                    cs4231.auxio2 = (uint32)val;
                    return TRUE;
                }
                if (eoff < 0x2000u) {
                    uint32 i;
                    for (i = 0; i < size; i++) {
                        if (eoff + i < 0x2000u)
                            rtc_write(eoff + i, (uint8)(val >> ((size - 1u - i) * 8u)));
                    }
                    return TRUE;
                }
                if (eoff >= 0x400000u && eoff < 0x400100u) {
                    uint32 i;
                    for (i = 0; i < size; i++)
                        se_write((eoff - 0x400000u) + i, (uint8)(val >> ((size - 1u - i) * 8u)));
                    return TRUE;
                }
                if (eoff >= 0x3083F8u && eoff <= 0x3083FFu) {
                    su_dev_write(&su_kbd, eoff & 7u, (uint8)val, TRUE, U5_INO_SU_KBD);
                    return TRUE;
                }
                if (eoff >= 0x3062F8u && eoff <= 0x3062FFu) {
                    su_dev_write(&su_mse, eoff & 7u, (uint8)val, FALSE, U5_INO_SU_MSE);
                    return TRUE;
                }
                if (eoff >= 0x3003F8u && eoff <= 0x3003FFu) {
                    su_write_port(0u, eoff & 7u, (uint8)val);
                    return TRUE;
                }
                if (eoff >= 0x3002F8u && eoff <= 0x3002FFu) {
                    su_write_port(1u, eoff & 7u, (uint8)val);
                    return TRUE;
                }
                if ((eoff >= 0x3043BCu && eoff <= 0x3043C3u) || (eoff >= 0x300378u && eoff <= 0x30037Fu)) {
                    ecpp_write(eoff & 7u, (uint8)val);
                    return TRUE;
                }
                if ((eoff >= 0x3023F0u && eoff <= 0x3023F7u) || (eoff >= 0x3003F0u && eoff <= 0x3003F7u)) {
                    fd_write(eoff & 7u, (uint8)val);
                    return TRUE;
                }
                if (eoff == 0x300398u || eoff == 0x300399u) {
                    sio_write(eoff & 1u, (uint8)val);
                    return TRUE;
                }
                if (eoff >= SPARC_HOSTFS_EBUS_OFF && eoff < SPARC_HOSTFS_EBUS_OFF + SPARC_HOSTFS_SIZE) {
                    sparc_hostfs_write(eoff - SPARC_HOSTFS_EBUS_OFF, size, val);
                    return TRUE;
                }
            }
            if (hme_en && addr >= hme_b0 && addr < hme_b0 + 0x8000u) {
                ultra5_hme_write(addr - hme_b0, size, val);
                return TRUE;
            }
            if (m64_en && addr >= m64_b0 && addr < m64_b0 + U5_M64_BAR0_SIZE) {
                ultra5_m64_write(addr - m64_b0, size, val);
                return TRUE;
            }
            if (ultra5_glm_mem_write(addr, size, val))
                return TRUE;
        }
#endif
        return TRUE;
    }

    return FALSE;
}
